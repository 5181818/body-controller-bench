/**
  ******************************************************************************
  * @file    main.c
  * @brief   CAN OTA Bootloader 入口（BodyLoader，0x08000000，Sector 0-4）
  ******************************************************************************
  * @note    上电 -> 时钟(168MHz, 与 BodyCtrl 同源) -> GPIO/SPI1 -> W25Q128
  *          -> Boot_Run() 决策树（安装/回滚/跳转）。
  *          无 RTOS、无用户中断（仅 SysTick HAL 时基）。日志走 RTT（仅 ASCII）。
  */
#include "main.h"
#include "spi.h"
#include "gpio.h"
#include "bootloader.h"
#include "bsp_w25q128.h"
#include "SEGGER_RTT.h"

/* ---------------- 时钟配置：与 BodyCtrl 完全一致（HSE 25M/8*336/2 = 168MHz） ---------------- */

static void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  __HAL_RCC_PWR_CLK_ENABLE();
  __HAL_PWR_VOLTAGESCALING_CONFIG(PWR_REGULATOR_VOLTAGE_SCALE1);

  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLM = 8;
  RCC_OscInitStruct.PLL.PLLN = 336;
  RCC_OscInitStruct.PLL.PLLP = RCC_PLLP_DIV2;
  RCC_OscInitStruct.PLL.PLLQ = 4;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV4;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV2;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_5) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief  Bootloader 主入口
  */
int main(void)
{
    HAL_Init();
    SystemClock_Config();

    (void)SEGGER_RTT_Init();
    (void)SEGGER_RTT_WriteString(0, "\r\nBL: BodyLoader up\r\n");

    Boot_LedInit();
    MX_GPIO_Init();
    MX_SPI1_Init();

    /* W25Q128 是元数据/暂存/备份的唯一依赖，失败则无法做任何 OTA 决策 */
    if (BSP_W25Q_Init() == 0U)
    {
        (void)SEGGER_RTT_WriteString(0, "BL: W25Q init FAIL\r\n");
        Boot_ErrorLoop(100U);
    }

    /* 注意：若 App 区为空且 W25Q 元数据无有效记录，Boot_Run 驻留慢闪循环 */
    Boot_Run();

    /* Boot_Run 正常路径不返回；到这里说明决策树走了未知分支 */
    Boot_ErrorLoop(100U);
    return 0;
}

/**
  * @brief  错误处理（关中断驻留）
  */
void Error_Handler(void)
{
    __disable_irq();
    while (1)
    {
    }
}
