// AMPSTACK - guitar amplifier with a pedalboard; TREMOLAB - the tremolo engine; WAHLAB - the wah engine
// (port of pmg_dsp/plugins/ampstack.py; the DSP is in fxlab.cpp). AmpStack's chain: gate -> compressor -> wah ->
// drive pedal -> amplifier -> modulation -> delay -> reverb.
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

namespace pmg::dsp {
namespace {

using namespace kit;

std::vector<std::string> with_off(std::vector<std::string> v) {
    v.insert(v.begin(), "off");
    return v;
}

double abs_percentile(const Stereo& x, double q) {
    Vec a;
    a.reserve(x.size() * 2);
    for (size_t i = 0; i < x.size(); ++i) { a.push_back(std::fabs(x.l[i])); a.push_back(std::fabs(x.r[i])); }
    return a.empty() ? 0.0 : percentile(std::move(a), q);
}

class AmpStack final : public Effect {
public:
    AmpStack() {
        name = "ampstack";
        label = "AmpStack";
        style = "guitar amplifier + pedalboard (amp sim with stomp boxes)";
        description = "guitar amp with effects: gate, compressor, wah, drive pedal (boost / overdrive / distortion / "
                      "fuzz / octave), 5 amp models with tone stack and cabinet, modulation, delay, reverb";
        roles = {"lead", "comp", "bass", "band"};
        params = {
            P_float("gate", 0.2, 0, 1, "", "GATE"),
            P_float("comp", 0.2, 0, 1, "", "COMP"),
            P_enum("wah", "off", with_off(fxlab::WAH_MODES), "WAH"),
            P_float("wah_pos", 0.5, 0, 1, "", "W.PEDAL"),
            P_enum("pedal", "off", fxlab::PEDALS, "PEDAL"),
            P_float("pedal_gain", 0.5, 0, 1, "", "P.GAIN"),
            P_float("pedal_tone", 0.5, 0, 1, "", "P.TONE"),
            P_enum("amp", "crunch", fxlab::amp_names(), "AMP"),
            P_float("gain", 0.5, 0, 1, "", "GAIN"),
            P_float("bass", 0.5, 0, 1, "", "BASS"),
            P_float("mid", 0.5, 0, 1, "", "MID"),
            P_float("treble", 0.5, 0, 1, "", "TREBLE"),
            P_float("presence", 0.4, 0, 1, "", "PRES"),
            P_float("master", 0.55, 0, 1, "", "MASTER"),
            P_float("sag", 0.3, 0, 1, "", "SAG"),
            P_enum("cab", "2x12", with_off(fxlab::cab_names()), "CAB"),
            P_float("mic", 0.5, 0, 1, "", "MIC", false, "microphone: dark (edge) .. bright (cap)"),
            P_enum("mod", "off", fxlab::MODS, "MOD"),
            P_float("mod_rate", 0.8, 0.05, 10, "Hz", "M.RATE", true),
            P_float("mod_depth", 0.5, 0, 1, "", "M.DEPTH"),
            P_enum("delay", "off", fxlab::DELAYS, "DELAY"),
            P_enum("delay_time", "1/8d", {"1/16", "1/8", "1/8d", "1/4", "1/4d", "1/2"}, "D.TIME"),
            P_float("delay_fb", 0.35, 0, 0.9, "", "D.FDBK"),
            P_float("delay_mix", 0.25, 0, 1, "", "D.MIX"),
            P_enum("reverb", "spring", fxlab::REVERBS, "REVERB"),
            P_float("reverb_mix", 0.18, 0, 1, "", "R.MIX"),
            P_float("input", 0.5, 0, 1, "", "INPUT", false, "trim into the amp (0.5 = as it comes)"),
            P_float("mix", 1.0, 0, 1, "", "MIX"),
            P_float("level", 0.7, 0, 1, "", "LEVEL"),
        };
        presets = {
            {"Blues Crunch", {}},
            {"Clean Sparkle", {{"amp", "clean"}, {"gain", 0.45}, {"treble", 0.65}, {"presence", 0.55}, {"comp", 0.4},
                               {"mod", "chorus"}, {"mod_depth", 0.4}, {"reverb", "plate"}, {"reverb_mix", 0.22},
                               {"cab", "2x12"}}},
            {"Edge of Breakup", {{"amp", "clean"}, {"gain", 0.85}, {"pedal", "boost"}, {"pedal_gain", 0.4},
                                 {"reverb_mix", 0.2}}},
            {"British Stack", {{"amp", "crunch"}, {"gain", 0.75}, {"cab", "4x12"}, {"mid", 0.65}, {"presence", 0.55},
                               {"reverb", "room"}, {"reverb_mix", 0.12}}},
            {"Singing Lead", {{"amp", "lead"}, {"gain", 0.7}, {"mid", 0.72}, {"treble", 0.42}, {"cab", "1x12"},
                              {"delay", "tape"}, {"delay_time", "1/4"}, {"delay_mix", 0.22}, {"reverb", "plate"},
                              {"reverb_mix", 0.2}, {"comp", 0.3}}},
            {"Funk Wah Clean", {{"amp", "clean"}, {"gain", 0.4}, {"wah", "auto_up"}, {"comp", 0.5},
                                {"reverb_mix", 0.1}, {"treble", 0.6}}},
            {"Wacka Wah", {{"amp", "crunch"}, {"gain", 0.45}, {"wah", "rock"}, {"reverb_mix", 0.1}}},
            {"Fuzz Face-Melter", {{"pedal", "fuzz"}, {"pedal_gain", 0.7}, {"amp", "crunch"}, {"gain", 0.4},
                                  {"cab", "4x12"}, {"reverb", "room"}}},
            {"Octave Fuzz", {{"pedal", "octave"}, {"pedal_gain", 0.6}, {"amp", "crunch"}, {"gain", 0.5}}},
            {"Metal Tight", {{"amp", "high"}, {"gain", 0.72}, {"gate", 0.6}, {"pedal", "overdrive"},
                             {"pedal_gain", 0.25}, {"bass", 0.6}, {"mid", 0.35}, {"treble", 0.6}, {"cab", "4x12"},
                             {"reverb", "off"}}},
            {"Surf Spring", {{"amp", "clean"}, {"gain", 0.5}, {"reverb", "spring"}, {"reverb_mix", 0.45},
                             {"mod", "tremolo"}, {"mod_rate", 5.5}, {"mod_depth", 0.5}, {"treble", 0.65}}},
            {"Shoegaze Wash", {{"amp", "crunch"}, {"gain", 0.6}, {"pedal", "distortion"}, {"pedal_gain", 0.5},
                               {"mod", "flanger"}, {"mod_rate", 0.25}, {"delay", "digital"}, {"delay_mix", 0.4},
                               {"delay_fb", 0.55}, {"reverb", "hall"}, {"reverb_mix", 0.5}}},
            {"Phaser Soul", {{"amp", "clean"}, {"gain", 0.5}, {"mod", "phaser"}, {"mod_rate", 0.5},
                             {"mod_depth", 0.7}, {"reverb", "plate"}, {"reverb_mix", 0.15}}},
            {"Slapback Rockabilly", {{"amp", "crunch"}, {"gain", 0.35}, {"delay", "slap"}, {"delay_mix", 0.35},
                                     {"treble", 0.6}, {"cab", "1x12"}}},
            {"Lo-fi Small Amp", {{"amp", "crunch"}, {"gain", 0.65}, {"cab", "small"}, {"mic", 0.3},
                                 {"reverb", "off"}, {"sag", 0.6}}},
            {"Bass Amp Grit", {{"amp", "bass"}, {"gain", 0.6}, {"cab", "1x15"}, {"comp", 0.5}, {"reverb", "off"},
                               {"gate", 0.0}}},
        };
    }

    Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const double pk = abs_percentile(x, 99.9) + 1e-9;   // bring any stem to instrument level first
        Stereo y = scaled(x, (0.4 / pk) * (0.25 + 1.5 * p.f("input")));
        if (p.f("gate") > 0) y = gate_noise(y, -62.0 + 30.0 * p.f("gate"), sr);
        if (p.f("comp") > 0) y = compress(y, -26.0, 1.0 + 5.0 * p.f("comp"), sr, 8.0, 150.0);
        if (p.s("wah") != "off") {
            fxlab::WahOpts w;
            w.mode = p.s("wah"); w.voice = "cry"; w.pedal = p.f("wah_pos"); w.bpm = ctx.bpm; w.sr = sr; w.t0 = ctx.t0;
            y = fxlab::wah_engine(y, w);
        }
        y = fxlab::pedal(y, p.s("pedal"), p.f("pedal_gain"), p.f("pedal_tone"), sr);
        fxlab::AmpOpts a;
        a.model = p.s("amp"); a.gain = p.f("gain"); a.bass = p.f("bass"); a.mid = p.f("mid");
        a.treble = p.f("treble"); a.presence = p.f("presence"); a.master = p.f("master"); a.sag = p.f("sag");
        a.cab = p.s("cab"); a.mic = p.f("mic"); a.sr = sr;
        y = fxlab::amplifier(y, a);
        const std::string& md = p.s("mod");
        const double rate = p.f("mod_rate"), dep = p.f("mod_depth");
        auto trem = [&](const Stereo& in, double depth, const std::string& mode) {
            fxlab::TremoloOpts t;
            t.shape = "sine"; t.sync = "free"; t.rate = rate; t.depth = depth; t.mode = mode;
            t.bpm = ctx.bpm; t.sr = sr; t.t0 = ctx.t0;
            return fxlab::tremolo_engine(in, t);
        };
        if (md == "chorus") y = chorus(y, rate, 1.0 + 4.0 * dep, 10.0, 0.5, sr);
        else if (md == "flanger") y = flanger(y, rate, 1.0 + 3.0 * dep, 0.8, 0.55, 0.5, sr, ctx.t0);
        else if (md == "phaser") y = phaser(y, rate, dep, 900.0, 4, 0.4, 0.5, sr, ctx.t0);
        else if (md == "tremolo") y = trem(y, dep, "mono");
        else if (md == "vibe") y = trem(phaser(y, rate, dep, 700.0, 4, 0.2, 0.6, sr, ctx.t0), dep * 0.4, "pan");
        else if (md == "rotary") y = rotary(y, rate > 2.0 ? "fast" : "slow", dep, sr);
        const std::string& dl = p.s("delay");
        if (dl != "off" && p.f("delay_mix") > 0) {
            const double tm = dl == "slap" ? 0.11 : DIVISIONS.at(p.s("delay_time")) * ctx.spb();
            const double fb = dl == "slap" ? 0.0 : p.f("delay_fb");
            y = delay(y, tm, fb, p.f("delay_mix") * 0.6, dl == "digital", sr, dl == "tape" ? 0.6 : 0.2);
        }
        y = fxlab::amp_reverb(y, p.s("reverb"), p.f("reverb_mix"), sr);
        const double ref = rms(x), got = rms(y);
        if (got > 1e-9) y *= std::min(20.0, ref / got);   // the amp'd sound as loud as what went in
        const double mix = p.f("mix"), g = mix * (0.3 + p.f("level"));
        Stereo out = scaled(x, 1.0 - mix);
        axpy(out, y, g);
        return out;
    }
};

class TremoLab final : public Effect {
public:
    TremoLab() {
        name = "tremolab";
        label = "TremoLab";
        style = "tremolo engine (mono / pan / harmonic / chop, tempo sync)";
        description = "tremolo engine: 7 LFO shapes, free or tempo-synced, mono / auto-pan / harmonic (lows vs highs) "
                      "/ chop gate, stereo phase, skew, edge smoothing, playing-follows-speed";
        roles = {"comp", "lead", "pad", "band", "vocals"};
        params = {
            P_enum("mode", "mono", fxlab::TREM_MODES, "MODE"),
            P_enum("shape", "sine", fxlab::TREM_SHAPES, "SHAPE"),
            P_enum("sync", "free", fxlab::SYNC, "SYNC"),
            P_float("rate", 5.0, 0.1, 20, "Hz", "RATE", true),
            P_float("depth", 0.6, 0, 1, "", "DEPTH"),
            P_float("phase", 180.0, 0, 180, "deg", "PHASE", false, "pan mode: left vs right"),
            P_float("skew", 0.0, -1, 1, "", "SKEW", false, "leans the wave early or late"),
            P_float("smooth", 0.3, 0, 1, "", "SMOOTH", false, "rounds the edges of square / ramp / random"),
            P_float("follow", 0.0, 0, 1, "", "FOLLOW", false, "louder playing speeds the tremolo up"),
            P_float("xover", 700.0, 200, 3000, "Hz", "X-OVER", true, "harmonic mode's split"),
            P_float("mix", 1.0, 0, 1, "", "MIX"),
        };
        presets = {
            {"Classic Amp Trem", {}},
            {"Synced Eighths", {{"sync", "1/8"}, {"depth", 0.75}, {"shape", "triangle"}}},
            {"Auto-Pan Wide", {{"mode", "pan"}, {"rate", 1.2}, {"depth", 0.8}}},
            {"Brown Harmonic", {{"mode", "harmonic"}, {"rate", 4.2}, {"depth", 0.85}}},
            {"Helicopter Chop", {{"mode", "chop"}, {"sync", "1/16"}, {"depth", 1.0}, {"smooth", 0.1}}},
            {"Triplet Stutter", {{"mode", "chop"}, {"sync", "1/8t"}, {"depth", 0.9}, {"smooth", 0.25}}},
            {"Random Flutter", {{"shape", "random"}, {"sync", "1/16"}, {"depth", 0.6}, {"smooth", 0.5}}},
            {"Heartbeat", {{"shape", "heartbeat"}, {"sync", "1/4"}, {"depth", 0.9}}},
            {"Touch Speed", {{"follow", 0.8}, {"rate", 3.0}, {"depth", 0.6}}},
            {"Slow Swell Pan", {{"mode", "pan"}, {"sync", "1/2"}, {"shape", "sine"}, {"depth", 0.6}, {"phase", 120.0}}},
        };
    }
    Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const override {
        fxlab::TremoloOpts t;
        t.shape = p.s("shape"); t.sync = p.s("sync"); t.rate = p.f("rate"); t.depth = p.f("depth");
        t.mode = p.s("mode"); t.phase = p.f("phase"); t.smooth = p.f("smooth"); t.skew = p.f("skew");
        t.follow = p.f("follow"); t.bpm = ctx.bpm; t.sr = ctx.sr; t.t0 = ctx.t0;
        t.seed = ctx.seed ? *ctx.seed : ctx.rng.integers(0, 1 << 30);
        t.xover = p.f("xover");
        const Stereo y = fxlab::tremolo_engine(x, t);
        Stereo out = scaled(x, 1.0 - p.f("mix"));
        axpy(out, y, p.f("mix"));
        return out;
    }
};

class WahLab final : public Effect {
public:
    WahLab() {
        name = "wahlab";
        label = "WahLab";
        style = "wah engine (auto / LFO / pedal / rocking / talking wah)";
        description = "wah engine: envelope up / down, synced LFO, fixed pedal, foot rocking on the beat, talking "
                      "vowel wah; 4 voicings (cry, funk, bass, vowel), range, Q, sensitivity, drive";
        roles = {"comp", "lead", "bass", "band"};
        std::vector<std::string> voices;
        for (const auto& [k, _] : fxlab::WAH_VOICES) voices.push_back(k);
        params = {
            P_enum("mode", "auto_up", fxlab::WAH_MODES, "MODE"),
            P_enum("voice", "cry", voices, "VOICE"),
            P_float("lo", 380.0, 80, 1200, "Hz", "HEEL", true),
            P_float("hi", 2200.0, 600, 5000, "Hz", "TOE", true),
            P_float("q", 0.6, 0, 1, "", "Q"),
            P_float("sens", 0.7, 0, 1, "", "SENS"),
            P_float("attack", 0.01, 0.002, 0.2, "s", "ATTACK", true),
            P_float("decay", 0.2, 0.03, 1.5, "s", "DECAY", true),
            P_enum("sync", "1/8", fxlab::SYNC, "SYNC"),
            P_float("rate", 2.0, 0.1, 12, "Hz", "RATE", true),
            P_float("pedal", 0.5, 0, 1, "", "PEDAL"),
            P_float("drive", 0.15, 0, 1, "", "DRIVE"),
            P_float("mix", 1.0, 0, 1, "", "MIX"),
        };
        presets = {
            {"Funk Auto Wah", {}},
            {"Cry Lead", {{"mode", "lfo"}, {"sync", "1/4"}, {"q", 0.75}, {"drive", 0.3}}},
            {"Wacka Sixteenths", {{"mode", "rock"}, {"sync", "1/16"}, {"voice", "funk"}, {"lo", 300.0}, {"hi", 2800.0},
                                  {"q", 0.7}}},
            {"Wacka Eighths", {{"mode", "rock"}, {"sync", "1/8"}, {"voice", "funk"}, {"lo", 300.0}, {"hi", 2800.0}}},
            {"Bass Quack", {{"voice", "bass"}, {"lo", 120.0}, {"hi", 900.0}, {"sens", 0.85}, {"q", 0.7}, {"mix", 0.8}}},
            {"Down Sweep", {{"mode", "auto_down"}, {"decay", 0.35}, {"q", 0.65}}},
            {"Cocked Wah", {{"mode", "pedal"}, {"pedal", 0.45}, {"q", 0.8}, {"drive", 0.25}}},
            {"Talking Wah", {{"mode", "talk"}, {"voice", "vowel"}, {"sync", "1/4"}, {"q", 0.7}}},
            {"Slow Vowel", {{"mode", "talk"}, {"voice", "vowel"}, {"sync", "1/2"}, {"q", 0.55}, {"mix", 0.85}}},
        };
    }
    Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const override {
        fxlab::WahOpts w;
        w.mode = p.s("mode"); w.voice = p.s("voice"); w.lo = p.f("lo"); w.hi = p.f("hi"); w.q = p.f("q");
        w.sens = p.f("sens"); w.attack = p.f("attack"); w.decay = p.f("decay"); w.sync = p.s("sync");
        w.rate = p.f("rate"); w.pedal = p.f("pedal"); w.drive = p.f("drive"); w.mix = p.f("mix");
        w.bpm = ctx.bpm; w.sr = ctx.sr; w.t0 = ctx.t0;
        return fxlab::wah_engine(x, w);
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(AmpStack, make_ampstack)
PMG_PLUGIN_FACTORY(TremoLab, make_tremolab)
PMG_PLUGIN_FACTORY(WahLab, make_wahlab)

}  // namespace pmg::dsp
