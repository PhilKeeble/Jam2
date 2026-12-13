#pragma once
#include "WebcamTypes.hpp"
#include <map>
#include <vector>

namespace jam2::video {
// Only the local encoder and evidence about pictures sent by this machine
// can reduce its quality. All counts are per stream, never pooled across peers.
class QualityPolicy {
public:
    static constexpr int kDecisionIntervalMs=30000;
    struct Threshold {
        int fps, windows;
        quint64 problems;
        bool low(quint64 frames,qint64 ms) const {
            // Round to a whole picture for timer jitter at the boundary.
            return frames<quint64((fps*ms+500)/1000);
        }
        bool impaired(const DeliveryReport& r) const {
            const bool pressure=r.missing>=problems || r.queueDrops>=problems || r.slowDecodes>=problems;
            return pressure && (low(r.received,r.durationMs) || low(r.decoded,r.durationMs) || r.freezes>=problems);
        }
    };
    static constexpr Threshold threshold(Quality from) {
        return from==Quality::P1080 ? Threshold{18,3,3} : Threshold{12,6,6};
    }
    struct Source { quint64 captured=0, encoded=0, replaced=0, slow=0; };
    struct Peer { quint64 id; SendCounters sent; DeliveryReport feedback; };
    struct Decision {
        Quality from;
        Source source;
        qint64 elapsedMs;
        bool encoder;
        int affected, recipients;
        quint64 peer;
        SendCounters sent;
        DeliveryReport report;
    };
    void select(Quality maximum) {
        maximum_=effective_=maximum; nextChange_=0; resetMeasurements();
    }
    void resetMeasurements() {
        started_=-1; encoderWindows_=0; peers_.clear();
    }
    Quality effective() const { return effective_; }
    Quality maximum() const { return maximum_; }
    std::optional<Decision> observe(qint64 now,Source totals,const std::vector<Peer>& peers) {
        if (peers.empty() || effective_==Quality::P480) { resetMeasurements(); return {}; }
        const auto elapsed=now-started_;
        if (started_<0 || elapsed<0 || elapsed>kVideoWindowMs+1000 || peers.size()!=peers_.size() ||
            totals.captured<previous_.captured || totals.encoded<previous_.encoded ||
            totals.replaced<previous_.replaced || totals.slow<previous_.slow) {
            begin(now,totals,peers); return {};
        }
        for (const auto& peer : peers) {
            const auto it=peers_.find(peer.id);
            if (it==peers_.end() || peer.sent.completed<it->second.previous.completed ||
                peer.sent.failed<it->second.previous.failed || peer.sent.freezes<it->second.previous.freezes) {
                begin(now,totals,peers); return {};
            }
        }
        if (elapsed<kVideoWindowMs) return {};
        Source source{totals.captured-previous_.captured,totals.encoded-previous_.encoded,
                      totals.replaced-previous_.replaced,totals.slow-previous_.slow};
        previous_=totals; started_=now;
        const auto limit=threshold(effective_);
        const bool cameraReady=!threshold(Quality::P1080).low(source.captured,elapsed);
        const bool encoderBad=cameraReady && ((limit.low(source.encoded,elapsed) && source.replaced>=limit.problems) ||
                                             source.slow>=limit.problems);
        encoderWindows_=encoderBad ? encoderWindows_+1 : 0;
        Decision result{effective_,source,elapsed,encoderWindows_>=limit.windows,0,int(peers.size()),0,{},{}};
        for (const auto& peer : peers) {
            auto& state=peers_.at(peer.id);
            const SendCounters sent{peer.sent.completed-state.previous.completed,peer.sent.failed-state.previous.failed,
                                    peer.sent.freezes-state.previous.freezes};
            state.previous=peer.sent;
            const bool sourceReady=cameraReady && !limit.low(source.encoded,elapsed);
            const bool sendBad=sourceReady && sent.failed>=limit.problems &&
                (limit.low(sent.completed,elapsed) || sent.freezes>=limit.problems);
            state.sendWindows=sendBad ? state.sendWindows+1 : 0;
            const auto& r=peer.feedback;
            const bool fresh=r.sequence>state.sequence && r.quality==effective_;
            if (!sourceReady || !r.sequence || r.quality!=effective_) state.remoteWindows=0;
            if (fresh) {
                if (r.sequence-state.sequence!=quint64(r.received)+r.missing) state.remoteWindows=0;
                state.remoteWindows=sourceReady && limit.impaired(r) ? state.remoteWindows+1 : 0;
                state.sequence=r.sequence;
            }
            // The receiver chooses one source. Independently verify that
            // source's sustained impairment before acting on its request.
            const bool targeted=fresh && r.requestReduction && state.remoteWindows>=limit.windows;
            if (state.sendWindows>=limit.windows || targeted) {
                ++result.affected;
                if (!result.report.sequence) {
                    result.peer=peer.id; result.sent=sent;
                    if (targeted) result.report=r;
                }
            }
        }
        if (now<nextChange_ || (!result.encoder && !result.affected)) return {};
        effective_=effective_==Quality::P1080 ? Quality::P720 : Quality::P480;
        nextChange_=now+kDecisionIntervalMs;
        resetMeasurements();
        return result;
    }
private:
    struct History {
        SendCounters previous;
        quint64 sequence=0;
        int sendWindows=0, remoteWindows=0;
    };
    void begin(qint64 now,Source totals,const std::vector<Peer>& peers) {
        resetMeasurements(); started_=now; previous_=totals;
        for (const auto& peer : peers) peers_[peer.id]={peer.sent,peer.feedback.sequence};
    }
    Quality maximum_=Quality::P720, effective_=Quality::P720;
    qint64 started_=-1,nextChange_=0;
    int encoderWindows_=0;
    Source previous_;
    std::map<quint64,History> peers_;
};
// A struggling receiver can ask only one source at a time. Prefer the
// highest impaired resolution, then the lowest decoded rate, then peer ID.
class ReductionTarget {
public:
    struct Candidate {
        quint64 peer=0;
        DeliveryReport report;
        int badWindows=0;
    };
    bool request(quint64 peer,quint64 nowUs,const std::vector<Candidate>& streams) {
        const Candidate* best=nullptr;
        for (const auto& stream : streams) {
            const auto& r=stream.report;
            if (r.quality==Quality::P480 || stream.badWindows<QualityPolicy::threshold(r.quality).windows) continue;
            if (nowUs<holdUntilUs_ && (stream.peer!=selected_ || r.quality!=quality_)) continue;
            if (!best || prefer(stream,*best)) best=&stream;
        }
        if (!best || best->peer!=peer) return false;
        if (nowUs>=holdUntilUs_) {
            selected_=peer; quality_=best->report.quality;
            holdUntilUs_=nowUs+QualityPolicy::kDecisionIntervalMs*1000;
        }
        return true;
    }
private:
    static bool prefer(const Candidate& a,const Candidate& b) {
        if (a.report.quality!=b.report.quality) return a.report.quality>b.report.quality;
        const auto left=quint64(a.report.decoded)*b.report.durationMs;
        const auto right=quint64(b.report.decoded)*a.report.durationMs;
        return left==right ? a.peer<b.peer : left<right;
    }
    quint64 selected_=0,holdUntilUs_=0;
    Quality quality_=Quality::P480;
};
} // namespace jam2::video
