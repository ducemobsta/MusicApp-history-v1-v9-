"""Parity: the original Python performers vs build_dev/perform_check (JSON lines).
usage: python3 -I perform_parity.py <python source root> <perform_check binary> [kind ...]"""
import json, subprocess, sys, types
root, binary = sys.argv[1], sys.argv[2]
kinds = sys.argv[3:] or ["drums"]
sys.path.insert(0, root)
# the perform/compose packages import each other as studio.music.*: map those names onto the source folders
import importlib
for name in ("studio", "studio.music"):
    sys.modules.setdefault(name, types.ModuleType(name))
def alias(pkg):
    m = importlib.import_module(pkg)
    sys.modules["studio.music." + pkg] = m
    setattr(sys.modules["studio.music"], pkg, m)
    return m
alias("perform"); alias("compose")
from perform import drum_engine as D

reqs, refs = [], []
if "drums" in kinds:
    SECS = [
        [{"name": "intro", "bars": 4, "start": 0, "energy": 2, "occ": 0}, {"name": "verse", "bars": 8, "start": 4, "energy": 3, "occ": 0},
         {"name": "chorus", "bars": 8, "start": 12, "energy": 5, "occ": 0}, {"name": "verse", "bars": 8, "start": 20, "energy": 4, "occ": 1},
         {"name": "hook", "bars": 4, "start": 28, "energy": 6, "occ": 0}, {"name": "outro", "bars": 4, "start": 32, "energy": 1, "occ": 0}],
        [{"name": "verse", "bars": 16, "start": 0, "energy": 4, "occ": 0}, {"name": "drop", "bars": 8, "start": 16, "energy": 5, "occ": 0}],
    ]
    for fam in D.FAMILIES:
        for seed in (1, 7, 123456, 2**31 + 11):
            for cx in (0.15, 0.5, 0.9):
                for bpm in (86.0, 140.0):
                    for si, secs in enumerate(SECS):
                        reqs.append({"kind": "drums", "family": fam, "bpm": bpm, "complexity": cx, "seed": seed, "sections": secs})
                        p = D.plan(fam, secs, bpm, cx, seed)
                        refs.append({"notes": [list(n) for n in p.notes()], "describe": p.describe()})
res = subprocess.run([binary], input="\n".join(json.dumps(r) for r in reqs) + "\n", capture_output=True, text=True, timeout=600)
outs = [json.loads(l) for l in res.stdout.splitlines()]
bad = 0
for q, ref, out in zip(reqs, refs, outs):
    if not out.get("ok"):
        bad += 1; print("ERR", q["family"], out.get("error")); continue
    a = [tuple(n) for n in ref["notes"]]
    b = [tuple(n) for n in out["notes"]]
    same = len(a) == len(b) and all(x[2:] == y[2:] and abs(x[0] - y[0]) < 1e-9 and abs(x[1] - y[1]) < 1e-9 for x, y in zip(a, b))
    if not same or ref["describe"] != out["describe"]:
        bad += 1
        if bad <= 5:
            k = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
            print("DIFF", q["family"], q["seed"], q["complexity"], q["bpm"], len(a), len(b), "first at", k, a[k:k+2], b[k:k+2])
            if ref["describe"] != out["describe"]: print("  describe", ref["describe"], out["describe"])
print(f"{len(reqs)} cases, {bad} differ, {sum(len(r['notes']) for r in refs)} notes compared; rc {res.returncode} {res.stderr[:200]}")

