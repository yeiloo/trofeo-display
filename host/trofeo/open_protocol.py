"""Cross-platform host client for Trofeo Display Open Firmware (TDOF, 0416:540F).

Matches firmware/include/proto.h & firmware/src/proto.c:
  - VID:PID   = 0x0416:0x540F (WinUSB auto-bound on Windows via MSFT100, libusb on macOS)
  - Bulk OUT  = EP 0x09 (512 B command packet + optional contiguous 512 B-aligned DMA payload)
  - Bulk IN   = EP 0x81 (64 B structured TDOR reply)
"""

from __future__ import annotations

from dataclasses import dataclass
import os
import struct
import time
from statistics import median, quantiles

from .ly_protocol import EP_IN, EP_OUT, claim_trofeo_usb, list_usb_devices

OPEN_VID = 0x0416
OPEN_PID = 0x540F

CMD_MAGIC = 0x464F4454    # "TDOF"
REPLY_MAGIC = 0x524F4454  # "TDOR"

CMD_PING = 0x0001
CMD_INFO = 0x0002
CMD_SET_BRIGHTNESS = 0x0003
CMD_SET_DISPLAY_CFG = 0x0004
CMD_GET_CONFIG = 0x0005
CMD_SET_CONFIG = 0x0006
CMD_BULK_BENCH = 0x0010
CMD_FRAME_RAW = 0x0011
CMD_FRAME_JPEG = 0x0012
CMD_TEST_PATTERN = 0x0013
CMD_FILL = 0x0014
CMD_READ_MEM = 0x0020
CMD_STATS = 0x0021
CMD_RECT_RAW = 0x0022
CMD_PRESENT = 0x0023
CMD_RECT_JPEG = 0x0024
CMD_WIDGET_DATA = 0x0030
CMD_LAYOUT_SELECT = 0x0031
CMD_CONFIRM_BOOT = 0x00F0
CMD_REBOOT_STOCK = 0x00F1
CMD_SELF_OTA = 0x00F2
CMD_REBOOT = 0x00F3
CAP_FRAME_JPEG = 0x00000001
CAP_READ_MEM = 0x00000002
CAP_STATS = 0x00000004
CAP_RECT_RAW = 0x00000008
CAP_RECT_JPEG = 0x00000010
CAP_TRIPLE_BUF = 0x00000020
CAP_DASHBOARD = 0x00000040
CAP_USB_FS = 0x00000080
CAP_CONFIG = 0x00000100
CAP_API_V1 = 0x00000200  # 0.15+: public API v1, see docs/USB_PROTOCOL.md

CONFIG_FLAG_PERSIST = 0x0001
CONFIG_KEY_REFRESH_MODE = 1
CONFIG_KEY_BOOT_BRIGHTNESS = 2
CONFIG_KEY_IDLE_TIMEOUT_MS = 3
CONFIG_KEY_IN_PACKET = 4  # runtime only
REFRESH_MODES = {48: 0, 55: 1, 60: 2}
BOOT_CONFIRMED = 0x0001
BOOT_TRUSTED = 0x0002
BOOT_SOFT_RESCUED = 0x0004
# SELF_OTA image limit; the slot tail holds the scene store and settings.
MAX_SELF_OTA_BYTES = 512 * 1024
MAX_JPEG_BYTES = 512 * 1024

DASH_UPD_TITLE = 0x01
DASH_UPD_VALUE = 0x02
DASH_UPD_PROGRESS = 0x04
DASH_UPD_SAMPLE = 0x08
DASH_UPD_STATUS = 0x10
DASH_UPD_ACCENT = 0x20
WIDGET_ITEM_STRUCT = struct.Struct("<BBBBHH16s24s")

FRAME_FLAG_CHECKSUM = 0x0001
FRAME_FLAG_VSYNC = 0x0002
FRAME_FLAG_HOLD = 0x0004
RECT_FLAG_BEGIN = 0x0001
PRESENT_FLAG_QUERY = 0x0001
FB_ADDRS = (0x200000, 0x400000, 0x600000)

CFG_FLAG_SET_IDLE_TIMEOUT = 0x0001
CFG_FLAG_IDLE_ONLY = 0x0002

DEFAULT_IDLE_TIMEOUT_MS = 5000
MAX_IDLE_TIMEOUT_MS = 3600000

FB_WIDTH = 544
FB_HEIGHT = 1920
FB_BYTES = FB_WIDTH * FB_HEIGHT * 2
SUPPORTED_FB_WIDTHS = (FB_WIDTH, 592)
SUPPORTED_FB_BYTES = tuple(width * FB_HEIGHT * 2 for width in SUPPORTED_FB_WIDTHS)

CMD_PACKET_SIZE = 512
REPLY_PACKET_SIZE = 64
DIAGNOSTIC_CHUNK = 16384
STATS_HEADER_SIZE = 512
DEFAULT_IN_PACKET = 64
STATS_TRACE = struct.Struct("<I2H6I")
STATS_NAMES = ("usb_rx", "prepare", "jpeg_decode", "finalize", "present", "total")

