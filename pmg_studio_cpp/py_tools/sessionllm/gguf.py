"""Pure-numpy GGUF v1/v2/v3 reader with vectorized dequantization.

No torch, no llama.cpp. Tensors are mmap-backed; dequant happens on demand.
"""
from __future__ import annotations

import mmap
import struct
import numpy as np

# ---------------------------------------------------------------- metadata --
GGUF_MAGIC = 0x46554747  # "GGUF"

(UINT8, INT8, UINT16, INT16, UINT32, INT32, FLOAT32, BOOL, STRING, ARRAY,
 UINT64, INT64, FLOAT64) = range(13)

_SCALAR = {
    UINT8: ("<B", 1), INT8: ("<b", 1), UINT16: ("<H", 2), INT16: ("<h", 2),
    UINT32: ("<I", 4), INT32: ("<i", 4), FLOAT32: ("<f", 4), BOOL: ("<?", 1),
    UINT64: ("<Q", 8), INT64: ("<q", 8), FLOAT64: ("<d", 8),
}

# ggml tensor types
F32, F16, Q4_0, Q4_1, _R5, _R6, Q5_0, Q5_1, Q8_0, Q8_1 = range(10)
Q2_K, Q3_K, Q4_K, Q5_K, Q6_K, Q8_K = range(10, 16)
BF16 = 30

# (block byte size, elements per block)
BLOCK = {
    F32: (4, 1), F16: (2, 1), BF16: (2, 1),
    Q4_0: (18, 32), Q4_1: (20, 32), Q5_0: (22, 32), Q5_1: (24, 32),
    Q8_0: (34, 32), Q8_1: (40, 32),
    Q2_K: (84, 256), Q3_K: (110, 256), Q4_K: (144, 256),
    Q5_K: (176, 256), Q6_K: (210, 256), Q8_K: (292, 256),
}
TYPE_NAME = {v: k for k, v in
             dict(F32=F32, F16=F16, BF16=BF16, Q4_0=Q4_0, Q4_1=Q4_1, Q5_0=Q5_0,
                  Q5_1=Q5_1, Q8_0=Q8_0, Q2_K=Q2_K, Q3_K=Q3_K, Q4_K=Q4_K,
                  Q5_K=Q5_K, Q6_K=Q6_K, Q8_K=Q8_K).items()}


class _Reader:
    def __init__(self, buf):
        self.b = buf
        self.o = 0

    def raw(self, n):
        v = self.b[self.o:self.o + n]
        self.o += n
        return v

    def scalar(self, t):
        fmt, n = _SCALAR[t]
        return struct.unpack(fmt, self.raw(n))[0]

    def string(self):
        n = self.scalar(UINT64)
        return self.raw(n).decode("utf-8", "replace")

    def value(self, t):
        if t == STRING:
            return self.string()
        if t == ARRAY:
            et = self.scalar(UINT32)
            n = self.scalar(UINT64)
            if et == STRING:
                return [self.string() for _ in range(n)]
            fmt, sz = _SCALAR[et]
            arr = np.frombuffer(self.raw(n * sz), dtype=np.dtype(fmt[1:]))
            return arr.tolist()
        return self.scalar(t)


# ------------------------------------------------------------- dequantizers --
def _f16(x):
    return x.view(np.float16).astype(np.float32)


def _deq_q4_0(blk, n):
    d = _f16(blk[:, :2].copy())
    qs = blk[:, 2:]
    lo = (qs & 0x0F).astype(np.int8) - 8
    hi = (qs >> 4).astype(np.int8) - 8
    out = np.concatenate([lo, hi], axis=1).astype(np.float32)
    return out * d


def _deq_q4_1(blk, n):
    d = _f16(blk[:, :2].copy())
    m = _f16(blk[:, 2:4].copy())
    qs = blk[:, 4:]
    lo = (qs & 0x0F).astype(np.float32)
    hi = (qs >> 4).astype(np.float32)
    return np.concatenate([lo, hi], axis=1) * d + m


