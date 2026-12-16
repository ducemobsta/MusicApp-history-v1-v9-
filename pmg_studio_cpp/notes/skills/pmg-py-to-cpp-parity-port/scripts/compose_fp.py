"""compose_fp.py ORACLE_PARENT N: compose N seeded briefs with the Python composer and print a fingerprint each."""
import hashlib, json, sys
sys.path.insert(0, sys.argv[1])
from studio import pmg
from studio.music.compose import composer as C
dc = pmg.DataCenter.find(sys.argv[1] + "/pmg_root")
briefs = ["a dusty boom bap beat with a jazzy piano", "dark trap with 808 glides", "cinematic heroic orchestral battle",
          "smooth neo soul with rhodes", "upbeat afrobeats summer", "lofi rainy study beat", "metal riff storm",
          "country road trip", "gospel choir celebration", "edm festival drop", "bossa latin salsa night", "ambient drift"]
for i in range(int(sys.argv[2])):
    b, seed = briefs[i % len(briefs)], i + 1
    sheet, _rep = C.normalize_sheet(C.sheet_from_brief(b, dc, seed=seed), dc, seed=seed)
    sc = C.compose(sheet, dc, seed=seed, loop=bool(i % 2))
    print(i, sheet["genre"], hashlib.sha256(json.dumps(sc, sort_keys=True, default=str).encode()).hexdigest()[:16])
