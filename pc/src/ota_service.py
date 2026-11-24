"""OTA 升级服务（PC 侧状态机：BEGIN -> DATA×N -> SHA -> END）。

协议权威定义：STM32 App/ota_task.h；帧编解码见 ota_protocol.py。

流控规则（与 ECU 侧 ota_task.c 对齐，2026-11-23 连续水位口径）：
    - 每 8 帧 DATA（32B）停等一条 0x191；ECU 在连续水位跨过窗口边界/到达
      image_len 时回 ACK；PC 校验 ACK.rx_bytes == 窗口末偏移才推进窗口，
      不匹配（过期/带洞 ACK）忽略并整窗重发（同偏移重写幂等，ECU 补洞）
    - SHA 分 6 帧逐帧停等；END 后才做整包 SHA-256 比对并落元数据
    - BEGIN 会触发 ECU 擦除 W25Q 暂存区（约 2–5s），超时单独放宽

说明：等待应答期间 poll_frames 产出的 0x180/0x181 周期帧会被丢弃
（OTA 期间不更新车身状态缓存）；需要状态可升级结束后另行采集。
"""

from __future__ import annotations

import time
from dataclasses import dataclass
from typing import Callable, Optional

from can_protocol import CAN_ID_OTA_UP
from firmware import FirmwareImage
from ota_protocol import (
    OTA_ACK_WINDOW,
    OTA_DATA_BYTES,
    OTA_RES_OK,
    OtaAck,
    OtaDecodeError,
    decode_ack,
    encode_begin,
    encode_data,
    encode_end,
    encode_sha,
)

OTA_DEFAULT_TIMEOUT_MS = 2000        # 单条 DATA/SHA 应答超时
OTA_DEFAULT_BEGIN_TIMEOUT_MS = 30000  # BEGIN 含 ECU 擦除暂存区，放宽
OTA_DEFAULT_END_TIMEOUT_MS = 15000    # END 含整包 SHA-256 校验 + 元数据写
OTA_MAX_RETRIES = 3                   # 窗口/单帧重发次数


def _now_ms() -> int:
    return int(time.monotonic() * 1000)


class OtaError(RuntimeError):
    """OTA 流程失败（携带失败阶段与被拒原因）。"""


@dataclass(frozen=True)
class OtaProgress:
    """进度回调快照。stage: begin/data/sha/end；sent/total 为内容区字节数。"""

    stage: str
    sent: int
    total: int

    @property
    def percent(self) -> float:
        if self.total <= 0:
            return 0.0
        return min(100.0, self.sent * 100.0 / self.total)


