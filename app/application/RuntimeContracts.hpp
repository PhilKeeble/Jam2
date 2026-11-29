#pragma once

#include "audio_device.hpp"
#include "common.hpp"
#include "engine.hpp"
#include "network_session.hpp"
#include "stun.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

enum class Jam2MetronomeMode {
    SharedGrid,
    LeaderAudio,
    ListenerCompensated,
};

enum class Jam2TestInputMode {
    Off,
    Silence,
    Tone440,
    Pulse1s,
    MetroPulse,
};

enum class Jam2OsPriorityMode {
    Off,
    High,
};

enum class Jam2CaptureWakeMode {
    Native,
    PollOnly,
    Off,
    Automatic,
};

constexpr Jam2CaptureWakeMode jam2_resolve_capture_wake_mode(
    Jam2CaptureWakeMode requested, bool coreaudio) noexcept
{
    return requested == Jam2CaptureWakeMode::Automatic
        ? (coreaudio ? Jam2CaptureWakeMode::PollOnly : Jam2CaptureWakeMode::Native)
        : requested;
}

enum class Jam2ProfileApplication {
    Create,
    Join,
};

// Validated cold-path application configuration shared by the CLI parser,
// native GUI runtime, and explicit debug adapter. It is never read directly
// by the real-time callback.
struct Jam2RuntimeOptions {
    jam2::ConnectionStrategy connection_strategy = jam2::ConnectionStrategy::Stun;
    jam2::Endpoint rendezvous_server{"jam2gether.com", 40440};
    std::shared_ptr<jam2::NetworkDatagramTransport> datagram_transport;
    jam2::Endpoint bind{"0.0.0.0", 40440};
    jam2::Endpoint stun_server{"stun.l.google.com", jam2::stun::kDefaultPort};
    std::optional<jam2::Endpoint> public_endpoint;
    bool no_stun = false;
    int stun_timeout_ms = 1000;
    int stun_retries = 3;
    int wait_ms = 0;
    int stream_ms = 0;
    int stream_linger_ms = 100;
    bool arm_stream_on_first_peer = false;
    bool stats_enabled = false;
    int stats_interval_ms = 0;
    int stats_warmup_ms = 3000;
    int receive_work_packets = 64;
    int receive_service_us = 1000; // Zero disables the elapsed service limit.
    // CoreAudio publishes atomic readiness; its callback must not write to
    // the native wake pipe. Other audio backends retain native notifications.
    Jam2CaptureWakeMode capture_wake = Jam2CaptureWakeMode::Automatic;
    int capture_poll_us = 250;
    bool receive_timestamps = false;
    // No override selects connected BSD for macOS Server peer sockets and
    // ordinary BSD for shared Direct sockets and other platforms.
    std::optional<jam2::UdpBackend> udp_backend;
    jam2::UdpWaitMode udp_wait = jam2::UdpWaitMode::PlatformDefault;
    jam2::UdpServiceClass udp_service = jam2::UdpServiceClass::BestEffort;
    bool queued_receive = false;
    std::optional<std::filesystem::path> log_stats_dir;
    std::optional<std::filesystem::path> record_jam_folder;
    std::optional<int> socket_send_buffer;
    std::optional<int> socket_recv_buffer;
    int sample_rate = 48000;
    int frame_size = 128;
    jam2::NetworkAudioFormat network_audio_format = jam2::NetworkAudioFormat::Pcm24Mono;
    bool drift_correction = true;
    double drift_smoothing = 0.02;
    int drift_deadband_ppm = 0;
    int drift_max_correction_ppm = 500;
    bool metronome = false;
    bool metronome_transport_gated = false;
    int bpm = 120;
    double metronome_level = 1.0;
    jam2::metronome::ClickSound metronome_sound =
        jam2::metronome::ClickSound::Classic;
    Jam2MetronomeMode metronome_mode = Jam2MetronomeMode::SharedGrid;
    double metronome_compensation_max_ms = 250.0;
    double metronome_compensation_smoothing_ms = 750.0;
    double metronome_compensation_deadband_ms = 1.0;
    double metronome_compensation_slew_ms_per_sec = 40.0;
    double remote_level = 1.0;
    double send_level = 1.0;
    double output_level = 1.0;
    bool local_monitor = false;
    double local_monitor_level = 0.25;
    bool sample_time_playout = true;
    std::size_t playout_delay_frames = 0;
    std::size_t jitter_buffer_frames = 0;
    std::size_t jitter_buffer_max_frames = 0;
    bool adaptive_playback_cushion = false;
    std::size_t adaptive_playback_target_frames = 0;
    std::size_t adaptive_playback_min_frames = 0;
    std::size_t adaptive_playback_max_frames = 0;
    int adaptive_playback_release_ppm = 5000;
    int adaptive_playback_ratio_ramp_ms = 250;
    std::optional<std::uint64_t> session_id;
    std::optional<std::array<std::uint8_t, 16>> session_key;
    std::vector<jam2::Endpoint> mesh_peers;
    std::vector<std::uint64_t> mesh_peer_ids;
    bool mesh_peers_configured = false;
    std::optional<std::uint64_t> local_peer_id;
    std::optional<std::uint64_t> bootstrap_coordinator_peer_id;
    jam2::SessionBootstrapRole bootstrap_role = jam2::SessionBootstrapRole::Creator;
    std::optional<int> audio_device_id;
    jam2::audio::WasapiConfig wasapi;
    jam2::audio::CoreAudioConfig coreaudio;
    jam2::audio::SecondaryInputConfig secondary_input;
    bool headless_audio = false;
    int headless_clock_drift_ppm = 0;
    // Local tuning can differ from the creator-owned session profile.
    std::string profile_name;
    std::string session_profile_name;
    long audio_buffer_size = 0;
    jam2::audio::InputChannels input_channels = jam2::audio::InputChannels::Mono;
    jam2::audio::ChannelSelection channel_selection;
    std::size_t capture_ring_frames = 4096;
    std::size_t playback_ring_frames = 4096;
    std::size_t playback_prefill_frames = 0;
    std::size_t playback_max_frames = 0;
    Jam2TestInputMode test_input = Jam2TestInputMode::Off;
    Jam2OsPriorityMode os_priority = Jam2OsPriorityMode::High;
};

