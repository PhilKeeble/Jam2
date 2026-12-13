#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "audio_device.hpp"
#include "recording_calibration.hpp"
#include "audio_ring.hpp"
#include "metronome.hpp"
#include "playback_tempo.hpp"

namespace jam2 {

class RealtimeWakeSignal;

enum class EngineLifecycle : std::uint8_t {
    Stopped,
    Starting,
    Local,
    Stopping,
    Failed,
};

enum class EngineAudioBackend : std::uint8_t {
    Device,
    Headless,
};

enum class EngineMetronomeMode : std::uint8_t {
    SharedGrid,
    LeaderAudio,
    ListenerCompensated,
};

enum class EngineTestInput : std::uint8_t {
    Off,
    Silence,
    Tone440,
    Pulse1s,
    MetronomePulse,
    ToneBassB0,
};

enum class EngineTransportAction : std::uint8_t {
    None,
    TrackRestart,
    RecordStart,
    RecordStop,
    TrackStop,
    TrackPlay,
};

inline constexpr bool is_track_sync_transport_action(
    EngineTransportAction action) noexcept
{
    return action == EngineTransportAction::TrackRestart ||
        action == EngineTransportAction::TrackStop ||
        action == EngineTransportAction::TrackPlay ||
        action == EngineTransportAction::RecordStart;
}

inline constexpr bool transport_sync_enabled(
    EngineTransportAction action,
    bool track_sync_enabled,
    bool recording_sync_enabled) noexcept
{
    if (action == EngineTransportAction::RecordStart) {
        return recording_sync_enabled;
    }
    return !is_track_sync_transport_action(action) || track_sync_enabled;
}

// Validated once by Engine::start and then retained unchanged for the lifetime
// of the running local engine. Session/network configuration intentionally does
// not belong here.
struct EngineConfig {
    EngineAudioBackend backend = EngineAudioBackend::Device;
    int audio_device_id = -1;
    audio::WasapiConfig wasapi;
    audio::CoreAudioConfig coreaudio;
    audio::SecondaryInputConfig secondary_input;
    int sample_rate = 48000;
    long audio_buffer_frames = 0;
    int headless_clock_drift_ppm = 0;
    audio::InputChannels input_channels = audio::InputChannels::Mono;
    audio::ChannelSelection channels;
    std::size_t capture_ring_frames = 4096;
    std::size_t playback_ring_frames = 4096;
    std::size_t playback_prefill_frames = 0;
    int playback_ratio_ramp_ms = 250;
    bool diagnostics_enabled = false;
    bool metronome_enabled = false;
    bool metronome_transport_gated = false;
    metronome::PatternSnapshot metronome_pattern{};
    int metronome_level_ppm = 1000000;
    metronome::ClickSound metronome_sound = metronome::ClickSound::Classic;
    int remote_level_ppm = 1000000;
    int send_level_ppm = 1000000;
    int output_level_ppm = 1000000;
    bool local_monitor_enabled = false;
    int local_monitor_level_ppm = 250000;
    EngineMetronomeMode metronome_mode = EngineMetronomeMode::SharedGrid;
    bool leader_audio_local_click = false;
    EngineTestInput test_input = EngineTestInput::Off;
    int test_input_level_ppm = 125000;
    std::size_t prepared_track_max_frames = 0;
    // Non-owning application source graph. It must outlive a running Engine.
    audio::InputSourceRouter* input_source_router = nullptr;
};

enum class EngineCommandType : std::uint8_t {
    Stop,
    SetMetronomeEnabled,
    SetMetronomeTransportGated,
    SetMetronomePattern,
    SetMetronomeLevel,
    SetMetronomeSound,
    SetRemoteLevel,
    SetSendLevel,
    SetOutputLevel,
    SetLocalMonitorEnabled,
    SetLocalMonitorLevel,
    SetPitchAnalysisEnabled,
    SetPlaybackRatio,
    SetMetronomeMode,
    SetLeaderAudioLocalClick,
    SetMetronomeEpoch,
    SetMetronomeRenderOffset,
    SetRecordingLatencyAdjustment,
    SetRecordingCalibration,
    ScheduleTransport,
    CancelTransport,
    LoadPreparedTrack,
    StageListeningTrack,
    CommitListeningTools,
    CancelListeningTools,
    UnloadPreparedTrack,
    PreparedPlay,
    PreparedStop,
    PreparedSeek,
    PreparedSetLoop,
    PreparedSetLevel,
    StartJamRecording,
    StopJamRecording,
    ArmTrackTake,
    StartTrackTake,
    StopTrackTake,
    CancelTrackTake,
    SetRecordingMetronome,
    SetRecordingMetronomeClick,
    ScheduleMetronomeSeek,
    SetSectionTiming,
};

inline constexpr std::size_t kEngineCommandTextBytes = 1024;
inline constexpr std::size_t kEngineCommandIdBytes = 128;

// Fixed-shape local command. apply_frame == 0 means the next supervisor turn;
// otherwise application waits for the authoritative callback frame clock.
struct EngineCommand {
    EngineCommandType type = EngineCommandType::Stop;
    std::uint64_t cookie = 0;
    std::uint64_t apply_frame = 0;
    std::uint64_t frame = 0;
    std::uint64_t frame_end = 0;
    std::int64_t signed_value = 0;
    std::int32_t value = 0;
    bool enabled = false;
    // Local transport adoption/reconciliation must update the engine and GUI
    // without originating a second mesh event.
    bool transport_local_only = false;
    audio::RecordingMetronomeOverride recording_metronome;
    bool recording_overdub = false;
    std::uint64_t recording_loop_frames = 0;
    std::uint64_t recording_gate_start = 0, recording_gate_end = 0;
    int recording_overdub_level_ppm = 720000;
    EngineTransportAction transport_action = EngineTransportAction::None;
    std::uint64_t transport_target_frame = 0;
    std::uint64_t transport_musical_frame = 0;
    std::uint64_t transport_source_frame = 0;
    std::uint64_t transport_countdown_start_frame = 0;
    metronome::PatternSnapshot pattern{};
    PlaybackTempo playback_tempo{};
    std::uint64_t grid_epoch_frame = 0;
    double grid_epoch_source_position = -1.0;
    bool update_playback_tempo = true;
    bool prepared_loop_enabled = true;
    std::uint64_t prepared_loop_start_frame = 0;
    std::uint64_t prepared_loop_end_frame = 0;
    std::uint64_t prepared_timeline_end_frame = 0;
    std::array<char, kEngineCommandTextBytes> text{};
    std::array<char, kEngineCommandIdBytes> id{};
    metronome::SectionTiming section_timing{};
};

enum class EngineEventType : std::uint8_t {
    Lifecycle,
    CommandApplied,
    CommandRejected,
    PreparedTrackLoaded,
    ListeningTrackStaged,
    JamRecordingStarted,
    JamRecordingStopped,
    TrackTakeCompleted,
    TransportCommitted,
    Error,
};

inline constexpr std::size_t kEngineEventTextBytes = 512;
inline constexpr std::size_t kEngineEventIdBytes = kEngineCommandIdBytes;

struct EngineEvent {
    EngineEventType type = EngineEventType::Lifecycle;
    EngineLifecycle lifecycle = EngineLifecycle::Stopped;
    std::uint64_t cookie = 0;
    std::uint64_t requested_frame = 0;
    std::uint64_t applied_frame = 0;
    std::uint64_t value = 0;
    int sample_rate = 0;
    bool ok = true;
    std::array<char, kEngineEventTextBytes> text{};
    // Local engine/GUI correlation only. This is never serialized onto the
    // Jam2 network protocol.
    std::array<char, kEngineEventIdBytes> id{};
};

struct EngineRecordingSnapshot {
    bool active = false;
    std::uint64_t start_frame = 0;
    std::uint64_t stop_frame = 0;
    std::uint64_t frames_queued = 0;
    std::uint64_t frames_written = 0;
    std::uint64_t dropped_frames = 0;
    std::uint64_t drop_events = 0;
    std::uint64_t writer_errors = 0;
    // Mix, local input, remote input, combined inputs, and metronome.
    std::array<std::uint64_t, 5> stem_signal_frames{};
    std::size_t queue_depth_frames = 0;
    std::size_t queue_capacity_frames = 0;
};

struct EngineTrackTakeSnapshot {
    bool armed = false;
    bool recording = false;
    bool finalized = false;
    std::uint64_t start_frame = 0;
    std::uint64_t stop_frame = 0;
    std::uint64_t frames_queued = 0;
    std::uint64_t frames_written = 0;
    std::uint64_t dropped_frames = 0;
    std::uint64_t drop_events = 0;
    std::uint64_t writer_errors = 0;
    std::size_t queue_depth_frames = 0;
    std::size_t queue_capacity_frames = 0;
};

struct EnginePitchSnapshot {
    bool enabled = false;
    bool callback_tap_enabled = false;
    bool valid = false;
    double frequency_hz = 0.0;
    double cents = 0.0;
    double confidence = 0.0;
    int midi_note = -1;
    std::uint64_t last_valid_engine_frame = 0;
    std::uint64_t last_valid_monotonic_us = 0;
    std::uint64_t analyzed_windows = 0;
    std::uint64_t input_hops = 0;
    std::uint64_t rejected_windows = 0;
    std::uint64_t processing_time_sum_us = 0;
    std::uint64_t processing_time_max_us = 0;
    std::size_t ring_capacity_frames = 0;
    std::size_t ring_depth_frames = 0;
    audio::RingStats ring;
};

struct EngineInputDownmixSnapshot {
    int selected_channels = 1;
    int effective_weight_ppm = 1000000;
    int normalization_gain_ppm = 1000000;
    std::uint64_t transition_count = 0;
    int max_gain_change_per_block_ppm = 0;
    std::array<int, 4> channel_weight_ppm{1000000, 0, 0, 0};
    std::array<int, 4> channel_noise_floor_ppm{251, 251, 251, 251};
};

struct EngineSnapshot {
    EngineLifecycle lifecycle = EngineLifecycle::Stopped;
    EngineAudioBackend backend = EngineAudioBackend::Device;
    bool frame_clock_active = false;
    std::uint64_t engine_frame = 0;
    double sample_rate = 0.0;
    long audio_buffer_frames = 0;
    long callbacks = 0;
    long input_latency_frames = 0;
    long output_latency_frames = 0;
    audio::DriverOutputReadyStatus driver_output_ready_status =
        audio::DriverOutputReadyStatus::NotApplicable;
    long driver_output_ready_error = 0;
    long driver_output_ready_latency_reduction_frames = 0;
    std::int64_t recording_latency_adjustment_frames = 0;
    std::int64_t recording_calibration_adjustment_frames = 0;
    std::int64_t device_recording_calibration_frames = 0;
    std::uint64_t recording_source_latency_frames = 0;
    std::uint64_t recording_latency_compensation_frames = 0;
    bool playback_prefilled = false;
    std::size_t capture_ring_capacity_frames = 0;
    std::size_t capture_ring_depth_frames = 0;
    std::size_t playback_ring_capacity_frames = 0;
    std::size_t playback_ring_depth_frames = 0;
    audio::RingStats capture_ring;
    audio::RingStats playback_ring;
    audio::CallbackTimingStats callback_timing;
    audio::DeviceStreamStatus device_status;
    audio::SecondaryInputStatus secondary_input_status;
    bool network_capture_enabled = false;
    bool network_capture_ready = false;
    std::uint64_t network_capture_generation = 0;
    std::uint64_t network_capture_epoch_frame = 0;
    std::uint64_t network_capture_stale_frames_discarded = 0;
    std::uint64_t network_capture_attach_count = 0;
    std::uint64_t network_capture_detach_count = 0;
    bool network_playback_enabled = false;
    bool metronome_enabled = false;
    audio::RecordingMetronomeOverride recording_metronome;
    bool effective_metronome_enabled = false;
    bool metronome_transport_gated = false;
    bool transport_playback_active = false;
    metronome::PatternSnapshot metronome_pattern{};
    EngineMetronomeMode metronome_mode = EngineMetronomeMode::SharedGrid;
    bool leader_audio_local_click = false;
    int metronome_level_ppm = 0;
    metronome::ClickSound metronome_sound = metronome::ClickSound::Classic;
    int remote_level_ppm = 0;
    int send_level_ppm = 0;
    int output_level_ppm = 0;
    bool local_monitor_enabled = false;
    int local_monitor_level_ppm = 0;
    int playback_ratio_ppm = 1000000;
    int playback_ratio_applied_ppm = 1000000;
    bool playback_ratio_ramping = false;
    int playback_ratio_ramp_ms = 250;
    std::uint64_t metronome_epoch_frame = 0;
    double metronome_epoch_source_position = 0.0;
    bool metronome_epoch_valid = false;
    std::int64_t metronome_clock_offset_frames = 0;
    std::int64_t metronome_render_offset_frames = 0;
    std::uint64_t metronome_pattern_origin_frame = 0;
    double metronome_pattern_origin_position = 0.0;
    std::uint64_t metronome_pattern_source_frame = 0;
    std::uint64_t prepared_timeline_span_overflows = 0, prepared_timeline_span_high_water = 0;
    std::size_t prepared_timeline_span_capacity = 0;
    PlaybackTempo playback_tempo{};
    std::uint64_t listening_commit_raw_frame = 0;
    PlaybackTempo pending_playback_tempo{};
    bool metronome_pattern_origin_valid = false;
    std::uint64_t metronome_pattern_source_start_seen = 0;
    std::uint64_t transport_revision = 0;
    EngineTransportAction transport_action = EngineTransportAction::None;
    std::uint64_t transport_target_frame = 0;
    std::uint64_t transport_musical_frame = 0;
    std::uint64_t transport_source_frame = 0;
    std::uint64_t transport_countdown_start_frame = 0;
    bool transport_pending = false;
    std::uint64_t transport_commit_count = 0;
    bool recording_count_in_active = false;
    bool playback_count_in_active = false;
    std::uint64_t count_in_start_frame = 0;
    std::uint64_t count_in_target_frame = 0;
    int input_peak_ppm = 0;
    int send_peak_ppm = 0;
    int monitor_peak_ppm = 0;
    int remote_peak_ppm = 0;
    int prepared_track_peak_ppm = 0;
    int metronome_peak_ppm = 0;
    int output_peak_ppm = 0;
    std::uint64_t output_clipped_samples = 0;
    EngineInputDownmixSnapshot input_downmix;
    EnginePitchSnapshot pitch;
    std::uint64_t prepared_source_frame = 0;
    std::uint64_t prepared_source_scheduled_start_frame = 0;
    std::uint64_t prepared_source_actual_start_frame = 0;
    std::uint64_t prepared_source_underruns = 0;
    std::uint64_t prepared_source_busy_events = 0;
    bool prepared_source_playing = false;
    std::uint64_t listening_source_cookie = 0;
    std::size_t listening_source_queue_depth = 0;
    std::size_t listening_source_queue_capacity = 0;
    EngineRecordingSnapshot jam_recording;
    std::uint64_t overdub_loop_frames = 0;
    bool overdub_monitor_active = false;
    EngineTrackTakeSnapshot track_take;
    std::size_t command_queue_capacity = 0;
    std::size_t command_queue_depth = 0;
    std::size_t command_queue_high_water = 0;
    std::uint64_t command_queue_rejections = 0;
    std::size_t scheduled_command_capacity = 0;
    std::size_t scheduled_command_depth = 0;
    std::size_t scheduled_command_high_water = 0;
    std::uint64_t scheduled_command_rejections = 0;
    std::size_t event_queue_capacity = 0;
    std::size_t event_queue_depth = 0;
    std::size_t event_queue_high_water = 0;
    std::uint64_t event_queue_drops = 0;
};

// Peaks accumulated specifically for one non-real-time GUI polling interval.
// Consuming them resets only the GUI accumulators; lifetime diagnostic peaks
// in EngineSnapshot remain unchanged for logs and benchmark comparisons.
struct EngineGuiPeakSnapshot {
    int input_peak_ppm = 0;
    int monitor_peak_ppm = 0;
    int remote_peak_ppm = 0;
    int prepared_track_peak_ppm = 0;
    int metronome_peak_ppm = 0;
    int output_peak_ppm = 0;
    int recording_peak_ppm = 0;
};

// Cold metadata may own strings and channel lists. Keep it separate from the
// fixed-shape snapshot used by frequent UI and diagnostics polling.
struct EngineColdSnapshot {
    audio::StreamInfo stream;
    std::string recording_folder;
    int recording_sample_rate = 0;
};

struct NetworkCaptureAttachment {
    std::uint64_t generation = 0;
};

struct CapturedAudioBlock {
    std::uint64_t first_frame = 0;
    std::size_t frames = 0;
};

struct NetworkPlaybackTimelineSnapshot {
    std::uint64_t engine_frame = 0;
    std::size_t queued_frames = 0;
    bool coherent = false;
};

class Engine {
public:
    static constexpr std::size_t kCommandCapacity = 128;
    static constexpr std::size_t kScheduledCommandCapacity = 128;
    static constexpr std::size_t kEventCapacity = 128;

