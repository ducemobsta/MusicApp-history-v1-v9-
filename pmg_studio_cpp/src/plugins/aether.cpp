// AETHER - dual-layer hybrid synth, hosted (port of pmg_dsp/plugins/aether.py and pmg_dsp/vendor/aether).
//
// Layers A and B: a wavetable / spectral / formant / vocal / grain-cloud oscillator each with unison, a 13-type
// filter, amp and filter envelopes; four LFOs routed to cutoff, shape, table position, balance, pitch or level;
// add / multiply / ring / filter-FM mixing; chorus, tempo delay, FDN reverb with shimmer and drive.
// 34 factory patches.
#include "pmg/plugins/hosted.h"
#include "pmg/plugins/kit.h"

#include <queue>

namespace pmg::dsp {
namespace {
#include "data/aether_factory.inc"

using namespace hosted;
using K = VParam::Kind;

const std::vector<std::string> WAVEFORMS = {
    "sawtooth", "square", "pulse", "triangle", "sine", "noise", "sync saw", "digital", "digital 2", "fm 1", "fm 2",
    "fm 3", "fold 1", "fold 2", "metal", "glass", "bell", "string", "brass", "choir", "vocal 1", "vocal 2", "organ",
    "bass", "reso 1", "reso 2", "nasty 1", "nasty 2", "harm sweep", "spike", "super saw", "grain cloud", "spectral",
    "formant"};
const std::vector<std::string> FILTER_TYPES = {"lp 24dB", "lp 18dB", "lp 12dB", "lp 6dB", "hp 24dB", "hp 12dB", "bp 12dB",
                                               "bp 24dB", "notch", "peak", "formant", "dual jp", "ladder"};
const std::vector<std::string> LFO_SHAPES = {"sine", "triangle", "saw", "square", "s&h", "smooth random"};
const std::vector<std::string> FX_TYPES = {"off", "chorus", "ensemble", "phaser", "flanger"};
const std::vector<std::string> DELAY_TYPES = {"stereo", "ping pong", "dual", "tape", "granular"};
const std::vector<std::string> REVERB_TYPES = {"hall", "plate", "room", "shimmer", "cathedral"};
const std::vector<std::string> DELAY_TIMES = {"1/64", "1/32", "1/16", "1/16T", "1/8", "1/8D", "1/8T", "1/4", "1/4D", "1/2"};
const std::vector<std::string> LFO_TARGETS = {"none", "a.cutoff", "b.cutoff", "a.pw", "b.pw", "a.wt_pos", "b.wt_pos",
                                              "a.fine", "b.fine", "mix.balance", "a.vol", "b.vol", "pitch"};
// the engine's controls that its sound does not read (yet): left off the plugin
const std::set<std::string> UNUSED = {"unison.spread", "a.fm_ratio", "a.fm_amt", "a.sym", "b.fm_ratio", "b.fm_amt",
                                      "b.sym", "lfo1.fade", "lfo2.fade", "lfo3.fade", "lfo4.fade", "drive.tone",
                                      "reverb.type"};

VParam F(const std::string& k, double d, double lo, double hi, const std::string& label) {
    return {k, K::Float, Value(d), lo, hi, {}, label, ""};
}
VParam I(const std::string& k, int d, double lo, double hi, const std::string& label) {
    return {k, K::Int, Value(d), lo, hi, {}, label, ""};
}
VParam B(const std::string& k, bool d, const std::string& label) { return {k, K::Bool, Value(d), 0, 1, {}, label, ""}; }
VParam E(const std::string& k, const std::string& d, const std::vector<std::string>& ch, const std::string& label) {
    return {k, K::Enum, Value(d), 0, 1, ch, label, ""};
}

std::vector<VParam> aether_params() {
    std::vector<VParam> v = {F("master.vol", 0.7, 0, 1, "Volume"), F("master.bpm", 120.0, 40, 240, "BPM"),
                             I("master.voices", 16, 1, 32, "Voices"), I("pitch.pb_range", 2, 0, 24, "PB Range"),
                             F("pitch.vib_dpt", 0.0, 0, 1, "Vibrato"), F("pitch.vib_spd", 0.4, 0, 1, "Vib Speed"),
                             F("glide.time", 0.0, 0, 1, "Glide"), I("unison.voices", 1, 1, 8, "Unison"),
                             F("unison.detune", 0.2, 0, 1, "Detune"), F("unison.spread", 0.5, 0, 1, "Spread"),
                             F("unison.age", 0.0, 0, 1, "Age")};
    for (const std::string x : {"a", "b"}) {
        const std::vector<VParam> L = {
            B(x + ".on", true, "On"), E(x + ".wave", "sawtooth", WAVEFORMS, "Wave"), F(x + ".vol", 0.7, 0, 1, "Level"),
            F(x + ".pan", 0.0, -1, 1, "Pan"), I(x + ".semi", 0, -24, 24, "Semi"), F(x + ".fine", 0.0, -1, 1, "Fine"),
            F(x + ".pw", 0.5, 0, 1, "Shape/PW"), F(x + ".wt_pos", 0.0, 0, 1, "WT Pos"),
            F(x + ".fm_ratio", 1.0, 0.25, 8, "FM Ratio"), F(x + ".fm_amt", 0.0, 0, 1, "FM Amt"),
            F(x + ".grain", 0.0, 0, 1, "Grain"), F(x + ".sym", 0.0, -1, 1, "Symmetry"),
            B(x + ".filt_on", true, "Filt On"), E(x + ".filt_type", "lp 24dB", FILTER_TYPES, "Type"),
            F(x + ".cutoff", 0.7, 0, 1, "Cutoff"), F(x + ".reso", 0.15, 0, 1, "Reso"),
            F(x + ".filt_drive", 0.0, 0, 1, "Drive"), F(x + ".keytrk", 0.3, 0, 1, "Key Track"),
            F(x + ".env_amt", 0.4, -1, 1, "Env Amt"), F(x + ".a", 0.05, 0, 1, "Attack"), F(x + ".d", 0.4, 0, 1, "Decay"),
            F(x + ".s", 0.7, 0, 1, "Sustain"), F(x + ".r", 0.4, 0, 1, "Release"),
            F(x + ".filt_a", 0.1, 0, 1, "F-Attack"), F(x + ".filt_d", 0.4, 0, 1, "F-Decay"),
            F(x + ".filt_s", 0.5, 0, 1, "F-Sustain"), F(x + ".filt_r", 0.4, 0, 1, "F-Release"),
            F(x + ".vel_amp", 0.6, 0, 1, "Vel Amp"), F(x + ".vel_filt", 0.3, 0, 1, "Vel Filt")};
        v.insert(v.end(), L.begin(), L.end());
    }
    v.push_back(F("mix.balance", 0.0, -1, 1, "A/B Balance"));
    v.push_back(E("mix.mode", "add", {"add", "mul", "ring", "filterfm"}, "Mix Mode"));
    v.push_back(F("mix.width", 0.6, 0, 1, "Stereo Width"));
    for (int i = 1; i <= 4; ++i) {
        const std::string g = "lfo" + std::to_string(i);
        v.push_back(E(g + ".shape", "sine", LFO_SHAPES, "Shape"));
        v.push_back(F(g + ".rate", 0.3, 0, 1, "Rate"));
        v.push_back(B(g + ".sync", false, "Sync"));
        v.push_back(F(g + ".depth", 0.5, 0, 1, "Depth"));
        v.push_back(F(g + ".fade", 0.0, 0, 1, "Fade In"));
        v.push_back(E(g + ".target", "none", LFO_TARGETS, "Target"));
    }
    const std::vector<VParam> fx = {
        E("fx1.type", "chorus", FX_TYPES, "FX1"), F("fx1.rate", 0.3, 0, 1, "Rate"), F("fx1.depth", 0.4, 0, 1, "Depth"),
        F("fx1.mix", 0.3, 0, 1, "Mix"), E("fx2.type", "off", FX_TYPES, "FX2"), F("fx2.rate", 0.25, 0, 1, "Rate"),
        F("fx2.depth", 0.35, 0, 1, "Depth"), F("fx2.mix", 0.25, 0, 1, "Mix"), B("delay.on", false, "Delay"),
        E("delay.type", "stereo", DELAY_TYPES, "Type"), E("delay.time", "1/8D", DELAY_TIMES, "Time"),
        F("delay.fbk", 0.35, 0, 0.95, "Feedback"), F("delay.mix", 0.25, 0, 1, "Mix"), F("delay.tone", 0.6, 0, 1, "Tone"),
        B("reverb.on", true, "Reverb"), E("reverb.type", "hall", REVERB_TYPES, "Type"),
        F("reverb.size", 0.65, 0, 1, "Size"), F("reverb.decay", 0.6, 0, 1, "Decay"), F("reverb.mix", 0.3, 0, 1, "Mix"),
        F("reverb.pre", 0.1, 0, 1, "Pre-Delay"), F("reverb.damp", 0.4, 0, 1, "Damping"),
        F("reverb.shimmer", 0.0, 0, 1, "Shimmer"), B("drive.on", false, "Drive"), F("drive.amt", 0.3, 0, 1, "Amount"),
        F("drive.tone", 0.5, 0, 1, "Tone"), F("drive.mix", 0.5, 0, 1, "Mix")};
    v.insert(v.end(), fx.begin(), fx.end());
    return v;
}

double time_from_norm(double n, double min_t = 0.003, double max_t = 8.0) {
    return min_t * std::pow(max_t / min_t, clip(n, 0.0, 1.0));
}
double cutoff_hz(double n) { return 20.0 * std::pow(1000.0, clip(n, 0.0, 1.0)); }
double lfo_hz(double n) { return 0.05 * std::pow(500.0, clip(n, 0.0, 1.0)); }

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

const Bank& bank() {
    static const Bank B = [] {
        std::vector<std::pair<std::string, Family>> f;
        auto add = [&f](const std::string& n, int frames, std::function<Spectrum(double)> fn) { f.push_back({n, {frames, std::move(fn)}}); };
        add("sawtooth", 1, [](double) { return spec(amp_of([](double k) { return 1.0 / k; })); });
        add("square", 1, [](double) { return spec(amp_of([](double k) { return odd(k) ? 1.0 / k : 0.0; })); });
        add("triangle", 1, [](double) {
            std::vector<double> th(WT_NH + 1);
            for (int k = 0; k <= WT_NH; ++k) th[size_t(k)] = -PI / 2 + PI * double(k >= 1 ? ((k - 1) / 2) % 2 : 1);
            return spec(amp_of([](double k) { return odd(k) ? 1.0 / (k * k) : 0.0; }), th);
        });
        add("sine", 1, [](double) { return spec(amp_of([](double k) { return k == 1.0 ? 1.0 : 0.0; })); });
        add("sync saw", 8, [](double m) { return cyc([m](double x) { return wt_saw(x * (1 + 7 * m)); }); });
        add("digital", 8, [](double m) { const double L = 2 + 30 * m; return cyc([L](double x) { return std::nearbyint(wt_saw(x) * L) / L; }); });
        add("digital 2", 8, [](double m) { const double L = 2 + 14 * m; return cyc([L](double x) { return std::nearbyint(wt_tri(x) * L) / L; }); });
        add("super saw", 8, [](double m) {
            auto a = amp_of([](double k) { return 1.0 / k; });
            for (double d : {0.3, 0.6, 1.1, 1.7}) {
                const auto b = amp_of([d](double k) { return std::cos(d * k * 0.15) / k; });
                for (size_t k = 0; k < a.size(); ++k) a[k] += 0.35 * b[k];
            }
            for (auto& v : a) v *= 0.5 + 0.5 * m;
            return spec(a);
        });
        add("fm 1", 8, [](double m) { return cyc([m](double x) { return std::sin(TWO_PI * x + 6 * m * std::sin(TWO_PI * x)); }); });
        add("fm 2", 8, [](double m) { return cyc([m](double x) { return std::sin(TWO_PI * x + 8 * m * std::sin(TWO_PI * 2 * x)); }); });
        add("fm 3", 8, [](double m) { return cyc([m](double x) { return std::sin(TWO_PI * x + 5 * m * std::sin(TWO_PI * 3.1 * x)); }); });
        add("fold 1", 8, [](double m) { return cyc([m](double x) { return wt_fold(std::sin(TWO_PI * x) * (1 + 5 * m)); }); });
        add("fold 2", 8, [](double m) { return cyc([m](double x) { return wt_fold(wt_saw(x) * (1 + 4 * m)); }); });
        add("metal", 8, [](double m) {
            return spec(amp_of([m](double k) { const double s = std::sin(k * (0.4 + 2.5 * m)); return odd(k) ? std::pow(k, -0.55) * (1 + 3 * s * s) : 0.0; }));
        });
        add("glass", 8, [](double m) {
            return spec(amp_of([m](double k) { return (std::fmod(k, 3.0) == 1.0 ? 1.0 / k : 0.0) * (1 + 2.5 * m * (std::fmod(k, 2.0) == 0.0 ? 1.0 : 0.0)); }));
        });
        add("bell", 8, [](double m) {
            std::vector<double> a(WT_NH + 1, 0.0);
            const int idx[8] = {1, 2, 3, 5, 7, 11, 13, 17};
            const double w[8] = {1, .55, .4, .45, .28, .22, .18, .12};
            for (int i = 0; i < 8; ++i) a[size_t(idx[i])] = w[i] * (0.35 + 0.65 * m);
            a[1] = 1;
            return spec(a);
        });
        add("string", 8, [](double m) { return spec(amp_of([m](double k) { return std::pow(k, -1.15) * (1 + 0.7 * std::cos(TWO_PI * k * (0.04 + 0.4 * m))); })); });
        add("brass", 8, [](double m) { return spec(amp_of([m](double k) { return (1 / k) * (1 + 4.5 * gauss(k, 3.5 + 5 * m, 2.2)) / (1 + std::pow(k / 22, 3)); })); });
        add("organ", 8, [](double m) {
            static const std::map<int, double> w = {{2, .75}, {3, .55}, {4, .45}, {6, .35}, {8, .25}, {12, .15}};
            return spec(amp_of([m](double k) { auto it = w.find(int(k)); return (k == 1.0 ? 1.0 : 0.0) + m * (it == w.end() ? 0.0 : it->second); }));
        });
        add("vocal 1", 8, vowel_family("aeiou"));
        add("vocal 2", 8, vowel_family("uoaie"));
        add("choir", 8, [](double m) { return 0.5 * (vowel_family("aeiou")(m) + vowel_family("uoaie")(1 - m)); });
        add("bass", 8, [](double m) { return spec(amp_of([m](double k) { const double r = k / (2 + 9 * m); return 1 / k / (1 + r * r); })); });
        add("reso 1", 8, [](double m) {
            const double c = 2 + 38 * m;
            return spec(amp_of([c](double k) { return (1 / k) * (1 + 11 * gauss(k, c, 1.3)) / (1 + std::pow(k / (c * 2.4), 4)); }));
        });
        add("reso 2", 8, [](double m) {
            const double c = 2 + 22 * m;
            return spec(amp_of([c](double k) { return (1 / k) * (1 + 7 * gauss(k, c, 1.2) + 5 * gauss(k, c * 2.6, 1.4)) / (1 + std::pow(k / (c * 5), 4)); }));
        });
        add("nasty 1", 8, [](double m) { return cyc([m](double x) { return wt_fold(wt_saw(x) * (1 + 5 * m)); }); });
        add("nasty 2", 8, [](double m) {
            return cyc([m](double x) { const double s = std::sin(TWO_PI * x); return 0.65 * wt_fold(wt_tri(x) * (1 + 5.5 * m)) + 0.35 * (s > 0 ? 1.0 : s < 0 ? -1.0 : 0.0); });
        });
        add("harm sweep", 8, [](double m) { return spec(amp_of([m](double k) { return gauss(k, 1 + 16 * m, 1.6); })); });
        add("spike", 8, [](double m) { return cyc([m](double x) { const double z = (x - 0.5) / (0.012 + 0.22 * (1 - m)); return std::exp(-z * z); }); });
        add("spectral", 8, [](double m) { return spec(amp_of([m](double k) { return std::pow(k, -(0.4 + 0.9 * m)) * (1 + 0.6 * std::sin(0.7 * k * m)); })); });
        add("formant", 8, [](double m) {
            const double c = 3 + 25 * m;
            return spec(amp_of([c](double k) { const double r = k / 40; return (1 / k) * (0.3 + 8 * gauss(k, c, 2.0)) / (1 + r * r); }));
        });
        return Bank(std::move(f), 0.38, "sawtooth");
    }();
    return B;
}

// ============================================================================ filters
Sos design_sos(const std::string& ftype, double fc, double res, double sr) {
    fc = std::min(std::max(fc, 18.0), 0.45 * sr);
    const double w = TWO_PI * fc / sr;
    auto w_of = [&](double mult) { return TWO_PI * std::min(std::max(fc * mult, 18.0), 0.47 * sr) / sr; };
    if (ftype == "lp 24dB") return {bq("lp", w, 0.5412), bq("lp", w, qr(res, 1.3065, 16.0))};
    if (ftype == "lp 18dB") return {pole("lp", w), bq("lp", w, qr(res, 0.9, 14.0))};
    if (ftype == "lp 12dB") return {bq("lp", w, qr(res, 0.707, 14.0))};
    if (ftype == "lp 6dB") return {pole("lp", w)};
    if (ftype == "hp 24dB") return {bq("hp", w, 0.5412), bq("hp", w, qr(res, 1.3065, 16.0))};
    if (ftype == "hp 12dB") return {bq("hp", w, qr(res, 0.707, 14.0))};
    if (ftype == "bp 12dB") return {bq("bp", w, qr(res, 0.6, 18.0))};
    if (ftype == "bp 24dB") { const double q = qr(res, 0.9, 14.0); return {bq("bp", w, q), bq("bp", w, q)}; }
    if (ftype == "notch") return {bq("notch", w, qr(res, 0.7, 12.0))};
    if (ftype == "peak") return {peak(w, 1.3, res * 18.0)};
    if (ftype == "formant") return {bq("bp", w, 4 + res * 7), bq("bp", w_of(1.85), 4 + res * 7)};
    if (ftype == "dual jp") return {bq("lp", w, qr(res, 0.8, 10.0)), bq("bp", w_of(1.4), qr(res, 1.5, 12.0))};
    if (ftype == "ladder") { const double q = qr(res, 0.5, 12.0); return {bq("lp", w, q * 0.7), bq("lp", w, q)}; }
    return {bq("lp", w, qr(res, 0.707, 12.0))};
}

// ============================================================================ the patch as typed fields
struct LayerP {
    bool on, filt_on;
    std::string wave, filt_type;
    double vol, pan, fine, pw, wt_pos, grain, cutoff, reso, filt_drive, keytrk, env_amt;
    int semi;
    double a, d, s, r, fa, fd, fs, fr, vel_amp, vel_filt;
};
struct LfoP { std::string shape, target; double rate, depth; bool sync; };
struct AP {
    double vol, vib_dpt, vib_spd, glide, detune, age, balance, width;
    int voices, unison;
    std::string mix_mode;
    LayerP L[2];
    LfoP lfo[4];
    struct { std::string type; double rate, depth, mix; } fx[2];
    bool delay_on, reverb_on, drive_on;
    std::string delay_type, delay_time;
    double delay_fbk, delay_mix, delay_tone, rv_size, rv_decay, rv_mix, rv_pre, rv_damp, rv_shimmer, drive_amt, drive_mix;

