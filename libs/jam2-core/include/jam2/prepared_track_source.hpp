#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace jam2::audio {

// Control-thread loaded, callback-thread consumed mono PCM source.  The
// fixed slots and POD command queue keep loading and file work out of audio
// callbacks.
class PreparedTrackSource {
public:
    static constexpr std::size_t kSlots = 4;
    static constexpr std::size_t kCommandCapacity = 64;
    static constexpr std::size_t kListeningCommandCapacity = 8;
    static constexpr std::size_t kPlaybackSpanCapacity = kCommandCapacity + kListeningCommandCapacity + 1;
    struct PlaybackSpan {
        std::uint64_t frame = 0, sourceFrame = 0, loopStart = 0, loopEnd = 0, timelineEnd = 0;
        std::size_t frames = 0;
        bool playing = false;
        std::uint64_t sourceAt(std::uint64_t rawFrame) const noexcept;
    };
    enum class SlotState : std::uint8_t { Free, Loading, Ready, Active, Retired, Reclaiming };
    enum class CommandType : std::uint8_t { Swap, Clear, Play, Stop, Seek, NudgeSource, SetLoop, SetLevel };
    struct Command { CommandType type{}; std::uint32_t slot = 0; std::uint64_t targetFrame = 0; std::uint64_t sourceFrame = 0; std::uint64_t loopEndFrame = 0; std::int32_t levelPpm = 1000000; std::uint64_t generation = 0; std::uint64_t listeningGeneration = 0; std::uint64_t listeningCookie = 0; std::uint64_t timelineEndFrame = 0; };
    explicit PreparedTrackSource(std::size_t maxFrames);
    int claimLoadingSlot();
    bool publishReady(int slot, std::uint64_t frames, int sampleRate);
    void abandonLoadingSlot(int slot) noexcept;
    void abandonReadySlot(int slot) noexcept;
    std::int16_t* loadingData(int slot);
    bool enqueue(const Command& command);
    bool enqueueBatch(std::span<const Command> commands);
    void cancelScheduled() noexcept;
    void cancelListeningScheduled() noexcept;
    int mix(
        std::int32_t* output,
        std::size_t frames,
        std::uint64_t callbackFrame,
        std::span<std::int32_t> stem = {}) noexcept;
    std::uint64_t sourceFrame() const noexcept { return sourceFrame_.load(std::memory_order_relaxed); }
    std::uint64_t underruns() const noexcept { return underruns_.load(std::memory_order_relaxed); }
    std::uint64_t scheduledStartFrame() const noexcept { return scheduledStartFrame_.load(std::memory_order_relaxed); }
    std::uint64_t actualStartFrame() const noexcept { return actualStartFrame_.load(std::memory_order_relaxed); }
    bool playing() const noexcept { return playingAtomic_.load(std::memory_order_relaxed); }
    // Callback-thread only: consumed by the click renderer after this block's audio mix.
    std::span<const PlaybackSpan> playbackSpans(std::uint64_t frame, std::size_t frames) const noexcept {
        return frame == spanCallbackFrame_ && frames == spanCallbackFrames_
            ? std::span<const PlaybackSpan>(playbackSpans_.data(), playbackSpanCount_) : std::span<const PlaybackSpan>{};
    }
    std::uint64_t playbackSpanOverflows() const noexcept { return spanOverflows_.load(std::memory_order_relaxed); }
    std::uint64_t playbackSpanHighWater() const noexcept { return spanHighWater_.load(std::memory_order_relaxed); }
    std::uint64_t appliedListeningCookie() const noexcept { return appliedListeningCookie_.load(std::memory_order_acquire); }
    std::size_t listeningQueueDepth() const noexcept {
        const auto read = listeningRead_.load(std::memory_order_acquire), write = listeningWrite_.load(std::memory_order_acquire);
        return (write + kListeningCommandCapacity - read) % kListeningCommandCapacity;
    }
    bool needsProcessing() const noexcept
    {
        return playingAtomic_.load(std::memory_order_acquire) ||
            read_.load(std::memory_order_acquire) !=
                write_.load(std::memory_order_acquire) ||
            listeningRead_.load(std::memory_order_acquire) != listeningWrite_.load(std::memory_order_acquire);
    }
private:
    struct Slot { std::vector<std::int16_t> samples; std::atomic<SlotState> state{SlotState::Free}; std::uint64_t frames = 0; int sampleRate = 0; };
    std::array<Slot, kSlots> slots_;
    std::array<Command, kCommandCapacity> queue_{};
    // Listening swaps retain the current playing state and cannot block Stop
    // or be invalidated by cancellation of an ordinary transport schedule.
    std::array<Command, kListeningCommandCapacity> listeningQueue_{};
    std::atomic<std::uint32_t> listeningWrite_{0}, listeningRead_{0};
    std::atomic<std::uint64_t> appliedListeningCookie_{0};
    std::mutex producerMutex_;
    std::atomic<std::uint32_t> write_{0}, read_{0};
    std::atomic<std::uint64_t> generation_{1};
    std::atomic<std::uint64_t> listeningGeneration_{1};
    std::array<PlaybackSpan, kPlaybackSpanCapacity> playbackSpans_{};
    std::uint64_t spanCallbackFrame_ = 0;
    std::size_t spanCallbackFrames_ = 0, playbackSpanCount_ = 0;
    std::atomic<std::uint64_t> spanOverflows_{0}, spanHighWater_{0};
    int active_ = -1; bool playing_ = false; std::uint64_t sourcePos_ = 0, loopStart_ = 0, loopEnd_ = 0; std::int32_t levelPpm_ = 1000000;
    std::uint64_t timelineEnd_ = 0;
    std::atomic<std::uint64_t> sourceFrame_{0}, underruns_{0}, scheduledStartFrame_{0}, actualStartFrame_{0};
    std::atomic<bool> playingAtomic_{false};
};

} // namespace jam2::audio
