#include "WebcamWidgets.hpp"
#include "WebcamCodec.hpp"
#include "SessionStartupDialogs.hpp"
#include "GuiPresentation.hpp"
#include <QLabel>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QPainter>
#include <QPushButton>
#include <QHBoxLayout>
#include <QScreen>
#include <QTimer>
#include <QVideoWidget>
#include <QVideoSink>
#include <algorithm>
#include <iostream>

using namespace jam2::gui;
namespace {
void require(bool value,const char* why) { if (!value) throw std::runtime_error(why); }
void events() { QCoreApplication::processEvents(); }
QVideoFrame splitPicture() {
    QImage image(320,180,QImage::Format_RGB32);
    image.fill(Qt::red);
    QPainter painter(&image);
    painter.fillRect(160,0,160,180,Qt::blue);
    painter.end();
    return jam2::video::picture(image);
}
void checkOrientation(WebcamImage* tile,bool mirrored) {
    require(tile && tile->image().isValid(),"missing webcam picture");
    const auto pixels=tile->grab().toImage();
    const int x=pixels.width()/2, y=pixels.height()/2, offset=std::min(x,y)/2;
    const auto left=pixels.pixelColor(x-offset,y), right=pixels.pixelColor(x+offset,y);
    if (mirrored) require(left.blue()>left.red() && right.red()>right.blue(),"self preview was not mirrored");
    else require(left.red()>left.blue() && right.blue()>right.red(),"remote video was mirrored");
}
void videoSurface() {
    WebcamImage tile(WebcamImage::Source::Remote);
    auto* surface=tile.findChild<QVideoWidget*>();
    require(surface,"desktop video surface missing");
    QVideoFrame picture(QVideoFrameFormat({854,480},QVideoFrameFormat::Format_NV12));
    require(picture.map(QVideoFrame::WriteOnly),"NV12 video surface input unavailable");
    for (int i=0;i<2;++i) std::memset(picture.bits(i),128,picture.mappedBytes(i));
    picture.unmap();
    tile.setImage(picture); events();
    require(surface->videoSink()->videoFrame()==picture && !surface->isHidden(),"native frame lost before presentation");
#if QT_VERSION >= QT_VERSION_CHECK(6,8,0)
    WebcamImage preview(WebcamImage::Source::LocalPreview);
    auto* local=preview.findChild<QVideoWidget*>();
    require(local,"desktop preview lost its native surface");
    preview.setImage(picture); events();
    auto display=local->videoSink()->videoFrame();
    require(display.mirrored() && !surface->videoSink()->videoFrame().mirrored() &&
        jam2::video::nativeNv12Layout(picture,picture.size()),"preview changed the remote or encoder frame");
    require(picture.map(QVideoFrame::ReadOnly) && display.map(QVideoFrame::ReadOnly),"preview cannot share encoder input");
    require(display.planeCount()==2,"preview lost chroma plane");
    for (int i=0;i<2;++i)
        require(display.bits(i)==picture.bits(i) && display.bytesPerLine(i)==picture.bytesPerLine(i) &&
            display.mappedBytes(i)==picture.mappedBytes(i),"preview copied or changed NV12 layout");
    display.unmap();
    require(picture.isMapped(),"preview released the encoder's mapping");
    picture.unmap();
    require(!picture.isMapped() && !display.map(QVideoFrame::WriteOnly),"preview retained or allowed writes to capture");
    preview.setImage({}); events();
    require(local->isHidden() && !local->videoSink()->videoFrame().isValid(),"disabled preview kept a native frame");
#endif
    tile.setImage({}); events();
    require(surface->isHidden() && !surface->videoSink()->videoFrame().isValid(),"disabled webcam kept a native frame");
}
void views() {
    QWidget window; auto* layout=new QHBoxLayout(&window); WebcamViews views(window);
    auto* workspace=new QWidget(&window);
    layout->addWidget(workspace,1); layout->addWidget(views.embeddedHost());
    window.resize(380,560); window.show(); events();
    const auto available=window.screen()->availableGeometry();
    window.move(available.right()-window.frameGeometry().width()+1,available.top()); events();
    const auto initial=window.geometry();
    const int workspaceWidth=workspace->width();
    require(!views.embeddedHost()->isVisible() && !views.floatingWindow()->isVisible(),"empty jam opened a camera window");
    const auto picture=splitPicture();
    const QList<WebcamPeerView> peers{{1,"Alex",picture,"720p"},{2,"Elodie",picture,"720p"},{3,"Bob",picture,"1080p"}};
    views.setVideos(false,peers); events();
    require(views.embeddedHost()->isVisible() && !views.floatingWindow()->isVisible(),"remote-only video was not docked");
    const auto docked=window.geometry();
    require(window.width()==initial.width()+views.embeddedHost()->width()+layout->spacing() &&
        workspace->width()==workspaceWidth && window.height()==initial.height(),"camera dock took space from the workspace");
    require(window.frameGeometry().right()<=available.right(),"dock expanded past the right edge of the screen");
    views.setVideos(false,peers); events();
    require(window.geometry()==docked,"repeated video updates changed the docked window size");
    require(window.findChildren<WebcamImage*>().size()>=3,"remote camera tiles were not created");
    auto* pop=window.findChild<QPushButton*>("WebcamPopOut"); require(pop,"real pop-out action missing"); pop->click(); events();
    require(!views.embeddedHost()->isVisible() && views.floatingWindow()->isVisible(),"pop-out button did not detach");
    require(window.geometry()==initial && workspace->width()==workspaceWidth,"pop-out did not return the extra width");
    require(!qobject_cast<QDialog*>(views.floatingWindow()),"video pop-out is still constrained by compact dialog policy");
    auto images=views.floatingWindow()->findChildren<WebcamImage*>();
    require(images.size()==3,"detached grid lost a remote video");
    const auto imageBefore=images.front()->size();
    views.floatingWindow()->resize(1600,1000); events();
    require(views.floatingWindow()->size()==QSize(1600,1000),"video window cannot grow beyond compact dialog bounds");
    require(images.front()->width()>imageBefore.width() && images.front()->height()>imageBefore.height(),"video grid did not expand with the window");
    require(images.front()->image().size()==picture.size(),"window resize changed received video resolution");
    views.floatingWindow()->move(137,91); events();
    const auto geometry=views.floatingWindow()->geometry();
    views.setVideos(false,peers); events();
    require(views.floatingWindow()->isVisible() && views.floatingWindow()->geometry()==geometry,"video updates moved a detached window");
    views.floatingWindow()->close(); events();
    require(!views.floatingWindow()->isVisible() && views.embeddedHost()->isVisible() && window.geometry()==docked,
        "closing pop-out did not restore the camera dock");
    views.setVideos(true,{{0,"You",picture,"local"},{1,"Alex",picture,"remote"}}); events();
    require(window.findChildren<WebcamImage*>().size()==2,"local preview is not visible by default");
    for (auto* tile : window.findChildren<WebcamImage*>()) checkOrientation(tile,tile->toolTip()=="local");
    require(!picture.mirrored(),"local tile altered the shared camera frame");
    auto* selfPreview=window.findChild<QCheckBox*>("WebcamSelfPreview"); require(selfPreview && selfPreview->isChecked(),"local preview is not checked by default");
    views.setVideos(true,{{0,"You",picture,"720p"}}); events();
    const auto previewPosition=selfPreview->pos(); selfPreview->click(); events();
    require(window.findChildren<WebcamImage*>().isEmpty() && selfPreview->pos()==previewPosition,"hiding the only preview moved its checkbox");
    selfPreview->click(); events(); require(window.findChildren<WebcamImage*>().size()==1 && selfPreview->pos()==previewPosition,"showing the only preview moved its checkbox");
    bool foundSettings=false; for (auto* button : window.findChildren<QPushButton*>()) if (button->text()=="Settings") foundSettings=true;
    require(foundSettings,"camera panel action is not named Settings");
    pop->click(); events(); views.floatingWindow()->resize(1200,800); events();
    checkOrientation(views.floatingWindow()->findChild<WebcamImage*>(),true);
    require(views.floatingWindow()->size()==QSize(1200,800),"reopening video window restored a compact maximum");
    pop->click(); events();
    require(views.embeddedHost()->isVisible() && window.geometry()==docked,"Dock button did not restore the panel");
    window.resize(window.width()-30,window.height()); events();
    views.setVideos(false,{}); events();
    require(!views.embeddedHost()->isVisible() && window.width()==initial.width()-30,"camera off lost a manual resize");
    window.showMaximized(); events();
    const auto maximized=window.geometry();
    views.setVideos(true,{{0,"You",{},"Reconnecting"}}); events();
    require(views.embeddedHost()->isVisible() && window.isMaximized() && window.geometry()==maximized,
        "reconnecting video changed the maximized window");
    window.showNormal(); events(); events(); // Restore resize, then the queued dock adjustment.
    require(window.width()==docked.width()-30,"returning from maximized did not make room for the dock");
    window.setMinimumWidth(initial.width());
    window.resize(initial.width(),window.height());
    window.move(available.right()-window.frameGeometry().width()+1,available.top()); events();
    const auto minimum=window.geometry();
    views.setVideos(false,{}); events();
    require(window.geometry()==minimum,"removing a dock at minimum width moved the window off screen");
    window.move(available.topLeft()); window.resize(available.width()-40,window.height()); events();
    const auto wide=window.geometry();
    views.setVideos(false,peers); events();
    require(window.frameGeometry().width()==available.width(),"dock did not use just the remaining screen width");
    views.setVideos(false,{}); events();
    require(window.geometry()==wide,"camera off removed more width than docking added");
}
void settings() {
    jam2::video::Capture source; // Remains off; inject frames through the actual capture signal.
    WebcamSettingsWidget widget({},nullptr,&source); widget.show();
    jam2::video::Settings changed; int changes=0;
    widget.onChanged=[&](jam2::video::Settings value) { changed=value; ++changes; };
    auto* enabled=widget.findChild<QCheckBox*>("WebcamEnabled"); auto* quality=widget.findChild<QComboBox*>("WebcamQuality");
    require(enabled && quality && quality->currentData().toInt()==1,"720p camera default missing");
    enabled->click(); quality->setCurrentIndex(2); events();
    require(changes==2 && changed.enabled && changed.quality==jam2::video::Quality::P1080,"live real controls lost typed state");
    const auto picture=splitPicture();
    source.frameReady(picture); events();
    auto* preview=widget.findChild<WebcamImage*>("WebcamPreview");
    checkOrientation(preview,true);
    require(!picture.mirrored(),"settings preview modified the captured frame");
    auto alreadyMirrored=splitPicture(); alreadyMirrored.setMirrored(true);
    source.frameReady(alreadyMirrored); events();
    checkOrientation(preview,true);
    enabled->click(); events(); require(!preview->image().isValid(),"camera off left local preview visible");
    QString unavailable; QObject::connect(&source,&jam2::video::Capture::statusChanged,&widget,[&](const QString& value) { unavailable=value; });
    const jam2::video::Settings missing{true,QByteArrayLiteral("jam2-missing-camera-for-native-test"),jam2::video::Quality::P720};
    source.configure(missing); events();
    require(unavailable.contains("unavailable") && source.settings()==missing,"missing webcam did not retain its selected device for reconnection");
    source.refresh(); events(); require(source.settings()==missing,"refresh replaced a missing camera with another device");
    source.configure({false,missing.deviceId,jam2::video::Quality::P1080}); events();
    require(unavailable=="Camera off" && !source.settings().enabled,"turning off a disconnected webcam failed cleanup");
    StartJamDialogState initial; initial.create.name="Alice";
    StartJamDialog start(initial,{},{});
    auto* startQuality=start.findChild<QComboBox*>("WebcamQuality"); require(startQuality,"Start Jam lacks webcam controls");
    startQuality->setCurrentIndex(0); require(start.state().create.webcam.quality==jam2::video::Quality::P480,"Start Jam lost camera quality");
    QTimer::singleShot(0,&start,&QDialog::reject); require(start.exec()==QDialog::Rejected,"Start Jam cancellation failed");
    require(initial.create.webcam.quality==jam2::video::Quality::P720 && !initial.create.webcam.enabled,"cancelled camera draft changed caller state");
    JoinJamDialogState joinInitial; joinInitial.join.name="Alex";
    JoinJamDialog join(joinInitial,{},{});
    auto* joinQuality=join.findChild<QComboBox*>("WebcamQuality"); require(joinQuality,"Join Jam lacks webcam controls");
    joinQuality->setCurrentIndex(2); require(join.state().join.webcam.quality==jam2::video::Quality::P1080,"Join Jam lost camera quality");
}
}
int main(int argc,char** argv) {
    QApplication app(argc,argv); installCompactDialogPolicy(app);
    try {
        if (app.arguments().contains("--surface")) { videoSurface(); return 0; }
        views(); settings(); std::cout<<"webcam controls, preview, modal drafts and window navigation passed\n"; return 0; }
    catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1; }
}
