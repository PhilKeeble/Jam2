#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "audio_ring.hpp"
#include "audio_clock.hpp"
#include "input_source.hpp"
#include "secondary_input.hpp"
#include "metronome.hpp"
#include "section_timing.hpp"
#include "playback_tempo.hpp"
#include "output_recorder.hpp"
#include "prepared_track_source.hpp"
#include "track_take_recorder.hpp"
#include "transport_timing.hpp"

namespace jam2 {

class RealtimeWakeSignal;

namespace audio {

struct RecordingMetronomeOverride {
    bool enabled = false;
    bool count_in = false;
    bool recording = false;
    std::uint64_t countdown_start_frame = 0;
    std::uint64_t recording_start_frame = 0;
    std::uint64_t stop_frame = 0;
    bool applies(std::uint64_t frame) const noexcept {
        return enabled && frame >= countdown_start_frame && (stop_frame == 0 || frame < stop_frame);
    }
    bool audible(std::uint64_t frame) const noexcept {
        return frame < recording_start_frame ? count_in : recording;
    }
};

inline constexpr bool metronome_output_allowed(
    bool enabled,
    bool localClickSuppressed,
    bool transportGated,
    bool transportPlaybackActive,
    bool recordingCountInActive) noexcept
{
    return enabled && !localClickSuppressed &&
        (!transportGated || transportPlaybackActive || recordingCountInActive);
}

enum class TrackTakeSource : std::uint8_t {
    Input = 0,
    CurrentJam = 1,
};

inline constexpr std::int32_t kTrackTakeIncludePrepared = 1 << 8;
inline constexpr std::int32_t kTrackTakeIncludeMetronome = 1 << 9;

// A binary active-channel decision at each audio block creates a discontinuity
// whenever the divisor changes. This stateful mixer instead gives each selected
// input its own slowly adapting noise floor and ramps channel weights sample by
// sample. Its normalized weighted average preserves unity gain for one sounding
// channel and cannot exceed the selected input sample range.
class SmoothedMonoDownmix final {
public:
    // These relative constants remain the policy for the offline block downmix.
    static constexpr double kRelativeOpen = 0.03162277660168379; // -30 dB
    static constexpr double kRelativeClose = 0.01584893192461114; // -36 dB
    static constexpr double kAbsoluteOpen = 0.000251188643150958; // -72 dBFS
    static constexpr double kAbsoluteClose = 0.000125892541179417; // -78 dBFS
    static constexpr double kInitialNoiseFloor = 0.000251188643150958; // -72 dBFS peak
    static constexpr double kMinimumNoiseFloor = 0.000015848931924611; // -96 dBFS peak
    static constexpr double kMaximumNoiseFloor = 0.003981071705534969; // -48 dBFS peak
    static constexpr double kNoiseOpenRatio = 5.011872336272722; // +14 dB
    static constexpr double kNoiseCloseRatio = 2.51188643150958; // +8 dB
    static constexpr double kWeightAttackSeconds = 0.004;
    static constexpr double kWeightReleaseSeconds = 0.045;
    static constexpr double kEnvelopeReleaseSeconds = 0.035;
    static constexpr double kNoiseFloorRiseSeconds = 0.750;
    static constexpr double kNoiseFloorFallSeconds = 3.000;

    void configure(std::size_t channels, double sampleRate, std::size_t blockFrames)
    {
        const double safeRate = sampleRate > 1.0 ? sampleRate : 48000.0;
        blockFrames_ = std::max<std::size_t>(blockFrames, 1U);
        const double blockSeconds = static_cast<double>(blockFrames_) / safeRate;
        weightAttack_ = 1.0 - std::exp(-blockSeconds / kWeightAttackSeconds);
        weightRelease_ = 1.0 - std::exp(-blockSeconds / kWeightReleaseSeconds);
        envelopeRelease_ = 1.0 - std::exp(-blockSeconds / kEnvelopeReleaseSeconds);
        noiseFloorRise_ = 1.0 - std::exp(-blockSeconds / kNoiseFloorRiseSeconds);
        noiseFloorFall_ = 1.0 - std::exp(-blockSeconds / kNoiseFloorFallSeconds);
        envelopes_.assign(channels, 0.0);
        noiseFloors_.assign(channels, kInitialNoiseFloor);
        weights_.assign(channels, 0.0);
        blockStarts_.assign(channels, 0.0);
        blockSteps_.assign(channels, 0.0);
        active_.assign(channels, 0U);
        blockStartWeightSum_ = 0.0;
        blockWeightStepSum_ = 0.0;
        effectiveWeight_ = 0.0;
        normalizationGain_ = 1.0;
        transitionCount_ = 0;
        maxGainChangePerBlock_ = 0.0;
    }

