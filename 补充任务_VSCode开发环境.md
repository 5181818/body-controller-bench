# Agent 补充任务：使用 VS Code 开发与验证项目

## 1. 目的与适用范围

使用 VS Code 作为统一的代码编辑、终端、测试、调试和 Git 工作区，覆盖：

- STM32F407ZG Bootloader 和应用固件
- Python 后端、诊断和 OTA 工具
- PySide6、QML 和 Qt Quick 3D 界面
- 文档、测试记录和项目配置

职责保持不变：

- STM32：车身控制、CAN、诊断、DTC 和 Bootloader
- Python：USB-CAN、协议、状态模型和 OTA 后端
- PySide6/QML/Qt 3D：桌面监控界面
- QML：不得直接访问 USB-CAN、解析原始 CAN 或实现 OTA 协议

VS Code 是开发环境，不代表固件或硬件功能已经验证。

---

## 2. Agent 执行规则

1. 修改前检查仓库现有工程、构建脚本、依赖文件和目录。
2. 优先沿用 CubeMX、STM32CubeIDE、CMake 或 Makefile 工程。
3. 不覆盖已有链接脚本、芯片配置和调试配置。
4. 不推测硬件引脚、芯片容量、Flash 地址、波特率或电平。
5. 工具链、Qt 和调试器未确认时，写入待确认项，不得自行猜测。
6. 构建、烧录、测试和硬件验证结果必须分别记录。
7. 未连接硬件时不得声称 CAN、Flash、烧录或 OTA 测试通过。
8. 不得把编辑器语法提示当作编译器或硬件验证结果。
9. 不提交私钥、令牌、密码、个人绝对路径或敏感数据。
10. 新增配置需在 README 中说明用途、依赖和验证方式。

---

## 3. 推荐目录结构

```text
vehicle-body-control/
├── .vscode/
│   ├── extensions.json
│   ├── settings.json
│   ├── tasks.json
│   └── launch.json
├── docs/
│   ├── AGENT_VSCODE.md
│   ├── hardware/
│   ├── protocols/
│   └── tests/
├── hardware/
├── stm32/
│   ├── bootloader/
│   └── application/
├── pc/
│   ├── src/
│   ├── qml/
│   ├── tests/
│   ├── requirements.txt
│   └── README.md
├── scripts/
├── test-results/
└── README.md
```

保留仓库现有布局，不得仅为了符合示例而移动大量文件。

---

## 4. 推荐 VS Code 扩展

根据实际功能安装：

- Python
- Pylance
- Python Debugger
- C/C++
- CMake Tools，项目使用 CMake 时
- Cortex-Debug，调试器和工具链确认后使用
- STM32 VS Code 扩展，项目实际支持时使用
- QML/Qt 语言支持
- GitLens，可选
- Markdown All in One，可选
- Mermaid 预览，可选

扩展不等于已安装：

- Python
- Qt/PySide6
- Arm GCC 工具链
- STM32Cube 工具
- J-Link 软件
- USB-CAN 驱动
- 兼容的调试器驱动

不得声称扩展支持所有操作系统、Qt 版本或调试器。

---

## 5. Python 和 PySide6 环境

### 5.1 版本记录

在 README 中记录：

- Python 版本
- PySide6 版本
- Qt 版本
- 操作系统
- USB-CAN 适配器型号及驱动
- 已验证和未验证平台

使用仓库声明的版本，不依赖未记录的全局包。

### 5.2 虚拟环境

Windows：

```powershell
cd pc
python -m venv .venv
.\.venv\Scripts\Activate.ps1
python -m pip install --upgrade pip
pip install -r requirements.txt
```

Linux/macOS：

```bash
cd pc
python3 -m venv .venv
source .venv/bin/activate
python -m pip install --upgrade pip
pip install -r requirements.txt
```

如果使用 `pyproject.toml`，使用对应项目配置，不维护互相冲突的依赖清单。

### 5.3 QML 与 Qt Quick 3D

必须：

- 确认 Qt Quick 3D 模块可用
- 记录实际 PySide6 和 Qt 版本
- 使用项目实际资源和启动入口
- 测试 3D 模型和纹理加载
- 模型加载失败时显示错误并保持面板可用
- 不因编辑器语法高亮声称 QML 已运行
- QML 不直接解析 CAN 或实现 OTA
- 工作线程不得直接修改 QML 对象
- 在 Qt 主线程之外执行网络、CAN、诊断和 OTA 等等待操作
- 关闭窗口时停止后台任务并释放 CAN 资源

---

## 6. STM32 开发

Agent 必须确认实际工程类型：

- STM32CubeIDE
- CMake
- Makefile
- 其他现有工程形式

不得为了让 VS Code 显示一个按钮而重建工程或替换 CubeMX 配置。

构建前确认：

- MCU 完整型号
- 内部 Flash 容量
- ARM 工具链版本
- HAL 和 CMSIS
- FreeRTOS
- 链接脚本
- 向量表偏移
- 构建目录
- 调试器配置
- Bootloader 和 App 地址
- 目标设备供电

未具备工具链时，只报告缺少依赖和未能构建，不得报告构建成功。

### 6.1 烧录前确认

- J-Link 连接方式
- SWD 接线
- MCU 型号
- Bootloader/App 分区
- 链接脚本
- Flash 容量和扇区
- 当前命令会擦除哪些区域
- 是否可能覆盖持久化升级状态
- 调试器和目标电压是否兼容
- 已准备恢复方式

不得执行未经核实的整片擦除。

---

## 7. `.vscode/tasks.json`

任务只调用仓库实际存在的脚本或已确认命令。

建议任务：