def _deq_q5_0(blk, n):
    d = _f16(blk[:, :2].copy())
    qh = blk[:, 2:6].copy().view(np.uint32).reshape(-1, 1)
    qs = blk[:, 6:]
    idx = np.arange(16, dtype=np.uint32)
    hlo = ((qh >> idx) & 1).astype(np.int8) << 4
    hhi = ((qh >> (idx + 16)) & 1).astype(np.int8) << 4
    lo = ((qs & 0x0F).astype(np.int8) | hlo).astype(np.int16) - 16
    hi = ((qs >> 4).astype(np.int8) | hhi).astype(np.int16) - 16
    return np.concatenate([lo, hi], axis=1).astype(np.float32) * d


def _deq_q5_1(blk, n):
    d = _f16(blk[:, :2].copy())
    m = _f16(blk[:, 2:4].copy())
    qh = blk[:, 4:8].copy().view(np.uint32).reshape(-1, 1)
    qs = blk[:, 8:]
    idx = np.arange(16, dtype=np.uint32)
    hlo = ((qh >> idx) & 1).astype(np.uint8) << 4
    hhi = ((qh >> (idx + 16)) & 1).astype(np.uint8) << 4
    lo = ((qs & 0x0F) | hlo).astype(np.float32)
    hi = ((qs >> 4) | hhi).astype(np.float32)
    return np.concatenate([lo, hi], axis=1) * d + m


def _deq_q8_0(blk, n):
    d = _f16(blk[:, :2].copy())
    qs = blk[:, 2:].view(np.int8).astype(np.float32)
    return qs * d


def _k_scales_6bit(sc):
    """Unpack the 12-byte 6-bit scale/min block used by Q4_K and Q5_K."""
    d = sc[:, :4] & 63                                   # scales 0..3
    m = sc[:, 4:8] & 63                                  # mins   0..3
    d2 = (sc[:, 8:12] & 15) | ((sc[:, 0:4] >> 6) << 4)   # scales 4..7
    m2 = (sc[:, 8:12] >> 4) | ((sc[:, 4:8] >> 6) << 4)   # mins   4..7
    scales = np.concatenate([d, d2], axis=1).astype(np.float32)
    mins = np.concatenate([m, m2], axis=1).astype(np.float32)
    return scales, mins


def _deq_q4_k(blk, n):
    nb = blk.shape[0]
    d = _f16(blk[:, :2].copy())
    dmin = _f16(blk[:, 2:4].copy())
    scales, mins = _k_scales_6bit(blk[:, 4:16])
    qs = blk[:, 16:]                                     # 128 bytes
    lo = (qs & 0x0F).astype(np.float32).reshape(nb, 4, 32)
    hi = (qs >> 4).astype(np.float32).reshape(nb, 4, 32)
    q = np.empty((nb, 8, 32), dtype=np.float32)
    q[:, 0::2] = lo
    q[:, 1::2] = hi
    sc = (d * scales).reshape(nb, 8, 1)
    mn = (dmin * mins).reshape(nb, 8, 1)
    return (q * sc - mn).reshape(nb, 256)


def _deq_q5_k(blk, n):
    nb = blk.shape[0]
    d = _f16(blk[:, :2].copy())
    dmin = _f16(blk[:, 2:4].copy())
    scales, mins = _k_scales_6bit(blk[:, 4:16])
    qh = blk[:, 16:48]                                   # 32 bytes
    qs = blk[:, 48:]                                     # 128 bytes
    lo = (qs & 0x0F).reshape(nb, 4, 32)
    hi = (qs >> 4).reshape(nb, 4, 32)
    q = np.empty((nb, 8, 32), dtype=np.uint8)
    q[:, 0::2] = lo
    q[:, 1::2] = hi
    bits = np.arange(8, dtype=np.uint8).reshape(1, 8, 1)
    q = q | (((qh.reshape(nb, 1, 32) >> bits) & 1) << 4)
    sc = (d * scales).reshape(nb, 8, 1)
    mn = (dmin * mins).reshape(nb, 8, 1)
    return (q.astype(np.float32) * sc - mn).reshape(nb, 256)


