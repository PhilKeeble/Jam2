#pragma once
#include "WebcamCodec.hpp"
#include "WebcamFrameQueue.hpp"
#include <QMap>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace jam2::video {
// Raw capture and decoded display pictures use latest-frame mailboxes. Encoded
// reference pictures use bounded ordered queues; codecs live on this thread.
class Worker {
public:
    struct Output { QImage image; QString error; quint64 sequence=0, decodedFrames=0; };
    struct Results {
        std::optional<Frame> encoded; QMap<quint64,Output> decoded; QString error;
        quint64 droppedCapture=0, encodedFrames=0, decodedFrames=0, decodeQueueDrops=0;
        quint64 encodeMaxUs=0, decodeMaxUs=0;
        Encoder::Stats encoderStats;
    };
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
    QMap<quint64,FrameQueue> incoming_;
    QList<quint64> peers_;
    Results results_;
    std::thread thread_;
};
} // namespace jam2::video
