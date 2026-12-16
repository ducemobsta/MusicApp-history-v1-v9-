"""Minimal tool-calling loop showing how Toolbox plugs into any LLM client.

`llm_step(messages, tools)` is YOUR model call; it must return either
   {"tool_calls": [{"id": "...", "name": "...", "arguments": {...}}]}   - or -
   {"text": "final answer"}
Load the skills (skills/*/SKILL.md) into the system prompt, or expose them through your skill mechanism.
"""
import json
from pathlib import Path

from sdtools.assetkit import Toolbox


def system_prompt(skills_dir: str = "skills", names=("game-asset-pipeline", "game-asset-core", "image-generation", "generate2dsprite")) -> str:
    parts = []
    for n in names:
        parts.append((Path(skills_dir) / n / "SKILL.md").read_text(encoding="utf-8"))
    return "\n\n---\n\n".join(parts)


def run(llm_step, task: str, workspace: str, backend=None, max_turns: int = 40) -> str:
    tb = Toolbox(workspace, backend=backend)
    tools = tb.schemas("openai")                       # or "anthropic" / "generic"
    messages = [{"role": "system", "content": system_prompt()}, {"role": "user", "content": task}]
    for _ in range(max_turns):
        out = llm_step(messages, tools)
        if "text" in out:
            return out["text"]
        for call in out["tool_calls"]:
            result = tb.call(call["name"], call["arguments"])        # never raises; errors are structured
            messages.append({"role": "tool", "tool_call_id": call["id"], "content": json.dumps(result)})
        # NOTE: when a result contains a `preview` path (inspect_image) attach that image to your next
        # model input so the model can actually look at it.
    return "stopped: max_turns reached"
