// FUNKTALK - a talk-box synth (the singing-synth lead of 80s funk); VOXCODER - a channel vocoder for a vocal stem
// (port of pmg_dsp/plugins/funktalk.py).
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

namespace pmg::dsp {
namespace {

using namespace kit;

const std::vector<std::string> WORDS = {"auto", "wah", "yeah", "ooh", "wow", "ee-oh", "aah", "ow", "ya", "mwah"};
const std::vector<std::string> SCALE_OPTS = {"auto",       "chromatic",  "major",      "minor", "dorian",
                                             "mixolydian", "pent_major", "pent_minor", "blues"};

std::vector<std::string> key_opts() {
    std::vector<std::string> v = {"auto"};
    v.insert(v.end(), NOTE_NAMES.begin(), NOTE_NAMES.end());
    return v;
}

class FunkTalk final : public MonoInstrument {
public:
    FunkTalk() {
        name = "funktalk";
        label = "FunkTalk";
        style = "talk-box synth lead (80s funk talk box / vocoder lead)";
        description = "talk-box lead without a voice: mono saw/pulse synth through a moving mouth (a word's vowels on "
                      "every note), glide, vibrato, drive, chorus, delay";
        roles = {"lead"};
        params = {
            P_enum("word", "auto", WORDS, "WORD", "auto: a new word per note, by seed"),
            P_float("mouth", 0.14, 0.04, 0.6, "s", "MOUTH", true, "how fast the mouth moves"),
            P_bool("close", false, "CLOSE", "the mouth closes again at the end of the note"),
            P_float("formant", 0.0, -7, 7, "st", "FORMANT", false, "a smaller (+) or larger (-) mouth"),
            P_float("sharp", 1.2, 0.5, 3.0, "", "SHARP", false, "how strongly the vowels ring"),
            P_enum("wave", "saw", {"saw", "pulse", "both"}, "WAVE"),
            P_float("pw", 0.3, 0.1, 0.5, "", "PW"),
            P_float("sub", 0.2, 0, 1, "", "SUB"),
            P_float("glide", 0.06, 0, 0.5, "s", "GLIDE"),
            P_float("vib_depth", 0.3, 0, 1, "", "VIBRATO"),
            P_float("vib_rate", 5.6, 3, 8, "Hz", "V.RATE"),
            P_float("drive", 0.35, 0, 1, "", "DRIVE"),
            P_float("attack", 0.012, 0.001, 0.2, "s", "ATTACK", true),
            P_float("release", 0.09, 0.02, 1, "s", "RELEASE", true),
            P_float("chorus", 0.2, 0, 1, "", "CHORUS"),
            P_float("delay", 0.12, 0, 1, "", "DELAY"),
            P_int("octave", 0, -2, 2, "OCT"),
            P_float("vel_sens", 0.4, 0, 1, "", "VEL"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Talkbox Lead", {}},
            {"Zap Wah", {{"word", "wah"}, {"mouth", 0.1}, {"sharp", 1.8}, {"drive", 0.5}, {"glide", 0.09}}},
            {"Yeah Yeah", {{"word", "yeah"}, {"mouth", 0.2}, {"sharp", 1.5}, {"wave", "both"}, {"vib_depth", 0.4}}},
            {"Robot Ooh", {{"word", "ooh"}, {"wave", "pulse"}, {"pw", 0.22}, {"vib_depth", 0.05}, {"glide", 0.0},
                           {"chorus", 0.4}}},
            {"Wow Bass", {{"word", "wow"}, {"octave", -1}, {"close", true}, {"sub", 0.5}, {"drive", 0.5},
                          {"mouth", 0.18}, {"delay", 0.0}}},
            {"Smooth Operator", {{"word", "ee-oh"}, {"mouth", 0.35}, {"sharp", 0.9}, {"drive", 0.15}, {"chorus", 0.35},
                                 {"delay", 0.25}, {"glide", 0.12}}},
            {"Baby Talk", {{"word", "mwah"}, {"formant", 5.0}, {"octave", 1}, {"sharp", 1.6}, {"mouth", 0.12}}},
            {"Giant Mouth", {{"word", "ow"}, {"formant", -6.0}, {"octave", -1}, {"sharp", 1.4}, {"sub", 0.4},
                             {"drive", 0.6}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release") + 0.05; }

    Stereo phrase(const Phrase& ph, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        Rng rng(static_cast<uint64_t>((ctx.seed.value_or(0) * 7919 + int64_t(ph[0].on * 1000)) & 0x7FFFFFFF));
        const double t0 = ph[0].on;
        const size_t n = size_t((ph.back().off - t0 + p.f("release") + 0.05) * sr);
        std::vector<size_t> starts;
        Vec midi = pitch_line(ph, sr, p.f("glide"), n, &starts);
        const double end = std::round((ph.back().off - t0) * sr);
        Vec f(n);
        for (size_t i = 0; i < n; ++i) {
            const double t = double(i) / sr;
            const double vib = std::sin(TWO_PI * p.f("vib_rate") * t) * 30.0 * p.f("vib_depth") * clip((t - 0.15) / 0.3, 0, 1);
            f[i] = midi_hz(midi[i] + 12 * p.i("octave") + vib / 100.0);
        }
        Vec x(n, 0.0);
        if (p.s("wave") == "saw" || p.s("wave") == "both") axpy(x, osc("saw", f, n, sr, 0.5, rng, 0.0));
        if (p.s("wave") == "pulse" || p.s("wave") == "both") axpy(x, osc("pulse", f, n, sr, p.f("pw"), rng, 0.25));
        x = softclip(scaled(x, 0.6), p.f("drive"));
        vocode::FormantTrack tr;
        for (int j = 0; j < 4; ++j) { tr.F[j].assign(n, 500.0); tr.A[j].assign(n, 0.0); }
        Vec gain(n, 0.0);
        for (size_t i = 0; i < ph.size(); ++i) {   // the mouth says its word on every note
            const size_t s = std::min(n, starts[i]);
            const size_t b = i + 1 < ph.size() ? std::min(n, starts[i + 1]) : n;
            const std::string word = p.s("word") != "auto" ? p.s("word")
                                                           : WORDS[1 + size_t(rng.integers(0, int64_t(WORDS.size()) - 1))];
            const auto seg = vocode::vowel_track(word, b - s, sr, p.f("mouth"), p.b("close"));
            for (int j = 0; j < 4; ++j)
                for (size_t k = 0; k < b - s; ++k) { tr.F[j][s + k] = seg.F[j][k]; tr.A[j][s + k] = seg.A[j][k]; }
            const double vg = vel_gain(ph[i].vel, p.f("vel_sens"));
            for (size_t k = s; k < b; ++k) gain[k] = vg;
        }
        Vec y = vocode::formant_filter(x, tr, sr, p.f("sharp"), p.f("formant"));
        if (p.f("sub") > 0) {
            double acc = 0.0;
            for (size_t i = 0; i < n; ++i) {
                acc += f[i] * 0.5;
                y[i] += std::sin(TWO_PI * acc / sr) * 0.5 * p.f("sub");
            }
        }
        const size_t fade = std::min<size_t>(n, 128);
        for (size_t i = 0; i < n; ++i) {
            const double t = double(i) / sr;
            double env = clip(t / p.f("attack"), 0.0, 1.0);
            if (double(i) >= end) env *= std::exp(-(t - end / sr) / p.f("release") * 4.6);
            y[i] *= env * gain[i] * 0.5;
            if (i >= n - fade) y[i] *= 1.0 - double(i - (n - fade)) / double(std::max<size_t>(1, fade - 1));
        }
        return Stereo(y, y);
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        x = chorus(x, 0.6, 3.0, 11.0, p.f("chorus") * 0.7, ctx.sr);
        x = delay(x, 0.75 * ctx.spb(), 0.3, p.f("delay") * 0.5, true, ctx.sr, 0.4);
        return limit(scaled(std::move(x), p.f("volume") * 1.4));
    }
};

class VoxCoder final : public Effect {
public:
    VoxCoder() {
        name = "voxcoder";
        label = "VoxCoder";
        style = "channel vocoder / talk-box voice for a vocal stem";
        description = "vocoder: the stem's voice shapes a carrier synth that follows the sung pitch (snapped to the "
                      "key), drones on the key or holds a note; bands, formant shift, sibilance, mix";
        roles = {"vocals", "lead"};
        params = {
            P_enum("pitch", "track", {"track", "drone", "chord", "fixed"}, "PITCH",
                   "track: the carrier sings the voice's melody; drone: root + fifth; chord: the key's chord; fixed"),
            P_enum("key", "auto", key_opts(), "KEY"),
            P_enum("scale", "auto", SCALE_OPTS, "SCALE"),
            P_int("note", 48, 24, 84, "NOTE", "the carrier's note when pitch is fixed"),
            P_int("octave", 0, -2, 2, "OCT"),
            P_float("snap", 1.0, 0, 1, "", "SNAP", false, "how hard the tracked pitch is pulled onto the scale"),
            P_float("glide", 0.03, 0, 0.3, "s", "GLIDE"),
            P_enum("carrier", "saw", {"saw", "pulse", "super", "noise"}, "CARRIER"),
            P_float("detune", 0.3, 0, 1, "", "THICK"),
            P_int("bands", 20, 8, 32, "BANDS"),
            P_float("formant", 0.0, -12, 12, "st", "FORMANT"),
            P_float("smooth", 18.0, 4, 80, "ms", "SMOOTH", true),
            P_float("sibilance", 0.4, 0, 1, "", "SIBIL", false, "the voice's own s / t sounds let through"),
            P_float("breath", 0.15, 0, 1, "", "BREATH", false, "noise in the carrier for unvoiced sounds"),
            P_float("drive", 0.2, 0, 1, "", "DRIVE"),
            P_float("chorus", 0.25, 0, 1, "", "CHORUS"),
            P_float("mix", 1.0, 0, 1, "", "MIX"),
            P_float("level", 0.8, 0, 1, "", "LEVEL"),
        };
        presets = {
            {"Talkbox Voice", {}},
            {"Robot Choir", {{"pitch", "chord"}, {"carrier", "super"}, {"detune", 0.6}, {"bands", 24}, {"chorus", 0.45},
                             {"smooth", 28.0}}},
            {"Funk Vocoder", {{"carrier", "pulse"}, {"bands", 14}, {"drive", 0.4}, {"snap", 1.0}, {"glide", 0.0},
                              {"formant", 2.0}}},
            {"Drone Monk", {{"pitch", "drone"}, {"octave", -1}, {"carrier", "saw"}, {"bands", 28}, {"smooth", 40.0},
                            {"chorus", 0.3}}},
            {"Whisper Synth", {{"carrier", "noise"}, {"bands", 28}, {"breath", 0.0}, {"sibilance", 0.6}, {"mix", 0.8}}},
            {"Half Human", {{"mix", 0.55}, {"snap", 0.7}, {"glide", 0.06}, {"carrier", "saw"}, {"bands", 24}}},
            {"Deep Machine", {{"octave", -1}, {"formant", -5.0}, {"carrier", "pulse"}, {"drive", 0.5}, {"bands", 16}}},
        };
    }

    Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        const size_t n = x.size();
        if (n < 4096) return x;
        const Vec mod = x.mid();
        Rng& rng = ctx.rng;
        int tonic = ctx.tonic;
        if (p.s("key") != "auto")
            tonic = int(std::find(NOTE_NAMES.begin(), NOTE_NAMES.end(), p.s("key")) - NOTE_NAMES.begin());
        tonic = ((tonic % 12) + 12) % 12;
        const std::string scale = p.s("scale") == "auto" ? ctx.scale_name() : p.s("scale");
        auto sit = SCALES.find(scale);
        const std::vector<int>& sc = sit == SCALES.end() ? SCALES.at("major") : sit->second;
        std::vector<int> pcs;
        for (int i : sc) pcs.push_back((tonic + i) % 12);
        Vec car;
        if (p.s("pitch") == "track") {
            const PitchTrack tr = detect_pitch(mod, sr, 70.0, 900.0);
            Vec midi(tr.f0.size());
            for (size_t i = 0; i < midi.size(); ++i) midi[i] = hz_midi(std::max(tr.f0[i], 1.0));
            const auto first_it = std::find(tr.voiced.begin(), tr.voiced.end(), true);
            if (first_it == tr.voiced.end()) {
                std::fill(midi.begin(), midi.end(), 48.0 + tonic);
            } else {   // hold the last sung pitch through unvoiced frames
                const size_t first = size_t(first_it - tr.voiced.begin());
                size_t last = 0;
                Vec held(midi.size());
                for (size_t i = 0; i < midi.size(); ++i) {
                    if (tr.voiced[i]) last = i;
                    held[i] = midi[last];
                }
                for (size_t i = 0; i < first; ++i) held[i] = held[first];
                midi = held;
            }
            if (p.f("snap") > 0) {
                Vec grid;
                for (int m = 24; m < 109; ++m)
                    if (std::find(pcs.begin(), pcs.end(), m % 12) != pcs.end()) grid.push_back(m);
                for (auto& m : midi) {
                    const long ss = long(std::lower_bound(grid.begin(), grid.end(), m) - grid.begin());
                    const double near = grid[size_t(std::clamp(ss, 1L, long(grid.size()) - 1))];
                    const double prev = grid[size_t(std::clamp(ss - 1, 0L, long(grid.size()) - 1))];
                    const double tgt = std::fabs(near - m) < std::fabs(prev - m) ? near : prev;
                    m += (tgt - m) * p.f("snap");
                }
            }
            Vec times(tr.centers.size()), idx(n);
            for (size_t i = 0; i < times.size(); ++i) times[i] = double(tr.centers[i]);
            for (size_t i = 0; i < n; ++i) idx[i] = double(i);
            Vec line = interp(idx, times, midi);
            const size_t g = size_t(p.f("glide") * sr);
            if (g > 2) line = smooth(line, g);
            for (auto& v : line) v = midi_hz(v + 12 * p.i("octave"));
            car = carrier(p.s("carrier"), line, n, sr, p, rng);
        } else {
            const int base = (p.s("pitch") == "fixed" ? p.i("note") : 36 + tonic) + 12 * p.i("octave");
            std::vector<int> notes;
            if (p.s("pitch") == "fixed") notes = {base};
            else if (p.s("pitch") == "drone") notes = {base, base + 7, base + 12};
            else {
                const int third = std::find(sc.begin(), sc.end(), 3) != sc.end() ? 3 : 4;
                notes = {base, base + 12 + third, base + 19, base + 24};
            }
            car.assign(n, 0.0);
            for (int m : notes) axpy(car, carrier(p.s("carrier"), Vec(n, midi_hz(m)), n, sr, p, rng));
            for (auto& v : car) v /= std::sqrt(double(notes.size()));
        }
        if (p.f("breath") > 0 && p.s("carrier") != "noise") {
            const Vec nz = rng.normal_vec(n);
            axpy(car, nz, 0.25 * p.f("breath"));
        }
        car = softclip(scaled(car, 0.6), p.f("drive"));
        Stereo wet = vocode::vocode(mod, Stereo(car, car), sr, p.i("bands"), 100.0, 9000.0, p.f("smooth"),
                                    p.f("formant"));
        wet.resize(n);
        if (p.f("sibilance") > 0) axpy(wet, eq(x, {{"hp", 5500.0, 3}}, sr), p.f("sibilance"));
        const double ref = rms(x), got = rms(wet);
        if (got > 1e-9) wet *= std::min(8.0, ref / got);   // the wet voice as loud as the dry one
        wet = chorus(wet, 0.5, 2.5, 9.0, p.f("chorus") * 0.7, sr);
        Stereo out = scaled(x, 1.0 - p.f("mix"));
        axpy(out, wet, p.f("mix") * (0.4 + 0.75 * p.f("level")));
        return out;
    }

private:
    static Vec carrier(const std::string& kind, const Vec& f, size_t n, int sr, const Params& p, Rng& rng) {
        if (kind == "noise") return scaled(rng.normal_vec(n), 0.5);
        if (kind == "pulse") return osc("pulse", f, n, sr, 0.3, rng, 0.0);
        if (kind == "super") {
            Vec out(n, 0.0);
            const double cs[5] = {-1.0, -0.4, 0.0, 0.45, 1.0};
            for (int j = 0; j < 5; ++j)
                axpy(out, osc("saw", scaled(f, std::pow(2.0, cs[j] * 22.0 * (0.2 + p.f("detune")) / 1200.0)), n, sr,
                              0.5, rng, j * 0.19));
            return scaled(out, 1.0 / 2.6);
        }
        Vec out = osc("saw", f, n, sr, 0.5, rng, 0.0);
        if (p.f("detune") > 0)
            axpy(out, osc("saw", scaled(f, std::pow(2.0, 9.0 * p.f("detune") / 1200.0)), n, sr, 0.5, rng, 0.4), 0.6);
        return out;
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(FunkTalk, make_funktalk)
PMG_PLUGIN_FACTORY(VoxCoder, make_voxcoder)

}  // namespace pmg::dsp
