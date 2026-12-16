#!/usr/bin/env python3
"""sprite_atlas - reference reader for rig2sprites output (trimmed / mirrored / indexed atlases).

This is the canonical description of the clip-JSON format, in code. Port `frame()` to your engine.

    from sprite_atlas import ClipAtlas
    atlas = ClipAtlas("sprites/Walking.json", variant="red")      # variant: palette recolour (indexed sheets only)
    d = atlas.pick_dir(yaw_deg)                                   # nearest of the baked directions
    im = atlas.frame(d, frame_index)                              # full-size RGBA cell, ready to draw at the floor pivot

Clip JSON (format 2) in one place:
  frame_size [W,H]      the ORIGINAL cell. Every frame is drawn relative to this cell, pivots/sockets are in this space.
  dirs[i].cells[f]      [page, x, y]                      untrimmed grid sheets: cell W x H at (x,y) on that page
                        [page, x, y, w, h, ox, oy]        trimmed atlas: the w x h rect at (x,y) on the page is drawn at
                                                          (ox,oy) inside the cell (so cell-space pivots still apply)
  dirs[i].flip_x        true: the pixels are the mirror image of dirs[i].mirror_of; draw the rect flipped horizontally.
                        Offsets in `cells` are already for the flipped rect, so the sprite stays on the same pivot.
  image_format          rgba8 | rgba4444 | indexed | indexed-alpha
                        indexed: 8-bit palette PNG, index 0 = transparent, 1-bit alpha.  indexed-alpha: grey = index, alpha = alpha.
                        Both need NEAREST sampling (filtering indices blends palette slots, not colours).
  palette               {"file": "palette.png", "variants": {name: file}}: 256x1 RGBA lookup, texel i = colour of index i.
  files / compressed    PNG pages, and (with --compress) .ktx (ASTC) / .dds (BC7) copies of the same pages.
"""
import json
import math
import os

import numpy as np
from PIL import Image


class ClipAtlas:
    def __init__(self, json_path, variant=None):
        self.path = json_path
        self.meta = m = json.load(open(json_path))
        base = os.path.dirname(os.path.abspath(json_path))
        self.W, self.H = m["frame_size"]
        self.dirs = m["dirs"]
        self.fps = m.get("fps", 12)
        self.fmt = m.get("image_format", "rgba8")
        self.lookup = None
        if self.fmt.startswith("indexed"):
            pal = m["palette"]
            fn = pal["variants"][variant] if variant else pal["file"]
            self.lookup = np.asarray(Image.open(os.path.join(base, fn)).convert("RGBA")).reshape(-1, 4)
        self.pages = [self._load(os.path.join(base, fn)) for fn in m["files"]["all"]]

    def _load(self, fn):
        im = Image.open(fn)
        if self.lookup is None:
            return im.convert("RGBA")
        if im.mode == "P":                                    # raw palette indices, index 0 = transparent
            return Image.fromarray(self.lookup[np.asarray(im)])
        la = np.asarray(im.convert("LA"))                     # indexed-alpha: grey = index, alpha = coverage
        rgba = self.lookup[la[..., 0]].copy()
        rgba[..., 3] = la[..., 1]
        return Image.fromarray(rgba)

    # ---- directions
    @property
    def dir_names(self):
        return [d["name"] for d in self.dirs]

    def dir_index(self, d):
        if isinstance(d, int):
            return d
        names = [n.lower() for n in self.dir_names]
        return names.index(str(d).lower())

    def pick_dir(self, yaw):
        """Index of the baked direction closest to `yaw` degrees (same convention as the --yaw0 option)."""
        def dist(d):
            x = abs((d["yaw"] - yaw + 180) % 360 - 180)
            return x
        return min(range(len(self.dirs)), key=lambda i: dist(self.dirs[i]))

    # ---- frames
    def frame(self, d, f):
        """Full W x H RGBA cell for direction `d` (index or name) and frame `f` (mirroring/trim undone)."""
        dd = self.dirs[self.dir_index(d)]
        c = dd["cells"][f]
        if len(c) == 3:
            p, x, y = c
            w, h, ox, oy = self.W, self.H, 0, 0
        else:
            p, x, y, w, h, ox, oy = c
        rect = self.pages[p].crop((x, y, x + w, y + h))
        if dd.get("flip_x"):
            rect = rect.transpose(Image.Transpose.FLIP_LEFT_RIGHT)
        if len(c) == 3:
            return rect
        out = Image.new("RGBA", (self.W, self.H), (0, 0, 0, 0))
        out.paste(rect, (ox, oy))
        return out

    def frames(self, d):
        dd = self.dirs[self.dir_index(d)]
        return [self.frame(d, f) for f in range(len(dd["cells"]))]


if __name__ == "__main__":
    import sys
    a = ClipAtlas(sys.argv[1])
    print(f"{a.meta.get('clip')}: {len(a.dirs)} dirs {a.dir_names}, {len(a.dirs[0]['cells'])} frames, cell {a.W}x{a.H}, {a.fmt}")
