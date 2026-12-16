"""gamekit CLI: `gamekit tools | schema | call`. JSON in, JSON out - scriptable from any pipeline."""
from __future__ import annotations

import argparse
import json
import sys

from .tools import Toolbox


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="gamekit", description=__doc__)
    ap.add_argument("--workspace", "-w", default=".", help="project root all paths are confined to (default: cwd)")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("tools", help="list tool names + one-line descriptions")
    sc = sub.add_parser("schema", help="print tool schemas")
    sc.add_argument("--format", "-f", choices=["openai", "anthropic", "generic"], default="generic")
    sc.add_argument("--no-backend-tools", action="store_true", help="omit generate_* tools (for backend-less setups)")
    call = sub.add_parser("call", help="call one tool")
    call.add_argument("tool")
    call.add_argument("--args", "-a", default="{}", help="JSON object, or '-' to read stdin")
    ns = ap.parse_args(argv)
    tb = Toolbox.from_env(ns.workspace)
    if ns.cmd == "tools":
        for s in tb.schemas("generic"):
            print(f"{s['name']:24s} {s['description'].split('. ')[0][:100]}")
        return 0
    if ns.cmd == "schema":
        print(json.dumps(tb.schemas(ns.format, include_backend_tools=not ns.no_backend_tools), indent=2))
        return 0
    raw = sys.stdin.read() if ns.args == "-" else ns.args
    res = tb.call(ns.tool, raw)
    print(json.dumps(res, indent=2))
    return 0 if res["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
