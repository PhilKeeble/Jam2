#include "audio_device_recovery.hpp"
#include "duplex_processing.hpp"
#include "secondary_input.hpp"
#include "prepared_track_source.hpp"

#include <array>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace jam2::audio;
using namespace std::chrono_literals;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
struct Probe {
    long frames = 128;
    int blocking_ms = 0;
    std::atomic<bool> present{true}, reset{false};
    std::atomic<int> opens{0}, owners{0}, maximum_owners{0};
};
class Device final : public RecoverableDeviceStream {
public:
    Device(Probe& probe, StreamControl& control, MonoRingBuffer& capture,
        MonoRingBuffer& pitch, MonoRingBuffer& playback) : probe_(probe), control_(control) {
        const int owners = ++probe_.owners;
        probe_.maximum_owners.store(std::max(probe_.maximum_owners.load(), owners));
        state_.control = &control; state_.capture = &capture;
        state_.pitch = &pitch; state_.playback = &playback;
        device_processing::prepare_duplex_processing(state_, 128, 1, 48000);
        input_.fill(1000000);
        worker_ = std::thread([this] {
            auto next = std::chrono::steady_clock::now();
            while (!stop_) {
                in_callback_.fetch_add(1);
                if (probe_.present) {
                    ++physical_;
                    if (enabled_) {
                        const std::array<const std::int32_t*, 1> inputs{input_.data()};
                        device_processing::process_duplex_block(state_, inputs, static_cast<std::size_t>(probe_.frames), true, {});
                    }
                }
                in_callback_.fetch_sub(1);
                next += std::chrono::nanoseconds(probe_.frames * 1000000000LL / 48000);
                std::this_thread::sleep_until(next);
            }
        });
    }
    ~Device() override { stop_ = true; worker_.join(); --probe_.owners; }
    void suspendProcessing() noexcept override {
        enabled_ = false;
        while (in_callback_.load()) std::this_thread::yield();
    }
    void resumeProcessing() noexcept override {
        state_.engine_frame_counter = control_.engine_frame_counter.load();
        state_.callback_generation = control_.audio_callback_generation.load() & ~1ULL;
        enabled_ = true;
    }
    std::uint64_t hardwareCallbacks() const noexcept override { return physical_; }
    long closeDevice() noexcept override {
        suspendProcessing();
        if (probe_.blocking_ms) std::this_thread::sleep_for(std::chrono::milliseconds(probe_.blocking_ms));
        return -23;
    }
    long callbacks() const override { return state_.callbacks; }
    bool playback_prefilled() const override { return state_.playback_prefilled; }
    CallbackTimingStats callback_timing_stats() const override { return {}; }
    StreamInfo info() const override {
        StreamInfo value; value.sample_rate = 48000; value.buffer_size = probe_.frames;
        value.channels.input = {0}; value.channels.output = {0}; return value;
    }
    DeviceStreamStatus status() const noexcept override {
        DeviceStreamStatus value; value.failed = probe_.reset; value.error = value.failed ? -17 : 0; return value;
    }
private:
    Probe& probe_; StreamControl& control_;
    device_processing::DuplexProcessingState state_;
    std::array<std::int32_t, 128> input_{};
    std::atomic<bool> enabled_{false}, stop_{false};
    std::atomic<unsigned> in_callback_{0};
    std::atomic<std::uint64_t> physical_{0};
    std::thread worker_;
};
void exercise(bool outage, int absence_ms, bool small_blocks, bool slow_driver) {
    Probe probe;
    if (small_blocks) probe.frames = 32;
    if (slow_driver) probe.blocking_ms = 100;
    StreamControl control;
    MonoRingBuffer capture(32768, true), pitch(16384), playback(4096);
    SecondaryInputConfig secondary_config;
    secondary_config.backend = SecondaryInputBackend::Wasapi;
    secondary_config.device_id = "independent microphone";
    secondary_config.target_ms = 1; secondary_config.capacity_ms = 200;
    SecondaryInputBuffer microphone(secondary_config, 48000);
    control.secondary_input = &microphone;
    control.network_capture_requested_enabled = true;
    control.network_capture_generation_requested = 1;
    InputSourceRouter router(128, 2);
    require(router.configure(0, {InputSourceKind::Audio, 0, kNoInputChannel, 1000000, true}), "primary routing");
    require(router.configure(1, {InputSourceKind::Audio, 1, kNoInputChannel, 1000000, true}), "microphone routing");
    control.input_source_router = &router;
    PreparedTrackSource prepared(static_cast<std::size_t>(absence_ms + 2000) * 48);
    const int slot = prepared.claimLoadingSlot();
    require(slot >= 0, "prepared playback slot unavailable");
    const auto prepared_frames = static_cast<std::size_t>(absence_ms + 2000) * 48;
    std::fill_n(prepared.loadingData(slot), prepared_frames, std::int16_t{1000});
    require(prepared.publishReady(slot, prepared_frames, 48000), "prepared source not ready");
    PreparedTrackSource::Command swap; swap.type = PreparedTrackSource::CommandType::Swap;
    swap.slot = static_cast<std::uint32_t>(slot);
    require(prepared.enqueue(swap) && prepared.enqueue({PreparedTrackSource::CommandType::Play}), "prepared playback not scheduled");
    control.prepared_source = &prepared;
    DeviceRecoveryConfig config; config.callback_timeout_ms = 30;
    config.retry_min_ms = 20; config.retry_max_ms = 60;
    for (int invalid = 0; invalid < 3; ++invalid) {
        auto bad = config;
        if (invalid == 0) bad.callback_timeout_ms = 0;
        if (invalid == 1) bad.retry_max_ms = 1;
        if (invalid == 2) bad.callback_timeout_ms = 5001;
        bool rejected = false;
        try {
            auto unused = start_recovering_device_stream([&]() -> std::unique_ptr<RecoverableDeviceStream> {
                ++probe.opens; return {};
            }, control, capture, pitch, playback, 0, nullptr, nullptr, bad);
        } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected && probe.opens == 0, "invalid recovery settings reached device initialization");
    }
    std::array<std::int32_t, 128> voice{}, packet{}; voice.fill(3000000);
    const std::array<const std::int32_t*, 1> input{voice.data()};
    for (int block = 0; block < 8; ++block) microphone.push(input, 128);
    auto stream = start_recovering_device_stream([&]() -> std::unique_ptr<RecoverableDeviceStream> {
        ++probe.opens;
        if (!probe.present) {
            if (probe.blocking_ms) std::this_thread::sleep_for(std::chrono::milliseconds(probe.blocking_ms));
            throw std::runtime_error("USB device unavailable");
        }
        return std::make_unique<Device>(probe, control, capture, pitch, playback);
    }, control, capture, pitch, playback, 0, nullptr, nullptr, config);
    std::uint64_t previous = 0, packets = 0, silent_packets = 0;
    auto pump = [&](int milliseconds) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
        auto next = std::chrono::steady_clock::now();
        do {
            microphone.push(input, 128);
            std::uint64_t frame = 0;
            while (capture.pop_exact_timed(packet, frame)) {
                if (packets) {
                    require(frame >= previous + 128, "device handover replayed capture frames");
                    if (!outage || stream->status().recovery_events == 0)
                        require(frame == previous + 128, "healthy capture changed packet order or sample time");
                }
                previous = frame; ++packets;
                if (packet[0] == 0) ++silent_packets;
                if (!outage) require(std::all_of(packet.begin(), packet.end(), [](auto sample) { return sample == 2000000; }),
                    "healthy primary/microphone sample mixing changed");
            }
            next += 2666667ns; std::this_thread::sleep_until(next);
        } while (std::chrono::steady_clock::now() < end);
    };
    pump(120);
    require(control.engine_frame_counter >= 4096 && packets > 20, "healthy device did not process real audio");
    require(probe.opens == 1 && probe.maximum_owners == 1, "healthy device was reopened or ownership overlapped");
    if (outage) {
        probe.present = false;
        const auto before = control.engine_frame_counter.load();
        pump(absence_ms);
        std::cout << "outage before=" << before << " after=" << control.engine_frame_counter.load()
                  << " state=" << static_cast<int>(stream->status().recovery_state)
                  << " failed=" << stream->status().failed << " opens=" << probe.opens
                  << " software_frames=" << stream->status().software_clock_frames << '\n';
        require(control.engine_frame_counter > before + static_cast<std::uint64_t>(absence_ms) * 40,
            "unplugging the primary froze the musical clock and independent microphone");
        require(control.engine_frame_counter >= before + static_cast<std::uint64_t>(absence_ms) * 43,
            "watchdog delay shifted the running musical epoch backwards");
        const auto source_frame = prepared.sourceFrame(), engine_frame = control.engine_frame_counter.load();
        require(source_frame + 256 >= engine_frame && source_frame <= engine_frame + 256,
            "prepared playback fell behind the musical clock across device loss");
        require(probe.opens > 2, "missing device was not retried");
        require(!stream->status().failed, "temporary unplug failed the entire engine");
        require(stream->status().error == -23, "ASIO cleanup error was discarded");
        // Rejoining while USB is still absent must acknowledge a new capture
        // attachment through the same production software-clock processing.
        control.network_capture_requested_enabled = false; control.network_capture_generation_requested = 2;
        pump(20);
        require(control.network_capture_generation_applied == 2 && !control.network_capture_enabled,
            "outage blocked capture detach");
        packets = 0; previous = 0; silent_packets = 0;
        control.network_capture_requested_enabled = true; control.network_capture_generation_requested = 3;
        pump(20);
        require(control.network_capture_generation_applied == 3 && control.network_capture_enabled,
            "rejoining while USB was absent could not attach capture");
        probe.present = true; pump(180);
        require(probe.owners == 1 && probe.maximum_owners == 1, "reopen leaked or overlapped driver ownership");
        require(stream->status().recovery_state == DeviceRecoveryState::Running && stream->status().recovery_completions >= 1,
            "returned device did not complete callback clock handover");
        require(prepared.sourceFrame() + 256 >= control.engine_frame_counter.load(),
            "prepared playback lost phase when hardware returned");
        const int reopened = probe.opens; pump(100);
        require(probe.opens == reopened, "healthy returned device kept reopening");
        probe.reset = true; pump(40); probe.reset = false; pump(180);
        require(probe.opens > reopened, "explicit driver reset did not recover");
        probe.present = false; pump(80);
    }
    stream.reset();
    require(probe.owners == 0, "shutdown during outage retained device ownership");
    require(silent_packets < packets / 4, "secondary microphone stopped during primary outage");
    std::cout << "packets=" << packets << " opens=" << probe.opens << " maximum_owners=" << probe.maximum_owners << '\n';
}
}
int main(int argc, char** argv) {
    try { exercise(argc > 1, argc > 1 && std::string_view(argv[1]) == "--long-unplug" ? 31000 : 350,
        argc > 1 && std::string_view(argv[1]) == "--small-blocks",
        argc > 1 && std::string_view(argv[1]) == "--slow-driver"); return 0; }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
