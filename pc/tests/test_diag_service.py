"""诊断协议编解码 + DiagnosticService 解析/超时/冲突测试（离线，无硬件）。"""

import pytest

from can_protocol import (
    CAN_ID_DIAG_RSP,
    CanDecodeError,
    CanFrame,
    DID_DOOR,
    DID_FW_VERSION,
    DTC_CLEAR_ALL,
    DTC_STATE_CLEARED,
    NRC_BAD_LENGTH,
    NRC_CONDITIONS_NOT_CORRECT,
    NRC_REQUEST_OUT_OF_RANGE,
    SID_CDTCI,
    SID_NEGATIVE,
    SID_RDBI,
    SID_RDTCI,
    DiagResponse,
    decode_diag_sf,
    encode_clear_dtc,
    encode_diag_sf,
    encode_read_did,
    encode_read_dtc,
    encode_read_dtc_count,
)
from diagnostic_service import DiagTimeoutError, DiagnosticService


# ---- 请求构造（字节级对照 App/diag_svc.h 协议表）----

def test_encode_read_did_bytes():
    assert encode_read_did(DID_FW_VERSION) == bytes((0x22, 0xF1, 0x00))
    assert encode_read_did(DID_DOOR) == bytes((0x22, 0x01, 0x00))


def test_encode_read_dtc_count_bytes():
    assert encode_read_dtc_count() == bytes((0x19, 0x01))


def test_encode_read_dtc_bytes():
    assert encode_read_dtc(0) == bytes((0x19, 0x02, 0x00))
    with pytest.raises(ValueError):
        encode_read_dtc(5)


def test_encode_clear_dtc_bytes():
    assert encode_clear_dtc(0) == bytes((0x14, 0x00))
    assert encode_clear_dtc(DTC_CLEAR_ALL) == bytes((0x14, 0xFF))
    with pytest.raises(ValueError):
        encode_clear_dtc(5)


# ---- SF 编解码 ----

def test_diag_sf_roundtrip():
    payload = bytes((0x22, 0xF1, 0x00))
    frame = encode_diag_sf(payload)
    assert frame[0] == 3
    assert decode_diag_sf(frame) == payload


def test_diag_sf_rejects_empty_and_too_long():
    with pytest.raises(ValueError):
        encode_diag_sf(b"")
    with pytest.raises(ValueError):
        encode_diag_sf(bytes(8))


def test_decode_diag_sf_rejects_multiframe_and_truncated():
    with pytest.raises(CanDecodeError):
        decode_diag_sf(bytes((0x10, 0x00, 0x07)))  # FF 首帧
    with pytest.raises(CanDecodeError):
        decode_diag_sf(bytes((0x00,)))  # 空载荷
    with pytest.raises(CanDecodeError):
        decode_diag_sf(bytes((0x05, 0x62, 0xF1)))  # DLC 不足


def test_decode_diag_sf_ignores_padding():
    payload = decode_diag_sf(bytes((0x02, 0x19, 0x01, 0x00, 0x00)))
    assert payload == bytes((0x19, 0x01))


# ---- DiagnosticService ----

class FakeBackend:
    """测试替身：手动投递 0x708 帧（任务书要求可注入测试替身）。"""

    def __init__(self) -> None:
        self.frames = []
        self.sent = []

    def poll_frames(self, now_ms):
        out, self.frames = self.frames, []
        return out

    def send_ctrl_req(self, req_type, index, value):
        return 0

    def send_diag_req(self, payload):
        self.sent.append(payload)
        return True

    def feed(self, payload: bytes) -> None:
        self.frames.append(CanFrame(CAN_ID_DIAG_RSP, encode_diag_sf(payload)))


def _service_with_response(payload: bytes) -> DiagnosticService:
    backend = FakeBackend()
    svc = DiagnosticService(backend, timeout_ms=200)
    backend.feed(payload)
    return svc


def test_parse_positive_read_did():
    svc = _service_with_response(bytes((0x62, 0xF1, 0x00, 0x00, 0x03)))
    rsp = svc.request(encode_read_did(DID_FW_VERSION))
    assert rsp.positive and rsp.sid == SID_RDBI
    assert rsp.data == {"fw_major": 0, "fw_minor": 3, "version": "0.3"}


def test_parse_positive_dtc_count_and_record():
    svc = _service_with_response(bytes((0x59, 0x01, 0x01)))
    rsp = svc.request(encode_read_dtc_count())
    assert rsp.data == {"dtc_record_count": 1}

    svc2 = _service_with_response(bytes((0x59, 0x02, 0x00, DTC_STATE_CLEARED, 0)))
    rsp2 = svc2.request(encode_read_dtc(0))
    assert rsp2.data == {
        "dtc_id": 0,
        "state_code": DTC_STATE_CLEARED,
        "state": "CLEARED",
        "occurrence_count": 0,
    }


def test_parse_positive_clear():
    svc = _service_with_response(bytes((0x54,)))
    rsp = svc.request(encode_clear_dtc(0))
    assert rsp.positive and rsp.sid == SID_CDTCI and rsp.data is None


def test_parse_negative_responses():
    cases = [
        (bytes((0x7F, 0x22, NRC_REQUEST_OUT_OF_RANGE)), NRC_REQUEST_OUT_OF_RANGE),
        (bytes((0x7F, 0x14, NRC_CONDITIONS_NOT_CORRECT)), NRC_CONDITIONS_NOT_CORRECT),
        (bytes((0x7F, 0x19, NRC_BAD_LENGTH)), NRC_BAD_LENGTH),
        (bytes((0x7F, 0x10, 0x11)), 0x11),  # 未实现的 0x10
    ]
    for payload, nrc in cases:
        svc = _service_with_response(payload)
        rsp = svc.request(bytes((payload[1],)))
        assert not rsp.positive
        assert rsp.nrc == nrc
        assert "0x" in rsp.nrc_name or rsp.nrc_name  # nrc_name 可读


def test_timeout_raises_and_cancels_pending():
    backend = FakeBackend()  # 永不应答
    svc = DiagnosticService(backend, timeout_ms=60)
    with pytest.raises(DiagTimeoutError):
        svc.request(encode_read_did(DID_FW_VERSION))
    assert not svc.pending


def test_conflict_new_request_supersedes_pending():
    backend = FakeBackend()
    svc = DiagnosticService(backend, timeout_ms=100)
    svc.send(encode_read_did(DID_FW_VERSION))
    assert svc.pending
    backend.feed(bytes((0x7F, 0x22, NRC_REQUEST_OUT_OF_RANGE)))
    svc.send(encode_read_dtc_count())  # 覆盖旧未决，不抛异常
    rsp = svc.poll_once()
    assert rsp is None  # 旧响应 SID 不匹配新未决请求——已被覆盖场景
    assert svc.pending


def test_invalid_response_frame_logged_not_raised():
    backend = FakeBackend()
    svc = DiagnosticService(backend, timeout_ms=100)
    svc.send(encode_read_dtc_count())
    backend.frames.append(CanFrame(CAN_ID_DIAG_RSP, bytes((0x10, 0x00))))  # 非 SF
    assert svc.poll_once() is None  # 非法帧被跳过并计数
    assert svc.stats["invalid"] == 1


def test_payload_length_validation():
    backend = FakeBackend()
    svc = DiagnosticService(backend, timeout_ms=50)
    with pytest.raises(ValueError):
        svc.send(b"")  # 空载荷
    with pytest.raises(ValueError):
        svc.request(bytes(8))  # 超单帧上限
