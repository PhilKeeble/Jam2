#pragma once

#include "metronome.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <span>
#include <vector>

namespace jam2::metronome {

// Bar and beat indices are zero based. A beat here is a written unit of
// the denominator. In 6/8 at dotted-quarter tempo there are six units and
// two tempo pulses. The first bar uses the bank's existing pattern.
struct MeterChange {
    int bar = 0;
    int bpm = 120;
    int beats = 4;
    int unit = 4;
    int pulse = 1;
    int accents = 1;
    bool operator==(const MeterChange&) const = default;
};

struct MeterSegment {
    int bar = 0;
    int beat = 0;
    double seconds = 0;
    PatternSnapshot pattern{};
    int step = 0;

    double secondsPerBeat() const noexcept {
        return 60.0 / (pattern.bpm * pattern.tempo_pulse_units);
    }
    double timeAtBeat(int index) const noexcept {
        return seconds + (index - beat) * secondsPerBeat();
    }
};

// Compiled on the control thread. All lookups are immutable and bounded.
// Accumulate in seconds, rounding only the final absolute frame. Repeated
// rounding of individual beats introduces several frames of error per bar.
class MeterMap {
public:
    static constexpr int maxBeats = 512;

    static bool valid(int initialBeats, std::span<const MeterChange> changes) noexcept {
        if (initialBeats < 1 || initialBeats > 16 || changes.size() >= maxBeats) return false;
        int beat = 0, bar = 0, width = initialBeats;
        for (const auto& item : changes) {
            if (item.bar <= bar || item.bar >= maxBeats ||
                item.bpm < 1 || item.bpm > 400 || item.beats < 1 || item.beats > 16 ||
                (item.unit != 2 && item.unit != 4 && item.unit != 8 && item.unit != 16) ||
                (item.pulse != 1 && item.pulse != 3) || item.beats % item.pulse ||
                item.accents < 0 || item.accents >= (1 << item.beats)) return false;
            beat += (item.bar-bar) * width;
            if (beat >= maxBeats) return false;
            width = item.beats;
            bar = item.bar;
        }
        return true;
    }

    MeterMap(PatternSnapshot base, std::span<const MeterChange> changes) {
        base = sanitize(base);
        if (!valid(base.beats_per_bar, changes)) throw std::invalid_argument("Invalid section timing map");
        changes_.assign(changes.begin(), changes.end());
        segments_.reserve(changes.size() + 1);
        segments_.push_back({0,0,0,base});
        for (const auto& item : changes) {
            const auto& last = segments_.back();
            const int beat = last.beat + (item.bar-last.bar) * last.pattern.beats_per_bar;
            PatternSnapshot p;
            p.bpm = item.bpm;
            p.beats_per_bar = item.beats;
            p.beat_unit = item.unit;
            p.tempo_pulse_units = item.pulse;
            p.play_mask_low = (1ULL << item.beats) - 1;
            p.accent_mask_low = item.accents;
            const int step = last.step + (beat - last.beat) * last.pattern.division;
            segments_.push_back({item.bar, beat, last.timeAtBeat(beat), sanitize(p), step});
        }
    }

    std::span<const MeterChange> changes() const noexcept { return changes_; }

    const MeterSegment& atBeat(int beat) const noexcept {
        auto it = std::upper_bound(segments_.begin()+1, segments_.end(), beat,
            [](int value, const MeterSegment& s){ return value < s.beat; });
        return *std::prev(it);
    }

    const MeterSegment& atFrame(std::int64_t frame, int rate) const noexcept {
        const auto it = std::upper_bound(segments_.begin()+1, segments_.end(), frame,
            [rate](std::int64_t f, const MeterSegment& s){ return f < std::llround(s.seconds * rate); });
        return *std::prev(it);
    }

    std::int64_t frameAtBeat(int beat, int rate) const noexcept {
        if (beat <= 0 || rate <= 0) return 0;
        return std::llround(atBeat(beat).timeAtBeat(beat) * rate);
    }

    int beatAtFrame(std::int64_t frame, int rate) const noexcept {
        if (frame <= 0 || rate <= 0) return 0;
        const auto& s = atFrame(frame,rate);
        const double beat = s.beat + (double(frame)/rate - s.seconds)/s.secondsPerBeat();
        constexpr auto limit = (std::numeric_limits<int>::max)();
        if (beat >= limit-1) return limit;
        int i = std::max(s.beat,static_cast<int>(beat));
        if (frameAtBeat(i+1,rate) <= frame) ++i;
        return i;
    }

    struct ClickStep {
        const PatternSnapshot* pattern = nullptr;
        std::int64_t start = 0, end = 0;
        std::uint64_t index = 0;
        int step = 0;
    };

    ClickStep clickAtFrame(std::int64_t frame, int rate) const noexcept {
        const auto& s = atFrame(frame, rate);
        const auto& p = s.pattern;
        const double stepSeconds = s.secondsPerBeat() / p.division;
        const auto boundary = [&](std::int64_t i) {
            return std::llround((s.seconds + i * stepSeconds) * rate);
        };
        const auto estimate = (double(frame) / rate - s.seconds) / stepSeconds;
        auto local = static_cast<std::int64_t>(std::max(0.0, estimate));
        if (boundary(local + 1) <= frame) ++local;
        const auto index = std::uint64_t(s.step) + local;
        return {&p, boundary(local), boundary(local + 1), index, int(local % p.step_count)};
    }

    int barsForBeats(int beats) const noexcept {
        return barAtBeat(beats > 0 ? beats - 1 : 0) + 1;
    }

    std::int64_t framesForBars(int count, int rate) const noexcept {
        return count > 0 ? frameAtBeat(beatAtBar(count), rate) : 0;
    }

    int beatsForEnd(std::int64_t end, int rate) const noexcept {
        // Allow one frame of padding after a rounded endpoint.
        const int last = beatAtFrame(end > 1 ? end - 2 : 0, rate);
        const int bar = barAtBeat(last);
        return bar == (std::numeric_limits<int>::max)() ? bar : beatAtBar(bar + 1);
    }

    int barAtBeat(int beat) const noexcept {
        const auto& s = atBeat(beat);
        return s.bar + (std::max(beat,0)-s.beat)/s.pattern.beats_per_bar;
    }

    int beatAtBar(int bar) const noexcept {
        auto it = std::upper_bound(segments_.begin()+1, segments_.end(), bar,
            [](int value, const MeterSegment& s){ return value < s.bar; });
        const auto& s = *std::prev(it);
        return static_cast<int>(std::min<std::int64_t>((std::numeric_limits<int>::max)(),
            s.beat + std::int64_t(std::max(0,bar)-s.bar)*s.pattern.beats_per_bar));
    }

private:
    std::vector<MeterChange> changes_;
    std::vector<MeterSegment> segments_;
};

} // namespace jam2::metronome
