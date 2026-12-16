"""Write tiny synthetic GPT-2 / Qwen2 models as safetensors or GGUF.

Used for self-tests in an offline sandbox (no HF downloads). Also provides
llama.cpp-layout quantizers so the GGUF path is exercised end to end.
"""
from __future__ import annotations

import json
import pathlib
import struct
import numpy as np

from . import gguf as G


# ------------------------------------------------------------ quantization --
def quant_q8_0(x):
    x = x.reshape(-1, 32).astype(np.float32)
    amax = np.max(np.abs(x), axis=1, keepdims=True)
    d = amax / 127.0
    q = np.rint(x / np.where(d == 0, 1, d)).clip(-127, 127).astype(np.int8)
    out = np.empty((x.shape[0], 34), dtype=np.uint8)
    out[:, :2] = d.astype(np.float16).view(np.uint8).reshape(-1, 2)
    out[:, 2:] = q.view(np.uint8)
    return out.reshape(-1)


def quant_q4_0(x):
    x = x.reshape(-1, 32).astype(np.float32)
    amax_i = np.argmax(np.abs(x), axis=1)
    amax = x[np.arange(x.shape[0]), amax_i]
    d = amax / -8.0
    inv = np.where(d == 0, 0, 1.0 / np.where(d == 0, 1, d))
    q = np.rint(x * inv[:, None] + 8.0).clip(0, 15).astype(np.uint8)
    out = np.empty((x.shape[0], 18), dtype=np.uint8)
    out[:, :2] = d.astype(np.float16).view(np.uint8).reshape(-1, 2)
    out[:, 2:] = q[:, :16] | (q[:, 16:] << 4)
    return out.reshape(-1)


def quant_q4_k(x):
    """Simple (non-optimal) Q4_K: per 32-value sub-block min/max, 6-bit scales."""
    x = x.reshape(-1, 256).astype(np.float32)
    nb = x.shape[0]
    sub = x.reshape(nb, 8, 32)
    mn = sub.min(axis=2)
    mx = sub.max(axis=2)
    scale = (mx - mn) / 15.0
    d = scale.max(axis=1, keepdims=True) / 63.0
    dmin = (-mn).max(axis=1, keepdims=True) / 63.0
    d = np.where(d == 0, 1e-8, d)
    dmin = np.where(dmin == 0, 1e-8, dmin)
    ls = np.rint(scale / d).clip(0, 63).astype(np.uint8)
    lm = np.rint(-mn / dmin).clip(0, 63).astype(np.uint8)
    rs = (ls.astype(np.float32) * d)[:, :, None]
    rm = (lm.astype(np.float32) * dmin)[:, :, None]
    q = np.rint((sub + rm) / np.where(rs == 0, 1, rs)).clip(0, 15).astype(np.uint8)

    out = np.zeros((nb, 144), dtype=np.uint8)
    out[:, :2] = d.astype(np.float16).view(np.uint8).reshape(-1, 2)
    out[:, 2:4] = dmin.astype(np.float16).view(np.uint8).reshape(-1, 2)
    sc = np.zeros((nb, 12), dtype=np.uint8)
    sc[:, 0:4] = ls[:, 0:4] & 63
    sc[:, 4:8] = lm[:, 0:4] & 63
    sc[:, 8:12] = (ls[:, 4:8] & 15) | ((lm[:, 4:8] & 15) << 4)
    sc[:, 0:4] |= ((ls[:, 4:8] >> 4) & 3) << 6
    sc[:, 4:8] |= ((lm[:, 4:8] >> 4) & 3) << 6
    out[:, 4:16] = sc
    lo = q[:, 0::2]                      # sub-blocks 0,2,4,6 -> low nibbles
    hi = q[:, 1::2]
    out[:, 16:] = (lo | (hi << 4)).reshape(nb, 128)
    return out.reshape(-1)


