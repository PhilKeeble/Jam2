#pragma once
#include "WebcamCodec.hpp"
#include "WebcamQualityPolicy.hpp"
#include "WebcamFrameQueue.hpp"
#include <QMap>
#include <array>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace jam2::video {
class Worker final : public VideoEndpoint {
public:
    static constexpr unsigned kDecodeThreads=3;
    struct Output {
        QVideoFrame image;
        QString error;
        quint64 sequence=0, decodedFrames=0;
        // Maxima cover every completed picture since take(), even if the UI
        // only presents the newest one. All timestamps use the local clock.
        quint64 receiveGapMaxUs=0, decodeGapMaxUs=0, queueMaxUs=0;
        quint64 keyframes=0, gapsOver50Ms=0, keyGapsOver50Ms=0;
        bool hardware=false;
        QString fallback;
    };
    struct Results {
        QMap<quint64,Output> decoded;
        QString error;
        quint64 droppedCapture=0, slowEncodes=0, encodedFrames=0, decodedFrames=0, decodeQueueDrops=0;
        quint64 encodeMaxUs=0, decodeMaxUs=0, encodeUs=0, decodeUs=0, conversionUs=0, maxBytes=0;
        Encoder::Stats encoderStats;
    };
    explicit Worker(Acceleration preference=Acceleration::Automatic);
    ~Worker() override;
    void configure(Settings settings);
    void capture(QVideoFrame image);
    void attach(std::function<void()> wake) override;
    bool deliver(quint64 peer,Frame frame) override;
    void retire(quint64 peer) override;
    DeliveryReport deliveryReport(quint64 peer) override;
    void refresh() override;
    bool pending() const override { return ready_.load(); }
    std::optional<Frame> takeEncoded(std::set<quint64>& refreshPeers) override;
    Results take();
private:
    struct Stream {
        unsigned lane;
        quint64 generation;
        FrameQueue queue;
        quint64 startUs=0, firstSequence=0;
        DeliveryReport window, latest;
        int badWindows=0;
        void received(const Frame& frame);
    };
    void encodeLoop() noexcept;
    void decodeLoop(unsigned lane) noexcept;
    void report(const char* error);
    void notifyTransport();
    const Acceleration preference_;
    std::mutex mutex_;
    std::condition_variable encodeWake_;
    std::array<std::condition_variable,kDecodeThreads> decodeWake_;
    bool stopped_=false, force_=true;
    std::set<quint64> refreshPeers_;
    std::atomic<bool> ready_{false};
    std::function<void()> wakeTransport_;
    Settings settings_;
    quint64 revision_=0,generation_=0;
    QVideoFrame pending_;
    std::optional<Frame> encoded_;
    std::map<quint64,Stream> streams_;
    ReductionTarget target_;
    Results results_;
    std::thread encoder_;
    std::array<std::thread,kDecodeThreads> decoders_;
    void shutdown();
};
} // namespace jam2::video
