/**
  * @file    lv_port_disp.c
  * @brief   LVGL 显示移植：ILI9341 + FSMC 16 位 8080，竖屏 240x320（BodyCtrl BSP）
  *
  * 移植说明：
  *   - 单缓冲：240 列 x 20 行 x 2 字节 = 9600 B（静态分配，核算过 RAM 后确定）
  *   - flush 直接调 BSP_LCD_ColorFill() 设窗口 + 连续写数据（FSMC 阻塞写，无 DMA）
  *   - flush 为同步完成，写完立即 lv_disp_flush_ready()
  */
#include "lv_port_disp.h"
#include "bsp_lcd.h"

#define MY_DISP_HOR_RES   240U
#define MY_DISP_VER_RES   320U
#define LVGL_BUF_LINES    20U

static void disp_flush(lv_disp_drv_t *disp_drv, const lv_area_t *area, lv_color_t *color_p);

void lv_port_disp_init(void)
{
    static lv_disp_draw_buf_t draw_buf;
    static lv_color_t buf1[MY_DISP_HOR_RES * LVGL_BUF_LINES];   /* 9.6KB 静态缓冲 */
    static lv_disp_drv_t disp_drv;

    lv_disp_draw_buf_init(&draw_buf, buf1, NULL, MY_DISP_HOR_RES * LVGL_BUF_LINES);

    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res  = (lv_coord_t)MY_DISP_HOR_RES;
    disp_drv.ver_res  = (lv_coord_t)MY_DISP_VER_RES;
    disp_drv.flush_cb = disp_flush;
    disp_drv.draw_buf = &draw_buf;
    lv_disp_drv_register(&disp_drv);
}

static void disp_flush(lv_disp_drv_t *disp_drv, const lv_area_t *area, lv_color_t *color_p)
{
    /* 防御性裁剪：LVGL 正常给出的区域都在屏内 */
    if ((area->x2 < 0) || (area->y2 < 0) ||
        (area->x1 >= (lv_coord_t)MY_DISP_HOR_RES) ||
        (area->y1 >= (lv_coord_t)MY_DISP_VER_RES))
    {
        lv_disp_flush_ready(disp_drv);
        return;
    }

    BSP_LCD_ColorFill((uint16_t)area->x1, (uint16_t)area->y1,
                      (uint16_t)area->x2, (uint16_t)area->y2,
                      (const uint16_t *)color_p);

    lv_disp_flush_ready(disp_drv);
}
