#pragma once
#include "types.h"

namespace pmg {

class AudioBuffer {
public:
    AudioBuffer() = default;
    explicit AudioBuffer(size_t frames, int channels = 2);
    AudioBuffer(const float* data, size_t frames, int channels = 2);

    size_t frames() const { return frames_; }
    int channels() const { return channels_; }
    size_t size() const { return data_.size(); }
    bool empty() const { return frames_ == 0; }

    float& operator()(size_t frame, int ch) { return data_[frame * channels_ + ch]; }
    float operator()(size_t frame, int ch) const { return data_[frame * channels_ + ch]; }

    float* data() { return data_.data(); }
    const float* data() const { return data_.data(); }
    float* channel_ptr(int ch, size_t frame = 0) { return &data_[frame * channels_ + ch]; }

    void resize(size_t frames, int channels = 2);
    void clear();
    void fill(float val);

    AudioBuffer to_stereo() const;
    AudioBuffer to_mono() const;
    void mix_into(AudioBuffer& dest, size_t offset = 0, float gain = 1.0f) const;
    void apply_gain(float g);
    void apply_gain(const std::vector<float>& curve);
    void clip(float ceiling = 1.0f);

    double rms() const;
    float peak() const;
    double rms_db() const;

    AudioBuffer operator+(const AudioBuffer& o) const;
    AudioBuffer& operator+=(const AudioBuffer& o);
    AudioBuffer operator*(float g) const;

    static AudioBuffer zeros(size_t frames, int channels = 2);
    static AudioBuffer from_interleaved(const std::vector<float>& data, int channels);

private:
    std::vector<float> data_;
    size_t frames_ = 0;
    int channels_ = 2;
};

AudioBuffer make_stereo(const AudioBuffer& buf);

} // namespace pmg