- Python：运行测试
- Python：启动模拟界面
- Python：启动硬件界面
- STM32：构建 Bootloader
- STM32：构建 App
- 文档一致性检查
- 日志目录清理

要求：

- 工作目录正确
- 脚本存在
- 平台限制明确
- 不把烧录设为默认构建任务
- 不把硬件任务标为离线可运行
- 不提交占位命令并声称已验证
- 复杂命令封装到 `scripts/`

示例任务不得直接视为可用，除非对应脚本实际存在：

```bash
python -m pytest
python -m pc.src.main_qt
cmake --build build
```

具体模块路径和构建目标必须与仓库一致。

---

## 8. `.vscode/launch.json`

### 8.1 Python

Python 调试配置必须确认：

- 使用项目虚拟环境解释器
- 入口模块存在
- 工作目录正确
- 模型和 QML 路径正确
- 模拟模式和硬件模式明确区分
- 默认配置不未经确认即占用 USB-CAN
- 断点可以进入实际入口

### 8.2 STM32

STM32 调试配置必须确认：

- 调试器类型
- OpenOCD 或 J-Link 配置
- ELF 文件
- MCU 型号
- SWD 接线
- 复位策略
- 下载范围
- Bootloader/App 地址
- 实际硬件连接

未验证前，配置只能标记为“待硬件验证”。

---

## 9. 模拟模式和硬件模式

### 模拟模式

- 不连接 USB-CAN
- 模拟门、灯、DTC、CAN 和 OTA 状态
- 界面明确标记“模拟数据”
- 用于界面、状态模型和线程测试
- 不计入硬件验证记录

模拟场景至少包括：

- 门和灯变化
- DTC变化
- CAN统计变化
- 在线和离线
- 数据过期
- 诊断超时
- OTA阶段变化
- OTA错误
- 模型加载失败
- 界面关闭

### 硬件模式

- Python 后端独占 USB-CAN
- 使用 STM32 实际报文和诊断响应
- 实际标记适配器断开和 ECU 过期状态
- 无硬件时不得伪装为在线
- 切换方式和启动参数写入 README

---

## 10. 测试要求

VS Code 集成终端或任务运行测试时记录：

- 完整命令
- 环境
- Python、PySide6 和 Qt 版本
- 固件版本
- 软件版本
- 测试日期
- 日志路径
- 硬件是否参与
- 通过、失败或未执行
- 实测结果
- 剩余问题

至少覆盖：

- 状态快照字段和 schema_version
- CAN 报文编码和解码
- DID解析
- DTC触发、恢复和清除
- OTA块号、偏移、重复块和乱序
- 固件长度和型号校验
- SHA-256校验
- 模拟数据源
- Qt桥接线程安全
- 状态过期
- 模型加载失败
- 窗口关闭和资源清理
- CAN断线和诊断超时
- 日志上限
- OTA中止和重连

硬件测试不得使用模拟测试代替。

---

## 11. Git 和工作区清理

检查 `.gitignore`，排除：

- `.venv/`
- `__pycache__/`
- `.pytest_cache/`
- 覆盖率和测试临时文件
- VS Code本机配置
- STM32构建产物
- 临时日志
- 临时固件
- 私钥和令牌
- 用户本地绝对路径
- 未许可的模型资源

提交前检查：

- 无私钥、令牌、密码或账号信息
- 无无关生成文件
- 无大型二进制临时文件
- QML资源和许可说明完整
- README与实际命令一致
- 新配置可在干净环境中建立

---

## 12. 测试记录格式

在 README 或 `docs/tests/` 中记录：

| 项目 | 状态 | 记录要求 |
|---|---|---|
| VS Code工作区打开 | 通过/失败/未执行 | 操作系统和版本 |
| Python环境创建 | 通过/失败/未执行 | Python版本和命令 |
| 依赖安装 | 通过/失败/未执行 | 安装命令和结果 |
| 单元测试 | 通过/失败/未执行 | 命令和摘要 |
| Qt/QML启动 | 通过/失败/未执行 | Qt版本和日志 |
| 模拟界面 | 通过/失败/未执行 | 操作步骤和结果 |
| STM32构建 | 通过/失败/未执行 | 工具链和命令 |
| J-Link/SWD调试 | 通过/失败/未执行 | 接线和实际结果 |
| USB-CAN测试 | 通过/失败/未执行 | 波特率和日志 |
| OTA升级 | 通过/失败/未执行 | 固件、步骤和日志 |

只有实际执行且达到预期时才能标记通过。

---

## 13. README 开发环境章节

主 README 必须包含：

- 支持或已验证操作系统
- VS Code版本要求
- 推荐扩展
- Python版本
- PySide6/Qt版本
- 虚拟环境命令
- 依赖安装命令
- Python测试命令
- 模拟界面启动命令
- 硬件界面启动命令
- STM32构建命令
- 烧录和调试前置条件
- USB-CAN适配器设置
- 常见错误
- 固件和软件版本
- 未验证平台和工具限制
- 已知问题和恢复步骤

文档命令须与仓库实际代码一致。未验证命令明确标记为“待验证”。

---

## 14. 阶段交付汇报格式

```text
开发环境：
- 操作系统：
- VS Code版本：
- Python版本：
- PySide6/Qt版本：
- STM32工具链版本：

完成内容：
- ...

实际执行：
- 命令：
- 结果：
- 日志或测试文件：

硬件验证：
- 已验证：
- 未验证：
- 原因：

已知问题：
- ...

下一步：
- ...
```

不得把“VS Code无红线提示”作为：

- 固件编译成功
- J-Link烧录成功
- CAN通信成功
- Flash读写成功
- OTA升级成功
- 回滚成功
- 硬件测试通过
