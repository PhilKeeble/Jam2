#include "TrackTimelineWidget.hpp"
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QMenu>
#include <QMessageBox>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QToolTip>
#include <QInputDialog>
#include <QStyle>
#include <QApplication>
#include <QScrollBar>
#include <QPushButton>

namespace
{
constexpr int header = 264, top = 106, trackHeight = 94, takeHeight = 52;
QIcon editIcon(const QString& action)
{
    QPixmap bitmap(32, 32);
    bitmap.fill(Qt::transparent);
    QPainter p(&bitmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(theme::text, 1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.translate(6, 6);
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
        for (int y : {4, 10, 16})
            p.drawLine(2, y, 18, y);
        p.fillRect(QRect(7, 2, 6, 4), theme::accent);
        p.fillRect(QRect(2, 8, 5, 4), theme::accent);
        p.fillRect(QRect(13, 14, 5, 4), theme::accent);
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
        p.drawRect(QRectF(1, 5, 6, 10));
        p.drawRect(QRectF(12, 5, 6, 10));
        p.drawLine(7, 10, 12, 10);
        p.drawLine(9, 7, 12, 10);
        p.drawLine(9, 13, 12, 10);
    }
    else if (action == "delete")
    {
        p.drawRect(QRectF(2, 3, 16, 14));
        p.drawLine(7, 7, 13, 13);
        p.drawLine(13, 7, 7, 13);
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
        p.drawEllipse(QPointF(7, 10), 5, 5);
        p.setPen(QPen(theme::text, 1.7));
        p.drawLine(14, 13, 20, 13);
        p.drawLine(17, 10, 17, 16);
    }
    return QIcon(bitmap);
}
} // namespace

TrackTimelineWidget::TrackTimelineWidget(QWidget* parent) : LooperLaneStackWidget(parent)
{
    setObjectName(QStringLiteral("TrackTimeline"));
    setFocusPolicy(Qt::StrongFocus);
    toolbar_ = new QWidget(this);
    auto* layout = new QHBoxLayout(toolbar_);
    layout->setContentsMargins(6, 3, 6, 3);
    layout->setSpacing(3);
    const auto add = [&](const QString& text, const QString& tip, const QString& id, bool check = false)
    {
        auto* button = new QToolButton(toolbar_);
        button->setText(text);
        button->setIcon(editIcon(id));
        button->setIconSize({26, 26});
        button->setToolButtonStyle(Qt::ToolButtonIconOnly);
        button->setToolTip(tip);
        button->setAccessibleName(tip);
        button->setFixedSize(32, 30);
        button->setCheckable(check);
        button->setStyleSheet(
            QStringLiteral("QToolButton{background:#121b1d;border:1px solid "
                           "#354247;border-radius:3px;}QToolButton:hover{background:#1c282b;border-color:#"
                           "66d4cf;}QToolButton:checked{background:#193031;border:1px solid "
                           "#66d4cf;}QToolButton:disabled{background:#0b1011;border-color:#253033;}"));
        jam2::gui::registerGuiControl(*button, QStringLiteral("looper.edit.") + id,
                                      QStringLiteral("looper.clip-edit"),
                                      jam2::gui::GuiControlAvailability::StateGated);
        layout->addWidget(button);
        connect(button, &QToolButton::clicked, this, [this, id] { action(id); });
        return button;
    };
    undo_ = add(QString::fromUtf8("↶"), QStringLiteral("Undo · Ctrl+Z"), "undo");
    redo_ = add(QString::fromUtf8("↷"), QStringLiteral("Redo · Ctrl+Shift+Z"), "redo");
    layout->addSpacing(8);
    tools_.append(add(QString::fromUtf8("↖"),
                      QStringLiteral("Select / move · V · drag edges to trim, upper corners to fade"),
                      "select", true));
    tools_.append(
        add(QString::fromUtf8("✂"), QStringLiteral("Split · S · click a clip to split it"), "split", true));
    tools_.append(add(QString::fromUtf8("▯"), QStringLiteral("Range · R · drag a passage across tracks"),
                      "range", true));
    tools_.append(add(QString::fromUtf8("▤"), QStringLiteral("Comp · C · drag a passage in an expanded take"),
                      "comp", true));
    layout->addSpacing(8);
    add(QString::fromUtf8("⧉"), QStringLiteral("Copy selected clip or passage · Ctrl+C"), "copy");
    add(QString::fromUtf8("▣"), QStringLiteral("Paste at playhead on selected track · Ctrl+V"), "paste");
    add(QString::fromUtf8("⊞"), QStringLiteral("Duplicate clip or selected passage · Ctrl+D"), "duplicate");
    add(QString::fromUtf8("⇥"), QStringLiteral("Duplicate the entire timeline after its end"), "timeline");
    add(QString::fromUtf8("⌫"),
        QStringLiteral("Remove selected WAV only · Delete · keep track and source file"), "delete");
    layout->addSpacing(8);
    followButton_ = add(QString::fromUtf8("→|"), QStringLiteral("Follow playhead · F"), "follow", true);
    followButton_->setChecked(true);
    punchButton_ =
        add(QString::fromUtf8("[●]"),
            QStringLiteral("Punch recording · replace only the loop passage; preserve other audio and takes"),
            "punch", true);
    add(QString::fromUtf8("●+"), QStringLiteral("Record again as a new take on the selected track"),
        "record");
    layout->addStretch();
    tools_[0]->setChecked(true);
}

bool TrackTimelineWidget::invokeGuiVirtualControl(const QString& id, const QString& operation,
                                                  const QVariant& value, QString& error)
{
    const bool applied = LooperLaneStackWidget::invokeGuiVirtualControl(id, operation, value, error);
    if (applied && id.endsWith(QStringLiteral(".select")))
    {
        bool ok = false;
        const int item = id.section('.', 2, 2).toInt(&ok);
        if (ok)
        {
            selected_ = item;
            update();
        }
    }
    return applied;
}

void TrackTimelineWidget::setLanes(QVector<LaneView> lanes, int selected, int bank, int armed, int rate,
                                   qint64 frames, double bpm, int pulses, bool snap)
{
    const int previousHeight = height();
    if (gesture_.kind != Drag::None && (rate_ != rate || std::abs(bpm_ - bpm) > 0.0001 || pulses_ != pulses))
        gesture_ = {};
    if (bank_ != bank)
    {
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
    armed_ = armed;
    rate_ = qMax(1, rate);
    minimumFrames_ = qMax<qint64>(1, frames);
    bpm_ = qMax(1.0, bpm);
    pulses_ = qMax(1, pulses);
    snap_ = snap;
    rebuildRows();
    resize(width(), qMax(previousHeight, minimumHeight()));
    undo_->setEnabled(!protected_ && editor_ && !editor_->undoText().isEmpty());
    redo_->setEnabled(!protected_ && editor_ && !editor_->redoText().isEmpty());
    if (!gesture_.targetId.isEmpty())
        gesture_.target = findId(gesture_.targetId);
    if (editor_)
    {
        undo_->setToolTip(QStringLiteral("Undo %1 · Ctrl+Z").arg(editor_->undoText()));
        redo_->setToolTip(QStringLiteral("Redo %1 · Ctrl+Shift+Z").arg(editor_->redoText()));
    }
    update();
}
void TrackTimelineWidget::rebuildRows()
{
    rows_.clear();
    int y = top;
    for (int i = 0; i < laneViews().size(); ++i)
    {
        const auto& lane = laneViews()[i].lane;
        if (lane.itemKind != TrackItemKind::Track)
            continue;
        rows_.append({i, -1, {0, y, width(), trackHeight}});
        y += trackHeight;
        if (expanded_.contains(lane.id))
            for (int j = 0; j < laneViews().size(); ++j)
                if (laneViews()[j].lane.itemKind == TrackItemKind::Take &&
                    laneViews()[j].lane.trackId == lane.id)
                {
                    rows_.append({i, j, {0, y, width(), takeHeight}});
                    y += takeHeight;
                }
    }
    setMinimumHeight(y + 46);
    updateGeometry();
}
qint64 TrackTimelineWidget::extent() const
{
    if (gesture_.kind != Drag::None && gesture_.extent > 0)
        return gesture_.extent;
    qint64 end = qMax(minimumFrames_, liveEnd_);
    for (const auto& v : laneViews())
        if (v.lane.itemKind != TrackItemKind::Take)
            end = qMax(end, TrackEditController::endFrame(v.lane));
    return qMax<qint64>(1, end);
}
QRect TrackTimelineWidget::rulerGeometry() const
{
    return {header, 76, qMax(1, width() - header - 12), 30};
}
QRect TrackTimelineWidget::loopGeometry() const
{
    return {header, 42, qMax(1, width() - header - 12), 28};
}
qint64 TrackTimelineWidget::frameAt(int x, bool snap) const
{
    const auto r = rulerGeometry();
    qint64 frame = static_cast<qint64>(
        std::llround(qBound(0.0, (x - r.left()) / static_cast<double>(r.width()), 1.0) * extent()));
    if (snap && snap_ && !(QApplication::keyboardModifiers() & Qt::AltModifier))
    {
        const double beat = rate_ * 60.0 / bpm_ / pulses_;
        frame = static_cast<qint64>(std::llround(std::round(frame / beat) * beat));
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
        if (r.take == item)
        {
            const auto& lane = laneViews()[item].lane;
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
    const auto& lane = laneViews()[item].lane;
    if (lane.itemKind == TrackItemKind::Take)
        return takeGeometry(item);
    for (const auto& row : rows_)
        if (row.take < 0 && row.root == rootFor(item))
            return {xAt(lane.startFrame), row.area.top() + 25,
                    qMax(2, xAt(TrackEditController::endFrame(lane)) - xAt(lane.startFrame)),
                    row.area.height() - 34};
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
    if (follow_ && ms >= 0)
    {
        auto* area = qobject_cast<QScrollArea*>(parentWidget() ? parentWidget()->parentWidget() : nullptr);
        if (area)
        {
            auto* scroll = area->horizontalScrollBar();
            const int x = xAt(ms * rate_ / 1000);
            if (x > scroll->value() + area->viewport()->width() - 60)
                scroll->setValue(x - area->viewport()->width() + 90);
            else if (x < scroll->value() + 60)
                scroll->setValue(qMax(0, x - 90));
        }
    }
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
    for (auto* button : toolbar_->findChildren<QToolButton*>())
        button->setEnabled(!protect);
    followButton_->setEnabled(true);
    undo_->setEnabled(!protect && editor_ && !editor_->undoText().isEmpty());
    redo_->setEnabled(!protect && editor_ && !editor_->redoText().isEmpty());
    if (protect)
        gesture_ = {};
    update();
}
void TrackTimelineWidget::setWavTransferProgress(const QString& hash, qint64 r, qint64 t)
{
    LooperLaneStackWidget::setWavTransferProgress(hash, r, t);
    update();
}
void TrackTimelineWidget::setTimelineZoomLevel(int level, int viewport)
{
    LooperLaneStackWidget::setTimelineZoomLevel(level, viewport);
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
    if (onPunchChanged)
        onPunchChanged(enabled);
    update();
}
void TrackTimelineWidget::resizeEvent(QResizeEvent* event)
{
    LooperLaneStackWidget::resizeEvent(event);
    toolbar_->setGeometry(0, 0, width(), 38);
    rebuildRows();
}

void TrackTimelineWidget::drawWave(QPainter& p, int item, const QRect& rect, bool take)
{
    const auto& view = laneViews()[item];
    const auto& lane = view.lane;
    p.save();
    p.setClipRect(rect);
    p.setPen(QPen(selected_ == item ? theme::accent : theme::borderStrong, selected_ == item ? 2 : 1));
    p.setBrush(theme::withAlpha(take ? theme::nebulaPurple : theme::accent, take ? 28 : 43));
    p.drawRoundedRect(rect.adjusted(1, 1, -1, -1), 3, 3);
    p.setPen(theme::text);
    p.drawText(rect.adjusted(7, 2, -7, -2), Qt::AlignTop | Qt::AlignLeft,
               p.fontMetrics().elidedText(view.transfer.pending()
                                              ? QStringLiteral("Receiving WAV %1 / %2 bytes")
                                                    .arg(view.transfer.receivedBytes)
                                                    .arg(view.transfer.totalBytes)
                                              : lane.name,
                                          Qt::ElideRight, rect.width() - 14));
    const QRect wave = rect.adjusted(2, 17, -2, -3);
    p.setPen(theme::withAlpha(take ? theme::nebulaPurple : theme::accent, lane.muted ? 70 : 190));
    const qint64 first = TrackEditController::sourceStart(lane),
                 length = qMax<qint64>(1, TrackEditController::endFrame(lane) - lane.startFrame);
    for (int x = wave.left(); x <= wave.right(); ++x)
    {
        const double t = (x - wave.left()) / static_cast<double>(qMax(1, wave.width()));
        const double source = (first + t * length) / qMax<qint64>(1, view.sourceFrames);
        const size_t bin =
            static_cast<size_t>(qBound(0.0, source, 1.0) * (view.peaks.empty() ? 0 : view.peaks.size() - 1));
        const float peak = bin < view.peaks.size() ? qBound(0.0f, std::abs(view.peaks[bin]), 1.0f) : 0;
        const int h = static_cast<int>(peak * wave.height() / 2);
        p.drawLine(x, wave.center().y() - h, x, wave.center().y() + h);
    }
    if (!take)
    {
        p.setPen(theme::warning);
        const int in = static_cast<int>(lane.fadeInFrames / static_cast<double>(length) * rect.width()),
                  out = static_cast<int>(lane.fadeOutFrames / static_cast<double>(length) * rect.width());
        p.drawLine(rect.left(), rect.bottom(), rect.left() + in, rect.top());
        p.drawLine(rect.right() - out, rect.top(), rect.right(), rect.bottom());
        p.fillRect(QRect(rect.left() + 3, rect.top() + 3, 6, 6), theme::warning);
        p.fillRect(QRect(rect.right() - 9, rect.top() + 3, 6, 6), theme::warning);
    }
    p.restore();
}
void TrackTimelineWidget::paintEvent(QPaintEvent*)
{
    QPainter p(this);
    p.fillRect(rect(), theme::editorBg);
    p.setFont(QFont(QStringLiteral("Bahnschrift"), 9));
    p.fillRect(QRect(0, 38, width(), 68), theme::panelRaised);
    p.setPen(theme::textMuted);
    p.drawText(QRect(12, 42, header - 20, 28), Qt::AlignVCenter,
               punch_ ? QStringLiteral("LOOP / PUNCH RANGE") : QStringLiteral("LOOP RANGE"));
    p.drawText(QRect(12, 76, header - 20, 28), Qt::AlignVCenter,
               queuedMs_ >= 0 ? QStringLiteral("SEEK QUEUED · BEAT %1").arg(queuedBeat_)
                              : QStringLiteral("BARS / BEATS · click to seek"));
    if (loop_.valid())
    {
        const QRect r(xAt(loop_.start), 45, qMax(2, xAt(loop_.end) - xAt(loop_.start)), 22);
        p.fillRect(r, theme::withAlpha(theme::success, loopEnabled_ || punch_ ? 95 : 28));
        p.setPen(loopEnabled_ || punch_ ? theme::success : theme::textMuted);
        p.drawRect(r);
        const double beatLength = rate_ * 60.0 / bpm_ / pulses_;
        const auto position = [&](qint64 f)
        {
            const auto beat = static_cast<qint64>(std::llround(f / beatLength));
            return QStringLiteral("%1.%2").arg(beat / beats_ + 1).arg(beat % beats_ + 1);
        };
        if (r.width() > 100)
            p.drawText(r, Qt::AlignCenter,
                       position(loop_.start) + QString::fromUtf8(" — ") + position(loop_.end));
    }
    else
    {
        p.setPen(theme::textMuted);
        p.drawText(loopGeometry(), Qt::AlignCenter, QStringLiteral("Drag here to set the loop passage"));
    }
    const double beatFrames = rate_ * 60.0 / bpm_ / pulses_;
    int previousGridX = -100;
    int previousLabelRight = header - 20;
    for (int beat = 0; beat < 4096 && beat * beatFrames < extent(); ++beat)
    {
        const int x = xAt(static_cast<qint64>(std::llround(beat * beatFrames)));
        if (x - previousGridX < 5)
            continue;
        const bool bar = beat % beats_ == 0;
        p.setPen(theme::withAlpha(bar ? theme::gridBar : theme::gridBeat, bar ? 95 : 35));
        p.drawLine(x, 76, x, height() - 46);
        if (bar && x > previousLabelRight + 8)
        {
            p.setPen(theme::text);
            const auto label = QString::number(beat / beats_ + 1);
            p.drawText(x + 4, 96, label);
            previousLabelRight = x + 4 + p.fontMetrics().horizontalAdvance(label);
        }
        previousGridX = x;
    }
    for (const auto& row : rows_)
    {
        const auto& root = laneViews()[row.root].lane;
        p.fillRect(QRect(0, row.area.top(), header, row.area.height()), theme::panelBg);
        p.setPen(theme::border);
        p.drawLine(0, row.area.bottom(), width(), row.area.bottom());
        p.setPen(theme::textStrong);
        if (row.take >= 0)
        {
            const auto& take = laneViews()[row.take].lane;
            p.drawText(QRect(24, row.area.top(), header - 32, row.area.height()), Qt::AlignVCenter,
                       QStringLiteral("Take %1 · drag to comp").arg(take.takeNumber));
            drawWave(p, row.take, takeGeometry(row.take), true);
            for (const auto& view : laneViews())
            {
                const auto& clip = view.lane;
                if (clip.itemKind == TrackItemKind::Take ||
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
            p.drawText(QRect(10, row.area.top() + 5, header - 45, 22), Qt::AlignVCenter,
                       p.fontMetrics().elidedText(root.name, Qt::ElideRight, header - 48));
            for (int b = 0; b < 3; ++b)
            {
                const QRect box(10 + b * 36, row.area.top() + 31, 29, 25);
                p.setPen(theme::borderStrong);
                p.setBrush((b == 0 && armed_ == row.root) || (b == 1 && root.muted) || (b == 2 && root.solo)
                               ? theme::accent
                               : theme::buttonBg);
                p.drawRoundedRect(box, 3, 3);
                p.setPen(theme::textStrong);
                p.drawText(box, Qt::AlignCenter,
                           b == 0   ? QStringLiteral("R")
                           : b == 1 ? QStringLiteral("M")
                                    : QStringLiteral("S"));
            }
            p.setPen(theme::textMuted);
            int count = 0;
            for (const auto& v : laneViews())
                if (v.lane.itemKind == TrackItemKind::Take && v.lane.trackId == root.id)
                    ++count;
            p.drawText(QRect(120, row.area.top() + 31, header - 126, 25), Qt::AlignVCenter,
                       QStringLiteral("%1 %2 takes")
                           .arg(expanded_.contains(root.id) ? QString::fromUtf8("▾") : QString::fromUtf8("▸"))
                           .arg(count));
            p.drawText(QRect(10, row.area.top() + 62, header - 20, 22), Qt::AlignVCenter,
                       remote_.value(root.id).isEmpty()
                           ? QStringLiteral("%1 dB                 WAV / track ⋮").arg(root.gainDb, 0, 'f', 1)
                           : remote_.value(root.id));
            for (int i = 0; i < laneViews().size(); ++i)
                if (laneViews()[i].lane.itemKind != TrackItemKind::Take && rootFor(i) == row.root &&
                    !laneViews()[i].lane.assetHash.isEmpty())
                    drawWave(p, i, clipGeometry(i), false);
        }
    }
    if (selection_.valid())
    {
        p.fillRect(QRect(xAt(selection_.start), top, qMax(1, xAt(selection_.end) - xAt(selection_.start)),
                         height() - top - 46),
                   theme::withAlpha(theme::nebulaPurple, 42));
    }
    if ((gesture_.kind == Drag::Selection || gesture_.kind == Drag::Comp) && gesture_.range.valid())
    {
        p.fillRect(QRect(xAt(gesture_.range.start), top,
                         qMax(1, xAt(gesture_.range.end) - xAt(gesture_.range.start)), height() - top - 46),
                   theme::withAlpha(theme::accent, 40));
    }
    if (gesture_.kind == Drag::Move && gesture_.range.valid())
        for (const auto& row : rows_)
            if (row.take < 0 && row.root == gesture_.target)
            {
                const QRect preview(xAt(gesture_.range.start), row.area.top() + 25,
                                    qMax(2, xAt(gesture_.range.end) - xAt(gesture_.range.start)),
                                    row.area.height() - 34);
                p.fillRect(preview, theme::withAlpha(theme::accent, 70));
                p.setPen(QPen(theme::accent, 2, Qt::DashLine));
                p.drawRect(preview);
            }
    if (playheadMs_ >= 0)
    {
        p.setPen(QPen(theme::playhead, 2));
        const int x = xAt(playheadMs_ * rate_ / 1000);
        p.drawLine(x, 76, x, height() - 46);
    }
    if (queuedMs_ >= 0)
    {
        p.setPen(QPen(theme::warning, 2, Qt::DashLine));
        const int x = xAt(queuedMs_ * rate_ / 1000);
        p.drawLine(x, 76, x, height() - 46);
    }
    p.fillRect(QRect(0, height() - 44, width(), 44), theme::panelRaised);
    p.setPen(theme::accent);
    p.drawText(QRect(12, height() - 44, header - 20, 44), Qt::AlignVCenter,
               QStringLiteral("+ Track       + Import WAV"));
    p.setPen(theme::textMuted);
    p.drawText(QRect(header, height() - 44, width() - header - 12, 44), Qt::AlignVCenter,
               protected_ ? QStringLiteral("Editing and seeking protected while recording")
                          : QStringLiteral(
                                "Alt: bypass snap · Right-click: WAV / track actions · Esc: cancel drag"));
}

void TrackTimelineWidget::commit(bool changed)
{
    if (changed)
    {
        if (onEdited)
            onEdited();
    }
    else if (editor_ && !editor_->error().isEmpty())
        QToolTip::showText(mapToGlobal(QPoint(header, 38)), editor_->error(), this);
    update();
}
void TrackTimelineWidget::action(const QString& name)
{
    if (name == "follow")
    {
        setFollowPlayhead(!follow_);
        return;
    }
    if (protected_ || !editor_)
        return;
    if (name == "select" || name == "split" || name == "range" || name == "comp")
    {
        tool_ = name == "select"  ? Tool::Select
                : name == "split" ? Tool::Split
                : name == "range" ? Tool::Range
                                  : Tool::Comp;
        for (int i = 0; i < tools_.size(); ++i)
            tools_[i]->setChecked(i == static_cast<int>(tool_));
        setCursor(tool_ == Tool::Select  ? Qt::ArrowCursor
                  : tool_ == Tool::Range ? Qt::IBeamCursor
                                         : Qt::CrossCursor);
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
        const int root = rootFor(selected_);
        if (root >= 0 && !laneViews()[root].transfer.pending() && onRecordAgain)
            onRecordAgain(root);
        return;
    }
    if (name == "timeline")
    {
        commit(editor_->duplicateTimeline(bank_, extent()));
        return;
    }
    if (selected_ < 0 || selected_ >= laneViews().size() || laneViews()[selected_].transfer.pending())
        return;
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
        commit(editor_->removeClip(bank_, selected_));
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
            auto* selected = loopMenu.addAction(QStringLiteral("Set loop from selected passage"));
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
        int item = selected_;
        for (int i = 0; i < laneViews().size(); ++i)
            if (!laneViews()[i].lane.assetHash.isEmpty() && clipGeometry(i).contains(pos))
                item = i;
        const int r = rowAt(pos.y());
        if (pos.x() < header && r >= 0)
            item = rows_[r].root;
        if (item >= 0)
            menu(item, e->globalPosition().toPoint());
        return;
    }
    if (e->button() != Qt::LeftButton || protected_)
        return;
    if (pos.y() > height() - 44)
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
            onSeek(frameAt(pos.x(), false));
        return;
    }
    gesture_ = {};
    gesture_.origin = pos;
    gesture_.frame = frameAt(pos.x(), true);
    gesture_.extent = extent();
    gesture_.range = loop_;
    if (loopGeometry().contains(pos))
    {
        const int left = xAt(loop_.start), right = xAt(loop_.end);
        gesture_.kind = std::abs(pos.x() - left) < 9        ? Drag::LoopLeft
                        : std::abs(pos.x() - right) < 9     ? Drag::LoopRight
                        : pos.x() > left && pos.x() < right ? Drag::LoopMove
                                                            : Drag::LoopNew;
        return;
    }
    const int row = rowAt(pos.y());
    if (row < 0)
        return;
    const auto r = rows_[row];
    if (laneViews()[r.root].transfer.pending() || (r.take >= 0 && laneViews()[r.take].transfer.pending()))
    {
        gesture_ = {};
        return;
    }
    if (pos.x() < header)
    {
        selected_ = r.root;
        if (onSelected)
            onSelected(selected_);
        const int y = pos.y() - r.area.top();
        if (y >= 31 && y <= 56)
        {
            if (pos.x() < 43)
            {
                if (onArm)
                    onArm(r.root);
            }
            else if (pos.x() < 79)
            {
                if (onMute)
                    onMute(r.root);
            }
            else if (pos.x() < 115)
            {
                if (onSolo)
                    onSolo(r.root);
            }
            else
            {
                const auto id = laneViews()[r.root].lane.id;
                if (expanded_.contains(id))
                    expanded_.remove(id);
                else
                    expanded_.insert(id);
                rebuildRows();
                update();
            }
        }
        else if (y >= 60)
            menu(r.root, e->globalPosition().toPoint());
        return;
    }
    if (r.take >= 0)
    {
        gesture_.item = r.take;
        gesture_.original = laneViews()[r.take].lane;
        gesture_.kind = Drag::Comp;
        gesture_.range = {gesture_.frame, gesture_.frame + 1};
        return;
    }
    if (tool_ == Tool::Range)
    {
        gesture_.kind = Drag::Selection;
        gesture_.range = {gesture_.frame, gesture_.frame + 1};
        return;
    }
    for (int i = laneViews().size() - 1; i >= 0; --i)
    {
        const auto& lane = laneViews()[i].lane;
        if (lane.itemKind == TrackItemKind::Take || lane.assetHash.isEmpty() ||
            !clipGeometry(i).contains(pos))
            continue;
        selected_ = i;
        if (onSelected)
            onSelected(i);
        selection_ = {};
        if (laneViews()[i].transfer.pending())
            return;
        if (tool_ == Tool::Split)
        {
            gesture_ = {};
            commit(editor_ && editor_->split(bank_, i, frameAt(pos.x(), true)));
            return;
        }
        gesture_.item = i;
        gesture_.target = r.root;
        gesture_.targetId = laneViews()[r.root].lane.id;
        gesture_.original = lane;
        const auto rect = clipGeometry(i);
        gesture_.kind = Drag::Move;
        if (pos.y() < rect.top() + 13 && pos.x() < rect.left() + 14)
            gesture_.kind = Drag::FadeIn;
        else if (pos.y() < rect.top() + 13 && pos.x() > rect.right() - 14)
            gesture_.kind = Drag::FadeOut;
        else if (pos.x() < rect.left() + 8)
            gesture_.kind = Drag::Left;
        else if (pos.x() > rect.right() - 8)
            gesture_.kind = Drag::Right;
        update();
        return;
    }
    gesture_ = {};
}
void TrackTimelineWidget::mouseMoveEvent(QMouseEvent* e)
{
    const auto pos = e->position().toPoint();
    if (gesture_.kind == Drag::None)
    {
        setToolTip(pos.y() < 76
                       ? QStringLiteral("Drag the loop range or its ends; click the ruler below to seek")
                       : QStringLiteral(
                             "Clip edges trim · upper corners fade · right-click for WAV and track actions"));
        return;
    }
    const qint64 frame = frameAt(pos.x(), true), delta = frame - gesture_.frame;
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
    else if (gesture_.kind == Drag::Selection || gesture_.kind == Drag::Comp)
        gesture_.range = {qMin(frame, gesture_.frame), qMax(frame, gesture_.frame)};
    else
    {
        const auto& l = gesture_.original;
        const auto length = TrackEditController::endFrame(l) - l.startFrame;
        const qint64 start = qMax<qint64>(0, l.startFrame + delta);
        gesture_.range = {start, start + length};
        const int row = rowAt(pos.y());
        if (row >= 0)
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
    const auto gesture = gesture_;
    const auto frame = frameAt(e->position().toPoint().x(), true);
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
    if (gesture.kind == Drag::Selection)
    {
        selection_ = gesture.range;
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
    const auto first = TrackEditController::sourceStart(l),
               last = first + TrackEditController::endFrame(l) - l.startFrame;
    if (gesture.kind == Drag::Move)
        commit(editor_->move(bank_, gesture.item, gesture.target, qMax<qint64>(0, l.startFrame + delta)));
    else if (gesture.kind == Drag::Left)
    {
        const auto d = qBound<qint64>(qMax(-first, -l.startFrame), delta, last - first - 1);
        commit(editor_->trim(bank_, gesture.item, l.startFrame + d, first + d, last));
    }
    else if (gesture.kind == Drag::Right)
        commit(editor_->trim(bank_, gesture.item, l.startFrame, first,
                             qBound<qint64>(first + 1, last + delta, l.sourceFrames)));
    else if (gesture.kind == Drag::FadeIn)
        commit(editor_->setFades(bank_, gesture.item, qBound<qint64>(0, frame - l.startFrame, last - first),
                                 l.fadeOutFrames));
    else if (gesture.kind == Drag::FadeOut)
        commit(editor_->setFades(bank_, gesture.item, l.fadeInFrames,
                                 qBound<qint64>(0, TrackEditController::endFrame(l) - frame, last - first)));
}
void TrackTimelineWidget::keyPressEvent(QKeyEvent* e)
{
    if (e->key() == Qt::Key_Escape)
    {
        if (gesture_.kind >= Drag::LoopLeft && gesture_.kind <= Drag::LoopNew)
            loop_ = gesture_.range;
        gesture_ = {};
        selection_ = {};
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
    else if (e->key() == Qt::Key_D && e->modifiers() & Qt::ControlModifier)
        action("duplicate");
    else if (e->key() == Qt::Key_Delete && !e->isAutoRepeat())
        action("delete");
    else if (e->key() == Qt::Key_V)
        action("select");
    else if (e->key() == Qt::Key_S)
        action("split");
    else if (e->key() == Qt::Key_R)
        action("range");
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
void TrackTimelineWidget::menu(int item, const QPoint& point)
{
    if (protected_ || item < 0 || item >= laneViews().size() || laneViews()[item].transfer.pending())
        return;
    const auto id = laneViews()[item].lane.id;
    QMenu menu(this);
    auto* remove = menu.addAction(QStringLiteral("Remove WAV only"));
    auto* reveal = menu.addAction(QStringLiteral("Reveal WAV"));
    auto* analyze = menu.addAction(QStringLiteral("Analyze WAV"));
    auto* fades = menu.addAction(QStringLiteral("Fade durations…"));
    menu.addSeparator();
    auto* rename = menu.addAction(QStringLiteral("Rename track…"));
    auto* gain = menu.addAction(QStringLiteral("Track gain…"));
    auto* drop = menu.addAction(QStringLiteral("Remove track…"));
    auto* chosen = menu.exec(point);
    item = findId(id);
    if (item < 0 || protected_)
        return;
    selected_ = item;
    if (onSelected)
        onSelected(item);
    const int root = rootFor(item);
    if (chosen == remove)
        action("delete");
    else if (chosen == reveal && onRevealWav)
        onRevealWav(item);
    else if (chosen == analyze && onAnalyzeWav)
        onAnalyzeWav(item);
    else if (chosen == rename && onRename)
        onRename(root);
    else if (chosen == gain)
    {
        const auto rootId = laneViews()[root].lane.id;
        bool ok = false;
        const double db =
            QInputDialog::getDouble(this, QStringLiteral("Track gain"), QStringLiteral("Gain (dB)"),
                                    laneViews()[root].lane.gainDb, -60, 12, 1, &ok);
        const int current = findId(rootId);
        if (ok && !protected_ && current >= 0 && onGainChanged)
            onGainChanged(current, db);
    }
    else if (chosen == fades)
    {
        bool ok = false;
        const auto lane = laneViews()[item].lane;
        const double maximum = (TrackEditController::endFrame(lane) - lane.startFrame) * 1000.0 / rate_;
        const double in =
            QInputDialog::getDouble(this, QStringLiteral("Fade in"), QStringLiteral("Duration (ms)"),
                                    lane.fadeInFrames * 1000.0 / rate_, 0, maximum, 2, &ok);
        if (!ok)
            return;
        const double out =
            QInputDialog::getDouble(this, QStringLiteral("Fade out"), QStringLiteral("Duration (ms)"),
                                    lane.fadeOutFrames * 1000.0 / rate_, 0, maximum, 2, &ok);
        item = findId(id);
        if (ok && !protected_ && item >= 0)
            commit(editor_ &&
                   editor_->setFades(bank_, item, static_cast<qint64>(std::llround(in * rate_ / 1000)),
                                     static_cast<qint64>(std::llround(out * rate_ / 1000))));
    }
    else if (chosen == drop)
        requestRemoveTrack(root);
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
