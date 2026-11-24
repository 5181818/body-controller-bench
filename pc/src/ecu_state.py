"""ECU 统一状态快照（任务书 §15 schema）。

由 0x180/0x181 解码结果驱动更新；PC 侧不产生任何车身状态，
状态只能来自 ECU 帧解析（离线阶段来自模拟数据源，帧上带 SIM 标记）。

DTC 显示状态映射（受 0x181 总线字段限制，PC 侧推导口径）：
    活动掩码置位        -> ACTIVE（ECU 侧含待确认/待恢复，总线上不可细分）
    已恢复掩码置位      -> RECOVERED
    无掩码但累计次数>0  -> CLEARED（有记录、已被清除）
    其余                -> NONE（未触发）
"""

from __future__ import annotations

import time
from dataclasses import dataclass, field
from typing import Optional

from can_protocol import (
    DTC_CAN_RX_OVERFLOW,
    DTC_COUNT,
    DTC_NAMES,
    DTC_SIM_INPUT_FAULT,
    DOOR_MASK_ALL,
    LIGHT_HAZARD,
    LIGHT_MASK_ALL,
    LIGHT_TURN_L,
    LIGHT_TURN_R,
    CanFrame,
    DtcFrame,
    StatusFrame,
    decode_dtc,
    decode_status,
)

SCHEMA_VERSION = 1

# ECU 状态超时：超过该时长未收到 0x180 判定离线（500ms 周期的 4 倍）
ECU_OFFLINE_TIMEOUT_MS = 2000

# DTC 显示状态（任务书 §10 六态的 PC 可推导子集）
DTC_STATE_NONE = "NONE"
DTC_STATE_ACTIVE = "ACTIVE"
DTC_STATE_RECOVERED = "RECOVERED"
DTC_STATE_CLEARED = "CLEARED"


@dataclass
class DtcEntry:
    index: int
    name: str
    state: str = DTC_STATE_NONE
    occurrence_count: int = 0


@dataclass
class CanStats:
    rx_frames: int = 0
    rx_status: int = 0
    rx_dtc: int = 0
    rx_unknown: int = 0
    rx_invalid: int = 0  # DLC/字段校验失败
    tx_frames: int = 0
    roll_cnt_last: Optional[int] = None
    roll_lost: int = 0  # 0x180 滚动计数丢失（丢帧）次数
    ecu_timeouts: int = 0


@dataclass
class EcuSnapshot:
    """任务书 §15 统一状态快照（PC 离线阶段新增 mode/fault/health 等显示字段）。"""

    schema_version: int = SCHEMA_VERSION
    timestamp_ms: int = 0
    ecu_online: bool = False
    firmware_version: str = "-"
    mode: int = 0
    fault: int = 0
    health: int = 0
    doors: dict = field(
        default_factory=lambda: {
            "front_left": False,
            "front_right": False,
            "rear_left": False,
            "rear_right": False,
        }
    )
    lights: dict = field(
        default_factory=lambda: {
            "left_indicator": False,
            "right_indicator": False,
            "hazard": False,
        }
    )
    dtcs: list = field(default_factory=list)  # list[DtcEntry]
    can_stats: CanStats = field(default_factory=CanStats)

    def to_dict(self) -> dict:
        return {
            "schema_version": self.schema_version,
            "timestamp_ms": self.timestamp_ms,
            "ecu_online": self.ecu_online,
            "firmware_version": self.firmware_version,
            "mode": self.mode,
            "fault": self.fault,
            "health": self.health,
            "body": {"doors": dict(self.doors), "lights": dict(self.lights)},
            "dtcs": [
                {
                    "index": d.index,
                    "name": d.name,
                    "state": d.state,
                    "occurrence_count": d.occurrence_count,
                }
                for d in self.dtcs
            ],
            "can_stats": dict(self.can_stats.__dict__),
        }


