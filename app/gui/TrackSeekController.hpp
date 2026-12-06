#pragma once
#include "TrackRecordingWorkflow.hpp"
#include <QJsonObject>

struct TrackSeekContext
{
    PlaybackGrid::Position clock;
    bool network = false, creator = false, shared = false, recording = false;
    int bank = 0, beatsPerBar = 4;
    qint64 preparedFrames = 0, timelineFrames = 0;
    bool playbackRunning = false;
    double listeningSpeed = 1.0;
};
struct TrackSeekPending
{
    QString id;
    qint64 sourceMs = -1;
    quint64 targetBeat = 0, targetFrame = 0;
    quint64 sourceFrame = 0;
};

class TrackSeekController
{
public:
    explicit TrackSeekController(TrackRecordingWorkflow& workflow) : workflow_(workflow) {}
    std::function<TrackSeekContext()> context;
    std::function<bool(const QJsonObject&)> send;
    std::function<void(const QString&)> log;
    bool request(qint64 musicalMs);
    bool receive(const QJsonObject& message);
    void update();
    void reset()
    {
        pending_ = {};
        lastId_.clear();
    }
    const TrackSeekPending& pending() const
    {
        return pending_;
    }
    static constexpr int minimumLeadMs()
    {
        return 250;
    }

private:
    TrackRecordingWorkflow& workflow_;
    TrackSeekPending pending_;
    QString lastId_;
    bool schedule(const QJsonObject&, const TrackSeekContext&);
    bool applySourcePosition(quint64 source, quint64 target, const TrackSeekContext&);
};