def quant_q6_k(x):
    x = x.reshape(-1, 256).astype(np.float32)
    nb = x.shape[0]
    sub = x.reshape(nb, 16, 16)
    amax_i = np.argmax(np.abs(sub), axis=2)
    amax = np.take_along_axis(sub, amax_i[:, :, None], axis=2)[:, :, 0]
    scale = amax / -32.0
    d = np.max(np.abs(scale), axis=1, keepdims=True) / 127.0
    d = np.where(d == 0, 1e-8, d)
    sc = np.rint(scale / d).clip(-128, 127).astype(np.int8)
    rs = (sc.astype(np.float32) * d)[:, :, None]
    q = np.rint(sub / np.where(rs == 0, 1, rs)).astype(np.int32) + 32
    q = q.clip(0, 63).astype(np.uint8).reshape(nb, 2, 8, 16).reshape(nb, 2, 128)

    out = np.zeros((nb, 210), dtype=np.uint8)
    ql = np.zeros((nb, 2, 64), dtype=np.uint8)
    qh = np.zeros((nb, 2, 32), dtype=np.uint8)
    for h in range(2):
        g = q[:, h].reshape(nb, 4, 32)
        q1, q2, q3, q4 = g[:, 0], g[:, 1], g[:, 2], g[:, 3]
        ql[:, h, :32] = (q1 & 0x0F) | ((q3 & 0x0F) << 4)
        ql[:, h, 32:] = (q2 & 0x0F) | ((q4 & 0x0F) << 4)
        qh[:, h] = ((q1 >> 4) & 3) | (((q2 >> 4) & 3) << 2) \
            | (((q3 >> 4) & 3) << 4) | (((q4 >> 4) & 3) << 6)
    out[:, :128] = ql.reshape(nb, 128)
    out[:, 128:192] = qh.reshape(nb, 64)
    out[:, 192:208] = sc.view(np.uint8)
    out[:, 208:210] = d.astype(np.float16).view(np.uint8).reshape(-1, 2)
    return out.reshape(-1)


QUANT = {"F32": None, "F16": None, "Q8_0": quant_q8_0, "Q4_0": quant_q4_0,
         "Q4_K": quant_q4_k, "Q6_K": quant_q6_k}
QTYPE = {"F32": G.F32, "F16": G.F16, "Q8_0": G.Q8_0, "Q4_0": G.Q4_0,
         "Q4_K": G.Q4_K, "Q6_K": G.Q6_K}


def pack_tensor(a: np.ndarray, qname: str):
    if qname == "F32":
        return a.astype(np.float32).reshape(-1).view(np.uint8)
    if qname == "F16":
        return a.astype(np.float16).reshape(-1).view(np.uint8)
    n = a.size
    bel = G.BLOCK[QTYPE[qname]][1]
    if n % bel:
        return a.astype(np.float32).reshape(-1).view(np.uint8), "F32"
    return QUANT[qname](a)


# ------------------------------------------------------------- gguf writer --
def _gs(s):
    b = s.encode("utf-8")
    return struct.pack("<Q", len(b)) + b


def _kv(key, t, val, buf):
    buf += _gs(key)
    buf += struct.pack("<I", t)
    if t == G.STRING:
        buf += _gs(val)
    elif t == G.ARRAY:
        et, items = val
        buf += struct.pack("<I", et) + struct.pack("<Q", len(items))
        if et == G.STRING:
            for s in items:
                buf += _gs(s)
        else:
            fmt, _ = G._SCALAR[et]
            for x in items:
                buf += struct.pack(fmt, x)
    else:
        fmt, _ = G._SCALAR[t]
        buf += struct.pack(fmt, val)
    return buf


def write_gguf(path, meta, tensors, quant="F32", align=32):
    """meta: {key: (type, value)}, tensors: {name: ndarray}"""
    body = bytearray()
    infos = []
    for name, arr in tensors.items():
        qn = quant if (arr.ndim == 2 and arr.size % 256 == 0) else "F32"
        packed = pack_tensor(arr, qn)
        if isinstance(packed, tuple):
            packed, qn = packed
        while len(body) % align:
            body += b"\x00"
        infos.append((name, arr.shape, QTYPE[qn], len(body)))
        body += packed.tobytes()

    head = bytearray()
    head += struct.pack("<I", G.GGUF_MAGIC) + struct.pack("<I", 3)
    head += struct.pack("<Q", len(tensors)) + struct.pack("<Q", len(meta))
    for k, (t, v) in meta.items():
        head = _kv(k, t, v, head)
    for name, shape, tt, off in infos:
        head += _gs(name)
        dims = list(reversed(shape))
        head += struct.pack("<I", len(dims))
        for d in dims:
            head += struct.pack("<Q", int(d))
        head += struct.pack("<I", tt) + struct.pack("<Q", off)
    while len(head) % align:
        head += b"\x00"
    pathlib.Path(path).write_bytes(bytes(head) + bytes(body))
    return path


