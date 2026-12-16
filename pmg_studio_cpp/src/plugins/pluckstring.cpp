// PLUCKSTRING - physical-model plucked string (Karplus-Strong, one period at a time) with body resonance
// (port of pmg_dsp/plugins/pluckstring.py). karplus() is shared (shared.h).
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

namespace pmg::dsp {

Vec karplus(double f, size_t n, int sr, Rng& rng, double bright, double damping, double t60, double pick,
            const std::string& exciter) {
    const double a = 1.0 - 0.5 * damping;   // 1 = no loop lowpass, 0.5 = max
    const size_t P = std::max<size_t>(2, size_t(std::ceil(sr / std::max(f, 1.0) - (1.0 - a))));
    const double r = f * (double(P) + (1.0 - a)) / sr;   // >= 1: read the internal buffer slightly faster
    const size_t m = size_t(double(n) * r) + 4;
    Vec y(m + P + 2, 0.0);
    Vec exc;
    if (exciter == "soft") {
        exc = rng.uniform_vec(P + 1, -1, 1);
        const Vec w = hanning(P + 1);
        for (size_t i = 0; i <= P; ++i) exc[i] *= w[i];
    } else if (exciter == "pick") {
        exc = linspace(1.0, -1.0, P + 1);
        const Vec nz = rng.uniform_vec(P + 1, -0.3, 0.3);
        for (size_t i = 0; i <= P; ++i) exc[i] += nz[i];
    } else {
        exc = rng.uniform_vec(P + 1, -1, 1);
    }
    const size_t k = 1 + size_t((1.0 - bright) * 8);
    if (k > 1) exc = convolve_same(exc, Vec(k, 1.0 / double(k)));
    const size_t pk = size_t(pick * 0.5 * double(P));
    if (pk > 0) {
        Vec d(exc.size(), 0.0);
        for (size_t i = pk; i < exc.size(); ++i) d[i] = exc[i - pk];
        for (size_t i = 0; i < exc.size(); ++i) exc[i] -= d[i];
    }
    const double mu = mean(exc);
    double mx = 0.0;
    for (auto& v : exc) { v -= mu; mx = std::max(mx, std::fabs(v)); }
    for (size_t i = 0; i <= P; ++i) y[i] = exc[i] / (mx + 1e-9);
    const double g = std::pow(10.0, -3.0 * double(P) / (sr * std::max(0.05, t60)));
    for (size_t i = P + 1; i < m; ++i) y[i] = g * (a * y[i - P] + (1.0 - a) * y[i - P - 1]);
    Vec out(n);
    const size_t last = y.size() - 1;
    for (size_t i = 0; i < n; ++i) {
        const double pos = double(i) * r;
        const size_t i0 = size_t(pos);
        if (i0 >= last) { out[i] = y[last]; continue; }
        const double fr = pos - double(i0);
        out[i] = y[i0] * (1.0 - fr) + y[i0 + 1] * fr;
    }
    return out;
}

namespace {

using namespace kit;

struct Mode { double fr, a, d; };
const std::vector<std::pair<std::string, std::vector<Mode>>> BODIES = {
    {"guitar", {{98, 1.0, 0.08}, {204, 0.7, 0.06}, {390, 0.4, 0.04}}},
    {"harp", {{140, 0.8, 0.12}, {300, 0.5, 0.08}, {620, 0.3, 0.05}}},
    {"koto", {{180, 1.0, 0.05}, {450, 0.6, 0.04}, {900, 0.3, 0.03}}},
    {"box", {{260, 1.0, 0.03}, {520, 0.5, 0.02}, {1300, 0.3, 0.02}}}};

class PluckString final : public Instrument {
public:
    PluckString() {
        name = "pluckstring";
        label = "PluckString";
        style = "physical-model plucked string (Karplus-Strong)";
        description = "plucked string model: brightness, damping, decay, pick position, exciter, stereo double-string "
                      "detune, body resonance";
        roles = {"comp", "lead", "bass"};
        std::vector<std::string> bodies;
        for (const auto& [k, _] : BODIES) bodies.push_back(k);
        params = {
            P_float("brightness", 0.6, 0, 1, "", "BRIGHT"),
            P_float("damping", 0.5, 0, 1, "", "DAMP"),
            P_float("decay", 3.0, 0.2, 15, "s", "DECAY", true),
            P_float("pick", 0.25, 0, 1, "", "PICK POS"),
            P_enum("exciter", "noise", {"noise", "soft", "pick"}, "EXCITER"),
            P_float("mute", 0.1, 0.02, 1.5, "s", "MUTE", true),
            P_float("detune", 0.2, 0, 1, "", "DOUBLE"),
            P_float("body", 0.3, 0, 1, "", "BODY"),
            P_enum("body_type", "guitar", bodies, "BODY TYPE"),
            P_float("vel_sens", 0.6, 0, 1, "", "VEL"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Nylon", {{"brightness", 0.45}, {"damping", 0.6}, {"decay", 3.0}, {"exciter", "soft"}, {"body", 0.45}}},
            {"Steel", {{"brightness", 0.8}, {"damping", 0.25}, {"decay", 5.0}, {"exciter", "pick"}, {"body", 0.3},
                       {"detune", 0.3}}},
            {"Harp", {{"brightness", 0.55}, {"damping", 0.4}, {"decay", 6.0}, {"pick", 0.5}, {"body_type", "harp"},
                      {"body", 0.4}, {"mute", 0.6}}},
            {"Koto", {{"brightness", 0.85}, {"damping", 0.3}, {"decay", 2.2}, {"pick", 0.08}, {"body_type", "koto"},
                      {"body", 0.5}, {"exciter", "pick"}}},
            {"Muted Pluck", {{"brightness", 0.4}, {"damping", 0.85}, {"decay", 0.5}, {"mute", 0.05}, {"body", 0.2}}},
            {"Bright Pizz", {{"brightness", 0.7}, {"damping", 0.55}, {"decay", 0.9}, {"body_type", "box"},
                             {"body", 0.5}}},
            {"Dulcimer", {{"brightness", 0.9}, {"damping", 0.15}, {"decay", 7.0}, {"detune", 0.6},
                          {"body_type", "box"}, {"exciter", "pick"}, {"mute", 1.0}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("mute"); }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t(p.f("mute") * sr) + size_t(0.01 * sr);
        const double f = midi_hz(pitch);
        const double cents = p.f("detune") * 6.0;
        Stereo out;
        out.l = karplus(f * std::pow(2.0, -cents / 1200.0), n, sr, ctx.rng, p.f("brightness"), p.f("damping"),
                        p.f("decay"), p.f("pick"), p.s("exciter"));
        out.r = karplus(f * std::pow(2.0, cents / 1200.0), n, sr, ctx.rng, p.f("brightness"), p.f("damping"),
                        p.f("decay"), p.f("pick"), p.s("exciter"));
        const double ton = double(n_on) / sr, mute = p.f("mute");
        Vec damp = gen(n, [&](size_t i) {
            const double t = double(i) / sr;
            return t < ton ? 1.0 : std::exp(-(t - ton) * 4.6 / mute);
        });
        const size_t fade = std::min(n, size_t(0.004 * sr));
        const Vec fl = linspace(1, 0, fade);
        for (size_t i = 0; i < fade; ++i) damp[n - fade + i] *= fl[i];
        const double g = vel_gain(vel, p.f("vel_sens")) * p.f("volume") * 0.5;
        for (auto& d : damp) d *= g;
        mul(out, damp);
        return out;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        if (p.f("body") <= 0) return x;
        const int sr = ctx.sr;
        const size_t m = size_t(0.2 * sr);
        Vec ir(m, 0.0);
        for (const auto& [k, modes] : BODIES) {
            if (k != p.s("body_type")) continue;
            for (const auto& md : modes)
                for (size_t i = 0; i < m; ++i) {
                    const double t = double(i) / sr;
                    ir[i] += md.a * std::sin(TWO_PI * md.fr * t) * std::exp(-t / md.d);
                }
        }
        double e = 0.0;
        for (double v : ir) e += v * v;
        for (auto& v : ir) v /= std::sqrt(e) + 1e-9;
        const double g = p.f("body") * 0.6;
        Stereo wet(fft_convolve(x.l, ir), fft_convolve(x.r, ir));
        axpy(x, wet, g);
        return x;
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(PluckString, make_pluckstring)

}  // namespace pmg::dsp
