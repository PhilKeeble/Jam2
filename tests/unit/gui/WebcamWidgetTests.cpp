#include "WebcamWidgets.hpp"
#include "WebcamCodec.hpp"
#include "SessionStartupDialogs.hpp"
#include "GuiPresentation.hpp"
#include <QLabel>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QPushButton>
#include <QVBoxLayout>
#include <QTimer>
#include <QVideoWidget>
#include <QVideoSink>
#include <iostream>

using namespace jam2::gui;
namespace {
void require(bool value,const char* why) { if (!value) throw std::runtime_error(why); }
void events() { QCoreApplication::processEvents(); }
void videoSurface() {
    WebcamImage tile;
    auto* surface=tile.findChild<QVideoWidget*>();
    require(surface,"desktop video surface missing");
    QVideoFrame picture(QVideoFrameFormat({854,480},QVideoFrameFormat::Format_NV12));
    require(picture.map(QVideoFrame::WriteOnly),"NV12 video surface input unavailable");
    for (int i=0;i<2;++i) std::memset(picture.bits(i),128,picture.mappedBytes(i));
    picture.unmap();
    tile.setImage(picture); events();
    require(surface->videoSink()->videoFrame()==picture && !surface->isHidden(),"native frame lost before presentation");
    tile.setImage({}); events();
    require(surface->isHidden() && !surface->videoSink()->videoFrame().isValid(),"disabled webcam kept a native frame");
}
void views() {
    QWidget window; auto* layout=new QVBoxLayout(&window); WebcamViews views(window);
    layout->addWidget(views.embeddedHost()); window.show(); events();
    views.setPerformanceVisible(false); events();
    require(!views.floatingWindow()->isVisible(),"empty jam opened a camera window");
    QImage image(320,180,QImage::Format_RGB32); image.fill(Qt::green); const auto picture=jam2::video::picture(image);
    const QList<WebcamPeerView> peers{{1,"Alex",picture,"720p"},{2,"Elodie",picture,"720p"},{3,"Bob",picture,"1080p"}};
    views.setVideos(false,peers); events();
    require(views.floatingWindow()->isVisible() && !views.manuallyDetached(),"remote-only video did not automatically pop out outside performance");
    views.setPerformanceVisible(true); events();
    require(views.embeddedHost()->isVisible() && !views.floatingWindow()->isVisible(),"automatic pop-out did not return to performance");
    require(window.findChildren<WebcamImage*>().size()>=3,"remote camera tiles were not created");
    auto* pop=window.findChild<QPushButton*>("WebcamPopOut"); require(pop,"real pop-out action missing"); pop->click(); events();
    require(views.manuallyDetached() && views.floatingWindow()->isVisible(),"pop-out button did not detach");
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
    for (bool page : {false,true,false,true}) views.setPerformanceVisible(page);
    events(); require(views.floatingWindow()->isVisible() && views.floatingWindow()->geometry()==geometry,"navigation moved an already detached window");
    views.floatingWindow()->close(); events();
    require(!views.floatingWindow()->isVisible() && views.embeddedHost()->isVisible(),"closing pop-out did not dock picture");
    views.setVideos(true,{{0,"You",picture,"720p"},{1,"Alex",picture,"720p"}}); events();
    require(window.findChildren<WebcamImage*>().size()==2,"local preview is not visible by default");
    auto* selfPreview=window.findChild<QCheckBox*>("WebcamSelfPreview"); require(selfPreview && selfPreview->isChecked(),"local preview is not checked by default");
    views.setVideos(true,{{0,"You",picture,"720p"}}); events();
    const auto previewPosition=selfPreview->pos(); selfPreview->click(); events();
    require(window.findChildren<WebcamImage*>().isEmpty() && selfPreview->pos()==previewPosition,"hiding the only preview moved its checkbox");
    selfPreview->click(); events(); require(window.findChildren<WebcamImage*>().size()==1 && selfPreview->pos()==previewPosition,"showing the only preview moved its checkbox");
    bool foundSettings=false; for (auto* button : window.findChildren<QPushButton*>()) if (button->text()=="Settings") foundSettings=true;
    require(foundSettings,"camera panel action is not named Settings");
    views.popOut(); events(); views.floatingWindow()->resize(1200,800); events();
    require(views.floatingWindow()->size()==QSize(1200,800),"reopening video window restored a compact maximum"); views.dock(); events();
    views.setVideos(false,{}); events(); require(!views.embeddedHost()->isVisible(),"camera off left an empty overlay");
    views.setPerformanceVisible(false); views.setVideos(true,{{0,"You",{},"Reconnecting"}}); events();
    require(views.floatingWindow()->isVisible(),"local camera reconnect state hid enabled video");
    views.floatingWindow()->close(); events(); require(!views.floatingWindow()->isVisible(),"closing automatic window outside performance reopened it");
    views.setPerformanceVisible(true); events(); require(views.embeddedHost()->isVisible(),"suppressed pop-out lost its embedded view");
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
    QImage image(320,180,QImage::Format_RGB32); image.fill(Qt::blue); source.frameReady(jam2::video::picture(image)); events();
    require(widget.findChild<WebcamImage*>("WebcamPreview")->image().isValid(),"camera preview did not render captured frame");
    enabled->click(); events(); require(!widget.findChild<WebcamImage*>("WebcamPreview")->image().isValid(),"camera off left local preview visible");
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
