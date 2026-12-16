// Voices from synths: vowel formants (a talk box's mouth) and a channel vocoder (port of pmg_dsp/vocode.py).
#include "pmg/fft.h"
#include "pmg/plugins/kit.h"
#include "pmg/plugins/shared.h"

namespace pmg::dsp::vocode {

namespace {

using namespace kit;

struct Vowel { double f[4]; double a[4]; };
const std::map<char, Vowel> VOWELS = {
    {'a', {{780, 1250, 2600, 3500}, {1.0, 0.70, 0.30, 0.15}}},
    {'e', {{520, 1900, 2550, 3500}, {1.0, 0.55, 0.35, 0.15}}},
    {'i', {{290, 2300, 3000, 3600}, {1.0, 0.45, 0.40, 0.18}}},
    {'o', {{520, 880, 2500, 3400}, {1.0, 0.65, 0.18, 0.10}}},
    {'u', {{320, 800, 2300, 3300}, {1.0, 0.50, 0.12, 0.08}}},
    {'w', {{300, 650, 2200, 3200}, {0.9, 0.40, 0.08, 0.05}}},
    {'y', {{280, 2150, 2900, 3500}, {0.9, 0.50, 0.35, 0.15}}},
    {'m', {{250, 1100, 2200, 3000}, {0.7, 0.10, 0.05, 0.03}}},
};
const std::map<std::string, std::string> WORDS = {{"wah", "ua"}, {"yeah", "iea"}, {"ooh", "u"},  {"wow", "uau"},
                                                  {"ee-oh", "io"}, {"aah", "a"},    {"ow", "au"},  {"oi", "oi"},
                                                  {"mwah", "mua"}, {"ya", "ia"}};
const double BW[4] = {90.0, 110.0, 150.0, 190.0};

}  // namespace

FormantTrack vowel_track(const std::string& word, size_t n, int sr, double open_s, bool close) {
    auto wit = WORDS.find(word);
    const std::string letters = wit == WORDS.end() ? word : wit->second;
    std::vector<Vowel> seq;
    for (char c : letters) {
        auto it = VOWELS.find(c);
        if (it != VOWELS.end()) seq.push_back(it->second);
    }
    if (seq.empty()) seq.push_back(VOWELS.at('a'));
    if (close && seq.size() > 1) seq.push_back(seq[0]);
    const size_t k = seq.size();
    FormantTrack tr;
    for (int j = 0; j < 4; ++j) { tr.F[j].assign(n, seq[0].f[j]); tr.A[j].assign(n, seq[0].a[j]); }
    if (k == 1) return tr;
    const double os = std::max(0.02, open_s);
    const double tail = std::max(0.0, double(n) / sr - open_s);
    for (size_t s = 0; s < n; ++s) {
        const double t = double(s) / sr;
        double pos = clip(t / os, 0.0, double(k) - 1.0);
        if (close && pos > double(k) - 2)   // the last move happens at the end of the note
            pos = clip(double(k) - 2 + (t - tail) / os, double(k) - 2, double(k) - 1);
        const size_t i = std::min(k - 2, size_t(std::floor(pos)));
        double u = pos - double(i);
        u = u * u * (3.0 - 2.0 * u);
        for (int j = 0; j < 4; ++j) {
            tr.F[j][s] = std::exp(std::log(seq[i].f[j]) * (1.0 - u) + std::log(seq[i + 1].f[j]) * u);
            tr.A[j][s] = seq[i].a[j] * (1.0 - u) + seq[i + 1].a[j] * u;
        }
    }
    return tr;
}

namespace {
FrameResp formant_resp(const FormantTrack& t, double sharp, double shift) {
    const double k = std::pow(2.0, shift / 12.0);
    std::array<double, 4> bw{};
    for (int j = 0; j < 4; ++j) bw[size_t(j)] = BW[j] / std::max(0.3, sharp);
    return [&t, k, bw](size_t center, const Vec& freqs, Vec& H) {
        const size_t c = t.size() ? std::min(center, t.size() - 1) : 0;
        for (size_t b = 0; b < freqs.size(); ++b) {
            double h = 0.015;
            for (int j = 0; j < 4; ++j) {
                const double fc = t.F[j][c] * k;
                const double z = (freqs[b] - fc) / bw[size_t(j)];
                h += t.A[j][c] / std::sqrt(1.0 + z * z);
            }
            H[b] = h * std::min(1.0, freqs[b] / 150.0);
        }
    };
}
}  // namespace

Vec formant_filter(const Vec& x, const FormantTrack& t, int sr, double sharp, double shift, size_t nfft) {
    if (t.size() == 0) return x;
    return stft_apply(x, formant_resp(t, sharp, shift), nfft, sr);
}

Stereo formant_filter(const Stereo& x, const FormantTrack& t, int sr, double sharp, double shift, size_t nfft) {
    if (t.size() == 0) return x;
    return stft_apply(x, formant_resp(t, sharp, shift), nfft, sr);
}

std::vector<std::pair<double, double>> vowel_curve(const std::string& word, double pos, int n) {
    const FormantTrack tr = vowel_track(word, 100, 100, 0.3);
    const size_t i = size_t(clip(pos, 0, 1) * 99);
    Vec H(size_t(std::max(2, n)), 0.0);
    double mx = 0.0;
    for (size_t k = 0; k < H.size(); ++k) {
        const double f = 100.0 * std::pow(50.0, double(k) / (double(H.size()) - 1.0));
        for (int j = 0; j < 4; ++j) {
            const double z = (f - tr.F[j][i]) / BW[j];
            H[k] += tr.A[j][i] / std::sqrt(1.0 + z * z);
        }
        mx = std::max(mx, H[k]);
    }
    std::vector<std::pair<double, double>> out;
    for (size_t k = 0; k < H.size(); ++k) out.emplace_back(double(k) / (double(H.size()) - 1.0), H[k] / (mx + 1e-9));
    return out;
}

Stereo vocode(const Vec& mod_in, const Stereo& car, int sr, int bands, double lo, double hi, double smooth_ms,
              double formant, size_t nfft, size_t hop) {
    const size_t n = std::min(mod_in.size(), car.size());
    if (n < nfft) return Stereo(n);
    const size_t B = size_t(std::max(1, bands));
    const size_t pad = nfft;
    size_t total = n + 2 * pad;
    total += (hop - (total - nfft) % hop) % hop;
    const size_t F = (total - nfft) / hop + 1;
    Vec win = hanning(nfft + 1);
    win.resize(nfft);
    const size_t nb = nfft / 2 + 1;
    // band matrix (triangles on log-spaced edges)
    Vec edges(B + 2);
    for (size_t i = 0; i < B + 2; ++i) edges[i] = lo * std::pow(hi / lo, double(i) / (double(B) + 1.0));
    const Vec f = pmg::rfftfreq(nfft, 1.0 / sr);
    std::vector<Vec> M(B, Vec(nb, 0.0));
    for (size_t b = 0; b < B; ++b) {
        const double a = edges[b], c = edges[b + 1], d = edges[b + 2];
        for (size_t k = 0; k < nb; ++k) M[b][k] = std::max(0.0, std::min((f[k] - a) / (c - a), (d - f[k]) / (d - c)));
    }
    for (size_t k = 0; k < nb; ++k)
        if (f[k] <= edges[1]) M[0][k] = std::max(M[0][k], f[k] >= lo * 0.7 ? 1.0 : 0.0);
    auto padded = [&](const Vec& v) {
        Vec o(total, 0.0);
        std::copy(v.begin(), v.begin() + long(n), o.begin() + long(pad));
        return o;
    };
    const Vec mp = padded(mod_in), cl = padded(car.l), cr = padded(car.r);
    Vec cm(total);
    for (size_t i = 0; i < total; ++i) cm[i] = 0.5 * (cl[i] + cr[i]);
    std::vector<Vec> Em(F, Vec(B, 0.0)), Ec(F, Vec(B, 0.0));
    Vec buf(nfft);
    auto band_energy = [&](const Vec& sig, size_t fr, Vec& out) {
        for (size_t i = 0; i < nfft; ++i) buf[i] = sig[fr * hop + i] * win[i];
        const auto X = pmg::rfft(buf.data(), nfft);
        for (size_t b = 0; b < B; ++b) {
            double s = 0.0;
            for (size_t k = 0; k < nb; ++k) if (M[b][k] != 0.0) s += std::norm(X[k]) * M[b][k];
            out[b] = s;
        }
    };
    for (size_t fr = 0; fr < F; ++fr) {   // pass 1: band energies of both
        band_energy(mp, fr, Em[fr]);
        band_energy(cm, fr, Ec[fr]);
    }
    auto smooth_cols = [&](std::vector<Vec>& E, size_t w) {
        if (w <= 1) return;
        const Vec ker(w, 1.0 / double(w));
        for (size_t b = 0; b < B; ++b) {
            Vec col(F);
            for (size_t fr = 0; fr < F; ++fr) col[fr] = E[fr][b];
            col = convolve_same(col, ker);
            for (size_t fr = 0; fr < F; ++fr) E[fr][b] = col[fr];
        }
    };
    smooth_cols(Em, std::max<size_t>(1, size_t(smooth_ms / 1000.0 * sr / double(hop))));
    smooth_cols(Ec, std::max<size_t>(3, size_t(0.06 * sr / double(hop))));
    double ecmax = 0.0;
    for (const auto& r : Ec) for (double v : r) ecmax = std::max(ecmax, v);
    std::vector<Vec> G(F, Vec(B));
    Vec allg;
    allg.reserve(F * B);
    for (size_t fr = 0; fr < F; ++fr)
        for (size_t b = 0; b < B; ++b) {
            G[fr][b] = std::sqrt(Em[fr][b] / (Ec[fr][b] + 1e-9 + 1e-4 * ecmax));
            allg.push_back(G[fr][b]);
        }
    const double gcap = percentile(std::move(allg), 99.5) + 1e-9;
    for (auto& r : G) for (auto& v : r) v = std::min(v, gcap);
    if (std::fabs(formant) > 1e-3) {   // slide the envelope along the (log-spaced) bands
        const double per_band = 12.0 * std::log2(hi / lo) / (double(B) + 1.0);
        const double sh = formant / per_band;
        for (auto& r : G) {
            Vec g2(B);
            for (size_t b = 0; b < B; ++b) {
                const double idx = clip(double(b) - sh, 0, double(B) - 1);
                const size_t i0 = size_t(std::floor(idx));
                const double fr = idx - double(i0);
                g2[b] = r[i0] * (1 - fr) + r[std::min(B - 1, i0 + 1)] * fr;
            }
            r = g2;
        }
    }
    std::vector<Vec> Mn = M;   // bands -> bins
    for (size_t k = 0; k < nb; ++k) {
        double s = 0.0;
        for (size_t b = 0; b < B; ++b) s += M[b][k];
        for (size_t b = 0; b < B; ++b) Mn[b][k] = M[b][k] / (s + 1e-9);
    }
    double norm = 0.0;
    for (double w : win) norm += w * w;
    norm /= double(hop);
    Stereo out(n);
    Vec acc(total), gain(nb);
    for (int ci = 0; ci < 2; ++ci) {   // pass 2: shape the carrier, overlap-add
        const Vec& cx = ci == 0 ? cl : cr;
        std::fill(acc.begin(), acc.end(), 0.0);
        for (size_t fr = 0; fr < F; ++fr) {
            for (size_t i = 0; i < nfft; ++i) buf[i] = cx[fr * hop + i] * win[i];
            auto X = pmg::rfft(buf.data(), nfft);
            std::fill(gain.begin(), gain.end(), 0.0);
            for (size_t b = 0; b < B; ++b)
                for (size_t k = 0; k < nb; ++k) if (Mn[b][k] != 0.0) gain[k] += G[fr][b] * Mn[b][k];
            for (size_t k = 0; k < nb; ++k) X[k] *= gain[k];
            const Vec y = pmg::irfft(X, nfft);
            for (size_t i = 0; i < nfft; ++i) acc[fr * hop + i] += y[i] * win[i];
        }
        for (size_t i = 0; i < n; ++i) out.ch(ci)[i] = acc[pad + i] / norm;
    }
    return out;
}

Vec vocode(const Vec& mod, const Vec& car, int sr, int bands, double lo, double hi, double smooth_ms, double formant,
           size_t nfft, size_t hop) {
    return vocode(mod, Stereo(car, car), sr, bands, lo, hi, smooth_ms, formant, nfft, hop).l;
}

}  // namespace pmg::dsp::vocode
