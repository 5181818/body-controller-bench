"""诊断 CLI（任务书 §14：发送诊断请求/读取 DID/查询清除 DTC）。

当前阶段仅 SIM 后端（USB-CAN 适配器未到位，物理总线诊断不可验证）；
适配器到位后在 can_manager 实现 HardwareBackend 并加 --backend hw 即可，
CLI 结构不变。

示例（在 pc/ 目录下）：
    python src/cli.py did fw            # 读固件版本
    python src/cli.py did all           # 读全部 DID
    python src/cli.py dtc               # 查询全部 DTC
    python src/cli.py count             # 有记录 DTC 数量
    python src/cli.py clear all         # 清除全部（含复读验证）
    python src/cli.py raw 22 99 99      # 发原始载荷（SID 打头，不带 PCI；负向测试用）
    python src/cli.py status            # SIM 状态快照（0x180/0x181 汇总）
    python src/cli.py flash-inject on   # O9 W25Q 注入开关（on/off/write/erase/corrupt）
"""

from __future__ import annotations

import argparse
import sys
import time
from typing import Dict

import logger
from can_manager import SimEcuBackend
from can_protocol import (
    DID_CAN_STATS,
    DID_DOOR,
    DID_ECU_MODE,
    DID_FW_VERSION,
    DID_HEALTH,
    DID_LIGHT,
    DID_OTA_STATUS,
    DTC_CLEAR_ALL,
    DTC_COUNT,
    DiagResponse,
    encode_read_did,
)
from diagnostic_service import DiagTimeoutError, DiagnosticService
from dtc_service import DtcService
from simulator import SimEcu

DID_ALIASES: Dict[str, int] = {
    "door": DID_DOOR,
    "doors": DID_DOOR,
    "light": DID_LIGHT,
    "lights": DID_LIGHT,
    "fw": DID_FW_VERSION,
    "version": DID_FW_VERSION,
    "mode": DID_ECU_MODE,
    "stats": DID_CAN_STATS,
    "can": DID_CAN_STATS,
    "ota": DID_OTA_STATUS,
    "health": DID_HEALTH,
}

# SIM 时钟推进步长（ms）：诊断响应/周期帧按真实时间节拍推进
_TICK_MS = 10


def _now_ms() -> int:
    return time.monotonic_ns() // 1_000_000


def _parse_did(name: str) -> int:
    key = name.lower()
    if key in DID_ALIASES:
        return DID_ALIASES[key]
    try:
        return int(name, 16)
    except ValueError:
        raise SystemExit(f"未知 DID：{name}（可用别名 {sorted(set(DID_ALIASES))} 或 4 位十六进制）")


def _parse_dtc_id(text: str) -> int:
    if text.lower() == "all":
        return DTC_CLEAR_ALL
    try:
        v = int(text, 0)
    except ValueError:
        raise SystemExit(f"非法 DTC 编号：{text}")
    if v != DTC_CLEAR_ALL and not 0 <= v < DTC_COUNT:
        raise SystemExit(f"DTC 编号 {v} 超出 0..{DTC_COUNT - 1} / all")
    return v


def _print_rsp(rsp: DiagResponse) -> None:
    if not rsp.positive:
        print(f"  否定响应: NRC 0x{rsp.nrc:02X} ({rsp.nrc_name})")
        return
    if rsp.data:
        for k, v in rsp.data.items():
            print(f"  {k} = {v}")
    else:
        print("  肯定响应")


def cmd_did(cli: "Cli", args) -> int:
    dids = sorted(set(DID_ALIASES.values())) if args.name == "all" else [_parse_did(args.name)]
    for did in dids:
        print(f"[DID 0x{did:04X}]")
        try:
            _print_rsp(cli.diag.request(encode_read_did(did), args.timeout))
        except DiagTimeoutError as exc:
            print(f"  超时：{exc}")
    return 0


def cmd_dtc(cli: "Cli", args) -> int:
    try:
        records = (
            [cli.dtc.read_dtc(_parse_dtc_id(args.target))]
            if args.target.lower() != "all"
            else cli.dtc.read_all()
        )
    except DiagNegativeError as exc:
        print(f"否定响应：{exc}")
        return 1
    for r in records:
        print(f"  D{r.dtc_id} {r.name:<18} {r.state:<16} 次数={r.occurrence_count}")
    return 0


