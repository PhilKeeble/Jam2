#include "WebcamController.hpp"
#include "GuiControlContract.hpp"
#include "LiveVideoChannel.hpp"
#include <QDialogButtonBox>
#include <QLabel>
#include <QVBoxLayout>
#include <QJsonObject>
#include <QJsonDocument>
#include <QJsonArray>
#include <QPushButton>

namespace jam2::gui {
WebcamController::WebcamController(SharedSessionController& session,QWidget& window)
    : QObject(&window),session_(session),window_(window),views_(window) {
    clock_.start();
    session_.setVideoEndpoint(worker_);
    capture_.setSender([worker=worker_](const QVideoFrame& image) { worker->capture(image); });
    views_.onSettings=[this] { showSettings(); };
    views_.onRefresh=[this] { capture_.refresh(); worker_->refresh(); session_.requestVideoRefresh(); };
    connect(&capture_,&video::Capture::frameReady,this,[this](const QVideoFrame& image) {
        local_=image;
    });
    connect(&capture_,&video::Capture::statusChanged,this,[this](const QString& status) {
        cameraStatus_=status; if (onLog) onLog(QStringLiteral("Webcam: ")+status);
    });
    poll_.setTimerType(Qt::PreciseTimer); poll_.setInterval(16); connect(&poll_,&QTimer::timeout,this,[this] { poll(); });
}
WebcamController::~WebcamController() { poll_.stop(); capture_.configure({}); worker_->configure({}); session_.stopVideo(); session_.setVideoEndpoint({}); }
void WebcamController::configure(video::Settings settings) {
    if (!video::validQuality(static_cast<int>(settings.quality))) settings.quality=video::Quality::P720;
    settings_=std::move(settings); quality_.select(settings_.quality); constraintReason_.clear();
    applyCapture();
    if (onStateChanged) onStateChanged(toggleState());
    updateViews();
}
void WebcamController::applyCapture() {
    quality_.resetMeasurements(); nextHealthSample_=0;
    auto capture=settings_; capture.enabled=capture.enabled && active_; capture.quality=quality_.effective();
    capture_.configure(capture); worker_->configure(capture); session_.stopVideo();
    if (settings_.deviceId.isEmpty() && !capture_.settings().deviceId.isEmpty()) settings_.deviceId=capture_.settings().deviceId;
    local_={}; encoderStats_={};
}
void WebcamController::sessionChanged(const SharedSessionController::Snapshot& snapshot) {
    const bool active=(snapshot.role==SharedSessionController::Role::Creator || snapshot.role==SharedSessionController::Role::Joiner) &&
        snapshot.lifecycle!=SharedSessionController::Lifecycle::Failed && snapshot.lifecycle!=SharedSessionController::Lifecycle::Inactive;
    names_.clear();
    for (const auto& peer : snapshot.peers) if (peer.peerId!=snapshot.localPeerId) names_[peer.peerId]=peer.name.text();
    if (active_!=active) {
        active_=active; applyCapture();
        streamRates_.clear(); lastRateSample_=clock_.elapsed(); nextVideoLog_=0;
        previousCapture_=capture_.frames(); previousEncoded_=encodedFrames_; captureFps_=encodeFps_=0;
        if (onStateChanged) onStateChanged(toggleState());
        if (active_) { poll_.start(); updateViews(); }
        else { poll_.stop(); remote_.clear(); views_.setVideos(false,{}); }
    }
}
void WebcamController::toggleEnabled() {
    if (!active_) return;
    auto next=settings_; next.enabled=!next.enabled; configure(std::move(next));
}
void WebcamController::showSettings() {
    if (settingsOpen_) return;
    settingsOpen_=true;
    QDialog dialog(&window_); dialog.setObjectName(QStringLiteral("WebcamSettingsDialog")); dialog.setWindowTitle(QStringLiteral("Webcam"));
    auto* layout=new QVBoxLayout(&dialog);
    auto* editor=new WebcamSettingsWidget(settings_,&dialog,&capture_); layout->addWidget(editor);
    editor->onChanged=[this](video::Settings settings) { configure(std::move(settings)); };
    auto* status=new QLabel(&dialog); status->setWordWrap(true);
    status->setText(constraintReason_.isEmpty() ? QStringLiteral("Changes apply immediately during the jam.") : constraintReason_); layout->addWidget(status);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close,&dialog); layout->addWidget(buttons);
    registerGuiControl(*buttons->button(QDialogButtonBox::Close),QStringLiteral("webcam.settings.close"),QStringLiteral("webcam.settings-dialog"),GuiControlAvailability::Modal);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    dialog.exec(); settingsOpen_=false;
}
QJsonObject WebcamController::diagnostics() const { return diagnostics_; }
void WebcamController::reduceQuality(const video::QualityPolicy::Decision& d) {
    const auto& r=d.report;
    const auto reason=d.encoder ? QStringLiteral("encoder overload") :
        r.sequence ? QStringLiteral("receiver reported impaired video") : QStringLiteral("video transmission failures");
    const auto limit=video::QualityPolicy::threshold(d.from);
    constraintReason_=QStringLiteral("Video reduced to %1p after %2 consecutive five-second windows of %3. Selected maximum %4p.")
        .arg(video::resolution(quality_.effective()).height()).arg(limit.windows).arg(reason)
        .arg(video::resolution(settings_.quality).height());
    auto detail=QStringLiteral(" window_ms=%1 captured=%2 encoded=%3 replaced=%4 slow_encodes=%5")
        .arg(d.elapsedMs).arg(d.source.captured).arg(d.source.encoded).arg(d.source.replaced).arg(d.source.slow);
    if (!d.encoder) {
        detail+=QStringLiteral(" affected=%1/%2 example_peer=%3 sent=%4 failed=%5 send_freezes=%6")
            .arg(d.affected).arg(d.recipients).arg(d.peer).arg(d.sent.completed).arg(d.sent.failed).arg(d.sent.freezes);
        if (r.sequence) detail+=QStringLiteral(" report_ms=%1 received=%2 missing=%3 decoded=%4 freezes=%5 queue_drops=%6 slow_decodes=%7")
            .arg(r.durationMs).arg(r.received).arg(r.missing).arg(r.decoded).arg(r.freezes).arg(r.queueDrops).arg(r.slowDecodes);
    }
    if (onLog) onLog(constraintReason_+detail);
    applyCapture();
}
void WebcamController::poll() {
    if (!active_) return;
    const auto rateElapsed=clock_.elapsed()-lastRateSample_;
    if (rateElapsed>=1000) {
        const auto frames=capture_.frames();
        captureFps_=(frames-previousCapture_)*1000.0/rateElapsed;
        encodeFps_=(encodedFrames_-previousEncoded_)*1000.0/rateElapsed;
        previousCapture_=frames; previousEncoded_=encodedFrames_; lastRateSample_=clock_.elapsed();
        for (auto& rate : streamRates_) {
            if (rate.received<rate.previousReceived) rate.previousReceived=rate.received;
            rate.receiveFps=(rate.received-rate.previousReceived)*1000.0/rateElapsed;
            rate.decodeFps=(rate.decoded-rate.previousDecoded)*1000.0/rateElapsed;
            rate.previousReceived=rate.received; rate.previousDecoded=rate.decoded;
        }
    }
    auto peers=session_.takeVideo(); QList<quint64> ids;
    QJsonArray diagnostics;
    for (const auto& peer : peers) {
        ids.push_back(peer.id);
        const auto& report=peer.stats.feedback;
        auto& rate=streamRates_[peer.id]; rate.received=peer.stats.framesReceived;
        diagnostics.append(QJsonObject{{"peer",QString::number(peer.id)},{"receiving",peer.stats.receiving},
            {"hardware_decode",rate.hardware},{"decoder_fallback",rate.fallback},{"receive_fps",rate.receiveFps},{"decode_fps",rate.decodeFps},
            {"receive_gap_max_us",qint64(rate.receiveGapMaxUs)},{"decode_gap_max_us",qint64(rate.decodeGapMaxUs)},
            {"decode_queue_wait_max_us",qint64(rate.queueMaxUs)},{"decoded_keyframes",qint64(rate.keyframes)},
            {"decode_gaps_over_50ms",qint64(rate.gapsOver50Ms)},{"keyframe_gaps_over_50ms",qint64(rate.keyGapsOver50Ms)},
            {"sent_frames",qint64(peer.stats.outgoing.completed)},{"failed_frames",qint64(peer.stats.outgoing.failed)},
            {"send_freezes",qint64(peer.stats.outgoing.freezes)},{"report_sequence",qint64(report.sequence)},
            {"report_request_reduction",report.requestReduction},{"report_ms",report.durationMs},{"report_received",report.received},{"report_decoded",report.decoded},
            {"report_missing",report.missing},{"report_freezes",report.freezes},
            {"report_queue_drops",report.queueDrops},{"report_slow_decodes",report.slowDecodes},
            {"queue_drops",static_cast<qint64>(peer.stats.queueDrops)},
            {"send_queue_depth",static_cast<qint64>(peer.stats.sendQueueDepth)},
            {"receive_queue_depth",static_cast<qint64>(peer.stats.receiveQueueDepth)},
            {"height",video::resolution(peer.stats.quality).height()},{"sent_bytes",static_cast<qint64>(peer.stats.bytesSent)},
            {"received_bytes",static_cast<qint64>(peer.stats.bytesReceived)},{"frames",static_cast<qint64>(peer.stats.framesReceived)},
            {"incomplete_frames",static_cast<qint64>(peer.stats.incompleteFrames)},{"expired_frames",static_cast<qint64>(peer.stats.staleFrames)},
            {"rejected_packets",static_cast<qint64>(peer.stats.rejectedPackets)},{"send_drops",static_cast<qint64>(peer.stats.sendDrops)},
            {"audio_deferrals",static_cast<qint64>(peer.stats.audioDeferrals)},{"queue_age_max_us",static_cast<qint64>(peer.stats.queueAgeMaxUs)},
            {"refresh_requests",static_cast<qint64>(peer.stats.refreshRequests)}});
        if (!peer.stats.receiving) { remote_.remove(peer.id); continue; }
        auto& view=remote_[peer.id]; view.id=peer.id; view.name=names_.value(peer.id,QString::number(peer.id));
        view.detail=QStringLiteral("%1p · rx %2 bytes / %3 packets · tx %4 bytes / %5 packets\nIncomplete %6 · expired %7 · rejected %8 · send drops %9\nQueue age max %10 ms · audio deferrals %11 · refresh requests %12")
            .arg(video::resolution(peer.stats.quality).height()).arg(peer.stats.bytesReceived).arg(peer.stats.packetsReceived)
            .arg(peer.stats.bytesSent).arg(peer.stats.packetsSent).arg(peer.stats.incompleteFrames).arg(peer.stats.staleFrames)
            .arg(peer.stats.rejectedPackets).arg(peer.stats.sendDrops).arg(peer.stats.queueAgeMaxUs/1000.0,0,'f',1)
            .arg(peer.stats.audioDeferrals).arg(peer.stats.refreshRequests);
        view.detail+=QStringLiteral("\nReceive %1 fps / decode %2 fps\nEncoded queue drops %3 / send depth %4 / receive depth %5")
            .arg(rate.receiveFps,0,'f',1).arg(rate.decodeFps,0,'f',1).arg(peer.stats.queueDrops)
            .arg(peer.stats.sendQueueDepth).arg(peer.stats.receiveQueueDepth);
        view.detail+=rate.hardware ? QStringLiteral("\nHardware decoding") : QStringLiteral("\nSoftware decoding");
    }
    for (auto it=remote_.begin();it!=remote_.end();) it=ids.contains(it.key()) ? std::next(it) : remote_.erase(it);
    for (auto it=streamRates_.begin();it!=streamRates_.end();) it=ids.contains(it.key()) ? std::next(it) : streamRates_.erase(it);
    auto results=worker_->take(); captureDrops_+=results.droppedCapture; slowEncodes_+=results.slowEncodes;
    encodedFrames_+=results.encodedFrames; decodeQueueDrops_+=results.decodeQueueDrops;
    encodeMaxUs_=std::max(encodeMaxUs_,results.encodeMaxUs); decodeMaxUs_=std::max(decodeMaxUs_,results.decodeMaxUs);
    maxPictureBytes_=std::max(maxPictureBytes_,results.maxBytes);
    if (results.encodedFrames) encoderStats_=results.encoderStats;
    encodeUs_+=results.encodeUs; conversionUs_+=results.conversionUs;
    decodeUs_+=results.decodeUs; decodedFrames_+=results.decodedFrames;
    if (!results.error.isEmpty()) { cameraStatus_=results.error; session_.stopVideo(); if (onLog) onLog(QStringLiteral("Webcam: ")+results.error); }
    for (auto it=results.decoded.begin();it!=results.decoded.end();++it) {
        if (!streamRates_.contains(it.key())) continue;
        auto& rate=streamRates_[it.key()];
        rate.receiveGapMaxUs=std::max(rate.receiveGapMaxUs,it->receiveGapMaxUs);
        rate.decodeGapMaxUs=std::max(rate.decodeGapMaxUs,it->decodeGapMaxUs);
        rate.queueMaxUs=std::max(rate.queueMaxUs,it->queueMaxUs);
        rate.keyframes+=it->keyframes;
        rate.gapsOver50Ms+=it->gapsOver50Ms;
        rate.keyGapsOver50Ms+=it->keyGapsOver50Ms;
        rate.decoded+=it->decodedFrames; rate.hardware=it->hardware; rate.fallback=it->fallback;
        if (!it->error.isEmpty()) continue;
        if (remote_.contains(it.key()) && it->image.isValid()) remote_[it.key()].image=std::move(it->image);
    }
    const auto now=clock_.elapsed();
    if (settings_.enabled && capture_.frameAgeMs()>3000) {
        local_={}; session_.stopVideo(); quality_.resetMeasurements(); nextHealthSample_=0;
    } else if (settings_.enabled && now>=nextHealthSample_) {
        std::vector<video::QualityPolicy::Peer> samples;
        samples.reserve(peers.size());
        for (const auto& peer : peers) samples.push_back({peer.id,peer.stats.outgoing,peer.stats.feedback});
        nextHealthSample_=now+video::kVideoWindowMs;
        if (auto decision=quality_.observe(now,{capture_.frames(),encodedFrames_,captureDrops_,slowEncodes_},samples))
            reduceQuality(*decision);
    }
    const auto limit=video::QualityPolicy::threshold(quality_.effective());
    diagnostics_={{"elapsed_ms",clock_.elapsed()},{"enabled",settings_.enabled},{"selected_height",video::resolution(settings_.quality).height()},
        {"capture_fps",captureFps_},{"encode_fps",encodeFps_},{"encoded_queue_capacity",static_cast<int>(video::FrameQueue::kCapacity)},
        {"encoded_frames",static_cast<qint64>(encodedFrames_)},{"decode_queue_drops",static_cast<qint64>(decodeQueueDrops_)},
        {"encode_max_us",static_cast<qint64>(encodeMaxUs_)},{"decode_max_us",static_cast<qint64>(decodeMaxUs_)},
        {"actual_height",video::resolution(quality_.effective()).height()},{"wire_bitrate_limit_per_peer",video::bitrate(quality_.effective())},
        {"encoder_bitrate",video::encoderBitrate(quality_.effective())},{"encoder_buffer_ms",video::kEncoderBufferMs},
        {"keyframe_interval_frames",video::keyframeInterval(quality_.effective())},
        {"encoder_buffer_bytes",video::encoderBufferBytes(quality_.effective())},
        {"encoded_picture_max_bytes",qint64(maxPictureBytes_)},
#ifdef Q_OS_MACOS
        {"videotoolbox_low_latency",encoderStats_.lowLatency},{"videotoolbox_rate_window_ms",encoderStats_.rateWindowMs},
        {"videotoolbox_input_pool_creations",qint64(encoderStats_.poolCreations)},
#endif
        {"hardware_encode",encoderStats_.hardware},{"encoder_fallback",encoderStats_.fallback},
        {"native_nv12",encoderStats_.nativeInput},{"decode_threads",int(video::Worker::kDecodeThreads)},
        {"conversion_mean_us",encodedFrames_ ? double(conversionUs_)/encodedFrames_ : 0.},
        {"encode_mean_us",encodedFrames_ ? double(encodeUs_)/encodedFrames_ : 0.},
        {"decode_mean_us",decodedFrames_ ? double(decodeUs_)/decodedFrames_ : 0.},
        {"encoder_minimum_qp",encoderStats_.minimumQp},{"encoder_rate_retries",static_cast<qint64>(encoderStats_.rateRetries)},
        {"pacing_correction_max_us",qint64(video::kPacingCorrectionUs)},{"packet_spacing_min_us",qint64(video::kMinSpacingUs)},
        {"frame_lifetime_ms",200},{"stream_timeout_ms",3000},{"fallback_after_ms",limit.windows*video::kVideoWindowMs},
        {"fallback_window_ms",video::kVideoWindowMs},{"feedback_interval_ms",video::kReportMs},
        {"fallback_min_fps",limit.fps},{"fallback_freeze_ms",video::kFreezeMs},
        {"fallback_problem_count",qint64(limit.problems)},{"slow_encodes",qint64(slowEncodes_)},
        {"fallback_cooldown_ms",video::QualityPolicy::kDecisionIntervalMs},{"capture_frames_replaced",static_cast<qint64>(captureDrops_)},
        {"status",cameraStatus_},{"fallback_reason",constraintReason_},{"peers",diagnostics}};
    if (onLog && now>=nextVideoLog_ && (settings_.enabled || !remote_.isEmpty())) {
        nextVideoLog_=now+video::kReportMs;
        onLog(QStringLiteral("Webcam stats ")+QString::fromUtf8(QJsonDocument(diagnostics_).toJson(QJsonDocument::Compact)));
    }
    updateViews();
}
void WebcamController::updateViews() {
    if (!active_) { views_.setVideos(false,{}); return; }
    QList<WebcamPeerView> tiles=remote_.values();
    if (settings_.enabled) tiles.prepend({0,QStringLiteral("You · %1p").arg(video::resolution(quality_.effective()).height()),local_,
        cameraStatus_+(encoderStats_.hardware ? QStringLiteral("\nHardware encoding") : QStringLiteral("\nSoftware encoding"))+QStringLiteral("\nCapture %1 fps / encode %2 fps\nCapture frames replaced: %3\nEncode max %4 ms / decode max %5 ms\nDecode queue drops: %6")
            .arg(captureFps_,0,'f',1).arg(encodeFps_,0,'f',1).arg(captureDrops_)
            .arg(encodeMaxUs_/1000.0,0,'f',1).arg(decodeMaxUs_/1000.0,0,'f',1).arg(decodeQueueDrops_)+QStringLiteral("\n")+constraintReason_});
    views_.setVideos(settings_.enabled,tiles);
}
} // namespace jam2::gui
