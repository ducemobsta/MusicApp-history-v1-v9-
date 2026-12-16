// VOXLYRA - lyric singing / talking voice synth (port of pmg_dsp/plugins/voxlyra.py).
//
// Sings lyrics on notes (one syllable per note, '~' melisma, '_' rest), speaks text with natural intonation and
// re-voices a recording transcribed by whisper.cpp (see voice.h). Without lyrics it sings a scat syllable, so it also
// works as a choir / vocal pad on any part.
#include "pmg/plugins/kit.h"
#include "pmg/plugins/voice.h"

namespace pmg::dsp {
namespace {

using namespace kit;
namespace V = voice;

constexpr size_t MAX_LANES = 8;

void add_panned(Stereo& out, const Vec& y, double pos, double gain = 1.0) {   // equal-power pan, in place
    const double a = (clip(pos, -1.0, 1.0) + 1.0) * (PI / 4.0);
    const double gl = std::cos(a) * std::sqrt(2.0) * gain, gr = std::sin(a) * std::sqrt(2.0) * gain;
    const size_t n = std::min(out.size(), y.size());
    for (size_t i = 0; i < n; ++i) {
        out.l[i] += y[i] * gl;
        out.r[i] += y[i] * gr;
    }
}

class VoxLyra final : public Instrument {
public:
    VoxLyra() {
        name = "voxlyra";
        label = "VoxLyra";
        style = "lyric singing synth (Vocaloid / talkbox / formant-voice family)";
        description = "sings lyrics on notes (pass lyrics with the notes; '~' holds a vowel over the next note, '_' "
                      "rests), talks text, or re-voices your recording via whisper.cpp; no lyrics = scat syllable "
                      "choir/pad. voice studio uses the bundled vowel recordings, my_voice your own profile";
        roles = {"lead", "pad", "comp"};
        params = {
            P_enum("voice", "studio", V::voice_names(), "VOICE"),
            P_enum("scat", "ah", V::scat_names(), "NO-LYRIC SYL", "syllable sung when no lyrics"),
            P_int("octave", 0, -2, 2, "OCTAVE"),
            P_float("formant", 0.0, -6, 6, "st", "FORMANT", false, "tract size: - deeper, + smaller"),
            P_float("likeness", 0.45, 0, 1, "", "LIKENESS", false, "how much recorded vowel colour"),
            P_float("tension", 0.5, 0, 1, "", "TENSION", false, "soft/breathy .. pressed/bright"),
            P_float("breath", 0.05, 0, 1, "", "BREATH"),
            P_float("vibrato", 30.0, 0, 100, "ct", "VIBRATO"),
            P_float("vib_rate", 5.5, 3, 8, "Hz", "VIB RATE"),
            P_float("vib_delay", 0.3, 0, 1.2, "s", "VIB DELAY"),
            P_float("glide", 0.08, 0, 0.4, "s", "GLIDE"),
            P_float("scoop", 0.5, 0, 2, "", "SCOOP", false, "semitones the voice slides up into fresh notes"),
            P_float("jitter", 0.3, 0, 1, "", "HUMAN"),
            P_float("consonants", 1.0, 0, 1.5, "", "DICTION"),
            P_float("attack", 0.03, 0.005, 0.5, "s", "ATTACK", true),
            P_float("release", 0.25, 0.02, 1.5, "s", "RELEASE", true),
            P_float("robot", 0.0, 0, 1, "", "ROBOT", false, "hard pitch steps + buzzy source (talkbox / T-snap)"),
            P_float("speed", 1.0, 0.5, 2, "", "TALK SPEED"),
            P_float("intonation", 1.0, 0, 2, "", "INTONATION"),
            P_int("voices", 1, 1, 6, "VOICES", "ensemble size (choir)"),
            P_float("spread", 0.4, 0, 1, "", "SPREAD"),
            P_float("chorus", 0.0, 0, 1, "", "CHORUS"),
            P_float("reverb", 0.2, 0, 1, "", "REVERB"),
            P_float("vel_sens", 0.5, 0, 1, "", "VEL"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        auto S = [](const char* s) { return Value(std::string(s)); };
        presets = {
            {"Pop Lead", {{"voice", S("studio")}, {"vibrato", 28.0}, {"glide", 0.07}, {"reverb", 0.22}}},
            {"Studio Voice", {{"voice", S("studio")}, {"likeness", 0.8}, {"vibrato", 20.0}, {"reverb", 0.12}}},
            {"My Voice", {{"voice", S("my_voice")}, {"likeness", 0.8}, {"vibrato", 22.0}, {"reverb", 0.15}}},
            {"Choir Aahs", {{"voice", S("alto")}, {"scat", S("ah")}, {"voices", 5}, {"spread", 0.7}, {"vibrato", 18.0},
                            {"attack", 0.18}, {"release", 0.6}, {"reverb", 0.5}, {"breath", 0.15}, {"chorus", 0.2}}},
            {"Ooh Pad", {{"voice", S("soprano")}, {"scat", S("ooh")}, {"voices", 4}, {"spread", 0.8}, {"attack", 0.35},
                         {"release", 0.9}, {"vibrato", 12.0}, {"reverb", 0.6}, {"breath", 0.2}}},
            {"Soprano Aria", {{"voice", S("soprano")}, {"vibrato", 55.0}, {"vib_rate", 5.8}, {"vib_delay", 0.2},
                              {"glide", 0.12}, {"reverb", 0.45}, {"tension", 0.6}}},
            {"Bass Monk", {{"voice", S("bass")}, {"octave", -1}, {"scat", S("oh")}, {"vibrato", 8.0}, {"voices", 3},
                           {"spread", 0.3}, {"attack", 0.12}, {"release", 0.5}, {"reverb", 0.55}}},
            {"Robot Talk", {{"voice", S("robot")}, {"robot", 1.0}, {"vibrato", 0.0}, {"jitter", 0.0}, {"reverb", 0.1}}},
            {"Talkbox Funk", {{"voice", S("tenor")}, {"robot", 0.75}, {"tension", 0.9}, {"glide", 0.03},
                              {"chorus", 0.3}, {"reverb", 0.15}}},
            {"Hard Snap Pop", {{"voice", S("alto")}, {"robot", 0.6}, {"vibrato", 0.0}, {"glide", 0.0}, {"scoop", 0.0},
                               {"reverb", 0.25}, {"voices", 2}, {"spread", 0.3}}},
            {"Breathy Whisper", {{"voice", S("whisper")}, {"breath", 0.6}, {"vibrato", 6.0}, {"reverb", 0.3},
                                 {"tension", 0.3}}},
            {"Kid Chipmunk", {{"voice", S("child")}, {"octave", 1}, {"formant", 2.0}, {"vibrato", 15.0}, {"scoop", 0.3}}},
            {"Game NPC", {{"voice", S("tenor")}, {"speed", 1.05}, {"intonation", 1.2}, {"reverb", 0.08},
                          {"vibrato", 10.0}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release") + 0.3 * p.f("reverb"); }

    struct Ens { double cents, delay, formant, pan; };
    static std::vector<Ens> ensemble(const Params& p, RenderCtx& ctx) {
        const int n = p.i("voices");
        const double sp = p.f("spread");
        std::vector<Ens> out;
        for (int i = 0; i < n; ++i) {
            const double x = n == 1 ? 0.0 : (double(i) / (n - 1)) * 2.0 - 1.0;
            Ens e{0.0, 0.0, 0.0, x * sp};
            if (n > 1) {
                e.cents = x * sp * 14.0 + (ctx.rng.random() - 0.5) * sp * 6.0;
                e.delay = std::fabs(x) * sp * 0.025 * ctx.rng.random();
                e.formant = 0.5 * x * sp;
            }
            out.push_back(e);
        }
        return out;
    }

    Stereo render_notes(const std::vector<NoteEv>& notes_in, const Params& params, RenderCtx& ctx,
                        std::optional<size_t> n_opt = std::nullopt) const override {
        const Params p = validate(params);
        const auto notes = clean_notes(notes_in);
        const double spb = ctx.spb();
        const int sr = ctx.sr;
        const double rel = std::min(10.0, release_s(p));
        std::vector<V::LNote> sec;
        double end = 0.0;
        for (const auto& nt : notes) {
            const V::LNote s{nt.t * spb, std::min(MAX_NOTE_S, std::max(0.04, nt.d * spb)),
                             double(nt.pitch + 12 * p.i("octave")), vel_gain(nt.vel, p.f("vel_sens"))};
            sec.push_back(s);
            end = std::max(end, s.t + s.d);
        }
        size_t n = n_opt ? *n_opt : size_t(std::min(MAX_RENDER_S, end + rel + 0.5) * sr);
        n = std::min(n, size_t(MAX_RENDER_S * sr));
        Stereo out(n);
        std::vector<V::LNote> keep;
        for (const auto& s : sec)
            if (s.t * sr < double(n)) keep.push_back(s);
        if (keep.empty() || n == 0) return out;
        const auto sylls = ctx.lyrics.empty() ? std::vector<V::LyricTok>{} : V::text_syllables(ctx.lyrics);
        auto lanes = V::split_lanes(keep);
        if (lanes.size() > MAX_LANES) lanes.resize(MAX_LANES);
        const double dur = double(n) / sr;
        const V::VoiceCfg cfg = V::voice_cfg(p);
        const double voicing = V::voice_def(p.s("voice")).voicing;
        const std::string scat = p.s("scat");
        auto lead_groups = V::assign_syllables(lanes[0], sylls, scat).first;
        std::vector<std::vector<V::Group>> lane_groups = {lead_groups};
        for (size_t li = 1; li < lanes.size(); ++li) {   // harmony lanes sing the lead's syllable at the same time
            std::vector<V::Group> groups;
            for (const auto& nt : lanes[li]) {
                const V::Syl* hit = nullptr;
                for (const auto& g : lead_groups) {
                    for (const auto& x : g.notes)
                        if (std::fabs(x.t - nt.t) < 0.06) { hit = &g.syl; break; }
                    if (hit) break;
                }
                std::vector<V::LyricTok> one;
                if (hit) one.push_back({V::LyricTok::SYL, *hit});
                auto g2 = V::assign_syllables({nt}, one, scat).first;
                groups.insert(groups.end(), g2.begin(), g2.end());
            }
            lane_groups.push_back(groups);
        }
        const auto ens = ensemble(p, ctx);
        const double norm = 1.0 / std::sqrt(double(ens.size()) * std::sqrt(double(std::max<size_t>(1, lanes.size()))));
        for (const auto& groups : lane_groups) {
            if (groups.empty()) continue;
            for (const auto& e : ens) {
                std::vector<V::Group> g2 = groups;
                if (e.cents != 0.0 || e.delay != 0.0)
                    for (auto& g : g2)
                        for (auto& nt : g.notes) {
                            nt.t += e.delay;
                            nt.pitch += e.cents / 100.0;   // 12 * log2(2 ** (cents / 1200))
                        }
                V::Score sc = V::build_lane(g2, p, dur, ctx.rng);
                for (auto& a : sc.amp) a *= voicing;
                const Vec y = V::render(sc, cfg, sr, ctx.rng, p.f("formant") + e.formant, n);
                add_panned(out, y, e.pan, norm);
            }
        }
        return finish(std::move(out), p, ctx);
    }

public:
    static Stereo finish(Stereo x, const Params& p, RenderCtx& ctx) {
        if (p.f("chorus") > 0) V::chorus(x, 0.6, 4.0, 14.0, 0.5 * p.f("chorus"), ctx.sr);
        if (p.f("reverb") > 0) V::reverb(x, 0.55 + 0.35 * p.f("reverb"), 0.45 * p.f("reverb"), 0.45, ctx.sr);
        const double g = p.f("volume") * 1.6;
        for (Vec* c : {&x.l, &x.r})
            for (auto& v : *c) v = std::isfinite(v) ? v * g : 0.0;
        return x;
    }

    // One sung note on the scat syllable (panel scope and single-note previews).
    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        Params q = p;
        q["reverb"] = 0.0;
        q["chorus"] = 0.0;
        q["voices"] = 1;
        const std::string lyr = ctx.lyrics;
        ctx.lyrics.clear();
        Stereo y = render_notes({NoteEv{0.0, dur / ctx.spb(), pitch, vel}}, q, ctx);
        ctx.lyrics = lyr;
        return y;
    }

public:
    // Talk mode: text -> stereo.
    Stereo speak(const std::string& text, const Params& params, RenderCtx& ctx) const {
        Params p = validate(params);
        const V::VoiceCfg cfg = V::voice_cfg(p);
        const V::VoiceDef& v = V::voice_def(p.s("voice"));
        const double base = v.speak_hz * std::pow(2.0, 0.5 * p.i("octave"));   // an octave step = half an octave of speech
        V::Score sc = V::build_speech(text, p, base, ctx.rng);
        if (sc.dur > MAX_RENDER_S) throw PluginError("text too long (> 600 s of speech)");
        for (auto& a : sc.amp) a *= v.voicing;
        const Vec y = V::render(sc, cfg, ctx.sr, ctx.rng, p.f("formant"));
        Stereo x(y.size());
        add_panned(x, y, 0.0);
        p["chorus"] = p.f("chorus") * 0.5;
        p["reverb"] = p.f("reverb") * 0.6;
        return finish(std::move(x), p, ctx);
    }
};

}  // namespace

// talk mode for the tool layer: text -> stereo with a VoxLyra preset / params
Stereo voxlyra_speak(const std::string& text, const Params& params, RenderCtx& ctx) {
    // the registered instance: it is finalized (param index built, presets checked)
    const auto* vl = dynamic_cast<const VoxLyra*>(&Registry::instance().instrument("voxlyra"));
    if (!vl) throw PluginError("voxlyra is not registered");
    return vl->speak(text, params, ctx);
}

// the voice's chorus / reverb / volume on audio it made (re-voiced talking in voice_to_song); params validated
Stereo voxlyra_finish(Stereo x, const Params& params, RenderCtx& ctx) {
    const Params p = Registry::instance().instrument("voxlyra").validate(params);
    return VoxLyra::finish(std::move(x), p, ctx);
}

PMG_PLUGIN_FACTORY(VoxLyra, make_voxlyra)

}  // namespace pmg::dsp
