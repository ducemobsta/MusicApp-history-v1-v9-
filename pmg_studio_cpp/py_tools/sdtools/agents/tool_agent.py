"""The tool agent: a model that carries out a plan with the studio's Python tools (System > Department models >
Tools: a model good at tool calls).

    studio agent "PLAN" [--project P] [--steps 8]

How a run goes:
  1. what tools there are: the toolbox catalogue (studio/toolbox.py, your own added tools included) ranked by the
     plan's words; when the engine has Jev, it is asked which of those the plan needs ("tools" state) and its
     picks go first -- without Jev the ranking alone decides;
  2. the tool model is shown the plan, those tools (id, what each is for, what it takes) and the studio verbs it may
     use, and answers one step at a time in constrained JSON: {"action", "tool", "args", "note"};
  3. each step runs (no shell: an argument list), its output (trimmed) goes back to the model, until it says
     "done" or the steps run out. Everything is kept in <home>/agent/<time>/log.json.

Named calls (sdtools/registry/schema.py): the studio's own commands and your bundles' scripts as function
specs with named, typed parameters. A step {"action": "call", "tool": "studio_gunsmith_range", "args":
["project=low_tide"]} is checked against the spec and turned into the command line. A tool whose risk is network
(a web search) is never run by the model: it becomes a request the user approves in the app (approvals.py), and
the app runs it. User-only tools (push to GitHub, delete, grant) are not offered at all.

The verbs (what "manage and manipulate the web tools' files" means here):
  call           a named call:              tool = the function's name, args = ["name=value", ...]
  run_tool       a toolbox tool:            tool = its id, args = its arguments
  parts          the gunsmith's parts:      args = ["--receiver", R] optional (what fits, with sizes)
  references     the map seeker's library:  the map-reference pictures and plans it has retrieved
  edit_map       a map edit for MapForge:   args = [map_id, request] (writes the ops: --ops-only)
  edit_character the character maker:       args = [request] (writes the slider ops: --ops-only)
  models         your models in the map maker (list)
  done           finished:                  note = what was done
"""
from __future__ import annotations

import json
import pathlib
import re
import subprocess
import sys
import time

from sdtools import studio_link
from sdtools.registry import toolbox as TB

ROLE = "tools"
MAX_STEPS = 12
VERBS = {
    "parts": ["gunsmith", "parts"],
    "references": ["library", "list", "--tag", "map-reference"],
    "edit_map": ["forge", "{project}", "{0}", "{1}", "--ops-only"],
    "edit_character": ["character", "{0}", "--ops-only"],
    "models": ["models", "list"],
}
SYSTEM = ("You are the studio's tool operator. Carry out the plan with the tools and verbs listed, one step per "
          "answer. Use only listed tool ids; give arguments as a list. When the plan is done, or nothing listed can "
          "do it, answer action done with a short note. Answer only with the JSON.")


def schema(tool_ids: list) -> dict:
    return {"title": "ToolStep", "type": "object", "properties": {
        "action": {"type": "string", "enum": ["call", "run_tool"] + list(VERBS) + ["done"]},
        "tool": {"type": "string", "enum": (tool_ids or ["none"]) + ["none"]},
        "args": {"type": "array", "maxItems": 12, "items": {"type": "string", "maxLength": 300}},
        "note": {"type": "string", "maxLength": 240}},
        "required": ["action", "tool", "args", "note"]}


def candidates(plan: str, cfg: dict | None, engine=None, k: int = 12) -> list:
    rows = TB.find(plan, cfg, k=k * 2) or TB.catalog(cfg)[:k]
    if engine is not None and "jev" in getattr(engine, "caps", ()):
        try:                                            # Jev's picks first, when it answers this state
            ans = engine.jev({"state": {"kind": "tools", "plan": plan[:600], "tools": [r["id"] for r in rows]}})
            picks = [str(x) for x in ((ans or {}).get("tools") or {}).get("answer") or []]
            rows = sorted(rows, key=lambda r: (r["id"] not in picks, picks.index(r["id"]) if r["id"] in picks else 0))
        except Exception:                               # noqa: BLE001 -- the ranking alone decides
            pass
    return [r for r in rows if r.get("here")][:k]


def _studio(home, argv: list, timeout_s: int = 1800) -> dict:
    return studio_link.run_studio(home, argv, timeout_s)


def _empty_parser():
    import argparse
    ap = argparse.ArgumentParser(prog="studio")
    ap.add_subparsers(dest="cmd")
    return ap


def function_specs(plan: str, rows: list, k: int = 10) -> list:
    """The specs worth showing for this plan: studio commands ranked by the plan's words, then the bundle tools the
    toolbox ranking already chose."""
    from sdtools.registry import schema as SC
    try:
        parser = studio_link.import_studio("cli").build_parser()
    except (studio_link.StudioNotLinked, ImportError, AttributeError):
        parser = None                                   # no studio linked: only the bundle tools are offered
    allspecs = SC.specs(parser, rows) if parser is not None else SC.specs(_empty_parser(), rows)
    words = set(re.findall(r"[a-z]{3,}", plan.lower()))
    def score(sp):
        t = set(re.findall(r"[a-z]{3,}", (sp["function"]["name"] + " " + sp["function"]["description"]).lower()))
        return len(words & t)
    cmds = sorted((x for x in allspecs if "x-tool" not in x), key=lambda x: -score(x))[:k]
    return cmds + [x for x in allspecs if "x-tool" in x][:k]


