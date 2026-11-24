# Flash 分区与链接脚本核对文档（Bootloader/OTA 前置）

> 产出日期：2026-11-20
> 对应任务书：§11（内部 Flash 分区）、§12（W25Q128 外部 Flash 分区）交付内容
> 性质：**核对文档（文档先行）**。本文所有地址均基于芯片手册/数据手册 + 实板实测，未凭估算写死。
> 代码实施前，本文的"待实测清单"（§9）项不得宣称已验证。

---

## 1. 依据与实证方式

| 依据 | 内容 | 状态 |
| --- | --- | --- |
| STM32F40x 参考手册（RM0090） | 内部 Flash 扇区组织表（4×16KB + 1×64KB + 7×128KB = 1MB） | 手册核对 |
| Flash Size 寄存器 0x1FFF7A22 | **实板实测 = 0x0400 = 1024KB**（2026-11-18，Keil Debug + J-Link 在线读，截图见 D1 硬件核对文档 §7 条目 9） | ✅ 实测 |
| W25Q128 数据手册（Winbond W25Q128JV） | 16MB、页 256B、扇区 4KB、块 64KB、JEDEC ID 0xEF4018 | 手册核对 |
| W25Q128 六步自检（bsp_w25q128） | JEDEC 0xEF4018 读回 ✅、页写拒跨页 ✅、扇区擦除+回读 ✅（详见测试记录.md） | ✅ 实测 |
| 当前 App 链接/大小 | Keil map（2026-11-20 改链接地址后全量重编实测）：Total ROM 208776B（203.88KB）、RW+ZI 99668B（97.33KB），ER_IROM1 基址 0x08020000、Size 0x32E60、入口 0x08020189（Thumb 位=1）| ✅ 实测 |
| ~~旧 App 大小记录~~ | ~~ROM 21.36KB、RAM 14.41KB~~ 为 LVGL 接入前的过期 map 数据，作废；以上一行为准 | ⚠️ 已更正 |

**主控型号链**：D1 已确认实板丝印 STM32F407ZGT6（LQFP144）+ Flash Size 寄存器读出 1024KB，两路证据一致，按 1MB 规划分区。

---

## 2. 内部 Flash 分区图（STM32F407ZGT6，1MB）

### 2.1 芯片扇区表核对（RM0090）

| 扇区 | 地址范围 | 大小 |
| --- | --- | --- |
| Sector 0 | 0x08000000 – 0x08003FFF | 16KB |
| Sector 1 | 0x08004000 – 0x08007FFF | 16KB |
| Sector 2 | 0x08008000 – 0x0800BFFF | 16KB |
| Sector 3 | 0x0800C000 – 0x0800FFFF | 16KB |
| Sector 4 | 0x08010000 – 0x0801FFFF | 64KB |
| Sector 5 | 0x08020000 – 0x0803FFFF | 128KB |
| Sector 6 | 0x08040000 – 0x0805FFFF | 128KB |
| Sector 7 | 0x08060000 – 0x0807FFFF | 128KB |
| Sector 8 | 0x08080000 – 0x0809FFFF | 128KB |
| Sector 9 | 0x080A0000 – 0x080BFFFF | 128KB |
| Sector 10 | 0x080C0000 – 0x080DFFFF | 128KB |
| Sector 11 | 0x080E0000 – 0x080FFFFF | 128KB |

合计 = 4×16 + 64 + 7×128 = 1024KB，与 Flash Size 寄存器实测一致。

### 2.2 分区图

| 区域 | 扇区 | 地址范围 | 容量 | 用途 |
| --- | --- | --- | --- | --- |
| **Bootloader** | Sector 0–4 | 0x08000000 – 0x0801FFFF | 128KB | 常驻引导程序（含 W25Q 驱动 + SHA-256 + 搬运/回滚逻辑） |
| **Application** | Sector 5–11 | 0x08020000 – 0x080FFFFF | 896KB | 应用固件（当前实测仅 21.36KB，余量充足） |

