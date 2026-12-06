#pragma once
#include "LooperProject.hpp"
#include <functional>
#include <optional>
#include <QSet>
#include "TrackRecordingOptions.hpp"

struct TrackFrameRange
{
    qint64 start = 0;
    qint64 end = 0;
    bool valid() const noexcept
    {
        return start >= 0 && end > start;
    }
    bool operator==(const TrackFrameRange&) const = default;
};

// Non-real-time, non-destructive editing. History applies checked ID-based
// patches rather than replacing a shared project's newer unrelated state.
class TrackEditController
{
public:
    explicit TrackEditController(LooperProject& project) : project_(project) {}
    QString error() const
    {
        return error_;
    }
    QString undoText() const;
    QString redoText() const;
    int workingTakeNumber(int bank, int item) const noexcept;
    int undoCount() const
    {
        return static_cast<int>(undo_.size());
    }
    int redoCount() const
    {
        return static_cast<int>(redo_.size());
    }
    static constexpr int historyLimit()
    {
        return 64;
    }
    void relocateAssetPaths(const std::function<QString(const QString&)>& relocate);
    bool referencesAssetPath(const QString& path, const QString& projectFolder) const;
    bool undo();
    bool redo();
    void clearHistory();
    bool split(int bank, int item, qint64 frame);
    bool move(int bank, int item, int targetTrack, qint64 frame);
    bool moveTake(int bank, int take, qint64 delta);
    bool trim(int bank, int item, qint64 start, qint64 sourceStart, qint64 sourceEnd);
    bool setFades(int bank, int item, qint64 inFrames, qint64 outFrames);
    enum class WavRemovalScope { Item, Take, Track };
    static bool takeOwnsItem(const LooperLane& take, const LooperLane& item);
    bool removeWav(int bank, int item, WavRemovalScope scope);
    bool removeClip(int bank, int item);
    bool removeTrack(int bank, int track);
    bool setMix(int bank, int track, double gain, bool muted, bool solo);
    bool copy(int bank, int item, std::optional<TrackFrameRange> range = {});
    bool paste(int bank, int targetTrack, qint64 frame);
    bool duplicate(int bank, int item);
    bool duplicateTimeline(int bank, qint64 duration);
    enum class GroupEdit
    {
        Move,
        Duplicate,
        RemoveWavs
    };
    bool editTracks(int bank, const QSet<QString>& tracks, GroupEdit edit, qint64 delta = 0);
    bool copyTracks(int bank, const QSet<QString>& tracks);
    bool comp(int bank, int take, TrackFrameRange range);
    bool useTake(int bank, int take);
    bool isTakeActive(int bank, int take) const;
    bool addTrack(int bank, LooperLane track);
    bool replaceAsset(int bank, int item, LooperLane asset);
    bool rename(int bank, int item, const QString& name);
    bool attachRecording(int bank, int track, LooperLane recording, std::optional<TrackFrameRange> punch = {},
                         bool includesPreroll = false);
    bool attachRecordingPasses(int bank, int track, LooperLane recording, const TrackRecordingPlan& plan);
    QString lastRecordedItemId() const
    {
        return lastRecordedItemId_;
    }
    static QString ownerId(const LooperLane& lane);
    static qint64 endFrame(const LooperLane& lane);
    static qint64 sourceStart(const LooperLane& lane);

private:
    struct Edit
    {
        QString label;
        QString bankId;
        QVector<LooperLane> before, after;
    };
    LooperProject& project_;
    QVector<Edit> undo_, redo_;
    QVector<LooperLane> clipboard_;
    QString error_;
    QString lastRecordedItemId_;
    bool change(int bank, const QString& label, const std::function<bool(QVector<LooperLane>&)>& action);
    bool apply(const Edit& edit, bool reverse);
    static LooperLane slice(const LooperLane& lane, TrackFrameRange range);
    static void eraseRange(QVector<LooperLane>& lanes, const QString& owner, TrackFrameRange range);
    bool attachPass(int bank, const QString& owner, LooperLane pass, TrackRecordMode mode, int take,
                    bool promote);
};