# EP0 vendor request 0x54 (0.14+): 64-byte USB diagnostic block, optionally followed by
# a device re-attach. Answers while Bulk OUT is wedged.
VENDOR_USB_DIAG = 0x54
USB_DIAG_MAGIC = 0x44554454  # "TDUD"
USB_INIT_PHY_SETTLE = 0x1    # init variant bits, see firmware/include/usbd.h
USB_INIT_CTRL_LOW_SET = 0x2
USB_INIT_LEGACY_SPEED = 0x4  # 0.13 speed check, for A/B tests only
# 0.15 experiment: bits 3-4 pick the UDC_SPEED (0x3B4)[1:0] value: 0 -> 2 (default), 1 -> 0, 2 -> 1, 3 -> 3
USB_INIT_SPEED_SHIFT = 3
USB_INIT_PHY_LEGACY = 0x20   # also write 0x13B to the PHY as up to 1.0 (breaks direct ESP32-S3 links)
USB_INIT_VARIANTS = tuple(range(64))
USB_SPEED_DECISIONS = {0: "undecided", 1: "high", 2: "full"}
# Device leaves the bus ~20 ms after the request, for 300 ms, then re-enumerates.
USB_SPEEDS = {1: "low", 2: "full", 3: "high"}  # libusb_speed values
USB_REATTACH_WAIT_S = 12.0
USB_DIAG_FIELDS = (
    "bus_resets", "cfg_hs_served", "cfg_fs_served", "speed_mixed", "fs_linestat",
    "in_failures", "reattaches", "line_stat", "speed_reg", "udc_ctrl",
    "ep9_dma_ctrl", "ep9_bulk_ctrl", "dma_int_stat",
)


@dataclass(frozen=True)
class UsbDiag:
    version: int
    init_variant: int
    hs_latched: bool
    configured: bool
    bus_resets: int
    cfg_hs_served: int   # configuration descriptors handed out as High-Speed
    cfg_fs_served: int   # ... as Full-Speed (on a High-Speed link: 64-byte pipes)
    speed_mixed: int     # speed samples that disagreed within one read
    fs_linestat: int     # raw 0x3B8 when the last Full-Speed descriptor went out
    in_failures: int
    reattaches: int
    line_stat: int
    speed_reg: int
    udc_ctrl: int
    ep9_dma_ctrl: int
    ep9_bulk_ctrl: int
    dma_int_stat: int
    bulk_out_active: bool
    bulk_out_complete: bool
    in_limit: int
    speed_decision: str = "high"   # 0.15+: "undecided" / "high" / "full" since the last bus reset
    fs_decisions: int = 0          # 0.15+: decisions that came out Full-Speed since boot
    last_fs_reads: int = 0         # 0.15+: Full-Speed reads among the 256 of the last decision

    def as_dict(self) -> dict:
        out = dict(self.__dict__)
        for key in ("fs_linestat", "line_stat", "speed_reg", "udc_ctrl", "ep9_dma_ctrl",
                    "ep9_bulk_ctrl", "dma_int_stat"):
            out[key] = f"0x{out[key]:08X}"
        return out


def parse_usb_diag(raw: bytes) -> UsbDiag:
    if len(raw) < 64:
        raise ValueError(f"Short USB diagnostic block: {len(raw)} < 64")
    words = struct.unpack_from("<16I", raw, 0)
    if words[0] != USB_DIAG_MAGIC:
        raise ValueError(f"Bad USB diagnostic magic: 0x{words[0]:08X}")
    head, flags = words[1], words[15]
    version, decision = head & 0xFF, (head >> 16) & 0xFF
    regs = list(words[2:15])
    extra: dict = {}
    if version >= 2:
        fs_word = regs[4]
        regs[4] = fs_word & 0xFFFF
        extra = {"speed_decision": USB_SPEED_DECISIONS.get(decision, str(decision)),
                 "fs_decisions": fs_word >> 16, "last_fs_reads": (flags >> 4) & 0x1FF}
    return UsbDiag(
        version, (head >> 8) & 0xFF, decision == 1, bool(head >> 24),
        *regs,
        bool(flags & 1), bool(flags & 2), flags >> 16, **extra,
    )


def request_usb_diag(dev, *, reattach: bool = False, variant: int | None = None,
                     timeout_ms: int = 1000) -> UsbDiag:
    """Read the EP0 diagnostic block from a claimed pyusb device (0.14+). With
    reattach=True the device then drops off the bus and re-enumerates, switching to
    init variant `variant` if given. Raises usb.core.USBError on older firmware."""
    if variant is not None and variant not in USB_INIT_VARIANTS:
        raise ValueError(f"init variant must be one of {USB_INIT_VARIANTS}")
    raw = bytes(dev.ctrl_transfer(0xC0, VENDOR_USB_DIAG, 1 if reattach else 0,
                                  0xFFFF if variant is None else variant, 64, timeout_ms))
    return parse_usb_diag(raw)


