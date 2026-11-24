"""GUI 诊断面板回归（QtBridge.diagPanel：worker 线程诊断 + 总线锁 + 周期帧回投）。

QCoreApplication 离屏运行（无窗口）：诊断请求在真实 worker 线程收发 SIM 帧，
结果经 Qt 信号排队回 GUI 线程，用 processEvents 驱动投递。
"""

import time

import pytest
from PySide6.QtCore import QCoreApplication

from can_protocol import DID_FW_VERSION
from qt_bridge import create_default_bridge


@pytest.fixture(scope="module")
def qapp():
    app = QCoreApplication.instance()
    if app is None:
        app = QCoreApplication([])
    yield app


@pytest.fixture()
def bridge(qapp):
    b = create_default_bridge()
    yield b
    b.close()


def _spin(app, panel, timeout_s: float = 4.0) -> bool:
    """驱动事件循环直到 worker 完成投递（busy=False），超时返回 False。"""
    deadline = time.monotonic() + timeout_s
    while panel.busy and time.monotonic() < deadline:
        app.processEvents()
        time.sleep(0.01)
    app.processEvents()
    return not panel.busy


def test_read_fw_did(qapp, bridge):
    panel = bridge._diag_panel
    panel.readDid(DID_FW_VERSION)
    assert panel.busy
    assert _spin(qapp, panel)
    assert panel.log, "完成后必须写入结果日志"
    assert panel.log[0]["ok"]
    assert "version=" in panel.log[0]["text"]
    assert "执行中" not in panel.status


def test_dtc_count_read_clear(qapp, bridge):
    panel = bridge._diag_panel
    panel.readDtcCount()
    assert _spin(qapp, panel)
    assert "数量" in panel.log[0]["text"]

    panel.readDtcAll()
    assert _spin(qapp, panel)
    assert panel.log[0]["ok"] and "D0" in panel.log[0]["text"]

    panel.clearDtc(0xFF)   # 无活动 DTC：应受理且复读验证通过
    assert _spin(qapp, panel)
    assert panel.log[0]["ok"], panel.log[0]["text"]
    assert "复读验证通过" in panel.log[0]["text"]


def test_raw_negative_and_invalid(qapp, bridge):
    panel = bridge._diag_panel
    panel.rawRequest("10 01")   # 负向：ECU 会话控制未实现 → NRC 0x11
    assert _spin(qapp, panel)
    entry = panel.log[0]
    assert not entry["ok"] and "NRC 0x11" in entry["text"]

    panel.rawRequest("zz")      # 非法十六进制：worker 内即时拒绝
    assert _spin(qapp, panel)
    assert not panel.log[0]["ok"] and "非法" in panel.log[0]["text"]


def test_diag_poll_does_not_starve_status_frames(qapp, bridge):
    """诊断轮询剥离出的 0x180/0x181 必须回投状态模型（在线不误判、统计不丢）。"""
    panel = bridge._diag_panel
    panel.readDid(DID_FW_VERSION)
    assert _spin(qapp, panel)
    # 等至少一个 500ms 周期帧被诊断轮询剥离后由 GUI 轮询消费
    deadline = time.monotonic() + 1.5
    while time.monotonic() < deadline:
        qapp.processEvents()
        time.sleep(0.02)
    snap = bridge.snapshot
    assert snap["ecu_online"]
    assert snap["can_stats"]["rx_status"] > 0


def test_ota_running_blocks_diag(qapp, bridge):
    panel = bridge._diag_panel
    bridge._ota_running = True
    try:
        panel.readDid(DID_FW_VERSION)
        qapp.processEvents()
        assert not panel.busy
        assert "OTA" in panel.status
    finally:
        bridge._ota_running = False


def test_diag_busy_blocks_ota_start(qapp, bridge):
    panel = bridge._diag_panel
    panel._busy = True        # SIM 响应毫秒级完成，直接置忙验证互斥逻辑（不依赖时序）
    try:
        bridge.startOta("")   # 诊断占用 backend：OTA 必须被拒（空路径本会报错，先到先拒）
        qapp.processEvents()
        assert not bridge.otaRunning
        assert "诊断" in bridge.otaStatus
    finally:
        panel._busy = False


def test_busy_mutex(qapp, bridge):
    panel = bridge._diag_panel
    panel._busy = True        # busy 期间新请求必须被拒且不排队
    try:
        panel.readDtcCount()
        qapp.processEvents()
        assert "未完成" in panel.status
        assert panel.log == []
    finally:
        panel._busy = False
    panel.readDtcCount()      # 解除忙碌后可正常执行
    assert _spin(qapp, panel)
    assert panel.log and panel.log[0]["ok"]
