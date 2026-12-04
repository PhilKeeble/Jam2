#include "audio_device.hpp"
#include "recording_calibration.hpp"
#include "audio_device_processing.hpp"
#include "duplex_processing.hpp"
#include "audio_device_recovery.hpp"
#include "asio_driver_lease.hpp"
#include "wasapi_device.hpp"
#include "audio_ring.hpp"

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <objbase.h>

#include "iasiodrv.h"

namespace jam2::audio {
namespace {

namespace processing = device_processing;

class RegistryKey {
public:
    RegistryKey() = default;
    ~RegistryKey()
    {
        if (key_ != nullptr) {
            RegCloseKey(key_);
        }
    }

    RegistryKey(const RegistryKey&) = delete;
    RegistryKey& operator=(const RegistryKey&) = delete;

    HKEY* out()
    {
        if (key_ != nullptr) {
            RegCloseKey(key_);
            key_ = nullptr;
        }
        return &key_;
    }

    HKEY get() const { return key_; }
    explicit operator bool() const { return key_ != nullptr; }

private:
    HKEY key_ = nullptr;
};

std::string hresult_text(HRESULT hr)
{
    std::ostringstream out;
    out << "0x" << std::hex << std::setw(8) << std::setfill('0') << static_cast<unsigned long>(hr);
    return out.str();
}

class ComRuntime {
public:
    ComRuntime()
    {
        const HRESULT hr = CoInitialize(nullptr);
        if (FAILED(hr)) {
            throw std::runtime_error("CoInitialize failed: " + hresult_text(hr));
        }
        initialized_ = true;
    }

    ~ComRuntime()
    {
        if (initialized_) {
            CoUninitialize();
        }
    }

    ComRuntime(const ComRuntime&) = delete;
    ComRuntime& operator=(const ComRuntime&) = delete;
    ComRuntime(ComRuntime&& other) noexcept : initialized_(other.initialized_)
    {
        other.initialized_ = false;
    }
    ComRuntime& operator=(ComRuntime&& other) noexcept
    {
        if (this != &other) {
            if (initialized_) {
                CoUninitialize();
            }
            initialized_ = other.initialized_;
            other.initialized_ = false;
        }
        return *this;
    }

private:
    bool initialized_ = false;
};

class AsioDriver {
public:
    explicit AsioDriver(IASIO* driver) : driver_(driver) {}
    ~AsioDriver()
    {
        if (driver_ != nullptr) {
            driver_->Release();
        }
    }

    AsioDriver(const AsioDriver&) = delete;
    AsioDriver& operator=(const AsioDriver&) = delete;
    AsioDriver(AsioDriver&& other) noexcept : driver_(other.driver_)
    {
        other.driver_ = nullptr;
    }
    AsioDriver& operator=(AsioDriver&& other) noexcept
    {
        if (this != &other) {
            if (driver_ != nullptr) {
                driver_->Release();
            }
            driver_ = other.driver_;
            other.driver_ = nullptr;
        }
        return *this;
    }