@dataclass(frozen=True)
class OpenReply:
    cmd: int
    status: int
    seq: int
    val0: int
    val1: int
    val2: int
    val3: int
    fw_ver: str
    capabilities: int = 0
    usb_in_failures: int = 0  # 0.13+: Bulk IN sends the device aborted since boot
    usb_reattaches: int = 0   # 0.13+: USB re-attaches the device made since boot


@dataclass(frozen=True)
class PresentState:
    front_addr: int
    back_age: int
    generation: int
    back_addr: int


@dataclass(frozen=True)
class WidgetUpdate:
    widget_id: int
    title: str | None = None
    value: str | None = None
    progress_pm: int | None = None
    chart_sample: int | None = None
    status: int | None = None
    accent: int | None = None

    def pack(self) -> bytes:
        if not 0 <= self.widget_id < 4:
            raise ValueError(f"widget_id must be 0..3, got {self.widget_id}")
        mask = 0
        if self.title is not None:
            mask |= DASH_UPD_TITLE
        if self.value is not None:
            mask |= DASH_UPD_VALUE
        if self.progress_pm is not None:
            mask |= DASH_UPD_PROGRESS
        if self.chart_sample is not None:
            mask |= DASH_UPD_SAMPLE
        if self.status is not None:
            mask |= DASH_UPD_STATUS
        if self.accent is not None:
            mask |= DASH_UPD_ACCENT
        t_bytes = (self.title or "").encode("ascii", errors="replace")[:15]
        v_bytes = (self.value or "").encode("ascii", errors="replace")[:23]
        return WIDGET_ITEM_STRUCT.pack(
            self.widget_id,
            mask,
            (self.status or 0) & 3,
            (self.accent or 0) % 6,
            max(0, min(1000, self.progress_pm or 0)),
            max(0, min(1000, self.chart_sample or 0)),
            t_bytes,
            v_bytes,
        )


@dataclass(frozen=True)
class OpenDeviceConfig:
    refresh_mode: int             # active profile (0 = 48 Hz, 1 = 55 Hz, 2 = 60 Hz)
    refresh_hz: int               # nominal rate of the active profile
    configured_refresh_mode: int  # profile used at the next boot if persisted
    brightness: int
    boot_brightness: int
    idle_timeout_ms: int
    boot_confirmed: bool
    boot_trusted: bool
    soft_rescued: bool
    in_packet: int = 512

    @classmethod
    def from_reply(cls, rep: "OpenReply") -> "OpenDeviceConfig":
        return cls(
            refresh_mode=rep.val0 & 0xFF,
            configured_refresh_mode=(rep.val0 >> 8) & 0xFF,
            refresh_hz=(rep.val0 >> 16) & 0xFFFF,
            brightness=rep.val1 & 0xFFFF,
            boot_brightness=(rep.val1 >> 16) & 0xFFFF,
            idle_timeout_ms=rep.val2,
            boot_confirmed=bool(rep.val3 & BOOT_CONFIRMED),
            boot_trusted=bool(rep.val3 & BOOT_TRUSTED),
            soft_rescued=bool(rep.val3 & BOOT_SOFT_RESCUED),
            in_packet=(rep.val3 >> 16) or 512,
        )


@dataclass(frozen=True)
class OpenDeviceInfo:
    fw_ver: str
    width: int
    height: int
    brightness: int
    target_fps: int
    boot_seq: int
    boot_confirmed: bool
    max_fb_bytes: int
    capabilities: int = 0

    @property
    def supports_jpeg(self) -> bool:
        return bool(self.capabilities & CAP_FRAME_JPEG)

    @property
    def supports_rect_raw(self) -> bool:
        return bool(self.capabilities & CAP_RECT_RAW)

    @property
    def supports_rect_jpeg(self) -> bool:
        return bool(self.capabilities & CAP_RECT_JPEG)

    @property
    def supports_triple_buf(self) -> bool:
        return bool(self.capabilities & CAP_TRIPLE_BUF)

    @property
    def supports_dashboard(self) -> bool:
        return bool(self.capabilities & CAP_DASHBOARD)

    @property
    def supports_usb_fs(self) -> bool:
        return bool(self.capabilities & CAP_USB_FS)

    @property
    def framebuffer_width(self) -> int:
        if self.max_fb_bytes not in SUPPORTED_FB_BYTES:
            raise ValueError(f"Unsupported display framebuffer size: {self.max_fb_bytes} bytes")
        return self.max_fb_bytes // (FB_HEIGHT * 2)


