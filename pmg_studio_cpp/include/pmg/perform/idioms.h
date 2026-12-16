#pragma once
// The fingering agent (port of studio/music/perform/idioms.py): how each kind of instrument is played, and the
// passes that make a part playable and idiomatic for its instrument at the piece's tempo and complexity.
//   playable(...)    range, polyphony and reach (guitar fingerings, double stops, hands), agility, breath,
//                    monophony, rolled sustains
//   embellish_*(...) complexity-driven ornaments, runs, pushes / approach chords, bass approach notes, ghost notes,
//                    fills, arpeggio bursts, pad suspensions -- only where the instrument does that
// Random draws follow the original's order (pmg::PyRandom), so a seed embellishes exactly as the Python did.
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "pmg/json.h"
#include "pmg/perform/score.h"
#include "pmg/pyrandom.h"

namespace pmg::perform::idioms {

// Note values (beats) in ladder order: 1/4, 1/8, 1/8T, 1/16, 1/16T, 1/32, 1/32T.
extern const std::vector<std::pair<std::string, double>> UNITS;
extern const std::vector<int> GUITAR, BASS4;

struct Profile {
    std::string id, family, name;
    int poly = 1, hands = 1, span = 24;
    double nps = 8.0, burst = 12.0;
    std::optional<double> breath;   // seconds a wind / voice holds a phrase
    bool mono = true;
    std::string sustain = "held";   // held / decay / roll
    std::vector<std::string> ornaments, techniques;
    std::optional<std::vector<int>> strings;
    int frets = 0, fret_span = 0;
    std::string notes;
    bool has_ornament(const std::string& o) const;
    bool has_technique(const std::string& t) const;
    JsonValue json() const;
};

const std::vector<Profile>& profiles();   // the original's order
const Profile& profile(const std::string& id);   // throws std::out_of_range
const Profile* find_profile(const std::string& id);
const std::vector<std::pair<std::string, std::string>>& kind_profiles();   // palette kind -> profile id
std::string gm_profile(int program);
const Profile& profile_for(const std::optional<std::string>& kind, std::optional<int> program, const std::string& role = "");

enum class Rung { None, Sustained, Burst };
std::vector<std::pair<std::string, Rung>> ladder(const Profile& pr, double bpm);
double finest(const Profile& pr, double bpm, bool burst = false);

struct FlowSeg {
    double start, length, unit;
};
std::vector<FlowSeg> flow(const Profile& pr, double bpm, double length, double cx, PyRandom& rng);

// Chords a hand reaches.
std::vector<int> guitar_voicing(const std::vector<int>& pitches, const std::vector<int>& strings = GUITAR,
                                int frets = 19, int span = 4);
std::vector<int> bowed_stop(const std::vector<int>& pitches, const std::vector<int>& strings);
std::vector<int> hand_reach(const std::vector<int>& pitches, const Profile& pr);
std::vector<int> limit_chord(const std::vector<int>& pitches, const Profile& pr);

// A report: counters by name, in the original's order.
using Report = std::vector<std::pair<std::string, int>>;
JsonValue report_json(const Report& r);

std::pair<std::vector<Note>, Report> playable(const std::vector<Note>& notes, const Profile& pr, double bpm,
                                              std::optional<std::pair<int, int>> range = std::nullopt,
                                              bool tune = false);

using PcsAt = std::function<std::set<int>(double)>;
using RootAt = std::function<std::optional<int>(double)>;

int scale_step(int p, const std::set<int>& pcs, bool up);

struct LineOptions {
    bool sings = false;
    std::function<bool(double)> gaps_ok;        // default: always
    std::function<int64_t(double)> seed_of;     // when set, each note re-seeds its own generator
    std::string style;                          // ORN_STYLE group ("jazz", "trap", ...); "" = the instrument's habit
};
std::pair<std::vector<Note>, Report> embellish_line(const std::vector<Note>& notes, const Profile& pr, double bpm,
                                                    double cx, const PcsAt& pcs_at, PyRandom& rng,
                                                    const LineOptions& opt = {});
std::pair<std::vector<Note>, Report> embellish_chords(const std::vector<Note>& notes, const Profile& pr, double bpm,
                                                      double cx, const std::vector<double>& chord_starts,
                                                      PyRandom& rng);
std::pair<std::vector<Note>, Report> embellish_bass(const std::vector<Note>& notes, const Profile& pr, double bpm,
                                                    double cx, const std::vector<double>& chord_starts,
                                                    const RootAt& root_at, const PcsAt& pcs_at, PyRandom& rng,
                                                    const std::vector<double>& phrase_ends = {});
std::pair<std::vector<Note>, Report> embellish_arp(const std::vector<Note>& notes, const Profile& pr, double bpm,
                                                   double cx, PyRandom& rng);
std::pair<std::vector<Note>, Report> suspend_pad(const std::vector<Note>& notes, double cx, const PcsAt& pcs_at,
                                                 PyRandom& rng);

// Reports.
JsonValue describe(const std::string& pid_or_kind, double bpm = 120.0);   // throws std::out_of_range
JsonValue check_score(const JsonValue& score, std::optional<double> bpm = std::nullopt);

}  // namespace pmg::perform::idioms
