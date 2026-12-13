#pragma once

#include "Json.hpp"

#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <memory>
#include <span>
#include <vector>

namespace jamtaster::native {

enum class Network { Drums, Bass, Other, Vocals, Beat, Pitch, DrumFeatures, Jiang, Explore };
enum class Workload { Tempo, Separation, Analysis, AnalysisWithStems, Chords, Explore };
struct InferenceOptions {
    bool directML = true;
    int adapter = -1; // Automatic hardware selection
};

struct FloatTensor {
    std::span<float> values;
    std::vector<std::int64_t> shape;
};

// One worker request owns its sessions. No Ort objects cross runtime boundaries.
class Acceleration {
public:
    Acceleration(const std::filesystem::path& root, Workload job,
        std::int64_t drumFrames, InferenceOptions options = {});
    ~Acceleration();
    bool available(Network network);
    bool run(Network network, std::initializer_list<FloatTensor> inputs,
        std::initializer_list<FloatTensor> outputs);
    void release(Network network);
    void fallback(Network network, const std::string& reason);
    const char* device() const;
    const char* device(Network network) const;
    Json diagnostics() const;
    static bool validProbe(Network network, std::span<const float> time);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace jamtaster::native