def build_open_cmd(
    cmd: int,
    *,
    seq: int = 1,
    flags: int = 0,
    payload_len: int = 0,
    arg0: int = 0,
    arg1: int = 0,
    arg2: int = 0,
    arg3: int = 0,
    inline_data: bytes = b"",
) -> bytes:
    if len(inline_data) > 480:
        raise ValueError(f"inline_data too large: {len(inline_data)} > 480")
    pkt = bytearray(CMD_PACKET_SIZE)
    struct.pack_into(
        "<IHHIIIIII",
        pkt,
        0,
        CMD_MAGIC,
        cmd,
        flags,
        seq,
        payload_len,
        arg0,
        arg1,
        arg2,
        arg3,
    )
    if inline_data:
        pkt[32 : 32 + len(inline_data)] = inline_data
    return bytes(pkt)


def parse_open_reply(raw: bytes) -> OpenReply:
    if len(raw) < REPLY_PACKET_SIZE:
        raise ValueError(f"Short TDOR reply: {len(raw)} < {REPLY_PACKET_SIZE}")
    magic, cmd, status, seq, v0, v1, v2, v3 = struct.unpack_from("<IHHIIIII", raw, 0)
    if magic != REPLY_MAGIC:
        raise ValueError(f"Bad TDOR reply magic: 0x{magic:08X}")
    fw_ver = raw[28:44].split(b"\x00", 1)[0].decode("ascii", errors="replace")
    capabilities, in_failures, reattaches = struct.unpack_from("<III", raw, 44)
    return OpenReply(
        cmd=cmd,
        status=status,
        seq=seq,
        val0=v0,
        val1=v1,
        val2=v2,
        val3=v3,
        fw_ver=fw_ver,
        capabilities=capabilities,
        usb_in_failures=in_failures,
        usb_reattaches=reattaches,
    )


