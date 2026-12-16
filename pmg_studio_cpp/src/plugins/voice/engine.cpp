// VoxLyra voice engine: phoneme segments + pitch track -> audio (port of pmg_dsp/voice/engine.py, voices.py,
// profile.py and fx.py).
//
// Source-filter synthesis in two halves:
//   * voiced = harmonic additive synthesis. Every 5 ms frame evaluates a cascade-formant envelope (5 resonators,
//     higher-pole correction, nasal pole/zero, glottal tilt, optional recorded-voice colour) at the harmonics k*f0,
//     normalises the frame and sums  A_k(t) sin(2 pi k phi(t) + theta_k(t)). The per-frame (A_k, theta_k) pairs are
//     interpolated as complex gains and the harmonic phasors come from one rotation per sample, which keeps the
//     cost at a few multiplies per harmonic.
//   * noise = STFT synthesis (sqrt-Hann, 50 % overlap) of frication bursts, aspiration and breath.
// Formant targets are held per segment and smoothed (~35 ms), which gives the consonant-vowel transitions.
#include "pmg/fft.h"
#include "pmg/json.h"
#include "pmg/plugins/dspcore.h"
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"
#include "pmg/plugins/voice.h"

#include <complex>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

namespace fs = std::filesystem;

namespace pmg::dsp::voice {
namespace {
#include "../data/studio_vowels.inc"

constexpr double BW[5] = {75.0, 95.0, 140.0, 200.0, 260.0};
constexpr double HPC[3][2] = {{5500.0, 500.0}, {6500.0, 600.0}, {7500.0, 700.0}};   // missing tube poles
constexpr size_t NOISE_NFFT = 512;
constexpr double LEVEL = 0.16;      // rms of a full-voice frame before the plugin's volume
constexpr double H1_BOOST = 8.0;    // dB added to the first harmonic

using cd = std::complex<double>;

inline double res_db(double f, double F, double B) {   // cascade-resonator magnitude (dB), unity at DC
    const double F2 = F * F;
    const double d = F2 - f * f;
    return 20.0 * std::log10(F2 / std::sqrt(d * d + (B * f) * (B * f) + 1e-9) + 1e-12);
}

double formant_phase(double f, double F1, double F2, double F3, double fsc) {
    const double Fs[5] = {F1, F2, F3, 3500.0 * fsc, 4500.0 * fsc};
    double ph = 0.0;
    for (int i = 0; i < 5; ++i) ph += std::atan2(BW[i] * f, Fs[i] * Fs[i] - f * f);
    return ph;
}

// np.hanning(n+2)[1:-1] normalised, edge-padded "same" convolution
Vec smooth_h(Vec x, int n) {   // by value: GCC 13 flags a false -Warray-bounds on the short-input copy
    if (n <= 1 || x.size() < 2) return x;
    Vec k(static_cast<size_t>(n));   // np.hanning(n + 2)[1:-1]
    for (int j = 0; j < n; ++j) k[size_t(j)] = 0.5 - 0.5 * std::cos(TWO_PI * double(j + 1) / double(n + 1));
    double s = 0.0;
    for (double v : k) s += v;
    for (auto& v : k) v /= s;
    const size_t L = x.size(), pad = size_t(n);
    Vec xp(L + 2 * pad);
    for (size_t i = 0; i < xp.size(); ++i) xp[i] = x[i < pad ? 0 : (i - pad >= L ? L - 1 : i - pad)];
    const size_t c = (size_t(n) - 1) / 2;
    Vec y(L);
    for (size_t i = 0; i < L; ++i) {
        double acc = 0.0;
        for (size_t j = 0; j < size_t(n); ++j) acc += xp[pad + i + c - j] * k[j];
        y[i] = acc;
    }
    return y;
}

void fill_nan(Vec& a) {   // forward / back fill: holds the nearest phoneme target through silences
    long first = -1;
    for (size_t i = 0; i < a.size(); ++i)
        if (!std::isnan(a[i])) { first = long(i); break; }
    if (first < 0) { std::fill(a.begin(), a.end(), 0.0); return; }
    for (long i = 0; i < first; ++i) a[size_t(i)] = a[size_t(first)];
    for (size_t i = size_t(first) + 1; i < a.size(); ++i)
        if (std::isnan(a[i])) a[i] = a[i - 1];
}

// Shared noise spectra (by noise id) for one sample rate's 512-point bins.
const Vec& noise_curve(int id, const Vec& bins, int sr) {
    static std::mutex mu;
    static std::map<std::pair<int, int>, Vec> cache;
    std::lock_guard<std::mutex> lk(mu);
    auto key = std::make_pair(id, sr);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    const Ph* src = nullptr;
    for (const char* s : {"S", "SH", "F", "TH", "P", "T", "K"}) {
        const Ph* p = find_ph(s);
        if (p && p->noise_id == id) { src = p; break; }
    }
    Vec c(bins.size(), 0.0);
    if (src) {
        for (const auto& nz : src->noise)
            for (size_t i = 0; i < bins.size(); ++i) {
                const double z = (bins[i] - nz.fc) / (nz.bw / 2.0);
                c[i] += std::pow(10.0, nz.g / 20.0) * std::exp(-0.5 * z * z);
            }
        double ms = 0.0;
        for (size_t i = 0; i < c.size(); ++i) {
            if (bins[i] < 200) c[i] *= 0.1;
            ms += c[i] * c[i];
        }
        const double r = std::sqrt(ms / double(c.size())) + 1e-12;
        for (auto& v : c) v /= r;
    }
    return cache.emplace(key, std::move(c)).first->second;
}

// Per-frame control tracks built from the segment list.
struct Tracks {
    size_t n = 0;
    std::array<Vec, 3> F;
    Vec av, af, asp, nas, bar, f0;
    std::array<Vec, 5> W;
    std::vector<int> nid;
    std::vector<char> voice_on, noise_on;

