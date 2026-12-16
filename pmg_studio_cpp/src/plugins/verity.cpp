// VERITY - a workstation ROMpler in the manner of the classic PCM sound modules, with a step arpeggiator shaped by
// time signature, scale and complexity (port of pmg_dsp/plugins/verity.py).
//
// No sample ROM: each "wave" is a small physical or FM model of the instrument a ROM would hold. Two layers ->
// filter with its envelope -> amp envelope -> LFO -> "rom" grit -> chorus, delay, reverb. The arpeggiator
// (patterns::arpeggiate) plays the chords the part HOLDS.
#include "pmg/plugins/kit.h"
#include "pmg/plugins/patterns.h"
#include "pmg/plugins/shared.h"

namespace pmg::dsp {
namespace {

using namespace kit;

const std::vector<std::string> WAVES = {"grand", "epiano", "celesta", "glock", "musicbox", "marimba", "vibes",
                                        "strings", "brass", "flute", "choir", "organ", "nylon", "bass", "saw",
                                        "square", "pad", "sub", "off"};
const std::vector<std::string> ARP_SCALES = {"chord", "song", "major", "minor", "dorian", "pent_major",
                                             "pent_minor", "blues", "harm_minor"};

struct Partial { double r, a, d; };

// sum of decaying sine partials
Vec partials(double f, const Vec& t, const std::vector<Partial>& spec, int sr) {
    Vec x(t.size(), 0.0);
    for (const auto& s : spec) {
        if (f * s.r >= 0.45 * sr) continue;
        for (size_t i = 0; i < t.size(); ++i) x[i] += std::sin(TWO_PI * f * s.r * t[i]) * s.a * std::exp(-t[i] / s.d);
    }
    return x;
}

Vec ramp_to(const Vec& t, double secs) {   // clip(t / secs, 0, 1)
    return map(t, [secs](double v) { return clip(v / secs, 0.0, 1.0); });
}

// One note of a ROM wave -> mono (n,), about unit level. The models carry their own attack and decay.
Vec rom_wave(const std::string& wave, double f, size_t n, int vel, int sr, Rng& rng) {
    const Vec t = tvec(n, sr);
    const double v = vel / 127.0;
    const double key = clip(std::log2(std::max(f, 30.0) / 55.0) / 5.0, 0.0, 1.0);
    if (wave == "grand") {
        const int K = int(std::min(14.0, 0.4 * sr / f));
        Vec x(n, 0.0);
        for (int k = 1; k <= K; ++k) {
            const double fk = k * f * std::sqrt(1 + 3e-4 * k * k * (1 + 4 * key));
            const double amp = std::sin(PI * k * 0.12) / std::pow(double(k), 1.2 - 0.4 * v);
            const double dec = (2.2 - 1.6 * key) / (1 + 0.25 * (k - 1));
            for (size_t i = 0; i < n; ++i) x[i] += std::sin(TWO_PI * fk * t[i] + k) * amp * std::exp(-t[i] / dec);
        }
        const size_t m = std::min(n, size_t(0.01 * sr));
        const Vec nz = rng.uniform_vec(m, -1, 1);
        const Vec fl = linspace(1, 0, m);
        for (size_t i = 0; i < m; ++i) x[i] += nz[i] * fl[i] * 0.15 * v;
        return scaled(x, 0.9);
    }
    if (wave == "epiano") {
        const double dec = 2.4 - 1.4 * key;
        return gen(n, [&](size_t i) {
            const double ph = TWO_PI * f * t[i];
            const double idx = (0.6 + 2.4 * v) * std::exp(-t[i] / 0.3) + 0.25;
            return std::sin(ph + idx * std::sin(ph)) * std::exp(-t[i] / dec) +
                   std::sin(ph * 7.0) * std::exp(-t[i] / 0.09) * 0.18 * v;
        });
    }
    if (wave == "celesta") {   // a soft bell: a struck steel plate over a wooden box
        Vec x = partials(f, t, {{1.0, 1.0, 1.1}, {2.0, 0.28, 0.5}, {3.93, 0.32 * v + 0.1, 0.22}, {6.1, 0.12 * v, 0.1}},
                         sr);
        for (size_t i = 0; i < n; ++i) x[i] += std::sin(TWO_PI * f * 0.5 * t[i]) * 0.12 * std::exp(-t[i] / 0.4);
        return x;
    }
    if (wave == "glock")
        return partials(f * 2.0, t,
                        {{1.0, 1.0, 1.4}, {2.76, 0.45, 0.6}, {5.4, 0.25 * v + 0.05, 0.25}, {8.93, 0.12 * v, 0.12}}, sr);
    if (wave == "musicbox")
        return partials(f * 2.0, t, {{1.0, 1.0, 0.9}, {3.0, 0.2, 0.3}, {5.8, 0.25, 0.12}, {9.2, 0.1, 0.05}}, sr);
    if (wave == "marimba") {
        Vec x = partials(f, t, {{1.0, 1.0, 0.45}, {3.9, 0.3 * v + 0.05, 0.1}, {9.6, 0.1 * v, 0.03}}, sr);
        const Vec nz = rng.uniform_vec(n, -1, 1);
        for (size_t i = 0; i < n; ++i) x[i] += nz[i] * std::exp(-t[i] / 0.004) * 0.2 * v;
        return x;
    }
    if (wave == "vibes") {
        Vec x = partials(f, t, {{1.0, 1.0, 2.6}, {4.0, 0.22, 0.9}, {10.0, 0.06 * v, 0.25}}, sr);
        for (size_t i = 0; i < n; ++i) x[i] *= 1.0 - 0.25 * (0.5 + 0.5 * std::sin(TWO_PI * 5.2 * t[i]));
        return x;
    }
    if (wave == "strings" || wave == "pad") {
        const bool str = wave == "strings";
        const double det = str ? 9.0 : 16.0;
        const Vec vib = map(t, [](double tt) {
            return 1.0 + 0.0035 * std::sin(TWO_PI * 5.4 * tt + 1.0) * clip(tt / 0.4, 0.0, 1.0);
        });
        Vec x(n, 0.0);
        const double cents[4] = {-1.0, -0.3, 0.35, 1.0};
        for (int i = 0; i < 4; ++i) {
            const double k = std::pow(2.0, cents[i] * det / 1200.0);
            axpy(x, osc("saw", scaled(vib, f * k), n, sr, 0.5, rng, i * 0.23));
        }
        x = scaled(x, 1.0 / 2.4);
        x = str ? static_filter(x, 900.0 + 3200.0 * v, 0.1, "lp12", sr)
                : static_filter(x, 700.0 + 1500.0 * v, 0.15, "lp24", sr);
        return times(x, ramp_to(t, str ? 0.09 : 0.3));
    }
    if (wave == "brass") {
        const Vec fr = map(t, [f](double tt) { return f * (1.0 + 0.003 * std::sin(TWO_PI * 5.0 * tt)); });
        const Vec x = osc("saw", fr, n, sr, 0.5, rng, 0.0);
        const Vec cut = map(t, [&](double tt) {
            const double c = f * (1.5 + 7.0 * v * (0.35 + 0.65 * clip(tt / 0.06, 0.0, 1.0) * std::exp(-tt / 0.9))) +
                             300.0;
            return std::min(c, 0.45 * sr);
        });
        return times(tv_filter(x, cut, 0.25, "lp12", sr), ramp_to(t, 0.03));
    }
    if (wave == "flute") {
        Vec inc = map(t, [f](double tt) {
            return f * (1.0 + 0.004 * std::sin(TWO_PI * 5.0 * tt) * clip(tt / 0.3, 0.0, 1.0));
        });
        const Vec ph = scaled(cumsum(inc), TWO_PI / sr);
        const Vec breath = scaled(static_filter(rng.normal_vec(n), std::min(0.4 * sr, f * 3.0), 0.5, "bp", sr),
                                  0.1 + 0.25 * v);
        return gen(n, [&](size_t i) {
            return (std::sin(ph[i]) + 0.25 * std::sin(2 * ph[i]) + 0.08 * std::sin(3 * ph[i]) + breath[i]) *
                   clip(t[i] / 0.06, 0.0, 1.0);
        });
    }
    if (wave == "choir") {
        Vec x(n, 0.0);
        const double cents[3] = {-1.0, 0.0, 1.0};
        for (int i = 0; i < 3; ++i) axpy(x, osc("saw", f * std::pow(2.0, cents[i] * 11.0 / 1200.0), n, sr, 0.5, rng,
                                                i * 0.31));
        x = scaled(x, 0.5);
        const Resp resp = [](double fr) {
            auto pk = [fr](double c, double w) { return 1.0 / std::sqrt(1 + std::pow((fr - c) / w, 2)); };
            return pk(700.0, 110.0) + 0.6 * pk(1150.0, 130.0) + 0.3 * pk(2800.0, 200.0) + 0.03;
        };
        return scaled(times(static_filter(x, resp, sr), ramp_to(t, 0.18)), 1.6);
    }
    if (wave == "organ") {
        const std::pair<double, double> bars[6] = {{0.5, .6}, {1, 1.0}, {1.5, .5}, {2, .6}, {3, .3}, {4, .25}};
        const size_t m = std::min(n, size_t(0.2 * sr));
        return gen(n, [&](size_t i) {
            const double ph = TWO_PI * f * t[i];
            double x = 0.0;
            for (const auto& [r, a] : bars) x += a * std::sin(r * ph);
            if (i < m) x += std::sin(3 * ph) * std::exp(-t[i] / 0.05) * 0.5;
            return x * 0.45;
        });
    }
    if (wave == "nylon") return scaled(karplus(f, n, sr, rng, 0.45 + 0.4 * v, 0.35, 3.0, 0.3), 1.2);
    if (wave == "bass") {
        Vec x = scaled(osc("saw", f, n, sr, 0.5, rng, 0.0), 0.7);
        for (size_t i = 0; i < n; ++i) x[i] += std::sin(TWO_PI * f * t[i]);
        const Vec cut = map(t, [v](double tt) { return 180.0 + (900.0 + 2600.0 * v) * std::exp(-tt / 0.12); });
        return times(tv_filter(x, cut, 0.2, "lp24", sr), map(t, [](double tt) { return std::exp(-tt / 1.4); }));
    }
    if (wave == "saw") return scaled(osc("saw", f, n, sr, 0.5, rng, 0.0), 0.8);
    if (wave == "square") return scaled(osc("square", f, n, sr, 0.5, rng, 0.0), 0.7);
    if (wave == "sub") return map(t, [f](double tt) { return std::sin(TWO_PI * f * tt); });
    return zeros(n);
}

class Verity final : public Instrument {
public:
    Verity() {
        name = "verity";
        label = "Verity";
        style = "PCM workstation ROMpler with step arpeggiator (Purity-type sound module)";
        description = "workstation sound module: 2 layers from 18 modelled ROM waves (pianos, bells, celesta, mallets, "
                      "strings, brass, choir, bass, synth), filter, envelopes, LFO, ROM grit, chorus / delay / reverb, "
                      "and an arpeggiator shaped by time signature, scale and complexity";
        roles = {"comp", "lead", "pad", "bass"};
        std::vector<std::string> rates, sigs;
        for (const auto& [k, _] : RATES) rates.push_back(k);
        for (const auto& [k, _] : SIGS) sigs.push_back(k);
        params = {
            P_enum("a_wave", "grand", WAVES, "WAVE A"),
            P_float("a_level", 0.8, 0, 1, "", "LEVEL"),
            P_int("a_oct", 0, -2, 2, "OCT"),
            P_int("a_semi", 0, -12, 12, "SEMI"),
            P_float("a_fine", 0.0, -50, 50, "ct", "FINE"),
            P_float("a_pan", 0.0, -1, 1, "", "PAN"),
            P_enum("b_wave", "off", WAVES, "WAVE B"),
            P_float("b_level", 0.5, 0, 1, "", "LEVEL"),
            P_int("b_oct", 0, -2, 2, "OCT"),
            P_int("b_semi", 0, -12, 12, "SEMI"),
            P_float("b_fine", 6.0, -50, 50, "ct", "FINE"),
            P_float("b_pan", 0.0, -1, 1, "", "PAN"),
            P_enum("filter", "lp12", {"off", "lp12", "lp24", "hp12", "bp"}, "FILTER"),
            P_float("cutoff", 9000.0, 80, 16000, "Hz", "CUTOFF", true),
            P_float("reso", 0.1, 0, 1, "", "RESO"),
            P_float("f_env", 0.0, -1, 1, "", "F.ENV"),
            P_float("f_decay", 0.4, 0.02, 4, "s", "F.DECAY", true),
            P_float("f_vel", 0.3, 0, 1, "", "F.VEL"),
            P_float("attack", 0.002, 0.001, 2, "s", "A", true),
            P_float("decay", 3.0, 0.02, 8, "s", "D", true),
            P_float("sustain", 1.0, 0, 1, "", "S"),
            P_float("release", 0.35, 0.02, 4, "s", "R", true),
            P_float("lfo_rate", 5.0, 0.1, 15, "Hz", "LFO", true),
            P_float("lfo_pitch", 0.0, 0, 1, "", "L.PITCH"),
            P_float("lfo_amp", 0.0, 0, 1, "", "L.AMP"),
            P_enum("rom", "clean", {"clean", "16bit", "12bit", "8bit"}, "ROM"),
            P_bool("arp", false, "ARP"),
            P_enum("arp_mode", "up", ARP_MODES, "MODE"),
            P_enum("arp_rate", "1/16", rates, "RATE"),
            P_int("arp_octaves", 2, 1, 4, "OCTAVES"),
            P_float("arp_gate", 0.8, 0.1, 1.5, "", "GATE"),
            P_float("arp_swing", 0.0, 0, 1, "", "SWING"),
            P_enum("arp_sig", "4/4", sigs, "TIME SIG"),
            P_enum("arp_scale", "chord", ARP_SCALES, "SCALE",
                   "chord: only the held notes; song: passing notes from the song's scale; or a named scale"),
            P_float("arp_complexity", 0.0, 0, 1, "", "COMPLEX"),
            P_float("arp_accent", 0.5, 0, 1, "", "ACCENT"),
            P_float("chorus", 0.15, 0, 1, "", "CHORUS"),
            P_float("delay", 0.0, 0, 1, "", "DELAY"),
            P_enum("delay_time", "1/8d", {"1/16", "1/8", "1/8d", "1/4", "1/4d"}, "D.TIME"),
            P_float("reverb", 0.18, 0, 1, "", "REVERB"),
            P_float("vel_sens", 0.6, 0, 1, "", "VEL"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Keys: Stage Grand", {}},
            {"Keys: Dyno EP", {{"a_wave", "epiano"}, {"b_wave", "glock"}, {"b_level", 0.12}, {"b_oct", 1},
                               {"chorus", 0.4}, {"cutoff", 7000.0}}},
            {"Arp: Applesta", {{"a_wave", "celesta"}, {"b_wave", "musicbox"}, {"b_level", 0.35}, {"b_oct", 1},
                               {"arp", true}, {"arp_mode", "updown"}, {"arp_rate", "1/16"}, {"arp_octaves", 2},
                               {"arp_gate", 0.9}, {"delay", 0.3}, {"reverb", 0.3}, {"release", 0.6}, {"decay", 1.4},
                               {"sustain", 0.3}, {"chorus", 0.2}}},
            {"Bell: Celesta", {{"a_wave", "celesta"}, {"b_wave", "vibes"}, {"b_level", 0.25}, {"reverb", 0.3},
                               {"release", 0.8}}},
            {"Bell: Glass Chime", {{"a_wave", "glock"}, {"b_wave", "celesta"}, {"b_level", 0.5}, {"b_fine", 9.0},
                                   {"reverb", 0.35}, {"delay", 0.2}, {"release", 1.0}}},
            {"Pluck: Trap Bells", {{"a_wave", "musicbox"}, {"b_wave", "glock"}, {"b_level", 0.5}, {"b_oct", -1},
                                   {"rom", "12bit"}, {"decay", 0.9}, {"sustain", 0.0}, {"release", 0.5},
                                   {"reverb", 0.25}, {"delay", 0.18}, {"delay_time", "1/8"}}},
            {"Mallet: Marimba Night", {{"a_wave", "marimba"}, {"b_wave", "vibes"}, {"b_level", 0.3},
                                       {"reverb", 0.22}}},
            {"Strings: Slow Section", {{"a_wave", "strings"}, {"b_wave", "strings"}, {"b_oct", 1}, {"b_level", 0.4},
                                       {"attack", 0.25}, {"release", 0.9}, {"chorus", 0.4}, {"reverb", 0.35},
                                       {"cutoff", 6000.0}}},
            {"Brass: Stab Section", {{"a_wave", "brass"}, {"b_wave", "brass"}, {"b_semi", 7}, {"b_level", 0.35},
                                     {"release", 0.12}, {"reverb", 0.15}, {"decay", 0.6}, {"sustain", 0.6}}},
            {"Pad: Warm ROM", {{"a_wave", "pad"}, {"b_wave", "choir"}, {"b_level", 0.5}, {"attack", 0.5},
                               {"release", 1.5}, {"cutoff", 3500.0}, {"rom", "16bit"}, {"chorus", 0.5},
                               {"reverb", 0.4}}},
            {"Choir: Aah Pad", {{"a_wave", "choir"}, {"b_wave", "strings"}, {"b_level", 0.25}, {"attack", 0.3},
                                {"release", 1.2}, {"reverb", 0.45}, {"chorus", 0.3}}},
            {"Flute: Breathy", {{"a_wave", "flute"}, {"release", 0.2}, {"reverb", 0.3}, {"lfo_pitch", 0.1}}},
            {"Organ: Perc", {{"a_wave", "organ"}, {"release", 0.06}, {"chorus", 0.35}, {"reverb", 0.12}}},
            {"Bass: Finger ROM", {{"a_wave", "bass"}, {"b_wave", "sub"}, {"b_level", 0.5}, {"release", 0.1},
                                  {"reverb", 0.0}, {"chorus", 0.0}, {"cutoff", 4000.0}, {"a_oct", -1},
                                  {"b_oct", -1}}},
            {"Lead: Square Hook", {{"a_wave", "square"}, {"b_wave", "saw"}, {"b_level", 0.4}, {"cutoff", 3200.0},
                                   {"f_env", 0.4}, {"lfo_pitch", 0.15}, {"delay", 0.25}, {"release", 0.15},
                                   {"rom", "12bit"}}},
            {"Arp: 6/8 Lullaby", {{"a_wave", "musicbox"}, {"b_wave", "celesta"}, {"b_level", 0.5}, {"arp", true},
                                  {"arp_mode", "thumb"}, {"arp_rate", "1/8"}, {"arp_sig", "6/8"},
                                  {"arp_octaves", 2}, {"reverb", 0.35}, {"decay", 1.2}, {"sustain", 0.2}}},
            {"Arp: 7/8 Machine", {{"a_wave", "square"}, {"b_wave", "marimba"}, {"b_level", 0.6}, {"arp", true},
                                  {"arp_mode", "converge"}, {"arp_rate", "1/16"}, {"arp_sig", "7/8"},
                                  {"arp_complexity", 0.45}, {"arp_scale", "song"}, {"cutoff", 2800.0},
                                  {"f_env", 0.5}, {"f_decay", 0.15}, {"decay", 0.3}, {"sustain", 0.0},
                                  {"delay", 0.25}, {"rom", "12bit"}}},
            {"Arp: Complex Harp", {{"a_wave", "nylon"}, {"b_wave", "celesta"}, {"b_level", 0.3}, {"b_oct", 1},
                                   {"arp", true}, {"arp_mode", "updown"}, {"arp_rate", "1/16t"}, {"arp_octaves", 3},
                                   {"arp_complexity", 0.7}, {"arp_scale", "song"}, {"arp_swing", 0.0},
                                   {"reverb", 0.4}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release") + 0.05; }

    // The held chords of a part (beats) -> the arpeggiator's notes (beats).
    std::vector<NoteEv> arp_notes(const std::vector<NoteEv>& notes, const Params& p, const RenderCtx& ctx) const {
        std::optional<std::vector<int>> pcs;
        if (p.s("arp_scale") != "chord") {
            const std::string sc = p.s("arp_scale") == "song" ? ctx.scale_name() : p.s("arp_scale");
            auto it = SCALES.find(sc);
            const auto& steps = it != SCALES.end() ? it->second : SCALES.at("major");
            std::vector<int> v;
            for (int i : steps) v.push_back(((ctx.tonic + i) % 12 + 12) % 12);
            pcs = v;
        }
        const int64_t seed = ctx.seed.value_or(0);
        std::vector<NoteEv> out;
        for (const auto& ev : chord_events(notes)) {
            ArpOptions o;
            o.mode = p.s("arp_mode");
            o.rate = p.s("arp_rate");
            o.octaves = p.i("arp_octaves");
            o.gate = p.f("arp_gate");
            o.swing = p.f("arp_swing");
            o.sig = p.s("arp_sig");
            o.scale_pcs = pcs;
            o.complexity = p.f("arp_complexity");
            o.accent = p.f("arp_accent");
            o.vel = ev.vel;
            o.retrig = true;
            o.lo = 36;
            o.hi = 100;
            o.seed = (seed * 131 + int64_t(ev.start * 16)) & 0x7FFFFFFF;
            o.end = ev.start + ev.dur;
            auto part = arpeggiate({HeldChord{ev.start, ev.dur, ev.pitches}}, o);
            out.insert(out.end(), part.begin(), part.end());
        }
        return out;
    }

    Stereo render_notes(const std::vector<NoteEv>& notes, const Params& params, RenderCtx& ctx,
                        std::optional<size_t> n = std::nullopt) const override {
        const Params p = validate(params, nullptr, true, false);
        if (!p.b("arp")) return Instrument::render_notes(notes, p, ctx, n);
        const auto clean = clean_notes(notes);
        if (!n) {
            double end = 0.0;
            for (const auto& e : clean) end = std::max(end, (e.t + e.d) * ctx.spb());
            end += release_s(p) + 0.5;
            n = size_t(std::min(MAX_RENDER_S, end) * ctx.sr);
        }
        auto arp = arp_notes(clean, p, ctx);
        if (arp.size() > 20000) arp.resize(20000);
        return Instrument::render_notes(arp, p, ctx, n);
    }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t((p.f("release") + 0.05) * sr);
        const Vec t = tvec(n, sr);
        Stereo out(n);
        for (const char* L : {"a", "b"}) {
            const std::string pre = L;
            const std::string w = p.s(pre + "_wave");
            if (w == "off" || p.f(pre + "_level") <= 0) continue;
            const double m = pitch + 12 * p.i(pre + "_oct") + p.i(pre + "_semi") + p.f(pre + "_fine") / 100.0;
            const double f = midi_hz(m);
            if (f > 0.4 * sr || f < 12.0) continue;
            Vec x = rom_wave(w, f, n, vel, sr, ctx.rng);
            if (p.f("lfo_pitch") > 0) {
                const double k = 0.0009 * p.f("lfo_pitch") * sr, rate = p.f("lfo_rate");
                x = frac_read(x, map(t, [&](double tt) { return (1.0 + std::sin(TWO_PI * rate * tt)) * k; }));
            }
            out += pan(scaled(x, p.f(pre + "_level")), p.f(pre + "_pan"));
        }
        const double v = vel / 127.0;
        if (p.s("filter") != "off") {
            const double cutoff = p.f("cutoff"), fe = p.f("f_env"), fd = p.f("f_decay"), fv = p.f("f_vel");
            const Vec cut = map(t, [&](double tt) {
                const double c = cutoff * std::pow(2.0, fe * 4.0 * std::exp(-tt / fd) - 2.0 * fv * (1.0 - v));
                return clip(c, 40.0, 0.45 * sr);
            });
            out = tv_filter(out, cut, p.f("reso"), p.s("filter"), sr);
        }
        Vec env = adsr(n, n_on, p.f("attack"), p.f("decay"), p.f("sustain"), p.f("release"), sr);
        if (p.f("lfo_amp") > 0) {
            const double la = p.f("lfo_amp"), rate = p.f("lfo_rate");
            for (size_t i = 0; i < n; ++i) env[i] *= 1.0 - 0.5 * la * (1.0 + std::sin(TWO_PI * rate * t[i]));
        }
        const double g = vel_gain(vel, p.f("vel_sens")) * p.f("volume") * 0.4;
        mul(out, scaled(env, g));
        return out;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        if (p.s("rom") != "clean" && !x.empty()) {
            const std::string r = p.s("rom");
            const double bits = r == "16bit" ? 14.0 : (r == "12bit" ? 11.0 : 7.5);
            const int hold = r == "16bit" ? 1 : (r == "12bit" ? 2 : 3);
            const double pk = std::max(maxabs(x.l), maxabs(x.r)) + 1e-9;
            x = scaled(crush(scaled(x, 1.0 / pk), bits, hold), pk);
            x = eq(x, {Band{"lp", 0.42 * sr / hold, 3}}, sr);
        }
        x = chorus(x, 0.6, 3.0, 12.0, p.f("chorus") * 0.7, sr);
        x = delay(x, DIVISIONS.at(p.s("delay_time")) * ctx.spb(), 0.35, p.f("delay") * 0.5, true, sr, 0.35);
        return reverb(x, 0.55, p.f("reverb") * 0.55, 0.45, sr);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Verity, make_verity)

}  // namespace pmg::dsp
