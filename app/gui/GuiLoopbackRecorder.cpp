#include "GuiLoopbackRecorder.hpp"

#include "RecordingTiming.hpp"

#include "audio_device.hpp"

#if defined(__APPLE__)
#include "MacLoopbackCapture.hpp"
#endif

#include <QDir>
#include <QFileInfo>
#include <QIODevice>
#include <QSaveFile>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX
#include <audioclient.h>
#include <propkeydef.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <propvarutil.h>
#include <propsys.h>
#include <wrl/client.h>
#endif

namespace {

double ampFromDb(double db)
{
    return std::pow(10.0, db / 20.0);
}

void writeExact(QIODevice& out, const char* bytes, qint64 size)
{
    if (out.write(bytes, size) != size) {
        throw std::runtime_error("could not write output WAV");
    }
}

void writeU16(QIODevice& out, std::uint16_t value)
{
    const char bytes[2]{
        static_cast<char>(value & 0xffU),
        static_cast<char>((value >> 8) & 0xffU),
    };
    writeExact(out, bytes, 2);
}

void writeU32(QIODevice& out, std::uint32_t value)
{
    const char bytes[4]{
        static_cast<char>(value & 0xffU),
        static_cast<char>((value >> 8) & 0xffU),
        static_cast<char>((value >> 16) & 0xffU),
        static_cast<char>((value >> 24) & 0xffU),
    };
    writeExact(out, bytes, 4);
}

void writeWav(
    const QString& outputPath,
    int sampleRate,
    std::span<const std::int16_t> samples)
{
    if (outputPath.trimmed().isEmpty()) {
        throw std::invalid_argument("loopback WAV output path is required");
    }
    if (sampleRate <= 0) {
        throw std::invalid_argument("loopback WAV sample rate must be positive");
    }
    constexpr std::size_t kMaximumFrames =
        (std::numeric_limits<std::uint32_t>::max() - 36U) / 2U;
    if (samples.size() > kMaximumFrames) {
        throw std::length_error("loopback WAV is too large");
    }
    const QFileInfo info(outputPath);
    if (!info.absoluteDir().exists() && !QDir().mkpath(info.absolutePath())) {
        throw std::runtime_error("could not create output folder");
    }
    QSaveFile out(outputPath);
    if (!out.open(QIODevice::WriteOnly)) {
        throw std::runtime_error("could not open output WAV");
    }
    constexpr std::uint16_t channels = 1;
    constexpr std::uint16_t bits = 16;
    const std::uint32_t frames = static_cast<std::uint32_t>(samples.size());
    const std::uint32_t dataBytes = frames * channels * (bits / 8);
    writeExact(out, "RIFF", 4);
    writeU32(out, 36U + dataBytes);
    writeExact(out, "WAVE", 4);
    writeExact(out, "fmt ", 4);
    writeU32(out, 16);
    writeU16(out, 1);
    writeU16(out, channels);
    writeU32(out, static_cast<std::uint32_t>(sampleRate));
    writeU32(out, static_cast<std::uint32_t>(
        static_cast<std::uint64_t>(sampleRate) * channels * (bits / 8)));
    writeU16(out, channels * (bits / 8));
    writeU16(out, bits);
    writeExact(out, "data", 4);
    writeU32(out, dataBytes);
    for (std::uint32_t i = 0; i < frames; ++i) {
        writeU16(out, static_cast<std::uint16_t>(samples[i]));
    }
    if (!out.commit()) {
        throw std::runtime_error("could not atomically commit output WAV");
    }
}

#if defined(_WIN32)
using Microsoft::WRL::ComPtr;

struct ComApartment {
    ComApartment()
    {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        initialized = SUCCEEDED(hr);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
            throw std::runtime_error("failed to initialize COM");
        }
    }
    ~ComApartment()
    {
        if (initialized) {
            CoUninitialize();
        }
    }
    bool initialized = false;
};

void checkHr(HRESULT hr, const char* message)
{
    if (FAILED(hr)) {
        throw std::runtime_error(message);
    }
}