class OpenTrofeoDevice:
    """Context-managed USB 2.0 HS handle for Trofeo Open Firmware (0416:540F)."""

    def __init__(self, vid: int = OPEN_VID, pid: int = OPEN_PID, timeout_ms: int = 5000) -> None:
        self.vid = vid
        self.pid = pid
        self.timeout_ms = timeout_ms
        self._dev = None
        self._usb_util = None
        self._seq = 0

    def open(self) -> "OpenTrofeoDevice":
        """Claim the device and prove Bulk OUT/IN with a first command. If that fails
        (seen on Windows right after enumeration: "Short command write: 64/512", then
        Bulk OUT dead while EP0 still answers), ask the device over EP0 to re-attach and
        try again, up to twice. TROFEO_NO_USB_RECOVERY=1 disables this for diagnosis."""
        self.usb_recoveries = 0
        retries = 0 if os.environ.get("TROFEO_NO_USB_RECOVERY") else 2
        self._dev, self._usb_util = claim_trofeo_usb(self.vid, self.pid)
        while True:
            try:
                self._probe()
                return self
            except Exception as exc:  # noqa: BLE001 - any failure of the first command
                if retries == 0 or not self._request_reattach():
                    self.close()
                    raise
                retries -= 1
                self.usb_recoveries += 1
                self.last_recovery_error = f"{type(exc).__name__}: {exc}"
                self.close()
                self._reclaim(USB_REATTACH_WAIT_S)

    def _probe(self) -> None:
        self.in_packet = 512
        # Long IN packets from this board fail on both macOS and Windows hosts
        # (see docs/USB_PROTOCOL.md), so readback uses 64-byte packets by default.
        # TROFEO_IN_PACKET=512 restores full-size packets for diagnosis.
        # Always set it: the device keeps the limit across re-attaches, so a session
        # that wants 512 must not inherit 64 from the previous one.
        wanted = int(os.environ.get("TROFEO_IN_PACKET") or DEFAULT_IN_PACKET)
        try:
            self.set_in_packet_size(wanted)
        except RuntimeError as exc:
            if "status=" not in str(exc):
                raise
            # firmware without the setting (< 0.11) keeps 512-byte packets
            self.in_packet = 512

    def _request_reattach(self, variant: int | None = None) -> bool:
        """Ask a 0.14+ device over EP0 to re-attach. False on older firmware."""
        try:
            self.last_usb_diag = request_usb_diag(self._dev, reattach=True, variant=variant)
            return True
        except Exception:  # noqa: BLE001 - older firmware stalls the request
            return False

    def _present(self) -> bool:
        return any(v == self.vid and p == self.pid for v, p, _ in list_usb_devices())

    def _reclaim(self, timeout_s: float) -> None:
        # Wait until the OS has seen the device leave (best effort): claiming the stale
        # entry would fail the next probe and waste a retry.
        gone_by = time.monotonic() + 2.0
        while self._present() and time.monotonic() < gone_by:
            time.sleep(0.05)
        deadline = time.monotonic() + timeout_s
        while True:
            try:
                self._dev, self._usb_util = claim_trofeo_usb(self.vid, self.pid)
                return
            except Exception:  # noqa: BLE001 - not enumerated yet
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.3)

    @property
    def usb_speed(self) -> str | None:
        """Negotiated USB speed as the host OS reports it: "high", "full", "low", "super",
        or None when unknown. Public; needs no command. Full speed works but caps
        streaming far below high speed."""
        assert self._dev is not None
        speed = getattr(self._dev, "speed", None)  # libusb: 1 low, 2 full, 3 high, 4+ super
        if speed:
            return USB_SPEEDS.get(speed, "super" if speed >= 4 else None)
        # Some backends cannot report the speed; the endpoint size gives it away.
        try:
            ep = self._dev.get_active_configuration()[(0, 0)][0]
            return {512: "high", 64: "full"}.get(ep.wMaxPacketSize & 0x7FF)
        except Exception:  # noqa: BLE001 - best effort
            return None

    @property
    def high_speed(self) -> bool | None:
        speed = self.usb_speed
        return None if speed is None else speed in ("high", "super")

    def usb_diag(self, *, reattach: bool = False, variant: int | None = None) -> UsbDiag:
        """EP0 diagnostic block (0.14+). With reattach=True the handle is reopened."""
        assert self._dev is not None
        diag = request_usb_diag(self._dev, reattach=reattach, variant=variant)
        if reattach:
            self.close()
            self.reopen(USB_REATTACH_WAIT_S)
        return diag

    def reopen(self, timeout_s: float = USB_REATTACH_WAIT_S) -> "OpenTrofeoDevice":
        """Open again after the device left the bus (re-attach or reboot)."""
        time.sleep(0.5)
        deadline = time.monotonic() + timeout_s
        while True:
            try:
                return self.open()
            except Exception:  # noqa: BLE001 - not back yet
                if time.monotonic() > deadline:
                    raise
                time.sleep(0.3)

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

    def __enter__(self) -> "OpenTrofeoDevice":
        return self.open()

    def __exit__(self, *_exc) -> None:
        self.close()

    def transact(
        self,
        cmd: int,
        *,
        flags: int = 0,
        arg0: int = 0,
        arg1: int = 0,
        arg2: int = 0,
        arg3: int = 0,
        payload: bytes = b"",
        inline_data: bytes = b"",
    ) -> OpenReply:
        assert self._dev is not None
        if payload and (len(payload) % 512) != 0:
            raise ValueError(f"Bulk payload must be 512-byte aligned, got {len(payload)}")
        self._seq += 1
        seq = self._seq
        pkt = build_open_cmd(
            cmd,
            seq=seq,
            flags=flags,
            payload_len=len(payload),
            arg0=arg0,
            arg1=arg1,
            arg2=arg2,
            arg3=arg3,
            inline_data=inline_data,
        )
        written = self._dev.write(EP_OUT, pkt, self.timeout_ms)
        if written != CMD_PACKET_SIZE:
            raise IOError(f"Short command write: {written}/{CMD_PACKET_SIZE}")
        if payload:
            written = self._dev.write(EP_OUT, payload, self.timeout_ms)
            if written != len(payload):
                raise IOError(f"Short bulk payload write: {written}/{len(payload)}")
        raw = bytes(self._dev.read(EP_IN, REPLY_PACKET_SIZE, self.timeout_ms))
        rep = parse_open_reply(raw)
        if rep.cmd != cmd or rep.seq != seq:
            raise RuntimeError(f"Unexpected TDOF reply: cmd=0x{rep.cmd:04X}, seq={rep.seq}")
        if rep.status != 0:
            raise RuntimeError(f"TDOF cmd 0x{cmd:04X} failed with status={rep.status} (val0=0x{rep.val0:X})")
        return rep

    def ping(self, token: int = 0x12345678) -> OpenReply:
        rep = self.transact(CMD_PING, arg0=token)
        expected = (token ^ 0xA5A55A5A) & 0xFFFFFFFF
        if rep.val0 != expected:
            raise RuntimeError(f"PING echo mismatch: got 0x{rep.val0:08X}, expected 0x{expected:08X}")
        return rep

    def set_in_packet_size(self, size: int) -> None:
        """Cap device Bulk IN packets (64..512). Small packets work around hosts that
        reject long IN packets from this board; reads get slower."""
        self.set_config(CONFIG_KEY_IN_PACKET, size, persist=False)
        self.in_packet = size

    def _read_in_packet(self, length: int, retries: int = 3):
        """Read one IN transfer. The device resends a packet the host rejected, so a
        transient error is retried after clearing the host-side endpoint halt."""
        import usb.core

        for attempt in range(retries + 1):
            try:
                return self._dev.read(EP_IN, length, self.timeout_ms)
            except usb.core.USBError as exc:
                if attempt == retries or exc.errno not in (5, 32):  # EIO, EPIPE
                    raise
                self.in_retries = getattr(self, "in_retries", 0) + 1
                try:
                    self._dev.clear_halt(EP_IN)
                except usb.core.USBError:
                    pass
        raise AssertionError("unreachable")

    def _read_bulk(self, size: int, chunk_size: int) -> bytes:
        assert self._dev is not None
        if getattr(self, "in_packet", 512) < 512:
            chunk_size = self.in_packet  # each short packet ends a transfer
        chunks = bytearray()
        while len(chunks) < size:
            length = min(chunk_size, size - len(chunks))
            block = self._read_in_packet(length)
            if len(block) != length:
                raise IOError(f"Short bulk read: {len(block)}/{length}")
            chunks.extend(block)
        return bytes(chunks)

    def read_memory(self, address: int, length: int) -> bytes:
        """Read a firmware-allowlisted scanout buffer range or TFT2 register."""
        if not 0 <= address <= 0xffffffff or not 0 < length <= FB_BYTES:
            raise ValueError("Invalid diagnostic address or length")
        reply = self.transact(CMD_READ_MEM, arg0=address, arg1=length)
        padded = (length + 511) & ~511
        if not reply.capabilities & CAP_READ_MEM or (reply.val0, reply.val1, reply.val2) != (length, padded, address):
            raise RuntimeError("Invalid READ_MEM response")
        return self._read_bulk(padded, DIAGNOSTIC_CHUNK)[:length]

    def read_framebuffer(self, address: int) -> bytes:
        if address not in FB_ADDRS:
            raise ValueError("Expected a scanout buffer address")
        return self.read_memory(address, FB_BYTES)

    def get_stats(self, *, reset: bool = False, include_trace: bool = False) -> dict:
        reply = self.transact(CMD_STATS, flags=int(reset))
        if (not reply.capabilities & CAP_STATS or not STATS_HEADER_SIZE <= reply.val0 <= 8704
                or reply.val0 % 512):
            raise RuntimeError("Invalid STATS response")
        wire = self._read_bulk(reply.val0, STATS_HEADER_SIZE)
        magic, hz, ticks, vsyncs, frames, errors, samples, control = struct.unpack_from("<8I", wire)
        if magic != 0x31535254 or not hz or samples > 256 or samples * STATS_TRACE.size > len(wire) - 512:
            raise RuntimeError("Invalid STATS header")
        traces = list(STATS_TRACE.iter_unpack(wire[512:512 + samples * STATS_TRACE.size]))
        stages = {}
        for index, name in enumerate(STATS_NAMES):
            count, max_ticks, total_ticks = struct.unpack_from("<IIQ", wire, 32 + index * 16)
            times = [trace[index + 3] for trace in traces if trace[2] == 0 and trace[index + 3]]
            stages[name] = dict(
                count=count, total_us=round(total_ticks * 1e6 / hz, 1), max_us=round(max_ticks * 1e6 / hz, 1),
                p50_us=round(median(times) * 1e6 / hz, 1) if times else None,
                p95_us=round((quantiles(times, n=20, method="inclusive")[18] if len(times) > 1
                              else times[0]) * 1e6 / hz, 1) if times else None,
            )
        result = dict(clock_hz=hz, ticks=ticks, vsyncs=vsyncs, frames=frames, errors=errors,
                      samples=samples, arm_control=control, stages=stages)
        if include_trace:
            result["trace"] = [
                dict(seq=seq, command=cmd, status=status, ticks=dict(zip(STATS_NAMES, timings)))
                for seq, cmd, status, *timings in traces
            ]
        return result

    def get_info(self) -> OpenDeviceInfo:
        rep = self.transact(CMD_INFO)
        return OpenDeviceInfo(
            fw_ver=rep.fw_ver,
            width=(rep.val0 >> 16) & 0xFFFF,
            height=rep.val0 & 0xFFFF,
            brightness=(rep.val1 >> 16) & 0xFFFF,
            target_fps=rep.val1 & 0xFFFF,
            boot_seq=(rep.val2 >> 16) & 0xFFFF,
            boot_confirmed=bool(rep.val2 & 0xFFFF),
            max_fb_bytes=rep.val3,
            capabilities=rep.capabilities,
        )

    def set_brightness(self, duty: int) -> None:
        if not 0 <= duty <= 100:
            raise ValueError(f"Brightness must be 0..100, got {duty}")
        self.transact(CMD_SET_BRIGHTNESS, arg0=duty)

    def set_display_cfg(
        self,
        fps: int,
        flags: int = 0,
        *,
        idle_timeout_ms: int | None = None,
    ) -> OpenReply:
        cmd_flags = 0
        arg2 = 0
        if idle_timeout_ms is not None:
            if not 0 <= idle_timeout_ms <= MAX_IDLE_TIMEOUT_MS:
                raise ValueError(f"Idle timeout must be 0..{MAX_IDLE_TIMEOUT_MS} ms, got {idle_timeout_ms}")
            cmd_flags |= CFG_FLAG_SET_IDLE_TIMEOUT
            arg2 = idle_timeout_ms
        return self.transact(CMD_SET_DISPLAY_CFG, flags=cmd_flags, arg0=fps, arg1=flags, arg2=arg2)

    def set_idle_timeout(self, timeout_ms: int) -> OpenReply:
        """Set stream idle standby timeout in milliseconds (0 disables auto-standby)."""
        if not 0 <= timeout_ms <= MAX_IDLE_TIMEOUT_MS:
            raise ValueError(f"Idle timeout must be 0..{MAX_IDLE_TIMEOUT_MS} ms, got {timeout_ms}")
        return self.transact(
            CMD_SET_DISPLAY_CFG,
            flags=CFG_FLAG_SET_IDLE_TIMEOUT | CFG_FLAG_IDLE_ONLY,
            arg2=timeout_ms,
        )

    def confirm_boot(self) -> OpenReply:
        return self.transact(CMD_CONFIRM_BOOT)

    def reboot_to_stock(self) -> OpenReply:
        return self.transact(CMD_REBOOT_STOCK)

    def get_config(self) -> OpenDeviceConfig:
        return OpenDeviceConfig.from_reply(self.transact(CMD_GET_CONFIG))

    def set_config(self, key: int, value: int, *, persist: bool = True) -> bool:
        """Set one runtime setting. Returns True when it only takes effect after a reboot."""
        rep = self.transact(CMD_SET_CONFIG, flags=CONFIG_FLAG_PERSIST if persist else 0, arg0=key, arg1=value)
        return bool(rep.val2)

    def set_refresh_rate(self, hz: int, *, persist: bool = True) -> bool:
        if hz not in REFRESH_MODES:
            raise ValueError(f"Refresh rate must be one of {sorted(REFRESH_MODES)}, got {hz}")
        return self.set_config(CONFIG_KEY_REFRESH_MODE, REFRESH_MODES[hz], persist=persist)

    def reboot(self) -> OpenReply:
        """Restart the open firmware. A fresh image must be confirmed first, or the device rejects this."""
        return self.transact(CMD_REBOOT)

    def bench_bulk(self, size_bytes: int = 1920 * 462 * 2, frames: int = 10, verify_sum: bool = False) -> float:
        """Benchmark sustained USB 2.0 HS Bulk OUT DMA throughput in MiB/s."""
        aligned = ((size_bytes + 511) // 512) * 512
        buf = bytes((i * 37) & 0xFF for i in range(aligned))
        expected_sum = sum(buf) & 0xFFFFFFFF if verify_sum else 0
        flags = 1 if verify_sum else 0

        t0 = time.perf_counter()
        for _ in range(frames):
            rep = self.transact(CMD_BULK_BENCH, flags=flags, payload=buf)
            if verify_sum and rep.val1 != expected_sum:
                raise RuntimeError(f"Bulk checksum mismatch: got 0x{rep.val1:08X}, expected 0x{expected_sum:08X}")
        dt = time.perf_counter() - t0
        mb_s = (aligned * frames) / (1024 * 1024) / dt
        return mb_s

    def send_raw_frame(
        self,
        fb_bytes: bytes | memoryview,
        *,
        wait_vsync: bool = False,
        hold: bool = False,
    ) -> OpenReply:
        """Send an RGB565 frame in the device's native layout and flip the buffers."""
        if len(fb_bytes) not in SUPPORTED_FB_BYTES:
            raise ValueError(f"Expected a native RGB565 framebuffer, got {len(fb_bytes)} bytes")
        flags = (FRAME_FLAG_VSYNC if wait_vsync else 0) | (FRAME_FLAG_HOLD if hold else 0)
        return self.transact(CMD_FRAME_RAW, flags=flags, payload=fb_bytes)

    def send_jpeg_frame(self, jpeg: bytes, *, vsync: bool = True, hold: bool = False) -> OpenReply:
        """Decode a native 544×1920 baseline JPEG and submit it for scanout."""
        if not 4 <= len(jpeg) <= MAX_JPEG_BYTES or jpeg[:2] != b"\xff\xd8" or jpeg[-2:] != b"\xff\xd9":
            raise ValueError("Expected a complete JPEG of at most 512 KiB")
        payload = jpeg + bytes(-len(jpeg) % 512)
        flags = (FRAME_FLAG_VSYNC if vsync else 0) | (FRAME_FLAG_HOLD if hold else 0)
        rep = self.transact(CMD_FRAME_JPEG, flags=flags, arg0=len(jpeg), payload=payload)
        if not rep.capabilities & CAP_FRAME_JPEG:
            raise RuntimeError("Upgrade the device to firmware with hardware JPEG support")
        return rep

    def query_present(self) -> PresentState:
        """Query the current scanout generation and VYUY back-buffer age."""
        rep = self.transact(CMD_PRESENT, flags=PRESENT_FLAG_QUERY)
        return PresentState(
            front_addr=rep.val0,
            back_age=rep.val1,
            generation=rep.val2,
            back_addr=rep.val3,
        )

    def send_rect_raw(
        self,
        x: int,
        y: int,
        width: int,
        height: int,
        vyuy: bytes | memoryview,
        *,
        generation: int,
        begin: bool = False,
    ) -> OpenReply:
        """Send a native-coordinate VYUY rectangle (x and width even)."""
        if (
            x < 0 or y < 0 or width <= 0 or height <= 0
            or (x & 1) or (width & 1)
            or x + width > FB_WIDTH or y + height > FB_HEIGHT
        ):
            raise ValueError(f"Invalid native rectangle ({x},{y} {width}x{height})")
        expected = width * height * 2
        if len(vyuy) != expected:
            raise ValueError(f"Expected {expected} VYUY bytes, got {len(vyuy)}")
        pad = (-expected) % 512
        payload = bytes(vyuy) + bytes(pad) if pad else vyuy
        return self.transact(
            CMD_RECT_RAW,
            flags=RECT_FLAG_BEGIN if begin else 0,
            arg0=(x & 0xFFFF) | ((y & 0xFFFF) << 16),
            arg1=(width & 0xFFFF) | ((height & 0xFFFF) << 16),
            arg2=generation,
            payload=payload,
        )

    def send_rect_jpeg(
        self,
        x: int,
        y: int,
        width: int,
        height: int,
        jpeg: bytes,
        *,
        generation: int,
        begin: bool = False,
    ) -> OpenReply:
        """Decode an MCU-aligned baseline JPEG into a native-coordinate rectangle."""
        if (
            x < 0 or y < 0 or width <= 0 or height <= 0
            or (x & 1) or (width & 7) or (height & 7)
            or x + width > FB_WIDTH or y + height > FB_HEIGHT
        ):
            raise ValueError(f"Invalid native JPEG rectangle ({x},{y} {width}x{height})")
        if not 4 <= len(jpeg) <= MAX_JPEG_BYTES or jpeg[:2] != b"\xff\xd8" or jpeg[-2:] != b"\xff\xd9":
            raise ValueError("Expected a complete JPEG of at most 512 KiB")
        payload = jpeg + bytes(-len(jpeg) % 512)
        return self.transact(
            CMD_RECT_JPEG,
            flags=RECT_FLAG_BEGIN if begin else 0,
            arg0=(x & 0xFFFF) | ((y & 0xFFFF) << 16),
            arg1=(width & 0xFFFF) | ((height & 0xFFFF) << 16),
            arg2=generation,
            arg3=len(jpeg),
            payload=payload,
        )

    def present(
        self,
        generation: int,
        *,
        vsync: bool = True,
        hold: bool = False,
    ) -> PresentState:
        """Commit the back buffer prepared by RECT_RAW/RECT_JPEG and return next buffer age."""
        flags = (FRAME_FLAG_VSYNC if vsync else 0) | (FRAME_FLAG_HOLD if hold else 0)
        rep = self.transact(CMD_PRESENT, flags=flags, arg0=generation)
        return PresentState(
            front_addr=rep.val0,
            back_age=rep.val1,
            generation=rep.val2,
            back_addr=rep.val3,
        )

    def select_layout(self, layout_id: int, *, vsync: bool = True, hold: bool = True) -> OpenReply:
        """Select a built-in firmware dashboard layout (0=off, 1=4-card, 2=2-wide+2-compact)."""
        if not 0 <= layout_id <= 2:
            raise ValueError(f"layout_id must be 0..2, got {layout_id}")
        flags = (FRAME_FLAG_VSYNC if vsync else 0) | (FRAME_FLAG_HOLD if hold else 0)
        return self.transact(CMD_LAYOUT_SELECT, flags=flags, arg0=layout_id)

    def send_widget_data(
        self,
        items: list[WidgetUpdate] | tuple[WidgetUpdate, ...],
        *,
        vsync: bool = True,
        hold: bool = True,
    ) -> OpenReply:
        """Update 1..8 dashboard widgets in a single 512-byte USB command packet."""
        if not 1 <= len(items) <= 8:
            raise ValueError(f"Expected 1..8 widget updates, got {len(items)}")
        inline = b"".join(item.pack() for item in items)
        flags = (FRAME_FLAG_VSYNC if vsync else 0) | (FRAME_FLAG_HOLD if hold else 0)
        return self.transact(CMD_WIDGET_DATA, flags=flags, arg0=len(items), inline_data=inline)

    def draw_test_pattern(self, tick: int = 0, *, wait_vsync: bool = False) -> OpenReply:
        flags = 2 if wait_vsync else 0
        return self.transact(CMD_TEST_PATTERN, flags=flags, arg0=tick)

    def fill_display(self, color: int, *, wait_vsync: bool = False) -> OpenReply:
        if not 0 <= color <= 0xFFFF:
            raise ValueError("Expected a 16-bit RGB565 color")
        return self.transact(CMD_FILL, flags=2 if wait_vsync else 0, arg0=color)

    def self_ota(self, raw_fw: bytes) -> OpenReply:
        if not 0 < len(raw_fw) <= MAX_SELF_OTA_BYTES:
            raise ValueError("Expected a nonempty firmware image of at most 512 KiB")
        if (len(raw_fw) % 512) != 0:
            raw_fw = raw_fw + bytes(512 - (len(raw_fw) % 512))
        csum = sum(raw_fw) & 0xFFFFFFFF
        return self.transact(CMD_SELF_OTA, arg0=csum, payload=raw_fw)
