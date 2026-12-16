"""Public API: load a GGUF or safetensors model and generate.

    from sessionllm import load
    m = load("/path/model.gguf")
    print(m.generate("hello", max_tokens=32))
"""
from __future__ import annotations

import json
import pathlib
import time
import numpy as np

from .gguf import GGUFFile
from .safetensors_np import SafeTensorsFile, load_config
from .tokenizer import BPETokenizer
from .models import Config, ARCHS, KVCache
from .sampler import Sampler, SamplingParams


# ------------------------------------------------------------ lazy weights --
class LazyWeights:
    """name -> float32 ndarray, materialized on first use.

    store="f32": cache every weight at full precision. Fastest per-token
        (no repeated cast), but resident memory == full dequantized model
        size, which for a >1B model can exceed a small sandbox's RAM.
    store="f16": cache every 2-D weight as float16 (half the memory), but
        every .get() re-casts the WHOLE cached matrix back to float32 --
        correct, but that cast (read f16 + write f32, ~6 bytes/elem) runs
        again on every forward call for every 2-D weight, every token.
    store="quant": never cache a 2-D weight at all by default -- always
        re-derive it from source (for GGUF, dequantize straight from the
        mmapped quantized bytes). Resident memory stays close to the
        file's on-disk (quantized) size instead of the f32/f16-dequantized
        size, at the cost of paying dequant work every token instead of
        once. This is the only mode of the three that reliably fits a
        >1B model in a couple GB of RAM with no swap -- verified end to
        end on a real 1.78B-param GGUF model in a 1-core/3.9GB sandbox.

        big_elems (default: effectively "cache nothing", see below) lets
        SMALL/medium 2-D weights be f16-cached too -- like store="f16",
        but only for weights under big_elems total elements; anything at
        or above that always stays uncached. Tuned right, this recovers
        most of store="f16"'s speed for a model's many small hidden/FFN
        matrices while still never permanently caching the one or two
        huge vocab-sized matrices (embedding table, output projection)
        that dominate a small model's total size. Whether it's worth
        raising is a real memory tradeoff, not a free win -- measured on
        that same 1.78B model: caching every hidden-layer weight needs
        ~2.6GB nominally, but the actual peak while *building* that cache
        ran noticeably higher from allocator fragmentation (many
        differently-sized temporary buffers allocated and freed across
        hundreds of tensors) and reliably exceeded 3.85GB -- i.e. it did
        NOT fit in the box this was tuned on, despite the nominal number
        looking safe. Only raise big_elems if you have meaningfully more
        RAM than the nominal (cached-elements x 2 bytes) figure suggests,
        and verify with a capped test (resource.setrlimit(RLIMIT_AS, ...)
        makes an overrun a catchable MemoryError instead of an OOM-kill)
        before trusting it in production on a given box.
    """

    def __init__(self, providers, store="f32", verbose=False, row_providers=None,
                 sizes=None, big_elems=1):
        self.providers = providers          # name -> callable() -> ndarray
        self.row_providers = row_providers or {}   # name -> callable(idx) -> ndarray
        self.sizes = sizes or {}            # name -> element count, known without dequantizing
        self.big_elems = big_elems          # quant mode: 2-D weights at/above this are never cached
        self.cache = {}
        self.store = store
        self.verbose = verbose
        self.bytes = 0

    def _is_big(self, name, a=None):
        n = self.sizes.get(name, a.size if a is not None else None)
        return n is not None and n >= self.big_elems

    def get(self, name):
        if name in self.cache:
            w = self.cache[name]
            return w.astype(np.float32) if w.dtype == np.float16 else w
        fn = self.providers.get(name)
        if fn is None:
            return None
        a = np.ascontiguousarray(fn(), dtype=np.float32)
        if self.store == "quant" and a.ndim == 2 and self._is_big(name, a):
            # Huge vocab-sized weight: never cache, always re-derive from
            # source (see class docstring for why this matters most here).
            return a
        if self.store in ("f16", "quant") and a.ndim == 2:
            a16 = a.astype(np.float16)
            self.cache[name] = a16
            self.bytes += a16.nbytes
            return a
        self.cache[name] = a
        self.bytes += a.nbytes
        return a

    def rows(self, name, idx):
        """Fetch only the given rows of a 2-D weight (embedding-style lookup).

        Uses a registered row provider for weights big enough to never be
        cached (dequantizes only the needed rows, straight from the mmapped
        bytes) -- otherwise falls back to materializing/caching the full
        matrix (or reusing the cache) and indexing it.
        """
        if name in self.cache:
            w = self.cache[name]
            r = w[idx]
            return r.astype(np.float32) if r.dtype == np.float16 else r
        row_fn = self.row_providers.get(name)
        if self.store == "quant" and row_fn is not None and self._is_big(name):
            return np.ascontiguousarray(row_fn(idx), dtype=np.float32)
        a = self.get(name)
        return a[idx]

    def preload(self):
        for n in list(self.providers):
            if self.store == "quant" and self._is_big(n):
                # Never cached in this mode (see get()) -- eagerly computing
                # it here would just do the work and throw it away, then
                # pay for it again on first real use. It'll be read fresh,
                # straight from the mmap, when the forward pass needs it.
                continue
            self.get(n)
        return self.bytes

    def __contains__(self, n):
        return n in self.providers


