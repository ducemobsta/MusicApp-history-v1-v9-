// SOULCHOP - a song and voice sampler for the "soul sampled" sound: a piece of a record chopped, pitched up (or
// down), filtered and dusted, then played from the keys (port of pmg_dsp/plugins/soulchop.py).
//
// Modes: chops (every key a slice, C3 = the first), keys (one slice re-pitched from its own detected note),
// sequence (each note fires the next slice), loop (the region stretched to whole bars at the song's tempo).
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

#include <mutex>
#include <set>
#include <tuple>

namespace pmg::dsp {
namespace {

using namespace kit;

constexpr int BASE_KEY = 48;
constexpr int MAX_SLICES = 32;

// The treated region and its slices (kept per setting).
struct Tape {
    Stereo x;
    std::vector<std::pair<size_t, size_t>> slices;
    samples::Meta meta;
    double t_a = 0.0;
    std::string missing;
    std::mutex mu;                                       // guards roots / best
    std::map<size_t, std::pair<double, double>> roots;   // slice -> (MIDI note, tonal share)
    std::optional<size_t> best;
};

class SoulChop final : public Instrument {
public:
    SoulChop() {
        name = "soulchop";
        label = "SoulChop";
        style = "song / voice sampler for chopped, pitched soul samples (MPC / SP-1200 workflow)";
        description = "sampler for soul-sample chops from your own audio files: region, slicing (hits / grid / beats / "
                      "words), chipmunk pitch by speed or length kept, chops / keys (in tune) / sequence / tempo loop, "
                      "high + low pass, 12-bit grit, vinyl noise, tape wow, reverb";
        roles = {"comp", "lead", "pad"};
        pitched = false;
        params = {
            P_name("sample", samples::sample_names, "SAMPLE",
                   "a sample from the library (studio sample list / sample add); empty = the built-in soul loop"),
            P_enum("find", "auto", {"auto", "manual"}, "REGION",
                   "auto: the busiest stretch of the file; manual: from start"),
            P_float("start", 0.0, 0, 600, "s", "START"),
            P_float("length", 8.0, 0.5, 60, "s", "LENGTH", true),
            P_enum("slice", "transient", {"transient", "grid8", "grid16", "beats", "words", "whole"}, "SLICE"),
            P_enum("mode", "chops", {"chops", "keys", "sequence", "loop"}, "MODE"),
            P_int("pick", 0, 0, MAX_SLICES, "PICK", "keys mode: which slice (0 = the most tonal one)"),
            P_bool("hold", true, "ONE-SHOT", "a slice plays through; off: it stops with the note"),
            P_float("pitch", 4.0, -12, 12, "st", "PITCH"),
            P_enum("stretch", "speed", {"speed", "keep"}, "PITCH BY",
                   "speed: faster and higher together (the chipmunk); keep: the length stays"),
            P_bool("reverse", false, "REVERSE"),
            P_float("highpass", 120.0, 20, 2000, "Hz", "HIGHPASS", true),
            P_float("lowpass", 9000.0, 400, 16000, "Hz", "LOWPASS", true),
            P_enum("bits", "clean", {"clean", "12bit", "8bit"}, "BITS"),
            P_float("drive", 0.15, 0, 1, "", "DRIVE"),
            P_float("vinyl", 0.2, 0, 1, "", "VINYL"),
            P_float("wow", 0.1, 0, 1, "", "WOW"),
            P_float("attack", 0.003, 0.001, 0.3, "s", "ATTACK", true),
            P_float("release", 0.06, 0.005, 2, "s", "RELEASE", true),
            P_float("width", 0.8, 0, 1, "", "WIDTH"),
            P_float("reverb", 0.1, 0, 1, "", "REVERB"),
            P_float("vel_sens", 0.4, 0, 1, "", "VEL"),
            P_float("volume", 0.8, 0, 1, "", "VOLUME"),
        };
        presets = {
            {"Chipmunk Soul", {}},
            {"Dusty 12-bit", {{"bits", "12bit"}, {"pitch", 0.0}, {"lowpass", 5500.0}, {"vinyl", 0.45},
                              {"drive", 0.3}, {"wow", 0.25}}},
            {"Slowed + Reverb", {{"pitch", -4.0}, {"reverb", 0.45}, {"lowpass", 6000.0}, {"vinyl", 0.15},
                                 {"slice", "grid8"}, {"highpass", 60.0}}},
            {"Vocal Chop Keys", {{"mode", "keys"}, {"pitch", 0.0}, {"hold", false}, {"release", 0.15},
                                 {"highpass", 180.0}, {"reverb", 0.25}, {"vinyl", 0.0}}},
            {"Chop Sequence", {{"mode", "sequence"}, {"slice", "grid16"}, {"hold", false}, {"pitch", 3.0}}},
            {"Tempo Loop", {{"mode", "loop"}, {"slice", "whole"}, {"pitch", 0.0}, {"stretch", "keep"},
                            {"hold", false}, {"highpass", 200.0}}},
            {"Filtered Background", {{"mode", "loop"}, {"slice", "whole"}, {"pitch", 2.0}, {"lowpass", 1400.0},
                                     {"highpass", 250.0}, {"hold", false}, {"vinyl", 0.3}, {"volume", 0.6}}},
            {"Reverse Swells", {{"reverse", true}, {"slice", "grid8"}, {"attack", 0.08}, {"reverb", 0.35},
                                {"pitch", 2.0}}},
            {"Word Chops", {{"slice", "words"}, {"pitch", 3.0}, {"hold", true}, {"highpass", 200.0}}},
        };
    }

