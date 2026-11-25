/**
  ******************************************************************************
  * @file    can_app.h
  * @brief   CAN 应用层：初始化、过滤器、RX 中断->队列、周期状态报文、统计
  *
  * 模式说明（重要，诚实记录）：
  *   当前 CAN_APP_LOOPBACK_MODE=1 —— CAN1 工作在芯片内部回环模式（自发自收，
  *   不依赖收发器/总线/终端电阻），用于在 USB-CAN 适配器到位前验证
  *   初始化/过滤器/编解码/收发路径。所有结论均为"内部回环测试"，
  *   不得当作物理总线实测。适配器到位后置 0 切正常模式再补总线实测。
  *
  * 任务架构：
  *   canTask（2KB 栈）：启动自检（回环发一帧 0x180 并等回读）→
  *   周期 500ms 发送 0x180 状态报文 + 0x181 DTC 统计报文（权威状态来自
  *   Veh_GetSnapshot / Dtc_GetMask）→
  *   消费 RX 队列：0x182 控制请求提交 Veh_Submit(VEH_SRC_CAN)，其余 ID 计忽略；
  *   回环阶段另有 0x182 注入步骤机（主循环内分步发送，与 RX 消费交错，
  *   禁止阻塞连发——详见 can_app.c inject_step_run 注释）
  ******************************************************************************
  */
#ifndef __CAN_APP_H
#define __CAN_APP_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* 回环模式开关：适配器到位并接好总线后改为 0 */
#define CAN_APP_LOOPBACK_MODE   0   /* 2026-11-23：PCAN 适配器到位，切正常模式（物理总线） */

#define CAN_STATUS_PERIOD_MS    500U

/* ---------------- CAN 统计 ---------------- */
typedef struct
{
    uint32_t tx_ok;         /* 发送成功帧数 */
    uint32_t tx_fail;       /* 发送失败帧数（队列满/超时） */
    uint32_t rx_ok;         /* 接收帧数 */
    uint32_t rx_ctrl;       /* 0x182 控制请求帧数 */
    uint32_t rx_unknown;    /* 未定义 ID 忽略帧数（含 0x180/0x181/0x708 回环回读） */
    uint32_t rx_diag;       /* 0x700 诊断请求帧数（diag_svc 处理） */
    uint32_t rx_ota;        /* 0x190 OTA 下行帧数（转发 otaTask） */
    uint32_t rx_overrun;    /* RX 队列满丢弃帧数（联动 CAN_RX_OVERFLOW DTC） */
    uint32_t err_count;     /* HAL 错误回调次数 */
    uint8_t  selftest_ok;   /* 启动回环自检结果 1=PASS */
} CanStats_t;

/** @brief 初始化 CAN（过滤器/中断/启动；回环模式在此切换）并创建 RX 队列。
 *         由 defaultTask 在 BSP 初始化阶段调用 */
void CAN_App_Init(void);

/** @brief canTask 主函数（freertos.c 中 osThreadNew 启动，栈 2KB / Normal） */
void CAN_App_Task(void *argument);

/** @brief 拷贝统计快照 */
void CAN_App_GetStats(CanStats_t *out);

/** @brief 当前 ECU 运行模式（CAN_PROTO_MODE_xxx，0x180 byte2 / DID 0xF101 数据源；
 *         收到过 0x182 且距最近一帧 <5s = CAN 受控 0x02，否则本地模拟 0x01） */
uint8_t CAN_App_GetRunMode(void);

/** @brief CAN 是否已启动（defaultTask 完成 CAN_App_Init 后为 1；
 *         otaTask 启动自检/确认流程的等待条件之一） */
uint8_t CAN_App_IsStarted(void);

/** @brief 通用发送出口（OTA 应答 0x191 等复用；内部统计 tx_ok/tx_fail）
 *  @return 1=成功 0=失败 */
uint8_t CAN_App_SendFrame(uint32_t std_id, const uint8_t *data, uint8_t dlc);

#ifdef __cplusplus
}
#endif

#endif /* __CAN_APP_H */
