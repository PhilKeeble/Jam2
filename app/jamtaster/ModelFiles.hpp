#pragma once
#include <array>
#include <filesystem>

namespace jamtaster::native {
// Older packs contain only BTC. Load a single chord graph per request.
inline bool hasJiang(const std::filesystem::path& root)
{
    std::error_code error;
    return std::filesystem::is_regular_file(root / "jiang.onnx", error);
}

inline std::array<const char*, 8> requiredModelFiles(const std::filesystem::path& root)
{
    return {
        "beat_this.onnx", "basic_pitch.onnx", hasJiang(root) ? "jiang.onnx" : "chordmini_btc.onnx", "adtof.onnx",
        "htdemucs_ft_0.onnx", "htdemucs_ft_1.onnx", "htdemucs_ft_2.onnx", "htdemucs_ft_3.onnx",
    };
}
}
