// VALENCE - three-oscillator virtual-analog synth, hosted (port of pmg_dsp/plugins/valence.py and
// pmg_dsp/vendor/valence).
//
// Three oscillators of 41 band-limited waves (classic, pulse, async PWM, noise, 34 wavetable families scanned by PW)
// with a unison stack and analog drift; 13 filters; three envelopes and three LFOs; a 16-step trance gate,
// distortion, five delay types, FDN reverb; arpeggiator, glide, 1-16 voices (1 = mono legato). 75 factory patches.
//
// Signal flow per voice: osc1..3 -> mix -> filter drive -> filter -> amp (env1, velocity, drive) -> pan / spread.
// Master: trance gate -> distortion -> delay -> reverb -> volume -> soft limiter.
#include "pmg/plugins/hosted.h"
#include "pmg/plugins/kit.h"

#include <queue>

namespace pmg::dsp {
namespace {
#include "data/valence_factory.inc"

using namespace hosted;
using K = VParam::Kind;

// ============================================================================ enumerations
const std::vector<std::string> WAVE_NAMES = {
    "sawtooth", "square", "pulse", "async pwm", "triangle", "sine", "noise", "sync saw", "digital", "digital 2",
    "digital 3", "digital 4", "nasty 1", "nasty 2", "nasty 3", "nasty 4", "fm 1", "fm 2", "fm 3", "fm 4", "fold 1",
    "fold 2", "organ", "vocal 1", "vocal 2", "vocal 3", "glass", "bell", "metal", "reso 1", "reso 2", "bass",
    "string", "brass", "choir", "buzz", "harm sweep", "spike", "saw oct", "saw 5th", "noise 2"};
const std::vector<std::string> FILTER_TYPES = {"ldr lp 24dB", "lp 24dB", "lp 18dB", "lp 12dB", "lp 6dB",
                                               "hp 24dB",     "hp 12dB", "hp 6dB",  "bp 12dB", "bp 24dB",
                                               "notch",       "peak",    "formant"};
const std::vector<std::string> LFO_SHAPES = {"sine", "triangle", "saw", "square", "s&h"};
const std::vector<std::string> DIVISIONS = {"1/1",  "1/2D", "1/2",   "1/2T", "1/4D", "1/4",  "1/4T", "1/8D",
                                            "1/8",  "1/8T", "1/16D", "1/16", "1/16T", "1/32D", "1/32", "1/32T"};
const std::vector<std::string> DELAY_TYPES = {"mono", "stereo", "ping pong", "cross", "dual"};
const std::vector<std::string> ARP_MODES = {"up", "down", "updown", "downup", "random", "played", "chord"};
const std::vector<std::string> MW_MODES = {"off", "+mw", "-mw"};
constexpr int N_STEPS = 16;
constexpr int MAXS = 8;   // max unison voices per oscillator
const char* STEPS_KEY = "trancegate.pattern";

double div_beats(const std::string& name) {   // length of a note division in beats (quarter notes)
    static const std::map<std::string, double> base = {{"1/1", 4.0},  {"1/2", 2.0},   {"1/4", 1.0},
                                                       {"1/8", 0.5},  {"1/16", 0.25}, {"1/32", 0.125}};
    if (name.empty()) return 0.25;
    const char last = name.back();
    const std::string core = (last == 'D' || last == 'T') ? name.substr(0, name.size() - 1) : name;
    auto it = base.find(core);
    const double b = it == base.end() ? 0.25 : it->second;
    return last == 'D' ? b * 1.5 : last == 'T' ? b * 2.0 / 3.0 : b;
}

// ============================================================================ parameters (registry order)
VParam F(const std::string& k, double d, double lo, double hi, const std::string& doc = "") {
    return {k, K::Float, Value(d), lo, hi, {}, "", doc};
}
VParam I(const std::string& k, int d, double lo, double hi, const std::string& doc = "") {
    return {k, K::Int, Value(d), lo, hi, {}, "", doc};
}
VParam B(const std::string& k, bool d, const std::string& doc = "") { return {k, K::Bool, Value(d), 0, 1, {}, "", doc}; }
VParam E(const std::string& k, const std::string& d, const std::vector<std::string>& ch, const std::string& doc = "") {
    return {k, K::Enum, Value(d), 0, 1, ch, "", doc};
}

std::vector<VParam> valence_params() {
    std::vector<VParam> v;
    const double vols[3] = {0.8, 0.0, 0.0};
    for (int i = 1; i <= 3; ++i) {
        const std::string g = "osc" + std::to_string(i), n = std::to_string(i);
        v.push_back(B(g + ".on", true, "Oscillator " + n + " enabled."));
        v.push_back(F(g + ".vol", vols[i - 1], 0, 1, "Oscillator " + n + " level (0..1)."));
        v.push_back(I(g + ".semi", 0, -24, 24, "Oscillator " + n + " transpose in semitones."));
        v.push_back(E(g + ".wave", "sawtooth", WAVE_NAMES,
                      "Oscillator " + n + " waveform. 'pulse'/'async pwm': pw = pulse width. Wavetable families: pw "
                      "scans the table. 'noise': pw = colour."));
        v.push_back(F(g + ".dtn", 0.0, -1, 1, "Oscillator " + n + " fine detune (-1..1 = +-50 cents)."));
        v.push_back(F(g + ".pw", 0.5, 0, 1, "Oscillator " + n + " pulse width / wavetable position."));
    }
    v.push_back(B("osc.retrig", false, "Reset oscillator phases on every note-on."));
    v.push_back(I("stack.vcs", 1, 1, 8, "Unison voices per oscillator (the 'stack')."));
    v.push_back(F("stack.fat", 0.3, 0, 1, "Unison detune spread (0..1 = 0..60 cents)."));
    v.push_back(F("stack.age", 0.0, 0, 1, "Analog drift: random per-voice detune and slow pitch wander."));
    for (int i = 1; i <= 3; ++i) {
        const std::string g = "lfo" + std::to_string(i), n = std::to_string(i);
        v.push_back(F(g + ".speed", 0.3, 0, 1, "Rate 0..1 -> 0.05..30 Hz (exponential), or 16..1/8 beats when synced."));
        v.push_back(F(g + ".dtn", 0.0, -1, 1, "LFO " + n + " -> detune of oscillator " + n + " (+-0.5 semitone)."));
        v.push_back(F(g + ".pw", 0.0, -1, 1, "LFO " + n + " -> pulse width/wavetable position of oscillator " + n + "."));
        v.push_back(F(g + ".cutoff", 0.0, -1, 1, "LFO " + n + " -> filter cutoff (+-3 octaves)."));
        v.push_back(B(g + ".sync", false, "Lock the rate to the tempo."));
        v.push_back(B(g + ".rtg", false, "Restart the LFO on every note-on."));
        v.push_back(E(g + ".shape", "sine", LFO_SHAPES));
    }
    const double env_def[3][4] = {{0.0, 0.55, 0.8, 0.45}, {0.0, 0.6, 0.0, 0.45}, {0.0, 0.6, 0.0, 0.45}};
    for (int i = 1; i <= 3; ++i) {
        const std::string g = "env" + std::to_string(i);
        v.push_back(F(g + ".a", env_def[i - 1][0], 0, 1, "Attack time 0..1 -> 1 ms..20 s (exponential)."));
        v.push_back(F(g + ".d", env_def[i - 1][1], 0, 1, "Decay time 0..1 -> 1 ms..20 s."));
        v.push_back(F(g + ".s", env_def[i - 1][2], 0, 1, "Sustain level 0..1."));
        v.push_back(F(g + ".r", env_def[i - 1][3], 0, 1, "Release time 0..1 -> 1 ms..20 s."));
    }
    v.push_back(F("env1.level", 1.0, 0, 1, "Output level of the voice (env1 always shapes loudness)."));
    v.push_back(F("env1.pw", 0.0, -1, 1, "Env 1 -> pulse width / wavetable position (all oscillators)."));
    v.push_back(F("env1.cutoff", 0.0, -1, 1, "Env 1 -> filter cutoff (+-4 octaves)."));
    v.push_back(F("env1.dtn13", 0.0, -1, 1, "Env 1 -> detune of oscillators 1 and 3 (+-1 semitone)."));
    for (int i = 2; i <= 3; ++i) {
        const std::string g = "env" + std::to_string(i), n = std::to_string(i);
        v.push_back(F(g + ".reso", 0.0, -1, 1, "Env " + n + " -> filter resonance."));
        v.push_back(F(g + ".pw", 0.0, -1, 1, "Env " + n + " -> pulse width / wavetable position."));
        v.push_back(F(g + ".cutoff", 0.0, -1, 1, "Env " + n + " -> filter cutoff (+-4 octaves)."));
        v.push_back(F(g + ".pitch", 0.0, -1, 1, "Env " + n + " -> pitch of all oscillators (+-24 semitones)."));
    }
    v.push_back(B("filter.on", true));
    v.push_back(E("filter.type", "ldr lp 24dB", FILTER_TYPES, "13 filter types."));
    v.push_back(F("filter.cutoff", 0.8, 0, 1, "Cutoff 0..1 -> 20 Hz..20 kHz (exponential)."));
    v.push_back(F("filter.reso", 0.15, 0, 1, "Resonance 0..1."));
    v.push_back(F("filter.drive", 0.0, 0, 1, "Pre-filter saturation."));
    v.push_back(F("filter.keytrk", 0.0, 0, 1, "Keyboard tracking (1 = cutoff follows pitch)."));
    v.push_back(F("filter.veltrk", 0.0, 0, 1, "Velocity -> cutoff."));
    v.push_back(E("filter.mw", "off", MW_MODES, "Mod wheel -> cutoff (+ opens, - closes)."));
    v.push_back(F("amp.drive", 0.0, 0, 1, "Post-filter saturation."));
    v.push_back(F("amp.vol", 0.8, 0, 1, "Voice volume."));
    v.push_back(F("amp.pan", 0.0, -1, 1, "Pan."));
    v.push_back(F("amp.veltrk", 0.5, 0, 1, "Velocity -> loudness."));
    v.push_back(F("amp.spread", 0.3, 0, 1, "Spread voices across the stereo field."));
    v.push_back(B("trancegate.on", false));
    v.push_back(F("trancegate.mix", 1.0, 0, 1));
    v.push_back(F("trancegate.contour", 0.2, 0, 1, "Smoothing of the gate edges."));
    v.push_back(F("trancegate.width", 0.5, 0, 1, "Gate-open fraction of each step."));
    v.push_back(E("trancegate.speed", "1/16", DIVISIONS));
    v.push_back(B("trancegate.stereo", false, "Right channel plays the pattern one step later."));
    v.push_back({STEPS_KEY, K::Steps, Value("open"), 0, 1, {}, "", "16 step levels 0..1."});
    v.push_back(B("delay.on", false));
    v.push_back(F("delay.mix", 0.3, 0, 1));
    v.push_back(F("delay.fbk", 0.4, 0, 0.95, "Feedback."));
    v.push_back(F("delay.mod", 0.1, 0, 1, "Time modulation (chorus-ish wobble)."));
    v.push_back(F("delay.low", 0.0, 0, 1, "High-pass in the feedback path (0 = off)."));
    v.push_back(F("delay.high", 1.0, 0, 1, "Low-pass in the feedback path (1 = open)."));
    v.push_back(E("delay.type", "stereo", DELAY_TYPES));
    v.push_back(E("delay.time", "1/8D", DIVISIONS));
    v.push_back(B("reverb.on", false));
    v.push_back(F("reverb.mix", 0.25, 0, 1));
    v.push_back(F("reverb.decay", 0.5, 0, 1, "Decay 0..1 -> 0.2..12 s."));
    v.push_back(F("reverb.pre_dly", 0.1, 0, 1, "Pre-delay 0..1 -> 0..250 ms."));
    v.push_back(F("reverb.mod", 0.2, 0, 1));
    v.push_back(F("reverb.low", 0.1, 0, 1, "Low cut of the reverb input."));
    v.push_back(F("reverb.high", 0.6, 0, 1, "Brightness of the tail."));
    v.push_back(B("distortion.on", false));
    v.push_back(F("distortion.drive", 0.3, 0, 1));
    v.push_back(F("distortion.tone", 0.7, 0, 1));
    v.push_back(F("distortion.mix", 1.0, 0, 1));
    v.push_back(B("distortion.mod", false, "Mod wheel opens up the drive."));
    v.push_back(B("arp.on", false));
    v.push_back(E("arp.mode", "up", ARP_MODES));
    v.push_back(E("arp.speed", "1/16", DIVISIONS));
    v.push_back(E("arp.gate", "1/16", DIVISIONS, "Note length (relative to speed)."));
    v.push_back(I("arp.octave", 1, 1, 4, "Octave range."));
    v.push_back(B("arp.retrig", false, "Restart pattern on first key press."));
    v.push_back(F("glide.speed", 0.0, 0, 1, "Portamento time 0..1 -> instant..2 s."));
    v.push_back(I("pitch.pb_range", 2, 0, 24, "Pitch-bend range in semitones."));
    v.push_back(F("pitch.vib_dpt", 0.0, 0, 1, "Vibrato depth (0..1 = 0..1 semitone)."));
    v.push_back(F("pitch.vib_spd", 0.4, 0, 1, "Vibrato rate 1..12 Hz."));
    v.push_back(B("pitch.mod", true, "Mod wheel adds vibrato."));
    v.push_back(I("voices", 8, 1, 16, "Polyphony (1 = mono, legato glide)."));
    v.push_back(F("master.vol", 0.8, 0, 1));
    v.push_back(F("master.bpm", 120.0, 40, 300, "Tempo (arp, trance gate, delay, synced LFOs)."));
    return v;
}

// physical mappings
double cutoff_hz(double x) { return 20.0 * std::pow(1000.0, x); }
double env_time(double x) { return 0.001 * std::pow(20000.0, x); }
double lfo_hz(double x) { return 0.05 * std::pow(600.0, x); }
double lfo_period_beats(double x) { return 16.0 * std::pow(2.0, -std::nearbyint(x * 7)); }
double glide_time(double x) { return 2.0 * x * x; }

// ============================================================================ wavetable families
std::vector<double> vowel_amp(char v) {
    static const std::map<char, std::vector<std::pair<double, double>>> VW = {
        {'a', {{800, 1}, {1150, .5}, {2900, .25}}}, {'e', {{400, 1}, {1700, .5}, {2600, .3}}},
        {'i', {{270, 1}, {2150, .45}, {2950, .3}}}, {'o', {{450, 1}, {800, .4}, {2830, .2}}},
        {'u', {{325, 1}, {700, .35}, {2530, .1}}}};
    const auto& fs = VW.at(v);
    return amp_of([&fs](double k) {
        double s = 0.0;
        for (const auto& [hz, a] : fs) s += a * gauss(k, hz / 110.0, std::max(0.9, hz / 110.0 * 0.15));
        return s / std::sqrt(k);
    });
}
std::function<Spectrum(double)> vowel_family(const std::string& seq) {
    return [seq](double m) {
        const double pos = m * double(seq.size() - 1);
        const size_t i = std::min(size_t(pos), seq.size() - 2);
        const double t = pos - double(i);
        const auto a = vowel_amp(seq[i]), b = vowel_amp(seq[i + 1]);
        std::vector<double> c(a.size());
        for (size_t k = 0; k < c.size(); ++k) c[k] = (1 - t) * a[k] + t * b[k];
        return spec(c);
    };
}
bool odd(double k) { return std::fmod(k, 2.0) == 1.0; }
double sgn(double x) { return x > 0 ? 1.0 : x < 0 ? -1.0 : 0.0; }
double pymod1(double x) { return x - std::floor(x); }   // Python's x % 1.0

const Bank& bank() {
    static const Bank BANK = [] {
        std::vector<std::pair<std::string, Family>> f;
        auto add = [&f](const std::string& n, int frames, std::function<Spectrum(double)> fn) {
            f.push_back({n, {frames, std::move(fn)}});
        };
        // classic single-frame shapes
        add("sawtooth", 1, [](double) { return spec(amp_of([](double k) { return 1.0 / k; })); });
        add("square", 1, [](double) { return spec(amp_of([](double k) { return odd(k) ? 1.0 / k : 0.0; })); });
        add("triangle", 1, [](double) {
            std::vector<double> th(WT_NH + 1);
            for (int k = 0; k <= WT_NH; ++k) {   // np: -pi/2 + pi * (((K - 1) // 2) % 2), floored division
                const long q = long(std::floor((k - 1) / 2.0));
                th[size_t(k)] = -PI / 2 + PI * double(((q % 2) + 2) % 2);
            }
            return spec(amp_of([](double k) { return odd(k) ? 1.0 / (k * k) : 0.0; }), th);
        });
        add("sine", 1, [](double) { return spec(amp_of([](double k) { return k == 1.0 ? 1.0 : 0.0; })); });
        // morphing families (pw scans the 8 frames)
        add("sync saw", 8, [](double m) { return cyc([m](double x) { return wt_saw(x * (1 + 7 * m)); }); });
        add("digital", 8, [](double m) {
            const double L = 2 + 30 * m;
            return cyc([L](double x) { return std::nearbyint(wt_saw(x) * L) / L; });
        });
        add("digital 2", 8, [](double m) {
            const double L = 2 + 14 * m;
            return cyc([L](double x) { return std::nearbyint(wt_tri(x) * L) / L; });
        });
        add("digital 3", 8, [](double m) {
            const double n = 8 + 56 * m;
            return cyc([n](double x) { return wt_saw(std::floor(x * n) / n); });
        });
        add("digital 4", 8, [](double m) {
            const double r = std::nearbyint(2 + 6 * m);
            return cyc([r](double x) { return 0.5 * sgn(std::sin(TWO_PI * x)) + 0.5 * sgn(std::sin(TWO_PI * x * r)); });
        });
        add("nasty 1", 8, [](double m) { return cyc([m](double x) { return wt_fold(wt_saw(x) * (1 + 5 * m)); }); });
        add("nasty 2", 8, [](double m) {
            return cyc([m](double x) { return 0.7 * wt_fold(wt_tri(x) * (1 + 6 * m)) + 0.3 * sgn(std::sin(TWO_PI * x)); });
        });
        add("nasty 3", 8, [](double m) {
            const double r = std::nearbyint(2 + 8 * m);
            return cyc([r](double x) { return wt_saw(x) * std::sin(TWO_PI * x * r); });
        });
        add("nasty 4", 8, [](double m) {
            return cyc([m](double x) { const double s = wt_saw(x); return std::sin(TWO_PI * x + (2 + 10 * m) * s * s * s); });
        });
        const double ratios[4] = {1, 2, 3, 5};
        for (int i = 0; i < 4; ++i) {
            const double r = ratios[i];
            add("fm " + std::to_string(i + 1), 8, [r](double m) {
                return cyc([m, r](double x) { return std::sin(TWO_PI * x + 8 * m * std::sin(TWO_PI * r * x)); });
            });
        }
        add("fold 1", 8, [](double m) { return cyc([m](double x) { return wt_fold(std::sin(TWO_PI * x) * (1 + 5 * m)); }); });
        add("fold 2", 8, [](double m) {   // ((fold(...) * (0.5 + m)) % 1.0) - 0.5
            return cyc([m](double x) {
                return pymod1(wt_fold(wt_saw(x) * 0.5 + std::sin(TWO_PI * 2 * x) * 0.5) * (0.5 + m)) - 0.5;
            });
        });
        add("organ", 8, [](double m) {
            static const std::map<int, double> w = {{2, .8}, {3, .6}, {4, .5}, {6, .4}, {8, .3}};
            return spec(amp_of([m](double k) {
                auto it = w.find(int(k));
                return (k == 1.0 ? 1.0 : 0.0) + m * (it == w.end() ? 0.0 : it->second);
            }));
        });
        add("vocal 1", 8, vowel_family("aeiou"));
        add("vocal 2", 8, vowel_family("uoaie"));
        add("vocal 3", 8, vowel_family("oiaue"));
        add("glass", 8, [](double m) {
            return spec(amp_of([m](double k) {
                return (std::fmod(k, 3.0) == 1.0 ? 1.0 / k : 0.0) * (1 + 3 * m * (std::fmod(k, 2.0) == 0.0 ? 1.0 : 0.0));
            }));
        });
        add("bell", 8, [](double m) {
            static const int idx[7] = {1, 2, 3, 5, 7, 11, 13};
            static const double w[7] = {1, .6, .45, .5, .3, .25, .2};
            std::vector<double> a(WT_NH + 1, 0.0);
            for (int i = 0; i < 7; ++i) a[size_t(idx[i])] = w[i] * (0.3 + 0.7 * m);
            a[1] = 1.0;
            return spec(a);
        });
        add("metal", 8, [](double m) {
            return spec(amp_of([m](double k) {
                const double s = std::sin(k * (0.5 + 3 * m));
                return odd(k) ? std::pow(k, -0.6) * (1 + 3 * s * s) : 0.0;
            }));
        });
        add("reso 1", 8, [](double m) {
            const double c = 2 + 40 * m;
            return spec(amp_of([c](double k) { return (1 / k) * (1 + 12 * gauss(k, c, 1.3)) / (1 + std::pow(k / (c * 2.5), 4)); }));
        });
        add("reso 2", 8, [](double m) {
            const double c = 2 + 25 * m;
            return spec(amp_of([c](double k) {
                return (1 / k) * (1 + 8 * gauss(k, c, 1.2) + 6 * gauss(k, c * 2.7, 1.5)) / (1 + std::pow(k / (c * 5), 4));
            }));
        });
        add("bass", 8, [](double m) {
            return spec(amp_of([m](double k) { const double r = k / (2 + 10 * m); return 1 / k / (1 + r * r); }));
        });
        add("string", 8, [](double m) {
            return spec(amp_of([m](double k) { return std::pow(k, -1.2) * (1 + 0.8 * std::cos(TWO_PI * k * (0.05 + 0.45 * m))); }));
        });
        add("brass", 8, [](double m) {
            return spec(amp_of([m](double k) { return (1 / k) * (1 + 5 * gauss(k, 4 + 6 * m, 2.0)) / (1 + std::pow(k / 24, 3)); }));
        });
        add("choir", 8, [](double m) {
            static const auto v1 = vowel_family("aeiou"), v2 = vowel_family("uoaie");
            return 0.5 * (v1(m) + v2(1 - m));
        });
        add("buzz", 8, [](double m) { return spec(amp_of([m](double k) { return std::pow(k, -(0.15 + 0.85 * m)); })); });
        add("harm sweep", 8, [](double m) { return spec(amp_of([m](double k) { return gauss(k, 1 + 14 * m, 1.5); })); });
        add("spike", 8, [](double m) {
            return cyc([m](double x) { const double z = (x - 0.5) / (0.01 + 0.25 * (1 - m)); return std::exp(-z * z); });
        });
        add("saw oct", 8, [](double m) { return cyc([m](double x) { return 0.6 * wt_saw(x) + 0.6 * m * wt_saw(2 * x); }); });
        add("saw 5th", 8, [](double m) { return cyc([m](double x) { return 0.6 * wt_saw(x) + 0.6 * m * wt_saw(3 * x); }); });
        add("noise 2", 8, [](double m) {   // a fixed random spectrum (seed 7) morphing into another
            Rng rng(7);
            std::vector<double> a0(WT_NH + 1), a1(WT_NH + 1), th(WT_NH + 1), a(WT_NH + 1, 0.0);
            for (auto& x : a0) x = rng.random();
            for (auto& x : a1) x = rng.random();
            for (auto& x : th) x = rng.uniform(0.0, TWO_PI);
            for (int k = 1; k <= WT_NH; ++k)
                a[size_t(k)] = ((1 - m) * a0[size_t(k)] + m * a1[size_t(k)]) * std::pow(double(k), -0.8);
            return spec(a, th);
        });
        return Bank(std::move(f), 0.4, "sawtooth");
    }();
    return BANK;
}

// ============================================================================ filters (RBJ second-order sections)
Sos design_sos(const std::string& ftype, double fc, double res, double sr) {
    fc = std::min(std::max(fc, 15.0), 0.45 * sr);
    const double w = TWO_PI * fc / sr;
    auto w_of = [&](double mult) { return TWO_PI * std::min(std::max(fc * mult, 15.0), 0.47 * sr) / sr; };
    if (ftype == "ldr lp 24dB") return {bq("lp", w_of(0.92), 0.6), bq("lp", w, qr(res, 1.0, 18.0))};
    if (ftype == "lp 24dB") return {bq("lp", w, 0.5412), bq("lp", w, qr(res, 1.3065, 16.0))};
    if (ftype == "lp 18dB") return {pole("lp", w), bq("lp", w, qr(res, 0.9, 14.0))};
    if (ftype == "lp 12dB") return {bq("lp", w, qr(res, 0.707, 14.0))};
    if (ftype == "lp 6dB") return {pole("lp", w)};
    if (ftype == "hp 24dB") return {bq("hp", w, 0.5412), bq("hp", w, qr(res, 1.3065, 16.0))};
    if (ftype == "hp 12dB") return {bq("hp", w, qr(res, 0.707, 14.0))};
    if (ftype == "hp 6dB") return {pole("hp", w)};
    if (ftype == "bp 12dB") return {bq("bp", w, qr(res, 0.6, 20.0))};
    if (ftype == "bp 24dB") { const double q = qr(res, 0.9, 16.0); return {bq("bp", w, q), bq("bp", w, q)}; }
    if (ftype == "notch") return {bq("notch", w, qr(res, 0.7, 12.0))};
    if (ftype == "peak") return {peak(w, 1.2, res * 24.0)};
    return {bq("bp", w, 4 + res * 8), bq("bp", w_of(1.9), 4 + res * 8)};   // formant: two resonant band-passes
}

// ============================================================================ the patch as typed fields
struct OscP { bool on; double vol, dtn, pw; int semi; std::string wave; };
struct LfoP { double speed, dtn, pw, cutoff; bool sync, rtg; std::string shape; };
struct EnvP { double a, d, s, r; };   // as seconds / level

struct VP {
    OscP osc[3];
    bool retrig;
    int vcs;
    double fat, age;
    LfoP lfo[3];
    EnvP env[3];
    double env1_level, env1_pw, env1_cutoff, env1_dtn13;
    double env_reso[3] = {}, env_pw[3] = {}, env_cutoff[3] = {}, env_pitch[3] = {};   // index 1, 2 = env2, env3
    bool filter_on;
    std::string filter_type, filter_mw;
    double cutoff, reso, fdrive, keytrk, veltrk;
    double amp_drive, amp_vol, amp_pan, amp_veltrk, amp_spread;
    bool tg_on, tg_stereo;
    double tg_mix, tg_contour, tg_width;
    std::string tg_speed;
    std::vector<double> tg_pattern;
    bool dl_on;
    double dl_mix, dl_fbk, dl_mod, dl_low, dl_high;
    std::string dl_type, dl_time;
    bool rv_on;
    double rv_mix, rv_decay, rv_pre, rv_mod, rv_low, rv_high;
    bool ds_on;
    double ds_drive, ds_tone, ds_mix;
    bool arp_on, arp_retrig;
    std::string arp_mode, arp_speed, arp_gate;
    int arp_octave;
    double glide, vib_dpt, vib_spd, master_vol;
    int voices;

