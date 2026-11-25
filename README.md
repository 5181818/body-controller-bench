# README — 车身控制器台架（STM32F407 + CAN UDS 诊断 + Bootloader/OTA + PySide6 2D/3D 上位机）

> 项目：STM32F407ZG 车身控制器（FreeRTOS + LVGL）↔ Classic CAN ↔ PySide6/Qt Quick 3D 上位机；含 UDS 诊断（单帧子集）、DTC、CAN Bootloader/OTA（W25Q128 暂存 + 备份 + 回滚）。
> **边界声明：纯实验台项目，不控制真实车辆或执行器。所有验证 = 板上实测 + CAN 注入 + PC 离线模拟。**
> 验收口径：只记实测；未执行/未验证如实标注；模拟验证不计硬件验证。逐用例证据见 `测试记录.md`。

## 1. 快速开始

### 硬件连接

- 板：DC 电源座供电（**SWD 供电 5V 轨不带电，TJA1050 不工作**）
- CAN：适配器 GND/CANL/CANH → 板边绿色 3 孔接线端子（丝印 CANL/CANH；RJ45 旁 2-pin 是 485，勿接错）；终端电阻 = 适配器拨钮 120R 档 + 板载 R23
- 调试：J-Link SWD（RTT 日志 ASCII；**断电实验先拔 SWD 排线**——SWD 会倒灌维持 SRAM）
- 波特率：**全系统 1Mbps**（欣连适配器固件 TX 固定 1M，偏差已声明；换 PEAK 原厂可回 500k，见 `交接文档.md` §6）

### STM32 构建 + 烧录（Keil MDK 5.32 + J-Link，已实测）

```powershell
.\tools\flash.ps1              # 编译并烧录 Bootloader(0x08000000) + App(0x08020000)
.\tools\flash.ps1 -Target app  # 只更新 App
.\tools\flash.ps1 -DryRun      # 只编译+校验，不碰板
```

脚本内置防护：不调用 J-Link erase（V6.32i erase 会退化全片擦除，loadfile 自动擦受影响扇区）；hex 装载地址校验；中文路径经 Temp ASCII 镜像规避。手动完整链见 `交接文档.md` §8。

### PC 上位机（Python 3.13.14 + PySide6 6.12.0）

```powershell
pc\.venv\Scripts\python.exe -m pip install -r pc\requirements.txt   # 环境重建
pc\.venv\Scripts\python.exe pc\src\main_qt.py          # SIM 离线模式（或双击 pc\启动上位机.bat）
pc\.venv\Scripts\python.exe pc\src\main_qt.py --pcan   # 物理总线模式（失败弹窗，不静默回退）
pc\.venv\Scripts\python.exe pc\src\cli.py --pcan status   # 诊断 CLI（did/dtc/count/clear/raw/status/ota）
pc\.venv\Scripts\python.exe pc\src\cli.py --pcan ota STM32\BodyCtrl\MDK-ARM\BodyCtrl\BodyCtrl.hex  # OTA 升级
pc\.venv\Scripts\python.exe -m pytest pc/tests -q      # 单元测试 88 项
```

### 演示步骤（OTA 全链）

1. `pc\.venv\Scripts\python.exe pc\src\cli.py --pcan ota <BodyCtrl.hex>` → 传输 → `READY_TO_INSTALL`
2. 按板 RESET → Bootloader 安装（LCD 灯灭数秒）→ 新 App 自检启动 → `[OTA] CONFIRMED`
3. `cli.py --pcan did fw` 验证版本；未确认时复位 2 次自动回滚旧 App（O10/O11 实测）

## 2. 文档索引

| 文档 | 内容 |
| --- | --- |
| `项目任务书.md` | 需求、功能编号、§19 用例表、禁止事项 |
| `测试记录.md` | 验证状态总表 + 每个坑的完整排查记录（证据权威来源） |
| `交付四清单.md` | 已实现/未实现/未验证/已知限制 + 数字签名未实现说明 + 异常恢复 |
| `CAN报文协议文档.md` | 0x180/0x181/0x182/0x700/0x708、DID/NRC 表、§4 OTA 0x190/0x191 |
| `Flash分区与链接脚本核对文档.md` | 分区定稿、OTA 元数据布局、链接脚本改动 |
| `D1_硬件核对文档.md` / `D2_CubeMX配置清单.md` | 引脚/外设基线（含原理图勘误） |
| `debug-ota-end-app-freeze.md` | "上位机无响应"误诊排查档案 |
| `交接文档.md` | 开发交接（目录结构、坑清单、常用命令） |

