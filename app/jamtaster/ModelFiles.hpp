#pragma once
#include <array>

namespace jamtaster::native {

inline constexpr const char* kExploreModelFile = "explore_this.onnx";
inline constexpr const char* kChordModelFile = "jiang.onnx";
inline constexpr const char* kLegacyChordModelFile = "chordmini_btc.onnx";
inline constexpr std::array kRequiredModelFiles{
    "beat_this.onnx", kExploreModelFile, "basic_pitch.onnx", kChordModelFile, "adtof.onnx",
    "htdemucs_ft_0.onnx", "htdemucs_ft_1.onnx", "htdemucs_ft_2.onnx", "htdemucs_ft_3.onnx",
};

} // namespace jamtaster::native