# ---------------------------------------------------------------------------------------------- guitar + subbass
if "guitar" in kinds:
    from perform import guitar as G, subbass as SB
    import random as _random
    class Ch:
        def __init__(s, degree, root, tones, tonic, start):
            s.degree, s.root, s.tones, s.start = degree, root, tones, start
            s.pcs = {(tonic + t) % 12 for t in tones}
    class Comp:
        def __init__(s, q):
            s.tonic, s.family, s.end_beat = q["tonic"], q["family"], q["end_beat"]
            s.chords = [Ch(c["degree"], c["root"], c["tones"], s.tonic, c["start"]) for c in q["chords"]]
        def chord_at(s, beat):
            lo, hi = 0, len(s.chords) - 1
            while lo < hi:
                mid = (lo + hi + 1) // 2
                if s.chords[mid].start <= beat + 1e-6: lo = mid
                else: hi = mid - 1
            return s.chords[lo]
    PROG = [(0, 0, [0, 4, 7, 11]), (5, 9, [9, 12, 16, 19]), (1, 2, [2, 5, 9, 12]), (4, 7, [7, 11, 14, 17]),
            (6, 11, [11, 14, 17, 21]), (3, 5, [5, 9, 12])]
    greqs, grefs = [], []
    for tonic in (0, 5, 10):
        for fam in list(G.STYLE) + ["unknown"]:
            chords = [{"start": 4.0 * i, "degree": d, "root": r, "tones": t} for i, (d, r, t) in enumerate(PROG * 3)]
            rng0 = _random.Random(tonic * 31 + len(fam))
            notes = sorted((round(b * 0.5, 4), 0.5, 48 + rng0.randrange(30), 60 + rng0.randrange(50)) for b in range(140))
            chord_notes = [(4.0 * i + o, 1.0, 48 + t + tonic, 80) for i, (d, r, ts) in enumerate(PROG * 3) for o in (0.0, 2.0) for t in ts]
            for part, ns in (("line", notes), ("chords", sorted(chord_notes))):
                for cx in (0.3, 0.6, 0.8, 0.95):
                    for seed in (3, 99):
                        q = {"kind": "guitar", "fn": "techniques", "tonic": tonic, "family": fam, "end_beat": 72.0,
                             "chords": chords, "notes": [list(n) for n in ns], "part": part, "cx": cx, "seed": seed}
                        out_n, used = G.techniques(Comp(q), "guitar", list(ns), part, cx, _random.Random(seed))
                        greqs.append(q); grefs.append({"notes": [list(n) for n in out_n], "used": used})
    for args in ([0, 0.0, 4.0, 0.25, 2, 64], [7, 1.0, 3.0, 0.5, 3, 60], [11, 0.0, 8.0, 0.25, 2, 64]):
        greqs.append({"kind": "guitar", "fn": "triad_pair_line", "args": args}); grefs.append({"line": [list(x) for x in G.triad_pair_line(*args)]})
    for q in ("maj7", "m7", "dom7", "m7b5", "major"):
        args = [4, q, 0.0, 4.0, 0.25, 64]
        greqs.append({"kind": "guitar", "fn": "superimposed", "args": args}); grefs.append({"line": [list(x) for x in G.superimposed(*args)]})
    for args in ([7, 0.0, 4.0, 0.25, 64], [2, 2.0, 2.0, 1 / 3, 60]):
        greqs.append({"kind": "guitar", "fn": "altered_run", "args": args}); grefs.append({"line": [list(x) for x in G.altered_run(*args)]})
    for pcs in ([0, 4, 7], [2, 5, 9, 0], [1, 6]):
        greqs.append({"kind": "guitar", "fn": "sweep", "args": [pcs, 0.0, 2.0, 1 / 6]}); grefs.append({"line": [list(x) for x in G.sweep(pcs, 0.0, 2.0, 1 / 6)]})
        greqs.append({"kind": "guitar", "fn": "tapping", "args": [pcs, 2, 0.0, 2.0, 1 / 6, 60]}); grefs.append({"line": [list(x) for x in G.tapping(pcs, 2, 0.0, 2.0, 1 / 6, 60)]})
        greqs.append({"kind": "guitar", "fn": "harp_harmonics", "args": [[60 + p for p in pcs], 0.0, 2.0, 1 / 3]}); grefs.append({"line": [list(x) for x in G.harp_harmonics([60 + p for p in pcs], 0.0, 2.0, 1 / 3)]})
        greqs.append({"kind": "guitar", "fn": "hybrid", "args": [[48 + p for p in pcs], 0.0, 2.0]}); grefs.append({"line": [list(x) for x in G.hybrid([48 + p for p in pcs], 0.0, 2.0)]})
    rs = _random.Random(4)
    for trial in range(60):
        ns = [(float(i), 0.5, rs.randrange(10, 70), 90) for i in range(rs.randrange(1, 12))]
        greqs.append({"kind": "guitar", "fn": "fit_sub", "notes": [list(n) for n in ns]})
        o, rep = SB.fit_sub(ns); grefs.append({"notes": [list(n) for n in o], "report": rep})
    res = subprocess.run([binary], input="\n".join(json.dumps(r) for r in greqs) + "\n", capture_output=True, text=True, timeout=600)
    gouts = [json.loads(l) for l in res.stdout.splitlines()]
    def close(a, b):
        if isinstance(a, (list, tuple)) and isinstance(b, (list, tuple)):
            return len(a) == len(b) and all(close(x, y) for x, y in zip(a, b))
        if isinstance(a, dict) and isinstance(b, dict):
            return a.keys() == b.keys() and all(close(a[k], b[k]) for k in a)
        if isinstance(a, (int, float)) and isinstance(b, (int, float)):
            return abs(a - b) < 1e-9
        return a == b
    gbad = 0
    for q, ref, out in zip(greqs, grefs, gouts):
        out = {k: v for k, v in out.items() if k != "ok"}
        if not close(ref, out):
            gbad += 1
            if gbad <= 4: print("GDIFF", q["fn"], q.get("family"), q.get("part"), q.get("cx"), json.dumps(ref)[:300], "\n   ", json.dumps(out)[:300])
    print(f"guitar/subbass: {len(greqs)} cases, {gbad} differ; rc {res.returncode} {res.stderr[:200]}")

