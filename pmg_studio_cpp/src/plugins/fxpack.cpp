// Stand-alone effects usable on any part: rotary speaker, auto/LFO wah, host-synced trance gate
// (port of pmg_dsp/plugins/fxpack.py).
#include "pmg/plugins/kit.h"

namespace pmg::dsp {
namespace {

std::vector<std::string> gate_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : GATE_PATTERNS) v.push_back(k);
    return v;
}

class Rotary final : public Effect {
public:
    Rotary() {
        name = "rotary";
        label = "Rotary";
        style = "rotating speaker cabinet";
        description = "two-rotor rotating speaker (horn + drum) with slow/fast speeds; put it after organ or EP parts";
        roles = {"comp", "pad", "lead"};
        params = {P_enum("speed", "slow", {"slow", "fast"}, "SPEED"), P_float("drive", 0.1, 0, 1, "", "DRIVE"),
                  P_float("mix", 0.8, 0, 1, "", "MIX")};
        presets = {{"Chorale", {{"speed", "slow"}}},
                   {"Tremolo", {{"speed", "fast"}}},
                   {"Dirty Fast", {{"speed", "fast"}, {"drive", 0.5}}}};
    }
    Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const override {
        return rotary(softclip(x, p.f("drive")), p.s("speed"), p.f("mix"), ctx.sr);
    }
};

class AutoWah final : public Effect {
public:
    AutoWah() {
        name = "autowah";
        label = "AutoWah";
        style = "envelope / LFO wah";
        description = "resonant band-pass sweep driven by playing dynamics (auto) or an LFO";
        roles = {"comp", "lead", "bass"};
        params = {P_enum("mode", "auto", {"auto", "lfo"}, "MODE"),
                  P_float("rate", 2.0, 0.1, 10, "Hz", "RATE", true),
                  P_float("depth", 0.7, 0, 1, "", "DEPTH"),
                  P_float("center", 800.0, 250, 3000, "Hz", "PEDAL", true),
                  P_float("q", 0.55, 0, 1, "", "Q"),
                  P_float("mix", 1.0, 0, 1, "", "MIX")};
        presets = {{"Funk Envelope", {}},
                   {"Slow Sweep", {{"mode", "lfo"}, {"rate", 0.5}}},
                   {"Quack", {{"q", 0.85}, {"depth", 0.9}}}};
    }
    Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const override {
        return wah(x, p.s("mode"), p.f("rate"), p.f("depth"), p.f("center"), p.f("q"), ctx.sr, p.f("mix"));
    }
};

class TranceGate final : public Effect {
public:
    TranceGate() {
        name = "trancegate";
        label = "TranceGate";
        style = "tempo-synced step gate";
        std::string pats;
        for (const auto& g : gate_names()) pats += (pats.empty() ? "" : ", ") + g;
        description = "16-step volume gate locked to the song tempo (patterns: " + pats + ")";
        roles = {"pad", "comp", "lead"};
        params = {P_enum("pattern", "trance", gate_names(), "PATTERN"),
                  P_enum("rate", "1/16", {"1/32", "1/16", "1/8", "1/4"}, "RATE"),
                  P_float("depth", 0.85, 0, 1, "", "DEPTH"),
                  P_float("smooth", 4.0, 0.5, 30, "ms", "SMOOTH")};
        presets = {{"Classic Trance", {}},
                   {"Sidechain Pump", {{"pattern", "pump"}, {"depth", 0.7}, {"smooth", 12}}},
                   {"Stutter", {{"pattern", "stutter"}, {"rate", "1/32"}}}};
    }
    Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const override {
        return gate(x, GATE_PATTERNS.at(p.s("pattern")), DIVISIONS.at(p.s("rate")), p.f("depth"), ctx.bpm,
                    p.f("smooth"), ctx.sr, ctx.t0);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(Rotary, make_rotary)
PMG_PLUGIN_FACTORY(AutoWah, make_autowah)
PMG_PLUGIN_FACTORY(TranceGate, make_trancegate)

}  // namespace pmg::dsp
