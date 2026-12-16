---
name: pmg-py-to-cpp-parity-port
description: Port PMG studio Python modules (composer, performers, fx, plugins) to the C++ pmg_studio_cpp project with exact RNG parity, and prove each port against the original with JSON-lines harnesses (perform_check, fx_check). Includes CPython random clone tests, table generators, de-renaming and Termux build notes.
---

# PMG Python -> C++ parity port

Use when porting another module of the user's PMG music studio (Python) into `pmg_studio_cpp` (C++17, no deps),
or when re-checking that the C++ port still matches the Python original.

## The method (what made 10k+ parity cases come out identical)
1. Read the Python module in full; list every `random` draw and the condition it sits behind
   (`a and b and rng.random() < p` draws only when a and b hold; `x if rng.random() < p else y` draws once, first).
2. Port with `pmg::PyRandom` (include/pmg/pyrandom.h: bit-exact CPython random.Random) and `pmg::py::*`
   (include/pmg/pymath.h: round(x, n), Python %, //, clamped int()).
3. Keep Python's ORDER: dicts that feed `rng.choice(list(d))` or are iterated while drawing become ordered vectors;
   `sorted(key=...)` is stable -> `std::stable_sort`; `list.remove(x)` removes the FIRST equal element.
4. Seeds like `seed * 104729 + 3` -> compute in `__int128`, `PyRandom::seed_i128`.
5. Add a request kind to `tools/perform_check.cpp` (one JSON request per line, one JSON answer per line), then a
   section to `scripts/perform_parity.py` that builds the same requests, calls the Python original, and deep-compares
   (floats within 1e-9). Run under the ASan build too.
6. Never convert an outside double to an integer with a plain cast (UB; GCC's -fsanitize=undefined does not flag
   it): use `py::to_ll` / `py::to_int` / `JsonValue::as_int` (clamped).

## Scripts (scripts/)
| script | what it does |
|---|---|
| `perform_parity.py ROOT BIN [drums guitar forms piano idioms arrange]` | Python originals vs `perform_check`: drum engine, guitar/sub-bass, forms, pianist (incl. MIDI crc), idioms (fingering agent), energy_map / lyric_form / channels. Aliases `perform`/`compose` as `studio.music.*`. |
| `fx_parity.py ROOT BIN WORKDIR` | Python fx rack vs `fx_check` on a float64 test signal (needs numpy). Deterministic effects within 2.5e-7 of peak; reverb/LFO noise by statistics. |
| `py_mood.py` | Python mood check reference for `pmg_dsp mood` parity. |
| `gen_idioms_tables.py ROOT OUT.inc` | Generates the C++ instrument-profile / palette-kind tables from perform/idioms.py (no hand transcription). |
| `idioms_coverage.py BIN REQS.jsonl` | Tallies the embellishment counters a request set triggers (proves a parity run exercises the code). |
| `py_literal_to_json.py SRC.py NAME OUT.json` | A data-only Python literal -> JSON via ast.literal_eval (no code runs). |
| `embed_text.py SRC OUT.inc SYMBOL` | Embeds a text/JSON file in C++ as chunked raw literals. |
| `derename.py SRC DST --old NAME` | Copies a text file with every form of the old project name replaced by PMG names; exit 1 if any remain. |
| `src.py FILE.py` | Prints a plugin module without its UI panel code (DSP logic only). |
| `pyrandom_parity_test.cpp` + `pyrandom_parity_ref.py` | `g++ -std=c++17 -I include t.cpp src/core/pyrandom.cpp -o t && ./t > c.txt; python3 -I p.py > p.txt; diff c.txt p.txt` |
| `studio_parity.py ORACLE_PARENT BIN` | Python studio core vs `studio_check`: techniques, feel (place/pedal/warp), palette (static pools, picks, slots, variants) and the sound selector index (kind/tags of names, entries, estimated levels) with no sound, a sound bank and a usage ledger. ORACLE_PARENT holds `studio/` (see scratch pad #62). |
| `gen_feel_tables.py ORACLE_PARENT OUT.inc` | studio/feel.py FEELS -> `src/studio/feel_tables.inc`. |
| `gen_palette_tables.py ORACLE_PARENT OUT.inc` | studio/palette.py KINDS, pools, genre pools, bass rule, mood leans, groups, sheet kinds, BLOCK -> `src/studio/palette_tables.inc`. |
| `gen_selector_tables.py ORACLE_PARENT OUT.inc` | sound/selection/selector.py kind words, tag words, group/mood leans, manifest genre map -> `src/studio/selector_tables.inc`. |
| `make_icons.py SOURCE OUT_DIR [--box L,T,R,B] [--radius F]` | App icon set from one square artwork (Pillow): transparent rounded tile, PNG 16-1024, .ico, Android mipmaps (square + round), Linux hicolor. Works the same on Termux (`pkg install python-pillow`). |
| `bundle_py_tools.py ARCHIVE_ROOT OUT --old NAME` | Builds py_tools/ (sessionllm, sdtools registry/agents/approvals/assetkit/armature_gen) from an extracted old-studio archive: exact checked edits, studio reached via SD_STUDIO_DIR (studio_link.py), old name -> SD names, fails if any hit is left. Then run the three self-tests in py_tools/README.md. |
| `compose_fp.py ORACLE_PARENT N` | Composes N seeded briefs with the Python composer (needs ORACLE_PARENT/pmg_root -> the folder holding PMG_DataCenter) and prints a sha256 fingerprint per score: run it twice to prove determinism, and diff it against the C++ composer's fingerprints. |
| `gen_composer_tables.py ORACLE_PARENT OUT.inc` | compose/composer.py tables (every upper-case Composer class constant, module tables, pmg.KEYS / KEY_ST) -> `src/compose/composer_tables.inc`, dicts kept in order as `{"__od": [[k, v], ...]}` (read with od_get / od_items). |
| `composer_parity.py ORACLE_PARENT STUDIO_CHECK STAGE N` | Python Composer vs `studio_check` kind "composer" on N seeded sheets (every genre + extra briefs; every 3rd case injects colours / drum styles / complexity). STAGE: harmony .. hits, leads, colours, orch, perform, vary, structure, stops, finish, modulate, playable, ep_floor, choke, reclaim, or `score` (whole `Composer.run()` score + the MIDI bytes of `write_score`, passes 1-2, tail 0-2.5 s). Prints a coverage line. |
| `Makefile.dev` | The fast dev Makefile (copy to build_dev/; `make -j8`); ASan: `make CXXFLAGS="-std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -I../include"` in a copy dir. |

Always run Python that reads the user's source with `python3 -I` and keep these scripts outside the source tree.

## Termux (the user's phone) translation
- Build: `pkg install clang cmake python` then `cmake -S . -B build && cmake --build build -j4` (clang++ replaces g++;
  `__int128` and `<filesystem>` work on aarch64 clang). In Makefile.dev set `CXX=clang++`.
- ASan on Termux: `-fsanitize=address` works with clang on aarch64; drop `undefined` if the runtime is missing.
- numpy for fx_parity: `pkg install python-numpy` (pip numpy does not build on Termux).
- GCC 13 Release (-O2) gives false -Wmaybe-uninitialized on a null JsonValue moved into a container (ternary
  `x ? J(v) : J()` or `J()` assigned in a loop). Build the value in a `[[gnu::noinline]]` helper. Check Release, not
  only the dev build, before you report 0 warnings.
- Do not pipe `make` into `head`: SIGPIPE kills make mid-link and leaves a stale binary (looks like "unknown kind").