def _t(x):
    return np.ascontiguousarray(x.T)


# --------------------------------------------------------------- GGUF load --
def _gguf_config(gg) -> Config:
    a = gg.arch()
    m = gg.meta

    def k(suffix, default=None):
        return m.get(f"{a}.{suffix}", default)

    n_head = k("attention.head_count", 12)
    n_embd = k("embedding_length", 768)
    cfg = Config(
        arch=a,
        n_layer=k("block_count", 12),
        n_head=n_head,
        n_kv_head=k("attention.head_count_kv", n_head),
        n_embd=n_embd,
        n_ff=k("feed_forward_length", 4 * n_embd),
        vocab=len(gg.get("tokenizer.ggml.tokens") or []) or n_embd,
        ctx=k("context_length", 2048),
        norm_eps=float(k("attention.layer_norm_rms_epsilon",
                         k("attention.layer_norm_epsilon", 1e-5))),
        rope_theta=float(k("rope.freq_base", 10000.0)),
        head_dim=k("attention.key_length", 0) or 0,
        rope_interleaved=(a == "llama"),
    )
    rope_dims = k("rope.dimension_count", 0)
    if rope_dims and rope_dims != cfg.head_dim:
        raise ValueError(f"partial rotary ({rope_dims} of {cfg.head_dim} dims per head) is not supported")
    return cfg


_GGUF_COMMON = {
    "wte": "token_embd.weight",
    "lm_head": "output.weight",
    "ln_f.w": "output_norm.weight",
    "ln_f.b": "output_norm.bias",
    "wpe": "position_embd.weight",
}
_GGUF_LAYER = {
    "ln_1.w": "attn_norm.weight", "ln_1.b": "attn_norm.bias",
    "ln_2.w": "ffn_norm.weight", "ln_2.b": "ffn_norm.bias",
    "attn.qkv.w": "attn_qkv.weight", "attn.qkv.b": "attn_qkv.bias",
    "attn.q.w": "attn_q.weight", "attn.q.b": "attn_q.bias",
    "attn.k.w": "attn_k.weight", "attn.k.b": "attn_k.bias",
    "attn.v.w": "attn_v.weight", "attn.v.b": "attn_v.bias",
    "attn.proj.w": "attn_output.weight", "attn.proj.b": "attn_output.bias",
    "mlp.fc.w": "ffn_up.weight", "mlp.fc.b": "ffn_up.bias",
    "mlp.proj.w": "ffn_down.weight", "mlp.proj.b": "ffn_down.bias",
    "mlp.gate.w": "ffn_gate.weight",
    "mlp.up.w": "ffn_up.weight",
    "mlp.down.w": "ffn_down.weight",
}