    VP(const Patch& patch, const std::map<std::string, std::vector<double>>& patterns) {
        const PatchView p{patch};
        for (int i = 0; i < 3; ++i) {
            const std::string g = "osc" + std::to_string(i + 1) + ".";
            osc[i] = {p.b(g + "on"), p.f(g + "vol"), p.f(g + "dtn"), p.f(g + "pw"), p.i(g + "semi"), p.s(g + "wave")};
            const std::string l = "lfo" + std::to_string(i + 1) + ".";
            lfo[i] = {p.f(l + "speed"), p.f(l + "dtn"), p.f(l + "pw"), p.f(l + "cutoff"), p.b(l + "sync"), p.b(l + "rtg"),
                      p.s(l + "shape")};
            const std::string e = "env" + std::to_string(i + 1) + ".";
            env[i] = {env_time(p.f(e + "a")), env_time(p.f(e + "d")), p.f(e + "s"), env_time(p.f(e + "r"))};
            if (i > 0) {
                env_reso[i] = p.f(e + "reso");
                env_pw[i] = p.f(e + "pw");
                env_cutoff[i] = p.f(e + "cutoff");
                env_pitch[i] = p.f(e + "pitch");
            }
        }
        retrig = p.b("osc.retrig");
        vcs = std::min(MAXS, std::max(1, p.i("stack.vcs")));
        fat = p.f("stack.fat");
        age = p.f("stack.age");
        env1_level = p.f("env1.level"); env1_pw = p.f("env1.pw"); env1_cutoff = p.f("env1.cutoff");
        env1_dtn13 = p.f("env1.dtn13");
        filter_on = p.b("filter.on"); filter_type = p.s("filter.type"); filter_mw = p.s("filter.mw");
        cutoff = p.f("filter.cutoff"); reso = p.f("filter.reso"); fdrive = p.f("filter.drive");
        keytrk = p.f("filter.keytrk"); veltrk = p.f("filter.veltrk");
        amp_drive = p.f("amp.drive"); amp_vol = p.f("amp.vol"); amp_pan = p.f("amp.pan");
        amp_veltrk = p.f("amp.veltrk"); amp_spread = p.f("amp.spread");
        tg_on = p.b("trancegate.on"); tg_mix = p.f("trancegate.mix"); tg_contour = p.f("trancegate.contour");
        tg_width = p.f("trancegate.width"); tg_speed = p.s("trancegate.speed"); tg_stereo = p.b("trancegate.stereo");
        auto it = patterns.find(p.s(STEPS_KEY));
        tg_pattern = it != patterns.end() ? it->second : std::vector<double>(N_STEPS, 1.0);
        tg_pattern.resize(N_STEPS, 0.0);
        dl_on = p.b("delay.on"); dl_mix = p.f("delay.mix"); dl_fbk = p.f("delay.fbk"); dl_mod = p.f("delay.mod");
        dl_low = p.f("delay.low"); dl_high = p.f("delay.high"); dl_type = p.s("delay.type"); dl_time = p.s("delay.time");
        rv_on = p.b("reverb.on"); rv_mix = p.f("reverb.mix"); rv_decay = p.f("reverb.decay");
        rv_pre = p.f("reverb.pre_dly"); rv_mod = p.f("reverb.mod"); rv_low = p.f("reverb.low");
        rv_high = p.f("reverb.high");
        ds_on = p.b("distortion.on"); ds_drive = p.f("distortion.drive"); ds_tone = p.f("distortion.tone");
        ds_mix = p.f("distortion.mix");
        arp_on = p.b("arp.on"); arp_mode = p.s("arp.mode"); arp_speed = p.s("arp.speed"); arp_gate = p.s("arp.gate");
        arp_octave = std::min(4, std::max(1, p.i("arp.octave"))); arp_retrig = p.b("arp.retrig");
        glide = glide_time(p.f("glide.speed"));
        vib_dpt = p.f("pitch.vib_dpt"); vib_spd = p.f("pitch.vib_spd");
        voices = std::max(1, p.i("voices"));
        master_vol = p.f("master.vol");
    }
};

// ============================================================================ a voice
struct Ctx {
    double sr, bpm = 120.0, vib = 0.0;   // no pitch wheel / mod wheel offline
    double lfo_phase[3] = {0, 0, 0};     // free-running reference phases
    Rng* rng = nullptr;
};

double lfo_rate(const LfoP& l, double bpm) { return l.sync ? bpm / 60.0 / lfo_period_beats(l.speed) : lfo_hz(l.speed); }

class Voice {
public:
    bool active = false, gate = false;
    int note = 60;
    double vel = 1.0, pitch = 60.0, target = 60.0;
    long start_order = 0;

