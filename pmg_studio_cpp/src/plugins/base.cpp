// Plugin framework (port of pmg_dsp/base.py).
#include "pmg/plugins/plugin.h"
#include "pmg/plugins/patterns.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <regex>
#include <sstream>

namespace pmg::dsp {

namespace {

const std::regex& name_value_re() {
    static const std::regex re("[A-Za-z0-9][A-Za-z0-9_.\\-]{0,39}");
    return re;
}

bool is_name_none(const std::string& s) {
    static const char* none[] = {"", "none", "auto", "default", "off", "builtin"};
    const std::string l = lower(s);
    return std::any_of(std::begin(none), std::end(none), [&](const char* n) { return l == n; });
}

std::string fmtd(const char* f, double v) {
    char b[64];
    std::snprintf(b, sizeof b, f, v);
    return b;
}

// difflib.SequenceMatcher(None, a, b).ratio(): 2 * matches / (|a| + |b|) with recursive longest matching blocks
size_t matching_chars(const std::string& a, size_t a0, size_t a1, const std::string& b, size_t b0, size_t b1) {
    if (a0 >= a1 || b0 >= b1) return 0;
    size_t best = 0, bi = a0, bj = b0;
    for (size_t i = a0; i < a1; ++i)
        for (size_t j = b0; j < b1; ++j) {
            size_t k = 0;
            while (i + k < a1 && j + k < b1 && a[i + k] == b[j + k]) ++k;
            if (k > best) { best = k; bi = i; bj = j; }
        }
    if (best == 0) return 0;
    return best + matching_chars(a, a0, bi, b, b0, bj) + matching_chars(a, bi + best, a1, b, bj + best, b1);
}

double seq_ratio(const std::string& a, const std::string& b) {
    if (a.empty() && b.empty()) return 1.0;
    return 2.0 * double(matching_chars(a, 0, a.size(), b, 0, b.size())) / double(a.size() + b.size());
}

}  // namespace

std::string lower(std::string s) {
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

// difflib.get_close_matches(word, possibilities, n, cutoff=0.6)
std::vector<std::string> close_matches(const std::string& word, const std::vector<std::string>& have, size_t n = 3) {
    std::vector<std::pair<double, std::string>> sc;
    for (const auto& h : have) {
        const double r = seq_ratio(word, h);
        if (r >= 0.6) sc.emplace_back(r, h);
    }
    std::stable_sort(sc.begin(), sc.end(), [](const auto& x, const auto& y) { return x.first > y.first; });
    std::vector<std::string> out;
    for (size_t i = 0; i < sc.size() && i < n; ++i) out.push_back(sc[i].second);
    return out;
}

static std::string join(const std::vector<std::string>& v, const std::string& sep = ", ", size_t limit = SIZE_MAX) {
    std::string s;
    for (size_t i = 0; i < v.size() && i < limit; ++i) s += (i ? sep : "") + v[i];
    return s;
}

// ------------------------------------------------------------------------------------------------ Value
std::string Value::repr() const {
    switch (t_) {
        case Type::Bool: return b_ ? "true" : "false";
        case Type::Str: return "\"" + s_ + "\"";
        case Type::Num: {
            if (std::isfinite(n_) && n_ == std::round(n_) && std::fabs(n_) < 1e15) return fmtd("%.0f", n_);
            return fmtd("%.6g", n_);
        }
    }
    return "";
}

bool Value::operator==(const Value& o) const {
    if (t_ != o.t_) return false;
    switch (t_) {
        case Type::Num: return n_ == o.n_;
        case Type::Bool: return b_ == o.b_;
        case Type::Str: return s_ == o.s_;
    }
    return false;
}

// ------------------------------------------------------------------------------------------------ Params
static const Value& must(const Params& p, const std::string& k) {
    auto it = p.find(k);
    if (it == p.end()) throw PluginError("missing param '" + k + "'");
    return it->second;
}
double Params::f(const std::string& k) const { return must(*this, k).num(); }
int Params::i(const std::string& k) const { return int(std::lround(must(*this, k).num())); }
bool Params::b(const std::string& k) const { return must(*this, k).flag(); }
const std::string& Params::s(const std::string& k) const { return must(*this, k).str(); }
double Params::f(const std::string& k, double def) const {
    auto it = find(k);
    return it == end() ? def : it->second.num();
}

// ------------------------------------------------------------------------------------------------ Param
std::vector<std::string> Param::current() const {
    if (kind != Kind::Name || !choices) return {};
    try {
        auto v = choices();
        if (v.size() > 400) v.resize(400);
        return v;
    } catch (...) {   // an unreadable folder is an empty list
        return {};
    }
}

std::string Param::kind_name() const {
    switch (kind) {
        case Kind::Float: return "float";
        case Kind::Int: return "int";
        case Kind::Enum: return "enum";
        case Kind::Bool: return "bool";
        case Kind::Name: return "name";
    }
    return "float";
}

Value Param::coerce(const Value& v) const {
    if (kind == Kind::Name) {
        const std::string s = v.is_str() ? trim(v.str()) : (v.is_num() ? v.repr() : std::string());
        if (is_name_none(s)) return Value(std::string());
        if (!std::regex_match(s, name_value_re()))
            throw PluginError(name + ": a name of letters, digits, _ . - (up to 40), not '" + s.substr(0, 40) + "'");
        return Value(s);
    }
    if (kind == Kind::Enum) {
        if (v.is_num()) {
            const double r = std::round(v.num());
            if (std::isfinite(r) && r >= 0 && r < double(options.size())) return Value(options[size_t(r)]);
        }
        const std::string s = lower(trim(v.is_str() ? v.str() : v.repr()));
        for (const auto& o : options)
            if (lower(o) == s) return Value(o);
        throw PluginError(name + ": must be one of " + join(options));
    }
    if (kind == Kind::Bool) {
        if (v.is_str()) {
            const std::string s = lower(trim(v.str()));
            if (s == "1" || s == "true" || s == "on" || s == "yes") return Value(true);
            if (s == "0" || s == "false" || s == "off" || s == "no" || s.empty()) return Value(false);
            throw PluginError(name + ": expected on/off");
        }
        return Value(v.flag());
    }
    double f;
    if (v.is_str()) {
        const std::string s = trim(v.str());
        char* end = nullptr;
        f = std::strtod(s.c_str(), &end);
        if (s.empty() || end != s.c_str() + s.size())
            throw PluginError(name + ": expected a number " + fmtd("%g", lo) + ".." + fmtd("%g", hi));
    } else {
        f = v.num();
    }
    if (!std::isfinite(f)) throw PluginError(name + ": expected a finite number");
    f = std::min(std::max(f, lo), hi);
    return kind == Kind::Int ? Value(double(std::lround(f))) : Value(f);
}

double Param::norm(const Value& v) const {
    switch (kind) {
        case Kind::Name: return v.str().empty() ? 0.0 : 1.0;
        case Kind::Enum: {
            const size_t n = options.size();
            auto it = std::find(options.begin(), options.end(), v.str());
            return n > 1 && it != options.end() ? double(it - options.begin()) / double(n - 1) : 0.0;
        }
        case Kind::Bool: return v.flag() ? 1.0 : 0.0;
        default: break;
    }
    if (log && lo > 0) return (std::log(v.num()) - std::log(lo)) / (std::log(hi) - std::log(lo));
    return (v.num() - lo) / ((hi - lo) != 0.0 ? (hi - lo) : 1.0);
}

std::string Param::fmt(const Value& v) const {
    switch (kind) {
        case Kind::Name: return v.str().empty() ? "auto" : v.str();
        case Kind::Enum: return v.str();
        case Kind::Bool: return v.flag() ? "ON" : "OFF";
        case Kind::Int: {
            const long i = std::lround(v.num());
            return lo < 0 ? fmtd("%+.0f", double(i)) : std::to_string(i);
        }
        default: break;
    }
    const double x = v.num();
    if (unit == "Hz") return x >= 1000 ? fmtd("%.1fk", x / 1000) : fmtd("%.0f", x);
    if (unit == "s") return x < 1 ? fmtd("%.0fms", x * 1000) : fmtd("%.2fs", x);
    if (!unit.empty()) return fmtd("%.0f", x) + unit;
    return lo < 0 ? fmtd("%+.2f", x) : fmtd("%.2f", x);
}

Param P_float(const std::string& name, double def, double lo, double hi, const std::string& unit,
              const std::string& label, bool log, const std::string& doc) {
    Param p;
    p.name = name; p.kind = Param::Kind::Float; p.def = Value(def); p.lo = lo; p.hi = hi;
    p.unit = unit; p.label = label; p.log = log; p.doc = doc;
    return p;
}
Param P_int(const std::string& name, int def, int lo, int hi, const std::string& label, const std::string& doc) {
    Param p;
    p.name = name; p.kind = Param::Kind::Int; p.def = Value(double(def)); p.lo = lo; p.hi = hi;
    p.label = label; p.doc = doc;
    return p;
}
Param P_enum(const std::string& name, const std::string& def, std::vector<std::string> options,
             const std::string& label, const std::string& doc) {
    Param p;
    p.name = name; p.kind = Param::Kind::Enum; p.def = Value(def); p.options = std::move(options);
    p.label = label; p.doc = doc;
    return p;
}
Param P_bool(const std::string& name, bool def, const std::string& label, const std::string& doc) {
    Param p;
    p.name = name; p.kind = Param::Kind::Bool; p.def = Value(def); p.label = label; p.doc = doc;
    return p;
}
Param P_name(const std::string& name, std::function<std::vector<std::string>()> choices, const std::string& label,
             const std::string& doc) {
    Param p;
    p.name = name; p.kind = Param::Kind::Name; p.def = Value(std::string()); p.choices = std::move(choices);
    p.label = label; p.doc = doc;
    return p;
}

// ------------------------------------------------------------------------------------------------ RenderCtx
RenderCtx::RenderCtx(double bpm_, int tonic_, bool minor_, std::optional<int64_t> seed_, double t0_)
    : bpm(std::min(300.0, std::max(20.0, std::isfinite(bpm_) ? bpm_ : 120.0))), tonic(tonic_), minor(minor_),
      seed(seed_), t0(t0_), rng(seed_ ? Rng(static_cast<uint64_t>(*seed_)) : Rng::entropy()) {}

void RenderCtx::reseed(std::optional<int64_t> s) {
    seed = s;
    rng = s ? Rng(static_cast<uint64_t>(*s)) : Rng::entropy();
}

std::string RenderCtx::scale_name() const {
    if (SCALES.count(scale)) return scale;
    return minor ? "minor" : "major";
}

std::vector<NoteEv> clean_notes(const std::vector<NoteEv>& notes) {
    if (notes.size() > MAX_NOTES)
        throw PluginError("too many notes (" + std::to_string(notes.size()) + " > " + std::to_string(MAX_NOTES) + ")");
    std::vector<NoteEv> out;
    out.reserve(notes.size());
    for (size_t i = 0; i < notes.size(); ++i) {
        const auto& n = notes[i];
        if (!std::isfinite(n.t) || !std::isfinite(n.d))
            throw PluginError("note " + std::to_string(i) + " has a non-finite value");
        out.push_back({std::max(0.0, n.t), std::max(0.01, n.d), std::clamp(n.pitch, 0, 127),
                       std::clamp(n.vel, 1, 127)});
    }
    return out;
}

std::string kind_name(Kind k) {
    switch (k) {
        case Kind::Instrument: return "instrument";
        case Kind::Effect: return "effect";
        case Kind::Generator: return "generator";
        case Kind::Meter: return "meter";
    }
    return "instrument";
}

// ------------------------------------------------------------------------------------------------ Plugin
void Plugin::finalize() {
    pmap_.clear();
    for (size_t i = 0; i < params.size(); ++i) {
        if (!pmap_.emplace(params[i].name, i).second)
            throw std::logic_error(name + ": duplicate param " + params[i].name);
        params[i].def = params[i].kind == Param::Kind::Name ? Value(std::string()) : params[i].coerce(params[i].def);
    }
    // presets are checked once here so a typo in a table is a startup error, not a silent default
    for (auto& pr : presets) validate(pr.second, nullptr, true, false);
}

const Param* Plugin::param(const std::string& n) const {
    auto it = pmap_.find(n);
    return it == pmap_.end() ? nullptr : &params[it->second];
}

Params Plugin::defaults() const {
    Params d;
    for (const auto& p : params) d[p.name] = p.def;
    return d;
}

Params Plugin::validate(const Params& values, const Params* base, bool strict, std::optional<bool> exists) const {
    Params out = base ? *base : defaults();
    const bool check = exists.value_or(strict);
    for (const auto& [k, v] : values) {
        const Param* p = param(k);
        if (!p) {
            if (!strict) continue;
            std::vector<std::string> names;
            for (const auto& q : params) names.push_back(q.name);
            auto near = close_matches(k, names);
            throw PluginError(name + " has no param '" + k + "'" + (near.empty() ? "" : "; did you mean " + join(near)));
        }
        Value val = p->coerce(v);
        if (check && p->kind == Param::Kind::Name && !val.str().empty() && p->choices) {
            const auto have = p->current();
            const std::string want = lower(val.str());
            auto hit = std::find_if(have.begin(), have.end(), [&](const std::string& h) { return lower(h) == want; });
            if (hit == have.end()) {
                auto near = close_matches(val.str(), have);
                throw PluginError(name + "." + p->name + ": no '" + val.str() + "' here" +
                                  (near.empty() ? "" : "; did you mean " + join(near)) +
                                  (have.empty() ? "; nothing is installed yet" : "; have: " + join(have, ", ", 12)));
            }
            val = Value(*hit);
        }
        out[p->name] = val;
    }
    return out;
}

std::vector<std::string> Plugin::preset_names() const {
    std::vector<std::string> v;
    for (const auto& p : presets) v.push_back(p.first);
    return v;
}

std::string Plugin::find_preset(const std::string& n) const {
    const std::string s = lower(trim(n));
    for (const auto& p : presets)
        if (lower(p.first) == s) return p.first;
    if (!s.empty())
        for (const auto& p : presets)
            if (lower(p.first).find(s) != std::string::npos) return p.first;
    throw PluginError(name + " preset '" + n + "' not found; have: " + join(preset_names()));
}

Params Plugin::preset(const std::string& n) const {
    const std::string k = find_preset(n);
    for (const auto& p : presets)
        if (p.first == k) return validate(p.second);
    return defaults();
}

void Plugin::set_preset(const std::string& n, const Params& full) {
    for (auto& p : presets)
        if (p.first == n) { p.second = full; return; }
    presets.emplace_back(n, full);
}

std::string Plugin::params_hash(const Params& p) {
    uint64_t h = 1469598103934665603ULL;
    auto eat = [&](const std::string& s) {
        for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
        h ^= 0xff; h *= 1099511628211ULL;
    };
    for (const auto& [k, v] : p) { eat(k); eat(v.repr()); }   // std::map: sorted keys
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(h));
    return std::string(b, 12);
}

// ------------------------------------------------------------------------------------------------ Instrument
double Instrument::release_s(const Params& p) const {
    for (const char* k : {"a_r", "amp_r", "release"}) {
        auto it = p.find(k);
        if (it != p.end()) return it->second.num();
    }
    return 0.3;
}

namespace {
size_t render_len(double end_s, int sr, std::optional<size_t> n) {
    const size_t cap = size_t(MAX_RENDER_S * sr);
    size_t m = n ? *n : size_t(std::min(MAX_RENDER_S, end_s) * sr);
    return std::min(m, cap);
}
}  // namespace

Stereo Instrument::render_notes(const std::vector<NoteEv>& notes_in, const Params& params, RenderCtx& ctx,
                                std::optional<size_t> n_opt) const {
    const Params p = validate(params, nullptr, true, false);
    const auto notes = clean_notes(notes_in);
    const double spb = ctx.spb();
    const int sr = ctx.sr;
    const double rel = std::min(10.0, std::max(0.0, release_s(p)));
    double end = 0.0;
    for (const auto& nt : notes) end = std::max(end, nt.t * spb + std::min(MAX_NOTE_S, nt.d * spb));
    const size_t n = render_len(end + rel + 0.5, sr, n_opt);
    Stereo out(n);
    std::map<std::tuple<int, long, int, int>, Stereo> cache;
    std::map<std::tuple<int, long, int>, int> seen;
    for (const auto& nt : notes) {
        const double s0d = std::round(nt.t * spb * sr);
        if (s0d >= double(n)) continue;
        const size_t s0 = size_t(s0d);
        const double dur = std::round(std::min(MAX_NOTE_S, std::max(0.02, nt.d * spb)) * 100.0) / 100.0;
        const long dkey = std::lround(dur * 100.0);
        const int vq = std::max(1, nt.vel - nt.vel % 4);
        const auto base = std::make_tuple(nt.pitch, dkey, vq);
        const int var = seen[base]++;
        const auto key = std::make_tuple(nt.pitch, dkey, vq, var % 2);   // two takes, so repeats don't machine-gun
        auto it = cache.find(key);
        if (it == cache.end()) {
            Stereo w = voice(nt.pitch, dur, vq, p, ctx);
            if (w.r.size() != w.l.size()) w.r = w.l;
            it = cache.emplace(key, std::move(w)).first;
        }
        out.add_at(it->second, s0);
    }
    Stereo y = post(std::move(out), p, ctx);
    y.sanitize();
    return y;
}

// ------------------------------------------------------------------------------------------------ mono phrases
std::vector<Phrase> mono_phrases(const std::vector<NoteEv>& notes, double spb, double gap,
                                 const std::string& priority) {
    struct Ev { double on, off; int pitch, vel; };
    std::vector<Ev> evs;
    evs.reserve(notes.size());
    for (const auto& n : notes)
        evs.push_back({n.t * spb, n.t * spb + std::min(MAX_NOTE_S, std::max(0.02, n.d * spb)), n.pitch, n.vel});
    const bool low = priority == "low";
    std::stable_sort(evs.begin(), evs.end(), [&](const Ev& a, const Ev& b) {
        if (a.on != b.on) return a.on < b.on;
        return low ? a.pitch < b.pitch : a.pitch > b.pitch;
    });
    std::vector<Ev> line;
    for (const auto& e : evs) {
        if (!line.empty() && e.on - line.back().on < 0.012) continue;   // the same instant: the first one stays
        line.push_back(e);
    }
    std::vector<Phrase> phrases;
    Phrase cur;
    for (const auto& e : line) {
        bool legato = false;
        if (!cur.empty()) {
            auto& prev = cur.back();
            if (e.on < prev.off - 1e-9) { prev.off = e.on; legato = true; }
            else if (e.on - prev.off <= gap) { prev.off = e.on; legato = true; }
        }
        if (!cur.empty() && !legato) {
            phrases.push_back(std::move(cur));
            cur.clear();
        }
        cur.push_back({e.on, e.off, e.pitch, e.vel, legato});
    }
    if (!cur.empty()) phrases.push_back(std::move(cur));
    return phrases;
}

Vec pitch_line(const Phrase& ph, int sr, double glide_s, size_t n, std::vector<size_t>* starts_out) {
    Vec midi(n, ph.empty() ? 60.0 : double(ph[0].pitch));
    std::vector<size_t> starts;
    if (ph.empty()) { if (starts_out) starts_out->clear(); return midi; }
    const double t0 = ph[0].on;
    for (const auto& e : ph) {
        const double s = std::round((e.on - t0) * sr);
        starts.push_back(std::min(n, size_t(std::max(0.0, s))));
    }
    for (size_t i = 0; i < ph.size(); ++i) {
        const size_t b = i + 1 < ph.size() ? starts[i + 1] : n;
        for (size_t k = starts[i]; k < b && k < n; ++k) midi[k] = ph[i].pitch;
    }
    const size_t g = size_t(std::max(0.0, glide_s) * sr);
    if (g > 1) {
        for (size_t i = 1; i < ph.size(); ++i) {
            if (!ph[i].legato) continue;
            const size_t a = starts[i], b = std::min(n, starts[i] + g);
            if (b < a + 2) continue;
            const double frm = a > 0 ? midi[a - 1] : double(ph[i - 1].pitch);
            for (size_t k = a; k < b; ++k) {
                const double u = double(k - a) / double(g);
                midi[k] = frm + (ph[i].pitch - frm) * (1.0 - (1.0 - u) * (1.0 - u));
            }
        }
    }
    if (starts_out) *starts_out = std::move(starts);
    return midi;
}

Stereo MonoInstrument::voice(int pitch, double dur, int vel, const Params& p, RenderCtx& ctx) const {
    return phrase(Phrase{{0.0, dur, pitch, vel, false}}, p, ctx);
}

Stereo MonoInstrument::render_notes(const std::vector<NoteEv>& notes_in, const Params& params, RenderCtx& ctx,
                                    std::optional<size_t> n_opt) const {
    const Params p = validate(params, nullptr, true, false);
    const auto notes = clean_notes(notes_in);
    const int sr = ctx.sr;
    const double rel = std::min(10.0, std::max(0.0, release_s(p)));
    const auto phrases = mono_phrases(notes, ctx.spb(), 0.03, priority);
    double end = 0.0;
    for (const auto& ph : phrases) end = std::max(end, ph.back().off);
    const size_t n = render_len(end + rel + 0.5, sr, n_opt);
    Stereo out(n);
    for (const auto& ph : phrases) {
        const double s0 = std::round(ph[0].on * sr);
        if (s0 >= double(n)) continue;
        Stereo w = phrase(ph, p, ctx);
        if (w.r.size() != w.l.size()) w.r = w.l;
        out.add_at(w, size_t(s0));
    }
    Stereo y = post(std::move(out), p, ctx);
    y.sanitize();
    return y;
}

// ------------------------------------------------------------------------------------------------ Effect / Generator
Stereo Effect::run(const Stereo& x, const Params& params, RenderCtx& ctx) const {
    if (x.l.size() != x.r.size()) throw PluginError("audio must be (n, 2)");
    Stereo y = process(x, validate(params, nullptr, true, false), ctx);
    y.sanitize();
    return y;
}

std::vector<NoteEv> Generator::run(const Song& song, const Params& params, RenderCtx& ctx) const {
    auto notes = make(song, validate(params, nullptr, true, false), ctx);
    if (notes.size() > MAX_NOTES) notes.resize(MAX_NOTES);
    const double end = song.bars * song.beats_per_bar;
    std::vector<NoteEv> keep;
    for (const auto& n : clean_notes(notes))
        if (n.t < end - 1e-6) keep.push_back(n);
    std::stable_sort(keep.begin(), keep.end(), [](const NoteEv& a, const NoteEv& b) {
        return a.t != b.t ? a.t < b.t : a.pitch < b.pitch;
    });
    auto r4 = [](double v) { return std::round(v * 1e4) / 1e4; };
    for (auto& n : keep) {
        n.d = r4(std::min(n.d, end - n.t));
        n.t = r4(n.t);
    }
    return keep;
}

}  // namespace pmg::dsp
