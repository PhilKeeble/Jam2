#include "AudioDeviceUiSupport.hpp"
#include "SessionStartupDialogs.hpp"
#include "SettingsDialog.hpp"
#include "GuiControlContract.hpp"
#include "GuiPresentation.hpp"

#include <QApplication>
#include <QComboBox>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QLineEdit>
#include <QLabel>
#include <QFontMetrics>
#include <QFormLayout>
#include <QPushButton>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <QSpinBox>
#include <QScrollArea>
#include <QScrollBar>
#include <QGroupBox>

#include <iostream>
#include <array>
#include <stdexcept>

namespace {
using namespace jam2::gui;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class T> T* control(QWidget* parent, const QString& id) {
    for (auto* item : parent->findChildren<T*>()) if (guiControlId(*item) == id || item->objectName() == id) return item;
    throw std::runtime_error("missing actual GUI control: " + id.toStdString());
}
std::vector<jam2::audio::DeviceInfo> devices() {
    using namespace jam2::audio;
    return {
        {0, "ASIO", "Interface ASIO", "asio-id", {}},
        {1, "WASAPI", "Headphones", {}, {}, "headphones-id", EndpointDirection::Output, 2, 128, 480},
        {2, "WASAPI", "Surround", {}, {}, "surround-id", EndpointDirection::Output, 8, 240, 480},
        {3, "WASAPI", "USB microphone", {}, {}, "usb-microphone-id", EndpointDirection::Input, 2},
    };
}
AudioDevicePreference wasapiPreference() {
    AudioDevicePreference result;
    result.backend = QStringLiteral("WASAPI"); result.stableId = QStringLiteral("headphones-id");
    result.name = QStringLiteral("Headphones"); result.wasapiInputId = QStringLiteral("usb-microphone-id");
    result.wasapiInputName = QStringLiteral("USB microphone");
    result.bufferSize = 480; // Legacy saved period choices must become automatic.
    return result;
}
void channelTextFits(QLabel& summary, const QString& expected)
{
    QApplication::processEvents();
    require(summary.text() == expected && !summary.wordWrap(),
        "channel summary must use complete, explicit input/output lines");
    const auto textSize = summary.fontMetrics().size(Qt::TextExpandTabs, summary.text());
    require(summary.contentsRect().width() >= textSize.width() && summary.contentsRect().height() >= textSize.height(),
        "channel summary must have room to display every line without clipping");
}
void startup() {
    const SessionAudioDeviceList list{audioDeviceChoices(devices()), QStringLiteral("1")};
    LocalEngineDialogState initial;
    initial.selectedDeviceId = QStringLiteral("1"); initial.audio = wasapiPreference();
    initial.inputChannels = QStringLiteral("1"); initial.outputChannels = QStringLiteral("1,2");
    int tests = 0;
    LocalEngineDialog dialog(initial, list, {[&](const AudioDeviceTestRequest& request, QPushButton*, QWidget*) {
        require(request.outputDeviceId == 2 && request.separate &&
            request.inputDeviceId == (tests == 0 ? std::optional<int>{3} : std::nullopt),
            "Test Device must receive both WASAPI endpoint selections, including None input");
        const auto report = testAudioDeviceSelection(request, [](int id) {
            jam2::audio::DeviceTestResult result; result.device = devices().at(id); return result;
        });
        require(report.devices.size() == (tests == 0 ? 2 : 1) && report.text.contains(QStringLiteral("Surround")) &&
            report.text.contains(tests == 0 ? QStringLiteral("USB microphone") : QStringLiteral("Input device: None")),
            "WASAPI test results must describe every selected physical endpoint");
        ++tests;
    }});
    dialog.show(); QApplication::processEvents();
    auto* driver = control<QComboBox>(&dialog, QStringLiteral("application.local-engine.driver"));
    auto* input = control<QComboBox>(&dialog, QStringLiteral("application.local-engine.input-device"));
    auto* output = control<QComboBox>(&dialog, QStringLiteral("application.local-engine.device"));
    auto* channels = control<QLineEdit>(&dialog, QStringLiteral("application.local-engine.input-channels"));
    require(driver->currentData() == QStringLiteral("WASAPI") && input->isVisible() && !channels->isVisible(),
        "saved WASAPI selection must show endpoint controls and hide channel editing");
    require(output->count() == 2 && input->count() == 2 &&
        input->currentData() == QStringLiteral("usb-microphone-id"), "input/output endpoints must be filtered and restored independently");
    auto* period = control<QComboBox>(&dialog, QStringLiteral("application.local-engine.buffer-size"));
    require(period->isHidden() && period->currentData().toInt() == 0 && dialog.state().bufferSize == 0,
        "WASAPI must hide the period selector and return automatic buffering");
    auto* form = qobject_cast<QFormLayout*>(dialog.layout());
    require(form && form->labelForField(period)->isHidden(), "the unused WASAPI period caption must also be hidden");
    auto* summary = control<QLabel>(&dialog, QStringLiteral("application.local-engine.channel-summary"));
    channelTextFits(*summary, QStringLiteral("Input: 2 channels\nOutput: Stereo"));
    output->setCurrentIndex(1);
    control<QPushButton>(&dialog, QStringLiteral("application.local-engine.test-device"))->click();
    input->setCurrentIndex(0);
    require(period->isHidden() && period->currentData().toInt() == 0,
        "changing WASAPI endpoints must keep the automatic period without exposing a selector");
    channelTextFits(*summary, QStringLiteral("Input: None\nOutput: Stereo"));
    control<QPushButton>(&dialog, QStringLiteral("application.local-engine.test-device"))->click();
    require(tests == 2 && dialog.state().audio.wasapiInputId.isEmpty() &&
        dialog.state().audio.stableId == QStringLiteral("surround-id"), "optional input and edited output must reach typed startup state");
    driver->setCurrentIndex(driver->findData(QStringLiteral("ASIO")));
    require(!input->isVisible() && channels->isVisible() && output->count() == 1,
        "ASIO selection must restore channel controls and exclude WASAPI endpoints");
    require(period->isVisible() && period->findData(32) >= 0 && period->findData(480) < 0,
        "switching to ASIO must restore the ASIO buffer editor");
    period->setCurrentIndex(period->findData(128));
    driver->setCurrentIndex(driver->findData(QStringLiteral("WASAPI")));
    require(output->currentData() == QStringLiteral("2") && input->currentData().toString().isEmpty(),
        "switching drivers must preserve each in-dialog endpoint choice");
    require(period->isHidden() && period->currentData().toInt() == 0, "returning to WASAPI must always use automatic buffering");
    driver->setCurrentIndex(driver->findData(QStringLiteral("ASIO")));
    require(period->currentData().toInt() == 128, "ASIO must retain its own selected buffer size");
    driver->setCurrentIndex(driver->findData(QStringLiteral("WASAPI")));
    QTimer::singleShot(0, &dialog, [&] { dialog.reject(); });
    require(dialog.exec() == QDialog::Rejected, "audio selection must retain normal modal cancellation");

    StartJamDialogState create; create.audio = wasapiPreference();
    StartJamDialog creator(create, list, {});
    require(creator.state().audio.wasapiInputId == create.audio.wasapiInputId &&
        creator.state().audio.backend == QStringLiteral("WASAPI"), "create dialog must return WASAPI preferences");
    require(control<QComboBox>(&creator, QStringLiteral("session.start-dialog.buffer-size"))->isHidden() &&
        creator.state().create.tuning.bufferSize == 0, "Start Jam must hide the WASAPI period and use automatic buffering");
    JoinJamDialogState join; join.audio = wasapiPreference();
    JoinJamDialog listener(join, list, {});
    require(listener.state().audio.stableId == join.audio.stableId &&
        listener.state().audio.wasapiInputId == join.audio.wasapiInputId, "join dialog must return WASAPI preferences");
    require(control<QComboBox>(&listener, QStringLiteral("session.join-dialog.buffer-size"))->isHidden() &&
        listener.state().join.tuning.bufferSize == 0, "Join Jam must hide the WASAPI period and use automatic buffering");
    auto missing = initial; missing.selectedDeviceId.clear();
    missing.audio.stableId = QStringLiteral("unplugged-output");
    LocalEngineDialog unplugged(missing, list, {});
    require(unplugged.state().selectedDeviceId.isEmpty(), "an unavailable saved endpoint must not silently select another output");
}

void requirePrimaryOutputPlacement(QDialog& dialog, const QString& prefix) {
    auto* input = control<QLineEdit>(&dialog, prefix + QStringLiteral("input-channels"));
    auto* output = control<QLineEdit>(&dialog, prefix + QStringLiteral("output-channels"));
    auto* primary = qobject_cast<QGroupBox*>(input->parentWidget());
    require(primary && primary->title() == QStringLiteral("Primary input") && output->parentWidget() == primary,
        "output channels must belong to the primary device box when secondary is present");
    auto* form = qobject_cast<QFormLayout*>(primary->layout());
    auto* caption = form ? qobject_cast<QLabel*>(form->labelForField(output)) : nullptr;
    require(caption && caption->text() == QStringLiteral("Output channels"),
        "output channels and their caption must move together into the primary device form");
}

void secondary_inputs() {
    const QString prefix = QStringLiteral("application.local-engine.");
    LocalEngineDialogState initial; initial.selectedDeviceId = QStringLiteral("0");
    initial.audio.backend = QStringLiteral("ASIO"); initial.audio.stableId = QStringLiteral("asio-id");
    initial.inputChannels = QStringLiteral("1"); initial.outputChannels = QStringLiteral("1,2");
    SessionAudioDeviceList list{audioDeviceChoices(devices()), QStringLiteral("0")};
    int tested = 0;
    LocalEngineDialog dialog(initial, list, {[&](const AudioDeviceTestRequest& request, QPushButton*, QWidget*) {
        require(request.outputDeviceId == 0 && request.secondaryDeviceId == 3,
            "real Test Device action must dispatch the secondary capture device"); ++tested;
    }});
    dialog.show(); QApplication::processEvents();
    auto* add = control<QPushButton>(&dialog, prefix + QStringLiteral("add-secondary-input"));
    const auto singleDeviceSize = dialog.size();
    auto* outputChannels = control<QLineEdit>(&dialog, prefix + QStringLiteral("output-channels"));
    auto* originalOutputParent = outputChannels->parentWidget();
    require(add->isVisible() && !dialog.state().audio.secondaryInput.enabled(), "secondary must be opt-in");
    add->click(); QApplication::processEvents();
    require(dialog.width() > singleDeviceSize.width(), "Local Audio must automatically widen for the secondary input");
    auto* secondaryDevice = control<QComboBox>(&dialog, prefix + QStringLiteral("secondary.device"));
    require(!add->isVisible() && secondaryDevice->isVisible() && secondaryDevice->count() == 1,
        "adding secondary must show an independent box with capture-only WASAPI choices");
    auto* primaryDevice = control<QComboBox>(&dialog, prefix + QStringLiteral("device"));
    requirePrimaryOutputPlacement(dialog, prefix);
    outputChannels->setText(QStringLiteral("2,1"));
    require(dialog.state().audio.outputChannels == QStringLiteral("2,1"),
        "editing output channels in the primary box must update the real typed dialog state");
    auto* primaryDriver = control<QComboBox>(&dialog, prefix + QStringLiteral("driver"));
    primaryDriver->setCurrentIndex(primaryDriver->findData(QStringLiteral("WASAPI")));
    auto* primaryForm = qobject_cast<QFormLayout*>(outputChannels->parentWidget()->layout());
    require(outputChannels->isHidden() && primaryForm->labelForField(outputChannels)->isHidden(),
        "automatic WASAPI output must hide both the relocated editor and its caption");
    primaryDriver->setCurrentIndex(primaryDriver->findData(QStringLiteral("ASIO")));
    require(outputChannels->isVisible(), "returning to ASIO must show output channels inside the primary box");
    require(primaryDevice->isVisible() && primaryDevice->currentData() == QStringLiteral("0"),
        "primary selection must survive layout expansion");
    require(control<QLabel>(&dialog, prefix + QStringLiteral("secondary.note"))->text() ==
        QStringLiteral("Secondary Input intended for communication only. Inputs intended for recording should route through your audio interface"),
        "secondary communication note must match requested text");
    control<QLineEdit>(&dialog, prefix + QStringLiteral("secondary.input-channels"))->setText(QStringLiteral("2,1"));
    control<QPushButton>(&dialog, prefix + QStringLiteral("test-device"))->click();
    auto state = dialog.state();
    require(tested == 1 && state.audio.secondaryInput.backend == jam2::audio::SecondaryInputBackend::Wasapi &&
        state.audio.secondaryInput.device_id == "usb-microphone-id" && state.audio.secondaryInput.channels == std::vector<int>({1, 0}),
        "secondary selectors must produce typed device/channel configuration");
    control<QComboBox>(&dialog, prefix + QStringLiteral("secondary.driver"))->setCurrentIndex(1);
    require(secondaryDevice->currentData() == QStringLiteral("asio-id") &&
        control<QComboBox>(&dialog, prefix + QStringLiteral("secondary.buffer-size"))->isVisible(),
        "secondary ASIO selector must offer independent drivers and buffer size");
    control<QPushButton>(&dialog, prefix + QStringLiteral("secondary.remove"))->click(); QApplication::processEvents();
    require(dialog.size() == singleDeviceSize, "Local Audio must restore its original fixed size when secondary is removed");
    require(outputChannels->parentWidget() == originalOutputParent && outputChannels->isVisible() &&
        dialog.state().audio.outputChannels == QStringLiteral("2,1"),
        "removing secondary must restore the original output control and preserve its channel selection");
    require(add->isVisible() && !secondaryDevice->isVisible() && primaryDevice->isVisible() &&
        primaryDevice->currentData() == QStringLiteral("0") && !dialog.state().audio.secondaryInput.enabled(),
        "removing secondary must restore the original primary controls and typed disabled state");
    add->click(); QApplication::processEvents();
    requirePrimaryOutputPlacement(dialog, prefix);
    require(primaryDevice->isVisible() && secondaryDevice->isVisible(), "secondary layout must support repeated add/remove");
    initial.audio.secondaryInput = state.audio.secondaryInput;
    initial.audio.secondaryInput.target_ms = 25;
    LocalEngineDialog restored(initial, list, {}); restored.show(); QApplication::processEvents();
    requirePrimaryOutputPlacement(restored, prefix);
    require(restored.state().audio.secondaryInput == initial.audio.secondaryInput &&
        control<QSpinBox>(&restored, prefix + QStringLiteral("secondary.target-ms"))->value() == 25,
        "saved secondary topology and explicit queue tuning must restore");
    StartJamDialogState create; create.audio = initial.audio; create.selectedDeviceId = QStringLiteral("0");
    StartJamDialog creator(create, list, {});
    JoinJamDialogState join; join.audio = initial.audio; join.selectedDeviceId = QStringLiteral("0");
    JoinJamDialog listener(join, list, {});
    require(creator.state().audio.secondaryInput == initial.audio.secondaryInput && listener.state().audio.secondaryInput == initial.audio.secondaryInput,
        "Create and Join must preserve the same secondary input configuration");
    QTemporaryDir directory; QString error;
    require(directory.isValid() && UserPreferencesStore::setFilePathForTesting(directory.filePath(QStringLiteral("secondary.ini")), error), "secondary preferences destination");
    UserPreferences preferences; preferences.localAudio = initial.audio;
    require(UserPreferencesStore::saveChecked(preferences) && UserPreferencesStore::load().localAudio.secondaryInput == initial.audio.secondaryInput,
        "secondary backend, stable ID, channels and queue controls must survive persistence");
    const auto preview = qEnvironmentVariable("JAM2_SECONDARY_UI_PREVIEW");
    if (!preview.isEmpty()) require(dialog.grab().save(preview), "save optional expanded-dialog preview");
}

void settleDialogLayouts() {
    for (int turn = 0; turn < 4; ++turn) {
        QApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        QApplication::processEvents();
    }
}

void requireContentFits(QDialog& dialog, QScrollArea& scroll) {
    require(scroll.widget()->width() <= scroll.viewport()->width() &&
        scroll.horizontalScrollBar()->maximum() == 0 && !scroll.horizontalScrollBar()->isVisible(),
        "audio content must fit the expanded dialog without horizontal scrolling");
    for (auto* field : dialog.findChildren<QComboBox*>()) {
        if (!field->isVisible() || !field->objectName().endsWith(QStringLiteral("secondary.device"))) continue;
        const auto position = field->mapTo(scroll.viewport(), QPoint{});
        require(position.x() >= 0 && position.x() + field->width() <= scroll.viewport()->width(),
            "the secondary selector must be fully inside the horizontal viewport");
    }
}

void secondary_dialog_widths() {
    AudioDevicePreference audio; audio.backend = QStringLiteral("ASIO"); audio.stableId = QStringLiteral("asio-id");
    const SessionAudioDeviceList list{audioDeviceChoices(devices()), QStringLiteral("0")};
    StartJamDialogState create; create.audio = audio; create.selectedDeviceId = QStringLiteral("0");
    JoinJamDialogState join; join.audio = audio; join.selectedDeviceId = QStringLiteral("0");
    StartJamDialog creator(create, list, {});
    JoinJamDialog listener(join, list, {});
    for (QDialog* dialog : std::array<QDialog*, 2>{&creator, &listener}) {
        dialog->show(); settleDialogLayouts();
        auto* scroll = dialog->findChild<QScrollArea*>(); require(scroll, "startup dialog scroll area required");
        const auto original = dialog->size();
        for (int cycle = 0; cycle < 3; ++cycle) {
            control<QPushButton>(dialog, QStringLiteral("session.dialog.add-secondary-input"))->click();
            settleDialogLayouts();
            require(dialog->width() > original.width() && dialog->height() == original.height(),
                "adding secondary must automatically widen the startup dialog and preserve its height");
            requireContentFits(*dialog, *scroll);
            requirePrimaryOutputPlacement(*dialog, QStringLiteral("session.dialog."));
            const auto preview = qEnvironmentVariable("JAM2_SECONDARY_UI_PREVIEW");
            if (cycle == 0 && !preview.isEmpty())
                require(dialog->grab().save(preview + (dialog == &creator ? QStringLiteral("-create.png") : QStringLiteral("-join.png"))),
                    "save expanded startup dialog preview");
            control<QPushButton>(dialog, QStringLiteral("session.dialog.secondary.remove"))->click();
            settleDialogLayouts();
            require(dialog->size() == original, "removing secondary must restore the startup dialog's original size without width creep");
            requireContentFits(*dialog, *scroll);
        }
        dialog->hide();
    }
    create.audio.secondaryInput.backend = jam2::audio::SecondaryInputBackend::Wasapi;
    create.audio.secondaryInput.device_id = "usb-microphone-id";
    StartJamDialog restored(create, list, {}); restored.show(); settleDialogLayouts();
    requirePrimaryOutputPlacement(restored, QStringLiteral("session.dialog."));
    requireContentFits(restored, *restored.findChild<QScrollArea*>());
    require(restored.width() > creator.width(), "saved secondary input must open at the expanded width");
    restored.hide();

    SettingsDialogInput settings; settings.devices = devices(); settings.localAudio = audio;
    settings.preferences.localAudio = audio; settings.preferences.networkAudio = audio;
    bool checked = false;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        try {
            settleDialogLayouts();
            QScrollArea* scroll = nullptr;
            for (auto* candidate : dialog->findChildren<QScrollArea*>()) if (candidate->isVisible()) { scroll = candidate; break; }
            require(scroll, "visible Settings audio scroll area required");
            const auto original = dialog->size();
            const QString local = QStringLiteral("application.settings-dialog.audio.local.");
            const QString network = QStringLiteral("application.settings-dialog.audio.network.");
            for (int cycle = 0; cycle < 2; ++cycle) {
                control<QPushButton>(dialog, local + QStringLiteral("add-secondary-input"))->click(); settleDialogLayouts();
                requirePrimaryOutputPlacement(*dialog, local);
                require(dialog->width() >= original.width() && dialog->height() == original.height(),
                    "secondary changes must not shrink the Settings dialog or change its height");
                requireContentFits(*dialog, *scroll);
                control<QPushButton>(dialog, network + QStringLiteral("add-secondary-input"))->click(); settleDialogLayouts();
                requirePrimaryOutputPlacement(*dialog, network);
                requireContentFits(*dialog, *scroll);
                control<QPushButton>(dialog, local + QStringLiteral("secondary.remove"))->click(); settleDialogLayouts();
                requireContentFits(*dialog, *scroll);
                control<QPushButton>(dialog, network + QStringLiteral("secondary.remove"))->click(); settleDialogLayouts();
                require(dialog->size() == original, "removing both Settings secondary inputs must restore the original dialog size");
            }
            checked = true; dialog->reject();
        } catch (const std::exception& e) { std::cerr << e.what() << '\n'; dialog->reject(); }
    });
    require(!SettingsDialog::run(settings, {}) && checked, "real Settings modal must resize its audio page and cancel cleanly");
}