def call(home, spec: dict, args: list, plan: str, project: str | None) -> dict:
    from sdtools import approvals as AP
    from sdtools.registry import schema as SC
    try:
        values = SC.parse_pairs(args)
        if project and "project" in spec["function"]["parameters"]["properties"] and "project" not in values:
            values["project"] = project
        argv = SC.argv(spec, values)
    except SC.SchemaError as e:
        return {"ok": False, "err": str(e)}
    risk = spec.get("x-risk")
    if risk == "network":                      # never run by a model: the user decides in the app
        kind = "research" if argv[:1] == ["research"] else None
        if kind is None:
            return {"ok": False, "err": "that tool reaches the internet and has no approval route"}
        try:
            r = AP.request(home, kind, f"for the plan: {plan[:300]}", argv, by="tool agent")
        except AP.ApprovalError as e:
            return {"ok": False, "err": str(e)}
        return {"ok": True, "out": f"asked the user (request {r['id']}): once they approve it in the app, the app "
                                   "runs it and the pages land in the project's notes. Carry on without them."}
    if risk not in ("read", "write"):
        return {"ok": False, "err": "that tool is the user's alone"}
    if "x-tool" in spec:
        return TB.run(home, spec["x-tool"], argv)
    return _studio(home, argv)


def step(home, cfg, act: dict, tools: set, project: str | None, specs: dict | None = None,
         plan: str = "") -> dict:
    a, args = act.get("action"), [str(x) for x in act.get("args") or []][:12]
    if a == "call":
        spec = (specs or {}).get(act.get("tool"))
        if spec is None:
            return {"ok": False, "err": f"{act.get('tool')} is not one of the listed functions"}
        return call(home, spec, args, plan, project)
    if a == "run_tool":
        if act.get("tool") not in tools:
            return {"ok": False, "err": f"{act.get('tool')} is not one of the listed tools"}
        return TB.run(home, act["tool"], args, cfg)
    if a not in VERBS:
        return {"ok": False, "err": f"unknown action {a}"}
    argv = []
    for x in VERBS[a]:
        if x == "{project}":
            if not project:
                return {"ok": False, "err": "this needs a project (--project)"}
            argv.append(project)
        elif x.startswith("{") and x.endswith("}"):
            i = int(x[1:-1])
            if i >= len(args):
                return {"ok": False, "err": f"{a} needs {VERBS[a].count('{0}') + VERBS[a].count('{1}')} arguments"}
            argv.append(args[i])
        else:
            argv.append(x)
    if a == "parts":
        argv += args[:4]
    return _studio(home, argv)


def run(home, plan: str, engine, cfg: dict | None = None, project: str | None = None, steps: int = 8) -> dict:
    if engine is None or "json" not in getattr(engine, "caps", ()):
        raise TB.ToolboxError("the tool agent needs a chat model that writes JSON (System > Department models > Tools)")
    rows = candidates(plan, cfg, engine)
    fspecs = {sp["function"]["name"]: sp for sp in function_specs(plan, rows)}
    ids = [r["id"] for r in rows if not r.get("bundle")] + list(fspecs)
    listing = "\n".join(f"- {r['id']}: {r['what'][:140]} (takes {r['takes']})" for r in rows if not r.get("bundle"))
    listing += "\nFunctions (action call, args as name=value):\n" + "\n".join(
        f"- {n}: {sp['function']['description'][:120]} ({', '.join(sp['function']['parameters']['properties'])})"
        + (" [asks the user first]" if sp.get("x-risk") == "network" else "") for n, sp in fspecs.items())
    verbs = "\n".join(line.strip() for line in __doc__.split("The verbs")[1].splitlines()[1:] if line.strip()[:1].isalpha())
    msgs = [{"role": "system", "content": SYSTEM},
            {"role": "user", "content": f"Plan: {plan[:1500]}\n" + (f"Project: {project}\n" if project else "")
             + f"Tools:\n{listing}\nVerbs:\n{verbs}\nFirst step?"}]
    log, sch = [], schema(ids)
    out_dir = pathlib.Path(home) / "agent" / time.strftime("%Y%m%d-%H%M%S")
    out_dir.mkdir(parents=True, exist_ok=True)
    for k in range(max(1, min(MAX_STEPS, int(steps)))):
        act = engine.chat_json(msgs, sch, max_tokens=220, temperature=0.2, seed=k + 1, role=ROLE)
        if act.get("action") == "done":
            log.append({"step": k + 1, "done": act.get("note", "")})
            break
        res = step(home, cfg, act, set(ids), project, fspecs, plan)
        seen = (res.get("out") or "")[-1500:] + ("\nerror: " + res["err"][-500:] if res.get("err") else "")
        log.append({"step": k + 1, "act": act, "ok": res.get("ok"), "result": seen[-800:]})
        msgs += [{"role": "assistant", "content": json.dumps(act)},
                 {"role": "user", "content": f"Result ({'ok' if res.get('ok') else 'failed'}):\n{seen}\nNext step?"}]
    rep = {"ok": bool(log) and "done" in log[-1], "plan": plan, "tools": ids, "steps": log, "dir": str(out_dir)}
    (out_dir / "log.json").write_text(json.dumps(rep, indent=1))
    return rep
