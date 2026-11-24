/**
  * @file    lv_port_indev.c
  * @brief   LVGL 触摸移植：TP2807 电阻屏（BodyCtrl BSP）
  *
  * 说明：
  *   - BSP_Touch_Scan(0) 每次按下时做 40 次滤波并写入坐标缓存（已含标定系数，
  *     五点最小二乘实测：xfac=0.0644/yfac=0.0936/xoff=-8/yoff=-17）
  *   - 这里只读已校准的 LCD 坐标，不需要再做 map_raw / swap / invert
  *   - PEN 门控 + 按压保持逻辑由 BSP 层保证（浮空读数陷阱已在 BSP 层规避）
  */
#include "lv_port_indev.h"
#include "bsp_touch.h"

#define MY_DISP_HOR_RES   240U
#define MY_DISP_VER_RES   320U

void lv_port_indev_init(void);

static void touchpad_read(lv_indev_drv_t *indev_drv, lv_indev_data_t *data);

void lv_port_indev_init(void)
{
    static lv_indev_drv_t indev_drv;

    /* 触摸已在 StartDefaultTask 中 BSP_Touch_Init()，此处不再重复初始化 */
    lv_indev_drv_init(&indev_drv);
    indev_drv.type    = LV_INDEV_TYPE_POINTER;
    indev_drv.read_cb = touchpad_read;
    lv_indev_drv_register(&indev_drv);
}

static void touchpad_read(lv_indev_drv_t *indev_drv, lv_indev_data_t *data)
{
    static lv_coord_t last_x = 0;
    static lv_coord_t last_y = 0;

    (void)indev_drv;

    if (BSP_Touch_Scan(0) != 0U)
    {
        uint16_t tx = BSP_Touch_GetX();
        uint16_t ty = BSP_Touch_GetY();

        /* 防御性裁剪到屏内 */
        if (tx >= MY_DISP_HOR_RES) { tx = (uint16_t)(MY_DISP_HOR_RES - 1U); }
        if (ty >= MY_DISP_VER_RES) { ty = (uint16_t)(MY_DISP_VER_RES - 1U); }

        last_x = (lv_coord_t)tx;
        last_y = (lv_coord_t)ty;
        data->state = LV_INDEV_STATE_PR;
    }
    else
    {
        data->state = LV_INDEV_STATE_REL;
    }

    data->point.x = last_x;
    data->point.y = last_y;
}
