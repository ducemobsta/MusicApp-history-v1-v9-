"""Function specs for the tool model: every tool it may use, with NAMED, typed parameters, and what using it risks.

    python3 -m studio toolbox schema [--area A] [find words]     -> OpenAI-style [{"type": "function", ...}]

Two kinds of tool:
  studio commands   read off the studio's own command line (cli.build_parser): positionals and options become
                    properties (int, number, string, enum from choices, boolean for flags, arrays for repeats);
                    only the commands in COMMANDS are offered, each with its risk;
  bundle tools      your bundles' scripts (bundles.py read their argparse statically).

Risk (x-risk on every spec), and what the agent may do with it:
  read     looks only                                  run
  write    changes the studio's or a game's files      run (every run is logged; a game's changes stay reviewable)
  network  reaches the internet                        never run by a model: becomes an approval request (approvals.py)
  user     only the user, from the app                 not offered at all

argv(spec, values) turns named values into the argument list (no shell anywhere), checking each against the spec:
unknown names, wrong types, values outside choices and control characters are refused, by name.
"""
from __future__ import annotations

import argparse
import re

# command (or "command op") -> risk. What is not here is not offered to a model.
COMMANDS = {
    "status": "read", "projects": "read", "idioms": "read", "producers": "read", "sounds": "read",
    "song-list": "read", "songs": "read", "song-view": "read", "track-list": "read", "art-list": "read",
    "library list": "read", "gunsmith parts": "read", "gunsmith gauge": "read", "gunsmith range": "read",
    "toolbox list": "read", "toolbox find": "read", "toolbox help": "read", "doctor": "read",
    # (delta 131) the asset kit (its tools check their own arguments) and the armature (delta 130)
    "assetkit tools": "read", "assetkit schema": "read", "assetkit skills": "read", "assetkit call": "write",
    "armature clips": "read", "armature rig": "write", "armature make": "write", "armature sprites": "write",
    "armature equip": "write", "armature pack": "write", "armature video": "write",
    "gunsmith build": "write", "gunsmith tune": "write", "piano": "write", "sfx make": "write", "sfx kit": "write",
    "sfx match": "write", "song": "write", "song-edit": "write", "level": "write", "story write": "write",
    "vcs status": "read", "vcs propose": "write",
    "research": "network", "vcs push": "user", "vcs create": "user", "vcs publish": "user", "vcs login": "user",
    "delete": "user", "approvals grant": "user", "approvals deny": "user",
    # delta 23: the generators (decals, pictures, effects), the gun skins and the vision checks
    "decal list": "read", "decal make": "write", "decal pack": "write", "decal asset": "write",
    "image list": "read", "image spec": "read", "image render": "write", "image turnaround": "write",
    "image sheet8": "write", "image picture": "write", "image texture": "write",
    "fx list": "read", "fx spec": "read", "fx bake": "write", "fx save": "write", "fx place": "write", "fx gun": "write",
    "gunsmith skin": "write",
    "vision base": "read", "vision base-check": "read", "vision check": "write", "vision tokens": "user",
    "models import": "write", "models lods": "write",
    "vision corpus": "write", "vision models": "read", "vision train": "user", "vision finetune": "user",
    # delta 26: Stable Diffusion 1.5 -- a model may draw and place pictures; building and downloading are the user's
    "sd status": "read", "sd queue": "read", "sd make": "write", "sd edit": "write", "sd use": "write",
    "sd colab-pack": "write", "sd setup": "user", "sd download": "user", "sd colab-import": "user",
    # delta 36: MAP-Elites maps and the socket armory -- a model may generate, build and file; installing a pack
    # (somebody's zip) is the user's
    "map-elites": "write", "gunsmith armory-list": "read", "gunsmith armory-build": "write",
    "gunsmith forge-import": "write", "gunsmith armory-install": "user",
    # delta 37: a game's own guns / arms / enemies, and the armory's watertight check
    "gunsmith own": "write", "gunsmith armory-check": "write",
    # delta 38: what a game cost (read), the fpskit arenas / campaign levels as maps of the game (write)
    "budget": "read", "fps-map": "write", "world-map": "write", "horror-map": "write",
    # delta 47: the workflow contract -- a model may read where a game stands and plan it (story, brief, review);
    # approving, sending back and building an approved plan are the user's, and so are the engines and the games
    "workflow contract": "read", "workflow status": "read", "workflow plan": "write", "workflow revise": "write",
    "workflow approve": "user", "workflow send-back": "user", "workflow build": "user",
    # delta 49: joints placed on a GLB for the Rig fix-up page (writes only the studio's rigs folder)
    "autorig": "write",
    # delta 50: the music desk, one small step per call (the desk screen shows each one)
    "desk-new": "write", "desk-set": "write", "desk-plan": "write", "desk-render": "write", "desk-mix": "write",
    "desk-part": "write", "desk-listen": "read", "desk-show": "read", "desk-list": "read", "desk-settings": "read",
    "desk-done": "write",
    # delta 53: the DSP plugins on the desk
    "desk-plugin": "write", "desk-tweak": "write", "desk-fx": "write", "desk-plugins": "read",
    # delta 56: note writers, part effects and the mood check on the desk
    "desk-pattern": "write", "desk-part-fx": "write", "desk-mood": "read",
    # delta 84: the DAW's edits are the user's (Music desk > Edit, Save, Apply edits): a model never applies them
    "desk-apply": "user",
    # delta 112: checks cinema / pack clip files and stage scenes (reads JSON only)
    "cinema-check": "read",
    # delta 57: the hybrid game design (game types, roles, modes, hub, lobby, store, engine gaps)
    "design": "write",
    "games list": "read", "games show": "read", "games adopt": "user", "games pin": "user",
    "engines list": "read", "engines show": "read", "engines new": "user", "engines bump": "user",
    "engines override": "user", "engines tree": "user",
    # delta 39: a stage from a picture (img2world) and what a game draws (write / read)
    "stage": "write", "gunsmith draw-check": "read",
    # delta 80: the Forge generator -- a model may look, forge and fill; removing is the user's
    # delta 88: sprite sheet -> rig (a model may detect, place joints and make clips) and the multi-engine flow
    "sprite-rig detect": "read", "sprite-rig list": "read", "sprite-rig joints": "write", "sprite-rig clip": "write",
    "flow show": "read", "flow validate": "read", "flow start": "write", "flow link": "write", "flow unlink": "write",
    # delta 91: the music studio -- a model may list, look, make, import, render and export; the page is the user's
    "mstudio list": "read", "mstudio show": "read", "mstudio sources": "read", "mstudio plugins": "read",
    "mstudio new": "write", "mstudio import": "write", "mstudio render": "write", "mstudio export": "write",
    "forge-gen list": "read", "forge-gen schema": "read", "forge-gen make": "write", "forge-gen need": "write",
    "forge-gen fill": "write", "forge-gen promote": "write", "forge-gen remove": "user",
    # delta 120: the Forge pipelines -- a model may look, forge, resume and publish; bringing in clothing (a licence
    # statement) is the user's
    "forge-pipe generators": "read", "forge-pipe profiles": "read", "forge-pipe gametok": "read",
    "forge-pipe garments": "read", "forge-pipe jobs": "read", "forge-pipe status": "read", "forge-pipe history": "read",
    "forge-pipe character": "write", "forge-pipe stage": "write", "forge-pipe run": "write",
    "forge-pipe regenerate": "write", "forge-pipe cancel": "write", "forge-pipe publish": "write",
    "forge-pipe genre-art": "write", "forge-pipe garment-add": "user",
    "forge-pipe gametok-index": "write", "forge-pipe gametok-similar": "read",
    # delta 122: the studio advisor -- asking logs a decision; confirming one is a training label, so it is yours
    "advise catalog": "read", "advise decisions": "read", "advise job": "write", "advise need": "write",
    "advise idea": "write", "advise corpus": "write", "advise confirm": "user",
    # delta 81: GameTok 3D on your GLBs -- the licence, your categories and training are yours; a model may draw
    # the representations and ask the vision model for labels
    "vision index": "write", "vision represent": "write", "vision label": "write", "vision licence": "user",
    "vision category": "user", "vision train3d": "user",
    # delta 82: the radio -- a model may plan the stations and file a song; rendering every song is the user's
    "radio list": "read", "radio show": "read", "radio plan": "write", "radio add": "write", "radio make": "user",
    # delta 83: the licence ledger -- a model may read it; recording plans, terms, proof and assets is the user's
    "licence status": "read", "licence check": "read", "licence plan": "user", "licence terms": "user",
    "licence evidence": "user", "licence add": "user", "licence export": "user",
    # delta 192: Moveset Forge and the pipelines -- a model may make, check and set a style and run a pipeline;
    # removing a saved style is the user's. fighter-map is a step of the fighter pipeline.
    "moveset moves": "read", "moveset styles": "read", "moveset list": "read", "moveset show": "read",
    "moveset check": "read", "moveset make": "write", "moveset apply": "write", "moveset remove": "user",
    "pipeline list": "read", "pipeline show": "read", "pipeline status": "read", "pipeline jobs": "read",
    "pipeline start": "write", "pipeline run": "write", "pipeline cancel": "write",
    "fighter-map": "write", "fighter-stages": "read",
}
SKIP_DESTS = {"help", "home", "json", "cmd", "op"}
CTRL = re.compile(r"[\x00-\x08\x0b-\x1f]")


