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
    video::Worker worker_;
    QTimer poll_;
    QElapsedTimer clock_;
    video::Settings settings_;
    video::QualityPolicy quality_;
    QJsonObject diagnostics_;
    QMap<quint64,WebcamPeerView> remote_;
    QMap<quint64,QString> names_;
    QImage local_;
    QString cameraStatus_;
    QString constraintReason_;
    bool active_=false, settingsOpen_=false;
    qint64 lastCapture_=0, lastHealthSample_=0, lastAudioSample_=-10000;
    bool audioConstrained_=false;
    quint64 lastErrors_=0, lastRefreshes_=0, captureDrops_=0;
};
} // namespace jam2::gui
