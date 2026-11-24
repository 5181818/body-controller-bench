# D2 CubeMX 工程配置清单 — 车身控制器台架项目

> 目标：建立可编译、可烧录、可断点调试的最小 FreeRTOS 工程（CAN/SPI/GPIO 全部就位但业务代码后续分阶段实现）。
> 参考基线：`E:\code\20260707_PORTRAIT_LCD_TOUCH_TEST`（同板验证过的 CubeMX 6.16.1 + FW_F4 V1.28.3 工程）
> 输出目录：`E:\code\车身控制器台架 + CANUDS 诊断 + CAN BootloaderOTA + Python 2D 界面\STM32\BodyCtrl`

---

## 0. 从参考工程借鉴的结论

| 项 | 参考工程做法 | 本工程采用 | 原因 |
| --- | --- | --- | --- |
| HAL 时基 | **TIM6**（NVIC.TimeBase=TIM6_DAC_IRQn） | **照抄：TIM6** | FreeRTOS 占用 SysTick 作 RTOS Tick，HAL 用 TIM6 避免冲突（防 SysTick 24 位坑） |
| RTOS | FreeRTOS CMSIS_V2，优先级组 NVIC_PRIORITYGROUP_4 | 照抄 | 与 CubeMX 默认一致，任务优先级从 5 起配 |
| 固件包 / CubeMX | FW_F4 V1.28.3 / CubeMX 6.16.1 | 照抄 | 同版本生成，规避迁移问题 |
| 工具链 | MDK-ARM V5.32，Keil 位置 `E:\Keil_v5` | 照抄 | 可用 UV4 命令行编译 |
| 时钟树 | HSE=25MHz、APB1=84MHz（超频） | **不照抄**（见第 2 节） | 本板 HSE=8MHz；APB1 上限 42MHz，参考工程超规格运行不可依赖 |

---

## 1. 新建工程（CubeMX 步骤）