QString endpointName(IMMDevice* device)
{
    ComPtr<IPropertyStore> store;
    checkHr(device->OpenPropertyStore(STGM_READ, &store), "failed to open endpoint properties");
    PROPVARIANT value;
    PropVariantInit(&value);
    QString name;
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &value)) && value.vt == VT_LPWSTR && value.pwszVal != nullptr) {
        name = QString::fromWCharArray(value.pwszVal);
    }
    PropVariantClear(&value);
    return name;
}

ComPtr<IMMDeviceEnumerator> makeEnumerator()
{
    ComPtr<IMMDeviceEnumerator> enumerator;
    checkHr(CoCreateInstance(
                __uuidof(MMDeviceEnumerator),
                nullptr,
                CLSCTX_ALL,
                __uuidof(IMMDeviceEnumerator),
                reinterpret_cast<void**>(enumerator.GetAddressOf())),
        "failed to create WASAPI device enumerator");
    return enumerator;
}

ComPtr<IMMDevice> loopbackDeviceForSource(IMMDeviceEnumerator* enumerator, const QString& source)
{
    if (source.isEmpty() || source == QStringLiteral("default")) {
        ComPtr<IMMDevice> device;
        checkHr(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device), "failed to get default render endpoint");
        return device;
    }
    bool ok = false;
    const int index = source.toInt(&ok);
    if (!ok || index < 0) {
        throw std::runtime_error("loopback source must be default or a numeric source id");
    }
    ComPtr<IMMDeviceCollection> collection;
    checkHr(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection), "failed to enumerate render endpoints");
    UINT count = 0;
    checkHr(collection->GetCount(&count), "failed to count render endpoints");
    if (static_cast<UINT>(index) >= count) {
        throw std::runtime_error("loopback source id out of range");
    }
    ComPtr<IMMDevice> device;
    checkHr(collection->Item(static_cast<UINT>(index), &device), "failed to get render endpoint");
    return device;
}

#endif

} // namespace

double jam2::gui::decode_loopback_sample(
    std::span<const std::uint8_t> frame,
    LoopbackSampleEncoding encoding,
    int channel) noexcept
{
    if (channel < 0) return 0.0;
    std::size_t bytesPerSample = 0;
    switch (encoding) {
    case LoopbackSampleEncoding::Pcm16: bytesPerSample = 2; break;
    case LoopbackSampleEncoding::Pcm24: bytesPerSample = 3; break;
    case LoopbackSampleEncoding::Pcm32:
    case LoopbackSampleEncoding::Float32: bytesPerSample = 4; break;
    case LoopbackSampleEncoding::Unsupported: return 0.0;
    }
    const std::size_t sampleOffset =
        static_cast<std::size_t>(channel) * bytesPerSample;
    if (sampleOffset > frame.size() ||
        frame.size() - sampleOffset < bytesPerSample) {
        return 0.0;
    }
    const std::uint8_t* sample = frame.data() + sampleOffset;
    if (encoding == LoopbackSampleEncoding::Float32) {
        float value = 0.0F;
        std::memcpy(&value, sample, sizeof(value));
        return std::isfinite(value)
            ? std::clamp(static_cast<double>(value), -1.0, 1.0)
            : 0.0;
    }
    if (encoding == LoopbackSampleEncoding::Pcm16) {
        std::int16_t value = 0;
        std::memcpy(&value, sample, sizeof(value));
        return static_cast<double>(value) / 32768.0;
    }
    if (encoding == LoopbackSampleEncoding::Pcm24) {
        std::int32_t value =
            static_cast<std::int32_t>(sample[0]) |
            (static_cast<std::int32_t>(sample[1]) << 8) |
            (static_cast<std::int32_t>(sample[2]) << 16);
        if ((value & 0x00800000) != 0) {
            value |= static_cast<std::int32_t>(0xff000000);
        }
        return static_cast<double>(value) / 8388608.0;
    }
    std::int32_t value = 0;
    std::memcpy(&value, sample, sizeof(value));
    return static_cast<double>(value) / 2147483648.0;
}

std::int16_t jam2::gui::normalized_to_pcm16(double value) noexcept
{
    if (!std::isfinite(value)) return 0;
    return static_cast<std::int16_t>(
        std::lrint(std::clamp(value, -1.0, 1.0) * 32767.0));
}

