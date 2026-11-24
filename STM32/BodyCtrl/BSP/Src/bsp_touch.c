/**
  ******************************************************************************
  * @file    bsp_touch.c
  * @brief   板级触摸驱动（TP2807/XPT2046 类电阻屏，GPIO 模拟 SPI）
  *
  * 移植自参考工程 E:\code\20260707_PORTRAIT_LCD_TOUCH_TEST（同板已验证）：
  *   - 写字节：MOSI 逐位 + SCK 上升沿锁存
  *   - 读 ADC：命令后 1 时钟清 BUSY，16 时钟下降沿移位读，高 12 位有效
  *   - 滤波：READ_TIMES=40 排序去头尾取平均；TP_Read_XY2 双读误差<=50 才有效
  *   - PEN(PB1) 低电平表示按下；DWT 提供微秒延时
  *   - 标定系数已实测写死（2026-11-18 五点拟合）；松开时浮空读数 ~(500,400) 勿用作标定
  ******************************************************************************
  */
#include "bsp_touch.h"
#include "bsp_lcd.h"
#include "bsp_uart.h"

/* ---------------- 引脚 ---------------- */
#define TP_PEN_PORT   GPIOB
#define TP_PEN_PIN    GPIO_PIN_1
#define TP_MISO_PORT  GPIOB
#define TP_MISO_PIN   GPIO_PIN_2
#define TP_MOSI_PORT  GPIOF
#define TP_MOSI_PIN   GPIO_PIN_11
#define TP_SCK_PORT   GPIOB
#define TP_SCK_PIN    GPIO_PIN_0
#define TP_CS_PORT    GPIOC
#define TP_CS_PIN     GPIO_PIN_13

#define TP_PRES_DOWN  0x80U    /* sta b15：按下 */

/* ---------------- 状态 ---------------- */
static uint16_t s_x = 0xFFFFU, s_y = 0xFFFFU;       /* LCD 映射坐标 */
static uint16_t s_rawx = 0U, s_rawy = 0U;           /* 原始 ADC */
static uint16_t s_sta = 0U;
/* 默认标定系数：2026-11-18 TPDIAG 五点实测最小二乘拟合，残差 ≤5px
 * （左上(504,393)/(400,411)、中心(1915,1860)、右下(3497,3385)/(3610,3400)）
 * 注意：松开时膜片浮空读数 ~(500,400)，与左上角正常读数相近，勿以浮空值做标定 */
static float    s_xfac = 0.0644f;
static float    s_yfac = 0.0936f;
static int16_t  s_xoff = -8;
static int16_t  s_yoff = -17;

/* ---------------- DWT 微秒延时（参考工程同款） ---------------- */

