// SoundFont 2 reader / player / writer (port of pmg_dsp/sf2.py). See sf2.h.
#include "pmg/plugins/sf2.h"

#include "pmg/plugins/kit.h"
#include "pmg/plugins/paths.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <list>
#include <set>
#include <unistd.h>

namespace fs = std::filesystem;

namespace pmg::dsp::sf2 {
namespace {

using namespace kit;

constexpr uint64_t MAX_PDTA = uint64_t(64) << 20;   // the record tables of a real font are a few MB at most
constexpr size_t MAX_ZONES = 4096;                  // zones kept per preset
constexpr double CC7_DB = 4.5;                      // FluidSynth's default channel volume (CC7 100) as attenuation
constexpr uint64_t PCM_CACHE_FRAMES = 6'000'000;    // decoded sample audio kept per font
constexpr size_t MAX_FONT_FILES = 300;
constexpr uint64_t MANIFEST_MAX_BYTES = uint64_t(2) << 20;

const std::vector<std::pair<int, int>> DEFAULTS = {
    {0, 0}, {1, 0}, {2, 0}, {3, 0}, {4, 0}, {7, 0}, {8, 13500}, {9, 0}, {11, 0}, {12, 0}, {17, 0}, {25, -12000},
    {26, -12000}, {27, -12000}, {28, -12000}, {29, 0}, {30, -12000}, {31, 0}, {32, 0}, {33, -12000}, {34, -12000},
    {35, -12000}, {36, -12000}, {37, 0}, {38, -12000}, {39, 0}, {40, 0}, {45, 0}, {46, -1}, {47, -1}, {48, 0},
    {50, 0}, {51, 0}, {52, 0}, {54, 0}, {56, 100}, {57, 0}, {58, -1}};
// preset-level generators add to the instrument's (SF2 2.01 section 9.4); addresses, modes and root keys do not
const int PRESET_ADD[] = {7, 8, 9, 11, 17, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 48, 51,
                          52, 56};

uint32_t le32(const unsigned char* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
uint16_t le16(const unsigned char* p) { return uint16_t(p[0] | p[1] << 8); }

std::string zname(const unsigned char* p, size_t n) {   // NUL-terminated latin-1 -> UTF-8, stripped
    std::string s;
    for (size_t i = 0; i < n && p[i]; ++i) {
        const unsigned char c = p[i];
        if (c < 0x80) s.push_back(char(c));
        else { s.push_back(char(0xC0 | (c >> 6))); s.push_back(char(0x80 | (c & 0x3F))); }
    }
    return trim(s);
}

std::pair<int, int> rng_of(std::optional<int32_t> amt) {
    if (!amt) return {0, 127};
    const int lo = *amt & 0xFF, hi = (*amt >> 8) & 0xFF;
    return lo <= hi ? std::make_pair(lo, hi) : std::make_pair(hi, lo);
}

struct Chunk { std::string id; uint64_t at, size; };

std::vector<Chunk> chunks(std::ifstream& f, uint64_t a, uint64_t b, uint64_t fsize) {
    std::vector<Chunk> out;
    uint64_t pos = a;
    while (pos + 8 <= b && out.size() < 100000) {
        unsigned char h[8];
        f.clear();
        f.seekg(std::streamoff(pos));
        if (!f.read(reinterpret_cast<char*>(h), 8)) break;
        uint64_t sz = le32(h + 4);
        if (pos + 8 + sz > fsize) sz = fsize > pos + 8 ? fsize - pos - 8 : 0;
        out.push_back({std::string(reinterpret_cast<char*>(h), 4), pos + 8, sz});
        pos += 8 + sz + (sz & 1);
    }
    return out;
}

std::string read_at(std::ifstream& f, uint64_t at, uint64_t n) {
    std::string s(size_t(n), '\0');
    f.clear();
    f.seekg(std::streamoff(at));
    f.read(s.data(), std::streamsize(n));
    s.resize(size_t(f.gcount()));
    return s;
}

std::string base_name(const std::string& p) { return fs::path(p).filename().string(); }

}  // namespace

// ------------------------------------------------------------------------------------------------ reading
SoundFont::SoundFont(const std::string& p) : path(p) {
    const std::string nm = base_name(p);
    std::error_code ec;
    const uint64_t size = fs::file_size(p, ec);
    if (ec) throw SF2Error(nm + ": not found");
    std::ifstream f(p, std::ios::binary);
    if (!f) throw SF2Error(nm + ": cannot be read");
    unsigned char head[12];
    if (!f.read(reinterpret_cast<char*>(head), 12) || std::memcmp(head, "RIFF", 4) != 0 ||
        std::memcmp(head + 8, "sfbk", 4) != 0)
        throw SF2Error(nm + " is not a SoundFont (no RIFF sfbk header)");
    const uint64_t end = std::min<uint64_t>(size, 8 + uint64_t(le32(head + 4)));
    std::map<std::string, std::string> tables;
    for (const auto& c : chunks(f, 12, end, size)) {
        if (c.id != "LIST" || c.size < 4) continue;
        const std::string form = read_at(f, c.at, 4);
        for (const auto& s : chunks(f, c.at + 4, c.at + c.size, size)) {
            if (form == "sdta" && s.id == "smpl") {
                smpl_off_ = s.at;
                nsmp_ = s.size / 2;
            } else if (form == "pdta" && (s.id == "phdr" || s.id == "pbag" || s.id == "pgen" || s.id == "inst" ||
                                          s.id == "ibag" || s.id == "igen" || s.id == "shdr")) {
                if (s.size > MAX_PDTA) throw SF2Error(nm + ": its " + s.id + " table is too large");
                tables[s.id] = read_at(f, s.at, s.size);
            } else if (form == "INFO" && (s.id == "INAM" || s.id == "ifil") && s.size <= 512) {
                info[s.id] = read_at(f, s.at, s.size);
            }
        }
    }
    auto need = [&](const char* id, size_t item) -> const std::string& {
        auto it = tables.find(id);
        if (it == tables.end() || it->second.size() < item)
            throw SF2Error(nm + ": no " + id + " table (not a complete SoundFont)");
        return it->second;
    };
    auto recs = [&](const char* id, size_t item, auto fn) {
        const std::string& raw = need(id, item);
        const auto* b = reinterpret_cast<const unsigned char*>(raw.data());
        for (size_t i = 0; i + item <= raw.size(); i += item) fn(b + i);
    };
    recs("phdr", 38, [&](const unsigned char* r) { phdr_.push_back({zname(r, 20), le16(r + 20), le16(r + 22), le16(r + 24)}); });
    recs("pbag", 4, [&](const unsigned char* r) { pbag_.push_back({le16(r), le16(r + 2)}); });
    recs("pgen", 4, [&](const unsigned char* r) { pgen_.push_back({le16(r), int16_t(le16(r + 2))}); });
    recs("inst", 22, [&](const unsigned char* r) { inst_.push_back({zname(r, 20), le16(r + 20)}); });
    recs("ibag", 4, [&](const unsigned char* r) { ibag_.push_back({le16(r), le16(r + 2)}); });
    recs("igen", 4, [&](const unsigned char* r) { igen_.push_back({le16(r), int16_t(le16(r + 2))}); });
    recs("shdr", 46, [&](const unsigned char* r) {
        SampleHeader h;
        h.name = zname(r, 20);
        h.raw_name.assign(reinterpret_cast<const char*>(r), 20);
        h.start = le32(r + 20);
        h.end = le32(r + 24);
        h.loop0 = le32(r + 28);
        h.loop1 = le32(r + 32);
        h.rate = le32(r + 36);
        h.pitch = r[40];
        h.corr = int8_t(r[41]);
        h.link = le16(r + 42);
        h.type = le16(r + 44);
        shdr_.push_back(h);
    });
    if (nsmp_ == 0) throw SF2Error(nm + " holds no sample data");
    std::string inam;
    if (info.count("INAM")) {
        const auto& s = info["INAM"];
        inam = zname(reinterpret_cast<const unsigned char*>(s.data()), s.size());
    }
    name = inam.empty() ? fs::path(p).stem().string() : inam;
    for (size_t i = 0; i + 1 < phdr_.size(); ++i)   // the last record is the terminal "EOP"
        index_.emplace(std::make_pair(int(phdr_[i].bank), int(phdr_[i].preset)), i);
}

std::vector<std::tuple<int, int, std::string>> SoundFont::presets() const {
    std::vector<std::tuple<int, int, std::string>> v;
    for (const auto& [k, i] : index_) v.emplace_back(k.first, k.second, phdr_[i].name);
    std::sort(v.begin(), v.end());
    return v;
}

bool SoundFont::has(int bank, int program) const { return index_.count({bank, program}) > 0; }

void SoundFont::bag_zones(const std::vector<Bag>& bags, const std::vector<GenRec>& gens, size_t b0, size_t b1,
                          int link, Gens& glob, std::vector<Gens>& zones) const {
    if (bags.empty()) return;
    b1 = std::min(b1, bags.size() - 1);
    for (size_t b = b0; b < b1; ++b) {
        const size_t g0 = bags[b].gen, g1 = std::min<size_t>(bags[b + 1].gen, gens.size());
        Gens d;
        for (size_t g = g0; g < g1; ++g) d.put(gens[g].oper, gens[g].amt);
        if (d.has(link)) zones.push_back(d);
        else if (b == b0 && zones.empty()) glob = d;
    }
}

std::vector<Zone> SoundFont::zones(int bank, int program) const {
    const auto key = std::make_pair(bank, program);
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = zones_.find(key);
        if (it != zones_.end()) return it->second;
    }
    auto pit = index_.find(key);
    if (pit == index_.end())
        throw SF2Error(base_name(path) + " has no preset " + std::to_string(bank) + ":" + std::to_string(program));
    const size_t pi = pit->second;
    std::vector<Zone> out;
    Gens pglob;
    std::vector<Gens> pzs;
    bag_zones(pbag_, pgen_, phdr_[pi].bag, phdr_[pi + 1].bag, G_INSTRUMENT, pglob, pzs);
    const size_t n_inst = inst_.empty() ? 0 : inst_.size() - 1, n_smp = sample_count();
    auto opt = [](const Gens& a, const Gens& b, int op) -> std::optional<int32_t> {
        if (a.has(op)) return a.get(op);
        if (b.has(op)) return b.get(op);
        return std::nullopt;
    };
    for (const auto& pz : pzs) {
        if (out.size() >= MAX_ZONES) break;
        const auto [klo, khi] = rng_of(opt(pz, pglob, G_KEYRANGE));
        const auto [vlo, vhi] = rng_of(opt(pz, pglob, G_VELRANGE));
        const size_t ii = size_t(pz.get(G_INSTRUMENT) & 0xFFFF);
        if (ii >= n_inst) continue;
        Gens iglob;
        std::vector<Gens> izs;
        bag_zones(ibag_, igen_, inst_[ii].bag, inst_[ii + 1].bag, G_SAMPLE, iglob, izs);
        std::vector<std::pair<int, int32_t>> add;
        for (int k : PRESET_ADD) add.emplace_back(k, pz.has(k) ? pz.get(k) : pglob.get(k, 0));
        for (const auto& iz : izs) {
            Zone z;
            for (const auto& [op, v] : DEFAULTS) z.g.put(op, v);
            for (int op = 0; op < NGEN; ++op) {
                if (iglob.has(op)) z.g.put(op, iglob.get(op));
                if (iz.has(op)) z.g.put(op, iz.get(op));
            }
            const auto [ilo, ihi] = rng_of(z.g.has(G_KEYRANGE) ? std::optional<int32_t>(z.g.get(G_KEYRANGE)) : std::nullopt);
            const auto [jlo, jhi] = rng_of(z.g.has(G_VELRANGE) ? std::optional<int32_t>(z.g.get(G_VELRANGE)) : std::nullopt);
            z.klo = std::max(klo, ilo);
            z.khi = std::min(khi, ihi);
            z.vlo = std::max(vlo, jlo);
            z.vhi = std::min(vhi, jhi);
            const size_t si = size_t(iz.get(G_SAMPLE) & 0xFFFF);
            if (z.klo > z.khi || z.vlo > z.vhi || si >= n_smp) continue;
            z.sample = int(si);
            for (const auto& [k, v] : add)
                if (v) z.g.put(k, z.g.get(k, 0) + v);
            out.push_back(z);
            if (out.size() >= MAX_ZONES) break;
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    zones_[key] = out;
    return out;
}

std::vector<Zone> SoundFont::zones_at(int bank, int program, int key, int vel) const {
    std::vector<Zone> v;
    for (const auto& z : zones(bank, program))
        if (z.klo <= key && key <= z.khi && z.vlo <= vel && vel <= z.vhi) v.push_back(z);
    return v;
}

std::string SoundFont::sample_name(int idx) const {
    return idx >= 0 && size_t(idx) < shdr_.size() ? shdr_[size_t(idx)].name : "";
}

Vec SoundFont::pcm(int64_t a, int64_t b) const {
    a = std::max<int64_t>(0, a);
    b = std::min<int64_t>(int64_t(nsmp_), b);
    if (b <= a) return {};
    const auto key = std::make_pair(a, b);
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = pcm_.find(key);
        if (it != pcm_.end()) {
            it->second.second = ++tick_;
            return it->second.first;
        }
    }
    std::ifstream f(path, std::ios::binary);
    if (!f) throw SF2Error(base_name(path) + ": cannot be read");
    const std::string raw = read_at(f, smpl_off_ + uint64_t(a) * 2, uint64_t(b - a) * 2);
    Vec x(raw.size() / 2);
    const auto* r = reinterpret_cast<const unsigned char*>(raw.data());
    for (size_t i = 0; i < x.size(); ++i) x[i] = double(int16_t(le16(r + 2 * i))) / 32768.0;
    x.resize(size_t(b - a), 0.0);
    std::lock_guard<std::mutex> lk(mu_);
    pcm_[key] = {x, ++tick_};
    pcm_frames_ += x.size();
    while (pcm_frames_ > PCM_CACHE_FRAMES && pcm_.size() > 1) {
        auto old = std::min_element(pcm_.begin(), pcm_.end(),
                                    [](const auto& l, const auto& r2) { return l.second.second < r2.second.second; });
        pcm_frames_ -= old->second.first.size();
        pcm_.erase(old);
    }
    return x;
}

// ------------------------------------------------------------------------------------------------ playing
Stereo SoundFont::zone_voice(const Zone& z, int key, int vel, double dur, int sr, double tune_cents,
                             double decay_scale) const {
    const Gens& g = z.g;
    const SampleHeader& sh = shdr_[size_t(z.sample)];
    if (sh.type & 0x8000) return {};   // a ROM sample: its audio is not in the file
    const int64_t N = int64_t(nsmp_);
    int64_t start = int64_t(sh.start) + g[0] + 32768LL * g[4];
    int64_t end = int64_t(sh.end) + g[1] + 32768LL * g[12];
    const int64_t l0 = int64_t(sh.loop0) + g[2] + 32768LL * g[45];
    const int64_t l1 = int64_t(sh.loop1) + g[3] + 32768LL * g[50];
    start = std::max<int64_t>(0, std::min(N, start));
    end = std::max(start, std::min(N, end));
    if (end - start < 8) return {};
    const int k = (0 <= g[46] && g[46] <= 127) ? g[46] : key;
    const int v = (1 <= g[47] && g[47] <= 127) ? g[47] : vel;
    const int root = (0 <= g[58] && g[58] <= 127) ? g[58] : (sh.pitch <= 127 ? sh.pitch : 60);
    const int rate = (400 <= sh.rate && sh.rate <= 192000) ? int(sh.rate) : 44100;
    const double cents = double(k - root) * g[56] + g[51] * 100.0 + g[52] + sh.corr + tune_cents;
    const double ratio = std::pow(2.0, cents / 1200.0) * rate / sr;
    if (!(1e-3 < ratio && ratio < 64)) return {};
    const bool loop = ((g[54] & 3) == 1 || (g[54] & 3) == 3) && l1 - l0 >= 4 && start <= l0 && l0 < l1 &&
                      l1 <= end + 8;
    auto tc = [](double val, double cap = 100.0) { return val <= -12000 ? 0.0 : std::min(cap, std::pow(2.0, val / 1200.0)); };
    const double delay = tc(g[33]), attack = tc(g[34]);
    const double hold = tc(g[35] + (60 - k) * g[39]);
    const double decay = std::max(1e-3, tc(g[36] + (60 - k) * g[40])) * decay_scale;
    const double release = std::max(1e-3, tc(g[38])) * decay_scale;
    const double ysus = 1.0 - std::min(1000, std::max(0, int(g[37]))) / 1000.0;
    const size_t n_on = std::max<size_t>(1, size_t(std::max(0.0, dur) * sr));
    size_t n = n_on + size_t(std::min(release, MAX_TAIL_S) * sr) + 1;
    if (!loop) n = std::min(n, size_t(std::max(0.0, double(end - start - 2) / ratio)));
    if (n < 2) return {};
    const Vec t = tvec(n, sr);
    const double ton = double(n_on) / sr;
    auto at_on = [&](const Vec& a) { return n_on < n ? a[n_on] : a[n - 1]; };   // np.interp(ton, t, a)
    // the modulation envelope (attack convex, the rest linear), for the filter sweep and the pitch
    std::optional<Vec> menv;
    if (g[11] || g[7]) {
        const double md = tc(g[25]), ma = tc(g[26]);
        const double mh = tc(g[27] + (60 - k) * g[31]);
        const double mdec = std::max(1e-3, tc(g[28] + (60 - k) * g[32]));
        const double mrel = std::max(1e-3, tc(g[30]));
        const double msus = 1.0 - std::min(1000, std::max(0, int(g[29]))) / 1000.0;
        Vec m_on(n);
        for (size_t i = 0; i < n; ++i) {
            const double u = clip((t[i] - md) / std::max(ma, 1e-4), 0.0, 1.0);
            const double att = clip(1.0 + (40.0 / 96.0) * std::log10(std::max(u, 1e-4)), 0.0, 1.0);
            const double dec = clip(1.0 - (t[i] - (md + ma + mh)) / mdec, msus, 1.0);
            m_on[i] = t[i] < md + ma ? att : dec;
        }
        const double m_off = at_on(m_on);
        Vec me(n);
        for (size_t i = 0; i < n; ++i) me[i] = t[i] < ton ? m_on[i] : std::max(m_off - (t[i] - ton) / mrel, 0.0);
        menv = std::move(me);
    }
    Vec pos(n);
    if (menv && g[7]) {
        double acc = 0.0;
        for (size_t i = 0; i < n; ++i) {
            pos[i] = acc;
            acc += ratio * std::pow(2.0, g[7] * (*menv)[i] / 1200.0);
        }
    } else {
        for (size_t i = 0; i < n; ++i) pos[i] = double(i) * ratio;
    }
    const Vec data = pcm(start, !loop ? end + 4 : std::max(end, l1) + 4);
    if (loop) {
        const double a = double(l0 - start), b = double(l1 - start);
        for (auto& p : pos)
            if (p >= b) p = a + std::fmod(p - a, b - a);
    }
    Vec y = read_cubic(data, pos);
    // the volume envelope, as FluidSynth runs it: the attack linear in amplitude, the rest linear in dB
    const double td = delay + attack, th = delay + attack + hold;
    Vec amp_on(n);
    for (size_t i = 0; i < n; ++i) {
        const double lin = clip((t[i] - delay) / std::max(attack, 1e-4), 0.0, 1.0);
        const double val = clip(1.0 - (t[i] - th) / decay, ysus, 1.0);
        amp_on[i] = t[i] < td ? lin : std::pow(10.0, -4.8 * (1.0 - val));
    }
    const double a_off = at_on(amp_on);
    const double v_off = 1.0 + std::log10(std::max(a_off, 1e-5)) / 4.8;
    Vec amp(n);
    for (size_t i = 0; i < n; ++i) {
        if (t[i] < ton) { amp[i] = amp_on[i]; continue; }
        const double rv = clip(v_off - (t[i] - ton) / release, 0.0, 1.0);
        amp[i] = rv <= 0.0 ? 0.0 : std::pow(10.0, -4.8 * (1.0 - rv));
    }
    const size_t fade = std::min<size_t>(n, 64);
    const Vec fl = linspace(1.0, 0.0, fade);
    for (size_t i = 0; i < fade; ++i) amp[n - fade + i] *= fl[i];
    // attenuation as FluidSynth sums it: the zone's own (x0.4), the velocity curve and CC7 = 100 (4.5 dB)
    const double total = 0.04 * g[48] + 40.0 * std::log10(127.0 / std::max(1, v)) + CC7_DB;
    const double gain = std::pow(10.0, -(std::max(0.0, total) - CC7_DB) / 20.0);
    for (size_t i = 0; i < n; ++i) y[i] *= amp[i] * gain;
    // the low-pass: its cutoff in absolute cents, swept by the modulation envelope when the zone asks
    const double cut0 = std::min(13500.0, std::max(1500.0, double(g[8])));
    Vec cut(n, cut0);
    if (menv && g[11])
        for (size_t i = 0; i < n; ++i) cut[i] += g[11] * (*menv)[i];
    const double q = std::max(0.5, std::pow(10.0, (std::min(960, std::max(0, int(g[9]))) / 10.0 - 3.01) / 20.0));
    if (*std::min_element(cut.begin(), cut.end()) < 13000.0) {
        const double res = clip(std::pow(std::max(q - 0.707, 0.0) / 9.0, 2.0 / 3.0), 0.0, 1.0);
        const Vec fc = map(cut, [sr](double c) { return clip(8.176 * std::pow(2.0, c / 1200.0), 20.0, 0.45 * sr); });
        y = tv_filter(y, fc, res, "lp12", sr, 512);
    }
    const double qg = 1.0 / std::sqrt(q);   // FluidSynth's filter gain, there even when the filter is open
    const double ang = (std::min(500, std::max(-500, int(g[17]))) / 1000.0 + 0.5) * (PI / 2.0);
    Stereo out(n);
    for (size_t i = 0; i < n; ++i) {
        out.l[i] = y[i] * qg * std::cos(ang);
        out.r[i] = y[i] * qg * std::sin(ang);
    }
    return out;
}

Stereo SoundFont::render(int bank, int program, int key, int vel, double dur, int sr, double tune_cents,
                         double decay_scale) const {
    Stereo out;
    for (const auto& z : zones_at(bank, program, key, vel)) {
        Stereo w = zone_voice(z, key, vel, dur, sr, tune_cents, decay_scale);
        if (w.empty()) continue;
        if (out.empty()) out = std::move(w);
        else if (w.size() > out.size()) { w += out; out = std::move(w); }
        else out += w;
    }
    return out.empty() ? Stereo(1) : out;
}

std::vector<KitKey> SoundFont::kit_notes(int bank, int program) const {
    std::vector<KitKey> rows;
    const auto zs = zones(bank, program);
    for (int k = 0; k < 128; ++k) {
        std::vector<const Zone*> hit;
        for (const auto& z : zs)
            if (z.klo <= k && k <= z.khi && z.vlo <= 100 && 100 <= z.vhi) hit.push_back(&z);
        if (hit.empty()) continue;
        std::set<int> s;
        for (const Zone* z : hit) s.insert(z->sample);
        rows.push_back({k, sample_name(hit[0]->sample), std::vector<int>(s.begin(), s.end()), int(hit[0]->g.get(57, 0))});
    }
    return rows;
}

// ------------------------------------------------------------------------------------------------ the user's fonts
namespace {
std::mutex g_fonts_mu;
std::list<std::pair<std::string, std::shared_ptr<SoundFont>>> g_open;   // LRU, newest at the back
std::optional<std::vector<std::pair<std::string, int64_t>>> g_list_key;
std::vector<std::pair<std::string, std::string>> g_list;
}  // namespace

std::shared_ptr<SoundFont> open_font(const std::string& p) {
    std::error_code ec;
    const auto sz = fs::file_size(p, ec);
    if (ec) throw SF2Error(base_name(p) + ": not found");
    const auto mt = fs::last_write_time(p, ec).time_since_epoch().count();
    const std::string key = p + "|" + std::to_string(sz) + "|" + std::to_string(mt);
    {
        std::lock_guard<std::mutex> lk(g_fonts_mu);
        for (auto it = g_open.begin(); it != g_open.end(); ++it)
            if (it->first == key) {
                g_open.splice(g_open.end(), g_open, it);
                return g_open.back().second;
            }
    }
    std::shared_ptr<SoundFont> f;
    try {
        f = std::make_shared<SoundFont>(p);
    } catch (const SF2Error&) {
        throw;
    } catch (const std::exception& e) {
        throw SF2Error(base_name(p) + ": not a readable SoundFont (" + std::string(e.what()).substr(0, 80) + ")");
    }
    std::lock_guard<std::mutex> lk(g_fonts_mu);
    g_open.emplace_back(key, f);
    while (g_open.size() > 6) g_open.pop_front();
    return f;
}

std::vector<std::pair<std::string, std::string>> fonts() {
    const auto dirs = paths::soundfont_dirs();
    std::vector<std::pair<std::string, int64_t>> stamp;
    std::error_code ec;
    for (const auto& d : dirs)
        if (fs::is_directory(d, ec)) stamp.emplace_back(d, int64_t(fs::last_write_time(d, ec).time_since_epoch().count()));
    {
        std::lock_guard<std::mutex> lk(g_fonts_mu);
        if (g_list_key && *g_list_key == stamp) return g_list;
    }
    std::vector<std::pair<std::string, std::string>> out;
    size_t n = 0;
    for (const auto& d : dirs) {
        std::vector<std::string> files;
        try {
            for (auto it = fs::recursive_directory_iterator(d, fs::directory_options::skip_permission_denied, ec);
                 it != fs::recursive_directory_iterator(); it.increment(ec)) {
                if (ec) break;
                const auto& pth = it->path();
                const std::string fn = pth.filename().string();
                if (lower(pth.extension().string()) == ".sf2" && !fn.empty() && fn[0] != '.' &&
                    it->is_regular_file(ec))
                    files.push_back(pth.string());
                if (files.size() > 4 * MAX_FONT_FILES) break;
            }
        } catch (const fs::filesystem_error&) {
            continue;
        }
        std::sort(files.begin(), files.end());
        for (const auto& f : files) {
            if (++n > MAX_FONT_FILES) break;
            const std::string base = paths::slug(fs::path(f).stem().string(), 24);
            std::string nm = base;
            for (int k = 2; std::any_of(out.begin(), out.end(), [&](const auto& e) { return e.first == nm; }); ++k)
                nm = base.substr(0, 22) + "_" + std::to_string(k);
            out.emplace_back(nm, f);
        }
    }
    std::lock_guard<std::mutex> lk(g_fonts_mu);
    g_list_key = stamp;
    g_list = out;
    return out;
}

std::vector<std::string> font_names() {
    std::vector<std::string> v;
    for (const auto& [k, _] : fonts()) v.push_back(k);
    return v;
}

std::shared_ptr<SoundFont> find_font(const std::string& name) {
    const auto have = fonts();
    if (have.empty()) return nullptr;
    std::string p;
    if (name.empty()) p = have.front().second;
    else
        for (const auto& [k, v] : have)
            if (k == name) p = v;
    if (p.empty()) return nullptr;
    try {
        return open_font(p);
    } catch (const SF2Error&) {
        return nullptr;
    }
}

// ------------------------------------------------------------------------------------------------ manifest
namespace {
// RFC 4180 CSV -> rows of fields (quoted fields, doubled quotes, CRLF)
std::vector<std::vector<std::string>> parse_csv(const std::string& text, size_t max_rows) {
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    std::string field;
    bool q = false, any = false;
    for (size_t i = 0; i < text.size() && rows.size() < max_rows; ++i) {
        const char c = text[i];
        if (q) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') { field.push_back('"'); ++i; }
                else q = false;
            } else field.push_back(c);
            continue;
        }
        if (c == '"') { q = true; any = true; }
        else if (c == ',') { row.push_back(field); field.clear(); any = true; }
        else if (c == '\n' || c == '\r') {
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            if (any || !field.empty()) { row.push_back(field); rows.push_back(row); }
            row.clear(); field.clear(); any = false;
        } else { field.push_back(c); any = true; }
    }
    if (any || !field.empty()) { row.push_back(field); rows.push_back(row); }
    return rows;
}
std::mutex g_man_mu;
std::map<std::string, std::map<std::pair<int, int>, ManifestRow>> g_manifests;
}  // namespace

