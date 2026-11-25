/**
  ******************************************************************************
  * @file    vehicle_sm.c
  * @brief   车身状态机 + 有界请求队列实现
  *
  * 实现要点：
  *   - 请求队列：自管环形缓冲（深度 VEH_QUEUE_DEPTH），osMutex 保护，
  *     bodyTask 以 10ms 轮询消费（比 CMSIS MessageQueue 多出"重复请求去重"
  *     能力，满足补任务书 §5.2 连续点击去重要求）；
  *   - 去重规则：队列中已存在同 type+index+value 的待处理请求时丢弃后到者；
  *   - 闪烁：非阻塞，按 osKernelGetTickCount 半周期 250ms 计算相位；
  *   - 故障灯语义：PF8 保持 defaultTask 心跳（调度器存活指示），
  *     故障状态仅在 LCD 状态页显示，不占用 LED。
  ******************************************************************************
  */
#include "vehicle_sm.h"
#include "dtc_mgr.h"
#include "cmsis_os.h"
#include "bsp_led.h"
#include "bsp_w25q128.h"
#include "bsp_uart.h"
#include "health.h"

#include <string.h>

/* ---------------- 配置常量 ---------------- */
#define VEH_QUEUE_DEPTH       8U     /* 有界队列深度 */
#define VEH_TASK_PERIOD_MS    10U    /* bodyTask 轮询周期 */
#define VEH_BLINK_HALF_MS     250U   /* 转向灯半周期（500ms 全周期） */

/* ---------------- 模块状态 ---------------- */
static VehState_t      s_state;                 /* 权威状态（mutex 保护） */
static osMutexId_t     s_lock = NULL;           /* 保护 s_state 与 s_queue */
static uint16_t        s_seq = 0U;              /* 请求序号发生器 */
static VehReq_t        s_queue[VEH_QUEUE_DEPTH];
static uint8_t         s_q_head = 0U;           /* 下一个出队位置 */
static uint8_t         s_q_count = 0U;          /* 当前队列长度 */

/* ---------------- 队列内部操作（调用方必须已持锁） ---------------- */

/* 去重：已存在同 type+index+value 的待处理请求返回 1 */
static uint8_t queue_has_duplicate(const VehReq_t *req)
{
    uint8_t i;
    for (i = 0U; i < s_q_count; i++)
    {
        const VehReq_t *p = &s_queue[(uint8_t)((s_q_head + i) % VEH_QUEUE_DEPTH)];
        if ((p->type == req->type) && (p->index == req->index) &&
            (p->value == req->value))
        {
            return 1U;
        }
    }
    return 0U;
}

/* 入队（满返回 -1） */
static int queue_push(const VehReq_t *req)
{
    if (s_q_count >= VEH_QUEUE_DEPTH)
    {
        return -1;
    }
    s_queue[(uint8_t)((s_q_head + s_q_count) % VEH_QUEUE_DEPTH)] = *req;
    s_q_count++;
    return 0;
}

/* 出队（空返回 -1） */
static int queue_pop(VehReq_t *out)
{
    if (s_q_count == 0U)
    {
        return -1;
    }
    *out = s_queue[s_q_head];
    s_q_head = (uint8_t)((s_q_head + 1U) % VEH_QUEUE_DEPTH);
    s_q_count--;
    return 0;
}

/* ---------------- 对外接口 ---------------- */

void Veh_Init(void)
{
    if (s_lock != NULL)
    {
        return;                     /* 已初始化 */
    }
    memset(&s_state, 0, sizeof(s_state));
    s_q_head  = 0U;
    s_q_count = 0U;
    s_seq     = 0U;
    s_lock = osMutexNew(NULL);
}

uint16_t Veh_Submit(VehReqType_t type, uint8_t src, uint8_t index, uint8_t value,
                    VehAck_t *immediate_ack)
{
    VehReq_t req;
    uint16_t seq = 0U;

    if (immediate_ack != NULL)
    {
        *immediate_ack = VEH_ACK_NONE;
    }
    if (s_lock == NULL)
    {
        return 0U;                  /* 状态机未初始化，丢弃 */
    }

    req.type  = (uint8_t)type;
    req.src   = src;
    req.index = index;
    req.value = value;
    req.rsv   = 0U;

    if (osMutexAcquire(s_lock, osWaitForever) != osOK)
    {
        return 0U;
    }

    if (queue_has_duplicate(&req))
    {
        /* 连续点击去重：队列中已有同参数请求，丢弃后到者（视为已受理） */
        s_seq++;
        req.seq  = s_seq;
        s_state.last_ack      = VEH_ACK_OK;
        s_state.last_ack_seq  = req.seq;
        s_state.last_ack_type = req.type;
        s_state.last_ack_src  = src;
        seq = req.seq;
    }
    else if (queue_push(&req) == 0)
    {
        s_seq++;
        req.seq = s_seq;
        /* 回填队列中的序号 */
        s_queue[(uint8_t)((s_q_head + s_q_count - 1U) % VEH_QUEUE_DEPTH)] = req;
        seq = req.seq;
    }
    else
    {
        /* 队列满：不入队，就地给提交方 QUEUE_FULL 回执 */
        s_seq++;
        s_state.last_ack      = VEH_ACK_QUEUE_FULL;
        s_state.last_ack_seq  = s_seq;
        s_state.last_ack_type = (uint8_t)type;
        s_state.last_ack_src  = src;
        seq = s_seq;
        if (immediate_ack != NULL)
        {
            *immediate_ack = VEH_ACK_QUEUE_FULL;
        }
    }

    (void)osMutexRelease(s_lock);
    return seq;
}

