#include "TrackRecordingWorkflow.hpp"

#include "transport_timing.hpp"
#include "playback_loop.hpp"

#include <QDir>
#include <QUuid>
#include <QtGlobal>

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace {

std::uint64_t rawFrameFromMusicalFrame(
    std::uint64_t musicalFrame,
    std::int64_t renderOffsetFrames) noexcept
{
    return jam2::transport_raw_frame_from_musical(
        musicalFrame, renderOffsetFrames);
}

std::uint64_t musicalFrameFromRawFrame(
    std::uint64_t rawFrame,
    std::int64_t renderOffsetFrames) noexcept
{
    return jam2::transport_musical_frame_from_raw(
        rawFrame, renderOffsetFrames);
}

int remainingCountInBeats(
    std::uint64_t currentFrame,
    std::uint64_t startFrame,
    std::uint64_t beatFrames) noexcept
{
    if (currentFrame >= startFrame || beatFrames == 0) {
        return 0;
    }
    const std::uint64_t remaining = startFrame - currentFrame;
    return static_cast<int>(std::clamp<std::uint64_t>(
        1ULL + (remaining - 1ULL) / beatFrames,
        1ULL,
        static_cast<std::uint64_t>((std::numeric_limits<int>::max)())));
}

bool positiveBeatFrames(
    double secondsPerBeat,
    int sampleRate,
    std::uint64_t& frames) noexcept
{
    if (!std::isfinite(secondsPerBeat) || secondsPerBeat <= 0.0 ||
        sampleRate <= 0) {
        return false;
    }
    const long double scaled = static_cast<long double>(secondsPerBeat) *
        static_cast<long double>(sampleRate);
    if (!std::isfinite(scaled) || scaled < 0.5L || scaled >
        static_cast<long double>((std::numeric_limits<long long>::max)())) {
        return false;
    }
    frames = static_cast<std::uint64_t>(std::llround(scaled));
    return frames > 0;
}

}

std::optional<jam2::gui::RecordingStopSchedule>
jam2::gui::recording_stop_schedule(const PlaybackGrid::Position& position, int beatsPerBar,
                                   std::optional<std::uint64_t> requestedBeat) noexcept
{
    if (!position.engineAnchored || position.sampleRate <= 0 || beatsPerBar <= 0 ||
        !std::isfinite(position.secondsPerBeat) || position.secondsPerBeat <= 0 ||
        position.absoluteBeat > UINT64_MAX - 65ULL * beatsPerBar || position.rawCurrentFrame == UINT64_MAX)
        return std::nullopt;
    auto beat = requestedBeat.value_or((position.absoluteBeat / beatsPerBar + 1) * beatsPerBar);
    if (beat > position.absoluteBeat + 64ULL * beatsPerBar ||
        (beat < position.absoluteBeat && position.absoluteBeat - beat > static_cast<unsigned>(beatsPerBar)))
        return std::nullopt;
    for (int i = 0; i < 64; ++i) {
        const auto musical = position.frameAtBeat(beat);
        const auto raw = rawFrameFromMusicalFrame(musical, position.renderOffsetFrames);
        // A delayed authenticated stop still finishes capture locally. It must
        // never leave one peer recording forever after the agreed boundary.
        if (requestedBeat ||
            (raw > position.rawCurrentFrame &&
             raw - position.rawCurrentFrame > static_cast<unsigned>(position.sampleRate) / 4))
            return RecordingStopSchedule{beat, qMax(raw, position.rawCurrentFrame + 1), musical};
        beat += beatsPerBar;
    }
    return std::nullopt;
}

std::optional<jam2::gui::RecordingBeatSchedule> jam2::gui::shared_recording_schedule(
    const PlaybackGrid::Position& position, std::uint64_t countdownBeat,
    std::uint64_t targetBeat, int beatsPerBar) noexcept
{
    if (!position.engineAnchored || position.sampleRate <= 0 || targetBeat < countdownBeat ||
        !std::isfinite(position.secondsPerBeat) || position.secondsPerBeat <= 0 || beatsPerBar <= 0) return std::nullopt;
    const auto rawCountdown = jam2::transport_raw_frame_from_musical(position.frameAtBeat(countdownBeat), position.renderOffsetFrames);
    if (rawCountdown > position.rawCurrentFrame) return RecordingBeatSchedule{countdownBeat, targetBeat, false};
    const auto next = synced_recording_countdown_beat(position, beatsPerBar);
    const auto countIn = targetBeat - countdownBeat;
    if (!next || next > UINT64_MAX - countIn) return std::nullopt;
    return RecordingBeatSchedule{next, next + countIn, true};
}

std::uint64_t jam2::gui::recording_count_in_start_beat(
    std::uint64_t absoluteBeat,
    std::uint64_t rawCurrentFrame,
    std::uint64_t nextBeatRawFrame,
    int sampleRate) noexcept
{
    if (absoluteBeat == (std::numeric_limits<std::uint64_t>::max)()) {
        return (std::numeric_limits<std::uint64_t>::max)();
    }
    const std::uint64_t nextBeat = absoluteBeat + 1ULL;
    const std::uint64_t minimumLeadFrames =
        static_cast<std::uint64_t>(qMax(1, sampleRate) / 5);
    const std::uint64_t minimumCountdownRawFrame =
        rawCurrentFrame > (std::numeric_limits<std::uint64_t>::max)() - minimumLeadFrames
        ? (std::numeric_limits<std::uint64_t>::max)()
        : rawCurrentFrame + minimumLeadFrames;
    if (nextBeatRawFrame < minimumCountdownRawFrame) {
        return nextBeat == (std::numeric_limits<std::uint64_t>::max)()
            ? (std::numeric_limits<std::uint64_t>::max)()
            : nextBeat + 1ULL;
    }
    return nextBeat;
}

bool jam2::gui::recording_grid_ready_for_count_in(bool epochValid) noexcept
{
    return epochValid;
}

std::uint64_t jam2::gui::global_transport_elapsed_frames(
    bool playing,
    bool engineAnchored,
    std::uint64_t rawCurrentFrame,
    std::uint64_t actualStartFrame) noexcept
{
    if (!playing || !engineAnchored || rawCurrentFrame < actualStartFrame) {
        return 0;
    }
    return rawCurrentFrame - actualStartFrame;
}

std::uint64_t jam2::gui::next_safe_grid_beat_raw_frame(
    const PlaybackGrid::Position& position) noexcept
{
    if (!position.engineAnchored || position.sampleRate <= 0) {
        return 0;
    }
    const std::uint64_t leadFrames =
        static_cast<std::uint64_t>(position.sampleRate / 5);
    const std::uint64_t minimumLead = position.rawCurrentFrame >
        (std::numeric_limits<std::uint64_t>::max)() - leadFrames
        ? (std::numeric_limits<std::uint64_t>::max)()
        : position.rawCurrentFrame + leadFrames;
    if (!position.running) {
        return minimumLead;
    }
    if (!std::isfinite(position.secondsPerBeat) ||
        position.secondsPerBeat <= 0.0 ||
        position.absoluteBeat == (std::numeric_limits<std::uint64_t>::max)()) {
        return 0;
    }
    const auto targetForBeat = [&position](std::uint64_t beat) {
        const long double offset = static_cast<long double>(beat) *
            static_cast<long double>(position.secondsPerBeat) *
            static_cast<long double>(position.sampleRate);
        const long double maximumOffset = std::min(
            static_cast<long double>(
                (std::numeric_limits<std::uint64_t>::max)() - position.epochFrame),
            static_cast<long double>((std::numeric_limits<long long>::max)()));
        if (!std::isfinite(offset) || offset < 0.0L || offset > maximumOffset) {
            return (std::numeric_limits<std::uint64_t>::max)();
        }
        return rawFrameFromMusicalFrame(
            position.frameAtBeat(beat),
            position.renderOffsetFrames);
    };
    std::uint64_t beat = position.absoluteBeat + 1ULL;
    std::uint64_t target = targetForBeat(beat);
    if (target < minimumLead &&
        beat != (std::numeric_limits<std::uint64_t>::max)()) {
        target = targetForBeat(beat + 1ULL);
    }
    return target;
}