    double release_s(const Params& p) const override { return p.f("release") + 0.05; }

    std::shared_ptr<Tape> tape(const Params& p) const {
        std::string key;
        for (const char* k : {"sample", "find", "start", "length", "slice", "pitch", "stretch", "reverse", "highpass",
                              "lowpass", "bits", "drive"})
            key += p.at(k).repr() + "|";
        {
            std::lock_guard<std::mutex> lk(tapes_mu_);
            for (const auto& [k, t] : tapes_)
                if (k == key) return t;
        }
        auto t = build_tape(p);
        std::lock_guard<std::mutex> lk(tapes_mu_);
        tapes_.emplace_back(key, t);
        while (tapes_.size() > 4) tapes_.erase(tapes_.begin());
        return t;
    }

    std::shared_ptr<Tape> build_tape(const Params& p) const {
        auto [x, meta] = samples::load(p.s("sample"));
        const int sr = SR;
        const size_t n_reg = std::min(x.size(), size_t(p.f("length") * sr));
        size_t a;
        const size_t q = size_t(sr / 4);
        if (p.s("find") == "auto" && x.size() > n_reg + size_t(sr)) {   // the busiest stretch
            Vec m(x.size());
            for (size_t i = 0; i < x.size(); ++i) m[i] = 0.5 * (std::fabs(x.l[i]) + std::fabs(x.r[i]));
            const Vec sm = smooth(m, size_t(sr / 2));
            Vec e;
            for (size_t i = 0; i < sm.size(); i += q) e.push_back(sm[i]);
            const size_t w = std::max<size_t>(1, n_reg / q);
            size_t best = 0;
            double bv = -1.0;
            if (e.size() >= w) {
                double s = 0.0;
                for (size_t i = 0; i < w; ++i) s += e[i];
                bv = s;
                for (size_t i = 1; i + w <= e.size(); ++i) {
                    s += e[i + w - 1] - e[i - 1];
                    if (s > bv) { bv = s; best = i; }
                }
            }
            a = best * q;
            double nearest = -1.0, nd = 1e300;
            for (double o : meta.onsets) {
                const double s = o * sr;
                if (s >= double(a) - sr / 2 && s <= double(a) + sr / 2 && std::fabs(s - double(a)) < nd) {
                    nd = std::fabs(s - double(a));
                    nearest = s;
                }
            }
            if (nearest >= 0) a = size_t(nearest);   // start it on a hit
        } else {
            const double lim = x.size() > size_t(sr / 2) ? double(x.size() - sr / 2) : 0.0;
            a = size_t(std::min(lim, p.f("start") * sr));
        }
        a = std::min(a, x.size() > n_reg ? x.size() - n_reg : size_t(0));
        Stereo reg = x.slice(a, a + n_reg);
        const double t_a = double(a) / sr;
        const double dur = double(reg.size()) / sr;
        std::vector<double> cuts;
        const std::string sl = p.s("slice");
        if (sl == "whole") {
            cuts = {0.0};
        } else if (sl == "grid8" || sl == "grid16") {
            const int k = sl == "grid8" ? 8 : 16;
            for (int i = 0; i < k; ++i) cuts.push_back(i * dur / k);
        } else if (sl == "beats" && meta.bpm > 30) {
            const double beat = 60.0 / meta.bpm;
            for (int i = 0; i <= int(dur / beat); ++i)
                if (i * beat < dur - 0.05) cuts.push_back(i * beat);
        } else if (sl == "words" && !meta.words.empty()) {
            for (const auto& w : meta.words)
                if (w.t - t_a >= 0.0 && w.t - t_a < dur - 0.05) cuts.push_back(w.t - t_a);
        } else {
            const auto [env, hop_s] = analysis::onset_env(reg.mid(), sr);
            for (int i : analysis::pick_onsets(env, hop_s, 0.55, 0.12)) cuts.push_back(i * hop_s);
        }
        std::set<double> uniq;
        for (double c : cuts)
            if (c >= 0.0 && c < dur - 0.03) uniq.insert(std::round(c * 1e4) / 1e4);
        cuts.assign(uniq.begin(), uniq.end());
        if (cuts.empty() || cuts[0] > 0.08) cuts.insert(cuts.begin(), 0.0);
        if (cuts.size() > size_t(MAX_SLICES)) cuts.resize(MAX_SLICES);
        // the treatment
        const double ratio = std::pow(2.0, p.f("pitch") / 12.0);
        if (std::fabs(p.f("pitch")) > 1e-3) {
            if (p.s("stretch") == "speed") {
                reg = resample(reg, ratio);
                for (auto& c : cuts) c /= ratio;
            } else {
                reg = pitch_shift_keep(reg, p.f("pitch"), sr);
            }
        }
        reg = eq(reg, {Band{"hp", p.f("highpass"), 2}, Band{"lp", p.f("lowpass"), 2}}, sr);
        if (p.f("drive") > 0) {
            const double dr = p.f("drive");
            reg = scaled(shaper(scaled(reg, 1.0 + 3.0 * dr), [](double v) { return tube_norm(v, 0.04, 0.08); }, 2),
                         1.0 / (1.0 + dr));
        }
        if (p.s("bits") != "clean") {
            const bool b12 = p.s("bits") == "12bit";
            const double bits = b12 ? 11.0 : 7.5;
            const int hold = b12 ? 2 : 3;
            const double pk = std::max(maxabs(reg.l), maxabs(reg.r)) + 1e-9;
            reg = eq(scaled(crush(scaled(reg, 1.0 / pk), bits, hold), pk), {Band{"lp", 0.42 * sr / hold, 3}}, sr);
        }
        std::vector<size_t> bounds;
        for (double c : cuts) bounds.push_back(std::min(reg.size(), size_t(std::max(0.0, c) * sr)));
        bounds.push_back(reg.size());
        auto t = std::make_shared<Tape>();
        for (size_t i = 0; i < cuts.size(); ++i)
            if (bounds[i + 1] > bounds[i] + 256) t->slices.push_back({bounds[i], bounds[i + 1]});
        if (t->slices.empty()) t->slices.push_back({0, reg.size()});
        if (p.b("reverse")) {
            std::reverse(reg.l.begin(), reg.l.end());
            std::reverse(reg.r.begin(), reg.r.end());
            const size_t L = reg.size();
            for (auto& s : t->slices) s = {L - s.second, L - s.first};
            std::sort(t->slices.begin(), t->slices.end());
        }
        t->x = std::move(reg);
        t->meta = meta;
        t->t_a = t_a;
        t->missing = meta.missing;
        return t;
    }

