"""SimEcu 诊断应答 + SIM 端到端联调测试（DiagnosticService + DtcService 全栈）。"""

import pytest

from can_manager import SimEcuBackend
from can_protocol import (
    DID_DOOR,
    DID_FW_VERSION,
    DID_LIGHT,
    DTC_CLEAR_ALL,
    DTC_STATE_ACTIVE,
    DTC_STATE_CLEARED,
    DTC_STATE_NONE,
    DTC_STATE_PENDING_RECOVER,
    DTC_STATE_RECOVERED,
    NRC_BAD_LENGTH,
    NRC_CONDITIONS_NOT_CORRECT,
    NRC_REQUEST_OUT_OF_RANGE,
    NRC_SERVICE_UNSUPPORTED,
    NRC_SUBFUNC_UNSUPPORTED,
    SID_CDTCI,
    SID_NEGATIVE,
    encode_clear_dtc,
    encode_read_did,
    encode_read_dtc,
    encode_read_dtc_count,
)
from diagnostic_service import DiagnosticService
from dtc_service import DtcService
from simulator import SimEcu


def _diag_frames(sim, t):
    """tick 拉帧并返回 0x708 有效载荷列表（解出 PCI）。"""
    out = []
    for f in sim.tick(t):
        if f.can_id == 0x708:
            out.append(f.data[1 : 1 + f.data[0]])
    return out


def _next_rsp(sim, t):
    """推进时钟直到拿到诊断响应（最多 200ms，覆盖 0x14 异步延迟）。"""
    for _ in range(20):
        t += 10
        rsp = _diag_frames(sim, t)
        if rsp:
            return rsp[0], t
    raise AssertionError("no diag response within 200ms")


# ---- SimEcu.on_diag_req（镜像 ECU diag_svc 裁决）----

def test_sim_read_did_door_reflects_state():
    sim = SimEcu(now_ms=0)
    sim.on_ctrl_req(bytes((0, 0, 1, 0)), 10)  # FL 门开
    sim.on_diag_req(bytes((0x03, 0x22, 0x01, 0x00)), 20)
    (payload,) = _diag_frames(sim, 30)
    assert payload == bytes((0x62, 0x01, 0x00, 0x01))


def test_sim_read_did_fw_version():
    sim = SimEcu(now_ms=0)
    sim.on_diag_req(bytes((0x03, 0x22, 0xF1, 0x00)), 10)
    (payload,) = _diag_frames(sim, 20)
    assert payload == bytes((0x62, 0xF1, 0x00, 0x00, 0x03))


def test_sim_read_did_light_mask():
    sim = SimEcu(now_ms=0)
    sim.on_ctrl_req(bytes((2, 0, 1, 0)), 10)  # 双闪开
    sim.on_diag_req(bytes((0x03, 0x22, 0x01, 0x01)), 20)
    (payload,) = _diag_frames(sim, 30)
    assert payload == bytes((0x62, 0x01, 0x01, 0x04))


def test_sim_unknown_did_and_service():
    sim = SimEcu(now_ms=0)
    sim.on_diag_req(bytes((0x03, 0x22, 0x99, 0x99)), 10)
    assert _diag_frames(sim, 20) == [bytes((0x7F, 0x22, NRC_REQUEST_OUT_OF_RANGE))]

    sim.on_diag_req(bytes((0x02, 0x10, 0x00)), 30)
    assert _diag_frames(sim, 40) == [bytes((0x7F, 0x10, NRC_SERVICE_UNSUPPORTED))]


def test_sim_bad_length_rejected():
    sim = SimEcu(now_ms=0)
    sim.on_diag_req(bytes((0x03, 0x22, 0xF1)), 10)  # PCI=3 但载荷只有 2 字节
    assert _diag_frames(sim, 20) == [bytes((0x7F, 0x22, NRC_BAD_LENGTH))]

    sim.on_diag_req(bytes((0x02, 0x14)), 30)  # PCI=2 但只有 1 字节载荷
    assert _diag_frames(sim, 40) == [bytes((0x7F, 0x14, NRC_BAD_LENGTH))]

    sim.on_diag_req(bytes((0x03, 0x19, 0x09, 0x00)), 50)  # 未知子功能
    assert _diag_frames(sim, 60) == [bytes((0x7F, 0x19, NRC_SUBFUNC_UNSUPPORTED))]


def test_sim_dtc_count_and_read():
    sim = SimEcu(now_ms=0)
    sim.on_diag_req(bytes((0x02, 0x19, 0x01)), 10)
    assert _diag_frames(sim, 20) == [bytes((0x59, 0x01, 0x00))]  # 无记录

    sim.on_ctrl_req(bytes((3, 0, 1, 0)), 30)  # 故障注入
    sim.tick(60)
    sim.tick(90)
    sim.tick(120)  # 3 个更新周期去抖 → ACTIVE
    sim.on_diag_req(bytes((0x02, 0x19, 0x01)), 130)
    assert _diag_frames(sim, 140) == [bytes((0x59, 0x01, 0x01))]

    sim.on_diag_req(bytes((0x03, 0x19, 0x02, 0x00)), 150)
    assert _diag_frames(sim, 160) == [bytes((0x59, 0x02, 0x00, DTC_STATE_ACTIVE, 1))]

    sim.on_diag_req(bytes((0x03, 0x19, 0x02, 0x05)), 170)  # 非法 DTC 号
    assert _diag_frames(sim, 180) == [bytes((0x7F, 0x19, NRC_REQUEST_OUT_OF_RANGE))]


