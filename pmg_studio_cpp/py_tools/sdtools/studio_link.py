"""Where the old Python studio is, for the tools that drive it (the tool agent's studio commands, the toolbox's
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
