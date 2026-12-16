// Hosted synths: parameter conversion, wavetable bank, filters, envelopes and the offline note renderer shared by
// Aether and Valence (port of pmg_dsp/plugins/hosted.py and the common parts of vendor/*/tables.py, dsp.py).
#include "pmg/plugins/hosted.h"

#include "pmg/fft.h"
#include "pmg/json.h"
#include "pmg/plugins/dspcore.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace pmg::dsp::hosted {

const std::vector<std::string> HOST_OWNED = {"master.bpm"};

// ============================================================================ parameters
std::string pname(const std::string& key) {
    std::string s = key;
    std::replace(s.begin(), s.end(), '.', '_');
    return s;
}

std::string short_label(const std::string& key, const std::string& label) {
    std::string s = label;
    if (s.empty()) {
        const size_t d = key.find('.');
        s = d == std::string::npos ? key : key.substr(d + 1);
    }
    std::replace(s.begin(), s.end(), '_', ' ');
    s = trim(s);
    for (auto& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s.substr(0, 11);
}

std::vector<Param> convert_params(const std::vector<VParam>& vp, const std::set<std::string>& drop,
                                  const std::vector<std::string>& steps_options) {
    std::vector<Param> out;
    std::set<std::string> names;
    for (const auto& p : vp) {
        if (std::find(HOST_OWNED.begin(), HOST_OWNED.end(), p.key) != HOST_OWNED.end() || drop.count(p.key)) continue;
        const std::string nm = pname(p.key), lab = short_label(p.key, p.label);
        switch (p.kind) {
            case VParam::Kind::Float:
                out.push_back(P_float(nm, p.def.num(), p.lo, p.hi, "", lab, false, p.doc));
                break;
            case VParam::Kind::Int:
                out.push_back(P_int(nm, int(std::lround(p.def.num())), int(p.lo), int(p.hi), lab, p.doc));
                break;
            case VParam::Kind::Bool:
                out.push_back(P_bool(nm, p.def.flag(), lab, p.doc));
                break;
            case VParam::Kind::Enum:
                out.push_back(P_enum(nm, p.def.str(), p.choices, lab, p.doc));
                break;
            case VParam::Kind::Steps:
                if (steps_options.empty()) throw std::logic_error(p.key + ": a steps param needs pattern names");
                out.push_back(P_enum(nm, steps_options.front(), steps_options, "PATTERN",
                                     "the step pattern (names: the gate patterns and this synth's preset patterns)"));
                break;
        }
        if (!names.insert(nm).second) throw std::logic_error("two params with one name: " + nm);
    }
    return out;
}

double PatchView::f(const std::string& k) const {
    auto it = p.find(k);
    return it == p.end() ? 0.0 : it->second.num();
}
int PatchView::i(const std::string& k) const { return int(std::lround(f(k))); }
bool PatchView::b(const std::string& k) const {
    auto it = p.find(k);
    return it != p.end() && it->second.flag();
}
const std::string& PatchView::s(const std::string& k) const {
    static const std::string empty;
    auto it = p.find(k);
    return it == p.end() ? empty : it->second.str();
}

// ============================================================================ wavetables
namespace {
const std::vector<int>& limits() {
    static const std::vector<int> L = [] {
        std::vector<int> v;
        for (int lv = 0; lv < WT_NLEV; ++lv) v.push_back(std::max(1, int(WT_NH * std::pow(2.0, -lv / 2.0))));
        return v;
    }();
    return L;
}
}  // namespace

Spectrum spec(const std::vector<double>& a, double theta) {
    Spectrum s(WT_NH + 1);
    const std::complex<double> rot = std::polar(1.0, theta);
    for (int k = 1; k <= WT_NH && k < int(a.size()); ++k) s[size_t(k)] = (WT_N / 2.0) * a[size_t(k)] * rot;
    return s;
}

Spectrum spec(const std::vector<double>& a, const std::vector<double>& theta) {
    Spectrum s(WT_NH + 1);
    for (int k = 1; k <= WT_NH && k < int(a.size()); ++k)
        s[size_t(k)] = (WT_N / 2.0) * a[size_t(k)] * std::polar(1.0, theta[size_t(k)]);
    return s;
}

std::vector<double> amp_of(const std::function<double(double)>& fn) {
    std::vector<double> a(WT_NH + 1, 0.0);
    for (int k = 1; k <= WT_NH; ++k) a[size_t(k)] = fn(double(k));
    return a;
}

Spectrum cyc(const std::function<double(double)>& wave) {
    std::vector<double> c(WT_N);
    for (int i = 0; i < WT_N; ++i) c[size_t(i)] = wave(double(i) / WT_N);
    auto s = pmg::rfft(c, WT_N);
    s[0] = 0.0;
    return Spectrum(s.begin(), s.end());
}

double wt_saw(double x) { return 2.0 * (x - std::floor(x)) - 1.0; }
double wt_tri(double x) { return 4.0 * std::fabs((x - std::floor(x)) - 0.5) - 1.0; }
double wt_fold(double y) {   // np.abs(((y - 1) % 4) - 2) - 1 with Python's floored modulo
    const double m = (y - 1.0) - 4.0 * std::floor((y - 1.0) / 4.0);
    return std::fabs(m - 2.0) - 1.0;
}
double gauss(double k, double c, double w) {
    const double z = (k - c) / w;
    return std::exp(-z * z);
}
Spectrum operator+(const Spectrum& a, const Spectrum& b) {
    Spectrum s(a);
    for (size_t i = 0; i < s.size() && i < b.size(); ++i) s[i] += b[i];
    return s;
}
Spectrum operator*(double g, const Spectrum& a) {
    Spectrum s(a);
    for (auto& v : s) v *= g;
    return s;
}

Bank::Bank(std::vector<std::pair<std::string, Family>> families, double target_rms, std::string fallback)
    : fams_(std::move(families)), target_rms_(target_rms), fallback_(std::move(fallback)) {}

bool Bank::has(const std::string& name) const {
    for (const auto& [k, _] : fams_)
        if (k == name) return true;
    return false;
}

std::vector<std::string> Bank::names() const {
    std::vector<std::string> v;
    for (const auto& [k, _] : fams_) v.push_back(k);
    return v;
}

const std::vector<float>& Bank::frames(const std::string& name_in) const {
    std::lock_guard<std::mutex> lk(mu_);
    const std::string name = has(name_in) ? name_in : fallback_;
    auto hit = cache_.find(name);
    if (hit != cache_.end()) return hit->second;
    const Family* fam = nullptr;
    for (const auto& [k, f] : fams_)
        if (k == name) fam = &f;
    if (!fam) throw std::logic_error("wavetable bank: no family " + name);
    const int nf = fam->frames;
    const size_t row = WT_N + 1;
    std::vector<float> out(size_t(nf) * WT_NLEV * row, 0.0f);
    std::vector<Complex> sp(WT_NH + 1);
    for (int f = 0; f < nf; ++f) {
        const Spectrum s = fam->fn(double(f) / std::max(1, nf - 1));
        for (int k = 0; k <= WT_NH; ++k) sp[size_t(k)] = s[size_t(k)];
        const auto c0 = pmg::irfft(sp, WT_N);
        double ms = 0.0;
        for (double v : c0) ms += v * v;
        const double rms = std::sqrt(ms / WT_N);
        const double g = rms > 1e-9 ? target_rms_ / rms : 0.0;
        for (int lv = 0; lv < WT_NLEV; ++lv) {
            const int lim = limits()[size_t(lv)];
            std::vector<Complex> w(WT_NH + 1, Complex(0.0, 0.0));
            for (int k = 0; k <= lim; ++k) w[size_t(k)] = sp[size_t(k)];
            if (lim >= 8) {   // raised-cosine roll-off over the top 15 % of the band
                const int t0 = int(lim * 0.85);
                for (int k = t0; k <= lim; ++k)
                    w[size_t(k)] = sp[size_t(k)] * (0.5 * (1.0 + std::cos(PI * double(k - t0) / double(lim - t0 + 1))));
            }
            const auto c = pmg::irfft(w, WT_N);
            float* dst = &out[(size_t(f) * WT_NLEV + size_t(lv)) * row];
            for (int i = 0; i < WT_N; ++i) dst[i] = float(c[size_t(i)] * g);
            dst[WT_N] = dst[0];
        }
    }
    return cache_.emplace(name, std::move(out)).first->second;
}

Bank::Row Bank::row(const std::string& name, int level, double morph) const {
    const std::vector<float>& fr = frames(name);
    const size_t rowlen = WT_N + 1;
    const int nf = int(fr.size() / (WT_NLEV * rowlen));
    level = std::max(0, std::min(WT_NLEV - 1, level));
    auto at = [&](int f) { return &fr[(size_t(f) * WT_NLEV + size_t(level)) * rowlen]; };
    Row r;
    if (nf == 1) {
        r.a = r.b = at(0);
        return r;
    }
    const double pos = clip(morph, 0.0, 1.0) * (nf - 1);
    const int i = std::min(int(pos), nf - 2);
    r.a = at(i);
    r.b = at(i + 1);
    r.t = pos - i;
    return r;
}

int level_for(double fmax, double sr) {
    const double allowed = 0.5 * sr / std::max(fmax, 1.0);
    if (allowed >= WT_NH) return 0;
    return std::min(int(std::ceil(2.0 * std::log2(WT_NH / allowed))), WT_NLEV - 1);
}

// ============================================================================ filters / envelopes
double qr(double res, double qmin, double qmax) { return qmin * std::pow(qmax / qmin, clip(res, 0.0, 1.0)); }

Section bq(const char* kind, double w0, double q) {
    const double cw = std::cos(w0), sw = std::sin(w0), al = sw / (2.0 * q);
    double b0, b1, b2;
    const std::string k = kind;
    if (k == "lp") { b0 = (1 - cw) / 2; b1 = 1 - cw; b2 = (1 - cw) / 2; }
    else if (k == "hp") { b0 = (1 + cw) / 2; b1 = -(1 + cw); b2 = (1 + cw) / 2; }
    else if (k == "bp") { b0 = al; b1 = 0.0; b2 = -al; }
    else { b0 = 1.0; b1 = -2 * cw; b2 = 1.0; }
    const double a0 = 1 + al;
    return {b0 / a0, b1 / a0, b2 / a0, 1.0, -2 * cw / a0, (1 - al) / a0};
}

Section pole(const char* kind, double w0) {
    const double k = std::tan(w0 / 2.0), n = 1.0 / (1.0 + k), a1 = (k - 1.0) * n;
    if (std::string(kind) == "lp") return {k * n, k * n, 0.0, 1.0, a1, 0.0};
    return {n, -n, 0.0, 1.0, a1, 0.0};
}

Section peak(double w0, double q, double gain_db) {
    const double cw = std::cos(w0), sw = std::sin(w0), A = std::pow(10.0, gain_db / 40.0), al = sw / (2.0 * q);
    const double a0 = 1 + al / A;
    return {(1 + al * A) / a0, -2 * cw / a0, (1 - al * A) / a0, 1.0, -2 * cw / a0, (1 - al / A) / a0};
}

void sosfilt(const Sos& sos, double* x, size_t n, std::vector<std::array<double, 2>>& zi) {
    if (zi.size() != sos.size()) zi.assign(sos.size(), {0.0, 0.0});
    for (size_t s = 0; s < sos.size(); ++s) {
        const Section& c = sos[s];
        double z0 = zi[s][0], z1 = zi[s][1];
        for (size_t i = 0; i < n; ++i) {
            const double xi = x[i];
            const double y = c[0] * xi + z0;
            z0 = c[1] * xi - c[4] * y + z1;
            z1 = c[2] * xi - c[5] * y;
            x[i] = y;
        }
        zi[s] = {z0, z1};
    }
}

double lp_coef(double fc, double sr) { return std::exp(-TWO_PI * std::min(std::max(fc, 5.0), 0.45 * sr) / sr); }

double lfo_value(const std::string& shape, double ph, double held) {
    const double p = ph - std::floor(ph);
    if (shape == "sine") return std::sin(TWO_PI * p);
    if (shape == "triangle") return 1.0 - 4.0 * std::fabs(p - 0.5);
    if (shape == "saw") return 1.0 - 2.0 * p;
    if (shape == "square") return p < 0.5 ? 1.0 : -1.0;
    if (shape == "smooth random") return held * 0.7 + 0.3 * std::sin(TWO_PI * p * 3.7);
    return held;   // s&h
}

double ADSR::advance(int n, double sr, double a, double d, double s, double r) {
    double left = n;
    while (left > 0 && stage != IDLE) {
        if (stage == ATT) {
            const double rate = 1.0 / (std::max(a, amin) * sr);
            const double need = (1.0 - v) / rate;
            if (need <= left) {
                v = 1.0;
                left -= need;
                stage = DEC;
            } else {
                v += rate * left;
                left = 0.0;
            }
        } else if (stage == DEC) {
            const double k = kd / (std::max(d, dmin) * sr);
            v = s + (v - s) * std::exp(-k * left);
            left = 0.0;
            if (std::fabs(v - s) < 1e-4) {
                v = s;
                stage = SUS;
            }
        } else if (stage == SUS) {
            v = s;
            left = 0.0;
        } else {
            const double k = kr / (std::max(r, dmin) * sr);
            v *= std::exp(-k * left);
            left = 0.0;
            if (v < 1e-4) {
                v = 0.0;
                stage = IDLE;
            }
        }
    }
    return v;
}


// ============================================================================ FDN reverb
Fdn::Fdn(double sr, size_t pre_size) : sr_(sr), pre_(pre_size, 0.0) {
    static const int LENS[8] = {1031, 1327, 1523, 1789, 2063, 2371, 2689, 3011};
    for (int i = 0; i < 8; ++i) {
        lens_[i] = int(LENS[i] * (sr / 44100.0));
        buf_[i].assign(SIZE, 0.0);
    }
}

void Fdn::run(const Vec& mono, Vec& outl, Vec& outr, double rt, double a_d, double mod_depth, double lfo_rate,
              double in_gain, double shimmer, double tap_norm) {
    const size_t mask = SIZE - 1;
    double gains[8];
    for (int k = 0; k < 8; ++k) gains[k] = std::pow(10.0, -3.0 * lens_[k] / (sr_ * rt));
    static const double inv[8] = {1, 1, 1, 1, -1, -1, -1, -1};
    static const double tapL[8] = {1, -1, 1, -1, 1, -1, 1, -1};
    static const double tapR[8] = {1, 1, -1, -1, 1, 1, -1, -1};
    const double hs = 1.0 / std::sqrt(8.0);
    for (size_t i = 0; i < mono.size(); ++i) {
        const double md = mod_depth * std::sin(TWO_PI * lfo_);
        lfo_ += lfo_rate / sr_;
        lfo_ -= std::floor(lfo_);
        double s[8], h[8];
        for (int k = 0; k < 8; ++k) {
            const double rp = double(w_) - lens_[k] + md * inv[k];
            const double fl = std::floor(rp), fr = rp - fl;
            const size_t i0 = size_t(long(fl)) & mask;
            s[k] = buf_[k][i0] * (1 - fr) + buf_[k][(i0 + 1) & mask] * fr;
            h[k] = s[k];
        }
        for (int len = 1; len < 8; len <<= 1)   // fast Walsh-Hadamard (Sylvester order = the original's matrix)
            for (int a = 0; a < 8; a += 2 * len)
                for (int b = a; b < a + len; ++b) {
                    const double u = h[b], v = h[b + len];
                    h[b] = u + v;
                    h[b + len] = u - v;
                }
        double l = 0.0, r = 0.0;
        for (int k = 0; k < 8; ++k) {
            damp_[k] = (1 - a_d) * (h[k] * hs) + a_d * damp_[k];
            double f = damp_[k] * gains[k];
            if (shimmer > 0.01) f += shimmer * 0.15 * (f > 0 ? 1.0 : f < 0 ? -1.0 : 0.0) * f * f;
            buf_[k][w_] = f + mono[i] * in_gain;
            l += tapL[k] * s[k];
            r += tapR[k] * s[k];
        }
        outl[i] = l * tap_norm;
        outr[i] = r * tap_norm;
        w_ = (w_ + 1) & mask;
    }
}

Vec Fdn::predelay(const Vec& mono, size_t d) {
    const size_t pm = pre_.size() - 1, n = mono.size();
    d &= pm;
    Vec out(n);
    for (size_t i = 0; i < n; ++i) {
        pre_[(pw_ + i) & pm] = mono[i];
        out[i] = pre_[(pw_ + i + pre_.size() - d) & pm];
    }
    pw_ = (pw_ + n) & pm;
    return out;
}

// ============================================================================ the plugin side
const VParam* HostedSynth::vparam(const std::string& key) const {
    for (const auto& v : vparams)
        if (v.key == key) return &v;
    return nullptr;
}

Patch HostedSynth::to_patch(const Params& p) const {
    Patch out;
    for (const auto& vp : vparams) {
        if (std::find(HOST_OWNED.begin(), HOST_OWNED.end(), vp.key) != HOST_OWNED.end()) continue;
        auto it = p.find(pname(vp.key));
        out[vp.key] = it == p.end() ? vp.def : it->second;   // a steps value stays its pattern name
    }
    return out;
}

double HostedSynth::tail_s(const Params& p) const {
    double t = 0.3;
    if (p.has("delay_on") && p.b("delay_on") && p.f("delay_mix", 0.0) > 0) t += 1.2 + 2.0 * p.f("delay_fbk", 0.3);
    if (p.has("reverb_on") && p.b("reverb_on") && p.f("reverb_mix", 0.0) > 0) t += 0.6 + 3.0 * p.f("reverb_decay", 0.5);
    return std::min(6.0, t);
}

Stereo HostedSynth::render_notes(const std::vector<NoteEv>& notes_in, const Params& params, RenderCtx& ctx,
                                 std::optional<size_t> n_opt) const {
    const Params p = validate(params, nullptr, true, false);
    const auto notes = clean_notes(notes_in);
    const double spb = ctx.spb();
    const int sr = ctx.sr;
    size_t n;
    if (n_opt) {
        n = *n_opt;
    } else {
        double end = 0.0;
        for (const auto& nt : notes) end = std::max(end, nt.t * spb + std::min(MAX_NOTE_S, nt.d * spb));
        n = size_t(std::min(MAX_RENDER_S, end + std::min(10.0, release_s(p)) + tail_s(p)) * sr);
    }
    n = std::min(n, size_t(MAX_RENDER_S * sr));
    if (n == 0) return Stereo(0);
    const uint64_t seed = ctx.seed ? uint64_t(*ctx.seed) : 1;
    auto eng = make_engine(sr, seed, to_patch(p), std::min(std::max(ctx.bpm, 40.0), 240.0));
    struct Ev { long s; int on, pitch, vel; };
    std::vector<Ev> ev;
    for (const auto& nt : notes) {
        const long s0 = std::lround(nt.t * spb * sr);
        if (s0 >= long(n)) continue;
        const long s1 = s0 + std::max(1L, std::lround(std::min(MAX_NOTE_S, std::max(0.02, nt.d * spb)) * sr));
        ev.push_back({s0, 1, nt.pitch, nt.vel});
        ev.push_back({s1, 0, nt.pitch, 0});
    }
    std::sort(ev.begin(), ev.end(), [](const Ev& a, const Ev& b) {
        if (a.s != b.s) return a.s < b.s;
        if (a.on != b.on) return a.on < b.on;   // off before on at one time
        if (a.pitch != b.pitch) return a.pitch < b.pitch;
        return a.vel < b.vel;
    });
    for (const auto& e : ev) {
        if (e.on) eng->note_on(e.pitch, e.vel, e.s);
        else eng->note_off(e.pitch, e.s);
    }
    Stereo out(n);
    size_t pos = 0;
    while (pos < n) {   // the engine renders in 4096-frame blocks, as live
        const size_t m = std::min<size_t>(4096, n - pos);
        const Stereo blk = eng->render(m);
        for (size_t i = 0; i < m; ++i) {
            out.l[pos + i] = std::isfinite(blk.l[i]) ? blk.l[i] : 0.0;
            out.r[pos + i] = std::isfinite(blk.r[i]) ? blk.r[i] : 0.0;
        }
        pos += m;
    }
    return out;
}

Stereo HostedSynth::voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const {
    return render_notes({NoteEv{0.0, dur / ctx.spb(), pitch, vel}}, p, ctx);
}

std::vector<double> HostedSynth::coerce_steps(const Value& v) {
    std::vector<double> out;
    if (v.is_str()) {
        for (char ch : v.str()) {
            if (ch == ' ' || ch == '|') continue;
            out.push_back((ch == 'x' || ch == '1' || ch == 'X' || ch == '#') ? 1.0
                          : std::isdigit(static_cast<unsigned char>(ch)) ? (ch - '0') / 9.0 : 0.0);
        }
    }
    for (auto& x : out) x = clip(x, 0.0, 1.0);
    if (!out.empty() && 16 % out.size() == 0) {   // 'x-xx' style short patterns repeat
        std::vector<double> r;
        while (r.size() < 16) r.insert(r.end(), out.begin(), out.end());
        out = r;
    }
    out.resize(16, 0.0);
    return out;
}

Value HostedSynth::engine_coerce(const VParam& vp, const Value& v, bool strict_enum) const {
    switch (vp.kind) {
        case VParam::Kind::Float: return Value(clip(v.num(), vp.lo, vp.hi));
        case VParam::Kind::Int: return Value(int(clip(std::nearbyint(v.num()), vp.lo, vp.hi)));
        case VParam::Kind::Bool:
            if (v.is_str()) {
                const std::string s = lower(trim(v.str()));
                return Value(s == "1" || s == "true" || s == "on" || s == "yes" || s == "y");
            }
            return Value(v.flag());
        case VParam::Kind::Enum: {
            if (v.is_num() && !vp.choices.empty()) {
                const long i = std::lround(clip(v.num(), 0.0, double(vp.choices.size() - 1)));
                return Value(vp.choices[size_t(i)]);
            }
            for (const auto& c : vp.choices)
                if (c == v.str()) return Value(c);
            for (const auto& c : vp.choices)
                if (lower(c) == lower(trim(v.str()))) return Value(c);
            if (strict_enum) throw PluginError(vp.key + ": '" + v.str() + "' not a choice");
            return vp.def;   // the engine plays an unknown value as its default
        }
        case VParam::Kind::Steps: return v;
    }
    return v;
}

namespace {
Value json_to_value(const JsonValue& j) {
    if (j.is_bool()) return Value(j.as_bool());
    if (j.is_number()) return Value(j.as_number());
    if (j.is_string()) return Value(j.as_string());
    return Value();
}
}  // namespace

void HostedSynth::register_patterns(const std::string& prefix, const std::string& json_pairs,
                                    std::vector<std::string>& options, std::map<std::string, std::string>& by_preset) {
    // the base gate patterns, in the original's order (core.GATE_PATTERNS is a dict there)
    static const std::vector<std::pair<std::string, std::string>> BASE = {
        {"straight", "1010101010101010"}, {"pump", "0111011101110111"}, {"trance", "1101101101101101"},
        {"stutter", "1111000011001100"}, {"offbeat", "0101010101010101"}, {"build", "1000100010101111"},
        {"chop", "1011011010110110"}, {"half", "1100110011001100"}};
    std::vector<std::pair<std::string, std::vector<double>>> levels = {{"open", std::vector<double>(16, 1.0)}};
    for (const auto& [k, s] : BASE) {
        std::vector<double> lv;
        for (char c : s) lv.push_back(c == '1' ? 1.0 : 0.0);
        levels.push_back({k, lv});
    }
    const JsonValue d = JsonValue::parse(json_pairs);
    for (const auto& pr : d.as_array()) {
        const std::string name = pr[size_t(0)].as_string();
        const JsonValue& patch = pr[size_t(1)];
        if (!patch.has(steps_key)) continue;
        const JsonValue& sv = patch[steps_key];
        std::vector<double> lv;
        if (sv.is_array()) {
            for (const auto& x : sv.as_array()) lv.push_back(clip(x.as_number(), 0.0, 1.0));
            if (!lv.empty() && 16 % lv.size() == 0) {
                std::vector<double> r;
                while (r.size() < 16) r.insert(r.end(), lv.begin(), lv.end());
                lv = r;
            }
            lv.resize(16, 0.0);
        } else {
            lv = coerce_steps(Value(sv.as_string()));
        }
        for (auto& x : lv) x = std::round(x * 1000.0) / 1000.0;
        std::string hit;
        for (const auto& [k, v] : levels)
            if (v == lv) { hit = k; break; }
        if (hit.empty()) {
            std::string s = prefix + "_";
            for (char c : lower(name)) s += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
            const size_t a = s.find_first_not_of('_'), b = s.find_last_not_of('_');
            hit = a == std::string::npos ? prefix : s.substr(a, b - a + 1).substr(0, 40);
            levels.push_back({hit, lv});
        }
        by_preset[name] = hit;
    }
    options.clear();
    patterns.clear();
    for (const auto& [k, v] : levels) {
        options.push_back(k);
        patterns[k] = v;
    }
}

void HostedSynth::load_presets(const std::string& json_pairs, bool strict_enum,
                               const std::map<std::string, std::string>& pattern_names) {
    presets.clear();
    std::set<std::string> mine;
    for (const auto& p : params) mine.insert(p.name);
    const JsonValue d = JsonValue::parse(json_pairs);
    for (const auto& pr : d.as_array()) {
        const std::string name = pr[size_t(0)].as_string();
        Params q;
        for (const auto& [k, v] : pr[size_t(1)].as_object()) {
            if (std::find(HOST_OWNED.begin(), HOST_OWNED.end(), k) != HOST_OWNED.end()) continue;
            if (!steps_key.empty() && k == steps_key) {
                auto it = pattern_names.find(name);
                if (it != pattern_names.end()) q[pname(k)] = Value(it->second);
                continue;
            }
            const VParam* vp = vparam(k);
            if (!vp || !mine.count(pname(k))) continue;
            try {
                q[pname(k)] = engine_coerce(*vp, json_to_value(v), strict_enum);
            } catch (const PluginError&) {
                continue;   // a value the engine refuses is left out
            }
        }
        presets.emplace_back(name, q);
    }
}

}  // namespace pmg::dsp::hosted
