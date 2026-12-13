#include "engine.hpp"
#include "audio_device_processing.hpp"
#include "runtime_limits.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

#include "common.hpp"
#include "pcm16_wav.hpp"
#include "pitch_analyzer.hpp"

namespace jam2 {

namespace {

namespace processing = audio::device_processing;

template <typename T, std::size_t Capacity>
class FixedQueue {
public:
    bool push(const T& value) noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (count_ == Capacity) {
            ++drops_;
            return false;
        }
        values_[write_] = value;
        write_ = (write_ + 1U) % Capacity;
        ++count_;
        high_water_ = std::max(high_water_, count_);
        return true;
    }

    bool pop(T& value) noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (count_ == 0) {
            return false;
        }
        value = values_[read_];
        read_ = (read_ + 1U) % Capacity;
        --count_;
        return true;
    }

    std::size_t depth() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return count_;
    }

    std::size_t highWater() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return high_water_;
    }

    std::uint64_t drops() const noexcept
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return drops_;
    }

private:
    mutable std::mutex mutex_;
    std::array<T, Capacity> values_{};
    std::size_t read_ = 0;
    std::size_t write_ = 0;
    std::size_t count_ = 0;
    std::size_t high_water_ = 0;
    std::uint64_t drops_ = 0;
};

template <std::size_t Size>
bool set_bounded_text(std::array<char, Size>& output, std::string_view text) noexcept
{
    if (text.size() >= output.size()) {
        return false;
    }
    output.fill('\0');
    if (!text.empty()) {
        std::memcpy(output.data(), text.data(), text.size());
    }
    return true;
}

template <std::size_t Size>
std::string_view bounded_text(const std::array<char, Size>& text) noexcept
{
    const auto end = std::find(text.begin(), text.end(), '\0');
    return {text.data(), static_cast<std::size_t>(end - text.begin())};
}

int clamp_gain(int value) noexcept
{
    return std::clamp(value, 0, 4000000);
}

int clamp_ratio(int value) noexcept
{
    return std::clamp(value, 500000, 2000000);
}

class HeadlessDeviceStream final : public audio::DeviceStream {
public:
    HeadlessDeviceStream(
        double sample_rate,
        long buffer_size,
        int clock_drift_ppm,
        audio::InputChannels input_channels,
        audio::ChannelSelection channels,
        audio::MonoRingBuffer& capture_ring,
        audio::MonoRingBuffer& pitch_ring,
        audio::MonoRingBuffer& playback_ring,
        std::size_t playback_prefill_frames,
        audio::StreamControl& control,
        audio::OutputRecorder* recorder,
        audio::TrackTakeRecorder* track_take_recorder)
        : sample_rate_(sample_rate)
        , buffer_size_(buffer_size > 0 ? buffer_size : 128)
        , clock_rate_(sample_rate * (1.0 + static_cast<double>(clock_drift_ppm) / 1000000.0))
        , capture_ring_(capture_ring)
        , pitch_ring_(pitch_ring)
        , playback_ring_(playback_ring)
        , playback_prefill_frames_(playback_prefill_frames)
        , control_(control)
        , recorder_(recorder)
        , track_take_recorder_(track_take_recorder)
    {
        info_.device.id = -1;
        info_.device.backend = "headless";
        info_.device.name = "Headless synthetic audio";
        info_.sample_rate = sample_rate_;
        info_.buffer_size = buffer_size_;
        info_.input_channels = input_channels;
        info_.channels = std::move(channels);
        info_.sample_format = "s32";
        const std::size_t frames = static_cast<std::size_t>(buffer_size_);
        capture_scratch_.resize(frames, 0);
        playback_scratch_.resize(frames, 0);
        playback_resampler_scratch_.resize(frames * 2U + 2U, 0);
        output_scratch_.resize(frames, 0);
        inputs_mix_scratch_.resize(frames, 0);
        metronome_scratch_.resize(frames, 0);
        prepared_scratch_.resize(frames, 0);
        physical_input_scratch_.resize(
            frames * info_.channels.input.size(), 0);
        input_source_pointers_.resize(info_.channels.input.size(), nullptr);
        metronome_wave_bank_.prepare(sample_rate_);
        thread_ = std::thread([this] { run(); });
    }

