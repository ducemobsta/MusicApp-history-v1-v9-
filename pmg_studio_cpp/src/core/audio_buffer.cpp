#include "pmg/audio_buffer.h"
#include <cmath>
#include <algorithm>

namespace pmg {

AudioBuffer::AudioBuffer(size_t frames, int channels)
    : data_(frames * channels, 0.0f), frames_(frames), channels_(channels) {}

AudioBuffer::AudioBuffer(const float* data, size_t frames, int channels)
    : data_(data, data + frames * channels), frames_(frames), channels_(channels) {}

void AudioBuffer::resize(size_t frames, int channels) {
    frames_ = frames;
    channels_ = channels;
    data_.resize(frames * channels, 0.0f);
}

void AudioBuffer::clear() { std::fill(data_.begin(), data_.end(), 0.0f); }
void AudioBuffer::fill(float val) { std::fill(data_.begin(), data_.end(), val); }

AudioBuffer AudioBuffer::to_stereo() const {
    if (channels_ == 2) return *this;
    AudioBuffer out(frames_, 2);
    for (size_t i = 0; i < frames_; ++i) {
        float v = data_[i * channels_];
        out(i, 0) = v;
        out(i, 1) = v;
    }
    return out;
}

AudioBuffer AudioBuffer::to_mono() const {
    AudioBuffer out(frames_, 1);
    for (size_t i = 0; i < frames_; ++i) {
        float sum = 0;
        for (int c = 0; c < channels_; ++c) sum += data_[i * channels_ + c];
        out(i, 0) = sum / channels_;
    }
    return out;
}

void AudioBuffer::mix_into(AudioBuffer& dest, size_t offset, float gain) const {
    size_t end = std::min(offset + frames_, dest.frames());
    int ch = std::min(channels_, dest.channels());
    for (size_t i = offset; i < end; ++i) {
        for (int c = 0; c < ch; ++c)
            dest(i, c) += (*this)(i - offset, c) * gain;
    }
}

void AudioBuffer::apply_gain(float g) {
    for (auto& s : data_) s *= g;
}

void AudioBuffer::apply_gain(const std::vector<float>& curve) {
    for (size_t i = 0; i < frames_; ++i) {
        float g = (i < curve.size()) ? curve[i] : (curve.empty() ? 1.0f : curve.back());
        for (int c = 0; c < channels_; ++c) data_[i * channels_ + c] *= g;
    }
}

void AudioBuffer::clip(float ceiling) {
    for (auto& s : data_) s = std::max(-ceiling, std::min(ceiling, s));
}

double AudioBuffer::rms() const {
    if (data_.empty()) return 0.0;
    double sum = 0;
    for (auto s : data_) sum += (double)s * s;
    return std::sqrt(sum / data_.size());
}

float AudioBuffer::peak() const {
    float p = 0;
    for (auto s : data_) p = std::max(p, std::abs(s));
    return p;
}

double AudioBuffer::rms_db() const {
    double r = rms();
    return r > 1e-12 ? 20.0 * std::log10(r) : -120.0;
}

AudioBuffer AudioBuffer::operator+(const AudioBuffer& o) const {
    AudioBuffer out = *this;
    out += o;
    return out;
}

AudioBuffer& AudioBuffer::operator+=(const AudioBuffer& o) {
    size_t n = std::min(frames_, o.frames_);
    int ch = std::min(channels_, o.channels_);
    for (size_t i = 0; i < n; ++i)
        for (int c = 0; c < ch; ++c)
            data_[i * channels_ + c] += o.data_[i * o.channels_ + c];
    return *this;
}

AudioBuffer AudioBuffer::operator*(float g) const {
    AudioBuffer out = *this;
    out.apply_gain(g);
    return out;
}

AudioBuffer AudioBuffer::zeros(size_t frames, int channels) {
    return AudioBuffer(frames, channels);
}

AudioBuffer AudioBuffer::from_interleaved(const std::vector<float>& data, int channels) {
    size_t frames = data.size() / channels;
    return AudioBuffer(data.data(), frames, channels);
}

AudioBuffer make_stereo(const AudioBuffer& buf) { return buf.to_stereo(); }

} // namespace pmg