    explicit AP(const Patch& patch) {
        const PatchView p{patch};
        vol = p.f("master.vol"); voices = p.i("master.voices");
        vib_dpt = p.f("pitch.vib_dpt"); vib_spd = p.f("pitch.vib_spd"); glide = p.f("glide.time");
        unison = std::min(7, std::max(1, p.i("unison.voices")));   // the original's unison tables stop at 7
        detune = p.f("unison.detune"); age = p.f("unison.age");
        for (int li = 0; li < 2; ++li) {
            const std::string x = li == 0 ? "a." : "b.";
            LayerP& l = L[li];
            l.on = p.b(x + "on"); l.wave = p.s(x + "wave"); l.vol = p.f(x + "vol"); l.pan = p.f(x + "pan");
            l.semi = p.i(x + "semi"); l.fine = p.f(x + "fine"); l.pw = p.f(x + "pw"); l.wt_pos = p.f(x + "wt_pos");
            l.grain = p.f(x + "grain"); l.filt_on = p.b(x + "filt_on"); l.filt_type = p.s(x + "filt_type");
            l.cutoff = p.f(x + "cutoff"); l.reso = p.f(x + "reso"); l.filt_drive = p.f(x + "filt_drive");
            l.keytrk = p.f(x + "keytrk"); l.env_amt = p.f(x + "env_amt");
            l.a = p.f(x + "a"); l.d = p.f(x + "d"); l.s = p.f(x + "s"); l.r = p.f(x + "r");
            l.fa = p.f(x + "filt_a"); l.fd = p.f(x + "filt_d"); l.fs = p.f(x + "filt_s"); l.fr = p.f(x + "filt_r");
            l.vel_amp = p.f(x + "vel_amp"); l.vel_filt = p.f(x + "vel_filt");
        }
        balance = p.f("mix.balance"); mix_mode = p.s("mix.mode"); width = p.f("mix.width");
        for (int i = 0; i < 4; ++i) {
            const std::string g = "lfo" + std::to_string(i + 1) + ".";
            lfo[i] = {p.s(g + "shape"), p.s(g + "target"), p.f(g + "rate"), p.f(g + "depth"), p.b(g + "sync")};
        }
        for (int i = 0; i < 2; ++i) {
            const std::string g = "fx" + std::to_string(i + 1) + ".";
            fx[i] = {p.s(g + "type"), p.f(g + "rate"), p.f(g + "depth"), p.f(g + "mix")};
        }
        delay_on = p.b("delay.on"); delay_type = p.s("delay.type"); delay_time = p.s("delay.time");
        delay_fbk = p.f("delay.fbk"); delay_mix = p.f("delay.mix"); delay_tone = p.f("delay.tone");
        reverb_on = p.b("reverb.on"); rv_size = p.f("reverb.size"); rv_decay = p.f("reverb.decay");
        rv_mix = p.f("reverb.mix"); rv_pre = p.f("reverb.pre"); rv_damp = p.f("reverb.damp");
        rv_shimmer = p.f("reverb.shimmer");
        drive_on = p.b("drive.on"); drive_amt = p.f("drive.amt"); drive_mix = p.f("drive.mix");
    }
};

constexpr int MAX_UNI = 7;

struct Ctx {
    double sr, bpm = 120.0, vib = 0.0;   // no pitch wheel offline
    Rng* rng;
};

struct Layer {
    ADSR amp{4e-4, 8e-4, 5.0, 7.0}, filt{4e-4, 8e-4, 5.0, 7.0};
    std::vector<std::array<double, 2>> zi;
    double prev_amp = 0.0;
};

class Voice {
public:
    bool active = false, gate = false;
    int note = 60;
    double vel = 1.0, pitch = 60.0, target = 60.0;
    long start_order = 0;

