# CAN 报文协议文档 — 车身控制器台架

> 权威定义声明：
> - 基础报文（0x180/0x181/0x182）以 **STM32 `App/can_proto.h`** 为唯一权威，PC 侧 `pc/src/can_protocol.py` 为镜像（两处必须同步修改）。
> - 诊断服务（0x700/0x708）以 **STM32 `App/diag_svc.h` 头注释协议表**为唯一权威，PC 侧编解码在 `can_protocol.py` 诊断段镜像。
> - 本文档为查阅用整理稿；若与上述头文件冲突，以头文件为准。

## 1. 报文 ID 总表

| ID | 方向 | 周期/触发 | DLC | 用途 |
| --- | --- | --- | --- | --- |
| 0x180 | ECU → PC | 500ms 周期 | 8 | 门/灯状态、模式、固件版本、健康 |
| 0x181 | ECU → PC | 500ms 周期（错相 250ms） | 8 | DTC 活动/已恢复掩码 + 累计次数 |
| 0x182 | PC → ECU | 事件 | 4 | 车身控制请求（含 ACK 即时回帧） |
| 0x700 | PC/诊断仪 → ECU | 事件 | ≤8 | UDS 诊断请求（单帧） |
| 0x708 | ECU → PC/诊断仪 | 事件 | ≤8 | UDS 诊断响应（单帧） |
| 0x190 | PC → ECU | OTA 升级时 | 1/8 | OTA 下行（BEGIN/DATA/SHA/END/ABORT，见 §4） |
| 0x191 | ECU → PC | OTA 应答 | 8 | OTA ACK（结果码 + 已收字节数，见 §4） |

波特率 500 kbps，Classic CAN，标准帧。

## 2. 基础报文字段

### 2.1 0x180 周期状态（DLC=8）

| 字节 | 字段 | 说明 |
| --- | --- | --- |
| b0 | 门掩码 | bit0=FL bit1=FR bit2=RL bit3=RR（1=OPEN） |
| b1 | 灯掩码 | bit0=转向L bit1=转向R bit2=双闪（1=ON） |
| b2 | 模式 | 0x01=本地模拟 0x02=CAN 受控（收到 0x182 且静默 <5s；**标记模式语义：受控不限制本地 LCD/按键输入**，任务书未规定的决策已定稿 2026-11-25） |
| b3 | 故障指示 | 0x00/0x01 |
| b4 | 固件主版本 | 当前 0x00 |
| b5 | 固件次版本 | 当前 0x03 |
| b6 | 健康 | 0x00=OK（有活动 DTC 时置非 0） |
| b7 | 滚动计数 | 0..255 循环 |

### 2.2 0x181 DTC 周期帧（DLC=8）

| 字节 | 字段 |
| --- | --- |
| b0 | 活动掩码（bit0..4 = D0..D4） |
| b1 | 已恢复掩码（bit0..4 = D0..D4） |
| b2 / b3 | D0 / D2 累计次数（饱和 255） |
| b4-b6 | 保留（0x00） |
| b7 | 滚动计数 |

**已知限制**：0x181 无"曾记录"字段，PC 无法从周期帧区分"未触发/已清除"——此缺口由诊断 0x19/0x02 通道解决（见 §3.4）。

### 2.3 0x182 控制请求（DLC=4）

| 字节 | 字段 | 说明 |
| --- | --- | --- |
| b0 | type | 0=门 1=转向 2=双闪 3=故障注入 4=清 DTC 5=Flash 注入（O9） |
| b1 | index | 门 0-3 / 转向 0-1 / 清 DTC=DTC 号或 0xFF=全部；type5 恒 0 |
| b2 | value | 0/1；**type5 时=W25Q 注入掩码 0x00-0x07** |
| b3 | seq | PC 侧滚动序号 |

ECU 经 vehicle_sm 请求队列裁决后即时回同格式 ACK 帧（value=ack 码，1=受理，3=参数拒绝如掩码>0x07，5=拒绝如活动 DTC 拒清）。

**type5 Flash 注入掩码（O9 受控测试，镜像 bsp_w25q128.h W25_INJ_\*；RAM 标志复位即清）**：

