# RFIDino

基于 Arduino 的多功能 RFID/NFC 读写终端固件。

## 硬件组件 (Hardware Components)
- **微控制器**: Arduino Nano (ATmega328P)
- **RFID 模块**: RC522 (MFRC-522 芯片)
- **NFC 标签**: NTAG213 / NTAG215 (ISO 14443A)
- **反馈交互**:
  - LED 指示灯 (绿色)
  - 有源蜂鸣器
- **连接方式**: USB Type-C (串口通信)

## 接线图 (Wiring Diagram)

| 组件 | 引脚名称 | Arduino Nano 引脚 | 说明 |
| :--- | :--- | :--- | :--- |
| **RC522** | SDA (SS) | **D10** | 片选信号 (Chip Select) |
| **RC522** | SCK | **D13** | SPI 时钟 |
| **RC522** | MOSI | **D11** | 主出从入 |
| **RC522** | MISO | **D12** | 主入从出 |
| **RC522** | IRQ | - | 不连接 |
| **RC522** | GND | **GND** | 地线 |
| **RC522** | RST | **D9** | 复位 |
| **RC522** | 3.3V | **3.3V** | **警告：严禁连接 5V 电源，否则可能烧毁模块！** |
| **LED** | 正极 (+) | **D7** | 可选视觉反馈 |
| **Buzzer** | 信号脚 | **D6** | 可选音频反馈 |

## 软件设置 (Software Setup)
1. **安装 Arduino IDE**: 从 [arduino.cc](https://www.arduino.cc/en/software) 下载并安装。
2. **安装依赖库**:
   - 打开 Arduino IDE -> 工具 (Tools) -> 管理库 (Manage Libraries...)
   - 搜索 **"MFRC522"** (作者: GithubCommunity)
   - 点击 **安装 (Install)**。
3. **上传固件**:
   - 打开 `reader_terminal/reader_terminal.ino` 文件。
   - 开发板选择: `Arduino Nano`。
   - 处理器选择: `ATmega328P (Old Bootloader)` 或 `ATmega328P`。
   - 端口选择: 对应的 COM 端口。
   - 点击 **上传 (Upload)** 按钮。

## 串口协议 (Serial Protocol)
- **波特率**: 9600
- **输出格式**:
  - **UID**: `UID Tag: XX XX XX XX`
  - **卡片信息**: `[INFO] Detected Model: NTAG213 (User Mem: 144 bytes)`
  - **安全状态**: `[SEC] Security Status: Unprotected (Open)`
  - **完整数据**: `--- NTAG Content (Full Dump) ---` 随后是 Hex/ASCII 数据转储。
  - **NDEF 解析**: `--- NDEF Analysis ---`
    - **文本**: `[DATA] Content: ...`
    - **网址**: `[DATA] URI: https://...`
    - **Wi-Fi**: `[DATA] Wi-Fi Config Detected` (SSID, 密码)
    - **应用**: `[DATA] Package: ...`

## 串口指令 (写入模式)
通过串口监视器发送以下指令（需开启换行符 `\n` 或 `New Line`）即可向下一个触碰的标签写入数据。

| 指令 | 参数示例 | 说明 |
| :--- | :--- | :--- |
| `read` | - | 切换回读取模式 (默认) |
| `clean` | - | 格式化标签 (写入空 NDEF 消息) |
| `text` | `Hello World` | 写入文本记录 (语言: en) |
| `uri` | `https://example.com` | 写入 URI 记录 (自动识别 http/https/tel/mailto) |
| `aar` | `com.tencent.mm` | 写入安卓应用记录 (自动拉起 App) |
| `mime` | `text/vcard BEGIN...` | 写入 MIME 记录 (类型 + 数据) |
| `protect` | `12345678` (只写) <br> `AABBCCDD rw` (读写) | 设置密码保护。`rw` 选项表示同时禁止读取和写入。 |
| `unprotect` | - (需先 auth) <br> `12345678` (带密) | 移除密码保护（恢复为开放状态）。支持直接带密码参数。 |
| `auth` | `12345678` | 验证密码（用于临时访问受保护的标签）。 |
| `cancel` | - | 取消当前写入操作 (重置为读取模式) |
| `help` | - | 显示帮助信息 (可用指令列表) |

**循环重试模式**: 在任意写入指令（如 `text`, `uri`, `clean`）后附加 `loop` 参数，即可启用“失败自动重试”模式。读写器将持续尝试写入直到成功。
例如: `text 123456 loop`

**连续命令支持**: 可以在一行中发送多个指令，使用 `|` 符号分割。
例如: `auth 12345678 | text hello loop` (先进行密码验证，然后循环写入文本)

## 功能特性 (Features)
- **智能卡片识别**: 
  - 自动识别 **NTAG213 / NTAG215 / NTAG216** 型号及容量。
  - 识别 **Mifare Classic (M1)** 卡片（并提示需密码验证）。
- **安全检测**: 检测 NTAG 是否开启了密码保护或页面锁定。
- **增强型 NDEF 解析**: 
  - **文本**: 支持 UTF-8/UTF-16 编码解析。
  - **URI**: 支持自动展开常用前缀。
  - **MIME**: 针对 **Wi-Fi 配网**、**蓝牙配对**、**电子名片 (vCard)** 提供深度解析。
  - **AAR**: 识别安卓应用包名。
- **NDEF 写入**: 支持写入文本、链接、应用启动、MIME 数据及格式化功能。
