// A score as a standard MIDI file (port of composer.write_score and render.write_midi; same bytes).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <set>
#include <string>
#include <tuple>
#include <vector>

#include "pmg/compose/composer.h"
#include "pmg/pymath.h"

namespace pmg::compose {
namespace {

constexpr long long TPB = 480;
constexpr size_t MAX_MIDI = 8u << 20;

void vlq(std::string& out, long long n) {
    if (n < 0 || n > 0x0FFFFFFF) throw ComposerError("midi: delta time out of range");
    unsigned char buf[5];
    int k = 0;
    buf[k++] = static_cast<unsigned char>(n & 0x7F);
    n >>= 7;
    while (n) {
        buf[k++] = static_cast<unsigned char>(0x80 | (n & 0x7F));
        n >>= 7;
    }
    while (k) out.push_back(static_cast<char>(buf[--k]));
}

void be32(std::string& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<char>((v >> s) & 0xFF));
}

void chunk(std::string& out, const char* tag, const std::string& body) {
    if (body.size() > MAX_MIDI) throw ComposerError("midi: track too large");
    out.append(tag, 4);
    be32(out, static_cast<uint32_t>(body.size()));
    out += body;
}

long long num(const JsonValue& v) {   // Python int(x) of a JSON number (truncation)
    if (!v.is_number()) throw ComposerError("midi: expected a number");
    const double d = v.as_number();
    if (!std::isfinite(d) || std::fabs(d) > 9e15) throw ComposerError("midi: number out of range");
    return static_cast<long long>(d);
}

int clampi(long long x, int lo, int hi) { return static_cast<int>(std::clamp<long long>(x, lo, hi)); }

struct Ev {
    long long tick;
    int order;   // 0 note-off, 1 controller / bend, 2 note-on
    unsigned char msg[3];
};

const JsonValue::Array& list_of(const JsonValue& tr, const char* key) {
    static const JsonValue::Array none;
    if (!tr.has(key)) return none;
    if (!tr[key].is_array()) throw ComposerError(std::string("midi: track.") + key + " must be a list");
    return tr[key].as_array();
}

void need(const JsonValue& row, size_t n) {
    if (!row.is_array() || row.as_array().size() != n) throw ComposerError("midi: malformed event row");
}

}  // namespace

