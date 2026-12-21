#include "TrackEditController.hpp"
#include "TrackTimelineWidget.hpp"
#include "TrackSeekController.hpp"
#include "TrackLoopController.hpp"
#include "PreparedMixRenderer.hpp"
#include "ControlWire.hpp"
#include "ControlMessageValidation.hpp"
#include "ConcurrentLooperMerge.hpp"
#include "TrackWorkspaceSupport.hpp"
#include "ContentLimits.hpp"
#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QTemporaryDir>
#include <QInputDialog>
#include <QPushButton>
#include <QMessageBox>
#include <QTimer>
#include <QMenu>
#include <QDir>
#include <QFileInfo>
#include <QStyleOptionSlider>
#include <QPointer>
#include <QWheelEvent>
#include <QComboBox>
#include <QSpinBox>
#include <QLineEdit>
#include <QScrollBar>
#include <QtEndian>
#include <array>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>

namespace
{
QString artifactFolder;
void require(bool value, const char* message)
{
    if (!value)
        throw std::runtime_error(message);
}
LooperLane source(QString id = "guitar", char hash = 'a', qint64 length = 48000)
{
    LooperLane lane;
    lane.id = id;
    lane.name = id;
    lane.assetHash = QString(64, QLatin1Char(hash));
    lane.assetPath = id + ".wav";
    lane.sampleRate = 48000;
    lane.sourceFrames = length;
    return lane;
}
LooperProject project()
{
    LooperProject p;
    require(p.appendLane(0, source()), "append guitar");
    auto empty = LooperLane{};
    empty.id = "bass";
    empty.name = "Bass";
    require(p.appendLane(0, empty), "append bass");
    return p;
}
int archived(const LooperProject& p, char hash)
{
    const auto& lanes = p.banks()[0].lanes;
    for (int i = 0; i < lanes.size(); ++i)
        if (lanes[i].itemKind == TrackItemKind::Take && lanes[i].assetHash == QString(64, QLatin1Char(hash)))
            return i;
    return -1;
}
void modelEdits()
{
    auto p = project();
    TrackEditController editor(p);
    const auto original = p.toJson();
    require(!editor.split(0, 0, 0) && !editor.split(0, 0, 48000), "invalid split rejected");
    require(editor.split(0, 0, 24000), "split succeeds");
    require(p.banks()[0].lanes.size() == 3 && p.banks()[0].lanes[2].trackId == "guitar" &&
                p.banks()[0].lanes[2].loopStartFrame == 24000,
            "split retains placement and original source offset");
    require(editor.undo() && p.toJson() == original, "undo split is exact");
    require(editor.redo(), "redo split");
    p.banks()[0].lanes[1].name = "Peer renamed bass";
    require(editor.undo() && p.banks()[0].lanes[1].name == "Peer renamed bass",
            "undo preserves unrelated newer edit");
    require(editor.redo(), "redo across unrelated edit");
    p.banks()[0].lanes[0].name = "Peer changed guitar";
    const auto conflict = p.toJson();
    require(!editor.undo() && p.toJson() == conflict && !editor.error().isEmpty(),
            "conflicting undo is atomic");

    p = project();
    editor.clearHistory();
    require(editor.split(0, 0, 24000), "split for move");
    require(editor.move(0, 2, 1, 12000), "move child clip across tracks");
    require(p.banks()[0].lanes[2].trackId == "bass" && p.banks()[0].lanes[2].startFrame == 12000 &&
                p.banks()[0].lanes[2].loopStartFrame == 24000,
            "cross-track move preserves source range");
    require(editor.move(0, 0, 1, 0) && p.banks()[0].lanes[0].assetHash.isEmpty(),
            "moving root audio preserves empty source track");
    require(editor.undo(), "undo cross-track move");
    const auto beforeTrim = p.toJson();
    require(!editor.trim(0, 0, 0, 0, 100000) && p.toJson() == beforeTrim, "invalid trim rolls back");
    require(editor.setFades(0, 0, 100, 200), "set fades");
    LooperProject restored;
    require(restored.loadJson(p.toJson()) && restored.toJson() == p.toJson(),
            "clip grouping and fades round trip");
    require(editor.removeClip(0, 0) && p.banks()[0].lanes[0].id == "guitar" &&
                p.banks()[0].lanes[0].assetHash.isEmpty(),
            "WAV removal preserves track identity");
    require(editor.undo() && !p.banks()[0].lanes[0].assetHash.isEmpty(), "undo WAV removal");
    require(editor.referencesAssetPath("guitar.wav", QDir::currentPath()),
            "undo retains source file reference");
    p.banks()[0].lanes[0].assetPath = "saved/guitar.wav";
    require(editor.undo(), "saving a hash-identical source does not invalidate undo");
    require(p.banks()[0].lanes[0].assetPath == "saved/guitar.wav",
            "undo keeps current materialized source path");
    auto malformed = p.toJson();
    auto banks = malformed["banks"].toArray();
    auto bank = banks[0].toObject();
    auto lanes = bank["lanes"].toArray();
    auto lane = lanes[0].toObject();
    lane["fade_in_frames"] = "-4";
    lanes[0] = lane;
    bank["lanes"] = lanes;
    banks[0] = bank;
    malformed["banks"] = banks;
    require(!restored.loadJson(malformed), "negative fades rejected when loading");

    p = project();
    editor.clearHistory();
    require(editor.copy(0, 0) && editor.paste(0, 1, 48000), "copy and paste to other track");
    require(p.banks()[0].lanes[2].startFrame == 48000 && p.banks()[0].lanes[2].trackId == "bass",
            "paste placement and track");
    require(editor.copy(0, 0, TrackFrameRange{12000, 60000}) && editor.paste(0, 0, 96000),
            "copy passage across tracks");
    require(p.banks()[0].lanes[3].startFrame == 96000 && p.banks()[0].lanes[4].startFrame == 132000,
            "passage copy preserves relative offsets and gaps");
    const int count = p.banks()[0].lanes.size();
    require(editor.duplicateTimeline(0, 192000) && p.banks()[0].lanes.size() == count * 2 - 1,
            "duplicate timeline retains one root per track and duplicates audio only");
    require(editor.undo(), "undo timeline duplication");
    require(editor.removeTrack(0, 0), "remove track");
    for (const auto& value : p.banks()[0].lanes)
        require(TrackEditController::ownerId(value) != "guitar", "remove track includes its children");
    require(editor.undo(), "restore removed track and clips");
    p = project();
    editor.clearHistory();
    require(editor.addTrack(0, LooperLane{}) && p.banks()[0].lanes.last().name == "Empty Track 1",
            "new tracks retain model-owned default names");
    require(editor.undo() && p.banks()[0].lanes.size() == 2, "undo adds no orphan track");
    require(editor.replaceAsset(0, 0, source("replacement", 'b')) && p.banks()[0].lanes[0].id == "guitar",
            "WAV replacement preserves track identity");
    require(editor.undo() && p.banks()[0].lanes[0].assetHash == QString(64, 'a'), "undo WAV replacement");
    require(editor.rename(0, 0, "Lead guitar") && editor.undo() && p.banks()[0].lanes[0].name == "guitar",
            "rename participates in edit history");
}
void recordingAndComp()
{
    LooperProject p;
    LooperLane root;
    root.id = "guitar";
    root.name = "Guitar";
    require(p.appendLane(0, root), "empty recording target");
    TrackEditController editor(p);
    require(editor.attachRecording(0, 0, source("take1", 'a')), "first take attaches");
    require(p.banks()[0].lanes.size() == 1, "first take uses existing lane");
    require(editor.attachRecording(0, 0, source("take2", 'b')), "record again");
    require(archived(p, 'a') >= 0 && archived(p, 'b') >= 0, "both takes remain available");
    const auto beforeComp = p.toJson();
    require(editor.comp(0, archived(p, 'a'), {12000, 24000}), "comp passage from older take");
    qint64 total = 0;
    for (const auto& l : p.banks()[0].lanes)
        if (l.itemKind != TrackItemKind::Take && !l.assetHash.isEmpty())
            total += TrackEditController::endFrame(l) - l.startFrame;
    require(total == 48000, "comp replaces passage without doubling timeline audio");
    require(editor.undo() && p.toJson() == beforeComp, "undo comp restores prior take");
    require(editor.attachRecording(0, 0, source("punch", 'c', 12000), TrackFrameRange{12000, 24000}),
            "punch attaches at selected timeline location");
    bool found = false;
    for (const auto& l : p.banks()[0].lanes)
        if (l.itemKind == TrackItemKind::Clip && l.assetHash == QString(64, 'c'))
        {
            found = true;
            require(l.startFrame == 12000 && l.loopStartFrame == 0 && l.loopEndFrame == 12000,
                    "punch source starts at captured sample zero");
        }
    require(found, "punch clip exists");
    auto huge = source("oversized", 'd');
    huge.startFrame = 999999999999LL;
    const auto valid = p.toJson();
    require(!editor.move(0, 0, 0, huge.startFrame) && p.toJson() == valid,
            "oversized placement is rejected atomically");
    LooperProject roundtrip;
    require(roundtrip.loadJson(p.toJson(true)), "shared take metadata decodes");

    // Two peers can split the same WAV into different clips. Hash-based import
    // de-duplication must not collapse either deliberately created region.
    auto base = project(), left = base, right = base;
    TrackEditController le(left), re(right);
    require(le.split(0, 0, 12000) && re.split(0, 0, 24000), "concurrent splits");
    const auto merged = mergeConcurrentLooperMetadata(
        {{"looper", base.toJson(true)}}, {{"looper", left.toJson(true)}}, {{"looper", right.toJson(true)}});
    require(merged["looper"].toObject()["banks"].toArray()[0].toObject()["lanes"].toArray().size() == 4,
            "concurrent same-WAV clips remain distinct");
}
void recordingModes()
{
    const auto emptyProject = []
    {
        LooperProject p;
        LooperLane root;
        root.id = "root";
        root.name = "Guitar";
        require(p.appendLane(0, root), "mode recording target");
        return p;
    };
    auto p = emptyProject();
    TrackEditController edit(p);
    TrackRecordingPlan plan;
    plan.loopEnd = 1000;
    require(edit.attachRecordingPasses(0, 0, source("capture", 'c', 2500), plan),
            "split loop recording into passes");
    auto count = [&](TrackItemKind kind)
    {
        int n = 0;
        for (const auto& l : p.banks()[0].lanes)
            if (l.itemKind == kind)
                ++n;
        return n;
    };
    auto root = [&]() -> const LooperLane& { return p.banks()[0].lanes[0]; };
    require(root().takeNumber == 2 && root().loopStartFrame == 1000 &&
                TrackEditController::endFrame(root()) == 1000,
            "last complete pass stays active when final pass is partial");
    require(count(TrackItemKind::Take) == 3, "complete and partial alternatives retained");
    require(edit.workingTakeNumber(0, 0) == 2 && edit.workingTakeNumber(-1, 0) == 0,
            "replace targets current complete take while preserving unused partial alternative");
    require(edit.undo() && count(TrackItemKind::Take) == 2 && root().takeNumber == 2,
            "undo removes only final partial pass");
    require(edit.undo() && root().takeNumber == 1 && count(TrackItemKind::Take) == 0,
            "undo next pass restores first complete recording");
    require(edit.redo() && edit.redo(), "loop passes redo");
    const auto beforeReplace = p.toJson();
    plan.mode = TrackRecordMode::ReplaceTake;
    plan.replaceTake = 2;
    require(edit.attachRecordingPasses(0, 0, source("replacement", 'd', 1500), plan),
            "replace two visited loop passes");
    bool prefix = false, tail = false;
    int maxTake = 0;
    for (const auto& l : p.banks()[0].lanes)
    {
        maxTake = qMax(maxTake, l.takeNumber);
        if (l.itemKind != TrackItemKind::Take && l.assetHash == QString(64, 'd'))
        {
            prefix |=
                l.startFrame == 0 && l.loopStartFrame == 1000 && TrackEditController::endFrame(l) == 500;
            tail |=
                l.startFrame == 500 && l.loopStartFrame == 500 && TrackEditController::endFrame(l) == 1000;
        }
    }
    require(prefix && tail && maxTake == 3,
            "replace preserves untouched tail and creates no new take number");
    int take = -1;
    for (int i = 0; i < p.banks()[0].lanes.size(); ++i)
        if (p.banks()[0].lanes[i].itemKind == TrackItemKind::Take && p.banks()[0].lanes[i].takeNumber == 2)
        {
            take = i;
            break;
        }
    require(take >= 0 && edit.comp(0, take, {0, 1000}), "comp spans all sections of a replaced take");
    require(edit.undo() && edit.undo() && edit.undo() && p.toJson() == beforeReplace,
            "replace undo restores exact originals");
    p = emptyProject();
    edit.clearHistory();
    plan.mode = TrackRecordMode::ReplaceTake;
    plan.replaceTake = 0;
    require(edit.attachRecordingPasses(0, 0, source("empty-replace", 'e', 400), plan) &&
                !root().assetHash.isEmpty(),
            "replace works on empty track");
    p = emptyProject();
    edit.clearHistory();
    plan.mode = TrackRecordMode::Overdub;
    require(edit.attachRecordingPasses(0, 0, source("layers", 'f', 2500), plan),
            "overdub creates loop layers");
    require(root().assetHash.isEmpty() && count(TrackItemKind::Layer) == 3 && count(TrackItemKind::Take) == 0,
            "overdub layers are audible additions rather than alternatives");
    LooperProject loaded;
    require(loaded.loadJson(p.toJson()) && loaded.toJson() == p.toJson(), "layer metadata roundtrip");
    require(edit.undo() && count(TrackItemKind::Layer) == 2, "undo removes latest overdub layer only");
    const auto before = p.toJson();
    plan.firstFrame = 1000;
    require(!edit.attachRecordingPasses(0, 0, source("bad", 'a', 100), plan) && p.toJson() == before,
            "invalid loop origin rolls back all passes");
    plan.firstFrame = 0;
    plan.punchStart = 200;
    plan.punchEnd = 800;
    plan.mode = TrackRecordMode::NewTake;
    require(edit.attachRecordingPasses(0, 0, source("punch", 'a', 2200), plan),
            "loop punch visits the same window each pass");
    for (const auto& l : p.banks()[0].lanes)
        if (l.itemKind == TrackItemKind::Take && !l.assetHash.isEmpty())
            require(l.startFrame == 200 && TrackEditController::endFrame(l) == 800,
                    "punch excludes outside-window audio");
}
void takeRemovalClearsComp()
{
    LooperProject project;
    auto root = source("take-owner", 'a', 96000); root.takeNumber = 1; root.gainDb = -6;
    require(project.appendLane(0, root), "main track for take deletion");
    auto first = root; first.id = "retained-one"; first.trackId = root.id; first.itemKind = TrackItemKind::Take;
    auto second = first; second.id = "retained-two"; second.assetHash = QString(64, 'b'); second.assetPath = "take-two.wav"; second.takeNumber = 2;
    require(project.appendLane(0, first) && project.appendLane(0, second), "retain both comp sources");
    auto other = source("other-track", 'b', 96000); other.assetPath = second.assetPath; other.takeNumber = 2;
    require(project.appendLane(0, other), "another track may use the same WAV and take number");
    auto layer = source("first-layer", 'c', 96000); layer.trackId = root.id;
    layer.itemKind = TrackItemKind::Layer; layer.parentTakeNumber = 1; layer.takeNumber = 1;
    require(project.appendLane(0, layer), "first performance retains an overdub layer");
    TrackEditController editor(project);
    require(editor.comp(0, 2, {24000, 48000}), "select part of take two into the main comp");
    auto legacy = source("legacy-part", 'a', 96000); legacy.itemKind = TrackItemKind::Clip; legacy.trackId = root.id;
    legacy.assetPath = root.assetPath;
    legacy.startFrame = 192000; legacy.stopFrame = 204000; legacy.loopStartFrame = 12000; legacy.loopEndFrame = 24000;
    require(project.appendLane(0, legacy), "legacy comp source can be moved without losing source ownership");
    const auto original = project.toJson();
    const auto index = [&](const QString& id) {
        for (int i = 0; i < project.banks()[0].lanes.size(); ++i) if (project.banks()[0].lanes[i].id == id) return i;
        return -1;
    };
    require(editor.removeWav(0, index(second.id), TrackEditController::WavRemovalScope::Take), "remove comped take two");
    for (const auto& lane : project.banks()[0].lanes)
        require(TrackEditController::ownerId(lane) != root.id || lane.takeNumber != 2,
                "deleting a take removes every main comp section sourced from that performance");
    require(index(other.id) >= 0 && !project.banks()[0].lanes[0].assetHash.isEmpty(),
            "take deletion preserves other performances and other tracks using the same WAV");
    require(editor.undo() && project.toJson() == original && editor.redo() && editor.undo(),
            "Undo and Redo restore take rows and main comp source sections together");
    require(editor.removeWav(0, index(first.id), TrackEditController::WavRemovalScope::Take) &&
                project.banks()[0].lanes[0].id == root.id && project.banks()[0].lanes[0].assetHash.isEmpty() &&
                project.banks()[0].lanes[0].gainDb == -6 && index(legacy.id) < 0 && index(second.id) >= 0,
            "deleting the take used by the root clears its WAV and legacy pieces while retaining the lane and remaining comp");
    require(editor.undo() && project.toJson() == original, "take deletion remains one reversible edit");
    require(editor.useTake(0, index(second.id)), "switch to a separate full take");
    const auto activeSecond = project.toJson();
    require(editor.removeWav(0, index(second.id), TrackEditController::WavRemovalScope::Take) &&
                project.banks()[0].lanes[0].assetHash.isEmpty() && index(layer.id) >= 0 &&
                !looperLaneAudible(project.banks()[0].lanes[index(layer.id)], project.banks()[0].lanes),
            "deleting the active take does not unexpectedly reactivate an older performance's layers");
    require(editor.undo() && project.toJson() == activeSecond, "Undo restores the selected take without altering older layer ownership");
}

void continuousRecording()
{
    constexpr qint64 eightBars = 32 * 24000;
    constexpr qint64 recorded = eightBars + 96000;
    LooperProject p;
    LooperLane track; track.id = "continuous"; track.name = "Continuous";
    require(p.appendLane(0, track), "continuous recording target");
    TrackEditController editor(p);
    TrackTimelineWidget widget;
    widget.bindEditor(editor); widget.resize(1100, 500);
    widget.setLanes({{track, {}, 0, {}}}, 0, 0, 0, 48000, eightBars, 120, 1, true);
    widget.setLoopEnabled(true);
    widget.setPlaybackMarkers(0, -1, -1);
    require(widget.loopRange().end == eightBars && !widget.selectedLoopRange(),
            "an eight-bar timeline with whole-track playback repetition is not a selected recording loop");
    TrackRecordingPlan plan;
    require(!plan.looping() && plan.timelineFrame(recorded) == recorded,
            "an unbounded take continues beyond eight bars without wrapping its recording position");
    widget.setRecordingPreview(TrackTimelineWidget::capturePreview(track.id, plan, recorded, 700000, true));
    require(widget.recordingPreview().cursorFrame == recorded && widget.recordingPreview().loopPass == 0 &&
                widget.recordingPreview().frames == recorded && widget.timelineFrames() >= recorded &&
                widget.liveRecordingGeometry().isValid(),
            "the live waveform and timeline extend as one continuous recording beyond the old end");
    const auto original = p.toJson();
    require(editor.attachRecordingPasses(0, 0, source("long-capture", 'c', recorded), plan) &&
                p.banks()[0].lanes.size() == 1 && TrackEditController::endFrame(p.banks()[0].lanes[0]) == recorded,
            "finishing an unbounded recording retains one complete WAV instead of splitting at the old timeline end");
    require(editor.undo() && p.toJson() == original, "Undo removes the whole continuous capture in one action");
    widget.setPlaybackMarkers(0, 1000, 3000);
    require(widget.selectedLoopRange() && widget.selectedLoopRange()->start == 48000 &&
                widget.selectedLoopRange()->end == 144000, "explicit loop markers supply the recording loop");
    widget.setLoopEnabled(false);
    require(!widget.selectedLoopRange(), "inactive loop markers do not force recording passes");
    widget.setLoopEnabled(true); widget.setPlaybackMarkers(0, -1, -1);
    require(!widget.selectedLoopRange(), "clearing loop markers restores continuous recording");
}

void mouse(QWidget& widget, QEvent::Type type, QPoint point, Qt::MouseButton button = Qt::LeftButton,
           Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QMouseEvent event(type, QPointF(point), QPointF(widget.mapToGlobal(point)), button,
                      type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton, modifiers);
    QApplication::sendEvent(&widget, &event);
    QApplication::processEvents();
}
void click(QWidget& widget, QPoint point)
{
    mouse(widget, QEvent::MouseButtonPress, point);
    mouse(widget, QEvent::MouseButtonRelease, point);
}
void key(QWidget& widget, int value, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
{
    QKeyEvent event(QEvent::KeyPress, value, modifiers);
    QApplication::sendEvent(&widget, &event);
}
QToolButton* button(TrackTimelineWidget& widget, const QString& id)
{
    for (auto* b : widget.findChildren<QToolButton*>())
        if (jam2::gui::guiControlId(*b) == (id == "snap" ? QStringLiteral("looper.grid-lock")
                                            : id == "fit" || id.startsWith("zoom-")
                                                ? QStringLiteral("looper.timeline.") + id
                                                : id == "export" || id == "share-now" ? QStringLiteral("looper.") + id
                                                : QStringLiteral("looper.edit.") + id))
            return b;
    throw std::runtime_error("missing toolbar button");
}
QString primaryModifierLabel()
{
#ifdef Q_OS_MACOS
    return QStringLiteral("Command");
#else
    return QStringLiteral("Ctrl");
#endif
}
void shortcutLabels()
{
    auto p = project();
    TrackEditController editor(p);
    TrackTimelineWidget widget;
    widget.resize(1120, 660);
    widget.show();
    QApplication::processEvents();
    for (const auto& [id, keys] : std::array{
             std::pair{"undo", "Z"}, std::pair{"redo", "Shift+Z"},
             std::pair{"copy", "C"}, std::pair{"paste", "V"},
             std::pair{"duplicate", "D"}, std::pair{"timeline", "Shift+D"},
             std::pair{"zoom-in", "mouse wheel"}, std::pair{"zoom-out", "mouse wheel"}})
    {
        const auto shortcut = primaryModifierLabel() + "+" + keys;
        const auto* control = button(widget, id);
        require(control->toolTip().endsWith(shortcut), "track toolbar tooltip names the platform shortcut modifier");
        require(control->accessibleName().endsWith(shortcut), "accessible track toolbar label names the platform modifier");
    }
    widget.bindEditor(editor);
    const auto refresh = [&]
    {
        QVector<LooperLaneStackWidget::LaneView> views;
        for (const auto& lane : p.banks()[0].lanes)
        {
            LooperLaneStackWidget::LaneView view;
            view.lane = lane;
            view.sourceFrames = lane.sourceFrames;
            views.append(view);
        }
        widget.setLanes(views, 0, 0, -1, 48000, 96000, 120, 1, false);
    };
    widget.onEdited = refresh;
    refresh();
    const auto original = p.toJson();
    key(widget, Qt::Key_D, Qt::ControlModifier);
    require(p.toJson() != original && button(widget, "undo")->isEnabled(),
            "the displayed primary-modifier shortcut duplicates selected audio");
    require(button(widget, "undo")->toolTip() ==
                QStringLiteral("Undo %1 · %2+Z").arg(editor.undoText(), primaryModifierLabel()),
            "dynamic undo tooltip retains the platform modifier and current edit");
    key(widget, Qt::Key_Z, Qt::ControlModifier);
    require(p.toJson() == original && button(widget, "redo")->isEnabled(),
            "the displayed undo shortcut restores the original audio");
    require(button(widget, "redo")->toolTip() ==
                QStringLiteral("Redo %1 · %2+Shift+Z").arg(editor.redoText(), primaryModifierLabel()),
            "dynamic redo tooltip retains the platform modifier and current edit");
    key(widget, Qt::Key_Z, Qt::ControlModifier | Qt::ShiftModifier);
    require(p.toJson() != original, "the displayed redo shortcut reapplies the edit");
}
void trackpadScrolling()
{
    QScrollArea area;
    area.setWidgetResizable(true);
    area.resize(1120, 540);
    auto* view = new TrackTimelineWidget;
    area.setWidget(view);
    QVector<LooperLaneStackWidget::LaneView> lanes;
    for (int i = 0; i < 6; ++i)
    {
        LooperLaneStackWidget::LaneView lane;
        lane.lane = source(QStringLiteral("track-%1").arg(i));
        lane.sourceFrames = lane.lane.sourceFrames;
        lanes.append(lane);
    }
    view->setLanes(lanes, 0, 0, -1, 48000, 192000, 120, 1, false);
    area.show();
    QApplication::processEvents();
    view->setTimelineZoomLevel(2, area.viewport()->width());
    QApplication::processEvents();
    auto* vertical = area.verticalScrollBar();
    auto* horizontal = area.horizontalScrollBar();
    require(vertical->maximum() > 300 && horizontal->maximum() > 300,
            "trackpad fixture scrolls along both axes");
    const auto wheel = [&](QPoint pixels, QPoint angles = {}, Qt::ScrollPhase phase = Qt::ScrollUpdate,
                           bool inverted = false, Qt::KeyboardModifiers modifiers = Qt::NoModifier)
    {
        const QPoint pos(horizontal->value() + 650, vertical->value() + view->rulerGeometry().height() + 300);
        QWheelEvent event(QPointF(pos), QPointF(view->mapToGlobal(pos)), pixels, angles, Qt::NoButton,
                          modifiers, phase, inverted, Qt::MouseEventSynthesizedBySystem);
        QApplication::sendEvent(view, &event);
        QApplication::processEvents();
        return event.isAccepted();
    };
    vertical->setValue(100);
    horizontal->setValue(100);
    wheel({0, -7}, {0, -14});
    const int verticalMovement = vertical->value() - 100;
    vertical->setValue(100);
    wheel({-1, -7}, {-2, -14});
    const int diagonalMovement = vertical->value() - 100;
    vertical->setValue(100);
    wheel({0, -1});
    const int pixelOnlyMovement = vertical->value() - 100;
    std::cout << "Trackpad vertical movement: requested=7 actual=" << verticalMovement
              << "; diagonal requested=7 actual=" << diagonalMovement
              << "; pixel-only requested=1 actual=" << pixelOnlyMovement << '\n';
    require(diagonalMovement == 7 && horizontal->value() == 101,
            "a slight horizontal trackpad delta does not discard vertical movement");
    require(verticalMovement == 7 && pixelOnlyMovement == 1,
            "vertical trackpad scrolling consumes exact pixel deltas");
    vertical->setValue(100);
    horizontal->setValue(100);
    require(wheel({}, {}, Qt::ScrollBegin) && vertical->value() == 100,
            "a zero-delta gesture begin leaves the viewport in place");
    for (int i = 0; i < 12; ++i)
        require(wheel({0, -1}, {0, -2}) && vertical->value() == 101 + i,
                "each one-pixel trackpad update advances smoothly without wheel-step quantization");
    require(wheel({0, -3}, {0, -6}, Qt::ScrollMomentum) && vertical->value() == 115,
            "trackpad momentum preserves pixel distance");
    require(wheel({}, {}, Qt::ScrollEnd) && vertical->value() == 115,
            "a zero-delta gesture end leaves the viewport in place");
    require(wheel({0, 4}, {0, 8}, Qt::ScrollUpdate, true) && vertical->value() == 111,
            "natural scrolling uses the already-directed pixel delta without a second inversion");
    require(wheel({-5, 0}, {-10, 0}) && horizontal->value() == 105 && vertical->value() == 111,
            "horizontal-only trackpad movement leaves vertical position alone");
    require(view->timelineZoomLevel() == 2 &&
                button(*view, "copy")->mapTo(area.viewport(), QPoint()).y() >= 0 &&
                button(*view, "copy")->mapTo(area.viewport(), QPoint()).y() < view->rulerGeometry().top() - vertical->value(),
            "ordinary trackpad scrolling keeps the toolbar pinned and does not zoom");
    vertical->setValue(100);
    horizontal->setValue(100);
    wheel({}, {0, -120}, Qt::NoScrollPhase);
    const int mouseVertical = vertical->value();
    require(mouseVertical > 100 && horizontal->value() == 100 && view->timelineZoomLevel() == 2,
            "a conventional vertical mouse wheel retains its scrollbar-step behavior");
    wheel({}, {-120, 0}, Qt::NoScrollPhase);
    require(horizontal->value() > 100 && vertical->value() == mouseVertical,
            "a conventional horizontal mouse wheel still scrolls independently");
    vertical->setValue(vertical->maximum() - 1);
    wheel({0, -8});
    require(vertical->value() == vertical->maximum(), "pixel scrolling clamps at the bottom");
    vertical->setValue(1);
    wheel({0, 8});
    require(vertical->value() == 0, "pixel scrolling clamps at the top");
    wheel({0, 60}, {}, Qt::ScrollUpdate, false, Qt::ControlModifier);
    require(view->timelineZoomLevel() == 3 && vertical->value() == 0,
            "primary-modifier trackpad wheel still zooms without vertical scrolling");
}
void trackInteractionUpdates()
{
    auto p = project();
    p.banks()[0].lanes[1] = source("bass", 'b');
    TrackEditController editor(p);
    QScrollArea area;
    area.setWidgetResizable(true);
    area.resize(1120, 660);
    auto* view = new TrackTimelineWidget;
    view->bindEditor(editor);
    area.setWidget(view);
    int selected = 0;
    const auto refresh = [&]
    {
        QVector<LooperLaneStackWidget::LaneView> lanes;
        for (const auto& lane : p.banks()[0].lanes)
        {
            LooperLaneStackWidget::LaneView v;
            v.lane = lane;
            v.sourceFrames = lane.sourceFrames;
            v.peaks.assign(100, .4f);
            lanes.append(v);
        }
        view->setLanes(lanes, selected, 0, -1, 48000, 192000, 120, 1, false);
    };
    view->onEdited = refresh;
    view->onSelected = [&](int item) { selected = item; };
    refresh();
    area.show();
    QApplication::processEvents();
    const auto ctrlClick = [&](int item)
    {
        const auto point = view->headerActionGeometry(item, TrackTimelineWidget::HeaderAction::Arm).center();
        mouse(*view, QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::ControlModifier);
        mouse(*view, QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::ControlModifier);
    };
    int armed = -1;
    view->onArm = [&](int item) { armed = item; };
    ctrlClick(1);
    require(view->selectedTrackIds() == QSet<QString>{"guitar", "bass"} && armed == -1,
            "Ctrl-click selects two stable track identities without firing header actions");
    const auto before = p.toJson();
    ctrlClick(1);
    require(view->selectedTrackIds().size() == 1, "only one track is selected before the timeline shortcut");
    key(*view, Qt::Key_D, Qt::ControlModifier | Qt::ShiftModifier);
    require(editor.undoText() == "Duplicate timeline" && p.banks()[0].lanes.size() == 4,
            "Ctrl+Shift+D duplicates the whole timeline rather than the selected clips");
    for (const auto& lane : p.banks()[0].lanes)
        if (lane.itemKind == TrackItemKind::Clip)
            require(lane.startFrame >= 192000, "timeline shortcut places duplicates after the whole timeline");
    const auto duplicated = p.toJson();
    QKeyEvent repeat(QEvent::KeyPress, Qt::Key_D, Qt::ControlModifier | Qt::ShiftModifier, {}, true);
    QApplication::sendEvent(view, &repeat);
    require(p.toJson() == duplicated, "holding the timeline shortcut cannot repeatedly duplicate the arrangement");
    button(*view, "undo")->click();
    require(p.toJson() == before, "Undo reverses the timeline shortcut as one edit");
    view->setInteractionsProtected(true);
    key(*view, Qt::Key_D, Qt::ControlModifier | Qt::ShiftModifier);
    require(p.toJson() == before, "timeline shortcut respects recording protection");
    view->setInteractionsProtected(false);
    ctrlClick(1);
    button(*view, "duplicate")->click();
    require(p.banks()[0].lanes.size() == 4 && editor.undoCount() == 1,
            "duplicate applies to both selected tracks as one undoable edit");
    button(*view, "undo")->click();
    require(p.toJson() == before && view->selectedTrackIds().size() == 2,
            "undo preserves multi-track selection");
    button(*view, "copy")->click();
    button(*view, "paste")->click();
    require(p.banks()[0].lanes.size() == 4, "copy and paste include both selected tracks");
    button(*view, "undo")->click();
    const auto groupStart = view->clipGeometry(0).center();
    mouse(*view, QEvent::MouseButtonPress, groupStart);
    mouse(*view, QEvent::MouseMove, groupStart + QPoint(40, 0));
    mouse(*view, QEvent::MouseButtonRelease, groupStart + QPoint(40, 0));
    require(p.banks()[0].lanes[0].startFrame > 0 &&
                p.banks()[0].lanes[0].startFrame == p.banks()[0].lanes[1].startFrame &&
                editor.undoCount() == 1,
            "dragging a selected group moves its tracks together with one undo step");
    button(*view, "undo")->click();
    const auto stableBass = p.banks()[0].lanes[1];
    const auto staleStart = view->clipGeometry(0).center();
    mouse(*view, QEvent::MouseButtonPress, staleStart);
    mouse(*view, QEvent::MouseMove, staleStart + QPoint(20, 0));
    p.banks()[0].lanes[1].muted = true;
    refresh();
    const auto incoming = p.toJson();
    mouse(*view, QEvent::MouseButtonRelease, staleStart + QPoint(20, 0));
    require(p.toJson() == incoming, "incoming changes to any selected track cancel a stale group drag");
    p.banks()[0].lanes[1] = stableBass;
    refresh();
    button(*view, "delete")->click();
    require(p.banks()[0].lanes.size() == 2 && p.banks()[0].lanes[0].assetHash.isEmpty() &&
                p.banks()[0].lanes[1].assetHash.isEmpty(),
            "group Delete removes WAVs while retaining both tracks");
    button(*view, "undo")->click();
    ctrlClick(1);
    require(view->selectedTrackIds() == QSet<QString>{"guitar"}, "Ctrl-click again deselects one track");
    click(*view, QPoint(50, view->clipGeometry(1).top() - 7));
    require(view->selectedTrackIds() == QSet<QString>{"bass"},
            "ordinary track click replaces multi-selection");
    const auto clip = view->clipGeometry(0);
    mouse(*view, QEvent::MouseMove, clip.center());
    require(view->toolTip().isEmpty() && view->cursor().shape() == Qt::OpenHandCursor,
            "lane body has no generic tooltip and shows its move cursor");
    struct CursorChanges : QObject
    {
        int count = 0;
        bool eventFilter(QObject*, QEvent* event) override
        {
            if (event->type() == QEvent::CursorChange)
                ++count;
            return false;
        }
    } cursorChanges;
    view->installEventFilter(&cursorChanges);
    for (int i = 0; i < 6; ++i)
        mouse(*view, QEvent::MouseMove, clip.center() + QPoint(i, 0));
    refresh();
    require(cursorChanges.count == 0, "clip hover keeps hand cursor stable without transient arrow resets");
    mouse(*view, QEvent::MouseMove, view->rulerGeometry().center());
    require(view->toolTip().isEmpty() && view->cursor().shape() == Qt::ArrowCursor &&
                cursorChanges.count == 1,
            "moving to ruler changes cursor once and has no repeating hover tooltip");
    const QPoint trimPoint(clip.left() + 4, clip.bottom() - 8);
    mouse(*view, QEvent::MouseMove, trimPoint);
    require(!view->cursor().pixmap().isNull(), "bottom trim grip displays a trim cursor");
    const auto trimCursorKey = view->cursor().pixmap().cacheKey();
    cursorChanges.count = 0;
    for (int i = 0; i < 6; ++i)
        mouse(*view, QEvent::MouseMove, trimPoint + QPoint(0, i % 2));
    require(cursorChanges.count == 0 && view->cursor().pixmap().cacheKey() == trimCursorKey,
            "trim hover reuses the same cursor without Windows cursor resets");
    mouse(*view, QEvent::MouseButtonPress, trimPoint);
    const auto trimBefore = p.toJson();
    mouse(*view, QEvent::MouseMove, trimPoint + QPoint(20, 0));
    require(view->clipGeometry(0).left() > clip.left() && p.toJson() == trimBefore,
            "trim updates visible edge during drag before committing");
    mouse(*view, QEvent::MouseButtonRelease, trimPoint + QPoint(20, 0));
    require(p.banks()[0].lanes[0].startFrame > 0 && p.banks()[0].lanes[0].loopStartFrame > 0,
            "visible bottom grip trims the source and timeline together");
    button(*view, "undo")->click();
    mouse(*view, QEvent::MouseMove, view->clipGeometry(0).topLeft() + QPoint(8, 8));
    require(!view->cursor().pixmap().isNull() && view->cursor().pixmap().cacheKey()!=trimCursorKey,
            "fade pull-tab has a distinct envelope cursor from moving and trimming");
    cursorChanges.count=0;
    const auto fadePoint=view->clipGeometry(0).topLeft()+QPoint(8,8);
    mouse(*view,QEvent::MouseMove,fadePoint+QPoint(1,0));
    require(cursorChanges.count==0,"fade envelope cursor remains stable on hover");
    const auto wheel = [&](QPoint delta, QPoint pixel = {}, Qt::KeyboardModifiers modifiers = Qt::ControlModifier)
    {
        const QPoint pos(area.horizontalScrollBar()->value() + 650, view->rulerGeometry().center().y());
        QWheelEvent event(QPointF(pos), QPointF(view->mapToGlobal(pos)), pixel, delta, Qt::NoButton,
                          modifiers, Qt::NoScrollPhase, false);
        QApplication::sendEvent(view, &event);
        QApplication::processEvents();
    };
    area.resize(1120, 400); QApplication::processEvents();
    require(area.verticalScrollBar()->maximum() > 0, "wheel fixture contains vertically scrollable track lanes");
    const auto verticalScroll = area.verticalScrollBar()->value();
    wheel({0, -120}, {}, Qt::NoModifier);
    require(view->timelineZoomLevel() == 0 && area.verticalScrollBar()->value() > verticalScroll,
            "ordinary wheel scrolls down the track lanes without zooming");
    wheel({0, 120}, {}, Qt::NoModifier);
    area.resize(1120, 660); QApplication::processEvents();
    wheel({0, 60});
    require(view->timelineZoomLevel() == 0, "partial wheel notch accumulates without a premature zoom");
    wheel({0, 60});
    require(view->timelineZoomLevel() == 1 && area.horizontalScrollBar()->value() > 0 &&
                button(*view, "zoom-in")->toolTip().contains(primaryModifierLabel() + "+mouse wheel"),
            "Ctrl+vertical wheel zooms at the mouse position and the tooltip describes its shortcut");
    const auto oldScroll = area.horizontalScrollBar()->value();
    wheel({-120, 0}, {}, Qt::NoModifier);
    require(view->timelineZoomLevel() == 1 && area.horizontalScrollBar()->value() > oldScroll,
            "horizontal wheel scrolls left and right without zooming");
    const auto right = button(*view, "zoom-in")->mapTo(area.viewport(), QPoint());
    require(right.x() >= 0 && right.x() + button(*view, "zoom-in")->width() <= area.viewport()->width(),
            "right-aligned timeline group remains visible after zooming and scrolling");
    const auto recordingButton = button(*view, "record")->mapTo(area.viewport(), QPoint());
    require(right.x() > recordingButton.x(), "timeline controls are to the right of recording controls");
    view->setPlaybackRunning(false);
    view->setPlaybackMarkers(0,-1,-1);
    area.horizontalScrollBar()->setValue(200);
    const auto parkedScroll=area.horizontalScrollBar()->value();
    view->setPlaybackMarkers(0,-1,-1);
    require(parkedScroll>0 && area.horizontalScrollBar()->value()==parkedScroll,"Follow does not pull a stopped timeline away from manual scrolling");
    view->setTimelineZoomLevel(2,area.viewport()->width());
    area.horizontalScrollBar()->setValue(600);
    view->setPlaybackMarkers(0,-1,-1);
    require(area.horizontalScrollBar()->value()==600,"zoomed stopped timeline stays browsable with Follow enabled");
    view->setPlaybackRunning(true);
    view->setPlaybackMarkers(0,-1,-1);
    require(area.horizontalScrollBar()->value()<600,"Follow resumes scrolling only while playback advances");
    view->setPlaybackRunning(false);
    view->setTimelineZoomLevel(1,area.viewport()->width());
    wheel({0, -120});
    require(view->timelineZoomLevel() == 0, "wheel down returns to fitted view");
    button(*view, "fit")->click();
    view->setPlaybackMarkers(-1, -1, -1);
    view->setInteractionsProtected(true);
    view->setRecordingPreview({"guitar", 24000, 12000, 250000, true});
    const auto live = view->liveRecordingGeometry();
    const auto head = view->playheadGeometry();
    require(live.isValid() && head.isValid() && view->livePeakCount() == 1,
            "recording draws a new live clip and playhead even without prepared playback");
    view->setRecordingPreview({"guitar", 24000, 24000, 750000, true});
    require(view->liveRecordingGeometry().width() > live.width() &&
                view->playheadGeometry().center().x() > head.center().x() && view->livePeakCount() == 2,
            "actual capture peaks grow the visible recording and advance its independent playhead");
    if (!artifactFolder.isEmpty())
    {
        require(QDir().mkpath(artifactFolder), "live preview artifact directory");
        require(view->grab().save(QDir(artifactFolder).filePath("track-live-recording.png")),
                "capture actual native live recording view");
    }
    for (int i = 3; i < 5000; ++i)
        view->setRecordingPreview({"guitar", 24000, i * 12000LL, i % 2 ? 700000 : 100000, true});
    require(view->livePeakCount() <= 2048, "live envelope history stays bounded during long takes");
    view->setRecordingPreview({"guitar", 0, 2400, 0, true});
    require(view->livePeakCount() == 1, "a new take resets the previous recording envelope");
    view->setRecordingPreview({"guitar", 24000, 0, 0, true, 12000});
    require(!view->liveRecordingGeometry().isValid() && view->playheadGeometry().isValid(),
            "punch pre-roll shows playback cursor before recording window");
    view->setRecordingPreview({"guitar", 24000, 24000, 500000, true, 72000});
    const auto heldWave = view->liveRecordingGeometry();
    view->setRecordingPreview({"guitar", 24000, 24000, 0, true, 84000});
    require(view->liveRecordingGeometry() == heldWave && view->playheadGeometry().left() > heldWave.right(),
            "punch waveform stays visible after out while playback cursor continues");
    view->setRecordingPreview({});
    require(!view->liveRecordingGeometry().isValid() && !view->playheadGeometry().isValid() &&
                view->livePeakCount() == 0,
            "recording cleanup clears live waveform and cursor");
    view->setInteractionsProtected(false);
    const auto unchanged = p.toJson();
    require(!editor.editTracks(0, {"guitar", "missing"}, TrackEditController::GroupEdit::RemoveWavs) &&
                p.toJson() == unchanged,
            "invalid group identity rolls back the entire edit");
    require(!editor.editTracks(0, {"guitar", "bass"}, TrackEditController::GroupEdit::Move, -1) &&
                p.toJson() == unchanged,
            "negative group placement rolls back without partially moving tracks");
}

void widgetPresentation()
{
    auto p = project();
    p.banks()[0].lanes[0].originKind = "recorded";
    TrackEditController editor(p);
    TrackTimelineWidget widget;
    // Reproduce the application's text-button padding inherited by the toolbar.
    widget.setStyleSheet("QToolButton { padding:7px 11px; }");
    widget.bindEditor(editor);
    widget.resize(1100, 540);
    const auto refresh = [&]
    {
        QVector<LooperLaneStackWidget::LaneView> views;
        for (const auto& lane : p.banks()[0].lanes)
        {
            LooperLaneStackWidget::LaneView view;
            view.lane = lane;
            view.sourceFrames = lane.sourceFrames;
            for (int bin = 0; bin < 400; ++bin)
                view.peaks.push_back(
                    static_cast<float>(.08 + .65 * std::abs(std::sin(bin * .17)) *
                                                 (.35 + .65 * std::abs(std::sin(bin * .031)))));
            views.append(view);
        }
        widget.setLanes(views, 0, 0, -1, 48000, 96000, 120, 1, false);
    };
    widget.onEdited = refresh;
    int changes = 0;
    widget.onGainChanged = [&](int item, double db)
    {
        ++changes;
        const auto lane = p.banks()[0].lanes[item];
        require(editor.setMix(0, item, db, lane.muted, lane.solo), "native slider edits owned track mix");
        refresh();
    };
    refresh();
    widget.show();
    QApplication::processEvents();
    auto* gain = widget.trackGainSlider(0);
    require(gain && gain->isVisible() && gain->isEnabled() && gain->value() == 625,
            "track header has an always-visible volume slider at unity");
    require(widget.trackGainSlider(1) && widget.trackGainSlider(1)->isVisible(),
            "empty tracks also retain visible volume controls");
    const auto handle = [](QSlider* slider)
    {
        QStyleOptionSlider option;
        option.initFrom(slider);
        option.orientation = Qt::Horizontal;
        option.minimum = slider->minimum();
        option.maximum = slider->maximum();
        option.sliderPosition = slider->value();
        option.sliderValue = slider->value();
        return slider->style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, slider);
    };
    const auto dragGain = [&]
    {
        const auto start = handle(gain).center();
        mouse(*gain, QEvent::MouseButtonPress, start);
        mouse(*gain, QEvent::MouseMove, start + QPoint(24, 0));
        return start + QPoint(24, 0);
    };
    auto end = dragGain();
    require(gain->isSliderDown() && changes == 0, "volume drag previews without creating repeated edits");
    refresh();
    require(widget.trackGainSlider(0) == gain && gain->isSliderDown(),
            "routine view refresh retains the live native slider and preview");
    mouse(*gain, QEvent::MouseButtonRelease, end);
    require(changes == 1 && editor.undoCount() == 1 && p.banks()[0].lanes[0].gainDb > 0,
            "one real volume drag commits one undoable mix change");
    require(gain->parentWidget()->findChildren<QLabel*>().back()->text().contains("dB"),
            "visible volume readout includes dB");
    button(widget, "undo")->click();
    require(p.banks()[0].lanes[0].gainDb == 0 && gain->value() == 625, "undo restores visible volume");
    key(*gain, Qt::Key_Right);
    require(changes == 2 && p.banks()[0].lanes[0].gainDb > 0, "native slider keyboard adjustment edits gain");
    const auto beforeCancel = p.toJson();
    end = dragGain();
    key(*gain, Qt::Key_Escape);
    mouse(*gain, QEvent::MouseButtonRelease, end);
    require(changes == 2 && p.toJson() == beforeCancel && !gain->isSliderDown(),
            "Escape cancels the actual volume preview without committing");
    end = dragGain();
    widget.setInteractionsProtected(true);
    mouse(*gain, QEvent::MouseButtonRelease, end);
    require(!gain->isEnabled() && changes == 2 && p.toJson() == beforeCancel,
            "recording cancels and disables an active volume drag");
    widget.setInteractionsProtected(false);
    end = dragGain();
    p.banks()[0].lanes[0].gainDb = -6;
    refresh();
    mouse(*gain, QEvent::MouseButtonRelease, end);
    require(changes == 2 && p.banks()[0].lanes[0].gainDb == -6,
            "incoming gain update cancels a stale local volume drag");
    p.banks()[0].lanes[0].gainDb = -6.013;
    refresh();
    click(*gain, handle(gain).center());
    require(changes == 2 && p.banks()[0].lanes[0].gainDb == -6.013,
            "clicking a stationary slider preserves exact stored gain without creating an edit");
    const auto beforeFade = p.toJson();
    const auto fadeHandle = widget.clipGeometry(0).topLeft() + QPoint(7, 7);
    mouse(widget, QEvent::MouseButtonPress, fadeHandle);
    const auto fadeImage = widget.grab().toImage();
    mouse(widget, QEvent::MouseMove, fadeHandle + QPoint(40, 0));
    require(p.toJson() == beforeFade && widget.grab().toImage() != fadeImage,
            "fade shades and waveform preview update before committing the model");
    if (!artifactFolder.isEmpty())
        widget.grab().save(QDir(artifactFolder).filePath("track-fade-preview.png"));
    mouse(widget, QEvent::MouseButtonRelease, fadeHandle + QPoint(40, 0));
    require(p.banks()[0].lanes[0].fadeInFrames > 0,
            "visible clip corner edits a fade without a duration modal");
    button(widget, "undo")->click();
    require(p.toJson() == beforeFade, "visible fade edit remains undoable");
    bool snapped = true;
    widget.onGridLockChanged = [&](bool enabled)
    {
        snapped = enabled;
        p.setGridLockEnabled(enabled);
    };
    button(widget, "snap")->click();
    require(snapped && p.gridLockEnabled() && button(widget, "snap")->isChecked(),
            "toolbar grid icon updates typed snap state");
    widget.setGridLockEnabled(false);
    require(!button(widget, "snap")->isChecked(), "incoming grid setting updates the toolbar icon");
    snapped = false;
    button(widget, "snap")->setChecked(true);
    require(snapped && p.gridLockEnabled(), "automation checking the grid icon updates the same typed state");
    widget.setGridLockEnabled(false);
    require(!button(widget, "fit")->isEnabled() && !button(widget, "zoom-out")->isEnabled(),
            "fitted timeline disables fit and zoom-out");
    button(widget, "zoom-in")->click();
    require(widget.timelineZoomLevel() == 1 && widget.minimumWidth() > 1100 &&
                button(widget, "fit")->isEnabled(),
            "toolbar zoom changes the actual native timeline width");
    button(widget, "zoom-out")->click();
    require(widget.timelineZoomLevel() == 0, "toolbar zoom-out returns to fit");
    for (int n = 0; n < 6; ++n)
        button(widget, "zoom-in")->click();
    require(widget.timelineZoomLevel() == 6 && !button(widget, "zoom-in")->isEnabled(),
            "timeline zoom has a bounded maximum");
    widget.setInteractionsProtected(true);
    button(widget, "fit")->click();
    require(widget.timelineZoomLevel() == 0 && !button(widget, "snap")->isEnabled(),
            "view zoom remains usable while recording protects edits");
    widget.setInteractionsProtected(false);
    widget.resize(1100, widget.height());
    widget.setPlaybackRunning(true);
    widget.setPlaybackMarkers(1500, -1, -1);
    widget.setQueuedSeek(500, 2);
    widget.setGridPosition(0, false, 120, 4, 1);
    const auto ruler = widget.rulerGeometry();
    const auto baselineRuler = widget.grab(ruler).toImage();
    const auto playbackHead = widget.playheadGeometry();
    for (const auto ms : {0, 499, 500, 1000, 2000})
    {
        widget.setGridPosition(ms, true, 120, 4, 1);
        require(widget.grab(ruler).toImage() == baselineRuler && widget.playheadGeometry() == playbackHead,
                "running metronome does not paint a second position marker or move the playback head");
    }
    widget.setGridPosition(500, false, 120, 4, 1);
    require(widget.grab(ruler).toImage() == baselineRuler, "stopping the metronome leaves the single timeline position indicator unchanged");
    const auto painted = widget.grab().toImage();
    const auto headPixel = QPoint(playbackHead.center().x(), ruler.top() + 7) * painted.devicePixelRatio();
    require(painted.pixelColor(headPixel) == jam2::gui::theme::playhead,
            "native ruler retains the visible playback head after removing the metronome dot");
    bool sawSpacing = false, sawWidth = false, sawIcon = false;
    int fullEditX = 0;
    auto* toolbar = widget.findChild<QScrollArea*>();
    require(toolbar && toolbar->widget(), "Track has a single scrollable toolbar");
    for (const int width : {1920, 1800, 1760, 1720, 1680, 1640, 1600, 1560, 1520, 1480, 1440, 1400, 1360, 1280, 1100, 1040, 1000, 960, 920, 900, 800, 640, 1920})
    {
        widget.resize(width, widget.height());
        QApplication::processEvents();
        const auto first = button(widget, "undo")->mapTo(&widget, QPoint());
        const auto* viewport = toolbar->viewport();
        auto* scroll = toolbar->horizontalScrollBar();
        require(toolbar->geometry().bottom() < widget.loopGeometry().top() && !toolbar->verticalScrollBar()->isVisible(),
            "the single toolbar row stays above the loop strip");
        if (width >= 920)
            require(scroll->maximum() == 0, "a compact laptop viewport shows all toolbar groups without scrolling");
        QVector<QRect> hitTargets;
        for (auto* tool : widget.findChildren<QToolButton*>())
        {
            require(tool->width() >= 25 && tool->height() >= 36 && tool->iconSize().width() >= 23,
                    "compact toolbar keeps usable buttons and readable artwork");
            if (width == 1920) require(tool->height() == 48 && tool->iconSize().width() == 40,
                    "wide layouts restore original icon size");
            const QRect bounds(tool->mapTo(&widget, QPoint()), tool->size());
            for (const auto& other : hitTargets) require(!bounds.intersects(other), "responsive toolbar hit targets never overlap");
            hitTargets.append(bounds);
            require(bounds.top() == first.y() && toolbar->widget()->rect().contains(
                        QRect(tool->mapTo(toolbar->widget(), QPoint()), tool->size())),
                    "every Track icon is on the same row and inside the toolbar");
            if (!scroll->maximum()) require(widget.rect().contains(bounds), "all icons fit without clipping");
            const auto pixels = tool->icon().pixmap(tool->iconSize(), QIcon::Normal).toImage();
            QRect ink;
            for (int y = 0; y < pixels.height(); ++y)
                for (int x = 0; x < pixels.width(); ++x)
                    if (qAlpha(pixels.pixel(x, y)) > 64)
                        ink = ink.united(QRect(x, y, 1, 1));
            require(qMax(ink.width(), ink.height()) >= tool->iconSize().width() * .9,
                    "icon artwork itself fills the button rather than retaining tiny padded glyphs");
            if (tool->isEnabled() && tool != button(widget, "record")) {
                const auto rendered = tool->grab().toImage();
                QRect strokes;
                for (int y = 0; y < rendered.height(); ++y)
                    for (int x = 0; x < rendered.width(); ++x) {
                        const auto color = rendered.pixelColor(x, y);
                        if (color.red() > 200 && color.green() > 200 && color.blue() > 180)
                            strokes |= QRect(x, y, 1, 1);
                    }
                const auto paintedSize = qMax(strokes.width(), strokes.height()) / rendered.devicePixelRatio();
                require(paintedSize >= 20,
                        "compact toolbar strokes fill the padded interior under the inherited application theme");
                if (tool->width() == 30) require(tool->styleSheet().contains("padding:2px 2px"),
                        "30-pixel buttons retain two pixels of padding around their artwork");
                if (tool->width() == 48) require(strokes.width() / rendered.devicePixelRatio() <= 26 &&
                        strokes.height() / rendered.devicePixelRatio() <= 34,
                        "full-size toolbar retains its original breathing room around the icons");
            }
        }
        QPoint previous(-1, -1);
        for (const auto* id : {"undo", "select", "copy", "new-take", "record", "export", "follow"})
        {
            const auto* group = button(widget, id)->parentWidget();
            const auto position = group->mapTo(&widget, QPoint());
            require((previous.y() < 0 || position.y() == previous.y()) && position.x() > previous.x(),
                    "toolbar order is history, edit, clips, settings, actions, then timeline at every width");
            previous = position;
        }
        require(gain->isVisible() && gain->width() >= 140, "volume stays visible at narrower widths");
        const auto* undo = button(widget, "undo");
        const int editX = button(widget, "select")->parentWidget()->x();
        if (width == 1920) fullEditX = editX;
        else if (undo->width() == 48) sawSpacing |= editX < fullEditX && undo->iconSize().width() == 40;
        else if (undo->iconSize().width() == 40) sawWidth |= undo->height() == 48;
        else sawIcon = true;
        if (width <= 800) {
            require(scroll->isVisible() && scroll->maximum() > 0, "very narrow views can reach the remaining controls");
            const auto beforeScroll = widget.rulerGeometry();
            scroll->setValue(scroll->maximum());
            const auto* last = button(widget, "zoom-in");
            require(viewport->rect().contains(QRect(last->mapTo(viewport, QPoint()), last->size())) &&
                        widget.rulerGeometry() == beforeScroll,
                    "scrolling to the final icon leaves the timeline in place");
            scroll->setValue(0);
            require(button(widget, "undo")->mapTo(&widget, QPoint()) == first, "toolbar can scroll back to history");
        }
        if (!artifactFolder.isEmpty())
        {
            require(QDir().mkpath(artifactFolder), "create native layout artifact folder");
            require(widget.grab().save(
                        QDir(artifactFolder).filePath(QStringLiteral("track-layout-%1.png").arg(width))),
                    "capture native layout at review widths");
        }
    }
    require(sawSpacing && sawWidth && sawIcon, "toolbar spends spacing, then width, and finally icon size as the viewport narrows");
    int armed = -1;
    widget.onArm = [&](int item) { armed = item; };
    widget.onMute = [&](int item)
    {
        const auto lane = p.banks()[0].lanes[item];
        require(editor.setMix(0, item, lane.gainDb, !lane.muted, lane.solo), "mute from track header");
        refresh();
    };
    widget.onSolo = [&](int item)
    {
        const auto lane = p.banks()[0].lanes[item];
        require(editor.setMix(0, item, lane.gainDb, lane.muted, !lane.solo), "solo from track header");
        refresh();
    };
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Arm).center());
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Mute).center());
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Solo).center());
    require(armed == 0 && widget.laneViews()[0].lane.muted && widget.laneViews()[0].lane.solo,
            "larger header control hit areas still route arm, mute and solo to their track");
    bool trackMenuSeen = false;
    const auto beforeMenu = p.toJson();
    QTimer::singleShot(0,
                       [&]
                       {
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
        {
            trackMenuSeen = true;
            menu->close();
        }
    });
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Menu).center());
    require(trackMenuSeen && p.toJson() == beforeMenu,
            "track header menu opens its real native popup and cancels without edits");
    int renamed = -1;
    widget.onRename = [&](int item) { renamed = item; };
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Rename).center());
    require(renamed == 0, "visible pencil routes rename to its track");
    bool deleteSeen = false;
    const auto beforeDelete = p.toJson();
    QTimer::singleShot(0,
                       [&]
                       {
        if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
        {
            deleteSeen = true;
            dialog->reject();
        }
    });
    click(widget, widget.headerActionGeometry(1, TrackTimelineWidget::HeaderAction::Delete).center());
    require(deleteSeen && p.toJson() == beforeDelete,
            "visible trash opens a real cancellable track deletion dialog");
    QPointer<QSlider> removed = widget.trackGainSlider(1);
    QTimer::singleShot(0,
                       []
                       {
        if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
            for (auto* choice : dialog->buttons())
                if (dialog->buttonRole(choice) == QMessageBox::DestructiveRole)
                    choice->click();
    });
    click(widget, widget.headerActionGeometry(1, TrackTimelineWidget::HeaderAction::Delete).center());
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(p.banks()[0].lanes.size() == 1 && removed.isNull() && widget.trackGainSlider(0) == gain,
            "confirmed header deletion removes only its track and owned volume control");
}
void widgetActions()
{
    auto p = project();
    TrackEditController editor(p);
    TrackTimelineWidget widget;
    widget.bindEditor(editor);
    widget.resize(1100, 500);
    auto refresh = [&]
    {
        QVector<LooperLaneStackWidget::LaneView> views;
        for (const auto& l : p.banks()[0].lanes)
        {
            LooperLaneStackWidget::LaneView v;
            v.lane = l;
            v.assetPath = l.assetPath;
            v.sourceFrames = l.sourceFrames;
            for (int bin = 0; bin < 400; ++bin)
                v.peaks.push_back(static_cast<float>(.08 + .65 * std::abs(std::sin(bin * .17)) *
                                                               (.35 + .65 * std::abs(std::sin(bin * .031)))));
            views.append(v);
        }
        widget.setLanes(views, 0, 0, -1, 48000, 96000, 120, 1, false);
    };
    widget.onEdited = refresh;
    refresh();
    widget.show();
    QApplication::processEvents();
    widget.setPlaybackMarkers(0, -1, -1);
    qint64 seek = -1;
    widget.onSeek = [&](qint64 f) { seek = f; };
    click(widget, widget.rulerGeometry().center());
    require(seek > 45000 && seek < 50000, "real ruler seeks");
    const QPoint betweenBeats(widget.rulerGeometry().left() + widget.rulerGeometry().width() * 7 / 16,
                              widget.rulerGeometry().center().y());
    button(widget, "snap")->click();
    click(widget, betweenBeats);
    require(seek == 24000, "Snap floors an actual ruler click to the preceding beat rather than the nearest beat");
    QString seekError;
    require(widget.invokeGuiVirtualControl("looper.playback-cursor", "set-value", 875, seekError) && seek == 24000,
            "the real cursor action follows the same preceding-beat snap as mouse seeking");
    button(widget, "snap")->click();
    click(widget, betweenBeats);
    require(seek > 41000 && seek < 43000, "disabling Snap restores exact ruler placement");
    require(widget.invokeGuiVirtualControl("looper.playback-cursor", "set-value", 875, seekError) && seek == 42000,
            "unsnapped cursor actions retain their precise timeline position");
    seek=-1;
    click(widget,QPoint(widget.rulerGeometry().right()-30,widget.clipGeometry(1).center().y()));
    require(seek == -1,"blank lane selection leaves the playback marker unchanged");
    seek=-1;
    click(widget,widget.clipGeometry(0).center());
    require(seek == -1,"single clip selection does not seek playback");
    TrackFrameRange loop;
    widget.onLoopRange = [&](TrackFrameRange r) { loop = r; };
    const auto lr = widget.loopGeometry();
    mouse(widget, QEvent::MouseButtonPress, {lr.left() + lr.width() / 4, lr.center().y()});
    mouse(widget, QEvent::MouseMove, {lr.left() + lr.width() * 3 / 4, lr.center().y()});
    mouse(widget, QEvent::MouseButtonRelease, {lr.left() + lr.width() * 3 / 4, lr.center().y()});
    require(loop.start > 22000 && loop.start < 26000 && loop.end > 70000 && loop.end < 74000,
            "real loop strip creates range");
    require(widget.invokeGuiVirtualControl("looper.playback-cursor", "set-value", 1750, seekError) && seek == 84000,
            "ruler seeking after an active loop keeps the exact chosen destination");
    button(widget, "split")->click();
    const auto cg = widget.clipGeometry(0);
    click(widget, cg.center());
    require(p.banks()[0].lanes.size() == 3, "real scissors splits waveform");
    button(widget, "undo")->click();
    require(p.banks()[0].lanes.size() == 2, "real undo control");
    button(widget, "redo")->click();
    require(p.banks()[0].lanes.size() == 3, "real redo control");
    button(widget, "delete")->click();
    require(p.banks()[0].lanes.size() == 3 && p.banks()[0].lanes[0].assetHash.isEmpty(),
            "real delete WAV action retains lane");
    button(widget, "undo")->click();
    button(widget, "follow")->click();
    require(!widget.followPlayhead(), "follow toggle state");
    int recorded = -1;
    widget.onRecord = [&] { recorded = 0; };
    button(widget, "record")->click();
    require(recorded == -1 && !button(widget, "record")->isEnabled(),
            "selected track does not implicitly arm or start a recording");
    bool punch = false;
    widget.onPunchChanged = [&](bool value) { punch = value; };
    button(widget, "punch")->click();
    require(punch && widget.punchEnabled(), "punch control typed state");
    auto* punchHint = widget.findChild<QLabel*>(QStringLiteral("TrackPunchRangeHint"));
    require(punchHint && punchHint->isVisible() && punchHint->text().contains("loop bar") &&
                punchHint->geometry().bottom() < widget.rulerGeometry().top() &&
                punchHint->fontMetrics().horizontalAdvance(punchHint->text()) <= punchHint->width(),
            "Punch exposes an unclipped instruction beside the loop bar without covering the ruler");
    const auto priorPunchRange = widget.loopRange();
    const auto strip = widget.loopGeometry();
    const QPoint leftHandle(strip.left() + strip.width() / 4, strip.center().y());
    mouse(widget, QEvent::MouseButtonPress, leftHandle);
    mouse(widget, QEvent::MouseMove, leftHandle + QPoint(strip.width() / 8, 0));
    mouse(widget, QEvent::MouseButtonRelease, leftHandle + QPoint(strip.width() / 8, 0));
    require(widget.punchEnabled() && widget.loopRange().start > priorPunchRange.start &&
                widget.loopRange().end == priorPunchRange.end && punchHint->isVisible(),
            "dragging the real loop-bar handle narrows the active punch range while keeping guidance visible");
    if (!artifactFolder.isEmpty()) widget.grab().save(QDir(artifactFolder).filePath("track-punch-guidance.png"));
    button(widget, "punch")->click();
    require(!punchHint->isVisible() && !widget.punchEnabled(), "punch guidance hides when Punch is switched off");
    button(widget, "punch")->click();
    widget.setInteractionsProtected(true);
    const auto locked = p.toJson();
    key(widget, Qt::Key_Delete);
    click(widget, widget.rulerGeometry().center());
    require(p.toJson() == locked && !button(widget, "split")->isEnabled(),
            "recording protects actual controls");
    button(widget, "follow")->click();
    require(widget.followPlayhead(), "follow remains usable while recording");
    widget.setInteractionsProtected(false);
    button(widget, "select")->click();
    const auto beforeDrag = p.toJson();
    const auto rect = widget.clipGeometry(0);
    mouse(widget, QEvent::MouseButtonPress, rect.center());
    mouse(widget, QEvent::MouseMove, rect.center() + QPoint(30, 0));
    key(widget, Qt::Key_Escape);
    mouse(widget, QEvent::MouseButtonRelease, rect.center() + QPoint(30, 0));
    require(p.toJson() == beforeDrag, "escape cancels a live clip drag");
    require(editor.attachRecording(0, 0, source("second", 'b')), "prepare take view");
    refresh();
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    QApplication::processEvents();
    const int take = archived(p, 'a');
    const auto takeRect = widget.takeGeometry(take);
    require(takeRect.isValid(), "take expander reveals alternate waveform");
    const auto before = p.toJson();
    mouse(widget,QEvent::MouseButtonPress,takeRect.topLeft()+QPoint(20,20));
    mouse(widget,QEvent::MouseMove,takeRect.topLeft()+QPoint(120,20));
    mouse(widget,QEvent::MouseButtonRelease,takeRect.topLeft()+QPoint(120,20));
    require(editor.undoText() == "Move take" && editor.undo() && p.toJson() == before,
            "normal take dragging moves the take rather than implicitly comping it, and Undo restores it");
    key(widget,Qt::Key_C);
    require(button(widget,"comp")->isChecked() && !button(widget,"select")->isChecked(),"C selects dedicated Comp tool");
    const auto unrelated =
        QRect(widget.rulerGeometry().left(),
              widget.headerActionGeometry(1, TrackTimelineWidget::HeaderAction::Arm).top() - 80, 200, 80);
    const auto unrelatedBefore = widget.grab(unrelated).toImage();
    mouse(widget, QEvent::MouseButtonPress, takeRect.topLeft() + QPoint(20, 20));
    mouse(widget, QEvent::MouseMove, takeRect.topLeft() + QPoint(120, 20));
    require(p.toJson() == before && widget.grab(unrelated).toImage() == unrelatedBefore,
            "comp preview does not shade unrelated tracks or commit early");
    if (!artifactFolder.isEmpty())
        widget.grab().save(QDir(artifactFolder).filePath("track-comp-preview.png"));
    mouse(widget, QEvent::MouseButtonRelease, takeRect.topLeft() + QPoint(120, 20));
    require(p.toJson() != before, "dragging real take waveform with Comp tool replaces the selected passage");
    button(widget,"select")->click();
    if (!artifactFolder.isEmpty())
    {
        require(QDir().mkpath(artifactFolder), "create native view artifact folder");
        require(widget.grab().save(QDir(artifactFolder).filePath("track-editor.png")),
                "capture native production track view");
    }
    const auto modalBefore = p.toJson();
    QStringList menuLabels;
    QTimer::singleShot(0,
                       [&]
                       {
        if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
        {
            for (auto* entry : menu->actions())
                menuLabels.append(entry->text());
            menu->close();
        }
    });
    mouse(widget, QEvent::MouseButtonPress, widget.clipGeometry(0).center(), Qt::RightButton);
    require(menuLabels == QStringList{"Remove WAV", "Analyze WAV", "Reveal WAV"} && p.toJson() == modalBefore,
            "WAV popup contains only the requested three actions in order and cancels without edits");
    int analyzed = -1, revealed = -1;
    widget.onAnalyzeWav = [&](int item) { analyzed = item; };
    widget.onRevealWav = [&](int item) { revealed = item; };
    const auto chooseWavAction = [&](int index)
    {
        QTimer::singleShot(0,
                           [index]
                           {
            if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget()))
            {
                menu->setActiveAction(menu->actions()[index]);
                QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
                QApplication::sendEvent(menu, &enter);
            }
        });
        mouse(widget, QEvent::MouseButtonPress, widget.clipGeometry(0).center(), Qt::RightButton);
    };
    chooseWavAction(1);
    chooseWavAction(2);
    require(analyzed == 0 && revealed == 0,
            "simplified WAV menu routes analyze and reveal to the clicked clip");
    chooseWavAction(0);
    require(p.banks()[0].lanes[0].assetHash.isEmpty() &&
                p.banks()[0].lanes.size() == widget.laneViews().size(),
            "WAV menu removes audio while retaining the track");
    button(widget, "undo")->click();
    const auto fadeRect = widget.clipGeometry(0);
    const auto fadeHandle = fadeRect.topLeft() + QPoint(7, 7);
    const auto fadeBefore = p.toJson();
    mouse(widget, QEvent::MouseButtonPress, fadeHandle);
    mouse(widget, QEvent::MouseMove, fadeHandle + QPoint(12, 0));
    key(widget, Qt::Key_Escape);
    mouse(widget, QEvent::MouseButtonRelease, fadeHandle + QPoint(12, 0));
    require(p.toJson() == fadeBefore, "Escape cancels the visible fade handle without a duration dialog");
    const auto dragged = widget.clipGeometry(0).center();
    mouse(widget, QEvent::MouseButtonPress, dragged);
    mouse(widget, QEvent::MouseMove, dragged + QPoint(20, 0));
    p.banks()[0].lanes[0].assetHash = QString(64, 'd');
    refresh();
    const auto remote = p.toJson();
    mouse(widget, QEvent::MouseButtonRelease, dragged + QPoint(20, 0));
    require(p.toJson() == remote, "incoming source replacement cancels stale drag");
    int dropped = -1;
    widget.onWavDropped = [&](int row, const QString&) { dropped = row; };
    QMimeData mime;
    mime.setUrls({QUrl::fromLocalFile("C:/fixture.wav")});
    const auto target = widget.clipGeometry(1).center();
    QDragEnterEvent enter(target, Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &enter);
    QDropEvent drop(QPointF(target), Qt::CopyAction, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&widget, &drop);
    require(dropped == 1, "WAV drop targets actual grouped track row");
    auto pendingViews = widget.laneViews();
    LooperLaneStackWidget::LaneView pending;
    pending.lane = source("pending", 'e');
    pending.sourceFrames = 48000;
    pending.transfer.availability = TrackWavAvailability::Receiving;
    pendingViews.append(pending);
    const int pendingItem = pendingViews.size() - 1;
    widget.setLanes(pendingViews, pendingItem, 0, -1, 48000, 96000, 120, 1, false);
    recorded = -1;
    int armed = -1;
    widget.onArm = [&](int item) { armed = item; };
    const auto pendingBefore = p.toJson();
    button(widget, "record")->click();
    key(widget, Qt::Key_Delete);
    click(widget, widget.headerActionGeometry(pendingItem, TrackTimelineWidget::HeaderAction::Arm).center());
    require(widget.trackGainSlider(pendingItem) && !widget.trackGainSlider(pendingItem)->isEnabled(),
            "pending WAV volume is visible and disabled");
    require(recorded == -1 && armed == -1 && p.toJson() == pendingBefore,
            "pending WAV presentation cannot arm or edit an unrelated applied lane");
}
void recordingControls()
{
    LooperProject p;
    LooperLane lane;
    lane.id = "empty";
    lane.name = "Empty";
    require(p.appendLane(0, lane), "controls empty lane");
    TrackEditController edit(p);
    TrackTimelineWidget widget;
    require(button(widget, "select")->isChecked() && !button(widget, "split")->isChecked() &&
                !button(widget, "comp")->isChecked() && button(widget, "snap")->isChecked() && p.gridLockEnabled(),
            "a fresh track view defaults to Select and grid snap");
    widget.bindEditor(edit);
    widget.resize(1100, 650);
    widget.setLanes({{lane, {}, 0, {}}}, 0, 0, 0, 48000, 96000, 120, 4, p.gridLockEnabled());
    widget.show();
    QApplication::processEvents();
    require(button(widget,"record")->parentWidget()!=button(widget,"record-settings")->parentWidget() &&
            button(widget,"record")->toolButtonStyle()==Qt::ToolButtonTextBesideIcon && button(widget,"record")->width()>=88,
            "Record action has a clear labelled button in its own toolbar group");
    require(widget.recordMode() == TrackRecordMode::NewTake && button(widget, "new-take")->isChecked(),
            "new take is persistent default");
    const auto& controls = widget.recordingControls();
    require(controls.countIn->isVisible() && controls.recordingClick->isVisible() && controls.untilStopped->isVisible(),
            "recording options are visible toolbar toggles without opening a menu");
    require(controls.countIn->isChecked() && controls.countInClick->isChecked() &&
                controls.recordingClick->isChecked() && controls.untilStopped->isChecked() &&
                controls.countInBars->value() == 1 && controls.countInBars->isEnabled() &&
                !controls.durationBars->isEnabled() && button(widget, "snap")->isChecked(),
            "track toolbar defaults to one-bar count-in, metronome during count-in and recording, manual stop and grid snap");
    // Exercise inherited editor padding, as in the application theme. The
    // compact toolbar fields must retain enough actual text area inside it.
    widget.setStyleSheet(QStringLiteral(
        "QAbstractSpinBox[jam2MutedEditor=\"true\"]{padding:2px 28px 2px 6px;}"
        "QLineEdit{padding:6px;font-size:14px;}"));
    for (int width : {960, 1100, 1440})
    {
        widget.resize(width, widget.height());
        for (auto* spin : {controls.countInBars, controls.durationBars})
        {
            for (int value : {1, 8, spin->maximum()})
            {
                spin->setValue(value);
                QApplication::processEvents();
                const auto* editor = spin->findChild<QLineEdit*>();
                const auto margins = editor ? editor->textMargins() : QMargins{};
                const int available = editor ? editor->contentsRect().width() - margins.left() - margins.right() : 0;
                require(editor && editor->text() == QString::number(value) + (value == 1 ? " bar" : " bars") &&
                            editor->fontMetrics().horizontalAdvance(editor->text()) + 2 <= available,
                        "bar-length editor displays its entire value and unit, including disabled fields");
            }
        }
    }
    widget.resize(1100, widget.height());
    widget.setStyleSheet(QString());
    controls.countInBars->setValue(3);
    controls.durationBars->setValue(12);
    controls.countIn->click();
    require(!controls.countInBars->isEnabled() && !controls.countInClick->isEnabled(),
            "count-in toggle gates its length and click without changing their values");
    controls.countIn->click();
    controls.untilStopped->click();
    controls.recordingClick->click();
    require(controls.countInBars->isEnabled() && controls.countInBars->value() == 3 &&
                controls.durationBars->isEnabled() && controls.durationBars->value() == 12 && !controls.recordingClick->isChecked(),
            "toolbar restores the selected count-in and fixed length and can disable the default recording metronome");
    widget.setRecordingSettingsLocked(true);
    require(!controls.countIn->isEnabled() && !controls.durationBars->isEnabled() &&
                !button(widget, "record-settings")->isEnabled(), "pending ready state locks recording setup");
    widget.setRecordingSettingsLocked(false);
    require(controls.durationBars->isEnabled(), "cancelling ready state restores configured recording options");
    int dialogs = 0, exports = 0, syncs = 0;
    widget.onRecordingSettings = [&] { ++dialogs; };
    widget.onExport = [&] { ++exports; };
    widget.onForceSync = [&] { ++syncs; };
    button(widget, "record-settings")->click();
    button(widget, "export")->click();
    button(widget, "share-now")->click();
    require(dialogs == 1 && exports == 1 && syncs == 0 && !button(widget, "share-now")->isEnabled(),
            "inputs and export route directly while Force Sync requires a connected jam");
    widget.setSharingStatus(true, "Automatic sharing enabled");
    button(widget, "share-now")->click();
    require(syncs == 1, "explicit Force Sync remains available with automatic sharing enabled");
    widget.setInteractionsProtected(true);
    require(!controls.recordingClick->isEnabled() && !controls.countInBars->isEnabled() &&
                !button(widget, "export")->isEnabled() && !button(widget, "share-now")->isEnabled(),
            "recording protection locks options and sharing actions");
    widget.setRecordingStatus(true, "RECORDING");
    require(button(widget, "record")->toolTip().contains("Space") &&
                button(widget, "record")->toolTip().contains("+R"),
        "the active recording action describes both Stop shortcuts");
    require(controls.recordingClick->isEnabled() && !controls.countIn->isEnabled(),
            "the recording click remains usable while local recording protects setup controls");
    const bool clickBefore = controls.recordingClick->isChecked();
    controls.recordingClick->click();
    widget.setInteractionsProtected(true);
    widget.setRecordingStatus(true, "RECORDING");
    require(controls.recordingClick->isEnabled() && controls.recordingClick->isChecked() != clickBefore,
            "the actual recording click toggle changes and stays enabled across recording snapshots");
    controls.recordingClick->click();
    widget.setRecordingStatus(false, "READY");
    require(!controls.recordingClick->isEnabled(),
            "remote recording protection still locks a listener's idle recording setup");
    widget.setInteractionsProtected(false);
    require(controls.durationBars->isEnabled() && controls.durationBars->value() == 12 &&
                button(widget, "share-now")->isEnabled(), "unlock restores recording and sharing states");
    controls.untilStopped->click();
    int changes = 0;
    TrackRecordMode mode = TrackRecordMode::NewTake;
    widget.onRecordModeChanged = [&](auto m)
    {
        ++changes;
        mode = m;
    };
    button(widget, "replace-take")->click();
    require(changes == 1 && mode == TrackRecordMode::ReplaceTake && !button(widget, "new-take")->isChecked(),
            "replace is available on empty track and excludes new take");
    button(widget, "overdub")->click();
    require(changes == 2 && widget.recordMode() == TrackRecordMode::Overdub &&
                !button(widget, "replace-take")->isChecked(),
            "overdub is exclusive with replace");
    widget.setRecordingInputs({{"My inputs", {}}, {"Input 2", {TrackInputKind::Input, 1}}}, {});
    auto* input = widget.findChild<QComboBox*>();
    require(input && input->currentIndex() == 0, "track defaults to my inputs");
    TrackRecordingInput selected;
    int selectedTrack = -1;
    widget.onInputChanged = [&](int track, auto value)
    {
        selectedTrack = track;
        selected = value;
    };
    input->setCurrentIndex(1);
    require(selectedTrack == 0 && selected.kind == TrackInputKind::Input && selected.slot == 1,
            "native lane dropdown selects typed recording source");
    auto* identity = input;
    widget.setLanes({{lane, {}, 0, {}}}, 0, 0, 0, 48000, 96000, 120, 4, false);
    require(widget.findChild<QComboBox*>() == identity && input->currentIndex() == 1,
            "input selection survives routine lane refresh");
    int records = 0;
    widget.onRecord = [&] { ++records; };
    widget.setLanes({{lane, {}, 0, {}}}, 0, 0, -1, 48000, 96000, 120, 4, false);
    widget.setRecordingStatus(false, "NEW TAKE");
    widget.setInteractionsProtected(false);
    require(!button(widget, "record")->isEnabled(), "selected track alone never enables Record");
    button(widget, "record")->click();
    require(records == 0, "disabled Record cannot implicitly arm the selected track");
    widget.onArm = [&](int item) {
        widget.setLanes({{lane, {}, 0, {}}}, 0, 0, item, 48000, 96000, 120, 4, false);
    };
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Arm).center());
    require(button(widget, "record")->isEnabled(), "real track Arm control enables Record");
    auto receiving = widget.laneViews();
    receiving[0].transfer.availability = TrackWavAvailability::Receiving;
    widget.setLanes(receiving, 0, 0, 0, 48000, 96000, 120, 4, false);
    require(!button(widget, "record")->isEnabled(), "pending armed WAV cannot start recording");
    widget.setLanes({{lane, {}, 0, {}}}, 0, 0, 0, 48000, 96000, 120, 4, false);
    button(widget, "record")->click();
    require(records == 1, "record invokes one recording action");
    widget.setRecordingStatus(true, "OVERDUB / PASS 2");
    widget.setInteractionsProtected(true);
    require(!input->isEnabled() && !button(widget, "replace-take")->isEnabled() &&
                button(widget, "record")->isEnabled(),
            "active capture locks setup but keeps stop-recording usable");
    widget.setLanes({{lane, {}, 0, {}}}, 0, 0, -1, 48000, 96000, 120, 4, false);
    require(button(widget, "record")->isEnabled(), "Stop stays available even if the armed view disappears");
    auto* stopRecording = button(widget, "record");
    mouse(*stopRecording, QEvent::MouseButtonPress, stopRecording->rect().center());
    require(stopRecording->isDown(), "real mouse press holds stop recording button");
    // Engine snapshots refresh this state between a normal mouse press/release.
    widget.setRecordingStatus(true, "OVERDUB / PASS 3");
    widget.setRemoteRecordingStates({}, true);
    widget.setRecordingStatus(true, "OVERDUB / PASS 3");
    widget.setInteractionsProtected(true);
    require(stopRecording->isDown() && records == 1,
            "recording refresh preserves in-progress stop recording click");
    mouse(*stopRecording, QEvent::MouseButtonRelease, stopRecording->rect().center());
    require(records == 2, "stop recording invokes same action while edits protected");
    widget.setRecordingStatus(false, "NEW TAKE");
    widget.setInteractionsProtected(false);
    require(input->isEnabled() && !button(widget, "record")->isEnabled(),
            "finalization restores source controls and requires an armed track for the next Record");
    widget.setLanes({{lane, {}, 0, {}}}, 0, 0, 0, 48000, 96000, 120, 4, false);
    require(button(widget, "record")->isEnabled(), "kept or restored arm enables quick retakes");
    widget.setInteractionsProtected(true);
    require(!button(widget, "record")->isEnabled(), "remote recording protection overrides an armed track");
}
void useTakeWorkflow()
{
    QTemporaryDir dir;
    require(dir.isValid(), "take-switch WAV folder");
    const auto wav = [&](const QString& name, qint16 sample) {
        QByteArray bytes(2044, '\0');
        bytes.replace(0, 4, "RIFF"); bytes.replace(8, 8, "WAVEfmt "); bytes.replace(36, 4, "data");
        const auto put16 = [&](int at, quint16 value) { qToLittleEndian(value, bytes.data() + at); };
        const auto put32 = [&](int at, quint32 value) { qToLittleEndian(value, bytes.data() + at); };
        put32(4, 2036); put32(16, 16); put16(20, 1); put16(22, 1);
        put32(24, 48000); put32(28, 96000); put16(32, 2); put16(34, 16); put32(40, 2000);
        for (int i = 0; i < 1000; ++i) put16(44 + i * 2, static_cast<quint16>(sample));
        const auto path = dir.filePath(name);
        QFile file(path);
        require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write take WAV");
        return path;
    };
    auto root = source("guitar", 'a', 1000);
    root.assetPath = wav("positive.wav", 8000);
    root.takeNumber = 1; root.gainDb = -3; root.solo = true; root.localOnly = true;
    LooperProject project;
    require(project.appendLane(0, root), "create take track");
    auto take1 = root; take1.id = "take-one"; take1.trackId = root.id; take1.itemKind = TrackItemKind::Take;
    require(project.appendLane(0, take1), "retain current take");
    auto take2 = source("take-two-a", 'b', 1000);
    take2.assetPath = wav("negative.wav", -12000);
    take2.trackId = root.id; take2.itemKind = TrackItemKind::Take; take2.takeNumber = 2;
    take2.startFrame = 200; take2.stopFrame = 400; take2.loopStartFrame = 100; take2.loopEndFrame = 300;
    take2.fadeInFrames = take2.fadeOutFrames = 20;
    require(project.appendLane(0, take2), "retain first section of alternative take");
    auto second = take2; second.id = "take-two-b"; second.startFrame = 600; second.stopFrame = 800;
    second.loopStartFrame = 400; second.loopEndFrame = 600;
    require(project.appendLane(0, second), "retain second section of alternative take");
    TrackEditController editor(project);
    require(editor.isTakeActive(0, 1) && !editor.isTakeActive(0, 2), "active take compares the entire performance");
    {
        auto identical = project;
        auto duplicate = take1; duplicate.id = "identical-audio"; duplicate.takeNumber = 4;
        require(identical.appendLane(0, duplicate), "retain identical WAV as a distinct take");
        TrackEditController identicalEdit(identical);
        require(!identicalEdit.isTakeActive(0, 4) && identicalEdit.useTake(0, 4) &&
                    identicalEdit.isTakeActive(0, 4) && !identicalEdit.isTakeActive(0, 1),
                "identical audio still has exactly one active take identity");
    }
    const auto before = project.toJson();
    require(!editor.useTake(-1, 1) && !editor.useTake(0, 0) && !editor.useTake(0, 1) &&
                project.toJson() == before && editor.undoCount() == 0,
            "invalid and already-active take choices do not change the project or history");
    require(editor.useTake(0, 2) && editor.isTakeActive(0, 2) && !editor.isTakeActive(0, 1), "switch complete multi-section take");
    require(project.banks()[0].lanes[0].name == root.name && project.banks()[0].lanes[0].gainDb == -3 &&
                project.banks()[0].lanes[0].solo && project.banks()[0].lanes[0].localOnly &&
                project.banks()[0].lanes[1] == take1 && project.banks()[0].lanes[2] == take2 && project.banks()[0].lanes[3] == second,
            "switch preserves track identity, mix settings, and every retained source section");
    SharedTrackModel model;
    const auto render = PreparedMixRenderer::render(project, dir.path(), 48000, dir.filePath("selected.wav"), model);
    QFile audio(render.path);
    require(render.error.isEmpty() && render.frames == 800 && audio.open(QIODevice::ReadOnly), "render selected complete take");
    const auto sampleAt = [&](int frame) { require(audio.seek(44 + frame * 2), "seek rendered sample");
        const auto pcm = audio.read(2); require(pcm.size() == 2, "read rendered sample"); return qFromLittleEndian<qint16>(pcm.constData()); };
    require(sampleAt(100) == 0 && sampleAt(300) < 0 && sampleAt(500) == 0 && sampleAt(700) < 0,
            "audible PCM uses every selected take section, retains gaps, and removes old performance tails");
    require(editor.undo() && project.toJson() == before && editor.redo() && editor.isTakeActive(0, 2), "take switch undo/redo is exact");
    LooperProject restored; require(restored.loadJson(project.toJson()), "selected take saves and loads");
    TrackEditController restoredEdit(restored); require(restoredEdit.isTakeActive(0, 2), "active take survives project loading");
    // A comp/trim is retained as one whole alternative when switching away.
    require(editor.setFades(0, 0, 5, 5), "edit active take");
    const auto edited = project.toJson();
    require(!editor.isTakeActive(0, 2) && editor.useTake(0, 1), "switch away from edited performance");
    int editedTake = -1;
    for (int i = 0; i < project.banks()[0].lanes.size(); ++i)
        if (project.banks()[0].lanes[i].itemKind == TrackItemKind::Take && project.banks()[0].lanes[i].takeNumber == 3) editedTake = i;
    require(editedTake >= 0 && editor.useTake(0, editedTake) && editor.isTakeActive(0, editedTake), "edited performance remains selectable as a complete retained take");
    require(editor.undo() && editor.undo() && project.toJson() == edited, "undo restores edited comp and removes its temporary archive");
    auto layer = root; layer.id = "layer"; layer.trackId = root.id; layer.itemKind = TrackItemKind::Layer;
    require(project.appendLane(0, layer), "append overdub layer");
    require(editor.useTake(0, 1) && std::any_of(project.banks()[0].lanes.cbegin(), project.banks()[0].lanes.cend(),
        [&](const auto& value) { return value.id == layer.id && value.parentTakeNumber > 0; }),
        "switching takes preserves overdub layers under their original performance");
    project.banks()[0].lanes[3].sampleRateCompatible = false;
    const auto incompatible = project.toJson();
    require(!editor.useTake(0, 2) && !editor.error().isEmpty() && project.toJson() == incompatible,
            "an incompatible later section rejects the complete take atomically");
    project.banks()[0].lanes[3].sampleRateCompatible = true;
    {
        auto full = project;
        TrackEditController fullEdit(full);
        require(fullEdit.setFades(0, 0, 1, 1), "modify current take before capacity rollback");
        while (full.banks()[0].lanes.size() < jam2::application::limits::kMaximumLooperLanesPerBank)
        {
            LooperLane empty; empty.id = QStringLiteral("full-%1").arg(full.banks()[0].lanes.size()); empty.name = empty.id;
            require(full.appendLane(0, empty), "fill native clip capacity");
        }
        const auto atCapacity = full.toJson();
        require(!fullEdit.useTake(0, 2) && !fullEdit.error().isEmpty() && full.toJson() == atCapacity,
                "capacity failure rolls back both archiving and take promotion");
    }
    // Readiness checks cover all sections in a grouped row, not only its first WAV.
    TrackTimelineWidget widget;
    widget.bindEditor(editor); widget.resize(1100, 900);
    const auto refresh = [&] {
        QVector<LooperLaneStackWidget::LaneView> views;
        for (const auto& item : project.banks()[0].lanes) views.append({item, item.assetPath, item.sourceFrames, {}});
        widget.setLanes(views, 0, 0, -1, 48000, 1000, 120, 4, false);
    };
    widget.onEdited = refresh;
    refresh(); widget.show(); QApplication::processEvents();
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    const auto useButton = [&](const QString& id) -> QPushButton* {
        for (auto* button : widget.findChildren<QPushButton*>())
            if (button->isVisible() && jam2::gui::guiControlId(*button) == "looper.take." + id + ".use") return button;
        return nullptr;
    };
    auto* choose = useButton(take2.id); auto* active = useButton(take1.id);
    require(choose && choose->isVisible() && choose->isEnabled() && active && active->isChecked() && active->text() == "Active",
            "expanded take rows expose Use Take and a distinct Active state");
    widget.setInteractionsProtected(true);
    require(!choose->isEnabled(), "recording protection disables take switching");
    widget.setInteractionsProtected(false);
    auto pending = widget.laneViews(); pending[3].transfer.availability = TrackWavAvailability::Receiving;
    widget.setLanes(pending, 0, 0, -1, 48000, 96000, 120, 4, false);
    require(!choose->isEnabled(), "a pending later section disables the complete take row");
    refresh();
    project.banks()[0].lanes[2].assetPath.clear();
    choose->click();
    require(!choose->isChecked() && !editor.error().isEmpty() && editor.isTakeActive(0, 1),
            "failed take promotion restores the row's actual inactive state");
    project.banks()[0].lanes[2].assetPath = take2.assetPath;
    refresh();
    mouse(*choose, QEvent::MouseButtonPress, choose->rect().center());
    refresh();
    require(choose->isDown(), "routine waveform refresh preserves a Use Take press");
    mouse(*choose, QEvent::MouseButtonRelease, choose->rect().center());
    require(editor.isTakeActive(0, 2) && choose->isChecked() && choose->text() == "Active" && !choose->isEnabled() && active->isEnabled(),
            "real Use Take click switches the main performance and updates both rows");
    if (!artifactFolder.isEmpty()) widget.grab().save(QDir(artifactFolder).filePath("track-use-take.png"));
    button(widget, "undo")->click();
    require(editor.isTakeActive(0, 1) && active->isChecked() && choose->isEnabled(), "toolbar Undo restores prior audible take and indicator");
    QPushButton* removeTake = nullptr;
    for (auto* control : widget.findChildren<QPushButton*>())
        if (control->isVisible() && jam2::gui::guiControlId(*control) == "looper.take." + take2.id + ".remove") removeTake = control;
    require(removeTake, "real WAV take exposes its row removal action");
    removeTake->click();
    require(QFileInfo::exists(root.assetPath) && QFileInfo::exists(take2.assetPath) && editor.undo(),
            "row removal preserves actual WAV files and source references for Undo");
    refresh();
    choose = useButton(take2.id);
    QPointer<QPushButton> collapsed = choose;
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(collapsed.isNull(), "collapsed take controls are hidden and cleaned up");
    require(editor.removeWav(0, 0, TrackEditController::WavRemovalScope::Track) &&
                QFileInfo::exists(root.assetPath) && QFileInfo::exists(take2.assetPath) && editor.undo(),
            "clearing track audio preserves the real WAV files and Undo source references");
}
void scopedWavRemoval()
{
    using Scope = TrackEditController::WavRemovalScope;
    auto project = ::project();
    project.banks()[0].lanes[0].stopFrame = 24000;
    project.banks()[0].lanes[0].loopStartFrame = 0;
    project.banks()[0].lanes[0].loopEndFrame = 24000;
    project.banks()[0].lanes[0].takeNumber = 1;
    project.banks()[0].lanes[0].gainDb = -6;
    project.banks()[0].lanes[0].muted = true;
    auto clip = source("comp-part", 'c', 24000); clip.itemKind = TrackItemKind::Clip;
    clip.trackId = "guitar"; clip.startFrame = 24000; clip.stopFrame = 48000; clip.takeNumber = 2;
    require(project.appendLane(0, clip), "append comp segment");
    auto first = source("take-a", 'a', 48000); first.itemKind = TrackItemKind::Take;
    first.assetPath = project.banks()[0].lanes[0].assetPath;
    first.trackId = "guitar"; first.takeNumber = 1; first.loopStartFrame = 0;
    first.stopFrame = first.loopEndFrame = 24000;
    require(project.appendLane(0, first), "append take first part");
    auto second = first; second.id = "take-b"; second.startFrame = second.loopStartFrame = 24000;
    second.stopFrame = second.loopEndFrame = 48000;
    require(project.appendLane(0, second), "append take second part");
    auto alternative = first; alternative.id = "alternative"; alternative.takeNumber = 2;
    require(project.appendLane(0, alternative), "append different take");
    auto layer = source("layer", 'd', 48000); layer.itemKind = TrackItemKind::Layer;
    layer.trackId = "guitar"; layer.takeNumber = 1; layer.parentTakeNumber = 2;
    require(project.appendLane(0, layer), "append layer with matching take number");
    const auto original = project.toJson();
    TrackEditController editor(project);
    const auto index = [&](const QString& id) { for (int i = 0; i < project.banks()[0].lanes.size(); ++i)
        if (project.banks()[0].lanes[i].id == id) return i; return -1; };
    require(!editor.removeWav(-1, 0, Scope::Track) && !editor.removeWav(0, index("layer"), Scope::Take) && project.toJson() == original,
            "invalid removal scopes leave the project unchanged");
    require(editor.removeWav(0, 0, Scope::Item) && project.banks()[0].lanes[0].assetHash.isEmpty() && index("comp-part") >= 0 && index("take-a") >= 0 && index("layer") >= 0,
            "removing the root waveform part does not clear the rest of the track");
    require(editor.undo() && project.toJson() == original, "root part removal undo restores exact source");
    require(editor.removeWav(0, index("take-b"), Scope::Item) && index("take-a") >= 0 && index("take-b") < 0 && index("layer") >= 0,
            "a specific take section removes only that section");
    require(editor.undo() && editor.removeWav(0, index("take-a"), Scope::Take) && index("take-a") < 0 && index("take-b") < 0 && index("alternative") >= 0 && index("layer") >= 0 && project.banks()[0].lanes[0].assetHash.isEmpty(),
            "take removal clears its retained sections and main source while preserving other takes and their layers");
    require(editor.undo() && editor.removeWav(0, 0, Scope::Track) && project.banks()[0].lanes.size() == 2 &&
                project.banks()[0].lanes[0].assetHash.isEmpty() && project.banks()[0].lanes[0].takeNumber == 0 &&
                project.banks()[0].lanes[0].gainDb == -6 && project.banks()[0].lanes[0].muted && project.banks()[0].lanes[1].id == "bass",
            "clearing the track removes every child while keeping lane identity and mix controls");
    require(editor.undo() && project.toJson() == original && editor.redo() && editor.undo(), "whole-track clear undo/redo restores every take and part exactly");
    require(editor.removeClip(0, 0), "empty the primary clip only");
    const auto emptyRoot = project.toJson();
    require(editor.removeWav(0, 0, Scope::Track) && project.banks()[0].lanes.size() == 2 && editor.undo() && project.toJson() == emptyRoot,
            "a track with an empty primary clip can still clear and restore its takes and layers");
    require(editor.editTracks(0, {"guitar", "bass"}, TrackEditController::GroupEdit::RemoveWavs) &&
                project.banks()[0].lanes.size() == 2 && editor.undo() && project.toJson() == emptyRoot,
            "multi-track audio removal uses the same complete-track scope");
    require(project.loadJson(original), "reset WAV removal GUI fixture"); editor.clearHistory();
    TrackTimelineWidget widget;
    widget.bindEditor(editor); widget.resize(1100, 1000);
    const auto refresh = [&] { QVector<LooperLaneStackWidget::LaneView> views;
        for (const auto& lane : project.banks()[0].lanes) views.append({lane, lane.assetPath, lane.sourceFrames, {}});
        widget.setLanes(views, 0, 0, -1, 48000, 96000, 120, 4, false); };
    widget.onEdited = refresh; refresh(); widget.show(); QApplication::processEvents();
    const auto removeMenu = [&](QPoint point, bool cancel = false, bool disabled = false, bool optionsButton = false) {
        bool seen = false;
        QTimer::singleShot(0, [&] {
            if (auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget())) {
                seen = menu->actions()[0]->text() == "Remove WAV" && menu->actions()[0]->isEnabled() != disabled;
                if (cancel || disabled) menu->close();
                else { menu->setActiveAction(menu->actions()[0]); QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier); QApplication::sendEvent(menu, &enter); }
            }
        });
        mouse(widget, QEvent::MouseButtonPress, point, optionsButton ? Qt::LeftButton : Qt::RightButton);
        require(seen, "real WAV popup exposes the correctly gated scoped action");
    };
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    removeMenu(widget.clipGeometry(0).center());
    require(project.banks()[0].lanes[0].assetHash.isEmpty() && index("comp-part") >= 0 && index("take-a") >= 0,
            "root comp waveform context menu removes only that part");
    button(widget, "undo")->click();
    const auto headerPoint = [&] { return QPoint(40, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Arm).top() - 80); };
    removeMenu(headerPoint(), true);
    require(project.toJson() == original, "cancelling track audio removal preserves all takes");
    removeMenu(widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Menu).center(), false, false, true);
    require(project.banks()[0].lanes.size() == 2 && project.banks()[0].lanes[0].assetHash.isEmpty(), "track options button clears all audio and keeps lane");
    button(widget, "undo")->click();
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    removeMenu(QPoint(40, widget.takeGeometry(index("take-a")).center().y()));
    require(index("take-a") < 0 && index("take-b") < 0 && index("alternative") >= 0 && index("layer") >= 0,
            "take header context menu removes only that complete take");
    button(widget, "undo")->click();
    removeMenu(widget.takeGeometry(index("take-b")).center());
    require(index("take-a") >= 0 && index("take-b") < 0, "take waveform context menu targets the clicked section rather than the row's first section");
    button(widget, "undo")->click();
    removeMenu(QPoint(40, widget.takeGeometry(index("layer")).center().y()));
    require(index("layer") < 0 && index("take-a") >= 0 && index("comp-part") >= 0, "layer header removal preserves takes and comp parts");
    button(widget, "undo")->click();
    click(widget, widget.clipGeometry(0).center()); refresh();
    key(widget, Qt::Key_Delete);
    require(project.banks()[0].lanes[0].assetHash.isEmpty() && index("take-a") >= 0 && index("layer") >= 0,
            "Delete preserves specific root-part selection across routine snapshot refresh");
    button(widget, "undo")->click();
    auto pending = widget.laneViews(); pending[index("take-b")].transfer.availability = TrackWavAvailability::Receiving;
    widget.setLanes(pending, 0, 0, -1, 48000, 96000, 120, 4, false);
    removeMenu(headerPoint(), false, true);
    require(project.toJson() == original, "pending child WAV prevents a partial whole-track clear");
    refresh();
    click(widget, headerPoint());
    key(widget, Qt::Key_Delete);
    require(project.banks()[0].lanes.size() == 2, "Delete after track header selection clears all its audio");
    button(widget, "undo")->click();
    click(widget, QPoint(widget.rulerGeometry().right() - 8, widget.clipGeometry(0).center().y()));
    button(widget, "delete")->click();
    require(project.banks()[0].lanes.size() == 2, "toolbar removal from empty track-lane space uses track scope");
    button(widget, "undo")->click();
    widget.setInteractionsProtected(true); key(widget, Qt::Key_Delete);
    require(project.toJson() == original, "recording protection blocks scoped removals");
    widget.setInteractionsProtected(false);
    const auto rowButton = [&](const QString& id, const QString& operation = "remove") -> QPushButton* {
        for (auto* control : widget.findChildren<QPushButton*>())
            if (control->isVisible() && jam2::gui::guiControlId(*control) ==
                (id == "layer" ? "looper.layer." : "looper.take.") + id + "." + operation) return control;
        return nullptr;
    };
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    auto* takeRemove = rowButton("take-a");
    auto* layerRemove = rowButton("layer");
    require(takeRemove && layerRemove && rowButton("take-a", "use") &&
                takeRemove->iconSize().width() >= 24 && !takeRemove->icon().isNull() &&
                !takeRemove->geometry().intersects(rowButton("take-a", "use")->geometry()),
            "expanded take rows retain Use Take beside a readable trash button, and layers expose their own trash button");
    auto pendingMain = widget.laneViews(); pendingMain[0].transfer.availability = TrackWavAvailability::Receiving;
    widget.setLanes(pendingMain, 0, 0, -1, 48000, 96000, 120, 4, false);
    require(!takeRemove->isEnabled(), "a pending main WAV sourced from a take protects the whole take deletion");
    takeRemove->click();
    require(project.toJson() == original, "pending main source prevents a partial take deletion");
    refresh();
    if (!artifactFolder.isEmpty()) widget.grab().save(QDir(artifactFolder).filePath("track-row-remove-buttons.png"));
    widget.setInteractionsProtected(true);
    takeRemove->click(); layerRemove->click();
    require(!takeRemove->isEnabled() && !layerRemove->isEnabled() && project.toJson() == original,
            "real row delete buttons are disabled and inert during recording");
    widget.setInteractionsProtected(false);
    pending = widget.laneViews(); pending[index("take-b")].transfer.availability = TrackWavAvailability::Receiving;
    widget.setLanes(pending, 0, 0, -1, 48000, 96000, 120, 4, false);
    require(!takeRemove->isEnabled() && layerRemove->isEnabled(),
            "a pending later section blocks the whole take's trash button without blocking an unrelated layer");
    pending = widget.laneViews();
    pending[index("take-b")].transfer.availability = TrackWavAvailability::Ready;
    pending[index("layer")].transfer.availability = TrackWavAvailability::Receiving;
    widget.setLanes(pending, 0, 0, -1, 48000, 96000, 120, 4, false);
    require(takeRemove->isEnabled() && !layerRemove->isEnabled(),
            "a pending layer blocks only its own trash button, even when its number matches a take");
    refresh();
    mouse(*takeRemove, QEvent::MouseButtonPress, takeRemove->rect().center());
    refresh();
    require(takeRemove->isDown(), "routine refresh preserves a row-delete button press");
    QPointer<QPushButton> deletedTake = takeRemove;
    mouse(*takeRemove, QEvent::MouseButtonRelease, takeRemove->rect().center());
    require(index("take-a") < 0 && index("take-b") < 0 && index("alternative") >= 0 &&
                index("layer") >= 0 && index("comp-part") >= 0 && project.banks()[0].lanes[0].assetHash.isEmpty(),
            "real take trash removes its grouped source and main waveform while preserving other takes, layers and comp sources");
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(deletedTake.isNull(), "deleted take row cleans up its real button");
    button(widget, "undo")->click();
    require(project.toJson() == original && rowButton("take-a") && rowButton("take-a", "use"),
            "Undo restores every take section and both row actions");
    layerRemove = rowButton("layer");
    layerRemove->click();
    require(index("layer") < 0 && index("take-a") >= 0 && index("alternative") >= 0 && index("comp-part") >= 0,
            "layer trash removes just that audible layer");
    button(widget, "undo")->click();
    require(project.toJson() == original, "layer deletion Undo is exact");
    layerRemove = rowButton("layer");
    mouse(*layerRemove, QEvent::MouseButtonPress, layerRemove->rect().center());
    widget.setInteractionsProtected(true);
    mouse(*layerRemove, QEvent::MouseButtonRelease, layerRemove->rect().center());
    require(project.toJson() == original, "recording protection arriving during a trash press cancels removal");
    widget.setInteractionsProtected(false);
    QPointer<QPushButton> collapsedRemove = rowButton("take-a");
    QPointer<QPushButton> collapsedLayer = rowButton("layer");
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(collapsedRemove.isNull() && collapsedLayer.isNull(), "collapsing the list cleans up all row trash buttons without orphan widgets");
}

