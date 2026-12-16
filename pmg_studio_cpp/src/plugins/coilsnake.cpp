// COILSNAKE - tine electric piano with wah and (stereo) tremolo (port of pmg_dsp/plugins/coilsnake.py).
#include "pmg/plugins/kit.h"

namespace pmg::dsp {
namespace {

using namespace kit;

class CoilSnake final : public Instrument {
public:
    CoilSnake() {
        name = "coilsnake";
        label = "CoilSnake";
        style = "tine electric piano with wah + tremolo (LazySnake-type)";
        description = "FM tine electric piano: tone, bell, bark (velocity growl), pickup asymmetry, hammer noise, "
                      "auto/LFO wah, mono/pan tremolo, chorus";
        roles = {"comp", "lead", "pad"};
        params = {
            P_float("tone", 0.5, 0, 1, "", "TONE"),
            P_float("bell", 0.35, 0, 1, "", "BELL"),
            P_float("bark", 0.4, 0, 1, "", "BARK"),
            P_float("pickup", 0.4, 0, 1, "", "PICKUP"),
            P_float("hammer", 0.3, 0, 1, "", "HAMMER"),
            P_float("decay", 4.0, 0.5, 12, "s", "DECAY", true),
            P_float("release", 0.25, 0.03, 2, "s", "DAMPER", true),
            P_float("vel_sens", 0.7, 0, 1, "", "VEL"),
            P_enum("trem_mode", "pan", {"off", "mono", "pan"}, "TREMOLO"),
            P_float("trem_rate", 4.5, 0.1, 12, "Hz", "RATE", true),
            P_float("trem_depth", 0.3, 0, 1, "", "DEPTH"),
            P_enum("wah", "off", {"off", "auto", "lfo"}, "WAH"),
            P_float("wah_rate", 2.0, 0.1, 10, "Hz", "RATE", true),
            P_float("wah_depth", 0.6, 0, 1, "", "DEPTH"),
            P_float("wah_q", 0.5, 0, 1, "", "Q"),
            P_float("wah_center", 800.0, 300, 2500, "Hz", "PEDAL", true),
            P_float("drive", 0.1, 0, 1, "", "DRIVE"),
            P_float("chorus", 0.0, 0, 1, "", "CHORUS"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Lazy Suitcase", {}},
            {"Bright Tine", {{"tone", 0.8}, {"bell", 0.6}, {"bark", 0.25}, {"trem_mode", "off"}, {"chorus", 0.2}}},
            {"Wah Funk", {{"wah", "auto"}, {"wah_depth", 0.75}, {"wah_q", 0.65}, {"bark", 0.7}, {"trem_mode", "off"},
                          {"decay", 2.0}, {"drive", 0.25}}},
            {"Dream Tremolo Pan", {{"tone", 0.35}, {"bell", 0.25}, {"trem_mode", "pan"}, {"trem_rate", 3.2},
                                   {"trem_depth", 0.6}, {"chorus", 0.35}, {"decay", 6.0}, {"release", 0.6}}},
            {"Dirty Bark", {{"bark", 0.95}, {"drive", 0.45}, {"tone", 0.65}, {"pickup", 0.7}, {"trem_mode", "off"}}},
            {"Lo-fi Keys", {{"tone", 0.25}, {"bell", 0.1}, {"hammer", 0.1}, {"chorus", 0.45}, {"trem_mode", "mono"},
                            {"trem_rate", 5.5}, {"trem_depth", 0.15}, {"drive", 0.2}}},
            {"LFO Wah Reggae", {{"wah", "lfo"}, {"wah_rate", 1.5}, {"wah_depth", 0.8}, {"decay", 1.2},
                                {"release", 0.08}, {"trem_mode", "off"}, {"bark", 0.5}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release") + 0.05; }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t((p.f("release") + 0.05) * sr);
        const Vec t = tvec(n, sr);
        const double f = midi_hz(pitch);
        const double v = std::max(1, std::min(127, vel)) / 127.0;
        const double dk = p.f("decay") * std::pow(2.0, -(pitch - 60) / 24.0);
        const double tone = p.f("tone"), bell = p.f("bell");
        Vec amp(n), x(n);
        for (size_t i = 0; i < n; ++i) {
            amp[i] = std::exp(-t[i] / dk);
            const double idx = (0.5 + 2.5 * tone) * (0.4 + 0.6 * v) * std::exp(-t[i] / (0.25 + 0.3 * tone)) + 0.2 * tone;
            const double ph = TWO_PI * f * t[i];
            x[i] = std::sin(ph + idx * std::sin(ph)) * amp[i];
        }
        const double fb = f * 7.1;
        if (fb < 0.45 * sr && bell > 0)
            for (size_t i = 0; i < n; ++i) x[i] += std::sin(TWO_PI * fb * t[i]) * std::exp(-t[i] / 0.25) * bell * v * 0.3;
        const double k = p.f("pickup") * 0.4;
        for (size_t i = 0; i < n; ++i) x[i] = x[i] + k * (x[i] * x[i] - 0.5 * amp[i] * amp[i]);
        x = softclip(x, p.f("bark") * v * 0.8);
        if (p.f("hammer") > 0) {
            const size_t m = std::min(n, size_t(0.006 * sr));
            const Vec hn = smooth(ctx.rng.uniform_vec(m, -1, 1), 3);
            const Vec ramp = linspace(1, 0, m);
            for (size_t i = 0; i < m; ++i) x[i] += hn[i] * ramp[i] * p.f("hammer") * v * 0.5;
        }
        const double ton = double(n_on) / sr, rel = p.f("release"), vg = vel_gain(vel, p.f("vel_sens"));
        for (size_t i = 0; i < n; ++i) {
            const double damp = t[i] < ton ? 1.0 : std::exp(-(t[i] - ton) * 4.6 / rel);
            x[i] *= damp * clip(t[i] / 0.002, 0, 1) * vg;
        }
        x = softclip(scaled(x, 0.7), p.f("drive"));
        return pan(scaled(x, p.f("volume") * 0.45), 0.0);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        if (p.s("wah") != "off")
            x = wah(x, p.s("wah"), p.f("wah_rate"), p.f("wah_depth"), p.f("wah_center"), p.f("wah_q"), ctx.sr);
        if (p.s("trem_mode") != "off") x = tremolo(x, p.f("trem_rate"), p.f("trem_depth"), p.s("trem_mode"), ctx.sr);
        return chorus(x, 0.7, 2.5, 9.0, p.f("chorus") * 0.8, ctx.sr);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(CoilSnake, make_coilsnake)

}  // namespace pmg::dsp
