"""Your tool bundles (kino_toolkit, glbtools_termux, aether_tools_termux, song2sf2_tools...), organised so the tool
model can call them: every script read WITHOUT running it, catalogued with what it does and what it takes.

    python3 -m studio toolbox bundle-install BUNDLE.zip       unzip into <home>/tools/<name>/ (checked) and index it
    python3 -m studio toolbox bundle-index DIR               (re)write DIR/sd_tools.json

What the index holds, per script (Python, Node .mjs/.js, bash):
  * id (bundle.path.with.dots), the runtime, what it does (its docstring / header comment's first sentence);
  * its parameters, read statically: Python argparse add_argument calls (names, flags, types, choices,
    defaults, help, required, store_true), else sys.argv[n] uses; Node process.argv[n]; bash $1..$9 and
    `usage:` lines -- as a JSON-schema the tool model fills in by name;
  * duplicates (the same bytes twice: the copy with the plainer path is kept) and legacy copies (the same name in
    a folder called legacy / old / backup / v1 / copy, or an older twin): listed, flagged, not offered;
  * an area from the path and the words (glb, map, audio, navigation, texture, anim...).
Nothing in a bundle is imported or executed by indexing; node_modules, caches and VCS folders are skipped.
"""
from __future__ import annotations

import ast
import hashlib
import json
import pathlib
import re
import zipfile

SKIP_DIRS = {"node_modules", "__pycache__", ".git", ".svn", "build", "dist", ".cache", "venv", ".venv"}
LEGACY = re.compile(r"(^|[/_\-])(legacy|old|backup|bak|v1|copy|deprecated|archive)([/_\-]|$)", re.I)
RUNTIME = {".py": "python", ".mjs": "node", ".js": "node", ".sh": "bash"}
AREA_WORDS = [("glb", r"glb|gltf|mesh|model|fbx|obj\b"), ("map", r"map|level|navmesh|walkab|zone|nacht|kino"),
              ("audio", r"audio|sound|sf2|midi|song|music|wav"), ("texture", r"texture|png|atlas|image|sprite"),
              ("anim", r"anim|rig|skelet|bone|pose"), ("navigation", r"nav|path|astar|walk"),
              ("validate", r"valid|check|lint|audit"), ("convert", r"convert|export|import|to_")]
MAX_BYTES = 2 * 1024 * 1024                    # a script bigger than this is data, not a tool
MAX_ZIP = 512 * 1024 * 1024


def _doc_py(tree: ast.Module, text: str) -> str:
    d = ast.get_docstring(tree) or ""
    if not d:
        m = re.match(r"(?:#![^\n]*\n)?((?:\s*#[^\n]*\n)+)", text)
        d = re.sub(r"^\s*#\s?", "", m.group(1), flags=re.M) if m else ""
    return d


def _first(doc: str) -> str:
    doc = " ".join(doc.strip().split())
    m = re.match(r"(.{10,220}?[.!?])(\s|$)", doc)
    return (m.group(1) if m else doc[:220]).strip()


def _const(node):
    try:
        return ast.literal_eval(node)
    except (ValueError, TypeError, SyntaxError, MemoryError, RecursionError):
        return None


