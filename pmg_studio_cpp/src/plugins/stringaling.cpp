// STRING-A-LING - the String-A-Ling guitar synth as two studio plugins (port of pmg_dsp/plugins/stringaling.py).
//
//   stringaling   an extended Karplus-Strong string (pick-position comb, loop lowpass, fractional tuning; pick /
//                 palm mute / fingerpick / harmonic) through eight guitar models, then the rig in order: noise
//                 gate, compressor, drive pedal (5), tube amp (8), cabinet (6) with mic position, chorus,
//                 ping-pong delay, reverb, master.
//   riffstudio    a note writer making 16-step guitar riffs in five feels on the song's chords and in its key.
#include "pmg/json.h"
#include "pmg/plugins/kit.h"
#include "pmg/plugins/patterns.h"
#include "pmg/plugins/shared.h"

#include <set>

namespace pmg::dsp {
namespace {

#include "data/stringaling_data.inc"

using namespace kit;

const JsonValue& data() {
    static const JsonValue d = JsonValue::parse(join_chunks(STRINGALING_DATA));
    return d;
}

const std::map<std::string, std::vector<int>>& tunings() {
    static const std::map<std::string, std::vector<int>> T = [] {
        std::map<std::string, std::vector<int>> m;
        for (const auto& [k, v] : data()["tunings"].as_object()) {
            std::vector<int> s;
            for (const auto& x : v.as_array()) s.push_back(x.as_int());
            if (s.size() == 6) m[k] = s;
        }
        return m;
    }();
    return T;
}
std::vector<std::string> tuning_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : tunings()) v.push_back(k);
    return v;
}

struct Guitar { double pf, pq, bf, bg, out; };   // pickup resonance, its Q, body resonance, its gain, output
const std::vector<std::pair<std::string, Guitar>> GUITARS = {
    {"single_coil", {3600.0, 2.4, 195.0, 2.5, 0.95}}, {"carved_burst", {2500.0, 1.6, 145.0, 4.2, 1.25}},
    {"twang_slab", {4200.0, 2.8, 215.0, 1.8, 1.05}},  {"shred_hh", {3100.0, 2.1, 165.0, 2.2, 1.38}},
    {"semi_hollow", {2250.0, 1.4, 260.0, 5.0, 1.15}}, {"offset", {4400.0, 2.6, 230.0, 1.5, 0.92}},
    {"baritone_7", {2900.0, 2.2, 115.0, 3.0, 1.48}},  {"nylon", {1850.0, 0.9, 180.0, 5.5, 0.85}}};
struct Amp { double pre, bias, sag, mid_v, bright; };
const std::vector<std::pair<std::string, Amp>> AMPS = {
    {"black_panel", {1.6, 0.08, 0.15, -3.5, 3.0}}, {"brit_59", {4.2, 0.22, 0.35, 2.5, 2.2}},
    {"brit_hot", {6.8, 0.28, 0.28, 3.5, 2.8}},     {"chime_30", {3.5, 0.32, 0.42, 1.5, 4.0}},
    {"modern_dual", {9.5, 0.18, 0.20, -4.0, 3.2}}, {"boutique_od", {4.8, 0.25, 0.30, 4.2, 1.4}},
    {"tweed_5", {3.8, 0.36, 0.52, 1.8, 1.0}},      {"solid_clean", {1.2, 0.02, 0.05, 0.0, 2.4}}};
struct Cab { double lp, hp, rf, rg; };
const std::vector<std::pair<std::string, Cab>> CABS = {
    {"4x12_vintage", {4300.0, 88.0, 125.0, 3.2}}, {"4x12_modern", {4800.0, 95.0, 140.0, 4.0}},
    {"2x12_open", {5200.0, 80.0, 110.0, 2.0}},    {"2x12_alnico", {4600.0, 92.0, 150.0, 2.8}},
    {"1x12_combo", {3900.0, 105.0, 165.0, 3.5}},  {"di", {12000.0, 35.0, 120.0, 0.0}}};
