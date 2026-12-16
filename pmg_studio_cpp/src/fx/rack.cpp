// The rack (studio/music/fx/rack.py) and the backbeat choke (studio/music/fx/backbeat.py).
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <set>

#include "pmg/fx/fx.h"
#include "pmg/plugins/paths.h"
#include "pmg/plugins/shared.h"

namespace pmg::fx {

namespace {

using EffectFn = Stereo (*)(const Stereo&, int, const Kw&);
enum class PT { Num, Bool, Choice };
struct Param {
    std::string key;
    PT type;
    std::vector<std::string> choices;
};
struct FxDef {
    EffectFn fn;
    std::vector<Param> params;
    bool tempo, seeded;
};

Param N(const char* k) { return {k, PT::Num, {}}; }
Param B(const char* k) { return {k, PT::Bool, {}}; }
Param C(const char* k, std::vector<std::string> c) { return {k, PT::Choice, std::move(c)}; }

std::vector<std::string> reverb_kind_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : REVERB_KINDS) v.push_back(k);
    return v;
}

// Effect -> (function, parameters, uses the tempo, takes a seed). Order is the original's.
const std::vector<std::pair<std::string, FxDef>>& table() {
    static const std::vector<std::pair<std::string, FxDef>> t = {
        {"gain", {gain, {N("db_")}, false, false}},
        {"pan", {pan, {N("pos")}, false, false}},
        {"tremolo", {tremolo, {N("hz"), N("depth"), N("beats"), C("shape", SHAPES)}, true, true}},
        {"autopan", {autopan, {N("hz"), N("depth"), N("beats"), C("shape", SHAPES)}, true, true}},
        {"pump", {pump, {N("depth_db"), N("beats"), N("release"), N("offset_beats")}, true, false}},
        {"compressor", {compressor, {N("threshold_db"), N("ratio"), N("attack_ms"), N("release_ms"), N("makeup_db"), N("knee_db")}, false, false}},
        {"limiter", {limiter, {N("threshold_db"), N("release_ms")}, false, false}},
        {"ride", {ride, {N("amount"), N("max_db"), N("window_s")}, false, false}},
        {"delay", {delay, {N("ms"), N("beats"), N("feedback"), N("mix"), N("damp_hz"), N("low_cut_hz"), B("pingpong")}, true, false}},
        {"chorus", {chorus, {N("voices"), N("hz"), N("depth_ms"), N("delay_ms"), N("mix"), N("spread")}, false, true}},
        {"flanger", {flanger, {N("hz"), N("depth_ms"), N("delay_ms"), N("feedback"), N("mix")}, false, true}},
        {"vibrato", {vibrato, {N("hz"), N("cents")}, false, true}},
        {"distortion", {distortion, {C("kind", DIST_KINDS), N("drive_db"), N("mix"), N("tone_hz"), N("bits"), N("rate_hz")}, false, false}},
        {"reverb", {reverb, {C("kind", reverb_kind_names()), N("mix"), N("rt60"), N("predelay_ms"), N("damp_hz"), N("size"), N("low_cut_hz"), N("width"), B("wet_only")}, false, true}},
        {"widen", {widen, {N("amount"), C("method", {"auto", "comb", "haas", "ms"}), N("ms"), N("low_hz")}, false, false}},
        {"mono_below", {mono_below, {N("hz")}, false, false}},
        {"tone", {tone, {N("low_cut_hz"), N("high_cut_hz"), N("low_shelf_db"), N("low_shelf_hz"), N("high_shelf_db"), N("high_shelf_hz"), N("bell_db"), N("bell_hz"), N("bell_q"), N("tilt_db")}, false, false}},
    };
    return t;
}

const FxDef* def_of(const std::string& name) {
    for (const auto& [k, d] : table())
        if (k == name) return &d;
    return nullptr;
}

const std::set<std::string> WET = {"mix", "amount", "depth"};   // what "light" halves

std::string clip40(const std::string& s) { return s.substr(0, 40); }

struct Racks {
    std::map<std::string, std::pair<std::string, Chain>> named;   // name -> (about, chain)
    std::map<std::string, std::map<std::string, std::string>> stems;
};
std::mutex racks_mu;
std::optional<Racks> loaded;

std::filesystem::path racks_file() {
    if (const char* e = std::getenv("PMG_FX_RACKS"); e && *e) return dsp::paths::expand_user(e);
    return std::filesystem::path(dsp::paths::home()) / "data" / "fx_racks.json";
}

