"""Run the original Python mood.check on a wav, for C++ parity checks.
usage: python3 -I py_mood.py <python source root> <wav> <request> [bpm]"""
import json, sys, wave
import numpy as np
root, wav, req = sys.argv[1], sys.argv[2], sys.argv[3]
bpm = float(sys.argv[4]) if len(sys.argv) > 4 else None
sys.path.insert(0, root)
from pmg_dsp import mood
with wave.open(wav, "rb") as w:
    sr, ch, n = w.getframerate(), w.getnchannels(), w.getnframes()
    a = np.frombuffer(w.readframes(n), dtype="<i2").astype(float) / 32768.0
x = a.reshape(-1, ch) if ch > 1 else np.stack([a, a], 1)   # (n, 2) like the original
r = mood.check(x, req, sr=sr, bpm=bpm)
print(json.dumps({"dims": r["dims"], "fit": r["fit"], "ok": r["ok"], "features": r["features"]}, sort_keys=True, indent=1))
