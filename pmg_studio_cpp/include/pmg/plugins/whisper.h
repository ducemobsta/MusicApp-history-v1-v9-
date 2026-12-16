#pragma once
// whisper.cpp bridge (port of pmg_dsp/voice/whisper.py): find the binary + model, transcribe audio to timed words.
// No network. The audio is written as a 16 kHz mono 16-bit wav into a private temp folder; the program runs through
// proc::run (an argv, never a shell) with a timeout.
//
// Binary: PMG_WHISPER_BIN, else whisper-cli / whisper-cpp / whisper.cpp / whisper-main on PATH, else common build
// folders (~/whisper.cpp/build/bin/whisper-cli, $PREFIX/share/whisper.cpp ...). Old builds named the program
// `main`; that is accepted only from a whisper.cpp folder.
// Model: PMG_WHISPER_MODEL, else the best ggml-*.bin in ~/whisper.cpp/models, ~/models, ~/.cache/whisper ...
#include "pmg/json.h"
#include "pmg/plugins/dspcore.h"
#include "pmg/plugins/voice.h"

#include <stdexcept>
#include <string>
#include <vector>

namespace pmg::dsp::whisper {

struct WhisperError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

struct Transcript {
    std::vector<voice::TimedWord> words;
    std::string text, model, binary;
};

std::string find_binary();                                                  // "" when none
std::string find_model(const std::string& binary = "", const std::string& language = "en");
JsonValue status();                                                         // {binary, model, ready, hint}
void write_16k(const Vec& mono, int sr, const std::string& path);           // anti-alias, resample, 0.9 peak
std::vector<voice::TimedWord> parse_json(const JsonValue& data);            // whisper.cpp -oj output
std::vector<voice::TimedWord> parse_stdout(const std::string& text);        // "[00:00:01.000 --> ...]  word"
// throws WhisperError when whisper.cpp or a model is missing, it fails, or it times out
Transcript transcribe(const Vec& mono, int sr, const std::string& language = "en", std::string binary = "",
                      std::string model = "", int threads = 0, double timeout_s = 600.0, const std::string& prompt = "");

}  // namespace pmg::dsp::whisper
