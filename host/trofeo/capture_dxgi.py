"""Zero-dependency Windows DXGI Desktop Duplication capture (ctypes COM)."""

from __future__ import annotations

import ctypes as c
from ctypes import wintypes as w
import numpy as np

from .open_protocol import FB_HEIGHT, FB_WIDTH

S_OK = 0
DXGI_ERROR_WAIT_TIMEOUT = 0x887A0027
DXGI_ERROR_ACCESS_LOST = 0x887A0026
DXGI_ERROR_NOT_FOUND = 0x887A0002

D3D_DRIVER_TYPE_HARDWARE = 1
D3D11_SDK_VERSION = 7
D3D11_USAGE_STAGING = 3
D3D11_CPU_ACCESS_READ = 0x20000
D3D11_MAP_READ = 1


class GUID(c.Structure):
    _fields_ = [
        ("Data1", w.DWORD),
        ("Data2", w.WORD),
        ("Data3", w.WORD),
        ("Data4", c.c_ubyte * 8),
    ]

    @classmethod
    def from_str(cls, text: str) -> "GUID":
        parts = text.strip("{}").split("-")
        d1 = int(parts[0], 16)
        d2 = int(parts[1], 16)
        d3 = int(parts[2], 16)
        d4 = bytes.fromhex(parts[3] + parts[4])
        return cls(d1, d2, d3, (c.c_ubyte * 8)(*d4))


IID_IDXGIDevice = GUID.from_str("54ec77fa-1377-44e6-8c32-88fd5f44c84c")
IID_IDXGIAdapter = GUID.from_str("2411e7e1-12ac-4ccf-bd14-9798e8534dc0")
IID_IDXGIOutput1 = GUID.from_str("00cddea8-939b-4b83-a340-a685226666cc")
IID_ID3D11Texture2D = GUID.from_str("6f15aaf2-d208-4e89-9ab4-489535d34f9c")


class DXGI_OUTPUT_DESC(c.Structure):
    _fields_ = [
        ("DeviceName", w.WCHAR * 32),
        ("DesktopCoordinates", w.RECT),
        ("AttachedToDesktop", w.BOOL),
        ("Rotation", w.UINT),
        ("Monitor", w.HANDLE),
    ]


class DXGI_OUTDUPL_POINTER_POSITION(c.Structure):
    _fields_ = [("Position", w.POINT), ("Visible", w.BOOL)]


class DXGI_OUTDUPL_FRAME_INFO(c.Structure):
    _fields_ = [
        ("LastPresentTime", c.c_int64),
        ("LastMouseUpdateTime", c.c_int64),
        ("AccumulatedFrames", w.UINT),
        ("RectsCoalesced", w.BOOL),
        ("ProtectedContentMaskedOut", w.BOOL),
        ("PointerPosition", DXGI_OUTDUPL_POINTER_POSITION),
        ("TotalMetadataBufferSize", w.UINT),
        ("PointerShapeBufferSize", w.UINT),
    ]


class DXGI_SAMPLE_DESC(c.Structure):
    _fields_ = [("Count", w.UINT), ("Quality", w.UINT)]


class D3D11_TEXTURE2D_DESC(c.Structure):
    _fields_ = [
        ("Width", w.UINT),
        ("Height", w.UINT),
        ("MipLevels", w.UINT),
        ("ArraySize", w.UINT),
        ("Format", w.UINT),
        ("SampleDesc", DXGI_SAMPLE_DESC),
        ("Usage", w.UINT),
        ("BindFlags", w.UINT),
        ("CPUAccessFlags", w.UINT),
        ("MiscFlags", w.UINT),
    ]


class D3D11_BOX(c.Structure):
    _fields_ = [
        ("left", w.UINT),
        ("top", w.UINT),
        ("front", w.UINT),
        ("right", w.UINT),
        ("bottom", w.UINT),
        ("back", w.UINT),
    ]