    Voice(int idx, Rng& rng) {
        for (auto& row : uni_phase)
            for (auto& v : row) v = rng.random();
        pos = std::fmod(idx * 0.618034, 1.0) * 2.0 - 1.0;
    }

    void note_on(int n, double v, const AP& P, Rng& rng, std::optional<double> glide_from) {
        active = gate = true;
        note = n;
        vel = v;
        target = double(n);
        pitch = (glide_from && time_from_norm(P.glide) > 0.004) ? *glide_from : double(n);
        for (auto* l : {&L[0], &L[1]}) {
            l->amp.trigger();
            l->filt.trigger();
        }
        for (auto& row : drift)
            for (auto& d : row) d = rng.uniform(-8.0, 8.0);
        lfo_ph = {0, 0, 0, 0};
        for (auto& l : L) {
            l.zi.clear();
            l.prev_amp = 0.0;
        }
    }
    void release() {
        gate = false;
        for (auto& l : L) {
            l.amp.release();
            l.filt.release();
        }
    }

    void render(double* outl, double* outr, int n, const AP& P, Ctx& ctx) {
        const double sr = ctx.sr;
        double ea[2], ef[2];
        for (int li = 0; li < 2; ++li) {
            const LayerP& lp = P.L[li];
            ea[li] = L[li].amp.advance(n, sr, time_from_norm(lp.a), time_from_norm(lp.d), lp.s, time_from_norm(lp.r));
            ef[li] = L[li].filt.advance(n, sr, time_from_norm(lp.fa), time_from_norm(lp.fd), lp.fs, time_from_norm(lp.fr));
        }
        if (L[0].amp.stage == ADSR::IDLE && L[1].amp.stage == ADSR::IDLE && ea[0] < 1e-4 && ea[1] < 1e-4) {
            active = false;
            return;
        }
        double lfo[4];
        for (int i = 0; i < 4; ++i) {   // LFOs (control rate)
            const LfoP& l = P.lfo[i];
            double rate = lfo_hz(l.rate);
            if (l.sync) rate = ctx.bpm / 60.0 / (0.25 * std::pow(2.0, l.rate * 4));
            double ph = lfo_ph[i] + rate * n / sr;
            if (ph >= 1.0) {
                ph = std::fmod(ph, 1.0);
                sh[i] = ctx.rng->uniform(-1.0, 1.0);
            }
            lfo_ph[i] = ph;
            lfo[i] = lfo_value(l.shape, ph, sh[i]) * l.depth;
        }
        const double gt = time_from_norm(P.glide, 0.001, 3.0);
        if (gt > 0.004) pitch += (target - pitch) * (1.0 - std::exp(-4.0 * n / (gt * sr)));
        else pitch = target;
        const double base = pitch + ctx.vib;
        const int U = P.unison;
        const double det = std::pow(P.detune, 1.3) * 45.0;
        if (int(xa.size()) < n) { xa.resize(size_t(n)); xb.resize(size_t(n)); }
        const bool la = render_layer(0, xa.data(), n, P, ctx, ea[0], ef[0], lfo, base, U, det);
        const bool lb = render_layer(1, xb.data(), n, P, ctx, ea[1], ef[1], lfo, base, U, det);
        if (!la) std::fill(xa.begin(), xa.begin() + n, 0.0);
        if (!lb) std::fill(xb.begin(), xb.begin() + n, 0.0);
        double bal = P.balance;
        for (int i = 0; i < 4; ++i)
            if (P.lfo[i].target == "mix.balance") bal = clip(bal + lfo[i] * 0.5, -1.0, 1.0);
        const double ga = std::cos((bal + 1) * PI / 4), gb = std::sin((bal + 1) * PI / 4);
        const int mode = P.mix_mode == "mul" ? 1 : P.mix_mode == "ring" ? 2 : P.mix_mode == "filterfm" ? 3 : 0;
        const double p = 0.5 * (P.L[0].pan + P.L[1].pan), ang = (p + 1.0) * PI / 4.0;
        const double cl = std::cos(ang), cr = std::sin(ang), sw = pos * P.width;
        for (int i = 0; i < n; ++i) {
            const double a = xa[size_t(i)] * ga, b = xb[size_t(i)] * gb;
            const double x = mode == 1 ? a * b * 2.5 : mode == 2 ? a * b : mode == 3 ? a * (1.0 + 0.8 * b) : a + b;
            outl[i] += (x + x * sw) * cl;
            outr[i] += (x - x * sw) * cr;
        }
    }

private:
    Layer L[2];
    double uni_phase[2][MAX_UNI];
    double drift[2][MAX_UNI] = {};
    std::array<double, 4> lfo_ph{}, sh{};
    double pos;
    std::vector<double> xa, xb;

