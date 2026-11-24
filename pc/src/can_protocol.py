"""CAN 协议编解码（PC 侧，镜像 STM32 App/can_proto.h —— 该头文件为权威定义）。

报文 ID：
    0x180  ECU -> PC  周期状态报文（500ms）
    0x181  ECU -> PC  DTC 与故障统计（500ms）
    0x182  PC -> ECU  车身控制请求（DLC=4，项目补充定义）
    0x700 / 0x708    诊断请求/响应（有限 UDS 子集，单帧，见下方诊断段）

0x180 字段（DLC=8）：
    b0 门掩码   bit0=FL bit1=FR bit2=RL bit3=RR（1=OPEN）
    b1 灯掩码   bit0=转向L bit1=转向R bit2=双闪（1=ON）
    b2 模式     0x01=本地模拟 0x02=CAN 受控
    b3 故障指示 0x00/0x01
    b4/b5 固件主/次版本
    b6 健康     0x00=OK（有活动 DTC 时 ECU 侧置非 0）
    b7 滚动计数

0x181 字段（DLC=8）：
    b0 活动掩码   bit0..4=D0..D4
    b1 已恢复掩码 bit0..4=D0..D4
    b2 D0 累计次数  b3 D2 累计次数
    b4-b6 保留     b7 滚动计数

0x182 字段（DLC=4）：
    b0 type（0 门/1 转向/2 双闪/3 故障注入/4 清 DTC/5 Flash 注入）
    b1 index（门 0-3 / 转向 0-1 / 清 DTC=DTC 号或 0xFF=全部；type5 恒 0）
    b2 value（0/1；type5 时=W25Q 注入掩码 0x00-0x07）
    b3 seq（PC 侧序号）
"""

from __future__ import annotations

from dataclasses import dataclass

# ---- CAN ID ----
CAN_ID_STATUS = 0x180
CAN_ID_DTC = 0x181
CAN_ID_CTRL_REQ = 0x182
CAN_ID_DIAG_REQ = 0x700
CAN_ID_DIAG_RSP = 0x708
CAN_ID_OTA_DOWN = 0x190   # PC -> ECU OTA 下行（协议见 ota_protocol.py）
CAN_ID_OTA_UP = 0x191     # ECU -> PC OTA 应答

# ---- ECU 运行模式（0x180 b2）----
MODE_LOCAL_SIM = 0x01
MODE_CAN_CTRL = 0x02

# ---- 门位掩码（0x180 b0）----
DOOR_FL = 0x01
DOOR_FR = 0x02
DOOR_RL = 0x04
DOOR_RR = 0x08
DOOR_MASK_ALL = 0x0F

# ---- 灯位掩码（0x180 b1）----
LIGHT_TURN_L = 0x01
LIGHT_TURN_R = 0x02
LIGHT_HAZARD = 0x04
LIGHT_MASK_ALL = 0x07

# ---- 0x182 请求类型 ----
CTRL_TYPE_DOOR = 0
CTRL_TYPE_TURN = 1
CTRL_TYPE_HAZARD = 2
CTRL_TYPE_FAULT_INJECT = 3
CTRL_TYPE_DTC_CLEAR = 4
CTRL_TYPE_FLASH_INJECT = 5  # value=W25Q 注入掩码 0x00-0x07（O9，镜像 bsp_w25q128.h W25_INJ_*）

# ---- W25Q Flash 注入掩码（0x182 type5 value，镜像 bsp_w25q128.h）----
W25_INJ_FAIL_WRITE = 0x01       # 页编程返回失败（不碰总线）
W25_INJ_FAIL_ERASE = 0x02       # 扇区擦除返回失败（不碰总线）
W25_INJ_ERASE_THEN_FAIL = 0x04  # 擦除真实执行后报失败（破坏暂存区，测 BL 防御）
W25_INJ_MASK_MAX = 0x07

# ---- DTC 编号（bit0..4 = D0..D4）----
DTC_SIM_INPUT_FAULT = 0
DTC_CAN_COMM_ERROR = 1
DTC_CAN_RX_OVERFLOW = 2
DTC_FLASH_ERROR = 3
DTC_OTA_IMAGE_ERROR = 4
DTC_COUNT = 5
DTC_MASK_ALL = 0x1F
DTC_CLEAR_ALL = 0xFF  # 0x14/0x182 清除通配（镜像 dtc_mgr.h DTC_ID_ALL）

DTC_NAMES = (
    "SIM_INPUT_FAULT",
    "CAN_COMM_ERROR",
    "CAN_RX_OVERFLOW",
    "FLASH_ERROR",
    "OTA_IMAGE_ERROR",
)


class CanDecodeError(ValueError):
    """帧格式非法（DLC 不足 / 越界字段）。"""


@dataclass(frozen=True)
class StatusFrame:
    """0x180 解码结果。"""

    door_mask: int
    light_mask: int
    mode: int
    fault: int
    fw_major: int
    fw_minor: int
    health: int
    roll_cnt: int

    @property
    def fw_version(self) -> str:
        return f"{self.fw_major}.{self.fw_minor}.0"


