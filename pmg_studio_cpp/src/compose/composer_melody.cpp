// The composer's melody, pad and bass register (port of composer.py: motif, _shift, _invert, _to_target, _join,
// _thin, _embellish, cadence_target, section_line, realize, compose_melody, compose_pad, bass_bottom / bass_floor /
// bass_root, colour_voice / colour_part / has_room).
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
using namespace lines;
bool is_plucked(int prog) { return prog < 16 || (prog >= 24 && prog <= 31) || prog == 45 || prog == 46 || prog == 108; }
}  // namespace

std::pair<std::vector<MNote>, int> Composer::motif() const {
    const JsonValue& m = sheet["motif"];
    if (!m.is_object() || !m.has("degrees") || !m["degrees"].is_array() || m["degrees"].as_array().empty())
        throw ComposerError("sheet.motif: no degrees");
    std::vector<int> degs;
    for (const auto& v : m["degrees"].as_array()) {
        if (!v.is_number() || !std::isfinite(v.as_number())) throw ComposerError("sheet.motif.degrees: not a number");
        degs.push_back(std::clamp(py::to_int(v.as_number()), -70, 70));
    }
    std::vector<double> beats;
    if (m.has("beats") && m["beats"].is_array())
        for (const auto& v : m["beats"].as_array()) {
            if (!v.is_number() || !(v.as_number() > 0) || !std::isfinite(v.as_number()))
                throw ComposerError("sheet.motif.beats: not a positive number");
            beats.push_back(v.as_number());
        }
    if (beats.empty()) beats = {1.0};
    std::vector<double> bs;
    for (size_t i = 0; i < degs.size(); ++i) bs.push_back(beats[i % beats.size()]);
    double total = 0;
    for (double b : bs) total += b;
    int L = total <= 4.0 + 1e-9 ? 1 : 2;
    double span = 4.0 * L, t = 0.0;
    std::vector<MNote> notes;
    for (size_t i = 0; i < degs.size(); ++i) {
        if (t >= span - 1e-9) break;
        double b = std::min(bs[i], span - t);
        notes.push_back({t, b, degs[i]});
        t += b;
    }
    if (t < span - 1e-9) notes.back().d += std::min(span - t, 2.0);
    return {notes, L};
}

int Composer::cadence_target(double beat, const std::string& kind) const {
    const Chord& ch = chord_at(beat);
    std::vector<int> order = kind == "full" ? std::vector<int>{0, 2, 4} : std::vector<int>{4, 1, 6, 2};
    for (int d : order)
        if (ch.pcs.count(py::mod(tonic + ch.cscale[static_cast<size_t>(d % 7)], 12))) return d;
    for (int d = 0; d < 7; ++d)
        if (ch.pcs.count(py::mod(tonic + ch.cscale[static_cast<size_t>(d)], 12))) return d;
    return 0;
}