    // A slice's own note (MIDI, float) and how tonal it is.
    std::pair<double, double> root(Tape& tp, size_t i) const {
        {
            std::lock_guard<std::mutex> lk(tp.mu);
            auto it = tp.roots.find(i);
            if (it != tp.roots.end()) return it->second;
        }
        const auto [a, b] = tp.slices[i];
        const auto [f, share] = analysis::median_pitch(tp.x.slice(a, std::min(b, a + size_t(SR) * 2)));
        const std::pair<double, double> got{f > 0 ? hz_midi(f) : 60.0, share};
        std::lock_guard<std::mutex> lk(tp.mu);
        tp.roots[i] = got;
        return got;
    }

    size_t keys_slice(Tape& tp, const Params& p) const {
        if (p.i("pick") > 0) return std::min(tp.slices.size(), size_t(p.i("pick"))) - 1;
        {
            std::lock_guard<std::mutex> lk(tp.mu);
            if (tp.best) return *tp.best;
        }
        size_t best = 0;
        double bs = -1.0;
        for (size_t i = 0; i < tp.slices.size(); ++i) {
            const auto [a, b] = tp.slices[i];
            const double s = root(tp, i).second * std::min(1.0, double(b - a) / (0.25 * SR));
            if (s > bs) { bs = s; best = i; }
        }
        std::lock_guard<std::mutex> lk(tp.mu);
        tp.best = best;
        return best;
    }

