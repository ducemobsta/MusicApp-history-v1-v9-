#pragma once
#include "types.h"
#include <string>
#include <vector>
#include <cstdint>

namespace pmg {

struct MidiEvent {
    uint32_t tick;
    uint8_t status;
    uint8_t data1;
    uint8_t data2;
};

class MidiTrack {
public:
    void note_on(uint32_t tick, uint8_t channel, uint8_t note, uint8_t velocity);
    void note_off(uint32_t tick, uint8_t channel, uint8_t note, uint8_t velocity = 0);
    void program_change(uint32_t tick, uint8_t channel, uint8_t program);
    void control_change(uint32_t tick, uint8_t channel, uint8_t controller, uint8_t value);
    void pitch_bend(uint32_t tick, uint8_t channel, int16_t value);
    void set_tempo(uint32_t tick, double bpm);
    void set_time_signature(uint32_t tick, uint8_t numerator, uint8_t denominator);
    void set_name(const std::string& name);

    // Add notes from a list of (tick, duration, pitch, velocity) with auto note_off
    void add_notes(const std::vector<Note>& notes, uint8_t channel);

    std::vector<uint8_t> serialize() const;

private:
    struct RawEvent {
        uint32_t tick;
        std::vector<uint8_t> data;
        bool operator<(const RawEvent& o) const { return tick < o.tick; }
    };
    std::vector<RawEvent> events_;
    std::string name_;

    void add_event(uint32_t tick, const std::vector<uint8_t>& data);
    static std::vector<uint8_t> encode_vlq(uint32_t value);
};

class MidiFile {
public:
    explicit MidiFile(uint16_t tpb = 480);

    MidiTrack& add_track();
    size_t track_count() const { return tracks_.size(); }

    bool write(const std::string& path) const;
    std::vector<uint8_t> serialize() const;

private:
    uint16_t tpb_;
    std::vector<MidiTrack> tracks_;
};

} // namespace pmg
