#pragma once
#include "WebcamWidgets.hpp"
#include "WebcamWorker.hpp"
#include "WebcamQualityPolicy.hpp"
#include "SharedSessionController.hpp"
#include <QTimer>
#include <QElapsedTimer>

namespace jam2::gui {
class WebcamController final : public QObject {
public:
    WebcamController(SharedSessionController& session,QWidget& window);
    ~WebcamController() override;
    WebcamViews& views() { return views_; }
    const video::Settings& settings() const { return settings_; }
    void configure(video::Settings settings);
    void sessionChanged(const SharedSessionController::Snapshot& snapshot);
    void showSettings();
    void toggleEnabled();
    video::ToggleState toggleState() const { return {active_,settings_.enabled}; }
    std::function<void(video::ToggleState)> onStateChanged;
    void audioConstraint(bool constrained);
    void observeAudio(const ConnectionDiagnosticsSnapshot* stats);
    QJsonObject diagnostics() const;
    std::function<void(const QString&)> onLog;
private:
    void poll();
    void applyCapture();
    void updateViews();
    SharedSessionController& session_;
    QWidget& window_;
    WebcamViews views_;
    video::Capture capture_;
    std::shared_ptr<video::Worker> worker_=std::make_shared<video::Worker>();
    QTimer poll_;
    QElapsedTimer clock_;
    video::Settings settings_;
    video::QualityPolicy quality_;
    QJsonObject diagnostics_;
    QMap<quint64,WebcamPeerView> remote_;
    QMap<quint64,QString> names_;
    QVideoFrame local_;
    QString cameraStatus_;
    QString constraintReason_;
    bool active_=false, settingsOpen_=false;
    qint64 lastHealthSample_=0, lastAudioSample_=-10000;
    bool audioConstrained_=false;
    quint64 lastErrors_=0, lastRefreshes_=0, captureDrops_=0;
    struct StreamRate {
        quint64 received=0, previousReceived=0, decoded=0, previousDecoded=0;
        double receiveFps=0, decodeFps=0;
        quint64 receiveGapMaxUs=0, decodeGapMaxUs=0, queueMaxUs=0;
        quint64 keyframes=0, gapsOver50Ms=0, keyGapsOver50Ms=0;
        bool hardware=false;
        QString fallback;
    };
    QMap<quint64,StreamRate> streamRates_;
    quint64 encodedFrames_=0, previousCapture_=0, previousEncoded_=0, decodeQueueDrops_=0;
    quint64 encodeMaxUs_=0, decodeMaxUs_=0;
    qint64 lastRateSample_=0;
    double captureFps_=0, encodeFps_=0;
    video::Encoder::Stats encoderStats_;
    quint64 conversionUs_=0, encodeUs_=0, decodeUs_=0, decodedFrames_=0;
};
} // namespace jam2::gui