    std::string status(const Params& params) const override {
        const auto t = tape(validate(params, nullptr, true, false));
        if (!t->missing.empty())
            return "sample '" + t->missing + "' is not in the library: the built-in loop plays (studio sample list)";
        return "";
    }

    Stereo hit(const Tape& tp, long i, double ratio, double dur, int vel, const Params& p, int sr) const {
        const long ns = long(tp.slices.size());
        const auto [a, b] = tp.slices[size_t(((i % ns) + ns) % ns)];
        Stereo seg = tp.x.slice(a, b);
        if (std::fabs(ratio - 1.0) > 1e-4) seg = resample(seg, ratio);
        const size_t n_on = p.b("hold") ? seg.size() : std::min(seg.size(), size_t(dur * sr));
        const size_t n = std::min(seg.size(), n_on + size_t(p.f("release") * sr));
        Stereo y = seg.slice(0, n);
        const double att = p.f("attack"), rel = p.f("release");
        Vec env = gen(n, [&](size_t k) {
            const double t = double(k) / sr;
            return clip(t / att, 0.0, 1.0) * (k < n_on ? 1.0 : std::exp(-(t - double(n_on) / sr) / rel * 4.6));
        });
        const size_t fade = std::min<size_t>(n, 96);
        const Vec fl = linspace(1.0, 0.0, fade);
        for (size_t k = 0; k < fade; ++k) env[n - fade + k] *= fl[k];
        mul(y, scaled(env, vel_gain(vel, p.f("vel_sens"))));
        return y;
    }

    Stereo voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const override {
        auto tp = tape(p);
        if (p.s("mode") == "keys") {
            const size_t i = keys_slice(*tp, p);
            return hit(*tp, long(i), std::pow(2.0, (pitch - root(*tp, i).first) / 12.0), dur, vel, p, ctx.sr);
        }
        return hit(*tp, pitch - BASE_KEY, 1.0, dur, vel, p, ctx.sr);
    }

