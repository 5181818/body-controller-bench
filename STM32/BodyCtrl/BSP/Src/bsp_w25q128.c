/**
  ******************************************************************************
  * @file    bsp_w25q128.c
  * @brief   W25Q128 SPI NOR Flash 驱动实现（SPI1 @10.5MHz，模式 0，CS=PB14）
  ******************************************************************************
  */
#include "bsp_w25q128.h"
#include "spi.h"
#include "main.h"
#include "bsp_uart.h"

#include <string.h>

/* ---------------- 指令定义（W25Q 系列数据手册） ---------------- */
#define W25_CMD_JEDEC_ID        0x9FU
#define W25_CMD_RELEASE_PD      0xABU
#define W25_CMD_READ_DATA       0x03U
#define W25_CMD_WRITE_ENABLE    0x06U
#define W25_CMD_PAGE_PROGRAM    0x02U
#define W25_CMD_SECTOR_ERASE    0x20U
#define W25_CMD_READ_SR1        0x05U
#define W25_CMD_RESET_ENABLE    0x66U
#define W25_CMD_RESET           0x99U

#define W25_SR1_BUSY_MASK       0x01U

#define W25_BUSY_TIMEOUT_MS     500U    /* 4KB 扇区擦除典型 45ms，上限留足 */
#define W25_SPI_TIMEOUT_MS      50U

/* ---------------- 故障注入（O9 受控测试，见 bsp_w25q128.h 掩码定义） ---------------- */
static volatile uint8_t s_inj_mask = 0U;   /* RAM 标志，复位即清，无持久化隐患 */

void BSP_W25Q_InjectSet(uint8_t mask)
{
    s_inj_mask = (uint8_t)(mask & 0x07U);
}

