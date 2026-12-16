"""The user's approval gate: what a model may only ASK for.

Some actions reach outside the phone or cannot be taken back: a web search (w3m / lynx), a push to GitHub, a pull
request. A model (the tool agent, the studio's departments) never runs them. It files a request here; the app shows
it (what, why, the exact command it will become); only the user's tap grants it, and the app -- not the model --
then runs the command. A grant is one use, for that request only, and expires.

    request(home, kind, detail, argv, by)  -> {"id", ...}       a model asks
    pending(home)                          -> [requests]          the app lists
    grant(home, id) / deny(home, id)                              the user decides (the app's buttons)
    take(home, id, kind)                   -> request             the app's runner consumes a grant once

Every file is under <home>/approvals/: <id>.json, written atomically. The argv a request carries is checked against
the kind's own allow-list when it is filed (KINDS), so a granted request can only ever run what it said.
"""
from __future__ import annotations

import json
import os
import pathlib
import re
import secrets
import time

TTL_S = 15 * 60                         # a request (and a grant) lives 15 minutes
MAX_PENDING = 20
ID = re.compile(r"^[a-f0-9]{16}$")
# kind -> (what it does, the studio command it may become: the argv must start with this)
KINDS = {
    "research": ("look something up on the web (w3m / lynx, sandboxed)", ["research"]),
    "github_push": ("push a game to its GitHub repository", ["vcs", "push"]),
    "github_pr": ("push an AI commit branch and open a pull request on GitHub", ["vcs", "publish"]),
    "github_create": ("create a GitHub repository for a game and push it", ["vcs", "create"]),
}
SAFE_ARG = re.compile(r"^[^\x00-\x1f]{0,400}$")


class ApprovalError(ValueError):
    pass


def _dir(home) -> pathlib.Path:
    d = pathlib.Path(home) / "approvals"
    d.mkdir(parents=True, exist_ok=True)
    return d


def _write(path: pathlib.Path, obj: dict):
    tmp = path.with_suffix(".tmp")
    tmp.write_text(json.dumps(obj, indent=1))
    os.replace(tmp, path)


def _load(home, rid: str) -> dict:
    if not ID.match(rid or ""):
        raise ApprovalError("not a request id")
    p = _dir(home) / f"{rid}.json"
    try:
        return json.loads(p.read_text())
    except (OSError, ValueError):
        raise ApprovalError(f"no request {rid}") from None


def _expired(r: dict, now: float | None = None) -> bool:
    return (now or time.time()) - float(r.get("at", 0)) > TTL_S


def request(home, kind: str, detail: str, argv: list, by: str = "model") -> dict:
    """File a request. argv: the studio command it would run (checked against the kind's allow-list now)."""
    if kind not in KINDS:
        raise ApprovalError(f"kind: {', '.join(KINDS)}")
    prefix = KINDS[kind][1]
    argv = [str(a) for a in argv]
    if argv[:len(prefix)] != prefix or len(argv) > 24 or not all(SAFE_ARG.match(a) for a in argv):
        raise ApprovalError(f"a {kind} request runs `{' '.join(prefix)} ...` and nothing else")
    if len(pending(home)) >= MAX_PENDING:
        raise ApprovalError("too many requests waiting: answer the ones in the app first")
    rid = secrets.token_hex(8)
    r = {"id": rid, "kind": kind, "what": KINDS[kind][0], "detail": str(detail)[:600], "argv": argv,
         "by": str(by)[:60], "at": time.time(), "state": "pending"}
    _write(_dir(home) / f"{rid}.json", r)
    return r


def pending(home) -> list:
    out, now = [], time.time()
    for p in sorted(_dir(home).glob("*.json")):
        try:
            r = json.loads(p.read_text())
        except (OSError, ValueError):
            continue
        if _expired(r, now):
            p.unlink(missing_ok=True)                   # stale: gone (it can be asked again)
            continue
        if r.get("state") == "pending":
            out.append(r)
    return out


def _decide(home, rid: str, state: str) -> dict:
    r = _load(home, rid)
    if _expired(r):
        raise ApprovalError("that request has expired")
    if r.get("state") != "pending":
        raise ApprovalError(f"that request is already {r.get('state')}")
    r["state"], r["decided"] = state, time.time()
    _write(_dir(home) / f"{rid}.json", r)
    return r


def grant(home, rid: str) -> dict:
    """The user said yes (only the app calls this, from a button)."""
    return _decide(home, rid, "granted")


def deny(home, rid: str) -> dict:
    return _decide(home, rid, "denied")


def take(home, rid: str, kind: str) -> dict:
    """Consume a grant once: the request, which the caller then runs exactly as filed."""
    r = _load(home, rid)
    if r.get("kind") != kind:
        raise ApprovalError(f"that request is for {r.get('kind')}, not {kind}")
    if r.get("state") != "granted":
        raise ApprovalError("that request has not been approved")
    if time.time() - float(r.get("decided", 0)) > TTL_S:
        raise ApprovalError("that approval has expired")
    # checked again here, not only when filed: a request file written by anything else must not run more
    argv = r.get("argv")
    prefix = KINDS.get(kind, ("", [None]))[1]
    if (not isinstance(argv, list) or not all(isinstance(a, str) and SAFE_ARG.match(a) for a in argv)
            or argv[:len(prefix)] != prefix or len(argv) > 24):
        raise ApprovalError(f"that request does not run `{' '.join(map(str, prefix))} ...`: refused")
    r["state"], r["used"] = "used", time.time()
    _write(_dir(home) / f"{rid}.json", r)
    return r