    Stereo render_notes(const std::vector<NoteEv>& in, const Params& params, RenderCtx& ctx,
                        std::optional<size_t> n_opt = std::nullopt) const override {
        const Params p = validate(params, nullptr, true, false);
        auto notes = clean_notes(in);
        std::stable_sort(notes.begin(), notes.end(), [](const NoteEv& a, const NoteEv& b) {
            return a.t != b.t ? a.t < b.t : a.pitch < b.pitch;
        });
        const int sr = ctx.sr;
        auto tp = tape(p);
        size_t n;
        if (!n_opt) {
            double end = 0.0;
            for (const auto& e : notes) end = std::max(end, (e.t + e.d) * ctx.spb());
            n = size_t(std::min(MAX_RENDER_S, end + 4.0) * sr);
        } else {
            n = std::min(*n_opt, size_t(MAX_RENDER_S * sr));
        }
        Stereo out(n);
        std::optional<Stereo> loop;
        if (p.s("mode") == "loop") {   // the region, a whole number of bars long
            const Stereo& x = tp->x;
            const double bar = ctx.beats_per_bar * ctx.spb();
            const double len_s = double(x.size()) / sr;
            const int bars = std::max(1, 1 << std::max(0, int(std::lround(std::log2(std::max(0.5, len_s / bar))))));
            const double r = len_s / (bars * bar);
            loop = p.s("stretch") == "keep" ? time_stretch(x, r, sr) : resample(x, r);
        }
        std::map<std::tuple<long, double, double, int>, Stereo> cache;
        long seq = -1;
        std::optional<double> last_t;
        const long ns = long(tp->slices.size());
        for (const auto& e : notes) {
            const size_t s0 = size_t(std::llround(e.t * ctx.spb() * sr));
            if (s0 >= n) continue;
            const double dur = e.d * ctx.spb();
            Stereo w;
            if (loop) {
                const size_t m = std::min(loop->size(), size_t((dur + p.f("release")) * sr));
                w = scaled(loop->slice(0, m), vel_gain(e.vel, p.f("vel_sens")));
                const size_t f = std::min(m, size_t(p.f("release") * sr) + 32);
                const Vec fl = linspace(1.0, 0.0, f);
                for (size_t k = 0; k < f; ++k) {
                    w.l[m - f + k] *= fl[k];
                    w.r[m - f + k] *= fl[k];
                }
            } else {
                std::tuple<long, double, double, int> key;
                const double rd = std::round(dur * 100.0) / 100.0;
                if (p.s("mode") == "sequence") {
                    if (!last_t || e.t - *last_t > 1e-6) ++seq;   // notes struck together fire the same slice
                    last_t = e.t;
                    key = {seq % ns, 1.0, rd, e.vel / 8};
                } else if (p.s("mode") == "keys") {
                    const size_t i = keys_slice(*tp, p);
                    const double r = std::round(std::pow(2.0, (e.pitch - root(*tp, i).first) / 12.0) * 1e5) / 1e5;
                    key = {long(i), r, rd, e.vel / 8};
                } else {
                    key = {(((e.pitch - BASE_KEY) % ns) + ns) % ns, 1.0, rd, e.vel / 8};
                }
                auto it = cache.find(key);
                if (it == cache.end())
                    it = cache.emplace(key, hit(*tp, std::get<0>(key), std::get<1>(key), dur, e.vel, p, sr)).first;
                w = it->second;
            }
            out.add_at(w, s0);
        }
        out = post(std::move(out), p, ctx);
        out.sanitize();
        return out;
    }

    Stereo post(Stereo x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        if (p.f("width") < 1.0) {
            const double w = p.f("width");
            for (size_t i = 0; i < x.size(); ++i) {
                const double m = 0.5 * (x.l[i] + x.r[i]);
                x.l[i] = m + (x.l[i] - m) * w;
                x.r[i] = m + (x.r[i] - m) * w;
            }
        }
        if (p.f("wow") > 0) x = wow(x, p.f("wow") * 0.8, 0.5, p.f("wow") * 0.6, sr);
        if (p.f("vinyl") > 0) {   // dust only where it plays
            Vec on(x.size());
            for (size_t i = 0; i < x.size(); ++i) on[i] = std::max(std::fabs(x.l[i]), std::fabs(x.r[i])) > 1e-4;
            const Vec busy = smooth(on, size_t(sr / 2));
            Stereo d = vinyl(x.size(), p.f("vinyl") * 0.25, ctx.rng, sr);
            mul(d, map(busy, [](double b) { return clip(b * 3.0, 0.0, 1.0); }));
            x += d;
        }
        x = reverb(x, 0.5, p.f("reverb") * 0.5, 0.5, sr);
        return limit(scaled(x, p.f("volume")));
    }

private:
    mutable std::mutex tapes_mu_;
    mutable std::vector<std::pair<std::string, std::shared_ptr<Tape>>> tapes_;
};

}  // namespace

PMG_PLUGIN_FACTORY(SoulChop, make_soulchop)

}  // namespace pmg::dsp