static void TP_DWT_Init(void)
{
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0U;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

static void TP_DelayUs(uint32_t us)
{
    uint32_t start = DWT->CYCCNT;
    uint32_t ticks = (SystemCoreClock / 1000000U) * us;
    while ((uint32_t)(DWT->CYCCNT - start) < ticks)
    {
        __NOP();
    }
}

/* ---------------- 私有操作 ---------------- */

static void TP_WriteByte(uint8_t num)
{
    uint8_t count;
    for (count = 0U; count < 8U; count++)
    {
        HAL_GPIO_WritePin(TP_MOSI_PORT, TP_MOSI_PIN,
                          (num & 0x80U) ? GPIO_PIN_SET : GPIO_PIN_RESET);
        num <<= 1;
        HAL_GPIO_WritePin(TP_SCK_PORT, TP_SCK_PIN, GPIO_PIN_RESET);
        TP_DelayUs(1U);
        HAL_GPIO_WritePin(TP_SCK_PORT, TP_SCK_PIN, GPIO_PIN_SET);   /* 上升沿有效 */
    }
}

static uint16_t TP_ReadAD(uint8_t cmd)
{
    uint8_t count;
    uint16_t val = 0U;

    HAL_GPIO_WritePin(TP_SCK_PORT,  TP_SCK_PIN,  GPIO_PIN_RESET);
    HAL_GPIO_WritePin(TP_MOSI_PORT, TP_MOSI_PIN, GPIO_PIN_RESET);
    HAL_GPIO_WritePin(TP_CS_PORT,   TP_CS_PIN,   GPIO_PIN_RESET);

    TP_WriteByte(cmd);
    TP_DelayUs(6U);                                  /* 转换时间最长 6us */

    HAL_GPIO_WritePin(TP_SCK_PORT, TP_SCK_PIN, GPIO_PIN_RESET);
    TP_DelayUs(1U);
    HAL_GPIO_WritePin(TP_SCK_PORT, TP_SCK_PIN, GPIO_PIN_SET);   /* 第 1 时钟清 BUSY */
    TP_DelayUs(1U);
    HAL_GPIO_WritePin(TP_SCK_PORT, TP_SCK_PIN, GPIO_PIN_RESET);

    for (count = 0U; count < 16U; count++)
    {
        val <<= 1;
        HAL_GPIO_WritePin(TP_SCK_PORT, TP_SCK_PIN, GPIO_PIN_RESET);  /* 下降沿有效 */
        TP_DelayUs(1U);
        HAL_GPIO_WritePin(TP_SCK_PORT, TP_SCK_PIN, GPIO_PIN_SET);
        if (HAL_GPIO_ReadPin(TP_MISO_PORT, TP_MISO_PIN) != GPIO_PIN_RESET)
        {
            val++;
        }
    }
    val >>= 4U;                                      /* 高 12 位有效 */
    HAL_GPIO_WritePin(TP_CS_PORT, TP_CS_PIN, GPIO_PIN_SET);
    return val;
}

#define TP_READ_TIMES  40U
#define TP_LOST_VAL    1U

static uint16_t TP_ReadXOY(uint8_t xy)
{
    uint16_t i, j, temp;
    uint16_t buf[TP_READ_TIMES];
    uint32_t sum = 0U;

    for (i = 0U; i < TP_READ_TIMES; i++)
    {
        buf[i] = TP_ReadAD(xy);
    }
    for (i = 0U; i < TP_READ_TIMES - 1U; i++)        /* 冒泡排序 */
    {
        for (j = (uint16_t)(i + 1U); j < TP_READ_TIMES; j++)
        {
            if (buf[i] > buf[j])
            {
                temp = buf[i]; buf[i] = buf[j]; buf[j] = temp;
            }
        }
    }
    for (i = TP_LOST_VAL; i < TP_READ_TIMES - TP_LOST_VAL; i++)
    {
        sum += buf[i];
    }
    return (uint16_t)(sum / (TP_READ_TIMES - 2U * TP_LOST_VAL));
}

#define TP_ERR_RANGE  50U

static uint8_t TP_ReadXY2(uint16_t *x, uint16_t *y)
{
    uint16_t x1, y1, x2, y2;

    x1 = TP_ReadXOY(TP_CMD_RDX);
    y1 = TP_ReadXOY(TP_CMD_RDY);
    x2 = TP_ReadXOY(TP_CMD_RDX);
    y2 = TP_ReadXOY(TP_CMD_RDY);

    if ((((x2 <= x1) && (x1 < (uint16_t)(x2 + TP_ERR_RANGE))) ||
         ((x1 <= x2) && (x2 < (uint16_t)(x1 + TP_ERR_RANGE)))) &&
        (((y2 <= y1) && (y1 < (uint16_t)(y2 + TP_ERR_RANGE))) ||
         ((y1 <= y2) && (y2 < (uint16_t)(y1 + TP_ERR_RANGE)))))
    {
        *x = (uint16_t)((x1 + x2) / 2U);
        *y = (uint16_t)((y1 + y2) / 2U);
        return 1U;
    }
    return 0U;
}

static void TP_GpioInit(void)
{
    GPIO_InitTypeDef io;

    __HAL_RCC_GPIOB_CLK_ENABLE();
    __HAL_RCC_GPIOC_CLK_ENABLE();
    __HAL_RCC_GPIOF_CLK_ENABLE();

    io.Speed = GPIO_SPEED_FREQ_VERY_HIGH;

    io.Pin   = TP_PEN_PIN | TP_MISO_PIN;             /* PB1/PB2 输入上拉 */
    io.Mode  = GPIO_MODE_INPUT;
    io.Pull  = GPIO_PULLUP;
    HAL_GPIO_Init(GPIOB, &io);

    io.Pin   = TP_SCK_PIN;                           /* PB0 输出 */
    io.Mode  = GPIO_MODE_OUTPUT_PP;
    io.Pull  = GPIO_NOPULL;
    HAL_GPIO_Init(TP_SCK_PORT, &io);

    io.Pin   = TP_CS_PIN;                            /* PC13 输出 */
    HAL_GPIO_Init(TP_CS_PORT, &io);

    io.Pin   = TP_MOSI_PIN;                          /* PF11 输出 */
    HAL_GPIO_Init(TP_MOSI_PORT, &io);

    HAL_GPIO_WritePin(TP_CS_PORT,   TP_CS_PIN,   GPIO_PIN_SET);
    HAL_GPIO_WritePin(TP_SCK_PORT,  TP_SCK_PIN,  GPIO_PIN_SET);
    HAL_GPIO_WritePin(TP_MOSI_PORT, TP_MOSI_PIN, GPIO_PIN_SET);
}

/* ---------------- 对外接口 ---------------- */

uint8_t BSP_Touch_Init(void)
{
    uint16_t x, y;

    TP_DWT_Init();
    TP_GpioInit();
    (void)TP_ReadXY2(&x, &y);                        /* 预热 */

    return (uint8_t)HAL_GPIO_ReadPin(TP_PEN_PORT, TP_PEN_PIN);
}

uint8_t BSP_Touch_Scan(uint8_t tp)
{
    if (HAL_GPIO_ReadPin(TP_PEN_PORT, TP_PEN_PIN) == GPIO_PIN_RESET)   /* 按下 */
    {
        if (tp != 0U)
        {
            (void)TP_ReadXY2(&s_rawx, &s_rawy);
        }
        else if (TP_ReadXY2(&s_rawx, &s_rawy) != 0U)
        {
            s_x = (uint16_t)((float)s_rawx * s_xfac) + (uint16_t)s_xoff;
            s_y = (uint16_t)((float)s_rawy * s_yfac) + (uint16_t)s_yoff;
        }

        if ((s_sta & TP_PRES_DOWN) == 0U)
        {
            s_sta = TP_PRES_DOWN;
        }
    }
    else
    {
        s_sta &= (uint16_t)~TP_PRES_DOWN;
    }
    return (s_sta & TP_PRES_DOWN) ? 1U : 0U;
}

uint8_t BSP_Touch_IsPressed(void)   { return (s_sta & TP_PRES_DOWN) ? 1U : 0U; }
uint16_t BSP_Touch_GetX(void)       { return s_x; }
uint16_t BSP_Touch_GetY(void)       { return s_y; }
uint16_t BSP_Touch_GetRawX(void)    { return s_rawx; }
uint16_t BSP_Touch_GetRawY(void)    { return s_rawy; }

void BSP_Touch_SetCalib(float xfac, float yfac, int16_t xoff, int16_t yoff)
{
    s_xfac = xfac;  s_yfac = yfac;
    s_xoff = xoff;  s_yoff = yoff;
}

/* ---------------- 两点标定 ---------------- */

static uint8_t TP_WaitPen(uint8_t level, uint32_t timeout_ms)
{
    uint32_t t = 0U;
    while (t < timeout_ms)
    {
        if (HAL_GPIO_ReadPin(TP_PEN_PORT, TP_PEN_PIN) ==
            ((level == 0U) ? GPIO_PIN_RESET : GPIO_PIN_SET))
        {
            return 1U;
        }
        TP_DelayUs(1000U);
        t++;
    }
    return 0U;
}

static void TP_DrawCross(uint16_t x, uint16_t y, uint16_t color)
{
    BSP_LCD_Fill((uint16_t)(x - 12U), y,     25U, 2U, color);   /* 横线 */
    BSP_LCD_Fill(x, (uint16_t)(y - 12U),     2U, 25U, color);   /* 竖线 */
}

uint8_t BSP_Touch_Calibrate2P(void)
{
    /* 两个标定点避开屏幕边缘（电阻屏边缘 ADC 非线性） */
    static const uint16_t lx[2] = { 20U,  220U };
    static const uint16_t ly[2] = { 20U,  300U };
    uint16_t rx[2], ry[2];
    float xfac, yfac;
    int32_t dx, dy;
    uint8_t i;

    for (i = 0U; i < 2U; i++)
    {
        (void)TP_WaitPen(1U, 3000U);                 /* 等待松开 */

        TP_DrawCross(lx[i], ly[i], BSP_LCD_COLOR_YELLOW);

        if (TP_WaitPen(0U, 30000U) == 0U)            /* 30s 未按则失败 */
        {
            TP_DrawCross(lx[i], ly[i], BSP_LCD_COLOR_RED);
            return 0U;
        }
        TP_DelayUs(50000U);                          /* 按稳再读 */

        rx[i] = TP_ReadXOY(TP_CMD_RDX);
        ry[i] = TP_ReadXOY(TP_CMD_RDY);

        TP_DrawCross(lx[i], ly[i], BSP_LCD_COLOR_BLACK);  /* 擦除 */
    }

    dx = (int32_t)rx[1] - (int32_t)rx[0];
    dy = (int32_t)ry[1] - (int32_t)ry[0];
    if ((dx == 0) || (dy == 0))
    {
        return 0U;
    }

    xfac = (float)((int32_t)lx[1] - (int32_t)lx[0]) / (float)dx;
    yfac = (float)((int32_t)ly[1] - (int32_t)ly[0]) / (float)dy;

    s_xfac = xfac;
    s_yfac = yfac;
    s_xoff = (int16_t)((float)lx[0] - (xfac * (float)rx[0]));
    s_yoff = (int16_t)((float)ly[0] - (yfac * (float)ry[0]));

    BSP_UART_Printf("[TP] CAL raw=(%u,%u)-(%u,%u) xfac=%.5f xoff=%d yfac=%.5f yoff=%d\r\n",
                    (unsigned)rx[0], (unsigned)ry[0], (unsigned)rx[1], (unsigned)ry[1],
                    (double)s_xfac, (int)s_xoff, (double)s_yfac, (int)s_yoff);
    return 1U;
}

/* ---------------- 原始读数诊断（临时） ----------------
 * 屏上画 5 个编号十字标记，按住任意位置每 150ms 打印原始 ADC。
 * 用途：区分"读数不随位置变化"（硬件/时序问题）与"位置正常"（标定流程问题）。
 * 完成 6 次按下-松开后返回。 */
void BSP_Touch_Diag(void)
{
    static const uint16_t px[5] = { 20U, 120U, 220U, 20U, 220U };
    static const uint16_t py[5] = { 20U, 160U, 300U, 300U, 20U };
    char label[2];
    uint8_t i, cycles = 0U, was_down = 0U;
    uint16_t rx, ry;
    uint32_t samples = 0U;

    BSP_LCD_Clear(BSP_LCD_COLOR_BLACK);
    for (i = 0U; i < 5U; i++)
    {
        TP_DrawCross(px[i], py[i], BSP_LCD_COLOR_YELLOW);
        label[0] = (char)('1' + i);
        label[1] = '\0';
        BSP_LCD_ShowString((uint16_t)(px[i] + 8U), py[i], label,
                           BSP_LCD_COLOR_WHITE, BSP_LCD_COLOR_BLACK, 1U);
    }

    BSP_UART_Printf("[TPDIAG] start: at each of 5 markers press & HOLD ~1s then release\r\n");

    while (cycles < 6U)
    {
        if (HAL_GPIO_ReadPin(TP_PEN_PORT, TP_PEN_PIN) == GPIO_PIN_RESET)
        {
            rx = TP_ReadXOY(TP_CMD_RDX);
            ry = TP_ReadXOY(TP_CMD_RDY);
            BSP_UART_Printf("[TPDIAG] raw=%4u,%4u pen=0\r\n",
                            (unsigned)rx, (unsigned)ry);
            was_down = 1U;
            samples++;
            TP_DelayUs(150000U);
        }
        else
        {
            if (was_down != 0U)
            {
                BSP_UART_Printf("[TPDIAG] release, samples=%u\r\n", (unsigned)samples);
                was_down = 0U;
                samples = 0U;
                cycles++;
            }
            TP_DelayUs(2000U);
        }
    }
    BSP_UART_Printf("[TPDIAG] done (6 cycles)\r\n");
}
