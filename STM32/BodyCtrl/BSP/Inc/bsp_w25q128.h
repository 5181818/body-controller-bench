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

/* ---------------- 故障注入（O9 受控测试用，RAM 标志复位即清，0=正常） ---------------- */
#define W25_INJ_FAIL_WRITE      0x01U  /* PageProgram 不碰总线直接返回失败 */
#define W25_INJ_FAIL_ERASE      0x02U  /* SectorErase 不碰总线直接返回失败 */
#define W25_INJ_ERASE_THEN_FAIL 0x04U  /* SectorErase 真实执行本次擦除后返回失败
 *（模拟"擦完才报错"器件——用于 OTA#2 BEGIN 破坏暂存区旧镜像，
 *  验证 Bootloader 对 READY+损坏暂存区的 SHA 复验防御，勿与写/擦失败叠加使用） */

/** @brief 设置注入掩码（任意任务可调；值域 0x00-0x07，0=解除全部注入） */
void BSP_W25Q_InjectSet(uint8_t mask);

/** @brief 读当前注入掩码 */
uint8_t BSP_W25Q_InjectGet(void);

/** @brief 自检：ID -> 擦除 -> 写 pattern -> 回读比对 -> 跨页写拒绝检查，
 *         结果经 RTT 打印。@return 1=全部通过 */
uint8_t BSP_W25Q_SelfTest(void);

#ifdef __cplusplus
}
#endif

#endif /* __BSP_W25Q128_H */
