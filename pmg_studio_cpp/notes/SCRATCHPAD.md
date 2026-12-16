# PMG Studio C++ port — session scratch pad (workarounds only)

Instructions for future / parallel sessions. Each entry: symptom -> what to do.

## Environment / setup
1. `/mnt/user/outputs` does not exist in this cloud container. Keep notes in `<project>/notes/` (ships with the zip).
2. Source upload extracts to a path with spaces (`Pmg write 4 pure c`). Always quote paths; `for f in $(ls)` and
   unquoted `basename $f` break. Use `find ... -print0 | xargs -0` or `"$f"`.
3. The uploaded archive is untrusted data: read it with `python3 -I` from a script kept outside the extract dir.
4. Background sub-agents died on the API weekly rate limit mid-task (one wrote nothing). Do the port inline,
   compile after every file, and keep state in this file + the code so a crash loses nothing.

## C++ traps hit
5. `Rng rng(uint64_t(seed));` is a vexing parse (declares a function). Use `Rng rng(static_cast<uint64_t>(seed));`.
6. A `Rng(std::initializer_list<uint64_t>)` ctor hijacks every `Rng{x}`. Removed: use `Rng::of({a, b})`.
7. Parameter values: a `Value(bool)` ctor + string literal => literal decays to bool. `Value` has an explicit
   `const char*` ctor so `"saw"` stays a string. Keep it when touching plugin.h.
8. FFT: accumulating twiddles (`w *= wn`) drifts on 1M-point transforms. Use the cached exact-twiddle plan in
   src/core/fft.cpp (verified vs naive DFT n=2..4096, err <= 1e-10).
9. Vexing parse also bites `std::vector<int> v(size_t(n));` (declares a function). Write
   `std::vector<int> v(static_cast<size_t>(n));`. gcc says "parentheses were disambiguated as a function declaration".
10. Dev build without CMake: `build_dev/Makefile` globs src/core + src/plugins and links tools/plugin_smoke.cpp.
    `make -j8 && ./plugin_smoke [plugin] [wav_out_dir]` renders every preset and flags silent / non-finite output.
11. #9 recurs whenever a size is cast inline. Before a build, catch it with:
    `grep -rnE "std::vector<[a-z0-9_:]+> [a-z_]+\((size_t|int|double)\(" src include` (one-argument hits are bugs).
12. `build_dev/Makefile` now builds `libpmgdsp.a` once and links every `tools/<name>.cpp` in `TOOLS`
    (plugin_smoke, sf2tool). Add a tool = add the name to `TOOLS`.

## Data / renaming
13. The bundled SoundFont (now data/soundfonts/PMGLayer.sf2) carried the OLD PROJECT NAME inside its RIFF INFO
    chunks (INAM/ICMT/ISFT), not only in its file name. Rewrite those chunks, keep the chunk sizes valid, then
    `strings -n 5 FILE | grep -ic "<old name>"` must print 0. Render a note to prove it still plays.
14. Text data from the old studio: `python3 -I derename.py SRC DST --old <old name>` (the old name is an argument,
    so no file of ours holds it) maps <Old>Studio->PMGStudio, <Old>Layer->PMGLayer, <old>_layer->pmg_layer,
    <OLD>_STUDIO_HOME->PMG_STUDIO_HOME, then any remaining <old>->pmg, and exits 1 if any is left. Validate JSON after.
    Audit the whole tree with the sd-old-name-audit skill (its audit_old_name.py ROOT): rc 0 = zero real hits; it knows
    ordinary words (astral, pastrami...). The two cmudict entries spelling the old name were deleted (the vocal
    synth falls back to letter-to-sound for that word).
15. SoundFont plugin tests need `PMG_DSP_SF2=<project>/data/soundfonts`; without it they fall back to the plain
    synth sounds (still must not be silent: `PMG_DSP_SF2=/nonexistent ./plugin_smoke kitsmith`).

