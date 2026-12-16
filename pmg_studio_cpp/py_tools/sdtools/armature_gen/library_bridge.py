"""The Shattered Dreams animation library on the armature (delta 130).

Every clip of the library (data/anim/library.json + the studio home's anim layer, studio/animlib.py: 1,115 clips --
the Mixamo pack, the Meshy exports, the generator's packs, sprite-rig clips) is on the engine's 22-joint universal
rig. armature_gen plays Mixamo-template tracks (template.py: local rotations of the 65 Mixamo bones + Hips
translation). This module turns a library clip into such a track, so a rigged character can carry any library clip
next to (or instead of) the 14 bundled Mixamo clips:

    universal world rotation G_j  (Euler degrees R = Rz*Ry*Rx per joint, identity bind, FK down the parents)
    Mixamo bone b that drives j    (the same table tools/import_pool_clips.py imports with: DRIVE)
    world  W_b = G_j * A_j^-1 * RW_b       A_j turns j's universal rest segment onto b's template rest segment
    local  q_b = W_parent^T * W_b          (the template's rest-relative local track)

It is the inverse of the importer's retarget: a library clip imported from Mixamo comes back onto the Mixamo skeleton
(the round trip is checked in studio/tests/test_armature.py). Bones the universal rig has no joint for keep their
rest pose relative to their parent (fingers, end bones); Mixamo's Spine and Spine1 turn together as the
universal spine (the segment Spine -> Spine2 the importer measures).

Only JSON data is read (never executed); clip files are capped at 8 MB and 900 keys (the engine's limits).
"""
from __future__ import annotations

import json
import pathlib
import re

import numpy as np

from .mathutil import mat_to_quat
from .template import PREFIX, Template

MAX_FILE = 8 << 20
MAX_KEYS = 900
KEY_HZ_DEFAULT = 30

# universal joint -> (Mixamo bone that carries it, segment start, segment end): tools/import_pool_clips.py DRIVE
DRIVE = {"pelvis": ("Hips", "Hips", "Spine"), "spine": ("Spine1", "Spine", "Spine2"),
         "chest": ("Spine2", "Spine2", "Neck"), "neck": ("Neck", "Neck", "Head"), "head": ("Head", "Head", "HeadTop_End")}
for _s, _S in (("l", "Left"), ("r", "Right")):
    DRIVE.update({
        f"shoulder_{_s}": (f"{_S}Shoulder", f"{_S}Shoulder", f"{_S}Arm"),
        f"upperArm_{_s}": (f"{_S}Arm", f"{_S}Arm", f"{_S}ForeArm"),
        f"forearm_{_s}": (f"{_S}ForeArm", f"{_S}ForeArm", f"{_S}Hand"),
        f"hand_{_s}": (f"{_S}Hand", f"{_S}Hand", f"{_S}HandMiddle1"),
        f"thigh_{_s}": (f"{_S}UpLeg", f"{_S}UpLeg", f"{_S}Leg"),
        f"shin_{_s}": (f"{_S}Leg", f"{_S}Leg", f"{_S}Foot"),
        f"foot_{_s}": (f"{_S}Foot", f"{_S}Foot", f"{_S}ToeBase"),
        f"toe_{_s}": (f"{_S}ToeBase", f"{_S}ToeBase", f"{_S}Toe_End"),
    })
UNIV_END = {"pelvis": "spine", "spine": "chest", "chest": "neck", "neck": "head",
            "shoulder_l": "upperArm_l", "upperArm_l": "forearm_l", "forearm_l": "hand_l",
            "shoulder_r": "upperArm_r", "upperArm_r": "forearm_r", "forearm_r": "hand_r",
            "thigh_l": "shin_l", "shin_l": "foot_l", "foot_l": "toe_l",
            "thigh_r": "shin_r", "shin_r": "foot_r", "foot_r": "toe_r"}
UNIV_DIR = {"head": (0.0, 1.0, 0.0), "hand_l": (0.0, -1.0, 0.0), "hand_r": (0.0, -1.0, 0.0),
            "toe_l": (0.0, 0.0, 1.0), "toe_r": (0.0, 0.0, 1.0)}
CLIP_FILE = re.compile(r"^(clipsets|(pool|lib)_[a-z0-9_]{1,40})\.json$")
CLIP_ID = re.compile(r"^[a-z0-9_]{1,40}/[A-Za-z0-9_\-]{1,64}$")


class LibraryError(ValueError):
    pass


# ------------------------------------------------------------------------------------------------ maths
def _axis(ax, deg):
    t = np.radians(deg)
    c, s = np.cos(t), np.sin(t)
    if ax == 0:
        return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])
    if ax == 1:
        return np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])
    return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])


def euler_deg(e) -> np.ndarray:
    """The engine's joint rotation: R = Rz * Ry * Rx, degrees (src/game/Animation.cpp)."""
    return _axis(2, e[2]) @ _axis(1, e[1]) @ _axis(0, e[0])