const Racks& load() {
    std::lock_guard<std::mutex> lk(racks_mu);
    if (loaded) return *loaded;
    Racks r;
    JsonValue doc;
    try {
        doc = JsonValue::parse_file(racks_file().string());   // null when missing or over 8 MiB
    } catch (const std::exception&) {
        doc = JsonValue();
    }
    if (doc.is_object() && doc.has("racks") && doc["racks"].is_object())
        for (const auto& [name, rk] : doc["racks"].as_object()) {
            if (!rk.is_object()) continue;
            try {
                const std::string about = rk.has("about") && rk["about"].is_string() ? rk["about"].as_string() : "";
                r.named[name] = {about, clean(rk.has("chain") && !rk["chain"].is_null() ? rk["chain"] : JsonValue(JsonValue::Array{}))};
            } catch (const FxError&) {
                continue;   // a bad rack in the file is not offered
            }
        }
    if (doc.is_object() && doc.has("stems") && doc["stems"].is_object())
        for (const auto& [fam, m] : doc["stems"].as_object()) {
            if (!m.is_object()) continue;
            auto& row = r.stems[fam];
            for (const auto& [stem, name] : m.as_object())
                if (name.is_string() && r.named.count(name.as_string())) row[stem] = name.as_string();
        }
    loaded = std::move(r);
    return *loaded;
}

}  // namespace

const std::vector<std::string> LEVELS = {"off", "light", "full"};

std::vector<std::string> fx_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : table()) v.push_back(k);
    return v;
}

Chain clean(const JsonValue& chain) {
    if (!chain.is_array()) throw FxError("an effects chain is a list of {\"fx\": name, ...}");
    if (chain.size() > MAX_CHAIN) throw FxError("an effects chain holds " + std::to_string(MAX_CHAIN) + " effects at most");
    Chain out;
    size_t i = 0;
    for (const auto& step : chain.as_array()) {
        ++i;
        const FxDef* d = step.is_object() && step.has("fx") && step["fx"].is_string() ? def_of(step["fx"].as_string()) : nullptr;
        if (!d) {
            std::string name = step.is_object() ? (step.has("fx") && step["fx"].is_string() ? step["fx"].as_string() : step.has("fx") ? step["fx"].dump() : "None")
                                                : (step.is_string() ? step.as_string() : step.dump());
            std::string have;
            for (const auto& n : fx_names()) have += (have.empty() ? "" : ", ") + n;
            throw FxError("effect " + std::to_string(i) + ": no effect '" + clip40(name) + "' (there are: " + have + ")");
        }
        Step row{step["fx"].as_string(), {}};
        for (const Param& p : d->params) {
            if (!step.has(p.key) || step[p.key].is_null()) continue;
            const JsonValue& v = step[p.key];
            const std::string where = "effect " + std::to_string(i) + " (" + row.fx + "): " + p.key;
            if (p.type == PT::Num) {
                if (!v.is_number() || !std::isfinite(v.as_number())) throw FxError(where + " must be a number");
                row.kw.set(p.key, std::max(-1e5, std::min(1e5, v.as_number())));
            } else if (p.type == PT::Bool) {
                // Python: bool(v) for a bool or an int, else False
                const bool b = v.is_bool() ? v.as_bool()
                                           : v.is_number() && std::floor(v.as_number()) == v.as_number() && v.as_number() != 0.0;
                row.kw.set(p.key, b);
            } else {
                if (!v.is_string() || std::find(p.choices.begin(), p.choices.end(), v.as_string()) == p.choices.end()) {
                    std::string opts;
                    for (const auto& c : p.choices) opts += (opts.empty() ? "" : ", ") + c;
                    throw FxError(where + " is one of " + opts);
                }
                row.kw.set(p.key, v.as_string());
            }
        }
        out.push_back(std::move(row));
    }
    return out;
}

JsonValue to_json(const Chain& chain) {
    JsonValue::Array a;
    for (const Step& s : chain) {
        JsonValue o = s.kw.json();
        o.as_object_mut()["fx"] = s.fx;
        a.push_back(std::move(o));
    }
    return JsonValue(std::move(a));
}

Stereo apply(const Stereo& x, int rate, const Chain& chain, double bpm, int64_t seed) {
    if (chain.size() > MAX_CHAIN) throw FxError("an effects chain holds " + std::to_string(MAX_CHAIN) + " effects at most");
    Stereo y = x;
    if (y.empty()) return y;
    for (size_t i = 0; i < chain.size(); ++i) {
        const FxDef* d = def_of(chain[i].fx);
        if (!d) throw FxError("effect " + std::to_string(i + 1) + ": no effect '" + clip40(chain[i].fx) + "'");
        Kw kw;   // only the effect's own parameters get through, as clean() would keep them
        for (const Param& p : d->params)
            if (auto it = chain[i].kw.items().find(p.key); it != chain[i].kw.items().end()) kw.set(p.key, it->second);
        if (d->tempo) kw.set("bpm", bpm);
        if (d->seeded) kw.set("seed", seed * 131 + int64_t(i));
        y = d->fn(y, rate, kw);
        for (int c = 0; c < 2; ++c)
            for (double v : y.ch(c))
                if (!std::isfinite(v))   // never hand a NaN to the mix
                    throw FxError("effect " + std::to_string(i + 1) + " (" + chain[i].fx + ") produced a broken signal");
        if (y.size() != x.size()) y.resize(x.size());
    }
    return y;
}