void barOnlyRuler()
{
    constexpr qint64 beatFrames = 24000;
    constexpr qint64 eightBars = 32 * beatFrames;
    LooperLane lane; lane.id = "ruler-recording"; lane.name = "Recording";
    TrackTimelineWidget widget;
    widget.resize(1800, 600);
    widget.setLanes({{lane, {}, 0, {}}}, 0, 0, 0, 48000, eightBars, 120, 1, true);
    widget.setPlaybackMarkers(-1, -1, -1);
    widget.show(); QApplication::processEvents();
    qint64 sought = -1;
    widget.onSeek = [&](qint64 frame) { sought = frame; };
    const auto ruler = widget.rulerGeometry();
    click(widget, QPoint(ruler.left() + qRound(42000.0 / eightBars * ruler.width()), ruler.center().y()));
    require(sought == beatFrames, "bar-only ruler retains preceding-beat snapping and real mouse seeking");
    const jam2::metronome::MeterChange changes[]{{1, 180, 7, 8, 1, 21}};
    widget.setMeterMap(std::make_shared<const jam2::metronome::MeterMap>(
        jam2::metronome::PatternSnapshot{}, changes));
    click(widget, QPoint(ruler.left() + qRound(121000.0 / eightBars * ruler.width()), ruler.center().y()));
    require(sought == 112000, "mapped ruler seeks to the preceding eighth note at the new tempo");
    widget.setMeterMap({});
    TrackRecordingPlan plan;
    for (const qint64 frames : {eightBars, eightBars + beatFrames, 48 * beatFrames}) {
        widget.setRecordingPreview(TrackTimelineWidget::capturePreview(lane.id, plan, frames, 700000, true));
        const auto image = widget.grab().toImage();
        const auto labels = widget.rulerGeometry();
        const auto hasText = [&](int x) {
            const QRect sample(x - 10, labels.top() + 17, 21, 16);
            for (int y = sample.top(); y <= sample.bottom(); ++y)
                for (int column = sample.left(); column <= sample.right(); ++column) {
                    const auto color = image.pixelColor(column, y);
                    if (color.red() > 150 && color.green() > 150 && color.blue() > 150) return true;
                }
            return false;
        };
        for (int beat = 0; beat * beatFrames < frames; ++beat) {
            const int x = labels.left() + qRound(beat * beatFrames / static_cast<double>(frames) * labels.width());
            require(hasText(x) == (beat % 4 == 0),
                    "rendered ruler labels only bar boundaries as live recording expands past eight bars");
        }
    }
    if (!artifactFolder.isEmpty()) widget.grab().save(QDir(artifactFolder).filePath("track-bar-only-ruler.png"));
}