std::vector<MNote> Composer::section_line(const Section& s, const std::vector<MNote>& M, int L) const {
    const std::string& mode_ = s.melody;
    int bars = s.bars, e = s.energy;
    if (mode_ == "none") return {};
    double span = 4.0 * L, base = s.start * 4.0;
    Line out;
    int unit_bars = std::min(4, bars);
    int n_units = std::max(1, bars / unit_bars);
    bool last_section = &s == &sections.back();
    for (int u = 0; u < n_units; ++u) {
        double u0 = u * unit_bars * 4.0;
        bool final_unit = u == n_units - 1;
        std::string kind;
        if (final_unit && last_section && loop) kind = "half";
        else if (u % 2 == 1 || (final_unit && !loop && last_section)) kind = "full";
        else kind = "half";
        double unit_end = u0 + unit_bars * 4.0;
        int tgt = cadence_target(base + unit_end - 4.0, kind);
        int c0 = chord_at(base + u0).degree;
        int c1 = u0 + span < bars * 4 ? chord_at(base + u0 + span).degree : c0;
        int step = py::mod(c1 - c0 + 3, 7) - 3;
        if (step == 0) step = u % 2 == 0 ? 1 : -1;
        if (mode_ == "sparse") {
            int taken = 0;
            double t = 0.0;
            for (const auto& n : M) {
                if (!n.g) continue;
                if (taken++ >= 3) break;
                out.push_back({u0 + t, 3.5, n.g});
                t += 4.0;
                if (t >= unit_bars * 4.0 - 1e-9) break;
            }
            continue;
        }
        Line stmt;
        if (mode_ == "climax") stmt = shift(M, 2);
        else if (mode_ == "motif" && u >= 2) stmt = u % 2 == 0 ? shift(M, 2) : (e < 3 ? M : embellish(M));
        else if (mode_ == "variation" && u % 2 == 1) stmt = e >= 3 ? embellish(invert(M)) : invert(M);
        else stmt = M;
        if (L == 2 || unit_bars < 4) {
            Line first;
            append_at(first, stmt, u0);
            if (mode_ == "answer") {
                out.insert(out.end(), first.begin(), first.end());
                continue;
            }
            Line body = mode_ != "climax" ? shift(M, step) : shift(M, 2 + step);
            body = to_target(body, tgt + (mode_ == "climax" && tgt < 4 ? 7 : 0), span);
            body = join(first, body);
            out.insert(out.end(), first.begin(), first.end());
            append_at(out, body, u0 + span, unit_end - 1e-9);
        } else {
            Line seq = shift(stmt, step);
            Line third = mode_ != "answer" ? shift(stmt, 2 * step) : Line{};
            Line cad = to_target(shift(stmt, step), tgt, 4.0);
            Line done;
            const Line empty;
            const Line* parts[4] = {&stmt, mode_ == "answer" ? &empty : &seq, &third, &cad};
            for (int k = 0; k < 4; ++k) {
                Line part = join(done, *parts[k]);
                done.insert(done.end(), part.begin(), part.end());
                append_at(out, part, u0 + 4.0 * k);
            }
        }
    }
    if (e <= 2 && mode_ != "sparse") out = thin(out);
    else if (e >= 4 && (mode_ == "motif" || mode_ == "climax")) out = embellish(out);
    return out;
}

std::vector<Composer::Realized> Composer::realize(const std::vector<MNote>& line_in, double base_beat, int lo, int hi,
                                                  int anchor_, std::optional<int>& prev) const {
    std::optional<int> prev_in = prev;
    struct Raw { double b, d; int p; const Chord* ch; };
    std::vector<Raw> raw;
    std::optional<int> last_g, last_p;
    double last_end = 0;
    Line line = line_in;
    std::stable_sort(line.begin(), line.end(), [](const MNote& a, const MNote& b) { return a.t < b.t; });
    for (const auto& n : line) {
        if (!n.g) continue;
        int g = *n.g;
        double b = base_beat + n.t, d = n.d;
        if (b >= end_beat - 1e-6) break;
        const Chord& ch = chord_at(b);
        int p = anchor_ + 12 * fdiv7(g) + ch.cscale[static_cast<size_t>(mod7(g))];
        bool unit_start = std::fabs(py::mod(b - base_beat, 16.0)) < 1e-6;
        if (last_p && b - last_end < 1.01 && !unit_start) {
            double want = *last_p + (g - *last_g) * 12.0 / 7.0;
            p += 12 * static_cast<int>(py::round0((want - p) / 12.0));
        } else if (prev && !unit_start) {
            while (p - *prev > 9 && p - 12 >= lo) p -= 12;
            while (*prev - p > 9 && p + 12 <= hi) p += 12;
        }
        while (p > hi) p -= 12;
        while (p < lo) p += 12;
        raw.push_back({b, d, p, &ch});
        last_g = g;
        last_p = p;
        last_end = b + d;
        prev = p;
    }
    std::vector<Realized> notes;
    prev = prev_in;
    for (size_t i = 0; i < raw.size(); ++i) {
        double b = raw[i].b, d = raw[i].d;
        int p = raw[i].p;
        const Chord& ch = *raw[i].ch;
        bool strong = (std::fabs(py::mod(b, 2.0)) < 1e-6 && d >= 0.5) || d >= 2.0;
        bool pc_ok = ch.pcs.count(py::mod(p, 12)) != 0;
        bool clash = false;
        for (int pc : ch.pcs) {
            int iv = py::mod(p - pc, 12);
            if (iv == 1 || iv == 11) clash = true;
        }
        const Raw* nxt = i + 1 < raw.size() ? &raw[i + 1] : nullptr;
        int root_pc = py::mod(tonic + ch.root, 12);
        bool resolves = nxt && d <= 1.0 && std::abs(nxt->p - p) >= 1 && std::abs(nxt->p - p) <= 2 &&
                        nxt->ch->pcs.count(py::mod(nxt->p, 12)) && std::fabs(nxt->b - (b + d)) < 0.26 &&
                        std::fabs(py::mod(b, 4.0)) > 1e-6 && py::mod(p - root_pc, 12) != 1;
        if (!pc_ok && ((strong && !resolves) || (d >= 1.0 && clash && !resolves))) {
            bool up = !prev || p >= *prev;
            int best = 0;
            bool found = false;
            std::pair<int, int> best_key;
            for (int q = p - 5; q < p + 6; ++q) {
                if (!ch.pcs.count(py::mod(q, 12))) continue;
                std::pair<int, int> key = {std::abs(q - p), up ? (q < p) : (q > p)};
                if (!found || key < best_key) {
                    best = q;
                    best_key = key;
                    found = true;
                }
            }
            if (found) p = best;
        }
        while (p > hi) p -= 12;
        while (p < lo) p += 12;
        double end = b + d;
        if (ch.end < end - 0.5 && ch.end < end_beat) {
            const Chord& after = chord_at(ch.end + 0.01);
            if (!after.pcs.count(py::mod(p, 12))) d = ch.end - b;
        }
        notes.push_back({b, d, p});
        prev = p;
    }
    return notes;
}

