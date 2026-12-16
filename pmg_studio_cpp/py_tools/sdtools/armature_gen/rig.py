"""High-level pipeline:  mesh GLB  ->  rigged GLB (+ animations, + rig JSON)."""
from __future__ import annotations

import json
import os
import time

import numpy as np

from . import fit as F
from . import skin as S
from .export import rig_json, write_rigged_glb
from .geometry import VoxelGrid, surface_points
from .gltf_io import GLB, load_primitives
from .retarget import build_rig, retarget_animations
from .template import Template

FINGERS = ("Thumb", "Index", "Middle", "Ring", "Pinky")
BODY_BONES = ["Hips", "Spine", "Spine1", "Spine2", "Neck", "Head"] + \
             [f"{s}{b}" for s in ("Left", "Right") for b in ("Shoulder", "Arm", "ForeArm", "Hand", "UpLeg", "Leg", "Foot", "ToeBase")]


class Canon:
    """Input coordinates <-> canonical frame (x centred, facing +Z).  Pure rotation about Y + shift."""

    def __init__(self, x0=0.0, flip=False):
        self.x0, self.flip = float(x0), bool(flip)
        self.F = np.diag([-1.0, 1.0, -1.0]) if flip else np.eye(3)

    def fwd(self, P):
        Q = np.asarray(P, np.float64) - np.array([self.x0, 0.0, 0.0])
        return Q @ self.F.T

    def inv(self, Q):
        return np.asarray(Q, np.float64) @ self.F + np.array([self.x0, 0.0, 0.0])

    def inv_rot(self, R):
        return self.F @ R


def detect_canon(P, V, H, y0):
    legs = V[V[:, 1] < y0 + 0.35 * H]
    head = V[V[:, 1] > y0 + 0.86 * H]
    x0 = 0.5 * (legs[:, 0].mean() + head[:, 0].mean())
    foot = P[P[:, 1] < y0 + 0.05 * H]
    shin = P[(P[:, 1] > y0 + 0.15 * H) & (P[:, 1] < y0 + 0.30 * H)]
    dz = foot[:, 2].mean() - shin[:, 2].mean()
    return float(x0), bool(dz < 0), float(dz)


