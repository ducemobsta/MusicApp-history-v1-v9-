// WHEELHOUSE - nine-drawbar tonewheel organ with percussion, key click, scanner vibrato/chorus, drive and rotary
// speaker (port of pmg_dsp/plugins/wheelhouse.py).
#include "pmg/plugins/kit.h"

namespace pmg::dsp {
namespace {

using namespace kit;

const double RATIOS[9] = {0.5, 1.5, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 8.0};
const char* FEET[9] = {"16'", "5 1/3'", "8'", "4'", "2 2/3'", "2'", "1 3/5'", "1 1/3'", "1'"};
const std::map<std::string, double> VIB_MS = {{"V1", 0.25}, {"V2", 0.5}, {"V3", 0.9},
                                              {"C1", 0.25}, {"C2", 0.5}, {"C3", 0.9}};

// "888000000" -> db1..db9 plus extra settings
Params reg(const std::string& s, std::initializer_list<std::pair<const std::string, Value>> extra) {
    Params p;
    for (size_t i = 0; i < s.size() && i < 9; ++i) p["db" + std::to_string(i + 1)] = Value(double(s[i] - '0'));
    for (const auto& kv : extra) p[kv.first] = kv.second;
    return p;
}

class Wheelhouse final : public Instrument {
public:
    Wheelhouse() {
        name = "wheelhouse";
        label = "Wheelhouse";
        style = "drawbar tonewheel organ + rotary speaker (B3/Leslie-type architecture)";
        description = "9 drawbars (0-8), percussion 2nd/3rd, key click, V1-3/C1-3 scanner vibrato, overdrive, "
                      "slow/fast rotary speaker";
        roles = {"comp", "pad", "lead"};
        const int defs[9] = {8, 8, 8, 0, 0, 0, 0, 0, 0};
        for (int i = 0; i < 9; ++i) params.push_back(P_int("db" + std::to_string(i + 1), defs[i], 0, 8, FEET[i]));
        params.insert(params.end(), {
            P_bool("perc", false, "PERC"),
            P_enum("perc_harm", "3rd", {"2nd", "3rd"}, "HARM"),
            P_enum("perc_decay", "fast", {"fast", "slow"}, "DECAY"),
            P_enum("perc_level", "normal", {"normal", "soft"}, "VOL"),
            P_float("click", 0.4, 0, 1, "", "CLICK"),
            P_float("leakage", 0.1, 0, 1, "", "LEAK"),
            P_enum("vibrato", "C3", {"off", "V1", "V2", "V3", "C1", "C2", "C3"}, "VIB/CHO"),
            P_float("drive", 0.15, 0, 1, "", "DRIVE"),
            P_float("tone", 0.6, 0, 1, "", "TONE"),
            P_enum("leslie", "slow", {"off", "slow", "fast"}, "ROTOR"),
            P_float("leslie_mix", 0.8, 0, 1, "", "ROTOR MIX"),
            P_float("volume", 0.7, 0, 1, "", "VOLUME"),
        });
        presets = {
            {"Gospel Swell", reg("888000000", {{"vibrato", "C3"}, {"leslie", "slow"}, {"drive", 0.2}})},
            {"Jazz Perc", reg("888000000", {{"perc", true}, {"perc_harm", "3rd"}, {"vibrato", "C3"},
                                            {"leslie", "off"}, {"drive", 0.05}, {"click", 0.6}})},
            {"Full Organ", reg("888888888", {{"vibrato", "C3"}, {"leslie", "fast"}, {"drive", 0.35}})},
            {"Rock Grit", reg("888600000", {{"drive", 0.6}, {"leslie", "fast"}, {"vibrato", "C2"}, {"click", 0.6}})},
            {"Ballad Soft", reg("008400000", {{"vibrato", "C1"}, {"leslie", "slow"}, {"drive", 0.0}, {"click", 0.15},
                                              {"tone", 0.4}})},
            {"Reggae Bubble", reg("008800000", {{"perc", true}, {"perc_harm", "2nd"}, {"leslie", "off"},
                                                {"vibrato", "off"}, {"drive", 0.1}})},
            {"Church Full", reg("868666656", {{"vibrato", "off"}, {"leslie", "slow"}, {"leslie_mix", 0.5},
                                              {"drive", 0.0}, {"click", 0.1}})},
            {"Blues Bite", reg("888800008", {{"perc", true}, {"perc_harm", "2nd"}, {"drive", 0.45},
                                             {"leslie", "slow"}})},
        };
    }

