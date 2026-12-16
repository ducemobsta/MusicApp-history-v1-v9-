// SYLPH - dual-part unison virtual-analog: two layered parts of 2 osc x 8 voices, shared filter, mod env, FX
// (port of pmg_dsp/plugins/sylph.py).
#include "pmg/plugins/kit.h"

namespace pmg::dsp {
namespace {

using namespace kit;

const std::vector<std::string> WAVES = {"saw", "square", "pulse", "tri", "sine"};
const std::vector<std::string> DIVS = {"1/16", "1/8", "1/8d", "3/16", "1/4", "1/4d"};

void part_params(std::vector<Param>& ps, const std::string& pp, bool on, int voices, double detune, int oct,
                 double mix, double level, const std::string& wave2) {
    ps.push_back(P_bool(pp + "_on", on, "ON"));
    ps.push_back(P_enum(pp + "_wave1", "saw", WAVES, "OSC 1"));
    ps.push_back(P_enum(pp + "_wave2", wave2, WAVES, "OSC 2"));
    ps.push_back(P_int(pp + "_voices", voices, 1, 8, "VOICES"));
    ps.push_back(P_float(pp + "_detune", detune, 0, 1, "", "DETUNE", false, "1 = +-50 cents across the stack"));
    ps.push_back(P_float(pp + "_spread", 0.8, 0, 1, "", "STEREO"));
    ps.push_back(P_int(pp + "_oct", oct, -2, 2, "OCT"));
    ps.push_back(P_float(pp + "_mix", mix, 0, 1, "", "O1/O2", false, "0 = osc 1 only, 1 = osc 2 only"));
    ps.push_back(P_float(pp + "_level", level, 0, 1, "", "LEVEL"));
}

class Sylph final : public Instrument {
public:
    Sylph() {
        name = "sylph";
        label = "Sylph";
        style = "dual-part supersaw VA (Sylenth1-type architecture)";
        description = "two layered parts (A/B) of 2 oscillators with up to 8 unison voices each, resonant filter, mod "
                      "envelope, LFO, chorus/delay/reverb";
        roles = {"lead", "pad", "comp", "bass"};
        part_params(params, "a", true, 7, 0.35, 0, 0.25, 0.8, "saw");
        part_params(params, "b", true, 3, 0.2, -1, 0.0, 0.45, "square");
        params.insert(params.end(), {
            P_enum("f_type", "lp24", {"lp12", "lp24", "bp", "hp12"}, "TYPE"),
            P_float("cutoff", 5200.0, 40, 18000, "Hz", "CUTOFF", true),
            P_float("reso", 0.15, 0, 1, "", "RESO"),
            P_float("drive", 0.1, 0, 1, "", "DRIVE"),
            P_float("keytrack", 0.3, 0, 1, "", "KEYTRK"),
            P_float("m_a", 0.002, 0.001, 5, "s", "A", true),
            P_float("m_d", 0.5, 0.005, 8, "s", "D", true),
            P_float("m_s", 0.2, 0, 1, "", "S"),
            P_float("m_r", 0.4, 0.005, 8, "s", "R", true),
            P_float("m_amt", 0.3, -1, 1, "", "AMOUNT", false, "mod envelope to cutoff, 1 = +5 octaves"),
            P_float("amp_a", 0.003, 0.001, 5, "s", "A", true),
            P_float("amp_d", 0.5, 0.005, 8, "s", "D", true),
            P_float("amp_s", 0.85, 0, 1, "", "S"),
            P_float("amp_r", 0.35, 0.005, 8, "s", "R", true),
            P_float("lfo_rate", 4.0, 0.05, 20, "Hz", "RATE", true),
            P_float("lfo_amt", 0.0, 0, 1, "", "CUTOFF"),
            P_float("vibrato", 0.0, 0, 1, "", "VIBRATO"),
            P_float("chorus", 0.2, 0, 1, "", "CHORUS"),
            P_float("delay", 0.15, 0, 1, "", "DELAY"),
            P_enum("delay_time", "1/8d", DIVS, "TIME"),
            P_float("delay_fb", 0.35, 0, 0.9, "", "FEEDBK"),
            P_float("reverb", 0.2, 0, 1, "", "REVERB"),
            P_float("size", 0.5, 0, 1, "", "SIZE"),
            P_float("vel_sens", 0.4, 0, 1, "", "VEL"),
            P_float("volume", 0.75, 0, 1, "", "MASTER"),
        });
        presets = {
            {"Init Supersaw", {}},
            {"Trance Lead", {{"a_voices", 8}, {"a_detune", 0.42}, {"b_on", true}, {"b_oct", 1}, {"b_wave1", "saw"},
                             {"b_voices", 4}, {"b_level", 0.3}, {"cutoff", 6800}, {"m_amt", 0.25}, {"delay", 0.28},
                             {"reverb", 0.3}, {"vibrato", 0.08}, {"amp_r", 0.3}}},
            {"Wide Pad", {{"a_voices", 6}, {"a_detune", 0.3}, {"a_mix", 0.5}, {"a_wave2", "tri"}, {"b_voices", 4},
                          {"b_oct", 0}, {"b_wave1", "pulse"}, {"b_level", 0.35}, {"cutoff", 2200}, {"m_amt", 0.15},
                          {"m_a", 1.2}, {"m_d", 3.0}, {"amp_a", 0.9}, {"amp_d", 2.5}, {"amp_s", 0.9}, {"amp_r", 1.8},
                          {"chorus", 0.5}, {"reverb", 0.45}, {"size", 0.8}, {"lfo_amt", 0.15}, {"lfo_rate", 0.25}}},
            {"Pluck Stab", {{"a_voices", 5}, {"b_on", false}, {"cutoff", 900}, {"reso", 0.25}, {"m_amt", 0.65},
                            {"m_d", 0.22}, {"m_s", 0.0}, {"amp_d", 0.32}, {"amp_s", 0.0}, {"amp_r", 0.2},
                            {"delay", 0.3}, {"delay_time", "3/16"}}},
            {"Reese Bass", {{"a_voices", 2}, {"a_detune", 0.25}, {"a_oct", -1}, {"a_spread", 0.3}, {"b_on", true},
                            {"b_oct", -2}, {"b_wave1", "sine"}, {"b_voices", 1}, {"b_level", 0.6}, {"cutoff", 850},
                            {"reso", 0.2}, {"m_amt", 0.1}, {"drive", 0.45}, {"chorus", 0.0}, {"delay", 0.0},
                            {"reverb", 0.05}, {"amp_r", 0.12}, {"lfo_amt", 0.2}, {"lfo_rate", 0.4}}},
            {"Dream Keys", {{"a_wave1", "tri"}, {"a_wave2", "saw"}, {"a_mix", 0.3}, {"a_voices", 3},
                            {"a_detune", 0.15}, {"b_wave1", "sine"}, {"b_oct", 1}, {"b_voices", 1}, {"b_level", 0.3},
                            {"cutoff", 2600}, {"m_amt", 0.35}, {"m_d", 0.8}, {"amp_d", 1.6}, {"amp_s", 0.35},
                            {"amp_r", 0.8}, {"chorus", 0.45}, {"reverb", 0.4}}},
            {"Arena Saw", {{"a_voices", 8}, {"a_detune", 0.55}, {"b_voices", 8}, {"b_detune", 0.5}, {"b_oct", 0},
                           {"b_wave1", "saw"}, {"b_level", 0.6}, {"cutoff", 9000}, {"drive", 0.3}, {"reverb", 0.35},
                           {"delay", 0.2}, {"size", 0.7}}},
            {"Hollow Square", {{"a_wave1", "square"}, {"a_wave2", "square"}, {"a_voices", 4}, {"a_detune", 0.2},
                               {"b_on", false}, {"cutoff", 2400}, {"reso", 0.3}, {"m_amt", 0.3}, {"chorus", 0.35}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("amp_r"); }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        Rng& rng = ctx.rng;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t(p.f("amp_r") * sr) + size_t(0.01 * sr);
        const double f0 = midi_hz(pitch);
        const double ph0 = rng.random();
        const Vec mod = lfo("sine", p.f("lfo_rate"), n, sr, rng, ph0);
        Vec f(n, f0);
        if (p.f("vibrato") > 0)
            for (size_t i = 0; i < n; ++i) {
                const double ramp = clip(double(i) / (0.25 * sr), 0, 1);
                f[i] = f0 * std::pow(2.0, mod[i] * ramp * p.f("vibrato") * 0.6 / 12.0);
            }
        Stereo sig(n);
        for (const char* pp : {"a", "b"}) {
            const std::string k = pp;
            if (!p.b(k + "_on") || p.f(k + "_level") <= 0) continue;
            const Vec fp = scaled(f, std::pow(2.0, p.i(k + "_oct")));
            const double det = p.f(k + "_detune") * 50.0, mix = p.f(k + "_mix");
            Stereo out(n);
            if (mix < 1.0)
                axpy(out, unison(p.s(k + "_wave1"), fp, n, p.i(k + "_voices"), det, p.f(k + "_spread"), sr, rng),
                     1 - mix);
            if (mix > 0.0)
                axpy(out, unison(p.s(k + "_wave2"), scaled(fp, std::pow(2.0, 3.0 / 1200)), n, p.i(k + "_voices"),
                                 det * 0.8, p.f(k + "_spread"), sr, rng), mix);
            axpy(sig, out, p.f(k + "_level"));
        }
        const Vec menv = adsr(n, n_on, p.f("m_a"), p.f("m_d"), p.f("m_s"), p.f("m_r"), sr);
        const double co = p.f("cutoff"), ma = p.f("m_amt"), kt = p.f("keytrack"), la = p.f("lfo_amt");
        const Vec cut = gen(n, [&](size_t i) {
            return co * std::pow(2.0, ma * menv[i] * 5.0 + kt * (pitch - 60) / 12.0 + mod[i] * la * 1.5);
        });
        sig = softclip(scaled(std::move(sig), 0.5 + p.f("drive")), p.f("drive"));
        sig = tv_filter(sig, cut, p.f("reso"), p.s("f_type"), sr);
        Vec amp = adsr(n, n_on, p.f("amp_a"), p.f("amp_d"), p.f("amp_s"), p.f("amp_r"), sr);
        const double g = vel_gain(vel, p.f("vel_sens")) * p.f("volume") * 0.45;
        for (auto& a : amp) a *= g;
        mul(sig, amp);
        return sig;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        x = chorus(x, 0.6, 3.5, 11.0, p.f("chorus") * 0.8, ctx.sr);
        x = delay(x, DIVISIONS.at(p.s("delay_time")) * ctx.spb(), p.f("delay_fb"), p.f("delay"), true, ctx.sr);
        return reverb(x, p.f("size"), p.f("reverb"), 0.5, ctx.sr);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Sylph, make_sylph)

}  // namespace pmg::dsp