def rig_character(src: str, dst: str, *, clips="all", fingers=True, overrides=None, sigma=0.020,
                  voxel_div=140, write_json=True, verbose=True, library=(), library_group="", library_game="",
                  home=None) -> dict:
    """Generate a Mixamo-compatible armature + skin weights for the humanoid in `src` (.glb).

    clips: "all", None/"none", or a list of clip names to embed.
    overrides: {"LeftHand": [x,y,z], ...} joint positions in the *input* coordinate system.
    library / library_group / library_game (Shattered Dreams, delta 130): clips of the animation library (ids "set/clip" or full
    names, a group, a game type) added to the character next to the bundled ones (library_bridge.py); with
    clips="none" only these are embedded.
    sigma: skin blend softness as a fraction of body height (bigger = smoother joints).
    """
    t_start = time.time()
    log = (lambda *a: print(*a, flush=True)) if verbose else (lambda *a: None)
    tpl = Template()
    lib_names = []
    if library or library_group or library_game:
        from .library_bridge import add_library_clips
        lib_names = add_library_clips(tpl, library, library_group, library_game, home=home)
        log(f"[0/5] {len(lib_names)} library clips on the template")
    glb = GLB(src)
    prims = load_primitives(glb)
    if not prims:
        raise ValueError("no triangle meshes found in the input file")
    allpos = np.concatenate([p.positions for p in prims]).astype(np.float64)
    y0, y1 = float(allpos[:, 1].min()), float(allpos[:, 1].max())
    H = y1 - y0
    h = H / voxel_div

    # ---- sample + voxelise (input space, then canonicalise)
    pts = np.concatenate([surface_points(p.positions, p.indices, 0.3 * h) for p in prims])
    grid0 = VoxelGrid(pts, h)
    V0 = grid0.centers(np.argwhere(grid0.solid)).astype(np.float32)
    x0, flip, dz = detect_canon(pts, V0, H, y0)
    canon = Canon(x0, flip)
    report = {"height": float(H), "flipped_to_face_plus_z": bool(flip), "voxel": float(h), "warnings": []}
    if abs(dz) < 0.004 * H:
        report["warnings"].append("could not tell which way the character faces; assumed +Z")
    log(f"[1/5] mesh: {sum(len(p.positions) for p in prims)} verts, H={H:.3f}, facing {'-Z (flipped)' if flip else '+Z'}  ({time.time()-t_start:.1f}s)")
    if flip or abs(x0) > 1e-9:
        pts = canon.fwd(pts).astype(np.float32)
        grid = VoxelGrid(pts, h)
        V = grid.centers(np.argwhere(grid.solid)).astype(np.float32)
    else:
        grid, V = grid0, V0

    # ---- skeleton
    ov = {k: canon.fwd(np.asarray(v)[None])[0] for k, v in (overrides or {}).items()}
    fitted = F.fit_skeleton(pts, V, h, tpl.finger_layout if fingers else {}, ov)
    if not fingers:        # keep the 30 finger joints but tuck them in the hand so the skeleton stays complete
        for s in ("Left", "Right"):
            for f in FINGERS:
                for k in range(1, 5):
                    fitted[f"{s}Hand{f}{k}"] = fitted[f"{s}Hand"] + 1e-3 * k * np.array([0, -1.0, 0])
    report["warnings"] += fitted.info["warnings"]
    joints = {k: canon.inv(v[None])[0] for k, v in fitted.items()}
    rig = build_rig(tpl, joints, canon.F)
    log(f"[2/5] skeleton fitted: {len(rig.names)} bones  ({time.time()-t_start:.1f}s)")

    # ---- skin weights (canonical space)
    cj = {k: np.asarray(v) for k, v in fitted.items()}
    sidx = {n: i for i, n in enumerate(tpl.short)}

    def seg(name):
        c = tpl.short[tpl.primary_child[sidx[name]]]
        return cj[name], cj[c]

    graph = S.VolumeGraph(grid.solid, grid.origin, h)
    body_segs = [seg(n) for n in BODY_BONES]
    fingerbones = [f"{s}Hand{f}{k}" for s in ("Left", "Right") for f in FINGERS for k in (1, 2, 3)]
    skin_data = []
    cutoff = 0.2 * H
    # geodesic distances are per-bone, vertex independent -> compute once for all primitives
    verts_all = [canon.fwd(p.positions).astype(np.float32) for p in prims]
    Wc_list = []
    for p, vs in zip(prims, verts_all):
        Wc, bad = S.geodesic_weights(graph, body_segs, cutoff, sigma * H, vs)
        if bad.any():
            report["warnings"].append(f"{int(bad.sum())} vertices of {p.name} are far from the body volume (loose parts?)")
        Wc_list.append(Wc)
    log(f"[3/5] geodesic distances done  ({time.time()-t_start:.1f}s)")

    nb = len(BODY_BONES)
    fb_names = [f"{s}Hand{f}{k}" for s in ("Left", "Right") for f in FINGERS for k in (1, 2, 3)]
    allnames = BODY_BONES + fb_names                       # columns of the dense weight matrix
    col = {n: i for i, n in enumerate(allnames)}
    sig_f = 0.007 * H
    for p, vs, Wc in zip(prims, verts_all, Wc_list):
        Wd = np.zeros((len(vs), len(allnames)), dtype=np.float32)
        Wd[:, :nb] = Wc / np.maximum(Wc.sum(1, keepdims=True), 1e-12)
        if fingers:
            for s in ("Left", "Right"):
                hc = col[f"{s}Hand"]
                wh = Wd[:, hc].copy()
                sel = np.nonzero(wh > 1e-4)[0]
                if len(sel) == 0:
                    continue
                names = [f"{s}Hand"] + [n for n in fb_names if n.startswith(f"{s}Hand")]
                segs = [seg(n) for n in names]
                Dd = np.stack([S.seg_dist(vs[sel], a, b) for a, b in segs], 1)
                Uu = np.exp(-(Dd - Dd.min(1, keepdims=True)) / sig_f)
                Uu /= Uu.sum(1, keepdims=True)
                Wd[sel, hc] = 0
                for j, n in enumerate(names):
                    Wd[sel, col[n]] += wh[sel] * Uu[:, j]
        Wd = S.smooth_weights(Wd, p.indices.astype(np.int64), iters=2, alpha=0.5)
        ji_local, wi = S.topk_normalise(Wd, 4)
        ji = np.array([sidx[n] for n in allnames])[ji_local]
        skin_data.append((ji.astype(np.int64), wi))
    log(f"[4/5] skin weights done  ({time.time()-t_start:.1f}s)")

    # ---- animations + export
    clip_list = []
    root_scale = 1.0
    if (clips and clips != "none") or lib_names:
        sel = None if clips == "all" else (list(clips) if clips and clips != "none" else []) + lib_names
        clip_list, root_scale = retarget_animations(tpl, rig, y0, sel, canon.F)
        for c in clip_list:
            c["_tpl"] = tpl
    extras = {"armature_gen": {"skeleton": "mixamo", "height": H, "root_motion_scale": root_scale,
                               "clips": [c["name"] for c in clip_list]}}
    write_rigged_glb(dst, glb, prims, skin_data, rig, clip_list, extras)
    if write_json:
        jp = os.path.splitext(dst)[0] + "_rig.json"
        with open(jp, "w") as f:
            json.dump(rig_json(rig, report), f)
        report["rig_json"] = jp
    report.update({"output": dst, "seconds": float(time.time() - t_start), "bones": len(rig.names),
                   "clips": [c["name"] for c in clip_list]})
    log(f"[5/5] wrote {dst}  ({report['seconds']:.1f}s)")
    # for programmatic use / tests
    report["_internal"] = {"rig": rig, "tpl": tpl, "skin": skin_data, "prims": prims, "canon": canon,
                           "fitted": fitted, "clips": clip_list}
    return report
