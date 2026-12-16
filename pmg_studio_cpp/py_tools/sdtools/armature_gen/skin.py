"""Automatic skin weights by voxel-geodesic binding (numpy only).

For every bone we compute the *geodesic* distance - the shortest path that stays inside
the character's volume - from the bone to every voxel.  A point on the left forearm is
therefore close to the forearm bone and far from the torso, even if the two are only a
few centimetres apart in the air, which is what plain "closest bone" skinning gets wrong
(armpit, crotch, hands near hips...).  Weights are a soft-min over those distances,
limited to the 4 strongest bones per vertex, then lightly smoothed over the mesh.
"""
from __future__ import annotations

import numpy as np

# 26-neighbourhood offsets
_OFFS = np.array([(i, j, k) for i in (-1, 0, 1) for j in (-1, 0, 1) for k in (-1, 0, 1)
                  if (i, j, k) != (0, 0, 0)], dtype=np.int64)
_OFF_LEN = np.linalg.norm(_OFFS, axis=1)


def seg_dist(P, a, b):
    """Distance from points P (N,3) to segment a-b."""
    ab = b - a
    L2 = float(ab @ ab)
    if L2 < 1e-12:
        return np.linalg.norm(P - a, axis=1)
    t = np.clip(((P - a) @ ab) / L2, 0.0, 1.0)
    return np.linalg.norm(P - (a + t[:, None] * ab), axis=1)


class VolumeGraph:
    """Solid voxels as graph nodes with 26-neighbour edges."""

    def __init__(self, solid: np.ndarray, origin: np.ndarray, h: float):
        self.h, self.origin = h, origin
        self.shape = solid.shape
        ijk = np.argwhere(solid)
        self.ijk = ijk
        self.N = len(ijk)
        self.centers = (origin + (ijk + 0.5) * h).astype(np.float32)
        lut = -np.ones(solid.shape, dtype=np.int32)
        lut[ijk[:, 0], ijk[:, 1], ijk[:, 2]] = np.arange(self.N, dtype=np.int32)
        self.lut = lut
        nbr = np.full((self.N, len(_OFFS)), -1, dtype=np.int32)
        sx, sy, sz = solid.shape
        for k, o in enumerate(_OFFS):
            q = ijk + o
            ok = (q[:, 0] >= 0) & (q[:, 0] < sx) & (q[:, 1] >= 0) & (q[:, 1] < sy) & (q[:, 2] >= 0) & (q[:, 2] < sz)
            idx = np.full(self.N, -1, dtype=np.int32)
            idx[ok] = lut[q[ok, 0], q[ok, 1], q[ok, 2]]
            nbr[:, k] = idx
        self.nbr = nbr
        self.step = (_OFF_LEN * h).astype(np.float32)

    def node_of(self, pts):
        """Solid voxel index for each point (nearest solid voxel if the point's own voxel is empty)."""
        q = np.floor((pts - self.origin) / self.h).astype(np.int64)
        q = np.clip(q, 0, np.array(self.shape) - 1)
        n = self.lut[q[:, 0], q[:, 1], q[:, 2]].astype(np.int64)
        miss = n < 0
        if miss.any():
            # fall back to nearest solid voxel centre (rare: points a voxel or more outside the shell)
            cand = self.centers
            for i in np.nonzero(miss)[0]:
                n[i] = int(np.argmin(np.sum((cand - pts[i]) ** 2, axis=1)))
        return n


def bone_geodesic(g: VolumeGraph, a, b, cutoff):
    """Geodesic distance (inside the volume) from segment a-b for nodes within `cutoff` (Euclid) of it.
    Returns (node_indices, distances)."""
    d0 = seg_dist(g.centers, a, b)
    idx = np.nonzero(d0 < cutoff)[0]
    if len(idx) == 0:
        return idx, np.zeros(0, np.float32)
    # seeds: voxels the bone passes through (at least the nearest one)
    seed_r = max(1.0 * g.h, float(d0[idx].min()) + 0.5 * g.h)
    n = len(idx)
    loc = np.full(g.N, n, dtype=np.int32)          # n = sentinel (inf)
    loc[idx] = np.arange(n, dtype=np.int32)
    nb = g.nbr[idx]
    nb_loc = np.where(nb >= 0, loc[np.maximum(nb, 0)], n)
    D = np.full(n + 1, np.inf, dtype=np.float32)
    seeds = d0[idx] <= seed_r
    D[:n][seeds] = d0[idx][seeds]
    step = g.step[None, :]
    for _ in range(2000):
        cand = D[nb_loc] + step
        new = np.minimum(D[:n], cand.min(1))
        if np.array_equal(new, D[:n]):
            break
        D[:n] = new
    return idx, D[:n]


def geodesic_weights(g: VolumeGraph, bone_segs, cutoff, sigma, verts, max_inf=4):
    """bone_segs: list of (a,b).  Returns dense (V, B) soft-min weights (before top-k) and the
    per-vertex Euclid fallback flag."""
    B = len(bone_segs)
    Dn = np.full((g.N, B), np.inf, dtype=np.float32)
    for k, (a, b) in enumerate(bone_segs):
        idx, d = bone_geodesic(g, a, b, cutoff)
        Dn[idx, k] = d
    node = g.node_of(verts)
    D = Dn[node]                                    # (V,B)
    dmin = D.min(1)
    bad = ~np.isfinite(dmin)
    if bad.any():                                   # not connected to any bone inside the cutoff
        for k, (a, b) in enumerate(bone_segs):
            D[bad, k] = seg_dist(verts[bad], a, b) + 10 * g.h
        dmin = D.min(1)
    W = np.exp(-(D - dmin[:, None]) / sigma)
    W[~np.isfinite(D)] = 0.0
    return W, bad


def topk_normalise(W, k=4, min_w=0.01):
    """Keep the k largest weights per row, drop tiny ones, normalise. Returns (idx (V,k), w (V,k))."""
    V, B = W.shape
    k = min(k, B)
    idx = np.argpartition(-W, k - 1, axis=1)[:, :k]
    w = np.take_along_axis(W, idx, axis=1)
    w = w / np.maximum(w.sum(1, keepdims=True), 1e-12)
    w[w < min_w] = 0.0
    w = w / np.maximum(w.sum(1, keepdims=True), 1e-12)
    order = np.argsort(-w, axis=1)
    return np.take_along_axis(idx, order, 1), np.take_along_axis(w, order, 1)


def smooth_weights(W, tris, iters=3, alpha=0.5):
    """Laplacian smoothing of dense weights over the mesh graph."""
    V = W.shape[0]
    e = np.concatenate([tris[:, [0, 1]], tris[:, [1, 2]], tris[:, [2, 0]]], 0)
    e = np.concatenate([e, e[:, ::-1]], 0)
    e = np.unique(e, axis=0)
    deg = np.bincount(e[:, 0], minlength=V).astype(np.float32)
    deg[deg == 0] = 1
    for _ in range(iters):
        acc = np.zeros_like(W)
        for c in range(W.shape[1]):
            acc[:, c] = np.bincount(e[:, 0], weights=W[e[:, 1], c], minlength=V)
        W = (1 - alpha) * W + alpha * acc / deg[:, None]
    return W
