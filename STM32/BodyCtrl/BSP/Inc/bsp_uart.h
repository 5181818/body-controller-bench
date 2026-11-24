/**
  ******************************************************************************
  * @file    bsp_uart.h
  * @brief   调试串口输出（USART1: PA9=TX, PA10=RX, 115200-8-N-1）
  *
  * 说明：
  *  - 提供 BSP_UART_Printf()，内部用 vsnprintf 组包后阻塞发送，
  *    不使用标准 printf，避免 Keil 半主机（semihosting）导致程序卡死。
  *  - 当前实现未做多任务互斥：若后续多个任务并发打印，需要外部串行化
  *    （例如统一由日志任务输出）。
  ******************************************************************************
  */
#ifndef __BSP_UART_H
#define __BSP_UART_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/** @brief 原始字节发送（阻塞，超时 100ms），返回 0 成功，-1 失败 */
int BSP_UART_Write(const uint8_t *data, uint16_t len);

/** @brief 格式化输出，单次最多 BSP_UART_LINE_MAX 字节（超出截断） */
int BSP_UART_Printf(const char *fmt, ...);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_UART_H */
