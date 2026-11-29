#pragma once

#include "UserPreferences.hpp"

#include "audio_device.hpp"

#include <QString>
#include <QObject>
#include <QVector>

#include <vector>
#include <optional>
#include <functional>

class QComboBox;
class QWidget;
class QFormLayout;
class QLineEdit;
class QLabel;
class QPushButton;
class QGroupBox;
class QSpinBox;
class QDialog;
class QScrollArea;

namespace jam2::gui {

struct AudioDeviceChoice {
    QString label;
    QString id;
    QString backend;
    QString stableId;
    jam2::audio::EndpointDirection direction = jam2::audio::EndpointDirection::Duplex;
    std::size_t channels = 0;
    std::size_t inputChannels = 0;
    std::size_t outputChannels = 0;
};

QVector<AudioDeviceChoice> audioDeviceChoices(const std::vector<jam2::audio::DeviceInfo>& devices);
bool audioDeviceUsesInput(const AudioDevicePreference& preference);
QString preferredAudioDeviceId(const QVector<AudioDeviceChoice>& choices,
    const AudioDevicePreference& preference, const QString& requestedId = {});

struct AudioDeviceTestRequest {
    int outputDeviceId = -1;
    std::optional<int> inputDeviceId;
    bool separate = false;
    std::optional<int> secondaryDeviceId;
};
struct AudioDeviceTestReport {
    QString text;
    std::vector<jam2::audio::DeviceTestResult> devices;
};
using AudioDeviceProbe = std::function<jam2::audio::DeviceTestResult(int)>;
AudioDeviceTestReport testAudioDeviceSelection(const AudioDeviceTestRequest& request,
    const AudioDeviceProbe& probe = jam2::audio::test_device);

// One implementation of driver/endpoint selection shared by Settings and the
// local/create/join dialogs. Existing device/channel controls retain their IDs.
class AudioDeviceControls final : public QObject {
public:
    AudioDeviceControls(QFormLayout* form, QComboBox* device, QLineEdit* inputChannels,
        QLineEdit* outputChannels, QVector<AudioDeviceChoice> choices,
        const AudioDevicePreference& preference, const QString& selectedId, const QString& controlPrefix,
        QComboBox* bufferSize = nullptr);
    AudioDeviceTestRequest testRequest() const;
    void setDevices(QVector<AudioDeviceChoice> choices, const QString& selectedId);
    void applyPreference(const AudioDevicePreference& preference, const QString& selectedId = {});
    void addBufferControl(QComboBox* buffer, QFormLayout* form);
    void clearBufferControls() { buffers_.clear(); }
    AudioDevicePreference preference(AudioDevicePreference original) const;
    void setDialogResizeCallback(std::function<void()> callback);
private:
    void populate(const QString& selectedId);
    void updateView();
    void setSecondaryVisible(bool visible);
    void populateSecondary(const QString& selected = {});
    void applySecondary(const jam2::audio::SecondaryInputConfig& config);
    QFormLayout* inputsForm_;
    struct MovedInputRow { int row; QWidget* label; QWidget* field; };
    QVector<MovedInputRow> movedInputRows_;
    QWidget* inputPair_;
    QFormLayout* primaryInputForm_;
    QGroupBox* secondaryBox_;
    QPushButton* addSecondary_;
    QComboBox* secondaryDriver_;
    QComboBox* secondaryDevice_;
    QLineEdit* secondaryChannels_;
    QComboBox* secondaryBuffer_;
    QSpinBox* secondaryTarget_;
    QSpinBox* secondaryCapacity_;
    QSpinBox* secondaryCorrection_;
    bool secondaryVisible_ = false;
    std::function<void()> resizeDialog_;
    QFormLayout* form_;
    QComboBox* device_;
    QComboBox* driver_;
    QComboBox* deviceSetup_;
    QComboBox* input_;
    QLineEdit* inputChannels_;
    QLineEdit* outputChannels_;
    QLabel* channels_;
    QWidget* noDuplexWarning_;
    QLabel* noDuplexDevice_;
    struct BufferControl {
        QComboBox* editor;
        QFormLayout* form;
        int nativeFrames = 64;
        bool showingWasapi = false;
    };
    QVector<BufferControl> buffers_;
    QVector<AudioDeviceChoice> choices_;
    QString nativeId_, wasapiId_, inputId_;
    QString coreOutputId_, coreInputId_;
};

// The owning dialog supplies its normal width; audio topology changes only
// adjust width, leaving scroll position, height and vertical scrolling intact.
void fitAudioDialogToContent(QDialog& dialog, QScrollArea& scroll, int normalWidth);

QString audioDevicePreferenceKey(const jam2::audio::DeviceInfo& device);
bool storeSelectedDevicePreference(
    AudioDevicePreference& preference,
    const QString& selectedDeviceId,
    const std::vector<jam2::audio::DeviceInfo>& devices);
bool storeSelectedDevicePreference(
    AudioDevicePreference& preference,
    const QComboBox* combo,
    const std::vector<jam2::audio::DeviceInfo>& devices);
QString audioDeviceCapabilitiesText(
    const jam2::audio::DeviceTestResult& capabilities);
QString audioDeviceRuntimeText(const jam2::audio::StreamInfo& stream,
    const jam2::audio::DeviceStreamStatus& status,
    const jam2::audio::SecondaryInputStatus& secondary = {});
void showAudioDeviceTestMessage(QWidget* parent, const QString& text);

} // namespace jam2::gui
