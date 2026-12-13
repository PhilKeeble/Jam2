#pragma once

#include "Wav.hpp"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace jamtaster::native {

class Acceleration;
struct Matrix;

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

class ChordMini {
public:
    ChordMini(const std::filesystem::path& modelPath, int threads, Acceleration* acceleration = nullptr);
    ~ChordMini();
    [[nodiscard]] ChordAnalysis analyze(const AudioBuffer& audio, Matrix* features = nullptr);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace jamtaster::native
