// studio_check: JSON-lines harness for the studio-core ports (techniques, feel, palette). One request per line on
// stdin, one JSON answer per line on stdout; a bad request answers {"ok": false, "error": ...} and the run goes on.
// Used by notes/studio_parity.py to compare against the original Python studio.
#include <algorithm>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

#include "pmg/compose/composer.h"
#include "pmg/json.h"
#include "pmg/studio/feel.h"
#include "pmg/studio/palette.h"
#include "pmg/studio/selector.h"

using J = pmg::JsonValue;
namespace S = pmg::studio;
namespace PAL = pmg::studio::palette;

namespace {

long long to_i(const J& v) {
    const double x = v.as_number();
    if (!(x > -9e15 && x < 9e15)) throw std::invalid_argument("integer out of range");
    return (long long)x;
}

std::string str_or(const J& q, const char* k, const std::string& def = "") {
    return q.has(k) && q[k].is_string() ? q[k].as_string() : def;
}

J techniques_req(const J& q) {
    pmg::PyRandom rng(to_i(q["seed"]));
    const int energy = int(to_i(q["energy"]));
    J::Object o;
    o["roll_chance"] = S::techniques::roll_chance(energy);
    J::Array roll, snap;
    for (const auto& h : S::techniques::hat_roll(rng, energy)) {
        J::Array a;
        a.emplace_back(h.offset);
        a.emplace_back(double(h.vel));
        roll.emplace_back(std::move(a));
    }
    for (const auto& h : S::techniques::snap(rng)) {
        J::Array a;
        a.emplace_back(h.voice);
        a.emplace_back(h.offset);
        a.emplace_back(double(h.vel));
        snap.emplace_back(std::move(a));
    }
    o["hat_roll"] = std::move(roll);
    o["snap"] = std::move(snap);
    return J(std::move(o));
}

J feel_req(const J& q) {
    const S::Feel f(q["group"].as_string(), q["bpm"].as_number(), to_i(q["seed"]), str_or(q, "drum_style"));
    std::vector<S::BeatNote> notes;
    for (const auto& n : q["notes"].as_array()) {
        const auto& a = n.as_array();
        if (a.size() != 4) throw std::invalid_argument("note must be [beat, dur, pitch, vel]");
        notes.push_back({a[0].as_number(), a[1].as_number(), int(to_i(a[2])), a[3].as_number()});
    }
    J::Object o;
    o["describe"] = J::parse(f.describe_json());
    J::Array placed;
    for (const auto& t : f.place(q["role"].as_string(), notes, int(to_i(q["program"])), str_or(q, "art"))) {
        J::Array a;
        a.emplace_back(double(t.start));
        a.emplace_back(double(t.dur));
        a.emplace_back(double(t.pitch));
        a.emplace_back(double(t.vel));
        placed.emplace_back(std::move(a));
    }
    o["place"] = std::move(placed);
    std::vector<double> chords;
    for (const auto& c : q["chords"].as_array()) chords.push_back(c.as_number());
    std::vector<S::Stop> stops;
    for (const auto& s : q["stops"].as_array()) {
        const auto& a = s.as_array();
        if (a.size() != 3) throw std::invalid_argument("stop must be [start, resume, what]");
        stops.push_back({a[0].as_number(), a[1].as_number(), a[2].as_string("")});
    }
    J::Array ped;
    for (const auto& e : f.pedal(chords, stops, q["end"].as_number(), q["loop"].as_bool())) {
        J::Array a;
        a.emplace_back(double(e.tick));
        a.emplace_back(double(e.cc));
        a.emplace_back(double(e.value));
        ped.emplace_back(std::move(a));
    }
    o["pedal"] = std::move(ped);
    J::Array warps;
    for (const auto& b : q["warp"].as_array()) warps.emplace_back(f.warp(b.as_number(), f.share()));
    o["warp"] = std::move(warps);
    return J(std::move(o));
}

// GCC 13 -O2 reports a false -Wmaybe-uninitialized when a null JsonValue is moved into a container in inlined
// code; building it out of line avoids that.
[[gnu::noinline]] J num_or_null(const std::optional<double>& v) { return v ? J(*v) : J(nullptr); }

J pick_json(const std::optional<PAL::Pick>& p) {
    if (!p) return J();
    J::Object o;
    o["kind"] = p->kind;
    o["bank"] = double(p->bank);
    o["program"] = double(p->program);
    o["name"] = p->name;
    J::Array r;
    r.emplace_back(double(p->lo));
    r.emplace_back(double(p->hi));
    o["range"] = std::move(r);
    o["art"] = p->art;
    return J(std::move(o));
}

J weighted_json(const PAL::Weighted& w) {
    J::Array a;
    for (const auto& kw : w) {
        J::Array e;
        e.emplace_back(kw.first);
        e.emplace_back(kw.second);
        a.emplace_back(std::move(e));
    }
    return J(std::move(a));
}

PAL::SoundInfo sound_of(const J& s) {
    PAL::SoundInfo si;
    for (const auto& p : s["presets"].as_array()) {
        const auto& a = p.as_array();
        if (a.size() != 3) throw std::invalid_argument("preset must be [bank, program, name]");
        si.presets.push_back({int(to_i(a[0])), int(to_i(a[1])), a[2].as_string()});
    }
    if (s.has("loud"))
        for (const auto& kv : s["loud"].as_object()) si.melodic_loudness[kv.first] = kv.second.as_number();
    if (s.has("catalog"))
        for (const auto& c : s["catalog"].as_array()) {
            const auto& a = c.as_array();
            si.catalog[{int(to_i(a[0])), int(to_i(a[1]))}] = a[2].as_string();
        }
    if (s.has("preferred"))
        for (const auto& c : s["preferred"].as_array())
            si.preferred.insert({int(to_i(c.as_array().at(0))), int(to_i(c.as_array().at(1)))});
    if (s.has("usage")) {
        auto counts = std::make_shared<std::map<std::string, double>>();
        for (const auto& kv : s["usage"].as_object()) (*counts)[kv.first] = kv.second.as_number();
        si.usage = [counts](const std::string& k) {
            auto it = counts->find(k);
            return 1.0 / (1.0 + (it == counts->end() ? 0.0 : it->second));
        };
    }
    if (s.has("manifest"))
        for (const auto& kv : s["manifest"].as_object()) {
            PAL::BankFit bf;
            bf.is_sfx = kv.second["is_sfx"].as_bool(false);
            if (kv.second.has("genre_fit"))
                for (const auto& g : kv.second["genre_fit"].as_object())
                    bf.genre_fit.emplace_back(g.first, g.second.as_number());
            si.manifest[kv.first] = std::move(bf);
        }
    return si;
}

PAL::Band band_of(const J& q) {
    PAL::Band band;
    if (q.has("band"))
        for (const auto& b : q["band"].as_array()) band.emplace_back(b.as_array().at(0).as_string(),
                                                                       b.as_array().at(1).as_string());
    return band;
}

J palette_req(const J& q) {
    const std::string fn = q["fn"].as_string();
    J::Object o;
    if (fn == "static") {
        const std::string genre = q["genre"].as_string(), role = q["role"].as_string();
        o["group"] = PAL::group_of(genre);
        o["pool"] = weighted_json(PAL::pool(genre, role));
        J::Array rk;
        for (const auto& k : PAL::role_kinds(role)) rk.emplace_back(k);
        o["role_kinds"] = std::move(rk);
        o["fits"] = PAL::fits(genre, role, str_or(q, "name"));
        return J(std::move(o));
    }
    if (fn == "name") {
        const std::string n = q["name"].as_string();
        const auto k = pmg::studio::selector::kind_of_name(n);
        if (k)
            o["kind"] = *k;
        else
            o["kind"] = J();
        std::vector<std::string> tags = pmg::studio::selector::tags_of(n);
        std::sort(tags.begin(), tags.end());
        J::Array t;
        for (const auto& x : tags) t.emplace_back(x);
        o["tags"] = std::move(t);
        o["blocked"] = PAL::blocked(n);
        return J(std::move(o));
    }
    std::unique_ptr<PAL::SoundInfo> si;
    if (q.has("sound") && q["sound"].is_object()) si = std::make_unique<PAL::SoundInfo>(sound_of(q["sound"]));
    PAL::Palette pal(si.get(), q["require_level"].as_bool(true));
    std::set<std::string> avoid;
    if (q.has("avoid"))
        for (const auto& a : q["avoid"].as_array()) avoid.insert(a.as_string());
    if (fn == "pick") {
        std::map<std::string, double> boost;
        if (q.has("boost"))
            for (const auto& kv : q["boost"].as_object()) boost[kv.first] = kv.second.as_number();
        o["pick"] = pick_json(pal.pick(q["genre"].as_string(), q["role"].as_string(), to_i(q["seed"]),
                                       str_or(q, "prefer"), avoid, str_or(q, "mood"), boost, band_of(q)));
    } else if (fn == "slot") {
        PAL::Weighted kinds;
        for (const auto& kw : q["kinds"].as_array()) kinds.push_back({kw.as_array().at(0).as_string(),
                                                                       kw.as_array().at(1).as_number()});
        o["pick"] = pick_json(pal.pick_slot(q["genre"].as_string(), kinds, to_i(q["seed"]), q["salt"].as_string(),
                                            str_or(q, "mood"), avoid, band_of(q)));
    } else if (fn == "index") {
        const pmg::studio::selector::Index* ix = pal.index();
        if (!ix) {
            o["index"] = J();
        } else {
            J::Array es;
            for (const auto& e : ix->entries()) {
                J::Array a;
                a.emplace_back(e.key());
                a.emplace_back(e.kind);
                a.emplace_back(e.art);
                std::vector<std::string> tags = e.tags;
                std::sort(tags.begin(), tags.end());
                J::Array t;
                for (const auto& x : tags) t.emplace_back(x);
                a.emplace_back(std::move(t));
                a.push_back(num_or_null(e.level));
                es.emplace_back(std::move(a));
            }
            o["index"] = std::move(es);
            J::Object lv;
            for (const auto& k : PAL::kinds()) {
                lv[k.name] = num_or_null(ix->estimated_level(k.name));
            }
            o["levels"] = std::move(lv);
        }
    } else if (fn == "variants") {
        J::Object v;
        for (const auto& k : PAL::kinds()) {
            J::Array a;
            for (const auto& p : pal.variants_of(k.name)) a.emplace_back(std::to_string(p.bank) + ":" +
                                                                         std::to_string(p.program));
            v[k.name] = std::move(a);
        }
        o["variants"] = std::move(v);
    } else {
        throw std::invalid_argument("unknown palette fn '" + fn + "'");
    }
    return J(std::move(o));
}

// {"kind": "composer", "sheet": {...}, "gs": {...}, "seed", "loop", "energy_shift", "palette", "humanize",
//  "stage": "harmony" | "drumplan" | "melody" | "pad" | ...}: the composer's state after that stage
J composer_req(const J& q) {
    pmg::compose::ComposeOptions opt;
    opt.seed = q.has("seed") ? to_i(q["seed"]) : 1;
    opt.loop = q.has("loop") ? q["loop"].as_bool(true) : true;
    opt.energy_shift = q.has("energy_shift") ? static_cast<int>(to_i(q["energy_shift"])) : 0;
    opt.palette = q.has("palette") ? q["palette"].as_bool(true) : true;
    opt.humanize = q.has("humanize") ? q["humanize"].as_bool(true) : true;
    pmg::compose::Composer c(q["sheet"], q["gs"], opt);
    const std::string stage = q["stage"].as_string();
    J st = stage == "score" ? c.run() : c.run_until(stage);
    J::Object o;
    o["ok"] = true;
    if (q.has("midi") && stage == "score") {   // the score's MIDI bytes, as hex (composer.write_score parity)
        const std::string m = pmg::compose::score_midi(st, static_cast<int>(to_i(q["midi"]["passes"])),
                                                       q["midi"]["tail"].as_number());
        static const char* hx = "0123456789abcdef";
        std::string h;
        h.reserve(m.size() * 2);
        for (unsigned char c : m) {
            h.push_back(hx[c >> 4]);
            h.push_back(hx[c & 15]);
        }
        o["midi"] = J(h);
    }
    o["state"] = std::move(st);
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
            if (kind == "techniques")
                out = techniques_req(q);
            else if (kind == "feel")
                out = feel_req(q);
            else if (kind == "palette")
                out = palette_req(q);
            else if (kind == "composer")
                out = composer_req(q);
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
