/**
  ******************************************************************************
  * @file    bsp_w25q128.c
  * @brief   W25Q128 SPI NOR Flash 驱动实现（SPI1 @10.5MHz，模式 0，CS=PB14）
  *          BodyLoader 版：由 BodyCtrl 版裁剪，移除 SelfTest 与 UART 打印依赖。
  *          指令集/时序与原版一致（已通过 BodyCtrl 六步自检实测）。
  ******************************************************************************
  */
#include "bsp_w25q128.h"
#include "spi.h"
#include "main.h"

#include <string.h>

/* ---------------- 指令定义（W25Q 系列数据手册） ---------------- */
#define W25_CMD_JEDEC_ID        0x9FU
#define W25_CMD_RELEASE_PD      0xABU
#define W25_CMD_READ_DATA       0x03U
#define W25_CMD_WRITE_ENABLE    0x06U
#define W25_CMD_PAGE_PROGRAM    0x02U
#define W25_CMD_SECTOR_ERASE    0x20U
#define W25_CMD_BLOCK_ERASE_64K 0xD8U
#define W25_CMD_READ_SR1        0x05U
#define W25_CMD_RESET_ENABLE    0x66U
#define W25_CMD_RESET           0x99U

#define W25_SR1_BUSY_MASK       0x01U

/* Bootloader 安装/回滚需整区擦除，64KB 块擦除典型 150ms，上限放宽 */
#define W25_BUSY_TIMEOUT_MS_BLOCK   2200U
#define W25_BUSY_TIMEOUT_MS_SECTOR  500U
#define W25_SPI_TIMEOUT_MS          50U

/* ---------------- 底层收发 ---------------- */

static void w25_cs_low(void)  { HAL_GPIO_WritePin(FLASH_CS_GPIO_Port, FLASH_CS_Pin, GPIO_PIN_RESET); }
static void w25_cs_high(void) { HAL_GPIO_WritePin(FLASH_CS_GPIO_Port, FLASH_CS_Pin, GPIO_PIN_SET); }

static uint8_t w25_tx_rx(const uint8_t *tx, uint8_t *rx, uint16_t len)
{
    return (HAL_SPI_TransmitReceive(&hspi1, (uint8_t *)tx, rx, len,
                                    W25_SPI_TIMEOUT_MS) == HAL_OK) ? 1U : 0U;
}

static uint8_t w25_tx(const uint8_t *tx, uint16_t len)
{
    return (HAL_SPI_Transmit(&hspi1, (uint8_t *)tx, len,
                             W25_SPI_TIMEOUT_MS) == HAL_OK) ? 1U : 0U;
}

/* 读 SR1 */
static uint8_t w25_read_sr1(void)
{
    uint8_t tx[2] = { W25_CMD_READ_SR1, 0x00U };
    uint8_t rx[2] = { 0U, 0U };

    w25_cs_low();
    (void)w25_tx_rx(tx, rx, 2U);
    w25_cs_high();
    return rx[1];
}

/* 等待 BUSY 清零，超时返回 0 */
static uint8_t w25_wait_busy(uint32_t timeout_ms)
{
    uint32_t start = HAL_GetTick();
    while ((w25_read_sr1() & W25_SR1_BUSY_MASK) != 0U)
    {
        if ((HAL_GetTick() - start) >= timeout_ms)
        {
            return 0U;
        }
    }
    return 1U;
}

static void w25_write_enable(void)
{
    uint8_t cmd = W25_CMD_WRITE_ENABLE;
    w25_cs_low();
    (void)w25_tx(&cmd, 1U);
    w25_cs_high();
}

/* ---------------- 对外接口 ---------------- */

uint32_t BSP_W25Q_ReadID(void)
{
    uint8_t tx[4] = { W25_CMD_JEDEC_ID, 0U, 0U, 0U };
    uint8_t rx[4] = { 0U, 0U, 0U, 0U };

    w25_cs_low();
    (void)w25_tx_rx(tx, rx, 4U);
    w25_cs_high();

    return ((uint32_t)rx[1] << 16) | ((uint32_t)rx[2] << 8) | (uint32_t)rx[3];
}

uint8_t BSP_W25Q_Init(void)
{
    /* 复位使能 + 复位（消除异常状态） */
    uint8_t cmd[1];

    cmd[0] = W25_CMD_RESET_ENABLE;
    w25_cs_low();
    (void)w25_tx(cmd, 1U);
    w25_cs_high();

    cmd[0] = W25_CMD_RESET;
    w25_cs_low();
    (void)w25_tx(cmd, 1U);
    w25_cs_high();

    /* 复位后等待 tRST=30us 级别；10.5MHz SPI 下加 1ms 余量 */
    HAL_Delay(1U);

    return (BSP_W25Q_ReadID() == BSP_W25_JEDEC_ID) ? 1U : 0U;
}