# ------------------------------------------------------- synthetic weights --
def tiny_gpt2(vocab=256, n_layer=2, n_head=4, n_embd=64, ctx=128, seed=0):
    r = np.random.default_rng(seed)
    s = lambda *sh: (r.standard_normal(sh) * 0.02).astype(np.float32)  # noqa: E731
    w = {"wte": s(vocab, n_embd), "wpe": s(ctx, n_embd),
         "ln_f.w": np.ones(n_embd, np.float32), "ln_f.b": np.zeros(n_embd, np.float32)}
    for l in range(n_layer):
        p = f"h.{l}."
        w[p + "ln_1.w"] = np.ones(n_embd, np.float32)
        w[p + "ln_1.b"] = np.zeros(n_embd, np.float32)
        w[p + "ln_2.w"] = np.ones(n_embd, np.float32)
        w[p + "ln_2.b"] = np.zeros(n_embd, np.float32)
        w[p + "attn.qkv.w"] = s(3 * n_embd, n_embd)
        w[p + "attn.qkv.b"] = np.zeros(3 * n_embd, np.float32)
        w[p + "attn.proj.w"] = s(n_embd, n_embd)
        w[p + "attn.proj.b"] = np.zeros(n_embd, np.float32)
        w[p + "mlp.fc.w"] = s(4 * n_embd, n_embd)
        w[p + "mlp.fc.b"] = np.zeros(4 * n_embd, np.float32)
        w[p + "mlp.proj.w"] = s(n_embd, 4 * n_embd)
        w[p + "mlp.proj.b"] = np.zeros(n_embd, np.float32)
    cfg = dict(model_type="gpt2", n_layer=n_layer, n_head=n_head, n_embd=n_embd,
               vocab_size=vocab, n_positions=ctx, layer_norm_epsilon=1e-5)
    return w, cfg


def tiny_qwen2(vocab=256, n_layer=2, n_head=4, n_kv_head=2, n_embd=64, n_ff=128,
               ctx=128, seed=0):
    r = np.random.default_rng(seed)
    s = lambda *sh: (r.standard_normal(sh) * 0.02).astype(np.float32)  # noqa: E731
    hd = n_embd // n_head
    w = {"wte": s(vocab, n_embd), "ln_f.w": np.ones(n_embd, np.float32)}
    for l in range(n_layer):
        p = f"h.{l}."
        w[p + "ln_1.w"] = np.ones(n_embd, np.float32)
        w[p + "ln_2.w"] = np.ones(n_embd, np.float32)
        w[p + "attn.q.w"] = s(n_head * hd, n_embd)
        w[p + "attn.q.b"] = np.zeros(n_head * hd, np.float32)
        w[p + "attn.k.w"] = s(n_kv_head * hd, n_embd)
        w[p + "attn.k.b"] = np.zeros(n_kv_head * hd, np.float32)
        w[p + "attn.v.w"] = s(n_kv_head * hd, n_embd)
        w[p + "attn.v.b"] = np.zeros(n_kv_head * hd, np.float32)
        w[p + "attn.proj.w"] = s(n_embd, n_head * hd)
        w[p + "mlp.gate.w"] = s(n_ff, n_embd)
        w[p + "mlp.up.w"] = s(n_ff, n_embd)
        w[p + "mlp.down.w"] = s(n_embd, n_ff)
    cfg = dict(model_type="qwen2", num_hidden_layers=n_layer,
               num_attention_heads=n_head, num_key_value_heads=n_kv_head,
               hidden_size=n_embd, intermediate_size=n_ff, vocab_size=vocab,
               max_position_embeddings=ctx, rms_norm_eps=1e-6,
               rope_theta=10000.0, tie_word_embeddings=True)
    return w, cfg


