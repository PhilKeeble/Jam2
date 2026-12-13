#pragma once
#include "WebcamTypes.hpp"
#include <QVideoFrame>
#include <memory>
#include <cstring>

namespace jam2::video {
enum class Acceleration { Automatic, Software };
// Keep explicit refresh and reconnect independent of the periodic IDR.
inline constexpr int keyframeInterval(Quality quality) {
    return quality==Quality::P1080 ? 60 : 30;
}
inline QVideoFrame picture(const QImage& image) {
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
    return QVideoFrame(image);
#else
    const auto rgb=image.convertToFormat(QImage::Format_RGB32);
    QVideoFrame frame(QVideoFrameFormat(rgb.size(),QVideoFrameFormat::Format_BGRX8888));
    if (!frame.map(QVideoFrame::WriteOnly)) return {};
    for (int y=0;y<rgb.height();++y)
        std::memcpy(frame.bits(0)+y*frame.bytesPerLine(0),rgb.constScanLine(y),rgb.width()*4);
    frame.unmap();
    return frame;
#endif
}
// Check the layout before acquiring a native destination. Rotated or mirrored
// input must take Qt's conversion path even at the requested resolution.
inline bool nativeNv12Layout(const QVideoFrame& frame,QSize size) {
    const auto format=frame.surfaceFormat();
    return frame.size()==size && frame.pixelFormat()==QVideoFrameFormat::Format_NV12 &&
        format.scanLineDirection()==QVideoFrameFormat::TopToBottom &&
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
        frame.rotation()==QtVideo::Rotation::None && format.rotation()==QtVideo::Rotation::None &&
#else
        frame.rotationAngle()==QVideoFrame::Rotation0 &&
#endif
        !frame.mirrored() && !format.isMirrored();
}
// Write visible samples straight into the encoder buffer. VideoToolbox can
// match either input range. Media Foundation uses video range for both.
inline bool copyNv12(QVideoFrame frame,QSize size,uchar* y,int yPitch,uchar* uv,int uvPitch,bool destinationFull=false) {
    const bool sourceFull=frame.surfaceFormat().colorRange()==QVideoFrameFormat::ColorRange_Full;
    if (!nativeNv12Layout(frame,size) || (destinationFull && !sourceFull) ||
        yPitch<size.width() || uvPitch<size.width() || !frame.map(QVideoFrame::ReadOnly)) return false;
    const bool valid=frame.planeCount()==2 && frame.bytesPerLine(0)>=size.width() && frame.bytesPerLine(1)>=size.width()
        && frame.mappedBytes(0)>=qsizetype(frame.bytesPerLine(0))*size.height()
        && frame.mappedBytes(1)>=qsizetype(frame.bytesPerLine(1))*size.height()/2;
    if (valid) {
        const bool reduce=sourceFull && !destinationFull;
        const auto copyPlane=[&](int plane,uchar* dst,int pitch,int rows) {
            const auto* src=frame.bits(plane);
            const int stride=frame.bytesPerLine(plane), width=size.width();
            // Y maps to 16..235. UV maps to 16..240 about neutral 128.
            const unsigned scale=plane==0 ? 219u : 224u;
            const unsigned offset=plane==0 ? 16u*255u : 128u*(255u-224u);
            for (int row=0;row<rows;++row) {
                auto* out=dst+row*pitch;
                const auto* in=src+row*stride;
                if (!reduce) {
                    std::memcpy(out,in,width);
                } else {
                    for (int x=0;x<width;++x) {
                        // Exact rounded division by 255 using 16-bit intermediates.
                        const auto value=quint16(scale*in[x]+offset+128u);
                        out[x]=uchar((value+(value>>8))>>8);
                    }
                }
            }
        };
        copyPlane(0,y,yPitch,size.height());
        copyPlane(1,uv,uvPitch,size.height()/2);
    }
    frame.unmap();
    return valid;
}
class Encoder {
public:
    struct Stats {
        int minimumQp=0;
        quint64 rateRetries=0;
        bool hardware=false, nativeInput=false;
        QString fallback;
        quint64 conversionUs=0;
#ifdef Q_OS_MACOS
        int rateWindowMs=0;
        quint64 poolCreations=0;
        bool lowLatency=false;
#endif
    };
    explicit Encoder(Acceleration preference=Acceleration::Automatic);
    ~Encoder();
    std::optional<Frame> encode(const QVideoFrame& image, Quality quality, bool forceKeyframe, QString& error);
    Stats stats() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    Acceleration preference_;
};
class Decoder {
public:
    explicit Decoder(Acceleration preference=Acceleration::Automatic);
    ~Decoder();
    QVideoFrame decode(const Frame& frame, QString& error);
    bool hardware() const;
    const QString& fallback() const { return fallback_; }
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    Acceleration preference_;
    QString fallback_;
};
} // namespace jam2::video