std::map<std::pair<int, int>, ManifestRow> manifest(const SoundFont& font) {
    const fs::path pth(font.path);
    std::error_code ec;
    const auto mt = fs::last_write_time(pth, ec);
    if (ec) return {};
    const std::string key = font.path + "|" + std::to_string(mt.time_since_epoch().count());
    {
        std::lock_guard<std::mutex> lk(g_man_mu);
        auto it = g_manifests.find(key);
        if (it != g_manifests.end()) return it->second;
    }
    const std::string stem = pth.stem().string();
    std::vector<fs::path> cands = {pth.parent_path() / (stem + ".csv"), pth.parent_path() / (stem + "_manifest.csv"),
                                   pth.parent_path() / (stem + ".manifest.csv")};
    {
        std::vector<fs::path> more;
        for (const auto& e : fs::directory_iterator(pth.parent_path(), ec)) {
            const std::string fn = e.path().filename().string();
            if (fn.find("manifest") != std::string::npos && lower(e.path().extension().string()) == ".csv" &&
                std::find(cands.begin(), cands.end(), e.path()) == cands.end())
                more.push_back(e.path());
        }
        std::sort(more.begin(), more.end());
        if (more.size() > 8) more.resize(8);
        cands.insert(cands.end(), more.begin(), more.end());
    }
    std::map<std::pair<int, int>, std::string> have;
    for (const auto& [b, p, n] : font.presets()) have[{b, p}] = lower(trim(n));
    std::map<std::pair<int, int>, ManifestRow> out;
    for (const auto& c : cands) {
        if (!fs::is_regular_file(c, ec) || fs::file_size(c, ec) > MANIFEST_MAX_BYTES) continue;
        std::ifstream f(c, std::ios::binary);
        std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
        const auto rows = parse_csv(text, 4097);
        if (rows.size() < 2) continue;
        const auto& head = rows[0];
        auto col = [&](const std::vector<std::string>& r, const char* nm) -> std::string {
            for (size_t i = 0; i < head.size(); ++i)
                if (head[i] == nm) return i < r.size() ? r[i] : "";
            return "";
        };
        std::map<std::pair<int, int>, ManifestRow> got;
        size_t hits = 0;
        for (size_t ri = 1; ri < rows.size(); ++ri) {
            const auto& r = rows[ri];
            int b, pg;
            try {
                size_t e1 = 0, e2 = 0;
                const std::string bs = trim(col(r, "bank")), ps = trim(col(r, "program"));
                b = std::stoi(bs, &e1);
                pg = std::stoi(ps, &e2);
                if (e1 != bs.size() || e2 != ps.size()) continue;
            } catch (const std::exception&) {
                continue;
            }
            auto h = have.find({b, pg});
            if (h != have.end() && h->second == lower(trim(col(r, "name"))).substr(0, 20)) ++hits;
            std::string src;
            for (const std::string& x : {trim(col(r, "source_file")), trim(col(r, "source_preset"))})
                if (!x.empty()) src += (src.empty() ? "" : " / ") + x;
            got[{b, pg}] = {src.substr(0, 80), trim(col(r, "role")).substr(0, 60), trim(col(r, "note")).substr(0, 160)};
        }
        if (!got.empty() && double(hits) >= 0.9 * double(got.size())) {
            out = got;
            break;
        }
    }
    std::lock_guard<std::mutex> lk(g_man_mu);
    g_manifests[key] = out;
    return out;
}

