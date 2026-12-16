// CITRINE - a six-operator FM / RM / additive synth with a modulation matrix: any operator can modulate any other
// (port of pmg_dsp/plugins/citrine.py).
//
// Matrix cell m<r><c> is how much operator c modulates operator r: above zero frequency modulation, below zero ring
// modulation. Operators are evaluated 6 -> 1; a cell that feeds back (a lower operator into a higher one) runs as a
// second sweep, and self-feedback as a fixed-point iteration.
#include "pmg/plugins/kit.h"

#include <array>
#include <set>

namespace pmg::dsp {
namespace {

using namespace kit;

constexpr int OPS = 6;
constexpr size_t TN = 2048;
const std::vector<std::string> WAVES = {"sine", "triangle", "saw", "square", "organ", "hollow", "formant", "glass"};

// Additive wavetables (TN + 1 points, wrapped), built once (static init is thread-safe).
const std::map<std::string, Vec>& tables() {
    static const std::map<std::string, Vec> T = [] {
        std::map<std::string, std::vector<std::pair<double, double>>> spec;
        spec["sine"] = {{1, 1.0}};
        for (int k = 1; k < 20; k += 2) spec["triangle"].push_back({k, (((k - 1) / 2) % 2 ? -1.0 : 1.0) / (k * k)});
        for (int k = 1; k < 25; ++k) spec["saw"].push_back({k, 1.0 / k});
        for (int k = 1; k < 25; k += 2) spec["square"].push_back({k, 1.0 / k});
        spec["organ"] = {{1, 1.0}, {2, 0.6}, {3, 0.5}, {4, 0.4}, {6, 0.25}, {8, 0.2}};
        spec["hollow"] = {{1, 1.0}, {3, 0.5}, {5, 0.33}, {9, 0.15}, {11, 0.1}};
        for (int k = 1; k < 16; ++k)
            spec["formant"].push_back({k, std::exp(-std::pow((k - 6.0) / 2.2, 2)) + 0.25 / k});
        spec["glass"] = {{1, 1.0}, {4, 0.4}, {7, 0.3}, {11, 0.22}, {16, 0.12}};
        std::map<std::string, Vec> out;
        for (const auto& [w, sp] : spec) {
            Vec tb(TN + 1, 0.0);
            for (size_t i = 0; i < TN; ++i) {
                const double ph = TWO_PI * double(i) / TN;
                for (const auto& [k, a] : sp) tb[i] += a * std::sin(k * ph);
            }
            double mx = 0.0;
            for (size_t i = 0; i < TN; ++i) mx = std::max(mx, std::fabs(tb[i]));
            for (size_t i = 0; i < TN; ++i) tb[i] /= mx;
            tb[TN] = tb[0];
            out[w] = std::move(tb);
        }
        return out;
    }();
    return T;
}

// wave(phase), phase in radians (any value)
Vec lookup(const std::string& wave, const Vec& phase) {
    if (wave == "sine") return map(phase, [](double v) { return std::sin(v); });
    const Vec& tb = tables().at(wave);
    return map(phase, [&tb](double v) {
        double u = v * (double(TN) / TWO_PI);
        u -= std::floor(u / double(TN)) * double(TN);
        if (!std::isfinite(u)) return 0.0;
        size_t i = std::min(size_t(u), TN - 1);
        const double fr = u - double(i);
        return tb[i] * (1.0 - fr) + tb[std::min(i + 1, TN)] * fr;
    });
}

std::string op(int i, const char* k) { return "o" + std::to_string(i) + "_" + k; }
std::string cell(int r, int c) { return "m" + std::to_string(r) + std::to_string(c); }

std::vector<Param> op_params() {
    std::vector<Param> out;
    for (int i = 1; i <= OPS; ++i) {
        out.push_back(P_enum(op(i, "wave"), "sine", WAVES, "OP" + std::to_string(i)));
        out.push_back(P_float(op(i, "ratio"), 1.0, 0.25, 16.0, "", "RATIO"));
        out.push_back(P_float(op(i, "fine"), 0.0, -50, 50, "ct", "FINE"));
        out.push_back(P_float(op(i, "level"), i == 1 ? 1.0 : 0.0, 0, 1, "", "OUT"));
        out.push_back(P_float(op(i, "fb"), 0.0, 0, 1, "", "FB"));
        out.push_back(P_float(op(i, "vel"), 0.5, 0, 1, "", "VEL"));
        out.push_back(P_float(op(i, "pan"), 0.0, -1, 1, "", "PAN"));
        out.push_back(P_float(op(i, "a"), 0.003, 0.001, 4, "s", "A", true));
        out.push_back(P_float(op(i, "d"), 1.5, 0.01, 10, "s", "D", true));
        out.push_back(P_float(op(i, "s"), 0.7, 0, 1, "", "S"));
        out.push_back(P_float(op(i, "r"), 0.3, 0.01, 6, "s", "R", true));
    }
    for (int r = 1; r <= OPS; ++r)
        for (int c = 1; c <= OPS; ++c)
            if (r != c)
                out.push_back(P_float(cell(r, c), 0.0, -1, 1, "", std::to_string(c) + ">" + std::to_string(r), false,
                                      "operator " + std::to_string(c) + " modulates operator " + std::to_string(r) +
                                          ": > 0 FM, < 0 ring modulation"));
    return out;
}

struct OpSpec {
    int i;
    const char* wave;
    double ratio, level, fb, a, d, s, r;
};
struct Cell { int r, c; double v; };

// A preset from compact tables (the Python _patch helper).
Params patch(const std::vector<OpSpec>& ops, const std::vector<Cell>& mat, Params kw = {}) {
    for (const auto& o : ops) {
        kw[op(o.i, "wave")] = Value(std::string(o.wave));
        kw[op(o.i, "ratio")] = o.ratio;
        kw[op(o.i, "level")] = o.level;
        kw[op(o.i, "fb")] = o.fb;
        kw[op(o.i, "a")] = o.a;
        kw[op(o.i, "d")] = o.d;
        kw[op(o.i, "s")] = o.s;
        kw[op(o.i, "r")] = o.r;
    }
    for (const auto& c : mat) kw[cell(c.r, c.c)] = c.v;
    return kw;
}

class Citrine final : public Instrument {
public:
    Citrine() {
        name = "citrine";
        label = "Citrine";
        style = "6-operator FM / RM / additive matrix synth (Sytrus-type)";
        description = "six-operator FM synth with a full modulation matrix (FM and ring mod), 8 operator waves incl. "
                      "additive shapes, per-operator envelopes and feedback, filter with envelope and drive, unison, "
                      "pitch envelope, chorus / delay / reverb";
        roles = {"lead", "comp", "pad", "bass"};
        unpitched_presets = {"Ring Mod Sci-Fi"};
        params = op_params();
        const std::vector<Param> rest = {
            P_enum("filter", "off", {"off", "lp12", "lp24", "hp12", "bp", "notch"}, "FILTER"),
            P_float("cutoff", 6000.0, 60, 16000, "Hz", "CUTOFF", true),
            P_float("reso", 0.15, 0, 1, "", "RESO"),
            P_float("f_env", 0.0, -1, 1, "", "F.ENV"),
            P_float("f_decay", 0.4, 0.02, 4, "s", "F.DECAY", true),
            P_float("f_drive", 0.0, 0, 1, "", "F.DRIVE"),
            P_float("fm_depth", 1.0, 0, 2, "", "FM DEPTH", false, "scales every FM cell of the matrix"),
            P_float("p_env", 0.0, -24, 24, "st", "P.ENV", false, "pitch envelope: where the note starts"),
            P_float("p_decay", 0.05, 0.005, 1, "s", "P.DECAY", true),
            P_float("vib_rate", 5.5, 0.1, 12, "Hz", "VIB", true),
            P_float("vib_depth", 0.0, 0, 1, "", "V.DEPTH"),
            P_int("uni_voices", 1, 1, 5, "UNISON"),
            P_float("uni_detune", 12.0, 0, 50, "ct", "DETUNE"),
            P_float("uni_spread", 0.6, 0, 1, "", "SPREAD"),
            P_float("chorus", 0.0, 0, 1, "", "CHORUS"),
            P_float("delay", 0.0, 0, 1, "", "DELAY"),
            P_enum("delay_time", "1/8d", {"1/16", "1/8", "1/8d", "1/4", "1/4d"}, "D.TIME"),
            P_float("reverb", 0.12, 0, 1, "", "REVERB"),
            P_int("octave", 0, -3, 3, "OCT"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        params.insert(params.end(), rest.begin(), rest.end());
        presets = {
            {"E.Piano Tines",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.002, 2.6, 0.0, 0.3}, {2, "sine", 1.0, 0.0, 0.0, 0.002, 1.2, 0.15, 0.3},
                    {3, "sine", 14.0, 0.0, 0.0, 0.001, 0.12, 0.0, 0.1}, {4, "sine", 1.0, 0.5, 0.0, 0.002, 2.2, 0.0, 0.3}},
                   {{1, 2, 0.22}, {1, 3, 0.1}, {4, 3, 0.05}},
                   {{"o4_fine", 6.0}, {"o4_pan", 0.4}, {"o1_pan", -0.3}, {"chorus", 0.3}, {"reverb", 0.15}})},
            {"Glass Bells",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.001, 3.0, 0.0, 1.2}, {2, "sine", 3.5, 0.0, 0.0, 0.001, 2.0, 0.0, 1.0},
                    {3, "sine", 2.0, 0.5, 0.0, 0.001, 2.2, 0.0, 1.0}, {4, "sine", 7.07, 0.0, 0.0, 0.001, 0.7, 0.0, 0.5}},
                   {{1, 2, 0.28}, {3, 4, 0.2}}, {{"reverb", 0.35}, {"delay", 0.15}})},
            {"Solid Bass",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.002, 1.5, 0.6, 0.12}, {2, "sine", 1.0, 0.0, 0.35, 0.001, 0.25, 0.25, 0.1},
                    {3, "sine", 0.5, 0.6, 0.0, 0.002, 2.0, 0.8, 0.12}},
                   {{1, 2, 0.42}}, {{"octave", -1}, {"reverb", 0.0}, {"o1_vel", 0.3}})},
            {"Wobble Growl",
             patch({{1, "saw", 1.0, 1.0, 0.0, 0.005, 2.0, 0.9, 0.15}, {2, "sine", 1.0, 0.0, 0.5, 0.01, 0.8, 0.7, 0.2},
                    {3, "formant", 0.5, 0.5, 0.0, 0.005, 2.0, 0.9, 0.15}},
                   {{1, 2, 0.45}, {3, 2, 0.3}},
                   {{"filter", "lp24"}, {"cutoff", 900.0}, {"reso", 0.45}, {"f_env", 0.6}, {"f_decay", 0.35},
                    {"f_drive", 0.5}, {"octave", -1}, {"reverb", 0.05}})},
            {"Hollow Pad",
             patch({{1, "hollow", 1.0, 0.8, 0.0, 0.5, 3.0, 0.8, 1.5}, {2, "sine", 2.0, 0.0, 0.0, 0.8, 3.0, 0.5, 1.5},
                    {3, "organ", 1.0, 0.5, 0.0, 0.6, 3.0, 0.8, 1.5}, {4, "sine", 0.5, 0.3, 0.0, 0.4, 3.0, 0.9, 1.5}},
                   {{1, 2, 0.1}, {3, 2, 0.06}},
                   {{"o3_fine", 8.0}, {"o1_pan", -0.5}, {"o3_pan", 0.5}, {"uni_voices", 3}, {"uni_detune", 14.0},
                    {"chorus", 0.5}, {"reverb", 0.45}, {"filter", "lp12"}, {"cutoff", 4200.0}})},
            {"Brass Stab",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.02, 0.8, 0.7, 0.15}, {2, "sine", 1.0, 0.0, 0.25, 0.04, 0.5, 0.55, 0.15},
                    {3, "saw", 1.0, 0.35, 0.0, 0.03, 0.8, 0.6, 0.15}},
                   {{1, 2, 0.5}},
                   {{"o3_fine", 5.0}, {"filter", "lp12"}, {"cutoff", 5000.0}, {"f_env", 0.3}, {"reverb", 0.18},
                    {"uni_voices", 2}, {"uni_detune", 9.0}})},
            {"Marimba Wood",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.001, 0.5, 0.0, 0.3}, {2, "sine", 3.9, 0.0, 0.0, 0.001, 0.08, 0.0, 0.05},
                    {3, "sine", 10.0, 0.08, 0.0, 0.001, 0.03, 0.0, 0.03}},
                   {{1, 2, 0.3}}, {{"reverb", 0.2}})},
            {"Organ Additive",
             patch({{1, "organ", 1.0, 0.9, 0.0, 0.004, 6.0, 1.0, 0.06}, {2, "sine", 0.5, 0.5, 0.0, 0.004, 6.0, 1.0, 0.06},
                    {3, "sine", 3.0, 0.25, 0.0, 0.002, 0.15, 0.0, 0.05},
                    {4, "hollow", 2.0, 0.3, 0.0, 0.004, 6.0, 1.0, 0.06}},
                   {}, {{"chorus", 0.45}, {"reverb", 0.15}, {"vib_depth", 0.15}, {"vib_rate", 6.5}})},
            {"Metallic Pluck",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.001, 0.7, 0.0, 0.4}, {2, "sine", 2.41, 0.0, 0.2, 0.001, 0.3, 0.0, 0.2},
                    {3, "glass", 1.0, 0.4, 0.0, 0.001, 0.5, 0.0, 0.3}},
                   {{1, 2, 0.35}, {3, 2, 0.2}}, {{"delay", 0.25}, {"reverb", 0.25}, {"p_env", 12.0}, {"p_decay", 0.01}})},
            {"Kalimba",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.001, 1.2, 0.0, 0.5}, {2, "sine", 5.3, 0.0, 0.0, 0.001, 0.06, 0.0, 0.05},
                    {3, "sine", 2.0, 0.2, 0.0, 0.001, 0.4, 0.0, 0.3}},
                   {{1, 2, 0.25}}, {{"reverb", 0.25}, {"delay", 0.12}})},
            {"Sync-ish Lead",
             patch({{1, "saw", 1.0, 1.0, 0.0, 0.003, 2.0, 0.9, 0.12}, {2, "saw", 2.0, 0.0, 0.0, 0.003, 0.6, 0.3, 0.12},
                    {3, "square", 1.0, 0.4, 0.0, 0.003, 2.0, 0.9, 0.12}},
                   {{1, 2, 0.3}},
                   {{"o3_fine", -7.0}, {"filter", "lp24"}, {"cutoff", 3500.0}, {"reso", 0.3}, {"f_env", 0.5},
                    {"vib_depth", 0.25}, {"delay", 0.25}, {"uni_voices", 3}, {"uni_detune", 10.0}})},
            {"Formant Choir",
             patch({{1, "formant", 1.0, 0.9, 0.0, 0.25, 3.0, 0.9, 0.8}, {2, "formant", 2.0, 0.35, 0.0, 0.3, 3.0, 0.8, 0.8},
                    {3, "sine", 1.0, 0.0, 0.0, 0.3, 2.0, 0.6, 0.8}},
                   {{1, 3, 0.08}},
                   {{"uni_voices", 4}, {"uni_detune", 16.0}, {"chorus", 0.5}, {"reverb", 0.5}, {"vib_depth", 0.2}})},
            {"Ring Mod Sci-Fi",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.01, 3.0, 0.8, 0.8}, {2, "sine", 1.37, 0.0, 0.0, 0.01, 3.0, 1.0, 0.8},
                    {3, "triangle", 3.11, 0.4, 0.0, 0.4, 3.0, 0.8, 0.8}, {4, "sine", 0.25, 0.0, 0.0, 0.01, 3.0, 1.0, 0.8}},
                   {{1, 2, -0.9}, {3, 4, -0.7}, {3, 2, 0.2}}, {{"delay", 0.35}, {"reverb", 0.4}})},
            {"Sub + Fifth Bass",
             patch({{1, "sine", 1.0, 1.0, 0.0, 0.003, 2.0, 0.85, 0.15}, {2, "sine", 1.5, 0.25, 0.0, 0.003, 0.6, 0.2, 0.15},
                    {3, "sine", 2.0, 0.0, 0.3, 0.002, 0.2, 0.1, 0.1}},
                   {{1, 3, 0.3}},
                   {{"octave", -2}, {"reverb", 0.0}, {"f_drive", 0.3}, {"filter", "lp12"}, {"cutoff", 2200.0}})},
        };
    }

    double release_s(const Params& p) const override {
        double r = 0.0;
        for (int i = 1; i <= OPS; ++i)
            if (p.f(op(i, "level")) > 0 || i == 1) r = std::max(r, p.f(op(i, "r")));
        return r + 0.05;
    }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t(release_s(p) * sr);
        const Vec t = tvec(n, sr);
        const double v = vel / 127.0;
        const double base = pitch + 12 * p.i("octave");
        Vec cents(n, 0.0);
        if (p.f("p_env") != 0.0) {
            const double pe = p.f("p_env") * 100.0, pd = p.f("p_decay");
            for (size_t i = 0; i < n; ++i) cents[i] += pe * std::exp(-t[i] / pd);
        }
        if (p.f("vib_depth") > 0) {
            const double vr = p.f("vib_rate"), vd = 35.0 * p.f("vib_depth");
            for (size_t i = 0; i < n; ++i) cents[i] += std::sin(TWO_PI * vr * t[i]) * vd * clip(t[i] / 0.3, 0.0, 1.0);
        }
        std::array<Vec, OPS> envs;
        for (int i = 1; i <= OPS; ++i)
            envs[i - 1] = scaled(adsr(n, n_on, p.f(op(i, "a")), p.f(op(i, "d")), p.f(op(i, "s")), p.f(op(i, "r")), sr),
                                 1.0 - p.f(op(i, "vel")) * (1.0 - v));
        double M[OPS][OPS];
        for (int r = 0; r < OPS; ++r)
            for (int c = 0; c < OPS; ++c) M[r][c] = r == c ? 0.0 : p.f(cell(r + 1, c + 1));
        std::vector<int> used;
        for (int i = 0; i < OPS; ++i)
            if (p.f(op(i + 1, "level")) > 0) used.push_back(i);
        std::set<int> need(used.begin(), used.end());   // operators that reach the output
        for (bool grew = true; grew;) {
            grew = false;
            for (int r : std::vector<int>(need.begin(), need.end()))
                for (int c = 0; c < OPS; ++c)
                    if (M[r][c] != 0 && !need.count(c)) { need.insert(c); grew = true; }
        }
        bool feedback_cells = false;
        for (int r : need)
            for (int c : need)
                if (c < r && M[r][c] != 0) feedback_cells = true;
        const int nv = p.i("uni_voices");
        const double fm = 12.0 * p.f("fm_depth");
        Stereo out(n);
        for (int u = 0; u < nv; ++u) {
            const double off = nv == 1 ? 0.0 : (u / (nv - 1.0) - 0.5) * 2.0;
            Vec ph0(n);
            double acc = 0.0;
            for (size_t i = 0; i < n; ++i) {
                acc += midi_hz(base + (cents[i] + off * p.f("uni_detune")) / 100.0);
                ph0[i] = TWO_PI * acc / sr;
            }
            std::array<std::optional<Vec>, OPS> outs;
            for (int sweep = 0; sweep < (feedback_cells ? 2 : 1); ++sweep) {
                for (auto it = need.rbegin(); it != need.rend(); ++it) {
                    const int i = *it, k = i + 1;
                    const double mult = p.f(op(k, "ratio")) * std::pow(2.0, p.f(op(k, "fine")) / 1200.0);
                    Vec ph = map(ph0, [&](double x) { return x * mult + u * 1.7 * k; });
                    std::optional<Vec> ring;
                    for (int c : need) {
                        const double m = M[i][c];
                        if (m == 0 || !outs[c]) continue;
                        const Vec& oc = *outs[c];
                        if (m > 0) {
                            axpy(ph, oc, m * fm);
                        } else {
                            Vec g = map(oc, [m](double y) { return (1.0 + m) + (-m) * y; });
                            if (!ring) ring = std::move(g);
                            else mul(*ring, g);
                        }
                    }
                    const std::string wave = p.s(op(k, "wave"));
                    Vec y = lookup(wave, ph);
                    const double fb = p.f(op(k, "fb"));
                    if (fb > 0)
                        for (int it2 = 0; it2 < 4; ++it2) {
                            Vec q = ph;
                            axpy(q, y, fb * 1.3);
                            y = lookup(wave, q);
                        }
                    mul(y, envs[i]);
                    if (ring) mul(y, *ring);
                    outs[i] = std::move(y);
                }
            }
            const double pan_u = off * p.f("uni_spread");
            for (int i : used)
                out += pan(scaled(*outs[i], p.f(op(i + 1, "level"))), clip(p.f(op(i + 1, "pan")) + pan_u, -1.0, 1.0));
        }
        out *= 1.0 / (std::sqrt(double(nv)) * std::max(1.0, std::sqrt(double(used.size()))));
        if (p.f("f_drive") > 0) out = softclip(out, p.f("f_drive"));
        if (p.s("filter") != "off") {
            const double co = p.f("cutoff"), fe = p.f("f_env"), fd = p.f("f_decay");
            const Vec cut = map(t, [&](double tt) {
                return clip(co * std::pow(2.0, fe * 4.0 * std::exp(-tt / fd)), 40.0, 0.45 * sr);
            });
            out = tv_filter(out, cut, p.f("reso"), p.s("filter"), sr);
        }
        const size_t fade = std::min<size_t>(n, 128);
        const Vec fl = linspace(1.0, 0.0, fade);
        for (size_t i = 0; i < fade; ++i) {
            out.l[n - fade + i] *= fl[i];
            out.r[n - fade + i] *= fl[i];
        }
        out *= (0.2 + 0.8 * v) * p.f("volume") * 0.42;
        return out;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        x = chorus(x, 0.7, 3.0, 11.0, p.f("chorus") * 0.7, sr);
        x = delay(x, DIVISIONS.at(p.s("delay_time")) * ctx.spb(), 0.35, p.f("delay") * 0.5, true, sr, 0.35);
        return reverb(x, 0.55, p.f("reverb") * 0.55, 0.45, sr);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Citrine, make_citrine)

}  // namespace pmg::dsp