std::map<std::string, std::string> racks() {
    std::map<std::string, std::string> out;
    for (const auto& [k, v] : load().named) out[k] = v.first;
    return out;
}

Chain chain_of(const std::string& name) {
    const Racks& r = load();
    auto it = r.named.find(name);
    if (it == r.named.end()) {
        std::string have;
        for (const auto& [k, _] : r.named) have += (have.empty() ? "" : ", ") + k;
        throw FxError("no rack '" + clip40(name) + "': " + have);
    }
    return it->second.second;
}

Chain scaled(const Chain& chain, double k) {
    Chain out = chain;
    for (Step& s : out)
        for (const auto& w : WET)
            if (auto it = s.kw.items().find(w); it != s.kw.items().end() && it->second.is_num())
                s.kw.set(w, it->second.num() * k);
    return out;
}

Chain for_stem(const std::string& family, const std::string& stem, const std::string& level) {
    if (std::find(LEVELS.begin(), LEVELS.end(), level) == LEVELS.end() || level == "off") return {};
    const Racks& r = load();
    std::string name;
    for (const std::string& fam : {family, std::string("pop")}) {
        auto f = r.stems.find(fam);
        if (f == r.stems.end()) continue;
        auto s = f->second.find(stem);
        if (s != f->second.end() && !s->second.empty()) {
            name = s->second;
            break;
        }
    }
    if (name.empty()) return {};
    return scaled(chain_of(name), level == "light" ? 0.5 : 1.0);
}

void reload_racks() {
    std::lock_guard<std::mutex> lk(racks_mu);
    loaded.reset();
}

