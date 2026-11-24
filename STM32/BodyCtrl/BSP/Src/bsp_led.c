/**
  ******************************************************************************
  * @file    bsp_led.c
  * @brief   板级 LED 驱动实现
  ******************************************************************************
  */
#include "bsp_led.h"

typedef struct
{
    GPIO_TypeDef *port;
    uint16_t      pin;
} BSP_LedMap_t;

/* 引脚映射：与原理图 LP1=PF8 / LED2=PF9 / LED3=PF10 一致 */
static const BSP_LedMap_t s_led_map[BSP_LED_NUM] =
{
    { GPIOF, GPIO_PIN_8  },   /* BSP_LED_FAULT  */
    { GPIOF, GPIO_PIN_9  },   /* BSP_LED_TURN_L */
    { GPIOF, GPIO_PIN_10 },   /* BSP_LED_TURN_R */
};

void BSP_LED_Init(void)
{
    BSP_LED_AllOff();
}

void BSP_LED_Set(BSP_LedId_t led, uint8_t on)
{
    if (led >= BSP_LED_NUM)
    {
        return;
    }
    /* 低电平点亮：on -> RESET, off -> SET */
    HAL_GPIO_WritePin(s_led_map[led].port, s_led_map[led].pin,
                      (on != 0U) ? GPIO_PIN_RESET : GPIO_PIN_SET);
}

void BSP_LED_Toggle(BSP_LedId_t led)
{
    if (led >= BSP_LED_NUM)
    {
        return;
    }
    HAL_GPIO_TogglePin(s_led_map[led].port, s_led_map[led].pin);
}

void BSP_LED_AllOff(void)
{
    uint32_t i;
    for (i = 0U; i < (uint32_t)BSP_LED_NUM; i++)
    {
        HAL_GPIO_WritePin(s_led_map[i].port, s_led_map[i].pin, GPIO_PIN_SET);
    }
}
