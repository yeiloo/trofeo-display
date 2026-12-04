# Trofeo 自主固件 USB 发帧协议（TDOF）

本页说明 TDOF 的 USB 帧格式。RGB565 基础发帧兼容 `TDOF-DISP-0.4`，停流待机配置从 `0.5` 起可用，硬件 JPEG 从 `0.6` 起可用。首次安装使用原厂 `0416:5408` 的 USB 更新接口。[LY OTA 协议](BOOT_AND_OTA.md)

## USB 接口和事务

| 项目 | 值 |
|---|---|
| 自主固件 VID:PID | `0416:540F` |
| 配置与接口 | Configuration 1，Interface 0，Alt 0 |
| Bulk OUT | `0x09`，发送命令和载荷 |
| Bulk IN | `0x81`，读取回应 |
| 高速端点包长 | 512 字节 |

每次事务先向 Bulk OUT 发送一块完整的 512 字节命令头。若 `payload_len` 大于 0，再发送指定长度的载荷，长度按 512 字节对齐。最后从 Bulk IN 读取 64 字节回应。每个命令等对应回应再发下一个，检查 `cmd`、`seq` 和 `status`。

### 命令头

除 ASCII 字段外，所有多字节整数均为小端。未使用字段填零。

| 偏移 | 长度 | 内容 |
|---|---:|---|
| `0x00` | 4 | ASCII `TDOF`（`u32` 为 `0x464F4454`） |
| `0x04` | 2 | `cmd` |
| `0x06` | 2 | `flags` |
| `0x08` | 4 | `seq`，发送端递增 |
| `0x0C` | 4 | `payload_len`，单位为字节 |
| `0x10` | 16 | `arg0..arg3`，各 4 字节 |
| `0x20` | 480 | `inline_data`，本页命令填零 |

### 回应