// ================================================================================================ backbeat
namespace backbeat {

namespace {
const std::set<int> BACKBEAT_NOTES = {37, 38, 39, 40};   // side stick / snap, snare, clap, electric snare
std::set<std::string> words(const char* s) {
    std::set<std::string> out;
    std::string w;
    for (const char* p = s;; ++p) {
        if (*p == ' ' || *p == '\0') {
            if (!w.empty()) out.insert(w);
            w.clear();
            if (!*p) break;
        } else {
            w += *p;
        }
    }
    return out;
}
// composer.Composer.CHOKE_FULL / CHOKE_BASS
const std::set<std::string> CHOKE_FULL = words(
    "trap trap_modern drill phonk latin_trap trap_soul rnb rnb_1 rnb_2 modern_rnb hip_hop rap boom_bap "
    "lo_fi_hiphop neo_soul_rb alternative_soul modern_soul afrobeats afropop afropop_modern");
const std::set<std::string> CHOKE_BASS = words(
    "soul classic_soul funk funk_soul pop indie_pop reggae latin latin_salsa gospel gospel_soul "
    "smooth dance childish_major");
double num_or(const JsonValue& o, const char* k, double def) {
    return o.is_object() && o.has(k) && o[k].is_number() ? o[k].as_number() : def;
}
bool truthy(const JsonValue& v) {   // Python truthiness of a JSON value
    if (v.is_bool()) return v.as_bool();
    if (v.is_number()) return v.as_number() != 0.0;
    if (v.is_string()) return !v.as_string().empty();
    if (v.is_array() || v.is_object()) return v.size() > 0;
    return false;
}
double round4(double v) { return std::nearbyint(v * 1e4) / 1e4; }
}  // namespace

std::optional<std::string> mode_for(const std::string& genre) {
    if (CHOKE_FULL.count(genre)) return std::string("full");
    if (CHOKE_BASS.count(genre)) return std::string("bass");
    return std::nullopt;
}

const std::map<std::string, Setting>& settings(const std::string& mode) {
    // (depth dB, hold s, release s, band Hz or none for the full band): a dip, not a mute.
    static const std::map<std::string, Setting> full = {{"bass", {-18.0, 0.05, 0.06, std::nullopt}},
                                                        {"drums", {-12.0, 0.08, 0.05, 130.0}}};
    static const std::map<std::string, Setting> bass = {{"bass", {-12.0, 0.04, 0.05, std::nullopt}}};
    static const std::map<std::string, Setting> none;
    return mode == "full" ? full : mode == "bass" ? bass : none;
}

std::vector<double> hits(const JsonValue& score, std::optional<double> length_s) {
    double bpm = num_or(score, "bpm", 0.0);
    if (!(bpm > 0.0) || !std::isfinite(bpm)) bpm = 120.0;
    const double spt = 60.0 / bpm / TPB;
    std::set<double> out;
    if (score.is_object() && score.has("tracks") && score["tracks"].is_array())
        for (const auto& t : score["tracks"].as_array()) {
            if (!t.is_object() || !t.has("kit") || !truthy(t["kit"])) continue;
            if (!t.has("notes") || !t["notes"].is_array()) continue;
            for (const auto& nt : t["notes"].as_array()) {
                if (!nt.is_array() || nt.size() < 4 || !nt[size_t(0)].is_number() || !nt[size_t(2)].is_number() ||
                    !nt[size_t(3)].is_number())
                    continue;
                if (BACKBEAT_NOTES.count(nt[size_t(2)].as_int()) && nt[size_t(3)].as_number() >= MIN_VELOCITY)
                    out.insert(round4(nt[size_t(0)].as_number() * spt));
            }
        }
    const double T = num_or(score, "seconds", 0.0);
    const bool loop = score.is_object() && score.has("loop") && truthy(score["loop"]);
    if (loop && T > 0 && length_s && *length_s > T * 1.5) {
        const std::set<double> first = out;
        for (double t : first) out.insert(round4(t + T));
    }
    return std::vector<double>(out.begin(), out.end());
}

Vec gain_curve(size_t n, int rate, const std::vector<double>& times, double depth_db, double hold_s, double release_s) {
    Vec g(n, 1.0);
    const double floor = std::pow(10.0, depth_db / 20.0);
    const int64_t fa = std::max<int64_t>(1, int64_t(FADE_S * rate)), ho = int64_t(hold_s * rate),
                  rl = std::max<int64_t>(1, int64_t(release_s * rate));
    Vec seg;   // raised-cosine in, hold, raised-cosine out
    for (int64_t i = 0; i < fa; ++i) {
        const double t = fa > 1 ? dsp::PI * double(i) / double(fa - 1) : 0.0;
        seg.push_back(floor + (1 - floor) * (0.5 + 0.5 * std::cos(t)));
    }
    seg.insert(seg.end(), size_t(std::max<int64_t>(0, ho)), floor);
    for (int64_t i = 0; i < rl; ++i) {
        const double t = rl > 1 ? dsp::PI * double(i) / double(rl - 1) : 0.0;
        seg.push_back(floor + (1 - floor) * (0.5 - 0.5 * std::cos(t)));
    }
    const int64_t N = int64_t(n), L = int64_t(seg.size());
    for (double t : times) {
        const int64_t a = int64_t((t - LEAD_S) * rate) - fa;
        if (a >= N || a + L <= 0) continue;
        for (int64_t i = std::max<int64_t>(0, a); i < std::min(N, a + L); ++i) g[size_t(i)] = std::min(g[size_t(i)], seg[size_t(i - a)]);
    }
    return g;
}

Stereo choke(const Stereo& x, int rate, const std::vector<double>& times, const Setting& s) {
    if (times.empty() || x.empty()) return x;
    const Vec g = gain_curve(x.size(), rate, times, s.depth_db, s.hold_s, s.release_s);
    Stereo y = x;
    if (!s.band_hz) {
        for (int c = 0; c < 2; ++c)
            for (size_t i = 0; i < y.size(); ++i) y.ch(c)[i] *= g[i];
        return y;
    }
    const Stereo lows = lowpass(x, rate, *s.band_hz, 4);
    for (int c = 0; c < 2; ++c)
        for (size_t i = 0; i < y.size(); ++i) y.ch(c)[i] -= lows.ch(c)[i] * (1.0 - g[i]);
    return y;
}

std::map<std::string, int> apply(const JsonValue& score, const std::map<std::string, std::string>& stems) {
    std::map<std::string, int> done;
    const std::string genre = score.is_object() && score.has("genre") && score["genre"].is_string() ? score["genre"].as_string() : "";
    const auto mode = mode_for(genre);
    if (!mode) return done;
    for (const auto& [stem, s] : settings(*mode)) {
        auto it = stems.find(stem);
        if (it == stems.end() || it->second.empty()) continue;
        try {
            auto [x, rate] = dsp::samples::read_wav(it->second);
            const auto ts = hits(score, double(x.size()) / double(rate));
            if (ts.empty()) continue;
            dsp::samples::write_wav(it->second, choke(x, rate, ts, s), rate);
            done[stem] = int(ts.size());
        } catch (const std::exception&) {
            continue;   // the stem stays as it was
        }
    }
    return done;
}

}  // namespace backbeat

}  // namespace pmg::fx