    void beginBlock(std::span<const double> peaks) noexcept
    {
        if (peaks.size() != weights_.size() || weights_.empty()) {
            return;
        }
        for (std::size_t channel = 0; channel < peaks.size(); ++channel) {
            const double peak = std::isfinite(peaks[channel]) ?
                std::abs(peaks[channel]) : 0.0;
            double& envelope = envelopes_[channel];
            envelope = peak >= envelope ?
                peak : envelope + (peak - envelope) * envelopeRelease_;
        }

        blockStartWeightSum_ = 0.0;
        double endWeightSum = 0.0;
        blockWeightStepSum_ = 0.0;
        for (std::size_t channel = 0; channel < weights_.size(); ++channel) {
            const bool wasActive = active_[channel] != 0U;
            const double envelope = envelopes_[channel];
            const double noiseFloor = noiseFloors_[channel];
            const double openThreshold = std::max(
                kAbsoluteOpen, noiseFloor * kNoiseOpenRatio);
            const double closeThreshold = std::max(
                kAbsoluteClose, noiseFloor * kNoiseCloseRatio);
            const bool active = wasActive ?
                envelope >= closeThreshold :
                envelope >= openThreshold;
            if (active != wasActive) {
                active_[channel] = active ? 1U : 0U;
                ++transitionCount_;
            }

            // A sounding channel never teaches the estimator that a held note
            // is its noise floor. Closed channels track persistent interface or
            // microphone noise without coupling their decision to louder inputs.
            if (!active) {
                const double peak = std::isfinite(peaks[channel]) ?
                    std::abs(peaks[channel]) : 0.0;
                const double targetFloor = std::clamp(
                    peak, kMinimumNoiseFloor, kMaximumNoiseFloor);
                const double coefficient = targetFloor > noiseFloor ?
                    noiseFloorRise_ : noiseFloorFall_;
                noiseFloors_[channel] = std::clamp(
                    noiseFloor + (targetFloor - noiseFloor) * coefficient,
                    kMinimumNoiseFloor,
                    kMaximumNoiseFloor);
            }

            const double start = weights_[channel];
            const double target = active ? 1.0 : 0.0;
            const double coefficient = target > start ? weightAttack_ : weightRelease_;
            const double end = std::clamp(
                start + (target - start) * coefficient, 0.0, 1.0);
            blockStarts_[channel] = start;
            blockSteps_[channel] = (end - start) / static_cast<double>(blockFrames_);
            weights_[channel] = end;
            blockStartWeightSum_ += start;
            endWeightSum += end;
            blockWeightStepSum_ += blockSteps_[channel];
        }

        const double startGain = 1.0 / std::max(1.0, blockStartWeightSum_);
        normalizationGain_ = 1.0 / std::max(1.0, endWeightSum);
        maxGainChangePerBlock_ = std::max(
            maxGainChangePerBlock_, std::abs(normalizationGain_ - startGain));
        effectiveWeight_ = endWeightSum;
    }

    double weightAt(std::size_t channel, std::size_t frame) const noexcept
    {
        if (channel >= blockStarts_.size()) {
            return 0.0;
        }
        const double offset = static_cast<double>(
            std::min(frame + 1U, blockFrames_));
        return std::clamp(
            blockStarts_[channel] + blockSteps_[channel] * offset,
            0.0,
            1.0);
    }

    double normalizationAt(std::size_t frame) const noexcept
    {
        const double offset = static_cast<double>(
            std::min(frame + 1U, blockFrames_));
        const double weightSum = blockStartWeightSum_ + blockWeightStepSum_ * offset;
        return 1.0 / std::max(1.0, weightSum);
    }

    std::size_t channelCount() const noexcept { return weights_.size(); }
    double effectiveWeight() const noexcept { return effectiveWeight_; }
    double normalizationGain() const noexcept { return normalizationGain_; }
    std::uint64_t transitionCount() const noexcept { return transitionCount_; }
    double maxGainChangePerBlock() const noexcept { return maxGainChangePerBlock_; }
    double channelWeight(std::size_t channel) const noexcept
    {
        return channel < weights_.size() ? weights_[channel] : 0.0;
    }
    double channelNoiseFloor(std::size_t channel) const noexcept
    {
        return channel < noiseFloors_.size() ? noiseFloors_[channel] : 0.0;
    }

private:
    std::vector<double> envelopes_;
    std::vector<double> noiseFloors_;
    std::vector<double> weights_;
    std::vector<double> blockStarts_;
    std::vector<double> blockSteps_;
    std::vector<std::uint8_t> active_;
    std::size_t blockFrames_ = 1;
    double weightAttack_ = 1.0;
    double weightRelease_ = 1.0;
    double envelopeRelease_ = 1.0;
    double noiseFloorRise_ = 1.0;
    double noiseFloorFall_ = 1.0;
    double blockStartWeightSum_ = 0.0;
    double blockWeightStepSum_ = 0.0;
    double effectiveWeight_ = 0.0;
    double normalizationGain_ = 1.0;
    std::uint64_t transitionCount_ = 0;
    double maxGainChangePerBlock_ = 0.0;
};

// Offline system-loopback capture retains its existing block fold-down. The
// real-time device input path must use SmoothedMonoDownmix instead.
inline bool block_downmix_channel_active(double peak, double loudestPeak) noexcept
{
    return loudestPeak > 0.0 &&
        peak >= loudestPeak * SmoothedMonoDownmix::kRelativeOpen;
}

inline std::size_t block_downmix_active_channels(
    std::span<const double> peaks) noexcept
{
    double loudest = 0.0;
    for (double peak : peaks) {
        loudest = std::max(loudest, std::abs(peak));
    }
    std::size_t active = 0;
    for (double peak : peaks) {
        if (block_downmix_channel_active(std::abs(peak), loudest)) {
            ++active;
        }
    }
    return active;
}

class PlaybackRatioSmoother final {
public:
    void reset() noexcept
    {
        currentPpm_ = 1000000.0;
        stepPpm_ = 0.0;
        remainingFrames_ = 0;
        targetPpm_ = 1000000;
    }

