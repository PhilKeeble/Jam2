#include "WebcamWorker.hpp"
#include "common.hpp"
#include <algorithm>
#include <utility>
#include <QElapsedTimer>
#if defined(_WIN32)
#include <Windows.h>
#elif defined(__APPLE__)
#include <pthread/qos.h>
#endif

namespace jam2::video {
namespace {
void videoPriority() {
#if defined(_WIN32)
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_BELOW_NORMAL);
#elif defined(__APPLE__)
    pthread_set_qos_class_self_np(QOS_CLASS_UTILITY,0);
#endif
}
}
Worker::Worker(Acceleration preference) : preference_(preference) {
    try {
        encoder_=std::thread([this]{ encodeLoop(); });
        for (unsigned i=0;i<kDecodeThreads;++i) decoders_[i]=std::thread([this,i]{ decodeLoop(i); });
    } catch (...) { shutdown(); throw; }
}
Worker::~Worker() { shutdown(); }
void Worker::shutdown() {
    { std::lock_guard lock(mutex_); stopped_=true; wakeTransport_={}; }
    encodeWake_.notify_one();
    for (auto& wake : decodeWake_) wake.notify_one();
    if (encoder_.joinable()) encoder_.join();
    for (auto& decoder : decoders_) if (decoder.joinable()) decoder.join();
}
void Worker::attach(std::function<void()> wake) {
    std::lock_guard lock(mutex_);
    wakeTransport_=std::move(wake);
    ++revision_; streams_.clear(); target_={}; results_={}; encoded_.reset(); pending_={};
    ready_=false; force_=true; refreshPeers_.clear();
    for (auto& signal : decodeWake_) signal.notify_one();
    encodeWake_.notify_one();
}
void Worker::configure(Settings settings) {
    std::lock_guard lock(mutex_);
    settings_=std::move(settings); ++revision_; pending_={}; encoded_.reset();
    force_=true; encodeWake_.notify_one();
}
void Worker::capture(QVideoFrame image) {
    std::lock_guard lock(mutex_);
    if (!settings_.enabled || !image.isValid()) return;
    if (pending_.isValid()) ++results_.droppedCapture;
    pending_=std::move(image); encodeWake_.notify_one();
}
// Only signal the multiplex wake handle here. Never enter transport code while
// holding the worker mutex. Encoding and decoding both run outside that mutex.
void Worker::notifyTransport() {
    ready_=true;
    if (wakeTransport_) wakeTransport_();
}
void Worker::Stream::received(const Frame& frame) {
    // Measure on the receive/decoder path, independent of GUI polling. A
    // sequence gap includes frames lost entirely before reassembly.
    if (!frame.receivedUs) return;
    const auto elapsed=(frame.receivedUs-startUs)/1000;
    if (!startUs || window.quality!=frame.quality || elapsed>kVideoWindowMs+1000 ||
        frame.sequence<=window.sequence) {
        latest={}; window={}; badWindows=0;
    } else if (elapsed>=kVideoWindowMs) {
        window.durationMs=static_cast<quint16>(elapsed);
        const auto expected=frame.sequence-firstSequence;
        window.missing=static_cast<quint16>(std::min<quint64>(65535,expected-window.received));
        window.sequence=frame.sequence-1;
        badWindows=QualityPolicy::threshold(window.quality).impaired(window) ? badWindows+1 : 0;
        latest=window; window={};
    }
    if (!window.received) {
        startUs=frame.receivedUs; firstSequence=frame.sequence; window.quality=frame.quality;
    }
    window.sequence=frame.sequence;
    ++window.received;
}
DeliveryReport Worker::deliveryReport(quint64 peer) {
    std::lock_guard lock(mutex_);
    const auto it=streams_.find(peer);
    return it==streams_.end() ? DeliveryReport{} : it->second.latest;
}
bool Worker::deliver(quint64 peer,Frame frame) {
    std::lock_guard lock(mutex_);
    auto it=streams_.find(peer);
    if (it==streams_.end()) {
        std::array<unsigned,kDecodeThreads> loads{};
        for (const auto& entry : streams_) ++loads[entry.second.lane];
        const auto lane=static_cast<unsigned>(std::min_element(loads.begin(),loads.end())-loads.begin());
        it=streams_.emplace(peer,Stream{lane,++generation_,{}}).first;
    }
    auto& stream=it->second;
    const auto previous=stream.latest.sequence;
    const auto now=frame.receivedUs;
    stream.received(frame);
    const bool measured=stream.latest.sequence && stream.latest.sequence!=previous;
    if (measured && stream.latest.quality!=Quality::P480 && stream.badWindows>=QualityPolicy::threshold(stream.latest.quality).windows) {
        std::vector<ReductionTarget::Candidate> candidates;
        candidates.reserve(streams_.size());
        for (const auto& [id,other] : streams_) candidates.push_back({id,other.latest,other.badWindows});
        stream.latest.requestReduction=target_.request(peer,now,candidates);
    }
    const auto dropped=stream.queue.dropped();
    stream.queue.push(std::move(frame));
    const auto discarded=stream.queue.dropped()-dropped;
    results_.decodeQueueDrops+=discarded;
    stream.window.queueDrops+=static_cast<quint16>(discarded);
    if (stream.queue.takeRefresh()) { refreshPeers_.insert(peer); notifyTransport(); }
    decodeWake_[stream.lane].notify_one();
    return measured;
}
void Worker::retire(quint64 peer) {
    std::lock_guard lock(mutex_);
    if (auto it=streams_.find(peer);it!=streams_.end()) {
        const auto lane=it->second.lane;
        streams_.erase(it); results_.decoded.remove(peer); refreshPeers_.erase(peer);
        decodeWake_[lane].notify_one();
    }
}
void Worker::refresh() { std::lock_guard lock(mutex_); force_=true; }
std::optional<Frame> Worker::takeEncoded(std::set<quint64>& refreshPeers) {
    std::lock_guard lock(mutex_);
    ready_=false; refreshPeers=std::exchange(refreshPeers_,{});
    auto frame=std::exchange(encoded_,std::nullopt);
    if (frame) encodeWake_.notify_one();
    return frame;
}
Worker::Results Worker::take() {
    std::lock_guard lock(mutex_);
    return std::exchange(results_,Results{});
}
void Worker::report(const char* error) {
    std::lock_guard lock(mutex_); results_.error=QString::fromUtf8(error);
}
void Worker::encodeLoop() noexcept {
    videoPriority();
    try {
        std::unique_ptr<Encoder> encoder;
        quint64 revision=0;
        QElapsedTimer lastPicture;
        for (;;) {
            QVideoFrame captured;
            Settings settings;
            bool force;
            {
                std::unique_lock lock(mutex_);
                encodeWake_.wait(lock,[&]{ return stopped_ || revision!=revision_ || (pending_.isValid() && !encoded_); });
                if (stopped_) break;
                revision=revision_; settings=settings_;
                captured=std::exchange(pending_,QVideoFrame{});
                force=force_;
                if (captured.isValid()) force_=false;
            }
            if (!settings.enabled) { encoder.reset(); continue; }
            if (!captured.isValid()) continue;
            if (!encoder) encoder=std::make_unique<Encoder>(preference_);
            QString error;
            QElapsedTimer timer; timer.start();
            // A resumed device can outlive remote reference state, even when
            // no GUI event has been processed during the outage.
            if (lastPicture.isValid() && lastPicture.elapsed()>=3000) force=true;
            lastPicture.start();
            auto encoded=encoder->encode(captured,settings.quality,force,error);
            const auto elapsed=static_cast<quint64>(timer.nsecsElapsed()/1000);
            std::lock_guard lock(mutex_);
            if (revision!=revision_) continue;
            if (!error.isEmpty()) { results_.error=error; force_=true; }
            if (!encoded) continue;
            results_.maxBytes=std::max(results_.maxBytes,static_cast<quint64>(encoded->bytes.size()));
            results_.encoderStats=encoder->stats();
            results_.conversionUs+=results_.encoderStats.conversionUs;
            results_.encodeUs+=elapsed; results_.encodeMaxUs=std::max(results_.encodeMaxUs,elapsed);
            if (elapsed>=kFreezeMs*1000) ++results_.slowEncodes;
            ++results_.encodedFrames;
            encoded_=std::move(encoded); notifyTransport();
        }
    } catch (const std::exception& e) { report(e.what()); }
    catch (...) { report("Webcam encoder worker failed"); }
}
void Worker::decodeLoop(unsigned lane) noexcept {
    videoPriority();
    try {
        // Stable ownership keeps reference order and platform codec destruction
        // on the creating thread. Larger jams share the three workers fairly.
        struct Context {
            quint64 generation=0, lastReceive=0, lastDecode=0;
            std::unique_ptr<Decoder> codec;
            bool ready=false;
        };
        std::map<quint64,Context> contexts;
        quint64 previous=0;
        for (;;) {
            Frame frame;
            quint64 peer=0,generation=0;
            std::unique_ptr<Decoder> retired;
            {
                std::unique_lock lock(mutex_);
                decodeWake_[lane].wait(lock,[&] {
                    if (stopped_) return true;
                    for (auto it=contexts.begin();it!=contexts.end();++it) {
                        auto stream=streams_.find(it->first);
                        if (stream==streams_.end() || stream->second.generation!=it->second.generation) {
                            retired=std::move(it->second.codec); contexts.erase(it); return true;
                        }
                    }
                    auto it=streams_.upper_bound(previous);
                    for (auto n=streams_.size();n;--n,++it) {
                        if (it==streams_.end()) it=streams_.begin();
                        if (it->second.lane!=lane || it->second.queue.empty()) continue;
                        peer=previous=it->first; generation=it->second.generation;
                        frame=std::move(*it->second.queue.take()); return true;
                    }
                    return false;
                });
                if (stopped_) break;
            }
            if (retired) continue;
            auto& context=contexts[peer];
            if (!context.codec) { context.generation=generation; context.codec=std::make_unique<Decoder>(preference_); }
            if (frame.keyframe) context.ready=true;
            if (!context.ready) continue;
            const quint64 started=jam2::monotonic_us();
            QString error;
            auto image=context.codec->decode(frame,error);
            const quint64 finished=jam2::monotonic_us();
            const auto elapsed=finished-started;
            std::lock_guard lock(mutex_);
            auto stream=streams_.find(peer);
            if (stream==streams_.end() || stream->second.generation!=generation) continue;
            auto& output=results_.decoded[peer];
            output.hardware=context.codec->hardware(); output.fallback=context.codec->fallback();
            output.error=error;
            if (!error.isEmpty()) { context.ready=false; refreshPeers_.insert(peer); notifyTransport(); }
            if (!image.isValid()) continue;
            if (frame.receivedUs && started>=frame.receivedUs)
                output.queueMaxUs=std::max(output.queueMaxUs,started-frame.receivedUs);
            if (context.lastReceive && frame.receivedUs>=context.lastReceive)
                output.receiveGapMaxUs=std::max(output.receiveGapMaxUs,frame.receivedUs-context.lastReceive);
            auto& window=stream->second.window;
            if (frame.quality==window.quality) {
                ++window.decoded;
                if (elapsed>=kFreezeMs*1000 || (frame.receivedUs && finished>=frame.receivedUs+kFreezeMs*1000))
                    ++window.slowDecodes;
                if (context.lastDecode && finished-context.lastDecode>=kFreezeMs*1000) ++window.freezes;
            }
            if (context.lastDecode) {
                const auto gap=finished-context.lastDecode;
                output.decodeGapMaxUs=std::max(output.decodeGapMaxUs,gap);
                if (gap>50000) {
                    ++output.gapsOver50Ms;
                    if (frame.keyframe) ++output.keyGapsOver50Ms;
                }
            }
            context.lastReceive=frame.receivedUs; context.lastDecode=finished;
            if (frame.keyframe) ++output.keyframes;
            output.sequence=frame.sequence; ++output.decodedFrames; output.image=std::move(image);
            ++results_.decodedFrames; results_.decodeUs+=elapsed;
            results_.decodeMaxUs=std::max(results_.decodeMaxUs,elapsed);
        }
    } catch (const std::exception& e) { report(e.what()); }
    catch (...) { report("Webcam decoder worker failed"); }
}
} // namespace jam2::video
