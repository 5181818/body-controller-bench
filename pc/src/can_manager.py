"""CAN 管理器——唯一 CAN 数据源所有者（任务书 §14）。

当前阶段：USB-CAN 适配器未到位，本文件仅定义后端接口契约；
离线阶段由 simulator.SimEcu 通过 SimEcuBackend 适配实现同一接口。
GUI/QML 只能调用本模块暴露的高层操作，不得自行创建适配器连接。

后续接入真实适配器时：
    实现一个 HardwareBackend（收发线程 + 队列 + 重连策略），
    qt_bridge 切换 backend 即可，界面代码零改动。
"""

from __future__ import annotations

from abc import ABC, abstractmethod
from typing import List

from can_protocol import CanFrame

CTRL_TYPE_DOOR = 0
CTRL_TYPE_TURN = 1
CTRL_TYPE_HAZARD = 2
CTRL_TYPE_FAULT_INJECT = 3
CTRL_TYPE_DTC_CLEAR = 4
DTC_CLEAR_ALL = 0xFF


class CanBackend(ABC):
    """CAN 数据源接口（GUI 唯一可见层）。"""

    @abstractmethod
    def poll_frames(self, now_ms: int) -> List[CanFrame]:
        """取走当前到期帧（状态周期帧 + 响应）。"""

    @abstractmethod
    def send_ctrl_req(self, req_type: int, index: int, value: int) -> int:
        """发送 0x182 控制请求，返回 ack 码（0=无应答/无效）。"""

    @abstractmethod
    def send_diag_req(self, payload: bytes) -> bool:
        """发送 0x700 诊断请求载荷（含 SID；单帧 PCI 由实现添加）。
        响应经 poll_frames 以 0x708 帧返回。返回 False=发送失败。"""

    @abstractmethod
    def send_ota_req(self, data: bytes) -> bool:
        """发送 0x190 OTA 下行帧（整帧，含首字节命令码，DLC=1 或 8）。
        应答经 poll_frames 以 0x191 帧返回。返回 False=发送失败。"""


class SimEcuBackend(CanBackend):
    """SimEcu 的接口适配（离线回环：请求→模拟 ECU→帧流→状态模型）。"""

    def __init__(self, sim) -> None:  # simulator.SimEcu
        self._sim = sim
        self._seq = 0

    def poll_frames(self, now_ms: int) -> List[CanFrame]:
        return self._sim.tick(now_ms)

    def send_ctrl_req(self, req_type: int, index: int, value: int) -> int:
        from can_protocol import encode_ctrl_req  # 局部导入避免循环

        data = encode_ctrl_req(req_type, index, value, self._seq & 0xFF)
        self._seq += 1
        return self._sim.on_ctrl_req(data)

    def send_diag_req(self, payload: bytes) -> bool:
        """SIM 诊断联调：请求进模拟 ECU，响应帧在 poll_frames 中到期返回。"""
        from can_protocol import encode_diag_sf  # 局部导入避免循环

        try:
            frame_data = encode_diag_sf(payload)
        except ValueError:
            return False
        self._sim.on_diag_req(frame_data)
        return True

    def send_ota_req(self, data: bytes) -> bool:
        """SIM OTA 联调：帧进模拟 ECU（镜像 ota_task.c 状态机），0x191 在 poll_frames 返回。"""
        if not 1 <= len(data) <= 8:
            return False
        self._sim.on_ota_req(bytes(data))
        return True
