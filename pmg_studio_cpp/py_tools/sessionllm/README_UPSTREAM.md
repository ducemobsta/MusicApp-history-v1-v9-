# sessionllm

Dependency-free (numpy-only) inference engine for **GGUF** and **safetensors**
models, built to run inside this sandbox. Architectures: **gpt2**, **qwen2**.

No torch, no llama.cpp, no network. Weights are mmapped; dequant is vectorized.

## Use

```python
from sessionllm import load

m = load("qwen2-0_5b-instruct-q4_k_m.gguf", ctx=2048)
print(m.generate("list three files", max_tokens=64, temperature=0.0))
print(m.chat([{"role": "user", "content": "summarize this"}],
             system="You are a terse tool-calling assistant."))
print(m.stats)   # {'prompt_tokens':..,'gen_tokens':..,'prefill_s':..,'tok_per_s':..}
```

CLI:

```
python3 -m sessionllm.cli info  model.gguf [-v]
python3 -m sessionllm.cli run   model.gguf -p "hello" -n 64 --stream --temp 0
python3 -m sessionllm.cli chat  model.gguf -s "You are terse."
python3 -m sessionllm.cli bench model.gguf -n 32 --trials 3
python3 -m sessionllm.tests          # 31 self-tests, no downloads needed
```

Safetensors: pass the **directory** (needs `config.json` + `tokenizer.json`
or `vocab.json`+`merges.txt`). Sharded repos resolve via
`model.safetensors.index.json`.

## Supported

| format | types |
|---|---|
| GGUF | F32, F16, BF16, Q4_0, Q4_1, Q5_0, Q5_1, Q8_0, Q2_K, Q4_K, Q5_K, Q6_K |
| safetensors | F32, F16, BF16, F64, int/bool |

Not implemented: Q3_K, IQ* (i-quants), Q8_K. `info` reports the tensor types in
a file before you try to load it.

Tokenizer: byte-level BPE from `tokenizer.json`, `vocab.json`+`merges.txt`, or
GGUF-embedded vocab/merges. Special tokens are split out before BPE, so ChatML
(`<|im_start|>`) round-trips.

## Measured in this sandbox (1 core, 3 GB RAM)

| model | store | resident | prefill | decode |
|---|---|---|---|---|
| gpt2 124M-class, Q8_0 file | f32 | 595 MB | 260 tok/s | 33 tok/s |
| qwen2 0.5B-class, Q4_K file | f32 | 2.4 GB | 140 tok/s | 8.9 tok/s |
| qwen2 0.5B-class, Q4_K file | f16 | 1.2 GB | 88 tok/s | 1.6 tok/s |

`store="f32"` dequantizes once into RAM and hits BLAS directly — always prefer
it when the model fits. `store="f16"` halves resident memory but casts per
matmul, ~5x slower. Real Qwen2-0.5B has a 151936-token vocab (+0.5 GB over the
table above), so on a 3 GB box use `store="f16"`, or a 124M-class model, if
you want headroom for the rest of the session.

## Correctness

`python3 -m sessionllm.tests` builds synthetic gpt2/qwen2 models in both
formats and checks:

- quant round-trip error per type (Q8_0 0.4%, Q6_K 1.6%, Q4_K 4.8%, Q4_0 7.6%)
- safetensors vs GGUF logits: bit-identical
- quantized vs F32 logits: Q8_0 0.8%, Q6_K 3%, Q4_K 12% max relative
- KV-cache decode == full prefill (2e-7)
- chunked prefill == single-shot
- a **separately written naive reference** (explicit per-head loops,
  `rotate_half` RoPE, explicit `repeat_kv`) matches the optimized path to 3e-7
- greedy and seeded sampling determinism

Caveat: no pretrained weights were available offline, so tests validate the
math and the container formats, not a byte-comparison against llama.cpp output
on a real checkpoint. First real model you load, run
`cli run --temp 0` and eyeball the continuation.

## Layout

```
sessionllm/
  gguf.py            GGUF v1-v3 reader + vectorized dequantizers
  safetensors_np.py  mmap safetensors reader (single + sharded)
  tokenizer.py       byte-level BPE (gpt2 / qwen2 patterns, specials)
  models.py          GPT2 + Qwen2 forward, RoPE, GQA, KV cache
  sampler.py         temp / top-k / top-p / min-p / repeat penalty
  engine.py          name mapping, lazy weights, load(), generate(), chat()
  reference.py       naive reference forwards (test oracle)
  synth.py           synthetic model writer + llama.cpp-layout quantizers
  tests.py           self-test suite
  cli.py             info / run / chat / bench
```

Weight convention: every 2-D weight is normalized to `[out, in]`, `y = x @ W.T`.
GPT-2 Conv1D weights are transposed at load; GGUF `ne=[in,out]` already lands
as `[out,in]` in numpy.
