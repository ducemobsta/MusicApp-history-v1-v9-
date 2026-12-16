"""studio_parity.py ORACLE_PARENT STUDIO_CHECK_BIN: compare the C++ studio-core ports (techniques, feel, palette)
with the original Python modules, request by request. Prints per-kind case/diff counts; exit 1 on any diff."""
import json
import random
import re
import subprocess
import sys

sys.path.insert(0, sys.argv[1])
from studio import feel as F, palette as P, techniques as T  # noqa: E402
from studio.sound.selection import selector as SEL  # noqa: E402

reqs, refs = [], []

# ---- techniques
for seed in range(300):
    for energy in (1, 2, 3, 4, 5, 7):
        rng = random.Random(seed)
        roll = T.hat_roll(rng, energy)
        sn = T.snap(rng)
        reqs.append({"kind": "techniques", "seed": seed, "energy": energy})
        refs.append({"roll_chance": T.roll_chance(energy), "hat_roll": [list(x) for x in roll],
                     "snap": [list(x) for x in sn]})


# ---- feel
class C:
    def __init__(s, start):
        s.start = start


ROLES = ["drums", "brush", "bass", "comp", "pad", "lead", "harmony", "gtr_l", "skank", "arp", "counter", "brass",
         "riser", "glock"]
gen = random.Random(7)
for group in list(F.FEELS) + ["nope"]:
    for bpm in (62, 90, 128, 174):
        for role in ROLES:
            seed = gen.randrange(10 ** 6)
            notes = []
            for bar in range(4):
                for k in range(gen.randint(2, 7)):
                    b = bar * 4 + gen.choice([0, 0.25, 0.5, 0.75, 1, 1.5, 2, 2.5, 3, 3.333, 0.125])
                    d = gen.choice([0.25, 0.5, 1, 2, 3, 4])
                    if role in ("drums", "brush"):
                        ps = [gen.choice([36, 38, 42, 46, 51, 49, 54, 37, 70, 75])]
                    elif gen.random() < 0.5:
                        root = gen.randint(40, 64)
                        ps = [root, root + 4, root + 7, root + 11][:gen.randint(3, 4)]
                    else:
                        ps = [gen.randint(36, 84)]
                    for p in ps:
                        notes.append((b, d, p, gen.randint(30, 120)))
            program = gen.choice([0, 4, 25, 27, 46, 48, 33, 81])
            art = gen.choice(["", "keys", "brass", "bowed", "voice", "pluck"])
            chords = sorted({gen.choice([0, 2, 4, 6, 8, 10, 12, 14]) for _ in range(5)})
            stops = [(4.0, 5.5, "stop"), (12.0, 13.0, "x")] if gen.random() < 0.5 else []
            loop = gen.random() < 0.5
            f = F.Feel(group, bpm, seed)
            warp = [0.25, 0.5, 0.75, 1.5, 2.25, 3.875]
            reqs.append({"kind": "feel", "group": group, "bpm": bpm, "seed": seed, "role": role, "program": program,
                         "art": art, "notes": [list(n) for n in notes], "chords": chords,
                         "stops": [list(s) for s in stops], "end": 16.0, "loop": loop, "warp": warp})
            refs.append({"describe": f.describe(), "place": [list(x) for x in f.place(role, notes, program, art)],
                         "pedal": [list(x) for x in f.pedal([C(c) for c in chords], stops, 16.0, loop)],
                         "warp": [f.warp(b, f.share) for b in warp]})


# ---- palette
def names_for(kind):
    prog, inc, _r, _a = P.KINDS[kind]
    if not inc:
        return [f"{kind.replace('_', ' ').title()}"]
    out = []
    for alt in inc.split("|"):
        alt = re.sub(r"\\b|\^|\$|'\?|\(|\)|\\", "", alt)
        out.extend(a for a in alt.split("|") if a)
    return [a.title() for a in out]


presets = []
for kind, (prog, _inc, _r, _a) in P.KINDS.items():
    for i, n in enumerate(names_for(kind)):
        presets.append((gen.choice([0, 0, 8, 16, 65, 121, 70, 127]), prog, n))
presets += [(0, 0, "SC-55 Piano"), (0, 80, "8bit Square"), (8, 24, "Toy Nylon"), (0, 81, "NES Saw"),
            (0, 0, "Acoustic Grand (XG)"), (0, 33, "Finger Bass"), (0, 38, "TR-808 Kick Bass")]