// ------------------------------------------------------------------------------------------------ writing
namespace {
void put16(std::string& d, uint16_t v) { d.push_back(char(v & 0xFF)); d.push_back(char(v >> 8)); }
void put32(std::string& d, uint32_t v) { for (int k = 0; k < 4; ++k) d.push_back(char((v >> (8 * k)) & 0xFF)); }
std::string chunk(const std::string& id, const std::string& data) {
    std::string c = id;
    put32(c, uint32_t(data.size()));
    c += data;
    if (data.size() & 1) c.push_back('\0');
    return c;
}
std::string zstr(const std::string& s, size_t n = 20) {   // UTF-8 in, latin-1 bytes out (others -> '?')
    std::string o;
    for (size_t i = 0; i < s.size() && o.size() < n - 1; ++i) {
        const unsigned char c = uint8_t(s[i]);
        if (c < 0x80) o.push_back(char(c));
        else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            const unsigned cp = ((c & 0x1F) << 6) | (uint8_t(s[i + 1]) & 0x3F);
            o.push_back(cp < 256 ? char(cp) : '?');
            ++i;
        } else if (c >= 0xC0) o.push_back('?');
    }
    o.resize(n, '\0');
    return o;
}
void atomic_write(const std::string& path, const std::string& data) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) throw SF2Error("cannot write " + base_name(path));
        f.write(data.data(), std::streamsize(data.size()));
        if (!f) throw SF2Error("cannot write " + base_name(path));
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) { fs::remove(tmp, ec); throw SF2Error("cannot write " + base_name(path)); }
}
}  // namespace