const std::vector<std::string> DRIVES = {"green_od", "germ_fuzz", "grit_dist", "gold_boost", "tight_metal"};

template <class T>
const T& lookup(const std::vector<std::pair<std::string, T>>& tab, const std::string& k) {
    for (const auto& [n, v] : tab)
        if (n == k) return v;
    return tab.front().second;
}
template <class T>
std::vector<std::string> names(const std::vector<std::pair<std::string, T>>& tab) {
    std::vector<std::string> v;
    for (const auto& [n, _] : tab) v.push_back(n);
    return v;
}

Value json_value(const JsonValue& v) {
    if (v.is_bool()) return Value(v.as_bool());
    if (v.is_number()) return Value(v.as_number());
    if (v.is_string()) return Value(v.as_string());
    return Value(0.0);
}

}  // namespace

// The app's waveguide string: shaped noise burst, pick-position comb, loop lowpass (cur / next blend) times the
// decay, exact pitch by reading the loop slightly faster -> (n,).
Vec string_model(double f, size_t n, int sr, Rng& rng, double vel, double pick, double bright, double damping,
                 const std::string& art) {
    f = std::min(1800.0, std::max(45.0, f * (art == "harmonic" ? 2.0 : 1.0)));
    const double stiff = (0.15 + 0.72 * bright) * (art == "fingerpick" ? 0.55 : art == "palm_mute" ? 0.65 : 1.0);
    const double mix = art == "palm_mute" ? 0.16 : 0.25 + 0.45 * bright;   // weight of the current sample
    double decay = art == "palm_mute" ? 0.968 + 0.014 * (1 - damping)
                 : art == "harmonic" ? 0.9975 : 0.992 + 0.0072 * (1 - damping);
    decay = std::min(0.9992, std::max(0.92, decay));
    // y[n] = decay * (mix * y[n-P] + (1-mix) * y[n-P+1]): a loop of P - (1 - mix) samples
    const size_t P = std::max<size_t>(4, size_t(std::ceil(sr / f + (1.0 - mix))));
    const double r = f * (double(P) - (1.0 - mix)) / sr;   // >= 1: the loop is read a little faster
    const Vec white = rng.uniform_vec(P, -1.0, 1.0);
    Vec buf(P);
    double lp = 0.0;
    for (size_t i = 0; i < P; ++i) {   // the burst's one-pole lowpass (stiffness)
        lp += stiff * (white[i] - lp);
        buf[i] = lp * vel;
    }
    const size_t pd = size_t(std::max<long>(1, std::min<long>(long(P) - 1, std::lround(double(P) * std::min(0.9, std::max(0.05, pick))))));
    Vec comb(P);
    for (size_t i = 0; i < P; ++i) comb[i] = buf[i] - 0.85 * buf[(i + P - pd) % P];   // np.roll(buf, pd)
    const size_t m = size_t(double(n) * r) + 4;
    Vec y(m + P + 2, 0.0);
    for (size_t i = 0; i < P; ++i) y[i] = comb[i];
    for (size_t s = P; s < m; ++s) y[s] = decay * (mix * y[s - P] + (1.0 - mix) * y[s - P + 1]);
    Vec out(n);
    const size_t last = y.size() - 1;
    for (size_t i = 0; i < n; ++i) {
        const double pos = double(i) * r;
        const size_t i0 = size_t(pos);
        if (i0 >= last) { out[i] = y[last]; continue; }
        const double fr = pos - double(i0);
        out[i] = y[i0] * (1.0 - fr) + y[i0 + 1] * fr;
    }
    const Vec dc = smooth(out, std::max<size_t>(2, size_t(sr / 40.0)));   // the DC blocker
    for (size_t i = 0; i < n; ++i) out[i] -= dc[i];
    return out;
}