class SchemaError(ValueError):
    pass


def _subparsers(ap: argparse.ArgumentParser) -> dict:
    for act in ap._actions:                                   # argparse keeps them here (stable since 3.2)
        if isinstance(act, argparse._SubParsersAction):
            return dict(act.choices)
    return {}


def _helps(ap: argparse.ArgumentParser) -> dict:
    for act in ap._actions:
        if isinstance(act, argparse._SubParsersAction):
            return {c.dest: c.help or "" for c in act._choices_actions}
    return {}


def _prop(act: argparse.Action) -> dict:
    if isinstance(act, (argparse._StoreTrueAction, argparse._StoreFalseAction)):
        return {"type": "boolean"}
    t = {int: "integer", float: "number"}.get(act.type, "string")
    p = {"type": t}
    if act.choices and not isinstance(act.choices, dict):
        p["enum"] = [c for c in act.choices if c != ""]
    if isinstance(act, argparse._AppendAction) or act.nargs in ("+", "*"):
        p = {"type": "array", "items": p, "maxItems": 12}
    if act.default not in (None, argparse.SUPPRESS, [], "") and not isinstance(act.default, (dict,)):
        p["default"] = act.default
    if act.help and act.help != argparse.SUPPRESS:
        p["description"] = str(act.help)[:240]
    return p