uint8_t BSP_W25Q_Read(uint32_t addr, uint8_t *buf, uint32_t len)
{
    uint8_t cmd[4];

    if ((buf == NULL) || (len == 0U) || ((addr + len) > BSP_W25_TOTAL_SIZE))
    {
        return 0U;
    }

    cmd[0] = W25_CMD_READ_DATA;
    cmd[1] = (uint8_t)(addr >> 16);
    cmd[2] = (uint8_t)(addr >> 8);
    cmd[3] = (uint8_t)(addr);

    w25_cs_low();
    if (w25_tx(cmd, 4U) == 0U)
    {
        w25_cs_high();
        return 0U;
    }
    {
        /* HAL_SPI_Receive 单次最多 65535 字节，超过按 32KB 分块（同一 CS 拉低期间
         * 器件支持地址自动递增连续读） */
        uint8_t ok = 1U;
        uint32_t remain = len;
        uint8_t *p = buf;
        while ((remain > 0U) && (ok != 0U))
        {
            uint16_t chunk = (remain > 32768U) ? 32768U : (uint16_t)remain;
            if (HAL_SPI_Receive(&hspi1, p, chunk, W25_SPI_TIMEOUT_MS) != HAL_OK)
            {
                ok = 0U;
            }
            p += chunk;
            remain -= chunk;
        }
        w25_cs_high();
        return ok;
    }
}

uint8_t BSP_W25Q_PageProgram(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    uint8_t cmd[4];

    if ((buf == NULL) || (len == 0U) || (len > BSP_W25_PAGE_SIZE) ||
        ((addr % BSP_W25_PAGE_SIZE) + len > BSP_W25_PAGE_SIZE))
    {
        return 0U;                      /* 拒绝跨页/超长，防地址回绕写错位置 */
    }

    w25_write_enable();

    cmd[0] = W25_CMD_PAGE_PROGRAM;
    cmd[1] = (uint8_t)(addr >> 16);
    cmd[2] = (uint8_t)(addr >> 8);
    cmd[3] = (uint8_t)(addr);

    w25_cs_low();
    if (w25_tx(cmd, 4U) == 0U)
    {
        w25_cs_high();
        return 0U;
    }
    if (w25_tx(buf, (uint16_t)len) == 0U)
    {
        w25_cs_high();
        return 0U;
    }
    w25_cs_high();

    return w25_wait_busy(W25_BUSY_TIMEOUT_MS_SECTOR);
}

uint8_t BSP_W25Q_SectorErase(uint32_t addr)
{
    uint8_t cmd[4];

    if ((addr % BSP_W25_SECTOR_SIZE) != 0U)
    {
        return 0U;                      /* 必须扇区对齐 */
    }

    w25_write_enable();

    cmd[0] = W25_CMD_SECTOR_ERASE;
    cmd[1] = (uint8_t)(addr >> 16);
    cmd[2] = (uint8_t)(addr >> 8);
    cmd[3] = (uint8_t)(addr);

    w25_cs_low();
    if (w25_tx(cmd, 4U) == 0U)
    {
        w25_cs_high();
        return 0U;
    }
    w25_cs_high();

    return w25_wait_busy(W25_BUSY_TIMEOUT_MS_SECTOR);
}

/* 64KB 块擦除（数据手册指令 0xD8）：安装/备份整区清空时比逐扇区快一个数量级 */
uint8_t BSP_W25Q_BlockErase64K(uint32_t addr)
{
    uint8_t cmd[4];

    if ((addr % BSP_W25_BLOCK_SIZE) != 0U)
    {
        return 0U;                      /* 必须 64KB 块对齐 */
    }

    w25_write_enable();

    cmd[0] = W25_CMD_BLOCK_ERASE_64K;
    cmd[1] = (uint8_t)(addr >> 16);
    cmd[2] = (uint8_t)(addr >> 8);
    cmd[3] = (uint8_t)(addr);

    w25_cs_low();
    if (w25_tx(cmd, 4U) == 0U)
    {
        w25_cs_high();
        return 0U;
    }
    w25_cs_high();

    return w25_wait_busy(W25_BUSY_TIMEOUT_MS_BLOCK);
}