    IASIO* get() const { return driver_; }

private:
    IASIO* driver_ = nullptr;
};

void require_asio_ok(ASIOError error, const char* operation)
{
    if (error != ASE_OK && error != ASE_SUCCESS) {
        throw std::runtime_error(std::string(operation) + " failed with ASIO error " + std::to_string(error));
    }
}

std::string asio_sample_type_name(ASIOSampleType type)
{
    switch (type) {
    case ASIOSTInt16LSB: return "ASIO Int16 LSB";
    case ASIOSTInt24LSB: return "ASIO Int24 LSB";
    case ASIOSTInt32LSB: return "ASIO Int32 LSB";
    case ASIOSTFloat32LSB: return "ASIO Float32 LSB";
    case ASIOSTFloat64LSB: return "ASIO Float64 LSB";
    case ASIOSTInt16MSB: return "ASIO Int16 MSB";
    case ASIOSTInt24MSB: return "ASIO Int24 MSB";
    case ASIOSTInt32MSB: return "ASIO Int32 MSB";
    case ASIOSTFloat32MSB: return "ASIO Float32 MSB";
    case ASIOSTFloat64MSB: return "ASIO Float64 MSB";
    case ASIOSTInt32LSB16: return "ASIO Int32 LSB 16-bit";
    case ASIOSTInt32LSB18: return "ASIO Int32 LSB 18-bit";
    case ASIOSTInt32LSB20: return "ASIO Int32 LSB 20-bit";
    case ASIOSTInt32LSB24: return "ASIO Int32 LSB 24-bit";
    case ASIOSTInt32MSB16: return "ASIO Int32 MSB 16-bit";
    case ASIOSTInt32MSB18: return "ASIO Int32 MSB 18-bit";
    case ASIOSTInt32MSB20: return "ASIO Int32 MSB 20-bit";
    case ASIOSTInt32MSB24: return "ASIO Int32 MSB 24-bit";
    default: break;
    }
    std::ostringstream out;
    out << "ASIO sample type " << static_cast<long>(type);
    return out.str();
}

std::string one_based_channel_text(int channel)
{
    return channel >= 0 ? std::to_string(channel + 1) : std::string("off");
}

std::string selected_channel_range_text(const ChannelSelection& channels, bool input)
{
    const auto& selected = input ? channels.input : channels.output;
    if (selected.empty()) {
        return "off";
    }
    std::ostringstream out;
    for (std::size_t i = 0; i < selected.size(); ++i) {
        if (i > 0) {
            out << ",";
        }
        out << one_based_channel_text(selected[i]);
    }
    return out.str();
}

processing::DriverOutputReadyObservation output_ready_observation(
    ASIOError error) noexcept
{
    if (error == ASE_OK) {
        return processing::DriverOutputReadyObservation::Accepted;
    }
    if (error == ASE_NotPresent) {
        return processing::DriverOutputReadyObservation::Unsupported;
    }
    return processing::DriverOutputReadyObservation::Error;
}

void publish_output_ready_state(
    StreamControl* control,
    const processing::DriverOutputReadyState& state) noexcept
{
    if (control == nullptr) {
        return;
    }
    control->driver_output_ready_error.store(state.error, std::memory_order_relaxed);
    if (!state.shouldNotify()) {
        control->driver_output_ready_latency_reduction_frames.store(
            0, std::memory_order_relaxed);
    }
    control->driver_output_ready_status.store(
        static_cast<int>(state.status), std::memory_order_release);
}

std::string channel_range_error(
    const char* backend,
    const char* direction,
    const ChannelSelection& channels,
    long available,
    bool input)
{
    std::ostringstream out;
    out << "selected " << backend << " " << direction << " channel(s) "
        << selected_channel_range_text(channels, input)
        << " out of range; device has " << available << " " << direction
        << " channel(s)";
    return out.str();
}

struct DuplexContext : processing::DuplexProcessingState {
    std::vector<ASIOBufferInfo*> inputs;
    std::vector<ASIOBufferInfo*> outputs;
    std::vector<const std::int32_t*> native_input_pointers;
    IASIO* driver = nullptr;
    processing::DriverOutputReadyState output_ready;
    std::atomic<bool> processing_enabled{false};
    std::atomic<std::uint64_t> physical_callbacks{0};
    std::atomic<long> device_error{0};
};

// Separate callback entry points keep a capture-only ASIO driver from ever
// publishing the primary engine clock or touching its capture/playback rings.
class AsioSecondaryInput final : public SecondaryInputStream {
public:
    AsioSecondaryInput(const SecondaryInputConfig& config, int rate, AsioDriverLease lease, ComRuntime com, AsioDriver driver)
        : SecondaryInputStream(config, rate), config_(config), lease_(std::move(lease)), com_(std::move(com)), driver_(std::move(driver)), rate_(rate) {}
    ~AsioSecondaryInput() override {
        if (started_) {
            const auto error = driver_.get()->stop();
            if (error != ASE_OK && error != ASE_SUCCESS) buffer_.fail(error);
        }
        if (created_) {
            const auto error = driver_.get()->disposeBuffers();
            if (error != ASE_OK && error != ASE_SUCCESS) buffer_.fail(error);
        }
        if (active_ == this) active_ = nullptr;
    }
    void start(int rate) {
        if (active_) throw std::runtime_error("A secondary ASIO driver is already active");
        long inputs = 0, outputs = 0;
        require_asio_ok(driver_.get()->getChannels(&inputs, &outputs), "Secondary ASIO getChannels");
        buffers_.resize(config_.channels.size()); pointers_.resize(buffers_.size());
        for (std::size_t i = 0; i < buffers_.size(); ++i) {
            const auto channel = config_.channels[i];
            if (channel >= inputs) throw std::runtime_error("Secondary ASIO input channel is out of range");
            ASIOChannelInfo info{}; info.channel = channel; info.isInput = ASIOTrue;
            require_asio_ok(driver_.get()->getChannelInfo(&info), "Secondary ASIO getChannelInfo");
            if (info.type != ASIOSTInt32LSB) throw std::runtime_error("Secondary ASIO supports Int32LSB input only");
            buffers_[i].isInput = ASIOTrue; buffers_[i].channelNum = channel;
        }
        require_asio_ok(driver_.get()->canSampleRate(rate), "Secondary ASIO sample rate support");
        require_asio_ok(driver_.get()->setSampleRate(rate), "Secondary ASIO setSampleRate");
        ASIOSampleRate actual = 0;
        require_asio_ok(driver_.get()->getSampleRate(&actual), "Secondary ASIO getSampleRate");
        if (std::abs(actual - rate) > 1.) throw std::runtime_error("Secondary ASIO sample rate mismatch");
        long minimum = 0, maximum = 0, preferred = 0, granularity = 0;
        require_asio_ok(driver_.get()->getBufferSize(&minimum, &maximum, &preferred, &granularity), "Secondary ASIO getBufferSize");
        frames_ = config_.buffer_frames > 0 ? config_.buffer_frames : preferred;
        if (frames_ < minimum || frames_ > maximum || frames_ > 65536)
            throw std::runtime_error("Secondary ASIO buffer size is outside the driver range");
        callbacks_.bufferSwitch = switch_buffer;
        callbacks_.bufferSwitchTimeInfo = switch_time;
        callbacks_.sampleRateDidChange = rate_changed;
        callbacks_.asioMessage = message;
        active_ = this;
        require_asio_ok(driver_.get()->createBuffers(buffers_.data(), static_cast<long>(buffers_.size()), frames_, &callbacks_),
            "Secondary ASIO createBuffers");
        created_ = true;
        require_asio_ok(driver_.get()->start(), "Secondary ASIO start"); started_ = true;
    }
private:
    static void switch_buffer(long index, ASIOBool) noexcept {
        auto* self = active_;
        if (!self) return;
        for (std::size_t i = 0; i < self->buffers_.size(); ++i)
            self->pointers_[i] = static_cast<const std::int32_t*>(self->buffers_[i].buffers[index]);
        // ASIO's reported input latency precedes callback delivery. The bridge
        // publishes callback-age diagnostics when precise driver timestamps are unavailable.
        const auto now = processing::callback_now_us();
        const auto blockUs = static_cast<std::uint64_t>(self->frames_) * 1000000ULL / self->rate_;
        self->buffer_.push(self->pointers_, self->frames_, now >= blockUs ? now - blockUs : 0);
    }
    static ASIOTime* switch_time(ASIOTime* time, long index, ASIOBool direct) noexcept {
        switch_buffer(index, direct); return time;
    }
    static void rate_changed(ASIOSampleRate rate) noexcept {
        if (active_ && std::abs(rate - active_->rate_) > 1.) active_->buffer_.fail(ASE_InvalidMode);
    }
    static long message(long selector, long value, void*, double*) noexcept {
        if (selector == kAsioSelectorSupported)
            return value == kAsioResetRequest || value == kAsioResyncRequest || value == kAsioEngineVersion;
        if (selector == kAsioResetRequest || selector == kAsioResyncRequest) {
            if (active_) active_->buffer_.fail(ASE_InvalidMode);
            return 1;
        }
        return selector == kAsioEngineVersion ? 2 : 0;
    }
    inline static AsioSecondaryInput* active_ = nullptr;
    SecondaryInputConfig config_;
    AsioDriverLease lease_;
    ComRuntime com_;
    AsioDriver driver_;
    std::vector<ASIOBufferInfo> buffers_;
    std::vector<const std::int32_t*> pointers_;
    ASIOCallbacks callbacks_{};
    long frames_ = 0;
    int rate_ = 48000;
    bool created_ = false, started_ = false;
};

std::atomic<DuplexContext*> g_duplex_context{nullptr};
std::atomic<unsigned> g_duplex_callbacks{0};

struct AsioCallbackScope {
    AsioCallbackScope() noexcept { g_duplex_callbacks.fetch_add(1); }
    ~AsioCallbackScope() { g_duplex_callbacks.fetch_sub(1); }
};

void asio_sample_rate_changed(ASIOSampleRate rate)
{
    AsioCallbackScope scope;
    if (auto* context = g_duplex_context.load(); context && std::abs(rate - context->sample_rate) > 1.0)
        context->device_error.store(ASE_InvalidMode);
}

long asio_message(long selector, long value, void*, double*)
{
    if (selector == kAsioSelectorSupported)
        return value == kAsioResetRequest || value == kAsioResyncRequest || value == kAsioEngineVersion;
    if (selector == kAsioEngineVersion) return 2;
    if (selector == kAsioResetRequest || selector == kAsioResyncRequest) {
        AsioCallbackScope scope;
        if (auto* context = g_duplex_context.load()) context->device_error.store(ASE_InvalidMode);
        return 1;
    }
    return 0;
}

void duplex_buffer_switch(long double_buffer_index, ASIOBool)
{
    AsioCallbackScope scope;
    auto* context = g_duplex_context.load();
    if (!context || !context->capture || !context->playback) return;
    context->physical_callbacks.fetch_add(1, std::memory_order_relaxed);
    if (!context->processing_enabled.load()) {
        for (auto* output : context->outputs)
            if (output && output->buffers[double_buffer_index])
                std::memset(output->buffers[double_buffer_index], 0,
                    static_cast<std::size_t>(context->buffer_size) * sizeof(std::int32_t));
        return;
    }
    const auto began = processing::callback_now_us();
    processing::observe_callback_interval(context->callback_intervals, began,
        static_cast<std::size_t>(context->buffer_size), context->sample_rate);
    for (std::size_t i = 0; i < context->inputs.size(); ++i) {
        auto* input = context->inputs[i];
        context->native_input_pointers[i] = input
            ? static_cast<const std::int32_t*>(input->buffers[double_buffer_index]) : nullptr;
    }
    processing::process_duplex_block(*context, context->native_input_pointers,
        static_cast<std::size_t>(context->buffer_size), !context->outputs.empty(), {}, false);
    bool written = false;
    for (auto* output : context->outputs) {
        if (output && output->buffers[double_buffer_index]) {
            std::memcpy(output->buffers[double_buffer_index], context->playback_scratch.data(),
                static_cast<std::size_t>(context->buffer_size) * sizeof(std::int32_t));
            written = true;
        }
    }
    if (written && context->driver && context->output_ready.shouldNotify()) {
        const auto error = context->driver->outputReady();
        if (error != ASE_OK) {
            context->output_ready.observe(output_ready_observation(error), error);
            publish_output_ready_state(context->control, context->output_ready);
        }
    }
    processing::observe_callback_work(context->callback_intervals, began, processing::callback_now_us());
}

ASIOTime* duplex_buffer_switch_time_info(ASIOTime* params, long double_buffer_index, ASIOBool direct_process)
{
    duplex_buffer_switch(double_buffer_index, direct_process);
    return params;
}

class WindowsDeviceStream final : public RecoverableDeviceStream {
public:
    WindowsDeviceStream(
        AsioDriverLease lease,
        ComRuntime com,
        AsioDriver driver,
        DeviceInfo device,
        std::vector<ASIOBufferInfo> buffers,
        long buffer_size,
        InputChannels input_channels,
        ChannelSelection channels,
        int output_channel_count,
        MonoRingBuffer& capture_ring,
        MonoRingBuffer& pitch_ring,
        MonoRingBuffer& playback_ring,
        std::size_t playback_prefill_frames,
        StreamControl& control,
        OutputRecorder* recorder,
        TrackTakeRecorder* track_take_recorder,
        double sample_rate)
        : lease_(std::move(lease)), com_(std::move(com)),
          driver_(std::move(driver)),
          device_(std::move(device)),
          buffers_(std::move(buffers)),
          sample_rate_(sample_rate),
          buffer_size_(buffer_size),
          input_channels_(input_channels),
          channels_(channels)
    {
        const std::size_t input_count = channels_.input.size();
        context_.inputs.reserve(input_count);
        for (std::size_t index = 0; index < input_count; ++index) {
            context_.inputs.push_back(&buffers_[index]);
        }
        context_.outputs.reserve(static_cast<std::size_t>(output_channel_count));
        for (std::size_t index = 0; index < static_cast<std::size_t>(output_channel_count); ++index) {
            context_.outputs.push_back(&buffers_[input_count + index]);
        }
        context_.buffer_size = buffer_size;
        context_.input_channels = input_channels;
        context_.capture = &capture_ring;
        context_.pitch = &pitch_ring;
        context_.playback = &playback_ring;
        context_.control = &control;
        context_.driver = driver_.get();
        context_.recorder = recorder;
        context_.track_take_recorder = track_take_recorder;
        context_.native_input_pointers.resize(input_count);
        processing::prepare_duplex_processing(context_, static_cast<std::size_t>(buffer_size), input_count, sample_rate);
        context_.playback_prefill_frames = playback_prefill_frames;
        context_.sample_rate = sample_rate;
    }

