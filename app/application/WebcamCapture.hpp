#pragma once
#include "WebcamTypes.hpp"
#include <QVideoFrame>
#include <functional>
#include <QObject>
#include <memory>

namespace jam2::video {
class CaptureCadence {
public:
    bool accept(qint64 us) {
        // Track the phase, not the last arrival. A slightly early 30 Hz frame
        // must not cause a full 33 ms interval to be skipped.
        const auto tick=us*30;
        if (next_>=0 && tick+150000<next_) return false;
        next_=(next_<0 || tick-next_>500000 ? tick : next_)+1000000;
        return true;
    }
private:
    qint64 next_=-1;
};
// GUI-thread device owner. A preview uses this same capture path without a network sender.
class Capture : public QObject {
    Q_OBJECT
public:
    explicit Capture(QObject* parent=nullptr);
    ~Capture() override;
    void configure(Settings settings);
    void refresh();
    void setSender(std::function<void(const QVideoFrame&)> sender);
    quint64 frames() const;
    qint64 frameAgeMs() const;
    const Settings& settings() const;
    struct Device { QByteArray id; QString name; };
    static QList<Device> devices();
signals:
    void frameReady(const QVideoFrame& image);
    void statusChanged(const QString& status);
    void devicesChanged();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    void open();
};
} // namespace jam2::video
