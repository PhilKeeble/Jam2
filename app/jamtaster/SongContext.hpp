#pragma once

#include "Postprocess.hpp"

namespace jamtaster::native {

struct SongReview {
    std::vector<double> boundaries;
    int rhythmChanges = 0;
    int chordChanges = 0;
};

// Full analysis only. Consume detected attacks before drum repair.
SongReview reviewSong(Analysis& analysis, double duration,
    const std::map<std::string, AudioBuffer>& stems);
int reviewRepeatedChords(Analysis& analysis);
void applyReturnBoundaries(Analysis& analysis, const std::vector<double>& boundaries,
    double duration);

} // namespace jamtaster::native
