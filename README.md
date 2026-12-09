<h1 align="center">Trofeo Display</h1>

<p align="center">Open firmware for the Thermalright Trofeo Vision 9.16″ bar display</p>

<p align="center">
  <b>English</b> · <a href="README.zh-CN.md">简体中文</a>
</p>

<p align="center">
  <a href="https://github.com/yeiloo/trofeo-display/releases"><img src="https://img.shields.io/github/v/release/yeiloo/trofeo-display?label=release&color=47E5BB" alt="Release"></a>
  <img src="https://img.shields.io/badge/firmware-TDOF--DISP--1.2-9BDFE2" alt="Firmware">
  <img src="https://img.shields.io/badge/host-Windows%20%7C%20macOS%20%7C%20ESP32--S3-6E86A8" alt="Host">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-31435E" alt="License"></a>
</p>

<p align="center">
  <img src="docs/images/hero.png" alt="The display's status page on open firmware 1.2: USB connected at high speed" width="100%">
</p>

**Trofeo Display** is open firmware for the Thermalright Trofeo Vision 9.16″, a 1920 × 462 bar display. It runs on the display, not on your computer, and brings a public USB protocol so your computer can push your desktop, video, dashboards, or anything your own program draws.

Full-screen hardware JPEG decoding at about 48 FPS (48 Hz); partial refresh at a steady 60 FPS (60 Hz); 0–100% hardware PWM backlight. The panel goes up to 60 Hz, but a full-screen JPEG takes about 20.6 ms to decode, too slow for 60 Hz, so use 48 Hz for full-screen streaming.

The stock firmware stays on the chip: the open firmware lives in the spare slot, falls back to stock if unconfirmed, and switches back anytime with one command.

<p align="center">
  <a href="https://youtu.be/5cOJkcLtldk"><img src="docs/images/demo.webp" alt="Flashing over USB, partial refresh at 60 FPS, and an ESP32-S3 driving the display directly" width="100%"></a>
  <br>
  <a href="https://youtu.be/5cOJkcLtldk"><b>▶ Watch the full video on YouTube</b></a>
</p>