# ---------------------------------------------------------------------------------------------- forms + piano
def _close(a, b):
    """Deep compare of JSON-like values: floats within 1e-9, everything else equal."""
    if isinstance(a, bool) or isinstance(b, bool):
        return a == b
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return abs(a - b) < 1e-9
    if isinstance(a, (list, tuple)) and isinstance(b, (list, tuple)):
        return len(a) == len(b) and all(_close(x, y) for x, y in zip(a, b))
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(_close(a[k], b[k]) for k in a)
    return a == b

def _first_diff(a, b, path=""):
    if isinstance(a, dict) and isinstance(b, dict):
        for k in sorted(set(a) | set(b)):
            if k not in a or k not in b: return f"{path}.{k} missing"
            d = _first_diff(a[k], b[k], f"{path}.{k}")
            if d: return d
        return None
    if isinstance(a, (list, tuple)) and isinstance(b, (list, tuple)):
        for i, (x, y) in enumerate(zip(a, b)):
            d = _first_diff(x, y, f"{path}[{i}]")
            if d: return d
        return None if len(a) == len(b) else f"{path} len {len(a)} vs {len(b)}"
    return None if _close(a, b) else f"{path}: {a!r} vs {b!r}"

def _run(reqs):
    r = subprocess.run([binary], input="\n".join(json.dumps(q) for q in reqs) + "\n", capture_output=True, text=True, timeout=1800)
    return [json.loads(l) for l in r.stdout.splitlines()], r

