/**
  ******************************************************************************
  * @file    dtc_mgr.h
  * @brief   DTC 管理器（项目任务书 §10 DTC 管理）
  *
  * DTC 表与规则（写死于此，与文档同步）：
  *   ID  名称              触发条件                确认阈值   恢复条件        锁存  允许清除
  *   D0  SIM_INPUT_FAULT   故障注入标志 ON         3 周期     标志 OFF 3 周期  否    恢复后允许
  *   D1  CAN_COMM_ERROR    CAN 受控模式 5s 无      1 周期     收到 0x182 帧    否    恢复后允许
  *                         0x182 帧静默
  *   D2  CAN_RX_OVERFLOW   RX 队列丢弃 1 次        1 次       5s 无溢出       否    恢复后允许
  *   D3  FLASH_ERROR       OTA 期间 W25Q 写/擦失败  1 次       5s 无失败       是    恢复后允许
  *   D4  OTA_IMAGE_ERROR   预留                    -          -               是    恢复后允许
  *
  * 状态流转（DTC 更新周期 100ms，由 bodyTask 每 10 个循环调用一次）：
  *   NONE(未触发) -> PENDING(待确认，去抖计数) -> ACTIVE(活动，occur_cnt++，
  *   记录触发时刻) -> PENDING_RECOVER(待恢复) -> RECOVERED(已恢复，记录恢复时刻)
  *   -> CLEARED(已清除，仅经清除请求到达，occur_cnt 归零)
  *
  * 锁存语义：latch=1 的 DTC 进入 RECOVERED 后，重新触发被抑制，必须先清除
  * 才允许再次触发（预留 DTC D4 为锁存型；已接线 DTC 均为非锁存——D1 为
  * 间歇性通信故障，语义同 D2/D3 允许反复触发）。
  *
  * 清除规则（任务书 §9/§10）：仅 NONE / RECOVERED / CLEARED 状态允许清除；
  * ACTIVE / PENDING / PENDING_RECOVER 状态清除请求被拒绝（返回 -1，调用方
  * 给 VEH_ACK_REJECT_ACTIVE）。清除只作用于有记录的 DTC（已恢复 -> 已清除，
  * 次数归零）；未触发的 DTC 清除后保持未触发（同 UDS 0x14 语义，无匹配记录
  * 仍返回肯定响应）。清除必须经 vehicle_sm 请求队列裁决，
  * UI/PC 不允许本地伪造清除成功。
  *
  * 并发模型：Dtc_Update / Dtc_Clear 仅 bodyTask 调用（无内部加锁）；
  * Dtc_NotifyRxOverflow 任意上下文（含 ISR）可调，仅置易失标志；
  * Dtc_GetInfo / Dtc_GetMask 任意任务可调（关中断快照拷贝）。
  ******************************************************************************
  */
#ifndef __DTC_MGR_H
#define __DTC_MGR_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* ---------------- DTC 标识 ---------------- */
typedef enum
{
    DTC_ID_SIM_INPUT = 0,   /* 模拟输入故障（故障注入联动） */
    DTC_ID_CAN_COMM,        /* CAN 通信故障（预留） */
    DTC_ID_CAN_RX_OVF,      /* CAN 接收队列溢出 */
    DTC_ID_FLASH_ERR,       /* 外部 Flash 读写失败（预留） */
    DTC_ID_OTA_IMAGE,       /* OTA 镜像校验失败（预留） */
    DTC_ID_NUM
} DtcId_t;

/* ---------------- DTC 状态（任务书 §10 查询显示字段） ---------------- */
typedef enum
{
    DTC_ST_NONE = 0,         /* 未触发 */
    DTC_ST_PENDING,          /* 待确认（去抖中） */
    DTC_ST_ACTIVE,           /* 活动 */
    DTC_ST_PENDING_RECOVER,  /* 待恢复 */
    DTC_ST_RECOVERED,        /* 已恢复（可清除） */
    DTC_ST_CLEARED           /* 已清除 */
} DtcState_t;

/* ---------------- 单个 DTC 信息（查询快照） ---------------- */
typedef struct
{
    DtcState_t state;        /* 当前状态 */
    uint16_t   occur_cnt;    /* 累计触发次数（清除时归零） */
    uint32_t   trig_tick;    /* 最近触发时刻（osKernelGetTickCount） */
    uint32_t   rec_tick;     /* 最近恢复时刻 */
} DtcInfo_t;

/* ---------------- 对外接口 ---------------- */

/** @brief 初始化 DTC 表（上电全部为未触发；复位行为：RAM 记录不持久化，
 *         上电即清空——已写入文档，不宣称掉电保持） */
void Dtc_Init(void);

/** @brief 周期更新（仅 bodyTask 调用，周期 100ms）
 *  @param fault_inject 故障注入标志（vehicle_sm 权威状态 st.fault）
 *  @param now          osKernelGetTickCount() */
void Dtc_Update(uint8_t fault_inject, uint32_t now);

/** @brief 通知 RX 队列溢出（任意上下文安全，ISR 可调；置易失标志，
 *         由 Dtc_Update 消费并启动 5s 静默恢复计时） */
void Dtc_NotifyRxOverflow(void);

/** @brief 通知外部 Flash 写/擦失败（任意上下文安全；置易失标志，
 *         由 Dtc_Update 消费并启动 5s 静默恢复计时，语义同 D2；
 *         O9 注入路径：OTA BEGIN/DATA/END 的 W25Q 失败分支调用） */
void Dtc_NotifyFlashError(void);

/** @brief D1 CAN_COMM_ERROR 条件输入（任意上下文安全，仅置易失标志）。
 *         条件由 canTask 评估：受控模式（曾收到 0x182）且静默 >=5s 置 1，
 *         收到新 0x182 帧置 0——Dtc_Update 按去抖/恢复规则消费。
 *         从未收到 0x182 时调用方恒传 0（D1 仅受控模式生效，协议规定）。 */
void Dtc_NotifyCanComm(uint8_t cond);

/** @brief 清除请求（仅 bodyTask 上下文调用，经 VEH_REQ_DTC_CLEAR 裁决）
 *  @param id DTC_ID_xxx 或 0xFF=全部（整体成功或整体拒绝）
 *  @return 0=清除成功；-1=存在活动/待确认 DTC，拒绝 */
int Dtc_Clear(uint8_t id);

/** @brief 拷贝单个 DTC 信息快照（任意任务可调） */
void Dtc_GetInfo(uint8_t id, DtcInfo_t *out);

/** @brief 取活动/已恢复位掩码（bit i = DTC_ID_i，任意任务可调）
 *  @param active_mask    活动 DTC 掩码（含待确认/待恢复）
 *  @param recovered_mask 已恢复且未清除 DTC 掩码 */
void Dtc_GetMask(uint8_t *active_mask, uint8_t *recovered_mask);

/** @brief 0xFF 值：Dtc_Clear 的"全部清除"通配 */
#define DTC_ID_ALL  0xFFU

#ifdef __cplusplus
}
#endif

#endif /* __DTC_MGR_H */