jam2::gui::LoopbackCaptureContent jam2::gui::classify_loopback_capture_content(
    std::uint64_t rawFrames,
    std::uint64_t retainedFrames) noexcept
{
    if (rawFrames == 0) return LoopbackCaptureContent::NoFrames;
    if (retainedFrames == 0) return LoopbackCaptureContent::SilenceOnly;
    return LoopbackCaptureContent::Audio;
}

QString jam2::gui::loopback_capture_content_error(LoopbackCaptureContent content)
{
    switch (content) {
    case LoopbackCaptureContent::NoFrames:
        return QStringLiteral(
            "No audio was captured. Check the selected loopback source and try again.");
    case LoopbackCaptureContent::SilenceOnly:
        return QStringLiteral(
            "Only silence was detected. Check that audio is playing through the selected loopback source and try again.");
    case LoopbackCaptureContent::Audio:
        return {};
    }
    return {};
}

void jam2::gui::write_loopback_wav_pcm16(
    const QString& outputPath,
    int sampleRate,
    std::span<const std::int16_t> samples)
{
    writeWav(outputPath, sampleRate, samples);
}

jam2::gui::LoopbackTakeAccumulator::LoopbackTakeAccumulator(
    const GuiLoopbackOptions& options,
    int sampleRate,
    std::uint64_t targetRecordedFrames)
    : silenceThresholdDb_(options.silenceThresholdDb),
      targetRecordedFrames_(targetRecordedFrames),
      tailSilenceFrames_(
          static_cast<std::uint64_t>(std::max(0, options.tailSilenceMs)) *
          static_cast<std::uint64_t>(std::max(1, sampleRate)) / 1000),
      trimLeading_(options.trimLeadingSilence),
      trimTrailing_(options.trimTrailingSilence)
{}

void jam2::gui::LoopbackTakeAccumulator::push(std::int16_t sample)
{
    ++rawFrames_;
    const double amplitude = std::abs(static_cast<double>(sample)) / 32768.0;
    peak_ = std::max(peak_, amplitude);
    samples_.push_back(sample);
    ++recordedFrames_;
}

bool jam2::gui::LoopbackTakeAccumulator::reachedDuration() const noexcept
{
    return recordedFrames_ >= targetRecordedFrames_;
}

std::uint64_t jam2::gui::LoopbackTakeAccumulator::rawFrames() const noexcept
{
    return rawFrames_;
}

std::uint64_t jam2::gui::LoopbackTakeAccumulator::recordedFrames() const noexcept
{
    return recordedFrames_;
}

std::vector<std::int16_t> jam2::gui::LoopbackTakeAccumulator::finish()
{
    samples_ = trim_loopback_silence_pcm16(
        std::move(samples_),
        silenceThresholdDb_,
        tailSilenceFrames_,
        trimLeading_,
        trimTrailing_);
    return samples_;
}

double jam2::gui::LoopbackTakeAccumulator::peakDbfs() const noexcept
{
    return peak_ > 0.0
        ? 20.0 * std::log10(peak_)
        : -std::numeric_limits<double>::infinity();
}

std::vector<std::int16_t> jam2::gui::trim_loopback_silence_pcm16(
    std::vector<std::int16_t> input,
    double silenceThresholdDb,
    std::uint64_t trailingSilenceFrames,
    bool trimLeading,
    bool trimTrailing)
{
    std::size_t first = 0;
    std::size_t last = input.size();
    const double silenceThreshold = ampFromDb(silenceThresholdDb);
    if (trimLeading) {
        while (first < last &&
               std::abs(static_cast<double>(input[first])) / 32768.0 < silenceThreshold) {
            ++first;
        }
    }
    if (trimTrailing) {
        std::uint64_t quietFrames = 0;
        while (last > first &&
               std::abs(static_cast<double>(input[last - 1])) / 32768.0 < silenceThreshold) {
            ++quietFrames;
            --last;
        }
        if (quietFrames < trailingSilenceFrames) {
            last = input.size();
        }
    }
    if (last < input.size()) {
        input.resize(last);
    }
    if (first > 0) {
        input.erase(
            input.begin(),
            input.begin() + static_cast<std::ptrdiff_t>(first));
    }
    return input;
}

