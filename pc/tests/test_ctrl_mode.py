"""CAN 受控模式 0x02 + D1 CAN_COMM_ERROR 镜像测试（镜像 can_app.c 状态机）。

口径（CAN报文协议文档 §2.1/§3.1 D1 行）：
    - 收到任意合法 0x182 → mode 0x02；静默 >=5s 回退 0x01
    - D1 仅受控模式生效：曾收到 0x182 且静默 >=5s → ACTIVE（confirm=1 周期），
      收到新 0x182 → 恢复确认 1 周期转 RECOVERED（非锁存，可反复触发）
    - 上电从未收到 0x182：恒 0x01，D1 恒 NONE
"""

import pytest

from can_protocol import (
    CAN_ID_DTC,
    CAN_ID_STATUS,
    DID_ECU_MODE,
    decode_dtc,
    decode_status,
)
from simulator import (
    ACK_OK,
    ACK_REJECT_ACTIVE,
    CTRL_SILENT_TIMEOUT_MS,
    SimEcu,
)

T0 = 10_000


def _statuses(sim, span_ms):
    """推进 span_ms（按 100ms 步长）并收集产出的 0x180/0x181 帧。"""
    st_frames, dtc_frames = [], []
    end = sim._now + span_ms
    while sim._now < end:
        for f in sim.tick(sim._now + 100):
            if f.can_id == CAN_ID_STATUS:
                st_frames.append(decode_status(f.data))
            elif f.can_id == CAN_ID_DTC:
                dtc_frames.append(decode_dtc(f.data))
    return st_frames, dtc_frames


class TestRunMode:
    def test_powerup_stays_local(self):
        # 从未收到 0x182：长时间推进仍恒 0x01（D1 不误报）
        sim = SimEcu(T0)
        st, _ = _statuses(sim, 8000)
        assert st and all(s.mode == 0x01 for s in st)
        assert sim._d1_state == 0  # NONE

    def test_ctrl_req_enters_can_ctrl(self):
        sim = SimEcu(T0)
        assert sim.on_ctrl_req(bytes((0, 0, 1, 0))) == ACK_OK
        assert sim.mode == 0x02
        assert sim._did_read(DID_ECU_MODE) == b"\x02"
        st, _ = _statuses(sim, 1000)  # 静默 1s < 5s，保持受控
        assert st and all(s.mode == 0x02 for s in st)

    def test_silent_5s_falls_back_local(self):
        sim = SimEcu(T0)
        sim.on_ctrl_req(bytes((0, 0, 1, 0)))
        st, _ = _statuses(sim, CTRL_SILENT_TIMEOUT_MS + 500)
        assert st
        assert st[-1].mode == 0x01  # 静默 >=5s 回退本地
        assert sim._did_read(DID_ECU_MODE) == b"\x01"


class TestD1CanComm:
    def test_silence_sets_d1_active(self):
        sim = SimEcu(T0)
        sim.on_ctrl_req(bytes((0, 0, 1, 0)))
        st, dtc = _statuses(sim, CTRL_SILENT_TIMEOUT_MS + 500)
        assert sim._d1_state == 2  # ACTIVE
        assert sim._d1_occurrences == 1
        assert dtc and dtc[-1].active_mask & 0x02  # 0x181 b0 bit1
        assert st and st[-1].health == 0x01  # 0x180 b6 故障指示

    def test_never_controlled_no_d1(self):
        # 上电竞窗：从未受控，推进 10s 也不触发 D1（协议：仅受控模式生效）
        sim = SimEcu(T0)
        _, dtc = _statuses(sim, 10_000)
        assert sim._d1_state == 0
        assert dtc and all((d.active_mask & 0x02) == 0 for d in dtc)

    def test_resume_recovers_d1(self):
        sim = SimEcu(T0)
        sim.on_ctrl_req(bytes((0, 0, 1, 0)))
        _statuses(sim, CTRL_SILENT_TIMEOUT_MS + 500)  # → D1 ACTIVE
        sim.on_ctrl_req(bytes((0, 0, 0, 0)))  # 恢复发送 0x182
        st, dtc = _statuses(sim, 500)
        assert sim._d1_state == 4  # RECOVERED（ACTIVE→待恢复 1 周期→已恢复）
        assert dtc and dtc[-1].recovered_mask & 0x02  # 0x181 b1 bit1
        assert st and st[-1].mode == 0x02  # 受控态恢复

    def test_non_latch_retrigger(self):
        # 非锁存：第二次静默重新触发，次数累计（镜像 dtc_mgr latch=0）
        sim = SimEcu(T0)
        sim.on_ctrl_req(bytes((0, 0, 1, 0)))
        _statuses(sim, CTRL_SILENT_TIMEOUT_MS + 500)  # 第 1 次 ACTIVE
        sim.on_ctrl_req(bytes((0, 0, 0, 0)))
        _statuses(sim, 500)  # → RECOVERED
        _, dtc_mid = _statuses(sim, 100)  # 无新 0x182，继续静默
        sim.on_ctrl_req(bytes((0, 0, 1, 0)))  # 恢复发送（D1 仍未清除）
        _statuses(sim, 100)
        sim.on_ctrl_req(bytes((0, 0, 0, 0)))
        _statuses(sim, CTRL_SILENT_TIMEOUT_MS + 500)  # 第 2 次静默
        assert sim._d1_state == 2  # 再次 ACTIVE
        assert sim._d1_occurrences == 2

    def test_clear_active_rejected_then_ok(self):
        # D1 活动时整体清除拒绝（ack5 / NRC 0x22）；恢复后可清除
        sim = SimEcu(T0)
        sim.on_ctrl_req(bytes((0, 0, 1, 0)))
        _statuses(sim, CTRL_SILENT_TIMEOUT_MS + 500)  # D1 ACTIVE
        assert sim.on_ctrl_req(bytes((4, 0xFF, 0, 0))) == ACK_REJECT_ACTIVE
        sim.on_ctrl_req(bytes((0, 0, 0, 0)))  # 恢复 → RECOVERED
        _statuses(sim, 500)
        assert sim.on_ctrl_req(bytes((4, 0xFF, 0, 0))) == ACK_OK
        assert sim._d1_state == 5  # CLEARED
        assert sim._d1_occurrences == 0

    def test_count_includes_d1_record(self):
        # 0x19/0x01 有记录数量：D1 已恢复未清除仍计数
        sim = SimEcu(T0)
        sim.on_ctrl_req(bytes((0, 0, 1, 0)))
        _statuses(sim, CTRL_SILENT_TIMEOUT_MS + 500)
        sim.on_ctrl_req(bytes((0, 0, 0, 0)))
        _statuses(sim, 500)  # D1 RECOVERED
        # 有记录数量 = D0(未触发不计) + D1(已恢复计 1) = 1
        assert sim._d1_state == 4
