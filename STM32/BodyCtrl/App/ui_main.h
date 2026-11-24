/**
  * @file    ui_main.h
  * @brief   BodyCtrl 最小 UI（阶段一 L1-L5）：状态页 + 车身控制占位页
  *
  * 注意（对应补充任务书 §5.2/§7）：
  *   - 当前按钮只切换本页显示占位状态，尚未接入车身状态机/请求队列；
  *     CAN 与状态机就绪后，事件回调改为提交请求，最终状态以权威 ECU 状态为准
  *   - 页面文字用 ASCII（默认字体 montserrat_14 无中文字形）
  */
#ifndef UI_MAIN_H
#define UI_MAIN_H

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"

/** @brief 创建全部页面（在 lv_init + port 初始化之后调用一次） */
void UI_Main_Create(void);

#ifdef __cplusplus
}
#endif

#endif /* UI_MAIN_H */
