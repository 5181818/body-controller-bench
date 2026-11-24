"""PC 端 OTA 服务测试（离线 SIM，无硬件参与）。

覆盖：Intel HEX 解析/对齐、完整升级流程、SIM 侧 SHA 拒绝、BEGIN 长度校验。
注意：SIM 验证不等于实机验证（W25Q 落盘/复位安装/回滚需硬件，见测试记录.md）。
"""

import hashlib

import pytest

from firmware import FirmwareError, load_hex
from ota_protocol import (
    OTA_CMD_BEGIN,
    OTA_CMD_DATA,
    OTA_CMD_END,
    OTA_CMD_SHA,
    OTA_RES_ERR_LEN,
    OTA_RES_ERR_SHA,
    OTA_RES_OK,
    decode_ack,
    encode_begin,
    encode_data,
    encode_end,
    encode_sha,
)
from ota_service import OtaError, OtaService
from simulator import SimEcu
from can_manager import SimEcuBackend
from can_protocol import CAN_ID_OTA_UP

APP_BASE = 0x08020000


def _rec(addr: int, rtype: int, payload: bytes) -> str:
    rec = bytes((len(payload), (addr >> 8) & 0xFF, addr & 0xFF, rtype)) + payload
    chk = (-sum(rec)) & 0xFF
    return ":" + (rec + bytes((chk,))).hex().upper()


def _make_hex(base: int, data: bytes) -> str:
    lines = [_rec(0, 0x04, bytes(((base >> 24) & 0xFF, (base >> 16) & 0xFF)))]
    low = base & 0xFFFF
    for i in range(0, len(data), 16):
        lines.append(_rec(low + i, 0x00, data[i : i + 16]))
    lines.append(":00000001FF")
    return "\n".join(lines)


def _make_backend() -> tuple:
    sim = SimEcu(now_ms=0)
    return sim, SimEcuBackend(sim)


def _drain_ota_acks(sim: SimEcu, now_ms: int) -> list:
    return [decode_ack(f.data) for f in sim.tick(now_ms) if f.can_id == CAN_ID_OTA_UP]


def test_hex_parse_and_align(tmp_path):
    data = bytes(range(37))              # 37 字节，非 4 对齐
    path = tmp_path / "app.hex"
    path.write_text(_make_hex(APP_BASE, data), encoding="utf-8")

    image = load_hex(str(path))
    assert image.base == APP_BASE
    assert image.length == 37
    assert image.aligned_length == 40
    assert image.aligned_data[37:] == b"\xFF\xFF\xFF"
    assert image.aligned_sha256 == hashlib.sha256(image.aligned_data).digest()


def test_hex_wrong_base_rejected(tmp_path):
    path = tmp_path / "boot.hex"
    path.write_text(_make_hex(0x08000000, b"\x00" * 8), encoding="utf-8")
    with pytest.raises(FirmwareError):
        load_hex(str(path))


def test_ota_flow_ok_sim():
    """完整流程：10 帧（8+2）走完 BEGIN/DATA/SHA/END，SIM 校验通过。"""
    sim, backend = _make_backend()
    image_data = bytes((i * 7) & 0xFF for i in range(40))
    from firmware import FirmwareImage

    proc = OtaService(backend, timeout_ms=50, begin_timeout_ms=200, end_timeout_ms=200)
    ack = proc.program(FirmwareImage(base=APP_BASE, data=image_data), fw_version=0x0102)

    assert ack.ok and ack.result == OTA_RES_OK
    assert ack.rx_bytes == 40
    assert sim._ota_ready is True
    assert bytes(sim._ota_buf) == image_data