    ~HeadlessDeviceStream() override
    {
        stop_.store(true, std::memory_order_release);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    long callbacks() const override { return callbacks_.load(std::memory_order_relaxed); }
    bool playback_prefilled() const override { return playback_prefilled_.load(std::memory_order_relaxed); }
    audio::StreamInfo info() const override { return info_; }

    audio::CallbackTimingStats callback_timing_stats() const override
    {
        return {
            callback_intervals_.minimumUs.load(std::memory_order_relaxed),
            callback_intervals_.sumUs.load(std::memory_order_relaxed),
            callback_intervals_.maximumUs.load(std::memory_order_relaxed),
            callback_intervals_.samples.load(std::memory_order_relaxed),
            callback_intervals_.gapsOver1_1x.load(std::memory_order_relaxed),
            callback_intervals_.gapsOver1_5x.load(std::memory_order_relaxed),
            callback_intervals_.gapsOver2x.load(std::memory_order_relaxed),
            callback_intervals_.workMinimumUs.load(std::memory_order_relaxed),
            callback_intervals_.workSumUs.load(std::memory_order_relaxed),
            callback_intervals_.workMaximumUs.load(std::memory_order_relaxed),
            callback_intervals_.workSamples.load(std::memory_order_relaxed),
        };
    }

private:
    void fill_capture(
        std::uint64_t callback_frame,
        std::uint64_t callback_start_us) noexcept
    {
        processing::fill_test_input(
            &control_, sample_rate_, test_input_frame_, capture_scratch_);
        if (control_.input_source_router != nullptr) {
            for (std::size_t channel = 0;
                 channel < input_source_pointers_.size(); ++channel) {
                auto* destination = physical_input_scratch_.data() +
                    channel * capture_scratch_.size();
                std::copy(
                    capture_scratch_.cbegin(), capture_scratch_.cend(), destination);
                input_source_pointers_[channel] = destination;
            }
            const bool routed = control_.input_source_router->process(
                std::span<const std::int32_t* const>(
                    input_source_pointers_.data(), input_source_pointers_.size()),
                capture_scratch_.size(),
                callback_frame,
                sample_rate_,
                capture_scratch_);
            if (!routed) {
                std::fill(capture_scratch_.begin(), capture_scratch_.end(), 0);
            }
        }
        if (audio::prepare_network_capture_callback(control_, capture_ring_, callback_frame)) {
            audio::push_network_capture_callback(
                control_, capture_ring_, capture_scratch_, callback_start_us);
        }
        audio::push_pitch_analysis_callback(control_, pitch_ring_, capture_scratch_);
        if (control_.input_source_router != nullptr) {
            processing::observe_input_peak_value(
                &control_, control_.input_source_router->last_peak_ppm());
        } else {
            processing::observe_input_peaks(&control_, capture_scratch_);
        }
    }

    void render_output(std::uint64_t callback_frame) noexcept
    {
        const bool track_take_armed =
            track_take_recorder_ != nullptr && track_take_recorder_->armed();
        const bool jam_recording_active = recorder_ != nullptr && recorder_->active();
        const std::int32_t track_take_options = track_take_armed
            ? control_.track_take_options.load(std::memory_order_relaxed)
            : 0;
        const auto track_take_source = static_cast<audio::TrackTakeSource>(
            track_take_options & 0xff);
        const bool current_jam_take = track_take_armed &&
            track_take_source == audio::TrackTakeSource::CurrentJam;
        const bool prepared_stem_required = current_jam_take &&
            (track_take_options & audio::kTrackTakeIncludePrepared) != 0;
        const bool metronome_stem_required = jam_recording_active ||
            (current_jam_take &&
             (track_take_options & audio::kTrackTakeIncludeMetronome) != 0);
        const bool network_playback = control_.network_playback_enabled.load(std::memory_order_acquire);
        if (!network_playback) {
            playback_prefilled_.store(false, std::memory_order_relaxed);
            playback_ring_.pop(std::span<std::int32_t>{}, false);
            playback_resampler_.reset();
            control_.playback_ratio_applied_ppm.store(1000000, std::memory_order_relaxed);
            control_.playback_ratio_ramping.store(false, std::memory_order_relaxed);
            std::fill(playback_scratch_.begin(), playback_scratch_.end(), 0);
        } else if (!playback_prefilled_.load(std::memory_order_relaxed)) {
            if (playback_ring_.available_read() >= playback_prefill_frames_) {
                playback_prefilled_.store(true, std::memory_order_relaxed);
            } else {
                std::fill(playback_scratch_.begin(), playback_scratch_.end(), 0);
            }
        }
        if (network_playback && playback_prefilled_.load(std::memory_order_relaxed)) {
            processing::pop_resampled_playback(
                &playback_ring_,
                &control_,
                playback_resampler_,
                playback_resampler_scratch_,
                playback_scratch_);
            processing::apply_remote_level(&control_, playback_scratch_);
        }
        control_.network_playback_enabled_applied.store(network_playback, std::memory_order_release);
        processing::observe_shared_peak(
            control_.remote_peak_ppm,
            control_.gui_remote_peak_ppm,
            playback_scratch_);

        std::copy(
            playback_scratch_.cbegin(),
            playback_scratch_.cend(),
            output_scratch_.begin());
        processing::mix_local_monitor(
            &control_, output_scratch_, capture_scratch_);
        processing::mix_prepared_source(
            &control_,
            output_scratch_,
            callback_frame,
            prepared_stem_required
                ? std::span<std::int32_t>(prepared_scratch_)
                : std::span<std::int32_t>{});
        processing::mix_metronome_click(
            &control_,
            sample_rate_,
            callback_frame,
            metronome_beat_index_,
            output_scratch_,
            metronome_stem_required
                ? std::span<std::int32_t>(metronome_scratch_)
                : std::span<std::int32_t>{},
            &metronome_wave_bank_);
        processing::apply_output_level(&control_, output_scratch_);
        if (track_take_armed) {
            if (track_take_source == audio::TrackTakeSource::CurrentJam) {
                for (std::size_t index = 0; index < inputs_mix_scratch_.size(); ++index) {
                    std::int32_t sample = processing::mix_i32_samples(
                        capture_scratch_[index], playback_scratch_[index]);
                    if ((track_take_options & audio::kTrackTakeIncludePrepared) != 0) {
                        sample = processing::mix_i32_samples(
                            sample, prepared_scratch_[index]);
                    }
                    if ((track_take_options & audio::kTrackTakeIncludeMetronome) != 0) {
                        sample = processing::mix_i32_samples(
                            sample, metronome_scratch_[index]);
                    }
                    inputs_mix_scratch_[index] = sample;
                }
                track_take_recorder_->record(callback_frame, inputs_mix_scratch_);
            } else {
                const auto compensation = audio::input_take_compensation_frames(control_);
                track_take_recorder_->record(
                    callback_frame > compensation ? callback_frame - compensation : 0ULL,
                    capture_scratch_);
            }
        }
        processing::observe_output_peak(&control_, output_scratch_);
        if (jam_recording_active) {
            for (std::size_t index = 0; index < inputs_mix_scratch_.size(); ++index) {
                inputs_mix_scratch_[index] = processing::mix_i32_samples(
                    capture_scratch_[index], playback_scratch_[index]);
            }
            recorder_->record({
                callback_frame,
                output_scratch_,
                capture_scratch_,
                playback_scratch_,
                inputs_mix_scratch_,
                metronome_scratch_,
            });
        }
    }

    void run() noexcept
    {
        using clock = std::chrono::steady_clock;
        auto next = clock::now();
        const auto period = std::chrono::duration_cast<clock::duration>(
            std::chrono::duration<double>(static_cast<double>(buffer_size_) / clock_rate_));
        while (!stop_.load(std::memory_order_acquire)) {
            const std::uint64_t callback_start_us = processing::callback_now_us();
            processing::publish_callback_begin(&control_, callback_generation_);
            const std::uint64_t callback_frame = engine_frame_;
            processing::publish_device_clock(&control_, {callback_frame, callback_start_us});
            processing::observe_callback_interval(
                callback_intervals_,
                callback_start_us,
                static_cast<std::size_t>(buffer_size_),
                clock_rate_);
            fill_capture(callback_frame, callback_start_us);
            render_output(callback_frame);
            engine_frame_ += static_cast<std::uint64_t>(buffer_size_);
            control_.engine_frame_counter.store(engine_frame_, std::memory_order_release);
            processing::publish_callback_end(&control_, callback_generation_);
            callbacks_.fetch_add(1, std::memory_order_relaxed);
            processing::observe_callback_work(
                callback_intervals_,
                callback_start_us,
                processing::callback_now_us());
            next += period;
            std::this_thread::sleep_until(next);
            if (next + period < clock::now()) {
                // A synthetic device cannot truthfully claim callbacks that the
                // host never executed. Drop accumulated lateness equally on all
                // platforms and continue from the next real callback boundary;
                // frame-driven tests then take longer under load instead of
                // silently fast-forwarding their audio evidence.
                next = clock::now();
            }
        }
    }

    double sample_rate_ = 48000.0;
    long buffer_size_ = 128;
    double clock_rate_ = 48000.0;
    audio::MonoRingBuffer& capture_ring_;
    audio::MonoRingBuffer& pitch_ring_;
    audio::MonoRingBuffer& playback_ring_;
    std::size_t playback_prefill_frames_ = 0;
    audio::StreamControl& control_;
    audio::OutputRecorder* recorder_ = nullptr;
    audio::TrackTakeRecorder* track_take_recorder_ = nullptr;
    audio::StreamInfo info_;
    std::vector<std::int32_t> capture_scratch_;
    std::vector<std::int32_t> playback_scratch_;
    std::vector<std::int32_t> playback_resampler_scratch_;
    std::vector<std::int32_t> output_scratch_;
    std::vector<std::int32_t> inputs_mix_scratch_;
    std::vector<std::int32_t> metronome_scratch_;
    std::vector<std::int32_t> prepared_scratch_;
    std::vector<std::int32_t> physical_input_scratch_;
    std::vector<const std::int32_t*> input_source_pointers_;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<long> callbacks_{0};
    std::atomic<bool> playback_prefilled_{false};
    processing::CallbackIntervalState callback_intervals_;
    processing::MetronomeWaveBank metronome_wave_bank_;
    std::uint64_t test_input_frame_ = 0;
    std::uint64_t engine_frame_ = 0;
    std::uint64_t callback_generation_ = 0;
    std::uint64_t metronome_beat_index_ = 0;
    processing::PlaybackResamplerState playback_resampler_;
};

struct PreparedLoadResult {
    bool ok = false;
    std::uint64_t frames = 0;
    std::string error;
};

PreparedLoadResult load_prepared_track(
    audio::PreparedTrackSource& source,
    const std::filesystem::path& path,
    int sample_rate,
    std::size_t maximum_frames,
    std::uint64_t target_frame,
    std::uint64_t requested_source_frame,
    bool attach_and_play,
    int* staged_slot = nullptr,
    bool loop_enabled = true,
    std::uint64_t loop_start = 0,
    std::uint64_t loop_end = 0,
    std::uint64_t timeline_end = 0)
{
    const wav::InspectResult inspected = wav::inspect_pcm16_file(path);
    if (!inspected) {
        return {false, 0, "prepared track load failed: " + inspected.error};
    }
    if (inspected.info.channels != 1U) {
        return {false, 0, "prepared track load failed: WAV must be mono PCM16"};
    }
    if (inspected.info.sample_rate != static_cast<std::uint32_t>(sample_rate)) {
        std::ostringstream message;
        message << "prepared track load failed: WAV sample rate " << inspected.info.sample_rate
                << " does not match active engine rate " << sample_rate;
        return {false, 0, message.str()};
    }
    if (inspected.info.frames > static_cast<std::uint64_t>(maximum_frames)) {
        return {false, 0, "prepared track load failed: WAV exceeds configured source capacity"};
    }
    const int slot = source.claimLoadingSlot();
    if (slot < 0) {
        return {false, 0, "prepared track load failed: no free source slot"};
    }
    std::int16_t* destination = source.loadingData(slot);
    if (destination == nullptr) {
        source.abandonLoadingSlot(slot);
        return {false, 0, "prepared track load failed: source slot unavailable"};
    }
    std::ifstream file(path, std::ios::binary);
    if (!file || inspected.info.data_offset > static_cast<std::uint64_t>((std::numeric_limits<std::streamoff>::max)())) {
        source.abandonLoadingSlot(slot);
        return {false, 0, "prepared track load failed: cannot reopen WAV data"};
    }
    file.seekg(static_cast<std::streamoff>(inspected.info.data_offset), std::ios::beg);
    std::array<unsigned char, 8192> input{};
    std::uint64_t frame = 0;
    while (frame < inspected.info.frames) {
        const std::uint64_t count = std::min<std::uint64_t>(
            inspected.info.frames - frame,
            input.size() / 2U);
        const std::streamsize bytes = static_cast<std::streamsize>(count * 2U);
        file.read(reinterpret_cast<char*>(input.data()), bytes);
        if (file.gcount() != bytes) {
            source.abandonLoadingSlot(slot);
            return {false, 0, "prepared track load failed: truncated WAV data"};
        }
        for (std::uint64_t index = 0; index < count; ++index) {
            const std::size_t byte = static_cast<std::size_t>(index * 2U);
            const std::uint16_t sample = static_cast<std::uint16_t>(input[byte]) |
                static_cast<std::uint16_t>(static_cast<std::uint16_t>(input[byte + 1U]) << 8U);
            destination[frame + index] = static_cast<std::int16_t>(sample);
        }
        frame += count;
    }
    if (!source.publishReady(slot, inspected.info.frames, sample_rate)) {
        source.abandonLoadingSlot(slot);
        return {false, 0, "prepared track load failed: source slot publish failed"};
    }
    if (staged_slot != nullptr) {
        *staged_slot = slot;
        return {true, inspected.info.frames, {}};
    }
    const std::uint64_t replacement = attach_and_play
        ? (inspected.info.frames > 0
            ? requested_source_frame
            : 0ULL)
        : (source.playing()
            ? source.sourceFrame()
            : 0ULL);
    const std::array<audio::PreparedTrackSource::Command, 3> commands{{
        {
            audio::PreparedTrackSource::CommandType::Swap,
            static_cast<std::uint32_t>(slot),
            target_frame,
            replacement,
            0,
            1000000,
        },
        {
            audio::PreparedTrackSource::CommandType::SetLoop,
            0,
            target_frame,
            loop_enabled ? loop_start : 0,
            loop_enabled ? (loop_end > 0 ? loop_end : inspected.info.frames) : 0,
            1000000, 0, 0, 0, timeline_end,
        },
        {
            audio::PreparedTrackSource::CommandType::Play,
            0,
            target_frame,
            0,
            0,
            1000000,
        },
    }};
    const std::span<const audio::PreparedTrackSource::Command> commandBatch(
        commands.data(), attach_and_play ? commands.size() : commands.size() - 1);
    if (!source.enqueueBatch(commandBatch)) {
        source.abandonReadySlot(slot);
        return {false, 0, "prepared track load failed: command queue full"};
    }
    return {true, inspected.info.frames, {}};
}

} // namespace

struct Engine::Impl {
    struct ScheduledCommand {
        EngineCommand command;
        std::uint64_t order = 0;
    };

    mutable std::mutex lifecycle_mutex;
    mutable std::mutex scheduled_mutex;
    EngineConfig config;
    bool has_config = false;
    std::atomic<EngineLifecycle> lifecycle{EngineLifecycle::Stopped};
    std::atomic<bool> stop_requested{false};
    std::thread supervisor;
    std::unique_ptr<audio::StreamControl> control;
    std::unique_ptr<audio::OutputRecorder> recorder;
    std::unique_ptr<audio::TrackTakeRecorder> track_take_recorder;
    std::unique_ptr<audio::PreparedTrackSource> prepared_source;
    int staged_listening_slot = -1;
    std::uint64_t staged_listening_cookie = 0;
    std::uint64_t staged_listening_frames = 0;
    std::uint64_t listening_tempo_cookie = 0;
    std::unique_ptr<audio::MonoRingBuffer> capture_ring;
    std::unique_ptr<audio::MonoRingBuffer> pitch_ring;
    std::unique_ptr<PitchAnalyzer> pitch_analyzer;
    std::unique_ptr<audio::MonoRingBuffer> playback_ring;
    std::unique_ptr<audio::DeviceStream> stream;
    std::unique_ptr<audio::SecondaryInputStream> secondary_stream;
    audio::StreamInfo stream_info;
    std::shared_ptr<audio::RecordingCalibrationCapture> recording_calibration;
    FixedQueue<EngineCommand, Engine::kCommandCapacity> commands;
    FixedQueue<EngineEvent, Engine::kEventCapacity> events;
    std::array<ScheduledCommand, Engine::kScheduledCommandCapacity> scheduled{};
    std::size_t scheduled_count = 0;
    std::size_t scheduled_high_water = 0;
    std::uint64_t scheduled_rejections = 0;
    std::uint64_t schedule_order = 0;
    std::atomic<bool> attachment_active{false};
    std::atomic<std::uint64_t> active_attachment_generation{0};
    std::atomic<std::uint64_t> capture_attach_count{0};
    std::atomic<std::uint64_t> capture_detach_count{0};
    std::atomic<std::uint64_t> transport_revision{0};
    std::atomic<EngineTransportAction> transport_action{EngineTransportAction::None};
    std::atomic<std::uint64_t> transport_target_frame{0};
    std::atomic<std::uint64_t> transport_musical_frame{0};
    std::atomic<std::uint64_t> transport_source_frame{0};
    std::atomic<std::uint64_t> transport_countdown_start_frame{0};
    std::atomic<std::uint64_t> transport_cookie{0};
    std::atomic<bool> transport_pending{false};
    std::atomic<std::uint64_t> transport_commit_count{0};

