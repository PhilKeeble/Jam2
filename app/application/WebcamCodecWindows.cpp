#include "WebcamCodec.hpp"
#include <Windows.h>
#include <d3d11.h>
#include <d3d10.h>
#include <array>
#include <QElapsedTimer>
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
#include <QAbstractVideoBuffer>
#endif
#include <cmath>
#include <mutex>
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
    Foundation() { check(com,"Initialize webcam COM"); const auto hr=MFStartup(MF_VERSION,MFSTARTUP_LITE);
        if (FAILED(hr)) { CoUninitialize(); check(hr,"Start Media Foundation"); }
        started=true; }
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
// Fill the final Media Foundation buffer directly, including for camera
// formats that require conversion. A retry can share the same input pixels.
template<class Fill>
ComPtr<IMFMediaBuffer> filledBuffer(DWORD size,Fill fill) {
    ComPtr<IMFMediaBuffer> buffer;
    check(MFCreateMemoryBuffer(size,&buffer),"Allocate video buffer");
    BYTE* target=nullptr;
    check(buffer->Lock(&target,nullptr,nullptr),"Lock video input");
    try { fill(target); }
    catch (...) { buffer->Unlock(); throw; }
    check(buffer->Unlock(),"Unlock video input");
    check(buffer->SetCurrentLength(size),"Set video input length");
    return buffer;
}
ComPtr<IMFSample> sample(const ComPtr<IMFMediaBuffer>& buffer,LONGLONG time) {
    ComPtr<IMFSample> result;
    check(MFCreateSample(&result),"Create video sample");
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
        check(MFCreateMemoryBuffer(info.cbSize ? info.cbSize : 4*1024*1024,&buffer),"Allocate output buffer");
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
void nv12(const QVideoFrame& source,QSize size,uchar* y,bool& direct) {
    const int w=size.width(),h=size.height();
    auto* uv=y+w*h;
    direct=copyNv12(source,size,y,w,uv,w);
    if (direct) return;
    auto image=source.toImage();
    if (image.isNull()) throw std::runtime_error("Unable to read camera pixels");
    if (image.size()!=size) image=image.scaled(size,Qt::IgnoreAspectRatio,Qt::FastTransformation);
    if (image.format()!=QImage::Format_RGB32 && image.format()!=QImage::Format_ARGB32)
        image=image.convertToFormat(QImage::Format_RGB32);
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
}
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
// Own the decoder readback in Qt, without retaining a decoder surface across
// threads. Coded height can exceed visible height (e.g. 1088 for 1080p).
class Nv12Buffer final : public QAbstractVideoBuffer {
    QByteArray pixels_;
    QVideoFrameFormat format_;
    int stride_,uvOffset_;
public:
    Nv12Buffer(QByteArray pixels,QVideoFrameFormat format,int stride,int uvOffset)
        : pixels_(std::move(pixels)),format_(format),stride_(stride),uvOffset_(uvOffset) {}
    QVideoFrameFormat format() const override { return format_; }
    MapData map(QVideoFrame::MapMode) override {
        MapData data;
        data.planeCount=2;
        data.data[0]=reinterpret_cast<uchar*>(pixels_.data());
        data.data[1]=data.data[0]+uvOffset_;
        data.bytesPerLine[0]=data.bytesPerLine[1]=stride_;
        data.dataSize[0]=stride_*format_.frameHeight();
        data.dataSize[1]=data.dataSize[0]/2;
        return data;
    }
};
#endif
struct Activations {
    IMFActivate** list=nullptr;
    UINT32 count=0;
    ~Activations() {
        for (UINT32 i=0;i<count;++i) list[i]->Release();
        CoTaskMemFree(list);
    }
};
struct HardwareEncoder {
    ComPtr<IMFActivate> activation;
    ComPtr<IMFMediaEventGenerator> events;
    unsigned credits=0;
    ~HardwareEncoder() { if (activation) activation->ShutdownObject(); }
    bool more=false;
    void open(ComPtr<IMFTransform>& transform,UINT32& candidate) {
        MFT_REGISTER_TYPE_INFO input{MFMediaType_Video,MFVideoFormat_NV12},output{MFMediaType_Video,MFVideoFormat_H264};
        Activations available;
        check(MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,MFT_ENUM_FLAG_HARDWARE|MFT_ENUM_FLAG_SORTANDFILTER,
            &input,&output,&available.list,&available.count),"Enumerate hardware H264 encoders");
        while (candidate<available.count) {
            const auto i=candidate++;
            more=candidate<available.count;
            if (FAILED(available.list[i]->ActivateObject(IID_PPV_ARGS(&transform)))) continue;
            activation=available.list[i];
            ComPtr<IMFAttributes> attributes;
            check(transform->GetAttributes(&attributes),"Read encoder capabilities");
            check(attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK,TRUE),"Enable hardware encoder events");
            check(transform.As(&events),"Open encoder event queue");
            return;
        }
        throw std::runtime_error("No hardware H264 encoder available");
    }
    void wait(bool input) {
        if (input && credits) { --credits; return; }
        QElapsedTimer timer; timer.start();
        while (timer.elapsed()<100) {
            ComPtr<IMFMediaEvent> event;
            const auto result=events->GetEvent(MF_EVENT_FLAG_NO_WAIT,&event);
            if (result==MF_E_NO_EVENTS_AVAILABLE) { Sleep(1); continue; }
            check(result,"Read hardware encoder event");
            HRESULT status; check(event->GetStatus(&status),"Read hardware encoder status");
            check(status,"Hardware encoding failed");
            MediaEventType type; check(event->GetType(&type),"Read encoder event type");
            if (type==METransformNeedInput) {
                if (input) return;
                ++credits;
            } else if (type==METransformHaveOutput && !input) return;
        }
        throw std::runtime_error("Hardware encoder exceeded its 100 ms latency budget");
    }
};
} // namespace
struct Encoder::Impl {
    Foundation foundation;
    ComPtr<IMFTransform> transform;
    Quality quality=Quality::P720;
    quint64 count=0;
    QByteArray parameters;
    Encoder::Stats stats;
    std::unique_ptr<HardwareEncoder> hardware;
    UINT32 candidate=0;
    std::array<int,3> learnedQp{};
    void configure(Quality value) {
        hardware.reset(); transform.Reset(); quality=value; count=0;
        if (stats.hardware) {
            hardware=std::make_unique<HardwareEncoder>();
            hardware->open(transform,candidate);
        } else check(CoCreateInstance(CLSID_CMSH264EncoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&transform)),"Open H264 encoder");
        property(transform.Get(),CODECAPI_AVLowLatencyMode,1,true);
        property(transform.Get(),CODECAPI_AVEncMPVGOPSize,keyframeInterval(value));
        property(transform.Get(),CODECAPI_AVEncMPVDefaultBPictureCount,0);
        if (!hardware) {
            property(transform.Get(),CODECAPI_AVEncNumWorkerThreads,1);
            check(property(transform.Get(),CODECAPI_AVEncVideoMinQP,stats.minimumQp),"Set H264 minimum quantizer");
        } else {
            property(transform.Get(),CODECAPI_AVEncCommonRateControlMode,eAVEncCommonRateControlMode_CBR);
            property(transform.Get(),CODECAPI_AVEncCommonLowLatency,1,true);
            property(transform.Get(),CODECAPI_AVEncCommonMeanBitRate,encoderBitrate(value));
            property(transform.Get(),CODECAPI_AVEncCommonBufferSize,encoderBufferBytes(value));
        }
        auto out=mediaType(MFVideoFormat_H264,resolution(value),encoderBitrate(value));
        check(transform->SetOutputType(0,out.Get(),0),"Set H264 output");
        auto in=mediaType(MFVideoFormat_NV12,resolution(value)); check(transform->SetInputType(0,in.Get(),0),"Set NV12 input");
        // An average bitrate alone allows keyframes larger than the transport's
        // entire frame lifetime. Bound the H.264 HRD buffer in bytes as well.
        if (!hardware) {
            check(property(transform.Get(),CODECAPI_AVEncCommonRateControlMode,eAVEncCommonRateControlMode_CBR),"Set H264 constant bitrate");
            check(property(transform.Get(),CODECAPI_AVEncCommonMeanBitRate,encoderBitrate(value)),"Set H264 target bitrate");
            check(property(transform.Get(),CODECAPI_AVEncCommonBufferSize,encoderBufferBytes(value)),"Bound H264 bitrate burst");
        }
        UINT32 length=0; parameters.clear();
        if (SUCCEEDED(out->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER,&length)) && length) {
            parameters.resize(length); check(out->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER,reinterpret_cast<UINT8*>(parameters.data()),length,nullptr),"Read H264 parameters");
        }
        begin(transform.Get());
    }
};
Encoder::Encoder(Acceleration mode) : preference_(mode) {}
Encoder::~Encoder()=default;
Encoder::Stats Encoder::stats() const { return impl_ ? impl_->stats : Stats{}; }
std::optional<Frame> Encoder::encode(const QVideoFrame& image,Quality quality,bool force,QString& error) {
    error.clear();
    try {
        if (!image.isValid()) return {};
        if (!impl_) {
            impl_=std::make_unique<Impl>();
            impl_->stats.hardware=preference_==Acceleration::Automatic;
        }
        auto& state=*impl_;
        auto& stats=state.stats;
        if (state.quality!=quality) {
            state.candidate=0;
            stats.hardware=preference_==Acceleration::Automatic;
            stats.fallback.clear();
        }
        auto& learned=state.learnedQp[static_cast<int>(quality)];
        QElapsedTimer timer; timer.start();
        const auto size=resolution(quality);
        const auto pixels=filledBuffer(size.width()*size.height()*3/2,[&](BYTE* target) {
            nv12(image,size,target,stats.nativeInput);
        });
        stats.conversionUs=timer.nsecsElapsed()/1000;
        unsigned hardwareRetries=0;
        for (;;) {
            try {
                if (!state.transform || state.quality!=quality) {
                    stats.minimumQp=learned;
                    state.configure(quality);
                }
                const bool key=force || state.count%keyframeInterval(quality)==0;
                if (state.hardware) state.hardware->wait(true);
                if (key) property(state.transform.Get(),CODECAPI_AVEncVideoForceKeyFrame,1);
                auto input=sample(pixels,static_cast<LONGLONG>(state.count++)*10000000/30);
                check(state.transform->ProcessInput(0,input.Get(),0),"Encode webcam frame");
                if (state.hardware) state.hardware->wait(false);
                HRESULT status; auto encoded=output(state.transform.Get(),status);
                if (!state.hardware && status==MF_E_TRANSFORM_NEED_MORE_INPUT) return {};
                check(status,"Get H264 frame");
                if (!encoded) throw std::runtime_error("Empty H264 sample");
                UINT32 clean=0; encoded->GetUINT32(MFSampleExtension_CleanPoint,&clean);
                Frame frame{bytes(encoded.Get()),quality,clean!=0};
                if (key && !frame.keyframe && state.hardware) throw std::runtime_error("Hardware encoder did not supply a keyframe");
                if (frame.keyframe && !state.parameters.isEmpty()) frame.bytes.prepend(state.parameters);
                const auto budget=encoderBufferBytes(quality);
                if (frame.bytes.size()<=budget) return frame;
                if (state.hardware) {
                    // Keep the driver's rate controller warm. The replacement
                    // must be an IDR since the previous picture was never sent.
                    if (++hardwareRetries>2) throw std::runtime_error(
                        QStringLiteral("Hardware H264 burst exceeds video budget (%1 bytes)").arg(frame.bytes.size()).toStdString());
                    ++stats.rateRetries;
                    force=true;
                    continue;
                }
                if (stats.minimumQp==51) throw std::runtime_error("H264 picture exceeds video budget at QP 51");
                // Estimate the quantizer change from the measured overshoot, then
                // reuse the result when returning to this resolution.
                UINT64 actual=0; encoded->GetUINT64(MFSampleExtension_VideoEncodeQP,&actual);
                const int delta=std::max(4,int(std::ceil(6*std::log2(double(frame.bytes.size())/budget))));
                learned=std::min(51,std::max({30,stats.minimumQp+4,int(std::min<UINT64>(actual,51))+delta}));
                ++stats.rateRetries;
            } catch (const std::exception& e) {
                if (!stats.hardware) throw;
                // Hybrid laptops can expose several H.264 drivers. Try the
                // next one if activation, format negotiation or encoding failed.
                stats.hardware=state.hardware && state.hardware->more;
                stats.fallback=QString::fromUtf8(e.what());
                hardwareRetries=0;
                state.hardware.reset();
            }
            state.transform.Reset(); force=true;
        }
    } catch (const std::exception& e) { error=QString::fromUtf8(e.what()); impl_.reset(); return {}; }
}
struct Decoder::Impl {
    Foundation foundation;
    ComPtr<IMFTransform> transform;
    Quality quality=Quality::P720;
    ComPtr<IMFDXGIDeviceManager> manager;
    bool accelerated=false;
    struct VideoDevice {
        ComPtr<ID3D11Device> device;
        VideoDevice() {
            check(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                nullptr,0,D3D11_SDK_VERSION,&device,nullptr,nullptr),"Open D3D11 video device");
            ComPtr<ID3D10Multithread> protection;
            check(device.As(&protection),"Protect D3D11 device");
            protection->SetMultithreadProtected(TRUE);
        }
    };
    std::shared_ptr<VideoDevice> gpuDevice;
    void enableGpu() {
        // One protected device for concurrent decoders. Each MFT has its own
        // manager, and the last departing stream releases the shared device.
        static std::mutex mutex;
        static std::weak_ptr<VideoDevice> active;
        {
            std::lock_guard lock(mutex);
            gpuDevice=active.lock();
            if (!gpuDevice) { gpuDevice=std::make_shared<VideoDevice>(); active=gpuDevice; }
        }
        UINT token=0;
        check(MFCreateDXGIDeviceManager(&token,&manager),"Create video device manager");
        check(manager->ResetDevice(gpuDevice->device.Get(),token),"Register video device");
        check(transform->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER,reinterpret_cast<ULONG_PTR>(manager.Get())),"Enable D3D11 decoding");
    }
    void outputType() {
        for (DWORD index=0;;++index) {
            ComPtr<IMFMediaType> candidate;
            check(transform->GetOutputAvailableType(0,index,&candidate),"Find decoded video format");
            GUID subtype; check(candidate->GetGUID(MF_MT_SUBTYPE,&subtype),"Read decoded video format");
            if (subtype==MFVideoFormat_NV12) { check(transform->SetOutputType(0,candidate.Get(),0),"Set decoded NV12"); return; }
        }
    }
    void configure(Quality value,bool gpu) {
        transform.Reset(); manager.Reset(); quality=value; accelerated=false;
        check(CoCreateInstance(CLSID_CMSH264DecoderMFT,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&transform)),"Open H264 decoder");
        if (gpu) enableGpu();
        property(transform.Get(),CODECAPI_AVLowLatencyMode,1); // The Microsoft H264 decoder requires VT_UI4.
        property(transform.Get(),CODECAPI_AVDecVideoMaxCodedWidth,1920);
        property(transform.Get(),CODECAPI_AVDecVideoMaxCodedHeight,1088);
        auto in=mediaType(MFVideoFormat_H264,resolution(value)); check(transform->SetInputType(0,in.Get(),0),"Set H264 input");
        outputType(); begin(transform.Get());
    }
    QVideoFrame pixels(IMFSample* sample) {
        const QSize size=resolution(quality);
        ComPtr<IMFMediaType> type;
        check(transform->GetOutputCurrentType(0,&type),"Get decoded dimensions");
        UINT32 width=0,height=0;
        check(MFGetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,&width,&height),"Get decoded frame size");
        if (width<unsigned(size.width()) || width>unsigned(size.width()+31) ||
            height<unsigned(size.height()) || height>unsigned(size.height()+31))
            throw std::runtime_error("Unexpected decoded NV12 dimensions");
        ComPtr<IMFMediaBuffer> buffer;
        check(sample->GetBufferByIndex(0,&buffer),"Read decoded video buffer");
        ComPtr<IMFDXGIBuffer> surface;
        accelerated=manager && SUCCEEDED(buffer.As(&surface));
        ComPtr<IMF2DBuffer> plane;
        QByteArray storage;
        unsigned stride=width;
        if (SUCCEEDED(buffer.As(&plane))) {
            DWORD length=0;
            check(plane->GetContiguousLength(&length),"Read NV12 surface size");
            if (length>8*1024*1024) throw std::runtime_error("Invalid NV12 surface size");
            storage.resize(length);
            check(plane->ContiguousCopyTo(reinterpret_cast<BYTE*>(storage.data()),length),"Map NV12 surface");
        } else {
            storage=bytes(sample);
            type->GetUINT32(MF_MT_DEFAULT_STRIDE,&stride);
        }
        if (stride<unsigned(size.width()) || stride>8192 || storage.size()<stride*size.height()*3/2)
            throw std::runtime_error("Invalid NV12 storage");
        const auto uvOffset=stride*(storage.size()*2/(3*stride));
        QVideoFrameFormat format(size,QVideoFrameFormat::Format_NV12);
        format.setColorRange(QVideoFrameFormat::ColorRange_Video);
        format.setColorSpace(QVideoFrameFormat::ColorSpace_BT601);
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
        return QVideoFrame(std::make_unique<Nv12Buffer>(std::move(storage),format,int(stride),int(uvOffset)));