def command_spec(ap: argparse.ArgumentParser, key: str) -> dict:
    """The spec of one offered command: "song", or "gunsmith range" (a command with an op)."""
    cmd, _, op = key.partition(" ")
    sp = _subparsers(ap).get(cmd)
    if sp is None:
        raise SchemaError(f"no command {cmd}")
    props, required, order = {}, [], []
    for act in sp._actions:
        if act.dest == "op" and not act.option_strings:
            if op and act.choices and op not in act.choices:
                raise SchemaError(f"{cmd} has no op {op}")
            order.append("=" + op)                        # the op, where the command line puts it
            continue
        if act.dest in SKIP_DESTS or act.dest == argparse.SUPPRESS or act.nargs == argparse.REMAINDER:
            continue
        name = act.dest
        props[name] = _prop(act)
        if not act.option_strings:
            order.append(name)
            if act.nargs not in ("?", "*"):
                required.append(name)
        elif act.required:
            required.append(name)
    fname = "studio_" + re.sub(r"[^a-z0-9]+", "_", key)
    return {"type": "function", "x-risk": COMMANDS[key], "x-argv": [cmd],
            "x-positional": order, "x-flags": {a.dest: a.option_strings[-1] for a in sp._actions if a.option_strings
                                                and a.dest not in SKIP_DESTS},
            "function": {"name": fname, "description": (_helps(ap).get(cmd) or sp.description or
                                                        f"studio {key}")[:400],
                         "parameters": {"type": "object", "properties": props, "required": required,
                                        "additionalProperties": False}}}


def bundle_spec(row: dict) -> dict:
    props, required, order, flags = {}, [], [], {}
    for q in row.get("params") or []:
        if q["kind"] == "bool":
            props[q["name"]] = {"type": "boolean"}
        else:
            base = {"type": {"int": "integer", "float": "number"}.get(q["type"], "string")}
            if q.get("choices"):
                base["enum"] = q["choices"]
            props[q["name"]] = {"type": "array", "items": base, "maxItems": 12} if q["kind"] == "list" else base
        if q.get("help"):
            props[q["name"]]["description"] = q["help"][:200]
        if q["positional"]:
            order.append(q["name"])
        else:
            flags[q["name"]] = q["flag"]
        if q.get("required"):
            required.append(q["name"])
    return {"type": "function", "x-risk": "write", "x-tool": row["id"], "x-positional": order, "x-flags": flags,
            "function": {"name": "tool_" + re.sub(r"[^a-z0-9]+", "_", row["id"].lower())[:60],
                         "description": f"{row['what']} ({row.get('bundle', '')}, {row.get('runtime', '')})"[:400],
                         "parameters": {"type": "object", "properties": props, "required": required,
                                        "additionalProperties": False}}}


