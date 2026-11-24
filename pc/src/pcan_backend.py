"""PCAN-Basic 硬件后端（USB-CAN 适配器，任务书 §14 / 交接文档 §5 条目 6）。

职责：
    - 经 PCANBasic.dll 收发真实总线帧（0x180/0x181 RX、0x182 TX+ACK、
      0x700/0x708 诊断、0x190/0x191 OTA）
    - 实现 can_manager.CanBackend 抽象：qt_bridge / cli / ota_service /
      diagnostic_service 零改动即可切换到硬件
    - RX 收发线程分离：后台线程轮询 CAN_Read → 内部队列；
      poll_frames() 由 GUI/服务线程拉取

协议约定（CAN报文协议文档.md §2.3 / App/can_proto.h）：
    0x182 控制请求 DLC=4：b0=type b1=index b2=value b3=seq
    ECU 异步裁决落地后回同格式 ACK 帧：b2=ack 最终裁决（1=受理 2=队列满
    3=参数非法 4=冲突拒 5=活动拒清），b3 回显请求 seq；
    send_ctrl_req 同步等待匹配 (type,index,seq) 的回帧，超时返回 0
    0x700 诊断请求：单帧 SF（PCI 低半字节=长度），响应 0x708 经 poll_frames 返回
    0x190 OTA 下行：整帧透传（DLC=1 或 8），应答 0x191 经 poll_frames 返回

硬件前置：
    1. 安装 PEAK 设备驱动（PeakOemDrv.exe），设备管理器出现 PCAN-USB（无 COM 口）
    2. PCANBasic.dll 位置：默认按 env PCAN_DLL → D:\\PCAN\\PCAN-Basic-Windows\\x64
       → 系统 PATH（含驱动安装后自带路径）顺序查找
    3. 总线 1 Mbps（适配器固件 TX 固定 1M，ECU 侧 Prescaler3/14MHz/14tq；
       与任务书 500k 的偏差见交接文档）

线程约定：
    - request()/poll() 可从 GUI 线程或后台线程调用（与 qt_bridge 现有用法一致）
    - 同一时刻只允许一个 OTA 会话（qt_bridge 已用 _ota_running 冻结控制）
"""

from __future__ import annotations

import ctypes
import os
import threading
import time
from collections import deque
from ctypes import POINTER, Structure, WinDLL, byref, c_ubyte, c_ulong
from typing import Deque, List, Optional, Tuple

from can_manager import CanBackend
from can_protocol import (
    CAN_ID_CTRL_REQ,
    CAN_ID_DIAG_REQ,
    CAN_ID_OTA_DOWN,
    CanFrame,
    encode_ctrl_req,
    encode_diag_sf,
)

# ---- PCAN-Basic API 常量（镜像 D:\PCAN Include\PCANBasic.py，仅取所需子集）----

PCAN_USBBUS1 = 0x51                    # TPCANHandle：USB 通道 1
# 1Mbps：适配器（新绿 USB-CAN，PCAN 兼容固件）TX 固定 1Mbps，RX 遵守配置；
# 全系统统一 1Mbps（ECU 侧 Prescaler3/14MHz/14tq，见 STM32 BodyCtrl Core/Src/can.c）
PCAN_BAUD_1M = 0x0014                  # TPCANBaudrate：1 Mbit/s
PCAN_BAUD_500K = 0x001C                # TPCANBaudrate：500 kbit/s（保留备用）
PCAN_ERROR_OK = 0x00000
PCAN_ERROR_QRCVEMPTY = 0x00020         # 接收队列为空（正常轮询空转）
PCAN_ERROR_XMTFULL = 0x00001           # 发送缓冲满
PCAN_ERROR_BUSLIGHT = 0x00004          # 总线错误轻级（错误计数器达到 light 限）
PCAN_ERROR_BUSHEAVY = 0x00008          # 总线错误重级
PCAN_ERROR_ILLPARAMVAL = 0x01000
PCAN_ERROR_ILLHANDLE = 0x04000

_DEFAULT_DLL_CANDIDATES = (
    r"D:\PCAN\PCAN-Basic-Windows\x64\PCANBasic.dll",
    r"D:\PCAN\PCAN-Basic-Windows\x86\PCANBasic.dll",
    r"C:\Program Files\PEAK-System\PEAK-Basic API\x64\PCANBasic.dll",
)

_ACK_POLL_INTERVAL_S = 0.002
_RX_POLL_IDLE_S = 0.002                # RX 空转间隔（0x180 周期 500ms，2ms 足够）
_DEFAULT_ACK_TIMEOUT_MS = 500          # ECU 即时回 ACK，500ms 足够覆盖裁决队列


class PcanBackendError(RuntimeError):
    """PCAN 初始化失败（DLL 缺失 / 驱动未装 / 硬件未接入 / 总线错误）。"""


