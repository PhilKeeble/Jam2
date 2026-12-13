#include "WebcamCodec.hpp"
#include <VideoToolbox/VideoToolbox.h>
#include <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
#include <QAbstractVideoBuffer>
#endif
#include <QtEndian>
#include <QElapsedTimer>
#include <stdexcept>
#include <QVarLengthArray>
#include <climits>
#include <cstring>

namespace jam2::video {
namespace {
template<class T> struct Owned {
    T value=nullptr;
    Owned()=default;
    Owned(const Owned&)=delete;
    Owned& operator=(const Owned&)=delete;
    ~Owned() { reset(); }
    void reset() { if (value) CFRelease(value); value=nullptr; }
};
void check(OSStatus status,const char* operation) {
    if (status!=noErr) throw std::runtime_error(QStringLiteral("%1 (%2)").arg(QString::fromLatin1(operation)).arg(status).toStdString());
}
void number(VTCompressionSessionRef session,CFStringRef key,int value) {
    Owned<CFNumberRef> number; number.value=CFNumberCreate(kCFAllocatorDefault,kCFNumberIntType,&value);
    if (!number.value) throw std::runtime_error("Unable to allocate video property");
    check(VTSessionSetProperty(session,key,number.value),"Configure H264 encoder");
}
OSStatus limitBurst(VTCompressionSessionRef session,Quality quality,int windowMs) {
    const int bytes=encoderBitrate(quality)*windowMs/8000; const double seconds=windowMs/1000.0;
    Owned<CFNumberRef> size,duration;
    size.value=CFNumberCreate(kCFAllocatorDefault,kCFNumberIntType,&bytes);
    duration.value=CFNumberCreate(kCFAllocatorDefault,kCFNumberDoubleType,&seconds);
    if (!size.value || !duration.value) throw std::runtime_error("Unable to allocate video rate limit");
    const void* values[]={size.value,duration.value};
    Owned<CFArrayRef> limits; limits.value=CFArrayCreate(kCFAllocatorDefault,values,2,&kCFTypeArrayCallBacks);
    if (!limits.value) throw std::runtime_error("Unable to allocate video rate limits");
    return VTSessionSetProperty(session,kVTCompressionPropertyKey_DataRateLimits,limits.value);
}
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
// Keep VideoToolbox's surface alive through Qt's last copy, even if the
// decoder has been closed. Only lock it while a consumer reads the planes.
class DecodedPixels final : public QAbstractVideoBuffer {
    QVideoFrameFormat format_;
    Owned<CVPixelBufferRef> pixels_;
    bool locked_=false;
public:
    DecodedPixels(CVPixelBufferRef pixels,QVideoFrameFormat format) : format_(format) {
        pixels_.value=CVPixelBufferRetain(pixels);
    }
    ~DecodedPixels() override { unmap(); }
    QVideoFrameFormat format() const override { return format_; }
    MapData map(QVideoFrame::MapMode mode) override {
        auto pixels=pixels_.value;
        if (mode!=QVideoFrame::ReadOnly || locked_ ||
            CVPixelBufferLockBaseAddress(pixels,kCVPixelBufferLock_ReadOnly)!=kCVReturnSuccess) return {};
        locked_=true;
        MapData data;
        data.planeCount=2;
        for (int plane=0;plane<2;++plane) {
            const auto pitch=CVPixelBufferGetBytesPerRowOfPlane(pixels,plane);
            const auto rows=format_.frameHeight()>>plane;
            data.data[plane]=static_cast<uchar*>(CVPixelBufferGetBaseAddressOfPlane(pixels,plane));
            if (!data.data[plane] || pitch<size_t(format_.frameWidth()) || pitch>size_t(INT_MAX/rows) ||
                CVPixelBufferGetHeightOfPlane(pixels,plane)<size_t(rows)) {
                unmap(); return {};
            }
            data.bytesPerLine[plane]=int(pitch);
            data.dataSize[plane]=int(pitch)*rows;
        }
        return data;
    }
    void unmap() override {
        if (locked_) {
            CVPixelBufferUnlockBaseAddress(pixels_.value,kCVPixelBufferLock_ReadOnly);
            locked_=false;
        }
    }
};
#endif
bool usingHardware(VTSessionRef session,CFStringRef key) {
    Owned<CFTypeRef> value;
    return VTSessionCopyProperty(session,key,kCFAllocatorDefault,&value.value)==noErr &&
        value.value && CFEqual(value.value,kCFBooleanTrue);
}
void specification(Owned<CFDictionaryRef>& result,CFStringRef key,Acceleration mode) {
    const void* property=key;
    const void* flag=mode==Acceleration::Automatic ? kCFBooleanTrue : kCFBooleanFalse;
    result.value=CFDictionaryCreate(kCFAllocatorDefault,&property,&flag,1,
        &kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
    if (!result.value) throw std::runtime_error("Unable to create codec specification");
}
void appendNal(QByteArray& bytes,const void* nal,std::size_t count) {
    bytes.append("\0\0\0\1",4); bytes.append(static_cast<const char*>(nal),count);
}
QVarLengthArray<QByteArrayView,8> nals(QByteArrayView data) {
    QVarLengthArray<QByteArrayView,8> result;
    int begin=-1;
    for (int i=0;i+3<data.size();) {
        const bool three=data[i]==0 && data[i+1]==0 && data[i+2]==1;
        const bool four=i+4<=data.size() && data[i]==0 && data[i+1]==0 && data[i+2]==0 && data[i+3]==1;
        if (three || four) {
            if (begin>=0 && i>begin) result.append(data.sliced(begin,i-begin));
            i+=four ? 4 : 3; begin=i;
        } else ++i;
    }
    if (begin>=0 && begin<data.size()) result.append(data.sliced(begin));
    return result;
}
} // namespace
struct Encoder::Impl {
    VTCompressionSessionRef session=nullptr;
    Quality quality=Quality::P720;
    quint64 count=0;
    std::optional<Frame> output;
    QString error;
    ~Impl() { if (session) { VTCompressionSessionInvalidate(session); CFRelease(session); } }
    static void encoded(void* context,void*,OSStatus status,VTEncodeInfoFlags,CMSampleBufferRef sample) noexcept {
        auto& state=*static_cast<Impl*>(context);
        try {
            check(status,"Encode webcam frame");
            if (!sample || !CMSampleBufferDataIsReady(sample)) return;
            const auto attachments=CMSampleBufferGetSampleAttachmentsArray(sample,false);
            const auto dictionary=attachments && CFArrayGetCount(attachments) ? static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(attachments,0)) : nullptr;
            const bool keyframe=!dictionary || !CFDictionaryContainsKey(dictionary,kCMSampleAttachmentKey_NotSync);
            Frame frame; frame.quality=state.quality; frame.keyframe=keyframe;
            auto format=CMSampleBufferGetFormatDescription(sample);
            int prefix=4;
            if (keyframe) {
                const std::uint8_t* parameter=nullptr; std::size_t size=0,count=0;
                check(CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format,0,&parameter,&size,&count,&prefix),"Read H264 parameters");
                if (prefix!=4) throw std::runtime_error("Unexpected H264 NAL prefix size");
                for (std::size_t i=0;i<count;++i) {
                    check(CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format,i,&parameter,&size,nullptr,nullptr),"Read H264 parameter set");
                    appendNal(frame.bytes,parameter,size);
                }
            }
            auto block=CMSampleBufferGetDataBuffer(sample); const auto length=CMBlockBufferGetDataLength(block);
            // The four-byte AVCC lengths occupy exactly the Annex B start codes' space.
            const auto offset=frame.bytes.size();
            frame.bytes.resize(offset+length);
            char* data=frame.bytes.data()+offset;
            check(CMBlockBufferCopyDataBytes(block,0,length,data),"Read compressed video");
            for (size_t at=0;at<length;) {
                if (length-at<4) throw std::runtime_error("Truncated H264 NAL size");
                const auto size=qFromBigEndian<quint32>(data+at);
                if (!size || size>length-at-4) throw std::runtime_error("Invalid H264 NAL size");
                qToBigEndian<quint32>(1,data+at); at+=4+size_t(size);
            }
            state.output=std::move(frame);
        } catch (const std::exception& e) { state.error=QString::fromUtf8(e.what()); }
        catch (...) { state.error=QStringLiteral("H264 encode callback failed"); }
    }
    Encoder::Stats stats;
    Owned<CVPixelBufferPoolRef> pool;
    OSType poolFormat=0;
    void acquire(OSType layout,Owned<CVPixelBufferRef>& pixel) {
        if (!pool.value || poolFormat!=layout) {
            pool.reset();
            const auto size=resolution(quality);
            @autoreleasepool {
                NSDictionary* attributes=@{
                    (__bridge NSString*)kCVPixelBufferWidthKey:@(size.width()),
                    (__bridge NSString*)kCVPixelBufferHeightKey:@(size.height()),
                    (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey:@(layout),
                    (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey:@{}
                };
                check(CVPixelBufferPoolCreate(nullptr,nullptr,(__bridge CFDictionaryRef)attributes,&pool.value),
                    "Create camera pixel pool");
            }
            poolFormat=layout;
            ++stats.poolCreations;
        }
        check(CVPixelBufferPoolCreatePixelBuffer(nullptr,pool.value,&pixel.value),"Acquire camera pixels");
    }
    void configure(Quality value,Acceleration mode,bool lowLatency) {
        if (session) { VTCompressionSessionInvalidate(session); CFRelease(session); session=nullptr; }
        pool.reset();
        quality=value; count=0; const auto size=resolution(value);
        Owned<CFDictionaryRef> spec;
        if (lowLatency) {
            if (@available(macOS 11.3,*)) {
                // The real-time encoder may not expose the hardware-use query.
                // Require hardware at creation so selection is unambiguous.
                const void* keys[]={kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder,
                    kVTVideoEncoderSpecification_EnableLowLatencyRateControl};
                const void* values[]={kCFBooleanTrue,kCFBooleanTrue};
                spec.value=CFDictionaryCreate(nullptr,keys,values,2,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
                if (!spec.value) throw std::runtime_error("Create low-latency H264 specification");
            }
        } else {
            specification(spec,kVTVideoEncoderSpecification_EnableHardwareAcceleratedVideoEncoder,mode);
        }
        check(VTCompressionSessionCreate(kCFAllocatorDefault,size.width(),size.height(),kCMVideoCodecType_H264,
            spec.value,nullptr,nullptr,encoded,this,&session),"Open H264 encoder");
        check(VTSessionSetProperty(session,kVTCompressionPropertyKey_RealTime,kCFBooleanTrue),"Set realtime video");
        check(VTSessionSetProperty(session,kVTCompressionPropertyKey_AllowFrameReordering,kCFBooleanFalse),"Disable video reordering");
        // Low-latency VideoToolbox requires High profile. CABAC also keeps
        // detailed software keyframes smaller at the encoder's maximum QP.
        const auto profile=lowLatency || mode==Acceleration::Software ?
            kVTProfileLevel_H264_High_AutoLevel : kVTProfileLevel_H264_Baseline_AutoLevel;
        check(VTSessionSetProperty(session,kVTCompressionPropertyKey_ProfileLevel,profile),"Set H264 profile");
        number(session,kVTCompressionPropertyKey_AverageBitRate,encoderBitrate(value));
        // Some software encoders accept only whole-second rate windows.
        // The separate per-picture byte ceiling still applies to every result.
        stats.rateWindowMs=kEncoderBufferMs;
        auto status=limitBurst(session,value,stats.rateWindowMs);
        if (status==kVTParameterErr) {
            stats.rateWindowMs=1000;
            status=limitBurst(session,value,stats.rateWindowMs);
        }
        check(status,"Bound H264 bitrate burst");
        number(session,kVTCompressionPropertyKey_MaxKeyFrameInterval,keyframeInterval(value));
        number(session,kVTCompressionPropertyKey_ExpectedFrameRate,30);
        check(VTCompressionSessionPrepareToEncodeFrames(session),"Prepare video encoder");
        stats.hardware=lowLatency || usingHardware(session,kVTCompressionPropertyKey_UsingHardwareAcceleratedVideoEncoder);
        stats.lowLatency=lowLatency;
    }
};
Encoder::Encoder(Acceleration mode) : preference_(mode) {}
Encoder::~Encoder()=default;
Encoder::Stats Encoder::stats() const { return impl_ ? impl_->stats : Stats{}; }
std::optional<Frame> Encoder::encode(const QVideoFrame& source,Quality quality,bool force,QString& error) {
    error.clear();
    try {
        if (!source.isValid()) return {};
        if (!impl_) impl_=std::make_unique<Impl>();
        auto& state=*impl_;
        if (!state.session || state.quality!=quality) {
            bool lowLatency=false;
            if (@available(macOS 11.3,*)) lowLatency=preference_==Acceleration::Automatic;
            if (lowLatency) state.stats.fallback.clear();
            try { state.configure(quality,preference_,lowLatency); }
            catch (const std::exception& e) {
                if (!lowLatency) throw;
                state.stats.fallback=QString::fromUtf8(e.what());
                state.configure(quality,preference_,false);
            }
        }
        QElapsedTimer conversion; conversion.start();
        const auto size=resolution(quality);
        Owned<CVPixelBufferRef> pixel;
        state.stats.nativeInput=false;
        if (nativeNv12Layout(source,size)) {
            const bool full=source.surfaceFormat().colorRange()==QVideoFrameFormat::ColorRange_Full;
            const auto layout=full ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
            state.acquire(layout,pixel);
            check(CVPixelBufferLockBaseAddress(pixel.value,0),"Lock NV12 pixels");
            state.stats.nativeInput=copyNv12(source,size,
                static_cast<uchar*>(CVPixelBufferGetBaseAddressOfPlane(pixel.value,0)),CVPixelBufferGetBytesPerRowOfPlane(pixel.value,0),
                static_cast<uchar*>(CVPixelBufferGetBaseAddressOfPlane(pixel.value,1)),CVPixelBufferGetBytesPerRowOfPlane(pixel.value,1),full);
            check(CVPixelBufferUnlockBaseAddress(pixel.value,0),"Unlock NV12 pixels");
        }
        if (!state.stats.nativeInput) {
            pixel.reset();
            auto image=source.toImage();
            if (image.isNull()) throw std::runtime_error("Unable to read camera pixels");
            if (image.size()!=size) image=image.scaled(size,Qt::IgnoreAspectRatio,Qt::FastTransformation);
            if (image.format()!=QImage::Format_RGB32 && image.format()!=QImage::Format_ARGB32)
                image=image.convertToFormat(QImage::Format_ARGB32);
            state.acquire(kCVPixelFormatType_32BGRA,pixel);
            check(CVPixelBufferLockBaseAddress(pixel.value,0),"Lock camera pixels");
            const auto stride=CVPixelBufferGetBytesPerRow(pixel.value);
            auto* target=static_cast<char*>(CVPixelBufferGetBaseAddress(pixel.value));
            for (int row=0;row<image.height();++row) std::memcpy(target+row*stride,image.constScanLine(row),image.width()*4);
            check(CVPixelBufferUnlockBaseAddress(pixel.value,0),"Unlock camera pixels");
        }
        state.stats.conversionUs=conversion.nsecsElapsed()/1000;
        for (int attempt=0;;++attempt) {
            state.output.reset(); state.error.clear();
            Owned<CFDictionaryRef> options;
            if (force || state.count%keyframeInterval(quality)==0) {
                const void* key=kVTEncodeFrameOptionKey_ForceKeyFrame; const void* value=kCFBooleanTrue;
                options.value=CFDictionaryCreate(kCFAllocatorDefault,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
                if (!options.value) throw std::runtime_error("Create H264 refresh options");
            }
            check(VTCompressionSessionEncodeFrame(state.session,pixel.value,CMTimeMake(state.count++,30),CMTimeMake(1,30),options.value,nullptr,nullptr),"Submit camera frame");
            check(VTCompressionSessionCompleteFrames(state.session,kCMTimeInvalid),"Complete camera encode");
            if (!state.error.isEmpty()) throw std::runtime_error(state.error.toStdString());
            if (state.output && state.output->bytes.size()<=encoderBufferBytes(quality) &&
                (!options.value || state.output->keyframe)) return std::move(state.output);
            // Software adapts more slowly to initial IDRs and has no minimum
            // QP control. Keep retries bounded and never send a broken chain.
            if (attempt>=(state.stats.hardware ? 2 : 4))
                throw std::runtime_error(QStringLiteral("VideoToolbox H264 picture %1 bytes, budget %2, forced %3")
                    .arg(state.output ? state.output->bytes.size() : 0).arg(encoderBufferBytes(quality)).arg(force).toStdString());
            ++state.stats.rateRetries;
            force=true;
        }
    } catch (const std::exception& e) {
        const auto retries=impl_ ? impl_->stats.rateRetries : 0;
        impl_.reset();
        if (preference_==Acceleration::Automatic) {
            preference_=Acceleration::Software;
            auto result=encode(source,quality,true,error);
            if (impl_) {
                impl_->stats.fallback=QString::fromUtf8(e.what());
                impl_->stats.rateRetries+=retries;
            } else if (!error.isEmpty()) error=QString::fromUtf8(e.what())+QStringLiteral(" / software: ")+error;
            return result;
        }
        error=QString::fromUtf8(e.what()); return {};
    }
}
struct Decoder::Impl {
    VTDecompressionSessionRef session=nullptr;
    Owned<CMVideoFormatDescriptionRef> format;
    QByteArray sps,pps;
    QVideoFrame output;
    bool hardware=false;
    QSize size;
    QString error;
    ~Impl() { if (session) { VTDecompressionSessionInvalidate(session); CFRelease(session); } }
    static void decoded(void* context,void*,OSStatus status,VTDecodeInfoFlags,CVImageBufferRef pixels,CMTime,CMTime) noexcept {
        auto& state=*static_cast<Impl*>(context);
        try {
            check(status,"Decode webcam frame"); if (!pixels) return;
            if (CVPixelBufferGetPlaneCount(pixels)!=2 || CVPixelBufferGetWidth(pixels)!=size_t(state.size.width()) ||
                CVPixelBufferGetHeight(pixels)!=size_t(state.size.height())) throw std::runtime_error("Unexpected decoded NV12 layout");
            QVideoFrameFormat format(state.size,QVideoFrameFormat::Format_NV12);
            format.setColorRange(QVideoFrameFormat::ColorRange_Video);
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
            state.output=QVideoFrame(std::make_unique<DecodedPixels>(pixels,format));
#else
            QVideoFrame image(format);
            if (!image.map(QVideoFrame::WriteOnly)) throw std::runtime_error("Allocate decoded pixels");
            check(CVPixelBufferLockBaseAddress(pixels,kCVPixelBufferLock_ReadOnly),"Lock decoded pixels");
            for (int plane=0;plane<2;++plane) {
                const auto* src=static_cast<const uchar*>(CVPixelBufferGetBaseAddressOfPlane(pixels,plane));
                const auto pitch=CVPixelBufferGetBytesPerRowOfPlane(pixels,plane);
                for (int y=0;y<(state.size.height()>>plane);++y)
                    std::memcpy(image.bits(plane)+y*image.bytesPerLine(plane),src+y*pitch,state.size.width());
            }
            check(CVPixelBufferUnlockBaseAddress(pixels,kCVPixelBufferLock_ReadOnly),"Unlock decoded pixels");
            image.unmap(); state.output=std::move(image);
#endif
        } catch (const std::exception& e) { state.error=QString::fromUtf8(e.what()); }
        catch (...) { state.error=QStringLiteral("H264 decode callback failed"); }
    }
    void configure(Quality quality,Acceleration mode) {
        if (session) { VTDecompressionSessionInvalidate(session); CFRelease(session); session=nullptr; }
        format.reset(); const std::uint8_t* parameters[]={reinterpret_cast<const std::uint8_t*>(sps.constData()),reinterpret_cast<const std::uint8_t*>(pps.constData())};
        const std::size_t sizes[]={static_cast<std::size_t>(sps.size()),static_cast<std::size_t>(pps.size())};
        check(CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault,2,parameters,sizes,4,&format.value),"Configure received H264");
        const auto dimensions=CMVideoFormatDescriptionGetDimensions(format.value); const auto expected=resolution(quality);
        if (dimensions.width!=expected.width() || dimensions.height!=expected.height()) throw std::runtime_error("Received H264 dimensions do not match selected quality");
        size=expected;
        int nv12=kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange; Owned<CFNumberRef> pixelType; pixelType.value=CFNumberCreate(kCFAllocatorDefault,kCFNumberIntType,&nv12);
        const void* key=kCVPixelBufferPixelFormatTypeKey; const void* value=pixelType.value; Owned<CFDictionaryRef> attributes;
        attributes.value=CFDictionaryCreate(kCFAllocatorDefault,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        VTDecompressionOutputCallbackRecord callback{decoded,this};
        Owned<CFDictionaryRef> spec;
        specification(spec,kVTVideoDecoderSpecification_EnableHardwareAcceleratedVideoDecoder,mode);
        check(VTDecompressionSessionCreate(kCFAllocatorDefault,format.value,spec.value,attributes.value,&callback,&session),"Open H264 decoder");
        hardware=usingHardware(session,kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder);
    }
};
Decoder::Decoder(Acceleration mode) : preference_(mode) {}
bool Decoder::hardware() const { return impl_ && impl_->hardware; }
Decoder::~Decoder()=default;
QVideoFrame Decoder::decode(const Frame& frame,QString& error) {
    error.clear();
    try {
        if (!impl_) impl_=std::make_unique<Impl>(); auto& state=*impl_;
        QByteArray data;
        data.reserve(frame.bytes.size());
        const auto oldSps=state.sps,oldPps=state.pps;
        for (const auto& nal : nals(frame.bytes)) {
            const auto type=static_cast<quint8>(nal[0])&31;
            if (type==7) { state.sps=nal.toByteArray(); continue; }
            if (type==8) { state.pps=nal.toByteArray(); continue; }
            char prefix[4]; qToBigEndian(static_cast<quint32>(nal.size()),prefix); data.append(prefix,4); data.append(nal);
        }
        if (state.sps.isEmpty() || state.pps.isEmpty()) throw std::runtime_error("Waiting for H264 parameters");
        if (!state.session || state.sps!=oldSps || state.pps!=oldPps || state.size!=resolution(frame.quality))
            state.configure(frame.quality,preference_);
        state.output={}; state.error.clear();
        Owned<CMBlockBufferRef> block;
        check(CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault,nullptr,data.size(),kCFAllocatorDefault,nullptr,0,data.size(),0,&block.value),"Allocate H264 input");
        check(CMBlockBufferReplaceDataBytes(data.constData(),block.value,0,data.size()),"Copy H264 input");
        Owned<CMSampleBufferRef> sample; const std::size_t size=data.size();
        check(CMSampleBufferCreateReady(kCFAllocatorDefault,block.value,state.format.value,1,0,nullptr,1,&size,&sample.value),"Create H264 sample");
        check(VTDecompressionSessionDecodeFrame(state.session,sample.value,0,nullptr,nullptr),"Submit received video");
        // Flags are zero, so VideoToolbox has already called decoded() on return.
        if (!state.error.isEmpty()) throw std::runtime_error(state.error.toStdString());
        return state.output;
    } catch (const std::exception& e) {
        impl_.reset();
        if (preference_==Acceleration::Automatic) {
            preference_=Acceleration::Software; fallback_=QString::fromUtf8(e.what());
            if (frame.keyframe) return decode(frame,error);
        }
        error=QString::fromUtf8(e.what()); return {};
    }
}
} // namespace jam2::video
