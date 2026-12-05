#pragma once
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>

namespace jam2::audio
{
// Capture and render callbacks may use different threads. One lock-free word
// publishes a sample's accumulated PCM16 sum, most recent input and pass tag.
// This lets render exclude this pass even when capture runs ahead of render.
class LiveLoopOverdub final
{
public:
    bool configure(std::uint64_t frames, int rate, std::uint64_t gateStart, std::uint64_t gateEnd,
                   int levelPpm, std::string& error)
    {
        enabled_.store(false);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
        while (readers_.load() != 0)
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                error = "overdub callback did not become idle";
                return false;
            }
            std::this_thread::yield();
        }
        if (!frames)
        {
            samples_.reset();
            frames_ = 0;
            return true;
        }
        if (rate <= 0 || frames < static_cast<std::uint64_t>(rate) / 100 ||
            frames > static_cast<std::uint64_t>(rate) * 300 || gateStart >= frames || gateStart >= gateEnd ||
            gateEnd - gateStart > frames)
        {
            error = "overdub requires a loop between 10 ms and 5 minutes with a valid recording window";
            return false;
        }
        try
        {
            auto buffer = std::make_unique<std::atomic<std::uint64_t>[]>(static_cast<std::size_t>(frames));
            for (std::uint64_t i = 0; i < frames; ++i)
                buffer[i].store(0, std::memory_order_relaxed);
            samples_ = std::move(buffer);
        }
        catch (const std::exception& ex)
        {
            error = ex.what();
            return false;
        }
        frames_ = frames;
        gateStart_ = gateStart;
        gateEnd_ = gateEnd;
        levelPpm_ = std::clamp(levelPpm, 0, 16000000);
        start_.store((std::numeric_limits<std::uint64_t>::max)());
        monitorEnd_.store((std::numeric_limits<std::uint64_t>::max)());
        enabled_.store(true);
        return true;
    }
    void start_at(std::uint64_t frame) noexcept
    {
        start_.store(frame);
    }
    void end_monitor_at(std::uint64_t frame) noexcept
    {
        if (!frame)
            enabled_.store(false);
        else
            monitorEnd_.store(frame);
    }
    void clear() noexcept
    {
        enabled_.store(false);
    }
    bool enabled() const noexcept
    {
        return enabled_.load();
    }
    bool monitoring_at(std::uint64_t frame) const noexcept
    {
        return enabled_.load() && frame >= start_.load() && frame < monitorEnd_.load();
    }
    std::uint64_t frames() const noexcept
    {
        return publishedFrames_.load(std::memory_order_relaxed);
    }
    void publish_stats() noexcept
    {
        publishedFrames_.store(frames_, std::memory_order_relaxed);
    }
    void capture(std::uint64_t frame, std::span<const std::int32_t> input) noexcept
    {
        Access access(*this);
        if (!access)
            return;
        const auto start = start_.load();
        for (std::size_t i = 0; i < input.size(); ++i)
        {
            if (frame + i < start)
                continue;
            const auto elapsed = frame + i - start, index = elapsed % frames_;
            if (gateEnd_ <= frames_ ? index < gateStart_ || index >= gateEnd_
                                    : index < gateStart_ && index >= gateEnd_ % frames_)
                continue;
            const auto tag = static_cast<std::uint16_t>(elapsed / frames_ + 1);
            const auto old = samples_[index].load(std::memory_order_relaxed);
            std::int64_t sum = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(old >> 32));
            if (static_cast<std::uint16_t>(old) == tag)
                sum -= std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(old >> 16));
            const auto sample = static_cast<std::int16_t>(std::clamp(input[i] >> 16, -32768, 32767));
            sum = std::clamp<std::int64_t>(sum + sample, (std::numeric_limits<std::int32_t>::min)(),
                                           (std::numeric_limits<std::int32_t>::max)());
            const auto word = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(sum)) << 32) |
                              (static_cast<std::uint64_t>(static_cast<std::uint16_t>(sample)) << 16) | tag;
            samples_[index].store(word, std::memory_order_relaxed);
        }
    }
    void mix(std::uint64_t frame, std::span<std::int32_t> output) noexcept
    {
        Access access(*this);
        if (!access)
            return;
        const auto start = start_.load(), end = monitorEnd_.load();
        for (std::size_t i = 0; i < output.size(); ++i)
        {
            if (frame + i < start || frame + i >= end || frame + i - start < frames_)
                continue;
            const auto elapsed = frame + i - start, index = elapsed % frames_;
            if (gateEnd_ <= frames_ ? index < gateStart_ || index >= gateEnd_
                                    : index < gateStart_ && index >= gateEnd_ % frames_)
                continue;
            const auto word = samples_[index].load(std::memory_order_relaxed);
            std::int64_t sum = std::bit_cast<std::int32_t>(static_cast<std::uint32_t>(word >> 32));
            if (static_cast<std::uint16_t>(word) == static_cast<std::uint16_t>(elapsed / frames_ + 1))
                sum -= std::bit_cast<std::int16_t>(static_cast<std::uint16_t>(word >> 16));
            // Split the quotient before Q31 conversion: a heavily layered,
            // high-gain loop must saturate without overflowing the product.
            const auto scaled = sum * levelPpm_;
            const auto q31 = (scaled / 1000000) * 65536 + (scaled % 1000000) * 65536 / 1000000;
            const auto sample = static_cast<std::int64_t>(output[i]) + q31;
            output[i] = static_cast<std::int32_t>(
                std::clamp<std::int64_t>(sample, (std::numeric_limits<std::int32_t>::min)(),
                                         (std::numeric_limits<std::int32_t>::max)()));
        }
    }

private:
    struct Access
    {
        LiveLoopOverdub& owner;
        bool active = false;
        explicit Access(LiveLoopOverdub& o) noexcept : owner(o)
        {
            if (!owner.enabled_.load())
                return;
            owner.readers_.fetch_add(1);
            active = owner.enabled_.load();
            if (!active)
                owner.readers_.fetch_sub(1);
        }
        ~Access()
        {
            if (active)
                owner.readers_.fetch_sub(1);
        }
        explicit operator bool() const noexcept
        {
            return active;
        }
    };
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    std::unique_ptr<std::atomic<std::uint64_t>[]> samples_;
    std::uint64_t frames_ = 0, gateStart_ = 0, gateEnd_ = 0;
    int levelPpm_ = 720000;
    std::atomic<bool> enabled_{false};
    std::atomic<int> readers_{0};
    std::atomic<std::uint64_t> start_{0}, monitorEnd_{0}, publishedFrames_{0};
};
} // namespace jam2::audio