def params_py(tree: ast.Module) -> list:
    """argparse parameters, statically: [{name, flag, type, choices, default, help, required, kind}]"""
    out = []
    for node in ast.walk(tree):
        if not (isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == "add_argument"):
            continue
        names = [_const(a) for a in node.args if isinstance(_const(a), str)]
        if not names:
            continue
        kw = {k.arg: k.value for k in node.keywords if k.arg}
        flag = next((n for n in names if n.startswith("--")), None) or next((n for n in names if n.startswith("-")), None)
        dest = _const(kw["dest"]) if "dest" in kw else None
        name = dest or (flag.lstrip("-") if flag else names[0]).replace("-", "_")
        if name in ("h", "help"):
            continue
        action = _const(kw.get("action")) if "action" in kw else None
        typ = kw.get("type")
        tname = typ.id if isinstance(typ, ast.Name) and typ.id in ("int", "float", "str") else "str"
        p = {"name": name, "flag": flag, "positional": flag is None, "type": tname,
             "help": str(_const(kw.get("help")) or "")[:200] if "help" in kw else "",
             "required": bool(_const(kw.get("required"))) if "required" in kw else flag is None,
             "kind": "bool" if action in ("store_true", "store_false") else ("list" if action == "append" or
                                                                              _const(kw.get("nargs")) in ("+", "*")
                                                                              else "value")}
        if "choices" in kw and isinstance(_const(kw["choices"]), (list, tuple)):
            p["choices"] = [str(c) for c in _const(kw["choices"])][:40]
        if "default" in kw and _const(kw["default"]) is not None and not isinstance(_const(kw["default"]), (dict,)):
            p["default"] = _const(kw["default"])
        if p["positional"] and _const(kw.get("nargs")) in ("?", "*"):
            p["required"] = False
        if all(q["name"] != name for q in out):    # sub-commands repeat a name: the first one stands
            out.append(p)
    if not out:                                    # sys.argv[1], sys.argv[2] ...
        idx = sorted({int(m) for m in re.findall(r"sys\.argv\[(\d+)\]", ast.unparse(tree)) if 0 < int(m) < 10})
        out = [{"name": f"arg{i}", "flag": None, "positional": True, "type": "str", "help": "", "required": True,
                "kind": "value"} for i in idx]
    return out


def params_text(text: str, runtime: str) -> list:
    pat = r"process\.argv\[(\d+)\]" if runtime == "node" else r"\$\{?([1-9])\}?"
    idx = sorted({int(m) for m in re.findall(pat, text)})
    off = 1 if runtime == "node" else 0                        # node: argv[2] is the first argument
    return [{"name": f"arg{i - off}", "flag": None, "positional": True, "type": "str", "help": "", "required": True,
             "kind": "value"} for i in idx if i - off >= 1][:9]


def _header_comment(text: str) -> str:
    m = re.match(r"(?:#![^\n]*\n)?\s*((?:/\*.*?\*/)|(?:(?://|#)[^\n]*\n)+)", text, re.S)
    if not m:
        return ""
    return re.sub(r"^\s*(/\*+|\*/|\*|//|#)\s?", "", m.group(1), flags=re.M)


def _area(rel: str, doc: str) -> str:
    t = (rel + " " + doc).lower()
    for area, rx in AREA_WORDS:
        if re.search(rx, t):
            return area
    return "misc"