def _deq_q6_k(blk, n):
    """llama.cpp layout: per 128 values -> 64 ql, 32 qh, 8 scales."""
    nb = blk.shape[0]
    ql = blk[:, :128].reshape(nb, 2, 64)
    qh = blk[:, 128:192].reshape(nb, 2, 32)
    sc = blk[:, 192:208].view(np.int8).astype(np.float32).reshape(nb, 2, 8)
    d = _f16(blk[:, 208:210].copy()).reshape(nb, 1, 1)
    out = np.empty((nb, 2, 128), dtype=np.float32)
    for h in range(2):
        l0 = ql[:, h, :32].astype(np.int16)
        l32 = ql[:, h, 32:].astype(np.int16)
        hm = qh[:, h].astype(np.int16)
        q1 = (l0 & 0x0F) | (((hm >> 0) & 3) << 4)
        q2 = (l32 & 0x0F) | (((hm >> 2) & 3) << 4)
        q3 = (l0 >> 4) | (((hm >> 4) & 3) << 4)
        q4 = (l32 >> 4) | (((hm >> 6) & 3) << 4)
        # scale index: is = l // 16, groups use sc[is+0], sc[is+2], sc[is+4], sc[is+6]
        s = sc[:, h]                                   # (nb, 8)
        def scaled(q, base):
            w = np.repeat(s[:, base:base + 2], 16, axis=1)   # (nb, 32)
            return (q.astype(np.float32) - 32.0) * w
        out[:, h, 0:32] = scaled(q1, 0)
        out[:, h, 32:64] = scaled(q2, 2)
        out[:, h, 64:96] = scaled(q3, 4)
        out[:, h, 96:128] = scaled(q4, 6)
    return (out * d).reshape(nb, 256)


def _deq_q2_k(blk, n):
    nb = blk.shape[0]
    sc = blk[:, :16]
    qs = blk[:, 16:80]
    d = _f16(blk[:, 80:82].copy())
    dmin = _f16(blk[:, 82:84].copy())
    scales = (sc & 0x0F).astype(np.float32)
    mins = (sc >> 4).astype(np.float32)
    q = np.empty((nb, 16, 16), dtype=np.uint8)
    qs = qs.reshape(nb, 2, 32)
    for j in range(4):
        part = ((qs >> (2 * j)) & 3)          # (nb,2,32)
        q[:, j * 2 + 0] = part[:, 0][:, :16] if False else part[:, 0, :16]
        q[:, j * 2 + 1] = part[:, 0, 16:]
        q[:, 8 + j * 2 + 0] = part[:, 1, :16]
        q[:, 8 + j * 2 + 1] = part[:, 1, 16:]
    out = (q.astype(np.float32) * (d * scales).reshape(nb, 16, 1)
           - (dmin * mins).reshape(nb, 16, 1))
    return out.reshape(nb, 256)


DEQUANT = {
    Q4_0: _deq_q4_0, Q4_1: _deq_q4_1, Q5_0: _deq_q5_0, Q5_1: _deq_q5_1,
    Q8_0: _deq_q8_0, Q2_K: _deq_q2_k, Q4_K: _deq_q4_k,
    Q5_K: _deq_q5_k, Q6_K: _deq_q6_k,
}


def dequantize(raw: np.ndarray, ttype: int, count: int) -> np.ndarray:
    """raw: uint8 buffer of one tensor. Returns float32 array of `count` items."""
    if ttype == F32:
        return raw.view(np.float32)[:count].astype(np.float32, copy=False)
    if ttype == F16:
        return raw.view(np.float16)[:count].astype(np.float32)
    if ttype == BF16:
        u = raw.view(np.uint16)[:count].astype(np.uint32) << 16
        return u.view(np.float32)
    if ttype not in DEQUANT:
        raise NotImplementedError(f"ggml type {ttype} not supported")
    bsz, bel = BLOCK[ttype]
    nb = (count + bel - 1) // bel
    blk = raw[:nb * bsz].reshape(nb, bsz)
    return DEQUANT[ttype](blk, count).reshape(-1)[:count]


