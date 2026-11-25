/**
  ******************************************************************************
  * @file    health.h
  * @brief   任务健康监控 + IWDG 独立看门狗（LSI 时钟，软件停摆照跑）
  *
  * 架构（交接文档 §5 条目 3）：
  *   各任务主循环内调 Health_Alive(id) 置活跃标志 ->
  *   healthTask 每 500ms 汇总裁决（五任务标志全齐才喂狗）->
  *   任一任务停摆即停止喂狗，IWDG 约 3s 后复位整机兜底。
  *
  * 喂狗规则：
  *   - 常规喂狗只发生在 healthTask，且仅在五任务全部活跃时；
  *   - otaTask 执行 W25Q 批量扇区擦除（BEGIN，最坏 20s+）时在擦除
  *     循环内逐扇区调 Health_Feed() 直喂（循环推进即进度，标准做法）；
  *   - OTA 安装（搬运/回滚）发生在 Bootloader 阶段，IWDG 此时未启动，
  *     不会被误咬（IWDG 仅在 App 的 Health_IwdgInit 后才开始计时）。
  *   - IWDG 复位等效意外断电，与 Bootloader meta 状态机天然兼容
  *     （READY->重装、PENDING trial>=1->回滚，O10/O11 已实测）。
  ******************************************************************************
  */
#ifndef APP_HEALTH_H
#define APP_HEALTH_H

#include <stdint.h>

/* ================= 看门狗卡死演示开关（验证用，交付默认关闭） =================
 * 置 1 编译后：STALL_ID 任务在开机 STALL_DELAY_MS 后停止置活跃标志 ->
 * healthTask 打印 "[HEALTH] stall: xxx" -> 停喂 -> IWDG 约 3s 自动复位 ->
 * 重启后 Health_IwdgInit 打印 "reset cause = IWDG"。RTT 全程在线即可抓取
 * 完整证据链。验证完成后务必改回 0 重新编译烧录。 */
#define HEALTH_DEMO_STALL          0U
#define HEALTH_DEMO_STALL_ID       HEALTH_ID_UI
#define HEALTH_DEMO_STALL_DELAY_MS 8000U

/* 受监控任务编号（各任务主循环内置活跃标志） */
#define HEALTH_ID_DEFAULT   0U  /* defaultTask：按键扫描 + LED 心跳（2ms 周期） */
#define HEALTH_ID_UI        1U  /* uiTask：LVGL timer_handler（5ms 周期） */
#define HEALTH_ID_BODY      2U  /* bodyTask：车身状态机裁决（10ms 周期） */
#define HEALTH_ID_CAN       3U  /* canTask：RX 队列消费 + 0x180 周期报文（10ms 周期） */
#define HEALTH_ID_OTA       4U  /* otaTask：0x190 帧消费（队列超时 100ms 周期） */
#define HEALTH_TASK_NUM     5U

/* 初始化 IWDG（App 启动末段调用：W25Q 自检等阻塞初始化之后、调度循环之前） */
void Health_IwdgInit(void);

/* 任务活跃标志（各任务主循环内调用，非阻塞） */
void Health_Alive(uint8_t id);

/* 直喂看门狗（仅限可证明推进的长操作循环内使用，如 OTA 扇区擦除） */
void Health_Feed(void);

/* healthTask 主函数（freertos.c 创建任务时挂入） */
void Health_Task(void *argument);

#endif /* APP_HEALTH_H */
