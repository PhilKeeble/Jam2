#pragma once

#include "JamTasterProjectSupport.hpp"

#include <QDialog>
#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>

class QCheckBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class JamTasterService;
class ModelDownloadService;
class QShowEvent;
class QNetworkAccessManager;

class JamTasterDialog final : public QDialog {
public:
    struct Callbacks {
        std::function<void(
            const QJsonObject&, const QJsonObject&, const QJsonObject&, const QString&)>
            applyQuick;
        std::function<void(const QString&, const QJsonObject&)> applyConverted;
        std::function<void(const QString&, const QString&, const QString&)> createSong;
        std::function<bool(const jam2::gui::FoundChords&)> applyFound;
    };

    JamTasterDialog(
        JamTasterService& service,
        QString projectRoot,
        QString sourcePath,
        QString sourceHash,
        QString displayName,
        Callbacks callbacks,
        QWidget* parent = nullptr,
        QNetworkAccessManager* modelNetwork = nullptr);
    ~JamTasterDialog() override;

    void setSourceContext(
        QString projectRoot,
        QString sourcePath,
        QString sourceHash,
        QString displayName);

private:
    void showEvent(QShowEvent* event) override;
    void checkModels();
    void refreshModelState();
    void chooseSource();
    void startAction(const QString& action);
    void startPendingAction();
    void syncTaskState();
    void confirmCancelTask();
    void refreshSavedResults();
    void showQuickChords(const QJsonObject& result);
    void acceptJobResult(const QJsonObject& result);
    bool loadFullAnalysis(const QString& convertedSong);
    void refreshResultsUi();
    QString analysisSourceRoot() const;
    bool serviceTaskMatchesSource() const;
    static bool isCompleteConvertedSong(const QString& convertedSong);
    static QJsonObject readJson(const QString& path);

    JamTasterService& service_;
    std::unique_ptr<ModelDownloadService> modelDownload_;
    bool modelsReady_ = true;
    QString projectRoot_;
    QString sourcePath_;
    QString sourceHash_;
    QString displayName_;
    QString pendingAction_;
    bool createSongAfterAnalysis_ = false;
    QString convertedSong_;
    QJsonObject tempoResult_;
    QJsonObject stemsResult_;
    QJsonObject analysisResult_;
    Callbacks callbacks_;
    std::uint64_t serviceObserverId_ = 0;

    QLineEdit* sourceEdit_ = nullptr;
    QWidget* modelsPanel_ = nullptr;
    QLabel* modelsLabel_ = nullptr;
    QProgressBar* modelsProgress_ = nullptr;
    QPushButton* downloadModelsButton_ = nullptr;
    QPushButton* retryModelsButton_ = nullptr;
    QPushButton* cancelModelsButton_ = nullptr;
    QLabel* progressLabel_ = nullptr;
    QProgressBar* progressBar_ = nullptr;
    QLabel* tempoValue_ = nullptr;
    QLabel* stemsValue_ = nullptr;
    QLabel* chordsValue_ = nullptr;
    QLabel* drumsValue_ = nullptr;
    QLabel* bassValue_ = nullptr;
    QLabel* sectionsValue_ = nullptr;
    QPushButton* analyzeButton_ = nullptr;
    QPushButton* bpmButton_ = nullptr;
    QPushButton* quickChordsButton_ = nullptr;
    jam2::gui::FoundChords foundChords_;
    QPushButton* applyFoundButton_ = nullptr;
    QPlainTextEdit* quickChords_ = nullptr;
    QPushButton* stemsButton_ = nullptr;
    QPushButton* applySelectedButton_ = nullptr;
    QPushButton* createSongButton_ = nullptr;
    QPushButton* cancelTaskButton_ = nullptr;
    QCheckBox* applyTempoCheck_ = nullptr;
    QCheckBox* applyStemsCheck_ = nullptr;
    QCheckBox* applyChordsCheck_ = nullptr;
    QCheckBox* applyDrumsCheck_ = nullptr;
    QCheckBox* applyBassCheck_ = nullptr;
    QCheckBox* applySectionsCheck_ = nullptr;
};
