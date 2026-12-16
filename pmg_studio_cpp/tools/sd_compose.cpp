// sd_compose: a normalised song sheet -> score JSON and MIDI, using the composer and the PMG_DataCenter genre specs.
//
//   sd_compose --sheet SHEET.json --out SCORE.json [--midi OUT.mid] [--data DIR] [--seed N] [--oneshot]
//              [--energy-shift -1|0|1] [--no-palette] [--plain] [--passes N] [--tail SECONDS]
//
// --data: a folder at or under the PMG_DataCenter (found by its pmg_paths.json); default: the current folder.
// --oneshot: a one-shot piece (default: a seamless loop). --no-palette: the plain GM band. --plain: no feel
// (straight grid). --passes 2: the MIDI holds the piece twice (loop with wrapped reverb tails).
// Exit codes: 0 ok, 2 usage, 3 bad input, 4 write failed.
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include "pmg/compose/composer.h"
#include "pmg/json.h"

namespace {

constexpr std::streamoff MAX_SHEET = 2 << 20;

int usage(const char* why) {
    std::cerr << "sd_compose: " << why << "\n"
              << "usage: sd_compose --sheet SHEET.json --out SCORE.json [--midi OUT.mid] [--data DIR] [--seed N]\n"
                 "                  [--oneshot] [--energy-shift -1|0|1] [--no-palette] [--plain] [--passes N]"
                 " [--tail S]\n";
    return 2;
}

bool parse_ll(const char* s, long long lo, long long hi, long long& out) {
    errno = 0;
    char* end = nullptr;
    const long long v = std::strtoll(s, &end, 10);
    if (errno || !end || *end || end == s || v < lo || v > hi) return false;
    out = v;
    return true;
}

std::string read_capped(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open " + path);
    f.seekg(0, std::ios::end);
    const std::streamoff n = f.tellg();
    if (n < 0 || n > MAX_SHEET) throw std::runtime_error(path + ": larger than 2 MB");
    f.seekg(0);
    std::string s(static_cast<size_t>(n), '\0');
    f.read(s.data(), n);
    if (!f) throw std::runtime_error("cannot read " + path);
    return s;
}

bool write_file(const std::string& path, const std::string& data) {
    const std::string tmp = path + ".part";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!f.flush()) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;   // never a half-written score in place
}

}  // namespace

int main(int argc, char** argv) {
    std::string sheet_path, out_path, midi_path, data_dir = ".";
    pmg::compose::ComposeOptions opt;
    long long passes = 1;
    double tail = 0.0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        long long v = 0;
        if (a == "--sheet" || a == "--out" || a == "--midi" || a == "--data") {
            const char* x = next();
            if (!x || !*x) return usage(("missing value for " + a).c_str());
            (a == "--sheet" ? sheet_path : a == "--out" ? out_path : a == "--midi" ? midi_path : data_dir) = x;
        } else if (a == "--seed") {
            const char* x = next();
            if (!x || !parse_ll(x, -(1LL << 53), 1LL << 53, v)) return usage("--seed must be an integer");
            opt.seed = v;
        } else if (a == "--energy-shift") {
            const char* x = next();
            if (!x || !parse_ll(x, -1, 1, v)) return usage("--energy-shift must be -1, 0 or 1");
            opt.energy_shift = static_cast<int>(v);
        } else if (a == "--passes") {
            const char* x = next();
            if (!x || !parse_ll(x, 1, 4, passes)) return usage("--passes must be 1..4");
        } else if (a == "--tail") {
            const char* x = next();
            char* end = nullptr;
            tail = x ? std::strtod(x, &end) : -1;
            if (!x || !end || *end || !(tail >= 0 && tail <= 60)) return usage("--tail must be 0..60 seconds");
        } else if (a == "--oneshot") {
            opt.loop = false;
        } else if (a == "--no-palette") {
            opt.palette = false;
        } else if (a == "--plain") {
            opt.humanize = false;
        } else if (a == "-h" || a == "--help") {
            usage("compose a normalised sheet");
            return 0;
        } else {
            return usage(("unknown argument " + a).c_str());
        }
    }
    if (sheet_path.empty() || out_path.empty()) return usage("--sheet and --out are required");
    pmg::JsonValue score;
    try {
        const pmg::JsonValue sheet = pmg::JsonValue::parse(read_capped(sheet_path));
        if (!sheet.is_object() || !sheet.has("genre") || !sheet["genre"].is_string())
            throw std::runtime_error("sheet has no genre");
        const auto dc = pmg::compose::DataCenter::find(data_dir);
        score = pmg::compose::compose(sheet, dc.genre_spec(sheet["genre"].as_string()), opt);
    } catch (const std::exception& e) {
        std::cerr << "sd_compose: " << e.what() << "\n";
        return 3;
    }
    std::string midi;
    if (!midi_path.empty()) {
        try {
            midi = pmg::compose::score_midi(score, static_cast<int>(passes), tail);
        } catch (const std::exception& e) {
            std::cerr << "sd_compose: " << e.what() << "\n";
            return 3;
        }
    }
    if (!write_file(out_path, score.dump() + "\n")) {
        std::cerr << "sd_compose: cannot write " << out_path << "\n";
        return 4;
    }
    if (!midi_path.empty() && !write_file(midi_path, midi)) {
        std::cerr << "sd_compose: cannot write " << midi_path << "\n";
        return 4;
    }
    std::cout << "score: " << out_path << " (" << score["tracks"].as_array().size() << " tracks, "
              << score["seconds"].as_number() << " s)\n";
    if (!midi_path.empty()) std::cout << "midi: " << midi_path << " (" << midi.size() << " bytes)\n";
    return 0;
}
