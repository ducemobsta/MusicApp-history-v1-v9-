// Port of studio/sound/selection/selector.py. See include/pmg/studio/selector.h.
#include "pmg/studio/selector.h"

#include <algorithm>
#include <memory>
#include <regex>

#include "pmg/studio/feel.h"

namespace pmg::studio::selector {

namespace {
#include "selector_tables.inc"

constexpr auto RX_FLAGS = std::regex::ECMAScript | std::regex::icase | std::regex::optimize;

const std::vector<std::pair<std::regex, std::string>>& kind_res() {
    static const std::vector<std::pair<std::regex, std::string>> v = [] {
        std::vector<std::pair<std::regex, std::string>> out;
        for (const auto& kw : KIND_WORDS_DATA) out.emplace_back(std::regex(kw.first, RX_FLAGS), kw.second);
        return out;
    }();
    return v;
}
const std::vector<std::pair<std::string, std::regex>>& tag_res() {
    static const std::vector<std::pair<std::string, std::regex>> v = [] {
        std::vector<std::pair<std::string, std::regex>> out;
        for (const auto& tw : TAG_WORDS_DATA) out.emplace_back(tw.first, std::regex(tw.second, RX_FLAGS));
        return out;
    }();
    return v;
}
const std::regex& drum_piece() {
    static const std::regex re(DRUM_PIECE_RE, RX_FLAGS);
    return re;
}

template <class V>
const V* find_in(const std::vector<std::pair<std::string, V>>& v, const std::string& k) {
    for (const auto& kv : v)
        if (kv.first == k) return &kv.second;
    return nullptr;
}
double lean(const std::vector<std::pair<std::string, std::vector<std::pair<std::string, double>>>>& table,
            const std::string& row, const std::string& tag) {
    if (const auto* r = find_in(table, row))
        if (const double* w = find_in(*r, tag)) return *w;
    return 1.0;
}

double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    const size_t n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}
}  // namespace

std::optional<std::string> kind_of_name(const std::string& name) {
    if (std::regex_search(name, drum_piece())) return std::nullopt;
    for (const auto& [rx, k] : kind_res())
        if (std::regex_search(name, rx)) return k;
    return std::nullopt;
}

std::vector<std::string> tags_of(const std::string& name) {
    std::vector<std::string> out;
    for (const auto& [t, rx] : tag_res())
        if (std::regex_search(name, rx)) out.push_back(t);
    return out;
}

bool Entry::has_tag(const std::string& t) const { return std::find(tags.begin(), tags.end(), t) != tags.end(); }

Index::Index(const palette::SoundInfo& sound) {
    for (const auto& pr : sound.presets) {
        const int b = pr.bank, p = pr.program;
        if ((b >= 120 && b != 121) || b == 128) continue;     // kits and the selection layers are not instruments
        if (palette::blocked(pr.name)) continue;
        std::optional<std::string> kind;
        if (auto c = sound.catalog.find({b, p}); c != sound.catalog.end()) {
            if (c->second == "kit" || c->second == "pads") continue;
            kind = c->second;
        }
        if (!kind) {
            kind = palette::gm_kind_of(b, p, pr.name);
            if (!kind) kind = kind_of_name(pr.name);
        }
        if (!kind || kind->empty() || !palette::find_kind(*kind)) continue;
        const std::string key = std::to_string(b) + ":" + std::to_string(p);
        Entry e;
        if (auto m = sound.manifest.find(key); m != sound.manifest.end()) {
            if (m->second.is_sfx) continue;                   // the manifest says it is a sound effect
            for (const auto& [g, w] : m->second.genre_fit) {
                const std::string* grp = find_in(FIT_GROUP_DATA, g);
                if (!grp) continue;
                auto it = std::find_if(e.fit.begin(), e.fit.end(), [&](const auto& f) { return f.first == *grp; });
                if (it == e.fit.end())
                    e.fit.emplace_back(*grp, std::max(0.0, w));
                else
                    it->second = std::max(it->second, w);
            }
        }
        if (auto l = sound.melodic_loudness.find(key); l != sound.melodic_loudness.end()) {
            if (l->second < -45.0) continue;                  // barely audible
            e.level = l->second;
        }
        e.bank = b;
        e.program = p;
        e.name = pr.name;
        e.kind = *kind;
        const palette::KindDef* kd = palette::find_kind(e.kind);
        e.art = kd ? kd->art : "synth";
        e.tags = tags_of(pr.name);
        by_kind_[e.kind].push_back(entries_.size());
        entries_.push_back(std::move(e));
    }
}