void settings_and_persistence() {
    QTemporaryDir directory; require(directory.isValid(), "temporary preferences directory required");
    QString error;
    require(UserPreferencesStore::setFilePathForTesting(directory.filePath(QStringLiteral("wasapi.ini")), error),
        "test preference destination required");
    SettingsDialogInput initial;
    initial.devices = devices(); initial.localAudio = wasapiPreference();
    initial.localAudio.secondaryInput.backend = jam2::audio::SecondaryInputBackend::Asio;
    initial.localAudio.secondaryInput.device_id = "asio-id";
    initial.preferences.localAudio = initial.localAudio;
    initial.preferences.networkAudio = initial.localAudio;
    initial.preferences.staticInvite = jam2::SessionInfo{initial.preferences.create.inviteEndpoint(),
        jam2::random_u64(), jam2::random_key(), jam2::ConnectionStrategy::Jam2Server};
    auto savedInput = initial;
    int applied = 0, tested = 0;
    SettingsDialogCallbacks callbacks;
    callbacks.applyLocalAudio = [&](const AudioDevicePreference& value, const QString& id, QWidget*) {
        require(value.backend == QStringLiteral("WASAPI") && value.wasapiInputId.isEmpty() && id == QStringLiteral("2"),
            "Settings Apply Audio must dispatch typed output and optional input");
        require(value.secondaryInput == initial.localAudio.secondaryInput,
            "Settings Apply Audio must dispatch the independent secondary configuration");
        ++applied; return true;
    };
    callbacks.testDevice = [&](const AudioDeviceTestRequest& request, QPushButton* button, QWidget* parent) {
        require(request.outputDeviceId == 2 && !request.inputDeviceId && request.separate && request.secondaryDeviceId == 0,
            "Settings Test Device must select the displayed output and secondary input");
        button->setEnabled(false);
        QTimer::singleShot(0, parent, [button] { button->setEnabled(true); });
        ++tested;
    };
    bool modalChecked = false;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        try {
            auto* input = control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.audio.local.input-device"));
            auto* output = control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.audio.local.device"));
            auto* keyMode = control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.create-connection.key-mode"));
            auto* url = control<QLineEdit>(dialog, QStringLiteral("application.settings-dialog.create-connection.static-invite"));
            require(keyMode->currentText() == QStringLiteral("Random") && url->isReadOnly() &&
                    url->text().toStdString() == jam2::make_jam_url(*initial.preferences.staticInvite),
                "Settings shows the reusable invite even with Random as the default");
            keyMode->setCurrentIndex(keyMode->findData(static_cast<int>(JamKeyMode::Static)));
            require(input->currentData() == QStringLiteral("usb-microphone-id"), "Settings must restore saved capture endpoint");
            require(control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.audio.local.buffer-size"))->isHidden() &&
                control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.create.tuning.buffer-size"))->isHidden() &&
                control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.join.tuning.buffer-size"))->isHidden(),
                "Settings must hide local and shared Create/Join WASAPI period selectors");
            channelTextFits(*control<QLabel>(dialog, QStringLiteral("application.settings-dialog.audio.local.channel-summary")),
                QStringLiteral("Input: 2 channels\nOutput: Stereo"));
            input->setCurrentIndex(0); output->setCurrentIndex(output->findData(QStringLiteral("2")));
            control<QPushButton>(dialog, QStringLiteral("application.settings-dialog.audio.local.test-device"))->click();
            control<QPushButton>(dialog, QStringLiteral("application.settings-dialog.audio.local.apply"))->click();
            modalChecked = true;
            control<QPushButton>(dialog, QStringLiteral("application.settings-dialog.save"))->click();
        } catch (const std::exception& e) { std::cerr << e.what() << '\n'; dialog->reject(); }
    });
    const auto result = SettingsDialog::run(initial, callbacks);
    require(result && modalChecked && applied == 1 && tested == 1,
        "real Settings modal must expose WASAPI editors, Test Device, Apply Audio and Save");
    require(result->preferences.localAudio.wasapiInputId.isEmpty() &&
        result->preferences.localAudio.stableId == QStringLiteral("surround-id") &&
        result->preferences.networkAudio.wasapiInputId == QStringLiteral("usb-microphone-id"),
        "Settings must preserve independent local and network WASAPI preferences");
    require(UserPreferencesStore::saveChecked(result->preferences), "WASAPI preferences must save");
    const auto loaded = UserPreferencesStore::load();
    require(loaded.create.keyMode == JamKeyMode::Static && loaded.staticInvite &&
            jam2::make_jam_url(*loaded.staticInvite) == jam2::make_jam_url(*initial.preferences.staticInvite),
        "Settings saves the selected key mode without replacing the personal invite");
    require(loaded.localAudio.backend == QStringLiteral("WASAPI") && loaded.localAudio.wasapiInputId.isEmpty() &&
        loaded.localAudio.stableId == QStringLiteral("surround-id") &&
        loaded.networkAudio.wasapiInputId == QStringLiteral("usb-microphone-id"), "WASAPI endpoint IDs must survive persistence");
    require(loaded.localAudio.secondaryInput == initial.localAudio.secondaryInput,
        "Settings Save must retain the secondary device alongside primary preferences");
    QTimer::singleShot(0, [] {
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
            control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.audio.local.input-device"))->setCurrentIndex(0);
            dialog->reject();
        }
    });
    require(!SettingsDialog::run(savedInput, {}), "Settings Cancel must not return edited preferences");
    require(savedInput.preferences.localAudio.wasapiInputId == QStringLiteral("usb-microphone-id"),
        "cancelled WASAPI edits must leave the caller's preferences untouched");

    QTimer::singleShot(0, [] {
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
            try {
                control<QCheckBox>(dialog, QStringLiteral("application.settings-dialog.audio.local.split-network-by-role"))->setChecked(true);
                auto* createDriver = control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.audio.create.driver"));
                createDriver->setCurrentIndex(createDriver->findData(QStringLiteral("ASIO")));
                control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.audio.join.input-device"))->setCurrentIndex(0);
                auto* createPeriod = control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.create.tuning.buffer-size"));
                auto* joinPeriod = control<QComboBox>(dialog, QStringLiteral("application.settings-dialog.join.tuning.buffer-size"));
                require(!createPeriod->isHidden() && createPeriod->findData(32) >= 0 &&
                    joinPeriod->isHidden() && joinPeriod->currentData().toInt() == 0,
                    "per-role Settings must show ASIO buffering and hide automatic WASAPI buffering");
                control<QPushButton>(dialog, QStringLiteral("application.settings-dialog.save"))->click();
            } catch (const std::exception& e) { std::cerr << e.what() << '\n'; dialog->reject(); }
        }
    });
    const auto split = SettingsDialog::run(savedInput, {});
    require(split && split->preferences.splitNetworkAudioByRole &&
        split->preferences.createJamAudio.backend == QStringLiteral("ASIO") &&
        split->preferences.joinJamAudio.backend == QStringLiteral("WASAPI") &&
        split->preferences.joinJamAudio.wasapiInputId.isEmpty() && split->preferences.join.tuning.bufferSize == 0,
        "Settings must return independent create/join drivers, optional inputs and automatic WASAPI buffering");
    require(UserPreferencesStore::saveChecked(split->preferences) &&
        UserPreferencesStore::load().join.tuning.bufferSize == 0,
        "automatic WASAPI buffering must survive persistence");
    jam2::audio::StreamInfo stream;
    stream.device.backend = "WASAPI"; stream.input_device_name = "<microphone>"; stream.device.name = "Headphones";
    stream.sample_rate = 48000; stream.output_period_frames = 480;
    jam2::audio::DeviceStreamStatus status; status.capture_queued_frames = 321; status.capture_correction_ppm = -17;
    const auto diagnostics = audioDeviceRuntimeText(stream, status);
    require(diagnostics.contains(QStringLiteral("&lt;microphone&gt;")) &&
        diagnostics.contains(QStringLiteral("Capture queue 321 frames")) && diagnostics.contains(QStringLiteral("Correction -17 ppm")),
        "GUI device diagnostics must present escaped endpoint names and measured queue/correction data");
}

