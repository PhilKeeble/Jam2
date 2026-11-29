#include "ReceivedTransportRecovery.hpp"
#include <exception>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <memory>
#include <optional>
#include <sstream>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <avrt.h>
#include <mmsystem.h>
#elif defined(__APPLE__)
#include <arpa/inet.h>
#include <netdb.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "audio_device.hpp"
#include "common.hpp"
#include "engine.hpp"
#include "metronome.hpp"
#include "network_session.hpp"
#include "pcm16_wav.hpp"
#include "peer_stream.hpp"
#include "protocol.hpp"
#include "session_authority.hpp"
#include "grid_assignment_delivery.hpp"
#include "stun.hpp"
#include "transport_timing.hpp"
#include "tuning_profile.hpp"
#include "udp_socket.hpp"
#include "CliRuntime.hpp"
#include "CliOptions.hpp"
#include "CliRecordingSupervisor.hpp"
#include "CliRuntimeSupport.hpp"
#include "CliStats.hpp"
#include "RuntimeContracts.hpp"

namespace {

using MetronomeMode = Jam2MetronomeMode;
using TestInputMode = Jam2TestInputMode;
using OsPriorityMode = Jam2OsPriorityMode;
using Options = Jam2RuntimeOptions;
using namespace jam2::cli;
using namespace jam2::cli::stats;



void apply_socket_options(jam2::UdpSocket& socket, const Options& options)
{
    if (options.socket_send_buffer) {
        socket.set_send_buffer_size(*options.socket_send_buffer);
    }
    if (options.socket_recv_buffer) {
        socket.set_recv_buffer_size(*options.socket_recv_buffer);
    }
}
















struct OutstandingPing {
    std::uint32_t sequence = 0;
    std::uint64_t send_time_us = 0;
    bool active = false;
};

struct RuntimeState {
    mutable std::mutex track_take_mutex;
    mutable std::mutex transport_mutex;
    std::atomic<bool> quit{false};
    std::atomic<bool> stats_enabled{false};
    std::atomic<bool> print_stats{false};
    std::atomic<bool> print_status{false};
    std::atomic<bool> metronome{false};
    // The local renderer preference survives temporary leader-audio mode,
    // whose effective on/off state is shared by the selected source.
    std::atomic<bool> local_click_enabled{false};
    std::atomic<int> bpm{120};
    std::atomic<int> metronome_beats_per_bar{4};
    std::atomic<int> metronome_division{1};
    std::atomic<int> metronome_beat_unit{4};
    std::atomic<int> metronome_tempo_pulse_units{1};
    std::atomic<int> metronome_step_count{4};
    std::atomic<std::uint64_t> metronome_play_mask_low{0x0fULL};
    std::atomic<std::uint64_t> metronome_play_mask_high{0};
    std::atomic<std::uint64_t> metronome_accent_mask_low{0x01ULL};
    std::atomic<std::uint64_t> metronome_accent_mask_high{0};
    std::atomic<int> metronome_level_ppm{1000000};
    std::atomic<int> metronome_sound{
        static_cast<int>(jam2::metronome::ClickSound::Classic)};
    std::atomic<int> remote_level_ppm{1000000};
    std::atomic<int> send_level_ppm{1000000};
    std::atomic<int> output_level_ppm{1000000};
    std::atomic<bool> local_monitor{false};
    std::atomic<int> local_monitor_level_ppm{250000};
    std::atomic<int> metronome_mode{0};
    std::atomic<bool> leader_audio_local_click{false};
    std::atomic<std::uint64_t> metronome_epoch_sample_time{0};
    std::atomic<bool> metronome_epoch_valid{false};
    std::atomic<std::int64_t> metronome_render_offset_frames{0};
    std::atomic<std::uint64_t> metronome_revision{0};
    // Changed only by local controls. Network-applied grid state deliberately
    // does not touch this counter, preventing authority update feedback loops.
    std::atomic<std::uint64_t> grid_request_sequence{0};
    std::atomic<bool> grid_request_reset_epoch{false};
    std::atomic<bool> leader_audio_source_request{false};
    std::atomic<std::uint64_t> transport_revision{0};
    std::atomic<std::uint64_t> transport_network_revision{0};
    std::atomic<std::uint64_t> transport_network_target_raw_frame{0};
    std::atomic<int> transport_network_action{0};
    std::atomic<std::uint64_t> transport_target_raw_frame{0};
    std::atomic<std::uint64_t> transport_target_musical_frame{0};
    std::atomic<std::uint64_t> transport_countdown_start_frame{0};
    std::atomic<int> transport_action{0};
    std::atomic<bool> transport_pending{false};
};

void request_grid_revision(
    RuntimeState& state,
    bool reset_epoch = false,
    bool claim_leader_audio_source = false) noexcept
{
    if (reset_epoch) {
        state.grid_request_reset_epoch.store(true, std::memory_order_relaxed);
    }
    if (claim_leader_audio_source) {
        state.leader_audio_source_request.store(true, std::memory_order_relaxed);
    }
    state.metronome_revision.fetch_add(1, std::memory_order_relaxed);
    state.grid_request_sequence.fetch_add(1, std::memory_order_release);
}

int ppm_from_gain(double value)
{
    return static_cast<int>(std::clamp(value, 0.0, 4.0) * 1000000.0);
}

int ratio_to_ppm(double ratio)
{
    return static_cast<int>(std::clamp(ratio, 0.5, 2.0) * 1000000.0);
}



double gain_from_ppm(int value)
{
    return static_cast<double>(std::clamp(value, 0, 4000000)) / 1000000.0;
}

int pcm24_peak_ppm(std::span<const std::int32_t> samples)
{
    std::int32_t peak = 0;
    for (std::int32_t sample : samples) {
        peak = std::max<std::int32_t>(peak, std::abs(sample));
    }
    const double normalized = static_cast<double>(peak) / 8388607.0;
    return static_cast<int>(std::clamp(normalized, 0.0, 1.0) * 1000000.0);
}

void update_peak(std::atomic<int>& peak, int candidate)
{
    int current = peak.load(std::memory_order_relaxed);
    while (candidate > current &&
           !peak.compare_exchange_weak(current, candidate, std::memory_order_relaxed, std::memory_order_relaxed)) {
    }
}

void apply_send_level(std::span<std::int32_t> frames, int level_ppm)
{
    if (level_ppm == 1000000) {
        return;
    }
    const double level = gain_from_ppm(level_ppm);
    for (std::int32_t& sample : frames) {
        const double scaled = static_cast<double>(sample) * level;
        sample = static_cast<std::int32_t>(std::clamp(scaled, -8388608.0, 8388607.0));
    }
}

jam2::metronome::PatternSnapshot metronome_pattern_from_runtime(const RuntimeState& runtime)
{
    return jam2::metronome::sanitize({
        runtime.bpm.load(std::memory_order_relaxed),
        runtime.metronome_beats_per_bar.load(std::memory_order_relaxed),
        runtime.metronome_division.load(std::memory_order_relaxed),
        runtime.metronome_step_count.load(std::memory_order_relaxed),
        runtime.metronome_play_mask_low.load(std::memory_order_relaxed),
        runtime.metronome_play_mask_high.load(std::memory_order_relaxed),
        runtime.metronome_accent_mask_low.load(std::memory_order_relaxed),
        runtime.metronome_accent_mask_high.load(std::memory_order_relaxed),
        runtime.metronome_beat_unit.load(std::memory_order_relaxed),
        runtime.metronome_tempo_pulse_units.load(std::memory_order_relaxed),
    });
}

bool same_metronome_pattern(
    const jam2::metronome::PatternSnapshot& left,
    const jam2::metronome::PatternSnapshot& right) noexcept
{
    return left.bpm == right.bpm &&
        left.beats_per_bar == right.beats_per_bar &&
        left.division == right.division &&
        left.step_count == right.step_count &&
        left.play_mask_low == right.play_mask_low &&
        left.play_mask_high == right.play_mask_high &&
        left.accent_mask_low == right.accent_mask_low &&
        left.accent_mask_high == right.accent_mask_high &&
        left.beat_unit == right.beat_unit &&
        left.tempo_pulse_units == right.tempo_pulse_units;
}

void store_metronome_pattern(RuntimeState& runtime, const jam2::metronome::PatternSnapshot& pattern)
{
    const jam2::metronome::PatternSnapshot sanitized = jam2::metronome::sanitize(pattern);
    runtime.bpm.store(sanitized.bpm, std::memory_order_relaxed);
    runtime.metronome_beats_per_bar.store(sanitized.beats_per_bar, std::memory_order_relaxed);
    runtime.metronome_division.store(sanitized.division, std::memory_order_relaxed);
    runtime.metronome_beat_unit.store(sanitized.beat_unit, std::memory_order_relaxed);
    runtime.metronome_tempo_pulse_units.store(
        sanitized.tempo_pulse_units, std::memory_order_relaxed);
    runtime.metronome_step_count.store(sanitized.step_count, std::memory_order_relaxed);
    runtime.metronome_play_mask_low.store(sanitized.play_mask_low, std::memory_order_relaxed);
    runtime.metronome_play_mask_high.store(sanitized.play_mask_high, std::memory_order_relaxed);
    runtime.metronome_accent_mask_low.store(sanitized.accent_mask_low, std::memory_order_relaxed);
    runtime.metronome_accent_mask_high.store(sanitized.accent_mask_high, std::memory_order_relaxed);
}

bool parse_u64(std::string_view token, std::uint64_t& value)
{
    if (token.empty()) {
        return false;
    }
    std::size_t consumed = 0;
    try {
        value = std::stoull(std::string(token), &consumed, 0);
    } catch (const std::exception&) {
        return false;
    }
    return consumed == token.size();
}

struct EngineControlMirror {
    bool initialized = false;
    jam2::EngineSnapshot snapshot;
};

void sync_engine_control(
    const RuntimeState& runtime,
    jam2::Engine* engine,
    EngineControlMirror& mirror,
    std::int64_t clockOffset)
{
    if (engine == nullptr) {
        return;
    }
    if (!mirror.initialized) {
        mirror.snapshot = engine->snapshot();
        mirror.initialized = true;
    }
    auto submit = [&](jam2::EngineCommand command) {
        return engine->submit(command);
    };
    const bool enabled = runtime.metronome.load(std::memory_order_relaxed);
    if (mirror.snapshot.metronome_enabled != enabled) {
        jam2::EngineCommand command; command.type = jam2::EngineCommandType::SetMetronomeEnabled; command.enabled = enabled;
        if (submit(command)) mirror.snapshot.metronome_enabled = enabled;
    }
    const auto pattern = metronome_pattern_from_runtime(runtime);
    const auto& previous = mirror.snapshot.metronome_pattern;
    if (pattern.bpm != previous.bpm || pattern.beats_per_bar != previous.beats_per_bar ||
        pattern.division != previous.division || pattern.play_mask_low != previous.play_mask_low ||
        pattern.play_mask_high != previous.play_mask_high || pattern.accent_mask_low != previous.accent_mask_low ||
        pattern.accent_mask_high != previous.accent_mask_high ||
        pattern.beat_unit != previous.beat_unit ||
        pattern.tempo_pulse_units != previous.tempo_pulse_units) {
        jam2::EngineCommand command; command.type = jam2::EngineCommandType::SetMetronomePattern; command.pattern = pattern;
        if (submit(command)) mirror.snapshot.metronome_pattern = pattern;
    }
    const auto sync_value = [&](jam2::EngineCommandType type, int value, int& cached) {
        if (value == cached) return;
        jam2::EngineCommand command; command.type = type; command.value = value;
        if (submit(command)) cached = value;
    };
    sync_value(jam2::EngineCommandType::SetMetronomeLevel, runtime.metronome_level_ppm.load(std::memory_order_relaxed), mirror.snapshot.metronome_level_ppm);
    const auto metronome_sound = jam2::metronome::sanitize_click_sound(
        runtime.metronome_sound.load(std::memory_order_relaxed));
    if (mirror.snapshot.metronome_sound != metronome_sound) {
        jam2::EngineCommand command;
        command.type = jam2::EngineCommandType::SetMetronomeSound;
        command.value = static_cast<int>(metronome_sound);
        if (submit(command)) {
            mirror.snapshot.metronome_sound = metronome_sound;
        }
    }
    sync_value(jam2::EngineCommandType::SetRemoteLevel, runtime.remote_level_ppm.load(std::memory_order_relaxed), mirror.snapshot.remote_level_ppm);
    sync_value(jam2::EngineCommandType::SetSendLevel, runtime.send_level_ppm.load(std::memory_order_relaxed), mirror.snapshot.send_level_ppm);
    sync_value(jam2::EngineCommandType::SetOutputLevel, runtime.output_level_ppm.load(std::memory_order_relaxed), mirror.snapshot.output_level_ppm);

    sync_value(jam2::EngineCommandType::SetLocalMonitorLevel, runtime.local_monitor_level_ppm.load(std::memory_order_relaxed), mirror.snapshot.local_monitor_level_ppm);
    const bool monitor = runtime.local_monitor.load(std::memory_order_relaxed);
    if (mirror.snapshot.local_monitor_enabled != monitor) {
        jam2::EngineCommand command; command.type = jam2::EngineCommandType::SetLocalMonitorEnabled; command.enabled = monitor;
        if (submit(command)) mirror.snapshot.local_monitor_enabled = monitor;
    }
    const int mode = runtime.metronome_mode.load(std::memory_order_relaxed);
    if (static_cast<int>(mirror.snapshot.metronome_mode) != mode) {
        jam2::EngineCommand command; command.type = jam2::EngineCommandType::SetMetronomeMode; command.value = mode;
        if (submit(command)) mirror.snapshot.metronome_mode = static_cast<jam2::EngineMetronomeMode>(mode);
    }
    const bool leader_audio_local_click =
        runtime.leader_audio_local_click.load(std::memory_order_relaxed);
    if (mirror.snapshot.leader_audio_local_click != leader_audio_local_click) {
        jam2::EngineCommand command;
        command.type = jam2::EngineCommandType::SetLeaderAudioLocalClick;
        command.enabled = leader_audio_local_click;
        if (submit(command)) {
            mirror.snapshot.leader_audio_local_click = leader_audio_local_click;
        }
    }
    const std::uint64_t epoch = runtime.metronome_epoch_sample_time.load(std::memory_order_relaxed);
    const bool epoch_valid = runtime.metronome_epoch_valid.load(std::memory_order_relaxed);
    if (mirror.snapshot.metronome_epoch_frame != epoch || mirror.snapshot.metronome_epoch_valid != epoch_valid ||
        mirror.snapshot.metronome_clock_offset_frames != clockOffset) {
        jam2::EngineCommand command; command.type = jam2::EngineCommandType::SetMetronomeEpoch; command.frame = epoch; command.enabled = epoch_valid; command.signed_value = clockOffset;
        if (submit(command)) { mirror.snapshot.metronome_epoch_frame = epoch; mirror.snapshot.metronome_epoch_valid = epoch_valid; mirror.snapshot.metronome_clock_offset_frames = clockOffset; }
    }
    const std::int64_t offset = runtime.metronome_render_offset_frames.load(std::memory_order_relaxed);
    if (mirror.snapshot.metronome_render_offset_frames != offset) {
        jam2::EngineCommand command; command.type = jam2::EngineCommandType::SetMetronomeRenderOffset; command.signed_value = offset;
        if (submit(command)) mirror.snapshot.metronome_render_offset_frames = offset;
    }
}



std::uint64_t current_engine_frame(const jam2::Engine* engine)
{
    return engine != nullptr ? engine->currentFrame() : 0ULL;
}

void hold_shared_grid_at_start(
    RuntimeState& state,
    jam2::Engine* engine)
{
    if (state.metronome_mode.load(std::memory_order_relaxed) !=
        metronome_mode_id(MetronomeMode::SharedGrid)) {
        return;
    }
    state.metronome_epoch_sample_time.store(
        current_engine_frame(engine), std::memory_order_relaxed);
    state.metronome_epoch_valid.store(true, std::memory_order_relaxed);
    state.metronome_render_offset_frames.store(0, std::memory_order_relaxed);
    if (engine != nullptr) {
        jam2::EngineCommand epoch; epoch.type = jam2::EngineCommandType::SetMetronomeEpoch;
        epoch.frame = current_engine_frame(engine); epoch.enabled = true;
        jam2::EngineCommand offset; offset.type = jam2::EngineCommandType::SetMetronomeRenderOffset; offset.signed_value = 0;
        (void)engine->submit(epoch);
        (void)engine->submit(offset);
    }
}

using QuantizedSchedule = jam2::QuantizedTransportSchedule;

std::uint64_t publish_transport_schedule(
    RuntimeState& state,
    jam2::EngineTransportAction action,
    const QuantizedSchedule& schedule,
    bool share_with_peer)
{
    std::lock_guard<std::mutex> lock(state.transport_mutex);
    const std::uint64_t revision = state.transport_revision.load(std::memory_order_relaxed) + 1ULL;
    state.transport_target_raw_frame.store(schedule.target_raw_frame, std::memory_order_relaxed);
    state.transport_target_musical_frame.store(schedule.target_musical_frame, std::memory_order_relaxed);
    state.transport_countdown_start_frame.store(schedule.countdown_start_raw_frame, std::memory_order_relaxed);
    state.transport_action.store(static_cast<int>(action), std::memory_order_relaxed);
    state.transport_pending.store(true, std::memory_order_release);
    if (share_with_peer) {
        state.transport_network_target_raw_frame.store(schedule.target_raw_frame, std::memory_order_relaxed);
        state.transport_network_action.store(static_cast<int>(action), std::memory_order_relaxed);
        state.transport_network_revision.store(revision, std::memory_order_release);
    }
    state.transport_revision.store(revision, std::memory_order_release);
    return revision;
}

void commit_due_transport(RuntimeState& state, const jam2::Engine* engine)
{
    if (!state.transport_pending.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lock(state.transport_mutex);
    if (!state.transport_pending.load(std::memory_order_acquire) ||
        current_engine_frame(engine) < state.transport_target_raw_frame.load(std::memory_order_relaxed)) {
        return;
    }
    state.transport_pending.store(false, std::memory_order_release);
    const int action = state.transport_action.load(std::memory_order_relaxed);
    // Track and recording transport establish their own source-relative 1.1.
    // They never replace the continuously advancing session grid epoch.
}

bool parse_frame_or_now(std::string_view text, const jam2::Engine* engine, std::uint64_t& out)
{
    if (text == "now" || text.empty()) {
        out = current_engine_frame(engine);
        return true;
    }
    return parse_u64(text, out);
}

void write_u64_le(std::span<std::uint8_t> payload, std::size_t offset, std::uint64_t value)
{
    for (int i = 0; i < 8; ++i) {
        payload[offset + static_cast<std::size_t>(i)] = static_cast<std::uint8_t>((value >> (i * 8)) & 0xffU);
    }
}

std::uint64_t read_u64_le(std::span<const std::uint8_t> payload, std::size_t offset)
{
    std::uint64_t value = 0;
    for (int i = 7; i >= 0; --i) {
        value = (value << 8) | payload[offset + static_cast<std::size_t>(i)];
    }
    return value;
}

enum class GridMessageKind : std::uint8_t {
    PeerPhase = 0,
    Proposal = 1,
    Assignment = 2,
    AuthorityState = 3,
};

constexpr std::uint8_t kGridMessageMarker = 0x80;

std::array<std::uint8_t, jam2::protocol::kMetronomeStatePayloadSize> encode_metronome_payload(
    int bpm,
    std::uint64_t revision_or_request,
    std::uint64_t epoch_sample_time,
    jam2::metronome::PatternSnapshot pattern,
    GridMessageKind kind,
    std::uint8_t mode,
    jam2::GridRunState run_state,
    bool reset_epoch = false)
{
    pattern = jam2::metronome::sanitize(pattern);
    std::array<std::uint8_t, jam2::protocol::kMetronomeStatePayloadSize> payload{};
    payload[0] = static_cast<std::uint8_t>(bpm & 0xff);
    payload[1] = static_cast<std::uint8_t>((bpm >> 8) & 0xff);
    payload[2] = static_cast<std::uint8_t>((bpm >> 16) & 0xff);
    payload[3] = static_cast<std::uint8_t>((bpm >> 24) & 0xff);
    write_u64_le(std::span<std::uint8_t>(payload), 4, revision_or_request);
    write_u64_le(std::span<std::uint8_t>(payload), 12, epoch_sample_time);
    payload[20] = static_cast<std::uint8_t>(
        kGridMessageMarker |
        (static_cast<std::uint8_t>(kind) & 0x03U) |
        ((mode & 0x03U) << 2U) |
        (run_state == jam2::GridRunState::Running ? 0x10U : 0x00U) |
        (reset_epoch ? 0x20U : 0x00U) |
        (pattern.tempo_pulse_units == 3 ? 0x40U : 0x00U));
    payload[21] = static_cast<std::uint8_t>(pattern.beats_per_bar);
    payload[22] = static_cast<std::uint8_t>(pattern.division);
    // step_count is derived from beats and division. Reuse its former byte for
    // the written beat unit while retaining the fixed-size grid payload.
    payload[23] = static_cast<std::uint8_t>(pattern.beat_unit);
    write_u64_le(std::span<std::uint8_t>(payload), 24, pattern.play_mask_low);
    write_u64_le(std::span<std::uint8_t>(payload), 32, pattern.play_mask_high);
    write_u64_le(std::span<std::uint8_t>(payload), 40, pattern.accent_mask_low);
    write_u64_le(std::span<std::uint8_t>(payload), 48, pattern.accent_mask_high);
    return payload;
}

struct MetronomePayload {
    int bpm = 120;
    std::uint64_t revision_or_request = 0;
    std::uint64_t epoch_sample_time = 0;
    jam2::metronome::PatternSnapshot pattern;
    GridMessageKind kind = GridMessageKind::Proposal;
    std::uint8_t mode = 0;
    jam2::GridRunState run_state = jam2::GridRunState::Stopped;
    bool reset_epoch = false;
};

MetronomePayload decode_metronome_payload(std::span<const std::uint8_t> payload)
{
    if (payload.size() != jam2::protocol::kMetronomeStatePayloadSize) {
        throw std::runtime_error("metronome payload size mismatch");
    }
    const int bpm = static_cast<int>(payload[0]) |
        (static_cast<int>(payload[1]) << 8) |
        (static_cast<int>(payload[2]) << 16) |
        (static_cast<int>(payload[3]) << 24);
    const std::uint64_t revision_or_request = read_u64_le(payload, 4);
    MetronomePayload decoded;
    decoded.bpm = bpm;
    decoded.revision_or_request = revision_or_request;
    decoded.epoch_sample_time = read_u64_le(payload, 12);
    const std::uint8_t control = payload[20];
    decoded.pattern = jam2::metronome::sanitize({
        std::abs(bpm),
        static_cast<int>(payload[21]),
        static_cast<int>(payload[22]),
        0,
        read_u64_le(payload, 24),
        read_u64_le(payload, 32),
        read_u64_le(payload, 40),
        read_u64_le(payload, 48),
        static_cast<int>(payload[23]),
        (control & 0x40U) != 0 ? 3 : 1,
    });
    if ((control & kGridMessageMarker) == 0) {
        throw std::runtime_error("grid authority message marker is missing");
    }
    decoded.kind = static_cast<GridMessageKind>(control & 0x03U);
    decoded.mode = static_cast<std::uint8_t>((control >> 2U) & 0x03U);
    decoded.run_state = (control & 0x10U) != 0
        ? jam2::GridRunState::Running
        : jam2::GridRunState::Stopped;
    decoded.reset_epoch = (control & 0x20U) != 0;
    const auto kind = static_cast<std::uint8_t>(decoded.kind);
    if (kind > static_cast<std::uint8_t>(GridMessageKind::AuthorityState) ||
        decoded.mode > 2) {
        throw std::runtime_error("invalid grid authority message");
    }
    return decoded;
}

using TransportPayload = jam2::cli::TransportIntent;

std::array<std::uint8_t, jam2::protocol::kTransportStatePayloadSize> encode_transport_payload(
    const TransportPayload& value)
{
    std::array<std::uint8_t, jam2::protocol::kTransportStatePayloadSize> payload{};
    payload[0] = 2;
    payload[1] = static_cast<std::uint8_t>(value.action);
    const std::uint64_t identity =
        (static_cast<std::uint64_t>(value.grid_revision) << 32U) |
        static_cast<std::uint64_t>(value.event_counter);
    write_u64_le(std::span<std::uint8_t>(payload), 4, identity);
    write_u64_le(std::span<std::uint8_t>(payload), 12, value.target_sender_frame);
    write_u64_le(
        std::span<std::uint8_t>(payload), 20, value.countdown_start_sender_frame);
    return payload;
}

TransportPayload decode_transport_payload(std::span<const std::uint8_t> payload)
{
    if (payload.size() != jam2::protocol::kTransportStatePayloadSize ||
        payload[0] != 2) {
        throw std::runtime_error("transport payload size or version mismatch");
    }
    const std::uint64_t identity = read_u64_le(payload, 4);
    const auto action = static_cast<jam2::EngineTransportAction>(payload[1]);
    if (action != jam2::EngineTransportAction::TrackRestart &&
        action != jam2::EngineTransportAction::TrackStop &&
        action != jam2::EngineTransportAction::TrackPlay &&
        action != jam2::EngineTransportAction::RecordStart &&
        action != jam2::EngineTransportAction::RecordStop) {
        throw std::runtime_error("transport action is invalid");
    }
    return {
        action,
        static_cast<std::uint32_t>(identity & 0xffffffffULL),
        static_cast<std::uint32_t>(identity >> 32U),
        read_u64_le(payload, 12),
        read_u64_le(payload, 20),
    };
}

void observe_timing(
    std::uint64_t value,
    std::uint64_t& min_value,
    std::uint64_t& sum_value,
    std::uint64_t& max_value)
{
    if (min_value == 0 || value < min_value) {
        min_value = value;
    }
    if (value > max_value) {
        max_value = value;
    }
    sum_value += value;
}



std::int64_t ms_to_signed_frames(double ms, double sample_rate)
{
    return sample_rate > 0.0 ? static_cast<std::int64_t>(std::llround(ms * sample_rate / 1000.0)) : 0;
}



#if defined(_WIN32)
std::string win_priority_class_text(DWORD value)
{

    switch (value) {
    case IDLE_PRIORITY_CLASS: return "idle";
    case BELOW_NORMAL_PRIORITY_CLASS: return "below-normal";
    case NORMAL_PRIORITY_CLASS: return "normal";
    case ABOVE_NORMAL_PRIORITY_CLASS: return "above-normal";
    case HIGH_PRIORITY_CLASS: return "high";
    case REALTIME_PRIORITY_CLASS: return "realtime";
    default: return "unknown-" + std::to_string(value);
    }
}

std::string win_thread_priority_text(int value)
{
    switch (value) {
    case THREAD_PRIORITY_IDLE: return "idle";
    case THREAD_PRIORITY_LOWEST: return "lowest";
    case THREAD_PRIORITY_BELOW_NORMAL: return "below-normal";
    case THREAD_PRIORITY_NORMAL: return "normal";
    case THREAD_PRIORITY_ABOVE_NORMAL: return "above-normal";
    case THREAD_PRIORITY_HIGHEST: return "highest";
    case THREAD_PRIORITY_TIME_CRITICAL: return "time-critical";
    case THREAD_PRIORITY_ERROR_RETURN: return "error";
    default: return std::to_string(value);
    }
}

DWORD win_process_priority_class(WindowsProcessPriorityRequest)
{
    return HIGH_PRIORITY_CLASS;
}

int win_thread_priority(WindowsThreadPriorityRequest)
{
    return THREAD_PRIORITY_HIGHEST;
}

AVRT_PRIORITY win_mmcss_priority(WindowsMmcssPriorityRequest)
{
    return AVRT_PRIORITY_HIGH;
}
#endif

#if defined(__APPLE__)
std::string mac_qos_text(qos_class_t value)
{
    switch (value) {
    case QOS_CLASS_USER_INTERACTIVE: return "user-interactive";
    case QOS_CLASS_USER_INITIATED: return "user-initiated";
    case QOS_CLASS_DEFAULT: return "default";
    case QOS_CLASS_UTILITY: return "utility";
    case QOS_CLASS_BACKGROUND: return "background";
    case QOS_CLASS_UNSPECIFIED: return "unspecified";
    default: return std::to_string(static_cast<int>(value));
    }
}

#endif

class OsPriorityScope {
public:
    explicit OsPriorityScope(const Options& options)
    {
        status_.requested = options.os_priority;
        status_.platform = platform_name();
        status_.cpu_count = std::thread::hardware_concurrency();
        apply(options);
    }

    ~OsPriorityScope()
    {
#if defined(_WIN32)
        if (mmcss_handle_ != nullptr) {
            (void)AvRevertMmThreadCharacteristics(mmcss_handle_);
        }
        if (original_thread_priority_ != THREAD_PRIORITY_ERROR_RETURN) {
            (void)SetThreadPriority(GetCurrentThread(), original_thread_priority_);
        }
        if (process_priority_changed_ && original_process_priority_ != 0) {
            (void)SetPriorityClass(GetCurrentProcess(), original_process_priority_);
        }
        if (timer_resolution_active_) {
            (void)timeEndPeriod(1);
        }
#endif
    }

    OsPriorityScope(const OsPriorityScope&) = delete;
    OsPriorityScope& operator=(const OsPriorityScope&) = delete;

    const OsSchedulingStatus& status() const { return status_; }

private:
    void apply(const Options& options)
    {
#if defined(_WIN32)
        apply_windows(options);
#elif defined(__APPLE__)
        apply_macos(options);
#else
        (void)options;
        status_.process_priority = "unsupported";
        status_.thread_priority = "unsupported";
#endif
    }

#if defined(_WIN32)
    void apply_windows(const Options& options)
    {
        original_process_priority_ = GetPriorityClass(GetCurrentProcess());
        status_.process_priority = win_priority_class_text(original_process_priority_);
        original_thread_priority_ = GetThreadPriority(GetCurrentThread());
        status_.thread_priority = win_thread_priority_text(original_thread_priority_);
        status_.mmcss_requested = "off";
        status_.mmcss_active = "off";
        status_.mmcss_priority_requested = "off";
        status_.mmcss_priority_active = "off";
        status_.timer_resolution_requested = "off";
        status_.timer_resolution_active = "off";
        if (options.os_priority == OsPriorityMode::Off) {
            return;
        }

        const WindowsSchedulingRequest request =
            windows_scheduling_request(options.os_priority);
        const DWORD priority_class = win_process_priority_class(request.process);
        if (!SetPriorityClass(GetCurrentProcess(), priority_class)) {
            status_.process_priority_error = os_error_text(GetLastError());
        } else {
            process_priority_changed_ = true;
            const DWORD active_priority_class = GetPriorityClass(GetCurrentProcess());
            status_.process_priority = win_priority_class_text(active_priority_class);
            if (active_priority_class != priority_class) {
                status_.process_priority_error =
                    "requested-" + win_priority_class_text(priority_class) +
                    "-active-" + win_priority_class_text(active_priority_class);
            }
        }

        const int thread_priority = win_thread_priority(request.thread);
        if (!SetThreadPriority(GetCurrentThread(), thread_priority)) {
            status_.thread_priority = "request-failed:" + os_error_text(GetLastError());
        } else {
            status_.thread_priority = win_thread_priority_text(GetThreadPriority(GetCurrentThread()));
        }

        status_.timer_resolution_requested = "1ms";
        const MMRESULT timer_result = timeBeginPeriod(1);
        if (timer_result == TIMERR_NOERROR) {
            timer_resolution_active_ = true;
            status_.timer_resolution_active = "1ms";
        } else {
            status_.timer_resolution_active = "off";
            status_.timer_resolution_error = os_error_text(timer_result);
        }

        status_.mmcss_requested = "Pro Audio";
        status_.mmcss_priority_requested =
            std::string(windows_mmcss_priority_text(request.mmcss));
        DWORD task_index = 0;
        mmcss_handle_ = AvSetMmThreadCharacteristicsA("Pro Audio", &task_index);
        if (mmcss_handle_ == nullptr) {
            const DWORD pro_audio_error = GetLastError();
            task_index = 0;
            mmcss_handle_ = AvSetMmThreadCharacteristicsA("Audio", &task_index);
            if (mmcss_handle_ != nullptr) {
                status_.mmcss_active = "on";
                status_.mmcss_profile = "Audio";
                status_.mmcss_error = "Pro Audio failed: " + os_error_text(pro_audio_error);
            } else {
                status_.mmcss_active = "off";
                status_.mmcss_error = "Pro Audio failed: " + os_error_text(pro_audio_error) +
                    "; Audio failed: " + os_error_text(GetLastError());
            }
        } else {
            status_.mmcss_active = "on";
            status_.mmcss_profile = "Pro Audio";
        }
        if (mmcss_handle_ != nullptr) {
            if (AvSetMmThreadPriority(mmcss_handle_, win_mmcss_priority(request.mmcss))) {
                status_.mmcss_priority_active = status_.mmcss_priority_requested;
            } else {
                status_.mmcss_priority_active = "off";
                status_.mmcss_priority_error = os_error_text(GetLastError());
            }
        }
    }
#endif

#if defined(__APPLE__)
    void apply_macos(const Options& options)
    {
        status_.process_priority = "unchanged";
        status_.qos_requested = "off";
        status_.qos_active = "off";
        qos_class_t active_qos = QOS_CLASS_UNSPECIFIED;
        int relative_priority = 0;
        if (pthread_get_qos_class_np(pthread_self(), &active_qos, &relative_priority) != 0) {
            active_qos = QOS_CLASS_UNSPECIFIED;
        }
        status_.thread_priority = mac_qos_text(active_qos);
        if (options.os_priority == OsPriorityMode::Off) {
            return;
        }
        status_.qos_requested = "user-interactive";
        const int result = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        if (result != 0) {
            status_.qos_error = "error " + std::to_string(result);
        }
        if (pthread_get_qos_class_np(pthread_self(), &active_qos, &relative_priority) != 0) {
            active_qos = QOS_CLASS_UNSPECIFIED;
        }
        status_.qos_active = mac_qos_text(active_qos);
        status_.thread_priority = status_.qos_active;
    }
#endif

    OsSchedulingStatus status_;
#if defined(_WIN32)
    HANDLE mmcss_handle_ = nullptr;
    bool timer_resolution_active_ = false;
    DWORD original_process_priority_ = 0;
    bool process_priority_changed_ = false;
    int original_thread_priority_ = THREAD_PRIORITY_ERROR_RETURN;
#endif
};





void mix_leader_click_into_packet(
    std::span<std::int32_t> samples,
    std::uint64_t packet_sample_time,
    int sample_rate,
    double level,
    std::uint64_t epoch_sample_time,
    jam2::metronome::PatternSnapshot pattern,
    jam2::metronome::ClickSound sound)
{
    if (sample_rate <= 0 || samples.empty()) return;
    pattern = jam2::metronome::sanitize(pattern);
    const std::uint64_t step_interval = jam2::metronome::step_interval_samples(
        static_cast<double>(sample_rate), pattern.bpm, pattern.division,
        pattern.tempo_pulse_units);
    for (std::size_t i = 0; i < samples.size(); ++i) {
        const std::uint64_t absolute_sample = packet_sample_time + static_cast<std::uint64_t>(i);
        if (absolute_sample < epoch_sample_time) continue;
        const std::uint64_t grid_sample = absolute_sample - epoch_sample_time;
        samples[i] = jam2::metronome::mix_pcm24(
            samples[i],
            jam2::metronome::render_sample(
                pattern,
                grid_sample,
                step_interval,
                static_cast<double>(sample_rate),
                level,
                jam2::metronome::ClickVoice::Normal,
                sound));
    }
}

jam2::PeerStreamConfig make_peer_stream_config(const Options& options, bool collect_diagnostics)
{
    jam2::PeerStreamConfig config;
    config.sample_rate = options.sample_rate;
    config.frames_per_packet = options.frame_size;
    config.audio_format = options.network_audio_format;
    config.sample_time_playout = options.sample_time_playout;
    config.playout_delay_frames = options.playout_delay_frames;
    config.playback_max_frames = options.playback_max_frames;
    config.playback_queue_capacity_frames = options.playback_ring_frames;
    config.jitter_buffer_frames = options.jitter_buffer_frames;
    config.jitter_buffer_max_frames = options.jitter_buffer_max_frames;
    config.adaptive_playback_cushion = options.adaptive_playback_cushion;
    config.adaptive_playback_target_frames = options.adaptive_playback_target_frames;
    config.adaptive_playback_min_frames = options.adaptive_playback_min_frames;
    config.adaptive_playback_max_frames = options.adaptive_playback_max_frames;
    config.adaptive_playback_release_ppm = options.adaptive_playback_release_ppm;
    config.drift_correction = options.drift_correction;
    config.drift_smoothing = options.drift_smoothing;
    config.drift_deadband_ppm = options.drift_deadband_ppm;
    config.drift_max_correction_ppm = options.drift_max_correction_ppm;
    config.stats_warmup_us = static_cast<std::uint64_t>(options.stats_warmup_ms) * 1000ULL;
    config.collect_diagnostics = collect_diagnostics;
    return config;
}

jam2::NetworkSessionContract make_network_session_contract(const Options& options)
{
    return {
        jam2::protocol::kProtocolVersion,
        options.network_audio_format,
        options.sample_rate,
        options.frame_size,
    };
}

template <typename T>
struct EngineObserver {
    T* value = nullptr;

    T* get() const noexcept { return value; }
    T* operator->() const noexcept { return value; }
    explicit operator bool() const noexcept { return value != nullptr; }
    bool operator==(std::nullptr_t) const noexcept { return value == nullptr; }
    bool operator!=(std::nullptr_t) const noexcept { return value != nullptr; }
};

struct OptionalAudioStream {
    std::unique_ptr<jam2::Engine> owned_engine;
    EngineObserver<jam2::Engine> engine;
    jam2::NetworkCaptureAttachment network_capture;
    bool persistent_engine = false;
};

bool engine_restart_required(
    const jam2::EngineConfig& active,
    const jam2::EngineConfig& requested) noexcept
{
    return active.backend != requested.backend ||
        active.audio_device_id != requested.audio_device_id ||
        active.wasapi != requested.wasapi ||
        active.coreaudio != requested.coreaudio ||
        active.secondary_input != requested.secondary_input ||
        active.sample_rate != requested.sample_rate ||
        active.audio_buffer_frames != requested.audio_buffer_frames ||
        active.headless_clock_drift_ppm != requested.headless_clock_drift_ppm ||
        active.input_channels != requested.input_channels ||
        active.channels.input != requested.channels.input ||
        active.channels.output != requested.channels.output ||
        active.capture_ring_frames != requested.capture_ring_frames ||
        active.playback_ring_frames != requested.playback_ring_frames ||
        active.playback_prefill_frames != requested.playback_prefill_frames ||
        active.playback_ratio_ramp_ms != requested.playback_ratio_ramp_ms ||
        active.diagnostics_enabled != requested.diagnostics_enabled ||
        active.test_input != requested.test_input ||
        active.prepared_track_max_frames != requested.prepared_track_max_frames;
}

jam2::EngineConfig make_engine_config_impl(const Options& options, bool leader_audio_local_click)
{
    const bool diagnostics_enabled = options.stats_enabled;
    jam2::EngineConfig config;
    config.backend = options.headless_audio
        ? jam2::EngineAudioBackend::Headless
        : jam2::EngineAudioBackend::Device;
    config.audio_device_id = options.audio_device_id.value_or(-1);
    config.wasapi = options.wasapi;
    config.coreaudio = options.coreaudio;
    config.secondary_input = options.secondary_input;
    config.sample_rate = options.sample_rate;
    config.audio_buffer_frames = options.headless_audio && options.audio_buffer_size <= 0
        ? static_cast<long>(options.frame_size)
        : options.audio_buffer_size;
    config.headless_clock_drift_ppm = options.headless_clock_drift_ppm;
    config.input_channels = options.input_channels;
    config.channels = options.channel_selection;
    config.capture_ring_frames = options.capture_ring_frames;
    config.playback_ring_frames = options.playback_ring_frames;
    config.playback_prefill_frames = options.playback_prefill_frames;
    config.playback_ratio_ramp_ms = options.adaptive_playback_ratio_ramp_ms;
    config.diagnostics_enabled = diagnostics_enabled;
    config.metronome_enabled = options.metronome;
    config.metronome_transport_gated = options.metronome_transport_gated;
    config.metronome_pattern = jam2::metronome::sanitize({options.bpm, 4, 1, 4, 0x0fULL, 0, 0x01ULL, 0});
    config.metronome_level_ppm = ppm_from_gain(options.metronome_level);
    config.metronome_sound = options.metronome_sound;
    config.remote_level_ppm = ppm_from_gain(options.remote_level);
    config.send_level_ppm = ppm_from_gain(options.send_level);
    config.output_level_ppm = ppm_from_gain(options.output_level);
    config.local_monitor_enabled = options.local_monitor;
    config.local_monitor_level_ppm = ppm_from_gain(options.local_monitor_level);
    config.metronome_mode = static_cast<jam2::EngineMetronomeMode>(metronome_mode_id(options.metronome_mode));
    config.leader_audio_local_click = leader_audio_local_click;
    config.test_input = static_cast<jam2::EngineTestInput>(test_input_mode_id(options.test_input));
    config.test_input_level_ppm = 125000;
    config.prepared_track_max_frames =
        static_cast<std::size_t>(std::max(1, options.sample_rate)) * 60U * 5U;
    return config;
}

OptionalAudioStream start_optional_audio(
    const Options& options,
    bool leader_audio_local_click,
    Jam2RuntimeHost* runtime_host = nullptr)
{
    OptionalAudioStream audio;
    if (!options.audio_device_id && !options.headless_audio) {
        return audio;
    }
    const jam2::EngineConfig config = make_engine_config_impl(options, leader_audio_local_click);

    if (runtime_host != nullptr && runtime_host->engine != nullptr) {
        const jam2::EngineConfig* active = runtime_host->engine->config();
        if (active == nullptr || engine_restart_required(*active, config)) {
            throw std::runtime_error("native runtime engine configuration does not match the active engine");
        }
        audio.engine.value = runtime_host->engine;
        audio.persistent_engine = true;
    } else {
        audio.owned_engine = std::make_unique<jam2::Engine>();
        audio.owned_engine->start(config);
        audio.engine.value = audio.owned_engine.get();
    }
    return audio;

}

void attach_network_capture(
    OptionalAudioStream& audio,
    jam2::RealtimeWakeSignal* wake_signal = nullptr,
    std::size_t wake_frames = 0)
{
    if (!audio.engine) {
        return;
    }
    audio.network_capture = audio.engine->attachNetworkCapture(wake_signal, wake_frames);

    if (audio.network_capture.generation == 0) {
        throw std::runtime_error("failed to attach the local engine capture tap");

    }
    const std::uint64_t deadline = jam2::monotonic_us() + 5000000ULL;
    while (!audio.engine->networkCaptureReady(audio.network_capture)) {
        if (jam2::monotonic_us() >= deadline) {
            audio.engine->detachNetworkCapture(audio.network_capture);
            audio.network_capture = {};
            throw std::runtime_error("audio callback did not acknowledge the network capture epoch within 5 seconds");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void detach_network_capture(OptionalAudioStream& audio) noexcept
{
    if (audio.engine && audio.network_capture.generation != 0) {
        audio.engine->detachNetworkCapture(audio.network_capture);
        audio.network_capture = {};
        const std::uint64_t deadline = jam2::monotonic_us() + 5000000ULL;

        while (audio.engine->snapshot().network_capture_enabled) {
            if (jam2::monotonic_us() >= deadline) {
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        audio.engine->requestNetworkPlaybackDrop(audio.engine->networkPlaybackDepth());
    }
}

int drain_pending_udp(jam2::UdpSocket& socket)
{
    int drained = 0;
    std::array<std::uint8_t, jam2::protocol::kMaxDatagramSize> buffer{};
    for (;;) {
        const auto received = socket.recv_from(buffer, 0);
        if (!received) {
            break;
        }
        ++drained;
    }
    return drained;
}

struct CommandThread {
    RuntimeState state;
    jam2::cli::CliRecordingSupervisor recording;

    CommandThread(
        const Options& options,
        bool leader_audio_local_click)
    {
        state.metronome.store(options.metronome, std::memory_order_relaxed);
        state.local_click_enabled.store(options.metronome, std::memory_order_relaxed);
        state.bpm.store(options.bpm, std::memory_order_relaxed);
        state.metronome_beats_per_bar.store(4, std::memory_order_relaxed);
        state.metronome_division.store(1, std::memory_order_relaxed);
        state.metronome_beat_unit.store(4, std::memory_order_relaxed);
        state.metronome_tempo_pulse_units.store(1, std::memory_order_relaxed);
        state.metronome_step_count.store(4, std::memory_order_relaxed);
        state.metronome_play_mask_low.store(0x0fULL, std::memory_order_relaxed);
        state.metronome_play_mask_high.store(0, std::memory_order_relaxed);
        state.metronome_accent_mask_low.store(0x01ULL, std::memory_order_relaxed);
        state.metronome_accent_mask_high.store(0, std::memory_order_relaxed);
        state.metronome_level_ppm.store(ppm_from_gain(options.metronome_level), std::memory_order_relaxed);
        state.metronome_sound.store(
            static_cast<int>(options.metronome_sound),
            std::memory_order_relaxed);
        state.remote_level_ppm.store(ppm_from_gain(options.remote_level), std::memory_order_relaxed);
        state.send_level_ppm.store(ppm_from_gain(options.send_level), std::memory_order_relaxed);
        state.output_level_ppm.store(ppm_from_gain(options.output_level), std::memory_order_relaxed);
        state.local_monitor.store(options.local_monitor, std::memory_order_relaxed);
        state.local_monitor_level_ppm.store(ppm_from_gain(options.local_monitor_level), std::memory_order_relaxed);
        state.metronome_mode.store(metronome_mode_id(options.metronome_mode), std::memory_order_relaxed);
        state.leader_audio_local_click.store(leader_audio_local_click, std::memory_order_relaxed);
        state.metronome_epoch_sample_time.store(0, std::memory_order_relaxed);
        state.metronome_epoch_valid.store(true, std::memory_order_relaxed);
        state.metronome_render_offset_frames.store(0, std::memory_order_relaxed);
        state.stats_enabled.store(options.stats_enabled, std::memory_order_relaxed);
    }
};

jam2::cli::RecordingSidecarContext make_recording_sidecar_context(
    const Options& options,
    const RuntimeState& state,
    std::int64_t clockOffset = 0)
{
    jam2::cli::RecordingSidecarContext context;
    context.metronome_enabled = state.metronome.load(std::memory_order_relaxed);
    context.bpm = state.bpm.load(std::memory_order_relaxed);
    context.metronome_level = gain_from_ppm(state.metronome_level_ppm.load(std::memory_order_relaxed));
    context.remote_level = gain_from_ppm(state.remote_level_ppm.load(std::memory_order_relaxed));
    context.send_level = gain_from_ppm(state.send_level_ppm.load(std::memory_order_relaxed));
    context.local_monitor_enabled = state.local_monitor.load(std::memory_order_relaxed);
    context.local_monitor_level = gain_from_ppm(state.local_monitor_level_ppm.load(std::memory_order_relaxed));
    context.metronome_mode = std::string(
        metronome_mode_text(state.metronome_mode.load(std::memory_order_relaxed)));
    context.test_input = std::string(test_input_mode_text(options.test_input));
    context.metronome_epoch_sample_time =
        state.metronome_epoch_sample_time.load(std::memory_order_relaxed);
    context.metronome_clock_offset_frames = clockOffset;
    context.metronome_render_offset_frames = state.metronome_render_offset_frames.load(std::memory_order_relaxed);
    context.metronome_epoch_valid =
        state.metronome_epoch_valid.load(std::memory_order_relaxed);
    context.pattern = metronome_pattern_from_runtime(state);
    context.sample_time_playout = options.sample_time_playout;
    context.playout_delay_frames = options.playout_delay_frames;
    return context;
}






void print_optional_audio_stats(const OptionalAudioStream& audio, const Options& options)
{
    if (!audio.engine) {
        return;
    }
    const auto engine_snapshot = audio.engine->snapshot();
    const auto cold_snapshot = audio.engine->coldSnapshot();
    const auto capture_stats = engine_snapshot.capture_ring;
    const auto playback_stats = engine_snapshot.playback_ring;
    const auto callback_stats = engine_snapshot.callback_timing;
    const std::size_t capture_readable = engine_snapshot.capture_ring_depth_frames;
    const std::size_t playback_readable = engine_snapshot.playback_ring_depth_frames;
    const auto& stream_info = cold_snapshot.stream;
    std::cout << "Audio callbacks: " << engine_snapshot.callbacks << "\n";
    if (callback_stats.interval_samples > 0) {
        std::cout << "Audio callback interval ms min: "
                  << static_cast<double>(callback_stats.interval_min_us) / 1000.0 << "\n";
        std::cout << "Audio callback interval ms avg: "
                  << avg_us_to_ms(callback_stats.interval_sum_us, callback_stats.interval_samples) << "\n";
        std::cout << "Audio callback interval ms max: "
                  << static_cast<double>(callback_stats.interval_max_us) / 1000.0 << "\n";
    }
    std::cout << "Audio callback gaps over 1.1x: " << callback_stats.gap_over_1_1x_count << "\n";
    std::cout << "Audio callback gaps over 1.5x: " << callback_stats.gap_over_1_5x_count << "\n";
    std::cout << "Audio callback gaps over 2x: " << callback_stats.gap_over_2x_count << "\n";
    if (callback_stats.work_samples > 0) {
        std::cout << "Audio callback work us min: " << callback_stats.work_min_us << "\n";
        std::cout << "Audio callback work us avg: "
                  << static_cast<double>(callback_stats.work_sum_us) /
                        static_cast<double>(callback_stats.work_samples) << "\n";
        std::cout << "Audio callback work us max: " << callback_stats.work_max_us << "\n";
    }
    if (callback_stats.frame_samples > 0) {
        std::cout << "Actual audio callback frames min: "
                  << callback_stats.frame_min << "\n";
        std::cout << "Actual audio callback frames max: "
                  << callback_stats.frame_max << "\n";
        std::cout << "Actual audio callback frame samples: "
                  << callback_stats.frame_samples << "\n";
    }
    std::cout << "Audio callback frame capacity exceeded: "
              << callback_stats.frame_capacity_exceeded << "\n";
    if (options.audio_device_id) {
        std::cout << "Audio device id: " << *options.audio_device_id << "\n";
    }
    std::cout << "Requested sample rate: " << options.sample_rate << "\n";
    std::cout << "Active sample rate: " << stream_info.sample_rate << "\n";
    std::cout << "Requested audio buffer size frames: " << options.audio_buffer_size << "\n";
    std::cout << "Requested audio buffer size ms: "
              << frames_to_ms(static_cast<std::size_t>(options.audio_buffer_size > 0 ? options.audio_buffer_size : 0), options.sample_rate)
              << "\n";
    std::cout << "Active audio buffer size frames: " << stream_info.buffer_size << "\n";
    std::cout << "Active audio buffer size ms: "
              << frames_to_ms(static_cast<std::size_t>(stream_info.buffer_size > 0 ? stream_info.buffer_size : 0), stream_info.sample_rate)
              << "\n";
    std::cout << "Maximum audio callback frames: "
              << stream_info.maximum_callback_frames << "\n";
    std::cout << "Variable audio callback frames: "
              << (stream_info.variable_callback_frames ? "yes" : "no") << "\n";
    std::cout << "Driver output-ready status: "
              << jam2::audio::driver_output_ready_status_text(
                     engine_snapshot.driver_output_ready_status) << "\n";
    std::cout << "Driver output-ready error: "
              << engine_snapshot.driver_output_ready_error << "\n";
    std::cout << "Driver output-ready latency reduction frames: "
              << engine_snapshot.driver_output_ready_latency_reduction_frames
              << "\n";
    std::cout << "Driver output-ready latency reduction ms: "
              << frames_to_ms(
                     static_cast<std::size_t>((std::max)(
                         0L,
                         engine_snapshot
                             .driver_output_ready_latency_reduction_frames)),
                     stream_info.sample_rate) << "\n";
    std::cout << "Driver input latency frames: "
              << engine_snapshot.input_latency_frames << "\n";
    std::cout << "Driver input latency ms: "
              << frames_to_ms(
                     static_cast<std::size_t>((std::max)(
                         0L, engine_snapshot.input_latency_frames)),
                     stream_info.sample_rate) << "\n";
    std::cout << "Driver output latency frames: "
              << engine_snapshot.output_latency_frames << "\n";
    std::cout << "Driver output latency ms: "
              << frames_to_ms(
                     static_cast<std::size_t>((std::max)(
                         0L, engine_snapshot.output_latency_frames)),
                     stream_info.sample_rate) << "\n";
    if (stream_info.device.backend == "CoreAudio") {
        std::cout << "CoreAudio input device latency frames: "
                  << stream_info.input_device_latency_frames << "\n";
        std::cout << "CoreAudio input safety offset frames: "
                  << stream_info.input_safety_offset_frames << "\n";
        std::cout << "CoreAudio input stream latency frames: "
                  << stream_info.input_stream_latency_frames << "\n";
        std::cout << "CoreAudio output device latency frames: "
                  << stream_info.output_device_latency_frames << "\n";
        std::cout << "CoreAudio output safety offset frames: "
                  << stream_info.output_safety_offset_frames << "\n";
        std::cout << "CoreAudio output stream latency frames: "
                  << stream_info.output_stream_latency_frames << "\n";
        std::cout << "CoreAudio input/output stream counts: "
                  << stream_info.input_stream_count << "/"
                  << stream_info.output_stream_count << "\n";
        std::cout << "CoreAudio overload listener active/error: "
                  << (stream_info.processor_overload_listener_active ? "yes" : "no")
                  << "/" << stream_info.processor_overload_listener_error << "\n";
        std::cout << "CoreAudio abnormal-stop listener active/error: "
                  << (stream_info.abnormal_stop_listener_active ? "yes" : "no")
                  << "/" << stream_info.abnormal_stop_listener_error << "\n";
        std::cout << "CoreAudio processor overloads: "
                  << callback_stats.processor_overloads << "\n";
        std::cout << "CoreAudio abnormal stops: "
                  << callback_stats.abnormal_stops << "\n";
        std::cout << "CoreAudio timestamp callbacks/invalid: "
                  << callback_stats.timestamp_callbacks << "/"
                  << callback_stats.timestamp_invalid_callbacks << "\n";
        const auto print_timing = [](const char* label,
                                      std::uint64_t minimum_ns,
                                      std::uint64_t sum_ns,
                                      std::uint64_t maximum_ns,
                                      std::uint64_t samples) {
            if (samples == 0) {
                return;
            }
            std::cout << label << " us min/avg/max: "
                      << static_cast<double>(minimum_ns) / 1000.0 << "/"
                      << static_cast<double>(sum_ns) /
                            static_cast<double>(samples) / 1000.0 << "/"
                      << static_cast<double>(maximum_ns) / 1000.0 << "\n";
        };
        print_timing(
            "CoreAudio cycle-to-callback",
            callback_stats.cycle_to_callback_min_ns,
            callback_stats.cycle_to_callback_sum_ns,
            callback_stats.cycle_to_callback_max_ns,
            callback_stats.cycle_to_callback_samples);
        print_timing(
            "CoreAudio input-to-cycle",
            callback_stats.input_to_cycle_min_ns,
            callback_stats.input_to_cycle_sum_ns,
            callback_stats.input_to_cycle_max_ns,
            callback_stats.input_to_cycle_samples);
        print_timing(
            "CoreAudio cycle-to-output",
            callback_stats.cycle_to_output_min_ns,
            callback_stats.cycle_to_output_sum_ns,
            callback_stats.cycle_to_output_max_ns,
            callback_stats.cycle_to_output_samples);
        print_timing(
            "CoreAudio cycle jitter",
            callback_stats.cycle_jitter_min_ns,
            callback_stats.cycle_jitter_sum_ns,
            callback_stats.cycle_jitter_max_ns,
            callback_stats.cycle_jitter_samples);
    }
    std::cout << "Requested input mix: " << mono_mix_mode_text(options.channel_selection.input.size()) << "\n";
    std::cout << "Active input mix: " << mono_mix_mode_text(stream_info.channels.input.size()) << "\n";
    std::cout << "Requested audio channels: " << channel_selection_text(options.channel_selection) << "\n";
    std::cout << "Active audio channels: " << channel_selection_text(stream_info.channels) << "\n";
    std::cout << "Backend sample format: " << stream_info.sample_format << "\n";
    if (stream_info.device.backend == "CoreAudio") {
        std::cout << "CoreAudio input device: " << stream_info.input_device_name << "\n"
            << "CoreAudio input UID: " << stream_info.coreaudio.input_device_uid << "\n"
            << "CoreAudio output UID: " << stream_info.coreaudio.output_device_uid << "\n"
            << "CoreAudio private aggregate: " << stream_info.private_aggregate << "\n"
            << "CoreAudio input drift correction: " << stream_info.input_drift_compensation << "\n";
    }
    if (stream_info.device.backend == "WASAPI") {
        const auto& device = engine_snapshot.device_status;
        std::cout << "WASAPI capture queued frames: " << device.capture_queued_frames << "\n"
            << "WASAPI capture correction ppm: " << device.capture_correction_ppm << "\n"
            << "WASAPI capture underrun frames: " << device.capture_underrun_frames << "\n"
            << "WASAPI capture overrun frames: " << device.capture_overrun_frames << "\n"
            << "WASAPI capture discontinuities: " << device.capture_discontinuities << "\n"
            << "WASAPI render padding frames: " << device.render_padding_frames << "\n"
            << "WASAPI invalid timestamps: " << device.invalid_timestamps << "\n"
            << "WASAPI device error: " << device.error << "\n";
        std::cout << "WASAPI input: " << stream_info.input_device_name << "\n"
            << "WASAPI recovery padding policy: "
            << (stream_info.recovery_padding_policy == jam2::audio::RecoveryPaddingPolicy::MeasuredShortage
                ? "measured-shortage" : "learned-cushion") << "\n"
            << "WASAPI shared low-period active: " << stream_info.low_latency_shared << "\n"
            << "WASAPI compatibility reason HRESULT: " << stream_info.shared_fallback_error << "\n"
            << "WASAPI input/output mix rates: " << stream_info.input_mix_sample_rate << "/" << stream_info.output_mix_sample_rate << "\n"
            << "WASAPI input/output periods frames: " << stream_info.input_period_frames << "/" << stream_info.output_period_frames << "\n"
            << "WASAPI input/output endpoint buffers frames: " << stream_info.input_buffer_frames << "/" << stream_info.output_buffer_frames << "\n"
            << "WASAPI capture target/capacity ms: " << stream_info.wasapi.capture_target_ms << "/" << stream_info.wasapi.capture_capacity_ms << "\n"
            << "WASAPI capture correction limit ppm: " << stream_info.wasapi.capture_max_correction_ppm << "\n"
            << "WASAPI MMCSS active/error: " << stream_info.realtime_scheduling_active << "/" << stream_info.realtime_scheduling_error << "\n";
    }
    std::cout << "Output channels: duplicated mono to selected output channels\n";
    std::cout << "Capture ring capacity frames: " << engine_snapshot.capture_ring_capacity_frames << "\n";
    std::cout << "Playback ring capacity frames: " << engine_snapshot.playback_ring_capacity_frames << "\n";
    const auto& recording = engine_snapshot.jam_recording;
    std::cout << "Recording active: " << (recording.active ? "yes" : "no") << "\n";
    std::cout << "Recording folder: " << cold_snapshot.recording_folder << "\n";
    std::cout << "Recording sample rate: " << cold_snapshot.recording_sample_rate << "\n";
    std::cout << "Recording frames written: " << recording.frames_written << "\n";
    std::cout << "Recording dropped frames: " << recording.dropped_frames << "\n";
    std::cout << "Recording drop events: " << recording.drop_events << "\n";
    std::cout << "Recording queue depth frames: " << recording.queue_depth_frames << "\n";
    std::cout << "Recording queue capacity frames: " << recording.queue_capacity_frames << "\n";
    std::cout << "Recording writer errors: " << recording.writer_errors << "\n";
    std::cout << "Playback prefilled: " << (engine_snapshot.playback_prefilled ? "yes" : "no") << "\n";
    std::cout << "Playback prefill frames: " << options.playback_prefill_frames << "\n";
    std::cout << "Playback prefill ms: " << frames_to_ms(options.playback_prefill_frames, options.sample_rate) << "\n";
    std::cout << "Capture ring overruns frames: " << capture_stats.overruns << "\n";
    std::cout << "Capture timeline fragment frames discarded: " << capture_stats.timeline_discarded_frames << "\n";
    std::cout << "Capture ring underruns frames: " << capture_stats.underruns << "\n";
    std::cout << "Capture ring underrun events: " << capture_stats.underrun_events << "\n";
    std::cout << "Capture ring readable frames: " << capture_readable << "\n";
    std::cout << "Capture ring readable ms: " << frames_to_ms(capture_readable, options.sample_rate) << "\n";
    std::cout << "Network capture enabled: " << (engine_snapshot.network_capture_enabled ? "yes" : "no") << "\n";
    std::cout << "Network capture ready: " << (engine_snapshot.network_capture_ready ? "yes" : "no") << "\n";
    std::cout << "Network capture generation: " << engine_snapshot.network_capture_generation << "\n";
    std::cout << "Network capture epoch frame: " << engine_snapshot.network_capture_epoch_frame << "\n";
    std::cout << "Network capture stale frames discarded: "
              << engine_snapshot.network_capture_stale_frames_discarded << "\n";
    std::cout << "Network capture attach count: " << engine_snapshot.network_capture_attach_count << "\n";
    std::cout << "Network capture detach count: " << engine_snapshot.network_capture_detach_count << "\n";
    std::cout << "Network playback enabled: " << (engine_snapshot.network_playback_enabled ? "yes" : "no") << "\n";
    std::cout << "Engine command queue depth/capacity/high-water/rejections: "
              << engine_snapshot.command_queue_depth << "/"
              << engine_snapshot.command_queue_capacity << "/"
              << engine_snapshot.command_queue_high_water << "/"
              << engine_snapshot.command_queue_rejections << "\n";
    std::cout << "Engine scheduled command depth/capacity/high-water/rejections: "
              << engine_snapshot.scheduled_command_depth << "/"
              << engine_snapshot.scheduled_command_capacity << "/"
              << engine_snapshot.scheduled_command_high_water << "/"
              << engine_snapshot.scheduled_command_rejections << "\n";
    std::cout << "Engine event queue depth/capacity/high-water/drops: "
              << engine_snapshot.event_queue_depth << "/"
              << engine_snapshot.event_queue_capacity << "/"
              << engine_snapshot.event_queue_high_water << "/"
              << engine_snapshot.event_queue_drops << "\n";
    std::cout << "Playback ring overruns frames: " << playback_stats.overruns << "\n";
    std::cout << "Playback ring underruns frames: " << playback_stats.underruns << "\n";
    std::cout << "Playback ring underrun events: " << playback_stats.underrun_events << "\n";
    std::cout << "Playback ring underrun event max frames: " << playback_stats.underrun_event_max_frames << "\n";
    std::cout << "Playback ring underrun event max ms: "
              << frames_to_ms(static_cast<std::size_t>(playback_stats.underrun_event_max_frames), stream_info.sample_rate) << "\n";
    std::cout << "Playback ring underrun burst events: " << playback_stats.underrun_burst_events << "\n";
    std::cout << "Playback ring underrun burst max frames: " << playback_stats.underrun_burst_max_frames << "\n";
    std::cout << "Playback ring underrun burst max ms: "
              << frames_to_ms(static_cast<std::size_t>(playback_stats.underrun_burst_max_frames), stream_info.sample_rate) << "\n";
    std::cout << "Playback ring underrun time ms: "
              << frames_to_ms(static_cast<std::size_t>(playback_stats.underruns), stream_info.sample_rate) << "\n";
    std::cout << "Playback depth observed frames: " << playback_stats.depth_observed_frames << "\n";
    std::cout << "Playback depth under 2ms frames: " << playback_stats.depth_under_2ms_frames << "\n";
    std::cout << "Playback depth under 2ms percent: "
              << frames_percent(playback_stats.depth_under_2ms_frames, playback_stats.depth_observed_frames) << "\n";
    std::cout << "Playback depth under 5ms frames: " << playback_stats.depth_under_5ms_frames << "\n";
    std::cout << "Playback depth under 5ms percent: "
              << frames_percent(playback_stats.depth_under_5ms_frames, playback_stats.depth_observed_frames) << "\n";
    std::cout << "Playback depth under 10ms frames: " << playback_stats.depth_under_10ms_frames << "\n";
    std::cout << "Playback depth under 10ms percent: "
              << frames_percent(playback_stats.depth_under_10ms_frames, playback_stats.depth_observed_frames) << "\n";
    std::cout << "Playback ring readable frames: " << playback_readable << "\n";
    std::cout << "Playback ring readable ms: " << frames_to_ms(playback_readable, options.sample_rate) << "\n";
    std::cout << "Audio control metronome: " << (engine_snapshot.metronome_enabled ? "on" : "off") << "\n";
    std::cout << "Audio control BPM: " << engine_snapshot.metronome_pattern.bpm << "\n";
    std::cout << "Audio control metronome level: " << gain_from_ppm(engine_snapshot.metronome_level_ppm) << "\n";
    std::cout << "Audio control remote playback level: " << gain_from_ppm(engine_snapshot.remote_level_ppm) << "\n";
    std::cout << "Audio control metronome mode: " << metronome_mode_text(static_cast<int>(engine_snapshot.metronome_mode)) << "\n";
    std::cout << "Audio control metronome epoch sample time: " << engine_snapshot.metronome_epoch_frame << "\n";
    std::cout << "Audio control metronome epoch valid: " << (engine_snapshot.metronome_epoch_valid ? "yes" : "no") << "\n";
    std::cout << "Audio control resampler target ratio: "
              << (static_cast<double>(engine_snapshot.playback_ratio_ppm) / 1000000.0) << "\n";
    std::cout << "Audio control resampler applied ratio: "
              << (static_cast<double>(engine_snapshot.playback_ratio_applied_ppm) / 1000000.0) << "\n";
    std::cout << "Audio control resampler ramping: "
              << (engine_snapshot.playback_ratio_ramping ? "yes" : "no") << "\n";
}

int run_test_device(int argc, char** argv)
{
    if (argc < 3) {
        throw std::runtime_error("test-device requires a device id");
    }
    const int id = std::stoi(argv[2]);
    if (argc > 3) {
        throw std::runtime_error("test-device accepts only a device id");
    }

    const auto capabilities = jam2::audio::test_device(id);
    std::cout << "Device: [" << capabilities.device.id << "] "
              << capabilities.device.backend << " " << capabilities.device.name << "\n";
    std::cout << "Current sample rate: " << capabilities.current_sample_rate << "\n";
    for (std::size_t index = 0; index < jam2::audio::kTestSampleRates.size(); ++index) {
        std::cout << "Sample rate " << jam2::audio::kTestSampleRates[index] << ": "
                  << (capabilities.sample_rate_supported[index] ? "supported" : "not supported") << "\n";
    }
    for (std::size_t index = 0; index < jam2::audio::kTestBufferSizes.size(); ++index) {
        std::cout << "Buffer size " << jam2::audio::kTestBufferSizes[index] << ": "
                  << (capabilities.buffer_size_supported[index] ? "supported" : "not supported") << "\n";
    }
    return 0;
}


int run_local(int argc, char** argv)
{
    const Options options = parse_options(argc, argv, 2);
    if (!options.audio_device_id && !options.headless_audio) {
        throw std::runtime_error("local requires --audio-device; use list-devices to inspect available low-latency devices");
    }

    // Local is the finite or signal-terminated audio engine without network
    // bootstrap, socket creation, or an interactive command channel.
    auto audio = start_optional_audio(options, true);
    if (!audio.engine || !audio.engine->snapshot().frame_clock_active) {
        throw std::runtime_error("local failed to start an audio stream");
    }

    CommandThread commands(options, true);
    commands.recording.start(audio.engine.get(), options.record_jam_folder);

    std::cout << "{\"event\":\"startup\",\"mode\":\"local\",\"stage\":\"running\"}\n";
    std::cout.flush();
    const std::uint64_t started_us = jam2::monotonic_us();
    while (!commands.state.quit.load(std::memory_order_relaxed) &&
           (options.stream_ms <= 0 ||
            jam2::monotonic_us() - started_us < static_cast<std::uint64_t>(options.stream_ms) * 1000ULL)) {
        if (audio.engine->snapshot().lifecycle == jam2::EngineLifecycle::Failed)
            throw std::runtime_error("local audio stream failed during playback");
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (options.stats_enabled) print_optional_audio_stats(audio, options);
    commands.recording.finalize(
        audio.engine.get(),
        make_recording_sidecar_context(options, commands.state));
    return 0;
}

int run_network_session(Options options, Jam2RuntimeHost& runtime_host)
{
    // This function is the universal direct-mesh UDP packet worker. Keep the
    // selected process priority scoped to the active session and give this
    // packet worker the matching thread/MMCSS priority.
    OsPriorityScope os_priority_scope(options);
    jam2::UdpWaitScope udp_wait_scope(options.udp_wait);
    if (options.receive_work_packets < 1 || options.receive_work_packets > 4096 ||
        options.receive_service_us < 0 || options.receive_service_us > 10000)
        throw std::runtime_error("invalid receive work/service budget");
    if (options.capture_poll_us < 50 || options.capture_poll_us > 1000)
        throw std::runtime_error("invalid capture polling interval");
    if (!options.session_id || !options.session_key) {
        throw std::runtime_error("network session requires --session-id and --session-key");
    }
    if (!options.mesh_peers_configured) {
        throw std::runtime_error("network session requires typed coordinator membership state");
    }
    if (!options.local_peer_id || *options.local_peer_id == 0) {
        throw std::runtime_error("network session requires a nonzero typed local peer ID");
    }
    if (!options.bootstrap_coordinator_peer_id || *options.bootstrap_coordinator_peer_id == 0) {
        throw std::runtime_error("network session requires a nonzero typed bootstrap coordinator peer ID");
    }
    if (options.mesh_peer_ids.size() != options.mesh_peers.size() ||
        std::any_of(options.mesh_peer_ids.begin(), options.mesh_peer_ids.end(), [](std::uint64_t id) {
            return id == 0;
        })) {
        throw std::runtime_error("every mesh endpoint requires a nonzero typed peer ID");
    }
    std::vector<jam2::ResolvedUdpEndpoint> resolved_mesh_peers;
    resolved_mesh_peers.reserve(options.mesh_peers.size());
    for (const auto& peer : options.mesh_peers) {
        resolved_mesh_peers.push_back(jam2::resolve_udp_endpoint(peer));
    }

    jam2::NetworkRuntime network;
    std::optional<jam2::UdpSocket> socket;
    jam2::NetworkTransportInfo transport_info;
    if (options.datagram_transport) {
        if (!options.datagram_transport->setReceiveTimestamps(options.receive_timestamps))
            throw std::runtime_error("network transport does not support kernel receive timestamps");
        const auto info = options.datagram_transport->transportInfo();
        if (!info) throw std::runtime_error("network transport has no active local endpoint");
        transport_info = *info;
    } else {
        socket.emplace();
        if (options.receive_timestamps) socket->set_receive_timestamps(true);
        apply_socket_options(*socket, options);
        socket->bind(options.bind);
        transport_info = {socket->local_endpoint(), socket->send_buffer_size(), socket->recv_buffer_size()};
    }
    const jam2::Endpoint local = transport_info.local;
    const jam2::SessionInfo session{local, *options.session_id, *options.session_key};

    std::optional<jam2::Endpoint> public_candidate;
    if (socket && options.bootstrap_role == jam2::SessionBootstrapRole::Creator) {
        if (options.public_endpoint) {
            public_candidate = options.public_endpoint;
        } else if (!options.no_stun) {
            public_candidate = jam2::stun::discover_public_endpoint(
                *socket,
                options.stun_server,
                options.stun_timeout_ms,
                options.stun_retries);
        }
    }

    std::cout << "Mode: network session\n";
    std::cout << "Local UDP bind: " << jam2::endpoint_to_string(local) << "\n";
    if (public_candidate) {
        std::cout << "Public UDP candidate: " << jam2::endpoint_to_string(*public_candidate) << "\n";
    }
    std::cout << "Mesh peers: " << options.mesh_peers.size() << "\n";
    for (std::size_t i = 0; i < options.mesh_peers.size(); ++i) {
        std::cout << "  peer" << (i + 1) << ": " << jam2::endpoint_to_string(options.mesh_peers[i]);
        if (i < options.mesh_peer_ids.size() && options.mesh_peer_ids[i] != 0) {
            std::cout << " id=" << options.mesh_peer_ids[i];
        }
        std::cout << "\n";
    }
    std::cout << "UDP send buffer bytes: " << transport_info.send_buffer_bytes << "\n";
    std::cout << "UDP receive buffer bytes: " << transport_info.receive_buffer_bytes << "\n";
    // Storage precedes the audio owner: exceptions still stop the callback
    // before destroying its notification, including during attachment.
    std::optional<jam2::RealtimeWakeSignal> capture_ready_wake_storage;
    auto audio = start_optional_audio(options, false, &runtime_host);
    const bool coreaudio = audio.engine && audio.engine->coldSnapshot().stream.device.backend == "CoreAudio";
    options.capture_wake = jam2_resolve_capture_wake_mode(options.capture_wake, coreaudio);
    auto& capture_ready_wake = capture_ready_wake_storage.emplace(options.capture_wake == Jam2CaptureWakeMode::PollOnly
        ? jam2::RealtimeWakeSignal::NotificationMode::PollOnly
        : jam2::RealtimeWakeSignal::NotificationMode::Native);
    const std::string capture_mode = options.capture_wake == Jam2CaptureWakeMode::PollOnly ? "poll"
        : options.capture_wake == Jam2CaptureWakeMode::Off ? "off" : "native";
    const std::string capture_notice = "Capture notification: mode=" + capture_mode +
        " poll_limit_us=" + std::to_string(options.capture_poll_us);
    std::cout << capture_notice << '\n';
    if (runtime_host.log) runtime_host.log(capture_notice);
    attach_network_capture(
        audio,
        options.capture_wake != Jam2CaptureWakeMode::Off ? &capture_ready_wake : nullptr,
        static_cast<std::size_t>(options.frame_size));
    const jam2::NetworkAudioPacing attached_audio_pacing = audio.engine
        ? jam2::capture_audio_pacing(
              audio.engine->snapshot().audio_buffer_frames,
              options.frame_size)
        : jam2::NetworkAudioPacing::Scheduled;
    const int drained_startup_packets = socket ? drain_pending_udp(*socket) : 0;
    if (drained_startup_packets > 0) {
        std::cout << "Drained startup UDP packets: " << drained_startup_packets << "\n";
    }
    std::optional<CsvStatsLog> csv_log;
    if (options.log_stats_dir) {
        const jam2::Endpoint peer_context{
            options.mesh_peers.empty() ? std::string("mesh:none") : std::string("mesh:") + std::to_string(options.mesh_peers.size()),
            0};
        csv_log.emplace(
            *options.log_stats_dir,
            make_csv_context(
                options.bootstrap_role == jam2::SessionBootstrapRole::Creator
                    ? "jam2 network create (typed runtime)"
                    : "jam2 network join (typed runtime)",
                "mesh", options, transport_info, peer_context, "coordinator-membership"));
        std::cout << "Stats CSV: " << csv_log->path().string() << "\n";
    }
    if (runtime_host.startup) {
        runtime_host.startup(Jam2RuntimeStartup{
            local,
            public_candidate,
            csv_log ? std::optional<std::filesystem::path>(csv_log->path()) : std::nullopt,
        });
    }
    const int recording_sample_rate = audio.engine
        ? static_cast<int>(std::lround(audio.engine->snapshot().sample_rate))
        : options.sample_rate;
    CommandThread commands(options, false);
    EngineControlMirror engine_control_mirror;
    hold_shared_grid_at_start(commands.state, audio.engine.get());
    jam2::NetworkSession* network_session_control = nullptr;
    auto apply_runtime_host_commands = [&] {
        if (const auto update = runtime_host.takeMetronomeCompensation()) {
            options.metronome_compensation_max_ms = update->maximum_ms;
            options.metronome_compensation_smoothing_ms = update->smoothing_ms;
            options.metronome_compensation_deadband_ms = update->deadband_ms;
            options.metronome_compensation_slew_ms_per_sec =
                update->slew_ms_per_second;
            std::cout << "Listener compensation updated: max_ms="
                      << update->maximum_ms
                      << " smoothing_ms=" << update->smoothing_ms
                      << " deadband_ms=" << update->deadband_ms
                      << " slew_ms_per_sec=" << update->slew_ms_per_second
                      << "\n";
        }
        if (network_session_control != nullptr) {
            for (const Jam2PeerGainUpdate& update : runtime_host.takePeerGains()) {
                (void)network_session_control->setPeerGain(
                    jam2::PeerId{update.peer_id},
                    update.gain_ppm);
            }
        }
        std::size_t processed = 0;
        while (processed < Jam2RuntimeHost::kCommandCapacity) {
            const auto next = runtime_host.takeCommand(
                current_engine_frame(audio.engine.get()));
            if (!next) {
                break;
            }
            const jam2::EngineCommand& command = *next;
            switch (command.type) {
            case jam2::EngineCommandType::SetMetronomeTransportGated:
                if (audio.engine != nullptr) {
                    (void)audio.engine->submit(command);
                }
                break;
            case jam2::EngineCommandType::SetMetronomeEnabled: {
                const bool leader_audio =
                    commands.state.metronome_mode.load(std::memory_order_relaxed) ==
                    metronome_mode_id(MetronomeMode::LeaderAudio);
                if (!leader_audio) {
                    commands.state.local_click_enabled.store(
                        command.enabled, std::memory_order_relaxed);
                }
                const bool previous = commands.state.metronome.exchange(
                    command.enabled, std::memory_order_relaxed);
                if (previous != command.enabled) {
                    if (leader_audio) {
                        request_grid_revision(
                            commands.state,
                            false,
                            command.enabled);
                    }
                }
                break;
            }
            case jam2::EngineCommandType::SetMetronomePattern: {
                const auto previous = metronome_pattern_from_runtime(commands.state);
                const auto next = jam2::metronome::sanitize(command.pattern);
                if (!same_metronome_pattern(previous, next)) {
                    store_metronome_pattern(commands.state, next);
                    const bool timing_changed = previous.bpm != next.bpm ||
                        previous.beats_per_bar != next.beats_per_bar ||
                        previous.beat_unit != next.beat_unit ||
                        previous.tempo_pulse_units != next.tempo_pulse_units ||
                        previous.division != next.division;
                    const bool reset_epoch = previous.bpm != next.bpm ||
                        previous.tempo_pulse_units != next.tempo_pulse_units;
                    if (timing_changed) {
                        request_grid_revision(commands.state, reset_epoch, false);
                    }
                }
                break;
            }
            case jam2::EngineCommandType::SetMetronomeLevel:
                commands.state.metronome_level_ppm.store(command.value, std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::SetMetronomeSound:
                commands.state.metronome_sound.store(
                    static_cast<int>(jam2::metronome::sanitize_click_sound(command.value)),
                    std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::SetRemoteLevel:
                commands.state.remote_level_ppm.store(command.value, std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::SetSendLevel:
                commands.state.send_level_ppm.store(command.value, std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::SetOutputLevel:
                commands.state.output_level_ppm.store(command.value, std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::SetLocalMonitorEnabled:
                commands.state.local_monitor.store(command.enabled, std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::SetLocalMonitorLevel:
                commands.state.local_monitor_level_ppm.store(command.value, std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::SetMetronomeMode: {
                const int next = std::clamp(command.value, 0, 2);
                const int previous = commands.state.metronome_mode.exchange(
                    next, std::memory_order_relaxed);
                if (previous != next) {
                    commands.state.metronome.store(
                        next == metronome_mode_id(MetronomeMode::LeaderAudio)
                            ? false
                            : commands.state.local_click_enabled.load(
                                  std::memory_order_relaxed),
                        std::memory_order_relaxed);
                    request_grid_revision(commands.state, false, false);
                }
                break;
            }
            case jam2::EngineCommandType::SetMetronomeEpoch:
                commands.state.metronome_epoch_sample_time.store(command.frame, std::memory_order_relaxed);
                commands.state.metronome_epoch_valid.store(command.enabled, std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::SetMetronomeRenderOffset:
                commands.state.metronome_render_offset_frames.store(command.signed_value, std::memory_order_relaxed);
                break;
            case jam2::EngineCommandType::ScheduleTransport: {
                std::lock_guard<std::mutex> lock(commands.state.transport_mutex);
                commands.state.transport_revision.fetch_add(1, std::memory_order_relaxed);

                commands.state.transport_target_raw_frame.store(command.transport_target_frame, std::memory_order_relaxed);
                commands.state.transport_target_musical_frame.store(command.transport_musical_frame, std::memory_order_relaxed);
                commands.state.transport_countdown_start_frame.store(command.transport_countdown_start_frame, std::memory_order_relaxed);
                commands.state.transport_action.store(
                    static_cast<int>(command.transport_action),
                    std::memory_order_relaxed);

                commands.state.transport_pending.store(true, std::memory_order_relaxed);
                if (!command.transport_local_only) {
                    commands.state.transport_network_revision.store(
                        runtime_host.nextTransportEventId(),
                        std::memory_order_relaxed);
                    commands.state.transport_network_target_raw_frame.store(
                        command.transport_target_frame,
                        std::memory_order_relaxed);
                    commands.state.transport_network_action.store(
                        commands.state.transport_action.load(std::memory_order_relaxed),
                        std::memory_order_relaxed);
                }
                break;
            }
            default:
                break;
            }
            ++processed;
        }
    };
    std::cout << "Embedded network controls ready\n";
    commands.recording.start(audio.engine.get(), options.record_jam_folder);

    struct ProbeChallenge {
        std::uint32_t sequence = 0;
        std::uint64_t send_time_us = 0;
        bool used = false;
    };

    struct MeshPeerState {
        jam2::PeerId peer_id;
        std::array<ProbeChallenge, 8> probe_challenges{};
        std::uint32_t proof_attempts = 0;
        std::uint64_t proof_deadline_us = 0;
        std::uint64_t next_probe_us = 0;
        std::uint64_t proof_successes = 0;
        std::uint64_t proof_failures = 0;
        std::uint64_t proof_unverified_drops = 0;
        std::uint64_t proof_unmatched_pongs = 0;
        std::uint64_t proof_challenge_overwrites = 0;
        std::uint64_t recv_packets = 0;
        std::uint64_t recv_bytes = 0;
        std::uint64_t ignored_packets = 0;
        UdpParseStats udp_parse;
        std::uint64_t sent_pings = 0;
        std::uint64_t sent_pongs = 0;
        std::uint64_t recv_pongs = 0;
        std::array<std::uint8_t,jam2::protocol::kTransportStatePayloadSize> accepted_transport_intent{};
        bool has_accepted_transport_intent=false;
        jam2::GridAssignmentDelivery grid_delivery;
        std::uint64_t grid_applied_receipt_revision = 0, grid_applied_receipt_token = 0;
        std::uint64_t received_grid_assignment_revision = 0, grid_recovery_hello = 0;
        std::array<std::uint8_t, jam2::protocol::kMetronomeStatePayloadSize> received_grid_assignment{};
        std::uint64_t sent_hellos = 0;
        std::uint64_t sent_hello_acks = 0;
        std::uint64_t recv_hello_acks = 0;
        std::uint64_t endpoint_rebinds = 0;
        std::uint64_t liveness_reprobes = 0;
        std::uint64_t control_reprobes = 0;
        std::uint64_t transport_grid_deferrals = 0;
        std::uint64_t transport_countdown_missed_packets = 0;
        std::uint64_t last_authenticated_receive_us = 0;
        std::uint64_t last_transport_revision = 0;
        std::uint64_t listener_epoch_frame = 0;
        std::uint64_t listener_epoch_revision = 0;
        std::uint64_t listener_phase_received_us = 0;
    };

    auto endpoint_proof_name = [](jam2::PeerEndpointState state) -> const char* {
        switch (state) {
        case jam2::PeerEndpointState::Candidate:
            return "candidate";
        case jam2::PeerEndpointState::Probing:
            return "probing";
        case jam2::PeerEndpointState::Active:
            return "active";
        case jam2::PeerEndpointState::Failed:
            return "failed";
        }
        return "unknown";
    };

    std::map<std::uint64_t, MeshPeerState> peers;
    using PendingTransport = jam2::cli::ReceivedTransportRecovery::Pending;
    jam2::cli::ReceivedTransportRecovery pending_transport;
    std::uint64_t recovered_transports = 0, recovered_source_frame = 0;
    constexpr auto transport_recovery_retry_us = jam2::cli::ReceivedTransportRecovery::retry_us;

    for (std::size_t peer_index = 0; peer_index < options.mesh_peers.size(); ++peer_index) {
        const std::uint64_t configured_id = options.mesh_peer_ids[peer_index];
        const auto inserted = peers.emplace(
            configured_id,
            MeshPeerState{jam2::PeerId{configured_id}});
        if (!inserted.second) {
            throw std::runtime_error("mesh peer list contains a duplicate peer ID");
        }
    }

    const jam2::PeerId local_peer_id{*options.local_peer_id};
    const auto local_peer_identity =
        jam2::protocol::encode_peer_identity(local_peer_id.value);
    std::vector<jam2::NetworkPeerDescriptor> peer_descriptors;
    peer_descriptors.reserve(peers.size());
    for (std::size_t peer_index = 0; peer_index < resolved_mesh_peers.size(); ++peer_index) {
        const auto peer_id = jam2::PeerId{options.mesh_peer_ids[peer_index]};
        const auto endpoint = resolved_mesh_peers[peer_index];
        if (peer_id == local_peer_id) {
            throw std::runtime_error("mesh peer identity collides with the local endpoint");
        }
        const bool duplicate_id = std::any_of(
            peer_descriptors.begin(),
            peer_descriptors.end(),
            [&](const auto& descriptor) { return descriptor.peer_id == peer_id; });
        if (duplicate_id) {
            throw std::runtime_error("mesh peer list contains a duplicate peer ID");
        }
        peer_descriptors.push_back({
            peer_id,
            endpoint,
            jam2::PeerEndpointState::Candidate,
        });
    }
    std::uint64_t last_single_remote_peer_id = peers.size() == 1
        ? peers.begin()->second.peer_id.value
        : 0ULL;

    const jam2::PeerStreamConfig peer_stream_config = make_peer_stream_config(
        options,
        options.stats_enabled);
    CliPeerStreamPlayback mesh_playback(audio.engine.get());
    jam2::NetworkSessionTransport source = options.datagram_transport
        ? jam2::NetworkSessionTransport{options.datagram_transport}
        : jam2::NetworkSessionTransport{std::move(*socket)};
    jam2::NetworkSession network_session(
        std::move(source),
        session,
        make_network_session_contract(options),
        options.bootstrap_role,
        local_peer_id,
        peer_descriptors,
        peer_stream_config,
        audio.engine ? &mesh_playback : nullptr,
        // Live packets are paced by the device-backed capture queue below.
        // Keep the fallback silence clock on the host clock so synthetic
        // device drift cannot mask a capture/sender ownership regression.
        0);
    network_session_control = &network_session;
    auto& packet_schedule = network_session.schedule();
    auto peer_endpoint_state = [&](jam2::PeerId peer_id) {
        const auto* descriptor = network_session.peer(peer_id);
        return descriptor != nullptr
            ? descriptor->endpoint_state
            : jam2::PeerEndpointState::Failed;
    };
    constexpr std::uint64_t kAuthenticatedPeerLivenessTimeoutUs = 3000000ULL;
    // A punched multiplex can be ready while the remote audio runtime is still
    // attaching its device and applying the initial session. Continue proving
    // that same socket instead of declaring it failed after only ~3 seconds.
    const std::uint32_t endpoint_proof_attempt_limit = options.datagram_transport ? 40U : 8U;
    auto reset_peer_proof = [&](
                                MeshPeerState& peer,
                                bool liveness_reprobe,
                                bool control_reprobe) {
        if (!network_session.setPeerEndpointState(
                peer.peer_id,
                jam2::PeerEndpointState::Candidate)) {
            return false;
        }
        peer.probe_challenges = {};
        peer.proof_attempts = 0;
        peer.proof_deadline_us = 0;
        peer.next_probe_us = 0;
        peer.last_authenticated_receive_us = 0;
        peer.grid_delivery.reset();
        peer.grid_applied_receipt_revision = peer.grid_applied_receipt_token = 0;
        peer.liveness_reprobes += liveness_reprobe ? 1ULL : 0ULL;
        peer.control_reprobes += control_reprobe ? 1ULL : 0ULL;
        return true;
    };
    const std::uint64_t bootstrap_coordinator_peer_id = *options.bootstrap_coordinator_peer_id;
    if (bootstrap_coordinator_peer_id != local_peer_id.value &&
               std::none_of(peer_descriptors.begin(), peer_descriptors.end(), [&](const auto& descriptor) {
                   return descriptor.peer_id.value == bootstrap_coordinator_peer_id;
               })) {
        throw std::runtime_error("bootstrap coordinator is not the local peer or a configured remote peer");
    }
    jam2::SessionAuthority authority(
        local_peer_id.value,
        bootstrap_coordinator_peer_id,
        bootstrap_coordinator_peer_id);

    std::vector<std::int32_t> asio_frames(static_cast<std::size_t>(options.frame_size), 0);
    std::vector<std::int32_t> network_frames(static_cast<std::size_t>(options.frame_size), 0);
    const std::uint16_t audio_payload_size = static_cast<std::uint16_t>(
        jam2::protocol::audio_payload_size(options.network_audio_format, network_frames.size()));
    const std::vector<std::uint8_t> silence_payload(audio_payload_size, 0);
    std::vector<std::uint8_t> packed_audio_payload(audio_payload_size);
    std::uint64_t mesh_work_budget_yields = 0;
    std::uint64_t mesh_receive_batch_max = 0;
    jam2::cli::stats::ReceiveLoopDiagnostics mesh_receive_loop_diagnostics;
    jam2::cli::stats::SendLoopDiagnostics mesh_send_loop_diagnostics;
    std::uint64_t mesh_telemetry_samples = 0, mesh_telemetry_sum_us = 0, mesh_telemetry_max_us = 0;
    std::uint64_t mesh_ping_reply_turnaround_min_us = 0;
    std::uint64_t mesh_ping_reply_turnaround_sum_us = 0;
    std::uint64_t mesh_ping_reply_turnaround_max_us = 0;
    std::uint64_t mesh_ping_reply_turnaround_samples = 0;
    std::uint64_t mesh_pre_receive_work_min_us = 0;
    std::uint64_t mesh_pre_receive_work_sum_us = 0;
    std::uint64_t mesh_pre_receive_work_max_us = 0;
    std::uint64_t mesh_pre_receive_work_samples = 0;
    std::uint64_t mesh_pre_receive_advance_sum_us = 0;
    std::uint64_t mesh_pre_receive_advance_max_us = 0;
    std::uint64_t mesh_pre_receive_maintenance_sum_us = 0;
    std::uint64_t mesh_pre_receive_maintenance_max_us = 0;
    std::uint64_t mesh_pre_receive_send_sum_us = 0;
    std::uint64_t mesh_pre_receive_send_max_us = 0;
    std::uint64_t mesh_pre_receive_peak_advance_us = 0;
    std::uint64_t mesh_pre_receive_peak_maintenance_us = 0;
    std::uint64_t mesh_pre_receive_peak_send_us = 0;
    std::uint64_t mesh_capture_ready_dispatch_min_us = 0;
    std::uint64_t mesh_capture_ready_dispatch_sum_us = 0;
    std::uint64_t mesh_capture_ready_dispatch_max_us = 0;
    std::uint64_t mesh_capture_ready_dispatch_samples = 0;
    std::uint64_t capture_ready_signal_observed = 0;
    std::uint64_t last_local_grid_request_sequence =
        commands.state.grid_request_sequence.load(std::memory_order_acquire);
    std::optional<jam2::GridProposal> pending_local_grid_proposal;
    std::uint64_t next_grid_proposal_send_us = 0;
    std::uint64_t next_grid_assignment_send_us = 0;
    std::uint64_t next_peer_phase_send_us = 0;
    std::uint64_t sending_transport_revision = 0;
    std::uint64_t cached_transport_revision = 0;
    std::uint64_t cached_transport_target = 0;
    std::uint64_t cached_transport_countdown_start = 0;
    int cached_transport_action = 0;
    std::uint64_t next_transport_send = 0;
    std::uint64_t transport_send_until_us = 0;
    bool sent_current_transport = false;
    const std::uint64_t start_time = packet_schedule.startTimeUs();
    std::uint64_t next_stats = options.stats_enabled && csv_log && options.stats_interval_ms > 0
        ? start_time + static_cast<std::uint64_t>(options.stats_interval_ms) * 1000ULL
        : 0;
    std::uint64_t next_operational_snapshot = start_time;
    std::uint64_t next_connection_diagnostics = options.stats_enabled
        ? start_time + 2000000ULL
        : 0;
    struct DiagnosticsBaseline {
        std::uint64_t received_packets = 0;
        std::uint64_t lost_packets = 0;
        std::uint64_t loss_events = 0;
        std::uint64_t jitter_sum_us = 0;
        std::uint64_t jitter_samples = 0;
        std::uint64_t rtt_sum_us = 0;
        std::uint64_t rtt_samples = 0;
        std::uint64_t reordered_or_late = 0;
        std::uint64_t missing_audio_frames = 0;
        std::uint64_t late_audio_frames = 0;
        std::uint64_t packet_gap_over_4x = 0;
        std::uint64_t packet_gap_samples = 0;
        std::uint64_t drift_clamped_samples = 0;
    };
    std::map<std::uint64_t, DiagnosticsBaseline> diagnostics_baselines;
    jam2::EngineSnapshot diagnostics_engine_baseline;
    std::uint64_t diagnostics_baseline_us = start_time;
    // Public create/join validation measures established UDP audio, not
    // control/audio bootstrap time. Standalone internal lifecycle runs retain a
    // finite local deadline even when their intentional peer list is empty.
    const bool wait_for_first_peer = options.stream_ms > 0 && options.arm_stream_on_first_peer;
    std::uint64_t send_deadline = options.stream_ms > 0 && !wait_for_first_peer
        ? start_time + static_cast<std::uint64_t>(options.stream_ms) * 1000ULL
        : UINT64_MAX;
    std::uint64_t receive_deadline = options.stream_ms > 0 && !wait_for_first_peer
        ? send_deadline + static_cast<std::uint64_t>(options.stream_linger_ms) * 1000ULL
        : UINT64_MAX;
    bool timed_stream_clock_armed = options.stream_ms > 0 && !wait_for_first_peer;
    const std::uint64_t playout_delay_frames = options.jitter_buffer_frames > 0
        ? static_cast<std::uint64_t>(options.jitter_buffer_frames)
        : static_cast<std::uint64_t>(options.playout_delay_frames);

    std::uint64_t mesh_grid_proposals_sent = 0;
    std::uint64_t mesh_grid_assignments_sent = 0;
    std::uint64_t grid_assignment_packets = 0, grid_assignment_retries = 0;
    std::uint64_t grid_assignment_acks_sent = 0, grid_assignment_acks_received = 0;
    std::uint64_t grid_assignment_invalid_acks = 0, grid_assignment_deferred = 0;
    std::uint64_t cached_grid_assignment_revision = 0;
    std::array<std::uint8_t, jam2::protocol::kMetronomeStatePayloadSize> cached_grid_assignment{};
    struct GridRecoveryRequest { std::uint64_t token, next_send_us; };
    std::optional<GridRecoveryRequest> pending_grid_recovery;
    constexpr std::uint64_t kGridRecoveryRetryUs = 1000000;
    std::uint64_t grid_recovery_requests_sent = 0;
    std::uint64_t mesh_grid_authority_states_sent = 0;
    std::uint64_t mesh_grid_authority_packets_sent = 0;
    jam2::metronome::AuthorityBeaconSchedule authority_beacons(options.datagram_transport ? 1000000ULL : 20000ULL);
    std::uint64_t mesh_grid_peer_phases_sent = 0;
    std::uint64_t mesh_transport_source_peer_id = 0;
    std::uint64_t mesh_transport_event_counter = 0;
    std::uint64_t mesh_transport_grid_revision = 0;
    jam2::EngineTransportAction mesh_transport_action = jam2::EngineTransportAction::None;
    std::uint64_t mesh_leader_audio_source_peer_id = 0;
    std::uint64_t mesh_leader_audio_injected_packets = 0;
    std::uint64_t mesh_transport_source_frame = 0;
    std::uint64_t mesh_transport_requested_target_frame = 0;
    std::uint64_t mesh_transport_applied_target_frame = 0;
    std::uint64_t mesh_compensation_stale_events = 0;
    bool mesh_compensation_was_stale = false;
    std::uint64_t mesh_compensation_clamp_events = 0;
    bool mesh_compensation_was_clamped = false;
    std::uint64_t mesh_compensation_average_latency_frames = 0;
    std::uint64_t mesh_compensation_peer_count = 0;
    bool timed_stream_audio_detached = false;
    bool capture_deadline_override = audio.engine != nullptr;
    const std::uint64_t capture_origin_frame = audio.engine != nullptr
        ? audio.engine->snapshot().network_capture_epoch_frame : 0;
    jam2::NetworkCapturePacketPacer capture_packet_pacer(
        attached_audio_pacing,
        static_cast<std::size_t>(options.frame_size));
    std::int64_t mesh_grid_base_offset_frames = 0;
    std::int64_t mesh_grid_target_offset_frames = 0;
    bool mesh_grid_target_valid = false;
    jam2::metronome::AuthorityPhaseTracker grid_phase_tracker;
    std::uint64_t grid_phase_authority = 0, grid_phase_epoch = 0;
    const jam2::metronome::AuthorityPhaseTrackingConfig grid_phase_tracking_config{
        options.sample_rate,
        std::max<std::uint64_t>(static_cast<std::uint64_t>(options.sample_rate+199)/200,
            2ULL*static_cast<std::uint64_t>(std::max(0L,options.audio_buffer_size))),
        1000};
    std::uint64_t mesh_grid_last_update_us = 0;
    std::uint64_t mesh_compensation_last_observation_us = 0;
    std::uint64_t next_peer_liveness_check_us = start_time;
    jam2::NetworkPlaybackTimelineSnapshot mesh_playback_timeline;

    auto grid_mapping_error_frames = [&]() noexcept {
        return mesh_grid_target_valid
            ? mesh_grid_target_offset_frames -
                commands.state.metronome_render_offset_frames.load(
                    std::memory_order_relaxed)
            : 0LL;
    };
    auto transport_grid_ready = [&]() noexcept {
        if (!runtime_host.transport_clock_available.load(std::memory_order_acquire)) return false;
        if (!commands.state.metronome_epoch_valid.load(
                std::memory_order_relaxed)) {
            return false;
        }
        if (commands.state.metronome_mode.load(std::memory_order_relaxed) !=
                metronome_mode_id(MetronomeMode::SharedGrid) ||
            authority.localIsGridAuthority()) {
            return true;
        }
        if (!mesh_grid_target_valid) {
            return false;
        }
        const std::int64_t error = grid_mapping_error_frames();
        const std::uint64_t magnitude = error >= 0
            ? static_cast<std::uint64_t>(error)
            : static_cast<std::uint64_t>(-(error + 1)) + 1ULL;
        return magnitude <=
            2ULL * static_cast<std::uint64_t>(options.frame_size);
    };

    auto grid_run_state_from_runtime = [&]() {
        return jam2::GridRunState::Running;
    };
    auto choose_safe_local_epoch = [&]() {
        std::uint64_t max_rtt_us = 0;
        for (const auto& entry : peers) {
            max_rtt_us = std::max(
                max_rtt_us,
                network_session.peerStream(entry.second.peer_id).stats().rtt_min_us);
        }
        const std::uint64_t rtt_frames = max_rtt_us *
            static_cast<std::uint64_t>(options.sample_rate) / 1000000ULL;
        const std::uint64_t lead_frames = std::clamp(
            rtt_frames + static_cast<std::uint64_t>(options.sample_rate) / 5ULL,
            static_cast<std::uint64_t>(options.sample_rate) / 10ULL,
            static_cast<std::uint64_t>(options.sample_rate) / 2ULL);
        // Only a timing-rate reset (BPM or tempo-pulse) reaches this path.
        // Use bounded lead time so all peers can stop dependants and map the
        // replacement epoch before it begins.
        return current_engine_frame(audio.engine.get()) + lead_frames;
    };
    auto apply_grid_publisher_role = [&]() {
        const auto& grid = authority.grid();
        const bool local_authority = authority.localIsGridAuthority();
        const bool leader_audio_active =
            grid.mode == metronome_mode_id(MetronomeMode::LeaderAudio) &&
            commands.state.metronome.load(std::memory_order_relaxed);
        commands.state.leader_audio_local_click.store(
            local_authority && leader_audio_active,
            std::memory_order_relaxed);
        mesh_leader_audio_source_peer_id = leader_audio_active
            ? grid.authority_peer_id
            : 0;
    };
    auto activate_local_grid = [&]() {
        const std::uint64_t packet_frame = current_engine_frame(audio.engine.get());
        const std::uint64_t epoch = choose_safe_local_epoch();
        if (!authority.activateLocalGrid(epoch, packet_frame)) {
            return false;
        }
        const auto& grid = authority.grid();
        commands.state.metronome_mode.store(grid.mode, std::memory_order_relaxed);
        commands.state.metronome_epoch_sample_time.store(epoch, std::memory_order_relaxed);
        commands.state.metronome_epoch_valid.store(true, std::memory_order_relaxed);
        commands.state.metronome_render_offset_frames.store(0, std::memory_order_relaxed);
        mesh_grid_base_offset_frames = 0;
        commands.state.metronome_revision.store(grid.revision, std::memory_order_relaxed);
        mesh_grid_target_valid = false;
        apply_grid_publisher_role();
        return true;
    };
    auto apply_ordered_grid = [&](bool reset_epoch) {
        if (reset_epoch) {
            // Updating click timing does not cancel the independently playing WAV.
            // Existing recording isolation guards timing edits at the control boundary.
            // An ordered epoch reset is a barrier.  A non-authority must not
            // keep rendering against its previous locally-mapped epoch while
            // it waits for the authority's first state packet.  The authority
            // immediately activates a fresh epoch below; listeners remain
            // invalid until align_to_authority_clock() maps that packet.
            commands.state.metronome_epoch_sample_time.store(
                0, std::memory_order_relaxed);
            commands.state.metronome_epoch_valid.store(
                false, std::memory_order_relaxed);
            commands.state.metronome_render_offset_frames.store(
                0, std::memory_order_relaxed);
            mesh_grid_base_offset_frames = 0;
        }
        commands.state.metronome_revision.store(
            authority.grid().revision, std::memory_order_relaxed);
        mesh_grid_target_valid = false;
        if (authority.localIsGridAuthority()) {
            if (authority.grid().authority_epoch_frame == 0 ||
                !commands.state.metronome_epoch_valid.load(std::memory_order_relaxed)) {
                (void)activate_local_grid();
            } else {
                commands.state.metronome_mode.store(
                    authority.grid().mode, std::memory_order_relaxed);
                apply_grid_publisher_role();
            }
        } else {
            apply_grid_publisher_role();
        }
    };
    auto clear_departed_grid_publisher = [&]() {
        // Keep the locally mapped epoch alive while authority is reassigned.
        // The shared clock and its already-scheduled transports do not stop
        // merely because its publisher left.  Leader audio does stop, rather
        // than silently selecting a different peer's click.
        if (commands.state.metronome_mode.load(std::memory_order_relaxed) ==
            metronome_mode_id(MetronomeMode::LeaderAudio)) {
            commands.state.metronome.store(false, std::memory_order_relaxed);
        }
        commands.state.leader_audio_local_click.store(false, std::memory_order_relaxed);
        mesh_leader_audio_source_peer_id = 0;
        pending_local_grid_proposal.reset();
        mesh_grid_last_update_us = 0;
        mesh_compensation_last_observation_us = 0;
        mesh_compensation_average_latency_frames = 0;
        mesh_compensation_peer_count = 0;
        mesh_compensation_was_clamped = false;
    };
    auto reassign_grid_publisher_after_departure = [&] (
        std::uint64_t departed_peer_id) {
        const jam2::GridProposal proposal{
            local_peer_id.value,
            runtime_host.nextGridRequestId(),
            jam2::GridRunState::Running,
            static_cast<std::uint8_t>(
                commands.state.metronome_mode.load(std::memory_order_relaxed)),
            false,
            false,
        };
        if (authority.localIsBootstrapCoordinator()) {
            if (const auto ordered = authority.orderGridProposal(proposal)) {
                pending_local_grid_proposal.reset();
                const bool mappedEpochValid = commands.state.metronome_epoch_valid.load(
                    std::memory_order_relaxed);
                if (authority.localIsGridAuthority() && mappedEpochValid) {
                    (void)authority.activateLocalGrid(
                        commands.state.metronome_epoch_sample_time.load(
                            std::memory_order_relaxed),
                        current_engine_frame(audio.engine.get()));
                }
                apply_ordered_grid(!mappedEpochValid);
                next_grid_assignment_send_us = 0;
                return;
            }
        } else if (authority.bootstrapCoordinatorPeerId() != departed_peer_id) {
            pending_local_grid_proposal = proposal;
            next_grid_proposal_send_us = 0;
            return;
        }
        apply_grid_publisher_role();
    };
    auto align_to_authority_clock = [&](const MetronomePayload& metronome,
                                        std::uint64_t authority_packet_frame,
                                        const jam2::PeerStream& stream) {
        if (stream.stats().rtt_min_us == 0 || audio.engine == nullptr) {
            return false;

        }
        const std::uint64_t one_way_frames = stream.stats().rtt_min_us *
            static_cast<std::uint64_t>(options.sample_rate) / 2000000ULL;
        if (authority_packet_frame >
            (std::numeric_limits<std::uint64_t>::max)() - one_way_frames) {
            return false;
        }
        const std::uint64_t projected = authority_packet_frame + one_way_frames;
        const auto mapping = jam2::metronome::map_authority_clock(
            metronome.epoch_sample_time,
            projected,
            current_engine_frame(audio.engine.get()));
        if (!mapping.valid) {
            return false;
        }
        commands.state.metronome_epoch_sample_time.store(
            mapping.epoch_sample_time,
            std::memory_order_relaxed);
        commands.state.metronome_epoch_valid.store(true, std::memory_order_relaxed);
        commands.state.metronome_render_offset_frames.store(
            mapping.render_offset_frames,
            std::memory_order_relaxed);
        mesh_grid_base_offset_frames = mapping.render_offset_frames;
        mesh_grid_target_offset_frames = mapping.render_offset_frames;
        mesh_grid_target_valid = true;
        grid_phase_tracker.reset();
        return true;
    };

    commands.state.metronome_epoch_sample_time.store(0, std::memory_order_relaxed);
    commands.state.metronome_epoch_valid.store(false, std::memory_order_relaxed);

    commands.state.leader_audio_local_click.store(false, std::memory_order_relaxed);
    if (authority.localIsBootstrapCoordinator()) {
        if (authority.orderGridProposal({
                local_peer_id.value,
                runtime_host.nextGridRequestId(),
                grid_run_state_from_runtime(),
                static_cast<std::uint8_t>(
                    commands.state.metronome_mode.load(std::memory_order_relaxed)),
                false,
                false,
            })) {
            (void)activate_local_grid();
        }
    }

    AudioPacketStats retired_peer_stats;
    auto aggregate_stats = [&]() {
        AudioPacketStats stats = retired_peer_stats;
        mesh_send_loop_diagnostics.applyTo(stats);
        stats.telemetry_service_samples = mesh_telemetry_samples;
        stats.telemetry_service_sum_us = mesh_telemetry_sum_us;
        stats.telemetry_service_max_us = mesh_telemetry_max_us;
        stats.os_scheduling = os_priority_scope.status();
        stats.local_peer_id = network_session.localPeerId().value;
        switch (network_session.bootstrapRole()) {
        case jam2::SessionBootstrapRole::Creator: stats.bootstrap_role = "creator"; break;
        case jam2::SessionBootstrapRole::Joiner: stats.bootstrap_role = "joiner"; break;
        }
        stats.session_protocol_version = network_session.contract().protocol_version;
        stats.session_audio_format = jam2::protocol::audio_format_text(options.network_audio_format);
        stats.session_sample_rate = network_session.contract().sample_rate;
        stats.session_frames_per_packet = network_session.contract().frames_per_packet;
        stats.network_peer_count = network_session.peerCount();
        if (peers.size() == 1) {
            stats.remote_peer_id = peers.begin()->second.peer_id.value;
        } else if (peers.empty()) {
            stats.remote_peer_id = last_single_remote_peer_id;
        }
        const auto& grid = authority.grid();
        const auto& authority_stats = authority.stats();
        stats.bootstrap_coordinator_peer_id = authority.bootstrapCoordinatorPeerId();
        stats.arrangement_authority_peer_id = authority.arrangementAuthorityPeerId();
        stats.grid_authority_peer_id = grid.authority_peer_id;
        stats.grid_revision = grid.revision;
        stats.grid_run_state = static_cast<std::uint64_t>(grid.run_state);
        stats.grid_mode = grid.mode;
        stats.grid_authority_epoch_frame = grid.authority_epoch_frame;
        stats.grid_mapped_epoch_frame =
            commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed);
        stats.grid_authority_packet_frame = grid.authority_packet_frame;
        stats.grid_proposals_accepted = authority_stats.grid_proposals_accepted;
        stats.grid_proposals_rejected = authority_stats.grid_proposals_rejected;
        stats.grid_assignments_accepted = authority_stats.grid_assignments_accepted;
        stats.grid_assignments_rejected = authority_stats.grid_assignments_rejected;
        stats.grid_authority_states_accepted = authority_stats.grid_authority_states_accepted;
        stats.grid_authority_states_rejected = authority_stats.grid_authority_states_rejected;
        stats.grid_authority_missing_events = authority_stats.grid_authority_missing_events;
        stats.transport_events_accepted = authority_stats.transport_events_accepted;
        stats.transport_events_rejected = authority_stats.transport_events_rejected;
        stats.grid_proposals_sent = mesh_grid_proposals_sent;
        stats.grid_assignments_sent = mesh_grid_assignments_sent;
        stats.grid_authority_states_sent = mesh_grid_authority_states_sent;
        stats.metronome_sent = mesh_grid_authority_states_sent + mesh_grid_peer_phases_sent;
        stats.metronome_received = authority_stats.grid_authority_states_accepted;
        stats.grid_mapping_error_frames = mesh_grid_target_valid
            ? mesh_grid_target_offset_frames -
                commands.state.metronome_render_offset_frames.load(std::memory_order_relaxed)
            : 0;
        const auto& phase_stats=grid_phase_tracker.stats();
        stats.grid_phase_accepted=phase_stats.accepted;
        stats.grid_phase_delayed=phase_stats.delayed;
        stats.grid_phase_reordered=phase_stats.reordered;
        stats.grid_phase_raw_error_frames=phase_stats.raw_offset_frames-
            commands.state.metronome_render_offset_frames.load(std::memory_order_relaxed);
        stats.grid_phase_tolerance_frames=grid_phase_tracking_config.tolerance_frames;
        stats.grid_phase_maximum_drift_ppm=grid_phase_tracking_config.maximum_relative_drift_ppm;
        stats.grid_phase_last_accepted_age_us=phase_stats.last_accepted_us
            ? jam2::monotonic_us()-phase_stats.last_accepted_us : 0;
        stats.transport_source_peer_id = mesh_transport_source_peer_id;
        stats.transport_event_counter = mesh_transport_event_counter;
        stats.transport_grid_revision = mesh_transport_grid_revision;
        stats.transport_action = static_cast<std::uint64_t>(mesh_transport_action);
        stats.leader_audio_source_peer_id = mesh_leader_audio_source_peer_id;
        stats.leader_audio_injected_packets = mesh_leader_audio_injected_packets;
        stats.transport_source_frame = mesh_transport_source_frame;
        stats.transport_requested_target_frame = mesh_transport_requested_target_frame;
        stats.transport_applied_target_frame = mesh_transport_applied_target_frame;
        stats.metronome_compensation_stale_events = mesh_compensation_stale_events;
        stats.metronome_compensation_clamp_events = mesh_compensation_clamp_events;
        stats.final_metronome_enabled = commands.state.metronome.load(std::memory_order_relaxed);
        stats.final_bpm = commands.state.bpm.load(std::memory_order_relaxed);
        stats.final_metronome_level = gain_from_ppm(
            commands.state.metronome_level_ppm.load(std::memory_order_relaxed));
        stats.final_remote_level = gain_from_ppm(
            commands.state.remote_level_ppm.load(std::memory_order_relaxed));
        stats.final_send_level = gain_from_ppm(
            commands.state.send_level_ppm.load(std::memory_order_relaxed));
        stats.final_local_monitor_enabled =
            commands.state.local_monitor.load(std::memory_order_relaxed);
        stats.final_local_monitor_level = gain_from_ppm(
            commands.state.local_monitor_level_ppm.load(std::memory_order_relaxed));
        stats.startup_drained_packets = static_cast<std::uint64_t>(drained_startup_packets);
        stats.sample_time_playout_enabled = true;
        stats.playout_delay_frames = playout_delay_frames;
        stats.jitter_buffer_enabled = playout_delay_frames > 0;
        stats.jitter_buffer_target_frames = playout_delay_frames;
        stats.jitter_buffer_max_frames = static_cast<std::uint64_t>(options.jitter_buffer_max_frames);
        stats.udp_work_budget_yields = mesh_work_budget_yields;
        stats.udp_receive_batch_max = mesh_receive_batch_max;
        stats.ping_reply_turnaround_min_us = mesh_ping_reply_turnaround_min_us;
        stats.ping_reply_turnaround_sum_us = mesh_ping_reply_turnaround_sum_us;
        stats.ping_reply_turnaround_max_us = mesh_ping_reply_turnaround_max_us;
        stats.ping_reply_turnaround_samples = mesh_ping_reply_turnaround_samples;
        stats.pre_receive_work_min_us = mesh_pre_receive_work_min_us;
        stats.pre_receive_work_sum_us = mesh_pre_receive_work_sum_us;
        stats.pre_receive_work_max_us = mesh_pre_receive_work_max_us;
        stats.pre_receive_work_samples = mesh_pre_receive_work_samples;
        stats.pre_receive_advance_sum_us = mesh_pre_receive_advance_sum_us;
        stats.pre_receive_advance_max_us = mesh_pre_receive_advance_max_us;
        stats.pre_receive_maintenance_sum_us = mesh_pre_receive_maintenance_sum_us;
        stats.pre_receive_maintenance_max_us = mesh_pre_receive_maintenance_max_us;
        stats.pre_receive_send_sum_us = mesh_pre_receive_send_sum_us;
        stats.pre_receive_send_max_us = mesh_pre_receive_send_max_us;
        stats.pre_receive_peak_advance_us = mesh_pre_receive_peak_advance_us;
        stats.pre_receive_peak_maintenance_us = mesh_pre_receive_peak_maintenance_us;
        stats.pre_receive_peak_send_us = mesh_pre_receive_peak_send_us;
        stats.capture_ready_wake_signals = capture_ready_wake.signalCount();
        stats.capture_ready_wake_consumptions = capture_ready_wake.consumptionCount();
        stats.capture_ready_dispatch_min_us = mesh_capture_ready_dispatch_min_us;
        stats.capture_ready_dispatch_sum_us = mesh_capture_ready_dispatch_sum_us;
        stats.capture_ready_dispatch_max_us = mesh_capture_ready_dispatch_max_us;
        stats.capture_ready_dispatch_samples = mesh_capture_ready_dispatch_samples;
        stats.capture_clock_packet_pacing_active =
            attached_audio_pacing == jam2::NetworkAudioPacing::CaptureClock;
        mesh_receive_loop_diagnostics.applyTo(stats);
        for (const auto& entry : peers) {
            const auto& peer = entry.second;
            stats.recv_packets += peer.recv_packets;
            stats.recv_bytes += peer.recv_bytes;
            stats.ignored_packets += peer.ignored_packets;
            stats.udp_parse.add(peer.udp_parse);
            stats.sent_pings += peer.sent_pings;
            stats.sent_pongs += peer.sent_pongs;
            stats.recv_pongs += peer.recv_pongs;
            if (const auto* send = network_session.peerSendStats(peer.peer_id)) {
                stats.sent_packets += send->audio_sent_packets;
                stats.sent_bytes += send->audio_sent_bytes;
                stats.udp_send_would_block_drops += send->would_block_drops;
                stats.udp_send_no_buffer_drops += send->no_buffer_drops;
                stats.udp_send_unreachable_errors += send->unreachable_errors;
                stats.udp_send_refused_errors += send->refused_errors;
                stats.udp_send_fatal_errors += send->fatal_errors;
                stats.udp_send_path_reprobe_transitions += send->path_reprobe_transitions;
                stats.udp_send_consecutive_path_errors_max = std::max<std::uint64_t>(
                    stats.udp_send_consecutive_path_errors_max,
                    send->consecutive_path_errors);
            }
            const auto& stream_stats = network_session.peerStream(peer.peer_id).stats();
            add_peer_stream_stats(stats, stream_stats);
            if (const auto* mix = network_session.peerMixStats(peer.peer_id)) {
                stats.peer_playback_queue_current_frames = std::max(
                    stats.peer_playback_queue_current_frames,
                    mix->queue_depth_frames);
                stats.peer_playback_queue_high_water_frames = std::max(
                    stats.peer_playback_queue_high_water_frames,
                    mix->queue_high_water_frames);
                stats.peer_playback_path_current_frames = std::max(
                    stats.peer_playback_path_current_frames,
                    mix->queue_depth_frames + stream_stats.jitter_buffer_depth_frames);
            }
        }
        const auto pattern = metronome_pattern_from_runtime(commands.state);
        const std::uint64_t beat_frames = jam2::metronome::step_interval_samples(
            static_cast<double>(options.sample_rate),
            pattern.bpm,
            pattern.division,
            pattern.tempo_pulse_units) *
            static_cast<std::uint64_t>(std::max(1, pattern.division));
        const bool epoch_valid = commands.state.metronome_epoch_valid.load(std::memory_order_relaxed);
        const std::uint64_t mapped_epoch =
            commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed);
        stats.metronome_epoch_sample_time = mapped_epoch;
        if (epoch_valid && beat_frames > 0 && grid.run_state == jam2::GridRunState::Running) {
            const std::uint64_t local_frame = jam2::transport_musical_frame_from_raw(
                current_engine_frame(audio.engine.get()),
                commands.state.metronome_render_offset_frames.load(std::memory_order_relaxed));
            stats.local_metronome_beat = local_frame >= mapped_epoch
                ? (local_frame - mapped_epoch) / beat_frames
                : 0ULL;
            if (authority.localIsGridAuthority()) {
                stats.remote_metronome_beat = stats.local_metronome_beat;
                stats.metronome_alignment_valid = true;
            } else {
                for (const auto& entry : peers) {
                    const auto& peer = entry.second;
                    if (peer.peer_id.value != grid.authority_peer_id) {
                        continue;
                    }
                    const auto& peer_stats = network_session.peerStream(peer.peer_id).stats();
                    if (peer_stats.last_received_sample_time >= grid.authority_epoch_frame) {
                        stats.remote_metronome_beat =
                            (peer_stats.last_received_sample_time - grid.authority_epoch_frame) / beat_frames;
                        const std::uint64_t difference = stats.local_metronome_beat > stats.remote_metronome_beat
                            ? stats.local_metronome_beat - stats.remote_metronome_beat
                            : stats.remote_metronome_beat - stats.local_metronome_beat;
                        stats.metronome_alignment_valid = difference <= 1ULL;
                    }
                    break;
                }
            }
        }
        stats.metronome_compensation_offset_frames =
            commands.state.metronome_render_offset_frames.load(std::memory_order_relaxed);
        stats.metronome_compensation_target_frames = mesh_grid_target_valid
            ? mesh_grid_target_offset_frames
            : stats.metronome_compensation_offset_frames;
        stats.metronome_compensation_base_frames = mesh_grid_base_offset_frames;
        stats.metronome_compensation_average_latency_frames =
            mesh_compensation_average_latency_frames;
        stats.metronome_compensation_peer_count = mesh_compensation_peer_count;
        stats.metronome_compensation_active =
            commands.state.metronome_mode.load(std::memory_order_relaxed) ==
                metronome_mode_id(MetronomeMode::ListenerCompensated) &&
            epoch_valid && mesh_grid_target_valid && mesh_compensation_peer_count > 0;
        copy_peer_mixer_stats(stats, network_session.mixStats());
        stats.udp_work_budget_yields += network_session.mixStats().work_budget_yields;
        return stats;
    };

    auto print_mesh_stats = [&](std::uint64_t now_us, const CsvStatsLog::AudioSnapshot* provided_audio_snapshot = nullptr) {
        const std::uint64_t elapsed_ms = (now_us - start_time) / 1000ULL;
        const AudioPacketStats stats = aggregate_stats();
        CsvStatsLog::AudioSnapshot current_audio_snapshot;
        if (provided_audio_snapshot == nullptr) {
            current_audio_snapshot = make_audio_snapshot(audio.engine.get());
            provided_audio_snapshot = &current_audio_snapshot;
        }
        const auto& audio_snapshot = *provided_audio_snapshot;
        const auto engine_snapshot = audio.engine ? audio.engine->snapshot() : jam2::EngineSnapshot{};
        {
            std::cout << "mesh_stats elapsed_ms=" << elapsed_ms
                      << " peer_count=" << peers.size()
                      << " metronome=" << (commands.state.metronome.load(std::memory_order_relaxed) ? "on" : "off")
                      << " bpm=" << commands.state.bpm.load(std::memory_order_relaxed)
                      << " metronome_beats_per_bar=" << commands.state.metronome_beats_per_bar.load(std::memory_order_relaxed)
                      << " metronome_division=" << commands.state.metronome_division.load(std::memory_order_relaxed)
                      << " metronome_beat_unit=" << commands.state.metronome_beat_unit.load(std::memory_order_relaxed)
                      << " metronome_tempo_pulse_units=" << commands.state.metronome_tempo_pulse_units.load(std::memory_order_relaxed)
                      << " metronome_epoch_sample_frame=" << commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed)
                      << " engine_frame=" << engine_snapshot.engine_frame
                      << " metronome_render_offset_frames=" << commands.state.metronome_render_offset_frames.load(std::memory_order_relaxed)
                      << " audio_sample_rate=" << options.sample_rate
                      << " sent_packets=" << stats.sent_packets
                      << " recv_packets=" << stats.recv_packets
                      << " sequence_lost=" << stats.sequence.lost
                      << " sequence_loss_percent=" << sequence_loss_percent(stats)
                      << " jitter_avg_ms=" << avg_us_to_ms(stats.jitter_sum_us, stats.jitter_samples)
                      << " rtt_avg_ms=" << rtt_avg_ms(stats)
                      << " active_peers=" << stats.network_active_peer_count
                      << " mix_released_slots=" << stats.mix_released_slots
                      << " mix_deadline_slots=" << stats.mix_deadline_slots
                      << " mix_missing_peer_frames=" << stats.mix_missing_peer_frames
                      << " mix_capacity_drops=" << stats.mix_capacity_drops
                      << " playback_ring_readable_ms=" << frames_to_ms(audio_snapshot.playback_ring_readable, options.sample_rate)
                      << " remote_peak=" << audio_snapshot.remote_peak
                      << " output_peak=" << audio_snapshot.output_peak << "\n";
            for (const auto& entry : peers) {
                const auto& peer = entry.second;
                const auto& peer_stats = network_session.peerStream(peer.peer_id).stats();
                const auto* mix_stats = network_session.peerMixStats(peer.peer_id);
                const auto* descriptor = network_session.peer(peer.peer_id);
                const auto* send_stats = network_session.peerSendStats(peer.peer_id);
                std::cout << "mesh_peer endpoint="
                          << (descriptor != nullptr
                                  ? jam2::endpoint_to_string(jam2::format_udp_endpoint(descriptor->endpoint))
                                  : std::string("removed"))
                          << " peer_id=" << peer.peer_id.value
                          << " endpoint_proof_state=" << endpoint_proof_name(peer_endpoint_state(peer.peer_id))
                          << " endpoint_proof_attempts=" << peer.proof_attempts
                          << " endpoint_proof_attempt_limit=" << endpoint_proof_attempt_limit
                          << " endpoint_proof_successes=" << peer.proof_successes
                          << " endpoint_proof_failures=" << peer.proof_failures
                          << " endpoint_unverified_drops=" << peer.proof_unverified_drops
                          << " endpoint_unmatched_pongs=" << peer.proof_unmatched_pongs
                          << " endpoint_challenge_overwrites=" << peer.proof_challenge_overwrites
                          << " endpoint_hellos_sent=" << peer.sent_hellos
                          << " endpoint_hello_acks_sent=" << peer.sent_hello_acks
                          << " endpoint_hello_acks_received=" << peer.recv_hello_acks
                          << " endpoint_rebinds=" << peer.endpoint_rebinds
                          << " endpoint_liveness_reprobes=" << peer.liveness_reprobes
                          << " endpoint_control_reprobes=" << peer.control_reprobes
                          << " transport_grid_deferrals=" << peer.transport_grid_deferrals
                          << " transport_countdown_missed_packets="
                          << peer.transport_countdown_missed_packets
                          << " endpoint_authenticated_receive_age_ms="
                          << (peer.last_authenticated_receive_us > 0 &&
                                  now_us >= peer.last_authenticated_receive_us
                              ? (now_us - peer.last_authenticated_receive_us) / 1000ULL
                              : 0ULL)
                          << " udp_send_would_block=" << (send_stats != nullptr ? send_stats->would_block_drops : 0ULL)
                          << " udp_send_no_buffer=" << (send_stats != nullptr ? send_stats->no_buffer_drops : 0ULL)
                          << " udp_send_unreachable=" << (send_stats != nullptr ? send_stats->unreachable_errors : 0ULL)
                          << " udp_send_refused=" << (send_stats != nullptr ? send_stats->refused_errors : 0ULL)
                          << " udp_send_reprobes=" << (send_stats != nullptr ? send_stats->path_reprobe_transitions : 0ULL)
                          << " udp_send_last_error=" << (send_stats != nullptr ? send_stats->last_error_code : 0)
                          << " sent_packets=" <<
                                (send_stats != nullptr ? send_stats->audio_sent_packets : 0ULL)
                          << " recv_packets=" << peer.recv_packets
                          << " ignored_packets=" << peer.ignored_packets
                          << " sequence_lost=" << peer_stats.sequence.lost
                          << " sequence_duplicate=" << peer_stats.sequence.duplicate
                          << " sequence_out_of_order=" << peer_stats.sequence.out_of_order
                          << " sequence_late=" << peer_stats.sequence.late
                          << " drift_ppm=" << peer_stats.drift_ppm
                          << " local_device_drift_ppm=" << peer_stats.local_device_drift_ppm
                          << " relative_drift_ppm=" << peer_stats.relative_drift_ppm
                          << " audio_suspended=" << peer_stats.audio_suspended
                          << " audio_inactivity_timeout_us=" << network_session.peerStream(peer.peer_id).config().audio_inactivity_timeout_us
                          << " audio_suspensions=" << peer_stats.audio_suspensions
                          << " audio_timeline_rebases=" << peer_stats.audio_timeline_rebases
                          << " sample_time_forward_resyncs=" << peer_stats.sample_time_forward_resyncs
                          << " missing_audio_frames_retired=" << peer_stats.missing_audio_frames_retired
                          << " device_clock_valid=" << network_session.deviceClockStats().valid
                          << " device_clock_raw_ppm=" << network_session.deviceClockStats().raw_ppm
                          << " device_clock_observations=" << network_session.deviceClockStats().observations
                          << " device_clock_resets=" << network_session.deviceClockStats().resets
                          << " device_clock_rejected_observations=" << network_session.deviceClockStats().rejected_observations
                          << " resampler_ratio=" << peer_stats.resampler_ratio
                          << " mix_queue_depth_frames=" << (mix_stats != nullptr ? mix_stats->queue_depth_frames : 0ULL)
                          << " mix_queue_high_water_frames=" << (mix_stats != nullptr ? mix_stats->queue_high_water_frames : 0ULL)
                          << " mix_late_after_release_frames=" << (mix_stats != nullptr ? mix_stats->late_after_release_frames : 0ULL)
                          << "\n";
            }
        }
    };

    auto publish_operational_snapshot = [&]() {
        if (!runtime_host.network_snapshot) {
            return;
        }
        Jam2NetworkOperationalSnapshot snapshot;
        snapshot.contract = network_session.contract();
        snapshot.bootstrap_role = network_session.bootstrapRole();
        snapshot.bootstrap_state = network_session.bootstrapState();
        snapshot.local_peer_id = network_session.localPeerId().value;
        snapshot.metronome_compensation = {
            options.metronome_compensation_max_ms,
            options.metronome_compensation_smoothing_ms,
            options.metronome_compensation_deadband_ms,
            options.metronome_compensation_slew_ms_per_sec,
        };
        snapshot.transport_grid_ready = transport_grid_ready();
        snapshot.grid_mapping_error_frames = grid_mapping_error_frames();
        snapshot.transport_recovery_pending = (pending_transport.pending() != nullptr);
        snapshot.transport_recoveries = recovered_transports;
        snapshot.transport_recovery_source_frame = recovered_source_frame;
        snapshot.transport_recovery_retry_us = transport_recovery_retry_us;
        snapshot.grid_authority_beacon_interval_us = authority_beacons.intervalUs();
        snapshot.grid_authority_beacon_batches = mesh_grid_authority_states_sent;
        snapshot.grid_authority_beacon_packets = mesh_grid_authority_packets_sent;
        snapshot.grid_authority_phase_freshness_us = options.datagram_transport ? authority_beacons.phaseFreshnessUs() : 500000;
        snapshot.grid_authority_phase_fresh = authority.localIsGridAuthority();
        snapshot.grid_assignment_reliable = bool(options.datagram_transport);
        snapshot.grid_assignment_revision = authority.grid().revision;
        snapshot.grid_assignment_packets = grid_assignment_packets;
        snapshot.grid_assignment_retries = grid_assignment_retries;
        snapshot.grid_assignment_acks_sent = grid_assignment_acks_sent;
        snapshot.grid_assignment_acks_received = grid_assignment_acks_received;
        snapshot.grid_assignment_invalid_acks = grid_assignment_invalid_acks;
        snapshot.grid_assignment_deferred = grid_assignment_deferred;
        snapshot.grid_assignment_recovery_requests = grid_recovery_requests_sent;
        snapshot.grid_assignment_recovery_pending = pending_grid_recovery.has_value();
        snapshot.grid_assignment_recovery_retry_us = options.datagram_transport ? kGridRecoveryRetryUs : 0;
        if (options.datagram_transport) {
            snapshot.grid_assignment_retry_initial_us = jam2::GridAssignmentDelivery::kInitialRetryUs;
            snapshot.grid_assignment_retry_max_us = jam2::GridAssignmentDelivery::kMaximumRetryUs;
            if (authority.localIsBootstrapCoordinator()) {
                for (const auto& [id, peer] : peers) {
                    if (peer_endpoint_state(peer.peer_id) != jam2::PeerEndpointState::Active) continue;
                    if (peer.grid_delivery.revision() == authority.grid().revision && peer.grid_delivery.applied())
                        ++snapshot.grid_assignment_applied_peers;
                    else ++snapshot.grid_assignment_pending_peers;
                }
            }
        }
        const std::uint64_t snapshot_time_us = jam2::monotonic_us();
        snapshot.peers.reserve(peers.size());
        for (const auto& entry : peers) {
            const auto& peer = entry.second;
            if (peer.peer_id.value == authority.grid().authority_peer_id) {
                const auto phase_time=options.datagram_transport && authority.grid().mode==metronome_mode_id(MetronomeMode::SharedGrid)
                    ? grid_phase_tracker.stats().last_accepted_us : peer.listener_phase_received_us;
                if (phase_time && snapshot_time_us >= phase_time)
                    snapshot.grid_authority_phase_age_us = snapshot_time_us - phase_time;
                snapshot.grid_authority_phase_fresh = options.datagram_transport
                    ? authority_beacons.phaseFresh(snapshot_time_us, phase_time)
                    : phase_time && snapshot_time_us >= phase_time && snapshot_time_us - phase_time <= 500000;
            }
            const auto* descriptor = network_session.peer(peer.peer_id);
            if (descriptor == nullptr) {
                continue;
            }
            const auto* mix_stats = network_session.peerMixStats(peer.peer_id);
            const int gain_ppm = mix_stats != nullptr ? mix_stats->gain_ppm : 1000000;
            const double gain_db = gain_ppm <= 0
                ? -60.0
                : std::clamp(
                    20.0 * std::log10(static_cast<double>(gain_ppm) / 1000000.0),
                    -60.0,
                    12.0);
            snapshot.peers.push_back({
                peer.peer_id.value,
                jam2::format_udp_endpoint(descriptor->endpoint),
                descriptor->endpoint_state,
                network_session.peerStream(peer.peer_id).stats().expected_remote_sample_time > 0,
                gain_db,
                mix_stats != nullptr ? mix_stats->recent_peak_ppm : 0,
                peer.endpoint_rebinds,
                peer.liveness_reprobes,
                peer.control_reprobes,
                peer.last_authenticated_receive_us > 0 &&
                        snapshot_time_us >= peer.last_authenticated_receive_us
                    ? (snapshot_time_us - peer.last_authenticated_receive_us) / 1000ULL
                    : 0ULL,
            });
            snapshot.peers.back().grid_assignment_revision = peer.grid_delivery.revision();
            snapshot.peers.back().grid_assignment_attempts = peer.grid_delivery.attempts();
            snapshot.peers.back().grid_assignment_applied = peer.grid_delivery.applied();
            snapshot.peers.back().transport_grid_deferrals = peer.transport_grid_deferrals;
            snapshot.peers.back().transport_countdown_missed_packets = peer.transport_countdown_missed_packets;
        }
        runtime_host.network_snapshot(snapshot);
    };

    auto publish_connection_diagnostics = [&](std::uint64_t now_us) {
        if (!options.stats_enabled || !runtime_host.connection_diagnostics) {
            return;
        }
        const auto counter_delta = [](std::uint64_t current, std::uint64_t previous) {
            return current >= previous ? current - previous : current;
        };
        ConnectionDiagnosticsSnapshot snapshot;
        snapshot.elapsed_ms = (now_us - start_time) / 1000ULL;
        snapshot.interval_ms = (now_us - diagnostics_baseline_us) / 1000ULL;
        snapshot.peers.reserve(peers.size());
        const jam2::EngineSnapshot engine = audio.engine
            ? audio.engine->snapshot()
            : jam2::EngineSnapshot{};
        const double diagnostic_sample_rate = engine.sample_rate > 0.0
            ? engine.sample_rate
            : static_cast<double>(options.sample_rate);
        std::uint64_t jitter_sum_us = 0;
        std::uint64_t jitter_samples = 0;
        std::uint64_t lost_packets = 0;
        for (const auto& entry : peers) {
            const auto& peer = entry.second;
            const auto& stats = network_session.peerStream(peer.peer_id).stats();
            DiagnosticsBaseline& previous = diagnostics_baselines[peer.peer_id.value];
            const std::uint64_t rtt_sum = counter_delta(stats.rtt_sum_us, previous.rtt_sum_us);
            const std::uint64_t rtt_samples = counter_delta(stats.rtt_samples, previous.rtt_samples);
            const std::uint64_t peer_jitter_sum =
                counter_delta(stats.jitter_sum_us, previous.jitter_sum_us);
            const std::uint64_t peer_jitter_samples =
                counter_delta(stats.jitter_samples, previous.jitter_samples);
            const std::uint64_t peer_lost =
                counter_delta(stats.sequence.lost, previous.lost_packets);
            const std::uint64_t peer_received =
                counter_delta(peer.recv_packets, previous.received_packets);
            const std::uint64_t peer_reordered_or_late = counter_delta(
                stats.sequence.out_of_order + stats.sequence.late + stats.reordered_lost,
                previous.reordered_or_late);
            const std::uint64_t peer_expected = peer_received + peer_lost;
            const double peer_rtt_ms = rtt_samples > 0
                ? static_cast<double>(rtt_sum) /
                    static_cast<double>(rtt_samples) / 1000.0
                : 0.0;
            const auto* mix = network_session.peerMixStats(peer.peer_id);
            Jam2PeerDiagnostics peer_diagnostics;
            peer_diagnostics.peer_id = peer.peer_id.value;
            peer_diagnostics.rtt_ms = peer_rtt_ms;
            peer_diagnostics.has_rtt = rtt_samples > 0;
            peer_diagnostics.jitter_average_ms = peer_jitter_samples > 0
                ? static_cast<double>(peer_jitter_sum) /
                    static_cast<double>(peer_jitter_samples) / 1000.0
                : 0.0;
            peer_diagnostics.packet_loss_percent = peer_expected > 0
                ? static_cast<double>(peer_lost) * 100.0 /
                    static_cast<double>(peer_expected)
                : 0.0;
            peer_diagnostics.reordered_or_late_packets = peer_reordered_or_late;
            peer_diagnostics.drift_ppm = stats.drift_ppm;
            peer_diagnostics.drift_valid = stats.drift_valid;
            peer_diagnostics.incoming_audio = jam2_estimate_incoming_audio_delay(
                engine.network_playback_enabled &&
                    stats.expected_remote_sample_time > 0 && mix != nullptr,
                peer_rtt_ms,
                peer_diagnostics.has_rtt,
                diagnostic_sample_rate,
                stats.jitter_buffer_depth_frames,
                mix != nullptr ? mix->queue_depth_frames : 0,
                engine.playback_ring_depth_frames,
                engine.output_latency_frames,
                engine.audio_buffer_frames);
            snapshot.peers.push_back(peer_diagnostics);
            jitter_sum_us += peer_jitter_sum;
            jitter_samples += peer_jitter_samples;
            snapshot.jitter_max_ms = std::max(
                snapshot.jitter_max_ms,
                static_cast<double>(stats.jitter_max_us) / 1000.0);
            lost_packets += peer_lost;
            snapshot.received_packets += peer_received;
            snapshot.loss_events += counter_delta(stats.sequence.loss_events, previous.loss_events);
            snapshot.loss_max_gap = std::max(snapshot.loss_max_gap, stats.sequence.loss_max_gap);
            snapshot.reordered_or_late_packets += peer_reordered_or_late;
            snapshot.missing_audio_frames += counter_delta(
                stats.missing_audio_frames_inserted, previous.missing_audio_frames);
            snapshot.late_audio_frames += counter_delta(
                stats.late_audio_frames_dropped, previous.late_audio_frames);
            snapshot.packet_gap_over_4x += counter_delta(
                stats.audio_packet_gap_over_4x_count, previous.packet_gap_over_4x);
            snapshot.packet_gap_samples += counter_delta(
                stats.audio_packet_gap_samples, previous.packet_gap_samples);
            snapshot.drift_clamped_samples += counter_delta(
                stats.drift_correction_clamped_samples, previous.drift_clamped_samples);
            snapshot.drift_abs_ppm_max = std::max(snapshot.drift_abs_ppm_max, std::abs(stats.drift_ppm));
            previous = {
                peer.recv_packets,
                stats.sequence.lost,
                stats.sequence.loss_events,
                stats.jitter_sum_us,
                stats.jitter_samples,
                stats.rtt_sum_us,
                stats.rtt_samples,
                stats.sequence.out_of_order + stats.sequence.late + stats.reordered_lost,
                stats.missing_audio_frames_inserted,
                stats.late_audio_frames_dropped,
                stats.audio_packet_gap_over_4x_count,
                stats.audio_packet_gap_samples,
                stats.drift_correction_clamped_samples,
            };
        }
        for (auto it = diagnostics_baselines.begin(); it != diagnostics_baselines.end();) {
            if (peers.find(it->first) == peers.end()) {
                it = diagnostics_baselines.erase(it);
            } else {
                ++it;
            }
        }
        snapshot.jitter_average_ms = jitter_samples > 0
            ? static_cast<double>(jitter_sum_us) / static_cast<double>(jitter_samples) / 1000.0
            : 0.0;
        const std::uint64_t expected_packets = snapshot.received_packets + lost_packets;
        snapshot.packet_loss_percent = expected_packets > 0
            ? static_cast<double>(lost_packets) * 100.0 / static_cast<double>(expected_packets)
            : 0.0;
        snapshot.output_underrun_frames = counter_delta(
            engine.playback_ring.underruns,
            diagnostics_engine_baseline.playback_ring.underruns);
        snapshot.output_underrun_events = counter_delta(
            engine.playback_ring.underrun_events,
            diagnostics_engine_baseline.playback_ring.underrun_events);
        snapshot.output_underrun_ms = options.sample_rate > 0
            ? static_cast<double>(snapshot.output_underrun_frames) * 1000.0 /
                static_cast<double>(options.sample_rate)
            : 0.0;
        snapshot.output_underrun_burst_max_ms = options.sample_rate > 0
            ? static_cast<double>(engine.playback_ring.underrun_burst_max_frames) * 1000.0 /
                static_cast<double>(options.sample_rate)
            : 0.0;
        snapshot.callback_gap_over_2x = counter_delta(
            engine.callback_timing.gap_over_2x_count,
            diagnostics_engine_baseline.callback_timing.gap_over_2x_count);
        diagnostics_engine_baseline = engine;
        diagnostics_baseline_us = now_us;
        runtime_host.connection_diagnostics(snapshot);
    };

    auto apply_membership_update = [&]() {
        auto update = runtime_host.takePeerUpdate();
        if (!update) {
            return;
        }
        try {
        std::map<std::uint64_t, jam2::ResolvedUdpEndpoint> desired;
        for (const Jam2RuntimePeer& peer : *update) {
            const jam2::ResolvedUdpEndpoint endpoint = jam2::resolve_udp_endpoint(peer.endpoint);
            const std::uint64_t peer_id = peer.peer_id;
            if (peer_id == local_peer_id.value || !desired.emplace(peer_id, endpoint).second) {
                throw std::runtime_error("embedded peer update contains a duplicate/local peer identity");
            }
        }

        std::size_t removed = 0;
        std::size_t endpoint_updates = 0;
        for (auto it = peers.begin(); it != peers.end();) {
            const std::uint64_t peer_id = it->first;
            const auto wanted = desired.find(peer_id);
            if (wanted == desired.end()) {
                const auto& retired = it->second;
                retired_peer_stats.recv_packets += retired.recv_packets;
                retired_peer_stats.recv_bytes += retired.recv_bytes;
                retired_peer_stats.ignored_packets += retired.ignored_packets;
                retired_peer_stats.udp_parse.add(retired.udp_parse);

                retired_peer_stats.sent_pings += retired.sent_pings;
                retired_peer_stats.sent_pongs += retired.sent_pongs;
                retired_peer_stats.recv_pongs += retired.recv_pongs;
                if (const auto* send = network_session.peerSendStats(retired.peer_id)) {
                    retired_peer_stats.sent_packets += send->audio_sent_packets;
                    retired_peer_stats.sent_bytes += send->audio_sent_bytes;
                    retired_peer_stats.udp_send_would_block_drops += send->would_block_drops;
                    retired_peer_stats.udp_send_no_buffer_drops += send->no_buffer_drops;
                    retired_peer_stats.udp_send_unreachable_errors += send->unreachable_errors;
                    retired_peer_stats.udp_send_refused_errors += send->refused_errors;
                    retired_peer_stats.udp_send_fatal_errors += send->fatal_errors;
                    retired_peer_stats.udp_send_path_reprobe_transitions += send->path_reprobe_transitions;
                    retired_peer_stats.udp_send_consecutive_path_errors_max = std::max<std::uint64_t>(
                        retired_peer_stats.udp_send_consecutive_path_errors_max,
                        send->consecutive_path_errors);
                }
                add_peer_stream_stats(

                    retired_peer_stats,
                    network_session.peerStream(retired.peer_id).stats());
                const bool departed_grid_authority =
                    peer_id == authority.grid().authority_peer_id;
                (void)authority.markPeerInactive(peer_id);
                if (departed_grid_authority) {
                    clear_departed_grid_publisher();
                    reassign_grid_publisher_after_departure(peer_id);
                }
                (void)network_session.removePeer(it->second.peer_id);

                it = peers.erase(it);
                ++removed;
                continue;
            }
            const auto* descriptor = network_session.peer(it->second.peer_id);
            if (descriptor == nullptr) {
                throw std::runtime_error("embedded peer registry lost its NetworkSession owner");
            }
            if (descriptor->endpoint != wanted->second) {
                if (!network_session.updatePeerEndpoint(
                        it->second.peer_id,
                        wanted->second,
                        jam2::PeerEndpointState::Candidate)) {
                    throw std::runtime_error("embedded peer endpoint update was rejected");
                }
                it->second.probe_challenges = {};
                it->second.proof_attempts = 0;
                it->second.proof_deadline_us = 0;
                it->second.next_probe_us = 0;
                it->second.last_authenticated_receive_us = 0;
                ++endpoint_updates;
            }
            ++it;
        }

        std::size_t added = 0;
        for (const auto& [peer_id, endpoint] : desired) {
            if (network_session.peer(jam2::PeerId{peer_id}) != nullptr) {
                continue;
            }
            if (!network_session.addPeer(
                    {jam2::PeerId{peer_id}, endpoint, jam2::PeerEndpointState::Candidate},
                    peer_stream_config)) {
                throw std::runtime_error("embedded peer add was rejected");
            }
            if (!peers.emplace(
                    peer_id,
                    MeshPeerState{jam2::PeerId{peer_id}}).second) {
                (void)network_session.removePeer(jam2::PeerId{peer_id});
                throw std::runtime_error("embedded peer add collided with another peer ID");
            }
            ++added;
        }
        if (peers.size() == 1) {
            last_single_remote_peer_id = peers.begin()->second.peer_id.value;
        }
        std::cout << "Embedded mesh peer update: added=" << added
                  << " removed=" << removed
                  << " endpoint_updates=" << endpoint_updates
                  << " peers=" << peers.size() << "\n";
        } catch (const std::exception& error) {
            // This runs outside the real-time callback and is intentionally
            // retained: a rejected coordinator membership update must leave a
            // useful cause in CLI/stress logs instead of only exit code 1.
            std::cout << "Embedded mesh peer update failed: " << error.what() << "\n";
            throw;
        }
    };

    auto apply_forced_reprobe = [&]() {
        if (!runtime_host.takePeerReprobe()) {
            return;
        }
        std::size_t reset = 0;
        for (auto& entry : peers) {
            reset += reset_peer_proof(entry.second, false, true) ? 1U : 0U;
        }
        const std::string line =
            "UDP proof reset after authenticated control reconnect: peers=" +
            std::to_string(reset);
        std::cout << line << '\n';
        if (runtime_host.log) runtime_host.log(line);
    };

    auto apply_pending_transport = [&](const PendingTransport& pending, MeshPeerState& peer) {
        const auto& transport = pending.transport;
        auto& peer_stream = network_session.peerStream(peer.peer_id);
        const bool track_transport =
            jam2::is_track_sync_transport_action(transport.action);
        const bool accept_track_transport = jam2::transport_sync_enabled(
            transport.action,
            runtime_host.track_sync_enabled.load(std::memory_order_acquire),
            runtime_host.recording_sync_enabled.load(std::memory_order_acquire));
        const bool recording_isolated =
            runtime_host.lane_recording_isolation_enabled.load(
                std::memory_order_acquire);
        const bool accept_during_recording = !recording_isolated;
        if (track_transport && (!accept_track_transport || !accept_during_recording)) return true;
        const bool quantized_shared_grid_action =
            commands.state.metronome_mode.load(
                std::memory_order_relaxed) ==
                    metronome_mode_id(MetronomeMode::SharedGrid) &&
            (transport.action ==
                    jam2::EngineTransportAction::TrackRestart ||
             transport.action ==
                    jam2::EngineTransportAction::RecordStart);
        const bool grid_mapping_ready =
            !quantized_shared_grid_action ||
            transport_grid_ready();
        std::optional<QuantizedSchedule> translated_schedule;
        std::uint64_t source_frame = 0;
        if (track_transport && accept_track_transport &&
            peer.recv_pongs > 0 &&
            peer_stream.stats().rtt_min_us > 0 &&
            audio.engine != nullptr &&
            grid_mapping_ready) {
            const std::uint64_t one_way_frames =
                peer_stream.stats().rtt_min_us *
                static_cast<std::uint64_t>(options.sample_rate) /
                2000000ULL;
            const std::uint64_t receiver_now =
                current_engine_frame(audio.engine.get());
            const auto translated_sender_frame =
                [&](std::uint64_t sender_frame) noexcept {
                    if (sender_frame >= pending.sender_frame) {
                        const auto lead = sender_frame - pending.sender_frame;
                        if (lead >= one_way_frames) {
                            const auto remaining = lead - one_way_frames;
                            const auto maximum = (std::numeric_limits<std::uint64_t>::max)();
                            return remaining > maximum - pending.receiver_frame ? maximum : pending.receiver_frame + remaining;
                        }
                        const auto elapsed = one_way_frames - lead;
                        return pending.receiver_frame > elapsed ? pending.receiver_frame - elapsed : 0ULL;
                    }
                    const auto delta = pending.sender_frame - sender_frame;
                    if (delta > (std::numeric_limits<std::uint64_t>::max)() - one_way_frames) return 0ULL;
                    const auto elapsed = delta + one_way_frames;
                    return pending.receiver_frame > elapsed ? pending.receiver_frame - elapsed : 0ULL;
                };
            const std::uint64_t estimated_target_raw =
                translated_sender_frame(
                    transport.target_sender_frame);
            if (quantized_shared_grid_action &&
                transport.target_sender_frame >=
                    transport.countdown_start_sender_frame) {
                const auto grid_snapshot = audio.engine->snapshot();
                if (transport.action == jam2::EngineTransportAction::TrackRestart) {
                    const auto recovery = jam2::recover_received_restart(
                        options.sample_rate, metronome_pattern_from_runtime(commands.state),
                        receiver_now, commands.state.metronome_render_offset_frames.load(),
                        commands.state.metronome_epoch_valid.load(), commands.state.metronome_epoch_sample_time.load(),
                        estimated_target_raw, transport.target_sender_frame - transport.countdown_start_sender_frame,
                        2ULL * static_cast<std::uint64_t>(std::max<long>(options.audio_buffer_size, options.frame_size)),
                        grid_snapshot.playback_tempo, grid_snapshot.metronome_epoch_source_position);
                    if (recovery) { translated_schedule = recovery->schedule; source_frame = recovery->source_frame; }
                } else {
                    translated_schedule = jam2::align_received_transport_to_grid(
                        options.sample_rate, metronome_pattern_from_runtime(commands.state),
                        receiver_now, commands.state.metronome_render_offset_frames.load(),
                        commands.state.metronome_epoch_valid.load(), commands.state.metronome_epoch_sample_time.load(),
                        estimated_target_raw, transport.target_sender_frame - transport.countdown_start_sender_frame,
                        grid_snapshot.playback_tempo, grid_snapshot.metronome_epoch_source_position, jam2::TransportBoundary::Beat);
                }
            } else if (transport.action == jam2::EngineTransportAction::TrackRestart) {
                const auto recovery = jam2::recover_transport_position(receiver_now,
                    commands.state.metronome_render_offset_frames.load(), estimated_target_raw,
                    transport.target_sender_frame >= transport.countdown_start_sender_frame
                        ? transport.target_sender_frame - transport.countdown_start_sender_frame : 0,
                    2ULL * static_cast<std::uint64_t>(std::max<long>(options.audio_buffer_size, options.frame_size)));
                if (recovery) { translated_schedule = recovery->schedule; source_frame = recovery->source_frame; }
            } else if (!quantized_shared_grid_action) {
                const std::uint64_t countdown_start_raw = std::min(
                    estimated_target_raw,
                    translated_sender_frame(
                        transport.countdown_start_sender_frame));
                translated_schedule = QuantizedSchedule{
                    countdown_start_raw,
                    estimated_target_raw,
                    jam2::transport_musical_frame_from_raw(
                        estimated_target_raw,
                        commands.state
                            .metronome_render_offset_frames.load(
                                std::memory_order_relaxed)),
                };
            }
        }
        const bool track_transport_ready =
            !track_transport || !accept_track_transport ||
            (peer.recv_pongs > 0 &&
             peer_stream.stats().rtt_min_us > 0 &&
             audio.engine != nullptr &&
             grid_mapping_ready &&
             translated_schedule.has_value());
        if (!track_transport_ready) {
            // The authenticated event is already owned. Keep the bounded
            // pending intent until readiness returns or a newer action cancels it.
            if (!grid_mapping_ready) {
                ++peer.transport_grid_deferrals;
            } else if (quantized_shared_grid_action &&
                       !translated_schedule.has_value()) {
                ++peer.transport_countdown_missed_packets;
            }
            return false;
        }
        mesh_transport_source_peer_id = peer.peer_id.value;
        mesh_transport_event_counter = transport.event_counter;
        mesh_transport_grid_revision = transport.grid_revision;
        mesh_transport_action = transport.action;
        mesh_transport_source_frame = pending.sender_frame;
        mesh_transport_requested_target_frame = transport.target_sender_frame;
        bool receipt_ready = !track_transport;
        if (track_transport && translated_schedule) {
            const QuantizedSchedule schedule = *translated_schedule;
            mesh_transport_applied_target_frame =
                schedule.target_raw_frame;
            bool scheduled = false;
            if (transport.action == jam2::EngineTransportAction::TrackRestart ||
                transport.action == jam2::EngineTransportAction::RecordStart) {
                scheduled = jam2::cli::restart_prepared_source(audio.engine.get(), schedule.target_raw_frame, source_frame);
            } else {
                if (transport.action == jam2::EngineTransportAction::TrackStop) {
                    jam2::EngineCommand cancel;
                    cancel.type = jam2::EngineCommandType::CancelTransport;
                    scheduled = audio.engine->submit(cancel);
                } else {
                    scheduled = true;
                }
                jam2::EngineCommand command;
                command.type = transport.action == jam2::EngineTransportAction::TrackPlay
                    ? jam2::EngineCommandType::PreparedPlay
                    : jam2::EngineCommandType::PreparedStop;
                command.frame = schedule.target_raw_frame;
                scheduled = scheduled && audio.engine->submit(command);
            }
            if (scheduled) {
                // The source command makes the remote audio obey
                // the shared action. Mirror the same schedule into
                // the local engine's transport state so GUI clients
                // observe pending/committed play and stop state as
                // well. This direct engine submission deliberately
                // bypasses the runtime command queue, so it cannot
                // echo the received action back onto the mesh.
                jam2::EngineCommand local_transport;
                local_transport.type =
                    jam2::EngineCommandType::ScheduleTransport;
                local_transport.transport_action = transport.action;
                local_transport.transport_target_frame =
                    schedule.target_raw_frame;
                local_transport.transport_musical_frame =
                    schedule.target_musical_frame;
                local_transport.transport_countdown_start_frame =
                    schedule.countdown_start_raw_frame;
                scheduled = audio.engine->submit(local_transport);
            }
            if (scheduled) {
                publish_transport_schedule(
                    commands.state,
                    transport.action,
                    schedule,
                    false);
                receipt_ready=true;
                if (source_frame > 0) { ++recovered_transports; recovered_source_frame = source_frame; }
            }
        }
        return receipt_ready;
    };

    const auto receive_phase = [&](jam2::ReceiveServicePhase phase) {
        if (options.receive_timestamps && options.datagram_transport)
            options.datagram_transport->receiveServicePhase(phase);
    };
    while (jam2::monotonic_us() < receive_deadline &&
           !commands.state.quit.load(std::memory_order_relaxed) &&
           !runtime_host.stop_requested.load(std::memory_order_acquire)) {
        const std::uint64_t now = jam2::monotonic_us();
        const std::uint64_t pre_receive_work_start_us = now;
        receive_phase(jam2::ReceiveServicePhase::Advance);
        // Expire overdue mixer slots before reading a queued catch-up batch.
        // Otherwise audio that missed the live deadline is ingested first and
        // can be replayed as permanent latency instead of being discarded.
        network_session.advance(now);
        const std::uint64_t pre_receive_advance_end_us = jam2::monotonic_us();
        receive_phase(jam2::ReceiveServicePhase::Maintenance);
        if (now >= next_peer_liveness_check_us) {
            constexpr std::uint64_t kPeerLivenessCheckIntervalUs = 100000ULL;
            next_peer_liveness_check_us = now + kPeerLivenessCheckIntervalUs;
            for (auto& entry : peers) {
                auto& peer = entry.second;
                if (peer_endpoint_state(peer.peer_id) != jam2::PeerEndpointState::Active ||
                    peer.last_authenticated_receive_us == 0 ||
                    now - peer.last_authenticated_receive_us <
                        kAuthenticatedPeerLivenessTimeoutUs) {
                    continue;
                }
                const std::uint64_t silent_ms =
                    (now - peer.last_authenticated_receive_us) / 1000ULL;
                if (reset_peer_proof(peer, true, false)) {
                    const std::string line =
                        "UDP peer liveness expired: peer_id=" +
                        std::to_string(peer.peer_id.value) +
                        " authenticated_receive_silence_ms=" +
                        std::to_string(silent_ms) +
                        " action=reprobe";
                    std::cout << line << '\n';
                    if (runtime_host.log) runtime_host.log(line);
                }
            }
        }
        if (!timed_stream_clock_armed && options.stream_ms > 0 && network_session.activePeerCount() > 0) {
            send_deadline = now + static_cast<std::uint64_t>(options.stream_ms) * 1000ULL;
            receive_deadline = send_deadline +
                static_cast<std::uint64_t>(options.stream_linger_ms) * 1000ULL;
            timed_stream_clock_armed = true;
        }
        const std::uint64_t local_grid_request_sequence =
            commands.state.grid_request_sequence.load(std::memory_order_acquire);
        if (local_grid_request_sequence != last_local_grid_request_sequence) {
            last_local_grid_request_sequence = local_grid_request_sequence;
            const bool claim_leader_audio_source =
                commands.state.leader_audio_source_request.exchange(false, std::memory_order_acq_rel);
            const bool reset_epoch =
                commands.state.grid_request_reset_epoch.exchange(false, std::memory_order_acq_rel);
            jam2::GridProposal proposal{
                local_peer_id.value,
                runtime_host.nextGridRequestId(),
                grid_run_state_from_runtime(),
                static_cast<std::uint8_t>(
                    commands.state.metronome_mode.load(std::memory_order_relaxed)),
                reset_epoch,
                claim_leader_audio_source,
            };
            if (authority.localIsBootstrapCoordinator()) {
                if (const auto ordered = authority.orderGridProposal(proposal)) {
                    pending_local_grid_proposal.reset();
                    apply_ordered_grid(reset_epoch);
                    next_grid_assignment_send_us = 0;
                }
            } else {
                pending_local_grid_proposal = proposal;
                next_grid_proposal_send_us = 0;
                // Keep rendering the committed grid while the coordinator
                // orders this proposal. Only an explicit rate reset replaces
                // the epoch; a leader-audio source handoff keeps its phase.
            }
        }
        const int grid_mode = commands.state.metronome_mode.load(std::memory_order_relaxed);
        const bool listener_compensated =
            grid_mode == metronome_mode_id(MetronomeMode::ListenerCompensated);
        const bool compensation_observation_due =
            mesh_compensation_last_observation_us == 0 ||
            now - mesh_compensation_last_observation_us >= 10000ULL;
        if (listener_compensated && compensation_observation_due) {
            mesh_compensation_last_observation_us = now;
            const auto observed_timeline = audio.engine != nullptr
                ? audio.engine->networkPlaybackTimelineSnapshot()
                : jam2::NetworkPlaybackTimelineSnapshot{};
            if (observed_timeline.coherent) {
                mesh_playback_timeline = observed_timeline;
            }
            long double total_phase_error_frames = 0.0L;
            std::uint64_t contributing_peers = 0;
            std::int64_t phase_error_reference = 0;
            if (commands.state.metronome_epoch_valid.load(std::memory_order_relaxed) &&
                mesh_playback_timeline.coherent) {
                const auto pattern = metronome_pattern_from_runtime(commands.state);
                const std::int64_t interval = static_cast<std::int64_t>(
                    jam2::metronome::step_interval_samples(
                        static_cast<double>(options.sample_rate),
                        pattern.bpm,
                        pattern.division,
                        pattern.tempo_pulse_units));
                if (interval > 0) {
                    const std::int64_t current_offset =
                        commands.state.metronome_render_offset_frames.load(std::memory_order_relaxed);
                    const std::uint64_t local_frame =
                        jam2::transport_musical_frame_from_raw(
                        mesh_playback_timeline.engine_frame, current_offset);
                    const std::uint64_t local_epoch =
                        commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed);
                    const std::uint64_t output_queue_depth =
                        static_cast<std::uint64_t>(mesh_playback_timeline.queued_frames);
                    auto phase = [interval](std::uint64_t frame, std::uint64_t epoch) {
                        const std::int64_t position = frame >= epoch
                            ? static_cast<std::int64_t>((frame - epoch) % static_cast<std::uint64_t>(interval))
                            : -static_cast<std::int64_t>((epoch - frame) % static_cast<std::uint64_t>(interval));
                        const std::int64_t value = position % interval;
                        return value < 0 ? value + interval : value;
                    };
                    for (const auto& entry : peers) {
                        const auto& peer = entry.second;
                        const auto* mix = network_session.peerMixStats(peer.peer_id);
                        const auto& stream = network_session.peerStream(peer.peer_id);
                        const bool phase_fresh = options.datagram_transport && peer.peer_id.value == authority.grid().authority_peer_id
                            ? authority_beacons.phaseFresh(now, peer.listener_phase_received_us)
                            : peer.listener_phase_received_us != 0 &&
                            now >= peer.listener_phase_received_us &&
                            now - peer.listener_phase_received_us <= 500000ULL;
                        if (peer_endpoint_state(peer.peer_id) != jam2::PeerEndpointState::Active ||
                            mix == nullptr || !stream.playoutSampleTimeInitialized() ||
                            peer.listener_epoch_revision != authority.grid().revision ||
                            !phase_fresh) {
                            continue;
                        }
                        const std::uint64_t remote_next = stream.nextPlayoutRemoteSampleTime();
                        const std::uint64_t queued_frames = mix->queue_depth_frames + output_queue_depth;
                        const std::uint64_t remote_head = remote_next > queued_frames
                            ? remote_next - queued_frames
                            : 0ULL;
                        std::int64_t error = phase(remote_head, peer.listener_epoch_frame) -
                            phase(local_frame, local_epoch);
                        if (error > interval / 2) error -= interval;
                        if (error < -interval / 2) error += interval;
                        if (contributing_peers == 0) {
                            phase_error_reference = error;
                        } else {
                            if (error - phase_error_reference > interval / 2) error -= interval;
                            if (error - phase_error_reference < -interval / 2) error += interval;
                        }
                        total_phase_error_frames += static_cast<long double>(error);
                        ++contributing_peers;
                    }
                    if (contributing_peers > 0) {
                        const std::int64_t average_error = static_cast<std::int64_t>(std::llround(
                            total_phase_error_frames / static_cast<long double>(contributing_peers)));
                        mesh_grid_target_offset_frames = current_offset + average_error;
                        mesh_grid_target_valid = true;
                        const std::int64_t target_delta =
                            mesh_grid_target_offset_frames - mesh_grid_base_offset_frames;
                        mesh_compensation_average_latency_frames = static_cast<std::uint64_t>(
                            target_delta < 0 ? -target_delta : target_delta);
                        const std::uint64_t max_frames = static_cast<std::uint64_t>(std::abs(
                            ms_to_signed_frames(options.metronome_compensation_max_ms, options.sample_rate)));
                        const bool clamped = mesh_compensation_average_latency_frames > max_frames;
                        if (clamped && !mesh_compensation_was_clamped) {
                            ++mesh_compensation_clamp_events;
                        }
                        mesh_compensation_was_clamped = clamped;
                        mesh_compensation_was_stale = false;
                    }
                }
            }
            mesh_compensation_peer_count = contributing_peers;
            if (contributing_peers == 0 && !mesh_compensation_was_stale) {
                ++mesh_compensation_stale_events;
                mesh_compensation_was_stale = true;
            }
        } else {
            if (!listener_compensated) {
                mesh_compensation_last_observation_us = 0;
                mesh_compensation_average_latency_frames = 0;
                mesh_compensation_peer_count = 0;
                mesh_compensation_was_clamped = false;
            }
        }
        const bool correction_enabled = mesh_grid_target_valid &&
            (listener_compensated ||
             (!authority.localIsGridAuthority() &&
              grid_mode == metronome_mode_id(MetronomeMode::SharedGrid)));
        if (correction_enabled &&
            (mesh_grid_last_update_us == 0 || now - mesh_grid_last_update_us >= 10000ULL)) {
            const std::int64_t current = commands.state
                .metronome_render_offset_frames.load(std::memory_order_relaxed);
            const double elapsed_ms = mesh_grid_last_update_us == 0
                ? 10.0
                : static_cast<double>(now - mesh_grid_last_update_us) / 1000.0;
            const Jam2MetronomeCompensationSettings settings{
                options.metronome_compensation_max_ms,
                options.metronome_compensation_smoothing_ms,
                options.metronome_compensation_deadband_ms,
                options.metronome_compensation_slew_ms_per_sec,
            };
            commands.state.metronome_render_offset_frames.store(
                jam2_next_metronome_compensation_offset(
                    current,
                    mesh_grid_base_offset_frames,
                    mesh_grid_target_offset_frames,
                    elapsed_ms,
                    options.sample_rate,
                    settings),
                std::memory_order_relaxed);
            mesh_grid_last_update_us = now;
        }
        commit_due_transport(commands.state, audio.engine.get());
        sync_engine_control(commands.state, audio.engine.get(), engine_control_mirror, mesh_grid_base_offset_frames);
        if (options.datagram_transport &&
            !runtime_host.lane_recording_isolation_enabled.load(std::memory_order_acquire)) {
            // Confirm application through the existing engine snapshot, outside the
            // audio callback. Unknown clock mapping or a full command queue defers ACK.
            for (auto& [id, peer] : peers) {
                if (peer.grid_applied_receipt_revision == 0) continue;
                if (peer.grid_applied_receipt_revision != authority.grid().revision) {
                    peer.grid_applied_receipt_revision = peer.grid_applied_receipt_token = 0;
                    continue;
                }
                if (pending_local_grid_proposal ||
                    commands.state.grid_request_sequence.load(std::memory_order_acquire) != last_local_grid_request_sequence ||
                    !commands.state.metronome_epoch_valid.load(std::memory_order_relaxed) ||
                    peer_endpoint_state(peer.peer_id) != jam2::PeerEndpointState::Active) continue;
                if (audio.engine) {
                    const auto applied = audio.engine->snapshot();
                    if (!applied.metronome_epoch_valid ||
                        applied.metronome_epoch_frame != commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed) ||
                        static_cast<int>(applied.metronome_mode) != commands.state.metronome_mode.load(std::memory_order_relaxed) ||
                        applied.metronome_enabled != commands.state.metronome.load(std::memory_order_relaxed) ||
                        applied.leader_audio_local_click != commands.state.leader_audio_local_click.load(std::memory_order_relaxed) ||
                        !same_metronome_pattern(applied.metronome_pattern, metronome_pattern_from_runtime(commands.state))) continue;
                }
                std::array<std::uint8_t, jam2::protocol::kGridAssignmentAppliedPayloadSize> receipt{};
                write_u64_le(receipt, 0, peer.grid_applied_receipt_revision);
                if (network_session.sendToPeer(peer.peer_id, jam2::protocol::PacketType::GridAssignmentApplied,
                        packet_schedule.takeControlSequence(), peer.grid_applied_receipt_token, receipt)) {
                    ++grid_assignment_acks_sent;
                    peer.grid_applied_receipt_revision = peer.grid_applied_receipt_token = 0;
                }
            }
        }
        if (!timed_stream_audio_detached && now >= send_deadline) {
            receive_phase(jam2::ReceiveServicePhase::Shutdown);
            capture_ready_wake.cancelWakeRequest();
            detach_network_capture(audio);
            mesh_playback.detach();
            timed_stream_audio_detached = true;
        }
        const std::uint64_t pre_receive_send_start_us = jam2::monotonic_us();
        receive_phase(jam2::ReceiveServicePhase::CapturePack);
        int sends_this_loop = 0;
        bool audio_send_waiting_for_capture = false;
        const jam2::NetworkAudioPacing audio_pacing =
            audio.engine != nullptr && !timed_stream_audio_detached
            ? attached_audio_pacing
            : jam2::NetworkAudioPacing::Scheduled;
        const bool capture_clock_packet_pacing =
            capture_packet_pacer.captureClockActive() &&
            audio_pacing == attached_audio_pacing;
        const std::size_t packet_frames =
            static_cast<std::size_t>(options.frame_size);
        if (capture_clock_packet_pacing &&
            !capture_packet_pacer.packetRequiresSpacing() &&
            !capture_deadline_override) {
            // A callback no larger than one packet can be the primary packet
            // clock. Arm before inspecting depth so publication cannot be
            // missed between the check and the socket wait.
            capture_ready_wake.requestWake();
            if (capture_packet_pacer.captureReady(
                    audio.engine->networkCaptureDepth(audio.network_capture))) {
                capture_ready_wake.cancelWakeRequest();
                capture_deadline_override = true;
            } else {
                audio_send_waiting_for_capture = true;
            }
        }
        while (packet_schedule.audioSendReady(
                   now, audio_pacing, capture_deadline_override) &&
               now < receive_deadline &&
               sends_this_loop < 8) {
            std::span<const std::uint8_t> payload = silence_payload;
            if (audio.engine != nullptr && !timed_stream_audio_detached) {
                auto captured = audio.engine->popNetworkCapture(
                    audio.network_capture, asio_frames);
                if (captured.frames < static_cast<std::size_t>(options.frame_size)) {
                    capture_deadline_override = true;
                    // Arm before retrying so a callback publishing between the
                    // failed pop and the blocking receive cannot be missed.
                    capture_ready_wake.requestWake();
                    captured = audio.engine->popNetworkCapture(
                        audio.network_capture, asio_frames);
                    if (captured.frames < static_cast<std::size_t>(options.frame_size)) {
                        capture_deadline_override = true;
                        audio_send_waiting_for_capture = true;
                        break;
                    }
                }
                capture_ready_wake.cancelWakeRequest();
                audio_send_waiting_for_capture = false;
                if (captured.first_frame < capture_origin_frame ||
                    !packet_schedule.setAudioSampleTime(captured.first_frame - capture_origin_frame)) {
                    throw std::runtime_error("capture sample timeline moved backward or overflowed");
                }
                if (capture_deadline_override) {
                    // A callback, or an already excessive queue, owns this
                    // deadline. Re-anchor the following packet interval to the
                    // device publication instead of carrying wall-clock error.
                    packet_schedule.resynchronizeAudioSend(jam2::monotonic_us());
                }
                capture_deadline_override = false;
                const std::uint64_t ready_signal = capture_ready_wake.signalCount();
                if (ready_signal != capture_ready_signal_observed) {
                    capture_ready_signal_observed = ready_signal;
                    const std::uint64_t ready_time_us =
                        capture_ready_wake.lastSignalTimeUs();
                    const std::uint64_t dispatch_time_us = jam2::monotonic_us();
                    if (ready_time_us > 0 && dispatch_time_us >= ready_time_us) {
                        const std::uint64_t dispatch_us =
                            dispatch_time_us - ready_time_us;
                        if (mesh_capture_ready_dispatch_samples == 0 ||
                            dispatch_us < mesh_capture_ready_dispatch_min_us) {
                            mesh_capture_ready_dispatch_min_us = dispatch_us;
                        }
                        mesh_capture_ready_dispatch_sum_us += dispatch_us;
                        mesh_capture_ready_dispatch_max_us = std::max(
                            mesh_capture_ready_dispatch_max_us, dispatch_us);
                        ++mesh_capture_ready_dispatch_samples;
                    }
                }
                const int send_level_ppm = commands.state.send_level_ppm.load(
                    std::memory_order_relaxed);
                const bool inject_leader_click =
                    commands.state.metronome_mode.load(std::memory_order_relaxed) ==
                        metronome_mode_id(MetronomeMode::LeaderAudio) &&
                    commands.state.leader_audio_local_click.load(std::memory_order_relaxed) &&
                    commands.state.metronome.load(std::memory_order_relaxed);
                if (send_level_ppm == 1000000 && !inject_leader_click) {
                    (void)jam2::protocol::pack_audio_q31_into(
                        options.network_audio_format,
                        asio_frames,
                        packed_audio_payload);
                } else {
                    for (std::size_t i = 0; i < asio_frames.size(); ++i) {
                        network_frames[i] = asio_frames[i] / 256;
                    }
                    apply_send_level(network_frames, send_level_ppm);
                }
                if (inject_leader_click) {
                    mix_leader_click_into_packet(
                        network_frames,
                        packet_schedule.sampleTime(),
                        options.sample_rate,
                        gain_from_ppm(commands.state.metronome_level_ppm.load(std::memory_order_relaxed)),
                        commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed),
                        metronome_pattern_from_runtime(commands.state),
                        jam2::metronome::sanitize_click_sound(
                            commands.state.metronome_sound.load(std::memory_order_relaxed)));
                    mesh_leader_audio_source_peer_id = local_peer_id.value;
                    ++mesh_leader_audio_injected_packets;
                }
                if (send_level_ppm != 1000000 || inject_leader_click) {
                    (void)jam2::protocol::pack_audio_into(
                        options.network_audio_format,
                        network_frames,
                        packed_audio_payload);
                }
                payload = packed_audio_payload;
            } else if (commands.state.metronome_mode.load(std::memory_order_relaxed) ==
                           metronome_mode_id(MetronomeMode::LeaderAudio) &&
                       commands.state.leader_audio_local_click.load(std::memory_order_relaxed) &&
                       commands.state.metronome.load(std::memory_order_relaxed)) {
                std::fill(network_frames.begin(), network_frames.end(), 0);
                mix_leader_click_into_packet(
                    network_frames,
                    packet_schedule.sampleTime(),
                    options.sample_rate,
                    gain_from_ppm(commands.state.metronome_level_ppm.load(std::memory_order_relaxed)),
                    commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed),
                    metronome_pattern_from_runtime(commands.state),
                    jam2::metronome::sanitize_click_sound(
                        commands.state.metronome_sound.load(std::memory_order_relaxed)));
                mesh_leader_audio_source_peer_id = local_peer_id.value;
                ++mesh_leader_audio_injected_packets;
                (void)jam2::protocol::pack_audio_into(
                    options.network_audio_format,
                    network_frames,
                    packed_audio_payload);
                payload = packed_audio_payload;
            }
            receive_phase(jam2::ReceiveServicePhase::AudioSend);
            if (options.stats_enabled) mesh_send_loop_diagnostics.packet(jam2::monotonic_us());
            (void)network_session.sendToActive(
                jam2::protocol::PacketType::Audio,
                packet_schedule.audioSequence(),
                packet_schedule.sampleTime(),
                payload);
            receive_phase(jam2::ReceiveServicePhase::CapturePack);
            packet_schedule.commitAudioPacket();
            ++sends_this_loop;
            if (audio_pacing != jam2::NetworkAudioPacing::Scheduled) {
                const std::size_t remaining_capture_frames =
                    audio.engine->networkCaptureDepth(audio.network_capture);
                // Catch up only while more than one complete packet remains.
                // In capture-clock mode, an exactly-one-packet backlog is
                // deliberately held for the next wall deadline so a delayed
                // worker cannot turn multiple device callbacks into a burst.
                capture_packet_pacer.observePacketSent(
                    remaining_capture_frames);
                capture_deadline_override =
                    capture_packet_pacer.catchupReady(
                        remaining_capture_frames);
            }
        }
        if (options.stats_enabled) mesh_send_loop_diagnostics.finishWake(sends_this_loop);
        bool audio_send_retry_immediately = false;
        if (capture_clock_packet_pacing &&
            !capture_packet_pacer.packetRequiresSpacing() &&
            !audio_send_waiting_for_capture &&
            sends_this_loop < 8 && now < receive_deadline) {
            // Leave the demand signal armed after draining the live packet.
            // The retry closes the arm/publication race without polling from
            // the callback or adding a permanent timeout delay.
            capture_ready_wake.requestWake();
            if (capture_packet_pacer.captureReady(
                    audio.engine->networkCaptureDepth(audio.network_capture))) {
                capture_ready_wake.cancelWakeRequest();
                capture_deadline_override = true;
                audio_send_retry_immediately = true;
            } else {
                audio_send_waiting_for_capture = true;
            }
        }
        const bool audio_send_budget_exhausted =
            sends_this_loop == 8 &&
            packet_schedule.audioSendReady(
                now, audio_pacing, capture_deadline_override);

        receive_phase(jam2::ReceiveServicePhase::ControlSend);
        if (now >= packet_schedule.nextPingUs() && now < send_deadline) {
            for (auto& entry : peers) {
                auto& peer = entry.second;
                auto endpoint_state = peer_endpoint_state(peer.peer_id);
                if (endpoint_state == jam2::PeerEndpointState::Probing &&
                    peer.proof_attempts >= endpoint_proof_attempt_limit &&
                    now >= peer.proof_deadline_us) {
                    network_session.setPeerEndpointState(peer.peer_id, jam2::PeerEndpointState::Failed);
                    endpoint_state = jam2::PeerEndpointState::Failed;
                    ++peer.proof_failures;
                    peer.next_probe_us = now + 5000000ULL;
                }
                if (endpoint_state == jam2::PeerEndpointState::Failed) {
                    if (now < peer.next_probe_us) {
                        continue;
                    }
                    network_session.setPeerEndpointState(peer.peer_id, jam2::PeerEndpointState::Candidate);
                    endpoint_state = jam2::PeerEndpointState::Candidate;
                    peer.proof_attempts = 0;
                    peer.proof_deadline_us = 0;
                    for (ProbeChallenge& challenge : peer.probe_challenges) {
                        challenge.used = false;
                    }
                }
                if (endpoint_state != jam2::PeerEndpointState::Active) {
                    if (peer.proof_attempts >= endpoint_proof_attempt_limit || now < peer.next_probe_us) {
                        continue;

                    }
                    network_session.setPeerEndpointState(peer.peer_id, jam2::PeerEndpointState::Probing);
                    endpoint_state = jam2::PeerEndpointState::Probing;

                    peer.next_probe_us = now + 250000ULL;
                }
                const std::uint32_t control_sequence = packet_schedule.takeControlSequence();
                ProbeChallenge& challenge =
                    peer.probe_challenges[control_sequence % peer.probe_challenges.size()];
                if (challenge.used) {
                    ++peer.proof_challenge_overwrites;
                }
                if (endpoint_state == jam2::PeerEndpointState::Probing) {
                    ++peer.proof_attempts;
                    if (peer.proof_attempts == endpoint_proof_attempt_limit) {

                        peer.proof_deadline_us = now + 1000000ULL;
                    }
                }
                const bool proving =
                    endpoint_state != jam2::PeerEndpointState::Active;
                // RTT begins at the actual per-peer send boundary. Reusing the
                // loop-top timestamp includes unrelated capture, control and
                // prior-peer work in every RTT sample.
                const std::uint64_t ping_send_time_us = jam2::monotonic_us();
                challenge = ProbeChallenge{control_sequence, ping_send_time_us, true};
                if (network_session.sendToPeer(
                        peer.peer_id,
                        proving
                            ? jam2::protocol::PacketType::Hello
                            : jam2::protocol::PacketType::Ping,
                        control_sequence,
                        ping_send_time_us,
                        proving
                            ? std::span<const std::uint8_t>(local_peer_identity)
                            : std::span<const std::uint8_t>{},
                        true) != 0) {
                    if (proving) ++peer.sent_hellos;
                    else ++peer.sent_pings;
                }
            }
            packet_schedule.commitPing();
        }

        if (now >= packet_schedule.nextGridStateUs() && now < send_deadline) {
            const int bpm = commands.state.bpm.load(std::memory_order_relaxed);
            const auto pattern = metronome_pattern_from_runtime(commands.state);
            auto make_grid_payload = [&](GridMessageKind kind,
                                         std::uint64_t revision_or_request,
                                         std::uint64_t epoch,
                                         std::uint8_t mode,
                                         jam2::GridRunState run_state,
                                         bool reset_epoch = false) {
                return encode_metronome_payload(
                    commands.state.metronome.load(std::memory_order_relaxed) ? bpm : -bpm,
                    revision_or_request,
                    epoch,
                    pattern,
                    kind,
                    mode,
                    run_state,
                    reset_epoch);
            };
            if (options.datagram_transport && !authority.localIsBootstrapCoordinator()) {
                if (runtime_host.takeGridAssignmentRecovery())
                    pending_grid_recovery = GridRecoveryRequest{jam2::random_u64(), 0};
                if (pending_grid_recovery && now >= pending_grid_recovery->next_send_us &&
                    peer_endpoint_state(jam2::PeerId{authority.bootstrapCoordinatorPeerId()}) == jam2::PeerEndpointState::Active) {
                    if (network_session.sendToPeer(jam2::PeerId{authority.bootstrapCoordinatorPeerId()},
                            jam2::protocol::PacketType::GridAssignmentRequest, packet_schedule.takeControlSequence(),
                            pending_grid_recovery->token, {})) ++grid_recovery_requests_sent;
                    pending_grid_recovery->next_send_us = now + kGridRecoveryRetryUs;
                }
            }
            if (pending_local_grid_proposal && now >= next_grid_proposal_send_us) {
                const auto& proposal = *pending_local_grid_proposal;
                const auto payload = make_grid_payload(
                    GridMessageKind::Proposal,
                    proposal.request_id,
                    static_cast<std::uint64_t>(
                        (proposal.reset_epoch ? 0x01U : 0x00U) |
                        (proposal.claim_leader_audio_source ? 0x02U : 0x00U)),
                    proposal.mode,
                    proposal.run_state);
                network_session.sendToPeer(
                    jam2::PeerId{authority.bootstrapCoordinatorPeerId()},
                    jam2::protocol::PacketType::MetronomeState,
                    packet_schedule.takeControlSequence(),
                    current_engine_frame(audio.engine.get()),
                    payload);
                ++mesh_grid_proposals_sent;
                next_grid_proposal_send_us = now + 20000ULL;
            }
            if (options.datagram_transport && authority.localIsBootstrapCoordinator() && authority.grid().revision != 0) {
                const auto& grid = authority.grid();
                if (cached_grid_assignment_revision != grid.revision) {
                    cached_grid_assignment = make_grid_payload(GridMessageKind::Assignment,
                        grid.revision, grid.authority_epoch_frame, grid.mode, grid.run_state, grid.epoch_reset);
                    cached_grid_assignment_revision = grid.revision;
                }
                for (auto& [id, peer] : peers) {
                    if (peer_endpoint_state(peer.peer_id) != jam2::PeerEndpointState::Active) {
                        peer.grid_delivery.reset();
                        continue;
                    }
                    auto& delivery = peer.grid_delivery;
                    if (delivery.revision() != grid.revision) delivery.begin(grid.revision, jam2::random_u64());
                    if (!delivery.due(now)) continue;
                    std::array<std::uint8_t, jam2::protocol::kGridAssignmentPayloadSize> payload{};
                    std::copy(cached_grid_assignment.begin(), cached_grid_assignment.end(), payload.begin());
                    write_u64_le(payload, jam2::protocol::kMetronomeStatePayloadSize, delivery.token());
                    if (delivery.attempts()) ++grid_assignment_retries;
                    delivery.attempted(now);
                    ++mesh_grid_assignments_sent;
                    if (network_session.sendToPeer(peer.peer_id, jam2::protocol::PacketType::GridAssignment,
                            packet_schedule.takeControlSequence(), grid.authority_peer_id, payload)) ++grid_assignment_packets;
                }
            } else if (!options.datagram_transport && authority.localIsBootstrapCoordinator() && authority.grid().revision != 0 &&
                       now >= next_grid_assignment_send_us) {
                const auto& grid = authority.grid();
                const auto payload = make_grid_payload(
                    GridMessageKind::Assignment,
                    grid.revision,
                    grid.authority_epoch_frame,
                    grid.mode,
                    grid.run_state,
                    grid.epoch_reset);
                network_session.sendToActive(
                    jam2::protocol::PacketType::MetronomeState,
                    packet_schedule.takeControlSequence(),
                    grid.authority_peer_id,
                    payload);
                ++mesh_grid_assignments_sent;
                next_grid_assignment_send_us = now + 100000ULL;
            }
            if (authority.localIsGridAuthority() &&
                commands.state.metronome_epoch_valid.load(std::memory_order_relaxed)) {
                const auto& grid = authority.grid();
                const jam2::metronome::AuthorityBeaconState beacon_state{
                    grid.revision, commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed),
                    network_session.activePeerCount()};
                if (!options.datagram_transport || authority_beacons.due(now, beacon_state)) {
                    const auto payload = make_grid_payload(
                        GridMessageKind::AuthorityState,
                        grid.revision,
                        beacon_state.epoch,
                        grid.mode,
                        grid.run_state);
                    const auto sent = network_session.sendToActive(
                        jam2::protocol::PacketType::MetronomeState,
                        packet_schedule.takeControlSequence(),
                        current_engine_frame(audio.engine.get()),
                        payload);
                    ++mesh_grid_authority_states_sent;
                    mesh_grid_authority_packets_sent += sent.peer_count;
                    // Only Server changes cadence. A new revision/epoch or active
                    // peer count requests a fresh observation on the next grid turn.
                    if (options.datagram_transport) authority_beacons.commitAttempt(now, beacon_state);
                }
            }
            if (!authority.localIsGridAuthority() &&
                listener_compensated &&
                authority.grid().revision != 0 &&
                commands.state.metronome_epoch_valid.load(std::memory_order_relaxed) &&
                now >= next_peer_phase_send_us) {
                const auto& grid = authority.grid();
                const auto payload = make_grid_payload(
                    GridMessageKind::PeerPhase,
                    grid.revision,
                    jam2::metronome::raw_epoch_phase(
                        commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed),
                        mesh_grid_base_offset_frames,
                        jam2::metronome::step_interval_samples(options.sample_rate,
                            metronome_pattern_from_runtime(commands.state).bpm,
                            metronome_pattern_from_runtime(commands.state).division,
                            metronome_pattern_from_runtime(commands.state).tempo_pulse_units)),
                    grid.mode,
                    grid.run_state);
                network_session.sendToActive(
                    jam2::protocol::PacketType::MetronomeState,
                    packet_schedule.takeControlSequence(),
                    current_engine_frame(audio.engine.get()),
                    payload);
                ++mesh_grid_peer_phases_sent;
                next_peer_phase_send_us = now + 100000ULL;
            }
            packet_schedule.scheduleNextGridState(now, 20000ULL);
        }

        const std::uint64_t observed_transport_revision =
            commands.state.transport_network_revision.load(std::memory_order_acquire);
        if (observed_transport_revision != cached_transport_revision) {
            std::lock_guard<std::mutex> lock(commands.state.transport_mutex);
            cached_transport_revision =
                commands.state.transport_network_revision.load(std::memory_order_relaxed);
            cached_transport_target =
                commands.state.transport_network_target_raw_frame.load(std::memory_order_relaxed);
            cached_transport_countdown_start =
                commands.state.transport_countdown_start_frame.load(
                    std::memory_order_relaxed);
            cached_transport_action =
                commands.state.transport_network_action.load(std::memory_order_relaxed);
        }
        const std::uint64_t network_transport_revision = cached_transport_revision;
        const std::uint64_t transport_target = cached_transport_target;
        const std::uint64_t transport_countdown_start = cached_transport_countdown_start;
        const int transport_action = cached_transport_action;
        if (network_transport_revision != sending_transport_revision) {
            pending_transport.clear(); // A local Stop/restart supersedes deferred remote work.
            sending_transport_revision = network_transport_revision;
            next_transport_send = 0;
            // A command can cross from the GUI thread after its quantized
            // target under scheduler load. Keep its tiny authenticated UDP
            // intent alive long enough for packet loss or a late receiver to
            // recover at the next exact grid boundary.
            transport_send_until_us = now + 1000000ULL;
            sent_current_transport = false;
        }
        const bool sending_track_transport = jam2::is_track_sync_transport_action(
            static_cast<jam2::EngineTransportAction>(transport_action));
        const bool recording_isolated =
            runtime_host.lane_recording_isolation_enabled.load(
                std::memory_order_acquire);
        const bool isolation_allows_transport = !recording_isolated ||
            static_cast<jam2::EngineTransportAction>(transport_action) ==
                jam2::EngineTransportAction::RecordStart;
        const bool may_send_transport = isolation_allows_transport &&
            (sending_track_transport
            ? jam2::transport_sync_enabled(
                static_cast<jam2::EngineTransportAction>(transport_action),
                runtime_host.track_sync_enabled.load(std::memory_order_acquire),
                runtime_host.recording_sync_enabled.load(std::memory_order_acquire))
            : authority.localIsArrangementAuthority());
        if (may_send_transport &&
            authority.grid().revision <= (std::numeric_limits<std::uint32_t>::max)() &&
            sending_transport_revision != 0 &&
            sending_transport_revision <= (std::numeric_limits<std::uint32_t>::max)() &&
            now >= next_transport_send &&
            (!sent_current_transport ||
             current_engine_frame(audio.engine.get()) <= transport_target ||
             now <= transport_send_until_us) &&
            now < send_deadline) {
            const std::uint64_t engine_now = current_engine_frame(audio.engine.get());
            const auto payload = encode_transport_payload({
                static_cast<jam2::EngineTransportAction>(
                    transport_action),
                static_cast<std::uint32_t>(sending_transport_revision),
                static_cast<std::uint32_t>(authority.grid().revision),
                transport_target,
                transport_countdown_start,
            });
            network_session.sendToActive(
                jam2::protocol::PacketType::TransportState,
                packet_schedule.takeControlSequence(),
                engine_now,
                payload);
            mesh_transport_source_peer_id = local_peer_id.value;
            mesh_transport_event_counter = sending_transport_revision;
            mesh_transport_grid_revision = authority.grid().revision;
            mesh_transport_action = static_cast<jam2::EngineTransportAction>(transport_action);
            mesh_transport_source_frame = engine_now;
            mesh_transport_requested_target_frame = transport_target;
            mesh_transport_applied_target_frame = transport_target;
            sent_current_transport = true;
            next_transport_send = now + 20000ULL;
        }

        const std::uint64_t receive_loop_start_us = jam2::monotonic_us();
        const std::uint64_t pre_receive_work_us =
            receive_loop_start_us - pre_receive_work_start_us;
        const std::uint64_t pre_receive_advance_us =
            pre_receive_advance_end_us - pre_receive_work_start_us;
        const std::uint64_t pre_receive_maintenance_us =
            pre_receive_send_start_us - pre_receive_advance_end_us;
        const std::uint64_t pre_receive_send_us =
            receive_loop_start_us - pre_receive_send_start_us;
        if (mesh_pre_receive_work_samples == 0 ||
            pre_receive_work_us < mesh_pre_receive_work_min_us) {
            mesh_pre_receive_work_min_us = pre_receive_work_us;
        }
        mesh_pre_receive_work_sum_us += pre_receive_work_us;
        if (pre_receive_work_us > mesh_pre_receive_work_max_us) {
            mesh_pre_receive_work_max_us = pre_receive_work_us;
            mesh_pre_receive_peak_advance_us = pre_receive_advance_us;
            mesh_pre_receive_peak_maintenance_us = pre_receive_maintenance_us;
            mesh_pre_receive_peak_send_us = pre_receive_send_us;
        }
        mesh_pre_receive_advance_sum_us += pre_receive_advance_us;
        mesh_pre_receive_advance_max_us = std::max(
            mesh_pre_receive_advance_max_us,
            pre_receive_advance_us);
        mesh_pre_receive_maintenance_sum_us += pre_receive_maintenance_us;
        mesh_pre_receive_maintenance_max_us = std::max(
            mesh_pre_receive_maintenance_max_us,
            pre_receive_maintenance_us);
        mesh_pre_receive_send_sum_us += pre_receive_send_us;
        mesh_pre_receive_send_max_us = std::max(
            mesh_pre_receive_send_max_us,
            pre_receive_send_us);
        ++mesh_pre_receive_work_samples;
        mesh_receive_loop_diagnostics.beginWake(receive_loop_start_us);
        bool received_any = false;
        std::size_t mesh_datagrams_this_wake = 0;
        std::uint64_t receive_processing_start_us = 0;
        constexpr std::uint64_t kMaximumReceiveWaitUs = 1000ULL;
        jam2::DatagramReceiveBudget receive_work{
            static_cast<std::size_t>(options.receive_work_packets),
            static_cast<std::uint64_t>(options.receive_service_us)};
        const std::uint64_t first_receive_wait_us =
            audio_send_budget_exhausted || audio_send_retry_immediately
            ? 0ULL
            : audio_send_waiting_for_capture
            ? (options.capture_wake == Jam2CaptureWakeMode::Native ? kMaximumReceiveWaitUs
                : (std::min)(kMaximumReceiveWaitUs, static_cast<std::uint64_t>(options.capture_poll_us)))
            : packet_schedule.audioSendWaitBudgetUs(
                  receive_loop_start_us, kMaximumReceiveWaitUs);
        while (mesh_datagrams_this_wake < static_cast<std::size_t>(options.receive_work_packets)) {
            receive_phase(jam2::ReceiveServicePhase::ReceiveDispatch);
            const auto received = network_session.receiveFor(
                received_any ? 0ULL : first_receive_wait_us,
                !received_any && audio_send_waiting_for_capture
                    ? &capture_ready_wake
                    : nullptr, &receive_work);
            if (!received) {
                break;
            }
            receive_phase(jam2::ReceiveServicePhase::DecodeMix);
            const std::uint64_t datagram_receive_time_us = jam2::monotonic_us();
            if (!received_any) {
                receive_processing_start_us = datagram_receive_time_us;
            }
            ++mesh_datagrams_this_wake;
            received_any = true;
            const auto& from = received->endpoint;
            const std::span<const std::uint8_t> bytes = received->bytes;
            const jam2::NetworkPeerAccess endpoint_access =
                network_session.accessPeer(from);
            const jam2::PeerId endpoint_peer_id = endpoint_access
                ? endpoint_access.descriptor->peer_id
                : jam2::PeerId{};
            const auto parsed = network_session.parse(bytes);
            if (!parsed) {
                const auto known = peers.find(endpoint_peer_id.value);
                if (known != peers.end()) {
                    known->second.udp_parse.observe(parsed.error);
                    ++known->second.ignored_packets;
                }
                continue;
            }
            MeshPeerState* attributed_peer = nullptr;
            try {
                const auto& header = parsed.header;
                const auto payload = std::span<const std::uint8_t>(
                    bytes.data() + jam2::protocol::kHeaderSize,
                    header.payload_length);
                if (header.type == jam2::protocol::PacketType::Hello ||
                    header.type == jam2::protocol::PacketType::HelloAck) {
                    const auto claimed_peer_id =
                        jam2::protocol::decode_peer_identity(payload);
                    auto claimed = claimed_peer_id
                        ? peers.find(*claimed_peer_id)
                        : peers.end();
                    if (claimed == peers.end() ||
                        (endpoint_peer_id.value != 0 &&
                         endpoint_peer_id.value != *claimed_peer_id)) {
                        if (claimed != peers.end()) {
                            ++claimed->second.proof_unverified_drops;
                            ++claimed->second.ignored_packets;
                        }
                        continue;
                    }
                    auto& peer = claimed->second;
                    attributed_peer = &peer;
                    const jam2::NetworkPeerAccess claimed_access =
                        network_session.accessPeer(peer.peer_id);
                    if (!claimed_access) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    const auto* descriptor = claimed_access.descriptor;
                    const bool endpoint_changed = descriptor->endpoint != from;
                    if (endpoint_changed &&
                        descriptor->endpoint_state == jam2::PeerEndpointState::Active) {
                        // An established path must first expire through the
                        // authenticated receive-liveness gate. This prevents
                        // another session member from flapping a healthy edge.
                        ++peer.proof_unverified_drops;
                        ++peer.ignored_packets;
                        continue;
                    }

                    if (header.type == jam2::protocol::PacketType::HelloAck) {
                        ProbeChallenge& challenge = peer.probe_challenges[
                            header.sequence % peer.probe_challenges.size()];
                        if (!challenge.used ||
                            challenge.sequence != header.sequence ||
                            challenge.send_time_us != header.timing_value) {
                            ++peer.proof_unmatched_pongs;
                            ++peer.ignored_packets;
                            continue;
                        }
                        challenge.used = false;
                    }

                    if (endpoint_changed) {
                        peer.grid_delivery.reset();
                        peer.grid_applied_receipt_revision = peer.grid_applied_receipt_token = 0;
                        const std::string before = jam2::endpoint_to_string(
                            jam2::format_udp_endpoint(descriptor->endpoint));
                        if (!network_session.rebindPeerEndpoint(
                                peer.peer_id,
                                from,
                                jam2::PeerEndpointState::Probing)) {
                            ++peer.proof_unverified_drops;
                            ++peer.ignored_packets;
                            continue;
                        }
                        peer.probe_challenges = {};
                        peer.proof_attempts = 0;
                        peer.proof_deadline_us = 0;
                        peer.next_probe_us = 0;
                        ++peer.endpoint_rebinds;
                        const std::string line =
                            "Authenticated UDP endpoint learned: peer_id=" +
                            std::to_string(peer.peer_id.value) +
                            " advertised=" + before +
                            " observed=" + jam2::endpoint_to_string(
                                jam2::format_udp_endpoint(from));
                        std::cout << line << '\n';
                        if (runtime_host.log) runtime_host.log(line);
                    }

                    peer.last_authenticated_receive_us = datagram_receive_time_us;
                    if (header.type == jam2::protocol::PacketType::Hello) {
                        // A fresh runtime can reuse its authenticated membership and
                        // physical link. Its HELLO also requests the current snapshot.
                        if (options.datagram_transport && peer.grid_recovery_hello != header.timing_value) {
                            peer.grid_recovery_hello = header.timing_value;
                            peer.grid_delivery.reset();
                        }
                        if (network_session.sendToPeer(
                                peer.peer_id,
                                jam2::protocol::PacketType::HelloAck,
                                header.sequence,
                                header.timing_value,
                                local_peer_identity,
                                true) != 0) {
                            ++peer.sent_hello_acks;
                        }
                        continue;
                    }

                    if (datagram_receive_time_us >= header.timing_value) {
                        claimed_access.stream->observeRtt(
                            datagram_receive_time_us - header.timing_value);
                    }
                    network_session.setPeerEndpointState(
                        peer.peer_id,
                        jam2::PeerEndpointState::Active);
                    peer.proof_attempts = 0;
                    peer.proof_deadline_us = 0;
                    peer.next_probe_us = 0;
                    peer.probe_challenges = {};
                    ++peer.proof_successes;
                    ++peer.recv_hello_acks;
                    continue;
                }

                auto peer_it = peers.find(endpoint_peer_id.value);
                if (peer_it == peers.end()) {
                    continue;
                }
                auto& peer = peer_it->second;
                attributed_peer = &peer;
                auto& peer_stream = *endpoint_access.stream;
                if (header.type != jam2::protocol::PacketType::Ping &&
                    header.type != jam2::protocol::PacketType::Pong &&
                    endpoint_access.descriptor->endpoint_state !=
                        jam2::PeerEndpointState::Active) {
                    ++peer.proof_unverified_drops;
                    ++peer.ignored_packets;
                    continue;
                }
                peer.last_authenticated_receive_us = datagram_receive_time_us;
                if (header.type == jam2::protocol::PacketType::Audio) {
                    if (header.payload_length != audio_payload_size) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    const auto received_payload = std::span<const std::uint8_t>(
                        bytes.data() + jam2::protocol::kHeaderSize,
                        header.payload_length);
                    const auto receive_result = peer_stream.receiveAudio(
                        header,
                        received_payload,
                        datagram_receive_time_us);
                    if (receive_result != jam2::PeerAudioResult::Accepted) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    ++peer.recv_packets;
                    peer.recv_bytes += bytes.size();
                } else if (header.type == jam2::protocol::PacketType::Ping) {
                    const std::uint64_t reply_start_us = jam2::monotonic_us();
                    if (!peer_stream.acceptReplay(jam2::PeerReplayChannel::Ping, header.sequence)) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    if (network_session.sendToPeer(
                        peer.peer_id,
                        jam2::protocol::PacketType::Pong,
                        header.sequence,
                        header.timing_value,
                        {},
                        true) != 0) {
                        ++peer.sent_pongs;
                    }
                    const std::uint64_t reply_end_us = jam2::monotonic_us();
                    const std::uint64_t turnaround_us = reply_end_us - reply_start_us;
                    if (mesh_ping_reply_turnaround_samples == 0 ||
                        turnaround_us < mesh_ping_reply_turnaround_min_us) {
                        mesh_ping_reply_turnaround_min_us = turnaround_us;
                    }
                    mesh_ping_reply_turnaround_sum_us += turnaround_us;
                    mesh_ping_reply_turnaround_max_us = std::max(
                        mesh_ping_reply_turnaround_max_us,
                        turnaround_us);
                    ++mesh_ping_reply_turnaround_samples;
                } else if (header.type == jam2::protocol::PacketType::Pong) {
                    ProbeChallenge& challenge =
                        peer.probe_challenges[header.sequence % peer.probe_challenges.size()];
                    if (!challenge.used ||
                        challenge.sequence != header.sequence ||
                        challenge.send_time_us != header.timing_value) {
                        ++peer.proof_unmatched_pongs;
                        ++peer.ignored_packets;
                        continue;
                    }
                    challenge.used = false;
                    if (datagram_receive_time_us >= challenge.send_time_us) {
                        peer_stream.observeRtt(
                            datagram_receive_time_us - challenge.send_time_us);
                    }
                    if (endpoint_access.descriptor->endpoint_state !=
                        jam2::PeerEndpointState::Active) {
                        network_session.setPeerEndpointState(
                            peer.peer_id,
                            jam2::PeerEndpointState::Active);
                        peer.proof_attempts = 0;
                        peer.proof_deadline_us = 0;
                        peer.next_probe_us = 0;
                        for (ProbeChallenge& pending : peer.probe_challenges) {
                            pending.used = false;
                        }
                        ++peer.proof_successes;
                    }
                    ++peer.recv_pongs;
                } else if (header.type == jam2::protocol::PacketType::GridAssignmentRequest) {
                    if (!options.datagram_transport || !authority.localIsBootstrapCoordinator() ||
                        authority.grid().revision == 0 || header.timing_value == 0 ||
                        !peer_stream.acceptReplay(jam2::PeerReplayChannel::Metronome, header.sequence)) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    // Echo the request nonce as the new application token. A
                    // repeated request cannot reset/back off the same delivery.
                    if (peer.grid_delivery.revision() != authority.grid().revision ||
                        peer.grid_delivery.token() != header.timing_value)
                        peer.grid_delivery.begin(authority.grid().revision, header.timing_value);
                } else if (header.type == jam2::protocol::PacketType::GridAssignmentApplied) {
                    if (!options.datagram_transport || !authority.localIsBootstrapCoordinator() ||
                        !peer.grid_delivery.acknowledge(read_u64_le(payload, 0), header.timing_value)) {
                        ++grid_assignment_invalid_acks;
                    } else {
                        ++grid_assignment_acks_received;
                    }
                } else if (header.type == jam2::protocol::PacketType::MetronomeState ||
                           header.type == jam2::protocol::PacketType::GridAssignment) {
                    const bool reliable_assignment = header.type == jam2::protocol::PacketType::GridAssignment;
                    if (reliable_assignment && !options.datagram_transport) { ++peer.ignored_packets; continue; }
                    if (!peer_stream.acceptReplay(
                            jam2::PeerReplayChannel::Metronome,
                            header.sequence)) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    const auto payload = std::span<const std::uint8_t>(
                        bytes.data() + jam2::protocol::kHeaderSize,
                        header.payload_length);
                    const MetronomePayload metronome = decode_metronome_payload(
                        payload.first(jam2::protocol::kMetronomeStatePayloadSize));
                    if ((reliable_assignment && (metronome.kind != GridMessageKind::Assignment ||
                            read_u64_le(payload, jam2::protocol::kMetronomeStatePayloadSize) == 0)) ||
                        (options.datagram_transport && !reliable_assignment && metronome.kind == GridMessageKind::Assignment)) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    const int remote_abs_bpm = std::abs(metronome.bpm);
                    if (remote_abs_bpm <= 0 || remote_abs_bpm > 400) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    if (runtime_host.lane_recording_isolation_enabled.load(
                            std::memory_order_acquire) &&
                        metronome.kind != GridMessageKind::PeerPhase) {
                        if (reliable_assignment) ++grid_assignment_deferred;
                        ++peer.ignored_packets;
                        continue;
                    }
                    auto store_grid_settings = [&] {
                        if (commands.state.grid_request_sequence.load(std::memory_order_acquire) !=
                                last_local_grid_request_sequence ||
                            pending_local_grid_proposal.has_value()) {
                            return false;
                        }
                        auto shared_pattern = metronome.pattern;
                        const auto local_pattern = metronome_pattern_from_runtime(commands.state);
                        shared_pattern.play_mask_low = local_pattern.play_mask_low;
                        shared_pattern.play_mask_high = local_pattern.play_mask_high;
                        shared_pattern.accent_mask_low = local_pattern.accent_mask_low;
                        shared_pattern.accent_mask_high = local_pattern.accent_mask_high;
                        store_metronome_pattern(commands.state, shared_pattern);
                        commands.state.bpm.store(remote_abs_bpm, std::memory_order_relaxed);
                        if (metronome.mode == metronome_mode_id(MetronomeMode::LeaderAudio)) {
                            commands.state.metronome.store(
                                metronome.bpm > 0,
                                std::memory_order_relaxed);
                        } else {
                            commands.state.metronome.store(
                                commands.state.local_click_enabled.load(
                                    std::memory_order_relaxed),
                                std::memory_order_relaxed);
                        }
                        commands.state.metronome_mode.store(metronome.mode, std::memory_order_relaxed);
                        return true;
                    };
                    if (metronome.kind == GridMessageKind::PeerPhase) {
                        const auto& grid = authority.grid();
                        if (grid.revision == 0 ||
                            metronome.revision_or_request != grid.revision ||
                            metronome.mode != metronome_mode_id(MetronomeMode::ListenerCompensated) ||
                            grid.mode != metronome_mode_id(MetronomeMode::ListenerCompensated) ||
                            metronome.run_state != grid.run_state) {
                            ++peer.ignored_packets;
                            continue;
                        }
                        peer.listener_epoch_frame = metronome.epoch_sample_time;
                        peer.listener_epoch_revision = metronome.revision_or_request;
                        peer.listener_phase_received_us = datagram_receive_time_us;
                    } else if (metronome.kind == GridMessageKind::Proposal) {

                        if (metronome.epoch_sample_time > 0x03U) {
                            ++peer.ignored_packets;
                            continue;
                        }
                        const bool resetEpoch =
                            (metronome.epoch_sample_time & 0x01U) != 0;
                        const bool claimLeaderAudioSource =
                            (metronome.epoch_sample_time & 0x02U) != 0;

                        const auto ordered = authority.orderGridProposal({
                            peer.peer_id.value,

                            metronome.revision_or_request,
                            metronome.run_state,
                            metronome.mode,
                            resetEpoch,
                            claimLeaderAudioSource,
                        });
                        if (ordered) {
                            store_grid_settings();
                            apply_ordered_grid(ordered->epoch_reset);
                            next_grid_assignment_send_us = 0;

                        }
                    } else if (metronome.kind == GridMessageKind::Assignment) {
                        if (reliable_assignment && peer.received_grid_assignment_revision == metronome.revision_or_request &&
                            !std::equal(peer.received_grid_assignment.begin(), peer.received_grid_assignment.end(), payload.begin())) {
                            ++peer.ignored_packets;
                            continue;
                        }
                        const jam2::GridAuthorityState assignment{
                            metronome.revision_or_request,
                            header.timing_value,
                            metronome.run_state,
                            metronome.mode,
                            metronome.epoch_sample_time,
                            0,
                            metronome.reset_epoch,
                        };
                        const auto result = authority.acceptGridAssignment(
                            peer.peer_id.value,
                            assignment);
                        if (result == jam2::AuthorityUpdateResult::Accepted) {
                            if (reliable_assignment) {
                                peer.received_grid_assignment_revision = assignment.revision;
                                std::copy_n(payload.begin(), peer.received_grid_assignment.size(), peer.received_grid_assignment.begin());
                            }
                            pending_local_grid_proposal.reset();
                            const bool stored = store_grid_settings();
                            apply_ordered_grid(assignment.epoch_reset);
                            if (reliable_assignment && stored) {
                                peer.grid_applied_receipt_revision = assignment.revision;
                                peer.grid_applied_receipt_token = read_u64_le(payload, jam2::protocol::kMetronomeStatePayloadSize);
                                if (pending_grid_recovery && pending_grid_recovery->token == peer.grid_applied_receipt_token)
                                    pending_grid_recovery.reset();
                            }
                        } else if (reliable_assignment && result == jam2::AuthorityUpdateResult::Duplicate && store_grid_settings()) {
                            // An ACK may have been lost. Re-ACK after application,
                            // without executing the epoch reset a second time.
                            peer.grid_applied_receipt_revision = assignment.revision;
                            peer.grid_applied_receipt_token = read_u64_le(payload, jam2::protocol::kMetronomeStatePayloadSize);
                            if (pending_grid_recovery && pending_grid_recovery->token == peer.grid_applied_receipt_token)
                                pending_grid_recovery.reset();
                        }
                    } else if (metronome.kind == GridMessageKind::AuthorityState) {
                        const jam2::GridAuthorityState remote_state{
                            metronome.revision_or_request,
                            peer.peer_id.value,
                            metronome.run_state,
                            metronome.mode,
                            metronome.epoch_sample_time,
                            header.timing_value,
                            false,
                        };
                        const auto result = authority.acceptGridAuthorityState(
                            peer.peer_id.value,
                            remote_state);
                        if (result == jam2::AuthorityUpdateResult::Accepted) {
                            store_grid_settings();
                            commands.state.metronome_revision.store(
                                remote_state.revision,
                                std::memory_order_relaxed);
                            peer.listener_epoch_frame = metronome.epoch_sample_time;
                            peer.listener_epoch_revision = metronome.revision_or_request;
                            peer.listener_phase_received_us = datagram_receive_time_us;
                            if (!commands.state.metronome_epoch_valid.load(std::memory_order_relaxed)) {
                                (void)align_to_authority_clock(
                                    metronome,
                                    header.timing_value,
                                    peer_stream);
                            }
                            if (metronome.mode == metronome_mode_id(MetronomeMode::SharedGrid) &&
                                commands.state.metronome_epoch_valid.load(std::memory_order_relaxed)) {
                                const auto pattern = metronome_pattern_from_runtime(commands.state);
                                const std::uint64_t step_frames = jam2::metronome::step_interval_samples(
                                    static_cast<double>(options.sample_rate),
                                    pattern.bpm,
                                    pattern.division,
                                    pattern.tempo_pulse_units);
                                const std::uint64_t bar_frames = step_frames *
                                    static_cast<std::uint64_t>(pattern.step_count);
                                if (bar_frames > 0) {
                                    const std::uint64_t projected = header.timing_value +
                                        peer_stream.stats().rtt_min_us *
                                            static_cast<std::uint64_t>(options.sample_rate) / 2000000ULL;
                                    const auto local_raw_frame=current_engine_frame(audio.engine.get());
                                    const std::uint64_t local_frame =
                                        jam2::transport_musical_frame_from_raw(
                                        local_raw_frame,
                                        commands.state.metronome_render_offset_frames.load(
                                            std::memory_order_relaxed));
                                    const std::uint64_t local_epoch =
                                        commands.state.metronome_epoch_sample_time.load(std::memory_order_relaxed);
                                    if (options.datagram_transport) {
                                        // Server experiment: the same phase calculation is also
                                        // exercised with accelerated clocks by the native test.
                                        // Classify physical sample-clock offset before bar
                                        // wrapping: a delay over half a bar otherwise looks
                                        // like an improved, forward-moving observation.
                                        const auto mapping=jam2::metronome::grid_clock_offset({
                                            projected,metronome.epoch_sample_time,local_raw_frame,local_epoch});
                                        if (mapping) {
                                            if (grid_phase_authority!=peer.peer_id.value || grid_phase_epoch!=metronome.epoch_sample_time) {
                                                grid_phase_tracker.reset();grid_phase_authority=peer.peer_id.value;grid_phase_epoch=metronome.epoch_sample_time;
                                            }
                                            const auto proposed=*mapping;
                                            if (grid_phase_tracker.observe({header.timing_value,datagram_receive_time_us,proposed},grid_phase_tracking_config)==
                                                    jam2::metronome::AuthorityPhaseDecision::Accepted) {
                                                mesh_grid_target_offset_frames=proposed;mesh_grid_target_valid=true;
                                            }
                                        }
                                    } else {
                                        auto phase = [&](std::uint64_t frame, std::uint64_t epoch) {
                                            return frame >= epoch
                                                ? static_cast<std::int64_t>((frame - epoch) % bar_frames)
                                                : -static_cast<std::int64_t>((epoch - frame) % bar_frames);
                                        };
                                        std::int64_t error = phase(projected, metronome.epoch_sample_time) -
                                            phase(local_frame, local_epoch);
                                        const std::int64_t interval = static_cast<std::int64_t>(bar_frames);
                                        if (error > interval / 2) error -= interval;
                                        if (error < -interval / 2) error += interval;
                                        mesh_grid_target_offset_frames =
                                            commands.state.metronome_render_offset_frames.load(
                                                std::memory_order_relaxed) + error;
                                        mesh_grid_target_valid = true;
                                    }
                                }
                            }
                            apply_grid_publisher_role();
                        }
                    }
                } else if (header.type == jam2::protocol::PacketType::TransportState) {
                    if (!peer_stream.acceptReplay(
                            jam2::PeerReplayChannel::Transport,
                            header.sequence)) {
                        ++peer.ignored_packets;
                        continue;
                    }
                    const auto payload = std::span<const std::uint8_t>(
                        bytes.data() + jam2::protocol::kHeaderSize,
                        header.payload_length);
                    const TransportPayload transport = decode_transport_payload(payload);
                    if (options.datagram_transport && peer.has_accepted_transport_intent &&
                        std::equal(payload.begin(),payload.end(),peer.accepted_transport_intent.begin())) {
                        options.datagram_transport->transportIntentAccepted(peer.peer_id.value,payload);
                        continue; // Recover a lost receipt without executing the action twice.
                    }
                    const bool track = jam2::is_track_sync_transport_action(transport.action);
                    if (!authority.acceptTransportEvent(peer.peer_id.value, transport.event_counter,
                            transport.grid_revision, !track)) continue;
                    // Accept ownership once, before deferring. Retransmission of an
                    // older event cannot replace a later Stop from another peer.
                    pending_transport.retain(PendingTransport{transport, peer.peer_id.value,
                        header.timing_value, current_engine_frame(audio.engine.get())});
                    std::copy(payload.begin(), payload.end(), peer.accepted_transport_intent.begin());
                    peer.has_accepted_transport_intent = true;
                    if (options.datagram_transport)
                        options.datagram_transport->transportIntentAccepted(peer.peer_id.value, payload);
                } else if (header.type == jam2::protocol::PacketType::Bye) {
                    if (const auto* pending = pending_transport.pending(); pending && pending->peer_id == peer.peer_id.value)
                        pending_transport.clear();
                    (void)peer_stream.acceptReplay(
                        jam2::PeerReplayChannel::Bye,
                        header.sequence);
                    const bool departed_grid_authority =
                        peer.peer_id.value == authority.grid().authority_peer_id;
                    (void)authority.markPeerInactive(peer.peer_id.value);
                    if (departed_grid_authority && !timed_stream_audio_detached) {
                        clear_departed_grid_publisher();
                        reassign_grid_publisher_after_departure(peer.peer_id.value);
                    }
                    ++peer.ignored_packets;
                } else {
                    ++peer.ignored_packets;
                }
            } catch (const std::exception&) {
                if (attributed_peer != nullptr) {
                    ++attributed_peer->ignored_packets;
                }
            }
        }
        if (const auto* pending = pending_transport.takeDue(jam2::monotonic_us())) {
            const auto source = peers.find(pending->peer_id);
            const auto* descriptor = source != peers.end() ? network_session.peer(source->second.peer_id) : nullptr;
            if (!descriptor || descriptor->endpoint_state != jam2::PeerEndpointState::Active ||
                pending->transport.grid_revision != authority.grid().revision ||
                apply_pending_transport(*pending, source->second)) pending_transport.clear();
        }
        mesh_receive_batch_max = std::max<std::uint64_t>(
            mesh_receive_batch_max,
            static_cast<std::uint64_t>(mesh_datagrams_this_wake));
        mesh_receive_loop_diagnostics.finishWake(
            mesh_datagrams_this_wake,
            receive_processing_start_us,
            jam2::monotonic_us(), &receive_work);
        if (receive_work.exhausted()) {
            ++mesh_work_budget_yields;
        }
        // Drain current packets immediately after the pre-receive deadline
        // pass classified any queued catch-up audio as stale.
        receive_phase(jam2::ReceiveServicePhase::ReceiveFinish);
        network_session.advance(jam2::monotonic_us());
        // A delayed UDP burst can exceed the shared socket-work/service budget.
        // Keep timeline recovery active across every saturated wake, then
        // rebase the source queues and device output once the burst is drained.
        network_session.finishReceiveBatch(receive_work.exhausted());
        // Runtime/GUI commands and membership can tolerate one receive wake of
        // delay. Apply them after audio so their locks and formatting cannot
        // sit in front of an already queued packet batch.
        receive_phase(jam2::ReceiveServicePhase::RuntimeCommands);
        apply_runtime_host_commands();
        apply_membership_update();
        apply_forced_reprobe();
        const std::uint64_t stats_now = jam2::monotonic_us();
        receive_phase(jam2::ReceiveServicePhase::Telemetry);
        bool telemetry_serviced = false;
        const bool telemetry_idle = receive_work.idle();
        constexpr std::uint64_t kMaximumTelemetryDeferralUs = 10000ULL;
        if (stats_now >= next_operational_snapshot &&
            (telemetry_idle ||
             stats_now - next_operational_snapshot >= kMaximumTelemetryDeferralUs)) {
            publish_operational_snapshot();
            telemetry_serviced = true;
            next_operational_snapshot = stats_now + 200000ULL;
        }
        if (next_connection_diagnostics != 0 &&
            stats_now >= next_connection_diagnostics &&
            (telemetry_idle ||
             stats_now - next_connection_diagnostics >= kMaximumTelemetryDeferralUs)) {
            publish_connection_diagnostics(stats_now);
            telemetry_serviced = true;
            next_connection_diagnostics = stats_now + 2000000ULL;
        }
        if (commands.state.print_stats.exchange(false, std::memory_order_relaxed) ||
            commands.state.print_status.exchange(false, std::memory_order_relaxed)) {
            print_mesh_stats(stats_now);
            telemetry_serviced = true;
        }
        if (next_stats != 0 && stats_now >= next_stats &&
            (telemetry_idle || stats_now - next_stats >= kMaximumTelemetryDeferralUs)) {
            telemetry_serviced = true;
            if (csv_log) {
                csv_log->write_periodic(
                    (stats_now - start_time) / 1000ULL,
                    aggregate_stats(),
                    options,
                    make_audio_snapshot(audio.engine.get()));
            }
            // Do not emit catch-up rows after a delayed diagnostic sample;
            // elapsed time already exposes the gap and audio remains first.
            next_stats = stats_now +
                static_cast<std::uint64_t>(options.stats_interval_ms) * 1000ULL;
        }
        if (telemetry_serviced) {
            const auto elapsed = jam2::monotonic_us() - stats_now;
            ++mesh_telemetry_samples; mesh_telemetry_sum_us += elapsed;
            mesh_telemetry_max_us = std::max(mesh_telemetry_max_us, elapsed);
        }
    }

    const std::uint64_t now = jam2::monotonic_us();
    // Stop callback consumption before flushing final reorder/mix state. A
    // trailing partial mix block is diagnostic state, not live playback, and
    // must not manufacture a shutdown-only playback underrun.
    capture_ready_wake.cancelWakeRequest();
    detach_network_capture(audio);
    network_session.finish(now);
    network_session.sendToActive(
        jam2::protocol::PacketType::Bye,
        packet_schedule.takeControlSequence(),
        now,
        {});
    const auto final_audio_snapshot = make_audio_snapshot(audio.engine.get());
    print_mesh_stats(now, &final_audio_snapshot);
    auto final_stats = aggregate_stats();
    final_stats.elapsed_ms = (now - start_time) / 1000ULL;
    if (csv_log) {
        csv_log->write(
            "final",
            final_stats.elapsed_ms,
            final_stats,
            options,
            final_audio_snapshot);
    }
    if (commands.state.stats_enabled.load(std::memory_order_relaxed)) {
        print_audio_packet_stats(final_stats, options);
        print_optional_audio_stats(audio, options);
    }
    commands.recording.finalize(
        audio.engine.get(),
        make_recording_sidecar_context(options, commands.state, mesh_grid_base_offset_frames));
    std::cout.flush();
    return 0;
}



} // namespace

int jam2::cli::runTestDevice(int argc, char** argv)
{
    return run_test_device(argc, argv);
}

int jam2::cli::runLocal(int argc, char** argv)
{
    return run_local(argc, argv);
}


Jam2RuntimeOptions jam2_parse_runtime_options(
    int argc,
    char** argv,
    int start_index,
    Jam2ProfileApplication profile_application)
{
    return parse_options(argc, argv, start_index, profile_application);
}

jam2::EngineConfig jam2_make_engine_config(
    const Jam2RuntimeOptions& options,
    bool leader_audio_local_click)
{
    return make_engine_config_impl(options, leader_audio_local_click);
}

bool jam2_engine_restart_required(
    const jam2::EngineConfig& active,
    const jam2::EngineConfig& requested) noexcept
{
    return engine_restart_required(active, requested);
}

int jam2_run_network_runtime(Jam2RuntimeOptions options, Jam2RuntimeHost& host)
{
    try {
        return run_network_session(std::move(options), host);
    } catch (const std::exception& exception) {
        std::cerr << "Network runtime failed: " << exception.what() << "\n";
        if (host.error) {
            host.error(exception.what());
        }
        return 1;
    } catch (...) {
        std::cerr << "Network runtime failed: unknown native network runtime failure\n";
        if (host.error) {
            host.error("unknown native network runtime failure");
        }
        return 1;
    }
}
