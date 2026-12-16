"""Turn fitted joint positions into a rig that can play the template's animations.

Idea ("world-space absolute retarget"):  the template skeleton is bound in some rest pose
(here A-ish).  For every bone we take the template's rest frame (Y axis along the bone) and
swing it by the minimal rotation that points it along the *new* bone direction.  The new
bone frames are then identical to the template frames up to that swing, so:

    new local rotation track  ==  template local rotation track     (copied verbatim)

and every bone ends up with exactly the template's world orientation at every frame, no
matter whether the new character was modelled in T-pose or A-pose or has different limb
proportions.  Only Hips translation (root motion) needs scaling.
"""
from __future__ import annotations

import numpy as np

from .mathutil import mat_to_quat, quat_to_mat, rotation_between
from .template import Template


class Rig:
    """Rest-pose skeleton in the (original) mesh coordinate system."""

    def __init__(self, tpl: Template, pos: np.ndarray, rot: np.ndarray):
        self.names = tpl.names
        self.short = tpl.short
        self.parent = tpl.parent
        self.pos = pos            # (N,3) world rest positions
        self.rot = rot            # (N,3,3) world rest frames
        N = len(pos)
        self.local_t = np.zeros((N, 3))
        self.local_q = np.zeros((N, 4))
        for i in range(N):
            p = self.parent[i]
            if p < 0:
                self.local_t[i] = pos[i]
                self.local_q[i] = mat_to_quat(rot[i])
            else:
                self.local_t[i] = rot[p].T @ (pos[i] - pos[p])
                self.local_q[i] = mat_to_quat(rot[p].T @ rot[i])
        # canonical sign: w >= 0
        s = np.where(self.local_q[:, 3:4] < 0, -1.0, 1.0)
        self.local_q *= s

    def world_matrices(self) -> np.ndarray:
        M = np.tile(np.eye(4), (len(self.pos), 1, 1))
        M[:, :3, :3] = self.rot
        M[:, :3, 3] = self.pos
        return M


def build_rig(tpl: Template, joints: dict, F=None) -> Rig:
    """joints: short name -> world position.  F: 3x3 rotation taking the template's facing (+Z) to the
    character's facing (identity, or a 180deg turn about Y for characters modelled facing -Z)."""
    F = np.eye(3) if F is None else F
    N = len(tpl.names)
    pos = np.array([joints[s] for s in tpl.short], dtype=np.float64)
    swing = [None] * N
    for i in range(N):
        c = tpl.primary_child[i]
        if c >= 0:
            d_src = F @ (tpl.rest_pos[c] - tpl.rest_pos[i])
            d_new = pos[c] - pos[i]
            if np.linalg.norm(d_new) < 1e-9:
                swing[i] = np.eye(3)
            else:
                swing[i] = rotation_between(d_src, d_new)
    # end bones inherit their parent's swing
    for i in range(N):
        if swing[i] is None:
            swing[i] = swing[tpl.parent[i]] if tpl.parent[i] >= 0 and swing[tpl.parent[i]] is not None else np.eye(3)
    rot = np.stack([swing[i] @ F @ tpl.rest_rot[i] for i in range(N)])
    return Rig(tpl, pos, rot)


def retarget_animations(tpl: Template, rig: Rig, floor_y: float, clips=None, F=None):
    """Return clips ready for export: [{name, times, rot (T,64,4), hips_t (T,3)}]."""
    F = np.eye(3) if F is None else F
    hips = tpl.index["mixamorig:Hips"]
    k_hips = tpl.animated.index("mixamorig:Hips")
    # root motion scale: hips height above the floor (new) vs template (floor at y=0)
    src_h = tpl.rest_pos[hips][1] - 0.0
    new_h = rig.pos[hips][1] - floor_y
    s = new_h / src_h
    out = []
    for a in tpl.anim:
        if clips is not None and a["name"] not in clips:
            continue
        rot = a["rot"].astype(np.float32)
        rot = rot / np.linalg.norm(rot, axis=-1, keepdims=True)
        if not np.allclose(F, np.eye(3)):      # character faces the other way: turn the whole motion
            R = F @ quat_to_mat(rot[:, k_hips])
            q = np.stack([mat_to_quat(m) for m in R])
            q = q * np.where(np.einsum("ij,ij->i", q, rot[:, k_hips]) < 0, -1.0, 1.0)[:, None]
            rot = rot.copy()
            rot[:, k_hips] = q.astype(np.float32)
        d = (a["hips_t"] - tpl.rest_pos[hips][None, :].astype(np.float32)) @ F.T.astype(np.float32)
        ht = rig.pos[hips][None, :] + s * d
        out.append({"name": a["name"], "times": a["times"], "rot": rot, "hips_t": ht.astype(np.float32)})
    return out, s


# --------------------------------------------------------------------------- #
# forward kinematics + linear blend skinning (used for export checks & self-tests)
# --------------------------------------------------------------------------- #
def fk_world(parent, local_R, local_t):
    """local_R (F,N,3,3), local_t (F,N,3) -> world (F,N,4,4); parents must precede children."""
    F, N = local_R.shape[:2]
    W = np.zeros((F, N, 4, 4))
    W[..., 3, 3] = 1.0
    for i in range(N):
        p = parent[i]
        if p < 0:
            W[:, i, :3, :3] = local_R[:, i]
            W[:, i, :3, 3] = local_t[:, i]
        else:
            W[:, i, :3, :3] = W[:, p, :3, :3] @ local_R[:, i]
            W[:, i, :3, 3] = np.einsum("fij,fj->fi", W[:, p, :3, :3], local_t[:, i]) + W[:, p, :3, 3]
    return W


def pose_world(tpl: Template, rig: Rig, clip, frames):
    """World joint matrices of `rig` playing `clip` (output of retarget_animations) at `frames`."""
    N = len(tpl.names)
    F = len(frames)
    lt = np.tile(rig.local_t[None], (F, 1, 1))
    lR = np.tile(quat_to_mat(rig.local_q)[None], (F, 1, 1, 1))
    for k, name in enumerate(tpl.animated):
        i = tpl.index[name]
        lR[:, i] = quat_to_mat(clip["rot"][frames, k])
    hips = tpl.index["mixamorig:Hips"]
    lt[:, hips] = clip["hips_t"][frames]
    return fk_world(rig.parent, lR, lt)


def skin_points(rest_pts, joint_idx, weights, W_rest, W_pose):
    """Linear blend skinning. joint_idx/weights (V,K); W_* (N,4,4) / (F,N,4,4). -> (F,V,3)"""
    inv = np.linalg.inv(W_rest)
    M = np.einsum("fnij,njk->fnik", W_pose, inv)          # (F,N,4,4)
    F = M.shape[0]
    V = len(rest_pts)
    out = np.zeros((F, V, 3))
    ph = np.concatenate([rest_pts.astype(np.float64), np.ones((V, 1))], 1)
    for k in range(joint_idx.shape[1]):
        w = weights[:, k]
        nz = w > 0
        if not nz.any():
            continue
        Mk = M[:, joint_idx[nz, k]]                        # (F,Vn,4,4)
        out[:, nz] += w[nz][None, :, None] * np.einsum("fvij,vj->fvi", Mk[..., :3, :], ph[nz])
    return out
