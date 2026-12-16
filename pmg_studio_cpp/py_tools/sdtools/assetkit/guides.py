"""Layout-guide image: pure geometry (slot count, spacing, centre, safe padding) to hand to an
image-to-image call. It must never carry creative direction."""
from __future__ import annotations

from pathlib import Path

from PIL import Image, ImageDraw


def _dashed(draw, a, b, fill, width, dash, gap):
    (x1, y1), (x2, y2) = a, b
    if x1 == x2:
        for y in range(min(y1, y2), max(y1, y2), dash + gap):
            draw.line((x1, y, x2, min(y + dash, max(y1, y2))), fill=fill, width=width)
    elif y1 == y2:
        for x in range(min(x1, x2), max(x1, x2), dash + gap):
            draw.line((x, y1, min(x + dash, max(x1, x2)), y2), fill=fill, width=width)
    else:
        raise ValueError("only horizontal/vertical dashed lines")


def make_layout_guide(rows: int, cols: int, output: str | Path, *, cell_width: int = 384,
                      cell_height: int = 384, safe_margin_x: int = 52, safe_margin_y: int = 52,
                      label_cells: bool = False) -> dict:
    if min(rows, cols, cell_width, cell_height) <= 0:
        raise ValueError("rows, cols and cell sizes must be positive")
    if safe_margin_x * 2 >= cell_width or safe_margin_y * 2 >= cell_height:
        raise ValueError("safe margins leave no safe area")
    img = Image.new("RGB", (cols * cell_width, rows * cell_height), "#f8f8f8")
    d = ImageDraw.Draw(img)
    for r in range(rows):
        for c in range(cols):
            l, t = c * cell_width, r * cell_height
            rr, bb = l + cell_width - 1, t + cell_height - 1
            sl, st, sr, sb = l + safe_margin_x, t + safe_margin_y, rr - safe_margin_x, bb - safe_margin_y
            d.rectangle((l, t, rr, bb), outline="#111111", width=4)
            d.rectangle((sl, st, sr, sb), outline="#2f80ed", width=3)
            cx, cy = l + cell_width // 2, t + cell_height // 2
            _dashed(d, (cx, st), (cx, sb), "#b8b8b8", 2, 14, 16)
            _dashed(d, (sl, cy), (sr, cy), "#b8b8b8", 2, 14, 16)
            if label_cells:
                d.text((l + 12, t + 10), f"{r + 1},{c + 1}", fill="#777777")
    Path(output).parent.mkdir(parents=True, exist_ok=True)
    img.save(output)
    return {"output": str(output), "size": list(img.size), "rows": rows, "cols": cols,
            "usage": "Pass as the image input of an image-to-image call; tell the model to use it ONLY for "
                     "invisible slot geometry and to reproduce none of the boxes, marks or background."}
