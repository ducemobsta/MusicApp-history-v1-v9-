"""Synthetic gear for testing `equip`: pieces cut from the body (vest, helmet, bracers, boots) plus a
sleeve tube that is NOT derived from the body.  Python API: gear_selftest.run(rigged_glb)."""
from __future__ import annotations

import os
import tempfile

import numpy as np

from .geometry import vertex_normals
from .gltf_io import GLB, Builder, load_primitives
from .gear import equip, dense_weights


def write_flat_gear(path, pos, tris, color, name):
    b = Builder()
    nrm = vertex_normals(pos, tris)
    attrs = {"POSITION": b.add_accessor(pos.astype(np.float32), "VEC3", 5126, 34962, minmax=True),
             "NORMAL": b.add_accessor(nrm, "VEC3", 5126, 34962),
             "TEXCOORD_0": b.add_accessor(np.zeros((len(pos), 2), np.float32), "VEC2", 5126, 34962)}
    mp = {"attributes": attrs, "mode": 4, "material": 0,
          "indices": b.add_accessor(tris.reshape(-1).astype(np.uint32), "SCALAR", 5125, 34963)}
    gltf = {"asset": {"version": "2.0"}, "materials": [{"pbrMetallicRoughness": {"baseColorFactor": [*color, 1.0], "metallicFactor": 0.0}}],
            "meshes": [{"name": name, "primitives": [mp]}], "nodes": [{"name": name, "mesh": 0}],
            "scenes": [{"nodes": [0]}], "scene": 0}
    b.write(path, gltf)


def cut_piece(pos, nrm, tris, dominant_joint, joints, offset):
    """Faces whose 3 vertices are dominated by one of `joints`; compact + push outward by `offset` metres."""
    keep = np.isin(dominant_joint[tris], list(joints)).all(1)
    t = tris[keep]
    used, inv = np.unique(t, return_inverse=True)
    return (pos[used] + nrm[used] * offset).astype(np.float32), inv.reshape(-1, 3).astype(np.uint32), used


def tube(a, b, radius, sides=28, rings=24, cap=True):
    """Open cylinder from a to b."""
    ax = (b - a) / np.linalg.norm(b - a)
    u = np.cross(ax, [0, 0, 1.0])
    if np.linalg.norm(u) < 1e-6:
        u = np.cross(ax, [1.0, 0, 0])
    u /= np.linalg.norm(u)
    v = np.cross(ax, u)
    ang = np.linspace(0, 2 * np.pi, sides, endpoint=False)
    pts, tri = [], []
    for r in range(rings):
        c = a + (b - a) * (r / (rings - 1))
        pts += [c + radius * (np.cos(t) * u + np.sin(t) * v) for t in ang]
    for r in range(rings - 1):
        for s in range(sides):
            i0, i1 = r * sides + s, r * sides + (s + 1) % sides
            tri += [(i0, i1, i0 + sides), (i1, i1 + sides, i0 + sides)]
    return np.array(pts, np.float32), np.array(tri, np.uint32)


def run(bare_glb, nframes=6, workdir=None, verbose=True):
    """bare_glb: an un-rigged humanoid mesh; it is rigged first, then gear is cut/built and equipped."""
    from .retarget import pose_world, skin_points
    from .rig import rig_character
    work = workdir or tempfile.mkdtemp(prefix="armgear_")
    os.makedirs(work, exist_ok=True)
    rep = rig_character(bare_glb, os.path.join(work, "body.glb"), verbose=False, write_json=False)
    I = rep["_internal"]
    tpl, rig = I["tpl"], I["rig"]
    body = I["prims"][0]
    ji, wi = I["skin"][0]
    pos = body.positions.astype(np.float64)
    nrm = body.normals if body.normals is not None else vertex_normals(body.positions, body.indices)
    dom = ji[np.arange(len(ji)), wi.argmax(1)]
    sidx = {n: i for i, n in enumerate(tpl.short)}
    J = lambda *names: [sidx[n] for n in names]
    pieces = {
        "vest": (J("Spine", "Spine1", "Spine2"), (0.85, 0.25, 0.15)),
        "helmet": (J("Head"), (0.95, 0.8, 0.1)),
        "bracers": (J("LeftForeArm", "RightForeArm"), (0.2, 0.7, 0.3)),
        "boots": (J("LeftFoot", "RightFoot", "LeftToeBase", "RightToeBase"), (0.4, 0.4, 0.9)),
    }
    files, src_idx, names = [], {}, []
    for nm, (jn, col) in pieces.items():
        p, t, used = cut_piece(pos, nrm, body.indices, dom, jn, 0.012)
        f = os.path.join(work, f"{nm}.glb")
        write_flat_gear(f, p, t, col, nm)
        files.append(f)
        src_idx[nm] = used
        names.append(nm)
    # a sleeve that is not cut from the body: tube round the left upper arm
    a, b = rig.pos[sidx["LeftArm"]], rig.pos[sidx["LeftForeArm"]]
    sp, st = tube(a - 0.3 * (b - a), b + 0.1 * (b - a), 0.085)
    f = os.path.join(work, "sleeve.glb")
    write_flat_gear(f, sp, st, (0.9, 0.5, 0.1), "sleeve")
    files.append(f)
    names.append("sleeve")
    out = os.path.join(work, "equipped.glb")
    erep = equip(os.path.join(work, "body.glb"), files, out, names=names, verbose=verbose)

    # ---- numeric check 1: cut-from-body pieces must keep their distance to the source body vertex while animating
    eq = GLB(out)
    allp = load_primitives(eq)
    by = {p.name.split(":")[-1].rsplit("_", 1)[0]: p for p in allp}
    stats = {}
    for gc in I["clips"]:
        T = len(gc["times"])
        fr = np.unique(np.linspace(0, T - 1, nframes).astype(int))
        W = pose_world(tpl, rig, gc, fr)
        Pb = skin_points(body.positions, ji, wi, rig.world_matrices(), W)
        for nm in pieces:
            g = [p for p in allp if p.name.startswith("gear:" + nm)][0]
            Pg = skin_points(g.positions, g.joints, g.weights, rig.world_matrices(), W)
            d_rest = np.linalg.norm(g.positions - body.positions[src_idx[nm]], axis=1)
            d_pose = np.linalg.norm(Pg - Pb[:, src_idx[nm]], axis=2)
            stats.setdefault(nm, []).append(np.abs(d_pose - d_rest[None]).ravel() * 100)
    res = {nm: {"slip_mean_cm": float(np.concatenate(v).mean()), "slip_p95_cm": float(np.percentile(np.concatenate(v), 95)),
                "slip_max_cm": float(np.concatenate(v).max())} for nm, v in stats.items()}
    # ---- numeric check 2: the sleeve should be driven by the left arm chain only
    g = [p for p in allp if p.name.startswith("gear:sleeve")][0]
    Wd = dense_weights(g.joints, g.weights, len(tpl.names))
    mass = Wd.sum(0) / Wd.sum()
    top = np.argsort(-mass)[:5]
    res["sleeve_weight_mass"] = {tpl.short[i]: round(float(mass[i]), 3) for i in top}
    res["report"] = erep
    if verbose:
        for nm in pieces:
            print(f"  {nm:8s} slip vs body while animating: mean {res[nm]['slip_mean_cm']:.2f} cm, p95 {res[nm]['slip_p95_cm']:.2f}, max {res[nm]['slip_max_cm']:.2f}")
        print("  sleeve weight mass:", res["sleeve_weight_mass"])
    res["output"] = out
    return res
