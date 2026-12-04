#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace jam2::audio {

enum class SecondaryInputBackend : std::uint8_t { None, Wasapi, Asio, CoreAudio };

struct SecondaryInputConfig {
    SecondaryInputBackend backend = SecondaryInputBackend::None;
    std::string device_id;
    std::vector<int> channels{0};
    long buffer_frames = 64;
    int target_ms = 20;
    int capacity_ms = 200;
    int maximum_correction_ppm = 2000;
    bool enabled() const noexcept { return backend != SecondaryInputBackend::None; }
    bool operator==(const SecondaryInputConfig&) const = default;
};

struct SecondaryInputStatus {
    bool enabled = false;
    bool coreaudio_managed = false; // Queue/correction fields do not apply to native CoreAudio aggregation.
    bool failed = false;
    long error = 0;
    std::size_t channels = 0;
    std::size_t queued_frames = 0;
    std::size_t target_frames = 0;
    std::size_t capacity_frames = 0;
    std::uint64_t callbacks = 0;
    std::uint64_t underrun_frames = 0;
    std::uint64_t overrun_frames = 0;
    std::uint64_t discontinuities = 0;
    std::uint64_t source_age_us = 0;
    int correction_ppm = 0;
};

// One capture producer and one primary-callback consumer. Storage is immutable
// after construction. Neither side waits for the other or allocates.
class SecondaryInputBuffer final {
public:
    SecondaryInputBuffer(const SecondaryInputConfig& config, int sample_rate);
    std::size_t channel_count() const noexcept { return channels_; }
    void push(std::span<const std::int32_t* const> input, std::size_t frames,
        std::uint64_t first_sample_time_us = 0, bool discontinuity = false) noexcept;
    void pull(std::span<std::int32_t* const> output, std::size_t frames,
        std::uint64_t now_us) noexcept;
    void fail(long error) noexcept;
    SecondaryInputStatus status() const noexcept;
private:
    std::size_t channels_, capacity_, target_;
    int rate_, maximum_ppm_;
    std::vector<std::int32_t> samples_;
    std::vector<std::uint64_t> times_;
    alignas(64) std::atomic<std::uint64_t> write_{0};
    alignas(64) std::atomic<std::uint64_t> read_{0};
    std::atomic<std::uint64_t> generation_{0}, callbacks_{0}, overruns_{0}, discontinuities_{0};
    std::atomic<std::uint64_t> underruns_{0}, age_us_{0};
    std::atomic<int> correction_ppm_{0};
    std::atomic<long> error_{0};
    std::atomic<bool> failed_{false};
    // Consumer-owned state.
    std::uint64_t seen_generation_ = 0;
    double phase_ = 0, filtered_error_ = 0;
    bool started_ = false;
};

class SecondaryInputStream {
public:
    virtual ~SecondaryInputStream() = default;
    SecondaryInputBuffer& buffer() noexcept { return buffer_; }
protected:
    SecondaryInputStream(const SecondaryInputConfig& config, int rate) : buffer_(config, rate) {}
    SecondaryInputBuffer buffer_;
};

std::unique_ptr<SecondaryInputStream> start_secondary_input(const SecondaryInputConfig& config, int rate);
std::unique_ptr<SecondaryInputStream> start_wasapi_secondary_input(const SecondaryInputConfig& config, int rate);

// Channel positions here are indexes into the primary/secondary selections.
std::string input_channel_label(std::size_t channel, std::span<const int> primary,
    const SecondaryInputConfig& secondary);

} // namespace jam2::audio
