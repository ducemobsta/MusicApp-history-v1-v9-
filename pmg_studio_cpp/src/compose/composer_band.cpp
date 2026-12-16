// The composer's band (port of composer.py: kick_hits, compose_bass, compose_comp, compose_arp, compose_synth_arp,
// compose_counter, compose_drums, _hit, _fill, brush_bar, phase_of, phase_starts, colour_on).
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <tuple>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"
#include "composer_lines.h"

namespace pmg::compose {

namespace {
using Pat = std::vector<std::pair<std::string, std::string>>;   // voice -> 16 steps, in the table's order

const JsonValue kNull;

const JsonValue& field(const JsonValue& o, const char* k) { return o.is_object() && o.has(k) ? o[k] : kNull; }

double min_energy(const JsonValue& p) {
    const JsonValue& v = field(p, "min_energy");
    return v.is_number() ? v.as_number() : 0.0;
}

// a list of {"hits": [...], "min_energy", ...} from the genre spec (gs[section][key]), or the fallback
std::vector<JsonValue> spec_list(const JsonValue& gs, const char* section, const char* key, const char* fallback) {
    std::vector<JsonValue> out;
    const JsonValue& v = field(field(gs, section), key);
    if (v.is_array() && !v.as_array().empty())
        for (const auto& x : v.as_array()) out.push_back(x);
    if (out.empty()) out.push_back(JsonValue::parse(fallback));
    return out;
}

Pat pat_of(const JsonValue& od) {
    Pat p;
    if (od.is_object() && od.has("__od")) {
        for (const auto& kv : od_items(od)) p.emplace_back(kv[0].as_string(), kv[1].as_string(""));
    } else if (od.is_object()) {   // a sheet groove (JSON object: voices in sorted order)
        for (const auto& [k, v] : od.as_object()) p.emplace_back(k, v.as_string(""));
    }
    return p;
}

const std::string* pat_get(const Pat& p, const std::string& v) {
    for (const auto& kv : p)
        if (kv.first == v) return &kv.second;
    return nullptr;
}

int vel_of(char c) {
    switch (c) {
        case 'X': return 118;
        case 'x': return 102;
        case 'o': return 80;
        case 'g': return 50;
        default: throw ComposerError(std::string("drum pattern: unknown step mark '") + c + "'");
    }
}

int drum_note(const std::string& voice) {
    const JsonValue* n = od_get(table("DRUM_NOTE"), voice);
    return n ? n->as_int() : 38;
}

bool in_strs(const JsonValue& list, const std::string& s) {
    for (const auto& v : list.as_array())
        if (v.as_string("") == s) return true;
    return false;
}

template <class T>
const T& py_index(const std::vector<T>& v, long long i) {   // Python indexing (negative from the end)
    long long n = static_cast<long long>(v.size());
    if (i < 0) i += n;
    if (i < 0 || i >= n) throw ComposerError("pattern index out of range");
    return v[static_cast<size_t>(i)];
}

long long ceil_ll(double x) { return static_cast<long long>(std::ceil(x)); }
long long floor_ll(double x) { return static_cast<long long>(std::floor(x)); }
}  // namespace

std::optional<std::vector<std::tuple<double, double, char>>> Composer::kick_hits(const Chord& ch) const {
    if (!drum_plan) return std::nullopt;
    std::vector<double> pos;
    for (long long bar0 = floor_ll(ch.start / 4); bar0 < ceil_ll(ch.end / 4 - 1e-9); ++bar0)
        for (double kb : drum_plan->kicks_for(static_cast<int>(bar0))) {
            double b = bar0 * 4.0 + kb;
            if (ch.start - 1e-6 <= b && b < ch.end - 1e-6) pos.push_back(b);
        }
    if (pos.empty() || pos[0] > ch.start + 1e-6) pos.insert(pos.begin(), ch.start);
    std::vector<std::tuple<double, double, char>> out;
    for (size_t k = 0; k < pos.size(); ++k) {
        double nxt = k + 1 < pos.size() ? pos[k + 1] : ch.end;
        out.emplace_back(pos[k], std::max(0.05, nxt - pos[k]), std::fabs(py::mod(pos[k], 4.0)) > 1e-6 ? 'x' : 'X');
    }
    return out;
}

void Composer::compose_bass() {
    const JsonValue& sb = sheet.has("bass") ? sheet["bass"] : kNull;
    if (sb.is_string() && sb.as_string() == "none") return;
    auto [bb, bp] = voice("bass");
    part("bass", bp, std::nullopt, bb);
    std::vector<JsonValue> pats;
    for (auto& p : spec_list(gs, "bass", "patterns", R"({"name":"root","min_energy":0,"hits":[[0,4,0,0]]})")) {
        const JsonValue& h = field(p, "hits");
        if (!(h.is_array() && !h.as_array().empty())) continue;
        if (field(p, "name").as_string("") == "808_slide") continue;
        pats.push_back(p);
    }
    bool trap = drum_style == "trap" || (sb.is_string() && sb.as_string() == "sub_808");
    bool walk = (family == "jazz" && drum_style == "swing") || has_colour("walking_bass");
    bool glide = trap && has_colour("glide_808");
    if (glide) bend["bass"] = "808";
    std::map<std::pair<std::string, int>, const JsonValue*> choice;
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        if (e <= 1) {
            if (family == "orchestral" || family == "ambient") add("bass", c.start, c.end - c.start - 0.05, bass_root(c.root), 52);
            continue;
        }
        int lo = bass_floor();
        std::vector<int> tones;
        for (int t : c.tones) tones.push_back(bass_root(t) + 12 * static_cast<int>(py::floordiv(t, 12)));
        int bottom = std::max(lo - 3, bass_bottom());
        for (auto& t : tones)
            if (t < bottom) t += 12;
        int root = tones[0];
        if (trap && drum_plan) {
            auto kh = kick_hits(c).value_or(std::vector<std::tuple<double, double, char>>{});
            for (size_t k = 0; k < kh.size(); ++k) {
                auto [b, ln, mark] = kh[k];
                (void)mark;
                int p = root;
                long long bar_in = floor_ll(b / 4) - s.start;
                if (glide && e >= 3 && py::mod(bar_in, 4LL) == 3 && k == kh.size() - 1 && k > 0) {
                    p = root + 12;
                } else if (cx >= 0.6 && e >= 4 && k > 0) {
                    auto r = studio::salted_rng(seed, "808oct-" + py::repr_float(b));
                    if (r.random() < 0.12 * cx) p = root + 12 <= 52 ? root + 12 : root - 12;
                }
                add("bass", b, std::min(ln, c.end - b) - 0.05, p,
                    96 + 4 * (e - 3) + (std::fabs(py::mod(b, 4.0)) < 1e-6 ? 6 : 0));
            }
            continue;
        }
        if (trap) {
            const JsonValue& tp = *od_get(table("PATTERNS"), "trap");
            const JsonValue* pe = od_get(tp, static_cast<double>(std::min(e, 5)));
            if (!pe) pe = od_get(tp, 3.0);
            const JsonValue* kp = od_get(*pe, "kick");
            std::string kick = kp ? kp->as_string() : "x...............";
            std::vector<int> hits;
            for (size_t i = 0; i < kick.size(); ++i)
                if (kick[i] != '.') hits.push_back(static_cast<int>(i));
            for (long long bar0 = floor_ll(c.start / 4); bar0 < ceil_ll(c.end / 4); ++bar0) {
                for (size_t k = 0; k < hits.size(); ++k) {
                    int st = hits[k];
                    double b = bar0 * 4 + st / 4.0;
                    if (!(c.start <= b && b < c.end)) continue;
                    double nxt = k + 1 < hits.size() ? hits[k + 1] / 4.0 : 4.0;
                    int p = root;
                    if (glide && e >= 3 && py::mod(bar0 - s.start, 4LL) == 3 && k == hits.size() - 1 && k > 0) p = root + 12;
                    add("bass", b, std::min(nxt - st / 4.0, c.end - b) - 0.05, p, 96 + 4 * (e - 3));
                }
            }
            continue;
        }
        if (walk && e >= 3) {
            int nxt_root = c.end < end_beat ? bass_root(chord_at(c.end + 0.01).root) : root;
            double b = c.start;
            int path[4] = {tones[0], tones[1 % tones.size()], tones[2 % tones.size()], nxt_root + (nxt_root < root ? 1 : -1)};
            int i = 0;
            while (b < c.end - 1e-6) {
                add("bass", b, 0.9, path[i % 4], 86 + (i % 4 == 0 ? 6 : 0));
                b += 1.0;
                ++i;
            }
            continue;
        }
        double en = (e - 1) / 4.0;
        auto key = std::make_pair(s.name, e);
        if (!choice.count(key)) {
            std::vector<const JsonValue*> ok;
            for (const auto& p : pats)
                if (min_energy(p) <= en + 1e-9) ok.push_back(&p);
            if (ok.empty() && !pats.empty()) ok.push_back(&pats[0]);
            if (ok.empty()) throw ComposerError("genre spec: no bass patterns");
            if (e == 2) {
                std::stable_sort(ok.begin(), ok.end(), [](const JsonValue* a, const JsonValue* b) { return min_energy(*a) < min_energy(*b); });
                ok.resize(1);
            }
            auto r = studio::salted_rng(seed, "bass-" + s.name + "-" + std::to_string(e));
            double top = -1e300;
            for (auto* p : ok) top = std::max(top, min_energy(*p));
            std::vector<const JsonValue*> ok2;
            for (auto* p : ok)
                if (min_energy(*p) >= top - 0.2) ok2.push_back(p);
            choice[key] = ok2[static_cast<size_t>(r.randbelow(static_cast<long long>(ok2.size())))];
        }
        const JsonValue& pat = *choice[key];
        for (long long bar0 = floor_ll(c.start / 4); bar0 < ceil_ll(c.end / 4 - 1e-9); ++bar0) {
            std::vector<const JsonValue*> hits;
            for (const auto& h : pat["hits"].as_array()) {
                double hb = h[0].as_number();
                if (c.start - 1e-6 <= bar0 * 4 + hb && bar0 * 4 + hb < c.end - 1e-6) hits.push_back(&h);
            }
            bool phrase_end = py::mod(bar0 - s.start, 4LL) == 3 && e >= 3 && c.end < end_beat - 1e-6;
            for (size_t k = 0; k < hits.size(); ++k) {
                const JsonValue& h = *hits[k];
                double hb = h[0].as_number(), hl = h[1].as_number();
                long long idx = static_cast<long long>(std::trunc(h[2].as_number()));
                int octv = static_cast<int>(std::trunc(h[3].as_number()));
                double b = bar0 * 4 + hb;
                int p = py_index(tones, std::min(idx, static_cast<long long>(tones.size()) - 1)) + 12 * octv;
                while (p > 55) p -= 12;
                if (phrase_end && k == hits.size() - 1 && k > 0 && std::fabs(b + hl - c.end) < 1e-6) {
                    const Chord& nx = chord_at(c.end + 0.01);
                    int target = bass_root(nx.root);
                    std::vector<int> steps = {target - 2, target - 1, target + 1, target + 2}, inkey;
                    for (int q : steps) {
                        bool in_scale = std::find(c.cscale.begin(), c.cscale.end(), py::mod(q - tonic, 12)) != c.cscale.end();
                        if (in_scale || c.pcs.count(py::mod(q, 12))) inkey.push_back(q);
                    }
                    const auto& from = inkey.empty() ? steps : inkey;
                    int best = from[0];
                    for (int q : from)
                        if (std::abs(q - p) < std::abs(best - p)) best = q;
                    p = best;
                    hl = std::min(hl, 1.0);
                }
                add("bass", b, std::min(hl, c.end - b) * 0.95, p, 84 + 5 * (e - 2) + (hb == 0 ? 6 : 0));
            }
        }
    }
}