| 掩码 | 语义 | 用途 |
| --- | --- | --- |
| 0x00 | 解除全部注入 | 恢复正常 |
| 0x01 | 页编程返回失败（不碰总线，内容不变） | OTA DATA 写失败 → ERR_W25Q |
| 0x02 | 扇区擦除返回失败（不碰总线，内容不变） | OTA BEGIN 擦失败 → ERR_W25Q |
| 0x03 | 0x01+0x02 | OTA 全流程写/擦均失败 |
| 0x04 | 扇区擦除**真实执行本次擦除后**返回失败 | OTA#2 BEGIN 破坏暂存区旧镜像 → 复位测 Bootloader SHA 复验防御 |

CLI 命令：`flash-inject <on|off|write|erase|corrupt>`（on=0x03）。W25Q 失败同步触发 D3 FLASH_ERROR（5s 静默恢复，语义同 D2）。

### 2.4 DTC 编号表

| 编号 | 名称 | 触发条件 |
| --- | --- | --- |
| D0 | SIM_INPUT_FAULT | 故障注入（0x182 type3） |
| D1 | CAN_COMM_ERROR | 5s 无 0x182 帧静默（仅 CAN 受控模式；非锁存可反复触发，2026-11-25 接线实测） |
| D2 | CAN_RX_OVERFLOW | RX 队列溢出 |
| D3 | FLASH_ERROR | OTA 期间 W25Q 写/擦失败（2026-11-24 接线，5s 静默恢复；触发源=OTA BEGIN/DATA/END 的 ERR_W25Q 分支 + O9 注入） |
| D4 | OTA_IMAGE_ERROR | OTA 镜像校验失败（OTA 实现后生效） |

## 3. 诊断服务（0x700/0x708，有限 UDS 子集）

### 3.0 帧格式与限制声明

- **仅 Classic CAN 单帧（SF）**：byte0 为 PCI（低 4 位=载荷长度，高 4 位必须为 0），后接 1..7 字节载荷；帧尾填充字节忽略。**不实现 ISO-TP 多帧**，非 SF PCI 一律 NRC 0x13。
- 无会话控制（0x10）、无 ECUReset（0x11）、无 TesterPresent（0x3E）——收到未实现 SID 返回 NRC 0x11；0x10/0x3E 未实现返回 NRC 0x11。
- 无安全访问、无数字签名（最终交付在"未实现清单"声明）。
- 与 ISO 14229 的偏离：0x14 清 DTC 用 1 字节项目编号替代标准 3 字节 DTC 组；0x19/0x02 返回项目状态编码（非 ISO 状态位图）；不支持 ISO 状态掩码批量报告。
- 至多一个挂起清除请求，新请求覆盖旧挂起；0x14 响应为异步（经裁决队列，实测 10~20ms）。
- 500ms 内无响应视为超时（PC 端 DiagTimeoutError）。

### 3.1 0x22 读 DID

请求载荷：`[0x22, DID_hi, DID_lo]`（DLC=4）。
肯定响应：`[0x62, DID_hi, DID_lo, data...]`。

**DID 表**：

| DID | 名称 | data 长度 | data 格式 |
| --- | --- | --- | --- |
| 0x0100 | DOOR_STATE | 1 | 门掩码，同 0x180 b0 |
| 0x0101 | LIGHT_STATE | 1 | 灯掩码，同 0x180 b1 |
| 0xF100 | FW_VERSION | 2 | 主/次版本（当前 0x00 0x03） |
| 0xF101 | ECU_MODE | 1 | 0x01 本地 / 0x02 CAN 受控 |
| 0xF102 | CAN_STATS | 4 | tx_ok / rx_ok / rx_overrun / err_count（饱和 255） |
| 0xF103 | OTA_STATUS | 1 | 0x00=未实现（预留） |
| 0xF104 | HEALTH_STATE | 1 | 0x00=健康，0x01=有活动 DTC |

**实测示例**（板端回环）：

