"""composer_parity.py ORACLE_PARENT STUDIO_CHECK STAGE N [--brief-file F]: build N seeded sheets with the Python
studio (sheet_from_brief + normalize_sheet over many briefs, every genre named once), run the Python Composer up to
STAGE and the C++ port (studio_check kind "composer") on the same sheet, and compare their states (floats to 1e-9).
Prints per-stage counts and the first differences; exit 1 on any difference."""
import json
import math
import subprocess
import sys

sys.path.insert(0, sys.argv[1])
from studio import pmg  # noqa: E402
from studio.music.compose import composer as C  # noqa: E402
from studio.music.perform import drum_engine as DRUMS  # noqa: E402

ORDER = ["harmony", "drumplan", "melody", "pad", "bass", "comp", "arp", "counter", "drums", "sub", "fx", "hits",
         "leads", "colours", "orch", "perform", "vary", "structure", "stops", "finish", "modulate", "playable",
         "ep_floor", "choke", "reclaim"]
from studio.music.compose import orchestrator as ORCH  # noqa: E402
from studio.music.compose import channels as CHANNELS  # noqa: E402
STEP = {"leads": lambda c: c.section_leads(), "colours": lambda c: c.compose_colours() if c.colours else None,
        "orch": lambda c: setattr(c, "orch_report", ORCH.orchestrate(c)), "perform": lambda c: c.perform(),
        "vary": lambda c: c.vary_repeats(), "structure": lambda c: c.apply_structure(),
        "stops": lambda c: (c.plan_stops(), c.apply_stops()), "finish": lambda c: c.finish(),
        "modulate": lambda c: c.modulate_final_chorus(), "playable": lambda c: c.make_playable(),
        "ep_floor": lambda c: c.ep_floor(), "choke": lambda c: c.choke_backbeat(),
        "reclaim": lambda c: setattr(c, "reclaimed", CHANNELS.reclaim(c))}
dc = pmg.DataCenter.find(sys.argv[1] + "/pmg_root")
stage, n = sys.argv[3], int(sys.argv[4])
BRIEFS = ["a dusty boom bap beat with a jazzy piano", "dark trap with 808 glides", "cinematic heroic orchestral battle",
          "smooth neo soul with rhodes", "upbeat afrobeats summer", "lofi rainy study beat", "metal riff storm",
          "country road trip", "gospel choir celebration", "edm festival drop", "bossa latin salsa night",
          "ambient drift", "sad piano ballad in a minor key", "funky disco groove with slap bass",
          "blues shuffle with slide guitar", "reggae skank on a sunny beach", "drill beat in the rain",
          "phonk drift with cowbells", "heavy jazz swing with walking bass", "chill rnb slow jam with layered pads",
          "epic boss fight with brass and choir", "dreamy synthwave night drive with arp synth",
          "spooky horror dungeon", "happy village tavern folk", "punk rock garage energy",
          "basic simple pop tune", "complex heavy jazz fusion with sevenths"]
BRIEFS += [g.replace("_", " ") for g in dc.genres()]


def state(c):
    secs = []
    for s in c.sections:
        d = dict(s)
        d["ramp"] = list(d["ramp"]) if d.get("ramp") else None
        secs.append(d)
    picks = {r: (None if pk is None else {"kind": pk.kind, "bank": pk.bank, "program": pk.program, "name": pk.name})
             for r, pk in c.picks.items()}
    parts = {r: {"channel": p["channel"], "program": p["program"], "bank": p.get("bank", 0),
                 "notes": [list(x) for x in p["notes"]], "cc": [list(x) for x in p.get("cc", [])],
                 "pb": [list(x) for x in p.get("pb", [])],
                 "kit": bool(p.get("kit", False))} for r, p in c.parts.items()}
    return {"chords": [c._chord_info(x) for x in c.chords], "sections": secs, "picks": picks, "parts": parts,
            "anchor": getattr(c, "anchor", 0), "swing": c.swing, "sevenths": c.sevenths, "complexity": c.complexity,
            "trap_bass": c.trap_bass(), "drum_family": c.drum_family, "bend": dict(c.bend),
            "dropped": list(c.dropped), "kit_name": c.kit_name}


def run_py(sheet, gs, opt):
    c = C.Composer(sheet, gs, seed=opt["seed"], loop=opt["loop"], energy_shift=opt["energy_shift"],
                   palette=opt["palette"], humanize=opt["humanize"])
    if stage == "score":
        return json.loads(json.dumps(c.run()))
    for st in ORDER:
        if st == "harmony":
            c.plan_harmony()
        elif st == "drumplan":
            if c.drum_family is not None and c.drum_plan is None:
                c.drum_plan = DRUMS.plan(c.drum_family, c.sections, c.bpm, c.cx, c.seed, c.energy_at)
        elif st in STEP:
            STEP[st](c)
        else:
            getattr(c, "compose_" + st)()
        if st == stage:
            break
    return state(c)