void Composer::compose_comp() {
    const std::string& fam = family;
    if (fam == "ambient") return;
    auto rhythms = spec_list(gs, "comp", "rhythms", R"({"name":"held","min_energy":0,"hits":[[0,4]]})");
    bool power = fam == "rock";
    auto [cb, cp] = voice("comp");
    part("comp", cp, std::nullopt, cb);
    std::vector<int> prev;
    bool have_prev = false;
    std::map<std::pair<std::string, int>, const JsonValue*> choice;
    auto cstyle = voicing_style("comp");
    bool keys = keys_comp();
    bool held_keys = false;
    if (const JsonValue* gsnd = od_get(table("GENRE_SOUND"), genre))
        if (const JsonValue* c = od_get(*gsnd, "comp")) held_keys = c->is_number() && c->as_number() == 0;
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        int enter = (fam == "jazz" || fam == "urban" || fam == "world" || fam == "pop") ? 2 : 3;
        if (e < enter) {
            have_prev = false;
            continue;
        }
        auto key = std::make_pair(s.name, e);
        if (!choice.count(key)) {
            double en = (e - 1) / 4.0;
            std::vector<const JsonValue*> ok;
            for (const auto& r : rhythms)
                if (min_energy(r) <= en + 1e-9) ok.push_back(&r);
            if (ok.empty()) ok.push_back(&rhythms[0]);
            auto r = studio::salted_rng(seed, "comp-" + s.name + "-" + std::to_string(e));
            double top = -1e300;
            for (auto* x : ok) top = std::max(top, min_energy(*x));
            std::vector<const JsonValue*> ok2;
            for (auto* x : ok)
                if (min_energy(*x) >= top - 0.25) ok2.push_back(x);
            choice[key] = ok2[static_cast<size_t>(r.randbelow(static_cast<long long>(ok2.size())))];
        }
        std::vector<std::pair<double, double>> hits;
        for (const auto& h : (*choice[key])["hits"].as_array()) hits.emplace_back(h[0].as_number(), h[1].as_number());
        if (fam == "orchestral") {
            hits.clear();
            if (e >= 4) for (int i = 0; i < 8; ++i) hits.emplace_back(i * 0.5, 0.4);
            else for (int i = 0; i < 4; ++i) hits.emplace_back(i * 1.0, 0.8);
        } else if (fam == "electronic") {
            hits.clear();
            if (e < 5) for (int i = 0; i < 4; ++i) hits.emplace_back(0.5 + i, 0.3);
            else for (int i = 0; i < 8; ++i) hits.emplace_back(i * 0.5 + 0.5 * (i % 2), 0.25);
        } else if (power) {
            hits.clear();
            for (int i = 0; i < 8; ++i) hits.emplace_back(i * 0.5, 0.45);
        } else if (held_keys) {
            hits = {{0.0, 4.0}};
        }
        std::vector<int> v;
        if (power) {
            int root = 40 + py::mod(tonic + c.root - 40, 12);
            v = {root, root + 7, root + 12};
        } else if (fam == "orchestral") {
            int root = 48 + py::mod(tonic + c.root - 48, 12);
            v = e < 4 ? std::vector<int>{root, root + 7} : std::vector<int>{root, root + 7, root + 12};
        } else if (cstyle) {
            v = styled_voicing(c, *cstyle, 53, 76, have_prev ? &prev : nullptr, e);
            prev = v;
            have_prev = true;
        } else {
            v = voicing(c, 53, 76, have_prev ? &prev : nullptr, sevenths ? 4 : 3);
            prev = v;
            have_prev = true;
        }
        if (keys && !v.empty()) {
            int mn = *std::min_element(v.begin(), v.end());
            if (mn < 60) {
                int up = 12 * static_cast<int>(py::floordiv(60 - mn + 11, 12));
                for (auto& p : v) p += up;
            }
        }
        for (long long bar0 = floor_ll(c.start / 4); bar0 < ceil_ll(c.end / 4 - 1e-9); ++bar0) {
            for (auto [hb, hl] : hits) {
                double b = bar0 * 4 + hb;
                if (!(c.start - 1e-6 <= b && b < c.end - 1e-6)) continue;
                int vel = 62 + 6 * e + (py::mod(hb, 1.0) == 0 ? 8 : 0) + (hb == 0 ? 6 : 0);
                for (int p : v) add("comp", b, std::min(hl, c.end - b) * 0.9, p, vel);
            }
        }
    }
}

