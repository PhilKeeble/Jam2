#pragma once
#include <QString>
#include <QtGlobal>
#include <optional>

enum class TrackRecordMode
{
    NewTake,
    ReplaceTake,
    Overdub
};
enum class TrackInputKind
{
    MyInputs,
    Input,
    JamMix,
    Desktop
};
struct TrackRecordingInput
{
    TrackInputKind kind = TrackInputKind::MyInputs;
    int slot = -1;
    bool operator==(const TrackRecordingInput&) const = default;
};
struct TrackInputChoice
{
    QString label;
    TrackRecordingInput input;
    bool operator==(const TrackInputChoice&) const = default;
};
struct TrackRecordingMetronome
{
    bool countIn = false;
    bool recording = false;
};
struct TrackRecordingPlan
{
    TrackRecordMode mode = TrackRecordMode::NewTake;
    qint64 loopStart = 0, loopEnd = 0;
    qint64 firstFrame = 0;
    qint64 punchStart = -1, punchEnd = -1;
    int replaceTake = 0;
    std::optional<TrackRecordingMetronome> metronome;
    bool looping() const
    {
        return loopEnd > loopStart;
    }
    qint64 timelineFrame(qint64 elapsedFrames) const
    {
        const auto elapsed = qMax<qint64>(0, elapsedFrames);
        if (looping() && firstFrame >= loopStart && firstFrame < loopEnd)
        {
            const auto period = loopEnd - loopStart;
            return loopStart + (firstFrame - loopStart + elapsed % period) % period;
        }
        return firstFrame + elapsed;
    }
    bool punching() const
    {
        return punchStart >= 0 && punchEnd > punchStart;
    }
};
