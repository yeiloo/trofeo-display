# Trofeo Display 1.0 发布说明

适用设备：Thermalright Trofeo Vision 9.16″（1920 × 462）。固件 `TDOF-DISP-1.0`，Python 主机库与命令行 `trofeo-display 1.0.0`。

## 下载文件

| 文件 | 内容 |
|---|---|
| `trofeo-vision-916-tdof-disp-1.0.bin` | 裸固件，供 `trofeo ota`（从原厂安装）和 `trofeo open-ota`（升级）使用 |
| `trofeo_display-1.0.0-py3-none-any.whl` | Python 主机库和命令行 `trofeo`。安装 `[stream]` 可运行发帧示例 |
| `pixel_demo.py` | 发帧与动画示例，`--preview` 打开亮度预览 |
| `SHA256SUMS` | 以上文件的 SHA-256 |

桌面推流应用另见 [Trofeo Stream](https://github.com/yeiloo/trofeo-stream)。

## 1.0 包含

- **推流**：整帧 RGB565、硬件 JPEG（48 Hz 下约 48 FPS）、局部刷新（`RECT_RAW` / `RECT_JPEG` + `PRESENT`，三缓冲，缓冲年龄查询）。
- **设置**：刷新率 48 / 55 / 60 Hz、开机亮度、待机超时，保存在屏幕的 Flash 里。
- **状态页**：没有主机画面时显示当前状态（等待主机、USB 高速 / 全速、新固件确认倒计时），推流结束后按待机超时回到状态页。
- **升级与防砖**：USB 自升级；新镜像不确认就自动回原厂；确认过一次的镜像之后上电 15 秒自动确认，可脱离电脑运行。
- **USB 健壮性**：发送失败后自恢复，枚举时的速度判断改为多数判决，主机库打开设备时自动验证并在需要时请求重连。
- **公开 API v1**：能力位 9。电脑、ESP32 或其他主机只依赖[这一部分](USB_PROTOCOL.md#公开-api-v1015)即可。

## 验证范围

macOS 已完成 1.0 完整回归，见[实机验证记录](VALIDATION.md)。Windows 1.0 复测进行中，Windows 版推流应用会在复测通过后发布。

## 从 0.x 升级

运行 `trofeo open-ota trofeo-vision-916-tdof-disp-1.0.bin`，检查画面后运行 `trofeo open-confirm`。设置会保留。0.15 以前的固件也能被 Trofeo Stream 识别，但会提示升级。

## 从源码构建

见 [README](../README.md#从源码构建)。