def diff(a, b, path="", out=None):
    out = [] if out is None else out
    if len(out) >= 6:
        return out
    if isinstance(a, bool) or isinstance(b, bool) or a is None or b is None or isinstance(a, str):
        if a != b:
            out.append(f"{path}: py={a!r} cpp={b!r}")
    elif isinstance(a, (int, float)) and isinstance(b, (int, float)):
        if not math.isclose(a, b, rel_tol=1e-9, abs_tol=1e-9):
            out.append(f"{path}: py={a!r} cpp={b!r}")
    elif isinstance(a, dict) and isinstance(b, dict):
        for k in sorted(set(a) | set(b)):
            if k not in a or k not in b:
                out.append(f"{path}.{k}: only in {'py' if k in a else 'cpp'}")
            else:
                diff(a[k], b[k], f"{path}.{k}", out)
    elif isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            out.append(f"{path}: len py={len(a)} cpp={len(b)}")
        for i, (x, y) in enumerate(zip(a, b)):
            diff(x, y, f"{path}[{i}]", out)
            if len(out) >= 6:
                break
    else:
        out.append(f"{path}: type py={type(a).__name__} cpp={type(b).__name__}")
    return out


cases, refused = [], 0
for i in range(n):
    brief, seed = BRIEFS[i % len(BRIEFS)], i + 1
    sheet, _rep = C.normalize_sheet(C.sheet_from_brief(brief, dc, seed=seed), dc, seed=seed)
    if sheet.get("producer") or sheet.get("craft"):
        refused += 1
        continue
    opt = {"seed": seed, "loop": bool(i % 2), "energy_shift": (i // 7) % 3 - 1 if i % 5 == 0 else 0,
           "palette": i % 11 != 3, "humanize": i % 13 != 4}
    if i % 3 == 2:   # colours / drum styles / complexity the briefs rarely reach, set on the sheet directly
        import random as _r
        rr = _r.Random(i)
        sheet["colours"] = rr.sample(list(C.COLOURS), rr.randint(1, 4))
        if i % 9 == 2:
            sheet["drums"] = rr.choice(list(C.PATTERNS))
        if i % 6 == 5:
            sheet["complexity"] = rr.choice(["basic", "medium", "heavy"])
    gs = dc.genre_spec(sheet["genre"])
    cases.append((brief, sheet, gs, opt))
def midi_opt(o):
    return {"passes": 1 + o["seed"] % 2, "tail": [0.0, 2.5, 0.75][o["seed"] % 3]}


proc = subprocess.run([sys.argv[2]], input="".join(json.dumps({"kind": "composer", "sheet": s, "gs": g, "stage": stage,
                                                                **({"midi": midi_opt(o)} if stage == "score" else {}),
                                                                **o}) + "\n" for _b, s, g, o in cases),
                      capture_output=True, text=True, check=True)
answers = proc.stdout.splitlines()
bad = 0
for (brief, sheet, gs, opt), line in zip(cases, answers):
    want = run_py(sheet, gs, opt)
    got = json.loads(line)
    if not got.get("ok"):
        d = [f"cpp error: {got.get('error')}"]
    else:
        d = diff(want, got["state"])
        if stage == "score" and not d:   # the MIDI file, byte for byte (composer.write_score)
            import tempfile
            import pathlib
            with tempfile.TemporaryDirectory() as td:
                m = midi_opt(opt)
                path = C.write_score(want, pathlib.Path(td) / "s.mid", passes=m["passes"], tail_s=m["tail"])
                if path.read_bytes().hex() != got.get("midi"):
                    d = [f"midi bytes differ (passes={m['passes']} tail={m['tail']})"]
    if d:
        bad += 1
        if bad <= 4:
            print(f"DIFF [{brief}] seed={opt['seed']} genre={sheet['genre']} opt={opt}")
            for x in d:
                print("   ", x)
import collections  # noqa: E402
cov = collections.Counter()
for _b, s_, _g, o_ in cases:
    cov["drums:" + s_["drums"]] += 1
    cov.update("col:" + x for x in s_.get("colours") or [])
    if s_["drums"] != "none" and "brushes" not in (s_.get("colours") or []):
        cov["plan:" + str(DRUMS.family_of(s_.get("drum_genre") or s_["genre"], s_["drums"]))] += 1
print("coverage:", " ".join(f"{k}={v}" for k, v in sorted(cov.items())))
print(f"stage {stage}: {len(cases)} cases, {bad} differ, {refused} sheets skipped (producer/craft)")
sys.exit(1 if bad or len(answers) != len(cases) else 0)
