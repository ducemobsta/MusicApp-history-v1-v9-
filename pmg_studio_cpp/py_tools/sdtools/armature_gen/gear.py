"""Equip clothing / armor / hair / props onto an already rigged character.

Modular characters work because every piece shares ONE skeleton (the idea from the
"how character customization works" video): the body is just another piece of clothing.
Given a rigged body GLB (from `rig_character`) and gear meshes modelled around that body, each gear
vertex copies the skin weights of the body surface right under it, so the gear deforms exactly like
the body does and plays every animation with no extra work.

  equip("hero_rigged.glb", ["vest.glb", "helmet.glb"], "hero_equipped.glb")

The body's animations/skeleton are left byte-for-byte untouched - gear is appended to the file.
"""
from __future__ import annotations

import json
import os

import numpy as np

from .geometry import surface_points, vertex_normals
from .gltf_io import GLB, Builder, load_primitives
from .skin import smooth_weights, topk_normalise

F32, U16, U32 = 5126, 5123, 5125
ARRAY_BUFFER, ELEMENT_ARRAY_BUFFER = 34962, 34963
GEAR_PREFIX = "gear:"


# --------------------------------------------------------------------------- nearest neighbours
def knn(q, r, k, chunk=256):
    """k nearest rows of r for each row of q (squared distances). cKDTree if scipy exists, else chunked numpy."""
    try:
        from scipy.spatial import cKDTree
        d, i = cKDTree(r).query(q, k=k)
        if k == 1:
            d, i = d[:, None], i[:, None]
        return i.astype(np.int64), (d ** 2).astype(np.float32)
    except ImportError:
        pass
    q = q.astype(np.float32)
    r = r.astype(np.float32)
    r2 = (r * r).sum(1)
    I = np.empty((len(q), k), np.int64)
    D = np.empty((len(q), k), np.float32)
    for s in range(0, len(q), chunk):
        qq = q[s:s + chunk]
        d2 = (qq * qq).sum(1)[:, None] + r2[None, :] - 2.0 * (qq @ r.T)
        idx = np.argpartition(d2, k - 1, axis=1)[:, :k]
        dd = np.take_along_axis(d2, idx, 1)
        o = np.argsort(dd, 1)
        I[s:s + chunk] = np.take_along_axis(idx, o, 1)
        D[s:s + chunk] = np.maximum(np.take_along_axis(dd, o, 1), 0)
    return I, D


# --------------------------------------------------------------------------- weight transfer
def transfer_weights(body_pos, body_nrm, body_W, gear_pos, gear_nrm, H, k=6, cand=24, lam=0.04):
    """Dense body weights (Vb,N) -> dense gear weights (Vg,N).  Positions are normalised by H so the
    settings are unit-free.  Candidates are re-ranked with a normal-agreement penalty so a sleeve
    does not borrow the torso's weights (and an inner thigh does not borrow the other leg's)."""
    c = body_pos.mean(0)
    bp = ((body_pos - c) / H).astype(np.float32)
    gp = ((gear_pos - c) / H).astype(np.float32)
    idx, d2 = knn(gp, bp, min(cand, len(bp)))
    dot = np.einsum("qkc,qc->qk", body_nrm[idx], gear_nrm)
    cost = d2 + (lam * (1.0 - dot)) ** 2
    order = np.argsort(cost, 1)[:, :k]
    idx = np.take_along_axis(idx, order, 1)
    cost = np.take_along_axis(cost, order, 1)
    a = 1.0 / (cost + 0.003 ** 2)
    a /= a.sum(1, keepdims=True)
    Wg = np.zeros((len(gear_pos), body_W.shape[1]), np.float32)
    for j in range(idx.shape[1]):
        Wg += a[:, j:j + 1].astype(np.float32) * body_W[idx[:, j]]
    return Wg, np.sqrt(d2[:, 0]) * H          # d2 is sorted: column 0 = true nearest body vertex


def dense_weights(ji, wi, n_joints):
    W = np.zeros((len(ji), n_joints), np.float32)
    rows = np.arange(len(ji))
    for s in range(ji.shape[1]):
        W[rows, ji[:, s]] += wi[:, s]
    return W


