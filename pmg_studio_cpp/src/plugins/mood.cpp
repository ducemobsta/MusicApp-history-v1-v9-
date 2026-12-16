// MOOD CHECK (port of pmg_dsp/mood.py). See include/pmg/plugins/mood.h.
#include "pmg/plugins/mood.h"

#include "pmg/plugins/patterns.h"
#include "pmg/plugins/shared.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <regex>
#include <set>

namespace pmg::dsp::mood {

const std::vector<std::string> DIMS = {"energy", "brightness", "valence", "tension", "warmth", "space", "weight"};
const std::map<std::string, std::string> DIM_DOC = {
    {"energy", "loudness, events per second and tempo"},
    {"brightness", "where the spectrum sits: dull .. bright"},
    {"valence", "minor / sad .. major / happy"},
    {"tension", "dissonance and an unclear key"},
    {"warmth", "low-mid body against upper-mid bite"},
    {"space", "stereo width and reverb between the hits"},
    {"weight", "share of energy below 150 Hz"},
};

// ranges per dimension; a dimension a mood does not mention is free
const std::map<std::string, Targets> MOODS = {
    // feelings
    {"happy", {{"valence", {0.6, 1.0}}, {"energy", {0.45, 1.0}}, {"brightness", {0.45, 1.0}}, {"tension", {0.0, 0.45}}}},
    {"joyful", {{"valence", {0.65, 1.0}}, {"energy", {0.5, 1.0}}, {"brightness", {0.5, 1.0}}, {"tension", {0.0, 0.4}}}},
    {"sad", {{"valence", {0.0, 0.4}}, {"energy", {0.0, 0.5}}, {"brightness", {0.0, 0.55}}}},
    {"melancholy", {{"valence", {0.0, 0.45}}, {"energy", {0.0, 0.55}}, {"space", {0.35, 1.0}}}},
    {"calm", {{"energy", {0.0, 0.42}}, {"tension", {0.0, 0.5}}, {"brightness", {0.0, 0.6}}}},
    {"peaceful", {{"energy", {0.0, 0.38}}, {"tension", {0.0, 0.35}}, {"valence", {0.45, 1.0}}, {"space", {0.35, 1.0}}}},
    {"chill", {{"energy", {0.15, 0.55}}, {"tension", {0.0, 0.45}}, {"warmth", {0.45, 1.0}}, {"brightness", {0.0, 0.6}}}},
    {"dark", {{"valence", {0.0, 0.42}}, {"brightness", {0.0, 0.45}}, {"weight", {0.4, 1.0}}}},
    {"tense", {{"tension", {0.5, 1.0}}, {"valence", {0.0, 0.5}}}},
    {"suspense", {{"tension", {0.5, 1.0}}, {"energy", {0.1, 0.6}}, {"valence", {0.0, 0.45}}}},
    {"scary", {{"tension", {0.6, 1.0}}, {"valence", {0.0, 0.35}}, {"brightness", {0.0, 0.55}}}},
    {"aggressive", {{"energy", {0.65, 1.0}}, {"brightness", {0.45, 1.0}}, {"weight", {0.45, 1.0}}}},
    {"angry", {{"energy", {0.65, 1.0}}, {"tension", {0.45, 1.0}}, {"valence", {0.0, 0.45}}}},
    {"epic", {{"energy", {0.55, 1.0}}, {"space", {0.5, 1.0}}, {"weight", {0.45, 1.0}}}},
    {"triumphant", {{"valence", {0.6, 1.0}}, {"energy", {0.55, 1.0}}, {"space", {0.4, 1.0}}, {"tension", {0.0, 0.5}}}},
    {"heroic", {{"valence", {0.55, 1.0}}, {"energy", {0.55, 1.0}}, {"weight", {0.4, 1.0}}}},
    {"mysterious", {{"tension", {0.35, 0.8}}, {"energy", {0.0, 0.5}}, {"space", {0.45, 1.0}}, {"valence", {0.1, 0.55}}}},
    {"dreamy", {{"space", {0.55, 1.0}}, {"energy", {0.0, 0.5}}, {"tension", {0.0, 0.45}}, {"brightness", {0.3, 0.75}}}},
    {"romantic", {{"warmth", {0.5, 1.0}}, {"energy", {0.1, 0.55}}, {"tension", {0.0, 0.6}}, {"valence", {0.35, 0.85}}}},
    {"soulful", {{"warmth", {0.5, 1.0}}, {"energy", {0.2, 0.65}}, {"tension", {0.1, 0.65}}, {"brightness", {0.15, 0.6}}}},
    {"warm", {{"warmth", {0.55, 1.0}}, {"brightness", {0.0, 0.6}}}},
    {"cold", {{"warmth", {0.0, 0.45}}, {"brightness", {0.4, 1.0}}, {"space", {0.4, 1.0}}}},
    {"nostalgic", {{"warmth", {0.5, 1.0}}, {"valence", {0.3, 0.75}}, {"brightness", {0.0, 0.5}}, {"energy", {0.1, 0.55}}}},
    {"hype", {{"energy", {0.7, 1.0}}, {"weight", {0.5, 1.0}}, {"valence", {0.35, 1.0}}}},
    {"groovy", {{"energy", {0.45, 0.85}}, {"weight", {0.4, 1.0}}, {"tension", {0.0, 0.55}}, {"warmth", {0.4, 1.0}}}},
    {"funky", {{"energy", {0.5, 0.9}}, {"weight", {0.35, 1.0}}, {"warmth", {0.35, 1.0}}, {"space", {0.0, 0.55}}}},
    {"lonely", {{"energy", {0.0, 0.38}}, {"valence", {0.0, 0.45}}, {"space", {0.5, 1.0}}, {"weight", {0.0, 0.55}}}},
    {"hopeful", {{"valence", {0.5, 0.9}}, {"energy", {0.3, 0.7}}, {"tension", {0.0, 0.45}}, {"space", {0.35, 1.0}}}},
    {"intense", {{"energy", {0.65, 1.0}}, {"tension", {0.4, 1.0}}}},
    {"playful", {{"valence", {0.6, 1.0}}, {"energy", {0.4, 0.8}}, {"brightness", {0.5, 1.0}}, {"weight", {0.0, 0.55}}}},
    {"eerie", {{"tension", {0.55, 1.0}}, {"space", {0.5, 1.0}}, {"energy", {0.0, 0.45}}, {"warmth", {0.0, 0.5}}}},
    {"gritty", {{"brightness", {0.4, 0.85}}, {"warmth", {0.2, 0.7}}, {"space", {0.0, 0.5}}, {"weight", {0.4, 1.0}}}},
    // game scenes
    {"boss", {{"energy", {0.7, 1.0}}, {"tension", {0.5, 1.0}}, {"weight", {0.5, 1.0}}, {"valence", {0.0, 0.45}}}},
    {"battle", {{"energy", {0.65, 1.0}}, {"tension", {0.4, 1.0}}, {"weight", {0.4, 1.0}}}},
    {"action", {{"energy", {0.65, 1.0}}, {"weight", {0.4, 1.0}}}},
    {"chase", {{"energy", {0.7, 1.0}}, {"tension", {0.45, 1.0}}}},
    {"stealth", {{"energy", {0.1, 0.45}}, {"tension", {0.45, 0.9}}, {"brightness", {0.0, 0.5}}, {"space", {0.2, 0.7}}}},
    {"exploration", {{"energy", {0.2, 0.6}}, {"tension", {0.1, 0.5}}, {"space", {0.45, 1.0}}}},
    {"menu", {{"energy", {0.2, 0.6}}, {"tension", {0.0, 0.45}}, {"space", {0.3, 0.9}}}},
    {"victory", {{"valence", {0.65, 1.0}}, {"energy", {0.55, 1.0}}, {"tension", {0.0, 0.4}}, {"brightness", {0.5, 1.0}}}},
    {"defeat", {{"valence", {0.0, 0.35}}, {"energy", {0.0, 0.45}}, {"space", {0.35, 1.0}}}},
    {"horror", {{"tension", {0.65, 1.0}}, {"valence", {0.0, 0.3}}, {"energy", {0.0, 0.6}}, {"warmth", {0.0, 0.5}}}},
    {"underwater", {{"brightness", {0.0, 0.4}}, {"space", {0.55, 1.0}}, {"energy", {0.0, 0.5}}}},
    {"space_level", {{"space", {0.6, 1.0}}, {"warmth", {0.0, 0.55}}, {"energy", {0.1, 0.6}}}},
    {"night_city", {{"energy", {0.3, 0.7}}, {"space", {0.4, 1.0}}, {"warmth", {0.35, 0.85}}, {"valence", {0.2, 0.6}}}},
    {"zombies", {{"tension", {0.6, 1.0}}, {"valence", {0.0, 0.3}}, {"weight", {0.4, 1.0}}, {"brightness", {0.0, 0.55}}}},
    {"training", {{"energy", {0.4, 0.75}}, {"tension", {0.0, 0.5}}}},
    {"credits", {{"energy", {0.2, 0.6}}, {"valence", {0.4, 0.85}}, {"space", {0.35, 1.0}}, {"tension", {0.0, 0.45}}}},
    {"lounge", {{"energy", {0.1, 0.5}}, {"warmth", {0.55, 1.0}}, {"tension", {0.1, 0.55}}, {"brightness", {0.0, 0.5}}}},
};

const std::map<std::string, std::string> ALIASES = {
    {"upbeat", "happy"}, {"cheerful", "happy"}, {"bright", "playful"}, {"fun", "playful"}, {"sorrowful", "sad"},
    {"somber", "melancholy"}, {"sombre", "melancholy"}, {"blue", "melancholy"}, {"relaxed", "calm"},
    {"relaxing", "calm"}, {"serene", "peaceful"}, {"tranquil", "peaceful"}, {"laid_back", "chill"},
    {"lofi", "chill"}, {"lo-fi", "chill"}, {"ominous", "dark"}, {"gloomy", "dark"}, {"sinister", "dark"},
    {"suspenseful", "suspense"}, {"creepy", "eerie"}, {"spooky", "eerie"}, {"haunting", "eerie"},
    {"terrifying", "scary"}, {"fierce", "aggressive"}, {"heavy", "aggressive"}, {"cinematic", "epic"},
    {"grand", "epic"}, {"majestic", "triumphant"}, {"glorious", "triumphant"}, {"brave", "heroic"},
    {"magical", "dreamy"}, {"ethereal", "dreamy"}, {"ambient", "dreamy"}, {"love", "romantic"},
    {"sensual", "romantic"}, {"soul", "soulful"}, {"rnb", "soulful"}, {"r&b", "soulful"}, {"neo_soul", "soulful"},
    {"cozy", "warm"}, {"icy", "cold"}, {"retro", "nostalgic"}, {"vintage", "nostalgic"}, {"energetic", "hype"},
    {"party", "hype"}, {"club", "hype"}, {"funk", "funky"}, {"danceable", "groovy"}, {"isolated", "lonely"},
    {"uplifting", "hopeful"}, {"inspiring", "hopeful"}, {"frantic", "intense"}, {"urgent", "chase"},
    {"fight", "battle"}, {"combat", "battle"}, {"war", "battle"}, {"boss_battle", "boss"}, {"boss_fight", "boss"},
    {"sneaky", "stealth"}, {"sneak", "stealth"}, {"explore", "exploration"}, {"adventure", "exploration"},
    {"title", "menu"}, {"title_screen", "menu"}, {"win", "victory"}, {"game_over", "defeat"}, {"lose", "defeat"},
    {"horrific", "horror"}, {"zombie", "zombies"}, {"undead", "zombies"}, {"space", "space_level"},
    {"sci-fi", "space_level"}, {"scifi", "space_level"}, {"cyberpunk", "night_city"}, {"noir", "night_city"},
    {"jazzy", "lounge"}, {"smooth", "lounge"}, {"gym", "training"}, {"outro", "credits"}, {"ending", "credits"},
};

namespace {

constexpr double DISS0 = 0.3;   // frame dissonance: rendered triads 0.1-0.25, 9th chords ~0.32, clusters 0.7-0.85
const std::set<std::string> STOP = {"a", "an", "the", "and", "or", "of", "for", "with", "very", "kind", "sort",
                                    "music", "song", "track", "theme", "level", "scene", "vibe", "vibes", "feel",
                                    "feeling", "mood", "type", "style", "like", "some", "bit", "little", "really",
                                    "quite", "but", "in", "on", "to", "at"};
constexpr size_t MAX_REQUEST = 200;

double rnd(double x, int d) {   // Python round(x, d) for reporting (ties are immaterial here)
    const double s = std::pow(10.0, d);
    return std::round(x * s) / s;
}
double ramp(double v, double lo, double hi) { return clip((v - lo) / (hi - lo), 0.0, 1.0); }

const std::map<std::pair<std::string, std::string>, std::string>& fixes() {
    static const std::map<std::pair<std::string, std::string>, std::string> F = {
        {{"energy", "up"}, "raise the tempo, use a denser groove (GrooveSmith density / ArpSmith rate 1/16), push the "
                           "drive or amp gain, or lift the mix level"},
        {{"energy", "down"}, "slow the tempo, thin the parts (lower density, ChordSmith rhythm hold), soften drive"},
        {{"brightness", "up"}, "open the filters (cutoff), pick a brighter preset, add treble / presence on the amp or EQ"},
        {{"brightness", "down"}, "close the filters, a darker preset (felt piano, warm pad), cut treble, add tape / lo-fi"},
        {{"valence", "up"}, "use a major key or a brighter progression (ChordSmith prog pop / soul / gospel)"},
        {{"valence", "down"}, "use a minor key (song key ...m) or a sad / dark progression (ChordSmith prog sad / trap)"},
        {{"tension", "up"}, "darker harmony (ChordSmith prog horror, more colour), dissonant intervals, a drone, Citrine "
                            "ring-mod or more FM, TremoLab / wah movement"},
        {{"tension", "down"}, "simpler triads (ChordSmith colour down), a clear key, less ring-mod / fold distortion"},
        {{"warmth", "up"}, "tube / tape saturation, a felt or soul piano, roll off the top (EQ high shelf down), "
                           "SoulGrand Neo-Soul Warm"},
        {{"warmth", "down"}, "cleaner tones, less low-mid, more presence (amp presence / EQ 3 kHz)"},
        {{"space", "up"}, "more reverb and delay, wider chorus / unison, a held pad (ChordSmith rhythm hold)"},
        {{"space", "down"}, "dry it (less reverb mix), mono-ish parts, shorter release / staccato"},
        {{"weight", "up"}, "add or raise the bass (SubForge / TrapLayer / Boom808), lower its register, bass EQ boost"},
        {{"weight", "down"}, "lower the bass level, high-pass the pads, a lighter bass preset"},
    };
    return F;
}

// Long renders: up to max_s seconds as 6 excerpts spread over the whole.
Stereo excerpt(const Stereo& x, int sr) {
    const size_t n = x.size(), lim = size_t(MAX_SECONDS * sr);
    if (n <= lim) return x;
    const size_t k = 6, seg = lim / k;
    Stereo out;
    for (size_t j = 0; j < k; ++j) {
        const size_t s = size_t(double(n - seg) * double(j) / double(k - 1));   // np.linspace(...).astype(int)
        out.l.insert(out.l.end(), x.l.begin() + long(s), x.l.begin() + long(s + seg));
        out.r.insert(out.r.end(), x.r.begin() + long(s), x.r.begin() + long(s + seg));
    }
    return out;
}

std::pair<double, double> diss(const Vec& c) {   // rough intervals (m2 / M7, tritone) against consonant ones
    double r = 0.0, k = 0.0;
    auto at = [&](size_t i, size_t s) { return c[(i + s) % 12]; };   // np.roll(c, -s)[i]
    for (size_t i = 0; i < 12; ++i) {
        r += c[i] * at(i, 1) + 0.6 * c[i] * at(i, 6) + 0.3 * c[i] * at(i, 2);
        k += c[i] * at(i, 7) + 0.6 * c[i] * at(i, 4) + 0.5 * c[i] * at(i, 3);
    }
    return {r, k};
}

JsonValue rows_json(const std::vector<Row>& rows) {
    JsonValue::Array a;
    for (const auto& r : rows) {
        JsonValue::Object o;   // assignments, not a nested initializer list (GCC 13 variant false positive)
        o["dim"] = r.dim;
        o["value"] = rnd(r.value, 3);
        if (r.range) {
            o["lo"] = r.range->first;
            o["hi"] = r.range->second;
            o["score"] = rnd(r.score, 3);
            o["ok"] = r.ok;
            if (!r.want.empty()) {
                o["want"] = r.want;
                o["fix"] = r.fix;
            }
        }
        a.emplace_back(std::move(o));   // in place: GCC 13 flags the moved temporary (false positive)
    }
    return JsonValue(std::move(a));
}

JsonValue strings(const std::vector<std::string>& v) {
    JsonValue::Array a;
    for (const auto& s : v) a.push_back(JsonValue(s));
    return JsonValue(std::move(a));
}

std::string fmt2(double v) {
    char b[32];
    std::snprintf(b, sizeof b, "%.2f", v);
    return b;
}

JsonValue run_check(const Stereo& x, const Parsed& pm, const std::string& request, int sr, std::optional<double> bpm,
                    const std::string& scale) {
    JsonValue::Object res;
    const JsonValue ft = features(x, sr, bpm, scale);
    const auto dims = dimensions(ft);
    JsonValue::Object dj;
    for (const auto& [d, v] : dims) dj[d] = v;
    res["request"] = request;
    res["moods"] = strings(pm.used);
    res["unknown_words"] = strings(std::vector<std::string>(pm.unknown.begin(),
                                                            pm.unknown.begin() + long(std::min<size_t>(12, pm.unknown.size()))));
    res["dims"] = JsonValue(std::move(dj));
    res["features"] = ft;
    if (ft.has("silent")) {
        res["fit"] = 0.0;
        res["ok"] = false;
        res["rows"] = JsonValue(JsonValue::Array{});
        res["fixes"] = strings({"the render is silent or under a quarter second"});
        res["verdict"] = "nothing to hear";
        return JsonValue(std::move(res));
    }
    if (pm.targets.empty()) {
        const auto names = mood_names();
        std::string list;
        for (size_t i = 0; i < std::min<size_t>(12, names.size()); ++i) list += (i ? ", " : "") + names[i];
        res["fit"] = JsonValue(nullptr);
        res["ok"] = JsonValue(nullptr);
        res["rows"] = rows_json(judge(dims, {}).rows);
        res["fixes"] = JsonValue(JsonValue::Array{});
        res["verdict"] = "no known mood words; measured only (moods: " + list + " ...)";
        return JsonValue(std::move(res));
    }
    const Judgement j = judge(dims, pm.targets);
    std::vector<Row> bad;
    for (const auto& r : j.rows)
        if (r.range && !r.ok) bad.push_back(r);
    std::stable_sort(bad.begin(), bad.end(), [](const Row& a, const Row& b) { return a.score < b.score; });
    bool very_bad = false;
    std::vector<std::string> fx;
    std::string wants;
    for (const auto& r : bad) {
        very_bad = very_bad || r.score < 0.4;
        fx.push_back(r.dim + ": " + r.want + " (" + fmt2(r.value) + ", wanted " + fmt2(r.range->first) + "-" +
                     fmt2(r.range->second) + ") -> " + r.fix);
        wants += (wants.empty() ? "" : ", ") + r.want + " " + r.dim;
    }
    res["fit"] = j.fit;
    res["ok"] = j.fit >= PASS && !very_bad;
    res["rows"] = rows_json(j.rows);
    res["fixes"] = strings(fx);
    res["verdict"] = j.fit >= PASS ? (bad.empty() ? std::string("fits") : "close; " + wants) : "does not fit yet: " + wants;
    res["note"] = "heuristic measure (not a trained model): trust big differences, double-check close calls";
    return JsonValue(std::move(res));
}

}  // namespace

std::vector<std::string> mood_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : MOODS) v.push_back(k);   // std::map: already sorted
    return v;
}