    ~WindowsDeviceStream() override
    {
        (void)closeDevice();
    }

    long closeDevice() noexcept override {
        suspendProcessing();
        auto* expected = &context_;
        g_duplex_context.compare_exchange_strong(expected, nullptr);
        while (g_duplex_callbacks.load()) std::this_thread::yield();
        long failure = 0;
        if (started_) {
            const auto result = driver_.get()->stop(); started_ = false;
            if (result != ASE_OK && result != ASE_SUCCESS) failure = result;
        }
        if (created_) {
            const auto result = driver_.get()->disposeBuffers(); created_ = false;
            if (result != ASE_OK && result != ASE_SUCCESS) failure = result;
        }
        return failure;
    }
    void suspendProcessing() noexcept override {
        context_.processing_enabled.store(false);
        while (g_duplex_callbacks.load()) std::this_thread::yield();
    }
    void resumeProcessing() noexcept override {
        context_.engine_frame_counter = context_.control->engine_frame_counter.load(std::memory_order_acquire);
        context_.callback_generation = context_.control->audio_callback_generation.load(std::memory_order_acquire) & ~1ULL;
        context_.processing_enabled.store(true);
    }
    std::uint64_t hardwareCallbacks() const noexcept override {
        return context_.physical_callbacks.load(std::memory_order_relaxed);
    }
    DeviceStreamStatus status() const noexcept override {
        DeviceStreamStatus value; value.error = context_.device_error.load(std::memory_order_relaxed);
        value.failed = value.error != 0; return value;
    }