    Tracks(const Score& score, const VoiceCfg& cfg) {
        const size_t Fn = score.frames();
        n = Fn;
        for (auto& f : F) f.assign(Fn, NAN);
        av.assign(Fn, 0.0); af = av; asp = av; nas = av; bar = av;
        for (auto& w : W) w.assign(Fn, 0.0);
        nid.assign(Fn, -1);
        std::vector<const Seg*> segs;
        for (const auto& s : score.segs)
            if (s.t1 > s.t0 && find_ph(s.sym)) segs.push_back(&s);
        struct Hh { size_t a, b; };
        struct Vot { size_t na, k; double ga; };
        std::vector<Hh> hh;
        std::vector<Vot> vot;
        auto frame = [Fn](double t) { return long(std::nearbyint(t / HOP_S)); };
        for (size_t i = 0; i < segs.size(); ++i) {
            const Seg& s = *segs[i];
            const size_t a = size_t(std::max(0L, std::min(long(Fn) - 1, frame(s.t0))));
            const size_t b = size_t(std::max(long(a) + 1, std::min(long(Fn), frame(s.t1))));
            const Ph& ph = *find_ph(s.sym);
            const double g = s.gain;
            if (ph.kind == "asp") {
                hh.push_back({a, b});
                for (size_t j = a; j < b; ++j) asp[j] = ph.af * g;
                continue;
            }
            for (size_t j = a; j < b; ++j)
                for (int c = 0; c < 3; ++c) F[c][j] = ph.F[size_t(c)];
            for (const auto& [ci, w] : ph.card)
                for (size_t j = a; j < b; ++j) W[size_t(ci)][j] = w;
            if (ph.kind == "vowel" || ph.kind == "glide" || ph.kind == "liquid") {
                for (size_t j = a; j < b; ++j) av[j] = ph.av * g;
            } else if (ph.kind == "nasal") {
                for (size_t j = a; j < b; ++j) { av[j] = ph.av * g; nas[j] = 1.0; }
            } else if (ph.kind == "fric") {
                for (size_t j = a; j < b; ++j) {
                    av[j] = ph.av * g;
                    af[j] = ph.af * g * cfg.consonants;
                    nid[j] = ph.noise_id;
                }
            } else if (ph.kind == "stop" || ph.kind == "affr") {
                const long L = long(b - a);
                const long rel = ph.kind == "stop" ? std::max(1L, std::min(5L, long(std::nearbyint(double(L) * 0.35))))
                                                   : std::max(2L, long(std::nearbyint(double(L) * 0.6)));
                const size_t c_end = size_t(std::max(0L, long(b) - rel));
                for (size_t j = a; j < c_end; ++j) {
                    av[j] = ph.av * g;
                    bar[j] = ph.voiced ? 1.0 : 0.0;
                }
                const size_t m = b - c_end;
                for (size_t j = c_end; j < b; ++j) {
                    av[j] = (ph.voiced ? ph.av * 0.8 : 0.0) * g;
                    const double lin = m > 1 ? 1.0 - 0.55 * double(j - c_end) / double(m - 1) : 1.0;
                    af[j] = ph.af * g * cfg.consonants * (ph.kind == "stop" ? lin : 1.0);
                    nid[j] = ph.noise_id;
                }
                // aspiration into a following voiced sound (p t k ch)
                if (!ph.voiced && i + 1 < segs.size() && find_ph(segs[i + 1]->sym)->voiced &&
                    segs[i + 1]->t0 - s.t1 < 0.02) {
                    const size_t na = size_t(std::max(0L, std::min(long(Fn) - 1, frame(segs[i + 1]->t0))));
                    const size_t k = size_t(std::min(11L, std::max(2L, long(std::nearbyint((segs[i + 1]->t1 - segs[i + 1]->t0) / HOP_S * 0.35)))));
                    vot.push_back({na, k, 0.5 * g * std::min(1.2, cfg.consonants)});
                }
            }
        }
        for (const auto& v : vot) {   // voice-onset time after p t k ch: breathy release, voicing fades in
            for (size_t q = 0; q < v.k && v.na + q < Fn; ++q) {
                const double r = v.k > 1 ? double(q) / double(v.k - 1) : 0.0;
                asp[v.na + q] = std::max(asp[v.na + q], v.ga * (1.0 - r));
                av[v.na + q] *= std::pow(r, 1.5);
            }
        }
        for (auto& f : F) fill_nan(f);
        for (const auto& h : hh) {   // HH takes the formants of the vowel it leads into
            const size_t src = std::min(Fn - 1, h.b + 1);
            for (size_t j = h.a; j < h.b; ++j)
                for (int c = 0; c < 3; ++c) F[c][j] = F[c][src];
        }
        for (auto& f : F) f = smooth_h(f, 7);
        auto with_amp = [&](const Vec& x, int k) {
            Vec y = smooth_h(x, k);
            for (size_t j = 0; j < Fn; ++j) y[j] *= j < score.amp.size() ? score.amp[j] : 0.0;
            return y;
        };
        av = with_amp(av, 3);
        af = with_amp(af, 2);
        asp = with_amp(asp, 2);
        nas = smooth_h(nas, 4);
        bar = smooth_h(bar, 2);
        for (auto& w : W) w = smooth_h(w, 8);
        f0.resize(Fn);
        for (size_t j = 0; j < Fn; ++j) f0[j] = std::max(j < score.f0.size() ? score.f0[j] : 30.0, 30.0);
        voice_on.resize(Fn);
        noise_on.resize(Fn);
        for (size_t j = 0; j < Fn; ++j) {
            voice_on[j] = av[j] > 1e-4;
            noise_on[j] = (af[j] + asp[j] + av[j] * (cfg.breath + 0.02)) > 1e-4;
        }
    }
};

// The colour curve of one frame: W . corr + (1 - clip(sum W)) * corr_mean, on the GRID.
void colour_curve(const Tracks& T, size_t j, const Profile& prof, double* out) {
    double ws = 0.0;
    for (int v = 0; v < 5; ++v) ws += T.W[size_t(v)][j];
    const double rest = 1.0 - clip(ws, 0.0, 1.0);
    for (int g = 0; g < GRID_N; ++g) {
        double c = rest * prof.corr_mean[size_t(g)];
        for (int v = 0; v < 5; ++v) c += T.W[size_t(v)][j] * prof.corr[size_t(v)][size_t(g)];
        out[g] = c;
    }
}

// Envelope (dB) at frequency f for frame j; colour: the frame's curve or nullptr.
struct EnvCtx {
    const Tracks& T;
    const VoiceCfg& cfg;
    double fsc;
    bool use_nasal_bar;
};
inline double envelope_db(const EnvCtx& e, size_t j, double f, double f0, const double* colour) {
    const VoiceCfg& cfg = e.cfg;
    double F1 = e.T.F[0][j] * e.fsc;
    if (cfg.f1_tune && f0 > 0) F1 = std::max(F1, f0 * 1.08);
    double db = formant_db(f, F1, e.T.F[1][j] * e.fsc, e.T.F[2][j] * e.fsc, e.fsc, cfg.bw_scale);
    if (e.use_nasal_bar) {
        const double nas = e.T.nas[j];
        if (cfg.nasal > 0 && nas > 0) {   // nasal murmur: low pole, anti-resonance near 1.2 kHz, damped highs
            const double zero = -res_db(f, 1200.0 * e.fsc, 300.0);
            const double nasal = res_db(f, 260.0 * e.fsc, 100.0) * 0.5 + zero - 8.0 * std::log2(1.0 + f / 1500.0);
            db += nas * cfg.nasal * (nasal - 0.6 * db + 6.0);
        }
        const double bar = e.T.bar[j];
        if (bar > 0) db -= bar * 40.0 * std::log10(1.0 + (f / 450.0) * (f / 450.0));
    }
    if (colour) {
        const double pos = clip(f / (GRID_HZ * e.fsc / cfg.fscale), 0.0, GRID_N - 1.001);
        const int i0 = int(pos);
        const double w = pos - i0;
        db += cfg.likeness * (colour[i0] * (1.0 - w) + colour[i0 + 1] * w);
    }
    return db;
}

}  // namespace

size_t frames_for(double dur) { return size_t(std::ceil(std::max(0.0, dur) / HOP_S)) + 3; }

double tilt_alpha(double tension, double buzz) { return std::max(0.15, 1.25 - 0.8 * tension - 0.6 * buzz); }

double formant_db(double f, double F1, double F2, double F3, double fsc, double bw_scale) {
    double db = res_db(f, F1, BW[0] * bw_scale) + res_db(f, F2, BW[1] * bw_scale) + res_db(f, F3, BW[2] * bw_scale) +
                res_db(f, 3500.0 * fsc, BW[3] * bw_scale) + res_db(f, 4500.0 * fsc, BW[4] * bw_scale);
    for (const auto& h : HPC) db += res_db(f, h[0] * fsc, h[1]);
    return db;
}

Vec render(const Score& score, const VoiceCfg& cfg, int sr, Rng& rng, double formant_shift, std::optional<size_t> n_opt) {
    const size_t n = n_opt ? *n_opt : size_t(std::ceil(score.dur * sr));
    Vec out(n, 0.0);
    if (n == 0 || score.segs.empty() || score.frames() < 2) return out;
    const Tracks T(score, cfg);
    const double fsc = cfg.fscale * std::pow(2.0, formant_shift / 12.0);
    const Profile* prof = (cfg.profile && cfg.likeness > 0) ? cfg.profile.get() : nullptr;
    const double H = HOP_S * sr;
    const double fmax = std::min(cfg.fmax, 0.45 * sr);
    const double alpha = tilt_alpha(cfg.tension, cfg.buzz);
    const EnvCtx E{T, cfg, fsc, true};
    std::array<double, GRID_N> colour{};

    // ---------------- voiced: harmonic synthesis
    const size_t chunk = std::max<size_t>(256, size_t(0.25 * sr));
    double phase = rng.random();
    std::vector<cd> C;      // (frames in chunk) x K complex gains
    Vec fk_db;
    for (size_t s0 = 0; s0 < n; s0 += chunk) {
        const size_t s1 = std::min(n, s0 + chunk), S = s1 - s0;
        std::vector<size_t> fi(S);
        Vec fw(S), cyc(S);
        double acc = phase;
        for (size_t q = 0; q < S; ++q) {
            const double t = double(s0 + q) / H;
            fi[q] = size_t(std::max(0L, std::min(long(T.n) - 2, long(t))));
            fw[q] = clip(t - double(fi[q]), 0.0, 1.0);
            acc += (T.f0[fi[q]] * (1.0 - fw[q]) + T.f0[fi[q] + 1] * fw[q]) / sr;
            cyc[q] = acc;
        }
        phase = std::fmod(acc, 1.0);
        const size_t a = fi.front(), b = std::min(T.n, fi.back() + 2);
        bool any = false;
        for (size_t j = a; j < b && !any; ++j) any = T.voice_on[j];
        if (!any) continue;
        double fmin0 = 1e9;
        for (size_t j = a; j < b; ++j) fmin0 = std::min(fmin0, T.f0[j]);
        const size_t K = size_t(std::min(160.0, std::max(1.0, std::floor(fmax / std::max(25.0, fmin0)))));
        const size_t NF = b - a;
        C.assign(NF * K, cd(0.0, 0.0));
        fk_db.resize(K);
        for (size_t r = 0; r < NF; ++r) {
            const size_t j = a + r;
            const double f0 = T.f0[j];
            if (prof) colour_curve(T, j, *prof, colour.data());
            double ss = 0.0;
            for (size_t k = 1; k <= K; ++k) {
                const double fk = f0 * double(k);
                double db = envelope_db(E, j, fk, f0, prof ? colour.data() : nullptr) - alpha * 20.0 * std::log10(double(k));
                if (k == 1) db += H1_BOOST;
                if (k == 2) db += H1_BOOST * 0.35;
                const double A = std::pow(10.0, db / 20.0) * clip((fmax - fk) / 400.0, 0.0, 1.0);
                fk_db[k - 1] = A;
                ss += A * A;
            }
            const double norm = T.av[j] * LEVEL / (std::sqrt(ss / 2.0) + 1e-12);
            const double F1p = std::max(T.F[0][j] * fsc, f0 * 1.08), F2p = T.F[1][j] * fsc, F3p = T.F[2][j] * fsc;
            for (size_t k = 1; k <= K; ++k) {
                const double th = -formant_phase(f0 * double(k), F1p, F2p, F3p, fsc);
                C[r * K + k - 1] = std::polar(fk_db[k - 1] * norm, th);
            }
        }
        for (size_t q = 0; q < S; ++q) {
            const size_t r = fi[q] - a;
            const double w1 = fw[q], w0 = 1.0 - w1;
            const cd* c0 = &C[r * K];
            const cd* c1 = &C[std::min(NF - 1, r + 1) * K];
            const double ph = TWO_PI * (cyc[q] - std::floor(cyc[q]));
            const cd z(std::cos(ph), std::sin(ph));
            cd w = z;
            double y = 0.0;
            for (size_t k = 0; k < K; ++k) {
                const cd g = c0[k] * w0 + c1[k] * w1;
                y += w.real() * g.imag() + w.imag() * g.real();   // Im(w * g)
                w *= z;
            }
            out[s0 + q] += y;
        }
    }

    // ---------------- noise: frication / aspiration / breath via STFT synthesis
    const size_t N = NOISE_NFFT, hop = N / 2, NB = N / 2 + 1;
    Vec win(N), bins(NB), hp(NB);
    for (size_t i = 0; i < N; ++i) win[i] = std::sqrt(0.5 - 0.5 * std::cos(TWO_PI * double(i) / double(N)));
    for (size_t i = 0; i < NB; ++i) {
        bins[i] = double(i) * sr / double(N);
        hp[i] = clip((bins[i] - 300.0) / 900.0, 0.0, 1.0);
    }
    const size_t nf = (n + N) / hop + 1;
    const double gain_cal = std::sqrt(double(N) / 2.0);
    Vec ybuf((nf + 2) * hop + N, 0.0);
    const EnvCtx EN{T, cfg, fsc, false};
    Vec mag(NB);
    std::vector<Complex> spec(NB);
    for (size_t j = 0; j < nf; ++j) {
        const size_t fp = size_t(std::min(double(T.n - 1), double(j * hop) / H));
        if (!T.noise_on[fp]) continue;
        const double af = T.af[fp], asp = T.asp[fp], brt = T.av[fp] * cfg.breath;
        std::fill(mag.begin(), mag.end(), 0.0);
        bool any = false;
        if (asp > 1e-5 || brt > 1e-5) {
            if (prof) colour_curve(T, fp, *prof, colour.data());
            double ms = 0.0;
            for (size_t i = 0; i < NB; ++i) {
                mag[i] = std::pow(10.0, envelope_db(EN, fp, std::max(bins[i], 1e-9), 0.0, prof ? colour.data() : nullptr) / 20.0) * hp[i];
                ms += mag[i] * mag[i];
            }
            const double g = (asp + brt * 0.55) / (std::sqrt(ms / double(NB)) + 1e-12);
            for (auto& v : mag) v *= g;
            any = true;
        }
        if (T.nid[fp] >= 0 && af > 1e-5) {
            const Vec& c = noise_curve(T.nid[fp], bins, sr);
            for (size_t i = 0; i < NB; ++i) mag[i] += c[i] * af;
            any = true;
        }
        if (!any) continue;
        for (size_t i = 0; i < NB; ++i) {
            const double re = rng.normal(), im = rng.normal();
            spec[i] = Complex(re, im) * (mag[i] * LEVEL * gain_cal);
        }
        const Vec fr = pmg::irfft(spec, N);
        for (size_t i = 0; i < N; ++i) ybuf[j * hop + i] += fr[i] * win[i];
    }
    for (size_t i = 0; i < n; ++i) out[i] += ybuf[N / 2 + i];
    return out;
}

// ============================================================================ voices
const std::vector<std::pair<std::string, VoiceDef>> VOICES = {
    {"studio", {1.06, 0.50, 0.12, 0.90, 170.0, 57, "studio", "Studio (your vowels)"}},
    {"my_voice", {1.06, 0.50, 0.12, 0.90, 170.0, 57, "my_voice", "My Voice (profile)"}},
    {"soprano", {1.20, 0.55, 0.10, 0.80, 215.0, 72, "", "Soprano"}},
    {"alto", {1.13, 0.50, 0.12, 0.85, 185.0, 64, "", "Alto"}},
    {"tenor", {1.00, 0.55, 0.08, 0.85, 125.0, 57, "", "Tenor"}},
    {"bass", {0.90, 0.45, 0.07, 0.90, 98.0, 45, "", "Bass"}},
    {"child", {1.32, 0.45, 0.15, 1.00, 270.0, 72, "", "Child"}},
    {"robot", {1.00, 0.85, 0.00, 0.70, 115.0, 57, "", "Robot", 0.8}},
    {"whisper", {1.08, 0.20, 0.90, 1.10, 165.0, 60, "", "Whisper", 0.0, 0.3}},
};

const std::vector<std::pair<std::string, ScatDef>> SCAT = {
    {"ah", {{}, "AA", {}}},   {"ooh", {{}, "UW", {}}},    {"oh", {{}, "AO", {}}},  {"ee", {{}, "IY", {}}},
    {"la", {{"L"}, "AA", {}}}, {"doo", {{"D"}, "UW", {}}}, {"na", {{"N"}, "AA", {}}}, {"ba", {{"B"}, "AA", {}}},
    {"mmm", {{}, "M", {}}},   {"dah", {{"D"}, "AA", {}}}};

const VoiceDef& voice_def(const std::string& name) {
    for (const auto& [k, v] : VOICES)
        if (k == name) return v;
    return VOICES.front().second;
}
std::vector<std::string> voice_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : VOICES) v.push_back(k);
    return v;
}
std::vector<std::string> scat_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : SCAT) v.push_back(k);
    return v;
}