Parsed parse_mood(const JsonValue& custom) {
    Parsed p;
    if (custom.is_object())
        for (const auto& [k, v] : custom.as_object()) {
            if (std::find(DIMS.begin(), DIMS.end(), k) == DIMS.end() || !v.is_array() || v.size() != 2) continue;
            double a = clip(v[size_t(0)].as_number(), 0.0, 1.0), b = clip(v[size_t(1)].as_number(), 0.0, 1.0);
            if (a > b) std::swap(a, b);
            p.targets[k] = {a, b};
        }
    p.used = {"custom"};
    return p;
}

Parsed parse_mood(const std::string& text_in) {
    std::string s = text_in.substr(0, MAX_REQUEST);
    for (auto& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    static const std::regex word("[a-z][a-z&\\-]*");
    std::vector<std::string> toks;
    for (auto it = std::sregex_iterator(s.begin(), s.end(), word); it != std::sregex_iterator(); ++it)
        toks.push_back(it->str());
    Parsed p;
    std::vector<std::string> used;
    auto known = [](const std::string& t) { return MOODS.count(t) || ALIASES.count(t); };
    auto canon = [](const std::string& t) { auto a = ALIASES.find(t); return a == ALIASES.end() ? t : a->second; };
    for (size_t i = 0; i < toks.size();) {
        const std::string two = i + 1 < toks.size() ? toks[i] + "_" + toks[i + 1] : "";
        if (!two.empty() && known(two)) {
            used.push_back(canon(two));
            i += 2;
            continue;
        }
        std::string t = toks[i];
        if (!ALIASES.count(t)) std::replace(t.begin(), t.end(), '-', '_');
        if (MOODS.count(t)) used.push_back(t);
        else if (ALIASES.count(t)) used.push_back(ALIASES.at(t));
        else if (!STOP.count(t) && t.size() > 2) p.unknown.push_back(toks[i]);
        ++i;
    }
    for (const auto& u : used)   // dict.fromkeys: first occurrence, at most 6
        if (std::find(p.used.begin(), p.used.end(), u) == p.used.end() && p.used.size() < 6) p.used.push_back(u);
    for (const auto& m : p.used)
        for (const auto& [d, r] : MOODS.at(m)) {
            auto it = p.targets.find(d);
            if (it == p.targets.end()) {
                p.targets[d] = r;
                continue;
            }
            const double a = std::max(it->second.first, r.first), b = std::min(it->second.second, r.second);
            if (a <= b) {
                it->second = {a, b};
            } else {   // they disagree: meet in the middle
                const double c = 0.5 * (a + b);
                it->second = {std::max(0.0, c - 0.1), std::min(1.0, c + 0.1)};
            }
        }
    return p;
}

JsonValue features(const Stereo& x_in, int sr, std::optional<double> bpm, const std::string& scale) {
    Stereo x = excerpt(x_in, sr);
    for (Vec* c : {&x.l, &x.r})
        for (auto& v : *c)
            if (!std::isfinite(v)) v = 0.0;   // np.nan_to_num (inf -> 0 is the safe reading here)
    const size_t n = x.size();
    Vec m(n);
    for (size_t i = 0; i < n; ++i) m[i] = 0.5 * (x.l[i] + x.r[i]);
    JsonValue::Object out;
    out["seconds"] = rnd(double(n) / sr, 2);
    if (n < size_t(sr / 4) || std::all_of(m.begin(), m.end(), [](double v) { return v == 0.0; })) {
        out["silent"] = true;
        return JsonValue(std::move(out));
    }
    // loudness: short-term rms over 400 ms windows
    const size_t w = size_t(0.4 * sr);
    Vec st;
    if (n >= w) {
        const size_t k = std::max<size_t>(1, n / w);
        for (size_t b = 0; b < k; ++b) {
            double s = 0.0;
            for (size_t i = b * w; i < (b + 1) * w; ++i) s += m[i] * m[i];
            st.push_back(std::sqrt(s / double(w) + 1e-12));
        }
    } else {
        double s = 0.0;
        for (double v : m) s += v * v;
        st.push_back(std::sqrt(s / double(n)));
    }
    Vec loud;
    if (st.size() > 3) {
        const double thr = percentile(st, 30) * 0.999;
        for (double v : st)
            if (v > thr) loud.push_back(v);
    } else {
        loud = st;
    }
    double ls = 0.0;
    for (double v : loud) ls += v * v;
    out["rms_db"] = rnd(20 * std::log10(std::sqrt(ls / double(std::max<size_t>(1, loud.size()))) + 1e-9), 2);
    out["dynamics_db"] = rnd(20 * std::log10((percentile(st, 95) + 1e-9) / (percentile(st, 20) + 1e-9)), 2);

    // spectrum
    const size_t NF = 2048;
    const auto mag = analysis::stft_mag(m, NF, 1024);
    const size_t nb = NF / 2 + 1;
    Vec spec(nb, 0.0), f(nb);
    for (size_t b = 0; b < nb; ++b) f[b] = double(b) * sr / double(NF);
    double flux_sum = 0.0;
    for (size_t t = 0; t < mag.size(); ++t) {
        double num = 0.0, den = 0.0;
        for (size_t b = 0; b < nb; ++b) {
            spec[b] += mag[t][b] * mag[t][b];
            if (t > 0) {
                num += std::max(mag[t][b] - mag[t - 1][b], 0.0);
                den += mag[t][b];
            }
        }
        if (t > 0) flux_sum += num / (den + 1e-9);
    }
    for (auto& v : spec) v /= double(std::max<size_t>(1, mag.size()));
    double tot = 1e-12, hs = 0.0, hf = 0.0;
    for (size_t b = 0; b < nb; ++b) {
        if (f[b] > 20) tot += spec[b];
        if (f[b] > 120) {
            hs += spec[b];
            hf += spec[b] * f[b];
        }
    }
    out["centroid_hz"] = rnd(hf / (hs + 1e-12), 1);
    out["flux"] = rnd(mag.size() > 2 ? flux_sum / double(mag.size() - 1) : 0.0, 4);
    auto band = [&](double a, double b) {
        double s = 0.0;
        for (size_t k = 0; k < nb; ++k)
            if (f[k] >= a && f[k] < b) s += spec[k];
        return s / tot;
    };
    out["low_share"] = rnd(band(20, 150), 4);
    out["lowmid_share"] = rnd(band(150, 800), 4);
    out["presence_share"] = rnd(band(2000, 6000), 4);
    out["air_share"] = rnd(band(6000, 20000), 4);

    // rhythm
    const auto [env, hop] = analysis::onset_env(m, sr);
    const auto on = analysis::pick_onsets(env, hop, 0.5);
    out["onsets_per_s"] = rnd(double(on.size()) / (double(n) / sr), 3);
    if (bpm) {
        out["bpm"] = *bpm;
        out["bpm_from"] = "song";
    } else {   // an estimate can be off by x2 / x1/2: fold it to 70..140
        auto [b, clar] = analysis::tempo(env, hop);
        while (b > 140.0) b /= 2.0;
        while (b > 0 && b < 70.0) b *= 2.0;
        out["bpm"] = rnd(b, 1);
        out["bpm_from"] = "estimate (folded to 70-140)";
        out["beat_clarity"] = rnd(clar, 3);
    }

    // harmony
    const Vec ch = analysis::chroma(m, sr);
    const auto key = analysis::estimate_key(ch);
    out["key"] = NOTE_NAMES[size_t(key.tonic)] + (key.mode == "major" ? "" : "m");
    out["key_clarity"] = rnd(key.clarity, 3);
    double majorness = key.majorness;
    if (!scale.empty()) {
        out["scale"] = scale;
        majorness = clip(0.5 * majorness + (scale_minor(scale) ? -0.6 : 0.6), -1.0, 1.0);
    }
    out["majorness"] = rnd(majorness, 3);
    const auto [C, E] = analysis::chroma_frames(m, sr, 16384, 8192, 130.0, 1400.0);   // fundamentals, fine bins
    double esum = 0.0;
    for (double e : E) esum += e;
    double dis = 0.0;
    if (!E.empty() && esum > 0) {   // chord by chord: what sounds together, not the whole piece
        for (size_t t = 0; t < C.size(); ++t) {
            const auto [r, k] = diss(C[t]);
            dis += E[t] / esum * r / (r + k + 1e-9);
        }
    }
    out["dissonance"] = rnd(dis, 4);
    double csum = 0.0, ent = 0.0;
    for (double v : ch) csum += v;
    for (double v : ch) {
        const double c = v / (csum + 1e-12);
        ent -= c * std::log(c + 1e-12);
    }
    out["chroma_flatness"] = rnd(ent / std::log(12.0), 4);

    // space: stereo width and what sits between the hits
    double sm = 0.0, ss = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double mid = 0.5 * (x.l[i] + x.r[i]), side = 0.5 * (x.l[i] - x.r[i]);
        sm += mid * mid;
        ss += side * side;
    }
    out["width"] = rnd(std::sqrt((ss / double(n)) / (sm / double(n) + 1e-12)), 4);
    Vec pre(n + 1, 0.0);   // np.convolve(m**2, ones(512)/512, "same")[::256]: mean of m2[i-256 .. i+255]
    for (size_t i = 0; i < n; ++i) pre[i + 1] = pre[i] + m[i] * m[i];
    Vec e;
    for (size_t i = 0; i < n; i += 256) {
        const size_t a = i >= 256 ? i - 256 : 0, b = std::min(n, i + 256);
        e.push_back(std::sqrt(std::max(0.0, pre[b] - pre[a]) / 512.0 + 1e-12));
    }
    out["fill"] = rnd(percentile(e, 25) / (percentile(e, 95) + 1e-9), 4);
    return JsonValue(std::move(out));
}