    Voice(int idx, Rng& rng) : env_{mk(), mk(), mk()} {
        for (auto& row : phase_)
            for (auto& v : row) v = rng.random();
        pos_ = std::fmod(idx * 0.618034, 1.0) * 2.0 - 1.0;
    }

    void note_on(int n, double v, const VP& P, Ctx& ctx, std::optional<double> glide_from, bool legato) {
        const bool was_active = active;
        active = gate = true;
        note = n;
        vel = v;
        target = double(n);
        if (glide_from && P.glide > 0.003) pitch = *glide_from;
        else if (!legato) pitch = double(n);
        if (legato) return;
        for (auto& e : env_) e.trigger();
        if (P.retrig)
            for (auto& row : phase_)
                for (auto& x : row) x = 0.0;
        for (auto& row : drift_)
            for (auto& d : row) d = ctx.rng->uniform(-12.0, 12.0);
        for (int i = 0; i < 3; ++i) lfo_ph_[i] = P.lfo[i].rtg ? 0.0 : ctx.lfo_phase[i];
        if (!was_active) {
            zi_.clear();
            prev_e1_ = 0.0;
        }
    }
    void release() {
        gate = false;
        for (auto& e : env_) e.release();
    }

    void render(double* outl, double* outr, int n, const VP& P, Ctx& ctx) {
        const double sr = ctx.sr;
        double e[3];
        for (int i = 0; i < 3; ++i) e[i] = env_[i].advance(n, sr, P.env[i].a, P.env[i].d, P.env[i].s, P.env[i].r);
        const double e1 = e[0], e2 = e[1], e3 = e[2];
        if (env_[0].stage == ADSR::IDLE && e1 <= 1e-4) {
            active = false;
            return;
        }
        double lfo[3];
        for (int i = 0; i < 3; ++i) {   // LFOs (control rate)
            double ph = lfo_ph_[i] + lfo_rate(P.lfo[i], ctx.bpm) * n / sr;
            if (ph >= 1.0) {
                ph = std::fmod(ph, 1.0);
                sh_[i] = ctx.rng->uniform(-1.0, 1.0);
            }
            lfo_ph_[i] = ph;
            lfo[i] = lfo_value(P.lfo[i].shape, ph, sh_[i]);
        }
        if (P.glide > 0.003) pitch += (target - pitch) * (1.0 - std::exp(-4.0 * n / (P.glide * sr)));
        else pitch = target;
        const double base = pitch + ctx.vib + (e2 * P.env_pitch[1] + e3 * P.env_pitch[2]) * 24.0;

        const int S = P.vcs;
        const double fat = std::pow(P.fat, 1.5) * 60.0;
        if (int(x_.size()) < n) x_.resize(size_t(n));
        double* x = x_.data();
        std::fill(x, x + n, 0.0);
        bool mixed = false;
        for (int i = 0; i < 3; ++i) {
            const OscP& o = P.osc[i];
            double semis = base + o.semi + o.dtn * 0.5 + lfo[i] * P.lfo[i].dtn * 0.5;
            if (i != 1) semis += e1 * P.env1_dtn13;
            const double f0 = 440.0 * std::pow(2.0, (semis - 69.0) / 12.0);
            double inc[MAXS], ph0[MAXS], inc_max = 0.0;
            for (int s = 0; s < S; ++s) {
                double off = (S > 1 ? -1.0 + 2.0 * s / (S - 1) : 0.0) * fat;
                if (P.age > 0.0) {
                    walk_[i][s] = walk_[i][s] * 0.995 + ctx.rng->normal(0.0, 0.6 * P.age);
                    off += drift_[i][s] * P.age + walk_[i][s];
                }
                inc[s] = f0 * std::pow(2.0, off / 1200.0) / sr;
                inc_max = std::max(inc_max, inc[s]);
                ph0[s] = phase_[i][s];
                phase_[i][s] = pymod1(ph0[s] + inc[s] * n);
            }
            if (!o.on || o.vol < 0.002) continue;
            double pw = o.pw + lfo[i] * P.lfo[i].pw * 0.5 + (e1 * P.env1_pw + e2 * P.env_pw[1] + e3 * P.env_pw[2]) * 0.45;
            pw = clip(pw, 0.0, 1.0);
            osc(i, o.wave, ph0, inc, S, pw, inc_max * sr, n, ctx, o.vol, x);
            mixed = true;
        }
        if (!mixed) return;

        if (P.filter_on) {
            const double d = P.fdrive;
            if (d > 0.001) {
                const double gd = 1.0 + d * 8.0, ig = 1.0 / std::sqrt(gd);
                for (int i = 0; i < n; ++i) x[i] = std::tanh(x[i] * gd) * ig;
            }
            double octs = (e1 * P.env1_cutoff + e2 * P.env_cutoff[1] + e3 * P.env_cutoff[2]) * 4.0;
            octs += (lfo[0] * P.lfo[0].cutoff + lfo[1] * P.lfo[1].cutoff + lfo[2] * P.lfo[2].cutoff) * 3.0;
            octs += P.keytrk * (pitch - 60.0) / 12.0;
            octs += P.veltrk * (vel - 0.5) * 3.0;   // the mod wheel rests at 0 offline
            const double fc = cutoff_hz(P.cutoff) * std::pow(2.0, octs);
            const double res = clip(P.reso + 0.5 * (e2 * P.env_reso[1] + e3 * P.env_reso[2]), 0.0, 1.0);
            const Sos sos = design_sos(P.filter_type, fc, res, sr);
            if (zi_.size() != sos.size()) zi_.assign(sos.size(), {0.0, 0.0});
            sosfilt(sos, x, size_t(n), zi_);
        }
        for (int i = 0; i < n; ++i) x[i] *= prev_e1_ + (e1 - prev_e1_) * double(i + 1) / n;
        prev_e1_ = e1;
        if (P.amp_drive > 0.001) {
            const double gd = 1.0 + P.amp_drive * 6.0, ig = 1.0 / std::sqrt(gd);
            for (int i = 0; i < n; ++i) x[i] = std::tanh(x[i] * gd) * ig;
        }
        const double vt = P.amp_veltrk;
        const double g = (1.0 - vt + vt * vel) * P.env1_level * P.amp_vol * 0.9;
        const double p = clip(P.amp_pan + P.amp_spread * pos_, -1.0, 1.0);
        const double ang = (p + 1.0) * PI / 4.0, cl = std::cos(ang) * g, cr = std::sin(ang) * g;
        for (int i = 0; i < n; ++i) {
            outl[i] += x[i] * cl;
            outr[i] += x[i] * cr;
        }
    }

private:
    static ADSR mk() { return ADSR(5e-4, 1e-3, 4.6, 6.9); }
    ADSR env_[3];
    double phase_[3][MAXS];
    double drift_[3][MAXS] = {};
    double walk_[3][MAXS] = {};
    std::vector<std::array<double, 2>> zi_;
    double lfo_ph_[3] = {0, 0, 0}, sh_[3] = {0, 0, 0}, apwm_[3] = {0, 0, 0};
    double prev_duty_[3] = {0.5, 0.5, 0.5}, noise_y_[3] = {0, 0, 0};
    double prev_e1_ = 0.0, pos_ = 0.0;
    std::vector<double> x_;

