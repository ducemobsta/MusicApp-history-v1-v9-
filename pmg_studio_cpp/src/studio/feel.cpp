// Port of studio/feel.py and studio/techniques.py. See include/pmg/studio/feel.h.
#include "pmg/studio/feel.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

#include "pmg/pymath.h"

namespace pmg::studio {

namespace {
#include "feel_tables.inc"

double lookup(const std::vector<std::pair<std::string, double>>& m, const std::string& k, double def, bool* found = nullptr) {
    for (const auto& kv : m)
        if (kv.first == k) {
            if (found) *found = true;
            return kv.second;
        }
    if (found) *found = false;
    return def;
}

const std::unordered_map<int, std::string>& voice_of() {
    static const std::unordered_map<int, std::string> m = {
        {35, "kick"}, {36, "kick"}, {37, "snare"}, {38, "snare"}, {39, "snare"}, {40, "snare"}, {42, "hat"},
        {44, "hat"}, {46, "hat"}, {49, "cym"}, {52, "cym"}, {55, "cym"}, {57, "cym"}, {51, "ride"}, {53, "ride"},
        {59, "ride"}, {54, "perc"}, {56, "perc"}, {69, "hat"}, {70, "hat"}, {60, "perc"}, {61, "perc"},
        {62, "perc"}, {63, "perc"}, {64, "perc"}, {75, "perc"}};
    return m;
}
bool is_hat(int p) { return p == 42 || p == 44 || p == 46 || p == 69 || p == 70; }

std::string jitter_class(const std::string& role) {
    static const std::unordered_map<std::string, std::string> m = {
        {"drums", "drums"}, {"brush", "drums"}, {"bass", "bass"}, {"sub", "bass"}, {"comp", "keys"},
        {"gtr_l", "keys"}, {"gtr_r", "keys"}, {"skank", "keys"}, {"arp", "keys"}, {"glock", "keys"},
        {"pad", "pad"}, {"lead", "lead"}, {"harmony", "lead"}, {"double", "lead"}, {"counter", "lead"},
        {"brass", "lead"}};
    auto it = m.find(role);
    return it == m.end() ? "keys" : it->second;
}
bool no_feel(const std::string& role) {
    return role == "riser" || role == "revcym" || role == "impact" || role == "ambience" || role == "rain";
}
std::string part_alias(const std::string& role) {
    static const std::unordered_map<std::string, std::string> m = {
        {"gtr_l", "comp"}, {"gtr_r", "comp"}, {"skank", "comp"}, {"glock", "arp"}, {"harmony", "lead"},
        {"brass", "counter"}};
    auto it = m.find(role);
    return it == m.end() ? "" : it->second;
}
double art_ms(const std::string& art) {
    if (art == "brass") return 8;
    if (art == "bowed" || art == "voice") return 6;
    return 0;
}
long long r0(double x) { return py::to_ll(py::round0(x), 9e15); }

std::string fmt3(double x) {
    std::ostringstream o;
    o.precision(17);
    o << py::round(x, 3);
    return o.str();
}
}  // namespace

PyRandom salted_rng(long long seed, const std::string& salt) {
    PyRandom r;
    r.seed_i128((__int128)seed * 1000003 ^ (__int128)crc32(salt));
    return r;
}

// ------------------------------------------------------------------------------------------------ techniques
namespace techniques {
const std::vector<std::string> ROLL_STYLES = {"trap"};

double roll_chance(int energy) {
    switch (std::min(5, energy)) {
        case 3: return 0.35;
        case 4: return 0.6;
        case 5: return 0.8;
        default: return 0.0;
    }
}

std::vector<RollHit> hat_roll(PyRandom& rng, int energy) {
    const bool triplet = rng.random() < 0.55;
    const int per_beat = triplet ? 6 : 8;
    const double start = (energy >= 4 || rng.random() < 0.4) ? 0.0 : 0.5;
    const int count = int(py::round0(per_beat * (1.0 - start)));
    std::vector<RollHit> out;
    const int vel = 95 + 3 * (std::min(5, energy) - 4);
    for (int i = 0; i < count; ++i) {
        const int jit = int(rng.randint(-5, 5));
        int v = std::max(35, std::min(127, vel - 8 * i + jit));
        if (!triplet && i == count - 1) v = std::min(127, v + 30);
        out.push_back({py::round(start + double(i) / per_beat, 4), v});
    }
    return out;
}

std::vector<SnapHit> snap(PyRandom& rng) {
    return {{"snare", 2.0 - 0.125, 45}, {"rim", 2.0, int(rng.randint(100, 115))}};
}
}  // namespace techniques

// ------------------------------------------------------------------------------------------------ feel
const std::vector<std::pair<std::string, FeelDef>>& feels() { return FEELS_DATA; }

const FeelDef* find_feel(const std::string& group) {
    for (const auto& kv : FEELS_DATA)
        if (kv.first == group) return &kv.second;
    return nullptr;
}

Feel::Feel(const std::string& group, double bpm, long long seed, const std::string& drum_style)
    : group_(find_feel(group) ? group : "pop"), f_(find_feel(group_)), bpm_(bpm), seed_(seed),
      drum_style_(drum_style) {
    if (!std::isfinite(bpm_) || bpm_ <= 0.0) throw std::invalid_argument("feel: bpm must be a positive number");
    beat_ms_ = 60000.0 / bpm_;
    if (f_->swing != SwingKind::None) {
        unit_ = f_->swing == SwingKind::Sixteenth ? 0.5 : 1.0;
        if (f_->swing == SwingKind::Jazz8) {
            const double beat_s = 60.0 / bpm_;
            const double ratio = std::min(2.3, std::max(1.0, (beat_s - 0.1) / 0.1));
            share_ = ratio / (1.0 + ratio);
            const double solo_ratio = 1.0 + 0.55 * (ratio - 1.0);
            solo_share_ = solo_ratio / (1.0 + solo_ratio);
            solo_delay_ = (share_ - solo_share_) * beat_ms_;
        } else {
            share_ = solo_share_ = f_->swing_share;
        }
    }
    PyRandom r = salted_rng(seed_, "feel-template-" + group_);
    const double sd = lookup(f_->jitter, "drums", 0.0);
    for (const char* v : {"kick", "snare", "hat", "ride", "perc", "cym"}) {
        std::array<double, 16> a{};
        for (auto& x : a) x = sd != 0.0 ? r.gauss(0, sd) : 0.0;
        template_[v] = a;
    }
}

std::string Feel::describe_json() const {
    std::ostringstream o;
    o << "{\"group\": \"" << group_ << "\", \"swing\": ";
    if (unit_ == 0.0)
        o << "null";
    else
        o << "{\"unit\": \"" << (unit_ == 0.5 ? "16th" : "8th") << "\", \"share\": " << fmt3(share_)
          << ", \"lead_share\": " << fmt3(solo_share_) << "}";
    o << ", \"programmed\": " << (f_->programmed ? "true" : "false") << "}";
    return o.str();
}

double Feel::warp(double beat, double share) const {
    if (unit_ == 0.0 || std::fabs(share - 0.5) < 1e-9) return beat;
    const double u = unit_;
    const double k = std::floor(beat / u + 1e-9);
    const double x = beat / u - k;
    const double y = x < 0.5 ? x * (share / 0.5) : share + (x - 0.5) * ((1.0 - share) / 0.5);
    return (k + y) * u;
}

long long Feel::ms_to_ticks(double ms) const { return r0(ms / beat_ms_ * TPB); }

std::vector<TickNote> Feel::place(const std::string& role, const std::vector<BeatNote>& notes_in, int program,
                                  const std::string& art) const {
    for (const auto& n : notes_in)
        if (!std::isfinite(n.beat) || !std::isfinite(n.dur) || !std::isfinite(n.vel) || std::fabs(n.beat) > 1e9 ||
            std::fabs(n.dur) > 1e9)
            throw std::invalid_argument("feel: note beat/dur/vel must be finite and in range");
    std::vector<BeatNote> notes = notes_in;
    std::sort(notes.begin(), notes.end(), [](const BeatNote& a, const BeatNote& b) {
        if (a.beat != b.beat) return a.beat < b.beat;
        if (a.dur != b.dur) return a.dur < b.dur;
        if (a.pitch != b.pitch) return a.pitch < b.pitch;
        return a.vel < b.vel;
    });
    std::vector<TickNote> res;
    if (no_feel(role)) {
        for (const auto& n : notes)
            res.push_back({r0(n.beat * TPB), std::max(10LL, r0(n.dur * TPB)), n.pitch, int(n.vel)});
        return res;
    }
    const FeelDef& f = *f_;
    const bool drums = role == "drums" || role == "brush";
    const double sigma = lookup(f.jitter, jitter_class(role), 0.0);
    bool found = false;
    double base = lookup(f.part, role, 0.0, &found);
    if (!found) base = lookup(f.part, part_alias(role), 0.0);
    if (!drums) base += art_ms(art);
    if (role == "brush") base = lookup(f.drum, "snare", 0.0);
    const bool solo = (role == "lead" || role == "harmony" || role == "double" || role == "brass") && solo_delay_ > 0;
    const double share = solo ? solo_share_ : share_;
    std::vector<Work> out;
    out.reserve(notes.size());
    for (const auto& n : notes) {
        const double b = n.beat, d = n.dur;
        const int p = n.pitch;
        PyRandom r = salted_rng(seed_, "feel|" + role + "|" + std::to_string(r0(b * 960)) + "|" + std::to_string(p));
        const long long step = py::mod(r0(b * 4), 16LL);
        const bool on16 = std::fabs(b * 4 - py::round0(b * 4)) < 1e-6;
        double ms = base;
        if (drums && role == "drums") {
            auto it = voice_of().find(p);
            const std::string voice = it == voice_of().end() ? "perc" : it->second;
            ms += lookup(f.drum, voice, 0.0);
            if (f.programmed && on16)
                ms += template_.at(voice)[size_t(step)];
            else if (sigma != 0.0)
                ms += r.gauss(0, sigma);
            if (voice == "kick" && std::fabs(py::mod(b, 1.0)) < 1e-6 && ms < 0 && b < 1e-6) ms = 0.0;
        } else {
            if (sigma != 0.0) ms += r.gauss(0, sigma);
            if (solo && std::fabs(py::mod(b, 1.0)) < 1e-6) ms += solo_delay_;
        }
        const double st_b = warp(b, share);
        const double end_b = warp(b + d, share);
        const long long st = r0(st_b * TPB) + ms_to_ticks(ms);
        const long long du = std::max(10LL, r0(end_b * TPB) - r0(st_b * TPB));
        const double vj = f.vel;
        double v2 = n.vel + (vj != 0.0 ? py::round0(r.gauss(0, vj * 0.6)) : 0.0);
        if (drums && is_hat(p) && f.has_hat_accent && on16) v2 = py::round0(v2 * f.hat_accent[size_t(step % 4)]);
        const int vel = int(py::to_ll(std::min(127.0, std::max(1.0, v2))));
        out.push_back({std::max(0LL, st), du, p, vel, b});
    }
    strum_and_roll(role, out, program, art);
    std::stable_sort(out.begin(), out.end(), [](const Work& a, const Work& b) {
        if (a.st != b.st) return a.st < b.st;
        return a.p < b.p;
    });
    for (const auto& w : out) res.push_back({w.st, w.du, w.p, w.v});
    return res;
}

void Feel::strum_and_roll(const std::string& role, std::vector<Work>& out, int program, const std::string& art) const {
    const bool guitar = (24 <= program && program <= 31) || role == "gtr_l" || role == "gtr_r" || role == "skank";
    const bool keys = art == "keys" || program <= 7 || program == 46;
    if (!(role == "comp" || role == "pad" || role == "gtr_l" || role == "gtr_r" || role == "skank" || role == "arp" ||
          role == "lead"))
        return;
    std::vector<std::pair<long long, std::vector<size_t>>> groups;   // insertion order, like a dict
    for (size_t i = 0; i < out.size(); ++i) {
        const long long key = r0(out[i].b * 96);
        auto it = std::find_if(groups.begin(), groups.end(), [&](const auto& g) { return g.first == key; });
        if (it == groups.end())
            groups.push_back({key, {i}});
        else
            it->second.push_back(i);
    }
    for (const auto& [key, idx] : groups) {
        if (idx.size() < 3) continue;
        const double b = double(key) / 96.0;
        long long t0 = out[idx[0]].st;
        for (size_t i : idx) t0 = std::min(t0, out[i].st);
        if (guitar && f_->strum != 0.0 && role != "lead") {
            const bool down = std::fabs(b * 2 - py::round0(b * 2)) < 1e-6 && py::mod(r0(b * 2), 2LL) == 0;
            std::vector<size_t> order = idx;
            if (down)
                std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t c) { return out[a].p < out[c].p; });
            else
                std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t c) { return out[a].p > out[c].p; });
            const long long gap = ms_to_ticks(f_->strum);
            for (size_t k = 0; k < order.size(); ++k) {
                Work& w = out[order[k]];
                const long long kk = (long long)k;
                w.st = t0 + kk * gap;
                w.du = std::max(10LL, w.du - kk * gap);
                w.v = int(std::max(1LL, (long long)w.v - (down ? 2 * kk : 8 + kk)));
            }
        } else if (keys && f_->roll != 0.0) {
            long long longest = 0;
            for (size_t i : idx) longest = std::max(longest, out[i].du);
            if (longest < 2 * TPB) continue;
            PyRandom r = salted_rng(seed_, "roll|" + role + "|" + std::to_string(key));
            if (r.random() < f_->roll) {
                std::vector<size_t> order = idx;
                std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t c) { return out[a].p < out[c].p; });
                const long long gap = ms_to_ticks(28 + 10 * r.random());
                for (size_t k = 0; k < order.size(); ++k) {
                    Work& w = out[order[k]];
                    w.st = t0 + (long long)k * gap;
                    w.du = std::max(10LL, w.du - (long long)k * gap);
                }
            }
        }
    }
}

