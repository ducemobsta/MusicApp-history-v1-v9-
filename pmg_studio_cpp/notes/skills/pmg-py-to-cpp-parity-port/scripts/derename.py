"""Copy a text file with every form of the old project name replaced by the PMG studio's names.
usage: python3 -I derename.py SRC_FILE DST_FILE --old NAME
The old name is an argument so this script never contains it. Exits 1 when any (case-insensitive) hit is left."""
import re, sys
src, dst = sys.argv[1], sys.argv[2]
old = sys.argv[sys.argv.index("--old") + 1].strip()
if not re.fullmatch(r"[A-Za-z][A-Za-z0-9]{1,30}", old):
    sys.exit("--old: a plain word")
cap, up, low = old.capitalize(), old.upper(), old.lower()
MAP = [(f"~/{cap}Studio", "~/PMGStudio"), (f"{cap}Studio", "PMGStudio"), (f"{up}_STUDIO_HOME", "PMG_STUDIO_HOME"),
       (f"{cap}Layer", "PMGLayer"), (f"{low}_layer", "pmg_layer"), (f"{low}.sf2_layer_manifest", "pmg.sf2_layer_manifest"),
       (f"{low}-music-studio", "pmg-studio"), (f"{low}_string", "string_model"),
       (f"{up} studio", "PMG studio"), (f"{up} Studio", "PMG Studio"), (up, "PMG"), (cap, "PMG"), (low, "pmg")]
text = open(src, encoding="utf-8").read()
for a, b in MAP:
    text = text.replace(a, b)
open(dst, "w", encoding="utf-8").write(text)
left = [m.start() for m in re.finditer(re.escape(low), text, re.I)]
if left:
    print(f"{dst}: {len(left)} hits of the old name left", file=sys.stderr)
    sys.exit(1)