    WindowsDeviceStream(const WindowsDeviceStream&) = delete;
    WindowsDeviceStream& operator=(const WindowsDeviceStream&) = delete;

    void start()
    {
        callbacks_.bufferSwitch = duplex_buffer_switch;
        callbacks_.sampleRateDidChange = asio_sample_rate_changed;
        callbacks_.asioMessage = asio_message;
        callbacks_.bufferSwitchTimeInfo = duplex_buffer_switch_time_info;

        DuplexContext* expected = nullptr;
        if (!g_duplex_context.compare_exchange_strong(expected, &context_))
            throw std::runtime_error("A primary ASIO driver is already active");
        require_asio_ok(
            driver_.get()->createBuffers(buffers_.data(), static_cast<long>(buffers_.size()), buffer_size_, &callbacks_),
            "ASIO createBuffers");
        created_ = true;
        long baseline_input_latency = 0;
        long baseline_output_latency = 0;
        require_asio_ok(
            driver_.get()->getLatencies(
                &baseline_input_latency, &baseline_output_latency),
            "ASIO getLatencies before outputReady");
        (void)baseline_input_latency;
        if (!context_.outputs.empty()) {
            const ASIOError ready_error = driver_.get()->outputReady();
            context_.output_ready.observe(
                output_ready_observation(ready_error), ready_error);
            publish_output_ready_state(context_.control, context_.output_ready);
        }
        long reported_input_latency = 0;
        long reported_output_latency = 0;
        require_asio_ok(
            driver_.get()->getLatencies(&reported_input_latency, &reported_output_latency),
            "ASIO getLatencies after outputReady");
        input_latency_frames_ = (std::max)(0L, reported_input_latency);
        output_latency_frames_ = context_.outputs.empty() ? 0L : (std::max)(0L, reported_output_latency);
        context_.control->driver_output_ready_latency_reduction_frames.store(
            processing::driver_output_ready_latency_reduction(
                context_.output_ready,
                (std::max)(0L, baseline_output_latency),
                output_latency_frames_),
            std::memory_order_relaxed);
        context_.control->input_latency_frames.store(
            static_cast<std::uint32_t>(input_latency_frames_),
            std::memory_order_relaxed);
        context_.control->output_latency_frames.store(
            static_cast<std::uint32_t>(output_latency_frames_),
            std::memory_order_relaxed);
        context_.control->recording_latency_compensation_frames.store(
            static_cast<std::uint64_t>(input_latency_frames_) + static_cast<std::uint64_t>(output_latency_frames_),
            std::memory_order_relaxed);
        require_asio_ok(driver_.get()->start(), "ASIO start");
        started_ = true;
    }

