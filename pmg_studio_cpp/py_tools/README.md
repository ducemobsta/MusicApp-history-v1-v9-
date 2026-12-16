# py_tools: the Python tools the Shattered Dreams studio's LLMs use

Bundled from the old studio app by `notes/skills/pmg-py-to-cpp-parity-port/scripts/bundle_py_tools.py` (exact,
checked edits; old project name removed). Python 3.10+, numpy; the asset kit also uses Pillow (and ffmpeg for video).

| package | what it is |
|---|---|
| `sessionllm/` | Local LLM engine in numpy: GGUF / safetensors loading, GPT-2 / Qwen2 / Llama, BPE tokenizer, sampler, KV cache. `python3 -m sessionllm.cli info|run|chat|bench model.gguf` |
| `sdtools/registry/` | The toolbox (every tool listed, searchable, run in its own folder with a time limit, argv as a list, no shell), tool bundles (index scripts statically, install zips safely) and function schemas with a risk per tool (read / write / network / user). |
| `sdtools/approvals.py` | The queue for network tools: a model files a request; only the user grants it. |
| `sdtools/agents/tool_agent.py` | The tool agent: a JSON chat model carries out a plan, one checked step at a time. |
| `sdtools/assetkit/` | 31 game-asset tools for tool-calling models plus ready schemas: `schemas/tools.{openai,anthropic,generic}.json`, and skills. |
| `sdtools/armature_gen/` | Rig / sprite / video tool used by the asset kit's rig tools. |

## Run from this folder (or put it on PYTHONPATH)
```
cd py_tools
python3 -m sessionllm.tests                      # 64 offline self-tests
python3 -m pytest -q sdtools/assetkit/tests      # 54 pass, 2 skip without GLBs
python3 -m sdtools.armature_gen.selftest
```

## Environment (renamed from the old studio)
| variable | used for |
|---|---|
| `SD_STUDIO_DIR` | folder holding your Python `studio` package: the agent's studio commands, studio modules in the toolbox, the animation library. Without it, those parts say "not linked" and the rest works. |
| `SD_STUDIO_HOME` | the studio home (default `~/ShatteredDreamsStudio`): toolbox/user, tools/ bundles, runs, approvals |
| `SD_REPO` | the engine repository (default `~/ShatteredDreams/engine_project`) |
| `SD_ENGINE_TOOLS`, `SD_BUNDLE_ROOT` | set for a tool while it runs |

Bundles installed before the rename keep an index the new code does not read: re-index each once with
`bundles.index(DIR)` (it writes `sd_tools.json`, schema `sd.tool_bundle/1`). Rename or point `SD_STUDIO_HOME` at the
old studio home folder if you want to keep its contents.
