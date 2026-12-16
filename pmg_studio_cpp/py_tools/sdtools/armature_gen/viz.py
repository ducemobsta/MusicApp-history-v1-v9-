"""Quick orthographic preview renders (matplotlib, optional dependency)."""
from __future__ import annotations
import numpy as np


def render_views(path, points, bones=None, joints=None, colors=None, title="", views=("front", "side"),
                 point_size=0.15, joint_labels=False):
    """points (N,3). bones: list of (a,b) 3D segments; joints: (J,3) array.
    front = X-Y plane (looking down -Z), side = Z-Y plane, top = X-Z."""
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    n = len(views)
    fig, axes = plt.subplots(1, n, figsize=(5.2 * n, 7.2), dpi=110)
    if n == 1:
        axes = [axes]
    for ax, v in zip(axes, views):
        ix, iy = {"front": (0, 1), "side": (2, 1), "top": (0, 2)}[v]
        ax.scatter(points[:, ix], points[:, iy], s=point_size, c=colors if colors is not None else "#8aa0b8",
                   linewidths=0, alpha=0.55 if bones is not None else 0.9)
        if bones is not None:
            for a, b in bones:
                ax.plot([a[ix], b[ix]], [a[iy], b[iy]], "-", color="#e8402a", lw=1.4)
        if joints is not None:
            ax.scatter(joints[:, ix], joints[:, iy], s=9, c="#ffd21f", edgecolors="k", linewidths=0.4, zorder=5)
        ax.set_aspect("equal")
        ax.set_title(f"{title} [{v}]", fontsize=9)
        ax.grid(alpha=0.2)
    fig.tight_layout()
    fig.savefig(path)
    plt.close(fig)