std::map<std::string, double> dimensions(const JsonValue& ft) {
    std::map<std::string, double> d;
    if (ft.has("silent")) {
        for (const auto& k : DIMS) d[k] = 0.0;
        return d;
    }
    auto g = [&](const char* k, double def = 0.0) { return ft.has(k) ? ft[k].as_number(def) : def; };
    const double loud = ramp(g("rms_db"), -30.0, -12.0);
    const double dens = ramp(std::log2(g("onsets_per_s") + 0.25), std::log2(1.0), std::log2(8.0));
    const double bpm = g("bpm");
    const double tem = ramp(bpm > 0 ? bpm : 100.0, 65.0, 160.0);
    const double flux = ramp(g("flux"), 0.04, 0.22);
    const double bright = ramp(std::log2(std::max(g("centroid_hz"), 50.0)), std::log2(500.0), std::log2(3500.0));
    const double maj = g("majorness");
    const double energy = clip(0.15 * loud + 0.35 * dens + 0.3 * tem + 0.2 * flux, 0.0, 1.0);
    const double valence = clip(0.5 + 0.38 * maj + 0.1 * (tem - 0.5) + 0.08 * (bright - 0.5), 0.0, 1.0);
    const double tension = clip(0.12 + 1.3 * (g("dissonance") - DISS0) + 0.25 * (1.0 - g("key_clarity")) +
                                    0.2 * std::max(0.0, -maj), 0.0, 1.0);
    const double body = g("lowmid_share") + 0.3 * g("low_share"), bite = g("presence_share") + 0.6 * g("air_share");
    const double warmth = ramp(std::log2((body + 1e-4) / (bite + 1e-4)), 1.0, 7.0);
    const double space = clip(0.5 * ramp(g("width"), 0.05, 0.6) + 0.5 * ramp(g("fill"), 0.03, 0.4), 0.0, 1.0);
    const double weight = ramp(g("low_share"), 0.1, 0.7);
    d = {{"energy", rnd(energy, 3)},   {"brightness", rnd(bright, 3)}, {"valence", rnd(valence, 3)},
         {"tension", rnd(tension, 3)}, {"warmth", rnd(warmth, 3)},     {"space", rnd(space, 3)},
         {"weight", rnd(weight, 3)}};
    return d;
}