    long callbacks() const override
    {
        return context_.callbacks.load(std::memory_order_relaxed);
    }

    bool playback_prefilled() const override
    {
        return context_.playback_prefilled.load(std::memory_order_relaxed);
    }

    StreamInfo info() const override
    {
        StreamInfo result;
        result.device = device_;
        result.sample_rate = sample_rate_;
        result.buffer_size = buffer_size_;
        result.input_latency_frames = input_latency_frames_;
        result.output_latency_frames = output_latency_frames_;
        result.input_channels = input_channels_;
        result.channels = channels_;
        result.sample_format = asio_sample_type_name(ASIOSTInt32LSB);
        return result;
    }

    CallbackTimingStats callback_timing_stats() const override
    {
        return CallbackTimingStats{
            context_.callback_intervals.minimumUs.load(std::memory_order_relaxed),
            context_.callback_intervals.sumUs.load(std::memory_order_relaxed),
            context_.callback_intervals.maximumUs.load(std::memory_order_relaxed),
            context_.callback_intervals.samples.load(std::memory_order_relaxed),
            context_.callback_intervals.gapsOver1_1x.load(std::memory_order_relaxed),
            context_.callback_intervals.gapsOver1_5x.load(std::memory_order_relaxed),
            context_.callback_intervals.gapsOver2x.load(std::memory_order_relaxed),
            context_.callback_intervals.workMinimumUs.load(std::memory_order_relaxed),
            context_.callback_intervals.workSumUs.load(std::memory_order_relaxed),
            context_.callback_intervals.workMaximumUs.load(std::memory_order_relaxed),
            context_.callback_intervals.workSamples.load(std::memory_order_relaxed),
        };
    }

private:
    AsioDriverLease lease_;
    ComRuntime com_;
    AsioDriver driver_;
    DeviceInfo device_;
    std::vector<ASIOBufferInfo> buffers_;
    ASIOCallbacks callbacks_{};
    DuplexContext context_{};
    double sample_rate_ = 0.0;
    long buffer_size_ = 0;
    long input_latency_frames_ = 0;
    long output_latency_frames_ = 0;
    InputChannels input_channels_ = InputChannels::Mono;
    ChannelSelection channels_;
    bool created_ = false;
    bool started_ = false;
};

std::string read_string_value(HKEY key, const char* value_name)
{
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExA(key, value_name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS ||
        (type != REG_SZ && type != REG_EXPAND_SZ) || size == 0) {
        return {};
    }

    std::string value(size, '\0');
    if (RegQueryValueExA(
            key,
            value_name,
            nullptr,
            &type,
            reinterpret_cast<LPBYTE>(value.data()),
            &size) != ERROR_SUCCESS) {
        return {};
    }
    while (!value.empty() && value.back() == '\0') {
        value.pop_back();
    }
    return value;
}

std::string clsid_to_driver_path(const std::string& clsid)
{
    if (clsid.empty()) {
        return {};
    }
    const std::string subkey = "CLSID\\" + clsid + "\\InprocServer32";
    RegistryKey key;
    if (RegOpenKeyExA(HKEY_CLASSES_ROOT, subkey.c_str(), 0, KEY_READ, key.out()) != ERROR_SUCCESS) {
        return {};
    }
    return read_string_value(key.get(), nullptr);
}

void enumerate_asio_key(const char* registry_path, std::vector<DeviceInfo>& devices)
{
    RegistryKey root;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, registry_path, 0, KEY_READ, root.out()) != ERROR_SUCCESS) {
        return;
    }

