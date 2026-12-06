#pragma once
#include <QJsonObject>
#include <QString>
#include <functional>

struct TrackLoopRange {
    qint64 startMs = -1, endMs = -1;
    bool valid() const noexcept {
        return startMs >= -1 && startMs < 300000 && endMs >= -1 && endMs <= 300000 &&
            (endMs == -1 || endMs > qMax<qint64>(0, startMs));
    }
    bool operator==(const TrackLoopRange&) const = default;
};

class TrackLoopController {
public:
    struct Context {
        bool network = false, shared = false, creator = false, recording = false;
        int bank = 0;
        TrackLoopRange range;
    };
    std::function<Context()> context;
    std::function<void(TrackLoopRange)> apply;
    std::function<bool(const QJsonObject&, const QString&)> send;
    bool request(TrackLoopRange range);
    bool receive(const QJsonObject& message);
    bool sendCurrent(const QString& peer = {});
    void update();
    void reset() { revision_ = 0; knownBank_ = -1; }
private:
    quint64 revision_ = 0;
    // Retain the latest authoritative markers across asynchronous song/asset loads.
    int knownBank_ = -1;
    TrackLoopRange knownRange_;
    QJsonObject message(const Context& state) const;
};