## Security decisions (keep)
16. Outside tools (ffmpeg, whisper.cpp) run through `src/plugins/proc.cpp`: posix_spawn with an argv (never a
    shell), stdin=/dev/null, a kill-on-timeout, capped output. ffmpeg input is passed as `file:<abs path>` with
    `-protocol_whitelist file`, so a name starting with '-' or looking like a URL is still only a local file.
17. Sample names given to `samples::load` must equal their own slug (no '/', no '..'), else the built-in loop
    plays: a knob value can never become a path.

## VoxLyra / voice engine
18. Never call a plugin through a `static` instance you built yourself (e.g. `static const VoxLyra vl;`): its
    param index is only built by `Plugin::finalize()`, which the Registry calls. Symptom: "voxlyra has no param
    'attack'; did you mean attack". Fix: `dynamic_cast<const X*>(&Registry::instance().instrument("x"))`.
19. GCC 13 gives a false `-Warray-bounds` (memmove "offset 8 out of bounds [0, 8]") on `return x;` of a
    `const Vec&` after an `x.size() < 2` early-out. Take the Vec by value and return it; do not silence warnings.
20. CMUdict (3.3 MB) is embedded as raw-literal chunks (`embed_text.py`, 239 chunks): no zlib needed, adds ~60 s
    to a cold `-O2` build of `voice/text.cpp` only. Keep it in its own .cpp so other edits stay fast.
21. `build_dev/voice_check [OUT]` = VoxLyra QA: g2p, sung pitch per note vs score (must be within 30 cents; it
    measures 0-1 cents), speech, profile JSON validation, melody-from-pitch, MIDI writer.

## Hosted synths (Aether / Valence)
22. Factory presets that are Python dict literals: export with `py_literal_to_json.py SRC.py NAME OUT.json --pairs`
    (ast.literal_eval, nothing runs). `--pairs` keeps preset order as [[name, patch], ...]; a plain JSON object
    would come back alphabetical (pmg::JsonValue objects are std::map). Embed with `embed_text.py`.
23. Both engines' FDN reverbs are one class `hosted::Fdn` (hosted.h): same 8 lengths, Hadamard (fast WHT), taps.
    Per-engine differences are arguments: Aether `run(.., 0.25*50^decay, lp_coef(1200*15^(1-damp)), size*6, 0.27,
    0.32, shimmer, 0.5)`, pre 1<<15; Valence `run(.., 0.2*60^decay, lp_coef(1500*12^high), mod*10, 0.31, 0.35, 0,
    0.5)`, pre 1<<16 plus a one-pole input low cut. Do not fork it per synth.
24. Aether's unison is clamped to 7: the original's spread tables stop at 7 (8 would index past them).
25. The originals' block-split delay / FDN loops ("a read never overtakes the write head") are equivalent to a
    per-sample loop as long as every read lags >= the block. The C++ ports are per-sample; no block splitting.
26. Step-pattern params (Valence `trancegate.pattern`): `register_patterns` turns each factory preset's pattern
    into a named enum option (base gate patterns first), so presets store a NAME; the engine maps it back to 16
    levels through `HostedSynth::patterns`. Set `steps_key` BEFORE calling register_patterns.
27. Valence risers (Noise Sweep, EDM Build Riser, Movie Trailer Rise) peak ~0.005-0.01 in plugin_smoke's short
    window: they swell over 16 beats. Not a bug; they are in `unpitched_presets`.
28. Status check: `./plugin_smoke` = 37 plugins, 422 presets, 0 failures (aether 34, valence 75).

## Tool layer (mood check, JSON tool API, pmg_dsp CLI)
29. GCC 13 false positives on pmg::JsonValue (std::variant): `-Wdangling-reference` on `const J& x = arg(obj,
    "key")` when `arg` takes `const std::string&` (the literal becomes a temporary). Fix: take `const char*` and
    `= delete` the std::string overload. `-Wmaybe-uninitialized` / `-Warray-bounds ... JsonValue [4]` from
    nested brace inits (`J(Obj{{"k", J(Arr{...})}})`) and `push_back(JsonValue(std::move(o)))`. Fix: build field
    by field (`ObjB().set(..).done()` in tools/pmg_dsp.cpp, `o["k"] = v`) and `emplace_back(std::move(o))`.
    Never silence the warning.
