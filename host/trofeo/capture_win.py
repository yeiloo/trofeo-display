"""Capture a Windows desktop region into the display's native orientation."""

from __future__ import annotations

import ctypes as c
from ctypes import wintypes as w
from io import BytesIO

import numpy as np

from .open_protocol import FB_HEIGHT, FB_WIDTH

SRCCOPY = 0x00CC0020
CAPTUREBLT = 0x40000000


class _BMIH(c.Structure):
    _fields_ = [
        ("biSize", w.DWORD), ("biWidth", w.LONG), ("biHeight", w.LONG),
        ("biPlanes", w.WORD), ("biBitCount", w.WORD), ("biCompression", w.DWORD),
        ("biSizeImage", w.DWORD), ("biXPelsPerMeter", w.LONG), ("biYPelsPerMeter", w.LONG),
        ("biClrUsed", w.DWORD), ("biClrImportant", w.DWORD),
    ]


class WinScreenCaptureNp:
    """Capture a screen region with BitBlt and encode it for the display."""

    def __init__(self, x: int, y: int, width: int, height: int, *,
                 active_x_offset: int = 0, active_w: int = 462, rotate: int = 90,
                 framebuffer_width: int = FB_WIDTH) -> None:
        if width <= 0 or height <= 0:
            raise ValueError("Capture width and height must be positive")
        if active_x_offset < 0 or active_w <= 0 or active_x_offset + active_w > framebuffer_width:
            raise ValueError(f"The active window must fit within the {framebuffer_width}-pixel framebuffer width")
        if rotate not in (90, 270):
            raise ValueError("Rotation must be 90 or 270 degrees")
        self.x, self.y, self.width, self.height = x, y, width, height
        self.framebuffer_width = framebuffer_width
        self.ox = active_x_offset
        self.aw = active_w
        self.k = -1 if rotate == 90 else 1  # np.rot90 direction (-1 = clockwise)
        u = c.WinDLL("user32", use_last_error=True)
        g = c.WinDLL("gdi32", use_last_error=True)
        H = c.c_void_p
        u.SetProcessDPIAware()
        # SM_XVIRTUALSCREEN through SM_CYVIRTUALSCREEN.
        left, top, virtual_w, virtual_h = (u.GetSystemMetrics(i) for i in range(76, 80))
        if x < left or y < top or x + width > left + virtual_w or y + height > top + virtual_h:
            raise ValueError(f"Capture region must fit within the desktop ({left},{top} {virtual_w}x{virtual_h})")
        u.GetDC.argtypes, u.GetDC.restype = [H], H
        u.ReleaseDC.argtypes = [H, H]
        g.CreateCompatibleDC.argtypes, g.CreateCompatibleDC.restype = [H], H
        g.SelectObject.argtypes, g.SelectObject.restype = [H, H], H
        g.DeleteObject.argtypes = [H]
        g.DeleteDC.argtypes = [H]
        g.CreateDIBSection.argtypes = [H, c.c_void_p, w.UINT, c.POINTER(c.c_void_p), H, w.DWORD]
        g.CreateDIBSection.restype = H
        g.BitBlt.argtypes = [H, c.c_int, c.c_int, c.c_int, c.c_int, H, c.c_int, c.c_int, w.DWORD]
        g.BitBlt.restype = w.BOOL
        g.GdiFlush.argtypes = []
        g.GdiFlush.restype = w.BOOL
        self.u, self.g = u, g

        self.sdc = self.mdc = self.hbmp = self.old = None
        try:
            self.sdc = u.GetDC(None)
            if not self.sdc:
                raise OSError("GetDC could not open the desktop")
            self.mdc = g.CreateCompatibleDC(self.sdc)
            if not self.mdc:
                raise OSError("CreateCompatibleDC failed")
            bmi = _BMIH()
            bmi.biSize = c.sizeof(_BMIH)
            bmi.biWidth, bmi.biHeight = width, -height
            bmi.biPlanes, bmi.biBitCount, bmi.biCompression = 1, 32, 0
            self.bits = c.c_void_p()
            self.hbmp = g.CreateDIBSection(self.mdc, c.byref(bmi), 0, c.byref(self.bits), None, 0)
            if not self.hbmp or not self.bits.value:
                raise OSError("CreateDIBSection(32bpp) failed")
            old = g.SelectObject(self.mdc, self.hbmp)
            if not old or old == c.c_void_p(-1).value:
                raise OSError("SelectObject could not select the capture bitmap")
            self.old = old
            self.nbytes = width * height * 4
            self.resize = (width, height) != (FB_HEIGHT, self.aw)
            if self.resize:
                self.rows = np.arange(FB_HEIGHT) * width // FB_HEIGHT
                self.cols = np.arange(self.aw) * height // self.aw
        except BaseException:
            self.close()
            raise

    def _grab_bgra(self) -> bytes:
        c.set_last_error(0)
        if not self.g.BitBlt(self.mdc, 0, 0, self.width, self.height,
                             self.sdc, self.x, self.y, SRCCOPY | CAPTUREBLT):
            error = c.get_last_error()
            raise OSError(f"BitBlt could not capture the desktop (Win32 error {error})")
        if not self.g.GdiFlush():
            raise OSError("GdiFlush failed after desktop capture")
        return c.string_at(self.bits, self.nbytes)

    def grab_frame(self) -> bytes:
        a = np.frombuffer(self._grab_bgra(), dtype=np.uint8)
        a = a.reshape(self.height, self.width, 4)  # BGRA
        r = a[..., 2].astype(np.uint16)
        gr = a[..., 1].astype(np.uint16)
        b = a[..., 0].astype(np.uint16)
        px = ((r >> 3) << 11) | ((gr >> 2) << 5) | (b >> 3)
        rot = np.rot90(px, k=self.k)
        if self.resize:
            rot = rot[self.rows[:, None], self.cols]
        out = np.zeros((FB_HEIGHT, self.framebuffer_width), dtype="<u2")
        out[:, self.ox:self.ox + self.aw] = rot
        return out.tobytes()

    def grab_native_rgb(self, timeout_ms: int = 0) -> tuple[np.ndarray, bool]:
        """Capture into a native (1920, framebuffer_width, 3) uint8 RGB array."""
        _ = timeout_ms
        a = np.frombuffer(self._grab_bgra(), dtype=np.uint8).reshape(self.height, self.width, 4)
        rgb = a[:, :, 2::-1]
        rot = np.rot90(rgb, k=self.k)
        if self.resize:
            rot = rot[self.rows[:, None], self.cols]
        out = np.zeros((FB_HEIGHT, self.framebuffer_width, 3), dtype=np.uint8)
        out[:, self.ox:self.ox + self.aw, :] = rot
        return out, True

    def grab_jpeg(self, *, quality: int, subsampling: str) -> bytes:
        from PIL import Image

        image = Image.frombytes("RGB", (self.width, self.height), self._grab_bgra(), "raw", "BGRX")
        rotation = Image.Transpose.ROTATE_270 if self.k == -1 else Image.Transpose.ROTATE_90
        image = image.transpose(rotation)
        if self.resize:
            image = image.resize((self.aw, FB_HEIGHT), Image.Resampling.NEAREST)
        native = Image.new("RGB", (self.framebuffer_width, FB_HEIGHT))
        native.paste(image, (self.ox, 0))
        with BytesIO() as buf:
            native.save(buf, "JPEG", quality=quality, subsampling=subsampling)
            return buf.getvalue()

    def close(self) -> None:
        if self.old:
            self.g.SelectObject(self.mdc, self.old)
            self.old = None
        if self.hbmp:
            self.g.DeleteObject(self.hbmp)
            self.hbmp = None
        if self.mdc:
            self.g.DeleteDC(self.mdc)
            self.mdc = None
        if self.sdc:
            self.u.ReleaseDC(None, self.sdc)
            self.sdc = None

    def __enter__(self) -> "WinScreenCaptureNp":
        return self

    def __exit__(self, *_exc) -> None:
        self.close()