    DWORD index = 0;
    for (;;) {
        std::array<char, 256> name{};
        DWORD name_size = static_cast<DWORD>(name.size());
        const LSTATUS status = RegEnumKeyExA(
            root.get(),
            index,
            name.data(),
            &name_size,
            nullptr,
            nullptr,
            nullptr,
            nullptr);
        if (status == ERROR_NO_MORE_ITEMS) {
            break;
        }
        if (status != ERROR_SUCCESS) {
            throw std::runtime_error("failed to enumerate ASIO registry key");
        }
        ++index;

        RegistryKey driver;
        const std::string driver_key_path = std::string(registry_path) + "\\" + name.data();
        if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, driver_key_path.c_str(), 0, KEY_READ, driver.out()) != ERROR_SUCCESS) {
            continue;
        }

        DeviceInfo info;
        info.backend = "ASIO";
        info.name = name.data();
        info.clsid = read_string_value(driver.get(), "CLSID");
        info.driver_path = clsid_to_driver_path(info.clsid);
        const auto duplicate = std::find_if(devices.begin(), devices.end(), [&](const DeviceInfo& existing) {
            if (!info.clsid.empty() && !existing.clsid.empty()) {
                return existing.clsid == info.clsid;
            }
            return existing.name == info.name;
        });
        if (duplicate != devices.end()) {
            continue;
        }
        info.id = static_cast<int>(devices.size());
        devices.push_back(std::move(info));
    }
}

} // namespace

std::vector<DeviceInfo> list_devices()
{
    std::vector<DeviceInfo> devices;
    enumerate_asio_key("SOFTWARE\\ASIO", devices);
    enumerate_asio_key("SOFTWARE\\WOW6432Node\\ASIO", devices);
    append_wasapi_devices(devices);
    return devices;
}

DeviceTestResult test_device(int id)
{
    const auto devices = list_devices();
    if (id < 0 || static_cast<std::size_t>(id) >= devices.size()) {
        throw std::runtime_error("audio device id is out of range");
    }
    const DeviceInfo& device = devices[static_cast<std::size_t>(id)];
    if (device.backend == "WASAPI") return test_wasapi_device(device);
    if (device.clsid.empty()) {
        throw std::runtime_error("selected ASIO device has no CLSID");
    }

    AsioDriverLease lease(device.clsid);
    ComRuntime com;
    wchar_t wide_clsid[64]{};
    const int converted = MultiByteToWideChar(
        CP_UTF8,
        0,
        device.clsid.c_str(),
        -1,
        wide_clsid,
        static_cast<int>(std::size(wide_clsid)));
    if (converted <= 0) {
        throw std::runtime_error("failed to convert ASIO CLSID");
    }

    CLSID clsid{};
    HRESULT hr = CLSIDFromString(wide_clsid, &clsid);
    if (FAILED(hr)) {
        throw std::runtime_error("CLSIDFromString failed: " + hresult_text(hr));
    }

    IASIO* raw_driver = nullptr;
    hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, reinterpret_cast<void**>(&raw_driver));
    if (FAILED(hr) || raw_driver == nullptr) {
        throw std::runtime_error("CoCreateInstance failed for ASIO driver: " + hresult_text(hr));
    }
    AsioDriver driver(raw_driver);

    if (driver.get()->init(GetConsoleWindow()) != ASIOTrue) {
        std::array<char, 256> message{};
        driver.get()->getErrorMessage(message.data());
        const std::string text = message.data();
        throw std::runtime_error(text.empty() ? "ASIO init failed" : "ASIO init failed: " + text);
    }

    DeviceTestResult capabilities;
    capabilities.device = device;
    long input_channels = 0;
    long output_channels = 0;
    require_asio_ok(driver.get()->getChannels(&input_channels, &output_channels), "ASIO getChannels");
    capabilities.device.input_channel_count = static_cast<std::size_t>((std::max)(0L, input_channels));
    capabilities.device.output_channel_count = static_cast<std::size_t>((std::max)(0L, output_channels));
    long min_buffer_size = 0;
    long max_buffer_size = 0;
    long preferred_buffer_size = 0;
    long buffer_granularity = 0;
    require_asio_ok(
        driver.get()->getBufferSize(
            &min_buffer_size,
            &max_buffer_size,
            &preferred_buffer_size,
            &buffer_granularity),
        "ASIO getBufferSize");

    ASIOSampleRate current_rate = 0.0;
    const ASIOError rate_error = driver.get()->getSampleRate(&current_rate);
    if (rate_error == ASE_OK || rate_error == ASE_SUCCESS) {
        capabilities.current_sample_rate = current_rate;
    }
    for (std::size_t index = 0; index < kTestSampleRates.size(); ++index) {
        const ASIOError result = driver.get()->canSampleRate(kTestSampleRates[index]);
        capabilities.sample_rate_supported[index] = result == ASE_OK || result == ASE_SUCCESS;
    }
    for (std::size_t index = 0; index < kTestBufferSizes.size(); ++index) {
        const long size = kTestBufferSizes[index];
        bool supported = size >= min_buffer_size && size <= max_buffer_size;
        if (supported && min_buffer_size == max_buffer_size) {
            supported = size == min_buffer_size;
        } else if (supported && buffer_granularity == -1) {
            supported = size > 0 && (size & (size - 1)) == 0;
        } else if (supported && buffer_granularity == 0) {
            supported = size == preferred_buffer_size;
        } else if (supported && buffer_granularity > 0) {
            supported = (size - min_buffer_size) % buffer_granularity == 0;
        }
        capabilities.buffer_size_supported[index] = supported;
    }
    return capabilities;
}