    void osc(int i, const std::string& wave, const double* ph0, const double* inc, int S, double pw, double fmax, int n,
             Ctx& ctx, double vol, double* x) {
        const double norm = 1.0 / std::sqrt(double(S));
        if (wave == "pulse" || wave == "async pwm") {   // band-limited pulse: difference of two saws
            double duty;
            if (wave == "async pwm") {
                apwm_[i] = pymod1(apwm_[i] + (0.37 + 0.21 * i) * n / ctx.sr);
                duty = 0.5 + (0.05 + 0.4 * pw) * std::sin(TWO_PI * apwm_[i]);
            } else {
                duty = 0.05 + 0.9 * pw;
            }
            const double d0 = prev_duty_[i];
            prev_duty_[i] = duty;
            const Bank::Row tab = bank().row("sawtooth", level_for(fmax * 1.02, ctx.sr), 0.0);
            const double g = vol * 0.7 * norm;
            for (int s = 0; s < S; ++s)
                for (int k = 0; k < n; ++k) {
                    const double ph = pymod1(ph0[s] + inc[s] * k);
                    const double d = d0 + (duty - d0) * double(k + 1) / n;
                    x[k] += (tab.read(ph) - tab.read(pymod1(ph + d))) * g;
                }
            return;
        }
        if (wave == "noise") {   // coloured noise: pw = one-pole low-pass amount
            const double c = pw * 0.97, g = vol * (1.0 + 2.0 * c);
            double y = noise_y_[i];
            for (int k = 0; k < n; ++k) {
                y = (1.0 - c) * (ctx.rng->normal() * 0.2) + c * y;
                x[k] += y * g;
            }
            noise_y_[i] = y;
            return;
        }
        const Bank::Row tab = bank().row(wave, level_for(fmax * 1.02, ctx.sr), pw);
        const double g = vol * norm;
        for (int s = 0; s < S; ++s)
            for (int k = 0; k < n; ++k) x[k] += tab.read(pymod1(ph0[s] + inc[s] * k)) * g;
    }
};

// ============================================================================ arpeggiator (note selection)
class Arp {
public:
    std::vector<std::pair<int, double>> held;   // (note, velocity) in press order
    bool running = false;