def _gguf_providers(gg, cfg):
    prov, row_prov, sizes = {}, {}, {}
    T = gg.tensors

    def bind(dst, src):
        t = T.get(src)
        if t is not None:
            prov[dst] = t.array
            n = 1
            for d in t.shape:
                n *= d
            sizes[dst] = n
            if len(t.shape) == 2 and t.row_stride_bytes() is not None:
                row_prov[dst] = t.rows

    for dst, src in _GGUF_COMMON.items():
        bind(dst, src)
    for l in range(cfg.n_layer):
        for dst, src in _GGUF_LAYER.items():
            bind(f"h.{l}.{dst}", f"blk.{l}.{src}")
    return prov, row_prov, sizes


# ----------------------------------------------------------- HF/ST loading --
def _hf_config(cfg_json) -> Config:
    c = cfg_json
    mt = c.get("model_type", "gpt2")
    if mt in ("gpt2", "gpt_neo"):
        n_embd = c.get("n_embd", 768)
        return Config(arch="gpt2", n_layer=c.get("n_layer", 12),
                      n_head=c.get("n_head", 12), n_kv_head=c.get("n_head", 12),
                      n_embd=n_embd, n_ff=c.get("n_inner") or 4 * n_embd,
                      vocab=c.get("vocab_size", 50257),
                      ctx=c.get("n_positions", 1024),
                      norm_eps=c.get("layer_norm_epsilon", 1e-5))
    n_embd = c.get("hidden_size", 896)
    n_head = c.get("num_attention_heads", 14)
    return Config(arch="llama" if mt == "llama" else "qwen2", n_layer=c.get("num_hidden_layers", 24),
                  n_head=n_head,
                  n_kv_head=c.get("num_key_value_heads", n_head),
                  n_embd=n_embd,
                  n_ff=c.get("intermediate_size", 4864),
                  vocab=c.get("vocab_size", 151936),
                  ctx=min(c.get("max_position_embeddings", 32768), 8192),
                  norm_eps=c.get("rms_norm_eps", 1e-6),
                  rope_theta=(c.get("rope_theta") or (c.get("rope_parameters") or {}).get("rope_theta") or 1000000.0),
                  tie_embeddings=c.get("tie_word_embeddings", True),
                  head_dim=c.get("head_dim", 0) or 0)


def _hf_providers(st, cfg):
    T = st.tensors
    prov = {}

    def find(*names):
        for n in names:
            if n in T:
                return T[n]
        return None

    def bind(dst, t, transform=None):
        if t is None:
            return
        prov[dst] = (lambda t=t, f=transform: f(t.array()) if f else t.array())

    if cfg.arch == "gpt2":
        bind("wte", find("wte.weight", "transformer.wte.weight"))
        bind("wpe", find("wpe.weight", "transformer.wpe.weight"))
        bind("ln_f.w", find("ln_f.weight", "transformer.ln_f.weight"))
        bind("ln_f.b", find("ln_f.bias", "transformer.ln_f.bias"))
        bind("lm_head", find("lm_head.weight"))
        for l in range(cfg.n_layer):
            p = [f"h.{l}.", f"transformer.h.{l}."]
            g = lambda s: find(p[0] + s, p[1] + s)                   # noqa: E731
            d = f"h.{l}."
            bind(d + "ln_1.w", g("ln_1.weight"))
            bind(d + "ln_1.b", g("ln_1.bias"))
            bind(d + "ln_2.w", g("ln_2.weight"))
            bind(d + "ln_2.b", g("ln_2.bias"))
            bind(d + "attn.qkv.w", g("attn.c_attn.weight"), _t)      # Conv1D
            bind(d + "attn.qkv.b", g("attn.c_attn.bias"))
            bind(d + "attn.proj.w", g("attn.c_proj.weight"), _t)
            bind(d + "attn.proj.b", g("attn.c_proj.bias"))
            bind(d + "mlp.fc.w", g("mlp.c_fc.weight"), _t)
            bind(d + "mlp.fc.b", g("mlp.c_fc.bias"))
            bind(d + "mlp.proj.w", g("mlp.c_proj.weight"), _t)
            bind(d + "mlp.proj.b", g("mlp.c_proj.bias"))
        return prov

    bind("wte", find("model.embed_tokens.weight", "embed_tokens.weight"))
    bind("ln_f.w", find("model.norm.weight", "norm.weight"))
    if not cfg.tie_embeddings:
        bind("lm_head", find("lm_head.weight"))
    for l in range(cfg.n_layer):
        s = f"model.layers.{l}."
        d = f"h.{l}."
        bind(d + "ln_1.w", find(s + "input_layernorm.weight"))
        bind(d + "ln_2.w", find(s + "post_attention_layernorm.weight"))
        for a, b in (("q", "q_proj"), ("k", "k_proj"), ("v", "v_proj")):
            bind(f"{d}attn.{a}.w", find(s + f"self_attn.{b}.weight"))
            bind(f"{d}attn.{a}.b", find(s + f"self_attn.{b}.bias"))
        bind(d + "attn.proj.w", find(s + "self_attn.o_proj.weight"))
        bind(d + "mlp.gate.w", find(s + "mlp.gate_proj.weight"))
        bind(d + "mlp.up.w", find(s + "mlp.up_proj.weight"))
        bind(d + "mlp.down.w", find(s + "mlp.down_proj.weight"))
    return prov


