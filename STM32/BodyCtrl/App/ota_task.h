/**
  ******************************************************************************
  * @file    ota_task.h
  * @brief   App 侧 CAN OTA 接收任务：0x190 下行接收状态机 + W25Q 暂存 +
  *          元数据 READY_TO_INSTALL / 启动自检写 CONFIRMED
  *
  * 权威定义依赖（勿在本文件重复定义）：
  *   - 元数据布局 ota_meta_t / 分区地址 / 状态枚举：见 STM32/BodyLoader/
  *     Core/Inc/bootloader.h（App 侧 App_ota_meta_t 同布局拷贝，见 ota_task.c）
  *   - W25Q 分区图与确认流程：见根目录《Flash分区与链接脚本核对文档.md》§3/§4/§7.3
  *
  * CAN OTA 协议（0x190 PC->ECU 下行 / 0x191 ECU->PC 应答，本项目补充定义）：
  *   BEGIN(0x01): b0=0x01, b1..b4=image_len LE32, b5..b6=fw_version LE16, b7=0
  *   DATA (0x02): b0=0x02, b1..b3=LE24 暂存区偏移, b4..b7=4 字节数据（DLC=8）
  *   END  (0x03): b0=0x03（DLC=1）
  *   ABORT(0x04): b0=0x04（DLC=1）
  *   SHA  (0x05): b0=0x05, b1=段号 0..5, b2..b7=6B 摘要段（6 段 36B，用前 32B）
  *   应答 0x191:  b0=回显命令码, b1=结果码(0=OK 1=状态错 2=长度错 3=偏移错
  *                4=SHA不符 5=W25Q写/擦失败 6=元数据写失败 7=摘要段未收全),
  *                b2..b5=LE32 已收字节数（DATA 应答时=连续覆盖水位）
  *   流控：PC 每 8 帧 DATA（32B）停等 0x191 ACK（超时整窗重发，写入按偏移幂等）；
  *         ECU 在连续水位跨过窗口边界/到达 image_len 时回 ACK，重发重复帧补 ACK，
  *         超前帧登记暂不 ACK（PC 超时重发补洞）——bxCAN 满队 ACK 后丢帧的洞由此修复；
  *         DATA 之外每条命令单帧停等。
  ******************************************************************************
  */
#ifndef __OTA_TASK_H
#define __OTA_TASK_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* OTA 下行帧（canTask RX 分发后经此队列转交 otaTask） */
typedef struct
{
    uint8_t dlc;
    uint8_t data[8];
} OtaFrame_t;

#define OTA_FRAME_QUEUE_DEPTH   32U     /* 吞吐缓冲：PC 8 帧窗口 ×4 余量 */

/** @brief otaTask 主函数（freertos.c 中 osThreadNew 启动，栈 2KB / Normal）。
 *         内部完成：启动自检（W25Q/CAN）-> PENDING_CONFIRM 写 CONFIRMED ->
 *         循环消费 OTA 帧队列（BEGIN/DATA/SHA/END/ABORT 状态机） */
void OTA_App_Task(void *argument);

/** @brief canTask 收到 0x190 OTA 下行帧时调用：转发进 OTA 队列（非阻塞，
 *         队列满丢帧由调用方计数）。任意任务上下文可调，不可在中断调用 */
void OTA_App_Feed(const uint8_t *data, uint8_t dlc);

/* BSP 就绪标志（freertos.c 实现：defaultTask 完成 LCD/触摸/W25Q 自检后置 1） */
extern uint8_t APP_BspReady(void);

#ifdef __cplusplus
}
#endif

#endif /* __OTA_TASK_H */