void Composer::compose_arp() {
    if (has_colour("arp_synth")) return compose_synth_arp();
    if (has_colour("layered_guitars")) return;
    static const std::set<std::string> FAMS = {"electronic", "orchestral", "ambient", "urban", "pop", "world"};
    if (!FAMS.count(family)) return;
    auto shapes = spec_list(gs, "arp", "shapes", R"({"order":[0,1,2,3]})");
    double step = bpm <= 112 ? 0.25 : 0.5;
    if (family == "ambient") step = bpm >= 70 ? 1.0 : 0.5;
    auto [ab, ap] = pal ? voice("arp") : std::make_pair(0, program("arp"));
    part("arp", ap, std::nullopt, ab);
    int lift = 0;
    if (pal) {
        auto it = picks.find("arp");
        if (it != picks.end() && it->second && it->second->lo > 62) lift = 12;
    }
    std::map<std::string, std::vector<long long>> shape_of;
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        int need = family == "ambient" ? 2 : 3;
        if (e < need || (family == "urban" && e < 4)) continue;
        if (!shape_of.count(s.name)) {
            auto r = studio::salted_rng(seed, "arp-" + s.name);
            const JsonValue& sh = shapes[static_cast<size_t>(r.randbelow(static_cast<long long>(shapes.size())))];
            std::vector<long long> order;
            for (const auto& x : field(sh, "order").as_array()) order.push_back(static_cast<long long>(x.as_number()));
            if (order.empty()) throw ComposerError("genre spec: an arp shape has no order");
            shape_of[s.name] = order;
        }
        std::vector<long long> order = shape_of[s.name];
        bool second_half = s.bars >= 8 && (c.start / 4 - s.start) >= s.bars / 2.0;
        if (second_half) std::reverse(order.begin(), order.end());
        std::vector<int> pcs;
        for (size_t i = 0; i < std::min<size_t>(3, c.tones.size()); ++i) pcs.push_back(py::mod(tonic + c.tones[i], 12));
        int base = 60 + lift + py::mod(pcs[0] - 60, 12);
        std::vector<int> tones;
        for (int pc : pcs) tones.push_back(base + py::mod(pc - base, 12));
        tones.push_back(base + 12);
        double b = c.start;
        long long i = 0;
        while (b < c.end - 1e-6) {
            long long o = order[static_cast<size_t>(i % static_cast<long long>(order.size()))];
            int p = tones[static_cast<size_t>(py::mod(o, static_cast<long long>(tones.size())))];
            int v = 56 + 6 * e + (std::fabs(py::mod(b, 1.0)) < 1e-6 ? 10 : 0);
            add("arp", b, step * 0.8, p, v);
            b += step;
            ++i;
        }
    }
}