```
→ 0x700: 03 22 F1 00        （读固件版本）
← 0x708: 05 62 F1 00 00 03
→ 0x700: 03 22 F1 02        （读 CAN 统计）
← 0x708: 07 62 F1 02 14 14 00 00
→ 0x700: 03 22 99 99        （非法 DID）
← 0x708: 03 7F 22 31        （NRC 0x31 requestOutOfRange）
```

### 3.2 0x19 读 DTC 信息

**子功能 0x01 报告有记录 DTC 数量**（含已清除）：

```
请求: [0x19, 0x01]            → 0x700: 02 19 01
响应: [0x59, 0x01, count]     → 0x708: 03 59 01 01
```

**子功能 0x02 查询单个 DTC**（dtc_id 0..4）：

```
请求: [0x19, 0x02, dtc_id]    → 0x700: 03 19 02 00
响应: [0x59, 0x02, dtc_id, state, occur_cnt]
                              → 0x708: 05 59 02 00 05 00
```

**DTC 项目状态编码**（项目定义，非 ISO 位图）：

| 编码 | 名称 | 含义 |
| --- | --- | --- |
| 0x00 | NONE | 从未触发 |
| 0x01 | PENDING | 待确认（去抖中） |
| 0x02 | ACTIVE | 活动故障 |
| 0x03 | PENDING_RECOVER | 故障消失、恢复确认中 |
| 0x04 | RECOVERED | 已恢复未清除 |
| 0x05 | CLEARED | 已清除（次数归零，仍有"曾记录"痕迹） |

> 此编码可区分"未触发/已清除"，弥补 0x181 的缺口。

### 3.3 0x14 清除 DTC

```
请求: [0x14, dtc_id]          → 0x700: 02 14 00（dtc_id 0..4 或 0xFF=全部）
肯定: [0x54]                  → 0x708: 01 54
否定: [0x7F, 0x14, NRC]       → 0x708: 03 7F 14 22
```

- 清除语义：仅清除有记录的 DTC（RECOVERED → CLEARED，次数归零）；无匹配记录仍肯定响应（0x14 标准语义）。
- **活动/待确认/恢复中的 DTC 拒绝清除**（NRC 0x22）——必须经 vehicle_sm 队列裁决，禁止本地伪造成功。
- 清除后须重新读取 DTC 验证实际结果（ECU 端超时兜底 + PC 端 dtc_service 复读验证双重保障）。

### 3.4 否定响应

统一格式：`[0x7F, 请求SID, NRC]`（DLC=4）。

| NRC | 名称 | 触发条件 |
| --- | --- | --- |
| 0x11 | serviceNotSupported | 未知 SID（含未实现的 0x10/0x11/0x3E） |
| 0x12 | subFunctionNotSupported | 0x19 未知子功能 |
| 0x13 | incorrectMessageLengthOrInvalidFormat | 非 SF PCI / sf_len=0 / DLC < PCI 声明长度 |
| 0x22 | conditionsNotCorrect | 清除活动/待确认/恢复中 DTC |
| 0x31 | requestOutOfRange | 未知 DID / DTC 编号 ≥5 |
| 0x78 | responsePending | 裁决队列满（预留，实测未触发） |

### 3.5 验证状态

- ECU 板端回环：13/13 步通过（2026-11-19，含 0x22 四用例、0x19 两子功能、0x14 活动拒清全链路，RTT 日志存档）。
- PC 离线 SIM：pytest 68 项全过 + CLI 冒烟（2026-11-20）。
- **物理总线未验证**：USB-CAN 适配器到位后按任务书 §19 D 系列用例逐条记录。

## 4. CAN OTA 接收协议（0x190/0x191，本项目补充定义）

> 权威定义：STM32 `App/ota_task.h` 头注释（ECU 接收端实现 `App/ota_task.c`）。
> 分区/元数据权威：《Flash分区与链接脚本核对文档.md》§3/§4；固件安装（搬运/回滚）归 Bootloader，App 只负责接收入 W25Q 暂存区并写元数据。

### 4.1 下行 0x190（PC → ECU）

