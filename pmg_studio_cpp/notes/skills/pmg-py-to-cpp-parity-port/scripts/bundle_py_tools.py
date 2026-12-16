#!/usr/bin/env python3
"""bundle_py_tools.py ARCHIVE_ROOT OUT_DIR --old NAME

Build the Shattered Dreams studio's py_tools/ (the Python tools the user's LLMs call) from an extracted copy of the
old studio app: sessionllm (local GGUF/safetensors LLM engine), the tool registry (toolbox, bundles, function
schemas), the approvals queue, the tool agent, the asset kit (31 LLM tools + OpenAI/Anthropic/generic schemas) and
armature_gen (which the asset kit's rig tools call).

What it changes, and nothing else:
  * package: studio.tooling.* -> sdtools.* (relative imports kept);
  * the old studio is reached through sdtools/studio_link.py (SD_STUDIO_DIR: the folder holding a `studio` package)
    instead of being assumed to be the parent folder -- the agent's studio commands, the toolbox's studio modules and
    the animation library come from there, and everything else works without it;
  * the old project name: env vars, home folder, index file and schema ids get Shattered Dreams names (RENAMES);
    the run fails if any case-insensitive hit of NAME is left in a text file.
Nothing from the archive is executed. Every edit is an exact replacement that must apply once (or the run fails),
so a changed upstream file is noticed instead of half-patched.
"""
import pathlib
import re
import shutil
import sys

KEEP = {  # archive path -> bundle path
    "sessionllm": "sessionllm",
    "tooling/registry": "sdtools/registry",
    "tooling/agents": "sdtools/agents",
    "tooling/approvals.py": "sdtools/approvals.py",
    "tooling/assetkit": "sdtools/assetkit",
    "tooling/armature_gen": "sdtools/armature_gen",
}
SKIP = re.compile(r"(^|/)(__pycache__|\.git|node_modules)(/|$)|\.pyc$")
TEXT = {".py", ".md", ".json", ".txt", ".toml", ".cfg", ".yaml", ".yml", ".sh", ".glsl", ".vert", ".frag", ".csv", ""}

STUDIO_LINK = '''"""Where the old Python studio is, for the tools that drive it (the tool agent's studio commands, the toolbox's
studio modules, the animation library). Set SD_STUDIO_DIR to the folder that holds the `studio` package; without it
those parts report that the studio is not linked and everything else keeps working."""
from __future__ import annotations

import importlib
import os
import pathlib
import subprocess
import sys


class StudioNotLinked(RuntimeError):
    pass


def studio_root() -> pathlib.Path | None:
    """The folder holding the `studio` package (SD_STUDIO_DIR), or None."""
    d = os.environ.get("SD_STUDIO_DIR", "").strip()
    if d and (pathlib.Path(d) / "studio" / "__init__.py").is_file():
        return pathlib.Path(d).resolve()
    return None


def studio_dir() -> pathlib.Path:
    """The `studio` package folder; without a linked studio, this package's own folder (nothing of the studio's
    is found there, so the toolbox lists only bundles and your own tools)."""
    r = studio_root()
    return r / "studio" if r else pathlib.Path(__file__).resolve().parent


def import_studio(name: str):
    """studio.<name> from the linked studio."""
    r = studio_root()
    if r is None:
        raise StudioNotLinked(f"studio.{name} needs the studio: set SD_STUDIO_DIR to the folder holding `studio`")
    if str(r) not in sys.path:
        sys.path.insert(0, str(r))
    return importlib.import_module(f"studio.{name}")


def run_studio(home, argv: list, timeout_s: int = 1800) -> dict:
    """`studio --home HOME --json ARGV...` in a child Python (argv as a list, no shell, stdin closed)."""
    r = studio_root()
    if r is None:
        return {"ok": False, "exit": -1, "out": "", "err": "the studio is not linked (set SD_STUDIO_DIR)"}
    boot = (f"import sys,runpy; sys.path.insert(0, {str(r)!r}); sys.argv=['studio']+sys.argv[1:]; "
            "runpy.run_module('studio', run_name='__main__')")
    p = subprocess.run([sys.executable, "-E", "-s", "-c", boot, "--home", str(home), "--json"] + [str(a) for a in argv],
                       capture_output=True, text=True, timeout=timeout_s, stdin=subprocess.DEVNULL)
    return {"ok": p.returncode == 0, "exit": p.returncode, "out": p.stdout[-6000:], "err": p.stderr[-2000:]}
'''