    explicit Arp(uint64_t seed) : rng_(seed) {}
    void press(int note, double vel) {
        release(note);
        held.push_back({note, vel});
    }
    void release(int note) {
        held.erase(std::remove_if(held.begin(), held.end(), [note](const auto& h) { return h.first == note; }), held.end());
    }
    void reset() { idx_ = -1; }

    std::vector<std::pair<int, double>> next(const std::string& mode, int octaves) {
        const auto seq = sequence(mode, octaves);
        if (seq.empty()) return {};
        if (mode == "chord") {
            auto base = held;
            std::sort(base.begin(), base.end());
            std::vector<std::pair<int, double>> out;
            for (int o = 0; o < octaves; ++o)
                for (const auto& [nn, v] : base) out.push_back({nn + 12 * o, v});
            return out;
        }
        if (mode == "random") return {rng_.choice(seq)};
        idx_ = (idx_ + 1) % long(seq.size());
        return {seq[size_t(idx_)]};
    }

private:
    Rng rng_;
    long idx_ = -1;

    std::vector<std::pair<int, double>> sequence(const std::string& mode, int octaves) const {
        auto base = held;
        if (mode != "played") std::sort(base.begin(), base.end());
        std::vector<std::pair<int, double>> seq;
        for (int o = 0; o < octaves; ++o)
            for (const auto& [nn, v] : base) seq.push_back({nn + 12 * o, v});
        auto bounce = [](const std::vector<std::pair<int, double>>& s) {   // s + s[-2:0:-1]
            auto out = s;
            for (long k = long(s.size()) - 2; k >= 1; --k) out.push_back(s[size_t(k)]);
            return out;
        };
        if (mode == "down") std::reverse(seq.begin(), seq.end());
        else if (mode == "updown") seq = bounce(seq);
        else if (mode == "downup") {
            std::reverse(seq.begin(), seq.end());
            seq = bounce(seq);
        }
        return seq;
    }
};

// ============================================================================ master effects
class OnePole {   // y = (1 - a) x + a y (scipy lfilter([1 - a], [1, -a]) with state)
public:
    double y = 0.0;
    double operator()(double x, double a) { return y = (1.0 - a) * x + a * y; }
};

class TranceGate {
public:
    explicit TranceGate(double sr) : sr_(sr) {}
    void process(Stereo& x, const VP& P, double beat, double bpm) {
        const size_t n = x.size();
        const double mix = P.tg_mix, step_b = div_beats(P.tg_speed), width = 0.05 + 0.95 * P.tg_width;
        const int shift = P.tg_stereo ? 1 : 0;
        const double tau = P.tg_contour * 0.5 * step_b * 60.0 / bpm;
        const double a = tau > 1e-5 ? std::exp(-1.0 / (tau * sr_)) : 0.0;
        for (size_t i = 0; i < n; ++i) {
            const double pos = (beat + double(i) * bpm / (60.0 * sr_)) / step_b;
            const double idx = std::floor(pos), frac = pos - idx;
            const long i0 = long(idx);
            const double open = frac < width ? 1.0 : 0.0;
            double gl = P.tg_pattern[size_t(((i0 % N_STEPS) + N_STEPS) % N_STEPS)] * open;
            double gr = P.tg_pattern[size_t((((i0 + shift) % N_STEPS) + N_STEPS) % N_STEPS)] * open;
            if (a > 0.0) {
                gl = zl_(gl, a);
                gr = zr_(gr, a);
            }
            x.l[i] *= 1.0 - mix + mix * gl;
            x.r[i] *= 1.0 - mix + mix * gr;
        }
    }

private:
    double sr_;
    OnePole zl_, zr_;
};

class Distortion {
public:
    explicit Distortion(double sr) : sr_(sr) {}
    void process(Stereo& x, const VP& P) {
        const double drive = P.ds_drive;   // the mod wheel (distortion.mod) rests at 0 offline
        const double g = 1.0 + drive * 30.0, bias = 0.15 * drive, tb = std::tanh(bias);
        const double ig = 1.0 / (std::sqrt(g) * 0.9), m = P.ds_mix;
        const double a = lp_coef(800.0 * std::pow(25.0, P.ds_tone), sr_);
        for (size_t i = 0; i < x.size(); ++i) {
            const double yl = zl_((std::tanh(x.l[i] * g + bias) - tb) * ig, a);
            const double yr = zr_((std::tanh(x.r[i] * g + bias) - tb) * ig, a);
            x.l[i] = x.l[i] * (1.0 - m) + yl * m;
            x.r[i] = x.r[i] * (1.0 - m) + yr * m;
        }
    }

private:
    double sr_;
    OnePole zl_, zr_;
};

class Delay {
public:
    static constexpr size_t SIZE = 1 << 19;
    explicit Delay(double sr) : sr_(sr), buf_{Vec(SIZE, 0.0), Vec(SIZE, 0.0)} {}
    // Per sample: every read sits at least min(tl, tr) - depth - 2 samples behind the write head (the original
    // splits its blocks so a read never overtakes the write; one sample at a time is the same thing).
    void process(Stereo& x, const VP& P, double bpm) {
        double t = div_beats(P.dl_time) * 60.0 / bpm * sr_;
        t = std::min(std::max(t, 64.0), double(SIZE) - 4096.0);
        const std::string& typ = P.dl_type;
        const double tl = t, tr = typ == "dual" ? t * 0.75 : t;
        const double fb = P.dl_fbk, a_lp = lp_coef(500.0 * std::pow(40.0, P.dl_high), sr_);
        const double a_hp = lp_coef(20.0 * std::pow(100.0, P.dl_low), sr_), depth = P.dl_mod * 0.004 * sr_;
        const int mode = typ == "mono" ? 1 : typ == "ping pong" ? 2 : typ == "cross" ? 3 : 0;
        const size_t mask = SIZE - 1;
        auto rd = [&](const Vec& b, double rp) {
            const double fl = std::floor(rp), fr = rp - fl;
            const size_t i0 = size_t(long(fl)) & mask;
            return b[i0] * (1 - fr) + b[(i0 + 1) & mask] * fr;
        };
        for (size_t i = 0; i < x.size(); ++i) {
            const double mod = depth * std::sin(TWO_PI * lfo_);
            lfo_ = pymod1(lfo_ + 0.6 / sr_);
            const double wl = rd(buf_[0], double(w_) - tl + mod), wr = rd(buf_[1], double(w_) - tr - mod);
            const double fl0 = lpl_(wl, a_lp), fr0 = lpr_(wr, a_lp);
            double fl = (fl0 - hpl_(fl0, a_hp)) * fb, fr = (fr0 - hpr_(fr0, a_hp)) * fb;
            double il = x.l[i], ir = x.r[i];
            if (mode == 1) {
                il = ir = 0.5 * (x.l[i] + x.r[i]);
                fl = fr = 0.5 * (fl + fr);
            } else if (mode == 2) {
                il = 0.5 * (x.l[i] + x.r[i]);
                ir = 0.0;
                std::swap(fl, fr);
            } else if (mode == 3) {
                std::swap(fl, fr);
            }
            buf_[0][w_] = il + fl;
            buf_[1][w_] = ir + fr;
            w_ = (w_ + 1) & mask;
            x.l[i] += wl * P.dl_mix;
            x.r[i] += wr * P.dl_mix;
        }
    }

private:
    double sr_;
    Vec buf_[2];
    size_t w_ = 0;
    double lfo_ = 0.0;
    OnePole lpl_, lpr_, hpl_, hpr_;
};

class Reverb {
public:
    explicit Reverb(double sr) : sr_(sr), fdn_(sr, 1 << 16) {}
    void process(Stereo& x, const VP& P) {
        const size_t n = x.size();
        const double a_in = lp_coef(20.0 * std::pow(20.0, P.rv_low * 2.0), sr_);
        Vec mono(n);
        for (size_t i = 0; i < n; ++i) {   // low cut of the input
            const double m = 0.5 * (x.l[i] + x.r[i]);
            mono[i] = m - in_(m, a_in);
        }
        mono = fdn_.predelay(mono, size_t(P.rv_pre * 0.25 * sr_));
        Vec ol(n), orr(n);
        fdn_.run(mono, ol, orr, 0.2 * std::pow(60.0, P.rv_decay), lp_coef(1500.0 * std::pow(12.0, P.rv_high), sr_),
                 P.rv_mod * 10.0, 0.31, 0.35, 0.0, 0.5);
        const double mix = P.rv_mix;
        for (size_t i = 0; i < n; ++i) {
            x.l[i] = x.l[i] * (1.0 - 0.3 * mix) + ol[i] * mix * 0.6;
            x.r[i] = x.r[i] * (1.0 - 0.3 * mix) + orr[i] * mix * 0.6;
        }
    }

private:
    double sr_;
    Fdn fdn_;
    OnePole in_;
};

class MasterFX {
public:
    explicit MasterFX(double sr) : gate_(sr), dist_(sr), delay_(sr), reverb_(sr) {}
    void process(Stereo& x, const VP& P, double beat, double bpm) {
        if (P.tg_on && P.tg_mix > 0.0) gate_.process(x, P, beat, bpm);
        if (P.ds_on) dist_.process(x, P);
        if (P.dl_on && P.dl_mix > 0.0) delay_.process(x, P, bpm);
        if (P.rv_on && P.rv_mix > 0.0) reverb_.process(x, P);
    }

private:
    TranceGate gate_;
    Distortion dist_;
    Delay delay_;
    Reverb reverb_;
};

// ============================================================================ the synth
class ValenceEngine final : public Engine {
public:
    ValenceEngine(int sr, int cb, int max_voices, uint64_t seed, const Patch& patch, double bpm,
                  const std::map<std::string, std::vector<double>>& patterns)
        : sr_(sr), cb_(cb), rng_(seed), P_(patch, patterns), fx_(sr), arp_(mix_seed({seed, 0xA4})), bpm_(bpm) {
        for (int i = 0; i < max_voices; ++i) voices_.emplace_back(i, rng_);
        ctx_.sr = double(sr);
        ctx_.bpm = bpm;
        ctx_.rng = &rng_;
    }
    void note_on(int note, double velocity, long when) override {
        push(when, Kind::On, note, clip(velocity, 0.0, 127.0) / 127.0);
    }
    void note_off(int note, long when) override { push(when, Kind::Off, note, 0.0); }