std::vector<const Entry*> Index::by_kind(const std::string& kind) const {
    std::vector<const Entry*> out;
    if (auto it = by_kind_.find(kind); it != by_kind_.end())
        for (size_t i : it->second) out.push_back(&entries_[i]);
    return out;
}

std::vector<std::pair<std::string, size_t>> Index::kinds() const {
    std::vector<std::pair<std::string, size_t>> out;
    for (const auto& kv : by_kind_) out.emplace_back(kv.first, kv.second.size());
    return out;
}

double Index::score(const Entry& e, const std::string& group, const std::string& mood, const palette::Band& band,
                    const Ledger& ledger, const std::set<std::pair<int, int>>& preferred) const {
    double w = 1.0;
    for (const auto& t : e.tags) w *= lean(GROUP_TAGS_DATA, group, t) * lean(MOOD_TAGS_DATA, mood, t);
    if (e.has_tag("fx")) w *= 0.3;
    if (e.has_tag("odd")) w *= 0.05;
    if (!e.fit.empty()) {
        double f = 0.4;
        for (const auto& kv : e.fit)
            if (kv.first == group) f = kv.second;
        w *= 0.6 + 0.8 * f;
    }
    if (!e.level) w *= UNMEASURED;
    if (preferred.count({e.bank, e.program})) w *= 2.5;      // the user's own layer sounds
    if (ledger) w *= ledger(e.key());
    const std::string key = e.key();
    for (const auto& kb : band)
        if (kb.second == key) return 0.0;                     // never the same preset on two parts
    bool same_kind = false, same_art = false;
    for (const auto& kb : band) {
        if (kb.first == e.kind) same_kind = true;
        const palette::KindDef* kd = palette::find_kind(kb.first);
        if ((kd ? kd->art : std::string()) == e.art) same_art = true;
    }
    if (same_kind) w *= 0.35;
    if (same_art) w *= 0.85;
    return w;
}

Ranked Index::rank(const palette::Weighted& kinds, const std::string& group, const std::string& mood,
                   const palette::Band& band, const Ledger& ledger, const std::set<std::pair<int, int>>& preferred,
                   size_t k) const {
    Ranked out;
    for (const auto& [kind, kw] : kinds)
        for (const Entry* e : by_kind(kind)) {
            const double s = score(*e, group, mood, band, ledger, preferred) * kw;
            if (s > 0) out.emplace_back(s, e);
        }
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        if (a.first != b.first) return a.first > b.first;
        if (a.second->bank != b.second->bank) return a.second->bank < b.second->bank;
        return a.second->program < b.second->program;
    });
    if (out.size() > k) out.resize(k);
    return out;
}

const Entry* Index::choose(const palette::Weighted& kinds, const std::string& group, long long seed,
                           const std::string& salt, const std::string& mood, const palette::Band& band,
                           const Ledger& ledger, const std::set<std::pair<int, int>>& preferred, size_t k) const {
    const Ranked ranked = rank(kinds, group, mood, band, ledger, preferred, k);
    if (ranked.empty()) return nullptr;
    PyRandom rng = salted_rng(seed, salt);
    double tot = 0.0;
    for (const auto& r : ranked) tot += r.first;
    const double r = rng.random() * tot;
    double acc = 0.0;
    for (const auto& [w, e] : ranked) {
        acc += w;
        if (r <= acc) return e;
    }
    return ranked.back().second;
}

std::optional<double> Index::estimated_level(const std::string& kind) const {
    std::vector<double> vs;
    for (const Entry* e : by_kind(kind))
        if (e->level) vs.push_back(*e->level);
    if (vs.size() >= 2) return median(vs);
    std::vector<double> all;
    for (const auto& e : entries_)
        if (e.level) all.push_back(*e.level);
    if (all.empty()) return std::nullopt;
    return median(all);
}

}  // namespace pmg::studio::selector