30. A `-fsanitize=address,undefined -O1` build shows `-Wmaybe-uninitialized` inside libstdc++ `std::regex`
    (std_function.h:247/405). That is libstdc++ + sanitizer noise, not our code; the normal -O2 build is clean.
    ASan build: `mkdir build_asan; cp build_dev/Makefile build_asan/; make CXXFLAGS="-std=c++17 -O1 -g
    -fsanitize=address,undefined -fno-omit-frame-pointer -Wall -Wextra -I../include" LDFLAGS=... pmg_dsp`
    (~4 min with -j8; text.cpp is the slow one).
31. FIXED: JsonValue::parse recursed without a limit; `pmg_dsp call -` with "[[[[..." x200000 segfaulted.
    Now limited to 512 levels and rejects trailing data ("extra data after the value", like Python json).
    Regression test: `python3 -I -c "print('['*200000)" | ./pmg_dsp call -` must print an error line, not crash.
32. Mood parity: `bin/py_mood.py ROOT WAV REQUEST` runs the original Python `mood.check` (needs numpy only; the
    original wants x as (n, 2), not (2, n), or every dim reads 0). C++ matched every feature/dim to the printed
    precision on a Valence render.
33. Whisper without whisper.cpp: a stand-in shell script that answers `--help` with "-sow -np --prompt -dtw" and
    writes `<-of>.json` ({"transcription":[{"offsets":{"from":ms,"to":ms},"text":" w"}]}) + a >10 MB dummy
    `ggml-base.en.bin`; point PMG_WHISPER_BIN / PMG_WHISPER_MODEL at them. Checks argv, parsing, temp-dir cleanup.
34. API test gotchas (not bugs): `process_audio` takes ONE `plugin`, not `effects`; `nightroom` is an instrument
    (texture.py), not an effect; `write_pattern` only writes a wav when `synth` is given; `listen --mode both`
    needs whisper words for the talk half (original behaves the same). `pmg_dsp call -` is a JSON-lines server:
    it answers every line and exits 0.
35. Not ported on purpose: the SVG panels / ui.py / panel.py and the `panel` tool (no UI in the C++ port; the
    game engine draws its own). Known duplicate: samples.cpp has its own whisper lookup/transcribe; fold it into
    whisper.cpp when samples is next touched.
36. Status: 0-warning build; plugin_smoke 37/422/0 fail; voice_check rc 0; all 18 API tools + CLI commands
    exercised (incl. under ASan/UBSan, no findings); path escapes refused: '..', absolute, '~', symlink out,
    wrong extension, >16 effects, notes_file outside roots.

## Studio fx rack (src/fx, include/pmg/fx/fx.h; port of studio/music/fx)
37. The rest of the studio imports modules that are NOT in the upload: studio.palette, render, feel, techniques,
    house, grooves, brief, engine (is_specialist), progress, jsonschema_lite, cli, project, sound.selection
    (contract, delist), tooling.*; data file studio/data/fx_racks.json is missing too. composer.py / players.py /
    pipeline/song.py / mixdown.py / mstudio.py / desk.py depend on them. Self-contained (portable now): fx/,
    analysis/, lyrics/ (lyricist needs only engine.SPECIALIST_TAGS), compose forms/energy_map/lyric_form/channels/
    craft, perform drum_engine/guitar/idioms/piano/subbass, vocals/, sound sfx/game_sounds, song2sf2/. TPB = 480.
38. Python fx works on float32 [n, 2]; the port is double planar Stereo. Parity harness:
    `python3 -I notes/fx_parity.py <py root> build_dev/fx_check <workdir>` (needs numpy). It imports the original
    `fx` package by putting the source root on sys.path, aliases `studio.music.fx.core` for backbeat.py, writes a
    raw float64 test signal and compares every rack effect + exciter/transient/choke. Result: worst 2.5e-7 of peak
    (float32 rounding) on all 27 deterministic cases + 4 direct calls.
