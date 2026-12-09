<h1 align="center">Trofeo Display</h1>

<p align="center">Thermalright Trofeo Vision 9.16″ 长条副屏的开放固件</p>

<p align="center">
  <a href="README.md">English</a> · <b>简体中文</b>
</p>

<p align="center">
  <a href="https://github.com/yeiloo/trofeo-display/releases"><img src="https://img.shields.io/github/v/release/yeiloo/trofeo-display?label=release&color=47E5BB" alt="Release"></a>
  <img src="https://img.shields.io/badge/firmware-TDOF--DISP--1.2-9BDFE2" alt="Firmware">
  <img src="https://img.shields.io/badge/host-Windows%20%7C%20macOS%20%7C%20ESP32--S3-6E86A8" alt="Host">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-31435E" alt="License"></a>
</p>

<p align="center">
  <img src="docs/images/hero.png" alt="开放固件 1.2 的屏幕状态页：USB 已以高速连接" width="100%">
</p>

**Trofeo Display** 是 Thermalright Trofeo Vision 9.16″（1920 × 462 长条副屏）的开放固件，刷进屏幕运行，不是电脑软件。它自带一套公开的 USB 协议，电脑可以直接把桌面、视频、仪表盘或自己程序画的内容推到屏幕上。

整屏硬件 JPEG 解码，48 Hz 下约 48 FPS；局部刷新在 60 Hz 下稳定 60 FPS；支持 0%～100% 硬件 PWM 背光调节。刷新率最高 60 Hz，但整屏 JPEG 解码约需 20.6 ms，跟不上 60 Hz，整屏推流建议用 48 Hz。

原厂固件始终保留：开放固件装在备用槽，未确认会自动回原厂，也可以随时一条命令切回。

<p align="center">
  <img src="docs/images/demo.webp" alt="USB 刷机、60 FPS 局部刷新、ESP32-S3 直连驱动副屏" width="100%">
</p>

