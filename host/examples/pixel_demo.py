#!/usr/bin/env python3
"""Send an RGB565 frame, move the marker, or preview backlight brightness."""

import argparse
from contextlib import ExitStack
import math
import time

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from trofeo.open_protocol import OpenTrofeoDevice

WIDTH, HEIGHT = 1920, 462


def draw_frame(index):
    image = Image.new("RGB", (WIDTH, HEIGHT), "#101b2d")
    draw = ImageDraw.Draw(image)
    draw.text((80, 65), "TROFEO VISION", fill="#ffffff", font=ImageFont.load_default(size=84))
    draw.text((84, 185), "Your pixels, over USB", fill="#9bdfe2", font=ImageFont.load_default(size=48))
    draw.rounded_rectangle((83, 320, 1836, 350), 15, fill="#31435e")
    x = 83 + (index * 22) % 1634
    draw.rounded_rectangle((x, 320, x + 119, 350), 15, fill="#47e5bb")
    return image


def encode_frame(image, stride):
    red, green, blue = np.asarray(image, dtype=np.uint16).transpose(2, 0, 1)
    rgb565 = ((red >> 3) << 11) | ((green >> 2) << 5) | (blue >> 3)
    native = np.zeros((WIDTH, stride), dtype="<u2")
    native[:, :HEIGHT] = np.rot90(rgb565, k=-1)
    return native.tobytes()


def frame_stride(info):
    if (info.width, info.height) != (WIDTH, HEIGHT):
        raise ValueError(f"Unsupported panel: {info.width}x{info.height}")
    return info.framebuffer_width


def preview():
    try:
        import tkinter as tk
        from tkinter import ttk
        from PIL import ImageEnhance, ImageTk
    except ModuleNotFoundError as exc:
        raise SystemExit("The preview needs Tkinter. Check your Python installation with 'python -m tkinter'.") from exc

    root = tk.Tk()
    root.title("Trofeo Vision · 亮度预览")
    root.resizable(False, False)
    frame = draw_frame(0)
    thumbnail = frame.resize((720, round(HEIGHT * 720 / WIDTH)), Image.Resampling.LANCZOS)
    with ExitStack() as connection:
        display = None
        duty = 70
        try:
            device = connection.enter_context(OpenTrofeoDevice(timeout_ms=1500))
            info = device.get_info()
            device.send_raw_frame(encode_frame(frame, frame_stride(info)), wait_vsync=True, hold=True)
            display, duty = device, info.brightness
            status = tk.StringVar(value="副屏已连接 · 实时调节硬件背光")
        except (OSError, RuntimeError, ValueError) as exc:
            connection.close()
            status = tk.StringVar(value=f"本地预览 · {exc}")

        content = ttk.Frame(root, padding=16)
        content.pack()
        image = ttk.Label(content)
        image.pack()
        controls = ttk.Frame(content)
        controls.pack(fill="x", pady=(12, 6))
        ttk.Label(controls, text="亮度").pack(side="left", padx=(0, 10))
        value = tk.DoubleVar(value=duty)
        percent = tk.StringVar()
        pending = None

        def redraw(duty):
            photo = ImageTk.PhotoImage(ImageEnhance.Brightness(thumbnail).enhance(duty / 100))
            image.configure(image=photo)
            image.photo = photo
            percent.set(f"{duty}%")

        def apply_backlight():
            nonlocal pending
            pending = None
            try:
                display.set_brightness(round(value.get()))
                status.set("副屏已连接 · 实时调节硬件背光")
            except (OSError, RuntimeError) as exc:
                status.set(f"本地预览 · 背光调节失败：{exc}")

        def change_brightness(position):
            nonlocal pending
            redraw(round(float(position)))
            if display is not None:
                if pending is not None:
                    root.after_cancel(pending)
                pending = root.after(60, apply_backlight)

        ttk.Scale(controls, from_=0, to=100, variable=value, command=change_brightness).pack(side="left", fill="x", expand=True)
        ttk.Label(controls, textvariable=percent, width=5, anchor="e").pack(side="right")
        ttk.Label(content, textvariable=status, wraplength=720).pack(anchor="w")
        redraw(duty)
        root.mainloop()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--frames", type=int, default=1, help="Send one still frame or several animation frames")
    parser.add_argument("--fps", type=float, default=10, help="Target frames per second")
    parser.add_argument("--hold", action="store_true", help="Keep the last frame on screen instead of returning to standby")
    parser.add_argument("--preview", action="store_true", help="Open a live backlight preview")
    args = parser.parse_args()
    if args.preview:
        return preview()
    if args.frames < 1 or not math.isfinite(args.fps) or args.fps <= 0:
        parser.error("--frames and --fps must be positive, finite values")

    with OpenTrofeoDevice() as display:
        try:
            stride = frame_stride(display.get_info())
        except ValueError as exc:
            raise SystemExit(str(exc)) from exc
        for index in range(args.frames):
            start = time.monotonic()
            hold_frame = args.hold and (index + 1 == args.frames)
            display.send_raw_frame(encode_frame(draw_frame(index), stride), wait_vsync=True, hold=hold_frame)
            if index + 1 < args.frames:
                time.sleep(max(0, start + 1 / args.fps - time.monotonic()))
    if args.hold:
        print(f"Sent {args.frames} RGB565 frame(s). The display holds the last frame.")
    else:
        print(f"Sent {args.frames} RGB565 frame(s). The display returns to standby after the idle timeout.")


if __name__ == "__main__":
    main()