void Composer::compose_synth_arp() {
    auto cv = colour_voice("arp_synth", 81);
    Part& pt = part("arp", cv->second, std::nullopt, cv->first);
    double step = bpm <= 100 ? 0.25 : 0.5;
    long long i = 0;
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        if (!colour_on("arp_synth", s, e)) continue;
        std::vector<int> pcs;
        for (size_t k = 0; k < std::min<size_t>(3, c.tones.size()); ++k) pcs.push_back(py::mod(tonic + c.tones[k], 12));
        int base = 60 + py::mod(pcs[0] - 60, 12);
        std::set<int> lad;
        for (int pc : pcs)
            for (int o : {0, 1}) lad.insert(base + py::mod(pc - base, 12) + 12 * o);
        std::vector<int> ladder(lad.begin(), lad.end());
        std::vector<int> pend = ladder;
        for (long long k = static_cast<long long>(ladder.size()) - 2; k >= 1; --k) pend.push_back(ladder[static_cast<size_t>(k)]);
        double st = step * (e <= 1 ? 2 : 1);
        double b = c.start;
        while (b < c.end - 1e-6) {
            if (i % 7 != 5) {
                double swell = std::sin(2 * M_PI * py::mod(b, 3.0) / 3.0);
                add("arp", b, st * 0.8, pend[static_cast<size_t>(i % static_cast<long long>(pend.size()))],
                    static_cast<int>(58 + 4 * e + 22 * swell));
            }
            b += st;
            ++i;
        }
    }
    long long span = static_cast<long long>(end_beat * studio::TPB);
    Part& p2 = parts.at("arp");
    (void)pt;
    for (long long t = 0; t < span; t += studio::TPB / 2)
        p2.cc.push_back({t, 10, static_cast<int>(64 + 34 * std::sin(2 * M_PI * t / (8.0 * studio::TPB)))});
}

