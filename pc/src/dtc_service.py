"""DTC 查询/清除服务（任务书 §14：DTC 查询和清除）。

基于 DiagnosticService（0x19/0x14 通道）实现高层操作：
    - read_count / read_dtc / read_all：查询（0x19/0x01、0x19/0x02）
    - clear：清除 + 复读验证（任务书要求"清除请求后必须重新读取 DTC
      验证实际结果"，PC 端同样执行二次验证并记录日志）

0x19/0x02 返回项目状态编码（NONE/PENDING/ACTIVE/PENDING_RECOVER/
RECOVERED/CLEARED），可区分"未触发/已清除"——弥补 0x181 周期帧无
"曾记录"字段的缺口（交接文档 §4.6 遗留项的解决通道）。
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import List

import logger
from can_protocol import (
    DTC_CLEAR_ALL,
    DTC_COUNT,
    DTC_NAMES,
    DTC_STATE_ACTIVE,
    DTC_STATE_PENDING,
    DTC_STATE_PENDING_RECOVER,
    DTC_STATE_RECOVERED,
    DiagResponse,
    encode_clear_dtc,
    encode_read_dtc,
    encode_read_dtc_count,
    NRC_CONDITIONS_NOT_CORRECT,
    NRC_REQUEST_OUT_OF_RANGE,
    NRC_RESPONSE_PENDING,
)
from diagnostic_service import DiagnosticService

# 视为"仍有未清记录"的 DTC 状态（验证用）
_UNCLEARED_STATES = (DTC_STATE_PENDING, DTC_STATE_ACTIVE, DTC_STATE_PENDING_RECOVER, DTC_STATE_RECOVERED)


@dataclass
class DtcRecord:
    dtc_id: int
    name: str
    state_code: int
    state: str
    occurrence_count: int


@dataclass
class ClearResult:
    ok: bool
    verified: bool = False      # 清除后复读验证结果
    detail: str = ""
    after: List[DtcRecord] = None  # 验证复读结果（单条或全部）


class DtcService:
    def __init__(self, diag: DiagnosticService) -> None:
        self._diag = diag

    def read_count(self) -> int:
        """有记录 DTC 数量（含已清除）。"""
        rsp = self._diag.request(encode_read_dtc_count())
        if not rsp.positive:
            raise DiagNegativeError(rsp)
        return rsp.data["dtc_record_count"]

    def read_dtc(self, dtc_id: int) -> DtcRecord:
        rsp = self._diag.request(encode_read_dtc(dtc_id))
        if not rsp.positive:
            raise DiagNegativeError(rsp)
        return self._to_record(rsp.data)

    def read_all(self) -> List[DtcRecord]:
        """逐个查询 D0..D4（单帧限制，不支持掩码批量报告——协议已声明）。"""
        return [self.read_dtc(i) for i in range(DTC_COUNT)]

    def clear(self, dtc_id: int) -> ClearResult:
        """清除（dtc_id 0..4 或 0xFF=全部）+ 复读验证。

        活动/待确认故障被 ECU 拒绝（NRC 0x22）→ ok=False；
        肯定响应后复读：目标 DTC 必须无未清记录，否则 verified=False。
        """
        rsp = self._diag.request(encode_clear_dtc(dtc_id))
        if not rsp.positive:
            detail = self._describe_negative(rsp)
            logger.log_event(
                "dtc", "clear", result="rejected", level="WARNING",
                text=f"dtc_id=0x{dtc_id:02X} {detail}",
            )
            return ClearResult(ok=False, detail=detail)

        logger.log_event("dtc", "clear", result="accepted", text=f"dtc_id=0x{dtc_id:02X}")
        after = self._verify(dtc_id)
        verified = all(rec.state_code not in _UNCLEARED_STATES for rec in after)
        if not verified:
            logger.log_event(
                "dtc", "verify", result="fail", level="ERROR",
                text=f"dtc_id=0x{dtc_id:02X} uncleared record after clear",
            )
        else:
            logger.log_event("dtc", "verify", result="pass", text=f"dtc_id=0x{dtc_id:02X}")
        return ClearResult(ok=True, verified=verified, after=after)

    # ---- 内部 ----

    def _verify(self, dtc_id: int) -> List[DtcRecord]:
        if dtc_id == DTC_CLEAR_ALL:
            return self.read_all()
        return [self.read_dtc(dtc_id)]

    @staticmethod
    def _to_record(data: dict) -> DtcRecord:
        dtc_id = data["dtc_id"]
        name = DTC_NAMES[dtc_id] if dtc_id < len(DTC_NAMES) else f"DTC{dtc_id}"
        return DtcRecord(
            dtc_id=dtc_id,
            name=name,
            state_code=data["state_code"],
            state=data["state"],
            occurrence_count=data["occurrence_count"],
        )

    @staticmethod
    def _describe_negative(rsp: DiagResponse) -> str:
        if rsp.nrc == NRC_CONDITIONS_NOT_CORRECT:
            return "active DTC, clear rejected by ECU (NRC 0x22)"
        if rsp.nrc == NRC_REQUEST_OUT_OF_RANGE:
            return "invalid DTC number (NRC 0x31)"
        if rsp.nrc == NRC_RESPONSE_PENDING:
            return "response pending, retry later (NRC 0x78)"
        return f"negative response NRC 0x{rsp.nrc:02X}"


class DiagNegativeError(RuntimeError):
    """ECU 返回否定响应（含 nrc）。"""

    def __init__(self, rsp: DiagResponse) -> None:
        self.response = rsp
        super().__init__(
            f"negative response SID 0x{rsp.sid:02X} NRC 0x{rsp.nrc:02X}"
        )
