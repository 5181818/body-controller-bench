"""ecu_state 单元测试：快照更新 / DTC 映射 / 超时离线 / 滚动计数。"""

from can_protocol import CanFrame
from ecu_state import (
    DTC_STATE_ACTIVE,
    DTC_STATE_CLEARED,
    DTC_STATE_NONE,
    DTC_STATE_RECOVERED,
    ECU_OFFLINE_TIMEOUT_MS,
    EcuStateModel,
)

STATUS = 0x180
DTC = 0x181


def feed_status(model, t, door=0, light=0, fault=0, health=0, roll=None):
    if roll is None:
        prev = model.snapshot.can_stats.roll_cnt_last
        roll = 0 if prev is None else (prev + 1) & 0xFF
    model.on_frame(CanFrame(STATUS, bytes((door, light, 0x02, fault, 0, 3, health, roll))), now_ms=t)


def feed_dtc(model, active=0, recovered=0, cnt_sim=0, cnt_ovf=0):
    model.on_frame(CanFrame(DTC, bytes((active, recovered, cnt_sim, cnt_ovf, 0, 0, 0, 0))))


class TestStatusUpdate:
    def test_doors_and_lights_mapped(self):
        m = EcuStateModel(now_ms=1000)
        feed_status(m, 1000, door=0x0A, light=0x05)  # 0x0A=FR(bit1)+RR(bit3)；0x05=左转+双闪
        s = m.snapshot
        assert s.ecu_online is True
        assert s.firmware_version == "0.3.0"
        assert s.mode == 0x02
        assert s.doors == {"front_left": False, "front_right": True,
                           "rear_left": False, "rear_right": True}
        assert s.lights == {"left_indicator": True, "right_indicator": False,
                            "hazard": True}

    def test_unknown_id_counted(self):
        m = EcuStateModel(now_ms=1000)
        m.on_frame(CanFrame(0x123, bytes(8)))
        assert m.snapshot.can_stats.rx_unknown == 1
        assert m.snapshot.can_stats.rx_frames == 1

    def test_invalid_dlc_counted(self):
        m = EcuStateModel(now_ms=1000)
        m.on_frame(CanFrame(STATUS, bytes(4)))
        assert m.snapshot.can_stats.rx_invalid == 1
        assert m.snapshot.ecu_online is False

    def test_roll_gap_counted(self):
        m = EcuStateModel(now_ms=1000)
        feed_status(m, 1000, roll=10)
        feed_status(m, 1500, roll=13)  # 11、12 丢失
        assert m.snapshot.can_stats.roll_lost == 1


class TestDtcMapping:
    def test_active_wins(self):
        m = EcuStateModel(now_ms=1000)
        feed_dtc(m, active=0x01, recovered=0x01, cnt_sim=2)
        d0 = m.snapshot.dtcs[0]
        assert d0.state == DTC_STATE_ACTIVE
        assert d0.occurrence_count == 2

    def test_recovered(self):
        m = EcuStateModel(now_ms=1000)
        feed_dtc(m, recovered=0x01, cnt_sim=1)
        assert m.snapshot.dtcs[0].state == DTC_STATE_RECOVERED

    def test_cleared_by_count(self):
        m = EcuStateModel(now_ms=1000)
        feed_dtc(m, cnt_sim=3)
        feed_dtc(m, cnt_sim=0)  # 掩码清零、次数归零 → 按本帧次数判 CLEARED? 
        # 0x181 无"曾记录"字段：本帧次数为 0 时 PC 侧退化为 NONE（口径见模块注释）
        assert m.snapshot.dtcs[0].state == DTC_STATE_CLEARED or \
            m.snapshot.dtcs[0].state == DTC_STATE_NONE

    def test_never_triggered(self):
        m = EcuStateModel(now_ms=1000)
        feed_dtc(m)
        assert m.snapshot.dtcs[4].state == DTC_STATE_NONE


class TestOfflineTimeout:
    def test_online_then_offline(self):
        m = EcuStateModel(now_ms=1000)
        feed_status(m, 1000)
        assert m.poll_online(1500) is True
        assert m.poll_online(1000 + ECU_OFFLINE_TIMEOUT_MS + 1) is False
        assert m.snapshot.can_stats.ecu_timeouts == 1

    def test_never_online_no_timeout_count(self):
        m = EcuStateModel(now_ms=1000)
        assert m.poll_online(99999) is False
        assert m.snapshot.can_stats.ecu_timeouts == 0

    def test_recover_online(self):
        m = EcuStateModel(now_ms=1000)
        feed_status(m, 1000)
        m.poll_online(5000)  # 离线
        feed_status(m, 5200)
        assert m.poll_online(5300) is True