namespace {

class StringALing final : public Instrument {
public:
    StringALing() {
        name = "stringaling";
        label = "String-a-ling";
        style = "physical-model electric / acoustic guitar with a full rig (guitar-rig workflow)";
        description = "waveguide guitar (8 models, pickup and pick position, brightness, damping, body; pick / palm "
                      "mute / fingerpick / harmonic) through gate, compressor, 5 drive pedals, 8 tube amps with tone "
                      "stack and sag, 6 cabinets with mic position, chorus, ping-pong delay, reverb";
        roles = {"lead", "comp", "bass"};
        params = {
            P_enum("guitar", "single_coil", names(GUITARS), "GUITAR"),
            P_enum("articulation", "auto", {"auto", "pick", "palm_mute", "fingerpick", "harmonic"}, "PLAY",
                   "auto: pick, short notes palm-muted"),
            P_enum("tuning", "standard_e", tuning_names(), "TUNING",
                   "the riff studio and the fretboard use it; notes keep their pitch"),
            P_float("pickup", 0.5, 0, 1, "", "PICKUP", false, "0 bridge .. 1 neck"),
            P_float("pick_pos", 0.28, 0.05, 0.9, "", "PICK"),
            P_float("brightness", 0.65, 0, 1, "", "BRIGHT"),
            P_float("damping", 0.28, 0, 1, "", "DAMP"),
            P_float("body", 0.65, 0, 1, "", "BODY"),
            P_bool("gate_on", true, "GATE"), P_float("gate", 0.15, 0, 1, "", "THRESH"),
            P_bool("comp_on", false, "COMP"), P_float("sustain", 0.5, 0, 1, "", "SUSTAIN"),
            P_bool("drive_on", true, "DRIVE"),
            P_enum("drive_type", "green_od", DRIVES, "PEDAL"),
            P_float("drive", 0.5, 0, 1, "", "DRIVE"), P_float("drive_tone", 0.55, 0, 1, "", "TONE"),
            P_float("drive_level", 0.7, 0, 1, "", "LEVEL"),
            P_bool("amp_on", true, "AMP"), P_enum("amp", "brit_59", names(AMPS), "AMP"),
            P_float("gain", 0.55, 0, 1, "", "GAIN"), P_float("bass", 0.5, 0, 1, "", "BASS"),
            P_float("mid", 0.5, 0, 1, "", "MID"), P_float("treble", 0.5, 0, 1, "", "TREBLE"),
            P_float("presence", 0.5, 0, 1, "", "PRES"), P_float("amp_master", 0.7, 0, 1, "", "MASTER"),
            P_bool("cab_on", true, "CAB"), P_enum("cab", "4x12_vintage", names(CABS), "CAB"),
            P_float("mic", 0.25, 0, 1, "", "MIC", false, "0 on axis (bright) .. 1 off axis (warm)"),
            P_bool("mod_on", true, "CHORUS"), P_float("mod_rate", 0.35, 0, 1, "", "RATE"),
            P_float("mod_depth", 0.4, 0, 1, "", "DEPTH"), P_float("mod_mix", 0.35, 0, 1, "", "MIX"),
            P_bool("delay_on", true, "DELAY"), P_float("delay_time", 0.38, 0, 1, "", "TIME"),
            P_float("delay_fb", 0.35, 0, 0.86, "", "FDBK"), P_float("delay_mix", 0.28, 0, 1, "", "MIX"),
            P_bool("reverb_on", true, "REVERB"), P_float("rev_decay", 0.45, 0, 1, "", "DECAY"),
            P_float("rev_mix", 0.25, 0, 1, "", "MIX"),
            P_float("vel_sens", 0.5, 0, 1, "", "VEL"),
            P_float("volume", 0.78, 0, 1.5, "", "VOLUME"),
        };
        for (const auto& pk : data()["presets"].as_array()) {
            Params ps;
            for (const auto& [k, v] : pk["params"].as_object()) ps[k] = json_value(v);
            presets.emplace_back(pk["name"].as_string(), ps);
        }
        presets.emplace_back("Clean DI", Params{{"drive_on", false}, {"amp_on", false}, {"cab", Value(std::string("di"))},
                                                {"mod_on", false}, {"delay_on", false}, {"rev_mix", 0.12},
                                                {"gate_on", false}});
        presets.emplace_back("Nylon Concert",
                             Params{{"guitar", Value(std::string("nylon"))}, {"articulation", Value(std::string("fingerpick"))},
                                    {"drive_on", false}, {"amp", Value(std::string("solid_clean"))}, {"gain", 0.3},
                                    {"cab", Value(std::string("di"))}, {"mod_on", false}, {"delay_mix", 0.12},
                                    {"rev_mix", 0.3}, {"brightness", 0.45}, {"body", 0.9}});
    }

