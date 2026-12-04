# 用 CH347 恢复 Trofeo Vision 原厂固件

当 Trofeo Vision 9.16″ 无法通过 USB 通信，且掉电重启与自动回退均未恢复原厂时，用 CH347 清除启动标志。Bootloader 下次上电时会选择芯片里已有的原厂 `App0`。这条恢复路径以原机 Flash、Bootloader 和 App0 完好为前提。

## 准备

- 使用支持 SPI 的 CH347、SOP-8 烧录夹、3.3 V 供电和 3.3 V 逻辑电平。核对烧录器模式、夹具引脚与 U2 的 1 脚方向。设备 USB 必须断开，避免两路供电。
- 目标主板的 `U2` 为 PUYA P25D16SH，容量 2 MiB，JEDEC ID 为 `85 60 15`。以芯片丝印和稳定的回读结果共同确认。保留原机 U2，原厂固件会使用该芯片的 Unique ID 与 OTP 数据。
- 随附脚本使用 64 位 Windows Python 和 WCH 的 `CH347DLLA64.DLL`。在 Windows 安装厂商 SPI 驱动，将 DLL 路径传给脚本。Mac 可用 USB 路径安装、升级和切回原厂。拆机救砖用 Windows 运行随附脚本。[WCH 官方驱动与 DLL](https://www.wch.cn/downloads/CH341PAR_ZIP.html)

## 检查、擦除、回读

1. 拔掉屏幕的 USB 供电。将夹具对准 U2 接好后，再给 CH347 上电。运行只读检查命令。连续两次读取应得到相同的 JEDEC ID 和标志页内容。若已有本机备份，保留原始文件和 SHA-256。

   ```powershell
   py -3 tools\recovery\ch347_clear_flag.py --dll C:\WCH\CH347DLLA64.DLL --inspect
   ```

   脚本默认使用 CS1。夹具接在 CS2 时，两条命令都加上 `--cs 2`。

2. JEDEC 不符、接触不稳或读数不一致时，先停在检查阶段。若标志头为 `UPDATE_ALLOK`，运行擦除命令，并核对提示中的地址后输入 `YES`。

   ```powershell
   py -3 tools\recovery\ch347_clear_flag.py --dll C:\WCH\CH347DLLA64.DLL --erase
   ```

3. 脚本会发送 `0x06`（使能写入），确认 WEL，然后发送 `20 1B F0 00`（单个 4 KiB 扇区擦除）。等待 WIP 清零后，逐段回读 `0x1BF000..0x1BFFFF` 并复查 JEDEC。成功条件为整扇区 4,096 字节均为 `0xFF`。擦除范围只有启动标志扇区。
4. 断开 CH347 供电并移除夹具，再给屏幕上电。运行 `trofeo list` 和 `trofeo probe`。出现 `0416:5408` 且握手校验通过即恢复成功。

如果只读检查已经显示标志头缺失，Bootloader 本应选择 App0。若设备仍无法启动，应检查供电、USB、Flash 连接和原厂区域完整性。保留原始芯片，避免整片擦除、写入其他设备的备份或改写 OTP。部分设备在硬件救砖后保留未确认的自主启动记录，重新安装时可能先触发一次软件回退。

启动选择逻辑、地址和标志页格式见[原厂 Bootloader 与 LY OTA 协议](../../docs/BOOT_AND_OTA.md)。
