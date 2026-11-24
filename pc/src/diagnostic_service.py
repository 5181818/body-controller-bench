"""UDS 诊断客户端服务（0x700/0x708，任务书 §14 诊断服务）。

职责：
    - 构造 0x22/0x19/0x14 请求（可选 0x10/0x3E 未实现，ECU 回 NRC 0x11）
    - 解析 0x708 肯定/否定响应，校验长度与支持性
    - 超时处理（DiagTimeoutError）
    - 请求冲突处理：至多一个未决请求，新请求覆盖旧未决并告警（镜像 ECU
      "诊断请求串行处理"口径）
    - 结构化日志（logger.log_event，module=diag）

线程约定：request() 为同步阻塞便捷接口，仅限 CLI/测试/独立线程调用，
    不得在 Qt 主线程使用；poll_once()/send() 为非阻塞接口，供后续 Qt
    worker 线程轮询使用（任务书红线：诊断不得阻塞 Qt 主线程）。

限制声明：仅支持单帧（SF），不实现完整 ISO-TP（格式见 App/diag_svc.h，
    该头文件为权威协议文档）。
"""

from __future__ import annotations

import time
from typing import List, Optional

import logger
from can_protocol import (
    CAN_ID_DIAG_RSP,
    DIAG_SF_MAX_PAYLOAD,
    DID_CAN_STATS,
    DID_DOOR,
    DID_ECU_MODE,
    DID_FW_VERSION,
    DID_HEALTH,
    DID_LIGHT,
    DID_OTA_STATUS,
    DTC_PROJECT_STATE_NAMES,
    NRC_BAD_LENGTH,
    NRC_CONDITIONS_NOT_CORRECT,
    NRC_REQUEST_OUT_OF_RANGE,
    NRC_RESPONSE_PENDING,
    NRC_SERVICE_UNSUPPORTED,
    NRC_SUBFUNC_UNSUPPORTED,
    SID_CDTCI,
    SID_CDTCI_POS,
    SID_NEGATIVE,
    SID_RDBI,
    SID_RDBI_POS,
    SID_RDTCI,
    SID_RDTCI_POS,
    CanDecodeError,
    DiagResponse,
    decode_diag_sf,
)

DIAG_DEFAULT_TIMEOUT_MS = 500  # 与 ECU 端 Diag_Poll 超时同量级

_MODE_NAMES = {0x01: "LOCAL_SIM", 0x02: "CAN_CTRL"}


class DiagTimeoutError(TimeoutError):
    """超时未收到 0x708 响应。"""


def _now_ms() -> int:
    return time.monotonic_ns() // 1_000_000