presets = sorted(set(presets))
catalog = {(10, 4): "violin", (11, 5): "warm_pad", (0, 4): "pads", (12, 7): "kit", (13, 9): "not_a_kind"}
presets += [(10, 4, "Library Violins"), (11, 5, "Analog Warm"), (0, 4, "Catalogued Rhodes"), (12, 7, "Kit One"),
            (13, 9, "Odd Thing")]
LIB = ["Dark Violins", "Warm Pad 2", "Lo-Fi Rhodes", "Kick Bass", "Tom Hi", "Supersaw Lead", "Vintage Wurli",
       "Bright Glass Pad", "Epic Choir", "Trap 808 Long", "Jazz Upright Bass", "Funk Slap", "Dusty Tape Keys",
       "Ethereal Shimmer", "Analog Juno Poly", "Hard Brass Stab", "Felt Piano Soft", "Key Off Click", "Snare Roll",
       "Detuned Unison Saw", "Church Organ Full", "Leslie Rock Organ", "Steel Drum", "Nylon Gtr", "Palm Mute Gtr",
       "Crunch Guitar", "Mellow Flute", "Breath Noise Sax", "Cinema Strings Legato", "Tremolo Str", "Pizz Strings",
       "Reese Wobble", "Kalimba", "Music Box Night", "Glock Bright", "Vibes Jazz", "Sitar Drone", "FX Riser",
       "Helicopter", "E. Piano 3", "Moog Bass", "Hi-Hat Open", "Kick Bass 2", "Thumb Piano", "Cor Anglais",
       "Harp Gliss", "French Horns Section", "Muted Trumpet Harmon", "Tuba Low", "Bari Sax", "Soprano Sax Airy"]
for i, n in enumerate(LIB):
    presets.append((gen.choice([20, 21, 30, 64, 121, 122, 128]), i % 128, n))


class Ledger:
    def __init__(s, counts):
        s.counts = counts

    def weight(s, k):
        return 1.0 / (1.0 + s.counts.get(k, 0))


manifest = {}
for b, p, n in presets:
    if gen.random() < 0.25:
        manifest[f"{b}:{p}"] = {"is_sfx": gen.random() < 0.1,
                                "genre_fit": {g: round(gen.random(), 2) for g in gen.sample(
                                    ["classical", "jazz", "pop", "rock", "trap", "rnb", "lofi", "weird", "soul"], 3)}}


class Sound:
    def __init__(s, loud, preferred, usage):
        s.presets = presets
        s.manifest = {"by_bank_program": manifest}
        s.loudness = {"melodic": loud}
        s.kinds = catalog
        s.preferred = preferred
        s.usage = Ledger(usage) if usage is not None else None


keys = sorted({f"{b}:{p}" for b, p, _n in presets})
loud = {k: gen.choice([-10.0, -20.0, -30.0, -50.0]) for k in keys if gen.random() < 0.9}
preferred = {(b, p) for b, p, _n in presets if gen.random() < 0.08}
usage = {k: gen.randint(0, 5) for k in keys if gen.random() < 0.5}
sound_json = {"presets": [list(p) for p in presets], "loud": loud,
              "catalog": [[b, p, k] for (b, p), k in catalog.items()], "preferred": [list(x) for x in preferred],
              "manifest": manifest}
variants = [("none", None, None), ("bank", Sound(loud, preferred, None), dict(sound_json)),
            ("ledger", Sound(loud, preferred, usage), dict(sound_json, usage=usage))]


def pj(p):
    return None if p is None else {"kind": p.kind, "bank": p.bank, "program": p.program, "name": p.name,
                                   "range": list(p.range), "art": p.art}


