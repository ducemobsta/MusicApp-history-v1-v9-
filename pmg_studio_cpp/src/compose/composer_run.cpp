// The composer's pipeline driver, the score's state as JSON (for the parity harness) and the PMG_DataCenter reader.
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <stdexcept>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"

namespace pmg::compose {

namespace fs = std::filesystem;

namespace {
const char* const STAGES[] = {"harmony", "drumplan", "melody", "pad", "bass", "comp", "arp", "counter", "drums", "sub", "fx",
                              "hits", "leads", "colours", "orch", "perform", "vary", "structure", "stops", "finish",
                              "modulate", "playable", "ep_floor", "choke", "reclaim"};

bool genre_name_ok(const std::string& g) {   // ^[a-z][a-z0-9_]{0,39}$
    if (g.empty() || g.size() > 40 || !(g[0] >= 'a' && g[0] <= 'z')) return false;
    return std::all_of(g.begin(), g.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

std::string read_small(const fs::path& p, uintmax_t limit) {
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) throw ComposerError("missing file: " + p.filename().string());
    if (fs::file_size(p, ec) > limit) throw ComposerError("oversized file: " + p.filename().string());
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool safe_relative(const std::string& rel) {
    fs::path p(rel);
    if (p.is_absolute() || rel.empty()) return false;
    for (const auto& part : p)
        if (part == "..") return false;
    return true;
}

// (built element by element: GCC 13 -O2 gives a false -Warray-bounds on an initializer list of JsonValue)
JsonValue note_json(const Note& n) {
    JsonValue::Array a;
    a.reserve(4);
    a.emplace_back(n.beat);
    a.emplace_back(n.dur);
    a.emplace_back(n.pitch);
    a.emplace_back(n.vel);
    return JsonValue(std::move(a));
}
}  // namespace

// -- PMG_DataCenter -------------------------------------------------------------------------------------------
DataCenter DataCenter::find(const std::string& start) {
    std::error_code ec;
    fs::path p = fs::weakly_canonical(fs::path(start), ec);
    if (ec) throw ComposerError("PMG_DataCenter: bad start folder");
    std::vector<fs::path> cands = {p, p / "PMG_DataCenter"};
    for (fs::path q = p.parent_path(); !q.empty(); q = q.parent_path()) {
        cands.push_back(q / "PMG_DataCenter");
        if (q == q.root_path()) break;
    }
    for (const auto& cand : cands) {
        fs::path marker = cand / "pmg_paths.json";
        if (!fs::is_regular_file(marker, ec)) continue;
        JsonValue meta = JsonValue::parse(read_small(marker, 1 << 20));
        if (!meta.is_object() || !meta.has("schema") || meta["schema"].as_string("") != "pmg.paths/1")
            throw ComposerError("pmg_paths.json: unexpected schema");
        const JsonValue& layout = meta["layout"];
        if (!layout.is_object() || !layout.has("generation_spec") || !layout["generation_spec"].is_string())
            throw ComposerError("pmg_paths.json: no generation_spec layout");
        std::string rel = layout["generation_spec"].as_string();
        if (!safe_relative(rel)) throw ComposerError("layout[generation_spec] must be relative without '..'");
        DataCenter dc;
        dc.root_ = cand.string();
        dc.spec_dir_ = (cand / rel).string();
        return dc;
    }
    throw ComposerError("no PMG_DataCenter/pmg_paths.json at or above the start folder");
}

JsonValue DataCenter::genre_spec(const std::string& genre) const {
    if (!genre_name_ok(genre)) throw ComposerError("bad genre name");
    JsonValue gs = JsonValue::parse(read_small(fs::path(spec_dir_) / "genres" / (genre + ".json"), 2000000));
    if (!gs.is_object()) throw ComposerError("genre spec is not an object: " + genre);
    return gs;
}

std::vector<std::string> DataCenter::genres() const {
    JsonValue idx = JsonValue::parse(read_small(fs::path(spec_dir_) / "index.json", 8 << 20));
    std::vector<std::string> out;
    if (idx.is_object() && idx.has("genres") && idx["genres"].is_array())
        for (const auto& g : idx["genres"].as_array())
            if (g.is_string() && genre_name_ok(g.as_string())) out.push_back(g.as_string());
    return out;
}

// -- the pipeline -----------------------------------------------------------------------------------------------
JsonValue Composer::run_until(const std::string& stage) {
    bool known = std::any_of(std::begin(STAGES), std::end(STAGES), [&](const char* s) { return stage == s; });
    if (!known) throw ComposerError("unknown composer stage: " + stage);
    for (const char* s : STAGES) {
        std::string st = s;
        if (st == "harmony") {
            plan_harmony();
        } else if (st == "drumplan") {
            if (drum_family && !drum_plan) {
                std::vector<perform::drums::Section> secs;
                for (const auto& x : sections) secs.push_back({x.name, x.bars, x.start, x.energy, x.occ});
                drum_plan = std::make_unique<perform::drums::DrumPlan>(perform::drums::plan(
                    *drum_family, secs, bpm, cx, seed, [this](double b) { return static_cast<double>(energy_at(b)); }));
            }
        } else if (st == "melody") {
            compose_melody();
        } else if (st == "pad") {
            compose_pad();
        } else if (st == "bass") {
            compose_bass();
        } else if (st == "comp") {
            compose_comp();
        } else if (st == "arp") {
            compose_arp();
        } else if (st == "counter") {
            compose_counter();
        } else if (st == "drums") {
            compose_drums();
        } else if (st == "sub") {
            compose_sub();
        } else if (st == "fx") {
            compose_fx();
        } else if (st == "hits") {
            compose_hits();
        } else if (st == "leads") {
            section_leads();
        } else if (st == "colours") {
            if (!colours.empty()) compose_colours();
        } else if (st == "orch") {
            orch_report = orch::orchestrate(*this);
        } else if (st == "perform") {
            perform();
        } else if (st == "vary") {
            vary_repeats();
        } else if (st == "structure") {
            apply_structure();
        } else if (st == "stops") {
            plan_stops();
            apply_stops();
        } else if (st == "finish") {
            finish();
        } else if (st == "modulate") {
            modulate_final_chorus();
        } else if (st == "playable") {
            make_playable();
        } else if (st == "ep_floor") {
            ep_floor();
        } else if (st == "choke") {
            choke_backbeat();
        } else if (st == "reclaim") {
            reclaim();
        }
        stages_.push_back(st);
        if (st == stage) break;
    }
    return state_json();
}

JsonValue Composer::state_json() const {
    JsonValue::Object o;
    const JsonValue& keys = table("pmg.KEYS");
    JsonValue::Array ch;
    for (const auto& c : chords) {
        int up = modulated_from && c.start >= *modulated_from - 1e-6 ? 2 : 0;
        JsonValue::Object ci;
        ci["beat"] = JsonValue(c.start);
        ci["beats"] = JsonValue(c.end - c.start);
        ci["degree"] = JsonValue(c.degree);
        ci["spec"] = c.spec ? JsonValue(*c.spec) : JsonValue();
        ci["root"] = keys[static_cast<size_t>(py::mod(tonic + c.root + up, 12))];
        std::vector<int> pcs;
        for (int x : c.pcs) pcs.push_back(py::mod(x + up, 12));
        std::sort(pcs.begin(), pcs.end());
        JsonValue::Array pa;
        for (int x : pcs) pa.emplace_back(x);
        ci["pcs"] = JsonValue(std::move(pa));
        std::set<int> sc;
        for (int x : c.cscale) sc.insert(py::mod(tonic + x + up, 12));
        JsonValue::Array sa;
        for (int x : sc) sa.emplace_back(x);
        ci["scale"] = JsonValue(std::move(sa));
        ch.emplace_back(std::move(ci));
    }
    o["chords"] = JsonValue(std::move(ch));
    JsonValue::Array secs;
    for (const auto& s : sections) {
        JsonValue::Object so = s.marks.as_object();
        so["name"] = JsonValue(s.name);
        so["bars"] = JsonValue(s.bars);
        so["energy"] = JsonValue(s.energy);
        so["melody"] = JsonValue(s.melody);
        so["start"] = JsonValue(s.start);
        so["occ"] = JsonValue(s.occ);
        so["ramp"] = s.ramp ? JsonValue(JsonValue::Array{JsonValue(s.ramp->first), JsonValue(s.ramp->second)}) : JsonValue();
        secs.emplace_back(std::move(so));
    }
    o["sections"] = JsonValue(std::move(secs));
    JsonValue::Object pk;
    for (const auto& r : pick_order) {
        const auto& p = picks.at(r);
        if (!p) {
            pk[r] = JsonValue();
            continue;
        }
        JsonValue::Object x;
        x["kind"] = JsonValue(p->kind);
        x["bank"] = JsonValue(p->bank);
        x["program"] = JsonValue(p->program);
        x["name"] = JsonValue(p->name);
        pk[r] = JsonValue(std::move(x));
    }
    o["picks"] = JsonValue(std::move(pk));
    JsonValue::Object ps;
    for (const auto& [r, p] : parts) {
        JsonValue::Object x;
        x["channel"] = p.channel ? JsonValue(*p.channel) : JsonValue();
        x["program"] = JsonValue(p.program);
        x["bank"] = JsonValue(p.bank);
        JsonValue::Array ns;
        for (const auto& n : p.notes) ns.push_back(note_json(n));
        x["notes"] = JsonValue(std::move(ns));
        JsonValue::Array cs;
        for (const auto& e : p.cc)
            cs.emplace_back(JsonValue::Array{JsonValue(static_cast<double>(e.tick)), JsonValue(e.cc), JsonValue(e.value)});
        x["cc"] = JsonValue(std::move(cs));
        x["kit"] = JsonValue(p.kit);
        JsonValue::Array pbs;
        for (const auto& e : p.pb) pbs.emplace_back(JsonValue::Array{JsonValue(static_cast<double>(e.tick)), JsonValue(e.value)});
        x["pb"] = JsonValue(std::move(pbs));
        ps[r] = JsonValue(std::move(x));
    }
    o["parts"] = JsonValue(std::move(ps));
    o["anchor"] = JsonValue(anchor);
    o["swing"] = JsonValue(swing);
    o["sevenths"] = JsonValue(sevenths);
    o["complexity"] = JsonValue(complexity);
    o["trap_bass"] = JsonValue(trap_bass());
    JsonValue::Object bd;
    for (const auto& [r, v] : bend) bd[r] = JsonValue(v);
    o["bend"] = JsonValue(std::move(bd));
    JsonValue::Array dr;
    for (const auto& r : dropped) dr.emplace_back(r);
    o["dropped"] = JsonValue(std::move(dr));
    o["kit_name"] = kit_name ? JsonValue(*kit_name) : JsonValue();
    o["drum_family"] = drum_family ? JsonValue(*drum_family) : JsonValue();
    return JsonValue(std::move(o));
}

}  // namespace pmg::compose