Judgement judge(const std::map<std::string, double>& dims, const Targets& targets) {
    Judgement j;
    double wsum = 0.0, ssum = 0.0;
    for (const auto& d : DIMS) {
        Row r;
        r.dim = d;
        auto it = dims.find(d);
        r.value = it == dims.end() ? 0.0 : it->second;
        auto t = targets.find(d);
        if (t != targets.end()) {
            const auto [lo, hi] = t->second;
            const double off = r.value < lo ? lo - r.value : r.value > hi ? r.value - hi : 0.0;
            r.range = t->second;
            r.score = clip(1.0 - off / 0.3, 0.0, 1.0);
            r.ok = off <= 0.05;
            if (off > 0.05) {
                const std::string way = r.value < lo ? "up" : "down";
                r.want = way == "up" ? "more" : "less";
                r.fix = fixes().at({d, way});
            }
            wsum += 1.0;
            ssum += r.score;
        }
        j.rows.push_back(r);
    }
    j.fit = rnd(wsum > 0 ? ssum / wsum : 1.0, 3);
    return j;
}

JsonValue check(const Stereo& x, const std::string& request, int sr, std::optional<double> bpm, const std::string& scale) {
    return run_check(x, parse_mood(request), request.substr(0, MAX_REQUEST), sr, bpm, scale);
}

