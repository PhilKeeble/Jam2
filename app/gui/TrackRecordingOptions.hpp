#pragma once
#include <QString>
#include <QtGlobal>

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
struct TrackRecordingPlan
{
    TrackRecordMode mode = TrackRecordMode::NewTake;
    qint64 loopStart = 0, loopEnd = 0;
    qint64 firstFrame = 0;
    qint64 punchStart = -1, punchEnd = -1;
    int replaceTake = 0;
    bool looping() const
    {
        return loopEnd > loopStart;
    }
    bool punching() const
    {
        return punchStart >= 0 && punchEnd > punchStart;
    }
};
