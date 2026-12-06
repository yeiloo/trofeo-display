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

Thermalright Trofeo Vision 9.16″ 是一块 1920 × 462 的长条副屏。原厂软件只能显示内置监控界面；刷入 **Trofeo Display 开放固件**后，电脑就能通过 USB 直接驱动屏幕，把桌面、视频、仪表盘，或你自己程序画出的内容推上去。

原厂固件始终留在芯片上。开放固件装入备用槽，未确认会自动退回原厂，之后随时也能一条命令切回去。

<p align="center">
  <img src="docs/images/demo.webp" alt="USB 刷机、60 FPS 局部刷新、ESP32-S3 直连驱动副屏" width="100%">
</p>

| 功能 | 说明 |
|---|---|
| 🎞 **硬件 JPEG 推流** | 整屏约 48 FPS（48 Hz 档），由副屏芯片硬件解码 |
| 🧩 **局部刷新** | 只发变化的矩形，三缓冲，适合仪表盘和小面积更新 |
| ⚙️ **屏幕设置** | 刷新率（48 / 55 / 60 Hz）、开机亮度与待机超时，直接保存在副屏中 |
| 🔌 **ESP32-S3 直连** | 1.2 起支持全速主机：ESP32-S3 用一根 OTG 线直连就能推画面，不需要电脑，见 [ESP32-S3 指南](#用-esp32-s3-驱动) |
| 🛟 **不怕刷坏** | 新固件 60 秒内未确认自动回原厂；支持 USB 自升级与 CH347 单扇区救砖 |
| 📖 **开放协议** | [公开 API v1](docs/USB_PROTOCOL.md#公开-api-v1015)：一页文档就能写出自己的上位机 |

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

## 五分钟刷机

```mermaid
flowchart LR
    PC["💻 Windows / macOS"] -->|"① 原厂 USB 升级 · 0416:5408"| APP1["备用槽<br/>开放固件"]
    PC -->|"② USB 推流 · 0416:540F"| APP1
    APP1 -->|"驱动面板"| LCD["Trofeo Vision<br/>1920 × 462"]
    APP1 -.->|"随时切回"| APP0["原厂固件<br/>保留在芯片上"]
```

1. 从 [Releases](https://github.com/yeiloo/trofeo-display/releases) 下载固件 `trofeo-vision-916-tdof-disp-1.2.bin`、命令行工具 `trofeo_display-1.2.0-py3-none-any.whl` 和 `SHA256SUMS`，按[刷机指南](docs/FLASHING.md#安装上位机)安装命令行工具，并确保电脑只连接了一块副屏。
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

- [公开 API v1](docs/USB_PROTOCOL.md#公开-api-v1015)：承诺长期兼容的命令与行为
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
- **提速**：发 JPEG（由副屏硬件解码），并且只发变化的矩形。

接线、实测帧率、主机程序要点和常见问题见 [ESP32-S3 指南](docs/ESP32.md)。想走 Wi-Fi 推流，可以直接用现成的 [ESP32-S3 Wi-Fi 桥](esp32/wifi_bridge/README.md)：它把电脑发来的协议转给屏幕，电脑端把 `OpenTrofeoDevice` 换成 `NetTrofeoDevice`，其余代码不用改。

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