# ------------------------------------------------------------------- model --
class GGUFTensor:
    __slots__ = ("name", "shape", "ttype", "offset", "nbytes", "_mm", "_base")

    def __init__(self, name, shape, ttype, offset, mm, base):
        self.name = name
        self.shape = shape
        self.ttype = ttype
        self.offset = offset
        self._mm = mm
        self._base = base
        n = int(np.prod(shape)) if shape else 0
        bsz, bel = BLOCK[ttype]
        self.nbytes = (n // bel) * bsz if bel > 1 else n * bsz

    @property
    def count(self):
        return int(np.prod(self.shape))

    def raw(self):
        s = self._base + self.offset
        return np.frombuffer(self._mm, dtype=np.uint8, count=self.nbytes, offset=s)

    def array(self) -> np.ndarray:
        """Dequantized float32 tensor in numpy (row-major) shape."""
        return dequantize(self.raw(), self.ttype, self.count).reshape(self.shape)

    def row_stride_bytes(self):
        """Bytes per row for a 2-D tensor, if rows fall on exact block
        boundaries (true whenever cols is a multiple of the type's block
        element count -- always true for real model hidden/vocab dims
        against every supported block size: 32 or 256). Returns None for
        1-D tensors or un-blocked types (F32/F16/BF16 don't need this path
        at all) or in the rare case the row width doesn't divide evenly.
        """
        if len(self.shape) != 2 or self.ttype not in BLOCK:
            return None
        bsz, bel = BLOCK[self.ttype]
        cols = self.shape[1]
        if cols % bel != 0:
            return None
        return (cols // bel) * bsz

    def rows(self, idx) -> np.ndarray:
        """Dequantize only the given row indices of a 2-D tensor, reading
        just those bytes from the mmap. Falls back to a full dequant+index
        (still correct, just not memory/time-optimal) when the type can't
        be sliced this way.
        """
        stride = self.row_stride_bytes()
        if stride is None:
            return self.array()[idx]
        cols = self.shape[1]
        full = self.raw()
        out = np.empty((len(idx), cols), dtype=np.float32)
        for j, i in enumerate(idx):
            s = int(i) * stride
            out[j] = dequantize(full[s:s + stride], self.ttype, cols)
        return out

    def __repr__(self):
        return (f"<GGUFTensor {self.name} {self.shape} "
                f"{TYPE_NAME.get(self.ttype, self.ttype)}>")


class GGUFFile:
    def __init__(self, path):
        self.path = str(path)
        self.fh = open(self.path, "rb")
        self.mm = mmap.mmap(self.fh.fileno(), 0, access=mmap.ACCESS_READ)
        r = _Reader(self.mm)
        magic = r.scalar(UINT32)
        if magic != GGUF_MAGIC:
            raise ValueError("not a GGUF file")
        self.version = r.scalar(UINT32)
        cnt_t = UINT64 if self.version >= 2 else UINT32
        n_tensors = r.scalar(cnt_t)
        n_kv = r.scalar(cnt_t)

        self.meta = {}
        for _ in range(n_kv):
            k = r.string()
            t = r.scalar(UINT32)
            self.meta[k] = r.value(t)

        infos = []
        for _ in range(n_tensors):
            name = r.string()
            nd = r.scalar(UINT32)
            dims = [r.scalar(cnt_t) for _ in range(nd)]
            ttype = r.scalar(UINT32)
            off = r.scalar(UINT64)
            infos.append((name, tuple(reversed(dims)), ttype, off))

        align = int(self.meta.get("general.alignment", 32))
        base = (r.o + align - 1) // align * align
        self.tensors = {n: GGUFTensor(n, s, t, o, self.mm, base)
                        for n, s, t, o in infos}

    # convenience -----------------------------------------------------------
    def get(self, key, default=None):
        return self.meta.get(key, default)

    def arch(self):
        return self.meta.get("general.architecture", "unknown")

    def close(self):
        try:
            self.mm.close()
        finally:
            self.fh.close()

    def __repr__(self):
        return (f"<GGUFFile {self.arch()} v{self.version} "
                f"{len(self.tensors)} tensors>")