template <typename Sample>
static std::vector<Sample> resampleInterleaved(
    std::span<const Sample> input,
    int channels,
    int sourceSampleRate,
    int targetSampleRate)
{
    if (channels <= 0 || sourceSampleRate <= 0 || targetSampleRate <= 0) {
        throw std::invalid_argument("channel count and sample rates must be positive");
    }
    if (input.size() % static_cast<std::size_t>(channels) != 0) {
        throw std::invalid_argument("interleaved PCM16 input is not frame aligned");
    }
    if (input.empty()) {
        return {};
    }
    if (sourceSampleRate == targetSampleRate) {
        return {input.begin(), input.end()};
    }

    const std::size_t inputFrames = input.size() / static_cast<std::size_t>(channels);
    const long double exactOutputFrames =
        static_cast<long double>(inputFrames) *
        static_cast<long double>(targetSampleRate) /
        static_cast<long double>(sourceSampleRate);
    const long double maximumOutputFrames = std::min(
        static_cast<long double>((std::numeric_limits<std::size_t>::max)() /
            static_cast<std::size_t>(channels)),
        static_cast<long double>((std::numeric_limits<long long>::max)()));
    if (!std::isfinite(exactOutputFrames) ||
        exactOutputFrames > maximumOutputFrames) {
        throw std::length_error("resampled loopback recording is too large");
    }
    const std::size_t outputFrames = std::max<std::size_t>(
        1,
        static_cast<std::size_t>(std::llround(exactOutputFrames)));
    std::vector<Sample> output(
        outputFrames * static_cast<std::size_t>(channels));

    constexpr int kHalfTaps = 16;
    constexpr int kTapCount = kHalfTaps * 2;
    constexpr int kPhaseCount = 1024;
    constexpr double kPi = 3.1415926535897932384626433832795;
    const double sourcePerTarget =
        static_cast<double>(sourceSampleRate) /
        static_cast<double>(targetSampleRate);
    const double cutoff = 0.94 * std::min(
        1.0,
        static_cast<double>(targetSampleRate) /
            static_cast<double>(sourceSampleRate));
    std::vector<double> kernels(
        static_cast<std::size_t>(kPhaseCount) * kTapCount);
    for (int phase = 0; phase < kPhaseCount; ++phase) {
        const double fractionalPosition =
            static_cast<double>(phase) /
            static_cast<double>(kPhaseCount);
        for (int tapIndex = 0; tapIndex < kTapCount; ++tapIndex) {
            const int tap = tapIndex - kHalfTaps + 1;
            const double distance =
                fractionalPosition - static_cast<double>(tap);
            const double normalizedDistance =
                std::abs(distance) / static_cast<double>(kHalfTaps);
            double weight = 0.0;
            if (normalizedDistance < 1.0) {
                const double sincArgument = cutoff * distance;
                const double sinc = std::abs(sincArgument) < 1.0e-12
                    ? 1.0
                    : std::sin(kPi * sincArgument) /
                        (kPi * sincArgument);
                const double window =
                    0.5 * (1.0 + std::cos(kPi * normalizedDistance));
                weight = cutoff * sinc * window;
            }
            kernels[
                static_cast<std::size_t>(phase) * kTapCount +
                static_cast<std::size_t>(tapIndex)] = weight;
        }
    }

    for (std::size_t outputIndex = 0;
         outputIndex < outputFrames;
         ++outputIndex) {
        const double sourcePosition =
            static_cast<double>(outputIndex) * sourcePerTarget;
        auto centre = static_cast<std::int64_t>(
            std::floor(sourcePosition));
        const double fractionalPosition =
            sourcePosition - static_cast<double>(centre);
        int phase = static_cast<int>(std::llround(
            fractionalPosition * static_cast<double>(kPhaseCount)));
        if (phase >= kPhaseCount) {
            phase = 0;
            ++centre;
        }
        for (int channel = 0; channel < channels; ++channel) {
            double weightedSample = 0.0;
            double weightSum = 0.0;
            for (int tapIndex = 0; tapIndex < kTapCount; ++tapIndex) {
                const int tap = tapIndex - kHalfTaps + 1;
                const std::int64_t sourceIndex = centre + tap;
                if (sourceIndex < 0 ||
                    sourceIndex >= static_cast<std::int64_t>(inputFrames)) {
                    continue;
                }
                const double weight = kernels[
                    static_cast<std::size_t>(phase) * kTapCount +
                    static_cast<std::size_t>(tapIndex)];
                const std::size_t sampleIndex =
                    static_cast<std::size_t>(sourceIndex) *
                    static_cast<std::size_t>(channels) +
                    static_cast<std::size_t>(channel);
                weightedSample += static_cast<double>(input[sampleIndex]) * weight;
                weightSum += weight;
            }
            const double sample = std::abs(weightSum) > 1.0e-12
                ? weightedSample / weightSum
                : 0.0;
            const std::size_t destination = outputIndex * static_cast<std::size_t>(channels) +
                static_cast<std::size_t>(channel);
            if constexpr (std::is_same_v<Sample, std::int16_t>) {
                output[destination] = static_cast<std::int16_t>(std::lrint(
                    std::clamp(sample, -32768.0, 32767.0)));
            } else {
                output[destination] = sample;
            }
        }
    }
    return output;
}

