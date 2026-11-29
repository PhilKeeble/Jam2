#include "audio_device_recovery.hpp"
#include "duplex_processing.hpp"

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <avrt.h>
#endif

namespace jam2::audio {
namespace {
class RecoveryClockWait {
public:
#if defined(_WIN32)
    RecoveryClockWait() {
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer_) throw std::runtime_error("Could not create recovery audio clock: " + std::to_string(GetLastError()));
        DWORD task = 0;
        mmcss_ = AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
        if (!mmcss_ || !AvSetMmThreadPriority(mmcss_, AVRT_PRIORITY_HIGH)) scheduling_error_ = GetLastError();
    }
    ~RecoveryClockWait() { if (mmcss_) AvRevertMmThreadCharacteristics(mmcss_); CloseHandle(timer_); }
    DWORD schedulingError() const noexcept { return scheduling_error_; }
#endif
    void until(std::chrono::steady_clock::time_point next) {
#if defined(_WIN32)
        const auto remaining = next - std::chrono::steady_clock::now();
        if (remaining <= remaining.zero()) return;
        LARGE_INTEGER due{};
        due.QuadPart = -std::max<std::int64_t>(1, std::chrono::duration_cast<std::chrono::nanoseconds>(remaining).count() / 100);
        if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE) ||
            WaitForSingleObject(timer_, INFINITE) != WAIT_OBJECT_0)
            throw std::runtime_error("Recovery audio clock wait failed: " + std::to_string(GetLastError()));
#else
        std::this_thread::sleep_until(next);
#endif
    }
private:
#if defined(_WIN32)
    HANDLE timer_ = nullptr;
    HANDLE mmcss_ = nullptr;
    DWORD scheduling_error_ = 0;
#endif
};

class RecoveringDeviceStream final : public DeviceStream {
public:
    RecoveringDeviceStream(DeviceStreamOpener opener, StreamControl& control,
        MonoRingBuffer& capture, MonoRingBuffer& pitch, MonoRingBuffer& playback,
        std::size_t prefill, OutputRecorder* recorder, TrackTakeRecorder* takes,
        DeviceRecoveryConfig config)
        : opener_(std::move(opener)), control_(control), config_(config)
    {
        if (!opener_ || !config.callback_timeout_ms || config.callback_timeout_ms > 5000 || !config.retry_min_ms ||
            config.retry_max_ms < config.retry_min_ms || config.retry_max_ms > 60000)
            throw std::invalid_argument("invalid audio device recovery configuration");
        fallback_.control = &control; fallback_.capture = &capture;
        fallback_.pitch = &pitch; fallback_.playback = &playback;
        fallback_.playback_prefill_frames = prefill;
        fallback_.recorder = recorder; fallback_.track_take_recorder = takes;
        owner_ = std::thread([this] { run(); });
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [this] { return started_; });
        if (startup_error_) {
            lock.unlock(); owner_.join(); std::rethrow_exception(startup_error_);
        }
    }
    ~RecoveringDeviceStream() override {
        stopping_.store(true, std::memory_order_release); changed_.notify_all();
        if (owner_.joinable()) owner_.join();
    }
    long callbacks() const override { return callbacks_.load(std::memory_order_relaxed); }
    bool playback_prefilled() const override { return prefilled_.load(std::memory_order_relaxed); }
    StreamInfo info() const override { std::lock_guard lock(mutex_); return info_; }
    DeviceStreamStatus status() const noexcept override { std::lock_guard lock(mutex_); return status_; }
    CallbackTimingStats callback_timing_stats() const override {
        std::lock_guard lock(mutex_); return timing_;
    }
