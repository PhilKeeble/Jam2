#pragma once

#include "WebcamTypes.hpp"
#include "WebcamFrameQueue.hpp"
#include "ControlProtocol.hpp"
#include <QCryptographicHash>
#include <QMessageAuthenticationCode>
#include <QtEndian>
#include <array>
#include <algorithm>
#include <optional>
#include <span>

namespace jam2::video {
// Independent, authenticated, disposable datagrams on an already proven mesh edge.
// This code is used only by the multiplex worker, never the audio callback.
inline constexpr int kChunkBytes = 1024, kHeaderBytes = 48, kTagBytes = 16;
inline constexpr int kMaximumFrameBytes = 256 * 1024;
inline constexpr quint64 kFrameLifetimeUs = 200000, kStreamTimeoutUs = 3000000;
// Compensate only for a late timer wake, never for time spent idle. Keep at
// least half a packet interval between sends even after a long scheduler stall.
inline constexpr quint64 kPacingCorrectionUs=1000;
inline constexpr quint64 kMinSpacingUs=500;
inline quint64 nextSendUs(quint64 now,quint64 due,quint64 bytes,Quality quality) {
    const auto interval=std::max<quint64>(kMinSpacingUs,(bytes*8000000ULL+bitrate(quality)-1)/bitrate(quality));
    const auto late=due && now>=due ? now-due : 0;
    const auto correction=late<interval ? (std::min)({late,kPacingCorrectionUs,interval/2,interval-kMinSpacingUs}) : 0;
    return now+interval-correction;
}
enum class Kind : std::uint8_t { Frame = 1, Off = 2, Refresh = 3, Health = 4 };
inline bool isVideo(std::span<const std::uint8_t> packet) {
    return packet.size() >= 4 && std::equal(packet.begin(), packet.begin()+4, "J2VC");
}
struct Packet {
    Kind kind{};
    Quality quality{};
    bool keyframe = false;
    quint64 sender = 0, sequence = 0;
    quint32 total = 0;
    quint16 index = 0, count = 0;
    QByteArray payload;
};
// A health packet echoes a source frame sequence, independent of the
// reverse video stream. Keep the existing authenticated envelope.
inline constexpr int kReportBytes=15;
inline Packet healthPacket(quint64 sender,const DeliveryReport& report) {
    Packet p{Kind::Health,report.quality,false,sender,report.sequence};
    p.payload.resize(kReportBytes);
    int pos=0;
    for (auto count : {report.durationMs,report.received,report.missing,report.decoded,
                       report.freezes,report.queueDrops,report.slowDecodes}) {
        qToBigEndian(count,p.payload.data()+pos); pos+=2;
    }
    p.payload[pos]=report.requestReduction ? 1 : 0;
    return p;
}
inline DeliveryReport readReport(const Packet& p) {
    if (p.kind!=Kind::Health || p.payload.size()!=kReportBytes) return {};
    const auto field=[&](int i){return qFromBigEndian<quint16>(p.payload.constData()+2*i);};
    return {p.sequence,p.quality,field(0),field(1),field(2),field(3),field(4),field(5),field(6),p.payload.back()==1};
}
inline QByteArray encode(const Packet& p, quint64 session, quint64 introduction, const QByteArray& key) {
    QByteArray out(kHeaderBytes, '\0');
    out.replace(0, 4, "J2VC"); out[4]=1; out[5]=static_cast<char>(p.kind);
    out[6]=static_cast<char>(p.quality); out[7]=p.keyframe ? 1 : 0;
    const auto put=[&](int at, quint64 value) { qToBigEndian(value, reinterpret_cast<uchar*>(out.data()+at)); };
    put(8,session); put(16,introduction); put(24,p.sender); put(32,p.sequence);
    qToBigEndian(p.total,reinterpret_cast<uchar*>(out.data()+40));
    qToBigEndian(p.index,reinterpret_cast<uchar*>(out.data()+44));
    qToBigEndian(p.count,reinterpret_cast<uchar*>(out.data()+46));
    out+=p.payload;
    out+=QMessageAuthenticationCode::hash(out,key,QCryptographicHash::Sha256).first(kTagBytes);
    return out;
}
inline std::optional<Packet> decode(std::span<const std::uint8_t> raw, quint64 session,
    quint64 introduction, quint64 sender, const QByteArray& key) {
    if (key.size()!=16 || raw.size()<kHeaderBytes+kTagBytes || raw.size()>kHeaderBytes+kTagBytes+kChunkBytes || !isVideo(raw)) return {};
    const auto get=[&](int at) { return qFromBigEndian<quint64>(raw.data()+at); };
    if (raw[4]!=1 || raw[5]<1 || raw[5]>4 || !validQuality(raw[6]) || raw[7]>1 ||
        get(8)!=session || get(16)!=introduction || get(24)!=sender || !get(32)) return {};
    const QByteArrayView authenticated(reinterpret_cast<const char*>(raw.data()),raw.size()-kTagBytes);
    const auto tag=QMessageAuthenticationCode::hash(authenticated,key,QCryptographicHash::Sha256).first(kTagBytes);
    if (!control_protocol::constantTimeEqual(tag,QByteArray::fromRawData(reinterpret_cast<const char*>(raw.data()+raw.size()-kTagBytes),kTagBytes))) return {};
    Packet p; p.kind=static_cast<Kind>(raw[5]); p.quality=static_cast<Quality>(raw[6]); p.keyframe=raw[7]!=0;
    p.sender=sender; p.sequence=get(32); p.total=qFromBigEndian<quint32>(raw.data()+40);
    p.index=qFromBigEndian<quint16>(raw.data()+44); p.count=qFromBigEndian<quint16>(raw.data()+46);
    const auto length=raw.size()-kHeaderBytes-kTagBytes;
    if (p.kind==Kind::Frame) {
        if (!p.total || p.total>kMaximumFrameBytes || p.count!=(p.total+kChunkBytes-1)/kChunkBytes ||
            p.index>=p.count || length!=std::min<quint32>(kChunkBytes,p.total-p.index*kChunkBytes)) return {};
    } else if (length!=(p.kind==Kind::Health ? kReportBytes : 0) || p.total || p.index || p.count || p.keyframe) return {};
    p.payload=QByteArray(reinterpret_cast<const char*>(raw.data()+kHeaderBytes),length);
    if (p.kind==Kind::Health) {
        const auto report=readReport(p);
        if (quint8(p.payload.back())>1 || report.durationMs<kVideoWindowMs || report.durationMs>kVideoWindowMs+1000 ||
            !report.received || report.received>256 || report.decoded>256 ||
            report.freezes>report.decoded || report.slowDecodes>report.decoded) return {};
    }
    return p;
}

class Receiver {
public:
    Stats stats;
    bool refreshNeeded = false;
    void receive(const Packet& p, quint64 now) {
        if (p.kind!=Kind::Frame && p.kind!=Kind::Off) return;
        if (p.sequence<=completed_ || p.sequence<sequence_) return;
        if (p.kind==Kind::Off) {
            completed_=p.sequence; sequence_=p.sequence; assembly_.clear(); ready_.clear();
            stats.receiving=false; stats.receiveQueueDepth=0; waitingKeyframe_=true; refreshNeeded=false; return;
        }
        if (p.sequence!=sequence_) {
            if (!assembly_.isEmpty()) { ++stats.incompleteFrames; waitingKeyframe_=true; refreshNeeded=true; }
            if (completed_ && p.sequence>completed_+1) { waitingKeyframe_=true; refreshNeeded=true; }
            sequence_=p.sequence; began_=now; total_=p.total; quality_=p.quality; keyframe_=p.keyframe;
            assembly_.resize(p.total); seen_.fill(false); fragments_=0;
        }
        if (p.total!=total_ || p.quality!=quality_ || p.keyframe!=keyframe_ || seen_[p.index]) return;
        if (now>=began_ && now-began_>kFrameLifetimeUs) {
            ++stats.staleFrames; assembly_.clear(); completed_=sequence_; waitingKeyframe_=true; refreshNeeded=true; return;
        }
        std::copy(p.payload.begin(),p.payload.end(),assembly_.begin()+p.index*kChunkBytes);
        seen_[p.index]=true; ++fragments_;
        if (fragments_!=p.count) return;
        completed_=sequence_;
        if (waitingKeyframe_ && !keyframe_) { assembly_.clear(); refreshNeeded=true; return; }
        if (keyframe_) refreshNeeded=false;
        waitingKeyframe_=false; lastFrame_=now; stats.receiving=true; stats.quality=quality_;
        ready_.push(Frame{std::move(assembly_),quality_,keyframe_,sequence_,now});
        if (ready_.takeRefresh()) refreshNeeded=true;
        stats.queueDrops=ready_.dropped(); stats.receiveQueueDepth=ready_.size(); ++stats.framesReceived;
    }
    void expire(quint64 now) {
        if (!assembly_.isEmpty() && now>=began_ && now-began_>kFrameLifetimeUs) {
            assembly_.clear(); completed_=sequence_; ++stats.staleFrames; waitingKeyframe_=true; refreshNeeded=true;
        }
        if (stats.receiving && now>=lastFrame_ && now-lastFrame_>kStreamTimeoutUs) {
            stats.receiving=false; ready_.clear(); stats.receiveQueueDepth=0; waitingKeyframe_=true; refreshNeeded=true;
        }
    }
    std::optional<Frame> take() { auto result=ready_.take(); stats.receiveQueueDepth=ready_.size(); return result; }
private:
    quint64 sequence_=0, completed_=0, began_=0, lastFrame_=0;
    quint32 total_=0;
    Quality quality_=Quality::P720;
    bool keyframe_=false, waitingKeyframe_=true;
    int fragments_=0;
    QByteArray assembly_;
    std::array<bool,kMaximumFrameBytes/kChunkBytes> seen_{};
    FrameQueue ready_;
};
} // namespace jam2::video
