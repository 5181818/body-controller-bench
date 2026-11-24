/**
  ******************************************************************************
  * @file    vehicle_sm.h
  * @brief   车身状态机 + 有界请求队列（补任务书 §5.2 / §7）
  *
  * 架构约定（补充任务_LCD_LVGL本地界面.md §7）：
  *   - LCD 按钮回调、板上按键、未来 CAN 报文 都只调用 Veh_Submit() 提交请求，
  *     不直接写共享状态；
  *   - bodyTask（本模块内创建）从有界队列取请求，验证后更新权威状态；
  *   - UI/其他模块通过 Veh_GetSnapshot() 拷贝权威状态做显示，
  *     禁止任何界面本地伪造状态。
  *
  * 双闪与转向灯冲突规则（状态机统一裁决，写死于此）：
  *   1. 双闪优先：HAZARD=ON 时左右灯同时闪烁，输出覆盖独立转向灯使能；
  *   2. 双闪期间提交 OP_TURN 请求 -> 拒绝（VEH_ACK_REJECT_CONFLICT）；
  *   3. 开启双闪时自动熄灭（清除）左右独立转向灯使能；
  *   4. 关闭双闪后恢复为全灭，需重新提交转向灯请求。
  *
  * LED 输出约定：
  *   PF9=LED2 左转向灯、PF10=LED3 右转向灯，随状态非阻塞闪烁（半周期 250ms）；
  *   PF8=LED1 仍由 defaultTask 作 500ms 心跳，故障状态仅 LCD 显示。
  ******************************************************************************
  */
#ifndef __VEHICLE_SM_H
#define __VEHICLE_SM_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* ---------------- 请求定义 ---------------- */
typedef enum
{
    VEH_REQ_DOOR = 0,   /* index: 0..3 (FL/FR/RL/RR), value: 0=CLOSE 1=OPEN */
    VEH_REQ_TURN,       /* index: 0=L 1=R, value: 0=OFF 1=ON */
    VEH_REQ_HAZARD,     /* value: 0=OFF 1=ON */
    VEH_REQ_FAULT,      /* value: 0=OFF 1=ON（故障注入/解除，显示用） */
    VEH_REQ_DTC_CLEAR,  /* index: DTC_ID_xxx 或 0xFF=全部，value 恒 0；
                         * 清除必须经本队列裁决（任务书：不得本地伪造清除成功），
                         * 活动/待确认 DTC 清除被拒绝 */
    VEH_REQ_FLASH_INJECT, /* value: W25Q 注入掩码 0x00-0x07（O9 受控测试，
                         * 见 bsp_w25q128.h W25_INJ_*；0=解除全部注入） */
    VEH_REQ_NUM
} VehReqType_t;

typedef enum
{
    VEH_SRC_LCD = 0,    /* LVGL 按钮 */
    VEH_SRC_KEY,        /* 板上按键 PE4/PE3/PE2 */
    VEH_SRC_CAN,        /* 预留：D3 CAN 报文接入 */
    VEH_SRC_NUM
} VehReqSrc_t;

/* 请求条目（队列元素，8 字节对齐友好） */
typedef struct
{
    uint8_t  type;      /* VehReqType_t */
    uint8_t  src;       /* VehReqSrc_t */
    uint8_t  index;
    uint8_t  value;
    uint16_t seq;       /* 递增序号，回执据此对应 */
    uint16_t rsv;
} VehReq_t;

/* ---------------- 裁决回执 ---------------- */
typedef enum
{
    VEH_ACK_NONE = 0,       /* 尚无回执 */
    VEH_ACK_OK,             /* 已执行 */
    VEH_ACK_QUEUE_FULL,     /* 提交时队列满（提交方就地得知） */
    VEH_ACK_REJECT_PARAM,   /* 参数非法 */
    VEH_ACK_REJECT_CONFLICT,/* 双闪活动期间拒绝独立转向灯请求 */
    VEH_ACK_REJECT_ACTIVE   /* 活动/待确认 DTC 清除被拒绝（DTC_CLEAR） */
} VehAck_t;

/* ---------------- 权威状态快照（互斥锁保护，只读拷贝） ---------------- */
typedef struct
{
    uint8_t  door[4];        /* 0=CLOSE 1=OPEN */
    uint8_t  turn[2];        /* 独立转向灯使能 0=OFF 1=ON（双闪时输出被覆盖） */
    uint8_t  hazard;         /* 0=OFF 1=ON */
    uint8_t  fault;          /* 故障注入标志（LCD 显示用） */
    uint16_t seq;            /* 最近一次已处理请求序号 */
    VehAck_t last_ack;
    uint16_t last_ack_seq;   /* 回执对应的请求序号 */
    uint8_t  last_ack_type;
    uint8_t  last_ack_src;
    uint32_t stamp_ms;       /* 最近状态更新时刻（osKernelGetTickCount） */
} VehState_t;

/* ---------------- 对外接口 ---------------- */

/** @brief 创建请求队列与互斥锁（bodyTask 启动时自调用，也可外部先调用） */
void Veh_Init(void);

/** @brief 提交请求（任意任务可调用；队列满就地返回 QUEUE_FULL，不入队）
 *  @return 分配的请求序号（0 无效） */
uint16_t Veh_Submit(VehReqType_t type, uint8_t src, uint8_t index, uint8_t value,
                    VehAck_t *immediate_ack);

/** @brief 拷贝权威状态快照（互斥锁保护，任意任务可调用） */
void Veh_GetSnapshot(VehState_t *out);

/** @brief bodyTask 主函数（freertos.c 中 osThreadNew 启动，栈 2KB / Normal） */
void Veh_Task(void *argument);

#ifdef __cplusplus
}
#endif

#endif /* __VEHICLE_SM_H */
