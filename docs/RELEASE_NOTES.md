# Trofeo Display 发布说明

## 1.2

适用设备：Thermalright Trofeo Vision 9.16″（1920 × 462）。固件 `TDOF-DISP-1.2`，Python 主机库与命令行 `trofeo-display 1.2.0`。只用电脑的用户也建议升级：启动保护更不容易误回原厂。1.1 只在内部测试，没有单独发布，它的改动都包含在 1.2 中。

### 下载文件

| 文件 | 内容 |
|---|---|
| `trofeo-vision-916-tdof-disp-1.2.bin` | 裸固件，供 `trofeo ota`（从原厂安装）和 `trofeo open-ota`（升级）使用 |
| `trofeo_display-1.2.0-py3-none-any.whl` | Python 主机库和命令行 `trofeo`。安装 `[stream]` 可运行发帧示例 |
| `pixel_demo.py` | 发帧与动画示例，`--preview` 打开亮度预览 |
| `partial_showcase.py` | 60 FPS 局部刷新演示，`--host <IP>` 经 ESP32 Wi-Fi 桥推送 |
| `SHA256SUMS` | 以上文件的 SHA-256 |

### 变化

- **ESP32-S3 可以直连**：只支持全速 USB 的主机（如 ESP32-S3）用一根 OTG 线直连就能识别屏幕，不再需要集线器。原因是 USB PHY 不再写原厂的 `0x13B`，保持芯片默认值 `0x119`；电脑上的高速连接不受影响，macOS 和 Windows 均已实测。接法与注意事项见 [ESP32-S3 指南](ESP32.md)。
- **Wi-Fi 推流**：新增 ESP32-S3 Wi-Fi 桥例程（`esp32/wifi_bridge`）和主机库里的 `NetTrofeoDevice`，电脑经 Wi-Fi 把画面推给接在 ESP32 上的屏幕。另附 60 FPS 局部刷新演示 `partial_showcase.py`（`--host` 走 Wi-Fi）。
- **上电顺序不再有讲究**：新增 USB 枚举看门狗。主机复位了总线却迟迟没有完成配置时（例如屏幕先上电、ESP32 后上电，或两边同时重启），屏幕会自己断开再重新接入；连续 3 次仍失败，可信镜像自动重启一次。已经连好的连接不受影响。
- **启动保护更宽松**：确认过的镜像上电约 4 秒（主循环 3 秒）自动确认，原来是 15 秒；连续两次启动中途断电也不会退回原厂。不用电脑回原厂的方法改为：连续三次上电后 3 秒内断电，第四次上电进入原厂。

### 从 1.0 升级

运行 `trofeo open-ota trofeo-vision-916-tdof-disp-1.2.bin`，检查画面后运行 `trofeo open-confirm`。设置会保留。主机库同步升级到 1.2.0（`pip install` 新的 wheel）。

### 验证范围

macOS、Windows 和 ESP32-S3 的测试结果见[实机验证记录](VALIDATION.md)。

---

# 1.0 发布说明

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

macOS 已完成 1.0 完整回归。

## 从 0.x 升级

运行 `trofeo open-ota trofeo-vision-916-tdof-disp-1.0.bin`，检查画面后运行 `trofeo open-confirm`。设置会保留。0.15 以前的固件也能被 Trofeo Stream 识别，但会提示升级。

## 从源码构建

见 [README](../README.zh-CN.md#从源码构建)。
