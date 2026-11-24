# 调试档案：OTA END 后 App 挂死（一次性，未复发）

- session: ota-end-app-freeze
- 日期: 2026-11-24
- 现象: 10:46 OTA END ACK 后 App 整体冻结——canTask/otaTask 停（RTT 统计冻结 tx=9557 rx=52057 diag=1 ota=52000；diag=1 说明收到诊断帧未处理）；uiTask/bodyTask 存活（LCD/LED 正常）；PC 侧 rx_frames=0 全静默。约 3 小时内 ~10 次满负载传输未复发。
- 证据渠道: RTT（JLinkRTTLogger，项目既有日志通道）+ J-Link halt 读寄存器 + 压力复现
- 规程注意: 涉及板子断电/烧录须拔 SWD 排线（倒灌坑）；RTT 取证用新会话

## 假设表
| # | 假设 | 状态 |
| --- | --- | --- |
| H1 | canTask xQueueSend(otaQueue) portMAX_DELAY 永久阻塞 | **否定（静态）**：ota_task.c:629 入队非阻塞满则丢 |
| H2 | otaTask 卡死 W25Q 忙等/SPI 异常路径 | 待证（但 END ACK 由 otaTask 发出=当时活着；otaTask 空闲本无周期打印，"其冻结"证据本就薄弱） |
| H3 | END SHA 流式计算 SPI 超时缺陷 | 待证（同上，权重降低） |
| H4 | SPI HAL_LOCK 死锁 | 待证 |
| H5 | 栈溢出破坏 TCB | 待证 |
| H6 | RTT BLOCK 模式打印阻塞 | **否定（静态）**：SEGGER_RTT_Conf.h:89 = NO_BLOCK_SKIP |
| H7 | canTask TX 等邮箱无界循环 | **否定（静态）**：can_app.c:110 AddTxMessage 非阻塞，失败计 tx_fail |
| H8 | **bxCAN TX 路径卡死**（邮箱塞死/半瘫）：RX 活（diag=1 证明 10:46:30 收到诊断帧并计数）但全部发送瘫痪；"App 挂死"是误诊（LED/LCD 正常=App 活；RTT"冻结统计"是 SKIP 饱和保留旧内容的假象） | **主嫌疑，待复现** |
| H9 | PC 侧假象（响应发出但 PCAN 半关闭态丢失） | 待证（复现后换新通道查 diag 计数可判） |

## 关键配置事实
- can.c: AutoBusOff=DISABLE（bus-off 闩锁）、AutoRetransmission=DISABLE（单次尝试失败进 tx_fail）
- ota_task.c:629 OTA 队列非阻塞入队；can_app.c RX 队列 ISR 端非阻塞
- RTT SKIP 模式：无 reader 时环形区饱和保留旧内容——RTT 陈旧快照≠任务冻结（重要取证教训）

## 进度（收官 2026-11-24 15:00）
- [x] 假设列出
- [x] 静态代码走读：H1/H6/H7 否定；H4 否定（ISR 只碰 CAN/TIM，UART 争用返回 HAL_BUSY 不阻塞）；H2/H3 全路径有界（SHA 读 ~80ms、超时齐备）
- [x] 复现实验 #1（14:43）：OTA→T+2s did fw ✓ →独行 25s→did fw ✓ —— 10:46 模式未复现；"独行 bus-off"分支证伪（PCAN 适配器疑在关闭后仍硬件层 ACK，TEC 不累积）
- [x] 插桩：stat 行增 txf（tx_fail 计数）—— 区分"任务冻结"vs"TX 通道瘫"；ESR/TSR 已有 5s 周期打印；插桩已烧录为常驻（tx=42 txf=0 验证生效）
- [x] 压力扫描 3 轮 PASS（OTA→立即诊断→独行 60s→诊断，第 4 轮因测试基建故障中止）
- [x] 证据分析 → 判定（见下）
- [x] 清理：RTT logger 停止；压力脚本/挂死 CLI 进程已杀；插桩保留（一次性不可复现问题的唯一未来取证手段）

## 最终判定（Evidence Gate）

| # | 假设 | 判定 | 证据 |
| --- | --- | --- | --- |
| H1 | OTA 队列满阻塞 canTask | REJECTED | ota_task.c:629 非阻塞入队满则丢 |
| H2/H3 | otaTask W25Q/SPI/END SHA 卡死 | REJECTED | END 链全有界；且 END ACK 由 otaTask 发出（当时存活） |
| H4 | HAL_LOCK 死锁 | REJECTED | ISR 只碰 CAN/TIM；UART 争用返回 HAL_BUSY |
| H5 | 栈溢出 | INCONCLUSIVE | 未复现无法验证；App 全活（LED）使其可能性很低 |
| H6 | RTT BLOCK 阻塞 | REJECTED | SEGGER_RTT_Conf.h:89 = NO_BLOCK_SKIP |
| H7 | TX 等邮箱循环 | REJECTED | AddTxMessage 非阻塞，失败计 tx_fail |
| H8 | bxCAN TX 通道瘫 | REJECTED | 实测寄存器健康（TSR bit31=1 邮箱空闲、TEC=12/REC=0）；14:53 "三邮箱全占"为瞬态（次抓已释放） |
| H9 | PC 侧假象 | **CONFIRMED（同类机制实测复现）** | 后台任务双生命令→两实例争抢通道→一个 CLI 在 DLL 层无限挂死（14:50:51 起 6min+，90s 超时失效）；且 RTT SKIP 饱和保留旧内容 = "冻结统计"取证假象 |

## 结论（progress_status: closed-inconclusive-on-original）

原始 10:46 事件定性为**大概率误诊**：
1. 用户现场观察 LED 1s 心跳 + LCD 正常 = App 全程存活（与"uiTask/bodyTask 存活"一致但无需任务级冻结解释）
2. RTT"冻结统计"不可信——SKIP 模式无 reader 时环形区饱和保留旧内容（本次调试实测证明）
3. did fw 无应答（10:46-11:10）最可能对应实测复现的 **PCAN 通道争用/半关闭态导致的上位机侧挂死**——ECU 侧零复现（3 轮压力 + 当日 13+ 次满载传输）

**无 ECU 侧修复项**。产出常驻诊断能力：stat 行 txf 字段（tx_fail 计数）——未来任何"挂死"现象下，RTT 一行即可区分任务冻结（tx 计数停）与 TX 通道瘫（txf 涨/ESR 异常）与总线死（rx 停）。next time 复现时先看 stat 行再下结论。