| 偏移 | 长度 | 内容 |
|---|---:|---|
| `0x00` | 4 | ASCII `TDOR`（`u32` 为 `0x524F4454`） |
| `0x04` | 2 | 回显 `cmd` |
| `0x06` | 2 | `status`，`0` 为成功 |
| `0x08` | 4 | 回显 `seq` |
| `0x0C` | 16 | `val0..val3`，各 4 字节 |
| `0x1C` | 16 | 固件版本，ASCII，尾部补零 |
| `0x2C` | 4 | 能力位。位 0 硬件 JPEG，位 1 诊断读回，位 2 性能计数，位 3 `RECT_RAW`，位 4 `RECT_JPEG`，位 5 三缓冲，位 6 自绘仪表盘，位 7 USB 全速（64 B Bulk）支持，位 8 运行时设置（`GET_CONFIG`、`SET_CONFIG`、`REBOOT`、可信镜像自动确认），位 9 遵守[公开 API v1](#公开-api-v1015)（0.15 起）。 |
| `0x30` | 4 | 0.13 起：本次启动后被固件中止的 Bulk IN 发送次数（主机始终未收下的包）。更早版本为 0。 |
| `0x34` | 4 | 0.13 起：本次启动后 USB 自恢复（断开重连）次数。更早版本为 0。 |
| `0x38` | 8 | 保留 |

状态码 `1` 表示魔数错误，`2` 表示未知命令，`3` 表示参数错误，`4` 表示 DMA 接收失败，`5` 表示 Flash 写入、回读或标记操作失败，`6` 表示载荷校验失败，`7` 表示 JPEG 硬件解码失败或等待上一帧的 VSYNC 超时。

### 常用命令

| `cmd` | 名称 | 参数、载荷及回应 |
|---|---|---|
| `0x0001` | `PING` | `arg0` 传入令牌，`val0 = arg0 ^ 0xA5A55A5A`。`val3` 为本次启动后实际切换到 TFT2 的 JPEG 帧数。 |
| `0x0002` | `INFO` | `val0` 的高、低 16 位分别为可视宽、高。`val1` 为背光百分比和目标 FPS。`val2` 为启动序号和确认状态。`val3` 为原生帧的字节数。 |
| `0x0003` | `SET_BRIGHTNESS` | `arg0` 为 `0..100` 的硬件背光百分比。调节在当前运行中生效。 |
| `0x0004` | `SET_DISPLAY_CFG` | `arg0` 为目标 FPS，`arg1` 低 4 位为后续 RAW 帧像素格式（`0` RGB565，`8` VYUY）。`flags & 0x01` 将 `arg2` 设为停流待机超时（毫秒，`0..3600000`，默认 `5000`，`0` 关闭自动待机）；同时置位 `flags & 0x02` 时仅更新待机超时，不改 FPS 与格式。回应 `val2` 返回当前超时值。 |
| `0x0010` | `BULK_BENCH` | 接收测试载荷。`flags & 0x01` 请求计算字节累加和，结果在 `val1` 中。 |
| `0x0011` | `FRAME_RAW` | 发送一帧原生 RGB565，写入后缓冲并翻帧。`flags & 0x01` 计算累加和，`flags & 0x02` 等待 TFT2 VSYNC，`flags & 0x04` 保持当前静图不触发待机超时（USB 断开后仍按超时退回）。`val0` 为收到的字节数，`val1` 为可选累加和，`val3` 为提交的缓冲地址。 |
| `0x0012` | `FRAME_JPEG` | 发送已旋转并补边的原生 JPEG。`arg0` 为 JPEG 原始字节数，`payload_len` 为补齐到 512 字节后的长度，两者均最多 512 KiB。`flags & 0x01` 计算载荷累加和，`flags & 0x02` 在下一次 TFT2 VSYNC 翻帧，`flags & 0x04` 保持静图。`val0` 为收到的字节数，`val1` 为可选累加和，`val3` 为解码写入的扫描缓冲地址。 |
| `0x0013` | `TEST_PATTERN` | 绘制固件内置彩条校准图。`arg0 = 0` 为静态校准图，非零为动画步进。`flags & 0x02` 等待 VSYNC。0.15 起按保持静图处理：主机连着时一直显示，断开后按待机超时回到状态页。 |
| `0x0014` | `FILL` | `arg0` 为 16 位 RGB565 颜色。`flags & 0x02` 请求等待 VSYNC。显示规则同 `TEST_PATTERN`。 |
| `0x0020` | `READ_MEM` | `arg0` 地址，`arg1` 原始长度，成功后从 Bulk IN 读回 `val1` 字节。`val0` 为原始长度，`val2` 为地址。 |
| `0x0021` | `STATS` | 成功后从 Bulk IN 读出 `val0` 字节。`flags & 0x01` 在传输成功后清除帧计数。 |
| `0x0022` | `RECT_RAW` | 原生坐标 VYUY 局部矩形。`arg0 = x \| (y << 16)`，`arg1 = w \| (h << 16)`（`x` 与 `w` 须为偶数），`arg2` 为当前 `generation`，`flags & 0x01` 表示本帧首块。载荷为 `w * h * 2` 字节按 512 字节补零。 |
| `0x0023` | `PRESENT` | 提交本帧或查询缓冲年龄。`flags & 0x01` 仅查询；提交时 `arg0` 须等于当前 `generation`，`flags & 0x02` 等待 VSYNC，`flags & 0x04` 保持静图。回应 `val0` 为已提交/当前前缓冲地址，`val1` 为下一块后缓冲年龄（`EGL_EXT_buffer_age` 语义，`0` 表示需整帧），`val2` 为新 `generation`，`val3` 为下一块后缓冲地址。 |
| `0x0024` | `RECT_JPEG` | 原生坐标硬件 JPEG 局部矩形。`arg0`、`arg1`、`arg2`、`flags` 同 `RECT_RAW`，`arg3` 为未补零 JPEG 字节数。`x=0, w=544` 时硬件直解进帧缓冲；窄矩形（≤ 496 KiB 像素）先解到暂存区再按行写入。 |
| `0x0030` | `WIDGET_DATA` | 固件自绘仪表盘数据更新（单 512 B 命令包内联载荷，`payload_len = 0`）。`arg0` 为条目数（`1..8`），`inline_data` 为每项 48 B 的 `tdof_widget_item_t` 数组（控件编号、更新掩码、状态灯、配色、进度千分比、折线样本、标题与数值）。回应 `val0` 为重绘卡片数，`val1` 为提交缓冲地址，`val3` 为绘制耗时 tick。 |
| `0x0031` | `LAYOUT_SELECT` | 切换内置 VYUY 仪表盘布局：`arg0 = 0` 停用、`1` 横排四卡片、`2` 双宽幅+双紧凑卡片。`flags` 支持 `VSYNC` / `HOLD`。 |
| `0x0005` | `GET_CONFIG` | `val0` 位 0–7 为当前刷新档，位 8–15 为下次启动的刷新档，位 16–31 为当前标称 Hz。`val1` 低 16 位为当前背光，高 16 位为开机背光。`val2` 为待机超时（ms）。`val3` 低 16 位为启动状态：位 0 已确认，位 1 可信镜像，位 2 本次启动因回退清除了设置；高 16 位为当前 Bulk IN 包上限（字节）。 |
| `0x0006` | `SET_CONFIG` | `arg0` 为键，`arg1` 为值，`flags & 0x01` 写入 Flash；不写入时只改本次运行的值，刷新档必须写入。键 1 刷新档（`0` 48 Hz、`1` 55 Hz、`2` 60 Hz，重启后生效），键 2 开机背光（0–100，立即生效），键 3 待机超时（0–3,600,000 ms，立即生效），键 4 Bulk IN 包上限（64–512，步长 64，不可写入 Flash；0.15 起每次总线复位或重连后恢复为 512，主机每次打开设备都要重新设置，见下文）。回应 `val0`、`val1` 回显键值，`val2 = 1` 表示需要重启。 |
| `0x0025` | `IN_TEST` | 诊断用。`arg0` 为长度（1–16,384），`arg1` 为种子。回应后从 Bulk IN 发出 `(i × 7 + arg1) & 0xFF` 图案。 |
| `0x00F0` | `CONFIRM_BOOT` | 确认当前自主固件启动。成功时 `val1 = 1`。 |
| `0x00F1` | `REBOOT_STOCK` | 回应成功后切回原厂，等待 USB 重新枚举为 `0416:5408`。 |
| `0x00F3` | `REBOOT` | 回应后重启自主固件。可信镜像先确认本次启动。新装且未确认的镜像返回参数错误，先发 `CONFIRM_BOOT`。 |
| `0x00F2` | `SELF_OTA` | 发送裸固件，补齐到 512 字节边界，最大 512 KiB（0.10 及更早为 1 MiB）。`arg0` 为补齐后数据的 32 位无符号字节累加和。成功后重启。 |

### Bulk IN 包上限（0.11）

这块板子发出的单个 Bulk IN 包超过约 208 字节时，Mac 和 Windows 主机都可能拒收（报 `Input/Output Error`）。DMA 与 FIFO 两种发送方式表现相同，判断为板子或 PHY 的限制。日常命令的回应都是 64 字节，推流方向不受影响；只有 `STATS`、`READ_MEM` 等诊断读回会发长包。

用 `SET_CONFIG` 键 4 把 IN 包上限调小后，长回应被切成短包，主机须逐包读取。主机库打开设备时默认设为 64 字节并逐包重试；设环境变量 `TROFEO_IN_PACKET=512` 可恢复长包用于诊断。64 字节下读一帧 2 MiB 约 2.9 s，多次整帧读回零错误。

### USB 自恢复（0.13）

主机放弃一个 IN 包后，EP1 DMA 可能停在发送状态，堵住之后的应答和 Bulk OUT。固件的处理：

1. 一次 Bulk IN 发送 2 s 内未被主机收下，固件停止 EP1 DMA 并清空 FIFO，计入回应 `0x30` 的计数。
2. 当前命令结束后，设备主动断开 USB 300 ms 并重新初始化控制器，主机看到一次拔插后重新枚举，两端端点状态都从零开始。主机程序需要重新打开设备。计入回应 `0x34`。
3. 若 5 s 内没有收到总线复位（主机没有重新枚举），且本次启动已确认，固件经看门狗重启。未确认的镜像不重启，交给 60 s 回退原厂的机制处理。

主机在 2 s 内清端点后重读成功（偶发错误）不会触发重连。

### 速度判断与 EP0 诊断（0.14）

固件按 `0x3B8` bit 2 判断高速或全速，并据此回应配置描述符。这一位在高速链路上偶尔读到"全速"，单次读取会让部分枚举交出全速描述符：macOS 能照常通信，Windows 则在第一条命令后卡住（只写进 64/512 字节）。0.15 起每次总线复位后读 256 次取多数，然后锁定到下一次总线复位。

**EP0 厂商请求 `0x54`**（`bmRequestType 0xC0`，`wLength 64`）返回 64 字节诊断块。Bulk OUT 卡住时也能用。`wValue = 1` 时设备在回应后约 20 ms 断开并重新连接，`wIndex` 为下一个初始化方案，`0xFFFF` 表示不变。命令行：`trofeo open-usb-diag [--reattach] [--variant N]`。

| 偏移 | 内容 |
|---|---|
| `0x00` | ASCII `TDUD` |
| `0x04` | bit 0–7 版本 1，bit 8–15 初始化方案，bit 16 已锁定高速，bit 24 已配置 |
| `0x08` | 总线复位次数 |
| `0x0C` / `0x10` | 按高速 / 全速回应配置描述符的次数 |
| `0x14` | 速度采样不一致的次数 |
| `0x18` | 最近一次按全速回应时 `0x3B8` 的原始值 |
| `0x1C` / `0x20` | IN 失败次数，重连次数（含主机请求） |
| `0x24`–`0x38` | 实时寄存器：`0x3B8`、`0x3B4`、`0x080`、EP9 DMA 控制、EP9 Bulk 控制、DMA 中断状态 |
| `0x3C` | bit 0 Bulk OUT 进行中，bit 1 已完成未取，bit 16–31 IN 包上限 |

**主机兜底**：主机库打开设备时先发一条命令验证 Bulk OUT 和 IN（默认就是设 64 字节 IN 包）。失败时经 EP0 请求重连，再试，最多两次。旧固件不认这个请求，照常报错。设 `TROFEO_NO_USB_RECOVERY=1` 可关闭，用于观察原始故障。

**初始化方案**（易失，重启后回到 0）只用于诊断，不属于公开 API，以后可能移除。

| 位 | 含义 |
|---|---|
| bit 0 | 接上 D+ 后等 2 ms 再写 PHY 调校，两次写入之间读回 `0x024` |
| bit 1 | `UDC_CTRL[15:0]` 置 `0xFFFF`；0.13 及以前清零 |
| bit 2 | 沿用 0.13 的单次速度判断，仅作对照 |
| bit 3–4 | 写入 `0x3B4[1:0]` 的速度字段：`0` → 2（默认），`1` → 0，`2` → 1，`3` → 3 |

### 诊断读回和计时（0.7）

`READ_MEM` 允许在原生扫描缓冲内读连续 DDR 区间，地址须按 4 字节对齐，长度为 512 的整倍数。还允许读取 `0xD05001E0` 起的 4 字节扫描地址，或 `0xD05001F8` 起的 8 字节格式寄存器，寄存器回应补齐为 512 字节。DDR 传输每块至多 16 KiB。主机库的 `read_framebuffer` 可直接读整块扫描缓冲。

`STATS` 以 512 字节为单位返回。首块的前 32 字节是八个 `u32`，依次为 `TRS1` 魔数、Timer3 频率、当前 tick、已观测 VSYNC 数、已记录帧数、错误数、保留的样本数和 CP15 控制字。后接六个累计条目，每项是次数 `u32`、最大值 `u32` 和总 tick `u64`。其余补零。

样本从下一块开始，按从旧到新的顺序返回，最多 256 项。每项包含序号 `u32`、命令 `u16`、状态 `u16`，及六个 tick 耗时 `u32`，顺序为接收、准备、硬件解码、收尾、等待或提交扫描、命令到扫描切换总耗时。连续推流时上一帧的扫描等待可与下一帧的接收重叠。VSYNC 统计只计已采到的硬件事件。查看计数可运行 `trofeo open-stats`，`--trace` 附带原始样本。

## 公开 API v1（0.15）

能力位 9 置位的固件承诺下列行为，在以后的版本中保持兼容。电脑、ESP32 或其他主机只需依赖这一部分。

**传输**
- 设备 `0416:540F`，Configuration 1，Interface 0。Bulk OUT `0x09`，Bulk IN `0x81`。高速端点 512 B，全速端点 64 B。
- 每次事务：先发 512 B 命令头，再发载荷（如有），最后读 64 B 回应。一条命令收到回应后才发下一条。
- 每次打开设备后，先用 `SET_CONFIG` 键 4 设定 IN 包上限，推荐 64。设备重连或总线复位后该值会恢复为 512。
- USB 速度（高速或全速）向主机操作系统查询，不需要命令：libusb 的 `libusb_get_device_speed`（Python 主机库：`OpenTrofeoDevice.usb_speed`），macOS IOKit 设备属性 `UsbLinkSpeed`（480000000 为高速，12000000 为全速）。查不到时看 Bulk 端点包长：512 B 为高速，64 B 为全速。全速能用，但带宽只有高速的几十分之一，推流应提示用户。

**命令**

| 用途 | 命令 |
|---|---|
| 连接与查询 | `PING`、`INFO`、`GET_CONFIG` |
| 设置 | `SET_CONFIG`（键 1–4）、`SET_BRIGHTNESS`、`SET_DISPLAY_CFG`（仅待机超时） |
| 整帧 | `FRAME_RAW`、`FRAME_JPEG` |
| 局部刷新 | `RECT_RAW`、`RECT_JPEG`、`PRESENT`（含查询缓冲年龄） |
| 启动与升级 | `CONFIRM_BOOT`、`REBOOT`、`REBOOT_STOCK`、`SELF_OTA` |
| 恢复 | EP0 厂商请求 `0x54`，`wValue = 1`：设备断开后重新连接。用于 Bulk 无响应、但 EP0 仍应答的情况 |

**不承诺兼容**：`BULK_BENCH`、`READ_MEM`、`STATS`、`IN_TEST`、`TEST_PATTERN`、`FILL`、`WIDGET_DATA`、`LAYOUT_SELECT`，以及 EP0 诊断块中魔数以外的字段。它们用于诊断或实验，可能改变或移除。

**显示归属**
- 没有主机画面时显示状态页，内容包括等待主机、已连接（高速 / 全速）、新固件确认倒计时。
- 主机提交一帧（整帧，或局部刷新的 `PRESENT`）后，画面归主机所有。
- 停止提交超过待机超时（默认 5 s，`0` 为不超时），屏幕回到状态页。
- 带 `HOLD` 的帧在主机连着时一直保留，断开后再按超时退回。
- 只占用了缓冲但没有提交画面的命令（例如只做查询），超过默认超时后也会回到状态页。
- 状态页会写入后缓冲。屏幕回到状态页之后，主机的下一帧应整帧发送，不要沿用之前的脏区历史。

**兼容规则**
- 回应和诊断块只在末尾追加新字段，保留字节为 0。
- 未知命令返回状态 `2`。
- 新能力用新的能力位声明。

## 一帧如何摆放

用户画面是 1920 × 462 像素。自主固件的扫描缓冲为 544 列 × 1920 行，行优先，共 `544 × 1920 × 2 = 2,088,960` 字节（`0x1FE000`）。前 462 列用于可视像素，其余 82 列填零。连接后读取 `INFO.val3`，确认目标固件所用的原生帧大小。

逻辑画面左上角为 `(0, 0)`。协议原生映射将横屏图 `(x, y)` 顺时针旋转到竖向缓冲，写入 `native[x, 461 - y]`。每个像素以小端 `u16` 存储。红、绿、蓝分别占 5、6、5 位。前 462 列的坐标原点固定，行步长按设备报告的原生帧长度计算。

```python
rgb565 = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
byte_offset = (x * 544 + (461 - y)) * 2
```

## 上位机开发指引

固件开机和停流后显示内置待机页。`FRAME_RAW` 将发送端排好的像素写入后缓冲，再切换扫描缓冲。推流方向由发送端编码时决定，`INFO` 和 `SET_DISPLAY_CFG` 均无方向字段。[待机页绘制](../firmware/src/display.c) · [收帧实现](../firmware/src/proto.c)

### 硬件 JPEG

先检查 `get_info().supports_jpeg`。把 1920 × 462 图像按下面的方向规则旋转成 462 × 1920，贴到 544 × 1920 黑色画布左端，再编码为单扫描、8 位 baseline YCbCr JPEG。固件支持 4:2:0、4:2:2、4:4:4 输入，色差最终以 VYUY 4:2:2 扫描输出。JPEG 不可包含重启间隔或渐进扫描。`send_jpeg_frame(jpeg)` 负责按 USB 包长补零并默认启用 VSYNC。

启用 VSYNC 时，回应表示解码完成且帧已排队。设备在下一次 VSYNC 翻帧，并可同时接收下一张 JPEG。用 `PING.val3` 的增量核对实际 TFT2 翻帧数。Windows 桌面镜像可直接使用：

```powershell
trofeo open-mirror --jpeg --jpeg-quality 85 --jpeg-subsampling 4:2:0 --fps 0 --duration 12 --rotate 270 --vsync
```

实机性能见[验证记录](VALIDATION.md)。[JPEG 固件实现](../firmware/src/jpeg.c) · [Python 协议实现](../host/trofeo/open_protocol.py)

### 方向与像素编码

下表的角度是**协议角度**：`0°` 是协议原生映射，`180°` 与待机页同向，副屏横放时文字为正。两个角度的可视尺寸均为 `1920 × 462`。上位机界面应把正向画面标为 **0°** 并作为默认值，编码时再加上 180° 的面板补偿，即界面角度 `θ` 对应协议角度 `(θ + 180) mod 360`。在编码 RGB565 时应用一次该角度，并保存用户的界面角度。

| 上位机方向 | 横屏像素 `(x, y)` 的原生坐标 `[行, 列]` | NumPy 变换 |
|---|---|---|
| `0°` | `[x, 461 - y]` | `np.rot90(rgb565, k=-1)` |
| `180°` | `[1919 - x, y]` | `np.rot90(rgb565, k=1)` |

连接后读取 `INFO`。`val0` 提供可视宽高，`val3` 提供整帧字节数。当前固件每行容纳 544 个 16 位像素，前 462 列是可视区，后 82 列填零。把旋转后的像素写进可视列，再发送完整缓冲。这样两种方向的载荷均为 `2,088,960` 字节，旋转中心对应可视区。

以下函数接收一张已调整到 `1920 × 462` 的 Pillow 图像和 `INFO.val3`，返回 `FRAME_RAW` 的载荷。`rotation` 使用上表的角度。

```python
import numpy as np


def encode_landscape_rgb565(image, frame_bytes, rotation=180):
    width, height = 1920, 462
    stride, remainder = divmod(frame_bytes, width * 2)
    if image.size != (width, height) or remainder or stride < height or frame_bytes % 512:
        raise ValueError("Invalid image size or native framebuffer length")
    if rotation not in (0, 180):
        raise ValueError("Expected a landscape rotation of 0 or 180 degrees")

    rgb = np.asarray(image.convert("RGB"), dtype=np.uint16)
    red, green, blue = rgb.transpose(2, 0, 1)
    rgb565 = ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)
    native = np.zeros((width, stride), dtype="<u2")
    native[:, :height] = np.rot90(rgb565, k=1 if rotation == 180 else -1)
    return native.tobytes()
```

使用本仓库的 Python 协议库时，将 `dev.get_info().max_fb_bytes` 传入编码函数，再用 `dev.send_raw_frame(payload, wait_vsync=True)` 发送载荷。协议库检查回应的命令、序号和状态。[Python 协议实现](../host/trofeo/open_protocol.py)

Trofeo Stream 的「画面 → 方向」默认 `0°`，对应表中协议角度 `180°`。竖屏同理，界面 `90°` 对应协议 `270°`，界面 `270°` 对应协议 `90°`。Windows 的 `trofeo open-mirror` 用 `--rotate 270` 得到同一映射，它的参数以转换到竖向缓冲的角度计。`pixel_demo.py` 使用表中的 `0°` 映射，自建发送端可用上面的函数编码 `180°`。[镜像命令参数](../host/trofeo/cli.py) · [Python 发帧示例](../host/examples/pixel_demo.py)

### 实机验收

1. 枚举 `0416:540F`，读取 `INFO` 确认分辨率为 `1920 × 462`，并核对帧长度。记录发送端选用的角度。
2. 发送一张有正向文字和四个不同颜色角标的不对称画面。检查 `FRAME_RAW` 回应的 `status=0`、`val0` 等于发送的字节数，再在屏上核对文字方向、四角位置和边缘。
3. 使用默认 5 秒待机超时发送一帧，清除 `hold` 标志，然后停止发帧。观察待机页是否出现，并分别核对推流画面与待机页的文字方向。USB 应答用于确认发帧事务，屏幕观察用于确认方向。

## 停流与待机

发送 `FRAME_RAW` 后，面板持续扫描已提交的缓冲；当上位机停止发送新帧达到待机超时（默认 5 秒，按硬件 VSYNC 计数防闪烁）时，固件会在 VSYNC 时平滑切换回深色初始待机界面。若需要常驻单帧静图，可在 `FRAME_RAW` 中设置 `flags & 0x04`，或通过 `SET_DISPLAY_CFG` 将待机超时设为 `0`。动画由发送端控制送帧节奏。`INFO` 的目标 FPS 是固件配置值，实际送帧速度取决于 USB 传输和翻帧等待。吞吐测试使用 `BULK_BENCH`，整帧测试使用 `FRAME_RAW`。

[Python 发帧示例](../host/examples/pixel_demo.py) · [固件协议结构](../firmware/include/proto.h) · [Python 协议实现](../host/trofeo/open_protocol.py)
