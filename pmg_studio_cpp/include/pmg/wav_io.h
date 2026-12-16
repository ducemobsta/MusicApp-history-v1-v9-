#pragma once
#include "audio_buffer.h"
#include <string>
#include <cstdint>

namespace pmg {

struct WavInfo {
    int sample_rate = 44100;
    int channels = 2;
    int bits_per_sample = 16;
    size_t frames = 0;
};

// Read a WAV file. Returns an AudioBuffer (always float, interleaved stereo).
// Supports 16-bit PCM and 32-bit float WAV.
AudioBuffer wav_read(const std::string& path, WavInfo* info_out = nullptr);

// Write an AudioBuffer to a WAV file. Default 16-bit PCM.
bool wav_write(const std::string& path, const AudioBuffer& buf,
               int sample_rate = 44100, int bits = 16);

// Write raw float data to WAV.
bool wav_write_raw(const std::string& path, const float* data,
                   size_t frames, int channels, int sample_rate = 44100, int bits = 16);

} // namespace pmg