// Local listener-compensation tuning. These values are consumed only by the
// non-real-time network supervisor and are never serialized onto the wire.
struct Jam2MetronomeCompensationSettings {
    double maximum_ms = 250.0;
    double smoothing_ms = 750.0;
    double deadband_ms = 1.0;
    double slew_ms_per_second = 40.0;

    bool operator==(const Jam2MetronomeCompensationSettings&) const noexcept = default;
};

bool jam2_valid_metronome_compensation(
    const Jam2MetronomeCompensationSettings& settings) noexcept;
std::int64_t jam2_next_metronome_compensation_offset(
    std::int64_t current_offset_frames,
    std::int64_t base_offset_frames,
    std::int64_t requested_target_frames,
    double elapsed_ms,
    double sample_rate,
    const Jam2MetronomeCompensationSettings& settings) noexcept;

struct Jam2RuntimeStartup {
    jam2::Endpoint local_endpoint;
    std::optional<jam2::Endpoint> public_candidate;
    std::optional<std::filesystem::path> stats_csv;
};

struct Jam2OperationalPeer {
    std::uint64_t peer_id = 0;
    jam2::Endpoint endpoint;
    jam2::PeerEndpointState endpoint_state = jam2::PeerEndpointState::Candidate;
    bool receiving_audio = false;
    double gain_db = 0.0;
    int peak_ppm = 0;
    std::uint64_t endpoint_rebinds = 0;
    std::uint64_t liveness_reprobes = 0;
    std::uint64_t control_reprobes = 0;
    std::uint64_t last_authenticated_receive_age_ms = 0;
    std::uint64_t grid_assignment_revision = 0, grid_assignment_attempts = 0;
    bool grid_assignment_applied = false;
    std::uint64_t transport_grid_deferrals = 0;
    std::uint64_t transport_countdown_missed_packets = 0;
};