def decode_status(data: bytes) -> StatusFrame:
    """解码 0x180。DLC 必须 = 8，否则抛 CanDecodeError。"""
    if len(data) != 8:
        raise CanDecodeError(f"0x180 DLC must be 8, got {len(data)}")
    mode = data[2]
    if mode not in (MODE_LOCAL_SIM, MODE_CAN_CTRL):
        raise CanDecodeError(f"0x180 invalid mode 0x{mode:02X}")
    fault = data[3]
    if fault not in (0, 1):
        raise CanDecodeError(f"0x180 invalid fault 0x{fault:02X}")
    return StatusFrame(
        door_mask=data[0] & 0x0F,
        light_mask=data[1] & 0x07,
        mode=mode,
        fault=fault,
        fw_major=data[4],
        fw_minor=data[5],
        health=data[6],
        roll_cnt=data[7],
    )


@dataclass(frozen=True)
class DtcFrame:
    """0x181 解码结果。"""

    active_mask: int
    recovered_mask: int
    cnt_sim: int  # D0 累计触发次数
    cnt_ovf: int  # D2 累计触发次数
    roll_cnt: int


def decode_dtc(data: bytes) -> DtcFrame:
    """解码 0x181。DLC 必须 = 8，否则抛 CanDecodeError。"""
    if len(data) != 8:
        raise CanDecodeError(f"0x181 DLC must be 8, got {len(data)}")
    return DtcFrame(
        active_mask=data[0] & DTC_MASK_ALL,
        recovered_mask=data[1] & DTC_MASK_ALL,
        cnt_sim=data[2],
        cnt_ovf=data[3],
        roll_cnt=data[7],
    )


def encode_ctrl_req(req_type: int, index: int, value: int, seq: int) -> bytes:
    """编码 0x182 控制请求（DLC=4）。参数越界抛 ValueError。
    type5（Flash 注入）value 允许 0..0x07 位掩码，其余类型 0/1。"""
    if not 0 <= req_type <= CTRL_TYPE_FLASH_INJECT:
        raise ValueError(f"ctrl type {req_type} out of range 0..{CTRL_TYPE_FLASH_INJECT}")
    if not 0 <= index <= 0xFF:
        raise ValueError(f"index {index} out of range 0..255")
    v_max = W25_INJ_MASK_MAX if req_type == CTRL_TYPE_FLASH_INJECT else 1
    if not 0 <= value <= v_max:
        raise ValueError(f"value {value} out of range 0..{v_max}")
    if not 0 <= seq <= 0xFF:
        raise ValueError(f"seq {seq} out of range 0..255")
    return bytes((req_type, index, value, seq))


@dataclass(frozen=True)
class CanFrame:
    """统一帧表示；source 标注数据来源（'SIM'=模拟 / 'HW'=硬件适配器）。"""

    can_id: int
    data: bytes
    source: str = "SIM"


# =====================================================================
# 诊断帧编解码（0x700/0x708，有限 UDS 子集）
# 权威定义：STM32 App/diag_svc.h（PC 侧镜像，两处必须同步修改）。
# 限制声明：仅支持 Classic CAN 单帧（SF），有效载荷 <=7 字节，
#           不实现完整 ISO-TP 多帧——偏离 ISO 14229 之处以 diag_svc.h 为准。
# =====================================================================

# ---- SID ----
SID_RDBI = 0x22          # readDataByIdentifier
SID_RDTCI = 0x19         # readDTCInformation
SID_CDTCI = 0x14         # clearDiagnosticInformation
SID_RDBI_POS = 0x62      # 0x22 肯定响应
SID_RDTCI_POS = 0x59     # 0x19 肯定响应
SID_CDTCI_POS = 0x54     # 0x14 肯定响应
SID_NEGATIVE = 0x7F

# ---- NRC（否定响应码，镜像 diag_svc.h）----
NRC_SERVICE_UNSUPPORTED = 0x11
NRC_SUBFUNC_UNSUPPORTED = 0x12
NRC_BAD_LENGTH = 0x13
NRC_CONDITIONS_NOT_CORRECT = 0x22
NRC_REQUEST_OUT_OF_RANGE = 0x31
NRC_RESPONSE_PENDING = 0x78
NRC_NAMES = {
    NRC_SERVICE_UNSUPPORTED: "serviceNotSupported",
    NRC_SUBFUNC_UNSUPPORTED: "subFunctionNotSupported",
    NRC_BAD_LENGTH: "incorrectMessageLengthOrInvalidFormat",
    NRC_CONDITIONS_NOT_CORRECT: "conditionsNotCorrect",
    NRC_REQUEST_OUT_OF_RANGE: "requestOutOfRange",
    NRC_RESPONSE_PENDING: "responsePending",
}