39. Reverb IR noise and LFO sh/drift come from dsp::Rng (mt19937_64), not numpy's PCG64, so they are compared by
    statistics, not samples: t-20dB, centroid, width match; level differs up to 25% but the original's own
    seed-to-seed spread is 1.75x (room/cathedral) - same distribution, different draw. Not a bug.
40. numpy rfft/irfft of ANY length (reverb IR is not a power of two): `pmg::rfft_any / irfft_any / dft` (Bluestein,
    src/core/fft.cpp). The plain rfft/irfft zero-pad to a power of two - wrong for np.fft.rfft(x) with odd n.
41. ADL gotcha: `rms(stereo)` inside pmg::fx is ambiguous with pmg::dsp::rms (Stereo lives in pmg::dsp). Call
    `fx::rms`. Same for any fx helper that shares a name with dspcore.
42. fx::Kw is the Python kwargs: KwVal has explicit ctors (a std::variant<double,bool,string> would turn a string
    literal into bool). Python `if beats:` = Kw::truthy, `x is not None` = Kw::opt.
43. Cost: a 12 s rt60 reverb IR at 44.1 kHz (damp > 9 kHz, so full rate) takes ~4.4 s to synthesise once (cached,
    16 entries); defaults are 0.1-0.3 s. Hostile chains (unknown fx, non-list, strings for numbers, path-like
    choices, >12 steps, extra keys, 1e300 values) are refused or clamped; ASan/UBSan clean.

## PyRandom (include/pmg/pyrandom.h): bit-exact CPython random.Random + zlib.crc32
44. The studio's composer / performers use Python's `random.Random(int)` and `zlib.crc32` seeds. PyRandom clones
    CPython's MT19937 init_by_array seeding, random(), getrandbits (LSW first), _randbelow, randrange/randint,
    choice, shuffle, sample (pool vs set strategy), uniform, gauss (cached pair), triangular. Verified identical to
    Python 3.13 (tests/pyrandom_parity: `g++ -std=c++17 -I include t.cpp src/core/pyrandom.cpp -o t && ./t > c.txt;
    python3 -I p.py > p.txt; diff c.txt p.txt`).
45. TEST GOTCHA: never put several RNG calls in one printf/function call - C++ argument evaluation order is
    unspecified (GCC goes right to left), so the values come out swapped and look like an RNG bug. Sequence them.

## Performers + forms parity (perform_check + notes/perform_parity.py)
46. Run: `python3 -I notes/perform_parity.py "<py source root>" build_dev/perform_check drums guitar forms piano`.
    The script aliases the source folders `perform` / `compose` as `studio.music.perform|compose` via sys.modules
    (the originals import each other by those names). Results: drums 384, guitar/subbass 850, forms 432,
    piano 432 cases - all identical (piano incl. byte-identical MIDI: crc32 + length). Same under ASan/UBSan.
47. Python dict ORDER matters for `rng.choice(list(SOME_DICT))` (guitar UST): port dicts that feed a random choice
    as ordered vectors, never std::map (sorted keys = different element picked = whole piece diverges).
48. `round(x, n)`: use `pmg::py::round` (include/pmg/pymath.h; snprintf "%.*f" + strtod = CPython's correctly
    rounded result). `nearbyint(x*10^n)/10^n` differs near ties. `round(x)` = nearbyint. Also py::mod (float and
    int, Python sign rule) and py::floordiv - Key.off(deg) uses divmod with NEGATIVE degrees (fugue subjects).
49. Python short-circuit draws: `a and b and rng.random() < p` draws only when a and b hold; keep the same
    && order in C++. `x - (1 if rng.random() < .5 else 2)` - draw inside the expression, once.
50. `list.remove(item)` removes the FIRST equal tuple, not the one you found: piano's trill / rolled-chord code
    relies on that (remove_first() in piano.cpp). `sorted(key=...)` is stable: use std::stable_sort.