    Engine();
    ~Engine();

    Engine(const Engine&) = delete;
    Engine& operator=(const Engine&) = delete;

    void start(const EngineConfig& config);
    void requestStop() noexcept;
    void join() noexcept;

    bool submit(const EngineCommand& command) noexcept;
    // Lightweight timeline query for non-real-time scheduling paths that do
    // not need the full diagnostic snapshot or its scheduled-command lock.
    std::uint64_t currentFrame() const noexcept;
    EngineSnapshot snapshot() const noexcept;
    std::shared_ptr<audio::RecordingCalibrationCapture> beginRecordingCalibration(
        std::size_t input_channel, std::string& error);
    EngineGuiPeakSnapshot consumeGuiPeaks() noexcept;
    EngineColdSnapshot coldSnapshot() const;
    bool pollEvent(EngineEvent& event) noexcept;

    // One non-real-time capture consumer may use an attachment at a time.
    // Wait for networkCaptureReady before popping, stop the consumer before
    // detaching, and use CapturedAudioBlock::first_frame as the local engine
    // timeline tag rather than as a wire/session timestamp.
    NetworkCaptureAttachment attachNetworkCapture(
        RealtimeWakeSignal* wake_signal = nullptr,
        std::size_t wake_frames = 0) noexcept;
    void detachNetworkCapture(NetworkCaptureAttachment attachment) noexcept;
    bool networkCaptureReady(NetworkCaptureAttachment attachment) const noexcept;
    std::size_t networkCaptureDepth(NetworkCaptureAttachment attachment) const noexcept;
    CapturedAudioBlock popNetworkCapture(
        NetworkCaptureAttachment attachment,
        std::span<std::int32_t> output) noexcept;
    NetworkPlaybackTimelineSnapshot networkPlaybackTimelineSnapshot() const noexcept;
    audio::DeviceClockSample deviceClockSample() const noexcept;
    std::size_t networkPlaybackDepth() const noexcept;
    std::size_t networkPlaybackCallbackFrames() const noexcept;
    audio::PlaybackRecoveryState networkPlaybackRecoveryState() const noexcept;
    std::uint64_t networkPlaybackUnderrunFrames() const noexcept;
    std::size_t pushNetworkPlayback(std::span<const std::int32_t> input) noexcept;
    void requestNetworkPlaybackDrop(std::size_t frames) noexcept;
    void setNetworkPlaybackRatio(double ratio) noexcept;

    const EngineConfig* config() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

bool engine_command_set_text(EngineCommand& command, std::string_view text) noexcept;
bool engine_command_set_id(EngineCommand& command, std::string_view id) noexcept;
std::string_view engine_event_text(const EngineEvent& event) noexcept;
std::string_view engine_event_id(const EngineEvent& event) noexcept;

} // namespace jam2
