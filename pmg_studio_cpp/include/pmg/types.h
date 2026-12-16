#pragma once
#include <cstdint>
#include <cmath>
#include <string>
#include <vector>
#include <array>
#include <map>
#include <unordered_map>
#include <algorithm>
#include <functional>
#include <memory>
#include <random>
#include <numeric>
#include <cassert>
#include <cstring>
#include <optional>
#include <variant>

namespace pmg {

constexpr int SR = 44100;
constexpr int TPB = 480;
constexpr int STEP = TPB / 4;
constexpr int MAX_CHANNELS = 24;
constexpr int MAX_PATTERNS = 64;
constexpr int MAX_PAT_BARS = 16;
constexpr int MAX_SONG_BARS = 256;
constexpr int MAX_NOTES = 4000;
constexpr double MAX_SONG_S = 480.0;
constexpr double TAIL_S = 4.0;
constexpr double PI = 3.14159265358979323846;
constexpr double TWO_PI = 2.0 * PI;

struct Note {
    int tick;
    int duration;
    int pitch;
    int velocity;
};

struct BeatNote {
    double beat;
    double dur_beats;
    int pitch;
    int velocity;
};

enum class Role { Drums, Bass, Lead, Comp, Pad, Fx, Vox, None };

inline Role role_from_string(const std::string& s) {
    if (s == "drums" || s == "drum" || s == "kit" || s == "beat" || s == "perc") return Role::Drums;
    if (s == "bass" || s == "sub") return Role::Bass;
    if (s == "lead" || s == "counter" || s == "hook" || s == "bells" || s == "solo" || s == "arp") return Role::Lead;
    if (s == "comp" || s == "keys" || s == "piano" || s == "organ" || s == "guitar") return Role::Comp;
    if (s == "pad" || s == "strings" || s == "choir") return Role::Pad;
    if (s == "fx") return Role::Fx;
    if (s == "vox") return Role::Vox;
    return Role::None;
}

inline std::string role_to_string(Role r) {
    switch (r) {
        case Role::Drums: return "drums";
        case Role::Bass: return "bass";
        case Role::Lead: return "lead";
        case Role::Comp: return "comp";
        case Role::Pad: return "pad";
        case Role::Fx: return "fx";
        case Role::Vox: return "vox";
        default: return "none";
    }
}

inline double db_to_gain(double db_val) { return std::pow(10.0, db_val / 20.0); }
inline double gain_to_db(double g) { return 20.0 * std::log10(std::max(g, 1e-12)); }
inline double midi_to_hz(double note) { return 440.0 * std::pow(2.0, (note - 69.0) / 12.0); }
inline double hz_to_midi(double hz) { return 69.0 + 12.0 * std::log2(hz / 440.0); }

template<typename T>
inline T clamp_val(T v, T lo, T hi) { return std::max(lo, std::min(hi, v)); }

inline double clampf(double v, double lo, double hi, double def) {
    if (!std::isfinite(v)) return def;
    return clamp_val(v, lo, hi);
}

struct RenderCtx {
    double bpm = 120.0;
    int tonic = 0;
    bool minor = false;
    std::string scale = "minor";
    int seed = 1;
    double t0 = 0.0;
    int sr = SR;
    double beats_per_bar = 4.0;
};

static const std::array<std::string, 12> NOTE_NAMES = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"
};

} // namespace pmg