INIT = '''"""Shattered Dreams studio tools for LLMs: the tool registry (toolbox, bundles, function schemas), the approvals
queue, the tool agent, the asset kit and armature_gen. See py_tools/README.md."""
'''

# (bundle file, old text, new text): each must match exactly once
EDITS = [
    ("sdtools/registry/toolbox.py",
     '''def _here() -> pathlib.Path:
    """The studio's own folder: its modules sit in folders below it."""
    return pathlib.Path(__file__).resolve().parents[2]''',
     '''def _here() -> pathlib.Path:
    """The studio's own folder (SD_STUDIO_DIR/studio, sdtools/studio_link.py): its modules sit in folders below it."""
    from sdtools import studio_link
    return studio_link.studio_dir()'''),
    ("sdtools/registry/toolbox.py", "from studio.tooling.registry import bundles as BUNDLES",
     "from sdtools.registry import bundles as BUNDLES"),
    ("sdtools/agents/tool_agent.py", "from studio.tooling.registry import toolbox as TB",
     "from sdtools import studio_link\nfrom sdtools.registry import toolbox as TB"),
    ("sdtools/agents/tool_agent.py",
     '''def _studio(home, argv: list, timeout_s: int = 1800) -> dict:
    root = str(pathlib.Path(__file__).resolve().parents[3])
    boot = f"import sys,runpy; sys.path.insert(0, {root!r}); sys.argv=['studio']+sys.argv[1:]; " \\
           "runpy.run_module('studio', run_name='__main__')"
    p = subprocess.run([sys.executable, "-E", "-s", "-c", boot, "--home", str(home), "--json"] + argv,
                       capture_output=True, text=True, timeout=timeout_s, stdin=subprocess.DEVNULL)
    return {"ok": p.returncode == 0, "exit": p.returncode, "out": p.stdout[-6000:], "err": p.stderr[-2000:]}''',
     '''def _studio(home, argv: list, timeout_s: int = 1800) -> dict:
    return studio_link.run_studio(home, argv, timeout_s)'''),
    ("sdtools/agents/tool_agent.py",
     '''    from studio import cli
    from studio.tooling.registry import schema as SC
    allspecs = SC.specs(cli.build_parser(), rows)''',
     '''    from sdtools.registry import schema as SC
    try:
        parser = studio_link.import_studio("cli").build_parser()
    except (studio_link.StudioNotLinked, ImportError, AttributeError):
        parser = None                                   # no studio linked: only the bundle tools are offered
    allspecs = SC.specs(parser, rows) if parser is not None else SC.specs(_empty_parser(), rows)'''),
    ("sdtools/agents/tool_agent.py",
     '''    from studio.tooling import approvals as AP
    from studio.tooling.registry import schema as SC
    try:''',
     '''    from sdtools import approvals as AP
    from sdtools.registry import schema as SC
    try:'''),
    ("sdtools/agents/tool_agent.py", '''def function_specs(''',
     '''def _empty_parser():
    import argparse
    ap = argparse.ArgumentParser(prog="studio")
    ap.add_subparsers(dest="cmd")
    return ap


def function_specs('''),
    ("sdtools/armature_gen/library_bridge.py", "        from studio import animlib",
     "        from sdtools import studio_link\n        animlib = studio_link.import_studio(\"animlib\")"),
    ("sdtools/assetkit/rigtools.py", "    from ... import animlib",
     "    from sdtools import studio_link\n    animlib = studio_link.import_studio(\"animlib\")"),
    ("sdtools/assetkit/examples/example_backend.py", "from studio.tooling.assetkit import",
     "from sdtools.assetkit import"),
    ("sdtools/assetkit/examples/agent_loop.py", "from studio.tooling.assetkit import", "from sdtools.assetkit import"),
]