void Composer::compose_melody() {
    auto [M, L] = motif();
    std::string lead = sheet.has("lead") && sheet["lead"].is_string() ? sheet["lead"].as_string() : "auto";
    const JsonValue& ranges = table("LEAD_RANGE");
    int lo = 57, hi = 88;
    const JsonValue* lr = od_get(ranges, lead);
    if (lr) {
        lo = (*lr)[0].as_int();
        hi = (*lr)[1].as_int();
    }
    std::optional<studio::palette::Pick> lead_pick;
    if (pal && picks.count("lead")) lead_pick = picks.at("lead");
    if (lead_pick && !lr) {
        lo = std::max(lead_pick->lo, 48);
        hi = std::min(lead_pick->hi, 96);
        if (hi - lo < 24) hi = lo + 24;
    }
    std::vector<int> degs;
    for (const auto& n : M)
        if (n.g) degs.push_back(*n.g);
    double best_cost = 0;
    int best_a = 0;
    bool found = false;
    for (int oct : {36, 48, 60, 72}) {
        int a = oct + tonic;
        std::vector<int> ps;
        for (int g : degs) ps.push_back(a + 12 * fdiv7(g) + scale[static_cast<size_t>(mod7(g))]);
        double sum = 0;
        for (int x : ps) sum += x;
        int mn = *std::min_element(ps.begin(), ps.end()), mx = *std::max_element(ps.begin(), ps.end());
        double cost = std::fabs(sum / ps.size() - (lo + hi) / 2.0 + 4) + 50 * (mn < lo) + 50 * (mx + 4 > hi);
        if (!found || cost < best_cost) {
            best_cost = cost;
            best_a = a;
            found = true;
        }
    }
    anchor = best_a;
    motif_notes = M;
    motif_bars = L;
    auto [bank, prog] = pal ? voice("lead") : std::make_pair(0, program("lead"));
    bool slide = std::find(colours.begin(), colours.end(), "slide_guitar") != colours.end();
    bool blues = std::find(colours.begin(), colours.end(), "blues_guitar") != colours.end();
    if ((slide || blues) && !forced.count("lead")) {
        std::string style = slide ? "slide" : "blues";
        auto cv = colour_voice(style, prog);
        if (cv) std::tie(bank, prog) = *cv;
        bend["lead"] = bend["double"] = style;
    }
    part("lead", prog, std::nullopt, bank);
    std::map<std::tuple<std::string, std::string, int, int>, Line> cache;
    std::optional<int> prev;
    lead_rest.clear();
    for (size_t si = 0; si < sections.size(); ++si) {
        const Section& s = sections[si];
        auto key = std::make_tuple(s.name, s.melody, s.bars, s.energy);
        auto it = cache.find(key);
        if (it == cache.end()) it = cache.emplace(key, section_line(s, M, L)).first;
        auto notes = realize(it->second, s.start * 4.0, lo, hi, anchor, prev);
        int e = s.energy;
        int base_v = 62 + 6 * e;
        bool plucked = is_plucked(prog);
        for (const auto& n : notes) {
            double pos = py::mod(n.b, 16.0) / 16.0;
            int accent = py::mod(n.b, 4.0) < 1e-6 ? 6 : py::mod(n.b, 2.0) < 1e-6 ? 3 : 0;
            int v = base_v + accent + static_cast<int>(6 * std::sin(M_PI * pos));
            add("lead", n.b, n.d * (plucked ? 1.0 : 0.94), n.p, v);
            if ((e >= 5 || (e >= 4 && s.occ >= 1)) && s.melody != "sparse") {
                std::optional<int> dp = n.p - 12;
                if (pal && picks.count("double") && picks.at("double")) {
                    const auto& dpk = *picks.at("double");
                    if (*dp < dpk.lo) dp = n.p <= dpk.hi ? std::optional<int>(n.p) : std::nullopt;
                }
                if (dp) {
                    auto [db, dprog] = voice("double");
                    part("double", dprog, std::nullopt, db);
                    add("double", n.b, n.d * 0.94, *dp, v - 18);
                }
            }
        }
        if (s.melody == "answer" || s.melody == "sparse" || s.melody == "none")
            lead_rest.emplace_back(s.start * 4.0, (s.start + s.bars) * 4.0, static_cast<int>(si));
    }
}