VoiceCfg voice_cfg(const Params& p) {
    const std::string vname = p.has("voice") ? p.s("voice") : std::string("studio");
    const VoiceDef& v = voice_def(vname);
    auto prof = v.profile.empty() ? nullptr : load_profile(v.profile);
    const double robot = p.f("robot", 0.0);
    VoiceCfg c;
    c.fscale = v.fscale;
    c.tension = clip(0.5 * v.tension + 0.5 * p.f("tension", 0.5) + 0.3 * robot, 0.0, 1.0);
    c.breath = std::min(1.5, v.breath + p.f("breath", 0.0));
    c.bw_scale = v.bw;
    c.consonants = p.f("consonants", 1.0);
    c.likeness = prof ? p.f("likeness", 0.0) : 0.0;
    c.profile = prof;
    c.buzz = std::min(1.0, v.buzz + robot);
    return c;
}

// ============================================================================ profile
namespace {
const char* const CARD_PH[5] = {"AA", "EH", "IY", "AO", "UW"};   // a e i o u

Vec grid() {
    Vec g(GRID_N);
    for (int i = 0; i < GRID_N; ++i) g[size_t(i)] = i * GRID_HZ;
    return g;
}

Vec num_vec(const JsonValue& a) {
    Vec v;
    if (!a.is_array()) return v;
    for (const auto& x : a.as_array()) v.push_back(x.is_number() ? x.as_number() : NAN);
    return v;
}

std::mutex g_prof_mu;
std::shared_ptr<const Profile> g_studio;
std::shared_ptr<const Profile> g_user;
std::optional<fs::file_time_type> g_user_mtime;
}  // namespace

