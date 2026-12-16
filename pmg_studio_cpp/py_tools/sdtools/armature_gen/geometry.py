"""Mesh sampling + sparse voxel volume (numpy-only)."""
from __future__ import annotations
import numpy as np


def surface_points(pos: np.ndarray, tris: np.ndarray, spacing: float, seed: int = 0,
                   max_points: int = 1_500_000) -> np.ndarray:
    """Vertices + area-proportional random samples so no gap is larger than ~`spacing`."""
    pos = pos.astype(np.float64)
    a, b, c = pos[tris[:, 0]], pos[tris[:, 1]], pos[tris[:, 2]]
    area = 0.5 * np.linalg.norm(np.cross(b - a, c - a), axis=1)
    n = np.floor(area / (spacing * spacing)).astype(np.int64)
    n = np.minimum(n, 4000)
    # always at least the centroid for non-degenerate tris
    n = np.maximum(n, (area > 0).astype(np.int64))
    total = int(n.sum())
    if total > max_points:
        n = np.maximum((n * (max_points / total)).astype(np.int64), 1)
        total = int(n.sum())
    rng = np.random.default_rng(seed)
    tid = np.repeat(np.arange(len(tris)), n)
    r1, r2 = rng.random(total), rng.random(total)
    s = np.sqrt(r1)
    u, v, w = 1 - s, s * (1 - r2), s * r2
    pts = a[tid] * u[:, None] + b[tid] * v[:, None] + c[tid] * w[:, None]
    return np.concatenate([pos, pts], 0).astype(np.float32)


_N6 = [(1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)]


def _shift_or(dst: np.ndarray, src: np.ndarray, d):
    """dst |= src shifted by d (no wraparound)."""
    sl_d, sl_s = [], []
    for k in d:
        if k > 0:
            sl_d.append(slice(k, None)); sl_s.append(slice(None, -k))
        elif k < 0:
            sl_d.append(slice(None, k)); sl_s.append(slice(-k, None))
        else:
            sl_d.append(slice(None)); sl_s.append(slice(None))
    dst[tuple(sl_d)] |= src[tuple(sl_s)]


class VoxelGrid:
    """Solid voxelization of a (possibly leaky) surface via shell + flood fill."""

    def __init__(self, points: np.ndarray, h: float, pad: int = 3):
        self.h = float(h)
        self.origin = points.min(0).astype(np.float64) - pad * h
        idx = np.floor((points - self.origin) / h).astype(np.int64)
        self.shape = tuple((idx.max(0) + pad + 1).tolist())
        shell = np.zeros(self.shape, dtype=bool)
        shell[idx[:, 0], idx[:, 1], idx[:, 2]] = True
        # close pin-holes: dilate by one voxel (6-neighbourhood)
        thick = shell.copy()
        for d in _N6:
            _shift_or(thick, shell, d)
        # flood-fill the outside from the padded border
        outside = np.zeros(self.shape, dtype=bool)
        outside[0, :, :] = outside[-1, :, :] = True
        outside[:, 0, :] = outside[:, -1, :] = True
        outside[:, :, 0] = outside[:, :, -1] = True
        outside &= ~thick
        free = ~thick
        while True:
            before = int(outside.sum())
            grow = outside.copy()
            for d in _N6:
                _shift_or(grow, outside, d)
            outside = grow & free
            if int(outside.sum()) == before:
                break
        self.solid = ~outside          # interior + the (1-voxel inflated) shell
        self.shell = shell
        self.n_solid = int(self.solid.sum())

    # coordinate helpers
    def to_index(self, p):
        return np.floor((np.asarray(p) - self.origin) / self.h).astype(np.int64)

    def centers(self, ijk):
        return self.origin + (np.asarray(ijk) + 0.5) * self.h


def vertex_normals(pos, tris):
    n = np.zeros_like(pos, dtype=np.float64)
    p = pos.astype(np.float64)
    fn = np.cross(p[tris[:, 1]] - p[tris[:, 0]], p[tris[:, 2]] - p[tris[:, 0]])
    for k in range(3):
        np.add.at(n, tris[:, k], fn)
    return (n / np.maximum(np.linalg.norm(n, axis=1, keepdims=True), 1e-12)).astype(np.float32)
