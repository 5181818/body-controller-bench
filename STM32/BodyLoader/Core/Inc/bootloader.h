/**
  ******************************************************************************
  * @file    bootloader.h
  * @brief   CAN OTA Bootloader 核心接口
  ******************************************************************************
  * @note    分区权威定义见根目录《Flash分区与链接脚本核对文档.md》。
  *          元数据布局 ota_meta_t 为 PC/ECU 共用权威定义（文档 §4.1）。
  */
#ifndef __BOOTLOADER_H
#define __BOOTLOADER_H

#include "stm32f4xx_hal.h"

/* ---------------- 内部 Flash 分区（文档 §2.2） ---------------- */
#define BL_FLASH_BASE           0x08000000U
#define BL_BOOTLOADER_SIZE      0x00020000U                 /* Sector 0-4, 128KB */
#define BL_APP_ADDR             0x08020000U                 /* Sector 5 起 */
#define BL_APP_MAX_SIZE         0x000E0000U                 /* 896KB, Sector 5-11 */
#define BL_APP_START_SECTOR     5U
#define BL_APP_SECTOR_SIZE      0x00020000U                 /* 128KB */

/* ---------------- W25Q128 OTA 分区（文档 §3.2） ---------------- */
#define OTA_STAGING_ADDR        0x000000U                   /* 新固件暂存区 896KB */
#define OTA_STAGING_SIZE        0x000E0000U
#define OTA_BACKUP_ADDR         0x0E0000U                   /* 旧 App 备份区 896KB */
#define OTA_BACKUP_SIZE         0x000E0000U
#define OTA_META_A_ADDR         0x1C0000U                   /* 元数据 A 记录扇区 */
#define OTA_META_B_ADDR         0x1C1000U                   /* 元数据 B 记录扇区 */
#define OTA_META_SECTOR_SIZE    0x00001000U                 /* 4KB */

/* ---------------- 元数据布局（文档 §4.1，PC/ECU 共用） ---------------- */
#define OTA_META_MAGIC          0x4F54414DU                 /* "MOTA" */
#define OTA_STAG_MAGIC          0x53544147U                 /* "STAG" 暂存区头 */
#define OTA_BKUP_MAGIC          0x424B5550U                 /* "BKUP" 备份区头 */
#define OTA_META_SIZE           96U                         /* 记录总长 */
#define OTA_MODEL_ID            0x42434D31U                 /* "BCM1" 本项目型号字 */

typedef enum {
    OTA_STATE_RECEIVING       = 1U,            /* 暂存区接收中 */
    OTA_STATE_READY_TO_INSTALL= 2U,            /* 校验通过，待安装 */
    OTA_STATE_INSTALLING      = 3U,            /* 搬运中（含备份旧 App） */
    OTA_STATE_PENDING_CONFIRM = 4U,            /* 已安装，待 App 自检确认 */
    OTA_STATE_CONFIRMED       = 5U,            /* App 确认新固件 */
    OTA_STATE_ROLLBACK_DONE   = 6U             /* 已回滚，待人工介入 */
} ota_state_t;
/* 擦除态单独用宏（0xFFFFFFFF 超出 int 枚举范围，文档 §4.2 权威值） */
#define OTA_STATE_EMPTY         0xFFFFFFFFU

typedef struct {
    uint32_t magic;             /* OTA_META_MAGIC */
    uint32_t seq;               /* 单调递增序号，取较大者为最新记录 */
    uint32_t state;             /* ota_state_t */
    uint32_t fw_version;        /* 新固件版本号（应用版本记录位置） */
    uint32_t image_len;         /* 新固件长度（字节），≤0xE0000 */
    uint32_t old_image_len;     /* 当前（旧）App 长度，备份用；无效时 Bootloader 端扫描 */
    uint32_t model_id;          /* 型号校验字，须等于 OTA_MODEL_ID */
    uint8_t  sha256[32];        /* 新固件 SHA-256 摘要 */
    uint32_t crc32_meta;        /* 本记录前 60 字节的 CRC32 */
    uint32_t boot_trial;        /* 试运行计数（2026-11-23 增补，O10）：PENDING_CONFIRM
                                   下 BL 首次跳 App 前写 1；复位后仍 PENDING_CONFIRM
                                   （trial>=1）则回滚。位于 CRC 区之外（借 reserved 前
                                   4B，总长仍 96B），旧记录擦除态 0xFFFFFFFF 按 0 处理 */
    uint8_t  reserved[28];      /* 对齐/预留，总长 96B */
} ota_meta_t;

/* Boot_Run 执行结果（RTT 打印 + LED 行为分类用） */
typedef enum {
    BOOT_ACT_JUMP_OK = 0,       /* 跳转 App 成功（正常路径） */
    BOOT_ACT_ROLLED_BACK,       /* 执行了回滚（App 已是旧版） */
    BOOT_ACT_INSTALL_ERROR,     /* 安装/备份失败（停 Bootloader，错误闪烁） */
    BOOT_ACT_NO_APP             /* 无有效 App（停 Bootloader，慢速闪烁） */
} boot_result_t;

void Boot_Run(void);            /* 执行决策树后跳转或驻留（不返回时驻留错误循环） */

/* 供 main.c 使用的公共动作 */
void Boot_LedInit(void);
void Boot_LedSet(uint8_t on);
void Boot_ErrorLoop(uint32_t period_ms);    /* 驻留错误闪烁循环，不返回 */

#endif /* __BOOTLOADER_H */
