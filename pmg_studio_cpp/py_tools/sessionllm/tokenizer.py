"""Byte-level BPE tokenizer (GPT-2 / Qwen2 / SmolLM family).

Sources supported:
  * HF tokenizer.json           (vocab + merges + added_tokens)
  * vocab.json + merges.txt     (classic GPT-2 layout)
  * GGUF metadata               (tokenizer.ggml.tokens / .merges / .token_type)
"""
from __future__ import annotations

import json
import pathlib
import re
import unicodedata
import numpy as np

def _other_numbers() -> str:
    """Regex-class body for chars in Unicode categories Nl/No (superscripts, fractions, circled digits...).
    PCRE's \\p{N} covers them; stdlib `re` \\d covers only Nd, and \\w lumps them in with letters."""
    import unicodedata
    out, start, prev = [], None, None
    for cp in range(0x20000):
        if unicodedata.category(chr(cp)) in ("Nl", "No"):
            if start is None:
                start = cp
            prev = cp
        elif start is not None and cp - 1 == prev:
            out.append((start, prev)); start = None
    if start is not None:
        out.append((start, prev))
    return "".join(f"\\U{a:08x}" if a == b else f"\\U{a:08x}-\\U{b:08x}" for a, b in out)


_NX = _other_numbers()
# GPT-2's split ('s|'t|..| ?\p{L}+| ?\p{N}+| ?[^\s\p{L}\p{N}]+|\s+(?!\S)|\s+) in stdlib `re`. The old ASCII
# translation (' ?[A-Za-z]+| ?\d+| ?[^\s\w]+') matched neither "_" nor non-ASCII letters, so findall silently
# DROPPED them ("no_matches" -> "nomatches"). The fix is the one the user's sessionllm orchestrator build made.
GPT2_PAT = re.compile(
    r"'s|'t|'re|'ve|'m|'ll|'d| ?[^\W\d_" + _NX + r"]+| ?[\d" + _NX + r"]+| ?(?:[^\s\w]|_)+"
    r"|\s+(?!\S)|\s+")
# SmolLM (tokenizer.ggml.pre = "smollm"): every digit on its own (HF Digits(individual_digits=True)), then GPT-2's
# split on the rest -- so " 2026" is " ", "2", "0", "2", "6".
SMOLLM_PAT = re.compile(
    r"'s|'t|'re|'ve|'m|'ll|'d| ?[^\W\d_" + _NX + r"]+|[\d" + _NX + r"]| ?(?:[^\s\w]|_)+"
    r"|\s+(?!\S)|\s+")
QWEN_PAT = re.compile(
    # Qwen2 pretokenizer, translated from PCRE to stdlib `re`:
    #   \\p{L} ~ [^\\W\\d_<Nl/No>]   \\p{N} ~ [\\d<Nl/No>]   ('_' is NOT a letter; one digit per chunk)
    r"(?i:'s|'t|'re|'ve|'m|'ll|'d)|(?:[^\r\n\w]|_)?[^\W\d_" + _NX + r"]+|[\d" + _NX + r"]"
    r"| ?(?:[^\s\w]|_)+[\r\n]*|\s*[\r\n]+|\s+(?!\S)|\s+")


#: tokenizer.ggml.pre -> the split a GGUF declares; it wins over the architecture guess (a qwen2-arch file may carry
#: a GPT-2-style BPE, as the Jev session model does, and a llama-arch file names its own: SmolLM's "smollm")
PRE_PATTERNS = {"gpt-2": GPT2_PAT, "gpt2": GPT2_PAT, "default": GPT2_PAT, "qwen2": QWEN_PAT, "smollm": SMOLLM_PAT}


def bytes_to_unicode():
    bs = (list(range(ord("!"), ord("~") + 1)) + list(range(ord("¡"), ord("¬") + 1))
          + list(range(ord("®"), ord("ÿ") + 1)))
    cs = bs[:]
    n = 0
    for b in range(256):
        if b not in bs:
            bs.append(b)
            cs.append(256 + n)
            n += 1
    return dict(zip(bs, (chr(c) for c in cs)))


BYTE_ENC = bytes_to_unicode()
BYTE_DEC = {v: k for k, v in BYTE_ENC.items()}


