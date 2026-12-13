#pragma once

#include <QByteArray>
#include <QSize>
#include <QString>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>

namespace jam2::video {
enum class Quality : std::uint8_t { P480 = 0, P720 = 1, P1080 = 2 };
inline bool validQuality(int value) { return value >= 0 && value <= 2; }
inline QSize resolution(Quality value) {
    switch (value) {
    case Quality::P480: return {854, 480};
    case Quality::P1080: return {1920, 1080};
    default: return {1280, 720};
    }
}
inline int bitrate(Quality value) {
    switch (value) {
    case Quality::P480: return 800000;
    case Quality::P1080: return 4000000;
    default: return 1800000;
    }
}
inline constexpr int kEncoderBufferMs=100;
inline int encoderBitrate(Quality value) { return bitrate(value)*3/4; }
inline int encoderBufferBytes(Quality value) { return encoderBitrate(value)*kEncoderBufferMs/8000; }
struct ToggleState {
    bool available=false, enabled=false;
    bool operator==(const ToggleState&) const = default;
};
struct Settings {
    bool enabled = false;
    QByteArray deviceId;
    Quality quality = Quality::P720;
    bool operator==(const Settings&) const = default;
};
struct Frame {
    QByteArray bytes; // One Annex B H.264 access unit, SPS/PPS included at every IDR.
    Quality quality = Quality::P720;
    bool keyframe = false;
    quint64 sequence = 0;
    quint64 receivedUs = 0;
};
inline constexpr int kVideoWindowMs=5000, kReportMs=2000, kFreezeMs=150;
struct DeliveryReport {
    // Last source sequence covered by one completed receiver window.
    quint64 sequence=0;
    Quality quality=Quality::P720;
    quint16 durationMs=0, received=0, missing=0, decoded=0, freezes=0, queueDrops=0, slowDecodes=0;
    bool requestReduction=false;
};
struct SendCounters {
    quint64 completed=0, failed=0, freezes=0;
};
// Called by the multiplex worker only. Codecs never run on the network thread.
struct VideoEndpoint {
    virtual ~VideoEndpoint()=default;
    virtual void attach(std::function<void()> wake)=0;
    // True when this frame closed a new receiver measurement window.
    virtual bool deliver(quint64 id,Frame frame)=0;
    virtual void retire(quint64 id)=0;
    virtual DeliveryReport deliveryReport(quint64 id)=0;
    virtual void refresh()=0;
    virtual bool pending() const=0;
    virtual std::optional<Frame> takeEncoded(std::set<quint64>& refreshPeers)=0;
};
struct Stats {
    SendCounters outgoing;
    DeliveryReport feedback;
    quint64 packetsSent = 0, bytesSent = 0, packetsReceived = 0, bytesReceived = 0;
    quint64 framesReceived = 0, incompleteFrames = 0, staleFrames = 0;
    quint64 rejectedPackets = 0, sendDrops = 0;
    quint64 refreshRequests = 0, audioDeferrals = 0, queueAgeMaxUs = 0;
    quint64 queueDrops = 0, sendQueueDepth = 0, receiveQueueDepth = 0;
    bool receiving = false;
    Quality quality = Quality::P720;
};
} // namespace jam2::video
