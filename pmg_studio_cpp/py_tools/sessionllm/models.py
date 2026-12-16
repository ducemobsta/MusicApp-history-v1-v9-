"""Numpy forward passes for GPT-2, Qwen2 and Llama (SmolLM, TinyLlama ...) with an incremental KV cache.

Convention: every 2-D weight is normalized to [out, in]; y = x @ W.T
"""
from __future__ import annotations

from dataclasses import dataclass, field
import numpy as np


@dataclass
class Config:
    arch: str = "gpt2"
    n_layer: int = 12
    n_head: int = 12
    n_kv_head: int = 12
    n_embd: int = 768
    n_ff: int = 3072
    vocab: int = 50257
    ctx: int = 1024
    norm_eps: float = 1e-5
    rope_theta: float = 10000.0
    tie_embeddings: bool = True
    head_dim: int = 0
    # llama.cpp's converter permutes a llama's q/k rows so RoPE turns adjacent pairs (2i, 2i+1); HF files and
    # qwen2 GGUFs keep the half split (i, i + d/2). True for weights in the permuted (GGUF llama) layout.
    rope_interleaved: bool = False

    def __post_init__(self):
        if not self.head_dim:
            self.head_dim = self.n_embd // self.n_head


# ------------------------------------------------------------------- math --
def softmax(x, axis=-1):
    m = np.max(x, axis=axis, keepdims=True)
    e = np.exp(x - m, dtype=np.float32)
    return e / np.sum(e, axis=axis, keepdims=True)


def layer_norm(x, w, b, eps):
    mu = x.mean(-1, keepdims=True)
    xc = x - mu
    var = np.mean(xc * xc, -1, keepdims=True)
    y = xc / np.sqrt(var + eps)
    return y * w + (b if b is not None else 0.0)


def rms_norm(x, w, eps):
    v = np.mean(x * x, -1, keepdims=True)
    return (x / np.sqrt(v + eps)) * w


def gelu(x):
    return 0.5 * x * (1.0 + np.tanh(0.7978845608028654 * (x + 0.044715 * x ** 3)))


def silu(x):
    return x / (1.0 + np.exp(-x, dtype=np.float32))


def linear(x, w, b=None):
    y = x @ w.T
    return y + b if b is not None else y


def rope_tables(head_dim, ctx, theta):
    inv = 1.0 / (theta ** (np.arange(0, head_dim, 2, dtype=np.float32) / head_dim))
    t = np.arange(ctx, dtype=np.float32)[:, None] * inv[None, :]
    return np.cos(t).astype(np.float32), np.sin(t).astype(np.float32)


def apply_rope(x, cos, sin):
    """x: (T, H, D) with D even; NeoX-style half rotation (HF layout)."""
    d = x.shape[-1] // 2
    x1, x2 = x[..., :d], x[..., d:]
    c = cos[:, None, :]
    s = sin[:, None, :]
    return np.concatenate([x1 * c - x2 * s, x1 * s + x2 * c], axis=-1)


def apply_rope_interleaved(x, cos, sin):
    """x: (T, H, D) with D even; adjacent pairs (2i, 2i+1) turn by angle i (llama.cpp's GGUF llama layout)."""
    x1, x2 = x[..., 0::2], x[..., 1::2]
    c = cos[:, None, :]
    s = sin[:, None, :]
    out = np.empty_like(x)
    out[..., 0::2] = x1 * c - x2 * s
    out[..., 1::2] = x1 * s + x2 * c
    return out


# ------------------------------------------------------------------- cache --
class KVCache:
    def __init__(self, cfg: Config, max_len: int):
        self.n = 0
        self.max = max_len
        d = cfg.head_dim
        self.k = [np.zeros((max_len, cfg.n_kv_head, d), np.float32)
                  for _ in range(cfg.n_layer)]
        self.v = [np.zeros((max_len, cfg.n_kv_head, d), np.float32)
                  for _ in range(cfg.n_layer)]

    def append(self, layer, k, v):
        t = k.shape[0]
        self.k[layer][self.n:self.n + t] = k
        self.v[layer][self.n:self.n + t] = v
        return self.k[layer][:self.n + t], self.v[layer][:self.n + t]

    def advance(self, t):
        self.n += t

    def reset(self):
        self.n = 0


def attend(q, k, v, n_past, scale, n_head, n_kv_head):
    """q:(T,Hq,D) k/v:(S,Hkv,D) -> (T,Hq*D). Causal over absolute positions."""
    T, Hq, D = q.shape
    S = k.shape[0]
    if n_kv_head != Hq:
        rep = Hq // n_kv_head
        k = np.repeat(k, rep, axis=1)
        v = np.repeat(v, rep, axis=1)
    q = q.transpose(1, 0, 2)                     # (H,T,D)
    kt = k.transpose(1, 2, 0)                    # (H,D,S)
    att = np.matmul(q, kt) * scale               # (H,T,S)
    if T > 1:
        i = np.arange(T)[:, None] + n_past
        j = np.arange(S)[None, :]
        att = np.where(j <= i, att, -np.inf)
    att = softmax(att, -1)
    out = np.matmul(att, v.transpose(1, 0, 2))   # (H,T,D)
    return out.transpose(1, 0, 2).reshape(T, Hq * D)