std::string score_midi(const JsonValue& score, int passes, double tail_s) {
    if (!score.is_object() || !score.has("tracks") || !score["tracks"].is_array() || !score.has("total_bars") ||
        !score.has("bpm"))
        throw ComposerError("midi: not a score");
    if (passes < 1 || passes > 16) throw ComposerError("midi: passes must be 1..16");
    if (!std::isfinite(tail_s) || tail_s < 0 || tail_s > 600) throw ComposerError("midi: tail_s must be 0..600");
    const double bpm_in = score["bpm"].as_number();
    if (!std::isfinite(bpm_in)) throw ComposerError("midi: bad bpm");
    const long long bars = num(score["total_bars"]);
    if (bars < 0 || bars > 4096) throw ComposerError("midi: total_bars out of range");
    const long long span = static_cast<long long>(py::round0(static_cast<double>(bars * 4 * TPB)));
    long long end_tick = span * std::max(1, passes);
    end_tick += static_cast<long long>(py::round0(tail_s * bpm_in / 60.0 * TPB));

    const double bpm = std::max(20.0, std::min(400.0, bpm_in));
    const long long tempo = static_cast<long long>(60000000.0 / bpm);
    std::string t0 = std::string("\x00\xff\x51\x03", 4);
    t0.push_back(static_cast<char>((tempo >> 16) & 0xFF));
    t0.push_back(static_cast<char>((tempo >> 8) & 0xFF));
    t0.push_back(static_cast<char>(tempo & 0xFF));
    t0 += std::string("\x00\xff\x58\x04\x04\x02\x18\x08", 8);
    if (end_tick) vlq(t0, end_tick);
    else t0.push_back('\0');
    t0 += std::string("\xff\x2f\x00", 3);
    std::vector<std::string> data;
    {
        std::string c;
        chunk(c, "MTrk", t0);
        data.push_back(std::move(c));
    }
    size_t total = data[0].size();
    for (const JsonValue& tr : score["tracks"].as_array()) {
        if (!tr.is_object()) throw ComposerError("midi: track must be an object");
        if (tr.has("midi") && !tr["midi"].as_bool(true)) continue;   // a voice with no channel left: sung only
        const int ch = static_cast<int>(num(tr["channel"]) & 15);
        std::vector<Ev> ev;
        // notes / cc / pb, repeated per pass (cc and pb as sorted sets, as write_score builds them)
        for (int k = 0; k < passes; ++k)
            for (const JsonValue& n : list_of(tr, "notes")) {
                need(n, 4);
                const long long st = num(n[0]) + (passes > 1 ? k * span : 0);
                const int p = clampi(num(n[2]), 0, 127), v = clampi(num(n[3]), 1, 127);
                ev.push_back({st, 2, {static_cast<unsigned char>(0x90 | ch), static_cast<unsigned char>(p), static_cast<unsigned char>(v)}});
                ev.push_back({st + std::max(1LL, num(n[1])), 0,
                              {static_cast<unsigned char>(0x80 | ch), static_cast<unsigned char>(p), 0}});
                if (ev.size() > MAX_MIDI) throw ComposerError("midi: too many events");
            }
        std::vector<std::tuple<long long, long long, long long>> ccs;
        for (const JsonValue& c : list_of(tr, "cc")) {
            need(c, 3);
            ccs.emplace_back(num(c[0]), num(c[1]), num(c[2]));
        }
        std::vector<std::pair<long long, long long>> pbs;
        for (const JsonValue& b : list_of(tr, "pb")) {
            need(b, 2);
            pbs.emplace_back(num(b[0]), num(b[1]));
        }
        if (passes > 1) {
            std::set<std::tuple<long long, long long, long long>> sc;
            std::set<std::pair<long long, long long>> sp;
            for (int k = 0; k < passes; ++k) {
                for (auto [t, c, v] : ccs) sc.insert({t + k * span, c, v});
                for (auto [t, v] : pbs) sp.insert({t + k * span, v});
            }
            ccs.assign(sc.begin(), sc.end());
            pbs.assign(sp.begin(), sp.end());
        }
        for (auto [tick, ctrl, val] : ccs)
            ev.push_back({std::max(0LL, tick), 1,
                          {static_cast<unsigned char>(0xB0 | ch), static_cast<unsigned char>(ctrl & 127),
                           static_cast<unsigned char>(clampi(val, 0, 127))}});
        for (auto [tick, bend] : pbs) {
            const int v = clampi(bend + 8192, 0, 16383);
            ev.push_back({std::max(0LL, tick), 1,
                          {static_cast<unsigned char>(0xE0 | ch), static_cast<unsigned char>(v & 127), static_cast<unsigned char>(v >> 7)}});
        }
        std::stable_sort(ev.begin(), ev.end(),
                         [](const Ev& a, const Ev& b) { return std::tie(a.tick, a.order) < std::tie(b.tick, b.order); });
        // the track name: first 32 characters, ASCII with '?' for anything else (Python's encode("ascii", "replace"))
        std::string name;
        if (tr.has("name") && tr["name"].is_string()) {
            const std::string& raw = tr["name"].as_string();
            size_t chars = 0;
            for (size_t i = 0; i < raw.size() && chars < 32; ++chars) {
                unsigned char c = static_cast<unsigned char>(raw[i]);
                size_t len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
                name.push_back(c < 0x80 ? static_cast<char>(c) : '?');
                i += len;
            }
        }
        std::string body = std::string("\x00\xff\x03", 3);
        vlq(body, static_cast<long long>(name.size()));
        body += name;
        const bool kit = tr.has("kit") && tr["kit"].as_bool(false);
        if (ch != 9 || kit) {
            const long long bank = tr.has("bank") && tr["bank"].is_number() ? num(tr["bank"]) : 0;
            if (bank && ch != 9) {
                body.push_back('\0');
                body.push_back(static_cast<char>(0xB0 | ch));
                body.push_back('\0');
                body.push_back(static_cast<char>(bank & 127));
                body.push_back('\0');
                body.push_back(static_cast<char>(0xB0 | ch));
                body.push_back(32);
                body.push_back('\0');
            }
            body.push_back('\0');
            body.push_back(static_cast<char>(0xC0 | ch));
            body.push_back(static_cast<char>((tr.has("program") ? num(tr["program"]) : 0) & 127));
        }
        long long last = 0;
        for (const Ev& e : ev) {
            vlq(body, e.tick - last);
            body.append(reinterpret_cast<const char*>(e.msg), 3);
            last = e.tick;
        }
        vlq(body, end_tick ? std::max(0LL, end_tick - last) : 0);
        body += std::string("\xff\x2f\x00", 3);
        std::string c;
        chunk(c, "MTrk", body);
        total += c.size();
        if (total > MAX_MIDI) throw ComposerError("midi: file would pass 8 MB");
        data.push_back(std::move(c));
    }
    std::string hdr_body;
    hdr_body.push_back(0);
    hdr_body.push_back(1);
    hdr_body.push_back(static_cast<char>((data.size() >> 8) & 0xFF));
    hdr_body.push_back(static_cast<char>(data.size() & 0xFF));
    hdr_body.push_back(static_cast<char>((TPB >> 8) & 0xFF));
    hdr_body.push_back(static_cast<char>(TPB & 0xFF));
    std::string out;
    chunk(out, "MThd", hdr_body);
    for (const auto& d : data) out += d;
    return out;
}

}  // namespace pmg::compose