    bool render_layer(int li, double* x, int n, const AP& P, Ctx& ctx, double e_amp, double e_filt, const double* lfo,
                      double base, int U, double det) {
        const LayerP& lp = P.L[li];
        Layer& st = L[li];
        if (!lp.on || lp.vol < 0.01) return false;
        const std::string fine_t = li == 0 ? "a.fine" : "b.fine", pw_t = li == 0 ? "a.pw" : "b.pw",
                          wt_t = li == 0 ? "a.wt_pos" : "b.wt_pos", cut_t = li == 0 ? "a.cutoff" : "b.cutoff",
                          vol_t = li == 0 ? "a.vol" : "b.vol";
        double semis = base + lp.semi + lp.fine;
        for (int i = 0; i < 4; ++i)
            if (P.lfo[i].target == fine_t || P.lfo[i].target == "pitch") semis += lfo[i] * 0.4;
        const double f0 = 440.0 * std::pow(2.0, (semis - 69.0) / 12.0);
        double pw = lp.pw, wt = lp.wt_pos;
        for (int i = 0; i < 4; ++i) {
            if (P.lfo[i].target == pw_t) pw = clip(pw + lfo[i] * 0.4, 0.0, 1.0);
            if (P.lfo[i].target == wt_t) wt = clip(wt + lfo[i] * 0.35, 0.0, 1.0);
        }
        std::fill(x, x + n, 0.0);
        const double sr = ctx.sr;
        for (int u = 0; u < U; ++u) {
            double off = (U > 1 ? -1.0 + 2.0 * u / (U - 1) : 0.0) * det;
            if (P.age > 0) off += drift[li][u] * P.age;
            const double inc = f0 * std::pow(2.0, off / 1200.0) / sr;
            const double ph0 = uni_phase[li][u];
            uni_phase[li][u] = std::fmod(ph0 + inc * n, 1.0);
            osc(lp.wave, ph0, inc, pw, wt, f0, n, ctx, lp.grain, x);
        }
        const double un = 1.0 / std::sqrt(double(std::max(1, U)));
        for (int i = 0; i < n; ++i) x[i] *= un;
        if (lp.filt_on) {
            const double d = lp.filt_drive;
            if (d > 0.01) {
                const double g = 1.0 + d * 4.0, ig = 1.0 / std::sqrt(g);
                for (int i = 0; i < n; ++i) x[i] = std::tanh(x[i] * g) * ig;
            }
            double octs = e_filt * lp.env_amt * 4.0 + lp.keytrk * (pitch - 60.0) / 12.0 + lp.vel_filt * (vel - 0.5) * 2.5;
            for (int i = 0; i < 4; ++i)
                if (P.lfo[i].target == cut_t) octs += lfo[i] * 2.5;
            const double fc = cutoff_hz(lp.cutoff) * std::pow(2.0, octs);
            sosfilt(design_sos(lp.filt_type, fc, lp.reso, sr), x, size_t(n), st.zi);
        }
        double g = (1.0 - lp.vel_amp + lp.vel_amp * vel) * lp.vol;
        for (int i = 0; i < 4; ++i)
            if (P.lfo[i].target == vol_t) g *= 1.0 + lfo[i] * 0.4;
        for (int i = 0; i < n; ++i) x[i] *= (st.prev_amp + (e_amp - st.prev_amp) * double(i + 1) / n) * g;
        st.prev_amp = e_amp;
        return true;
    }