if "forms" in kinds or "piano" in kinds:
    from compose import forms as F
    from perform import piano as P
    import os, tempfile, zlib
    def piece_json(pc):
        return {"form": pc.form, "key": pc.key.name(), "bpm": pc.bpm, "meter": pc.meter, "bars": pc.bars,
                "rh": [list(n) for n in pc.rh], "lh": [list(n) for n in pc.lh],
                "sections": [dict(s) for s in pc.sections], "chords": [list(c) for c in pc.chords]}
    base = []
    for key in ("C", "a minor", "F#m", "Eb major", "B", "g minor"):
        for seed in (1, 2, 7, 42, 1009, 2**33 + 5):
            for form in F.FORMS:
                variants = [{}]
                if form == "sonata":
                    variants = [{"harmony": h, "tonality": t} for h in F.HARMONIES for t in F.TONALITIES]
                elif form == "fugue":
                    variants = [{"harmony": h, "answer": a} for h in F.HARMONIES for a in F.ANSWERS]
                for v in variants:
                    base.append(dict({"form": form, "key": key, "bpm": 112.0, "seed": seed}, **v))
    def make_py(q):
        return F.make(q["form"], F.parse_key(q["key"]), q["bpm"], q["seed"], q.get("harmony", "tertian"),
                      q.get("tonality", "tonal"), q.get("answer", "tonal"))
    if "forms" in kinds:
        reqs = [dict(q, kind="forms") for q in base]
        outs, res = _run(reqs)
        bad = 0
        for q, out in zip(reqs, outs):
            ref = json.loads(json.dumps(piece_json(make_py(q))))
            if not out.get("ok") or not _close(ref, out["piece"]):
                bad += 1
                if bad <= 5: print("FORMS DIFF", q, out.get("error") or _first_diff(ref, out["piece"]))
        print(f"forms: {len(reqs)} cases, {bad} differ; rc {res.returncode} {res.stderr[:200]}")
    if "piano" in kinds:
        reqs = []
        for i, q in enumerate(base):
            if i % 3: continue
            for cx, touch, inst, stretch in ((0.6, "normal", "grand", True), (0.3, "light", "upright", False),
                                             (0.95, "heavy", "grand", True)):
                reqs.append(dict(q, kind="piano", cx=cx, touch=touch, instrument=inst, stretch=stretch, perf_seed=q["seed"] * 3 + 1))
        outs, res = _run(reqs)
        bad = 0
        tmpd = tempfile.mkdtemp()
        for q, out in zip(reqs, outs):
            perf = P.perform(make_py(q), q["bpm"], q["cx"], q["touch"], q["perf_seed"], q["instrument"], q["stretch"])
            path = os.path.join(tmpd, "p.mid")
            P.write_midi(path, perf)
            midi = open(path, "rb").read()
            ref = {"tracks": [], "tempo": [list(t) for t in perf["tempo"]], "techniques": perf["techniques"],
                   "seconds": perf["seconds"], "rubato": perf["rubato"]}
            for t in perf["tracks"]:
                x = {"name": t["name"], "channel": t["channel"], "program": t["program"],
                     "notes": [list(n) for n in t["notes"]], "cc": [list(c) for c in t["cc"]]}
                if t.get("sysex"): x["sysex"] = [[tk, sx.hex()] for tk, sx in t["sysex"]]
                if t.get("rpn_tuning"): x["rpn_tuning"] = True
                ref["tracks"].append(x)
            ok = out.get("ok") and _close(ref, out["perf"]) and out["midi_len"] == len(midi) and out["midi_crc"] == zlib.crc32(midi)
            if not ok:
                bad += 1
                if bad <= 5:
                    print("PIANO DIFF", q, out.get("error") or _first_diff(ref, out["perf"]), out.get("midi_len"), len(midi))
        print(f"piano: {len(reqs)} cases, {bad} differ; rc {res.returncode} {res.stderr[:200]}")

