"""Skeleton fitting: bare, upright humanoid mesh (T-pose or A-pose) -> Mixamo joint positions.

Works in a canonical frame: +Y up, character faces +Z, left side of the character is +X,
x centred on the body.  `rig.py` takes care of getting any input into / out of that frame.

Every landmark follows the same recipe: a body-proportion prior (fractions of height, as used
by the Mixamo rig) refined by a measurement of the actual geometry, and clamped to a sane
range around the prior so one bad measurement cannot wreck the skeleton.  Any joint can be
overridden by the caller (`overrides`).
"""
from __future__ import annotations

import numpy as np

# ---- Mixamo proportion constants (fractions of body height H) ------------------------------
K_HEAD_TO_NECK = 0.0771      # Head joint -> Neck joint
K_NECK_TO_SPINE2 = 0.0506    # Neck joint -> Spine2
K_NECK_TO_CLAV = 0.0245      # Neck joint -> clavicle / shoulder line
K_HIPS_ABOVE_LEG = 0.0524    # UpLeg joints -> Hips
K_HIP_Y = 0.505              # UpLeg height above the soles (prior)
K_SHOULDER_X = (0.090, 0.150)  # allowed |x| of the shoulder joint
K_SHOULDER_X_PRIOR = 0.1153
K_CLAV_X = 0.0258
K_HAND_LEN = 0.125           # wrist -> fingertip (Mixamo hands run long)
K_SPINE_Z_BIAS = -0.0176     # spine sits behind mid-depth of the torso
K_ELBOW_FRAC = 0.52          # elbow along shoulder->wrist
K_ANKLE_ABOVE_FOOT = 0.022   # ankle above the instep line
K_TOE_FRAC = 0.62            # ToeBase along ankle->toe tip
K_TOE_Y = 0.0245


def _slab(V, axis, c, half):
    return V[np.abs(V[:, axis] - c) < half]


def _smooth(a, k=2):
    if len(a) < 2 * k + 1:
        return a
    ker = np.ones(2 * k + 1) / (2 * k + 1)
    pad = np.pad(a, k, mode="edge")
    return np.convolve(pad, ker, mode="valid")


def _clamp(v, lo, hi):
    return float(min(max(v, lo), hi))



def hand_frame(V, W, T, sgn, H):
    """Local frame of a hand: u = wrist->tip, w = front/back spread axis, n = palm normal."""
    uh = T - W
    Lw = np.linalg.norm(uh)
    uh = uh / Lw
    w = np.array([0.0, 0.0, 1.0]) - uh * uh[2]
    w /= np.linalg.norm(w)
    n = np.cross(uh, w)
    if n[0] * sgn > 0:       # palm normal points toward the body
        n = -n
    rel = V - W
    a_ = rel @ uh
    hand = V[(a_ > 0.1 * Lw) & (a_ < 1.05 * Lw) & (np.linalg.norm(rel - np.outer(a_, uh), axis=1) < 0.08 * H)
             & (sgn * V[:, 0] > 0.17 * H)]
    if len(hand) > 30:
        wb = (hand - W) @ w
        wlo, whi = np.percentile(wb, 3), np.percentile(wb, 97)
        wc, ww = 0.5 * (wlo + whi), max(whi - wlo, 0.025 * H)
    else:
        wc, ww = 0.0, 0.05 * H
    return uh, Lw, w, n, wc, ww


class FitResult(dict):
    """name -> xyz for all 65 Mixamo bones (short names), plus .info diagnostics."""
    info: dict