std::string write_sf2(const std::string& path, const std::vector<WPreset>& presets, const std::string& name) {
    std::string smpl, shdr, phdr, pbag, pgen, inst, ibag, igen;
    std::map<const WSample*, uint16_t> sidx;
    uint32_t pos = 0;
    size_t n_shdr = 0, n_ibag = 0, n_igen = 0, n_pbag = 0, n_pgen = 0;
    auto sample_index = [&](const WSample& s) -> uint16_t {
        auto it = sidx.find(&s);
        if (it != sidx.end()) return it->second;
        if (n_shdr >= 65535) throw SF2Error("too many samples for one SoundFont");
        const uint32_t len = uint32_t(s.data.size());
        const uint32_t l0 = s.loop ? pos + uint32_t(std::max(0, s.loop->first)) : pos;
        const uint32_t l1 = s.loop ? pos + uint32_t(std::max(0, s.loop->second)) : pos + len;
        shdr += zstr(s.name);
        put32(shdr, pos); put32(shdr, pos + len); put32(shdr, l0); put32(shdr, l1);
        put32(shdr, uint32_t(s.rate));
        shdr.push_back(char(uint8_t(std::clamp(s.root, 0, 127))));
        shdr.push_back('\0');
        put16(shdr, 0); put16(shdr, 1);
        for (int16_t v : s.data) put16(smpl, uint16_t(v));
        smpl.append(46 * 2, '\0');
        pos += len + 46;
        const uint16_t i = uint16_t(n_shdr++);
        sidx[&s] = i;
        return i;
    };
    for (size_t i = 0; i < presets.size(); ++i) {
        const auto& pr = presets[i];
        inst += zstr(pr.name.empty() ? "inst" + std::to_string(i) : pr.name);
        put16(inst, uint16_t(n_ibag));
        for (const auto& z : pr.zones) {
            if (!z.sample) throw SF2Error("a zone without a sample");
            put16(ibag, uint16_t(n_igen)); put16(ibag, 0); ++n_ibag;
            put16(igen, G_KEYRANGE); igen.push_back(char(z.keys.first)); igen.push_back(char(z.keys.second)); ++n_igen;
            put16(igen, G_VELRANGE); igen.push_back(char(z.vels.first)); igen.push_back(char(z.vels.second)); ++n_igen;
            std::map<int, int> gens = z.gens;
            if (z.sample->loop && !gens.count(54)) gens[54] = 1;
            for (const auto& [op, amt] : gens)
                if (op != G_KEYRANGE && op != G_VELRANGE && op != G_SAMPLE) {
                    put16(igen, uint16_t(op)); put16(igen, uint16_t(int16_t(amt))); ++n_igen;
                }
            put16(igen, G_SAMPLE); put16(igen, sample_index(*z.sample)); ++n_igen;
        }
        phdr += zstr(pr.name.empty() ? "preset" + std::to_string(i) : pr.name);
        put16(phdr, uint16_t(pr.program)); put16(phdr, uint16_t(pr.bank)); put16(phdr, uint16_t(n_pbag));
        put32(phdr, 0); put32(phdr, 0); put32(phdr, 0);
        put16(pbag, uint16_t(n_pgen)); put16(pbag, 0); ++n_pbag;
        put16(pgen, G_INSTRUMENT); put16(pgen, uint16_t(i)); ++n_pgen;
    }
    phdr += zstr("EOP"); put16(phdr, 0); put16(phdr, 0); put16(phdr, uint16_t(n_pbag));
    put32(phdr, 0); put32(phdr, 0); put32(phdr, 0);
    put16(pbag, uint16_t(n_pgen)); put16(pbag, 0);
    put32(pgen, 0);
    inst += zstr("EOI"); put16(inst, uint16_t(n_ibag));
    put16(ibag, uint16_t(n_igen)); put16(ibag, 0);
    put32(igen, 0);
    shdr += zstr("EOS"); shdr.append(26, '\0');
    std::string nm = zstr(name, 255);
    nm.resize(nm.find('\0') + 1);
    if (nm.size() & 1) nm.push_back('\0');   // INFO strings: an even size, zero padded
    std::string ifil;
    put16(ifil, 2); put16(ifil, 1);
    const std::string info = "INFO" + chunk("ifil", ifil) + chunk("isng", std::string("EMU8000\0", 8)) + chunk("INAM", nm);
    const std::string sdta = "sdta" + chunk("smpl", smpl);
    const std::string pdta = "pdta" + chunk("phdr", phdr) + chunk("pbag", pbag) + chunk("pmod", std::string(10, '\0')) +
                             chunk("pgen", pgen) + chunk("inst", inst) + chunk("ibag", ibag) +
                             chunk("imod", std::string(10, '\0')) + chunk("igen", igen) + chunk("shdr", shdr);
    const std::string body = "sfbk" + chunk("LIST", info) + chunk("LIST", sdta) + chunk("LIST", pdta);
    if (body.size() > 0xFFFFFFF0ull) throw SF2Error("too large for a SoundFont");
    std::string file = "RIFF";
    put32(file, uint32_t(body.size()));
    file += body;
    atomic_write(path, file);
    return path;
}

