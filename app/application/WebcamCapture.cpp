#include "WebcamCapture.hpp"
#include <QCamera>
#include <QCameraDevice>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QMediaCaptureSession>
#include <QMediaDevices>
#include <QPermissions>
#include <QTimer>
#include <QVideoFrame>
#include <QVideoSink>
#include <limits>

namespace jam2::video {
struct Capture::Impl {
    Settings settings;
    QMediaDevices devices;
    QMediaCaptureSession session;
    QVideoSink sink;
    std::unique_ptr<QCamera> camera;
    QTimer retry;
    QElapsedTimer clock;
    qint64 lastFrame=-1000, lastDelivered=-1000;
    bool permissionPending=false;
};
Capture::Capture(QObject* parent) : QObject(parent) {
#if defined(_WIN32)
    if (qEnvironmentVariableIsEmpty("QT_MEDIA_BACKEND")) qputenv("QT_MEDIA_BACKEND","windows");
#endif
    impl_=std::make_unique<Impl>();
    auto& state=*impl_; state.clock.start(); state.retry.setInterval(2000);
    state.session.setVideoSink(&state.sink);
    connect(&state.devices,&QMediaDevices::videoInputsChanged,this,[this] { emit devicesChanged(); refresh(); });
    connect(&state.retry,&QTimer::timeout,this,[this] {
        if (impl_->settings.enabled && (!impl_->camera || !impl_->camera->isActive() || impl_->clock.elapsed()-impl_->lastFrame>5000)) open();
    });
    connect(&state.sink,&QVideoSink::videoFrameChanged,this,[this](const QVideoFrame& frame) {
        if (!impl_->settings.enabled || !frame.isValid()) return;
        const auto now=impl_->clock.elapsed(); impl_->lastFrame=now;
        if (now-impl_->lastDelivered<33) return;
        impl_->lastDelivered=now; const auto image=frame.toImage();
        if (!image.isNull()) emit frameReady(image);
    });
}
Capture::~Capture() { impl_->retry.stop(); impl_->session.setCamera(nullptr); impl_->camera.reset(); }
const Settings& Capture::settings() const { return impl_->settings; }
QList<Capture::Device> Capture::devices() {
    QList<Device> result;
    for (const auto& camera : QMediaDevices::videoInputs()) result.push_back({camera.id(),camera.description()});
    return result;
}
void Capture::configure(Settings settings) {
    if (settings==impl_->settings && (!settings.enabled || impl_->camera)) return;
    impl_->settings=std::move(settings); open();
}
void Capture::refresh() { open(); }
void Capture::open() {
    auto& state=*impl_;
    state.session.setCamera(nullptr); state.camera.reset();
    if (!state.settings.enabled) { state.retry.stop(); emit statusChanged(QStringLiteral("Camera off")); return; }
    state.retry.start();
    const auto devices=QMediaDevices::videoInputs();
    if (state.settings.deviceId.isEmpty() && !devices.isEmpty()) state.settings.deviceId=devices.front().id();
    const auto selected=std::find_if(devices.begin(),devices.end(),[&](const QCameraDevice& item) { return item.id()==state.settings.deviceId; });
    if (selected==devices.end()) { emit statusChanged(QStringLiteral("Camera unavailable — waiting for reconnection")); return; }
    QCameraPermission permission;
    const auto access=qApp->checkPermission(permission);
    if (access==Qt::PermissionStatus::Undetermined) {
        if (!state.permissionPending) {
            state.permissionPending=true;
            qApp->requestPermission(permission,this,[this](const QPermission&) { impl_->permissionPending=false; open(); });
        }
        emit statusChanged(QStringLiteral("Waiting for camera permission")); return;
    }
    if (access==Qt::PermissionStatus::Denied) { emit statusChanged(QStringLiteral("Camera permission denied. Enable camera access in system settings.")); return; }
    state.camera=std::make_unique<QCamera>(*selected);
    const auto wanted=resolution(state.settings.quality);
    QCameraFormat chosen; qint64 best=std::numeric_limits<qint64>::max();
    for (const auto& format : selected->videoFormats()) {
        if (format.maxFrameRate()<15 || format.minFrameRate()>30) continue;
        const auto size=format.resolution();
        const qint64 distance=qAbs(size.width()-wanted.width())+qAbs(size.height()-wanted.height())+
            qAbs(static_cast<qint64>(size.width())*9-static_cast<qint64>(size.height())*16);
        if (distance<best) { chosen=format; best=distance; }
    }
    if (!chosen.isNull()) state.camera->setCameraFormat(chosen);
    connect(state.camera.get(),&QCamera::errorOccurred,this,[this](QCamera::Error,const QString& error) {
        emit statusChanged(QStringLiteral("Camera unavailable: %1 — retrying").arg(error));
    });
    state.session.setCamera(state.camera.get()); state.lastFrame=state.clock.elapsed();
    state.camera->start(); emit statusChanged(QStringLiteral("%1 · %2p").arg(selected->description()).arg(wanted.height()));
}
} // namespace jam2::video
