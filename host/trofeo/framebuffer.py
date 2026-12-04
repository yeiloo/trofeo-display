"""Compare native scanout buffers against the RGB565 wire image or a JPEG reference."""

from io import BytesIO
from math import log10
from typing import NamedTuple


class FramebufferComparison(NamedTuple):
    exact: bool
    max_rgb_error: int
    psnr_db: float | None
    max_luma_error: int | None


def _rgb565(pixels):
    import numpy as np

    r, g, b = (pixels >> 11) & 31, (pixels >> 5) & 63, pixels & 31
    return np.stack(((r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)), axis=-1)


def _rgb_from_ycbcr(y, u, v):
    import numpy as np

    y, u, v = y.astype(np.float32), u.astype(np.float32) - 128, v.astype(np.float32) - 128
    rgb = np.stack((y + 1.402 * v, y - 0.344136 * u - 0.714136 * v, y + 1.772 * u), axis=-1)
    return np.clip(np.rint(rgb), 0, 255).astype(np.int16)


def rgb_to_vyuy(rgb) -> bytes:
    """Pack an (H, W, 3) uint8 RGB array into GP328xxA VYUY (V0, Y0, U0, Y1) bytes."""
    import numpy as np

    arr = np.asarray(rgb, dtype=np.float32)
    if arr.ndim != 3 or arr.shape[2] != 3 or (arr.shape[1] & 1):
        raise ValueError("Expected an (H, W, 3) RGB array with even width")
    r, g, b = arr[:, :, 0], arr[:, :, 1], arr[:, :, 2]
    y = np.clip(np.rint(0.299 * r + 0.587 * g + 0.114 * b), 0, 255).astype(np.uint8)
    u = np.clip(np.rint(-0.168736 * r - 0.331264 * g + 0.5 * b + 128.0), 0, 255)
    v = np.clip(np.rint(0.5 * r - 0.418688 * g - 0.081312 * b + 128.0), 0, 255)
    u2 = np.rint(0.5 * (u[:, 0::2] + u[:, 1::2])).astype(np.uint8)
    v2 = np.rint(0.5 * (v[:, 0::2] + v[:, 1::2])).astype(np.uint8)
    out = np.empty((arr.shape[0], arr.shape[1] // 2, 4), dtype=np.uint8)
    out[:, :, 0] = v2
    out[:, :, 1] = y[:, 0::2]
    out[:, :, 2] = u2
    out[:, :, 3] = y[:, 1::2]
    return out.tobytes()


def vyuy_to_rgb(vyuy: bytes, width: int, height: int):
    """Unpack GP328xxA VYUY bytes into an (H, W, 3) int16 RGB array."""
    import numpy as np

    packed = np.frombuffer(vyuy, dtype=np.uint8).reshape(height, width // 2, 4)
    y = packed[:, :, (1, 3)].reshape(height, width)
    u = np.repeat(packed[:, :, 2], 2, axis=1)
    v = np.repeat(packed[:, :, 0], 2, axis=1)
    return _rgb_from_ycbcr(y, u, v), y


def compare_vyuy_framebuffer(actual: bytes, expected_vyuy: bytes, *, width: int = 544,
                             height: int = 1920) -> FramebufferComparison:
    """Compare two native VYUY buffers (exact byte check + luma/RGB error and PSNR)."""
    import numpy as np

    if width <= 0 or height <= 0 or width % 2 or len(actual) != width * height * 2 or len(expected_vyuy) != len(actual):
        raise ValueError("Invalid VYUY dimensions or buffer length")
    if actual == expected_vyuy:
        return FramebufferComparison(True, 0, None, 0)
    got_rgb, got_y = vyuy_to_rgb(actual, width, height)
    ref_rgb, ref_y = vyuy_to_rgb(expected_vyuy, width, height)
    luma_error = int(np.max(np.abs(got_y.astype(np.int16) - ref_y.astype(np.int16))))
    error = got_rgb - ref_rgb
    peak = int(np.max(np.abs(error)))
    mse = float(np.mean(error.astype(np.float32) ** 2))
    return FramebufferComparison(peak == 0 and luma_error == 0, peak,
                                 round(10 * log10(255 ** 2 / mse), 3) if mse else None, luma_error)


def compare_framebuffer(actual: bytes, expected: bytes, *, width: int = 544, height: int = 1920,
                        jpeg: bool = False) -> FramebufferComparison:
    """Return RGB error and PSNR. An exact match has no finite PSNR."""
    import numpy as np

    if width <= 0 or height <= 0 or width % 2 or len(actual) != width * height * 2:
        raise ValueError("Invalid scanout dimensions or buffer length")
    luma_error = None
    if jpeg:
        from PIL import Image

        with Image.open(BytesIO(expected)) as image:
            if image.size != (width, height):
                raise ValueError("JPEG dimensions do not match native scanout")
            image.draft("YCbCr", image.size)
            reference = np.asarray(image.convert("YCbCr"), dtype=np.int16)
        packed = np.frombuffer(actual, dtype=np.uint8).reshape(height, width // 2, 4)
        y = packed[:, :, (1, 3)].reshape(height, width)
        u = np.repeat(packed[:, :, 2], 2, axis=1)
        v = np.repeat(packed[:, :, 0], 2, axis=1)
        luma_error = int(np.max(np.abs(y.astype(np.int16) - reference[:, :, 0])))
        got = _rgb_from_ycbcr(y, u, v)
        ref = _rgb_from_ycbcr(*reference.transpose(2, 0, 1))
    else:
        if len(expected) != len(actual):
            raise ValueError("RGB565 reference size does not match scanout")
        got = _rgb565(np.frombuffer(actual, dtype="<u2")).astype(np.int16)
        ref = _rgb565(np.frombuffer(expected, dtype="<u2")).astype(np.int16)
    error = got - ref
    peak = int(np.max(np.abs(error)))
    mse = float(np.mean(error.astype(np.float32) ** 2))
    return FramebufferComparison(peak == 0, peak, round(10 * log10(255 ** 2 / mse), 3) if mse else None, luma_error)