    double release_s(const Params&) const override { return 0.06; }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        Rng& rng = ctx.rng;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t(0.06 * sr);
        const Vec t = tvec(n, sr);
        const double f = midi_hz(pitch);
        Vec x(n, 0.0);
        double gsum = 0.0;
        for (int i = 0; i < 9; ++i) {
            const int d = p.i("db" + std::to_string(i + 1));
            if (d <= 0) continue;
            double fr = f * RATIOS[i];
            while (fr > 5900.0) fr /= 2.0;
            const double g = std::pow(10.0, -(8 - d) * 3.0 / 20.0);
            gsum += g;
            const double ph = rng.random() * 6.283;
            for (size_t k = 0; k < n; ++k) x[k] += g * std::sin(TWO_PI * fr * t[k] + ph);
        }
        if (p.f("leakage") > 0)
            for (int j = 0; j < 3; ++j) {
                const double r = RATIOS[rng.integers(0, 9)];
                for (size_t k = 0; k < n; ++k) x[k] += 0.012 * p.f("leakage") * std::sin(TWO_PI * f * r * 1.0003 * t[k]);
            }
        for (auto& v : x) v /= 0.8 + 0.45 * gsum;
        if (p.b("perc")) {
            const double h = p.s("perc_harm") == "2nd" ? 2.0 : 3.0;
            const double tau = p.s("perc_decay") == "fast" ? 0.25 : 0.9;
            const double lvl = p.s("perc_level") == "normal" ? 0.6 : 0.3;
            for (size_t k = 0; k < n; ++k) x[k] += lvl * std::sin(TWO_PI * f * h * t[k]) * std::exp(-t[k] / tau);
        }
        mul(x, adsr(n, n_on, 0.004, 1.0, 1.0, 0.012, sr));
        if (p.f("click") > 0) {
            const size_t m = std::min(n, size_t(0.005 * sr));
            for (size_t s0 : {size_t(0), std::min(n_on, n - m)}) {
                const Vec burst = rng.uniform_vec(m, -1, 1);
                for (size_t k = 0; k < m && s0 + k < n; ++k)
                    x[s0 + k] += burst[k] * std::exp(-double(k) / (0.0012 * sr)) * p.f("click") * 0.12;
            }
        }
        return pan(scaled(x, (0.55 + 0.45 * vel / 127.0) * 0.5), 0.0);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const std::string& vib = p.s("vibrato");
        if (vib != "off") {
            const double ms = VIB_MS.at(vib);
            const Vec d = gen(x.size(), [&](size_t i) {
                return (0.6 + ms * 0.5 * (1.0 + std::sin(TWO_PI * 6.9 * double(i) / sr))) * sr / 1000.0;
            });
            for (int c = 0; c < 2; ++c) {
                const Vec wet = frac_read(x.ch(c), d);
                Vec& ch = x.ch(c);
                for (size_t i = 0; i < ch.size(); ++i) ch[i] = vib[0] == 'V' ? wet[i] : 0.5 * (ch[i] + wet[i]);
            }
        }
        x = tv_filter(x, 1800.0 * std::pow(2.0, p.f("tone") * 3.2), 0.0, "lp12", sr);
        x = softclip(scaled(std::move(x), 1.0 + p.f("drive") * 1.5), p.f("drive"));
        if (p.s("leslie") != "off") x = rotary(x, p.s("leslie"), p.f("leslie_mix"), sr);
        return scaled(std::move(x), p.f("volume"));
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Wheelhouse, make_wheelhouse)

}  // namespace pmg::dsp