    void setTargetPpm(int targetPpm, std::uint64_t rampFrames) noexcept
    {
        targetPpm = std::clamp(targetPpm, 500000, 2000000);
        if (targetPpm == targetPpm_) {
            return;
        }
        targetPpm_ = targetPpm;
        if (rampFrames == 0) {
            currentPpm_ = static_cast<double>(targetPpm_);
            stepPpm_ = 0.0;
            remainingFrames_ = 0;
            return;
        }
        remainingFrames_ = rampFrames;
        stepPpm_ = (static_cast<double>(targetPpm_) - currentPpm_) /
            static_cast<double>(remainingFrames_);
    }

    double nextRatio() noexcept
    {
        if (remainingFrames_ > 0) {
            currentPpm_ += stepPpm_;
            --remainingFrames_;
            if (remainingFrames_ == 0) {
                currentPpm_ = static_cast<double>(targetPpm_);
                stepPpm_ = 0.0;
            }
        }
        return currentPpm_ / 1000000.0;
    }

    bool steadyUnity() const noexcept
    {
        return remainingFrames_ == 0 && targetPpm_ == 1000000 &&
            std::abs(currentPpm_ - 1000000.0) < 0.5;
    }

    bool ramping() const noexcept { return remainingFrames_ != 0; }

    int appliedPpm() const noexcept
    {
        return std::clamp(
            static_cast<int>(std::llround(currentPpm_)), 500000, 2000000);
    }

private:
    double currentPpm_ = 1000000.0;
    double stepPpm_ = 0.0;
    std::uint64_t remainingFrames_ = 0;
    int targetPpm_ = 1000000;
};

enum class EndpointDirection : std::uint8_t { Duplex, Input, Output };

struct DeviceInfo {
    int id = 0;
    std::string backend;
    std::string name;
    std::string clsid;
    std::string driver_path;
    std::string endpoint_id;
    EndpointDirection direction = EndpointDirection::Duplex;
    std::size_t channel_count = 0;
    long minimum_period_frames = 0;
    long default_period_frames = 0;
    std::size_t input_channel_count = 0;
    std::size_t output_channel_count = 0;
};

inline const std::string& stable_device_id(const DeviceInfo& device) noexcept
{
    return !device.endpoint_id.empty() ? device.endpoint_id :
        (!device.clsid.empty() ? device.clsid : device.name);
}

struct WasapiConfig {
    // Empty input selects playback-only. IDs are opaque MMDevice endpoint IDs.
    std::string input_endpoint_id;
    std::string output_endpoint_id;
    int capture_target_ms = 20;
    int capture_capacity_ms = 200;
    int capture_max_correction_ppm = 2000;
    bool operator==(const WasapiConfig&) const = default;
};

enum class AudioDeviceSetup : std::uint8_t { SingleDevice, SeparateInputOutput };

struct CoreAudioConfig {
    AudioDeviceSetup setup = AudioDeviceSetup::SingleDevice;
    std::string output_device_uid;
    std::string input_device_uid; // Empty in separate mode means playback only.
    bool operator==(const CoreAudioConfig&) const = default;
};

struct DeviceTestResult {
    DeviceInfo device;
    double current_sample_rate = 0.0;
    std::array<bool, 2> sample_rate_supported{};
    std::array<bool, 4> buffer_size_supported{};
    std::vector<long> shared_period_frames;
    long minimum_period_frames = 0;
    long default_period_frames = 0;
    double mix_sample_rate = 0;
};

inline constexpr std::array<int, 2> kTestSampleRates{44100, 48000};
inline constexpr std::array<long, 4> kTestBufferSizes{32, 64, 128, 256};

enum class DriverOutputReadyStatus : int {
    NotApplicable = 0,
    Active = 1,
    Unsupported = 2,
    Error = 3,
};

inline constexpr const char* driver_output_ready_status_text(
    DriverOutputReadyStatus status) noexcept
{
    switch (status) {
    case DriverOutputReadyStatus::NotApplicable: return "not-applicable";
    case DriverOutputReadyStatus::Active: return "active";
    case DriverOutputReadyStatus::Unsupported: return "unsupported";
    case DriverOutputReadyStatus::Error: return "error";
    }
    return "error";
}

struct MetronomeConfig {
    bool enabled = false;
    int bpm = 120;
    double level = 0.20;
};

// Acceleration remains user-configured. Cancelling queue release must not
// keep consuming its safety runway for the full (normally 250 ms) ramp.
inline constexpr int kPlaybackReleaseReturnRampMs = 50;

class RecordingCalibrationCapture;

struct StreamControl {
    metronome::SectionTimingExchange section_timing;
    SecondaryInputBuffer* secondary_input = nullptr; // Engine-owned; primary callback is the sole reader.
    std::atomic<bool> metronome_enabled{false};
    std::atomic<bool> metronome_transport_gated{false};
    std::atomic<unsigned> recording_metronome_flags{0};
    std::atomic<std::uint64_t> recording_metronome_countdown_frame{0};
    std::atomic<std::uint64_t> recording_metronome_start_frame{0};
    std::atomic<std::uint64_t> recording_metronome_stop_frame{0};
    std::atomic<bool> transport_playback_active{false};
    std::atomic<int> metronome_bpm{120};
    std::atomic<int> metronome_beats_per_bar{4};
    std::atomic<int> metronome_division{1};
    std::atomic<int> metronome_beat_unit{4};
    std::atomic<int> metronome_tempo_pulse_units{1};
    std::atomic<int> metronome_step_count{4};
    std::atomic<std::uint64_t> metronome_play_mask_low{0x0fULL};
    std::atomic<std::uint64_t> metronome_play_mask_high{0};
    std::atomic<std::uint64_t> metronome_accent_mask_low{0x01ULL};
    std::atomic<std::uint64_t> metronome_accent_mask_high{0};
    std::atomic<int> metronome_level_ppm{200000};
    std::atomic<int> metronome_sound{
        static_cast<int>(metronome::ClickSound::Classic)};
    std::atomic<int> remote_level_ppm{1000000};
    std::atomic<bool> local_monitor_enabled{false};
    std::atomic<int> local_monitor_level_ppm{250000};
    std::atomic<int> send_level_ppm{1000000};
    std::atomic<int> output_level_ppm{1000000};
    std::atomic<int> playback_ratio_ppm{1000000};
    std::atomic<int> playback_ratio_applied_ppm{1000000};
    // Actual extra source advances on fully supplied callbacks. Interpolation
    // prefetch and concealed underrun frames are excluded; cumulative per device.
    std::atomic<std::uint64_t> playback_extra_consumed_frames{0};
    std::atomic<bool> playback_ratio_ramping{false};
    std::atomic<std::uint64_t> playback_ratio_ramp_frames{0};
    // Zero leaves the general ramp unchanged for standalone/custom backends.
    std::atomic<std::uint64_t> playback_release_return_ramp_frames{0};
    std::atomic<int> metronome_mode{0};
    std::atomic<bool> leader_audio_local_click{false};
    std::atomic<std::int32_t> track_take_options{0};
    std::atomic<std::uint64_t> metronome_epoch_sample_time{0};
    std::atomic<double> metronome_epoch_source_position{-1.0};
    std::atomic<bool> metronome_epoch_valid{false};
    // Nominal clock mapping is separate from the listener's output compensation.
    std::atomic<std::int64_t> metronome_clock_offset_frames{0};
    std::atomic<std::int64_t> metronome_render_offset_frames{0};
    std::atomic<int> musical_rate_ppm{1000000};
    std::atomic<std::uint64_t> musical_rate_anchor_frame{0};
    std::atomic<double> musical_rate_anchor_position{0.0};
    std::atomic<int> pending_musical_rate_ppm{1000000};
    std::atomic<std::uint64_t> pending_musical_rate_anchor_frame{0};
    std::atomic<double> pending_musical_rate_anchor_position{0.0};
    std::atomic<std::uint64_t> musical_rate_commit_raw_frame{0};
    std::atomic<std::uint64_t> musical_rate_revision{0};
    std::atomic<double> pending_grid_epoch_source_position{-1.0};
    std::atomic<std::uint64_t> pending_grid_epoch_frame{0};
    // Click-render-thread cache. A concurrent publication is skipped for one
    // block instead of waiting or observing a partially written tempo pair.
    PlaybackTempo render_tempo_before{};
    PlaybackTempo render_tempo_after{};
    std::uint64_t render_tempo_commit_raw_frame = 0;
    double render_grid_epoch_source_position = 0.0;
    double render_pending_grid_epoch_source_position = -1.0;
    std::uint64_t render_pending_grid_epoch_frame = 0;
    // The network epoch remains continuous. Prepared Play establishes a
    // separate song-relative origin used only for local click-pattern phase.
    std::atomic<std::uint64_t> metronome_pattern_origin_frame{0};
    std::atomic<double> metronome_pattern_origin_position{0.0};
    std::atomic<bool> metronome_pattern_origin_position_valid{false};
    std::atomic<bool> metronome_pattern_origin_valid{false};
    std::atomic<std::uint64_t> metronome_pattern_scheduled_origin_raw_frame{0};
    std::atomic<std::uint64_t> metronome_pattern_scheduled_source_frame{0};
    std::atomic<std::uint64_t> metronome_pattern_source_frame{0};
    std::atomic<std::uint64_t> metronome_pattern_source_start_seen{0};
    std::atomic<bool> recording_count_in_active{false};
    // Playback count-ins use the recording count-in voice even when the
    // normal metronome is off, then become silent at the play boundary.
    std::atomic<bool> playback_count_in_active{false};
    std::atomic<std::uint64_t> recording_count_in_start_frame{0};
    std::atomic<std::uint64_t> recording_count_in_target_frame{0};
    // Odd while the real-time callback may be changing both the engine frame
    // and playback-ring depth, even at an OS scheduling boundary. Readers use
    // this generation as a seqlock and never combine values from two callbacks.
    std::atomic<std::uint64_t> audio_callback_generation{0};
    std::atomic<std::uint64_t> device_clock_frame{0};
    std::atomic<std::uint64_t> device_clock_time_us{0};
    std::atomic<std::uint64_t> engine_frame_counter{0};
    // The callback is the capture-ring producer and the only side allowed to
    // reset it. A network attachment publishes a generation; the callback
    // acknowledges that generation at a frame boundary, discards stale local
    // data, and publishes the first authoritative capture frame.
    std::atomic<bool> network_capture_requested_enabled{false};
    std::atomic<bool> network_capture_enabled{false};
    std::atomic<std::uint64_t> network_capture_generation_requested{0};
    std::atomic<std::uint64_t> network_capture_generation_applied{0};
    std::atomic<std::uint64_t> network_capture_epoch_frame{0};
    std::uint64_t network_capture_callback_frame = 0; // callback writer only
    std::atomic<std::uint64_t> network_capture_stale_frames_discarded{0};
    std::atomic<RealtimeWakeSignal*> network_capture_wake_signal{nullptr};
    std::atomic<std::size_t> network_capture_wake_frames{0};
    std::atomic<bool> network_playback_enabled{false};
    std::atomic<bool> network_playback_enabled_applied{false};
    std::atomic<bool> pitch_analysis_enabled{false};
    std::atomic<std::uint32_t> input_latency_frames{0};
    std::atomic<std::uint32_t> output_latency_frames{0};
    std::atomic<int> driver_output_ready_status{
        static_cast<int>(DriverOutputReadyStatus::NotApplicable)};
    std::atomic<long> driver_output_ready_error{0};
    std::atomic<long> driver_output_ready_latency_reduction_frames{0};
    std::atomic<std::int64_t> recording_latency_adjustment_frames{0};
    std::atomic<std::int64_t> device_recording_calibration_frames{0};
    RecordingCalibrationCapture* recording_calibration = nullptr; // owned by Engine
    std::atomic<std::uint64_t> recording_latency_compensation_frames{0};
    std::atomic<int> test_input_mode{0};
    std::atomic<int> test_input_level_ppm{125000};
    std::atomic<int> input_peak_ppm{0};
    std::atomic<int> send_peak_ppm{0};
    std::atomic<int> monitor_peak_ppm{0};
    std::atomic<int> remote_peak_ppm{0};
    std::atomic<int> prepared_track_peak_ppm{0};
    std::atomic<int> metronome_peak_ppm{0};
    std::atomic<int> output_peak_ppm{0};
    std::atomic<int> gui_input_peak_ppm{0};
    std::atomic<int> gui_send_peak_ppm{0};
    std::atomic<int> gui_monitor_peak_ppm{0};
    std::atomic<int> gui_remote_peak_ppm{0};
    std::atomic<int> gui_prepared_track_peak_ppm{0};
    std::atomic<int> gui_metronome_peak_ppm{0};
    std::atomic<int> gui_output_peak_ppm{0};
    std::atomic<std::uint64_t> output_clipped_samples{0};
    std::atomic<int> input_downmix_selected_channels{1};
    std::atomic<int> input_downmix_effective_weight_ppm{1000000};
    std::atomic<int> input_downmix_normalization_gain_ppm{1000000};
    std::atomic<std::uint64_t> input_downmix_transition_count{0};
    std::atomic<int> input_downmix_max_gain_change_per_block_ppm{0};
    std::array<std::atomic<int>, 4> input_downmix_channel_weight_ppm{
        std::atomic<int>{1000000},
        std::atomic<int>{0},
        std::atomic<int>{0},
        std::atomic<int>{0},
    };
    std::array<std::atomic<int>, 4> input_downmix_channel_noise_floor_ppm{
        std::atomic<int>{251},
        std::atomic<int>{251},
        std::atomic<int>{251},
        std::atomic<int>{251},
    };
    // Published before stream startup and retained for the stream lifetime.
    // Source configuration itself uses the router's lock-free atomics.
    InputSourceRouter* input_source_router = nullptr;
    PreparedTrackSource* prepared_source = nullptr;
    LiveLoopOverdub* live_overdub = nullptr;
    std::atomic<std::uint64_t> prepared_source_frame{0};
    std::atomic<std::uint64_t> prepared_source_scheduled_start_frame{0};
    std::atomic<std::uint64_t> prepared_source_actual_start_frame{0};
    std::atomic<std::uint64_t> prepared_source_underruns{0};
    std::atomic<std::uint64_t> prepared_source_busy_events{0};
};

inline RecordingMetronomeOverride recording_metronome_override(const StreamControl& control) noexcept
{
    const auto flags = control.recording_metronome_flags.load(std::memory_order_acquire);
    return {bool(flags & 1), bool(flags & 2), bool(flags & 4),
        control.recording_metronome_countdown_frame.load(std::memory_order_relaxed),
        control.recording_metronome_start_frame.load(std::memory_order_relaxed),
        control.recording_metronome_stop_frame.load(std::memory_order_relaxed)};
}
inline void set_recording_metronome_override(StreamControl& control, const RecordingMetronomeOverride& policy) noexcept
{
    control.recording_metronome_flags.store(0, std::memory_order_release);
    control.recording_metronome_countdown_frame.store(policy.countdown_start_frame, std::memory_order_relaxed);
    control.recording_metronome_start_frame.store(policy.recording_start_frame, std::memory_order_relaxed);
    control.recording_metronome_stop_frame.store(policy.stop_frame, std::memory_order_relaxed);
    control.recording_metronome_flags.store(policy.enabled ? 1U | (policy.count_in ? 2U : 0U) | (policy.recording ? 4U : 0U) : 0U,
                                            std::memory_order_release);
}

inline PlaybackTempo current_playback_tempo(const StreamControl& control) noexcept
{
    return {control.musical_rate_ppm.load(std::memory_order_relaxed),
        control.musical_rate_anchor_frame.load(std::memory_order_relaxed),
        control.musical_rate_anchor_position.load(std::memory_order_relaxed)};
}

inline PlaybackTempo pending_playback_tempo(const StreamControl& control) noexcept
{
    return {control.pending_musical_rate_ppm.load(std::memory_order_relaxed),
        control.pending_musical_rate_anchor_frame.load(std::memory_order_relaxed),
        control.pending_musical_rate_anchor_position.load(std::memory_order_relaxed)};
}

inline PlaybackTempo playback_tempo_at(const StreamControl& control, std::uint64_t rawFrame) noexcept
{
    const auto target = control.musical_rate_commit_raw_frame.load(std::memory_order_acquire);
    return target != 0 && rawFrame >= target ? pending_playback_tempo(control)
        : current_playback_tempo(control);
}

inline std::uint64_t metronome_musical_frame_from_raw(
    std::uint64_t rawFrame,
    std::int64_t renderOffsetFrames) noexcept
{
    return jam2::transport_musical_frame_from_raw(
        rawFrame, renderOffsetFrames);
}

inline void schedule_metronome_pattern_origin(
    StreamControl& control, std::uint64_t rawFrame, std::uint64_t sourceFrame) noexcept
{
    control.metronome_pattern_scheduled_source_frame.store(sourceFrame, std::memory_order_relaxed);
    control.metronome_pattern_scheduled_origin_raw_frame.store(rawFrame, std::memory_order_release);
}

inline bool metronome_pattern_position(
    StreamControl& control,
    std::uint64_t rawFrame,
    std::uint64_t musicalFrame,
    bool epochValid,
    std::uint64_t epochFrame,
    std::uint64_t& position) noexcept
{
    const bool countInActive =
        control.recording_count_in_active.load(std::memory_order_acquire);
    const std::uint64_t countInStart =
        control.recording_count_in_start_frame.load(std::memory_order_relaxed);
    const std::uint64_t countInTarget =
        control.recording_count_in_target_frame.load(std::memory_order_relaxed);
    if (countInActive && rawFrame >= countInStart && rawFrame < countInTarget) {
        position = rawFrame - countInStart;
        return true;
    }

    const std::uint64_t scheduledOrigin =
        control.metronome_pattern_scheduled_origin_raw_frame.load(
            std::memory_order_acquire);
    if (scheduledOrigin != 0 && rawFrame >= scheduledOrigin) {
        const std::int64_t offset =
            control.metronome_render_offset_frames.load(std::memory_order_relaxed);
        control.metronome_pattern_origin_frame.store(
            metronome_musical_frame_from_raw(scheduledOrigin, offset),
            std::memory_order_relaxed);
        control.metronome_pattern_origin_position.store(
            playback_tempo_at(control, scheduledOrigin).position(
                metronome_musical_frame_from_raw(scheduledOrigin, offset)) -
                static_cast<double>(control.metronome_pattern_scheduled_source_frame.load(std::memory_order_relaxed)) *
                    playback_tempo_at(control, scheduledOrigin).rate(), std::memory_order_relaxed);
        control.metronome_pattern_origin_position_valid.store(true, std::memory_order_relaxed);
        control.metronome_pattern_origin_valid.store(true, std::memory_order_relaxed);
        control.metronome_pattern_scheduled_origin_raw_frame.store(
            0, std::memory_order_relaxed);
    }

    const bool originValid =
        control.metronome_pattern_origin_valid.load(std::memory_order_relaxed);
    const std::uint64_t origin = originValid
        ? control.metronome_pattern_origin_frame.load(std::memory_order_relaxed)
        : epochFrame;
    if ((originValid || epochValid) && musicalFrame < origin) {
        return false;
    }
    const double originPosition = originValid && control.metronome_pattern_origin_position_valid.load(std::memory_order_relaxed)
        ? control.metronome_pattern_origin_position.load(std::memory_order_relaxed)
        : static_cast<double>(originValid || epochValid ? origin : 0);
    const auto tempo = playback_tempo_at(control, rawFrame);
    const auto originFrame = originValid || epochValid ? origin : 0ULL;
    if (tempo.rate_ppm == 1000000 && tempo.anchor_frame == 0 && tempo.anchor_position == 0.0 &&
        originPosition == static_cast<double>(originFrame)) position = musicalFrame - originFrame;
    else position = static_cast<std::uint64_t>(std::clamp(
        tempo.position(musicalFrame) - originPosition,
        0.0, static_cast<double>((std::numeric_limits<std::uint64_t>::max)() - 2048ULL)));
    return true;
}

inline void reset_metronome_pattern_origin(StreamControl& control) noexcept
{
    control.metronome_pattern_origin_position_valid.store(false, std::memory_order_relaxed);
    control.metronome_pattern_origin_valid.store(false, std::memory_order_relaxed);
    control.metronome_pattern_scheduled_origin_raw_frame.store(
        0, std::memory_order_relaxed);
    control.metronome_pattern_scheduled_source_frame.store(0, std::memory_order_relaxed);
    control.metronome_pattern_source_start_seen.store(
        control.prepared_source_actual_start_frame.load(std::memory_order_relaxed),
        std::memory_order_relaxed);
}

inline int downmix_unit_to_ppm(double value) noexcept
{
    return std::clamp(
        static_cast<int>(std::llround(value * 1000000.0)),
        0,
        4000000);
}

inline void publish_downmix_diagnostics(
    StreamControl& control,
    const SmoothedMonoDownmix& downmix) noexcept
{
    control.input_downmix_selected_channels.store(
        static_cast<int>(downmix.channelCount()), std::memory_order_relaxed);
    control.input_downmix_effective_weight_ppm.store(
        downmix_unit_to_ppm(downmix.effectiveWeight()), std::memory_order_relaxed);
    control.input_downmix_normalization_gain_ppm.store(
        downmix_unit_to_ppm(downmix.normalizationGain()), std::memory_order_relaxed);
    control.input_downmix_transition_count.store(
        downmix.transitionCount(), std::memory_order_relaxed);
    control.input_downmix_max_gain_change_per_block_ppm.store(
        downmix_unit_to_ppm(downmix.maxGainChangePerBlock()), std::memory_order_relaxed);
    for (std::size_t channel = 0;
         channel < control.input_downmix_channel_weight_ppm.size();
         ++channel) {
        control.input_downmix_channel_weight_ppm[channel].store(
            downmix_unit_to_ppm(downmix.channelWeight(channel)),
            std::memory_order_relaxed);
        control.input_downmix_channel_noise_floor_ppm[channel].store(
            downmix_unit_to_ppm(downmix.channelNoiseFloor(channel)),
            std::memory_order_relaxed);
    }
}

enum class InputChannels {
    Mono = 1,
    Stereo = 2,
};

struct ChannelSelection {
    std::vector<int> input{0};
    std::vector<int> output{0, 1};
};

ChannelSelection automatic_wasapi_channels(const WasapiConfig& config, std::span<const DeviceInfo> devices);

struct StreamInfo {
    SecondaryInputConfig secondary_input;
    DeviceInfo device;
    double sample_rate = 0.0;
    long buffer_size = 0;
    long maximum_callback_frames = 0;
    bool variable_callback_frames = false;
    long input_latency_frames = 0;
    long output_latency_frames = 0;
    long input_device_latency_frames = 0;
    long input_safety_offset_frames = 0;
    long input_stream_latency_frames = 0;
    long output_device_latency_frames = 0;
    long output_safety_offset_frames = 0;
    long output_stream_latency_frames = 0;
    std::size_t input_stream_count = 0;
    std::size_t output_stream_count = 0;
    bool processor_overload_listener_active = false;
    long processor_overload_listener_error = 0;
    bool abnormal_stop_listener_active = false;
    long abnormal_stop_listener_error = 0;
    InputChannels input_channels = InputChannels::Mono;
    ChannelSelection channels;
    std::string sample_format;
    WasapiConfig wasapi;
    CoreAudioConfig coreaudio;
    bool private_aggregate = false;
    bool input_drift_compensation = false;
    std::string input_device_name;
    std::string secondary_input_device_name;
    std::vector<DeviceInfo> coreaudio_devices;
    ChannelSelection coreaudio_channels;
    double input_mix_sample_rate = 0;
    double output_mix_sample_rate = 0;
    long input_period_frames = 0;
    long output_period_frames = 0;
    long input_buffer_frames = 0;
    long output_buffer_frames = 0;
    bool low_latency_shared = false;
    long shared_fallback_error = 0;
    bool realtime_scheduling_active = false;
    long realtime_scheduling_error = 0;
    RecoveryPaddingPolicy recovery_padding_policy = RecoveryPaddingPolicy::LearnedCushion;
};

enum class DeviceRecoveryState : std::uint8_t { Running, WaitingForDevice, Reopening, Stopped };
inline const char* device_recovery_state_name(DeviceRecoveryState state) noexcept {
    switch (state) {
    case DeviceRecoveryState::Running: return "running";
    case DeviceRecoveryState::WaitingForDevice: return "waiting-for-device";
    case DeviceRecoveryState::Reopening: return "reopening";
    case DeviceRecoveryState::Stopped: return "stopped";
    }
    return "unknown";
}

struct DeviceStreamStatus {
    bool failed = false;
    long error = 0;
    std::uint64_t capture_discontinuities = 0;
    std::uint64_t invalid_timestamps = 0;
    std::uint64_t capture_underrun_frames = 0;
    std::uint64_t capture_overrun_frames = 0;
    std::uint64_t capture_resets = 0;
    std::size_t capture_queued_frames = 0;
    std::size_t render_padding_frames = 0;
    int capture_correction_ppm = 0;
    DeviceRecoveryState recovery_state = DeviceRecoveryState::Running;
    std::uint64_t callback_age_us = 0;
    std::uint64_t recovery_events = 0, reopen_attempts = 0, recovery_completions = 0;
    std::uint64_t recovery_duration_us = 0, software_clock_frames = 0;
    std::uint32_t callback_timeout_ms = 0, retry_min_ms = 0, retry_max_ms = 0;
    std::array<char, 192> recovery_error{};
};

struct CallbackTimingStats {
    std::uint64_t interval_min_us = 0;
    std::uint64_t interval_sum_us = 0;
    std::uint64_t interval_max_us = 0;
    std::uint64_t interval_samples = 0;
    std::uint64_t gap_over_1_1x_count = 0;
    std::uint64_t gap_over_1_5x_count = 0;
    std::uint64_t gap_over_2x_count = 0;
    std::uint64_t work_min_us = 0;
    std::uint64_t work_sum_us = 0;
    std::uint64_t work_max_us = 0;
    std::uint64_t work_samples = 0;
    std::uint64_t frame_min = 0;
    std::uint64_t frame_max = 0;
    std::uint64_t frame_samples = 0;
    std::uint64_t frame_capacity_exceeded = 0;
    std::uint64_t processor_overloads = 0;
    std::uint64_t abnormal_stops = 0;
    std::uint64_t timestamp_callbacks = 0;
    std::uint64_t timestamp_invalid_callbacks = 0;
    std::uint64_t cycle_to_callback_min_ns = 0;
    std::uint64_t cycle_to_callback_sum_ns = 0;
    std::uint64_t cycle_to_callback_max_ns = 0;
    std::uint64_t cycle_to_callback_samples = 0;
    std::uint64_t input_to_cycle_min_ns = 0;
    std::uint64_t input_to_cycle_sum_ns = 0;
    std::uint64_t input_to_cycle_max_ns = 0;
    std::uint64_t input_to_cycle_samples = 0;
    std::uint64_t cycle_to_output_min_ns = 0;
    std::uint64_t cycle_to_output_sum_ns = 0;
    std::uint64_t cycle_to_output_max_ns = 0;
    std::uint64_t cycle_to_output_samples = 0;
    std::uint64_t cycle_jitter_min_ns = 0;
    std::uint64_t cycle_jitter_sum_ns = 0;
    std::uint64_t cycle_jitter_max_ns = 0;
    std::uint64_t cycle_jitter_samples = 0;
};

class DeviceStream {
public:
    virtual ~DeviceStream() = default;
    DeviceStream(const DeviceStream&) = delete;
    DeviceStream& operator=(const DeviceStream&) = delete;