51. Seeds like `seed*104729+3` or `seed*2654435761 % 2**31` overflow int64 for big seeds: compute in __int128 and
    seed with PyRandom::seed_i128. The harness refuses |seed| >= 9e18 (JSON doubles cannot hold more exactly).
52. The old first-pass placeholder sources (src/dsp, src/synth, src/theory, src/compose/composer.cpp and the
    include/pmg/{chorus,delay_fx,...,studio}.h headers) were moved out of the tree to the scratchpad's
    legacy_placeholders/ folder: they were guesses written before the real source arrived and are fully replaced.
53. idioms (perform/idioms.py): the 36 instrument profiles + 109 palette kinds are GENERATED from the Python with
    `python3 -I notes/gen_idioms_tables.py "<py root>" src/perform/idioms_tables.inc` - never hand-copy them.
    Parity 7021 cases identical; `idioms_coverage.py` proves the run fires grace/run/trill/push/approach/ghost/
    octave/fill/burst/suspension/rolled/breaths/too_fast.
54. ORIGINAL QUIRK (kept for parity): in embellish_line turns and mordents never fire - every profile with them also
    has "grace", and grace's threshold (rate*w_grace) is always >= the turn branch's (rate*0.9*max(w_turn,w_mord)),
    so the grace branch always wins first. Fixing it changes every embellished line: ask the user before changing.
55. HICCUP: `make ... | grep | head` -> head closes the pipe, make dies of SIGPIPE mid-link, the old binary stays and
    the harness answers "unknown kind". Redirect make output to a log file, then grep the log.
56. UB GOTCHA: `(long long)1e300` is undefined behaviour and GCC's -fsanitize=undefined does NOT include
    float-cast-overflow. Read outside numbers through py::to_ll / py::to_int (pymath.h) or JsonValue::as_int (now
    clamped). Hostile inputs checked: bars/start/seconds 1e300, bpm 1e-300 / 0 / negative, 200k-char lyric heading,
    non-object tracks, notes without fields, |seed| >= 9e18.
57. lyric_form's heading regex is hand-parsed (no std::regex: libstdc++ regex recurses per character and overflows
    the stack on long lines). Non-ASCII bytes count as word characters for \b, like Python's Unicode \w.