class EcuStateModel:
    """消费 CAN 帧、维护快照。线程不安全，须在单一消费方（如 Qt 桥）内调用。"""

    def __init__(self, now_ms: Optional[int] = None) -> None:
        self._snapshot = EcuSnapshot(
            dtcs=[
                DtcEntry(index=i, name=DTC_NAMES[i]) for i in range(DTC_COUNT)
            ]
        )
        self._now_ms = now_ms if now_ms is not None else time.monotonic_ns() // 1_000_000
        self._last_status_ms: Optional[int] = None
        self._was_online = False

    @property
    def snapshot(self) -> EcuSnapshot:
        return self._snapshot

    # ---- 帧入口 ----

    def on_frame(self, frame: CanFrame, now_ms: Optional[int] = None) -> None:
        """统一帧入口：按 ID 分发，未知 ID 计数忽略（与 ECU 侧口径一致）。

        now_ms：可选外部时钟（测试注入）；缺省用单调时钟。
        """
        stats = self._snapshot.can_stats
        stats.rx_frames += 1
        if frame.can_id == 0x180:
            stats.rx_status += 1
            self._on_status(frame, now_ms)
        elif frame.can_id == 0x181:
            stats.rx_dtc += 1
            self._on_dtc(frame)
        else:
            stats.rx_unknown += 1

    def _on_status(self, frame: CanFrame, now_ms: Optional[int] = None) -> None:
        try:
            st = decode_status(frame.data)
        except ValueError:
            self._snapshot.can_stats.rx_invalid += 1
            return
        now = self._advance_time(now_ms)
        stats = self._snapshot.can_stats
        # 滚动计数校验（0x180 周期发送，+1 回绕）
        if stats.roll_cnt_last is not None:
            expect = (stats.roll_cnt_last + 1) & 0xFF
            if st.roll_cnt != expect:
                stats.roll_lost += 1
        stats.roll_cnt_last = st.roll_cnt

        snap = self._snapshot
        snap.timestamp_ms = now
        snap.ecu_online = True
        snap.firmware_version = st.fw_version
        snap.mode = st.mode
        snap.fault = st.fault
        snap.health = st.health
        snap.doors = {
            "front_left": bool(st.door_mask & 0x01),
            "front_right": bool(st.door_mask & 0x02),
            "rear_left": bool(st.door_mask & 0x04),
            "rear_right": bool(st.door_mask & 0x08),
        }
        snap.lights = {
            "left_indicator": bool(st.light_mask & LIGHT_TURN_L),
            "right_indicator": bool(st.light_mask & LIGHT_TURN_R),
            "hazard": bool(st.light_mask & LIGHT_HAZARD),
        }
        if not self._was_online:
            self._was_online = True

    def _on_dtc(self, frame: CanFrame) -> None:
        try:
            dt = decode_dtc(frame.data)
        except ValueError:
            self._snapshot.can_stats.rx_invalid += 1
            return
        for entry in self._snapshot.dtcs:
            bit = 1 << entry.index
            if dt.active_mask & bit:
                entry.state = DTC_STATE_ACTIVE
            elif dt.recovered_mask & bit:
                entry.state = DTC_STATE_RECOVERED
            elif entry.occurrence_count > 0:
                entry.state = DTC_STATE_CLEARED
            else:
                entry.state = DTC_STATE_NONE
        self._snapshot.dtcs[DTC_SIM_INPUT_FAULT].occurrence_count = dt.cnt_sim
        self._snapshot.dtcs[DTC_CAN_RX_OVERFLOW].occurrence_count = dt.cnt_ovf

    # ---- 超时检测 ----

    def poll_online(self, now_ms: Optional[int] = None) -> bool:
        """周期调用：检查 0x180 超时并刷新 ecu_online。返回当前在线状态。"""
        now = now_ms if now_ms is not None else time.monotonic_ns() // 1_000_000
        snap = self._snapshot
        if self._last_status_ms is not None and snap.ecu_online:
            if now - self._last_status_ms > ECU_OFFLINE_TIMEOUT_MS:
                snap.ecu_online = False
                snap.can_stats.ecu_timeouts += 1
        return snap.ecu_online

    def _advance_time(self, now_ms: Optional[int] = None) -> int:
        now = now_ms if now_ms is not None else time.monotonic_ns() // 1_000_000
        self._last_status_ms = now
        return now
