"""Parity check: the original Python fx package vs the C++ port (tools/fx_check).
usage: python3 -I fx_parity.py <python source root> <fx_check binary> <work dir>
Writes a deterministic test signal, runs every case through both, prints max error / rms error per case."""
import json, subprocess, sys, types, pathlib
import numpy as np

root, binary, work = sys.argv[1], sys.argv[2], pathlib.Path(sys.argv[3])
work.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, root)
import fx                                        # the original package (fx/__init__.py)
# backbeat imports studio.music.fx.core at the top: alias it to the package's own core
for name in ("studio", "studio.music", "studio.music.fx"):
    sys.modules.setdefault(name, types.ModuleType(name))
sys.modules["studio.music.fx.core"] = fx.core
from fx import backbeat, polish

RATE, BPM = 44100, 92.0
n = int(RATE * 3.2)
t = np.arange(n) / RATE
rng = np.random.default_rng(5)
env = np.zeros(n)
for k in range(0, n, RATE // 2):                  # a hit every half second, decaying
    env[k:] += np.exp(-np.arange(n - k) / (0.12 * RATE))
sig_l = (0.4 * np.sin(2 * np.pi * 110 * t) + 0.25 * np.sin(2 * np.pi * 440 * t + 0.3)
         + 0.15 * np.sin(2 * np.pi * 3300 * t)) * np.minimum(env, 1.0) + 0.05 * rng.standard_normal(n)
sig_r = np.roll(sig_l, 37) * 0.8 + 0.03 * rng.standard_normal(n)
x = np.stack([sig_l, sig_r], axis=1)
x[int(2.6 * RATE):] = 0.0                         # a silent tail: the effects must ring into it, not crash
x.astype("<f8").tofile(work / "in.f64")

cases = [
    ("gain", [{"fx": "gain", "db_": -6}]), ("pan", [{"fx": "pan", "pos": 0.4}]),
    ("tremolo", [{"fx": "tremolo", "hz": 4, "depth": 0.7, "shape": "triangle"}]),
    ("tremolo_sync", [{"fx": "tremolo", "beats": 0.5, "depth": 0.5}]),
    ("autopan", [{"fx": "autopan", "beats": 2, "depth": 0.8}]),
    ("pump", [{"fx": "pump", "depth_db": 6, "release": 0.5}]),
    ("ride", [{"fx": "ride", "amount": 0.6, "window_s": 0.5}]),
    ("compressor", [{"fx": "compressor", "threshold_db": -24, "ratio": 4, "attack_ms": 5}]),
    ("limiter", [{"fx": "limiter", "threshold_db": -6}]),
    ("delay_beats", [{"fx": "delay", "beats": 0.75, "feedback": 0.4, "mix": 0.3, "pingpong": True}]),
    ("delay_slap", [{"fx": "delay", "ms": 110, "feedback": 0, "mix": 0.3, "damp_hz": 20000}]),
    ("chorus", [{"fx": "chorus", "voices": 3, "mix": 0.4}]),
    ("flanger", [{"fx": "flanger", "feedback": 0.6}]),
    ("vibrato", [{"fx": "vibrato", "hz": 5.5, "cents": 25}]),
] + [("dist_" + k, [{"fx": "distortion", "kind": k, "drive_db": 12, "mix": 0.8}]) for k in fx.distortion.KINDS] + [
    ("widen_comb", [{"fx": "widen", "method": "comb", "amount": 0.6}]),
    ("widen_haas", [{"fx": "widen", "method": "haas", "amount": 0.5}]),
    ("widen_ms", [{"fx": "widen", "method": "ms", "amount": 0.5}]),
    ("widen_auto", [{"fx": "widen"}]), ("mono_below", [{"fx": "mono_below", "hz": 150}]),
    ("tone", [{"fx": "tone", "low_cut_hz": 60, "high_cut_hz": 12000, "low_shelf_db": 3, "high_shelf_db": -2,
               "bell_db": 4, "bell_hz": 900, "bell_q": 2, "tilt_db": -1}]),
    ("chain", [{"fx": "compressor"}, {"fx": "chorus", "mix": 0.2}, {"fx": "delay", "beats": 0.5, "mix": 0.2},
               {"fx": "limiter"}]),
]
json.dump([{"name": a, "chain": b} for a, b in cases], open(work / "cases.json", "w"))
res = subprocess.run([binary, str(work / "cases.json"), str(work / "in.f64"), str(work / "cpp"), str(RATE), str(BPM)],
                     capture_output=True, text=True, timeout=600)
info = {d["name"]: d for d in map(json.loads, res.stdout.split("\n")[:-1])}
worst = 0.0
for name, chain in cases:
    y = fx.apply(x, RATE, chain, bpm=BPM, seed=1).astype(np.float64)
    c = np.fromfile(work / "cpp" / f"{name}.f64", "<f8").reshape(-1, 2)
    ref = max(1e-9, float(np.max(np.abs(y))))
    err = float(np.max(np.abs(y - c))) / ref
    worst = max(worst, err)
    print(f"{name:14s} max_err/peak {err:9.2e}  rms_py {np.sqrt(np.mean(y**2)):.4f} rms_cpp {np.sqrt(np.mean(c**2)):.4f}  {info[name].get('ms')} ms")
# polish + backbeat (not in the rack): direct calls on both sides are covered by plugin-level checks
print("worst", f"{worst:.2e}", "cpp rc", res.returncode, res.stderr[:300])

# ---- part 2: direct calls (exact) and seeded-noise effects (statistical: different RNG streams by design)
direct = [("exciter", "exciter", {"freq_hz": 3000, "drive_db": 12, "mix": 0.2}),
          ("transient", "transient", {"attack_db": 4, "sustain_db": -3}),
          ("choke_full", "choke", {"times": [0.5, 1.0, 1.5, 2.0], "depth_db": -18, "hold_s": 0.05, "release_s": 0.06}),
          ("choke_band", "choke", {"times": [0.5, 1.5], "depth_db": -12, "hold_s": 0.08, "release_s": 0.05, "band_hz": 130})]
stat = [("rev_" + k, [{"fx": "reverb", "kind": k, "mix": 0.5, "wet_only": True}]) for k in fx.reverb.KINDS] + [
        ("trem_sh", [{"fx": "tremolo", "hz": 6, "shape": "sh", "depth": 0.8}]),
        ("trem_drift", [{"fx": "tremolo", "hz": 3, "shape": "drift", "depth": 0.8}])]
json.dump([{"name": a, "direct": d, "kw": k} for a, d, k in direct] + [{"name": a, "chain": b} for a, b in stat],
          open(work / "cases2.json", "w"))
res = subprocess.run([binary, str(work / "cases2.json"), str(work / "in.f64"), str(work / "cpp"), str(RATE), str(BPM)],
                     capture_output=True, text=True, timeout=600)
info = {d["name"]: d for d in map(json.loads, res.stdout.split("\n")[:-1])}
for name, d, k in direct:
    if d == "exciter":
        y = polish.exciter(x, RATE, **k)
    elif d == "transient":
        y = polish.transient(x, RATE, **k)
    else:
        y = backbeat.choke(x.astype(np.float32), RATE, k["times"], k["depth_db"], k["hold_s"], k["release_s"], k.get("band_hz"))
    y = np.asarray(y, np.float64)
    c = np.fromfile(work / "cpp" / f"{name}.f64", "<f8").reshape(-1, 2)
    print(f"{name:14s} max_err/peak {float(np.max(np.abs(y - c))) / max(1e-9, float(np.max(np.abs(y)))):9.2e}  {info[name].get('ms')} ms")

def edc(z):                                       # energy decay (dB) over the tail after the input stops
    e = np.cumsum((z[::-1] ** 2).sum(axis=1))[::-1]
    return 10 * np.log10(e / e[0] + 1e-30)
stop = int(2.6 * RATE)
for name, chain in stat:
    y = fx.apply(x, RATE, chain, bpm=BPM, seed=1).astype(np.float64)
    c = np.fromfile(work / "cpp" / f"{name}.f64", "<f8").reshape(-1, 2)
    ry, rc = np.sqrt(np.mean(y ** 2)), np.sqrt(np.mean(c ** 2))
    line = f"{name:14s} rms py {ry:.4f} cpp {rc:.4f} ratio {rc / ry:.3f}"
    if name.startswith("rev"):
        ey, ec = edc(y[stop:]), edc(c[stop:])
        k = min(len(ey), len(ec)) - 1
        t20 = lambda e: (np.argmax(e < -20) or k) / RATE   # noqa: E731
        sy, sc = np.abs(np.fft.rfft(y[:, 0])), np.abs(np.fft.rfft(c[:, 0]))
        f = np.fft.rfftfreq(len(y), 1 / RATE)
        cy, cc = (f * sy).sum() / sy.sum(), (f * sc).sum() / sc.sum()
        line += f"  t-20dB py {t20(ey):.3f}s cpp {t20(ec):.3f}s  centroid py {cy:.0f} cpp {cc:.0f} Hz  width py {fx.stereo.width_db(y):.1f} cpp {fx.stereo.width_db(c):.1f}"
    print(line, f"{info[name].get('ms')} ms")
print("cpp rc", res.returncode, res.stderr[:300])
