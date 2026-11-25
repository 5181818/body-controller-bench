"""模拟 ECU 数据源（离线开发用，所有产出帧带 SIM 标记）。

按 can_proto.h 的 ECU 侧行为模拟：
    - 500ms 周期产 0x180 状态帧、0x181 DTC 帧（滚动计数 +1 回绕）
    - 接收 0x182 控制请求并裁决（镜像 vehicle_sm 规则）：
        * 双闪优先：双闪 ON 时转向灯请求拒绝（ack4）
        * 故障注入 type3 → D0 状态机（模拟去抖：连续 3 个更新周期确认）
        * 清 DTC type4：只清有记录的 DTC——已恢复→已清除，活动→拒绝（ack5），
          从未触发保持未触发（与 UDS 0x14 语义一致）
    - 收到任意 CAN 控制帧后 mode 置 0x02（CAN 受控）；静默 >=5s 回退 0x01
      （受控态需"曾收到过 0x182"，上电未受控恒 0x01）
    - D1 CAN_COMM_ERROR 镜像接线：受控模式下 5s 无 0x182 静默 -> ACTIVE，
      收到新 0x182 -> 1 周期恢复确认转 RECOVERED（非锁存，可反复触发）
    - 收到清除请求后确认 DTC 掩码清空

模拟简化项（与实机差异，如实标注）：
    - D3/D4 未接线，恒 NONE
    - D0 去抖按更新周期计（实机 100ms 任务节拍）
"""

from __future__ import annotations

import hashlib
from typing import List, Optional

from ota_protocol import (
    OTA_ACK_WINDOW,
    OTA_CMD_ABORT,
    OTA_CMD_BEGIN,
    OTA_CMD_DATA,
    OTA_CMD_END,
    OTA_CMD_SHA,
    OTA_DATA_BYTES,
    OTA_RES_ERR_ADDR,
    OTA_RES_ERR_LEN,
    OTA_RES_ERR_SHA,
    OTA_RES_ERR_SHA_SEG,
    OTA_RES_ERR_STATE,
    OTA_RES_OK,
    OTA_SHA_SEG_BYTES,
    OTA_SHA_SEG_NUM,
)

from can_protocol import (
    CAN_ID_CTRL_REQ,
    CAN_ID_DTC,
    CAN_ID_DIAG_RSP,
    CAN_ID_OTA_UP,
    CAN_ID_STATUS,
    CanFrame,
    DID_CAN_STATS,
    DID_DOOR,
    DID_ECU_MODE,
    DID_FW_VERSION,
    DID_HEALTH,
    DID_LIGHT,
    DID_OTA_STATUS,
    DTC_CLEAR_ALL,
    MODE_CAN_CTRL,
    MODE_LOCAL_SIM,
    NRC_BAD_LENGTH,
    NRC_CONDITIONS_NOT_CORRECT,
    NRC_REQUEST_OUT_OF_RANGE,
    NRC_RESPONSE_PENDING,
    NRC_SERVICE_UNSUPPORTED,
    NRC_SUBFUNC_UNSUPPORTED,
    SID_CDTCI,
    SID_CDTCI_POS,
    SID_NEGATIVE,
    SID_RDBI,
    SID_RDBI_POS,
    SID_RDTCI,
    SID_RDTCI_POS,
    W25_INJ_MASK_MAX,
    encode_diag_sf,
)

STATUS_PERIOD_MS = 500
DTC_PERIOD_MS = 500

# CAN 受控模式静默回退阈值（ms，镜像 can_app.c CAN_CTRL_TIMEOUT_MS）
CTRL_SILENT_TIMEOUT_MS = 5000

# 0x14 清除响应延迟（ms，模拟实机 Veh_Submit 队列裁决异步回执 ~10-20ms）
DIAG_CLEAR_DELAY_MS = 20

# ack 码（镜像 LCD/状态机回执口径）
ACK_OK = 1
ACK_REJECT_CONFLICT = 4
ACK_REJECT_ACTIVE = 5
ACK_REJECT_PARAM = 3  # 镜像板端 VEH_ACK_REJECT_PARAM（type5 掩码越界回执）

# D0 去抖/恢复阈值（更新周期数，镜像 dtc_mgr 3 次确认）
_DEBOUNCE_TICKS = 3