def renames(old: str) -> list:
    """The old name's forms -> Shattered Dreams names, longest first. The old name is an argument so this file never
    contains it."""
    cap, up, low = old.capitalize(), old.upper(), old.lower()
    return [
        (f"AeMaker/{up}-FPS-Engine_project", "ShatteredDreams/engine_project"),
        (f"{up}-FPS-Engine_project", "ShatteredDreams-engine_project"),
        (f"{cap}Studio", "ShatteredDreamsStudio"),
        (f"{up}_STUDIO_HOME", "SD_STUDIO_HOME"), (f"{up}_REPO", "SD_REPO"),
        (f"{up}_ENGINE_TOOLS", "SD_ENGINE_TOOLS"), (f"{up}_BUNDLE_ROOT", "SD_BUNDLE_ROOT"),
        (f"{low}_engine", "sd_engine"), (f"{low}_tools", "sd_tools"), (f"{low}_project", "sd_project"),
        (f"{low}.tool_bundle", "sd.tool_bundle"),
        (f"The {up} animation library", "The Shattered Dreams animation library"),
        (f"{up} animation library", "Shattered Dreams animation library"),
        (f"({up}, ", "(Shattered Dreams, "), (f"({up}: ", "(Shattered Dreams: "), (f"({up})", "(Shattered Dreams)"),
        (f"{up}'s", "Shattered Dreams'"), (f"{cap}'s", "Shattered Dreams'"),
        (up, "Shattered Dreams"), (cap, "Shattered Dreams"), (low, "sd"),
    ]


def main():
    if len(sys.argv) != 5 or sys.argv[3] != "--old":
        sys.exit(__doc__.splitlines()[0])
    src, out, old = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[4].strip()
    if not re.fullmatch(r"[A-Za-z][A-Za-z0-9]{1,30}", old):
        sys.exit("--old: a plain word")
    if out.exists():
        shutil.rmtree(out)
    files = 0
    for a, b in KEEP.items():
        s = src / a
        if s.is_file():
            (out / b).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(s, out / b)
            files += 1
            continue
        if not s.is_dir():
            sys.exit(f"missing in the archive: {a}")
        for f in sorted(s.rglob("*")):
            rel = f.relative_to(s).as_posix()
            if f.is_symlink() or SKIP.search(rel) or not f.is_file():
                continue
            d = out / b / rel
            d.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(f, d)
            files += 1
    (out / "sdtools" / "__init__.py").write_text(INIT)
    (out / "sdtools" / "studio_link.py").write_text(STUDIO_LINK)
    for rel, a, b in EDITS:
        p = out / rel
        t = p.read_text(encoding="utf-8")
        if t.count(a) != 1:
            sys.exit(f"{rel}: expected one match for {a.splitlines()[0]!r}, found {t.count(a)}")
        p.write_text(t.replace(a, b), encoding="utf-8")
    left, rx, fixed = [], re.compile(re.escape(old), re.I), 0
    for f in sorted(out.rglob("*")):
        if not f.is_file():
            continue
        if rx.search(f.name):
            left.append(f"path {f}")
        if f.suffix.lower() not in TEXT:
            if rx.search(f.read_bytes().decode("latin-1")):
                left.append(f"binary {f}")
            continue
        t = f.read_text(encoding="utf-8")
        n = t
        for a, b in renames(old):
            n = n.replace(a, b)
        for a, b in (("studio.sessionllm", "sessionllm"), ("studio.tooling.", "sdtools."), ("studio/tooling/", "sdtools/")):
            n = n.replace(a, b)
        if n != t:
            f.write_text(n, encoding="utf-8")
            fixed += 1
        for m in rx.finditer(n):
            left.append(f"{f}:{n.count(chr(10), 0, m.start()) + 1}")
    print(f"{files} files bundled into {out}; {fixed} rewritten")
    if left:
        print("old name left:", *left[:20], sep="\n  ", file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
