"""Pure-numpy safetensors reader (mmap, zero-copy for f32/f16)."""
from __future__ import annotations

import json
import mmap
import pathlib
import struct
import numpy as np

DTYPES = {
    "F64": np.float64, "F32": np.float32, "F16": np.float16,
    "I64": np.int64, "I32": np.int32, "I16": np.int16, "I8": np.int8,
    "U8": np.uint8, "BOOL": np.bool_,
}


class SafeTensor:
    __slots__ = ("name", "dtype", "shape", "_mm", "_start", "_end")

    def __init__(self, name, info, mm, base):
        self.name = name
        self.dtype = info["dtype"]
        self.shape = tuple(info["shape"])
        self._mm = mm
        self._start = base + info["data_offsets"][0]
        self._end = base + info["data_offsets"][1]

    def array(self) -> np.ndarray:
        n = self._end - self._start
        raw = np.frombuffer(self._mm, dtype=np.uint8, count=n, offset=self._start)
        if self.dtype == "BF16":
            u = raw.view(np.uint16).astype(np.uint32) << 16
            return u.view(np.float32).reshape(self.shape)
        dt = DTYPES.get(self.dtype)
        if dt is None:
            raise NotImplementedError(f"safetensors dtype {self.dtype}")
        a = raw.view(dt).reshape(self.shape)
        return a.astype(np.float32) if dt in (np.float16, np.float64) else a

    def __repr__(self):
        return f"<SafeTensor {self.name} {self.shape} {self.dtype}>"


class SafeTensorsFile:
    """Single .safetensors file, or a sharded directory via index json."""

    def __init__(self, path):
        self.path = pathlib.Path(path)
        self.tensors = {}
        self.meta = {}
        self._handles = []
        files = self._resolve(self.path)
        for f in files:
            self._load_one(f)

    @staticmethod
    def _resolve(path):
        if path.is_file():
            return [path]
        idx = path / "model.safetensors.index.json"
        if idx.exists():
            m = json.loads(idx.read_text())
            names = sorted(set(m["weight_map"].values()))
            return [path / n for n in names]
        files = sorted(path.glob("*.safetensors"))
        if not files:
            raise FileNotFoundError(f"no safetensors under {path}")
        return files

    def _load_one(self, f):
        fh = open(f, "rb")
        mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
        self._handles.append((fh, mm))
        hlen = struct.unpack("<Q", mm[:8])[0]
        header = json.loads(mm[8:8 + hlen].decode("utf-8"))
        base = 8 + hlen
        for name, info in header.items():
            if name == "__metadata__":
                self.meta.update(info)
                continue
            self.tensors[name] = SafeTensor(name, info, mm, base)

    def close(self):
        for fh, mm in self._handles:
            mm.close()
            fh.close()

    def __repr__(self):
        return f"<SafeTensorsFile {len(self.tensors)} tensors>"


def load_config(path):
    """HF config.json next to the weights (dir or file's parent)."""
    p = pathlib.Path(path)
    p = p if p.is_dir() else p.parent
    cfg = p / "config.json"
    return json.loads(cfg.read_text()) if cfg.exists() else {}