# ---------------------------------------------------------------------------------------------- idioms
if "idioms" in kinds:
    from perform import idioms as I
    import random as _r
    def cb(q):
        scale = {(q["tonic"] + s) % 12 for s in q["steps"]}
        chords = q["chords"]
        def pcs_at(b):
            s = set(scale)
            for st, root in reversed(chords):
                if st <= b + 1e-6:
                    s.add(root % 12); break
            return s
        def root_at(b):
            for st, root in reversed(chords):
                if st <= b + 1e-6: return root
            return None
        return pcs_at, root_at
    def ref_of(q):
        pr = I.P.get(q.get("profile", "piano"))
        rng = _r.Random(q["seed"])
        notes = [tuple(n) for n in q.get("notes", [])]
        pcs_at, root_at = cb(q)
        fn = q["fn"]
        if fn == "ladder":
            return {"ladder": I.ladder(pr, q["bpm"]), "finest": I.finest(pr, q["bpm"]), "finest_burst": I.finest(pr, q["bpm"], True),
                    "flow": [list(x) for x in I.flow(pr, q["bpm"], q["length"], q["cx"], rng)]}
        if fn == "limit_chord":
            ps = q["pitches"]
            return {"limit": I.limit_chord(ps, pr), "guitar": I.guitar_voicing(ps), "bowed": I.bowed_stop(ps, [55, 62, 69, 76]),
                    "hands": I.hand_reach(ps, pr)}
        if fn == "playable":
            n, rep = I.playable(notes, pr, q["bpm"], q.get("range"), q.get("tune", False))
        elif fn == "line":
            kw = {"sings": q.get("sings", False), "style": q.get("style", "")}
            if "seed_of" in q: kw["seed_of"] = lambda b, base=q["seed_of"]: base + int(b * 1000)
            if "gaps_ok_after" in q: kw["gaps_ok"] = lambda b, x=q["gaps_ok_after"]: b >= x
            n, rep = I.embellish_line(notes, pr, q["bpm"], q["cx"], pcs_at, rng, **kw)
        elif fn == "chords":
            n, rep = I.embellish_chords(notes, pr, q["bpm"], q["cx"], q["chord_starts"], rng)
        elif fn == "bass":
            n, rep = I.embellish_bass(notes, pr, q["bpm"], q["cx"], q["chord_starts"], root_at, pcs_at, rng, q["phrase_ends"])
        elif fn == "arp":
            n, rep = I.embellish_arp(notes, pr, q["bpm"], q["cx"], rng)
        elif fn == "pad":
            n, rep = I.suspend_pad(notes, q["cx"], [], pcs_at, rng)
        elif fn == "describe":
            return {"describe": json.loads(json.dumps(I.describe(q["profile"], q["bpm"]), default=list))}
        elif fn == "check_score":
            return {"check": I.check_score(q["score"])}
        return {"notes": [list(x) for x in n], "report": rep}

    g = _r.Random(2024)
    MAJ, MIN = [0, 2, 4, 5, 7, 9, 11], [0, 2, 3, 5, 7, 8, 10]
    def line_notes(lo, hi, n=40, unit=0.5):
        out, t, p = [], 0.0, (lo + hi) // 2
        for _ in range(n):
            d = g.choice([unit, unit, 2 * unit, 1.0, 1.5, 2.0, 4.0])
            p = max(lo, min(hi, p + g.choice([-4, -2, -1, 1, 2, 3, 5])))
            out.append([round(t, 4), d, p, g.randrange(50, 120)])
            t += d + g.choice([0, 0, 0, 0.25, 0.5, 1.0, 1.5, 2.5])
        return out
    def chord_notes(lo, n=16):
        out = []
        for i in range(n):
            t = i * 2.0 + g.choice([0, 0, 0.5])
            root = lo + g.randrange(12)
            for iv in g.choice([[0, 4, 7], [0, 3, 7, 10], [0, 4, 7, 11, 14], [0, 7, 12, 16, 19, 24], [0, 5, 10, 15]]):
                out.append([t, g.choice([1.0, 2.0, 4.0]), root + iv, g.randrange(40, 110)])
        g.shuffle(out)
        return out
    reqs = []
    pids = list(I.P)
    for pid in pids:
        for bpm in (72.0, 120.0, 168.0):
            reqs.append({"kind": "idioms", "fn": "describe", "profile": pid, "bpm": bpm, "seed": 1, "tonic": 0, "steps": MAJ, "chords": []})
            for cx in (0.1, 0.4, 0.7, 0.95):
                for seed in (3, 77):
                    tonic = g.randrange(12); steps = g.choice([MAJ, MIN])
                    chords = [[4.0 * i, 36 + (tonic + g.choice([0, 5, 7, 9, 2])) % 12] for i in range(24)]
                    base = {"kind": "idioms", "profile": pid, "bpm": bpm, "cx": cx, "seed": seed, "tonic": tonic, "steps": steps, "chords": chords}
                    reqs.append(dict(base, fn="ladder", length=g.choice([2.0, 3.5, 6.0])))
                    reqs.append(dict(base, fn="limit_chord", pitches=[n[2] for n in chord_notes(40, 1)] + [g.randrange(30, 90) for _ in range(g.randrange(0, 5))]))
                    reqs.append(dict(base, fn="playable", notes=chord_notes(36, 8) + line_notes(30, 100, 30, 0.125),
                                     range=[g.randrange(30, 60), g.randrange(70, 100)] if seed == 3 else None, tune=cx > 0.9))
                    q = dict(base, fn="line", notes=line_notes(55, 84), style=g.choice(["", "jazz", "trap", "orchestral", "gospel", "nope"]),
                             sings=cx == 0.7)
                    if seed == 77: q["seed_of"] = 1000 + tonic
                    if cx == 0.95: q["gaps_ok_after"] = 8.0
                    reqs.append(q)
                    reqs.append(dict(base, fn="chords", notes=chord_notes(48), chord_starts=[2.0 * i for i in range(16)]))
                    reqs.append(dict(base, fn="bass", notes=line_notes(28, 52, 40, 0.5), chord_starts=[4.0 * i for i in range(24)],
                                     phrase_ends=[16.0, 32.0, 48.0]))
                    arp = [[0.5 * i, 0.5 if i % 7 else 1.0, 48 + (i * 5) % 19, 70 + i % 30] for i in range(64)]
                    reqs.append(dict(base, fn="arp", notes=arp))
                    reqs.append(dict(base, fn="pad", notes=chord_notes(48, 10)))
    for r in reqs:
        if r.get("range") is None: r.pop("range", None)
    score = {"bpm": 132, "band": {"lead": {"kind": "flute"}, "keys": {"kind": "rhodes"}},
             "tracks": [{"name": "lead", "program": 73, "notes": [[i * 60, 300, 70 + i % 12, 90] for i in range(64)]},
                        {"name": "keys", "notes": [[i * 960, 960, 40 + j * 7, 80] for i in range(16) for j in range(8)]},
                        {"name": "sub", "notes": [[i * 120, 480, 30, 100] for i in range(32)]},
                        {"name": "kit", "kit": "trap", "notes": [[0, 1, 36, 1]]},
                        {"name": "tuba", "program": 58, "notes": [[i * 120, 120, 30 + i, 80] for i in range(40)]}]}
    reqs.append({"kind": "idioms", "fn": "check_score", "seed": 1, "tonic": 0, "steps": MAJ, "chords": [], "score": score})
    outs, res = _run(reqs)
    bad = 0
    for q, out in zip(reqs, outs):
        ref = json.loads(json.dumps(ref_of(q)))
        got = {k: v for k, v in out.items() if k != "ok"}
        if not out.get("ok") or not _close(ref, got):
            bad += 1
            if bad <= 6: print("IDIOMS DIFF", q["fn"], q.get("profile"), q.get("cx"), q.get("seed"), out.get("error") or _first_diff(ref, got))
    print(f"idioms: {len(reqs)} cases, {bad} differ; rc {res.returncode} {res.stderr[:200]}")

