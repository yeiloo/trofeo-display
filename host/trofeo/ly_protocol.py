"""LY USB Bulk protocol implementation for Trofeo Vision 9.16" (0416:5408).

Protocol endpoints and framing:
  - VID:PID      = 0x0416:0x5408 (WinUSB on Windows, libusb on macOS/Linux)
  - Bulk OUT EP  = 0x09 (device reads in 2048-byte = 4 * 512 B blocks)
  - Bulk IN  EP  = 0x81 (device replies with 512-byte status/data packet)
"""

from __future__ import annotations

from dataclasses import dataclass
import math
from pathlib import Path
import struct
import sys
import time

VID = 0x0416
PID = 0x5408
EP_OUT = 0x09
EP_IN = 0x81

PACKET_SIZE = 512
HEADER_SIZE = 16
CHUNK_PAYLOAD_SIZE = PACKET_SIZE - HEADER_SIZE  # 496 bytes
TRANSFER_UNIT = 2048  # 4 * 512 bytes (device receive block alignment)
BULK_WRITE_CHUNK = 4096
ACK_SIZE = 512

MAX_JPEG_BYTES = 0x7D000  # 512,000 bytes (stock JPEG buffer limit)
MAX_OTA_RAW_BYTES = 1024 * 1024  # 1 MiB (AppPart1 slot 0x0B2000..0x1B1FFF)

# Command opcodes (bytes[0..1], byte[8])
CMD_DATA_MAGIC = (0x01, 0xFF)
CMD_CTRL_MAGIC = (0x02, 0xFF)
REPLY_MAGIC = (0x03, 0xFF)

DATA_SUB_JPEG = 0x01
DATA_SUB_OTA = 0x03

CTRL_SUB_DEV_INFO = 0x01
CTRL_SUB_BRIGHTNESS = 0x02
CTRL_SUB_OTA_PROGRESS = 0x03
# 0x04 = set lcd_type + reboot (intentionally NOT exposed to prevent panel misconfiguration)
CTRL_SUB_LOGO_ID = 0x05
CTRL_SUB_LOGO_ANGLE = 0x06


@dataclass(frozen=True)
class DeviceInfo:
    """Parsed 64-byte parameter struct returned by 02 FF [8]=0x01."""

    device_id: int
    lcd_type: int
    pm: int
    sub: int
    width: int
    height: int
    backlight: int
    logo_id: int
    logo_angle: int
    xy_offset: int
    checksum: int
    checksum_ok: bool
    raw_reply: bytes

    @property
    def device_id_hex(self) -> str:
        return f"{self.device_id:08X}"


def _libusb_package_backend():
    try:
        import libusb_package
    except ImportError:
        return None
    return libusb_package.get_libusb1_backend()


def get_usb_backend():
    """Load the native libusb backend or explain how to install it.

    Windows: the copy bundled with libusb-package. macOS: Homebrew first (the setup
    the firmware was tested with), then libusb-package, which also works inside a
    frozen app without Homebrew. Last, whatever libusb the system loader finds."""
    import usb.backend.libusb1 as libusb1

    if sys.platform == "win32":
        backend = _libusb_package_backend()
        if backend is not None:
            return backend

    if sys.platform == "darwin":
        for prefix in ("/opt/homebrew", "/usr/local"):
            library = Path(prefix) / "lib" / "libusb-1.0.dylib"
            if library.is_file():
                backend = libusb1.get_backend(find_library=lambda _: str(library))
                if backend is not None:
                    return backend
        backend = _libusb_package_backend()
        if backend is not None:
            return backend

    backend = libusb1.get_backend()
    if backend is not None:
        return backend
    if sys.platform == "darwin":
        raise RuntimeError("libusb could not be loaded. Run 'pip install libusb-package', or "
                           "'brew install libusb' with the same architecture as Python.")
    raise RuntimeError("libusb could not be loaded. Install the trofeo-display package and its platform dependencies.")


def claim_trofeo_usb(vid: int, pid: int):
    """Open configuration 1, interface 0 without reconfiguring an active macOS device."""
    import usb.core
    import usb.util

    devices = list(usb.core.find(find_all=True, idVendor=vid, idProduct=pid, backend=get_usb_backend()))
    if not devices:
        raise RuntimeError(f"Device {vid:04X}:{pid:04X} not found. Run 'trofeo list' to check the USB connection.")
    if len(devices) != 1:
        raise RuntimeError(f"Multiple devices with USB ID {vid:04X}:{pid:04X}. Connect only the target device.")

    dev = devices[0]
    try:
        if sys.platform == "darwin":
            try:
                config = dev.get_active_configuration()
            except usb.core.USBError as exc:
                # PyUSB raises this when libusb reports no active configuration.
                if exc.strerror != "Configuration not set":
                    raise
                config = None
            if config is None or config.bConfigurationValue != 1:
                dev.set_configuration(1)
        else:
            try:
                dev.set_configuration(1)
            except usb.core.USBError:
                # WinUSB may already have selected configuration 1.
                pass
        usb.util.claim_interface(dev, 0)
    except BaseException:
        usb.util.dispose_resources(dev)
        raise
    return dev, usb.util


