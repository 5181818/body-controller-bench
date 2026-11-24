/**
  ******************************************************************************
  * @file    bsp_led.h
  * @brief   板级 LED 驱动（407ZGT6 开发板，低电平点亮）
  *
  * 原理图依据：LED1=PF8, LED2=PF9, LED3=PF10，接法为 3.3V -> LED -> 电阻 -> MCU 引脚，
  * 因此输出低电平点亮。GPIO 已在 CubeMX 中配置为推挽输出且初始为高（灭）。
  ******************************************************************************
  */
#ifndef __BSP_LED_H
#define __BSP_LED_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

typedef enum
{
    BSP_LED_FAULT = 0,   /* PF8  LED1 故障指示灯 */
    BSP_LED_TURN_L,      /* PF9  LED2 左转向灯   */
    BSP_LED_TURN_R,      /* PF10 LED3 右转向灯   */
    BSP_LED_NUM
} BSP_LedId_t;

/** @brief 初始化：确保三灯全灭（GPIO 由 CubeMX 初始化，此处只设置输出电平） */
void BSP_LED_Init(void);

/** @brief 设置 LED 亮灭（on!=0 点亮） */
void BSP_LED_Set(BSP_LedId_t led, uint8_t on);

/** @brief 翻转 LED 状态 */
void BSP_LED_Toggle(BSP_LedId_t led);

/** @brief 全部熄灭 */
void BSP_LED_AllOff(void);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_LED_H */