def fit_skeleton(P: np.ndarray, V: np.ndarray, h: float, finger_layout: dict, overrides: dict | None = None):
    """P: dense surface points, V: solid voxel centres (uniform density), h: voxel size."""
    overrides = overrides or {}
    info: dict = {"warnings": []}
    y0, y1 = float(P[:, 1].min()), float(P[:, 1].max())
    H = y1 - y0
    J: dict[str, np.ndarray] = {}

    def Y(frac):  # absolute height from a fraction of H above the soles
        return y0 + frac * H

    # ================================================================== head & neck
    # narrowest central cross-section between 0.83H and 0.95H = the neck
    cen = V[np.abs(V[:, 0]) < 0.07 * H]
    bins = np.arange(Y(0.80), Y(0.97), h)
    area = np.array([np.sum((cen[:, 1] >= b) & (cen[:, 1] < b + h)) for b in bins], dtype=float)
    area = _smooth(area, 1)
    lo = np.searchsorted(bins, Y(0.855)); hi = np.searchsorted(bins, Y(0.935))
    if hi - lo >= 3 and area[lo:hi].min() > 0:
        y_head = float(bins[lo + int(np.argmin(area[lo:hi]))] + h / 2)
    else:
        y_head = Y(0.894)
        info["warnings"].append("neck not found; using proportion")
    y_head = _clamp(y_head, Y(0.86), Y(0.93))
    y_neck = y_head - K_HEAD_TO_NECK * H
    y_spine2 = y_neck - K_NECK_TO_SPINE2 * H
    y_clav = y_neck - K_NECK_TO_CLAV * H
    info["y_head_frac"] = (y_head - y0) / H

    # ================================================================== legs
    # foot top (instep) from the front extent of the foot vs the shin
    legV = {}
    for s, sgn in (("Left", 1), ("Right", -1)):
        legV[s] = V[(sgn * V[:, 0] > 0.006 * H) & (sgn * V[:, 0] < 0.20 * H)]
    zfront = lambda Q, y: (Q[np.abs(Q[:, 1] - y) < 0.7 * h][:, 2].max()
                           if np.any(np.abs(Q[:, 1] - y) < 0.7 * h) else np.nan)
    ys_scan = np.arange(Y(0.0) + h / 2, Y(0.20), h)
    zf = {s: np.array([zfront(legV[s], y) for y in ys_scan]) for s in legV}
    ankle_y = {}
    for s in legV:
        base = np.nanmedian(zf[s][(ys_scan > Y(0.11)) & (ys_scan < Y(0.17))])
        thr = base + 0.02 * H
        above = np.where((ys_scan > Y(0.025)) & (zf[s] <= thr))[0]
        y_cross = ys_scan[above[0]] if len(above) else Y(0.10)
        ankle_y[s] = _clamp(y_cross + K_ANKLE_ABOVE_FOOT * H, Y(0.05), Y(0.13))
    y_ankle = 0.5 * (ankle_y["Left"] + ankle_y["Right"])
    y_hip = Y(K_HIP_Y)
    y_knee = 0.5 * (y_ankle + y_hip)
    info["y_ankle"], info["y_knee"], info["y_hip"] = y_ankle, y_knee, y_hip

    def leg_med(Q, y):
        q = _slab(Q, 1, y, 0.03 * H)
        if len(q) < 10:
            q = _slab(Q, 1, y, 0.08 * H)
        return np.median(q[:, 0]), np.median(q[:, 2])

    leg_pts = {}
    for s, sgn in (("Left", 1), ("Right", -1)):
        hx, hz = leg_med(legV[s], y_hip)
        kx, kz = leg_med(legV[s], y_knee)
        ax, az = leg_med(legV[s], y_ankle + 0.03 * H)
        leg_pts[s] = [np.array([hx, y_hip, hz]), np.array([kx, y_knee, kz]), np.array([ax, y_ankle, az])]
    # symmetrise x of the hip joints (gear is rarely symmetric, the skeleton should be)
    for k in range(3):
        xm = 0.5 * (abs(leg_pts["Left"][k][0]) + abs(leg_pts["Right"][k][0]))
        leg_pts["Left"][k][0], leg_pts["Right"][k][0] = xm, -xm

    # toes: farthest foot point along the foot direction
    for s, sgn in (("Left", 1), ("Right", -1)):
        foot = P[(sgn * P[:, 0] > 0.006 * H) & (P[:, 1] < y0 + 0.06 * H)]
        a = leg_pts[s][2]
        d = np.array([0.0, 1.0])
        for _ in range(3):
            proj = (foot[:, [0, 2]] - a[[0, 2]]) @ d
            tip = foot[np.argmax(proj)]
            dd = tip[[0, 2]] - a[[0, 2]]
            if np.linalg.norm(dd) > 1e-6:
                d = dd / np.linalg.norm(dd)
        ty = y0 + K_TOE_Y * H
        tb = np.array([a[0] + K_TOE_FRAC * (tip[0] - a[0]), ty, a[2] + K_TOE_FRAC * (tip[2] - a[2])])
        te = np.array([tb[0] + 0.55 * (tip[0] - tb[0]), ty, tb[2] + 0.55 * (tip[2] - tb[2])])
        J[f"{s}UpLeg"], J[f"{s}Leg"], J[f"{s}Foot"] = leg_pts[s]
        J[f"{s}ToeBase"], J[f"{s}Toe_End"] = tb, te

    # ================================================================== spine / neck / head
    # mid-depth profile of the torso -> straight line z(y)
    ys = np.linspace(Y(0.50), Y(0.84), 14)
    mids = []
    for y in ys:
        q = P[(np.abs(P[:, 1] - y) < 0.02 * H) & (np.abs(P[:, 0]) < 0.10 * H)]
        mids.append(0.5 * (np.percentile(q[:, 2], 2) + np.percentile(q[:, 2], 98)) if len(q) > 20 else np.nan)
    mids = np.array(mids)
    ok = ~np.isnan(mids)
    c1, c0 = np.polyfit(ys[ok], mids[ok], 1) if ok.sum() >= 3 else (0.0, 0.0)
    zline = lambda y: c1 * y + c0 + K_SPINE_Z_BIAS * H
    y_hips = y_hip + K_HIPS_ABOVE_LEG * H
    for k, name in enumerate(("Hips", "Spine", "Spine1", "Spine2")):
        yy = y_hips + (y_spine2 - y_hips) * k / 3.0
        J[name] = np.array([0.0, yy, zline(yy)])
    J["Neck"] = np.array([0.0, y_neck, zline(y_neck)])
    J["Head"] = np.array([0.0, y_head, zline(y_neck) + 0.0077 * H])
    top = P[P[:, 1] > y1 - 0.03 * H]
    J["HeadTop_End"] = np.array([top[:, 0].mean(), y1 - 0.005 * H, top[:, 2].mean()])

    # ================================================================== arms
    arm_cache = {}
    for s, sgn in (("Left", 1), ("Right", -1)):
        S0 = np.array([sgn * K_SHOULDER_X_PRIOR * H, y_clav, J["Spine2"][2]])
        # the widest point of the body is on the hand; the fingertip is the point of that hand farthest from the shoulder
        T0 = V[np.argmax(sgn * V[:, 0])]
        hand0 = V[np.linalg.norm(V - T0, axis=1) < 0.12 * H]
        T = hand0[np.argmax(np.linalg.norm(hand0 - S0, axis=1))]
        chord = T - S0
        u = chord / np.linalg.norm(chord)
        # ---- track the limb: march outwards, re-centring on the local cross-section
        step, R = 0.022 * H, 0.055 * H
        d = np.array([chord[0], chord[1], 0.0])      # upper arm starts in the coronal plane
        d /= np.linalg.norm(d)
        p = S0 + d * (0.25 * np.linalg.norm(chord[:2]))
        track = [p.copy()]
        for _ in range(60):
            pred = p + d * step
            rel = V - pred
            al = rel @ d
            m = (np.abs(al) < step * 0.75) & (np.linalg.norm(rel - np.outer(al, d), axis=1) < R)
            if m.sum() < 12:
                break
            newp = V[m].mean(0)
            nd = newp - p
            nn = np.linalg.norm(nd)
            if nn < 1e-6:
                break
            d = 0.6 * d + 0.4 * nd / nn           # smoothed direction
            d = d + max(0.0, 0.35 - float(d @ u)) * u   # never turn away from the fingertip
            d /= np.linalg.norm(d)
            p = newp
            track.append(p.copy())
            if np.linalg.norm(p - T) < 0.03 * H or (p - S0) @ u > np.linalg.norm(chord):
                break
        track = np.array(track)
        if np.linalg.norm(track[-1] - T) > 0.12 * H:      # tracker lost the arm: fall back to the straight chord
            info["warnings"].append(f"{s} arm: centre line not found, using a straight arm")
            ts_ = np.linspace(0.25, 1.0, 12)[:, None]
            track = S0 + chord * ts_
        # ---- shoulder joint: upper-arm line (first ~35% of the track) at the shoulder x prior
        nup = max(3, int(0.35 * len(track)))
        up = track[:nup]
        c0_ = up.mean(0)
        dvec = np.linalg.svd(up - c0_)[2][0]
        if dvec[0] * sgn < 0:
            dvec = -dvec
        sx = sgn * K_SHOULDER_X_PRIOR * H
        if abs(dvec[0]) > 0.2:
            Sj = c0_ + dvec * ((sx - c0_[0]) / dvec[0])
            Sj[1] = _clamp(Sj[1], y_clav - 0.04 * H, y_clav + 0.04 * H)
        else:
            Sj = np.array([sx, y_clav, c0_[2]])
        Sj[0] = sx
        arm_cache[s] = (sgn, T, track, Sj)
    # shoulders are level: blend the neck-based height with the measured arm lines of both sides
    y_sh = 0.7 * y_clav + 0.3 * 0.5 * (arm_cache["Left"][3][1] + arm_cache["Right"][3][1])
    for s in ("Left", "Right"):
        sgn, T, track, Sj = arm_cache[s]
        Sj = Sj.copy()
        Sj[1] = y_sh
        # ---- wrist: walk back from the tip along the track until one hand length away
        poly = np.vstack([Sj, track, T])
        Lh = K_HAND_LEN * H
        dT = np.linalg.norm(poly - T, axis=1)
        k = int(np.where(dT >= Lh)[0][-1]) if np.any(dT >= Lh) else 0
        k = min(k, len(poly) - 2)
        a_, b_ = poly[k], poly[k + 1]
        f = (Lh - dT[k + 1]) / max(dT[k] - dT[k + 1], 1e-9)
        W = b_ + (a_ - b_) * _clamp(f, 0, 1)
        # ---- elbow: K_ELBOW_FRAC of the arc length of S..W
        sub = [Sj] + [q for q in track if np.linalg.norm(q - Sj) < np.linalg.norm(W - Sj)] + [W]
        sub = np.array(sub)
        seg = np.linalg.norm(np.diff(sub, axis=0), axis=1)
        cum = np.concatenate([[0], np.cumsum(seg)])
        target = K_ELBOW_FRAC * cum[-1]
        i = max(0, min(int(np.searchsorted(cum, target)) - 1, len(sub) - 2))
        E = sub[i] + (sub[i + 1] - sub[i]) * ((target - cum[i]) / max(seg[i], 1e-9))
        info[f"{s}_track"] = track
        J[f"{s}Shoulder"] = np.array([sgn * K_CLAV_X * H, Sj[1], Sj[2]])
        J[f"{s}Arm"], J[f"{s}ForeArm"], J[f"{s}Hand"] = Sj, E, W
        info[f"{s}_tip"] = T

        # ------------------------------------------------------------ fingers
        uh, Lw, w, n, wc, ww = hand_frame(V, W, T, sgn, H)
        info[f"{s}_hand_w"] = ww
        for fname, joints in finger_layout.items():
            for k_, (fa, fb, fc) in enumerate(joints, start=1):
                p = W + uh * (fa * Lw) + w * (wc + fb * ww) + n * (fc * ww)
                J[f"{s}Hand{fname}{k_}"] = p
    # ================================================================== caller overrides
    for k, v in overrides.items():
        if k in J:
            J[k] = np.asarray(v, dtype=np.float64)
        else:
            info["warnings"].append(f"override for unknown joint {k!r} ignored")
    res = FitResult(J)
    res.info = info
    return res
