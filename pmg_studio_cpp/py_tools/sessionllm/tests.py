#!/usr/bin/env python3
"""Self-tests. Offline: builds synthetic models, exercises every path.

    python3 -m sessionllm.tests
"""
from __future__ import annotations

import pathlib
import shutil
import sys
import tempfile
import time
import numpy as np

from . import gguf as G
from . import synth
from .engine import load
from .models import Config, GPT2, Qwen2, KVCache
from .tokenizer import BPETokenizer, BYTE_ENC

OK, FAIL = 0, 0


def check(name, cond, info=""):
    global OK, FAIL
    if cond:
        OK += 1
        print(f"  PASS  {name} {info}")
    else:
        FAIL += 1
        print(f"  FAIL  {name} {info}")


def rel_err(a, b):
    return float(np.max(np.abs(a - b)) / (np.max(np.abs(b)) + 1e-9))


# ------------------------------------------------------------------ quant --
def test_quant():
    print("[quant round-trip]")
    r = np.random.default_rng(0)
    x = (r.standard_normal(4096) * 0.5).astype(np.float32)
    for name, fn, tol in (("Q8_0", synth.quant_q8_0, 0.02),
                          ("Q4_0", synth.quant_q4_0, 0.25),
                          ("Q4_K", synth.quant_q4_k, 0.20),
                          ("Q6_K", synth.quant_q6_k, 0.05)):
        packed = fn(x)
        back = G.dequantize(packed, synth.QTYPE[name], x.size)
        check(name, rel_err(back, x) < tol, f"max_rel={rel_err(back, x):.4f}")
    f16 = x.astype(np.float16).view(np.uint8)
    check("F16", rel_err(G.dequantize(f16, G.F16, x.size), x) < 1e-3)


# ----------------------------------------------------------------- tokenizer --
def test_tokenizer():
    print("[tokenizer]")
    vocab = {}
    for i in range(256):
        vocab[BYTE_ENC[i]] = i
    merges = []
    tk = BPETokenizer(vocab, merges)
    s = "def main(): return 42  # ok\n"
    ids = tk.encode(s)
    check("byte roundtrip", tk.decode(ids) == s, f"{len(ids)} ids")
    v2 = dict(vocab)
    v2["Ġthe"] = 300
    v2["Ġ"] = 301
    v2["t"] = 302
    v2["he"] = 303
    v2["Ġt"] = 304
    tk2 = BPETokenizer(v2, [("h", "e"), ("Ġ", "t"), ("Ġt", "he")],
                       {"<|endoftext|>": 999})
    v2["<|endoftext|>"] = 999
    ids = tk2.encode("hello<|endoftext|> the")
    check("special tokens", 999 in ids and 300 in ids, str(ids[-3:]))


# ------------------------------------------------------------------ models --
def test_splits():
    print("[pre-tokenizer splits]")
    from .tokenizer import GPT2_PAT, SMOLLM_PAT, QWEN_PAT
    s = "Hi there_you 2026! café x  y"
    check("smollm: digits one by one", SMOLLM_PAT.findall(s) ==
          ["Hi", " there", "_", "you", " ", "2", "0", "2", "6", "!", " café", " x", " ", " y"])
    check("gpt2: '_' and accented letters kept", GPT2_PAT.findall(s) ==
          ["Hi", " there", "_", "you", " 2026", "!", " café", " x", " ", " y"])
    hard = ["no_matches", "naïve ½ ² Ⅻ", "tab\tnew\nline\r\n", "emoji 😀 中文", "a__b--c..d", "it's"]
    for name, pat in (("gpt2", GPT2_PAT), ("smollm", SMOLLM_PAT), ("qwen2", QWEN_PAT)):
        check(f"{name}: covers every character", all("".join(pat.findall(t)) == t for t in hard))


def build(tmp, arch, quant="F32"):
    vocab_tokens = [BYTE_ENC[i] for i in range(255)]
    vocab_tokens.append("<|endoftext|>")
    if arch == "gpt2":
        canon, cfg = synth.tiny_gpt2(vocab=256)
    elif arch == "llama":
        canon, cfg = synth.tiny_llama(vocab=256)
    else:
        canon, cfg = synth.tiny_qwen2(vocab=256)
    d = synth.write_hf_dir(tmp / f"{arch}_hf", canon, cfg, vocab_tokens)
    g = synth.write_gguf_model(tmp / f"{arch}_{quant}.gguf", canon, cfg,
                               vocab_tokens, quant=quant)
    return canon, cfg, d, g


