#include "pcm16_wav.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <vector>

namespace {

int failures = 0;

void expect(bool condition, const char* message)
{
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

std::filesystem::path filesystemIoPath(const std::filesystem::path& path)
{
#ifdef _WIN32
    const std::filesystem::path absolute = std::filesystem::absolute(path);
    const std::wstring value = absolute.wstring();
    // A short cleanup root can contain descendants beyond Win32's path limit.
    // Preserve the long-path prefix throughout recursive deletion as well.
    if (value.rfind(L"\\\\?\\", 0) == 0) return absolute;
    if (value.rfind(L"\\\\", 0) == 0) {
        return std::filesystem::path(L"\\\\?\\UNC\\" + value.substr(2));
    }
    return std::filesystem::path(L"\\\\?\\" + value);
#else
    return path;
#endif
}

bool cleanupFixture(const std::filesystem::path& root)
{
    std::error_code error;
    const std::filesystem::path ioRoot = filesystemIoPath(root);
    std::filesystem::remove_all(ioRoot, error);
    if (error) {
        ++failures;
        std::cerr << "FAIL: fixture cleanup failed (" << error.value()
                  << "): " << error.message() << '\n';
        return false;
    }
    const bool remains = std::filesystem::exists(ioRoot, error);
    expect(!error, "fixture cleanup verification must not report an error");
    expect(!remains, "fixture cleanup must remove the entire directory tree");
    return !error && !remains;
}

template <typename Bytes>
void putLe16(Bytes& bytes, std::size_t offset, std::uint16_t value)
{
    bytes[offset] = static_cast<std::uint8_t>(value & 0xffU);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
}

template <typename Bytes>
void putLe32(Bytes& bytes, std::size_t offset, std::uint32_t value)
{
    bytes[offset] = static_cast<std::uint8_t>(value & 0xffU);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
}

bool writeFixture(const std::filesystem::path& path)
{
    std::array<std::uint8_t, 48> bytes{};
    std::copy_n("RIFF", 4, reinterpret_cast<char*>(bytes.data()));
    putLe32(bytes, 4, 40);
    std::copy_n("WAVEfmt ", 8, reinterpret_cast<char*>(bytes.data() + 8));
    putLe32(bytes, 16, 16);
    putLe16(bytes, 20, 1);
    putLe16(bytes, 22, 1);
    putLe32(bytes, 24, 48000);
    putLe32(bytes, 28, 96000);
    putLe16(bytes, 32, 2);
    putLe16(bytes, 34, 16);
    std::copy_n("data", 4, reinterpret_cast<char*>(bytes.data() + 36));
    putLe32(bytes, 40, 4);

    std::ofstream output(filesystemIoPath(path), std::ios::binary);
    output.write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(output);
}

void testImportInspection(const std::filesystem::path& fixture)
{
    std::vector<std::uint8_t> original(48);
    {
        std::ifstream input(filesystemIoPath(fixture), std::ios::binary);
        input.read(reinterpret_cast<char*>(original.data()), static_cast<std::streamsize>(original.size()));
        expect(static_cast<bool>(input), "import tests must read their PCM16 fixture");
    }
    const auto write = [&](const std::vector<std::uint8_t>& bytes) {
        std::ofstream output(filesystemIoPath(fixture), std::ios::binary | std::ios::trunc);
        output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        expect(static_cast<bool>(output), "import test fixture must write successfully");
    };
    for (const std::uint16_t bits : std::array<std::uint16_t, 4>{8, 16, 24, 32}) {
        auto bytes = original;
        const std::uint32_t dataBytes = 2U * (bits / 8U);
        bytes.resize(44U + dataBytes);
        putLe32(bytes, 4, static_cast<std::uint32_t>(bytes.size() - 8));
        putLe32(bytes, 28, 48000U * (bits / 8U));
        putLe16(bytes, 32, bits / 8U);
        putLe16(bytes, 34, bits);
        putLe32(bytes, 40, dataBytes);
        write(bytes);
        const auto imported = jam2::wav::inspect_pcm_import_file(fixture);
        expect(imported && imported.info.frames == 2 && imported.info.bits_per_sample == bits &&
            imported.info.valid_bits_per_sample == bits && !imported.info.floating_point,
            "import parser must inspect each supported integer width correctly");
        expect(static_cast<bool>(jam2::wav::inspect_pcm16_file(fixture)) == (bits == 16),
            "strict managed-asset parser must continue accepting only canonical PCM16");
        expect(!jam2::wav::inspect_pcm_import_file(fixture, bytes.size() - 1),
            "import parser must retain the file-size bound");
    }
    auto bytes = original;
    putLe16(bytes, 20, 3);
    putLe16(bytes, 34, 32);
    putLe16(bytes, 32, 4);
    putLe32(bytes, 28, 192000);
    write(bytes);
    auto imported = jam2::wav::inspect_pcm_import_file(fixture);
    expect(imported && imported.info.floating_point && imported.info.frames == 1,
        "IEEE float32 must be recognized separately from integer PCM32");

    bytes.insert(bytes.begin() + 36, 24, 0);
    putLe32(bytes, 4, static_cast<std::uint32_t>(bytes.size() - 8));
    putLe32(bytes, 16, 40);
    putLe16(bytes, 20, 0xfffeU);
    putLe16(bytes, 36, 22);
    putLe16(bytes, 38, 24);
    putLe32(bytes, 44, 1);
    constexpr std::array<std::uint8_t, 12> tail{
        0, 0, 0x10, 0, 0x80, 0, 0, 0xaa, 0, 0x38, 0x9b, 0x71};
    std::copy(tail.begin(), tail.end(), bytes.begin() + 48);
    write(bytes);
    imported = jam2::wav::inspect_pcm_import_file(fixture);
    expect(imported && imported.info.bits_per_sample == 32 && imported.info.valid_bits_per_sample == 24 &&
        !imported.info.floating_point && !imported.info.canonical_pcm16,
        "extensible import must distinguish container width from valid sample precision");
    bytes[59] = 0;
    write(bytes);
    expect(!jam2::wav::inspect_pcm_import_file(fixture), "unknown extensible GUID must reject");
    bytes[59] = 0x71;
    putLe16(bytes, 38, 33);
    write(bytes);
    expect(!jam2::wav::inspect_pcm_import_file(fixture), "valid bits exceeding the container must reject");
    write(original);
}

} // namespace

int main()
{
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "pcm16-wav";
    std::filesystem::path directory = root;
    for (int segment = 0; segment < 6; ++segment) {
        directory /= std::string(40, static_cast<char>('a' + segment));
    }
    const std::filesystem::path fixture = directory / "fixture.wav";

    if (!cleanupFixture(root)) return 1;
    std::error_code error;
    expect(std::filesystem::create_directories(
        filesystemIoPath(directory), error), "long fixture directory must be created");
    expect(!error, "long fixture directory creation must not report an error");
    expect(writeFixture(fixture), "long PCM16 fixture must be written");

    const jam2::wav::InspectResult inspected = jam2::wav::inspect_pcm16_file(fixture);
    expect(static_cast<bool>(inspected),
        "PCM16 inspection must support the same deeply nested path on every platform");
    expect(inspected.info.channels == 1, "PCM16 fixture channel count must be inspected");
    expect(inspected.info.sample_rate == 48000, "PCM16 fixture sample rate must be inspected");
    expect(inspected.info.frames == 2, "PCM16 fixture frame count must be inspected");

    testImportInspection(fixture);

    cleanupFixture(root);
    if (failures == 0) std::cout << "pcm16 WAV tests passed\n";
    return failures == 0 ? 0 : 1;
}
