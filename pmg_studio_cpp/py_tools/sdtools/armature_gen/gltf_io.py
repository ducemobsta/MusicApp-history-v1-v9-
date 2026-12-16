"""Minimal numpy-only GLB reader / writer.

Only the parts of glTF 2.0 that matter for a skinned humanoid are supported:
meshes (triangles), materials/textures/images (copied through untouched),
nodes, skins and animations.  No third-party dependencies.
"""
from __future__ import annotations

import json
import struct
from dataclasses import dataclass, field

import numpy as np

_CT = {5120: np.int8, 5121: np.uint8, 5122: np.int16, 5123: np.uint16,
       5125: np.uint32, 5126: np.float32}
_NCOMP = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4, "MAT2": 4, "MAT3": 9, "MAT4": 16}
_NORM_DIV = {5120: 127.0, 5121: 255.0, 5122: 32767.0, 5123: 65535.0}


# --------------------------------------------------------------------------- #
# reading
# --------------------------------------------------------------------------- #
class GLB:
    def __init__(self, path: str):
        with open(path, "rb") as f:
            data = f.read()
        magic, version, _ = struct.unpack("<III", data[:12])
        if magic != 0x46546C67 or version != 2:
            raise ValueError("not a glTF 2.0 binary (.glb) file")
        off, self.json, self.bin = 12, None, b""
        while off < len(data):
            clen, ctype = struct.unpack("<II", data[off:off + 8])
            off += 8
            chunk = data[off:off + clen]
            if ctype == 0x4E4F534A:
                self.json = json.loads(chunk)
            elif ctype == 0x004E4942:
                self.bin = chunk
            off += clen

    # -- raw buffer helpers ------------------------------------------------- #
    def view_bytes(self, bv_idx: int) -> bytes:
        bv = self.json["bufferViews"][bv_idx]
        o = bv.get("byteOffset", 0)
        return self.bin[o:o + bv["byteLength"]]

    def accessor(self, idx: int) -> np.ndarray:
        """Return accessor `idx` as a (count, ncomp) array (or (count,) for scalars).
        Normalized integer types are returned as float32 in [0,1] / [-1,1]."""
        acc = self.json["accessors"][idx]
        dt = np.dtype(_CT[acc["componentType"]])
        n = _NCOMP[acc["type"]]
        count = acc["count"]
        if "bufferView" in acc:
            bv = self.json["bufferViews"][acc["bufferView"]]
            base = bv.get("byteOffset", 0) + acc.get("byteOffset", 0)
            stride = bv.get("byteStride", 0) or dt.itemsize * n
            if stride == dt.itemsize * n:
                arr = np.frombuffer(self.bin, dtype=dt, count=count * n, offset=base).reshape(count, n)
            else:
                raw = np.frombuffer(self.bin, dtype=np.uint8, count=(count - 1) * stride + dt.itemsize * n, offset=base)
                arr = np.lib.stride_tricks.as_strided(raw, shape=(count, dt.itemsize * n), strides=(stride, 1))
                arr = np.ascontiguousarray(arr).view(dt).reshape(count, n)
        else:
            arr = np.zeros((count, n), dtype=dt)
        if acc.get("normalized") and acc["componentType"] in _NORM_DIV:
            arr = np.maximum(arr.astype(np.float32) / _NORM_DIV[acc["componentType"]], -1.0)
        return arr[:, 0] if n == 1 else arr.copy()


def _trs_matrix(node: dict) -> np.ndarray:
    if "matrix" in node:
        return np.array(node["matrix"], dtype=np.float64).reshape(4, 4).T
    from .mathutil import compose
    return compose(node.get("translation", (0, 0, 0)),
                   node.get("rotation", (0, 0, 0, 1)),
                   node.get("scale", (1, 1, 1)))


@dataclass
class Primitive:
    name: str
    positions: np.ndarray            # (V,3) float32, world space
    indices: np.ndarray              # (T,3) uint32
    normals: np.ndarray | None = None
    uv0: np.ndarray | None = None
    joints: np.ndarray | None = None   # (V,4) original skin (if any)
    weights: np.ndarray | None = None
    material: int | None = None
    extra_attrs: dict = field(default_factory=dict)


def load_primitives(glb: GLB) -> list[Primitive]:
    """All triangle primitives, with node world transforms baked into the vertices."""
    j = glb.json
    nodes = j["nodes"]
    parent = {}
    for i, n in enumerate(nodes):
        for c in n.get("children", []):
            parent[c] = i

    def world(i):
        m = _trs_matrix(nodes[i])
        while i in parent:
            i = parent[i]
            m = _trs_matrix(nodes[i]) @ m
        return m

    out = []
    for ni, n in enumerate(nodes):
        if "mesh" not in n:
            continue
        mesh = j["meshes"][n["mesh"]]
        skinned = "skin" in n
        # skinned meshes live in bind space already; node transform is ignored by the spec
        W = np.eye(4) if skinned else world(ni)
        for pi, prim in enumerate(mesh["primitives"]):
            if prim.get("mode", 4) != 4:
                continue
            a = prim["attributes"]
            pos = glb.accessor(a["POSITION"]).astype(np.float64)
            pos = (pos @ W[:3, :3].T + W[:3, 3]).astype(np.float32)
            idx = glb.accessor(prim["indices"]).astype(np.uint32) if "indices" in prim \
                else np.arange(len(pos), dtype=np.uint32)
            p = Primitive(name=f"{mesh.get('name', 'mesh')}_{pi}", positions=pos,
                          indices=idx.reshape(-1, 3), material=prim.get("material"))
            if "NORMAL" in a:
                nrm = glb.accessor(a["NORMAL"]).astype(np.float64) @ W[:3, :3].T
                p.normals = nrm.astype(np.float32)
            if "TEXCOORD_0" in a:
                p.uv0 = glb.accessor(a["TEXCOORD_0"]).astype(np.float32)
            for k in ("COLOR_0", "TEXCOORD_1", "TANGENT"):
                if k in a:
                    p.extra_attrs[k] = glb.accessor(a[k])
            if "JOINTS_0" in a and "WEIGHTS_0" in a:
                p.joints = glb.accessor(a["JOINTS_0"]).astype(np.int64)
                p.weights = glb.accessor(a["WEIGHTS_0"]).astype(np.float32)
            out.append(p)
    return out