struct Jam2NetworkOperationalSnapshot {
    jam2::NetworkSessionContract contract;
    jam2::SessionBootstrapRole bootstrap_role = jam2::SessionBootstrapRole::Joiner;
    jam2::SessionBootstrapState bootstrap_state = jam2::SessionBootstrapState::Configured;
    std::uint64_t local_peer_id = 0;
    Jam2MetronomeCompensationSettings metronome_compensation;
    std::vector<Jam2OperationalPeer> peers;
    // True only when a quantized shared-grid action can be placed against the
    // currently mapped authority clock within two audio callbacks.
    bool transport_grid_ready = false;
    bool transport_recovery_pending = false;
    std::uint64_t transport_recoveries = 0, transport_recovery_source_frame = 0;
    std::uint64_t transport_recovery_retry_us = 0;
    std::int64_t grid_mapping_error_frames = 0;
    std::uint64_t grid_authority_beacon_interval_us = 0;
    std::uint64_t grid_authority_beacon_batches = 0, grid_authority_beacon_packets = 0;
    std::uint64_t grid_authority_phase_freshness_us = 0, grid_authority_phase_age_us = 0;
    bool grid_authority_phase_fresh = false;
    bool grid_assignment_reliable = false;
    std::uint64_t grid_assignment_revision = 0;
    std::uint64_t grid_assignment_pending_peers = 0, grid_assignment_applied_peers = 0;
    std::uint64_t grid_assignment_packets = 0, grid_assignment_retries = 0;
    std::uint64_t grid_assignment_acks_sent = 0, grid_assignment_acks_received = 0;
    std::uint64_t grid_assignment_invalid_acks = 0, grid_assignment_deferred = 0;
    std::uint64_t grid_assignment_retry_initial_us = 0, grid_assignment_retry_max_us = 0;
    std::uint64_t grid_assignment_recovery_requests = 0, grid_assignment_recovery_retry_us = 0;
    bool grid_assignment_recovery_pending = false;
};

struct Jam2IncomingAudioDelay {
    bool valid = false;
    double total_ms = 0.0;
    double network_ms = 0.0;
    double sample_rate = 0.0;
    std::uint64_t jitter_buffer_frames = 0;
    std::uint64_t mixer_queue_frames = 0;
    std::uint64_t playback_ring_frames = 0;
    std::uint64_t output_path_frames = 0;
    bool output_path_reported = false;
};

Jam2IncomingAudioDelay jam2_estimate_incoming_audio_delay(
    bool receiving_audio,
    double rtt_ms,
    bool has_rtt,
    double sample_rate,
    std::uint64_t jitter_buffer_frames,
    std::uint64_t mixer_queue_frames,
    std::uint64_t playback_ring_frames,
    long output_latency_frames,
    long fallback_audio_buffer_frames) noexcept;

struct Jam2PeerDiagnostics {
    std::uint64_t peer_id = 0;
    double rtt_ms = 0.0;
    bool has_rtt = false;
    double jitter_average_ms = 0.0;
    double packet_loss_percent = 0.0;
    std::uint64_t reordered_or_late_packets = 0;
    double drift_ppm = 0.0;
    bool drift_valid = false;
    Jam2IncomingAudioDelay incoming_audio;
};

struct ConnectionDiagnosticsSnapshot {
    std::uint64_t elapsed_ms = 0;
    std::uint64_t interval_ms = 0;
    std::vector<Jam2PeerDiagnostics> peers;
    double jitter_average_ms = 0.0;
    double jitter_max_ms = 0.0;
    double packet_loss_percent = 0.0;
    std::uint64_t received_packets = 0;
    std::uint64_t loss_events = 0;
    std::uint64_t loss_max_gap = 0;
    std::uint64_t reordered_or_late_packets = 0;
    std::uint64_t missing_audio_frames = 0;
    std::uint64_t late_audio_frames = 0;
    std::uint64_t packet_gap_over_4x = 0;
    std::uint64_t packet_gap_samples = 0;
    std::uint64_t output_underrun_frames = 0;
    std::uint64_t output_underrun_events = 0;
    double output_underrun_ms = 0.0;
    double output_underrun_burst_max_ms = 0.0;
    std::uint64_t callback_gap_over_2x = 0;
    std::uint64_t drift_clamped_samples = 0;
    double drift_abs_ppm_max = 0.0;
};

struct Jam2RuntimePeer {
    std::uint64_t peer_id = 0;
    jam2::Endpoint endpoint;

