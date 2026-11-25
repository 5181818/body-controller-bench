/**
  ******************************************************************************
  * @file    dtc_mgr.c
  * @brief   DTC 管理器实现（规则与并发模型见 dtc_mgr.h 头注释）
  ******************************************************************************
  */
#include "dtc_mgr.h"

#include <string.h>

/* ---------------- 配置常量 ---------------- */
#define DTC_SIM_CONFIRM_CYCLES   3U   /* D0 触发确认阈值（3x100ms） */
#define DTC_SIM_RECOVER_CYCLES   3U   /* D0 恢复确认阈值（3x100ms） */
#define DTC_OVF_RECOVER_MS       5000U /* D2 恢复条件：5s 无溢出 */
#define DTC_FLASH_RECOVER_MS     5000U /* D3 恢复条件：5s 无 Flash 失败 */

/* ---------------- 每 DTC 规则表 ---------------- */
typedef struct
{
    uint8_t confirm_cycles;   /* 触发确认阈值（周期数） */
    uint8_t recover_cycles;   /* 恢复确认阈值（周期数） */
    uint8_t latch;            /* 1=已恢复后重新触发被抑制，须先清除 */
    uint8_t wired;            /* 1=触发条件已接线（未接线 DTC 恒无条件） */
} DtcRule_t;

static const DtcRule_t s_rules[DTC_ID_NUM] = {
    /* confirm, recover, latch, wired */
    { DTC_SIM_CONFIRM_CYCLES, DTC_SIM_RECOVER_CYCLES, 0U, 1U },  /* D0 SIM_INPUT */
    { 1U, 1U, 0U, 1U },                                          /* D1 CAN_COMM（受控模式 5s 无 0x182 静默触发，收到帧恢复，非锁存） */
    { 1U, 1U, 0U, 1U },                                          /* D2 CAN_RX_OVF */
    { 1U, 1U, 1U, 1U },                                          /* D3 FLASH_ERR（OTA 期间 W25Q 写/擦失败，5s 静默恢复） */
    { 1U, 1U, 1U, 0U },                                          /* D4 OTA_IMAGE（预留） */
};

/* ---------------- 模块状态 ---------------- */
static DtcInfo_t s_dtc[DTC_ID_NUM];
static volatile uint8_t s_ovf_flag = 0U;     /* ISR 置位，Update 消费 */
static uint8_t  s_ovf_ever = 0U;             /* 上电后是否发生过溢出（防上电竞窗误触发） */
static uint32_t s_last_ovf_tick = 0U;        /* 最近一次溢出时刻 */
static volatile uint8_t s_flash_flag = 0U;   /* W25Q 失败标志（任意上下文置位），Update 消费 */
static uint8_t  s_flash_ever = 0U;           /* 上电后是否发生过 Flash 失败（防上电竞窗误触发） */
static uint32_t s_last_flash_tick = 0U;      /* 最近一次 Flash 失败时刻 */
static volatile uint8_t s_cancomm_flag = 0U; /* D1 条件输入：受控模式静默>=5s 置 1，
                                              * 收到 0x182 置 0（canTask 评估，任意上下文写） */

/* ---------------- 内部辅助 ---------------- */

/* 本周期 DTC 条件是否成立（仅 bodyTask 调用） */
static uint8_t condition_active(DtcId_t id, uint8_t fault_inject, uint32_t now)
{
    switch (id)
    {
    case DTC_ID_SIM_INPUT:
        return (fault_inject != 0U) ? 1U : 0U;

    case DTC_ID_CAN_RX_OVF:
        /* 溢出后 5s 内视为条件成立（静默期结束即满足恢复条件）。
         * 上电从未溢出时条件恒不成立（否则 now-0<5000 会造成前 5s 误触发） */
        if (s_ovf_flag != 0U)
        {
            s_ovf_flag = 0U;
            s_ovf_ever = 1U;
            s_last_ovf_tick = now;
        }
        if (s_ovf_ever == 0U)
        {
            return 0U;
        }
        return ((now - s_last_ovf_tick) < DTC_OVF_RECOVER_MS) ? 1U : 0U;

    case DTC_ID_FLASH_ERR:
        /* W25Q 失败后 5s 内视为条件成立（语义同 D2：静默期结束即满足恢复条件；
         * 上电从未失败时条件恒不成立）。注入解除后 5s 自动转已恢复 */
        if (s_flash_flag != 0U)
        {
            s_flash_flag = 0U;
            s_flash_ever = 1U;
            s_last_flash_tick = now;
        }
        if (s_flash_ever == 0U)
        {
            return 0U;
        }
        return ((now - s_last_flash_tick) < DTC_FLASH_RECOVER_MS) ? 1U : 0U;

    case DTC_ID_CAN_COMM:
        /* 条件由 canTask 评估后经 Dtc_NotifyCanComm 送入（受控模式 5s 静默）：
         * 从未收到 0x182 时调用方恒传 0，上电竞窗天然规避 */
        return (s_cancomm_flag != 0U) ? 1U : 0U;

    default:
        return 0U;              /* 预留 DTC：条件未接线，恒不触发 */
    }
}

/* ---------------- 对外接口 ---------------- */

void Dtc_Init(void)
{
    memset(s_dtc, 0, sizeof(s_dtc));
    s_ovf_flag      = 0U;
    s_ovf_ever      = 0U;
    s_last_ovf_tick = 0U;
    s_flash_flag      = 0U;
    s_flash_ever      = 0U;
    s_last_flash_tick = 0U;
    s_cancomm_flag    = 0U;
}

