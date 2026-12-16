"""Deliberately naive, loop-based reference forward passes.

Written straight from the HF modeling equations (rotate_half RoPE, explicit
repeat_kv, per-head loops) so the optimized paths in models.py can be
cross-checked against something structurally different.
"""
from __future__ import annotations

import numpy as np


def _ln(x, w, b, eps):
    mu = x.mean(-1, keepdims=True)
    sd = np.sqrt(((x - mu) ** 2).mean(-1, keepdims=True) + eps)
    y = (x - mu) / sd * w
    return y + b if b is not None else y


def _rms(x, w, eps):
    return x / np.sqrt((x ** 2).mean(-1, keepdims=True) + eps) * w


def _gelu(x):
    return 0.5 * x * (1 + np.tanh(np.sqrt(2 / np.pi) * (x + 0.044715 * x ** 3)))


def _silu(x):
    return x / (1 + np.exp(-x))


def _rotate_half(x):
    h = x.shape[-1] // 2
    return np.concatenate([-x[..., h:], x[..., :h]], -1)


def _softmax(x):
    e = np.exp(x - x.max(-1, keepdims=True))
    return e / e.sum(-1, keepdims=True)


def ref_gpt2(w, cfg, ids):
    """Returns logits for the last position; no cache, full recompute."""
    T = len(ids)
    hd = cfg.head_dim
    x = w["wte"][np.asarray(ids)] + w["wpe"][:T]
    for l in range(cfg.n_layer):
        p = f"h.{l}."
        h = _ln(x, w[p + "ln_1.w"], w[p + "ln_1.b"], cfg.norm_eps)
        qkv = h @ w[p + "attn.qkv.w"].T + w[p + "attn.qkv.b"]
        q, k, v = qkv[:, :cfg.n_embd], qkv[:, cfg.n_embd:2 * cfg.n_embd], qkv[:, 2 * cfg.n_embd:]
        heads = []
        for hh in range(cfg.n_head):
            qs = q[:, hh * hd:(hh + 1) * hd]
            ks = k[:, hh * hd:(hh + 1) * hd]
            vs = v[:, hh * hd:(hh + 1) * hd]
            att = qs @ ks.T / np.sqrt(hd)
            mask = np.triu(np.full((T, T), -np.inf), 1)
            heads.append(_softmax(att + mask) @ vs)
        a = np.concatenate(heads, -1)
        x = x + a @ w[p + "attn.proj.w"].T + w[p + "attn.proj.b"]
        h = _ln(x, w[p + "ln_2.w"], w[p + "ln_2.b"], cfg.norm_eps)
        h = _gelu(h @ w[p + "mlp.fc.w"].T + w[p + "mlp.fc.b"])
        x = x + h @ w[p + "mlp.proj.w"].T + w[p + "mlp.proj.b"]
    x = _ln(x, w["ln_f.w"], w["ln_f.b"], cfg.norm_eps)
    head = w.get("lm_head", w["wte"])
    return (x @ head.T)[-1]


def ref_qwen2(w, cfg, ids):
    T = len(ids)
    hd = cfg.head_dim
    pos = np.arange(T, dtype=np.float32)
    inv = 1.0 / (cfg.rope_theta ** (np.arange(0, hd, 2, dtype=np.float32) / hd))
    freqs = pos[:, None] * inv[None, :]
    emb = np.concatenate([freqs, freqs], -1)
    cos, sin = np.cos(emb), np.sin(emb)

    x = w["wte"][np.asarray(ids)]
    for l in range(cfg.n_layer):
        p = f"h.{l}."
        h = _rms(x, w[p + "ln_1.w"], cfg.norm_eps)
        q = h @ w[p + "attn.q.w"].T + w.get(p + "attn.q.b", 0)      # a llama has no q/k/v biases
        k = h @ w[p + "attn.k.w"].T + w.get(p + "attn.k.b", 0)
        v = h @ w[p + "attn.v.w"].T + w.get(p + "attn.v.b", 0)
        q = q.reshape(T, cfg.n_head, hd).transpose(1, 0, 2)
        k = k.reshape(T, cfg.n_kv_head, hd).transpose(1, 0, 2)
        v = v.reshape(T, cfg.n_kv_head, hd).transpose(1, 0, 2)
        q = q * cos + _rotate_half(q) * sin
        k = k * cos + _rotate_half(k) * sin
        rep = cfg.n_head // cfg.n_kv_head
        heads = []
        for hh in range(cfg.n_head):
            ks, vs = k[hh // rep], v[hh // rep]
            att = q[hh] @ ks.T / np.sqrt(hd)
            att = att + np.triu(np.full((T, T), -np.inf), 1)
            heads.append(_softmax(att) @ vs)
        a = np.concatenate(heads, -1)
        x = x + a @ w[p + "attn.proj.w"].T
        h = _rms(x, w[p + "ln_2.w"], cfg.norm_eps)
        g = _silu(h @ w[p + "mlp.gate.w"].T)
        u = h @ w[p + "mlp.up.w"].T
        x = x + (g * u) @ w[p + "mlp.down.w"].T
    x = _rms(x, w["ln_f.w"], cfg.norm_eps)
    head = w.get("lm_head", w["wte"])
    return (x @ head.T)[-1]
