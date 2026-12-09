# Trofeo Vision 9.16″ USB 刷机、升级和恢复

适用设备为 **Thermalright Trofeo Vision 9.16″（1920 × 462）**。首次安装从原厂固件 `0416:5408` 开始。设备已经运行自主固件 `0416:540F` 时，直接走升级路径。其他尺寸和硬件型号需要单独验证。

## 安装刷机工具

刷机使用 `trofeo` 命令行工具。它只在刷机、升级、切回原厂和修改设置时用到；日常推流使用 [Trofeo Stream](https://github.com/yeiloo/trofeo-stream)，不需要命令行。

从 [Releases](https://github.com/yeiloo/trofeo-display/releases) 下载[发布文件](RELEASE_NOTES.md#下载文件)到同一个文件夹，在该文件夹打开终端。准备 Python 3.10 或更高版本，连接一块待刷设备，使用能传输数据的 USB 线，并退出 TRCC、USBLCDNEW 等可能占用接口的软件。

### Windows

```powershell
py -3 -m venv .venv
.\.venv\Scripts\Activate.ps1
python -m pip install ".\trofeo_display-1.2.0-py3-none-any.whl[stream]"
trofeo --version
trofeo list
```

如果 PowerShell 阻止激活脚本，可直接用 `.venv` 下的解释器和 `trofeo.exe`。先运行 `.\.venv\Scripts\python.exe -m pip install ".\trofeo_display-1.2.0-py3-none-any.whl[stream]"`，再用 `.\.venv\Scripts\trofeo.exe list`。

### macOS

```bash
python3 -m venv .venv
source .venv/bin/activate
python -m pip install "./trofeo_display-1.2.0-py3-none-any.whl[stream]"
trofeo --version
trofeo list
```

wheel 会自动装好 libusb，一般不需要另装。如果已经用 Homebrew 装过 `libusb`（`brew install libusb`），会优先使用它，此时它要和 Python 是同一架构：Apple Silicon 用原生 arm64 Python 和 `/opt/homebrew`，Intel Mac 的 Homebrew 位于 `/usr/local`。刷机和发帧只需要 USB 访问权限，不需要录屏或管理员权限。

两端的 `trofeo --version` 应显示 `trofeo 1.2.0`。源码安装时，在仓库根目录运行 `python -m pip install './host[stream]'`，示例位于 `host/examples/pixel_demo.py`。

## 1. 从原厂首次 USB 刷入

1. 校验下载的裸固件 `trofeo-vision-916-tdof-disp-1.2.bin`。macOS 运行 `shasum -a 256 trofeo-vision-916-tdof-disp-1.2.bin`。Windows 运行 `Get-FileHash .\trofeo-vision-916-tdof-disp-1.2.bin -Algorithm SHA256`。将输出与 `SHA256SUMS` 对照。
2. 运行 `trofeo list` 和 `trofeo probe`。应只看到一块目标原厂设备 `0416:5408`，并读到 `Checksum ... (OK)`。原厂参数页可能报告 `1920 x 599`，可视尺寸为 1920 × 462。
3. 运行 `trofeo ota trofeo-vision-916-tdof-disp-1.2.bin`。核对 SHA-256、`ARM vector: OK` 和 `AppPart1` 目标槽，输入 `YES`。写入过程中保持供电和 USB 连接。CLI 会自动附加原厂 LY 校验值，输入文件使用裸 `.bin`。
4. 等待设备重新枚举，运行 `trofeo list` 和 `trofeo open-info`。安装成功时，USB ID 变为 `0416:540F`，固件字段为 `TDOF-DISP-1.2`。面板应显示状态页，提示在倒计时内确认新固件。进度到 100% 只代表原厂报告完成写入，重启后的握手用于确认新固件可用。

### 确认本次启动

先运行发帧示例检查画面。若打开了亮度预览，关闭窗口后再运行 `trofeo open-confirm`。用 `trofeo open-info` 检查 `confirmed=True`。

确认之前，新镜像如果约 60 秒内没有收到有效的 USB 命令，或者没确认就重启了，会自动回到原厂。确认过一次后，镜像就是可信镜像：之后每次上电运行约 3 秒自动确认，不再需要电脑，屏幕可以只接电源或接 ESP32 使用。规则见[启动确认与回退](BOOT_AND_OTA.md#启动确认与回退011-起)。

### 显示示例并预览亮度

```bash
python pixel_demo.py
python pixel_demo.py --hold
python pixel_demo.py --frames 80 --fps 10
python pixel_demo.py --preview
```

第一条发送一帧（约 5 秒后自动回到状态页），第二条加上 `--hold` 可常驻该静图，第三条播放短动画并在停流约 5 秒后回到状态页。第四条打开亮度预览。连接自主固件时，拖动滑块可调节副屏的硬件背光，窗口打开期间预览画面保持常驻。未连接设备时，窗口仍可预览亮度。关闭窗口后，副屏保留最后应用的亮度，重启后恢复固件默认值。

如需全局调整或关闭停流自动回待机，可运行 `trofeo open-idle-timeout 5000`（毫秒）或 `trofeo open-idle-timeout 0`（关闭自动待机）。如需查看彩条校准图，运行 `trofeo open-pattern --vsync`。

预览窗口需要 Tkinter。运行 `python -m tkinter` 可检查。通过 Homebrew 安装的 Python 如缺少 Tkinter，可安装匹配版本的 `python-tk`，例如 Python 3.14 对应 `brew install python-tk@3.14`。[Python Tkinter 文档](https://docs.python.org/3/library/tkinter.html) · [Homebrew Python 3.14](https://formulae.brew.sh/formula/python@3.14)

## 2. 从自主固件通过 USB 升级

先运行 `trofeo open-info`，确认设备处于自主固件模式，再校验待升级的裸 `.bin`。升级命令会直接写入备用槽，运行前核对型号和 SHA-256，并保持 USB 供电。

```bash
trofeo open-ota trofeo-vision-916-tdof-disp-1.2.bin
```

设备校验并回读写入内容后重启。USB 重新出现 `0416:540F` 时，运行 `trofeo open-info` 检查固件版本。检查画面后确认新一次启动。

## 3. 按需切回原厂

```bash
trofeo open-reboot-stock
```

固件清理自主启动状态和启动标志并重启。等待 `trofeo list` 显示 `0416:5408`，再用 `trofeo probe` 确认原厂握手。`open-ota` 只用于将自主固件写入备用槽。切回原厂通过清除启动标志完成。

## 刷机异常时先看 USB ID

| 现象 | 处理方式 |
|---|---|
| `libusb could not be loaded` | 重新安装 wheel（会带上 `libusb-package`）。macOS 上如果装了 Homebrew `libusb`，确认它和 Python 是同一架构，可用 `python -c 'import platform; print(platform.machine())'` 查看 Python 架构。 |
| 系统和 `trofeo list` 都看不到设备 | 换数据线、直连 USB 端口，检查设备供电。Mac 可用 `ioreg -p IOUSB -l -w0` 查看系统是否枚举设备。 |
| 系统看到设备，CLI 无法打开 | 退出占用接口的软件，重新插入，确认只连接一块目标设备。macOS 若弹出配件连接提示，允许连接该设备。 |
| 上传后超时或 USB 断开 | 等待设备自行重启，再运行 `trofeo list`。按实际出现的 ID 选择 `probe` 或 `open-info`，确认当前固件后再决定是否重试。 |
| `0416:540F` 可读但画面异常 | 暂不确认启动，运行 `trofeo open-reboot-stock` 即可主动回退。 |
| 新固件无响应且超时后仍未回到原厂 | 等待写入过程结束后，尝试正常断电重上电。若设备始终没有 USB 响应，使用[单扇区硬件救砖](../tools/recovery/README.md)。 |

## 常见问题

**刷了开放固件以后，TRCC 还能用吗？**
不能同时使用。开放固件的 USB ID 和协议都与原厂不同，TRCC 和基于原厂协议的第三方软件都无法识别屏幕。运行 `trofeo open-reboot-stock` 切回原厂固件后，即可继续使用 TRCC；想再用开放固件时，重新运行 `trofeo ota`。

**原厂固件会被覆盖吗？**
不会。开放固件装在备用槽 `AppPart1` 中，原厂固件、Bootloader 和校准参数都会保留，详见[镜像和写入范围](#镜像和写入范围)。

**Trofeo Stream 能直接在原厂固件上用吗？**
不能。Trofeo Stream 只支持开放固件，检测到原厂固件时会提示先刷机。

**以后每次开机都要用命令行吗？**
不需要。首次确认后，固件每次上电都会自动确认，屏幕只接电源也能正常启动。命令行只在刷机、升级和修改设置时用到。

## 用 ESP32-S3 驱动

刷机和升级都在电脑上完成。刷好 1.2 并确认之后，屏幕就可以改接 ESP32-S3，接法、供电和注意事项见 [ESP32-S3 指南](ESP32.md)。

## 镜像和写入范围

| 区域 | 地址 | 用途 |
|---|---|---|
| 自主固件镜像 | `0x0B2000..0x131FFF` | `AppPart1`。0.11 起自升级上限 512 KiB，原厂 LY 更新仍可写满 1 MiB 槽 |
| 场景存储（预留） | `0x132000..0x1AFFFF` | 布局、图片和字库 |
| 自主固件设置 | `0x1B0000..0x1B0FFF` | 刷新率、开机亮度、待机超时 |
| 启动选择 | `0x1BF000..0x1BFFFF` | Bootloader 检查 `UPDATE_ALLOK` 标志以选择启动槽 |
| 自主启动记录 | `0x1C0000..0x1C0FFF` | 启动确认与软件回退状态 |

镜像为 ARM926EJ-S 小端裸二进制，链接和加载地址为 `0x00000000`，开头是 ARM 异常向量。发布构建将镜像补齐到 512 字节边界。安装、升级和恢复保留原厂 BootHeader、Bootloader、GP 分区表、App0、校准参数和 Flash OTP。完整格式见[原厂 Bootloader 与 LY OTA 协议](BOOT_AND_OTA.md)。
