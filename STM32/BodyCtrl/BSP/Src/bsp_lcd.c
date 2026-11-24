/**
  ******************************************************************************
  * @file    bsp_lcd.c
  * @brief   板级 LCD 驱动（FSMC 16 位 8080，ILI9341）
  *
  * 2026-11-18 按参考工程 E:\code\20260707_PORTRAIT_LCD_TOUCH_TEST（同板已验证）
  * 全面修正：RESET=PB15、CMD=0x6C00007E/DATA=0x6C000080、NE4、
  * 读 ADDSET=15/DATAST=60、写 ADDSET=3/DATAST=2、MADCTL=0x08 竖屏。
  *
  * 上一版教训（RTT 实证）：复位脚按原理图接 PC0 导致屏全程无响应，
  * 四个片选区读回值均为悬空值（首读回显命令字 0x00D3，随后 FFFF）。
  ******************************************************************************
  */
#include "bsp_lcd.h"
#include "bsp_uart.h"

#include <string.h>
#include <stdio.h>

/* FSMC NE4（参考工程实证），RS=A6：命令 A6=0，数据 A6=1 */
#define LCD_CMD_ADDR   0x6C00007EUL
#define LCD_DAT_ADDR   0x6C000080UL

static volatile uint16_t *s_cmd  = (volatile uint16_t *)LCD_CMD_ADDR;
static volatile uint16_t *s_data = (volatile uint16_t *)LCD_DAT_ADDR;

/* RESET = PB15（实证修正，原理图 PC0 有误） */
#define LCD_RST_PORT  GPIOB
#define LCD_RST_PIN   GPIO_PIN_15

typedef struct
{
    GPIO_TypeDef *port;
    uint16_t      pin;
} LcdPin_t;

static const LcdPin_t s_fsmc_pins[] =
{
    { GPIOD, GPIO_PIN_0  },  /* D2  */
    { GPIOD, GPIO_PIN_1  },  /* D3  */
    { GPIOD, GPIO_PIN_4  },  /* RD  (NOE)  */
    { GPIOD, GPIO_PIN_5  },  /* WR  (NWE)  */
    { GPIOD, GPIO_PIN_8  },  /* D13 */
    { GPIOD, GPIO_PIN_9  },  /* D14 */
    { GPIOD, GPIO_PIN_10 },  /* D15 */
    { GPIOD, GPIO_PIN_14 },  /* D0  */
    { GPIOD, GPIO_PIN_15 },  /* D1  */
    { GPIOE, GPIO_PIN_7  },  /* D4  */
    { GPIOE, GPIO_PIN_8  },  /* D5  */
    { GPIOE, GPIO_PIN_9  },  /* D6  */
    { GPIOE, GPIO_PIN_10 },  /* D7  */
    { GPIOE, GPIO_PIN_11 },  /* D8  */
    { GPIOE, GPIO_PIN_12 },  /* D9  */
    { GPIOE, GPIO_PIN_13 },  /* D10 */
    { GPIOE, GPIO_PIN_14 },  /* D11 */
    { GPIOE, GPIO_PIN_15 },  /* D12 */
    { GPIOF, GPIO_PIN_12 },  /* RS  (A6)   */
    { GPIOG, GPIO_PIN_12 },  /* CS  (NE4)  */
};

/* ---------------- 底层操作 ---------------- */

static void LCD_HardReset(void)
{
    HAL_GPIO_WritePin(LCD_RST_PORT, LCD_RST_PIN, GPIO_PIN_SET);
    HAL_Delay(10U);
    HAL_GPIO_WritePin(LCD_RST_PORT, LCD_RST_PIN, GPIO_PIN_RESET);
    HAL_Delay(50U);
    HAL_GPIO_WritePin(LCD_RST_PORT, LCD_RST_PIN, GPIO_PIN_SET);
    HAL_Delay(50U);
}

static inline void LCD_WriteCmd(uint16_t c)  { *s_cmd  = c; }
static inline void LCD_WriteData(uint16_t d) { *s_data = d; }
static inline uint16_t LCD_ReadData(void)    { return *s_data; }

static void LCD_WriteReg(uint16_t cmd, const uint8_t *para, uint8_t len)
{
    LCD_WriteCmd(cmd);
    while (len--)
    {
        LCD_WriteData((uint16_t)(*para++));
    }
}

