<p align="center">
  <img src="docs/images/hero.png" alt="Trofeo Display: open firmware for the Trofeo Vision 9.16″" width="100%">
</p>

<p align="center">
  <a href="README.md">简体中文</a> · <b>English</b>
</p>

<p align="center">
  <a href="https://github.com/yeiloo/trofeo-display/releases"><img src="https://img.shields.io/github/v/release/yeiloo/trofeo-display?label=release&color=47E5BB" alt="Release"></a>
  <img src="https://img.shields.io/badge/firmware-TDOF--DISP--1.0-9BDFE2" alt="Firmware">
  <img src="https://img.shields.io/badge/host-Windows%20%7C%20macOS-6E86A8" alt="Host">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache--2.0-31435E" alt="License"></a>
</p>

# Trofeo Display

The Thermalright Trofeo Vision 9.16″ is a 1920 × 462 bar display. Its stock software only shows built-in monitoring layouts. With **Trofeo Display open firmware**, your computer drives the panel directly over USB—streaming your desktop, video, dashboards, or anything your own program draws.

The stock firmware stays on the chip. The open firmware installs into the spare slot, automatically falls back to stock if unconfirmed, and switches back anytime with a single command.

| Feature | What you get |
|---|---|
| 🎞 **Hardware JPEG streaming** | About 48 FPS full-screen at 48 Hz, hardware-decoded on the display chip |
| 🧩 **Partial refresh** | Send only changed rectangles with triple buffering; well suited to dashboards and small updates |
| ⚙️ **On-device settings** | Refresh rate (48 / 55 / 60 Hz), boot brightness, and standby timeout, saved on the display |
| 🛟 **Hard to brick** | Unconfirmed firmware reverts to stock within 60 s; USB self-updates and single-sector CH347 recovery |
| 📖 **Open protocol** | [Public API v1](docs/USB_PROTOCOL.md#公开-api-v1015): everything you need on one page to write your own host |

> [!NOTE]
> The detailed guides in `docs/` are written in Chinese. Commands, tables, and code are the same in any language, and browser translation handles the rest well.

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

## Flash it in five minutes

```mermaid
flowchart LR
    PC["💻 Windows / macOS"] -->|"① stock USB update · 0416:5408"| APP1["spare slot<br/>open firmware"]
    PC -->|"② USB streaming · 0416:540F"| APP1
    APP1 -->|"drives the panel"| LCD["Trofeo Vision<br/>1920 × 462"]
    APP1 -.->|"switch back any time"| APP0["stock firmware<br/>kept on the chip"]
```

1. Download the firmware (`trofeo-vision-916-tdof-disp-1.0.bin`), the command-line tool (`trofeo_display-1.0.0-py3-none-any.whl`), and `SHA256SUMS` from [Releases](https://github.com/yeiloo/trofeo-display/releases). Follow the [flashing guide](docs/FLASHING.md#安装上位机) to install the tool, and make sure only one display is connected.
2. Run `trofeo probe` and verify that the stock USB ID is `0416:5408` and the handshake prints `Checksum ... (OK)`.
3. Run `trofeo ota trofeo-vision-916-tdof-disp-1.0.bin`, check the image details, and type `YES`. After rebooting, the display shows the status page with a confirmation countdown.
4. Run `trofeo open-confirm` to confirm this boot. From then on, the firmware confirms itself 15 s after every power-on, with no computer needed.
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

- [Public API v1](docs/USB_PROTOCOL.md#公开-api-v1015): commands and behavior committed to long-term compatibility
- [Host development guide](docs/USB_PROTOCOL.md#上位机开发指引): orientation, pixel encoding, on-device checks
- [Python implementation](host/trofeo/open_protocol.py) · [Frame example](host/examples/pixel_demo.py)

## Documentation

| Document | Contents |
|---|---|
| [Flashing guide](docs/FLASHING.md) | Installing the tool, first flash, updates, switching back, troubleshooting |
| [USB protocol](docs/USB_PROTOCOL.md) | Command format, public API v1, frame layout, writing a host |
| [Boot and stock update](docs/BOOT_AND_OTA.md) | Flash layout, boot flag, the LY update protocol, confirmation and fallback |
| [Hardware reference](docs/HARDWARE.md) | Panel, USB, backlight, flash |
| [Validation](docs/VALIDATION.md) | 1.0 regression results and known limits |
| [Release notes](docs/RELEASE_NOTES.md) | 1.0 features and download files |

## Building from source

Building the firmware requires `arm-none-eabi-gcc` from the [Arm GNU Toolchain](https://developer.arm.com/downloads/-/arm-gnu-toolchain-downloads):

```bash
python firmware/build.py --toolchain-bin <toolchain>/bin --name trofeo-vision-916-tdof-disp-1.0
python firmware/tests/run_host_tests.py
python -m pip install build && python -m build --wheel --outdir dist host
```

When built from this repository with toolchain 15.3, the resulting image matches the published SHA-256 byte for byte.

## License and disclaimer

Licensed under the [Apache License 2.0](LICENSE). This is an independent third-party project, not affiliated with Thermalright, and it neither includes nor distributes any stock firmware. Flashing third-party firmware carries risk—verify your hardware model, the image checksum, and the recovery steps before proceeding. You proceed at your own risk.