- **擦除粒度核对**：内部 Flash 只能整扇区擦除（最小 16KB）。App 更新 = 擦 Sector 5 起被镜像覆盖的扇区；Bootloader 自身更新（如需要）= 擦 Sector 0–4。
- **App 镜像上限**：896KB；单镜像最大不得超过 0x0E0000 字节（OTA 校验按此上限拒收）。
- **开发板占用核对**：除代码区外，本项目**不使用**任何内部 Flash 数据区（DTC/OTA 元数据均在 W25Q128，见 §4），无冲突。
- **RAM 核对**：SRAM1 112KB @0x20000000 + SRAM2 16KB @0x2001C000（uvprojx IRAM/IRAM2 已按此配置）；CCM 64KB @0x10000000 **不使用**（CCM 无 DMA 通道，且 Bootloader/App 各自独立使用 SRAM1，无重叠需求）。Bootloader 与 App 分时运行同一 SRAM1，跳转前反初始化后无残留占用。

---

## 3. W25Q128 外部 Flash 分区图（16MB）

### 3.1 器件参数核对

| 参数 | 值 | 依据 |
| --- | --- | --- |
| 总容量 | 16MB（0x000000 – 0xFFFFFF） | 数据手册 + 驱动宏 `BSP_W25_TOTAL_SIZE` |
| 页大小 | 256B（页编程不得跨页，驱动已实测拒绝跨页写） | 数据手册 + 自检 |
| 扇区大小 | 4KB（4096 个扇区，最小擦除单位） | 数据手册 + 自检 |
| 块大小 | 64KB（256 个块） | 数据手册 |
| JEDEC ID | 0xEF4018（实板读回一致） | ✅ 实测 |

### 3.2 分区图

| 区域 | 地址范围 | 容量 | 扇区/块边界 | 用途 |
| --- | --- | --- | --- | --- |
| **新固件暂存区** | 0x000000 – 0x0DFFFF | 896KB | 扇区 0–223（14 个 64KB 块，起始地址 64KB 块对齐） | OTA 接收完整新固件并校验（SHA-256/长度/型号） |
| **旧 App 备份区** | 0x0E0000 – 0x1BFFFF | 896KB | 扇区 224–447（块对齐） | 安装前备份旧 App，回滚时从备份区恢复 |
| **升级状态元数据区** | 0x1C0000 – 0x1C1FFF | 8KB | 扇区 448（A 记录）+ 扇区 449（B 记录） | OTA 状态机/版本/长度/哈希/阶段/启动确认标志（双副本轮替写，见 §4） |
| **OTA 日志区（可选）** | 0x1C2000 – 0x1C9FFF | 32KB | 扇区 450–457 | OTA 关键事件追加日志（升级现场排查用） |
| **保留区** | 0x1CA000 – 0xFFFFFF | ≈14.07MB | — | 未用，暂不规划 |

### 3.3 页/扇区边界说明

- 暂存区/备份区首地址均为 64KB 块边界（0x0E0000、0x1C0000 均能被 0x10000 整除），可用 64KB 块擦除加速清空，也可按 4KB 扇区细擦。
- 元数据区每条记录占独立 4KB 扇区，写前整扇区擦除；A/B 两扇区轮替写，**磨损均衡**：每轮升级只擦 2 次（新旧记录各一次）。
- 所有写入走驱动既有 API：写使能 → 按 256B 页编程（拒绝跨页，驱动已实现）→ 回读校验。
- 一致性检查：暂存区与备份区头部（长度 + SHA-256 摘要，见 §4.3）回读比对，不匹配则判定搬运/备份失败 → 触发 D3 FLASH_ERROR 或回滚。

---

## 4. OTA 元数据布局（权威定义，PC/ECU 共用）

### 4.1 记录结构（单条，写入时整条按页编程写出，未用字段保留擦除态 0xFF）

