"""PcanBackend 无硬件单测：假 DLL 注入，验证收发/ACK 匹配/生命周期。

真实硬件验证（总线回环、与 ECU 互通）在适配器接入后另行实测，
本文件只覆盖无硬件即可判定的纯逻辑。
"""

from __future__ import annotations

import ctypes
import time
from ctypes import byref

import pytest

from pcan_backend import PcanBackend, PcanBackendError, TPCANMsg, TPCANTimestamp


class FakePcanDll:
    """假 PCAN-Basic DLL：记录写入帧，按脚本回放接收帧。

    CAN_Read 每次调用从 _rx_script 弹出一条 (id, data)；空则回 QRCVEMPTY。
    后端经 byref() 传参（CArgObject 无 .contents），用 _obj 属性解包真实结构体。
    """

    QRCVEMPTY = 0x00020
    OK = 0x0

    def __init__(self, init_status: int = 0) -> None:
        self.init_status = init_status
        self.uninit_called = False
        self.written: list = []          # [(id, bytes)]
        self._rx_script: list = []       # [(id, bytes)] 按序回放
        self._rx_lock = __import__("threading").Lock()

    @staticmethod
    def _deref(ptr):
        return getattr(ptr, "_obj", ptr)

    def feed_rx(self, can_id: int, data: bytes) -> None:
        with self._rx_lock:
            self._rx_script.append((can_id, data))

    # ---- PCAN-Basic API 形状 ----

    def CAN_Initialize(self, channel, baud, hwtype, ioport, interrupt):
        return self.init_status

    def CAN_Uninitialize(self, channel):
        self.uninit_called = True
        return self.OK

    def CAN_Reset(self, channel):
        return self.OK

    def CAN_Write(self, channel, msg_ptr):
        msg = self._deref(msg_ptr)
        dlc = min(msg.len, 8)
        self.written.append((int(msg.id), bytes(msg.data[:dlc])))
        return self.OK

    def CAN_Read(self, channel, msg_ptr, ts_ptr):
        with self._rx_lock:
            if not self._rx_script:
                return self.QRCVEMPTY
            can_id, data = self._rx_script.pop(0)
        msg: TPCANMsg = self._deref(msg_ptr)
        msg.id = can_id
        msg.msgtype = 0
        msg.len = len(data)
        for i, b in enumerate(data):
            msg.data[i] = b
        ts: TPCANTimestamp = self._deref(ts_ptr)
        ts.millis = 0
        ts.micros = 0
        return self.OK


def _drain(backend) -> list:
    return backend.poll_frames(0)


def _make_backend(**kwargs) -> tuple:
    dll = FakePcanDll()
    backend = PcanBackend(dll=dll, ack_timeout_ms=kwargs.pop("ack_timeout_ms", 300), **kwargs)
    return backend, dll


# ---- 构造 / 生命周期 ----

def test_init_failure_raises_with_status():
    dll = FakePcanDll(init_status=0x04000)  # ILLHANDLE：适配器未接入
    with pytest.raises(PcanBackendError) as exc:
        PcanBackend(dll=dll)
    assert "0x00004000" in str(exc.value)


def test_close_uninitializes_channel():
    backend, dll = _make_backend()
    backend.close()
    assert dll.uninit_called


# ---- RX 路径 ----

def test_rx_frames_available_via_poll_with_hw_source():
    backend, dll = _make_backend()
    dll.feed_rx(0x180, bytes(8))
    dll.feed_rx(0x181, bytes(8))
    # RX 线程异步搬运，轮询等待
    deadline = time.monotonic() + 2.0
    frames = []
    while time.monotonic() < deadline and len(frames) < 2:
        frames.extend(_drain(backend))
        if len(frames) < 2:
            time.sleep(0.01)
    ids = sorted(f.can_id for f in frames)
    assert ids == [0x180, 0x181]
    assert all(f.source == "HW" for f in frames)
    backend.close()


# ---- 0x182 控制：ACK 同步匹配 ----

