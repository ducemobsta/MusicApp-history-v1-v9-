// The composer's whole piece and its score (port of composer.py: run, _bend_ticks, _glide, _room_expression,
// reference_voice, band_report, sounds_used, layer_kick, velocity_trim, compose()).
#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <string>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"

namespace pmg::compose {

namespace {
using studio::TickNote;
const long long TPB = studio::TPB;

std::vector<std::pair<long long, double>> glide(long long t0, double length, double a, double b, int steps = 6) {
    long long len = std::max(1LL, static_cast<long long>(length));
    std::vector<std::pair<long long, double>> out;
    for (int k = 0; k <= steps; ++k) {
        const double f = static_cast<double>(k) / steps;
        out.emplace_back(t0 + static_cast<long long>(py::round0(static_cast<double>(len * k) / steps)),
                         a + (b - a) * (1 - (1 - f) * (1 - f)));
    }
    return out;
}

std::vector<TickNote> layer_kick(const std::vector<TickNote>& notes) {
    std::set<std::pair<long long, int>> have;
    for (const auto& n : notes)
        if (n.pitch == 35 || n.pitch == 36) have.insert({n.start, n.pitch});
    std::vector<TickNote> out = notes;
    for (const auto& n : notes)
        if (n.pitch == 35 || n.pitch == 36) {
            int other = 71 - n.pitch;
            if (!have.count({n.start, other})) out.push_back({n.start, n.dur, other, std::max(1, static_cast<int>(n.vel * 0.8))});
        }
    std::sort(out.begin(), out.end(), [](const TickNote& a, const TickNote& b) {
        return std::tie(a.start, a.dur, a.pitch, a.vel) < std::tie(b.start, b.dur, b.pitch, b.vel);
    });
    return out;
}

double velocity_trim(const std::vector<Note>& before, const std::vector<Note>& after) {
    double num = 0, den = 0;
    for (size_t i = 0; i < std::min(before.size(), after.size()); ++i) {
        int v0 = before[i].vel, v1 = after[i].vel;
        if (v0 > 0 && v1 > 0) {
            double w = std::pow(v1 / 127.0, 4);
            num += w * std::log10(static_cast<double>(v1) / v0);
            den += w;
        }
    }
    return den ? std::pow(10.0, num / den) : 1.0;
}

int clampi(double x, int lo, int hi) { return static_cast<int>(std::clamp(x, static_cast<double>(lo), static_cast<double>(hi))); }

const JsonValue* fam_get(const char* tab, const std::string& family, const std::string& role) {
    const JsonValue* f = od_get(table(tab), family);
    return f ? od_get(*f, role) : nullptr;
}

std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    size_t pos = 0;
    while (true) {
        size_t i = s.find(sep, pos);
        out.push_back(s.substr(pos, i == std::string::npos ? std::string::npos : i - pos));
        if (i == std::string::npos) break;
        pos = i + 1;
    }
    return out;
}

JsonValue arr(std::initializer_list<JsonValue> xs) { return JsonValue(JsonValue::Array(xs)); }
}  // namespace

