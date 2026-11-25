/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * File Name          : freertos.c
  * Description        : Code for freertos applications
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2026 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "FreeRTOS.h"
#include "task.h"
#include "main.h"
#include "cmsis_os.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */
#include "bsp_led.h"
#include "bsp_key.h"
#include "bsp_uart.h"
#include "bsp_lcd.h"
#include "bsp_touch.h"
#include "lvgl.h"
#include "lv_port_disp.h"
#include "lv_port_indev.h"
#include "ui_main.h"
#include "vehicle_sm.h"
#include "can_app.h"
#include "ota_task.h"
#include "bsp_w25q128.h"
#include "health.h"
/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/
/* USER CODE BEGIN Variables */
/* BSP 就绪标志：LCD/触摸初始化完成后置 1，UI 任务轮询等待（避免渲染早于驱动就绪） */
static volatile uint8_t s_bsp_ready = 0U;
/* USER CODE END Variables */
/* Definitions for defaultTask */
osThreadId_t defaultTaskHandle;
const osThreadAttr_t defaultTask_attributes = {
  .name = "defaultTask",
  .stack_size = 128 * 4,
  .priority = (osPriority_t) osPriorityNormal,
};

/* USER CODE BEGIN Variables_UITask */
/* Definitions for uiTask (LVGL) */
osThreadId_t uiTaskHandle;
const osThreadAttr_t uiTask_attributes = {
  .name = "uiTask",
  .stack_size = 8192,                                   /* LVGL 8.4 常规页面 8KB 栈 */
  .priority = (osPriority_t) osPriorityNormal,
};

void StartUiTask(void *argument);
/* USER CODE END Variables_UITask */

/* USER CODE BEGIN Variables_BodyTask */
/* Definitions for bodyTask（车身状态机）：请求队列裁决 + 转向灯非阻塞闪烁 */
osThreadId_t bodyTaskHandle;
const osThreadAttr_t bodyTask_attributes = {
  .name = "bodyTask",
  .stack_size = 2048,
  .priority = (osPriority_t) osPriorityNormal,
};

void StartBodyTask(void *argument);
/* USER CODE END Variables_BodyTask */

/* USER CODE BEGIN Variables_CanTask */
/* Definitions for canTask（CAN 应用层）：RX 队列消费 + 0x180 周期状态报文 */
osThreadId_t canTaskHandle;
const osThreadAttr_t canTask_attributes = {
  .name = "canTask",
  .stack_size = 2048,
  .priority = (osPriority_t) osPriorityNormal,
};

void StartCanTask(void *argument);
/* USER CODE END Variables_CanTask */

/* USER CODE BEGIN Variables_OtaTask */
/* Definitions for otaTask（CAN OTA 接收）：RX 转发帧消费 + W25Q 暂存/元数据 */
osThreadId_t otaTaskHandle;
const osThreadAttr_t otaTask_attributes = {
  .name = "otaTask",
  .stack_size = 2048,
  .priority = (osPriority_t) osPriorityNormal,
};

void StartOtaTask(void *argument);
/* USER CODE END Variables_OtaTask */

/* USER CODE BEGIN Variables_HealthTask */
/* Definitions for healthTask（健康监控 + IWDG 喂狗裁决）：高优先级保证在
 * 卡死/抢占场景下仍能运行；标志不全时不喂，看门狗约 3s 复位兜底 */
osThreadId_t healthTaskHandle;
const osThreadAttr_t healthTask_attributes = {
  .name = "healthTask",
  .stack_size = 1024,
  .priority = (osPriority_t) osPriorityHigh,
};

void StartHealthTask(void *argument);
/* USER CODE END Variables_HealthTask */

/* Private function prototypes -----------------------------------------------*/
/* USER CODE BEGIN FunctionPrototypes */

/* USER CODE END FunctionPrototypes */

void StartDefaultTask(void *argument);

void MX_FREERTOS_Init(void); /* (MISRA C 2004 rule 8.1) */

/**
  * @brief  FreeRTOS initialization
  * @param  None
  * @retval None
  */