std::string Profile::to_json() const {
    JsonValue::Object o;
    o["name"] = JsonValue(name.substr(0, 48));
    o["version"] = JsonValue(1);
    o["grid_hz"] = JsonValue(GRID_HZ);
    o["grid_n"] = JsonValue(GRID_N);
    o["fscale"] = JsonValue(fscale);
    o["f0_median"] = JsonValue(std::round(f0_median * 10.0) / 10.0);
    JsonValue::Array vs;
    for (const auto& v : vowels) vs.push_back(JsonValue(v));
    o["vowels"] = JsonValue(vs);
    auto arr = [](const Vec& v) {
        JsonValue::Array a;
        a.reserve(v.size());
        for (double x : v) a.emplace_back(std::round(x * 100.0) / 100.0);
        return JsonValue(std::move(a));
    };
    JsonValue::Object c;
    for (int i = 0; i < 5; ++i) c[std::string(1, CARDINALS[size_t(i)])] = arr(corr[size_t(i)]);
    o["corr"] = JsonValue(c);
    o["corr_mean"] = arr(corr_mean);
    return JsonValue(o).dump();
}

Profile profile_from_json(const std::string& text) {
    const JsonValue d = JsonValue::parse(text);
    if (!d.is_object()) throw PluginError("profile: not a JSON object");
    Profile p;
    p.name = d["name"].is_string() ? d["name"].as_string().substr(0, 48) : "voice";
    p.fscale = d["fscale"].is_number() ? d["fscale"].as_number() : 0.0;
    p.f0_median = d["f0_median"].is_number() ? d["f0_median"].as_number() : 0.0;
    if (d["vowels"].is_array())
        for (const auto& v : d["vowels"].as_array())
            if (v.is_string()) p.vowels.push_back(v.as_string().substr(0, 1));
    p.corr_mean = num_vec(d["corr_mean"]);
    const JsonValue& c = d["corr"];
    if (!(p.fscale >= 0.7 && p.fscale <= 1.6) || p.corr_mean.size() != GRID_N || !c.is_object())
        throw PluginError("profile failed validation");
    for (int i = 0; i < 5; ++i) {
        p.corr[size_t(i)] = num_vec(c[std::string(1, CARDINALS[size_t(i)])]);
        if (p.corr[size_t(i)].size() != GRID_N) throw PluginError("profile failed validation");
        for (double x : p.corr[size_t(i)])
            if (!std::isfinite(x)) throw PluginError("profile failed validation");
    }
    for (double x : p.corr_mean)
        if (!std::isfinite(x)) throw PluginError("profile failed validation");
    return p;
}

