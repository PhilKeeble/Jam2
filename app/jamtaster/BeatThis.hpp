#pragma once

#include "OnnxModel.hpp"
#include "Wav.hpp"

#include <filesystem>
#include <vector>

namespace jamtaster::native {

struct Matrix;
Matrix rhythmSpectrogram(const AudioBuffer& audio);

struct BeatAnalysis {
    std::vector<float> beats;
    std::vector<float> downbeats;
    std::vector<float> beatLogits;
    std::vector<float> downbeatLogits;
    std::vector<float> onsetStrength;
    double preprocessingSeconds = 0.0;
    double inferenceSeconds = 0.0;
    double postprocessingSeconds = 0.0;
};

class BeatThis {
public:
    static constexpr int windowFrames = 1500;
    static constexpr int borderFrames = 6;
    static constexpr int fullInputFrames = windowFrames - 2 * borderFrames;

    BeatThis(const std::filesystem::path& modelPath, int threads, Acceleration* acceleration = nullptr);
    BeatAnalysis analyze(const AudioBuffer& audio);
    BeatAnalysis analyzeSpectrogram(const Matrix& spectrogram);

private:
    static std::vector<float> peakTimes(const std::vector<float>& logits);
    AnalysisModel model_;
};

} // namespace jamtaster::native