def specs(ap, rows: list = (), only: set | None = None) -> list:
    """Every offered command's spec (minus the user-only ones), then the bundle tools in rows."""
    out = []
    for key, risk in COMMANDS.items():
        if risk == "user" or (only and key not in only):
            continue
        try:
            out.append(command_spec(ap, key))
        except SchemaError:
            continue
    out += [bundle_spec(r) for r in rows if r.get("params") is not None and r.get("bundle")]
    return out


def _check(name: str, prop: dict, v):
    t = prop.get("type")
    if t == "boolean":
        if not isinstance(v, bool):
            raise SchemaError(f"{name}: true or false")
        return v
    if t == "array":
        vs = v if isinstance(v, list) else [v]
        if len(vs) > prop.get("maxItems", 12):
            raise SchemaError(f"{name}: at most {prop.get('maxItems', 12)} values")
        return [_check(name, prop["items"], x) for x in vs]
    if t in ("integer", "number"):
        if isinstance(v, bool):
            raise SchemaError(f"{name}: a number")
        try:
            x = int(v) if t == "integer" and float(v) == int(float(v)) else float(v)
        except (TypeError, ValueError):
            raise SchemaError(f"{name}: a number") from None
        if t == "integer" and not isinstance(x, int):
            raise SchemaError(f"{name}: a whole number")
        v = x
    else:
        v = str(v)
        if CTRL.search(v) or len(v) > 2000:
            raise SchemaError(f"{name}: plain text up to 2000 characters")
    if "enum" in prop and str(v) not in [str(e) for e in prop["enum"]]:
        raise SchemaError(f"{name}: one of {', '.join(map(str, prop['enum']))}")
    return v


def argv(spec: dict, values: dict) -> list:
    """Named values -> the argument list the spec's command takes: the command and its op, the --flags as
    --flag=value (a value that starts with "-" stays a value), then "--" and the positionals (a positional that
    starts with "-" is never read as an option)."""
    params = spec["function"]["parameters"]
    props, values = params["properties"], dict(values or {})
    unknown = [k for k in values if k not in props]
    if unknown:
        raise SchemaError(f"{spec['function']['name']} has no {', '.join(unknown)} "
                          f"(it takes {', '.join(props) or 'nothing'})")
    missing = [k for k in params.get("required", []) if k not in values]
    if missing:
        raise SchemaError(f"{spec['function']['name']} needs {', '.join(missing)}")
    # a bundle tool may not use argparse ("--" or --flag=value could mean nothing to it): its values may not start
    # with "-" at all, and it gets the plain form
    bundle = "x-tool" in spec
    out, pos = list(spec.get("x-argv") or []), []

    def plain(name, x):
        if bundle and str(x).startswith("-"):
            raise SchemaError(f"{name}: a value that starts with '-' is not taken by this tool")
        return str(x)

    # an op the parser takes AFTER a positional ("story P write", "radio P plan") stays in its place among the
    # positionals (delta 82: it used to be put before them, so argparse read the op as the project); an op that
    # comes first ("vision label PATH") stays right after the command, as before
    seq = list(spec.get("x-positional", []))
    first_op = next((i for i, n in enumerate(seq) if n.startswith("=")), len(seq))
    op_after = any(not n.startswith("=") for n in seq[:first_op])
    for name in seq:
        if name.startswith("="):
            (pos if op_after else out).append(name[1:])
        elif name in values:
            v = _check(name, props[name], values[name])
            pos += [plain(name, x) for x in v] if isinstance(v, list) else [plain(name, v)]
    for name, flag in (spec.get("x-flags") or {}).items():
        if name not in values:
            continue
        v = _check(name, props[name], values[name])
        if props[name].get("type") == "boolean":
            if v:
                out.append(flag)
        elif bundle:
            for x in (v if isinstance(v, list) else [v]):
                out += [flag, plain(name, x)]
        else:
            out += [f"{flag}={x}" for x in (v if isinstance(v, list) else [v])]
    if bundle:
        head = len(spec.get("x-argv") or [])
        return out[:head] + pos + out[head:]
    if pos:
        out += ["--"] + pos
    return out


def parse_pairs(args: list) -> dict:
    """["name=value", ...] (what a small model writes most reliably) -> {name: value}; true/false and numbers read."""
    out = {}
    for a in args or []:
        k, sep, v = str(a).partition("=")
        if not sep or not re.fullmatch(r"[a-z_][a-z0-9_]{0,40}", k.strip()):
            raise SchemaError(f"arguments are name=value, not {a!r}")
        k, v = k.strip(), v.strip()
        val = True if v.lower() == "true" else False if v.lower() == "false" else v
        if k in out:
            out[k] = (out[k] if isinstance(out[k], list) else [out[k]]) + [val]
        else:
            out[k] = val
    return out
