#pragma once
// The studio's performance feel (port of studio/feel.py and studio/techniques.py).
//
// Feel: how each part is played -- swing (MPC 16ths, fixed or tempo-dependent jazz 8ths), per-voice and per-part
// offsets in ms, fixed per-step templates for programmed beats or fresh jitter per hit for live playing, velocity
// variation, hi-hat accents, strummed guitar chords, rolled piano/harp chords and the sustain pedal.
// techniques: trap hi-hat rolls and the rimshot snap the composer asks for while it writes a drum bar.
//
// Every draw is seeded the same way as the Python original (random.Random(seed * 1_000_003 ^ crc32(salt))), so the
// same piece plays identically in both.
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "pmg/pyrandom.h"

namespace pmg::studio {

constexpr int TPB = 480;   // ticks per beat (studio/render.py TPB)

// random.Random((seed * 1_000_003) ^ zlib.crc32(salt)) -- the studio's salted rng.
PyRandom salted_rng(long long seed, const std::string& salt);

namespace techniques {
extern const std::vector<std::string> ROLL_STYLES;   // ("trap",)
double roll_chance(int energy);
struct RollHit { double offset; int vel; };           // offset in beats from the bar's last beat
std::vector<RollHit> hat_roll(PyRandom& rng, int energy = 4);
struct SnapHit { std::string voice; double offset; int vel; };   // offset in beats from the bar start
std::vector<SnapHit> snap(PyRandom& rng);
}  // namespace techniques

enum class SwingKind { None, Sixteenth, Eighth, Jazz8 };

struct FeelDef {
    SwingKind swing;
    double swing_share;                                   // Sixteenth / Eighth only
    bool programmed;
    std::vector<std::pair<std::string, double>> drum;     // ms per drum voice
    std::vector<std::pair<std::string, double>> part;     // ms per part
    std::vector<std::pair<std::string, double>> jitter;   // sigma ms per jitter class
    double vel;
    bool has_hat_accent;
    std::array<double, 4> hat_accent;
    double strum;
    double roll;
    bool pedal;
    double ghosts;
};

const std::vector<std::pair<std::string, FeelDef>>& feels();
const FeelDef* find_feel(const std::string& group);

struct BeatNote { double beat; double dur; int pitch; double vel; };
struct TickNote { long long start; long long dur; int pitch; int vel; };
struct Stop { double start; double resume; std::string what; };
struct CCEvent { long long tick; int cc; int value; };

class Feel {
public:
    Feel(const std::string& group, double bpm, long long seed, const std::string& drum_style = "");

    const std::string& group() const { return group_; }
    const FeelDef& def() const { return *f_; }   // the group's feel table (feel.py FEELS[group]: ghosts, strum, ...)
    // {"group", "swing": null | {"unit", "share", "lead_share"}, "programmed"} as JSON text
    std::string describe_json() const;

    double warp(double beat, double share) const;
    long long ms_to_ticks(double ms) const;
    // Beat-domain notes -> tick-domain notes played with this feel. Throws std::invalid_argument on a
    // non-finite beat or duration.
    std::vector<TickNote> place(const std::string& role, const std::vector<BeatNote>& notes, int program = 0,
                                const std::string& art = "") const;
    // CC64 events for a piano or electric piano (chord_starts in beats).
    std::vector<CCEvent> pedal(const std::vector<double>& chord_starts, const std::vector<Stop>& stops,
                               double end_beat, bool loop) const;

    double bpm() const { return bpm_; }
    double share() const { return share_; }
    double solo_share() const { return solo_share_; }
    double solo_delay() const { return solo_delay_; }
    double unit() const { return unit_; }   // 0: straight
    // the composer's restrained swing colour on a straight feel (unit 0.5, both shares)
    void set_swing(double unit, double share, double solo_share) { unit_ = unit; share_ = share; solo_share_ = solo_share; }

private:
    struct Work { long long st; long long du; int p; int v; double b; };
    void strum_and_roll(const std::string& role, std::vector<Work>& out, int program, const std::string& art) const;

    std::string group_;
    const FeelDef* f_;
    double bpm_;
    long long seed_;
    std::string drum_style_;
    double beat_ms_;
    double unit_ = 0.0, share_ = 0.5, solo_share_ = 0.5, solo_delay_ = 0.0;
    std::map<std::string, std::array<double, 16>> template_;
};

}  // namespace pmg::studio
