#include "WebcamCodec.hpp"
#include <VideoToolbox/VideoToolbox.h>
#include <CoreVideo/CoreVideo.h>
#include <QtEndian>
#include <stdexcept>
#include <vector>
#include <cstring>

namespace jam2::video {
namespace {
template<class T> struct Owned {
    T value=nullptr;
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
void limitBurst(VTCompressionSessionRef session,Quality quality) {
    const int bytes=encoderBufferBytes(quality); const double seconds=kEncoderBufferMs/1000.0;
    Owned<CFNumberRef> size,duration;
    size.value=CFNumberCreate(kCFAllocatorDefault,kCFNumberIntType,&bytes);
    duration.value=CFNumberCreate(kCFAllocatorDefault,kCFNumberDoubleType,&seconds);
    if (!size.value || !duration.value) throw std::runtime_error("Unable to allocate video rate limit");
    const void* values[]={size.value,duration.value};
    Owned<CFArrayRef> limits; limits.value=CFArrayCreate(kCFAllocatorDefault,values,2,&kCFTypeArrayCallBacks);
    if (!limits.value) throw std::runtime_error("Unable to allocate video rate limits");
    check(VTSessionSetProperty(session,kVTCompressionPropertyKey_DataRateLimits,limits.value),"Bound H264 bitrate burst");
}
void appendNal(QByteArray& bytes,const void* nal,std::size_t count) {
    bytes.append("\0\0\0\1",4); bytes.append(static_cast<const char*>(nal),count);
}
std::vector<QByteArray> nals(const QByteArray& data) {
    std::vector<QByteArray> result;
    int begin=-1;
    for (int i=0;i+3<data.size();) {
        const bool three=data[i]==0 && data[i+1]==0 && data[i+2]==1;
        const bool four=i+4<=data.size() && data[i]==0 && data[i+1]==0 && data[i+2]==0 && data[i+3]==1;
        if (three || four) {
            if (begin>=0 && i>begin) result.push_back(data.mid(begin,i-begin));
            i+=four ? 4 : 3; begin=i;
        } else ++i;
    }
    if (begin>=0 && begin<data.size()) result.push_back(data.mid(begin));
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
                for (std::size_t i=0;i<count;++i) {
                    check(CMVideoFormatDescriptionGetH264ParameterSetAtIndex(format,i,&parameter,&size,nullptr,nullptr),"Read H264 parameter set");
                    appendNal(frame.bytes,parameter,size);
                }
            }
            auto block=CMSampleBufferGetDataBuffer(sample); const auto length=CMBlockBufferGetDataLength(block);
            QByteArray data(length,Qt::Uninitialized); check(CMBlockBufferCopyDataBytes(block,0,length,data.data()),"Read compressed video");
            for (qsizetype at=0;at+4<=data.size();) {
                const auto size=qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(data.constData()+at)); at+=4;
                if (!size || size>static_cast<quint64>(data.size()-at)) throw std::runtime_error("Invalid H264 NAL size");
                appendNal(frame.bytes,data.constData()+at,size); at+=size;
            }
            state.output=std::move(frame);
        } catch (const std::exception& e) { state.error=QString::fromUtf8(e.what()); }
        catch (...) { state.error=QStringLiteral("H264 encode callback failed"); }
    }
    void configure(Quality value) {
        if (session) { VTCompressionSessionInvalidate(session); CFRelease(session); session=nullptr; }
        quality=value; count=0; const auto size=resolution(value);
        check(VTCompressionSessionCreate(kCFAllocatorDefault,size.width(),size.height(),kCMVideoCodecType_H264,
            nullptr,nullptr,nullptr,encoded,this,&session),"Open H264 encoder");
        check(VTSessionSetProperty(session,kVTCompressionPropertyKey_RealTime,kCFBooleanTrue),"Set realtime video");
        check(VTSessionSetProperty(session,kVTCompressionPropertyKey_AllowFrameReordering,kCFBooleanFalse),"Disable video reordering");
        check(VTSessionSetProperty(session,kVTCompressionPropertyKey_ProfileLevel,kVTProfileLevel_H264_Baseline_AutoLevel),"Set H264 baseline");
        number(session,kVTCompressionPropertyKey_AverageBitRate,encoderBitrate(value));
        limitBurst(session,value);
        number(session,kVTCompressionPropertyKey_MaxKeyFrameInterval,30);
        number(session,kVTCompressionPropertyKey_ExpectedFrameRate,30);
        check(VTCompressionSessionPrepareToEncodeFrames(session),"Prepare video encoder");
    }
};
Encoder::Encoder()=default;
Encoder::~Encoder()=default;
Encoder::Stats Encoder::stats() const { return {}; }
std::optional<Frame> Encoder::encode(const QImage& source,Quality quality,bool force,QString& error) {
    error.clear();
    try {
        if (source.isNull()) return {};
        if (!impl_) impl_=std::make_unique<Impl>();
        auto& state=*impl_; if (!state.session || state.quality!=quality) state.configure(quality);
        state.output.reset(); state.error.clear();
        const auto image=source.scaled(resolution(quality),Qt::IgnoreAspectRatio,Qt::FastTransformation).convertToFormat(QImage::Format_ARGB32);
        Owned<CVPixelBufferRef> pixel;
        check(CVPixelBufferCreate(kCFAllocatorDefault,image.width(),image.height(),kCVPixelFormatType_32BGRA,nullptr,&pixel.value),"Allocate camera pixels");
        check(CVPixelBufferLockBaseAddress(pixel.value,0),"Lock camera pixels");
        const auto stride=CVPixelBufferGetBytesPerRow(pixel.value);
        auto* target=static_cast<char*>(CVPixelBufferGetBaseAddress(pixel.value));
        for (int row=0;row<image.height();++row) std::memcpy(target+row*stride,image.constScanLine(row),image.width()*4);
        check(CVPixelBufferUnlockBaseAddress(pixel.value,0),"Unlock camera pixels");
        Owned<CFDictionaryRef> options;
        if (force || state.count%30==0) {
            const void* key=kVTEncodeFrameOptionKey_ForceKeyFrame; const void* value=kCFBooleanTrue;
            options.value=CFDictionaryCreate(kCFAllocatorDefault,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        }
        check(VTCompressionSessionEncodeFrame(state.session,pixel.value,CMTimeMake(state.count++,30),CMTimeMake(1,30),options.value,nullptr,nullptr),"Submit camera frame");
        check(VTCompressionSessionCompleteFrames(state.session,kCMTimeInvalid),"Complete camera encode");
        if (!state.error.isEmpty()) { error=state.error; return {}; }
        return std::move(state.output);
    } catch (const std::exception& e) { error=QString::fromUtf8(e.what()); impl_.reset(); return {}; }
}
struct Decoder::Impl {
    VTDecompressionSessionRef session=nullptr;
    Owned<CMVideoFormatDescriptionRef> format;
    QByteArray sps,pps;
    QImage output;
    QString error;
    ~Impl() { if (session) { VTDecompressionSessionInvalidate(session); CFRelease(session); } }
    static void decoded(void* context,void*,OSStatus status,VTDecodeInfoFlags,CVImageBufferRef pixels,CMTime,CMTime) noexcept {
        auto& state=*static_cast<Impl*>(context);
        try {
            check(status,"Decode webcam frame"); if (!pixels) return;
            check(CVPixelBufferLockBaseAddress(pixels,kCVPixelBufferLock_ReadOnly),"Lock decoded pixels");
            QImage image(static_cast<const uchar*>(CVPixelBufferGetBaseAddress(pixels)),CVPixelBufferGetWidth(pixels),
                CVPixelBufferGetHeight(pixels),CVPixelBufferGetBytesPerRow(pixels),QImage::Format_ARGB32);
            state.output=image.copy();
            check(CVPixelBufferUnlockBaseAddress(pixels,kCVPixelBufferLock_ReadOnly),"Unlock decoded pixels");
        } catch (const std::exception& e) { state.error=QString::fromUtf8(e.what()); }
        catch (...) { state.error=QStringLiteral("H264 decode callback failed"); }
    }
    void configure(Quality quality) {
        if (session) { VTDecompressionSessionInvalidate(session); CFRelease(session); session=nullptr; }
        format.reset(); const std::uint8_t* parameters[]={reinterpret_cast<const std::uint8_t*>(sps.constData()),reinterpret_cast<const std::uint8_t*>(pps.constData())};
        const std::size_t sizes[]={static_cast<std::size_t>(sps.size()),static_cast<std::size_t>(pps.size())};
        check(CMVideoFormatDescriptionCreateFromH264ParameterSets(kCFAllocatorDefault,2,parameters,sizes,4,&format.value),"Configure received H264");
        const auto dimensions=CMVideoFormatDescriptionGetDimensions(format.value); const auto expected=resolution(quality);
        if (dimensions.width!=expected.width() || dimensions.height!=expected.height()) throw std::runtime_error("Received H264 dimensions do not match selected quality");
        int bgra=kCVPixelFormatType_32BGRA; Owned<CFNumberRef> pixelType; pixelType.value=CFNumberCreate(kCFAllocatorDefault,kCFNumberIntType,&bgra);
        const void* key=kCVPixelBufferPixelFormatTypeKey; const void* value=pixelType.value; Owned<CFDictionaryRef> attributes;
        attributes.value=CFDictionaryCreate(kCFAllocatorDefault,&key,&value,1,&kCFTypeDictionaryKeyCallBacks,&kCFTypeDictionaryValueCallBacks);
        VTDecompressionOutputCallbackRecord callback{decoded,this};
        check(VTDecompressionSessionCreate(kCFAllocatorDefault,format.value,nullptr,attributes.value,&callback,&session),"Open H264 decoder");
    }
};
Decoder::Decoder()=default;
Decoder::~Decoder()=default;
QImage Decoder::decode(const Frame& frame,QString& error) {
    error.clear();
    try {
        if (!impl_) impl_=std::make_unique<Impl>(); auto& state=*impl_;
        QByteArray data;
        for (const auto& nal : nals(frame.bytes)) {
            const auto type=static_cast<quint8>(nal[0])&31;
            if (type==7) { state.sps=nal; continue; }
            if (type==8) { state.pps=nal; continue; }
            char prefix[4]; qToBigEndian(static_cast<quint32>(nal.size()),prefix); data.append(prefix,4); data+=nal;
        }
        if (state.sps.isEmpty() || state.pps.isEmpty()) throw std::runtime_error("Waiting for H264 parameters");
        if (!state.session || frame.keyframe) state.configure(frame.quality); state.output={}; state.error.clear();
        Owned<CMBlockBufferRef> block;
        check(CMBlockBufferCreateWithMemoryBlock(kCFAllocatorDefault,nullptr,data.size(),kCFAllocatorDefault,nullptr,0,data.size(),0,&block.value),"Allocate H264 input");
        check(CMBlockBufferReplaceDataBytes(data.constData(),block.value,0,data.size()),"Copy H264 input");
        Owned<CMSampleBufferRef> sample; const std::size_t size=data.size();
        check(CMSampleBufferCreateReady(kCFAllocatorDefault,block.value,state.format.value,1,0,nullptr,1,&size,&sample.value),"Create H264 sample");
        check(VTDecompressionSessionDecodeFrame(state.session,sample.value,0,nullptr,nullptr),"Submit received video");
        check(VTDecompressionSessionWaitForAsynchronousFrames(state.session),"Complete received video");
        error=state.error; return state.output;
    } catch (const std::exception& e) { error=QString::fromUtf8(e.what()); impl_.reset(); return {}; }
}
} // namespace jam2::video