def test_sim_clear_active_rejected_async():
    sim = SimEcu(now_ms=0)
    sim.on_ctrl_req(bytes((3, 0, 1, 0)), 10)
    for t in (40, 70, 100):
        sim.tick(t)
    sim.on_diag_req(bytes((0x02, 0x14, 0x00)), 110)  # D0 活动
    # 异步：不立即出现在同一 tick
    assert _diag_frames(sim, 115) == []
    payload, _t = _next_rsp(sim, 115)
    assert payload == bytes((0x7F, SID_CDTCI, NRC_CONDITIONS_NOT_CORRECT))


def test_sim_clear_recovered_then_state_distinguishable():
    sim = SimEcu(now_ms=0)
    sim.on_ctrl_req(bytes((3, 0, 1, 0)), 10)
    for t in (40, 70, 100):
        sim.tick(t)
    sim.on_ctrl_req(bytes((3, 0, 0, 0)), 110)  # 故障解除
    for t in (140, 170, 200, 230):
        sim.tick(t)  # 恢复确认 3 周期（140 转 PEND_RECOV，230 确认 RECOVERED）
    sim.on_diag_req(bytes((0x02, 0x14, 0x00)), 210)
    payload, _t = _next_rsp(sim, 215)
    assert payload == bytes((0x54,))  # 肯定响应

    # 复读：状态=已清除、次数归零——0x19 通道可区分"未触发/已清除"
    sim.on_diag_req(bytes((0x03, 0x19, 0x02, 0x00)), 300)
    assert _diag_frames(sim, 310) == [bytes((0x59, 0x02, 0x00, DTC_STATE_CLEARED, 0))]


def test_sim_clear_no_record_still_positive():
    sim = SimEcu(now_ms=0)
    sim.on_diag_req(bytes((0x02, 0x14, 0x01)), 10)  # D1 从未触发
    payload, _t = _next_rsp(sim, 15)
    assert payload == bytes((0x54,))  # UDS 0x14 语义：无匹配记录仍肯定


def test_sim_clear_all_and_invalid():
    sim = SimEcu(now_ms=0)
    sim.on_diag_req(bytes((0x02, 0x14, 0xFF)), 10)
    payload, _t = _next_rsp(sim, 15)
    assert payload == bytes((0x54,))

    sim.on_diag_req(bytes((0x02, 0x14, 0x05)), 100)
    assert _diag_frames(sim, 110) == [bytes((0x7F, 0x14, NRC_REQUEST_OUT_OF_RANGE))]


# ---- 端到端：SimEcuBackend + DiagnosticService + DtcService ----

def _make_stack():
    # SimEcuBackend.poll_frames 本身即 sim.tick(now_ms)，真实时钟直接可用
    sim = SimEcu(now_ms=0)
    backend = SimEcuBackend(sim)
    diag = DiagnosticService(backend, timeout_ms=300)
    return sim, diag, DtcService(diag)


def test_e2e_read_did_fw_version():
    _, diag, _ = _make_stack()
    rsp = diag.request(encode_read_did(DID_FW_VERSION), timeout_ms=300)
    assert rsp.positive and rsp.data["version"] == "0.3"


def test_e2e_dtc_clear_full_flow():
    import time as _t

    sim, diag, dtc = _make_stack()
    backend = diag._backend

    def run_sim_ms(duration_ms: int, step_ms: int = 20) -> None:
        """按真实时钟节拍推进 SimEcu（时钟保持同步，0x14 延迟回执才可到期）。"""
        end = _t.monotonic_ns() // 1_000_000 + duration_ms
        while _t.monotonic_ns() // 1_000_000 < end:
            backend.poll_frames(_t.monotonic_ns() // 1_000_000)
            _t.sleep(step_ms / 1000.0)

    # 先同步时钟域（sim 构造时 now=0，与真实单调时钟不同域；受控模式静默
    # 计时依赖 0x182 时刻与 tick 同域，先 tick 一次再发首帧控制）
    run_sim_ms(50)

    # 故障注入 → 去抖 3 个更新周期 → ACTIVE
    assert backend.send_ctrl_req(3, 0, 1) == 1
    run_sim_ms(200)

    # 活动 DTC 清除被拒（NRC 0x22）
    result = dtc.clear(0)
    assert not result.ok and "NRC 0x22" in result.detail

    # 解除故障 → 恢复确认 → 清除 → 复读验证通过
    assert backend.send_ctrl_req(3, 0, 0) == 1
    run_sim_ms(200)

    result = dtc.clear(0)
    assert result.ok and result.verified
    assert result.after[0].state_code == DTC_STATE_CLEARED
    assert result.after[0].occurrence_count == 0

    # read_all：D0 已清除、其余未触发——可区分"未触发/已清除"
    records = dtc.read_all()
    assert records[0].state == "CLEARED"
    assert all(r.state == "NONE" for r in records[1:])
    assert dtc.read_count() == 1


def test_e2e_clear_all_verified():
    sim, diag, dtc = _make_stack()
    result = dtc.clear(DTC_CLEAR_ALL)  # 全部无记录 → 肯定 + 验证通过
    assert result.ok and result.verified
    assert len(result.after) == 5
