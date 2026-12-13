#pragma once

#include "BeatThis.hpp"

#include <array>
#include <span>

namespace jamtaster::native {

// Keep logits only for subdivision peaks (tatums), not all 50 frames/s.
struct Tatum {
    int frame = 0;
    std::array<float, 280> logits{};
};

enum class PulseDecoder { Threshold, Sequence };

BeatAnalysis decodeTatums(std::span<const Tatum> tatums, int frames, PulseDecoder decoder,
    const BeatAnalysis* evidence = nullptr);

class ExploreThis {
public:
    ExploreThis(const std::filesystem::path& path, int threads, Acceleration* acceleration = nullptr);
    std::vector<Tatum> predict(const Matrix& spectrogram);
private:
    AnalysisModel model_;
};

} // namespace jamtaster::native