std::string user_profile_path() { return (fs::path(presets_dir()) / "voxlyra" / "my_voice.json").string(); }

std::shared_ptr<const Profile> load_profile(const std::string& which) {
    std::lock_guard<std::mutex> lk(g_prof_mu);
    if (which == "my_voice") {
        const fs::path p = user_profile_path();
        std::error_code ec;
        if (fs::is_regular_file(p, ec)) {
            const auto mt = fs::last_write_time(p, ec);
            if (!ec && (!g_user || g_user_mtime != mt)) {
                g_user.reset();
                g_user_mtime = mt;
                if (fs::file_size(p, ec) < 200000 && !ec) {
                    try {
                        std::ifstream f(p, std::ios::binary);
                        std::stringstream ss;
                        ss << f.rdbuf();
                        g_user = std::make_shared<const Profile>(profile_from_json(ss.str()));
                    } catch (const std::exception&) {
                        g_user.reset();   // falls back to the studio profile
                    }
                }
            }
            if (g_user) return g_user;
        }
    }
    if (!g_studio) g_studio = std::make_shared<const Profile>(profile_from_json(kit::join_chunks(STUDIO_VOWELS)));
    return g_studio;
}

std::string save_user(const Profile& prof) {
    const std::string js = prof.to_json();
    profile_from_json(js);   // validates
    const fs::path p = user_profile_path();
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    if (ec) throw PluginError("cannot make " + p.parent_path().string());
    const fs::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw PluginError("cannot write " + p.string());
        f << js;
    }
    fs::rename(tmp, p, ec);
    if (ec) throw PluginError("cannot write " + p.string());
    std::lock_guard<std::mutex> lk(g_prof_mu);
    g_user.reset();
    return p.string();
}

