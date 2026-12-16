"""Generate the C++ profile / palette-kind tables of perform/idioms.py (keeps the original's order).
usage: python3 -I gen_idioms_tables.py <python source root> <out .inc>"""
import importlib.util, json, sys
root, out = sys.argv[1], sys.argv[2]
spec = importlib.util.spec_from_file_location("idioms_src", root + "/perform/idioms.py")
I = importlib.util.module_from_spec(spec); spec.loader.exec_module(I)
def s(x): return json.dumps(x)              # a JSON string literal is a valid C++ literal for this ASCII text
def sv(v): return "{" + ", ".join(s(x) for x in v) + "}"
for pr in I.P.values():
    for t in (pr.id, pr.family, pr.name, pr.sustain, pr.notes, *pr.ornaments, *pr.techniques):
        assert t.isascii() and "\\" not in t, t
lines = ["// Generated from perform/idioms.py by gen_idioms_tables.py -- do not edit by hand.",
         "static const std::vector<Profile> kProfiles = {"]
for pr in I.P.values():
    breath = "std::nullopt" if pr.breath is None else repr(float(pr.breath))
    strings = "std::nullopt" if pr.strings is None else "std::vector<int>{" + ", ".join(map(str, pr.strings)) + "}"
    lines.append(f"    {{{s(pr.id)}, {s(pr.family)}, {s(pr.name)}, {pr.poly}, {pr.hands}, {pr.span}, {pr.nps!r}, {pr.burst!r}, "
                 f"{breath}, {'true' if pr.mono else 'false'}, {s(pr.sustain)}, {sv(pr.ornaments)}, {sv(pr.techniques)}, "
                 f"{strings}, {pr.frets}, {pr.fret_span},\n     {s(pr.notes)}}},")
lines.append("};")
lines.append("static const std::vector<std::pair<std::string, std::string>> kKindProfile = {")
for k, v in I.KIND_PROFILE.items():
    lines.append(f"    {{{s(k)}, {s(v)}}},")
lines.append("};")
open(out, "w").write("\n".join(lines) + "\n")
print(len(I.P), "profiles,", len(I.KIND_PROFILE), "kinds")