std::vector<double> jam2::gui::resample_f64_interleaved(
    std::span<const double> input, int channels, int sourceSampleRate, int targetSampleRate)
{
    return resampleInterleaved(input, channels, sourceSampleRate, targetSampleRate);
}

std::vector<std::int16_t> jam2::gui::resample_pcm16_interleaved(
    std::span<const std::int16_t> input, int channels, int sourceSampleRate, int targetSampleRate)
{
    return resampleInterleaved(input, channels, sourceSampleRate, targetSampleRate);
}

std::vector<std::int16_t> jam2::gui::resample_pcm16_mono(
    std::span<const std::int16_t> input,
    int sourceSampleRate,
    int targetSampleRate)
{
    return resample_pcm16_interleaved(
        input, 1, sourceSampleRate, targetSampleRate);
}

GuiLoopbackRecorder::GuiLoopbackRecorder() = default;

GuiLoopbackRecorder::GuiLoopbackRecorder(CaptureBackend captureBackend)
    : captureBackend_(std::move(captureBackend))
{}

GuiLoopbackRecorder::~GuiLoopbackRecorder()
{
    stop();
    if (thread_.joinable()) {
        thread_.join();
    }
}

bool GuiLoopbackRecorder::isRunning() const
{
    return running_.load(std::memory_order_acquire);
}

bool GuiLoopbackRecorder::setCaptureBackendForTesting(
    CaptureBackend captureBackend,
    QString* error)
{
    if (isRunning()) {
        if (error) *error = QStringLiteral(
            "cannot replace the loopback capture backend while recording");
        return false;
    }
    if (!captureBackend) {
        if (error) *error = QStringLiteral("loopback capture backend is required");
        return false;
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    captureBackend_ = std::move(captureBackend);
    if (error) error->clear();
    return true;
}

bool GuiLoopbackRecorder::start(const GuiLoopbackOptions& options, FinishedCallback finished, QString* error)
{
    if (isRunning()) {
        if (error) *error = QStringLiteral("loopback recorder is already running");
        return false;
    }
    if (options.outputPath.trimmed().isEmpty()) {
        if (error) *error = QStringLiteral("loopback output path is required");
        return false;
    }
    if (options.targetSampleRate <= 0) {
        if (error) *error = QStringLiteral("loopback target sample rate must be positive");
        return false;
    }
    if (options.durationBars < 0 ||
        (options.durationBars > 0 &&
            jam2::gui::recording_frames_for_bars(
                options.durationBars,
                options.beatsPerBar,
                options.bpm,
                options.targetSampleRate,
                options.tempoPulseUnits) == 0)) {
        if (error) *error = QStringLiteral("loopback bar duration requires positive bars, BPM, meter, and sample rate");
        return false;
    }
    if (thread_.joinable()) {
        thread_.join();
    }
    stopRequested_.store(false, std::memory_order_release);
    previewFrames_.store(0, std::memory_order_relaxed);
    previewPeakPpm_.store(0, std::memory_order_relaxed);
    running_.store(true, std::memory_order_release);
    thread_ = std::thread([this, options, finished = std::move(finished)] { run(options, finished); });
    return true;
}

void GuiLoopbackRecorder::stop()
{
    stopRequested_.store(true, std::memory_order_release);
}

GuiLoopbackRecorder::Preview GuiLoopbackRecorder::consumePreview() noexcept
{
    const int peak = previewPeakPpm_.exchange(0, std::memory_order_acq_rel);
    return {previewFrames_.load(std::memory_order_acquire), peak};
}

QStringList GuiLoopbackRecorder::listSources(QString* error)
{
#if defined(_WIN32)
    try {
        ComApartment apartment;
        auto enumerator = makeEnumerator();
        auto defaultDevice = loopbackDeviceForSource(enumerator.Get(), QStringLiteral("default"));
        QStringList out;
        out << QStringLiteral("[default] WASAPI %1").arg(endpointName(defaultDevice.Get()));
        ComPtr<IMMDeviceCollection> collection;
        checkHr(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection), "failed to enumerate render endpoints");
        UINT count = 0;
        checkHr(collection->GetCount(&count), "failed to count render endpoints");
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            checkHr(collection->Item(i, &device), "failed to get render endpoint");
            out << QStringLiteral("[%1] WASAPI %2").arg(i).arg(endpointName(device.Get()));
        }
        return out;
    } catch (const std::exception& ex) {
        if (error) *error = QString::fromUtf8(ex.what());
        return {};
    }
