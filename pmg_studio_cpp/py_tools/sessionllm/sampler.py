"""Logit processing and sampling."""
from __future__ import annotations

from dataclasses import dataclass, field
import numpy as np


@dataclass
class SamplingParams:
    temperature: float = 0.7
    top_k: int = 40
    top_p: float = 0.95
    min_p: float = 0.0
    repeat_penalty: float = 1.1
    repeat_last_n: int = 64
    seed: int | None = None
    stop: list[str] = field(default_factory=list)
    max_tokens: int = 256


class Sampler:
    def __init__(self, p: SamplingParams):
        self.p = p
        self.rng = np.random.default_rng(p.seed)

    def __call__(self, logits: np.ndarray, history: list[int]) -> int:
        p = self.p
        logits = logits.astype(np.float32, copy=True)

        if p.repeat_penalty and p.repeat_penalty != 1.0 and history:
            recent = np.unique(np.asarray(history[-p.repeat_last_n:], dtype=np.int64))
            vals = logits[recent]
            logits[recent] = np.where(vals > 0, vals / p.repeat_penalty,
                                      vals * p.repeat_penalty)

        if p.temperature <= 0:
            return int(np.argmax(logits))
        logits /= p.temperature

        if p.top_k and 0 < p.top_k < logits.size:
            kth = np.partition(logits, -p.top_k)[-p.top_k]
            logits = np.where(logits < kth, -np.inf, logits)

        m = logits.max()
        probs = np.exp(logits - m, dtype=np.float32)
        probs /= probs.sum()

        if p.min_p > 0:
            probs = np.where(probs < p.min_p * probs.max(), 0.0, probs)
            probs /= probs.sum()

        if 0 < p.top_p < 1.0:
            order = np.argsort(-probs)
            cum = np.cumsum(probs[order])
            cut = int(np.searchsorted(cum, p.top_p) + 1)
            keep = order[:cut]
            mask = np.zeros_like(probs)
            mask[keep] = probs[keep]
            probs = mask / mask.sum()

        return int(self.rng.choice(probs.size, p=probs))
