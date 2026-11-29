#include "secondary_input.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace jam2::audio {

SecondaryInputBuffer::SecondaryInputBuffer(const SecondaryInputConfig& config, int rate)
    : channels_(config.channels.size()), capacity_(0), target_(0), rate_(rate),
      maximum_ppm_(config.maximum_correction_ppm)
{
    if ((config.backend != SecondaryInputBackend::Wasapi && config.backend != SecondaryInputBackend::Asio) ||
        config.device_id.empty() || channels_ == 0 || channels_ > 16 ||
        rate < 8000 || rate > 384000 || config.target_ms < 1 || config.target_ms > 500 ||
        config.capacity_ms < config.target_ms * 2 || config.capacity_ms > 2000 ||
        maximum_ppm_ < 0 || maximum_ppm_ > 5000)
        throw std::invalid_argument("Invalid secondary input configuration");
    for (std::size_t i = 0; i < channels_; ++i) {
        if (config.channels[i] < 0 || config.channels[i] > 1023 ||
            std::find(config.channels.begin(), config.channels.begin() + i, config.channels[i]) != config.channels.begin() + i)
            throw std::invalid_argument("Invalid or duplicate secondary input channel");
    }
    capacity_ = static_cast<std::size_t>(rate) * config.capacity_ms / 1000;
    target_ = static_cast<std::size_t>(rate) * config.target_ms / 1000;
    samples_.resize(capacity_ * channels_);
    times_.resize(capacity_);
}

void SecondaryInputBuffer::push(std::span<const std::int32_t* const> input,
    std::size_t frames, std::uint64_t time, bool discontinuity) noexcept
{
    if (input.size() != channels_ || failed_.load(std::memory_order_relaxed)) return;
    const auto write = write_.load(std::memory_order_relaxed);
    const auto read = read_.load(std::memory_order_acquire);
    const auto count = std::min(frames, capacity_ - static_cast<std::size_t>(write - read));
    for (std::size_t frame = 0; frame < count; ++frame) {
        const auto slot = (write + frame) % capacity_;
        times_[slot] = time ? time + frame * 1000000ULL / rate_ : 0;
        for (std::size_t channel = 0; channel < channels_; ++channel)
            samples_[slot * channels_ + channel] = input[channel] ? input[channel][frame] : 0;
    }
    write_.store(write + count, std::memory_order_release);
    if (count < frames) overruns_.fetch_add(frames - count, std::memory_order_relaxed);
    if (discontinuity || count < frames) {
        discontinuities_.fetch_add(1, std::memory_order_relaxed);
        generation_.fetch_add(1, std::memory_order_release);
    }
    callbacks_.fetch_add(1, std::memory_order_relaxed);
}

void SecondaryInputBuffer::pull(std::span<std::int32_t* const> output,
    std::size_t frames, std::uint64_t now) noexcept
{
    if (output.size() != channels_) return;
    for (auto* channel : output) if (!channel) return;
    const auto generation = generation_.load(std::memory_order_acquire);
    const auto write = write_.load(std::memory_order_acquire);
    auto read = read_.load(std::memory_order_relaxed);
    if (generation != seen_generation_ || failed_.load(std::memory_order_acquire)) {
        read = write;
        seen_generation_ = generation;
        phase_ = filtered_error_ = 0;
        started_ = false;
    }
    auto depth = static_cast<std::size_t>(write - read);
    filtered_error_ += std::min(1., static_cast<double>(frames) / rate_) *
        (static_cast<double>(depth) - target_ - filtered_error_);
    const auto ppm = static_cast<int>(std::clamp(filtered_error_ * 10000. / target_,
        -static_cast<double>(maximum_ppm_), static_cast<double>(maximum_ppm_)));
    correction_ppm_.store(ppm, std::memory_order_relaxed);
    if (!started_ && depth >= target_ + 2) started_ = true;
    const auto time = started_ && depth >= 2 ? times_[read % capacity_] : 0;
    age_us_.store(time && now >= time ? now - time : 0, std::memory_order_relaxed);
    std::uint64_t missing = 0;
    for (std::size_t frame = 0; frame < frames; ++frame) {
        if (!started_ || depth < 2) {
            for (auto* channel : output) channel[frame] = 0;
            ++missing; started_ = false; phase_ = 0;
            continue;
        }
        const auto a = (read % capacity_) * channels_;
        const auto b = ((read + 1) % capacity_) * channels_;
        for (std::size_t channel = 0; channel < channels_; ++channel) {
            const double first = samples_[a + channel], next = samples_[b + channel];
            output[channel][frame] = static_cast<std::int32_t>(std::clamp(
                first + (next - first) * phase_, -2147483648., 2147483647.));
        }
        phase_ += 1. + ppm / 1000000.;
        const auto advance = std::min(static_cast<std::size_t>(phase_), depth);
        phase_ -= advance; read += advance; depth -= advance;
    }
    read_.store(read, std::memory_order_release);
    underruns_.fetch_add(missing, std::memory_order_relaxed);
}

void SecondaryInputBuffer::fail(long error) noexcept
{
    error_.store(error, std::memory_order_relaxed);
    failed_.store(true, std::memory_order_release);
}

SecondaryInputStatus SecondaryInputBuffer::status() const noexcept
{
    SecondaryInputStatus s;
    s.enabled = true; s.channels = channels_; s.target_frames = target_; s.capacity_frames = capacity_;
    s.failed = failed_.load(std::memory_order_acquire); s.error = error_.load(std::memory_order_relaxed);
    const auto read = read_.load(std::memory_order_acquire);
    const auto write = write_.load(std::memory_order_acquire);
    s.queued_frames = static_cast<std::size_t>(std::min<std::uint64_t>(write - read, capacity_));
    s.callbacks = callbacks_.load(std::memory_order_relaxed);
    s.underrun_frames = underruns_.load(std::memory_order_relaxed);
    s.overrun_frames = overruns_.load(std::memory_order_relaxed);
    s.discontinuities = discontinuities_.load(std::memory_order_relaxed);
    s.source_age_us = age_us_.load(std::memory_order_relaxed);
    s.correction_ppm = correction_ppm_.load(std::memory_order_relaxed);
    return s;
}

std::string input_channel_label(std::size_t channel, std::span<const int> primary,
    const SecondaryInputConfig& secondary)
{
    const bool multiple = secondary.enabled() && !primary.empty();
    if (channel < primary.size()) return (multiple ? "Primary Device - Input " : "Input ") +
        std::to_string(primary[channel] + 1);
    channel -= primary.size();
    return (multiple ? "Secondary Device - Input " : "Input ") +
        std::to_string(channel < secondary.channels.size() ? secondary.channels[channel] + 1 : channel + 1);
}

#ifndef JAM2_PLATFORM_WINDOWS
std::unique_ptr<SecondaryInputStream> start_secondary_input(const SecondaryInputConfig&, int)
{
    throw std::runtime_error("Secondary input devices are currently supported on Windows only");
}
#endif
} // namespace jam2::audio