static void LCD_WriteReg1(uint16_t cmd, uint16_t v)
{
    LCD_WriteCmd(cmd);
    LCD_WriteData(v);
}

/* ---------------- GPIO / FSMC 初始化 ---------------- */

static void LCD_GpioInit(void)
{
    GPIO_InitTypeDef io;
    uint32_t i;

    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_GPIOE_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();
    __HAL_RCC_GPIOG_CLK_ENABLE();

    /* RESET = PB15：推挽输出，默认高 */
    io.Pin   = LCD_RST_PIN;
    io.Mode  = GPIO_MODE_OUTPUT_PP;
    io.Pull  = GPIO_PULLUP;
    io.Speed = GPIO_SPEED_FREQ_MEDIUM;
    HAL_GPIO_Init(LCD_RST_PORT, &io);
    HAL_GPIO_WritePin(LCD_RST_PORT, LCD_RST_PIN, GPIO_PIN_SET);

    /* FSMC 引脚：AF12、极高速度（与参考工程一致） */
    io.Mode      = GPIO_MODE_AF_PP;
    io.Pull      = GPIO_PULLUP;
    io.Speed     = GPIO_SPEED_FREQ_VERY_HIGH;
    io.Alternate = GPIO_AF12_FSMC;
    for (i = 0U; i < (sizeof(s_fsmc_pins) / sizeof(s_fsmc_pins[0])); i++)
    {
        io.Pin = s_fsmc_pins[i].pin;
        HAL_GPIO_Init(s_fsmc_pins[i].port, &io);
    }
}

static void LCD_FsmcInit(void)
{
    __HAL_RCC_FSMC_CLK_ENABLE();

    /*
     * NE4（BTCR[6]/[7]，BWTR[6]），与参考工程时序一致：
     *   读：ADDSET=15, DATAST=60, BUSTURN=0, Mode A
     *   写：ADDSET=3,  DATAST=2,  BUSTURN=0, Mode A（emWin 验证值）
     */
    FSMC_Bank1->BTCR[6] = FSMC_BCR4_MBKEN      /* bit0 使能            */
                        | FSMC_BCR4_MWID_0     /* bit4 MWID=01 16 位   */
                        | FSMC_BCR4_WREN       /* bit12 写允许         */
                        | FSMC_BCR4_EXTMOD;    /* bit14 用 BWTR 写时序 */
    FSMC_Bank1->BTCR[7]  = (15U << 0) | (60U << 8);
    FSMC_Bank1E->BWTR[6] = (3U << 0)  | (2U << 8);
}

/* ---------------- ID 实证（读不通不阻塞初始化） ---------------- */

static uint16_t LCD_ReadID(void)
{
    uint16_t d3[4], d04[3];
    uint8_t i;

    LCD_HardReset();

    LCD_WriteCmd(0xD3U);
    for (i = 0U; i < 4U; i++) { d3[i] = LCD_ReadData(); }

    LCD_WriteCmd(0x04U);
    for (i = 0U; i < 3U; i++) { d04[i] = LCD_ReadData(); }

    BSP_UART_Printf("[LCD] D3: %04X %04X %04X %04X / 04: %04X %04X %04X\r\n",
                    (unsigned)d3[0], (unsigned)d3[1], (unsigned)d3[2], (unsigned)d3[3],
                    (unsigned)d04[0], (unsigned)d04[1], (unsigned)d04[2]);

    if ((d3[1] == 0x00U) && (d3[2] == 0x93U) && (d3[3] == 0x41U)) { return 0x9341U; }
    return 0U;
}

/* ---------------- ILI9341 初始化（与参考工程同序列） ---------------- */

