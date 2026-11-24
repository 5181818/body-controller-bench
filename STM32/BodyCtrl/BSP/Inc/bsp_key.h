/**
  ******************************************************************************
  * @file    bsp_key.h
  * @brief   板级按键驱动（轮询扫描 + 软件去抖 + 短按/长按识别）
  *
  * 原理图依据：SW1=PE4, SW2=PE3, SW3=PE2，板上 10K 上拉 + 1K 串阻，
  * 按下读到低电平，松开读到高电平。
  *
  * 注意：CubeMX 中这三个引脚的 GPIO_Label 标成了 PE2=SW1 / PE4=SW3，
  * 与原理图丝印相反。本驱动按"物理按键功能"命名，不依赖 CubeMX 标签：
  *   BSP_KEY_DOOR  = PE4 = 板上丝印 SW1
  *   BSP_KEY_LIGHT = PE3 = 板上丝印 SW2
  *   BSP_KEY_FAULT = PE2 = 板上丝印 SW3
  *
  * 使用方式：由按键任务以 BSP_KEY_SCAN_PERIOD_MS 周期调用 BSP_Key_Scan()，
  * 再通过 BSP_Key_GetEvent() 取事件（取走即清除，单次消费）。
  ******************************************************************************
  */
#ifndef __BSP_KEY_H
#define __BSP_KEY_H

#ifdef __cplusplus
extern "C" {
#endif

#include "main.h"

/* 扫描周期（ms），与任务周期保持一致 */
#define BSP_KEY_SCAN_PERIOD_MS   2U
/* 连续稳定采样次数达到该值才认为状态改变（2ms * 3 = 6ms 去抖，快于 6ms 的点击仍可能丢，实测人体点击 >=30ms） */
#define BSP_KEY_DEBOUNCE_CNT     3U
/* 长按阈值（ms） */
#define BSP_KEY_LONG_PRESS_MS    800U

/*
 * 按键有效电平：2026-11-18 两轮实测修正。
 * 实测 v1（按下=高）：松开时三键全部稳定读低（伪长按）；v2（按下=高+无内部上拉）：
 * PE4/PE3 悬空噪声翻越高阈值，RTT 持续刷 down，PE2 安静。
 * 结论：板上按键为按下接 GND 设计，板上无外部上拉（1K 仅为串阻），
 * 依赖 MCU 内部上拉（BSP_Key_Init 中启用 GPIO_PULLUP）。
 * 故 BSP_KEY_ACTIVE_HIGH = 0（按下=低）。若实测相反再翻转。
 */
#define BSP_KEY_ACTIVE_HIGH      0U

typedef enum
{
    BSP_KEY_DOOR = 0,   /* PE4，板上 SW1：车门选择/开关 */
    BSP_KEY_LIGHT,      /* PE3，板上 SW2：灯光模式循环 */
    BSP_KEY_FAULT,      /* PE2，板上 SW3：故障注入/解除 */
    BSP_KEY_NUM
} BSP_KeyId_t;

typedef enum
{
    BSP_KEY_EVENT_NONE = 0,
    BSP_KEY_EVENT_DOWN,     /* 按下已确认（去抖后立即产生，按下即响应） */
    BSP_KEY_EVENT_SHORT,    /* 松开时判定为短按（未达长按阈值） */
    BSP_KEY_EVENT_LONG      /* 持续按下达到长按阈值（仅产生一次） */
} BSP_KeyEvent_t;

/** @brief 初始化按键状态（读取当前电平作为初始稳定态） */
void BSP_Key_Init(void);

/** @brief 周期扫描，必须每 BSP_KEY_SCAN_PERIOD_MS 调用一次 */
void BSP_Key_Scan(void);

/** @brief 取出并清除该按键的待处理事件 */
BSP_KeyEvent_t BSP_Key_GetEvent(BSP_KeyId_t key);

/** @brief 查询按键当前稳定按下状态（1=按下） */
uint8_t BSP_Key_IsPressed(BSP_KeyId_t key);

/** @brief 查询引脚原始电平（1=引脚为高，未经极性换算，调试实证用） */
uint8_t BSP_Key_GetRawLevel(BSP_KeyId_t key);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_KEY_H */