    Stereo render(size_t nframes) override {
        Stereo bus(nframes);
        const double beat0 = beat_;
        size_t pos = 0;
        while (pos < nframes) {
            while (!ev_.empty() && ev_.top().t <= t_) {
                const Ev e = ev_.top();
                ev_.pop();
                fire(e);
            }
            long step = long(std::min<size_t>(size_t(cb_), nframes - pos));
            if (!ev_.empty()) step = std::min(step, std::max(1L, ev_.top().t - t_));
            chunk(bus.l.data() + pos, bus.r.data() + pos, int(step));
            t_ += step;
            beat_ += double(step) * bpm_ / (60.0 * sr_);
            pos += size_t(step);
        }
        fx_.process(bus, P_, beat0, bpm_);
        const double k = 0.8;
        for (Vec* c : {&bus.l, &bus.r})
            for (auto& v : *c) {   // master volume, soft limiter
                v *= P_.master_vol;
                const double a = std::fabs(v);
                if (a > k) v = (v > 0 ? 1.0 : -1.0) * (k + (1 - k) * std::tanh((a - k) / (1 - k)));
            }
        return bus;
    }

private:
    enum class Kind { On, Off, VoiceOff, Tick };
    struct Ev {
        long t;
        long seq;
        Kind kind;
        int note;
        double vel;
        bool operator>(const Ev& o) const { return t != o.t ? t > o.t : seq > o.seq; }
    };
    int sr_, cb_;
    Rng rng_;
    VP P_;
    MasterFX fx_;
    Arp arp_;
    double bpm_;
    Ctx ctx_;
    std::vector<Voice> voices_;
    std::priority_queue<Ev, std::vector<Ev>, std::greater<Ev>> ev_;
    long t_ = 0, seq_ = 0, order_ = 0;
    double beat_ = 0.0, vib_ph_ = 0.0;
    std::vector<int> mono_stack_;
    std::optional<double> last_pitch_;
    static constexpr size_t MAX_EVENTS = 1 << 20;   // a runaway arp cannot grow the queue without bound

