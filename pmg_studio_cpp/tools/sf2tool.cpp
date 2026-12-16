// sf2tool - inspect, rename and audition SoundFonts with the studio's own sf2 reader (no FluidSynth).
//   sf2tool info FONT                         name, INFO strings, preset count, samples
//   sf2tool presets FONT                      bank:program name, one per line
//   sf2tool kit FONT PROGRAM                  a drum kit's keys (bank 128)
//   sf2tool set-info SRC DST ID=TEXT ...      a copy with INFO strings replaced (INAM, ICMT, ISFT, ...)
//   sf2tool render FONT BANK PROG KEY OUT.wav [VEL] [DUR]   one note to a 16-bit WAV
#include "pmg/plugins/sf2.h"
#include "pmg/plugins/shared.h"

#include <cstdio>
#include <iostream>

using namespace pmg::dsp;

static int usage() {
    std::cerr << "usage: sf2tool info|presets FONT | kit FONT PROGRAM | set-info SRC DST ID=TEXT... | "
                 "render FONT BANK PROG KEY OUT.wav [VEL] [DUR]\n";
    return 2;
}

int main(int argc, char** argv) {
    if (argc < 3) return usage();
    const std::string cmd = argv[1];
    try {
        if (cmd == "info") {
            sf2::SoundFont f(argv[2]);
            std::cout << "name: " << f.name << "\n";
            for (const auto& [k, v] : f.info) {
                std::string s;
                for (char c : v) s.push_back(c >= 32 && c < 127 ? c : (c == 0 ? ' ' : '?'));
                std::cout << k << ": " << s << "\n";
            }
            std::cout << "presets: " << f.presets().size() << "\nsamples: " << f.sample_count()
                      << "\nframes: " << f.nsmp() << "\n";
        } else if (cmd == "presets") {
            sf2::SoundFont f(argv[2]);
            for (const auto& [b, p, n] : f.presets()) std::printf("%3d:%-3d %s\n", b, p, n.c_str());
        } else if (cmd == "kit" && argc >= 4) {
            sf2::SoundFont f(argv[2]);
            for (const auto& k : f.kit_notes(128, std::stoi(argv[3])))
                std::printf("%3d  %-20s samples=%zu class=%d\n", k.key, k.sample.c_str(), k.samples.size(), k.cls);
        } else if (cmd == "set-info" && argc >= 5) {
            std::map<std::string, std::string> info;
            for (int i = 4; i < argc; ++i) {
                const std::string a = argv[i];
                const size_t e = a.find('=');
                if (e == std::string::npos) return usage();
                info[a.substr(0, e)] = a.substr(e + 1);
            }
            sf2::rewrite_info(argv[2], argv[3], info);
            std::cout << "wrote " << argv[3] << "\n";
        } else if (cmd == "render" && argc >= 7) {
            sf2::SoundFont f(argv[2]);
            const int vel = argc > 7 ? std::stoi(argv[7]) : 100;
            const double dur = argc > 8 ? std::stod(argv[8]) : 1.0;
            Stereo x = f.render(std::stoi(argv[3]), std::stoi(argv[4]), std::stoi(argv[5]), vel, dur);
            samples::write_wav(argv[6], x);
            std::printf("%zu frames, peak %.4f\n", x.size(), x.peak());
        } else {
            return usage();
        }
    } catch (const std::exception& e) {
        std::cerr << "sf2tool: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