| 命令 | b0 | b1..b7 | DLC |
| --- | --- | --- | --- |
| BEGIN | 0x01 | b1..b4=镜像总长 LE32；b5..b6=固件版本 LE16；b7=0x00 | 8 |
| DATA | 0x02 | b1..b3=暂存区偏移 LE24；b4..b7=4 字节数据 | 8 |
| SHA | 0x05 | b1=段号 0..5；b2..b7=6B 摘要段（6 段 36B，ECU 取前 32B） | 8 |
| END | 0x03 | 无 | 1 |
| ABORT | 0x04 | 无 | 1 |

- DATA 的偏移是**暂存区内容区偏移**（内容区 = W25Q 暂存区基址 + 96B 头之后），从 0 起按序发送；尾包允许实际有效数据不足 4B（以 BEGIN 总长为准，超出部分忽略）。
- 发送顺序约定：BEGIN → DATA×N（每 8 帧停等 ACK）→ SHA×6 → END。

### 4.2 应答 0x191（ECU → PC，DLC=8）

| 字节 | 字段 |
| --- | --- |
| b0 | 回显命令码 |
| b1 | 结果码：0=OK 1=状态错 2=长度错 3=偏移错 4=SHA 不符 5=W25Q 写/擦失败（同步触发 D3 FLASH_ERROR） 6=元数据写失败 7=摘要段未收全 |
| b2..b5 | 已收字节数 LE32（DATA 应答时 = **连续覆盖水位**，见 §4.3；其余为 0） |
| b6..b7 | 保留 0x00 |

### 4.3 流控与幂等（2026-11-23 修订：连续水位口径）

- PC 每 8 帧 DATA（32B）停等一条 0x191 ACK；写入按偏移定位，同偏移重发写同值幂等（NOR 特性）。
- **ECU 侧 `已收字节数` 为连续覆盖水位**（不是已收最大偏移）：超前帧先写暂存区并在位图登记（不回 ACK），水位到位后连带推进。原因：bxCAN 在 RX FIFO/队列满时照样 ACK 但丢帧，CAN 层重传不会触发；高水位口径会把"洞"计成已收，END 长度够但 SHA 不符（实机踩坑见测试记录排查记录 2026-11-23）。
- **ACK 触发时机**：连续水位跨过 32B 窗口边界或到达 image_len 时回一次 ACK；重发重复帧（ACK 丢失后 PC 整窗重发）幂等重写并补发 ACK（水位不变）；超前帧登记暂不 ACK。
- **PC 端校验**：窗口 ACK 必须 `rx_bytes == 窗口末偏移` 才推进，否则忽略并整窗重发（重发帧把洞补上后 ECU 回匹配 ACK）。
- BEGIN 时 ECU 按本次镜像长度擦暂存区对应 4KB 扇区（现镜像约 204KB → 约 51 个扇区，阻塞秒级，PC 端 BEGIN ACK 超时需放宽）。
- END 时 ECU 对暂存区内容流式计算 SHA-256 与 PC 下发摘要比对，通过后写 STAG 暂存区头 + 元数据 READY_TO_INSTALL（seq+1，含 old_image_len=当前 App 链接符号实测长度）。**长度检查（rx == image_len）因连续水位口径等价于"无洞检查"**。
- ABORT 仅关闭接收会话，暂存区内容保留（下次 BEGIN 重擦）。
- 接收会话无超时中断：RECEIVING 停滞无害（Bootloader 对 RECEIVING 直接跳 App），PC 重发 BEGIN 即重开会话。

### 4.4 验证状态

- **ECU 侧**：编译 0 错（2026-11-20）；启动链实测（RTT `[OTA] no valid meta (first boot)`），接收协议本体未实测。
- **PC 侧（2026-11-20，SIM 离线回环）**：`ota_protocol/firmware/ota_service` + CLI `ota` 子命令完成；pytest 74 项全过；真实 App hex（208776 B）端到端下发 1s、ECU 回 OK。**SIM 不计入硬件验证**。
- **实机端到端未执行**：PC 0x190 发送 → W25Q 暂存 → 复位 → Bootloader 安装 → App 写 CONFIRMED，需 USB-CAN 适配器到位后按任务书 §19 记录。