    void push(long t, Kind k, int note, double vel) {
        if (ev_.size() >= MAX_EVENTS) return;
        ev_.push({t, ++seq_, k, note, vel});
    }

    void fire(const Ev& e) {
        switch (e.kind) {
            case Kind::On:
                if (P_.arp_on) {
                    arp_.press(e.note, e.vel);
                    if (!arp_.running) arp_start();
                } else {
                    voice_on(e.note, e.vel);
                }
                break;
            case Kind::Off:
                if (P_.arp_on) arp_.release(e.note);
                else voice_off(e.note);
                break;
            case Kind::VoiceOff: voice_off(e.note); break;
            case Kind::Tick: arp_tick(); break;
        }
    }

    void voice_on(int note, double vel) {
        const size_t nv = std::min(voices_.size(), size_t(P_.voices));
        ++order_;
        if (nv == 1) {   // mono: legato glide while a key is held
            Voice& v = voices_[0];
            mono_stack_.erase(std::remove(mono_stack_.begin(), mono_stack_.end(), note), mono_stack_.end());
            mono_stack_.push_back(note);
            const bool legato = v.active && v.gate && P_.glide > 0.003;
            v.start_order = order_;
            v.note_on(note, vel, P_, ctx_, last_pitch_, legato);
        } else {
            Voice* v = nullptr;
            for (size_t i = 0; i < nv && !v; ++i)
                if (!voices_[i].active) v = &voices_[i];
            if (!v)   // steal: the oldest released voice, else the oldest
                for (size_t i = 0; i < nv; ++i)
                    if (!voices_[i].gate && (!v || voices_[i].start_order < v->start_order)) v = &voices_[i];
            if (!v)
                for (size_t i = 0; i < nv; ++i)
                    if (!v || voices_[i].start_order < v->start_order) v = &voices_[i];
            v->start_order = order_;
            v->note_on(note, vel, P_, ctx_, last_pitch_, false);
        }
        last_pitch_ = double(note);
    }

