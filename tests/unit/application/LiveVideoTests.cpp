#include "LiveVideoChannel.hpp"
#include "WebcamCodec.hpp"
#include "WebcamWorker.hpp"
#include "WebcamQualityPolicy.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QThread>
#include <QSet>
#include <QColor>
#include <iostream>
#include <future>

using namespace jam2::video;
namespace {
void require(bool okay,const char* why) { if (!okay) throw std::runtime_error(why); }
Packet packet(quint64 sequence,int index,int bytes=2600,bool key=true) {
    Packet p{Kind::Frame,Quality::P720,key,7,sequence,static_cast<quint32>(bytes),static_cast<quint16>(index),static_cast<quint16>((bytes+kChunkBytes-1)/kChunkBytes)};
    p.payload=QByteArray(std::min(kChunkBytes,bytes-index*kChunkBytes),static_cast<char>('a'+index)); return p;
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
    require(receiver.take().has_value(),"fresh keyframe did not recover stream");
    receiver.receive({Kind::Off,Quality::P720,false,7,5},320000);
    require(!receiver.stats.receiving,"camera off left picture active");
    for (int i=0;i<3;++i) receiver.receive(packet(4,i),330000);
    require(!receiver.stats.receiving && !receiver.take(),"old frame revived a disabled camera");
    for (int i=0;i<3;++i) receiver.receive(packet(6,i),340000);
    require(receiver.take().has_value(),"camera reconnection did not recover");
    receiver.expire(340000+kStreamTimeoutUs+1); require(!receiver.stats.receiving,"silent camera never expired");
}
void quality() {
    QualityPolicy policy; policy.select(Quality::P1080,0);
    require(!policy.observe(true,1000) && !policy.observe(true,4000),"brief congestion lowered video quality");
    require(!policy.observe(false,5000),"healthy link lowered video quality");
    require(!policy.observe(true,6000) && policy.observe(true,11000),"sustained congestion failed to step 1080p down to 720p");
    require(policy.effective()==Quality::P720 && policy.maximum()==Quality::P1080,"fallback changed the user's maximum");
    require(!policy.observe(true,12000) && !policy.observe(true,18000) && policy.observe(true,22000),"fallback ignored its cooldown");
    require(policy.effective()==Quality::P480,"second constrained period did not select 480p");
    require(!policy.observe(true,40000) && !policy.observe(false,50000),"fallback moved below 480p or silently upscaled");
    policy.select(Quality::P1080,60000); require(policy.effective()==Quality::P1080,"explicit quality selection failed to restore 1080p");
}
void codec() {
    Encoder encoder; Decoder decoder;
    quint64 sequence=0;
    for (auto quality : {Quality::P480,Quality::P720,Quality::P1080,Quality::P720}) {
        QImage image(resolution(quality),QImage::Format_RGB32); image.fill(QColor(40,120,180));
        QString error; std::optional<Frame> encoded;
        for (int i=0;i<5 && !encoded;++i) encoded=encoder.encode(image,quality,true,error);
        require(error.isEmpty(),qPrintable(error)); require(encoded && encoded->keyframe,"encoder failed to produce an independently decodable frame");
        require(encoded->bytes.size()<kMaximumFrameBytes,"ordinary H264 frame exceeded reassembly bound");
        encoded->sequence=++sequence;
        auto decoded=decoder.decode(*encoded,error); require(error.isEmpty(),qPrintable(error));
        require(!decoded.isNull() && decoded.size()==resolution(quality),"native H264 decode size mismatch");
        const auto pixel=decoded.pixelColor(decoded.width()/2,decoded.height()/2);
        require(std::abs(pixel.red()-40)<25 && std::abs(pixel.green()-120)<25 && std::abs(pixel.blue()-180)<25,"native video colour conversion corrupted picture");
        for (int i=0;i<3;++i) {
            encoded=encoder.encode(image,quality,false,error); require(error.isEmpty(),qPrintable(error));
            if (encoded) { encoded->sequence=++sequence; decoded=decoder.decode(*encoded,error); require(error.isEmpty(),qPrintable(error)); require(!decoded.isNull(),"dependent H264 frame did not decode"); }
        }
    }
}
void worker() {
    Worker worker; worker.retain({1,2,3});
    Settings settings{true,{},Quality::P480}; worker.configure(settings);
    QImage image(resolution(settings.quality),QImage::Format_RGB32); image.fill(Qt::red);
    worker.capture(image);
    QElapsedTimer clock; clock.start(); std::optional<Frame> frame;
    while (clock.elapsed()<10000 && !frame) { auto results=worker.take(); require(results.error.isEmpty(),qPrintable(results.error)); frame=std::move(results.encoded); QThread::msleep(2); }
    require(frame && frame->keyframe,"worker did not encode synthetic camera frame"); frame->sequence=1;
    for (int i=1;i<=3;++i) worker.receive(i,*frame);
    QSet<quint64> decoded;
    clock.restart();
    while (clock.elapsed()<10000 && decoded.size()!=3) {
        auto results=worker.take();
        for (auto it=results.decoded.begin();it!=results.decoded.end();++it) {
            require(it->error.isEmpty(),qPrintable(it->error)); require(!it->image.isNull(),"worker lost decoded image"); decoded.insert(it.key());
        }
        QThread::msleep(2);
    }
    require(decoded.size()==3,"four-peer worker failed to decode all three remote cameras");
    for (int i=0;i<100;++i) worker.capture(image);
    worker.configure({false,{},Quality::P480}); QThread::msleep(100);
    require(!worker.take().encoded,"camera off allowed an old asynchronous encode to transmit");
    worker.retain({}); worker.receive(1,*frame); QThread::msleep(10);
    require(worker.take().decoded.isEmpty(),"departed peer retained a decode mailbox");
}
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    try { wire(); quality(); std::async(std::launch::async,codec).get(); worker(); std::cout<<"video wire, expiry, recovery, native H264 and bounded worker passed\n"; return 0; }
    catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1; }
}