# ---- DID（默认会话可用，无安全访问）----
DID_DOOR = 0x0100
DID_LIGHT = 0x0101
DID_FW_VERSION = 0xF100
DID_ECU_MODE = 0xF101
DID_CAN_STATS = 0xF102
DID_OTA_STATUS = 0xF103
DID_HEALTH = 0xF104
DID_NAMES = {
    DID_DOOR: "DOOR_STATE",
    DID_LIGHT: "LIGHT_STATE",
    DID_FW_VERSION: "FW_VERSION",
    DID_ECU_MODE: "ECU_MODE",
    DID_CAN_STATS: "CAN_STATS",
    DID_OTA_STATUS: "OTA_STATUS",
    DID_HEALTH: "HEALTH_STATE",
}

# ---- 0x19 子功能 ----
DTC_SUBFUNC_COUNT = 0x01   # 报告有记录 DTC 数量
DTC_SUBFUNC_READ = 0x02    # 查询单个 DTC

# ---- 0x19/0x02 DTC 项目状态编码（非 ISO 14229 位图，镜像 dtc_mgr 六态）----
DTC_STATE_NONE = 0
DTC_STATE_PENDING = 1
DTC_STATE_ACTIVE = 2
DTC_STATE_PENDING_RECOVER = 3
DTC_STATE_RECOVERED = 4
DTC_STATE_CLEARED = 5
DTC_PROJECT_STATE_NAMES = {
    DTC_STATE_NONE: "NONE",
    DTC_STATE_PENDING: "PENDING",
    DTC_STATE_ACTIVE: "ACTIVE",
    DTC_STATE_PENDING_RECOVER: "PENDING_RECOVER",
    DTC_STATE_RECOVERED: "RECOVERED",
    DTC_STATE_CLEARED: "CLEARED",
}

DIAG_SF_MAX_PAYLOAD = 7   # 单帧有效载荷上限（PCI 后的字节数）


def encode_diag_sf(payload: bytes) -> bytes:
    """构造 0x700 单帧：byte0=PCI（低半字节=载荷长度），后接载荷。
    载荷为空或 >7 字节抛 ValueError（多帧不支持，须文档声明）。"""
    n = len(payload)
    if not 1 <= n <= DIAG_SF_MAX_PAYLOAD:
        raise ValueError(f"diag SF payload must be 1..{DIAG_SF_MAX_PAYLOAD} bytes, got {n}")
    return bytes((n,)) + payload


def decode_diag_sf(data: bytes) -> bytes:
    """解析 0x708 单帧，返回有效载荷（PCI 之后的字节）。
    非 SF PCI / 空载荷 / DLC 不足抛 CanDecodeError。帧尾填充字节忽略。"""
    if len(data) < 1:
        raise CanDecodeError("diag frame empty")
    if data[0] & 0xF0:
        raise CanDecodeError(f"diag multi-frame PCI 0x{data[0]:02X} not supported")
    n = data[0] & 0x0F
    if n == 0:
        raise CanDecodeError("diag SF length 0")
    if len(data) < n + 1:
        raise CanDecodeError(f"diag SF truncated: PCI says {n}, got {len(data) - 1}")
    return data[1 : n + 1]


def encode_read_did(did: int) -> bytes:
    """0x22 请求载荷：SID + DID16。"""
    if not 0x0000 <= did <= 0xFFFF:
        raise ValueError(f"DID {did} out of range")
    return bytes((SID_RDBI, (did >> 8) & 0xFF, did & 0xFF))


def encode_read_dtc_count() -> bytes:
    """0x19/0x01 请求载荷：报告有记录 DTC 数量。"""
    return bytes((SID_RDTCI, DTC_SUBFUNC_COUNT))


def encode_read_dtc(dtc_id: int) -> bytes:
    """0x19/0x02 请求载荷：查询单个 DTC（dtc_id 0..4）。"""
    if not 0 <= dtc_id < DTC_COUNT:
        raise ValueError(f"dtc_id {dtc_id} out of range 0..{DTC_COUNT - 1}")
    return bytes((SID_RDTCI, DTC_SUBFUNC_READ, dtc_id))


def encode_clear_dtc(dtc_id: int) -> bytes:
    """0x14 请求载荷（项目格式：1 字节 DTC 编号替代标准 3 字节 DTC 组）。"""
    if not (dtc_id == DTC_CLEAR_ALL or 0 <= dtc_id < DTC_COUNT):
        raise ValueError(f"dtc_id {dtc_id} must be 0..{DTC_COUNT - 1} or 0xFF")
    return bytes((SID_CDTCI, dtc_id))


@dataclass(frozen=True)
class DiagResponse:
    """0x708 解析结果。positive=肯定响应；否定时 nrc/nrc_name 有效。"""

    positive: bool
    sid: int                 # 归一为请求 SID（肯定响应 = 帧 SID - 0x40）
    payload: bytes           # 完整 0x708 有效载荷（含响应 SID）
    nrc: int = 0
    data: dict = None        # 高层解析结果（按响应类型，见 diagnostic_service）

    @property
    def nrc_name(self) -> str:
        return NRC_NAMES.get(self.nrc, f"0x{self.nrc:02X}")
