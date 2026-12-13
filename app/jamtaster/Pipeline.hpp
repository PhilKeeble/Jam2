#pragma once

#include "PipelineTypes.hpp"

#include <functional>
#include <string>

namespace jamtaster::native {

struct AudioBuffer;
Json analyzeRhythm(const AudioBuffer& source, const std::filesystem::path& models,
    int threads, Acceleration& acceleration, Analysis& pulse);

using PipelineProgress = std::function<void(int, const std::string&)>;
PipelineResult runPipeline(const PipelineOptions& options, PipelineProgress progress = {});

} // namespace jamtaster::native
