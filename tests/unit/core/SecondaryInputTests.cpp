#include "secondary_input.hpp"
#include "duplex_processing.hpp"

#include <array>
#include <barrier>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace jam2::audio;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
SecondaryInputConfig configuration(int target = 1) {
    SecondaryInputConfig c; c.backend = SecondaryInputBackend::Wasapi; c.device_id = "test-input";
    c.target_ms = target; c.capacity_ms = target == 1 ? 4 : 200; return c;
}
void lifecycle() {
    auto c = configuration(); c.channels = {1, 3};
    SecondaryInputBuffer buffer(c, 48000);
    std::array<std::int32_t, 128> a{}, b{}; a.fill(1200000); b.fill(-2400000);
    const std::array<const std::int32_t*, 2> input{a.data(), b.data()};
    std::array<std::int32_t, 32> x{}, y{};
    const std::array<std::int32_t*, 2> output{x.data(), y.data()};
    buffer.pull(output, 32, 1000000);
    require(x[0] == 0 && buffer.status().underrun_frames == 32, "unready secondary must supply bounded silence");
    buffer.push(input, 128, 1000000); buffer.pull(output, 32, 1004000);
    require(x[0] == a[0] && y[0] == b[0] && buffer.status().source_age_us == 4000,
        "selected secondary channels and sample age must survive the independent queue");
    buffer.push(input, 128); buffer.push(input, 128);
    require(buffer.status().overrun_frames > 0 && buffer.status().queued_frames <= 192,
        "secondary backlog must be bounded and drops observable");
    buffer.pull(output, 32, 1005000);
    require(x[0] == 0, "overflow must retire stale backlog before secondary recovery");
    buffer.push(input, 128); buffer.pull(output, 32, 1006000);
    require(x[0] != 0, "secondary must recover after an overflow");
    buffer.push(input, 32, 0, true); buffer.pull(output, 32, 1007000);
    require(x[0] == 0 && buffer.status().discontinuities >= 2, "discontinuity must clear old secondary audio");
    buffer.push(input, 128); buffer.fail(-17); buffer.pull(output, 32, 1008000);
    require(x[0] == 0 && buffer.status().failed && buffer.status().error == -17,
        "failed secondary must be silent with a persistent diagnostic error");
    for (int invalid : {0, 1, 2, 3}) {
        auto bad = c;
        if (invalid == 0) bad.channels = {-1};
        if (invalid == 1) bad.channels = {0, 0};
        if (invalid == 2) bad.capacity_ms = 1;
        if (invalid == 3) bad.device_id.clear();
        bool rejected = false;
        try { SecondaryInputBuffer unused(bad, 48000); } catch (const std::invalid_argument&) { rejected = true; }
        require(rejected, "invalid secondary configuration must fail before opening a device");
    }
    const std::array<int, 2> primary{0, 3};
    require(input_channel_label(1, primary, {}) == "Input 4", "single device labels must be unchanged");
    require(input_channel_label(0, primary, c) == "Primary Device - Input 1" &&
        input_channel_label(2, primary, c) == "Secondary Device - Input 2",
        "multiple device labels must use configured channel numbers without inferring device purpose");
}
void primary_timeline() {
    auto c = configuration(); SecondaryInputBuffer secondary(c, 48000);
    StreamControl control; control.secondary_input = &secondary;
    control.network_capture_requested_enabled = true; control.network_capture_generation_requested = 1;
    control.local_monitor_enabled = true; control.local_monitor_level_ppm = 1000000;
    MonoRingBuffer captured(4096, true), pitch(4096), playback(4096);
    InputSourceRouter router(128, 2);
    require(router.configure(0, {InputSourceKind::Audio, 0, kNoInputChannel, 1000000, true}), "primary routing");
    require(router.configure(1, {InputSourceKind::Audio, 1, kNoInputChannel, 1000000, true}), "secondary routing");
    control.input_source_router = &router;
    router.set_recording_source(0);
    device_processing::DuplexProcessingState state;
    state.capture = &captured; state.pitch = &pitch; state.playback = &playback; state.control = &control;
    device_processing::prepare_duplex_processing(state, 128, 1, 48000);
    std::array<std::int32_t, 128> primary{}, voice{}; primary.fill(1000000); voice.fill(3000000);
    const std::array<const std::int32_t*, 1> input{primary.data()}, secondaryInput{voice.data()};
    std::array<std::int32_t, 64> packet{};
    for (int block = 0; block < 12; ++block) {
        if (block == 1) secondary.push(secondaryInput, 128);
        if (block == 7) secondary.fail(-25);
        const auto frames = block % 2 ? 47U : 17U;
        device_processing::process_duplex_block(state, input, frames, true, {});
        if (block == 1) require(state.playback_scratch[0] == 2000000, "monitor must contain both devices");
        std::array<std::int32_t, 128> recording{};
        require(router.copy_recording_source(frames, std::span(recording).first(frames)) && recording[0] == 1000000,
            "selected primary recording source must remain separate from secondary communication audio");
        if (block >= 7) require(state.playback_scratch[0] == 500000, "failed secondary must leave primary audio flowing");
        require(state.engine_frame_counter == static_cast<std::uint64_t>((block + 1) / 2 * 64 + (block % 2 ? 0 : 17)),
            "empty, delayed or failed secondary must never change primary frame progression");
        if (block % 2) {
            std::uint64_t frame = 999;
            require(captured.pop_exact_timed(packet, frame) == packet.size() && frame == static_cast<std::uint64_t>(block / 2 * 64),
                "mixed network packets must retain contiguous primary sample times");
        }
    }
    control.network_capture_requested_enabled = false; control.network_capture_generation_requested = 2;
    device_processing::process_duplex_block(state, input, 17, true, {});
    require(!control.network_capture_enabled && captured.available_read() == 0, "capture detach must retire mixed audio");
}
void independent_clocks() {
    constexpr std::array<double, 4> drift{-500, -100, 200, 650};
    constexpr std::array<std::size_t, 4> periods{128, 240, 480, 96};
    std::array<std::unique_ptr<SecondaryInputBuffer>, 4> buffers;
    for (auto& buffer : buffers) buffer = std::make_unique<SecondaryInputBuffer>(configuration(20), 48000);
    std::array<double, 4> pending{};
    std::array<std::uint64_t, 4> warmUnderruns{};
    std::array<std::int32_t, 480> input{}; input.fill(100000);
    std::array<std::int32_t, 64> output{};
    const std::array<const std::int32_t*, 1> source{input.data()};
    const std::array<std::int32_t*, 1> destination{output.data()};
    for (int tick = 0; tick < 225000; ++tick) {
        for (std::size_t i = 0; i < buffers.size(); ++i) {
            pending[i] += 64 * (1. + drift[i] / 1000000.);
            if (pending[i] >= periods[i]) { pending[i] -= periods[i]; buffers[i]->push(source, periods[i]); }
            buffers[i]->pull(destination, 64, 0);
            if (tick == 7500) warmUnderruns[i] = buffers[i]->status().underrun_frames;
        }
    }
    for (std::size_t i = 0; i < buffers.size(); ++i) {
        const auto s = buffers[i]->status();
        require(s.overrun_frames == 0 && s.underrun_frames == warmUnderruns[i] &&
            std::abs(s.correction_ppm - drift[i]) < 150, "four independent secondary clocks must remain bounded for five simulated minutes");
    }
}
void concurrent_handoff() {
    auto c = configuration(); c.channels = {0, 1};
    SecondaryInputBuffer buffer(c, 48000);
    std::barrier turn(2);
    std::thread producer([&] {
        std::array<std::int32_t, 64> a{}, b{};
        const std::array<const std::int32_t*, 2> input{a.data(), b.data()};
        for (int block = 0; block < 10000; ++block) {
            a.fill(100000 + block); b.fill(-200000 - block * 2);
            buffer.push(input, 64); turn.arrive_and_wait(); turn.arrive_and_wait();
        }
    });
    bool coherent = true;
    std::array<std::int32_t, 64> a{}, b{};
    const std::array<std::int32_t*, 2> output{a.data(), b.data()};
    for (int block = 0; block < 10000; ++block) {
        turn.arrive_and_wait(); buffer.pull(output, 64, 0);
        for (std::size_t i = 0; i < a.size(); ++i) coherent = coherent && std::abs(b[i] + 2 * a[i]) <= 2;
        turn.arrive_and_wait();
    }
    producer.join();
    require(coherent && buffer.status().callbacks == 10000 && buffer.status().overrun_frames == 0,
        "independent capture and callback threads must preserve coherent multichannel frames");
}
}
int main() {
    try { lifecycle(); primary_timeline(); independent_clocks(); concurrent_handoff(); }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
    std::cout << "Secondary input lifecycle, clocks, primary timeline and concurrent handoff passed\n";
}