    double release_s(const Params&) const override { return 0.25; }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        std::string art = p.s("articulation");
        if (art == "auto") art = dur < 0.16 ? "palm_mute" : "pick";
        const double tail = art == "palm_mute" ? 0.2 : 1.4;   // the string rings on, then is damped
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t(std::min(tail, 0.25) * sr);
        const double v = 0.55 + 0.45 * vel_gain(vel, p.f("vel_sens"));
        Vec y = string_model(midi_hz(pitch), n, sr, ctx.rng, v, p.f("pick_pos"), p.f("brightness"), p.f("damping"), art);
        const double ton = double(n_on) / sr;
        const double k = lookup(GUITARS, p.s("guitar")).out * 0.6;
        for (size_t i = 0; i < n; ++i) {
            const double t = double(i) / sr;
            y[i] *= (t < ton ? 1.0 : std::exp(-(t - ton) * 4.6 / 0.12)) * k;
        }
        const size_t fo = std::min(n, size_t(0.004 * sr));
        const Vec fl = linspace(1.0, 0.0, fo);
        for (size_t i = 0; i < fo; ++i) y[n - fo + i] *= fl[i];
        return Stereo(y, y);
    }

    static Stereo drive(Stereo x, const Params& p) {
        const std::string kind = p.s("drive_type");
        const double amt = p.f("drive");
        const double g = 1.0 + amt * (kind == "germ_fuzz" ? 16.0 : 11.0);
        auto f = [kind, g](double v) {
            const double pre = v * g;
            if (kind == "germ_fuzz") return std::tanh(pre * 1.4 + 0.18 * pre * pre);
            if (kind == "grit_dist") return std::tanh(clip(pre, -0.85, 0.85) * 1.6);
            if (kind == "gold_boost") return 0.45 * v + 0.75 * std::tanh(pre * 0.8);
            return (2.0 / PI) * std::atan(pre * 1.5);
        };
        if (kind == "tight_metal") x = eq(x, {Band{"hp", 160.0, 2}});   // sub-tightened before the clip
        Stereo y = shaper(x, f, 2);
        y = eq(y, {Band{"lp", 1800.0 + 3800.0 * p.f("drive_tone"), 2}});
        return scaled(y, 0.4 + 0.8 * p.f("drive_level"));
    }