# ------------------------------------------------------------------ models --
class BaseModel:
    def __init__(self, cfg: Config, w):
        self.cfg = cfg
        self.w = w                                # name -> np.ndarray (lazy dict)

    def g(self, name, opt=False):
        t = self.w.get(name)
        if t is None and not opt:
            raise KeyError(f"missing weight: {name}")
        return t

    def rows(self, name, idx):
        """Embedding-style row lookup. Uses the weights provider's fast
        row path when it has one (LazyWeights, store="quant"); falls back
        to materializing the full weight and indexing it for any minimal
        duck-typed provider (e.g. test doubles) that only implements get().
        """
        if hasattr(self.w, "rows"):
            return self.w.rows(name, idx)
        return self.g(name)[idx]

    def new_cache(self, max_len=None):
        return KVCache(self.cfg, max_len or self.cfg.ctx)


class GPT2(BaseModel):
    def forward(self, ids, cache: KVCache):
        c = self.cfg
        ids = np.asarray(ids, dtype=np.int64)
        T = ids.shape[0]
        past = cache.n
        x = self.rows("wte", ids) + self.g("wpe")[past:past + T]
        scale = 1.0 / np.sqrt(c.head_dim)
        for l in range(c.n_layer):
            p = f"h.{l}."
            h = layer_norm(x, self.g(p + "ln_1.w"), self.g(p + "ln_1.b"), c.norm_eps)
            qkv = linear(h, self.g(p + "attn.qkv.w"), self.g(p + "attn.qkv.b", True))
            q, k, v = np.split(qkv, 3, axis=-1)
            q = q.reshape(T, c.n_head, c.head_dim)
            k = k.reshape(T, c.n_kv_head, c.head_dim)
            v = v.reshape(T, c.n_kv_head, c.head_dim)
            k, v = cache.append(l, k, v)
            a = attend(q, k, v, past, scale, c.n_head, c.n_kv_head)
            x = x + linear(a, self.g(p + "attn.proj.w"), self.g(p + "attn.proj.b", True))
            h = layer_norm(x, self.g(p + "ln_2.w"), self.g(p + "ln_2.b"), c.norm_eps)
            h = gelu(linear(h, self.g(p + "mlp.fc.w"), self.g(p + "mlp.fc.b", True)))
            x = x + linear(h, self.g(p + "mlp.proj.w"), self.g(p + "mlp.proj.b", True))
        cache.advance(T)
        x = layer_norm(x, self.g("ln_f.w"), self.g("ln_f.b"), c.norm_eps)
        head = self.g("lm_head", True)
        head = self.g("wte") if head is None else head
        return linear(x[-1:], head)[0]


class Qwen2(BaseModel):
    def __init__(self, cfg, w):
        super().__init__(cfg, w)
        self.cos, self.sin = rope_tables(cfg.head_dim, cfg.ctx, cfg.rope_theta)

    def forward(self, ids, cache: KVCache):
        c = self.cfg
        ids = np.asarray(ids, dtype=np.int64)
        T = ids.shape[0]
        past = cache.n
        x = self.rows("wte", ids).astype(np.float32)
        cos = self.cos[past:past + T]
        sin = self.sin[past:past + T]
        rope = apply_rope_interleaved if c.rope_interleaved else apply_rope
        scale = 1.0 / np.sqrt(c.head_dim)
        for l in range(c.n_layer):
            p = f"h.{l}."
            h = rms_norm(x, self.g(p + "ln_1.w"), c.norm_eps)
            q = linear(h, self.g(p + "attn.q.w"), self.g(p + "attn.q.b", True))
            k = linear(h, self.g(p + "attn.k.w"), self.g(p + "attn.k.b", True))
            v = linear(h, self.g(p + "attn.v.w"), self.g(p + "attn.v.b", True))
            q = rope(q.reshape(T, c.n_head, c.head_dim), cos, sin)
            k = rope(k.reshape(T, c.n_kv_head, c.head_dim), cos, sin)
            v = v.reshape(T, c.n_kv_head, c.head_dim)
            k, v = cache.append(l, k, v)
            a = attend(q, k, v, past, scale, c.n_head, c.n_kv_head)
            x = x + linear(a, self.g(p + "attn.proj.w"), self.g(p + "attn.proj.b", True))
            h = rms_norm(x, self.g(p + "ln_2.w"), c.norm_eps)
            gate = silu(linear(h, self.g(p + "mlp.gate.w")))
            up = linear(h, self.g(p + "mlp.up.w"))
            x = x + linear(gate * up, self.g(p + "mlp.down.w"))
        cache.advance(T)
        x = rms_norm(x, self.g("ln_f.w"), c.norm_eps)
        head = self.g("lm_head", True)
        head = self.g("wte") if head is None else head
        return linear(x[-1:], head)[0]


# a llama block is a qwen2 block without the q/k/v biases (they are optional above), RMSNorm, SwiGLU, GQA, RoPE
ARCHS = {"gpt2": GPT2, "qwen2": Qwen2, "llama": Qwen2}
