# Trofeo Display CLI

Python USB host for the Thermalright Trofeo Vision 9.16-inch display. The `trofeo` command supports stock LY firmware (`0416:5408`) and Trofeo Display open firmware (`0416:540F`).

Use Python 3.10 or later. On Windows and macOS, the `libusb-package` dependency provides libusb; on macOS a Homebrew `libusb` of the same architecture as Python is used first when present. Install the release wheel in a virtual environment and run `trofeo list` to identify the connected firmware. Use `trofeo --help` for the command list.

Install the `stream` extra to run the RGB565 example on Windows and macOS. Run `python pixel_demo.py --preview` from the release folder for live backlight control. The preview window requires Tkinter.

See the [flashing guide](https://github.com/yeiloo/trofeo-display/blob/main/docs/FLASHING.md) and the [USB protocol](https://github.com/yeiloo/trofeo-display/blob/main/docs/USB_PROTOCOL.md) in the Trofeo Display repository for installation, recovery and writing your own sender.

For a new sender, use the host development guide for landscape orientation, native RGB565 mapping, and on-device verification. [Host development guide](../docs/USB_PROTOCOL.md#上位机开发指引)
