# sessionllm: real-model smoke test + store="quant" mode

Smoke-tested `sessionllm_fixed.zip` (confirmed `sessionllm_fixes.patch` was
already applied to it) end to end against a real, production
**Qwen2.5-Coder-1.5B-Instruct, Q4_K_M GGUF** (reassembled from the 8
uploaded split parts — 1,117,320,512 bytes, 28 layers, d1536, GQA 12/2
heads, vocab 151936). Everything below is measured on the actual sandbox
this session ran in: **1 CPU core, 3.9GB RAM, no swap**.

## TL;DR

- `store="f32"` and `store="f16"` (the two existing modes) **do not fit**
  this model in this sandbox — verified, not assumed (see below).
- Added a third mode, `store="quant"`, that does fit: real end-to-end
  generation of correct Python at **~0.086–0.09 tok/s decode**
  (~11.2–11.6s/token), prefill ~1.3 tok/s, peak RSS ~3.4GB (close to the
  ceiling — see Risks).
- Found and fixed a real bug along the way: embedding lookups were
  recasting the *entire* 233M-element embedding table to f32 just to read
  a handful of rows. Fixing it saved ~9.5s of the ~20.9s a naive
  every-token full dequant would otherwise cost.
- Explored a further "cache small weights, never cache the huge ones"
  hybrid. It's implemented and correctness-tested, but **does not safely
  fit this box's RAM** — verified via capped testing, not assumed. Left
  off by default; documented for a bigger box.
- 41/41 self-tests pass (31 original + 10 new, covering the new mode).

## Why f32 / f16 don't fit here

The model has 1,777,088,000 parameters total (elements across all
tensors, embeddings included).

| store | resident size | fits in 3.9GB, no swap? |
|---|---|---|
| f32 (full precision cache) | 7.11 GB | No — not even close |
| f16 (half precision cache) | 3.55 GB | **No** — confirmed via a capped test: raising `resource.RLIMIT_AS` to 3.85GB (basically the whole box) still hit `MemoryError` during preload |
| quant (new, see below) | ~1.1 GB steady-state | **Yes** — real generation completed |

I didn't just do this math and assume f16 would OOM — I ran it inside a
`resource.setrlimit(RLIMIT_AS, ...)` guard so an overrun raises a
catchable `MemoryError` in Python instead of the kernel OOM-killer taking
the whole sandbox down (this sandbox did have one unplanned reset during
this session — a real risk worth guarding against when testing near a
memory ceiling).

## What `store="quant"` does