void Composer::compose_counter() {
    auto [cb, prog] = pal ? voice("counter") : std::make_pair(0, program("counter"));
    int clo = 0;
    if (pal) {
        auto it = picks.find("counter");
        if (it != picks.end() && it->second) clo = it->second->lo;
    }
    std::optional<int> prev;
    bool made = false;
    for (const auto& c : chords) {
        const Section& s = section_at(c.start);
        int e = energy_at(c.start);
        bool answer = s.melody == "answer";
        if (e < (s.occ >= 1 ? 3 : 4) && !answer) {
            prev.reset();
            continue;
        }
        if (!made) {
            part("counter", prog, std::nullopt, cb);
            made = true;
        }
        if (answer) continue;
        std::vector<int> guide = {c.tones[1], c.tones.size() > 3 ? c.tones[3] : c.tones[2]};
        std::vector<int> cands;
        for (int t : guide) cands.push_back(55 + py::mod(tonic + t - 55, 12));
        size_t n0 = cands.size();
        for (size_t k = 0; k < n0; ++k)
            if (cands[k] + 12 <= 74) cands.push_back(cands[k] + 12);
        int ref = prev ? *prev : 64;
        int p = cands[0];
        for (int q : cands)
            if (std::abs(q - ref) < std::abs(p - ref)) p = q;
        prev = p;
        while (p < clo) p += 12;
        add("counter", c.start, c.end - c.start - 0.05, p, 60 + 5 * e);
    }
    const auto& M = motif_notes;
    int L = motif_bars;
    for (const auto& s : sections) {
        if (s.melody != "answer") continue;
        double span = 4.0 * L;
        std::vector<MNote> line;
        // ans = _to_target(_shift(_invert(M), -3), 0, span): built once per unit like the original
        for (long long u0 = 0; u0 < s.bars * 4; u0 += static_cast<long long>(2 * span)) {
            std::vector<MNote> inv;
            int piv = 0;
            for (const auto& n : M)
                if (n.g) {
                    piv = *n.g;
                    break;
                }
            for (const auto& n : M) inv.push_back({n.t, n.d, n.g ? std::optional<int>(2 * piv - *n.g - 3) : std::nullopt});
            auto ans = lines::to_target(inv, 0, span);
            for (const auto& n : ans)
                if (u0 + span + n.t < s.bars * 4) line.push_back({u0 + span + n.t, n.d, n.g});
        }
        std::optional<int> none;
        auto notes = realize(line, s.start * 4.0, std::max(52, clo), std::max(76, clo + 24),
                             anchor - 12 + (clo > 60 ? 12 : 0), none);
        for (const auto& n : notes) add("counter", n.b, n.d * 0.94, n.p, 66 + 4 * s.energy);
    }
}