```c
typedef struct {                /* 总长 96B，写入 4KB 扇区起始处 */
  uint32_t magic;               /* 0x4F54414D = "MOTA" */
  uint32_t seq;                 /* 单调递增序号，取较大者为最新记录 */
  uint32_t state;               /* 状态枚举，见 4.2 */
  uint32_t fw_version;          /* 新固件版本号（应用版本记录位置） */
  uint32_t image_len;           /* 新固件长度（字节），≤0x0E0000 */
  uint32_t old_image_len;       /* 当前（旧）App 长度（2026-11-20 增补：备份用；
                                   App 写 READY_TO_INSTALL 时经链接符号填入；
                                   无效时 Bootloader 从 App 区末尾向下扫描兜底） */
  uint32_t model_id;            /* 型号校验字（BCM 项目固定值 0x42434D31="BCM1"，防错刷他型固件） */
  uint8_t  sha256[32];          /* 新固件 SHA-256 摘要 */
  uint32_t crc32_meta;          /* 本记录前 60 字节的 CRC32（IEEE 802.3, 0xEDB88320），校验记录完整性 */
  uint32_t boot_trial;          /* 试运行计数（2026-11-23 增补，O10）：PENDING_CONFIRM 下
                                   Bootloader 首次跳 App 前写 1；复位后仍 PENDING_CONFIRM
                                   （trial>=1）则回滚。借 reserved 前 4B，位于 CRC 区外，
                                   总长仍 96B；旧记录擦除态 0xFFFFFFFF 按 0 处理 */
  uint8_t  reserved[28];        /* 对齐预留 */
} ota_meta_t;
```

> 增补说明：文档首版无 `old_image_len` 字段，Bootloader 实现时发现备份旧 App 需要其长度（SHA-256 覆盖范围由此决定），故增补；布局总长 96B 与 CRC 覆盖范围不变。权威定义以 `STM32/BodyLoader/Core/Inc/bootloader.h` 与本文为准。
>
> 增补说明 2（2026-11-23，O10 试运行回滚）：增补 `boot_trial` 字段，取自原 reserved 前 4 字节，**CRC 覆盖范围（前 60 字节）与总长 96B 均不变**，故旧记录 CRC 依然有效、平滑过渡。字段仅 Bootloader 维护（App 侧结构体同步定义但只透传）。配套决策树变更：PENDING_CONFIRM 首次（trial=0）写 trial=1 后跳 App 给一次确认机会；复位后仍 PENDING_CONFIRM（trial≥1）立即回滚写 ROLLBACK_DONE（详见 §7.3 与 bootloader.c）。

### 4.2 状态枚举（完整性标志与状态机钩子）

| 值 | 枚举 | 含义 |
| --- | --- | --- |
| 0xFFFFFFFF | EMPTY | 擦除态，无有效记录 |
| 1 | RECEIVING | 暂存区正在接收固件 |
| 2 | READY_TO_INSTALL | 暂存区固件校验通过，等待安装 |
| 3 | INSTALLING | 正在搬运到内部 Flash（含备份旧 App） |
| 4 | PENDING_CONFIRM | 已安装，**待 App 自检确认**（启动确认标志；BL 首次写 boot_trial=1 后跳 App 给一次确认机会，复位后仍此态即回滚，见 §7.3） |
| 5 | CONFIRMED | App 自检通过，确认新固件 |
| 6 | ROLLBACK_DONE | 已回滚至旧 App，等待人工介入 |

### 4.3 暂存区/备份区头部（各分区前 96B，与 4.1 同构，仅 magic 区分）

暂存区头 magic = 0x53544147（"STAG"），备份区头 magic = 0x424B5550（"BKUP"），均含 image_len + sha256，用于跨分区一致性比对。

