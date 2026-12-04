"""Safe OTA packaging, verification, and flashing workflow for Trofeo Vision 9.16"."""

from __future__ import annotations

from dataclasses import dataclass
import errno
from hashlib import sha256
import math
import struct
import time

from .ly_protocol import LyDevice, MAX_OTA_RAW_BYTES


@dataclass(frozen=True)
class OtaImageInfo:
    raw_size: int
    ota_size: int
    checksum_be32: int
    sha256_raw: str
    looks_like_arm_vector_table: bool


def compute_ota_checksum(raw_fw: bytes) -> int:
    """32-bit unsigned byte sum required by the stock LY OTA verifier."""
    return sum(raw_fw) & 0xFFFFFFFF


def looks_like_arm_image(raw_fw: bytes) -> bool:
    """Sanity check: ARMv5 vector table usually starts with LDR PC or B instruction (0xEA.. / 0xE59FF...)."""
    if len(raw_fw) < 32:
        return False
    (word0,) = struct.unpack_from("<I", raw_fw, 0)
    is_b = (word0 & 0xFF000000) == 0xEA000000
    is_ldr_pc = (word0 & 0xFFFFF000) == 0xE59FF000
    return is_b or is_ldr_pc


def pack_ota_image(raw_fw: bytes) -> tuple[bytes, OtaImageInfo]:
    """Append big-endian u32 byte-sum trailer required by stock LY OTA."""
    if not raw_fw:
        raise ValueError("Firmware image is empty")
    if len(raw_fw) > MAX_OTA_RAW_BYTES:
        raise ValueError(f"Firmware image too large: {len(raw_fw)} > {MAX_OTA_RAW_BYTES} bytes")
    checksum = compute_ota_checksum(raw_fw)
    ota_bytes = raw_fw + struct.pack(">I", checksum)
    info = OtaImageInfo(
        raw_size=len(raw_fw),
        ota_size=len(ota_bytes),
        checksum_be32=checksum,
        sha256_raw=sha256(raw_fw).hexdigest(),
        looks_like_arm_vector_table=looks_like_arm_image(raw_fw),
    )
    return ota_bytes, info


def verify_ota_payload(ota_bytes: bytes) -> bool:
    """Verify that the trailing 4-byte big-endian checksum matches the preceding bytes."""
    if len(ota_bytes) < 5:
        return False
    expected = compute_ota_checksum(ota_bytes[:-4])
    (actual,) = struct.unpack_from(">I", ota_bytes, len(ota_bytes) - 4)
    return expected == actual


def flash_ota(
    dev: LyDevice,
    raw_fw: bytes,
    *,
    poll_timeout_s: float = 45.0,
    on_upload_progress=None,
    on_flash_progress=None,
) -> list[int]:
    """Poll for 100% or a USB disconnect after 90%; verify the next boot separately."""
    from usb.core import USBError

    if not math.isfinite(poll_timeout_s) or poll_timeout_s <= 0:
        raise ValueError("OTA poll timeout must be finite and positive")
    ota_bytes, _info = pack_ota_image(raw_fw)
    dev.send_ota_payload(ota_bytes, progress_cb=on_upload_progress)

    seen_progress: list[int] = []
    deadline = time.monotonic() + poll_timeout_s
    last_val = -1
    while time.monotonic() < deadline:
        time.sleep(0.25)
        try:
            pct = dev.get_ota_progress()
        except USBError as exc:
            if last_val >= 90 and exc.errno == errno.ENODEV:
                return seen_progress
            raise
        if not 0 <= pct <= 100:
            raise RuntimeError(f"Invalid device OTA progress: {pct}%")
        if pct != last_val:
            seen_progress.append(pct)
            last_val = pct
            if on_flash_progress is not None:
                on_flash_progress(pct)
        if pct == 100:
            return seen_progress
    raise TimeoutError(f"OTA completion was not observed (progress: {seen_progress}). Check USB enumeration before retrying.")
