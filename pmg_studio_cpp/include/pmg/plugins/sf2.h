#pragma once
// SoundFont 2 (.sf2) files read, played and re-written -- no FluidSynth needed (port of pmg_dsp/sf2.py).
//
//   auto font = open_font(path);                  parsed once per file (by path, size and date); samples stay on disk
//   font->presets();                              (bank, program, name) sorted
//   font->render(bank, program, key, vel, dur_s)  one note -> stereo: every key / velocity zone that matches
//   fonts();                                      (name, path) of the .sf2 files in paths::soundfont_dirs()
//   write_sf2(path, presets);                     a complete SoundFont from samples (tests, the studio's own fonts)
//   rewrite_samples(src, dst, edits);             a copy of a font with some samples' audio replaced (KitSmith bake)
//
// Played: key / velocity ranges, root key / tuning / scale tuning, sample offsets, loops, the volume envelope,
// the modulation envelope's filter / pitch sweep, attenuation, pan, the low-pass. Levels follow FluidSynth.
// A font is DATA: record tables are bounds-checked, sizes are capped, and nothing in it is ever executed.
#include "pmg/plugins/plugin.h"

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <tuple>

namespace pmg::dsp::sf2 {

class SF2Error : public PluginError {
public:
    using PluginError::PluginError;
};

constexpr int G_KEYRANGE = 43, G_VELRANGE = 44, G_INSTRUMENT = 41, G_SAMPLE = 53;
constexpr int NGEN = 64;                 // generator operators kept (SF2 2.01 defines 0..60)
constexpr double MAX_TAIL_S = 6.0;

struct Gens {                            // a generator set: operator -> amount, with which ones were given
    std::array<int32_t, NGEN> v{};
    std::array<bool, NGEN> set{};
    int32_t get(int op, int32_t def = 0) const { return op >= 0 && op < NGEN && set[size_t(op)] ? v[size_t(op)] : def; }
    bool has(int op) const { return op >= 0 && op < NGEN && set[size_t(op)]; }
    void put(int op, int32_t a) { if (op >= 0 && op < NGEN) { v[size_t(op)] = a; set[size_t(op)] = true; } }
    int32_t operator[](int op) const { return get(op); }
};

struct Zone {
    int klo = 0, khi = 127, vlo = 0, vhi = 127;
    int sample = 0;
    Gens g;
};

struct SampleHeader {
    std::string name;
    std::string raw_name;                // the 20 name bytes as stored (rewrites copy them unchanged)
    uint32_t start = 0, end = 0, loop0 = 0, loop1 = 0, rate = 0;
    uint8_t pitch = 60;
    int8_t corr = 0;
    uint16_t link = 0, type = 0;
};

struct KitKey {
    int key = 0;
    std::string sample;
    std::vector<int> samples;
    int cls = 0;                         // exclusive class (generator 57)
};

class SoundFont {
public:
    explicit SoundFont(const std::string& path);
    std::string path, name;
    std::map<std::string, std::string> info;
    std::vector<std::tuple<int, int, std::string>> presets() const;
    bool has(int bank, int program) const;
    std::vector<Zone> zones(int bank, int program) const;          // flattened, every generator resolved
    std::vector<Zone> zones_at(int bank, int program, int key, int vel) const;
    std::string sample_name(int idx) const;
    const std::vector<SampleHeader>& sample_headers() const { return shdr_; }
    size_t sample_count() const { return shdr_.empty() ? 0 : shdr_.size() - 1; }   // without the terminal record
    uint64_t smpl_offset() const { return smpl_off_; }
    uint64_t nsmp() const { return nsmp_; }
    Vec pcm(int64_t a, int64_t b) const;                            // sample frames a..b as -1..1, cached
    // One zone's sound for a note (empty when it cannot play). decay_scale stretches the decay and release.
    Stereo zone_voice(const Zone& z, int key, int vel, double dur, int sr = SR, double tune_cents = 0.0,
                      double decay_scale = 1.0) const;
    // One note of a preset (length 1 of silence when no zone answers).
    Stereo render(int bank, int program, int key, int vel, double dur, int sr = SR, double tune_cents = 0.0,
                  double decay_scale = 1.0) const;
    std::vector<KitKey> kit_notes(int bank, int program) const;

private:
    struct PHdr { std::string name; uint16_t preset, bank, bag; };
    struct Bag { uint16_t gen, mod; };
    struct GenRec { uint16_t oper; int16_t amt; };
    struct Inst { std::string name; uint16_t bag; };
    std::vector<PHdr> phdr_;
    std::vector<Bag> pbag_, ibag_;
    std::vector<GenRec> pgen_, igen_;
    std::vector<Inst> inst_;
    std::vector<SampleHeader> shdr_;
    uint64_t smpl_off_ = 0, nsmp_ = 0;
    std::map<std::pair<int, int>, size_t> index_;
    mutable std::mutex mu_;
    mutable std::map<std::pair<int, int>, std::vector<Zone>> zones_;
    mutable std::map<std::pair<int64_t, int64_t>, std::pair<Vec, uint64_t>> pcm_;   // value, LRU tick
    mutable uint64_t pcm_frames_ = 0, tick_ = 0;
    void bag_zones(const std::vector<Bag>& bags, const std::vector<GenRec>& gens, size_t b0, size_t b1, int link,
                   Gens& glob, std::vector<Gens>& zones) const;
};

std::shared_ptr<SoundFont> open_font(const std::string& path);
std::vector<std::pair<std::string, std::string>> fonts();         // (knob name, path), folder order
std::vector<std::string> font_names();
std::shared_ptr<SoundFont> find_font(const std::string& name = "");   // nullptr when none / it will not open

struct ManifestRow { std::string source, role, note; };
std::map<std::pair<int, int>, ManifestRow> manifest(const SoundFont& font);

// writing
struct WSample {
    std::string name = "sample";
    std::vector<int16_t> data;
    int rate = 44100, root = 60;
    std::optional<std::pair<int, int>> loop;
};
struct WZone {
    std::shared_ptr<WSample> sample;     // shared between zones: written once
    std::pair<int, int> keys{0, 127}, vels{0, 127};
    std::map<int, int> gens;
};
struct WPreset {
    std::string name;
    int bank = 0, program = 0;
    std::vector<WZone> zones;
};
std::string write_sf2(const std::string& path, const std::vector<WPreset>& presets, const std::string& name = "PMG Studio");

struct SampleEdit {
    Vec data;                            // mono -1..1
    std::optional<std::pair<int, int>> loop;
};
struct RewriteResult { size_t samples = 0, edited = 0; uint64_t bytes = 0; };
RewriteResult rewrite_samples(const std::string& src, const std::string& dst, const std::map<int, SampleEdit>& edits);

// A copy of src at dst with INFO strings replaced or added (INAM name, ICMT comment, ISFT software, ...): every
// other chunk is copied byte for byte. Values are latin-1 text, at most 255 bytes.
void rewrite_info(const std::string& src, const std::string& dst, const std::map<std::string, std::string>& info);

}  // namespace pmg::dsp::sf2
