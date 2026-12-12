#include "UdpCandidateNetwork.hpp"
#include "WebcamCodecMesh.hpp"
#include "UdpMultiplexTransport.hpp"
#include "ControlClient.hpp"
#include "ControlServer.hpp"
#include "PeerName.hpp"
#include "PeerBootstrap.hpp"
#include "protocol.hpp"
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QThread>
#include <QUdpSocket>
#include <QtEndian>
#include <array>
#include <cerrno>
#include <iostream>
#include <memory>
#include <set>

using namespace jam2::application;
namespace {
void require(bool okay,const char* why) { if (!okay) throw std::runtime_error(why); }
QString token(int i) { return QString(32,QChar('1'+i)); }
quint64 id(int i) { return *jam2::control_protocol::peerIdFromToken(token(i)); }
QString nonce() { return QString::fromLatin1(jam2::control_protocol::randomNonce().toHex()); }
}
int main(int argc,char** argv)
{
    QCoreApplication app(argc,argv);
    try {
        const bool codec=app.arguments().contains("--webcam-codec");
        const bool webcam=app.arguments().contains("--webcam") || codec;
        const bool queued=app.arguments().contains("--queued");
        const bool stun=app.arguments().contains("--stun");
        QUdpSocket discovery;
        int stunRequests=0;
        if (stun) {
            require(discovery.bind(QHostAddress::LocalHost,0),"bind fake STUN discovery");
            QObject::connect(&discovery,&QUdpSocket::readyRead,[&] {
                while (discovery.hasPendingDatagrams()) {
                    QByteArray request(512,Qt::Uninitialized); QHostAddress source; quint16 port;
                    const auto count=discovery.readDatagram(request.data(),request.size(),&source,&port);
                    require(count==20,"STUN request must be a binding request"); ++stunRequests;
                    QByteArray response(32,'\0');
                    qToBigEndian<quint16>(0x0101,response.data()); qToBigEndian<quint16>(12,response.data()+2);
                    qToBigEndian<quint32>(0x2112a442,response.data()+4);
                    std::copy_n(request.data()+8,12,response.data()+8);
                    qToBigEndian<quint16>(0x0020,response.data()+20); qToBigEndian<quint16>(8,response.data()+22);
                    response[25]=1; qToBigEndian<quint16>(port^0x2112,response.data()+26);
                    qToBigEndian<quint32>(source.toIPv4Address()^0x2112a442,response.data()+28);
                    require(discovery.writeDatagram(response,source,port)==response.size(),"reply to STUN discovery");
                }
            });
        }
        const QString session="0123456789abcdef",key="0123456789abcdef0123456789abcdef";
        const auto keyBytes=QByteArray::fromHex(key.toLatin1());
        std::array<std::uint8_t,16> nativeKey{}; std::copy(keyBytes.begin(),keyBytes.end(),nativeKey.begin());
        std::array<std::unique_ptr<UdpMultiplexTransport>,4> peers;
        std::array<std::unique_ptr<ControlClient>,4> clients;
        std::array<bool,4> attached{};
        std::array<int,4> repaired{};
        ControlServer host;
        require(host.listenViaTransport(session,key),"configure creator typed control");
        std::set<QString> authenticated;
        int failures=0;
        bool holdAdmission=true;
        for (int i=0;i<4;++i) {
            peers[i]=std::make_unique<UdpMultiplexTransport>(); clients[i]=std::make_unique<ControlClient>();
            clients[i]->setPeerName(*PeerName::fromInput(i==0 ? "Alice" : i==1 ? "Alex" : i==2 ? "Élodie" : "Alex"));
            peers[i]->onPairFailure=[&](const QString&,const QString&,const QString& reason) { ++failures; std::cerr << reason.toStdString() << '\n'; };
            peers[i]->onLinkReady=[&,i](const QString& peer) { if (i && peer==token(0)) peers[i]->openStream(peer,UdpMuxChannel::Control); };
            peers[i]->onStreamReady=[&,i](const QString& peer,UdpMuxChannel channel,ControlConnection::Pointer connection,bool incoming) {
                require(channel==UdpMuxChannel::Control,"unexpected logical channel");
                if (i==0 && incoming) { host.acceptTransport(connection); return; }
                require(i && !incoming && peer==token(0),"unexpected direct logical stream");
                const auto observed=peers[i]->observedEndpoint(peer); require(bool(observed),"direct observed endpoint missing");
                clients[i]->connectViaTransport(connection,session,key,token(i),QString::fromStdString(jam2::endpoint_to_string(*observed)));
            };
            peers[i]->onLinkStalled=[&,i](const QString& peer) {
                if (i && peer!=token(0)) { ++repaired[i]; clients[i]->send({{"type","session.udp.recover"},{"peer",peer}}); }
            };
        }
        host.onAuthenticated=[&](const QString& peer,const ControlServer::AuthenticatedPeer& message) {
            require(message.name.text()==(peer==token(2) ? QString::fromUtf8("Élodie") : QStringLiteral("Alex")),"join name not authenticated");
            if (holdAdmission || !authenticated.insert(peer).second) return;
            peers[0]->admitPeer(peer);
            for (const auto& other : authenticated) if (other!=peer) peers[0]->introduce(peer,other,nonce());
        };
        host.onMessage=[&](const QString& peer,const QJsonObject& message) {
            if (message.value("type")=="session.udp.recover") peers[0]->introduce(peer,message.value("peer").toString(),nonce());
        };
        UdpMultiplexTransport::Config creator;
        if (queued) creator.receiveModel=UdpMultiplexTransport::ReceiveModel::QueuedWorker;
        creator.creator=true; creator.strategy=stun ? jam2::ConnectionStrategy::Stun : jam2::ConnectionStrategy::Direct;
        creator.stunServer={"127.0.0.1",discovery.localPort()}; creator.bindHost="127.0.0.1";
        creator.socketBuffers={32768,65536};
        creator.pendingAdmissionTimeoutMs=1000;
        creator.localToken=token(0); creator.sessionHex=session; creator.keyHex=key; creator.linkRepairSilenceMs=1000;
        QString error;
        { UdpMultiplexTransport invalid; auto bad=creator; bad.socketBuffers.sendBytes=0;
          require(!invalid.start(bad,error) && !invalid.snapshot().running,"invalid socket buffer configuration retained resources"); }
        const bool started=peers[0]->start(creator,error);
        require(started,error.toUtf8().constData());
        QElapsedTimer ready; ready.start();
        while (!peers[0]->bootstrapEndpoint() && ready.elapsed()<3000) { QCoreApplication::processEvents(); QThread::msleep(1); }
        const auto actual=peers[0]->bootstrapEndpoint(); require(bool(actual),"forwarded creator port not ready");
        // macOS only binds assigned loopback addresses. Model peers without
        // a shared LAN explicitly, keeping every public path inside the proxy
        // on all platforms instead of relying on unassigned 127.0.0.x aliases.
        CandidateNetwork network(actual->port, CandidateNetwork::IsolatedHosts{0x0123456789abcdefULL, keyBytes});
        network.impairMultiplex=false;
        std::set<std::pair<int,int>> audioPaths;
        std::array<quint64,4> sentAudio{};
        std::array<std::array<quint64,4>,4> receivedAudio{};
        std::array<std::array<quint32,4>,4> lastAudioSequence{};
        auto pump=[&] {
            network.pump(); QCoreApplication::processEvents(QEventLoop::AllEvents,5);
            for (int i=0;i<4;++i) if (attached[i]) {
                std::array<std::uint8_t,jam2::NetworkDatagramTransport::kReceiveBufferBytes> buffer;
                for (int work=0;work<32;++work) {
                    const auto packet=peers[i]->receiveFor(buffer,0,nullptr); if (!packet) break;
                    const auto parsed=jam2::protocol::parse_packet(std::span(buffer).first(packet->size),nativeKey,0x0123456789abcdefULL,jam2::NetworkAudioFormat::Pcm24Mono);
                    require(bool(parsed),"native bytes altered by direct multiplex");
                    if (parsed.header.type==jam2::protocol::PacketType::Audio) {
                        const int sender=static_cast<int>(parsed.header.timing_value)-1;
                        require(sender>=0 && sender<4 && buffer[jam2::protocol::kHeaderSize]==sender+1,"native audio payload altered");
                        audioPaths.insert({sender,i}); ++receivedAudio[sender][i];
                        if (webcam) require(parsed.header.sequence>lastAudioSequence[sender][i],"video load reordered or duplicated native audio");
                        lastAudioSequence[sender][i]=parsed.header.sequence;
                    }
                }
            }
        };
        auto until=[&](auto predicate,const char* why,int timeout=15000) {
            QElapsedTimer timer; timer.start();
            do { pump(); if (predicate()) return; QThread::msleep(1); } while (timer.elapsed()<timeout);
            for (int i=0;i<4;++i) for (const auto& link : peers[i]->snapshot().links)
                std::cerr << i << ' ' << link.peer.toStdString() << " phase=" << static_cast<int>(link.phase) << " attempt=" << link.attempt << " hello=" << link.receivedHello << " ack=" << link.receivedAck << '\n';
            throw std::runtime_error(why);
        };
        QUdpSocket pending;
        require(pending.bind(QHostAddress::LocalHost,0),"bind unauthenticated attempt source");
        for (int attempt=0;attempt<32;++attempt) {
            PeerBootstrapMessage message; message.kind=PeerBootstrapKind::Join;
            message.session=0x0123456789abcdefULL;
            message.sender=QStringLiteral("%1cccccccccccccccc").arg(100+attempt,16,16,QChar('0'));
            message.request=nonce(); const auto packet=encodePeerBootstrap(message,keyBytes);
            require(pending.writeDatagram(packet,QHostAddress::LocalHost,actual->port)==packet.size(),"send bounded pending probe");
        }
        until([&] { const auto state=peers[0]->snapshot();
            return state.links.size()==8 && state.bootstrapRejected>=24;
        },"pending bootstrap attempts exceeded their limit");
        until([&] { return peers[0]->snapshot().links.empty(); },
            "failed unauthenticated attempts were retained",7000);
        auto held=creator; held.creator=false; held.localToken=token(1); held.server={"127.0.0.1",network.port()};
        require(peers[1]->start(held,error),error.toUtf8().constData());
        until([&] { return clients[1]->isConnected(); },"pending admission did not reach control authentication");
        until([&] { return peers[0]->snapshot().pendingAdmissionTimeouts==1; },
            "unadmitted active physical link never expired");
        clients[1]->close(); peers[1]->stop(); holdAdmission=false;
        require(failures==8,"unproved joins did not report exactly eight terminal proof failures");
        failures=0;
        for (int i=1;i<4;++i) {
            auto join=creator; join.creator=false; join.localToken=token(i); join.server={"127.0.0.1",network.port()};
            require(peers[i]->start(join,error),error.toUtf8().constData());
            until([&] { return authenticated.contains(token(i)); },"direct authenticated join failed");
            if (i==1) for (int j=0;j<2;++j) { peers[j]->receiverAttached(); attached[j]=true; }
            else { peers[i]->receiverAttached(); attached[i]=true; }
        }
        until([&] {
            for (int i=0;i<4;++i) for (int j=0;j<4;++j) if (i!=j && !peers[i]->peerEndpoint(id(j))) return false;
            return true;
        },"direct four-peer mesh failed to converge after socket rotation");
        require(network.isolatedCandidates>0, "isolated public candidate path was not exercised");
        require(network.dropped>0 && failures==0,"first failed socket attempts were not recovered");
        std::array<std::map<QString,std::string>,4> original;
        for (int i=0;i<4;++i) {
            const auto state=peers[i]->snapshot();
            require(state.signalSendBufferBytes>=32768 && state.signalReceiveBufferBytes>=65536,"bootstrap socket ignored explicit buffer tuning");
            require(state.physicalSocketCount==static_cast<quint64>(i==0 ? 1 : 3),"shared creator socket was duplicated");
            require(!state.usesRendezvous,"direct transport used an external rendezvous");
            for (const auto& link : state.links) {
                require(link.sendBufferBytes>=32768 && link.receiveBufferBytes>=65536,"rotatable peer socket ignored explicit buffer tuning");
                require(link.route == QStringLiteral("public"), "isolated peers bypassed the impaired public path through LAN");
                original[i][link.peer]=jam2::endpoint_to_string(link.local);
                if (i && link.peer!=token(0)) require(link.attempt>=2,"failed peer socket pair was not rotated");
            }
        }
        auto sendAudio=[&] {
            for (int i=0;i<4;++i) {
                std::array<std::uint8_t,384> payload{}; payload[0]=static_cast<std::uint8_t>(i+1);
                const auto packet=jam2::protocol::encode_packet({jam2::protocol::PacketType::Audio,0x0123456789abcdefULL,static_cast<quint32>(++sentAudio[i]),static_cast<quint64>(i+1)},payload,nativeKey,jam2::NetworkAudioFormat::Pcm24Mono);
                for (int j=0;j<4;++j) if (i!=j) peers[i]->sendToPeer(id(j),{},packet);
            }
        };
        sendAudio(); until([&] { return audioPaths.size()==12; },"not all twelve native audio paths delivered");
        if (codec) {
            runWebcamCodecMesh(network,peers,{id(0),id(1),id(2),id(3)},pump,sendAudio,[&] {
                for (int i=0;i<4;++i) for (int j=0;j<4;++j) if (i!=j)
                    require(receivedAudio[i][j]==sentAudio[i],"native H264 camera load lost an audio packet on one of twelve mesh paths");
            });
        } else if (webcam) {
            using jam2::video::Quality;
            std::array<std::array<quint64,4>,4> videoFrames{};
            quint64 videoPackets=0, videoDropped=0, videoReordered=0;
            bool impair=false; QByteArray heldVideo; CandidateNetwork::Delivery heldDelivery;
            network.datagramForwarder=[&](const QString&,const QString&,const QByteArray& data,CandidateNetwork::Delivery deliver) {
                if (!data.startsWith("J2VC") || data[5]!=1) { deliver(data); return; }
                ++videoPackets;
                if (impair && videoPackets%37==0) { ++videoDropped; return; }
                if (impair && videoPackets%41==0 && heldVideo.isEmpty()) { heldVideo=data; heldDelivery=std::move(deliver); return; }
                deliver(data);
                if (!heldVideo.isEmpty()) { heldDelivery(heldVideo); heldVideo.clear(); heldDelivery={}; ++videoReordered; }
            };
            const auto collect=[&] {
                for (int i=0;i<4;++i) for (auto& peer : peers[i]->takeVideo()) if (peer.frame) {
                    int sender=-1; for (int j=0;j<4;++j) if (id(j)==peer.id) sender=j;
                    require(sender>=0 && sender!=i,"video delivered with wrong peer identity");
                    require(!peer.frame->bytes.isEmpty() && peer.frame->bytes[0]==sender+1,"reassembled video was corrupted");
                    ++videoFrames[sender][i];
                }
            };
            auto phase=[&](Quality quality,int duration,bool enabled) {
                QElapsedTimer timer; timer.start(); qint64 nextAudioUs=0,nextVideoMs=0;
                while (timer.elapsed()<duration) {
                    const auto now=timer.nsecsElapsed()/1000;
                    if (now>=nextAudioUs) { sendAudio(); nextAudioUs+=2667; }
                    if (enabled && timer.elapsed()>=nextVideoMs) {
                        const int count=quality==Quality::P1080 ? 12*1024 : quality==Quality::P720 ? 4*1024 : 2*1024;
                        for (int i=0;i<4;++i) peers[i]->submitVideo({QByteArray(count,static_cast<char>(i+1)),quality,true});
                        nextVideoMs+=33;
                    }
                    pump(); collect(); QThread::msleep(1);
                }
                QElapsedTimer drain; drain.start();
                while (drain.elapsed()<300) { pump(); collect(); QThread::msleep(1); }
                for (int i=0;i<4;++i) for (int j=0;j<4;++j) if (i!=j)
                    require(receivedAudio[i][j]==sentAudio[i],"video traffic lost or blocked an audio packet on one of twelve mesh paths");
            };
            phase(Quality::P720,1000,false); // Baseline under the identical audio producer and measurement.
            for (auto quality : {Quality::P720,Quality::P1080,Quality::P480}) phase(quality,1200,true);
            for (int i=0;i<4;++i) {
                for (const auto& peer : peers[i]->takeVideo()) std::cout<<"video peer "<<i<<" remote "<<peer.id<<" tx="<<peer.stats.packetsSent<<" rx="<<peer.stats.packetsReceived<<" complete="<<peer.stats.framesReceived<<" rejected="<<peer.stats.rejectedPackets<<" expired="<<peer.stats.staleFrames<<" audio_deferrals="<<peer.stats.audioDeferrals<<'\n';
                for (int j=0;j<4;++j) if (i!=j) { std::cout<<"video path "<<i<<"->"<<j<<" frames="<<videoFrames[i][j]<<'\n'; require(videoFrames[i][j]>3,"a remote camera starved during four-peer audio flow"); }
            }
            const auto beforeBurst=videoFrames;
            for (int i=0;i<4;++i) for (int frame=0;frame<6;++frame)
                peers[i]->submitVideo({QByteArray(2048,static_cast<char>(i+1)),Quality::P720,frame==0});
            QElapsedTimer burstAudio; burstAudio.start(); qint64 nextBurstAudioUs=0;
            until([&] {
                if (burstAudio.nsecsElapsed()/1000>=nextBurstAudioUs) { sendAudio(); nextBurstAudioUs+=2667; }
                collect();
                for (int i=0;i<4;++i) for (int j=0;j<4;++j) if (i!=j && videoFrames[i][j]<beforeBurst[i][j]+6) return false;
                return true;
            },"bounded encoded burst skipped a reference picture on a four-peer edge",2000);
            impair=true; phase(Quality::P720,1200,true); impair=false;
            require(videoDropped>0 && videoReordered>0,"video impairment injection did not run");
            peers[1]->stopVideo();
            until([&] { collect(); for (int i : {0,2,3}) for (auto& peer : peers[i]->takeVideo()) if (peer.id==id(1) && peer.stats.receiving) return false; return true; },"camera off did not clear receivers");
            auto before=videoFrames; phase(Quality::P1080,1200,true);
            for (int i : {0,2,3}) require(videoFrames[1][i]>before[1][i],"camera reconnection failed to refresh the stream");
            peers[2]->requestVideoRefresh();
            std::array<bool,4> refreshed{};
            until([&] { for (int i : {0,1,3}) refreshed[i]=peers[i]->takeVideoRefreshRequest() || refreshed[i]; return refreshed[0] && refreshed[1] && refreshed[3]; },"refresh request did not reach every remote sender");
            for (auto& peer : peers) peer->stopVideo();
            network.datagramForwarder={};
            std::cout<<"four cameras: 720p/1080p/480p, video loss/reorder, stop/reconnect and refresh; all twelve audio paths preserved exact packet counts\n";
        }
        network.blockCurrentPair(token(1),token(2)); audioPaths.clear();
        QElapsedTimer traffic; traffic.start(); qint64 nextAudio=0;
        until([&] {
            if (traffic.elapsed()>=nextAudio) { sendAudio(); nextAudio=traffic.elapsed()+50; }
            const auto one=peers[1]->snapshot(),two=peers[2]->snapshot();
            const auto changed=[&](const auto& state,const QString& partner,int index) {
                for (const auto& link : state.links) if (link.peer==partner)
                    return link.phase==UdpMultiplexTransport::LinkPhase::Active && jam2::endpoint_to_string(link.local)!=original[index].at(partner);
                return false;
            };
            return changed(one,token(2),1) && changed(two,token(1),2);
        },"only-failed-pair direct recovery did not rotate sockets",20000);
        for (int i=0;i<4;++i) for (const auto& link : peers[i]->snapshot().links) {
            require(link.sendBufferBytes>=32768 && link.receiveBufferBytes>=65536,
                "socket rotation lost the requested OS buffer tuning");
            if ((i==1 && link.peer==token(2)) || (i==2 && link.peer==token(1))) continue;
            require(jam2::endpoint_to_string(link.local)==original[i].at(link.peer),"failed B-C recovery rotated a healthy socket");
        }
        require(stunRequests==(stun ? 1 : 0),"STUN must only discover the creator endpoint once");
        const auto finalEndpoint=peers[0]->bootstrapEndpoint();
        require(finalEndpoint && finalEndpoint->host==actual->host && finalEndpoint->port==actual->port,"creator forwarded port changed");
        audioPaths.clear(); sendAudio(); until([&] { return audioPaths.size()==12; },"native audio paths not restored after recovery");
        // Reproduce an invalid socket following an adapter change through the
        // same owner recovery entry used by native send/receive errors.
#if defined(_WIN32)
        const int socketError = WSAEINVAL, invalidPacket = WSAEMSGSIZE;
#else
        const int socketError = EBADF, invalidPacket = EMSGSIZE;
#endif
        for (int recovering : {1, 0, 1}) {
            std::array<UdpMultiplexTransport::Snapshot,4> before;
            for (int i=0;i<4;++i) before[i]=peers[i]->snapshot();
            require(!peers[recovering]->recoverSocket(id(recovering ? 0 : 1),invalidPacket),
                "invalid packet errors must not be disguised as interface recovery");
            require(peers[recovering]->recoverSocket(id(recovering ? 0 : 1),socketError),
                "interface loss did not schedule physical socket recovery");
            until([&] { return peers[recovering]->snapshot().socketRecreations > before[recovering].socketRecreations; },
                "interface socket was not recreated");
            audioPaths.clear(); sendAudio();
            until([&] { return audioPaths.size()==12; }, "socket recreation failed to restore twelve exact audio paths");
            for (int i=0;i<4;++i) {
                const auto after=peers[i]->snapshot();
                require(after.running && after.links.size()==3,"socket loss changed membership or stopped the transport");
                for (const auto& prior : before[i].links) {
                    const auto found=std::find_if(after.links.begin(),after.links.end(),[&](const auto& link) { return link.peer==prior.peer; });
                    require(found!=after.links.end() && found->phase==UdpMultiplexTransport::LinkPhase::Active &&
                        found->local.host==prior.local.host && found->local.port==prior.local.port &&
                        found->controlStream==prior.controlStream && found->introduction==prior.introduction,
                        "socket recovery replaced an authenticated identity, stream or bound port");
                }
                if (i!=recovering) require(after.socketRecreations==before[i].socketRecreations,
                    "one interface failure recreated another participant's socket");
            }
        }
        require(authenticated.size()==3 && failures==0,"interface recovery created a ghost or repeated admission");
        require(peers[0]->recoverSocket(id(1),socketError),"schedule creator recovery before shutdown");
        for (int i=0;i<4;++i) if (attached[i]) peers[i]->receiverDetached();
        for (int i=3;i>=0;--i) peers[i]->stop();
        // A cancelled repair must release its old socket before a new session
        // binds the same explicitly forwarded creator port.
        creator.bindPort=actual->port;
        const bool restarted=peers[0]->start(creator,error);
        require(restarted,error.toUtf8().constData());
        until([&] { return peers[0]->snapshot().registered; },"restart after cancelled socket recovery did not register");
        require(peers[0]->snapshot().links.empty(),"cancelled recovery leaked old peer membership into restart");
        peers[0]->stop();
        std::cout << "four-peer direct multiplex: named authentication, no rendezvous, twelve native paths and isolated socket rotation passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr << "FAIL: " << e.what() << '\n'; return 1; }
}