> 注：元数据所有持久化均在 W25Q128。断电回滚路径 = Bootloader 读元数据 → 发现 PENDING_CONFIRM/INSTALLING 等未完成态 → 按备份区恢复。~~掉电/回滚行为未经真机实测前不得宣称"可靠掉电回滚"（任务书红线）~~ **已于 2026-11-24 真机断电实测销项（O11，决策树全路径，见测试记录）**——宣称口径限定为"断电回滚经真机验证（上述注入点）"，非穷举所有微秒级窗口。另：meta_write 已加固为失败重试一次（A/B 轮替+seq 单调保证安全，见 bootloader.c/ota_task.c 注释）。
>
> **实现口径（2026-11-24 O11 前置修复）**：`bootloader.c do_install()` 在备份旧 App 完成后、擦除 App 区之前写 INSTALLING（meta_write，seq+1）——此后断电重启按 INSTALLING → 恢复备份 → ROLLBACK_DONE 处理；备份阶段断电则元数据仍为 READY_TO_INSTALL（App 区完好，重装重备份安全）。修复前 INSTALLING 状态无人写入，擦/搬中断电会走重装路径把半擦半写的 App 区误备份，污染备份区（代码审查发现，随 O11 实测销项）。

---

## 5. 链接脚本（双工程）

### 5.1 Bootloader 工程（**已建成**：`STM32/BodyLoader/MDK-ARM/BodyLoader.uvprojx`，2026-11-20 编译通过 0 错 0 警，map ROM 13.02KB < 128KB，hex 装载地址 0x08000000 已核对）

| 项 | 值 |
| --- | --- |
| IROM1 | 起始 0x08000000，大小 0x20000（128KB = Sector 0–4） |
| IRAM1 | 起始 0x20000000，大小 0x1C000（112KB SRAM1，与现 App 同配置） |
| IRAM2 | 起始 0x2001C000，大小 0x4000（16KB SRAM2） |
| 向量表 | 位于 0x08000000，无需偏移（VECT_TAB_OFFSET = 0 保持默认） |
| 器件 | STM32F407ZG，启动文件 startup_stm32f407xx.s |

### 5.2 App 工程（`STM32/BodyCtrl/MDK-ARM/BodyCtrl.uvprojx` —— **已实施，2026-11-20**）

| 项 | 改前 | 改后（已实施） |
| --- | --- | --- |
| IROM1 起始 | 0x8000000 | **0x8020000** ✅（uvprojx Cpu/IROM/OCR_RVCT4 三处） |
| IROM1 大小 | 0x100000（1MB 全片） | **0xE0000**（896KB = Sector 5–11）✅ |
| IRAM1/IRAM2 | 0x20000000/0x2001C000 | 不变 |
| ScatterFile | 空（用 Target 对话框生成） | 保持为空，仍用对话框 ✅ |
| VECT_TAB_OFFSET | 0 | **0x00020000** ✅（system_stm32f4xx.c 同时启用 USER_VECT_TAB_ADDRESS）|
| App main 兜底 | 无 | main.c USER CODE 2 显式 `SCB->VTOR = 0x08020000U` ✅（§6 双保险两条都做了）|

**改后实测（2026-11-20 全量重编）**：0 错；改动文件 0 警（全量 23 条警告均为 LVGL 源码既有）；map：ER_IROM1 基址 0x08020000、向量表 RESET 位于 0x08020000、入口 0x08020189（bit0=1）、Load Region Max 0xE0000；Total ROM 203.88KB（< 896KB 分区上限）、RAM 97.33KB（< SRAM1 112KB，含 FreeRTOS 堆 30720B）。App 镜像实际长度经链接符号 `Image$$ER_IROM1$$Limit` 在运行期取用（ota_task.c）。

### 5.3 HEX 产物与烧录地址核对

- Bootloader.hex 装载地址 0x08000000；App.hex 装载地址 0x08020000（J-Link loadfile 按地址自动擦对应扇区）。
- **J-Link 风险核对**：严禁对 App 使用"整片擦除/Full chip erase"（会清掉 Bootloader）；J-Link 命令脚本一律只 `loadfile` 对应 hex，由其按扇区擦除；如需整片重刷，必须先烧 Bootloader 再烧 App。
- 中文路径镜像编译链照旧（robocopy 到 ASCII 路径后 UV4 命令行编译），BodyLoader 同样纳入该流程。