class DialogWindowObserver final : public QObject {
public:
    DialogWindowObserver() { qApp->installEventFilter(this); }
    ~DialogWindowObserver() override { qApp->removeEventFilter(this); }
    QStringList shownWindows;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Show) {
            if (auto* widget = qobject_cast<QWidget*>(watched); widget && widget->isWindow()) {
                const auto* label = qobject_cast<QLabel*>(widget);
                shownWindows.push_back(QString::fromLatin1(widget->metaObject()->className()) +
                    QLatin1Char(':') + (label ? label->text() : widget->windowTitle()));
            }
        }
        return QObject::eventFilter(watched, event);
    }
};

void jam_dialogs_open_one_window() {
    QWidget owner;
    owner.show();
    for (const bool wasapi : {false, true}) {
        AudioDevicePreference audio = wasapi ? wasapiPreference() : AudioDevicePreference{};
        if (!wasapi) {
            audio.backend = QStringLiteral("ASIO");
            audio.stableId = QStringLiteral("asio-id");
        }
        const SessionAudioDeviceList list{audioDeviceChoices(devices()), wasapi ? QStringLiteral("1") : QStringLiteral("0")};
        StartJamDialogState start; start.audio = audio;
        JoinJamDialogState join; join.audio = audio;
        DialogWindowObserver observer;
        const auto cancel = [&](auto& dialog, const QString& id) {
            auto* button = control<QPushButton>(&dialog, id);
            bool active = false;
            QTimer::singleShot(0, &dialog, [&] {
                active = QApplication::activeModalWidget() == &dialog && button->isVisible();
                button->click();
            });
            require(dialog.exec() == QDialog::Rejected && active && dialog.state().audio.backend == audio.backend,
                "jam dialog must preserve the selected driver and close through its real Cancel button");
        };
        for (int attempt = 0; attempt < 2; ++attempt) {
            observer.shownWindows.clear();
            {
                StartJamDialog dialog(start, list, {}, &owner);
                cancel(dialog, QStringLiteral("session.start-dialog.cancel"));
            }
            {
                JoinJamDialog dialog(join, list, {}, &owner);
                cancel(dialog, QStringLiteral("session.join-dialog.cancel"));
            }
            const QStringList expected{QStringLiteral("QDialog:Start Jam"), QStringLiteral("QDialog:Join Jam")};
            if (observer.shownWindows != expected)
                std::cerr << "Jam dialogs showed: " << observer.shownWindows.join(QStringLiteral(", ")).toStdString() << '\n';
            require(observer.shownWindows == expected && owner.findChildren<QDialog*>().isEmpty(),
                "opening or reopening Start Jam and Join Jam must show only the requested dialogs");
        }
    }
}