void highResolutionWaveformPreview()
{
    LooperProject project;
    auto lane = source("detailed-wave", 'a', 192000);
    require(project.appendLane(0, lane), "detailed waveform fixture");
    TrackEditController editor(project);
    TrackTimelineWidget widget;
    widget.bindEditor(editor); widget.resize(1400, 600);
    LooperLaneStackWidget::LaneView view{lane, lane.assetPath, lane.sourceFrames, {}};
    view.peaks.assign(16384, 0);
    const auto refresh = [&] { widget.setLanes({view}, 0, 0, -1, 48000, 192000, 120, 1, false); };
    refresh(); widget.setPlaybackMarkers(-1, -1, -1);
    widget.show(); QApplication::processEvents();
    const auto ruler = widget.rulerGeometry();
    const auto wave = widget.clipGeometry(0).adjusted(3, 30, -3, -6);
    const int x = wave.center().x();
    const QPoint transientPixel(x, wave.center().y() - wave.height() / 3);
    const auto silent = widget.grab().toImage();
    const auto bin = static_cast<size_t>((x - ruler.left() + .5) / ruler.width() * view.peaks.size());
    view.peaks[bin] = .95f;
    refresh();
    const auto detailed = widget.grab().toImage();
    require(detailed.pixelColor(transientPixel) != silent.pixelColor(transientPixel),
            "zoomed-out rendering preserves an impulse between screen-column sample positions in a 16384-bin preview");
    require(detailed.pixelColor(transientPixel + QPoint(3, 0)) == silent.pixelColor(transientPixel + QPoint(3, 0)),
            "fine waveform detail remains confined to the correct source position");
    bool reported = false;
    for (const auto& control : widget.guiVirtualControls())
        if (control.id == "looper.lane.0.select") reported = control.state.value("waveform_peak_bins").toInt() == 16384;
    require(reported, "waveform detail is observable in the real track control state");
}