---

## 6. 向量表重定位说明

- **Cortex-M4 上电**：从 0x08000000 取 SP/复位向量 → Bootloader 先行运行。
- **Bootloader 跳转 App 前**：必须依次 ① 反初始化全部已用外设（§7）；② 关闭 SysTick（`SysTick->CTRL = 0`）并清挂起中断；③ `SCB->VTOR = 0x08020000U`；④ 取 App 初值：`sp = *(uint32_t*)0x08020000`、`pc = *(uint32_t*)0x08020004`（须校验 pc 的 bit0 = 1，Thumb 位）；⑤ `__set_MSP(sp)` 后跳 pc。
- **App 侧双保险**：`VECT_TAB_OFFSET = 0x20000`（SystemInit 中生效）为主，App main 入口再显式写一次 `SCB->VTOR` 作兜底——App 也可能被调试器直接加载运行（跳过 Bootloader）。
- **中断优先级**：Bootloader 不启用中断（轮询 SPI/CAN 均可），跳转前无遗留 NVIC 状态需要清理，降低复杂度。

---

## 7. 跳转前关闭和初始化状态说明

### 7.1 Bootloader 跳 App 前（反初始化清单）

| 模块 | 动作 | 原因 |
| --- | --- | --- |
| SysTick | `CTRL=0`、`LOAD=0`、`VAL=0` | FreeRTOS/HAL 时基残留会打乱 App 时序 |
| FreeRTOS（若 Bootloader 内使用） | 不在 Bootloader 使用 RTOS，纯前后台设计 | 免除任务/堆清理负担（Bootloader 功能简单，估算 <20KB 源码，128KB 区域充裕） |
| SPI1 + PB14 片选 | SPI1 时钟关闭、外设复位 | App 重新初始化 |
| CAN1 | 时钟关闭、外设复位、退出初始化模式 | CAN 总线状态干净 |
| LCD FSMC / 触摸 | FSMC 关闭（Bootloader 不碰 LCD，若误初始化须复位） | App uiTask 重初始化 |
| GPIO | 关闭外设复用，保留默认态 | 避免复用冲突（注意 PB3/PB4 JTAG 重映射，见 7.2） |
| 中断 | NVIC 关闭（仅 Bootloader 不开中断即可），清 pending | 防跳转后幽灵中断 |
| Flash | 清除挂起标志，锁定不必要写操作 | 干净状态进 App |

### 7.2 Bootloader 自身初始化清单（进入 Bootloader 时）

| 模块 | 动作 | 备注 |
| --- | --- | --- |
| 时钟 | HSE 25MHz→PLL 168MHz（沿用现 App clock 配置） | 与 D2 CubeMX 清单一致 |
| **JTAG 重映射** | 使能时钟后立即禁 JTAG 仅留 SWD | **PB3/PB4 是 JTAG 引脚兼 SPI1**，W25Q128 依赖此步（D1 §7 已标注，Bootloader 同样必须做） |
| SPI1 + W25Q128 | 初始化并读 JEDEC 校验 | 读元数据区的唯一依赖 |
| SWD | 保持可用 | Bootloader 卡死时的救砖通道 |

### 7.3 App 启动自检与确认流程（**接收/确认侧已实现于 `STM32/BodyCtrl/App/ota_task.c`**，2026-11-20；安装侧归 Bootloader）