def test_sim_rejects_bad_sha():
    """SIM 侧镜像 ota_task.c：摘要不符时 END 回 ERR_SHA。"""
    sim, _backend = _make_backend()
    sim.on_ota_req(encode_begin(8, 1), now_ms=0)
    sim.on_ota_req(encode_data(0, b"\x11\x22\x33\x44"), now_ms=0)
    sim.on_ota_req(encode_data(4, b"\x55\x66\x77\x88"), now_ms=0)
    for frame in encode_sha(b"\x00" * 32):        # 故意错误摘要
        sim.on_ota_req(frame, now_ms=0)
    sim.on_ota_req(encode_end(), now_ms=0)

    acks = _drain_ota_acks(sim, now_ms=1)
    end_ack = [a for a in acks if a.cmd == OTA_CMD_END][-1]
    assert end_ack.result == OTA_RES_ERR_SHA
    assert sim._ota_ready is False


def test_sim_rejects_bad_begin_len():
    sim, _backend = _make_backend()
    sim.on_ota_req(encode_begin(0x00100000, 1), now_ms=0)   # 超过 896KB 上限
    acks = _drain_ota_acks(sim, now_ms=1)
    assert acks[-1].cmd == OTA_CMD_BEGIN
    assert acks[-1].result == OTA_RES_ERR_LEN


def test_sim_hole_repair_contiguous_watermark():
    """丢帧（洞）场景：超前帧不回 ACK、水位不虚高；整窗重发补洞后 END 通过。

    镜像实机 bxCAN 满队 ACK 后丢帧 -> 高水位口径漏检洞（2026-11-23 END SHA
    不符根因）的修复：连续覆盖水位 + 超前帧位图。
    """
    sim, _backend = _make_backend()
    payload = [bytes(((i * 4 + j) & 0xFF) for j in range(4)) for i in range(8)]
    sim.on_ota_req(encode_begin(32, 1), now_ms=0)
    # 窗口第 3 帧（off=8）被丢弃，其余 7 帧到达（4..8 为超前帧）
    for i in (0, 1, 3, 4, 5, 6, 7):
        sim.on_ota_req(encode_data(i * 4, payload[i]), now_ms=0)
    acks = [a for a in _drain_ota_acks(sim, now_ms=1) if a.cmd == OTA_CMD_DATA]
    assert acks == []                    # 窗口未补齐：无任何 OK ACK
    assert sim._ota_rx_max == 8          # 连续水位停在洞前，不含超前部分
    # PC 停等超时整窗重发：洞被补上，水位跨过 32B 窗口边界回 ACK
    for i in range(8):
        sim.on_ota_req(encode_data(i * 4, payload[i]), now_ms=0)
    acks = [a for a in _drain_ota_acks(sim, now_ms=2)
            if a.cmd == OTA_CMD_DATA and a.result == OTA_RES_OK]
    assert acks[-1].rx_bytes == 32       # 重发重复帧补 ACK，值=连续水位
    assert sim._ota_rx_max == 32
    # 补洞后 END 校验通过
    digest = hashlib.sha256(bytes(sim._ota_buf)).digest()
    for frame in encode_sha(digest):
        sim.on_ota_req(frame, now_ms=2)
    sim.on_ota_req(encode_end(), now_ms=2)
    end_ack = [a for a in _drain_ota_acks(sim, now_ms=3) if a.cmd == OTA_CMD_END][-1]
    assert end_ack.result == OTA_RES_OK
    assert sim._ota_ready is True


def test_service_raises_when_ecu_rejects_begin():
    """BEGIN 被拒时抛 OtaError 且不继续下发。"""
    sim, backend = _make_backend()
    from firmware import FirmwareImage

    class _RejectBegin(SimEcuBackend):
        def send_ota_req(self, data: bytes) -> bool:
            if data and data[0] == OTA_CMD_BEGIN:
                data = bytes((OTA_CMD_BEGIN, 0, 0, 0, 0, 0, 0, 0))  # len=0 必被拒
            return super().send_ota_req(data)

    proc = OtaService(_RejectBegin(sim), timeout_ms=50, begin_timeout_ms=100)
    with pytest.raises(OtaError):
        proc.program(FirmwareImage(base=APP_BASE, data=b"\x00" * 16))
