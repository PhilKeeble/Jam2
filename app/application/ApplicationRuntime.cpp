#include "ApplicationRuntime.hpp"
#include "coreaudio_device_setup.hpp"

#include <QMetaObject>

#include <algorithm>
#include <exception>
#include <cmath>
#include <utility>

ApplicationRuntime::ApplicationRuntime(QObject* parent)
    : QObject(parent)
{
    poll_timer_.setInterval(20);
    QObject::connect(&poll_timer_, &QTimer::timeout, this, [this] { pollEngine(); });
    poll_timer_.start();

    host_.startup = [this](const Jam2RuntimeStartup& startup) {
        QMetaObject::invokeMethod(this, [this, startup] {
            if (onStartup) onStartup(startup);
        }, Qt::QueuedConnection);
    };
    host_.network_snapshot = [this](const Jam2NetworkOperationalSnapshot& snapshot) {
        publishNetworkSnapshot(snapshot);
    };
    host_.connection_diagnostics = [this](const ConnectionDiagnosticsSnapshot& snapshot) {
        publishConnectionDiagnostics(snapshot);
    };
    host_.log = [this](std::string_view message) {
        const QString text = QString::fromUtf8(message.data(), static_cast<qsizetype>(message.size()));
        QMetaObject::invokeMethod(this, [this, text] {
            if (onLog) onLog(text);
        }, Qt::QueuedConnection);
    };
    host_.error = [this](std::string_view message) {
        const QString text = QString::fromUtf8(message.data(), static_cast<qsizetype>(message.size()));
        QMetaObject::invokeMethod(this, [this, text] {
            if (onError) onError(text);
        }, Qt::QueuedConnection);
    };
}

ApplicationRuntime::~ApplicationRuntime()
{
    shutdown();
}

bool ApplicationRuntime::ensureEngine(
    const Jam2RuntimeOptions& options,
    bool leaderAudioLocalClick)
{
    if (!options.audio_device_id && !options.headless_audio) {
        host_.engine = nullptr;
        return true;
    }
    jam2::EngineConfig requested = jam2_make_engine_config(options, leaderAudioLocalClick);
    try {
        if (!requested.wasapi.output_endpoint_id.empty())
            requested.channels = jam2::audio::automatic_wasapi_channels(requested.wasapi, jam2::audio::list_devices());
        if (!requested.coreaudio.output_device_uid.empty()) {
            const auto plan = jam2::audio::plan_coreaudio_devices(requested.coreaudio, requested.channels,
                jam2::audio::list_devices(), requested.secondary_input);
            requested.channels = plan.device_channels;
            requested.audio_device_id = plan.output.id;
        }
    } catch (const std::exception& exception) {
        if (onError) onError(QString::fromUtf8(exception.what()));
        return false;
    }
    if (engine_ != nullptr) {
        const jam2::EngineConfig* active = engine_->config();
        if (active != nullptr && !jam2_engine_restart_required(*active, requested)) {
            ++engine_reuses_;
            host_.engine = engine_.get();
            jam2::EngineCommand command;
            command.type = jam2::EngineCommandType::SetLeaderAudioLocalClick;
            command.enabled = leaderAudioLocalClick;
            (void)engine_->submit(command);
            command = {};
            command.type = jam2::EngineCommandType::SetMetronomeSound;
            command.value = static_cast<int>(options.metronome_sound);
            (void)engine_->submit(command);
            command = {};
            command.type = jam2::EngineCommandType::SetMetronomeTransportGated;
            command.enabled = options.metronome_transport_gated;
            (void)engine_->submit(command);
            return true;
        }
        stopNetwork();
        engine_->requestStop();
        engine_->join();
        engine_.reset();
        ++engine_restarts_;
    }
    try {
        const auto secondaryChannels = requested.secondary_input.enabled() ? requested.secondary_input.channels.size() : 0U;
        if (secondaryChannels && requested.channels.input.size() + secondaryChannels > jam2::audio::kMaximumInputSources)
            throw std::runtime_error("Primary and secondary inputs together support up to 16 selected channels");
        input_source_router_ = std::make_unique<jam2::audio::InputSourceRouter>(
            8192U, requested.channels.input.size() + secondaryChannels);
        for (std::size_t index = 0; index < requested.channels.input.size() + secondaryChannels &&
             index < jam2::audio::kMaximumInputSources; ++index) {
            jam2::audio::InputSourceConfiguration source;
            source.kind = jam2::audio::InputSourceKind::Audio;
            source.first_channel = index;
            source.enabled = true;
            if (!input_source_router_->configure(index, source)) {
                throw std::runtime_error("Could not configure local audio input source");
            }
        }
        requested.input_source_router = input_source_router_.get();
        engine_ = std::make_unique<jam2::Engine>();
        engine_->start(requested);
        host_.engine = engine_.get();
        ++engine_starts_;
        return true;
    } catch (const std::exception& exception) {
        host_.engine = nullptr;
        engine_.reset();
        input_source_router_.reset();
        if (onError) onError(QString::fromUtf8(exception.what()));
        return false;
    }
}