class D3D11_MAPPED_SUBRESOURCE(c.Structure):
    _fields_ = [
        ("pData", c.c_void_p),
        ("RowPitch", w.UINT),
        ("DepthPitch", w.UINT),
    ]


def _vcall(obj_ptr: c.c_void_p, slot: int, restype, argtypes, *args):
    vtable = c.cast(obj_ptr, c.POINTER(c.POINTER(c.c_void_p))).contents
    fn_type = c.WINFUNCTYPE(restype, c.c_void_p, *argtypes)
    fn = fn_type(vtable[slot])
    return fn(obj_ptr, *args)


def _release(ptr: c.c_void_p | None) -> None:
    if ptr and ptr.value:
        _vcall(ptr, 2, w.ULONG, [])


def _hr(value: int) -> int:
    return value & 0xFFFFFFFF


class WinDxgiCapture:
    """Capture a Windows desktop region via DXGI Desktop Duplication into native RGB (1920, 544, 3)."""

    def __init__(
        self,
        x: int,
        y: int,
        width: int,
        height: int,
        *,
        active_x_offset: int = 0,
        active_w: int = 462,
        rotate: int = 270,
        framebuffer_width: int = FB_WIDTH,
    ) -> None:
        if width <= 0 or height <= 0:
            raise ValueError("Capture width and height must be positive")
        if active_x_offset < 0 or active_w <= 0 or active_x_offset + active_w > framebuffer_width:
            raise ValueError(f"Active window must fit within {framebuffer_width} px")
        if rotate not in (90, 270):
            raise ValueError("Rotation must be 90 or 270 degrees")

        self.x, self.y, self.width, self.height = x, y, width, height
        self.ox, self.aw = active_x_offset, active_w
        self.framebuffer_width = framebuffer_width
        self.k = -1 if rotate == 90 else 1
        self.resize = (width, height) != (FB_HEIGHT, active_w)
        if self.resize:
            self.rows = np.arange(FB_HEIGHT) * width // FB_HEIGHT
            self.cols = np.arange(active_w) * height // active_w

        self._device: c.c_void_p | None = None
        self._context: c.c_void_p | None = None
        self._dupl: c.c_void_p | None = None
        self._staging: c.c_void_p | None = None
        self._box = D3D11_BOX()
        self._last_native: np.ndarray | None = None

        try:
            self._init_dxgi()
        except BaseException:
            self.close()
            raise

    def _init_dxgi(self) -> None:
        user32 = c.WinDLL("user32", use_last_error=True)
        user32.SetProcessDPIAware()

        d3d11 = c.WinDLL("d3d11")
        d3d11.D3D11CreateDevice.argtypes = [
            c.c_void_p, w.UINT, c.c_void_p, w.UINT,
            c.c_void_p, w.UINT, w.UINT,
            c.POINTER(c.c_void_p), c.POINTER(w.UINT), c.POINTER(c.c_void_p),
        ]
        d3d11.D3D11CreateDevice.restype = c.c_uint32

        dev = c.c_void_p()
        ctx = c.c_void_p()
        fl = w.UINT()
        hr = _hr(d3d11.D3D11CreateDevice(
            None, D3D_DRIVER_TYPE_HARDWARE, None, 0,
            None, 0, D3D11_SDK_VERSION,
            c.byref(dev), c.byref(fl), c.byref(ctx),
        ))
        if hr != S_OK or not dev.value:
            raise OSError(f"D3D11CreateDevice failed: 0x{hr:08X}")
        self._device, self._context = dev, ctx

        dxgi_dev = c.c_void_p()
        hr = _hr(_vcall(dev, 0, c.c_uint32, [c.POINTER(GUID), c.POINTER(c.c_void_p)],
                        c.byref(IID_IDXGIDevice), c.byref(dxgi_dev)))
        if hr != S_OK:
            raise OSError(f"QueryInterface(IDXGIDevice) failed: 0x{hr:08X}")

        adapter = c.c_void_p()
        try:
            # IDXGIObject::GetParent is slot 6
            hr = _hr(_vcall(dxgi_dev, 6, c.c_uint32, [c.POINTER(GUID), c.POINTER(c.c_void_p)],
                            c.byref(IID_IDXGIAdapter), c.byref(adapter)))
            if hr != S_OK:
                raise OSError(f"IDXGIDevice::GetParent(IDXGIAdapter) failed: 0x{hr:08X}")
        finally:
            _release(dxgi_dev)

        chosen_output = None
        chosen_desc = None
        try:
            idx = 0
            while True:
                out = c.c_void_p()
                # IDXGIAdapter::EnumOutputs is slot 7
                hr = _hr(_vcall(adapter, 7, c.c_uint32, [w.UINT, c.POINTER(c.c_void_p)],
                                idx, c.byref(out)))
                if hr == DXGI_ERROR_NOT_FOUND:
                    break
                if hr != S_OK:
                    raise OSError(f"EnumOutputs({idx}) failed: 0x{hr:08X}")
                desc = DXGI_OUTPUT_DESC()
                # IDXGIOutput::GetDesc is slot 7
                hr = _hr(_vcall(out, 7, c.c_uint32, [c.POINTER(DXGI_OUTPUT_DESC)], c.byref(desc)))
                if hr == S_OK and desc.AttachedToDesktop:
                    r = desc.DesktopCoordinates
                    if (self.x >= r.left and self.y >= r.top
                            and self.x + self.width <= r.right
                            and self.y + self.height <= r.bottom):
                        chosen_output = out
                        chosen_desc = desc
                        break
                _release(out)
                idx += 1
        finally:
            _release(adapter)

        if chosen_output is None or chosen_desc is None:
            raise OSError("Capture region does not fall within a single DXGI desktop output")

        out1 = c.c_void_p()
        try:
            hr = _hr(_vcall(chosen_output, 0, c.c_uint32, [c.POINTER(GUID), c.POINTER(c.c_void_p)],
                            c.byref(IID_IDXGIOutput1), c.byref(out1)))
            if hr != S_OK:
                raise OSError(f"QueryInterface(IDXGIOutput1) failed: 0x{hr:08X}")
        finally:
            _release(chosen_output)

        dupl = c.c_void_p()
        try:
            # IDXGIOutput1::DuplicateOutput is slot 22
            hr = _hr(_vcall(out1, 22, c.c_uint32, [c.c_void_p, c.POINTER(c.c_void_p)],
                            dev, c.byref(dupl)))
            if hr != S_OK or not dupl.value:
                raise OSError(f"IDXGIOutput1::DuplicateOutput failed: 0x{hr:08X}")
            self._dupl = dupl
        finally:
            _release(out1)

        r = chosen_desc.DesktopCoordinates
        rel_x = self.x - r.left
        rel_y = self.y - r.top
        self._box = D3D11_BOX(rel_x, rel_y, 0, rel_x + self.width, rel_y + self.height, 1)

        tex_desc = D3D11_TEXTURE2D_DESC(
            Width=self.width,
            Height=self.height,
            MipLevels=1,
            ArraySize=1,
            Format=87,  # DXGI_FORMAT_B8G8R8A8_UNORM
            SampleDesc=DXGI_SAMPLE_DESC(1, 0),
            Usage=D3D11_USAGE_STAGING,
            BindFlags=0,
            CPUAccessFlags=D3D11_CPU_ACCESS_READ,
            MiscFlags=0,
        )
        staging = c.c_void_p()
        # ID3D11Device::CreateTexture2D is slot 5
        hr = _hr(_vcall(dev, 5, c.c_uint32,
                        [c.POINTER(D3D11_TEXTURE2D_DESC), c.c_void_p, c.POINTER(c.c_void_p)],
                        c.byref(tex_desc), None, c.byref(staging)))
        if hr != S_OK or not staging.value:
            raise OSError(f"CreateTexture2D(STAGING) failed: 0x{hr:08X}")
        self._staging = staging

    def _bgra_to_native_rgb(self, bgra: np.ndarray) -> np.ndarray:
        rgb = bgra[:, :, 2::-1]  # BGRA -> RGB view
        rot = np.rot90(rgb, k=self.k)
        if self.resize:
            rot = rot[self.rows[:, None], self.cols]
        out = np.zeros((FB_HEIGHT, self.framebuffer_width, 3), dtype=np.uint8)
        out[:, self.ox:self.ox + self.aw, :] = rot
        return out

    def grab_native_rgb(self, timeout_ms: int = 16) -> tuple[np.ndarray | None, bool]:
        """Return (native_rgb, changed). When nothing changed on screen, returns (last, False)."""
        assert self._dupl and self._context and self._staging
        frame_info = DXGI_OUTDUPL_FRAME_INFO()
        resource = c.c_void_p()
        # IDXGIOutputDuplication::AcquireNextFrame is slot 8
        hr = _hr(_vcall(self._dupl, 8, c.c_uint32,
                        [w.UINT, c.POINTER(DXGI_OUTDUPL_FRAME_INFO), c.POINTER(c.c_void_p)],
                        timeout_ms, c.byref(frame_info), c.byref(resource)))
        if hr == DXGI_ERROR_WAIT_TIMEOUT:
            return self._last_native, False
        if hr != S_OK:
            raise OSError(f"AcquireNextFrame failed: 0x{hr:08X}")

        try:
            tex = c.c_void_p()
            hr = _hr(_vcall(resource, 0, c.c_uint32, [c.POINTER(GUID), c.POINTER(c.c_void_p)],
                            c.byref(IID_ID3D11Texture2D), c.byref(tex)))
            if hr != S_OK:
                raise OSError(f"QueryInterface(ID3D11Texture2D) failed: 0x{hr:08X}")
            try:
                # ID3D11DeviceContext::CopySubresourceRegion is slot 46
                _vcall(
                    self._context, 46, None,
                    [c.c_void_p, w.UINT, w.UINT, w.UINT, w.UINT, c.c_void_p, w.UINT, c.POINTER(D3D11_BOX)],
                    self._staging, 0, 0, 0, 0, tex, 0, c.byref(self._box),
                )
            finally:
                _release(tex)

            mapped = D3D11_MAPPED_SUBRESOURCE()
            # ID3D11DeviceContext::Map is slot 14
            hr = _hr(_vcall(self._context, 14, c.c_uint32,
                            [c.c_void_p, w.UINT, w.UINT, w.UINT, c.POINTER(D3D11_MAPPED_SUBRESOURCE)],
                            self._staging, 0, D3D11_MAP_READ, 0, c.byref(mapped)))
            if hr != S_OK:
                raise OSError(f"ID3D11DeviceContext::Map failed: 0x{hr:08X}")
            try:
                pitch = mapped.RowPitch
                raw = c.string_at(mapped.pData, pitch * self.height)
                arr = np.frombuffer(raw, dtype=np.uint8).reshape(self.height, pitch)
                bgra = arr[:, :self.width * 4].reshape(self.height, self.width, 4)
                native = self._bgra_to_native_rgb(bgra)
            finally:
                # ID3D11DeviceContext::Unmap is slot 15
                _vcall(self._context, 15, None, [c.c_void_p, w.UINT], self._staging, 0)
        finally:
            _release(resource)
            # IDXGIOutputDuplication::ReleaseFrame is slot 14
            _vcall(self._dupl, 14, c.c_uint32, [])

        self._last_native = native
        return native, True

    def close(self) -> None:
        _release(self._staging)
        self._staging = None
        _release(self._dupl)
        self._dupl = None
        _release(self._context)
        self._context = None
        _release(self._device)
        self._device = None

    def __enter__(self) -> "WinDxgiCapture":
        return self

    def __exit__(self, *_exc) -> None:
        self.close()