def tiny_llama(vocab=256, n_layer=2, n_head=4, n_kv_head=2, n_embd=64, n_ff=128, ctx=128, seed=0):
    """A llama (SmolLM's shape): a qwen2 block with no q/k/v biases, in HF layout (the GGUF writer permutes q/k
    the way llama.cpp's converter does)."""
    w, cfg = tiny_qwen2(vocab=vocab, n_layer=n_layer, n_head=n_head, n_kv_head=n_kv_head, n_embd=n_embd,
                        n_ff=n_ff, ctx=ctx, seed=seed + 1)
    for l in range(n_layer):
        for a in ("q", "k", "v"):
            del w[f"h.{l}.attn.{a}.b"]
    cfg.update(model_type="llama", rms_norm_eps=1e-5)
    return w, cfg


def llama_permute(w, n_head):
    """llama.cpp convert_hf_to_gguf LlamaModel.permute: each head's rows from the half split (i, i + d/2) to
    adjacent pairs (2i, 2i + 1)."""
    return w.reshape(n_head, 2, w.shape[0] // n_head // 2, *w.shape[1:]).swapaxes(1, 2).reshape(w.shape)


# ------------------------------------------------------------ file writers --
def write_safetensors(path, tensors):
    header, off = {}, 0
    blobs = []
    for name, a in tensors.items():
        a = np.ascontiguousarray(a, dtype=np.float32)
        b = a.tobytes()
        header[name] = {"dtype": "F32", "shape": list(a.shape),
                        "data_offsets": [off, off + len(b)]}
        off += len(b)
        blobs.append(b)
    hb = json.dumps(header).encode()
    pad = (8 - len(hb) % 8) % 8
    hb += b" " * pad
    with open(path, "wb") as f:
        f.write(struct.pack("<Q", len(hb)))
        f.write(hb)
        for b in blobs:
            f.write(b)
    return path


def write_hf_dir(dirpath, canon, cfg, vocab_tokens):
    d = pathlib.Path(dirpath)
    d.mkdir(parents=True, exist_ok=True)
    hf = {}
    if cfg["model_type"] == "gpt2":
        hf["wte.weight"] = canon["wte"]
        hf["wpe.weight"] = canon["wpe"]
        hf["ln_f.weight"] = canon["ln_f.w"]
        hf["ln_f.bias"] = canon["ln_f.b"]
        for l in range(cfg["n_layer"]):
            p, q = f"h.{l}.", f"h.{l}."
            hf[q + "ln_1.weight"] = canon[p + "ln_1.w"]
            hf[q + "ln_1.bias"] = canon[p + "ln_1.b"]
            hf[q + "ln_2.weight"] = canon[p + "ln_2.w"]
            hf[q + "ln_2.bias"] = canon[p + "ln_2.b"]
            hf[q + "attn.c_attn.weight"] = canon[p + "attn.qkv.w"].T
            hf[q + "attn.c_attn.bias"] = canon[p + "attn.qkv.b"]
            hf[q + "attn.c_proj.weight"] = canon[p + "attn.proj.w"].T
            hf[q + "attn.c_proj.bias"] = canon[p + "attn.proj.b"]
            hf[q + "mlp.c_fc.weight"] = canon[p + "mlp.fc.w"].T
            hf[q + "mlp.c_fc.bias"] = canon[p + "mlp.fc.b"]
            hf[q + "mlp.c_proj.weight"] = canon[p + "mlp.proj.w"].T
            hf[q + "mlp.c_proj.bias"] = canon[p + "mlp.proj.b"]
    else:
        hf["model.embed_tokens.weight"] = canon["wte"]
        hf["model.norm.weight"] = canon["ln_f.w"]
        for l in range(cfg["num_hidden_layers"]):
            p = f"h.{l}."
            s = f"model.layers.{l}."
            hf[s + "input_layernorm.weight"] = canon[p + "ln_1.w"]
            hf[s + "post_attention_layernorm.weight"] = canon[p + "ln_2.w"]
            for a, b in (("q", "q_proj"), ("k", "k_proj"), ("v", "v_proj")):
                hf[s + f"self_attn.{b}.weight"] = canon[p + f"attn.{a}.w"]
                if p + f"attn.{a}.b" in canon:                       # a llama has none
                    hf[s + f"self_attn.{b}.bias"] = canon[p + f"attn.{a}.b"]
            hf[s + "self_attn.o_proj.weight"] = canon[p + "attn.proj.w"]
            hf[s + "mlp.gate_proj.weight"] = canon[p + "mlp.gate.w"]
            hf[s + "mlp.up_proj.weight"] = canon[p + "mlp.up.w"]
            hf[s + "mlp.down_proj.weight"] = canon[p + "mlp.down.w"]
    write_safetensors(d / "model.safetensors", hf)
    (d / "config.json").write_text(json.dumps(cfg))
    tok = {"model": {"type": "BPE", "vocab": {t: i for i, t in enumerate(vocab_tokens)},
                     "merges": []},
           "added_tokens": [{"id": len(vocab_tokens) - 1, "content": "<|endoftext|>"}]}
    (d / "tokenizer.json").write_text(json.dumps(tok))
    return d


def write_gguf_model(path, canon, cfg, vocab_tokens, quant="F32"):
    arch = cfg["model_type"]
    S, U32, F32t, ARR = G.STRING, G.UINT32, G.FLOAT32, G.ARRAY
    if arch == "gpt2":
        n_layer, n_head = cfg["n_layer"], cfg["n_head"]
        n_embd, n_ff, ctx = cfg["n_embd"], 4 * cfg["n_embd"], cfg["n_positions"]
        eps_key, eps = "gpt2.attention.layer_norm_epsilon", cfg["layer_norm_epsilon"]
        n_kv = n_head
    else:
        n_layer, n_head = cfg["num_hidden_layers"], cfg["num_attention_heads"]
        n_kv = cfg["num_key_value_heads"]
        n_embd, n_ff = cfg["hidden_size"], cfg["intermediate_size"]
        ctx = cfg["max_position_embeddings"]
        eps_key, eps = f"{arch}.attention.layer_norm_rms_epsilon", cfg["rms_norm_eps"]
    meta = {
        "general.architecture": (S, arch),
        f"{arch}.block_count": (U32, n_layer),
        f"{arch}.attention.head_count": (U32, n_head),
        f"{arch}.attention.head_count_kv": (U32, n_kv),
        f"{arch}.embedding_length": (U32, n_embd),
        f"{arch}.feed_forward_length": (U32, n_ff),
        f"{arch}.context_length": (U32, ctx),
        eps_key: (F32t, eps),
        "tokenizer.ggml.model": (S, "gpt2"),
        "tokenizer.ggml.tokens": (ARR, (S, vocab_tokens)),
        "tokenizer.ggml.token_type": (ARR, (G.INT32, [1] * (len(vocab_tokens) - 1) + [3])),
        "tokenizer.ggml.eos_token_id": (U32, len(vocab_tokens) - 1),
    }
    if arch in ("qwen2", "llama"):
        meta[f"{arch}.rope.freq_base"] = (F32t, cfg["rope_theta"])
    if arch == "llama":
        meta["llama.rope.dimension_count"] = (U32, n_embd // n_head)
        meta["tokenizer.ggml.pre"] = (S, "smollm")

    tensors = {}
    name_map = {"wte": "token_embd.weight", "wpe": "position_embd.weight",
                "ln_f.w": "output_norm.weight", "ln_f.b": "output_norm.bias"}
    from .engine import _GGUF_LAYER
    for cname, arr in canon.items():
        if cname in name_map:
            tensors[name_map[cname]] = arr
            continue
        pre, rest = cname.split(".", 1)[0], cname.split(".", 1)[1]
        l, sub = rest.split(".", 1)
        g = _GGUF_LAYER.get(sub)
        if g:
            if arch == "llama" and sub in ("attn.q.w", "attn.k.w"):
                arr = llama_permute(arr, n_head if sub == "attn.q.w" else n_kv)
            tensors[f"blk.{l}.{g}"] = arr
    return write_gguf(path, meta, tensors, quant=quant)
