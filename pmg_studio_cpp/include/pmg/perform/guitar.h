#pragma once
// The guitarist's vocabulary beyond strumming (port of studio/music/perform/guitar.py) and the sub-bass fitter
// (perform/subbass.py).
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pmg/json.h"
#include "pmg/perform/score.h"
#include "pmg/pyrandom.h"

namespace pmg::perform {

namespace subbass {
constexpr int SUB_LO = 24, SUB_HI = 36;        // C1 .. C2: the true sub region
constexpr int POWER_LO = 27, POWER_HI = 31;    // D#1 .. G1: the power zone
constexpr int POWER_CENTRE = 29;               // F1, 43.7 Hz
constexpr int FLAPPY_BELOW = 24;               // under C1 folds up
constexpr int JUMP_MAX = SUB_HI + 12;          // an octave jump may reach C3
double hz(double pitch);
struct Report {
    int shift = 0, folded = 0;
    double median_hz = 0.0, in_power_zone = 0.0;
    bool empty = true;
    JsonValue json() const;
};
// The line moved by whole octaves so its median sits nearest the power zone inside the sub region, then each note
// folded into the region (an octave jump up to C3 kept).
std::pair<std::vector<Note>, Report> fit_sub(const std::vector<Note>& notes);
}  // namespace subbass

namespace guitar {
extern const std::vector<int> STRINGS;                 // E2 A2 D3 G3 B3 E4
extern const std::map<std::string, int> UST;           // upper-structure triad root above the dominant's root
extern const std::vector<int> ALTERED;
extern const std::map<std::string, std::pair<std::string, std::string>> STYLE;   // family -> (line, chord) technique

std::string quality(const std::set<int>& rel);         // dom7 m7b5 maj7 m7 minor major
std::vector<int> ust_voicing(int root, const std::string& kind = "13b9", int ref = 52);
std::vector<int> shell_m7b5(int root, int ref = 48);
std::vector<LineNote> triad_pair_line(int root, double beat, double beats, double unit = 0.25, int step = 2, int ref = 64);
std::vector<LineNote> superimposed(int root, const std::string& q, double beat, double beats, double unit = 0.25, int ref = 64);
std::vector<LineNote> altered_run(int root, double beat, double beats, double unit = 0.25, int ref = 64);
std::vector<LineNote> sweep(const std::vector<int>& chord_pcs, double beat, double beats, double unit = 1.0 / 6.0);
std::vector<LineNote> tapping(const std::vector<int>& chord_pcs, int root, double beat, double beats, double unit = 1.0 / 6.0,
                              int ref = 60);
std::vector<LineNote> harp_harmonics(const std::vector<int>& chord_tones, double beat, double beats, double unit = 1.0 / 3.0);
std::vector<LineNote> hybrid(const std::vector<int>& chord_tones, double beat, double beats);
std::vector<LineNote> pedal_line(const std::vector<LineNote>& notes, int pedal, double unit = 0.25);

// A guitar part with its style's vocabulary: fills at the phrase ends (the lead's line, the comp's chords) and
// upper structures on the comp's dominant chords. kind: "line" | "chords". -> (notes, {technique: count}).
std::pair<std::vector<Note>, std::map<std::string, int>> techniques(const ChordSource& c, const std::string& role,
                                                                    const std::vector<Note>& notes, const std::string& kind,
                                                                    double cx, PyRandom& rng);
}  // namespace guitar

}  // namespace pmg::perform
