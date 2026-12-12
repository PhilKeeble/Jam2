#pragma once
#include "WebcamCodec.hpp"
#include <QMap>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace jam2::video {
// One bounded latest-frame mailbox per authenticated peer; codecs live on this thread.
class Worker {
public:
    struct Output { QImage image; QString error; quint64 sequence=0; };
    struct Results { std::optional<Frame> encoded; QMap<quint64,Output> decoded; QString error; quint64 droppedCapture=0; };
    Worker();
    ~Worker();
    void configure(Settings settings);
    void capture(QImage image);
    void receive(quint64 peer,Frame frame);
    void retain(const QList<quint64>& peers);
    void refresh();
    Results take();
private:
    void run() noexcept;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopped_=false, force_=true;
    Settings settings_;
    quint64 revision_=0;
    QImage pending_;
    QMap<quint64,Frame> incoming_;
    QList<quint64> peers_;
    Results results_;
    std::thread thread_;
};
} // namespace jam2::video