# --------------------------------------------------------------------------- glTF plumbing
def _bump_textures(obj, off):
    if isinstance(obj, dict):
        for kk, v in obj.items():
            if kk == "index" and isinstance(v, int):
                obj[kk] = v + off
            else:
                _bump_textures(v, off)
    elif isinstance(obj, list):
        for v in obj:
            _bump_textures(v, off)


def _append_materials(src: GLB, b: Builder, gltf: dict):
    """Copy src's samplers/images/textures/materials into gltf; returns material index offset."""
    sj = src.json
    for key in ("samplers", "images", "textures", "materials"):
        gltf.setdefault(key, [])
    s_off, i_off, t_off, m_off = (len(gltf[k]) for k in ("samplers", "images", "textures", "materials"))
    gltf["samplers"] += json.loads(json.dumps(sj.get("samplers", [])))
    for im in sj.get("images", []):
        im = dict(im)
        if "bufferView" in im:
            im["bufferView"] = b.add_bytes(src.view_bytes(im["bufferView"]))
        gltf["images"].append(im)
    for t in sj.get("textures", []):
        t = dict(t)
        if "source" in t:
            t["source"] += i_off
        if "sampler" in t:
            t["sampler"] += s_off
        gltf["textures"].append(t)
    for m in sj.get("materials", []):
        m = json.loads(json.dumps(m))
        _bump_textures(m, t_off)
        gltf["materials"].append(m)
    for k in ("samplers", "images", "textures", "materials"):
        if not gltf[k]:
            del gltf[k]
    return m_off


def _mesh_prims(glb: GLB):
    """[(mesh_index, prim_index, node_index)] for every skinned triangle primitive, in load_primitives order."""
    out = []
    for ni, n in enumerate(glb.json["nodes"]):
        if "mesh" in n:
            for pi, p in enumerate(glb.json["meshes"][n["mesh"]]["primitives"]):
                if p.get("mode", 4) == 4:
                    out.append((n["mesh"], pi, ni))
    return out


