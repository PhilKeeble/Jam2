#include "WebcamCodecMesh.hpp"
#include "ControlProtocol.hpp"
#include "UdpCandidateNetwork.hpp"
#include <QtEndian>
#include <algorithm>
#include <deque>
#include <map>
#include <vector>
#include "WebcamWorker.hpp"
#include <QElapsedTimer>
#include <QPainter>
#include <QThread>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool okay,const char* message) { if (!okay) throw std::runtime_error(message); }
}
void runWebcamCodecMesh(CandidateNetwork& network,std::array<std::unique_ptr<jam2::application::UdpMultiplexTransport>,4>& peers,
    const std::array<quint64,4>& ids,const std::function<void()>& pump,const std::function<void()>& audio,
    const std::function<void()>& checkAudio) {
    using namespace jam2::video;
    std::array<std::shared_ptr<Worker>,4> workers;
    std::array<std::array<quint64,4>,4> decoded{};
    std::array<std::array<int,4>,4> heights{};
    std::array<std::array<qint64,4>,4> lastDecoded{},maxGap{},firstPicture{};
    qint64 phaseStart=0;
    Quality expected=Quality::P720;
    std::array<quint64,4> encodedCount{},nativeCount{},maxBytes{},maxEncodeUs{},maxDecodeUs{},captureDrops{},decodeDrops{};
    std::array<Settings,4> settings;
    for (int i=0;i<4;++i) {
        workers[i]=std::make_shared<Worker>();
        peers[i]->setVideoEndpoint(workers[i]);
        settings[i]={true,{},Quality::P720}; workers[i]->configure(settings[i]);
    }
    QElapsedTimer time; time.start(); qint64 nextAudioUs=0,nextGuiMs=0;
    // Model a shared 12 Mbps video uplink at each sender, with 18-26 ms
    // one-way delay, ordered delivery and one missing fragment per sender.
    // The existing proxy forwards all non-video traffic unchanged.
    struct Packet { qint64 due; QByteArray bytes; CandidateNetwork::Delivery deliver; };
    struct Uplink { qint64 free=0; int packets=0; bool lost=false; std::deque<Packet> queue; };
    std::map<quint64,Uplink> uplinks;
    bool impaired=false;
    network.datagramForwarder=[&](const QString&,const QString&,const QByteArray& data,CandidateNetwork::Delivery deliver) {
        if (!impaired || !data.startsWith("J2VC")) { deliver(data); return; }
        require(data.size()>=48,"truncated multiplex video header");
        const auto now=time.nsecsElapsed()/1000;
        auto& link=uplinks[qFromBigEndian<quint64>(data.constData()+24)];
        if (data[5]==1 && !data[7] && time.elapsed()-phaseStart>=2700 && !link.lost) {
            link.lost=true;
            return;
        }
        link.free=std::max(now,link.free)+((data.size()+28)*8+11)/12;
        const auto due=link.free+18000+(++link.packets*7919LL)%8001;
        link.queue.push_back({link.queue.empty() ? due : std::max<qint64>(due,link.queue.back().due),data,std::move(deliver)});
    };
    std::vector<quint64> receiveGaps,decodeGaps,queueWait;
    quint64 frames=0,keyframes=0,longGaps=0,longKeys=0;
    const auto tick=[&] {
        const auto now=time.nsecsElapsed()/1000;
        if (now>=nextAudioUs) { audio(); nextAudioUs+=2667; }
        pump();
        for (auto& [id,link] : uplinks) {
            while (!link.queue.empty() && link.queue.front().due<=now) {
                auto& packet=link.queue.front();
                require(packet.deliver(packet.bytes),"failed to forward delayed video");
                link.queue.pop_front();
            }
        }
        if (time.elapsed()<nextGuiMs) { QThread::msleep(1); return; }
        nextGuiMs=time.elapsed()+16; // Display snapshots never drive codec or transport delivery.
        for (int i=0;i<4;++i) {
            auto result=workers[i]->take(); require(result.error.isEmpty(),qPrintable(result.error));
            captureDrops[i]+=result.droppedCapture; decodeDrops[i]+=result.decodeQueueDrops;
            maxEncodeUs[i]=std::max(maxEncodeUs[i],result.encodeMaxUs); maxDecodeUs[i]=std::max(maxDecodeUs[i],result.decodeMaxUs);
            encodedCount[i]+=result.encodedFrames; maxBytes[i]=std::max(maxBytes[i],result.maxBytes);
            if (result.encoderStats.nativeInput) nativeCount[i]+=result.encodedFrames;
            if (result.encodedFrames && i==0 && encodedCount[i]%30==0)
                std::cout<<"hardware encode="<<result.encoderStats.hardware<<" fallback="<<result.encoderStats.fallback.toStdString()<<'\n';
            for (auto it=result.decoded.begin();it!=result.decoded.end();++it) {
                if (!it->error.isEmpty()) { std::cerr<<it->error.toStdString()<<'\n'; continue; }
                if (!it->image.isValid() || it->image.size()!=resolution(expected)) continue;
                int sender=-1; for (int j=0;j<4;++j) if (ids[j]==it.key()) sender=j;
                require(sender>=0 && sender!=i,"decoded camera has an invalid mesh identity");
                if (time.elapsed()-phaseStart>=1000 && it->decodedFrames) {
                    frames+=it->decodedFrames; keyframes+=it->keyframes;
                    longGaps+=it->gapsOver50Ms; longKeys+=it->keyGapsOver50Ms;
                    receiveGaps.push_back(it->receiveGapMaxUs);
                    decodeGaps.push_back(it->decodeGapMaxUs);
                    queueWait.push_back(it->queueMaxUs);
                }
                decoded[sender][i]+=it->decodedFrames; heights[sender][i]=it->image.height();
                if (!firstPicture[sender][i]) firstPicture[sender][i]=time.elapsed()-phaseStart;
                else maxGap[sender][i]=std::max(maxGap[sender][i],time.elapsed()-lastDecoded[sender][i]);
                lastDecoded[sender][i]=time.elapsed();
            }
        }
        QThread::msleep(1);
    };
    const auto phase=[&](Quality quality,int duration,bool disconnect) {
        for (int i=0;i<4;++i) {
            settings[i].quality=quality; settings[i].enabled=!(disconnect && i==1);
            workers[i]->configure(settings[i]); workers[i]->refresh(); if (!settings[i].enabled) peers[i]->stopVideo();
        }
        std::array<QImage,4> backgrounds;
        for (int i=0;i<4;++i) {
            backgrounds[i]=QImage(resolution(quality),QImage::Format_RGB32);
            // Spatial detail plus motion exercises large keyframes, unlike a
            // flat colour which hides reference-frame replacement under pacing.
            for (int y=0;y<backgrounds[i].height();++y) {
                auto* row=reinterpret_cast<QRgb*>(backgrounds[i].scanLine(y));
                for (int x=0;x<backgrounds[i].width();++x) {
                    const int detail=((x/8)^(y/8))*7;
                    row[x]=qRgb((x/3+detail+i*45)%256,(y/3+detail)%256,((x+y)/5+detail)%256);
                }
            }
        }
        receiveGaps.clear(); decodeGaps.clear(); queueWait.clear();
        frames=keyframes=longGaps=longKeys=0;
        const auto before=decoded; const auto encodedBefore=encodedCount;
        maxBytes={}; maxEncodeUs={}; maxDecodeUs={}; captureDrops={}; decodeDrops={};
        const auto start=time.elapsed(); qint64 nextFrame=start;
        expected=quality; phaseStart=start; firstPicture={};
        auto steady=decoded;
        qint64 steadyStart=0;
        maxGap={}; for (auto& row : lastDecoded) row.fill(start);
        while (time.elapsed()-start<duration) {
            if (!steadyStart && time.elapsed()-start>=1000) { steady=decoded; steadyStart=time.elapsed(); }
            if (time.elapsed()>=nextFrame) {
                for (int i=0;i<4;++i) if (settings[i].enabled) {
                    // Deterministic fake camera pixels enter the real codec worker and UDP transport.
                    QImage image=backgrounds[i];
                    QPainter painter(&image); painter.fillRect(QRect((time.elapsed()/8)%image.width(),image.height()/3,40,100),Qt::white); painter.end();
                    workers[i]->capture(picture(image));
                }
                nextFrame=start+((time.elapsed()-start)*30/1000+1)*1000/30+1;
            }
            tick();
        }
        if (quality==Quality::P1080) {
            require(frames && (!impaired || keyframes) && !decodeGaps.empty(),"missing 1080p decoder timing samples");
            const auto p99=[](auto& times) {
                std::sort(times.begin(),times.end());
                return times[(times.size()*99-1)/100]/1000.;
            };
            std::cout<<"timing impaired="<<impaired<<" frames="<<frames<<" keys="<<keyframes
                <<" gaps_over_50ms="<<longGaps<<" key_gaps_over_50ms="<<longKeys
                <<" samples="<<decodeGaps.size()<<" receive_p99_ms="<<p99(receiveGaps)
                <<" decode_p99_ms="<<p99(decodeGaps)<<" queue_p99_ms="<<p99(queueWait)
                <<" decode_max_ms="<<decodeGaps.back()/1000.<<'\n';
            require(receiveGaps.back()>0 && decodeGaps.back()>0 && longKeys<=keyframes && longKeys<=longGaps,
                "inconsistent video timing counters");
        }
        for (int i=0;i<4;++i) {
            std::cout<<resolution(quality).height()<<"p source "<<i<<": encoded="<<encodedCount[i]-encodedBefore[i]<<" max_bytes="<<maxBytes[i]
                <<" encode_max_us="<<maxEncodeUs[i]<<" decode_max_us="<<maxDecodeUs[i]<<" raw_drops="<<captureDrops[i]<<" decode_drops="<<decodeDrops[i]<<'\n';
            for (const auto& peer : peers[i]->takeVideo()) std::cout<<"  remote "<<peer.id<<" received="<<peer.stats.framesReceived<<" incomplete="<<peer.stats.incompleteFrames
                <<" expired="<<peer.stats.staleFrames<<" queue_drops="<<peer.stats.queueDrops<<" age_max_us="<<peer.stats.queueAgeMaxUs<<'\n';
        }
        for (int sender=0;sender<4;++sender) if (settings[sender].enabled) for (int receiver=0;receiver<4;++receiver) if (sender!=receiver)
            std::cout<<resolution(quality).height()<<"p "<<sender<<" -> "<<receiver<<": "
                <<(decoded[sender][receiver]-before[sender][receiver])*1000.0/(time.elapsed()-start)<<" decoded fps; steady_fps="
                <<(decoded[sender][receiver]-steady[sender][receiver])*1000.0/(time.elapsed()-steadyStart)
                <<" first_ms="<<firstPicture[sender][receiver]<<" max_gap_ms="
                <<std::max(maxGap[sender][receiver],time.elapsed()-lastDecoded[sender][receiver])<<'\n';
        for (int sender=0;sender<4;++sender) if (settings[sender].enabled) for (int receiver=0;receiver<4;++receiver) if (sender!=receiver) {
            if (decoded[sender][receiver]==before[sender][receiver]) std::cerr<<"camera "<<sender<<" -> "<<receiver<<" expected "<<resolution(quality).height()<<"p; decoded="<<decoded[sender][receiver]<<" previous="<<before[sender][receiver]<<'\n';
            require(decoded[sender][receiver]-before[sender][receiver]>=static_cast<quint64>(duration/100),
                "four-peer detailed H264 stream fell below 10 decoded fps at GUI polling cadence");
            require(firstPicture[sender][receiver]>0 && firstPicture[sender][receiver]<1000,"first picture took at least one second");
            require(std::max(maxGap[sender][receiver],time.elapsed()-lastDecoded[sender][receiver])<500,
                "four-peer detailed H264 stream froze for half a second");
            require(heights[sender][receiver]==resolution(quality).height(),"decoded video did not refresh to selected resolution");
        }
    };
    phase(Quality::P720,3000,false);
    phase(Quality::P1080,6000,false);
    impaired=true;
    phase(Quality::P1080,6000,false);
    impaired=false;
    for (auto& peer : peers) {
        const auto paths=peer->takeVideo();
        require(paths.size()==3,"missing recipient in video feedback test");
        for (const auto& path : paths) {
            const auto& report=path.stats.feedback;
            require(report.sequence && report.quality==Quality::P1080 && report.durationMs>=5000 &&
                report.received && report.decoded && path.stats.outgoing.completed,
                "four-person jam did not report remote video health to its sender");
        }
    }
    require(uplinks.size()==4,"video impairment missed a sender");
    for (const auto& [id,link] : uplinks) require(link.lost,"missing fragment injection did not run");
    network.datagramForwarder={};
    phase(Quality::P480,1800,true);
    phase(Quality::P720,3000,false);
    // Stop reading the presentation mailbox for longer than the six-frame
    // queue capacity. Transport and decoding must keep progressing throughout.
    const auto stalled=time.elapsed();
    qint64 nextPicture=stalled;
    nextGuiMs=stalled+1000;
    QImage image(resolution(Quality::P720),QImage::Format_RGB32);
    while (time.elapsed()-stalled<800) {
        if (time.elapsed()>=nextPicture) {
            image.fill(QColor(45,90,100+int(nextPicture%100)));
            for (auto& worker : workers) worker->capture(picture(image));
            nextPicture+=34;
        }
        tick();
    }
    for (auto& worker : workers) {
        const auto result=worker->take();
        require(result.encodedFrames>=8 && result.decoded.size()==3,"paused display blocked webcam transport");
        for (auto& stream : result.decoded)
            require(stream.decodedFrames>=8,"paused display blocked a remote decoder");
    }
    // Four real senders. Only receiver 1 loses video from sources 0 (1080p)
    // and 2 (720p). Exercise the signed return path and the sender policy.
    std::array<int,4> losses{};
    network.datagramForwarder=[&](const QString&,const QString& to,const QByteArray& data,CandidateNetwork::Delivery deliver) {
        if (data.startsWith("J2VC") && data.size()>=48 && data[5]==1 && !data[7] &&
            jam2::control_protocol::peerIdFromToken(to)==ids[1] &&
            qFromBigEndian<quint16>(data.constData()+44)==0 && qFromBigEndian<quint64>(data.constData()+32)%5==0) {
            const auto sender=qFromBigEndian<quint64>(data.constData()+24);
            for (int i : {0,2}) if (sender==ids[i]) { ++losses[i]; return; }
        }
        deliver(data);
    };
    settings[0].quality=Quality::P1080;
    workers[0]->configure(settings[0]);
    std::array<QVideoFrame,4> cameras;
    for (int i=0;i<4;++i) {
        // Exercise both NV12 ranges alongside two RGB cameras in the same jam.
        if (i==0 || i==2) {
            QVideoFrameFormat format(resolution(settings[i].quality),QVideoFrameFormat::Format_NV12);
            format.setColorRange(i==0 ? QVideoFrameFormat::ColorRange_Full : QVideoFrameFormat::ColorRange_Video);
            cameras[i]=QVideoFrame(format);
            require(cameras[i].map(QVideoFrame::WriteOnly),"map four-peer NV12 input");
            std::memset(cameras[i].bits(0),90+i*20,cameras[i].mappedBytes(0));
            std::memset(cameras[i].bits(1),128,cameras[i].mappedBytes(1));
            cameras[i].unmap();
            continue;
        }
        QImage pixels(resolution(settings[i].quality),QImage::Format_RGB32);
        pixels.fill(QColor(60,110,140+i*20));
        cameras[i]=picture(pixels);
    }
    QualityPolicy policy;
    policy.select(Quality::P1080);
    const auto start=time.elapsed();
    qint64 nextCheck=start;
    nextPicture=start;
    quint64 captured=0;
    bool reduced=false;
    while (time.elapsed()-start<26500 && !reduced) {
        if (time.elapsed()>=nextPicture) {
            for (int i=0;i<4;++i) workers[i]->capture(cameras[i]);
            ++captured;
            nextPicture=start+captured*1000/30;
        }
        tick();
        if (time.elapsed()<nextCheck) continue;
        nextCheck=time.elapsed()+kVideoWindowMs;
        std::vector<QualityPolicy::Peer> paths;
        for (int i=0;i<4;++i) for (const auto& path : peers[i]->takeVideo()) {
            const auto& report=path.stats.feedback;
            require(!report.requestReduction || (i==0 && path.id==ids[1]),"receiver targeted the wrong source or multiple sources");
            if (i==0) paths.push_back({path.id,path.stats.outgoing,report});
        }
        if (const auto decision=policy.observe(time.elapsed(),{captured,encodedCount[0],captureDrops[0],0},paths)) {
            require(time.elapsed()-start>=15000 && decision->affected==1 && decision->peer==ids[1] &&
                decision->report.requestReduction && policy.effective()==Quality::P720,
                "one struggling receiver did not produce a measured 1080p to 720p reduction");
            reduced=true;
        }
    }
    network.datagramForwarder={};
    require(nativeCount[0]>=30 && nativeCount[2]>=30,"full or limited NV12 camera failed to stay on the native path");
    require(losses[0] && losses[2] && reduced,"sustained selective video loss did not trigger a targeted reduction");
    for (auto& peer : peers) { peer->setVideoEndpoint({}); peer->stopVideo(); }
    const auto drainStart=time.elapsed(); while (time.elapsed()-drainStart<300) { pump(); QThread::msleep(1); }
    checkAudio();
    for (int i=0;i<4;++i) for (int j=0;j<4;++j) if (i!=j) std::cout<<"H264 path "<<i<<" -> "<<j<<": "<<decoded[i][j]<<" decoded frames\n";
}
