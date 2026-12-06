"""TDOF over Wi-Fi: talk to the screen through an ESP32-S3 bridge (tcp/5410).

The bridge forwards each command (512-byte header + payload) to the screen's USB
port and returns the 64-byte reply, so this class is a drop-in replacement for
OpenTrofeoDevice:

    with NetTrofeoDevice("192.0.2.10") as dev:
        dev.send_jpeg_frame(jpeg, hold=True)

Rectangle commands are pipelined: their replies are collected when the next
other command (normally PRESENT) is sent, so a frame costs one network round
trip instead of one per rectangle. Commands that return extra Bulk IN data
(READ_MEM, STATS) are not relayed by the bridge.
"""

from __future__ import annotations

import socket
from collections import deque

from .open_protocol import (
    CMD_PACKET_SIZE,
    CMD_RECT_JPEG,
    CMD_RECT_RAW,
    REPLY_PACKET_SIZE,
    OpenReply,
    OpenTrofeoDevice,
    build_open_cmd,
    parse_open_reply,
)

BRIDGE_PORT = 5410
_PIPELINED = {CMD_RECT_RAW, CMD_RECT_JPEG}
_STATUS_BRIDGE = 0x00FE


class NetTrofeoDevice(OpenTrofeoDevice):
    def __init__(self, host: str, port: int = BRIDGE_PORT, timeout_ms: int = 5000) -> None:
        super().__init__(timeout_ms=timeout_ms)
        self.host, self.port = host, port
        self._sock: socket.socket | None = None
        self._pending: deque[tuple[int, int]] = deque()

    def open(self) -> "NetTrofeoDevice":
        self._sock = socket.create_connection((self.host, self.port), timeout=self.timeout_ms / 1000)
        self._sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self._dev = self._sock  # base-class methods only check that a device is open
        self.usb_recoveries = 0
        self._probe()
        return self

    def close(self) -> None:
        if self._sock is not None:
            try:
                self._drain()
            except Exception:  # noqa: BLE001 - closing anyway
                pass
            self._sock.close()
        self._sock = None
        self._dev = None

    def _recv_exact(self, n: int) -> bytes:
        assert self._sock is not None
        buf = bytearray()
        while len(buf) < n:
            chunk = self._sock.recv(n - len(buf))
            if not chunk:
                raise ConnectionError("ESP32 bridge closed the connection")
            buf += chunk
        return bytes(buf)

    def _read_reply(self, cmd: int, seq: int) -> OpenReply:
        rep = parse_open_reply(self._recv_exact(REPLY_PACKET_SIZE))
        if rep.cmd != cmd or rep.seq != seq:
            raise RuntimeError(f"Unexpected TDOF reply: cmd=0x{rep.cmd:04X}, seq={rep.seq}")
        if rep.status == _STATUS_BRIDGE:
            raise ConnectionError(f"ESP32 bridge: screen did not answer cmd 0x{cmd:04X} (esp_err 0x{rep.val0:X})")
        if rep.status != 0:
            raise RuntimeError(f"TDOF cmd 0x{cmd:04X} failed with status={rep.status} (val0=0x{rep.val0:X})")
        return rep

    def _drain(self) -> None:
        while self._pending:
            cmd, seq = self._pending.popleft()
            self._read_reply(cmd, seq)

    def transact(self, cmd: int, *, flags: int = 0, arg0: int = 0, arg1: int = 0, arg2: int = 0,
                 arg3: int = 0, payload: bytes = b"", inline_data: bytes = b"") -> OpenReply:
        assert self._sock is not None, "device is not open"
        if payload and (len(payload) % 512) != 0:
            raise ValueError(f"Bulk payload must be 512-byte aligned, got {len(payload)}")
        self._seq += 1
        seq = self._seq
        pkt = build_open_cmd(cmd, seq=seq, flags=flags, payload_len=len(payload), arg0=arg0, arg1=arg1,
                             arg2=arg2, arg3=arg3, inline_data=inline_data)
        assert len(pkt) == CMD_PACKET_SIZE
        self._sock.sendall(pkt)
        if payload:
            self._sock.sendall(payload)
        if cmd in _PIPELINED:
            self._pending.append((cmd, seq))
            return OpenReply(cmd=cmd, status=0, seq=seq, val0=len(payload), val1=0, val2=0, val3=0, fw_ver="")
        self._drain()
        return self._read_reply(cmd, seq)

    def _request_reattach(self, variant: int | None = None) -> bool:
        return False  # EP0 is on the ESP32 side of the bridge

    def _read_in_packet(self, length: int, retries: int = 3):
        raise NotImplementedError("Bulk IN readback (READ_MEM, STATS) is not relayed by the ESP32 bridge")