static void LCD_Ili9341Init(void)
{
    static const uint8_t p_cf[] = { 0x00U, 0xC1U, 0x30U };
    static const uint8_t p_ed[] = { 0x64U, 0x03U, 0x12U, 0x81U };
    static const uint8_t p_e8[] = { 0x85U, 0x10U, 0x7AU };
    static const uint8_t p_cb[] = { 0x39U, 0x2CU, 0x00U, 0x34U, 0x02U };
    static const uint8_t p_ea[] = { 0x00U, 0x00U };
    static const uint8_t gam_p[] = { 0x0FU, 0x2AU, 0x28U, 0x08U, 0x0EU, 0x08U, 0x54U, 0xA9U,
                                     0x43U, 0x0AU, 0x0FU, 0x00U, 0x00U, 0x00U, 0x00U };
    static const uint8_t gam_n[] = { 0x00U, 0x15U, 0x17U, 0x07U, 0x11U, 0x06U, 0x2BU, 0x56U,
                                     0x3CU, 0x05U, 0x10U, 0x0FU, 0x3FU, 0x3FU, 0x0FU };

    LCD_WriteReg(0xCFU, p_cf,   sizeof(p_cf));
    LCD_WriteReg(0xEDU, p_ed,   sizeof(p_ed));
    LCD_WriteReg(0xE8U, p_e8,   sizeof(p_e8));
    LCD_WriteReg(0xCBU, p_cb,   sizeof(p_cb));
    LCD_WriteReg(0xF7U, NULL,   0U); LCD_WriteData(0x20U);
    LCD_WriteReg(0xEAU, p_ea,   sizeof(p_ea));
    LCD_WriteReg1(0xC0U, 0x1BU);            /* Power control VRH */
    LCD_WriteReg1(0xC1U, 0x01U);            /* Power control */
    LCD_WriteReg1(0xC5U, 0x30U); LCD_WriteData(0x30U);  /* VCM */
    LCD_WriteReg1(0xC7U, 0xB7U);            /* VCM2 */
    LCD_WriteReg1(0x36U, 0x08U);            /* MADCTL：竖屏（模块竖装） */
    LCD_WriteReg1(0x3AU, 0x55U);            /* 16 位/像素 */
    LCD_WriteReg1(0xB1U, 0x00U); LCD_WriteData(0x1AU);
    LCD_WriteReg1(0xB6U, 0x0AU); LCD_WriteData(0xA2U);
    LCD_WriteReg1(0xF2U, 0x00U);            /* 3Gamma off */
    LCD_WriteReg1(0x26U, 0x01U);            /* Gamma set */
    LCD_WriteReg(0xE0U, gam_p,  sizeof(gam_p));
    LCD_WriteReg(0xE1U, gam_n,  sizeof(gam_n));
    LCD_WriteReg1(0x2BU, 0x00U); LCD_WriteData(0x00U); LCD_WriteData(0x01U); LCD_WriteData(0x3FU);
    LCD_WriteReg1(0x2AU, 0x00U); LCD_WriteData(0x00U); LCD_WriteData(0x00U); LCD_WriteData(0xEFU);

    LCD_WriteCmd(0x11U);                    /* Sleep Out */
    HAL_Delay(120U);
    LCD_WriteCmd(0x29U);                    /* Display ON */
}

/* ---------------- 绘图 ---------------- */

static void LCD_SetWindow(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    uint16_t ex = (uint16_t)(x + w - 1U);
    uint16_t ey = (uint16_t)(y + h - 1U);

    LCD_WriteCmd(0x2AU);
    LCD_WriteData((uint16_t)(x >> 8)); LCD_WriteData(x);
    LCD_WriteData((uint16_t)(ex >> 8)); LCD_WriteData(ex);
    LCD_WriteCmd(0x2BU);
    LCD_WriteData((uint16_t)(y >> 8)); LCD_WriteData(y);
    LCD_WriteData((uint16_t)(ey >> 8)); LCD_WriteData(ey);
    LCD_WriteCmd(0x2CU);
}

void BSP_LCD_Fill(uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint16_t color)
{
    uint32_t cnt;
    if ((x >= BSP_LCD_W) || (y >= BSP_LCD_H)) { return; }
    if ((x + w) > BSP_LCD_W) { w = (uint16_t)(BSP_LCD_W - x); }
    if ((y + h) > BSP_LCD_H) { h = (uint16_t)(BSP_LCD_H - y); }

    LCD_SetWindow(x, y, w, h);
    for (cnt = (uint32_t)w * h; cnt != 0U; cnt--)
    {
        LCD_WriteData(color);
    }
}

/* 区域块写：把 RGB565 缓冲区按行写入指定矩形（LVGL flush 用），
 * 调用方保证 buf 长度 >= (x2-x1+1)*(y2-y1+1)，坐标按行优先排列 */
