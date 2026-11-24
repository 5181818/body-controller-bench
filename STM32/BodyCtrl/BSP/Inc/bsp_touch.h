/**
  ******************************************************************************
  * @file    bsp_touch.h
  * @brief   板级触摸驱动（TP2807/XPT2046 类电阻屏，GPIO 模拟 SPI）
  *
  * 引脚（D1 §10 + 参考工程 20260707_PORTRAIT_LCD_TOUCH_TEST 实证一致）：
  *   T_CLK = PB0（推挽输出）  T_CS = PC13（推挽输出）
  *   T_DIN(MOSI) = PF11（推挽输出）
  *   T_OUT(MISO) = PB2（输入上拉）  T_PEN/IRQ = PB1（输入上拉，按下为低）
  *
  * 使用：每 BSP_KEY_SCAN_PERIOD_MS（2ms）调用一次 BSP_Touch_Scan(0)；
  * 平时只查 PEN 引脚（廉价），按下时才做 40 次排序滤波 ADC 读取。
  * 校准：xfac/yfac/xoff/yoff 将 ADC 映射到 LCD 坐标，已实测写死（五点拟合）。
  ******************************************************************************
  */
#ifndef __BSP_TOUCH_H
#define __BSP_TOUCH_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/* XPT2046 命令（参考工程同款） */
#define TP_CMD_RDX   0xD0U   /* 读 X */
#define TP_CMD_RDY   0x90U   /* 读 Y */

/** @brief 初始化（DWT 微秒延时 + GPIO + 预热读取），返回 PEN 空闲电平（1=高，正常） */
uint8_t BSP_Touch_Init(void);

/** @brief 周期扫描：tp=0 屏幕坐标（校准变换后写入坐标缓存），tp=1 原始 ADC。
 *  @retval 非 0 表示当前按下 */
uint8_t BSP_Touch_Scan(uint8_t tp);

/** @brief 当前按下状态（1=按下） */
uint8_t BSP_Touch_IsPressed(void);

/** @brief 取最近一次扫描的 LCD 映射坐标 */
uint16_t BSP_Touch_GetX(void);
uint16_t BSP_Touch_GetY(void);

/** @brief 取最近一次扫描的原始 ADC 值（调试/标定用） */
uint16_t BSP_Touch_GetRawX(void);
uint16_t BSP_Touch_GetRawY(void);

/** @brief 设置校准参数（标定后由应用写入） */
void BSP_Touch_SetCalib(float xfac, float yfac, int16_t xoff, int16_t yoff);

/** @brief 两点标定：屏上依次出现两个十字叉，各按一次，自动算校准系数。
 *  @retval 0=失败（超时未按） 1=成功（系数已生效，经 RTT 打印） */
uint8_t BSP_Touch_Calibrate2P(void);

/** @brief 原始读数诊断（临时）：屏上画 5 个编号标记，按住期间每 150ms 打印原始 ADC，
 *  完成 6 次按下-松开后返回。用于排查读数不随位置变化的问题 */
void BSP_Touch_Diag(void);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_TOUCH_H */