    void osc(const std::string& wave, double ph0, double inc, double pw, double wt, double f0, int n, Ctx& ctx,
             double grain, double* x) {
        auto ph_at = [&](int i) { const double p = ph0 + inc * i; return p - std::floor(p); };
        if (wave == "noise") {
            const double g = 0.22 * (0.6 + 0.8 * pw);
            for (int i = 0; i < n; ++i) x[i] += ctx.rng->normal() * g;
            return;
        }
        if (wave == "grain cloud") {   // stochastic grains: short overlapping windows of a sine
            const double density = 0.15 + 0.85 * grain;
            const int ng = std::max(1, int(density * 12));
            const Vec env = hanning(size_t(n));
            for (int gidx = 0; gidx < ng; ++gidx) {
                const double off = ctx.rng->uniform(0.0, 1.0), amp = ctx.rng->uniform(0.3, 1.0);
                const double g = amp * 0.35 / std::sqrt(double(ng));
                for (int i = 0; i < n; ++i) {
                    double gph = ph_at(i) + off;
                    gph -= std::floor(gph);
                    x[i] += std::sin(TWO_PI * gph * (1 + 3 * wt)) * std::pow(env[size_t(i)], 1.5) * g;
                }
            }
            return;
        }
        const int lev = level_for(f0 * 1.05, ctx.sr);
        if (wave == "pulse") {   // band-limited pulse: difference of two saws
            const Bank::Row tab = bank().row("sawtooth", lev, 0.0);
            const double duty = 0.05 + 0.9 * pw;
            for (int i = 0; i < n; ++i) {
                const double p = ph_at(i);
                double q = p + duty;
                q -= std::floor(q);
                x[i] += (tab.read(p) - tab.read(q)) * 0.65;
            }
            return;
        }
        static const std::set<std::string> by_wt = {"super saw", "spectral", "formant", "vocal 1", "vocal 2",
                                                    "choir", "reso 1", "reso 2", "digital", "digital 2"};
        const Bank::Row tab = bank().row(wave, lev, by_wt.count(wave) ? wt : pw);
        for (int i = 0; i < n; ++i) x[i] += tab.read(ph_at(i));
    }
};

// ============================================================================ master effects
class Chorus {
public:
    explicit Chorus(double sr) : sr_(sr), buf_{Vec(1 << 15, 0.0), Vec(1 << 15, 0.0)} {
        for (int v = 0; v < 3; ++v) ph_[v] = v / 3.0;
    }
    void process(Stereo& x, double rate, double depth, double mix) {
        if (mix < 0.01) return;
        const double depth_s = depth * 0.012 * sr_;
        const size_t mask = (1 << 15) - 1, n = x.size();
        for (size_t i = 0; i < n; ++i) {
            buf_[0][(w_ + i) & mask] = x.l[i];
            buf_[1][(w_ + i) & mask] = x.r[i];
        }
        Stereo out(n);
        for (int v = 0; v < 3; ++v) {
            const double r = rate * (0.7 + 0.5 * v) * 0.8;
            for (size_t i = 0; i < n; ++i) {
                double ph = ph_[v] + r * double(i + 1) / sr_;
                ph -= std::floor(ph);
                if (i == n - 1) ph_[v] = ph;
                const double rp = double(w_ + i) - 32.0 - depth_s * (0.5 + 0.5 * std::sin(TWO_PI * ph));
                const double fl = std::floor(rp), fr = rp - fl;
                const size_t i0 = size_t(long(fl)) & mask, i1 = (i0 + 1) & mask;
                out.l[i] += buf_[0][i0] * (1 - fr) + buf_[0][i1] * fr;
                out.r[i] += buf_[1][i0] * (1 - fr) + buf_[1][i1] * fr;
            }
        }
        w_ = (w_ + n) & mask;
        const double g = 1.0 / 2.1;   // max(1, voices * 0.7)
        for (size_t i = 0; i < n; ++i) {
            x.l[i] = x.l[i] * (1 - mix) + out.l[i] * g * mix;
            x.r[i] = x.r[i] * (1 - mix) + out.r[i] * g * mix;
        }
    }

private:
    double sr_;
    Vec buf_[2];
    size_t w_ = 0;
    double ph_[3];
};

class Delay {
public:
    static constexpr size_t SIZE = 1 << 18;
    explicit Delay(double sr) : sr_(sr), buf_{Vec(SIZE, 0.0), Vec(SIZE, 0.0)} {}
    void process(Stereo& x, const AP& P, double bpm) {
        if (!P.delay_on || P.delay_mix < 0.01) return;
        static const std::map<std::string, double> beats = {{"1/64", 0.0625}, {"1/32", 0.125}, {"1/16", 0.25},
                                                            {"1/16T", 1.0 / 6}, {"1/8", 0.5}, {"1/8D", 0.75},
                                                            {"1/8T", 1.0 / 3}, {"1/4", 1.0}, {"1/4D", 1.5}, {"1/2", 2.0}};
        auto it = beats.find(P.delay_time);
        double t = (it == beats.end() ? 0.5 : it->second) * 60.0 / bpm * sr_;
        t = std::min(std::max(t, 64.0), double(SIZE - 2048));
        const double tl = t, tr = (P.delay_type == "dual" || P.delay_type == "ping pong") ? t * 0.75 : t;
        const double fb = P.delay_fbk, a = lp_coef(400.0 * std::pow(50.0, P.delay_tone), sr_);
        const bool pp = P.delay_type == "ping pong", tape = P.delay_type == "tape";
        const size_t mask = SIZE - 1;
        for (size_t i = 0; i < x.size(); ++i) {
            auto rd = [&](const Vec& b, double tt) {
                const double rp = double(w_) - tt;
                const double fl = std::floor(rp), fr = rp - fl;
                const size_t i0 = size_t(long(fl)) & mask;
                return b[i0] * (1 - fr) + b[(i0 + 1) & mask] * fr;
            };
            const double wl = rd(buf_[0], tl), wr = rd(buf_[1], tr);
            zl_ = (1 - a) * wl + a * zl_;
            zr_ = (1 - a) * wr + a * zr_;
            double fl = zl_ * fb, fr = zr_ * fb;
            if (pp) std::swap(fl, fr);
            else if (tape) { fl = std::tanh(fl * 1.4) * 0.9; fr = std::tanh(fr * 1.4) * 0.9; }
            buf_[0][w_] = x.l[i] + fl;
            buf_[1][w_] = x.r[i] + fr;
            w_ = (w_ + 1) & mask;
            x.l[i] += wl * P.delay_mix;
            x.r[i] += wr * P.delay_mix;
        }
    }

private:
    double sr_;
    Vec buf_[2];
    size_t w_ = 0;
    double zl_ = 0.0, zr_ = 0.0;
};

class MasterFX {
public:
    explicit MasterFX(double sr) : sr_(sr), ch_{Chorus(sr), Chorus(sr)}, delay_(sr), rv_(sr, 1 << 15) {}
    void process(Stereo& x, const AP& P, double bpm) {
        const size_t n = x.size();
        if (P.drive_on && P.drive_amt > 0.01) {
            const double g = 1.0 + P.drive_amt * 2.5 * 4.0, ig = 1.0 / std::sqrt(g), m = P.drive_mix;
            for (Vec* c : {&x.l, &x.r})
                for (auto& v : *c) v = v * (1 - m) + std::tanh(v * g) * ig * m;
        }
        for (int i = 0; i < 2; ++i)
            if (P.fx[i].type != "off" && P.fx[i].mix > 0.01)
                ch_[i].process(x, 0.1 + P.fx[i].rate * 2.5, P.fx[i].depth, P.fx[i].mix * 0.7);
        delay_.process(x, P, bpm);
        if (P.reverb_on && P.rv_mix >= 0.01) {
            Vec mono(n);
            for (size_t i = 0; i < n; ++i) mono[i] = 0.5 * (x.l[i] + x.r[i]);
            mono = rv_.predelay(mono, size_t(P.rv_pre * 0.3 * sr_));
            Vec ol(n), orr(n);
            rv_.run(mono, ol, orr, 0.25 * std::pow(50.0, P.rv_decay), lp_coef(1200.0 * std::pow(15.0, 1.0 - P.rv_damp), sr_),
                    P.rv_size * 6.0, 0.27, 0.32, P.rv_shimmer, 0.5);
            const double mix = P.rv_mix;
            for (size_t i = 0; i < n; ++i) {
                x.l[i] = x.l[i] * (1.0 - 0.35 * mix) + ol[i] * mix * 0.7;
                x.r[i] = x.r[i] * (1.0 - 0.35 * mix) + orr[i] * mix * 0.7;
            }
        }
    }

private:
    double sr_;
    Chorus ch_[2];
    Delay delay_;
    Fdn rv_;
};

// ============================================================================ the synth
class AetherEngine final : public Engine {
public:
    AetherEngine(int sr, int cb, int max_voices, uint64_t seed, const Patch& patch, double bpm)
        : sr_(sr), cb_(cb), rng_(seed), P_(patch), fx_(sr), bpm_(bpm) {
        for (int i = 0; i < max_voices; ++i) voices_.emplace_back(i, rng_);
        ctx_ = {double(sr), bpm, 0.0, &rng_};
    }
    void note_on(int note, double velocity, long when) override { push(when, true, note, clip(velocity, 0.0, 127.0) / 127.0); }
    void note_off(int note, long when) override { push(when, false, note, 0.0); }

