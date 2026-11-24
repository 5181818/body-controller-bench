/**
  ******************************************************************************
  * @file    can_proto.h
  * @brief   CAN 报文定义与编解码（依据项目任务书 §CAN 参数，500 kbit/s）
  *
  * 报文 ID 表（与项目任务书一致）：
  *   0x180  ECU -> PC  周期状态报文（500ms 周期）
  *   0x181  ECU -> PC  DTC 与故障统计（500ms 周期，字段见下）
  *   0x700  PC -> ECU  诊断请求（有限 UDS 子集，单帧，格式见 diag_svc.h）
  *   0x708  ECU -> PC  诊断响应（有限 UDS 子集，单帧，格式见 diag_svc.h）
  *   0x182  PC -> ECU  车身控制请求（任务书未定义 PC->ECU 控制帧，
  *                     本项目补充定义并写入文档，字节格式见下）
  *
  * 0x180 周期状态报文字段（DLC=8，大端无关，按字节对齐）：
  *   byte0 门状态位掩码   bit0=FL bit1=FR bit2=RL bit3=RR（1=OPEN）
  *   byte1 灯光状态位掩码 bit0=转向L bit1=转向R bit2=双闪（1=ON）
  *   byte2 ECU 运行模式   0x01=本地模拟 0x02=CAN 受控（CAN 链路实测通过后置位）
  *   byte3 故障指示       0x00=无故障 0x01=故障注入
  *   byte4 固件主版本     FW_MAJOR
  *   byte5 固件次版本     FW_MINOR
  *   byte6 健康状态       0x00=OK（错误码待 DTC/OTA 就绪后扩展）
  *   byte7 滚动计数器     每发送一帧 +1（0~255 回绕）
  *
  * 0x182 车身控制请求字段（DLC=4）：
  *   byte0 请求类型 0=门 1=转向灯 2=双闪 3=故障注入 4=清除DTC 5=Flash注入（与 VehReqType_t 对应）
  *   byte1 索引（门 0..3，转向 0..1，清除 DTC 时=DTC 编号或 0xFF=全部；type5 恒 0）
  *   byte2 目标值（0=关 1=开；type5 时=W25Q 注入掩码 0x00-0x07，见 bsp_w25q128.h W25_INJ_*）
  *   byte3 请求序号（PC 侧生成，用于将来扩展应答）
  *
  * 0x181 DTC 与故障统计字段（DLC=8，500ms 周期，与 0x180 同步发送）：
 *   byte0 活动 DTC 掩码  bit0..4=D0..D4（1=活动/待确认/待恢复）
 *   byte1 已恢复 DTC 掩码 bit0..4=D0..D4（1=已恢复未清除）
 *   byte2 D0 SIM_INPUT_FAULT 累计触发次数（清除时归零）
 *   byte3 D2 CAN_RX_OVERFLOW 累计触发次数（清除时归零）
 *   byte4-6 保留 0x00
 *   byte7 滚动计数器     每发送一帧 +1（0~255 回绕）
 *
 * 未定义 CAN ID 一律忽略并计数（rx_unknown 统计），不越界不崩溃。
  ******************************************************************************
  */
#ifndef __CAN_PROTO_H
#define __CAN_PROTO_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* ---------------- CAN ID 定义 ---------------- */
#define CAN_ID_STATUS       0x180U  /* ECU -> PC 周期状态报文 */
#define CAN_ID_CTRL_REQ     0x182U  /* PC -> ECU 车身控制请求（补充定义） */
#define CAN_ID_DTC          0x181U  /* ECU -> PC DTC 统计（预留） */
#define CAN_ID_DIAG_REQ     0x700U  /* PC -> ECU 诊断请求（预留） */
#define CAN_ID_DIAG_RSP     0x708U  /* ECU -> PC 诊断响应（预留） */
#define CAN_ID_OTA_DOWN     0x190U  /* PC -> ECU OTA 下行（BEGIN/DATA/END/ABORT/SHA，见 ota_task.h） */
#define CAN_ID_OTA_UP       0x191U  /* ECU -> PC OTA 应答（ACK，见 ota_task.h） */

/* ---------------- 固件版本（0x180 byte4/5，随版本发布更新） ---------------- */
#define CAN_PROTO_FW_MAJOR  0U
#define CAN_PROTO_FW_MINOR  3U

/* ---------------- ECU 运行模式（0x180 byte2） ---------------- */
#define CAN_PROTO_MODE_LOCAL_SIM  0x01U  /* 本地模拟（LCD/按键控制） */
#define CAN_PROTO_MODE_CAN_CTRL   0x02U  /* CAN 受控（收到 PC 控制帧后置位） */

/* ---------------- 0x180 编码 ---------------- */

typedef struct
{
    uint8_t door_mask;    /* bit0=FL bit1=FR bit2=RL bit3=RR */
    uint8_t light_mask;   /* bit0=turnL bit1=turnR bit2=hazard */
    uint8_t mode;         /* CAN_PROTO_MODE_xxx */
    uint8_t fault;        /* 0/1 */
    uint8_t fw_major;
    uint8_t fw_minor;
    uint8_t health;       /* 0=OK */
    uint8_t roll_cnt;     /* 滚动计数，调用方维护 */
} CanStatusFields_t;

/** @brief 将状态字段打包为 8 字节报文数据 */
void CanProto_EncodeStatus(const CanStatusFields_t *f, uint8_t data[8]);

/* ---------------- 0x182 解码 ---------------- */

typedef struct
{
    uint8_t type;    /* 对应 VehReqType_t 取值域 */
    uint8_t index;
    uint8_t value;
    uint8_t seq;     /* PC 侧请求序号 */
} CanCtrlReqFields_t;

/** @brief 解析 0x182 控制请求数据（返回 0=成功，-1=DLC 不足） */
int CanProto_DecodeCtrlReq(const uint8_t *data, uint8_t dlc, CanCtrlReqFields_t *out);

/* ---------------- 0x181 编码（DTC 与故障统计） ---------------- */

typedef struct
{
    uint8_t active_mask;    /* bit0..4 = D0..D4 活动（含待确认/待恢复） */
    uint8_t recovered_mask; /* bit0..4 = D0..D4 已恢复未清除 */
    uint8_t cnt_sim;        /* D0 累计触发次数 */
    uint8_t cnt_ovf;        /* D2 累计触发次数 */
    uint8_t rsv[3];         /* 保留 0x00 */
    uint8_t roll_cnt;       /* 滚动计数，调用方维护 */
} CanDtcFields_t;

/** @brief 将 DTC 统计字段打包为 8 字节报文数据 */
void CanProto_EncodeDtc(const CanDtcFields_t *f, uint8_t data[8]);

#ifdef __cplusplus
}
#endif

#endif /* __CAN_PROTO_H */
