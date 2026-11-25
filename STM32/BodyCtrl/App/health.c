/**
  ******************************************************************************
  * @file    health.c
  * @brief   任务健康监控 + IWDG 独立看门狗实现（设计说明见 health.h）
  ******************************************************************************
  */
#include "health.h"
#include "stm32f4xx_hal.h"
#include "cmsis_os.h"
#include "bsp_uart.h"

/* ---------------- 模块状态 ---------------- */
static IWDG_HandleTypeDef s_hiwdg;

/* 活跃标志：任务置 1，healthTask 检查后清 0（volatile，跨任务读写） */
static volatile uint8_t s_alive[HEALTH_TASK_NUM];

/* 卡死任务名（RTT/串口取证用） */
static const char * const s_task_name[HEALTH_TASK_NUM] = {
    "default", "ui", "body", "can", "ota"
};

/* ================= 实现 ================= */

/* 复位标记（RTC 备份寄存器 BKP0R）：HealthTask 检测到任务停摆时写入，
 * IWDG/系统复位不清除（VBAT 域），重启后取证用；实测本板 IWDG 复位后
 * RCC->CSR 复位标志不可靠（全 0，疑似调试会话干扰），备份寄存器为准 */
#define HEALTH_BKP_MARKER      0xA55A5AA5U
#define HEALTH_BKP_REG         RTC->BKP0R

/* 备份寄存器访问前导：开 PWR 时钟 + DBP 写允许（F407 无 RTCAPB 位，
 * RTC 寄存器接口随 APB1 总线直接可访问） */
static void bkp_access_enable(void)
{
    __HAL_RCC_PWR_CLK_ENABLE();
    HAL_PWR_EnableBkUpAccess();
}

void Health_IwdgInit(void)
{
    /* 复位原因取证：优先用备份寄存器标记（停摆->咬狗 实锤链路），
     * RCC IWDG 复位标志作次要来源一并打印 */
    uint32_t csr = RCC->CSR;

    bkp_access_enable();

    BSP_UART_Printf("[HEALTH] RCC_CSR=0x%08X BKP0=0x%08X\r\n",
                    (unsigned int)csr, (unsigned int)HEALTH_BKP_REG);

    if (HEALTH_BKP_REG == HEALTH_BKP_MARKER)
    {
        BSP_UART_Printf("[HEALTH] *** reset cause = IWDG (task stall detected) ***\r\n");
        HEALTH_BKP_REG = 0U;    /* 取证完成即清标记，防误报 */
    }
    else if (__HAL_RCC_GET_FLAG(RCC_FLAG_IWDGRST) != 0U)
    {
        BSP_UART_Printf("[HEALTH] *** reset cause = IWDG (RCC flag) ***\r\n");
    }
    __HAL_RCC_CLEAR_RESET_FLAGS();

    /* 超时标定：LSI 约 32kHz，256 分频 -> 125Hz，重载 375 -> 约 3.0s。
     * 余量依据：五任务最长调度间隔 otaTask 100ms + healthTask 500ms + 自检
     * 余量；otaTask 长擦走 Health_Feed 直喂，不占此预算 */
    s_hiwdg.Instance       = IWDG;
    s_hiwdg.Init.Prescaler = IWDG_PRESCALER_256;
    s_hiwdg.Init.Reload    = 375U;
    (void)HAL_IWDG_Init(&s_hiwdg);

    BSP_UART_Printf("[HEALTH] IWDG started, timeout ~3s\r\n");
}

void Health_Alive(uint8_t id)
{
#if HEALTH_DEMO_STALL
    /* 演示模式：STALL_ID 任务开机一段时间后假装卡死（不再置活跃标志） */
    if (id == HEALTH_DEMO_STALL_ID &&
        osKernelGetTickCount() > HEALTH_DEMO_STALL_DELAY_MS)
    {
        return;
    }
#endif
    if (id < HEALTH_TASK_NUM)
    {
        s_alive[id] = 1U;
    }
}

void Health_Feed(void)
{
    HAL_IWDG_Refresh(&s_hiwdg);
}

void Health_Task(void *argument)
{
    (void)argument;
    uint8_t ever_all  = 0U;     /* 五任务首次全活后置 1（启动期不误报卡死） */
    uint8_t last_miss = 0xFFU;  /* 上次卡死任务编号（去重日志） */

    for (;;)
    {
        uint8_t i;
        uint8_t all = 1U;
        uint8_t miss = 0xFFU;

        for (i = 0U; i < HEALTH_TASK_NUM; i++)
        {
            if (s_alive[i] == 0U)
            {
                all  = 0U;
                miss = i;
            }
        }

        if (all != 0U)
        {
            /* 全部活跃：清标志、喂狗 */
            ever_all = 1U;
            for (i = 0U; i < HEALTH_TASK_NUM; i++)
            {
                s_alive[i] = 0U;
            }
            HAL_IWDG_Refresh(&s_hiwdg);
        }
        else if ((ever_all != 0U) && (miss != last_miss))
        {
            /* 启动期之后出现卡死：打印卡死任务，并写备份寄存器标记供重启取证
             * （写一次即可，IWDG 约 3s 后复位，本次停摆不会自愈） */
            BSP_UART_Printf("[HEALTH] stall: %s (no alive)\r\n", s_task_name[miss]);
            bkp_access_enable();
            HEALTH_BKP_REG = HEALTH_BKP_MARKER;
        }

        last_miss = (all != 0U) ? 0xFFU : miss;

        osDelay(500U);
    }
}