Measured measure_vowel(const Vec& x, int sr, double fmin, double fmax) {
    Vec m = x;
    if (sr != 44100) {   // resample to the grid's analysis rate
        const size_t L = size_t(double(m.size()) * 44100.0 / sr);
        Vec r(L);
        for (size_t i = 0; i < L; ++i) {
            const double pos = double(i) * sr / 44100.0;
            const size_t i0 = size_t(pos);
            const double fr = pos - double(i0);
            r[i] = i0 + 1 < m.size() ? m[i0] * (1 - fr) + m[i0 + 1] * fr : (m.empty() ? 0.0 : m.back());
        }
        m.swap(r);
        sr = 44100;
    }
    if (m.size() > size_t(sr) * 20) m.resize(size_t(sr) * 20);
    const PitchTrack tr = detect_pitch(m, sr, fmin, fmax, 1024);
    const size_t N = 4096;
    const Vec w = hanning(N);
    Vec hz, dbs, f0s;
    int used = 0;
    Vec seg(N);
    for (size_t q = 0; q < tr.f0.size(); ++q) {
        const double f = tr.f0[q];
        const long a = long(tr.centers[q]) - long(N / 2);
        if (!tr.voiced[q] || a < 0 || size_t(a) + N > m.size() || f <= 0) continue;
        for (size_t i = 0; i < N; ++i) seg[i] = m[size_t(a) + i] * w[i];
        const auto S = pmg::rfft(seg, N);
        const int span = std::max(1, int(0.25 * f * N / sr));
        for (int k = 1; k <= int(8000.0 / f); ++k) {
            const long idx = long(std::nearbyint(k * f * N / sr));
            double mx = 0.0;
            for (long i = std::max(0L, idx - span); i <= idx + span && i < long(S.size()); ++i) mx = std::max(mx, std::abs(S[size_t(i)]));
            hz.push_back(k * f);
            dbs.push_back(20.0 * std::log10(mx + 1e-9));
        }
        f0s.push_back(f);
        ++used;
    }
    if (used < 5) throw PluginError("not enough steady voiced sound (sing the vowel for 2+ seconds)");
    const Vec G = grid();
    Measured r;
    r.env.assign(GRID_N, NAN);
    double hzmin = 1e18;
    for (double h : hz) hzmin = std::min(hzmin, h);
    for (int i = 0; i < GRID_N; ++i) {
        const double g = G[size_t(i)], bw = std::max(90.0, 0.07 * g);
        double ws = 0.0, acc = 0.0;
        for (size_t q = 0; q < hz.size(); ++q) {
            const double z = (hz[q] - g) / bw;
            const double wt = std::exp(-0.5 * z * z);
            ws += wt;
            acc += wt * dbs[q];
        }
        if (ws > 1e-6) r.env[size_t(i)] = acc / ws;
    }
    long first_lo = -1;
    for (int i = 0; i < GRID_N; ++i)
        if (G[size_t(i)] >= hzmin) { first_lo = i; break; }
    const double lo_val = first_lo >= 0 ? r.env[size_t(first_lo)] : 0.0;
    for (int i = 0; i < GRID_N; ++i)
        if (G[size_t(i)] < hzmin) r.env[size_t(i)] = lo_val;
    double mn = 1e18, mx = -1e18;
    for (double v : r.env)
        if (!std::isnan(v)) mn = std::min(mn, v);
    for (auto& v : r.env) {
        if (std::isnan(v)) v = mn;
        mx = std::max(mx, v);
    }
    for (auto& v : r.env) v -= mx;
    r.f0 = median(f0s);
    r.frames = used;
    return r;
}

