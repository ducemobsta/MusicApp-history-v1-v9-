"""Small deterministic image utilities exposed as tools (inspect / normalise / composite)."""
from __future__ import annotations

from pathlib import Path
from typing import Any

import numpy as np
from PIL import Image

from . import imaging as im


def inspect_image(path: str | Path, *, preview: str | Path | None = None, preview_max: int = 768) -> dict[str, Any]:
    """Facts about an image plus (optionally) a downscaled preview PNG to attach to your vision input.

    The preview composites transparency over a checkerboard so cut-outs are visible.
    """
    img = Image.open(path)
    rgba = img.convert("RGBA")
    arr = np.array(rgba)
    a = arr[..., 3]
    info: dict[str, Any] = {
        "path": str(path), "size": list(img.size), "mode": img.mode, "format": img.format,
        "has_alpha": bool(img.mode in ("RGBA", "LA") or "transparency" in img.info),
        "transparent_fraction": round(float((a == 0).mean()), 4),
        "alpha_bbox": im.alpha_bbox(rgba),
        "unique_colors": int(len(np.unique(arr[a > 0][:, :3], axis=0))) if (a > 0).any() else 0,
    }
    corners = [tuple(int(v) for v in arr[y, x, :3]) for y, x in ((0, 0), (0, -1), (-1, 0), (-1, -1))]
    info["corner_colors"] = corners
    info["magenta_background_likely"] = all(im.magenta_distance(np.array([[c]]))[0, 0] < 40 for c in corners)
    info["magenta_residue"] = im.magenta_residue(rgba)
    if preview:
        pv = rgba.copy()
        pv.thumbnail((preview_max, preview_max), Image.Resampling.NEAREST if max(pv.size) * 2 <= preview_max else Image.Resampling.LANCZOS)
        bg = im.checker_background(pv.size)
        bg.alpha_composite(pv)
        Path(preview).parent.mkdir(parents=True, exist_ok=True)
        bg.save(preview)
        info["preview"] = str(preview)
    return info


def normalize_image(input_path: str | Path, output: str | Path, width: int, height: int, *, fit: str = "cover",
                    pad_color: str = "transparent", resample: str = "lanczos") -> dict[str, Any]:
    """Deterministic resize/crop/pad to an exact canvas (e.g. a parallax layer to stage_canvas).

    fit: cover (scale up then centre-crop) | contain (scale down, pad) | stretch.
    This is *normalisation of generated art*, not a way to invent missing art - use it sparingly.
    """
    if width < 1 or height < 1:
        raise ValueError("width/height must be positive")
    if fit not in ("cover", "contain", "stretch"):
        raise ValueError("fit must be cover|contain|stretch")
    rs = {"lanczos": Image.Resampling.LANCZOS, "nearest": Image.Resampling.NEAREST, "bicubic": Image.Resampling.BICUBIC}[resample]
    src = Image.open(input_path).convert("RGBA")
    if fit == "stretch":
        out = src.resize((width, height), rs)
    else:
        s = max(width / src.width, height / src.height) if fit == "cover" else min(width / src.width, height / src.height)
        nw, nh = max(1, round(src.width * s)), max(1, round(src.height * s))
        scaled = src.resize((nw, nh), rs)
        color = (0, 0, 0, 0) if pad_color == "transparent" else tuple(int(pad_color.lstrip("#")[i:i + 2], 16) for i in (0, 2, 4)) + (255,)
        out = Image.new("RGBA", (width, height), color)
        out.paste(scaled, ((width - nw) // 2, (height - nh) // 2))
    Path(output).parent.mkdir(parents=True, exist_ok=True)
    out.save(output)
    return {"output": str(output), "from": list(src.size), "to": [width, height], "fit": fit,
            "scale_applied": round(s if fit != "stretch" else width / src.width, 4)}


def composite_on_magenta(input_path: str | Path, output: str | Path, *, margin: int = 0) -> dict[str, Any]:
    """Put an existing transparent sprite on solid #FF00FF (e.g. as a base still for image-to-video)."""
    src = Image.open(input_path).convert("RGBA")
    bg = Image.new("RGBA", (src.width + 2 * margin, src.height + 2 * margin), (255, 0, 255, 255))
    bg.alpha_composite(src, (margin, margin))
    Path(output).parent.mkdir(parents=True, exist_ok=True)
    bg.convert("RGB").save(output)
    return {"output": str(output), "size": list(bg.size)}
