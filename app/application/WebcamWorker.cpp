#include "WebcamWorker.hpp"
#include <map>
#include <utility>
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
    const auto old=incoming_.constFind(peer);
    // Preserve a pending IDR over its dependent frames when decoding is busy.
    if (old!=incoming_.cend() && old->keyframe && !frame.keyframe) return;
    incoming_[peer]=std::move(frame); wake_.notify_one();
}
void Worker::retain(const QList<quint64>& peers) {
    std::lock_guard lock(mutex_); peers_=peers;
    for (auto it=incoming_.begin();it!=incoming_.end();) it=peers.contains(it.key()) ? std::next(it) : incoming_.erase(it);
    for (auto it=results_.decoded.begin();it!=results_.decoded.end();) it=peers.contains(it.key()) ? std::next(it) : results_.decoded.erase(it);
    wake_.notify_one();
}
void Worker::refresh() { std::lock_guard lock(mutex_); force_=true; wake_.notify_one(); }
Worker::Results Worker::take() { std::lock_guard lock(mutex_); auto result=std::move(results_); results_={}; return result; }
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
                wake_.wait(lock,[&] { return stopped_ || !pending_.isNull() || !incoming_.isEmpty() || decoders.size()!=static_cast<std::size_t>(peers_.size()); });
                if (stopped_) break;
                captured=std::move(pending_); pending_={}; incoming=std::move(incoming_); incoming_.clear();
                settings=settings_; revision=revision_; force=force_; if (!captured.isNull()) force_=false; peers=peers_;
            }
            std::erase_if(decoders,[&](const auto& entry) { return !peers.contains(entry.first); });
            for (auto peer : peers) if (!decoders.contains(peer)) decoders[peer]=std::make_unique<PeerDecoder>();
            QString error;
            auto encoded=settings.enabled && !captured.isNull() ? encoder.encode(captured,settings.quality,force,error) : std::optional<Frame>{};
            QMap<quint64,Output> decoded;
            for (auto it=incoming.begin();it!=incoming.end();++it) {
                auto& decoder=*decoders[it.key()]; auto& frame=it.value();
                if (frame.keyframe) decoder.ready=true;
                if (decoder.sequence && frame.sequence!=decoder.sequence+1 && !frame.keyframe) decoder.ready=false;
                decoder.sequence=frame.sequence;
                if (!decoder.ready) { decoded[it.key()]={{},QStringLiteral("Waiting for a fresh video keyframe"),frame.sequence}; continue; }
                QString failure; auto image=decoder.codec.decode(frame,failure);
                if (!failure.isEmpty()) decoder.ready=false;
                decoded[it.key()]={std::move(image),failure,frame.sequence};
            }
            {
                std::lock_guard lock(mutex_);
                if (revision==revision_ && settings_.enabled && encoded) {
                    if (results_.encoded) { force_=true; ++results_.droppedCapture; }
                    else results_.encoded=std::move(encoded);
                }
                if (!error.isEmpty()) results_.error=error;
                for (auto it=decoded.begin();it!=decoded.end();++it) if (peers_.contains(it.key())) results_.decoded[it.key()]=std::move(it.value());
            }
        }
    } catch (const std::exception& e) { std::lock_guard lock(mutex_); results_.error=QString::fromUtf8(e.what()); }
    catch (...) { std::lock_guard lock(mutex_); results_.error=QStringLiteral("Webcam worker failed"); }
}
} // namespace jam2::video