Vec textbook_db(char vowel, double fscale, double f0, double tension) {
    const int vi = int(std::find(CARDINALS.begin(), CARDINALS.end(), vowel) - CARDINALS.begin());
    if (vi >= 5) throw PluginError("vowel keys are a e i o u");
    const Ph& ph = *find_ph(CARD_PH[vi]);
    const Vec G = grid();
    Vec db(GRID_N);
    const double F1 = std::max(ph.F[0] * fscale, f0 * 1.08);
    double mx = -1e18;
    for (int i = 0; i < GRID_N; ++i) {
        const double g = std::max(G[size_t(i)], 1.0);
        double d = formant_db(g, F1, ph.F[1] * fscale, ph.F[2] * fscale, fscale);
        d -= tilt_alpha(tension) * 20.0 * std::log10(std::max(g / f0, 1.0));
        db[size_t(i)] = d;
        mx = std::max(mx, d);
    }
    for (auto& v : db) v -= mx;
    return db;
}

Profile build_profile(const std::map<char, Measured>& measured, const std::string& name) {
    std::vector<char> vs;
    for (char v : CARDINALS)
        if (measured.count(v)) vs.push_back(v);
    if (vs.empty()) throw PluginError("need at least one of the vowels a e i o u");
    Vec f0s;
    for (char v : vs) f0s.push_back(measured.at(v).f0);
    const double f0 = median(f0s);
    const Vec G = grid();
    std::vector<size_t> band;
    for (int i = 0; i < GRID_N; ++i)
        if (G[size_t(i)] > 150 && G[size_t(i)] < 3600) band.push_back(size_t(i));
    double best_err = 1e300, fscale = 1.0;
    for (int s = 0; s < 57; ++s) {   // np.arange(0.85, 1.42, 0.01)
        const double fs = 0.85 + 0.01 * s;
        double err = 0.0;
        for (char v : vs) {
            const Vec tb = textbook_db(v, fs, f0);
            const Vec& env = measured.at(v).env;
            double mean_d = 0.0;
            for (size_t i : band) mean_d += env[i] - tb[i];
            mean_d /= double(band.size());
            double e = 0.0;
            for (size_t i : band) {
                const double d = env[i] - tb[i] - mean_d;
                e += d * d;
            }
            err += e / double(band.size());
        }
        if (err < best_err) { best_err = err; fscale = std::round(fs * 100.0) / 100.0; }
    }
    Profile p;
    p.name = name.substr(0, 48);
    p.fscale = fscale;
    p.f0_median = f0;
    Vec kern = hanning(9);
    double ks = 0.0;
    for (double v : kern) ks += v;
    for (auto& v : kern) v /= ks;
    std::array<bool, 5> have{};
    for (char v : vs) {
        const size_t vi = size_t(std::find(CARDINALS.begin(), CARDINALS.end(), v) - CARDINALS.begin());
        const Vec tb = textbook_db(v, fscale, f0);
        const Vec& env = measured.at(v).env;
        Vec d(GRID_N), dband;
        for (int i = 0; i < GRID_N; ++i) d[size_t(i)] = env[size_t(i)] - tb[size_t(i)];
        for (size_t i : band) dband.push_back(d[i]);
        const double med = median(dband);
        for (auto& x : d) x -= med;
        Vec sm(GRID_N);
        for (int i = 0; i < GRID_N; ++i) {   // edge-padded 'valid' convolution with the 9-tap Hann
            double acc = 0.0;
            for (int j = 0; j < 9; ++j) acc += d[size_t(std::max(0, std::min(GRID_N - 1, i + 4 - j)))] * kern[size_t(j)];
            const double fade = clip((4800.0 - G[size_t(i)]) / 1200.0, 0.0, 1.0);   // colour where recordings are reliable
            sm[size_t(i)] = clip(acc, -12.0, 9.0) * fade;
        }
        p.corr[vi] = sm;
        have[vi] = true;
        p.vowels.push_back(std::string(1, v));
    }
    p.corr_mean.assign(GRID_N, 0.0);
    for (size_t vi = 0; vi < 5; ++vi)
        if (have[vi])
            for (int i = 0; i < GRID_N; ++i) p.corr_mean[size_t(i)] += p.corr[vi][size_t(i)] / double(vs.size());
    for (size_t vi = 0; vi < 5; ++vi)
        if (!have[vi]) p.corr[vi] = p.corr_mean;
    return p;
}