genres = sorted(set(P.GROUPS) | set(P.GENRE_POOLS) | {"unknown_genre"})
roles = ["lead", "comp", "pad", "bass", "arp", "counter", "double", "nope"]
names = [None, "saxophone", "piano", "electric_piano", "strings", "kazoo"]
moods = ["", "calm", "aggressive", "happy", "dark", "dreamy"]
for vname, snd, sj in variants:
    for require in (True, False):
        pal = P.Palette(snd, require_level=require)
        if snd is not None:
            ix = SEL.index_for(snd)
            reqs.append({"kind": "palette", "fn": "index", "sound": sj, "require_level": require})
            refs.append({"index": [[e.key(), e.kind, e.art, sorted(e.tags), e.level] for e in ix.entries],
                         "levels": {k: ix.estimated_level(k) for k in P.KINDS}})
        reqs.append({"kind": "palette", "fn": "variants", "sound": sj, "require_level": require})
        refs.append({"variants": {k: [f"{b}:{p}" for b, p, _n in v] for k, v in pal.variants.items()}})
        for genre in genres:
            for role in roles:
                seed = gen.randrange(10 ** 7)
                prefer = gen.choice(names)
                mood = gen.choice(moods)
                avoid = sorted(gen.sample([k for k, _ in P.pool(genre, role)] or ["x"], 1)) if gen.random() < 0.3 else []
                boost = {gen.choice(list(P.KINDS)): 3.0} if gen.random() < 0.3 else {}
                band = [(k, f"{b}:{p}") for k, (b, p) in ((gen.choice(list(P.KINDS)), gen.choice(presets)[:2])
                                                          for _ in range(gen.randint(0, 3)))]
                ref = pal.pick(genre, role, seed, prefer, avoid, mood, boost, band)
                reqs.append({"kind": "palette", "fn": "pick", "sound": sj, "require_level": require, "genre": genre,
                             "role": role, "seed": seed, "prefer": prefer or "", "mood": mood, "avoid": avoid,
                             "boost": boost, "band": [list(x) for x in band]})
                refs.append({"pick": pj(ref)})
        for i in range(60):
            genre = gen.choice(genres)
            kinds = [(gen.choice(list(P.KINDS) + ["bogus"]), gen.choice([0.5, 1.0, 2.0])) for _ in range(gen.randint(1, 5))]
            seed = gen.randrange(10 ** 7)
            avoid = [kinds[0][0]] if gen.random() < 0.3 else []
            mood = gen.choice(list(SEL.MOOD_TAGS) + [""])
            band = [(gen.choice(list(P.KINDS)), "%d:%d" % gen.choice(presets)[:2]) for _ in range(gen.randint(0, 2))]
            ref = pal.pick_slot(genre, kinds, seed, f"slot{i}", mood, avoid, band)
            reqs.append({"kind": "palette", "fn": "slot", "sound": sj, "require_level": require, "genre": genre,
                         "kinds": [list(k) for k in kinds], "seed": seed, "salt": f"slot{i}", "avoid": avoid,
                         "mood": mood, "band": [list(x) for x in band]})
            refs.append({"pick": pj(ref)})
for _b, _p, n in presets + [(0, 0, x) for x in LIB]:
    reqs.append({"kind": "palette", "fn": "name", "name": n})
    k = SEL.kind_of_name(n)
    refs.append({"kind": k, "tags": sorted(SEL.tags_of(n)), "blocked": bool(P.BLOCK.search(n))})
for genre in genres:
    for role in roles:
        for name in ("saxophone", "rhodes", "upright_bass", ""):
            reqs.append({"kind": "palette", "fn": "static", "genre": genre, "role": role, "name": name})
            refs.append({"group": P.group_of(genre), "pool": [list(x) for x in P.pool(genre, role)],
                         "role_kinds": P.role_kinds(role), "fits": P.fits(genre, role, name)})


def close(a, b, path=""):
    if isinstance(a, bool) or isinstance(b, bool):
        return None if a == b else path
    if isinstance(a, (int, float)) and isinstance(b, (int, float)):
        return None if abs(a - b) <= 1e-9 * max(1.0, abs(a)) else f"{path}: {a} != {b}"
    if isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            return f"{path}: len {len(a)} != {len(b)}"
        for i, (x, y) in enumerate(zip(a, b)):
            d = close(x, y, f"{path}[{i}]")
            if d:
                return d
        return None
    if isinstance(a, dict) and isinstance(b, dict):
        if set(a) != set(b):
            return f"{path}: keys {sorted(set(a) ^ set(b))}"
        for k in a:
            d = close(a[k], b[k], f"{path}.{k}")
            if d:
                return d
        return None
    return None if a == b else f"{path}: {a!r} != {b!r}"


out = subprocess.run([sys.argv[2]], input="\n".join(json.dumps(r) for r in reqs) + "\n", capture_output=True,
                     text=True, check=True).stdout.splitlines()
stats, bad = {}, 0
for q, ref, line in zip(reqs, refs, out):
    got = json.loads(line)
    k = q["kind"] + ("." + q["fn"] if "fn" in q else "")
    s = stats.setdefault(k, [0, 0])
    s[0] += 1
    d = close(ref, got)
    if d:
        s[1] += 1
        bad += 1
        if s[1] <= 3:
            print("DIFF", k, d, json.dumps(q)[:300])
print(f"{len(out)} answers for {len(reqs)} requests")
for k, (n, b) in sorted(stats.items()):
    print(f"  {k}: {n} cases, {b} diffs")
sys.exit(1 if bad or len(out) != len(reqs) else 0)
