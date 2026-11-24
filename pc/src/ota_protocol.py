"""CAN OTA 帧编解码（PC 侧，镜像 STM32 App/ota_task.h —— 该头文件为权威定义）。

下行 0x190（PC -> ECU，均为 Classic CAN 单帧）：
    BEGIN  0x01  b1..b4 镜像总长 LE32 | b5..b6 固件版本 LE16 | b7 保留    DLC=8
    DATA   0x02  b1..b3 内容区偏移 LE24 | b4..b7 4 字节数据              DLC=8
    SHA    0x05  b1 段号 0..5 | b2..b7 6 字节摘要段（6 段 36B，ECU 取前 32B） DLC=8
    END    0x03  无                                                     DLC=1
    ABORT  0x04  无                                                     DLC=1

上行 0x191（ECU -> PC，DLC=8）：
    b0 回显命令 | b1 结果码 | b2..b5 已收字节数 LE32 | b6..b7 保留

流控：PC 每 8 帧 DATA 停等一条 0x191；写入按偏移定位，重发同偏移幂等。
"""

from __future__ import annotations

from dataclasses import dataclass

from can_protocol import CAN_ID_OTA_DOWN, CAN_ID_OTA_UP

# ---- 下行命令码 ----
OTA_CMD_BEGIN = 0x01
OTA_CMD_DATA = 0x02
OTA_CMD_END = 0x03
OTA_CMD_ABORT = 0x04
OTA_CMD_SHA = 0x05

# ---- 结果码（镜像 ota_task.c 的 OTA_RES_*）----
OTA_RES_OK = 0
OTA_RES_ERR_STATE = 1
OTA_RES_ERR_LEN = 2
OTA_RES_ERR_ADDR = 3
OTA_RES_ERR_SHA = 4
OTA_RES_ERR_W25Q = 5
OTA_RES_ERR_META = 6
OTA_RES_ERR_SHA_SEG = 7
OTA_RES_NAMES = {
    OTA_RES_OK: "OK",
    OTA_RES_ERR_STATE: "ERR_STATE(状态错)",
    OTA_RES_ERR_LEN: "ERR_LEN(长度错)",
    OTA_RES_ERR_ADDR: "ERR_ADDR(偏移错)",
    OTA_RES_ERR_SHA: "ERR_SHA(摘要不符)",
    OTA_RES_ERR_W25Q: "ERR_W25Q(外部Flash读写失败)",
    OTA_RES_ERR_META: "ERR_META(元数据写入失败)",
    OTA_RES_ERR_SHA_SEG: "ERR_SHA_SEG(摘要段未收全)",
}

# ---- 协议常量 ----
OTA_DATA_BYTES = 4          # 每帧 DATA 承载 4 字节
OTA_ACK_WINDOW = 8          # 每 8 帧 DATA 停等一次 ACK（ECU 侧硬编码）
OTA_SHA_SEG_NUM = 6         # 摘要分 6 段
OTA_SHA_SEG_BYTES = 6       # 每段 6 字节（36B 中前 32B 有效）
OTA_CMD_NAMES = {
    OTA_CMD_BEGIN: "BEGIN",
    OTA_CMD_DATA: "DATA",
    OTA_CMD_END: "END",
    OTA_CMD_ABORT: "ABORT",
    OTA_CMD_SHA: "SHA",
}


class OtaDecodeError(ValueError):
    """0x191 应答格式非法。"""


def encode_begin(image_len: int, fw_version: int) -> bytes:
    """BEGIN 帧。image_len 为 4 字节对齐后的下发长度，fw_version 为 16 位。"""
    if not 1 <= image_len <= 0xFFFFFFFF:
        raise ValueError(f"image_len {image_len} out of range")
    if not 0 <= fw_version <= 0xFFFF:
        raise ValueError(f"fw_version {fw_version} out of range 0..65535")
    return bytes((
        OTA_CMD_BEGIN,
        image_len & 0xFF,
        (image_len >> 8) & 0xFF,
        (image_len >> 16) & 0xFF,
        (image_len >> 24) & 0xFF,
        fw_version & 0xFF,
        (fw_version >> 8) & 0xFF,
        0x00,
    ))


def encode_data(offset: int, chunk: bytes) -> bytes:
    """DATA 帧。offset 为内容区偏移（LE24），chunk 必须恰好 4 字节。"""
    if not 0 <= offset <= 0xFFFFFF:
        raise ValueError(f"offset {offset} out of LE24 range")
    if len(chunk) != OTA_DATA_BYTES:
        raise ValueError(f"chunk must be {OTA_DATA_BYTES} bytes, got {len(chunk)}")
    return bytes((
        OTA_CMD_DATA,
        offset & 0xFF,
        (offset >> 8) & 0xFF,
        (offset >> 16) & 0xFF,
    )) + bytes(chunk)


def encode_sha(digest: bytes) -> list:
    """把 32 字节摘要拆成 6 个 SHA 帧（每帧 6 字节，第 6 段补 0x00）。"""
    if len(digest) != 32:
        raise ValueError(f"sha256 digest must be 32 bytes, got {len(digest)}")
    padded = bytes(digest) + b"\x00" * (OTA_SHA_SEG_NUM * OTA_SHA_SEG_BYTES - 32)
    frames = []
    for seg in range(OTA_SHA_SEG_NUM):
        start = seg * OTA_SHA_SEG_BYTES
        frames.append(bytes((OTA_CMD_SHA, seg)) + padded[start : start + OTA_SHA_SEG_BYTES])
    return frames


def encode_end() -> bytes:
    return bytes((OTA_CMD_END,))


def encode_abort() -> bytes:
    return bytes((OTA_CMD_ABORT,))


@dataclass(frozen=True)
class OtaAck:
    """0x191 解码结果。"""

    cmd: int
    result: int
    rx_bytes: int

    @property
    def ok(self) -> bool:
        return self.result == OTA_RES_OK

    @property
    def cmd_name(self) -> str:
        return OTA_CMD_NAMES.get(self.cmd, f"0x{self.cmd:02X}")

    @property
    def result_name(self) -> str:
        return OTA_RES_NAMES.get(self.result, f"0x{self.result:02X}")


def decode_ack(data: bytes) -> OtaAck:
    """解码 0x191。DLC 必须 = 8，否则抛 OtaDecodeError。"""
    if len(data) != 8:
        raise OtaDecodeError(f"0x191 DLC must be 8, got {len(data)}")
    return OtaAck(
        cmd=data[0],
        result=data[1],
        rx_bytes=data[2] | (data[3] << 8) | (data[4] << 16) | (data[5] << 24),
    )