void Veh_GetSnapshot(VehState_t *out)
{
    if ((out == NULL) || (s_lock == NULL))
    {
        return;
    }
    if (osMutexAcquire(s_lock, osWaitForever) != osOK)
    {
        return;
    }
    *out = s_state;
    (void)osMutexRelease(s_lock);
}

/* ---------------- 状态机裁决（bodyTask 内，持锁调用） ---------------- */

static const char *SRC_NAME[VEH_SRC_NUM] = { "LCD", "KEY", "CAN" };

static void sm_execute(const VehReq_t *req)
{
    VehAck_t ack = VEH_ACK_OK;

    switch ((VehReqType_t)req->type)
    {
    case VEH_REQ_DOOR:
        if (req->index >= 4U)
        {
            ack = VEH_ACK_REJECT_PARAM;
        }
        else
        {
            s_state.door[req->index] = (req->value != 0U) ? 1U : 0U;
        }
        break;

    case VEH_REQ_TURN:
        if (req->index >= 2U)
        {
            ack = VEH_ACK_REJECT_PARAM;
        }
        else if (s_state.hazard != 0U)
        {
            /* 冲突规则 2：双闪优先，双闪活动期间拒绝独立转向灯请求 */
            ack = VEH_ACK_REJECT_CONFLICT;
        }
        else
        {
            s_state.turn[req->index] = (req->value != 0U) ? 1U : 0U;
        }
        break;

    case VEH_REQ_HAZARD:
        if (req->value != 0U)
        {
            s_state.hazard = 1U;
            /* 冲突规则 3：开启双闪自动熄灭独立转向灯 */
            s_state.turn[0] = 0U;
            s_state.turn[1] = 0U;
        }
        else
        {
            s_state.hazard = 0U;
            /* 冲突规则 4：关闭后独立转向灯为全灭，需重新提交 */
        }
        break;

    case VEH_REQ_FAULT:
        s_state.fault = (req->value != 0U) ? 1U : 0U;
        break;

    case VEH_REQ_DTC_CLEAR:
        /* 清除请求转 DTC 管理器裁决：活动/待确认拒绝（ack5），成功置已清除 */
        ack = (Dtc_Clear(req->index) == 0) ? VEH_ACK_OK : VEH_ACK_REJECT_ACTIVE;
        break;

    case VEH_REQ_FLASH_INJECT:
        /* O9 受控注入：value=W25Q 注入掩码（0=解除）。掩码>0x07 拒绝 */
        if (req->value > 0x07U)
        {
            ack = VEH_ACK_REJECT_PARAM;
        }
        else
        {
            BSP_W25Q_InjectSet(req->value);
            ack = VEH_ACK_OK;
        }
        break;

    default:
        ack = VEH_ACK_REJECT_PARAM;
        break;
    }

    s_state.seq            = req->seq;
    s_state.last_ack       = ack;
    s_state.last_ack_seq   = req->seq;
    s_state.last_ack_type  = req->type;
    s_state.last_ack_src   = req->src;
    s_state.stamp_ms       = osKernelGetTickCount();

    BSP_UART_Printf("[SM] #%u %s type%u idx%u val%u -> ack%u\r\n",
                    (unsigned)req->seq, SRC_NAME[req->src % VEH_SRC_NUM],
                    (unsigned)req->type, (unsigned)req->index,
                    (unsigned)req->value, (unsigned)ack);
}

/* ---------------- 转向灯非阻塞闪烁输出 ---------------- */

static void blink_output(void)
{
    uint32_t phase = (osKernelGetTickCount() / VEH_BLINK_HALF_MS) & 1U;
    uint8_t  blink_on = (phase != 0U) ? 1U : 0U;
    uint8_t  l_on = 0U, r_on = 0U;

    if (s_state.hazard != 0U)
    {
        l_on = blink_on;
        r_on = blink_on;
    }
    else
    {
        if (s_state.turn[0] != 0U) { l_on = blink_on; }
        if (s_state.turn[1] != 0U) { r_on = blink_on; }
    }

    BSP_LED_Set(BSP_LED_TURN_L, l_on);
    BSP_LED_Set(BSP_LED_TURN_R, r_on);
}

/* ---------------- bodyTask 主循环 ---------------- */

#define VEH_DTC_DIV  10U    /* 每 10 个 10ms 循环调用一次 Dtc_Update（100ms 周期） */

void Veh_Task(void *argument)
{
    (void)argument;
    uint8_t dtc_div = 0U;

    Veh_Init();
    Dtc_Init();

    BSP_UART_Printf("[SM] vehicle state machine ready\r\n");

    for (;;)
    {
        VehReq_t req;

        if (osMutexAcquire(s_lock, osWaitForever) == osOK)
        {
            while (queue_pop(&req) == 0)
            {
                sm_execute(&req);
            }
            blink_output();

            /* DTC 周期更新（持锁内调用，读权威故障标志，无反向依赖不死锁） */
            dtc_div++;
            if (dtc_div >= VEH_DTC_DIV)
            {
                dtc_div = 0U;
                Dtc_Update(s_state.fault, osKernelGetTickCount());
            }
            (void)osMutexRelease(s_lock);
        }

        osDelay(VEH_TASK_PERIOD_MS);
        Health_Alive(HEALTH_ID_BODY);
    }
}