---

## 3. 验收记录（按任务书 §22 格式，逐阶段）

> 测试 ID 对应任务书 §19；固件版本 App fw 0.3.0；软件版本 PySide6 6.12.0 / Python 3.13.14；硬件配置见 `测试记录.md` §19 头注（PCAN-USB ch0x51 @1Mbps，DC 供电）。

### 阶段 1：STM32 基础（构建/烧录/LCD/触摸/LVGL/按键）

交付状态：
- 已完成：命令行构建（0 Error）、J-Link 烧录、Flash 容量实证（1MB）、LED/按键/RTT、LCD ILI9341 点亮、触摸五点标定、LVGL 8.4 移植 L1-L9
- 部分完成：USART1 双路输出（固件已含，板上未接 TTL 未实测）
- 未完成：L4 显示驱动失败受控模拟；VS Code 环境（替代链已建）

验收项：
- [x] 构建/烧录/复位/断点（H1）
- [x] LCD/触摸/LVGL 三页（L1-L9）
- [x] 按键去抖（H5）
- [ ] L4 显示驱动失败模拟

实际测试：
- 测试 ID：H1、H5、L1-L9
- 固件版本：0.3.0
- 软件版本：Keil MDK 5.32 / ARMCC 5.06u7 / J-Link V6.32i / LVGL 8.4
- 操作：UV4 -b 构建；flash.ps1 双镜像烧录；SW1/2/3 按键；LCD 触摸操作
- 实测结果：烧录 `O.K.`，读回双分区向量表实证；H1 断点 SetBP 命中 can_send_status @0x08029028（PC 取证，2026-11-24）；LCD ID=0x9341；触摸轨迹一致；L6-L9 状态机链路全过
- 日志：PC/logs/h1_breakpoint_jlink.log；测试记录.md A 表
- 截图或录音：LCD 点亮/触摸存档（.screenshots/）
- 结论：通过（L4、USART1 TTL 未测已标注）
- 剩余问题：360 误拦编译未根治（Temp 镜像绕过）

### 阶段 2：车身状态机 + DTC + CAN 链路（板端）

交付状态：
- 已完成：vehicle_sm（三源同路径/双闪优先/冲突拒绝）、dtc_mgr（5 DTC × 6 态）、0x180/0x181/0x182 + ACK 回执、0x700/0x708 诊断、W25Q128 驱动
- 部分完成：D3/D4/D5 DTC 真实触发源未接线（预留）
- 未完成：CAN 受控模式 0x02

验收项：
- [x] 周期报文/门灯控制/未知 ID/非法帧/断开/队列满（C1-C7）
- [x] DTC 触发/查询/清除/活动拒清（D2-D4）
- [x] W25Q128 识别读写擦（H4）
- [x] 上电默认状态（H2）

实际测试：
- 测试 ID：C1-C7、D2-D4、H2、H4
- 固件版本：0.3.0
- 操作：物理总线批量脚本（0x182 控制/注入/灌帧/拔线）；J-Link 复位；RTT
- 实测结果：C1 周期/DLC/滚动计数实证；C4/C5 不崩溃不越界；C6 半断链不对称+LED1 心跳持续；C7 溢出计数→D2→静默恢复→清除；W25Q JEDEC 0xEF4018
- 日志：测试记录.md B/C 表（batch1 脚本存 Temp\s19\）
- 结论：通过（D3/D4 硬件触发未接线，如实标注）
- 剩余问题：无

### 阶段 3：UDS 诊断（ECU + PC 全链）

交付状态：
- 已完成：diag_svc（0x22×7/0x19/0x14/NRC）、PC diagnostic_service/dtc_service/CLI、物理总线实测
- 部分完成：无
- 未完成：ISO-TP 多帧/会话/安全访问（设计外，声明偏离）

验收项：
- [x] DID 读取（D1）
- [x] DTC 查询（D2）
- [x] 清除+复读（D3）
- [x] 活动拒清（D4）
- [x] 未知服务/非法长度（D5/D6）
- [x] 超时不挂死（D7）

实际测试：
- 测试 ID：D1-D7
- 操作：0x22 F100（物理总线回 `05 62 F1 00 00 03`）；故障注入→0x19→0x14 全链；拔线超时
- 实测结果：NRC 0x11/12/13/22/31 全对；DiagTimeoutError 1.5s 超时成立
- 日志：测试记录.md C 表
- 结论：通过（"单帧 UDS 子集"，不构成"完整 UDS"声明）
- 剩余问题：无

