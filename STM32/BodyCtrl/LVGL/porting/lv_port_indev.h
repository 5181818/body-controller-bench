/**
  * @file    lv_port_indev.h
  * @brief   LVGL 触摸移植接口（TP2807 电阻屏，BodyCtrl BSP）
  * @note    依赖 BSP_Touch：先完成 BSP_Touch_Init() 再调用 lv_port_indev_init()
  */
#ifndef LV_PORT_INDEV_H
#define LV_PORT_INDEV_H

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

/** @brief 注册 LVGL 触摸输入驱动（指针类型） */
void lv_port_indev_init(void);

#ifdef __cplusplus
}
#endif

#endif /* LV_PORT_INDEV_H */