def load_skin(glb: GLB, skin_idx: int = 0):
    """Return (joint_names, parent_index, world_rest_matrices) for a skin.
    World rest matrices come from inverse(inverseBindMatrices) -> the real bind pose."""
    j = glb.json
    skin = j["skins"][skin_idx]
    joints = skin["joints"]
    names = [j["nodes"][i].get("name", f"joint{i}") for i in joints]
    pos = {n: k for k, n in enumerate(joints)}
    par = np.full(len(joints), -1, dtype=np.int64)
    for k, ni in enumerate(joints):
        for c in j["nodes"][ni].get("children", []):
            if c in pos:
                par[pos[c]] = k
    ibm = glb.accessor(skin["inverseBindMatrices"]).reshape(-1, 4, 4).transpose(0, 2, 1).astype(np.float64)
    world = np.linalg.inv(ibm)
    return names, par, world


def load_animations(glb: GLB):
    """Return list of dicts: {name, channels:[(node_name, path, times, values)]}"""
    j = glb.json
    res = []
    for anim in j.get("animations", []):
        ch = []
        for c in anim["channels"]:
            s = anim["samplers"][c["sampler"]]
            tgt = c["target"]
            if "node" not in tgt:
                continue
            ch.append((j["nodes"][tgt["node"]].get("name"), tgt["path"],
                       glb.accessor(s["input"]).astype(np.float32),
                       glb.accessor(s["output"]).astype(np.float32)))
        res.append({"name": anim.get("name", "anim"), "channels": ch})
    return res


# --------------------------------------------------------------------------- #
# writing
# --------------------------------------------------------------------------- #
class Builder:
    """Tiny glTF builder: add arrays -> accessors, assemble a .glb."""

    def __init__(self):
        self.bin = bytearray()
        self.bufferViews: list[dict] = []
        self.accessors: list[dict] = []

    def _align(self):
        while len(self.bin) % 4:
            self.bin.append(0)

    def add_bytes(self, data: bytes, target: int | None = None) -> int:
        self._align()
        bv = {"buffer": 0, "byteOffset": len(self.bin), "byteLength": len(data)}
        if target:
            bv["target"] = target
        self.bin += data
        self.bufferViews.append(bv)
        return len(self.bufferViews) - 1

    def add_accessor(self, arr: np.ndarray, gltf_type: str, comp: int,
                     target: int | None = None, minmax: bool = False) -> int:
        arr = np.ascontiguousarray(arr, dtype=_CT[comp])
        bv = self.add_bytes(arr.tobytes(), target)
        acc = {"bufferView": bv, "componentType": comp, "count": int(arr.shape[0]), "type": gltf_type}
        if minmax:
            a2 = arr.reshape(arr.shape[0], -1).astype(np.float64)
            acc["min"] = a2.min(0).tolist()
            acc["max"] = a2.max(0).tolist()
        self.accessors.append(acc)
        return len(self.accessors) - 1

    def write(self, path: str, gltf: dict):
        gltf = dict(gltf)
        gltf["bufferViews"] = self.bufferViews
        gltf["accessors"] = self.accessors
        gltf["buffers"] = [{"byteLength": len(self.bin)}]
        js = json.dumps(gltf, separators=(",", ":")).encode()
        js += b" " * (-len(js) % 4)
        self._align()
        total = 12 + 8 + len(js) + 8 + len(self.bin)
        with open(path, "wb") as f:
            f.write(struct.pack("<III", 0x46546C67, 2, total))
            f.write(struct.pack("<II", len(js), 0x4E4F534A))
            f.write(js)
            f.write(struct.pack("<II", len(self.bin), 0x004E4942))
            f.write(bytes(self.bin))


def copy_materials(src: GLB, builder: Builder) -> dict:
    """Copy materials/textures/images/samplers from src into the builder's glTF fragments.
    Image bytes are re-embedded.  Returns a dict of glTF keys to merge."""
    j = src.json
    out = {}
    for k in ("materials", "textures", "samplers"):
        if k in j:
            out[k] = json.loads(json.dumps(j[k]))
    if "images" in j:
        imgs = []
        for im in j["images"]:
            im = dict(im)
            if "bufferView" in im:
                im["bufferView"] = builder.add_bytes(src.view_bytes(im["bufferView"]))
            imgs.append(im)
        out["images"] = imgs
    for k in ("extensionsUsed", "extensionsRequired"):
        if k in j:
            out[k] = j[k]
    return out
