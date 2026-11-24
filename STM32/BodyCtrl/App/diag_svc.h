/**
  ******************************************************************************
  * @file    diag_svc.h
  * @brief   有限 UDS 子集诊断服务（0x700 请求 / 0x708 响应，任务书 §10 诊断服务）
  *
  * 范围声明（诚实边界，不得越线宣称）：
  *   - 本模块实现"有限诊断子集"，不是完整 UDS（ISO 14229）；
  *   - 仅支持 Classic CAN 单帧（SF）：请求/响应有效载荷（PCI 后的字节）<=7，
  *     首字节高半字节非 0（FF/CF 等）一律否定响应 NRC 0x13（此时 byte2 回显
  *     的"SID"取自请求 byte1，多帧时该字节实为长度字段，仅供 PC 定位）；
  *   - 不实现会话管理（0x10/0x3E 未实现，请求返回 NRC 0x11），
  *     所有 DID 默认会话可用，无安全访问；
  *   - 不实现来源认证/数字签名。
  *
  * 请求帧格式（0x700，单帧）：
  *   byte0 = PCI（低半字节 = 后续字节数 n，n>=1）
  *   byte1..n = 诊断数据（byte1 = SID）
  *
  * 响应帧格式（0x708，单帧，DLC = 1+有效载荷长度）：
  *   肯定响应：byte0=PCI, byte1=SID+0x40, ...
  *   否定响应：byte0=0x03, byte1=0x7F, byte2=原 SID, byte3=NRC
  *
  * 支持的服务（任务书"优先实现"三项）：
  *   0x22 readDataByIdentifier        肯定响应 0x62
  *   0x19 readDTCInformation          肯定响应 0x59（子集，见下）
  *   0x14 clearDiagnosticInformation  肯定响应 0x54（异步裁决，见下）
  *
  * 0x22 请求：PCI, 0x22, DID_hi, DID_lo（单 DID；支持多 DID 报文格式但
  *   单帧容量不允许，长度 !=3 一律 NRC 0x13）
  *   响应：PCI, 0x62, DID_hi, DID_lo, DID 数据...
  *
  * DID 表（会话范围均为"默认会话"；此表为协议文档，改动必须同步 PC 侧与文档）：
  *   DID     名称          数据长度  字段定义
  *   0x0100  门状态        1 字节    bit0=FL bit1=FR bit2=RL bit3=RR（1=OPEN）
  *   0x0101  灯光状态      1 字节    bit0=转向L bit1=转向R bit2=双闪（1=ON）
  *   0xF100  固件版本      2 字节    byte0=主版本 byte1=次版本（同 0x180 byte4/5）
  *   0xF101  ECU 运行模式  1 字节    0x01=本地模拟 0x02=CAN 受控（同 0x180 byte2）
  *   0xF102  CAN 统计      4 字节    tx_ok/rx_ok/rx_overrun/err_count（各饱和 255）
  *   0xF103  OTA 状态      1 字节    0x00=OTA 未实现（预留，OTA 模块上线后扩展）
  *   0xF104  健康状态      1 字节    0x00=无活动 DTC 0x01=有活动 DTC
  *   错误条件：不支持的 DID -> NRC 0x31 requestOutOfRange
  *
  * 0x19 子集（项目自定义格式，偏离 ISO 14229 之处均已声明）：
  *   子功能 0x01 报告有记录 DTC 数量：
  *     请求  PCI, 0x19, 0x01（长度必须 2）
  *     响应  PCI, 0x59, 0x01, count（count = 状态 != 未触发的 DTC 数，含已清除）
  *   子功能 0x02 查询单个 DTC（单帧容量限制，不支持 ISO 状态掩码批量报告，
  *     PC 侧按 DTC 表逐个查询）：
  *     请求  PCI, 0x19, 0x02, dtc_id（dtc_id = 项目 DTC 编号 0..4，长度必须 3）
  *     响应  PCI, 0x59, 0x02, dtc_id, state, occur_cnt
  *       state = dtc_mgr 项目状态编码：0=未触发 1=待确认 2=活动 3=待恢复
  *               4=已恢复 5=已清除（非 ISO 14229 状态位图——项目子集，
  *               可区分"未触发/已清除"，弥补 0x181 无"曾记录"字段的缺口）
  *       occur_cnt = 累计触发次数（饱和 255）
  *   其他子功能 -> NRC 0x12 subFunctionNotSupported
  *   dtc_id 非法（>=5）-> NRC 0x31
  *
  * 0x14（项目自定义格式：1 字节 DTC 编号替代标准 3 字节 DTC 组，单帧限制）：
  *   请求  PCI, 0x14, dtc_id（dtc_id = 0..4 或 0xFF=全部，长度必须 2）
  *   清除必须经 vehicle_sm 请求队列裁决（VEH_REQ_DTC_CLEAR，VEH_SRC_CAN），
  *   不本地伪造成功；裁决异步，响应经 Diag_Poll 跟踪回执后发出：
  *     裁决 OK               -> 肯定响应 PCI, 0x54
  *     裁决 REJECT_ACTIVE    -> NRC 0x22 conditionsNotCorrect（活动/待确认 DTC）
  *     提交即 QUEUE_FULL     -> NRC 0x78 responsePending（PC 应稍后重试）
  *     序号匹配超时(500ms)   -> 复读 DTC 状态验证：目标 DTC 均已转已清除
  *                              -> 肯定响应；否则 NRC 0x22
  *   清除无匹配记录（未触发/已清除）按 UDS 0x14 语义仍返回肯定响应。
  *
  * 否定响应码（NRC）汇总：
  *   0x11 serviceNotSupported           未知 SID（含 0x10/0x3E 未实现）
  *   0x12 subFunctionNotSupported       0x19 未知子功能
  *   0x13 incorrectMessageLengthOrInvalidFormat  长度非法/非单帧 PCI
  *   0x22 conditionsNotCorrect          活动故障拒绝清除/状态机未就绪
  *   0x31 requestOutOfRange             非法 DID / 非法 DTC 编号
  *   0x78 responsePending               请求队列满，请重试
  *
  * 并发模型：Diag_ProcessRequest / Diag_Poll 仅 canTask 调用（无内部加锁）；
  * 0x14 为"至多一个挂起清除"模型——新 0x14 请求覆盖旧挂起（诊断请求串行）。
  ******************************************************************************
  */