void Composer::compose_drums() {
    const std::string& style = drum_style;
    const JsonValue& patterns = table("PATTERNS");
    if (style == "none" || !od_get(patterns, style)) return;
    std::optional<std::pair<int, std::string>> kit;   // (no SoundBank: no specialised kit)
    if (contract.count("kit")) kit = std::make_pair(contract.at("kit")["program"].as_int(), contract.at("kit")["name"].as_string(""));
    if (forced_kit) kit = std::make_pair(*forced_kit, std::string("your kit"));
    if (kit) kit_name = kit->second;
    else kit_name.reset();
    int kprog = 0;
    if (kit) kprog = kit->first;
    else if (const JsonValue* k = od_get(table("KIT"), style)) kprog = k->as_int();
    part("drums", kprog, 9);
    parts.at("drums").kit = true;
    if (drum_plan) {
        for (const auto& n : drum_plan->notes()) add("drums", n.beat, n.dur, n.note, n.vel);
        return;
    }
    std::vector<std::pair<int, Pat>> pats;
    if (!drum_groove.empty()) {
        for (const auto& [k, v] : drum_groove) pats.emplace_back(k, pat_of(v));
    } else {
        for (const auto& kv : od_items(*od_get(patterns, style))) pats.emplace_back(kv[0].as_int(), pat_of(kv[1]));
    }
    bool perc = modern && !(style == "light" || style == "swing" || style == "orchestral" || style == "metal");
    bool brush = has_colour("brushes") && colour_part("brush", "brush") != nullptr;
    bool afro = has_colour("afro_percussion");
    const auto& roll_styles = studio::techniques::ROLL_STYLES;
    bool roll_style = std::find(roll_styles.begin(), roll_styles.end(), style) != roll_styles.end();
    const JsonValue& open_hat = table("OPEN_HAT_STYLES");
    for (size_t si = 0; si < sections.size(); ++si) {
        const Section& s = sections[si];
        const Section* nxt = si + 1 < sections.size() ? &sections[si + 1] : (loop ? &sections[0] : nullptr);
        int prev_e = si ? sections[si - 1].energy : (loop ? sections.back().energy : 0);
        for (int bb = 0; bb < s.bars; ++bb) {
            int bar = s.start + bb;
            int e = energy_at(bar * 4.0);
            if (e <= 1) continue;
            const Pat* found = nullptr;
            for (const auto& [k, p] : pats)
                if (k == e) found = &p;
            Pat pat;
            if (found && !found->empty()) {
                pat = *found;
            } else {
                std::optional<int> best;
                for (const auto& [k, p] : pats)
                    if (k <= e && (!best || k > *best)) best = k;
                if (!best) continue;
                for (const auto& [k, p] : pats)
                    if (k == *best) pat = p;   // (a dict keeps one value per key: the last)
            }
            if (pat.empty()) continue;
            if (s.occ >= 1 && e >= 4 && pat_get(pat, "ch") &&
                (style == "rock" || style == "boom_bap" || style == "halftime" || style == "breakbeat")) {
                std::string steps = *pat_get(pat, "ch");
                pat.erase(std::find_if(pat.begin(), pat.end(), [](const auto& kv) { return kv.first == "ch"; }));
                bool had = false;
                for (auto& kv : pat)
                    if (kv.first == "ride") {
                        kv.second = steps;
                        had = true;
                    }
                if (!had) pat.emplace_back("ride", steps);
            }
            Pat kit_pat = pat;
            if (brush && e < 5) {
                Pat q;
                for (auto& kv : pat)
                    if (kv.first != "snare" && kv.first != "clap" && kv.first != "rim") q.push_back(kv);
                pat = q;
            }
            bool last = bb == s.bars - 1;
            bool phrase_end = (bb + 1) % (e >= 5 ? 4 : 8) == 0;
            std::optional<int> fl;
            if (e >= 3 && (last || phrase_end)) {
                bool big = last && nxt && nxt->energy > e;
                fl = (big || s.name == "build") ? 8 : 12;
            }
            if (s.name == "build" && last) fl = 0;
            if (brush) {
                brush_bar(bar, kit_pat, e, fl);
            } else if (feel && feel->def().ghosts != 0.0 && e >= 3) {
                std::set<int> back;
                for (const char* v : {"snare", "clap"})
                    if (const std::string* st = pat_get(pat, v))
                        for (size_t k = 0; k < st->size(); ++k)
                            if ((*st)[k] != '.') back.insert(static_cast<int>(k));
                auto gr = studio::salted_rng(seed, "ghost-" + std::to_string(bar));
                for (int st : {3, 6, 7, 10, 14, 15}) {
                    if (back.count(st) || (fl && st >= *fl) || (back.count(st + 1) && st % 2 == 0)) continue;
                    if (gr.random() < feel->def().ghosts)
                        hit("snare", bar * 4 + st / 4.0, 26 + static_cast<int>(gr.randrange(14)), bar);
                }
            }
            std::optional<std::vector<studio::techniques::RollHit>> roll;
            if (roll_style && !fl && bb % 2 == 1 && pat_get(pat, "ch")) {
                auto tr = studio::salted_rng(seed, "roll-" + std::to_string(bar));
                if (tr.random() < studio::techniques::roll_chance(e)) roll = studio::techniques::hat_roll(tr, e);
            }
            for (const auto& [voice_, steps] : pat) {
                bool kickish = voice_ == "kick" || voice_ == "bd";
                for (size_t k = 0; k < steps.size(); ++k) {
                    int st = static_cast<int>(k);
                    char ch_ = steps[k];
                    if (ch_ == '.' || (fl && st >= *fl && !kickish)) continue;
                    if (fl && st >= *fl && kickish && st != *fl) continue;
                    if (roll && voice_ == "ch" && st >= 12) continue;
                    hit(voice_, bar * 4 + st / 4.0, vel_of(ch_) + 3 * (e - 3), bar);
                }
            }
            if (roll)
                for (const auto& r : *roll) hit("ch", bar * 4 + 3 + r.offset, r.vel, bar);
            if (roll_style && !fl && e >= 4 && studio::salted_rng(seed, "snap-" + std::to_string(bar)).random() < 0.3) {
                auto sr = studio::salted_rng(seed, "snapv-" + std::to_string(bar));
                for (const auto& h : studio::techniques::snap(sr)) hit(h.voice, bar * 4 + h.offset, h.vel, bar);
            }
            if (perc && e >= 3 && !pat_get(pat, "shaker")) {
                int stop = fl ? *fl : 16;
                for (int st = 0; st < stop; st += (e >= 4 ? 1 : 2))
                    hit("shaker", bar * 4 + st / 4.0, (st % 4 == 2 ? 58 : st % 2 ? 44 : 36) + 2 * e, bar);
            }
            if (perc && (e >= 4 || s.occ >= 1) && e >= 3 && !fl)
                for (int st : {4, 12}) hit("tamb", bar * 4 + st / 4.0, 70 + 3 * e, bar);
            if (afro && colour_on("afro_percussion", s, e)) {
                const JsonValue& ap = table("AFRO_PERC");
                std::optional<double> best;
                for (const auto& kv : od_items(ap))
                    if (kv[0].as_number() <= e && (!best || kv[0].as_number() > *best)) best = kv[0].as_number();
                if (!best) throw ComposerError("AFRO_PERC: no pattern for this energy");
                for (const auto& [voice_, steps] : pat_of(*od_get(ap, *best))) {
                    if (style == "afro_latin" && voice_.rfind("conga", 0) == 0) continue;
                    for (size_t k = 0; k < steps.size(); ++k)
                        if (steps[k] != '.' && (!fl || static_cast<int>(k) < *fl))
                            hit(voice_, bar * 4 + k / 4.0, vel_of(steps[k]) - 16 + 2 * (e - 3), bar);
                }
            }
            if (style == "trap" && !fl && e >= 4 && bb % 2 == 1)
                for (int k = 0; k < 4; ++k) add("drums", bar * 4 + 3.5 + k * 0.125, 0.1, drum_note("ch"), 62 + 10 * k);
            if (!fl && e >= 3 && bb % 4 == 3 && !(style == "light" || style == "swing" || style == "orchestral"))
                hit(pat_get(pat, "oh") ? "kick" : "oh", bar * 4 + 3.5, 84, bar);
            if (bb == 0 && e >= 3 && (prev_e < e || si == 0 || e >= 4) && style != "light")
                hit(style != "swing" ? "crash" : "ride", bar * 4.0, 108, bar);
            else if (e >= 5 && bb % 4 == 0 && style != "light" && style != "swing")
                hit("crash", bar * 4.0, 100, bar);
            else if (e >= 4 && bb % 4 == 0 && !(style == "light" || style == "swing" || style == "orchestral"))
                hit("crash", bar * 4.0, 96, bar);
            if (!fl && e >= 3 && bb % 2 == 1 && bb % 4 != 3 && pat_get(pat, "ch") && !pat_get(pat, "oh") &&
                in_strs(open_hat, style))
                hit("oh", bar * 4 + 3.5, 78 + 2 * e, bar);
            if (fl) fill(bar, *fl, e, style);
        }
    }
}

