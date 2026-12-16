#pragma once
// MOOD CHECK (port of pmg_dsp/mood.py): does a render fit the atmosphere it was asked for?
//
// A render is measured on seven dimensions, each 0..1 (energy, brightness, valence, tension, warmth, space,
// weight). A mood word is a range per dimension; several words combine (ranges intersect; where two disagree they
// meet in the middle). The result says how well the render fits, which dimensions are off and which way, and what
// to change in the desk's terms.
//
// HONESTY: a hand-tuned HEURISTIC, not a trained model. Good at big physical differences (quiet / dull / slow vs
// loud / bright / fast, major vs minor, dry vs washed in reverb), blind to subtler ones. Treat a fail as "look
// again", not a verdict; the measured numbers are returned so a caller can judge for itself.
#include "pmg/json.h"
#include "pmg/plugins/dspcore.h"

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace pmg::dsp::mood {

using Range = std::pair<double, double>;
using Targets = std::map<std::string, Range>;   // dimension -> wanted range

extern const std::vector<std::string> DIMS;
extern const std::map<std::string, std::string> DIM_DOC;
extern const std::map<std::string, Targets> MOODS;
extern const std::map<std::string, std::string> ALIASES;
constexpr double PASS = 0.7;
constexpr double MAX_SECONDS = 90.0;   // longer renders are measured on 6 spread excerpts

std::vector<std::string> mood_names();   // sorted

struct Parsed {
    Targets targets;
    std::vector<std::string> used, unknown;
};
Parsed parse_mood(const std::string& text);        // "dark tense boss battle"
Parsed parse_mood(const JsonValue& custom);        // {"energy": [lo, hi], ...} (a caller's own ranges)

// The measured numbers behind the dimensions (a JSON object: rms_db, centroid_hz, flux, ..., key, bpm, width, fill;
// "silent": true when there is nothing to measure). bpm / scale: the song's own, better than an estimate.
JsonValue features(const Stereo& x, int sr = SR, std::optional<double> bpm = std::nullopt,
                   const std::string& scale = "");
std::map<std::string, double> dimensions(const JsonValue& features);

struct Row {
    std::string dim;
    double value = 0.0;
    std::optional<Range> range;
    double score = 1.0;
    bool ok = true;
    std::string want, fix;   // "more" / "less" and what to change, when off
};
struct Judgement {
    double fit = 1.0;
    std::vector<Row> rows;
};
Judgement judge(const std::map<std::string, double>& dims, const Targets& targets);

// The full check -> {request, moods, unknown_words, dims, features, fit, ok, rows, fixes, verdict, note}.
// fit / ok are null when no mood word was known (measured only).
JsonValue check(const Stereo& x, const std::string& request, int sr = SR, std::optional<double> bpm = std::nullopt,
                const std::string& scale = "");
JsonValue check(const Stereo& x, const JsonValue& custom_ranges, int sr = SR,
                std::optional<double> bpm = std::nullopt, const std::string& scale = "");
std::vector<std::pair<std::string, double>> describe(const std::map<std::string, double>& dims);   // top 5 moods
std::string summary(const JsonValue& result);   // one short block of text for the tool model
JsonValue moods_json();                          // every mood, alias and dimension doc

}  // namespace pmg::dsp::mood
