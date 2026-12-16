#pragma once
// The studio's effects rack (port of studio/music/fx): LFO, gain / pan / tremolo / auto-pan / pump / ride,
// compressor / limiter, delay, chorus / flanger / vibrato, distortion, reverb, tone, stereo, polish (exciter,
// transient shaper), the backbeat choke, and a rack that chains them from a checked list.
//
// Offline processing on planar stereo at any rate. Every effect is deterministic for a seed, keeps the length
// (tails ring into the stem's own tail) and never throws on odd numbers: every parameter is clamped.
//
//   Stereo wet = fx::reverb(x, 44100, {{"kind", "hall"}, {"mix", 0.2}});
//   Stereo y = fx::apply(x, 44100, fx::clean(JsonValue::parse(R"([{"fx": "chorus", "mix": 0.25}])")), 92.0);
//
// Parameters travel as Kw (the original's keyword arguments): a missing key takes the effect's default, and
// "unset" parameters (Python None: reverb rt60, delay beats, ...) are simply left out.
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

#include "pmg/json.h"
#include "pmg/plugins/dspcore.h"

namespace pmg::fx {

using dsp::Stereo;
using dsp::Vec;

constexpr int RATE = 44100;

class FxError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// ------------------------------------------------------------------------------------------------ parameters
// One keyword value. Built from numbers, bools and strings; a string literal stays a string (a plain
// std::variant would turn `const char*` into bool).
class KwVal {
public:
    KwVal(double v) : v_(v) {}
    KwVal(int v) : v_(double(v)) {}
    KwVal(int64_t v) : v_(double(v)) {}
    KwVal(bool v) : v_(v) {}
    KwVal(const char* s) : v_(std::string(s)) {}
    KwVal(std::string s) : v_(std::move(s)) {}
    bool is_num() const { return std::holds_alternative<double>(v_); }
    bool is_bool() const { return std::holds_alternative<bool>(v_); }
    bool is_str() const { return std::holds_alternative<std::string>(v_); }
    double num() const;                 // bool -> 0/1, string -> NaN (the clamp then takes the default)
    bool flag() const;                  // number -> != 0, string -> non-empty
    const std::string& str() const;     // "" for a number / bool
    JsonValue json() const;

private:
    std::variant<double, bool, std::string> v_;
};

class Kw {
public:
    Kw() = default;
    Kw(std::initializer_list<std::pair<const std::string, KwVal>> init) : m_(init) {}
    bool has(const std::string& k) const { return m_.count(k) > 0; }
    double num(const std::string& k, double def) const;
    std::optional<double> opt(const std::string& k) const;   // present -> its number
    double truthy(const std::string& k) const;                // Python `if v:`: 0 when missing / 0 / false
    bool flag(const std::string& k, bool def) const;
    std::string str(const std::string& k, const std::string& def) const;
    void set(const std::string& k, KwVal v) { m_.insert_or_assign(k, std::move(v)); }
    void erase(const std::string& k) { m_.erase(k); }
    const std::map<std::string, KwVal>& items() const { return m_; }
    JsonValue json() const;

private:
    std::map<std::string, KwVal> m_;
};

// ------------------------------------------------------------------------------------------------ core
double db(double v);                                        // dB -> amplitude
double rms(const Vec& x);
double rms(const Stereo& x);                                // over both channels
double clampf(double v, double lo, double hi, double def);  // non-finite -> def
Stereo stereo(const Vec& mono);

// Zero-phase filter with gain response(f) at each frequency: half-overlapped Hann blocks (no added delay).
using Response = std::function<double(double)>;
Vec spectral(const Vec& x, int rate, const Response& response, size_t block = 32768);
Stereo spectral(const Stereo& x, int rate, const Response& response, size_t block = 32768);
Vec lowpass(const Vec& x, int rate, double hz, int order = 2);
Stereo lowpass(const Stereo& x, int rate, double hz, int order = 2);
Vec highpass(const Vec& x, int rate, double hz, int order = 2);
Stereo highpass(const Stereo& x, int rate, double hz, int order = 2);

Vec convolve(const Vec& x, const Vec& ir);                          // same length as x (FFT blocks)
Stereo convolve2(const Vec& x, const Vec& ir_l, const Vec& ir_r);   // one mono input, a response per side
Vec read_at(const Vec& x, const Vec& pos);                          // 4-point Hermite, silence outside
Stereo match_level(Stereo y, const Stereo& x, double limit_db = 12.0);

// ------------------------------------------------------------------------------------------------ LFO
extern const std::vector<std::string> SHAPES;   // sine triangle saw ramp square sh drift
// hz, or one cycle every `beats` at bpm (beats wins when non-zero). -1..1.
Vec lfo(size_t n, int rate, std::optional<double> hz = std::nullopt, std::optional<double> beats = std::nullopt,
        double bpm = 120.0, const std::string& shape = "sine", double phase = 0.0, int64_t seed = 0,
        int64_t start = 0);

// ------------------------------------------------------------------------------------------------ effects
// gain.py
Stereo gain(const Stereo& x, int rate, const Kw& kw = {});        // db_
Stereo pan(const Stereo& x, int rate, const Kw& kw = {});         // pos
Stereo tremolo(const Stereo& x, int rate, const Kw& kw = {});     // hz depth shape beats bpm seed
Stereo autopan(const Stereo& x, int rate, const Kw& kw = {});     // hz depth shape beats bpm seed
Stereo pump(const Stereo& x, int rate, const Kw& kw = {});        // bpm depth_db beats release offset_beats
Stereo ride(const Stereo& x, int rate, const Kw& kw = {});        // amount max_db window_s
// dynamics.py
constexpr int BLOCK = 64;
Stereo compressor(const Stereo& x, int rate, const Kw& kw = {});  // threshold_db ratio attack_ms release_ms makeup_db knee_db
Stereo limiter(const Stereo& x, int rate, const Kw& kw = {});     // threshold_db release_ms
// delay.py
constexpr int MAX_REPEATS = 48;
constexpr double MAX_TAIL_S = 12.0;
Stereo delay(const Stereo& x, int rate, const Kw& kw = {});       // ms beats bpm feedback mix damp_hz low_cut_hz pingpong
// chorus.py
Stereo chorus(const Stereo& x, int rate, const Kw& kw = {});      // voices hz depth_ms delay_ms mix spread seed
Stereo flanger(const Stereo& x, int rate, const Kw& kw = {});     // hz depth_ms delay_ms feedback mix seed
Stereo vibrato(const Stereo& x, int rate, const Kw& kw = {});     // hz cents seed
// distortion.py
extern const std::vector<std::string> DIST_KINDS;   // tape tube hard fuzz fold crush
Stereo distortion(const Stereo& x, int rate, const Kw& kw = {});  // kind drive_db mix tone_hz bits rate_hz
// reverb.py
struct RoomKind {
    double rt60, predelay_ms, damp_hz, bass_x, early, build_s, low_cut_hz;
};
extern const std::vector<std::pair<std::string, RoomKind>> REVERB_KINDS;   // room chamber plate hall cathedral spring
// [m] per channel, each channel's energy 1 (cached; the same seed is the same room).
Stereo reverb_impulse(int rate, const std::string& kind = "plate", std::optional<double> rt60 = std::nullopt,
                      std::optional<double> predelay_ms = std::nullopt, std::optional<double> damp_hz = std::nullopt,
                      double size = 1.0, int64_t seed = 1);
Stereo reverb(const Stereo& x, int rate, const Kw& kw = {});      // kind mix rt60 predelay_ms damp_hz size low_cut_hz width wet_only seed
// stereo.py
double width_db(const Stereo& x);
Stereo mono_below(const Stereo& x, int rate, const Kw& kw = {});  // hz
Stereo widen(const Stereo& x, int rate, const Kw& kw = {});       // amount method ms low_hz
// tone.py
Stereo tone(const Stereo& x, int rate, const Kw& kw = {});        // low/high cut, shelves, bell, tilt
// polish.py
Stereo exciter(const Stereo& x, int rate, const Kw& kw = {});     // freq_hz drive_db mix
Stereo transient(const Stereo& x, int rate, const Kw& kw = {});   // attack_db sustain_db

// ------------------------------------------------------------------------------------------------ backbeat
// The bass and the kick's low tail dipped where the snare / clap / snap lands (studio/music/fx/backbeat.py).
namespace backbeat {
constexpr int TPB = 480;
constexpr double LEAD_S = 0.005, FADE_S = 0.004;
constexpr int MIN_VELOCITY = 60;
struct Setting {
    double depth_db, hold_s, release_s;
    std::optional<double> band_hz;   // none: the full band
};
std::optional<std::string> mode_for(const std::string& genre);         // "full" | "bass" | none
const std::map<std::string, Setting>& settings(const std::string& mode);
std::vector<double> hits(const JsonValue& score, std::optional<double> length_s = std::nullopt);
Vec gain_curve(size_t n, int rate, const std::vector<double>& times, double depth_db, double hold_s,
               double release_s);
Stereo choke(const Stereo& x, int rate, const std::vector<double>& times, const Setting& s);
// The stems (stem name -> wav path) gated in place. -> {stem: number of hits} for what ran.
std::map<std::string, int> apply(const JsonValue& score, const std::map<std::string, std::string>& stems);
}  // namespace backbeat

// ------------------------------------------------------------------------------------------------ rack
constexpr size_t MAX_CHAIN = 12;
extern const std::vector<std::string> LEVELS;   // off light full

struct Step {
    std::string fx;
    Kw kw;
};
using Chain = std::vector<Step>;

std::vector<std::string> fx_names();
// The only way a chain gets in: an unknown effect or a non-list is an FxError; unknown params are dropped;
// numbers must be finite (clamped to +-1e5, then again in the effect); choices come from fixed sets.
Chain clean(const JsonValue& chain);
JsonValue to_json(const Chain& chain);
// x through the chain; the length never changes. Throws FxError if an effect produced NaN / inf.
Stereo apply(const Stereo& x, int rate, const Chain& chain, double bpm = 120.0, int64_t seed = 1);

// Named racks: $PMG_FX_RACKS, else <studio home>/data/fx_racks.json ({"racks": {name: {about, chain}},
// "stems": {family: {stem: rack}}}). A missing file offers none; a bad rack in it is skipped.
std::map<std::string, std::string> racks();
Chain chain_of(const std::string& name);
Chain scaled(const Chain& chain, double k);     // the wet amounts (mix, amount, depth) times k
Chain for_stem(const std::string& family, const std::string& stem, const std::string& level = "full");
void reload_racks();

}  // namespace pmg::fx
