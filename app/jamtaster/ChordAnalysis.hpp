#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace jamtaster::native {

struct ChordSegment {
    double start = 0.0;
    double end = 0.0;
    std::string label;
    float confidenceMargin = 0.0F;
    std::string alternative;
};

struct ChordAnalysis {
    std::vector<ChordSegment> chords;
    std::size_t featureFrames = 0;
    double preprocessingSeconds = 0.0;
    double inferenceSeconds = 0.0;
    double postprocessingSeconds = 0.0;
};

} // namespace jamtaster::native