# ------------------------------------------------------------------ engine --
CHATML = ("<|im_start|>{role}\n{content}<|im_end|>\n")


class Model:
    def __init__(self, cfg, weights, tokenizer, source, ctx=None, source_handle=None):
        self.cfg = cfg
        self.w = weights
        self.tok = tokenizer
        self.source = source
        self.net = ARCHS[cfg.arch](cfg, weights)
        self.max_ctx = min(ctx or cfg.ctx, cfg.ctx)
        self.cache = self.net.new_cache(self.max_ctx)
        self.stats = {}
        # Keep the mmap owner explicit so an embedding can unload a department model
        # before opening another one (important on memory-constrained Android devices).
        self._source_handle = source_handle
        self._closed = False

    def close(self):
        """Release weight caches and the underlying mmap/file handles."""
        if self._closed:
            return
        self.reset()
        providers = getattr(self.w, "providers", None)
        if isinstance(providers, dict):
            providers.clear()
        row_providers = getattr(self.w, "row_providers", None)
        if isinstance(row_providers, dict):
            row_providers.clear()
        cache = getattr(self.w, "cache", None)
        if isinstance(cache, dict):
            cache.clear()
        handle, self._source_handle = self._source_handle, None
        if handle is not None:
            handle.close()
        self._closed = True

    # -- low level ---------------------------------------------------------
    def reset(self):
        self.cache.reset()

    def eval(self, ids, chunk=128):
        """Run tokens through the net, return logits for the final token."""
        out = None
        for i in range(0, len(ids), chunk):
            out = self.net.forward(ids[i:i + chunk], self.cache)
        return out

    def generate(self, prompt, on_token=None, **kw):
        p = SamplingParams(**kw)
        sampler = Sampler(p)
        ids = self.tok.encode(prompt) if isinstance(prompt, str) else list(prompt)
        if not ids:                      # empty prompt: start from BOS/EOS like a fresh document
            seed = next((i for i in (self.tok.bos_id, self.tok.eos_id, self.tok.vocab.get("<|endoftext|>")) if i is not None), None)
            if seed is None:
                raise ValueError("empty prompt and no BOS/EOS token to start from")
            ids = [seed]
        if len(ids) >= self.max_ctx:
            ids = ids[-(self.max_ctx - 1):]
        self.reset()
        t0 = time.time()
        logits = self.eval(ids)
        t_prefill = time.time() - t0

        out, text, t1, emitted = [], "", time.time(), 0
        eos = {self.tok.eos_id} if self.tok.eos_id is not None else set()
        eos |= {self.tok.vocab.get(s) for s in ("<|endoftext|>", "<|im_end|>")
                if s in self.tok.vocab}
        for _ in range(p.max_tokens):
            nid = sampler(logits, ids + out)
            if nid in eos:
                break
            out.append(nid)
            text = self.tok.decode(out)          # decode whole sequence: multi-byte chars can span tokens
            stopped = any(s in text for s in p.stop)
            if stopped:                          # truncate at the stop string BEFORE anything is emitted
                for s in p.stop:
                    if s in text:
                        text = text.split(s)[0]
            if on_token:
                # hold back (a) a possibly-incomplete trailing multi-byte char and (b) enough
                # complete text that a stop string still forming at the tail is never emitted
                safe = len(text) if stopped else (
                    len(text.rstrip("\ufffd")) - max([len(s) - 1 for s in p.stop] or [0]))
                if safe > emitted:
                    on_token(text[emitted:safe])
                    emitted = safe
            if stopped:
                break
            if self.cache.n >= self.max_ctx - 1:
                break
            logits = self.net.forward([nid], self.cache)
        if on_token and len(text) > emitted:
            on_token(text[emitted:])
        dt = time.time() - t1
        self.stats = {"prompt_tokens": len(ids), "gen_tokens": len(out),
                      "prefill_s": round(t_prefill, 3),
                      "tok_per_s": round(len(out) / dt, 2) if dt > 0 else 0.0}
        return text

    def chat(self, messages, system=None, **kw):
        if self.cfg.arch == "qwen2" or "<|im_start|>" in self.tok.vocab:
            parts = []
            if system:
                parts.append(CHATML.format(role="system", content=system))
            for m in messages:
                parts.append(CHATML.format(role=m["role"], content=m["content"]))
            parts.append("<|im_start|>assistant\n")
            prompt = "".join(parts)
            kw.setdefault("stop", ["<|im_end|>"])
        else:
            parts = ([f"{system}\n"] if system else [])
            parts += [f"{m['role']}: {m['content']}\n" for m in messages]
            parts.append("assistant:")
            prompt = "".join(parts)
        return self.generate(prompt, **kw)

    def __repr__(self):
        c = self.cfg
        return (f"<Model {c.arch} L{c.n_layer} H{c.n_head}/{c.n_kv_head} "
                f"d{c.n_embd} ctx{self.max_ctx} vocab{c.vocab} src={self.source}>")


