/**
  * @file    lv_port_disp.h
  * @brief   LVGL 显示移植接口（ILI9341 + FSMC 16 位，竖屏 240x320）
  * @note    依赖 BSP_Lcd：先完成 BSP_LCD_Init() 再调用 lv_port_disp_init()
  */
#ifndef LV_PORT_DISP_H
#define LV_PORT_DISP_H

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

/** @brief 注册 LVGL 显示驱动（单缓冲 240x20 行） */
void lv_port_disp_init(void);

#ifdef __cplusplus
}
#endif

#endif /* LV_PORT_DISP_H */