class TPCANMsg(Structure):
    """镜像 PCANBasic.h 的 packed TPCANMsg。"""
    _pack_ = 1
    _fields_ = [
        ("id", c_ulong),                       # 11/29-bit 标识符
        ("msgtype", c_ubyte),                  # 0x00=标准数据帧
        ("len", c_ubyte),                      # DLC 0..8
        ("data", c_ubyte * 8),
    ]


class TPCANTimestamp(Structure):
    """镜像 PCANBasic.h 的 TPCANTimestamp。"""
    _pack_ = 1
    _fields_ = [
        ("millis", c_ulong),
        ("micros", c_ulong),
    ]


def _load_pcan_dll(dll_path: Optional[str]):
    """按候选顺序加载 PCANBasic.dll，返回 WinDLL 实例。找不到抛 PcanBackendError。"""
    candidates: List[str] = []
    if dll_path:
        candidates.append(dll_path)
    env_path = os.environ.get("PCAN_DLL")
    if env_path:
        candidates.append(env_path)
    candidates.extend(_DEFAULT_DLL_CANDIDATES)
    for cand in candidates:
        if cand and os.path.isfile(cand):
            return WinDLL(cand)
    # 最后退回系统 PATH 搜索（驱动安装后 PCANBasic 可能在系统目录）
    try:
        return WinDLL("PCANBasic")
    except OSError as exc:
        raise PcanBackendError(
            "找不到 PCANBasic.dll：请安装 PEAK 驱动（PeakOemDrv.exe），"
            "或将 PCAN_DLL 环境变量指向 DLL 路径"
        ) from exc


def _setup_prototypes(dll) -> None:
    """声明 64 位下的参数/返回类型（ctypes 缺省按 int 截断指针会崩）。"""
    dll.CAN_Initialize.argtypes = (ctypes.c_ushort, ctypes.c_ushort,
                                   ctypes.c_ubyte, ctypes.c_uint, ctypes.c_ushort)
    dll.CAN_Initialize.restype = ctypes.c_int  # TPCANStatus
    dll.CAN_Uninitialize.argtypes = (ctypes.c_ushort,)
    dll.CAN_Uninitialize.restype = ctypes.c_int
    dll.CAN_Read.argtypes = (ctypes.c_ushort, POINTER(TPCANMsg), POINTER(TPCANTimestamp))
    dll.CAN_Read.restype = ctypes.c_int
    dll.CAN_Write.argtypes = (ctypes.c_ushort, POINTER(TPCANMsg))
    dll.CAN_Write.restype = ctypes.c_int
    dll.CAN_Reset.argtypes = (ctypes.c_ushort,)
    dll.CAN_Reset.restype = ctypes.c_int


def _is_real_dll(dll) -> bool:
    """区分真实 WinDLL（需设 argtypes）与测试注入的假 DLL。"""
    try:
        return isinstance(dll.CAN_Initialize, ctypes._CFuncPtr)
    except AttributeError:
        return False