void MX_FREERTOS_Init(void) {
  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* USER CODE BEGIN RTOS_MUTEX */
  /* add mutexes, ... */
  /* USER CODE END RTOS_MUTEX */

  /* USER CODE BEGIN RTOS_SEMAPHORES */
  /* add semaphores, ... */
  /* USER CODE END RTOS_SEMAPHORES */

  /* USER CODE BEGIN RTOS_TIMERS */
  /* start timers, add new ones, ... */
  /* USER CODE END RTOS_TIMERS */

  /* USER CODE BEGIN RTOS_QUEUES */
  /* add queues, ... */
  /* USER CODE END RTOS_QUEUES */

  /* Create the thread(s) */
  /* creation of defaultTask */
  defaultTaskHandle = osThreadNew(StartDefaultTask, NULL, &defaultTask_attributes);

  /* USER CODE BEGIN RTOS_THREADS */
  /* creation of uiTask (LVGL) */
  uiTaskHandle = osThreadNew(StartUiTask, NULL, &uiTask_attributes);
  /* creation of bodyTask (车身状态机) */
  bodyTaskHandle = osThreadNew(StartBodyTask, NULL, &bodyTask_attributes);
  /* creation of canTask (CAN 应用层，当前内部回环模式) */
  canTaskHandle = osThreadNew(StartCanTask, NULL, &canTask_attributes);
  /* creation of otaTask (CAN OTA 接收：W25Q 暂存 + 元数据 + 启动确认) */
  otaTaskHandle = osThreadNew(StartOtaTask, NULL, &otaTask_attributes);
  /* creation of healthTask（健康监控 + IWDG 喂狗裁决） */
  healthTaskHandle = osThreadNew(StartHealthTask, NULL, &healthTask_attributes);
  /* USER CODE END RTOS_THREADS */

  /* USER CODE BEGIN RTOS_EVENTS */
  /* add events, ... */
  /* USER CODE END RTOS_EVENTS */

}

/* USER CODE BEGIN Header_StartDefaultTask */
/**
  * @brief  Function implementing the defaultTask thread.
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartDefaultTask */
void StartDefaultTask(void *argument)
{
  /* USER CODE BEGIN StartDefaultTask */
  uint32_t tick = 0U;

  BSP_LED_Init();
  BSP_Key_Init();
  Veh_Init();   /* 提前初始化状态机队列/锁（幂等），保证按键提交时快照有效 */
  CAN_App_Init(); /* CAN 过滤器/中断/启动（当前内部回环模式，适配器到位后切正常） */

  /* LCD 自检：探测 ID -> 控制器初始化，结果经 RTT 打印 */
  {
    uint16_t lcd_id = BSP_LCD_Init();
    BSP_UART_Printf("[APP] LCD probe id = 0x%04X\r\n", (unsigned)lcd_id);
  }

  /* 触摸初始化（标定系数已实测写死，开机免标定；如需重标定可调用 BSP_Touch_Calibrate2P）
   * 之后触摸由 LVGL indev 周期读取（lv_port_indev.c -> BSP_Touch_Scan(0)），本任务不再扫描 */
  {
    uint8_t pen = BSP_Touch_Init();
    BSP_UART_Printf("[APP] touch init, PEN idle = %u\r\n", (unsigned)pen);
  }

  BSP_UART_Printf("\r\n[BodyCtrl] BSP ready, SYSCLK=%lu Hz\r\n",
                  (unsigned long)SystemCoreClock);

  /* W25Q128 自检：复位 + JEDEC ID 校验 + 擦写读回 + 边界（阻塞约百毫秒级） */
  {
    uint8_t w25_ok = BSP_W25Q_Init();
    BSP_UART_Printf("[APP] W25Q128 init = %u\r\n", (unsigned)w25_ok);
    if (w25_ok != 0U)
    {
      (void)BSP_W25Q_SelfTest();
    }
  }
  /* 按键原始电平实证：松开应为 0（下拉设计，按下=高） */
  BSP_UART_Printf("[KEY] idle raw PE4/PE3/PE2 = %u/%u/%u\r\n",
                  (unsigned)BSP_Key_GetRawLevel(BSP_KEY_DOOR),
                  (unsigned)BSP_Key_GetRawLevel(BSP_KEY_LIGHT),
                  (unsigned)BSP_Key_GetRawLevel(BSP_KEY_FAULT));

  /* IWDG 启动点：所有阻塞初始化（LCD/触摸/W25Q 自检）之后才开狗，
   * 启动期长操作不受 3s 预算约束；BL 安装阶段 IWDG 未启动不误咬 */
  Health_IwdgInit();

  /* BSP 就绪：放行 UI 任务开始渲染 */
  s_bsp_ready = 1U;

  /* Infinite loop: 按键扫描 + LED 心跳 */
  for(;;)
  {
    uint32_t i;

    /* 按键周期扫描（2ms） */
    BSP_Key_Scan();

    for (i = 0U; i < (uint32_t)BSP_KEY_NUM; i++)
    {
      BSP_KeyEvent_t ev = BSP_Key_GetEvent((BSP_KeyId_t)i);

      if (ev == BSP_KEY_EVENT_DOWN)
      {
        /* 按键只提交状态机请求，不直接改 LED/界面（补任务书 §7 多来源统一）：
         * SW1(PE4)=翻转 FL 门，SW2(PE3)=翻转双闪，SW3(PE2)=翻转故障注入 */
        VehState_t st;
        VehAck_t ack;
        uint8_t val;

        Veh_GetSnapshot(&st);
        BSP_UART_Printf("[KEY] key%lu down\r\n", (unsigned long)i);

        switch ((BSP_KeyId_t)i)
        {
        case BSP_KEY_DOOR:
          val = (st.door[0] != 0U) ? 0U : 1U;
          (void)Veh_Submit(VEH_REQ_DOOR, VEH_SRC_KEY, 0U, val, &ack);
          break;
        case BSP_KEY_LIGHT:
          val = (st.hazard != 0U) ? 0U : 1U;
          (void)Veh_Submit(VEH_REQ_HAZARD, VEH_SRC_KEY, 0U, val, &ack);
          break;
        case BSP_KEY_FAULT:
        default:
          val = (st.fault != 0U) ? 0U : 1U;
          (void)Veh_Submit(VEH_REQ_FAULT, VEH_SRC_KEY, 0U, val, &ack);
          break;
        }
      }
      else if (ev == BSP_KEY_EVENT_SHORT)
      {
        BSP_UART_Printf("[KEY] key%lu short press\r\n", (unsigned long)i);
      }
      else if (ev == BSP_KEY_EVENT_LONG)
      {
        BSP_UART_Printf("[KEY] key%lu long press\r\n", (unsigned long)i);
      }
    }

    /* 500ms 心跳：故障指示灯闪烁，证明调度器与 GPIO 正常 */
    if (++tick >= (500U / BSP_KEY_SCAN_PERIOD_MS))
    {
      tick = 0U;
      BSP_LED_Toggle(BSP_LED_FAULT);
    }

    Health_Alive(HEALTH_ID_DEFAULT);

    osDelay(BSP_KEY_SCAN_PERIOD_MS);
  }
  /* USER CODE END StartDefaultTask */
}