// ============================================================================ fx
namespace {
const Stereo& reverb_ir(double size, double damp, int sr) {
    static std::mutex mu;
    static std::map<std::tuple<long, long, int>, Stereo> cache;
    const double rt = 0.3 + 3.2 * size;
    const auto key = std::make_tuple(long(std::lround(rt * 100)), long(std::lround(damp * 100)), sr);
    std::lock_guard<std::mutex> lk(mu);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    Rng rng(7);
    const size_t m = size_t(rt * sr), pre = size_t(0.012 * sr);
    Stereo ir(m + pre);
    for (int c = 0; c < 2; ++c)
        for (size_t i = 0; i < m; ++i) ir.ch(c)[pre + i] = rng.normal() * std::exp(-6.9 * (double(i) / sr) / rt);
    ir = tv_filter(ir, 11000.0 * std::pow(2.0, -damp * 3.0), 0.0, "lp12", sr);
    for (int c = 0; c < 2; ++c) {
        double e = 0.0;
        for (double v : ir.ch(c)) e += v * v;
        const double g = 1.0 / (std::sqrt(e) + 1e-12);
        for (auto& v : ir.ch(c)) v *= g;
    }
    if (cache.size() > 8) cache.clear();
    return cache.emplace(key, std::move(ir)).first->second;
}
}  // namespace

void reverb(Stereo& x, double size, double mix, double damp, int sr) {
    if (mix <= 0 || x.size() == 0) return;
    const Stereo ir = reverb_ir(size, damp, sr);   // copy: the cache may be cleared by another thread
    const double dry = 1.0 - 0.4 * mix, wet = mix * 0.9;
    for (int c = 0; c < 2; ++c) {
        const Vec y = fft_convolve(x.ch(c), ir.ch(c));
        for (size_t i = 0; i < x.size(); ++i) x.ch(c)[i] = x.ch(c)[i] * dry + y[i] * wet;
    }
}

void chorus(Stereo& x, double rate, double depth_ms, double base_ms, double mix, int sr) {
    if (mix <= 0 || x.size() == 0) return;
    const Stereo src = x;
    const size_t n = x.size();
    for (int c = 0; c < 2; ++c) {
        const Vec& s = src.ch(c);
        Vec& o = x.ch(c);
        for (size_t i = 0; i < n; ++i) {
            const double t = double(i) / sr;
            const double d = (base_ms + depth_ms * 0.5 * (1.0 + std::sin(TWO_PI * rate * t + c * PI / 2))) * sr / 1000.0;
            const double pos = double(i) - d;
            const double fl = std::floor(pos);
            const long i0 = long(fl);
            const double fr = pos - fl;
            const double v0 = (i0 >= 0 && size_t(i0) < n) ? s[size_t(i0)] : 0.0;
            const double v1 = (i0 + 1 >= 0 && size_t(i0 + 1) < n) ? s[size_t(i0 + 1)] : 0.0;
            o[i] = s[i] * (1.0 - 0.5 * mix) + (v0 * (1 - fr) + v1 * fr) * mix;
        }
    }
}

}  // namespace pmg::dsp::voice
