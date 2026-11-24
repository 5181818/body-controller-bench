"""can_protocol 单元测试：解码/编码 + 校验拒绝。"""

import pytest

from can_protocol import (
    CAN_ID_STATUS,
    CanDecodeError,
    DtcFrame,
    StatusFrame,
    decode_dtc,
    decode_status,
    encode_ctrl_req,
)


class TestDecodeStatus:
    def test_normal_frame(self):
        # FL 开、右转向开、CAN 受控、故障、v0.3、健康 OK
        st = decode_status(bytes((0x01, 0x02, 0x02, 0x01, 0, 3, 0x00, 0x7F)))
        assert isinstance(st, StatusFrame)
        assert st.door_mask == 0x01
        assert st.light_mask == 0x02
        assert st.mode == 0x02
        assert st.fault == 1
        assert st.fw_version == "0.3.0"
        assert st.roll_cnt == 0x7F

    def test_short_dlc_rejected(self):
        with pytest.raises(CanDecodeError):
            decode_status(bytes(4))

    def test_long_dlc_rejected(self):
        with pytest.raises(CanDecodeError):
            decode_status(bytes(9))

    def test_invalid_mode_rejected(self):
        with pytest.raises(CanDecodeError):
            decode_status(bytes((0, 0, 0x03, 0, 0, 0, 0, 0)))

    def test_invalid_fault_rejected(self):
        with pytest.raises(CanDecodeError):
            decode_status(bytes((0, 0, 0x01, 2, 0, 0, 0, 0)))

    def test_masks_clamped(self):
        # 越界位被清零，不抛异常（无效帧容错）
        st = decode_status(bytes((0xF0, 0xF8, 0x01, 0, 0, 0, 0, 0)))
        assert st.door_mask == 0x00
        assert st.light_mask == 0x00


class TestDecodeDtc:
    def test_normal_frame(self):
        dt = decode_dtc(bytes((0x01, 0x00, 5, 0, 0, 0, 0, 0x10)))
        assert isinstance(dt, DtcFrame)
        assert dt.active_mask == 0x01
        assert dt.recovered_mask == 0x00
        assert dt.cnt_sim == 5
        assert dt.cnt_ovf == 0
        assert dt.roll_cnt == 0x10

    def test_bad_dlc_rejected(self):
        with pytest.raises(CanDecodeError):
            decode_dtc(bytes(3))

    def test_reserved_bits_clamped(self):
        dt = decode_dtc(bytes((0xFF, 0xFF, 0, 0, 0, 0, 0, 0)))
        assert dt.active_mask == 0x1F
        assert dt.recovered_mask == 0x1F


class TestEncodeCtrlReq:
    def test_door_open(self):
        assert encode_ctrl_req(0, 0, 1, 1) == bytes((0, 0, 1, 1))

    def test_clear_all(self):
        assert encode_ctrl_req(4, 0xFF, 0, 2) == bytes((4, 0xFF, 0, 2))

    def test_flash_inject_mask(self):
        # type5 Flash 注入（O9）：value 为 W25Q 注入掩码，允许 0..0x07
        assert encode_ctrl_req(5, 0, 0x03, 3) == bytes((5, 0, 0x03, 3))
        assert encode_ctrl_req(5, 0, 0x04, 4) == bytes((5, 0, 0x04, 4))

    @pytest.mark.parametrize("args", [
        (6, 0, 1, 0),      # type 越界（0..5，5=Flash 注入）
        (-1, 0, 1, 0),     # type 负
        (0, -1, 1, 0),     # index 负（index 0..255 合法域含 0xFF=清全部，语义层校验属 ECU 侧）
        (0, 0, 2, 0),      # value 越界
        (5, 0, 8, 0),      # type5 value 掩码越界（>0x07）
        (0, 0, 1, 256),    # seq 越界
    ])
    def test_invalid_params_rejected(self, args):
        with pytest.raises(ValueError):
            encode_ctrl_req(*args)


def test_frame_sim_source():
    from can_protocol import CanFrame
    f = CanFrame(CAN_ID_STATUS, bytes(8))
    assert f.source == "SIM"