void Composer::hit(const std::string& voice_, double beat, int vel, int /*bar*/) {
    int note;
    if (voice_ == "timp") note = 41 + py::mod(tonic + chord_at(beat).root - 5, 12);
    else if (voice_ == "crash" && drum_style == "orchestral") note = 57;
    else note = drum_note(voice_);
    add("drums", beat, 0.25, note, vel);
}

void Composer::fill(int bar, int start_step, int e, const std::string& style) {
    (void)e;
    double b0 = bar * 4.0;
    std::vector<int> steps;
    for (int st = start_step; st < 16; ++st) steps.push_back(st);
    int n = static_cast<int>(steps.size());
    if (style == "orchestral") {
        for (int i = 0; i < n; ++i)
            for (double half : {0.0, 0.125})
                hit("timp", b0 + steps[static_cast<size_t>(i)] / 4.0 + half, 60 + static_cast<int>(50.0 * i / std::max(1, n)), bar);
        return;
    }
    if (style == "trap") {
        for (int i = 0; i < n; ++i) {
            int st = steps[static_cast<size_t>(i)];
            for (int k = 0; k < (st >= 12 ? 2 : 1); ++k)
                add("drums", b0 + st / 4.0 + k * 0.125, 0.1, 42, 60 + static_cast<int>(40.0 * i / std::max(1, n)));
        }
        if (start_step <= 12) hit("clap", b0 + 3.0, 104, bar);
        return;
    }
    if (style == "light" || style == "swing") {
        if (style == "swing") {
            hit("snare", b0 + 3.0, 84, bar);
            hit("snare", b0 + 3.5 + 0.17, 92, bar);
            hit("kick", b0 + 3.5 + 0.17, 80, bar);
        }
        return;
    }
    if (start_step == 0) {
        for (int i = 0; i < 16; ++i) {
            if (i < 8 && i % 2) continue;
            hit("snare", b0 + i / 4.0, 56 + 3 * i, bar);
        }
        return;
    }
    static const char* const TOMS[8] = {"snare", "snare", "tom_h", "tom_h", "tom_m", "tom_m", "tom_l", "tom_f"};
    for (int i = 0; i < n; ++i) {
        const char* v = n > 4 ? TOMS[static_cast<size_t>(i * 8 / n)] : "snare";
        hit(v, b0 + steps[static_cast<size_t>(i)] / 4.0, 78 + static_cast<int>(36.0 * i / std::max(1, n)), bar);
    }
    hit("kick", b0 + start_step / 4.0, 100, bar);
}

void Composer::brush_bar(int bar, const std::vector<std::pair<std::string, std::string>>& pat, int e, std::optional<int> fl) {
    if (e <= 1) return;
    std::set<int> ss;
    for (const char* v : {"snare", "clap", "rim"})
        if (const std::string* st = pat_get(pat, v))
            for (size_t k = 0; k < st->size(); ++k)
                if ((*st)[k] == 'X' || (*st)[k] == 'x') ss.insert(static_cast<int>(k));
    std::vector<int> steps(ss.begin(), ss.end());
    if (steps.empty()) steps = (drum_style == "trap" || drum_style == "halftime") ? std::vector<int>{8} : std::vector<int>{4, 12};
    const JsonValue& BR = table("BRUSH");
    int tap = od_get(BR, "tap")->as_int(), slap = od_get(BR, "slap")->as_int(), swirl = od_get(BR, "swirl")->as_int();
    double b0 = bar * 4.0;
    for (double half : {0.0, 2.0}) add("brush", b0 + half, 1.9, swirl, 40 + 5 * e);
    for (int st : steps)
        if (!fl || st < *fl) {
            add("brush", b0 + st / 4.0, 0.5, slap, 112 + 3 * e);
            add("brush", b0 + st / 4.0, 0.5, tap, 104 + 3 * e);
        }
    if (e >= 3)
        for (int st : {3, 6, 11, 14})
            if (!ss.count(st) && std::find(steps.begin(), steps.end(), st) == steps.end() && (!fl || st < *fl))
                add("brush", b0 + st / 4.0, 0.25, tap, 34 + 4 * e);
    if (fl) {
        int n = 16 - *fl;
        int i = 0;
        for (int st = *fl; st < 16; ++st, ++i)
            add("brush", b0 + st / 4.0, 0.25, tap, 44 + static_cast<int>(46.0 * i / std::max(1, n)));
    }
}

int Composer::phase_of(const Section& s) const {
    double mid = s.start + s.bars / 2.0;
    return 1 + std::min(2, static_cast<int>(3 * mid / std::max(1, total_bars)));
}

std::vector<std::pair<double, int>> Composer::phase_starts() const {
    std::vector<std::pair<double, int>> out;
    std::optional<int> prev;
    for (size_t i = 0; i < sections.size(); ++i) {
        int ph = phase_of(sections[i]);
        if (prev && ph != *prev) out.emplace_back(sections[i].start * 4.0, static_cast<int>(i));
        prev = ph;
    }
    return out;
}

