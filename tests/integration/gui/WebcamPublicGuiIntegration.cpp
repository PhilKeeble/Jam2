#include "AutomationProcess.hpp"
#include "LoopbackPortReservations.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QElapsedTimer>
#include <QSettings>
#include <QTemporaryDir>
#include <QCoreApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QThread>
#include <iostream>
#include <stdexcept>

using namespace std::chrono_literals;
namespace {
void require(bool okay,const char* why) { if (!okay) throw std::runtime_error(why); }
QJsonObject receive(AutomationProcess& process,const QString& expected) {
    QJsonObject event; QString error;
    if (!process.readEvent(event,15s,error)) throw std::runtime_error(error.toStdString());
    if (event.value("event").toString()!=expected) throw std::runtime_error(QJsonDocument(event).toJson(QJsonDocument::Compact).toStdString());
    return event;
}
QJsonObject request(AutomationProcess& process,QJsonObject command,const QString& expected="command_applied") {
    static int sequence=0; command["id"]=QStringLiteral("webcam-ui-%1").arg(++sequence); QString error;
    require(process.send(command,error),qPrintable(error)); return receive(process,expected);
}
QJsonObject snapshot(AutomationProcess& process,const QString& control) {
    return request(process,{{"type","snapshot"},{"control",control}},"snapshot");
}
QJsonObject state(const QJsonObject& snapshot) {
    if (!snapshot.value("control_found").toBool()) throw std::runtime_error((QStringLiteral("Public webcam control missing: ")+snapshot.value("requested_control").toString()).toStdString());
    return snapshot.value("control").toObject().value("state").toObject();
}
void invoke(AutomationProcess& process,const QString& control,const QString& operation="click",QJsonValue value={}) {
    QJsonObject command{{"type","invoke"},{"control",control},{"operation",operation}};
    if (!value.isUndefined()) command["value"]=value;
    request(process,command);
}
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv); if (argc!=2) return 2;
    try {
        QTemporaryDir storage; require(storage.isValid(),"webcam GUI test storage unavailable");
        const auto preferences=QDir(storage.path()).filePath("config/preferences.ini");
        require(QDir().mkpath(QFileInfo(preferences).absolutePath()),"create isolated camera preferences");
        const QByteArray missingCamera("jam2-unavailable-camera-for-defaults-test");
        { QSettings settings(preferences,QSettings::IniFormat);
          settings.setValue("create/webcam_device",missingCamera); settings.setValue("join/webcam_device",missingCamera);
          settings.setValue("create/name","Alice"); settings.setValue("join/name","Alex"); settings.sync(); }
        QString error;
        auto launch=[&](const QString& instance) {
            auto child=AutomationProcess::launch(QString::fromLocal8Bit(argv[1]),
                {"debug","gui-agent","--instance-id",instance,"--storage-root",storage.path()},error);
            require(bool(child),qPrintable(error)); receive(*child,"hello");
            const auto initial=snapshot(*child,"session.start");
            if (initial.value("window").toObject().value("active_modal_title")=="Start Local Engine") invoke(*child,"application.local-engine.cancel");
            return child;
        };
        auto shutdown=[&](AutomationProcess& child) {
            request(child,{{"type","shutdown"}}); receive(child,"shutdown"); int exit=-1;
            require(child.waitForExit(10s,exit,error) && exit==0,"public app did not shut down cleanly");
        };
        auto process=launch("webcam-public");
        require(!snapshot(*process,"webcam.open-settings").value("control_found").toBool(),"removed top-toolbar camera button still exists");
        require(!state(snapshot(*process,"performance.home.webcam")).value("enabled").toBool(),"webcam toggle is active outside a jam");
        for (const auto& role : {QStringLiteral("start"),QStringLiteral("join")}) {
            invoke(*process,"session."+role,"click-async");
            require(state(snapshot(*process,"webcam.quality")).value("index").toInt()==1,"startup camera quality did not default to 720p");
            invoke(*process,"webcam.enabled","set-checked",true);
            invoke(*process,"webcam.quality","set-index",role=="start" ? 2 : 0);
            invoke(*process,"session."+role+"-dialog.save-defaults");
            invoke(*process,"session."+role+"-dialog.cancel");
            invoke(*process,"session."+role,"click-async");
            require(state(snapshot(*process,"webcam.enabled")).value("checked").toBool(),"Save Defaults did not restore webcam enabled state");
            require(state(snapshot(*process,"webcam.quality")).value("index").toInt()==(role=="start" ? 2 : 0),"Save Defaults did not restore webcam quality");
            require(state(snapshot(*process,"webcam.device")).value("text")=="Selected camera unavailable","Save Defaults lost selected webcam identity");
            invoke(*process,"session."+role+"-dialog.cancel");
        }
        shutdown(*process); process.reset(); process=launch("webcam-reloaded");
        for (const auto& role : {QStringLiteral("start"),QStringLiteral("join")}) {
            invoke(*process,"session."+role,"click-async");
            require(state(snapshot(*process,"webcam.enabled")).value("checked").toBool(),"webcam default did not survive application restart");
            require(state(snapshot(*process,"webcam.quality")).value("index").toInt()==(role=="start" ? 2 : 0),"role-specific webcam quality did not survive restart");
            if (role=="start") invoke(*process,"session.start-dialog.save-defaults");
            invoke(*process,"session."+role+"-dialog.cancel");
        }
        { QSettings saved(preferences,QSettings::IniFormat);
          require(saved.value("create/webcam_device").toByteArray()==missingCamera && saved.value("join/webcam_device").toByteArray()==missingCamera,"role-specific webcam device defaults did not persist"); }
        const auto original=request(*process,{{"type","window.resize"},{"width",1280},{"height",800}});
        LoopbackPortReservations ports; require(ports.reserve(1,error),qPrintable(error)); const int port=ports.port(0); ports.release();
        request(*process,{{"type","jam.create"},{"port",port},{"name","Alice"},{"strategy","direct"},{"test_input","tone-440"}});
        require(!state(snapshot(*process,"session.start")).value("enabled").toBool() && !state(snapshot(*process,"session.join")).value("enabled").toBool(),"creator waiting for its first peer still enables Start/Join");
        auto camera=state(snapshot(*process,"performance.home.webcam"));
        require(camera.value("enabled").toBool(),"performance webcam action unavailable during waiting jam");
        if (!camera.value("checked").toBool()) invoke(*process,"performance.home.webcam");
        QElapsedTimer waiting; waiting.start();
        while (!state(snapshot(*process,"webcam.self-preview")).value("visible").toBool() && waiting.elapsed()<3000) QThread::msleep(20);
        require(state(snapshot(*process,"webcam.self-preview")).value("checked").toBool(),"self preview not enabled by default");
        const auto video=snapshot(*process,"webcam.self-preview").value("jam").toObject().value("webcam").toObject();
        for (const auto* field : {"capture_fps","encode_fps","encode_max_us","decode_max_us","decode_queue_drops","encode_mean_us","decode_mean_us","conversion_mean_us"})
            require(video.value(field).isDouble(),"public webcam diagnostics omitted measured pipeline performance");
        require(video.value("hardware_encode").isBool() && video.value("native_nv12").isBool() &&
            video.value("encoder_fallback").isString() && video.value("decode_threads").toInt()==3,
            "webcam acceleration details missing");
        require(video.value("keyframe_interval_frames").toInt()==
                (video.value("actual_height").toInt()==1080 ? 60 : 30),"incorrect webcam keyframe diagnostics");
        require(video.value("encoded_queue_capacity").toInt()==6 && video.value("encoder_buffer_ms").toInt()==100,
            "public webcam diagnostics omitted its encoded queue and burst bounds");
        require(video.value("capture_fps").toDouble()==0 && video.value("encode_fps").toDouble()==0,
            "unavailable camera reported invented frame rates");
        QJsonObject logged;
        const QDir logs(QDir(storage.path()).filePath("logs"));
        for (const auto& name : logs.entryList({"jam2_gui_*.log"},QDir::Files)) {
            QFile file(logs.filePath(name));
            require(file.open(QIODevice::ReadOnly),"failed to open webcam session log");
            while (!file.atEnd()) {
                const auto line=file.readLine();
                const auto start=line.indexOf("Webcam stats {");
                if (start<0) continue;
                logged=QJsonDocument::fromJson(line.mid(line.indexOf('{',start))).object();
            }
        }
        require(logged.value("enabled").toBool() && logged.value("peers").isArray() &&
            logged.value("encoded_picture_max_bytes").isDouble() && logged.value("hardware_encode").isBool() &&
            logged.value("encode_fps").toDouble(-1)==0,"session log omitted webcam diagnostics");
#ifdef Q_OS_MACOS
        require(logged.value("videotoolbox_low_latency").isBool() &&
            logged.value("videotoolbox_rate_window_ms").toInt(-1)==0 &&
            logged.value("videotoolbox_input_pool_creations").toInt(-1)==0,
            "inactive VideoToolbox encoder reported a configured session");
#endif
        require(state(snapshot(*process,"webcam.settings")).value("text")=="Settings","camera panel settings label was not renamed");
        invoke(*process,"webcam.settings","click-async");
        require(snapshot(*process,"webcam.quality").value("window").toObject().value("active_modal_title")=="Webcam","panel Settings did not open live camera controls");
        for (int index : {1,2}) {
            invoke(*process,"webcam.quality","set-index",index);
            const bool hd=index==2;
            QJsonObject active;
            waiting.restart();
            do {
                QThread::msleep(20);
                active=snapshot(*process,"webcam.quality").value("jam").toObject().value("webcam").toObject();
            } while (active.value("actual_height").toInt()!=(hd ? 1080 : 720) && waiting.elapsed()<2000);
            require(active.value("actual_height").toInt()==(hd ? 1080 : 720) &&
                active.value("fallback_after_ms").toInt()==(hd ? 15000 : 30000) &&
                active.value("fallback_cooldown_ms").toInt()==30000 && active.value("fallback_window_ms").toInt()==5000 &&
                active.value("fallback_min_fps").toInt()==(hd ? 18 : 12) && active.value("fallback_freeze_ms").toInt()==150 &&
                active.value("fallback_problem_count").toInt()==(hd ? 3 : 6),
                "live quality change did not apply its video fallback thresholds");
        }
        invoke(*process,"webcam.settings.close");
        const auto docked=snapshot(*process,"webcam.pop-out");
        const auto dockWidth=docked.value("window").toObject().value("width").toInt();
        const auto checkDock=[&] {
            const auto current=snapshot(*process,"webcam.pop-out");
            const auto button=state(current);
            require(button.value("unobscured").toBool() && button.value("text")=="Pop out",
                "workspace navigation hid or detached the camera panel");
            require(button.value("bounds")==state(docked).value("bounds") &&
                current.value("window").toObject().value("width").toInt()==dockWidth,
                "workspace navigation moved the dock or resized the main window");
        };
        checkDock();
        invoke(*process,"performance.home.open.looper");
        checkDock();
        request(*process,{{"type","window.resize"},{"width",1280},{"height",720}});
        require(state(snapshot(*process,"workspace.close")).value("unobscured").toBool() &&
            state(snapshot(*process,"webcam.pop-out")).value("unobscured").toBool(),
            "camera dock or Track controls were clipped at minimum window size");
        const auto iconTop=state(snapshot(*process,"looper.edit.undo")).value("bounds").toObject().value("y").toInt();
        for (const auto* id : {"looper.edit.undo","looper.edit.comp","looper.edit.copy",
                "looper.edit.record-settings","looper.edit.record","looper.export","looper.share-now",
                "looper.grid-lock","looper.timeline.zoom-in"}) {
            const auto icon=state(snapshot(*process,id));
            const auto bounds=icon.value("bounds").toObject();
            if (!icon.value("unobscured").toBool() || bounds.value("y").toInt()!=iconTop)
                throw std::runtime_error(QStringLiteral("Docked Track toolbar wrapped or clipped %1 at x=%2 y=%3 width=%4, expected y=%5")
                    .arg(id).arg(bounds.value("x").toInt()).arg(bounds.value("y").toInt())
                    .arg(bounds.value("width").toInt()).arg(iconTop).toStdString());
        }
        request(*process,{{"type","window.resize"},{"width",dockWidth},{"height",800}});
        for (const auto* page : {"chords","beats","lyrics","metronome"}) {
            invoke(*process,QStringLiteral("workspace.open.")+page);
            checkDock();
        }
        invoke(*process,"application.data");
        checkDock();
        invoke(*process,"application.data.close");
        invoke(*process,"webcam.pop-out");
        invoke(*process,"workspace.close");
        const auto detached=snapshot(*process,"webcam.pop-out");
        require(state(detached).value("text")=="Dock" && state(detached).value("visible").toBool() &&
            detached.value("window").toObject().value("width")==original.value("width"),
            "returning to Performance lost the pop-out or retained the extra width");
        invoke(*process,"performance.home.open.looper");
        invoke(*process,"webcam.pop-out");
        checkDock();
        invoke(*process,"workspace.close");
        checkDock();
        invoke(*process,"performance.home.webcam");
        require(snapshot(*process,"webcam.pop-out").value("window").toObject().value("width")==original.value("width"),
            "turning off the last webcam retained the extra width");
        require(state(snapshot(*process,"performance.home.webcam")).value("text")=="Enable Webcam","disabling webcam did not update its painted label");
        invoke(*process,"performance.home.open.looper");
        require(!state(snapshot(*process,"webcam.pop-out")).value("visible").toBool(),"Track navigation opened a video overlay with every camera off");
        invoke(*process,"workspace.close"); request(*process,{{"type","jam.leave"}});
        require(state(snapshot(*process,"session.start")).value("enabled").toBool() && state(snapshot(*process,"session.join")).value("enabled").toBool(),"leaving jam did not restore Start/Join");
        shutdown(*process);
        std::cout<<"public GUI: role camera defaults/restart, waiting-session buttons and live webcam action passed\n";
        return 0;
    } catch (const std::exception& e) { std::cerr<<"FAIL: "<<e.what()<<'\n'; return 1; }
}
