"""simulator 单元测试：控制裁决（双闪冲突/清除语义）+ 周期帧产出 + 全链路闭环。"""

import pytest

from can_protocol import (
    CAN_ID_DTC,
    CAN_ID_STATUS,
    CTRL_TYPE_DTC_CLEAR,
    CTRL_TYPE_DOOR,
    CTRL_TYPE_FAULT_INJECT,
    CTRL_TYPE_FLASH_INJECT,
    CTRL_TYPE_HAZARD,
    CTRL_TYPE_TURN,
    decode_dtc,
    decode_status,
)
from ecu_state import DTC_STATE_ACTIVE, DTC_STATE_CLEARED, DTC_STATE_NONE, DTC_STATE_RECOVERED, EcuStateModel
from simulator import (
    ACK_OK,
    ACK_REJECT_ACTIVE,
    ACK_REJECT_CONFLICT,
    ACK_REJECT_PARAM,
    SimEcu,
)

T0 = 10_000


class TestCtrlRules:
    def test_door_toggle(self):
        sim = SimEcu(T0)
        assert sim.on_ctrl_req(bytes((0, 0, 1, 0))) == ACK_OK
        assert sim.doors[0] is True

    def test_flash_inject_mask_ack(self):
        # O9 type5：SIM 无真实 flash，掩码合法回 ack1、越界回 ack3（REJECT_PARAM）
        sim = SimEcu(T0)
        assert sim.on_ctrl_req(bytes((CTRL_TYPE_FLASH_INJECT, 0, 0x03, 0))) == ACK_OK
        assert sim.on_ctrl_req(bytes((CTRL_TYPE_FLASH_INJECT, 0, 0x07, 0))) == ACK_OK
        assert sim.on_ctrl_req(bytes((CTRL_TYPE_FLASH_INJECT, 0, 0x00, 0))) == ACK_OK
        assert sim.on_ctrl_req(bytes((CTRL_TYPE_FLASH_INJECT, 0, 0x08, 0))) == ACK_REJECT_PARAM
        assert sim.mode == 0x02  # CAN 受控

    def test_hazard_conflict_rejects_turn(self):
        sim = SimEcu(T0)
        assert sim.on_ctrl_req(bytes((2, 0, 1, 0))) == ACK_OK  # 双闪开
        assert sim.turn_l is False and sim.turn_r is False
        assert sim.on_ctrl_req(bytes((1, 0, 1, 0))) == ACK_REJECT_CONFLICT  # 左转被拒
        assert sim.turn_l is False
        assert sim.on_ctrl_req(bytes((2, 0, 0, 0))) == ACK_OK  # 双闪关

    def test_bad_dlc_ignored(self):
        sim = SimEcu(T0)
        assert sim.on_ctrl_req(bytes(3)) == 0


class TestClearSemantics:
    """镜像实机规则：只清有记录的 DTC；活动拒绝。"""

    def _make_recovered(self, sim):
        sim.on_ctrl_req(bytes((3, 0, 1, 0)))  # 注入
        for _ in range(3):
            sim.tick(sim._now + 100)  # 3 周期去抖 → ACTIVE
        sim.on_ctrl_req(bytes((3, 0, 0, 0)))  # 解除
        for _ in range(4):  # 首个 tick 完成状态迁移（计数不+1），后 3 个 tick 确认
            sim.tick(sim._now + 100)  # 3 周期 → RECOVERED

    def test_clear_recovered_ok(self):
        sim = SimEcu(T0)
        self._make_recovered(sim)
        assert sim._d0_state == 4  # RECOVERED
        assert sim._d0_occurrences == 1
        assert sim.on_ctrl_req(bytes((4, 0xFF, 0, 0))) == ACK_OK
        assert sim._d0_state == 5  # CLEARED
        assert sim._d0_occurrences == 0

    def test_clear_active_rejected(self):
        sim = SimEcu(T0)
        sim.on_ctrl_req(bytes((3, 0, 1, 0)))
        for _ in range(3):
            sim.tick(sim._now + 100)
        assert sim._d0_state == 2  # ACTIVE
        assert sim.on_ctrl_req(bytes((4, 0xFF, 0, 0))) == ACK_REJECT_ACTIVE

    def test_clear_never_triggered_stays_none(self):
        sim = SimEcu(T0)
        assert sim.on_ctrl_req(bytes((4, 0xFF, 0, 0))) == ACK_OK
        assert sim._d0_state == 0  # NONE，未被"清除"污染


