#include "WebcamWidgets.hpp"
#include "GuiControlContract.hpp"
#include <QCheckBox>
#include <QCloseEvent>
#include <QComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QPainter>
#include <QVideoWidget>
#include <QVideoSink>
#include <QGuiApplication>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QSettings>
#include <QScreen>

namespace jam2::gui {
namespace {
void control(QObject& widget,const char* id,GuiControlAvailability availability=GuiControlAvailability::Always) {
    registerGuiControl(widget,QString::fromLatin1(id),QStringLiteral("webcam.controls"),availability);
}
class VideoWindow final : public QWidget {
public:
    explicit VideoWindow(QWidget* parent) : QWidget(parent,Qt::Window | Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint) {}
    std::function<void()> onClose;
    void closeEvent(QCloseEvent* event) override { event->ignore(); if (onClose) onClose(); }
};
}
WebcamImage::WebcamImage(QWidget* parent) : QWidget(parent) {
    setMinimumSize(160,90); setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Expanding);
    if (QGuiApplication::platformName()!=QStringLiteral("offscreen") &&
        QGuiApplication::platformName()!=QStringLiteral("minimal")) {
        auto* layout=new QVBoxLayout(this); layout->setContentsMargins(0,0,0,0);
        surface_=new QVideoWidget(this); surface_->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
        layout->addWidget(surface_); surface_->hide();
    }
}
void WebcamImage::setImage(QVideoFrame image) {
    if (image==image_) return;
    image_=std::move(image);
    if (surface_) {
        surface_->videoSink()->setVideoFrame(image_);
        surface_->setVisible(image_.isValid());
    }
    update();
}
void WebcamImage::paintEvent(QPaintEvent*) {
    QPainter painter(this); painter.fillRect(rect(),QColor(10,14,17));
    if (!image_.isValid()) { painter.setPen(QColor(160,170,175)); painter.drawText(rect(),Qt::AlignCenter,QStringLiteral("No video")); return; }
    if (!surface_) image_.paint(&painter,rect(),{});
}
WebcamSettingsWidget::WebcamSettingsWidget(video::Settings initial,QWidget* parent,video::Capture* sharedCapture)
    : QWidget(parent),capture_(sharedCapture ? sharedCapture : new video::Capture(this)),ownsCapture_(!sharedCapture) {
    auto* layout=new QVBoxLayout(this); layout->setContentsMargins(0,0,0,0);
    enabled_=new QCheckBox(QStringLiteral("Enable my webcam"),this); enabled_->setObjectName(QStringLiteral("WebcamEnabled")); control(*enabled_,"webcam.enabled");
    enabled_->setChecked(initial.enabled); layout->addWidget(enabled_);
    auto* form=new QFormLayout;
    device_=new QComboBox(this); device_->setObjectName(QStringLiteral("WebcamDevice")); control(*device_,"webcam.device");
    device_->addItem(QStringLiteral("Default camera"),initial.deviceId); form->addRow(QStringLiteral("Camera"),device_);
    quality_=new QComboBox(this); quality_->setObjectName(QStringLiteral("WebcamQuality")); control(*quality_,"webcam.quality");
    quality_->addItem(QStringLiteral("480p · 0.8 Mbps limit"),static_cast<int>(video::Quality::P480));
    quality_->addItem(QStringLiteral("720p · 1.8 Mbps limit"),static_cast<int>(video::Quality::P720));
    quality_->addItem(QStringLiteral("1080p · 4 Mbps limit"),static_cast<int>(video::Quality::P1080));
    quality_->setCurrentIndex(quality_->findData(static_cast<int>(initial.quality))); form->addRow(QStringLiteral("Send quality"),quality_); layout->addLayout(form);
    auto* note=new QLabel(QStringLiteral("30 fps maximum. Limits apply per recipient. Audio timing stays independent. Quality may step down if sustained congestion is measured."),this);
    note->setWordWrap(true); layout->addWidget(note);
    preview_=new WebcamImage(this); preview_->setObjectName(QStringLiteral("WebcamPreview")); preview_->setMinimumSize(280,158); preview_->setMaximumHeight(240); layout->addWidget(preview_);
    status_=new QLabel(this); status_->setWordWrap(true); status_->setObjectName(QStringLiteral("WebcamStatus")); layout->addWidget(status_);
    auto* refresh=new QPushButton(QStringLiteral("Refresh camera"),this); refresh->setObjectName(QStringLiteral("WebcamRefresh")); control(*refresh,"webcam.camera-refresh"); layout->addWidget(refresh);
    refreshDevices();
    connect(enabled_,&QCheckBox::toggled,this,[this] { changed(); });
    connect(device_,&QComboBox::currentIndexChanged,this,[this] { changed(); });
    connect(quality_,&QComboBox::currentIndexChanged,this,[this] { changed(); });
    connect(refresh,&QPushButton::clicked,this,[this] { refreshDevices(); capture_->refresh(); });
    connect(capture_,&video::Capture::devicesChanged,this,[this] { refreshDevices(); });
    connect(capture_,&video::Capture::frameReady,preview_,&WebcamImage::setImage);
    connect(capture_,&video::Capture::statusChanged,status_,&QLabel::setText);
    if (ownsCapture_) capture_->configure(settings());
}
video::Settings WebcamSettingsWidget::settings() const {
    return {enabled_->isChecked(),device_->currentData().toByteArray(),static_cast<video::Quality>(quality_->currentData().toInt())};
}
void WebcamSettingsWidget::refreshDevices() {
    const auto selected=device_->currentData().toByteArray(); QSignalBlocker block(device_); device_->clear();
    const auto available=video::Capture::devices();
    for (const auto& item : available) device_->addItem(item.name,item.id);
    int index=device_->findData(selected);
    if (!selected.isEmpty() && index<0) { device_->addItem(QStringLiteral("Selected camera unavailable"),selected); index=device_->count()-1; }
    if (!device_->count()) device_->addItem(QStringLiteral("No cameras available"),QByteArray{});
    device_->setCurrentIndex(index>=0 ? index : 0);
}
void WebcamSettingsWidget::hideEvent(QHideEvent* event) {
    QWidget::hideEvent(event);
    if (ownsCapture_) { auto value=settings(); value.enabled=false; capture_->configure(value); }
}
void WebcamSettingsWidget::showEvent(QShowEvent* event) {
    QWidget::showEvent(event); if (ownsCapture_) capture_->configure(settings());
}
void WebcamSettingsWidget::changed() {
    const auto value=settings();
    if (!value.enabled) preview_->setImage({});
    if (ownsCapture_) capture_->configure(value);
    if (onChanged) onChanged(value);
}
WebcamViews::WebcamViews(QWidget& window) : QObject(&window),window_(window) {
    host_=new QWidget(&window); host_->setObjectName(QStringLiteral("WebcamEmbedded")); host_->setMinimumWidth(280); host_->setMaximumWidth(360);
    auto* hostLayout=new QVBoxLayout(host_); hostLayout->setContentsMargins(0,0,0,0);
    panel_=new QWidget(host_); panel_->setObjectName(QStringLiteral("WebcamPanel"));
    auto* layout=new QVBoxLayout(panel_);
    auto* buttons=new QHBoxLayout;
    auto* settings=new QPushButton(QStringLiteral("Settings"),panel_); control(*settings,"webcam.settings",GuiControlAvailability::Modal);
    pop_=new QPushButton(QStringLiteral("Pop out"),panel_); pop_->setObjectName(QStringLiteral("WebcamPopOut")); control(*pop_,"webcam.pop-out");
    auto* refresh=new QPushButton(QStringLiteral("Refresh"),panel_); refresh->setObjectName(QStringLiteral("WebcamStreamRefresh")); control(*refresh,"webcam.stream-refresh");
    buttons->addWidget(settings); buttons->addWidget(refresh); buttons->addWidget(pop_); layout->addLayout(buttons);
    empty_=new QLabel(QStringLiteral("Waiting for webcam video"),panel_);
    selfPreview_=new QCheckBox(QStringLiteral("Show my preview"),panel_);
    selfPreview_->setObjectName(QStringLiteral("WebcamSelfPreview")); control(*selfPreview_,"webcam.self-preview"); selfPreview_->setChecked(true); layout->addWidget(selfPreview_);
    layout->addWidget(empty_);
    connect(selfPreview_,&QCheckBox::toggled,this,[this] { setVideos(localEnabled_,lastPeers_); });
    tiles_=new QGridLayout; layout->addLayout(tiles_,1); hostLayout->addWidget(panel_);
    auto* floating=new VideoWindow(&window); floating_=floating; floating_->setObjectName(QStringLiteral("WebcamWindow")); floating_->setWindowTitle(QStringLiteral("Jam2 · Cameras")); floating_->resize(960,640);
    auto* floatingLayout=new QVBoxLayout(floating_); floatingLayout->setContentsMargins(0,0,0,0);
    floatingLayout->setSizeConstraint(QLayout::SetMinimumSize);
    floating->onClose=[this] { dock(); };
    connect(pop_,&QPushButton::clicked,this,[this] { if (floating_->isVisible()) dock(); else popOut(); });
    connect(settings,&QPushButton::clicked,this,[this] { if (onSettings) onSettings(); });
    connect(refresh,&QPushButton::clicked,this,[this] { if (onRefresh) onRefresh(); });
    host_->hide();
}
WebcamViews::~WebcamViews() { delete floating_; delete host_; }
QWidget* WebcamViews::floatingWindow() const { return floating_; }
void WebcamViews::setPerformanceVisible(bool value) {
    if (performance_!=value) suppressed_=false;
    performance_=value; updatePlacement();
}
void WebcamViews::popOut() { manual_=true; suppressed_=false; updatePlacement(); }
void WebcamViews::dock() { manual_=false; suppressed_=!performance_; updatePlacement(); }
void WebcamViews::setVideos(bool localEnabled,const QList<WebcamPeerView>& peers) {
    lastPeers_=peers; localEnabled_=localEnabled;
    const bool had=any_; any_=localEnabled || !peers.isEmpty();
    if (!had && any_) suppressed_=false;
    QList<quint64> ids;
    for (const auto& peer : peers) {
        if (!peer.id && !selfPreview_->isChecked()) continue;
        ids.push_back(peer.id);
        if (!peers_.contains(peer.id)) {
            auto* container=new QWidget(panel_); auto* tileLayout=new QVBoxLayout(container); tileLayout->setContentsMargins(0,0,0,0);
            auto* image=new WebcamImage(container); image->setObjectName(QStringLiteral("WebcamPeerImage"));
            auto* name=new QLabel(container); name->setWordWrap(true); tileLayout->addWidget(image,1); tileLayout->addWidget(name);
            tiles_->addWidget(container,static_cast<int>(peers_.size()),0);
            peers_[peer.id]={container,image,name}; tilesDirty_=true;
        }
        auto tile=peers_[peer.id]; tile.image->setImage(peer.image); tile.label->setText(peer.name);
        tile.image->setToolTip(peer.detail); tile.label->setToolTip(peer.detail);
    }
    for (auto it=peers_.begin();it!=peers_.end();) {
        if (ids.contains(it.key())) { ++it; continue; }
        delete it->container; it=peers_.erase(it); tilesDirty_=true;
    }
    empty_->setVisible(peers_.isEmpty());
    updatePlacement();
}
void WebcamViews::updatePlacement() {
    const bool detached=any_ && !suppressed_ && (manual_ || !performance_);
    auto* target=detached ? static_cast<QWidget*>(floating_) : host_;
    if (panel_->parentWidget()!=target) { panel_->setParent(target); target->layout()->addWidget(panel_); panel_->show(); }
    const int columns=detached && peers_.size()>1 ? 2 : 1;
    if (tilesDirty_ || columns_!=columns) {
        for (int row=0;row<tiles_->rowCount();++row) tiles_->setRowStretch(row,0);
        for (int col=0;col<tiles_->columnCount();++col) tiles_->setColumnStretch(col,0);
        int index=0;
        for (auto it=peers_.begin();it!=peers_.end();++it,++index) {
            tiles_->removeWidget(it->container); tiles_->addWidget(it->container,index/columns,index%columns);
            tiles_->setRowStretch(index/columns,1); tiles_->setColumnStretch(index%columns,1);
        }
        columns_=columns; tilesDirty_=false;
    }
    pop_->setText(detached ? QStringLiteral("Dock") : QStringLiteral("Pop out"));
    host_->setVisible(any_ && !detached && performance_);
    floating_->setVisible(detached);
}
} // namespace jam2::gui