void Dtc_Update(uint8_t fault_inject, uint32_t now)
{
    uint8_t i;

    for (i = 0U; i < (uint8_t)DTC_ID_NUM; i++)
    {
        const DtcRule_t *rule = &s_rules[i];
        DtcInfo_t *d = &s_dtc[i];
        uint8_t cond = rule->wired ? condition_active((DtcId_t)i, fault_inject, now) : 0U;

        switch (d->state)
        {
        case DTC_ST_NONE:
            if ((cond != 0U) && (rule->confirm_cycles <= 1U))
            {
                d->state     = DTC_ST_ACTIVE;
                d->occur_cnt++;
                d->trig_tick = now;
            }
            else if (cond != 0U)
            {
                d->state     = DTC_ST_PENDING;
                d->trig_tick = now;
            }
            break;

        case DTC_ST_PENDING:
            if (cond != 0U)
            {
                /* 连续确认计数：以 trig_tick 起点到现在的周期数近似 */
                if ((now - d->trig_tick) >=
                    (uint32_t)rule->confirm_cycles * 100U)
                {
                    d->state = DTC_ST_ACTIVE;
                    d->occur_cnt++;
                }
            }
            else
            {
                d->state = DTC_ST_NONE; /* 去抖期内消失，回到未触发 */
            }
            break;

        case DTC_ST_ACTIVE:
            if (cond == 0U)
            {
                d->state = DTC_ST_PENDING_RECOVER;
                d->rec_tick = now;
            }
            break;

        case DTC_ST_PENDING_RECOVER:
            if (cond != 0U)
            {
                d->state = DTC_ST_ACTIVE;   /* 恢复期内条件复现，回活动 */
            }
            else if ((now - d->rec_tick) >=
                     (uint32_t)rule->recover_cycles * 100U)
            {
                d->state = DTC_ST_RECOVERED;
            }
            break;

        case DTC_ST_RECOVERED:
            if ((cond != 0U) && (rule->latch == 0U))
            {
                /* 非锁存：允许再次进入待确认（occur_cnt 累计） */
                d->state     = DTC_ST_PENDING;
                d->trig_tick = now;
            }
            /* 锁存：保持已恢复，须清除后才允许再次触发 */
            break;

        case DTC_ST_CLEARED:
            if (cond != 0U)
            {
                /* 清除后条件复现：重新走触发流程（occur_cnt 从 0 计） */
                d->state     = DTC_ST_PENDING;
                d->trig_tick = now;
            }
            break;

        default:
            d->state = DTC_ST_NONE;
            break;
        }
    }
}

void Dtc_NotifyRxOverflow(void)
{
    s_ovf_flag = 1U;
}

void Dtc_NotifyFlashError(void)
{
    s_flash_flag = 1U;
}

void Dtc_NotifyCanComm(uint8_t cond)
{
    s_cancomm_flag = cond;
}

int Dtc_Clear(uint8_t id)
{
    uint8_t i;
    int ret = 0;

    if (id == DTC_ID_ALL)
    {
        /* 全部清除：整体成功或整体拒绝（存在活动/待确认则全部保留） */
        for (i = 0U; i < (uint8_t)DTC_ID_NUM; i++)
        {
            if ((s_dtc[i].state == DTC_ST_ACTIVE) ||
                (s_dtc[i].state == DTC_ST_PENDING) ||
                (s_dtc[i].state == DTC_ST_PENDING_RECOVER))
            {
                ret = -1;
                break;
            }
        }
        if (ret == 0)
        {
            for (i = 0U; i < (uint8_t)DTC_ID_NUM; i++)
            {
                /* 只清除有记录的 DTC（已恢复）：未触发的保持未触发，
                 * 已清除的保持原状——贴近真实车规仪表语义（同 UDS 0x14：
                 * 无匹配记录仍返回肯定响应） */
                if (s_dtc[i].state == DTC_ST_RECOVERED)
                {
                    s_dtc[i].state     = DTC_ST_CLEARED;
                    s_dtc[i].occur_cnt = 0U;
                }
            }
        }
    }
    else if (id < (uint8_t)DTC_ID_NUM)
    {
        if ((s_dtc[id].state == DTC_ST_ACTIVE) ||
            (s_dtc[id].state == DTC_ST_PENDING) ||
            (s_dtc[id].state == DTC_ST_PENDING_RECOVER))
        {
            ret = -1;           /* 活动故障清除被拒绝（任务书 §9 0x14 规则） */
        }
        else
        {
            if (s_dtc[id].state == DTC_ST_RECOVERED)
            {
                s_dtc[id].state     = DTC_ST_CLEARED;
                s_dtc[id].occur_cnt = 0U;
            }
            /* NONE/CLEARED：无记录可清，保持原状，仍返回肯定响应 */
        }
    }
    else
    {
        ret = -1;               /* 非法 DTC 编号按拒绝处理 */
    }
    return ret;
}

void Dtc_GetInfo(uint8_t id, DtcInfo_t *out)
{
    if ((out == NULL) || (id >= (uint8_t)DTC_ID_NUM))
    {
        return;
    }
    __disable_irq();
    *out = s_dtc[id];
    __enable_irq();
}

void Dtc_GetMask(uint8_t *active_mask, uint8_t *recovered_mask)
{
    uint8_t act = 0U, rec = 0U, i;

    __disable_irq();
    for (i = 0U; i < (uint8_t)DTC_ID_NUM; i++)
    {
        if ((s_dtc[i].state == DTC_ST_ACTIVE) ||
            (s_dtc[i].state == DTC_ST_PENDING) ||
            (s_dtc[i].state == DTC_ST_PENDING_RECOVER))
        {
            act |= (uint8_t)(1U << i);
        }
        if (s_dtc[i].state == DTC_ST_RECOVERED)
        {
            rec |= (uint8_t)(1U << i);
        }
    }
    __enable_irq();

    if (active_mask != NULL)   { *active_mask = act; }
    if (recovered_mask != NULL) { *recovered_mask = rec; }
}