    void voice_off(int note) {
        if (P_.voices == 1) {
            mono_stack_.erase(std::remove(mono_stack_.begin(), mono_stack_.end(), note), mono_stack_.end());
            Voice& v = voices_[0];
            if (v.active && v.gate && v.note == note) {
                if (!mono_stack_.empty()) {   // fall back to the last key still held
                    const int prev = mono_stack_.back();
                    v.note_on(prev, v.vel, P_, ctx_, v.pitch, P_.glide > 0.003);
                    v.target = double(prev);
                    v.note = prev;
                } else {
                    v.release();
                }
            }
            return;
        }
        for (auto& v : voices_)
            if (v.active && v.gate && v.note == note) v.release();
    }

    double spb() const { return 60.0 * sr_ / bpm_; }

    void arp_start() {
        if (P_.arp_retrig) arp_.reset();
        const double step_b = div_beats(P_.arp_speed);
        const double ph = std::fmod(beat_, step_b);
        const double delta = (ph < 1e-6 || step_b - ph < 1e-6) ? 0.0 : step_b - ph;
        arp_.running = true;
        push(t_ + std::lround(delta * spb()), Kind::Tick, 0, 0.0);
    }

    void arp_tick() {
        if (!P_.arp_on || arp_.held.empty()) {
            arp_.running = false;
            return;
        }
        const double step_b = div_beats(P_.arp_speed);
        const double gate_b = std::min(div_beats(P_.arp_gate), step_b * 0.98);
        const long gate_s = std::max(long(gate_b * spb()), long(0.001 * sr_));
        for (const auto& [nn, v] : arp_.next(P_.arp_mode, P_.arp_octave)) {
            voice_on(nn, v);
            push(t_ + gate_s, Kind::VoiceOff, nn, 0.0);
        }
        push(t_ + std::max(1L, std::lround(step_b * spb())), Kind::Tick, 0, 0.0);
    }

    void chunk(double* l, double* r, int n) {
        ctx_.bpm = bpm_;
        vib_ph_ = pymod1(vib_ph_ + (1.0 + 11.0 * P_.vib_spd) * n / sr_);
        ctx_.vib = std::min(P_.vib_dpt, 1.0) * 0.8 * std::sin(TWO_PI * vib_ph_);
        for (int i = 0; i < 3; ++i) ctx_.lfo_phase[i] = pymod1(ctx_.lfo_phase[i] + lfo_rate(P_.lfo[i], bpm_) * n / sr_);
        for (auto& v : voices_)
            if (v.active) v.render(l, r, n, P_, ctx_);
    }
};

class Valence final : public HostedSynth {
public:
    Valence() {
        name = "valence";
        label = "Valence";
        style = "three-oscillator virtual analog (Vanguard-type architecture)";
        description = "three oscillators of 41 band-limited waves with a unison stack, 13 filters, three envelopes and "
                      "LFOs, 16-step trance gate, distortion, delay, reverb, arpeggiator, glide. Trance and EDM leads, "
                      "supersaws, plucks, acid and reese basses, gated pads, arps";
        roles = {"lead", "pad", "comp", "bass"};
        vparams = valence_params();
        steps_key = STEPS_KEY;
        const std::string factory = kit::join_chunks(VALENCE_FACTORY);
        std::vector<std::string> options;
        std::map<std::string, std::string> by_preset;
        register_patterns("valence", factory, options, by_preset);
        params = convert_params(vparams, {}, options);
        load_presets(factory, true, by_preset);
        // the pitch detector's window holds no single pitch here: stacked fourths, short plucks under their own
        // delay echoes (in tune dry), and risers that build over seconds
        unpitched_presets = {"Soul Pad", "Neo Soul Pad", "Trance Pluck", "Trance Pluck 2", "Trap Pluck",
                             "Noise Sweep", "EDM Build Riser", "Movie Trailer Rise"};
    }
    double release_s(const Params& p) const override { return env_time(p.f("env1_r")) * 1.1; }

protected:
    std::unique_ptr<Engine> make_engine(int sr, uint64_t seed, const Patch& patch, double bpm) const override {
        return std::make_unique<ValenceEngine>(sr, control_block, max_voices, seed, patch, bpm, patterns);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Valence, make_valence)

}  // namespace pmg::dsp
