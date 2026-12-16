"""Self-test against a character that already has a Mixamo rig + animations.

The reference character's skeleton, skin weights and clips are the ground truth.  We strip the
rig, regenerate it from the bare mesh, play the same clips through both and measure how far
apart the deformed surfaces are.  Variants stress the claims that matter for a game maker:

  asis     the character as modelled (A-pose here)
  tpose    arms raised to a T-pose  -> proves animations retarget in world space
  flipped  modelled facing -Z and shifted sideways -> facing auto-detect + animation turn
  cm       uniform x100 (centimetre units)
  aniso    non-uniform proportions (joint placement only; LBS doesn't commute with that)

    python -m armature_gen selftest reference_mixamo_character.glb
"""
from __future__ import annotations

import os
import tempfile

import numpy as np

from .geometry import vertex_normals
from .gltf_io import GLB, Primitive, load_primitives, load_skin
from .export import write_static_glb
from .mathutil import quat_to_mat
from .retarget import Rig, pose_world, retarget_animations, skin_points
from .rig import rig_character
from .template import Template


def _reference(src):
    tpl = Template()
    glb = GLB(src)
    prim = load_primitives(glb)[0]
    names, _, _ = load_skin(glb)
    remap = np.array([tpl.index.get(n, tpl.index["mixamorig:Head"]) for n in names])
    return tpl, glb, prim, remap[prim.joints], prim.weights


def _tpose_mesh(tpl, prim, ji, w, deg=45.0):
    """Raise both arms by `deg` about Z (rigid, hierarchical) using the reference skinning."""
    Wr = Rig(tpl, tpl.rest_pos, tpl.rest_rot).world_matrices()
    Wp = Wr.copy()
    for side, sgn in (("Left", 1.0), ("Right", -1.0)):
        root = tpl.index[f"mixamorig:{side}Arm"]
        a = np.radians(sgn * deg)
        R = np.array([[np.cos(a), -np.sin(a), 0], [np.sin(a), np.cos(a), 0], [0, 0, 1]])
        piv = tpl.rest_pos[root]
        M = np.eye(4)
        M[:3, :3] = R
        M[:3, 3] = piv - R @ piv
        sub = {root}
        for i in range(len(tpl.names)):
            if tpl.parent[i] in sub:
                sub.add(i)
        for i in sub:
            Wp[i] = M @ Wr[i]
    return skin_points(prim.positions, ji, w, Wr, Wp[None])[0].astype(np.float32), Wp[:, :3, 3]


def run(src, nframes=8, verbose=True, workdir=None):
    tpl, glb, prim, ji, w = _reference(src)
    gt_rig = Rig(tpl, tpl.rest_pos, tpl.rest_rot)
    gt_clips, _ = retarget_animations(tpl, gt_rig, 0.0)
    Wrest = gt_rig.world_matrices()
    work = workdir or tempfile.mkdtemp(prefix="armgen_")
    results = {}
    rest_joint_gt = {n: tpl.rest_pos[i] for i, n in enumerate(tpl.short)}

    def make(name, pos, to_variant, joint_gt):
        p = Primitive(prim.name, pos.astype(np.float32), prim.indices, vertex_normals(pos, prim.indices),
                      prim.uv0, material=prim.material)
        bare, out = os.path.join(work, f"{name}_bare.glb"), os.path.join(work, f"{name}_rigged.glb")
        write_static_glb(bare, glb, [p])
        rep = rig_character(bare, out, verbose=False, write_json=False)
        I = rep["_internal"]
        # joint error
        je = np.array([np.linalg.norm(I["fitted"][s] - joint_gt[s]) if False else
                       np.linalg.norm(I["canon"].inv(I["fitted"][s][None])[0] - joint_gt[s]) for s in tpl.short])
        res = {"joint_mean_cm": float(je.mean() * 100 * (1.0 / to_variant["scale"])),
               "joint_p95_cm": float(np.percentile(je, 95) * 100 / to_variant["scale"]), "report": rep}
        if to_variant.get("compare_surface", True):
            errs = []
            for gc, oc in zip(gt_clips, I["clips"]):
                T = len(gc["times"])
                fr = np.unique(np.linspace(0, T - 1, nframes).astype(int))
                Pg = skin_points(prim.positions, ji, w, Wrest, pose_world(tpl, gt_rig, gc, fr))
                Pg = Pg @ to_variant["M"].T * to_variant["scale"] + to_variant["t"]
                Po = skin_points(p.positions, I["skin"][0][0], I["skin"][0][1], I["rig"].world_matrices(),
                                 pose_world(tpl, I["rig"], oc, fr))
                errs.append((np.linalg.norm(Pg - Po, axis=2) * 100 / to_variant["scale"]).ravel())
            e = np.concatenate(errs)
            res.update(surf_mean_cm=float(e.mean()), surf_p95_cm=float(np.percentile(e, 95)),
                       surf_p99_cm=float(np.percentile(e, 99)))
        results[name] = res
        if verbose:
            s = f"  {name:8s} joints mean {res['joint_mean_cm']:.2f} cm (p95 {res['joint_p95_cm']:.2f})"
            if "surf_mean_cm" in res:
                s += f" | animated surface vs reference: mean {res['surf_mean_cm']:.2f} cm, p95 {res['surf_p95_cm']:.2f}, p99 {res['surf_p99_cm']:.2f}"
            print(s, flush=True)

    I3 = np.eye(3)
    make("asis", prim.positions, {"M": I3, "scale": 1.0, "t": 0.0}, rest_joint_gt)

    tp, Jt = _tpose_mesh(tpl, prim, ji, w)
    make("tpose", tp, {"M": I3, "scale": 1.0, "t": 0.0}, {n: Jt[i] for i, n in enumerate(tpl.short)})

    F = np.diag([-1.0, 1.0, -1.0])
    t = np.array([0.3, 0.0, 0.1])
    make("flipped", prim.positions @ F.T + t, {"M": F, "scale": 1.0, "t": t},
         {n: rest_joint_gt[n] @ F.T + t for n in tpl.short})

    make("cm", prim.positions * 100.0, {"M": I3, "scale": 100.0, "t": 0.0},
         {n: rest_joint_gt[n] * 100.0 for n in tpl.short})

    S = np.array([1.15, 0.92, 1.05])
    make("aniso", prim.positions * S, {"M": np.diag(S), "scale": 1.0, "t": 0.0, "compare_surface": False},
         {n: rest_joint_gt[n] * S for n in tpl.short})
    return results