std::vector<PB> Composer::bend_ticks(std::vector<TickNote> notes, const std::string& style) const {
    const double unit = 8191.0 / 12.0;
    const double spt = 60.0 / bpm / TPB;
    std::sort(notes.begin(), notes.end(), [](const TickNote& a, const TickNote& b) {
        return std::tie(a.start, a.dur, a.pitch, a.vel) < std::tie(b.start, b.dur, b.pitch, b.vel);
    });
    std::vector<std::pair<double, double>> pts = {{0.0, 0.0}};
    for (size_t i = 0; i < notes.size(); ++i) {
        const long long st = notes[i].start, du = notes[i].dur;
        const int p = notes[i].pitch;
        const TickNote* prev = i ? &notes[i - 1] : nullptr;
        const long long nxt = i + 1 < notes.size() ? notes[i + 1].start : st + du + TPB;
        const long long end = std::min(st + du, nxt);
        const long long gap = prev ? st - (prev->start + prev->dur) : 0;
        auto r = studio::salted_rng(seed, "bend-" + style + "-" + std::to_string(st) + "-" + std::to_string(p));
        std::vector<std::pair<double, double>> mine;
        auto push_glide = [&](const std::vector<std::pair<long long, double>>& g, size_t from = 0) {
            for (size_t k = from; k < g.size(); ++k) mine.emplace_back(static_cast<double>(g[k].first), g[k].second);
        };
        if (style.rfind("808", 0) == 0 || style.rfind("sub", 0) == 0 || style.rfind("drag", 0) == 0) {
            auto parts_ = split(style, '|');
            std::vector<std::string> opts(parts_.begin() + 1, parts_.end());
            if (style.rfind("drag", 0) == 0) opts.push_back("drag");
            bool slow = std::find(opts.begin(), opts.end(), "drag") != opts.end();
            double reach = TPB * (slow ? 0.6 : 1.0);
            bool noglide = std::find(opts.begin(), opts.end(), "noglide") != opts.end();
            if (!noglide && prev && prev->pitch != p && gap < reach && std::abs(prev->pitch - p) <= 12)
                push_glide(glide(st, std::min((slow ? 0.26 : 0.16) / spt, du / 2.0), prev->pitch - p, 0.0));
            else
                mine.emplace_back(static_cast<double>(st), 0.0);
            std::string warble;
            for (const auto& o : opts)
                if (o.rfind("warble=", 0) == 0) {
                    warble = o.substr(7);
                    break;
                }
            double dur_s = (end - st) * spt;
            if (!warble.empty() && dur_s >= 0.35) {
                double rate = 6.0, depth = 0.5;
                if (warble == "slow") rate = 2.6, depth = 0.35;
                else if (warble == "deep") rate = 1.7, depth = 0.55;
                double t0 = std::max(mine.back().first, static_cast<double>(st + static_cast<long long>(0.12 / spt)));
                long long hop = std::max(1LL, static_cast<long long>(1.0 / rate / 10 / spt));
                for (double t = t0; t < end - static_cast<long long>(0.03 / spt); t += hop) {
                    double ph = 2 * M_PI * rate * (t - t0) * spt;
                    mine.emplace_back(t, depth * std::sin(ph) * std::min(1.0, (t - t0) * spt / 0.15));
                }
                mine.emplace_back(static_cast<double>(end), 0.0);
            }
            pts.insert(pts.end(), mine.begin(), mine.end());
            continue;
        }
        bool connected = prev && gap < TPB / 2 && std::abs(prev->pitch - p) > 0 && std::abs(prev->pitch - p) <= 5;
        if (connected && (style == "slide" || r.random() < 0.3)) {
            push_glide(glide(st, std::min((style == "slide" ? 0.14 : 0.08) / spt, du / 3.0), prev->pitch - p, 0.0));
        } else if (du * spt >= 0.45 && r.random() < (style == "blues" ? 0.45 : 0.25)) {
            double below = r.random() < 0.35 ? -1 : -2;
            push_glide(glide(st, std::min(0.17 / spt, du / 3.0), below, 0.0));
        } else {
            mine.emplace_back(static_cast<double>(st), 0.0);
        }
        double dur_s = (end - st) * spt;
        std::optional<long long> fall_at;
        if (style == "slide" && dur_s >= 0.5 && nxt - (st + du) >= TPB && r.random() < 0.5)
            fall_at = st + static_cast<long long>((end - st) * 0.8);
        if (dur_s >= 0.6) {
            double t0 = std::max(mine.back().first,
                                 static_cast<double>(st + std::max(static_cast<long long>(0.28 / spt), static_cast<long long>((end - st) * 0.35))));
            double rate = style == "slide" ? 5.6 : 5.0, depth = style == "slide" ? 0.3 : 0.25;
            long long stop = (fall_at && *fall_at ? *fall_at : end) - static_cast<long long>(0.04 / spt);
            long long hop = std::max(1LL, static_cast<long long>(1.0 / rate / 8 / spt));
            for (double t = t0; t < stop; t += hop) {
                double ph = 2 * M_PI * rate * (t - t0) * spt;
                double w = depth * (style == "slide" ? std::sin(ph) : 0.5 - 0.5 * std::cos(ph));
                mine.emplace_back(t, w * std::min(1.0, (t - t0) * spt / 0.3));
            }
        }
        if (fall_at) push_glide(glide(*fall_at, static_cast<double>(end - *fall_at), 0.0, -2.5), 1);
        pts.insert(pts.end(), mine.begin(), mine.end());
    }
    std::stable_sort(pts.begin(), pts.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::vector<PB> out;
    std::optional<int> last;
    for (auto [t, semis] : pts) {
        int v = static_cast<int>(std::clamp(py::round0(semis * unit), -8192.0, 8191.0));
        if (!last || v != *last) {
            out.push_back({static_cast<long long>(t), v});
            last = v;
        }
    }
    return out;
}

std::vector<CC> Composer::room_expression() const {
    if (loop) return {{0, 11, 100}};
    std::vector<CC> out;
    for (int i = 0; i < 5; ++i) out.push_back({static_cast<long long>(py::round0(i * 2.0 * TPB)), 11, static_cast<int>(30 + 70.0 * i / 4)});
    double last = (end_beat - 4.0) * TPB;
    for (int i = 0; i < 7; ++i) out.push_back({static_cast<long long>(py::round0(last + i * TPB)), 11, 100 - 15 * i});
    return out;
}

std::optional<std::pair<int, int>> Composer::reference_voice(const std::string& role) {
    if (!pal) return std::nullopt;
    auto it = picks.find(role);
    if (it == picks.end() || !it->second || (role == "lead" && bend.count("lead") && !bend["lead"].empty())) return std::nullopt;
    std::unique_ptr<studio::palette::Palette> hold = std::move(pal);   // the v4 band: no palette
    std::pair<int, int> out;
    try {
        out = (role == "pad" || role == "comp" || role == "bass") ? voice(role) : std::make_pair(0, program(role));
    } catch (...) {
        pal = std::move(hold);
        throw;
    }
    pal = std::move(hold);
    return out;
}

JsonValue Composer::band_report() const {
    JsonValue::Object out;
    for (const auto& r : pick_order) {
        const auto& pk = picks.at(r);
        auto pit = parts.find(r);
        if (!pk || pit == parts.end()) continue;
        const Part& pt = pit->second;
        JsonValue::Object x;
        if (pt.bank == pk->bank && pt.program == pk->program) {
            x["kind"] = JsonValue(pk->kind);
            x["preset"] = JsonValue(pk->name);
            x["bank"] = JsonValue(pk->bank);
            x["program"] = JsonValue(pk->program);
        } else {
            x["kind"] = JsonValue("colour");
            x["preset"] = JsonValue("GM " + std::to_string(pt.program));   // (no SoundBank: no preset names)
            x["bank"] = JsonValue(pt.bank);
            x["program"] = JsonValue(pt.program);
        }
        out[r] = JsonValue(std::move(x));
    }
    return JsonValue(std::move(out));
}

JsonValue Composer::run() {
    run_until("hits");   // harmony .. hits
    section_leads();
    if (!colours.empty()) compose_colours();
    orch_report = orch::orchestrate(*this);
    perform();
    vary_repeats();
    apply_structure();
    plan_stops();
    apply_stops();
    finish();
    modulate_final_chorus();
    make_playable();
    ep_floor();
    choke_backbeat();
    reclaim();

    const double spt = 60.0 / bpm / TPB;
    std::vector<std::string> order = {"drums", "brush", "sub", "bass", "pad", "pad2", "comp", "skank", "gtr_l", "gtr_r",
                                      "strings_chop", "strings_riff", "horns", "arp", "glock", "bells", "chops", "counter",
                                      "brass", "double", "harmony", "duel_l", "duel_r", "solo", "solo2"};
    for (const auto& s : orch::slots())
        if (in_ensemble(s.name)) order.push_back(s.name);
    for (const char* r : {"lead", "ambience", "rain", "riser", "revcym", "impact", "hits"}) order.push_back(r);
    const JsonValue& MIX = table("MIX");
    const JsonValue& COLOUR_MIX = table("COLOUR_MIX");
    const JsonValue& VEL_LIFT = table("VELOCITY_LIFT");
    const JsonValue& GAIN = table("SECTION_GAIN");
    JsonValue::Array tracks;
    std::vector<std::pair<std::string, bool>> track_meta;   // (name, kit) for sounds_used
    std::vector<std::tuple<int, int, std::string, int>> used;   // (bank, program, name, kit)
    for (const auto& role : order) {
        auto pit = parts.find(role);
        if (pit == parts.end()) continue;
        Part& p = pit->second;
        if (!p.channel) continue;
        if (p.notes.empty()) continue;   // (no hits layer without a SoundBank)
        if (allowed_roles && !allowed_roles->count(role)) continue;
        const orch::SlotDef* ens = in_ensemble(role) ? orch::slot(role) : nullptr;
        const JsonValue* cmix = od_get(COLOUR_MIX, role);
        bool colour = cmix || ens;
        int vol, pan, rev, cho;
        if (ens) {
            vol = 76;
            pan = clampi(py::round0(64 + 60 * ens->pan), 4, 124);
            rev = ens->rev;
            cho = 0;
        } else {
            const JsonValue* m = colour ? cmix : od_get(MIX, role);
            if (!m) throw ComposerError("no mix for part " + role);
            vol = (*m)[0].as_int();
            pan = (*m)[1].as_int();
            rev = (*m)[2].as_int();
            cho = (*m)[3].as_int();
        }
        if (const JsonValue* cap = fam_get("REVERB_CAP", family, role)) rev = std::min(rev, cap->as_int());
        double trim = 1.0;
        const JsonValue* lift = od_get(VEL_LIFT, role);
        if (lift || role == "drums") {
            std::vector<Note> lifted;
            for (const auto& n : p.notes) {
                double f;
                if (lift) {
                    f = lift->as_number();
                } else {
                    f = 1.0;
                    if (const JsonValue* kv = od_get(table("KIT_VOICE"), static_cast<double>(n.pitch)))
                        if (const JsonValue* dl = od_get(table("DRUM_LIFT"), kv->as_string())) f = dl->as_number();
                }
                lifted.push_back({n.beat, n.dur, n.pitch, clampi(py::round0(n.vel * f), 1, 127)});
            }
            trim = std::pow(velocity_trim(p.notes, lifted), role == "drums" ? table("KIT_RESPONSE").as_number() : 1.0);
            p.notes = lifted;
        }
        if (player_trim.count(role)) trim *= player_trim[role];
        if (!colour) {
            const JsonValue* mf = fam_get("MIX_FAMILY", family, role);
            vol = clampi(vol + (mf ? mf->as_int() : 0), 0, 127);
        }
        // (no SoundBank: no measured preset levels, so no loudness targets)
        if ((family == "orchestral" || family == "ambient") && role != "ambience" && role != "rain") rev = std::min(127, rev + 25);
        if (production.has("room") && production["room"].as_bool(false) && (role == "drums" || role == "brush")) rev = std::min(127, rev + 30);
        if (production.has("screwed") && production["screwed"].as_bool(false) && role != "ambience" && role != "rain") rev = std::min(127, rev + 18);
        if (production.has("width") && production["width"].as_string("") == "wide" && role != "bass" && role != "sub" &&
            role != "drums" && role != "lead")
            pan = clampi(py::round0(64 + (pan - 64) * 1.45), 4, 124);
        vol = clampi(py::round0(vol / trim), 1, 127);
        std::vector<CC> cc = {{0, 7, vol}, {0, 10, pan}, {0, 91, rev}, {0, 93, cho}};
        cc.insert(cc.end(), p.cc.begin(), p.cc.end());
        if (role == "ambience" || role == "rain") {
            auto re = room_expression();
            cc.insert(cc.end(), re.begin(), re.end());
        } else if (role != "riser" && role != "revcym" && role != "impact") {
            std::optional<int> last_v;
            for (int bar = 0; bar < total_bars; ++bar) {
                const Section& s = section_at(bar * 4.0);
                int e = energy_at(bar * 4.0);
                double v;
                if ((role == "pad" || role == "counter" || role == "double") && s.name == "build")
                    v = 70 + 50.0 * (bar - s.start + 1) / s.bars;
                else if (role == "lead" || role == "harmony")
                    v = 66 + 10 * e;
                else if (role == "pad" || role == "counter" || role == "double" || role == "brass")
                    v = 100 + 3 * e;
                else
                    v = std::min(127, 88 + 7 * e);
                int vi = clampi(py::round0(v * od_get(GAIN, static_cast<double>(e))->as_number()), 1, 127);
                auto tr = tremolo.find(role);
                if (tr != tremolo.end()) {
                    auto [rate, depth] = tr->second;
                    for (int k = 0; k < 16; ++k) {
                        long long t = bar * 4 * TPB + k * TPB / 4;
                        double w = 1.0 - depth * (0.5 - 0.5 * std::cos(2 * M_PI * rate * t * spt));
                        cc.push_back({t, 11, clampi(py::round0(vi * w), 1, 127)});
                    }
                    last_v.reset();
                    continue;
                }
                if (!last_v || vi != *last_v) {
                    cc.push_back({static_cast<long long>(bar) * 4 * TPB, 11, vi});
                    last_v = vi;
                }
            }
        }
        std::vector<TickNote> notes;
        bool drums = role == "drums";
        if (feel) {
            std::string art;
            if (pal) {
                auto it = picks.find(role);
                if (it != picks.end() && it->second) art = it->second->art;
            }
            std::vector<studio::BeatNote> bn;
            for (const auto& n : p.notes) bn.push_back({n.beat, n.dur, n.pitch, static_cast<double>(n.vel)});
            notes = feel->place(role, bn, p.program, art);
            if (loop) {
                long long end_t = static_cast<long long>(py::round0(end_beat * TPB));
                for (auto& n : notes) {
                    long long st = std::min(n.start, end_t - 10);
                    n.dur = std::max(10LL, std::min(n.dur, end_t - st));
                    n.start = st;
                }
            }
            if ((role == "comp" || role == "lead" || role == "pad" || role == "arp") && p.program <= 5 && !p.kit) {
                std::vector<studio::Stop> band;
                for (const auto& [a, z, what] : stops)
                    if (what == "band") band.push_back({a, z, what});
                std::vector<double> starts;
                for (const auto& c : chords) starts.push_back(c.start);
                for (const auto& e : feel->pedal(starts, band, end_beat, loop)) cc.push_back({e.tick, e.cc, e.value});
            }
        } else {
            std::vector<Note> sorted = p.notes;
            std::sort(sorted.begin(), sorted.end());
            for (const auto& n : sorted) {
                long long off = drums && std::fabs(py::mod(n.beat, 1.0)) < 1e-6 ? 0 : groove(n.beat);
                long long st = static_cast<long long>(py::round0(n.beat * TPB)) + off;
                long long du = std::max(10LL, static_cast<long long>(py::round0(n.dur * TPB)) - (drums ? 0 : off));
                notes.push_back({st, du, n.pitch, n.vel});
            }
        }
        if (drums && !p.brush) notes = layer_kick(notes);
        auto dg = drag.find(role);
        if (dg != drag.end()) {
            long long late = static_cast<long long>(py::round0(dg->second / spt));
            std::vector<TickNote> moved;
            long long end_t = static_cast<long long>(py::round0(end_beat * TPB));
            for (const auto& n : notes) {
                if (loop && !(n.start + late < end_t - 10)) continue;
                long long du = loop ? std::max(10LL, std::min(n.dur, end_t - n.start - late)) : n.dur;
                moved.push_back({n.start + late, du, n.pitch, n.vel});
            }
            notes = moved;
        }
        std::vector<PB> pb = p.pb;
        auto bd = bend.find(role);
        if (bd != bend.end()) {
            for (CC x : std::initializer_list<CC>{{0, 101, 0}, {0, 100, 0}, {0, 6, 12}, {0, 38, 0}, {0, 101, 127}, {0, 100, 127}})
                cc.push_back(x);
            auto more = bend_ticks(notes, bd->second);
            pb.insert(pb.end(), more.begin(), more.end());
        }
        JsonValue::Object tr;
        tr["name"] = JsonValue(role);
        tr["channel"] = JsonValue(*p.channel);
        tr["program"] = JsonValue(p.program);
        tr["bank"] = JsonValue(p.bank);
        JsonValue::Array na, ca, pa;
        for (const auto& n : notes)
            na.push_back(arr({JsonValue(static_cast<double>(n.start)), JsonValue(static_cast<double>(n.dur)), JsonValue(n.pitch), JsonValue(n.vel)}));
        for (const auto& c : cc) ca.push_back(arr({JsonValue(static_cast<double>(c.tick)), JsonValue(c.cc), JsonValue(c.value)}));
        for (const auto& x : pb) pa.push_back(arr({JsonValue(static_cast<double>(x.tick)), JsonValue(x.value)}));
        tr["notes"] = JsonValue(std::move(na));
        tr["cc"] = JsonValue(std::move(ca));
        tr["pb"] = JsonValue(std::move(pa));
        tr["kit"] = JsonValue(p.kit);
        std::optional<std::pair<int, int>> ref;
        if (ens) ref = std::make_pair(0, studio::palette::find_kind(ens->kinds[0].first)->program);
        else ref = reference_voice(role);
        if (ref && *ref != std::make_pair(p.bank, p.program)) {
            int ref_vol = vol;
            if (!ens) {
                const JsonValue* mf = fam_get("MIX_FAMILY", family, role);
                const JsonValue* m = od_get(MIX, role);
                if (!m) throw ComposerError("no mix for part " + role);
                ref_vol = clampi((*m)[0].as_int() + (mf ? mf->as_int() : 0), 0, 127);
            }
            tr["ref"] = arr({JsonValue(ref->first), JsonValue(ref->second), JsonValue(clampi(py::round0(ref_vol / trim), 1, 127))});
        }
        used.emplace_back(p.bank, p.program, role, (p.kit || *p.channel == 9) ? 1 : 0);
        tracks.emplace_back(std::move(tr));
    }
    JsonValue::Object o;
    o["bpm"] = JsonValue(bpm);
    o["tracks"] = JsonValue(std::move(tracks));
    o["total_bars"] = JsonValue(total_bars);
    o["loop"] = JsonValue(loop);
    o["seconds"] = JsonValue(py::round(end_beat * 60.0 / bpm, 2));
    JsonValue st = state_json();
    o["sections"] = st["sections"];
    o["chords"] = st["chords"];
    o["modulation"] = modulated_from ? JsonValue(JsonValue::Object{{"beat", JsonValue(*modulated_from)}, {"semitones", JsonValue(2)}}) : JsonValue();
    o["family"] = JsonValue(family);
    o["anchor"] = JsonValue(anchor);
    o["kit"] = kit_name ? JsonValue(*kit_name) : JsonValue();
    o["trap_bass"] = JsonValue(trap_bass());
    o["complexity"] = JsonValue(complexity);
    o["complexity_amount"] = JsonValue(py::round(cx, 2));
    if (drum_plan) o["drums_programmed"] = drum_plan->describe();
    if (!fingering.as_object().empty()) o["fingering"] = fingering;
    if (!ensemble.empty()) {
        JsonValue::Object en;
        for (const auto& [k, v] : ensemble) en[k] = v;
        o["ensemble"] = JsonValue(std::move(en));
        o["orchestra"] = orch_report;
    }
    if (!varied.empty()) {
        JsonValue::Object x;
        for (const auto& [k, v] : varied) x[k] = JsonValue(v);
        o["varied_bars"] = JsonValue(std::move(x));
    }
    if (!choked.empty()) {
        JsonValue::Object x;
        for (const auto& [k, v] : choked) x[k] = JsonValue(v);
        o["choked"] = JsonValue(std::move(x));
    }
    if (!production.as_object().empty()) o["production"] = production;
    if (!battle.empty()) {
        JsonValue::Array b;
        for (double x : battle) b.emplace_back(x);
        o["battle_bars"] = JsonValue(std::move(b));
    }
    if (!colours.empty()) {
        JsonValue::Array c, d;
        for (const auto& x : colours) c.emplace_back(x);
        for (const auto& x : dropped) d.emplace_back(x);
        o["colours"] = JsonValue(std::move(c));
        o["dropped"] = JsonValue(std::move(d));
    }
    if (pal) o["band"] = band_report();
    if (feel) o["feel"] = JsonValue::parse(feel->describe_json());
    std::set<std::string> su;
    for (const auto& [b, pr, name, kit] : used) {
        (void)name;
        su.insert(kit ? "kit:" + std::to_string(pr) : std::to_string(b) + ":" + std::to_string(pr));
    }
    JsonValue::Array sa;
    for (const auto& x : su) sa.emplace_back(x);
    o["sounds_used"] = JsonValue(std::move(sa));
    return JsonValue(std::move(o));
}

JsonValue compose(const JsonValue& sheet, const JsonValue& genre_spec, const ComposeOptions& opt) {
    for (const char* k : {"genre", "bpm", "key", "scale", "progression", "harmonic_rhythm", "drums", "motif", "sections"})
        if (!sheet.is_object() || !sheet.has(k)) throw ComposerError(std::string("sheet.") + k + " missing (run normalize_sheet first)");
    return Composer(sheet, genre_spec, opt).run();
}

}  // namespace pmg::compose