/* USER CODE BEGIN Header_StartUiTask */
/**
  * @brief  LVGL UI 任务：初始化 LVGL 与显示/触摸移植层，循环调用 lv_timer_handler。
  *         LVGL API 只在本任务调用（补充任务书 §4 线程规则）。
  * @param  argument: Not used
  * @retval None
  */
/* USER CODE END Header_StartUiTask */
void StartUiTask(void *argument)
{
  /* USER CODE BEGIN StartUiTask */
  (void)argument;

  /* 等 defaultTask 完成 LCD/触摸初始化 */
  while (s_bsp_ready == 0U)
  {
    osDelay(10U);
  }

  lv_init();
  lv_port_disp_init();
  lv_port_indev_init();
  UI_Main_Create();

  BSP_UART_Printf("[UI] LVGL %u.%u.%u start\r\n",
                  (unsigned)LVGL_VERSION_MAJOR, (unsigned)LVGL_VERSION_MINOR,
                  (unsigned)LVGL_VERSION_PATCH);

  /* 主循环：lv_timer_handler 内部做渲染与输入轮询（约 5ms 周期） */
  for(;;)
  {
    lv_timer_handler();
    Health_Alive(HEALTH_ID_UI);
    osDelay(5U);
  }
  /* USER CODE END StartUiTask */
}

/* Private application code --------------------------------------------------*/
/* USER CODE BEGIN Application */
/**
  * @brief  车身状态机任务：Veh_Task 内部完成队列初始化、请求裁决与闪烁输出
  */
void StartBodyTask(void *argument)
{
  Veh_Task(argument);
}

/**
  * @brief  CAN 应用层任务：启动自检 -> 0x180 周期状态报文 -> RX 控制请求转发状态机
  */
void StartCanTask(void *argument)
{
  CAN_App_Task(argument);
}

/**
  * @brief  CAN OTA 接收任务：启动自检写 CONFIRMED -> 0x190 状态机写 W25Q
  */
void StartOtaTask(void *argument)
{
  OTA_App_Task(argument);
}

/**
  * @brief  健康监控任务：五任务活跃标志汇总裁决，全齐才喂 IWDG
  */
void StartHealthTask(void *argument)
{
  Health_Task(argument);
}

/** @brief BSP 就绪标志查询（otaTask 启动自检等待条件；W25Q 自检完成后为 1） */
uint8_t APP_BspReady(void)
{
  return s_bsp_ready;
}
/* USER CODE END Application */