void BSP_LCD_ColorFill(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2,
                       const uint16_t *buf)
{
    uint32_t cnt;
    if ((x1 >= BSP_LCD_W) || (y1 >= BSP_LCD_H)) { return; }
    if (x2 >= BSP_LCD_W) { x2 = (uint16_t)(BSP_LCD_W - 1U); }
    if (y2 >= BSP_LCD_H) { y2 = (uint16_t)(BSP_LCD_H - 1U); }

    LCD_SetWindow(x1, y1, (uint16_t)(x2 - x1 + 1U), (uint16_t)(y2 - y1 + 1U));
    for (cnt = (uint32_t)(x2 - x1 + 1U) * (uint32_t)(y2 - y1 + 1U); cnt != 0U; cnt--)
    {
        LCD_WriteData(*buf++);
    }
}

void BSP_LCD_Clear(uint16_t color)
{
    BSP_LCD_Fill(0U, 0U, BSP_LCD_W, BSP_LCD_H, color);
}

void BSP_LCD_DrawPixel(uint16_t x, uint16_t y, uint16_t color)
{
    if ((x >= BSP_LCD_W) || (y >= BSP_LCD_H)) { return; }
    LCD_SetWindow(x, y, 1U, 1U);
    LCD_WriteData(color);
}

/* ---------------- 5x7 ASCII 字库（子集，列点阵，bit0=顶行） ---------------- */

static const uint8_t s_font[][5] =
{
    { 0x00U,0x00U,0x00U,0x00U,0x00U },  /* ' ' */
    { 0x00U,0x00U,0x5FU,0x00U,0x00U },  /* '!' */
    { 0x08U,0x14U,0x22U,0x41U,0x00U },  /* '(' */
    { 0x00U,0x41U,0x22U,0x14U,0x08U },  /* ')' */
    { 0x08U,0x08U,0x3EU,0x08U,0x08U },  /* '+' */
    { 0x00U,0x50U,0x30U,0x00U,0x00U },  /* ',' */
    { 0x08U,0x08U,0x08U,0x08U,0x08U },  /* '-' */
    { 0x00U,0x60U,0x60U,0x00U,0x00U },  /* '.' */
    { 0x20U,0x10U,0x08U,0x04U,0x02U },  /* '/' */
    { 0x3EU,0x51U,0x49U,0x45U,0x3EU },  /* '0' */
    { 0x00U,0x42U,0x7FU,0x40U,0x00U },  /* '1' */
    { 0x42U,0x61U,0x51U,0x49U,0x46U },  /* '2' */
    { 0x21U,0x41U,0x45U,0x4BU,0x31U },  /* '3' */
    { 0x18U,0x14U,0x12U,0x7FU,0x10U },  /* '4' */
    { 0x27U,0x45U,0x45U,0x45U,0x39U },  /* '5' */
    { 0x3CU,0x4AU,0x49U,0x49U,0x30U },  /* '6' */
    { 0x01U,0x71U,0x09U,0x05U,0x03U },  /* '7' */
    { 0x36U,0x49U,0x49U,0x49U,0x36U },  /* '8' */
    { 0x06U,0x49U,0x49U,0x29U,0x1EU },  /* '9' */
    { 0x00U,0x36U,0x36U,0x00U,0x00U },  /* ':' */
    { 0x00U,0x3EU,0x00U,0x3EU,0x00U },  /* '=' */
    { 0x02U,0x01U,0x51U,0x09U,0x06U },  /* '?' */
    { 0x7CU,0x12U,0x11U,0x12U,0x7CU },  /* 'A' */
    { 0x7FU,0x49U,0x49U,0x49U,0x36U },  /* 'B' */
    { 0x3EU,0x41U,0x41U,0x41U,0x22U },  /* 'C' */
    { 0x7FU,0x41U,0x41U,0x22U,0x1CU },  /* 'D' */
    { 0x7FU,0x49U,0x49U,0x49U,0x41U },  /* 'E' */
    { 0x7FU,0x09U,0x09U,0x01U,0x01U },  /* 'F' */
    { 0x3EU,0x41U,0x41U,0x51U,0x32U },  /* 'G' */
    { 0x7FU,0x08U,0x08U,0x08U,0x7FU },  /* 'H' */
    { 0x00U,0x41U,0x7FU,0x41U,0x00U },  /* 'I' */
    { 0x20U,0x40U,0x41U,0x3FU,0x04U },  /* 'J' */
    { 0x7FU,0x08U,0x14U,0x22U,0x41U },  /* 'K' */
    { 0x7FU,0x40U,0x40U,0x40U,0x40U },  /* 'L' */
    { 0x7FU,0x02U,0x04U,0x02U,0x7FU },  /* 'M' */
    { 0x7FU,0x04U,0x08U,0x10U,0x7FU },  /* 'N' */
    { 0x3EU,0x41U,0x41U,0x41U,0x3EU },  /* 'O' */
    { 0x7FU,0x09U,0x09U,0x09U,0x06U },  /* 'P' */
    { 0x3EU,0x41U,0x51U,0x21U,0x5EU },  /* 'Q' */
    { 0x7FU,0x09U,0x19U,0x29U,0x46U },  /* 'R' */
    { 0x46U,0x49U,0x49U,0x49U,0x31U },  /* 'S' */
    { 0x01U,0x01U,0x7FU,0x01U,0x01U },  /* 'T' */
    { 0x3FU,0x40U,0x40U,0x40U,0x3FU },  /* 'U' */
    { 0x1FU,0x20U,0x40U,0x20U,0x1FU },  /* 'V' */
    { 0x7FU,0x20U,0x18U,0x20U,0x7FU },  /* 'W' */
    { 0x63U,0x14U,0x08U,0x14U,0x63U },  /* 'X' */
    { 0x03U,0x04U,0x78U,0x04U,0x03U },  /* 'Y' */
    { 0x61U,0x59U,0x49U,0x4DU,0x43U },  /* 'Z' */
};