RewriteResult rewrite_samples(const std::string& src, const std::string& dst, const std::map<int, SampleEdit>& edits) {
    const auto font = open_font(src);
    std::error_code ec;
    if (fs::weakly_canonical(dst, ec) == fs::weakly_canonical(src, ec))
        throw SF2Error("the edited font is a copy: give it another name");
    const size_t n_smp = font->sample_count();
    std::vector<SampleHeader> hdr = font->sample_headers();
    const uint64_t size = fs::file_size(src, ec);
    std::ifstream f(src, std::ios::binary);
    if (!f) throw SF2Error(base_name(src) + ": cannot be read");
    unsigned char h8[8];
    f.read(reinterpret_cast<char*>(h8), 8);
    const uint64_t riff_end = std::min<uint64_t>(size, 8 + uint64_t(le32(h8 + 4)));
    const std::string tmp = dst + ".tmp";
    std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
    if (!o) throw SF2Error("cannot write " + base_name(dst));
    auto w16 = [&](uint16_t v) { char b[2] = {char(v & 0xFF), char(v >> 8)}; o.write(b, 2); };
    auto w32 = [&](uint32_t v) { char b[4]; for (int k = 0; k < 4; ++k) b[k] = char((v >> (8 * k)) & 0xFF); o.write(b, 4); };
    auto patch32 = [&](std::streamoff at, uint32_t v) {
        const auto here = o.tellp();
        o.seekp(at);
        w32(v);
        o.seekp(here);
    };
    auto copy = [&](uint64_t at, uint64_t sz) {
        std::vector<char> buf(1 << 20);
        f.clear();
        f.seekg(std::streamoff(at));
        while (sz > 0) {
            const size_t k = size_t(std::min<uint64_t>(sz, buf.size()));
            f.read(buf.data(), std::streamsize(k));
            const auto got = f.gcount();
            if (got <= 0) break;
            o.write(buf.data(), got);
            sz -= uint64_t(got);
        }
    };
    o.write("RIFF\0\0\0\0sfbk", 12);
    size_t edited = 0;
    for (const auto& c : chunks(f, 12, riff_end, size)) {
        if (c.id != "LIST" || c.size < 4) {
            o.write(c.id.data(), 4);
            w32(uint32_t(c.size));
            copy(c.at, c.size);
            if (c.size & 1) o.put('\0');
            continue;
        }
        const std::string form = read_at(f, c.at, 4);
        const std::streamoff list_at = o.tellp();
        o.write("LIST\0\0\0\0", 8);
        o.write(form.data(), 4);
        if (form == "sdta") {
            const std::streamoff smpl_at = o.tellp();
            o.write("smpl\0\0\0\0", 8);
            uint64_t pos = 0;
            for (size_t i = 0; i < n_smp; ++i) {
                const auto& sh = font->sample_headers()[i];
                std::vector<int16_t> d;
                int64_t l0, l1;
                auto ed = edits.find(int(i));
                if (ed != edits.end()) {
                    ++edited;
                    for (double v : ed->second.data)
                        d.push_back(int16_t(std::lround(std::isfinite(v) ? clip(v, -1.0, 1.0) * 32767.0 : 0.0)));
                    if (ed->second.loop) { l0 = ed->second.loop->first; l1 = ed->second.loop->second; }
                    else { l0 = 0; l1 = std::max<int64_t>(0, int64_t(d.size()) - 1); }
                } else {
                    const int64_t s0 = std::clamp<int64_t>(sh.start, 0, int64_t(font->nsmp()));
                    const int64_t s1 = std::clamp<int64_t>(sh.end, 0, int64_t(font->nsmp()));
                    if (s1 > s0) {
                        const std::string raw = read_at(f, font->smpl_offset() + uint64_t(s0) * 2, uint64_t(s1 - s0) * 2);
                        d.resize(raw.size() / 2);
                        for (size_t k = 0; k < d.size(); ++k)
                            d[k] = int16_t(le16(reinterpret_cast<const unsigned char*>(raw.data()) + 2 * k));
                    }
                    l0 = int64_t(sh.loop0) - s0;
                    l1 = int64_t(sh.loop1) - s0;
                }
                for (int16_t v : d) w16(uint16_t(v));
                for (int k = 0; k < 92; ++k) o.put('\0');
                const int64_t L = int64_t(d.size());
                if (pos + uint64_t(L) + 46 > 0xFFFFFFFFull) throw SF2Error("the edited font is too large");
                hdr[i].start = uint32_t(pos);
                hdr[i].end = uint32_t(pos + uint64_t(L));
                hdr[i].loop0 = uint32_t(pos + uint64_t(std::clamp<int64_t>(l0, 0, L)));
                hdr[i].loop1 = uint32_t(pos + uint64_t(std::clamp<int64_t>(l1, 0, L)));
                pos += uint64_t(L) + 46;
            }
            patch32(smpl_at + 4, uint32_t(pos * 2));
        } else {
            for (const auto& s : chunks(f, c.at + 4, c.at + c.size, size)) {
                if (form == "pdta" && s.id == "shdr") {
                    std::string raw;
                    for (const auto& hh : hdr) {
                        raw += hh.raw_name.size() == 20 ? hh.raw_name : zstr(hh.name);
                        put32(raw, hh.start); put32(raw, hh.end); put32(raw, hh.loop0); put32(raw, hh.loop1);
                        put32(raw, hh.rate);
                        raw.push_back(char(hh.pitch));
                        raw.push_back(char(hh.corr));
                        put16(raw, hh.link); put16(raw, hh.type);
                    }
                    o.write("shdr", 4);
                    w32(uint32_t(raw.size()));
                    o.write(raw.data(), std::streamsize(raw.size()));
                } else {
                    o.write(s.id.data(), 4);
                    w32(uint32_t(s.size));
                    copy(s.at, s.size);
                    if (s.size & 1) o.put('\0');
                }
            }
        }
        std::streamoff end_at = o.tellp();
        if ((end_at - list_at) & 1) { o.put('\0'); ++end_at; }
        patch32(list_at + 4, uint32_t(end_at - list_at - 8));
    }
    const std::streamoff total = o.tellp();
    patch32(4, uint32_t(total - 8));
    o.close();
    if (!o) { fs::remove(tmp, ec); throw SF2Error("cannot write " + base_name(dst)); }
    fs::rename(tmp, dst, ec);
    if (ec) { fs::remove(tmp, ec); throw SF2Error("cannot write " + base_name(dst)); }
    return {n_smp, edited, uint64_t(total)};
}