    Stereo render(size_t nframes) override {
        Stereo bus(nframes);
        size_t pos = 0;
        while (pos < nframes) {
            while (!ev_.empty() && ev_.top().t <= t_) {
                const Ev e = ev_.top();
                ev_.pop();
                if (e.on) voice_on(e.note, e.vel);
                else voice_off(e.note);
            }
            long step = long(std::min<size_t>(size_t(cb_), nframes - pos));
            if (!ev_.empty()) step = std::min(step, std::max(1L, ev_.top().t - t_));
            chunk(bus.l.data() + pos, bus.r.data() + pos, int(step));
            t_ += step;
            pos += size_t(step);
        }
        fx_.process(bus, P_, bpm_);
        const double k = 0.85;
        for (Vec* c : {&bus.l, &bus.r})
            for (auto& v : *c) {   // master volume, soft limiter
                v *= P_.vol;
                const double a = std::fabs(v);
                if (a > k) v = (v > 0 ? 1.0 : -1.0) * (k + (1 - k) * std::tanh((a - k) / (1 - k)));
            }
        return bus;
    }

private:
    struct Ev {
        long t;
        long seq;
        bool on;
        int note;
        double vel;
        bool operator>(const Ev& o) const { return t != o.t ? t > o.t : seq > o.seq; }
    };
    int sr_, cb_;
    Rng rng_;
    AP P_;
    MasterFX fx_;
    double bpm_;
    Ctx ctx_;
    std::vector<Voice> voices_;
    std::priority_queue<Ev, std::vector<Ev>, std::greater<Ev>> ev_;
    long t_ = 0, seq_ = 0, order_ = 0;
    std::optional<double> last_pitch_;
    double vib_ph_ = 0.0;