void trimWaveformStability()
{
    LooperProject project;
    auto clip = source("trim-wave", 'a', 192000);
    clip.startFrame = 24000; clip.loopStartFrame = 24000; clip.loopEndFrame = 144000;
    clip.stopFrame = 144000;
    require(project.appendLane(0, clip), "trim waveform fixture");
    TrackEditController editor(project);
    TrackTimelineWidget widget;
    widget.bindEditor(editor); widget.resize(1400, 600);
    const auto refresh = [&] {
        const auto& lane = project.banks()[0].lanes[0];
        LooperLaneStackWidget::LaneView view{lane, lane.assetPath, lane.sourceFrames, {}};
        for (int bin = 0; bin < 16384; ++bin) view.peaks.push_back(.08f + (bin * 37 % 97) / 120.0f);
        widget.setLanes({view}, 0, 0, -1, 48000, 384000, 120, 1, false);
    };
    widget.onEdited = refresh; refresh(); widget.setPlaybackMarkers(-1, -1, -1);
    widget.show(); QApplication::processEvents();
    for (const bool left : {true, false}) {
        const auto original = project.toJson();
        const auto beforeRect = widget.clipGeometry(0);
        const auto before = widget.grab().toImage();
        const QPoint grip(left ? beforeRect.left() + 3 : beforeRect.right() - 3, beforeRect.bottom() - 8);
        const auto destination = grip + QPoint(left ? 50 : -50, 0);
        mouse(widget, QEvent::MouseButtonPress, grip);
        mouse(widget, QEvent::MouseMove, destination);
        const auto afterRect = widget.clipGeometry(0);
        require(left ? afterRect.left() > beforeRect.left() : afterRect.right() < beforeRect.right(),
                "actual trim drag moves the selected edge");
        const QRect remaining(QPoint(qMax(beforeRect.left(), afterRect.left()) + 10, beforeRect.top() + 32),
                              QPoint(qMin(beforeRect.right(), afterRect.right()) - 10, beforeRect.bottom() - 14));
        const auto during = widget.grab().toImage();
        require(remaining.width() > 30 && before.copy(remaining) == during.copy(remaining) && project.toJson() == original,
                "both trim previews crop the waveform while every remaining waveform pixel stays fixed before commit");
        mouse(widget, QEvent::MouseButtonRelease, destination);
        require(before.copy(remaining) == widget.grab().toImage().copy(remaining) && project.toJson() != original,
                "committing either trim preserves the retained waveform's source alignment");
        button(widget, "undo")->click();
        require(project.toJson() == original, "trim Undo restores exact clip metadata");
    }
}