# DTC 内部六态
_D_NONE, _D_PENDING, _D_ACTIVE, _D_PEND_RECOV, _D_RECOVERED, _D_CLEARED = range(6)

_DTC_NAMES = (
    "SIM_INPUT_FAULT",
    "CAN_COMM_ERROR",
    "CAN_RX_OVERFLOW",
    "FLASH_ERROR",
    "OTA_IMAGE_ERROR",
)


class SimEcu:
    """离线模拟 ECU。帧产出为推拉式：调用 tick(now_ms) 取到期帧。"""

    def __init__(self, now_ms: int = 0) -> None:
        self._now = now_ms
        # 车身权威状态
        self.doors = [False, False, False, False]  # FL FR RL RR
        self.turn_l = False
        self.turn_r = False
        self.hazard = False
        self.fault_input = False  # 故障注入开关（type3 控制）
        self.mode = MODE_LOCAL_SIM
        # D0 状态机
        self._d0_state = _D_NONE
        self._d0_counter = 0  # 去抖/恢复确认计数
        self._d0_occurrences = 0  # 累计触发次数（清除归零）
        self._d0_ever_recorded = False  # 上电以来是否有过记录（清除语义判定）
        # CAN 受控态（镜像 can_app.c：曾收到 0x182 + 静默 <5s 才算受控）
        self._last_ctrl_ms: Optional[int] = None  # 最近一帧 0x182 时刻（None=从未收到）
        # D1 状态机（confirm=1/recover=1 周期，非锁存，镜像 dtc_mgr D1 规则）
        self._d1_state = _D_NONE
        self._d1_counter = 0
        self._d1_occurrences = 0
        # 发送节拍
        self._status_roll = 0
        self._dtc_roll = 0
        self._next_status = now_ms + STATUS_PERIOD_MS
        self._next_dtc = now_ms + DTC_PERIOD_MS
        # 诊断通道（镜像 diag_svc：至多一个挂起清除，新请求覆盖旧挂起）
        self._pending_diag: List[tuple] = []  # [(due_ms, payload)]
        # OTA 接收会话（镜像 App/ota_task.c；SIM 用内存缓冲代替 W25Q 暂存区）
        self._pending_ota: List[tuple] = []   # [(due_ms, 8 字节 0x191 应答)]
        self._ota_active = False
        self._ota_len = 0
        self._ota_buf = bytearray()
        self._ota_sha = b""
        self._ota_seg_mask = 0
        self._ota_rx_max = 0
        self._ota_ready = False               # 完整合法镜像已收（READY_TO_INSTALL 近似）
        self._rx_ota = 0
        # CAN 统计近似口径（DID 0xF102）：tx=产出帧数，rx=收到的控制/诊断帧数
        self._tx_frames = 0
        self._rx_ctrl = 0
        self._rx_diag = 0

    # ---- 0x182 控制请求入口（数据 4 字节）----

    def on_ctrl_req(self, data: bytes, now_ms: Optional[int] = None) -> int:
        """处理 0x182，返回 ack 码。DLC 非 4 按无效帧忽略（返回 0）。"""
        if len(data) != 4:
            return 0
        if now_ms is not None:
            self._now = now_ms
        self._rx_ctrl += 1
        req_type, index, value, _seq = data
        self._last_ctrl_ms = self._now  # 受控态刷新（镜像 can_app.c s_last_ctrl_tick）
        self.mode = MODE_CAN_CTRL  # 收到 PC 控制帧即置 CAN 受控
        if req_type == 0:  # 门
            if not 0 <= index <= 3:
                return ACK_OK  # 参数非法 ECU 侧同样回执但拒绝落地，此处简化
            self.doors[index] = bool(value)
            return ACK_OK
        if req_type == 1:  # 转向灯
            if self.hazard:
                return ACK_REJECT_CONFLICT  # 双闪优先
            if index not in (0, 1):
                return ACK_OK
            if index == 0:
                self.turn_l = bool(value)
            else:
                self.turn_r = bool(value)
            return ACK_OK
        if req_type == 2:  # 双闪
            self.hazard = bool(value)
            if self.hazard:  # 双闪开启自动熄灭独立转向灯
                self.turn_l = False
                self.turn_r = False
            return ACK_OK
        if req_type == 3:  # 故障注入
            self.fault_input = bool(value)
            return ACK_OK
        if req_type == 4:  # 清 DTC
            return self._clear_dtc()
        if req_type == 5:  # Flash 注入（O9）：SIM 无真实 flash，仅校验掩码并回执
            if value > W25_INJ_MASK_MAX:
                return ACK_REJECT_PARAM
            return ACK_OK
        return 0

    def _clear_dtc(self) -> int:
        # 镜像实机规则：存在活动 DTC（任一，含 D1）→ 整体拒绝
        if self._d0_state in (_D_ACTIVE, _D_PENDING, _D_PEND_RECOV) or \
                self._d1_state in (_D_ACTIVE, _D_PENDING, _D_PEND_RECOV):
            return ACK_REJECT_ACTIVE
        # 只清有记录的：已恢复 → 已清除（次数归零）；从未触发保持未触发
        if self._d0_state == _D_RECOVERED:
            self._d0_state = _D_CLEARED
        if self._d1_state == _D_RECOVERED:
            self._d1_state = _D_CLEARED
        self._d0_occurrences = 0
        self._d1_occurrences = 0
        return ACK_OK

    # ---- 周期节拍 ----

    def tick(self, now_ms: int) -> List[CanFrame]:
        """推进时间：D0 状态机去抖 + 产出到期帧（含到期诊断响应）。"""
        self._now = now_ms
        frames: List[CanFrame] = []
        self._update_ctrl_mode(now_ms)
        self._update_d0()
        self._update_d1(now_ms)
        # 到期诊断响应（0x14 异步回执等）
        if self._pending_diag:
            due_now = [p for p in self._pending_diag if now_ms >= p[0]]
            if due_now:
                self._pending_diag = [p for p in self._pending_diag if now_ms < p[0]]
                for _due, payload in due_now:
                    frames.append(self._diag_frame(payload))
        if self._pending_ota:
            due_ota = [p for p in self._pending_ota if now_ms >= p[0]]
            if due_ota:
                self._pending_ota = [p for p in self._pending_ota if now_ms < p[0]]
                for _due, payload in due_ota:
                    frames.append(self._ota_frame(payload))
        if now_ms >= self._next_status:
            self._next_status += STATUS_PERIOD_MS
            frames.append(self._build_status())
        if now_ms >= self._next_dtc:
            self._next_dtc += DTC_PERIOD_MS
            frames.append(self._build_dtc())
        return frames

    # ---- 0x190 OTA 下行入口（镜像 App/ota_task.c，协议见 ota_protocol.py）----

    def on_ota_req(self, data: bytes, now_ms: Optional[int] = None) -> None:
        """处理一帧 0x190，应答 0x191 入 tick 产出队列。"""
        if now_ms is not None:
            self._now = now_ms
        if not data:
            return
        self._rx_ota += 1
        cmd = data[0]
        if cmd == OTA_CMD_BEGIN:
            self._ota_begin(data)
        elif cmd == OTA_CMD_DATA:
            self._ota_data(data)
        elif cmd == OTA_CMD_SHA:
            self._ota_sha_seg(data)
        elif cmd == OTA_CMD_END:
            self._ota_end()
        elif cmd == OTA_CMD_ABORT:
            self._ota_active = False
            self._queue_ota_ack(cmd, OTA_RES_OK, 0)
        else:
            self._queue_ota_ack(cmd, OTA_RES_ERR_STATE, 0)

    def _ota_begin(self, data: bytes) -> None:
        if len(data) != 8:
            self._queue_ota_ack(OTA_CMD_BEGIN, OTA_RES_ERR_LEN, 0)
            return
        length = data[1] | (data[2] << 8) | (data[3] << 16) | (data[4] << 24)
        if not 1 <= length <= 0x000E0000:
            self._queue_ota_ack(OTA_CMD_BEGIN, OTA_RES_ERR_LEN, 0)
            return
        self._ota_len = length
        self._ota_buf = bytearray(b"\xFF" * length)   # SIM 暂存区（实机为 W25Q）
        self._ota_sha = b""
        self._ota_seg_mask = 0
        self._ota_rx_max = 0                  # 连续覆盖水位（镜像 ota_task.c）
        self._ota_pend_bits = 0               # 超前帧位图：bit i ↔ 偏移 rx+4*(i+1)
        self._ota_active = True
        self._ota_ready = False
        self._queue_ota_ack(OTA_CMD_BEGIN, OTA_RES_OK, 0)

    def _ota_data(self, data: bytes) -> None:
        if len(data) != 8 or not self._ota_active:
            self._queue_ota_ack(OTA_CMD_DATA, OTA_RES_ERR_STATE, self._ota_rx_bytes())
            return
        off = data[1] | (data[2] << 8) | (data[3] << 16)
        if off + OTA_DATA_BYTES > self._ota_len:
            self._queue_ota_ack(OTA_CMD_DATA, OTA_RES_ERR_ADDR, self._ota_rx_bytes())
            return
        if off > self._ota_rx_max and off - self._ota_rx_max >= 256:
            self._queue_ota_ack(OTA_CMD_DATA, OTA_RES_ERR_ADDR, self._ota_rx_bytes())
            return
        self._ota_buf[off : off + OTA_DATA_BYTES] = data[4:8]
        if off == self._ota_rx_max:           # 连续推进（镜像 ota_task.c 位图口径）
            self._ota_rx_max += OTA_DATA_BYTES
            self._ota_pend_bits >>= 1
            while self._ota_pend_bits & 1:
                self._ota_pend_bits >>= 1
                self._ota_rx_max += OTA_DATA_BYTES
            if (self._ota_rx_max == self._ota_len
                    or self._ota_rx_max % (OTA_ACK_WINDOW * OTA_DATA_BYTES) == 0):
                self._queue_ota_ack(OTA_CMD_DATA, OTA_RES_OK, self._ota_rx_bytes())
        elif off > self._ota_rx_max:          # 超前帧：登记不 ACK（PC 超时重发补洞）
            bit = (off - self._ota_rx_max) // OTA_DATA_BYTES - 1
            self._ota_pend_bits |= 1 << bit
        else:                                 # 重发重复帧：幂等重写 + 补 ACK
            self._queue_ota_ack(OTA_CMD_DATA, OTA_RES_OK, self._ota_rx_bytes())

    def _ota_sha_seg(self, data: bytes) -> None:
        if len(data) != 8 or not self._ota_active:
            self._queue_ota_ack(OTA_CMD_SHA, OTA_RES_ERR_STATE, 0)
            return
        seg = data[1]
        if seg >= OTA_SHA_SEG_NUM:
            self._queue_ota_ack(OTA_CMD_SHA, OTA_RES_ERR_ADDR, 0)
            return
        buf = bytearray(self._ota_sha.ljust(32, b"\x00"))
        start = seg * OTA_SHA_SEG_BYTES
        for i in range(OTA_SHA_SEG_BYTES):
            idx = start + i
            if idx < 32:
                buf[idx] = data[2 + i]
        self._ota_sha = bytes(buf)
        self._ota_seg_mask |= 1 << seg
        self._queue_ota_ack(OTA_CMD_SHA, OTA_RES_OK, 0)

    def _ota_end(self) -> None:
        rx = self._ota_rx_bytes()
        if not self._ota_active:
            self._queue_ota_ack(OTA_CMD_END, OTA_RES_ERR_STATE, rx)
            return
        if rx != self._ota_len:
            self._queue_ota_ack(OTA_CMD_END, OTA_RES_ERR_LEN, rx)
            return
        if self._ota_seg_mask != (1 << OTA_SHA_SEG_NUM) - 1:
            self._queue_ota_ack(OTA_CMD_END, OTA_RES_ERR_SHA_SEG, rx)
            return
        if hashlib.sha256(bytes(self._ota_buf)).digest() != self._ota_sha:
            self._queue_ota_ack(OTA_CMD_END, OTA_RES_ERR_SHA, rx)
            return
        self._ota_active = False
        self._ota_ready = True
        self._queue_ota_ack(OTA_CMD_END, OTA_RES_OK, rx)

    def _ota_rx_bytes(self) -> int:
        return self._ota_rx_max

    def _queue_ota_ack(self, cmd: int, result: int, rx: int) -> None:
        payload = bytes((
            cmd,
            result,
            rx & 0xFF,
            (rx >> 8) & 0xFF,
            (rx >> 16) & 0xFF,
            (rx >> 24) & 0xFF,
            0,
            0,
        ))
        self._pending_ota.append((self._now, payload))

    def _ota_frame(self, payload: bytes) -> CanFrame:
        self._tx_frames += 1
        return CanFrame(CAN_ID_OTA_UP, payload, source="SIM")

    # ---- 0x700 诊断请求入口（镜像 App/diag_svc.c，格式以 diag_svc.h 为权威）----

    def on_diag_req(self, data: bytes, now_ms: Optional[int] = None) -> None:
        """处理 0x700 单帧请求，响应帧进入 tick 产出队列。
        格式非法（非 SF/长度不符）按 ECU 口径回否定响应；DLC<2 忽略不响应。"""
        if now_ms is not None:
            self._now = now_ms
        self._rx_diag += 1
        if len(data) < 2:
            return  # 连 PCI+SID 都不完整，与 ECU 一致不响应
        pci = data[0]
        sf_len = pci & 0x0F
        payload = data[1 : sf_len + 1]
        if pci & 0xF0 or sf_len == 0 or len(data) < sf_len + 1:
            self._queue_diag_rsp(bytes((SID_NEGATIVE, data[1], NRC_BAD_LENGTH)), 0)
            return
        sid = payload[0]
        if sid == SID_RDBI:
            self._diag_rdbi(payload)
        elif sid == SID_RDTCI:
            self._diag_rdtci(payload)
        elif sid == SID_CDTCI:
            self._diag_cdtci(payload)
        else:
            self._queue_diag_rsp(bytes((SID_NEGATIVE, sid, NRC_SERVICE_UNSUPPORTED)), 0)

    def _diag_rdbi(self, payload: bytes) -> None:
        if len(payload) != 3:
            self._queue_diag_rsp(bytes((SID_NEGATIVE, SID_RDBI, NRC_BAD_LENGTH)), 0)
            return
        did = (payload[1] << 8) | payload[2]
        out = self._did_read(did)
        if out is None:
            self._queue_diag_rsp(
                bytes((SID_NEGATIVE, SID_RDBI, NRC_REQUEST_OUT_OF_RANGE)), 0
            )
            return
        rsp = bytes((SID_RDBI_POS, (did >> 8) & 0xFF, did & 0xFF)) + out
        self._queue_diag_rsp(rsp, 0)

    def _diag_rdtci(self, payload: bytes) -> None:
        if len(payload) < 2:
            self._queue_diag_rsp(bytes((SID_NEGATIVE, SID_RDTCI, NRC_BAD_LENGTH)), 0)
            return
        sub = payload[1]
        if sub == 0x01:  # 有记录 DTC 数量（含已清除，D0/D1 已接线）
            if len(payload) != 2:
                self._queue_diag_rsp(bytes((SID_NEGATIVE, SID_RDTCI, NRC_BAD_LENGTH)), 0)
                return
            cnt = sum(1 for s in (self._d0_state, self._d1_state) if s != _D_NONE)
            self._queue_diag_rsp(bytes((SID_RDTCI_POS, sub, cnt)), 0)
        elif sub == 0x02:  # 查询单个 DTC
            if len(payload) != 3:
                self._queue_diag_rsp(bytes((SID_NEGATIVE, SID_RDTCI, NRC_BAD_LENGTH)), 0)
                return
            dtc_id = payload[2]
            if dtc_id >= 5:  # 模拟 D0/D1 已接线，D3/D4 恒 NONE 仍可查询
                self._queue_diag_rsp(
                    bytes((SID_NEGATIVE, SID_RDTCI, NRC_REQUEST_OUT_OF_RANGE)), 0
                )
                return
            states = {0: self._d0_state, 1: self._d1_state}
            occs = {0: self._d0_occurrences, 1: self._d1_occurrences}
            state = states.get(dtc_id, _D_NONE)
            occ = occs.get(dtc_id, 0)
            self._queue_diag_rsp(bytes((SID_RDTCI_POS, sub, dtc_id, state, occ)), 0)
        else:
            self._queue_diag_rsp(bytes((SID_NEGATIVE, SID_RDTCI, NRC_SUBFUNC_UNSUPPORTED)), 0)

    def _diag_cdtci(self, payload: bytes) -> None:
        if len(payload) != 2:
            self._queue_diag_rsp(bytes((SID_NEGATIVE, SID_CDTCI, NRC_BAD_LENGTH)), 0)
            return
        dtc_id = payload[1]
        if dtc_id != DTC_CLEAR_ALL and dtc_id >= 5:
            self._queue_diag_rsp(
                bytes((SID_NEGATIVE, SID_CDTCI, NRC_REQUEST_OUT_OF_RANGE)), 0
            )
            return
        # 镜像实机 Dtc_Clear(id)：目标 id（或 ALL 的任一成员）活动/待确认/待恢复
        # → 拒绝（NRC 0x22）；0x14 经 vehicle_sm 队列异步裁决，响应延迟发出
        if dtc_id == DTC_CLEAR_ALL:
            reject = (self._d0_state in (_D_ACTIVE, _D_PENDING, _D_PEND_RECOV)
                      or self._d1_state in (_D_ACTIVE, _D_PENDING, _D_PEND_RECOV))
        elif dtc_id == 0:
            reject = self._d0_state in (_D_ACTIVE, _D_PENDING, _D_PEND_RECOV)
        elif dtc_id == 1:
            reject = self._d1_state in (_D_ACTIVE, _D_PENDING, _D_PEND_RECOV)
        else:
            reject = False  # D2/D3/D4 模拟未接线，恒无记录
        if reject:
            self._queue_diag_rsp(
                bytes((SID_NEGATIVE, SID_CDTCI, NRC_CONDITIONS_NOT_CORRECT)),
                DIAG_CLEAR_DELAY_MS,
            )
            return
        # 只清有记录的：已恢复→已清除（次数归零）；无匹配记录仍肯定响应
        if dtc_id in (DTC_CLEAR_ALL, 0) and self._d0_state == _D_RECOVERED:
            self._d0_state = _D_CLEARED
        if dtc_id in (DTC_CLEAR_ALL, 1) and self._d1_state == _D_RECOVERED:
            self._d1_state = _D_CLEARED
        if dtc_id in (DTC_CLEAR_ALL, 0):
            self._d0_occurrences = 0
        if dtc_id in (DTC_CLEAR_ALL, 1):
            self._d1_occurrences = 0
        self._queue_diag_rsp(bytes((SID_CDTCI_POS,)), DIAG_CLEAR_DELAY_MS)

    def _queue_diag_rsp(self, payload: bytes, delay_ms: int) -> None:
        self._pending_diag.append((self._now + delay_ms, payload))

    def _diag_frame(self, payload: bytes) -> CanFrame:
        self._tx_frames += 1
        return CanFrame(CAN_ID_DIAG_RSP, encode_diag_sf(payload), source="SIM")

    def _did_read(self, did: int) -> Optional[bytes]:
        """DID 数据（镜像 diag_svc.h DID 表）。不支持返回 None。"""
        if did == DID_DOOR:
            return bytes((sum(1 << i for i, o in enumerate(self.doors) if o),))
        if did == DID_LIGHT:
            mask = (1 if self.turn_l else 0) | (2 if self.turn_r else 0) | (4 if self.hazard else 0)
            return bytes((mask,))
        if did == DID_FW_VERSION:
            return bytes((0, 3))  # 对齐 can_proto.h 0.3
        if did == DID_ECU_MODE:
            return bytes((self.mode,))
        if did == DID_CAN_STATS:
            return bytes(
                (
                    min(self._tx_frames, 255),
                    min(self._rx_ctrl + self._rx_diag, 255),
                    0,  # 模拟无溢出
                    0,  # 模拟无错误
                )
            )
        if did == DID_OTA_STATUS:
            # 0x00=无升级 0x02=镜像已收齐且校验通过（READY_TO_INSTALL 近似）
            return bytes((0x02 if self._ota_ready else 0x00,))
        if did == DID_HEALTH:
            return bytes((0x01 if self._active_mask() else 0x00,))
        return None

    def _update_ctrl_mode(self, now_ms: int) -> None:
        """受控模式裁决（镜像 can_app.c 主循环）：静默 >=5s 回退本地模式。"""
        if (self._last_ctrl_ms is not None
                and (now_ms - self._last_ctrl_ms) >= CTRL_SILENT_TIMEOUT_MS):
            self.mode = MODE_LOCAL_SIM

    def _update_d1(self, now_ms: int) -> None:
        """D1 CAN_COMM_ERROR（镜像 dtc_mgr D1 规则：confirm=1/recover=1 周期，
        非锁存）。条件 = 曾受控且静默 >=5s（仅受控模式生效，从未受控不触发）。"""
        cond = (self._last_ctrl_ms is not None
                and (now_ms - self._last_ctrl_ms) >= CTRL_SILENT_TIMEOUT_MS)
        if cond:
            if self._d1_state in (_D_NONE, _D_CLEARED):
                self._d1_state = _D_ACTIVE  # confirm=1 立即活动
                self._d1_occurrences += 1
            elif self._d1_state == _D_PENDING:
                self._d1_counter += 1
                if self._d1_counter >= 1:
                    self._d1_state = _D_ACTIVE
                    self._d1_occurrences += 1
            elif self._d1_state == _D_RECOVERED:
                self._d1_state = _D_PENDING  # 非锁存：重新进待确认
                self._d1_counter = 0
            elif self._d1_state == _D_PEND_RECOV:
                self._d1_state = _D_ACTIVE  # 恢复期内条件复现，回活动
        else:
            if self._d1_state == _D_ACTIVE:
                self._d1_state = _D_PEND_RECOV
                self._d1_counter = 0
            elif self._d1_state == _D_PEND_RECOV:
                self._d1_counter += 1
                if self._d1_counter >= 1:
                    self._d1_state = _D_RECOVERED

    def _update_d0(self) -> None:
        if self.fault_input:
            if self._d0_state in (_D_NONE, _D_CLEARED):
                self._d0_state = _D_PENDING
                self._d0_counter = 0
            if self._d0_state == _D_PENDING:
                self._d0_counter += 1
                if self._d0_counter >= _DEBOUNCE_TICKS:
                    self._d0_state = _D_ACTIVE
                    self._d0_occurrences += 1
                    self._d0_ever_recorded = True
        else:
            if self._d0_state == _D_ACTIVE:
                self._d0_state = _D_PEND_RECOV
                self._d0_counter = 0
            elif self._d0_state == _D_PEND_RECOV:
                self._d0_counter += 1
                if self._d0_counter >= _DEBOUNCE_TICKS:
                    self._d0_state = _D_RECOVERED

    def _build_status(self) -> CanFrame:
        door_mask = sum(1 << i for i, open_ in enumerate(self.doors) if open_)
        light_mask = (1 if self.turn_l else 0) | (2 if self.turn_r else 0) | (4 if self.hazard else 0)
        fault = 1 if self._d0_state == _D_ACTIVE else 0
        health = 0x01 if self._active_mask() else 0x00
        data = bytes(
            (
                door_mask,
                light_mask,
                self.mode,
                fault,
                0,  # FW_MAJOR
                3,  # FW_MINOR（对齐 can_proto.h 0.3）
                health,
                self._status_roll,
            )
        )
        self._status_roll = (self._status_roll + 1) & 0xFF
        self._tx_frames += 1
        return CanFrame(CAN_ID_STATUS, data, source="SIM")

    def _build_dtc(self) -> CanFrame:
        recovered = ((0x01 if self._d0_state == _D_RECOVERED else 0x00)
                     | (0x02 if self._d1_state == _D_RECOVERED else 0x00))
        data = bytes(
            (
                self._active_mask(),
                recovered,
                self._d0_occurrences,
                0,  # D2 溢出次数（模拟未接线）
                0,
                0,
                0,
                self._dtc_roll,
            )
        )
        self._dtc_roll = (self._dtc_roll + 1) & 0xFF
        self._tx_frames += 1
        return CanFrame(CAN_ID_DTC, data, source="SIM")

    def _active_mask(self) -> int:
        # ECU 侧活动掩码含待确认/待恢复（与 0x181 b0 口径一致）
        mask = 0
        if self._d0_state in (_D_PENDING, _D_ACTIVE, _D_PEND_RECOV):
            mask |= 0x01
        if self._d1_state in (_D_PENDING, _D_ACTIVE, _D_PEND_RECOV):
            mask |= 0x02
        return mask