private:
    using Clock = std::chrono::steady_clock;
    DeviceStreamOpener opener_;
    StreamControl& control_;
    DeviceRecoveryConfig config_;
    device_processing::DuplexProcessingState fallback_;
    std::vector<const std::int32_t*> silent_inputs_;
    std::vector<std::int32_t> silent_primary_;
    std::thread owner_, software_;
    std::atomic<bool> stopping_{false}, software_stop_{false};
    std::atomic<long> callbacks_{0};
    std::atomic<bool> prefilled_{false};
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    bool started_ = false;
    std::exception_ptr startup_error_;
    StreamInfo info_;
    DeviceStreamStatus status_;
    CallbackTimingStats timing_;
    std::atomic<std::uint64_t> software_frames_{0};

    void startSoftware() {
        fallback_.engine_frame_counter = control_.engine_frame_counter.load(std::memory_order_acquire);
        const auto stopped_frame = fallback_.engine_frame_counter;
        const auto device_clock = device_processing::read_device_clock(control_);
        const auto now_us = device_processing::callback_now_us();
        if (device_clock.time_us && now_us > device_clock.time_us) {
            const auto expected = device_clock.frame + static_cast<std::uint64_t>(
                (now_us - device_clock.time_us) * info_.sample_rate / 1000000.0);
            const auto block = static_cast<std::uint64_t>(info_.buffer_size);
            // Advance past unavailable hardware time instead of moving the jam
            // epoch backwards by the watchdog interval on every unplug.
            fallback_.engine_frame_counter = std::max(fallback_.engine_frame_counter,
                ((expected + block - 1) / block) * block);
        }
        // Prepared audio is sequential PCM, so advancing only the clock would
        // leave its musical phase behind. Consume just the unavailable interval
        // into preallocated scratch, with the existing scheduled-source logic.
        // This runs only at handover, after native processing has quiesced.
        for (auto frame = stopped_frame; control_.prepared_source && frame < fallback_.engine_frame_counter;) {
            const auto frames = static_cast<std::size_t>(std::min<std::uint64_t>(
                fallback_.playback_scratch.size(), fallback_.engine_frame_counter - frame));
            auto scratch = std::span(fallback_.playback_scratch).first(frames);
            std::fill(scratch.begin(), scratch.end(), 0);
            device_processing::mix_prepared_source(&control_, scratch, frame, {});
            frame += frames;
        }
        fallback_.callback_generation = control_.audio_callback_generation.load(std::memory_order_acquire) & ~1ULL;
        software_stop_.store(false, std::memory_order_release);
        software_ = std::thread([this] {
          try {
            RecoveryClockWait clock_wait;
#if defined(_WIN32)
            if (clock_wait.schedulingError()) recordError("Recovery audio priority unavailable: " + std::to_string(clock_wait.schedulingError()));
#endif
            auto next = Clock::now();
            const auto period = std::chrono::duration_cast<Clock::duration>(
                std::chrono::duration<double>(info_.buffer_size / info_.sample_rate));
            while (!software_stop_.load(std::memory_order_acquire) && !stopping_.load(std::memory_order_acquire)) {
                device_processing::process_duplex_block(fallback_, silent_inputs_,
                    static_cast<std::size_t>(info_.buffer_size), true, {});
                ++callbacks_; software_frames_.fetch_add(static_cast<std::uint64_t>(info_.buffer_size), std::memory_order_relaxed);
                next += period; clock_wait.until(next);
                if (next + period < Clock::now()) next = Clock::now();
            }
          } catch (const std::exception& error) {
            recordError(error.what());
            std::lock_guard lock(mutex_); status_.failed = true;
          } catch (...) {
            recordError("Unknown recovery audio clock failure");
            std::lock_guard lock(mutex_); status_.failed = true;
          }
        });
    }
    void stopSoftware() noexcept {
        software_stop_.store(true, std::memory_order_release);
        if (software_.joinable()) software_.join();
    }
    void recordError(std::string_view error) {
        std::lock_guard lock(mutex_);
        status_.recovery_error.fill(0);
        const auto length = std::min(error.size(), status_.recovery_error.size() - 1);
        std::memcpy(status_.recovery_error.data(), error.data(), length);
    }

    void wait(std::uint32_t milliseconds) {
        {
            std::unique_lock lock(mutex_);
            changed_.wait_for(lock, std::chrono::milliseconds(milliseconds),
                [this] { return stopping_.load(std::memory_order_acquire); });
        }
#if defined(_WIN32)
        // ASIO COM objects and their hidden windows belong to this thread.
        // Preserve STA message delivery while waiting between recovery polls.
        MSG message{};
        for (int count = 0; count < 32 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++count) {
            TranslateMessage(&message); DispatchMessageW(&message);
        }
#endif
    }
    void run() noexcept {
        try {
            auto stream = opener_();
            if (!stream) throw std::runtime_error("audio device opener returned no stream");
            info_ = stream->info();
            if (info_.buffer_size <= 0 || info_.sample_rate <= 0)
                throw std::runtime_error("audio device reported invalid processing dimensions");
            silent_primary_.resize(static_cast<std::size_t>(info_.buffer_size), 0);
            silent_inputs_.resize(info_.channels.input.size(), silent_primary_.data());
            device_processing::prepare_duplex_processing(fallback_,
                static_cast<std::size_t>(info_.buffer_size), silent_inputs_.size(), info_.sample_rate);
            stream->resumeProcessing();
            { std::lock_guard lock(mutex_); started_ = true;
              status_.callback_timeout_ms = config_.callback_timeout_ms;
              status_.retry_min_ms = config_.retry_min_ms; status_.retry_max_ms = config_.retry_max_ms; }
            changed_.notify_all();
            auto last_callback = Clock::now(), outage_start = last_callback, next_retry = last_callback;
            auto physical = stream->hardwareCallbacks();
            long previous_callbacks = 0;
            auto retry_ms = config_.retry_min_ms;
            while (!stopping_.load(std::memory_order_acquire)) {
                const auto now = Clock::now();
                if (stream) {
                    const auto current = stream->hardwareCallbacks();
                    if (current != physical) { physical = current; last_callback = now; }
                    const auto native_status = stream->status();
                    const auto age = std::chrono::duration_cast<std::chrono::microseconds>(now - last_callback).count();
                    const auto count = stream->callbacks();
                    callbacks_.fetch_add(std::max(0L, count - previous_callbacks), std::memory_order_relaxed);
                    previous_callbacks = count;
                    prefilled_.store(stream->playback_prefilled(), std::memory_order_relaxed);
                    { std::lock_guard lock(mutex_); status_.callback_age_us = static_cast<std::uint64_t>(age);
                      timing_ = stream->callback_timing_stats(); }
                    if (native_status.failed || age >= static_cast<std::int64_t>(config_.callback_timeout_ms) * 1000) {
                        stream->suspendProcessing();
                        // Quiescence precedes clock handover. The software clock
                        // is independent of potentially slow driver destruction.
                        const auto final_count = stream->callbacks();
                        callbacks_.fetch_add(std::max(0L, final_count - previous_callbacks), std::memory_order_relaxed);
                        startSoftware();
                        outage_start = now; next_retry = now + std::chrono::milliseconds(config_.retry_min_ms);
                        retry_ms = config_.retry_min_ms;
                        { std::lock_guard lock(mutex_); ++status_.recovery_events;
                          status_.recovery_state = DeviceRecoveryState::WaitingForDevice;
                          status_.error = native_status.error; }
                        recordError(native_status.failed ? "ASIO device requested reset or stopped" : "Primary device callbacks stopped");
                        const auto close_error = stream->closeDevice();
                        if (close_error) {
                            std::lock_guard lock(mutex_); status_.error = close_error;
                        }
                        stream.reset();
                    }
                } else if (now >= next_retry) {
                    { std::lock_guard lock(mutex_); ++status_.reopen_attempts;
                      status_.recovery_state = DeviceRecoveryState::Reopening; }
                    try {
                        auto candidate = opener_();
                        if (!candidate) throw std::runtime_error("audio device opener returned no stream");
                        const auto reopened = candidate->info();
                        if (reopened.sample_rate != info_.sample_rate || reopened.buffer_size != info_.buffer_size ||
                            reopened.channels.input != info_.channels.input || reopened.channels.output != info_.channels.output)
                            throw std::runtime_error("returned audio device configuration changed");
                        // Native callbacks acknowledge a suspended open before
                        // taking clock ownership back from the software worker.
                        const auto baseline = candidate->hardwareCallbacks();
                        const auto deadline = Clock::now() + std::chrono::milliseconds(config_.callback_timeout_ms);
                        while (!stopping_ && candidate->hardwareCallbacks() == baseline && Clock::now() < deadline) wait(2);
                        if (stopping_) break;
                        if (candidate->hardwareCallbacks() == baseline || candidate->status().failed)
                            throw std::runtime_error("returned audio device callbacks are not ready");
                        stopSoftware();
                        candidate->resumeProcessing();
                        stream = std::move(candidate); previous_callbacks = 0;
                        physical = stream->hardwareCallbacks(); last_callback = Clock::now();
                        { std::lock_guard lock(mutex_); info_ = reopened;
                          status_.recovery_state = DeviceRecoveryState::Running;
                          ++status_.recovery_completions; status_.error = 0;
                          status_.recovery_duration_us = static_cast<std::uint64_t>(
                              std::chrono::duration_cast<std::chrono::microseconds>(last_callback - outage_start).count());
                          status_.recovery_error.fill(0); }
                    } catch (const std::exception& error) {
                        recordError(error.what());
                        { std::lock_guard lock(mutex_); status_.recovery_state = DeviceRecoveryState::WaitingForDevice; }
                        retry_ms = std::min(config_.retry_max_ms, retry_ms * 2);
                        next_retry = Clock::now() + std::chrono::milliseconds(retry_ms);
                    }
                }
                { std::lock_guard lock(mutex_); status_.software_clock_frames = software_frames_.load(std::memory_order_relaxed);
                  status_.callback_age_us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - last_callback).count());
                  if (!stream) status_.recovery_duration_us = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - outage_start).count());
                  if (status_.failed) break; }
                wait(5);
            }
            if (stream) stream->suspendProcessing();
            stopSoftware();
            { std::lock_guard lock(mutex_); status_.recovery_state = DeviceRecoveryState::Stopped; }
        } catch (...) {
            stopSoftware();
            std::lock_guard lock(mutex_);
            if (!started_) startup_error_ = std::current_exception();
            else status_.failed = true;
            started_ = true; changed_.notify_all();
        }
    }
};
}

std::unique_ptr<DeviceStream> start_recovering_device_stream(
    DeviceStreamOpener opener, StreamControl& control,
    MonoRingBuffer& capture, MonoRingBuffer& pitch, MonoRingBuffer& playback,
    std::size_t prefill, OutputRecorder* recorder, TrackTakeRecorder* takes,
    DeviceRecoveryConfig config)
{
    return std::make_unique<RecoveringDeviceStream>(std::move(opener), control,
        capture, pitch, playback, prefill, recorder, takes, config);
}
} // namespace jam2::audio
