// Listening tools: spectra, onsets, tempo, chroma, key (port of pmg_dsp/analysis.py).
#include "pmg/fft.h"
#include "pmg/plugins/shared.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <numeric>
#include <tuple>

namespace pmg::dsp::analysis {

const std::array<double, 12> KK_MAJOR = {6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
const std::array<double, 12> KK_MINOR = {6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17};

Vec mono(const Stereo& x) { return x.mid(); }

std::vector<Vec> stft_mag(const Vec& m_in, size_t nfft, size_t hop) {
    Vec m = m_in;
    if (m.size() < nfft) m.resize(nfft, 0.0);
    const size_t F = 1 + (m.size() - nfft) / hop;
    const Vec w = hanning(nfft);
    std::vector<Vec> out(F, Vec(nfft / 2 + 1));
    Vec buf(nfft);
    for (size_t f = 0; f < F; ++f) {
        const size_t a = f * hop;
        for (size_t i = 0; i < nfft; ++i) buf[i] = m[a + i] * w[i];
        const auto X = pmg::rfft(buf.data(), nfft);
        for (size_t k = 0; k < X.size(); ++k) out[f][k] = float(std::abs(X[k]));   // float32 like the original
    }
    return out;
}

std::pair<Vec, double> onset_env(const Vec& m, int sr, size_t nfft, size_t hop) {
    auto S = stft_mag(m, nfft, hop);
    for (auto& row : S)
        for (auto& v : row) v = std::log1p(v * 40.0);
    Vec env(S.size(), 0.0);
    for (size_t f = 1; f < S.size(); ++f) {
        double s = 0.0;
        for (size_t k = 0; k < S[f].size(); ++k) s += std::max(0.0, S[f][k] - S[f - 1][k]);
        env[f] = s;
    }
    return {env, double(hop) / sr};
}

std::vector<int> pick_onsets(const Vec& env, double hop_s, double sens, double min_gap_s) {
    const size_t n = env.size();
    if (n < 3) return {};
    const size_t w = std::max<size_t>(3, size_t(0.12 / hop_s));
    const Vec med = smooth(env, w * 2 + 1);
    Vec sq(n);
    for (size_t i = 0; i < n; ++i) sq[i] = (env[i] - med[i]) * (env[i] - med[i]);
    const Vec dv = smooth(sq, w * 4 + 1);
    const double emax = *std::max_element(env.begin(), env.end());
    const double k = 2.2 - 1.8 * clip(sens, 0, 1);
    std::vector<int> keep;
    long last = -1000000000L;
    const long gap = std::max(1L, long(min_gap_s / hop_s));
    for (size_t i = 1; i + 1 < n; ++i) {
        const double thr = med[i] + k * std::sqrt(std::max(dv[i], 0.0)) + 0.02 * emax;
        if (!(env[i] > thr && env[i] >= env[i - 1] && env[i] > env[i + 1])) continue;
        if (long(i) - last >= gap) {
            keep.push_back(int(i));
            last = long(i);
        } else if (env[i] > env[size_t(keep.back())]) {
            keep.back() = int(i);
            last = long(i);
        }
    }
    return keep;
}

std::pair<double, double> tempo(const Vec& env, double hop_s, double lo, double hi) {
    const size_t n = env.size();
    if (n < 16) return {0.0, 0.0};
    const double mu = mean(env);
    Vec e(n);
    bool any = false;
    for (size_t i = 0; i < n; ++i) { e[i] = env[i] - mu; any = any || e[i] != 0.0; }
    if (!any) return {0.0, 0.0};
    const size_t L = size_t(1) << size_t(std::ceil(std::log2(2.0 * n)));
    auto X = pmg::rfft(e, L);
    for (auto& c : X) c = std::norm(c);
    Vec ac = pmg::irfft(X, L);
    ac.resize(n);
    const double a0 = ac[0] + 1e-12;
    for (auto& v : ac) v /= a0;
    const long lag_lo = std::max(2L, long(60.0 / hi / hop_s));
    const long lag_hi = std::min(long(n / 4), long(60.0 / lo / hop_s));
    if (lag_hi <= lag_lo + 1) return {0.0, 0.0};
    double best = -1e300, bpm_best = 0.0;
    long lag_best = lag_lo;
    for (long lag = lag_lo; lag <= lag_hi; ++lag) {
        double comb = 0.0;
        for (auto [k, wgt] : {std::pair<long, double>{1, 1.0}, {2, 0.5}, {4, 0.25}}) {
            const long idx = lag * k;
            if (idx < long(n)) comb += wgt * std::max(ac[size_t(idx)], 0.0);
            for (long off : {-1L, 1L}) {
                const long j = idx + off;
                if (j > 0 && j < long(n)) comb += 0.25 * wgt * std::max(ac[size_t(j)], 0.0);
            }
        }
        const double bpm = 60.0 / (lag * hop_s);
        const double z = std::log2(bpm / 105.0);
        const double score = comb * std::exp(-0.5 * z * z);
        if (score > best) { best = score; bpm_best = bpm; lag_best = lag; }
    }
    return {bpm_best, clip(ac[size_t(lag_best)], 0.0, 1.0)};
}

namespace {
// 12 x bins pitch-class map, cached per (sr, nfft, fmin, fmax)
const std::vector<Vec>& chroma_map(int sr, size_t nfft, double fmin, double fmax) {
    static std::mutex mu;
    static std::map<std::tuple<int, size_t, double, double>, std::vector<Vec>> cache;
    std::lock_guard<std::mutex> lk(mu);
    const auto key = std::make_tuple(sr, nfft, fmin, fmax);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
    const Vec f = pmg::rfftfreq(nfft, 1.0 / sr);
    std::vector<Vec> M(12, Vec(f.size(), 0.0));
    for (size_t c = 0; c < f.size(); ++c) {
        if (!(f[c] >= fmin && f[c] <= fmax)) continue;
        const double fc = std::max(f[c], 1.0);
        const double midi = hz_midi(fc);
        const double lo = std::floor(midi), frac = midi - lo;
        const double tilt = 1.0 / std::pow(fc, 0.35);   // a gentle tilt: the bass counts
        const int a = ((int(lo) % 12) + 12) % 12, b = (a + 1) % 12;
        M[size_t(a)][c] += tilt * (1.0 - frac);
        M[size_t(b)][c] += tilt * frac;
    }
    return cache.emplace(key, std::move(M)).first->second;
}
}  // namespace

Vec chroma(const Vec& m, int sr, size_t nfft, size_t hop, double fmin, double fmax) {
    const auto S = stft_mag(m, nfft, hop);
    const auto& M = chroma_map(sr, nfft, fmin, fmax);
    Vec meanS(nfft / 2 + 1, 0.0);
    for (const auto& row : S)
        for (size_t k = 0; k < row.size(); ++k) meanS[k] += row[k] * row[k];
    for (auto& v : meanS) v /= double(S.size());
    Vec c(12, 0.0);
    double s = 0.0;
    for (size_t p = 0; p < 12; ++p) {
        for (size_t k = 0; k < meanS.size(); ++k) c[p] += M[p][k] * meanS[k];
        s += c[p];
    }
    if (s > 0) for (auto& v : c) v /= s;
    else std::fill(c.begin(), c.end(), 1.0 / 12.0);
    return c;
}

std::pair<std::vector<Vec>, Vec> chroma_frames(const Vec& m, int sr, size_t nfft, size_t hop, double fmin,
                                               double fmax) {
    const auto S = stft_mag(m, nfft, hop);
    const auto& M = chroma_map(sr, nfft, fmin, fmax);
    std::vector<Vec> C(S.size(), Vec(12, 0.0));
    Vec e(S.size(), 0.0);
    for (size_t f = 0; f < S.size(); ++f) {
        for (size_t p = 0; p < 12; ++p) {
            double acc = 0.0;
            for (size_t k = 0; k < S[f].size(); ++k) acc += M[p][k] * S[f][k] * S[f][k];
            C[f][p] = acc;
            e[f] += acc;
        }
        const double d = std::max(e[f], 1e-20);
        for (auto& v : C[f]) v /= d;
    }
    return {C, e};
}

KeyEstimate estimate_key(const Vec& ch) {
    const double mu = mean(ch);
    double var = 0.0;
    for (double v : ch) var += (v - mu) * (v - mu);
    const bool flat = !(var > 0);
    auto corr = [&](const std::array<double, 12>& prof, int k) {
        if (flat) return 0.0;
        std::array<double, 12> r{};
        for (int i = 0; i < 12; ++i) r[size_t((i + k) % 12)] = prof[size_t(i)];   // np.roll(prof, k)
        double pm = 0.0;
        for (double v : r) pm += v;
        pm /= 12.0;
        double sxy = 0.0, sxx = 0.0, syy = 0.0;
        for (size_t i = 0; i < 12; ++i) {
            const double a = ch[i] - mu, b = r[i] - pm;
            sxy += a * b; sxx += a * a; syy += b * b;
        }
        return sxy / std::sqrt(sxx * syy);
    };
    double rs[2][12];
    double best = -2.0;
    int bk = 0, bmode = 0;
    for (int mode = 0; mode < 2; ++mode)
        for (int k = 0; k < 12; ++k) {
            const double r = corr(mode == 0 ? KK_MAJOR : KK_MINOR, k);
            rs[mode][k] = r;
            if (r > best) { best = r; bk = k; bmode = mode; }
        }
    const double other = rs[1 - bmode][bk];
    const double rel = bmode == 0 ? rs[1][(bk + 9) % 12] : rs[0][(bk + 3) % 12];
    std::vector<double> vals;
    for (auto& row : rs) for (double v : row) vals.push_back(v);
    std::sort(vals.rbegin(), vals.rend());
    KeyEstimate out;
    out.tonic = bk;
    out.mode = bmode == 0 ? "major" : "minor";
    out.clarity = clip((vals[0] - vals[2]) * 4.0 + std::max(0.0, vals[0]) * 0.5, 0.0, 1.0);
    out.majorness = clip((std::max(rs[0][bk], 0.0) - std::max(rs[1][bk], 0.0)) * 3.0 + (bmode == 0 ? 0.25 : -0.25) +
                             (best - std::max(other, rel)) * (bmode == 0 ? 1 : -1),
                         -1.0, 1.0);
    return out;
}

std::pair<double, double> median_pitch(const Vec& m, int sr, double fmin, double fmax) {
    if (m.size() < 2048) return {0.0, 0.0};
    const PitchTrack tr = detect_pitch(m, sr, fmin, fmax);
    Vec v;
    for (size_t i = 0; i < tr.f0.size(); ++i)
        if (tr.voiced[i]) v.push_back(tr.f0[i]);
    if (v.empty()) return {0.0, 0.0};
    return {median(v), double(v.size()) / double(tr.voiced.size())};
}

std::pair<double, double> median_pitch(const Stereo& x, int sr, double fmin, double fmax) {
    return median_pitch(x.mid(), sr, fmin, fmax);
}

}  // namespace pmg::dsp::analysis