def cmd_count(cli: "Cli", args) -> int:
    try:
        print(f"有记录 DTC 数量（含已清除）= {cli.dtc.read_count()}")
    except DiagNegativeError as exc:
        print(f"否定响应：{exc}")
        return 1
    return 0


def cmd_clear(cli: "Cli", args) -> int:
    dtc_id = _parse_dtc_id(args.target)
    result = cli.dtc.clear(dtc_id)
    print(f"清除 0x{dtc_id:02X}: {'ECU 已受理' if result.ok else '被拒绝'}"
          f" | 复读验证: {'通过' if result.verified else '未通过/未执行'}")
    if result.detail:
        print(f"  原因: {result.detail}")
    for rec in result.after or []:
        print(f"  复读 D{rec.dtc_id} {rec.name:<18} {rec.state:<16} 次数={rec.occurrence_count}")
    return 0 if result.ok and result.verified else 1


def cmd_raw(cli: "Cli", args) -> int:
    try:
        payload = bytes(int(x, 16) for x in args.bytes)
    except ValueError:
        raise SystemExit("raw 参数必须是十六进制字节序列")
    try:
        _print_rsp(cli.diag.request(payload, args.timeout))
    except DiagTimeoutError as exc:
        print(f"超时：{exc}")
        return 1
    return 0


def cmd_status(cli: "Cli", args) -> int:
    """采集 ~1.2s 周期帧（2 个 500ms 周期）打印快照摘要。"""
    from ecu_state import EcuStateModel

    model = EcuStateModel(now_ms=_now_ms())
    end = _now_ms() + 1200
    while _now_ms() < end:
        now = _now_ms()
        for frame in cli.backend.poll_frames(now):
            model.on_frame(frame, now)
        time.sleep(_TICK_MS / 1000.0)
    snap = model.snapshot.to_dict()
    body = snap["body"]
    print(f"在线={snap['ecu_online']} 版本={snap['firmware_version']} "
          f"模式=0x{snap['mode']:02X} 故障注入={snap['fault']} 健康=0x{snap['health']:02X}")
    print(f"门: {body['doors']}")
    print(f"灯: {body['lights']}")
    for d in snap["dtcs"]:
        print(f"  D{d['index']} {d['name']:<18} {d['state']:<16} 次数={d['occurrence_count']}")
    print(f"CAN 统计: {snap['can_stats']}")
    return 0


class Cli:
    """联调环境：SIM（默认，离线回环）或 PCAN 硬件后端（--pcan）。"""

    def __init__(self, timeout_ms: int, use_pcan: bool = False) -> None:
        if use_pcan:
            from pcan_backend import PcanBackend, PcanBackendError

            try:
                self.backend: "CanBackend" = PcanBackend()
            except PcanBackendError as exc:
                print(f"PCAN 硬件后端初始化失败：{exc}")
                raise SystemExit(2)
            print(f"硬件后端就绪：{self.backend.describe()}")
        else:
            self._sim = SimEcu(now_ms=_now_ms())
            self.backend = SimEcuBackend(self._sim)
        self.diag = DiagnosticService(self.backend, timeout_ms=timeout_ms)
        self.dtc = DtcService(self.diag)

    def close(self) -> None:
        close = getattr(self.backend, "close", None)
        if callable(close):
            close()


def cmd_ota(cli: "Cli", args) -> int:
    """OTA 升级：解析 App hex -> BEGIN/DATA/SHA/END 全流程（SIM 回环或 --pcan 真实总线）。"""
    from firmware import FirmwareError, load_hex
    from ota_service import OtaError, OtaService

    try:
        image = load_hex(args.hexfile)
    except FirmwareError as exc:
        print(f"镜像加载失败：{exc}")
        return 2

    print(f"镜像：{args.hexfile}")
    print(f"  基址 0x{image.base:08X}  原始 {image.length} B  下发 {image.aligned_length} B")
    print(f"  SHA-256 {image.aligned_sha256.hex()}")

    state = {"pct": -10}

    def on_progress(p) -> None:
        pct = int(p.percent)
        if pct >= state["pct"] + 10 or p.stage == "done":
            state["pct"] = pct - (pct % 10)
            print(f"  [{p.stage:<5}] {p.sent}/{p.total} B ({pct}%)")

    svc = OtaService(
        cli.backend,
        timeout_ms=args.timeout,
        begin_timeout_ms=args.begin_timeout,
        progress_cb=on_progress,
    )
    try:
        ack = svc.program(image, fw_version=args.fw_version)
    except OtaError as exc:
        print(f"升级失败：{exc}")
        return 3

    print(f"升级完成：ECU 应答 {ack.result_name}，累计 {ack.rx_bytes} 字节")
    if getattr(cli.backend, "_sim", None) is not None:
        print("注意：当前为 SIM 离线回环，仅验证 PC 侧协议与状态机；"
              "实机的 W25Q 落盘/复位安装/回滚未在本次验证范围")
    return 0