def load(path, ctx=None, store="f32", preload=True, tokenizer_dir=None,
         verbose=False, big_elems=1) -> Model:
    p = pathlib.Path(path)
    if p.is_file() and p.suffix == ".gguf":
        gg = GGUFFile(p)
        cfg = _gguf_config(gg)
        providers, row_providers, sizes = _gguf_providers(gg, cfg)
        w = LazyWeights(providers, store=store, verbose=verbose,
                         row_providers=row_providers, sizes=sizes,
                         big_elems=big_elems)
        w.quant_raw_bytes = sum(t.nbytes for t in gg.tensors.values())
        try:
            tok = BPETokenizer.from_gguf(gg, model=cfg.arch)
        except Exception:
            tok = BPETokenizer.from_dir(tokenizer_dir or p.parent, model=cfg.arch)
        src = f"gguf:{p.name}"
        source_handle = gg
    else:
        st = SafeTensorsFile(p)
        cfg = _hf_config(load_config(p))
        w = LazyWeights(_hf_providers(st, cfg), store=store, verbose=verbose)
        tok = BPETokenizer.from_dir(tokenizer_dir or p, model=cfg.arch)
        src = f"safetensors:{p.name}"
        source_handle = st
    m = Model(cfg, w, tok, src, ctx=ctx, source_handle=source_handle)
    if preload:
        n = w.preload()
        if store == "quant" and hasattr(w, "quant_raw_bytes"):
            # n already includes the f16 cache for small/medium 2-D weights
            # (see LazyWeights); add the on-disk (quantized) size of only
            # the huge tensors that are never cached, for an honest total.
            uncached_raw = sum(
                t.nbytes for t in gg.tensors.values()
                if len(t.shape) == 2 and (t.shape[0] * t.shape[1]) >= big_elems)
            m.stats["weights_mb"] = round((n + uncached_raw) / 1e6, 1)
        else:
            m.stats["weights_mb"] = round(n / 1e6, 1)
    return m
