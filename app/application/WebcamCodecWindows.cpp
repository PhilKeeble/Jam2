#include "WebcamCodec.hpp"
#include <Windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
#include <algorithm>
#include <stdexcept>

namespace jam2::video {
namespace {
using Microsoft::WRL::ComPtr;
void check(HRESULT hr,const char* operation) {
    if (FAILED(hr)) throw std::runtime_error(QStringLiteral("%1 (0x%2)").arg(QString::fromLatin1(operation)).arg(static_cast<quint32>(hr),8,16,QLatin1Char('0')).toStdString());
}
struct Foundation {
    HRESULT com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    bool started=false;
    Foundation() { check(com,"Initialize webcam COM"); check(MFStartup(MF_VERSION,MFSTARTUP_LITE),"Start Media Foundation"); started=true; }
    ~Foundation() { if (started) MFShutdown(); if (SUCCEEDED(com)) CoUninitialize(); }
};
ComPtr<IMFMediaType> mediaType(GUID subtype,QSize size,int bits=0) {
    ComPtr<IMFMediaType> type; check(MFCreateMediaType(&type),"Create video type");
    check(type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video),"Set video major type");
    check(type->SetGUID(MF_MT_SUBTYPE,subtype),"Set video subtype");
    check(MFSetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,size.width(),size.height()),"Set video size");
    check(MFSetAttributeRatio(type.Get(),MF_MT_FRAME_RATE,30,1),"Set video frame rate");
    check(MFSetAttributeRatio(type.Get(),MF_MT_PIXEL_ASPECT_RATIO,1,1),"Set pixel ratio");
    check(type->SetUINT32(MF_MT_INTERLACE_MODE,MFVideoInterlace_Progressive),"Set progressive video");
    if (bits) { check(type->SetUINT32(MF_MT_AVG_BITRATE,bits),"Set video bitrate"); check(type->SetUINT32(MF_MT_MPEG2_PROFILE,66),"Set H264 baseline"); }
    return type;
}
HRESULT property(IMFTransform* transform,const GUID& key,ULONG value,bool boolean=false) {
    ComPtr<ICodecAPI> codec;
    const auto queried=transform->QueryInterface(IID_PPV_ARGS(&codec));
    if (FAILED(queried)) return queried;
    VARIANT v; VariantInit(&v); v.vt=boolean ? VT_BOOL : VT_UI4;
    if (boolean) v.boolVal=value ? VARIANT_TRUE : VARIANT_FALSE; else v.ulVal=value;
    // Optional driver tuning: unsupported properties retain the codec's defaults.
    return codec->SetValue(&key,&v);
}
void begin(IMFTransform* transform) {
    check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING,0),"Begin webcam stream");
    check(transform->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM,0),"Start webcam stream");
}
ComPtr<IMFSample> sample(const QByteArray& data,LONGLONG time) {
    ComPtr<IMFSample> result; ComPtr<IMFMediaBuffer> buffer;
    check(MFCreateSample(&result),"Create video sample");
    check(MFCreateMemoryBuffer(static_cast<DWORD>(data.size()),&buffer),"Allocate video buffer");
    BYTE* target=nullptr; check(buffer->Lock(&target,nullptr,nullptr),"Lock video input");
    std::copy(data.begin(),data.end(),target); check(buffer->Unlock(),"Unlock video input");
    check(buffer->SetCurrentLength(static_cast<DWORD>(data.size())),"Set video input length");
    check(result->AddBuffer(buffer.Get()),"Attach video input");
    check(result->SetSampleTime(time),"Set video time"); check(result->SetSampleDuration(10000000/30),"Set video duration");
    return result;
}
ComPtr<IMFSample> output(IMFTransform* transform,HRESULT& status) {
    MFT_OUTPUT_STREAM_INFO info{}; check(transform->GetOutputStreamInfo(0,&info),"Get video output requirements");
    ComPtr<IMFSample> supplied;
    if (!(info.dwFlags&MFT_OUTPUT_STREAM_PROVIDES_SAMPLES)) {
        ComPtr<IMFMediaBuffer> buffer;
        check(MFCreateSample(&supplied),"Create output sample");
        check(MFCreateMemoryBuffer(std::max<DWORD>(info.cbSize,4*1024*1024),&buffer),"Allocate output buffer");
        check(supplied->AddBuffer(buffer.Get()),"Attach output buffer");
    }
    MFT_OUTPUT_DATA_BUFFER out{}; out.pSample=supplied.Get(); DWORD flags=0;
    status=transform->ProcessOutput(0,1,&out,&flags);
    if (out.pEvents) out.pEvents->Release();
    if (FAILED(status)) return {};
    if (out.pSample==supplied.Get()) return supplied;
    ComPtr<IMFSample> result; result.Attach(out.pSample); return result;
}
QByteArray bytes(IMFSample* value) {
    ComPtr<IMFMediaBuffer> buffer; check(value->ConvertToContiguousBuffer(&buffer),"Read encoded video");
    BYTE* data=nullptr; DWORD length=0; check(buffer->Lock(&data,nullptr,&length),"Lock video output");
    const QByteArray result(reinterpret_cast<const char*>(data),length); check(buffer->Unlock(),"Unlock video output"); return result;
}
int clamp(int value) { return std::clamp(value,0,255); }
QByteArray nv12(const QImage& source,QSize size) {
    const QImage image=source.scaled(size,Qt::IgnoreAspectRatio,Qt::FastTransformation).convertToFormat(QImage::Format_RGB32);
    const int w=size.width(),h=size.height(); QByteArray result(w*h*3/2,Qt::Uninitialized);
    auto* y=reinterpret_cast<uchar*>(result.data()); auto* uv=y+w*h;
    for (int row=0;row<h;++row) {
        const auto* pixels=reinterpret_cast<const QRgb*>(image.constScanLine(row));
        for (int col=0;col<w;++col) {
            const auto pixel=pixels[col]; y[row*w+col]=static_cast<uchar>(((66*qRed(pixel)+129*qGreen(pixel)+25*qBlue(pixel)+128)>>8)+16);
        }
    }
    for (int row=0;row<h;row+=2) for (int col=0;col<w;col+=2) {
        int r=0,g=0,b=0;
        for (int dy=0;dy<2;++dy) { const auto* pixels=reinterpret_cast<const QRgb*>(image.constScanLine(row+dy));
            for (int dx=0;dx<2;++dx) { const auto pixel=pixels[col+dx]; r+=qRed(pixel);g+=qGreen(pixel);b+=qBlue(pixel); } }
        r/=4;g/=4;b/=4; const int at=(row/2)*w+col;
        uv[at]=static_cast<uchar>(clamp(((-38*r-74*g+112*b+128)>>8)+128));
        uv[at+1]=static_cast<uchar>(clamp(((112*r-94*g-18*b+128)>>8)+128));
    }
    return result;
}
} // namespace
struct Encoder::Impl {
    Foundation foundation;
    ComPtr<IMFTransform> transform;
    Quality quality=Quality::P720;
    quint64 count=0;
    QByteArray parameters;
    Encoder::Stats stats;
    void configure(Quality value) {
        transform.Reset(); quality=value; count=0;
        check(CoCreateInstance(CLSID_CMSH264EncoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&transform)),"Open H264 encoder");
        property(transform.Get(),CODECAPI_AVLowLatencyMode,1,true);
        property(transform.Get(),CODECAPI_AVEncMPVGOPSize,30);
        property(transform.Get(),CODECAPI_AVEncMPVDefaultBPictureCount,0);
        property(transform.Get(),CODECAPI_AVEncNumWorkerThreads,1);
        check(property(transform.Get(),CODECAPI_AVEncVideoMinQP,stats.minimumQp),"Set H264 minimum quantizer");
        auto out=mediaType(MFVideoFormat_H264,resolution(value),encoderBitrate(value));
        check(transform->SetOutputType(0,out.Get(),0),"Set H264 output");
        auto in=mediaType(MFVideoFormat_NV12,resolution(value)); check(transform->SetInputType(0,in.Get(),0),"Set NV12 input");
        // An average bitrate alone allows keyframes larger than the transport's
        // entire frame lifetime. Bound the H.264 HRD buffer in bytes as well.
        check(property(transform.Get(),CODECAPI_AVEncCommonRateControlMode,eAVEncCommonRateControlMode_CBR),"Set H264 constant bitrate");
        check(property(transform.Get(),CODECAPI_AVEncCommonMeanBitRate,encoderBitrate(value)),"Set H264 target bitrate");
        check(property(transform.Get(),CODECAPI_AVEncCommonBufferSize,encoderBufferBytes(value)),"Bound H264 bitrate burst");
        UINT32 length=0; parameters.clear();
        if (SUCCEEDED(out->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER,&length)) && length) {
            parameters.resize(length); check(out->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER,reinterpret_cast<UINT8*>(parameters.data()),length,nullptr),"Read H264 parameters");
        }
        begin(transform.Get());
    }
};
Encoder::Encoder()=default;
Encoder::~Encoder()=default;
Encoder::Stats Encoder::stats() const { return impl_ ? impl_->stats : Stats{}; }
std::optional<Frame> Encoder::encode(const QImage& image,Quality quality,bool force,QString& error) {
    error.clear();
    try {
        if (image.isNull()) return {};
        if (!impl_) impl_=std::make_unique<Impl>();
        if (!impl_->transform || impl_->quality!=quality) { impl_->stats.minimumQp=0; impl_->configure(quality); }
        auto& state=*impl_;
        const auto pixels=nv12(image,resolution(quality));
        QString attempts;
        for (int attempt=0;attempt<8;++attempt) {
            const bool key=force || state.count%30==0;
            const auto minimumQp=state.stats.minimumQp;
            if (key) property(state.transform.Get(),CODECAPI_AVEncVideoForceKeyFrame,1);
            auto input=sample(pixels,static_cast<LONGLONG>(state.count++)*10000000/30);
            check(state.transform->ProcessInput(0,input.Get(),0),"Encode webcam frame");
            HRESULT status; auto encoded=output(state.transform.Get(),status);
            if (status==MF_E_TRANSFORM_NEED_MORE_INPUT) return {};
            check(status,"Get H264 frame");
            UINT32 clean=0; encoded->GetUINT32(MFSampleExtension_CleanPoint,&clean);
            Frame frame{bytes(encoded.Get()),quality,clean!=0};
            if (frame.keyframe && !state.parameters.isEmpty()) frame.bytes.prepend(state.parameters);
            if (frame.bytes.size()<=encoderBufferBytes(quality)) return frame;
            UINT64 actualQp=0; encoded->GetUINT64(MFSampleExtension_VideoEncodeQP,&actualQp);
            attempts+=QStringLiteral(" min_qp=%1 actual_qp=%2 bytes=%3;").arg(minimumQp).arg(actualQp).arg(frame.bytes.size());
            // The inbox CBR encoder may overshoot its HRD setting on detailed
            // intra pictures. Retry this raw picture as a stronger-compressed
            // keyframe before any dependent picture can leave the encoder.
            if (minimumQp>=51) break;
            ++state.stats.rateRetries;
            state.stats.minimumQp=std::min(51,std::max({28,minimumQp+4,state.stats.minimumQp}));
            state.configure(quality); force=true;
        }
        throw std::runtime_error((QStringLiteral("H264 picture cannot fit the configured video burst budget:")+attempts).toStdString());
    } catch (const std::exception& e) { error=QString::fromUtf8(e.what()); impl_.reset(); return {}; }
}
struct Decoder::Impl {
    Foundation foundation;
    ComPtr<IMFTransform> transform;
    Quality quality=Quality::P720;
    void outputType() {
        for (DWORD index=0;;++index) {
            ComPtr<IMFMediaType> candidate;
            check(transform->GetOutputAvailableType(0,index,&candidate),"Find decoded video format");
            GUID subtype; check(candidate->GetGUID(MF_MT_SUBTYPE,&subtype),"Read decoded video format");
            if (subtype==MFVideoFormat_NV12) { check(transform->SetOutputType(0,candidate.Get(),0),"Set decoded NV12"); return; }
        }
    }
    void configure(Quality value) {
        transform.Reset(); quality=value;
        check(CoCreateInstance(CLSID_CMSH264DecoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&transform)),"Open H264 decoder");
        property(transform.Get(),CODECAPI_AVLowLatencyMode,1); // The Microsoft H264 decoder requires VT_UI4.
        property(transform.Get(),CODECAPI_AVDecVideoMaxCodedWidth,1920);
        property(transform.Get(),CODECAPI_AVDecVideoMaxCodedHeight,1088);
        auto in=mediaType(MFVideoFormat_H264,resolution(value)); check(transform->SetInputType(0,in.Get(),0),"Set H264 input");
        outputType(); begin(transform.Get());
    }
};
Decoder::Decoder()=default;
Decoder::~Decoder()=default;
QImage Decoder::decode(const Frame& frame,QString& error) {
    error.clear();
    try {
        if (!impl_) impl_=std::make_unique<Impl>();
        if (!impl_->transform || impl_->quality!=frame.quality || frame.keyframe) impl_->configure(frame.quality);
        auto& state=*impl_;
        auto input=sample(frame.bytes,static_cast<LONGLONG>(frame.sequence)*10000000/30);
        check(state.transform->ProcessInput(0,input.Get(),0),"Decode webcam frame");
        HRESULT status; auto decoded=output(state.transform.Get(),status);
        if (status==MF_E_TRANSFORM_STREAM_CHANGE) { state.outputType(); decoded=output(state.transform.Get(),status); }
        if (status==MF_E_TRANSFORM_NEED_MORE_INPUT) return {};
        check(status,"Get decoded webcam frame");
        auto data=bytes(decoded.Get()); const QSize size=resolution(frame.quality); int stride=size.width();
        ComPtr<IMFMediaType> type; check(state.transform->GetOutputCurrentType(0,&type),"Get decoded dimensions");
        UINT32 suppliedStride=0; if (SUCCEEDED(type->GetUINT32(MF_MT_DEFAULT_STRIDE,&suppliedStride))) stride=static_cast<int>(suppliedStride);
        if (stride<size.width() || stride>8192 || data.size()<stride*size.height()*3/2) throw std::runtime_error("Invalid decoded NV12 buffer");
        const auto* y=reinterpret_cast<const uchar*>(data.constData());
        // Media Foundation can pad the storage height to the next 16-pixel boundary.
        const int storageHeight=static_cast<int>(data.size()*2/(3*stride)); const auto* uv=y+stride*storageHeight;
        QImage image(size,QImage::Format_RGB32);
        for (int row=0;row<size.height();++row) {
            auto* pixels=reinterpret_cast<QRgb*>(image.scanLine(row));
            for (int col=0;col<size.width();++col) {
                const int c=y[row*stride+col]-16,at=(row/2)*stride+(col&~1),d=uv[at]-128,e=uv[at+1]-128;
                pixels[col]=qRgb(clamp((298*c+409*e+128)>>8),clamp((298*c-100*d-208*e+128)>>8),clamp((298*c+516*d+128)>>8));
            }
        }
        return image;
    } catch (const std::exception& e) { error=QString::fromUtf8(e.what()); impl_.reset(); return {}; }
}
} // namespace jam2::video