static const uint8_t *LCD_FontGet(char c)
{
    static const char tbl[] = " !()+,-./0123456789:=?ABCDEFGHIJKLMNOPQRSTUVWXYZ";
    const char *p = strchr(tbl, c);
    if (p == NULL)
    {
        return NULL;
    }
    return s_font[(uint8_t)(p - tbl)];
}

void BSP_LCD_ShowString(uint16_t x, uint16_t y, const char *s,
                        uint16_t fg, uint16_t bg, uint8_t scale)
{
    uint16_t cx = x;
    if (scale == 0U) { scale = 1U; }

    while (*s != '\0')
    {
        const uint8_t *g = LCD_FontGet(*s);
        uint8_t col, row;
        if (g == NULL)
        {
            g = s_font[0];      /* 空格 */
        }
        for (col = 0U; col < 6U; col++)
        {
            uint8_t m = (col < 5U) ? g[col] : 0U;
            for (row = 0U; row < 7U; row++)
            {
                uint16_t px = (uint16_t)((m >> row) & 0x01U) ? fg : bg;
                if (scale == 1U)
                {
                    BSP_LCD_DrawPixel((uint16_t)(cx + col), (uint16_t)(y + row), px);
                }
                else
                {
                    BSP_LCD_Fill((uint16_t)(cx + col * scale), (uint16_t)(y + row * scale),
                                 scale, scale, px);
                }
            }
        }
        cx = (uint16_t)(cx + 6U * scale);
        s++;
    }
}

/* ---------------- 对外初始化 ---------------- */

uint16_t BSP_LCD_Init(void)
{
    uint16_t id;

    LCD_GpioInit();
    LCD_FsmcInit();

    /* 读 ID 仅作实证，读不通也照常初始化（参考工程同样强制按 9341 处理） */
    id = LCD_ReadID();
    if (id == 0U)
    {
        BSP_UART_Printf("[LCD] ID read failed, force ILI9341 path\r\n");
    }

    LCD_Ili9341Init();

    /* 自检画面：三原色条 + 黑底白字 */
    BSP_LCD_Clear(BSP_LCD_COLOR_RED);       /* 参考工程同款：全屏红，先证写通路 */
    BSP_LCD_Fill(0U, 0U,   BSP_LCD_W, 10U, BSP_LCD_COLOR_RED);
    BSP_LCD_Fill(0U, 10U,  BSP_LCD_W, 10U, BSP_LCD_COLOR_GREEN);
    BSP_LCD_Fill(0U, 20U,  BSP_LCD_W, 10U, BSP_LCD_COLOR_BLUE);
    BSP_LCD_ShowString(20U, 60U,  "BODYCTRL LCD", BSP_LCD_COLOR_WHITE, BSP_LCD_COLOR_BLACK, 2U);

    {
        char buf[24];
        (void)snprintf(buf, sizeof(buf), "ID:%04X", (unsigned)id);
        BSP_LCD_ShowString(20U, 100U, buf, BSP_LCD_COLOR_YELLOW, BSP_LCD_COLOR_BLACK, 2U);
    }

    BSP_UART_Printf("[LCD] init done, selftest picture drawn\r\n");
    return id;
}