JsonValue check(const Stereo& x, const JsonValue& custom, int sr, std::optional<double> bpm, const std::string& scale) {
    return run_check(x, parse_mood(custom), "custom", sr, bpm, scale);
}

std::vector<std::pair<std::string, double>> describe(const std::map<std::string, double>& dims) {
    std::vector<std::pair<std::string, double>> sc;
    for (const auto& [m, tg] : MOODS) sc.push_back({m, judge(dims, tg).fit});
    std::stable_sort(sc.begin(), sc.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    if (sc.size() > 5) sc.resize(5);
    return sc;
}

std::string summary(const JsonValue& res) {
    if (!res.has("fit") || res["fit"].is_null()) return res.has("verdict") ? res["verdict"].as_string("") : "";
    std::string moods;
    for (const auto& m : res["moods"].as_array()) moods += (moods.empty() ? "" : "+") + m.as_string();
    std::string s = "mood '" + res["request"].as_string("") + "' (" + moods + "): fit " + fmt2(res["fit"].as_number()) +
                    " -> " + (res["ok"].as_bool() ? "PASS" : "FAIL") + " (" + res["verdict"].as_string("") + ")\n ";
    for (const auto& d : DIMS) s += " " + d + " " + fmt2(res["dims"][d].as_number());
    const auto& fx = res["fixes"].as_array();
    for (size_t i = 0; i < std::min<size_t>(5, fx.size()); ++i) s += "\n  fix " + fx[i].as_string();
    if (res.has("unknown_words") && res["unknown_words"].size()) {
        std::string u;
        for (const auto& w : res["unknown_words"].as_array()) u += (u.empty() ? "" : ", ") + w.as_string();
        s += "\n  (words not used: " + u + ")";
    }
    return s;
}

JsonValue moods_json() {
    JsonValue::Object moods, aliases, docs;
    for (const auto& [m, tg] : MOODS) {
        JsonValue::Object o;
        for (const auto& [d, r] : tg) o[d] = JsonValue(JsonValue::Array{r.first, r.second});
        moods[m] = JsonValue(std::move(o));
    }
    for (const auto& [a, m] : ALIASES) aliases[a] = m;
    for (const auto& [d, t] : DIM_DOC) docs[d] = t;
    return JsonValue(JsonValue::Object{{"moods", JsonValue(std::move(moods))},
                                       {"aliases", JsonValue(std::move(aliases))},
                                       {"dimensions", JsonValue(std::move(docs))},
                                       {"pass_at", PASS}});
}

}  // namespace pmg::dsp::mood