    static Stereo amp(const Stereo& x, const Params& p, int sr) {
        const Amp& a = lookup(AMPS, p.s("amp"));
        const double drv = a.pre * (0.25 + 1.85 * p.f("gain"));
        Vec e(x.size());
        for (size_t i = 0; i < x.size(); ++i) e[i] = std::max(std::fabs(x.l[i]), std::fabs(x.r[i]));
        const Vec env = smooth(e, std::max<size_t>(2, size_t(sr / 660.0)));
        const double tb = std::tanh(a.bias);
        Stereo y(x.size());
        for (size_t i = 0; i < x.size(); ++i) {
            const double scale = 1.0 / (1.0 + a.sag * env[i] * 2.2);
            y.l[i] = std::tanh(x.l[i] * drv * scale + a.bias) - tb;
            y.r[i] = std::tanh(x.r[i] * drv * scale + a.bias) - tb;
        }
        y = eq(y, {Band{"loshelf", 140.0, (p.f("bass") - 0.5) * 14.0},
                   Band{"peak", 750.0, (p.f("mid") - 0.5) * 14.0 + a.mid_v, 1.0},
                   Band{"hishelf", 2800.0, (p.f("treble") - 0.5) * 14.0 + a.bright},
                   Band{"peak", 4200.0, (p.f("presence") - 0.5) * 10.0, 0.9}}, sr);
        const double mg = 0.6 + 1.1 * p.f("amp_master");
        for (Vec* c : {&y.l, &y.r})
            for (auto& v : *c) v = std::tanh(v * mg) * 0.92;
        return y;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const Guitar& gt = lookup(GUITARS, p.s("guitar"));
        const double pfreq = gt.pf * (0.72 + 0.55 * (1.0 - p.f("pickup")));
        x = eq(x, {Band{"peak", pfreq, 20.0 * std::log10(std::max(0.708, gt.pq) / 0.707) * 0.8, 2.0}, Band{"lp", pfreq, 2},
                   Band{"peak", gt.bf, gt.bg * p.f("body"), 1.3}}, sr);
        if (p.b("gate_on")) x = gate_noise(x, db(0.001 + p.f("gate") * 0.04), sr, 8.0, 40.0);
        if (p.b("comp_on"))
            x = compress(x, -26.0 + 10.0 * (1.0 - p.f("sustain")), 2.0 + 4.0 * p.f("sustain"), sr, 10.0, 160.0);
        if (p.b("drive_on")) x = drive(std::move(x), p);
        if (p.b("amp_on")) x = amp(x, p, sr);
        if (p.b("cab_on")) {
            const Cab& c = lookup(CABS, p.s("cab"));
            const double lpf = c.lp * (1.15 - 0.35 * p.f("mic"));
            x = eq(x, {Band{"hp", c.hp, 2}, Band{"peak", c.rf, c.rg, 1.5}, Band{"lp", lpf, 2}, Band{"lp", lpf * 1.45, 2}}, sr);
        }
        if (p.b("mod_on") && p.f("mod_mix") > 0) {
            const double depth_ms = 380.0 * p.f("mod_depth") / sr * 1000.0;
            x = chorus(x, 0.2 + p.f("mod_rate") * 4.5, std::max(0.1, depth_ms / 2), 2.7 + depth_ms / 2, p.f("mod_mix"), sr);
        }
        if (p.b("delay_on") && p.f("delay_mix") > 0)
            x = delay(x, (60.0 + p.f("delay_time") * 680.0) / 1000.0, p.f("delay_fb") * 0.85, p.f("delay_mix"), true, sr, 0.25);
        if (p.b("reverb_on") && p.f("rev_mix") > 0)
            x = reverb(x, 0.25 + 0.6 * p.f("rev_decay"), p.f("rev_mix") * 0.55, 0.5, sr);
        const double vg = p.f("volume") * 1.15;
        for (Vec* c : {&x.l, &x.r})
            for (auto& v : *c) v = std::tanh(v * vg) * 0.92;
        return x;
    }
};

// ============================================================================ the riff studio
const std::vector<std::string> FEELS = {"rock", "soar", "grunge", "thrash", "math"};
const std::map<std::string, std::vector<int>> RIFF_SCALES = {
    {"rock", {0, 3, 5, 6, 7, 10}}, {"soar", {0, 2, 3, 5, 7, 9, 10}}, {"grunge", {0, 3, 5, 7, 10}},
    {"thrash", {0, 1, 3, 5, 7, 8, 10}}, {"math", {0, 2, 4, 5, 7, 9, 11}}};

struct Step {
    int i;
    std::vector<std::pair<int, int>> frets;   // (string, fret)
    std::string art;
    bool acc;
};

