// Port of studio/palette.py. See include/pmg/studio/palette.h.
#include "pmg/studio/palette.h"

#include <algorithm>
#include <memory>
#include <regex>

#include "pmg/studio/feel.h"
#include "pmg/studio/selector.h"

namespace pmg::studio::palette {

namespace {
#include "palette_tables.inc"

template <class V>
const V* find_in(const std::vector<std::pair<std::string, V>>& v, const std::string& k) {
    for (const auto& kv : v)
        if (kv.first == k) return &kv.second;
    return nullptr;
}

const std::regex& block_re() {
    static const std::regex re(BLOCK_RE, std::regex::ECMAScript | std::regex::icase | std::regex::optimize);
    return re;
}

// one compiled include filter per kind (KINDS_DATA order)
const std::vector<std::unique_ptr<std::regex>>& include_res() {
    static const std::vector<std::unique_ptr<std::regex>> v = [] {
        std::vector<std::unique_ptr<std::regex>> out;
        for (const auto& k : KINDS_DATA)
            out.push_back(k.include.empty() ? nullptr
                                            : std::make_unique<std::regex>(k.include, std::regex::ECMAScript |
                                                                                          std::regex::icase |
                                                                                          std::regex::optimize));
        return out;
    }();
    return v;
}

bool variant_bank(int b) {
    return std::find(VARIANT_BANKS_DATA.begin(), VARIANT_BANKS_DATA.end(), b) != VARIANT_BANKS_DATA.end();
}

std::string key_of(int b, int p) { return std::to_string(b) + ":" + std::to_string(p); }

template <class T>
const T& weighted(PyRandom& rng, const std::vector<std::pair<T, double>>& items) {
    double tot = 0.0;
    for (const auto& it : items) tot += it.second;
    const double r = rng.random() * tot;
    double acc = 0.0;
    for (const auto& it : items) {
        acc += it.second;
        if (r <= acc) return it.first;
    }
    return items.back().first;
}
}  // namespace

const char* const BLEND_ROLES[3] = {"comp", "pad", "counter"};
const double EXPLORE = 0.0;
const double VARIANT_EXPLORE = 0.35;

const std::vector<KindDef>& kinds() { return KINDS_DATA; }

const KindDef* find_kind(const std::string& kind) {
    for (const auto& k : KINDS_DATA)
        if (k.name == kind) return &k;
    return nullptr;
}

bool blocked(const std::string& n) { return std::regex_search(n, block_re()); }

std::optional<std::string> gm_kind_of(int bank, int program, const std::string& name) {
    const auto& res = include_res();
    for (size_t i = 0; i < KINDS_DATA.size(); ++i) {
        const KindDef& k = KINDS_DATA[i];
        if (program == k.program && variant_bank(bank) && (!res[i] || std::regex_search(name, *res[i])))
            return k.name;
    }
    return std::nullopt;
}

std::string group_of(const std::string& genre) {
    const std::string* g = find_in(GROUPS_DATA, genre);
    return g ? *g : "pop";
}

Weighted bass_kinds(const std::string& genre) {
    if (const Weighted* w = find_in(BASS_RULE_DATA, genre); w && !w->empty()) return *w;
    const RolePools* p = find_in(POOLS_DATA, group_of(genre));
    const Weighted* b = p ? find_in(*p, std::string("bass")) : nullptr;
    return b ? *b : Weighted{};
}

Weighted pool(const std::string& genre, const std::string& role) {
    if (role == "bass") return bass_kinds(genre);
    if (const RolePools* own = find_in(GENRE_POOLS_DATA, genre))
        if (const Weighted* w = find_in(*own, role); w && !w->empty()) return *w;
    const RolePools* p = find_in(POOLS_DATA, group_of(genre));
    const Weighted* w = p ? find_in(*p, role) : nullptr;
    return w ? *w : Weighted{};
}

std::vector<std::string> kinds_for_name(const std::string& name) {
    if (name.empty()) return {};
    const auto* k = find_in(SHEET_KINDS_DATA, name);
    return k ? *k : std::vector<std::string>{};
}

bool fits(const std::string& genre, const std::string& role, const std::string& name) {
    const std::vector<std::string> named = kinds_for_name(name);
    for (const auto& kw : pool(genre, role))
        if (std::find(named.begin(), named.end(), kw.first) != named.end()) return true;
    return false;
}

std::vector<std::string> role_kinds(const std::string& role) {
    std::set<std::string> pooled, anywhere;
    for (const auto& g : POOLS_DATA)
        for (const auto& r : g.second) {
            for (const auto& kw : r.second) {
                anywhere.insert(kw.first);
                if (r.first == role) pooled.insert(kw.first);
            }
        }
    std::set<std::string> out = pooled;
    static const std::map<std::string, std::vector<std::string>> role_arts = [] {
        const std::vector<std::string> lead = {"wind", "brass", "voice", "synth", "keys", "mallet", "pluck", "bowed",
                                               "organ"};
        return std::map<std::string, std::vector<std::string>>{
            {"lead", lead}, {"counter", lead}, {"double", lead},
            {"comp", {"keys", "pluck", "organ", "mallet"}},
            {"pad", {"bowed", "organ", "synth", "voice", "wind", "brass"}},
            {"arp", {"keys", "mallet", "pluck", "synth"}}};
    }();
    for (const auto& k : KINDS_DATA) {
        if (anywhere.count(k.name)) continue;
        bool ok = false;
        if (role == "bass") {
            ok = k.lo <= 36 && k.hi <= 76 &&
                 (k.art == "pluck" || k.art == "bowed" || k.art == "brass" || k.art == "wind" || k.art == "synth");
        } else if (auto it = role_arts.find(role); it != role_arts.end()) {
            const bool art_ok = std::find(it->second.begin(), it->second.end(), k.art) != it->second.end();
            const bool hi_ok = (role == "lead" || role == "counter" || role == "double" || role == "arp") ? k.hi >= 76
                                                                                                         : true;
            const bool lo_ok = role == "comp" ? k.lo <= 62 : true;
            ok = art_ok && hi_ok && lo_ok;
        }
        if (ok) out.insert(k.name);
    }
    return {out.begin(), out.end()};
}

Pick::Pick(std::string k, int b, int p, std::string n) : kind(std::move(k)), bank(b), program(p), name(std::move(n)) {
    if (const KindDef* d = find_kind(kind)) {
        lo = d->lo;
        hi = d->hi;
        art = d->art;
    }
}

Palette::Palette(const SoundInfo* sound, bool require_level) {
    static const std::vector<Preset> none;
    const std::vector<Preset>& presets = sound ? sound->presets : none;
    if (sound) {
        preferred_ = sound->preferred;
        usage_ = sound->usage;
        if (!sound->presets.empty()) {
            auto ix = std::make_shared<const selector::Index>(*sound);
            if (ix->size()) index_ = std::move(ix);
        }
    }
    const bool level = sound && require_level && !sound->melodic_loudness.empty();
    const auto& res = include_res();
    // a preset blocked once is blocked for every kind
    std::vector<char> is_blocked(presets.size());
    for (size_t i = 0; i < presets.size(); ++i) is_blocked[i] = blocked(presets[i].name) ? 1 : 0;
    for (size_t ki = 0; ki < KINDS_DATA.size(); ++ki) {
        const KindDef& kd = KINDS_DATA[ki];
        std::vector<Preset> vs;
        for (size_t i = 0; i < presets.size(); ++i) {
            const Preset& pr = presets[i];
            if (is_blocked[i]) continue;
            auto cat = sound->catalog.find({pr.bank, pr.program});
            if (cat != sound->catalog.end()) {
                if (cat->second != kd.name) continue;
            } else if (pr.program != kd.program || !variant_bank(pr.bank) ||
                       (res[ki] && !std::regex_search(pr.name, *res[ki]))) {
                continue;
            }
            if (level) {
                auto it = sound->melodic_loudness.find(key_of(pr.bank, pr.program));
                if (it == sound->melodic_loudness.end() || it->second < -45.0) continue;
            }
            vs.push_back(pr);
        }
        std::sort(vs.begin(), vs.end(), [](const Preset& a, const Preset& b) {
            if (a.bank != b.bank) return a.bank < b.bank;
            if (a.program != b.program) return a.program < b.program;
            return a.name < b.name;
        });
        variants_[kd.name] = std::move(vs);
    }
}

const std::vector<Preset>& Palette::variants_of(const std::string& kind) const {
    static const std::vector<Preset> none;
    auto it = variants_.find(kind);
    return it == variants_.end() ? none : it->second;
}

std::vector<std::pair<int, int>> Palette::candidates() const {
    std::set<std::pair<int, int>> out;
    for (const auto& kv : variants_)
        for (const auto& p : kv.second) out.insert({p.bank, p.program});
    return {out.begin(), out.end()};
}

double Palette::freshness(const std::string& kind) const {
    if (!usage_) return 1.0;
    bool any = false;
    double best = 0.0;
    std::vector<std::string> keys;
    for (const auto& p : variants_of(kind)) keys.push_back(key_of(p.bank, p.program));
    if (index_)
        for (const auto* e : index_->by_kind(kind)) keys.push_back(e->key());
    for (const auto& k : keys) {
        const double w = usage_(k);
        best = any ? std::max(best, w) : w;
        any = true;
    }
    return any ? best : 1.0;
}

bool Palette::playable(const std::string& kind) const {
    return !variants_of(kind).empty() || (index_ && !index_->by_kind(kind).empty());
}

std::optional<std::string> Palette::explore(const std::string& role, PyRandom& rng,
                                            const std::set<std::string>& avoid) const {
    std::vector<std::pair<std::string, double>> items;
    for (const auto& k : role_kinds(role))
        if (!avoid.count(k) && playable(k)) items.push_back({k, 0.15 + freshness(k)});
    if (items.empty()) return std::nullopt;
    return weighted(rng, items);
}

Pick Palette::variant(const std::string& kind, PyRandom& rng) const {
    if (index_) {
        const std::vector<const selector::Entry*> ents = index_->by_kind(kind);
        if (!ents.empty() && usage_ && rng.random() < VARIANT_EXPLORE) {
            std::vector<std::pair<const selector::Entry*, double>> items;
            for (const auto* e : ents) items.push_back({e, 0.1 + usage_(e->key())});
            const selector::Entry* e = weighted(rng, items);
            return Pick(kind, e->bank, e->program, e->name);
        }
        if (!ents.empty()) {
            const selector::Ranked ranked =
                index_->rank({{kind, 1.0}}, group_, mood_, taken_, usage_, preferred_, 10);
            if (!ranked.empty()) {
                double tot = 0.0;
                for (const auto& r : ranked) tot += r.first;
                const double r = rng.random() * tot;
                double acc = 0.0;
                const selector::Entry* pick = ranked.back().second;
                for (const auto& [w, e] : ranked) {
                    acc += w;
                    if (r <= acc) {
                        pick = e;
                        break;
                    }
                }
                return Pick(kind, pick->bank, pick->program, pick->name);
            }
        }
    }
    const std::vector<Preset>& vs = variants_of(kind);
    if (vs.empty()) {
        const KindDef* d = find_kind(kind);
        const int prog = d ? d->program : 0;
        return Pick(kind, 0, prog, "GM " + std::to_string(prog));
    }
    std::vector<std::pair<size_t, double>> items;
    items.reserve(vs.size());
    for (size_t i = 0; i < vs.size(); ++i) {
        const Preset& p = vs[i];
        const double base = preferred_.count({p.bank, p.program}) ? 3.0 : (p.bank == 0 ? 2.0 : 1.0);
        items.push_back({i, base * (usage_ ? usage_(key_of(p.bank, p.program)) : 1.0)});
    }
    const Preset& p = vs[weighted(rng, items)];
    return Pick(kind, p.bank, p.program, p.name);
}

std::optional<Pick> Palette::pick(const std::string& genre, const std::string& role, long long seed,
                                  const std::string& prefer, const std::set<std::string>& avoid,
                                  const std::string& mood, const std::map<std::string, double>& boost,
                                  const Band& band) {
    PyRandom rng = salted_rng(seed, "palette|" + group_of(genre) + "|" + role);
    group_ = group_of(genre);
    mood_ = mood;
    taken_ = band;
    const std::vector<std::string> named = kinds_for_name(prefer);
    std::optional<std::string> wander;
    if (named.empty() && usage_ && EXPLORE > 0.0 && rng.random() < EXPLORE) wander = explore(role, rng, avoid);
    std::string kind;
    if (!named.empty()) {
        kind = named[size_t(rng.randrange(int64_t(named.size())))];
    } else if (wander) {
        kind = *wander;
    } else {
        const Weighted base = pool(genre, role);
        const auto* lean = find_in(MOOD_LEAN_DATA, mood);
        Weighted items;
        for (const auto& kw : base) {
            if (avoid.count(kw.first)) continue;
            double w = kw.second;
            if (lean)
                if (const KindDef* d = find_kind(kw.first))
                    if (const double* l = find_in(*lean, d->art)) w *= *l;
            if (auto b = boost.find(kw.first); b != boost.end()) w *= b->second;
            items.push_back({kw.first, w});
        }
        if (items.empty()) items = base;
        if (items.empty()) return std::nullopt;
        kind = weighted(rng, items);
    }
    return variant(kind, rng);
}

std::optional<Pick> Palette::pick_slot(const std::string& genre, const Weighted& kinds_in, long long seed,
                                       const std::string& salt, const std::string& mood,
                                       const std::set<std::string>& avoid, const Band& band) {
    group_ = group_of(genre);
    mood_ = mood;
    taken_ = band;
    Weighted pl;
    for (const auto& kw : kinds_in)
        if (find_kind(kw.first) && !avoid.count(kw.first)) pl.push_back(kw);
    if (pl.empty())
        for (const auto& kw : kinds_in)
            if (find_kind(kw.first)) pl.push_back(kw);
    if (pl.empty()) return std::nullopt;
    if (index_)
        if (const selector::Entry* e = index_->choose(pl, group_, seed, salt, mood_, taken_, usage_, preferred_))
            return Pick(e->kind, e->bank, e->program, e->name);
    PyRandom rng = salted_rng(seed, salt);
    const std::string kind = weighted(rng, pl);
    return variant(kind, rng);
}

}  // namespace pmg::studio::palette