def equip(body_path, gear_paths, out_path, *, names=None, hide_body=True, hide_margin=0.02, scale=1.0, offset=(0, 0, 0),
          smooth=2, verbose=True):
    """Append gear meshes to a rigged GLB, skinned to its armature.

    hide_body: drop body triangles lying under the gear (fraction `hide_margin` of body height) so they cannot poke through.
    scale / offset: applied to every gear mesh first (gear authored in other units / origin).
    Returns a report with, per piece: vertices, distance to the body surface, hidden body triangles."""
    log = print if verbose else (lambda *a: None)
    body = GLB(body_path)
    j = json.loads(json.dumps(body.json))
    if not j.get("skins"):
        raise ValueError("body file has no skin - run rig_character first")
    n_joints = len(j["skins"][0]["joints"])
    locs = _mesh_prims(body)
    prims = load_primitives(body)
    assert len(locs) == len(prims)
    is_gear = [j["nodes"][ni].get("name", "").startswith(GEAR_PREFIX) for _, _, ni in locs]
    base = [p for p, g in zip(prims, is_gear) if not g]
    if not base or base[0].joints is None:
        raise ValueError("body file has no skinned body mesh")
    bpos = np.concatenate([p.positions for p in base]).astype(np.float64)
    bnrm = np.concatenate([p.normals if p.normals is not None else vertex_normals(p.positions, p.indices) for p in base])
    bW = np.concatenate([dense_weights(p.joints, p.weights, n_joints) for p in base])
    H = float(np.ptp(bpos[:, 1]))

    b = Builder()
    b.bin = bytearray(body.bin)
    b.bufferViews = list(j["bufferViews"])
    b.accessors = list(j["accessors"])
    gltf = {k: v for k, v in j.items() if k not in ("bufferViews", "accessors", "buffers")}
    scene_nodes = gltf["scenes"][gltf.get("scene", 0)]["nodes"]
    report = {"pieces": []}
    all_gear_pts = []

    for gi, gp in enumerate(gear_paths):
        gname = (names[gi] if names else None) or os.path.splitext(os.path.basename(gp))[0]
        src = GLB(gp)
        gprims = load_primitives(src)
        m_off = _append_materials(src, b, gltf)
        for pi, g in enumerate(gprims):
            pos = (g.positions.astype(np.float64) * scale + np.asarray(offset)).astype(np.float32)
            nrm = vertex_normals(pos, g.indices) if g.normals is None else g.normals
            Wg, dist = transfer_weights(bpos, bnrm, bW, pos, nrm, H)
            if smooth:
                Wg = smooth_weights(Wg, g.indices.astype(np.int64), iters=smooth, alpha=0.5)
            ji, wi = topk_normalise(Wg, 4)
            attrs = {"POSITION": b.add_accessor(pos, "VEC3", F32, ARRAY_BUFFER, minmax=True),
                     "NORMAL": b.add_accessor(nrm, "VEC3", F32, ARRAY_BUFFER),
                     "TEXCOORD_0": b.add_accessor(g.uv0 if g.uv0 is not None else np.zeros((len(pos), 2), np.float32),
                                                  "VEC2", F32, ARRAY_BUFFER),
                     "JOINTS_0": b.add_accessor(ji.astype(np.uint16), "VEC4", U16, ARRAY_BUFFER),
                     "WEIGHTS_0": b.add_accessor(wi.astype(np.float32), "VEC4", F32, ARRAY_BUFFER)}
            mp = {"attributes": attrs, "mode": 4,
                  "indices": b.add_accessor(g.indices.reshape(-1).astype(np.uint32), "SCALAR", U32, ELEMENT_ARRAY_BUFFER)}
            if g.material is not None:
                mp["material"] = g.material + m_off
            label = gname if len(gprims) == 1 else f"{gname}_{pi}"
            gltf.setdefault("meshes", []).append({"name": GEAR_PREFIX + label, "primitives": [mp]})
            gltf["nodes"].append({"name": GEAR_PREFIX + label, "mesh": len(gltf["meshes"]) - 1, "skin": 0})
            scene_nodes.append(len(gltf["nodes"]) - 1)
            all_gear_pts.append(surface_points(pos, g.indices, hide_margin * H * 0.5))
            piece = {"name": label, "vertices": int(len(pos)), "mean_dist_to_body_cm": float(dist.mean() * 100),
                     "max_dist_to_body_cm": float(dist.max() * 100), "far_vertices": int((dist > 0.08 * H).sum())}
            if piece["far_vertices"] > 0.3 * len(pos):
                piece["warning"] = "most of this piece is far from the body - is it aligned/scaled like the body? (use scale/offset)"
            report["pieces"].append(piece)
            log(f"  {label}: {len(pos)} verts, mean distance to body {piece['mean_dist_to_body_cm']:.2f} cm"
                + (f"  WARNING: {piece['warning']}" if "warning" in piece else ""))

    # ---- hide body triangles that lie under the gear
    if hide_body and all_gear_pts:
        G = np.concatenate(all_gear_pts)
        hidden_total = 0
        for (mi, pi, ni), p, g in zip(locs, prims, is_gear):
            if g:
                continue
            vn = p.normals if p.normals is not None else vertex_normals(p.positions, p.indices)
            c = p.positions.mean(0)
            idx, d2 = knn(((p.positions - c) / H).astype(np.float32), ((G - c) / H).astype(np.float32), 1)
            # gear must be on the outer side of the body surface
            outward = np.einsum("vc,vc->v", vn, G[idx[:, 0]] - p.positions) > -0.2 * hide_margin * H
            covered = (np.sqrt(d2[:, 0]) < hide_margin) & outward
            keep = ~covered[p.indices].all(1)
            hidden = int((~keep).sum())
            hidden_total += hidden
            gltf["meshes"][mi]["primitives"][pi]["indices"] = b.add_accessor(
                p.indices[keep].reshape(-1).astype(np.uint32), "SCALAR", U32, ELEMENT_ARRAY_BUFFER)
        report["hidden_body_triangles"] = hidden_total
        log(f"  hid {hidden_total} body triangles under the gear")

    arm = next((n for n in gltf["nodes"] if n.get("name") == "Armature"), None)
    if arm is not None:
        ag = arm.setdefault("extras", {}).setdefault("armature_gen", {})
        ag["gear"] = sorted(set(ag.get("gear", []) + [p["name"] for p in report["pieces"]]))
    b.write(out_path, gltf)
    report["output"] = out_path
    return report
