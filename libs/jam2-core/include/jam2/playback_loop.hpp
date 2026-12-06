#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>

namespace jam2 {

// Seeking beyond a passage bypasses it until the timeline returns to zero.
// Starting before/in the passage plays into it and repeats at its end.
inline std::uint64_t advance_looped_source(std::uint64_t source, std::uint64_t elapsed,
    std::uint64_t loopStart, std::uint64_t loopEnd, std::uint64_t timelineEnd) noexcept
{
    if (loopEnd <= loopStart)
        return source + std::min(elapsed, (std::numeric_limits<std::uint64_t>::max)() - source);
    timelineEnd = std::max(timelineEnd, loopEnd);
    if (source >= timelineEnd) {
        elapsed += std::min(source - timelineEnd,
            (std::numeric_limits<std::uint64_t>::max)() - elapsed);
        source = 0;
    }
    if (source >= loopEnd) {
        const auto tail = timelineEnd - source;
        if (elapsed < tail) return source + elapsed;
        elapsed -= tail;
        source = 0;
    }
    const auto beforeWrap = loopEnd - source;
    if (elapsed < beforeWrap) return source + elapsed;
    return loopStart + (elapsed - beforeWrap) % (loopEnd - loopStart);
}

} // namespace jam2