#else
        const auto* y=reinterpret_cast<const uchar*>(storage.constData());
        const auto* uv=y+uvOffset;
        QVideoFrame result(format);
        if (!result.map(QVideoFrame::WriteOnly)) throw std::runtime_error("Allocate NV12 display frame");
        for (int i=0;i<size.height();++i) std::memcpy(result.bits(0)+i*result.bytesPerLine(0),y+i*stride,size.width());
        for (int i=0;i<size.height()/2;++i) std::memcpy(result.bits(1)+i*result.bytesPerLine(1),uv+i*stride,size.width());
        result.unmap();
        return result;
#endif
    }
};
Decoder::Decoder(Acceleration mode) : preference_(mode) {}
Decoder::~Decoder()=default;
bool Decoder::hardware() const { return impl_ && impl_->accelerated; }
QVideoFrame Decoder::decode(const Frame& frame,QString& error) {
    error.clear();
    for (;;) {
        const bool gpu=preference_==Acceleration::Automatic;
        try {
            if (!impl_) impl_=std::make_unique<Impl>();
            auto& state=*impl_;
            if (!state.transform || state.quality!=frame.quality) state.configure(frame.quality,gpu);
            auto compressed=filledBuffer(static_cast<DWORD>(frame.bytes.size()),[&](BYTE* target) {
                std::memcpy(target,frame.bytes.constData(),frame.bytes.size());
            });
            auto input=sample(compressed,static_cast<LONGLONG>(frame.sequence)*10000000/30);
            check(state.transform->ProcessInput(0,input.Get(),0),"Decode webcam frame");
            HRESULT status; auto decoded=output(state.transform.Get(),status);
            if (status==MF_E_TRANSFORM_STREAM_CHANGE) { state.outputType(); decoded=output(state.transform.Get(),status); }
            if (status==MF_E_TRANSFORM_NEED_MORE_INPUT && !gpu) return {};
            check(status,"Get decoded webcam frame");
            if (!decoded) throw std::runtime_error("Empty decoded webcam sample");
            return state.pixels(decoded.Get());
        } catch (const std::exception& e) {
            impl_.reset();
            if (gpu) {
                preference_=Acceleration::Software; fallback_=QString::fromUtf8(e.what());
                if (frame.keyframe) continue;
            }
            error=QString::fromUtf8(e.what()); return {};
        }
    }
}
} // namespace jam2::video