class BPETokenizer:
    def __init__(self, vocab, merges, specials=None, pattern=None, model="gpt2"):
        self.vocab = vocab                                  # token str -> id
        self.inv = {i: t for t, i in vocab.items()}
        self.ranks = {tuple(m): i for i, m in enumerate(merges)}
        self.specials = dict(specials or {})
        self.pat = pattern or (QWEN_PAT if model == "qwen2" else GPT2_PAT)
        self._cache = {}
        self.eos_id = None
        self.bos_id = None
        self.nfc = False                                    # tokenizer.json normalizer == NFC
        if self.specials:
            esc = sorted(self.specials, key=len, reverse=True)
            self._special_rx = re.compile("(" + "|".join(re.escape(s) for s in esc) + ")")
        else:
            self._special_rx = None

    # ------------------------------------------------------------- loading --
    @classmethod
    def from_dir(cls, path, model="gpt2"):
        p = pathlib.Path(path)
        p = p if p.is_dir() else p.parent
        tj = p / "tokenizer.json"
        if tj.exists():
            return cls.from_tokenizer_json(tj, model=model)
        vj, mf = p / "vocab.json", p / "merges.txt"
        if vj.exists() and mf.exists():
            vocab = json.loads(vj.read_text())
            merges = [tuple(l.split()) for l in mf.read_text().splitlines()
                      if l and not l.startswith("#") and len(l.split()) == 2]
            return cls(vocab, merges, model=model)
        raise FileNotFoundError(f"no tokenizer files under {p}")

    @classmethod
    def from_tokenizer_json(cls, path, model="gpt2"):
        d = json.loads(pathlib.Path(path).read_text())
        m = d["model"]
        vocab = m["vocab"]
        merges = [tuple(x.split()) if isinstance(x, str) else tuple(x)
                  for x in m.get("merges", [])]
        specials = {a["content"]: a["id"] for a in d.get("added_tokens", [])}
        for t, i in specials.items():
            vocab.setdefault(t, i)
        tk = cls(vocab, merges, specials, model=model)
        nz = d.get("normalizer") or {}
        kinds = [nz.get("type")] + [x.get("type") for x in nz.get("normalizers", [])]
        tk.nfc = "NFC" in kinds
        return tk

    @classmethod
    def from_gguf(cls, gg, model="gpt2"):
        toks = gg.get("tokenizer.ggml.tokens")
        if not toks:
            raise ValueError("gguf has no embedded tokenizer")
        vocab = {t: i for i, t in enumerate(toks)}
        merges = [tuple(x.split()) for x in gg.get("tokenizer.ggml.merges", [])
                  if len(x.split()) == 2]
        ttype = gg.get("tokenizer.ggml.token_type") or []
        specials = {t: i for i, t in enumerate(toks)
                    if i < len(ttype) and ttype[i] in (3, 4)}
        tk = cls(vocab, merges, specials, pattern=PRE_PATTERNS.get(gg.get("tokenizer.ggml.pre") or ""), model=model)
        tk.eos_id = gg.get("tokenizer.ggml.eos_token_id")
        tk.bos_id = gg.get("tokenizer.ggml.bos_token_id")
        return tk

    # ------------------------------------------------------------ encoding --
    def _bpe(self, word: str) -> list[str]:
        if word in self._cache:
            return self._cache[word]
        parts = list(word)
        while len(parts) > 1:
            best, bi = None, None
            for i in range(len(parts) - 1):
                r = self.ranks.get((parts[i], parts[i + 1]))
                if r is not None and (best is None or r < best):
                    best, bi = r, i
            if bi is None:
                break
            parts[bi:bi + 2] = [parts[bi] + parts[bi + 1]]
        self._cache[word] = parts
        return parts

    def _encode_chunk(self, text: str) -> list[int]:
        out = []
        for piece in self.pat.findall(text):
            enc = "".join(BYTE_ENC[b] for b in piece.encode("utf-8"))
            for tok in self._bpe(enc):
                idx = self.vocab.get(tok)
                if idx is None:                      # fall back to bytes
                    for ch in tok:
                        j = self.vocab.get(ch)
                        if j is not None:
                            out.append(j)
                else:
                    out.append(idx)
        return out

    def encode(self, text: str, allow_special=True) -> list[int]:
        if self.nfc:
            text = unicodedata.normalize("NFC", text)
        if not (allow_special and self._special_rx):
            return self._encode_chunk(text)
        out = []
        for part in self._special_rx.split(text):
            if not part:
                continue
            if part in self.specials:
                out.append(self.specials[part])
            else:
                out.extend(self._encode_chunk(part))
        return out

    def decode(self, ids) -> str:
        buf = bytearray()
        for i in ids:
            t = self.inv.get(int(i))
            if t is None:
                continue
            if t in self.specials:
                buf.extend(t.encode("utf-8"))
                continue
            buf.extend(BYTE_DEC.get(c, ord(c) & 0xFF) for c in t)
        return buf.decode("utf-8", "replace")

    def __len__(self):
        return len(self.vocab)
