#include "pmg/midi.h"
#include <fstream>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pmg {

std::vector<uint8_t> MidiTrack::encode_vlq(uint32_t value) {
    std::vector<uint8_t> out;
    out.push_back(value & 0x7F);
    value >>= 7;
    while (value > 0) {
        out.push_back((value & 0x7F) | 0x80);
        value >>= 7;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

void MidiTrack::add_event(uint32_t tick, const std::vector<uint8_t>& data) {
    events_.push_back({tick, data});
}

void MidiTrack::note_on(uint32_t tick, uint8_t channel, uint8_t note, uint8_t velocity) {
    channel &= 0x0F;
    note &= 0x7F;
    velocity &= 0x7F;
    add_event(tick, {static_cast<uint8_t>(0x90 | channel), note, velocity});
}

void MidiTrack::note_off(uint32_t tick, uint8_t channel, uint8_t note, uint8_t velocity) {
    channel &= 0x0F;
    note &= 0x7F;
    velocity &= 0x7F;
    add_event(tick, {static_cast<uint8_t>(0x80 | channel), note, velocity});
}

void MidiTrack::program_change(uint32_t tick, uint8_t channel, uint8_t program) {
    channel &= 0x0F;
    program &= 0x7F;
    add_event(tick, {static_cast<uint8_t>(0xC0 | channel), program});
}

void MidiTrack::control_change(uint32_t tick, uint8_t channel, uint8_t controller, uint8_t value) {
    channel &= 0x0F;
    controller &= 0x7F;
    value &= 0x7F;
    add_event(tick, {static_cast<uint8_t>(0xB0 | channel), controller, value});
}

void MidiTrack::pitch_bend(uint32_t tick, uint8_t channel, int16_t value) {
    channel &= 0x0F;
    uint16_t v = static_cast<uint16_t>(value + 8192);
    v = std::min(v, static_cast<uint16_t>(16383));
    add_event(tick, {static_cast<uint8_t>(0xE0 | channel),
                     static_cast<uint8_t>(v & 0x7F),
                     static_cast<uint8_t>((v >> 7) & 0x7F)});
}

void MidiTrack::set_tempo(uint32_t tick, double bpm) {
    bpm = std::max(10.0, std::min(400.0, bpm));
    uint32_t uspq = static_cast<uint32_t>(std::round(60000000.0 / bpm));
    add_event(tick, {0xFF, 0x51, 0x03,
                     static_cast<uint8_t>((uspq >> 16) & 0xFF),
                     static_cast<uint8_t>((uspq >> 8) & 0xFF),
                     static_cast<uint8_t>(uspq & 0xFF)});
}

void MidiTrack::set_time_signature(uint32_t tick, uint8_t num, uint8_t denom) {
    uint8_t dd = 0;
    uint8_t d = denom;
    while (d > 1) { dd++; d >>= 1; }
    add_event(tick, {0xFF, 0x58, 0x04, num, dd, 24, 8});
}

void MidiTrack::set_name(const std::string& name) {
    name_ = name;
}

void MidiTrack::add_notes(const std::vector<Note>& notes, uint8_t channel) {
    for (const auto& n : notes) {
        if (n.pitch < 0 || n.pitch > 127) continue;
        if (n.velocity <= 0) continue;
        uint32_t t = static_cast<uint32_t>(std::max(0, n.tick));
        uint8_t vel = static_cast<uint8_t>(std::min(127, std::max(1, n.velocity)));
        uint8_t pit = static_cast<uint8_t>(n.pitch);
        note_on(t, channel, pit, vel);
        note_off(t + static_cast<uint32_t>(std::max(1, n.duration)), channel, pit, 0);
    }
}

std::vector<uint8_t> MidiTrack::serialize() const {
    std::vector<uint8_t> out;

    // Track name meta event at tick 0
    if (!name_.empty()) {
        auto vlq = encode_vlq(0);
        out.insert(out.end(), vlq.begin(), vlq.end());
        out.push_back(0xFF);
        out.push_back(0x03);
        auto len_vlq = encode_vlq(static_cast<uint32_t>(name_.size()));
        out.insert(out.end(), len_vlq.begin(), len_vlq.end());
        out.insert(out.end(), name_.begin(), name_.end());
    }

    // Sort events by tick (stable)
    auto sorted = events_;
    std::stable_sort(sorted.begin(), sorted.end());

    uint32_t prev_tick = 0;
    for (const auto& ev : sorted) {
        uint32_t delta = ev.tick - prev_tick;
        prev_tick = ev.tick;
        auto vlq = encode_vlq(delta);
        out.insert(out.end(), vlq.begin(), vlq.end());
        out.insert(out.end(), ev.data.begin(), ev.data.end());
    }

    // End of track
    auto vlq = encode_vlq(0);
    out.insert(out.end(), vlq.begin(), vlq.end());
    out.push_back(0xFF);
    out.push_back(0x2F);
    out.push_back(0x00);

    return out;
}

MidiFile::MidiFile(uint16_t tpb) : tpb_(tpb) {}

MidiTrack& MidiFile::add_track() {
    tracks_.emplace_back();
    return tracks_.back();
}

std::vector<uint8_t> MidiFile::serialize() const {
    std::vector<uint8_t> out;

    // MThd header
    out.push_back('M'); out.push_back('T'); out.push_back('h'); out.push_back('d');
    // Header length = 6
    out.push_back(0); out.push_back(0); out.push_back(0); out.push_back(6);
    // Format 1
    uint16_t fmt = (tracks_.size() > 1) ? 1 : 0;
    out.push_back(static_cast<uint8_t>((fmt >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(fmt & 0xFF));
    // Number of tracks
    uint16_t nt = static_cast<uint16_t>(tracks_.size());
    out.push_back(static_cast<uint8_t>((nt >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(nt & 0xFF));
    // Ticks per beat
    out.push_back(static_cast<uint8_t>((tpb_ >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(tpb_ & 0xFF));

    for (const auto& track : tracks_) {
        auto td = track.serialize();
        out.push_back('M'); out.push_back('T'); out.push_back('r'); out.push_back('k');
        uint32_t len = static_cast<uint32_t>(td.size());
        out.push_back(static_cast<uint8_t>((len >> 24) & 0xFF));
        out.push_back(static_cast<uint8_t>((len >> 16) & 0xFF));
        out.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(len & 0xFF));
        out.insert(out.end(), td.begin(), td.end());
    }
    return out;
}

bool MidiFile::write(const std::string& path) const {
    std::ofstream f(path, std::ios::binary);
    if (!f.is_open()) return false;
    auto data = serialize();
    f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    return f.good();
}

} // namespace pmg
