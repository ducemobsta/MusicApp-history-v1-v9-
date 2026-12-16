// fx_check: run effect chains on a raw signal, for parity checks against the original Python fx package.
//
//   fx_check CASES.json IN.f64 OUTDIR [rate] [bpm]
//
// CASES.json: [{"name": "reverb_hall", "chain": [{"fx": "reverb", "kind": "hall"}]}, ...]
// IN.f64:     interleaved stereo float64 (little-endian), the same bytes the Python side reads.
// Writes OUTDIR/<name>.f64 (interleaved stereo float64) per case and prints one JSON line per case.
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <regex>

#include "pmg/fx/fx.h"
#include "pmg/json.h"

using namespace pmg;
namespace fs = std::filesystem;

namespace {

dsp::Stereo read_f64(const std::string& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("cannot read " + path);
    const std::streamsize bytes = f.tellg();
    if (bytes < 0 || bytes % 16 != 0 || bytes > (std::streamsize(1) << 31)) throw std::runtime_error("bad f64 stereo file");
    f.seekg(0);
    std::vector<double> buf(size_t(bytes) / 8);
    f.read(reinterpret_cast<char*>(buf.data()), bytes);
    dsp::Stereo x(buf.size() / 2);
    for (size_t i = 0; i < x.size(); ++i) {
        x.l[i] = buf[2 * i];
        x.r[i] = buf[2 * i + 1];
    }
    return x;
}

void write_f64(const fs::path& path, const dsp::Stereo& x) {
    std::vector<double> buf(2 * x.size());
    for (size_t i = 0; i < x.size(); ++i) {
        buf[2 * i] = x.l[i];
        buf[2 * i + 1] = x.r[i];
    }
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(buf.data()), std::streamsize(buf.size() * 8));
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "usage: fx_check CASES.json IN.f64 OUTDIR [rate] [bpm]\n";
        return 2;
    }
    try {
        const JsonValue cases = JsonValue::parse_file(argv[1]);
        if (!cases.is_array()) throw std::runtime_error("CASES.json must be a list");
        const dsp::Stereo x = read_f64(argv[2]);
        const fs::path out = argv[3];
        fs::create_directories(out);
        const int rate = argc > 4 ? std::stoi(argv[4]) : 44100;
        const double bpm = argc > 5 ? std::stod(argv[5]) : 92.0;
        static const std::regex safe("^[A-Za-z0-9_-]{1,64}$");
        int bad = 0;
        for (const auto& c : cases.as_array()) {
            const std::string name = c["name"].as_string();
            if (!std::regex_match(name, safe)) throw std::runtime_error("case names are [A-Za-z0-9_-]{1,64}");
            JsonValue::Object line;
            line["name"] = name;
            try {
                const auto t0 = std::chrono::steady_clock::now();
                dsp::Stereo y;
                if (c.has("direct")) {   // effects outside the rack: polish and the backbeat choke
                    const std::string d = c["direct"].as_string();
                    const JsonValue& k = c["kw"];
                    auto num = [&](const char* key, double def) { return k.has(key) ? k[key].as_number() : def; };
                    if (d == "exciter")
                        y = fx::exciter(x, rate, {{"freq_hz", num("freq_hz", 3000)}, {"drive_db", num("drive_db", 12)}, {"mix", num("mix", 0.1)}});
                    else if (d == "transient")
                        y = fx::transient(x, rate, {{"attack_db", num("attack_db", 3)}, {"sustain_db", num("sustain_db", -2)}});
                    else if (d == "choke") {
                        std::vector<double> times;
                        for (const auto& t : k["times"].as_array()) times.push_back(t.as_number());
                        fx::backbeat::Setting st{num("depth_db", -18), num("hold_s", 0.05), num("release_s", 0.06), std::nullopt};
                        if (k.has("band_hz")) st.band_hz = k["band_hz"].as_number();
                        y = fx::backbeat::choke(x, rate, times, st);
                    } else
                        throw fx::FxError("unknown direct call " + d);
                } else {
                    y = fx::apply(x, rate, fx::clean(c["chain"]), bpm, 1);
                }
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                write_f64(out / (name + ".f64"), y);
                line["ms"] = std::round(ms);
                line["peak"] = y.peak();
                line["ok"] = true;
            } catch (const fx::FxError& e) {
                line["ok"] = false;
                line["error"] = std::string(e.what());
                ++bad;
            }
            std::cout << JsonValue(std::move(line)).dump() << "\n";
        }
        return bad ? 1 : 0;
    } catch (const std::exception& e) {
        std::cerr << "fx_check: " << e.what() << "\n";
        return 2;
    }
}