def between(a, b) -> np.ndarray:
    """The smallest rotation taking direction a onto b (3x3)."""
    a = np.asarray(a, float) / max(np.linalg.norm(a), 1e-12)
    b = np.asarray(b, float) / max(np.linalg.norm(b), 1e-12)
    v, c = np.cross(a, b), float(np.dot(a, b))
    if c < -0.999999:
        ax = np.cross(a, [1.0, 0, 0] if abs(a[0]) < 0.9 else [0, 1.0, 0])
        ax /= np.linalg.norm(ax)
        return 2 * np.outer(ax, ax) - np.eye(3)
    k = np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]])
    return np.eye(3) + k + k @ k / (1 + c)


# ------------------------------------------------------------------------------------------------ library
def _read_json(path: pathlib.Path) -> dict:
    if path.is_symlink() or not path.is_file() or path.stat().st_size > MAX_FILE:
        raise LibraryError(f"{path.name}: not a readable clip file")
    doc = json.loads(path.read_text(encoding="utf-8"))
    if not isinstance(doc, dict):
        raise LibraryError(f"{path.name}: not an object")
    return doc


class Library:
    """The merged library (studio/animlib.py) -- catalog, rig, and clip lookup by id or full name."""

    def __init__(self, home=None, base=None):
        from sdtools import studio_link
        animlib = studio_link.import_studio("animlib")
        self.cat = animlib.catalog(home, base)
        if not self.cat.get("clips"):
            raise LibraryError("no animation library here (native/sd_engine/assets/data/anim/library.json)")
        self.base = animlib.base_dir(base)
        try:
            self.user = animlib.user_dir(home)
        except animlib.AnimLibError:
            self.user = None
        rig = self.cat["rigs"]["body"]
        self.joints = list(rig["joints"])
        self.parents = list(rig["parents"])
        self.rest = {j: np.asarray(rig["rest"][j], float) for j in self.joints}
        self.by_id = {c["id"]: c for c in self.cat["clips"] if c.get("rig") == "body"}
        self.by_name = {}
        for c in self.by_id.values():
            self.by_name.setdefault(str(c.get("name", "")).lower(), c)
        self._files = {}

    def find(self, key: str) -> dict:
        key = str(key).strip()
        c = self.by_id.get(key) or self.by_name.get(key.lower())
        if c is None:
            raise LibraryError(f"no clip {key!r} in the animation library (studio anim-library list --q ...)")
        return c

    def select(self, ids=(), group: str = "", game: str = "", limit: int = 64) -> list:
        out = [self.find(i) for i in ids]
        if group or game:
            out += [c for c in self.by_id.values() if (not group or c.get("group") == group)
                    and (not game or game in (c.get("games") or []))]
        seen, uniq = set(), []
        for c in out:
            if c["id"] not in seen:
                seen.add(c["id"])
                uniq.append(c)
        if len(uniq) > limit:
            raise LibraryError(f"{len(uniq)} clips: at most {limit} in one character (narrow the group / game)")
        return uniq

    def clip_data(self, entry: dict) -> tuple:
        """-> (clip dict, keyHz, joints of the file)"""
        f = entry["file"]
        if not CLIP_FILE.match(f):
            raise LibraryError(f"{f}: not a clip file name")
        if f not in self._files:
            p = None
            if self.user is not None and (self.user / f).is_file():
                p = self.user / f                              # the user layer first, as everything reads it
            elif self.base is not None:
                p = self.base / f
            if p is None:
                raise LibraryError(f"{f}: not found")
            self._files[f] = _read_json(p)
        doc = self._files[f]
        c = ((doc.get("sets") or {}).get(entry["set"]) or {}).get("clips", {}).get(entry["clip"])
        if not isinstance(c, dict):
            raise LibraryError(f"{entry['id']}: not in {f}")
        return c, int(doc.get("keyHz") or KEY_HZ_DEFAULT), list(doc.get("joints") or self.joints)

    # world rotations of the universal joints and the pelvis offset, per key
    def world(self, entry: dict):
        c, hz, fjoints = self.clip_data(entry)
        n = int(c.get("keys", 0))
        if not 1 <= n <= MAX_KEYS:
            raise LibraryError(f"{entry['id']}: {n} keys")
        loc = np.tile(np.eye(3), (n, len(self.joints), 1, 1))
        ji = {j: i for i, j in enumerate(self.joints)}
        for j, e in (c.get("const") or {}).items():
            if j in ji and isinstance(e, list) and len(e) == 3:
                loc[:, ji[j]] = euler_deg(np.asarray(e, float))
        for j, tr in (c.get("tracks") or {}).items():
            if j not in ji or not isinstance(tr, list) or len(tr) != 3 * n:
                continue
            a = np.asarray(tr, float).reshape(n, 3)
            if not np.isfinite(a).all():
                raise LibraryError(f"{entry['id']}: {j} has non-numbers")
            for k in range(n):
                loc[k, ji[j]] = euler_deg(a[k])
        G = np.zeros_like(loc)
        for i, p in enumerate(self.parents):
            G[:, i] = loc[:, i] if p < 0 else G[:, p] @ loc[:, i]
        pel = np.zeros((n, 3))
        if isinstance(c.get("pelvis"), list) and len(c["pelvis"]) == 3 * n:
            pel = np.asarray(c["pelvis"], float).reshape(n, 3)
        return G, pel, hz, bool(c.get("loop", False))

    def univ_dir(self, j):
        if j in UNIV_DIR:
            return np.asarray(UNIV_DIR[j], float)
        d = self.rest[UNIV_END[j]] - self.rest[j]
        return d / np.linalg.norm(d)