uint8_t BSP_W25Q_InjectGet(void)
{
    return s_inj_mask;
}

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
static uint8_t w25_wait_busy(void)
{
    uint32_t start = HAL_GetTick();
    while ((w25_read_sr1() & W25_SR1_BUSY_MASK) != 0U)
    {
        if ((HAL_GetTick() - start) >= W25_BUSY_TIMEOUT_MS)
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

    if ((s_inj_mask & W25_INJ_FAIL_WRITE) != 0U)
    {
        return 0U;                      /* O9 注入：写失败（不碰总线） */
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

    return w25_wait_busy();
}

uint8_t BSP_W25Q_SectorErase(uint32_t addr)
{
    uint8_t cmd[4];

    if ((addr % BSP_W25_SECTOR_SIZE) != 0U)
    {
        return 0U;                      /* 必须扇区对齐 */
    }

    if ((s_inj_mask & W25_INJ_FAIL_ERASE) != 0U)
    {
        return 0U;                      /* O9 注入：擦失败（不碰总线，内容不变） */
    }
    /* ERASE_THEN_FAIL：真实执行本次擦除（内容被破坏）后返回失败，
     * 模拟"擦完才报错"器件；与 FAIL_* 位叠加时以真实执行为准 */
    if ((s_inj_mask & W25_INJ_ERASE_THEN_FAIL) != 0U)
    {
        w25_write_enable();
        cmd[0] = W25_CMD_SECTOR_ERASE;
        cmd[1] = (uint8_t)(addr >> 16);
        cmd[2] = (uint8_t)(addr >> 8);
        cmd[3] = (uint8_t)(addr);
        w25_cs_low();
        if (w25_tx(cmd, 4U) != 0U)
        {
            w25_cs_high();
            (void)w25_wait_busy();      /* 等真实擦除完成再报失败 */
        }
        else
        {
            w25_cs_high();
        }
        return 0U;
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

    return w25_wait_busy();
}

/* ---------------- 自检 ---------------- */

/* 缓冲放静态区：defaultTask 栈仅 512B，512B 局部数组会击穿栈（2026-11-19 实测教训） */
static uint8_t s_wbuf[BSP_W25_PAGE_SIZE];
static uint8_t s_rbuf[BSP_W25_PAGE_SIZE];

uint8_t BSP_W25Q_SelfTest(void)
{
    uint8_t pass = 1U;

    /* 1. JEDEC ID（Init 已验，这里打印） */
    BSP_UART_Printf("[W25] JEDEC ID = 0x%06X %s\r\n",
                    (unsigned)BSP_W25Q_ReadID(),
                    (BSP_W25Q_ReadID() == BSP_W25_JEDEC_ID) ? "OK" : "FAIL");

    /* 2. 擦除扇区 0 */
    if (BSP_W25Q_SectorErase(0x000000U) == 0U)
    {
        BSP_UART_Printf("[W25] erase FAIL\r\n");
        return 0U;
    }

    /* 3. 擦除后回读应为 0xFF */
    {
        uint8_t buf[8];
        uint8_t i;
        uint8_t all_ff = 1U;

        (void)BSP_W25Q_Read(0x000000U, buf, 8U);
        for (i = 0U; i < 8U; i++)
        {
            if (buf[i] != 0xFFU) { all_ff = 0U; }
        }
        BSP_UART_Printf("[W25] erased read 0xFF: %s\r\n", all_ff ? "OK" : "FAIL");
        pass &= all_ff;
    }

    /* 4. 页编程 pattern + 回读比对（256 字节全页，缓冲用静态区） */
    {
        uint8_t *wbuf = s_wbuf;
        uint8_t *rbuf = s_rbuf;
        uint16_t i;

        for (i = 0U; i < BSP_W25_PAGE_SIZE; i++)
        {
            wbuf[i] = (uint8_t)(i & 0xFFU);
        }
        if (BSP_W25Q_PageProgram(0x000000U, wbuf, BSP_W25_PAGE_SIZE) == 0U)
        {
            BSP_UART_Printf("[W25] page program FAIL\r\n");
            return 0U;
        }
        memset(rbuf, 0, sizeof(rbuf));
        (void)BSP_W25Q_Read(0x000000U, rbuf, BSP_W25_PAGE_SIZE);
        if (memcmp(wbuf, rbuf, BSP_W25_PAGE_SIZE) != 0)
        {
            BSP_UART_Printf("[W25] readback FAIL\r\n");
            pass = 0U;
        }
        else
        {
            BSP_UART_Printf("[W25] page program + readback 256B: OK (d0=0x%02X d255=0x%02X)\r\n",
                            (unsigned)rbuf[0], (unsigned)rbuf[255]);
        }
    }

    /* 5. 跨页写拒绝检查：页 0 尾部写 2 字节应被 API 拒绝 */
    {
        uint8_t two[2] = { 0xA5U, 0x5AU };
        uint8_t rejected = (BSP_W25Q_PageProgram(0x0000FFU, two, 2U) == 0U) ? 1U : 0U;
        BSP_UART_Printf("[W25] cross-page write rejected: %s\r\n", rejected ? "OK" : "FAIL");
        pass &= rejected;
    }

    /* 6. 扇区 1 独立性：写 0x1000 后扇区 0 数据不被破坏 */
    {
        uint8_t w2[4] = { 0x11U, 0x22U, 0x33U, 0x44U };
        uint8_t r2[4];
        uint8_t r0[4];
        uint8_t ok = 1U;

        if (BSP_W25Q_SectorErase(0x001000U) == 0U) { ok = 0U; }
        else if (BSP_W25Q_PageProgram(0x001000U, w2, 4U) == 0U) { ok = 0U; }
        else
        {
            (void)BSP_W25Q_Read(0x001000U, r2, 4U);
            (void)BSP_W25Q_Read(0x000000U, r0, 4U);
            if ((memcmp(w2, r2, 4U) != 0) || (r0[0] != 0x00U) || (r0[3] != 0x03U))
            {
                ok = 0U;
            }
        }
        BSP_UART_Printf("[W25] sector independence: %s\r\n", ok ? "OK" : "FAIL");
        pass &= ok;
    }

    BSP_UART_Printf("[W25] selftest %s\r\n", pass ? "PASS" : "FAIL");
    return pass;
}