def cmd_flash_inject(cli: "Cli", args) -> int:
    """O9 Flash 错误注入开关（0x182 type5，value=W25Q 注入掩码）。"""
    from can_protocol import CTRL_TYPE_FLASH_INJECT, W25_INJ_ERASE_THEN_FAIL, W25_INJ_FAIL_ERASE, W25_INJ_FAIL_WRITE

    modes = {
        "off": 0x00,
        "write": W25_INJ_FAIL_WRITE,
        "erase": W25_INJ_FAIL_ERASE,
        "on": W25_INJ_FAIL_WRITE | W25_INJ_FAIL_ERASE,
        "corrupt": W25_INJ_ERASE_THEN_FAIL,
    }
    mask = modes[args.mode]
    ack = cli.backend.send_ctrl_req(CTRL_TYPE_FLASH_INJECT, 0, mask)
    names = {1: "OK", 2: "QUEUE_FULL", 3: "REJECT_PARAM", 4: "REJECT_CONFLICT", 5: "REJECT_ACTIVE"}
    if ack == 1:
        print(f"Flash 注入 [{args.mode}] 掩码=0x{mask:02X}: ECU 受理 (ack=1)"
              + ("（注入已解除）" if mask == 0 else ""))
        return 0
    print(f"Flash 注入 [{args.mode}]: 失败 ack={ack}({names.get(ack, '?')})" if ack else
          "Flash 注入：无应答（超时/通道异常）")
    return 1


COMMANDS = {
    "did": cmd_did,
    "dtc": cmd_dtc,
    "count": cmd_count,
    "clear": cmd_clear,
    "raw": cmd_raw,
    "status": cmd_status,
    "ota": cmd_ota,
    "flash-inject": cmd_flash_inject,
}


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(
        prog="cli.py",
        description="车身控制器诊断 CLI（当前 SIM 离线模式，无硬件参与）",
    )
    parser.add_argument("--timeout", type=int, default=500, help="诊断响应超时 ms（默认 500）")
    parser.add_argument("--pcan", action="store_true",
                        help="使用 PCAN-USB 真实硬件后端（默认 SIM 离线回环）")
    sub = parser.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("did", help="读取 DID（别名 fw/door/light/mode/stats/ota/health/all 或十六进制）")
    p.add_argument("name")
    p = sub.add_parser("dtc", help="查询 DTC（编号 0..4 或 all）")
    p.add_argument("target", nargs="?", default="all")
    sub.add_parser("count", help="有记录 DTC 数量")
    p = sub.add_parser("clear", help="清除 DTC（编号 0..4 或 all，含复读验证）")
    p.add_argument("target")
    p = sub.add_parser("raw", help="发送原始诊断载荷（十六进制字节，负向测试用）")
    p.add_argument("bytes", nargs="+")
    sub.add_parser("status", help="SIM 状态快照")
    p = sub.add_parser("ota", help="OTA 升级（SIM 回环，镜像须为 0x08020000 起始的 App hex）")
    p.add_argument("hexfile")
    p.add_argument("--begin-timeout", type=int, default=30000,
                   help="BEGIN 应答超时 ms（ECU 擦 W25Q 暂存区，默认 30000）")
    p.add_argument("--fw-version", type=int, default=1, help="写入元数据的固件版本号（默认 1）")
    p = sub.add_parser("flash-inject", help="O9 W25Q 注入开关：on=写+擦失败 / write / erase / corrupt=擦后报失败 / off=解除")
    p.add_argument("mode", choices=["on", "off", "write", "erase", "corrupt"])

    args = parser.parse_args(argv)
    logger.setup_logging(console=False)  # 结构化日志落盘，控制台只走打印
    cli = Cli(args.timeout, use_pcan=args.pcan)
    try:
        return COMMANDS[args.cmd](cli, args)
    finally:
        cli.close()


if __name__ == "__main__":
    sys.exit(main())