class DiagnosticService:
    """诊断客户端：经 CanBackend 收发 0x700/0x708，解析高层结果。

    backend：can_manager.CanBackend 实现（SIM 或未来 HW），可注入测试替身。
    """

    def __init__(self, backend, timeout_ms: int = DIAG_DEFAULT_TIMEOUT_MS) -> None:
        self._backend = backend
        self._timeout_ms = timeout_ms
        self._pending_sid: Optional[int] = None
        self._pending_payload: Optional[bytes] = None
        self._req_seq = 0  # 本地请求序号（日志关联用；总线无 seq 字段）
        self.stats = {"req": 0, "ok": 0, "neg": 0, "timeout": 0, "invalid": 0}

    # ---- 发送（非阻塞）----

    def send(self, payload: bytes, now_ms: Optional[int] = None) -> None:
        """发送诊断请求载荷（含 SID）。载荷长度超单帧限制抛 ValueError。
        已有未决请求时覆盖并告警（冲突处理，镜像 ECU 串行口径）。"""
        if not 1 <= len(payload) <= DIAG_SF_MAX_PAYLOAD:
            raise ValueError(f"diag payload must be 1..{DIAG_SF_MAX_PAYLOAD} bytes")
        if self._pending_payload is not None:
            logger.log_event(
                "diag",
                "conflict",
                result="superseded",
                level="WARNING",
                text=f"new request overrides pending SID 0x{self._pending_sid:02X}",
            )
        if not self._backend.send_diag_req(payload):
            raise ConnectionError("diag send failed (backend rejected)")
        self._pending_sid = payload[0]
        self._pending_payload = payload
        self._req_seq += 1
        self.stats["req"] += 1
        logger.log_event(
            "diag",
            "request",
            direction="TX",
            can_id=0x700,
            seq=self._req_seq,
            text=payload.hex(" "),
        )

    def cancel_pending(self) -> None:
        """放弃未决请求（超时/界面关闭时调用）。"""
        self._pending_sid = None
        self._pending_payload = None

    @property
    def pending(self) -> bool:
        return self._pending_payload is not None

    # ---- 接收（非阻塞）----

    def poll_once(self, now_ms: Optional[int] = None) -> Optional[DiagResponse]:
        """拉取后端帧并匹配 0x708 响应。无响应返回 None（帧已消费）。"""
        now = now_ms if now_ms is not None else _now_ms()
        frames: List = self._backend.poll_frames(now)
        for frame in frames:
            if frame.can_id != CAN_ID_DIAG_RSP:
                continue  # 0x180/0x181 周期帧：诊断通道不消费，交状态模型
            try:
                payload = decode_diag_sf(frame.data)
                rsp = self._parse_response(payload)
            except (CanDecodeError, ValueError) as exc:
                self.stats["invalid"] += 1
                logger.log_event(
                    "diag", "response", result="invalid", level="WARNING",
                    can_id=0x708, direction="RX", error=str(exc),
                )
                continue
            # 冲突处理：按请求 SID 匹配未决请求；非本请求的响应视为过期帧丢弃
            if self._pending_payload is None:
                logger.log_event(
                    "diag", "response", result="unexpected", level="WARNING",
                    can_id=0x708, direction="RX",
                    text=f"no pending request, drop SID 0x{rsp.sid:02X}",
                )
                continue
            if rsp.sid != self._pending_sid:
                logger.log_event(
                    "diag", "response", result="stale", level="WARNING",
                    can_id=0x708, direction="RX",
                    text=f"pending SID 0x{self._pending_sid:02X}, drop SID 0x{rsp.sid:02X}",
                )
                continue
            self._pending_sid = None
            self._pending_payload = None
            self.stats["ok" if rsp.positive else "neg"] += 1
            logger.log_event(
                "diag",
                "response",
                result="positive" if rsp.positive else f"negative:{rsp.nrc_name}",
                can_id=0x708,
                direction="RX",
                text=payload.hex(" "),
            )
            return rsp
        return None

    # ---- 同步便捷接口（勿在 Qt 主线程调用）----

    def request(
        self, payload: bytes, timeout_ms: Optional[int] = None
    ) -> DiagResponse:
        """同步发送并等待响应；超时抛 DiagTimeoutError（未决自动取消）。"""
        deadline = _now_ms() + (timeout_ms if timeout_ms is not None else self._timeout_ms)
        self.send(payload)
        while True:
            rsp = self.poll_once()
            if rsp is not None:
                return rsp
            if _now_ms() >= deadline:
                self.stats["timeout"] += 1
                self.cancel_pending()
                sid = payload[0]
                logger.log_event(
                    "diag", "timeout", result="no_response", level="ERROR",
                    text=f"SID 0x{sid:02X} no 0x708 response in timeout window",
                )
                raise DiagTimeoutError(f"no 0x708 response for SID 0x{sid:02X}")
            time.sleep(0.002)

    # ---- 响应解析 ----

    def _parse_response(self, payload: bytes) -> DiagResponse:
        """解析 0x708 有效载荷：否定/肯定分派 + 长度校验。"""
        if payload[0] == SID_NEGATIVE:
            if len(payload) != 3:
                raise ValueError(f"negative response length {len(payload)} != 3")
            return DiagResponse(False, payload[1], payload, nrc=payload[2])

        if payload[0] == SID_RDBI_POS:
            if len(payload) < 3:
                raise ValueError(f"0x62 response too short: {len(payload)}")
            did = (payload[1] << 8) | payload[2]
            data = self._decode_did(did, payload[3:])
            return DiagResponse(True, SID_RDBI, payload, data=data)

        if payload[0] == SID_RDTCI_POS:
            if len(payload) < 3:
                raise ValueError(f"0x59 response too short: {len(payload)}")
            sub = payload[1]
            if sub == 0x01:
                if len(payload) != 3:
                    raise ValueError(f"0x59/01 length {len(payload)} != 3")
                data = {"dtc_record_count": payload[2]}
            elif sub == 0x02:
                if len(payload) != 5:
                    raise ValueError(f"0x59/02 length {len(payload)} != 5")
                data = {
                    "dtc_id": payload[2],
                    "state_code": payload[3],
                    "state": DTC_PROJECT_STATE_NAMES.get(payload[3], f"0x{payload[3]:02X}"),
                    "occurrence_count": payload[4],
                }
            else:
                raise ValueError(f"0x59 unknown subfunction 0x{sub:02X}")
            return DiagResponse(True, SID_RDTCI, payload, data=data)

        if payload[0] == SID_CDTCI_POS:
            if len(payload) != 1:
                raise ValueError(f"0x54 response length {len(payload)} != 1")
            return DiagResponse(True, SID_CDTCI, payload)

        raise ValueError(f"unknown response SID 0x{payload[0]:02X}")

    def _decode_did(self, did: int, data: bytes) -> dict:
        """按 DID 表解析数据段（格式见 diag_svc.h DID 表）。"""
        if did == DID_DOOR:
            self._expect_len(did, data, 1)
            return {
                "door_mask": data[0] & 0x0F,
                "front_left": bool(data[0] & 0x01),
                "front_right": bool(data[0] & 0x02),
                "rear_left": bool(data[0] & 0x04),
                "rear_right": bool(data[0] & 0x08),
            }
        if did == DID_LIGHT:
            self._expect_len(did, data, 1)
            return {
                "light_mask": data[0] & 0x07,
                "left_indicator": bool(data[0] & 0x01),
                "right_indicator": bool(data[0] & 0x02),
                "hazard": bool(data[0] & 0x04),
            }
        if did == DID_FW_VERSION:
            self._expect_len(did, data, 2)
            return {
                "fw_major": data[0],
                "fw_minor": data[1],
                "version": f"{data[0]}.{data[1]}",
            }
        if did == DID_ECU_MODE:
            self._expect_len(did, data, 1)
            return {"mode": data[0], "mode_name": _MODE_NAMES.get(data[0], f"0x{data[0]:02X}")}
        if did == DID_CAN_STATS:
            self._expect_len(did, data, 4)
            return {
                "tx_ok": data[0],
                "rx_ok": data[1],
                "rx_overrun": data[2],
                "err_count": data[3],
            }
        if did == DID_OTA_STATUS:
            self._expect_len(did, data, 1)
            return {"ota_status": data[0], "ota_implemented": data[0] != 0x00}
        if did == DID_HEALTH:
            self._expect_len(did, data, 1)
            return {"health": data[0], "active_dtc_present": data[0] == 0x01}
        raise ValueError(f"unsupported DID 0x{did:04X}")  # 不应到达：ECU 先回 NRC 0x31

    @staticmethod
    def _expect_len(did: int, data: bytes, expected: int) -> None:
        if len(data) != expected:
            raise ValueError(
                f"DID 0x{did:04X} data length {len(data)} != {expected}"
            )


def describe_nrc(nrc: int) -> str:
    """NRC 人读描述（CLI/日志用）。"""
    return NRC_NAMES_SAFE.get(nrc, f"0x{nrc:02X}")


NRC_NAMES_SAFE = {
    NRC_SERVICE_UNSUPPORTED: "service not supported",
    NRC_SUBFUNC_UNSUPPORTED: "subfunction not supported",
    NRC_BAD_LENGTH: "bad message length / not single-frame",
    NRC_CONDITIONS_NOT_CORRECT: "conditions not correct (active DTC)",
    NRC_REQUEST_OUT_OF_RANGE: "request out of range",
    NRC_RESPONSE_PENDING: "response pending (retry)",
}