class RiffStudio final : public Generator {
public:
    RiffStudio() {
        name = "riffstudio";
        label = "Riff Studio";
        style = "String-a-ling's riff studio: 16-step guitar riffs on the song's chords";
        description = "guitar riff writer in five feels (rock / blues, soaring lead, grunge power chords, thrash palm "
                      "mutes, math-rock fingerpicking with harmonics) with swing, on the song's chords and tuning; "
                      "play it with String-a-ling";
        writes = {"lead", "comp"};
        params = {
            P_enum("feel", "rock", FEELS, "FEEL"),
            P_enum("tuning", "standard_e", tuning_names(), "TUNING"),
            P_float("swing", 0.0, 0, 0.45, "", "SWING"),
            P_float("density", 0.6, 0.1, 1, "", "DENSITY"),
            P_bool("follow", true, "CHORDS", "each bar's riff starts on its chord's root"),
            P_float("vary", 0.5, 0, 1, "", "VARY", false, "0: every bar the same riff; 1: a new one each bar"),
        };
        presets = {{"Blues Rock", {}},
                   {"Soaring Lead", {{"feel", "soar"}, {"density", 0.45}}},
                   {"Grunge Chords", {{"feel", "grunge"}, {"vary", 0.2}}},
                   {"Thrash Chug", {{"feel", "thrash"}, {"density", 0.9}}},
                   {"Math Rock", {{"feel", "math"}, {"swing", 0.1}}},
                   {"Shuffle Blues", {{"feel", "rock"}, {"swing", 0.33}}},
                   {"Drop D Riff", {{"feel", "grunge"}, {"tuning", "drop_d"}}}};
    }

    // One 16-step bar -- the app's generator's rules.
    static std::vector<Step> bar(Rng& rng, const std::string& feel, const std::vector<int>& scale, int root_fret, double dens) {
        std::vector<Step> out;
        const std::vector<int> scale5(scale.begin(), scale.begin() + long(std::min<size_t>(5, scale.size())));
        for (int i = 0; i < 16; ++i) {
            const double r = rng.random();
            if (feel == "thrash") {
                const bool acc = i == 0 || i == 4 || i == 7 || i == 10 || i == 14;
                if (i % 2 == 0 && !acc) out.push_back({i, {{0, 0}}, "palm_mute", false});
                else if (acc) {
                    const int fr = (root_fret + rng.choice(scale5)) % 10;
                    out.push_back({i, {{0, fr}, {1, fr + 2}}, i == 0 ? "palm_mute" : "pick", true});
                } else if (r < 0.65 * dens + 0.2) out.push_back({i, {{0, 0}}, "palm_mute", false});
            } else if (feel == "math") {
                if (i == 3 || i == 9 || i == 14) {
                    const int s = int(rng.integers(3, 6));
                    out.push_back({i, {{s, rng.random() > 0.45 ? 12 : 7}}, "harmonic", true});
                } else if (i % 3 == 0 || r < 0.7 * dens) {
                    const int s = i == 0 ? 0 : int(rng.integers(1, 6));
                    out.push_back({i, {{s, std::max(2, std::min(12, 3 + rng.choice(scale)))}}, "fingerpick", i == 0 || i == 8});
                }
            } else if (feel == "grunge") {
                const int b = i / 4;
                const std::pair<int, int> sf[4] = {{0, root_fret}, {1, root_fret}, {0, (root_fret + 3) % 8}, {1, (root_fret + 3) % 8}};
                const auto [s, fr] = sf[b];
                if (i % 4 == 0) out.push_back({i, {{s, fr}, {s + 1, fr + 2}, {s + 2, fr + 2}}, "pick", true});
                else if (i % 4 == 1) out.push_back({i, {{s, fr}, {s + 1, fr + 2}}, "pick", false});
                else if (r < 0.75 * dens + 0.1) out.push_back({i, {{s, fr}}, "palm_mute", false});
            } else if (feel == "soar") {
                const bool slot = i == 0 || i == 3 || i == 6 || i == 8 || i == 11 || i == 13;
                if (slot && (i == 0 || i == 8 || r < dens + 0.3)) {
                    const int s = int(rng.integers(2, 5));
                    out.push_back({i, {{s, 5 + rng.choice(scale) % 9}}, "pick", i == 0 || i == 8});
                }
            } else {
                const double hit = (i % 4 == 0 ? 0.95 : i % 2 == 0 ? 0.72 : 0.45) * (0.5 + dens * 0.6);
                if (r < hit) {
                    const bool dbl = rng.random() > 0.72;
                    const int deg = rng.choice(scale);
                    if (i == 0) {
                        Step st{i, {{0, root_fret}}, "pick", true};
                        if (dbl) st.frets.push_back({1, root_fret + 2});
                        out.push_back(st);
                    } else if (dbl) {
                        const int s = int(rng.integers(2, 4));
                        out.push_back({i, {{s, 4 + deg % 7}, {s + 1, 4 + deg % 7}}, "pick", i % 4 == 0});
                    } else {
                        const int s = rng.random() > 0.4 ? int(rng.integers(1, 4)) : 0;
                        const int fr = s == 0 ? (root_fret + deg) % 8 : 2 + deg % 9;
                        out.push_back({i, {{s, fr}}, (i % 2 == 1 && s == 0) ? "palm_mute" : "pick", i % 4 == 0});
                    }
                }
            }
        }
        return out;
    }