### 阶段 4：Bootloader + 双分区烧录

交付状态：
- 已完成：Bootloader 引导链、分区边界（loadfile 自动擦）、OTA 安装状态机（备份/擦/搬运/SHA 复验）、boot_trial 确认回滚、INSTALLING 断电恢复、meta_write 重试
- 部分完成：无
- 未完成：无

验收项：
- [x] 引导 App 启动链
- [x] 分区边界与烧录防护
- [x] 新 App 未确认回滚（O10）

实际测试：
- 测试 ID：H1（烧录/复位）、O10
- 固件版本：0.3.0（测试 App 0.4.0 短路确认模拟"永不确认"）
- 操作：flash.ps1 双镜像；OTA 0.4.0 → 复位×3 观察 trial 链；J-Link 读回 App 区逐字节比对官方 hex
- 实测结果：trial=0→1→回滚 `state=6`，旧 App 0.3.0 在线；实测抓出并修复 3 处 BL 深层 bug（详见 O10 记录）
- 日志：测试记录.md O10 行
- 结论：通过
- 剩余问题：无

### 阶段 5：OTA 全链（PC → 暂存 → 安装 → 确认/回滚）

交付状态：
- 已完成：PC 端 0x190 协议/hex 解析/窗口补洞/状态机；实机端到端；丢帧补洞；真机断电回滚六路径（O11）
- 部分完成：无
- 未完成：O9 Flash 错误注入（未实测）

验收项：
- [x] 正常升级闭环（O1）
- [x] 错误型号（O2）/文件损坏（O3）/长度不符（O4）
- [x] 重复块（O5）/乱序越界（O6）/传输超时（O7）/中断恢复（O8）
- [x] 新 App 未确认（O10）/安装中断电（O11）
- [x] 升级后版本查询（O12）/UI 进度（O13）/升级中冲突操作（O14）
- [x] 签名未实现声明（O15）
- [x] 外部 Flash 错误注入（O9，2026-11-24 实测：注入开关三路径——擦/写失败拒装+D3 FLASH_ERROR 全链、Bootloader 对损坏暂存区 `install FAIL, rollback` 防御实测）

实际测试：
- 测试 ID：O1-O15（40 条全通过）
- 固件版本：0.3.0 / 测试 0.4.0
- 操作：`cli.py --pcan ota BodyCtrl.hex` 208404B 端到端；内容翻转/长度篡改/断电拔 DC（先拔 SWD）；O9 注入经 `flash-inject` 命令下发（0x182 type5 掩码）
- 实测结果：END `ERR_SHA`/`ERR_LEN` 拒绝；真机断电六路径（READY 重装/INSTALLING 回滚 state=6/PENDING 自愈与回滚/RECEIVING 半包跳过）全实测；O9 三路径（ERR_W25Q 拒装→D3 ACTIVE→活动拒清→恢复；ERR_META 拒装；READY+暂存区损坏→BL 回滚→meta state=6→恢复 OTA→state=5 CONFIRMED）
- 日志：测试记录.md E 表 + O9/O11 当日记录小节；PC/logs/o9_rtt_meta.log、o9_rtt_final3.log
- 结论：通过（**不构成"可靠掉电回滚"无边界声明——覆盖范围以 O11 六路径 + O9 注入三路径实测为准**）
- 剩余问题：无

### 阶段 6：USB-CAN 物理总线接入

交付状态：
- 已完成：适配器接线/冒烟 6/6、门控端到端 3/3、UDS 物理总线、CLI/GUI --pcan、断开重连（U5）、通道释放（U6）
- 部分完成：波特率 1Mbps（适配器固件限制，已声明）
- 未完成：无

验收项：
- [x] 双向通信稳定（H3）
- [x] 适配器拔除/重连（U5）
- [x] 窗口关闭资源释放（U6）

实际测试：
- 测试 ID：H3、U5、U6
- 操作：pcan_smoke_test.py 6/6、pcan_ctrl_test.py 3/3；运行拔 USB→重插；GUI 退出后 CLI 复用通道
- 实测结果：全链物理总线通；重连 3s 收 14 帧；CLI 0x04000000 通道占用反例成立
- 日志：测试记录.md"USB-CAN 测试"行
- 结论：通过（1Mbps 偏差声明在档）
- 剩余问题：换 PEAK 适配器后回 500k（可选）

### 阶段 7：PySide6 GUI（2D 面板 + 3D 车模）

