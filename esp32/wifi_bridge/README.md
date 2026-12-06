# ESP32-S3 Wi-Fi bridge

Stream to the Trofeo Vision over Wi-Fi. The display plugs into an ESP32-S3; your computer sends frames over the network, and the ESP32 passes every command on to the display over USB.

```
computer ──Wi-Fi, TCP 5410──▶ ESP32-S3 ──USB OTG (full speed)──▶ Trofeo Vision
```

The computer speaks the normal [TDOF protocol](../../docs/USB_PROTOCOL.md), so any program written for USB works over Wi-Fi by swapping `OpenTrofeoDevice` for `NetTrofeoDevice`.

## What you need

- An ESP32-S3 board with its native USB port (GPIO19/20) on a connector. PSRAM is not needed.
- The display on firmware `TDOF-DISP-1.2` or later, flashed from a computer first ([flashing guide](../../docs/FLASHING.md)).
- An OTG cable with a power input, and a 5 V supply of at least 2 A for both boards. See [wiring and power](../../docs/ESP32.md#接线与供电).
- [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/get-started/index.html) v5.5 (tested with v5.5.2).

## Build and flash

```sh
cd esp32/wifi_bridge
idf.py set-target esp32s3
idf.py menuconfig        # Trofeo Wi-Fi bridge → network name and password
idf.py -p <PORT> flash monitor
```

Flash through the board's native USB port while the display is unplugged. About 1.5 s after boot that port switches to USB host mode, so its serial console disappears; this is expected. Watch the log on a separate UART port if your board has one, or find the bridge's address in your router's client list under the hostname `trofeo-bridge`.

To flash again later, put the board into download mode: hold **BOOT**, press **RESET**, release **BOOT**.

## Connect and stream

1. Plug the display into the ESP32's native USB port with the OTG cable and power both boards. Within a few seconds the display's status page shows `USB CONNECTED - FULL SPEED`.
2. On the computer, install the host library: `pip install "trofeo_display-1.2.0-py3-none-any.whl[stream]"`.
3. Run the partial-refresh showcase over Wi-Fi:

   ```sh
   python partial_showcase.py --host <bridge IP>
   ```

From your own code:

```python
from trofeo.net_device import NetTrofeoDevice

with NetTrofeoDevice("192.0.2.10") as dev:        # the bridge's IP address
    dev.send_jpeg_frame(jpeg_bytes, hold=True)
```

## Good to know

- **Speed** is set by the USB full-speed link, about 0.9 MiB/s; Wi-Fi does not make it faster. Send JPEG and only the rectangles that change. See [frame rates](../../docs/ESP32.md#能跑多快).
- **Latency**: rectangle commands are pipelined, so a frame costs one network round trip rather than one per rectangle.
- **One client at a time.** A second connection waits until the first disconnects.
- `READ_MEM` and `STATS`, which return extra data, are not relayed.
- **No authentication or encryption.** Anyone on the same network can draw on the display; use it on a network you trust.
- Trofeo Stream does not stream over Wi-Fi yet.
