#pragma once
#include "TrackWidgets.hpp"
#include "meter_map.hpp"
#include "TrackEditController.hpp"
#include "TrackRecordingOptions.hpp"
#include <QSet>
#include <QToolButton>
#include <QSlider>
#include <QLabel>
#include <QPointer>
#include <QScrollArea>
class QComboBox;
class QHBoxLayout;
class QSpinBox;
class QPushButton;

// The established virtual controls and lane presentation feed remain usable by
// automation; the visible workspace groups source items into tracks and takes.
class TrackTimelineWidget final : public LooperLaneStackWidget
{
public:
    explicit TrackTimelineWidget(QWidget* parent = nullptr);
    void bindEditor(TrackEditController& editor)
    {
        editor_ = &editor;
    }
    std::function<void()> onEdited;
    std::function<void(qint64)> onSeek;
    std::function<void(TrackFrameRange)> onLoopRange;
    std::function<void()> onClearLoop;
    std::function<void(bool)> onPunchChanged;
    std::function<void()> onRecord;
    std::function<void()> onRecordingSettings;
    std::function<void()> onExport;
    std::function<void()> onForceSync;
    struct RecordingToolbarControls
    {
        QToolButton* countIn = nullptr;
        QToolButton* countInClick = nullptr;
        QToolButton* recordingClick = nullptr;
        QToolButton* untilStopped = nullptr;
        QSpinBox* countInBars = nullptr;
        QSpinBox* durationBars = nullptr;
    };
    const RecordingToolbarControls& recordingControls() const
    {
        return recordingControls_;
    }
    void setRecordingSettingsLocked(bool locked);
    void setSharingStatus(bool available, const QString& summary);
    std::function<void(TrackRecordMode)> onRecordModeChanged;
    std::function<void(int, TrackRecordingInput)> onInputChanged;
    void setRecordingInputs(QVector<TrackInputChoice> choices, QMap<QString, TrackRecordingInput> inputs);
    void setRecordMode(TrackRecordMode mode);
    TrackRecordMode recordMode() const
    {
        return recordMode_;
    }
    void setRecordingStatus(bool active, const QString& summary);
    std::function<void(int, int, qint64)> onClipMoved;
    std::function<void(bool)> onGridLockChanged;
    void setLanes(QVector<LaneView>, int, int, int, int, qint64, double, int, bool);
    void setPlaybackMarkers(qint64, qint64, qint64);
    void setPlaybackRunning(bool running)
    {
        playbackRunning_ = running;
    }
    qint64 timelineFrames() const
    {
        return extent();
    }
    qint64 playbackMarkerMs() const
    {
        return playheadMs_;
    }
    QVector<jam2::gui::GuiVirtualControl> guiVirtualControls() const override;
    void setMeterMap(std::shared_ptr<const jam2::metronome::MeterMap> map);
    void setGridPosition(qint64, bool, double, int, int);
    void setLiveRecordingEndFrame(qint64);
    void setRemoteRecordingStates(QMap<QString, QString>, bool);
    void setInteractionsProtected(bool);
    void setWavTransferProgress(const QString&, qint64, qint64);
    void setTimelineZoomLevel(int, int);
    void setQueuedSeek(qint64 positionMs, quint64 targetBeat = 0);
    void setFollowPlayhead(bool);
    bool followPlayhead() const
    {
        return follow_;
    }
    void setPunchEnabled(bool);
    bool hasPunchRange() const
    {
        return loop_.valid();
    }
    bool validateRecordingRange();
    void setLoopEnabled(bool enabled)
    {
        loopEnabled_ = enabled;
        update();
    }
    bool punchEnabled() const
    {
        return punch_;
    }
    TrackFrameRange loopRange() const
    {
        return loop_.valid() ? loop_ : TrackFrameRange{0, extent()};
    }
    std::optional<TrackFrameRange> selectedLoopRange() const
    {
        return loopEnabled_ && loop_.valid() ? std::optional<TrackFrameRange>(loop_) : std::nullopt;
    }
    TrackFrameRange selectedRange() const
    {
        return selection_;
    }
    QRect clipGeometry(int item) const;
    QRect rulerGeometry() const;
    QRect loopGeometry() const;
    QRect takeGeometry(int item) const;
    void setGridLockEnabled(bool enabled);
    struct RecordingPreview
    {
        QString trackId;
        qint64 startFrame = 0, frames = 0;
        int peakPpm = 0;
        bool active = false;
        qint64 cursorFrame = -1;
        TrackRecordMode mode = TrackRecordMode::NewTake;
        qint64 loopPass = 0;
        TrackFrameRange loop;
    };
    static RecordingPreview capturePreview(QString trackId, const TrackRecordingPlan& plan,
                                           qint64 capturedFrames, int peakPpm, bool active);
    void setRecordingPreview(RecordingPreview preview);
    QRect liveRecordingGeometry() const;
    QRect playheadGeometry() const;
    int livePeakCount() const
    {
        return livePeaks_.size();
    }
    int liveOverdubPassCount() const { return completedPasses_.size(); }
    static constexpr int liveOverdubPassLimit() { return 64; }
    const RecordingPreview& recordingPreview() const
    {
        return recording_;
    }
    QSet<QString> selectedTrackIds() const
    {
        return selectedTracks_;
    }
    enum class HeaderAction
    {
        Arm,
        Mute,
        Solo,
        Takes,
        Rename,
        Delete,
        Menu
    };
    QRect headerActionGeometry(int item, HeaderAction action) const;
    QSlider* trackGainSlider(int item) const;
    bool invokeGuiVirtualControl(const QString&, const QString&, const QVariant&, QString&) override;
    void requestRemoveTrack(int item);
    void requestRemoveWav(int item);

protected:
    void paintEvent(QPaintEvent*) override;
    void resizeEvent(QResizeEvent*) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    void mouseReleaseEvent(QMouseEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    void dragEnterEvent(QDragEnterEvent*) override;
    void dragMoveEvent(QDragMoveEvent*) override;
    void dropEvent(QDropEvent*) override;
    void wheelEvent(QWheelEvent*) override;
    void showEvent(QShowEvent*) override;
    bool eventFilter(QObject*, QEvent*) override;

private:
    enum class Tool
    {
        Select,
        Split,
        Comp,
    };
    enum class Drag
    {
        None,
        Move,
        Left,
        Right,
        FadeIn,
        FadeOut,
        LoopLeft,
        LoopRight,
        LoopMove,
        LoopNew,
        Comp
    };
    struct Row
    {
        int root = -1;
        int take = -1;
        QRect area;
    };
    struct Gesture
    {
        Drag kind = Drag::None;
        int item = -1;
        int target = -1;
        QString targetId;
        QPoint origin;
        qint64 frame = 0;
        qint64 extent = 0;
        TrackFrameRange range;
        LooperLane original;
        qint64 currentFrame = 0;
    };
    TrackEditController* editor_ = nullptr;
    QScrollArea* toolbar_ = nullptr;
    struct ToolbarGroup {
        QWidget* panel;
        QHBoxLayout* controls;
        QLabel* label;
        QString title, compactTitle;
    };
    QVector<ToolbarGroup> toolbarGroups_;
    int toolbarHeight_ = 80;
    int toolbarAvailableWidth_ = -1;
    int zoomViewportWidth_ = 0;
    struct GainControl
    {
        QWidget* container = nullptr;
        QSlider* slider = nullptr;
        QLabel* value = nullptr;
        double modelDb = 0;
    };
    QMap<QString, GainControl> gains_;
    QMap<QString, QPushButton*> takeButtons_;
    QMap<QString, QPushButton*> takeRemoveButtons_;
    QToolButton *undo_ = nullptr, *redo_ = nullptr, *followButton_ = nullptr, *punchButton_ = nullptr;
    QToolButton* recordButton_ = nullptr;
    QVector<QToolButton*> recordModes_;
    RecordingToolbarControls recordingControls_;
    QVector<QToolButton*> recordingSettingsButtons_;
    bool recordingSettingsLocked_ = false;
    QToolButton* shareButton_ = nullptr;
    bool sharingAvailable_ = false;
    QLabel* recordingSummary_ = nullptr;
    QLabel* punchRangeHint_ = nullptr;
    TrackRecordMode recordMode_ = TrackRecordMode::NewTake;
    bool recordingActive_ = false;
    QVector<TrackInputChoice> inputChoices_{{QStringLiteral("My inputs"), {}}};
    QMap<QString, TrackRecordingInput> inputs_;
    QMap<QString, QComboBox*> inputControls_;
    QToolButton *snapButton_ = nullptr, *fitButton_ = nullptr, *zoomOutButton_ = nullptr,
                *zoomInButton_ = nullptr;
    QVector<QToolButton*> tools_;
    QVector<Row> rows_;
    QSet<QString> expanded_;
    QSet<QString> selectedTracks_;
    bool multiSelection_ = false;
    TrackEditController::WavRemovalScope selectedRemovalScope_ = TrackEditController::WavRemovalScope::Track;
    struct LivePeak
    {
        qint64 endFrame = 0;
        float peak = 0;
    };
    RecordingPreview recording_;
    QVector<LivePeak> livePeaks_;
    struct LivePass
    {
        qint64 startFrame = 0, frames = 0;
        QVector<LivePeak> peaks;
    };
    QVector<LivePass> completedPasses_;
    int livePendingPeak_ = 0;
    int wheelRemainder_ = 0;
    QPointer<QScrollArea> observedScroll_;
    QMap<QString, QString> remote_;
    int bank_ = 0, selected_ = -1, armed_ = -1, rate_ = 48000, beats_ = 4, pulses_ = 1;
    qint64 minimumFrames_ = 1, liveEnd_ = 0, playheadMs_ = -1, queuedMs_ = -1;
    bool playbackRunning_ = false;
    quint64 queuedBeat_ = 0;
    double bpm_ = 80;
    bool snap_ = true, protected_ = false, follow_ = true, punch_ = false, loopEnabled_ = false;
    Tool tool_ = Tool::Select;
    TrackFrameRange loop_, selection_;
    Gesture gesture_;
    qint64 extent() const;
    qint64 frameAt(int x, bool snap) const;
    std::shared_ptr<const jam2::metronome::MeterMap> meterMap_;
    int closestBeat(qint64 frame) const;
    QString barBeatLabel(int beat) const;
    qint64 snapSeekFrame(qint64 frame) const;
    int xAt(qint64 frame) const;
    int rowAt(int y) const;
    int rootFor(int item) const;
    int findId(const QString&) const;
    struct TrackContents
    {
        int takes = 0, layers = 0;
        bool alternatives = false;
        bool expandable() const { return alternatives || layers > 0; }
    };
    TrackContents trackContents(int root) const;
    QString takeListText(int root) const;
    void rebuildRows();
    void layoutToolbar();
    void fitToolbar(int available);
    int headerOffset() const;
    void syncHeaderVisibility();
    void drawPinnedHeader(QPainter&);
    bool recordActionAvailable() const;
    void syncRecordingControls();
    void syncGainControls();
    void syncTakeControls();
    bool toggleTakes(int item);
    bool takeReady(int item) const;
    void useTake(int item);
    void cancelGainEdits();
    void commitGain(const QString& id);
    int contentTop() const
    {
        return toolbarHeight_ + 80;
    }
    void commit(bool changed);
    void action(const QString&);
    void menu(int item, const QPoint&, TrackEditController::WavRemovalScope scope);
    bool removalAvailable(int item, TrackEditController::WavRemovalScope scope) const;
    void removeWav(int item, TrackEditController::WavRemovalScope scope);
    void drawWave(QPainter&, int, const QRect&, bool, bool label = true);
    LooperLane displayedLane(int item) const;
    void syncInputControls();
    void selectTrack(int item, bool toggle, TrackEditController::WavRemovalScope scope = TrackEditController::WavRemovalScope::Item);
    void updateSelectionSpan();
    QRect fadeHandleGeometry(int item, bool in) const;
    Drag clipDragAt(int item, QPoint pos) const;
    void followPosition(int x);
    void drawLiveRecording(QPainter&);
};
