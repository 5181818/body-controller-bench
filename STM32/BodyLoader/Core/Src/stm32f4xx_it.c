/**
  ******************************************************************************
  * @file    stm32f4xx_it.c
  * @brief   Bootloader 中断服务（仅 SysTick HAL 时基，无其他中断源）
  ******************************************************************************
  */
#include "main.h"
#include "stm32f4xx_it.h"

extern void HAL_IncTick(void);

/**
  * @brief  SysTick 1ms 中断（HAL 时基）
  */
void SysTick_Handler(void)
{
    HAL_IncTick();
}

/**
  * @brief  NMI 处理
  */
void NMI_Handler(void)
{
    while (1)
    {
    }
}

/**
  * @brief  HardFault 处理（Bootloader 故障驻留，LED 由外部观察复位恢复）
  */
void HardFault_Handler(void)
{
    while (1)
    {
    }
}
