#pragma once
// JSON-in / JSON-out tool interface for a tool-calling model (port of pmg_dsp/api.py + voice/tools.py).
//
//   pmg::dsp::api::call(R"({"tool": "render_notes", "args": {"plugin": "sylph", "preset": "Trance Lead",
//                         "bpm": 128, "notes": [[0, 1, 60, 100]], "out": "lead.wav"}})")
//   pmg::dsp::api::tools()     // OpenAI-style tool schemas to hand to the model
//
// Every file path a model supplies is a bare relative name resolved inside the output root
// ($PMG_DSP_ROOT, default <studio home>/dsp_out); input audio must also live inside that root (or $PMG_DSP_INPUTS,
// ':'-separated). Nothing a model sends is run: requests are data, checked and capped.
#include "pmg/json.h"
#include "pmg/plugins/plugin.h"
#include "pmg/plugins/voice.h"

#include <optional>

#include <string>
#include <vector>

namespace pmg::dsp::api {

constexpr double MAX_INPUT_S = 600.0;
constexpr uint64_t MAX_INPUT_BYTES = uint64_t(200) * 1024 * 1024;
constexpr size_t MAX_REQUEST_BYTES = 2'000'000;

std::string out_root();                                  // created when missing
std::vector<std::string> input_roots();
// a relative name inside the output root ending in one of suffixes (lower case, with the dot); throws PluginError
std::string safe_out(const std::string& name, const std::vector<std::string>& suffixes);
// an existing file inside the input roots; throws PluginError
std::string safe_in(const std::string& name);

// {"tool"|"name": ..., "args"|"arguments": {...} or a JSON string} -> {"ok": true, "result": ...} or
// {"ok": false, "error": "..."}. Never throws.
JsonValue call(const JsonValue& request);
JsonValue call(const std::string& request_json);
JsonValue tools();                                       // the schema list
std::vector<std::string> tool_names();

// shared helpers (also used by the CLI)
Params params_from_json(const JsonValue& j);             // {name: number | bool | string}
JsonValue plugin_info(const Plugin& p);
std::string fit_lyrics(const std::string& lyrics, size_t n_notes);   // hold vowels '~' over spare notes

// A voice recording -> sung (and / or re-voiced talking) audio, with the notes and lyrics it heard (whisper.cpp
// words when it is installed; else the melody from pitch on scat syllables). No file access: callers write.
struct VoxSongOpts {
    std::string mode = "sing";          // sing | talk | both
    double bpm = 100.0;
    std::string key = "auto", scale, grid = "1/8", lyrics, language = "en";
    bool quantize = true, use_whisper = true, fit_range = true;
    int transpose = 0;
    double keep_pitch = 0.0;
};
struct VoxSong {
    std::optional<Stereo> sing, talk;
    bool sing_mode = false, used_whisper = false;
    std::vector<voice::MelodyNote> notes;
    std::vector<std::string> per_note;  // lyric per note for the MIDI file (may be empty)
    std::vector<voice::TimedWord> words;
    std::string lyrics, key, note, model;
    int octave_shift = 0;
};
VoxSong song_from_recording(const Stereo& x, int sr, const Params& p, RenderCtx& ctx, const VoxSongOpts& o);

}  // namespace pmg::dsp::api