class PcanBackend(CanBackend):
    """真实 USB-CAN 后端（PCAN-USB 协议栈，Classic CAN 500 kbps 标准帧）。

    构造即加载 DLL 并初始化通道（失败抛 PcanBackendError，便于 CLI/GUI
    给出明确提示）；close() 反初始化并停 RX 线程。
    供测试注入：dll= 假 DLL 对象；channel/baud 可覆盖；ack_timeout_ms 缩短超时。
    """

    def __init__(
        self,
        dll_path: Optional[str] = None,
        channel: int = PCAN_USBBUS1,
        baud: int = PCAN_BAUD_1M,
        ack_timeout_ms: int = _DEFAULT_ACK_TIMEOUT_MS,
        dll=None,
    ) -> None:
        self._channel = channel
        self._baud = baud
        self._ack_timeout_ms = ack_timeout_ms
        self._rx: Deque[CanFrame] = deque(maxlen=4096)   # RX 队列（满丢最旧）
        self._rx_lock = threading.Lock()
        self._tx_lock = threading.Lock()                 # CAN_Write 串行化
        self._stop_evt = threading.Event()
        self._rx_thread: Optional[threading.Thread] = None
        # 诊断信息（status 命令 / 日志用）
        self.bus_error_cnt = 0
        self.tx_fail_cnt = 0
        self.last_status: Optional[str] = None

        self._dll = dll if dll is not None else _load_pcan_dll(dll_path)
        if _is_real_dll(self._dll):
            _setup_prototypes(self._dll)

        status = self._dll.CAN_Initialize(channel, baud, 0, 0, 0)
        if status != PCAN_ERROR_OK:
            raise PcanBackendError(
                f"CAN_Initialize 失败 status=0x{status:08X} "
                f"（0x{channel:02X} 通道：检查驱动安装、适配器是否插入、是否被 PCAN-View 占用）"
            )
        self._rx_thread = threading.Thread(
            target=self._rx_loop, name="pcan-rx", daemon=True
        )
        self._rx_thread.start()

    # ---- 内部：收发 ----

    def _rx_loop(self) -> None:
        msg = TPCANMsg()
        ts = TPCANTimestamp()
        while not self._stop_evt.is_set():
            status = self._dll.CAN_Read(self._channel, byref(msg), byref(ts))
            if status == PCAN_ERROR_OK:
                dlc = min(msg.len, 8)
                frame = CanFrame(
                    can_id=int(msg.id),
                    data=bytes(msg.data[:dlc]),
                    source="HW",
                )
                with self._rx_lock:
                    self._rx.append(frame)
            elif status == PCAN_ERROR_QRCVEMPTY:
                self._stop_evt.wait(_RX_POLL_IDLE_S)
            else:
                # BUSLIGHT/BUSHEAVY 等：计数 + 节流，等总线恢复（不退出线程）
                self.bus_error_cnt += 1
                self.last_status = f"rx status=0x{status:08X}"
                self._stop_evt.wait(0.05)

    def _write(self, can_id: int, data: bytes) -> bool:
        if not 0 <= len(data) <= 8:
            return False
        msg = TPCANMsg()
        msg.id = can_id
        msg.msgtype = 0x00                  # 标准数据帧
        msg.len = len(data)
        for i, b in enumerate(data):
            msg.data[i] = b
        with self._tx_lock:
            status = self._dll.CAN_Write(self._channel, byref(msg))
        if status != PCAN_ERROR_OK:
            self.tx_fail_cnt += 1
            self.last_status = f"tx status=0x{status:08X}"
            return False
        return True

    def _wait_ctrl_ack(self, req_type: int, index: int, seq: int) -> int:
        """等待 ECU 的 0x182 ACK 回帧（同格式，b2=ack），匹配 type/index/seq。

        期间不匹配的 ACK 帧（过期请求）从队列移除丢弃；非 0x182 帧留在
        队列里交后续 poll_frames（0x180/0x181 周期帧不受影响）。
        """
        deadline = time.monotonic() + self._ack_timeout_ms / 1000.0
        while time.monotonic() < deadline:
            with self._rx_lock:
                found = None
                stale: List[CanFrame] = []
                for i, frame in enumerate(self._rx):
                    if frame.can_id != CAN_ID_CTRL_REQ or len(frame.data) != 4:
                        continue
                    if (frame.data[0], frame.data[1], frame.data[3]) == (req_type, index, seq):
                        found = i
                        break
                    stale.append(frame)
                if found is not None:
                    frame = self._rx[found]
                    del self._rx[found]
                    for s in stale:
                        try:
                            self._rx.remove(s)
                        except ValueError:
                            pass
                    return frame.data[2]
            self._stop_evt.wait(_ACK_POLL_INTERVAL_S)
        return 0

    # ---- CanBackend 接口 ----

    def poll_frames(self, now_ms: int) -> List[CanFrame]:
        """取走 RX 队列全部到期帧（0x180/0x181/0x708/0x191 等按 can_id 消费）。"""
        with self._rx_lock:
            frames = list(self._rx)
            self._rx.clear()
        return frames

    def send_ctrl_req(self, req_type: int, index: int, value: int) -> int:
        """发送 0x182 并同步等待 ECU ACK 回帧；超时返回 0（无应答）。"""
        self._seq = getattr(self, "_seq", 0) + 1
        seq = self._seq & 0xFF
        try:
            data = encode_ctrl_req(req_type, index, value, seq)
        except ValueError:
            return 0
        if not self._write(CAN_ID_CTRL_REQ, data):
            return 0
        return self._wait_ctrl_ack(req_type, index, seq)

    def send_diag_req(self, payload: bytes) -> bool:
        """0x700 单帧诊断请求（PCI 由 encode_diag_sf 添加）。"""
        try:
            frame_data = encode_diag_sf(payload)
        except ValueError:
            return False
        return self._write(CAN_ID_DIAG_REQ, frame_data)

    def send_ota_req(self, data: bytes) -> bool:
        """0x190 OTA 下行整帧透传（DLC=1 或 8，含首字节命令码）。"""
        if not 1 <= len(data) <= 8:
            return False
        return self._write(CAN_ID_OTA_DOWN, bytes(data))

    # ---- 生命周期 ----

    def describe(self) -> str:
        """通道描述（CLI/GUI 提示用）。"""
        return f"PCAN-USB ch0x{self._channel:02X} @1Mbps"

    def close(self) -> None:
        """停 RX 线程并反初始化通道（可重复调用）。"""
        self._stop_evt.set()
        if self._rx_thread is not None:
            self._rx_thread.join(timeout=1.0)
            self._rx_thread = None
        self._dll.CAN_Uninitialize(self._channel)