    void push_event(
        EngineEventType type,
        bool ok,
        std::uint64_t cookie,
        std::uint64_t requested_frame,
        std::uint64_t applied_frame,
        std::uint64_t value,
        std::string_view message = {},
        int sample_rate = 0,
        std::string_view id = {}) noexcept
    {
        EngineEvent event;
        event.type = type;
        event.lifecycle = lifecycle.load(std::memory_order_relaxed);
        event.cookie = cookie;
        event.requested_frame = requested_frame;
        event.applied_frame = applied_frame;
        event.value = value;
        event.sample_rate = sample_rate;
        event.ok = ok;
        if (!set_bounded_text(event.text, message)) {
            (void)set_bounded_text(event.text, "engine event text exceeded fixed capacity");
        }
        (void)set_bounded_text(event.id, id);
        (void)events.push(event);
    }

    void set_lifecycle(EngineLifecycle next, std::string_view message = {}) noexcept
    {
        lifecycle.store(next, std::memory_order_release);
        push_event(EngineEventType::Lifecycle, next != EngineLifecycle::Failed, 0, 0, 0, 0, message);
    }

    bool enqueue_prepared(const audio::PreparedTrackSource::Command& command) noexcept
    {
        if (prepared_source == nullptr || !prepared_source->enqueue(command)) {
            if (control != nullptr) {
                control->prepared_source_busy_events.fetch_add(1, std::memory_order_relaxed);
            }
            return false;
        }
        return true;
    }