bool ApplicationRuntime::startLocal(const Jam2RuntimeOptions& options)
{
    stopNetwork();
    return ensureEngine(options, true);
}

bool ApplicationRuntime::startNetwork(const Jam2RuntimeOptions& options)
{
    stopNetwork();
    if (!ensureEngine(options, false)) {
        return false;
    }
    host_.reset();
    host_.engine = engine_.get();
    host_.track_sync_enabled.store(
        track_sync_enabled_.load(std::memory_order_acquire),
        std::memory_order_release);
    host_.recording_sync_enabled.store(
        recording_sync_enabled_.load(std::memory_order_acquire),
        std::memory_order_release);
    host_.lane_recording_isolation_enabled.store(
        lane_recording_isolation_enabled_.load(std::memory_order_acquire),
        std::memory_order_release);
    network_running_.store(true, std::memory_order_release);
    network_worker_ = std::thread([this, options] {
        const int result = jam2_run_network_runtime(options, host_);
        network_running_.store(false, std::memory_order_release);
        QMetaObject::invokeMethod(this, [this, result] {
            if (onNetworkFinished) onNetworkFinished(result);
        }, Qt::QueuedConnection);
    });
    return true;
}

void ApplicationRuntime::stopNetwork()
{
    host_.stop_requested.store(true, std::memory_order_release);
    if (network_worker_.joinable()) {
        network_worker_.join();
    }
    network_running_.store(false, std::memory_order_release);
    host_.reset();
    std::lock_guard<std::mutex> lock(network_snapshot_mutex_);
    network_snapshot_.reset();
}

void ApplicationRuntime::shutdown()
{
    poll_timer_.stop();
    stopNetwork();
    if (engine_ != nullptr) {
        engine_->requestStop();
        engine_->join();
        engine_.reset();
    }
    input_source_router_.reset();
    host_.engine = nullptr;
}

bool ApplicationRuntime::isRunning() const noexcept
{
    return engine_ != nullptr && engine_->snapshot().lifecycle == jam2::EngineLifecycle::Local;
}

bool ApplicationRuntime::isNetworkRunning() const noexcept
{
    return network_running_.load(std::memory_order_acquire);
}

bool ApplicationRuntime::submit(const jam2::EngineCommand& command) noexcept
{
    if (engine_ == nullptr) {
        return false;
    }
    return isNetworkRunning() ? host_.submitCommand(command) : engine_->submit(command);
}

bool ApplicationRuntime::updatePeers(const std::vector<Jam2RuntimePeer>& peers)
{
    return isNetworkRunning() && host_.submitPeerUpdate(peers);
}

bool ApplicationRuntime::reprobePeers() noexcept
{
    if (!isNetworkRunning()) {
        return false;
    }
    host_.submitPeerReprobe();
    return true;
}

bool ApplicationRuntime::requestGridAssignmentRecovery() noexcept
{
    if (!isNetworkRunning()) return false;
    host_.submitGridAssignmentRecovery();
    return true;
}

bool ApplicationRuntime::setPeerGainDb(std::uint64_t peerId, double gainDb) noexcept
{
    if (!isNetworkRunning() || peerId == 0 || !std::isfinite(gainDb) ||
        gainDb < -60.0 || gainDb > 12.0) {
        return false;
    }
    const double gain = gainDb <= -60.0 ? 0.0 : std::pow(10.0, gainDb / 20.0);
    const int gainPpm = static_cast<int>(std::lround(
        std::clamp(gain, 0.0, 4.0) * 1000000.0));
    return host_.submitPeerGain(peerId, gainPpm);
}