    bool operator==(const Jam2RuntimePeer& other) const noexcept
    {
        return peer_id == other.peer_id &&
            endpoint.host == other.endpoint.host &&
            endpoint.port == other.endpoint.port;
    }
};

struct Jam2PeerGainUpdate {
    std::uint64_t peer_id = 0;
    int gain_ppm = 1000000;
};

struct Jam2RuntimeHost {
    static constexpr std::size_t kCommandCapacity = 128;

    jam2::Engine* engine = nullptr;
    std::atomic<bool> stop_requested{false};
    // GUI preference read only on the network/control path.  Audio callbacks
    // never consult it.  Headless runtimes accept shared track transport by
    // default.
    std::atomic<bool> track_sync_enabled{true};
    // Scheduling readiness supplied by the non-real-time clock owner. Accepted
    // intents remain owned while the clock is unavailable; Stop still works.
    std::atomic<bool> transport_clock_available{true};
    // RecordStart uses the shared track transport packet shape, but may be
    // kept local even while ordinary play/stop transport remains shared.
    std::atomic<bool> recording_sync_enabled{true};
    // A lane take owns a stable local transport/grid snapshot from readiness
    // through finalisation. Network audio keeps flowing, but peer transport
    // and grid mutations must not alter the captured timeline underneath it.
    std::atomic<bool> lane_recording_isolation_enabled{false};
    std::function<void(const Jam2RuntimeStartup&)> startup;
    std::function<void(const Jam2NetworkOperationalSnapshot&)> network_snapshot;
    std::function<void(const ConnectionDiagnosticsSnapshot&)> connection_diagnostics;
    std::function<void(std::string_view)> log;
    std::function<void(std::string_view)> error;

    bool submitCommand(const jam2::EngineCommand& command) noexcept;
    bool submitPeerUpdate(const std::vector<Jam2RuntimePeer>& peers);
    void submitPeerReprobe() noexcept;
    bool submitPeerGain(std::uint64_t peer_id, int gain_ppm) noexcept;
    bool submitMetronomeCompensation(
        const Jam2MetronomeCompensationSettings& settings) noexcept;
    std::optional<std::vector<Jam2RuntimePeer>> takePeerUpdate();
    bool takePeerReprobe() noexcept;
    void submitGridAssignmentRecovery() noexcept;
    bool takeGridAssignmentRecovery() noexcept;
    std::vector<Jam2PeerGainUpdate> takePeerGains();
    std::optional<Jam2MetronomeCompensationSettings> takeMetronomeCompensation();
    std::optional<jam2::EngineCommand> takeCommand(std::uint64_t current_frame);
    std::uint64_t nextGridRequestId() noexcept;
    std::uint64_t nextTransportEventId() noexcept;
    void reset() noexcept;

private:
    std::mutex peer_mutex_;
    std::optional<std::vector<Jam2RuntimePeer>> peer_update_;
    std::atomic<bool> peer_reprobe_requested_{false};
    std::atomic<bool> grid_assignment_recovery_requested_{false};
    std::mutex command_mutex_;
    std::deque<jam2::EngineCommand> commands_;
    std::mutex peer_gain_mutex_;
    std::unordered_map<std::uint64_t, int> peer_gains_;
    std::mutex metronome_compensation_mutex_;
    std::optional<Jam2MetronomeCompensationSettings> metronome_compensation_;
    // The same authenticated peer identity survives Leave/Join while the
    // application stays open. Keep proposal identities monotonic across those
    // network-worker lifetimes so a coordinator cannot mistake a new request
    // for a replay from the previous attachment.
    std::atomic<std::uint64_t> grid_request_id_{0};
    std::atomic<std::uint64_t> transport_event_id_{0};
};

Jam2RuntimeOptions jam2_parse_runtime_options(
    int argc,
    char** argv,
    int start_index,
    Jam2ProfileApplication profile_application = Jam2ProfileApplication::Create);
jam2::EngineConfig jam2_make_engine_config(
    const Jam2RuntimeOptions& options,
    bool leader_audio_local_click);
bool jam2_engine_restart_required(
    const jam2::EngineConfig& active,
    const jam2::EngineConfig& requested) noexcept;

int jam2_run_network_runtime(Jam2RuntimeOptions options, Jam2RuntimeHost& host);
