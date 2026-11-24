/**
  ******************************************************************************
  * @file    bsp_uart.c
  * @brief   调试串口输出实现
  ******************************************************************************
  */
#include "bsp_uart.h"
#include "usart.h"
#include "SEGGER_RTT.h"

#include <stdarg.h>
#include <stdio.h>

#define BSP_UART_LINE_MAX   128U
#define BSP_UART_TIMEOUT_MS 100U

int BSP_UART_Write(const uint8_t *data, uint16_t len)
{
    if ((data == NULL) || (len == 0U))
    {
        return 0;
    }
    if (HAL_UART_Transmit(&huart1, (uint8_t *)data, len, BSP_UART_TIMEOUT_MS) != HAL_OK)
    {
        return -1;
    }
    return 0;
}

int BSP_UART_Printf(const char *fmt, ...)
{
    char    buf[BSP_UART_LINE_MAX];
    va_list args;
    int     n;

    if (fmt == NULL)
    {
        return -1;
    }

    va_start(args, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    if (n < 0)
    {
        return -1;
    }
    if ((size_t)n >= sizeof(buf))
    {
        n = (int)sizeof(buf) - 1;   /* 截断，保证以 '\0' 结束 */
    }

    /* 双路输出：RTT（经 J-Link SWD 排线，无需 USB-TTL）+ USART1（接 TTL 时可见） */
    SEGGER_RTT_WriteString(0, buf);
    return BSP_UART_Write((const uint8_t *)buf, (uint16_t)n);
}