| 功能 | 说明 |
|---|---|
| 🎞 **硬件 JPEG 推流** | 整屏约 48 FPS（48 Hz），副屏芯片硬件解码 |
| 🧩 **局部刷新** | 只发变化的矩形，三缓冲，60 Hz 下稳定 60 FPS |
| ⚙️ **屏幕设置** | 刷新率 48 Hz、55 Hz、60 Hz，开机亮度，待机超时，保存在副屏中 |
| 🔌 **ESP32-S3 直连** | 1.2 起支持全速主机：ESP32-S3 用一根 OTG 线直连就能推画面，不需要电脑，见 [ESP32-S3 指南](#用-esp32-s3-驱动) |
| 🛟 **不怕刷坏** | 新固件 60 秒内未确认自动回原厂；支持 USB 自升级与 CH347 单扇区救砖 |
| 📖 **开放协议** | 开放固件的 USB 协议文档完全公开，见[公开 API v1](docs/USB_PROTOCOL.md#公开-api-v1015)；照着一页文档就能写出自己的上位机 |

## 固件和上位机的区别

这块屏的软件分两层，两层之间通过 USB 协议通信：

- **固件**运行在屏幕的芯片里，决定屏幕能接收什么、接收多快、怎样显示。本项目替换的就是这一层。
- **上位机**运行在电脑或 ESP32 上，负责生成画面并发给屏幕。原厂的 TRCC、各种第三方监控软件和 Trofeo Stream 都属于这一层。

市面上已有不少第三方上位机，支持 Windows、macOS 和 Linux。这些软件替代的是 TRCC，屏幕里运行的仍是原厂固件，所以速度和功能都受原厂协议限制。本项目替换的是屏幕里的固件，通信协议也随之改变，区别如下：

| | 原厂固件 | 开放固件（本项目） |
|---|---|---|
| USB ID | `0416:5408` | `0416:540F` |
| 可用的上位机 | TRCC，以及基于原厂协议的第三方软件 | Trofeo Stream、`trofeo` 命令行与 Python 库、你自己写的程序、ESP32-S3 |
| 传输方式 | 只能发送整帧 JPEG，单帧不超过 500 KiB | 整帧 JPEG，或只发送变化的矩形（JPEG 或 RGB565） |
| 整屏帧率 | 约 24 FPS（本项目实测） | 约 48 FPS（本项目实测） |
| 屏幕刷新率 | 固定 48 Hz | 可选 48 Hz、55 Hz、60 Hz |
| 亮度调节 | 背光亮度不变，只能把画面本身压暗 | 硬件 PWM 调节背光，0%～100% |
| ESP32-S3 直连 | 不支持 | 1.2 起支持 |
| 协议文档 | 未公开 | 公开（[公开 API v1](docs/USB_PROTOCOL.md#公开-api-v1015)），开放固件以后的版本保持兼容 |

> [!IMPORTANT]
> 原厂和开放固件这两套软件不能混用。刷入开放固件后，TRCC 和第三方上位机都无法识别屏幕；反过来，Trofeo Stream 和本项目的工具只支持开放固件。想换回原厂软件时，运行 `trofeo open-reboot-stock` 切回原厂固件即可。原厂固件始终保留在芯片上。

## 组成与用法

| 组件 | 用途 | 什么时候用 |
|---|---|---|
| 固件 `trofeo-vision-916-tdof-disp-1.2.bin` | 刷进屏幕的开放固件 | 首次刷机，以及之后升级 |
| `trofeo` 命令行（`trofeo_display-1.2.0-py3-none-any.whl`） | 刷机、升级、切回原厂和修改屏幕设置；也是编程用的 Python 库 | 刷机和升级；编写自己的程序 |
| [Trofeo Stream](https://github.com/yeiloo/trofeo-stream) | 桌面应用（独立仓库），可把副屏用作扩展显示器，或推送框选的屏幕区域 | 日常使用，无需写代码 |
| [ESP32-S3 指南与示例](docs/ESP32.md) | 开发指南、可复用的 USB 驱动、Wi-Fi 桥例程 | 用 ESP32-S3 驱动屏幕 |

根据用途选择：

- **只想显示 CPU、温度等监控数据**：用原厂固件配合 TRCC 或第三方软件即可，无需刷机。
- **想推送桌面或视频，或需要更高帧率**：按照[刷入开放固件](#刷入开放固件)的步骤操作。刷机只需做一次，约 5 分钟。之后日常使用只需打开 Trofeo Stream，不再需要命令行。
- **想编写自己的程序**：刷机后使用 [Python 库](#写自己的上位机)，或用任何语言按开放固件的[公开 API v1](docs/USB_PROTOCOL.md#公开-api-v1015) 实现。
- **想用 ESP32-S3 驱动**：先用电脑刷入 1.2。画面由 ESP32 上的程序生成，你需要用 ESP-IDF 按 USB 协议编写这个程序，接线、推荐的发画面方式和可复用的驱动见 [ESP32-S3 指南](docs/ESP32.md)。

## 屏幕上会看到什么

没有电脑推流时，副屏会显示状态页，列出当前连接状态、固件版本和刷新率。刚刷入新固件后，确认倒计时也显示在这里。

<p align="center">
  <img src="docs/images/standby-status.gif" alt="状态页动画：等待主机、确认倒计时、USB 高速已连接" width="100%">
</p>

开始推流后，屏幕画面由电脑接管；停止推流超过待机超时（默认 5 秒），副屏会自动回到状态页。

## 配套应用：Trofeo Stream

想把电脑桌面推到副屏，不需要写代码。[**Trofeo Stream**](https://github.com/yeiloo/trofeo-stream) 可以把副屏变成一块扩展显示器，或者直接框选屏幕上的任意区域推上去。

<p align="center">
  <a href="https://github.com/yeiloo/trofeo-stream">
    <img src="https://raw.githubusercontent.com/yeiloo/trofeo-stream/main/docs/images/app-macos.png" alt="Trofeo Stream macOS 应用" width="80%">
  </a>
</p>

## 刷入开放固件

> [!WARNING]
> 本项目只在 Thermalright Trofeo Vision 9.16″（1920 × 462）上验证过。据第三方项目记录，Trofeo Vision 11.3″ 等型号也使用原厂 USB ID `0416:5408`，刷机工具目前无法区分，请勿刷到其他型号上。
>
> 上面的兼容承诺只针对开放固件自己的协议。厂家如果改了硬件（屏幕、芯片、Flash 布局）或原厂的升级方式，开放固件需要重新适配才能安装和运行。

```mermaid
flowchart LR
    PC["💻 Windows / macOS"] -->|"① 原厂 USB 升级 · 0416:5408"| APP1["备用槽<br/>开放固件"]
    PC -->|"② USB 推流 · 0416:540F"| APP1
    APP1 -->|"驱动面板"| LCD["Trofeo Vision<br/>1920 × 462"]
    APP1 -.->|"随时切回"| APP0["原厂固件<br/>保留在芯片上"]
```

1. 从 [Releases](https://github.com/yeiloo/trofeo-display/releases) 下载固件 `trofeo-vision-916-tdof-disp-1.2.bin`、命令行工具 `trofeo_display-1.2.0-py3-none-any.whl` 和 `SHA256SUMS`，按[刷机指南](docs/FLASHING.md#安装刷机工具)安装命令行工具，并确保电脑只连接了一块副屏。
2. 运行 `trofeo probe`，确认原厂 USB ID 为 `0416:5408`，且握手显示 `Checksum ... (OK)`。
3. 运行 `trofeo ota trofeo-vision-916-tdof-disp-1.2.bin`，核对镜像信息后输入 `YES`。副屏重启后会显示状态页和确认倒计时。
4. 运行 `trofeo open-confirm` 确认本次启动。之后每次上电，固件运行几秒就会自动确认，无需再连接电脑。
5. 打开 [Trofeo Stream](https://github.com/yeiloo/trofeo-stream)，或运行 `python pixel_demo.py` 发送第一帧画面。

> [!TIP]
> 第 4 步之前如果出了任何问题，什么都不用做：约 60 秒后副屏会自动切回原厂固件。

## 升级与恢复

| 当前状态 | 操作 | 成功标志 |
|---|---|---|
| 原厂固件 `0416:5408` | `trofeo ota <固件.bin>` | 重启后出现 `0416:540F` |
| 开放固件 `0416:540F` | `trofeo open-ota <固件.bin>` | `trofeo open-info` 报告新版本 |
| 想切回原厂 | `trofeo open-reboot-stock` | 重启后出现 `0416:5408` |
| 新固件未确认 | 什么都不用做 | 约 60 秒后回到原厂 |
| USB 完全无响应 | 用 CH347 擦除启动标志扇区 `0x1BF000` | 重新上电后原厂握手成功 |

详见：[刷机与故障处理](docs/FLASHING.md) · [CH347 救砖](tools/recovery/README.md) · [启动槽与原厂升级协议](docs/BOOT_AND_OTA.md)

## 写自己的上位机

协议很简单，一页纸就能讲完：先发 512 字节命令头，再发数据，最后读 64 字节回应。下面几行 Python 就能把一张图片推到副屏并保持显示：

```python
import io
from PIL import Image
from trofeo.open_protocol import OpenTrofeoDevice

picture = Image.open("picture.png").convert("RGB").resize((1920, 462))
native = Image.new("RGB", (544, 1920))                  # 屏幕原生的竖向缓冲，可视区为左侧 462 列
native.paste(picture.rotate(90, expand=True), (0, 0))   # 横放时画面正向
jpeg = io.BytesIO()
native.save(jpeg, "JPEG", quality=85)

with OpenTrofeoDevice() as dev:
    dev.send_jpeg_frame(jpeg.getvalue(), hold=True)     # hold：一直显示，直到断开
```

- [公开 API v1](docs/USB_PROTOCOL.md#公开-api-v1015)：开放固件以后的版本都保持兼容的命令与行为，固件升级后上位机不用修改
- [上位机开发指引](docs/USB_PROTOCOL.md#上位机开发指引)：画面方向、像素编码、实机验收
- [Python 实现](host/trofeo/open_protocol.py) · [发帧示例](host/examples/pixel_demo.py)

## 用 ESP32-S3 驱动

1.2 固件也支持只有全速 USB 的主机，ESP32-S3 用一根 OTG 线就能直接驱动副屏，不需要电脑。协议和电脑上完全一样，只是带宽不同。

| | 电脑 | ESP32-S3 |
|---|---|---|
| USB 速度 | 高速，480 Mb/s | 全速，12 Mb/s |
| Bulk 包长 | 512 B | 64 B |
| 实际可用带宽 | 约 40 MiB/s | 约 0.9 MiB/s |
| 整屏 JPEG | 约 48 FPS | 每帧 18 KB 左右以内可到 48 FPS，44 KB 时约 20 FPS |

- **固件**：直连需要 `TDOF-DISP-1.2` 或更高；1.0 只能经 USB 2.0 集线器连接。
- **主控**：ESP32-S3，使用芯片自带的 USB OTG 口（GPIO19/20），建议带 PSRAM。ESP32-C3、C6 和经典 ESP32 没有 USB 主机控制器。
- **供电**：多数开发板在主机模式下不往外供 VBUS。用外部 5 V 电源同时给两块板供电，例如带供电口的 OTG 一分二线；屏幕电流实测之前，按 2 A 以上准备。
- **程序**：副屏不运行你的代码，画面由 ESP32 生成后按 USB 协议发送。可以直接复用 Wi-Fi 桥里的 USB 驱动 `tdof_usb.c`。
- **发画面**：第一帧发整屏 JPEG，之后用 `RECT_JPEG` 只发变化的区域；`RECT_RAW` 原始像素只用于极小的区域。屏幕不能存放你的图片和字体，内容都要由 ESP32 绘制。

接线、实测帧率、发画面的步骤、屏幕自带的绘制能力和常见问题见 [ESP32-S3 指南](docs/ESP32.md)。想走 Wi-Fi 推流，可以直接用现成的 [ESP32-S3 Wi-Fi 桥](esp32/wifi_bridge/README.md)：它把电脑发来的协议转给屏幕，电脑端把 `OpenTrofeoDevice` 换成 `NetTrofeoDevice`，其余代码不用改。

## 文档

| 文档 | 内容 |
|---|---|
| [刷机指南](docs/FLASHING.md) | 安装命令行、首次刷入、升级、切回原厂、故障处理 |
| [USB 协议](docs/USB_PROTOCOL.md) | 命令格式、公开 API v1、帧布局、上位机开发 |
| [启动与原厂升级](docs/BOOT_AND_OTA.md) | Flash 布局、启动标志、LY 升级协议、确认与回退规则 |
| [硬件参考](docs/HARDWARE.md) | 面板、USB、背光、Flash |
| [ESP32-S3 指南](docs/ESP32.md) | 接线与供电、USB 全速、帧率、常见问题 |
| [实机验证](docs/VALIDATION.md) | 实机测试结果和已知限制 |
| [发布说明](docs/RELEASE_NOTES.md) | 各版本的变化、下载文件 |

## 从源码构建

编译固件需要 [Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads) 中的 `arm-none-eabi-gcc`：

```bash
python firmware/build.py --toolchain-bin <工具链>/bin --name trofeo-vision-916-tdof-disp-1.2
python firmware/tests/run_host_tests.py
python -m pip install build && python -m build --wheel --outdir dist host
```

使用 15.3 版本工具链从本仓库源码构建的镜像，与发布文件的 SHA-256 完全一致。

## 许可与免责声明

本项目以 [Apache License 2.0](LICENSE) 开源。这是一个独立的第三方项目，与 Thermalright（利民）无官方关联，不包含也不分发任何原厂固件。刷入第三方固件存在风险，操作前请务必核对硬件型号、镜像校验值与恢复方式，相关风险由使用者自行承担。
