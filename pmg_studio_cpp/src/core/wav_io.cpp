#include "pmg/wav_io.h"
#include <fstream>
#include <cstring>
#include <cmath>
#include <algorithm>

namespace pmg {

namespace {

struct RiffHeader {
    char riff[4];
    uint32_t file_size;
    char wave[4];
};

struct FmtChunk {
    char id[4];
    uint32_t size;
    uint16_t audio_format;
    uint16_t channels;
    uint32_t sample_rate;
    uint32_t byte_rate;
    uint16_t block_align;
    uint16_t bits_per_sample;
};

template<typename T>
void write_le(std::ofstream& f, T val) {
    f.write(reinterpret_cast<const char*>(&val), sizeof(T));
}

template<typename T>
T read_le(std::ifstream& f) {
    T val = 0;
    f.read(reinterpret_cast<char*>(&val), sizeof(T));
    return val;
}

} // anonymous namespace

AudioBuffer wav_read(const std::string& path, WavInfo* info_out) {
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return AudioBuffer();

    RiffHeader rh;
    f.read(reinterpret_cast<char*>(&rh), sizeof(rh));
    if (std::memcmp(rh.riff, "RIFF", 4) != 0 || std::memcmp(rh.wave, "WAVE", 4) != 0)
        return AudioBuffer();

    uint16_t audio_format = 1;
    uint16_t channels = 2;
    uint32_t sample_rate = 44100;
    uint16_t bits_per_sample = 16;
    bool found_fmt = false;

    while (f.good()) {
        char chunk_id[4];
        f.read(chunk_id, 4);
        if (!f.good()) break;
        uint32_t chunk_size = read_le<uint32_t>(f);

        if (std::memcmp(chunk_id, "fmt ", 4) == 0) {
            audio_format = read_le<uint16_t>(f);
            channels = read_le<uint16_t>(f);
            sample_rate = read_le<uint32_t>(f);
            read_le<uint32_t>(f); // byte_rate
            read_le<uint16_t>(f); // block_align
            bits_per_sample = read_le<uint16_t>(f);
            if (chunk_size > 16) {
                f.seekg(static_cast<std::streamoff>(chunk_size - 16), std::ios::cur);
            }
            found_fmt = true;
        } else if (std::memcmp(chunk_id, "data", 4) == 0 && found_fmt) {
            if (channels == 0 || channels > 16) return AudioBuffer();
            if (bits_per_sample != 16 && bits_per_sample != 24 && bits_per_sample != 32)
                return AudioBuffer();

            size_t bytes_per_sample = bits_per_sample / 8;
            size_t frame_size = bytes_per_sample * channels;
            if (frame_size == 0) return AudioBuffer();
            size_t num_frames = chunk_size / frame_size;
            if (num_frames > 500000000) return AudioBuffer(); // sanity limit ~11000s stereo

            AudioBuffer buf(num_frames, channels);
            if (info_out) {
                info_out->sample_rate = static_cast<int>(sample_rate);
                info_out->channels = channels;
                info_out->bits_per_sample = bits_per_sample;
                info_out->frames = num_frames;
            }

            if (audio_format == 3 && bits_per_sample == 32) {
                // IEEE float
                for (size_t i = 0; i < num_frames; ++i) {
                    for (int c = 0; c < channels; ++c) {
                        float val;
                        f.read(reinterpret_cast<char*>(&val), 4);
                        buf(i, c) = val;
                    }
                }
            } else if (bits_per_sample == 16) {
                for (size_t i = 0; i < num_frames; ++i) {
                    for (int c = 0; c < channels; ++c) {
                        int16_t val = read_le<int16_t>(f);
                        buf(i, c) = static_cast<float>(val) / 32768.0f;
                    }
                }
            } else if (bits_per_sample == 24) {
                for (size_t i = 0; i < num_frames; ++i) {
                    for (int c = 0; c < channels; ++c) {
                        uint8_t b[3];
                        f.read(reinterpret_cast<char*>(b), 3);
                        int32_t val = (static_cast<int32_t>(b[2]) << 24) |
                                      (static_cast<int32_t>(b[1]) << 16) |
                                      (static_cast<int32_t>(b[0]) << 8);
                        val >>= 8;
                        buf(i, c) = static_cast<float>(val) / 8388608.0f;
                    }
                }
            } else if (audio_format == 1 && bits_per_sample == 32) {
                // 32-bit int PCM
                for (size_t i = 0; i < num_frames; ++i) {
                    for (int c = 0; c < channels; ++c) {
                        int32_t val = read_le<int32_t>(f);
                        buf(i, c) = static_cast<float>(val) / 2147483648.0f;
                    }
                }
            }
            return buf.to_stereo();
        } else {
            f.seekg(static_cast<std::streamoff>(chunk_size), std::ios::cur);
        }
    }
    return AudioBuffer();
}

bool wav_write(const std::string& path, const AudioBuffer& buf, int sample_rate, int bits) {
    return wav_write_raw(path, buf.data(), buf.frames(), buf.channels(), sample_rate, bits);
}

bool wav_write_raw(const std::string& path, const float* data,
                   size_t frames, int channels, int sample_rate, int bits) {
    if (!data || frames == 0 || channels <= 0 || channels > 16) return false;
    if (bits != 16 && bits != 32) bits = 16;

    std::ofstream f(path, std::ios::binary);
    if (!f.is_open()) return false;

    uint16_t audio_format = (bits == 32) ? 3 : 1; // 3 = IEEE float
    uint16_t ch = static_cast<uint16_t>(channels);
    uint16_t bps = static_cast<uint16_t>(bits);
    uint32_t sr = static_cast<uint32_t>(sample_rate);
    uint16_t block_align = ch * (bps / 8);
    uint32_t byte_rate = sr * block_align;
    uint32_t data_size = static_cast<uint32_t>(frames) * block_align;
    uint32_t file_size = 36 + data_size;

    // RIFF header
    f.write("RIFF", 4);
    write_le(f, file_size);
    f.write("WAVE", 4);

    // fmt chunk
    f.write("fmt ", 4);
    write_le<uint32_t>(f, 16);
    write_le(f, audio_format);
    write_le(f, ch);
    write_le(f, sr);
    write_le(f, byte_rate);
    write_le(f, block_align);
    write_le(f, bps);

    // data chunk
    f.write("data", 4);
    write_le(f, data_size);

    if (bits == 32) {
        f.write(reinterpret_cast<const char*>(data), frames * channels * 4);
    } else {
        for (size_t i = 0; i < frames * static_cast<size_t>(channels); ++i) {
            float v = std::max(-1.0f, std::min(1.0f, data[i]));
            int16_t s = static_cast<int16_t>(v * 32767.0f);
            write_le(f, s);
        }
    }
    return f.good();
}

} // namespace pmg