void Composer::compose_pad() {
    auto [pb, pp] = voice("pad");
    part("pad", pp, std::nullopt, pb);
    std::vector<int> prev;
    bool have_prev = false;
    auto style = voicing_style("pad");
    for (const auto& c : chords) {
        int e = energy_at(c.start);
        std::vector<int> v = style ? styled_voicing(c, *style, 50, 74, have_prev ? &prev : nullptr)
                                   : voicing(c, 50, 74, have_prev ? &prev : nullptr, sevenths ? 4 : 3);
        prev = v;
        have_prev = true;
        int root = 36 + py::mod(tonic + c.root - 36, 12);
        int vel = 48 + 7 * e;
        if (family == "rock" && e >= 4) vel -= 12;
        for (int p : v) add("pad", c.start, c.end - c.start - 0.02, p, vel);
        if (e <= 2 || family == "orchestral" || family == "ambient")
            add("pad", c.start, c.end - c.start - 0.02, root + 12, vel - 6);
    }
}

int Composer::bass_bottom() const {
    if (pal) {
        auto it = picks.find("bass");
        if (it != picks.end() && it->second) return it->second->lo;
    }
    auto c = contract.find("bass");
    if (c != contract.end())
        if (const auto* k = studio::palette::find_kind(c->second["kind"].as_string(""))) return k->lo;
    if (trap_bass()) return studio::palette::find_kind("bass_808")->lo;
    auto bp = parts.find("bass");
    int prog = bp != parts.end() ? bp->second.program : 33;
    std::optional<int> low;
    for (const auto& k : studio::palette::kinds())
        if (k.program == prog && (!low || k.lo < *low)) low = k.lo;
    return low ? *low : (prog >= 32 && prog <= 39 ? 28 : 36);
}

int Composer::bass_floor() const { return std::max(table("BASS_FLOOR").as_int(), bass_bottom() + 1); }

int Composer::bass_root(int degree_st) const {
    int lo = bass_floor();
    return lo + py::mod(tonic + degree_st - lo, 12);
}

std::optional<std::pair<int, int>> Composer::colour_voice(const std::string& key, std::optional<int> def) const {
    const JsonValue* gm = od_get(table("COLOUR_GM"), key);   // (no SoundBank: never a named colour preset)
    if (!gm || gm->is_null()) {
        if (!def) return std::nullopt;
        return std::make_pair(0, *def);
    }
    return std::make_pair(0, gm->as_int());
}

bool Composer::has_room(const std::string& role) {
    std::set<int> used;
    for (const auto& [r, p] : parts)
        if (p.channel && *p.channel != 9) used.insert(*p.channel);
    if (used.size() < 14) return true;   // orchestrator.MAX_MELODIC
    if (std::find(dropped.begin(), dropped.end(), role) == dropped.end()) dropped.push_back(role);
    return false;
}

Part* Composer::colour_part(const std::string& role, const std::string& key) {
    auto it = parts.find(role);
    if (it != parts.end()) return &it->second;
    auto v = colour_voice(key);
    if (!v) {
        if (key == "brush") v = std::make_pair(128, 0);
        else if (key == "ambience" || key == "rain") v = std::make_pair(0, 122);
    }
    if (!v) {
        if (std::find(dropped.begin(), dropped.end(), role) == dropped.end()) dropped.push_back(role);
        return nullptr;
    }
    if (!has_room(role)) {
        if (role == "ambience" || role == "rain") return &part(role, v->second, std::nullopt, v->first);
        return nullptr;
    }
    return &part(role, v->second, std::nullopt, v->first);
}

}  // namespace pmg::compose
