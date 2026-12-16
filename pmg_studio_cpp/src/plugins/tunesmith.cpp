// TUNESMITH - automatic pitch correction: YIN detection -> scale snap with retune speed -> variable pitch shift
// (port of pmg_dsp/plugins/tunesmith.py). detect_pitch / snap_targets are shared (shared.h).
#include "pmg/fft.h"
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

namespace pmg::dsp {

PitchTrack detect_pitch(const Vec& mono, int sr, double fmin, double fmax, size_t hop, size_t W_in, double thr) {
    const size_t maxlag = size_t(sr / fmin) + 2;
    const size_t W = std::max(W_in, maxlag);
    const size_t L = W + maxlag + 2;
    const size_t n = mono.size();
    const size_t F = std::max<size_t>(1, (n + hop - 1) / hop);
    Vec xp(F * hop + L, 0.0);
    std::copy(mono.begin(), mono.end(), xp.begin());
    const size_t nfft = size_t(1) << size_t(std::ceil(std::log2(2.0 * L)));
    const size_t tmin = std::max<size_t>(2, size_t(sr / fmax));
    PitchTrack tr;
    tr.f0.assign(F, 0.0);
    tr.voiced.assign(F, false);
    tr.centers.resize(F);
    Vec energy(F, 0.0);
    Vec a(nfft), b(nfft), c(L + 1), d(maxlag + 1), dp(maxlag + 1);
    for (size_t f = 0; f < F; ++f) {
        const double* fr = xp.data() + f * hop;
        std::fill(a.begin(), a.end(), 0.0);
        std::fill(b.begin(), b.end(), 0.0);
        std::copy(fr, fr + W, a.begin());
        std::copy(fr, fr + L, b.begin());
        auto A = pmg::rfft(a.data(), nfft);
        const auto B = pmg::rfft(b.data(), nfft);
        for (size_t k = 0; k < A.size(); ++k) A[k] = std::conj(A[k]) * B[k];
        const Vec r = pmg::irfft(A, nfft);
        c[0] = 0.0;
        for (size_t j = 0; j < L; ++j) c[j + 1] = c[j] + fr[j] * fr[j];
        const double E0 = c[W];
        for (size_t t = 0; t <= maxlag; ++t) d[t] = std::max(E0 + (c[t + W] - c[t]) - 2.0 * r[t], 0.0);
        d[0] = 0.0;
        dp[0] = 1.0;
        double cm = 0.0;
        for (size_t t = 1; t <= maxlag; ++t) {
            cm += d[t];
            dp[t] = d[t] * double(t) / (cm + 1e-12);
        }
        bool has = false;
        size_t tau = 0;
        for (size_t t = tmin; t + 1 < maxlag; ++t)
            if (dp[t] < thr) { has = true; tau = t; break; }
        if (has)
            for (int it = 0; it < 64 && tau + 1 < maxlag - 1 && dp[tau + 1] < dp[tau]; ++it) ++tau;
        size_t gm = tmin;
        for (size_t t = tmin; t + 1 < maxlag; ++t)
            if (dp[t] < dp[gm]) gm = t;
        const bool alt = !has && dp[gm] < 0.3;
        if (!has) tau = gm;
        const size_t t0 = tau >= 1 ? tau - 1 : 0, t2 = std::min(maxlag, tau + 1);
        const double y0 = dp[t0], y1 = dp[tau], y2 = dp[t2];
        const double den = y0 - 2 * y1 + y2;
        const double sh = std::fabs(den) > 1e-12 ? clip((y0 - y2) / (2 * den + 1e-30), -1, 1) : 0.0;
        tr.f0[f] = sr / std::max(double(tau) + sh, 1.0);
        tr.voiced[f] = has || alt;
        energy[f] = std::sqrt(E0 / double(W));
        tr.centers[f] = f * hop + W / 2;
    }
    const double peak = *std::max_element(energy.begin(), energy.end());
    const double floor_e = std::max(1e-4, peak * std::pow(10.0, -40.0 / 20.0));
    for (size_t f = 0; f < F; ++f)
        tr.voiced[f] = tr.voiced[f] && energy[f] > floor_e && tr.f0[f] >= fmin * 0.9 && tr.f0[f] <= fmax * 1.1;
    return tr;
}

Vec snap_targets(const Vec& midi, const std::vector<int>& allowed_in) {
    std::vector<int> allowed = allowed_in;
    std::sort(allowed.begin(), allowed.end());
    allowed.erase(std::unique(allowed.begin(), allowed.end()), allowed.end());
    if (allowed.empty()) for (int i = 0; i < 12; ++i) allowed.push_back(i);
    bool ok_pc[12] = {};
    for (int pc : allowed) ok_pc[((pc % 12) + 12) % 12] = true;
    Vec out(midi.size(), NAN);
    for (size_t i = 0; i < midi.size(); ++i) {
        const double base = std::nearbyint(midi[i]);
        double bestd = INFINITY;
        for (int dl = -6; dl <= 6; ++dl) {
            const double cand = base + dl;
            const int pc = ((int(cand) % 12) + 12) % 12;
            const double dist = std::fabs(cand - midi[i]);
            if (ok_pc[pc] && dist < bestd) { out[i] = cand; bestd = dist; }
        }
    }
    return out;
}

namespace {

using namespace kit;

std::vector<std::string> keys_opts() {
    std::vector<std::string> v = {"auto"};
    v.insert(v.end(), NOTE_NAMES.begin(), NOTE_NAMES.end());
    return v;
}
const std::vector<std::string> TS_SCALES = {"auto",    "chromatic",  "major",      "minor",      "harm_minor",
                                            "dorian",  "mixolydian", "pent_major", "pent_minor", "blues"};
const std::vector<std::pair<std::string, std::pair<double, double>>> RANGES = {
    {"soprano", {150.0, 1100.0}}, {"alto_tenor", {90.0, 800.0}}, {"low_male", {60.0, 400.0}},
    {"instrument", {50.0, 1600.0}}};

// smoothed correction (semitones) per frame: retune speed / tolerance / humanize
Vec correction_curve(const Vec& midi, const std::vector<bool>& voiced, const Params& p, int tonic, bool minor,
                     double hop_s) {
    const std::string scale = p.s("scale") != "auto" ? p.s("scale") : (minor ? "minor" : "major");
    int key = tonic;
    if (p.s("key") != "auto")
        key = int(std::find(NOTE_NAMES.begin(), NOTE_NAMES.end(), p.s("key")) - NOTE_NAMES.begin());
    const auto allowed = scale_set(key, scale);
    const Vec tgt = snap_targets(midi, allowed);
    Vec c(midi.size());
    for (size_t i = 0; i < c.size(); ++i) c[i] = voiced[i] ? tgt[i] - midi[i] : 0.0;
    const double tol = p.f("tolerance") / 100.0;
    if (tol > 0)
        for (auto& v : c) v = std::fabs(v) <= tol ? 0.0 : v - (v > 0 ? 1 : -1) * tol;
    const double tau = p.f("retune_ms") / 1000.0;
    const double slow = 1.0 + 3.0 * p.f("humanize");
    Vec out(c.size());
    double s = 0.0;
    long held = 0;
    bool have_prev = false;
    double prev = 0.0;
    for (size_t i = 0; i < c.size(); ++i) {
        const bool have = voiced[i];
        const double cur = tgt[i];
        held = (have && have_prev && cur == prev) ? held + 1 : 0;
        have_prev = have;
        prev = cur;
        const double tt = tau * (held * hop_s > 0.12 ? slow : 1.0);
        const double alpha = tt <= 0 ? 1.0 : 1.0 - std::exp(-hop_s / tt);
        s += alpha * (c[i] - s);
        out[i] = s;
    }
    return out;
}

// Doppler two-tap variable pitch shifter (ratio per sample), latency-compensated
Stereo pitch_shift(const Stereo& x, const Vec& ratio, int sr, double win_s) {
    const size_t n = x.size();
    const double Wn = std::max(64.0, win_s * sr);
    Vec d1(n), d2(n), g1(n);
    double acc = 0.0;
    for (size_t i = 0; i < n; ++i) {
        acc += (1.0 - ratio[i]) / Wn;
        double phi = std::fmod(acc, 1.0);
        if (phi < 0) phi += 1.0;
        d1[i] = phi * Wn;
        d2[i] = std::fmod(phi + 0.5, 1.0) * Wn;
        const double sp = std::sin(PI * phi);
        g1[i] = sp * sp;
    }
    const size_t lat = size_t(Wn / 2);
    Stereo y(n);
    for (int ch = 0; ch < 2; ++ch) {
        const Vec v1 = frac_read(x.ch(ch), d1), v2 = frac_read(x.ch(ch), d2);
        Vec& o = y.ch(ch);
        for (size_t i = 0; i + lat < n; ++i) {
            const size_t j = i + lat;
            o[i] = v1[j] * g1[j] + v2[j] * (1.0 - g1[j]);
        }
    }
    return y;
}

class TuneSmith final : public Effect {
public:
    TuneSmith() {
        name = "tunesmith";
        label = "TuneSmith";
        style = "automatic pitch correction (Antares Auto-Tune-type)";
        description = "tracks monophonic pitch (YIN) and pulls it to the song key/scale; retune_ms 0 = hard robotic "
                      "snap, 20-80 natural, 150+ gentle; humanize relaxes sustained notes; tolerance leaves notes "
                      "within N cents";
        roles = {"lead"};
        std::vector<std::string> ranges;
        for (const auto& [k, _] : RANGES) ranges.push_back(k);
        params = {
            P_enum("key", "auto", keys_opts(), "KEY", "auto = the song's key"),
            P_enum("scale", "auto", TS_SCALES, "SCALE", "auto = song major/minor"),
            P_enum("range", "alto_tenor", ranges, "INPUT TYPE"),
            P_float("retune_ms", 20.0, 0, 400, "ms", "RETUNE SPEED"),
            P_float("humanize", 0.0, 0, 1, "", "HUMANIZE"),
            P_float("tolerance", 0.0, 0, 50, "ct", "FLEX TUNE"),
            P_float("amount", 1.0, 0, 1, "", "AMOUNT"),
            P_int("transpose", 0, -12, 12, "TRANSPOSE"),
            P_float("mix", 1.0, 0, 1, "", "MIX"),
        };
        presets = {
            {"Natural", {{"retune_ms", 45}, {"humanize", 0.4}, {"tolerance", 8}}},
            {"Pop Tight", {{"retune_ms", 15}, {"humanize", 0.15}}},
            {"Hard Snap", {{"retune_ms", 0}, {"humanize", 0.0}, {"tolerance", 0}}},
            {"Gentle Guide", {{"retune_ms", 160}, {"humanize", 0.6}, {"tolerance", 15}, {"amount", 0.7}}},
            {"Octave Up Chip", {{"retune_ms", 0}, {"transpose", 12}, {"mix", 0.8}}},
        };
    }