1. `E:\STM32CubeMX\STM32CubeMX.exe` → Access to MCU Selector
2. 搜索 **STM32F407ZGTx**（实物为 ZGT6 1MB；原理图 U4 标注 ZET6 是绘图错误，已由用户确认），封装选 **LQFP144**（⚠️ 不要选 IGH6/BGA，那是参考工程的模板型号）
3. 新建工程，工程名 `BodyCtrl`，目录：`E:\code\车身控制器台架 + CANUDS 诊断 + CAN BootloaderOTA + Python 2D 界面\STM32\`
4. Toolchain/IDE 选 **MDK-ARM V5**；勾选 *Generate peripheral initialization as a pair of .c/.h files*

## 2. SYS 与时钟（关键防坑）

### SYS
- Debug 选 **Serial Wire**（⚠️ 必选！这会释放 PA15/PB3/PB4，否则 SPI1 的 PB3/PB4 无法配置）

### RCC
- HSE：**Crystal/Ceramic Resonator**（外部 8MHz，原理图 JT1）
- LSE：可不启用（本项目不用 RTC）

### 时钟树（HSE 8MHz → 168MHz，全部规格内）

| 参数 | 值 | 说明 |
| --- | --- | --- |
| PLL Source Mux | HSE | |
| PLLM | 8 | VCO 输入 = 1MHz（规格 1–2MHz ✓） |
| PLLN | 336 | VCO 输出 = 336MHz |
| PLLP | 2 | SYSCLK = **168MHz** |
| AHB Prescaler | /1 | HCLK = 168MHz |
| APB1 Prescaler | **/4** | APB1 = **42MHz**（上限 42MHz ✓；参考工程的 /2+84MHz 是超频，勿抄） |
| APB2 Prescaler | /2 | APB2 = 84MHz |
| APB1 Timer Clocks | 84MHz | CAN 波特率计算用这个 |
| APB2 Timer Clocks | 168MHz | |

## 3. HAL 时基

- System Wake-up Timer / Timebase Source：选 **TIM6**（在 SYS 下拉里；选完后 SysTick 专属 FreeRTOS）

## 4. 外设配置（按引脚表逐项）

### CAN1（bxCAN）
- 引脚：**PB9 = CAN1_TX，PB8 = CAN1_RX**（原理图网络标号已核对）
- Prescaler = **6**，Time Quanta in Bit Segment 1 = **10 tqs**，Time Quanta in Bit Segment 2 = **3 tqs**，ReSynchronization Jump Width = 1 tqs
- 验证：42MHz / 6 / (1+10+3) = **500 kbit/s**，采样点 ≈ 78.6% ✓
- Mode: Normal；启用自动重传输（默认）；关闭 Auto Bus-Off Management（手动管理，便于错误统计）

### SPI1（W25Q128）
- 引脚：**PB3 = SPI1_SCK，PB4 = SPI1_MISO，PB5 = SPI1_MOSI**（前提：SYS Debug=Serial Wire）
- Full-Duplex Master，Hardware NSS = Disable
- Frame: 8 bit，MSB first，CPOL = Low，CPHA = 1 Edge（Mode 0）
- Prescaler = **8** → 84/8 = **10.5 Mbit/s**（保守起步，H4 测试通过后可提到 /4 = 21M）

### USART1（调试打印）
- PA9 = TX，PA10 = RX，Asynchronous，115200-8-N-1

### GPIO 输出
| 引脚 | Label | 初始电平 | 模式 |
| --- | --- | --- | --- |
| PF8 | LED1_FAULT | **High**（灭，低电平点亮） | Output Push-Pull, Low speed |
| PF9 | LED2_TURN_L | High | 同上 |
| PF10 | LED3_TURN_R | High | 同上 |
| PB14 | FLASH_CS | **High**（未选中） | Output Push-Pull, High speed |

### GPIO 输入
| 引脚 | Label | 模式 |
| --- | --- | --- |
| PE4 | SW1 | Input（轮询去抖，不上 EXTI） |
| PE3 | SW2 | Input |
| PE2 | SW3 | Input |
- 内部上拉可开可不开（板上已有 10K 外部上拉）；不开外部依赖更清晰，建议 **No pull** + 依赖板上 10K

### NVIC
- Priority Group：4 bits（CubeMX 默认）
- CAN1_RX0/CAN1_RX1/CAN1_TX/CAN1_SCE、SPI1、USART1 中断：**Preemption Priority ≥ 5**（FreeRTOS CMSIS_V2 约定，<5 的优先级不能调用 FreeRTOS API）
- 本阶段先只使能 USART1 全局中断（打印用非阻塞可选），CAN 中断在 D3 加 CAN 驱动时开启

### FreeRTOS
- Interface: **CMSIS_V2**
- 总堆 heap：**8KB**（configTOTAL_HEAP_SIZE，够 7 任务 + 队列起步）
- 本阶段不建任务（D3 起逐个加，任务表见任务书第 7 节）；先验证最小启动工程（默认 idle + timer 任务即可）

### Project Manager
- Heap Size 0x800 / Stack Size 0x800（Keil startup）
- Chip 自动识别 STM32F407ZGTx → 启动文件 startup_stm32f407xx.s（同款）
- ⚠️ 生成后核对：`.uvprojx` 里 Device 应为 STM32F407ZGTx，IROM=0x08000000/**0x100000**（1MB），IRAM=0x20000000/0x20000（+CCM 0x10000000/0x10000 可选）

## 5. 生成后验收（本阶段你操作，我核对）

1. CubeMX GENERATE CODE → Keil 自动打开
2. Keil 直接编译（应 0 Error 0 Warning）
3. J-Link 烧录：`D:\JLink驱动\JLink_V632i\JFlash.exe` 或直接 Keil Debug 下载
4. 复位后程序运行（此阶段无业务，只要 HardFault 不触发即可）
5. 顺手确认 D1 待确认项 #1：**能从 Flash 直接启动 = BOOT0=0 已成立**

## 6. 本阶段不配置（后续阶段加入）

- CAN 中断与过滤器（D3）
- EXTI/按键（D4 用轮询去抖）
- W25Q128 业务驱动（D3 周后；SPI1 外设本体本阶段已配好）
- 看门狗 IWDG（第 2 周末 HealthTask 阶段决定）