    void push(long t, bool on, int note, double vel) { ev_.push({t, ++seq_, on, note, vel}); }

    void voice_on(int note, double vel) {
        const size_t nv = std::min(voices_.size(), size_t(std::max(1, P_.voices)));
        ++order_;
        Voice* v = nullptr;
        for (size_t i = 0; i < nv && !v; ++i)
            if (!voices_[i].active) v = &voices_[i];
        if (!v) {
            for (size_t i = 0; i < nv; ++i)
                if (!voices_[i].gate && (!v || voices_[i].start_order < v->start_order)) v = &voices_[i];
        }
        if (!v) {
            for (size_t i = 0; i < nv; ++i)
                if (!v || voices_[i].start_order < v->start_order) v = &voices_[i];
        }
        v->start_order = order_;
        v->note_on(note, vel, P_, rng_, last_pitch_);
        last_pitch_ = double(note);
    }
    void voice_off(int note) {
        for (auto& v : voices_)
            if (v.active && v.gate && v.note == note) v.release();
    }
    void chunk(double* l, double* r, int n) {
        ctx_.bpm = bpm_;
        vib_ph_ = std::fmod(vib_ph_ + (0.5 + 8.0 * P_.vib_spd) * n / sr_, 1.0);
        ctx_.vib = std::min(P_.vib_dpt, 1.0) * 0.7 * std::sin(TWO_PI * vib_ph_);
        for (auto& v : voices_)
            if (v.active) v.render(l, r, n, P_, ctx_);
    }
};

class Aether final : public HostedSynth {
public:
    Aether() {
        name = "aether";
        label = "Aether";
        style = "dual-layer hybrid synth (Omnisphere-type architecture)";
        description = "two layers (A/B) of wavetable, spectral, formant, vocal, bell or grain-cloud oscillators with "
                      "unison, 13 filters, amp and filter envelopes, four routable LFOs, layer mix modes; chorus, delay, "
                      "shimmer reverb, drive. Cinematic pads, atmospheres, keys, bells, risers";
        roles = {"pad", "lead", "comp", "bass"};
        vparams = aether_params();
        params = convert_params(vparams, UNUSED);
        load_presets(kit::join_chunks(AETHER_FACTORY), false);
    }
    double release_s(const Params& p) const override {
        const double r = std::max(p.b("a_on") ? p.f("a_r") : 0.0, p.b("b_on") ? p.f("b_r") : 0.0);
        return time_from_norm(r) * 1.1;
    }

protected:
    std::unique_ptr<Engine> make_engine(int sr, uint64_t seed, const Patch& patch, double bpm) const override {
        return std::make_unique<AetherEngine>(sr, control_block, max_voices, seed, patch, bpm);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Aether, make_aether)

}  // namespace pmg::dsp
