#!/usr/bin/env python3
"""sessionllm CLI.

    python3 -m sessionllm.cli info   model.gguf
    python3 -m sessionllm.cli run    model.gguf -p "hello" -n 64
    python3 -m sessionllm.cli chat   model.gguf -s "You are terse."
    python3 -m sessionllm.cli bench  model.gguf -n 32
"""
from __future__ import annotations

import argparse
import json
import sys
import time

from .engine import load
from .gguf import GGUFFile, TYPE_NAME


def cmd_info(a):
    if str(a.model).endswith(".gguf"):
        gg = GGUFFile(a.model)
        print(f"arch={gg.arch()} version={gg.version} tensors={len(gg.tensors)}")
        skip = ("tokenizer.ggml.tokens", "tokenizer.ggml.merges",
                "tokenizer.ggml.token_type", "tokenizer.ggml.scores")
        for k, v in gg.meta.items():
            if k in skip:
                print(f"  {k} = <{len(v)} entries>")
            else:
                print(f"  {k} = {v}")
        types = {}
        total = 0
        for t in gg.tensors.values():
            types[TYPE_NAME.get(t.ttype, t.ttype)] = types.get(
                TYPE_NAME.get(t.ttype, t.ttype), 0) + 1
            total += t.nbytes
        print(f"  tensor types: {types}  raw={total/1e6:.1f}MB")
        if a.verbose:
            for n, t in gg.tensors.items():
                print(f"    {n:44s} {str(t.shape):18s} "
                      f"{TYPE_NAME.get(t.ttype, t.ttype)}")
        return
    m = load(a.model, preload=False)
    print(m)


def _model(a):
    t0 = time.time()
    m = load(a.model, ctx=a.ctx, store=a.store)
    print(f"# loaded {m} in {time.time()-t0:.2f}s "
          f"({m.stats.get('weights_mb')}MB resident)", file=sys.stderr)
    return m


def _kw(a):
    return dict(max_tokens=a.n, temperature=a.temp, top_k=a.top_k,
                top_p=a.top_p, repeat_penalty=a.repeat_penalty, seed=a.seed,
                stop=a.stop or [])


def cmd_run(a):
    m = _model(a)
    prompt = a.prompt if a.prompt is not None else sys.stdin.read()
    out = m.generate(prompt, on_token=(lambda s: (sys.stdout.write(s),
                                                  sys.stdout.flush()))
                     if a.stream else None, **_kw(a))
    if not a.stream:
        sys.stdout.write(out)
    print()
    print(f"# {json.dumps(m.stats)}", file=sys.stderr)


def cmd_chat(a):
    m = _model(a)
    hist = []
    while True:
        try:
            line = input("> ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            break
        if not line or line in ("/quit", "/exit"):
            break
        if line == "/reset":
            hist.clear()
            continue
        hist.append({"role": "user", "content": line})
        out = m.chat(hist, system=a.system, **_kw(a))
        print(out.strip())
        print(f"# {json.dumps(m.stats)}", file=sys.stderr)
        hist.append({"role": "assistant", "content": out})


def cmd_bench(a):
    m = _model(a)
    prompt = a.prompt or ("the quick brown fox jumps over the lazy dog. " * 8)
    for trial in range(a.trials):
        t0 = time.time()
        m.generate(prompt, temperature=0.0, max_tokens=a.n)
        s = dict(m.stats)
        s["wall_s"] = round(time.time() - t0, 2)
        print(json.dumps(s))


def main(argv=None):
    p = argparse.ArgumentParser(prog="sessionllm")
    sub = p.add_subparsers(dest="cmd", required=True)

    def common(sp):
        sp.add_argument("model")
        sp.add_argument("--ctx", type=int, default=None)
        sp.add_argument("--store", choices=("f32", "f16", "quant"), default="f32")
        sp.add_argument("-n", type=int, default=128, help="max new tokens")
        sp.add_argument("--temp", type=float, default=0.7)
        sp.add_argument("--top-k", type=int, default=40)
        sp.add_argument("--top-p", type=float, default=0.95)
        sp.add_argument("--repeat-penalty", type=float, default=1.1)
        sp.add_argument("--seed", type=int, default=None)
        sp.add_argument("--stop", action="append")

    i = sub.add_parser("info")
    i.add_argument("model")
    i.add_argument("-v", "--verbose", action="store_true")
    i.set_defaults(fn=cmd_info)

    r = sub.add_parser("run")
    common(r)
    r.add_argument("-p", "--prompt", default=None)
    r.add_argument("--stream", action="store_true")
    r.set_defaults(fn=cmd_run)

    c = sub.add_parser("chat")
    common(c)
    c.add_argument("-s", "--system", default=None)
    c.set_defaults(fn=cmd_chat)

    b = sub.add_parser("bench")
    common(b)
    b.add_argument("-p", "--prompt", default=None)
    b.add_argument("--trials", type=int, default=3)
    b.set_defaults(fn=cmd_bench)

    a = p.parse_args(argv)
    a.fn(a)


if __name__ == "__main__":
    main()