class TestFrameOutput:
    def test_periodic_frames_with_sim_tag(self):
        sim = SimEcu(T0)
        frames = sim.tick(T0 + 500)
        ids = [f.can_id for f in frames]
        assert CAN_ID_STATUS in ids and CAN_ID_DTC in ids
        for f in frames:
            assert f.source == "SIM"

    def test_roll_counters_increment(self):
        sim = SimEcu(T0)
        frames1 = sim.tick(T0 + 500)
        roll1 = decode_status([f for f in frames1 if f.can_id == CAN_ID_STATUS][0].data).roll_cnt
        frames2 = sim.tick(T0 + 1000)
        roll2 = decode_status([f for f in frames2 if f.can_id == CAN_ID_STATUS][0].data).roll_cnt
        assert roll2 == (roll1 + 1) & 0xFF

    def test_health_bit_when_active(self):
        sim = SimEcu(T0)
        sim.on_ctrl_req(bytes((3, 0, 1, 0)))
        for _ in range(4):
            sim.tick(sim._now + 100)
        frames = sim.tick(sim._now + 500)
        st = decode_status([f for f in frames if f.can_id == CAN_ID_STATUS][0].data)
        assert st.fault == 1
        assert st.health == 0x01


class TestClosedLoop:
    """全链路：SimEcu → EcuStateModel（离线回环等价验证）。"""

    def _advance(self, sim, model, ms):
        for f in sim.tick(ms):
            model.on_frame(f)
        model.poll_online(ms)

    def test_door_request_reflected_in_snapshot(self):
        sim = SimEcu(T0)
        model = EcuStateModel(now_ms=T0)
        self._advance(sim, model, T0 + 500)
        assert model.snapshot.ecu_online
        sim.on_ctrl_req(bytes((CTRL_TYPE_DOOR, 1, 1, 0)))
        self._advance(sim, model, T0 + 1000)
        assert model.snapshot.doors["front_right"] is True

    def test_fault_inject_recover_clear_full_cycle(self):
        sim = SimEcu(T0)
        model = EcuStateModel(now_ms=T0)
        self._advance(sim, model, T0 + 500)

        # 注入 → 去抖后 ACTIVE
        assert sim.on_ctrl_req(bytes((CTRL_TYPE_FAULT_INJECT, 0, 1, 0))) == ACK_OK
        for t in range(1, 6):
            self._advance(sim, model, T0 + 500 + t * 100)
        assert model.snapshot.dtcs[0].state == DTC_STATE_ACTIVE
        assert model.snapshot.fault == 1

        # 活动 → 清除被拒
        assert sim.on_ctrl_req(bytes((CTRL_TYPE_DTC_CLEAR, 0xFF, 0, 0))) == ACK_REJECT_ACTIVE

        # 解除 → RECOVERED
        sim.on_ctrl_req(bytes((CTRL_TYPE_FAULT_INJECT, 0, 0, 0)))
        for t in range(6, 12):
            self._advance(sim, model, T0 + 500 + t * 100)
        assert model.snapshot.dtcs[0].state == DTC_STATE_RECOVERED

        # 清除 → CLEARED、次数归零、掩码清空
        assert sim.on_ctrl_req(bytes((CTRL_TYPE_DTC_CLEAR, 0xFF, 0, 0))) == ACK_OK
        self._advance(sim, model, T0 + 500 + 2000)
        d0 = model.snapshot.dtcs[0]
        assert d0.state == DTC_STATE_CLEARED
        assert d0.occurrence_count == 0
        dt = decode_dtc(
            [f for f in sim.tick(T0 + 6000) if f.can_id == CAN_ID_DTC][0].data
        )
        assert dt.active_mask == 0 and dt.recovered_mask == 0
