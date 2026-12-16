// pmg_idioms: what each instrument can play (port of `python3 -m studio idioms`).
//
//   pmg_idioms                         every profile, one line each
//   pmg_idioms violin --bpm 140        what a violin does, its subdivision ladder at 140 bpm (--json for JSON)
//   pmg_idioms --check SONG_DIR        a produced song's score.json: what would have to change to be playable
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>

#include "pmg/json.h"
#include "pmg/perform/idioms.h"

namespace fs = std::filesystem;
using pmg::JsonValue;
namespace I = pmg::perform::idioms;

namespace {

constexpr std::uintmax_t kMaxScoreBytes = 64ull << 20;   // a score is a few MB at most

int usage() {
    std::cerr << "usage: pmg_idioms [instrument] [--bpm N] [--json] | --check SONG_DIR_OR_SCORE_JSON\n";
    return 2;
}

std::string join(const std::vector<std::string>& v) {
    std::string s;
    for (size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + v[i];
    return s;
}

std::string fmt(const char* f, double x) {
    char b[64];
    std::snprintf(b, sizeof b, f, x);
    return b;
}

int check(const std::string& arg) {
    fs::path p(arg);
    std::error_code ec;
    if (fs::is_directory(p, ec)) p /= "score.json";
    if (!fs::is_regular_file(p, ec)) {
        std::cerr << "pmg_idioms: no score at " << p.string() << "\n";
        return 1;
    }
    if (fs::file_size(p, ec) > kMaxScoreBytes) {
        std::cerr << "pmg_idioms: " << p.string() << " is larger than 64 MB\n";
        return 1;
    }
    const JsonValue score = JsonValue::parse_file(p.string());
    std::cout << I::check_score(score).dump(1) << "\n";
    return 0;
}

int describe(const std::string& name, double bpm, bool as_json) {
    const JsonValue d = I::describe(name, bpm);
    if (as_json) {
        std::cout << d.dump(1) << "\n";
        return 0;
    }
    auto strs = [&d](const char* k) {
        std::vector<std::string> v;
        for (const JsonValue& x : d[k].as_array()) v.push_back(x.as_string());
        return v;
    };
    std::cout << d["name"].as_string() << " (" << d["family"].as_string() << "): " << d["notes"].as_string() << "\n";
    std::cout << "  at once: " << d["poly"].as_int() << " note(s)";
    if (d["hands"].as_int() > 1)
        std::cout << ", " << d["hands"].as_int() << " hands within " << d["span"].as_int() << " semitones";
    std::cout << "\n  agility: " << fmt("%.0f", d["nps"].as_number()) << " notes/s sustained, "
              << fmt("%.0f", d["burst"].as_number()) << " in a burst";
    if (d["breath"].is_number() && d["breath"].as_number() != 0.0)
        std::cout << "; breathes every " << fmt("%.1f", d["breath"].as_number()) << " s";
    std::cout << "\n  at " << fmt("%.0f", bpm) << " bpm: ";
    bool first = true;
    for (const auto& [unit, _] : I::UNITS) {
        const JsonValue& v = d["ladder_at_bpm"][unit];
        std::cout << (first ? "" : ", ") << unit << " "
                  << (v.is_string() ? (v.as_string() == "sustained" ? "ok" : "burst") : "-");
        first = false;
    }
    const std::string orn = join(strs("ornaments"));
    std::cout << "\n  ornaments: " << (orn.empty() ? "none" : orn) << "; techniques: " << join(strs("techniques"))
              << "\n  palette kinds: " << join(strs("kinds")) << "\n";
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string instrument, check_path;
    double bpm = 120.0;
    bool as_json = false;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            if (a == "--bpm" && i + 1 < argc) {
                bpm = std::stod(argv[++i]);
                if (!(bpm > 0.0 && bpm < 2000.0)) throw std::invalid_argument("--bpm must be 0..2000");
            } else if (a == "--check" && i + 1 < argc) {
                check_path = argv[++i];
            } else if (a == "--json") {
                as_json = true;
            } else if (a == "-h" || a == "--help") {
                return usage(), 0;
            } else if (!a.empty() && a[0] != '-' && instrument.empty()) {
                instrument = a;
            } else {
                return usage();
            }
        }
        if (!check_path.empty()) return check(check_path);
        if (!instrument.empty()) return describe(instrument, bpm, as_json);
        for (const I::Profile& pr : I::profiles()) {
            char line[512];
            std::snprintf(line, sizeof line, "%-18s %-12s poly %-2d %4.0f/%-3.0f nps  %s", pr.id.c_str(),
                          pr.family.c_str(), pr.poly, pr.nps, pr.burst, pr.notes.substr(0, 70).c_str());
            std::cout << line << "\n";
        }
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "pmg_idioms: " << e.what() << "\n";
        return 1;
    }
}