    Stereo process(const Stereo& x, const Params& p, RenderCtx& ctx) const override {
        const int sr = ctx.sr;
        double lo = 90.0, hi = 800.0;
        for (const auto& [k, v] : RANGES)
            if (k == p.s("range")) { lo = v.first; hi = v.second; }
        const size_t hop = 256;
        const PitchTrack tr = detect_pitch(x.mid(), sr, lo, hi, hop);
        Vec midi(tr.f0.size());
        for (size_t i = 0; i < midi.size(); ++i) midi[i] = tr.voiced[i] ? hz_midi(std::max(tr.f0[i], 1.0)) : 0.0;
        const Vec s = correction_curve(midi, tr.voiced, p, ctx.tonic, ctx.minor, double(hop) / sr);
        Vec semis(s.size());
        bool any = false;
        for (size_t i = 0; i < s.size(); ++i) {
            semis[i] = p.f("amount") * s[i] + p.i("transpose");
            any = any || std::fabs(semis[i]) > 1e-4;
        }
        if (!any) return x;
        Vec cx(tr.centers.size());
        for (size_t i = 0; i < cx.size(); ++i) cx[i] = double(tr.centers[i]);
        Vec idx(x.size());
        for (size_t i = 0; i < idx.size(); ++i) idx[i] = double(i);
        Vec ratio = interp(idx, cx, semis);
        for (auto& r : ratio) r = std::pow(2.0, r / 12.0);
        const Stereo y = pitch_shift(x, ratio, sr, std::max(0.02, 2.2 / lo));
        const double mix = p.f("mix");
        Stereo out(x.size());
        for (size_t i = 0; i < x.size(); ++i) {
            out.l[i] = x.l[i] * (1.0 - mix) + y.l[i] * mix;
            out.r[i] = x.r[i] * (1.0 - mix) + y.r[i] * mix;
        }
        return out;
    }
};

}  // namespace

PMG_PLUGIN_FACTORY(TuneSmith, make_tunesmith)

}  // namespace pmg::dsp
