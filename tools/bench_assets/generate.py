"""Deterministic, synthetic 1920×462 inputs for the Phase 2 hardware benchmark."""

from io import BytesIO
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

SIZE = (1920, 462)
SEQUENCE_LENGTH = 12
SCENES = ("desktop", "scroll", "dashboard", "video")


def images(scene: str):
    small = ImageFont.load_default(size=17)
    large = ImageFont.load_default(size=38)
    for frame in range(1 if scene == "desktop" else SEQUENCE_LENGTH):
        image = Image.new("RGB", SIZE, "#141b27")
        draw = ImageDraw.Draw(image)
        if scene in ("desktop", "scroll"):
            for panel in range(8):
                left, top = panel % 4 * 480, panel // 4 * 231
                draw.rounded_rectangle((left + 8, top + 8, left + 471, top + 222), 12, fill="#202d44")
                for row in range(9):
                    y = top + 14 + (row * 22 + frame * 6) % 196
                    line = (row + frame // 3) % 27
                    draw.text((left + 22, y), f"Panel {panel}  /  DDR VSYNC DMA pipeline  /  {line:02}",
                              fill="#d4e2f5", font=small)
        elif scene == "dashboard":
            for panel, title in enumerate(("CPU", "Memory", "Network", "Storage")):
                left = panel * 480
                value = (panel * 17 + frame * 3 + 27) % 100
                draw.rounded_rectangle((left + 14, 20, left + 465, 442), 16, fill="#202d44")
                draw.text((left + 40, 68), title, font=large, fill="#d4e2f5")
                draw.text((left + 40, 144), f"{value:02} %", font=large, fill="#77d9c8")
                draw.rectangle((left + 40, 250, left + 432, 268), fill="#354866")
                draw.rectangle((left + 40, 250, left + 40 + value * 392 // 100, 268), fill="#77d9c8")
                points = [(left + 40 + k * 3, 370 - (k * k + frame * 13 + panel * 7) % 54)
                          for k in range(128)]
                draw.line(points, width=2, fill="#eb735e")
        else:
            # A moving wide shot with textured sky, skyline, ground and high-contrast motion.
            for y in range(462):
                color = (35 + y // 9, 44 + y // 4, 96 + y // 5) if y < 280 else (46, 76 + y // 5, 57)
                draw.line((0, y, 1919, y), fill=color)
            for n in range(-2, 58):
                x = n * 37 - frame * 13 % 111
                height = 28 + (n * n * 17 + 83) % 157
                draw.rectangle((x, 280 - height, x + 27, 280), fill=(44 + n % 9 * 9, 46, 59))
                for y in range(287 - height, 275, 13):
                    draw.rectangle((x + 8, y, x + 14, y + 4), fill="#f6d486")
            for n in range(30):
                x = (n * 103 - frame * 35) % 1968 - 48
                y = 299 + (n * 71) % 157
                draw.line((x, y, x + 50, y + 11), width=3, fill="#456e53")
            x = 320 + frame * 93
            draw.ellipse((x, 286, x + 95, 371), fill="#e58256", outline="#fcdbc6", width=8)
        yield image


def native_image(image: Image.Image, stride: int = 544) -> Image.Image:
    native = Image.new("RGB", (stride, 1920))
    native.paste(image.transpose(Image.Transpose.ROTATE_90))
    return native


def frame_sequence(scene: str, directory: Path, *, jpeg: bool, stride: int = 544) -> list[bytes]:
    if jpeg and stride != 544:
        raise ValueError("Hardware JPEG requires the 544-pixel native stride")
    if not jpeg:
        import numpy as np

        frames = []
        for image in images(scene):
            rgb = np.asarray(native_image(image, stride), dtype=np.uint16)
            r, g, b = rgb.transpose(2, 0, 1)
            frames.append(np.asarray(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3), dtype="<u2").tobytes())
        return frames

    directory.mkdir(parents=True, exist_ok=True)
    count = 1 if scene == "desktop" else SEQUENCE_LENGTH
    paths = [directory / f"{scene}-{index:02}.jpg" for index in range(count)]
    if not all(path.is_file() for path in paths):
        for path, image in zip(paths, images(scene)):
            with BytesIO() as buf:
                native_image(image).save(buf, "JPEG", quality=85, subsampling="4:2:0")
                path.write_bytes(buf.getvalue())
    return [path.read_bytes() for path in paths]
