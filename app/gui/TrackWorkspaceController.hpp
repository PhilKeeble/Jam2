#pragma once

#include "ApplicationRuntime.hpp"
#include "AssetTransferService.hpp"
#include "BeatGridModel.hpp"
#include "LooperProject.hpp"
#include "PreparedMixRenderer.hpp"
#include "PreparedMixLifecycle.hpp"
#include "ProjectPersistenceCoordinator.hpp"
#include "SharedTrackController.hpp"
#include "TrackRecordingWorkflow.hpp"
#include "TrackWorkspaceSupport.hpp"
#include "TrackEditController.hpp"
#include "TrackSeekController.hpp"
#include "ListeningToolsController.hpp"

#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QThreadPool>

#include <cstdint>
#include <functional>
#include <vector>

// Non-widget owner for the Track workspace's models, persistence, bounded file
// workers, contribution reconciliation state, and asset-transfer state machine.
// MainWindow remains a presentation/intent adapter over this object.
class TrackWorkspaceController final : public QObject, public AssetTransferContext {
public:
    struct Callbacks {
        std::function<int()> sessionSampleRate;
        std::function<void(const QString&)> log;
        std::function<bool(const QString&, qint64)> canQueueControl;
        std::function<bool(const QString&, const QJsonObject&)> sendControl;
        std::function<bool(const QString&, const QByteArray&)> sendBinary;
        std::function<void()> incomingAssetAccepted;
        std::function<void(const QString&, const QString&)> incomingAssetAbandoned;
        std::function<void(const QString&, const QString&, bool)> assetProgress;
        std::function<void(bool)> assetWorkStateChanged;
        std::function<QString(const QString&)> peerName;
    };

    struct LooperWaveformPreview {
        std::vector<float> peaks;
        qint64 sourceFrames = 0;
        bool valid = false;
    };

    struct PendingTrackContribution {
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

    enum class IncomingAssetWorkflow {
        None,
        TrackContribution,
        Arrangement,
    };

    explicit TrackWorkspaceController(ApplicationRuntime& runtime, QObject* parent = nullptr);
    ~TrackWorkspaceController() override;

    void setCallbacks(Callbacks callbacks);
    void cancelPendingTrackPlayback() noexcept;
    bool updateSectionPlaybackTiming(int bankIndex, int sampleRate);
    bool startFileTask(
        std::function<void()> work,
        std::function<void()> complete,
        std::function<void(const QString&)> failed = {});
    QObject* dispatchContext() noexcept override;
    int sessionSampleRate() const noexcept override;
    QString peerName(const QString& token) const override;
    QString assetPathForSend(const QString& hash) const override;
    QString incomingAssetPath(const QString& hash) const override;
    bool incomingAssetExpected(
        const QString& hash,
        const QString& sourcePeerToken) const override;
    void abandonIncomingAsset(const QString& hash) override;
    void discardPendingAssetRequestFromPeer(const QString& peerToken);
    void acceptIncomingAsset(
        const QString& hash,
        const QString& path,
        qint64 sourceFrames) override;
    void noteAssetProgress(
        const QString& hash,
        const QString& peerToken,
        bool receiving) override;
    void appendAssetLog(const QString& message) override;
    bool startAssetFileTask(
        std::function<void()> work,
        std::function<void()> complete,
        std::function<void(const QString&)> failed) override;
    bool canQueueAssetControl(const QString& peerToken, qint64 estimatedBytes) const override;
    bool sendAssetControl(const QString& peerToken, const QJsonObject& message) override;
    bool sendAssetBinary(const QString& peerToken, const QByteArray& payload) override;
    void assetWorkStateChanged(bool pending) override;

    QVector<TrackLanePresentation> presentedLanes(int bankIndex) const;

    SharedTrackController trackController;
    jam2::gui::ListeningToolsController listeningTools;
    LooperProject looperProject;
    TrackEditController trackEditor{looperProject};
    QSet<QString> pendingRecordedItemIds;
    std::optional<TrackFrameRange> punchRecordingRange;
    TrackRecordMode recordingMode = TrackRecordMode::NewTake;
    QMap<QString, TrackRecordingInput> recordingInputs;
    QString stoppingRecordingGroupId;
    TrackRecordingWorkflow recordingWorkflow;
    TrackSeekController trackSeek{recordingWorkflow};
    BeatGridModel songModel;
    ProjectPersistenceCoordinator persistence;
    jam2::gui::PreparedMixLifecycle preparedMixLifecycle;
    QThreadPool fileWorkers;
    AssetTransferService assetTransfer;

    bool publishStoppedTrackStateWhenApplied = false;
    int fileWorkerTasksActive = 0;
    int fileWorkerTasksHighWater = 0;
    std::uint64_t fileWorkerTasksCompleted = 0;
    std::uint64_t fileWorkerTasksRejected = 0;
    bool trackWaveformWorkerRunning = false;
    bool playAfterListening = false;
    std::uint64_t trackWaveformRevision = 0;
    QMap<QString, LooperWaveformPreview> looperWaveformCache;
    bool looperWaveformWorkerRunning = false;
    bool wavCompatibilityAuditRunning = false;
    int pendingWavCompatibilityAuditRate = 0;
    QSet<QString> reportedIncompatibleWavs;
    QMap<QString, PendingTrackContribution> pendingTrackContributions;
    QSet<QString> appliedTrackContributionIds;
    QMap<QString, QJsonObject> localTrackOffers;
    QMap<QString, QString> trackOfferAssetPaths;
    QMap<QString, QSet<QString>> outgoingTrackSharePendingPeers;
    QMap<QString, QSet<QString>> outgoingTrackShareBatchHashes;
    QSet<QString> outgoingTrackShareUnappliedBatches;
    QMap<QString, qint64> outgoingTrackShareLastProgressMs;
    QMap<QString, qint64> incomingTrackShareLastProgressMs;
    QJsonObject heldTrackShareSongSet;
    QString heldTrackShareSongSourcePeerToken;
    QMap<QString, QString> pendingTrackAssetSources;
    QSet<QString> validatedTrackAssetHashes;
    QMap<QString, int> incomingAssetRetryAttempts;
    QMap<QString, QString> incomingAssetRetrySources;
    std::uint64_t assetRequestStartTimeouts = 0;
    std::uint64_t incomingAssetRequestGeneration = 0;
    IncomingAssetWorkflow incomingAssetWorkflow = IncomingAssetWorkflow::None;
    QString incomingAssetHash;
    QString incomingAssetSourcePeerToken;
    QJsonObject pendingSongSet;
    QStringList pendingLooperAssetHashes;
    int pendingSongRevision = 0;
    quint64 pendingSongBaseRevision = 0;
    bool pendingSongTrackRestart = false;
    QString pendingSongSourcePeerToken;
    bool pendingSongNeedsAuthoritativePublish = false;
    std::uint64_t songAssetCheckRevision = 0;
    QJsonObject deferredSongSetMessage;
    QString deferredSongSetSourcePeerToken;
    int looperArrangementRevision = 0;
    int lastAppliedHostArrangementRevision = 0;
    bool automaticTrackSharePending = false;
    bool sharingPolicyReceived = false;
    QJsonObject stagedHostSong;
    SharedSongProposalStaging sharedSongProposals;
    int stagedHostSongRevision = 0;
    QMap<quint64, QJsonObject> authoritativeTrackHistory;

private:
    Callbacks callbacks_;
};
