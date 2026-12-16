"""Mixamo skeleton template + animation library, extracted from any Mixamo-rigged GLB.

The template stores, for every Mixamo bone:  parent, rest world position, rest world
orientation (bone Y axis points along the bone).  The animation library stores the
local-rotation tracks (and Hips translation) of every clip.  Both are saved to one
compressed .npz so the generator has no runtime dependence on the source GLB.
"""
from __future__ import annotations

import os

import numpy as np

from .gltf_io import GLB, load_animations, load_skin
from .mathutil import mat_to_quat, quat_to_mat

TEMPLATE_PATH = os.path.join(os.path.dirname(__file__), "data", "mixamo_template.npz")
PREFIX = "mixamorig:"

# bone (without prefix) -> child that defines the bone's direction
PRIMARY_CHILD = {
    "Hips": "Spine", "Spine": "Spine1", "Spine1": "Spine2", "Spine2": "Neck",
    "Neck": "Head", "Head": "HeadTop_End",
}
for _s in ("Left", "Right"):
    PRIMARY_CHILD.update({
        f"{_s}Shoulder": f"{_s}Arm", f"{_s}Arm": f"{_s}ForeArm", f"{_s}ForeArm": f"{_s}Hand",
        f"{_s}Hand": f"{_s}HandMiddle1",
        f"{_s}UpLeg": f"{_s}Leg", f"{_s}Leg": f"{_s}Foot", f"{_s}Foot": f"{_s}ToeBase",
        f"{_s}ToeBase": f"{_s}Toe_End",
    })
    for _f in ("Thumb", "Index", "Middle", "Ring", "Pinky"):
        for _k in (1, 2, 3):
            PRIMARY_CHILD[f"{_s}Hand{_f}{_k}"] = f"{_s}Hand{_f}{_k + 1}"


class Template:
    def __init__(self, path: str = TEMPLATE_PATH):
        z = np.load(path, allow_pickle=False)
        self.names = [str(n) for n in z["names"]]
        self.parent = z["parent"].astype(np.int64)
        self.rest_pos = z["rest_pos"].astype(np.float64)     # world, source units
        self.rest_rot = z["rest_rot"].astype(np.float64)     # (N,3,3) world frames
        self.height = float(z["height"])
        self.index = {n: i for i, n in enumerate(self.names)}
        self.anim_names = [str(n) for n in z["anim_names"]]
        self.anim = []
        for k in range(len(self.anim_names)):
            self.anim.append({
                "name": self.anim_names[k],
                "times": z[f"a{k}_times"].astype(np.float32),
                "rot": z[f"a{k}_rot"].astype(np.float32),        # (T, nanimated, 4)
                "hips_t": z[f"a{k}_hips_t"].astype(np.float32),  # (T, 3)
            })
        self.animated = [str(n) for n in z["animated"]]          # bone names with rotation tracks
        lay = z["finger_layout"] if "finger_layout" in z.files else None
        self.finger_layout = ({f: lay[i] for i, f in enumerate(("Thumb", "Index", "Middle", "Ring", "Pinky"))}
                              if lay is not None else {})
        self.short = [n[len(PREFIX):] if n.startswith(PREFIX) else n for n in self.names]
        # primary child index per bone (or -1)
        short_idx = {s: i for i, s in enumerate(self.short)}
        self.primary_child = np.full(len(self.names), -1, dtype=np.int64)
        for b, c in PRIMARY_CHILD.items():
            if b in short_idx and c in short_idx:
                self.primary_child[short_idx[b]] = short_idx[c]


def build_template(src_glb: str, out_path: str = TEMPLATE_PATH, drop=("headfront",), finger_layout=None):
    """Extract skeleton + animations from a Mixamo-rigged GLB."""
    g = GLB(src_glb)
    names, par, world = load_skin(g)
    keep = [i for i, n in enumerate(names) if n not in drop]
    remap = {old: new for new, old in enumerate(keep)}
    names_k = [names[i] for i in keep]
    par_k = np.array([remap.get(par[i], -1) if par[i] >= 0 else -1 for i in keep])
    pos = world[keep, :3, 3]
    rot = world[keep, :3, :3].copy()
    # strip any scale from the rotation part
    for i in range(len(rot)):
        u, _, vt = np.linalg.svd(rot[i])
        rot[i] = u @ vt
    anims = load_animations(g)
    animated = sorted({n for n, p, _, _ in anims[0]["channels"] if p == "rotation"},
                      key=lambda n: names_k.index(n))
    data = {}
    for k, a in enumerate(anims):
        rot_tracks = {n: v for n, p, t, v in a["channels"] if p == "rotation"}
        times = next(t for n, p, t, v in a["channels"] if p == "rotation")
        hips = next(v for n, p, t, v in a["channels"] if p == "translation" and n == PREFIX + "Hips")
        data[f"a{k}_times"] = times.astype(np.float32)
        data[f"a{k}_rot"] = np.stack([rot_tracks[n] for n in animated], 1).astype(np.float32)
        data[f"a{k}_hips_t"] = hips.astype(np.float32)
    height = float(np.ptp(pos[:, 1]))
    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    np.savez_compressed(out_path, names=np.array(names_k), parent=par_k, rest_pos=pos, rest_rot=rot,
                        height=height, anim_names=np.array([a["name"] for a in anims]),
                        animated=np.array(animated),
                        **({"finger_layout": np.asarray(finger_layout)} if finger_layout is not None else {}), **data)
    return out_path
