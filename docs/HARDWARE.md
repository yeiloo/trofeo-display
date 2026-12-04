# Trofeo Vision 9.16″ 硬件参考

本文记录 Thermalright Trofeo Vision 9.16″ 样机的硬件规格，以及当前固件使用的显示、USB 和闪存接口。实机测量条件和结果见[验证记录](VALIDATION.md)。

| 部件 | 规格与验证依据 |
|---|---|
| 主控与内存 | Generalplus GP328xxA 系列，ARM926EJ-S，小端。板载 DDR 为 8 MiB，已用于自主固件运行、双缓冲显示及 USB 自升级暂存。 |
| 面板 | AV092K5U，JD9365DA 驱动，使用四通道 MIPI DSI。自主固件已点亮面板并显示校准图。 |
| 可视范围 | 横屏 1920 × 462 像素。面板按 600 × 1920 时序扫描。Windows 实机校准图已检查左右方向及边缘。 |
| 背光 | PWM7 硬件背光，控制范围为 0%～100%。固件配置频率为 50 kHz。macOS 已验证通过 USB 调节并读回亮度。 |
| USB | USB 2.0 High-Speed，原厂固件 `0416:5408`，自主固件 `0416:540F`。两套协议均使用 Bulk OUT `0x09` 与 Bulk IN `0x81`。 |
| 闪存 | 主板 `U2` 为 PUYA P25D16SH，SPI NOR，容量 2 MiB，SOP-8，3.3 V。样机已读得 JEDEC ID `85 60 15`。 |

## 显示缓冲

每个扫描缓冲为 544 列 × 1920 行，共 2,088,960 字节（`0x1FE000`），可存放 RGB565 或 VYUY 4:2:2。两个缓冲分别从 DDR `0x00200000` 和 `0x00400000` 开始，各自位于独立的 2 MiB 扫描窗口。GP328xxA 的 JPEG 解码器位于 `0xD0700000`，可直接把 VYUY 写入后缓冲。主机发送端的坐标映射和字节序见[USB 发帧协议](USB_PROTOCOL.md)。

## 安装与恢复地址

| SPI Flash 地址 | 用途 |
|---|---|
| `0x010200` | 原厂 App0 的启动入口 |
| `0x0B2000..0x131FFF` | 自主固件镜像，自升级上限 512 KiB |
| `0x132000..0x1AFFFF` | 场景存储（预留） |
| `0x1B0000..0x1B0FFF` | 自主固件设置 |
| `0x1BF000..0x1BFFFF` | 启动标志扇区。清除该扇区后，完好的 Bootloader 会从 App0 启动。 |
| `0x1C0000..0x1C0FFF` | 自主固件的启动确认记录 |

硬件恢复前请核对 U2 丝印、JEDEC ID 和 3.3 V 电平。[启动槽与原厂 USB 更新协议](BOOT_AND_OTA.md) · [CH347 救砖指南](../tools/recovery/README.md)