# ------------------------------------------------------------------------------------------------ to the template
def _clip_name(entry: dict, taken: set) -> str:
    base = re.sub(r"[^A-Za-z0-9_]+", "_", str(entry.get("name") or entry["clip"])).strip("_")[:40] or entry["clip"]
    name, k = base, 2
    while name in taken:
        name = f"{base}_{k}"
        k += 1
    taken.add(name)
    return name


def template_clip(lib: Library, tpl: Template, entry: dict, name: str | None = None) -> dict:
    """One library clip -> {name, times, rot (T, nanimated, 4), hips_t (T, 3), source}: a template clip."""
    G, pel, hz, loop = lib.world(entry)
    n = len(G)
    idx = tpl.index
    RW, RP = tpl.rest_rot, tpl.rest_pos
    ji = {j: i for i, j in enumerate(lib.joints)}
    drive_of = {}                                           # template bone index -> universal joint
    A = {}
    for j, (b, s, e) in DRIVE.items():
        bi = idx[PREFIX + b]
        drive_of[bi] = j
        mdir = RP[idx[PREFIX + e]] - RP[idx[PREFIX + s]]
        A[j] = between(lib.univ_dir(j), mdir)
    N = len(tpl.names)
    spine, hips, spine1 = idx[PREFIX + "Spine"], idx[PREFIX + "Hips"], idx[PREFIX + "Spine1"]
    out_rot = np.zeros((n + (1 if loop and n > 1 else 0), len(tpl.animated), 4), np.float32)
    anim_idx = [idx[a] for a in tpl.animated]
    for k in range(n):
        W = [None] * N
        D = {}                                              # world delta from rest per template bone
        for bi, j in drive_of.items():
            D[bi] = G[k, ji[j]] @ A[j].T
        D[spine] = D[spine1]                                # Spine..Spine2 turn as the one universal spine
        for i in range(N):
            if i in D:
                W[i] = D[i] @ RW[i]
            else:                                           # fingers, ends: rigid with the parent
                p = tpl.parent[i]
                W[i] = (W[p] @ RW[p].T @ RW[i]) if p >= 0 else RW[i]
        for a, i in enumerate(anim_idx):
            p = tpl.parent[i]
            L = W[i] if p < 0 else W[p].T @ W[i]
            q = mat_to_quat(L)
            if k and np.dot(q, out_rot[k - 1, a]) < 0:
                q = -q
            out_rot[k, a] = q
    if len(out_rot) > n:                                    # a loop closes on its first pose
        out_rot[n] = out_rot[0] * np.where((out_rot[0] * out_rot[n - 1]).sum(-1, keepdims=True) < 0, -1, 1)
    # Hips translation: the pelvis offset is in hip heights; the template's hips stand at rest_pos (floor y = 0)
    H_u = float(lib.rest["pelvis"][1])
    H_t = float(RP[hips][1])
    root = G[:, ji["root"]] if "root" in ji else np.tile(np.eye(3), (n, 1, 1))
    P = np.einsum("kij,kj->ki", root, lib.rest["pelvis"][None, :] + pel * H_u)
    d = (P - lib.rest["pelvis"][None, :]) / H_u
    hips_t = (RP[hips][None, :] + d * H_t).astype(np.float32)
    if len(out_rot) > n:
        hips_t = np.concatenate([hips_t, hips_t[:1]], 0)
    times = (np.arange(len(out_rot)) / float(hz)).astype(np.float32)
    return {"name": name or entry["clip"], "times": times, "rot": out_rot, "hips_t": hips_t,
            "source": entry["id"], "loop": loop}


def add_library_clips(tpl: Template, keys=(), group: str = "", game: str = "", home=None, base=None,
                      limit: int = 64) -> list:
    """Append library clips to tpl.anim (and tpl.anim_names); returns their template names."""
    lib = Library(home, base)
    taken = set(tpl.anim_names)
    names = []
    for e in lib.select(keys, group, game, limit):
        c = template_clip(lib, tpl, e, _clip_name(e, taken))
        tpl.anim.append(c)
        tpl.anim_names.append(c["name"])
        names.append(c["name"])
    return names