    virtual long callbacks() const = 0;
    virtual bool playback_prefilled() const = 0;
    virtual StreamInfo info() const = 0;
    virtual CallbackTimingStats callback_timing_stats() const = 0;
    virtual DeviceStreamStatus status() const noexcept { return {}; }
    virtual SecondaryInputStatus secondary_input_status() const noexcept { return {}; }

protected:
    DeviceStream() = default;
};

std::vector<DeviceInfo> list_devices();
DeviceTestResult test_device(int id);
std::unique_ptr<DeviceStream> start_duplex_stream(
    int id,
    double requested_sample_rate,
    long buffer_size,
    InputChannels input_channels,
    ChannelSelection channels,
    MonoRingBuffer& capture_ring,
    MonoRingBuffer& pitch_ring,
    MonoRingBuffer& playback_ring,
    std::size_t playback_prefill_frames,
    StreamControl& control,
    OutputRecorder* recorder,
    TrackTakeRecorder* track_take_recorder = nullptr,
    const WasapiConfig& wasapi = {},
    const CoreAudioConfig& coreaudio = {},
    const SecondaryInputConfig& secondary = {});

// Called once per device callback before capture is pushed. This is fixed-work,
// allocation-free, lock-free, and is shared by real and headless devices.
bool prepare_network_capture_callback(
    StreamControl& control,
    MonoRingBuffer& capture_ring,
    std::uint64_t callback_frame) noexcept;

std::size_t push_network_capture_callback(
    StreamControl& control,
    MonoRingBuffer& capture_ring,
    std::span<const std::int32_t> input,
    std::uint64_t ready_time_us) noexcept;

inline void push_pitch_analysis_callback(
    StreamControl& control,
    MonoRingBuffer& pitch_ring,
    std::span<const std::int32_t> input) noexcept
{
    if (control.pitch_analysis_enabled.load(std::memory_order_acquire)) {
        (void)pitch_ring.push(input);
    }
}

} // namespace audio
} // namespace jam2