# ---------------------------------------------------------------------------------------------- arrange
if "arrange" in kinds:
    from compose import energy_map as EM, lyric_form as LF, channels as CH
    import copy, random as _r
    g = _r.Random(99)
    reqs, refs = [], []
    names = ["drums", "bass", "arp", "counter", "pad2", "hits", "guitar_tx", "lead", "riser", "pad", "keys"]
    for i in range(300):
        tracks = []
        for nm in g.sample(names, g.randrange(1, len(names))):
            notes = []
            for _ in range(g.randrange(0, 80)):
                notes.append([g.randrange(0, 40 * 1920) // 30 * 30, 120, g.choice([36, 38, 42, 44, 46, 60, 64]) if nm == "drums" else g.randrange(30, 90), 90])
            tracks.append({"name": nm, "notes": notes})
        if i % 7 == 0: tracks.append({"name": "drums", "notes": [[0, 100, 42, 80]]})        # a duplicate name: the last wins
        secs, st = [], 0
        for _ in range(g.randrange(2, 9)):
            b = g.choice([1, 2, 4, 8, 16])
            s = {"name": g.choice(["intro", "verse", "pre_chorus", "chorus", "bridge", "breakdown", "build", "outro", "verse"]), "start": st, "bars": b}
            if g.random() < 0.15: s[g.choice(["lead", "solo", "instrumental"])] = True
            secs.append(s); st += b
        score = {"tracks": tracks, "sections": secs}
        fam = g.choice(["urban", "pop", "electronic", "rock", "world", "nope"])
        reqs.append({"kind": "arrange", "fn": "energy_map", "score": score, "family": fam})
        sc = copy.deepcopy(score)
        refs.append({"done": EM.apply(sc, fam), "score": sc})
    LYR = ["[Verse 1]\nI walk the line\nall night long\n\n[Chorus]\nway back home\nway back home\n[Verse 2]\nmore words here\n[Chorus]\nway back\n[Outro]\nfade",
           "no headings at all\njust lines\nof words", "Bridge over the water\nis a line\n", "Chorus:\nla la\nVerse 2\nmore\nPre-Chorus\nup\nHook 3:\nyeah\n",
           "[pre chorus: both]\nok\n[Bridge]\n---\n!!!\nhey\n[outro]\n", "[Intro]\n[Verse]\na\nb\nc\nd\ne\nf\ng\nh\ni\n[Chorus]\nx\n" * 3,
           "[Refrain]\r\nsing it\r\n[Introduction]\r\nnot a heading\r\n[Hook] line other", "[Verse 1  ]  \n  words  \n[VERSE]\nmore\n[chorus]", "",
           "intro\nverse\nprechorus\nchorus 12 :\nwords\n", "[Verse 1]\nonly verse here\nand more"]
    for text in LYR:
        for bpm in (None, 70, 90, 150):
            for seconds in (None, 0, 60, 150, 240.5):
                sheet = {"bpm": bpm} if bpm else {}
                q = {"kind": "arrange", "fn": "lyric_form", "text": text, "sheet": sheet}
                if seconds is not None: q["seconds"] = seconds
                reqs.append(q)
                secs, note = LF.form(text, sheet, seconds)
                refs.append({"sections": secs, "note": note, "blocks": [list(b) for b in LF.blocks(text)], "sings_outro": LF.sings_outro(text)})
    class Comp: pass
    for i in range(200):
        parts = []
        for nm in g.sample(["lead", "bass", "drums", "hits", "impact", "riser", "revcym", "double", "ambience", "rain", "pad", "keys"], g.randrange(3, 12)):
            parts.append([nm, g.choice([None, 0, 1, 2, 3, 9, 5, 7]), g.choice([0, 0, 1, 2, 5, 40])])
        dropped = g.sample(["ambience", "rain", "riser", "x"], g.randrange(0, 3))
        reqs.append({"kind": "arrange", "fn": "channels", "parts": parts, "dropped": dropped})
        c = Comp(); c.parts = {p[0]: {"channel": p[1], "notes": [0] * p[2]} for p in parts}; c.dropped = list(dropped)
        mv = CH.reclaim(c)
        refs.append({"moved": [list(m) for m in mv], "parts": [[n, c.parts[n]["channel"]] for n in [p[0] for p in parts]], "dropped": c.dropped})
    outs, res = _run(reqs)
    bad = 0
    for q, ref, out in zip(reqs, refs, outs):
        ref = json.loads(json.dumps(ref))
        got = {k: v for k, v in out.items() if k != "ok"}
        if not out.get("ok") or not _close(ref, got):
            bad += 1
            if bad <= 6: print("ARRANGE DIFF", q["fn"], json.dumps(q)[:160], out.get("error") or _first_diff(ref, got))
    print(f"arrange: {len(reqs)} cases, {bad} differ; rc {res.returncode} {res.stderr[:200]}")
