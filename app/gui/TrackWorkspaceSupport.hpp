#pragma once

#include "ConcurrentLooperMerge.hpp"
#include "LooperProject.hpp"

#include <QJsonObject>
#include <QString>
#include <QSet>
#include <QVector>

// Classification belongs to the track even when its WAV arrives through a
// generic share batch rather than an authoritative song snapshot.
struct TrackReferenceMetadata {
    QString kind;
    QString sourceSignature;
    double bpm = 0;
    bool stale = false;
    static TrackReferenceMetadata fromJson(const QJsonObject& object);
    void writeTo(QJsonObject& object) const;
    void applyTo(LooperLane& lane) const;
};

struct TrackItemMetadata {
    TrackItemKind kind = TrackItemKind::Track;
    QString trackId;
    int takeNumber = 0;
    qint64 fadeInFrames = 0, fadeOutFrames = 0;
    int parentTakeNumber = 0;
    static TrackItemMetadata fromLane(const LooperLane& lane) {
        return {lane.itemKind,lane.trackId,lane.takeNumber,lane.fadeInFrames,lane.fadeOutFrames,lane.parentTakeNumber};
    }
    static TrackItemMetadata fromJson(const QJsonObject& object) {
        const auto frame=[](const QJsonValue& value){return value.isString()?value.toString().toLongLong():value.toInteger();};
        return {static_cast<TrackItemKind>(object.value("item_kind").toInt()),object.value("track_id").toString(),
            object.value("take_number").toInt(),frame(object.value("fade_in_frames")),frame(object.value("fade_out_frames")),object.value("parent_take_number").toInt()};
    }
    void writeTo(QJsonObject& object) const {
        if(kind==TrackItemKind::Track&&takeNumber==0&&fadeInFrames==0&&fadeOutFrames==0&&parentTakeNumber==0)return;
        object.insert("item_kind",static_cast<int>(kind));object.insert("track_id",trackId);object.insert("take_number",takeNumber);
        object.insert("parent_take_number",parentTakeNumber);
        object.insert("fade_in_frames",QString::number(fadeInFrames));object.insert("fade_out_frames",QString::number(fadeOutFrames));
    }
    void applyTo(LooperLane& lane) const {
        lane.itemKind=kind;lane.trackId=trackId;lane.takeNumber=takeNumber;lane.fadeInFrames=fadeInFrames;lane.fadeOutFrames=fadeOutFrames;lane.parentTakeNumber=parentTakeNumber;
    }
};

struct SharedTrackContribution {
    QString sourcePeerToken;
    QString batchId;
    int batchSize = 0;
    QString contributionId;
    int bankIndex = 0;
    QString targetLaneId;
    QString assetHash;
    QString name;
    int sampleRate = 0;
    qint64 sourceFrames = 0;
    qint64 startFrame = 0;
    qint64 stopFrame = -1;
    qint64 loopStartFrame = -1;
    qint64 loopEndFrame = -1;
    bool loopEnabled = false;
    TrackReferenceMetadata reference;
    TrackItemMetadata item;
};
enum class SharedTrackContributionResult { Rejected, Unchanged, Changed };
SharedTrackContributionResult applySharedTrackContribution(LooperProject& project,
    const SharedTrackContribution& contribution, const QString& assetPath,
    bool targetReserved, bool matchingAssetAvailable);
bool isDefaultEmptyTrackName(const QString& name);

// A presentation overlay only: pending bytes never enter the playing project.
struct PendingTrackLane {
    LooperLane lane;
    bool contribution = false;
    QString fallbackId;
};

enum class TrackWavAvailability { Ready, Waiting, Receiving, Validating, WaitingForBatch };

struct TrackLanePresentation {
    LooperLane lane;
    TrackWavAvailability availability = TrackWavAvailability::Ready;
    qint64 receivedBytes = 0;
    qint64 totalBytes = 0;
    bool pending() const noexcept { return availability != TrackWavAvailability::Ready; }
};

QVector<TrackLanePresentation> presentPendingTrackLanes(
    const QVector<LooperLane>& applied,
    const QVector<PendingTrackLane>& pending,
    const QSet<QString>& validatedHashes,
    const QString& incomingHash,
    qint64 receivedBytes,
    qint64 totalBytes);

struct WavMetadata {
    int audioFormat = 0;
    int sampleRate = 0;
    int channels = 0;
    int bitsPerSample = 0;
    qint64 dataBytes = 0;
    qint64 frames = 0;
    int durationMs = 0;
    QString sha256;
};

struct StagedPcm16Asset {
    QString sourcePath;
    QString stagedPath;
    QString displayName;
    QString sha256;
    WavMetadata metadata;
    int sourceSampleRate = 0;
    qint64 sourceFrames = 0;
    bool resampled = false;
    bool formatConverted = false;
    int sourceBitsPerSample = 0;
    int sourceValidBitsPerSample = 0;
    bool sourceFloatingPoint = false;
    quint64 clippedSamples = 0;
    quint64 nonFiniteSamples = 0;
    QString conversionLog() const;
    // True only when this call committed new bytes at stagedPath. Reusing an
    // already-valid content-addressed file or its owned recording source is
    // false, allowing abandoned async work to clean up without deleting reuse.
    bool stagedFileCreated = false;
    QString error;
};

WavMetadata readWavMetadata(const QString& path);
QJsonObject readTrackSidecarJson(const QString& wavPath);
StagedPcm16Asset stagePcm16Asset(
    const QString& sourcePath,
    const QString& stagingFolder,
    int expectedSampleRate = 0,
    const QString& assetFolder = QStringLiteral("imported"));
int mergeSynchronizedLooperLanes(
    QJsonObject& song,
    const LooperProject& localProject);
int matchingSharedTrackItem(const QVector<LooperLane>& lanes, const QString& targetId,
    const QString& hash, const TrackItemMetadata& item);
int mergeLocalOnlyLooperLanes(
    QJsonObject& song,
    const LooperProject& localProject);

// Apply shared section/bank membership together, retaining local content only
// for matching identities. Scope-specific content is merged by the caller.
bool reconcileSynchronizedSongStructure(
    QJsonObject& localSong,
    const QJsonObject& incomingSong);

// Composed proposals survive superseding asynchronous validation.
// The authority revision and validation generation prevent reuse after commit,
// cancellation, session reset, or unrelated local changes.
enum class SharedSongScope { Tracks, IdeaFull, IdeaChords, IdeaBeats };

class SharedSongProposalStaging {
public:
    QJsonObject base(const QJsonObject& applied, quint64 authorityRevision,
        quint64 validationGeneration) const;
    QJsonObject trackProposalBase(const QJsonObject& applied, const QString& source,
        quint64 authorityRevision, quint64 validationGeneration) const;
    void stage(const QJsonObject& composed, quint64 authorityRevision,
        quint64 validationGeneration, SharedSongScope scope = SharedSongScope::Tracks,
        const QString& source = {}, const QJsonObject& proposed = {});
    QVector<SharedSongScope> scopes(quint64 authorityRevision, quint64 validationGeneration) const;
    void reject(quint64 validationGeneration);
private:
    QJsonObject song_;
    quint64 authorityRevision_ = 0;
    quint64 validationGeneration_ = 0;
    QVector<SharedSongScope> scopes_;
    struct Proposal { QString source; QJsonObject song; };
    QVector<Proposal> proposals_;
};

// Keep every item created/changed by a recording until the coordinator has
// acknowledged the complete edit, including metadata-only layer take headers.
bool reconcilePendingRecordedItems(QJsonObject& song, const LooperProject& local,
                                   const QSet<QString>& pendingIds);
