#include "WebcamWorker.hpp"
#include <map>
#include <utility>
#include <QElapsedTimer>
#if defined(_WIN32)
#include <Windows.h>
#endif

namespace jam2::video {
Worker::Worker() : thread_([this] { run(); }) {}
Worker::~Worker() {
    { std::lock_guard lock(mutex_); stopped_=true; }
    wake_.notify_one(); if (thread_.joinable()) thread_.join();
}
void Worker::configure(Settings settings) {
    std::lock_guard lock(mutex_);
    if (settings_==settings) return;
    settings_=std::move(settings); ++revision_; pending_={}; results_.encoded.reset(); force_=true; wake_.notify_one();
}
void Worker::capture(QImage image) {
    std::lock_guard lock(mutex_);
    if (!settings_.enabled) return;
    if (!pending_.isNull()) ++results_.droppedCapture;
    pending_=std::move(image); wake_.notify_one();
}
void Worker::receive(quint64 peer,Frame frame) {
    std::lock_guard lock(mutex_);
    if (!peers_.contains(peer)) return;
    auto& queue=incoming_[peer]; const auto dropped=queue.dropped();
    queue.push(std::move(frame)); results_.decodeQueueDrops+=queue.dropped()-dropped;
    if (queue.takeRefresh()) results_.decoded[peer].error=QStringLiteral("Video decode queue needs a fresh keyframe");
    wake_.notify_one();
}
void Worker::retain(const QList<quint64>& peers) {
    std::lock_guard lock(mutex_); peers_=peers;
    for (auto it=incoming_.begin();it!=incoming_.end();) it=peers.contains(it.key()) ? std::next(it) : incoming_.erase(it);
    for (auto it=results_.decoded.begin();it!=results_.decoded.end();) it=peers.contains(it.key()) ? std::next(it) : results_.decoded.erase(it);
    wake_.notify_one();
}
void Worker::refresh() { std::lock_guard lock(mutex_); force_=true; wake_.notify_one(); }
Worker::Results Worker::take() {
    std::lock_guard lock(mutex_); auto result=std::move(results_); results_={}; wake_.notify_one(); return result;
}
void Worker::run() noexcept {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
#endif
    try {
        Encoder encoder;
        struct PeerDecoder { Decoder codec; quint64 sequence=0; bool ready=false; };
        std::map<quint64,std::unique_ptr<PeerDecoder>> decoders;
        for (;;) {
            QImage captured; Settings settings; QMap<quint64,Frame> incoming; QList<quint64> peers;
            quint64 revision; bool force;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock,[&] { return stopped_ || (!pending_.isNull() && !results_.encoded) ||
                    std::any_of(incoming_.cbegin(),incoming_.cend(),[](const FrameQueue& queue) { return !queue.empty(); }) ||
                    decoders.size()!=static_cast<std::size_t>(peers_.size()); });
                if (stopped_) break;
                // Apply backpressure before encoding, where replacing a raw
                // picture cannot break another picture's H.264 references.
                if (!results_.encoded) { captured=std::move(pending_); pending_={}; }
                for (auto it=incoming_.begin();it!=incoming_.end();++it)
                    if (auto frame=it.value().take()) incoming[it.key()]=std::move(*frame);
                settings=settings_; revision=revision_; force=force_; if (!captured.isNull()) force_=false; peers=peers_;
            }
            std::erase_if(decoders,[&](const auto& entry) { return !peers.contains(entry.first); });
            for (auto peer : peers) if (!decoders.contains(peer)) decoders[peer]=std::make_unique<PeerDecoder>();
            QString error;
            QElapsedTimer timing; timing.start();
            auto encoded=settings.enabled && !captured.isNull() ? encoder.encode(captured,settings.quality,force,error) : std::optional<Frame>{};
            const auto encodeUs=static_cast<quint64>(timing.nsecsElapsed()/1000);
            quint64 decodedFrames=0,decodeMaxUs=0;
            QMap<quint64,Output> decoded;
            for (auto it=incoming.begin();it!=incoming.end();++it) {
                auto& decoder=*decoders[it.key()]; auto& frame=it.value();
                if (frame.keyframe) decoder.ready=true;
                if (decoder.sequence && frame.sequence!=decoder.sequence+1 && !frame.keyframe) decoder.ready=false;
                decoder.sequence=frame.sequence;
                if (!decoder.ready) { decoded[it.key()]={{},QStringLiteral("Waiting for a fresh video keyframe"),frame.sequence}; continue; }
                timing.restart(); QString failure; auto image=decoder.codec.decode(frame,failure);
                decodeMaxUs=std::max(decodeMaxUs,static_cast<quint64>(timing.nsecsElapsed()/1000));
                if (!image.isNull()) ++decodedFrames;
                if (!failure.isEmpty()) decoder.ready=false;
                const quint64 count=image.isNull() ? 0 : 1;
                decoded[it.key()]={std::move(image),failure,frame.sequence,count};
            }
            {
                std::lock_guard lock(mutex_);
                if (revision==revision_ && settings_.enabled && encoded) {
                    results_.encoded=std::move(encoded); ++results_.encodedFrames;
                    results_.encodeMaxUs=std::max(results_.encodeMaxUs,encodeUs);
                    results_.encoderStats=encoder.stats();
                }
                results_.decodedFrames+=decodedFrames;
                results_.decodeMaxUs=std::max(results_.decodeMaxUs,decodeMaxUs);
                if (!error.isEmpty()) results_.error=error;
                for (auto it=decoded.begin();it!=decoded.end();++it) if (peers_.contains(it.key())) {
                    it->decodedFrames+=results_.decoded[it.key()].decodedFrames;
                    results_.decoded[it.key()]=std::move(it.value());
                }
            }
        }
    } catch (const std::exception& e) { std::lock_guard lock(mutex_); results_.error=QString::fromUtf8(e.what()); }
    catch (...) { std::lock_guard lock(mutex_); results_.error=QStringLiteral("Webcam worker failed"); }
}
} // namespace jam2::video
