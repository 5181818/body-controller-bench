"""固件镜像加载（Intel HEX -> 二进制 + SHA-256）。

用途：PC 端 OTA 把 Keil 输出的 .hex 转成可直接按 4 字节/帧下发的数据块。

约束（与 STM32 侧一致）：
    - App 镜像装载基址必须是 0x08020000（见《Flash分区与链接脚本核对文档.md》§5.2）
    - ECU 的 DATA 帧固定 4 字节，因此下发前补 0xFF 到 4 字节对齐；
      Flash 擦除态即 0xFF，补尾不影响固件语义
    - 摘要为 SHA-256（完整性校验，非签名——项目未实现签名，勿宣称）
"""

from __future__ import annotations

import hashlib
from dataclasses import dataclass

APP_BASE_ADDR = 0x08020000
APP_MAX_SIZE = 0x000E0000   # 896KB（Sector 5–11）
OTA_DATA_ALIGN = 4


class FirmwareError(ValueError):
    """HEX 文件非法或尺寸/基址越界。"""


@dataclass(frozen=True)
class FirmwareImage:
    """解析后的镜像。data 为原始长度；aligned_data 为 4 字节对齐后的下发数据。"""

    base: int
    data: bytes

    @property
    def length(self) -> int:
        return len(self.data)

    @property
    def sha256(self) -> bytes:
        return hashlib.sha256(self.data).digest()

    @property
    def sha256_hex(self) -> str:
        return self.sha256.hex()

    @property
    def aligned_data(self) -> bytes:
        """补 0xFF 到 4 字节对齐（ECU 每帧固定写 4 字节，长度必须对齐）。"""
        pad = (-len(self.data)) % OTA_DATA_ALIGN
        if pad == 0:
            return self.data
        return self.data + b"\xFF" * pad

    @property
    def aligned_length(self) -> int:
        return len(self.aligned_data)

    @property
    def aligned_sha256(self) -> bytes:
        """摘要按对齐后的数据计算（ECU 校验的就是对齐后的内容）。"""
        return hashlib.sha256(self.aligned_data).digest()


def _parse_hex_text(text: str) -> tuple:
    """解析 Intel HEX 文本，返回 (base, 连续数据 bytes)。"""
    segments = []          # [(绝对地址, bytes)]
    upper = 0
    saw_eof = False

    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.strip()
        if not line:
            continue
        if not line.startswith(":"):
            raise FirmwareError(f"第 {lineno} 行不是 Intel HEX 记录：{line[:20]}")
        try:
            rec = bytes.fromhex(line[1:])
        except ValueError as exc:
            raise FirmwareError(f"第 {lineno} 行含非十六进制字符") from exc
        if len(rec) < 5:
            raise FirmwareError(f"第 {lineno} 行长度不足")
        count = rec[0]
        addr = (rec[1] << 8) | rec[2]
        rtype = rec[3]
        if len(rec) != count + 5:
            raise FirmwareError(f"第 {lineno} 行长度与字节数字段不符")
        payload = rec[4 : 4 + count]
        checksum = rec[4 + count]
        if (sum(rec[: 4 + count]) + checksum) & 0xFF:
            raise FirmwareError(f"第 {lineno} 行校验和错误")

        if rtype == 0x00:
            segments.append((upper + addr, payload))
        elif rtype == 0x01:
            saw_eof = True
            break
        elif rtype == 0x02:
            if count != 2:
                raise FirmwareError(f"第 {lineno} 行扩展段地址长度非法")
            upper = ((payload[0] << 8) | payload[1]) << 4
        elif rtype == 0x04:
            if count != 2:
                raise FirmwareError(f"第 {lineno} 行扩展线性地址长度非法")
            upper = ((payload[0] << 8) | payload[1]) << 16
        elif rtype in (0x03, 0x05):
            continue          # 起始地址记录，与装载无关
        else:
            raise FirmwareError(f"第 {lineno} 行未知记录类型 0x{rtype:02X}")

    if not segments:
        raise FirmwareError("HEX 中没有数据记录")
    if not saw_eof:
        raise FirmwareError("HEX 缺少 EOF 记录（可能文件被截断）")

    base = min(addr for addr, _ in segments)
    end = max(addr + len(chunk) for addr, chunk in segments)
    buf = bytearray(b"\xFF" * (end - base))
    for addr, chunk in segments:
        off = addr - base
        buf[off : off + len(chunk)] = chunk
    return base, bytes(buf)


def load_hex(path: str, expect_base: int = APP_BASE_ADDR) -> FirmwareImage:
    """读取 .hex 并校验基址/尺寸。基址不符或超过 896KB 抛 FirmwareError。"""
    with open(path, "r", encoding="utf-8", errors="replace") as fp:
        text = fp.read()
    base, data = _parse_hex_text(text)

    if base != expect_base:
        raise FirmwareError(
            f"镜像装载地址 0x{base:08X} 与期望 0x{expect_base:08X} 不符"
            "（App 工程 IROM 应为 0x08020000，见分区文档 §5.2）"
        )
    if not data:
        raise FirmwareError("镜像数据为空")
    if len(data) > APP_MAX_SIZE:
        raise FirmwareError(
            f"镜像 {len(data)} 字节超过 App 分区上限 {APP_MAX_SIZE} 字节（896KB）"
        )
    return FirmwareImage(base=base, data=data)


def load_bin(path: str, base: int = APP_BASE_ADDR) -> FirmwareImage:
    """读取裸二进制（可选：由 .axf 经 fromelf 转出时使用）。"""
    with open(path, "rb") as fp:
        data = fp.read()
    if not data:
        raise FirmwareError("镜像数据为空")
    if len(data) > APP_MAX_SIZE:
        raise FirmwareError(
            f"镜像 {len(data)} 字节超过 App 分区上限 {APP_MAX_SIZE} 字节（896KB）"
        )
    return FirmwareImage(base=base, data=data)