void settings_opens_one_window() {
    // Observe synchronous Show events as well as the final modal state: a
    // parentless form label can flash and disappear before the timer runs.
    for (const bool wasapi : {false, true}) {
        for (const bool split : {false, true}) {
            SettingsDialogInput initial;
            initial.devices = devices();
            initial.localAudio = wasapi ? wasapiPreference() : AudioDevicePreference{};
            if (!wasapi) {
                initial.localAudio.backend = QStringLiteral("ASIO");
                initial.localAudio.stableId = QStringLiteral("asio-id");
            }
            initial.preferences.localAudio = initial.localAudio;
            initial.preferences.networkAudio = initial.localAudio;
            initial.preferences.createJamAudio = initial.localAudio;
            initial.preferences.joinJamAudio = initial.localAudio;
            initial.preferences.splitNetworkAudioByRole = split;
            QWidget owner;
            bool cancelled = false;
            DialogWindowObserver observer;
            QTimer::singleShot(0, [&] {
                auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                if (!dialog) return;
                try {
                    require(dialog->parentWidget() == &owner && dialog->isVisible(),
                        "Settings must open as the owner's visible modal dialog");
                    control<QPushButton>(dialog, QStringLiteral("application.settings-dialog.cancel"))->click();
                    cancelled = true;
                } catch (const std::exception& error) {
                    std::cerr << error.what() << '\n';
                    dialog->reject();
                }
            });
            require(!SettingsDialog::run(initial, {}, &owner) && cancelled,
                "Settings must cancel through its real Cancel button");
            if (observer.shownWindows != QStringList{QStringLiteral("QDialog:Settings")})
                std::cerr << "Settings showed: " << observer.shownWindows.join(QStringLiteral(", ")).toStdString() << '\n';
            require(observer.shownWindows == QStringList{QStringLiteral("QDialog:Settings")},
                "opening Settings must show exactly one window, with no transient form-label windows");
            require(owner.findChildren<QDialog*>().isEmpty(),
                "closing Settings must destroy its transient dialog");
        }
    }
}

