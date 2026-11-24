/**
  ******************************************************************************
  * @file    bsp_w25q128.h
  * @brief   W25Q128 (16MB SPI NOR Flash) 驱动
  *
  * 硬件接线（D1_硬件核对文档 实证）：SPI1 PB3=SCK / PB4=MISO / PB5=MOSI，
  * CS=PB14（GPIO 输出，CubeMX 初始化为高电平=未选中）。
  * SPI1 为 Flash 独占总线（与 FSMC LCD/触摸软件 SPI 无共用），无需互斥。
  *
  * 器件参数：页 256B，扇区 4KB，块 64KB，容量 16MB，24 位地址。
  * JEDEC ID 预期：0xEF4018（Winbond W25Q128）。
  ******************************************************************************
  */
#ifndef __BSP_W25Q128_H
#define __BSP_W25Q128_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>

/* 器件几何参数 */
#define BSP_W25_PAGE_SIZE       256U
#define BSP_W25_SECTOR_SIZE     4096U
#define BSP_W25_BLOCK_SIZE      65536U
#define BSP_W25_TOTAL_SIZE      (16U * 1024U * 1024U)

/* JEDEC ID（Winbond W25Q128） */
#define BSP_W25_JEDEC_ID        0xEF4018U

/** @brief 初始化：复位器件 + 读 JEDEC ID 校验
 *  @return 1=ID 匹配就绪 0=失败 */
uint8_t BSP_W25Q_Init(void);

/** @brief 读 JEDEC ID */
uint32_t BSP_W25Q_ReadID(void);

/** @brief 读数据（任意长度，自动跨页连续读）
 *  @return 1=成功 0=失败 */
uint8_t BSP_W25Q_Read(uint32_t addr, uint8_t *buf, uint32_t len);

/** @brief 页编程（len<=256 且不得跨页边界，调用方保证；写前需已擦除）
 *  @return 1=成功 0=失败 */
uint8_t BSP_W25Q_PageProgram(uint32_t addr, const uint8_t *buf, uint32_t len);

/** @brief 扇区擦除 4KB（阻塞等待擦除完成，超时 500ms）
 *  @return 1=成功 0=失败 */
uint8_t BSP_W25Q_SectorErase(uint32_t addr);

/** @brief 64KB 块擦除（BodyLoader 新增：安装/备份整区清空用，须 64KB 对齐）
 *  @return 1=成功 0=失败 */
uint8_t BSP_W25Q_BlockErase64K(uint32_t addr);

/** @brief 自检：ID -> 擦除 -> 写 pattern -> 回读比对 -> 跨页写拒绝检查，
 *         结果经 RTT 打印。@return 1=全部通过 */
uint8_t BSP_W25Q_SelfTest(void);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_W25Q128_H */
