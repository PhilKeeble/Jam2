#include "InputSourceDialogs.hpp"
#include "GuiControlContract.hpp"
#include "GuiPresentation.hpp"
#include "input_source.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QStyleOptionSlider>
#include <QTimer>

#include <array>
#include <iostream>
#include <stdexcept>

namespace {
using namespace jam2::gui;
using namespace jam2::audio;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class T> T* control(QDialog& dialog, const QString& id) {
    for (auto* item : dialog.findChildren<T*>())
        if (guiControlId(*item) == id || item->objectName() == id) return item;
    throw std::runtime_error("Missing dialog control: " + id.toStdString());
}
QString sourceId(std::size_t slot, const QString& suffix) {
    return QStringLiteral("performance.audio-input-dialog.source.%1.%2").arg(slot).arg(suffix);
}
void key(QSlider& slider, int value) {
    QKeyEvent event(QEvent::KeyPress, value, Qt::NoModifier);
    QApplication::sendEvent(&slider, &event);
}
void dragRight(QSlider& slider) {
    QStyleOptionSlider option;
    option.initFrom(&slider); option.orientation = slider.orientation();
    option.minimum = slider.minimum(); option.maximum = slider.maximum();
    option.sliderPosition = slider.sliderPosition(); option.sliderValue = slider.value();
    const auto start = slider.style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, &slider).center();
    const auto end = start + QPoint(slider.width() / 5, 0);
    QMouseEvent press(QEvent::MouseButtonPress, start, slider.mapToGlobal(start), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&slider, &press);
    QMouseEvent move(QEvent::MouseMove, end, slider.mapToGlobal(end), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&slider, &move);
    QMouseEvent release(QEvent::MouseButtonRelease, end, slider.mapToGlobal(end), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&slider, &release);
}
void live_levels() {
    InputSourceRouter router(64, 2);
    require(router.configure(0, {InputSourceKind::Audio, 0, kNoInputChannel, 1000000, true}) &&
        router.configure(7, {InputSourceKind::Audio, 1, kNoInputChannel, 500000, true}), "Configure production input router");
    int levelChanges = 0;
    bool settersSucceeded = true;
    AudioInputDialogCallbacks callbacks;
    callbacks.snapshot = [&] {
        AudioInputDialogState state; state.topologyLocked = true;
        for (const auto slot : {0U, 7U}) {
            const auto live = router.slot_snapshot(slot);
            AudioInputDialogSource source;
            source.slot = slot; source.firstChannel = live.first_channel;
            source.firstName = slot == 0 ? QStringLiteral("Primary Device - Input 1") : QStringLiteral("Secondary Device - Input 1");
            source.levelPpm = live.level_ppm; source.included = live.enabled;
            state.sources.push_back(source);
        }
        return state;
    };
    callbacks.setLevel = [&](std::size_t slot, int value) {
        ++levelChanges; settersSucceeded = router.set_level(slot, value) && settersSucceeded;
    };
    callbacks.setIncluded = [&](std::size_t slot, bool included) {
        settersSucceeded = router.set_enabled(slot, included) && settersSucceeded;
    };
    QPointer<QSlider> retired;
    QString failure;
    bool checked = false;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) { failure = QStringLiteral("Audio input modal missing"); return; }
        try {
            auto* primary = control<QSlider>(*dialog, sourceId(0, QStringLiteral("level")));
            auto* secondary = control<QSlider>(*dialog, sourceId(7, QStringLiteral("level")));
            retired = primary;
            auto* value = control<QLabel>(*dialog, sourceId(0, QStringLiteral("level-value")));
            require(dialog->findChildren<QSpinBox*>().isEmpty() && primary->orientation() == Qt::Horizontal &&
                primary->minimum() == 0 && primary->maximum() == 200 && primary->value() == 100 && secondary->value() == 50 &&
                value->text() == QStringLiteral("100%") && levelChanges == 0,
                "Real AUDIO modal must restore volume sliders and readouts without changing stored gain");
            require(primary->isEnabled() && primary->accessibleName().contains(QStringLiteral("Primary Device - Input 1")),
                "Volume remains adjustable while topology is locked and identifies its source to accessibility tools");
            key(*primary, Qt::Key_End);
            require(primary->value() == 200 && value->text() == QStringLiteral("200%") && router.slot_snapshot(0).level_ppm == 2000000,
                "Slider maximum must retain the existing double-amplitude gain");
            key(*primary, Qt::Key_Home);
            require(value->text() == QStringLiteral("0%") && router.slot_snapshot(0).level_ppm == 0, "Slider minimum must silence that source");
            key(*primary, Qt::Key_Right);
            require(primary->value() == 1 && router.slot_snapshot(0).level_ppm == 10000, "Keyboard adjustment must retain one-percent precision");
            primary->setValue(100);
            const int beforeDrag = levelChanges;
            dragRight(*primary);
            require(primary->value() > 100 && primary->value() < 200 && levelChanges > beforeDrag &&
                router.slot_snapshot(0).level_ppm == primary->value() * 10000 &&
                value->text() == QStringLiteral("%1%").arg(primary->value()) && router.slot_snapshot(7).level_ppm == 500000,
                "Dragging must update only the selected production source and its visible readout immediately");
            primary->setValue(73);
            secondary->setValue(125);
            std::array<std::int32_t, 64> guitar{}, voice{}, mix{};
            guitar.fill(10000000); voice.fill(20000000);
            const std::array<const std::int32_t*, 2> input{guitar.data(), voice.data()};
            require(router.process(input, mix.size(), 0, 48000., mix) && mix[0] == 16150000,
                "Slider values must reach the same production mixer used by the running engine");
            control<QCheckBox>(*dialog, sourceId(7, QStringLiteral("include")))->click();
            require(router.process(input, mix.size(), 64, 48000., mix) && mix[0] == 7300000,
                "Send inclusion must keep working alongside independently adjustable volume");
            auto* scroll = dialog->findChild<QScrollArea*>();
            require(scroll && scroll->horizontalScrollBar()->maximum() == 0 && primary->isVisible() && value->isVisible(),
                "The slider and readout must fit the AUDIO dialog without horizontal scrolling");
            const auto preview = qEnvironmentVariable("JAM2_INPUT_SLIDER_PREVIEW");
            if (!preview.isEmpty()) require(dialog->grab().save(preview), "Save AUDIO slider layout preview");
            checked = true;
            control<QPushButton>(*dialog, QStringLiteral("performance.audio-input-dialog.close"))->click();
        } catch (const std::exception& error) { failure = QString::fromUtf8(error.what()); dialog->reject(); }
    });
    AudioInputSourcesDialog::run(callbacks);
    require(failure.isEmpty() && checked && settersSucceeded, qPrintable(failure.isEmpty() ? QStringLiteral("Live slider modal failed") : failure));
    require(retired.isNull() && router.slot_snapshot(0).level_ppm == 730000 && router.slot_snapshot(7).level_ppm == 1250000,
        "Closing must release the transient sliders and retain live levels");
    checked = false;
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
        if (!dialog) return;
        try {
            require(control<QSlider>(*dialog, sourceId(0, QStringLiteral("level")))->value() == 73 &&
                control<QSlider>(*dialog, sourceId(7, QStringLiteral("level")))->value() == 125 &&
                control<QLabel>(*dialog, sourceId(7, QStringLiteral("level-value")))->text() == QStringLiteral("125%") &&
                !control<QCheckBox>(*dialog, sourceId(7, QStringLiteral("include")))->isChecked(),
                "Reopening must restore every source's independent volume and inclusion");
            checked = true; dialog->reject();
        } catch (const std::exception& error) { failure = QString::fromUtf8(error.what()); dialog->reject(); }
    });
    AudioInputSourcesDialog::run(callbacks);
    require(checked && failure.isEmpty(), qPrintable(failure.isEmpty() ? QStringLiteral("Reopen slider modal failed") : failure));
}
void optional_callbacks() {
    AudioInputSourcesDialog::run({});
    bool checked = false;
    QTimer::singleShot(0, [&] {
        if (auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget())) {
            checked = dialog->findChildren<QSlider*>().isEmpty();
            dialog->reject();
        }
    });
    AudioInputDialogCallbacks callbacks; callbacks.snapshot = [] { return AudioInputDialogState{}; };
    AudioInputSourcesDialog::run(callbacks);
    require(checked, "An empty source snapshot must close cleanly without orphan sliders");
}
}
int main(int argc, char** argv) {
    QApplication application(argc, argv); installJam2Style();
    try { live_levels(); optional_callbacks(); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    std::cout << "AUDIO input volume slider modal, routing and lifecycle passed\n";
}
