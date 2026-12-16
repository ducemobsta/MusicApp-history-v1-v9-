// NEBULA - ROM-style layer workstation: categorised patches, 4 synthesized 'ROM' layers, macros, arp, trance gate,
// FX (port of pmg_dsp/plugins/nebula.py).
#include "pmg/plugins/kit.h"

namespace pmg::dsp {
namespace {

using namespace kit;

const std::vector<std::string> LAYERS = {"off",   "supersaw", "hollow", "glass", "choir", "fm",
                                         "sub",   "air",      "strings", "pluck", "keys",  "bell"};
const std::vector<std::pair<std::string, std::vector<int>>> ARP = {
    {"up", {0, 7, 12, 19}}, {"updown", {0, 7, 12, 19, 12, 7}}, {"octave", {0, 12}}, {"fifths", {0, 7}},
    {"triad", {0, 4, 7, 12}}, {"minor", {0, 3, 7, 12}}};

Stereo layer(const std::string& kind, double f, size_t n, int sr, Rng& rng, double det, double spread) {
    const Vec t = tvec(n, sr);
    if (kind == "supersaw") return scaled(unison("saw", f, n, 7, det * 40, spread, sr, rng), 0.8);
    if (kind == "hollow") return scaled(unison("square", f, n, 3, det * 20, spread, sr, rng), 0.7);
    if (kind == "strings") {
        const Vec fv = gen(n, [&](size_t i) {
            return f * std::pow(2.0, 0.06 * std::sin(TWO_PI * 5.2 * t[i]) * clip(t[i] / 0.4, 0, 1) / 12.0);
        });
        return scaled(tv_filter(unison("saw", fv, n, 5, det * 18, spread, sr, rng), 4500.0, 0.0, "lp12", sr), 0.8);
    }
    if (kind == "choir") {
        const Stereo x = unison("saw", f, n, 5, det * 25, spread, sr, rng);
        const Resp formants = [](double fr) {
            return filter_resp(fr, 650, 0.55, "bp") * 1.0 + filter_resp(fr, 1080, 0.55, "bp") * 0.7 +
                   filter_resp(fr, 2650, 0.55, "bp") * 0.35;
        };
        return scaled(static_filter(x, formants, sr), 1.4);
    }
    if (kind == "pluck") {
        const Stereo x = unison("saw", f, n, 3, det * 15, spread, sr, rng);
        const Vec cut = gen(n, [&](size_t i) { return f + f * std::pow(2.0, 6.0 * std::exp(-t[i] * 14.0)); });
        return scaled(tv_filter(x, cut, 0.2, "lp24", sr), 0.9);
    }
    if (kind == "air") {
        Stereo x(rng.uniform_vec(n, -1, 1), rng.uniform_vec(n, -1, 1));
        return scaled(tv_filter(x, 4000.0, 0.0, "hp12", sr), 0.3);
    }
    Vec mono;
    if (kind == "glass") {
        const double parts[5][2] = {{1, 1}, {2.0, .5}, {3.01, .3}, {4.2, .2}, {5.4, .12}};
        mono = zeros(n);
        for (int k = 0; k < 5; ++k) {
            const double r = parts[k][0], a = parts[k][1];
            if (f * r >= sr * 0.45) continue;
            const double ph = rng.random() * 6.28;
            for (size_t i = 0; i < n; ++i)
                mono[i] += a * std::sin(TWO_PI * f * r * t[i] + ph) * std::exp(-t[i] * (0.4 + k * 1.2));
        }
    } else if (kind == "fm") {
        mono = gen(n, [&](size_t i) {
            const double idx = 2.5 * std::exp(-t[i] * 3.0) + 0.6;
            return std::sin(TWO_PI * f * t[i] + idx * std::sin(TWO_PI * 2 * f * t[i]));
        });
    } else if (kind == "keys") {
        mono = gen(n, [&](size_t i) {
            const double idx = 1.6 * std::exp(-t[i] * 4.0) + 0.2;
            return std::sin(TWO_PI * f * t[i] + idx * std::sin(TWO_PI * f * t[i])) * std::exp(-t[i] * 1.2);
        });
    } else if (kind == "bell") {
        const double parts[4][3] = {{1, 1, 1.0}, {2.76, .5, 2.0}, {5.4, .3, 3.5}, {8.93, .2, 5.0}};
        mono = zeros(n);
        for (const auto& pr : parts) {
            if (f * pr[0] >= sr * 0.45) continue;
            for (size_t i = 0; i < n; ++i) mono[i] += pr[1] * std::sin(TWO_PI * f * pr[0] * t[i]) * std::exp(-t[i] * pr[2]);
        }
    } else if (kind == "sub") {
        mono = gen(n, [&](size_t i) { return std::sin(TWO_PI * f * t[i]); });
    }
    if (mono.empty()) return Stereo(n);
    return pan(scaled(mono, 0.6), 0.0);
}

void layer_params(std::vector<Param>& ps, int i, const std::string& kind, double level, int oct) {
    const std::string k = std::to_string(i);
    ps.push_back(P_enum("l" + k + "_type", kind, LAYERS, "LAYER " + k));
    ps.push_back(P_float("l" + k + "_level", level, 0, 1, "", "LVL"));
    ps.push_back(P_int("l" + k + "_oct", oct, -2, 2, "OCT"));
}

std::vector<std::string> keys_of_gate_patterns() {
    std::vector<std::string> v;
    for (const auto& [k, _] : GATE_PATTERNS) v.push_back(k);
    return v;
}

class Nebula final : public Instrument {
public:
    Nebula() {
        name = "nebula";
        label = "Nebula";
        style = "ROM-layer preset workstation (reFX Nexus-type architecture)";
        description = "categorised preset browser over 4 synthesized ROM layers (supersaw, choir, glass, fm, keys, "
                      "bell, strings, pluck, sub, air...), macro knobs, arpeggiator, host-synced trance gate, "
                      "delay/reverb";
        roles = {"lead", "pad", "comp", "bass"};
        layer_params(params, 1, "supersaw", 0.8, 0);
        layer_params(params, 2, "hollow", 0.4, 0);
        layer_params(params, 3, "sub", 0.0, -1);
        layer_params(params, 4, "air", 0.0, 0);
        std::vector<std::string> arp_opts = {"off"};
        for (const auto& [k, _] : ARP) arp_opts.push_back(k);
        arp_opts.push_back("random");
        params.insert(params.end(), {
            P_float("detune", 0.4, 0, 1, "", "DETUNE"),
            P_float("spread", 0.8, 0, 1, "", "WIDTH"),
            P_float("cutoff", 8000.0, 60, 18000, "Hz", "CUTOFF", true),
            P_float("reso", 0.1, 0, 1, "", "RESO"),
            P_float("f_env", 0.2, 0, 1, "", "F.ENV"),
            P_float("f_decay", 0.5, 0.02, 6, "s", "F.DEC", true),
            P_float("attack", 0.005, 0.001, 5, "s", "ATTACK", true),
            P_float("decay", 0.6, 0.01, 8, "s", "DECAY", true),
            P_float("sustain", 0.8, 0, 1, "", "SUSTAIN"),
            P_float("release", 0.4, 0.01, 8, "s", "RELEASE", true),
            P_enum("arp", "off", arp_opts, "ARP"),
            P_enum("arp_rate", "1/16", {"1/32", "1/16", "1/8", "1/4"}, "RATE"),
            P_bool("gate", false, "GATE"),
            P_enum("gate_pattern", "trance", keys_of_gate_patterns(), "PATTERN"),
            P_enum("gate_rate", "1/16", {"1/32", "1/16", "1/8"}, "RATE"),
            P_float("gate_depth", 0.85, 0, 1, "", "DEPTH"),
            P_float("chorus", 0.0, 0, 1, "", "CHORUS"),
            P_float("delay", 0.15, 0, 1, "", "DELAY"),
            P_enum("delay_time", "1/8d", {"1/16", "1/8", "1/8d", "3/16", "1/4"}, "TIME"),
            P_float("reverb", 0.25, 0, 1, "", "REVERB"),
            P_float("size", 0.6, 0, 1, "", "SIZE"),
            P_float("vel_sens", 0.5, 0, 1, "", "VEL"),
            P_float("volume", 0.75, 0, 1, "", "VOLUME"),
        });
        presets = {
            {"Lead: Hyper Lead", {{"l2_type", "supersaw"}, {"l2_oct", 1}, {"l2_level", 0.35}, {"l3_type", "sub"},
                                  {"l3_level", 0.3}, {"cutoff", 9000}, {"delay", 0.3}, {"reverb", 0.3},
                                  {"detune", 0.5}}},
            {"Pad: Nebula Choir", {{"l1_type", "choir"}, {"l1_level", 0.8}, {"l2_type", "strings"}, {"l2_level", 0.45},
                                   {"l4_type", "air"}, {"l4_level", 0.25}, {"attack", 0.9}, {"decay", 2.5},
                                   {"sustain", 0.9}, {"release", 2.0}, {"cutoff", 5000}, {"reverb", 0.5},
                                   {"size", 0.85}, {"chorus", 0.3}}},
            {"Pluck: Star Pluck", {{"l1_type", "pluck"}, {"l2_type", "glass"}, {"l2_level", 0.35}, {"l2_oct", 1},
                                   {"decay", 0.4}, {"sustain", 0.0}, {"release", 0.25}, {"delay", 0.35},
                                   {"delay_time", "3/16"}}},
            {"Bass: Deep Sub Layer", {{"l1_type", "sub"}, {"l1_level", 0.9}, {"l1_oct", -1}, {"l2_type", "hollow"},
                                      {"l2_level", 0.35}, {"l2_oct", -1}, {"cutoff", 900}, {"f_env", 0.35},
                                      {"f_decay", 0.2}, {"release", 0.12}, {"reverb", 0.0}, {"delay", 0.0},
                                      {"detune", 0.15}, {"spread", 0.2}}},
            {"Keys: Glass Piano", {{"l1_type", "keys"}, {"l1_level", 0.8}, {"l2_type", "glass"}, {"l2_level", 0.3},
                                   {"decay", 2.5}, {"sustain", 0.0}, {"release", 0.6}, {"reverb", 0.35},
                                   {"chorus", 0.2}}},
            {"Seq: Gated Saw", {{"l1_type", "supersaw"}, {"l2_type", "hollow"}, {"l2_level", 0.3}, {"attack", 0.01},
                                {"sustain", 1.0}, {"decay", 1.0}, {"release", 0.6}, {"gate", true},
                                {"gate_pattern", "trance"}, {"cutoff", 4200}, {"reso", 0.2}, {"reverb", 0.3}}},
            {"Arp: Crystal Arp", {{"l1_type", "bell"}, {"l1_level", 0.7}, {"l2_type", "pluck"}, {"l2_level", 0.4},
                                  {"arp", "updown"}, {"arp_rate", "1/16"}, {"decay", 0.3}, {"sustain", 0.0},
                                  {"release", 0.3}, {"delay", 0.3}, {"reverb", 0.35}}},
            {"Strings: Silk Strings", {{"l1_type", "strings"}, {"l1_level", 0.85}, {"l2_type", "choir"},
                                       {"l2_level", 0.2}, {"attack", 0.35}, {"release", 1.0}, {"cutoff", 6000},
                                       {"reverb", 0.45}, {"size", 0.8}}},
            {"Bell: Night Bells", {{"l1_type", "bell"}, {"l1_level", 0.8}, {"l2_type", "fm"}, {"l2_level", 0.25},
                                   {"l2_oct", 1}, {"decay", 3.0}, {"sustain", 0.0}, {"release", 1.5},
                                   {"reverb", 0.5}}},
            {"Pad: Pumping Pad", {{"l1_type", "supersaw"}, {"l2_type", "strings"}, {"l2_level", 0.5},
                                  {"attack", 0.2}, {"release", 0.8}, {"gate", true}, {"gate_pattern", "pump"},
                                  {"gate_rate", "1/16"}, {"gate_depth", 0.7}, {"cutoff", 3600}, {"reverb", 0.4}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release"); }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        if (p.s("arp") == "off") return scaled(tone(pitch, dur, vel, p, ctx, p.f("release")), p.f("volume") * 0.5);
        const int sr = ctx.sr;
        const double step = DIVISIONS.at(p.s("arp_rate")) * ctx.spb();
        const int k = std::max(1, std::min(256, int(std::ceil(dur / step))));
        const size_t n = size_t((dur + p.f("release")) * sr) + size_t(0.02 * sr);
        Stereo out(n);
        const std::vector<int>* seq = nullptr;
        for (const auto& [nm, s] : ARP)
            if (nm == p.s("arp")) seq = &s;
        std::map<int, Stereo> sub;
        const double rel = std::min(p.f("release"), 0.15);
        static const std::vector<int> rnd = {0, 7, 12, 19, 24};
        for (int i = 0; i < k; ++i) {
            int off = seq ? (*seq)[size_t(i) % seq->size()] : ctx.rng.choice(rnd);
            if (pitch + off > 120) off -= 12 * ((pitch + off - 108) / 12 + 1);
            auto it = sub.find(off);
            if (it == sub.end()) it = sub.emplace(off, tone(pitch + off, step * 0.85, vel, p, ctx, rel)).first;
            const size_t s0 = size_t(i * step * sr);
            if (s0 < n) out.add_at(it->second, s0);
        }
        return scaled(std::move(out), p.f("volume") * 0.5);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        if (p.b("gate"))
            x = gate(x, GATE_PATTERNS.at(p.s("gate_pattern")), DIVISIONS.at(p.s("gate_rate")), p.f("gate_depth"),
                     ctx.bpm, 4.0, ctx.sr, ctx.t0);
        x = chorus(x, 0.5, 3.0, 12.0, p.f("chorus") * 0.8, ctx.sr);
        x = delay(x, DIVISIONS.at(p.s("delay_time")) * ctx.spb(), 0.35, p.f("delay"), true, ctx.sr);
        return reverb(x, p.f("size"), p.f("reverb"), 0.45, ctx.sr);
    }

private:
    Stereo tone(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx, double rel) const {
        const int sr = ctx.sr;
        const size_t n_on = size_t(dur * sr);
        const size_t n = n_on + size_t(rel * sr) + size_t(0.01 * sr);
        const double f = midi_hz(pitch);
        Stereo sig(n);
        for (int i = 1; i <= 4; ++i) {
            const std::string k = "l" + std::to_string(i);
            const std::string& kind = p.s(k + "_type");
            const double lvl = p.f(k + "_level");
            if (kind != "off" && lvl > 0)
                axpy(sig, layer(kind, f * std::pow(2.0, p.i(k + "_oct")), n, sr, ctx.rng, p.f("detune"),
                                p.f("spread")), lvl);
        }
        const Vec t = tvec(n, sr);
        const double fe = p.f("f_env"), fd = p.f("f_decay"), co = p.f("cutoff");
        const Vec cut = gen(n, [&](size_t i) {
            return co * std::pow(2.0, fe * 6.0 * std::exp(-t[i] / fd) + (pitch - 60) / 24.0);
        });
        sig = tv_filter(sig, cut, p.f("reso"), "lp24", sr);
        Vec amp = adsr(n, n_on, p.f("attack"), p.f("decay"), p.f("sustain"), rel, sr);
        const double vg = vel_gain(vel, p.f("vel_sens"));
        for (auto& a : amp) a *= vg;
        mul(sig, amp);
        return sig;
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Nebula, make_nebula)

}  // namespace pmg::dsp