bool ApplicationRuntime::setMetronomeCompensation(
    const Jam2MetronomeCompensationSettings& settings) noexcept
{
    return isNetworkRunning() && host_.submitMetronomeCompensation(settings);
}

void ApplicationRuntime::setTransportClockAvailable(bool available) noexcept
{
    host_.transport_clock_available.store(available, std::memory_order_release);
}

void ApplicationRuntime::setTrackSyncEnabled(bool enabled) noexcept
{
    track_sync_enabled_.store(enabled, std::memory_order_release);
    host_.track_sync_enabled.store(enabled, std::memory_order_release);
}

void ApplicationRuntime::setRecordingSyncEnabled(bool enabled) noexcept
{
    recording_sync_enabled_.store(enabled, std::memory_order_release);
    host_.recording_sync_enabled.store(enabled, std::memory_order_release);
}

void ApplicationRuntime::setLaneRecordingIsolationEnabled(bool enabled) noexcept
{
    lane_recording_isolation_enabled_.store(enabled, std::memory_order_release);
    host_.lane_recording_isolation_enabled.store(enabled, std::memory_order_release);
}

jam2::EngineSnapshot ApplicationRuntime::engineSnapshot() const noexcept
{
    return engine_ != nullptr ? engine_->snapshot() : jam2::EngineSnapshot{};
}

jam2::EngineColdSnapshot ApplicationRuntime::engineColdSnapshot() const
{
    return engine_ ? engine_->coldSnapshot() : jam2::EngineColdSnapshot{};
}
std::shared_ptr<jam2::audio::RecordingCalibrationCapture> ApplicationRuntime::beginRecordingCalibration(
    std::size_t channel, QString& error)
{
    if (!engine_ || isNetworkRunning()) { error = QStringLiteral("Start a local audio device and disconnect the jam first."); return {}; }
    std::string message; auto result = engine_->beginRecordingCalibration(channel, message);
    error = QString::fromStdString(message); return result;
}

jam2::EngineGuiPeakSnapshot ApplicationRuntime::consumeGuiPeaks() noexcept
{
    return engine_ != nullptr ? engine_->consumeGuiPeaks() : jam2::EngineGuiPeakSnapshot{};
}

std::optional<Jam2NetworkOperationalSnapshot> ApplicationRuntime::networkSnapshot() const
{
    std::lock_guard<std::mutex> lock(network_snapshot_mutex_);
    return network_snapshot_;
}

void ApplicationRuntime::pollEngine()
{
    if (engine_ == nullptr) {
        return;
    }
    const jam2::EngineSnapshot snapshot = engine_->snapshot();
    if (onEngineSnapshot) onEngineSnapshot(snapshot);
    jam2::EngineEvent event;
    std::size_t count = 0;
    while (count < 32 && engine_->pollEvent(event)) {
        if (onEngineEvent) onEngineEvent(event);
        ++count;
    }
}

void ApplicationRuntime::publishNetworkSnapshot(Jam2NetworkOperationalSnapshot snapshot)
{
    {
        std::unique_lock<std::mutex> lock(network_snapshot_mutex_, std::try_to_lock);
        if (!lock.owns_lock()) {
            // Operational GUI telemetry is replaceable. Never make the UDP
            // worker wait for a GUI reader holding the previous snapshot.
            return;
        }
        network_snapshot_ = snapshot;
    }
    QMetaObject::invokeMethod(this, [this, snapshot = std::move(snapshot)] {
        if (onNetworkSnapshot) onNetworkSnapshot(snapshot);
    }, Qt::QueuedConnection);
}

void ApplicationRuntime::publishConnectionDiagnostics(ConnectionDiagnosticsSnapshot snapshot)
{
    QMetaObject::invokeMethod(this, [this, snapshot = std::move(snapshot)] {
        if (onConnectionDiagnostics) onConnectionDiagnostics(snapshot);
    }, Qt::QueuedConnection);
}