void loopRecordingPresentation()
{
    auto project = ::project();
    TrackEditController editor(project);
    TrackTimelineWidget widget;
    widget.bindEditor(editor); widget.resize(1100, 950);
    const auto refresh = [&] {
        QVector<LooperLaneStackWidget::LaneView> views;
        for (const auto& lane : project.banks()[0].lanes) views.append({lane, lane.assetPath, lane.sourceFrames, {}});
        widget.setLanes(views, 0, 0, -1, 48000, 240000, 120, 4, false);
    };
    const auto label = [&] {
        for (const auto& control : widget.guiVirtualControls())
            if (control.id == "looper.lane.0.takes") return control.state.value("text").toString();
        return QString{};
    };
    refresh(); widget.show(); QApplication::processEvents();
    require(!widget.headerActionGeometry(1, TrackTimelineWidget::HeaderAction::Takes).isValid() && label().isEmpty(),
            "empty and single-WAV lanes have no Takes control or hit target");
    QString error;
    require(!widget.invokeGuiVirtualControl("looper.lane.0.takes", "click", {}, error),
            "hidden take expander cannot be invoked through automation");
    auto legacy = source("unnumbered-take", 'd'); legacy.itemKind = TrackItemKind::Take; legacy.trackId = "guitar";
    require(project.appendLane(0, legacy), "append unnumbered alternative from an older project"); refresh();
    require(label() == "Takes 2", "an imported primary WAV and an unnumbered alternative count as two takes");
    require(editor.removeClip(0, project.banks()[0].lanes.size() - 1), "remove legacy alternative fixture"); refresh();
    require(label().isEmpty(), "removing the last alternative hides the expander again");
    editor.clearHistory();
    require(editor.attachRecording(0, 0, source("second", 'b')), "create two takes for header presentation");
    refresh();
    require(label() == "Takes 2", "multiple takes use the full Takes count label");
    widget.onEdited = refresh;
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    require(widget.takeGeometry(archived(project, 'a')).isValid(), "visible Takes control opens the actual alternative rows");
    const auto retained = archived(project, 'a');
    const QString removeId = "looper.take." + project.banks()[0].lanes[retained].id + ".remove";
    QPointer<QPushButton> trash;
    for (auto* control : widget.findChildren<QPushButton*>())
        if (jam2::gui::guiControlId(*control) == removeId) trash = control;
    require(trash && trash->isVisible(), "expanded older take exposes its actual trash button");
    trash->click();
    QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    require(trash.isNull() && label().isEmpty() &&
                !widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).isValid(),
            "deleting down to a single performance collapses its rows and removes the obsolete expander and row widgets");
    for (int item = 0; item < project.banks()[0].lanes.size(); ++item)
        if (project.banks()[0].lanes[item].itemKind == TrackItemKind::Take)
            require(!widget.takeGeometry(item).isValid(), "no take row is stranded open behind a hidden Takes button");
    require(editor.undo(), "undo last alternative deletion"); refresh();
    require(label() == "Takes 2" && !widget.takeGeometry(archived(project, 'a')).isValid(),
            "Undo restores a usable collapsed Takes button");
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    require(widget.takeGeometry(archived(project, 'a')).isValid(), "restored alternatives can be expanded again");
    auto layer = source("live-layer", 'c'); layer.trackId = "guitar"; layer.itemKind = TrackItemKind::Layer;
    require(project.appendLane(0, layer), "append layer to mixed track"); refresh();
    require(label() == "T2 / L1" && widget.takeGeometry(project.banks()[0].lanes.size() - 1).isValid(),
            "mixed take/layer label opens both kinds in the same expanded list");
    if (!artifactFolder.isEmpty()) widget.grab().save(QDir(artifactFolder).filePath("track-takes-and-layers.png"));
    project = ::project(); editor.clearHistory();
    require(project.appendLane(0, layer), "create layers-only track"); refresh();
    require(label() == "Layers 1", "overdub-only contents use Layers rather than Takes");
    auto another = layer; another.id = "second-layer";
    require(project.appendLane(0, another), "append second layer"); refresh();
    require(label() == "Layers 2", "layer counts update from the actual audible layers");
    require(editor.removeWav(0, 0, TrackEditController::WavRemovalScope::Track), "clear header fixture"); refresh();
    require(label().isEmpty() && !widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).isValid(),
            "clearing the track removes the expander and its clickable area");
    require(editor.undo(), "restore layer header fixture"); refresh();
    require(label() == "Layers 2", "Undo restores the correct expander label");
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    if (!artifactFolder.isEmpty()) widget.grab().save(QDir(artifactFolder).filePath("track-layers.png"));

    TrackRecordingPlan plan;
    plan.mode = TrackRecordMode::Overdub;
    plan.loopStart = 96000; plan.loopEnd = 168000; plan.firstFrame = 120000;
    widget.setLoopEnabled(true);
    widget.setPlaybackMarkers(0, 2000, 3500);
    widget.setGridPosition(9000, true, 120, 4, 1);
    widget.setInteractionsProtected(true);
    const auto preview = [&](qint64 frames, int peak = 700000) {
        widget.setRecordingPreview(TrackTimelineWidget::capturePreview("guitar", plan, frames, peak, true));
    };
    preview(12000);
    require(widget.recordingPreview().cursorFrame == 132000 && widget.playheadGeometry().isValid(),
            "recording head uses the offset loop's actual timeline position");
    preview(36000);
    require(widget.recordingPreview().cursorFrame == 156000, "recording head reaches the final beat of a three-beat loop");
    const auto live = widget.liveRecordingGeometry();
    const auto lowerBand = QRect(live.left() + 4, live.top() + 98, live.width() - 8, 12);
    const auto beforeCompleted = widget.grab(lowerBand).toImage();
    preview(48000, 0);
    require(widget.recordingPreview().cursorFrame == 96000 && widget.playheadGeometry().isValid() &&
                widget.liveOverdubPassCount() == 1 && !widget.liveRecordingGeometry().isValid(),
            "exact loop wrap retains the completed overdub and wraps the incoming pass and playback head");
    require(widget.grab(lowerBand).toImage() != beforeCompleted,
            "completed live layer is visibly painted in the lower band even at the empty start of the next pass");
    preview(60000);
    require(widget.liveOverdubPassCount() == 1 && widget.livePeakCount() == 1 && widget.liveRecordingGeometry().isValid(),
            "incoming pass grows independently over the retained earlier waveform");
    preview(108000, 300000); preview(120000, 0);
    require(widget.liveOverdubPassCount() == 2 && widget.recordingPreview().cursorFrame == 96000,
            "successive loop passes accumulate visible layers and wrap the recording head again");
    preview(156000, 500000);
    if (!artifactFolder.isEmpty()) widget.grab().save(QDir(artifactFolder).filePath("track-live-overdub-layers.png"));
    for (int pass = 2; pass < 80; ++pass)
    {
        preview(48000 + pass * 72000LL + 12000);
        preview(48000 + (pass + 1) * 72000LL);
    }
    require(widget.liveOverdubPassCount() == TrackTimelineWidget::liveOverdubPassLimit(),
            "long-running live overdub display has a bounded and exposed pass history");
    widget.setRecordingPreview({});
    require(widget.liveOverdubPassCount() == 0 && widget.livePeakCount() == 0, "stopping capture cleans up all live pass envelopes");
    plan.mode = TrackRecordMode::ReplaceTake;
    preview(12000); preview(48000);
    require(widget.liveOverdubPassCount() == 0, "Replace mode does not retain misleading additive live layers");
    widget.setRecordingPreview({});
    plan.mode = TrackRecordMode::NewTake;
    plan.punchStart = 108000; plan.punchEnd = 156000;
    preview(36000);
    require(widget.recordingPreview().startFrame == 120000 && widget.recordingPreview().frames == 36000,
            "punch waveform is clipped to the capture window while the loop cursor remains independent");
    preview(48000);
    require(widget.recordingPreview().cursorFrame == 96000 && widget.recordingPreview().frames == 0 &&
                widget.playheadGeometry().isValid(),
            "punch pre-roll on a later loop keeps the playback head inside the loop rather than resetting to timeline zero");
    widget.setRecordingPreview({});
    plan.loopEnd = 0; plan.punchStart = plan.punchEnd = -1;
    preview(72000);
    require(widget.recordingPreview().cursorFrame == 192000 && widget.playheadGeometry().isValid(),
            "a non-looping capture does not wrap its playback head at an unrelated selected range");
    widget.setRecordingPreview({}); widget.setInteractionsProtected(false);
}

