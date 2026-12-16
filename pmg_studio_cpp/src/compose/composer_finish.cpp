// The composer's performance pass and endings (port of composer.py: instrument_of, perform, _vary_bar,
// vary_repeats, ep_floor, choke_backbeat, make_playable, plan_stops, apply_stops, modulate_final_chorus, finish,
// channels.reclaim).
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>
#include <tuple>

#include "pmg/compose/composer.h"
#include "pmg/perform/guitar.h"
#include "pmg/pymath.h"

namespace pmg::compose {

namespace {
namespace ID = perform::idioms;

const std::set<std::string> LINE_ROLES = {"lead", "counter", "double", "harmony", "solo", "solo2", "duel_l", "duel_r"};
const std::set<std::string> CHORD_ROLES = {"comp", "gtr_l", "gtr_r", "skank", "strings_chop", "chops", "horns"};
const std::set<std::string> PAD_ROLES = {"pad", "pad2"};
const std::set<std::string> ARP_ROLES = {"arp", "glock", "bells", "strings_riff"};
const std::set<std::string> NOT_PLAYED = {"drums", "brush", "riser", "revcym", "impact", "ambience", "rain", "hits"};
const std::vector<std::string> VARY_ROLES = {"arp", "counter", "comp", "double", "keys2", "guitar_tx", "pluck",
                                             "brass_stabs", "organ", "strings_hi", "bell", "perc_mel", "woodwind"};
const std::set<std::string> RESYNC_ROLES = {"counter", "brass_stabs", "guitar_tx", "organ", "pluck", "strings_hi",
                                            "keys2", "bell", "arp"};
const std::set<std::string> EP_KINDS = {"rhodes", "wurlitzer", "dx_ep"};

bool in_set(const JsonValue& list, const std::string& s) {
    for (const auto& v : list.as_array())
        if (v.as_string("") == s) return true;
    return false;
}

JsonValue report_changed(const ID::Report& rep) {
    JsonValue::Object o;
    for (const auto& [k, v] : rep)
        if (v) o[k] = JsonValue(v);
    return JsonValue(std::move(o));
}

// players.loudness_trim: the CC7 factor by which the new playing is louder than the old while it plays
double loudness_trim(const std::vector<Note>& before, const std::vector<Note>& after, bool decays) {
    auto level = [&](const std::vector<Note>& notes) {
        std::vector<std::pair<double, double>> spans;
        double energy = 0.0;
        for (const auto& n : notes) {
            double d = decays ? std::min(n.dur, 1.0) : n.dur;
            spans.emplace_back(n.beat, n.beat + d);
            energy += std::pow(n.vel / 127.0, 4) * d;
        }
        std::sort(spans.begin(), spans.end());
        double sounding = 0.0, end = -1e9;
        for (auto [a, z] : spans) {
            if (z <= end) continue;
            sounding += z - std::max(a, end);
            end = z;
        }
        return sounding > 0 ? energy / sounding : 0.0;
    };
    double e0 = level(before), e1 = level(after);
    if (e0 <= 0 || e1 <= 0) return 1.0;
    return std::min(1.26, std::max(0.79, std::pow(e1 / e0, 0.25)));
}

std::vector<Note> sanitize(const std::vector<Note>& notes, double end_beat) {
    std::vector<Note> out;
    for (const auto& n : notes)
        if (0.0 <= n.beat && n.beat < end_beat - 1e-6) out.push_back(n);
    return out;
}

// what the guitarist reads of the composer: the chords (as perform::Chord), the key, the family, the end
class ChordView : public perform::ChordSource {
public:
    explicit ChordView(const Composer& c) : c_(c) {
        for (const auto& ch : c.chords) {
            perform::Chord p;
            p.degree = ch.degree;
            p.root = ch.root;
            p.tones = ch.tones;
            p.pcs = ch.pcs;
            p.cscale = ch.cscale;
            p.start = ch.start;
            p.end = ch.end;
            chords_.push_back(std::move(p));
        }
    }
    const perform::Chord& chord_at(double beat) const override {
        const auto& ch = c_.chord_at(beat);
        return chords_[static_cast<size_t>(&ch - c_.chords.data())];
    }
    int tonic() const override { return c_.tonic; }
    std::string family() const override { return c_.family; }
    std::optional<double> end_beat() const override { return c_.end_beat; }

private:
    const Composer& c_;
    std::vector<perform::Chord> chords_;
};

JsonValue& fingering_of(JsonValue& fing, const std::string& role, const std::string& instrument) {
    auto& o = fing.as_object_mut();
    if (!o.count(role)) {
        JsonValue::Object x;
        x["instrument"] = JsonValue(instrument);
        o[role] = JsonValue(std::move(x));
    }
    return o[role];
}

std::vector<long long> rhythm(const std::vector<Note>& ns) {
    std::set<long long> s;
    for (const auto& n : ns) s.insert(static_cast<long long>(py::round0(py::mod(n.beat, 4.0) * 8)));
    return std::vector<long long>(s.begin(), s.end());
}

std::vector<std::vector<Note>> groups_of(const std::vector<Note>& ns) {
    std::vector<std::vector<Note>> g;
    for (const auto& n : ns) {
        if (!g.empty() && n.beat - g.back().back().beat < 0.12) g.back().push_back(n);
        else g.push_back({n});
    }
    return g;
}
}  // namespace

std::pair<const ID::Profile*, std::optional<std::pair<int, int>>> Composer::instrument_of(const std::string& role) const {
    auto pit = parts.find(role);
    const Part* pt = pit == parts.end() ? nullptr : &pit->second;
    if (pal) {
        auto it = picks.find(role);
        if (pt && it != picks.end() && it->second && pt->bank == it->second->bank && pt->program == it->second->program)
            return {&ID::profile_for(it->second->kind, it->second->program, role), std::make_pair(it->second->lo, it->second->hi)};
    }
    auto c = contract.find(role);
    if (pt && c != contract.end() && pt->bank == c->second["bank"].as_int() && pt->program == c->second["program"].as_int())
        if (const auto* k = studio::palette::find_kind(c->second["kind"].as_string("")))
            return {&ID::profile_for(k->name, c->second["program"].as_int(), role), std::make_pair(k->lo, k->hi)};
    if (role == "bass" && trap_bass()) {
        const auto* k = studio::palette::find_kind("bass_808");
        return {&ID::profile_for(std::string("synth_bass"), 38, role), std::make_pair(k->lo, k->hi)};
    }
    return {&ID::profile_for(std::nullopt, pt ? pt->program : 0, role), std::nullopt};
}

void Composer::perform() {
    if (cx < 0.2 || !cx_explicit) return;
    std::vector<double> starts;
    for (const auto& c : chords) starts.push_back(c.start);
    std::vector<double> ends;
    for (const auto& s : sections)
        if (s.energy >= 3)
            for (int k = 4; k <= s.bars; k += 4) ends.push_back((s.start + k) * 4.0);
    ID::PcsAt pcs = [this](double b) { return pcs_at(b); };
    const std::vector<std::string> order = part_order;
    for (const auto& role : order) {
        auto pit = parts.find(role);
        if (pit == parts.end()) continue;
        Part& pt = pit->second;
        if (NOT_PLAYED.count(role) || role == "sub" || pt.notes.empty()) continue;
        auto [pr, rng_] = instrument_of(role);
        (void)rng_;
        auto r = studio::salted_rng(seed, "perform|" + role);
        std::vector<Note> before = pt.notes;
        std::string treat;
        if (in_ensemble(role)) treat = orch::slot(role)->kind;
        std::pair<std::vector<Note>, ID::Report> res;
        if (LINE_ROLES.count(role) || treat == "line") {
            ID::LineOptions lo;
            lo.sings = role == "lead" && sings;
            lo.style = group;
            const double cxv = cx;
            lo.seed_of = [this, role, cxv](double b) -> int64_t {
                const Section& sec = section_at(b);
                int occ = cxv >= 0.85 ? sec.occ : 0;
                std::string key = "orn|" + role + "|" + sec.name + "|" + std::to_string(occ) + "|" +
                                  py::repr_float(py::round(b - sec.start * 4.0, 3)) + "|" + std::to_string(seed);
                return static_cast<int64_t>(crc32(key));
            };
            res = ID::embellish_line(before, *pr, bpm, cx, pcs, r, lo);
        } else if (CHORD_ROLES.count(role) || treat == "chords") {
            res = ID::embellish_chords(before, *pr, bpm, cx, starts, r);
        } else if (PAD_ROLES.count(role) || treat == "pad") {
            res = ID::suspend_pad(before, cx, pcs, r);
        } else if (role == "bass" && !trap_bass()) {
            std::vector<double> pe;
            for (double e : ends)
                if (e < end_beat - 4.0) pe.push_back(e);
            ID::RootAt root_at = [this](double b) -> std::optional<int> { return bass_root(chord_at(b).root); };
            res = ID::embellish_bass(before, *pr, bpm, cx, starts, root_at, pcs, r, pe);
        } else if (ARP_ROLES.count(role) || treat == "arp") {
            res = ID::embellish_arp(before, *pr, bpm, cx, r);
        } else {
            continue;
        }
        auto [notes, rep] = res;
        if (pr->id == "guitar") {
            std::string kind_g = (LINE_ROLES.count(role) || treat == "line") ? "line"
                               : (CHORD_ROLES.count(role) || treat == "chords") ? "chords" : "";
            if (!kind_g.empty()) {
                ChordView view(*this);
                auto [gn, grep_] = perform::guitar::techniques(view, role, notes, kind_g, cx, r);
                notes = gn;
                for (const auto& [k, v] : grep_) {
                    std::string key = "guitar " + k;
                    bool found = false;
                    for (auto& kv : rep)
                        if (kv.first == key) {
                            kv.second = v;
                            found = true;
                        }
                    if (!found) rep.emplace_back(key, v);
                }
            }
        }
        JsonValue changed = report_changed(rep);
        if (changed.as_object().empty()) continue;
        pt.notes = sanitize(notes, end_beat);
        bool decays = pr->sustain == "decay" || pr->sustain == "roll";
        player_trim[role] = (player_trim.count(role) ? player_trim[role] : 1.0) * loudness_trim(before, pt.notes, decays);
        fingering_of(fingering, role, pr->name)["played"] = changed;
    }
    if (trap_bass() && cx >= 0.6 && !bend.count("bass") && parts.count("bass")) bend["bass"] = "808";
}

std::vector<Note> Composer::vary_bar(const std::vector<Note>& ns_in, int bar, const std::string& kind) const {
    std::vector<Note> ns = ns_in;
    std::sort(ns.begin(), ns.end());
    double b0 = bar * 4.0;
    auto groups = groups_of(ns);
    auto chord_holds = [&](double a, double z) {
        const Chord& c = chord_at(a);
        return c.start <= a + 1e-6 && &chord_at(z - 1e-3) == &c;
    };
    if (kind == "reverse" && groups.size() >= 3 && chord_holds(b0, b0 + 4.0)) {
        std::vector<std::vector<int>> tops;
        for (const auto& g : groups) {
            std::vector<int> ps;
            for (const auto& n : g) ps.push_back(n.pitch);
            tops.push_back(ps);
        }
        std::reverse(tops.begin(), tops.end());
        std::vector<Note> out;
        for (size_t i = 0; i < groups.size(); ++i) {
            if (tops[i].size() != groups[i].size()) return ns;
            for (size_t j = 0; j < groups[i].size(); ++j)
                out.push_back({groups[i][j].beat, groups[i][j].dur, tops[i][j], groups[i][j].vel});
        }
        std::sort(out.begin(), out.end());
        return out;
    }
    if (kind == "octave") {
        int top = ns.front().pitch;
        for (const auto& n : ns) top = std::max(top, n.pitch);
        int sh = top + 12 <= 96 ? 12 : -12;
        std::vector<Note> out;
        for (const auto& n : ns) {
            int p = n.pitch;
            if (n.beat - b0 >= 2.0 && 36 <= p + sh && p + sh <= 100) p += sh;
            out.push_back({n.beat, n.dur, p, n.vel});
        }
        return out;
    }
    if (kind == "thin" && groups.size() >= 3) {
        std::vector<size_t> late;
        for (size_t i = 0; i < groups.size(); ++i)
            if (groups[i][0].beat - b0 >= 2.0) late.push_back(i);
        std::set<size_t> drop;
        for (size_t k = 1; k < late.size(); k += 2) drop.insert(late[k]);
        if (drop.empty() && !late.empty() && groups.size() >= 4) drop.insert(late.back());
        std::vector<Note> out;
        for (size_t i = 0; i < groups.size(); ++i)
            if (!drop.count(i)) out.insert(out.end(), groups[i].begin(), groups[i].end());
        std::sort(out.begin(), out.end());
        return out;
    }
    if (kind == "resync") {
        if (groups.size() < 2 && !(groups.size() == 1 && groups[0][0].beat - b0 >= 0.5)) return ns;
        if (groups[0][0].beat < b0) return ns;
        double lo = std::max(b0, groups.size() <= 2 ? groups[0][0].beat - 0.5 : groups[0][0].beat);
        lo = b0 + py::round0((lo - b0) * 2) / 2;
        std::vector<double> slots;
        long long count = static_cast<long long>((b0 + 4.0 - lo) / 0.5);
        for (long long i = 0; i < count; ++i) {
            double t = lo + 0.5 * i;
            if (t < b0 + 3.75) slots.push_back(t);
        }
        if (slots.size() < groups.size()) return ns;
        auto rng = studio::salted_rng(seed, "resync|" + std::to_string(bar) + "|" + std::to_string(ns.size()));
        std::vector<double> pick;
        for (int attempt = 0; attempt < 6; ++attempt) {
            pick = rng.sample(slots, groups.size());
            std::sort(pick.begin(), pick.end());
            bool all_zero = true;
            for (size_t i = 0; i < groups.size(); ++i)
                if (py::round(pick[i] - groups[i][0].beat, 2) != 0.0) all_zero = false;
            if (!all_zero) break;
        }
        std::vector<Note> out;
        for (size_t i = 0; i < groups.size(); ++i) {
            double t = pick[i];
            double nxt = i + 1 < pick.size() ? pick[i + 1] : b0 + 4.0;
            double g0 = groups[i][0].beat;
            if (&chord_at(t) != &chord_at(g0 + 0.12)) return ns;
            for (const auto& n : groups[i]) {
                double nb = t + (n.beat - g0);
                out.push_back({nb, std::max(0.05, std::min(n.dur, nxt - nb - 0.02)), n.pitch, n.vel});
            }
        }
        std::sort(out.begin(), out.end());
        return out;
    }
    if (kind == "push" && groups.size() >= 2) {
        const auto& last = groups.back();
        const auto& prev = groups[groups.size() - 2];
        double sh = last[0].beat - prev.back().beat >= 0.75 ? 0.5 : 0.25;
        if (last[0].beat - sh <= prev.back().beat + 0.2 || last[0].beat - sh < b0 ||
            &chord_at(last[0].beat - sh) != &chord_at(last[0].beat + 0.12))
            return ns;
        std::vector<Note> out;
        for (size_t i = 0; i + 1 < groups.size(); ++i) out.insert(out.end(), groups[i].begin(), groups[i].end());
        for (const auto& n : last) out.push_back({n.beat - sh, n.dur + sh, n.pitch, std::min(127, n.vel + 6)});
        std::sort(out.begin(), out.end());
        return out;
    }
    return ns;
}

void Composer::vary_repeats() {
    if (!cx_explicit || cx < 0.2) return;
    varied.clear();
    for (const auto& role : VARY_ROLES) {
        auto pit = parts.find(role);
        if (pit == parts.end() || pit->second.notes.empty() || pit->second.kit) continue;
        Part& pt = pit->second;
        auto rng = studio::salted_rng(seed, "vary|" + role);
        std::map<long long, std::vector<Note>> bars;
        for (const auto& n : pt.notes) bars[static_cast<long long>(std::floor((n.beat + 0.12) / 4))].push_back(n);
        std::vector<std::string> kinds = RESYNC_ROLES.count(role)
                                             ? std::vector<std::string>{"resync", "reverse", "octave", "thin", "push"}
                                             : std::vector<std::string>{"push", "thin", "octave"};
        std::vector<Note> out;
        std::optional<std::vector<long long>> prev;
        int run = 0, n_var = 0;
        for (auto& [bar, bn] : bars) {
            std::vector<Note> ns = bn;
            std::sort(ns.begin(), ns.end());
            auto sig = rhythm(ns);
            bool same = prev && sig == *prev && sig.size() > 1;
            const Section& s = section_at(bar * 4.0);
            long long pos = bar - s.start;
            std::string want;
            if (same && run >= 2) want = "rhythm";
            else if (same && py::mod(pos, 4LL) == 3) want = "any";
            else if (same && s.occ >= 1 && py::mod(pos, 2LL) == 1) want = "any";
            if (!want.empty()) {
                std::vector<std::string> order = kinds;
                rng.shuffle(order);
                for (const auto& kind : order) {
                    auto nw = vary_bar(ns, static_cast<int>(bar), kind);
                    if (nw != ns && (want == "any" || rhythm(nw) != sig)) {
                        ns = nw;
                        ++n_var;
                        break;
                    }
                }
            }
            auto sig_out = rhythm(ns);
            run = (prev && sig_out == *prev && sig_out.size() > 1) ? run + 1 : 0;
            prev = sig_out;
            out.insert(out.end(), ns.begin(), ns.end());
        }
        std::sort(out.begin(), out.end());
        pt.notes = out;
        if (n_var) varied.emplace_back(role, n_var);
    }
}

void Composer::ep_floor() {
    for (auto& [role, pt] : parts) {
        if (pt.kit || pt.notes.empty()) continue;
        std::string kind;
        auto c = contract.find(role);
        if (c != contract.end() && pt.bank == c->second["bank"].as_int() && pt.program == c->second["program"].as_int()) {
            kind = c->second["kind"].as_string("");
        } else if (pal) {
            auto it = picks.find(role);
            if (it != picks.end() && it->second && pt.bank == it->second->bank && pt.program == it->second->program)
                kind = it->second->kind;
        }
        if (!EP_KINDS.count(kind)) continue;
        int lo = studio::palette::find_kind(kind)->lo;
        for (auto& n : pt.notes)
            if (n.pitch < lo) n.pitch += 12 * static_cast<int>(py::floordiv(lo - n.pitch + 11, 12));
        std::sort(pt.notes.begin(), pt.notes.end());
    }
}

void Composer::choke_backbeat() {
    choked.clear();
    const bool full = in_set(table("Composer.CHOKE_FULL"), genre);
    const bool bass_only = in_set(table("Composer.CHOKE_BASS"), genre);
    std::set<std::string> roles;
    if (full) roles = {"bass", "sub", "kick"};
    else if (bass_only) roles = {"bass", "sub"};
    auto dit = parts.find("drums");
    if (roles.empty() || dit == parts.end() || dit->second.notes.empty()) return;
    Part& drums = dit->second;
    std::set<double> hs, ks;
    for (const auto& n : drums.notes) {
        if ((n.pitch >= 37 && n.pitch <= 40) && n.vel >= 60) hs.insert(py::round(n.beat, 4));
        if (n.pitch == 35 || n.pitch == 36) ks.insert(py::round(n.beat, 4));
    }
    std::vector<double> hits(hs.begin(), hs.end()), kicks(ks.begin(), ks.end());
    if (hits.empty()) return;
    const double gap = table("Composer.CHOKE_GAP_S").as_number() * bpm / 60.0;
    const double back = table("Composer.CHOKE_BACK_S").as_number() * bpm / 60.0;
    auto bisect_right = [](const std::vector<double>& v, double x) {
        return static_cast<size_t>(std::upper_bound(v.begin(), v.end(), x) - v.begin());
    };
    auto cut = [&](const std::vector<Note>& notes, const std::function<bool(const Note&)>& keep, bool again) {
        std::vector<Note> out, todo(notes.rbegin(), notes.rend());
        int k = 0;
        while (!todo.empty()) {
            Note n = todo.back();
            todo.pop_back();
            size_t i = bisect_right(hits, n.beat + 0.1 + gap);
            if (keep(n) && i < hits.size() && hits[i] < n.beat + n.dur - 0.05) {
                out.push_back({n.beat, hits[i] - n.beat - gap, n.pitch, n.vel});
                ++k;
                size_t j = i;
                while (j + 1 < hits.size() && hits[j + 1] - hits[j] < back + 0.1 && hits[j + 1] < n.beat + n.dur) ++j;
                size_t q = bisect_right(kicks, hits[j] + back * 0.5);
                if (again && q < kicks.size() && kicks[q] < n.beat + n.dur - 0.5)
                    todo.push_back({kicks[q], n.beat + n.dur - kicks[q], n.pitch, std::max(1, n.vel - 8)});
                continue;
            }
            out.push_back(n);
        }
        std::sort(out.begin(), out.end());
        return std::make_pair(out, k);
    };
    bool legato = has_colour("dragging_bass") || has_colour("glide_808") || has_colour("warble_sub");
    for (const char* role : {"bass", "sub"}) {
        auto it = parts.find(role);
        if (roles.count(role) && it != parts.end() && !it->second.notes.empty() && !it->second.kit && !legato) {
            auto [nn, k] = cut(it->second.notes, [](const Note&) { return true; }, true);
            it->second.notes = nn;
            if (k) choked.emplace_back(role, k);
        }
    }
    if (roles.count("kick")) {
        auto [nn, k] = cut(drums.notes, [](const Note& n) { return n.pitch == 35 || n.pitch == 36; }, false);
        drums.notes = nn;
        if (k) choked.emplace_back("kick", k);
    }
}

void Composer::make_playable() {
    auto sub = parts.find("sub");
    if (cx_explicit && sub != parts.end() && !sub->second.notes.empty()) {
        auto [notes, rep] = perform::subbass::fit_sub(sub->second.notes);
        if (notes != sub->second.notes) sub->second.notes = notes;
        fingering_of(fingering, "sub", "sub bass")["register"] = rep.json();
    }
    auto bass = parts.find("bass");
    if (cx_explicit && bass != parts.end() && !bass->second.notes.empty() && trap_bass()) {
        auto [notes, rep] = perform::subbass::fit_sub(bass->second.notes);
        if (notes != bass->second.notes) bass->second.notes = notes;
        fingering_of(fingering, "bass", "808")["register"] = rep.json();
    }
    for (auto& [role, pt] : parts) {
        if (NOT_PLAYED.count(role) || role == "sub" || pt.notes.empty() || pt.kit) continue;
        auto [pr, rng_] = instrument_of(role);
        auto [notes, rep] = ID::playable(pt.notes, *pr, bpm, rng_, role == "lead" || role == "harmony");
        JsonValue fixed = report_changed(rep);
        if (!fixed.as_object().empty()) {
            pt.notes = notes;
            fingering_of(fingering, role, pr->name)["fixed"] = fixed;
        }
    }
}

void Composer::plan_stops() {
    stops.clear();
    for (size_t i = 0; i < sections.size(); ++i) {
        const Section& s = sections[i];
        const Section* nxt = i + 1 < sections.size() ? &sections[i + 1] : nullptr;
        double end = (s.start + s.bars) * 4.0;
        if (nxt && nxt->energy >= 4 && nxt->energy > s.energy && (modern || family == "orchestral"))
            stops.emplace_back(end - 1.0, end, "band");
        if (modern && s.energy >= 3)
            for (int k = 4; k < s.bars; k += 8) {
                double b = (s.start + k) * 4.0;
                stops.emplace_back(b - 1.0, b, "low");
            }
    }
    if (has_colour("three_phase")) {
        std::set<double> have;
        for (auto& [a, z, scope] : stops)
            if (scope == "band") have.insert(a);
        for (auto [b, ni] : phase_starts())
            if (sections[static_cast<size_t>(ni)].energy >= 3 && !have.count(b - 1.0)) stops.emplace_back(b - 1.0, b, "band");
    }
}

void Composer::apply_stops() {
    if (stops.empty()) return;
    static const std::set<std::string> keep_roles = {"riser", "revcym", "impact", "ambience", "rain"};
    for (auto& [role, pt] : parts) {
        if (keep_roles.count(role)) continue;
        std::vector<Note> notes;
        for (const auto& n : pt.notes) {
            std::optional<std::pair<double, double>> cutp;
            for (const auto& [a, z, scope] : stops) {
                bool hit_role = scope == "band" || role == "bass" || role == "sub" ||
                                (role == "drums" && (n.pitch == 35 || n.pitch == 36));
                if (role == "drums" && scope == "band" && !(n.pitch == 35 || n.pitch == 36)) hit_role = false;
                if (hit_role && n.beat < z - 1e-6 && n.beat + n.dur > a + 1e-6) {
                    cutp = std::make_pair(a, z);
                    break;
                }
            }
            if (!cutp) {
                notes.push_back(n);
                continue;
            }
            auto [a, z] = *cutp;
            if (n.beat < a - 1e-6) notes.push_back({n.beat, a - n.beat - 0.02, n.pitch, n.vel});
            if (n.beat + n.dur > z + 0.5 && role != "drums") notes.push_back({z, n.beat + n.dur - z, n.pitch, n.vel});
        }
        pt.notes = notes;
    }
}

void Composer::modulate_final_chorus() {
    const JsonValue& mod = *od_get(*od_get(table("COMPLEXITY"), complexity), "modulate");
    bool mod_false = mod.is_bool() && !mod.as_bool();
    bool mod_true = mod.is_bool() && mod.as_bool();
    if (loop || mod_false) return;
    std::vector<size_t> idx;
    for (size_t i = 0; i < sections.size(); ++i)
        if (sections[i].name == "chorus" || sections[i].name == "drop") idx.push_back(i);
    if (idx.size() < 2 || ((family == "ambient" || family == "jazz") && !mod_true)) return;
    double start = sections[idx.back()].start * 4.0;
    modulated_from = start;
    static const std::set<std::string> skip = {"drums", "riser", "revcym", "impact", "brush", "ambience", "rain", "hits"};
    for (auto& [role, pt] : parts) {
        if (skip.count(role)) continue;
        for (auto& n : pt.notes)
            if (n.beat >= start - 1e-6) n.pitch += 2;
    }
}

void Composer::finish() {
    double end = end_beat;
    if (loop) {
        for (auto& [role, pt] : parts) {
            std::vector<Note> out;
            for (const auto& n : pt.notes)
                if (n.beat < end - 1e-6) out.push_back({n.beat, std::min(n.dur, end - n.beat - 0.01), n.pitch, n.vel});
            pt.notes = out;
        }
        return;
    }
    double last = end - 4.0;
    const Chord& c = chord_at(last);
    for (auto& [role, pt] : parts) {
        std::vector<Note> out;
        for (const auto& n : pt.notes)
            if (n.beat < last - 1e-6) out.push_back({n.beat, std::min(n.dur, last - n.beat), n.pitch, n.vel});
        pt.notes = out;
    }
    for (const char* role : {"ambience", "rain"}) {
        auto it = parts.find(role);
        if (it == parts.end()) continue;
        for (auto& n : it->second.notes)
            if (n.beat + n.dur >= last - 1e-6) n.dur = end + 4.0 - n.beat;
    }
    const double ring = 4.0;
    const Section& s = section_at(last);
    int e = std::max(2, s.energy);
    // (the original adds to "pad" without making it: a piece always has its pad by now)
    for (int p : voicing(c, 50, 74, nullptr, 4)) add("pad", last, ring, p, 60 + 6 * e);
    if (parts.count("bass")) add("bass", last, ring, bass_root(0), 92);
    if (parts.count("lead")) add("lead", last, ring, anchor >= 60 ? anchor : anchor + 12, 84 + 4 * e);
    if (parts.count("comp") && e >= 3)
        for (int p : voicing(c, 53, 76, nullptr, 3)) add("comp", last, 2.0, p, 80);
    if (parts.count("drums")) {
        int bar = static_cast<int>(std::floor(last / 4));
        hit("crash", last, 112, bar);
        hit(drum_style == "orchestral" ? "bd" : "kick", last, 112, bar);
        if (drum_style == "orchestral")
            for (int i = 0; i < 16; ++i) hit("timp", last + i * 0.125, 100 - 3 * i, bar);
    }
}

std::vector<std::pair<std::string, std::string>> Composer::reclaim() {
    std::vector<std::pair<std::string, std::string>> moved;
    std::vector<std::string> need;
    for (const char* r : {"ambience", "rain"}) {
        auto it = parts.find(r);
        if (it != parts.end() && !it->second.channel && !it->second.notes.empty()) need.push_back(r);
    }
    if (need.empty()) return moved;
    auto on = [&](const std::string& r) { const auto& ch = parts.at(r).channel; return ch && *ch != 9; };
    std::vector<std::string> donors;
    for (const auto& r : part_order) {
        if (r == "drums" || r == "hits" || r == "ambience" || r == "rain") continue;
        if (on(r) && parts.at(r).notes.empty()) donors.push_back(r);
    }
    std::vector<std::string> shots;
    const char* const ONE_SHOTS[3] = {"impact", "riser", "revcym"};
    for (const char* r : ONE_SHOTS)
        if (parts.count(r) && on(r) && !parts.at(r).notes.empty()) shots.push_back(r);
    auto rank = [&](const std::string& r) {
        size_t i = 0;
        while (ONE_SHOTS[i] != r) ++i;
        return std::make_pair(parts.at(r).notes.size(), i);
    };
    std::stable_sort(shots.begin(), shots.end(), [&](const std::string& a, const std::string& b) { return rank(a) < rank(b); });
    donors.insert(donors.end(), shots.begin(), shots.end());
    for (const auto& r : need) {
        if (donors.empty()) break;
        std::string d = donors.front();
        donors.erase(donors.begin());
        parts.at(r).channel = parts.at(d).channel;
        parts.at(d).channel.reset();
        dropped.erase(std::remove(dropped.begin(), dropped.end(), r), dropped.end());
        if (!parts.at(d).notes.empty() && std::find(dropped.begin(), dropped.end(), d) == dropped.end()) dropped.push_back(d);
        moved.emplace_back(r, d);
    }
    return moved;
}

}  // namespace pmg::compose
