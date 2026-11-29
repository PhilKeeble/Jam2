#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace jam2::wav {

inline constexpr std::uint64_t kDefaultMaxFileBytes = 512ULL * 1024ULL * 1024ULL;

struct Pcm16Info {
    std::uint16_t channels = 0;
    std::uint32_t sample_rate = 0;
    std::uint16_t block_align = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t data_bytes = 0;
    std::uint64_t frames = 0;
};

struct InspectResult {
    Pcm16Info info;
    std::string error;

    explicit operator bool() const noexcept { return error.empty(); }
};

struct PcmImportInfo : Pcm16Info {
    std::uint16_t bits_per_sample = 0;
    std::uint16_t valid_bits_per_sample = 0;
    bool floating_point = false;
    bool canonical_pcm16 = false;
};

struct ImportInspectResult {
    PcmImportInfo info;
    std::string error;
    explicit operator bool() const noexcept { return error.empty(); }
};

// Import boundary only: bounded integer PCM8/16/24/32 and IEEE float32,
// including extensible headers. Managed/shared assets still use the strict API.
ImportInspectResult inspect_pcm_import_file(
    const std::filesystem::path& path,
    std::uint64_t max_file_bytes = kDefaultMaxFileBytes) noexcept;

// Strictly inspects a bounded, integer PCM16 RIFF/WAVE file. The parser performs
// no whole-file allocation and rejects duplicate/truncated structural chunks,
// inconsistent byte rates/block alignment, trailing bytes, and unchecked sizes.
InspectResult inspect_pcm16_file(
    const std::filesystem::path& path,
    std::uint64_t max_file_bytes = kDefaultMaxFileBytes) noexcept;

} // namespace jam2::wav