void groupedOverdubTakes()
{
    QTemporaryDir dir;
    require(dir.isValid(), "layered take WAV directory");
    const auto wav = [&](QString name, int frames, qint16 sample) {
        QByteArray bytes(44 + frames * 2, '\0');
        bytes.replace(0, 4, "RIFF"); bytes.replace(8, 8, "WAVEfmt "); bytes.replace(36, 4, "data");
        const auto put16 = [&](int at, quint16 value) { qToLittleEndian(value, bytes.data() + at); };
        const auto put32 = [&](int at, quint32 value) { qToLittleEndian(value, bytes.data() + at); };
        put32(4, bytes.size() - 8); put32(16, 16); put16(20, 1); put16(22, 1);
        put32(24, 48000); put32(28, 96000); put16(32, 2); put16(34, 16); put32(40, frames * 2);
        for (int i = 0; i < frames; ++i) put16(44 + i * 2, static_cast<quint16>(sample));
        QFile file(dir.filePath(name));
        require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size(), "write layered take PCM");
        return file.fileName();
    };
    LooperProject project;
    LooperLane root; root.id = "grouped"; root.name = "Track 1";
    require(project.appendLane(0, root), "create grouped overdub track");
    TrackEditController editor(project);
    TrackRecordingPlan plan; plan.mode = TrackRecordMode::Overdub; plan.loopEnd = 48000;
    auto layers = source("stack", 'a', 240000); layers.assetPath = wav("stack.wav", 240000, 1000);
    require(editor.attachRecordingPasses(0, 0, layers, plan), "capture five overdub layers");
    for (const auto& lane : project.banks()[0].lanes)
        if (lane.itemKind == TrackItemKind::Layer)
            require(lane.parentTakeNumber == 1 && looperLaneAudible(lane, project.banks()[0].lanes), "each overdub belongs to audible performance one");
    auto newTake = source("separate", 'b', 48000); newTake.assetPath = wav("separate.wav", 48000, 2500);
    plan.mode = TrackRecordMode::NewTake;
    require(editor.attachRecordingPasses(0, 0, newTake, plan) && project.banks()[0].lanes[0].takeNumber == 2,
            "new recording creates take two instead of another independent backing over the old overdub");
    int first = -1, second = -1, layer = -1;
    const auto locate = [&] {
        first = second = layer = -1;
        for (int i = 0; i < project.banks()[0].lanes.size(); ++i) {
            const auto& lane = project.banks()[0].lanes[i];
            if (lane.itemKind == TrackItemKind::Take && lane.takeNumber == 1) first = i;
            if (lane.itemKind == TrackItemKind::Take && lane.takeNumber == 2) second = i;
            if (lane.itemKind == TrackItemKind::Layer && layer < 0) layer = i;
        }
    }; locate();
    require(first >= 0 && second >= 0 && layer >= 0, "both performance rows and the original layers are retained");
    QJsonObject sharedLayer;
    TrackItemMetadata::fromLane(project.banks()[0].lanes[layer]).writeTo(sharedLayer);
    LooperLane shared;
    TrackItemMetadata::fromJson(sharedLayer).applyTo(shared);
    require(shared.parentTakeNumber == 1 && shared.itemKind == TrackItemKind::Layer,
            "shared WAV metadata preserves typed layer ownership");
    const auto saved = project.toJson();
    LooperProject loaded;
    require(loaded.loadJson(saved) && loaded.toJson() == saved &&
                !looperLaneAudible(project.banks()[0].lanes[layer], project.banks()[0].lanes),
            "saved project preserves inactive take/layer ownership");
    auto invalid = saved; auto banks = invalid["banks"].toArray(); auto bank = banks[0].toObject();
    auto items = bank["lanes"].toArray(); auto item = items[layer].toObject(); item["parent_take_number"] = -1;
    items[layer] = item; bank["lanes"] = items; banks[0] = bank; invalid["banks"] = banks;
    require(!loaded.loadJson(invalid), "invalid layer ownership is rejected at the project boundary");
    const auto render = [&](int expected, const QString& name) {
        SharedTrackModel track;
        const auto result = PreparedMixRenderer::render(project, dir.path(), 48000, dir.filePath(name), track, 0, 48000);
        require(result.error.isEmpty() && result.frames > 0, "render the selected whole performance");
        QFile file(result.path); require(file.open(QIODevice::ReadOnly), "read performance PCM"); file.seek(44);
        const auto pcm = file.read(2);
        require(std::abs(qFromLittleEndian<qint16>(pcm.constData()) -
            static_cast<int>(std::lrint(std::tanh(expected / 32768.0 * .72) * 32767))) <= 1,
            "only the chosen performance's PCM is audible");
    };
    render(2500, "take2.wav");
    require(editor.duplicateTimeline(0, 48000), "duplicate only the chosen timeline performance");
    int copied = 0;
    for (const auto& lane : project.banks()[0].lanes)
        if (lane.itemKind == TrackItemKind::Clip && lane.startFrame >= 48000) {
            ++copied; require(lane.assetHash == newTake.assetHash, "timeline duplication never revives inactive layer audio");
        }
    require(copied == 1 && editor.undo(), "timeline duplicate contains only the independent new take");
    require(editor.useTake(0, first) && editor.isTakeActive(0, first), "Use Take selects the complete layer-only performance");
    render(5000, "take1.wav");
    require(editor.undo() && project.toJson() == saved && editor.redo(), "Undo/Redo restores selected performance and owned layers exactly");
    locate();
    require(!editor.moveTake(0, first, -1), "moving a complete take before zero is rejected atomically");
    TrackTimelineWidget widget; widget.bindEditor(editor); widget.resize(1100, 1000);
    const auto refresh = [&] {
        QVector<LooperLaneStackWidget::LaneView> views;
        for (const auto& lane : project.banks()[0].lanes) views.append({lane, lane.assetPath, lane.sourceFrames, {}});
        widget.setLanes(views, 0, 0, -1, 48000, 96000, 120, 4, false);
    };
    widget.onEdited = refresh; refresh(); widget.show(); QApplication::processEvents();
    QString text;
    for (const auto& control : widget.guiVirtualControls()) if (control.id == "looper.lane.0.takes") text = control.state.value("text").toString();
    require(text == "T2 / L5", "header reflects two takes and all five owned layers");
    click(widget, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Takes).center());
    require(widget.takeGeometry(first).top() < widget.takeGeometry(layer).top() && widget.takeGeometry(layer).top() < widget.takeGeometry(second).top(),
            "expanded layout places take one's layers beneath its composite row and before take two");
    const QRect mainWave(widget.rulerGeometry().left() + 2, widget.headerActionGeometry(0, TrackTimelineWidget::HeaderAction::Arm).top() - 70, 500, 100);
    const auto mainBefore = widget.grab(mainWave).toImage();
    const auto beforeDrag = project.toJson();
    const auto start = widget.takeGeometry(first).center();
    mouse(widget, QEvent::MouseButtonPress, start);
    mouse(widget, QEvent::MouseMove, start + QPoint(120, 0));
    require(widget.grab(mainWave).toImage() == mainBefore && project.toJson() == beforeDrag,
            "take drag preview stays in the take rows without painting a highlight over the main track");
    if (!artifactFolder.isEmpty()) widget.grab().save(QDir(artifactFolder).filePath("track-grouped-take-drag.png"));
    mouse(widget, QEvent::MouseButtonRelease, start + QPoint(120, 0));
    require(project.banks()[0].lanes[layer].startFrame > 0 && editor.isTakeActive(0, first),
            "moving an active layered take moves its complete performance and remains active");
    require(editor.undo(), "undo grouped take drag"); refresh(); locate();
    const auto layerStart = widget.takeGeometry(layer).center();
    const auto mainLayerBefore = widget.grab(mainWave).toImage();
    mouse(widget, QEvent::MouseButtonPress, layerStart);
    mouse(widget, QEvent::MouseMove, layerStart + QPoint(160, 0));
    require(widget.grab(mainWave).toImage() == mainLayerBefore, "layer drag highlight stays on its own expanded lane");
    mouse(widget, QEvent::MouseButtonRelease, layerStart + QPoint(160, 0));
    require(TrackEditController::endFrame(project.banks()[0].lanes[layer]) > 48000 &&
                project.sectionPlaybackFrames(0, 1, 48000) >= TrackEditController::endFrame(project.banks()[0].lanes[layer]),
            "moving an active layer beyond its old edge extends the main audible timeline");
    require(editor.undo() && editor.useTake(0, second), "return to independent take two");
    const auto audibleBefore = project.banks()[0].lanes[0];
    require(editor.moveTake(0, first, 24000) && project.banks()[0].lanes[0] == audibleBefore,
            "moving an inactive take edits its own performance without shifting the main take");
    require(editor.undo(), "undo inactive take move");
    const auto beforeRemove = project.toJson();
    require(editor.removeWav(0, first, TrackEditController::WavRemovalScope::Take) &&
        std::none_of(project.banks()[0].lanes.cbegin(), project.banks()[0].lanes.cend(), [](const auto& value) {
            return value.itemKind == TrackItemKind::Layer && value.parentTakeNumber == 1;
        }) && editor.undo() && project.toJson() == beforeRemove,
        "deleting a complete layered take removes all of its layers and Undo restores the whole group");
    if (!artifactFolder.isEmpty()) { refresh(); widget.grab().save(QDir(artifactFolder).filePath("track-grouped-takes.png")); }
}

