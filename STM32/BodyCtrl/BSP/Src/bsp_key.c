/**
  ******************************************************************************
  * @file    bsp_key.c
  * @brief   板级按键驱动实现（轮询去抖 + 短按/长按）
  ******************************************************************************
  */
#include "bsp_key.h"

typedef struct
{
    GPIO_TypeDef *port;
    uint16_t      pin;
} BSP_KeyMap_t;

/* 物理按键引脚映射（见 bsp_key.h 说明） */
static const BSP_KeyMap_t s_key_map[BSP_KEY_NUM] =
{
    { GPIOE, GPIO_PIN_4 },   /* BSP_KEY_DOOR  */
    { GPIOE, GPIO_PIN_3 },   /* BSP_KEY_LIGHT */
    { GPIOE, GPIO_PIN_2 },   /* BSP_KEY_FAULT */
};

static uint8_t         s_stable[BSP_KEY_NUM];    /* 1=稳定按下 */
static uint8_t         s_sample_cnt[BSP_KEY_NUM];/* 连续不一致计数 */
static uint32_t        s_press_ms[BSP_KEY_NUM];  /* 本次按下已持续 ms */
static uint8_t         s_long_sent[BSP_KEY_NUM]; /* 长按事件是否已产生 */
static BSP_KeyEvent_t  s_event[BSP_KEY_NUM];

static uint8_t BSP_Key_ReadRaw(BSP_KeyId_t key)
{
#if BSP_KEY_ACTIVE_HIGH
    /* 按下为高电平（板上下拉设计，实测修正） */
    return (HAL_GPIO_ReadPin(s_key_map[key].port, s_key_map[key].pin) == GPIO_PIN_SET)
           ? 1U : 0U;
#else
    /* 按下为低电平（传统上拉设计） */
    return (HAL_GPIO_ReadPin(s_key_map[key].port, s_key_map[key].pin) == GPIO_PIN_RESET)
           ? 1U : 0U;
#endif
}

uint8_t BSP_Key_GetRawLevel(BSP_KeyId_t key)
{
    /* 返回引脚原始电平（1=引脚为高），用于调试实证，不经过极性换算 */
    if (key >= BSP_KEY_NUM)
    {
        return 0U;
    }
    return (HAL_GPIO_ReadPin(s_key_map[key].port, s_key_map[key].pin) == GPIO_PIN_SET)
           ? 1U : 0U;
}

void BSP_Key_Init(void)
{
    uint32_t i;
    GPIO_InitTypeDef gpio = {0};

    /*
     * 板上按键无外部上拉（实测悬空会噪声翻转，见 bsp_key.h 说明），
     * 此处启用 MCU 内部上拉。BSP 层重配置不依赖 CubeMX 的 gpio.c，
     * CubeMX 重新生成不影响本配置。
     */
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_PULLUP;
    gpio.Speed = GPIO_SPEED_FREQ_LOW;
    for (i = 0U; i < (uint32_t)BSP_KEY_NUM; i++)
    {
        gpio.Pin = s_key_map[i].pin;
        HAL_GPIO_Init(s_key_map[i].port, &gpio);
    }

    for (i = 0U; i < (uint32_t)BSP_KEY_NUM; i++)
    {
        s_stable[i]     = BSP_Key_ReadRaw((BSP_KeyId_t)i);
        s_sample_cnt[i] = 0U;
        s_press_ms[i]   = 0U;
        s_long_sent[i]  = 0U;
        s_event[i]      = BSP_KEY_EVENT_NONE;
    }
}

void BSP_Key_Scan(void)
{
    uint32_t i;

    for (i = 0U; i < (uint32_t)BSP_KEY_NUM; i++)
    {
        uint8_t raw = BSP_Key_ReadRaw((BSP_KeyId_t)i);

        if (raw != s_stable[i])
        {
            if (++s_sample_cnt[i] >= BSP_KEY_DEBOUNCE_CNT)
            {
                s_sample_cnt[i] = 0U;
                s_stable[i]     = raw;

                if (raw != 0U)
                {
                    /* 稳定按下：立即产生 DOWN 事件，开始计时 */
                    s_press_ms[i]  = 0U;
                    s_long_sent[i] = 0U;
                    s_event[i]     = BSP_KEY_EVENT_DOWN;
                }
                else
                {
                    /* 稳定松开：未触发长按且按压时间有效，则产生短按事件 */
                    if ((s_long_sent[i] == 0U) &&
                        (s_press_ms[i] >= BSP_KEY_SCAN_PERIOD_MS))
                    {
                        s_event[i] = BSP_KEY_EVENT_SHORT;
                    }
                    s_press_ms[i]  = 0U;
                    s_long_sent[i] = 0U;
                }
            }
        }
        else
        {
            s_sample_cnt[i] = 0U;

            /* 保持按下：累计时长，达到阈值产生长按事件（仅一次） */
            if ((s_stable[i] != 0U) && (s_long_sent[i] == 0U))
            {
                s_press_ms[i] += BSP_KEY_SCAN_PERIOD_MS;
                if (s_press_ms[i] >= BSP_KEY_LONG_PRESS_MS)
                {
                    s_long_sent[i] = 1U;
                    s_event[i]     = BSP_KEY_EVENT_LONG;
                }
            }
        }
    }
}

BSP_KeyEvent_t BSP_Key_GetEvent(BSP_KeyId_t key)
{
    BSP_KeyEvent_t ev;

    if (key >= BSP_KEY_NUM)
    {
        return BSP_KEY_EVENT_NONE;
    }

    ev          = s_event[key];
    s_event[key] = BSP_KEY_EVENT_NONE;
    return ev;
}

uint8_t BSP_Key_IsPressed(BSP_KeyId_t key)
{
    if (key >= BSP_KEY_NUM)
    {
        return 0U;
    }
    return s_stable[key];
}
