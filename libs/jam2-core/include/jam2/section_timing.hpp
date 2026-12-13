#pragma once

#include "meter_map.hpp"

#include <array>
#include <atomic>
#include <memory>

namespace jam2::metronome {

// The transport still owns the source position and epoch. A scheduled bank
// swap may fall within a block, so keep the previous map until that sample.
struct SectionTiming {
    std::shared_ptr<const MeterMap> current;
    std::shared_ptr<const MeterMap> next;
    std::uint64_t switchFrame = 0;

    const MeterMap* at(std::uint64_t raw) const noexcept {
        return switchFrame && raw >= switchFrame ? next.get() : current.get();
    }
};

// One supervisor writes, one output callback reads. The consumer never
// copies or releases a shared_ptr. Exchange only the middle slot, so the
// selected snapshot stays alive until the next block even under rapid edits.
class SectionTimingExchange {
public:
    void publish(const SectionTiming& timing) noexcept {
        buffers_[writer_] = timing;
        writer_ = middle_.exchange(writer_ | ready, std::memory_order_acq_rel) & index;
    }
    const SectionTiming& beginBlock() noexcept {
        if (middle_.load(std::memory_order_acquire) & ready)
            reader_ = middle_.exchange(reader_, std::memory_order_acq_rel) & index;
        return buffers_[reader_];
    }
private:
    static constexpr unsigned ready = 4, index = 3;
    std::array<SectionTiming, 3> buffers_{};
    unsigned reader_ = 0;
    std::atomic<unsigned> middle_{1};
    unsigned writer_ = 2;
};

} // namespace jam2::metronome
