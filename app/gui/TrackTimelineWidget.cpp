#include "TrackTimelineWidget.hpp"
#include <QSpinBox>
#include "GuiPresentation.hpp"
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QToolTip>
#include <QStyle>
#include <QApplication>
#include <QScrollBar>
#include <QPushButton>
#include <QWheelEvent>
#include <QShowEvent>
#include <QComboBox>
#include <QButtonGroup>
#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
constexpr int header = 332, trackHeight = 184, takeHeight = 72, footerHeight = 52;
QString primaryModifierLabel()
{
#ifdef Q_OS_MACOS
    return QStringLiteral("Command");
#else
    return QStringLiteral("Ctrl");
#endif
}
QString toolbarButtonStyle(int horizontalPadding = 11, int verticalPadding = 7)
{
    return QStringLiteral(
        "QToolButton{background:#121b1d;border:1px solid #354247;border-radius:6px;padding:%1px %2px;}"
        "QToolButton:hover{background:#1c282b;border-color:#66d4cf;}"
        "QToolButton:checked{background:#193031;border:2px solid #66d4cf;}"
        "QToolButton:focus{border-color:#e8a44a;}"
        "QToolButton:disabled{background:#0b1011;border-color:#253033;}").arg(verticalPadding).arg(horizontalPadding);
}
QCursor makeTrimCursor(bool left)
{
    QPixmap pixmap(32, 32);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme::textStrong, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (!left)
    {
        p.translate(31, 0);
        p.scale(-1, 1);
    }
    p.drawLine(8, 5, 8, 27);
    p.drawLine(8, 5, 13, 5);
    p.drawLine(8, 27, 13, 27);
    p.drawLine(11, 16, 27, 16);
    p.drawLine(24, 12, 28, 16);
    p.drawLine(28, 16, 24, 20);
    return QCursor(pixmap, left ? 8 : 23, 16);
}
const QCursor& trimCursor(bool left)
{
    static const QCursor leftCursor = makeTrimCursor(true);
    static const QCursor rightCursor = makeTrimCursor(false);
    return left ? leftCursor : rightCursor;
}
const QCursor& fadeCursor(bool in)
{
    const auto make = [](bool fadeIn)
    {
        QPixmap bitmap(32, 32);
        bitmap.fill(Qt::transparent);
        QPainter p(&bitmap);
        p.setRenderHint(QPainter::Antialiasing);
        if (!fadeIn)
        {
            p.translate(31, 0);
            p.scale(-1, 1);
        }
        p.setPen(QPen(theme::textStrong, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        QPainterPath curve;
        curve.moveTo(5, 27);
        curve.cubicTo(8, 27, 14, 12, 26, 12);
        p.drawPath(curve);
        p.drawLine(7, 5, 27, 5);
        p.drawLine(7, 5, 11, 2);
        p.drawLine(7, 5, 11, 8);
        p.drawLine(27, 5, 23, 2);
        p.drawLine(27, 5, 23, 8);
        p.fillRect(QRect(2, 23, 6, 6), theme::accent);
        return QCursor(bitmap, fadeIn ? 5 : 26, 26);
    };
    static const QCursor fadeIn = make(true), fadeOut = make(false);
    return in ? fadeIn : fadeOut;
}
QIcon editIcon(const QString& action)
{
    QPixmap bitmap(96, 96);
    bitmap.setDevicePixelRatio(2);
    bitmap.fill(Qt::transparent);
    QPainter p(&bitmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(4, 4);
    p.scale(2, 2);
    p.setPen(QPen(theme::text, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (action == "undo" || action == "redo")
    {
        if (action == "redo")
        {
            p.translate(20, 0);
            p.scale(-1, 1);
        }
        p.drawArc(QRectF(3, 5, 15, 13), -20 * 16, 220 * 16);
        p.drawLine(2, 4, 2, 10);
        p.drawLine(2, 10, 8, 10);
    }
    else if (action == "select")
    {
        QPainterPath path;
        path.moveTo(3, 2);
        path.lineTo(16, 10);
        path.lineTo(10, 11);
        path.lineTo(7, 17);
        path.closeSubpath();
        p.drawPath(path);
    }
    else if (action == "split")
    {
        p.drawEllipse(QPointF(5, 15), 3, 3);
        p.drawEllipse(QPointF(15, 15), 3, 3);
        p.drawLine(6, 12, 16, 2);
        p.drawLine(14, 12, 4, 2);
    }
    else if (action == "range")
    {
        p.setPen(QPen(theme::text, 1.5, Qt::DashLine));
        p.drawRect(QRectF(2, 3, 16, 14));
    }
    else if (action == "comp")
    {
        // A passage selected from a take and promoted into the main clip.
        p.drawRoundedRect(QRectF(2, 2, 16, 4), 1, 1);
        p.drawRoundedRect(QRectF(2, 14, 16, 4), 1, 1);
        p.fillRect(QRectF(9, 14, 7, 4), theme::accent);
        p.drawLine(12, 12, 12, 8);
        p.drawLine(9, 10, 12, 7);
        p.drawLine(15, 10, 12, 7);
    }
    else if (action == "copy")
    {
        p.drawRect(QRectF(3, 3, 11, 12));
        p.drawRect(QRectF(7, 7, 11, 12));
    }
    else if (action == "paste")
    {
        p.drawRect(QRectF(4, 4, 13, 15));
        p.drawRect(QRectF(7, 1, 7, 5));
    }
    else if (action == "duplicate")
    {
        p.drawRect(QRectF(2, 3, 11, 13));
        p.drawLine(12, 13, 20, 13);
        p.drawLine(16, 9, 16, 17);
    }
    else if (action == "timeline")
    {
        p.drawRoundedRect(QRectF(1, 3, 7, 14), 1, 1);
        p.drawRoundedRect(QRectF(12, 3, 7, 14), 1, 1);
        p.drawLine(3, 7, 6, 7);
        p.drawLine(3, 11, 6, 11);
        p.drawLine(14, 7, 17, 7);
        p.drawLine(14, 11, 17, 11);
        p.drawLine(7, 19, 13, 19);
        p.drawLine(11, 17, 13, 19);
        p.drawLine(11, 21, 13, 19);
    }
    else if (action == "delete")
    {
        p.drawLine(3, 5, 17, 5);
        p.drawLine(7, 2, 13, 2);
        p.drawLine(7, 2, 6, 5);
        p.drawLine(13, 2, 14, 5);
        p.drawRoundedRect(QRectF(5, 5, 10, 14), 1, 1);
        p.drawLine(8, 8, 8, 16);
        p.drawLine(12, 8, 12, 16);
    }
    else if (action == "record-stop")
    {
        p.setBrush(theme::record);
        p.drawRoundedRect(QRectF(3, 3, 14, 14), 2, 2);
    }
    else if (action == "new-take")
    {
        p.drawRoundedRect(QRectF(2, 2, 12, 10), 1, 1);
        p.drawRoundedRect(QRectF(5, 6, 12, 10), 1, 1);
        p.setPen(Qt::NoPen);
        p.setBrush(theme::text);
        p.drawRoundedRect(QRectF(11, 11, 10, 10), 2, 2);
        p.setPen(QPen(theme::panelBg, 1.5, Qt::SolidLine, Qt::RoundCap));
        p.drawLine(12, 16, 20, 16);
        p.drawLine(16, 12, 16, 20);
    }
    else if (action == "replace-take")
    {
        p.drawArc(QRectF(2, 2, 16, 16), 25 * 16, 280 * 16);
        p.drawLine(18, 1, 18, 7);
        p.drawLine(18, 7, 12, 7);
        p.drawLine(7, 10, 13, 10);
        p.drawLine(7, 13, 13, 13);
    }
    else if (action == "overdub")
    {
        p.drawLine(1, 10, 3, 10);
        p.drawLine(3, 10, 5, 5);
        p.drawLine(5, 5, 8, 16);
        p.drawLine(8, 16, 11, 3);
        p.drawLine(11, 3, 13, 10);
        p.drawLine(13, 10, 16, 10);
        p.drawLine(12, 17, 20, 17);
        p.drawLine(16, 13, 16, 21);
    }
    else if (action == "recording.count-in")
    {
        p.drawEllipse(QRectF(2, 2, 16, 16));
        p.drawLine(10, 5, 10, 10);
        p.drawLine(10, 10, 14, 12);
        p.drawLine(7, 0, 13, 0);
    }
    else if (action == "recording.count-in-metronome" || action == "recording.keep-metronome")
    {
        QPainterPath body;
        body.moveTo(5, 18);
        body.lineTo(8, 2);
        body.lineTo(12, 2);
        body.lineTo(15, 18);
        body.closeSubpath();
        p.drawPath(body);
        p.drawLine(10, 14, 16, 4);
        p.drawLine(7, 14, 13, 14);
        p.setBrush(action == "recording.keep-metronome" ? theme::record : theme::accent);
        p.drawEllipse(QPointF(2, 4), 2, 2);
    }
    else if (action == "recording.manual-stop")
    {
        QPainterPath infinity;
        infinity.moveTo(10, 10);
        infinity.cubicTo(1, -3, -3, 23, 10, 10);
        infinity.cubicTo(23, -3, 23, 23, 10, 10);
        p.drawPath(infinity);
    }
    else if (action == "export")
    {
        p.drawLine(3, 12, 3, 18);
        p.drawLine(3, 18, 17, 18);
        p.drawLine(17, 18, 17, 12);
        p.drawLine(10, 2, 10, 13);
        p.drawLine(6, 6, 10, 2);
        p.drawLine(10, 2, 14, 6);
    }
    else if (action == "share-now")
    {
        p.drawArc(QRectF(2, 3, 16, 14), 25 * 16, 135 * 16);
        p.drawArc(QRectF(2, 3, 16, 14), 205 * 16, 135 * 16);
        p.drawLine(18, 2, 18, 7);
        p.drawLine(18, 7, 13, 7);
        p.drawLine(2, 18, 2, 13);
        p.drawLine(2, 13, 7, 13);
    }
    else if (action == "record-settings")
    {
        for (int y : {4, 10, 16})
            p.drawLine(2, y, 18, y);
        p.setBrush(theme::accent);
        p.drawRoundedRect(QRectF(5, 1, 3, 6), 1, 1);
        p.drawRoundedRect(QRectF(12, 7, 3, 6), 1, 1);
        p.drawRoundedRect(QRectF(7, 13, 3, 6), 1, 1);
    }
    else if (action == "snap")
    {
        // Conventional magnet: the grid is the snap target, not an extra tool.
        QPainterPath magnet;
        magnet.moveTo(3, 3);
        magnet.lineTo(3, 11);
        magnet.cubicTo(3, 21, 17, 21, 17, 11);
        magnet.lineTo(17, 3);
        magnet.lineTo(12, 3);
        magnet.lineTo(12, 11);
        magnet.cubicTo(12, 14, 8, 14, 8, 11);
        magnet.lineTo(8, 3);
        magnet.closeSubpath();
        p.drawPath(magnet);
        p.drawLine(3, 7, 8, 7);
        p.drawLine(12, 7, 17, 7);
    }
    else if (action == "fit")
    {
        p.drawLine(2, 3, 2, 17);
        p.drawLine(18, 3, 18, 17);
        p.drawLine(3, 10, 17, 10);
        p.drawLine(6, 6, 2, 10);
        p.drawLine(6, 14, 2, 10);
        p.drawLine(14, 6, 18, 10);
        p.drawLine(14, 14, 18, 10);
    }
    else if (action == "zoom-in" || action == "zoom-out")
    {
        p.drawEllipse(QRectF(1, 1, 13, 13));
        p.drawLine(13, 13, 19, 19);
        p.drawLine(QPointF(4, 7.5), QPointF(11, 7.5));
        if (action == "zoom-in")
            p.drawLine(QPointF(7.5, 4), QPointF(7.5, 11));
    }
    else if (action == "follow")
    {
        p.drawLine(17, 2, 17, 18);
        p.drawLine(2, 10, 13, 10);
        p.drawLine(9, 6, 13, 10);
        p.drawLine(9, 14, 13, 10);
    }
    else if (action == "punch")
    {
        p.drawLine(4, 3, 1, 3);
        p.drawLine(1, 3, 1, 17);
        p.drawLine(1, 17, 4, 17);
        p.drawLine(16, 3, 19, 3);
        p.drawLine(19, 3, 19, 17);
        p.drawLine(19, 17, 16, 17);
        p.setBrush(theme::record);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(10, 10), 4, 4);
    }
    else if (action == "record")
    {
        p.setBrush(theme::record);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(10, 10), 8.5, 8.5);
    }
    p.end();
    // Fit the visible strokes, rather than the transparent drawing canvas, into
    // the button's icon area. Narrow glyphs keep their natural aspect ratio.
    const auto pixels = bitmap.toImage();
    QRect ink;
    for (int y = 0; y < pixels.height(); ++y)
        for (int x = 0; x < pixels.width(); ++x)
            if (qAlpha(pixels.pixel(x, y)) > 0) ink |= QRect(x, y, 1, 1);
    if (ink.isEmpty()) return QIcon(bitmap);
    auto glyph = bitmap.copy(ink);
    glyph.setDevicePixelRatio(1);
    glyph = glyph.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    glyph.setDevicePixelRatio(2);
    return QIcon(glyph);
}
} // namespace

TrackTimelineWidget::TrackTimelineWidget(QWidget* parent) : LooperLaneStackWidget(parent)
{
    setObjectName(QStringLiteral("TrackTimeline"));
    setFocusPolicy(Qt::StrongFocus);
    punchRangeHint_ = new QLabel(QStringLiteral("Drag loop bar \u2192 to set punch IN / OUT"), this);
    punchRangeHint_->setObjectName(QStringLiteral("TrackPunchRangeHint"));
    punchRangeHint_->setStyleSheet(
        QStringLiteral("background:transparent;color:#66d4cf;font:12px 'Bahnschrift';"));
    punchRangeHint_->setAttribute(Qt::WA_TransparentForMouseEvents);
    punchRangeHint_->hide();
    toolbar_ = new QScrollArea(this);
    toolbar_->setFrameShape(QFrame::NoFrame);
    toolbar_->setFocusPolicy(Qt::NoFocus);
    toolbar_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    toolbar_->horizontalScrollBar()->setStyleSheet(QStringLiteral(
        "QScrollBar:horizontal{background:#0b1011;height:10px;margin:0;}"
        "QScrollBar::handle:horizontal{background:#526368;min-width:28px;border-radius:5px;}"
        "QScrollBar::handle:horizontal:hover{background:#66d4cf;}"
        "QScrollBar::add-line:horizontal,QScrollBar::sub-line:horizontal{width:0;}"
        "QScrollBar::add-page:horizontal,QScrollBar::sub-page:horizontal{background:transparent;}"));
    toolbar_->setWidget(new QWidget);
    toolbar_->widget()->setAutoFillBackground(false);
    toolbar_->viewport()->setAutoFillBackground(false);
    auto* toolbarRow = new QHBoxLayout(toolbar_->widget());
    QHBoxLayout* groupLayout = nullptr;
    const auto group = [&](const QString& caption, const QString& compactCaption = {})
    {
        auto* container = new QWidget(toolbar_->widget());
        auto* column = new QVBoxLayout(container);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(3);
        groupLayout = new QHBoxLayout;
        groupLayout->setSpacing(4);
        column->addLayout(groupLayout);
        auto* label = new QLabel(caption, container);
        label->setAlignment(Qt::AlignCenter);
        label->setStyleSheet(QStringLiteral("color:#9ca9ab;font:12px 'Bahnschrift';"));
        column->addWidget(label);
        toolbarRow->addWidget(container);
        toolbarGroups_.append({container, groupLayout, label, caption, compactCaption});
    };
    const auto add = [&](const QString& text, const QString& tip, const QString& id, bool check = false)
    {
        auto* button = new QToolButton(toolbarGroups_.back().panel);
        button->setText(text);
        button->setIcon(editIcon(id));
        button->setIconSize({40, 40});
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setToolTip(tip);
        button->setAccessibleName(tip);
        button->setFixedSize(48, 48);
        button->setCheckable(check);
        button->setStyleSheet(toolbarButtonStyle());
        jam2::gui::registerGuiControl(*button, QStringLiteral("looper.edit.") + id,
                                      QStringLiteral("looper.clip-edit"),
                                      jam2::gui::GuiControlAvailability::StateGated);
        groupLayout->addWidget(button);
        if (id != "snap" && id != "new-take" && id != "replace-take" && id != "overdub" &&
            !id.startsWith("recording."))
            connect(button, &QToolButton::clicked, this, [this, id] { action(id); });
        return button;
    };
    group(QStringLiteral("HISTORY"));
    undo_ = add("Undo", QStringLiteral("Undo \u00b7 %1+Z").arg(primaryModifierLabel()), "undo");
    redo_ = add("Redo", QStringLiteral("Redo \u00b7 %1+Shift+Z").arg(primaryModifierLabel()), "redo");
    group(QStringLiteral("EDIT TOOLS"));
    tools_.append(add(
        "Select", QStringLiteral("Select / move \u00b7 V \u00b7 drag edges to trim, upper corners to fade"),
        "select", true));
    tools_.append(
        add("Split", QStringLiteral("Split \u00b7 S \u00b7 click a clip to split it"), "split", true));
    tools_.append(add(
        "Comp",
        QStringLiteral("Comp selection \u00b7 C \u00b7 drag a passage on a take to use it in the main clip"),
        "comp", true));
    group(QStringLiteral("CLIPS"));
    add("Copy", QStringLiteral("Copy selected clip or tracks \u00b7 %1+C").arg(primaryModifierLabel()), "copy");
    add("Paste", QStringLiteral("Paste at playhead on selected track \u00b7 %1+V").arg(primaryModifierLabel()), "paste");
    add("Duplicate", QStringLiteral("Duplicate clip or selected tracks \u00b7 %1+D").arg(primaryModifierLabel()), "duplicate");
    add("Timeline", QStringLiteral("Duplicate the entire timeline after its end \u00b7 %1+Shift+D").arg(primaryModifierLabel()), "timeline");
    add("Remove WAV",
        QStringLiteral("Remove selected audio \u00b7 Delete \u00b7 a track selection clears all its clips, takes and layers; a part selection removes only that part"), "delete");
    group(QStringLiteral("RECORDING SETTINGS"));
    auto* modes = new QButtonGroup(this);
    modes->setExclusive(true);
    recordModes_.append(
        add("New take", QStringLiteral("New take: keep each loop pass as an alternative"), "new-take", true));
    recordModes_.append(add("Replace take",
                            QStringLiteral("Replace take: update the working take on each pass"),
                            "replace-take", true));
    recordModes_.append(
        add("Overdub", QStringLiteral("Overdub: add an audible layer on each loop pass"), "overdub", true));
    for (int i = 0; i < recordModes_.size(); ++i)
    {
        modes->addButton(recordModes_[i], i);
        connect(recordModes_[i], &QToolButton::toggled, this,
                [this, i](bool checked)
                {
            if (!checked)
                return;
            recordMode_ = static_cast<TrackRecordMode>(i);
            if (onRecordModeChanged)
                onRecordModeChanged(recordMode_);
        });
    }
    recordModes_[0]->setChecked(true);
    const auto recordingToggle = [&](const QString& name, const QString& tip, const QString& id, bool checked)
    {
        auto* button = add(name, tip, QStringLiteral("recording.") + id, true);
        button->setChecked(checked);
        jam2::gui::registerGuiControl(*button, QStringLiteral("looper.recording.") + id,
                                      QStringLiteral("looper.recording-settings"),
                                      jam2::gui::GuiControlAvailability::StateGated);
        recordingSettingsButtons_.append(button);
        return button;
    };
    const auto barsControl = [&](const QString& id, const QString& tip, int max, int value)
    {
        auto* spin = new QSpinBox(toolbarGroups_.back().panel);
        spin->setRange(1, max);
        spin->setValue(value);
        const auto updateUnit = [spin](int bars)
        { spin->setSuffix(bars == 1 ? QStringLiteral(" bar") : QStringLiteral(" bars")); };
        updateUnit(value);
        connect(spin, &QSpinBox::valueChanged, spin, updateUnit);
        spin->setFixedSize(80, 36);
        spin->setStyleSheet(QStringLiteral(
            "QSpinBox{background:#121b1d;color:#e9e6dc;border:1px solid #354247;border-radius:5px;"
            "padding:0 20px 0 6px;font:12px 'Bahnschrift';}"
            "QSpinBox QLineEdit{background:transparent;border:0;padding:0;margin:0;font:12px 'Bahnschrift';}"
            "QSpinBox::up-button,QSpinBox::down-button{width:18px;subcontrol-origin:border;}"
            "QSpinBox:focus{border-color:#66d4cf;}"
            "QSpinBox:disabled{background:#0b1011;color:#657174;border-color:#253033;}"));
        spin->setToolTip(tip);
        spin->setAccessibleName(tip);
        applyMutedEditorStyle(spin);
        jam2::gui::registerGuiControl(*spin, QStringLiteral("looper.recording.") + id,
                                      QStringLiteral("looper.recording-settings"),
                                      jam2::gui::GuiControlAvailability::StateGated);
        groupLayout->addWidget(spin);
        return spin;
    };
    recordingControls_.countIn = recordingToggle("Count-in", "Count-in before recording", "count-in", true);
    recordingControls_.countInBars = barsControl("count-in-bars", "Count-in length in bars", 8, 1);
    recordingControls_.countInClick =
        recordingToggle("Count-in click", "Click during the recording count-in; overrides the global playback setting", "count-in-metronome", true);
    recordingControls_.recordingClick =
        recordingToggle("Recording click", "Click during recording; overrides global playback until recording stops", "keep-metronome", true);
    recordingControls_.untilStopped = recordingToggle(
        "Until stopped", "Record until stopped; switch off to use the fixed bar length", "manual-stop", true);
    recordingControls_.durationBars = barsControl("duration", "Fixed recording length in bars", 128, 8);
    auto* settings = add("Recording inputs", QStringLiteral("Open recording inputs and advanced settings"),
                         "record-settings");
    jam2::gui::registerGuiControl(
        *settings, QStringLiteral("looper.edit.record-settings"), QStringLiteral("looper.recording-dialog"),
        jam2::gui::GuiControlAvailability::Modal, QStringLiteral("looper.recording-input"));
    recordingSettingsButtons_ += recordModes_;
    recordingSettingsButtons_.append(settings);
    for (auto* toggle : {recordingControls_.countIn, recordingControls_.untilStopped})
        connect(toggle, &QToolButton::toggled, this, [this] { syncRecordingControls(); });
    syncRecordingControls();
    recordingSummary_ = toolbarGroups_.back().label;
    recordingSummary_->setText(QStringLiteral("SETTINGS \u00b7 NEW TAKE"));
    group(QStringLiteral("RECORDING ACTIONS"), QStringLiteral("RECORD"));
    punchButton_ =
        add("Punch",
            QStringLiteral(
                "Punch recording \u00b7 drag the loop bar above the timeline to set IN / OUT, then record"),
            "punch", true);
    recordButton_ =
        add("Record", QStringLiteral("Record / Stop recording; playback keeps running"), "record");
    jam2::gui::registerGuiControl(
        *recordButton_, QStringLiteral("looper.edit.record"), QStringLiteral("looper.recording-lifecycle"),
        jam2::gui::GuiControlAvailability::Modal, QStringLiteral("looper.recording-lifecycle"));
    recordButton_->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    recordButton_->setFixedWidth(116);
    recordButton_->setStyleSheet(QStringLiteral(
        "QToolButton{background:#38202b;color:#fff1f5;border:2px solid #e64c7e;border-radius:6px;font:bold "
        "13px "
        "'Bahnschrift';padding:2px;}QToolButton:hover{background:#542738;}QToolButton:pressed{background:#"
        "733046;}QToolButton:disabled{color:#81767b;border-color:#4a3841;background:#201b20;}"));
    toolbarRow->addStretch();
    group(QStringLiteral("SHARE / EXPORT"), QStringLiteral("OUTPUT"));
    auto* exportButton = add("Export", QStringLiteral("Export track audio"), "export");
    jam2::gui::registerGuiControl(*exportButton, QStringLiteral("looper.export"),
                                  QStringLiteral("looper.export"), jam2::gui::GuiControlAvailability::Modal,
                                  QStringLiteral("looper.export-dialog"));
    shareButton_ =
        add("Force Sync", QStringLiteral("Force sync tracks and WAVs with the connected jam"), "share-now");
    jam2::gui::registerGuiControl(*shareButton_, QStringLiteral("looper.share-now"),
                                  QStringLiteral("looper.wav-sharing"),
                                  jam2::gui::GuiControlAvailability::StateGated);
    shareButton_->setEnabled(false);
    group(QStringLiteral("TIMELINE"));
    followButton_ = add("Follow", QStringLiteral("Follow playhead during playback \u00b7 F"), "follow", true);
    followButton_->setChecked(true);
    snapButton_ =
        add("Snap", QStringLiteral("Lock edits and seeking to the beat grid \u00b7 Alt: temporarily bypass snap"), "snap",
            true);
    snapButton_->setChecked(snap_);
    connect(snapButton_, &QToolButton::toggled, this,
            [this](bool enabled)
            {
        if (protected_)
        {
            setGridLockEnabled(snap_);
            return;
        }
        snap_ = enabled;
        if (onGridLockChanged)
            onGridLockChanged(enabled);
    });
    fitButton_ = add("Fit", QStringLiteral("Fit the complete timeline in the view"), "fit");
    zoomOutButton_ = add("Zoom out", QStringLiteral("Zoom out on the timeline \u00b7 %1+mouse wheel").arg(primaryModifierLabel()), "zoom-out");
    zoomInButton_ = add("Zoom in", QStringLiteral("Zoom in on the timeline \u00b7 %1+mouse wheel").arg(primaryModifierLabel()), "zoom-in");
    jam2::gui::registerGuiControl(*snapButton_, QStringLiteral("looper.grid-lock"),
                                  QStringLiteral("looper.grid-lock"),
                                  jam2::gui::GuiControlAvailability::StateGated);
    for (const auto& entry : {std::pair{fitButton_, "fit"}, std::pair{zoomOutButton_, "zoom-out"},
                              std::pair{zoomInButton_, "zoom-in"}})
        jam2::gui::registerGuiControl(*entry.first, QStringLiteral("looper.timeline.") + entry.second,
                                      QStringLiteral("looper.timeline-zoom"),
                                      jam2::gui::GuiControlAvailability::Always,
                                      QStringLiteral("looper.timeline-zoom"));
    fitButton_->setEnabled(false);
    zoomOutButton_->setEnabled(false);
    layoutToolbar();
    tools_[0]->setChecked(true);
    recordButton_->setEnabled(false);
}

QVector<jam2::gui::GuiVirtualControl> TrackTimelineWidget::guiVirtualControls() const
{
    auto controls = LooperLaneStackWidget::guiVirtualControls();
    controls.append(jam2::gui::makeGuiVirtualControl(
        QStringLiteral("looper.playback-cursor"), QStringLiteral("looper.seek"),
        jam2::gui::GuiControlAvailability::StateGated, {QStringLiteral("set-value")},
        QStringLiteral("looper.timeline"),
        {{QStringLiteral("enabled"), !protected_},
         {QStringLiteral("value"), playheadMs_},
         {QStringLiteral("timeline_frames"), extent()},
         {QStringLiteral("loop_start_frame"), loop_.valid() ? loop_.start : -1},
         {QStringLiteral("loop_end_frame"), loop_.valid() ? loop_.end : -1}},
        QStringLiteral("timeline-cursor")));
    for (int item = 0; item < laneViews().size(); ++item)
        if (laneViews()[item].lane.itemKind == TrackItemKind::Track && trackContents(item).expandable())
            controls.append(jam2::gui::makeGuiVirtualControl(
                QStringLiteral("looper.lane.%1.takes").arg(item), QStringLiteral("looper.take-list"),
                jam2::gui::GuiControlAvailability::StateGated, {QStringLiteral("click")},
                QStringLiteral("looper.take-list"),
                {{QStringLiteral("enabled"), !protected_ && !laneViews()[item].transfer.pending()},
                 {QStringLiteral("expanded"), expanded_.contains(laneViews()[item].lane.id)},
                 {QStringLiteral("text"), takeListText(item)}}));
    return controls;
}
bool TrackTimelineWidget::invokeGuiVirtualControl(const QString& id, const QString& operation,
                                                  const QVariant& value, QString& error)
{
    if (id == QStringLiteral("looper.playback-cursor"))
    {
        bool ok = false;
        const auto ms = value.toLongLong(&ok);
        if (operation != QStringLiteral("set-value") || !ok || value.toDouble() != ms || ms < 0 ||
            ms > 300000 || ms * rate_ / 1000 > extent() || protected_ || !onSeek)
        {
            error = QStringLiteral("timeline cursor placement is unavailable or outside the timeline");
            return false;
        }
        onSeek(snapSeekFrame(ms * rate_ / 1000));
        return true;
    }
    if (id.startsWith(QStringLiteral("looper.lane.")) && id.endsWith(QStringLiteral(".takes")))
    {
        bool ok = false;
        const int item = id.section('.', 2, 2).toInt(&ok);
        if (operation == QStringLiteral("click") && ok && toggleTakes(item))
            return true;
        error = QStringLiteral("take list is unavailable");
        return false;
    }
    const bool applied = LooperLaneStackWidget::invokeGuiVirtualControl(id, operation, value, error);
    if (applied && id.endsWith(QStringLiteral(".select")))
    {
        bool ok = false;
        const int item = id.section('.', 2, 2).toInt(&ok);
        if (ok)
        {
            const auto kind = laneViews()[item].lane.itemKind;
            selectTrack(item, false, kind == TrackItemKind::Track ? TrackEditController::WavRemovalScope::Track :
                kind == TrackItemKind::Take ? TrackEditController::WavRemovalScope::Take : TrackEditController::WavRemovalScope::Item);
            update();
        }
    }
    return applied;
}

void TrackTimelineWidget::setLanes(QVector<LaneView> lanes, int selected, int bank, int armed, int rate,
                                   qint64 frames, double bpm, int pulses, bool snap)
{
    const QString previousSelection = selected_ >= 0 && selected_ < laneViews().size() ? laneViews()[selected_].lane.id : QString{};
    const int previousHeight = height();
    if (gesture_.kind == Drag::Move && multiSelection_ && selectedTracks_.size() > 1)
    {
        QMap<QString, LooperLane> before, incoming;
        for (const auto& view : laneViews())
            if (selectedTracks_.contains(TrackEditController::ownerId(view.lane)))
                before.insert(view.lane.id, view.lane);
        for (const auto& view : lanes)
            if (selectedTracks_.contains(TrackEditController::ownerId(view.lane)))
            {
                incoming.insert(view.lane.id, view.lane);
                if (view.transfer.pending())
                    gesture_ = {};
            }
        if (before != incoming)
            gesture_ = {};
    }

    if (gesture_.kind != Drag::None && (rate_ != rate || std::abs(bpm_ - bpm) > 0.0001 || pulses_ != pulses))
        gesture_ = {};
    if (bank_ != bank)
    {
        selectedTracks_.clear();
        multiSelection_ = false;
        setRecordingPreview({});
        cancelGainEdits();
        gesture_ = {};
        selection_ = {};
        queuedMs_ = -1;
    }
    if (gesture_.item >= 0)
    {
        int resolved = -1;
        for (int i = 0; i < lanes.size(); ++i)
            if (lanes[i].lane.id == gesture_.original.id)
                resolved = i;
        if (resolved < 0 || lanes[resolved].transfer.pending() ||
            lanes[resolved].lane.assetHash != gesture_.original.assetHash ||
            lanes[resolved].lane.startFrame != gesture_.original.startFrame ||
            lanes[resolved].lane.loopStartFrame != gesture_.original.loopStartFrame ||
            lanes[resolved].lane.loopEndFrame != gesture_.original.loopEndFrame)
            gesture_ = {};
        else
            gesture_.item = resolved;
    }
    LooperLaneStackWidget::setLanes(std::move(lanes), selected, bank, armed, rate, frames, bpm, pulses, snap);
    bank_ = bank;
    selected_ = selected;
    if (selected_ >= 0 && selected_ < laneViews().size() && previousSelection != laneViews()[selected_].lane.id)
    {
        const auto kind = laneViews()[selected_].lane.itemKind;
        selectedRemovalScope_ = kind == TrackItemKind::Track ? TrackEditController::WavRemovalScope::Track :
            kind == TrackItemKind::Take ? TrackEditController::WavRemovalScope::Take : TrackEditController::WavRemovalScope::Item;
    }
    armed_ = armed;
    recordButton_->setEnabled(recordActionAvailable());
    rate_ = qMax(1, rate);
    minimumFrames_ = qMax<qint64>(1, frames);
    bpm_ = qMax(1.0, bpm);
    pulses_ = qMax(1, pulses);
    setGridLockEnabled(snap);
    QSet<QString> available;
    for (const auto& view : laneViews())
        if (view.lane.itemKind == TrackItemKind::Track)
            available.insert(view.lane.id);
    selectedTracks_.intersect(available);
    expanded_.intersect(available);
    if (!multiSelection_)
    {
        selectedTracks_.clear();
        const int root = rootFor(selected_);
        if (root >= 0)
            selectedTracks_.insert(laneViews()[root].lane.id);
    }
    updateSelectionSpan();
    rebuildRows();
    resize(width(), qMax(previousHeight, minimumHeight()));
    undo_->setEnabled(!protected_ && editor_ && !editor_->undoText().isEmpty());
    redo_->setEnabled(!protected_ && editor_ && !editor_->redoText().isEmpty());
    if (!gesture_.targetId.isEmpty())
        gesture_.target = findId(gesture_.targetId);
    if (editor_)
    {
        undo_->setToolTip(QStringLiteral("Undo %1 · %2+Z").arg(editor_->undoText(), primaryModifierLabel()));
        redo_->setToolTip(QStringLiteral("Redo %1 · %2+Shift+Z").arg(editor_->redoText(), primaryModifierLabel()));
    }
    update();
}
TrackTimelineWidget::TrackContents TrackTimelineWidget::trackContents(int root) const
{
    TrackContents result;
    if (root < 0 || root >= laneViews().size()) return result;
    const auto id = laneViews()[root].lane.id;
    QSet<QString> takes;
    bool mainAudio = false, takeRows = false;
    for (const auto& view : laneViews())
    {
        const auto& lane = view.lane;
        if (TrackEditController::ownerId(lane) != id || (lane.assetHash.isEmpty() && lane.itemKind != TrackItemKind::Take)) continue;
        if (lane.itemKind == TrackItemKind::Layer) ++result.layers;
        else
        {
            takeRows |= lane.itemKind == TrackItemKind::Take;
            mainAudio |= lane.itemKind != TrackItemKind::Take;
            if (lane.takeNumber > 0 || lane.itemKind == TrackItemKind::Take)
                takes.insert(lane.takeNumber > 0 ? QString::number(lane.takeNumber) : lane.id);
            else
            {
                // Older/imported primary clips may not have a take number.
                // Count their retained source once, or count the main WAV itself.
                bool retained = false;
                for (const auto& candidate : laneViews())
                    if (candidate.lane.itemKind == TrackItemKind::Take && candidate.lane.trackId == id &&
                        candidate.lane.assetHash == lane.assetHash)
                    {
                        takes.insert(candidate.lane.takeNumber > 0 ? QString::number(candidate.lane.takeNumber)
                                                                  : candidate.lane.id);
                        retained = true;
                    }
                if (!retained) takes.insert(QStringLiteral("source:") + lane.assetHash);
            }
        }
    }
    result.takes = takes.isEmpty() && mainAudio ? 1 : takes.size();
    result.alternatives = takeRows && (result.takes > 1 || !mainAudio);
    return result;
}
QString TrackTimelineWidget::takeListText(int root) const
{
    const auto contents = trackContents(root);
    if (!contents.expandable()) return {};
    if (contents.alternatives && contents.layers)
        return QStringLiteral("T%1 / L%2").arg(contents.takes).arg(contents.layers);
    return contents.layers ? QStringLiteral("Layers %1").arg(contents.layers)
                           : QStringLiteral("Takes %1").arg(contents.takes);
}
void TrackTimelineWidget::rebuildRows()
{
    rows_.clear();
    int y = contentTop();
    for (int i = 0; i < laneViews().size(); ++i)
    {
        const auto& lane = laneViews()[i].lane;
        if (lane.itemKind != TrackItemKind::Track)
            continue;
        if (!trackContents(i).expandable()) expanded_.remove(lane.id);
        rows_.append({i, -1, {0, y, width(), trackHeight}});
        y += trackHeight;
        if (expanded_.contains(lane.id))
        {
            QSet<QString> groups;
            QSet<int> shownLayers;
            QVector<int> takes;
            for (int j = 0; j < laneViews().size(); ++j)
                if (laneViews()[j].lane.itemKind == TrackItemKind::Take && laneViews()[j].lane.trackId == lane.id)
                    takes.append(j);
            std::stable_sort(takes.begin(), takes.end(), [&](int a, int b) {
                return laneViews()[a].lane.takeNumber < laneViews()[b].lane.takeNumber;
            });
            for (int j : takes)
            {
                const auto& child = laneViews()[j].lane;
                const auto group = child.takeNumber <= 0 ? child.id : QString::number(child.takeNumber);
                if (groups.contains(group)) continue;
                groups.insert(group);
                rows_.append({i, j, {0, y, width(), takeHeight}}); y += takeHeight;
                for (int k = 0; k < laneViews().size(); ++k)
                    if (laneViews()[k].lane.itemKind == TrackItemKind::Layer && laneViews()[k].lane.trackId == lane.id &&
                        child.takeNumber > 0 && laneViews()[k].lane.parentTakeNumber == child.takeNumber)
                    {
                        rows_.append({i, k, {0, y, width(), takeHeight}}); y += takeHeight;
                        shownLayers.insert(k);
                    }
            }
            for (int j = 0; j < laneViews().size(); ++j)
                if (laneViews()[j].lane.itemKind == TrackItemKind::Layer && laneViews()[j].lane.trackId == lane.id &&
                    !shownLayers.contains(j))
                { rows_.append({i, j, {0, y, width(), takeHeight}}); y += takeHeight; }
        }
    }
    setMinimumHeight(y + footerHeight);
    syncGainControls();
    syncInputControls();
    syncTakeControls();
    syncHeaderVisibility();
    updateGeometry();
}
bool TrackTimelineWidget::toggleTakes(int item)
{
    if (protected_ || item < 0 || item >= laneViews().size() ||
        laneViews()[item].lane.itemKind != TrackItemKind::Track || laneViews()[item].transfer.pending() ||
        !trackContents(item).expandable())
        return false;
    const auto id = laneViews()[item].lane.id;
    if (expanded_.contains(id))
        expanded_.remove(id);
    else
        expanded_.insert(id);
    rebuildRows();
    update();
    return true;
}
bool TrackTimelineWidget::takeReady(int item) const
{
    if (protected_ || !editor_ || item < 0 || item >= laneViews().size())
        return false;
    const auto& source = laneViews()[item].lane;
    const int root = rootFor(item);
    if (source.itemKind != TrackItemKind::Take || root < 0 || laneViews()[root].transfer.pending())
        return false;
    for (const auto& view : laneViews())
        if (view.lane.trackId == source.trackId &&
            ((view.lane.itemKind == TrackItemKind::Take &&
              (source.takeNumber > 0 ? view.lane.takeNumber == source.takeNumber : view.lane.id == source.id)) ||
             (view.lane.itemKind == TrackItemKind::Layer && source.takeNumber > 0 && view.lane.parentTakeNumber == source.takeNumber)) &&
            (view.transfer.pending() || !view.lane.sampleRateCompatible ||
             (view.lane.itemKind == TrackItemKind::Layer && view.lane.assetHash.isEmpty())))
            return false;
    return true;
}
void TrackTimelineWidget::useTake(int item)
{
    if (takeReady(item))
    {
        selectTrack(item, false, TrackEditController::WavRemovalScope::Take);
        if (onSelected) onSelected(item);
        commit(editor_->useTake(bank_, item));
    }
    syncTakeControls();
}
void TrackTimelineWidget::syncTakeControls()
{
    QSet<QString> visibleTakes, visibleRows;
    for (const auto& row : rows_)
    {
        if (row.take < 0) continue;
        const auto& lane = laneViews()[row.take].lane;
        const bool take = lane.itemKind == TrackItemKind::Take;
        if (!take && lane.itemKind != TrackItemKind::Layer) continue;
        const auto id = lane.id;
        visibleRows.insert(id);
        if (!takeRemoveButtons_.contains(id))
        {
            auto* button = new QPushButton(this);
            button->hide();
            button->setFixedSize(34, 32);
            button->setIcon(editIcon(QStringLiteral("delete")));
            button->setIconSize(QSize(24, 24));
            button->setStyleSheet(QStringLiteral(
                "QPushButton{background:#121b1d;border:1px solid #526368;border-radius:4px;padding:0;}"
                "QPushButton:hover{background:#361e28;border-color:#e64980;}"
                "QPushButton:disabled{background:#11191b;border-color:#253033;}"));
            jam2::gui::registerGuiControl(
                *button, (take ? QStringLiteral("looper.take.") : QStringLiteral("looper.layer.")) + id + ".remove",
                take ? QStringLiteral("looper.take-remove") : QStringLiteral("looper.layer-remove"),
                jam2::gui::GuiControlAvailability::StateGated);
            connect(button, &QPushButton::clicked, this, [this, id] {
                const int item = findId(id);
                if (item < 0) return;
                const auto scope = laneViews()[item].lane.itemKind == TrackItemKind::Take
                    ? TrackEditController::WavRemovalScope::Take : TrackEditController::WavRemovalScope::Item;
                if (!removalAvailable(item, scope)) return;
                selectTrack(item, false, scope);
                if (onSelected) onSelected(item);
                removeWav(findId(id), scope);
            });
            takeRemoveButtons_.insert(id, button);
        }
        auto* remove = takeRemoveButtons_[id];
        remove->setAccessibleName(QStringLiteral("Remove %1 %2").arg(take ? "take" : "layer").arg(lane.takeNumber));
        remove->setToolTip(take ? QStringLiteral("Remove this whole take; Undo available; keep source WAVs")
                                : QStringLiteral("Remove this layer; Undo available; keep source WAV"));
        remove->setEnabled(removalAvailable(row.take, take ? TrackEditController::WavRemovalScope::Take
                                                         : TrackEditController::WavRemovalScope::Item));
        remove->setGeometry(header - 54, row.area.center().y() - 16, 34, 32);
        remove->show();
        if (!take) continue;
        visibleTakes.insert(id);
        if (!takeButtons_.contains(id))
        {
            auto* button = new QPushButton(this);
            button->hide();
            button->setCheckable(true);
            button->setFixedSize(90, 30);
            button->setStyleSheet(QStringLiteral(
                "QPushButton{background:#121b1d;color:#e9e6dc;border:1px solid #526368;border-radius:4px;"
                "padding:2px 6px;font:12px 'Bahnschrift';}"
                "QPushButton:hover{background:#1c282b;border-color:#66d4cf;}"
                "QPushButton:disabled{color:#657174;border-color:#253033;}"
                "QPushButton:checked{background:#193031;color:#66d4cf;border-color:#66d4cf;}"));
            jam2::gui::registerGuiControl(
                *button, QStringLiteral("looper.take.") + id + QStringLiteral(".use"),
                QStringLiteral("looper.take-selection"), jam2::gui::GuiControlAvailability::StateGated);
            connect(button, &QPushButton::clicked, this, [this, id] { useTake(findId(id)); });
            takeButtons_.insert(id, button);
        }
        auto* button = takeButtons_[id];
        const bool active = editor_ && editor_->isTakeActive(bank_, row.take);
        button->setChecked(active);
        button->setText(active ? QStringLiteral("Active") : QStringLiteral("Use Take"));
        button->setToolTip(
            active ? QStringLiteral("This complete take is the main performance")
                   : QStringLiteral(
                         "Use this whole take as the main performance; keep other takes and overdub layers"));
        button->setAccessibleName(
            QStringLiteral("%1 %2").arg(button->text()).arg(laneViews()[row.take].lane.takeNumber));
        button->setEnabled(takeReady(row.take) && !active);
        button->setGeometry(header - 152, row.area.center().y() - 15, 90, 30);
        button->show();
    }
    const auto cleanup = [](auto& buttons, const QSet<QString>& visible) {
        for (auto it = buttons.begin(); it != buttons.end();)
            if (!visible.contains(it.key()))
            {
                it.value()->hide();
                it.value()->deleteLater();
                it = buttons.erase(it);
            }
            else ++it;
    };
    cleanup(takeButtons_, visibleTakes);
    cleanup(takeRemoveButtons_, visibleRows);
    syncHeaderVisibility();
}

int TrackTimelineWidget::headerOffset() const
{
    auto* area = qobject_cast<QScrollArea*>(parentWidget() ? parentWidget()->parentWidget() : nullptr);
    return area ? area->verticalScrollBar()->value() : 0;
}
void TrackTimelineWidget::syncHeaderVisibility()
{
    const int bottom = headerOffset() + contentTop();
    for (const auto& control : gains_) control.container->setVisible(control.container->geometry().top() >= bottom);
    for (auto* control : inputControls_) control->setVisible(control->geometry().top() >= bottom);
    for (auto* control : takeButtons_) control->setVisible(control->geometry().top() >= bottom);
    for (auto* control : takeRemoveButtons_) control->setVisible(control->geometry().top() >= bottom);
    toolbar_->raise();
    punchRangeHint_->raise();
}
void TrackTimelineWidget::fitToolbar(int available)
{
    struct Sizing { int icon = 40, width = 48, height = 48, spacing = 4, gap = 16, margin = 8, record = 116; };
    Sizing sizing;
    struct GroupSize { int buttons, fields, caption, compactCaption; bool record; };
    QVector<GroupSize> groups;
    for (const auto& group : toolbarGroups_) {
        group.label->ensurePolished();
        const auto font = group.label->fontMetrics();
        const bool recordingSettings = group.label == recordingSummary_;
        const int caption = font.horizontalAdvance(recordingSettings ? group.label->text() : group.title) + 2;
        const int shortCaption = group.compactTitle.isEmpty() ? caption : font.horizontalAdvance(group.compactTitle) + 2;
        const int fields = recordingSettings ? 2 : 0;
        groups.append({group.controls->count() - fields, fields, caption, shortCaption,
                       group.panel == recordButton_->parentWidget()});
    }
    const auto compactFieldWidth = [](QSpinBox* spin) {
        spin->ensurePolished();
        const auto widest = QString::number(spin->maximum()) + QStringLiteral(" bars");
        return spin->fontMetrics().horizontalAdvance(widest) + 32;
    };
    const int countWidth = compactFieldWidth(recordingControls_.countInBars);
    const int durationWidth = compactFieldWidth(recordingControls_.durationBars);
    const auto compact = [&] { return sizing.width <= 30; };
    const auto fits = [&] {
        int needed = 2 * sizing.margin + qMax(0, static_cast<int>(groups.size()) - 1) * sizing.gap;
        for (const auto& group : groups) {
            const int controls = group.buttons + group.fields;
            const int fields = group.fields && compact() ? countWidth + durationWidth : group.fields * 80;
            const int row = group.buttons * sizing.width + fields +
                (group.record ? sizing.record - sizing.width : 0) + qMax(0, controls - 1) * sizing.spacing;
            needed += qMax(row, compact() ? group.compactCaption : group.caption);
        }
        return needed <= available;
    };
    // Spend gaps, then horizontal button padding, before reducing icon artwork.
    for (int step = 1; !fits() && step <= 4; ++step) {
        sizing.spacing = 4 - step;
        sizing.gap = 16 - 3 * step;
    }
    recordButton_->ensurePolished();
    const int recordMinimum = 40 + qMax(recordButton_->fontMetrics().horizontalAdvance(QStringLiteral("Record")),
        recordButton_->fontMetrics().horizontalAdvance(QStringLiteral("Stop"))) + 14;
    while (!fits() && sizing.width > 42) {
        --sizing.width;
        sizing.record = qMax(recordMinimum, sizing.record - 2);
    }
    while (!fits() && sizing.icon > 23) {
        --sizing.icon;
        sizing.width = sizing.icon + 2;
        sizing.height = qMax(36, sizing.icon + 8);
        sizing.record = qMax(88, recordMinimum - (40 - sizing.icon));
    }
    if (!fits()) {
        sizing.margin = 4;
        sizing.gap = 3;
        sizing.record = recordMinimum - (40 - sizing.icon);
    }
    recordingControls_.countInBars->setFixedWidth(compact() ? countWidth : 80);
    recordingControls_.durationBars->setFixedWidth(compact() ? durationWidth : 80);
    toolbar_->widget()->layout()->setSpacing(sizing.gap);
    toolbar_->widget()->layout()->setContentsMargins(sizing.margin, 6, sizing.margin, 8);
    const int horizontalPadding = qMax(0, (sizing.width - 26) / 2);
    const int verticalPadding = 2 + qRound(qMax(0, sizing.width - 30) * 5.0 / 18.0);
    for (auto* button : toolbar_->findChildren<QToolButton*>()) {
        button->setIconSize({sizing.icon, sizing.icon});
        button->setFixedSize(button == recordButton_ ? sizing.record : sizing.width, sizing.height);
        if (button != recordButton_) button->setStyleSheet(toolbarButtonStyle(horizontalPadding, verticalPadding));
    }
    for (const auto& group : toolbarGroups_) {
        if (!group.compactTitle.isEmpty())
            group.label->setText(compact() ? group.compactTitle : group.title);
        group.controls->setSpacing(sizing.spacing);
        group.panel->layout()->activate();
    }
    toolbar_->widget()->layout()->invalidate();
}

void TrackTimelineWidget::layoutToolbar()
{
    auto* scroll = qobject_cast<QScrollArea*>(parentWidget() ? parentWidget()->parentWidget() : nullptr);
    const int available = scroll ? scroll->viewport()->width() : width();
    const int offset = scroll ? scroll->horizontalScrollBar()->value() : 0;
    if (toolbarAvailableWidth_ != available) {
        toolbarAvailableWidth_ = available;
        fitToolbar(available);
    }
    // Keep all groups on the same baseline. Below the smallest usable button
    // size only the toolbar scrolls, independently of the zoomed timeline.
    const auto content = toolbar_->widget()->sizeHint();
    toolbar_->widget()->resize(qMax(available, content.width()), content.height());
    toolbarHeight_ = content.height() + (content.width() > available ? toolbar_->horizontalScrollBar()->sizeHint().height() : 0);
    toolbar_->setGeometry(offset, headerOffset(), available, toolbarHeight_);
    toolbar_->raise();
    punchRangeHint_->setGeometry(18, loopGeometry().top() + 16, header - 30, 16);
}

QRect TrackTimelineWidget::headerActionGeometry(int item, HeaderAction action) const
{
    const int root = rootFor(item);
    for (const auto& row : rows_)
        if (row.take < 0 && row.root == root)
        {
            const int y = row.area.top();
            switch (action)
            {
            case HeaderAction::Arm:
                return {18, y + 106, 66, 28};
            case HeaderAction::Mute:
                return {92, y + 106, 38, 28};
            case HeaderAction::Solo:
                return {138, y + 106, 38, 28};
            case HeaderAction::Takes:
                return trackContents(root).expandable() ? QRect{184, y + 106, 130, 28} : QRect{};
            case HeaderAction::Rename:
                return {218, y + 14, 28, 28};
            case HeaderAction::Delete:
                return {252, y + 14, 28, 28};
            case HeaderAction::Menu:
                return {286, y + 14, 28, 28};
            }
        }
    return {};
}

QSlider* TrackTimelineWidget::trackGainSlider(int item) const
{
    const int root = rootFor(item);
    if (root < 0)
        return nullptr;
    return gains_.value(laneViews()[root].lane.id).slider;
}

void TrackTimelineWidget::syncGainControls()
{
    QSet<QString> visible;
    for (const auto& row : rows_)
    {
        if (row.take >= 0)
            continue;
        const auto& lane = laneViews()[row.root].lane;
        const auto id = lane.id;
        visible.insert(id);
        if (!gains_.contains(id))
        {
            GainControl control;
            control.container = new QWidget(this);
            auto* layout = new QHBoxLayout(control.container);
            layout->setContentsMargins(0, 0, 0, 0);
            layout->setSpacing(8);
            auto* label = new QLabel(QStringLiteral("VOL"), control.container);
            label->setStyleSheet(QStringLiteral("color:#9ca9ab;font:11px 'Bahnschrift';"));
            layout->addWidget(label);
            control.slider = new QSlider(Qt::Horizontal, control.container);
            control.slider->setRange(0, 1000);
            control.slider->setSingleStep(5);
            control.slider->setPageStep(50);
            control.slider->setToolTip(QStringLiteral("Track volume · -60 to +12 dB"));
            applyJamSliderStyle(control.slider);
            jam2::gui::registerGuiControl(
                *control.slider, QStringLiteral("looper.track.gain.") + id, QStringLiteral("looper.lane-mix"),
                jam2::gui::GuiControlAvailability::StateGated, QStringLiteral("looper.lane-action"));
            layout->addWidget(control.slider, 1);
            control.value = new QLabel(control.container);
            control.value->setFixedWidth(62);
            control.value->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            control.value->setStyleSheet(QStringLiteral("color:#e9e6dc;font:12px 'Bahnschrift';"));
            layout->addWidget(control.value);
            auto* slider = control.slider;
            auto* value = control.value;
            connect(slider, &QSlider::sliderPressed, this,
                    [this, id]
                    {
                const int item = findId(id);
                if (item >= 0)
                {
                    selected_ = item;
                    if (onSelected)
                        onSelected(item);
                    update();
                }
            });
            connect(slider, &QSlider::valueChanged, this,
                    [this, id, slider, value](int position)
                    {
                value->setText(dbText(jam2::gui::trackGainDb(position / 1000.0)));
                if (!slider->isSliderDown())
                    commitGain(id);
            });
            connect(slider, &QSlider::sliderReleased, this, [this, id] { commitGain(id); });
            gains_.insert(id, control);
        }
        auto& control = gains_[id];
        const bool enabled = !protected_ && !laneViews()[row.root].transfer.pending();
        const bool changed = std::abs(control.modelDb - lane.gainDb) > 0.00001;
        const QSignalBlocker blocker(control.slider);
        if (changed || !enabled)
            control.slider->setSliderDown(false);
        control.modelDb = lane.gainDb;
        if (!control.slider->isSliderDown())
        {
            control.slider->setValue(qRound(jam2::gui::trackGainPosition(lane.gainDb) * 1000));
            control.value->setText(dbText(lane.gainDb));
        }
        control.slider->setEnabled(enabled);
        control.container->setGeometry(18, row.area.top() + 143, header - 36, 30);
        control.container->show();
    }
    for (auto it = gains_.begin(); it != gains_.end();)
    {
        if (!visible.contains(it.key()))
        {
            it->container->hide();
            it->container->deleteLater();
            it = gains_.erase(it);
        }
        else
            ++it;
    }
}

void TrackTimelineWidget::commitGain(const QString& id)
{
    const int item = findId(id);
    if (item < 0 || protected_ || laneViews()[item].transfer.pending() || !gains_.contains(id))
        return;
    const auto& control = gains_[id];
    if (control.slider->value() == qRound(jam2::gui::trackGainPosition(control.modelDb) * 1000))
        return;
    const double db = jam2::gui::trackGainDb(control.slider->value() / 1000.0);
    if (std::abs(db - control.modelDb) > 0.00001 && onGainChanged)
        onGainChanged(item, db);
}

void TrackTimelineWidget::cancelGainEdits()
{
    for (auto& control : gains_)
    {
        const QSignalBlocker blocker(control.slider);
        control.slider->setSliderDown(false);
        control.slider->setValue(qRound(jam2::gui::trackGainPosition(control.modelDb) * 1000));
        control.value->setText(dbText(control.modelDb));
    }
}
qint64 TrackTimelineWidget::extent() const
{
    if (gesture_.kind != Drag::None && gesture_.extent > 0)
        return gesture_.extent;
    qint64 end = qMax(qMax(minimumFrames_, liveEnd_), loop_.valid() ? loop_.end : 0LL);
    if (recording_.active)
        end = qMax(end, recording_.startFrame + recording_.frames);
    for (const auto& v : laneViews())
        if (v.lane.itemKind != TrackItemKind::Take)
            end = qMax(end, TrackEditController::endFrame(v.lane));
    return qMax<qint64>(1, end);
}
QRect TrackTimelineWidget::rulerGeometry() const
{
    return {header, headerOffset() + toolbarHeight_ + 44, qMax(1, width() - header - 12), 36};
}
QRect TrackTimelineWidget::loopGeometry() const
{
    return {header, headerOffset() + toolbarHeight_ + 6, qMax(1, width() - header - 12), 32};
}
void TrackTimelineWidget::setGridLockEnabled(bool enabled)
{
    const QSignalBlocker blocker(snapButton_);
    snap_ = enabled;
    snapButton_->setChecked(enabled);
}

void TrackTimelineWidget::setMeterMap(std::shared_ptr<const jam2::metronome::MeterMap> map)
{
    if (meterMap_ == map) return;
    gesture_ = {};
    meterMap_ = std::move(map);
    update();
}

int TrackTimelineWidget::closestBeat(qint64 frame) const
{
    if (!meterMap_) return static_cast<int>(std::llround(frame / (rate_ * 60.0 / bpm_ / pulses_)));
    const int beat = meterMap_->beatAtFrame(frame, rate_);
    return frame - meterMap_->frameAtBeat(beat, rate_) < meterMap_->frameAtBeat(beat + 1, rate_) - frame
        ? beat : beat + 1;
}

QString TrackTimelineWidget::barBeatLabel(int beat) const
{
    const int bar = meterMap_ ? meterMap_->barAtBeat(beat) : beat / beats_;
    const int start = meterMap_ ? meterMap_->beatAtBar(bar) : bar * beats_;
    return QStringLiteral("%1.%2").arg(bar + 1).arg(beat - start + 1);
}

qint64 TrackTimelineWidget::snapSeekFrame(qint64 frame) const
{
    if (snap_ && !(QApplication::keyboardModifiers() & Qt::AltModifier) && bpm_ > 0 && pulses_ > 0 && rate_ > 0) {
        const double beat = rate_ * 60.0 / bpm_ / pulses_;
        frame = meterMap_ ? meterMap_->frameAtBeat(meterMap_->beatAtFrame(frame, rate_), rate_) :
            static_cast<qint64>(std::llround(std::floor((frame + 0.5) / beat) * beat));
    }
    return qBound<qint64>(0, frame, extent());
}

qint64 TrackTimelineWidget::frameAt(int x, bool snap) const
{
    const auto r = rulerGeometry();
    qint64 frame = static_cast<qint64>(
        std::llround(qBound(0.0, (x - r.left()) / static_cast<double>(r.width()), 1.0) * extent()));
    if (snap && snap_ && !(QApplication::keyboardModifiers() & Qt::AltModifier))
    {
        const double beat = rate_ * 60.0 / bpm_ / pulses_;
        frame = meterMap_ ? meterMap_->frameAtBeat(closestBeat(frame), rate_) :
            static_cast<qint64>(std::llround(std::round(frame / beat) * beat));
    }
    return qBound<qint64>(0, frame, extent());
}
int TrackTimelineWidget::xAt(qint64 frame) const
{
    const auto r = rulerGeometry();
    return r.left() + static_cast<int>(std::llround(frame / static_cast<double>(extent()) * r.width()));
}
int TrackTimelineWidget::rowAt(int y) const
{
    if (y < headerOffset() + contentTop()) return -1;
    for (int i = 0; i < rows_.size(); ++i)
        if (rows_[i].area.contains(1, y))
            return i;
    return -1;
}
int TrackTimelineWidget::findId(const QString& id) const
{
    for (int i = 0; i < laneViews().size(); ++i)
        if (laneViews()[i].lane.id == id)
            return i;
    return -1;
}
int TrackTimelineWidget::rootFor(int item) const
{
    if (item < 0 || item >= laneViews().size())
        return -1;
    return findId(TrackEditController::ownerId(laneViews()[item].lane));
}
QRect TrackTimelineWidget::takeGeometry(int item) const
{
    for (const auto& r : rows_)
        if (r.take == item || (r.take >= 0 && laneViews()[item].lane.itemKind == TrackItemKind::Take &&
                               laneViews()[r.take].lane.itemKind == TrackItemKind::Take &&
                               laneViews()[r.take].lane.trackId == laneViews()[item].lane.trackId &&
                               laneViews()[item].lane.takeNumber > 0 &&
                               laneViews()[r.take].lane.takeNumber == laneViews()[item].lane.takeNumber))
        {
            auto lane = displayedLane(item);
            if (lane.itemKind == TrackItemKind::Take && lane.assetHash.isEmpty())
            {
                qint64 first = (std::numeric_limits<qint64>::max)(), last = 0;
                for (int i = 0; i < laneViews().size(); ++i)
                    if (laneViews()[i].lane.itemKind == TrackItemKind::Layer && laneViews()[i].lane.trackId == lane.trackId &&
                        laneViews()[i].lane.parentTakeNumber == lane.takeNumber)
                    {
                        const auto layer = displayedLane(i);
                        first = qMin(first, layer.startFrame); last = qMax(last, TrackEditController::endFrame(layer));
                    }
                if (last > first) { lane.startFrame = first; lane.stopFrame = last; }
            }
            return {xAt(lane.startFrame), r.area.top() + 4,
                    qMax(2, xAt(TrackEditController::endFrame(lane)) - xAt(lane.startFrame)),
                    r.area.height() - 8};
        }
    return {};
}
QRect TrackTimelineWidget::clipGeometry(int item) const
{
    if (item < 0 || item >= laneViews().size())
        return {};
    const auto lane = displayedLane(item);
    if (lane.itemKind == TrackItemKind::Take)
        return takeGeometry(item);
    if (lane.itemKind == TrackItemKind::Layer)
    {
        const auto row = takeGeometry(item);
        if (row.isValid())
            return row;
    }
    for (const auto& row : rows_)
        if (row.take < 0 && row.root == rootFor(item))
            return {xAt(lane.startFrame), row.area.top() + 24,
                    qMax(2, xAt(TrackEditController::endFrame(lane)) - xAt(lane.startFrame)),
                    row.area.height() - 40};
    return {};
}
void TrackTimelineWidget::setPlaybackMarkers(qint64 ms, qint64 start, qint64 end)
{
    LooperLaneStackWidget::setPlaybackMarkers(ms, start, end);
    playheadMs_ = ms;
    if (gesture_.kind != Drag::LoopLeft && gesture_.kind != Drag::LoopRight &&
        gesture_.kind != Drag::LoopMove && gesture_.kind != Drag::LoopNew)
        loop_ = start >= 0 && end > start ? TrackFrameRange{start * rate_ / 1000, end * rate_ / 1000}
                                          : TrackFrameRange{};
    if (const auto marker = playheadGeometry(); marker.isValid())
        followPosition(marker.center().x());
    update();
}
void TrackTimelineWidget::setGridPosition(qint64 ms, bool running, double bpm, int beats, int pulses)
{
    LooperLaneStackWidget::setGridPosition(ms, running, bpm, beats, pulses);
    bpm_ = qMax(1.0, bpm);
    beats_ = qMax(1, beats);
    pulses_ = qMax(1, pulses);
    update();
}
void TrackTimelineWidget::setLiveRecordingEndFrame(qint64 frame)
{
    LooperLaneStackWidget::setLiveRecordingEndFrame(frame);
    liveEnd_ = frame;
    update();
}
void TrackTimelineWidget::setRemoteRecordingStates(QMap<QString, QString> states, bool protect)
{
    remote_ = states;
    LooperLaneStackWidget::setRemoteRecordingStates(std::move(states), protect);
    setInteractionsProtected(protect);
}
void TrackTimelineWidget::setInteractionsProtected(bool protect)
{
    protected_ = protect;
    LooperLaneStackWidget::setInteractionsProtected(protect);
    // Apply each final state once. Temporarily disabling a usable button
    // cancels its mouse press when a recording snapshot arrives mid-click.
    for (auto* button : toolbar_->findChildren<QToolButton*>())
    {
        if (recordingSettingsButtons_.contains(button))
            continue;
        bool enabled = !protect;
        if (button == shareButton_)
            enabled = !protect && sharingAvailable_;
        else if (button == followButton_)
            enabled = true;
        else if (button == recordButton_)
            enabled = recordActionAvailable();
        else if (button == fitButton_ || button == zoomOutButton_)
            enabled = timelineZoomLevel() > 0;
        else if (button == zoomInButton_)
            enabled = timelineZoomLevel() < 6;
        else if (button == undo_)
            enabled = !protect && editor_ && !editor_->undoText().isEmpty();
        else if (button == redo_)
            enabled = !protect && editor_ && !editor_->redoText().isEmpty();
        button->setEnabled(enabled);
    }
    if (protect)
    {
        gesture_ = {};
        cancelGainEdits();
    }
    syncGainControls();
    syncInputControls();
    syncRecordingControls();
    syncTakeControls();
    update();
}
void TrackTimelineWidget::setWavTransferProgress(const QString& hash, qint64 r, qint64 t)
{
    LooperLaneStackWidget::setWavTransferProgress(hash, r, t);
    syncTakeControls();
    update();
}
void TrackTimelineWidget::setTimelineZoomLevel(int level, int viewport)
{
    zoomViewportWidth_ = viewport;
    LooperLaneStackWidget::setTimelineZoomLevel(level, viewport);
    fitButton_->setEnabled(timelineZoomLevel() > 0);
    zoomOutButton_->setEnabled(timelineZoomLevel() > 0);
    zoomInButton_->setEnabled(timelineZoomLevel() < 6);
    rebuildRows();
}
void TrackTimelineWidget::setQueuedSeek(qint64 ms, quint64 beat)
{
    queuedMs_ = ms;
    queuedBeat_ = beat;
    update();
}
void TrackTimelineWidget::setFollowPlayhead(bool enabled)
{
    follow_ = enabled;
    followButton_->setChecked(enabled);
}
void TrackTimelineWidget::setPunchEnabled(bool enabled)
{
    punch_ = enabled;
    punchButton_->setChecked(enabled);
    punchRangeHint_->setVisible(enabled);
    if (onPunchChanged)
        onPunchChanged(enabled);
    update();
}
bool TrackTimelineWidget::validateRecordingRange()
{
    if (!punch_ || recordingActive_ || hasPunchRange())
        return true;
    QMessageBox dialog(
        QMessageBox::Information, QStringLiteral("Set a punch-in range"),
        QStringLiteral(
            "Drag across the loop bar above the timeline to choose where recording starts and stops. "
            "Then press Record again."),
        QMessageBox::Ok, this);
    jam2::gui::registerGuiControl(
        *dialog.button(QMessageBox::Ok), QStringLiteral("looper.punch-range-dialog.ok"),
        QStringLiteral("looper.recording-range"), jam2::gui::GuiControlAvailability::Modal,
        QStringLiteral("looper.punch-range-dialog"));
    dialog.exec();
    setFocus(Qt::OtherFocusReason);
    return false;
}
void TrackTimelineWidget::setRecordMode(TrackRecordMode mode)
{
    recordMode_ = mode;
    for (int i = 0; i < recordModes_.size(); ++i)
    {
        const QSignalBlocker blocker(recordModes_[i]);
        recordModes_[i]->setChecked(i == static_cast<int>(mode));
    }
}
void TrackTimelineWidget::setSharingStatus(bool available, const QString& summary)
{
    sharingAvailable_ = available;
    shareButton_->setEnabled(available && !protected_);
    shareButton_->setToolTip(QStringLiteral("Force sync tracks and WAVs with the jam\n%1").arg(summary));
}
void TrackTimelineWidget::setRecordingSettingsLocked(bool locked)
{
    recordingSettingsLocked_ = locked;
    syncRecordingControls();
}
void TrackTimelineWidget::syncRecordingControls()
{
    const bool enabled = !protected_ && !recordingSettingsLocked_;
    for (auto* button : recordingSettingsButtons_)
        button->setEnabled((button == recordingControls_.recordingClick && recordingActive_) ||
                           (enabled && (button != recordingControls_.countInClick ||
                                        recordingControls_.countIn->isChecked())));
    recordingControls_.countInBars->setEnabled(enabled && recordingControls_.countIn->isChecked());
    recordingControls_.durationBars->setEnabled(enabled && !recordingControls_.untilStopped->isChecked());
}
bool TrackTimelineWidget::recordActionAvailable() const
{
    return recordingActive_ || (!protected_ && armed_ >= 0 && armed_ < laneViews().size() &&
                                laneViews()[armed_].lane.itemKind == TrackItemKind::Track &&
                                !laneViews()[armed_].transfer.pending());
}
void TrackTimelineWidget::setRecordingStatus(bool active, const QString& summary)
{
    recordingActive_ = active;
    syncRecordingControls();
    recordButton_->setEnabled(recordActionAvailable());
    recordButton_->setText(active ? QStringLiteral("Stop") : QStringLiteral("Record"));
    recordButton_->setToolTip(active ? QStringLiteral("Stop recording (Space or %1+R); playback keeps running").arg(primaryModifierLabel())
                                     : QStringLiteral("Start recording on the armed track"));
    recordButton_->setIcon(editIcon(active ? QStringLiteral("record-stop") : QStringLiteral("record")));
    const auto settingsCaption = QStringLiteral("SETTINGS \u00b7 %1").arg(summary);
    if (recordingSummary_->text() != settingsCaption)
    {
        recordingSummary_->setText(settingsCaption);
        layoutToolbar();
        rebuildRows();
    }
}
void TrackTimelineWidget::setRecordingInputs(QVector<TrackInputChoice> choices,
                                             QMap<QString, TrackRecordingInput> inputs)
{
    if (choices.isEmpty())
        choices.append({QStringLiteral("My inputs"), {}});
    if (choices != inputChoices_ || inputs != inputs_)
    {
        inputChoices_ = std::move(choices);
        inputs_ = std::move(inputs);
        syncInputControls();
    }
}
void TrackTimelineWidget::syncInputControls()
{
    QSet<QString> visible;
    for (const auto& row : rows_)
        if (row.take < 0)
        {
            const auto id = laneViews()[row.root].lane.id;
            visible.insert(id);
            if (!inputControls_.contains(id))
            {
                auto* combo = new QComboBox(this);
                combo->setStyleSheet(
                    QStringLiteral("QComboBox{background:#121b1d;color:#e9e6dc;border:1px solid "
                                   "#354247;border-radius:4px;padding:3px 8px;font:12px "
                                   "'Bahnschrift';}QComboBox::drop-down{width:20px;border:0;}"));
                combo->setToolTip(QStringLiteral("Recording input for this track"));
                combo->setAccessibleName(QStringLiteral("Track recording input"));
                jam2::gui::registerGuiControl(*combo, QStringLiteral("looper.track.input.") + id,
                                              QStringLiteral("looper.recording-source"),
                                              jam2::gui::GuiControlAvailability::StateGated,
                                              QStringLiteral("looper.recording-input"));
                connect(combo, &QComboBox::currentIndexChanged, this,
                        [this, id](int index)
                        {
                    const int item = findId(id);
                    if (protected_ || item < 0 || index < 0 || index >= inputChoices_.size())
                        return;
                    inputs_[id] = inputChoices_[index].input;
                    if (onInputChanged)
                        onInputChanged(item, inputChoices_[index].input);
                });
                inputControls_.insert(id, combo);
            }
            auto* combo = inputControls_[id];
            const QSignalBlocker blocker(combo);
            bool rebuild = combo->count() != inputChoices_.size();
            for (int i = 0; !rebuild && i < inputChoices_.size(); ++i)
                rebuild = combo->itemText(i) != QStringLiteral("Input: ") + inputChoices_[i].label;
            if (rebuild)
                combo->clear();
            int selected = -1;
            const auto current = inputs_.value(id);
            for (int i = 0; i < inputChoices_.size(); ++i)
            {
                if (rebuild)
                    combo->addItem(QStringLiteral("Input: ") + inputChoices_[i].label);
                if (inputChoices_[i].input == current)
                    selected = i;
            }
            if (selected < 0)
            {
                combo->addItem(QStringLiteral("Input unavailable"));
                selected = combo->count() - 1;
            }
            combo->setCurrentIndex(selected);
            combo->setGeometry(18, row.area.top() + 71, header - 36, 26);
            combo->setEnabled(!protected_ && !laneViews()[row.root].transfer.pending());
            combo->show();
        }
    for (auto it = inputControls_.begin(); it != inputControls_.end();)
        if (!visible.contains(it.key()))
        {
            it.value()->hide();
            it.value()->deleteLater();
            it = inputControls_.erase(it);
        }
        else
            ++it;
}

LooperLane TrackTimelineWidget::displayedLane(int item) const
{
    if (item < 0 || item >= laneViews().size())
        return {};
    auto lane = laneViews()[item].lane;
    if (gesture_.kind == Drag::Move && gesture_.original.itemKind == TrackItemKind::Take &&
        TrackEditController::ownerId(lane) == TrackEditController::ownerId(gesture_.original) &&
        ((lane.itemKind == TrackItemKind::Take && (gesture_.original.takeNumber > 0
            ? lane.takeNumber == gesture_.original.takeNumber : lane.id == gesture_.original.id)) ||
         (lane.itemKind == TrackItemKind::Layer && gesture_.original.takeNumber > 0 && lane.parentTakeNumber == gesture_.original.takeNumber)))
    {
        const auto delta = gesture_.currentFrame - gesture_.frame;
        lane.stopFrame = TrackEditController::endFrame(lane) + delta;
        lane.startFrame += delta;
        return lane;
    }
    if (gesture_.item != item || gesture_.original.id != lane.id)
        return lane;
    if (gesture_.kind == Drag::Move)
    {
        lane.stopFrame = TrackEditController::endFrame(lane) + gesture_.currentFrame - gesture_.frame;
        lane.startFrame += gesture_.currentFrame - gesture_.frame;
        return lane;
    }
    const auto& original = gesture_.original;
    const auto first = TrackEditController::sourceStart(original);
    const auto last = first + TrackEditController::endFrame(original) - original.startFrame;
    const auto delta = gesture_.currentFrame - gesture_.frame;
    if (gesture_.kind == Drag::Left)
    {
        const auto d = qBound<qint64>(qMax(-first, -original.startFrame), delta, last - first - 1);
        lane.startFrame = original.startFrame + d;
        lane.loopStartFrame = first + d;
        lane.loopEndFrame = last;
        lane.stopFrame = TrackEditController::endFrame(original);
    }
    else if (gesture_.kind == Drag::Right)
    {
        lane.loopStartFrame = first;
        lane.loopEndFrame = qBound<qint64>(first + 1, last + delta, lane.sourceFrames);
        lane.stopFrame = lane.startFrame + lane.loopEndFrame - first;
    }
    else if (gesture_.kind == Drag::FadeIn)
        lane.fadeInFrames = qBound<qint64>(0, gesture_.currentFrame - original.startFrame, last - first);
    else if (gesture_.kind == Drag::FadeOut)
        lane.fadeOutFrames =
            qBound<qint64>(0, TrackEditController::endFrame(original) - gesture_.currentFrame, last - first);
    const auto length = TrackEditController::endFrame(lane) - lane.startFrame;
    lane.fadeInFrames = qMin(lane.fadeInFrames, length);
    lane.fadeOutFrames = qMin(lane.fadeOutFrames, length);
    return lane;
}

void TrackTimelineWidget::selectTrack(int item, bool toggle, TrackEditController::WavRemovalScope scope)
{
    const int root = rootFor(item);
    if (root < 0)
        return;
    const auto id = laneViews()[root].lane.id;
    if (toggle)
    {
        multiSelection_ = true;
        if (selectedTracks_.contains(id))
            selectedTracks_.remove(id);
        else
            selectedTracks_.insert(id);
    }
    else
    {
        multiSelection_ = false;
        selectedTracks_ = {id};
    }
    selected_ = item;
    selectedRemovalScope_ = scope;
    updateSelectionSpan();
    update();
}

void TrackTimelineWidget::updateSelectionSpan()
{
    selection_ = {};
    if (multiSelection_)
        for (const auto& view : laneViews())
            if (selectedTracks_.contains(TrackEditController::ownerId(view.lane)) &&
                view.lane.itemKind != TrackItemKind::Take && !view.lane.assetHash.isEmpty())
            {
                if (!selection_.valid())
                    selection_ = {view.lane.startFrame, TrackEditController::endFrame(view.lane)};
                else
                {
                    selection_.start = qMin(selection_.start, view.lane.startFrame);
                    selection_.end = qMax(selection_.end, TrackEditController::endFrame(view.lane));
                }
            }
}

QRect TrackTimelineWidget::fadeHandleGeometry(int item, bool in) const
{
    const auto rect = clipGeometry(item);
    if (rect.width() < 30 || item < 0 || item >= laneViews().size())
        return {};
    const auto lane = displayedLane(item);
    const auto length = qMax<qint64>(1, TrackEditController::endFrame(lane) - lane.startFrame);
    const int fade =
        qRound((in ? lane.fadeInFrames : lane.fadeOutFrames) / static_cast<double>(length) * rect.width());
    const int distance = qBound(8, fade, rect.width() - 9);
    return {in ? rect.left() + distance - 3 : rect.right() - distance - 3, rect.top() + 2, 7, 12};
}

TrackTimelineWidget::Drag TrackTimelineWidget::clipDragAt(int item, QPoint pos) const
{
    const auto rect = clipGeometry(item);
    const auto in = fadeHandleGeometry(item, true), out = fadeHandleGeometry(item, false);
    if (in.isValid() && in.adjusted(-3, -3, 3, 3).contains(pos))
        return Drag::FadeIn;
    if (out.isValid() && out.adjusted(-3, -3, 3, 3).contains(pos))
        return Drag::FadeOut;
    if (pos.x() <= rect.left() + 10)
        return Drag::Left;
    if (pos.x() >= rect.right() - 10)
        return Drag::Right;
    return Drag::Move;
}

void TrackTimelineWidget::followPosition(int x)
{
    if (!follow_ || (!playbackRunning_ && !recording_.active))
        return;
    auto* area = qobject_cast<QScrollArea*>(parentWidget() ? parentWidget()->parentWidget() : nullptr);
    if (!area)
        return;
    auto* scroll = area->horizontalScrollBar();
    if (x > scroll->value() + area->viewport()->width() - 60)
        scroll->setValue(x - area->viewport()->width() + 90);
    else if (x < scroll->value() + 60)
        scroll->setValue(qMax(0, x - 90));
}

TrackTimelineWidget::RecordingPreview TrackTimelineWidget::capturePreview(
    QString trackId, const TrackRecordingPlan& plan, qint64 total, int peakPpm, bool active)
{
    RecordingPreview preview;
    preview.trackId = std::move(trackId);
    preview.startFrame = plan.firstFrame;
    preview.frames = qMax<qint64>(0, total);
    preview.mode = plan.mode;
    if (plan.looping())
    {
        const auto period = plan.loopEnd - plan.loopStart;
        const auto phase = plan.firstFrame - plan.loopStart + preview.frames;
        preview.loop = {plan.loopStart, plan.loopEnd};
        preview.loopPass = phase / period;
        preview.startFrame = phase >= period ? plan.loopStart : plan.firstFrame;
        preview.frames = phase >= period ? phase % period : preview.frames;
    }
    preview.cursorFrame = plan.timelineFrame(total);
    if (plan.punching())
    {
        const auto end = qMin(preview.cursorFrame, plan.punchEnd);
        preview.startFrame = qMax(preview.startFrame, plan.punchStart);
        preview.frames = qMax<qint64>(0, end - preview.startFrame);
    }
    preview.peakPpm = peakPpm;
    preview.active = total > 0 && active;
    return preview;
}
void TrackTimelineWidget::setRecordingPreview(RecordingPreview preview)
{
    if (!preview.active || preview.trackId.isEmpty() || preview.frames < 0 || preview.startFrame < 0)
    {
        recording_ = {};
        livePeaks_.clear();
        completedPasses_.clear();
        livePendingPeak_ = 0;
        update();
        return;
    }
    const bool sameCapture = recording_.active && preview.trackId == recording_.trackId &&
        preview.mode == recording_.mode && preview.loop == recording_.loop &&
        preview.loopPass >= recording_.loopPass;
    const bool nextPass = sameCapture && preview.loop.valid() && preview.loopPass > recording_.loopPass;
    if (!sameCapture || preview.startFrame != recording_.startFrame ||
        preview.frames < recording_.frames || nextPass)
    {
        if (nextPass && preview.mode == TrackRecordMode::Overdub && !livePeaks_.isEmpty())
        {
            if (completedPasses_.size() == liveOverdubPassLimit()) completedPasses_.removeFirst();
            completedPasses_.append({recording_.startFrame, recording_.frames, std::move(livePeaks_)});
        }
        else if (!sameCapture || !nextPass) completedPasses_.clear();
        livePeaks_.clear();
        livePendingPeak_ = 0;
    }
    livePendingPeak_ = qMax(livePendingPeak_, qBound(0, preview.peakPpm, 1000000));
    if (preview.frames > 0 && (livePeaks_.isEmpty() || preview.frames > livePeaks_.back().endFrame))
    {
        // GUI-only bounded envelope history; compact old bins with peak preservation.
        if (livePeaks_.size() >= 2048)
        {
            for (int i = 0; i < 1024; ++i)
                livePeaks_[i] = {livePeaks_[2 * i + 1].endFrame,
                                 qMax(livePeaks_[2 * i].peak, livePeaks_[2 * i + 1].peak)};
            livePeaks_.resize(1024);
        }
        livePeaks_.append({preview.frames, livePendingPeak_ / 1000000.0f});
        livePendingPeak_ = 0;
    }
    recording_ = std::move(preview);
    followPosition(playheadGeometry().center().x());
    update();
}

QRect TrackTimelineWidget::liveRecordingGeometry() const
{
    if (!recording_.active || recording_.frames <= 0)
        return {};
    const int root = findId(recording_.trackId);
    for (const auto& row : rows_)
        if (row.root == root && row.take < 0)
            return {xAt(recording_.startFrame), row.area.top() + 24,
                    qMax(2, xAt(recording_.startFrame + recording_.frames) - xAt(recording_.startFrame)),
                    row.area.height() - 40};
    return {};
}

QRect TrackTimelineWidget::playheadGeometry() const
{
    if (!recording_.active && playheadMs_ < 0)
        return {};
    const int x =
        xAt(recording_.active ? (recording_.cursorFrame >= 0 ? recording_.cursorFrame
                                                             : recording_.startFrame + recording_.frames)
                              : playheadMs_ * rate_ / 1000);
    return {x - 1, rulerGeometry().top(), 3, qMax(1, height() - footerHeight - rulerGeometry().top())};
}

void TrackTimelineWidget::drawLiveRecording(QPainter& p)
{
    if (!recording_.active) return;
    const bool overdub = recording_.mode == TrackRecordMode::Overdub;
    const auto rectFor = [&](qint64 start, qint64 frames) -> QRect {
        const int root = findId(recording_.trackId);
        for (const auto& row : rows_)
            if (row.root == root && row.take < 0)
                return {xAt(start), row.area.top() + 24,
                        qMax(2, xAt(start + frames) - xAt(start)), row.area.height() - 40};
        return {};
    };
    const auto drawPeaks = [&](const QRect& rect, qint64 start, const QVector<LivePeak>& peaks,
                               QColor color, bool completed) {
        auto wave = rect.adjusted(2, 29, -2, -7);
        if (overdub)
        {
            if (completed) wave.setTop(wave.center().y() + 2);
            else wave.setBottom(wave.center().y() - 2);
        }
        qint64 previous = 0;
        for (const auto& bin : peaks)
        {
            const int left = xAt(start + previous), right = xAt(start + bin.endFrame);
            const int h = qRound(bin.peak * wave.height() / 2);
            p.fillRect(QRect(left, wave.center().y() - h, qMax(1, right - left), qMax(1, h * 2)), color);
            previous = bin.endFrame;
        }
    };
    p.save();
    // Completed live passes occupy the lower band. The incoming layer occupies
    // the upper band, leaving both saved audio and the earlier passes visible.
    for (const auto& pass : completedPasses_)
    {
        const auto rect = rectFor(pass.startFrame, pass.frames);
        if (!rect.isValid()) continue;
        p.save(); p.setClipRect(rect);
        drawPeaks(rect, pass.startFrame, pass.peaks, theme::withAlpha(theme::accent, 95), true);
        p.restore();
    }
    const auto rect = liveRecordingGeometry();
    if (rect.isValid())
    {
        p.setClipRect(rect);
        p.setBrush(overdub ? theme::withAlpha(theme::record, 18) : QColor(48, 17, 31));
        p.setPen(QPen(theme::record, 1.5));
        p.drawRoundedRect(rect.adjusted(1, 1, -1, -1), 6, 6);
        p.setPen(theme::record);
        const int root = findId(recording_.trackId);
        p.drawText(rect.adjusted(12, 5, -8, -2), Qt::AlignTop | Qt::AlignLeft,
                   overdub ? QStringLiteral("REC + Layer %1")
                                 .arg(trackContents(root).layers + recording_.loopPass + 1)
                           : QStringLiteral("REC"));
        drawPeaks(rect, recording_.startFrame, livePeaks_, theme::record, false);
    }
    p.restore();
}

void TrackTimelineWidget::showEvent(QShowEvent* event)
{
    LooperLaneStackWidget::showEvent(event);
    auto* area = qobject_cast<QScrollArea*>(parentWidget() ? parentWidget()->parentWidget() : nullptr);
    if (area && observedScroll_ != area)
    {
        if (observedScroll_)
        {
            observedScroll_->viewport()->removeEventFilter(this);
            disconnect(observedScroll_->horizontalScrollBar(), nullptr, this, nullptr);
            disconnect(observedScroll_->verticalScrollBar(), nullptr, this, nullptr);
        }
        observedScroll_ = area;
        area->viewport()->installEventFilter(this);
        connect(area->horizontalScrollBar(), &QScrollBar::valueChanged, this, [this] { layoutToolbar(); });
        connect(area->verticalScrollBar(), &QScrollBar::valueChanged, this, [this] {
            layoutToolbar(); syncHeaderVisibility(); update();
        });
    }
    layoutToolbar();
    rebuildRows();
}

bool TrackTimelineWidget::eventFilter(QObject* watched, QEvent* event)
{
    if (observedScroll_ && watched == observedScroll_->viewport() && event->type() == QEvent::Resize)
    {
        layoutToolbar();
        rebuildRows();
    }
    return LooperLaneStackWidget::eventFilter(watched, event);
}

void TrackTimelineWidget::wheelEvent(QWheelEvent* event)
{
    auto* area = qobject_cast<QScrollArea*>(parentWidget() ? parentWidget()->parentWidget() : nullptr);
    const QPoint pixels = event->pixelDelta();
    if (area && !(event->modifiers() & Qt::ControlModifier) &&
        (!pixels.isNull() || (event->angleDelta().isNull() && event->phase() != Qt::NoScrollPhase)))
    {
        // Trackpads deliver both axes together. QScrollBar uses angleDelta(),
        // so consume pixel distances directly without dropping diagonal motion.
        wheelRemainder_ = 0;
        auto* horizontal = area->horizontalScrollBar();
        auto* vertical = area->verticalScrollBar();
        const QPoint before(horizontal->value(), vertical->value());
        horizontal->setValue(before.x() - pixels.x());
        vertical->setValue(before.y() - pixels.y());
        event->setAccepted(pixels.isNull() || horizontal->value() != before.x() || vertical->value() != before.y());
        return;
    }
    if (event->angleDelta().x() || event->pixelDelta().x())
    {
        if (area)
        {
            const int delta = event->pixelDelta().x()
                                  ? event->pixelDelta().x()
                                  : event->angleDelta().x() * area->horizontalScrollBar()->singleStep() / 120;
            area->horizontalScrollBar()->setValue(area->horizontalScrollBar()->value() - delta);
            event->accept();
        }
        else
            event->ignore();
        return;
    }
    if (!(event->modifiers() & Qt::ControlModifier))
    {
        wheelRemainder_ = 0;
        if (area)
        {
            QWheelEvent scroll(event->position(), event->globalPosition(), event->pixelDelta(),
                               event->angleDelta(), event->buttons(), event->modifiers(),
                               event->phase(), event->inverted());
            QApplication::sendEvent(area->verticalScrollBar(), &scroll);
            event->setAccepted(scroll.isAccepted());
        }
        else event->ignore();
        return;
    }
    event->accept();
    if (gesture_.kind != Drag::None)
        return;
    const int delta = event->angleDelta().y() ? event->angleDelta().y() : event->pixelDelta().y() * 2;
    wheelRemainder_ += delta;
    const int steps = wheelRemainder_ / 120;
    wheelRemainder_ %= 120;
    if (event->phase() == Qt::ScrollEnd)
        wheelRemainder_ = 0;
    if (!steps)
        return;
    const auto source = frameAt(qRound(event->position().x()), false);
    const int viewportX = qRound(event->position().x()) - (area ? area->horizontalScrollBar()->value() : 0);
    const int level = qBound(0, timelineZoomLevel() + steps, 6);
    setTimelineZoomLevel(level, area                     ? area->viewport()->width()
                                : zoomViewportWidth_ > 0 ? zoomViewportWidth_
                                                         : width());
    if (area)
    {
        resize(qMax(minimumWidth(), area->viewport()->width()), height());
        area->horizontalScrollBar()->setValue(xAt(source) - viewportX);
    }
}

void TrackTimelineWidget::resizeEvent(QResizeEvent* event)
{
    LooperLaneStackWidget::resizeEvent(event);
    layoutToolbar();
    rebuildRows();
}

void TrackTimelineWidget::drawWave(QPainter& p, int item, const QRect& rect, bool take, bool label)
{
    const auto& view = laneViews()[item];
    const auto lane = displayedLane(item);
    p.save();
    p.setClipRect(rect);
    const QColor sourceColor = take ? theme::nebulaPurple : laneOriginColor(lane);
    p.setRenderHint(QPainter::Antialiasing);
    const bool selected = selectedTracks_.contains(TrackEditController::ownerId(lane));
    p.setPen(QPen(selected ? theme::playhead : theme::withAlpha(sourceColor, 140), selected ? 1.5 : 1));
    p.setBrush(theme::withAlpha(sourceColor, lane.muted ? 16 : 30));
    p.drawRoundedRect(rect.adjusted(1, 1, -1, -1), 6, 6);
    p.fillRect(rect.adjusted(3, 3, -3, -rect.height() + 27), theme::withAlpha(sourceColor, 22));
    QFont font(QStringLiteral("Bahnschrift"));
    font.setPixelSize(13);
    p.setFont(font);
    p.setPen(theme::text);
    if (label) p.drawText(rect.adjusted(18, 6, -18, -2), Qt::AlignTop | Qt::AlignLeft,
               p.fontMetrics().elidedText(
                   view.transfer.pending() ? QStringLiteral("Receiving WAV %1 / %2 bytes")
                                                 .arg(view.transfer.receivedBytes)
                                                 .arg(view.transfer.totalBytes)
                   : lane.itemKind == TrackItemKind::Layer ? lane.name + QStringLiteral(" \u00b7 Layer %1").arg(lane.takeNumber)
                   : lane.takeNumber > 0 ? lane.name + QStringLiteral(" \u00b7 Take %1").arg(lane.takeNumber)
                                         : lane.name,
                   Qt::ElideRight, qMax(0, rect.width() - 36)));
    const QRect wave = rect.adjusted(3, 30, -3, -6);
    p.setRenderHint(QPainter::Antialiasing, false);
    p.setPen(theme::withAlpha(sourceColor, lane.muted ? 65 : 210));
    const qint64 first = TrackEditController::sourceStart(lane),
                 length = qMax<qint64>(1, TrackEditController::endFrame(lane) - lane.startFrame);
    const auto ruler = rulerGeometry();
    const double framesPerPixel = extent() / static_cast<double>(qMax(1, ruler.width()));
    const QRect visibleWave = wave.intersected(visibleRegion().boundingRect()).intersected(p.clipBoundingRect().toAlignedRect());
    for (int x = visibleWave.left(); x <= visibleWave.right() && !visibleWave.isEmpty(); ++x)
    {
        const double timelineFrame = (x - ruler.left()) * framesPerPixel;
        const double position = qBound(0.0, timelineFrame - lane.startFrame, static_cast<double>(length));
        const double source = qBound(static_cast<double>(first), timelineFrame + (first - lane.startFrame),
                                     static_cast<double>(first) + length) / qMax<qint64>(1, view.sourceFrames);
        const double sourceEnd = qBound(static_cast<double>(first), timelineFrame + framesPerPixel + (first - lane.startFrame),
                                        static_cast<double>(first) + length) / qMax<qint64>(1, view.sourceFrames);
        float peak = 0;
        if (!view.peaks.empty()) {
            const auto count = view.peaks.size();
            const auto begin = qMin(count - 1, static_cast<size_t>(qBound(0.0, source, 1.0) * count));
            const auto end = qBound(begin + 1, static_cast<size_t>(std::ceil(qBound(0.0, sourceEnd, 1.0) * count)), count);
            for (auto bin = begin; bin < end; ++bin)
                peak = qMax(peak, qBound(0.0f, std::abs(view.peaks[bin]), 1.0f));
        }
        double envelope = 1;
        if (lane.fadeInFrames > 0)
            envelope = qMin(envelope, position / static_cast<double>(lane.fadeInFrames));
        if (lane.fadeOutFrames > 0)
            envelope = qMin(envelope, (length - position) / static_cast<double>(lane.fadeOutFrames));
        const int h = static_cast<int>(peak * envelope * wave.height() / 2);
        p.drawLine(x, wave.center().y() - h, x, wave.center().y() + h);
    }
    if (!take && rect.width() >= 30)
    {
        p.setRenderHint(QPainter::Antialiasing);
        const auto fadeIn = fadeHandleGeometry(item, true), fadeOut = fadeHandleGeometry(item, false);
        p.setPen(Qt::NoPen);
        p.setBrush(theme::withAlpha(theme::accent, 65));
        if (lane.fadeInFrames > 0)
            p.drawPolygon(QPolygonF{QPointF(rect.topLeft()), QPointF(fadeIn.center().x(), rect.top()),
                                    QPointF(rect.bottomLeft())});
        if (lane.fadeOutFrames > 0)
            p.drawPolygon(QPolygonF{QPointF(fadeOut.center().x(), rect.top()), QPointF(rect.topRight()),
                                    QPointF(rect.bottomRight())});
        p.setBrush(theme::accent);
        p.drawRoundedRect(fadeIn, 2, 2);
        p.setBrush(theme::nebulaCoral);
        p.drawRoundedRect(fadeOut, 2, 2);
        p.setPen(Qt::NoPen);
        p.setBrush(theme::accent);
        p.drawRoundedRect(QRect(rect.left() + 1, rect.bottom() - 12, 6, 12), 2, 2);
        p.setBrush(theme::nebulaCoral);
        p.drawRoundedRect(QRect(rect.right() - 6, rect.bottom() - 12, 6, 12), 2, 2);
    }
    p.restore();
}
void TrackTimelineWidget::drawPinnedHeader(QPainter& p)
{
    p.save();
    p.setClipping(false);
    QFont font(QStringLiteral("Bahnschrift")); font.setPixelSize(13); p.setFont(font);
    p.fillRect(QRect(0, headerOffset(), width(), toolbarHeight_), theme::panelBg);
    p.fillRect(QRect(0, headerOffset() + toolbarHeight_, width(), 80), theme::panelRaised);
    p.setPen(theme::border);
    p.drawLine(8, headerOffset() + toolbarHeight_, width() - 12, headerOffset() + toolbarHeight_);
    p.setPen(theme::textMuted);
    p.drawText(QRect(18, loopGeometry().top(), header - 30, punch_ ? 16 : loopGeometry().height()),
               Qt::AlignVCenter,
               punch_ ? QStringLiteral("LOOP RANGE \u00b7 PUNCH ACTIVE") : QStringLiteral("LOOP RANGE"));
    if (punch_)
    {
        p.save();
        p.setPen(QPen(theme::withAlpha(theme::accent, 130), 1));
        p.setBrush(theme::withAlpha(theme::accent, 10));
        p.drawRoundedRect(loopGeometry().adjusted(1, 1, -1, -1), 4, 4);
        p.restore();
    }
    p.drawText(QRect(18, rulerGeometry().top(), header - 30, rulerGeometry().height()), Qt::AlignVCenter,
               queuedMs_ >= 0 ? QStringLiteral("SEEK QUEUED")
                              : QStringLiteral("BARS \u00b7 click to seek"));
    if (loop_.valid())
    {
        const QRect r(xAt(loop_.start), loopGeometry().top() + 2, qMax(2, xAt(loop_.end) - xAt(loop_.start)),
                      loopGeometry().height() - 4);
        p.fillRect(r, theme::withAlpha(theme::success, loopEnabled_ || punch_ ? 95 : 28));
        p.setPen(loopEnabled_ || punch_ ? theme::success : theme::textMuted);
        p.drawRect(r);
        const auto position = [&](qint64 f)
        {
            return barBeatLabel(closestBeat(f));
        };
        if (r.width() > 100)
            p.drawText(r, Qt::AlignCenter,
                       position(loop_.start) + QString::fromUtf8(" — ") + position(loop_.end));
    }
    else
    {
        p.setPen(theme::textMuted);
        p.drawText(loopGeometry(), Qt::AlignCenter,
                   punch_ ? QStringLiteral("Drag here to set punch IN / OUT")
                          : QStringLiteral("Drag here to set the loop passage"));
    }
    const double beatFrames = rate_ * 60.0 / bpm_ / pulses_;
    int previousGridX = -100;
    int previousLabelRight = header - 20;
    for (int beat = 0; beat < 4096; ++beat)
    {
        const auto frame = meterMap_ ? meterMap_->frameAtBeat(beat, rate_) : std::llround(beat * beatFrames);
        if (frame >= extent()) break;
        const int x = xAt(frame);
        const int barIndex = meterMap_ ? meterMap_->barAtBeat(beat) : beat / beats_;
        const bool bar = meterMap_ ? meterMap_->beatAtBar(barIndex) == beat : beat % beats_ == 0;
        if (!bar && x - previousGridX < 5)
            continue;
        p.setPen(theme::withAlpha(bar ? theme::gridBar : theme::gridBeat, bar ? 95 : 35));
        p.drawLine(x, rulerGeometry().top(), x, rulerGeometry().bottom());
        previousGridX = x;
        if (!bar) continue;
        const auto label = QString::number(barIndex + 1);
        const int labelWidth = p.fontMetrics().horizontalAdvance(label);
        if (x - labelWidth / 2 > previousLabelRight + 8)
        {
            p.setPen(theme::text);
            p.drawText(QRect(x - labelWidth / 2, rulerGeometry().top() + 16, labelWidth + 1, 20),
                       Qt::AlignCenter, label);
            previousLabelRight = x + labelWidth / 2;
        }
    }
    if (const auto marker = playheadGeometry(); marker.isValid())
    {
        p.setPen(QPen(theme::playhead, 2));
        p.drawLine(marker.center().x(), rulerGeometry().top(), marker.center().x(), rulerGeometry().bottom());
    }
    if (queuedMs_ >= 0)
    {
        p.setPen(QPen(theme::warning, 2, Qt::DashLine));
        p.drawLine(xAt(queuedMs_ * rate_ / 1000), rulerGeometry().top(), xAt(queuedMs_ * rate_ / 1000), rulerGeometry().bottom());
    }
    p.restore();
}
void TrackTimelineWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::editorBg);
    p.setRenderHint(QPainter::Antialiasing);
    QFont uiFont(QStringLiteral("Bahnschrift"));
    uiFont.setPixelSize(13);
    p.setFont(uiFont);
    p.save();
    p.setClipRect(QRect(0, headerOffset() + contentTop(), width(), height()));
    for (const auto& row : rows_)
    {
        const bool selected = selectedTracks_.contains(laneViews()[row.root].lane.id);
        p.setPen(QPen(selected ? theme::withAlpha(theme::nebulaPurple, 145) : theme::border));
        p.setBrush(selected ? QColor(27, 21, 31) : theme::panelBg);
        p.drawRoundedRect(QRect(6, row.area.top() + 6, header - 12, row.area.height() - 12), 7, 7);
        p.setPen(theme::border);
        p.setBrush(selected ? QColor(11, 13, 17) : theme::editorBg);
        p.drawRoundedRect(QRect(header - 1, row.area.top() + 6, width() - header - 5, row.area.height() - 12),
                          7, 7);
        if (selected && row.take < 0)
            p.fillRect(QRect(7, row.area.top() + 18, 3, row.area.height() - 36), theme::playhead);
    }
    const double beatFrames = rate_ * 60.0 / bpm_ / pulses_;
    int previousGridX = -100;
    int previousLabelRight = header - 20;
    for (int beat = 0; beat < 4096; ++beat)
    {
        const auto frame = meterMap_ ? meterMap_->frameAtBeat(beat, rate_) : std::llround(beat * beatFrames);
        if (frame >= extent()) break;
        const int x = xAt(frame);
        const int barIndex = meterMap_ ? meterMap_->barAtBeat(beat) : beat / beats_;
        if (x - previousGridX < 5)
            continue;
        const bool bar = meterMap_ ? meterMap_->beatAtBar(barIndex) == beat : beat % beats_ == 0;
        p.setPen(theme::withAlpha(bar ? theme::gridBar : theme::gridBeat, bar ? 95 : 35));
        p.drawLine(x, rulerGeometry().top(), x, height() - footerHeight);
        const auto label = bar ? QString::number(barIndex + 1)
                               : barBeatLabel(beat);
        const int labelWidth = p.fontMetrics().horizontalAdvance(label);
        if (x - labelWidth / 2 > previousLabelRight + 8)
        {
            p.setPen(theme::text);
            p.drawText(QRect(x - labelWidth / 2, rulerGeometry().top() + 16, labelWidth + 1, 20),
                       Qt::AlignCenter, label);
            previousLabelRight = x + labelWidth / 2;
        }
        previousGridX = x;
    }
    for (const auto& row : rows_)
    {
        const auto& root = laneViews()[row.root].lane;
        p.setFont(uiFont);
        p.setPen(theme::textStrong);
        if (row.take >= 0)
        {
            const auto& take = laneViews()[row.take].lane;
            if (take.itemKind == TrackItemKind::Layer)
                p.drawText(QRect(take.parentTakeNumber > 0 ? 42 : 24, row.area.top(), header - 106, row.area.height()), Qt::AlignVCenter,
                           take.parentTakeNumber > 0 ? QStringLiteral("Layer %1 \u00b7 Take %2").arg(take.takeNumber).arg(take.parentTakeNumber)
                                                     : QStringLiteral("Layer %1").arg(take.takeNumber));
            else
            {
                p.drawText(QRect(24, row.area.top() + 10, header - 184, 24), Qt::AlignVCenter,
                           QStringLiteral("Take %1").arg(take.takeNumber));
                p.setPen(theme::textMuted);
                p.drawText(QRect(24, row.area.top() + 34, header - 184, 24), Qt::AlignVCenter,
                           tool_ == Tool::Comp ? QStringLiteral("Drag waveform to comp")
                                               : QStringLiteral("Use Take to switch"));
            }
            for (int i = 0; i < laneViews().size(); ++i)
                if (takeGeometry(i).isValid() && takeGeometry(i).top() == takeGeometry(row.take).top())
                    drawWave(p, i, takeGeometry(i), laneViews()[i].lane.itemKind == TrackItemKind::Take);
            if (take.itemKind == TrackItemKind::Take && take.takeNumber > 0)
                for (int i = 0; i < laneViews().size(); ++i)
                {
                    const auto& layer = laneViews()[i].lane;
                    if (layer.itemKind == TrackItemKind::Layer && layer.trackId == take.trackId && layer.parentTakeNumber == take.takeNumber)
                    {
                        const auto shown = displayedLane(i);
                        const QRect summary(xAt(shown.startFrame), row.area.top() + 4,
                            qMax(2, xAt(TrackEditController::endFrame(shown)) - xAt(shown.startFrame)), row.area.height() - 8);
                        drawWave(p, i, summary, true, false);
                    }
                }
            for (const auto& view : laneViews())
            {
                const auto& clip = view.lane;
                if (clip.itemKind == TrackItemKind::Take || clip.itemKind == TrackItemKind::Layer ||
                    TrackEditController::ownerId(clip) != take.trackId || clip.assetHash != take.assetHash)
                    continue;
                const auto first =
                    qMax(TrackEditController::sourceStart(clip), TrackEditController::sourceStart(take));
                const auto last = qMin(TrackEditController::sourceStart(clip) +
                                           TrackEditController::endFrame(clip) - clip.startFrame,
                                       TrackEditController::sourceStart(take) +
                                           TrackEditController::endFrame(take) - take.startFrame);
                if (last <= first)
                    continue;
                const auto start = take.startFrame + first - TrackEditController::sourceStart(take);
                const auto end = start + last - first;
                const QRect used(xAt(start), row.area.top() + 4, qMax(1, xAt(end) - xAt(start)),
                                 row.area.height() - 8);
                p.fillRect(used, theme::withAlpha(theme::success, 30));
                p.fillRect(QRect(used.left(), used.top(), used.width(), 3), theme::success);
            }
        }
        else
        {
            QFont nameFont(QStringLiteral("Georgia"));
            nameFont.setPointSizeF(14);
            p.setFont(nameFont);
            p.drawText(QRect(18, row.area.top() + 13, 190, 30), Qt::AlignVCenter,
                       p.fontMetrics().elidedText(root.name, Qt::ElideRight, 190));
            p.setFont(uiFont);
            const QColor sourceColor = laneOriginColor(root);
            p.setPen(Qt::NoPen);
            p.setBrush(sourceColor);
            p.drawEllipse(QPointF(22, row.area.top() + 54), 3, 3);
            p.setPen(theme::textMuted);
            int activeLayers = 0;
            for (const auto& view : laneViews())
                if (view.lane.itemKind == TrackItemKind::Layer && view.lane.trackId == root.id &&
                    (view.lane.parentTakeNumber == 0 || view.lane.parentTakeNumber == qMax(1, root.takeNumber))) ++activeLayers;
            const auto origin = !remote_.value(root.id).isEmpty() ? remote_.value(root.id)
                : root.assetHash.isEmpty() && activeLayers > 0 ? QStringLiteral("Overdub mix \u00b7 %1 layers").arg(activeLayers)
                                                              : laneOriginText(root);
            p.drawText(QRect(32, row.area.top() + 44, header - 52, 20), Qt::AlignVCenter,
                       p.fontMetrics().elidedText(origin, Qt::ElideRight, header - 52));
            const auto control = [&](HeaderAction action, const QString& label, bool active, QColor color)
            {
                const auto box = headerActionGeometry(row.root, action);
                const bool enabled = !protected_ && !laneViews()[row.root].transfer.pending();
                p.setPen(active && enabled ? color : theme::border);
                p.setBrush(active ? theme::withAlpha(color, enabled ? 36 : 12) : theme::buttonBg);
                p.drawRoundedRect(box, 5, 5);
                p.setPen(!enabled ? theme::borderStrong : active ? color : theme::text);
                if (action == HeaderAction::Menu)
                {
                    p.setBrush(enabled ? theme::textStrong : theme::textMuted);
                    p.setPen(Qt::NoPen);
                    for (int offset : {-7, 0, 7})
                        p.drawEllipse(QPointF(box.center().x() + offset, box.center().y()), 2, 2);
                }
                else if (action == HeaderAction::Rename || action == HeaderAction::Delete)
                {
                    p.save();
                    p.setPen(QPen(enabled ? (action == HeaderAction::Delete ? theme::danger : theme::text)
                                          : theme::textMuted,
                                  1.8, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                    p.setBrush(Qt::NoBrush);
                    p.translate(box.topLeft());
                    if (action == HeaderAction::Rename)
                    {
                        p.drawPolygon(QPolygonF{{7, 17}, {17, 7}, {21, 11}, {11, 21}, {6, 22}});
                        p.drawLine(15, 9, 19, 13);
                    }
                    else
                    {
                        p.drawRoundedRect(QRectF(8, 10, 12, 12), 1, 1);
                        p.drawLine(6, 7, 22, 7);
                        p.drawLine(11, 4, 17, 4);
                        p.drawLine(12, 13, 12, 18);
                        p.drawLine(16, 13, 16, 18);
                    }
                    p.restore();
                }
                else
                    p.drawText(box, Qt::AlignCenter, label);
            };
            control(HeaderAction::Arm, QStringLiteral("ARM"), armed_ == row.root, theme::record);
            control(HeaderAction::Mute, QStringLiteral("M"), root.muted, theme::warning);
            control(HeaderAction::Solo, QStringLiteral("S"), root.solo, theme::accent);
            const auto contents = trackContents(row.root);
            const int layers = contents.layers;
            if (contents.expandable())
                control(HeaderAction::Takes,
                        QStringLiteral("%1 %2")
                            .arg(expanded_.contains(root.id) ? QStringLiteral("\u25be") : QStringLiteral("\u25b8"),
                                 takeListText(row.root)),
                        expanded_.contains(root.id), theme::nebulaPurple);
            control(HeaderAction::Rename, {}, false, theme::text);
            control(HeaderAction::Delete, {}, false, theme::danger);
            control(HeaderAction::Menu, QStringLiteral("\u22ef"), false, theme::textMuted);
            bool hasAudio = false;
            for (int i = 0; i < laneViews().size(); ++i)
                if (laneViews()[i].lane.itemKind != TrackItemKind::Take && rootFor(i) == row.root &&
                    (laneViews()[i].lane.itemKind != TrackItemKind::Layer || laneViews()[i].lane.parentTakeNumber == 0 ||
                     laneViews()[i].lane.parentTakeNumber == qMax(1, root.takeNumber)) &&
                    !laneViews()[i].lane.assetHash.isEmpty())
                {
                    hasAudio = true;
                    if (laneViews()[i].lane.itemKind == TrackItemKind::Layer)
                    {
                        const auto& layer = laneViews()[i].lane;
                        drawWave(p, i, {xAt(layer.startFrame), row.area.top() + 24,
                            qMax(2, xAt(TrackEditController::endFrame(layer)) - xAt(layer.startFrame)), row.area.height() - 40}, false, false);
                    }
                    else drawWave(p, i, clipGeometry(i), false);
                }
            if (!hasAudio)
            {
                const QRect hint(header + 18, row.area.top() + 24, width() - header - 36,
                                 row.area.height() - 40);
                p.setPen(theme::textMuted);
                p.drawText(hint, Qt::AlignCenter,
                           p.fontMetrics().elidedText(
                               (layers > 0 ? QStringLiteral("Overdub mix \u00b7 %1 layers").arg(layers)
                                           : QStringLiteral("Import audio or arm this track to record")),
                               Qt::ElideRight, hint.width()));
            }
        }
    }
    if (gesture_.kind == Drag::Comp && gesture_.range.valid())
    {
        const auto& source = gesture_.original;
        const int root = rootFor(gesture_.item);
        for (int i = 0; i < laneViews().size(); ++i)
        {
            const auto& take = laneViews()[i].lane;
            if (take.itemKind != TrackItemKind::Take || take.trackId != source.trackId ||
                (source.takeNumber > 0 ? take.takeNumber != source.takeNumber : take.id != source.id))
                continue;
            const auto actual = takeGeometry(i);
            const int left = xAt(qMax(gesture_.range.start, take.startFrame));
            const int right = xAt(qMin(gesture_.range.end, TrackEditController::endFrame(take)));
            if (right <= left)
                continue;
            p.fillRect(QRect(left, actual.top(), right - left, actual.height()),
                       theme::withAlpha(theme::accent, 65));
            for (const auto& row : rows_)
                if (row.root == root && row.take < 0)
                {
                    const QRect destination(left, row.area.top() + 24, right - left, row.area.height() - 40);
                    const QRect full(actual.left(), destination.top(), actual.width(), destination.height());
                    p.save();
                    p.setClipRect(destination);
                    p.fillRect(destination, theme::panelBg);
                    drawWave(p, i, full, true);
                    p.fillRect(destination, theme::withAlpha(theme::accent, 45));
                    p.restore();
                }
        }
    }
    if (gesture_.kind == Drag::Move && gesture_.range.valid())
    {
        const auto preview = [&](QRect rect)
        {
            p.fillRect(rect, theme::withAlpha(theme::accent, 70));
            p.setPen(QPen(theme::accent, 2, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRect(rect);
        };
        if (gesture_.original.itemKind == TrackItemKind::Take || gesture_.original.itemKind == TrackItemKind::Layer)
        {
            for (int i = 0; i < laneViews().size(); ++i)
            {
                const auto& lane = laneViews()[i].lane;
                const bool chosen = lane.id == gesture_.original.id ||
                    (gesture_.original.itemKind == TrackItemKind::Take && lane.itemKind == TrackItemKind::Take &&
                     lane.trackId == gesture_.original.trackId && gesture_.original.takeNumber > 0 && lane.takeNumber == gesture_.original.takeNumber);
                if (chosen && !lane.assetHash.isEmpty()) preview(takeGeometry(i));
            }
        }
        else if (multiSelection_ && selectedTracks_.size() > 1)
        {
            const auto delta = gesture_.range.start - gesture_.original.startFrame;
            for (int i = 0; i < laneViews().size(); ++i)
            {
                const auto& lane = laneViews()[i].lane;
                if (lane.itemKind != TrackItemKind::Take && !lane.assetHash.isEmpty() &&
                    selectedTracks_.contains(TrackEditController::ownerId(lane)))
                    preview(
                        clipGeometry(i).translated(xAt(lane.startFrame + delta) - xAt(lane.startFrame), 0));
            }
        }
        else
            for (const auto& row : rows_)
                if (row.take < 0 && row.root == gesture_.target)
                    preview({xAt(gesture_.range.start), row.area.top() + 24,
                             qMax(2, xAt(gesture_.range.end) - xAt(gesture_.range.start)),
                             row.area.height() - 40});
    }
    const auto punchRange = loopRange();
    if (punch_ && !recording_.active)
        for (const auto& row : rows_)
            if (row.take < 0 && row.root == armed_)
            {
                const QRect destination(xAt(punchRange.start), row.area.top() + 24,
                                        qMax(2, xAt(punchRange.end) - xAt(punchRange.start)),
                                        row.area.height() - 40);
                p.setPen(QPen(theme::record, 1.5, Qt::DashLine));
                p.setBrush(theme::withAlpha(theme::record, 28));
                p.drawRoundedRect(destination.adjusted(1, 1, -1, -1), 5, 5);
                p.setPen(theme::record);
                const auto barBeat = [this](qint64 frame)
                {
                    return barBeatLabel(closestBeat(frame));
                };
                p.drawText(destination.adjusted(10, 6, -10, -6), Qt::AlignTop | Qt::AlignLeft,
                           QStringLiteral("PUNCH IN %1  \u2192  OUT %2")
                               .arg(barBeat(punchRange.start), barBeat(punchRange.end)));
            }
    drawLiveRecording(p);
    if (const auto marker = playheadGeometry(); marker.isValid())
    {
        p.setPen(QPen(theme::playhead, 2));
        const int x = marker.center().x();
        p.drawLine(x, rulerGeometry().top(), x, height() - footerHeight);
    }
    if (queuedMs_ >= 0)
    {
        p.setPen(QPen(theme::warning, 2, Qt::DashLine));
        const int x = xAt(queuedMs_ * rate_ / 1000);
        p.drawLine(x, rulerGeometry().top(), x, height() - footerHeight);
    }
    p.fillRect(QRect(0, height() - footerHeight, width(), footerHeight), theme::panelBg);
    const auto footerButton = [&](const QRect& box, const QString& label, QColor color)
    {
        p.setPen(protected_ ? theme::border : theme::withAlpha(color, 150));
        p.setBrush(theme::withAlpha(color, protected_ ? 5 : 12));
        p.drawRoundedRect(box, 6, 6);
        p.setPen(protected_ ? theme::textMuted : color);
        p.drawText(box, Qt::AlignCenter, label);
    };
    footerButton({12, height() - footerHeight + 8, 94, 34}, QStringLiteral("+ Track"), theme::nebulaBlue);
    footerButton({114, height() - footerHeight + 8, header - 126, 34}, QStringLiteral("+ Import WAV"),
                 theme::accent);
    p.setFont(uiFont);
    p.setPen(theme::textMuted);
    const QRect tip(header + 10, height() - footerHeight, width() - header - 22, footerHeight);
    p.drawText(tip, Qt::AlignVCenter,
               p.fontMetrics().elidedText(
                   protected_ ? QStringLiteral("Editing and seeking protected while recording")
                              : QStringLiteral("%1-click: select tracks \u00b7 %1+Wheel: zoom \u00b7 Alt: "
                                               "bypass snap \u00b7 Esc: cancel").arg(primaryModifierLabel()),
                   Qt::ElideRight, tip.width()));
    p.restore();
    drawPinnedHeader(p);
}

void TrackTimelineWidget::commit(bool changed)
{
    if (changed)
    {
        if (onEdited)
            onEdited();
    }
    else if (editor_ && !editor_->error().isEmpty())
        QToolTip::showText(mapToGlobal(QPoint(header, toolbarHeight_)), editor_->error(), this);
    update();
}
void TrackTimelineWidget::action(const QString& name)
{
    if (name == "follow")
    {
        setFollowPlayhead(!follow_);
        return;
    }
    if (name == "fit" || name == "zoom-in" || name == "zoom-out")
    {
        auto* scroll = qobject_cast<QScrollArea*>(parentWidget() ? parentWidget()->parentWidget() : nullptr);
        const int viewport = scroll                                              ? scroll->viewport()->width()
                             : timelineZoomLevel() > 0 && zoomViewportWidth_ > 0 ? zoomViewportWidth_
                                                                                 : width();
        const int level = name == "fit" ? 0 : timelineZoomLevel() + (name == "zoom-in" ? 1 : -1);
        setTimelineZoomLevel(qBound(0, level, 6), viewport);
        return;
    }
    if (name == "record" && recordingActive_)
    {
        if (onRecord)
            onRecord();
        return;
    }
    if (protected_ || !editor_)
        return;
    if (name == "select" || name == "split" || name == "comp")
    {
        tool_ = name == "select" ? Tool::Select : name == "split" ? Tool::Split : Tool::Comp;
        for (int i = 0; i < tools_.size(); ++i)
            tools_[i]->setChecked(i == static_cast<int>(tool_));
        setCursor(tool_ == Tool::Select ? Qt::ArrowCursor : Qt::CrossCursor);
        return;
    }
    if (name == "undo")
    {
        commit(editor_->undo());
        return;
    }
    if (name == "redo")
    {
        commit(editor_->redo());
        return;
    }
    if (name == "punch")
    {
        setPunchEnabled(!punch_);
        return;
    }
    if (name == "record")
    {
        if (!recordActionAvailable() || !validateRecordingRange())
            return;
        if (onRecord)
            onRecord();
        return;
    }
    if (name == "record-settings")
    {
        if (onRecordingSettings)
            onRecordingSettings();
        return;
    }
    if (name == "export")
    {
        if (onExport)
            onExport();
        return;
    }
    if (name == "share-now")
    {
        if (sharingAvailable_ && onForceSync)
            onForceSync();
        return;
    }
    if (name == "timeline")
    {
        commit(editor_->duplicateTimeline(bank_, extent()));
        return;
    }
    if (multiSelection_ && selectedTracks_.isEmpty())
        return;
    if (selected_ < 0 || selected_ >= laneViews().size() || laneViews()[selected_].transfer.pending())
        return;
    if (multiSelection_ && !selectedTracks_.isEmpty() &&
        (name == "copy" || name == "duplicate" || name == "delete"))
    {
        for (const auto& view : laneViews())
            if (selectedTracks_.contains(TrackEditController::ownerId(view.lane)) && view.transfer.pending())
                return;
        if (name == "copy")
            editor_->copyTracks(bank_, selectedTracks_);
        else
            commit(editor_->editTracks(bank_, selectedTracks_,
                                       name == "delete" ? TrackEditController::GroupEdit::RemoveWavs
                                                        : TrackEditController::GroupEdit::Duplicate));
        return;
    }
    if (name == "copy")
    {
        editor_->copy(bank_, selected_,
                      selection_.valid() ? std::optional<TrackFrameRange>(selection_) : std::nullopt);
        return;
    }
    if (name == "paste")
    {
        commit(editor_->paste(bank_, rootFor(selected_), qMax<qint64>(0, playheadMs_) * rate_ / 1000));
        return;
    }
    if (name == "duplicate")
    {
        if (selection_.valid())
        {
            editor_->copy(bank_, selected_, selection_);
            commit(editor_->paste(bank_, rootFor(selected_), selection_.end));
        }
        else
            commit(editor_->duplicate(bank_, selected_));
        return;
    }
    if (name == "delete")
    {
        removeWav(selected_, selectedRemovalScope_);
        return;
    }
}
void TrackTimelineWidget::mousePressEvent(QMouseEvent* e)
{
    setFocus();
    const auto pos = e->position().toPoint();
    if (e->button() == Qt::RightButton)
    {
        if (loopGeometry().contains(pos) && !protected_)
        {
            QMenu loopMenu(this);
            auto* selected = loopMenu.addAction(QStringLiteral("Set loop from selected tracks"));
            selected->setEnabled(selection_.valid());
            auto* whole = loopMenu.addAction(QStringLiteral("Set loop to whole timeline"));
            auto* clear = loopMenu.addAction(QStringLiteral("Clear loop passage"));
            auto* chosen = loopMenu.exec(e->globalPosition().toPoint());
            if (protected_)
                return;
            if (chosen == clear)
            {
                loop_ = {};
                setPunchEnabled(false);
                if (onClearLoop)
                    onClearLoop();
            }
            else if (chosen == selected || chosen == whole)
            {
                loop_ = chosen == selected ? selection_ : TrackFrameRange{0, extent()};
                if (onLoopRange)
                    onLoopRange(loop_);
            }
            update();
            return;
        }
        const int r = rowAt(pos.y());
        if (r < 0) return;
        int item = rows_[r].take >= 0 ? rows_[r].take : rows_[r].root;
        auto scope = rows_[r].take < 0 ? TrackEditController::WavRemovalScope::Track :
            laneViews()[item].lane.itemKind == TrackItemKind::Take ? TrackEditController::WavRemovalScope::Take :
                TrackEditController::WavRemovalScope::Item;
        if (pos.x() >= header)
            for (int i = laneViews().size() - 1; i >= 0; --i)
                if (!laneViews()[i].lane.assetHash.isEmpty() && clipGeometry(i).contains(pos))
                {
                    item = i;
                    scope = TrackEditController::WavRemovalScope::Item;
                    break;
                }
        menu(item, e->globalPosition().toPoint(), scope);
        return;
    }
    if (e->button() != Qt::LeftButton || protected_)
        return;
    if (pos.y() > height() - footerHeight)
    {
        if (pos.x() < 105)
        {
            if (onAddLane)
                onAddLane();
        }
        else if (pos.x() < header && onAddWav)
            onAddWav();
        return;
    }
    if (rulerGeometry().contains(pos))
    {
        selection_ = {};
        if (onSeek)
            onSeek(snapSeekFrame(frameAt(pos.x(), false)));
        return;
    }
    gesture_ = {};
    gesture_.origin = pos;
    gesture_.frame = frameAt(pos.x(), true);
    gesture_.currentFrame = gesture_.frame;
    gesture_.extent = extent();
    gesture_.range = loop_;
    if (loopGeometry().contains(pos))
    {
        const int left = xAt(loop_.start), right = xAt(loop_.end);
        gesture_.kind = !loop_.valid()                      ? Drag::LoopNew
                        : std::abs(pos.x() - left) < 9      ? Drag::LoopLeft
                        : std::abs(pos.x() - right) < 9     ? Drag::LoopRight
                        : pos.x() > left && pos.x() < right ? Drag::LoopMove
                                                            : Drag::LoopNew;
        return;
    }
    const int row = rowAt(pos.y());
    if (row < 0)
    {
        gesture_ = {};
        return;
    }
    const auto r = rows_[row];
    if (laneViews()[r.root].transfer.pending() || (r.take >= 0 && laneViews()[r.take].transfer.pending()))
    {
        gesture_ = {};
        return;
    }
    if (e->modifiers() & Qt::ControlModifier)
    {
        selectTrack(r.root, true, TrackEditController::WavRemovalScope::Track);
        gesture_ = {};
        if (onSelected)
            onSelected(selected_);
        update();
        return;
    }
    if (pos.x() < header)
    {
        const int target = r.take >= 0 ? r.take : r.root;
        selectTrack(target, false, r.take < 0 ? TrackEditController::WavRemovalScope::Track :
            laneViews()[target].lane.itemKind == TrackItemKind::Take ? TrackEditController::WavRemovalScope::Take :
                TrackEditController::WavRemovalScope::Item);
        if (onSelected)
            onSelected(selected_);
        if (r.take < 0)
        {
            if (headerActionGeometry(r.root, HeaderAction::Arm).contains(pos))
            {
                if (onArm)
                    onArm(r.root);
            }
            else if (headerActionGeometry(r.root, HeaderAction::Mute).contains(pos))
            {
                if (onMute)
                    onMute(r.root);
            }
            else if (headerActionGeometry(r.root, HeaderAction::Solo).contains(pos))
            {
                if (onSolo)
                    onSolo(r.root);
            }
            else if (headerActionGeometry(r.root, HeaderAction::Takes).contains(pos))
            {
                toggleTakes(r.root);
            }
            else if (headerActionGeometry(r.root, HeaderAction::Rename).contains(pos))
            {
                if (onRename)
                    onRename(r.root);
            }
            else if (headerActionGeometry(r.root, HeaderAction::Delete).contains(pos))
            {
                if (onRemove)
                    onRemove(r.root);
                else
                    requestRemoveTrack(r.root);
            }
            else if (headerActionGeometry(r.root, HeaderAction::Menu).contains(pos))
                menu(r.root, e->globalPosition().toPoint(), TrackEditController::WavRemovalScope::Track);
        }
        update();
        return;
    }
    if (r.take >= 0 && laneViews()[r.take].lane.itemKind == TrackItemKind::Take)
    {
        int source = r.take;
        bool hitPart = false;
        for (int i = 0; i < laneViews().size(); ++i)
            if (laneViews()[i].lane.itemKind == TrackItemKind::Take && takeGeometry(i).contains(pos))
            {
                source = i;
                hitPart = true;
            }
        selectTrack(source, false, hitPart ? TrackEditController::WavRemovalScope::Item : TrackEditController::WavRemovalScope::Take);
        if (onSelected) onSelected(selected_);
        if (tool_ != Tool::Comp)
        {
            if (tool_ == Tool::Select && takeReady(source))
            {
                gesture_.item = source; gesture_.original = laneViews()[source].lane;
                gesture_.target = r.root; gesture_.targetId = laneViews()[r.root].lane.id;
                gesture_.kind = Drag::Move;
                gesture_.range = {gesture_.original.startFrame, TrackEditController::endFrame(gesture_.original)};
            }
            else gesture_ = {};
            update();
            return;
        }
        gesture_.item = source;
        gesture_.original = laneViews()[gesture_.item].lane;
        gesture_.kind = Drag::Comp;
        gesture_.range = {gesture_.frame, gesture_.frame + 1};
        return;
    }
    for (int i = laneViews().size() - 1; i >= 0; --i)
    {
        const auto& lane = laneViews()[i].lane;
        if (lane.itemKind == TrackItemKind::Take || lane.assetHash.isEmpty() ||
            !clipGeometry(i).contains(pos))
            continue;
        if (!multiSelection_ || !selectedTracks_.contains(laneViews()[r.root].lane.id))
            selectTrack(i, false);
        selected_ = i;
        if (onSelected)
            onSelected(i);
        selection_ = {};
        if (laneViews()[i].transfer.pending())
            return;
        if (tool_ == Tool::Comp)
        {
            gesture_ = {};
            return;
        }
        if (tool_ == Tool::Split)
        {
            gesture_ = {};
            commit(editor_ && editor_->split(bank_, i, frameAt(pos.x(), true)));
            return;
        }
        if (multiSelection_)
            for (const auto& view : laneViews())
                if (selectedTracks_.contains(TrackEditController::ownerId(view.lane)) &&
                    view.transfer.pending())
                {
                    gesture_ = {};
                    return;
                }
        gesture_.item = i;
        gesture_.target = r.root;
        gesture_.targetId = laneViews()[r.root].lane.id;
        gesture_.original = lane;
        const auto rect = clipGeometry(i);
        gesture_.kind = clipDragAt(i, pos);
        update();
        return;
    }
    gesture_ = {};
    selectTrack(r.take >= 0 ? r.take : r.root, false, r.take < 0 ? TrackEditController::WavRemovalScope::Track :
        laneViews()[r.take].lane.itemKind == TrackItemKind::Take ? TrackEditController::WavRemovalScope::Take :
            TrackEditController::WavRemovalScope::Item);
    if (onSelected) onSelected(selected_);
}
void TrackTimelineWidget::mouseMoveEvent(QMouseEvent* e)
{
    const auto pos = e->position().toPoint();
    if (gesture_.kind == Drag::None)
    {
        QString tip;
        QCursor nextCursor(tool_ == Tool::Select ? Qt::ArrowCursor : Qt::CrossCursor);
        if (!protected_ && tool_ == Tool::Select && pos.y() >= headerOffset() + contentTop())
            for (int i = laneViews().size() - 1; i >= 0; --i)
                if (laneViews()[i].lane.itemKind != TrackItemKind::Take &&
                    !laneViews()[i].lane.assetHash.isEmpty() && clipGeometry(i).contains(pos))
                {
                    const auto drag = clipDragAt(i, pos);
                    if (drag == Drag::Left || drag == Drag::Right)
                        nextCursor = trimCursor(drag == Drag::Left);
                    else if (drag == Drag::FadeIn || drag == Drag::FadeOut)
                    {
                        nextCursor = fadeCursor(drag == Drag::FadeIn);
                        tip = drag == Drag::FadeIn ? QStringLiteral("Fade in: drag horizontally")
                                                   : QStringLiteral("Fade out: drag horizontally");
                    }
                    else
                        nextCursor = Qt::OpenHandCursor;
                    break;
                }
        const auto currentCursor = cursor();
        if (currentCursor.shape() != nextCursor.shape() ||
            (nextCursor.shape() == Qt::BitmapCursor &&
             currentCursor.pixmap().cacheKey() != nextCursor.pixmap().cacheKey()))
            setCursor(nextCursor);
        const int row = rowAt(pos.y());
        if (row >= 0 && rows_[row].take < 0)
        {
            const int root = rows_[row].root;
            if (headerActionGeometry(root, HeaderAction::Rename).contains(pos))
                tip = QStringLiteral("Rename track");
            else if (headerActionGeometry(root, HeaderAction::Delete).contains(pos))
                tip = QStringLiteral("Delete track and its clips; preserve source WAVs");
            else if (headerActionGeometry(root, HeaderAction::Menu).contains(pos))
                tip = QStringLiteral("WAV options");
        }
        setToolTip(tip);
        if (tip.isEmpty())
            QToolTip::hideText();
        return;
    }
    const qint64 frame = frameAt(pos.x(), true), delta = frame - gesture_.frame;
    gesture_.currentFrame = frame;
    if (gesture_.kind == Drag::LoopLeft)
        loop_.start = qBound<qint64>(0, gesture_.range.start + delta, loop_.end - 1);
    else if (gesture_.kind == Drag::LoopRight)
        loop_.end = qBound<qint64>(loop_.start + 1, gesture_.range.end + delta, extent());
    else if (gesture_.kind == Drag::LoopMove)
    {
        const auto d = qBound<qint64>(-gesture_.range.start, delta, extent() - gesture_.range.end);
        loop_ = {gesture_.range.start + d, gesture_.range.end + d};
    }
    else if (gesture_.kind == Drag::LoopNew)
        loop_ = {qMin(frame, gesture_.frame), qMax(frame, gesture_.frame)};
    else if (gesture_.kind == Drag::Comp)
        gesture_.range = {qMin(frame, gesture_.frame), qMax(frame, gesture_.frame)};
    else
    {
        const auto& l = gesture_.original;
        const auto length = qMax<qint64>(1, TrackEditController::endFrame(l) - l.startFrame);
        const qint64 start = qMax<qint64>(0, l.startFrame + delta);
        gesture_.range = {start, start + length};
        const int row = rowAt(pos.y());
        if (row >= 0 && l.itemKind != TrackItemKind::Take && l.itemKind != TrackItemKind::Layer)
        {
            gesture_.target = rows_[row].root;
            gesture_.targetId = laneViews()[gesture_.target].lane.id;
        }
    }
    update();
}
void TrackTimelineWidget::mouseReleaseEvent(QMouseEvent* e)
{
    if (e->button() != Qt::LeftButton || gesture_.kind == Drag::None)
        return;
    gesture_.currentFrame = frameAt(e->position().toPoint().x(), true);
    const auto preview = gesture_.item >= 0 ? displayedLane(gesture_.item) : LooperLane{};
    const auto gesture = gesture_;
    const auto frame = gesture_.currentFrame;
    gesture_ = {};
    if (protected_ || !editor_)
    {
        update();
        return;
    }
    if (gesture.kind == Drag::LoopLeft || gesture.kind == Drag::LoopRight || gesture.kind == Drag::LoopMove ||
        gesture.kind == Drag::LoopNew)
    {
        if (loop_.valid() && onLoopRange)
            onLoopRange(loop_);
        update();
        return;
    }
    if (gesture.kind == Drag::Comp)
    {
        commit(editor_->comp(bank_, gesture.item, gesture.range));
        return;
    }
    if ((e->position().toPoint() - gesture.origin).manhattanLength() < 3)
    {
        update();
        return;
    }
    const auto& l = gesture.original;
    const auto delta = frame - gesture.frame;
    if (gesture.kind == Drag::Move && multiSelection_ && selectedTracks_.size() > 1)
        commit(editor_->editTracks(bank_, selectedTracks_, TrackEditController::GroupEdit::Move, delta));
    else if (gesture.kind == Drag::Move && l.itemKind == TrackItemKind::Take)
        commit(editor_->moveTake(bank_, gesture.item, delta));
    else if (gesture.kind == Drag::Move)
        commit(editor_->move(bank_, gesture.item, gesture.target, qMax<qint64>(0, l.startFrame + delta)));
    else if (gesture.kind == Drag::Left || gesture.kind == Drag::Right)
        commit(editor_->trim(bank_, gesture.item, preview.startFrame,
                             TrackEditController::sourceStart(preview), preview.loopEndFrame));
    else if (gesture.kind == Drag::FadeIn || gesture.kind == Drag::FadeOut)
        commit(editor_->setFades(bank_, gesture.item, preview.fadeInFrames, preview.fadeOutFrames));
}
void TrackTimelineWidget::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape)
    {
        if (gesture_.kind >= Drag::LoopLeft && gesture_.kind <= Drag::LoopNew)
            loop_ = gesture_.range;
        gesture_ = {};
        selection_ = {};
        cancelGainEdits();
        update();
        return;
    }
    if (e->matches(QKeySequence::Undo))
        action("undo");
    else if (e->matches(QKeySequence::Redo) ||
             (e->key() == Qt::Key_Z && e->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier)))
        action("redo");
    else if (e->matches(QKeySequence::Copy))
        action("copy");
    else if (e->matches(QKeySequence::Paste))
        action("paste");
    else if (e->key() == Qt::Key_D && e->modifiers() == (Qt::ControlModifier | Qt::ShiftModifier)) {
        if (!e->isAutoRepeat()) action("timeline");
    }
    else if (e->key() == Qt::Key_D && e->modifiers() == Qt::ControlModifier)
        action("duplicate");
    else if (e->key() == Qt::Key_Delete && !e->isAutoRepeat())
        action("delete");
    else if (e->key() == Qt::Key_V)
        action("select");
    else if (e->key() == Qt::Key_S)
        action("split");
    else if (e->key() == Qt::Key_C)
        action("comp");
    else if (e->key() == Qt::Key_F)
        action("follow");
    else
        LooperLaneStackWidget::keyPressEvent(e);
}
void TrackTimelineWidget::dragEnterEvent(QDragEnterEvent* event)
{
    if (!protected_ && event->mimeData()->hasUrls() && event->mimeData()->urls().size() == 1 &&
        event->mimeData()->urls().first().isLocalFile())
        event->acceptProposedAction();
    else
        event->ignore();
}
void TrackTimelineWidget::dragMoveEvent(QDragMoveEvent* event)
{
    const int row = rowAt(event->position().toPoint().y());
    if (!protected_ && row >= 0 && event->mimeData()->hasUrls() && event->mimeData()->urls().size() == 1 &&
        event->mimeData()->urls().first().isLocalFile())
        event->acceptProposedAction();
    else
        event->ignore();
}
void TrackTimelineWidget::dropEvent(QDropEvent* event)
{
    const int row = rowAt(event->position().toPoint().y());
    if (protected_ || row < 0 || !event->mimeData()->hasUrls() || event->mimeData()->urls().size() != 1 ||
        !event->mimeData()->urls().first().isLocalFile() || !onWavDropped)
    {
        event->ignore();
        return;
    }
    const int item = rows_[row].root;
    if (laneViews()[item].transfer.pending())
    {
        event->ignore();
        return;
    }
    onWavDropped(item, event->mimeData()->urls().first().toLocalFile());
    event->acceptProposedAction();
}
bool TrackTimelineWidget::removalAvailable(int item, TrackEditController::WavRemovalScope scope) const
{
    if (protected_ || !editor_ || item < 0 || item >= laneViews().size()) return false;
    const auto& target = laneViews()[item].lane;
    for (const auto& view : laneViews())
    {
        const auto& lane = view.lane;
        const bool matches = scope == TrackEditController::WavRemovalScope::Track
            ? TrackEditController::ownerId(lane) == TrackEditController::ownerId(target)
            : scope == TrackEditController::WavRemovalScope::Take
                ? TrackEditController::takeOwnsItem(target, lane)
                : lane.id == target.id;
        if (matches && view.transfer.pending()) return false;
    }
    return true;
}
void TrackTimelineWidget::removeWav(int item, TrackEditController::WavRemovalScope scope)
{
    if (removalAvailable(item, scope)) commit(editor_->removeWav(bank_, item, scope));
}
void TrackTimelineWidget::requestRemoveWav(int item)
{
    if (item < 0 || item >= laneViews().size()) return;
    const auto kind = laneViews()[item].lane.itemKind;
    removeWav(item, kind == TrackItemKind::Track ? TrackEditController::WavRemovalScope::Track :
        kind == TrackItemKind::Take ? TrackEditController::WavRemovalScope::Take : TrackEditController::WavRemovalScope::Item);
}
void TrackTimelineWidget::menu(int item, const QPoint& point, TrackEditController::WavRemovalScope scope)
{
    if (protected_ || item < 0 || item >= laneViews().size() || laneViews()[item].transfer.pending())
        return;
    const auto id = laneViews()[item].lane.id;
    QMenu menu(this);
    auto* remove = menu.addAction(QStringLiteral("Remove WAV"));
    auto* analyze = menu.addAction(QStringLiteral("Analyze WAV"));
    auto* reveal = menu.addAction(QStringLiteral("Reveal WAV"));
    const bool hasWav = !laneViews()[item].lane.assetHash.isEmpty();
    analyze->setEnabled(hasWav);
    reveal->setEnabled(hasWav);
    bool removable = hasWav;
    if (scope == TrackEditController::WavRemovalScope::Track)
        for (const auto& view : laneViews())
            if (TrackEditController::ownerId(view.lane) == id && (view.lane.id != id || !view.lane.assetHash.isEmpty()))
                removable = true;
    remove->setEnabled(removable && removalAvailable(item, scope));
    auto* chosen = menu.exec(point);
    item = findId(id);
    if (item < 0 || protected_ || laneViews()[item].transfer.pending())
        return;
    if (!chosen) return;
    selectTrack(item, false, scope);
    if (onSelected)
        onSelected(item);
    if (chosen == remove)
        action("delete");
    else if (chosen == reveal && onRevealWav)
        onRevealWav(item);
    else if (chosen == analyze && onAnalyzeWav)
        onAnalyzeWav(item);
}
void TrackTimelineWidget::requestRemoveTrack(int item)
{
    const int root = rootFor(item);
    if (protected_ || root < 0 || laneViews()[root].transfer.pending() || !editor_)
        return;
    const auto id = laneViews()[root].lane.id;
    QMessageBox dialog(
        QMessageBox::Question, QStringLiteral("Remove track"),
        QStringLiteral("Remove this track and its clips? Source WAVs are preserved and Undo is available."),
        QMessageBox::Cancel, this);
    auto* remove = dialog.addButton(QStringLiteral("Remove track"), QMessageBox::DestructiveRole);
    jam2::gui::registerGuiControl(
        *remove, QStringLiteral("looper.lane-remove-dialog.accept"), QStringLiteral("looper.lane-remove"),
        jam2::gui::GuiControlAvailability::Modal, QStringLiteral("looper.lane-remove-dialog"));
    jam2::gui::registerGuiControl(
        *dialog.button(QMessageBox::Cancel), QStringLiteral("looper.lane-remove-dialog.cancel"),
        QStringLiteral("looper.lane-remove"), jam2::gui::GuiControlAvailability::Modal,
        QStringLiteral("looper.lane-remove-dialog"));
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.exec();
    const int current = findId(id);
    if (dialog.clickedButton() == remove && !protected_ && current >= 0)
        commit(editor_->removeTrack(bank_, current));
}