void pinnedRulerSeeking()
{
    LooperProject project;
    for (int i = 0; i < 20; ++i) require(project.appendLane(0, source(QStringLiteral("Track %1").arg(i + 1))), "append scrolling track");
    TrackEditController editor(project);
    QScrollArea area; area.setWidgetResizable(true); area.resize(1120, 700);
    auto* widget = new TrackTimelineWidget; widget->bindEditor(editor); area.setWidget(widget);
    QVector<LooperLaneStackWidget::LaneView> views;
    for (const auto& lane : project.banks()[0].lanes) views.append({lane, lane.assetPath, lane.sourceFrames, {}});
    widget->setLanes(views, 0, 0, -1, 48000, 96000, 120, 4, false);
    area.show(); QApplication::processEvents();
    int seeks = 0; qint64 sought = -1;
    widget->onSeek = [&](qint64 frame) { ++seeks; sought = frame; };
    const auto rulerY = widget->mapTo(area.viewport(), widget->rulerGeometry().topLeft()).y();
    const auto toolbarY = button(*widget, "record")->mapTo(area.viewport(), QPoint()).y();
    area.verticalScrollBar()->setValue(area.verticalScrollBar()->maximum()); QApplication::processEvents();
    require(widget->mapTo(area.viewport(), widget->rulerGeometry().topLeft()).y() == rulerY &&
                button(*widget, "record")->mapTo(area.viewport(), QPoint()).y() == toolbarY,
            "toolbar, loop bar and bars/beats ruler stay pinned when scrolling to track twenty");
    click(*widget, widget->rulerGeometry().center());
    require(seeks == 1 && sought > 45000 && sought < 50000, "pinned bars/beats line remains a real seek target far down the track list");
    click(*widget, widget->clipGeometry(19).center());
    click(*widget, QPoint(widget->rulerGeometry().right() - 10, widget->clipGeometry(19).center().y()));
    click(*widget, QPoint(50, widget->clipGeometry(19).top() - 6));
    require(seeks == 1 && widget->selectedTrackIds() == QSet<QString>{project.banks()[0].lanes[19].id},
            "waveform, empty lane and header selection leave playback untouched after vertical scrolling");
    if (!artifactFolder.isEmpty()) area.grab().save(QDir(artifactFolder).filePath("track-pinned-ruler.png"));
    area.verticalScrollBar()->setValue(0); QApplication::processEvents();
    require(widget->mapTo(area.viewport(), widget->rulerGeometry().topLeft()).y() == rulerY,
            "returning to the first track keeps the same seeking surface without duplicate header controls");
}