| Feature | What you get |
|---|---|
| 🎞 **Hardware JPEG streaming** | About 48 FPS full-screen at 48 Hz, decoded in hardware |
| 🧩 **Partial refresh** | Send only changed rectangles, triple-buffered, a steady 60 FPS at 60 Hz |
| ⚙️ **On-device settings** | Refresh rate (48, 55, or 60 Hz), boot brightness, and standby timeout, saved on the display |
| 🔌 **Direct ESP32-S3 link** | Since 1.2, full-speed hosts work too: an ESP32-S3 drives the display over a single OTG cable, no computer needed. See the [ESP32-S3 guide](#drive-it-from-an-esp32-s3) |
| 🛟 **Hard to brick** | Unconfirmed firmware reverts to stock within 60 s; USB self-updates and single-sector CH347 recovery |
| 📖 **Open protocol** | The open firmware's USB protocol is fully documented as [Public API v1](docs/USB_PROTOCOL.md#公开-api-v1015): everything you need on one page to write your own host |

> [!NOTE]
> The detailed guides in `docs/` are written in Chinese. Commands, tables, and code are the same in any language, and browser translation handles the rest well.

## Firmware vs. host software

The display's software has two layers that talk to each other over USB:

- **Firmware** runs on the display's chip and decides what the screen accepts, how fast, and how it's shown. **This project replaces this layer.**
- **Host software** runs on your computer (or an ESP32) and draws the picture and sends it to the screen. Thermalright's TRCC, the many third-party monitor apps, and Trofeo Stream all live here.

There are already plenty of third-party hosts for Windows, macOS, and Linux. They replace TRCC, but the display still runs the stock firmware, so they inherit the stock protocol's limits. The open firmware replaces the display side, and the protocol changes with it:

| | Stock firmware | Open firmware (this project) |
|---|---|---|
| USB ID | `0416:5408` | `0416:540F` |
| Works with | TRCC and third-party apps built on the stock protocol | Trofeo Stream, the `trofeo` CLI and Python library, your own programs, ESP32-S3 |
| How frames are sent | Whole-frame JPEG only, up to 500 KiB | Whole-frame JPEG, or only the changed rectangles (JPEG / RGB565) |
| Full-screen frame rate | About 24 FPS (measured here) | About 48 FPS (measured here) |
| Panel refresh | Fixed 48 Hz | 48 Hz, 55 Hz, or 60 Hz |
| Brightness | Backlight stays put; the picture itself is darkened | Hardware PWM backlight, 0–100% |
| Direct ESP32-S3 link | No | Yes, since 1.2 |
| Protocol docs | Unpublished | Published as [Public API v1](docs/USB_PROTOCOL.md#公开-api-v1015); future open firmware releases stay compatible |

> [!IMPORTANT]
> The stock and open stacks don't mix. Once the open firmware is installed, TRCC and third-party hosts no longer see the display, and Trofeo Stream and this project's tools only talk to the open firmware. To go back, run `trofeo open-reboot-stock`: the stock firmware never leaves the chip.

## What's included and how to use it

| Part | What it is | When you need it |
|---|---|---|
| Firmware `trofeo-vision-916-tdof-disp-1.2.bin` | The open firmware you flash onto the display | Once, and again for updates |
| `trofeo` CLI (`trofeo_display-1.2.0-py3-none-any.whl`) | Flashes, updates, switches back to stock, changes display settings; also the Python library for your own programs | When flashing; when writing code |
| [Trofeo Stream](https://github.com/yeiloo/trofeo-stream) | Desktop app (separate repo): extended monitor or stream a screen region | Everyday use, no code |
| [ESP32-S3 guide and examples](docs/ESP32.md) | Development guide, a reusable USB driver, and a Wi-Fi bridge | Driving the display from an ESP32-S3 |

Pick your path:

- **Just want CPU, temperatures, and other stats on the bar**: the stock firmware with TRCC or a third-party app is enough. No flashing needed.
- **Want your desktop or video on it, or a higher frame rate**: follow [Install the firmware](#install-the-firmware). You only do this once, and it takes about five minutes. After that, just open Trofeo Stream; you won't need the CLI again.
- **Want to write your own program**: after flashing, use the [Python library](#write-your-own-host), or implement the open firmware's [Public API v1](docs/USB_PROTOCOL.md#公开-api-v1015) in any language.
- **Want to drive it from an ESP32-S3**: flash 1.2 from a computer first. The picture comes from a program on the ESP32, which you write with ESP-IDF against the USB protocol; the [ESP32-S3 guide](docs/ESP32.md) covers wiring, the recommended way to send frames, and a reusable driver.

## What the screen shows

When no computer is streaming, the display shows a status page with the connection state, firmware version, and refresh rate. After a fresh flash, the confirmation countdown appears here too.

<p align="center">
  <img src="docs/images/standby-status.gif" alt="Status page animation: waiting for host, confirmation countdown, USB high speed connected" width="100%">
</p>

Once streaming starts, your computer takes over the screen. When streaming stops for longer than the standby timeout (5 s by default), the display automatically returns to the status page.

## Companion app: Trofeo Stream

You don't need to write any code to put your desktop on the bar. [**Trofeo Stream**](https://github.com/yeiloo/trofeo-stream) turns the display into an extended monitor, or streams any region you select on screen.

<p align="center">
  <a href="https://github.com/yeiloo/trofeo-stream">
    <img src="https://raw.githubusercontent.com/yeiloo/trofeo-stream/main/docs/images/app-macos.png" alt="Trofeo Stream for macOS" width="80%">
  </a>
</p>

## Install the firmware

> [!WARNING]
> This project has only been validated on the Thermalright Trofeo Vision 9.16″ (1920 × 462). According to third-party projects, other models such as the Trofeo Vision 11.3″ also use the stock USB ID `0416:5408`, and the flashing tool can't tell them apart yet. Don't flash other models.
>
> The compatibility promise covers only the open firmware's own protocol. If Thermalright changes the hardware (panel, chip, flash layout) or the stock update mechanism, the open firmware will need to be adapted before it can install and run.

```mermaid
flowchart LR
    PC["💻 Windows / macOS"] -->|"① stock USB update · 0416:5408"| APP1["spare slot<br/>open firmware"]
    PC -->|"② USB streaming · 0416:540F"| APP1
    APP1 -->|"drives the panel"| LCD["Trofeo Vision<br/>1920 × 462"]
    APP1 -.->|"switch back any time"| APP0["stock firmware<br/>kept on the chip"]
```

1. Download the firmware (`trofeo-vision-916-tdof-disp-1.2.bin`), the command-line tool (`trofeo_display-1.2.0-py3-none-any.whl`), and `SHA256SUMS` from [Releases](https://github.com/yeiloo/trofeo-display/releases). Follow the [flashing guide](docs/FLASHING.md#安装刷机工具) to install the tool, and make sure only one display is connected.
2. Run `trofeo probe` and verify that the stock USB ID is `0416:5408` and the handshake prints `Checksum ... (OK)`.
3. Run `trofeo ota trofeo-vision-916-tdof-disp-1.2.bin`, check the image details, and type `YES`. After rebooting, the display shows the status page with a confirmation countdown.
4. Run `trofeo open-confirm` to confirm this boot. From then on, the firmware confirms itself a few seconds after every power-on, with no computer needed.
5. Open [Trofeo Stream](https://github.com/yeiloo/trofeo-stream), or run `python pixel_demo.py` to send your first frame.

> [!TIP]
> If anything goes wrong before step 4, do nothing: the display automatically returns to the stock firmware after about 60 seconds.

## Updating and recovery

| Current state | Action | You should see |
|---|---|---|
| Stock firmware `0416:5408` | `trofeo ota <firmware.bin>` | `0416:540F` after reboot |
| Open firmware `0416:540F` | `trofeo open-ota <firmware.bin>` | `trofeo open-info` reports the new version |
| Switch back to stock | `trofeo open-reboot-stock` | `0416:5408` after reboot |
| New firmware not confirmed | Do nothing | Returns to stock after about 60 s |
| No USB response at all | Erase the boot flag sector `0x1BF000` with a CH347 | Stock handshake works after a power cycle |

See also: [Flashing and troubleshooting](docs/FLASHING.md) · [CH347 recovery](tools/recovery/README.md) · [Boot slots and the stock update protocol](docs/BOOT_AND_OTA.md)

## Write your own host

The protocol fits on a single page: send a 512-byte command header, send the payload, and read a 64-byte reply. A few lines of Python are enough to put an image on the display and hold it there:

```python
import io
from PIL import Image
from trofeo.open_protocol import OpenTrofeoDevice

picture = Image.open("picture.png").convert("RGB").resize((1920, 462))
native = Image.new("RGB", (544, 1920))                  # native portrait buffer; visible area is the left 462 columns
native.paste(picture.rotate(90, expand=True), (0, 0))   # upright when the bar lies horizontally
jpeg = io.BytesIO()
native.save(jpeg, "JPEG", quality=85)

with OpenTrofeoDevice() as dev:
    dev.send_jpeg_frame(jpeg.getvalue(), hold=True)     # hold: keep showing until the host disconnects
```

- [Public API v1](docs/USB_PROTOCOL.md#公开-api-v1015): commands and behavior that every future open firmware release keeps compatible, so your host keeps working after firmware updates
- [Host development guide](docs/USB_PROTOCOL.md#上位机开发指引): orientation, pixel encoding, on-device checks
- [Python implementation](host/trofeo/open_protocol.py) · [Frame example](host/examples/pixel_demo.py)

## Drive it from an ESP32-S3

Firmware 1.2 also works with full-speed USB hosts, so an ESP32-S3 can drive the display over one OTG cable with no computer involved. The protocol is the same as on a PC; only the bandwidth differs.

| | Computer | ESP32-S3 |
|---|---|---|
| USB speed | High speed, 480 Mb/s | Full speed, 12 Mb/s |
| Bulk packet size | 512 B | 64 B |
| Usable bandwidth | about 40 MiB/s | about 0.9 MiB/s |
| Full-screen JPEG | about 48 FPS | 48 FPS up to about 18 KB per frame, 20 FPS at 44 KB |

- **Firmware**: `TDOF-DISP-1.2` or later for a direct cable. 1.0 works only through a USB 2.0 hub.
- **Board**: an ESP32-S3 using its native USB OTG port (GPIO19/20), preferably with PSRAM. ESP32-C3, C6 and the original ESP32 have no USB host controller.
- **Power**: most dev boards don't supply VBUS in host mode. Power both boards from an external 5 V supply, for example through a powered OTG Y-cable; plan for at least 2 A until the display's current draw has been measured.
- **Your program**: the display doesn't run your code. The ESP32 draws the picture and sends it over the USB protocol; you can reuse the USB driver `tdof_usb.c` from the Wi-Fi bridge.
- **Sending frames**: send one full-screen JPEG first, then only the changed regions with `RECT_JPEG`. Keep `RECT_RAW` raw pixels for tiny regions. The display can't store your images or fonts, so the ESP32 draws everything.

The [ESP32-S3 guide](docs/ESP32.md) covers wiring, measured frame rates, how to send frames, what the display can draw by itself, and troubleshooting. Want to stream over Wi-Fi? The ready-made [ESP32-S3 Wi-Fi bridge](esp32/wifi_bridge/README.md) forwards the protocol from your computer to the display; swap `OpenTrofeoDevice` for `NetTrofeoDevice` and the rest of your code stays the same.

## Documentation

| Document | Contents |
|---|---|
| [Flashing guide](docs/FLASHING.md) | Installing the tool, first flash, updates, switching back, troubleshooting |
| [USB protocol](docs/USB_PROTOCOL.md) | Command format, public API v1, frame layout, writing a host |
| [Boot and stock update](docs/BOOT_AND_OTA.md) | Flash layout, boot flag, the LY update protocol, confirmation and fallback |
| [Hardware reference](docs/HARDWARE.md) | Panel, USB, backlight, flash |
| [ESP32-S3 guide](docs/ESP32.md) | Wiring and power, USB full speed, frame rates, troubleshooting |
| [Validation](docs/VALIDATION.md) | Test results and known limits |
| [Release notes](docs/RELEASE_NOTES.md) | Changes in each release and download files |

## Building from source

Building the firmware requires `arm-none-eabi-gcc` from the [Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads):

```bash
python firmware/build.py --toolchain-bin <toolchain>/bin --name trofeo-vision-916-tdof-disp-1.2
python firmware/tests/run_host_tests.py
python -m pip install build && python -m build --wheel --outdir dist host
```

When built from this repository with toolchain 15.3, the resulting image matches the published SHA-256 byte for byte.

## License and disclaimer

Licensed under the [Apache License 2.0](LICENSE). This is an independent third-party project, not affiliated with Thermalright, and it neither includes nor distributes any stock firmware. Flashing third-party firmware carries risk—verify your hardware model, the image checksum, and the recovery steps before proceeding. You proceed at your own risk.