class OtaService:
    """把 FirmwareImage 通过 0x190 下发到 ECU，直到 ECU 回 READY_TO_INSTALL。"""

    def __init__(
        self,
        backend,
        timeout_ms: int = OTA_DEFAULT_TIMEOUT_MS,
        begin_timeout_ms: int = OTA_DEFAULT_BEGIN_TIMEOUT_MS,
        end_timeout_ms: int = OTA_DEFAULT_END_TIMEOUT_MS,
        retries: int = OTA_MAX_RETRIES,
        progress_cb: Optional[Callable[[OtaProgress], None]] = None,
        now_fn: Callable[[], int] = _now_ms,
        sleep_fn: Callable[[float], None] = time.sleep,
    ) -> None:
        self._backend = backend
        self._timeout_ms = timeout_ms
        self._begin_timeout_ms = begin_timeout_ms
        self._end_timeout_ms = end_timeout_ms
        self._retries = max(1, retries)
        self._progress_cb = progress_cb
        self._now = now_fn
        self._sleep = sleep_fn

    # ---------------- 底层收发 ----------------

    def _drain_ack(self) -> Optional[OtaAck]:
        """取走当前已到期的 0x191（丢弃其它帧）。"""
        for frame in self._backend.poll_frames(self._now()):
            if frame.can_id != CAN_ID_OTA_UP:
                continue
            try:
                return decode_ack(frame.data)
            except OtaDecodeError:
                continue
        return None

    def _wait_ack(self, timeout_ms: int) -> Optional[OtaAck]:
        deadline = self._now() + timeout_ms
        while True:
            ack = self._drain_ack()
            if ack is not None:
                return ack
            if self._now() >= deadline:
                return None
            self._sleep(0.002)

    def _send_once(self, data: bytes, timeout_ms: int) -> Optional[OtaAck]:
        if not self._backend.send_ota_req(data):
            return None
        return self._wait_ack(timeout_ms)

    def _report(self, stage: str, sent: int, total: int) -> None:
        if self._progress_cb is not None:
            self._progress_cb(OtaProgress(stage=stage, sent=sent, total=total))

    # ---------------- 各阶段 ----------------

    def _do_begin(self, image_len: int, fw_version: int) -> OtaAck:
        frame = encode_begin(image_len, fw_version)
        for _ in range(self._retries):
            ack = self._send_once(frame, self._begin_timeout_ms)
            if ack is None:
                continue
            if ack.cmd != 0x01 or not ack.ok:
                raise OtaError(
                    f"BEGIN 被拒绝：{ack.result_name}"
                    "（检查镜像长度/ECU 是否处于可接收状态）"
                )
            return ack
        raise OtaError(
            f"BEGIN 无应答（{self._begin_timeout_ms}ms 超时，重试 {self._retries} 次）："
            "确认 ECU 在线、CAN 接线与波特率正确"
        )

    def _do_data(self, data: bytes) -> None:
        """按 8 帧窗口下发内容区；每窗等 ACK 并校验 rx_bytes == 窗口末偏移。

        rx_bytes 不匹配（过期 ACK / ECU 侧存在洞）时整窗重发：ECU 按偏移幂等
        重写，超前帧已登记，重发帧把连续水位推进到窗口末后回匹配 ACK（补洞）。
        """
        total = len(data)
        chunks = [data[i : i + OTA_DATA_BYTES] for i in range(0, total, OTA_DATA_BYTES)]
        last_pct = -10
        idx = 0

        while idx < len(chunks):
            window = chunks[idx : idx + OTA_ACK_WINDOW]
            window_off = idx * OTA_DATA_BYTES
            expected_end = window_off + len(window) * OTA_DATA_BYTES

            acked = False
            for _attempt in range(self._retries):
                for j, chunk in enumerate(window):
                    if not self._backend.send_ota_req(
                        encode_data(window_off + j * OTA_DATA_BYTES, chunk)
                    ):
                        raise OtaError(f"DATA 发送失败（偏移 {window_off + j * OTA_DATA_BYTES}）")
                ack = self._wait_ack(self._timeout_ms)
                if ack is None:
                    continue          # 超时：整窗重发
                if ack.cmd != 0x02:
                    raise OtaError(f"DATA 窗口应答命令异常：{ack.cmd_name}")
                if not ack.ok:
                    raise OtaError(
                        f"DATA 被拒绝（偏移 0x{window_off:06X}）：{ack.result_name}，"
                        f"已收 {ack.rx_bytes} 字节"
                    )
                if ack.rx_bytes != expected_end:
                    continue          # 过期/带洞 ACK：整窗重发补洞
                acked = True
                break

            if not acked:
                raise OtaError(
                    f"DATA 窗口无有效应答（偏移 0x{window_off:06X}，重试 {self._retries} 次）："
                    "总线扰动或 ECU 忙"
                )

            idx += len(window)
            sent = min(total, idx * OTA_DATA_BYTES)
            pct = int(sent * 100 / total)
            if pct >= last_pct + 10 or sent == total:
                last_pct = pct - (pct % 10)
                self._report("data", sent, total)

    def _do_sha(self, digest: bytes) -> None:
        for seg_frame in encode_sha(digest):
            ack = self._send_once(seg_frame, self._timeout_ms)
            if ack is None:
                raise OtaError(f"SHA 段无应答（段 {seg_frame[1]}）")
            if ack.cmd != 0x05 or not ack.ok:
                raise OtaError(f"SHA 段被拒绝（段 {seg_frame[1]}）：{ack.result_name}")

    def _do_end(self) -> OtaAck:
        for _ in range(self._retries):
            ack = self._send_once(encode_end(), self._end_timeout_ms)
            if ack is None:
                continue
            if ack.cmd != 0x03:
                raise OtaError(f"END 应答命令异常：{ack.cmd_name}")
            if not ack.ok:
                raise OtaError(f"END 被拒绝：{ack.result_name}（已收 {ack.rx_bytes} 字节）")
            return ack
        raise OtaError(
            f"END 无应答（{self._end_timeout_ms}ms）：ECU 可能正在校验/写元数据，"
            "可延长 end_timeout 后重试"
        )

    # ---------------- 对外入口 ----------------

    def program(
        self,
        image: FirmwareImage,
        fw_version: int = 1,
        on_stage: Optional[Callable[[str], None]] = None,
    ) -> OtaAck:
        """执行完整升级。成功返回 END 的 ACK；失败抛 OtaError。"""
        data = image.aligned_data
        total = len(data)

        if on_stage is not None:
            on_stage("begin")
        self._do_begin(total, fw_version)
        self._report("begin", 0, total)

        if on_stage is not None:
            on_stage("data")
        self._do_data(data)

        if on_stage is not None:
            on_stage("sha")
        self._do_sha(image.aligned_sha256)

        if on_stage is not None:
            on_stage("end")
        ack = self._do_end()
        self._report("done", total, total)
        return ack

    def abort(self) -> bool:
        """中止接收会话（ECU 保留已收内容，下次 BEGIN 会重擦）。"""
        from ota_protocol import encode_abort

        ack = self._send_once(encode_abort(), self._timeout_ms)
        return ack is not None and ack.ok
