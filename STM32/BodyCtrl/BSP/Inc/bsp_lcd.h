/**
  ******************************************************************************
  * @file    bsp_lcd.h
  * @brief   板级 LCD 驱动（FSMC 16 位 8080，ILI9341）
  *
  * 2026-11-18 实证修正：与参考工程 E:\code\20260707_PORTRAIT_LCD_TOUCH_TEST
  * （同板已验证可用的驱动）逐项对照后的结论——原理图有误，以下述为准：
  *   - RESET = PB15（原理图标 PC0 是错的！复位脚接错会导致屏始终无响应）
  *   - CS  = PG12 (FSMC_NE4)，RS = PF12 (FSMC_A6)
  *   - 命令地址 0x6C00007E（A6=0），数据地址 0x6C000080（A6=1），参考 emWin 不左移
  *   - 背光无 GPIO 控制（硬件常亮）
  *   - 控制器 ILI9341，竖屏 240x320，MADCTL=0x08（模块竖装）
  ******************************************************************************
  */
#ifndef __BSP_LCD_H
#define __BSP_LCD_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

#define BSP_LCD_W   240U
#define BSP_LCD_H   320U

/* 常用 RGB565 颜色 */
#define BSP_LCD_COLOR_BLACK   0x0000U
#define BSP_LCD_COLOR_WHITE   0xFFFFU
#define BSP_LCD_COLOR_RED     0xF800U
#define BSP_LCD_COLOR_GREEN   0x07E0U
#define BSP_LCD_COLOR_BLUE    0x001FU
#define BSP_LCD_COLOR_YELLOW  0xFFE0U
#define BSP_LCD_COLOR_CYAN    0x07FFU
#define BSP_LCD_COLOR_MAGENTA 0xF81FU
#define BSP_LCD_COLOR_GRAY    0x8430U

/** @brief 初始化（GPIO+FSMC+复位+ILI9341 序列+自检画面）。
 *  @return 控制器 ID 实测值（0x9341）；读 ID 失败也会照常初始化并返回 0 */
uint16_t BSP_LCD_Init(void);

/** @brief 区域块写：把 RGB565 缓冲区写入矩形 [x1..x2]x[y1..y2]（LVGL flush 用）。
 *  @note  buf 按行优先排列，长度须 >= (x2-x1+1)*(y2-y1+1) */
void BSP_LCD_ColorFill(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2,
                       const uint16_t *buf);

/** @brief 全屏填充 */
void BSP_LCD_Clear(uint16_t color);

/** @brief 区域填充 */
void BSP_LCD_Fill(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color);

/** @brief 画单个像素 */
void BSP_LCD_DrawPixel(uint16_t x, uint16_t y, uint16_t color);

/** @brief 显示 ASCII 字符串（5x7 字库子集，缺字符按空格画）。
 *  @param scale 放大倍数 1 或 2 */
void BSP_LCD_ShowString(uint16_t x, uint16_t y, const char *s,
                        uint16_t fg, uint16_t bg, uint8_t scale);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_LCD_H */