1. App 启动 → 读 W25Q128 元数据区。
2. 若 state = PENDING_CONFIRM：执行自检（W25Q 存在、CAN 起来、LVGL 就绪）→ 通过则写 CONFIRMED；**超时/失败不得自动写 CONFIRMED**（留给 Bootloader 复位回滚）。
   - Bootloader 侧配套（2026-11-23，O10 试运行回滚）：首次见 PENDING_CONFIRM（boot_trial=0）写 trial=1 后跳 App 给一次确认机会；复位后仍 PENDING_CONFIRM（trial≥1）说明上次启动未确认，立即回滚写 ROLLBACK_DONE。
   - 实现口径（诚实记录）：自检 = W25Q JEDEC 读回 + CAN 已启动（CAN_App_IsStarted）+ 调度器存活（任务能运行即证）+ bsp_ready（LCD/触摸/W25Q 自检过）+ 1s 宽限；**LVGL 渲染就绪未单独探测**（UI 与 W25Q/CAN 无耦合，以 bsp_ready 近似）——写 CONFIRMED 前提以 W25Q/CAN 实测为硬条件。
   - 写 CONFIRMED 走与 Bootloader 相同的 A/B 轮替 + CRC32 + 回读校验逻辑（ota_task.c meta_write，以 s_meta 为基底、seq 取 A/B 最新+1）。
3. 若 state = INSTALLING/RECEIVING 等中间态（升级中途断电）：报告 OTA_IMAGE_ERROR(D4)/FLASH_ERROR(D3) 并提示重刷，不得跳过校验直接运行半截固件——半截固件根本跑不到这一步，实际防护靠 Bootloader 校验 SHA-256 后才搬运。
4. OTA 接收（0x190 协议，见 CAN报文协议文档.md §4）：BEGIN→DATA（W25Q 按偏移页编程）→SHA→END（流式 SHA-256 校验→STAG 头→元数据 READY_TO_INSTALL，old_image_len 经链接符号填入）。App 不做安装/回滚。

---

## 8. 应用版本记录位置（汇总）

| 记录 | 位置 | 说明 |
| --- | --- | --- |
| 固件版本号（权威） | W25Q128 元数据区 `ota_meta_t.fw_version`（§4.1） | 0xF100 读 DID 的来源对齐此值 |
| 固件版本号（App 编译期） | App 内置常量（diag_svc DID 0xF100 返回值） | 运行期与元数据比对可发现"装错包" |
| 启动确认标志 | 元数据区 `state` = PENDING_CONFIRM / CONFIRMED（§4.2） | Bootloader 回滚判据 |
| 旧 App 版本 | 备份区头部 + 元数据 seq 历史 | 回滚后版本可追溯 |

---

## 9. 待实测清单（本文档不宣称，烧板后逐项记录到测试记录.md）