Existing modes (`f32`/`f16`) call `.get()` once per weight, dequantize
it, and cache the result. The problem: to fit `f32`'s size you need
`f32`'s memory; `f16` recasts the whole cached matrix to f32 on *every*
forward call for *every* 2-D weight, every token (the code even said "5x
slower" in a comment).

`store="quant"` never permanently caches a 2-D weight. Each forward call
re-dequantizes straight from the GGUF file's mmap. Resident memory stays
near the file's on-disk (quantized) size — ~1.1GB here — instead of
growing to the dequantized size. The tradeoff is real: you pay dequant
work every token instead of once. On this box, that tradeoff is
mandatory (f16 doesn't fit at all), so it's not a "which is faster"
choice, it's the only one of the three that runs to completion.

## The embedding-lookup bug (found and fixed)

`self.g("wte")[ids]` — the original embedding lookup — calls
`LazyWeights.get("wte")`, which in `store="quant"` mode calls the GGUF
tensor's `.array()`. That fully dequantizes the *whole* 233M-element
embedding table (a ~1GB temp buffer) just so the caller can index out a
handful of rows. Measured cost of that single tensor's full dequant:
**9.5 seconds**, out of a 20.9s full-model dequant pass — 45% of the
total, for a lookup that only ever needs 1–128 rows at a time.

Fix: added `GGUFTensor.rows(idx)` in `gguf.py`, which reads only the
bytes for the requested rows directly from the mmap (rows land on exact
Q-K-quant block boundaries here — 1536 cols / 256 elements-per-block = 6
whole blocks per row, so this is exact, not approximate) and dequantizes
only those. Wired through `LazyWeights.rows()` and a new
`BaseModel.rows()` helper in `models.py`, used by both the GPT-2 and
Qwen2 forward passes. Falls back cleanly to the old full-materialize
path for any weights provider that doesn't support it (safetensors
sources, or the minimal duck-typed weights objects the test suite uses).

Verified bit-exact against `store="f32"` on synthetic models (new test:
`test_quant_store`), and verified it's actually being used in the real
run (the ~11.6s/token decode cost matches 20.9s total dequant minus the
9.5s saved on wte, within measurement noise).

## The hybrid caching attempt (implemented, correctness-tested, *not*
enabled by default — here's why)

Idea: only the two giant vocab-tied tensors (`token_embd.weight`,
`output.weight`, 233M elements each) are catastrophically expensive to
re-dequantize every token. The ~260 hidden-layer matrices are much
smaller individually (≤13.76M elements) — what if those get f16-cached
like `store="f16"`, and only the two giants stay quant-mode-fresh?

Implemented as a `big_elems` threshold on `LazyWeights`/`load()`: 2-D
weights at or above the threshold are never cached; below it, they're
f16-cached same as `store="f16"`. Correctness verified two ways on
synthetic models (`test_quant_store`): bit-exact for the never-cache
path, and within the same tolerance as the existing F16-quant test for
the cached path.

**On this real model and this box, it doesn't fit.** Nominally, caching
all ~1.31B hidden-layer elements as f16 needs ~2.62GB — should leave
>1GB of headroom. In practice I instrumented the preload loop
tensor-by-tensor (with periodic `gc.collect()` to fight fragmentation)
and it hit `MemoryError` at tensor 234 of 393, with only 2.39GB actually
cached — allocator fragmentation from hundreds of differently-sized
temporary dequant buffers pushed real peak usage well past the nominal
estimate, even with a 3.85GB cap (98.7% of total RAM). This is a real,
measured effect, not a guess.

So: `big_elems` defaults to `1` (effectively "never cache," i.e. the
safe, verified-working behavior). It's exposed as a tunable
(`load(path, store="quant", big_elems=20_000_000)`) for a box with real
headroom beyond the nominal cache-size math — but verify with a
`RLIMIT_AS`-capped test before trusting it, the same way I did here.

## Real generation, this session

```
prompt: def is_prime(n):
            """Return True if n is a prime number."""

output: (20 tokens, greedy, temperature=0.0)
    if n <= 1:
        return False
    for i in range(2,
```

```
stats: prompt_tokens=16  gen_tokens=20  prefill_s=12.205  tok_per_s=0.09
peak_rss: 3430MB
```

Correct code, deterministic, matches what you'd expect from this model
at greedy decoding.

## Risks / honest caveats

- **Peak RSS hit 3.43GB** during this run (vs. the ~0.6–1.9GB I saw
  sampling with `ps` during earlier, shorter runs) — `ru_maxrss` is a
  high-water mark, so this is the real number, not the sampled one. That
  leaves under 500MB of margin on a 3.9GB/no-swap box. A longer prompt
  (bigger prefill batch) or larger `--ctx` would push this higher; I'd
  keep `ctx` modest (256–512, as used here) and watch prompt length.
- At ~11.4s/token, this is not fast in any absolute sense — it's the
  floor for pure-NumPy, 1-core, no-BLAS-fp16-support, ~1.1GB-resident
  inference of a 1.5B model. Getting materially faster would need either
  more RAM (to use `f16`/`f32` properly) or actual SIMD dequant+matmul
  kernels (i.e., llama.cpp itself, or the sd_project fork's approach)
  — not something achievable in pure NumPy on this hardware.
- The sandbox had one unplanned full reset mid-session (uptime 0,
  processes gone, `/home/claude` intact) — same behavior your
  [[crash-safe-checkpointing]] work already found and worked around
  elsewhere. Background benchmark runs here used `setsid ... &`
  (plain `&` alone did not survive between tool calls) and logged
  progress incrementally to disk so a reset wouldn't lose partial results.

## Files

- `sessionllm/` — the full package, with the fixes
- `quant_mode.patch` — unified diff against the `sessionllm_fixed.zip`
  you uploaded (i.e., on top of `sessionllm_fixes.patch`, which was
  already applied)
- Not included: the reassembled `qwen2.5-coder-1.5b.gguf` (1.04GB,
  already yours) or the tokenizer.json (also already yours) — both only
  existed in this session's container, which doesn't persist, so you'll
  need to re-upload/re-split for a future session same as always.