std::unique_ptr<SecondaryInputStream> start_secondary_input(const SecondaryInputConfig& config, int rate)
{
    if (config.backend == SecondaryInputBackend::Wasapi) return start_wasapi_secondary_input(config, rate);
    if (config.backend != SecondaryInputBackend::Asio) throw std::invalid_argument("Select a secondary input driver");
    const auto devices = list_devices();
    const auto selected = std::find_if(devices.begin(), devices.end(), [&](const DeviceInfo& device) {
        return device.backend == "ASIO" && stable_device_id(device) == config.device_id;
    });
    if (selected == devices.end()) throw std::runtime_error("Selected secondary ASIO device is unavailable");
    AsioDriverLease lease(selected->clsid);
    ComRuntime com;
    wchar_t wideClsid[64]{};
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, selected->clsid.c_str(), -1,
        wideClsid, static_cast<int>(std::size(wideClsid))) <= 0)
        throw std::runtime_error("Invalid secondary ASIO driver ID");
    CLSID clsid{};
    const auto converted = CLSIDFromString(wideClsid, &clsid);
    if (FAILED(converted)) throw std::runtime_error("Invalid secondary ASIO CLSID: " + hresult_text(converted));
    IASIO* raw = nullptr;
    const auto hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, reinterpret_cast<void**>(&raw));
    if (FAILED(hr) || !raw) throw std::runtime_error("Open secondary ASIO driver failed: " + hresult_text(hr));
    AsioDriver driver(raw);
    if (driver.get()->init(GetConsoleWindow()) != ASIOTrue) throw std::runtime_error("Secondary ASIO driver initialization failed");
    auto stream = std::make_unique<AsioSecondaryInput>(config, rate, std::move(lease), std::move(com), std::move(driver));
    stream->start(rate);
    return stream;
}