def logits_of(model, ids):
    model.reset()
    return model.eval(list(ids))


def test_arch(tmp, arch):
    print(f"[{arch}]")
    canon, cfg, d, g = build(tmp, arch)
    hf = load(d)
    gg = load(g)
    check("config match", hf.cfg.n_layer == gg.cfg.n_layer
          and hf.cfg.n_head == gg.cfg.n_head
          and hf.cfg.n_embd == gg.cfg.n_embd,
          f"L{hf.cfg.n_layer} d{hf.cfg.n_embd}")

    ids = [3, 9, 41, 7, 12, 90]
    a = logits_of(hf, ids)
    b = logits_of(gg, ids)
    check("safetensors vs gguf logits", rel_err(a, b) < 1e-4,
          f"max_rel={rel_err(a, b):.2e}")
    if arch == "llama":
        # the GGUF's q/k rows are permuted and turned in adjacent pairs; the HF file keeps the half split:
        # equal logits prove the two RoPE layouts are the same model, and the GGUF side really is interleaved
        check("gguf llama uses the interleaved layout", gg.cfg.rope_interleaved and not hf.cfg.rope_interleaved)
        gg.cfg.rope_interleaved = False                  # negative control: the wrong layout must disagree
        wrong = logits_of(gg, ids)
        gg.cfg.rope_interleaved = True
        check("the wrong rope layout is caught", rel_err(wrong, a) > 100 * max(rel_err(a, b), 1e-7),
              f"max_rel={rel_err(wrong, a):.2e}")

    # incremental decode must equal full-prompt decode
    hf.reset()
    for t in ids[:-1]:
        hf.net.forward([t], hf.cache)
    step = hf.net.forward([ids[-1]], hf.cache)
    check("kv-cache == full prefill", rel_err(step, a) < 1e-4,
          f"max_rel={rel_err(step, a):.2e}")

    # chunked prefill
    hf.reset()
    chunked = hf.eval(ids, chunk=2)
    check("chunked prefill", rel_err(chunked, a) < 1e-4)

    # greedy determinism
    t0 = time.time()
    out1 = hf.generate("hello world", max_tokens=16, temperature=0.0)
    out2 = hf.generate("hello world", max_tokens=16, temperature=0.0)
    check("greedy deterministic", out1 == out2, f"{hf.stats['tok_per_s']} tok/s")
    check("seeded sampling deterministic",
          hf.generate("hi", max_tokens=8, temperature=0.8, seed=7)
          == hf.generate("hi", max_tokens=8, temperature=0.8, seed=7))
    return canon, cfg


def test_quantized_path(tmp, arch):
    print(f"[{arch} quantized gguf]")
    canon, cfg = (synth.tiny_gpt2(vocab=256) if arch == "gpt2" else synth.tiny_llama(vocab=256)
                  if arch == "llama" else synth.tiny_qwen2(vocab=256))
    toks = [BYTE_ENC[i] for i in range(255)]
    toks.append("<|endoftext|>")
    ref = load(synth.write_gguf_model(tmp / f"{arch}_ref.gguf", canon, cfg,
                                      toks, quant="F32"))
    ids = [1, 5, 33, 60]
    base = logits_of(ref, ids)
    for q, tol in (("F16", 1e-2), ("Q8_0", 0.06), ("Q6_K", 0.10), ("Q4_K", 0.35)):
        p = synth.write_gguf_model(tmp / f"{arch}_{q}.gguf", canon, cfg, toks, quant=q)
        m = load(p)
        e = rel_err(logits_of(m, ids), base)
        check(f"{q} logits", e < tol, f"max_rel={e:.3f} size={p.stat().st_size//1024}KB")