std::uint64_t jam2::gui::synced_recording_countdown_beat(
    const PlaybackGrid::Position& position,
    int beatsPerBar) noexcept
{
    (void)beatsPerBar;
    if (!position.engineAnchored || !position.running) {
        return 0;
    }
    std::uint64_t beatFrames = 0;
    if (!positiveBeatFrames(
            position.secondsPerBeat, position.sampleRate, beatFrames)) {
        return 0;
    }
    const std::uint64_t countdownRawFrame =
        jam2::gui::next_safe_grid_beat_raw_frame(position);
    if (beatFrames == 0 || countdownRawFrame == 0) {
        return 0;
    }
    const std::uint64_t countdownMusicalFrame = musicalFrameFromRawFrame(
        countdownRawFrame, position.renderOffsetFrames);
    if (position.tempo.rate_ppm != 1000000 || position.tempo.anchor_frame != 0 || position.tempo.anchor_position != 0.0) {
        const double elapsed = position.tempo.position(countdownMusicalFrame) - position.epochSourcePosition;
        const double sourceBeatFrames = position.secondsPerBeat * position.tempo.rate() * position.sampleRate;
        return elapsed >= 0.0 && sourceBeatFrames > 0.0
            ? static_cast<std::uint64_t>(std::floor(elapsed / sourceBeatFrames + 0.5)) : 0;
    }
    if (countdownMusicalFrame < position.epochFrame) return 0;
    const std::uint64_t elapsed = countdownMusicalFrame - position.epochFrame;
    return elapsed > (std::numeric_limits<std::uint64_t>::max)() - beatFrames / 2ULL
        ? 0
        : (elapsed + beatFrames / 2ULL) / beatFrames;
}

bool jam2::gui::prepared_attach_has_applied(
    std::uint64_t pendingTargetFrame,
    std::uint64_t engineFrame,
    std::uint64_t preparedScheduledStartFrame) noexcept
{
    return pendingTargetFrame > 0 && engineFrame >= pendingTargetFrame &&
        preparedScheduledStartFrame == pendingTargetFrame;
}

namespace {

bool globalTransportStartSchedule(
    const PlaybackGrid::Position& position,
    int countInBars,
    int beatsPerBar,
    std::uint64_t& countdownStartFrame,
    std::uint64_t& targetFrame,
    std::uint64_t& targetMusicalFrame) noexcept
{
    if (countInBars <= 0) {
        targetFrame = jam2::gui::next_safe_grid_beat_raw_frame(position);
        countdownStartFrame = targetFrame;
        targetMusicalFrame = musicalFrameFromRawFrame(
            targetFrame, position.renderOffsetFrames);
        return targetFrame != 0;
    }
    if (!position.engineAnchored || !position.running) {
        return false;
    }
    std::uint64_t beatFrames = 0;
    if (!positiveBeatFrames(
            position.secondsPerBeat, position.sampleRate, beatFrames)) {
        return false;
    }
    const std::uint64_t beats = static_cast<std::uint64_t>(qMax(1, beatsPerBar));
    const std::uint64_t bars = static_cast<std::uint64_t>(countInBars);
    countdownStartFrame = jam2::gui::next_safe_grid_beat_raw_frame(position);
    if (countdownStartFrame == 0 || beatFrames == 0 ||
        bars > (std::numeric_limits<std::uint64_t>::max)() / beats) {
        return false;
    }
    const std::uint64_t countInBeats = bars * beats;
    const std::uint64_t countdownMusicalFrame =
        musicalFrameFromRawFrame(
            countdownStartFrame, position.renderOffsetFrames);
    if (countInBeats >
        ((std::numeric_limits<std::uint64_t>::max)() - countdownMusicalFrame) /
            beatFrames) {
        return false;
    }
    targetMusicalFrame = countdownMusicalFrame + countInBeats * beatFrames;
    targetFrame = rawFrameFromMusicalFrame(
        targetMusicalFrame, position.renderOffsetFrames);
    return countdownStartFrame < targetFrame;
}

bool quantizedRecordingSchedule(
    int countInBars,
    const PlaybackGrid::Position& position,
    int beatsPerBar,
    std::uint64_t& countdownStartFrame,
    std::uint64_t& targetFrame,
    std::uint64_t& targetMusicalFrame,
    QString& error) noexcept
{
    if (!position.engineAnchored || !position.running) {
        error = QStringLiteral(
            "recording count-in is waiting for a running engine grid");
        return false;
    }
    std::uint64_t beatFrames = 0;
    if (!positiveBeatFrames(
            position.secondsPerBeat, position.sampleRate, beatFrames)) {
        error = QStringLiteral("recording count-in has an invalid beat interval");
        return false;
    }
    const std::uint64_t beats =
        static_cast<std::uint64_t>(qMax(1, beatsPerBar));
    const std::uint64_t countdownBeat =
        jam2::gui::synced_recording_countdown_beat(position, beatsPerBar);
    if (countdownBeat == 0 || countdownBeat >
        ((std::numeric_limits<std::uint64_t>::max)() - position.epochFrame) /
            beatFrames) {
        error = QStringLiteral(
            "recording count-in target exceeds the engine clock range");
        return false;
    }
    const std::uint64_t countdownMusicalFrame =
        position.frameAtBeat(countdownBeat);
    const std::uint64_t countInBeats =
        static_cast<std::uint64_t>(qMax(0, countInBars)) * beats;
    if (countInBeats >
        ((std::numeric_limits<std::uint64_t>::max)() - countdownMusicalFrame) /
            beatFrames) {
        error = QStringLiteral(
            "recording start target exceeds the engine clock range");
        return false;
    }
    targetMusicalFrame = position.frameAtBeat(countdownBeat + countInBeats);
    countdownStartFrame = rawFrameFromMusicalFrame(
        countdownMusicalFrame, position.renderOffsetFrames);
    targetFrame = rawFrameFromMusicalFrame(
        targetMusicalFrame, position.renderOffsetFrames);
    if (targetFrame == 0 || countdownStartFrame > targetFrame) {
        error = QStringLiteral("recording count-in produced an invalid schedule");
        return false;
    }
    return true;
}

}

int jam2::gui::resolve_active_sample_rate(
    int sessionSampleRate,
    double engineSampleRate,
    int configuredSampleRate) noexcept
{
    if (sessionSampleRate > 0) {
        return sessionSampleRate;
    }
    if (std::isfinite(engineSampleRate) && engineSampleRate > 0.0 &&
        engineSampleRate <= static_cast<double>((std::numeric_limits<int>::max)())) {
        return static_cast<int>(std::lround(engineSampleRate));
    }
    return configuredSampleRate > 0 ? configuredSampleRate : 48000;
}

bool jam2::gui::sample_rate_matches_engine(
    int expectedSampleRate,
    double engineSampleRate) noexcept
{
    return expectedSampleRate > 0 && std::isfinite(engineSampleRate) &&
        engineSampleRate > 0.0 &&
        std::abs(engineSampleRate - static_cast<double>(expectedSampleRate)) <= 1.0;
}

TrackRecordingWorkflow::TrackRecordingWorkflow(
    CommandSubmitter submitter,
    SnapshotProvider snapshotProvider)
    : command_submitter_(std::move(submitter)),
      snapshot_provider_(std::move(snapshotProvider))
{}

