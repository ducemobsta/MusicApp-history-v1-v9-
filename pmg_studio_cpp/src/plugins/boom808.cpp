// BOOM808 - tuned sub / 808 bass voice: pitch drop, long decay, click, harmonic, drive, tone
// (port of pmg_dsp/plugins/boom808.py).
#include "pmg/plugins/kit.h"

namespace pmg::dsp {
namespace {

using namespace kit;

class Boom808 final : public Instrument {
public:
    Boom808() {
        name = "boom808";
        label = "Boom808";
        style = "tuned 808 / sub-bass voice";
        description = "sine sub with pitch-drop transient, long decay tail, click, 2nd harmonic, saturation and tone "
                      "filter";
        roles = {"bass"};
        params = {
            P_int("tune", 0, -12, 12, "TUNE"),
            P_float("drop", 7.0, 0, 24, "st", "DROP"),
            P_float("drop_time", 0.04, 0.005, 0.3, "s", "DROP T", true),
            P_float("decay", 1.2, 0.1, 4, "s", "DECAY", true),
            P_float("release", 0.1, 0.01, 1, "s", "RELEASE", true),
            P_float("click", 0.25, 0, 1, "", "CLICK"),
            P_float("harmonic", 0.1, 0, 1, "", "HARM"),
            P_float("drive", 0.3, 0, 1, "", "DRIVE"),
            P_float("tone", 1500.0, 100, 8000, "Hz", "TONE", true),
            P_float("vel_sens", 0.5, 0, 1, "", "VEL"),
            P_float("volume", 0.85, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Classic Boom", {}},
            {"Trap Long", {{"decay", 3.0}, {"drop", 12}, {"drop_time", 0.03}, {"drive", 0.45}, {"harmonic", 0.2}}},
            {"Distorted Sub", {{"drive", 0.85}, {"harmonic", 0.35}, {"tone", 2600}, {"decay", 1.6}}},
            {"Short Punch", {{"decay", 0.35}, {"click", 0.6}, {"drop", 14}, {"drop_time", 0.02}, {"release", 0.05}}},
            {"Deep Sine", {{"drop", 2}, {"click", 0.05}, {"drive", 0.05}, {"harmonic", 0.0}, {"decay", 2.2},
                           {"tone", 600}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release"); }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t(p.f("release") * sr) + size_t(0.005 * sr);
        const Vec t = tvec(n, sr);
        const double fb = midi_hz(pitch + p.i("tune"));
        const double drop = p.f("drop"), dt = p.f("drop_time"), harm = p.f("harmonic"), dec = p.f("decay");
        const double rel = p.f("release"), ton = double(n_on) / sr;
        Vec x(n);
        double acc = 0.0;
        for (size_t i = 0; i < n; ++i) {
            acc += fb * std::pow(2.0, drop * std::exp(-t[i] / dt) / 12.0);
            const double ph = TWO_PI * acc / sr;
            double amp = std::exp(-6.9 * t[i] / dec) * clip(t[i] / 0.001, 0, 1);
            amp *= t[i] < ton ? 1.0 : std::exp(-(t[i] - ton) * 4.6 / rel);
            x[i] = (std::sin(ph) + harm * 0.5 * std::sin(2 * ph)) * amp;
        }
        if (p.f("click") > 0) {
            const size_t m = std::min(n, size_t(0.01 * sr));
            const Vec nz = ctx.rng.uniform_vec(m, -1, 1);
            for (size_t i = 0; i < m; ++i)
                x[i] += (nz[i] * 0.4 + std::sin(TWO_PI * 1200 * t[i])) * std::exp(-t[i] / 0.002) * p.f("click");
        }
        x = softclip(scaled(x, 0.8), p.f("drive"));
        x = tv_filter(x, p.f("tone"), 0.05, "lp12", sr);
        const size_t fade = std::min(n, size_t(0.004 * sr));
        const Vec fl = linspace(1, 0, fade);
        for (size_t i = 0; i < fade; ++i) x[n - fade + i] *= fl[i];
        return pan(scaled(x, vel_gain(vel, p.f("vel_sens")) * p.f("volume") * 0.6), 0.0);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Boom808, make_boom808)

}  // namespace pmg::dsp