#elif defined(__APPLE__)
    return jam2::gui::mac_loopback_sources(error);
#else
    if (error) *error = QStringLiteral("internal loopback recording is currently implemented on Windows only");
    return {};
#endif
}

void GuiLoopbackRecorder::run(GuiLoopbackOptions options, FinishedCallback finished) noexcept
{
    bool ok = false;
    QString error;
    QString diagnostics;
    try {
        options.onPreview = [this](std::uint64_t frames, int peak) {
            int previous = previewPeakPpm_.load(std::memory_order_relaxed);
            while (previous < peak && !previewPeakPpm_.compare_exchange_weak(previous, peak,
                std::memory_order_relaxed)) {}
            previewFrames_.store(frames, std::memory_order_release);
        };
        if (captureBackend_) {
            GuiLoopbackCaptureResult result =
                captureBackend_(options, stopRequested_);
            ok = result.ok;
            error = std::move(result.error);
            diagnostics = std::move(result.diagnostics);
        } else {
#if defined(_WIN32)
        ComApartment apartment;
        auto enumerator = makeEnumerator();
        auto device = loopbackDeviceForSource(enumerator.Get(), options.source);

        ComPtr<IAudioClient> audioClient;
        checkHr(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(audioClient.GetAddressOf())),
            "failed to activate WASAPI audio client");

        WAVEFORMATEX* rawFormat = nullptr;
        checkHr(audioClient->GetMixFormat(&rawFormat), "failed to get WASAPI mix format");
        std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> mixFormat(rawFormat, CoTaskMemFree);
        const auto* extensible = mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE
            ? reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFormat.get())
            : nullptr;
        const GUID* subFormat = extensible != nullptr ? &extensible->SubFormat : nullptr;
        const int sampleRate = static_cast<int>(mixFormat->nSamplesPerSec);
        const WORD channels = mixFormat->nChannels;
        const WORD bitsPerSample = mixFormat->wBitsPerSample;
        const WORD validBitsPerSample = extensible != nullptr
            ? extensible->Samples.wValidBitsPerSample
            : bitsPerSample;
        const DWORD channelMask = extensible != nullptr
            ? extensible->dwChannelMask
            : 0;
        jam2::gui::LoopbackSampleEncoding sampleEncoding =
            jam2::gui::LoopbackSampleEncoding::Unsupported;
        const bool floatEncoding =
            mixFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
            (mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
             subFormat != nullptr &&
             IsEqualGUID(*subFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
        const bool integerEncoding =
            mixFormat->wFormatTag == WAVE_FORMAT_PCM ||
            (mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
             subFormat != nullptr &&
             IsEqualGUID(*subFormat, KSDATAFORMAT_SUBTYPE_PCM));
        if (floatEncoding && bitsPerSample == 32) {
            sampleEncoding = jam2::gui::LoopbackSampleEncoding::Float32;
        } else if (integerEncoding && bitsPerSample == 16) {
            sampleEncoding = jam2::gui::LoopbackSampleEncoding::Pcm16;
        } else if (integerEncoding && bitsPerSample == 24) {
            sampleEncoding = jam2::gui::LoopbackSampleEncoding::Pcm24;
        } else if (integerEncoding && bitsPerSample == 32) {
            sampleEncoding = jam2::gui::LoopbackSampleEncoding::Pcm32;
        }
        if (sampleEncoding == jam2::gui::LoopbackSampleEncoding::Unsupported) {
            throw std::runtime_error("unsupported WASAPI loopback sample format");
        }
        const QString selectedEndpoint = endpointName(device.Get());
        const std::uint64_t barFrames = jam2::gui::recording_frames_for_bars(
            options.durationBars,
            options.beatsPerBar,
            options.bpm,
            sampleRate,
            options.tempoPulseUnits);
        const std::uint64_t targetRecordedFrames = options.durationFrames > 0
            ? static_cast<std::uint64_t>(std::llround(options.durationFrames * static_cast<double>(sampleRate) / qMax(1, options.targetSampleRate)))
            : barFrames > 0
            ? barFrames
            : (std::numeric_limits<std::uint64_t>::max)();

        checkHr(audioClient->Initialize(
                    AUDCLNT_SHAREMODE_SHARED,
                    AUDCLNT_STREAMFLAGS_LOOPBACK,
                    10000000,
                    0,
                    mixFormat.get(),
                    nullptr),
            "failed to initialize WASAPI loopback capture");

        ComPtr<IAudioCaptureClient> captureClient;
        checkHr(audioClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(captureClient.GetAddressOf())),
            "failed to get WASAPI capture client");

        checkHr(audioClient->Start(), "failed to start WASAPI loopback capture");
        std::uint64_t signalPackets = 0;
        std::size_t minimumActiveChannels = channels;
        std::size_t maximumActiveChannels = 0;
        std::vector<double> channelPeaks(channels, 0.0);
        jam2::gui::LoopbackTakeAccumulator capture(
            options, sampleRate, targetRecordedFrames);
        while (!capture.reachedDuration() && !stopRequested_.load(std::memory_order_acquire)) {
            UINT32 packetFrames = 0;
            checkHr(captureClient->GetNextPacketSize(&packetFrames), "failed to read WASAPI packet size");
            if (packetFrames == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            BYTE* data = nullptr;
            UINT32 framesAvailable = 0;
            DWORD flags = 0;
            checkHr(captureClient->GetBuffer(&data, &framesAvailable, &flags, nullptr, nullptr), "failed to get WASAPI capture buffer");
            const UINT32 framesToWrite = framesAvailable;
            std::fill(channelPeaks.begin(), channelPeaks.end(), 0.0);
            double loudestPeak = 0.0;
            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) == 0) {
                for (UINT32 frame = 0; frame < framesToWrite; ++frame) {
                    const BYTE* frameData =
                        data + static_cast<std::size_t>(frame) * mixFormat->nBlockAlign;
                    for (WORD channel = 0; channel < channels; ++channel) {
                        const double peak = std::abs(
                            jam2::gui::decode_loopback_sample(
                                std::span<const std::uint8_t>(
                                    reinterpret_cast<const std::uint8_t*>(frameData),
                                    mixFormat->nBlockAlign),
                                sampleEncoding,
                                channel));
                        channelPeaks[channel] = std::max(channelPeaks[channel], peak);
                        loudestPeak = std::max(loudestPeak, peak);
                    }
                }
            }
            const std::size_t activeChannels =
                jam2::audio::block_downmix_active_channels(
                    std::span<const double>(
                        channelPeaks.data(),
                        channelPeaks.size()));
            if (loudestPeak > 0.0) {
                ++signalPackets;
                minimumActiveChannels =
                    std::min(minimumActiveChannels, activeChannels);
                maximumActiveChannels =
                    std::max(maximumActiveChannels, activeChannels);
            }
            double packetPeak = 0;
            for (UINT32 frame = 0; frame < framesToWrite && !capture.reachedDuration(); ++frame) {
                double mono = 0.0;
                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) == 0 &&
                    activeChannels > 0) {
                    const BYTE* frameData = data + static_cast<std::size_t>(frame) * mixFormat->nBlockAlign;
                    for (WORD channel = 0; channel < channels; ++channel) {
                        if (!jam2::audio::block_downmix_channel_active(
                                channelPeaks[channel],
                                loudestPeak)) {
                            continue;
                        }
                        mono += jam2::gui::decode_loopback_sample(
                            std::span<const std::uint8_t>(
                                reinterpret_cast<const std::uint8_t*>(frameData),
                                mixFormat->nBlockAlign),
                            sampleEncoding,
                            channel);
                    }
                    mono /= static_cast<double>(activeChannels);
                }
                capture.push(jam2::gui::normalized_to_pcm16(mono));
                packetPeak = std::max(packetPeak, std::abs(mono));
            }
            options.onPreview(capture.recordedFrames() * options.targetSampleRate / sampleRate,
                static_cast<int>(std::min(1.0, packetPeak) * 1000000));
            checkHr(captureClient->ReleaseBuffer(framesAvailable), "failed to release WASAPI capture buffer");
        }
        checkHr(audioClient->Stop(), "failed to stop WASAPI loopback capture");
        std::vector<std::int16_t> sourceSamples = capture.finish();
        std::vector<std::int16_t> outputSamples =
            jam2::gui::resample_pcm16_mono(
                sourceSamples,
                sampleRate,
                options.targetSampleRate);
        const jam2::gui::LoopbackCaptureContent captureContent =
            jam2::gui::classify_loopback_capture_content(
                capture.rawFrames(), sourceSamples.size());
        diagnostics = QStringLiteral(
            "loopback capture endpoint=\"%1\" channels=%2 channel_mask=0x%3 "
            "source_sample_rate=%4 target_sample_rate=%5 resampled=%6 "
            "resample_ratio=%7 source_frames=%8 output_frames=%9 "
            "bits=%10 valid_bits=%11 fold_down=active-average-30dB "
            "signal_packets=%12 active_channels_min=%13 active_channels_max=%14 "
            "duration_bars=%15 duration_target_frames=%16 capture_frames=%17 "
            "duration_counted_frames=%18 silence_threshold_db=%19 "
            "trim_leading=%20 trim_trailing=%21 recorded_peak_dbfs=%22")
            .arg(selectedEndpoint)
            .arg(channels)
            .arg(QString::number(channelMask, 16))
            .arg(sampleRate)
            .arg(options.targetSampleRate)
            .arg(sampleRate == options.targetSampleRate
                ? QStringLiteral("no")
                : QStringLiteral("yes"))
            .arg(
                static_cast<double>(options.targetSampleRate) /
                    static_cast<double>(sampleRate),
                0,
                'f',
                8)
            .arg(static_cast<qulonglong>(sourceSamples.size()))
            .arg(static_cast<qulonglong>(outputSamples.size()))
            .arg(bitsPerSample)
            .arg(validBitsPerSample)
            .arg(signalPackets)
            .arg(signalPackets > 0 ? minimumActiveChannels : 0)
            .arg(maximumActiveChannels)
            .arg(options.durationBars)
            .arg(barFrames)
            .arg(capture.rawFrames())
            .arg(capture.recordedFrames())
            .arg(options.silenceThresholdDb, 0, 'f', 1)
            .arg(options.trimLeadingSilence ? QStringLiteral("yes") : QStringLiteral("no"))
            .arg(options.trimTrailingSilence ? QStringLiteral("yes") : QStringLiteral("no"))
            .arg(capture.peakDbfs(), 0, 'f', 2);
        error = jam2::gui::loopback_capture_content_error(captureContent);
        if (error.isEmpty()) {
            writeWav(
                options.outputPath,
                options.targetSampleRate,
                outputSamples);
            ok = true;
        }
#elif defined(__APPLE__)
        auto result = jam2::gui::capture_mac_loopback(options, stopRequested_);
        ok = result.ok;
        error = std::move(result.error);
        diagnostics = std::move(result.diagnostics);
#else
        throw std::runtime_error("internal loopback recording is currently implemented on Windows only");
#endif
        }
    } catch (const std::exception& ex) {
        error = QString::fromUtf8(ex.what());
    }
    running_.store(false, std::memory_order_release);
    if (finished) {
        try {
            finished(ok, options.outputPath, error, diagnostics);
        } catch (...) {
            // This is the top-level boundary of the recorder's worker thread.
            // Completion observers must not be able to terminate the process.
        }
    }
}
