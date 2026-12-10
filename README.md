# 车身控制器台架

**STM32F407 车身控制器（FreeRTOS + LVGL）+ CAN 总线（UDS 诊断 / Bootloader / OTA 升级回滚）+ PySide6/Qt Quick 2D·3D 上位机**

> 纯实验台架项目，不控制真实车辆或执行器。所有功能均经**板上实测 + 物理 CAN 总线注入**验证，逐用例证据见 [测试记录.md](测试记录.md)。

## 系统架构

```
┌─────────────────────────────┐      CAN 1Mbps       ┌──────────────────────────────┐
│       PC 上位机（Python）    │◄────────────────────►│      STM32F407ZGT6 控制器     │
│  PySide6 / Qt Quick 3D      │   0x180 状态帧 500ms  │  FreeRTOS（CMSIS-RTOS v2）    │
│  · 2D 控制面板 / 3D 车模     │   0x182 控制请求      │  · vehicle_sm 车身状态机       │
│  · 诊断面板（DID/DTC/RAW）   │   0x19/0x14 UDS 诊断  │  · dtc_mgr 5×6 DTC 状态机     │
│  · CLI 诊断与 OTA 工具       │   0x190/0x191 OTA     │  · diag_svc UDS 单帧子集      │
│  · PCAN-USB 物理总线接入     │                      │  · ota_task OTA 接收          │
│  · pytest 107 条自动化回归   │                      │  · health 看门狗裁决          │
└─────────────────────────────┘                      │  · LVGL 8.4 + FSMC LCD 触摸   │
                                                     └──────────────┬───────────────┘
                                                                    │ SPI
                                                     ┌──────────────▼───────────────┐
                                                     │  W25Q128 外部 Flash           │
                                                     │  OTA 暂存 / 备份 / 元数据 A/B  │
                                                     └──────────────────────────────┘
```

## 核心亮点

- **CAN Bootloader + OTA 全链路**：双分区引导、外部 Flash 暂存、SHA-256 完整性校验、A/B 元数据轮替、试运行确认机制；**6 路真机断电场景回滚实测**（READY / INSTALLING / PENDING trial / RECEIVING）+ 外部 Flash 错误注入 3 路径实测
- **看门狗可靠性体系**：五任务活跃标志统一裁决 + IWDG ~3s 兜底；OTA 长操作循环内直喂防误咬；BKP 备份寄存器复位取证链路；实测停摆自动恢复、正常连续运行零误复位
- **UDS 诊断**：0x22 DID 快读 ×7 / 0x19 DTC / 0x14 清码，NRC 错误处理（0x11/12/13/22/31），活动故障拒绝清除语义
- **物理总线实测闭环**：PCAN-USB 抓包核对 ID/DLC/字段，定位并修复丢帧补洞、应答超时、RX 队列溢出等真实总线问题
- **自动化验证**：pytest 107 条端到端回归（含 GUI 离屏冒烟、诊断面板专项、车门开合像素漂移 ≤0.003% 比对）
- **嵌入式 GUI**：LVGL 8.4 移植（FSMC ILI9341 + 电阻触摸），控件树静态化 + 两态 LED 等车规风格约定
- **文档工程化**：任务书 → 验收用例 → 测试记录的证据链方法，40 条验收用例全部通过、未实测项如实标注

## 仓库结构

```
├── STM32/BodyCtrl        # 应用固件（Keil，0x08020000）：App/BSP/Core/LVGL/FreeRTOS
├── STM32/BodyLoader      # Bootloader 固件（Keil，0x08000000）
├── pc/                   # PySide6 上位机：src/（GUI/CLI/协议栈）+ tests/（107 条 pytest）
├── tools/flash.ps1       # 编译烧录脚本（含防全片擦除、装载地址校验）
├── CAN报文协议文档.md     # 0x180/0x181/0x182/0x700/0x708 + UDS DID/NRC + OTA 0x190/0x191
├── 测试记录.md            # 全部实测证据（验证总表 + 疑难问题排查档案）
├── Flash分区与链接脚本核对文档.md
├── D1_硬件核对文档.md     # 引脚/外设基线（含原理图勘误）
└── debug-ota-end-app-freeze.md  # 一次"上位机无响应"误诊的完整排查档案
```

## 快速开始

### 硬件连接

- 板：DC 电源座供电（SWD 供电 5V 轨不带电，TJA1050 不工作）
- CAN：适配器 GND/CANL/CANH → 板边绿色 3 孔接线端子；终端电阻 = 适配器拨钮 120R 档 + 板载 R23
- 波特率：全系统 1Mbps；调试用 J-Link SWD（断电实验前先拔 SWD 排线，防止倒灌供电）

### STM32 构建 + 烧录（Keil MDK 5.32 + J-Link，已实测）

```powershell
.\tools\flash.ps1              # 编译并烧录 Bootloader(0x08000000) + App(0x08020000)
.\tools\flash.ps1 -Target app  # 只更新 App
.\tools\flash.ps1 -DryRun      # 只编译+校验，不碰板
```

脚本内置防护：不调用 J-Link erase（V6.32i erase 会退化全片擦除）；hex 装载地址校验；中文路径经 Temp ASCII 镜像规避。

### PC 上位机（Python 3.13 + PySide6 6.12）

```powershell
pc\.venv\Scripts\python.exe -m pip install -r pc\requirements.txt    # 环境重建
pc\.venv\Scripts\python.exe pc\src\main_qt.py                        # SIM 离线模式
pc\.venv\Scripts\python.exe pc\src\main_qt.py --pcan                 # 物理总线模式
pc\.venv\Scripts\python.exe pc\src\cli.py --pcan status              # 诊断 CLI（did/dtc/ota/...）
pc\.venv\Scripts\python.exe -m pytest pc/tests -q                    # 107 条自动化测试
```

### OTA 全链演示

1. `cli.py --pcan ota <编译生成的 BodyCtrl.hex>` → 传输完成 → `READY_TO_INSTALL`
2. 按板 RESET → Bootloader 安装 → 新 App 自检启动 → `[OTA] CONFIRMED`
3. `cli.py --pcan did fw` 验证版本；未确认时复位 2 次自动回滚旧 App（O10/O11 实测）

## 验证口径

- 验收用例 40 条：**通过 40 / 未实测 0**（2026-11-24 收官），逐条证据见 [测试记录.md](测试记录.md) §19 表 A–E
- pytest 端到端回归 107 条全通过（离线模拟环境，不冒充硬件实测）
- 覆盖声明：掉电回滚以 O11 六路径 + O9 错误注入三路径实测为准，超出实测范围的场景不作无边界声明

## 已知边界与诚实声明

本项目 OTA **未实现数字签名**，SHA-256 仅作传输/存储完整性校验，不能防御恶意镜像、不能证明固件来源。本项目不声明"安全 OTA""来源可信""量产级""功能安全"。ISO-TP 多帧 / 会话控制 / 安全访问为设计外偏离，已在文档中如实标注。
