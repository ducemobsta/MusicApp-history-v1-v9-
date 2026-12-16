"""Embed a text/JSON data file into C++ as a constexpr string made of raw-literal chunks (each < 15000 bytes so
MSVC accepts it too). usage: python3 -I embed_text.py SRC OUT.inc SYMBOL"""
import sys
src, out, sym = sys.argv[1], sys.argv[2], sys.argv[3]
text = open(src, encoding="utf-8").read()
delim = "PMGDATA"
assert ")" + delim + '"' not in text
parts, cur = [], ""
for line in text.splitlines(keepends=True):
    if len(cur.encode()) + len(line.encode()) > 14000 and cur:
        parts.append(cur)
        cur = ""
    cur += line
if cur:
    parts.append(cur)
with open(out, "w", encoding="utf-8") as f:
    f.write(f"// Generated from {src.split('/')[-1]} by embed_text.py: do not edit by hand.\n")
    f.write(f"static const char* const {sym}[] = {{\n")
    for p in parts:
        f.write(f'R"{delim}({p}){delim}",\n')
    f.write("nullptr};\n")
print(out, len(parts), "chunks", len(text), "bytes")