def test_send_ctrl_req_returns_matching_ack():
    backend, dll = _make_backend()
    # 延迟回放 ACK（模拟 ECU 裁决后回帧）：type0 idx1 val=ack1 seq=1
    dll.feed_rx(0x182, bytes((0, 1, 1, 1)))
    ack = backend.send_ctrl_req(0, 1, 1)
    assert ack == 1
    assert dll.written and dll.written[0][0] == 0x182
    assert dll.written[0][1] == bytes((0, 1, 1, 1))
    backend.close()


def test_send_ctrl_req_reject_conflict_ack4():
    backend, dll = _make_backend()
    dll.feed_rx(0x182, bytes((1, 0, 4, 1)))  # 双闪期间转向请求 -> ack4
    assert backend.send_ctrl_req(1, 0, 1) == 4
    backend.close()


def test_send_ctrl_req_timeout_returns_zero():
    backend, dll = _make_backend(ack_timeout_ms=60)
    started = time.monotonic()
    assert backend.send_ctrl_req(0, 0, 1) == 0  # 无 ACK 回帧
    assert time.monotonic() - started >= 0.05
    backend.close()


def test_send_ctrl_req_stale_acks_dropped_not_matched():
    backend, dll = _make_backend()
    dll.feed_rx(0x182, bytes((0, 0, 1, 200)))  # 过期 seq 的 ACK
    dll.feed_rx(0x182, bytes((0, 0, 1, 1)))    # 匹配 seq=1（首个请求 seq 自增为 1）
    assert backend.send_ctrl_req(0, 0, 1) == 1
    backend.close()


def test_send_ctrl_req_invalid_type_returns_zero_without_tx():
    backend, dll = _make_backend()
    assert backend.send_ctrl_req(9, 0, 1) == 0  # encode_ctrl_req 越界
    assert dll.written == []
    backend.close()


# ---- 诊断 / OTA 透传 ----

def test_send_diag_req_encodes_sf_pci():
    backend, dll = _make_backend()
    assert backend.send_diag_req(bytes((0x22, 0xF1, 0x00))) is True
    assert dll.written[0][0] == 0x700
    assert dll.written[0][1] == bytes((3, 0x22, 0xF1, 0x00))  # PCI=3 + 载荷
    backend.close()


def test_send_diag_req_rejects_overlength():
    backend, dll = _make_backend()
    assert backend.send_diag_req(bytes(8)) is False  # 载荷 >7B，多帧不支持
    assert dll.written == []
    backend.close()


def test_send_ota_req_passes_raw_frame():
    backend, dll = _make_backend()
    data = bytes((0x01,)) + bytes(range(7))  # BEGIN，DLC=8
    assert backend.send_ota_req(data) is True
    assert dll.written[0][0] == 0x190
    assert dll.written[0][1] == data
    backend.close()


def test_send_ota_req_rejects_bad_length():
    backend, dll = _make_backend()
    assert backend.send_ota_req(bytes(9)) is False
    assert backend.send_ota_req(b"") is False
    backend.close()


# ---- 诊断闭环（PcanBackend + DiagnosticService 全链路）----

def test_diag_roundtrip_over_pcan_backend():
    from can_protocol import CAN_ID_DIAG_RSP
    from diagnostic_service import DiagnosticService

    backend, dll = _make_backend()
    diag = DiagnosticService(backend, timeout_ms=1500)

    def responder():
        # 后台线程模拟 ECU：收到 0x700 后回 0x708 正向响应（62 F1 00 01 00）
        deadline = time.monotonic() + 1.5
        while time.monotonic() < deadline:
            for can_id, data in list(dll.written):
                if can_id == 0x700 and len(data) >= 4 and data[0] == 3 and data[1:4] == b"\x22\xf1\x00":
                    dll.feed_rx(CAN_ID_DIAG_RSP, bytes((5, 0x62, 0xF1, 0x00, 1, 0)))
                    return
            time.sleep(0.005)

    import threading

    t = threading.Thread(target=responder, daemon=True)
    t.start()
    rsp = diag.request(bytes((0x22, 0xF1, 0x00)))
    assert rsp.positive and rsp.data["version"] == "1.0"
    backend.close()