#ifndef __DIAG_SVC_H
#define __DIAG_SVC_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* ---------------- SID ---------------- */
#define DIAG_SID_RDBI       0x22U   /* readDataByIdentifier */
#define DIAG_SID_RDTCI      0x19U   /* readDTCInformation */
#define DIAG_SID_CDTCI      0x14U   /* clearDiagnosticInformation */

/* ---------------- DID 定义（见文件头 DID 表） ---------------- */
#define DIAG_DID_DOOR       0x0100U
#define DIAG_DID_LIGHT      0x0101U
#define DIAG_DID_FW_VER     0xF100U
#define DIAG_DID_ECU_MODE   0xF101U
#define DIAG_DID_CAN_STATS  0xF102U
#define DIAG_DID_OTA_STATUS 0xF103U
#define DIAG_DID_HEALTH     0xF104U

/* ---------------- 否定响应 ---------------- */
#define DIAG_NEG_SID        0x7FU
#define DIAG_NRC_SERVICE_UNSUPPORTED    0x11U
#define DIAG_NRC_SUBFUNC_UNSUPPORTED    0x12U
#define DIAG_NRC_BAD_LENGTH             0x13U
#define DIAG_NRC_CONDITIONS_NOT_CORRECT 0x22U
#define DIAG_NRC_REQUEST_OUT_OF_RANGE   0x31U
#define DIAG_NRC_RESPONSE_PENDING       0x78U

/**
  * @brief 处理 0x700 诊断请求（canTask RX 消费上下文调用）
  * @param data     报文数据（最多 8 字节）
  * @param dlc      数据长度
  * @param resp     响应缓冲（含 PCI 首字节）
  * @param resp_len 输出：响应有效长度（字节）
  * @return 1=resp 中有响应需发送（0x708）；0=无响应（0x14 挂起待回执/格式不完整）
  */
int Diag_ProcessRequest(const uint8_t *data, uint8_t dlc,
                        uint8_t resp[8], uint8_t *resp_len);

/**
  * @brief 周期轮询（canTask 主循环每轮调用）：跟踪 0x14 清除回执/超时
  * @return 1=resp 中有响应需发送；0=无
  */
int Diag_Poll(uint8_t resp[8], uint8_t *resp_len);

#ifdef __cplusplus
}
#endif

#endif /* __DIAG_SVC_H */