def test_quant_store(tmp, arch):
    print(f"[{arch} store=quant]")
    canon, cfg = (synth.tiny_gpt2(vocab=256) if arch == "gpt2" else synth.tiny_llama(vocab=256)
                  if arch == "llama" else synth.tiny_qwen2(vocab=256))
    toks = [BYTE_ENC[i] for i in range(255)]
    toks.append("<|endoftext|>")
    p = synth.write_gguf_model(tmp / f"{arch}_quantstore.gguf", canon, cfg,
                                toks, quant="Q4_K")
    m_f32 = load(p, store="f32")
    ids = [1, 5, 33, 60, 200]
    base = logits_of(m_f32, ids)

    # default (big_elems=1): every 2-D weight counts as "big", so none of
    # them are ever cached -- exercises the always-fresh path (and, for
    # gguf, the row-lookup path) exactly, so this should match store="f32"
    # bit-for-bit (same dequant math, just not cached). This is the safe,
    # verified-to-fit-in-a-tight-sandbox default.
    m_never = load(p, store="quant")
    check("quant store (never-cache path): 2-D weight not cached",
          all(v.ndim != 2 for v in m_never.w.cache.values()))
    a = logits_of(m_never, ids)
    check("quant store (never-cache path) matches f32 store bit-for-bit",
          np.array_equal(base, a),
          f"max_abs_diff={float(np.max(np.abs(base - a))):.3e}")
    m_never.reset()
    m_never.eval([ids[0]])
    m_f32.reset()
    m_f32.eval([ids[0]])
    la = m_f32.net.forward([ids[1]], m_f32.cache)
    lb = m_never.net.forward([ids[1]], m_never.cache)
    check("quant store (never-cache path) row-lookup matches f32 store",
          np.array_equal(la, lb))

    # big_elems raised: this tiny model's weights are all well under the
    # threshold, so they get f16-cached like store="f16" -- same accuracy
    # tolerance as the existing F16 quantized-path check, not bit-exact.
    # (Only worth raising on a box with real headroom -- see class docstring.)
    m_default = load(p, store="quant", big_elems=20_000_000)
    check("quant store (big_elems raised): small 2-D weight IS cached",
          any(v.ndim == 2 for v in m_default.w.cache.values()))
    b = logits_of(m_default, ids)
    e = rel_err(b, base)
    check("quant store (default threshold) matches f32 store", e < 1e-2,
          f"max_rel={e:.3f}")


def test_reference_parity(tmp, arch):
    print(f"[{arch} vs naive reference]")
    from . import reference
    canon, cfg_json = (synth.tiny_gpt2(vocab=256, n_layer=3, n_head=4, n_embd=64)
                       if arch == "gpt2" else
                       (synth.tiny_llama if arch == "llama" else synth.tiny_qwen2)(
                           vocab=256, n_layer=3, n_head=4, n_kv_head=2, n_embd=64, n_ff=128))
    toks = [BYTE_ENC[i] for i in range(255)]
    toks.append("<|endoftext|>")
    d = synth.write_hf_dir(tmp / f"{arch}_ref_hf", canon, cfg_json, toks)
    m = load(d)
    ids = [2, 44, 91, 5, 17, 60, 8]
    got = logits_of(m, ids)
    want = (reference.ref_gpt2 if arch == "gpt2" else reference.ref_qwen2)(
        canon, m.cfg, ids)
    e = rel_err(got, want)
    check("reference parity", e < 1e-4, f"max_rel={e:.2e}")


def test_gqa():
    print("[grouped-query attention]")
    cfg = Config(arch="qwen2", n_layer=1, n_head=4, n_kv_head=2, n_embd=32,
                 n_ff=64, vocab=64, ctx=32, norm_eps=1e-6)
    canon, c = synth.tiny_qwen2(vocab=64, n_layer=1, n_head=4, n_kv_head=2,
                                n_embd=32, n_ff=64, ctx=32)
    w = {k: v for k, v in canon.items()}
    net = Qwen2(cfg, type("W", (), {"get": staticmethod(lambda n: w.get(n))})())
    cache = net.new_cache(32)
    out = net.forward([1, 2, 3], cache)
    check("gqa forward shape", out.shape == (64,), str(out.shape))
    check("gqa finite", np.all(np.isfinite(out)))


def main():
    tmp = pathlib.Path(tempfile.mkdtemp(prefix="sessionllm_"))
    try:
        test_quant()
        test_tokenizer()
        test_gqa()
        test_splits()
        for arch in ("gpt2", "qwen2", "llama"):
            test_reference_parity(tmp, arch)
            test_arch(tmp, arch)
            test_quantized_path(tmp, arch)
            test_quant_store(tmp, arch)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"\n{OK} passed, {FAIL} failed")
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
