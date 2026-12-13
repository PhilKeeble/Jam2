#pragma once

#include "ChordAnalysis.hpp"
#include "Dsp.hpp"
#include "OnnxModel.hpp"

namespace jamtaster::native {

// One row per 512 samples at 22.05 kHz, six probability distributions.
struct JiangPrediction {
    Matrix probabilities;
    double duration = 0;
    double preprocessingSeconds = 0;
    double inferenceSeconds = 0;
};

class Jiang {
public:
    Jiang(const std::filesystem::path& path, int threads, Acceleration* acceleration = nullptr);
    [[nodiscard]] JiangPrediction predict(const AudioBuffer& audio, Matrix* chromaFeatures = nullptr);
    [[nodiscard]] static ChordAnalysis decode(const JiangPrediction& prediction);
private:
    AnalysisModel model_;
};

} // namespace jamtaster::native