void local_audio_full_width() {
    for (const bool wasapi : {false, true}) {
        for (const bool accept : {false, true}) {
            LocalEngineDialogState initial;
            initial.selectedDeviceId = wasapi ? QStringLiteral("1") : QStringLiteral("0");
            initial.audio = wasapi ? wasapiPreference() : AudioDevicePreference{};
            initial.inputChannels = initial.audio.inputChannels;
            initial.outputChannels = initial.audio.outputChannels;
            const SessionAudioDeviceList list{audioDeviceChoices(devices()), initial.selectedDeviceId};
            LocalEngineDialog dialog(initial, list, {});
            bool checked = false;
            QTimer::singleShot(0, &dialog, [&] {
                try {
                    require(dialog.isVisible() && QApplication::activeModalWidget() == &dialog,
                        "startup audio layout must be checked inside its real modal boundary");
                    auto* form = qobject_cast<QFormLayout*>(dialog.layout());
                    auto* device = control<QComboBox>(&dialog, QStringLiteral("application.local-engine.device"));
                    const int left = device->geometry().left();
                    const int right = dialog.contentsRect().right() - form->contentsMargins().right();
                    for (const auto& name : {"driver", "device", "sample-rate", "buffer-size",
                             "input-device", "channel-summary", "input-channels", "output-channels", "test-device"}) {
                        auto* field = control<QWidget>(&dialog, QStringLiteral("application.local-engine.") +
                            QString::fromLatin1(name));
                        if (field->isVisible()) {
                            if (field->geometry().left() != left || field->geometry().right() != right)
                                std::cerr << name << " edges=" << field->geometry().left() << ',' << field->geometry().right()
                                    << " expected=" << left << ',' << right << '\n';
                            require(field->geometry().left() == left && field->geometry().right() == right,
                                "every visible startup audio editor must fill the field column");
                        }
                    }
                    auto* rate = control<QComboBox>(&dialog, QStringLiteral("application.local-engine.sample-rate"));
                    rate->setCurrentIndex(rate->findData(44100));
                    require(dialog.state().sampleRate == 44100 &&
                        dialog.state().audio.backend == (wasapi ? QStringLiteral("WASAPI") : QStringLiteral("ASIO")),
                        "full-width editors must retain typed sample rate and driver selection");
                    checked = true;
                    control<QPushButton>(&dialog, QStringLiteral("application.local-engine.") +
                        (accept ? QStringLiteral("start") : QStringLiteral("cancel")))->click();
                } catch (const std::exception& error) {
                    std::cerr << error.what() << '\n';
                    dialog.reject();
                }
            });
            const int result = dialog.exec();
            require(checked && result == (accept ? QDialog::Accepted : QDialog::Rejected),
                "full-width startup audio must preserve Start Engine and Cancel actions");
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    installJam2Style();
    if (application.arguments().contains(QStringLiteral("--local-audio-width"))) {
        installCompactDialogPolicy(application);
        try { local_audio_full_width(); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
        std::cout << "Startup audio full-width layout passed\n";
        return 0;
    }
    if (application.arguments().contains(QStringLiteral("--settings-window"))) {
        installCompactDialogPolicy(application);
        try { settings_opens_one_window(); jam_dialogs_open_one_window(); }
        catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
        std::cout << "Settings window lifecycle passed\n";
        return 0;
    }
    try { startup(); secondary_inputs(); secondary_dialog_widths(); settings_and_persistence(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    std::cout << "WASAPI startup, Settings actions and preferences passed\n";
}
