#pragma once

#include "ChordAnalysis.hpp"
#include "Wav.hpp"

#include <filesystem>
#include <memory>

namespace jamtaster::native {

class Acceleration;
struct Matrix;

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
