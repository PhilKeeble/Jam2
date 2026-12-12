#pragma once
#include "WebcamTypes.hpp"
#include <QImage>
#include <QObject>
#include <memory>

namespace jam2::video {
// GUI-thread device owner. A preview uses this same capture path without a network sender.
class Capture : public QObject {
    Q_OBJECT
public:
    explicit Capture(QObject* parent=nullptr);
    ~Capture() override;
    void configure(Settings settings);
    void refresh();
    const Settings& settings() const;
    struct Device { QByteArray id; QString name; };
    static QList<Device> devices();
signals:
    void frameReady(const QImage& image);
    void statusChanged(const QString& status);
    void devicesChanged();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    void open();
};
} // namespace jam2::video
