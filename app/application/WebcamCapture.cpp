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
#include <mutex>
#include <tuple>

namespace jam2::video {
struct Capture::Impl {
    Settings settings;
    QMediaDevices devices;
    QMediaCaptureSession session;
    QVideoSink sink;
    std::unique_ptr<QCamera> camera;
    QTimer retry;
    struct Delivery {
        QElapsedTimer clock;
        qint64 lastFrame=-1000;
        quint64 frames=0;
        std::mutex mutex;
        CaptureCadence cadence;
        std::function<void(const QVideoFrame&)> sender;
        bool enabled=false;
        QVideoFrame preview;
    };
    std::shared_ptr<Delivery> delivery=std::make_shared<Delivery>();
    bool permissionPending=false;
};
Capture::Capture(QObject* parent) : QObject(parent) {
#if defined(_WIN32)
    if (qEnvironmentVariableIsEmpty("QT_MEDIA_BACKEND")) qputenv("QT_MEDIA_BACKEND","windows");
#endif
    impl_=std::make_unique<Impl>();
    auto& state=*impl_; state.delivery->clock.start(); state.retry.setInterval(2000);
    state.session.setVideoSink(&state.sink);
    connect(&state.devices,&QMediaDevices::videoInputsChanged,this,[this] { emit devicesChanged(); refresh(); });
    connect(&state.retry,&QTimer::timeout,this,[this] {
        if (impl_->settings.enabled && (!impl_->camera || !impl_->camera->isActive() || frameAgeMs()>5000)) open();
    });
    connect(&state.sink,&QVideoSink::videoFrameChanged,this,[this,d=state.delivery](const QVideoFrame& frame) {
        if (!frame.isValid()) return;
        std::lock_guard lock(d->mutex);
        if (!d->enabled || !d->cadence.accept(d->clock.nsecsElapsed()/1000)) return;
        d->lastFrame=d->clock.elapsed();
        ++d->frames;
        if (d->sender) d->sender(frame);
        const bool queued=d->preview.isValid();
        d->preview=frame;
        if (!queued) QMetaObject::invokeMethod(this,[this,d] {
            QVideoFrame preview;
            { std::lock_guard guard(d->mutex); preview=std::exchange(d->preview,QVideoFrame{}); }
            if (preview.isValid()) emit frameReady(preview);
        },Qt::QueuedConnection);
    },Qt::DirectConnection);
}
void Capture::setSender(std::function<void(const QVideoFrame&)> sender) {
    std::lock_guard lock(impl_->delivery->mutex);
    impl_->delivery->sender=std::move(sender);
}
Capture::~Capture() {
    { std::lock_guard lock(impl_->delivery->mutex); impl_->delivery->enabled=false; }
    impl_->retry.stop(); impl_->session.setCamera(nullptr); impl_->camera.reset();
}
quint64 Capture::frames() const {
    const auto& d=*impl_->delivery;
    std::lock_guard lock(impl_->delivery->mutex);
    return d.frames;
}
qint64 Capture::frameAgeMs() const {
    const auto& d=*impl_->delivery;
    std::lock_guard lock(impl_->delivery->mutex);
    return d.clock.elapsed()-d.lastFrame;
}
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
    { std::lock_guard lock(state.delivery->mutex); state.delivery->enabled=false; state.delivery->preview={}; state.delivery->cadence={}; }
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
    QCameraFormat chosen; std::tuple<bool,qint64,bool,double> best;
    for (const auto& format : selected->videoFormats()) {
        if (format.maxFrameRate()<15) continue;
        const auto size=format.resolution();
        const qint64 distance=qAbs(size.width()-wanted.width())+qAbs(size.height()-wanted.height())+
            qAbs(static_cast<qint64>(size.width())*9-static_cast<qint64>(size.height())*16);
        const auto rank=std::tuple{format.maxFrameRate()<29.9,distance,
            format.pixelFormat()!=QVideoFrameFormat::Format_NV12,qAbs(double(format.maxFrameRate())-30.)};
        if (chosen.isNull() || rank<best) { chosen=format; best=rank; }
    }
    if (!chosen.isNull()) state.camera->setCameraFormat(chosen);
    connect(state.camera.get(),&QCamera::errorOccurred,this,[this](QCamera::Error,const QString& error) {
        emit statusChanged(QStringLiteral("Camera unavailable: %1 — retrying").arg(error));
    });
    state.session.setCamera(state.camera.get());
    { std::lock_guard lock(state.delivery->mutex); state.delivery->lastFrame=state.delivery->clock.elapsed(); state.delivery->enabled=true; }
    state.camera->start(); emit statusChanged(QStringLiteral("%1 · %2p").arg(selected->description()).arg(wanted.height()));
}
} // namespace jam2::video