void rewrite_info(const std::string& src, const std::string& dst, const std::map<std::string, std::string>& info) {
    for (const auto& [k, v] : info) {
        if (k.size() != 4 || !std::all_of(k.begin(), k.end(), [](char c) { return std::isalnum(uint8_t(c)); }))
            throw SF2Error("an INFO id is four letters or digits: '" + k + "'");
        if (k == "ifil" || k == "iver") throw SF2Error("version chunks are not text: " + k);
        (void)v;
    }
    (void)open_font(src);   // it must be a readable SoundFont
    std::error_code ec;
    if (fs::weakly_canonical(dst, ec) == fs::weakly_canonical(src, ec))
        throw SF2Error("the renamed font is a copy: give it another name");
    const uint64_t size = fs::file_size(src, ec);
    std::ifstream f(src, std::ios::binary);
    unsigned char h8[12];
    f.read(reinterpret_cast<char*>(h8), 12);
    const uint64_t riff_end = std::min<uint64_t>(size, 8 + uint64_t(le32(h8 + 4)));
    std::string out = "RIFF";
    put32(out, 0);
    out += "sfbk";
    const std::string tmp = dst + ".tmp";
    std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
    if (!o) throw SF2Error("cannot write " + base_name(dst));
    o.write(out.data(), std::streamsize(out.size()));
    uint64_t total = 12;
    auto copy = [&](uint64_t at, uint64_t sz) {
        std::vector<char> buf(1 << 20);
        f.clear();
        f.seekg(std::streamoff(at));
        while (sz > 0) {
            const size_t k = size_t(std::min<uint64_t>(sz, buf.size()));
            f.read(buf.data(), std::streamsize(k));
            const auto got = f.gcount();
            if (got <= 0) break;
            o.write(buf.data(), got);
            sz -= uint64_t(got);
        }
    };
    for (const auto& c : chunks(f, 12, riff_end, size)) {
        const std::string form = c.id == "LIST" && c.size >= 4 ? read_at(f, c.at, 4) : "";
        if (form != "INFO") {
            std::string h = c.id;
            put32(h, uint32_t(c.size));
            o.write(h.data(), 8);
            copy(c.at, c.size);
            if (c.size & 1) o.put('\0');
            total += 8 + c.size + (c.size & 1);
            continue;
        }
        std::string body = "INFO";
        std::set<std::string> done;
        for (const auto& s : chunks(f, c.at + 4, c.at + c.size, size)) {
            auto it = info.find(s.id);
            if (it != info.end()) {
                if (done.insert(s.id).second) {
                    std::string v = zstr(it->second, 256);
                    v.resize(v.find('\0') + 1);
                    if (v.size() & 1) v.push_back('\0');
                    body += chunk(s.id, v);
                }
            } else {
                body += chunk(s.id, read_at(f, s.at, s.size));
            }
        }
        for (const auto& [k, v0] : info)
            if (!done.count(k)) {
                std::string v = zstr(v0, 256);
                v.resize(v.find('\0') + 1);
                if (v.size() & 1) v.push_back('\0');
                body += chunk(k, v);
            }
        const std::string lst = chunk("LIST", body);
        o.write(lst.data(), std::streamsize(lst.size()));
        total += lst.size();
    }
    o.seekp(4);
    std::string t;
    put32(t, uint32_t(total - 8));
    o.write(t.data(), 4);
    o.close();
    if (!o) { fs::remove(tmp, ec); throw SF2Error("cannot write " + base_name(dst)); }
    fs::rename(tmp, dst, ec);
    if (ec) { fs::remove(tmp, ec); throw SF2Error("cannot write " + base_name(dst)); }
}

}  // namespace pmg::dsp::sf2
