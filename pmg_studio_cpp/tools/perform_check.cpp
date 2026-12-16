// perform_check: JSON-lines harness for the performers, used for parity checks against the Python originals.
//
//   perform_check < requests.jsonl > answers.jsonl
//
// One request per line, e.g. {"kind": "drums", "family": "trap", "bpm": 140, "complexity": 0.6, "seed": 7,
// "sections": [{"name": "verse", "bars": 8, "start": 0, "energy": 3, "occ": 0}, ...]}. One answer line each:
// {"ok": true, "notes": [[beat, dur, note, vel], ...], "describe": {...}} or {"ok": false, "error": "..."}.
#include <iostream>
#include <string>

#include "pmg/json.h"
#include "pmg/pyrandom.h"
#include "pmg/perform/drum_engine.h"
#include "pmg/perform/guitar.h"
#include "pmg/perform/piano.h"
#include "pmg/perform/idioms.h"
#include "pmg/compose/forms.h"
#include "pmg/compose/arrange.h"

using namespace pmg;
using J = JsonValue;

namespace {

int64_t to_i(const J& v, int64_t def = 0) {
    if (!v.is_number()) return def;
    const double x = v.as_number();
    if (!(x > -9.0e18 && x < 9.0e18)) throw std::invalid_argument("integer out of range");
    return int64_t(x);
}

std::string str_or(const J& q, const char* k, const char* def) {
    return q.has(k) && q[k].is_string() ? q[k].as_string() : std::string(def);
}

compose::forms::Piece piece_of(const J& q) {
    namespace F = compose::forms;
    const double bpm = q.has("bpm") && q["bpm"].is_number() ? q["bpm"].as_number() : 120.0;
    return F::make(str_or(q, "form", "sonata"), F::parse_key(str_or(q, "key", "C")), bpm, to_i(q["seed"], 1),
                   str_or(q, "harmony", "tertian"), str_or(q, "tonality", "tonal"), str_or(q, "answer", "tonal"));
}

// {"kind": "forms", "form", "key", "bpm", "seed", "harmony", "tonality", "answer"} -> {"ok", "piece"}
J forms_req(const J& q) {
    J::Object o;
    o["ok"] = true;
    o["piece"] = piece_of(q).json();
    return J(std::move(o));
}

// forms fields plus "cx", "touch", "perf_seed", "instrument", "stretch" -> {"ok", "perf", "midi_len", "midi_crc"}
J piano_req(const J& q) {
    const compose::forms::Piece pc = piece_of(q);
    const double cx = q.has("cx") && q["cx"].is_number() ? q["cx"].as_number() : 0.6;
    const bool stretch = q.has("stretch") ? q["stretch"].as_bool(true) : true;
    const double bpm = q.has("bpm") && q["bpm"].is_number() ? q["bpm"].as_number() : 120.0;
    const perform::piano::Performance perf = perform::piano::perform(
        pc, bpm, cx, str_or(q, "touch", "normal"), to_i(q["perf_seed"], 1), str_or(q, "instrument", "grand"), stretch);
    const perform::piano::Bytes midi = perform::piano::midi_bytes(perf);
    J::Object o;
    o["ok"] = true;
    o["perf"] = perf.json();
    o["midi_len"] = double(midi.size());
    o["midi_crc"] = double(crc32(std::string(midi.begin(), midi.end())));
    return J(std::move(o));
}

J drums(const J& q) {
    std::vector<perform::drums::Section> secs;
    for (const auto& s : q["sections"].as_array())
        secs.push_back({s["name"].as_string(), int(to_i(s["bars"])), int(to_i(s["start"])), int(to_i(s["energy"])),
                        s.has("occ") ? int(to_i(s["occ"])) : 0});
    const auto p = perform::drums::plan(q["family"].as_string(), secs, q["bpm"].as_number(), q["complexity"].as_number(),
                                        to_i(q["seed"]));
    J::Array notes;
    for (const auto& n : p.notes()) {
        J::Array row;
        row.emplace_back(n.beat);
        row.emplace_back(n.dur);
        row.emplace_back(n.note);
        row.emplace_back(n.vel);
        notes.emplace_back(std::move(row));
    }
    J::Object o;
    o["ok"] = true;
    o["notes"] = J(std::move(notes));
    o["describe"] = p.describe();
    return J(std::move(o));
}

J notes_json(const std::vector<perform::Note>& v) {
    J::Array a;
    for (const auto& n : v) {
        J::Array row;
        row.emplace_back(n.beat);
        row.emplace_back(n.dur);
        row.emplace_back(n.pitch);
        row.emplace_back(n.vel);
        a.emplace_back(std::move(row));
    }
    return J(std::move(a));
}

std::vector<perform::Note> notes_of(const J& v) {
    std::vector<perform::Note> out;
    for (const auto& n : v.as_array())
        out.push_back({n[size_t(0)].as_number(), n[size_t(1)].as_number(), int(n[size_t(2)].as_number()), int(n[size_t(3)].as_number())});
    return out;
}

J line_json(const std::vector<perform::LineNote>& v) {
    J::Array a;
    for (const auto& n : v) {
        J::Array row;
        row.emplace_back(n.beat);
        row.emplace_back(n.dur);
        row.emplace_back(n.pitch);
        a.emplace_back(std::move(row));
    }
    return J(std::move(a));
}

std::vector<int> ints(const J& v) {
    std::vector<int> out;
    for (const auto& x : v.as_array()) out.push_back(int(x.as_number()));
    return out;
}

// A composer stand-in from JSON: {"tonic", "family", "end_beat", "chords": [{"start", "degree", "root", "tones"}]}.
class JsonChords : public perform::ChordSource {
public:
    explicit JsonChords(const J& q) : tonic_(int(q["tonic"].as_number())), family_(q["family"].as_string()) {
        if (q.has("end_beat")) end_ = q["end_beat"].as_number();
        for (const auto& c : q["chords"].as_array()) {
            perform::Chord ch(int(c["degree"].as_number()), int(c["root"].as_number()), ints(c["tones"]), {}, tonic_);
            ch.start = c["start"].as_number();
            chords_.push_back(ch);
        }
    }
    const perform::Chord& chord_at(double beat) const override {   // composer.chord_at: the last chord started
        size_t lo = 0, hi = chords_.size() - 1;
        while (lo < hi) {
            const size_t mid = (lo + hi + 1) / 2;
            if (chords_[mid].start <= beat + 1e-6) lo = mid;
            else hi = mid - 1;
        }
        return chords_[lo];
    }
    int tonic() const override { return tonic_; }
    std::string family() const override { return family_; }
    std::optional<double> end_beat() const override { return end_; }

private:
    int tonic_;
    std::string family_;
    std::optional<double> end_;
    std::vector<perform::Chord> chords_;
};

J guitar(const J& q) {
    namespace G = perform::guitar;
    const std::string fn = q["fn"].as_string();
    J::Object o;
    o["ok"] = true;
    if (fn == "techniques") {
        const JsonChords c(q);
        PyRandom rng(to_i(q["seed"]));
        auto [notes, used] = G::techniques(c, "guitar", notes_of(q["notes"]), q["part"].as_string(), q["cx"].as_number(), rng);
        o["notes"] = notes_json(notes);
        J::Object u;
        for (const auto& [k, v] : used) u[k] = v;
        o["used"] = J(std::move(u));
    } else if (fn == "fit_sub") {
        auto [notes, rep] = perform::subbass::fit_sub(notes_of(q["notes"]));
        o["notes"] = notes_json(notes);
        o["report"] = rep.json();
    } else {
        const J& a = q["args"];
        auto n = [&](size_t i) { return a[i].as_number(); };
        std::vector<perform::LineNote> r;
        if (fn == "triad_pair_line") r = G::triad_pair_line(int(n(0)), n(1), n(2), n(3), int(n(4)), int(n(5)));
        else if (fn == "superimposed") r = G::superimposed(int(n(0)), a[size_t(1)].as_string(), n(2), n(3), n(4), int(n(5)));
        else if (fn == "altered_run") r = G::altered_run(int(n(0)), n(1), n(2), n(3), int(n(4)));
        else if (fn == "sweep") r = G::sweep(ints(a[size_t(0)]), n(1), n(2), n(3));
        else if (fn == "tapping") r = G::tapping(ints(a[size_t(0)]), int(n(1)), n(2), n(3), n(4), int(n(5)));
        else if (fn == "harp_harmonics") r = G::harp_harmonics(ints(a[size_t(0)]), n(1), n(2), n(3));
        else if (fn == "hybrid") r = G::hybrid(ints(a[size_t(0)]), n(1), n(2));
        else throw std::invalid_argument("unknown guitar fn " + fn);
        o["line"] = line_json(r);
    }
    return J(std::move(o));
}


// {"kind": "idioms", "fn": ..., "profile": id, "bpm", "cx", "seed", "notes": [[b, d, p, v]...], "pitches": [...],
//  "range": [lo, hi], "tune", "tonic", "steps": [scale steps], "chords": [[start, root]...], "phrase_ends": [...],
//  "chord_starts": [...], "sings", "style", "seed_of": base (seed_of(b) = base + int(b * 1000)),
//  "gaps_ok_after": x (gaps_ok(b) = b >= x), "score": {...}}
J idioms_req(const J& q) {
    namespace I = perform::idioms;
    const std::string fn = str_or(q, "fn", "");
    const double bpm = q.has("bpm") && q["bpm"].is_number() ? q["bpm"].as_number() : 120.0;
    const double cx = q.has("cx") && q["cx"].is_number() ? q["cx"].as_number() : 0.5;
    const std::string pid = str_or(q, "profile", "piano");
    const I::Profile* prp = I::find_profile(pid);
    if (!prp && fn != "describe") throw std::invalid_argument("no instrument profile '" + pid + "'");
    const I::Profile& pr = prp ? *prp : I::profiles().front();
    PyRandom rng(to_i(q["seed"], 1));
    std::vector<perform::Note> notes;
    if (q.has("notes"))
        for (const J& n : q["notes"].as_array())
            notes.push_back({n[size_t(0)].as_number(), n[size_t(1)].as_number(), int(n[size_t(2)].as_number()),
                             int(n[size_t(3)].as_number())});
    const int tonic = int(to_i(q["tonic"], 0));
    std::set<int> scale;
    if (q.has("steps"))
        for (const J& s : q["steps"].as_array()) scale.insert(perform::pymod(tonic + int(s.as_number()), 12));
    std::vector<std::pair<double, int>> chords;
    if (q.has("chords"))
        for (const J& c : q["chords"].as_array()) chords.emplace_back(c[size_t(0)].as_number(), int(c[size_t(1)].as_number()));
    auto pcs_at = [&scale, &chords](double b) {
        // the scale, plus the sounding chord root's pitch class (so the answer moves with the harmony)
        std::set<int> s = scale;
        for (auto it = chords.rbegin(); it != chords.rend(); ++it)
            if (it->first <= b + 1e-6) {
                s.insert(perform::pymod(it->second, 12));
                break;
            }
        return s;
    };
    auto root_at = [&chords](double b) -> std::optional<int> {
        for (auto it = chords.rbegin(); it != chords.rend(); ++it)
            if (it->first <= b + 1e-6) return it->second;
        return std::nullopt;
    };
    auto doubles = [&q](const char* k) {
        std::vector<double> v;
        if (q.has(k))
            for (const J& x : q[k].as_array()) v.push_back(x.as_number());
        return v;
    };
    auto notes_out = [](const std::vector<perform::Note>& v) { return notes_json(v); };
    J::Object o;
    o["ok"] = true;
    if (fn == "ladder") {
        J::Object l;
        for (const auto& [name, r] : I::ladder(pr, bpm))
            l[name] = r == I::Rung::Sustained ? J("sustained") : r == I::Rung::Burst ? J("burst") : J();
        o["ladder"] = std::move(l);
        o["finest"] = I::finest(pr, bpm);
        o["finest_burst"] = I::finest(pr, bpm, true);
        J::Array fl;
        for (const auto& s : I::flow(pr, bpm, q.has("length") ? q["length"].as_number() : 4.0, cx, rng)) {
            J::Array r;
            r.emplace_back(s.start);
            r.emplace_back(s.length);
            r.emplace_back(s.unit);
            fl.emplace_back(std::move(r));
        }
        o["flow"] = std::move(fl);
    } else if (fn == "limit_chord") {
        std::vector<int> ps = ints(q["pitches"]);
        J::Array a, g, b, h;
        for (int x : I::limit_chord(ps, pr)) a.emplace_back(x);
        for (int x : I::guitar_voicing(ps)) g.emplace_back(x);
        for (int x : I::bowed_stop(ps, {55, 62, 69, 76})) b.emplace_back(x);
        for (int x : I::hand_reach(ps, pr)) h.emplace_back(x);
        o["limit"] = std::move(a);
        o["guitar"] = std::move(g);
        o["bowed"] = std::move(b);
        o["hands"] = std::move(h);
    } else if (fn == "playable") {
        std::optional<std::pair<int, int>> range;
        if (q.has("range")) range = std::make_pair(int(q["range"][size_t(0)].as_number()), int(q["range"][size_t(1)].as_number()));
        const auto res = I::playable(notes, pr, bpm, range, q.has("tune") && q["tune"].as_bool());
        o["notes"] = notes_out(res.first);
        o["report"] = I::report_json(res.second);
    } else if (fn == "line") {
        I::LineOptions opt;
        opt.sings = q.has("sings") && q["sings"].as_bool();
        opt.style = str_or(q, "style", "");
        if (q.has("seed_of")) {
            const int64_t base = to_i(q["seed_of"]);
            opt.seed_of = [base](double b) { return base + int64_t(b * 1000); };
        }
        if (q.has("gaps_ok_after")) {
            const double x = q["gaps_ok_after"].as_number();
            opt.gaps_ok = [x](double b) { return b >= x; };
        }
        const auto res = I::embellish_line(notes, pr, bpm, cx, pcs_at, rng, opt);
        o["notes"] = notes_out(res.first);
        o["report"] = I::report_json(res.second);
    } else if (fn == "chords") {
        const auto res = I::embellish_chords(notes, pr, bpm, cx, doubles("chord_starts"), rng);
        o["notes"] = notes_out(res.first);
        o["report"] = I::report_json(res.second);
    } else if (fn == "bass") {
        const auto res = I::embellish_bass(notes, pr, bpm, cx, doubles("chord_starts"), root_at, pcs_at, rng,
                                           doubles("phrase_ends"));
        o["notes"] = notes_out(res.first);
        o["report"] = I::report_json(res.second);
    } else if (fn == "arp") {
        const auto res = I::embellish_arp(notes, pr, bpm, cx, rng);
        o["notes"] = notes_out(res.first);
        o["report"] = I::report_json(res.second);
    } else if (fn == "pad") {
        const auto res = I::suspend_pad(notes, cx, pcs_at, rng);
        o["notes"] = notes_out(res.first);
        o["report"] = I::report_json(res.second);
    } else if (fn == "describe") {
        o["describe"] = I::describe(str_or(q, "profile", "piano"), bpm);
    } else if (fn == "check_score") {
        o["check"] = I::check_score(q["score"]);
    } else {
        throw std::invalid_argument("unknown idioms fn '" + fn + "'");
    }
    return J(std::move(o));
}


// {"kind": "arrange", "fn": "energy_map", "score", "family"} | {"fn": "lyric_form", "text", "sheet", "seconds"} |
// {"fn": "channels", "parts": [[name, channel|null, n_notes]...], "dropped": [...]}
J arrange_req(const J& q) {
    const std::string fn = str_or(q, "fn", "");
    J::Object o;
    o["ok"] = true;
    if (fn == "energy_map") {
        J score = q["score"];
        o["done"] = compose::energy_map::apply(score, str_or(q, "family", ""));
        o["score"] = std::move(score);
    } else if (fn == "lyric_form") {
        const std::string text = str_or(q, "text", "");
        std::optional<double> secs;
        if (q["seconds"].is_number()) secs = q["seconds"].as_number();
        auto [sections, note] = compose::lyric_form::form(text, q["sheet"], secs);
        o["sections"] = std::move(sections);
        o["note"] = note;
        J::Array bl;
        for (const auto& b : compose::lyric_form::blocks(text)) {
            J::Array r;
            r.emplace_back(b.kind);
            r.emplace_back(b.lines);
            bl.emplace_back(std::move(r));
        }
        o["blocks"] = std::move(bl);
        o["sings_outro"] = compose::lyric_form::sings_outro(text);
    } else if (fn == "channels") {
        std::vector<compose::channels::Part> parts;
        for (const J& p : q["parts"].as_array()) {
            compose::channels::Part x;
            x.name = p[size_t(0)].as_string();
            if (p[size_t(1)].is_number()) x.channel = int(p[size_t(1)].as_number());
            x.notes = size_t(p[size_t(2)].as_number());
            parts.push_back(x);
        }
        std::vector<std::string> dropped;
        for (const J& d : q["dropped"].as_array()) dropped.push_back(d.as_string());
        J::Array mv, ps, dr;
        for (const auto& [a, b] : compose::channels::reclaim(parts, &dropped)) {
            J::Array r;
            r.emplace_back(a);
            r.emplace_back(b);
            mv.emplace_back(std::move(r));
        }
        for (const auto& p : parts) {
            J::Array r;
            r.emplace_back(p.name);
            if (p.channel) r.emplace_back(*p.channel);
            else r.emplace_back(nullptr);
            ps.emplace_back(std::move(r));
        }
        for (const auto& d : dropped) dr.emplace_back(d);
        o["moved"] = std::move(mv);
        o["parts"] = std::move(ps);
        o["dropped"] = std::move(dr);
    } else {
        throw std::invalid_argument("unknown arrange fn '" + fn + "'");
    }
    return J(std::move(o));
}

}  // namespace

int main() {
    std::ios::sync_with_stdio(false);
    for (std::string line; std::getline(std::cin, line);) {
        if (line.empty()) continue;
        J out;
        try {
            const J q = J::parse(line);
            const std::string kind = q["kind"].as_string();
            if (kind == "drums")
                out = drums(q);
            else if (kind == "guitar")
                out = guitar(q);
            else if (kind == "forms")
                out = forms_req(q);
            else if (kind == "piano")
                out = piano_req(q);
            else if (kind == "idioms")
                out = idioms_req(q);
            else if (kind == "arrange")
                out = arrange_req(q);
            else
                throw std::invalid_argument("unknown kind '" + kind + "'");
        } catch (const std::exception& e) {
            J::Object o;
            o["ok"] = false;
            o["error"] = std::string(e.what());
            out = J(std::move(o));
        }
        std::cout << out.dump() << "\n";
    }
    return 0;
}
