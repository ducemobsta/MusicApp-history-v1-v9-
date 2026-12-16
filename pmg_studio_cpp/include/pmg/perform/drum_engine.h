#pragma once
// Programmed drums for the genres whose drums are PROGRAMMED rather than played (port of
// studio/music/perform/drum_engine.py): trap, modern trap, drill, phonk, latin trap, and R&B in its three eras
// (classic, modern / trap-soul, neo-soul). Bar by bar from the idioms: hat rolls (1/32, 1/16 and 1/32 triplets,
// stutters), ghost notes, pre-snare pushes, fills and stops, a bar that answers the one before it.
//
// Seeded exactly like the original (random.Random((seed * 1_000_003) ^ crc32(salt))), so the same sheet and seed
// give the same drums as the Python studio.
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "pmg/json.h"

namespace pmg::perform::drums {

extern const std::map<std::string, int> GM;                  // voice -> General MIDI drum note
extern const std::map<std::string, std::string> FAMILY_OF;   // studio genre -> programmed family
extern const std::vector<std::string> FAMILIES;
extern const std::set<std::string> TRAP_LIKE;
extern const std::set<std::string> TAKES_OVER;               // composer drum styles a family may take over
constexpr double HALF_TIME_BPM = 110.0;

// The family for a genre, or none (the composer's own pattern path). A drum style outside TAKES_OVER keeps its own.
std::optional<std::string> family_of(const std::string& genre, const std::optional<std::string>& drum_style = std::nullopt);

struct Hit {
    double beat;          // within the bar, rounded to 5 places
    std::string voice;    // a GM key
    int vel;
    double dur;
    bool operator<(const Hit& o) const {   // Python tuple order (beat, voice, vel, dur)
        return std::tie(beat, voice, vel, dur) < std::tie(o.beat, o.voice, o.vel, o.dur);
    }
};

struct BarPlan {
    int bar = 0;
    std::vector<Hit> hits;
    std::vector<double> kicks;
    std::optional<std::string> fill;
    std::optional<double> stop_from;
    void add(const std::string& voice, double beat, double vel, double dur = 0.25);
};

struct DrumNote {   // composer note: absolute beat, duration, GM note, velocity
    double beat, dur;
    int note, vel;
};

struct Stats {
    int rolls = 0, ghosts = 0, fills = 0, stops = 0, perc = 0, variants = 0;
    std::set<std::string> roll_kinds;
};

class DrumPlan {
public:
    DrumPlan(std::string family, bool half_time, double complexity)
        : family(std::move(family)), half_time(half_time), complexity(complexity) {}
    std::string family;
    bool half_time;
    double complexity;
    std::map<int, BarPlan> bars;
    Stats stats;

    std::vector<double> kicks_for(int bar) const;   // the kick beats of a bar (what the 808 follows)
    std::vector<DrumNote> notes() const;             // time order; a stop removes what falls after its beat
    JsonValue describe() const;
};

struct Section {   // the composer's section: {name, bars, start, energy, occ}
    std::string name;
    int bars = 0, start = 0, energy = 0, occ = 0;
};

// A DrumPlan for the piece. energy_at(beat) gives a ramped section's energy per bar; without it each section's own.
// Throws std::invalid_argument for a family that is not programmed.
DrumPlan plan(const std::string& family, const std::vector<Section>& sections, double bpm, double complexity,
              int64_t seed, const std::function<double(double)>& energy_at = nullptr);

// {gap in beats: count} between successive hats (42, 44): what a test reads to see the rolls.
std::map<double, int> subdivision_profile(const std::vector<DrumNote>& notes);

}  // namespace pmg::perform::drums
