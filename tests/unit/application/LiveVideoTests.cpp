#include "LiveVideoChannel.hpp"
#include "WebcamCodec.hpp"
#include "WebcamWorker.hpp"
#include "WebcamCapture.hpp"
#include "WebcamQualityPolicy.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QSet>
#include <QColor>
#include <cmath>
#include <iostream>
#include <future>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <sys/resource.h>
#endif

using namespace jam2::video;
namespace {
void require(bool okay,const char* why) { if (!okay) throw std::runtime_error(why); }
Packet packet(quint64 sequence,int index,int bytes=2600,bool key=true) {
    Packet p{Kind::Frame,Quality::P720,key,7,sequence,static_cast<quint32>(bytes),static_cast<quint16>(index),static_cast<quint16>((bytes+kChunkBytes-1)/kChunkBytes)};
    p.payload=QByteArray(std::min(kChunkBytes,bytes-index*kChunkBytes),static_cast<char>('a'+index)); return p;
}
void orderedFrames() {
    FrameQueue queue;
    const auto frame=[](quint64 sequence,bool key) { return Frame{QByteArray(10,'x'),Quality::P720,key,sequence}; };
    require(!queue.push(frame(1,false)) && queue.takeRefresh(),"new stream accepted a dependent picture before a keyframe");
    for (quint64 sequence=2;sequence<8;++sequence)
        require(queue.push(frame(sequence,sequence==2)),"ordinary ordered burst overflowed its bound");
    require(queue.size()==FrameQueue::kCapacity,"ordered video burst was silently replaced");
    for (quint64 sequence=2;sequence<8;++sequence) {
        const auto output=queue.take();
        require(output && output->sequence==sequence,"encoded reference chain was reordered or overwritten");
    }
    require(!queue.push(frame(9,false)) && queue.takeRefresh(),"sequence gap retained a broken reference chain");
    for (quint64 sequence=10;sequence<16;++sequence) queue.push(frame(sequence,sequence==10));
    require(!queue.push(frame(16,false)) && queue.empty() && queue.dropped()>=7 && queue.takeRefresh(),
        "overloaded video queue exceeded its bound or failed to request recovery");
    require(!queue.push(frame(17,false)) && queue.push(frame(18,true)),"video queue failed to recover at a fresh keyframe");
    require(queue.take()->sequence==18,"recovery retained obsolete video");
    queue.clear(); require(!queue.push(frame(19,false)),"cleared stream reused old H264 references");

    Receiver receiver;
    for (quint64 sequence=1;sequence<=6;++sequence) receiver.receive(packet(sequence,0,100,sequence==1),sequence*100);
    require(receiver.stats.receiveQueueDepth==6 && receiver.stats.queueDrops==0,"receiver discarded a complete reference frame before GUI polling");
    for (quint64 sequence=1;sequence<=6;++sequence) {
        const auto output=receiver.take();
        require(output && output->sequence==sequence,"receiver mailbox skipped a complete reference frame");
    }
    require(receiver.stats.receiveQueueDepth==0,"receiver drain left queued pictures behind");
}
void wire() {
    const QByteArray key(16,'k'); auto raw=encode(packet(1,0),42,99,key);
    const auto view=[&](const QByteArray& bytes) { return std::span(reinterpret_cast<const std::uint8_t*>(bytes.constData()),static_cast<std::size_t>(bytes.size())); };
    require(raw.size()==kHeaderBytes+kTagBytes+kChunkBytes,"fixed video datagram size changed");
    require(bool(decode(view(raw),42,99,7,key)),"authenticated video rejected");
    require(!decode(view(raw),43,99,7,key),"cross-session video accepted");
    require(!decode(view(raw),42,100,7,key),"retired link epoch accepted");
    require(!decode(view(raw),42,99,8,key),"another peer's video accepted");
    raw[75]^=1; require(!decode(view(raw),42,99,7,key),"tampered video accepted");
    auto invalid=packet(2,0); invalid.total=kMaximumFrameBytes+1;
    raw=encode(invalid,42,99,key); require(!decode(view(raw),42,99,7,key),"oversize reassembly accepted");
    raw=encode({Kind::Off,Quality::P720,false,7,4},42,99,key);
    require(bool(decode(view(raw),42,99,7,key)),"camera off rejected");
    raw.append('x'); require(!decode(view(raw),42,99,7,key),"trailing packet bytes accepted");
    const DeliveryReport health{150,Quality::P1080,5010,147,3,142,3,5,2,true};
    raw=encode(healthPacket(7,health),42,99,key);
    const auto report=decode(view(raw),42,99,7,key);
    require(report && report->kind==Kind::Health && readReport(*report).decoded==142 &&
        readReport(*report).requestReduction && readReport(*report).queueDrops==5 && readReport(*report).sequence==150,"binary health report failed round trip");
    raw[kHeaderBytes]^=1;
    require(!decode(view(raw),42,99,7,key),"tampered health report accepted");
    auto bad=healthPacket(7,health); bad.payload.chop(1);
    require(!decode(view(encode(bad,42,99,key)),42,99,7,key),"truncated health report accepted");
    auto shortWindow=health; shortWindow.durationMs=300;
    require(!decode(view(encode(healthPacket(7,shortWindow),42,99,key)),42,99,7,key),"partial measurement accepted");
    Receiver receiver;
    receiver.receive(packet(1,2),100); receiver.expire(99); require(receiver.stats.staleFrames==0,"maintenance timestamp preceding packet receipt expired a fresh frame"); receiver.receive(packet(1,0),110); receiver.receive(packet(1,0),120);
    require(!receiver.take(),"incomplete or duplicate frame delivered"); receiver.receive(packet(1,1),130);
    auto complete=receiver.take(); require(complete && complete->bytes.size()==2600 && complete->bytes[1024]=='b',"reordered frame corrupted");
    receiver.receive(packet(1,0),140); require(!receiver.take(),"old video replayed");
    receiver.receive(packet(2,0),150); receiver.expire(150+kFrameLifetimeUs+1);
    require(receiver.refreshNeeded && receiver.stats.staleFrames==1,"missing-fragment expiry did not request a fresh frame");
    for (int i=0;i<3;++i) receiver.receive(packet(3,i,2600,false),300000);
    require(!receiver.take(),"dependent frame decoded after loss");
    for (int i=2;i>=0;--i) receiver.receive(packet(4,i),310000);
    require(receiver.take().has_value() && !receiver.refreshNeeded,"fresh keyframe did not resolve pending refresh");
    receiver.receive({Kind::Off,Quality::P720,false,7,5},320000);
    require(!receiver.stats.receiving,"camera off left picture active");
    for (int i=0;i<3;++i) receiver.receive(packet(4,i),330000);
    require(!receiver.stats.receiving && !receiver.take(),"old frame revived a disabled camera");
    for (int i=0;i<3;++i) receiver.receive(packet(6,i),340000);
    require(receiver.take().has_value(),"camera reconnection did not recover");
    receiver.expire(340000+kStreamTimeoutUs+1); require(!receiver.stats.receiving,"silent camera never expired");
}
void quality() {
    using Peer=QualityPolicy::Peer;
    QualityPolicy policy;
    std::vector<Peer> peers{{1,{},{}}};
    const auto start=[&] {
        policy.select(Quality::P1080);
        require(!policy.observe(0,{},peers),"initial sample lowered quality");
    };
    const auto sample=[&](quint64 n,quint64 capture,quint64 encoded,quint64 slow=0) {
        return policy.observe(n*5000,{n*capture,n*encoded,n*(capture-encoded),n*slow},peers);
    };
    start();
    for (int n=1;n<=6;++n) require(!sample(n,75,75),"low-light 15 fps camera lowered quality");
    start();
    for (int n=1;n<=4;++n) require(!sample(n,150,90),"18 fps boundary lowered quality");
    start();
    for (int n=1;n<=2;++n) require(!sample(n,150,89),"brief encoder slowdown lowered quality");
    const auto first=sample(3,150,89);
    require(first && first->encoder && policy.effective()==Quality::P720 && policy.maximum()==Quality::P1080,
        "three slow encoder windows did not reduce one step");
    for (int n=4;n<=12;++n) require(!sample(n,150,89),"moderate 720p pressure triggered 480p");
    for (int n=1;n<=6;++n) {
        const auto decision=policy.observe((12+n)*5000,{quint64(1800+n*150),quint64(1068+n*59),quint64(732+n*91),0},peers);
        require(bool(decision)==(n==6),"severe 720p threshold or duration incorrect");
    }
    require(policy.effective()==Quality::P480,"persistent severe overload did not reach 480p");
    for (int n=19;n<=25;++n) require(!sample(n,150,150) && policy.effective()==Quality::P480,"automatic recovery changed quality");
    start();
    require(policy.effective()==Quality::P1080,"manual quality selection did not reset fallback");
    require(!sample(1,150,135,3) && !sample(2,150,135,3) && sample(3,150,135,3),
        "repeated long encode stalls were ignored");
    start();
    for (int n=1;n<=3;++n) {
        peers[0].sent={quint64(80*n),quint64(70*n),0};
        require(bool(sample(n,150,150))==(n==3),"outbound transmission failure threshold incorrect");
    }
    peers={{1,{},{}},{2,{},{}},{3,{},{}}};
    start();
    for (int n=1;n<=4;++n) {
        for (auto& peer : peers) {
            peer.feedback={quint64(n*150),Quality::P1080,5000,150,0,150,1,0,0};
            if (peer.id==1) {
                peer.feedback.decoded=80;
                peer.feedback.queueDrops=70;
                peer.feedback.requestReduction=n==4;
            }
        }
        const auto change=sample(n,150,150);
        if (n<4) require(!change,"untargeted feedback lowered group quality");
        else require(change && change->affected==1 && change->peer==1 && !change->encoder,
            "one genuinely constrained recipient could not target a sender");
    }
    ReductionTarget target;
    std::vector<ReductionTarget::Candidate> streams{
        {1,{100,Quality::P720,5000,50,100,50},6},
        {2,{100,Quality::P1080,5000,70,80,70},3},
        {3,{100,Quality::P1080,5000,60,90,60},3}};
    require(!target.request(1,100,streams) && !target.request(2,100,streams) && target.request(3,100,streams),
        "receiver did not prefer the most impaired 1080p stream");
    streams[2].badWindows=0;
    require(!target.request(2,29000100,streams) && target.request(2,30000100,streams),
        "group receiver did not wait 30 seconds before targeting a second sender");
    streams[1].badWindows=0;
    streams[0].badWindows=5;
    require(!target.request(1,61000100,streams),"receiver requested 480p before six severe windows");
    streams[0].badWindows=6;
    require(target.request(1,66000100,streams),"severe 720p impairment could not request 480p");
    const auto severe=QualityPolicy::threshold(Quality::P720);
    require(!severe.impaired({150,Quality::P720,5000,60,90,60,5}) &&
        severe.impaired({150,Quality::P720,5000,59,91,59,0}) &&
        severe.impaired({150,Quality::P720,5000,140,10,140,6}) &&
        !severe.impaired({150,Quality::P720,5000,145,5,145,6}),"720p pressure, FPS or freeze boundary incorrect");
    peers={{1,{},{}}};
    start();
    for (int n=1;n<=8;++n) {
        auto& r=peers.front().feedback;
        r={quint64(n*150),Quality::P1080,5000,144,6,144,3,0,0,true};
        if (n==2) r.freezes=2;
        if (n==4) { r.missing=0; r.received=150; } // No corroborating congestion.
        if (n==6) r.sequence=750; // Duplicate window.
        require(!sample(n,150,150),"isolated gaps, missing reports or uncorroborated freezes lowered quality");
    }
    peers[0].feedback={1350,Quality::P1080,5000,144,6,144,3,0,0,true};
    require(sample(9,150,150).has_value(),"sustained confirmed freezes did not lower quality");
    peers.clear(); start();
    for (int n=1;n<=5;++n) require(!sample(n,150,60),"empty jam lowered quality");
}
void cadence() {
    require(keyframeInterval(Quality::P480)==30 && keyframeInterval(Quality::P720)==30 &&
        keyframeInterval(Quality::P1080)==60,"unexpected periodic keyframe interval");
    const auto due=nextSendUs(10000,0,1116,Quality::P1080);
    require(due==12232 && nextSendUs(13000,due,1116,Quality::P1080)==14464,"rounded socket waits accumulate pacing delay");
    require(nextSendUs(40000,due,1116,Quality::P1080)==42232,"idle time earned video burst credit");
    require(nextSendUs(40100,40000,93,Quality::P1080)==40600,"short packet bypassed minimum spacing");
    CaptureCadence camera;
    for (int i=0;i<90;++i) require(camera.accept(i*1000000LL/30+(i%2)*2000),"30 Hz camera jitter halved frame rate");
    CaptureCadence fast; int accepted=0;
    for (int i=0;i<120;++i) accepted+=fast.accept(i*1000000LL/60);
    require(accepted==60 && fast.accept(5000000),"60 Hz camera was not paced or failed to resume after disconnect");
}
void codec(Acceleration mode) {
    Encoder encoder(mode); Decoder decoder(mode);
    quint64 sequence=0;
    for (auto quality : {Quality::P480,Quality::P720,Quality::P1080,Quality::P720}) {
        QImage image(resolution(quality),QImage::Format_RGB32); image.fill(QColor(40,120,180));
        QString error; std::optional<Frame> encoded;
        for (int i=0;i<5 && !encoded;++i) encoded=encoder.encode(picture(image),quality,true,error);
        require(error.isEmpty(),qPrintable(error)); require(encoded && encoded->keyframe,"encoder failed to produce an independently decodable frame");
        require(encoded->bytes.size()<kMaximumFrameBytes,"ordinary H264 frame exceeded reassembly bound");
        encoded->sequence=++sequence;
        auto decoded=decoder.decode(*encoded,error); require(error.isEmpty(),qPrintable(error));
        require(decoded.isValid() && decoded.size()==resolution(quality),"native H264 decode size mismatch");
        std::cout<<"codec "<<decoded.height()<<" hw_encode="<<encoder.stats().hardware<<" hw_decode="<<decoder.hardware()
            <<" encoder_fallback="<<encoder.stats().fallback.toStdString()<<" decoder_fallback="<<decoder.fallback().toStdString()<<'\n';
        if (mode==Acceleration::Software) require(!encoder.stats().hardware && !decoder.hardware(),"software codec selection ignored");
        const auto pixel=decoded.toImage().pixelColor(decoded.width()/2,decoded.height()/2);
        require(std::abs(pixel.red()-40)<25 && std::abs(pixel.green()-120)<25 && std::abs(pixel.blue()-180)<25,"native video colour conversion corrupted picture");
        for (int i=0;i<3;++i) {
            encoded=encoder.encode(picture(image),quality,false,error); require(error.isEmpty(),qPrintable(error));
            if (encoded) { encoded->sequence=++sequence; decoded=decoder.decode(*encoded,error); require(error.isEmpty(),qPrintable(error)); require(decoded.isValid(),"dependent H264 frame did not decode"); }
        }
        auto refresh=encoder.encode(picture(image),quality,true,error);
        require(refresh && refresh->keyframe,"mid-interval refresh waited for the periodic keyframe");
        refresh->sequence=++sequence;
        Decoder rejoined(mode);
        require(rejoined.decode(*refresh,error).size()==image.size(),"new decoder could not start at the requested keyframe");
    }
}
void nv12Ranges() {
    constexpr int width=258,height=6,yPitch=267,uvPitch=271;
    const QSize size(width,height);
    for (auto range : {QVideoFrameFormat::ColorRange_Full,QVideoFrameFormat::ColorRange_Video,
                       QVideoFrameFormat::ColorRange_Unknown}) {
        QVideoFrameFormat format(size,QVideoFrameFormat::Format_NV12);
        format.setColorRange(range);
        QVideoFrame source(format);
        require(source.map(QVideoFrame::WriteOnly),"map NV12 range test input");
        for (int plane=0;plane<2;++plane)
            for (int row=0;row<height/(plane+1);++row)
                for (int x=0;x<width;++x)
                    source.bits(plane)[row*source.bytesPerLine(plane)+x]=uchar(x+row+plane);
        source.unmap();
        std::array<uchar,yPitch*height> y;
        std::array<uchar,uvPitch*height/2> uv;
        const bool full=range==QVideoFrameFormat::ColorRange_Full;
        for (bool destinationFull : {false,true}) {
            y.fill(42); uv.fill(42);
            const bool copied=copyNv12(source,size,y.data(),yPitch,uv.data(),uvPitch,destinationFull);
            require(copied==(!destinationFull || full) && !source.isMapped(),"unexpected NV12 range or mapping");
            for (int plane=0;plane<2;++plane) {
                const auto* data=plane ? uv.data() : y.data();
                const auto pitch=plane ? uvPitch : yPitch;
                for (int row=0;row<height/(plane+1);++row) for (int x=0;x<pitch;++x) {
                    const int sample=(x+row+plane)%256;
                    int expected=sample;
                    if (!copied || x>=width) expected=42;
                    else if (full && !destinationFull)
                        expected=plane ? 128+std::lround((sample-128)*224./255.) : 16+std::lround(sample*219./255.);
                    require(data[row*pitch+x]==expected,"incorrect NV12 sample or overwritten row padding");
                }
            }
        }
        require(!copyNv12(source,size,y.data(),width-1,uv.data(),uvPitch),"accepted short luma pitch");
        require(!copyNv12(source,size,y.data(),yPitch,uv.data(),width-1),"accepted short chroma pitch");
        require(!copyNv12(source,{width-2,height},y.data(),yPitch,uv.data(),uvPitch),"bypassed NV12 resize");
        source.setMirrored(true);
        require(!copyNv12(source,size,y.data(),yPitch,uv.data(),uvPitch),"bypassed NV12 mirroring");
    }
}
// Hold a native frame across codec teardown and remap it on the consumer
// thread. Distinct chroma bands catch misplaced UV after padded luma rows.
QVideoFrame retainedPicture(Quality quality,Acceleration mode) {
    Encoder encoder(mode);
    Decoder decoder(mode);
    const auto size=resolution(quality);
    QVideoFrameFormat format(size,QVideoFrameFormat::Format_NV12);
    format.setColorRange(quality==Quality::P1080 ? QVideoFrameFormat::ColorRange_Full : QVideoFrameFormat::ColorRange_Video);
    QVideoFrame source(format);
    require(source.map(QVideoFrame::WriteOnly),"map native input");
    for (int y=0;y<size.height();++y)
        std::memset(source.bits(0)+y*source.bytesPerLine(0),126,size.width());
    for (int y=0;y<size.height()/2;++y) {
        auto* row=source.bits(1)+y*source.bytesPerLine(1);
        for (int x=0;x<size.width();x+=2) {
            row[x]=y<size.height()/4 ? 90 : 160; row[x+1]=128;
        }
    }
    source.unmap();
    QString error;
    auto frame=encoder.encode(source,quality,true,error);
    require(frame && encoder.stats().nativeInput,"native encoder rejected mapped camera input");
    frame->sequence=1;
    auto result=decoder.decode(*frame,error);
    require(error.isEmpty(),qPrintable(error));
    return result;
}
void nativeLayout() {
    for (auto mode : {Acceleration::Automatic,Acceleration::Software})
        for (auto quality : {Quality::P480,Quality::P1080}) {
            auto image=std::async(std::launch::async,retainedPicture,quality,mode).get();
            const auto size=resolution(quality);
            for (int attempt=0;attempt<2;++attempt) {
                require(image.size()==size && image.map(QVideoFrame::ReadOnly),"could not remap retained decoder frame");
                require(image.planeCount()==2 && image.bytesPerLine(0)>=size.width() && image.bytesPerLine(1)>=size.width() &&
                    image.mappedBytes(0)>=image.bytesPerLine(0)*size.height() &&
                    image.mappedBytes(1)>=image.bytesPerLine(1)*size.height()/2,"truncated NV12 plane");
                const auto uv=[&](int row) { return image.bits(1)[row*image.bytesPerLine(1)+size.width()-8]; };
                require(std::abs(uv(0)-90)<18 && std::abs(uv(size.height()/2-1)-160)<18,
                    "retained NV12 frame has shifted or corrupt chroma");
                image.unmap();
            }
        }
}
#ifdef Q_OS_MACOS
void videoToolboxBuffers(Acceleration mode) {
    Encoder encoder(mode);
    Decoder decoder(mode);
    QVideoFrame held;
    QString error;
    quint64 pools=0;
    const auto send=[&](const QVideoFrame& input,Quality quality,bool native) {
        ++pools;
        for (int pass=0;pass<2;++pass) {
            auto frame=encoder.encode(input,quality,pass==0,error);
            require(error.isEmpty(),qPrintable(error));
            require(frame && (pass || frame->keyframe) && frame->bytes.size()<=encoderBufferBytes(quality),
                "VideoToolbox lost a refresh or exceeded the picture budget");
            const auto stats=encoder.stats();
            require(stats.nativeInput==native && stats.poolCreations==pools,
                "VideoToolbox input pool churned or reused the wrong layout");
            require(stats.rateWindowMs==kEncoderBufferMs || stats.rateWindowMs==1000,
                "unreported VideoToolbox rate window");
            require(!stats.lowLatency || (stats.hardware && mode==Acceleration::Automatic),
                "low-latency session did not require hardware");
            auto image=decoder.decode(*frame,error);
            require(error.isEmpty(),qPrintable(error));
            require(image.isValid() && image.size()==resolution(quality),"invalid decoded VideoToolbox surface");
            if (!held.isValid()) held=image;
        }
    };
    for (auto range : {QVideoFrameFormat::ColorRange_Video,QVideoFrameFormat::ColorRange_Full}) {
        QVideoFrameFormat format(resolution(Quality::P480),QVideoFrameFormat::Format_NV12);
        format.setColorRange(range);
        QVideoFrame input(format);
        require(input.map(QVideoFrame::WriteOnly),"could not prepare NV12 camera frame");
        std::memset(input.bits(0),range==QVideoFrameFormat::ColorRange_Video ? 64 : 200,input.mappedBytes(0));
        std::memset(input.bits(1),128,input.mappedBytes(1));
        input.unmap();
        send(input,Quality::P480,true);
        if (range==QVideoFrameFormat::ColorRange_Full) {
            input.setMirrored(true);
            send(input,Quality::P480,false);
        }
    }
    QImage rgb(resolution(Quality::P480),QImage::Format_RGB32);
    rgb.fill(Qt::white);
    send(picture(rgb),Quality::P720,false);
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
    require(!held.map(QVideoFrame::WriteOnly),"decoder reference surface allowed writable mapping");
#endif
    require(held.map(QVideoFrame::ReadOnly) && std::abs(int(held.bits(0)[0])-64)<12,
        "reconfigured encoder or decoder overwrote a retained surface");
    held.unmap();
}
#endif
void detailedCodecBudget() {
    Encoder encoder(Acceleration::Software); Decoder decoder(Acceleration::Software); quint64 sequence=0;
    for (auto quality : {Quality::P480,Quality::P720,Quality::P1080}) {
        QImage image(resolution(quality),QImage::Format_RGB32);
        for (int y=0;y<image.height();++y) {
            auto* row=reinterpret_cast<QRgb*>(image.scanLine(y));
            for (int x=0;x<image.width();++x) {
                const int detail=((x/8)^(y/8))*7;
                row[x]=qRgb((x/3+detail)%256,(y/3+detail)%256,((x+y)/5+detail)%256);
            }
        }
        QString error;
        for (int i=0;i<4;++i) {
            auto frame=encoder.encode(picture(image),quality,i==0,error);
            require(error.isEmpty(),qPrintable(error)); require(frame.has_value(),"detailed camera picture was not encoded");
            require(frame->bytes.size()<=encoderBufferBytes(quality),"detailed H264 frame cannot fit the configured burst budget");
            require(i!=0 || frame->keyframe,"bitrate retry lost the independent keyframe");
            frame->sequence=++sequence;
            const auto decoded=decoder.decode(*frame,error);
            require(error.isEmpty(),qPrintable(error)); require(decoded.size()==image.size(),"bounded encoder retry broke its reference chain");
        }
        require(encoder.stats().minimumQp>=0 && encoder.stats().minimumQp<=51,"encoder quantizer diagnostics outside H264 bounds");
    }
}
void worker() {
    Worker worker; std::set<quint64> refresh;
    Settings settings{true,{},Quality::P480}; worker.configure(settings);
    QImage image(resolution(settings.quality),QImage::Format_RGB32); image.fill(Qt::red);
    worker.capture(picture(image));
    QElapsedTimer clock; clock.start(); std::optional<Frame> frame;
    while (clock.elapsed()<10000 && !frame) { auto results=worker.take(); require(results.error.isEmpty(),qPrintable(results.error)); frame=worker.takeEncoded(refresh); QThread::msleep(2); }
    require(frame && frame->keyframe,"worker did not encode synthetic camera frame"); frame->sequence=1;
    for (int i=1;i<=3;++i) worker.deliver(i,*frame);
    QSet<quint64> decoded;
    clock.restart();
    while (clock.elapsed()<10000 && decoded.size()!=3) {
        auto results=worker.take();
        for (auto it=results.decoded.begin();it!=results.decoded.end();++it) {
            require(it->error.isEmpty(),qPrintable(it->error)); require(it->image.isValid(),"worker lost decoded image"); decoded.insert(it.key());
        }
        QThread::msleep(2);
    }
    require(decoded.size()==3,"four-peer worker failed to decode all three remote cameras");
    for (int i=0;i<100;++i) worker.capture(picture(image));
    worker.configure({false,{},Quality::P480}); QThread::msleep(100);
    require(!worker.takeEncoded(refresh),"camera off allowed an old asynchronous encode to transmit");
    worker.deliver(2,Frame{QByteArray(10,'x'),Quality::P480,false,3});
    require(worker.pending() && !worker.takeEncoded(refresh) && refresh==std::set<quint64>{2},
        "a broken reference chain requested a refresh from the wrong peers");
    worker.deliver(1,*frame); worker.retire(1); QThread::msleep(10);
    require(worker.take().decoded.isEmpty(),"departed peer retained a decode mailbox");
}
double cpuSeconds() {
#if defined(_WIN32)
    FILETIME start,end,kernel,user;
    require(GetProcessTimes(GetCurrentProcess(),&start,&end,&kernel,&user),"Could not read process CPU time");
    const auto ticks=[](FILETIME t) { return (quint64(t.dwHighDateTime)<<32)|t.dwLowDateTime; };
    return (ticks(kernel)+ticks(user))/1.e7;
#else
    rusage usage{};
    require(getrusage(RUSAGE_SELF,&usage)==0,"Could not read process CPU time");
    const auto seconds=[](timeval t) { return t.tv_sec+t.tv_usec/1.e6; };
    return seconds(usage.ru_utime)+seconds(usage.ru_stime);
#endif
}
void participant(Acceleration mode,bool fullRange) {
#if defined(_WIN32)
    // Match the multiplex timer scope while sending video. With no multiplex
    // in this isolated workload, a 1 ms wait can otherwise last a full tick.
    require(timeBeginPeriod(1)==TIMERR_NOERROR,"request video timer resolution");
    struct TimerScope { ~TimerScope() { timeEndPeriod(1); } } timerScope;
#endif
    // Isolate one participant's processing cost from the full 4x3 UDP test.
    const auto size=resolution(Quality::P1080);
    std::array<QVideoFrame,8> pictures;
    for (int index=0;auto& image : pictures) {
        QVideoFrameFormat format(size,QVideoFrameFormat::Format_NV12);
        format.setColorRange(fullRange ? QVideoFrameFormat::ColorRange_Full : QVideoFrameFormat::ColorRange_Video);
        image=QVideoFrame(format);
        require(image.map(QVideoFrame::WriteOnly),"Could not allocate NV12 input");
        for (int y=0;y<size.height();++y) {
            auto* row=image.bits(0)+y*image.bytesPerLine(0);
            for (int x=0;x<size.width();++x) row[x]=16+((x+y)/16)%200;
            std::memset(row+64*index,196,64);
        }
        std::memset(image.bits(1),128,image.mappedBytes(1));
        image.unmap(); ++index;
    }
    Worker worker(mode);
    worker.configure({true,{},Quality::P1080});
    quint64 sequence=0;
    QElapsedTimer timer; timer.start();
    qint64 next=0;
    const auto run=[&](int until) {
        while (timer.elapsed()<until) {
            const auto now=timer.nsecsElapsed()/1000;
            if (now>=next) {
                const auto index=now*30/1000000;
                worker.capture(pictures[index%pictures.size()]);
                next=((index+1)*1000000+29)/30;
            }
            if (worker.pending()) {
                std::set<quint64> refresh;
                if (auto frame=worker.takeEncoded(refresh)) {
                    frame->sequence=++sequence;
                    for (int peer=1;peer<=3;++peer) worker.deliver(peer,*frame);
                }
                if (!refresh.empty()) worker.refresh();
            }
            QThread::msleep(1);
        }
        auto result=worker.take();
        require(result.error.isEmpty(),qPrintable(result.error));
        return result;
    };
    run(1000);
    const auto start=timer.elapsed();
    const auto cpu=cpuSeconds();
    const auto result=run(4000);
    const auto seconds=(timer.elapsed()-start)/1000.;
    require(result.encodedFrames>=30 && result.encoderStats.nativeInput,"native 1080p input path stalled or converted to RGB");
    require(result.decoded.size()==3 && result.decodedFrames,"missing parallel decoder");
#ifdef Q_OS_MACOS
    std::cout<<"VideoToolbox low_latency="<<result.encoderStats.lowLatency
        <<" rate_window_ms="<<result.encoderStats.rateWindowMs<<" input_pools="<<result.encoderStats.poolCreations
        <<" rate_retries="<<result.encoderStats.rateRetries<<" fallback="<<result.encoderStats.fallback.toStdString()<<'\n';
    require(result.encoderStats.poolCreations==1,"steady NV12 input recreated its buffer pool");
#endif
    std::cout<<"1080p NV12 full_range="<<fullRange<<" hw_encode="<<result.encoderStats.hardware<<" encode_fps="<<result.encodedFrames/seconds
        <<" process_cpu_cores="<<(cpuSeconds()-cpu)/seconds<<" conversion_mean_us="<<double(result.conversionUs)/result.encodedFrames
        <<" encode_mean_us="<<double(result.encodeUs)/result.encodedFrames<<" decode_mean_us="<<double(result.decodeUs)/result.decodedFrames<<'\n';
    for (const auto& output : result.decoded) {
        require(output.error.isEmpty(),qPrintable(output.error));
        if (mode==Acceleration::Software)
            require(!result.encoderStats.hardware && !output.hardware,"software workload used hardware acceleration");
        require(output.image.size()==size && output.image.pixelFormat()==QVideoFrameFormat::Format_NV12,"decoder lost native output format");
        std::cout<<"hw_decode="<<output.hardware<<" decode_fps="<<output.decodedFrames/seconds<<'\n';
        require(output.decodedFrames>=30,"parallel decoder fell below 10 fps");
    }
}
void workerBurst() {
    const auto frames=std::async(std::launch::async,[] {
        Encoder encoder; std::vector<Frame> frames; QString error;
        QImage image(resolution(Quality::P480),QImage::Format_RGB32);
        for (int i=0;i<6;++i) {
            image.fill(QColor(30+i*5,100,180));
            auto frame=encoder.encode(picture(image),Quality::P480,i==0,error);
            require(error.isEmpty(),qPrintable(error)); require(frame.has_value(),"native encoder buffered a low-latency burst");
            frame->sequence=i+1; frames.push_back(std::move(*frame));
        }
        return frames;
    }).get();
    Worker receiver;
    for (const auto& frame : frames) receiver.deliver(77,frame);
    QElapsedTimer time; time.start(); quint64 decoded=0,lastSequence=0;
    while (decoded<frames.size() && time.elapsed()<5000) {
        auto result=receiver.take();
        require(result.error.isEmpty() && result.decodeQueueDrops==0,"ordinary decode burst dropped a reference picture");
        const auto output=result.decoded.constFind(77);
        if (output!=result.decoded.cend()) {
            require(output->error.isEmpty(),qPrintable(output->error)); decoded+=output->decodedFrames; lastSequence=output->sequence;
        }
        QThread::msleep(2);
    }
    require(decoded==6 && lastSequence==6,"worker replaced H264 reference pictures before decoding a GUI-sized burst");
}
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    try {
        if (app.arguments().contains("--participant")) {
            participant(app.arguments().contains("--software") ? Acceleration::Software : Acceleration::Automatic,
                        app.arguments().contains("--full-range"));
            return 0;
        }
#ifdef Q_OS_MACOS
        for (auto mode : {Acceleration::Automatic,Acceleration::Software})
            std::async(std::launch::async,videoToolboxBuffers,mode).get();
#endif
        nv12Ranges();
        wire(); nativeLayout(); orderedFrames(); quality(); cadence(); std::async(std::launch::async,codec,Acceleration::Automatic).get(); std::async(std::launch::async,codec,Acceleration::Software).get(); std::async(std::launch::async,detailedCodecBudget).get(); worker(); workerBurst(); std::cout<<"video wire, ordered reference queues, expiry, recovery, bounded native H264 and worker passed\n"; return 0; }
    catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1; }
}