void punchRangeValidation()
{
    LooperProject project;
    LooperLane lane;
    lane.id = "punch-track";
    lane.name = "Punch track";
    require(project.appendLane(0, lane), "create armed punch track");
    TrackEditController editor(project);
    TrackTimelineWidget widget;
    widget.bindEditor(editor);
    widget.resize(1100, 650);
    widget.setLanes({{lane, {}, 0, {}}}, 0, 0, 0, 48000, 96000, 120, 4, false);
    widget.show();
    widget.setPunchEnabled(true);
    QApplication::processEvents();
    require(jam2::gui::guiControlAvailability(*button(widget, "record")) == "modal",
            "Record declares its conditional dialog boundary for real GUI automation");
    int records = 0;
    widget.onRecord = [&] { ++records; };
    const auto before = project.toJson();
    for (bool dismiss : {false, true})
    {
        bool dialogSeen = false;
        QTimer::singleShot(0, [&] {
            if (auto* dialog = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
            {
                dialogSeen = dialog->windowTitle() == "Set a punch-in range" &&
                    dialog->text().contains("loop bar") && dialog->text().contains("Record again") &&
                    jam2::gui::guiControlId(*dialog->button(QMessageBox::Ok)) == "looper.punch-range-dialog.ok";
                if (!artifactFolder.isEmpty()) dialog->grab().save(QDir(artifactFolder).filePath("track-punch-range-dialog.png"));
                if (dismiss) dialog->reject();
                else dialog->button(QMessageBox::Ok)->click();
            }
        });
        button(widget, "record")->click();
        require(dialogSeen && records == 0 && !widget.hasPunchRange() && widget.punchEnabled() &&
                    project.toJson() == before && button(widget, "record")->isEnabled(),
                "Record explains the missing punch range in a real cancellable dialog without starting or changing the track");
    }
    TrackFrameRange applied;
    widget.onLoopRange = [&](auto range) { applied = range; };
    const auto strip = widget.loopGeometry();
    mouse(widget, QEvent::MouseButtonPress, QPoint(strip.left(), strip.center().y()));
    mouse(widget, QEvent::MouseMove, QPoint(strip.center().x(), strip.center().y()));
    mouse(widget, QEvent::MouseButtonRelease, QPoint(strip.center().x(), strip.center().y()));
    require(widget.hasPunchRange() && applied.start == 0 && applied.end > 0,
            "a fresh punch range can be drawn from the beginning of an empty loop bar");
    button(widget, "record")->click();
    require(records == 1, "Record starts once an explicit punch range has been committed");
    widget.setPlaybackMarkers(0, -1, -1);
    require(!widget.hasPunchRange(), "clearing loop markers removes the explicit punch range");
    widget.setPunchEnabled(false);
    button(widget, "record")->click();
    require(records == 2, "ordinary recording remains available without a punch range");
    widget.setPunchEnabled(true);
    widget.setRecordingStatus(true, "NEW TAKE");
    widget.setInteractionsProtected(true);
    button(widget, "record")->click();
    require(records == 3, "missing punch range never prevents stopping an active recording");
}
void punchSchedule()
{
    std::vector<jam2::EngineCommand> commands;
    jam2::EngineSnapshot snapshot;
    snapshot.sample_rate = 48000;
    TrackRecordingWorkflow workflow(
        [&](const auto& c)
        {
        commands.push_back(c);
        return true;
        },
        [&] { return snapshot; });
    PlaybackGrid::Position clock;
    clock.engineAnchored = true;
    clock.sampleRate = 48000;
    clock.secondsPerBeat = .5;
    clock.absoluteBeat = 7;
    clock.rawCurrentFrame = 191500;
    const auto groupStop = jam2::gui::recording_stop_schedule(clock, 4);
    require(groupStop && groupStop->beat == 12 && groupStop->rawFrame == 288000,
            "global recording stop chooses complete bar with network lead");
    clock.absoluteBeat = 12;
    clock.rawCurrentFrame = 288200;
    const auto late = jam2::gui::recording_stop_schedule(clock, 4, 12);
    require(late && late->rawFrame == 288201, "late group stop cannot leave recorder running indefinitely");
    require(!jam2::gui::recording_stop_schedule(clock, 4, 300), "unreasonable group stop rejected");
    clock.engineAnchored = false;
    require(!jam2::gui::recording_stop_schedule(clock, 4), "unanchored group stop rejected");
    require(workflow.setPunchRecording(48000, 96000), "configure punch");
    QString error;
    require(workflow.startInputTakeAtSchedule("take.wav", true, 48000, 10000, 20000, 20000, 0, false, false,
                                              error),
            "punch take schedules");
    bool start = false, stop = false, backing = false;
    for (const auto& c : commands)
    {
        if (c.type == jam2::EngineCommandType::StartTrackTake)
            start = c.frame == 68000;
        if (c.type == jam2::EngineCommandType::StopTrackTake)
            stop = c.frame == 116000;
        if (c.type == jam2::EngineCommandType::PreparedPlay)
            backing = c.frame == 20000;
    }
    require(start && stop && backing, "punch starts/stops at exact range while backing starts for pre-roll");
    require(!workflow.setPunchRecording(0, 0), "active take cannot change punch schedule");
    std::vector<jam2::EngineCommand> loopCommands;
    snapshot.engine_frame = 10000;
    snapshot.prepared_source_frame = 5000;
    snapshot.prepared_source_playing = true;
    TrackRecordingWorkflow looping(
        [&](const auto& c)
        {
        loopCommands.push_back(c);
        return true;
        },
        [&] { return snapshot; });
    TrackRecordingPlan plan;
    plan.mode = TrackRecordMode::Overdub;
    plan.loopEnd = 48000;
    plan.punchStart = 4000;
    plan.punchEnd = 12000;
    require(looping.configureRecording(plan) && looping.setPunchRecording(4000, 12000),
            "configure looped overdub punch");
    require(
        looping.startInputTakeAtSchedule("loop.wav", true, 48000, 10000, 12000, 12000, 0, true, false, error),
        "record joins running playback");
    require(looping.recordingPlan().firstFrame == 7000, "retake maps actual running source position");
    for (const auto& command : loopCommands)
    {
        require(command.type != jam2::EngineCommandType::PreparedSeek &&
                    command.type != jam2::EngineCommandType::PreparedPlay &&
                    command.type != jam2::EngineCommandType::ScheduleTransport &&
                    command.type != jam2::EngineCommandType::StopTrackTake,
                "record joins transport without restart or one-shot punch stop");
        if (command.type == jam2::EngineCommandType::ArmTrackTake)
            require(command.recording_overdub && command.recording_loop_frames == 48000 &&
                        command.recording_gate_start == 45000 && command.recording_gate_end == 53000 &&
                        !(command.value & jam2::audio::kTrackTakeIncludePrepared),
                    "overdub gates map across wrapping punch window and exclude backing from capture");
    }
    const auto commandCount = loopCommands.size();
    require(looping.scheduleRecordingTransport(10000, 12000, 12000, 0, true) &&
                loopCommands.size() == commandCount,
            "coordinator and observers preserve running playback when joining recording group");
    require(looping.stopInputTake(60000) &&
                loopCommands.back().type == jam2::EngineCommandType::StopTrackTake,
            "stopping record leaves playback untouched");
    snapshot.prepared_source_playing = false;
    snapshot.prepared_source_frame = 0;
    snapshot.transport_commit_count = 1;
    snapshot.transport_revision = 1;
    snapshot.transport_action = jam2::EngineTransportAction::TrackPlay;
    snapshot.transport_target_frame = 2000;
    TrackRecordingWorkflow clickOnly([](const auto&) { return true; }, [&] { return snapshot; });
    clickOnly.consumeSnapshot(snapshot, {});
    require(clickOnly.configureRecording(plan) &&
                clickOnly.startInputTakeAtSchedule("click-only.wav", true, 48000, 10000, 12000, 12000, 0,
                                                   false, false, error) &&
                clickOnly.recordingPlan().firstFrame == 10000,
            "recording into empty playback follows transport position even without a prepared WAV");

    QTemporaryDir dir;
    require(dir.isValid(), "take path temp directory");
    const auto original = dir.filePath("custom.wav");
    QFile prior(original);
    require(prior.open(QIODevice::WriteOnly) && prior.write("previous") == 8, "write previous custom take");
    prior.close();
    const auto next = TrackRecordingWorkflow::newTakeOutputPath(original);
    require(next != original && !QFileInfo::exists(next) && QFileInfo::exists(original),
            "record again never overwrites an existing custom output");
    TrackRecordingWorkflow repeat([](const auto&) { return true; }, [] { return jam2::EngineSnapshot{}; });
    repeat.armLane(0, 0, TrackRecordingWorkflow::CaptureMode::Loopback, true, false);
    repeat.rememberLaneConfiguration("A", "guitar");
    repeat.disarmLane();
    require(!repeat.rearmPreviousLane("A", "bass", 0, 1) && repeat.rearmPreviousLane("A", "guitar", 0, 0) &&
                repeat.captureMode() == TrackRecordingWorkflow::CaptureMode::Loopback &&
                repeat.includePreparedInTake(),
            "record again restores explicit capture configuration only for the matching stable track");
    std::vector<jam2::EngineCommand> playbackCommands;
    TrackRecordingWorkflow playback(
        [&](const auto& c)
        {
        playbackCommands.push_back(c);
        return true;
        },
        [&] { return snapshot; });
    PlaybackGrid::Position position;
    position.engineAnchored = true;
    position.running = true;
    position.sampleRate = 48000;
    position.secondsPerBeat = .5;
    position.absoluteBeat = 4;
    position.rawCurrentFrame = 100000;
    position.currentFrame = 100000;
    playback.noteManualPreparedSeek(24000, position.rawCurrentFrame);
    require(playback.restartPrepared(position, true, 0, 4,
                                     TrackRecordingWorkflow::PreparedStartPosition::Cursor) &&
                playbackCommands[0].frame_end == 24000 && playbackCommands.back().transport_source_frame == 24000,
            "local play starts at the chosen cursor");
    snapshot.engine_frame=position.rawCurrentFrame;
    snapshot.prepared_source_frame=0; snapshot.prepared_source_playing=false;
    playback.consumeSnapshot(snapshot,{});
    require(playback.currentAudiblePositionMs(position,10000)==500,"stale load snapshot cannot reset the placed start marker before Play");
    const auto playStart=playbackCommands.front().frame;
    snapshot.transport_revision=1; snapshot.transport_action=jam2::EngineTransportAction::TrackRestart;
    snapshot.transport_target_frame=playStart; snapshot.transport_source_frame=24000; snapshot.transport_pending=true;
    playback.consumeSnapshot(snapshot,{});
    require(playback.currentAudiblePositionMs(position,10000)==500,"marker stays at placed position through scheduled playback wait");
    snapshot.engine_frame=playStart+4800; snapshot.prepared_source_playing=true; snapshot.transport_pending=false; snapshot.transport_commit_count=1;
    snapshot.prepared_source_actual_start_frame=playStart;
    playback.consumeSnapshot(snapshot,{}); position.rawCurrentFrame=snapshot.engine_frame;
    require(playback.currentAudiblePositionMs(position,10000)==600,"playhead advances directly from chosen start without a zero-position flash");
    snapshot.transport_revision=0; snapshot.transport_commit_count=0; snapshot.transport_action=jam2::EngineTransportAction::None; snapshot.prepared_source_playing=false;
    const auto attachPlan = playback.preparedAttachPlan(position, 480000);
    require(attachPlan.alignToTransport && attachPlan.sourceFrame >= 24000,
            "rebuilt backing preserves manually chosen source position");
    require(playback.stopPrepared(position.rawCurrentFrame, position.currentFrame, true),
            "stop sought track");
    playbackCommands.clear();
    require(playback.restartPrepared(position, true, 0, 4,
                                     TrackRecordingWorkflow::PreparedStartPosition::Cursor) &&
                playbackCommands.front().frame_end == 0,
            "stop discards the seek cursor so the next Play starts from the beginning");
}
struct Peer
{
    TrackSeekContext context;
    std::vector<jam2::EngineCommand> commands;
    TrackRecordingWorkflow workflow;
    TrackSeekController seek;
    Peer()
        : workflow(
              [this](const auto& c)
              {
        commands.push_back(c);
        return true;
              },
              [] { return jam2::EngineSnapshot{}; }),
    seek(workflow)
    {
        context.clock.engineAnchored = true;
        context.clock.running = true;
        context.playbackRunning = true;
        context.clock.sampleRate = 48000;
        context.clock.secondsPerBeat = .5;
        context.clock.absoluteBeat = 5;
        context.clock.rawCurrentFrame = 125000;
        context.clock.currentFrame = 125000;
        context.preparedFrames = 48000 * 20;
        context.network = true;
        context.shared = true;
        seek.context = [this] { return context; };
    }
};
void sharedLoopRanges()
{
    std::array<TrackLoopController, 4> peers;
    std::array<TrackLoopController::Context, 4> states;
    std::array<int, 4> applied{};
    struct Delivery { int from; QJsonObject message; };
    QVector<Delivery> queued;
    for (int i = 0; i < 4; ++i) {
        states[i] = {true, true, i == 0, false, 0, {}};
        peers[i].context = [&, i] { return states[i]; };
        peers[i].apply = [&, i](TrackLoopRange range) { states[i].range = range; ++applied[i]; };
        peers[i].send = [&, i](const QJsonObject& m, const QString&) { queued.append({i, m}); return true; };
    }
    const auto flush = [&] {
        while (!queued.isEmpty()) {
            const auto d = queued.takeFirst();
            jam2::application::control_wire::Codec encoder, decoder;
            jam2::application::control_wire::Codec::Encoded encoded;
            jam2::application::control_wire::Codec::Decoded decoded;
            QString error;
            require(encoder.encode(d.message, encoded, error) && decoder.decode(encoded.operation, encoded.payload, decoded, error),
                    "loop updates round-trip through the actual compact wire codec");
            if (d.from == 0) {
                for (int i = 1; i < 4; ++i) require(peers[i].receive(decoded.message), "coordinator loop reaches every peer");
            } else require(peers[0].receive(decoded.message), "peer loop request is accepted by coordinator");
        }
    };
    require(peers[2].request({1500, 4500}), "a joiner can select the shared loop"); flush();
    for (const auto& state : states) require(state.range == TrackLoopRange{1500, 4500}, "all four peers show the same loop markers");
    require(peers[0].request({2000, 5000}), "creator updates loop");
    const auto latest = queued.first().message;
    flush();
    auto old = latest; old["loop_revision"] = "1"; old["start_ms"] = 0;
    require(!peers[1].receive(old) && states[1].range == TrackLoopRange{2000, 5000}, "out-of-order loop updates cannot restore old markers");
    const int before = applied[1];
    require(peers[1].receive(latest) && applied[1] == before, "duplicate loop updates do not reload the engine");
    states[1].range = {}; peers[1].update();
    require(states[1].range == TrackLoopRange{2000, 5000}, "an asynchronous song load cannot erase a newer shared loop");
    states[3].bank = 1; states[3].range = {};
    require(peers[3].receive(latest) && states[3].range == TrackLoopRange{}, "loop state waits for the matching active bank");
    states[3].bank = 0; peers[3].update();
    require(states[3].range == TrackLoopRange{2000, 5000}, "deferred loop is applied after its bank loads");
    require(peers[3].request({}), "joiner clears shared loop"); flush();
    for (const auto& state : states) require(state.range == TrackLoopRange{}, "clearing restores whole-timeline looping on all peers");
    require(peers[0].request({1000, -1}), "a lone loop start retains the implicit timeline end"); flush();
    for (const auto& state : states) require(state.range == TrackLoopRange{1000, -1}, "implicit loop end is preserved on all peers");
    require(peers[1].request({-1, 2000}), "a lone loop end retains the implicit timeline start"); flush();
    for (const auto& state : states) require(state.range == TrackLoopRange{-1, 2000}, "implicit loop start is preserved on all peers");
    peers[3].reset(); states[3].range = {};
    require(peers[0].sendCurrent("late-peer"), "creator supplies current loop markers when a peer joins"); flush();
    require(states[3].range == TrackLoopRange{-1, 2000}, "new peer receives the already-selected loop");
    const auto beforeFailedSend = states[1].range;
    auto send = peers[1].send; peers[1].send = [](const QJsonObject&, const QString&) { return false; };
    require(!peers[1].request({3000, 4000}) && states[1].range == beforeFailedSend,
            "a rejected network send leaves the peer's applied loop unchanged");
    peers[1].send = send;
    states[0].recording = true;
    require(peers[1].request({3000, 4000}), "peer may request just before learning recording is protected");
    const auto denied = queued.takeFirst();
    require(!peers[0].receive(denied.message), "creator rejects loop changes during protected recording"); flush();
    require(states[1].range == beforeFailedSend, "authoritative reply restores the denied optimistic loop edit");
    states[0].recording = false;
    states[2].shared = false;
    require(peers[2].request({1000, 2000}) && queued.isEmpty(), "disabled global sync leaves a loop local");
    states[0].recording = true;
    require(!peers[0].request({0, 2000}) && !peers[1].receive({{"type", "track.loop.request"}}), "recording and authority boundaries protect loop edits");
    require(!peers[1].request({3000, 2000}) && !peers[1].request({0, 300001}), "invalid and oversized ranges are rejected");
    states[1].shared = false;
    require(!peers[1].receive(latest), "disabled sync also ignores incoming loop updates");
}

void fourPeerSeek()
{
    std::array<std::unique_ptr<Peer>, 4> peers;
    for (auto& p : peers)
        p = std::make_unique<Peer>();
    peers[0]->context.creator = true;
    QJsonObject request, commit;
    peers[1]->seek.send = [&](const auto& m)
    {
        request = m;
        return true;
    };
    peers[0]->seek.send = [&](const auto& m)
    {
        commit = m;
        return true;
    };
    require(peers[1]->seek.request(6500) && peers[1]->commands.empty(),
            "follower requests shared seek without local jump");
    QString error;
    require(jam2::application::validateControlMessage(request, error), "seek request validates");
    require(peers[0]->seek.receive(request) && !commit.isEmpty(), "coordinator schedules shared seek");
    using jam2::application::ControlMessageSource;
    require(!jam2::application::evaluateControlMessage(commit, ControlMessageSource::AuthenticatedPeer)
                    .accepted &&
                jam2::application::evaluateControlMessage(commit, ControlMessageSource::Coordinator).accepted,
            "only the coordinator may commit a shared seek");
    namespace wire = jam2::application::control_wire;
    wire::Codec encoder;
    wire::Codec::Encoded encoded;
    require(encoder.encode(commit, encoded, error), "compact seek commit encodes");
    const QByteArray key(32, 'k');
    const auto authenticated = wire::authenticate(encoded.operation, 1, encoded.payload, key);
    require(authenticated.size() < 100, "seek remains a small fixed-field control record");
    for (int i = 3; i >= 1; --i)
    {
        wire::Operation op{};
        quint8 flags = 0;
        QByteArray payload;
        require(wire::verify(authenticated.sliced(4), 1, key, op, flags, payload, error),
                "authenticated seek record");
        wire::Codec decoder;
        wire::Codec::Decoded decoded;
        require(decoder.decode(op, payload, decoded, error), "decode seek");
        require(jam2::application::validateControlMessage(decoded.message, error), "decoded seek validates");
        // Different delivery delays and local render offsets still resolve to
        // the same musical boundary on exactly four production controllers.
        peers[i]->context.clock.rawCurrentFrame += i * 1000;
        peers[i]->context.clock.renderOffsetFrames = i * 80;
        require(peers[i]->seek.receive(decoded.message), "each peer schedules delayed commit");
        require(!peers[i]->seek.receive(decoded.message), "duplicate commit does not reschedule");
    }
    const auto targetBeat = peers[0]->seek.pending().targetBeat;
    for (auto& p : peers)
    {
        require(p->commands.size() == 1 && p->commands[0].type == jam2::EngineCommandType::PreparedSeek,
                "one real engine seek per peer");
        require(p->commands[0].frame_end == 312000, "jam seek keeps the selected beat while committing at a shared bar boundary");
        require(p->seek.pending().targetBeat == targetBeat,
                "same absolute musical boundary on all four peers");
        require(!p->seek.request(2000), "pending work bounded to one seek");
        p->context.clock.rawCurrentFrame = p->seek.pending().targetFrame;
        p->seek.update();
        require(p->seek.pending().id.isEmpty(), "pending state clears at boundary");
    }
    auto tampered = authenticated;
    tampered[tampered.size() - 1] ^= 1;
    wire::Operation op{};
    quint8 flags = 0;
    QByteArray payload;
    require(!wire::verify(tampered.sliced(4), 1, key, op, flags, payload, error), "tampered seek rejected");
    Peer late;
    late.context.clock.absoluteBeat = targetBeat;
    late.context.clock.rawCurrentFrame = targetBeat * 24000;
    require(!late.seek.receive(commit) && late.commands.empty(),
            "late commit does not independently reschedule a peer");
    Peer local;
    local.context.network = false;
    require(local.seek.request(6500) && local.commands.back().frame == local.context.clock.rawCurrentFrame &&
                local.commands.back().frame_end == 312000,
            "local seek is immediate and exact");
    local.context.recording = true;
    require(!local.seek.request(1000), "seek rejected during recording");
    for(auto& peer:peers) {
        peer->context.playbackRunning=false;peer->context.clock.running=false;
        peer->context.preparedFrames=0;peer->context.timelineFrames=960000;peer->commands.clear();
    }
    require(peers[1]->seek.request(17325) && request.value("source_ms").toString()=="17325","stopped jam cursor is placed exactly in empty timeline space");
    require(peers[0]->seek.receive(request) && commit.value("target_abs_beat").toString()=="0","coordinator commits parked marker without a running metronome");
    for(std::size_t i=1;i<4;++i) require(peers[i]->seek.receive(commit),"parked shared marker reaches every peer");
    for(auto& peer:peers) {
        require(peer->commands.empty() && peer->workflow.currentAudiblePositionMs(peer->context.clock,0)==17325,"empty track cursor stays visible without submitting unusable WAV seeks");
        require(!peer->seek.request(21000),"seek beyond visible timeline is rejected");
    }
    Peer empty; empty.context.network=false;empty.context.playbackRunning=false;empty.context.clock.engineAnchored=false;empty.context.preparedFrames=0;empty.context.timelineFrames=480000;
    require(empty.seek.request(9000) && empty.workflow.currentAudiblePositionMs(empty.context.clock,0)==9000,"marker can be placed before local engine or WAV exists");
    empty.context.clock.engineAnchored = true;
    empty.context.playbackRunning = true;
    require(empty.seek.request(1750) && empty.commands.back().type == jam2::EngineCommandType::ScheduleMetronomeSeek &&
                empty.commands.back().frame_end == 84000,
            "seeking a playing empty local timeline changes the click phase without an unusable WAV seek");
    for (auto& peer : peers) {
        peer->seek.reset(); peer->commands.clear();
        peer->context.playbackRunning = peer->context.clock.running = true;
        peer->context.clock.absoluteBeat = 5;
        peer->context.clock.rawCurrentFrame = peer->context.clock.currentFrame = 125000;
    }
    require(peers[1]->seek.request(6750) && peers[0]->seek.receive(request),
            "a shared empty timeline accepts a fractional-beat seek at the coordinator");
    for (std::size_t i = 1; i < 4; ++i) require(peers[i]->seek.receive(commit), "each silent peer schedules the same seek");
    for (const auto& peer : peers) require(peer->commands.size() == 1 &&
                peer->commands.front().type == jam2::EngineCommandType::ScheduleMetronomeSeek &&
                peer->commands.front().frame_end == 324000,
            "exactly four silent peers schedule the selected source beat without loading or seeking a WAV");
    Peer tooClose;
    tooClose.context.creator = true;
    tooClose.context.clock.absoluteBeat = 7;
    tooClose.context.clock.rawCurrentFrame = 191500;
    tooClose.seek.send = [](const auto&) { return true; };
    require(tooClose.seek.request(4000) && tooClose.seek.pending().targetBeat == 12,
            "insufficient network lead uses later complete bar");
}
void emptyTimelinePlayback()
{
    std::vector<jam2::EngineCommand> commands;
    jam2::EngineSnapshot snapshot;
    snapshot.sample_rate = 48000;
    TrackRecordingWorkflow workflow([&](const auto& command) { commands.push_back(command); return true; },
        [&] { return snapshot; });
    PlaybackGrid::Position position;
    position.engineAnchored = true;
    position.sampleRate = 48000;
    position.secondsPerBeat = .5;
    position.rawCurrentFrame = 48000;
    position.currentFrame = 48000;
    require(workflow.restartGlobalTransport(position, true, 0, 4), "empty global playback can start at zero");
    snapshot.transport_action = jam2::EngineTransportAction::TrackRestart;
    snapshot.transport_revision = 1;
    snapshot.transport_target_frame = commands.back().transport_target_frame;
    snapshot.transport_pending = true;
    snapshot.engine_frame = position.rawCurrentFrame;
    workflow.consumeSnapshot(snapshot, {});
    require(workflow.currentAudiblePositionMs(position, 10000) == 0, "empty playhead waits for committed start");
    snapshot.transport_pending = false;
    snapshot.transport_commit_count = 1;
    snapshot.engine_frame = snapshot.transport_target_frame + 12000;
    workflow.consumeSnapshot(snapshot, {});
    position.rawCurrentFrame = snapshot.engine_frame;
    position.currentFrame = snapshot.engine_frame;
    require(workflow.currentAudiblePositionMs(position, 10000) == 250 && !workflow.preparedPlaying(),
            "zero-position playhead advances on global transport with no prepared audio");
    position.rawCurrentFrame = snapshot.transport_target_frame + 11 * 48000;
    position.currentFrame = position.rawCurrentFrame;
    require(workflow.currentAudiblePositionMs(position, 10000) == 1000 &&
                workflow.currentAudiblePositionMs(position, 10000, 2000, 6000) == 3000,
            "silent playback wraps at section end or explicit loop range");
    workflow.noteManualPreparedSeek(8 * 48000, position.rawCurrentFrame);
    require(workflow.currentAudiblePositionMs(position, 10000, 2000, 6000) == 8000,
            "seeking beyond loop OUT keeps the playhead at the selected position");
    position.rawCurrentFrame += 72000;
    require(workflow.currentAudiblePositionMs(position, 10000, 2000, 6000) == 9500,
            "playhead continues after the loop without folding into it");
    position.rawCurrentFrame += 72000;
    require(workflow.currentAudiblePositionMs(position, 10000, 2000, 6000) == 1000,
            "after the timeline tail the playhead returns to the beginning");
    position.rawCurrentFrame += 6 * 48000;
    require(workflow.currentAudiblePositionMs(position, 10000, 2000, 6000) == 3000,
            "playhead starts looping once it plays into the passage again");
    snapshot.transport_action = jam2::EngineTransportAction::TrackStop;
    snapshot.transport_revision = 2;
    snapshot.transport_commit_count = 2;
    workflow.consumeSnapshot(snapshot, {});
    require(workflow.currentAudiblePositionMs(position, 10000) == 0, "stopping empty playback resets the playhead");
}
void emptyLoopTimelineExtent()
{
    TrackTimelineWidget widget;
    widget.setLanes({}, -1, 0, -1, 48000, 576000, 80, 1, false);
    widget.setLoopEnabled(true);
    widget.setPlaybackMarkers(12000, 12000, 24000);
    require(widget.timelineFrames() == 1152000 && widget.selectedLoopRange() &&
                widget.selectedLoopRange()->start == 576000 && widget.selectedLoopRange()->end == 1152000,
        "an empty selected loop stays visible and supplies exact recording bounds beyond the section end");
    widget.setPlaybackMarkers(0, -1, -1);
    require(widget.timelineFrames() == 576000 && !widget.selectedLoopRange(),
        "clearing the empty loop restores the section's natural ruler length");
}
void renderedFades()
{
    QTemporaryDir dir;
    require(dir.isValid(), "render temp directory");
    const auto path = dir.filePath("source.wav");
    QByteArray data;
    const auto put16 = [&](quint16 value)
    {
        data.append(char(value));
        data.append(char(value >> 8));
    };
    const auto put32 = [&](quint32 value)
    {
        put16(static_cast<quint16>(value));
        put16(static_cast<quint16>(value >> 16));
    };
    data.append("RIFF", 4);
    put32(36 + 2000);
    data.append("WAVEfmt ", 8);
    put32(16);
    put16(1);
    put16(1);
    put32(48000);
    put32(96000);
    put16(2);
    put16(16);
    data.append("data", 4);
    put32(2000);
    for (int i = 0; i < 1000; ++i)
        put16(8000);
    QFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(data) == data.size(), "write render fixture");
    file.close();
    auto lane = source("guitar", 'a', 1000);
    lane.assetPath = path;
    lane.fadeInFrames = 100;
    lane.fadeOutFrames = 100;
    LooperProject p;
    require(p.appendLane(0, lane), "append fade source");
    auto take = lane;
    take.id = "retained";
    take.itemKind = TrackItemKind::Take;
    take.trackId = lane.id;
    take.startFrame = 5000;
    require(p.appendLane(0, take), "append retained take");
    SharedTrackModel model;
    const auto output = PreparedMixRenderer::render(p, dir.path(), 48000, dir.filePath("mix.wav"), model);
    require(output.error.isEmpty() && output.frames == 1000,
            "retained take is excluded from audio and mix duration");
    QFile rendered(output.path);
    require(rendered.open(QIODevice::ReadOnly) && rendered.seek(44), "read rendered fade");
    const auto samples = rendered.readAll();
    const auto sample = [&](int i) { return qFromLittleEndian<qint16>(samples.constData() + i * 2); };
    require(sample(0) == 0 && sample(999) == 0 && sample(50) > 0 && sample(50) < sample(200),
            "rendered fade envelope affects actual PCM samples");
    auto layer = lane;
    layer.id = "layer";
    layer.trackId = "guitar";
    layer.itemKind = TrackItemKind::Layer;
    layer.fadeInFrames = layer.fadeOutFrames = 0;
    require(p.appendLane(0, layer), "append audible overdub layer");
    const auto layered = PreparedMixRenderer::render(p, dir.path(), 48000, dir.filePath("layers.wav"), model);
    QFile mixed(layered.path);
    require(layered.error.isEmpty() && mixed.open(QIODevice::ReadOnly) && mixed.seek(44 + 400),
            "render real overdub layer");
    const auto pcm = mixed.read(2);
    require(std::abs(qFromLittleEndian<qint16>(pcm.constData()) -
                     static_cast<int>(std::lrint(std::tanh(16000.0 / 32768 * .72) * 32767))) <= 1,
            "saved overdub PCM sums audible layers and excludes alternative takes");
    const auto duration = p.sectionPlaybackFrames(0, 4, 48000);
    require(duration == 144000, "retained take does not extend section duration");
}
} // namespace
int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    if (argc > 1 && !QString::fromLocal8Bit(argv[1]).startsWith("--"))
        artifactFolder = QString::fromLocal8Bit(argv[1]);
    try
    {
        if (argc > 1 && QString::fromLocal8Bit(argv[1]) == "--four-peer-seek")
        {
            fourPeerSeek();
            std::cout << "Exactly-four-peer queued seek checks passed\n";
            return 0;
        }
        if (argc > 1 && QString::fromLocal8Bit(argv[1]) == "--shortcut-labels")
        {
            shortcutLabels();
            std::cout << "Track shortcut label checks passed\n";
            return 0;
        }
        if (argc > 1 && QString::fromLocal8Bit(argv[1]) == "--trackpad-scroll")
        {
            trackpadScrolling();
            std::cout << "Trackpad scrolling checks passed\n";
            return 0;
        }
        if (argc > 1 && QString::fromLocal8Bit(argv[1]) == "--recording-controls")
        {
            recordingControls();
            std::cout << "Track recording control checks passed\n";
            return 0;
        }
        shortcutLabels();
        trackpadScrolling();
        modelEdits();
        recordingAndComp();
        recordingModes();
        takeRemovalClearsComp();
        continuousRecording();
        sharedLoopRanges();
        barOnlyRuler();
        trimWaveformStability();
        highResolutionWaveformPreview();
        trackInteractionUpdates();
        widgetPresentation();
        widgetActions();
        recordingControls();
        useTakeWorkflow();
        scopedWavRemoval();
        loopRecordingPresentation();
        groupedOverdubTakes();
        pinnedRulerSeeking();
        punchRangeValidation();
        punchSchedule();
        emptyTimelinePlayback();
        emptyLoopTimelineExtent();
        renderedFades();
        std::cout << "Track revamp native checks passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
