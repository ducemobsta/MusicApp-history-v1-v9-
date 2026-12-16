"""TEST FIXTURES ONLY - synthetic magenta sheets/videos and a mock backend for unit tests and
dry-runs of your pipeline wiring. These are placeholders drawn with PIL; they are NOT game art and
must never be shipped as assets."""
from __future__ import annotations

import io
import math
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

from PIL import Image, ImageDraw

from .backends import ImageBackend

MAG = (255, 0, 255)


def draw_figure(d: ImageDraw.ImageDraw, cx: float, ground_y: float, h: float, phase: float, color=(40, 120, 220)) -> None:
    """Stick-ish figure: head, torso, two legs that swing with `phase` (radians). Feet at ground_y."""
    head_r = h * 0.12
    leg = h * 0.42
    torso = h * 0.33
    swing = math.sin(phase) * h * 0.16
    hip_y = ground_y - leg
    d.line((cx - swing, ground_y, cx, hip_y), fill=(20, 20, 60), width=max(2, int(h * 0.06)))
    d.line((cx + swing, ground_y, cx, hip_y), fill=(20, 20, 60), width=max(2, int(h * 0.06)))
    d.rectangle((cx - h * 0.1, hip_y - torso, cx + h * 0.1, hip_y), fill=color)
    d.ellipse((cx - head_r, hip_y - torso - head_r * 2, cx + head_r, hip_y - torso), fill=(240, 200, 160))


def synth_sheet(rows: int, cols: int, cell: int = 256, *, fill: float = 0.6, touch_cells: tuple[int, ...] = (),
                scale_by_cell: dict[int, float] | None = None, same_every_frame: bool = False, seed: int = 0) -> Image.Image:
    img = Image.new("RGB", (cols * cell, rows * cell), MAG)
    d = ImageDraw.Draw(img)
    n = rows * cols
    for i in range(n):
        r, c = divmod(i, cols)
        f = fill * (scale_by_cell or {}).get(i, 1.0)
        h = cell * f
        cx = c * cell + cell / 2
        ground = r * cell + cell / 2 + h / 2
        if i in touch_cells:  # make this subject run into the top edge of its cell
            h = cell * 1.05
            ground = r * cell + h
        phase = 0.0 if same_every_frame else (i + seed) / n * 2 * math.pi
        draw_figure(d, cx, ground, h, phase)
    return img


def synth_video(path: str | Path, frames: int = 36, size: int = 160, cycle: int = 12) -> Path:
    """Looping 'run in place' clip: a figure whose legs swing with period `cycle` frames."""
    ff = shutil.which("ffmpeg")
    if not ff:
        raise RuntimeError("ffmpeg required")
    tmp = Path(tempfile.mkdtemp())
    for i in range(frames):
        im = Image.new("RGB", (size, size), MAG)
        draw_figure(ImageDraw.Draw(im), size / 2, size * 0.85, size * 0.6, i / cycle * 2 * math.pi)
        im.save(tmp / f"f_{i:04d}.png")
    out = Path(path)
    out.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([ff, "-y", "-loglevel", "error", "-framerate", "24", "-i", str(tmp / "f_%04d.png"), "-c:v", "libx264",
                    "-pix_fmt", "yuv420p", "-crf", "12", str(out)], check=True)
    shutil.rmtree(tmp, ignore_errors=True)
    return out


class MockBackend(ImageBackend):
    """Draws a correctly-shaped synthetic sheet (rows x cols parsed from the prompt) - for wiring tests.

    bad_first: the first N text_to_image calls draw subjects that touch cell edges (to test regeneration).
    """

    name = "mock"

    def __init__(self, bad_first: int = 0, cell: int = 256):
        self.calls: list[tuple[str, str]] = []
        self.bad_first = bad_first
        self.cell = cell

    def _shape(self, prompt: str) -> tuple[int, int]:
        m = re.search(r"in a (\d+)x(\d+) grid", prompt) or re.search(r"\b(\d+)x(\d+)\b", prompt)
        return (int(m.group(1)), int(m.group(2))) if m else (2, 2)

    @staticmethod
    def _png(img: Image.Image) -> bytes:
        b = io.BytesIO()
        img.save(b, "PNG")
        return b.getvalue()

    def text_to_image(self, prompt, *, aspect_ratio=None):
        self.calls.append(("text_to_image", prompt))
        r, c = self._shape(prompt)
        bad = len([x for x in self.calls if x[0] == "text_to_image"]) <= self.bad_first
        return self._png(synth_sheet(r, c, self.cell, touch_cells=tuple(range(r * c)) if bad else ()))

    def image_to_image(self, prompt, image, *, aspect_ratio=None):
        self.calls.append(("image_to_image", prompt))
        return Path(image).read_bytes()

    def reference_to_image(self, prompt, images, *, aspect_ratio=None):
        self.calls.append(("reference_to_image", prompt))
        return Path(images[0]).read_bytes()

    def image_to_video(self, prompt, image, *, duration=6, resolution="480p"):
        self.calls.append(("image_to_video", prompt))
        out = Path(tempfile.mkdtemp()) / "mock.mp4"
        return synth_video(out)