| # | 事项 | 对应任务书 §11 核对点 |
| --- | --- | --- |
| 1 | ~~App 链接 0x08020000 后经 Bootloader 跳转能正常启动~~ **✅ 实测通过（2026-11-20）**：RTT 抓到完整启动链（CAN 自检 PASS / LCD / W25Q JEDEC 0xEF4018 / LVGL 8.4.0 start / `[OTA] no valid meta (first boot)` / `[CAN] stat tx=269 rx=269 ota=0 err=0`），运行态 LR=0x08047D11、MSP=0x20018290 | "App 是否能从规划地址启动" |
| 2 | ~~向量表偏移后全部中断正常（CAN RX/触摸/定时器）~~ **✅ 实测（2026-11-20，非穷举）**：CAN RX 中断（[SM] #1–#6 事件）、TIM 周期（[CAN] stat 周期打印）、触摸初始化（PEN idle）均正常 | "核对向量表偏移" |
| 3 | ~~Bootloader 擦 Sector 5–11 搬运固件，执行期间总线停等无害~~ **✅ 实测通过（2026-11-23）**：OTA 端到端复位后 `meta state=4 seq=22` 实证安装流程完成（备份→擦→搬运→SHA 复验→PENDING_CONFIRM）；执行期间 CAN 周期帧在 App 跳转后恢复，PC 侧无异常 | "核对擦除粒度" |
| 4 | ~~J-Link 只 loadfile App.hex 时仅擦目标扇区、Bootloader 完好~~ **✅ 实测通过（2026-11-20）**：擦 App 区仅耗时 1.98s（Sector 5 一个扇区），烧完读回 0x08000000 向量表完好。**注意：`erase <start> <end>` 会退化为全片擦除（16.3s），必须只用 loadfile** | "J-Link 是否会擦除不该擦的区域" |
| 5 | ~~W25Q 分区首末地址读回正常（越界检查）~~ **✅ 实测通过（2026-11-23，合法长度路径）**：OTA 端到端全程 BEGIN 长度上限校验 / DATA 偏移上限校验 / END 读回范围校验均在真实镜像（208192B）下执行无误；**越界拒绝路径（非法 len/off 被拒）为代码审查确认，未单独构造实测** | "地址越界检查" |
| 6 | ~~元数据 A/B 轮替写 + 断电重启读回一致~~ **✅ 实测通过（2026-11-23）**：OTA 全程 seq 单调递增 21→22→23（RECEIVING→PENDING_CONFIRM→CONFIRMED 各写一次 A/B 轮替），复位重启后 Bootloader/App 读回均正确（决策与确认链路正常） | "状态元数据持久化" |
| 7 | ~~SHA-256 搬运前后比对一致（端到端升级全链路）~~ **✅ 实测通过（2026-11-23）**：Bootloader 对暂存区流式 SHA-256 复验通过后才写 PENDING_CONFIRM（`meta state=4 seq=22` 实证）；前置条件 = sha256_final 长度填充 bug 修复（非 64B 倍数长度摘要错误，见测试记录排查记录 2026-11-23） | "新备份和旧备份一致性检查" |
| 8 | ~~掉电/复位回滚真机验证（断电注入）~~ **✅ 实测通过（2026-11-24，O11）**：决策树全路径经真实 DC 拔电验证——①READY 期断电 ×2 → 重装成功；②INSTALLING 期断电 ×2 → 恢复备份回滚（`state=6`）；③PENDING trial=0 断电 → trial 自愈装成；④PENDING trial≥1 断电（双断电法）→ trial 窗口回滚（O10 boot_trial 真机闭环）；⑤RECEIVING 半包断电 → BL 跳过半包跑旧 App → 重发完整包闭环升级。前置修复：do_install 备份后擦前先写 INSTALLING（防重装污染备份区）+ meta_write 失败重试一次（C1 实测抓到偶发单次写失败）。全程无错误循环驻留。C2（备份中段 ~1.2s 窗）/C7（确认写 ~100ms 窗）人工时序难命中，记分析覆盖（整区擦+SHA 复验 / A/B 扇区+seq 取大兜底）。**执行坑：J-Link SWD 排线倒灌维持 SRAM，断电实验必须先拔 SWD**（详见测试记录排查记录 2026-11-24 O11） | 掉电回滚——实测完成，可如实宣称"断电回滚经真机验证"（范围：上述注入点；非穷举所有微秒级窗口） |
| 9 | ~~Bootloader 自身体积 < 128KB~~ **✅ 编译侧已确认（2026-11-20）**：map Total ROM 13.02KB，分区余量充足 | 分区容量核对 |
| 10 | ~~App OTA 接收链路端到端~~ **✅ 实测通过（2026-11-23）**：PC 0x190 发送 208192B → W25Q 暂存（BEGIN/DATA 窗口停等/SHA 6 段/END 流式校验）→ READY_TO_INSTALL seq=21 → 复位 → Bootloader 安装（state=4 seq=22）→ 跳转新 App → 启动自检全过 → App 写 CONFIRMED seq=23 → OTA 后 UDS/DTC/周期帧功能正常。前置修复：bxCAN 满队丢帧补洞机制 + sha256 长度填充 bug（测试记录 2026-11-23）。~~掉电回滚（#8）仍未实测~~ **#8 已于 2026-11-24 实测销项** | 端到端升级 |

---

## 10. 与现有文档的关系

- 本文取代 D1 硬件核对文档 §5 的"内部 Flash 分区预告"（预规划 → 定稿），D1 该节已加指向本文的标注。
- OTA 协议文档（任务书 §13，尚未产出）引用本文 §3/§4 作为分区与元数据权威定义。
- W25Q128 驱动 API/自检记录见测试记录.md；本文不重复记录。