58. pmg_idioms (tools/pmg_idioms.cpp) output is byte-identical to `python3 -m studio idioms` for list / describe.
59. CMakeLists.txt is now glob-based (src/core, compose, fx, perform, plugins, plugins/*) + tools + ctest
    (plugin_smoke, voice_check). Clean configure+build+ctest verified. Option PMG_SANITIZE=ON for ASan/UBSan.
60. STILL MISSING from the upload (blocks composer.py 5206 lines -> orchestrator, craft, players, song pipeline,
    mixdown, mstudio, desk): studio/feel.py, palette.py, render.py, techniques.py, engine.py, brief.py, house.py,
    project.py, cli.py, tooling/*. ("Other python files" holds producers.py, pmg.py, dsp_synth.py, players.py.)
61. Upload aac6a23f-archive.zip (341 files) = the same music/ package (composer.py byte-identical; FEWER folders than
    the first zip: no sound/, song2sf2/, Sessionllm/, Other python files) + departments/ (17 game-studio department
    modules, 6.6k lines: audio, art, level, narrative...). It does NOT contain studio/feel, palette, render,
    techniques, engine, brief, house, project, cli, progress, jsonschema_lite, fx_racks.json. Check a new upload with:
    unzip -l ZIP | grep -E "/(feel|palette|render|techniques|engine|brief|house)\.py$"
    Composer needs: FEEL.Feel; PAL.KINDS/Palette/Pick/fits/group_of/kinds_for_name/BLEND_ROLES; render.TONES/TPB/
    write_midi/render_fluidsynth/mid; TECH.hat_roll/roll_chance/snap/ROLL_STYLES; BR.read; engine.is_specialist.

62. studio_core.zip (third upload): the two app copies of studio/ in it are byte-identical (diff -r = 0), so
    either can be used. Build the Python oracle like this: copy app/studio to ORACLE/studio, then copy the first
    upload's music/ to ORACLE/studio/music and its sound/ to ORACLE/studio/sound. `python3 -I -B -c "import sys;
    sys.path.insert(0,'ORACLE'); import studio.music.compose.composer"` then works.
63. The composer can't run without PMG_DataCenter: compose(sheet, dc) calls dc.genres() / dc.genre_spec(g), which read
    <app>/native/pmg/PMG_DataCenter/{pmg_paths.json, generation_spec/index.json, generation_spec/genres/*.json}.
    These are not in any upload so far. Every data file under studio/data except fx_racks.json is also missing;
    house.json, producer_profiles.json, genre_references.json and prompt_words.json have fallbacks (an empty dict
    or list when the file is missing).
64. Palette parity: when a sound has presets, the Python Palette ALWAYS builds the selector index
    (sound/selection/selector.py). A test that only covers the GM-variant path therefore misses the
    production path. Port and test both: studio_parity.py covers no sound, a sound with presets, and a sound
    with a usage ledger.
65. selector.score multiplies tag weights in Python *set* order (hash-randomised per process). The C++ port
    multiplies in TAG_WORDS order, so weights can differ in the last bit. Compare with a 1e-9 relative
    tolerance. A pick could only flip on an exact tie at a weighted-draw boundary, and none showed up in
    8110 cases.
66. ASan builds: std::regex at -O1 under ASan is very slow (the palette compiles about 110 regexes and runs
    about 700 presets x 109 searches per Palette). Run the full studio parity under ASan in the background
    (it takes more than 10 minutes), or cut the palette cases.
67. The fourth upload (archive.zip_2, 1630 entries, 28.9 MB) is the whole studio app: game, art, vision, departments,
    sessionllm, tooling, music, sound and tests. Its music/ and sound/ are identical to the oracle's except for 3 new
    files: music/mstudio_ai.py, mstudio_library.py and mstudio_serve.py. It still has NO PMG_DataCenter and no
    studio/data/*.json. The old-name audit finds 998 name hits in it (134 of them in tests/), so run every file you
    take from it through derename.py --old NAME. Extract it without __pycache__: `unzip -q ZIP -x '*__pycache__*'`.
68. Release vs dev warnings: the dev Makefile builds at -O2 without extra warnings and reported 0. The CMake
    Release build found 17 GCC false-positive -Wmaybe-uninitialized warnings (voice/engine.cpp Profile::to_json,
    studio_check). Fixed with reserve + emplace_back and a [[gnu::noinline]] num_or_null helper. Always gate on
    `cmake -DCMAKE_BUILD_TYPE=Release`.
69. App icon: tools/icon/make_icons.py turns assets/icon/source_artwork.jpg into assets/icon/ (PNG 16-1024, app.ico,
    android mipmaps + round, hicolor). The source tile's bounds are found automatically: (58,49)-(966,967) in the
    1024px artwork. `cmake --install` puts the icons in share/icons/hicolor and share/shattered-dreams-music-studio.
70. py_tools (the LLM tools) are rebuilt with bundle_py_tools.py, never by hand. Test with the module runner from
    inside py_tools (`python3 -m sessionllm.tests`, pytest on sdtools/assetkit/tests, `-m sdtools.armature_gen.selftest`).
    `python3 -I` drops the cwd from sys.path, so use -B without -I there, or sys.path.insert(0, '.'), for these
    trusted, bundled files. compileall writes __pycache__ even with -B: delete it before copying into the project.
71. The old tool agent assumed the studio package was the bundle's parent (parents[3]) and imported studio.cli.
    The bundle reaches it through SD_STUDIO_DIR instead. Without it, function_specs offers only bundle tools and
    studio commands answer "not linked". Nothing crashes.
72. CORRECTION to #63: PMG_DataCenter WAS in the first upload, at `Pmg write 4 pure c/pmg/PMG_DataCenter`
    (pmg_paths.json + data/generation_spec: index.json and 53 genres/*.json). Earlier searches looked only for
    native/pmg. Search by the marker file instead: `find ROOT -name pmg_paths.json`. A copy (generation_spec only,
    2.4 MB, no old-name hits) is now in data/PMG_DataCenter/. Its soundfonts/ folder (21 MB) has old-name
    manifests and was left out.
73. Python composer oracle: link the DataCenter as ORACLE/pmg_root, then
    `normalize_sheet(sheet_from_brief(brief, dc, seed=s), dc, seed=s)[0]` -> `compose(sheet, dc, seed=s, loop=...)`.
    It is deterministic across processes (3 runs of compose_fp.py: identical) and takes about 0.06 s per song.
74. Composer port, stage by stage: `python3 -I -B bin/composer_parity.py ORACLE STUDIO_CHECK STAGE N` runs the
    Python Composer up to STAGE (harmony, drumplan, melody, pad, bass, comp, arp, counter, drums, sub, fx, hits)
    and studio_check's kind "composer" on the same sheets, and compares the whole state. Every third case sets
    random colours / drum styles / complexity on the sheet: the briefs alone never reach brushes, glide_808,
    three_phase or breakbeat. The script prints a coverage line; read it before trusting a 0.
75. composer tables: gen_composer_tables.py must take ALL upper-case Composer class attributes
    (SUB_PROGRAM, WAILS, CHOKE_*, ... 20 of them), not a hand list. COLOURS is a LIST (not a dict): look it up
    with membership, not od_get. PATTERNS / AFRO_PERC have INT keys (od_get with a double).
76. GCC 13 -Wdangling-reference: a helper `const JsonValue& get(const JsonValue&, const std::string&)` called with
    a string literal warns at every call (a temporary std::string). Give such helpers a `const char*` overload.
77. A shared internal header (src/compose/composer_lines.h) must be #included at file scope, BEFORE
    `namespace pmg::compose {`: a python edit that put it after the namespace opened nested pmg::compose::pmg.
78. Salt strings with a float in them (f"808oct-{b}") need Python's float repr: py::repr_float (pymath.h) gives
    "12.0", "3.5", shortest round-trip digits. std::to_string gives "12.000000" and silently changes every draw.
79. Sheet fields the C++ composer refuses for now (ComposerError, never a different song): "craft" (house arranger)
    and "producer" (producer profiles). Briefs without a named producer never set them.
80. NEW .cpp FILES ARE NOT BUILT until cmake re-runs: the CMake source list is a file(GLOB) taken at configure
    time. `make` then says "up to date" and the old binary runs. After adding a source: `cmake .. && make`.
81. Python round(x, 2) is NOT nearbyint(x*100)/100 (0.025 -> 0.03 vs 0.02 and the like). In anything that is
    compared to Python's round(), use py::round(x, n) (pymath.h). This is what made 3/300 full scores differ
    (sub-bass "in_power_zone"). numpy's np.round IS x*100 rint /100: keep that form where the source used numpy.
82. Composer stages after "hits" for bisecting a score diff: leads, colours, orch, perform, vary, structure,
    stops (plan+apply), finish, modulate, playable, ep_floor, choke, reclaim; then `score` (= run()). Mirror the
    order of Composer.run() exactly; in Python setattr orch_report / reclaimed as run() does.
83. sd_compose (tools/sd_compose.cpp): `sd_compose --sheet S.json --out score.json --midi out.mid --data
    data/PMG_DataCenter --seed N [--oneshot] [--tail 3]`. The sheet must already be NORMALISED (normalize_sheet is
    not ported yet: make it with the Python studio). MIDI and score are byte-identical to composer.write_score.
84. rsync is not installed in the cloud container: copy a project tree with
    `(cd SRC && tar cf - --exclude=./build_dev --exclude=./dist .) | tar xf - -C DST`.
85. Repo ducemobsta/MusicApp-history-v1-v9- (lowercase musicapp-history-v1-v9- on the proxy): clone works, push
    is refused (403, Claude GitHub App not installed on it). The project sits at its top level as pmg_studio_cpp/
    on branch claude/add-sd-music-studio (local commit). Fix access at claude.ai/connect-github, then push.
