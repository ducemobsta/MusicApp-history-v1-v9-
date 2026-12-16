// ALBEDO - three-oscillator analog-style subtractive synth (3-osc / sub / noise / ring VA layout)
// (port of pmg_dsp/plugins/albedo.py).
#include "pmg/plugins/kit.h"

namespace pmg::dsp {
namespace {

using namespace kit;

const std::vector<std::string> WAVES = {"saw", "square", "pulse", "tri", "sine", "noise"};
const std::vector<std::string> FILTERS = {"lp12", "lp24", "bp", "hp12"};

void osc_params(std::vector<Param>& ps, int i, const std::string& wave, int oct, double fine, double level) {
    const std::string k = "osc" + std::to_string(i);
    ps.push_back(P_enum(k + "_wave", wave, WAVES, "WAVE"));
    ps.push_back(P_int(k + "_oct", oct, -2, 2, "OCT"));
    ps.push_back(P_int(k + "_semi", 0, -12, 12, "SEMI"));
    ps.push_back(P_float(k + "_fine", fine, -50, 50, "ct", "FINE"));
    ps.push_back(P_float(k + "_level", level, 0, 1, "", "LEVEL"));
}

class Albedo final : public Instrument {
public:
    Albedo() {
        name = "albedo";
        label = "Albedo";
        style = "3-oscillator analog-style VA (LinPlug Albino-type architecture)";
        description = "3 oscillators + sub + noise + ring mod, multimode resonant filter with its own envelope, LFO, "
                      "drive";
        roles = {"bass", "lead", "pad", "comp"};
        osc_params(params, 1, "saw", 0, 0.0, 0.8);
        osc_params(params, 2, "saw", 0, 7.0, 0.6);
        osc_params(params, 3, "square", -1, 0.0, 0.0);
        params.insert(params.end(), {
            P_float("pw", 0.5, 0.05, 0.95, "", "PW"),
            P_float("sub", 0.0, 0, 1, "", "SUB"),
            P_float("noise", 0.0, 0, 1, "", "NOISE"),
            P_float("ring", 0.0, 0, 1, "", "RING"),
            P_float("spread", 0.3, 0, 1, "", "SPREAD"),
            P_enum("filter", "lp24", FILTERS, "TYPE"),
            P_float("cutoff", 2400.0, 40, 18000, "Hz", "CUTOFF", true),
            P_float("reso", 0.2, 0, 1, "", "RESO"),
            P_float("env_amt", 0.4, -1, 1, "", "ENV"),
            P_float("keytrack", 0.5, 0, 1, "", "KEY"),
            P_float("drive", 0.1, 0, 1, "", "DRIVE"),
            P_float("f_a", 0.005, 0.001, 5, "s", "A", true),
            P_float("f_d", 0.3, 0.005, 8, "s", "D", true),
            P_float("f_s", 0.3, 0, 1, "", "S"),
            P_float("f_r", 0.4, 0.005, 8, "s", "R", true),
            P_float("a_a", 0.005, 0.001, 5, "s", "A", true),
            P_float("a_d", 0.4, 0.005, 8, "s", "D", true),
            P_float("a_s", 0.8, 0, 1, "", "S"),
            P_float("a_r", 0.3, 0.005, 8, "s", "R", true),
            P_enum("lfo_wave", "sine", {"sine", "tri", "square", "s&h"}, "LFO"),
            P_float("lfo_rate", 5.0, 0.05, 20, "Hz", "RATE", true),
            P_float("lfo_pitch", 0.0, 0, 1, "", "PITCH", false, "vibrato depth, 1 = +-1 semitone"),
            P_float("lfo_cutoff", 0.0, 0, 1, "", "CUT", false, "1 = +-2 octaves"),
            P_float("vel_sens", 0.6, 0, 1, "", "VEL"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        });
        presets = {
            {"Init", {}},
            {"Fat Bass", {{"osc1_oct", -1}, {"osc2_oct", -1}, {"osc2_fine", -9}, {"osc3_wave", "sine"},
                          {"osc3_oct", -2}, {"osc3_level", 0.7}, {"cutoff", 520}, {"reso", 0.25}, {"env_amt", 0.55},
                          {"f_d", 0.25}, {"f_s", 0.1}, {"a_s", 0.9}, {"a_r", 0.12}, {"drive", 0.35},
                          {"spread", 0.1}}},
            {"Acid Line", {{"osc1_wave", "saw"}, {"osc2_level", 0.0}, {"osc1_oct", -1}, {"filter", "lp24"},
                           {"cutoff", 330}, {"reso", 0.82}, {"env_amt", 0.8}, {"f_d", 0.18}, {"f_s", 0.0},
                           {"a_s", 0.7}, {"a_r", 0.08}, {"drive", 0.5}}},
            {"Glass Lead", {{"osc1_wave", "pulse"}, {"pw", 0.3}, {"osc2_wave", "saw"}, {"osc2_oct", 1},
                            {"osc2_level", 0.35}, {"cutoff", 3800}, {"reso", 0.3}, {"env_amt", 0.25},
                            {"lfo_pitch", 0.18}, {"lfo_rate", 5.5}, {"a_a", 0.01}, {"a_r", 0.35}}},
            {"Albedo Brass", {{"osc2_fine", 11}, {"cutoff", 900}, {"env_amt", 0.6}, {"f_a", 0.06}, {"f_d", 0.5},
                              {"f_s", 0.45}, {"a_a", 0.04}, {"reso", 0.1}, {"spread", 0.5}}},
            {"Soft Pad", {{"osc1_wave", "tri"}, {"osc2_wave", "saw"}, {"osc2_fine", 12}, {"osc3_wave", "sine"},
                          {"osc3_level", 0.4}, {"osc3_oct", 0}, {"cutoff", 1800}, {"env_amt", 0.2}, {"f_a", 1.2},
                          {"f_d", 2.0}, {"a_a", 0.9}, {"a_d", 2.0}, {"a_s", 0.9}, {"a_r", 1.6},
                          {"lfo_cutoff", 0.15}, {"lfo_rate", 0.3}, {"spread", 0.9}}},
            {"Pluck Arp", {{"osc2_oct", 1}, {"osc2_level", 0.3}, {"cutoff", 700}, {"env_amt", 0.75}, {"f_d", 0.16},
                           {"f_s", 0.0}, {"a_d", 0.35}, {"a_s", 0.0}, {"a_r", 0.2}, {"reso", 0.35}}},
            {"Ring Bells", {{"osc1_wave", "sine"}, {"osc2_wave", "sine"}, {"osc2_semi", 7}, {"osc2_oct", 1},
                            {"osc2_fine", 3}, {"ring", 0.8}, {"osc1_level", 0.4}, {"osc2_level", 0.3},
                            {"cutoff", 9000}, {"env_amt", 0.0}, {"a_d", 1.6}, {"a_s", 0.0}, {"a_r", 1.2},
                            {"spread", 0.6}}},
            {"Square Hook", {{"osc1_wave", "square"}, {"osc2_wave", "square"}, {"osc2_oct", -1},
                             {"osc2_level", 0.4}, {"cutoff", 2600}, {"reso", 0.15}, {"env_amt", 0.3}, {"f_d", 0.4},
                             {"a_r", 0.2}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("a_r"); }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        Rng& rng = ctx.rng;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t(p.f("a_r") * sr) + size_t(0.01 * sr);
        const double f0 = midi_hz(pitch);
        const double ph0 = rng.random();
        const Vec mod = lfo(p.s("lfo_wave"), p.f("lfo_rate"), n, sr, rng, ph0);
        const double lp = p.f("lfo_pitch");
        const Vec fm = gen(n, [&](size_t i) { return lp > 0 ? f0 * std::pow(2.0, mod[i] * lp / 12.0) : f0; });
        Stereo sig(n);
        Vec outs[3];
        const double ring = p.f("ring"), spread = p.f("spread");
        const double pos[3] = {-1.0, 1.0, 0.0};
        for (int i = 1; i <= 3; ++i) {
            const std::string k = "osc" + std::to_string(i);
            const double lvl = p.f(k + "_level");
            if (lvl <= 0 && !(ring > 0 && i < 3)) continue;
            const double mul = std::pow(2.0, p.i(k + "_oct") + p.i(k + "_semi") / 12.0 + p.f(k + "_fine") / 1200.0);
            outs[i - 1] = osc(p.s(k + "_wave"), scaled(fm, mul), n, sr, p.f("pw"), rng);
            if (lvl > 0) axpy(sig, pan(scaled(outs[i - 1], lvl), pos[i - 1] * spread));
        }
        if (ring > 0 && !outs[0].empty() && !outs[1].empty())
            axpy(sig, pan(scaled(times(outs[0], outs[1]), ring), 0.0));
        if (p.f("sub") > 0) axpy(sig, pan(scaled(osc("sine", scaled(fm, 0.5), n, sr, 0.5, rng, 0.0), p.f("sub")), 0.0));
        if (p.f("noise") > 0) {
            const Stereo nz(rng.uniform_vec(n, -1, 1), rng.uniform_vec(n, -1, 1));
            axpy(sig, nz, p.f("noise") * 0.5);
        }
        const Vec fenv = adsr(n, n_on, p.f("f_a"), p.f("f_d"), p.f("f_s"), p.f("f_r"), sr);
        const double co = p.f("cutoff"), ea = p.f("env_amt"), kt = p.f("keytrack"), lc = p.f("lfo_cutoff");
        const Vec cut = gen(n, [&](size_t i) {
            return co * std::pow(2.0, ea * fenv[i] * 6.0 + kt * (pitch - 60) / 12.0 + mod[i] * lc * 2.0);
        });
        sig = tv_filter(sig, cut, p.f("reso"), p.s("filter"), sr);
        sig = softclip(scaled(std::move(sig), 0.6), p.f("drive"));
        Vec amp = adsr(n, n_on, p.f("a_a"), p.f("a_d"), p.f("a_s"), p.f("a_r"), sr);
        const double g = vel_gain(vel, p.f("vel_sens")) * p.f("volume") * 0.55;
        for (auto& a : amp) a *= g;
        mul(sig, amp);
        return sig;
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Albedo, make_albedo)

}  // namespace pmg::dsp