std::vector<CCEvent> Feel::pedal(const std::vector<double>& chord_starts, const std::vector<Stop>& stops,
                                 double end_beat, bool loop) const {
    std::vector<CCEvent> ev;
    if (!f_->pedal) return ev;
    const long long lag = std::max(8LL, ms_to_ticks(45));
    std::set<long long> cuts;
    for (double c : chord_starts) cuts.insert(r0(c * TPB));
    std::map<long long, long long> resume;
    for (const auto& s : stops) {
        cuts.insert(r0(s.start * TPB));
        resume[r0(s.start * TPB)] = r0(s.resume * TPB);
    }
    for (long long t : cuts) {
        ev.push_back({std::max(0LL, t - 2), 64, 0});
        auto it = resume.find(t);
        ev.push_back({(it == resume.end() ? t : it->second) + lag, 64, 127});
    }
    const long long end = r0(end_beat * TPB);
    if (loop) ev.push_back({std::max(0LL, end - 2), 64, 0});
    std::sort(ev.begin(), ev.end(), [](const CCEvent& a, const CCEvent& b) {
        if (a.tick != b.tick) return a.tick < b.tick;
        if (a.cc != b.cc) return a.cc < b.cc;
        return a.value < b.value;
    });
    return ev;
}

}  // namespace pmg::studio