def scan(root) -> dict:
    """The index of a bundle folder (nothing executed)."""
    root = pathlib.Path(root).resolve()
    name = re.sub(r"[^a-z0-9_]+", "_", root.name.lower()).strip("_") or "bundle"
    tools, by_hash = [], {}
    for p in sorted(root.rglob("*")):
        rel = p.relative_to(root).as_posix()
        if not p.is_file() or p.suffix not in RUNTIME or any(part in SKIP_DIRS for part in p.relative_to(root).parts):
            continue
        if p.is_symlink() or p.stat().st_size > MAX_BYTES or p.name.startswith((".", "_")) and p.name != "__main__.py":
            continue
        data = p.read_bytes()
        text = data.decode("utf-8", "replace")
        rt = RUNTIME[p.suffix]
        if rt == "python":
            try:
                tree = ast.parse(text)
            except (SyntaxError, ValueError):
                continue
            doc = _doc_py(tree, text)
            params = params_py(tree)
            is_main = "__main__" in text or bool(params)
        else:
            doc = _header_comment(text)
            params = params_text(text, rt)
            is_main = rt == "bash" or "process.argv" in text or "import.meta.url" in text
        if not is_main:
            continue                                            # a library module, not something to run
        h = hashlib.sha256(data).hexdigest()
        tid = f"{name}." + re.sub(r"[^a-z0-9]+", "_", rel.rsplit(".", 1)[0].lower()).strip("_")
        row = {"id": tid[:96], "file": rel, "runtime": rt, "what": _first(doc) or f"{p.stem.replace('_', ' ')}",
               "area": _area(rel, doc), "params": params, "sha256": h, "bytes": len(data)}
        if LEGACY.search(rel):
            row["legacy"] = True
        if h in by_hash:
            keep = by_hash[h]
            if len(rel) < len(keep["file"]) and not row.get("legacy"):
                keep["duplicate_of"], by_hash[h] = row["id"], row
            else:
                row["duplicate_of"] = keep["id"]
        else:
            by_hash[h] = row
        tools.append(row)
    # an older twin: the same file name in a legacy folder when a non-legacy one exists
    names = {}
    for t in tools:
        names.setdefault(pathlib.PurePosixPath(t["file"]).name, []).append(t)
    for twins in names.values():
        if len(twins) > 1 and any(not t.get("legacy") for t in twins):
            for t in twins:
                if t.get("legacy"):
                    t["superseded"] = True
    offered = [t for t in tools if not t.get("duplicate_of") and not t.get("legacy")]
    return {"schema": "sd.tool_bundle/1", "bundle": name, "root": str(root), "tools": tools,
            "offered": len(offered), "duplicates": sum(1 for t in tools if t.get("duplicate_of")),
            "legacy": sum(1 for t in tools if t.get("legacy"))}


def index(root) -> dict:
    doc = scan(root)
    (pathlib.Path(root) / "sd_tools.json").write_text(json.dumps(doc, indent=1))
    return doc


def install(zip_path, home) -> dict:
    """Unzip a bundle into <home>/tools/<name>/ -- no absolute paths, no .., no links, a size cap -- and index it."""
    zp = pathlib.Path(zip_path)
    dest_root = (pathlib.Path(home) / "tools").resolve()
    name = re.sub(r"[^a-z0-9_]+", "_", zp.stem.lower()).strip("_") or "bundle"
    dest = dest_root / name
    total = 0
    with zipfile.ZipFile(zp) as z:
        for info in z.infolist():
            n = info.filename
            if n.startswith(("/", "\\")) or ".." in pathlib.PurePosixPath(n).parts or ":" in n:
                raise ValueError(f"{zp.name}: refusing the entry {n!r}")
            if (info.external_attr >> 16) & 0o170000 == 0o120000:
                raise ValueError(f"{zp.name}: refusing the link {n!r}")
            total += info.file_size
            if total > MAX_ZIP:
                raise ValueError(f"{zp.name}: more than {MAX_ZIP >> 20} MB unpacked")
        dest.mkdir(parents=True, exist_ok=True)
        for info in z.infolist():
            target = (dest / info.filename).resolve()
            if dest not in target.parents and target != dest:
                raise ValueError(f"{zp.name}: {info.filename!r} lands outside the bundle")
            if info.is_dir():
                target.mkdir(parents=True, exist_ok=True)
                continue
            target.parent.mkdir(parents=True, exist_ok=True)
            with z.open(info) as src, open(target, "wb") as out:
                out.write(src.read())
    # a zip holding one folder: index that folder
    kids = [p for p in dest.iterdir() if not p.name.startswith(".")]
    root = kids[0] if len(kids) == 1 and kids[0].is_dir() else dest
    return index(root)


def installed(home) -> list:
    """Every installed bundle's index (<home>/tools/**/sd_tools.json)."""
    out = []
    base = pathlib.Path(home) / "tools"
    for f in sorted(base.glob("*/sd_tools.json")) + sorted(base.glob("*/*/sd_tools.json")):
        try:
            doc = json.loads(f.read_text())
        except (OSError, ValueError):
            continue
        if doc.get("schema") == "sd.tool_bundle/1":
            doc["root"] = str(f.parent)
            out.append(doc)
    return out