    bool apply_command(const EngineCommand& command, std::uint64_t applied_frame, std::string& error)
    {
        if (control == nullptr) {
            error = "local audio engine is not running";
            return false;
        }
        const auto queue_prepared = [&](const audio::PreparedTrackSource::Command& prepared_command) {
            if (!enqueue_prepared(prepared_command)) {
                error = "prepared track command queue is full";
                return false;
            }
            return true;
        };
        switch (command.type) {
        case EngineCommandType::Stop:
            stop_requested.store(true, std::memory_order_release);
            return true;
        case EngineCommandType::SetMetronomeEnabled:
            control->metronome_enabled.store(command.enabled, std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetRecordingMetronome:
            if (command.recording_metronome.enabled &&
                (command.recording_metronome.countdown_start_frame > command.recording_metronome.recording_start_frame ||
                 (command.recording_metronome.stop_frame != 0 &&
                  command.recording_metronome.stop_frame < command.recording_metronome.recording_start_frame))) {
                error = "invalid recording metronome schedule";
                return false;
            }
            audio::set_recording_metronome_override(*control, command.recording_metronome);
            return true;
        case EngineCommandType::SetRecordingMetronomeClick: {
            const auto flags = control->recording_metronome_flags.load(std::memory_order_relaxed);
            control->recording_metronome_flags.store(
                (flags & ~4U) | ((flags & 1U) && command.enabled ? 4U : 0U),
                std::memory_order_release);
            return true;
        }
        case EngineCommandType::SetMetronomeTransportGated:
            control->metronome_transport_gated.store(
                command.enabled, std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetSectionTiming:
            control->section_timing.publish(command.section_timing);
            return true;
        case EngineCommandType::SetMetronomePattern: {
            const auto pattern = metronome::sanitize(command.pattern);
            control->metronome_bpm.store(pattern.bpm, std::memory_order_relaxed);
            control->metronome_beats_per_bar.store(pattern.beats_per_bar, std::memory_order_relaxed);
            control->metronome_division.store(pattern.division, std::memory_order_relaxed);
            control->metronome_beat_unit.store(pattern.beat_unit, std::memory_order_relaxed);
            control->metronome_tempo_pulse_units.store(
                pattern.tempo_pulse_units, std::memory_order_relaxed);
            control->metronome_step_count.store(pattern.step_count, std::memory_order_relaxed);
            control->metronome_play_mask_low.store(pattern.play_mask_low, std::memory_order_relaxed);
            control->metronome_play_mask_high.store(pattern.play_mask_high, std::memory_order_relaxed);
            control->metronome_accent_mask_low.store(pattern.accent_mask_low, std::memory_order_relaxed);
            control->metronome_accent_mask_high.store(pattern.accent_mask_high, std::memory_order_relaxed);
            return true;
        }
        case EngineCommandType::SetMetronomeLevel:
            control->metronome_level_ppm.store(clamp_gain(command.value), std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetMetronomeSound:
            control->metronome_sound.store(
                static_cast<int>(metronome::sanitize_click_sound(command.value)),
                std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetRemoteLevel:
            control->remote_level_ppm.store(clamp_gain(command.value), std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetSendLevel:
            control->send_level_ppm.store(clamp_gain(command.value), std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetOutputLevel:
            control->output_level_ppm.store(clamp_gain(command.value), std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetLocalMonitorEnabled:
            control->local_monitor_enabled.store(command.enabled, std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetLocalMonitorLevel:
            control->local_monitor_level_ppm.store(clamp_gain(command.value), std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetPitchAnalysisEnabled:
            if (pitch_analyzer == nullptr) {
                error = "pitch analyzer is unavailable";
                return false;
            }
            if (command.enabled) {
                if (!pitch_analyzer->start(error)) {
                    control->pitch_analysis_enabled.store(false, std::memory_order_release);
                    return false;
                }
                control->pitch_analysis_enabled.store(true, std::memory_order_release);
            } else {
                control->pitch_analysis_enabled.store(false, std::memory_order_release);
                pitch_analyzer->stop();
            }
            return true;
        case EngineCommandType::SetPlaybackRatio:
            control->playback_ratio_ppm.store(clamp_ratio(command.value), std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetMetronomeMode:
            control->metronome_mode.store(std::clamp(command.value, 0, 2), std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetLeaderAudioLocalClick:
            control->leader_audio_local_click.store(command.enabled, std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetMetronomeEpoch:
            control->musical_rate_revision.fetch_add(1, std::memory_order_acq_rel);
            if (control->pending_grid_epoch_frame.load(std::memory_order_relaxed) != command.frame)
                control->pending_grid_epoch_source_position.store(-1.0, std::memory_order_relaxed);
            control->metronome_epoch_source_position.store(
                audio::playback_tempo_at(*control, transport_raw_frame_from_musical(command.frame,
                    command.signed_value)).position(command.frame),
                std::memory_order_relaxed);
            control->metronome_clock_offset_frames.store(command.signed_value, std::memory_order_relaxed);
            control->metronome_epoch_sample_time.store(command.frame, std::memory_order_relaxed);
            control->metronome_epoch_valid.store(command.enabled, std::memory_order_relaxed);
            audio::reset_metronome_pattern_origin(*control);
            control->musical_rate_revision.fetch_add(1, std::memory_order_release);
            return true;
        case EngineCommandType::SetMetronomeRenderOffset:
            control->metronome_render_offset_frames.store(command.signed_value, std::memory_order_relaxed);
            return true;
        case EngineCommandType::SetRecordingCalibration:
            audio::set_recording_calibration(*control,
                command.enabled ? command.signed_value : 0);
            return true;
        case EngineCommandType::SetRecordingLatencyAdjustment: {
            const std::int64_t adjustment = std::clamp<std::int64_t>(command.signed_value, -1000000, 1000000);
            const std::int64_t reported =
                static_cast<std::int64_t>(control->input_latency_frames.load(std::memory_order_relaxed)) +
                static_cast<std::int64_t>(control->output_latency_frames.load(std::memory_order_relaxed));
            control->recording_latency_adjustment_frames.store(adjustment, std::memory_order_relaxed);
            control->recording_latency_compensation_frames.store(
                static_cast<std::uint64_t>(std::max<std::int64_t>(0, reported + adjustment)),
                std::memory_order_relaxed);
            return true;
        }
        case EngineCommandType::ScheduleTransport: {
            if (command.transport_action != EngineTransportAction::TrackRestart &&
                command.transport_action != EngineTransportAction::TrackStop &&
                command.transport_action != EngineTransportAction::TrackPlay &&
                command.transport_action != EngineTransportAction::RecordStart &&
                command.transport_action != EngineTransportAction::RecordStop) {
                error = "transport action is invalid";
                return false;
            }
            if (command.transport_countdown_start_frame > command.transport_target_frame) {
                error = "transport countdown begins after its target frame";
                return false;
            }
            control->recording_count_in_active.store(false, std::memory_order_release);
            control->playback_count_in_active.store(false, std::memory_order_release);
            control->recording_count_in_start_frame.store(
                command.transport_countdown_start_frame,
                std::memory_order_relaxed);
            control->recording_count_in_target_frame.store(
                command.transport_target_frame,
                std::memory_order_relaxed);
            control->recording_count_in_active.store(
                (command.transport_action == EngineTransportAction::RecordStart ||
                 command.transport_action == EngineTransportAction::TrackRestart) &&
                    command.transport_countdown_start_frame < command.transport_target_frame,
                std::memory_order_release);
            control->playback_count_in_active.store(
                command.transport_action == EngineTransportAction::TrackRestart &&
                    command.transport_countdown_start_frame < command.transport_target_frame,
                std::memory_order_release);
            transport_target_frame.store(command.transport_target_frame, std::memory_order_relaxed);
            transport_musical_frame.store(command.transport_musical_frame, std::memory_order_relaxed);
            transport_source_frame.store(command.transport_source_frame, std::memory_order_relaxed);
            transport_countdown_start_frame.store(
                command.transport_countdown_start_frame,
                std::memory_order_relaxed);
            transport_action.store(command.transport_action, std::memory_order_relaxed);
            transport_cookie.store(command.cookie, std::memory_order_relaxed);
            transport_revision.fetch_add(1, std::memory_order_relaxed);
            transport_pending.store(true, std::memory_order_release);
            if (command.transport_action == EngineTransportAction::TrackRestart ||
                command.transport_action == EngineTransportAction::TrackPlay ||
                command.transport_action == EngineTransportAction::RecordStart) {
                audio::schedule_metronome_pattern_origin(*control,
                    command.transport_target_frame, command.transport_source_frame);
            }
            return true;
        }
        case EngineCommandType::CancelTransport:
            prepared_source->cancelScheduled();
            control->metronome_pattern_scheduled_origin_raw_frame.store(
                0, std::memory_order_release);
            control->recording_count_in_active.store(false, std::memory_order_release);
            control->playback_count_in_active.store(false, std::memory_order_release);
            transport_pending.store(false, std::memory_order_release);
            transport_action.store(EngineTransportAction::None, std::memory_order_relaxed);
            transport_cookie.store(0, std::memory_order_relaxed);
            transport_revision.fetch_add(1, std::memory_order_relaxed);
            return true;
        case EngineCommandType::StageListeningTrack: {
            if (staged_listening_slot >= 0) prepared_source->abandonReadySlot(staged_listening_slot);
            staged_listening_slot = -1;
            staged_listening_cookie = 0;
            const auto result = load_prepared_track(*prepared_source,
                std::filesystem::path(std::string(bounded_text(command.text))),
                config.sample_rate, config.prepared_track_max_frames, 0, 0, false,
                &staged_listening_slot);
            if (!result.ok) { error = result.error; return false; }
            staged_listening_cookie = command.cookie;
            staged_listening_frames = result.frames;
            push_event(EngineEventType::ListeningTrackStaged, true, command.cookie,
                command.apply_frame, applied_frame, result.frames);
            return true;
        }
        case EngineCommandType::CommitListeningTools: {
            if (command.playback_tempo.rate_ppm < 100000 || command.playback_tempo.rate_ppm > 2000000 ||
                !std::isfinite(command.playback_tempo.anchor_position) || command.playback_tempo.anchor_position < 0.0 ||
                !std::isfinite(command.grid_epoch_source_position) || command.grid_epoch_source_position < -1.0 ||
                command.frame < applied_frame) {
                error = "listening tempo or commit frame is invalid";
                return false;
            }
            if (command.signed_value != 0) {
                if (staged_listening_slot < 0 || staged_listening_cookie != static_cast<std::uint64_t>(command.signed_value)) {
                    error = "listening track is not staged for this revision"; return false;
                }
                const std::array<audio::PreparedTrackSource::Command, 2> batch{{
                    {audio::PreparedTrackSource::CommandType::Swap, static_cast<std::uint32_t>(staged_listening_slot), command.frame, command.frame_end, 0, 1000000, 0, 1, command.cookie},
                    {audio::PreparedTrackSource::CommandType::SetLoop, 0, command.frame,
                        command.prepared_loop_enabled ? command.prepared_loop_start_frame : 0,
                        command.prepared_loop_enabled ? (command.prepared_loop_end_frame > 0 ? command.prepared_loop_end_frame : staged_listening_frames) : 0,
                        1000000, 0, 1, 0, command.prepared_timeline_end_frame},
                }};
                if (!prepared_source->enqueueBatch(batch)) { error = "listening swap queue is full"; return false; }
                staged_listening_slot = -1;
                staged_listening_cookie = 0;
            }
            if (!command.update_playback_tempo) return true;
            listening_tempo_cookie = command.cookie;
            const auto previous = audio::playback_tempo_at(*control, applied_frame);
            const auto oldTarget = control->musical_rate_commit_raw_frame.load(std::memory_order_relaxed);
            const double pendingEpoch = control->pending_grid_epoch_source_position.load(std::memory_order_relaxed);
            const auto epoch = control->metronome_epoch_sample_time.load(std::memory_order_relaxed);
            const double previousEpoch = oldTarget != 0 && applied_frame >= oldTarget && pendingEpoch >= 0.0 &&
                control->pending_grid_epoch_frame.load(std::memory_order_relaxed) == epoch
                ? pendingEpoch : control->metronome_epoch_source_position.load(std::memory_order_relaxed);
            control->musical_rate_revision.fetch_add(1, std::memory_order_acq_rel);
            control->metronome_epoch_source_position.store(previousEpoch, std::memory_order_relaxed);
            control->pending_grid_epoch_source_position.store(command.grid_epoch_source_position >= 0.0
                ? command.grid_epoch_source_position : previousEpoch, std::memory_order_relaxed);
            control->pending_grid_epoch_frame.store(command.grid_epoch_source_position >= 0.0
                ? command.grid_epoch_frame : epoch, std::memory_order_relaxed);
            control->musical_rate_ppm.store(previous.rate_ppm, std::memory_order_relaxed);
            control->musical_rate_anchor_frame.store(previous.anchor_frame, std::memory_order_relaxed);
            control->musical_rate_anchor_position.store(previous.anchor_position, std::memory_order_relaxed);
            control->musical_rate_commit_raw_frame.store(0, std::memory_order_release);
            control->pending_musical_rate_ppm.store(command.playback_tempo.rate_ppm, std::memory_order_relaxed);
            control->pending_musical_rate_anchor_frame.store(command.playback_tempo.anchor_frame, std::memory_order_relaxed);
            control->pending_musical_rate_anchor_position.store(command.playback_tempo.anchor_position, std::memory_order_relaxed);
            control->musical_rate_commit_raw_frame.store(std::max<std::uint64_t>(1, command.frame), std::memory_order_release);
            control->musical_rate_revision.fetch_add(1, std::memory_order_release);
            return true;
        }
        case EngineCommandType::CancelListeningTools: {
            if (staged_listening_slot >= 0) prepared_source->abandonReadySlot(staged_listening_slot);
            staged_listening_slot = -1;
            staged_listening_cookie = 0;
            prepared_source->cancelListeningScheduled();
            const auto target = control->musical_rate_commit_raw_frame.load(std::memory_order_acquire);
            if (target != 0 && applied_frame < target && command.cookie != 0 &&
                command.cookie == listening_tempo_cookie) {
                control->musical_rate_revision.fetch_add(1, std::memory_order_acq_rel);
                control->musical_rate_commit_raw_frame.store(0, std::memory_order_release);
                control->musical_rate_revision.fetch_add(1, std::memory_order_release);
            }
            return true;
        }
        case EngineCommandType::LoadPreparedTrack: {
            if (command.prepared_loop_enabled && command.prepared_loop_end_frame != 0 &&
                command.prepared_loop_end_frame <= command.prepared_loop_start_frame) {
                error = "prepared track loop bounds are invalid";
                return false;
            }
            const auto result = load_prepared_track(
                *prepared_source,
                std::filesystem::path(std::string(bounded_text(command.text))),
                config.sample_rate,
                config.prepared_track_max_frames,
                command.frame,
                command.frame_end,
                command.enabled,
                nullptr,
                command.prepared_loop_enabled,
                command.prepared_loop_start_frame,
                command.prepared_loop_end_frame,
                command.prepared_timeline_end_frame);
            if (!result.ok) {
                error = result.error;
                return false;
            }
            if (!track_take_recorder->armed())
                track_take_recorder->overdub().end_monitor_at(command.frame);
            push_event(
                EngineEventType::PreparedTrackLoaded,
                true,
                command.cookie,
                command.apply_frame,
                applied_frame,
                result.frames);
            return true;
        }
        case EngineCommandType::UnloadPreparedTrack:
            prepared_source->cancelScheduled();
            prepared_source->cancelListeningScheduled();
            return queue_prepared({
                audio::PreparedTrackSource::CommandType::Clear,
                0,
                command.frame,
                0,
                0,
                1000000});
        case EngineCommandType::PreparedPlay:
            return queue_prepared({audio::PreparedTrackSource::CommandType::Play, 0, command.frame, 0, 0, 1000000});
        case EngineCommandType::PreparedStop:
            track_take_recorder->overdub().end_monitor_at(command.frame);
            return queue_prepared({audio::PreparedTrackSource::CommandType::Stop, 0, command.frame, 0, 0, 1000000});
        case EngineCommandType::PreparedSeek: {
            if (!queue_prepared({audio::PreparedTrackSource::CommandType::Seek, 0, command.frame, command.frame_end, 0, 1000000})) return false;
            audio::schedule_metronome_pattern_origin(*control,
                command.frame != 0 ? command.frame : applied_frame, command.frame_end);
            return true;
        }
        case EngineCommandType::ScheduleMetronomeSeek:
            audio::schedule_metronome_pattern_origin(*control,
                command.frame != 0 ? command.frame : applied_frame, command.frame_end);
            return true;
        case EngineCommandType::PreparedSetLoop: {
            if (command.signed_value < 0 ||
                (command.signed_value != 0 &&
                 static_cast<std::uint64_t>(command.signed_value) < command.frame_end)) {
                error = "prepared track loop bounds are invalid";
                return false;
            }
            return queue_prepared({
                audio::PreparedTrackSource::CommandType::SetLoop,
                0,
                command.frame,
                command.frame_end,
                static_cast<std::uint64_t>(command.signed_value),
                1000000, 0, 0, 0, command.prepared_timeline_end_frame});
        }
        case EngineCommandType::PreparedSetLevel:
            return queue_prepared({audio::PreparedTrackSource::CommandType::SetLevel, 0, command.frame, 0, 0, clamp_gain(command.value)});
        case EngineCommandType::StartJamRecording: {
            std::string recorder_error;
            if (!recorder->start(
                    std::filesystem::path(std::string(bounded_text(command.text))),
                    config.sample_rate,
                    recorder_error)) {
                error = recorder_error;
                return false;
            }
            push_event(EngineEventType::JamRecordingStarted, true, command.cookie, command.apply_frame, applied_frame, 0);
            return true;
        }
        case EngineCommandType::StopJamRecording: {
            std::string recorder_error;
            if (!recorder->stop(recorder_error)) {
                error = recorder_error;
                return false;
            }
            push_event(EngineEventType::JamRecordingStopped, true, command.cookie, command.apply_frame, applied_frame, 0);
            return true;
        }
        case EngineCommandType::ArmTrackTake: {
            if (track_take_recorder->armed()) {
                error = "track take recorder is already active";
                return false;
            }
            std::string recorder_error;
            if (!track_take_recorder->overdub().configure(
                    command.recording_overdub ? command.recording_loop_frames : 0, config.sample_rate,
                    command.recording_gate_start, command.recording_gate_end,
                    command.recording_overdub_level_ppm, recorder_error)) {
                error = recorder_error;
                return false;
            }
            track_take_recorder->overdub().publish_stats();
            if (!track_take_recorder->arm(
                    std::string(bounded_text(command.id)),
                    std::filesystem::path(std::string(bounded_text(command.text))),
                    config.sample_rate,
                    recorder_error)) {
                track_take_recorder->overdub().clear();
                error = recorder_error;
                return false;
            }
            control->track_take_options.store(command.value, std::memory_order_relaxed);
            return true;
        }
        case EngineCommandType::StartTrackTake: {
            std::string recorder_error;
            if (!track_take_recorder->start_at(command.frame, recorder_error)) {
                error = recorder_error;
                return false;
            }
            return true;
        }
        case EngineCommandType::StopTrackTake: {
            std::string recorder_error;
            if (!track_take_recorder->stop_at(command.frame, recorder_error)) {
                error = recorder_error;
                return false;
            }
            if (command.frame == 0) control->recording_metronome_flags.store(0, std::memory_order_release);
            else control->recording_metronome_stop_frame.store(command.frame, std::memory_order_relaxed);
            return true;
        }
        case EngineCommandType::CancelTrackTake:
            control->recording_metronome_flags.store(0, std::memory_order_release);
            track_take_recorder->cancel();
            return true;
        }
        error = "unknown engine command";
        return false;
    }

    bool schedule(const EngineCommand& command) noexcept
    {
        std::lock_guard<std::mutex> lock(scheduled_mutex);
        if (scheduled_count == scheduled.size()) {
            ++scheduled_rejections;
            return false;
        }
        scheduled[scheduled_count++] = {command, schedule_order++};
        scheduled_high_water = std::max(scheduled_high_water, scheduled_count);
        return true;
    }

    bool pop_due(std::uint64_t engine_frame, EngineCommand& command) noexcept
    {
        std::lock_guard<std::mutex> lock(scheduled_mutex);
        std::size_t selected = scheduled_count;
        for (std::size_t index = 0; index < scheduled_count; ++index) {
            const auto& candidate = scheduled[index];
            if (candidate.command.apply_frame > engine_frame) {
                continue;
            }
            if (selected == scheduled_count ||
                candidate.command.apply_frame < scheduled[selected].command.apply_frame ||
                (candidate.command.apply_frame == scheduled[selected].command.apply_frame &&
                 candidate.order < scheduled[selected].order)) {
                selected = index;
            }
        }
        if (selected == scheduled_count) {
            return false;
        }
        command = scheduled[selected].command;
        for (std::size_t index = selected + 1; index < scheduled_count; ++index) {
            scheduled[index - 1] = scheduled[index];
        }
        --scheduled_count;
        return true;
    }

    void process_command(const EngineCommand& command, std::uint64_t engine_frame)
    {
        std::string error;
        const bool ok = apply_command(command, engine_frame, error);
        push_event(
            ok ? EngineEventType::CommandApplied : EngineEventType::CommandRejected,
            ok,
            command.cookie,
            command.apply_frame,
            engine_frame,
            0,
            error);
    }

    void commit_due_transport(std::uint64_t engine_frame) noexcept
    {
        if (!transport_pending.load(std::memory_order_acquire) ||
            engine_frame < transport_target_frame.load(std::memory_order_relaxed)) {
            return;
        }
        transport_pending.store(false, std::memory_order_release);
        control->recording_count_in_active.store(false, std::memory_order_release);
        control->playback_count_in_active.store(false, std::memory_order_release);
        const EngineTransportAction action =
            transport_action.load(std::memory_order_relaxed);
        if (action == EngineTransportAction::TrackRestart ||
            action == EngineTransportAction::TrackPlay ||
            action == EngineTransportAction::RecordStart) {
            control->transport_playback_active.store(true, std::memory_order_release);
        } else if (action == EngineTransportAction::TrackStop ||
                   action == EngineTransportAction::RecordStop) {
            control->transport_playback_active.store(false, std::memory_order_release);
        }
        const std::uint64_t revision = transport_revision.load(std::memory_order_relaxed);
        transport_commit_count.fetch_add(1, std::memory_order_relaxed);
        push_event(
            EngineEventType::TransportCommitted,
            true,
            transport_cookie.load(std::memory_order_relaxed),
            transport_target_frame.load(std::memory_order_relaxed),
            engine_frame,
            revision);
    }

    void supervise() noexcept
    {
        try {
            while (!stop_requested.load(std::memory_order_acquire)) {
                if (stream) {
                    const auto status = stream->status();
                    if (status.failed) throw std::runtime_error(
                        "audio device stopped (platform error " + std::to_string(status.error) + ")");
                }
                EngineCommand incoming;
                std::size_t processed = 0;
                while (processed < 32 && commands.pop(incoming)) {
                    if (incoming.type == EngineCommandType::Stop || incoming.apply_frame == 0) {
                        process_command(
                            incoming,
                            control->engine_frame_counter.load(std::memory_order_acquire));
                    } else if (!schedule(incoming)) {
                        push_event(
                            EngineEventType::CommandRejected,
                            false,
                            incoming.cookie,
                            incoming.apply_frame,
                            control->engine_frame_counter.load(std::memory_order_relaxed),
                            0,
                            "scheduled command capacity exhausted");
                    }
                    ++processed;
                }
                const std::uint64_t frame = control->engine_frame_counter.load(std::memory_order_acquire);
                EngineCommand due;
                processed = 0;
                while (processed < 32 && pop_due(frame, due)) {
                    process_command(due, frame);
                    ++processed;
                }
                commit_due_transport(frame);
                if (track_take_recorder != nullptr) {
                    const auto completion = track_take_recorder->consume_completion();
                    if (completion.available) {
                        control->recording_metronome_flags.store(0, std::memory_order_release);
                        push_event(
                            EngineEventType::TrackTakeCompleted,
                            completion.ok,
                            0,
                            completion.stop_frame,
                            frame,
                            completion.frames_written,
                            completion.ok ? std::string_view{} : std::string_view(completion.error),
                            completion.sample_rate,
                            completion.take_id);
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            set_lifecycle(EngineLifecycle::Stopping);
        } catch (const std::exception& error) {
            push_event(EngineEventType::Error, false, 0, 0, 0, 0, error.what());
            lifecycle.store(EngineLifecycle::Failed, std::memory_order_release);
            stop_requested.store(true, std::memory_order_release);
        } catch (...) {
            push_event(EngineEventType::Error, false, 0, 0, 0, 0, "unknown engine supervisor failure");
            lifecycle.store(EngineLifecycle::Failed, std::memory_order_release);
            stop_requested.store(true, std::memory_order_release);
        }
    }
};

Engine::Engine()
    : impl_(std::make_unique<Impl>())
{
}

Engine::~Engine()
{
    requestStop();
    join();
}

void Engine::start(const EngineConfig& requested)
{
    std::lock_guard<std::mutex> lock(impl_->lifecycle_mutex);
    if (impl_->has_config ||
        impl_->lifecycle.load(std::memory_order_acquire) != EngineLifecycle::Stopped ||
        impl_->stream != nullptr || impl_->supervisor.joinable()) {
        throw std::runtime_error("engine instances are single-start and this instance has already run");
    }
    if (!limits::valid_sample_rate(requested.sample_rate)) {
        throw std::runtime_error(
            "engine sample rate must be " + std::to_string(limits::kMinimumSampleRate) +
            ".." + std::to_string(limits::kMaximumSampleRate) + " Hz");
    }
    if (requested.backend != EngineAudioBackend::Device && requested.backend != EngineAudioBackend::Headless) {
        throw std::runtime_error("engine audio backend is invalid");
    }
    if (requested.metronome_mode > EngineMetronomeMode::ListenerCompensated) {
        throw std::runtime_error("engine metronome mode is invalid");
    }
    if (requested.test_input > EngineTestInput::ToneBassB0) {
        throw std::runtime_error("engine test-input mode is invalid");
    }
    if (requested.audio_buffer_frames < 0) {
        throw std::runtime_error("engine audio buffer size cannot be negative");
    }
    if (requested.headless_clock_drift_ppm < -5000 || requested.headless_clock_drift_ppm > 5000) {
        throw std::runtime_error("engine headless clock drift must be -5000..5000 ppm");
    }
    if (requested.backend != EngineAudioBackend::Headless && requested.headless_clock_drift_ppm != 0) {
        throw std::runtime_error("engine headless clock drift requires the headless backend");
    }
    if (requested.backend == EngineAudioBackend::Device && requested.audio_device_id < 0) {
        throw std::runtime_error("device engine requires a non-negative audio device id");
    }
    if (requested.capture_ring_frames == 0 || requested.playback_ring_frames == 0) {
        throw std::runtime_error("engine ring capacities must be positive");
    }
    if (requested.playback_prefill_frames > requested.playback_ring_frames) {
        throw std::runtime_error("engine playback prefill must fit the playback ring");
    }
    if (requested.playback_ratio_ramp_ms < 0 || requested.playback_ratio_ramp_ms > 60000) {
        throw std::runtime_error("engine playback-ratio ramp must be 0..60000 ms");
    }
    if (requested.backend == EngineAudioBackend::Device && requested.wasapi.output_endpoint_id.empty() && requested.coreaudio.output_device_uid.empty() && requested.channels.input.empty()) {
        throw std::runtime_error("device engine requires at least one input channel");
    }
    const std::size_t maximum_prepared_track_frames =
        static_cast<std::size_t>(requested.sample_rate) * 60U * 5U;
    if (requested.prepared_track_max_frames > maximum_prepared_track_frames) {
        throw std::runtime_error("engine prepared-track capacity exceeds the five-minute limit");
    }

    impl_->lifecycle.store(EngineLifecycle::Starting, std::memory_order_release);
    impl_->config = requested;
    impl_->config.metronome_pattern = metronome::sanitize(requested.metronome_pattern);
    impl_->config.metronome_sound = metronome::sanitize_click_sound(
        static_cast<int>(requested.metronome_sound));
    if (impl_->config.prepared_track_max_frames == 0) {
        impl_->config.prepared_track_max_frames = maximum_prepared_track_frames;
    }
    impl_->has_config = true;
    impl_->stop_requested.store(false, std::memory_order_relaxed);

    try {
        impl_->control = std::make_unique<audio::StreamControl>();
        impl_->recorder = std::make_unique<audio::OutputRecorder>();
        impl_->track_take_recorder = std::make_unique<audio::TrackTakeRecorder>();
        impl_->control->live_overdub = &impl_->track_take_recorder->overdub();
        impl_->prepared_source = std::make_unique<audio::PreparedTrackSource>(
            impl_->config.prepared_track_max_frames);
        impl_->capture_ring = std::make_unique<audio::MonoRingBuffer>(impl_->config.capture_ring_frames, true);
        impl_->pitch_ring = std::make_unique<audio::MonoRingBuffer>(16384);
        impl_->playback_ring = std::make_unique<audio::MonoRingBuffer>(impl_->config.playback_ring_frames);
        impl_->capture_ring->set_diagnostics_enabled(impl_->config.diagnostics_enabled);
        impl_->pitch_ring->set_diagnostics_enabled(true);
        impl_->pitch_ring->set_depth_bucket_thresholds(static_cast<double>(impl_->config.sample_rate));
        impl_->playback_ring->set_diagnostics_enabled(impl_->config.diagnostics_enabled);
        impl_->playback_ring->set_depth_bucket_thresholds(static_cast<double>(impl_->config.sample_rate));

        auto& control = *impl_->control;
        control.input_source_router = impl_->config.input_source_router;
        if (impl_->config.secondary_input.enabled()) {
            if (impl_->config.backend != EngineAudioBackend::Device)
                throw std::runtime_error("Secondary input requires a native primary device");
            const auto& secondary = impl_->config.secondary_input;
            if (secondary.backend == audio::SecondaryInputBackend::Wasapi &&
                secondary.device_id == impl_->config.wasapi.input_endpoint_id)
                throw std::runtime_error("Primary and secondary input must use different devices");
            if (secondary.backend == audio::SecondaryInputBackend::Asio && impl_->config.wasapi.output_endpoint_id.empty()) {
                const auto devices = audio::list_devices();
                for (const auto& device : devices)
                    if (device.id == impl_->config.audio_device_id && audio::stable_device_id(device) == secondary.device_id)
                        throw std::runtime_error("Primary and secondary ASIO inputs must use different drivers");
            }
            if (secondary.backend != audio::SecondaryInputBackend::CoreAudio) {
                impl_->secondary_stream = audio::start_secondary_input(secondary, impl_->config.sample_rate);
                control.secondary_input = &impl_->secondary_stream->buffer();
            }
        }
        const auto pattern = impl_->config.metronome_pattern;
        control.prepared_source = impl_->prepared_source.get();
        control.metronome_enabled.store(impl_->config.metronome_enabled, std::memory_order_relaxed);
        control.metronome_transport_gated.store(
            impl_->config.metronome_transport_gated,
            std::memory_order_relaxed);
        control.transport_playback_active.store(false, std::memory_order_relaxed);
        control.metronome_bpm.store(pattern.bpm, std::memory_order_relaxed);
        control.metronome_beats_per_bar.store(pattern.beats_per_bar, std::memory_order_relaxed);
        control.metronome_division.store(pattern.division, std::memory_order_relaxed);
        control.metronome_beat_unit.store(pattern.beat_unit, std::memory_order_relaxed);
        control.metronome_tempo_pulse_units.store(
            pattern.tempo_pulse_units, std::memory_order_relaxed);
        control.metronome_step_count.store(pattern.step_count, std::memory_order_relaxed);
        control.metronome_play_mask_low.store(pattern.play_mask_low, std::memory_order_relaxed);
        control.metronome_play_mask_high.store(pattern.play_mask_high, std::memory_order_relaxed);
        control.metronome_accent_mask_low.store(pattern.accent_mask_low, std::memory_order_relaxed);
        control.metronome_accent_mask_high.store(pattern.accent_mask_high, std::memory_order_relaxed);
        control.metronome_level_ppm.store(clamp_gain(impl_->config.metronome_level_ppm), std::memory_order_relaxed);
        control.metronome_sound.store(
            static_cast<int>(impl_->config.metronome_sound),
            std::memory_order_relaxed);
        control.remote_level_ppm.store(clamp_gain(impl_->config.remote_level_ppm), std::memory_order_relaxed);
        control.send_level_ppm.store(clamp_gain(impl_->config.send_level_ppm), std::memory_order_relaxed);
        control.output_level_ppm.store(clamp_gain(impl_->config.output_level_ppm), std::memory_order_relaxed);
        control.local_monitor_enabled.store(impl_->config.local_monitor_enabled, std::memory_order_relaxed);
        control.local_monitor_level_ppm.store(clamp_gain(impl_->config.local_monitor_level_ppm), std::memory_order_relaxed);
        control.playback_ratio_ppm.store(1000000, std::memory_order_relaxed);
        control.playback_ratio_applied_ppm.store(1000000, std::memory_order_relaxed);
        control.playback_ratio_ramping.store(false, std::memory_order_relaxed);
        control.playback_ratio_ramp_frames.store(
            static_cast<std::uint64_t>(impl_->config.sample_rate) *
                static_cast<std::uint64_t>(impl_->config.playback_ratio_ramp_ms) / 1000ULL,
            std::memory_order_relaxed);
        control.playback_release_return_ramp_frames.store(
            static_cast<std::uint64_t>(impl_->config.sample_rate) *
                audio::kPlaybackReleaseReturnRampMs / 1000ULL,
            std::memory_order_relaxed);
        control.metronome_mode.store(static_cast<int>(impl_->config.metronome_mode), std::memory_order_relaxed);
        control.leader_audio_local_click.store(impl_->config.leader_audio_local_click, std::memory_order_relaxed);
        control.metronome_epoch_sample_time.store(0, std::memory_order_relaxed);
        control.metronome_epoch_source_position.store(0.0, std::memory_order_relaxed);
        control.pending_grid_epoch_source_position.store(-1.0, std::memory_order_relaxed);
        control.pending_grid_epoch_frame.store(0, std::memory_order_relaxed);
        control.metronome_epoch_valid.store(true, std::memory_order_relaxed);
        control.metronome_clock_offset_frames.store(0, std::memory_order_relaxed);
        control.metronome_render_offset_frames.store(0, std::memory_order_relaxed);
        control.engine_frame_counter.store(0, std::memory_order_relaxed);
        control.test_input_mode.store(static_cast<int>(impl_->config.test_input), std::memory_order_relaxed);
        control.test_input_level_ppm.store(
            std::clamp(impl_->config.test_input_level_ppm, 0, 1000000),
            std::memory_order_relaxed);
        control.network_capture_requested_enabled.store(false, std::memory_order_relaxed);
        control.network_capture_enabled.store(false, std::memory_order_relaxed);
        control.network_capture_generation_requested.store(0, std::memory_order_relaxed);
        control.network_capture_generation_applied.store(0, std::memory_order_relaxed);
        control.network_capture_epoch_frame.store(0, std::memory_order_relaxed);
        control.network_capture_wake_signal.store(nullptr, std::memory_order_relaxed);
        control.network_capture_wake_frames.store(0, std::memory_order_relaxed);
        control.network_playback_enabled.store(false, std::memory_order_relaxed);
        control.network_playback_enabled_applied.store(false, std::memory_order_relaxed);
        control.pitch_analysis_enabled.store(false, std::memory_order_relaxed);
        impl_->pitch_analyzer = std::make_unique<PitchAnalyzer>(
            *impl_->pitch_ring,
            impl_->config.sample_rate,
            control.engine_frame_counter);

        impl_->recording_calibration = std::make_shared<audio::RecordingCalibrationCapture>(impl_->config.sample_rate);
        control.recording_calibration = impl_->recording_calibration.get();
        const long buffer_frames = impl_->config.audio_buffer_frames > 0
            ? impl_->config.audio_buffer_frames
            : 128;
        if (impl_->config.backend == EngineAudioBackend::Headless) {
            impl_->stream = std::make_unique<HeadlessDeviceStream>(
                static_cast<double>(impl_->config.sample_rate),
                buffer_frames,
                impl_->config.headless_clock_drift_ppm,
                impl_->config.input_channels,
                impl_->config.channels,
                *impl_->capture_ring,
                *impl_->pitch_ring,
                *impl_->playback_ring,
                impl_->config.playback_prefill_frames,
                control,
                impl_->recorder.get(),
                impl_->track_take_recorder.get());
        } else {
            impl_->stream = audio::start_duplex_stream(
                impl_->config.audio_device_id,
                static_cast<double>(impl_->config.sample_rate),
                impl_->config.audio_buffer_frames,
                impl_->config.input_channels,
                impl_->config.channels,
                *impl_->capture_ring,
                *impl_->pitch_ring,
                *impl_->playback_ring,
                impl_->config.playback_prefill_frames,
                control,
                impl_->recorder.get(),
                impl_->track_take_recorder.get(),
                impl_->config.wasapi,
                impl_->config.coreaudio,
                impl_->config.secondary_input);
        }
        impl_->stream_info = impl_->stream != nullptr ? impl_->stream->info() : audio::StreamInfo{};
        impl_->stream_info.secondary_input = impl_->config.secondary_input;
        const double active_rate = impl_->stream_info.sample_rate;
        if (active_rate > 0.0 &&
            std::abs(active_rate - static_cast<double>(impl_->config.sample_rate)) > 1.0) {
            std::ostringstream message;
            message << "active audio sample rate mismatch: requested " << impl_->config.sample_rate
                    << " Hz but device started at " << active_rate << " Hz";
            throw std::runtime_error(message.str());
        }
        impl_->supervisor = std::thread([implementation = impl_.get()] { implementation->supervise(); });
        impl_->set_lifecycle(EngineLifecycle::Local);
    } catch (...) {
        impl_->stream.reset();
        impl_->secondary_stream.reset();
        impl_->pitch_analyzer.reset();
        impl_->playback_ring.reset();
        impl_->pitch_ring.reset();
        impl_->capture_ring.reset();
        impl_->prepared_source.reset();
        impl_->track_take_recorder.reset();
        impl_->recorder.reset();
        impl_->control.reset();
        impl_->lifecycle.store(EngineLifecycle::Failed, std::memory_order_release);
        throw;
    }
}

std::shared_ptr<audio::RecordingCalibrationCapture> Engine::beginRecordingCalibration(
    std::size_t channel, std::string& error)
{
    std::lock_guard<std::mutex> lock(impl_->lifecycle_mutex);
    if (!impl_->control || !impl_->stream || impl_->config.backend != EngineAudioBackend::Device ||
        !impl_->config.input_source_router || channel >= impl_->config.channels.input.size() ||
        impl_->config.channels.output.empty() || impl_->track_take_recorder->armed() ||
        impl_->recorder->active() || impl_->transport_pending.load(std::memory_order_acquire) ||
        impl_->control->transport_playback_active.load() ||
        (impl_->prepared_source && impl_->prepared_source->playing())) {
        error = "Stop playback and recording, and start a real audio device with an input and output.";
        return {};
    }
    if (!impl_->recording_calibration->start(channel)) {
        error = "A calibration is already in progress."; return {};
    }
    return impl_->recording_calibration;
}

void Engine::requestStop() noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    impl_->stop_requested.store(true, std::memory_order_release);
}

void Engine::join() noexcept
{
    if (impl_ == nullptr) {
        return;
    }
    if (impl_->supervisor.joinable()) {
        impl_->supervisor.join();
    }
    std::lock_guard<std::mutex> lock(impl_->lifecycle_mutex);
    impl_->attachment_active.store(false, std::memory_order_relaxed);
    if (impl_->control != nullptr) {
        impl_->control->network_capture_requested_enabled.store(false, std::memory_order_release);
        impl_->control->network_playback_enabled.store(false, std::memory_order_release);
        impl_->control->pitch_analysis_enabled.store(false, std::memory_order_release);
    }
    impl_->stream.reset();
    impl_->secondary_stream.reset();
    if (impl_->control) impl_->control->secondary_input = nullptr;
    if (impl_->recording_calibration) impl_->recording_calibration->cancel();
    if (impl_->pitch_analyzer != nullptr) {
        impl_->pitch_analyzer->stop();
    }
    if (impl_->recorder != nullptr && impl_->recorder->stats().active) {
        std::string ignored;
        (void)impl_->recorder->stop(ignored);
    }
    if (impl_->track_take_recorder != nullptr) {
        impl_->track_take_recorder->cancel();
    }
    if (impl_->lifecycle.load(std::memory_order_relaxed) != EngineLifecycle::Failed) {
        impl_->set_lifecycle(EngineLifecycle::Stopped);
    }
}

bool Engine::submit(const EngineCommand& command) noexcept
{
    if (impl_ == nullptr || impl_->lifecycle.load(std::memory_order_acquire) != EngineLifecycle::Local) {
        return false;
    }
    return impl_->commands.push(command);
}

std::uint64_t Engine::currentFrame() const noexcept
{
    if (impl_ == nullptr || impl_->control == nullptr) return 0;
    return impl_->control->engine_frame_counter.load(std::memory_order_acquire);
}

EngineSnapshot Engine::snapshot() const noexcept
{
    EngineSnapshot result;
    if (impl_ == nullptr) {
        return result;
    }
    result.lifecycle = impl_->lifecycle.load(std::memory_order_acquire);
    result.backend = impl_->config.backend;
    result.command_queue_capacity = kCommandCapacity;
    result.command_queue_depth = impl_->commands.depth();
    result.command_queue_high_water = impl_->commands.highWater();
    result.command_queue_rejections = impl_->commands.drops();
    {
        std::lock_guard<std::mutex> lock(impl_->scheduled_mutex);
        result.scheduled_command_capacity = kScheduledCommandCapacity;
        result.scheduled_command_depth = impl_->scheduled_count;
        result.scheduled_command_high_water = impl_->scheduled_high_water;
        result.scheduled_command_rejections = impl_->scheduled_rejections;
    }
    result.event_queue_capacity = kEventCapacity;
    result.event_queue_depth = impl_->events.depth();
    result.event_queue_high_water = impl_->events.highWater();
    result.event_queue_drops = impl_->events.drops();
    if (impl_->control == nullptr) {
        return result;
    }
    const auto& control = *impl_->control;
    result.engine_frame = control.engine_frame_counter.load(std::memory_order_acquire);
    result.frame_clock_active = impl_->stream != nullptr;
    result.network_capture_enabled = control.network_capture_enabled.load(std::memory_order_relaxed);
    result.network_capture_generation = control.network_capture_generation_requested.load(std::memory_order_relaxed);
    result.network_capture_ready = result.network_capture_enabled &&
        result.network_capture_generation == control.network_capture_generation_applied.load(std::memory_order_acquire);
    result.network_capture_epoch_frame = control.network_capture_epoch_frame.load(std::memory_order_relaxed);
    result.network_capture_stale_frames_discarded =
        control.network_capture_stale_frames_discarded.load(std::memory_order_relaxed);
    result.network_capture_attach_count = impl_->capture_attach_count.load(std::memory_order_relaxed);
    result.network_capture_detach_count = impl_->capture_detach_count.load(std::memory_order_relaxed);
    result.network_playback_enabled = control.network_playback_enabled.load(std::memory_order_relaxed);
    result.metronome_enabled = control.metronome_enabled.load(std::memory_order_relaxed);
    result.recording_metronome = audio::recording_metronome_override(control);
    result.effective_metronome_enabled = result.recording_metronome.applies(result.engine_frame)
        ? result.recording_metronome.audible(result.engine_frame) : result.metronome_enabled;
    result.metronome_transport_gated =
        control.metronome_transport_gated.load(std::memory_order_relaxed);
    result.transport_playback_active =
        control.transport_playback_active.load(std::memory_order_relaxed);
    result.metronome_mode = static_cast<EngineMetronomeMode>(
        std::clamp(control.metronome_mode.load(std::memory_order_relaxed), 0, 2));
    result.leader_audio_local_click =
        control.leader_audio_local_click.load(std::memory_order_relaxed);
    result.metronome_pattern = metronome::sanitize({
        control.metronome_bpm.load(std::memory_order_relaxed),
        control.metronome_beats_per_bar.load(std::memory_order_relaxed),
        control.metronome_division.load(std::memory_order_relaxed),
        control.metronome_step_count.load(std::memory_order_relaxed),
        control.metronome_play_mask_low.load(std::memory_order_relaxed),
        control.metronome_play_mask_high.load(std::memory_order_relaxed),
        control.metronome_accent_mask_low.load(std::memory_order_relaxed),
        control.metronome_accent_mask_high.load(std::memory_order_relaxed),
        control.metronome_beat_unit.load(std::memory_order_relaxed),
        control.metronome_tempo_pulse_units.load(std::memory_order_relaxed),
    });
    result.metronome_level_ppm = control.metronome_level_ppm.load(std::memory_order_relaxed);
    result.metronome_sound = metronome::sanitize_click_sound(
        control.metronome_sound.load(std::memory_order_relaxed));
    result.remote_level_ppm = control.remote_level_ppm.load(std::memory_order_relaxed);
    result.send_level_ppm = control.send_level_ppm.load(std::memory_order_relaxed);
    result.output_level_ppm = control.output_level_ppm.load(std::memory_order_relaxed);
    result.local_monitor_enabled = control.local_monitor_enabled.load(std::memory_order_relaxed);
    result.local_monitor_level_ppm = control.local_monitor_level_ppm.load(std::memory_order_relaxed);
    result.playback_ratio_ppm = control.playback_ratio_ppm.load(std::memory_order_relaxed);
    result.playback_ratio_applied_ppm =
        control.playback_ratio_applied_ppm.load(std::memory_order_relaxed);
    result.playback_ratio_ramping =
        control.playback_ratio_ramping.load(std::memory_order_relaxed);
    result.playback_ratio_ramp_ms = impl_->config.playback_ratio_ramp_ms;
    result.metronome_epoch_frame = control.metronome_epoch_sample_time.load(std::memory_order_relaxed);
    result.metronome_epoch_source_position = control.metronome_epoch_source_position.load(std::memory_order_relaxed);
    result.metronome_epoch_valid = control.metronome_epoch_valid.load(std::memory_order_relaxed);
    result.metronome_clock_offset_frames = control.metronome_clock_offset_frames.load(std::memory_order_relaxed);
    result.metronome_render_offset_frames = control.metronome_render_offset_frames.load(std::memory_order_relaxed);
    result.metronome_pattern_origin_frame =
        control.metronome_pattern_origin_frame.load(std::memory_order_relaxed);
    result.metronome_pattern_origin_position =
        control.metronome_pattern_origin_position.load(std::memory_order_relaxed);
    result.metronome_pattern_source_frame = control.metronome_pattern_source_frame.load(std::memory_order_relaxed);
    result.prepared_timeline_span_capacity = audio::PreparedTrackSource::kPlaybackSpanCapacity;
    if (control.prepared_source) {
        result.prepared_timeline_span_overflows = control.prepared_source->playbackSpanOverflows();
        result.prepared_timeline_span_high_water = control.prepared_source->playbackSpanHighWater();
    }
    result.playback_tempo = audio::playback_tempo_at(control, result.engine_frame);
    result.listening_commit_raw_frame = control.musical_rate_commit_raw_frame.load(std::memory_order_acquire);
    result.pending_playback_tempo = audio::pending_playback_tempo(control);
    if (result.listening_commit_raw_frame != 0 && result.engine_frame >= result.listening_commit_raw_frame &&
        control.pending_grid_epoch_frame.load(std::memory_order_relaxed) == result.metronome_epoch_frame) {
        const double pendingEpoch = control.pending_grid_epoch_source_position.load(std::memory_order_relaxed);
        if (pendingEpoch >= 0.0) result.metronome_epoch_source_position = pendingEpoch;
    }
    result.metronome_pattern_origin_valid =
        control.metronome_pattern_origin_valid.load(std::memory_order_relaxed);
    result.metronome_pattern_source_start_seen =
        control.metronome_pattern_source_start_seen.load(std::memory_order_relaxed);
    result.transport_pending = impl_->transport_pending.load(std::memory_order_acquire);
    result.transport_revision = impl_->transport_revision.load(std::memory_order_relaxed);
    result.transport_action = impl_->transport_action.load(std::memory_order_relaxed);
    result.transport_target_frame = impl_->transport_target_frame.load(std::memory_order_relaxed);
    result.transport_source_frame = impl_->transport_source_frame.load(std::memory_order_relaxed);
    result.transport_musical_frame = impl_->transport_musical_frame.load(std::memory_order_relaxed);
    result.transport_countdown_start_frame =
        impl_->transport_countdown_start_frame.load(std::memory_order_relaxed);
    result.transport_commit_count = impl_->transport_commit_count.load(std::memory_order_relaxed);
    result.recording_count_in_active =
        control.recording_count_in_active.load(std::memory_order_acquire);
    result.playback_count_in_active =
        control.playback_count_in_active.load(std::memory_order_acquire);
    result.count_in_start_frame =
        control.recording_count_in_start_frame.load(std::memory_order_relaxed);
    result.count_in_target_frame =
        control.recording_count_in_target_frame.load(std::memory_order_relaxed);
    result.input_peak_ppm = control.input_peak_ppm.load(std::memory_order_relaxed);
    result.send_peak_ppm = control.send_peak_ppm.load(std::memory_order_relaxed);
    result.monitor_peak_ppm = control.monitor_peak_ppm.load(std::memory_order_relaxed);
    result.remote_peak_ppm = control.remote_peak_ppm.load(std::memory_order_relaxed);
    result.prepared_track_peak_ppm =
        control.prepared_track_peak_ppm.load(std::memory_order_relaxed);
    result.metronome_peak_ppm = control.metronome_peak_ppm.load(std::memory_order_relaxed);
    result.output_peak_ppm = control.output_peak_ppm.load(std::memory_order_relaxed);
    result.output_clipped_samples = control.output_clipped_samples.load(std::memory_order_relaxed);
    result.input_downmix.selected_channels =
        control.input_downmix_selected_channels.load(std::memory_order_relaxed);
    result.input_downmix.effective_weight_ppm =
        control.input_downmix_effective_weight_ppm.load(std::memory_order_relaxed);
    result.input_downmix.normalization_gain_ppm =
        control.input_downmix_normalization_gain_ppm.load(std::memory_order_relaxed);
    result.input_downmix.transition_count =
        control.input_downmix_transition_count.load(std::memory_order_relaxed);
    result.input_downmix.max_gain_change_per_block_ppm =
        control.input_downmix_max_gain_change_per_block_ppm.load(std::memory_order_relaxed);
    for (std::size_t channel = 0;
         channel < result.input_downmix.channel_weight_ppm.size();
         ++channel) {
        result.input_downmix.channel_weight_ppm[channel] =
            control.input_downmix_channel_weight_ppm[channel].load(
                std::memory_order_relaxed);
        result.input_downmix.channel_noise_floor_ppm[channel] =
            control.input_downmix_channel_noise_floor_ppm[channel].load(
                std::memory_order_relaxed);
    }
    if (impl_->pitch_analyzer != nullptr) {
        result.pitch = impl_->pitch_analyzer->snapshot();
    }
    result.pitch.callback_tap_enabled =
        control.pitch_analysis_enabled.load(std::memory_order_acquire);
    if (impl_->pitch_ring != nullptr) {
        result.pitch.ring_capacity_frames = impl_->pitch_ring->capacity();
        result.pitch.ring_depth_frames = impl_->pitch_ring->available_read();
        result.pitch.ring = impl_->pitch_ring->stats();
    }
    result.prepared_source_frame = control.prepared_source_frame.load(std::memory_order_relaxed);
    result.prepared_source_scheduled_start_frame =
        control.prepared_source_scheduled_start_frame.load(std::memory_order_relaxed);
    result.prepared_source_actual_start_frame =
        control.prepared_source_actual_start_frame.load(std::memory_order_relaxed);
    result.prepared_source_underruns = control.prepared_source_underruns.load(std::memory_order_relaxed);
    result.prepared_source_busy_events = control.prepared_source_busy_events.load(std::memory_order_relaxed);
    result.prepared_source_playing = impl_->prepared_source != nullptr && impl_->prepared_source->playing();
    if (impl_->prepared_source) {
        result.listening_source_cookie = impl_->prepared_source->appliedListeningCookie();
        result.listening_source_queue_depth = impl_->prepared_source->listeningQueueDepth();
        result.listening_source_queue_capacity = audio::PreparedTrackSource::kListeningCommandCapacity - 1;
    }
    if (impl_->capture_ring != nullptr) {
        result.capture_ring_capacity_frames = impl_->capture_ring->capacity();
        result.capture_ring_depth_frames = impl_->capture_ring->available_read();
        result.capture_ring = impl_->capture_ring->stats();
    }
    if (impl_->playback_ring != nullptr) {
        result.playback_ring_capacity_frames = impl_->playback_ring->capacity();
        result.playback_ring_depth_frames = impl_->playback_ring->available_read();
        result.playback_ring = impl_->playback_ring->stats();
    }
    if (impl_->stream != nullptr) {
        result.sample_rate = impl_->stream_info.sample_rate;
        result.audio_buffer_frames = impl_->stream_info.buffer_size;
        result.input_latency_frames = control.input_latency_frames.load(std::memory_order_relaxed);
        result.output_latency_frames = control.output_latency_frames.load(std::memory_order_relaxed);
        result.driver_output_ready_status =
            static_cast<audio::DriverOutputReadyStatus>(
                control.driver_output_ready_status.load(std::memory_order_acquire));
        result.driver_output_ready_error =
            control.driver_output_ready_error.load(std::memory_order_relaxed);
        result.driver_output_ready_latency_reduction_frames =
            control.driver_output_ready_latency_reduction_frames.load(
                std::memory_order_relaxed);
        result.recording_latency_adjustment_frames =
            control.recording_latency_adjustment_frames.load(std::memory_order_relaxed);
        result.recording_source_latency_frames = impl_->config.input_source_router != nullptr
            ? static_cast<std::uint64_t>(
                impl_->config.input_source_router->recording_latency_frames())
            : 0ULL;
        result.recording_latency_compensation_frames = audio::input_take_compensation_frames(control);
        result.recording_calibration_adjustment_frames = audio::applied_recording_calibration_frames(control);
        result.device_recording_calibration_frames = control.device_recording_calibration_frames.load(std::memory_order_acquire);
        result.callbacks = impl_->stream->callbacks();
        result.playback_prefilled = impl_->stream->playback_prefilled();
        result.callback_timing = impl_->stream->callback_timing_stats();
        result.device_status = impl_->stream->status();
        if (impl_->secondary_stream)
            result.secondary_input_status = impl_->secondary_stream->buffer().status();
        else
            result.secondary_input_status = impl_->stream->secondary_input_status();
    }
    if (impl_->recorder != nullptr) {
        const auto recording = impl_->recorder->snapshot();
        result.jam_recording.active = recording.active;
        result.jam_recording.start_frame = recording.start_audio_frame;
        result.jam_recording.stop_frame = recording.stop_audio_frame;
        result.jam_recording.frames_queued = recording.frames_queued;
        result.jam_recording.frames_written = recording.frames_written;
        result.jam_recording.dropped_frames = recording.dropped_frames;
        result.jam_recording.drop_events = recording.drop_events;
        result.jam_recording.writer_errors = recording.writer_errors;
        result.jam_recording.stem_signal_frames = recording.stem_signal_frames;
        result.jam_recording.queue_depth_frames = recording.queue_depth_frames;
        result.jam_recording.queue_capacity_frames = recording.queue_capacity_frames;
    }
    if (impl_->track_take_recorder != nullptr) {
        result.overdub_loop_frames = impl_->track_take_recorder->overdub().frames();
        result.overdub_monitor_active =
            impl_->track_take_recorder->overdub().monitoring_at(result.engine_frame);
        const auto take = impl_->track_take_recorder->snapshot();
        result.track_take = {
            take.armed,
            take.recording,
            take.finalized,
            take.start_frame,
            take.stop_frame,
            take.frames_queued,
            take.frames_written,
            take.dropped_frames,
            take.drop_events,
            take.writer_errors,
            take.queue_depth_frames,
            take.queue_capacity_frames,
        };
    }
    return result;
}

EngineGuiPeakSnapshot Engine::consumeGuiPeaks() noexcept
{
    EngineGuiPeakSnapshot result;
    if (impl_ == nullptr || impl_->control == nullptr) {
        return result;
    }
    auto& control = *impl_->control;
    if (impl_->track_take_recorder)
        result.recording_peak_ppm = impl_->track_take_recorder->consume_gui_peak_ppm();
    result.input_peak_ppm = control.gui_input_peak_ppm.exchange(0, std::memory_order_acq_rel);
    result.monitor_peak_ppm = control.gui_monitor_peak_ppm.exchange(0, std::memory_order_acq_rel);
    result.remote_peak_ppm = control.gui_remote_peak_ppm.exchange(0, std::memory_order_acq_rel);
    result.prepared_track_peak_ppm =
        control.gui_prepared_track_peak_ppm.exchange(0, std::memory_order_acq_rel);
    result.metronome_peak_ppm = control.gui_metronome_peak_ppm.exchange(0, std::memory_order_acq_rel);
    result.output_peak_ppm = control.gui_output_peak_ppm.exchange(0, std::memory_order_acq_rel);
    return result;
}

EngineColdSnapshot Engine::coldSnapshot() const
{
    EngineColdSnapshot result;
    if (impl_ == nullptr) {
        return result;
    }
    std::lock_guard<std::mutex> lock(impl_->lifecycle_mutex);
    result.stream = impl_->stream_info;
    if (impl_->stream != nullptr) {
        result.stream.input_latency_frames = impl_->control->input_latency_frames.load(std::memory_order_relaxed);
        result.stream.output_latency_frames = impl_->control->output_latency_frames.load(std::memory_order_relaxed);
    }
    if (impl_->recorder != nullptr) {
        const auto recording = impl_->recorder->stats();
        result.recording_folder = recording.folder;
        result.recording_sample_rate = recording.sample_rate;
    }
    return result;
}

bool Engine::pollEvent(EngineEvent& event) noexcept
{
    return impl_ != nullptr && impl_->events.pop(event);
}

NetworkCaptureAttachment Engine::attachNetworkCapture(
    RealtimeWakeSignal* wake_signal,
    std::size_t wake_frames) noexcept
{
    if (impl_ == nullptr ||
        impl_->lifecycle.load(std::memory_order_acquire) != EngineLifecycle::Local ||
        impl_->control == nullptr ||
        impl_->capture_ring == nullptr ||
        impl_->stream == nullptr) {
        return {};
    }
    bool expected = false;
    if (!impl_->attachment_active.compare_exchange_strong(
            expected,
            true,
            std::memory_order_acq_rel,
            std::memory_order_relaxed)) {
        return {impl_->active_attachment_generation.load(std::memory_order_acquire)};
    }
    impl_->control->network_capture_wake_signal.store(wake_signal, std::memory_order_relaxed);
    impl_->control->network_capture_wake_frames.store(
        wake_signal != nullptr ? wake_frames : 0, std::memory_order_relaxed);
    impl_->control->network_capture_requested_enabled.store(true, std::memory_order_release);
    const std::uint64_t generation =
        impl_->control->network_capture_generation_requested.fetch_add(1, std::memory_order_acq_rel) + 1ULL;
    impl_->active_attachment_generation.store(generation, std::memory_order_release);
    impl_->capture_attach_count.fetch_add(1, std::memory_order_relaxed);
    impl_->control->network_playback_enabled.store(true, std::memory_order_release);
    return {generation};
}

void Engine::detachNetworkCapture(NetworkCaptureAttachment attachment) noexcept
{
    if (impl_ == nullptr || impl_->control == nullptr || attachment.generation == 0 ||
        attachment.generation != impl_->active_attachment_generation.load(std::memory_order_acquire)) {
        return;
    }
    impl_->control->network_capture_requested_enabled.store(false, std::memory_order_release);
    impl_->control->network_playback_enabled.store(false, std::memory_order_release);
    (void)impl_->control->network_capture_generation_requested.fetch_add(1, std::memory_order_acq_rel);
    impl_->attachment_active.store(false, std::memory_order_release);
    impl_->capture_detach_count.fetch_add(1, std::memory_order_relaxed);
}

bool Engine::networkCaptureReady(NetworkCaptureAttachment attachment) const noexcept
{
    if (impl_ == nullptr || impl_->control == nullptr || attachment.generation == 0) {
        return false;
    }
    return impl_->attachment_active.load(std::memory_order_acquire) &&
        impl_->active_attachment_generation.load(std::memory_order_acquire) == attachment.generation &&
        impl_->control->network_capture_enabled.load(std::memory_order_acquire) &&
        impl_->control->network_capture_generation_applied.load(std::memory_order_acquire) == attachment.generation;
}

CapturedAudioBlock Engine::popNetworkCapture(
    NetworkCaptureAttachment attachment,
    std::span<std::int32_t> output) noexcept
{
    if (!networkCaptureReady(attachment) || impl_->capture_ring == nullptr || output.empty()) {
        return {};
    }
    // Network packets are fixed-size blocks. One exact ring operation avoids
    // consuming a partial device callback and avoids loading both indices
    // twice on every send.
    std::uint64_t first = 0;
    const std::size_t frames = impl_->capture_ring->pop_exact_timed(output, first);
    if (frames == 0) {
        return {};
    }
    return {first, frames};
}

std::size_t Engine::networkCaptureDepth(NetworkCaptureAttachment attachment) const noexcept
{
    if (!networkCaptureReady(attachment) || impl_->capture_ring == nullptr) {
        return 0;
    }
    return impl_->capture_ring->available_read();
}

audio::DeviceClockSample Engine::deviceClockSample() const noexcept
{
    return impl_ != nullptr && impl_->control != nullptr
        ? audio::device_processing::read_device_clock(*impl_->control) : audio::DeviceClockSample{};
}

std::size_t Engine::networkPlaybackDepth() const noexcept
{
    return impl_ != nullptr && impl_->playback_ring != nullptr
        ? impl_->playback_ring->available_read()
        : 0;
}

std::uint64_t Engine::networkPlaybackUnderrunFrames() const noexcept
{
    return impl_ != nullptr && impl_->playback_ring != nullptr
        ? impl_->playback_ring->underrun_frames()
        : 0;
}

std::size_t Engine::networkPlaybackCallbackFrames() const noexcept
{
    return impl_ != nullptr
        ? static_cast<std::size_t>(std::max<long>({0, impl_->stream_info.buffer_size,
            impl_->stream_info.maximum_callback_frames})) : 0;
}

audio::PlaybackRecoveryState Engine::networkPlaybackRecoveryState() const noexcept
{
    if (impl_ == nullptr || impl_->control == nullptr) return {};
    auto state = audio::device_processing::read_playback_recovery_state(*impl_->control);
    state.padding_policy = impl_->stream_info.recovery_padding_policy;
    return state;
}

NetworkPlaybackTimelineSnapshot Engine::networkPlaybackTimelineSnapshot() const noexcept
{
    NetworkPlaybackTimelineSnapshot result;
    if (impl_ == nullptr || impl_->playback_ring == nullptr || impl_->control == nullptr) {
        return result;
    }
    result.coherent = audio::device_processing::read_network_playback_timeline(
        *impl_->control,
        *impl_->playback_ring,
        result.engine_frame,
        result.queued_frames);
    return result;
}

std::size_t Engine::pushNetworkPlayback(std::span<const std::int32_t> input) noexcept
{
    return impl_ != nullptr &&
        impl_->playback_ring != nullptr &&
        impl_->control != nullptr &&
        impl_->control->network_playback_enabled.load(std::memory_order_acquire)
        ? impl_->playback_ring->push(input)
        : 0;
}

void Engine::requestNetworkPlaybackDrop(std::size_t frames) noexcept
{
    if (impl_ != nullptr && impl_->playback_ring != nullptr) {
        impl_->playback_ring->request_drop_oldest(frames);
    }
}

void Engine::setNetworkPlaybackRatio(double ratio) noexcept
{
    if (impl_ == nullptr || impl_->control == nullptr || !std::isfinite(ratio)) {
        return;
    }
    const int ratio_ppm = clamp_ratio(static_cast<int>(std::llround(ratio * 1000000.0)));
    impl_->control->playback_ratio_ppm.store(ratio_ppm, std::memory_order_relaxed);
}

const EngineConfig* Engine::config() const noexcept
{
    return impl_ != nullptr && impl_->has_config ? &impl_->config : nullptr;
}

bool engine_command_set_text(EngineCommand& command, std::string_view text) noexcept
{
    return set_bounded_text(command.text, text);
}

bool engine_command_set_id(EngineCommand& command, std::string_view id) noexcept
{
    return set_bounded_text(command.id, id);
}

std::string_view engine_event_text(const EngineEvent& event) noexcept
{
    return bounded_text(event.text);
}

std::string_view engine_event_id(const EngineEvent& event) noexcept
{
    return bounded_text(event.id);
}

} // namespace jam2
