#include "prepared_track_source.hpp"
#include "playback_loop.hpp"
#include <algorithm>
#include <limits>
namespace jam2::audio {
PreparedTrackSource::PreparedTrackSource(std::size_t maxFrames) { for (auto& s : slots_) s.samples.resize(maxFrames); }
int PreparedTrackSource::claimLoadingSlot() { for (int i=0;i<int(kSlots);++i) { for (SlotState expected : {SlotState::Free, SlotState::Retired}) { if (slots_[i].state.compare_exchange_strong(expected,SlotState::Loading)) return i; } } return -1; }
std::int16_t* PreparedTrackSource::loadingData(int slot) { return slot>=0&&slot<int(kSlots)&&slots_[slot].state.load()==SlotState::Loading ? slots_[slot].samples.data() : nullptr; }
bool PreparedTrackSource::publishReady(int slot,std::uint64_t frames,int rate) { if(slot<0||slot>=int(kSlots)||frames>slots_[slot].samples.size()||rate<=0) return false; auto& s=slots_[slot]; if(s.state.load()!=SlotState::Loading) return false; s.frames=frames;s.sampleRate=rate;s.state.store(SlotState::Ready,std::memory_order_release);return true; }
void PreparedTrackSource::abandonLoadingSlot(int slot) noexcept
{
    if (slot < 0 || slot >= int(kSlots)) return;
    auto& s = slots_[slot];
    SlotState expected = SlotState::Loading;
    if (s.state.compare_exchange_strong(expected, SlotState::Reclaiming, std::memory_order_acq_rel)) {
        s.frames = 0;
        s.sampleRate = 0;
        s.state.store(SlotState::Free, std::memory_order_release);
    }
}
void PreparedTrackSource::abandonReadySlot(int slot) noexcept
{
    if (slot < 0 || slot >= int(kSlots)) return;
    auto& s = slots_[slot];
    SlotState expected = SlotState::Ready;
    if (s.state.compare_exchange_strong(expected, SlotState::Reclaiming, std::memory_order_acq_rel)) {
        s.frames = 0;
        s.sampleRate = 0;
        s.state.store(SlotState::Free, std::memory_order_release);
    }
}
bool PreparedTrackSource::enqueue(const Command& command)
{
    return enqueueBatch(std::span<const Command>(&command, 1));
}
bool PreparedTrackSource::enqueueBatch(std::span<const Command> commands)
{
    std::lock_guard<std::mutex> lock(producerMutex_);
    if (commands.empty()) return true;
    const bool listening = commands.front().listeningGeneration != 0;
    if (std::any_of(commands.begin(), commands.end(), [listening](const Command& command) {
        return (command.listeningGeneration != 0) != listening;
    })) return false;
    const auto enqueue = [&](auto& queue, auto& readIndex, auto& writeIndex, const auto& generation) {
        const auto capacity = static_cast<std::uint32_t>(queue.size());
        std::uint32_t write = writeIndex.load(std::memory_order_relaxed);
        const std::uint32_t read = readIndex.load(std::memory_order_acquire);
        const std::uint32_t used = (write + capacity - read) % capacity;
        if (commands.size() > capacity - 1U - used) return false;
        const auto transactionGeneration = generation.load(std::memory_order_acquire);
        for (const Command& command : commands) {
            queue[write] = command;
            queue[write].generation = transactionGeneration;
            write = (write + 1U) % capacity;
        }
        writeIndex.store(write, std::memory_order_release);
        return true;
    };
    return listening ? enqueue(listeningQueue_, listeningRead_, listeningWrite_, listeningGeneration_)
        : enqueue(queue_, read_, write_, generation_);
}

void PreparedTrackSource::cancelScheduled() noexcept
{
    generation_.fetch_add(1, std::memory_order_acq_rel);
}

void PreparedTrackSource::cancelListeningScheduled() noexcept
{
    listeningGeneration_.fetch_add(1, std::memory_order_acq_rel);
}

std::uint64_t PreparedTrackSource::PlaybackSpan::sourceAt(std::uint64_t rawFrame) const noexcept
{
    const auto elapsed = rawFrame >= frame ? rawFrame - frame : 0;
    return advance_looped_source(sourceFrame, elapsed, loopStart, loopEnd, timelineEnd);
}

int PreparedTrackSource::mix(
    std::int32_t* output,
    std::size_t frames,
    std::uint64_t callbackFrame,
    std::span<std::int32_t> stem) noexcept
{
    if (stem.size() == frames) std::fill(stem.begin(), stem.end(), 0);
    spanCallbackFrame_ = callbackFrame;
    spanCallbackFrames_ = frames;
    playbackSpanCount_ = 0;
    std::uint32_t peak = 0;
    std::size_t cursor = 0;
    while (cursor < frames) {
        const std::uint64_t currentFrame = callbackFrame + static_cast<std::uint64_t>(cursor);
        std::uint64_t lateSwapFrames = 0;
        const auto consumeDue = [&](auto& queue, auto& readIndex, const auto& writeIndex, const auto& generation) {
            const auto capacity = static_cast<std::uint32_t>(queue.size());
            for (;;) {
                const std::uint32_t read = readIndex.load(std::memory_order_relaxed);
                if (read == writeIndex.load(std::memory_order_acquire)) {
                    break;
                }
                const Command command = queue[read];
                if (command.generation != generation.load(std::memory_order_acquire)) {
                    // A cancelled Swap owns a Ready slot that no later command can
                    // activate. Release it while consuming the stale command;
                    // otherwise repeated scheduled loads permanently exhaust the
                    // fixed source slots. This is an atomic state transition only
                    // and remains safe for the real-time callback.
                    if (command.type == CommandType::Swap && command.slot < kSlots) {
                        abandonReadySlot(static_cast<int>(command.slot));
                    }
                    readIndex.store(
                        (read + 1U) % capacity,
                        std::memory_order_release);
                    continue;
                }
                if (command.targetFrame > currentFrame) {
                    break;
                }
                readIndex.store(
                    (read + 1U) % capacity,
                    std::memory_order_release);
                if (command.type == CommandType::Swap &&
                    command.slot < kSlots &&
                    slots_[command.slot].state.load(std::memory_order_acquire) == SlotState::Ready) {
                    scheduledStartFrame_.store(command.targetFrame, std::memory_order_relaxed);
                    if (active_ >= 0) {
                        slots_[active_].state.store(SlotState::Retired, std::memory_order_release);
                    }
                    active_ = static_cast<int>(command.slot);
                    slots_[active_].state.store(SlotState::Active, std::memory_order_release);
                    appliedListeningCookie_.store(command.listeningCookie, std::memory_order_release);
                    sourcePos_ = command.sourceFrame;
                    lateSwapFrames = 0;
                    if (playing_ && command.targetFrame > 0 && currentFrame > command.targetFrame &&
                        slots_[active_].frames > 0) {
                        lateSwapFrames = currentFrame - command.targetFrame;
                    }
                } else if (command.type == CommandType::Clear) {
                    if (active_ >= 0) {
                        slots_[active_].state.store(
                            SlotState::Retired, std::memory_order_release);
                    }
                    active_ = -1;
                    appliedListeningCookie_.store(0, std::memory_order_release);
                    playing_ = false;
                    sourcePos_ = 0;
                    loopStart_ = 0;
                    loopEnd_ = 0;
                    timelineEnd_ = 0;
                    lateSwapFrames = 0;
                    scheduledStartFrame_.store(0, std::memory_order_relaxed);
                    actualStartFrame_.store(0, std::memory_order_relaxed);
                } else if (command.type == CommandType::Play) {
                    scheduledStartFrame_.store(command.targetFrame, std::memory_order_relaxed);
                    playing_ = active_ >= 0;
                    actualStartFrame_.store(
                        playing_ ? currentFrame : 0,
                        std::memory_order_relaxed);
                } else if (command.type == CommandType::Stop) {
                    playing_ = false;
                } else if (command.type == CommandType::Seek) {
                    sourcePos_ = active_ >= 0 ? command.sourceFrame : 0;
                    lateSwapFrames = 0;
                } else if (command.type == CommandType::NudgeSource && active_ >= 0) {
                    const std::int64_t delta = command.levelPpm;
                    const std::uint64_t slotFrames = loopEnd_ > loopStart_
                        ? std::max({slots_[active_].frames, timelineEnd_, loopEnd_}) : slots_[active_].frames;
                    if (loopEnd_ > loopStart_ && sourcePos_ >= loopStart_ && sourcePos_ < loopEnd_) {
                        const std::int64_t loopFrames = static_cast<std::int64_t>(loopEnd_ - loopStart_);
                        std::int64_t relative = sourcePos_ >= loopStart_
                            ? static_cast<std::int64_t>(sourcePos_ - loopStart_)
                            : -static_cast<std::int64_t>(loopStart_ - sourcePos_);
                        relative += delta;
                        relative %= loopFrames;
                        if (relative < 0) {
                            relative += loopFrames;
                        }
                        sourcePos_ = loopStart_ + static_cast<std::uint64_t>(relative);
                    } else if (delta < 0) {
                        const std::uint64_t magnitude = static_cast<std::uint64_t>(-delta);
                        sourcePos_ = sourcePos_ > magnitude ? sourcePos_ - magnitude : 0ULL;
                    } else {
                        sourcePos_ = std::min(slotFrames, sourcePos_ + static_cast<std::uint64_t>(delta));
                    }
                } else if (command.type == CommandType::SetLoop) {
                    loopStart_ = command.sourceFrame;
                    loopEnd_ = command.loopEndFrame;
                    timelineEnd_ = command.timelineEndFrame;
                } else if (command.type == CommandType::SetLevel) {
                    levelPpm_ = command.levelPpm;
                }
            }
        };
        consumeDue(queue_, read_, write_, generation_);
        consumeDue(listeningQueue_, listeningRead_, listeningWrite_, listeningGeneration_);

        std::size_t segmentEnd = frames;
        const auto endAtNext = [&](const auto& queue, const auto& readIndex, const auto& writeIndex) {
            const auto read = readIndex.load(std::memory_order_relaxed);
            if (read != writeIndex.load(std::memory_order_acquire)) {
                const auto target = queue[read].targetFrame;
                if (target > currentFrame && target < callbackFrame + static_cast<std::uint64_t>(segmentEnd))
                    segmentEnd = static_cast<std::size_t>(target - callbackFrame);
            }
        };
        endAtNext(queue_, read_, write_);
        endAtNext(listeningQueue_, listeningRead_, listeningWrite_);

        const auto timelineEnd = std::max({timelineEnd_, loopEnd_, active_ >= 0 ? slots_[active_].frames : std::uint64_t{0}});
        sourcePos_ = advance_looped_source(sourcePos_, lateSwapFrames, loopStart_, loopEnd_, timelineEnd);
        if (playbackSpanCount_ < playbackSpans_.size()) {
            playbackSpans_[playbackSpanCount_++] =
                {currentFrame, sourcePos_, loopStart_, loopEnd_, timelineEnd, segmentEnd - cursor, playing_ && active_ >= 0};
        } else spanOverflows_.fetch_add(1, std::memory_order_relaxed);
        if (playing_ && active_ >= 0) {
            Slot& slot = slots_[active_];
            for (std::size_t index = cursor; index < segmentEnd; ++index) {
                if (sourcePos_ >= slot.frames) {
                    if (loopEnd_ > loopStart_) {
                        sourcePos_ = advance_looped_source(sourcePos_, 1, loopStart_, loopEnd_, timelineEnd);
                        continue;
                    } else {
                        playing_ = false;
                        break;
                    }
                }
                const auto playedFrame = sourcePos_++;
                if (loopEnd_ > loopStart_) {
                    if (playedFrame < loopEnd_ && sourcePos_ == loopEnd_) sourcePos_ = loopStart_;
                    else if (sourcePos_ == timelineEnd) sourcePos_ = 0;
                }
                const std::int64_t sample = static_cast<std::int64_t>(slot.samples[playedFrame]) << 16;
                const std::int64_t scaled = sample * levelPpm_ / 1000000;
                const std::uint64_t magnitude = scaled < 0
                    ? static_cast<std::uint64_t>(-(scaled + 1)) + 1ULL
                    : static_cast<std::uint64_t>(scaled);
                peak = static_cast<std::uint32_t>(std::max<std::uint64_t>(
                    peak,
                    std::min<std::uint64_t>(
                        magnitude,
                        static_cast<std::uint64_t>((std::numeric_limits<std::int32_t>::max)()))));
                const std::int64_t mixed = std::clamp<std::int64_t>(
                    static_cast<std::int64_t>(output[index]) + scaled,
                    (std::numeric_limits<std::int32_t>::min)(),
                    (std::numeric_limits<std::int32_t>::max)());
                output[index] = static_cast<std::int32_t>(mixed);
                if (stem.size() == frames) {
                    stem[index] = static_cast<std::int32_t>(std::clamp<std::int64_t>(
                        scaled,
                        (std::numeric_limits<std::int32_t>::min)(),
                        (std::numeric_limits<std::int32_t>::max)()));
                }
            }
        }
        cursor = segmentEnd;
    }
    playingAtomic_.store(playing_, std::memory_order_release);
    spanHighWater_.store(std::max(spanHighWater_.load(std::memory_order_relaxed),
                                  static_cast<std::uint64_t>(playbackSpanCount_)), std::memory_order_relaxed);
    sourceFrame_.store(sourcePos_, std::memory_order_relaxed);
    return static_cast<int>(
        static_cast<std::uint64_t>(peak) * 1000000ULL /
        static_cast<std::uint64_t>((std::numeric_limits<std::int32_t>::max)()));
}
}