static std::unique_ptr<RecoverableDeviceStream> open_asio_stream(
    const std::string& driver_id,
    double requested_sample_rate,
    long buffer_size,
    InputChannels requested_input_channels,
    ChannelSelection channels,
    MonoRingBuffer& capture_ring,
    MonoRingBuffer& pitch_ring,
    MonoRingBuffer& playback_ring,
    std::size_t playback_prefill_frames,
    StreamControl& control,
    OutputRecorder* recorder,
    TrackTakeRecorder* track_take_recorder)
{
    const auto devices = list_devices();
    const auto found = std::find_if(devices.begin(), devices.end(), [&](const DeviceInfo& device) {
        return device.backend == "ASIO" && stable_device_id(device) == driver_id;
    });
    if (found == devices.end()) throw std::runtime_error("Selected ASIO driver is unavailable");
    const DeviceInfo& device = *found;
    if (device.clsid.empty()) {
        throw std::runtime_error("selected ASIO device has no CLSID");
    }

    AsioDriverLease lease(device.clsid);
    ComRuntime com;
    wchar_t wide_clsid[64]{};
    const int converted = MultiByteToWideChar(
        CP_UTF8,
        0,
        device.clsid.c_str(),
        -1,
        wide_clsid,
        static_cast<int>(std::size(wide_clsid)));
    if (converted <= 0) {
        throw std::runtime_error("failed to convert ASIO CLSID");
    }

    CLSID clsid{};
    HRESULT hr = CLSIDFromString(wide_clsid, &clsid);
    if (FAILED(hr)) {
        throw std::runtime_error("CLSIDFromString failed: " + hresult_text(hr));
    }

    IASIO* raw_driver = nullptr;
    hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, reinterpret_cast<void**>(&raw_driver));
    if (FAILED(hr) || raw_driver == nullptr) {
        throw std::runtime_error("CoCreateInstance failed for ASIO driver: " + hresult_text(hr));
    }
    AsioDriver driver(raw_driver);

    if (driver.get()->init(GetConsoleWindow()) != ASIOTrue) {
        std::array<char, 256> message{};
        driver.get()->getErrorMessage(message.data());
        const std::string text = message.data();
        throw std::runtime_error(text.empty() ? "ASIO init failed" : "ASIO init failed: " + text);
    }

    long input_channels = 0;
    long output_channels = 0;
    require_asio_ok(driver.get()->getChannels(&input_channels, &output_channels), "ASIO getChannels");
    if (input_channels <= 0) {
        throw std::runtime_error("ASIO stream requires at least one input channel");
    }
    const int selected_input_channels = static_cast<int>(channels.input.size());
    const int selected_output_channels = static_cast<int>(channels.output.size());
    if (selected_input_channels <= 0) {
        throw std::runtime_error("ASIO stream requires at least one selected input channel");
    }
    if (selected_output_channels > 0 && output_channels <= 0) {
        throw std::runtime_error("ASIO stream selected output channels but device has no output channels");
    }
    for (int channel : channels.input) {
        if (channel < 0 || channel >= input_channels) {
            throw std::runtime_error(channel_range_error("ASIO", "input", channels, input_channels, true));
        }
    }
    for (int channel : channels.output) {
        if (channel < 0 || channel >= output_channels) {
            throw std::runtime_error(channel_range_error("ASIO", "output", channels, output_channels, false));
        }
    }

    long min_buffer = 0;
    long max_buffer = 0;
    long preferred_buffer = 0;
    long granularity = 0;
    require_asio_ok(driver.get()->getBufferSize(&min_buffer, &max_buffer, &preferred_buffer, &granularity), "ASIO getBufferSize");
    if (buffer_size <= 0) {
        buffer_size = preferred_buffer;
    }
    if (buffer_size < min_buffer || buffer_size > max_buffer) {
        throw std::runtime_error("requested ASIO buffer size is outside the device min/max range");
    }
    if (playback_prefill_frames > playback_ring.capacity()) {
        throw std::runtime_error("playback prefill must fit within playback ring capacity");
    }

    ASIOSampleRate current_rate = 0.0;
    (void)driver.get()->getSampleRate(&current_rate);
    if (requested_sample_rate > 0.0 && current_rate != requested_sample_rate) {
        const ASIOError can_rate = driver.get()->canSampleRate(requested_sample_rate);
        if (can_rate != ASE_OK && can_rate != ASE_SUCCESS) {
            throw std::runtime_error("requested ASIO sample rate is not supported");
        }
        require_asio_ok(driver.get()->setSampleRate(requested_sample_rate), "ASIO setSampleRate");
        (void)driver.get()->getSampleRate(&current_rate);
    }

    for (int index = 0; index < selected_input_channels; ++index) {
        ASIOChannelInfo input_info{};
        input_info.channel = channels.input[static_cast<std::size_t>(index)];
        input_info.isInput = ASIOTrue;
        require_asio_ok(driver.get()->getChannelInfo(&input_info), "ASIO getChannelInfo input");
        if (input_info.type != ASIOSTInt32LSB) {
            throw std::runtime_error("ASIO duplex stream currently supports Int32LSB input only");
        }
    }
    for (int index = 0; index < selected_output_channels; ++index) {
        ASIOChannelInfo output_info{};
        output_info.channel = channels.output[static_cast<std::size_t>(index)];
        output_info.isInput = ASIOFalse;
        require_asio_ok(driver.get()->getChannelInfo(&output_info), "ASIO getChannelInfo output");
        if (output_info.type != ASIOSTInt32LSB) {
            throw std::runtime_error("ASIO duplex stream currently supports Int32LSB output only");
        }
    }

    std::vector<ASIOBufferInfo> buffers(static_cast<std::size_t>(selected_input_channels + selected_output_channels));
    for (int index = 0; index < selected_input_channels; ++index) {
        buffers[static_cast<std::size_t>(index)].isInput = ASIOTrue;
        buffers[static_cast<std::size_t>(index)].channelNum = channels.input[static_cast<std::size_t>(index)];
    }
    for (int index = 0; index < selected_output_channels; ++index) {
        const std::size_t buffer_index = static_cast<std::size_t>(selected_input_channels + index);
        buffers[buffer_index].isInput = ASIOFalse;
        buffers[buffer_index].channelNum = channels.output[static_cast<std::size_t>(index)];
    }

    auto stream = std::make_unique<WindowsDeviceStream>(
        std::move(lease),
        std::move(com),
        std::move(driver),
        device,
        std::move(buffers),
        buffer_size,
        requested_input_channels,
        channels,
        selected_output_channels,
        capture_ring,
        pitch_ring,
        playback_ring,
        playback_prefill_frames,
        control,
        recorder,
        track_take_recorder,
        current_rate);
    stream->start();
    return stream;
}

std::unique_ptr<DeviceStream> start_duplex_stream(
    int id, double rate, long frames, InputChannels input_channels, ChannelSelection channels,
    MonoRingBuffer& capture, MonoRingBuffer& pitch, MonoRingBuffer& playback,
    std::size_t prefill, StreamControl& control, OutputRecorder* recorder,
    TrackTakeRecorder* takes, const WasapiConfig& wasapi, const CoreAudioConfig& coreaudio,
    const SecondaryInputConfig& secondary)
{
    if (secondary.backend == SecondaryInputBackend::CoreAudio)
        throw std::runtime_error("CoreAudio is only available on macOS");
    if (!coreaudio.output_device_uid.empty()) throw std::runtime_error("CoreAudio is only available on macOS");
    if (!wasapi.output_endpoint_id.empty()) return start_wasapi_stream(
        id, rate, frames, wasapi, capture, pitch, playback, prefill, control, recorder, takes);
    const auto devices = list_devices();
    if (id < 0 || static_cast<std::size_t>(id) >= devices.size())
        throw std::runtime_error("audio device id is out of range");
    const auto driver_id = stable_device_id(devices[static_cast<std::size_t>(id)]);
    return start_recovering_device_stream([=, &capture, &pitch, &playback, &control]() mutable {
        auto stream = open_asio_stream(driver_id, rate, frames, input_channels, channels,
            capture, pitch, playback, prefill, control, recorder, takes);
        // An automatic initial selection becomes the actual working quantum.
        // Reattachment must preserve it rather than adopt a new driver default.
        if (frames <= 0) frames = stream->info().buffer_size;
        return stream;
    }, control, capture, pitch, playback, prefill, recorder, takes);
}

} // namespace jam2::audio