bool Composer::colour_on(const std::string& colour, const Section& s, int e) const {
    std::optional<int> ph;
    if (has_colour("three_phase")) ph = phase_of(s);
    if (colour == "arp_synth") {
        if (ph) return *ph == 1 && e >= 1;
        return e >= 2 && !(has_colour("glockenspiel") && e >= 4);
    }
    if (colour == "glockenspiel") {
        if (ph) return *ph >= 2 && e >= 2;
        return e >= (has_colour("arp_synth") ? 4 : 3);
    }
    if (colour == "reggae_skank") return e >= 3 && (!ph || *ph >= 2);
    if (colour == "afro_percussion") return e >= 2 && (!ph || *ph >= 2);
    if (colour == "layered_guitars") return e >= 3 && (s.name == "chorus" || s.name == "drop" || e >= 4) && (!ph || *ph >= 2);
    if (colour == "muted_brass") return e >= 2;
    if (colour == "harmonies") {
        if (s.melody == "sparse" || s.melody == "none") return false;
        if (ph) return *ph == 3 && e >= 3;
        const Section* big = nullptr;
        for (const auto& x : sections)
            if (x.name == "chorus" || x.name == "drop") big = &x;
        return big && &s == big;
    }
    return true;
}

}  // namespace pmg::compose

namespace pmg::compose {

void Composer::compose_sub() {
    if (drum_style == "trap") return;
    const JsonValue& sb = sheet.has("bass") ? sheet["bass"] : JsonValue();
    if (has_colour("glide_808") && sb.is_string() && sb.as_string() == "sub_808") return;
    bool acoustic = family == "jazz" || genre.rfind("lo_fi", 0) == 0;
    int need = acoustic ? 3 : 2;
    if (production.has("low_end") && production["low_end"].is_string() && production["low_end"].as_string() == "heavy") need = 1;
    int quiet = acoustic ? -14 : 0;
    bool made = false;
    for (const auto& c : chords) {
        int e = energy_at(c.start);
        if (e < need) continue;
        if (!made) {
            part("sub", table("Composer.SUB_PROGRAM").as_int(), std::nullopt, 0);   // (no SoundBank: the GM sine)
            made = true;
        }
        int root = 24 + py::mod(tonic + c.root - 24, 12);
        double b = c.start;
        while (b < c.end - 1e-6) {
            double d = std::min(4.0 - py::mod(b, 4.0), c.end - b);
            add("sub", b, d - 0.03, root, 80 + 5 * e + quiet);
            b += d;
        }
    }
}

std::vector<std::pair<double, int>> Composer::boundaries_up() const {
    std::vector<std::pair<double, int>> out;
    for (size_t i = 1; i < sections.size(); ++i) {
        const Section& b = sections[i];
        if (b.energy >= 3 && (b.energy > energy_at(b.start * 4.0 - 0.5) || b.name == "chorus" || b.name == "drop") &&
            b.name != "outro")
            out.emplace_back(b.start * 4.0, static_cast<int>(i));
    }
    return out;
}

void Composer::compose_fx() {
    if (family == "jazz" || genre.rfind("lo_fi", 0) == 0 || genre == "soul" || genre == "classic_soul" ||
        genre == "neo_soul_rb" || genre == "gospel")
        return;
    auto ups = boundaries_up();
    if (has_colour("three_phase")) {
        std::set<double> have;
        for (auto& u : ups) have.insert(u.first);
        for (auto& ps : phase_starts())
            if (!have.count(ps.first)) ups.push_back(ps);
        std::stable_sort(ups.begin(), ups.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    }
    if (ups.empty()) return;
    double sec_per_beat = 60.0 / bpm;
    part("riser", 122, std::nullopt, 0);   // (no SoundBank: no library FX)
    part("revcym", 119);
    part("impact", 116, std::nullopt, 0);
    const int riser_note = 72;
    Part& riser = parts.at("riser");
    riser.cc = {{0, 101, 0}, {0, 100, 0}, {0, 6, 12}, {0, 38, 0}};
    riser.pb = {{0, 0}};
    const long long TPB = studio::TPB;
    for (auto [beat, ni] : ups) {
        bool big = sections[static_cast<size_t>(ni)].energy >= 4;
        double length = big ? 8.0 : 4.0;
        double start = std::max(0.0, beat - length);
        if ((big && family != "orchestral") || family == "electronic") {
            add("riser", start, beat - start - 0.05, riser_note, 100);
            const int steps = 16;
            for (int k = 0; k <= steps; ++k) {
                double t = start + (beat - start) * k / steps;
                long long tick = static_cast<long long>(py::round0(t * TPB));
                parts.at("riser").cc.push_back({tick, 11, static_cast<int>(20 + 107 * std::pow(static_cast<double>(k) / steps, 1.5))});
                parts.at("riser").pb.push_back({tick, static_cast<int>(8191.0 * k / steps)});
            }
            parts.at("riser").pb.push_back({static_cast<long long>(py::round0(beat * TPB)), 0});
        }
        double lead = 1.2 / sec_per_beat;
        add("revcym", std::max(0.0, beat - lead), std::min(lead, beat) - 0.02, 60, big ? 96 : 80);
        if (big) add("impact", beat, 2.0, 36, 112);
    }
}

}  // namespace pmg::compose
