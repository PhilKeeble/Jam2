#include "WebcamCodecMesh.hpp"
#include "WebcamWorker.hpp"
#include <QElapsedTimer>
#include <QPainter>
#include <QThread>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool okay,const char* message) { if (!okay) throw std::runtime_error(message); }
}
void runWebcamCodecMesh(std::array<std::unique_ptr<jam2::application::UdpMultiplexTransport>,4>& peers,
    const std::array<quint64,4>& ids,const std::function<void()>& pump,const std::function<void()>& audio,
    const std::function<void()>& checkAudio) {
    using namespace jam2::video;
    std::array<Worker,4> workers;
    std::array<std::array<quint64,4>,4> decoded{};
    std::array<std::array<int,4>,4> heights{};
    std::array<Settings,4> settings;
    for (int i=0;i<4;++i) {
        QList<quint64> remote; for (int j=0;j<4;++j) if (j!=i) remote.push_back(ids[j]);
        workers[i].retain(remote); settings[i]={true,{},Quality::P720}; workers[i].configure(settings[i]);
    }
    QElapsedTimer time; time.start(); qint64 nextAudioUs=0;
    const auto tick=[&] {
        const auto now=time.nsecsElapsed()/1000;
        if (now>=nextAudioUs) { audio(); nextAudioUs+=2667; }
        pump();
        for (int i=0;i<4;++i) {
            if (peers[i]->takeVideoRefreshRequest()) workers[i].refresh();
            for (auto& peer : peers[i]->takeVideo()) if (peer.frame) workers[i].receive(peer.id,std::move(*peer.frame));
            auto result=workers[i].take(); require(result.error.isEmpty(),qPrintable(result.error));
            if (result.encoded) peers[i]->submitVideo(std::move(*result.encoded));
            for (auto it=result.decoded.begin();it!=result.decoded.end();++it) {
                if (!it->error.isEmpty()) { peers[i]->requestVideoRefresh(); continue; }
                if (it->image.isNull()) continue;
                int sender=-1; for (int j=0;j<4;++j) if (ids[j]==it.key()) sender=j;
                require(sender>=0 && sender!=i,"decoded camera has an invalid mesh identity");
                ++decoded[sender][i]; heights[sender][i]=it->image.height();
            }
        }
        QThread::msleep(1);
    };
    const auto phase=[&](Quality quality,int duration,bool disconnect) {
        for (int i=0;i<4;++i) {
            settings[i].quality=quality; settings[i].enabled=!(disconnect && i==1);
            workers[i].configure(settings[i]); workers[i].refresh(); if (!settings[i].enabled) peers[i]->stopVideo();
        }
        const auto before=decoded; const auto start=time.elapsed(); qint64 nextFrame=start;
        while (time.elapsed()-start<duration) {
            if (time.elapsed()>=nextFrame) {
                for (int i=0;i<4;++i) if (settings[i].enabled) {
                    // Deterministic fake camera pixels enter the real codec worker and UDP transport.
                    QImage image(resolution(quality),QImage::Format_RGB32); image.fill(QColor::fromHsv(i*75,160,170));
                    QPainter painter(&image); painter.fillRect(QRect((time.elapsed()/8)%image.width(),image.height()/3,40,100),Qt::white); painter.end();
                    workers[i].capture(std::move(image));
                }
                nextFrame=time.elapsed()+33;
            }
            tick();
        }
        for (int sender=0;sender<4;++sender) if (settings[sender].enabled) for (int receiver=0;receiver<4;++receiver) if (sender!=receiver) {
            if (decoded[sender][receiver]==before[sender][receiver]) std::cerr<<"camera "<<sender<<" -> "<<receiver<<" expected "<<resolution(quality).height()<<"p; decoded="<<decoded[sender][receiver]<<" previous="<<before[sender][receiver]<<'\n';
            require(decoded[sender][receiver]>before[sender][receiver],"four-peer native H264 stream failed to decode after a camera/quality change");
            require(heights[sender][receiver]==resolution(quality).height(),"decoded video did not refresh to selected resolution");
        }
    };
    phase(Quality::P720,1800,false);
    phase(Quality::P1080,2200,false);
    phase(Quality::P480,1800,true);
    phase(Quality::P720,1800,false);
    for (auto& peer : peers) peer->stopVideo();
    const auto drainStart=time.elapsed(); while (time.elapsed()-drainStart<300) { pump(); QThread::msleep(1); }
    checkAudio();
    for (int i=0;i<4;++i) for (int j=0;j<4;++j) if (i!=j) std::cout<<"H264 path "<<i<<" -> "<<j<<": "<<decoded[i][j]<<" decoded frames\n";
}