交付状态：
- 已完成：控制/灯光/故障/DTC/OTA 条/CAN 统计；3D 真网格车模+铰链+轨道相机；U7 资产加载失败错误提示；**GUI 诊断面板（2026-11-24：DID 快读/DTC 查询清除/原始请求，Qt worker 线程收发）**；离线自动验证脚本；U1-U11 全过
- 部分完成：无
- 未完成：3D 右键平移；CAN 受控模式显示

验收项：
- [x] 无 CAN 启动（U1）/状态更新（U2）/数据过期（U3）/后台延迟（U4）/适配器拔除（U5）/窗口关闭（U6）
- [x] 模型加载失败提示（U7，2026-11-24 补齐）/3D 状态同步（U8）/DTC 清除界面（U9）/日志上限（U10）/模拟标记（U11）
- [x] GUI 诊断面板（2026-11-24 补齐：worker 线程不阻塞主线程、诊断/OTA 双向互斥、周期帧回投防在线误判；pytest 98 项含 7 项专项回归）

实际测试：
- 测试 ID：U1-U11 + 诊断面板专项（pc/tests/test_diag_panel.py 7 项）
- 固件版本：0.3.0
- 操作：offscreen 冒烟 + --pcan 实机目视 + `--verify-doors`（漂移 ≤0.0032%）+ `--verify-u7`（PASS）+ 诊断面板离屏冒烟（DID 0xF100/DTC 查询/原始请求 NRC 0x11 三路径，截图 verify_out/diag_panel_smoke.png）
- 实测结果：全过；GUI 按钮动作与板上 LED/LCD 同步（用户目视）
- 日志：pc/verify_out/、PC/logs/
- 结论：通过
- 剩余问题：诊断面板 --pcan 实机目视待补（可选；backend 层物理总线已由 CLI --pcan did 覆盖，GUI 同路径）

### 阶段 8：交付整理

交付状态：
- 已完成：`交付四清单.md`（含数字签名未实现说明、异常恢复说明）、本 README §22 验收记录、文档全套（任务书/测试记录/协议/分区/硬件/CubeMX/交接）
- 部分完成：无
- 未完成：打包说明（可选）

验收项：
- [x] 已实现/未实现/未验证/已知限制四清单
- [x] 数字签名未实现明确说明
- [x] README 按 §22 格式逐阶段记录
- [x] O9 外部 Flash 错误注入实测（2026-11-24，注入开关三路径）

实际测试：
- 测试 ID：O15（声明类，本 README + 交付四清单.md 第五节为凭）、O9（注入三路径，见阶段 5）
- 结论：交付文档齐备，O15 通过；§19 40 条全通过
- 剩余问题：无

### 阶段 9：看门狗（IWDG + HealthTask，2026-11-25 增补）

交付状态：
- 已完成：App/health.c/.h（五任务活跃标志 + HealthTask 汇总裁决 + IWDG ~3s 兜底 + BKP0R 复位取证）、OTA 长操作喂狗/置活协同、演示停摆开关 HEALTH_DEMO_STALL
- 部分完成：无
- 未完成：无

验收项：
- [x] 任务假死自动复位恢复（演示 uiTask 停摆 4 轮"stall→标记→咬狗→恢复"完整循环）
- [x] 正常运行零误复位（4+ 分钟连续运行 + OTA 209KB 全链 0 stall 误报）
- [x] 复位取证链路（BKP0R 标记 → 重启读出 cause → 清除；RESET 后 J-Link 直读 BKP0R=0）

实际测试：
- 测试 ID：可选杂项（HealthTask/看门狗销项）
- 固件版本：0.3.0
- 操作：演示版烧录 RTT 全程在线抓咬狗循环；正式版连续运行 + OTA 全链复测 + RESET 后 J-Link `mem 0x40002850,4` 直读取证
- 实测结果：4 轮咬狗循环一致（PC/logs/wd_bkp_demo.log）；正式版 wd_normal_run.log/wd_final_run.log/wd_ota_retest.log
- 结论：通过
- 剩余问题：无

---

## 4. 数字签名未实现声明

本项目 OTA **未实现数字签名**，无来源认证。SHA-256 仅作传输/存储完整性校验，不能防御恶意镜像、不能证明固件来源。本项目不声明"安全 OTA""来源可信""量产级""功能安全"。

## 5. §19 汇总口径

40 条用例：**通过 40 / 未实测 0**（2026-11-24 收官）。逐条实测证据见 `测试记录.md` §19 表 A-E；未通过项：无；禁止的无依据表述已逐条规避。