    std::vector<NoteEv> make(const Song& song, const Params& p, RenderCtx& ctx) const override {
        Rng rng(static_cast<uint64_t>(ctx.seed.value_or(0) * 7919 + 17));
        const auto& tun = tunings().at(p.s("tuning"));
        const auto& scale = RIFF_SCALES.at(p.s("feel"));
        const int bpb = std::max(1, int(song.beats_per_bar));
        std::set<int> keyset;
        try {
            for (int pc : scale_set(song.tonic, song.scale.empty() ? "minor" : song.scale)) keyset.insert(pc);
        } catch (const std::exception&) {
            keyset.clear();
        }
        if (keyset.empty())   // an unknown scale: no snapping
            for (int i = 0; i < 12; ++i) keyset.insert(i);
        auto in_key = [&](int pi) {   // the nearest note of the song's scale
            for (int d : {0, -1, 1, -2, 2})
                if (keyset.count(((pi + d) % 12 + 12) % 12)) return pi + d;
            return pi;
        };
        std::vector<NoteEv> notes;
        std::optional<std::vector<Step>> base;
        int riff_root = 0;
        for (int b = 0; b < song.bars; ++b) {
            const bool have_ch = !song.chords.empty();
            const int root_pc = ((have_ch && p.b("follow") ? song.chords[size_t(b) % song.chords.size()].root : song.tonic) % 12 + 12) % 12;
            const int root_fret = ((root_pc - tun[0]) % 12 + 12) % 12;
            if (!base || rng.random() < p.f("vary")) {
                base = bar(rng, p.s("feel"), scale, root_fret, p.f("density"));
                riff_root = root_fret;
            }
            const int shift = root_fret - riff_root;
            for (const auto& st : *base) {
                if (st.i * 0.25 >= bpb) continue;
                const double t = b * bpb + st.i * 0.25 + (st.i % 2 == 1 ? 0.25 * p.f("swing") : 0.0);
                const double dur = st.art == "palm_mute" ? 0.2 : 0.62;
                auto frets = st.frets;
                std::sort(frets.begin(), frets.end());
                for (size_t k = 0; k < frets.size(); ++k) {
                    const auto [s, fr] = frets[k];
                    const int pitch = in_key(tun[size_t(std::min(5, s))] + std::max(0, fr + shift) + (st.art == "harmonic" ? 12 : 0));
                    const int vel = st.acc ? 118 : (st.art != "palm_mute" ? 88 : 80);
                    notes.push_back({t + double(k) * 0.014 * ctx.bpm / 60.0, dur, std::min(108, pitch), vel});
                }
            }
        }
        return notes;
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(StringALing, make_stringaling)
PMG_PLUGIN_FACTORY(RiffStudio, make_riffstudio)

}  // namespace pmg::dsp