bool TrackRecordingWorkflow::submit(
    jam2::EngineCommand command,
    std::uint64_t* submittedCookie) noexcept
{
    command.cookie = ++command_cookie_;
    try {
        if (!command_submitter_ || !command_submitter_(command)) {
            return false;
        }
        if (submittedCookie != nullptr) {
            *submittedCookie = command.cookie;
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool TrackRecordingWorkflow::submitTakeCommand(jam2::EngineCommand command) noexcept
{
    if (active_take_command_cookie_count_ >= active_take_command_cookies_.size()) {
        return false;
    }
    std::uint64_t cookie = 0;
    if (!submit(command, &cookie)) {
        return false;
    }
    active_take_command_cookies_[active_take_command_cookie_count_++] = cookie;
    return true;
}

bool TrackRecordingWorkflow::ownsTakeCommandCookie(std::uint64_t cookie) const noexcept
{
    return cookie != 0 && std::find(
        active_take_command_cookies_.cbegin(),
        active_take_command_cookies_.cbegin() + active_take_command_cookie_count_,
        cookie) != active_take_command_cookies_.cbegin() +
            active_take_command_cookie_count_;
}

void TrackRecordingWorkflow::clearTakeCommandCookies() noexcept
{
    active_take_command_cookies_.fill(0);
    active_take_command_cookie_count_ = 0;
}

void TrackRecordingWorkflow::clearActiveTakeState() noexcept
{
    input_take_active_ = false;
    (void)endRecordingMetronome();
    active_take_id_.clear();
    active_take_sample_rate_ = 0;
    clearTakeCommandCookies();
    clearRecordingSchedule();
}

bool TrackRecordingWorkflow::seekPrepared(
    std::uint64_t sourceFrame,
    std::uint64_t targetFrame) noexcept
{
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::PreparedSeek;
    command.frame = targetFrame;
    command.frame_end = sourceFrame;
    return submit(command);
}

bool TrackRecordingWorkflow::seekMetronome(std::uint64_t sourceFrame, std::uint64_t targetFrame) noexcept
{
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::ScheduleMetronomeSeek;
    command.frame = targetFrame;
    command.frame_end = sourceFrame;
    return submit(command);
}

bool TrackRecordingWorkflow::beginRecordingMetronome(std::uint64_t countdownStart,
                                                     std::uint64_t start, std::uint64_t stop) noexcept
{
    if (!recording_plan_.metronome) return true;
    if (countdownStart > start || (stop != 0 && stop < start)) return false;
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::SetRecordingMetronome;
    command.recording_metronome = {true, recording_plan_.metronome->countIn,
        recording_plan_.metronome->recording, countdownStart, start, stop};
    if (!submit(command)) return false;
    recording_metronome_requested_ = true;
    recording_metronome_release_pending_ = false;
    return true;
}
bool TrackRecordingWorkflow::setRecordingMetronomeEnabled(bool enabled) noexcept
{
    if (recording_metronome_requested_ && !recording_metronome_release_pending_) {
        jam2::EngineCommand command;
        command.type = jam2::EngineCommandType::SetRecordingMetronomeClick;
        command.enabled = enabled;
        if (!submit(command)) return false;
    }
    if (recording_plan_.metronome) recording_plan_.metronome->recording = enabled;
    return true;
}

bool TrackRecordingWorkflow::endRecordingMetronome() noexcept
{
    if (!recording_metronome_requested_) return true;
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::SetRecordingMetronome;
    if (!submit(command)) {
        recording_metronome_release_pending_ = true;
        return false;
    }
    recording_metronome_requested_ = false;
    recording_metronome_release_pending_ = false;
    return true;
}

bool TrackRecordingWorkflow::setPunchRecording(std::uint64_t start, std::uint64_t end) noexcept
{
    if (input_take_active_ || (end != 0 && end <= start)) return false;
    punch_start_frame_ = end > start ? start : 0;
    punch_end_frame_ = end > start ? end : 0;
    return true;
}

QString TrackRecordingWorkflow::newTakeOutputPath(const QString& requested)
{
    if (requested.isEmpty() || !QFileInfo::exists(requested)) return requested;
    const QFileInfo file(requested);
    QString stem=file.completeBaseName();const auto suffix=stem.lastIndexOf(QStringLiteral("-take-"));
    if(suffix>=0&&!QUuid(stem.mid(suffix+6)).isNull())stem.truncate(suffix);
    return file.dir().absoluteFilePath(stem + QStringLiteral("-take-") +
        QUuid::createUuid().toString(QUuid::WithoutBraces) + QStringLiteral(".wav"));
}

bool TrackRecordingWorkflow::setPreparedLoop(
    bool enabled,
    std::uint64_t startFrame,
    std::uint64_t endFrame,
    std::uint64_t timelineEndFrame) noexcept
{
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::PreparedSetLoop;
    command.prepared_timeline_end_frame = timelineEndFrame;
    command.frame_end = enabled ? startFrame : 0ULL;
    command.signed_value = enabled && endFrame > startFrame
        ? static_cast<std::int64_t>(endFrame)
        : (enabled ? (std::numeric_limits<std::int64_t>::max)() : 0);
    return submit(command);
}

bool TrackRecordingWorkflow::restartPrepared(
    const PlaybackGrid::Position& position,
    bool localOnly,
    int countInBars,
    int beatsPerBar,
    PreparedStartPosition startPosition) noexcept
{
    const bool useCursor = startPosition == PreparedStartPosition::Cursor && manual_seek_valid_;
    const auto cursor = useCursor ? manual_seek_source_ : 0ULL;
    manual_seek_valid_ = false;
    std::uint64_t countdownStart = 0;
    std::uint64_t target = 0;
    std::uint64_t targetMusicalFrame = 0;
    if (!globalTransportStartSchedule(
            position,
            countInBars,
            beatsPerBar,
            countdownStart,
            target,
            targetMusicalFrame)) {
        return false;
    }
    jam2::EngineCommand seek;
    seek.type = jam2::EngineCommandType::PreparedSeek;
    seek.frame = target;
    seek.frame_end = cursor;
    if (!submit(seek)) {
        return false;
    }
    jam2::EngineCommand play;
    play.type = jam2::EngineCommandType::PreparedPlay;
    play.frame = target;
    if (!submit(play)) {
        return false;
    }
    cancelPreparedAttach();
    const bool scheduled = scheduleGlobalTransportStart(
        countdownStart,
        target,
        targetMusicalFrame,
        localOnly,
        cursor);
    if (scheduled && useCursor) noteManualPreparedSeek(cursor,target);
    return scheduled;
}

bool TrackRecordingWorkflow::restartGlobalTransport(
    const PlaybackGrid::Position& position,
    bool localOnly,
    int countInBars,
    int beatsPerBar) noexcept
{
    std::uint64_t countdownStart = 0;
    std::uint64_t target = 0;
    std::uint64_t targetMusicalFrame = 0;
    if (!globalTransportStartSchedule(
            position,
            countInBars,
            beatsPerBar,
            countdownStart,
            target,
            targetMusicalFrame)) {
        return false;
    }
    if (manual_seek_valid_) manual_seek_engine_ = target;
    return scheduleGlobalTransportStart(
        countdownStart,
        target,
        targetMusicalFrame,
        localOnly,
        manual_seek_valid_ ? manual_seek_source_ : 0);
}

bool TrackRecordingWorkflow::scheduleBankRestart(
    std::uint64_t targetFrame,
    std::uint64_t musicalFrame,
    bool preparedAvailable) noexcept
{
    manual_seek_valid_ = false;
    if (targetFrame == 0) return false;
    jam2::EngineCommand source;
    // Stop leaves the previous Section's samples loaded, so a received shared
    // restart can play them again. Clear the source at the launch boundary.
    source.type = preparedAvailable
        ? jam2::EngineCommandType::PreparedSeek
        : jam2::EngineCommandType::UnloadPreparedTrack;
    source.frame = targetFrame;
    source.frame_end = 0;
    if (!submit(source)) return false;
    if (preparedAvailable) {
        jam2::EngineCommand play;
        play.type = jam2::EngineCommandType::PreparedPlay;
        play.frame = targetFrame;
        if (!submit(play)) return false;
    }
    cancelPreparedAttach();
    return scheduleGlobalTransportStart(targetFrame, targetFrame, musicalFrame);
}

bool TrackRecordingWorkflow::scheduleGlobalTransportStart(
    std::uint64_t countdownStartFrame,
    std::uint64_t targetFrame,
    std::uint64_t musicalFrame,
    bool localOnly,
    std::uint64_t sourceFrame) noexcept
{
    jam2::EngineCommand transport;
    transport.type = jam2::EngineCommandType::ScheduleTransport;
    transport.transport_local_only = localOnly;
    transport.transport_action = jam2::EngineTransportAction::TrackRestart;
    transport.transport_source_frame = sourceFrame;
    transport.transport_target_frame = targetFrame;
    transport.transport_musical_frame = musicalFrame;
    transport.transport_countdown_start_frame = countdownStartFrame;
    if (!submit(transport)) {
        return false;
    }
    resync_ = RecordingResync::Idle;
    recording_attach_ = {};
    global_transport_requested_playing_ = true;
    pending_global_transport_countdown_start_frame_ = countdownStartFrame;
    pending_global_transport_start_frame_ = targetFrame;
    pending_global_transport_stop_frame_ = 0;
    return true;
}

bool TrackRecordingWorkflow::stopPrepared(
    std::uint64_t targetFrame,
    std::uint64_t musicalFrame,
    bool localOnly) noexcept
{
    // A bank change may already have queued a later seek/play. Invalidate that
    // generation first so a user Stop cannot be followed by the stale bank
    // restart after the stop boundary.
    jam2::EngineCommand cancel;
    cancel.type = jam2::EngineCommandType::CancelTransport;
    if (!submit(cancel)) {
        return false;
    }
    jam2::EngineCommand stop;
    stop.type = jam2::EngineCommandType::PreparedStop;
    stop.frame = targetFrame;
    if (!submit(stop)) {
        return false;
    }
    manual_seek_valid_ = false;
    cancelPreparedAttach();
    jam2::EngineCommand transport;
    transport.type = jam2::EngineCommandType::ScheduleTransport;
    transport.transport_local_only = localOnly;
    transport.transport_action = jam2::EngineTransportAction::TrackStop;
    transport.transport_target_frame = targetFrame;
    transport.transport_musical_frame = musicalFrame;
    transport.transport_countdown_start_frame = targetFrame;
    if (!submit(transport)) {
        return false;
    }
    resync_ = RecordingResync::Idle;
    recording_attach_ = {};
    global_transport_requested_playing_ = false;
    pending_global_transport_countdown_start_frame_ = 0;
    pending_global_transport_start_frame_ = 0;
    if (targetFrame == 0) {
        clearGlobalTransport();
    } else {
        pending_global_transport_stop_frame_ = targetFrame;
    }
    return true;
}

void TrackRecordingWorkflow::noteManualPreparedSeek(
    qint64 sourceFrame,
    qint64 engineFrame) noexcept
{
    prepared_source_frame_ = sourceFrame;
    prepared_engine_frame_ = engineFrame;
    manual_seek_valid_ = true;
    manual_seek_source_ = static_cast<std::uint64_t>(qMax<qint64>(0,sourceFrame));
    manual_seek_engine_ = static_cast<std::uint64_t>(qMax<qint64>(0,engineFrame));
}

void TrackRecordingWorkflow::notePreparedAttachScheduled(
    std::uint64_t targetFrame) noexcept
{
    pending_prepared_attach_target_frame_ = targetFrame;
}

void TrackRecordingWorkflow::cancelPreparedAttach() noexcept
{
    pending_prepared_attach_target_frame_ = 0;
}

double TrackRecordingWorkflow::sectionSourceOrigin(const PlaybackGrid::Position& position) const noexcept
{
    if (!manual_seek_valid_ || manual_seek_engine_ < global_transport_start_frame_)
        return global_transport_source_origin_;
    const auto musical = jam2::transport_musical_frame_from_raw(
        manual_seek_engine_, position.renderOffsetFrames);
    return position.tempo.position(musical) - manual_seek_source_ * position.tempo.rate();
}

qint64 TrackRecordingWorkflow::currentAudiblePositionMs(
    const PlaybackGrid::Position& enginePosition,
    qint64 durationMs,
    qint64 loopStartMs,
    qint64 loopEndMs) const noexcept
{
    if (prepared_sample_rate_ <= 0) {
        return 0;
    }
    if (manual_seek_valid_) {
        // A mix reload may still report zero during the scheduled-start wait.
        // Keep the cursor at its selected source until the transport advances.
        auto source = manual_seek_source_;
        std::uint64_t elapsed = 0;
        const bool playing = prepared_playing_ || global_transport_playing_;
        if (playing && enginePosition.engineAnchored && enginePosition.rawCurrentFrame >= manual_seek_engine_) {
            elapsed = enginePosition.rawCurrentFrame - manual_seek_engine_;
        }
        const auto frames = [&](qint64 ms) { return static_cast<std::uint64_t>(qMax<qint64>(0, ms)) * prepared_sample_rate_ / 1000; };
        if (playing) source = jam2::advance_looped_source(source, elapsed,
            loopEndMs > loopStartMs ? frames(loopStartMs) : 0,
            frames(loopEndMs > loopStartMs ? loopEndMs : durationMs), frames(durationMs));
        return static_cast<qint64>(source * 1000 / prepared_sample_rate_);
    }
    if (global_transport_playing_ && !prepared_playing_) {
        // The transport owns time even in an empty section or a silent tail.
        auto ms = currentTransportPositionMs(enginePosition, durationMs);
        const auto end = loopEndMs > loopStartMs ? loopEndMs : durationMs;
        const auto start = loopEndMs > loopStartMs ? loopStartMs : 0;
        return static_cast<qint64>(jam2::advance_looped_source(0, static_cast<std::uint64_t>(qMax<qint64>(0, ms)),
            qMax<qint64>(0, start), qMax<qint64>(0, end), qMax<qint64>(0, durationMs)));
    }
    qint64 sourceFrame = prepared_source_frame_;
    if (prepared_playing_ && enginePosition.engineAnchored &&
        static_cast<qint64>(enginePosition.rawCurrentFrame) >= prepared_engine_frame_) {
        sourceFrame += static_cast<qint64>(enginePosition.rawCurrentFrame) - prepared_engine_frame_;
    }
    return qBound<qint64>(0, sourceFrame * 1000 / prepared_sample_rate_, durationMs);
}

qint64 TrackRecordingWorkflow::currentTransportPositionMs(
    const PlaybackGrid::Position& enginePosition,
    qint64 durationMs) const noexcept
{
    (void)durationMs;
    if (enginePosition.sampleRate <= 0) {
        return 0;
    }
    if (global_transport_playing_ && enginePosition.engineAnchored &&
        (enginePosition.tempo.rate_ppm != 1000000 || enginePosition.tempo.anchor_frame != 0 || enginePosition.tempo.anchor_position != 0.0)) {
        const double sourceElapsed = std::max(0.0, enginePosition.tempo.position(enginePosition.currentFrame) - global_transport_source_origin_);
        return static_cast<qint64>(std::min(sourceElapsed * 1000.0 / enginePosition.sampleRate,
            static_cast<double>((std::numeric_limits<qint64>::max)() - 1024LL)));
    }
    const std::uint64_t elapsedFrames = jam2::gui::global_transport_elapsed_frames(
        global_transport_playing_,
        enginePosition.engineAnchored,
        enginePosition.rawCurrentFrame,
        global_transport_start_frame_);
    const std::uint64_t sampleRate = static_cast<std::uint64_t>(enginePosition.sampleRate);
    const std::uint64_t wholeSeconds = elapsedFrames / sampleRate;
    const std::uint64_t remainingFrames = elapsedFrames % sampleRate;
    const std::uint64_t maximumMs = static_cast<std::uint64_t>(
        (std::numeric_limits<qint64>::max)());
    if (wholeSeconds > maximumMs / 1000ULL) {
        return (std::numeric_limits<qint64>::max)();
    }
    const std::uint64_t elapsedMs = wholeSeconds * 1000ULL +
        remainingFrames * 1000ULL / sampleRate;
    return static_cast<qint64>(elapsedMs);
}

TrackRecordingWorkflow::PreparedAttachPlan
TrackRecordingWorkflow::preparedAttachPlan(
    const PlaybackGrid::Position& enginePosition,
    qint64 preparedFrames,
    double preparedSpeed,
    PlaybackLoop loop) const noexcept
{
    if (preparedFrames <= 0) return {};
    // A mix can finish rendering between scheduling RecordStart and its
    // first engine snapshot. An immediate stopped swap after the queued
    // seek/play would leave the source stopped at zero on the downbeat.
    if (recording_attach_.alignToTransport && !global_transport_playing_ &&
        enginePosition.rawCurrentFrame <= recording_attach_.targetFrame)
        return recording_attach_;
    if (!global_transport_requested_playing_) return {};

    const std::uint64_t songStart = globalTransportTimelineStartFrame();
    std::uint64_t targetFrame = global_transport_playing_
        ? jam2::gui::next_safe_grid_beat_raw_frame(enginePosition)
        : songStart;
    if (targetFrame <= enginePosition.rawCurrentFrame) {
        targetFrame = jam2::gui::next_safe_grid_beat_raw_frame(enginePosition);
    }
    if (targetFrame == 0) {
        return {};
    }

    const bool passage = loop.endFrame > loop.startFrame;
    const auto advance = [&](std::uint64_t source, std::uint64_t elapsed) {
        return jam2::advance_looped_source(source, elapsed, passage ? loop.startFrame : 0,
            passage ? loop.endFrame : static_cast<std::uint64_t>(preparedFrames),
            static_cast<std::uint64_t>(preparedFrames));
    };
    // A newly received take replaces the WAV, not the running passage. Use
    // the actual source anchor so odd loop passes cannot attach in the intro.
    if (passage && prepared_playing_ && targetFrame >= static_cast<std::uint64_t>(prepared_engine_frame_)) {
        return {true, targetFrame, advance(static_cast<std::uint64_t>(qMax<qint64>(0, prepared_source_frame_)),
            targetFrame - static_cast<std::uint64_t>(prepared_engine_frame_))};
    }
    if (manual_seek_valid_ && targetFrame >= manual_seek_engine_) {
        return {true, targetFrame, advance(manual_seek_source_, targetFrame - manual_seek_engine_)};
    }

    const std::uint64_t elapsed = targetFrame >= songStart
        ? targetFrame - songStart
        : 0ULL;
    if (enginePosition.tempo.rate_ppm != 1000000 || enginePosition.tempo.anchor_frame != 0 ||
        enginePosition.tempo.anchor_position != 0.0 || preparedSpeed != 1.0) {
        const auto targetMusical = jam2::transport_musical_frame_from_raw(targetFrame, enginePosition.renderOffsetFrames);
        const double origin = global_transport_playing_ ? global_transport_source_origin_ : enginePosition.tempo.position(
            jam2::transport_musical_frame_from_raw(songStart, enginePosition.renderOffsetFrames));
        const double source = std::max(0.0, enginePosition.tempo.position(targetMusical) - origin) /
            std::clamp(preparedSpeed, 0.10, 2.0);
        if (!passage)
            return {true, targetFrame, static_cast<std::uint64_t>(std::fmod(source, static_cast<double>(preparedFrames)))};
        if (source >= static_cast<double>(loop.endFrame))
            return {true, targetFrame, loop.startFrame + static_cast<std::uint64_t>(std::fmod(
                source - static_cast<double>(loop.endFrame), static_cast<double>(loop.endFrame - loop.startFrame)))};
        return {true, targetFrame, advance(0, static_cast<std::uint64_t>(source))};
    }
    return {
        true,
        targetFrame,
        advance(0, elapsed)};
}

void TrackRecordingWorkflow::consumeSnapshot(
    const jam2::EngineSnapshot& snapshot,
    const MetronomeTransportController::SnapshotUpdate& transportUpdate) noexcept
{
    if (recording_metronome_release_pending_) (void)endRecordingMetronome();
    input_latency_frames_ = static_cast<std::uint32_t>(std::max<long>(0, snapshot.input_latency_frames));
    output_latency_frames_ = static_cast<std::uint32_t>(std::max<long>(0, snapshot.output_latency_frames));
    source_latency_frames_ = snapshot.recording_source_latency_frames;
    applied_latency_frames_ = snapshot.recording_latency_compensation_frames;
    latency_sample_rate_ = qMax(1, static_cast<int>(std::lround(snapshot.sample_rate)));
    prepared_engine_frame_ = static_cast<qint64>(snapshot.engine_frame);
    prepared_source_frame_ = static_cast<qint64>(snapshot.prepared_source_frame);
    prepared_actual_start_frame_ = snapshot.prepared_source_actual_start_frame;
    prepared_playing_ = snapshot.prepared_source_playing;
    if (snapshot.transport_revision < observed_transport_revision_ ||
        snapshot.transport_commit_count < observed_transport_commit_count_) {
        // A replacement engine starts both counters from zero. Treat that as
        // a new transport generation so its first scheduled/committed action
        // cannot be mistaken for one already observed on the previous engine.
        observed_transport_revision_ = 0;
        observed_transport_commit_count_ = 0;
        clearGlobalTransport();
    }
    // A reply can be in transit or waiting for a WAV render when a
    // more recent shared play/stop arrives. Discard it in either case.
    if (jam2::is_track_sync_transport_action(snapshot.transport_action) &&
        (snapshot.transport_revision > observed_transport_revision_ ||
         snapshot.transport_commit_count > observed_transport_commit_count_))
        resync_ = RecordingResync::Idle;
    if (snapshot.transport_revision > observed_transport_revision_) {
        observed_transport_revision_ = snapshot.transport_revision;
        recording_attach_ = {};
        if (snapshot.transport_pending && snapshot.transport_action == jam2::EngineTransportAction::RecordStart)
            recording_attach_ = {true, snapshot.transport_target_frame, snapshot.transport_source_frame};
        const bool sourceStart = snapshot.transport_action == jam2::EngineTransportAction::TrackRestart ||
            snapshot.transport_action == jam2::EngineTransportAction::RecordStart;
        if (sourceStart && snapshot.transport_source_frame > 0) {
            noteManualPreparedSeek(snapshot.transport_source_frame, snapshot.transport_target_frame);
        }
        if ((sourceStart && (snapshot.transport_source_frame == 0 ||
             snapshot.transport_target_frame != manual_seek_engine_)) ||
            snapshot.transport_action == jam2::EngineTransportAction::TrackStop) manual_seek_valid_ = false;
        if (snapshot.transport_pending &&
            (snapshot.transport_action == jam2::EngineTransportAction::TrackRestart ||
             snapshot.transport_action == jam2::EngineTransportAction::TrackPlay)) {
            global_transport_requested_playing_ = true;
            pending_global_transport_countdown_start_frame_ =
                snapshot.transport_countdown_start_frame;
            pending_global_transport_start_frame_ = snapshot.transport_target_frame;
            pending_global_transport_stop_frame_ = 0;
        } else if (snapshot.transport_pending &&
                   snapshot.transport_action ==
                       jam2::EngineTransportAction::TrackStop) {
            global_transport_requested_playing_ = false;
            pending_global_transport_countdown_start_frame_ = 0;
            pending_global_transport_start_frame_ = 0;
            pending_global_transport_stop_frame_ = snapshot.transport_target_frame;
        }
    }
    if (snapshot.transport_commit_count > observed_transport_commit_count_) {
        observed_transport_commit_count_ = snapshot.transport_commit_count;
        recording_attach_ = {};
        if (snapshot.transport_action == jam2::EngineTransportAction::TrackRestart ||
            snapshot.transport_action == jam2::EngineTransportAction::TrackPlay ||
            snapshot.transport_action == jam2::EngineTransportAction::RecordStart) {
            global_transport_requested_playing_ = true;
            global_transport_playing_ = true;
            global_transport_start_frame_ = snapshot.transport_target_frame;
            global_transport_source_origin_ = snapshot.playback_tempo.position(jam2::transport_musical_frame_from_raw(
                snapshot.transport_target_frame, snapshot.metronome_render_offset_frames));
            pending_global_transport_countdown_start_frame_ = 0;
            pending_global_transport_start_frame_ = 0;
            pending_global_transport_stop_frame_ = 0;
        } else if (snapshot.transport_action ==
                   jam2::EngineTransportAction::TrackStop) {
            clearGlobalTransport();
        }
    }
    if (pending_global_transport_start_frame_ > 0 &&
        snapshot.engine_frame >= pending_global_transport_start_frame_ &&
        !snapshot.transport_pending) {
        // A committed start is handled above by transport_commit_count. If the
        // target passed without a commit, a grid revision canceled the request.
        // Clear the requested-playing state so Global Play can be tried again.
        clearGlobalTransport();
    }
    if (pending_global_transport_stop_frame_ > 0 &&
        snapshot.engine_frame >= pending_global_transport_stop_frame_) {
        clearGlobalTransport();
    }
    if (jam2::gui::prepared_attach_has_applied(
            pending_prepared_attach_target_frame_,
            snapshot.engine_frame,
            snapshot.prepared_source_scheduled_start_frame)) {
        pending_prepared_attach_target_frame_ = 0;
    }
    if (snapshot.sample_rate > 0.0) {
        prepared_sample_rate_ = static_cast<int>(std::lround(snapshot.sample_rate));
    }
    if (transportUpdate.recordingScheduleAdvanced) {
        recording_countdown_start_frame_ = transportUpdate.recordingCountdownStartFrame;
        // Loop capture starts on the shared target; the engine gates the punch
        // window inside that loop. Its timeline origin is not extra count-in.
        recording_start_frame_ = transportUpdate.recordingStartFrame +
            (recording_plan_.looping() ? 0 : punch_start_frame_);
    }
}

std::optional<int> TrackRecordingWorkflow::takeReadyPendingCountIn(
    const jam2::EngineSnapshot& snapshot) noexcept
{
    if (pending_count_in_bars_ > 0 && jam2::gui::recording_grid_ready_for_count_in(
            snapshot.metronome_epoch_valid)) {
        const int bars = pending_count_in_bars_;
        pending_count_in_bars_ = 0;
        return bars;
    }
    return std::nullopt;
}

bool TrackRecordingWorkflow::configureRecording(TrackRecordingPlan plan, int level) noexcept
{
    if (input_take_active_ || plan.firstFrame < 0 ||
        (plan.looping() &&
         (plan.loopStart < 0 || plan.firstFrame < plan.loopStart || plan.firstFrame >= plan.loopEnd)) ||
        (plan.punching() && plan.looping() &&
         (plan.punchStart < plan.loopStart || plan.punchEnd > plan.loopEnd)))
        return false;
    recording_plan_ = plan;
    overdub_level_ppm_ = qBound(0, level, 16000000);
    return true;
}

void TrackRecordingWorkflow::alignRecordingOrigin(std::uint64_t& target) noexcept
{
    if (!recording_plan_.looping())
        return;
    const auto snap = snapshot_provider_ ? snapshot_provider_() : jam2::EngineSnapshot{};
    if (!snap.prepared_source_playing && !global_transport_playing_) {
        recording_plan_.firstFrame = recording_plan_.loopStart;
        return;
    }
    const auto advance = target > snap.engine_frame ? target - snap.engine_frame : 0;
    const auto source = snap.prepared_source_playing              ? snap.prepared_source_frame + advance
                        : manual_seek_valid_ && target >= manual_seek_engine_ ? manual_seek_source_ + target - manual_seek_engine_
                        : target >= global_transport_start_frame_ ? target - global_transport_start_frame_ : 0;
    const auto first = static_cast<std::uint64_t>(recording_plan_.loopStart);
    const auto period = static_cast<std::uint64_t>(recording_plan_.loopEnd - recording_plan_.loopStart);
    if (source < first) {
        target += first - source;
        recording_plan_.firstFrame = recording_plan_.loopStart;
    } else
        recording_plan_.firstFrame =
            recording_plan_.loopStart + static_cast<qint64>((source - first) % period);
}

bool TrackRecordingWorkflow::armTrackTake(
    const QString& id,
    const QString& output,
    bool includePrepared,
    bool includeMetronome) noexcept
{
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::ArmTrackTake;
    command.recording_overdub = recording_plan_.mode == TrackRecordMode::Overdub && recording_plan_.looping();
    command.recording_loop_frames =
        recording_plan_.looping() ? recording_plan_.loopEnd - recording_plan_.loopStart : 0;
    command.recording_gate_start =
        recording_plan_.punching() && recording_plan_.looping()
            ? (recording_plan_.punchStart - recording_plan_.firstFrame + command.recording_loop_frames) %
                  command.recording_loop_frames
            : 0;
    command.recording_gate_end =
        recording_plan_.punching()
            ? command.recording_gate_start + recording_plan_.punchEnd - recording_plan_.punchStart
            : command.recording_loop_frames;
    command.recording_overdub_level_ppm = overdub_level_ppm_;
    if (!jam2::engine_command_set_id(command, id.toStdString()) ||
        !jam2::engine_command_set_text(command, output.toStdString())) {
        return false;
    }
    command.value = capture_mode_ == CaptureMode::CurrentJam
        ? static_cast<std::int32_t>(jam2::audio::TrackTakeSource::CurrentJam)
        : static_cast<std::int32_t>(jam2::audio::TrackTakeSource::Input);
    if (includePrepared && recording_plan_.mode != TrackRecordMode::Overdub)
        command.value |= jam2::audio::kTrackTakeIncludePrepared;
    if (includeMetronome) command.value |= jam2::audio::kTrackTakeIncludeMetronome;
    return submitTakeCommand(command);
}

bool TrackRecordingWorkflow::startTrackTake(
    std::uint64_t targetFrame,
    std::uint64_t durationFrames) noexcept
{
    if (!recording_plan_.looping() && punch_end_frame_ > punch_start_frame_) {
        if (targetFrame > (std::numeric_limits<std::uint64_t>::max)() - punch_end_frame_) return false;
        targetFrame += punch_start_frame_;
        durationFrames = punch_end_frame_ - punch_start_frame_;
    }
    if (durationFrames > 0 &&
        targetFrame > (std::numeric_limits<std::uint64_t>::max)() - durationFrames) {
        return false;
    }
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::StartTrackTake;
    command.frame = targetFrame;
    if (!submitTakeCommand(command)) {
        return false;
    }
    if (durationFrames == 0) {
        return true;
    }
    command.type = jam2::EngineCommandType::StopTrackTake;
    command.frame = targetFrame + durationFrames;
    return submitTakeCommand(command);
}

void TrackRecordingWorkflow::cancelTrackTake() noexcept
{
    jam2::EngineCommand cancel;
    cancel.type = jam2::EngineCommandType::CancelTrackTake;
    (void)submit(cancel);
}

bool TrackRecordingWorkflow::startTrackTakeAtSchedule(
    std::uint64_t countdownStart,
    std::uint64_t target,
    std::uint64_t targetMusicalFrame,
    std::uint64_t durationFrames,
    bool transportLocalOnly,
    QString& error) noexcept
{
    const auto snapshot = snapshot_provider_ ? snapshot_provider_() : jam2::EngineSnapshot{};
    const bool continuing = snapshot.prepared_source_playing || global_transport_playing_;
    if (!beginRecordingMetronome(countdownStart, target)) {
        error = QStringLiteral("engine queue unavailable while applying recording metronome settings");
        return false;
    }
    if (!continuing) {
        jam2::EngineCommand seek;
        seek.type = jam2::EngineCommandType::PreparedSeek;
        seek.frame = target;
        seek.frame_end = recording_plan_.looping() ? recording_plan_.firstFrame : 0;
        if (!submitTakeCommand(seek)) {
            error = QStringLiteral("engine queue unavailable while scheduling recording playback");
            return false;
        }
        jam2::EngineCommand play;
        play.type = jam2::EngineCommandType::PreparedPlay;
        play.frame = target;
        if (!submitTakeCommand(play)) {
            error = QStringLiteral("engine queue unavailable while starting recording playback");
            return false;
        }
    }
    if (!startTrackTake(target, durationFrames)) {
        error = QStringLiteral("engine command queue unavailable while scheduling the recording take or its bar limit");
        return false;
    }
    if (!continuing) {
        jam2::EngineCommand transport;
        transport.type = jam2::EngineCommandType::ScheduleTransport;
        transport.transport_local_only = transportLocalOnly;
        transport.transport_action = jam2::EngineTransportAction::RecordStart;
        transport.transport_source_frame = recording_plan_.looping() ? recording_plan_.firstFrame : 0;
        transport.transport_target_frame = target;
        transport.transport_musical_frame = targetMusicalFrame;
        transport.transport_countdown_start_frame = countdownStart;
        if (!submitTakeCommand(transport)) {
            error =
                QStringLiteral("engine command queue unavailable while publishing the recording schedule");
            return false;
        }
        recording_attach_ = {true, target, transport.transport_source_frame};
    }
    recording_countdown_start_frame_ = countdownStart;
    recording_start_frame_ = target + (recording_plan_.looping() ? 0 : punch_start_frame_);
    return true;
}

bool TrackRecordingWorkflow::startInputTake(
    const QString& outputPath,
    bool transientOutput,
    int expectedSampleRate,
    std::uint64_t targetFrame,
    std::uint64_t durationFrames,
    std::optional<int> countInBars,
    const PlaybackGrid::Position& position,
    int beatsPerBar,
    bool includePrepared,
    bool includeMetronome,
    bool transportLocalOnly,
    QString& error)
{
    if (input_take_active_) {
        error = QStringLiteral("an input take is already active");
        return false;
    }
    if (outputPath.trimmed().isEmpty()) {
        error = QStringLiteral("track take output WAV is required");
        return false;
    }
    if (!countInBars && durationFrames > 0 &&
        targetFrame > (std::numeric_limits<std::uint64_t>::max)() - durationFrames) {
        error = QStringLiteral("recording duration exceeds the engine clock range");
        return false;
    }
    std::uint64_t countdownStartFrame = targetFrame;
    std::uint64_t scheduledTargetFrame = targetFrame;
    std::uint64_t targetMusicalFrame = targetFrame;
    if (countInBars && !quantizedRecordingSchedule(
            *countInBars,
            position,
            beatsPerBar,
            countdownStartFrame,
            scheduledTargetFrame,
            targetMusicalFrame,
            error)) {
        return false;
    }
    if (durationFrames > 0 && scheduledTargetFrame >
        (std::numeric_limits<std::uint64_t>::max)() - durationFrames) {
        error = QStringLiteral("recording duration exceeds the engine clock range");
        return false;
    }
    const jam2::EngineSnapshot engine = snapshot_provider_
        ? snapshot_provider_() : jam2::EngineSnapshot{};
    if (!jam2::gui::sample_rate_matches_engine(
            expectedSampleRate, engine.sample_rate)) {
        error = QStringLiteral(
            "recording target is %1 Hz but the active engine is %2 Hz")
            .arg(expectedSampleRate)
            .arg(engine.sample_rate, 0, 'f', 0);
        return false;
    }
    if (countInBars)
        alignRecordingOrigin(scheduledTargetFrame);
    else
        alignRecordingOrigin(targetFrame);
    const QString takeId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    clearTakeCommandCookies();
    if (!armTrackTake(
            takeId,
            QDir::toNativeSeparators(outputPath),
            includePrepared,
            includeMetronome)) {
        clearTakeCommandCookies();
        error = QStringLiteral("track take id/output is too long or the engine command queue is unavailable");
        return false;
    }
    pending_transient_capture_path_ = transientOutput ? outputPath : QString{};
    const bool started = countInBars
        ? startTrackTakeAtSchedule(
            countdownStartFrame,
            scheduledTargetFrame,
            targetMusicalFrame,
            durationFrames,
            transportLocalOnly,
            error)
        : (beginRecordingMetronome(targetFrame, targetFrame) && startTrackTake(targetFrame, durationFrames));
    if (!started) {
        cancelTrackTake();
        clearTakeCommandCookies();
        if (error.isEmpty()) {
            error = QStringLiteral("engine command queue unavailable while starting the recording take");
        }
        return false;
    }
    active_take_id_ = takeId;
    active_take_sample_rate_ = expectedSampleRate;
    last_capture_sample_rate_ = expectedSampleRate;
    input_take_active_ = true;
    last_capture_path_ = outputPath;
    if (!countInBars) {
        recording_start_frame_ = targetFrame + (recording_plan_.looping() ? 0 : punch_start_frame_);
    }
    return true;
}

bool TrackRecordingWorkflow::startInputTakeAtSchedule(
    const QString& outputPath,
    bool transientOutput,
    int expectedSampleRate,
    std::uint64_t countdownStartFrame,
    std::uint64_t targetFrame,
    std::uint64_t targetMusicalFrame,
    std::uint64_t durationFrames,
    bool includePrepared,
    bool includeMetronome,
    QString& error)
{
    if (input_take_active_) {
        error = QStringLiteral("an input take is already active");
        return false;
    }
    if (outputPath.trimmed().isEmpty()) {
        error = QStringLiteral("track take output WAV is required");
        return false;
    }
    const jam2::EngineSnapshot engine = snapshot_provider_
        ? snapshot_provider_() : jam2::EngineSnapshot{};
    if (!jam2::gui::sample_rate_matches_engine(
            expectedSampleRate, engine.sample_rate)) {
        error = QStringLiteral(
            "recording target is %1 Hz but the active engine is %2 Hz")
            .arg(expectedSampleRate)
            .arg(engine.sample_rate, 0, 'f', 0);
        return false;
    }
    if (targetFrame == 0 || countdownStartFrame > targetFrame) {
        error = QStringLiteral("shared recording schedule is invalid");
        return false;
    }
    if (durationFrames > 0 &&
        targetFrame > (std::numeric_limits<std::uint64_t>::max)() - durationFrames) {
        error = QStringLiteral("shared recording duration exceeds the engine clock range");
        return false;
    }
    alignRecordingOrigin(targetFrame);
    const QString takeId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    clearTakeCommandCookies();
    if (!armTrackTake(
            takeId,
            QDir::toNativeSeparators(outputPath),
            includePrepared,
            includeMetronome)) {
        clearTakeCommandCookies();
        error = QStringLiteral(
            "track take id/output is too long or the engine command queue is unavailable");
        return false;
    }
    pending_transient_capture_path_ = transientOutput ? outputPath : QString{};
    if (!startTrackTakeAtSchedule(
            countdownStartFrame,
            targetFrame,
            targetMusicalFrame,
            durationFrames,
            true,
            error)) {
        cancelTrackTake();
        clearTakeCommandCookies();
        return false;
    }
    active_take_id_ = takeId;
    active_take_sample_rate_ = expectedSampleRate;
    last_capture_sample_rate_ = expectedSampleRate;
    input_take_active_ = true;
    last_capture_path_ = outputPath;
    recording_countdown_start_frame_ = countdownStartFrame;
    recording_start_frame_ = targetFrame + (recording_plan_.looping() ? 0 : punch_start_frame_);
    return true;
}

QString TrackRecordingWorkflow::latencyLogFields() const
{
    const jam2::EngineSnapshot snapshot = snapshot_provider_
        ? snapshot_provider_() : jam2::EngineSnapshot{};
    return QStringLiteral(
        "input_latency_frames=%1 output_latency_frames=%2 source_latency_frames=%3 "
        "calibration_adjustment_frames=%4 manual_latency_adjustment_frames=%5 latency_compensation_frames=%6")
        .arg(snapshot.input_latency_frames)
        .arg(snapshot.output_latency_frames)
        .arg(snapshot.recording_source_latency_frames)
        .arg(snapshot.recording_calibration_adjustment_frames)
        .arg(snapshot.recording_latency_adjustment_frames)
        .arg(snapshot.recording_latency_compensation_frames);
}

bool TrackRecordingWorkflow::scheduleRecordingTransport(
    std::uint64_t countdownStartFrame,
    std::uint64_t targetFrame,
    std::uint64_t targetMusicalFrame,
    std::uint64_t sourceFrame,
    bool localOnly) noexcept
{
    if (targetFrame == 0 || countdownStartFrame > targetFrame ||
        sourceFrame > 300ULL * static_cast<std::uint64_t>(qMax(1, prepared_sample_rate_))) return false;
    const auto snapshot = snapshot_provider_ ? snapshot_provider_() : jam2::EngineSnapshot{};
    if (snapshot.prepared_source_playing || global_transport_playing_)
        return true;
    jam2::EngineCommand seek;
    seek.type = jam2::EngineCommandType::PreparedSeek;
    seek.frame = targetFrame;
    seek.frame_end = sourceFrame;
    if (!submit(seek)) return false;
    jam2::EngineCommand play;
    play.type = jam2::EngineCommandType::PreparedPlay;
    play.frame = targetFrame;
    if (!submit(play)) return false;
    jam2::EngineCommand transport;
    transport.type = jam2::EngineCommandType::ScheduleTransport;
    transport.transport_local_only = localOnly;
    transport.transport_action = jam2::EngineTransportAction::RecordStart;
    transport.transport_source_frame = sourceFrame;
    transport.transport_target_frame = targetFrame;
    transport.transport_musical_frame = targetMusicalFrame;
    transport.transport_countdown_start_frame = countdownStartFrame;
    if (!submit(transport)) return false;
    recording_attach_ = {true, targetFrame, sourceFrame};
    return true;
}

bool TrackRecordingWorkflow::stopInputTake(std::uint64_t targetFrame) noexcept
{
    if (!input_take_active_ || active_take_id_.isEmpty()) {
        return false;
    }
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::StopTrackTake;
    command.frame = targetFrame;
    return submitTakeCommand(command);
}

TrackRecordingWorkflow::TrackTakeCompletion TrackRecordingWorkflow::consumeTrackTakeEvent(
    const jam2::EngineEvent& event)
{
    TrackTakeCompletion completion;
    if (event.type == jam2::EngineEventType::CommandRejected &&
        input_take_active_ && !active_take_id_.isEmpty() &&
        ownsTakeCommandCookie(event.cookie)) {
        completion.handled = true;
        completion.takeId = active_take_id_;
        completion.wavPath = pending_transient_capture_path_;
        completion.sampleRate = active_take_sample_rate_;
        const std::string_view text = jam2::engine_event_text(event);
        completion.error = QString::fromUtf8(
            text.data(), static_cast<qsizetype>(text.size()));
        if (completion.error.isEmpty()) {
            completion.error = QStringLiteral("engine rejected a track-take command");
        }
        pending_transient_capture_path_.clear();
        cancelTrackTake();
        clearActiveTakeState();
        return completion;
    }
    if (event.type != jam2::EngineEventType::TrackTakeCompleted ||
        !input_take_active_ || active_take_id_.isEmpty()) {
        return completion;
    }
    const std::string_view eventId = jam2::engine_event_id(event);
    if (eventId.empty() || eventId != active_take_id_.toStdString()) {
        return completion;
    }
    completion.handled = true;
    completion.ok = event.ok;
    completion.takeId = active_take_id_;
    completion.wavPath = pending_transient_capture_path_;
    pending_transient_capture_path_.clear();
    completion.frames = event.value;
    completion.sampleRate = event.sample_rate > 0
        ? event.sample_rate
        : active_take_sample_rate_;
    if (completion.sampleRate > 0) {
        last_capture_sample_rate_ = completion.sampleRate;
    }
    const std::string_view text = jam2::engine_event_text(event);
    completion.error = QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size()));
    clearActiveTakeState();
    if (event.ok && !completion.wavPath.isEmpty()) {
        last_capture_path_ = QDir::fromNativeSeparators(completion.wavPath);
    }
    return completion;
}

void TrackRecordingWorkflow::waitForCountIn(
    int bars,
    bool stopMetronomeAtStart) noexcept
{
    pending_count_in_bars_ = qMax(0, bars);
    stop_metronome_at_recording_start_ = stopMetronomeAtStart;
}

void TrackRecordingWorkflow::clearRecordingSchedule() noexcept
{
    recording_attach_ = {};
    recording_countdown_start_frame_ = 0;
    recording_start_frame_ = 0;
    pending_count_in_bars_ = 0;
    stop_metronome_at_recording_start_ = false;
}

TrackRecordingWorkflow::CountdownPresentation TrackRecordingWorkflow::countdown(
    const PlaybackGrid::Position& position) noexcept
{
    CountdownPresentation presentation;
    if (recording_start_frame_ == 0 || !input_take_active_) {
        return presentation;
    }
    if (position.rawCurrentFrame < recording_countdown_start_frame_) {
        presentation.phase = CountdownPhase::WaitingForBeat;
        return presentation;
    }
    if (position.rawCurrentFrame < recording_start_frame_) {
        const std::uint64_t beatFrames = position.secondsPerBeat > 0.0 && position.sampleRate > 0
            ? static_cast<std::uint64_t>(std::llround(position.secondsPerBeat * position.sampleRate))
            : static_cast<std::uint64_t>(qMax(1, position.sampleRate)) / 2ULL;
        presentation.phase = CountdownPhase::Counting;
        presentation.remainingBeats = remainingCountInBeats(
            position.rawCurrentFrame, recording_start_frame_, std::max<std::uint64_t>(1ULL, beatFrames));
        return presentation;
    }
    presentation.phase = CountdownPhase::Recording;
    presentation.stopMetronome = stop_metronome_at_recording_start_;
    stop_metronome_at_recording_start_ = false;
    return presentation;
}

void TrackRecordingWorkflow::beginLoopbackCapture(
    const QString& outputPath,
    bool transientOutput,
    int sampleRate)
{
    last_capture_path_ = outputPath;
    last_capture_sample_rate_ = sampleRate;
    pending_transient_capture_path_ = transientOutput ? outputPath : QString{};
}

QString TrackRecordingWorkflow::finishLoopbackCapture(const QString& outputPath)
{
    (void)endRecordingMetronome();
    last_capture_path_ = outputPath;
    return abandonPendingCapture();
}

QString TrackRecordingWorkflow::failLoopbackCapture()
{
    (void)endRecordingMetronome();
    last_capture_path_.clear();
    last_capture_sample_rate_ = 0;
    return abandonPendingCapture();
}

QString TrackRecordingWorkflow::abandonPendingCapture()
{
    const QString path = pending_transient_capture_path_;
    pending_transient_capture_path_.clear();
    return path;
}

void TrackRecordingWorkflow::armLane(
    int bankIndex,
    int laneIndex,
    CaptureMode mode,
    bool includePrepared,
    bool includeMetronome) noexcept
{
    armed_bank_ = bankIndex;
    armed_lane_ = laneIndex;
    capture_mode_ = mode;
    include_prepared_in_take_ = includePrepared;
    include_metronome_in_take_ = includeMetronome;
}

void TrackRecordingWorkflow::disarmLane() noexcept
{
    armed_bank_ = -1;
    armed_lane_ = -1;
    capture_mode_ = CaptureMode::Input;
    include_prepared_in_take_ = false;
    include_metronome_in_take_ = false;
}

void TrackRecordingWorkflow::rememberLaneConfiguration(const QString& bankId,const QString& laneId) {
    if(laneArmed())previousLaneConfiguration_=PreviousLaneConfiguration{bankId,laneId,capture_mode_,include_prepared_in_take_,include_metronome_in_take_};
}
bool TrackRecordingWorkflow::rearmPreviousLane(const QString& bankId,const QString& laneId,int bank,int lane) {
    if(input_take_active_||!previousLaneConfiguration_||bank<0||lane<0||previousLaneConfiguration_->bankId!=bankId||previousLaneConfiguration_->laneId!=laneId)return false;
    const auto& config=*previousLaneConfiguration_;armLane(bank,lane,config.mode,config.includePrepared,config.includeMetronome);return true;
}

bool TrackRecordingWorkflow::laneArmed() const noexcept
{
    return armed_bank_ >= 0 && armed_lane_ >= 0;
}

bool TrackRecordingWorkflow::laneArmedAt(int bankIndex, int laneIndex) const noexcept
{
    return armed_bank_ == bankIndex && armed_lane_ == laneIndex;
}

bool TrackRecordingWorkflow::startJamRecording(const QString& folder)
{
    if (jam_recording_active_ || jam_recording_start_cookie_ != 0 ||
        jam_recording_stop_cookie_ != 0 || folder.trimmed().isEmpty()) {
        return false;
    }
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::StartJamRecording;
    std::uint64_t cookie = 0;
    if (!jam2::engine_command_set_text(command, folder.toStdString()) ||
        !submit(command, &cookie)) {
        return false;
    }
    jam_recording_folder_ = folder;
    jam_recording_active_ = true;
    jam_recording_start_cookie_ = cookie;
    return true;
}

bool TrackRecordingWorkflow::stopJamRecording() noexcept
{
    if (!jam_recording_active_ || jam_recording_start_cookie_ != 0 ||
        jam_recording_stop_cookie_ != 0) {
        return false;
    }
    jam2::EngineCommand command;
    command.type = jam2::EngineCommandType::StopJamRecording;
    std::uint64_t cookie = 0;
    if (!submit(command, &cookie)) {
        return false;
    }
    jam_recording_active_ = false;
    jam_recording_stop_cookie_ = cookie;
    return true;
}

bool TrackRecordingWorkflow::consumeJamRecordingEvent(const jam2::EngineEvent& event) noexcept
{
    if (event.type == jam2::EngineEventType::JamRecordingStarted) {
        jam_recording_active_ = true;
        jam_recording_confirmed_active_ = true;
        if (event.cookie == jam_recording_start_cookie_) {
            jam_recording_start_cookie_ = 0;
        }
        return true;
    }
    if (event.type == jam2::EngineEventType::JamRecordingStopped) {
        jam_recording_active_ = false;
        jam_recording_confirmed_active_ = false;
        if (event.cookie == jam_recording_stop_cookie_) {
            jam_recording_stop_cookie_ = 0;
        }
        return true;
    }
    if (event.type == jam2::EngineEventType::CommandRejected &&
        event.cookie != 0) {
        if (event.cookie == jam_recording_start_cookie_) {
            jam_recording_start_cookie_ = 0;
            jam_recording_active_ = jam_recording_confirmed_active_;
            if (!jam_recording_confirmed_active_) {
                jam_recording_folder_.clear();
            }
            return true;
        }
        if (event.cookie == jam_recording_stop_cookie_) {
            jam_recording_stop_cookie_ = 0;
            jam_recording_active_ = jam_recording_confirmed_active_;
            return true;
        }
    }
    return false;
}

void TrackRecordingWorkflow::clearJamRecordingState() noexcept
{
    jam_recording_active_ = false;
    jam_recording_confirmed_active_ = false;
    jam_recording_start_cookie_ = 0;
    jam_recording_stop_cookie_ = 0;
}

void TrackRecordingWorkflow::clearProjectCapture() noexcept
{
    (void)endRecordingMetronome();
    previousLaneConfiguration_.reset();
    manual_seek_valid_ = false;
    punch_start_frame_ = punch_end_frame_ = 0;
    last_capture_path_.clear();
    last_capture_sample_rate_ = 0;
    pending_transient_capture_path_.clear();
    cancelPreparedAttach();
    disarmLane();
}

void TrackRecordingWorkflow::clearSessionSchedule() noexcept
{
    (void)endRecordingMetronome();
    clearRecordingSchedule();
    clearJamRecordingState();
    cancelPreparedAttach();
    clearGlobalTransport();
    observed_transport_revision_ = 0;
    observed_transport_commit_count_ = 0;
}

void TrackRecordingWorkflow::clearGlobalTransport() noexcept
{
    resync_ = RecordingResync::Idle;
    recording_attach_ = {};
    global_transport_requested_playing_ = false;
    global_transport_playing_ = false;
    global_transport_start_frame_ = 0;
    pending_global_transport_countdown_start_frame_ = 0;
    pending_global_transport_start_frame_ = 0;
    pending_global_transport_stop_frame_ = 0;
}