def build_ctrl_packet(sub_cmd: int, payload: bytes = b"") -> bytes:
    """Build a 2048-byte LY control command (02 FF ...)."""
    if len(payload) > CHUNK_PAYLOAD_SIZE:
        raise ValueError(f"Control payload too large: {len(payload)} > {CHUNK_PAYLOAD_SIZE}")
    header = bytearray(HEADER_SIZE)
    header[0] = CMD_CTRL_MAGIC[0]
    header[1] = CMD_CTRL_MAGIC[1]
    header[8] = sub_cmd & 0xFF
    pkt = bytearray(TRANSFER_UNIT)
    pkt[0:HEADER_SIZE] = header
    pkt[HEADER_SIZE : HEADER_SIZE + len(payload)] = payload
    return bytes(pkt)


def build_data_stream(sub_cmd: int, payload: bytes) -> bytes:
    """Frame an arbitrary payload into 512 B LY data packets padded to a 2048 B boundary.

    LY data stream layout:
      - Splits payload into ceil(len / 496) packets of 512 bytes.
      - Each packet header carries LE32 total_len, LE16 chunk_len, sub_cmd, LE16 num_chunks, LE16 index.
      - Zero-pads the stream to a multiple of 4 packets (2048 bytes).
    """
    total_len = len(payload)
    if total_len == 0:
        raise ValueError("Payload cannot be empty")
    num_chunks = math.ceil(total_len / CHUNK_PAYLOAD_SIZE)
    if num_chunks > 0xFFFF:
        raise ValueError(f"Too many chunks: {num_chunks} > 65535")

    padded_packets = ((num_chunks + 3) // 4) * 4
    out = bytearray(padded_packets * PACKET_SIZE)

    for idx in range(num_chunks):
        start = idx * CHUNK_PAYLOAD_SIZE
        chunk = payload[start : start + CHUNK_PAYLOAD_SIZE]
        off = idx * PACKET_SIZE
        struct.pack_into(
            "<BBIHBHHBBB",
            out,
            off,
            CMD_DATA_MAGIC[0],
            CMD_DATA_MAGIC[1],
            total_len,
            len(chunk),
            sub_cmd & 0xFF,
            num_chunks,
            idx,
            0,
            0,
            0,
        )
        out[off + HEADER_SIZE : off + HEADER_SIZE + len(chunk)] = chunk

    return bytes(out)


def check_ack(reply: bytes) -> bool:
    """Check whether a 512-byte Bulk IN reply indicates success (03 FF ... [8]=01)."""
    return (
        len(reply) >= 9
        and reply[0] == REPLY_MAGIC[0]
        and reply[1] == REPLY_MAGIC[1]
        and reply[8] == 0x01
    )


def parse_device_info(reply: bytes) -> DeviceInfo:
    """Parse the 512-byte reply from 02 FF [8]=0x01."""
    if not check_ack(reply):
        raise ValueError(f"Invalid DEV_INFO ACK header: {reply[:16].hex(' ')}")
    if len(reply) < HEADER_SIZE + 64:
        raise ValueError(f"DEV_INFO reply too short: {len(reply)} bytes")

    body = reply[HEADER_SIZE : HEADER_SIZE + 64]
    device_id, lcd_type, width, height, backlight, logo_id, logo_angle, xy_offset = (
        struct.unpack_from("<IIIIIIII", body, 0)
    )
    (checksum,) = struct.unpack_from("<I", body, 0x3C)
    calc_sum = sum(body[:0x3C]) & 0xFFFFFFFF

    raw_panel = lcd_type & 0xFF
    pm = 64 + (1 if raw_panel <= 3 else raw_panel)
    sub = 1 + ((lcd_type >> 16) & 0xFF)

    return DeviceInfo(
        device_id=device_id,
        lcd_type=lcd_type,
        pm=pm,
        sub=sub,
        width=width,
        height=height,
        backlight=backlight,
        logo_id=logo_id,
        logo_angle=logo_angle,
        xy_offset=xy_offset,
        checksum=checksum,
        checksum_ok=(calc_sum == checksum),
        raw_reply=bytes(reply),
    )


def list_usb_devices() -> list[tuple[int, int, str]]:
    """Return all visible USB devices as (vid, pid, note)."""
    backend = get_usb_backend()
    import usb.core

    result: list[tuple[int, int, str]] = []
    for dev in usb.core.find(find_all=True, backend=backend):
        note = ""
        if dev.idVendor == VID and dev.idProduct == PID:
            note = "Trofeo Vision Stock LY (0416:5408)"
        elif dev.idVendor == VID and dev.idProduct == 0x540F:
            note = "Trofeo Open Display (0416:540F)"
        result.append((dev.idVendor, dev.idProduct, note))
    return result


class LyDevice:
    """Context-managed handle to a Trofeo Vision 0416:5408 LY USB device."""

    def __init__(self, vid: int = VID, pid: int = PID, timeout_ms: int = 3000) -> None:
        self.vid = vid
        self.pid = pid
        self.timeout_ms = timeout_ms
        self._dev = None
        self._usb_util = None

    def open(self) -> "LyDevice":
        self._dev, self._usb_util = claim_trofeo_usb(self.vid, self.pid)
        return self

    def close(self) -> None:
        if self._dev is not None and self._usb_util is not None:
            try:
                self._usb_util.release_interface(self._dev, 0)
            except Exception:
                pass
            try:
                self._usb_util.dispose_resources(self._dev)
            except Exception:
                pass
        self._dev = None

    def __enter__(self) -> "LyDevice":
        return self.open()

    def __exit__(self, *_exc) -> None:
        self.close()

    def _write_bulk(self, data: bytes, timeout_ms: int | None = None) -> None:
        assert self._dev is not None
        to = timeout_ms if timeout_ms is not None else self.timeout_ms
        view = memoryview(data)
        offset = 0
        total = len(data)
        while offset < total:
            step = min(BULK_WRITE_CHUNK, total - offset)
            written = self._dev.write(EP_OUT, view[offset : offset + step], to)
            if written != step:
                raise IOError(f"Short bulk write: {written}/{step} bytes at offset {offset}")
            offset += written

    def _read_ack(self, timeout_ms: int | None = None) -> bytes:
        assert self._dev is not None
        to = timeout_ms if timeout_ms is not None else self.timeout_ms
        return bytes(self._dev.read(EP_IN, ACK_SIZE, to))

    def send_ctrl(
        self,
        sub_cmd: int,
        payload: bytes = b"",
        pre_read_delay_s: float = 0.05,
    ) -> bytes:
        pkt = build_ctrl_packet(sub_cmd, payload)
        self._write_bulk(pkt)
        if pre_read_delay_s > 0:
            time.sleep(pre_read_delay_s)
        reply = self._read_ack()
        if not check_ack(reply):
            raise RuntimeError(
                f"LY ctrl sub_cmd=0x{sub_cmd:02X} failed: reply[0..16]={reply[:16].hex(' ')}"
            )
        return reply

    def get_device_info(self) -> DeviceInfo:
        reply = self.send_ctrl(CTRL_SUB_DEV_INFO, pre_read_delay_s=0.1)
        return parse_device_info(reply)

    def set_brightness(self, duty: int) -> None:
        if not 0 <= duty <= 100:
            raise ValueError(f"Brightness duty must be 0..100, got {duty}")
        self.send_ctrl(CTRL_SUB_BRIGHTNESS, struct.pack("<I", duty), pre_read_delay_s=0.1)

    def get_ota_progress(self) -> int:
        reply = self.send_ctrl(CTRL_SUB_OTA_PROGRESS, pre_read_delay_s=0.05)
        (progress,) = struct.unpack_from("<I", reply, HEADER_SIZE)
        return progress

    def send_jpeg(self, jpeg_bytes: bytes) -> None:
        if len(jpeg_bytes) > MAX_JPEG_BYTES:
            raise ValueError(f"JPEG exceeds device limit ({len(jpeg_bytes)} > {MAX_JPEG_BYTES} B)")
        if not jpeg_bytes.startswith(b"\xFF\xD8"):
            raise ValueError("Data does not start with JPEG SOI marker (FF D8)")
        stream = build_data_stream(DATA_SUB_JPEG, jpeg_bytes)
        self._write_bulk(stream)
        reply = self._read_ack()
        if not check_ack(reply):
            raise RuntimeError(f"JPEG frame ACK failed: {reply[:16].hex(' ')}")

    def send_ota_payload(self, ota_payload: bytes, progress_cb=None) -> bytes:
        """Stream a pre-checksummed OTA payload via 01 FF [8]=0x03 and return the device ACK."""
        if len(ota_payload) < 8:
            raise ValueError("OTA payload too small")
        if len(ota_payload) - 4 > MAX_OTA_RAW_BYTES:
            raise ValueError(
                f"Firmware exceeds 1 MiB AppPart1 slot ({len(ota_payload) - 4} > {MAX_OTA_RAW_BYTES} B)"
            )
        stream = build_data_stream(DATA_SUB_OTA, ota_payload)
        total = len(stream)
        offset = 0
        view = memoryview(stream)
        assert self._dev is not None
        while offset < total:
            step = min(BULK_WRITE_CHUNK, total - offset)
            written = self._dev.write(EP_OUT, view[offset : offset + step], self.timeout_ms)
            if written != step:
                raise IOError(f"Short OTA bulk write: {written}/{step} at offset {offset}")
            offset += written
            if progress_cb is not None:
                progress_cb(offset, total)
        reply = self._read_ack(timeout_ms=5000)
        if not check_ack(reply):
            raise RuntimeError(f"OTA transfer ACK failed: {reply[:16].hex(' ')}")
        return reply
