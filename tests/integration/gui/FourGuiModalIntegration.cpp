#include "FourPeerCoordinator.hpp"
#include "TestTiming.hpp"
#include "LoopbackPortReservations.hpp"
#include "pcm16_wav.hpp"
#include "common.hpp"
#include "GrooveLibraryPatterns.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRect>
#include <QSet>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <initializer_list>
#include <iostream>
#include <optional>
#include <utility>
#include <vector>

namespace {

using namespace std::chrono_literals;

int failures = 0;

void fail(const QString& message)
{
    std::cerr << "FAIL: " << message.toStdString() << '\n';
    ++failures;
}

bool send(AutomationProcess& process, QJsonObject command)
{
    QString error;
    if (process.send(std::move(command), error)) return true;
    fail(QStringLiteral("sending automation command: ") + error);
    return false;
}

bool receive(AutomationProcess& process, const QString& expected, QJsonObject& event)
{
    QString error;
    if (!process.readEvent(event, 60s, error)) {
        fail(QStringLiteral("reading %1: %2").arg(expected, error));
        return false;
    }
    if (event.value(QStringLiteral("event")).toString() != expected) {
        fail(QStringLiteral("expected %1, received %2: %3")
            .arg(expected,
                 event.value(QStringLiteral("event")).toString(),
                 QString::fromUtf8(QJsonDocument(event).toJson(QJsonDocument::Compact))));
        return false;
    }
    return true;
}

bool receiveApplied(
    AutomationProcess& process,
    const QString& id,
    QJsonObject* applied = nullptr)
{
    QJsonObject event;
    QString error;
    if (!process.readEvent(event, 60s, error)) {
        fail(QStringLiteral("reading command_applied for %1: %2").arg(id, error));
        return false;
    }
    if (event.value(QStringLiteral("event")).toString() !=
        QStringLiteral("command_applied")) {
        fail(QStringLiteral("expected command_applied for %1, received %2: %3")
            .arg(id,
                 event.value(QStringLiteral("event")).toString(),
                 QString::fromUtf8(QJsonDocument(event).toJson(QJsonDocument::Compact))));
        return false;
    }
    if (event.value(QStringLiteral("id")).toString() == id) {
        if (applied != nullptr) *applied = event;
        return true;
    }
    fail(QStringLiteral("expected applied id %1, received %2")
        .arg(id, event.value(QStringLiteral("id")).toString()));
    return false;
}

bool invokeAndReceive(
    AutomationProcess& process,
    const QString& id,
    const QString& control,
    const QString& operation,
    QJsonValue value = {})
{
    QJsonObject command{
        {QStringLiteral("type"), QStringLiteral("invoke")},
        {QStringLiteral("id"), id},
        {QStringLiteral("control"), control},
        {QStringLiteral("operation"), operation},
    };
    if (!value.isUndefined()) command.insert(QStringLiteral("value"), std::move(value));
    return send(process, std::move(command)) && receiveApplied(process, id);
}

bool closeWindowAndReceive(AutomationProcess& process, const QString& id)
{
    return send(process, {
        {QStringLiteral("type"), QStringLiteral("window.close")},
        {QStringLiteral("id"), id},
    }) && receiveApplied(process, id);
}

bool completionGate(
    AutomationProcess& process,
    const QString& id,
    const QString& operation,
    const QString& target)
{
    return send(process, {
        {QStringLiteral("type"), QStringLiteral("test.completion-gate.") + operation},
        {QStringLiteral("id"), id},
        {QStringLiteral("target"), target},
    }) && receiveApplied(process, id);
}

struct Snapshot {
    QHash<QString, QJsonObject> controls;
    QJsonObject window;
    QJsonObject jam;
    QJsonObject content;
    QJsonObject performance;
    bool activeModal = false;
};

Snapshot snapshotAll(AutomationProcess& process, const QString& prefix)
{
    Snapshot result;
    int cursor = 0;
    int expectedTotal = -1;
    for (;;) {
        const QString id = prefix + QStringLiteral("-") + QString::number(cursor);
        if (!send(process, {
                {QStringLiteral("type"), QStringLiteral("snapshot")},
                {QStringLiteral("id"), id},
                {QStringLiteral("cursor"), cursor},
            })) break;
        QJsonObject event;
        if (!receive(process, QStringLiteral("snapshot"), event)) break;
        if (event.value(QStringLiteral("id")).toString() != id) {
            fail(QStringLiteral("snapshot response id mismatch for %1").arg(prefix));
        }
        result.activeModal = result.activeModal || event.value(QStringLiteral("window"))
            .toObject().value(QStringLiteral("active_modal")).toBool();
        if (result.window.isEmpty()) result.window = event.value(QStringLiteral("window")).toObject();
        if (result.jam.isEmpty()) result.jam = event.value(QStringLiteral("jam")).toObject();
        if (result.content.isEmpty()) {
            result.content = event.value(QStringLiteral("content")).toObject();
        }
        if (result.performance.isEmpty()) {
            result.performance = event.value(
                QStringLiteral("performance")).toObject();
        }
        const int total = event.value(QStringLiteral("total_controls")).toInt(-1);
        if (expectedTotal < 0) expectedTotal = total;
        else if (total != expectedTotal) {
            fail(QStringLiteral("control inventory changed while paging %1").arg(prefix));
        }
        for (const QJsonValue& value : event.value(QStringLiteral("controls")).toArray()) {
            const QJsonObject control = value.toObject();
            const QString controlId = control.value(QStringLiteral("test_id")).toString();
            if (controlId.isEmpty() || !control.value(QStringLiteral("classified")).toBool()) {
                fail(QStringLiteral("%1 exposed an unclassified control at %2 state=%3")
                    .arg(prefix,
                        control.value(QStringLiteral("diagnostic_path")).toString(),
                        QString::fromUtf8(QJsonDocument(
                            control.value(QStringLiteral("state")).toObject())
                            .toJson(QJsonDocument::Compact))));
                continue;
            }
            if (result.controls.contains(controlId)) {
                fail(QStringLiteral("%1 exposed duplicate control id %2").arg(prefix, controlId));
            }
            result.controls.insert(controlId, control);
        }
        cursor = event.value(QStringLiteral("next_cursor")).toInt(-1);
        if (cursor < 0) break;
    }
    if (expectedTotal != result.controls.size()) {
        fail(QStringLiteral("%1 inventoried %2 of %3 controls")
            .arg(prefix).arg(result.controls.size()).arg(expectedTotal));
    }
    return result;
}

Snapshot snapshotControl(
    AutomationProcess& process,
    const QString& id,
    const QString& requestedControl)
{
    Snapshot result;
    if (!send(process, {
            {QStringLiteral("type"), QStringLiteral("snapshot")},
            {QStringLiteral("id"), id},
            {QStringLiteral("control"), requestedControl},
        })) {
        return result;
    }
    QJsonObject event;
    if (!receive(process, QStringLiteral("snapshot"), event)) return result;
    if (event.value(QStringLiteral("id")).toString() != id ||
        event.value(QStringLiteral("requested_control")).toString() != requestedControl ||
        !event.value(QStringLiteral("jam")).isObject() ||
        !event.value(QStringLiteral("content")).isObject() ||
        !event.value(QStringLiteral("performance")).isObject()) {
        fail(QStringLiteral("exact control snapshot %1 omitted required state").arg(id));
        return result;
    }
    result.window = event.value(QStringLiteral("window")).toObject();
    result.activeModal = result.window
        .value(QStringLiteral("active_modal")).toBool();
    result.jam = event.value(QStringLiteral("jam")).toObject();
    result.content = event.value(QStringLiteral("content")).toObject();
    result.performance = event.value(QStringLiteral("performance")).toObject();
    if (!event.value(QStringLiteral("control_found")).toBool()) return result;

    const QJsonObject control = event.value(QStringLiteral("control")).toObject();
    const QString controlId = control.value(QStringLiteral("test_id")).toString();
    if (controlId != requestedControl ||
        !control.value(QStringLiteral("classified")).toBool()) {
        fail(QStringLiteral("exact control snapshot %1 returned an invalid match").arg(id));
        return result;
    }
    result.controls.insert(controlId, control);
    return result;
}

void requireControls(
    const Snapshot& snapshot,
    const QString& workflow,
    std::initializer_list<const char*> expected)
{
    if (!snapshot.activeModal) fail(workflow + QStringLiteral(" did not expose an active modal"));
    for (const char* id : expected) {
        const QString stableId = QString::fromLatin1(id);
        if (!snapshot.controls.contains(stableId)) {
            fail(QStringLiteral("%1 omitted %2").arg(workflow, stableId));
        }
    }
}

void openModal(AutomationProcess& process, const QString& id, const QString& control)
{
    if (control.endsWith(QStringLiteral(".arm"))) {
        (void)invokeAndReceive(process, id + "-select", control.chopped(3) + "select", "click");
        (void)invokeAndReceive(process, id, "looper.edit.record-settings", "click-async");
        return;
    }
    (void)invokeAndReceive(process, id, control, QStringLiteral("click-async"));
}

void closeModal(
    AutomationProcess& process,
    const QString& closeId,
    const QString& closeControl)
{
    (void)invokeAndReceive(
        process, closeId, closeControl, QStringLiteral("click"));
}

QJsonObject controlState(const Snapshot& snapshot, const QString& id)
{
    return snapshot.controls.value(id).value(QStringLiteral("state")).toObject();
}

void resizeWindow(AutomationProcess& process, const QString& id, int width, int height)
{
    QJsonObject applied;
    if (!send(process, {
            {QStringLiteral("type"), QStringLiteral("window.resize")},
            {QStringLiteral("id"), id},
            {QStringLiteral("width"), width},
            {QStringLiteral("height"), height},
        }) || !receiveApplied(process, id, &applied)) return;
    if (applied.value(QStringLiteral("width")).toInt() != width ||
        applied.value(QStringLiteral("height")).toInt() != height) {
        fail(QStringLiteral("%1 could not resize to %2x%3: %4")
            .arg(id).arg(width).arg(height)
            .arg(QString::fromUtf8(QJsonDocument(applied).toJson(QJsonDocument::Compact))));
    }
}

void requireUnobscured(const QJsonObject& state, const QString& context)
{
    if (!state.value(QStringLiteral("visible")).toBool() ||
        !state.value(QStringLiteral("unobscured")).toBool() ||
        state.value(QStringLiteral("bounds")).toObject()
            .value(QStringLiteral("height")).toInt() <
                state.value(QStringLiteral("minimum_height")).toInt()) {
        fail(QStringLiteral("%1 was clipped, covered, or compressed: %2").arg(context,
            QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact))));
    }
}

void requireToolbarButtonUnobscured(const QJsonObject& state, const QString& context)
{
    // Icon tools use bounded hit targets. Their text-oriented
    // minimumSizeHint includes inherited theme padding and is not their layout size.
    const auto bounds = state.value(QStringLiteral("bounds")).toObject();
    if (!state.value(QStringLiteral("visible")).toBool() ||
        !state.value(QStringLiteral("unobscured")).toBool() ||
        bounds.value(QStringLiteral("width")).toInt() < 30 ||
        bounds.value(QStringLiteral("height")).toInt() < 36) {
        fail(QStringLiteral("%1 toolbar button was hidden, covered, or too small: %2").arg(context,
            QString::fromUtf8(QJsonDocument(state).toJson(QJsonDocument::Compact))));
    }
}

void requireTrackToolsUnobscured(AutomationProcess& process, const QString& prefix,
    bool listeningOpen, bool sharingOpen)
{
    const Snapshot snapshot = snapshotAll(process, prefix);
    for (const char* id : {"looper.listening-tools"}) {
        requireUnobscured(controlState(snapshot, QString::fromLatin1(id)), prefix + id);
    }
    if (listeningOpen) {
        for (const char* id : {"looper.speed.value", "looper.pitch.value", "looper.focus.value"}) {
            requireUnobscured(controlState(snapshot, QString::fromLatin1(id)), prefix + id);
        }
    }
    (void)sharingOpen;
    {
        for (const char* id : {"looper.share-now", "looper.export"}) {
            requireToolbarButtonUnobscured(controlState(snapshot, QString::fromLatin1(id)), prefix + id);
        }
    }
}

QJsonObject inspectWidget(AutomationProcess& process, const QString& id, const QString& name)
{
    QJsonObject inspected;
    if (!send(process, {
            {QStringLiteral("type"), QStringLiteral("widget.inspect")},
            {QStringLiteral("id"), id},
            {QStringLiteral("object_name"), name},
        }) || !receiveApplied(process, id, &inspected)) return {};
    return inspected.value(QStringLiteral("state")).toObject();
}

QRect widgetBounds(const QJsonObject& state)
{
    const QJsonObject bounds = state.value(QStringLiteral("bounds")).toObject();
    return {bounds.value(QStringLiteral("x")).toInt(), bounds.value(QStringLiteral("y")).toInt(),
        bounds.value(QStringLiteral("width")).toInt(), bounds.value(QStringLiteral("height")).toInt()};
}

void exerciseResponsiveTransport(AutomationProcess& peer, const QString& prefix)
{
    const Snapshot initial = snapshotAll(peer, prefix + QStringLiteral("initial"));
    const QString monitor = QStringLiteral("performance.monitor-enabled");
    const bool originalMonitor = controlState(initial, monitor).value(QStringLiteral("checked")).toBool();
    (void)invokeAndReceive(peer, prefix + QStringLiteral("monitor-on"), monitor,
        QStringLiteral("set-checked"), true);
    const std::array<std::pair<QString, QString>, 4> gains{{
        {QStringLiteral("performance.send-level"), QStringLiteral("PerformanceSendValue")},
        {QStringLiteral("performance.monitor-level"), QStringLiteral("PerformanceMonitorValue")},
        {QStringLiteral("performance.metronome-level"), QStringLiteral("PerformanceMetronomeValue")},
        {QStringLiteral("performance.master-output-level"), QStringLiteral("PerformanceMasterOutputValue")},
    }};
    QHash<QString, int> wideWidths;
    for (int width : {1920, 1440, 1280}) {
        const QString phase = prefix + QString::number(width);
        resizeWindow(peer, phase, width, 720);
        const Snapshot snapshot = snapshotAll(peer, phase + QStringLiteral("controls"));
        const QJsonObject checkbox = controlState(snapshot, monitor);
        requireUnobscured(checkbox, phase + monitor);
        if (widgetBounds(checkbox).width() < checkbox.value(QStringLiteral("minimum_width")).toInt()) {
            fail(phase + QStringLiteral(" clipped Monitor input text"));
        }
        for (const auto& [slider, label] : gains) {
            const QJsonObject sliderState = controlState(snapshot, slider);
            const QJsonObject labelState = inspectWidget(peer, phase + label, label);
            requireUnobscured(sliderState, phase + slider);
            requireUnobscured(labelState, phase + label);
            if (widgetBounds(labelState).width() < labelState.value(QStringLiteral("minimum_width")).toInt() ||
                widgetBounds(sliderState).intersects(widgetBounds(labelState))) {
                fail(phase + label + QStringLiteral(" overlapped its slider or clipped its gain text"));
            }
        }
        for (const char* name : {"PerformanceInputMeter", "PerformanceOutputMeter"}) {
            const QString meter = QString::fromLatin1(name);
            const QJsonObject state = inspectWidget(peer, phase + meter, meter);
            requireUnobscured(state, phase + meter);
            const int meterWidth = widgetBounds(state).width();
            if (width == 1920) wideWidths.insert(meter, meterWidth);
            else if (meterWidth >= wideWidths.value(meter)) {
                fail(phase + meter + QStringLiteral(" did not shrink with the transport"));
            }
        }
    }
    // Gain text must still fit at both ends of the real control's range.
    for (const auto& [slider, label] : gains) {
        for (int value : {-60, 12}) {
            const QString id = prefix + slider + QString::number(value);
            (void)invokeAndReceive(peer, id, slider, QStringLiteral("set-value"), value);
            const QJsonObject state = inspectWidget(peer, id + label, label);
            requireUnobscured(state, id + label);
            if (state.value(QStringLiteral("text")).toString() !=
                    (value == -60 ? QStringLiteral("-60.0 dB") : QStringLiteral("+12.0 dB")) ||
                widgetBounds(state).width() < state.value(QStringLiteral("minimum_width")).toInt()) {
                fail(id + QStringLiteral(" did not display its gain without clipping"));
            }
        }
        (void)invokeAndReceive(peer, prefix + slider + QStringLiteral("restore"), slider,
            QStringLiteral("set-value"), controlState(initial, slider).value(QStringLiteral("value")));
    }
    (void)invokeAndReceive(peer, prefix + QStringLiteral("monitor-restore"), monitor,
        QStringLiteral("set-checked"), originalMonitor);
    resizeWindow(peer, prefix + QStringLiteral("restore-window"),
        initial.window.value(QStringLiteral("width")).toInt(),
        initial.window.value(QStringLiteral("height")).toInt());
}

QJsonObject inputSourceSlot(
    const QJsonObject& performance,
    int requestedSlot)
{
    const QJsonArray sourceSlots = performance
        .value(QStringLiteral("input_source_router")).toObject()
        .value(QStringLiteral("slots")).toArray();
    for (const QJsonValue& value : sourceSlots) {
        const QJsonObject slot = value.toObject();
        if (slot.value(QStringLiteral("slot")).toInt(-1) == requestedSlot) {
            return slot;
        }
    }
    return {};
}

QJsonObject inputSourceSlot(const Snapshot& snapshot, int requestedSlot)
{
    return inputSourceSlot(snapshot.performance, requestedSlot);
}

QJsonObject inputPlugin(
    const QJsonObject& performance,
    const QString& kind,
    int requestedSlot)
{
    const QJsonArray plugins = performance
        .value(QStringLiteral("input_plugins")).toArray();
    for (const QJsonValue& value : plugins) {
        const QJsonObject plugin = value.toObject();
        if (plugin.value(QStringLiteral("kind")).toString() == kind &&
            plugin.value(QStringLiteral("slot")).toInt(-1) == requestedSlot) {
            return plugin;
        }
    }
    return {};
}

QJsonObject inputPlugin(
    const Snapshot& snapshot,
    const QString& kind,
    int requestedSlot)
{
    return inputPlugin(snapshot.performance, kind, requestedSlot);
}

Snapshot waitForControl(
    AutomationProcess& process,
    const QString& prefix,
    const QString& control,
    std::chrono::milliseconds timeout = 60s)
{
    const auto deadline = std::chrono::steady_clock::now() +
        jam2::test::deadmanTimeout(timeout);
    int attempt = 0;
    Snapshot latest;
    while (std::chrono::steady_clock::now() < deadline) {
        latest = snapshotControl(process,
            prefix + QStringLiteral("-%1").arg(attempt++), control);
        if (latest.controls.contains(control)) return latest;
    }
    fail(QStringLiteral("timed out waiting for control %1 in %2")
        .arg(control, prefix));
    return latest;
}

Snapshot waitForControlAbsent(
    AutomationProcess& process,
    const QString& prefix,
    const QString& control,
    std::chrono::milliseconds timeout = 60s)
{
    const auto deadline = std::chrono::steady_clock::now() +
        jam2::test::deadmanTimeout(timeout);
    int attempt = 0;
    Snapshot latest;
    while (std::chrono::steady_clock::now() < deadline) {
        latest = snapshotControl(process,
            prefix + QStringLiteral("-%1").arg(attempt++), control);
        if (!latest.controls.contains(control)) return latest;
    }
    fail(QStringLiteral("timed out waiting for control %1 to disappear in %2")
        .arg(control, prefix));
    return latest;
}

template <typename Predicate>
Snapshot waitForControlState(
    AutomationProcess& process,
    const QString& prefix,
    const QString& control,
    Predicate predicate,
    std::chrono::milliseconds timeout = 60s)
{
    const auto deadline = std::chrono::steady_clock::now() +
        jam2::test::deadmanTimeout(timeout);
    int attempt = 0;
    Snapshot latest;
    while (std::chrono::steady_clock::now() < deadline) {
        latest = snapshotControl(process,
            prefix + QStringLiteral("-%1").arg(attempt++), control);
        if (latest.controls.contains(control) &&
            predicate(controlState(latest, control), latest.performance)) {
            return latest;
        }
    }
    fail(QStringLiteral("timed out waiting for control state %1 in %2")
        .arg(control, prefix));
    return latest;
}

std::optional<QJsonObject> runtimeSnapshot(
    AutomationProcess& process,
    const QString& id)
{
    if (!send(process, {
            {QStringLiteral("type"), QStringLiteral("snapshot")},
            {QStringLiteral("id"), id},
            {QStringLiteral("cursor"), 0},
        })) {
        return std::nullopt;
    }
    QJsonObject event;
    if (!receive(process, QStringLiteral("snapshot"), event)) {
        return std::nullopt;
    }
    if (event.value(QStringLiteral("id")).toString() != id ||
        !event.value(QStringLiteral("jam")).isObject() ||
        !event.value(QStringLiteral("performance")).isObject()) {
        fail(QStringLiteral("runtime snapshot %1 omitted required state").arg(id));
        return std::nullopt;
    }
    return event;
}

template <typename Predicate>
bool waitForAll(
    FourPeerCoordinator& coordinator,
    const QString& description,
    Predicate predicate,
    std::array<QJsonObject, FourPeerCoordinator::kPeerCount>& states,
    std::chrono::milliseconds timeout = 90s)
{
    const auto deadline = std::chrono::steady_clock::now() +
        jam2::test::deadmanTimeout(timeout);
    int sequence = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        bool ready = true;
        for (std::size_t peer = 0; peer < states.size(); ++peer) {
            const auto state = runtimeSnapshot(
                coordinator.peer(peer),
                QStringLiteral("dialog-runtime-%1-%2")
                    .arg(peer + 1).arg(sequence));
            if (!state) return false;
            states[peer] = *state;
            ready = predicate(peer, *state) && ready;
        }
        if (ready) return true;
        ++sequence;
    }
    fail(QStringLiteral("timed out waiting for ") + description);
    for (std::size_t peer = 0; peer < states.size(); ++peer) {
        const QJsonObject jam = states[peer].value(QStringLiteral("jam")).toObject();
        const QJsonObject performance = states[peer]
            .value(QStringLiteral("performance")).toObject();
        std::cerr
            << "  peer-" << peer + 1 << " role=" << jam.value(QStringLiteral("role")).toString().toStdString()
            << " remotes=" << jam.value(QStringLiteral("remote_peer_count")).toInt(-1)
            << " active=" << jam.value(QStringLiteral("active_remote_peer_count")).toInt(-1)
            << " attached=" << jam.value(QStringLiteral("network_attachment_ready")).toBool()
            << " network=" << jam.value(QStringLiteral("network_running")).toBool()
            << " engine=" << performance.value(QStringLiteral("engine_running")).toBool()
            << " callbacks=" << performance.value(QStringLiteral("callbacks")).toInteger()
            << " playing=" << performance.value("global_transport_playing").toBool()
            << " prepared_playing=" << performance.value("prepared_source_playing").toBool()
            << " marker=" << states[peer].value("content").toObject().value("track_playhead_ms").toInteger()
            << " timeline=" << states[peer].value("content").toObject().value("track_timeline_frames").toInteger()
            << " seek_pending=" << states[peer].value("content").toObject().value("track_seek_pending_source_ms").toInteger()
            << " section_beats=" << states[peer].value("content").toObject().value("first_section").toObject().value("beats").toInt()
            << " layers=" << states[peer].value("content").toObject().value("overdub_layer_count").toInt()
            << " audible_layers=" << states[peer].value("content").toObject().value("audible_overdub_layer_count").toInt()
            << " takes=" << states[peer].value("content").toObject().value("retained_take_count").toInt()
            << " recording=" << states[peer].value("content").toObject().value("lane_recording_protected").toBool()
            << " mode=" << states[peer].value("content").toObject().value("track_record_mode").toInt()
            << " undo_steps="
            << states[peer].value("content").toObject().value("track_edit_undo_steps").toInt()
            << " undo_error="
            << states[peer].value("content").toObject().value("track_edit_error").toString().toStdString()
            << " failure=" << jam.value(QStringLiteral("failure")).toString().toStdString()
            << " startup_failure="
            << jam.value(QStringLiteral("last_startup_failure")).toString().toStdString() << '\n';
    }
    return false;
}

bool arrangementMatches(
    const Snapshot& snapshot,
    std::initializer_list<std::pair<int, int>> expectedSteps,
    bool loop,
    bool enabled,
    bool running,
    bool armed,
    const QString& context)
{
    const QJsonObject arrangement = snapshot.content
        .value(QStringLiteral("arrangement")).toObject();
    const QJsonArray steps = arrangement.value(QStringLiteral("steps")).toArray();
    bool matches = steps.size() == static_cast<qsizetype>(expectedSteps.size()) &&
        arrangement.value(QStringLiteral("loop")).toBool() == loop &&
        arrangement.value(QStringLiteral("enabled")).toBool() == enabled &&
        arrangement.value(QStringLiteral("running")).toBool() == running &&
        arrangement.value(QStringLiteral("armed")).toBool() == armed;
    qsizetype index = 0;
    for (const auto& [bank, repeats] : expectedSteps) {
        if (index >= steps.size()) {
            matches = false;
            break;
        }
        const QJsonObject step = steps.at(index).toObject();
        matches = matches &&
            step.value(QStringLiteral("bank")).toInt(-1) == bank &&
            step.value(QStringLiteral("repeats")).toInt(-1) == repeats;
        ++index;
    }
    if (!matches) {
        fail(QStringLiteral("%1 arrangement mismatch: %2")
            .arg(context,
                QString::fromUtf8(QJsonDocument(arrangement).toJson(
                    QJsonDocument::Compact))));
    }
    return matches;
}

void setArrangementRow(
    AutomationProcess& process,
    const QString& prefix,
    int row,
    int bank,
    int repeats)
{
    (void)invokeAndReceive(
        process,
        prefix + QStringLiteral("-section-%1").arg(row),
        QStringLiteral("looper.arrangement-dialog.row.%1.section").arg(row),
        QStringLiteral("set-index"),
        bank);
    (void)invokeAndReceive(
        process,
        prefix + QStringLiteral("-repeats-%1").arg(row),
        QStringLiteral("looper.arrangement-dialog.row.%1.repeats").arg(row),
        QStringLiteral("set-value"),
        repeats);
}

bool exerciseActiveCreatorWorkflows(
    FourPeerCoordinator& coordinator,
    std::array<QJsonObject, FourPeerCoordinator::kPeerCount>& states)
{
    auto& creator = coordinator.peer(0);

    (void)invokeAndReceive(creator, QStringLiteral("coverage-data-open"),
        QStringLiteral("application.data"), QStringLiteral("click"));
    const Snapshot dataDrawer = snapshotControl(
        creator, QStringLiteral("coverage-data-state"),
        QStringLiteral("application.data.close"));
    if (!dataDrawer.controls.contains(QStringLiteral("application.data.close")) ||
        !controlState(dataDrawer, QStringLiteral("application.data.close"))
            .value(QStringLiteral("visible")).toBool()) {
        fail(QStringLiteral("Data drawer did not expose its close action"));
    }
    (void)invokeAndReceive(creator, QStringLiteral("coverage-data-close"),
        QStringLiteral("application.data.close"), QStringLiteral("click"));

    (void)invokeAndReceive(creator, QStringLiteral("coverage-open-metronome"),
        QStringLiteral("workspace.open.metronome"), QStringLiteral("click"));
    const Snapshot sound = snapshotControl(
        creator, QStringLiteral("coverage-metronome-sound-state"),
        QStringLiteral("metronome.sound"));
    const QJsonObject soundState = controlState(sound, QStringLiteral("metronome.sound"));
    const int soundCount = soundState.value(QStringLiteral("count")).toInt();
    const int soundIndex = soundState.value(QStringLiteral("index")).toInt(-1);
    if (soundCount < 2 || soundIndex < 0) {
        fail(QStringLiteral("Metronome sound choices were not testable"));
    } else {
        (void)invokeAndReceive(creator, QStringLiteral("coverage-metronome-sound"),
            QStringLiteral("metronome.sound"), QStringLiteral("set-index"),
            (soundIndex + 1) % soundCount);
    }
    if (!send(creator, {
            {QStringLiteral("type"), QStringLiteral("test.metronome.tap-at")},
            {QStringLiteral("id"), QStringLiteral("coverage-metronome-tap-1")},
            {QStringLiteral("elapsed_ms"), 1000},
            {QStringLiteral("reset"), true},
        }) || !receiveApplied(creator, QStringLiteral("coverage-metronome-tap-1")) ||
        !send(creator, {
            {QStringLiteral("type"), QStringLiteral("test.metronome.tap-at")},
            {QStringLiteral("id"), QStringLiteral("coverage-metronome-tap-2")},
            {QStringLiteral("elapsed_ms"), 1300},
        }) || !receiveApplied(creator, QStringLiteral("coverage-metronome-tap-2"))) {
        return false;
    }
    const Snapshot tappedTempo = snapshotControl(
        creator, QStringLiteral("coverage-metronome-tapped-tempo"),
        QStringLiteral("metronome.bpm"));
    if (controlState(tappedTempo, QStringLiteral("metronome.bpm"))
            .value(QStringLiteral("value")).toInt() != 200) {
        fail(QStringLiteral("Tap Tempo did not apply the deterministic 300-ms interval"));
    }
    // Exercise the registered real button after proving the timer-owned behavior
    // through explicit timestamps.
    (void)invokeAndReceive(creator, QStringLiteral("coverage-metronome-tap-control"),
        QStringLiteral("metronome.tap"), QStringLiteral("click"));

    const Snapshot peers = snapshotAll(creator, QStringLiteral("coverage-peer-list"));
    QString remotePeerControl;
    for (auto it = peers.controls.cbegin(); it != peers.controls.cend(); ++it) {
        if (it.key().startsWith(QStringLiteral("performance.home.peer.")) &&
            !it.key().endsWith(QStringLiteral(".0"))) {
            remotePeerControl = it.key();
            break;
        }
    }
    if (remotePeerControl.isEmpty()) {
        fail(QStringLiteral("Performance home did not expose a remote peer selector"));
    } else {
        (void)invokeAndReceive(creator, QStringLiteral("coverage-select-peer"),
            remotePeerControl, QStringLiteral("click"));
        (void)invokeAndReceive(creator, QStringLiteral("coverage-peer-gain"),
            QStringLiteral("performance.peer-gain"), QStringLiteral("set-value"), -7);
    }

    (void)invokeAndReceive(creator, QStringLiteral("coverage-open-chords"),
        QStringLiteral("workspace.open.chords"), QStringLiteral("click"));
    const Snapshot beforeAddedSection = snapshotAll(
        creator, QStringLiteral("coverage-generate-before-section-add"));
    const int activeIdeaSection = beforeAddedSection.content
        .value(QStringLiteral("active_bank")).toInt(-1);
    const int originalSectionCount = beforeAddedSection.content
        .value(QStringLiteral("section_count")).toInt();
    (void)invokeAndReceive(creator, QStringLiteral("coverage-generate-add-section"),
        QStringLiteral("grid.chords.section.add"), QStringLiteral("click"));
    const Snapshot addedSection = snapshotAll(
        creator, QStringLiteral("coverage-generate-added-section"));
    if (activeIdeaSection < 0 ||
        addedSection.content.value(QStringLiteral("active_bank")).toInt(-1) != activeIdeaSection ||
        addedSection.content.value(QStringLiteral("section_count")).toInt() != originalSectionCount + 1 ||
        addedSection.content.value(QStringLiteral("chord_view_section")).toInt(-1) != originalSectionCount) {
        fail(QStringLiteral("Adding a section did not retain the active bank while selecting the new section for editing"));
    }
    (void)invokeAndReceive(creator, QStringLiteral("coverage-generate-open-performance"),
        QStringLiteral("workspace.close"), QStringLiteral("click"));
    openModal(creator, QStringLiteral("coverage-generate-active-open"),
        QStringLiteral("performance.home.idea.generate"));
    const Snapshot activeGenerate = snapshotAll(
        creator, QStringLiteral("coverage-generate-active-dialog"));
    requireControls(activeGenerate, QStringLiteral("Generate New Idea"), {
        "idea.generate-dialog.target-section", "idea.generate-dialog.cancel",
    });
    if (controlState(activeGenerate, QStringLiteral("idea.generate-dialog.target-section"))
            .value(QStringLiteral("index")).toInt(-1) != activeIdeaSection) {
        fail(QStringLiteral("Generate New Idea defaulted to the newly added section instead of the active section"));
    }
    closeModal(creator, QStringLiteral("coverage-generate-active-cancel"),
        QStringLiteral("idea.generate-dialog.cancel"));
    openModal(creator, QStringLiteral("coverage-catalog-active-open"),
        QStringLiteral("performance.home.idea.browse"));
    const Snapshot activeCatalog = snapshotAll(
        creator, QStringLiteral("coverage-catalog-active-dialog"));
    requireControls(activeCatalog, QStringLiteral("Groove Library"), {
        "idea.catalog-dialog.target-section", "idea.catalog-dialog.cancel",
    });
    if (controlState(activeCatalog, QStringLiteral("idea.catalog-dialog.target-section"))
            .value(QStringLiteral("index")).toInt(-1) != activeIdeaSection) {
        fail(QStringLiteral("Groove Library defaulted to the newly added section instead of the active section"));
    }
    closeModal(creator, QStringLiteral("coverage-catalog-active-cancel"),
        QStringLiteral("idea.catalog-dialog.cancel"));
    openModal(creator, QStringLiteral("coverage-continue-active-open"),
        QStringLiteral("performance.home.idea.continue"));
    const Snapshot activeContinuation = snapshotAll(
        creator, QStringLiteral("coverage-continue-active-dialog"));
    requireControls(activeContinuation, QStringLiteral("Continue Idea"), {
        "idea.continue-dialog.source", "idea.continue-dialog.target", "idea.continue-dialog.cancel",
    });
    if (controlState(activeContinuation, QStringLiteral("idea.continue-dialog.source"))
            .value(QStringLiteral("index")).toInt(-1) != activeIdeaSection ||
        controlState(activeContinuation, QStringLiteral("idea.continue-dialog.target"))
            .value(QStringLiteral("index")).toInt(-1) == activeIdeaSection) {
        fail(QStringLiteral("Continue Idea did not default to the active source and a different destination after adding a section"));
    }
    closeModal(creator, QStringLiteral("coverage-continue-active-cancel"),
        QStringLiteral("idea.continue-dialog.cancel"));
    const Snapshot cancelledGenerate = snapshotAll(
        creator, QStringLiteral("coverage-generate-active-cancelled"));
    if (cancelledGenerate.content.value(QStringLiteral("section_count")).toInt() != originalSectionCount + 1 ||
        cancelledGenerate.content.value(QStringLiteral("active_bank")).toInt(-1) != activeIdeaSection ||
        cancelledGenerate.content.value(QStringLiteral("song_model_sha256")) !=
            addedSection.content.value(QStringLiteral("song_model_sha256"))) {
        fail(QStringLiteral("Cancelling active-section idea dialogs changed the song or active section"));
    }
    (void)invokeAndReceive(creator, QStringLiteral("coverage-generate-return-chords"),
        QStringLiteral("workspace.open.chords"), QStringLiteral("click"));
    (void)invokeAndReceive(creator, QStringLiteral("coverage-generate-remove-added-section"),
        QStringLiteral("grid.chords.section.remove"), QStringLiteral("click"));
    openModal(creator, QStringLiteral("coverage-generate-open"),
        QStringLiteral("chords.idea.generate"));
    Snapshot generate = snapshotAll(creator, QStringLiteral("coverage-generate-dialog"));
    requireControls(generate, QStringLiteral("Generate Practice Idea"), {
        "idea.generate-dialog.target-section",
        "idea.generate-dialog.parts",
        "idea.generate-dialog.style",
        "idea.generate-dialog.length",
        "idea.generate-dialog.exact-bpm",
        "idea.generate-dialog.bpm",
        "idea.generate-dialog.complexity",
        "idea.generate-dialog.accept",
        "idea.generate-dialog.cancel",
    });
    if (controlState(generate, QStringLiteral("idea.generate-dialog.target-section"))
            .value(QStringLiteral("index")).toInt(-1) != activeIdeaSection) {
        fail(QStringLiteral("Chord-page idea generation did not default to the active section"));
    }
    (void)invokeAndReceive(creator, QStringLiteral("coverage-generate-exact-bpm"),
        QStringLiteral("idea.generate-dialog.exact-bpm"),
        QStringLiteral("set-checked"), true);
    (void)invokeAndReceive(creator, QStringLiteral("coverage-generate-bpm"),
        QStringLiteral("idea.generate-dialog.bpm"), QStringLiteral("set-value"), 123);
    (void)invokeAndReceive(creator, QStringLiteral("coverage-generate-length"),
        QStringLiteral("idea.generate-dialog.length"), QStringLiteral("set-index"), 1);
    closeModal(creator, QStringLiteral("coverage-generate-accept"),
        QStringLiteral("idea.generate-dialog.accept"));

    const auto generated = runtimeSnapshot(
        creator, QStringLiteral("coverage-generated-state"));
    if (!generated) return false;
    const QString generatedSong = generated->value(QStringLiteral("content")).toObject()
        .value(QStringLiteral("song_model_sha256")).toString();
    if (generatedSong.isEmpty() || !waitForAll(
            coordinator, QStringLiteral("modal-generated idea convergence"),
            [&generatedSong](std::size_t, const QJsonObject& state) {
                const QJsonObject content = state.value(QStringLiteral("content")).toObject();
                return content.value(QStringLiteral("song_model_sha256")).toString() ==
                        generatedSong &&
                    !content.value(QStringLiteral("first_section")).toObject()
                        .value(QStringLiteral("generated_kind")).toString().isEmpty();
            }, states)) {
        return false;
    }

    openModal(creator, QStringLiteral("coverage-details-open"),
        QStringLiteral("chords.idea.details"));
    const Snapshot details = snapshotAll(
        creator, QStringLiteral("coverage-details-dialog"));
    requireControls(details, QStringLiteral("Idea Details"), {
        "idea.details-dialog.toggle",
        "idea.details-dialog.close",
    });
    (void)invokeAndReceive(creator, QStringLiteral("coverage-details-toggle"),
        QStringLiteral("idea.details-dialog.toggle"), QStringLiteral("click"));
    closeModal(creator, QStringLiteral("coverage-details-close"),
        QStringLiteral("idea.details-dialog.close"));

    openModal(creator, QStringLiteral("coverage-continue-open"),
        QStringLiteral("chords.idea.continue"));
    const Snapshot continuation = snapshotAll(
        creator, QStringLiteral("coverage-continue-dialog"));
    requireControls(continuation, QStringLiteral("Continue Idea"), {
        "idea.continue-dialog.source",
        "idea.continue-dialog.target",
        "idea.continue-dialog.accept",
        "idea.continue-dialog.cancel",
    });
    if (controlState(continuation, QStringLiteral("idea.continue-dialog.source"))
            .value(QStringLiteral("index")).toInt(-1) != activeIdeaSection ||
        controlState(continuation, QStringLiteral("idea.continue-dialog.target"))
            .value(QStringLiteral("index")).toInt(-1) == activeIdeaSection ||
        !controlState(continuation, QStringLiteral("idea.continue-dialog.accept"))
            .value(QStringLiteral("enabled")).toBool()) {
        fail(QStringLiteral("Chord-page Continue Idea did not default to the populated active source and a different destination"));
    }
    (void)invokeAndReceive(creator, QStringLiteral("coverage-continue-source"),
        QStringLiteral("idea.continue-dialog.source"), QStringLiteral("set-index"), 0);
    (void)invokeAndReceive(creator, QStringLiteral("coverage-continue-target"),
        QStringLiteral("idea.continue-dialog.target"), QStringLiteral("set-index"), 1);
    closeModal(creator, QStringLiteral("coverage-continue-accept"),
        QStringLiteral("idea.continue-dialog.accept"));

    openModal(creator, QStringLiteral("coverage-catalog-open"),
        QStringLiteral("chords.idea.browse"));
    const Snapshot catalog = snapshotAll(
        creator, QStringLiteral("coverage-catalog-dialog"));
    requireControls(catalog, QStringLiteral("Groove Library"), {
        "idea.catalog-dialog.style",
        "idea.catalog-dialog.profile",
        "idea.catalog-dialog.catalog",
        "idea.catalog-dialog.target-section",
        "idea.catalog-dialog.length",
        "idea.catalog-dialog.preview",
        "idea.catalog-dialog.accept",
        "idea.catalog-dialog.cancel",
    });
    if (controlState(catalog, QStringLiteral("idea.catalog-dialog.target-section"))
            .value(QStringLiteral("index")).toInt(-1) != activeIdeaSection) {
        fail(QStringLiteral("Chord-page Groove Library did not default to the active section"));
    }
    const QJsonObject preview = controlState(
        catalog, QStringLiteral("idea.catalog-dialog.preview"));
    if (preview.value(QStringLiteral("enabled")).toBool()) {
        (void)invokeAndReceive(creator, QStringLiteral("coverage-preview-play"),
            QStringLiteral("idea.catalog-dialog.preview"), QStringLiteral("click"));
        (void)waitForControlState(creator,
            QStringLiteral("coverage-preview-playing"),
            QStringLiteral("idea.catalog-dialog.preview"),
            [](const QJsonObject& state, const QJsonObject&) {
                return state.value(QStringLiteral("text")).toString() ==
                    QStringLiteral("STOP PREVIEW");
            });
        (void)invokeAndReceive(creator, QStringLiteral("coverage-preview-stop"),
            QStringLiteral("idea.catalog-dialog.preview"), QStringLiteral("click"));
        (void)waitForControlState(creator,
            QStringLiteral("coverage-preview-stopped"),
            QStringLiteral("idea.catalog-dialog.preview"),
            [](const QJsonObject& state, const QJsonObject&) {
                return state.value(QStringLiteral("text")).toString() ==
                    QStringLiteral("PREVIEW 4 BARS");
            });
    }
    closeModal(creator, QStringLiteral("coverage-catalog-accept"),
        QStringLiteral("idea.catalog-dialog.accept"));

    (void)invokeAndReceive(creator, QStringLiteral("coverage-section-expand-for-trim"),
        QStringLiteral("grid.chord.section.expand"), QStringLiteral("click"));
    openModal(creator, QStringLiteral("coverage-section-trim-open"),
        QStringLiteral("grid.chords.section.trim"));
    const Snapshot trim = snapshotAll(
        creator, QStringLiteral("coverage-section-trim-dialog"));
    requireControls(trim, QStringLiteral("Trim Section"), {
        "song.section-trim-dialog.confirm",
        "song.section-trim-dialog.cancel",
    });
    closeModal(creator, QStringLiteral("coverage-section-trim-confirm"),
        QStringLiteral("song.section-trim-dialog.confirm"));

    openModal(creator, QStringLiteral("coverage-section-shrink-open"),
        QStringLiteral("grid.chord.section.shrink"));
    const Snapshot shrink = snapshotAll(
        creator, QStringLiteral("coverage-section-shrink-dialog"));
    requireControls(shrink, QStringLiteral("Remove One Bar"), {
        "song.section-shrink-dialog.confirm",
        "song.section-shrink-dialog.cancel",
    });
    closeModal(creator, QStringLiteral("coverage-section-shrink-confirm"),
        QStringLiteral("song.section-shrink-dialog.confirm"));

    openModal(creator, QStringLiteral("coverage-reference-open"),
        QStringLiteral("chords.idea.generate-wav"));
    const Snapshot reference = snapshotAll(
        creator, QStringLiteral("coverage-reference-dialog"));
    requireControls(reference, QStringLiteral("Generate Reference WAVs"), {
        "idea.reference-dialog.drums",
        "idea.reference-dialog.chords",
        "idea.reference-dialog.voicing",
        "idea.reference-dialog.drum-kit",
        "idea.reference-dialog.accept",
        "idea.reference-dialog.cancel",
    });
    const QString initialReferenceSummary = inspectWidget(
        creator, QStringLiteral("reference-summary"), QStringLiteral("PracticeReferenceSummary"))
        .value(QStringLiteral("text")).toString();
    const QStringList referenceIds = initialReferenceSummary.section(
        QStringLiteral(" -> "), 1).section(QLatin1Char(' '), 1).split(QLatin1Char(','));
    if (!initialReferenceSummary.contains(QStringLiteral(" -> Section")) ||
        initialReferenceSummary.section(QLatin1Char(' '), 0, 0).toInt() != referenceIds.size() ||
        referenceIds.contains(QStringLiteral("-"))) {
        fail(QStringLiteral("Reference dialog did not expose its populated section count and IDs: %1")
            .arg(initialReferenceSummary));
    }
    const std::array<const char*, 5> referenceLayers{
        "idea.reference-dialog.chords", "idea.reference-dialog.drums",
        "idea.reference-dialog.melody", "idea.reference-dialog.bass",
        "idea.reference-dialog.support"};
    for (const char* layer : referenceLayers) {
        const QString id = QString::fromLatin1(layer);
        if (controlState(reference, id).value(QStringLiteral("enabled")).toBool()) {
            (void)invokeAndReceive(creator, QStringLiteral("reference-clear-") + id,
                id, QStringLiteral("set-checked"), false);
        }
    }
    const Snapshot noReferences = snapshotAll(
        creator, QStringLiteral("coverage-reference-none"));
    if (inspectWidget(creator, QStringLiteral("reference-empty-summary"), QStringLiteral("PracticeReferenceSummary"))
            .value(QStringLiteral("text")).toString() != QStringLiteral("0 sections -> Sections -") ||
        controlState(noReferences, QStringLiteral("idea.reference-dialog.accept"))
            .value(QStringLiteral("enabled")).toBool()) {
        fail(QStringLiteral("Clearing reference layers did not update the summary and disable Render"));
    }
    for (const char* layer : referenceLayers) {
        const QString id = QString::fromLatin1(layer);
        if (controlState(reference, id).value(QStringLiteral("enabled")).toBool()) {
            (void)invokeAndReceive(creator, QStringLiteral("reference-restore-") + id,
                id, QStringLiteral("set-checked"),
                controlState(reference, id).value(QStringLiteral("checked")));
        }
    }
    const Snapshot restoredReferences = snapshotAll(
        creator, QStringLiteral("coverage-reference-restored"));
    if (inspectWidget(creator, QStringLiteral("reference-restored-summary"), QStringLiteral("PracticeReferenceSummary"))
            .value(QStringLiteral("text")).toString() != initialReferenceSummary ||
        !controlState(restoredReferences, QStringLiteral("idea.reference-dialog.accept"))
            .value(QStringLiteral("enabled")).toBool()) {
        fail(QStringLiteral("Restoring reference layers did not restore the section summary and Render"));
    }
    closeModal(creator, QStringLiteral("coverage-reference-accept"),
        QStringLiteral("idea.reference-dialog.accept"));

    if (!waitForAll(coordinator, QStringLiteral("reference WAV render and sharing"),
            [](std::size_t, const QJsonObject& state) {
                const QJsonObject content = state.value(QStringLiteral("content")).toObject();
                if (content.value(QStringLiteral("file_tasks_active")).toInt() != 0 ||
                    content.value(QStringLiteral("lane_count")).toInt() <= 0 ||
                    content.value(QStringLiteral("pending_asset_count")).toInt() != 0) {
                    return false;
                }
                const QJsonArray available =
                    content.value(QStringLiteral("asset_available")).toArray();
                return std::any_of(available.cbegin(), available.cend(),
                    [](const QJsonValue& value) { return value.toBool(); });
            }, states, 60s)) {
        return false;
    }

    (void)invokeAndReceive(creator, QStringLiteral("coverage-open-looper"),
        QStringLiteral("workspace.open.looper"), QStringLiteral("click"));
    const Snapshot looper = snapshotAll(
        creator, QStringLiteral("coverage-looper-with-reference"));
    QString regionControl;
    for (auto it = looper.controls.cbegin(); it != looper.controls.cend(); ++it) {
        if (it.key().startsWith(QStringLiteral("looper.lane.")) &&
            it.key().endsWith(QStringLiteral(".region"))) {
            regionControl = it.key();
            break;
        }
    }
    if (regionControl.isEmpty()) {
        fail(QStringLiteral("Rendered reference WAV did not expose a lane region control"));
    } else {
        const QString lanePrefix = regionControl.left(
            regionControl.size() - QStringLiteral("region").size());
        (void)invokeAndReceive(creator, QStringLiteral("coverage-lane-select"),
            lanePrefix + QStringLiteral("select"), QStringLiteral("click"));
        (void)invokeAndReceive(creator, QStringLiteral("coverage-lane-gain"),
            lanePrefix + QStringLiteral("gain"), QStringLiteral("set-value"), -3.0);
        (void)invokeAndReceive(creator, QStringLiteral("coverage-lane-region"),
            regionControl, QStringLiteral("set-region"),
            QJsonObject{
                {QStringLiteral("start_frame"), 64},
                {QStringLiteral("source_start_frame"), 0},
                {QStringLiteral("source_end_frame"), 64},
            });
    }

    (void)invokeAndReceive(creator, QStringLiteral("coverage-clear-open-chords"),
        QStringLiteral("workspace.open.chords"), QStringLiteral("click"));
    const Snapshot beforeClearSectionAdd = snapshotAll(
        creator, QStringLiteral("coverage-clear-before-section-add"));
    const int clearSectionCount = beforeClearSectionAdd.content
        .value(QStringLiteral("section_count")).toInt();
    (void)invokeAndReceive(creator, QStringLiteral("coverage-clear-add-section"),
        QStringLiteral("grid.chords.section.add"), QStringLiteral("click"));
    if (!waitForAll(coordinator, QStringLiteral("added section and bank convergence"),
            [clearSectionCount](std::size_t, const QJsonObject& state) {
                const auto content = state.value("content").toObject();
                return content.value("section_count").toInt() == clearSectionCount + 1 &&
                    content.value("bank_count").toInt() == clearSectionCount + 1;
            }, states)) return false;
    const QString newSectionChord = QStringLiteral("grid.chord.section.%1.beat.0.chord")
        .arg(clearSectionCount);
    (void)invokeAndReceive(creator, QStringLiteral("coverage-clear-new-section-chord"),
        newSectionChord, QStringLiteral("set-text"), QStringLiteral("Dm7"));
    const Snapshot beforeCurrentClear = snapshotAll(
        creator, QStringLiteral("coverage-clear-before-current"));
    if (beforeCurrentClear.content.value(QStringLiteral("active_bank")).toInt(-1) != 0 ||
        beforeCurrentClear.content.value(QStringLiteral("chord_view_section")).toInt(-1) != clearSectionCount ||
        beforeCurrentClear.content.value(QStringLiteral("first_section")).toObject()
            .value(QStringLiteral("generated_kind")).toString().isEmpty() ||
        controlState(beforeCurrentClear, newSectionChord).value(QStringLiteral("text")).toString() != QStringLiteral("Dm7")) {
        fail(QStringLiteral("Clear Idea regression needs a populated active A and a different newly added section selected for editing"));
    }
    QSet<QString> activeReferenceIds;
    QSet<QString> retainedLaneIds;
    const QJsonArray beforeLaneIds = beforeCurrentClear.content.value(QStringLiteral("lane_ids")).toArray();
    const QJsonArray beforeLaneNames = beforeCurrentClear.content.value(QStringLiteral("lane_names")).toArray();
    const QJsonArray beforeLaneBanks = beforeCurrentClear.content.value(QStringLiteral("lane_banks")).toArray();
    const QStringList activeReferenceNames{
        QStringLiteral("Section A Chords"), QStringLiteral("Section A Drums"),
        QStringLiteral("Section A Melody"), QStringLiteral("Section A Bass"), QStringLiteral("Section A Support")};
    for (int index = 0; index < beforeLaneIds.size(); ++index) {
        const QString id = beforeLaneIds.at(index).toString();
        if (beforeLaneBanks.at(index).toString() == QStringLiteral("A") &&
            activeReferenceNames.contains(beforeLaneNames.at(index).toString())) {
            activeReferenceIds.insert(id);
        } else {
            retainedLaneIds.insert(id);
        }
    }
    if (activeReferenceIds.isEmpty() || retainedLaneIds.isEmpty()) {
        fail(QStringLiteral("Clear Idea regression needs active generated references and tracks to retain"));
    }
    openModal(creator, QStringLiteral("coverage-idea-clear-cancel-open"),
        QStringLiteral("performance.home.idea.clear"));
    const Snapshot clearIdea = snapshotAll(
        creator, QStringLiteral("coverage-idea-clear-dialog"));
    requireControls(clearIdea, QStringLiteral("Clear Idea"), {
        "idea.clear-dialog.current-section",
        "idea.clear-dialog.all-sections",
        "idea.clear-dialog.cancel",
    });
    closeModal(creator, QStringLiteral("coverage-idea-clear-cancel"),
        QStringLiteral("idea.clear-dialog.cancel"));
    const Snapshot cancelledClear = snapshotAll(
        creator, QStringLiteral("coverage-clear-cancelled"));
    if (cancelledClear.content.value(QStringLiteral("song_model_sha256")) !=
            beforeCurrentClear.content.value(QStringLiteral("song_model_sha256")) ||
        cancelledClear.content.value(QStringLiteral("lane_ids")) !=
            beforeCurrentClear.content.value(QStringLiteral("lane_ids"))) {
        fail(QStringLiteral("Cancelling Clear Idea changed notes or track ownership"));
    }
    openModal(creator, QStringLiteral("coverage-idea-clear-current-open"),
        QStringLiteral("performance.home.idea.clear"));
    closeModal(creator, QStringLiteral("coverage-idea-clear-current-confirm"),
        QStringLiteral("idea.clear-dialog.current-section"));
    const Snapshot currentCleared = snapshotAll(
        creator, QStringLiteral("coverage-clear-current-result"));
    const QJsonObject firstCleared = currentCleared.content.value(QStringLiteral("first_section")).toObject();
    if (!firstCleared.value(QStringLiteral("chord_0")).toString().isEmpty() ||
        !firstCleared.value(QStringLiteral("generated_kind")).toString().isEmpty() ||
        firstCleared.value(QStringLiteral("id")) != beforeCurrentClear.content
            .value(QStringLiteral("first_section")).toObject().value(QStringLiteral("id")) ||
        currentCleared.content.value(QStringLiteral("active_bank")).toInt(-1) != 0 ||
        controlState(currentCleared, newSectionChord).value(QStringLiteral("text")).toString() != QStringLiteral("Dm7")) {
        fail(QStringLiteral("Current Section did not clear active A while retaining the newly added section and section identity"));
    }
    QSet<QString> afterLaneIds;
    for (const QJsonValue& id : currentCleared.content.value(QStringLiteral("lane_ids")).toArray()) {
        afterLaneIds.insert(id.toString());
    }
    if (afterLaneIds.intersects(activeReferenceIds)) {
        fail(QStringLiteral("Current Section retained active generated references"));
    }
    if (afterLaneIds != retainedLaneIds) {
        fail(QStringLiteral("Current Section changed custom tracks or references from other sections"));
    }
    const QString clearedChords = firstCleared.value(QStringLiteral("chord_fingerprint")).toString();
    const QString clearedBeats = firstCleared.value(QStringLiteral("beat_fingerprint")).toString();
    if (!waitForAll(coordinator, QStringLiteral("active-section idea clear convergence"),
            [&clearedChords, &clearedBeats](std::size_t, const QJsonObject& state) {
                const auto section = state.value(QStringLiteral("content")).toObject()
                    .value(QStringLiteral("first_section")).toObject();
                return section.value(QStringLiteral("chord_fingerprint")).toString() == clearedChords &&
                    section.value(QStringLiteral("beat_fingerprint")).toString() == clearedBeats &&
                    section.value(QStringLiteral("generated_kind")).toString().isEmpty();
            }, states)) {
        for (const auto& state : states) {
            const auto content = state.value(QStringLiteral("content")).toObject();
            std::cerr << "clear state=" << QJsonDocument(content.value(QStringLiteral("first_section")).toObject()).toJson(QJsonDocument::Compact).constData()
                << " policy=" << QJsonDocument(state.value(QStringLiteral("jam")).toObject().value(QStringLiteral("policy")).toObject()).toJson(QJsonDocument::Compact).constData() << '\n';
        }
        return false;
    }
    openModal(creator, QStringLiteral("coverage-idea-clear-all-open"),
        QStringLiteral("performance.home.idea.clear"));
    closeModal(creator, QStringLiteral("coverage-idea-clear-confirm"),
        QStringLiteral("idea.clear-dialog.all-sections"));
    const Snapshot allCleared = snapshotAll(creator, QStringLiteral("coverage-clear-all-result"));
    if (!controlState(allCleared, newSectionChord).value(QStringLiteral("text")).toString().isEmpty()) {
        fail(QStringLiteral("All Sections did not clear the newly added section"));
    }
    (void)invokeAndReceive(creator, QStringLiteral("coverage-clear-remove-added-section"),
        QStringLiteral("grid.chords.section.remove"), QStringLiteral("click"));

    if (!waitForAll(coordinator, QStringLiteral("removed section and cleared idea convergence"),
            [clearSectionCount](std::size_t, const QJsonObject& state) {
                const auto content = state.value("content").toObject();
                return content.value("section_count").toInt() == clearSectionCount &&
                    content.value("bank_count").toInt() == clearSectionCount &&
                    content.value("first_section").toObject().value("generated_kind").toString().isEmpty();
            }, states)) return false;

    openModal(creator, QStringLiteral("coverage-new-jam-open"),
        QStringLiteral("session.new"));
    const Snapshot newJam = snapshotAll(
        creator, QStringLiteral("coverage-new-jam-dialog"));
    requireControls(newJam, QStringLiteral("New Jam"), {
        "session.new-dialog.save",
        "session.new-dialog.discard",
        "session.new-dialog.cancel",
    });
    closeModal(creator, QStringLiteral("coverage-new-jam-cancel"),
        QStringLiteral("session.new-dialog.cancel"));

    (void)closeWindowAndReceive(
        creator, QStringLiteral("coverage-window-close-open"));
    const Snapshot closeWindow = snapshotAll(
        creator, QStringLiteral("coverage-window-close-dialog"));
    requireControls(closeWindow, QStringLiteral("Close Jam2"), {
        "application.close-dialog.save",
        "application.close-dialog.discard",
        "application.close-dialog.cancel",
    });
    closeModal(creator, QStringLiteral("coverage-window-close-cancel"),
        QStringLiteral("application.close-dialog.cancel"));
    return failures == 0;
}

bool exerciseLoopbackLaneWorkflow(
    AutomationProcess& peer, const QString& prefix, bool runtimePrepared = false)
{
    if (!runtimePrepared) {
        closeModal(peer, prefix + "initial-cancel", QStringLiteral("application.local-engine.cancel"));
        const auto prepare = prefix + "prepare";
        if (!send(peer, {
                {QStringLiteral("type"), QStringLiteral("jam.dialog-runtime.prepare")},
                {QStringLiteral("id"), prepare},
                {QStringLiteral("test_input"), QStringLiteral("silence")},
            }) || !receiveApplied(peer, prepare)) return false;
    }
    if (!invokeAndReceive(peer, prefix + "track", QStringLiteral("workspace.open.looper"), "click")) return false;
    const auto before = runtimeSnapshot(peer, prefix + "before");
    if (!before) return false;
    const int initialLaneCount = before->value("content").toObject().value("lane_count").toInt();

    // Exercise Cancel before the actual modal -> armed -> capture -> imported
    // transition through the real controls, without choosing an OS/backend.
    openModal(peer, prefix + "cancel-open", QStringLiteral("looper.lane.0.arm"));
    (void)invokeAndReceive(peer, prefix + "cancel-mode",
        QStringLiteral("looper.recording-dialog.mode"), "set-index", 2);
    closeModal(peer, prefix + "cancel", QStringLiteral("looper.recording-dialog.cancel"));
    auto state = runtimeSnapshot(peer, prefix + "cancel-state");
    if (!state || state->value("content").toObject().value("loopback_recording_running").toBool() ||
        state->value("content").toObject().value("lane_recording_local_phase").toString() != "idle") {
        fail(prefix + "cancel started capture");
        return false;
    }
    openModal(peer, prefix + "arm-open", QStringLiteral("looper.lane.0.arm"));
    (void)invokeAndReceive(peer, prefix + "mode", QStringLiteral("looper.recording-dialog.mode"), "set-index", 2);
    const auto dialog = snapshotAll(peer, prefix + "loopback-dialog");
    if (!controlState(dialog, QStringLiteral("looper.recording-dialog.arm")).value("enabled").toBool()) {
        fail(prefix + "loopback arm was disabled");
        return false;
    }
    closeModal(peer, prefix + "arm", QStringLiteral("looper.recording-dialog.arm"));
    (void)invokeAndReceive(peer, prefix + "manual", QStringLiteral("looper.recording.manual-stop"), "set-checked", true);
    (void)invokeAndReceive(peer, prefix + "count-in", QStringLiteral("looper.recording.count-in"), "set-checked", false);
    if (!invokeAndReceive(peer, prefix + "record", QStringLiteral("looper.recording.start-stop"), "click")) return false;

    const auto deadline = std::chrono::steady_clock::now() + jam2::test::deadmanTimeout(30s);
    QJsonObject content;
    int attempt = 0;
    while (std::chrono::steady_clock::now() < deadline) {
        state = runtimeSnapshot(peer, prefix + QStringLiteral("import-%1").arg(attempt++));
        if (!state) return false;
        content = state->value("content").toObject();
        if (content.value("lane_recording_import_failures").toInteger() > 0) break;
        const auto hashes = content.value("asset_hashes").toArray();
        const auto available = content.value("asset_available").toArray();
        if (!content.value("loopback_recording_running").toBool() &&
            !hashes.isEmpty() && !hashes.first().toString().isEmpty() &&
            !available.isEmpty() && available.first().toBool()) break;
    }
    const auto paths = content.value("lane_paths").toArray();
    const auto captured = content.value("loopback_capture_path").toString();
    const auto wav = jam2::wav::inspect_pcm16_file(captured.toStdString());
    if (paths.size() != initialLaneCount || paths.isEmpty() || paths.first().toString() != captured || !wav ||
        wav.info.channels != 1 || wav.info.frames != 64 ||
        content.value("lane_recording_import_last_hash").toString().isEmpty() ||
        content.value("lane_recording_import_status").toString() != "attached") {
        fail(prefix + QStringLiteral("recording did not import a valid WAV into the armed lane: %1")
            .arg(QString::fromUtf8(QJsonDocument(QJsonObject{
                {"import_status", content.value("lane_recording_import_status")},
                {"hash", content.value("lane_recording_import_last_hash")},
                {"paths", paths}, {"capture", captured},
            }).toJson(QJsonDocument::Compact))));
        return false;
    }
    QFile file(captured);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(static_cast<qint64>(wav.info.data_offset)) ||
        file.read(2) != QByteArray::fromHex("0010")) {
        fail(prefix + "imported loopback WAV omitted the captured samples");
        return false;
    }
    return true;
}

bool exerciseLoopbackSharing(
    FourPeerCoordinator& coordinator,
    LoopbackPortReservations& reservations,
    const std::array<quint16, FourPeerCoordinator::kPeerCount>& ports,
    bool automatic, bool toolbarChecks = false)
{
    for (std::size_t peer = 0; peer < FourPeerCoordinator::kPeerCount; ++peer) {
        const QString prefix = QStringLiteral("loopback-sync-%1-").arg(peer + 1);
        closeModal(coordinator.peer(peer), prefix + "cancel-local",
            QStringLiteral("application.local-engine.cancel"));
        const QString id = prefix + "prepare";
        if (!send(coordinator.peer(peer), {
                {"type", "jam.dialog-runtime.prepare"}, {"id", id},
                {"test_input", "silence"},
            }) || !receiveApplied(coordinator.peer(peer), id)) return false;
    }
    reservations.release();
    QJsonObject created;
    if (!send(coordinator.peer(0), {
            {"type", "jam.create"}, {QStringLiteral("name"), QStringLiteral("Alex")}, {"id", "loopback-create"},
            {"port", ports[0]}, {"test_input", "silence"},
        }) || !receiveApplied(coordinator.peer(0), "loopback-create", &created)) return false;
    const QString invite = created.value("invite_url").toString();
    if (invite.isEmpty()) {
        fail("loopback creator omitted invite URL");
        return false;
    }
    for (std::size_t peer = 1; peer < FourPeerCoordinator::kPeerCount; ++peer) {
        const QString id = QStringLiteral("loopback-join-%1").arg(peer + 1);
        if (!send(coordinator.peer(peer), {
                {"type", "jam.join"}, {QStringLiteral("name"), QStringLiteral("Alex")}, {"id", id}, {"port", ports[peer]},
                {"invite_url", invite}, {"test_input", "silence"},
            }) || !receiveApplied(coordinator.peer(peer), id)) return false;
    }
    std::array<QJsonObject, FourPeerCoordinator::kPeerCount> states;
    if (!waitForAll(coordinator, "four connected loopback peers",
            [](std::size_t, const QJsonObject& state) {
                const auto jam = state.value("jam").toObject();
                return jam.value("remote_peer_count").toInt() == 3 &&
                    jam.value("active_remote_peer_count").toInt() == 3 &&
                    jam.value("network_attachment_ready").toBool() &&
                    state.value("content").toObject().value("arrangement_revision").toInteger() > 0;
            }, states, 30s)) return false;
    if (!send(coordinator.peer(0), {
            {"type", "jam.policy"}, {"id", "loopback-policy"},
            {"track_lanes", true}, {"auto_share_wavs", automatic},
            {"global_playback", true}, {"recordings", true},
            {"generated_ideas", "full"}, {"metronome_state", false},
        }) || !receiveApplied(coordinator.peer(0), "loopback-policy") ||
        !waitForAll(coordinator, "loopback WAV sharing policy",
            [automatic](std::size_t, const QJsonObject& state) {
                return state.value("jam").toObject().value("policy").toObject()
                    .value("auto_share_wavs").toBool() == automatic;
            }, states, 30s)) return false;

    if (toolbarChecks) {
        for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
            auto& peer = coordinator.peer(index);
            const auto prefix = QStringLiteral("toolbar-%1-").arg(index);
            if (!invokeAndReceive(peer, prefix + "open", "workspace.open.looper", "click")) return false;
            if (!invokeAndReceive(peer, prefix + "select-unarmed", "looper.lane.0.select", "click") ||
                !invokeAndReceive(peer, prefix + "record-shortcut-unarmed", "looper.recording.keep-metronome", "key-press", "Ctrl+R")) return false;
            QJsonObject removedPhase;
            if (!send(peer, {{"type", "widget.inspect"}, {"id", prefix + "phase-absent"}, {"object_name", "RecordingPhase"}}) ||
                !receive(peer, "command_rejected", removedPhase)) return false;
            const auto view = snapshotAll(peer, prefix + "initial");
            for (const char* id : {"looper.edit.select", "looper.edit.new-take", "looper.grid-lock",
                     "looper.recording.count-in", "looper.recording.count-in-metronome",
                     "looper.recording.keep-metronome", "looper.recording.manual-stop"}) {
                if (!controlState(view, QString::fromLatin1(id)).value("checked").toBool()) {
                    fail(prefix + QStringLiteral("track default must be enabled: ") + id);
                    return false;
                }
            }
            if (controlState(view, "looper.recording.count-in-bars").value("value").toInt() != 1 ||
                controlState(view, "looper.recording.duration").value("enabled").toBool() ||
                controlState(view, "looper.edit.split").value("checked").toBool() ||
                controlState(view, "looper.edit.comp").value("checked").toBool()) {
                fail(prefix + "track defaults require Select, a one-bar count-in and recording until stopped");
                return false;
            }
            if (view.controls.contains(QStringLiteral("looper.sharing-tools")) ||
                !controlState(view, QStringLiteral("looper.share-now")).value("enabled").toBool() ||
                controlState(view, QStringLiteral("looper.edit.record")).value("enabled").toBool() ||
                view.content.value("lane_recording_local_phase").toString() != "idle" ||
                view.content.value("lane_recording_protected").toBool() ||
                view.content.value("loopback_recording_running").toBool()) {
                fail("toolbar must replace Sharing, allow Force Sync, and require an armed track for Record");
                return false;
            }
            for (const auto* id : {"looper.export", "looper.share-now", "looper.recording.count-in",
                     "looper.recording.count-in-metronome", "looper.recording.keep-metronome",
                     "looper.recording.manual-stop", "looper.recording.duration"}) {
                if (QString::fromLatin1(id) == QStringLiteral("looper.recording.duration"))
                    requireUnobscured(controlState(view, QString::fromLatin1(id)), prefix + id);
                else
                    requireToolbarButtonUnobscured(controlState(view, QString::fromLatin1(id)), prefix + id);
            }
            if (index == 0) {
                for (int width : {1440, 1280}) {
                    const auto compactId = prefix + QString::number(width);
                    resizeWindow(peer, compactId, width, 720);
                    const auto compact = snapshotAll(peer, compactId + "-controls");
                    const int top = widgetBounds(controlState(compact, "looper.edit.undo")).top();
                    for (const char* id : {"looper.edit.undo", "looper.edit.comp", "looper.edit.copy",
                             "looper.edit.record-settings", "looper.edit.punch", "looper.edit.record",
                             "looper.export", "looper.share-now", "looper.grid-lock", "looper.timeline.zoom-in"}) {
                        const auto control = controlState(compact, QString::fromLatin1(id));
                        requireToolbarButtonUnobscured(control, compactId + id);
                        if (widgetBounds(control).top() != top) {
                            fail(compactId + " toolbar should fit on one row");
                            return false;
                        }
                    }
                    for (const char* id : {"looper.recording.count-in-bars", "looper.recording.duration"})
                        requireUnobscured(controlState(compact, QString::fromLatin1(id)), compactId + id);
                }
                resizeWindow(peer, prefix + "restore-size", view.window.value("width").toInt(), view.window.value("height").toInt());
            }
            if (!invokeAndReceive(peer, prefix + "no-count-in", "looper.recording.count-in", "set-checked", false)) return false;
            const auto noCount = snapshotAll(peer, prefix + "no-count-state");
            if (controlState(noCount, QStringLiteral("looper.recording.count-in-bars")).value("enabled").toBool() ||
                controlState(noCount, QStringLiteral("looper.recording.count-in-metronome")).value("enabled").toBool()) return false;
            if (!invokeAndReceive(peer, prefix + "count-in", "looper.recording.count-in", "set-checked", true)) return false;
        }
        auto& creator = coordinator.peer(0);
        openModal(creator, "toolbar-export", QStringLiteral("looper.export"));
        const auto exportDialog = snapshotAll(creator, "toolbar-export-modal");
        requireControls(exportDialog, "Toolbar Export", {"looper.export-dialog.scope", "looper.export-dialog.cancel"});
        closeModal(creator, "toolbar-export-cancel", QStringLiteral("looper.export-dialog.cancel"));
        if (!invokeAndReceive(creator, "punch-arm", "looper.lane.0.arm", "click") ||
            !invokeAndReceive(creator, "punch-enable", "looper.edit.punch", "click")) return false;
        openModal(creator, "punch-without-range", QStringLiteral("looper.edit.record"));
        const auto punchDialog = snapshotAll(creator, "punch-range-required");
        requireControls(punchDialog, "Missing punch range", {"looper.punch-range-dialog.ok"});
        if (punchDialog.content.value("loopback_recording_running").toBool() ||
            punchDialog.content.value("lane_recording_protected").toBool()) {
            fail("missing punch range must not start a capture or lock the shared recording group");
            return false;
        }
        closeModal(creator, "punch-range-dismiss", QStringLiteral("looper.punch-range-dialog.ok"));
        if (!invokeAndReceive(creator, "punch-disable", "looper.edit.punch", "click") ||
            !invokeAndReceive(creator, "punch-disarm", "looper.lane.0.arm", "click")) return false;
        if (!invokeAndReceive(creator, "empty-play-from-zero", "performance.track-toggle", "click")) return false;
        if (!waitForAll(coordinator, "empty timeline playhead advances from zero on all four peers",
                [](std::size_t, const QJsonObject& state) {
                    const auto performance = state.value("performance").toObject();
                    return performance.value("global_transport_playing").toBool() &&
                        !performance.value("prepared_source_playing").toBool() &&
                        state.value("content").toObject().value("track_playhead_ms").toInteger() >= 200;
                }, states, 15s)) return false;
        if (!invokeAndReceive(creator, "empty-play-stop", "performance.track-toggle", "click")) return false;
        if (!waitForAll(coordinator, "empty timeline stops and resets on all four peers",
                [](std::size_t, const QJsonObject& state) {
                    return !state.value("performance").toObject().value("global_transport_playing").toBool() &&
                        state.value("content").toObject().value("track_playhead_ms").toInteger() == 0;
                }, states, 15s)) return false;
    }

    // Use a joiner for automatic sharing and the creator for manual sharing.
    const std::size_t source = automatic ? 1 : 0;
    auto& recorder = coordinator.peer(source);
    if (!send(recorder, {{"type", "looper.transfer.pause"},
            {"id", "loopback-pause"}, {"point", "outgoing-validation"}}) ||
        !receiveApplied(recorder, "loopback-pause") ||
        !exerciseLoopbackLaneWorkflow(recorder, "loopback-network-", true)) return false;
    const auto imported = runtimeSnapshot(recorder, "loopback-imported");
    if (!imported) return false;
    const QString hash = imported->value("content").toObject()
        .value("lane_recording_import_last_hash").toString();
    const auto assetState = [&hash](const QJsonObject& state, bool available) {
        const auto content = state.value("content").toObject();
        const auto hashes = content.value("asset_hashes").toArray();
        const auto ready = content.value("asset_available").toArray();
        int matches = 0;
        for (qsizetype index = 0; index < hashes.size(); ++index) {
            if (hashes.at(index).toString() == hash) {
                if (index >= ready.size() || ready.at(index).toBool() != available) return false;
                ++matches;
            }
        }
        return matches == 1 && !content.value("lane_recording_protected").toBool() &&
            content.value("lane_recording_active_group_id").toString().isEmpty();
    };
    if (!automatic) {
        if (!waitForAll(coordinator, "loopback metadata without automatic WAV transfer",
                [&assetState, source](std::size_t peer, const QJsonObject& state) {
                    const auto jam = state.value("jam").toObject();
                    return assetState(state, peer == source) &&
                        !jam.value("asset_channel_required").toBool() &&
                        jam.value("asset_client_connection_attempts").toInt() == 0;
                }, states, 30s) ||
            !invokeAndReceive(recorder, "loopback-manual-share", "looper.share-now", "click")) return false;
    }
    if (!waitForAll(coordinator, "delayed loopback transfer before atomic publication",
            [&assetState, &hash, source](std::size_t peer, const QJsonObject& state) {
                const auto content = state.value("content").toObject();
                if (peer == source) {
                    return assetState(state, true) && content.value("transfer").toObject()
                        .value("pause_active").toString() == "outgoing-validation";
                }
                const auto hashes = content.value("asset_hashes").toArray();
                const auto ready = content.value("asset_available").toArray();
                for (qsizetype index = 0; index < hashes.size(); ++index) {
                    if (hashes.at(index).toString() == hash && ready.at(index).toBool()) return false;
                }
                return !content.value("lane_recording_protected").toBool() &&
                    content.value("lane_recording_active_group_id").toString().isEmpty();
            }, states, 30s) ||
        !send(recorder, {{"type", "looper.transfer.release"}, {"id", "loopback-release"}}) ||
        !receiveApplied(recorder, "loopback-release") ||
        !waitForAll(coordinator, "completed loopback WAV on all four peers",
            [&assetState](std::size_t, const QJsonObject& state) {
                const auto content = state.value("content").toObject();
                return assetState(state, true) &&
                    content.value("pending_track_contributions").toArray().isEmpty() &&
                    content.value("outgoing_track_batches").toArray().isEmpty() &&
                    content.value("file_tasks_active").toInt() == 0;
            }, states, 30s)) return false;
    for (std::size_t peer = 0; peer < states.size(); ++peer) {
        const auto content = states[peer].value("content").toObject();
        const auto hashes = content.value("asset_hashes").toArray();
        const qsizetype index = std::find(hashes.begin(), hashes.end(), QJsonValue(hash)) - hashes.begin();
        const QString path = content.value("lane_paths").toArray().at(index).toString();
        QFile file(path);
        const auto wav = jam2::wav::inspect_pcm16_file(path.toStdString());
        if (!file.open(QIODevice::ReadOnly) || !wav || wav.info.frames != 64 ||
            wav.info.sample_rate != 48000 ||
            QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex()) != hash) {
            fail(QStringLiteral("peer %1 did not retain the exact captured loopback WAV").arg(peer + 1));
            return false;
        }
    }
    return true;
}

// Start with a WAV at bar 1, then record into an empty bar-5 loop. Observe
// every real engine, including the creator and the two listening joiners.
bool exerciseEmptyLoopRecording(FourPeerCoordinator& coordinator, bool shortenSection)
{
    std::array<QJsonObject, FourPeerCoordinator::kPeerCount> states;
    auto& creator = coordinator.peer(0);
    if (!send(creator, {{"type", "song.resize"}, {"id", "empty-loop-extend"}, {"section", 0}, {"beats", 36}}) ||
        !receiveApplied(creator, "empty-loop-extend") ||
        !send(creator, {{"type", "performance.metronome"}, {"id", "empty-loop-tempo"},
            {"enabled", true}, {"bpm", 240}}) || !receiveApplied(creator, "empty-loop-tempo")) return false;
    if (!waitForAll(coordinator, "extended ruler and prepared audio before selecting an empty loop",
            [](std::size_t, const QJsonObject& state) {
                const auto c = state.value("content").toObject();
                return c.value("first_section").toObject().value("beats").toInt() == 36 &&
                    c.value("track_duration_ms").toInt() == 9000 &&
                    !c.value("prepared_mix_worker_running").toBool();
            }, states, 20s)) return false;
    for (std::size_t i = 0; i < states.size(); ++i)
        if (!invokeAndReceive(coordinator.peer(i), QStringLiteral("empty-loop-open-%1").arg(i), "workspace.open.looper", "click")) return false;
    if (!invokeAndReceive(creator, "empty-loop-unsnap", "looper.grid-lock", "set-checked", false)) return false;
    for (const auto [ms, control] : {std::pair{4000, "looper.loop.start"}, std::pair{8000, "looper.loop.end"}}) {
        if (!invokeAndReceive(creator, QStringLiteral("empty-loop-seek-%1").arg(ms), "looper.playback-cursor", "set-value", ms) ||
            !waitForAll(coordinator, "stopped cursor before loop edit", [=](std::size_t, const QJsonObject& state) {
                return state.value("content").toObject().value("track_playhead_ms").toInteger() == ms;
            }, states, 15s) ||
            !invokeAndReceive(creator, QStringLiteral("empty-loop-marker-%1").arg(ms), control, "click")) return false;
    }
    if (!send(creator, {{"type", "song.resize"}, {"id", "empty-loop-shorten"}, {"section", 0}, {"beats", shortenSection ? 16 : 32}}) ||
            !receiveApplied(creator, "empty-loop-shorten")) return false;
    if (!waitForAll(coordinator, "empty-loop markers and section updates settle",
            [=](std::size_t, const QJsonObject& state) {
                const auto c = state.value("content").toObject();
                return c.value("first_section").toObject().value("beats").toInt() == (shortenSection ? 16 : 32) &&
                    c.value("track_loop_start_seconds").toDouble() == 4 &&
                    c.value("track_loop_end_seconds").toDouble() == 8 &&
                    !c.value("prepared_mix_worker_running").toBool() &&
                    c.value("file_tasks_active").toInt() == 0;
            }, states, 20s)) return false;
    for (const auto& state : states) {
        const auto c = state.value("content").toObject();
        if (!c.value("track_loop_effective_enabled").toBool() ||
            c.value("track_loop_effective_start_frame").toInteger() != 192000 ||
            c.value("track_loop_effective_end_frame").toInteger() != 384000) {
            fail("empty bars 5-9 must keep exact engine loop bounds even when existing content/section ends at bar 5");
            return false;
        }
    }
    // A joiner records first; the creator records after the WAV has arrived.
    // This also exercises Space and the configured Record shortcut as Stop.
    for (const std::size_t recordingPeer : {std::size_t{1}, std::size_t{0}}) {
        auto& recorder = coordinator.peer(recordingPeer);
        if (!invokeAndReceive(recorder, "empty-loop-add", "looper.lane.add-empty", "click")) return false;
        const auto added = runtimeSnapshot(recorder, "empty-loop-added");
        if (!added) return false;
        const auto ids = added->value("content").toObject().value("active_bank_lane_ids").toArray();
        const auto lane = QStringLiteral("looper.lane.%1").arg(ids.size() - 1);
        if (!invokeAndReceive(recorder, "empty-loop-select", lane + ".select", "click") ||
            !invokeAndReceive(recorder, "empty-loop-arm", lane + ".arm", "click") ||
            !invokeAndReceive(recorder, "empty-loop-count-in", "looper.recording.count-in", "set-checked", true) ||
            !invokeAndReceive(recorder, "empty-loop-record", "looper.edit.record", "click")) return false;
        if (!waitForAll(coordinator, "all four peers commit the bar-5 recording start",
                [=](std::size_t i, const QJsonObject& state) {
                    const auto c = state.value("content").toObject();
                    return state.value("performance").toObject().value("global_transport_playing").toBool() &&
                        (i != recordingPeer || (c.value("track_live_recording_active").toBool() &&
                            c.value("track_record_frames").toInteger() > 4800));
                }, states, 15s)) return false;
        const auto deadline = std::chrono::steady_clock::now() + 15s;
        bool wrapped = false;
        do {
            for (std::size_t i = 0; i < states.size(); ++i) {
                const auto state = runtimeSnapshot(coordinator.peer(i), QStringLiteral("empty-loop-live-%1").arg(i));
                if (!state) return false;
                states[i] = *state;
                const auto c = state->value("content").toObject();
                const auto perf = state->value("performance").toObject();
                const auto frame = perf.value("prepared_source_frame").toInteger(-1);
                const auto marker = c.value("track_playhead_ms").toInteger(-1);
                if (frame < 192000 || frame >= 384000 || marker < 4000 || marker > 8000) {
                    fail(QStringLiteral("peer %1 left bars 5-9 during recording: source=%2 marker_ms=%3")
                        .arg(i).arg(frame).arg(marker));
                    return false;
                }
                if (i == recordingPeer) {
                    const auto cursor = c.value("track_live_recording_cursor_frame").toInteger(-1);
                    if (cursor < 192000 || cursor >= 384000) { fail("recorder cursor left selected loop"); return false; }
                    wrapped = c.value("track_record_frames").toInteger() > (recordingPeer == 1 ? 1 : 2) * 192000 + 4800;
                }
            }
        } while (!wrapped && std::chrono::steady_clock::now() < deadline);
        if (!wrapped) { fail("recording did not complete the required loop wraps"); return false; }
        if (recordingPeer == 1 && (!send(recorder, {{"type", "looper.transfer.pause"}, {"id", "empty-loop-delay-wav"},
                {"point", "outgoing-validation"}}) || !receiveApplied(recorder, "empty-loop-delay-wav"))) return false;
        if (recordingPeer == 0 && !invokeAndReceive(recorder, "empty-loop-other-view", "workspace.open.metronome", "click")) return false;
        if (!invokeAndReceive(recorder, "empty-loop-stop-key", "workspace.open.looper", "key-press",
                recordingPeer == 1 ? "Space" : "Ctrl+R")) return false;
        if (recordingPeer == 1) {
            if (!waitForAll(coordinator, "stopped recording while the first WAV is delayed",
                    [=](std::size_t i, const QJsonObject& state) {
                        const auto c = state.value("content").toObject();
                        return !c.value("lane_recording_protected").toBool() &&
                            (i != recordingPeer || c.value("transfer").toObject().value("pause_active").toString() == "outgoing-validation");
                    }, states, 20s)) return false;
            for (std::size_t i = 0; i < states.size(); ++i) {
                const auto perf = states[i].value("performance").toObject();
                const auto frame = perf.value("prepared_source_frame").toInteger();
                const auto marker = states[i].value("content").toObject().value("track_playhead_ms").toInteger();
                // During an asynchronous song load there may be no prepared
                // source. The transport still owns the silent loop position.
                if (!perf.value("global_transport_playing").toBool() || marker < 4000 || marker > 8000 ||
                    (perf.value("prepared_source_playing").toBool() && (frame < 192000 || frame >= 384000))) {
                    fail(QStringLiteral("delayed WAV moved peer %1 outside loop: frame=%2 marker=%3 prepared=%4")
                        .arg(i).arg(frame).arg(marker).arg(perf.value("prepared_source_playing").toBool()));
                    return false;
                }
            }
            if (!send(recorder, {{"type", "looper.transfer.release"}, {"id", "empty-loop-release-wav"}}) ||
                !receiveApplied(recorder, "empty-loop-release-wav")) return false;
        }
        if (!waitForAll(coordinator, "recording shortcut stops capture and preserves shared playback",
                [](std::size_t, const QJsonObject& state) {
                    const auto c = state.value("content").toObject();
                    return !c.value("lane_recording_protected").toBool() &&
                        !c.value("track_live_recording_active").toBool() &&
                        state.value("performance").toObject().value("global_transport_playing").toBool() &&
                        state.value("performance").toObject().value("prepared_source_playing").toBool() &&
                        c.value("pending_asset_count").toInt() == 0 && c.value("file_tasks_active").toInt() == 0 &&
                        c.value("pending_track_contributions").toArray().isEmpty() &&
                        c.value("outgoing_track_batches").toArray().isEmpty() && !c.value("prepared_mix_worker_running").toBool();
                }, states, 20s)) return false;
        for (std::size_t i = 0; i < states.size(); ++i) {
            const auto state = runtimeSnapshot(coordinator.peer(i), QStringLiteral("empty-loop-reloaded-%1").arg(i));
            if (!state) return false;
            const auto frame = state->value("performance").toObject().value("prepared_source_frame").toInteger();
            if (frame < 192000 || frame >= 384000) { fail("completed WAV reload moved playback outside bars 5-9"); return false; }
        }
        if (!invokeAndReceive(recorder, "empty-loop-return-view", "workspace.open.looper", "click") ||
            !invokeAndReceive(creator, "empty-loop-stop-playback", "performance.track-toggle", "click") ||
            !waitForAll(coordinator, "shared playback stopped between recordings", [](std::size_t, const QJsonObject& state) {
                return !state.value("performance").toObject().value("global_transport_playing").toBool();
            }, states, 15s) ||
            !invokeAndReceive(recorder, "empty-loop-disarm", lane + ".arm", "click")) return false;
    }
    return true;
}

bool exerciseLocalFakeAudioWorkflow(AutomationProcess& peer)
{
    const QString prefix = QStringLiteral("local-fake-audio-");
    const QString prepareId = prefix + QStringLiteral("prepare");
    if (!send(peer, {
            {QStringLiteral("type"), QStringLiteral("jam.dialog-runtime.prepare")},
            {QStringLiteral("id"), prepareId},
            {QStringLiteral("test_input"), QStringLiteral("tone-440")},
        }) || !receiveApplied(peer, prepareId)) {
        return false;
    }
    const QString openId = prefix + QStringLiteral("open");
    if (!send(peer, {
            {QStringLiteral("type"), QStringLiteral("application.local-dialog.open")},
            {QStringLiteral("id"), openId},
        }) || !receiveApplied(peer, openId)) {
        return false;
    }
    const Snapshot start = waitForControl(peer, prefix + QStringLiteral("dialog"),
        QStringLiteral("application.local-engine.start"));
    const Snapshot device = snapshotControl(peer, prefix + QStringLiteral("device"),
        QStringLiteral("application.local-engine.device"));
    if (!start.controls.contains(QStringLiteral("application.local-engine.start")) ||
        controlState(device, QStringLiteral("application.local-engine.device"))
            .value(QStringLiteral("count")).toInt() != 1 ||
        !controlState(device, QStringLiteral("application.local-engine.device"))
            .value(QStringLiteral("text")).toString()
            .contains(QStringLiteral("Headless fake audio device"))) {
        fail(QStringLiteral(
            "automation local runtime did not expose its deterministic fake device"));
        return false;
    }
    closeModal(peer, prefix + QStringLiteral("start"),
        QStringLiteral("application.local-engine.start"));
    const Snapshot running = waitForControlState(
        peer, prefix + QStringLiteral("running"),
        QStringLiteral("workspace.open.looper"),
        [](const QJsonObject&, const QJsonObject& performance) {
            return performance.value(QStringLiteral("headless_audio")).toBool() &&
                performance.value(QStringLiteral("callbacks")).toInteger() > 0;
        });
    if (!running.performance.value(QStringLiteral("headless_audio")).toBool() ||
        running.performance.value(QStringLiteral("callbacks")).toInteger() <= 0) {
        return false;
    }

    for (const auto& [rate, expected] :
         std::array<std::pair<int, bool>, 2>{{{48000, true}, {96000, false}}}) {
        const QString id = prefix + QStringLiteral("preflight-%1").arg(rate);
        QJsonObject applied;
        if (!send(peer, {
                {QStringLiteral("type"), QStringLiteral("audio.device-preflight")},
                {QStringLiteral("id"), id},
                {QStringLiteral("sample_rate"), rate},
            }) || !receiveApplied(peer, id, &applied)) {
            return false;
        }
        if (applied.value(QStringLiteral("supported")).toBool() != expected ||
            !applied.value(QStringLiteral("device")).toString()
                .contains(QStringLiteral("Headless fake audio device"))) {
            fail(QStringLiteral(
                "fake-device preflight result did not preserve exact rate support"));
        }
    }

    openModal(peer, prefix + QStringLiteral("settings-open"),
        QStringLiteral("application.settings"));
    (void)waitForControl(peer, prefix + QStringLiteral("settings-ready"),
        QStringLiteral("application.settings-dialog.audio.local.apply"));
    const Snapshot settings = snapshotAll(peer, prefix + QStringLiteral("settings-state"));
    const QString rateControl = QStringLiteral(
        "application.settings-dialog.audio.local.sample-rate");
    const QJsonObject rateState = controlState(settings, rateControl);
    const int rateIndex = rateState.value(QStringLiteral("index")).toInt(-1);
    const int rateCount = rateState.value(QStringLiteral("count")).toInt();
    if (rateIndex < 0 || rateCount < 2) {
        fail(QStringLiteral("local Settings sample rates are not testable"));
    } else {
        (void)invokeAndReceive(peer, prefix + QStringLiteral("settings-rate"),
            rateControl, QStringLiteral("set-index"), (rateIndex + 1) % rateCount);
        (void)invokeAndReceive(peer, prefix + QStringLiteral("settings-apply"),
            QStringLiteral("application.settings-dialog.audio.local.apply"),
            QStringLiteral("click"));
    }

    openModal(peer, prefix + QStringLiteral("device-test-open"),
        QStringLiteral("application.settings-dialog.audio.local.test-device"));
    const Snapshot result = waitForControl(peer, prefix + QStringLiteral("device-test"),
        QStringLiteral("application.device-test-dialog.ok"));
    if (!result.controls.contains(QStringLiteral("application.device-test-dialog.ok"))) {
        return false;
    }
    closeModal(peer, prefix + QStringLiteral("device-test-close"),
        QStringLiteral("application.device-test-dialog.ok"));
    closeModal(peer, prefix + QStringLiteral("settings-close"),
        QStringLiteral("application.settings-dialog.cancel"));

    for (const QString& action : {
             QStringLiteral("session-maintenance"),
             QStringLiteral("incoming-delay-presentation"),
             QStringLiteral("track-reload"),
             QStringLiteral("file-dialog-cancels"),
             QStringLiteral("jamtaster-dialog-cancel"),
             QStringLiteral("jamtaster-source-disposition"),
             QStringLiteral("jamtaster-apply"),
             QStringLiteral("save-session-defaults"),
             QStringLiteral("jamtaster-error-boundaries"),
             QStringLiteral("recording-schedule"),
             QStringLiteral("recording-loopback"),
             QStringLiteral("failure-presentation"),
         }) {
        const QString id = prefix + action;
        QJsonObject applied;
        if (!send(peer, {
                {QStringLiteral("type"), QStringLiteral("application.boundary")},
                {QStringLiteral("id"), id},
                {QStringLiteral("action"), action},
            }) || !receiveApplied(peer, id, &applied)) {
            return false;
        }
        if (applied.value(QStringLiteral("action")).toString() != action ||
            !applied.value(QStringLiteral("jam")).isObject() ||
            !applied.value(QStringLiteral("content")).isObject() ||
            !applied.value(QStringLiteral("performance")).isObject()) {
            fail(QStringLiteral("boundary action omitted typed result state: ") + action);
        }
        if (action == QStringLiteral("jamtaster-apply") &&
            applied.value(QStringLiteral("performance")).toObject()
                .value(QStringLiteral("metronome_bpm")).toInt() != 137) {
            fail(QStringLiteral("JamTaster tempo boundary did not reach the live metronome"));
        }
        if (action == QStringLiteral("incoming-delay-presentation")) {
            const QJsonObject jam = applied.value(QStringLiteral("jam")).toObject();
            const QString breakdown = jam.value(QStringLiteral("incoming_audio_breakdown")).toString();
            const bool hasRemotePeer = jam.value(QStringLiteral("remote_peer_count")).toInt() > 0;
            if (hasRemotePeer ? !breakdown.contains(QStringLiteral("Playback ring 69.7 ms (3072 fr)"))
                              : breakdown.contains(QStringLiteral("Playback ring"))) {
                fail(QStringLiteral(
                    "Data drawer omitted the incoming-delay evidence"));
            }
        }
    }

    const auto loopbackDeadline = std::chrono::steady_clock::now() +
        jam2::test::deadmanTimeout(60s);
    bool loopbackCompleted = false;
    QString loopbackPath;
    int loopbackAttempt = 0;
    while (std::chrono::steady_clock::now() < loopbackDeadline) {
        const auto state = runtimeSnapshot(
            peer, prefix + QStringLiteral("loopback-%1").arg(loopbackAttempt++));
        if (!state) return false;
        const QJsonObject content = state->value(QStringLiteral("content")).toObject();
        if (!content.value(QStringLiteral("loopback_recording_running")).toBool() &&
            content.value(QStringLiteral("loopback_capture_available")).toBool()) {
            loopbackCompleted = true;
            loopbackPath = content.value(QStringLiteral("loopback_capture_path")).toString();
            break;
        }
    }
    if (!loopbackCompleted) {
        fail(QStringLiteral(
            "MainWindow fake loopback capture did not finish with a WAV artifact"));
    } else {
        const auto wav = jam2::wav::inspect_pcm16_file(loopbackPath.toStdString());
        if (!wav || wav.info.channels != 1 || wav.info.frames != 64) {
            fail(QStringLiteral("Loopback completion did not produce the expected PCM16 audio take"));
        } else {
            QFile file(loopbackPath);
            if (!file.open(QIODevice::ReadOnly) ||
                !file.seek(static_cast<qint64>(wav.info.data_offset)) ||
                file.read(2) != QByteArray::fromHex("0010")) {
                fail(QStringLiteral("Loopback completion WAV omitted the injected waveform"));
            }
        }
    }

    // The boundary action is delivered after these local/runtime operations,
    // outside jam startup. It must not masquerade as a startup failure.
    const auto state = runtimeSnapshot(peer, prefix + QStringLiteral("late-failure"));
    if (!state) return false;
    if (state->value(QStringLiteral("jam")).toObject()
            .value(QStringLiteral("last_startup_failure")).toString() ==
        QStringLiteral("automation failure presentation boundary")) {
        fail(QStringLiteral("late failure was presented as a jam startup error"));
    }
    return failures == 0;
}

bool checkPersonalInvite(
    FourPeerCoordinator& peers, const QString& executable, const QStringList& hostArguments,
    const std::array<quint16, FourPeerCoordinator::kPeerCount>& ports, const QString& originalUrl)
{
    auto& host = peers.peer(0);
    const QString name = QStringLiteral("session.dialog.name");
    const QString mode = QStringLiteral("session.dialog.key-mode");
    const auto field = [](AutomationProcess& peer, const QString& id) {
        return controlState(snapshotControl(peer, "read-" + id, id), id);
    };
    const auto currentUrl = [](AutomationProcess& peer, const QString& id) {
        const auto snapshot = runtimeSnapshot(peer, id);
        return snapshot ? snapshot->value("jam").toObject().value("invite_url").toString() : QString{};
    };
    const auto original = jam2::parse_jam_url(originalUrl.toStdString());
    const auto isFresh = [&](const QString& url) {
        if (url.isEmpty()) return false;
        const auto next = jam2::parse_jam_url(url.toStdString());
        return next.session_id != original.session_id && next.key != original.key;
    };
    openModal(host, "personal-join-open", "session.join");
    if (field(host, name).value("text").toString() != "Alice")
        fail("Start Jam Save Defaults did not prefill Join Jam");
    (void)invokeAndReceive(host, "personal-join-name", name, "set-text", "Dana");
    (void)invokeAndReceive(host, "personal-join-save", "session.join-dialog.save-defaults", "click");
    closeModal(host, "personal-join-close", "session.join-dialog.cancel");

    openModal(host, "personal-random-open", "session.start");
    if (field(host, name).value("text").toString() != "Dana" || field(host, mode).value("index").toInt(-1) != 0)
        fail("Join Jam Save Defaults did not share the name or an unsaved Static choice changed the default");
    closeModal(host, "personal-random-start", "session.start-dialog.accept");
    if (!isFresh(currentUrl(host, "personal-random-url"))) {
        fail("Random start reused personal credentials");
        return false;
    }
    (void)invokeAndReceive(host, "personal-random-leave", "session.leave", "click");
    openModal(host, "personal-save-open", "session.start");
    (void)invokeAndReceive(host, "personal-mode", mode, "set-index", 1);
    (void)invokeAndReceive(host, "personal-save", "session.start-dialog.save-defaults", "click");
    closeModal(host, "personal-save-close", "session.start-dialog.cancel");

    QJsonObject event;
    int exitCode = -1;
    QString error;
    if (!send(host, {{"type", "shutdown"}, {"id", "personal-restart"}}) ||
        !receiveApplied(host, "personal-restart") || !receive(host, "shutdown", event) ||
        !host.waitForExit(60s, exitCode, error) || exitCode != 0 ||
        !peers.launchPeer(0, executable, hostArguments, error)) {
        fail("could not reopen the creator with the same preferences: " + error);
        return false;
    }
    auto& reopened = peers.peer(0);
    if (!receive(reopened, "hello", event)) return false;
    const QString cancel = QStringLiteral("application.local-engine.cancel");
    (void)waitForControl(reopened, "personal-local-ready", cancel);
    closeModal(reopened, "personal-local-cancel", cancel);
    (void)waitForControlAbsent(reopened, "personal-local-closed", cancel);
    if (!send(reopened, {{"type", "jam.dialog-runtime.prepare"}, {"id", "personal-prepare"},
            {"test_input", "tone-440"}}) || !receiveApplied(reopened, "personal-prepare")) return false;

    const QString savedInvite = QStringLiteral("application.settings-dialog.create-connection.static-invite");
    openModal(reopened, "personal-settings-open", "application.settings");
    if (field(reopened, "application.settings-dialog.identity.peer-name").value("text").toString() != "Dana" ||
        field(reopened, "application.settings-dialog.create-connection.key-mode").value("index").toInt(-1) != 1 ||
        field(reopened, savedInvite).value("text").toString() != originalUrl)
        fail("Settings did not retain the shared name, Static default and original URL across restart");
    closeModal(reopened, "personal-settings-close", "application.settings-dialog.cancel");
    openModal(reopened, "personal-reuse-open", "session.start");
    if (field(reopened, name).value("text").toString() != "Dana" || field(reopened, mode).value("index").toInt(-1) != 1)
        fail("Start Jam did not prefill the saved name and Static mode after restart");
    closeModal(reopened, "personal-reuse-start", "session.start-dialog.accept");
    if (currentUrl(reopened, "personal-reuse-url") != originalUrl) {
        fail("Static start after Random and restart changed the saved URL");
        return false;
    }
    for (std::size_t peer = 1; peer < FourPeerCoordinator::kPeerCount; ++peer) {
        const QString id = QStringLiteral("personal-rejoin-%1").arg(peer);
        if (!send(peers.peer(peer), {{"type","jam.join"}, {"id", id}, {"name","Alex"},
                {"port",ports[peer]}, {"invite_url",originalUrl}}) || !receiveApplied(peers.peer(peer), id))
            return false;
    }
    std::array<QJsonObject, FourPeerCoordinator::kPeerCount> states;
    if (!waitForAll(peers, "four peers reconnected with the original personal invite",
            [](std::size_t, const QJsonObject& state) {
                const auto jam = state.value("jam").toObject();
                return jam.value("active_remote_peer_count").toInt() == 3 && jam.value("network_running").toBool();
            }, states)) return false;
    for (std::size_t peer = FourPeerCoordinator::kPeerCount; peer-- > 0;)
        (void)invokeAndReceive(peers.peer(peer), QStringLiteral("personal-leave-%1").arg(peer), "session.leave", "click");

    openModal(reopened, "personal-rotate-open", "session.start");
    (void)invokeAndReceive(reopened, "personal-rotate", "session.start-dialog.new-session", "click");
    closeModal(reopened, "personal-rotate-cancel", "session.start-dialog.cancel");
    openModal(reopened, "personal-check-open", "application.settings");
    const auto rotated = field(reopened, savedInvite).value("text").toString();
    closeModal(reopened, "personal-check-close", "application.settings-dialog.cancel");
    openModal(reopened, "personal-rotated-open", "session.start");
    closeModal(reopened, "personal-rotated-start", "session.start-dialog.accept");
    if (!isFresh(rotated) || currentUrl(reopened, "personal-rotated-url") != rotated)
        fail("New Session did not replace and retain both parts of the Static identity");
    (void)invokeAndReceive(reopened, "personal-rotated-leave", "session.leave", "click");
    return failures == 0;
}

} // namespace

int main(int argc, char* argv[])
{
    QCoreApplication application(argc, argv);
    if (argc != 2 && argc != 3) {
        std::cerr << "usage: jam2_four_gui_modal_integration <release-jam2> [startup-only|loopback-only|loopback-sync-auto|loopback-sync-manual]\n";
        return 2;
    }
    const bool startupOnly = argc == 3 &&
        QString::fromLocal8Bit(argv[2]) == QStringLiteral("startup-only");
    const bool loopbackOnly = argc == 3 &&
        QString::fromLocal8Bit(argv[2]) == QStringLiteral("loopback-only");
    const bool loopbackSyncAuto = argc == 3 &&
        QString::fromLocal8Bit(argv[2]) == QStringLiteral("loopback-sync-auto");
    const bool loopbackSyncManual = argc == 3 &&
        QString::fromLocal8Bit(argv[2]) == QStringLiteral("loopback-sync-manual");
    const bool trackRevamp = argc == 3 && QString::fromLocal8Bit(argv[2]) == QStringLiteral("track-revamp");
    const bool emptyLoopStart = argc == 3 && QString::fromLocal8Bit(argv[2]) == "empty-loop-start";
    const bool emptyLoopBounds = argc == 3 && QString::fromLocal8Bit(argv[2]) == "empty-loop-bounds";
    const bool emptyLoop = emptyLoopStart || emptyLoopBounds;
    const bool loopbackSync = loopbackSyncAuto || loopbackSyncManual || trackRevamp || emptyLoop;
    const bool groovesOnly = argc == 3 && QString::fromLocal8Bit(argv[2]) == QStringLiteral("grooves-only");
    if (argc == 3 && !startupOnly && !loopbackOnly && !loopbackSync && !groovesOnly) {
        std::cerr << "unknown modal test mode\n";
        return 2;
    }
    LoopbackPortReservations portReservations;
    std::array<quint16, FourPeerCoordinator::kPeerCount> ports{};
    if (startupOnly || loopbackSync) {
        QString portError;
        if (!portReservations.reserve(FourPeerCoordinator::kPeerCount, portError)) {
            fail(QStringLiteral("reserving four dialog-startup ports: ") + portError);
            return 1;
        }
        for (std::size_t peer = 0; peer < ports.size(); ++peer) {
            ports[peer] = portReservations.port(peer);
        }
    }

    std::array<QStringList, FourPeerCoordinator::kPeerCount> arguments;
    const bool show = qEnvironmentVariableIntValue("JAM2_TEST_SHOW_GUI") == 1;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        arguments[index] << QStringLiteral("debug") << QStringLiteral("gui-agent")
            << QStringLiteral("--instance-id")
            << QStringLiteral("modal-peer-%1").arg(index + 1);
        if (show) arguments[index] << QStringLiteral("--show-gui");
    }
    FourPeerCoordinator coordinator;
    QString error;
    if (!coordinator.launch(QString::fromLocal8Bit(argv[1]), arguments, error)) {
        fail(QStringLiteral("launching four modal GUI peers: ") + error);
        return 1;
    }
    for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
        QJsonObject hello;
        if (!receive(coordinator.peer(index), QStringLiteral("hello"), hello)) {
            return 1;
        }
    }

    if (startupOnly) {
        for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
            auto& peer = coordinator.peer(index);
            const QString prefix = QStringLiteral("async-local-startup-%1-").arg(index + 1);
            const QString cancel = QStringLiteral("application.local-engine.cancel");
            const auto initial = waitForControl(peer, prefix + "ready", cancel);
            if (!initial.activeModal ||
                initial.window.value(QStringLiteral("event_loop_level")).toInt() != 1) {
                fail(QStringLiteral("startup dialog must leave the main event loop unnested"));
                return 1;
            }
            const QString duplicate = prefix + "duplicate-open";
            if (!send(peer, {{"type", "application.local-dialog.open"}, {"id", duplicate}}) ||
                !receiveApplied(peer, duplicate)) return 1;
            const auto repeated = snapshotControl(peer, prefix + "single-dialog", cancel);
            if (!repeated.controls.contains(cancel) ||
                repeated.window.value(QStringLiteral("event_loop_level")).toInt() != 1) {
                fail(QStringLiteral("repeated startup requests must reuse the existing asynchronous dialog"));
                return 1;
            }
            closeModal(peer, prefix + "cancel", cancel);
            (void)waitForControlAbsent(peer, prefix + "closed", cancel);
        }
    }

    if (groovesOnly) {
        for (std::size_t peerIndex = 0; peerIndex < FourPeerCoordinator::kPeerCount; ++peerIndex) {
            auto& peer = coordinator.peer(peerIndex);
            const QString prefix = QStringLiteral("grooves-peer-%1-").arg(peerIndex);
            closeModal(peer, prefix + "cancel-startup", QStringLiteral("application.local-engine.cancel"));
            (void)waitForControlAbsent(peer, prefix + "startup-closed", QStringLiteral("application.local-engine.start"));
            if (!send(peer, {{"type", "jam.dialog-runtime.prepare"}, {"id", prefix + "prepare"},
                    {"test_input", "tone-440"}}) || !receiveApplied(peer, prefix + "prepare") ||
                !send(peer, {{"type", "application.local-dialog.open"}, {"id", prefix + "local-open"}}) ||
                !receiveApplied(peer, prefix + "local-open")) return 1;
            (void)waitForControl(peer, prefix + "local-ready", QStringLiteral("application.local-engine.start"));
            closeModal(peer, prefix + "start-audio", QStringLiteral("application.local-engine.start"));
            const auto running = waitForControlState(peer, prefix + "audio-running", QStringLiteral("workspace.open.looper"),
                [](const QJsonObject&, const QJsonObject& performance) {
                    return performance.value("headless_audio").toBool() && performance.value("callbacks").toInteger() > 0;
                });
            if (!running.performance.value("headless_audio").toBool()) return 1;
            for (std::size_t grooveIndex = peerIndex; grooveIndex < jam2::practice::kMeterLibraryGrooves.size();
                 grooveIndex += FourPeerCoordinator::kPeerCount) {
                const QString step = prefix + QString::number(grooveIndex);
                openModal(peer, step + "-open", QStringLiteral("performance.home.idea.browse"));
                auto snap = snapshotAll(peer, step + "-catalog");
                const int count = controlState(snap, QStringLiteral("idea.catalog-dialog.catalog")).value("count").toInt();
                if (count != 66) { fail(QStringLiteral("four-peer library must expose all 66 grooves")); return 1; }
                (void)invokeAndReceive(peer, step + "-select", QStringLiteral("idea.catalog-dialog.catalog"),
                    QStringLiteral("set-current-row"), 54 + static_cast<int>(grooveIndex));
                snap = snapshotAll(peer, step + "-selected");
                const QString selectedText = controlState(snap, QStringLiteral("idea.catalog-dialog.catalog")).value("text").toString();
                const auto definition = std::find_if(jam2::practice::kMeterLibraryGrooves.cbegin(),
                    jam2::practice::kMeterLibraryGrooves.cend(), [&](const auto& candidate) {
                        return selectedText.startsWith(QString::fromUtf8(candidate.name) + QLatin1Char('\n'));
                    });
                if (definition == jam2::practice::kMeterLibraryGrooves.cend()) {
                    fail(QStringLiteral("new groove selection did not expose its name and meter")); return 1;
                }
                (void)invokeAndReceive(peer, step + "-length", QStringLiteral("idea.catalog-dialog.length"),
                    QStringLiteral("set-index"), 4);
                (void)invokeAndReceive(peer, step + "-timing", QStringLiteral("idea.catalog-dialog.use-groove-timing"),
                    QStringLiteral("click"));
                closeModal(peer, step + "-accept", QStringLiteral("idea.catalog-dialog.accept"));
                (void)waitForControlAbsent(peer, step + "-closed", QStringLiteral("idea.catalog-dialog.accept"));
                snap = snapshotAll(peer, step + "-imported");
                const auto section = snap.content.value("first_section").toObject();
                const int numerator = QString::fromLatin1(definition->meterId).section('-', 0, 0).toInt();
                if (snap.activeModal || section.value("beats").toInt() != 32 * numerator ||
                    section.value("beat_fingerprint").toString().isEmpty()) {
                    fail(QStringLiteral("meter groove import: name=%1 modal=%2 expected_beats=%3 section=%4")
                        .arg(QString::fromUtf8(definition->name)).arg(snap.activeModal).arg(32 * numerator)
                        .arg(QString::fromUtf8(QJsonDocument(section).toJson(QJsonDocument::Compact)))); return 1;
                }
            }
        }
        for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
            auto& peer = coordinator.peer(index);
            QJsonObject event;
            if (!send(peer, {{"type", "shutdown"}, {"id", QStringLiteral("groove-shutdown-%1").arg(index)}}) ||
                !receive(peer, QStringLiteral("command_applied"), event) ||
                !receive(peer, QStringLiteral("shutdown"), event)) return 1;
            int code = -1;
            if (!peer.waitForExit(60s, code, error) || code != 0) return 1;
        }
        if (failures != 0) return 1;
        coordinator.markSuccessful();
        std::cout << "All 12 meter grooves imported through four real GUI peers with fake audio\n";
        return 0;
    }

    if (loopbackOnly || loopbackSync) {
        if (loopbackSync)
        {
            if (!exerciseLoopbackSharing(coordinator, portReservations, ports,
                                         loopbackSyncAuto || trackRevamp || emptyLoop, trackRevamp))
                return 1;
            if (emptyLoop && !exerciseEmptyLoopRecording(coordinator, emptyLoopBounds)) return 1;
            if (trackRevamp)
            {
                std::array<QJsonObject, FourPeerCoordinator::kPeerCount> states;
                auto &creator = coordinator.peer(0);
                if (!invokeAndReceive(creator, "revamp-open", "workspace.open.looper", "click"))
                    return 1;
                if (!invokeAndReceive(creator, "revamp-force-sync", "looper.share-now", "click")) return 1;
                if (!waitForAll(coordinator, "forced sync completes with automatic sharing enabled",
                        [](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("pending_track_contributions").toArray().isEmpty() &&
                                content.value("outgoing_track_batches").toArray().isEmpty() &&
                                content.value("file_tasks_active").toInt() == 0;
                        }, states, 30s)) return 1;
                if (!waitForAll(coordinator, "high-detail WAV previews are built on all four peers",
                        [&](std::size_t peer, const QJsonObject&) {
                            const auto view = snapshotAll(coordinator.peer(peer), QStringLiteral("waveform-detail-%1").arg(peer));
                            bool found = false;
                            for (auto it = view.controls.cbegin(); it != view.controls.cend(); ++it) {
                                const auto lane = it.value().value("state").toObject();
                                if (!it.key().endsWith(".select") || !lane.value("has_wav").toBool()) continue;
                                const auto frames = lane.value("source_frames").toInteger();
                                if (frames <= 0 || lane.value("waveform_peak_bins").toInteger() != std::min<qint64>(16384, frames)) return false;
                                found = true;
                            }
                            return found;
                        }, states, 15s)) return 1;
                const auto before = snapshotAll(creator, "revamp-before");
                QString select, parent;
                for (auto it = before.controls.cbegin(); it != before.controls.cend(); ++it)
                {
                    const auto state = it.value().value("state").toObject();
                    if (it.key().startsWith("looper.lane.") && it.key().endsWith(".select") &&
                        state.value("has_wav").toBool() && state.value("item_kind").toInt() == 0)
                    {
                        select = it.key();
                        parent = state.value("item_id").toString();
                        break;
                    }
                }
                if (select.isEmpty() || !invokeAndReceive(creator, "revamp-select", select, "click") ||
                    !invokeAndReceive(creator, "revamp-duplicate", "looper.edit.duplicate", "click"))
                    return 1;
                const auto duplicated = snapshotAll(creator, "revamp-duplicated");
                QString child, childSelect;
                for (auto it = duplicated.controls.cbegin(); it != duplicated.controls.cend(); ++it)
                {
                    const auto state = it.value().value("state").toObject();
                    if (it.key().endsWith(".select") && state.value("item_kind").toInt() == 1 &&
                        state.value("track_id").toString() == parent)
                    {
                        child = state.value("item_id").toString();
                        childSelect = it.key();
                        break;
                    }
                }
                if (child.isEmpty())
                {
                    fail("Duplicate did not create a grouped clip through the real toolbar");
                    return 1;
                }
                if (!waitForAll(
                        coordinator, "grouped clip reaches exactly four peers",
                        [&](std::size_t, const QJsonObject &state) {
                    return state.value("content").toObject().value("lane_ids").toArray().contains(child);
                        },
                        states))
                    return 1;
                if (!invokeAndReceive(creator, "revamp-select-child", childSelect, "click") ||
                    !invokeAndReceive(creator, "revamp-remove-wav", "looper.edit.delete", "click"))
                    return 1;
                if (!waitForAll(
                        coordinator, "WAV removal retains track on every peer",
                        [&](std::size_t, const QJsonObject &state) {
                    const auto ids = state.value("content").toObject().value("lane_ids").toArray();
                    return !ids.contains(child) && ids.contains(parent);
                        },
                        states))
                    return 1;
                if (!invokeAndReceive(creator, "revamp-undo", "looper.edit.undo", "click"))
                    return 1;
                if (!waitForAll(
                        coordinator, "undo restores grouped clip on every peer",
                        [&](std::size_t, const QJsonObject &state) {
                    return state.value("content").toObject().value("lane_ids").toArray().contains(child);
                        },
                        states))
                    return 1;
                auto &recorder = coordinator.peer(1);
                const auto prior = runtimeSnapshot(recorder, "revamp-prior-take");
                if (!prior)
                    return 1;
                const auto oldPath =
                    prior->value("content").toObject().value("loopback_capture_path").toString();
                if (!invokeAndReceive(recorder, "revamp-recorder-open", "workspace.open.looper", "click") ||
                    !invokeAndReceive(recorder, "revamp-record-again", "looper.edit.record", "click"))
                    return 1;
                if (!waitForAll(
                        coordinator, "record again retains both takes on four peers",
                        [](std::size_t, const QJsonObject &state) {
                    const auto content = state.value("content").toObject();
                    return content.value("retained_take_count").toInt() >= 2 &&
                           !content.value("loopback_recording_running").toBool();
                        },
                        states))
                    return 1;
                const auto newPath =
                    states[1].value("content").toObject().value("loopback_capture_path").toString();
                if (newPath == oldPath || !QFileInfo::exists(oldPath))
                {
                    fail("Record again overwrote or deleted the earlier WAV");
                    return 1;
                }
                // Select a whole retained take through the actual row button while
                // playback continues, then propagate Undo and Redo to all four peers.
                if (!waitForAll(coordinator, "retained takes are ready for switching",
                        [](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("pending_asset_count").toInt() == 0 &&
                                content.value("file_tasks_active").toInt() == 0 &&
                                !content.value("prepared_mix_worker_running").toBool();
                        }, states, 30s)) return 1;
                const auto rootState = [&](const Snapshot& view) {
                    for (auto it = view.controls.cbegin(); it != view.controls.cend(); ++it) {
                        const auto state = it.value().value("state").toObject();
                        if (it.key().endsWith(".select") && state.value("item_id").toString() == parent &&
                            state.value("item_kind").toInt() == 0) return state;
                    }
                    return QJsonObject{};
                };
                for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
                    auto& peer = coordinator.peer(index);
                    if (!invokeAndReceive(peer, QStringLiteral("takes-open-%1").arg(index), "workspace.open.looper", "click")) return 1;
                    const auto view = snapshotAll(peer, QStringLiteral("takes-root-%1").arg(index));
                    QString expand;
                    for (auto it = view.controls.cbegin(); it != view.controls.cend(); ++it)
                        if (it.key().endsWith(".select") && it.value().value("state").toObject().value("item_id").toString() == parent)
                            expand = it.key().chopped(6) + "takes";
                    if (expand.isEmpty() || !invokeAndReceive(peer, QStringLiteral("takes-expand-%1").arg(index), expand, "click")) return 1;
                }
                const auto takes = snapshotAll(recorder, "takes-choices");
                const int originalTake = rootState(takes).value("take_number").toInt();
                QString useControl, takeId;
                int activeButtons = 0;
                for (auto it = takes.controls.cbegin(); it != takes.controls.cend(); ++it)
                    if (it.key().startsWith("looper.take.") && it.key().endsWith(".use")) {
                        const auto state = it.value().value("state").toObject();
                        if (state.value("checked").toBool()) ++activeButtons;
                        else if (state.value("enabled").toBool()) {
                            const auto candidateId = it.key().mid(12, it.key().size() - 16);
                            int number = 0;
                            for (auto lane = takes.controls.cbegin(); lane != takes.controls.cend(); ++lane) {
                                const auto value = lane.value().value("state").toObject();
                                if (lane.key().endsWith(".select") && value.value("item_id").toString() == candidateId)
                                    number = value.value("take_number").toInt();
                            }
                            if (useControl.isEmpty() || number != originalTake) {
                                useControl = it.key(); takeId = candidateId;
                            }
                        }
                    }
                // A comp/edited performance is allowed to have no whole take Active.
                if (activeButtons > 1 || useControl.isEmpty()) {
                    fail(QStringLiteral("take rows require at most one Active and an available Use Take: active=%1 root=%2")
                        .arg(activeButtons).arg(QString::fromUtf8(QJsonDocument(rootState(takes)).toJson(QJsonDocument::Compact))));
                    return 1;
                }
                int chosenTake = -1;
                for (auto it = takes.controls.cbegin(); it != takes.controls.cend(); ++it) {
                    const auto state = it.value().value("state").toObject();
                    if (it.key().endsWith(".select") && state.value("item_id").toString() == takeId)
                        chosenTake = state.value("take_number").toInt();
                }
                if (chosenTake < 1 || chosenTake == originalTake) return 1;
                if (!states[0].value("performance").toObject().value("global_transport_playing").toBool() &&
                    !invokeAndReceive(creator, "takes-play", "performance.track-toggle", "click")) return 1;
                if (!waitForAll(coordinator, "playback before take switching", [](std::size_t, const QJsonObject& state) {
                    return state.value("performance").toObject().value("global_transport_playing").toBool() &&
                        state.value("performance").toObject().value("prepared_source_playing").toBool();
                }, states, 15s)) return 1;
                const auto waitTake = [&](int number, bool indicator) {
                    return waitForAll(coordinator, QStringLiteral("take %1 and playback agree across four peers").arg(number),
                        [&](std::size_t index, const QJsonObject& state) {
                            const auto view = snapshotAll(coordinator.peer(index), QStringLiteral("take-state-%1").arg(index));
                            return rootState(view).value("take_number").toInt() == number &&
                                controlState(view, useControl).value("checked").toBool() == indicator &&
                                state.value("performance").toObject().value("global_transport_playing").toBool() &&
                                !state.value("content").toObject().value("prepared_mix_worker_running").toBool() &&
                                state.value("content").toObject().value("pending_asset_count").toInt() == 0;
                        }, states, 30s);
                };
                if (!invokeAndReceive(recorder, "takes-use", useControl, "click") || !waitTake(chosenTake, true) ||
                    !invokeAndReceive(recorder, "takes-undo", "looper.edit.undo", "click") || !waitTake(originalTake, false) ||
                    !invokeAndReceive(recorder, "takes-redo", "looper.edit.redo", "click") || !waitTake(chosenTake, true) ||
                    !invokeAndReceive(creator, "takes-stop", "performance.track-toggle", "click")) return 1;
                if (!waitForAll(coordinator, "take playback stops normally", [](std::size_t, const QJsonObject& state) {
                    return !state.value("performance").toObject().value("global_transport_playing").toBool();
                }, states, 15s)) return 1;
                const int takesBeforeRemoval = states[1].value("content").toObject().value("retained_take_count").toInt();
                if (!invokeAndReceive(recorder, "take-row-remove", useControl.chopped(3) + "remove", "click")) return 1;
                if (!waitForAll(coordinator, "row trash removes only the selected retained take across four peers",
                        [&](std::size_t peer, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            const auto view = snapshotAll(coordinator.peer(peer), QStringLiteral("removed-take-main-%1").arg(peer));
                            for (auto it = view.controls.cbegin(); it != view.controls.cend(); ++it) {
                                const auto item = it.value().value("state").toObject();
                                if (it.key().endsWith(".select") && item.value("has_wav").toBool() &&
                                    item.value("item_kind").toInt() <= 1 && item.value("take_number").toInt() == chosenTake &&
                                    (item.value("item_id").toString() == parent || item.value("track_id").toString() == parent)) return false;
                            }
                            return content.value("retained_take_count").toInt() < takesBeforeRemoval &&
                                !content.value("lane_ids").toArray().contains(takeId);
                        }, states, 30s)) return 1;
                if (!invokeAndReceive(recorder, "take-row-remove-undo", "looper.edit.undo", "click")) return 1;
                if (!waitForAll(coordinator, "Undo restores the removed retained take on four peers",
                        [&](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("retained_take_count").toInt() == takesBeforeRemoval &&
                                content.value("lane_ids").toArray().contains(takeId);
                        }, states, 30s)) return 1;
                // A native quick-arm workflow, two live loop passes, a Stop
                // requested by another peer, and per-layer Undo over four peers.
                if (!invokeAndReceive(recorder, "overdub-add", "looper.lane.add-empty", "click"))
                    return 1;
                const auto added = runtimeSnapshot(recorder, "overdub-added");
                if (!added)
                    return 1;
                const auto addedIds =
                    added->value("content").toObject().value("active_bank_lane_ids").toArray();
                const int target = addedIds.size() - 1;
                const QString targetControl = QStringLiteral("looper.lane.%1").arg(target);
                const auto initialTimeline = added->value("content").toObject().value("track_timeline_frames").toInteger();
                const int initialLanes = added->value("content").toObject().value("lane_count").toInt();
                const int initialTakes = added->value("content").toObject().value("retained_take_count").toInt();
                if (initialTimeline <= 0) return 1;
                if (!invokeAndReceive(creator, "continuous-clear-shared-loop", "looper.loop.clear", "click")) return 1;
                if (!waitForAll(coordinator, "loop clear propagates to every peer", [](std::size_t, const QJsonObject& state) {
                        const auto c = state.value("content").toObject();
                        return c.value("track_loop_start_seconds").toDouble() < 0 && c.value("track_loop_end_seconds").toDouble() < 0;
                    }, states, 15s)) return 1;
                if (!invokeAndReceive(recorder, "continuous-select", targetControl + ".select", "click") ||
                    !invokeAndReceive(recorder, "continuous-arm", targetControl + ".arm", "click")) return 1;
                QJsonObject missingCounter;
                if (!send(recorder, {{"type", "widget.inspect"}, {"id", "removed-bottom-position"}, {"object_name", "PerformancePosition"}}) ||
                    !receive(recorder, "command_rejected", missingCounter) ||
                    !missingCounter.value("reason").toString().contains("exactly one")) return 1;
                const int originalBeats = added->value("content").toObject().value("first_section").toObject().value("beats").toInt();
                if (!invokeAndReceive(creator, "armed-trim-expand", "grid.chord.section.expand", "click")) return 1;
                if (!waitForAll(coordinator, "empty trailing bar is added before armed Trim", [=](std::size_t, const QJsonObject& state) {
                        return state.value("content").toObject().value("first_section").toObject().value("beats").toInt() == originalBeats + 4;
                    }, states, 15s)) return 1;
                const auto armedView = snapshotAll(recorder, "armed-trim-control");
                if (!controlState(armedView, "looper.section.trim").value("enabled").toBool() ||
                    armedView.content.value("lane_recording_local_phase").toString() != "armed") {
                    fail("Trim Section must remain enabled while a track is only armed"); return 1;
                }
                openModal(recorder, "armed-trim-cancel-open", "looper.section.trim");
                closeModal(recorder, "armed-trim-cancel", "song.section-trim-dialog.cancel");
                openModal(recorder, "armed-trim-open", "looper.section.trim");
                closeModal(recorder, "armed-trim-confirm", "song.section-trim-dialog.confirm");
                const auto trimmedState = runtimeSnapshot(recorder, "armed-trimmed");
                if (!trimmedState) return 1;
                const int trimmedBeats = trimmedState->value("content").toObject().value("first_section").toObject().value("beats").toInt();
                if (trimmedBeats > originalBeats || trimmedState->value("content").toObject().value("lane_recording_local_phase").toString() != "armed") {
                    fail("armed Trim must remove empty bars and keep the track armed"); return 1;
                }
                if (!waitForAll(coordinator, "armed Trim converges on four peers", [=](std::size_t, const QJsonObject& state) {
                        return state.value("content").toObject().value("first_section").toObject().value("beats").toInt() == trimmedBeats;
                    }, states, 15s)) return 1;
                for (int beats = trimmedBeats; beats < originalBeats; beats += 4)
                    if (!invokeAndReceive(creator, QStringLiteral("armed-trim-restore-%1").arg(beats), "grid.chord.section.expand", "click")) return 1;
                if (!waitForAll(coordinator, "eight-bar recording fixture is restored after armed Trim", [=](std::size_t, const QJsonObject& state) {
                        return state.value("content").toObject().value("first_section").toObject().value("beats").toInt() == originalBeats &&
                            !state.value("content").toObject().value("prepared_mix_worker_running").toBool();
                    }, states, 15s)) return 1;
                if (!invokeAndReceive(recorder, "continuous-new-take", "looper.edit.new-take", "click") ||
                    !invokeAndReceive(recorder, "continuous-manual-stop", "looper.recording.manual-stop", "set-checked", true) ||
                    !invokeAndReceive(recorder, "continuous-no-count-in", "looper.recording.count-in", "set-checked", false) ||
                    !invokeAndReceive(recorder, "continuous-record-shortcut", "looper.recording.keep-metronome", "key-press", "Ctrl+R")) return 1;
                if (!waitForAll(coordinator, "unbounded recording grows past the old timeline without starting another pass",
                        [=](std::size_t peer, const QJsonObject& state) {
                            if (peer != 1) return true;
                            const auto content = state.value("content").toObject();
                            return content.value("track_live_recording_active").toBool() &&
                                content.value("track_record_loop_frames").toInteger() == 0 &&
                                content.value("track_record_frames").toInteger() > initialTimeline + 4800 &&
                                content.value("track_live_recording_cursor_frame").toInteger() > initialTimeline &&
                                content.value("track_timeline_frames").toInteger() >= content.value("track_live_recording_cursor_frame").toInteger() &&
                                content.value("track_live_recording_frames").toInteger() > initialTimeline;
                        }, states, 35s)) return 1;
                if (!invokeAndReceive(recorder, "continuous-stop-shortcut", "looper.recording.keep-metronome", "key-press", "Ctrl+R")) return 1;
                if (!waitForAll(coordinator, "continuous WAV remains one performance and extends all four timelines",
                        [=](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return !content.value("lane_recording_protected").toBool() &&
                                content.value("lane_recording_active_group_id").toString().isEmpty() &&
                                content.value("lane_count").toInt() == initialLanes &&
                                content.value("retained_take_count").toInt() == initialTakes &&
                                content.value("track_timeline_frames").toInteger() > initialTimeline &&
                                content.value("pending_asset_count").toInt() == 0 &&
                                content.value("pending_track_contributions").toArray().isEmpty() &&
                                content.value("outgoing_track_batches").toArray().isEmpty() &&
                                content.value("file_tasks_active").toInt() == 0 &&
                                !content.value("prepared_mix_worker_running").toBool();
                        }, states, 30s)) return 1;
                if (!waitForAll(coordinator, "long recorded WAVs retain all 16384 preview bins on four peers",
                        [&](std::size_t peer, const QJsonObject&) {
                            const auto view = snapshotAll(coordinator.peer(peer), QStringLiteral("continuous-detail-%1").arg(peer));
                            const auto lane = controlState(view, targetControl + ".select");
                            return lane.value("source_frames").toInteger() > 16384 &&
                                lane.value("waveform_peak_bins").toInteger() == 16384;
                        }, states, 15s)) return 1;
                if (!invokeAndReceive(recorder, "continuous-undo", "looper.edit.undo", "click")) return 1;
                if (!waitForAll(coordinator, "Undo removes the continuous capture in one step on four peers",
                        [&](std::size_t peer, const QJsonObject& state) {
                            const auto view = snapshotAll(coordinator.peer(peer), QStringLiteral("continuous-undone-%1").arg(peer));
                            return !controlState(view, targetControl + ".select").value("has_wav").toBool() &&
                                state.value("performance").toObject().value("global_transport_playing").toBool() &&
                                !state.value("performance").toObject().value("transport_pending").toBool() &&
                                state.value("content").toObject().value("pending_asset_count").toInt() == 0 &&
                                state.value("content").toObject().value("file_tasks_active").toInt() == 0 &&
                                !state.value("content").toObject().value("prepared_mix_worker_running").toBool();
                        }, states, 30s)) return 1;
                if (!invokeAndReceive(creator, "continuous-stop-playback", "performance.track-toggle", "click")) return 1;
                if (!waitForAll(coordinator, "continuous playback stops after Undo has settled", [](std::size_t, const QJsonObject& state) {
                        const auto performance = state.value("performance").toObject();
                        return !performance.value("global_transport_playing").toBool() &&
                            !performance.value("global_transport_requested_playing").toBool() &&
                            !performance.value("transport_pending").toBool();
                    }, states, 15s)) return 1;
                // Loop-pass coverage must select a loop explicitly; the timeline length is not a recording loop.
                if (!invokeAndReceive(creator, "overdub-loop-exact-markers", "looper.grid-lock", "set-checked", false)) return 1;
                for (const auto [ms, control] : {std::pair{0, "looper.loop.start"}, std::pair{2000, "looper.loop.end"}}) {
                    if (!invokeAndReceive(creator, QStringLiteral("overdub-loop-position-%1").arg(ms),
                            "looper.playback-cursor", "set-value", ms)) return 1;
                    if (!waitForAll(coordinator, QStringLiteral("explicit loop marker at %1 ms reaches all peers").arg(ms),
                            [=](std::size_t, const QJsonObject& state) {
                                return state.value("content").toObject().value("track_playhead_ms").toInteger() == ms;
                            }, states, 15s)) return 1;
                    if (!invokeAndReceive(recorder, QStringLiteral("overdub-shared-loop-boundary-%1").arg(ms), control, "click")) return 1;
                    if (!waitForAll(coordinator, "a joiner's loop edit updates every peer's markers",
                            [&](std::size_t peer, const QJsonObject& state) {
                                if (ms == 0) return state.value("content").toObject().value("track_loop_start_seconds").toDouble(-1) == 0;
                                const auto view = snapshotAll(coordinator.peer(peer), QStringLiteral("shared-loop-view-%1").arg(peer));
                                const auto cursor = controlState(view, "looper.playback-cursor");
                                return cursor.value("loop_start_frame").toInteger(-1) == 0 && cursor.value("loop_end_frame").toInteger() == ms * 48;
                            }, states, 15s)) return 1;
                }
                if (!added->value("performance").toObject().value("metronome_enabled").toBool() &&
                    !invokeAndReceive(recorder, "recording-global-click-on", "performance.metronome-toggle", "click")) return 1;
                if (!waitForAll(coordinator, "participant playback click enabled before recording override",
                        [](std::size_t peer, const QJsonObject& state) {
                            return peer != 1 || state.value("performance").toObject().value("metronome_enabled").toBool();
                        }, states, 15s)) return 1;
                if (!invokeAndReceive(recorder, "recording-click-off", "looper.recording.keep-metronome", "set-checked", false)) return 1;
                if (!invokeAndReceive(recorder, "overdub-select", targetControl + ".select", "click") ||
                    !invokeAndReceive(recorder, "overdub-mode", "looper.edit.overdub", "click") ||
                    !invokeAndReceive(recorder, "loop-punch-on", "looper.edit.punch", "click") ||
                    !invokeAndReceive(recorder, "overdub-record", "looper.edit.record", "click"))
                    return 1;
                if (!waitForAll(
                        coordinator, "live overdub and quick arm on four peers",
                        [&](std::size_t peer, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            if (!content.value("lane_recording_protected").toBool() ||
                                content.value("lane_recording_active_group_id").toString().isEmpty())
                                return false;
                            if (peer != 1)
                                return true;
                            const auto performance = state.value("performance").toObject();
                            const auto loopStart = content.value("track_record_loop_start_frame").toInteger();
                            const auto loopEnd = content.value("track_record_loop_end_frame").toInteger();
                            const auto cursorFrame = content.value("track_live_recording_cursor_frame").toInteger(-1);
                            return performance.value("metronome_enabled").toBool() &&
                                   content.value("recording_metronome_override").toBool() &&
                                   !content.value("effective_metronome_enabled").toBool() &&
                                   !content.value("recording_metronome_enabled").toBool() &&
                                   content.value("overdub_monitor_active").toBool() &&
                                   content.value("track_live_overdub_completed_passes").toInt() > 0 &&
                                   cursorFrame >= loopStart && cursorFrame < loopEnd &&
                                   content.value("track_record_frames").toInteger() >
                                       content.value("track_record_loop_frames").toInteger() + 4800;
                        },
                        states, 30s))
                    return 1;
                for (std::size_t peer = 0; peer < FourPeerCoordinator::kPeerCount; ++peer) {
                    const auto recordingView = snapshotAll(coordinator.peer(peer), QStringLiteral("recording-click-controls-%1").arg(peer));
                    if (controlState(recordingView, "performance.metronome-toggle").value("enabled").toBool() != (peer != 1) ||
                        controlState(recordingView, "looper.section.trim").value("enabled").toBool() ||
                        (peer == 1 && !controlState(recordingView, "looper.recording.keep-metronome").value("enabled").toBool())) {
                        fail("Only the recorder's global metronome control must be disabled; its recording click remains usable");
                        return 1;
                    }
                }
                for (const bool enabled : {true, false}) {
                    const auto framesBeforeToggle = states[1].value("content").toObject().value("track_record_frames").toInteger();
                    if (!invokeAndReceive(recorder, enabled ? "live-recording-click-on" : "live-recording-click-off",
                            "looper.recording.keep-metronome", "click")) return 1;
                    if (!waitForAll(coordinator, enabled ? "recording click enabled live" : "recording click disabled live",
                            [=](std::size_t peer, const QJsonObject& state) {
                                if (peer != 1) return true;
                                const auto content = state.value("content").toObject();
                                return state.value("performance").toObject().value("metronome_enabled").toBool() &&
                                    content.value("recording_metronome_override").toBool() &&
                                    content.value("recording_metronome_enabled").toBool() == enabled &&
                                    content.value("effective_metronome_enabled").toBool() == enabled &&
                                    content.value("track_live_recording_active").toBool() &&
                                    content.value("track_record_frames").toInteger() > framesBeforeToggle;
                            }, states, 15s)) return 1;
                }
                if (!invokeAndReceive(recorder, "overdub-stop-capture", "looper.edit.record", "click"))
                    return 1;
                if (!waitForAll(
                        coordinator, "toolbar stops recording while backing playback continues",
                        [](std::size_t peer, const QJsonObject& state)
                        {
                    const auto content = state.value("content").toObject();
                    const auto performance = state.value("performance").toObject();
                    return !content.value("lane_recording_protected").toBool() &&
                           content.value("lane_recording_active_group_id").toString().isEmpty() &&
                           performance.value("global_transport_playing").toBool() &&
                           performance.value("prepared_source_playing").toBool() &&
                           content.value("overdub_layer_count").toInt() >= 2 &&
                           (peer != 1 || (!content.value("recording_metronome_override").toBool() &&
                                          content.value("effective_metronome_enabled").toBool() &&
                                          performance.value("metronome_pattern_source_frame").toInteger() < content.value("track_record_loop_end_frame").toInteger() &&
                                          performance.value("prepared_timeline_span_overflows").toInteger() == 0 &&
                                          !content.value("track_live_recording_active").toBool() &&
                                          content.value("lane_recording_local_phase").toString() == "armed"));
                        },
                        states, 30s))
                    return 1;
                const int priorLayers =
                    states[1].value("content").toObject().value("overdub_layer_count").toInt();
                if (!controlState(snapshotAll(recorder, "global-click-restored-after-record-stop"),
                        "performance.metronome-toggle").value("enabled").toBool()) {
                    fail("Record Stop must restore the global metronome control while playback continues");
                    return 1;
                }
                if (!invokeAndReceive(recorder, "recording-global-click-off", "performance.metronome-toggle", "click") ||
                    !invokeAndReceive(recorder, "punch-retake-count-in", "looper.recording.count-in", "set-checked", true) ||
                    !invokeAndReceive(recorder, "recording-click-on", "looper.recording.keep-metronome", "set-checked", true)) return 1;
                if (!waitForAll(coordinator, "participant playback click disabled before an audible recording click",
                        [](std::size_t peer, const QJsonObject& state) {
                            return peer != 1 || !state.value("performance").toObject().value("metronome_enabled").toBool();
                        }, states, 15s)) return 1;
                if (!invokeAndReceive(recorder, "overdub-quick-retake", "looper.edit.record", "click"))
                    return 1;
                if (!waitForAll(
                        coordinator, "quick retake joins ongoing playback",
                        [](std::size_t peer, const QJsonObject& state)
                        {
                    const auto content = state.value("content").toObject();
                    return content.value("lane_recording_protected").toBool() &&
                           !content.value("lane_recording_active_group_id").toString().isEmpty() &&
                           (peer != 1 || (!state.value("performance").toObject().value("metronome_enabled").toBool() &&
                                          content.value("recording_metronome_override").toBool() &&
                                          content.value("effective_metronome_enabled").toBool() &&
                                          state.value("performance").toObject().value("metronome_pattern_source_frame").toInteger() < content.value("track_record_loop_end_frame").toInteger() &&
                                          state.value("performance").toObject().value("prepared_timeline_span_overflows").toInteger() == 0 &&
                                          content.value("track_live_recording_active").toBool() &&
                                          content.value("track_record_frames").toInteger() > 4800));
                        },
                        states, 30s))
                    return 1;
                if (!invokeAndReceive(coordinator.peer(2), "group-global-stop", "performance.track-toggle",
                                      "click"))
                    return 1;
                if (!waitForAll(
                        coordinator, "global stop finalizes overdub on all four peers",
                        [&](std::size_t peer, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return !content.value("lane_recording_protected").toBool() &&
                                   content.value("lane_recording_active_group_id").toString().isEmpty() &&
                                   !state.value("performance")
                                        .toObject()
                                        .value("global_transport_playing")
                                        .toBool() &&
                                   content.value("overdub_layer_count").toInt() > priorLayers &&
                                   (peer != 1 ||
                                    (!content.value("recording_metronome_override").toBool() &&
                                     !content.value("effective_metronome_enabled").toBool() &&
                                     content.value("lane_recording_local_phase").toString() == "armed"));
                        },
                        states, 30s))
                    return 1;
                if (!controlState(snapshotAll(recorder, "global-click-restored-after-playback-stop"),
                        "performance.metronome-toggle").value("enabled").toBool()) {
                    fail("Global Stop must restore the recorder's global metronome control");
                    return 1;
                }
                const int layers = states[1].value("content").toObject().value("overdub_layer_count").toInt();
                if (!invokeAndReceive(recorder, "loop-punch-off", "looper.edit.punch", "click") ||
                    !invokeAndReceive(recorder, "punch-retake-count-in-off", "looper.recording.count-in", "set-checked", false)) return 1;
                if (!invokeAndReceive(recorder, "undo-last-live-layer", "looper.edit.undo", "click"))
                    return 1;
                if (!waitForAll(
                        coordinator, "undo removes one shared overdub layer",
                        [&](std::size_t, const QJsonObject& state) {
                            return state.value("content").toObject().value("overdub_layer_count").toInt() ==
                                   layers - 1;
                        },
                        states, 30s))
                    return 1;
                if (!invokeAndReceive(recorder, "layer-rows-expand", targetControl + ".takes", "click")) return 1;
                const auto layerRows = snapshotAll(recorder, "layer-row-actions");
                QString layerRemove, layerId;
                for (auto it = layerRows.controls.cbegin(); it != layerRows.controls.cend(); ++it)
                    if (it.key().startsWith("looper.layer.") && it.key().endsWith(".remove") &&
                        it.value().value("state").toObject().value("enabled").toBool())
                    {
                        layerRemove = it.key();
                        layerId = layerRemove.mid(13, layerRemove.size() - 20);
                        break;
                    }
                if (layerRemove.isEmpty() || !invokeAndReceive(recorder, "layer-row-remove", layerRemove, "click")) return 1;
                if (!waitForAll(coordinator, "row trash removes just one overdub layer across four peers",
                        [&](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("overdub_layer_count").toInt() == layers - 2 &&
                                !content.value("lane_ids").toArray().contains(layerId);
                        }, states, 30s)) return 1;
                if (!invokeAndReceive(recorder, "layer-row-remove-undo", "looper.edit.undo", "click")) return 1;
                if (!waitForAll(coordinator, "Undo restores the removed layer on four peers",
                        [&](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("overdub_layer_count").toInt() == layers - 1 &&
                                content.value("lane_ids").toArray().contains(layerId);
                        }, states, 30s)) return 1;
                const int retainedBeforeNewTake = states[1].value("content").toObject().value("retained_take_count").toInt();
                if (!invokeAndReceive(recorder, "stack-new-take-mode", "looper.edit.new-take", "click") ||
                    !invokeAndReceive(recorder, "stack-new-take-record", "looper.edit.record", "click")) return 1;
                if (!waitForAll(coordinator, "new independent take records over the retained layer stack",
                        [](std::size_t peer, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("lane_recording_protected").toBool() &&
                                (peer != 1 || content.value("track_record_frames").toInteger() >
                                    content.value("track_record_loop_frames").toInteger() / 4);
                        }, states, 30s)) return 1;
                if (!invokeAndReceive(recorder, "stack-new-take-stop", "looper.edit.record", "click")) return 1;
                if (!waitForAll(coordinator, "new take keeps the previous layers as a silent alternative on four peers",
                        [&](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return !content.value("lane_recording_protected").toBool() &&
                                content.value("overdub_layer_count").toInt() == layers - 1 &&
                                content.value("audible_overdub_layer_count").toInt() == 0 &&
                                content.value("retained_take_count").toInt() >= retainedBeforeNewTake + 2;
                        }, states, 30s)) return 1;
                waitForControlState(creator, "stack-new-take-finalized", "performance.track-toggle",
                    [](const QJsonObject& state, const QJsonObject& performance) {
                        return state.value("enabled").toBool() && performance.value("global_transport_playing").toBool();
                    }, 30s);
                if (!invokeAndReceive(creator, "stack-new-take-playback-stop", "performance.track-toggle", "click")) return 1;
                if (!waitForAll(coordinator, "shared Stop commits before editing the retained take stack",
                        [](std::size_t, const QJsonObject& state) {
                            const auto performance = state.value("performance").toObject();
                            return !performance.value("global_transport_requested_playing").toBool() &&
                                !performance.value("global_transport_playing").toBool() &&
                                !performance.value("transport_pending").toBool();
                        }, states, 15s)) return 1;
                const auto stackTakes = snapshotAll(recorder, "stack-take-rows");
                QString stackUse;
                for (auto it = stackTakes.controls.cbegin(); it != stackTakes.controls.cend(); ++it) {
                    const auto value = it.value().value("state").toObject();
                    if (it.key().endsWith(".select") && value.value("item_kind").toInt() == 2 &&
                        value.value("track_id").toString() == addedIds[target].toString() && value.value("take_number").toInt() == 1)
                        stackUse = "looper.take." + value.value("item_id").toString() + ".use";
                }
                if (stackUse.isEmpty() || !invokeAndReceive(recorder, "stack-use-take-one", stackUse, "click")) return 1;
                if (!waitForAll(coordinator, "Use Take restores every owned overdub layer on four peers",
                        [&](std::size_t, const QJsonObject& state) {
                            return state.value("content").toObject().value("audible_overdub_layer_count").toInt() == layers - 1;
                        }, states, 30s)) return 1;
                if (!invokeAndReceive(recorder, "stack-use-undo", "looper.edit.undo", "click")) return 1;
                if (!waitForAll(coordinator, "Undo returns to the separate new take on four peers",
                        [](std::size_t, const QJsonObject& state) {
                            return state.value("content").toObject().value("audible_overdub_layer_count").toInt() == 0;
                        }, states, 30s)) return 1;
                if (!invokeAndReceive(recorder, "stack-recording-undo", "looper.edit.undo", "click")) return 1;
                if (!waitForAll(coordinator, "Undo new take restores the original layer stack on four peers",
                        [&](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("retained_take_count").toInt() == retainedBeforeNewTake &&
                                content.value("audible_overdub_layer_count").toInt() == layers - 1;
                        }, states, 30s)) return 1;
                const auto retainedTakes = states[1].value("content").toObject().value("retained_take_count").toInt();
                const auto layerTrackId = addedIds[target];
                if (!invokeAndReceive(recorder, "clear-layer-track-select", targetControl + ".select", "click") ||
                    !invokeAndReceive(recorder, "clear-layer-track-audio", "looper.edit.delete", "click"))
                    return 1;
                if (!waitForAll(coordinator, "whole-track removal clears layers and retains the empty lane on four peers",
                        [&](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("overdub_layer_count").toInt() == 0 &&
                                content.value("retained_take_count").toInt() == retainedTakes &&
                                content.value("active_bank_lane_ids").toArray().contains(layerTrackId);
                        }, states, 30s)) return 1;
                if (!invokeAndReceive(recorder, "undo-clear-layer-track", "looper.edit.undo", "click")) return 1;
                if (!waitForAll(coordinator, "Undo restores every removed layer on four peers",
                        [&](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("overdub_layer_count").toInt() == layers - 1 &&
                                content.value("retained_take_count").toInt() == retainedTakes &&
                                content.value("active_bank_lane_ids").toArray().contains(layerTrackId);
                        }, states, 30s)) return 1;
                if (!waitForAll(coordinator, "track sharing and mix updates settle before cursor placement",
                        [](std::size_t, const QJsonObject& state) {
                            const auto content = state.value("content").toObject();
                            return content.value("pending_asset_count").toInt() == 0 &&
                                content.value("pending_track_contributions").toArray().isEmpty() &&
                                content.value("outgoing_track_batches").toArray().isEmpty() &&
                                content.value("file_tasks_active").toInt() == 0 &&
                                !content.value("prepared_mix_worker_running").toBool();
                        }, states, 30s)) return 1;
                // Late take and mix callbacks must not undo the earlier shared
                // stop. Check again after the edits without issuing a new stop.
                for (std::size_t peer = 0; peer < states.size(); ++peer) {
                    const auto performance = states[peer].value("performance").toObject();
                    if (performance.value("global_transport_requested_playing").toBool() ||
                        performance.value("global_transport_playing").toBool() ||
                        performance.value("prepared_source_playing").toBool() ||
                        performance.value("transport_pending").toBool()) {
                        fail(QStringLiteral("Peer %1 resumed after shared Stop while the take stack settled")
                            .arg(peer + 1));
                        return 1;
                    }
                }
                for (const auto [ms, control] : {std::pair{2000, "looper.loop.start"}, std::pair{4000, "looper.loop.end"}}) {
                    if (!invokeAndReceive(recorder, QStringLiteral("seek-loop-marker-%1").arg(ms),
                            "looper.playback-cursor", "set-value", ms)) return 1;
                    if (!waitForAll(coordinator, "seek-loop marker is shared before setting boundary",
                            [=](std::size_t, const QJsonObject& state) {
                                return state.value("content").toObject().value("track_playhead_ms").toInteger() == ms;
                            }, states, 15s)) return 1;
                    if (!invokeAndReceive(creator, QStringLiteral("seek-shared-loop-boundary-%1").arg(ms), control, "click")) return 1;
                    if (!waitForAll(coordinator, "creator loop edits are visible on every peer",
                            [&](std::size_t peer, const QJsonObject& state) {
                                if (ms == 2000) return state.value("content").toObject().value("track_loop_start_seconds").toDouble(-1) == 2;
                                const auto view = snapshotAll(coordinator.peer(peer), QStringLiteral("creator-loop-view-%1").arg(peer));
                                const auto cursor = controlState(view, "looper.playback-cursor");
                                return cursor.value("loop_start_frame").toInteger() == 96000 && cursor.value("loop_end_frame").toInteger() == ms * 48;
                            }, states, 15s)) return 1;
                }
                if (!invokeAndReceive(recorder, "seek-snap-off", "looper.grid-lock", "set-checked", false) ||
                    !invokeAndReceive(recorder, "park-unsnapped-marker", "looper.playback-cursor", "set-value", 9325)) return 1;
                if (!waitForAll(coordinator, "unsnapped cursor retains its fractional beat on four peers",
                        [](std::size_t, const QJsonObject& state) {
                            return state.value("content").toObject().value("track_playhead_ms").toInteger() == 9325;
                        }, states, 15s)) return 1;
                if (!invokeAndReceive(recorder, "seek-snap-on", "looper.grid-lock", "set-checked", true) ||
                    !invokeAndReceive(recorder,"park-timeline-marker","looper.playback-cursor","set-value",9325)) return 1;
                if(!waitForAll(coordinator,"stopped marker is shared across empty timeline space",[](std::size_t,const QJsonObject& state) {
                    return state.value("content").toObject().value("track_playhead_ms").toInteger()==9000;
                },states,15s)) return 1;
                for (std::size_t peer = 0; peer < FourPeerCoordinator::kPeerCount; ++peer) {
                    const auto clickView = snapshotAll(coordinator.peer(peer), QStringLiteral("seek-phase-click-%1").arg(peer));
                    if (!clickView.performance.value("metronome_enabled").toBool() &&
                        !invokeAndReceive(coordinator.peer(peer), QStringLiteral("seek-phase-click-on-%1").arg(peer),
                            "performance.metronome-toggle", "click")) return 1;
                }
                if(!invokeAndReceive(creator,"play-from-parked-marker","performance.track-toggle","click")) return 1;
                if(!waitForAll(coordinator,"four engines play from the selected marker",[](std::size_t,const QJsonObject& state) {
                    const auto perf=state.value("performance").toObject();
                    const auto marker=state.value("content").toObject().value("track_playhead_ms").toInteger();
                    return perf.value("metronome_pattern_origin_valid").toBool() &&
                        std::abs(perf.value("metronome_pattern_origin_frame").toDouble() -
                            perf.value("metronome_pattern_origin_position").toDouble() - 432000.0) < 1.0 &&
                        perf.value("global_transport_playing").toBool() && perf.value("prepared_source_playing").toBool() &&
                        perf.value("prepared_source_frame").toInteger()>=432000 && marker>=9000 && marker<13000;
                },states,15s)) return 1;
                if (!invokeAndReceive(recorder, "seek-while-playing-snapped-beat", "looper.playback-cursor", "set-value", 10825)) return 1;
                if (!waitForAll(coordinator, "queued jam seek preserves the selected beat and its click phase on four peers",
                        [](std::size_t, const QJsonObject& state) {
                            const auto performance = state.value("performance").toObject();
                            const auto marker = state.value("content").toObject().value("track_playhead_ms").toInteger();
                            return performance.value("global_transport_playing").toBool() &&
                                performance.value("prepared_source_frame").toInteger() >= 504000 && marker >= 10500 && marker < 13000 &&
                                std::abs(performance.value("metronome_pattern_origin_frame").toDouble() -
                                    performance.value("metronome_pattern_origin_position").toDouble() - 504000.0) < 1.0;
                        }, states, 15s)) return 1;
                if (!invokeAndReceive(recorder, "loop-reentry-snap-off", "looper.grid-lock", "set-checked", false) ||
                    !invokeAndReceive(recorder, "seek-before-active-loop", "looper.playback-cursor", "set-value", 1000)) return 1;
                if (!waitForAll(coordinator, "seeking before the active loop plays into it and resumes looping on all four peers",
                        [](std::size_t, const QJsonObject& state) {
                            const auto performance = state.value("performance").toObject();
                            const auto marker = state.value("content").toObject().value("track_playhead_ms").toInteger();
                            return performance.value("global_transport_playing").toBool() &&
                                performance.value("prepared_source_frame").toInteger() >= 96000 &&
                                performance.value("prepared_source_frame").toInteger() < 192000 && marker >= 2000 && marker < 4000 &&
                                performance.value("metronome_pattern_source_frame").toInteger() >= 96000 &&
                                performance.value("metronome_pattern_source_frame").toInteger() < 192000 &&
                                std::abs(performance.value("metronome_pattern_origin_frame").toDouble() -
                                    performance.value("metronome_pattern_origin_position").toDouble() - 48000.0) < 1.0;
                        }, states, 15s)) return 1;
                if(!invokeAndReceive(creator,"stop-parked-playback","performance.track-toggle","click")) return 1;
                if(!waitForAll(coordinator,"parked playback stops on all peers",[](std::size_t,const QJsonObject& state) {
                    return !state.value("performance").toObject().value("global_transport_playing").toBool();
                },states,15s)) return 1;
                const int originalItems = states[0].value("content").toObject().value("active_bank_lane_ids").toArray().size();
                if (!invokeAndReceive(creator, "duplicate-timeline-shortcut", "looper.recording.keep-metronome", "key-press", "Ctrl+Shift+D")) return 1;
                if (!waitForAll(coordinator, "timeline keyboard shortcut duplicates the arrangement on four peers",
                        [=](std::size_t, const QJsonObject& state) {
                            return state.value("content").toObject().value("active_bank_lane_ids").toArray().size() > originalItems;
                        }, states, 15s)) return 1;
                if (!invokeAndReceive(creator, "undo-timeline-shortcut", "looper.edit.undo", "click")) return 1;
                if (!waitForAll(coordinator, "timeline shortcut is undone as one shared edit",
                        [=](std::size_t, const QJsonObject& state) {
                            return state.value("content").toObject().value("active_bank_lane_ids").toArray().size() == originalItems;
                        }, states, 15s)) return 1;
            }
        }
        else
        {
            for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
                if (!exerciseLoopbackLaneWorkflow(coordinator.peer(index),
                        QStringLiteral("loopback-peer-%1-").arg(index + 1))) return 1;
            }
        }
        for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
            auto& peer = coordinator.peer(index);
            QJsonObject event;
            if (!send(peer, {{QStringLiteral("type"), QStringLiteral("shutdown")},
                    {QStringLiteral("id"), QStringLiteral("shutdown-%1").arg(index + 1)}}) ||
                !receive(peer, QStringLiteral("command_applied"), event) ||
                !receive(peer, QStringLiteral("shutdown"), event)) return 1;
            int code = -1;
            if (!peer.waitForExit(60s, code, error) || code != 0) return 1;
        }
        if (failures != 0) return 1;
        coordinator.markSuccessful();
        std::cout << "four-peer loopback recording, lane import, and sharing checks passed\n";
        return 0;
    }

    if (!startupOnly) {
    for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
        auto& peer = coordinator.peer(index);
        const QString peerPrefix = QStringLiteral("peer-%1-").arg(index + 1);

        Snapshot local = snapshotAll(peer, peerPrefix + QStringLiteral("local-engine"));
        requireControls(local, QStringLiteral("Local Engine"), {
            "application.local-engine.cancel",
            "application.local-engine.sample-rate",
            "application.local-engine.buffer-size",
            "application.local-engine.input-channels",
            "application.local-engine.output-channels",
            "application.local-engine.save-defaults",
        });
        const QString localSampleRate = QStringLiteral(
            "application.local-engine.sample-rate");
        const QString localBufferSize = QStringLiteral(
            "application.local-engine.buffer-size");
        const QString localInputChannels = QStringLiteral(
            "application.local-engine.input-channels");
        const QString localOutputChannels = QStringLiteral(
            "application.local-engine.output-channels");
        const int originalLocalSampleRate = controlState(local, localSampleRate)
            .value(QStringLiteral("index")).toInt(-1);
        const int localSampleRateCount = controlState(local, localSampleRate)
            .value(QStringLiteral("count")).toInt();
        const int originalLocalBufferSize = controlState(local, localBufferSize)
            .value(QStringLiteral("index")).toInt(-1);
        const int localBufferSizeCount = controlState(local, localBufferSize)
            .value(QStringLiteral("count")).toInt();
        const QString originalLocalInput = controlState(local, localInputChannels)
            .value(QStringLiteral("text")).toString();
        const QString originalLocalOutput = controlState(local, localOutputChannels)
            .value(QStringLiteral("text")).toString();
        if (originalLocalSampleRate < 0 || localSampleRateCount < 2 ||
            originalLocalBufferSize < 0 || localBufferSizeCount < 2) {
            fail(QStringLiteral("Local Engine choices are not testable"));
        } else {
            (void)invokeAndReceive(
                peer,
                peerPrefix + QStringLiteral("change-local-rate"),
                localSampleRate,
                QStringLiteral("set-index"),
                (originalLocalSampleRate + 1) % localSampleRateCount);
            (void)invokeAndReceive(
                peer,
                peerPrefix + QStringLiteral("change-local-buffer"),
                localBufferSize,
                QStringLiteral("set-index"),
                (originalLocalBufferSize + 1) % localBufferSizeCount);
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-local-input"),
            localInputChannels,
            QStringLiteral("set-text"),
            QStringLiteral("2,3"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-local-output"),
            localOutputChannels,
            QStringLiteral("set-text"),
            QStringLiteral("4,5"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-local-save-defaults"),
            QStringLiteral("application.local-engine.save-defaults"),
            QStringLiteral("set-checked"),
            true);
        local = snapshotAll(
            peer, peerPrefix + QStringLiteral("changed-local-engine"));
        if (controlState(local, localInputChannels)
                .value(QStringLiteral("text")).toString() != QStringLiteral("2,3") ||
            controlState(local, localOutputChannels)
                .value(QStringLiteral("text")).toString() != QStringLiteral("4,5") ||
            !controlState(local, QStringLiteral("application.local-engine.save-defaults"))
                .value(QStringLiteral("checked")).toBool()) {
            fail(QStringLiteral("Local Engine edits were not reflected before Cancel"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("cancel-local"),
            QStringLiteral("application.local-engine.cancel"),
            QStringLiteral("click"));
        exerciseResponsiveTransport(peer, peerPrefix + QStringLiteral("transport-layout-"));

        const QString startOpen = peerPrefix + QStringLiteral("open-start");
        openModal(peer, startOpen, QStringLiteral("session.start"));
        Snapshot start = snapshotAll(peer, peerPrefix + QStringLiteral("start"));
        requireControls(start, QStringLiteral("Start Jam"), {
            "session.dialog.bind-host",
            "session.dialog.port",
            "session.dialog.create-profile",
            "session.start-dialog.sample-rate",
            "session.start-dialog.buffer-size",
            "session.start-dialog.test-device",
            "session.start-dialog.accept",
            "session.start-dialog.save-defaults",
            "session.start-dialog.refresh-devices",
            "session.start-dialog.new-session",
            "session.start-dialog.cancel",
        });
        const int originalSampleRateIndex = controlState(
            start, QStringLiteral("session.start-dialog.sample-rate"))
            .value(QStringLiteral("index")).toInt(-1);
        const int sampleRateCount = controlState(
            start, QStringLiteral("session.start-dialog.sample-rate"))
            .value(QStringLiteral("count")).toInt();
        const int changedSampleRateIndex = originalSampleRateIndex == 0 ? 1 : 0;
        if (originalSampleRateIndex < 0 || changedSampleRateIndex >= sampleRateCount) {
            fail(QStringLiteral("Start Jam sample-rate choices are not testable"));
        } else {
            (void)invokeAndReceive(
                peer,
                peerPrefix + QStringLiteral("change-start-rate"),
                QStringLiteral("session.start-dialog.sample-rate"),
                QStringLiteral("set-index"),
                changedSampleRateIndex);
            start = snapshotAll(peer, peerPrefix + QStringLiteral("changed-start"));
            if (controlState(start, QStringLiteral("session.start-dialog.sample-rate"))
                    .value(QStringLiteral("index")).toInt(-1) != changedSampleRateIndex) {
                fail(QStringLiteral("Start Jam sample-rate edit was not reflected"));
            }
        }
        const QString originalStartBind = controlState(
            start, QStringLiteral("session.dialog.bind-host"))
            .value(QStringLiteral("text")).toString();
        const int originalStartPort = controlState(
            start, QStringLiteral("session.dialog.port"))
            .value(QStringLiteral("value")).toInt();
        const int originalCreateProfile = controlState(
            start, QStringLiteral("session.dialog.create-profile"))
            .value(QStringLiteral("index")).toInt(-1);
        const int createProfileCount = controlState(
            start, QStringLiteral("session.dialog.create-profile"))
            .value(QStringLiteral("count")).toInt();
        const int originalStartBuffer = controlState(
            start, QStringLiteral("session.start-dialog.buffer-size"))
            .value(QStringLiteral("index")).toInt(-1);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-start-bind"),
            QStringLiteral("session.dialog.bind-host"),
            QStringLiteral("set-text"),
            QStringLiteral("198.51.100.19"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-start-port"),
            QStringLiteral("session.dialog.port"),
            QStringLiteral("set-value"),
            50001);
        if (originalCreateProfile < 0 || createProfileCount < 2) {
            fail(QStringLiteral("Start Jam profile choices are not testable"));
        } else {
            (void)invokeAndReceive(
                peer,
                peerPrefix + QStringLiteral("change-create-profile"),
                QStringLiteral("session.dialog.create-profile"),
                QStringLiteral("set-index"),
                (originalCreateProfile + 1) % createProfileCount);
            start = snapshotAll(
                peer, peerPrefix + QStringLiteral("changed-start-profile"));
            if (controlState(start, QStringLiteral("session.start-dialog.buffer-size"))
                    .value(QStringLiteral("index")).toInt(-1) == originalStartBuffer) {
                fail(QStringLiteral(
                    "Start Jam profile edit did not update its owned tuning draft"));
            }
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-start"),
            QStringLiteral("session.start-dialog.cancel"));

        const QString startReopen = peerPrefix + QStringLiteral("reopen-start");
        openModal(peer, startReopen, QStringLiteral("session.start"));
        start = snapshotAll(peer, peerPrefix + QStringLiteral("reopened-start"));
        if (controlState(start, QStringLiteral("session.start-dialog.sample-rate"))
                .value(QStringLiteral("index")).toInt(-1) != originalSampleRateIndex) {
            fail(QStringLiteral("Start Jam cancel did not restore the sample rate"));
        }
        if (controlState(start, QStringLiteral("session.dialog.bind-host"))
                .value(QStringLiteral("text")).toString() != originalStartBind ||
            controlState(start, QStringLiteral("session.dialog.port"))
                .value(QStringLiteral("value")).toInt() != originalStartPort ||
            controlState(start, QStringLiteral("session.dialog.create-profile"))
                .value(QStringLiteral("index")).toInt(-1) != originalCreateProfile ||
            controlState(start, QStringLiteral("session.start-dialog.buffer-size"))
                .value(QStringLiteral("index")).toInt(-1) != originalStartBuffer) {
            fail(QStringLiteral(
                "Start Jam cancel leaked connection or profile draft state"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-reopened-start"),
            QStringLiteral("session.start-dialog.cancel"));

        const QString joinOpen = peerPrefix + QStringLiteral("open-join");
        openModal(peer, joinOpen, QStringLiteral("session.join"));
        Snapshot join = snapshotAll(peer, peerPrefix + QStringLiteral("join"));
        requireControls(join, QStringLiteral("Join Jam"), {
            "session.dialog.invite-url",
            "session.dialog.bind-host",
            "session.dialog.port",
            "session.join-dialog.profile",
            "session.join-dialog.buffer-size",
            "session.join-dialog.test-device",
            "session.join-dialog.accept",
            "session.join-dialog.save-defaults",
            "session.join-dialog.refresh-devices",
            "session.join-dialog.cancel",
        });
        const QString originalJoinBind = controlState(
            join, QStringLiteral("session.dialog.bind-host"))
            .value(QStringLiteral("text")).toString();
        const int originalJoinPort = controlState(
            join, QStringLiteral("session.dialog.port"))
            .value(QStringLiteral("value")).toInt();
        const int originalJoinProfile = controlState(
            join, QStringLiteral("session.join-dialog.profile"))
            .value(QStringLiteral("index")).toInt(-1);
        const int joinProfileCount = controlState(
            join, QStringLiteral("session.join-dialog.profile"))
            .value(QStringLiteral("count")).toInt();
        const int originalJoinBuffer = controlState(
            join, QStringLiteral("session.join-dialog.buffer-size"))
            .value(QStringLiteral("index")).toInt(-1);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-invite"),
            QStringLiteral("session.dialog.invite-url"),
            QStringLiteral("set-text"),
            QStringLiteral("jam2://modal-cancel-proof"));
        join = snapshotAll(peer, peerPrefix + QStringLiteral("changed-join"));
        if (controlState(join, QStringLiteral("session.dialog.invite-url"))
                .value(QStringLiteral("text")).toString() !=
            QStringLiteral("jam2://modal-cancel-proof")) {
            fail(QStringLiteral("Join Jam invite edit was not reflected"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-join-bind"),
            QStringLiteral("session.dialog.bind-host"),
            QStringLiteral("set-text"),
            QStringLiteral("203.0.113.27"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-join-port"),
            QStringLiteral("session.dialog.port"),
            QStringLiteral("set-value"),
            50002);
        if (originalJoinProfile < 0 || joinProfileCount < 2) {
            fail(QStringLiteral("Join Jam profile choices are not testable"));
        } else {
            (void)invokeAndReceive(
                peer,
                peerPrefix + QStringLiteral("change-join-profile"),
                QStringLiteral("session.join-dialog.profile"),
                QStringLiteral("set-index"),
                (originalJoinProfile + 1) % joinProfileCount);
            join = snapshotAll(
                peer, peerPrefix + QStringLiteral("changed-join-profile"));
            if (controlState(join, QStringLiteral("session.join-dialog.buffer-size"))
                    .value(QStringLiteral("index")).toInt(-1) == originalJoinBuffer) {
                fail(QStringLiteral(
                    "Join Jam profile edit did not update its owned tuning draft"));
            }
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-join"),
            QStringLiteral("session.join-dialog.cancel"));

        const QString joinReopen = peerPrefix + QStringLiteral("reopen-join");
        openModal(peer, joinReopen, QStringLiteral("session.join"));
        join = snapshotAll(peer, peerPrefix + QStringLiteral("reopened-join"));
        if (controlState(join, QStringLiteral("session.dialog.invite-url"))
                .value(QStringLiteral("text")).toString() !=
            QStringLiteral("jam2://modal-cancel-proof")) {
            fail(QStringLiteral("Join Jam cancel did not preserve the unsubmitted invite draft"));
        }
        if (controlState(join, QStringLiteral("session.dialog.bind-host"))
                .value(QStringLiteral("text")).toString() != originalJoinBind ||
            controlState(join, QStringLiteral("session.dialog.port"))
                .value(QStringLiteral("value")).toInt() != originalJoinPort ||
            controlState(join, QStringLiteral("session.join-dialog.profile"))
                .value(QStringLiteral("index")).toInt(-1) != originalJoinProfile ||
            controlState(join, QStringLiteral("session.join-dialog.buffer-size"))
                .value(QStringLiteral("index")).toInt(-1) != originalJoinBuffer) {
            fail(QStringLiteral(
                "Join Jam cancel preserved state beyond the documented invite draft"));
        }
        if (join.jam.value(QStringLiteral("role")).toString() != QStringLiteral("inactive") ||
            join.jam.value(QStringLiteral("network_running")).toBool()) {
            fail(QStringLiteral("Join Jam cancel started or retained a network session"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-reopened-join"),
            QStringLiteral("session.join-dialog.cancel"));

        const QString syncOpen = peerPrefix + QStringLiteral("open-sync");
        openModal(peer, syncOpen, QStringLiteral("session.jam-sync"));
        Snapshot sync = snapshotAll(peer, peerPrefix + QStringLiteral("jam-sync"));
        requireControls(sync, QStringLiteral("Jam Sync"), {
            "session.jam-sync-dialog.track-lanes",
            "session.jam-sync-dialog.automatic-wavs",
            "session.jam-sync-dialog.generated-ideas",
            "session.jam-sync-dialog.global-playback",
            "session.jam-sync-dialog.metronome-state",
            "session.jam-sync-dialog.recordings",
            "session.jam-sync-dialog.apply",
            "session.jam-sync-dialog.cancel",
        });
        const bool originalTrackLanes = controlState(
            sync, QStringLiteral("session.jam-sync-dialog.track-lanes"))
            .value(QStringLiteral("checked")).toBool();
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-track-policy"),
            QStringLiteral("session.jam-sync-dialog.track-lanes"),
            QStringLiteral("set-checked"),
            !originalTrackLanes);
        sync = snapshotAll(peer, peerPrefix + QStringLiteral("changed-sync"));
        if (controlState(sync, QStringLiteral("session.jam-sync-dialog.track-lanes"))
                .value(QStringLiteral("checked")).toBool() == originalTrackLanes) {
            fail(QStringLiteral("Jam Sync policy edit was not reflected"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-sync"),
            QStringLiteral("session.jam-sync-dialog.cancel"));

        const QString syncReopen = peerPrefix + QStringLiteral("reopen-sync");
        openModal(peer, syncReopen, QStringLiteral("session.jam-sync"));
        sync = snapshotAll(peer, peerPrefix + QStringLiteral("reopened-sync"));
        if (controlState(sync, QStringLiteral("session.jam-sync-dialog.track-lanes"))
                .value(QStringLiteral("checked")).toBool() != originalTrackLanes) {
            fail(QStringLiteral("Jam Sync cancel changed the active policy"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-reopened-sync"),
            QStringLiteral("session.jam-sync-dialog.cancel"));

        openModal(
            peer,
            peerPrefix + QStringLiteral("open-settings"),
            QStringLiteral("application.settings"));
        Snapshot settings = snapshotAll(
            peer, peerPrefix + QStringLiteral("settings"));
        requireControls(settings, QStringLiteral("Settings"), {
            "application.settings-dialog.navigation",
            "application.settings-dialog.audio.local.sample-rate",
            "application.settings-dialog.audio.local.buffer-size",
            "application.settings-dialog.audio.local.input-channels",
            "application.settings-dialog.audio.local.output-channels",
            "application.settings-dialog.audio.local.split-network-by-role",
            "application.settings-dialog.audio.network.input-channels",
            "application.settings-dialog.audio.create.input-channels",
            "application.settings-dialog.create-connection.bind-host",
            "application.settings-dialog.create-connection.connection-strategy",
            "application.settings-dialog.create-connection.public-host",
            "application.settings-dialog.create-connection.stun-server",
            "application.settings-dialog.create.audio-quality",
            "application.settings-dialog.create.tuning.profile",
            "application.settings-dialog.create.tuning.playback-prefill",
            "application.settings-dialog.create.runtime.diagnostics",
            "application.settings-dialog.join.bind-host",
            "application.settings-dialog.join.tuning.profile",
            "application.settings-dialog.join.tuning.playback-prefill",
            "application.settings-dialog.join.runtime.diagnostics",
            "application.settings-dialog.logs.folder",
            "application.settings-dialog.recording.input-until-stopped",
            "application.settings-dialog.recording.input-duration",
            "application.settings-dialog.startup.generate-idea",
            "application.settings-dialog.ideas.exact-bpm",
            "application.settings-dialog.ideas.bpm",
            "application.settings-dialog.ideas.render-on-startup",
            "application.settings-dialog.levels.monitor-enabled",
            "application.settings-dialog.metronome.compensation-deadband",
            "application.settings-dialog.views.performance-chord-preview",
            "application.settings-dialog.sync.track-lanes",
            "application.settings-dialog.sync.automatic-wavs",
            "application.settings-dialog.sync.global-playback",
            "application.settings-dialog.sync.listening-tools",
            "application.settings-dialog.sync.metronome-state",
            "application.settings-dialog.sync.recordings",
            "application.settings-dialog.save",
            "application.settings-dialog.cancel",
        });
        if (controlState(settings, QStringLiteral(
                "application.settings-dialog.audio.local.sample-rate"))
                .value(QStringLiteral("index")).toInt(-1) != originalLocalSampleRate ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.audio.local.buffer-size"))
                .value(QStringLiteral("index")).toInt(-1) != originalLocalBufferSize ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.audio.local.input-channels"))
                .value(QStringLiteral("text")).toString() != originalLocalInput ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.audio.local.output-channels"))
                .value(QStringLiteral("text")).toString() != originalLocalOutput) {
            fail(QStringLiteral(
                "Local Engine Cancel leaked its draft into persisted audio defaults"));
        }

        struct SettingsEdit {
            QString control;
            QString operation;
            QString stateKey;
            QJsonValue original;
            QJsonValue changed;
        };
        std::vector<SettingsEdit> additionalSettingsEdits;
        const auto addBooleanEdit = [&](const QString& control) {
            const bool original = controlState(settings, control)
                .value(QStringLiteral("checked")).toBool();
            additionalSettingsEdits.push_back({
                control,
                QStringLiteral("set-checked"),
                QStringLiteral("checked"),
                original,
                !original,
            });
        };
        const auto addTextEdit = [&](const QString& control, const QString& changed) {
            additionalSettingsEdits.push_back({
                control,
                QStringLiteral("set-text"),
                QStringLiteral("text"),
                controlState(settings, control).value(QStringLiteral("text")),
                changed,
            });
        };
        addTextEdit(
            QStringLiteral("application.settings-dialog.create-connection.bind-host"),
            QStringLiteral("127.0.0.2"));
        addBooleanEdit(QStringLiteral(
            "application.settings-dialog.create.tuning.drift-correction"));
        addBooleanEdit(QStringLiteral(
            "application.settings-dialog.create.runtime.diagnostics"));
        const QString createQuality = QStringLiteral(
            "application.settings-dialog.create.audio-quality");
        const int originalQuality = controlState(settings, createQuality)
            .value(QStringLiteral("index")).toInt();
        const int qualityCount = controlState(settings, createQuality)
            .value(QStringLiteral("count")).toInt();
        if (qualityCount < 2) {
            fail(QStringLiteral("Settings audio-quality editor lacks both formats"));
        } else {
            additionalSettingsEdits.push_back({
                createQuality,
                QStringLiteral("set-index"),
                QStringLiteral("index"),
                originalQuality,
                (originalQuality + 1) % qualityCount,
            });
        }
        addTextEdit(
            QStringLiteral("application.settings-dialog.join.bind-host"),
            QStringLiteral("127.0.0.3"));
        addBooleanEdit(QStringLiteral(
            "application.settings-dialog.join.tuning.drift-correction"));
        addBooleanEdit(QStringLiteral(
            "application.settings-dialog.join.runtime.diagnostics"));
        const QString logsFolder = QStringLiteral(
            "application.settings-dialog.logs.folder");
        const QString originalLogsFolder = controlState(settings, logsFolder)
            .value(QStringLiteral("text")).toString();
        addTextEdit(logsFolder, originalLogsFolder + QStringLiteral("-modal-test"));
        addBooleanEdit(QStringLiteral("application.settings-dialog.ideas.exact-bpm"));
        addBooleanEdit(QStringLiteral("application.settings-dialog.levels.monitor-enabled"));
        addBooleanEdit(QStringLiteral(
            "application.settings-dialog.views.performance-chord-preview"));
        addBooleanEdit(QStringLiteral("application.settings-dialog.sync.metronome-state"));

        const auto applyAdditionalSettings = [&](const QString& phase, bool changed) {
            for (std::size_t index = 0; index < additionalSettingsEdits.size(); ++index) {
                const SettingsEdit& edit = additionalSettingsEdits[index];
                (void)invokeAndReceive(
                    peer,
                    peerPrefix + phase + QString::number(index),
                    edit.control,
                    edit.operation,
                    changed ? edit.changed : edit.original);
            }
        };
        const auto additionalSettingsMatch = [&](const Snapshot& snapshot, bool changed) {
            for (const SettingsEdit& edit : additionalSettingsEdits) {
                const QJsonValue actual = controlState(snapshot, edit.control)
                    .value(edit.stateKey);
                if (actual != (changed ? edit.changed : edit.original)) {
                    fail(QStringLiteral("Settings state mismatch for %1")
                        .arg(edit.control));
                    return false;
                }
            }
            return true;
        };
        const int originalStartupBpm = controlState(settings,
            QStringLiteral("application.settings-dialog.startup.bpm"))
            .value(QStringLiteral("value")).toInt();
        const double originalCompensationDeadband = controlState(settings,
            QStringLiteral("application.settings-dialog.metronome.compensation-deadband"))
            .value(QStringLiteral("value")).toDouble();
        const bool originalAutomaticWavs = controlState(settings,
            QStringLiteral("application.settings-dialog.sync.automatic-wavs"))
            .value(QStringLiteral("checked")).toBool();
        const bool originalInputCountIn = controlState(settings,
            QStringLiteral("application.settings-dialog.recording.input-count-in"))
            .value(QStringLiteral("checked")).toBool();
        const int changedStartupBpm = originalStartupBpm == 137 ? 138 : 137;
        const double changedCompensationDeadband =
            originalCompensationDeadband == 17.5 ? 18.5 : 17.5;
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("settings-bpm"),
            QStringLiteral("application.settings-dialog.startup.bpm"),
            QStringLiteral("set-value"), changedStartupBpm);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("settings-compensation"),
            QStringLiteral(
                "application.settings-dialog.metronome.compensation-deadband"),
            QStringLiteral("set-value"), changedCompensationDeadband);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("settings-wavs"),
            QStringLiteral("application.settings-dialog.sync.automatic-wavs"),
            QStringLiteral("set-checked"), !originalAutomaticWavs);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("settings-count-in"),
            QStringLiteral("application.settings-dialog.recording.input-count-in"),
            QStringLiteral("set-checked"), !originalInputCountIn);
        applyAdditionalSettings(QStringLiteral("settings-extra-"), true);
        settings = snapshotAll(peer, peerPrefix + QStringLiteral("changed-settings"));
        if (controlState(settings, QStringLiteral("application.settings-dialog.startup.bpm"))
                .value(QStringLiteral("value")).toInt() != changedStartupBpm ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.metronome.compensation-deadband"))
                .value(QStringLiteral("value")).toDouble() !=
                    changedCompensationDeadband ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.sync.automatic-wavs"))
                .value(QStringLiteral("checked")).toBool() == originalAutomaticWavs ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.recording.input-count-in"))
                .value(QStringLiteral("checked")).toBool() == originalInputCountIn) {
            fail(QStringLiteral("Settings representative edits were not reflected"));
        }
        (void)additionalSettingsMatch(settings, true);

        const auto checked = [&](const Snapshot& snapshot, const QString& control) {
            return controlState(snapshot, control)
                .value(QStringLiteral("checked")).toBool();
        };
        const auto enabled = [&](const Snapshot& snapshot, const QString& control) {
            return controlState(snapshot, control)
                .value(QStringLiteral("enabled")).toBool();
        };
        const auto visible = [&](const Snapshot& snapshot, const QString& control) {
            return controlState(snapshot, control)
                .value(QStringLiteral("visible")).toBool();
        };

        const QString splitAudio = QStringLiteral(
            "application.settings-dialog.audio.local.split-network-by-role");
        const bool originalSplitAudio = checked(settings, splitAudio);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("settings-split-audio"),
            splitAudio,
            QStringLiteral("set-checked"),
            !originalSplitAudio);
        Snapshot dependencies = snapshotAll(
            peer, peerPrefix + QStringLiteral("settings-split-state"));
        if (visible(dependencies, QStringLiteral(
                "application.settings-dialog.audio.network.input-channels")) ==
                !originalSplitAudio ||
            visible(dependencies, QStringLiteral(
                "application.settings-dialog.audio.create.input-channels")) ==
                originalSplitAudio) {
            fail(QStringLiteral("Settings split-audio visibility did not switch ownership"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("settings-restore-split-audio"),
            splitAudio,
            QStringLiteral("set-checked"),
            originalSplitAudio);

        const QString navigation = QStringLiteral("application.settings-dialog.navigation");
        const int originalPage = controlState(settings, navigation).value(QStringLiteral("current_row")).toInt();
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("settings-create-connection-page"),
            navigation, QStringLiteral("set-current-row"), 1);
        const QString strategyControl = QStringLiteral("application.settings-dialog.create-connection.connection-strategy");
        const int originalStrategy = controlState(settings, strategyControl).value(QStringLiteral("index")).toInt();
        for (int strategy : {1, 2}) {
            (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("settings-strategy-%1").arg(strategy),
                strategyControl, QStringLiteral("set-index"), strategy);
            dependencies = snapshotAll(peer, peerPrefix + QStringLiteral("settings-discovery-%1").arg(strategy));
            if (visible(dependencies, QStringLiteral("application.settings-dialog.create-connection.public-host")) != (strategy == 2) ||
                visible(dependencies, QStringLiteral("application.settings-dialog.create-connection.stun-server")) != (strategy == 1))
                fail(QStringLiteral("Settings connection strategy did not switch public/STUN fields"));
        }
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("settings-restore-strategy"),
            strategyControl, QStringLiteral("set-index"), originalStrategy);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("settings-restore-page"),
            navigation, QStringLiteral("set-current-row"), originalPage);

        const QString inputUntilStopped = QStringLiteral(
            "application.settings-dialog.recording.input-until-stopped");
        const bool originalInputUntilStopped = checked(settings, inputUntilStopped);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("settings-input-duration-mode"),
            inputUntilStopped,
            QStringLiteral("set-checked"),
            !originalInputUntilStopped);
        dependencies = snapshotAll(
            peer, peerPrefix + QStringLiteral("settings-input-duration-state"));
        if (enabled(dependencies, QStringLiteral(
                "application.settings-dialog.recording.input-duration")) ==
                !originalInputUntilStopped) {
            fail(QStringLiteral("Settings input-duration dependency did not switch"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("settings-restore-input-duration-mode"),
            inputUntilStopped,
            QStringLiteral("set-checked"),
            originalInputUntilStopped);

        const QString generateOnStartup = QStringLiteral(
            "application.settings-dialog.startup.generate-idea");
        const bool originalGenerateOnStartup = checked(settings, generateOnStartup);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("settings-generate-on-startup"),
            generateOnStartup,
            QStringLiteral("set-checked"),
            !originalGenerateOnStartup);
        dependencies = snapshotAll(
            peer, peerPrefix + QStringLiteral("settings-startup-wav-state"));
        if (enabled(dependencies, QStringLiteral(
                "application.settings-dialog.ideas.render-on-startup")) !=
                !originalGenerateOnStartup) {
            fail(QStringLiteral("Settings startup-WAV dependency did not switch"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("settings-restore-generate-on-startup"),
            generateOnStartup,
            QStringLiteral("set-checked"),
            originalGenerateOnStartup);

        const QString ideaExactBpm = QStringLiteral(
            "application.settings-dialog.ideas.exact-bpm");
        const bool changedIdeaExactBpm = checked(settings, ideaExactBpm);
        dependencies = snapshotAll(
            peer, peerPrefix + QStringLiteral("settings-exact-bpm-state"));
        if (enabled(dependencies, QStringLiteral(
                "application.settings-dialog.ideas.bpm")) != changedIdeaExactBpm) {
            fail(QStringLiteral("Settings exact-BPM dependency did not follow its editor"));
        }

        const auto proveProfileActivation = [&](const QString& prefix,
                                                 const QStringList& dependentControls) {
            const QString profile = QStringLiteral("application.settings-dialog.") +
                prefix + QStringLiteral(".profile");
            const QJsonObject profileState = controlState(settings, profile);
            const int originalIndex = profileState.value(QStringLiteral("index")).toInt();
            const int count = profileState.value(QStringLiteral("count")).toInt();
            if (count < 2) {
                fail(QStringLiteral("Settings %1 lacks a second profile").arg(prefix));
                return;
            }
            QJsonArray before;
            for (const QString& control : dependentControls) {
                before.append(controlState(settings, control));
            }
            (void)invokeAndReceive(
                peer,
                peerPrefix + QStringLiteral("settings-activate-") + prefix,
                profile,
                QStringLiteral("activate-index"),
                (originalIndex + 1) % count);
            const Snapshot activated = snapshotAll(
                peer, peerPrefix + QStringLiteral("settings-profile-state-") + prefix);
            bool dependentChanged = false;
            for (qsizetype index = 0; index < dependentControls.size(); ++index) {
                if (before[index].toObject() !=
                    controlState(activated, dependentControls[index])) {
                    dependentChanged = true;
                }
            }
            if (controlState(activated, profile)
                    .value(QStringLiteral("index")).toInt() == originalIndex ||
                !dependentChanged) {
                fail(QStringLiteral("Settings %1 activation did not apply its profile")
                    .arg(prefix));
            }
        };
        proveProfileActivation(QStringLiteral("create.tuning"), {
            QStringLiteral("application.settings-dialog.create.tuning.playback-prefill"),
            QStringLiteral("application.settings-dialog.create.tuning.frame-size"),
            QStringLiteral("application.settings-dialog.create.tuning.jitter-target"),
        });
        proveProfileActivation(QStringLiteral("join.tuning"), {
            QStringLiteral("application.settings-dialog.join.tuning.playback-prefill"),
            QStringLiteral("application.settings-dialog.join.tuning.buffer-size"),
            QStringLiteral("application.settings-dialog.join.tuning.jitter-target"),
        });
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-settings"),
            QStringLiteral("application.settings-dialog.cancel"));

        openModal(peer, peerPrefix + QStringLiteral("reopen-settings"),
            QStringLiteral("application.settings"));
        settings = snapshotAll(peer, peerPrefix + QStringLiteral("reopened-settings"));
        if (controlState(settings, QStringLiteral("application.settings-dialog.startup.bpm"))
                .value(QStringLiteral("value")).toInt() != originalStartupBpm ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.metronome.compensation-deadband"))
                .value(QStringLiteral("value")).toDouble() !=
                    originalCompensationDeadband ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.sync.automatic-wavs"))
                .value(QStringLiteral("checked")).toBool() != originalAutomaticWavs ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.recording.input-count-in"))
                .value(QStringLiteral("checked")).toBool() != originalInputCountIn) {
            fail(QStringLiteral("Settings cancel leaked unsaved preferences"));
        }
        (void)additionalSettingsMatch(settings, false);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("save-settings-bpm"),
            QStringLiteral("application.settings-dialog.startup.bpm"),
            QStringLiteral("set-value"), changedStartupBpm);
        (void)invokeAndReceive(peer,
            peerPrefix + QStringLiteral("save-settings-compensation"),
            QStringLiteral(
                "application.settings-dialog.metronome.compensation-deadband"),
            QStringLiteral("set-value"), changedCompensationDeadband);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("save-settings-wavs"),
            QStringLiteral("application.settings-dialog.sync.automatic-wavs"),
            QStringLiteral("set-checked"), !originalAutomaticWavs);
        (void)invokeAndReceive(peer,
            peerPrefix + QStringLiteral("save-settings-count-in"),
            QStringLiteral("application.settings-dialog.recording.input-count-in"),
            QStringLiteral("set-checked"), !originalInputCountIn);
        applyAdditionalSettings(QStringLiteral("save-settings-extra-"), true);
        closeModal(peer, peerPrefix + QStringLiteral("save-settings"),
            QStringLiteral("application.settings-dialog.save"));

        openModal(peer, peerPrefix + QStringLiteral("reopen-saved-settings"),
            QStringLiteral("application.settings"));
        settings = snapshotAll(peer, peerPrefix + QStringLiteral("saved-settings"));
        if (controlState(settings, QStringLiteral("application.settings-dialog.startup.bpm"))
                .value(QStringLiteral("value")).toInt() != changedStartupBpm ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.metronome.compensation-deadband"))
                .value(QStringLiteral("value")).toDouble() !=
                    changedCompensationDeadband ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.sync.automatic-wavs"))
                .value(QStringLiteral("checked")).toBool() == originalAutomaticWavs ||
            controlState(settings, QStringLiteral(
                "application.settings-dialog.recording.input-count-in"))
                .value(QStringLiteral("checked")).toBool() == originalInputCountIn) {
            fail(QStringLiteral("Settings Save did not persist representative preferences"));
        }
        (void)additionalSettingsMatch(settings, true);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("restore-settings-bpm"),
            QStringLiteral("application.settings-dialog.startup.bpm"),
            QStringLiteral("set-value"), originalStartupBpm);
        (void)invokeAndReceive(peer,
            peerPrefix + QStringLiteral("restore-settings-compensation"),
            QStringLiteral(
                "application.settings-dialog.metronome.compensation-deadband"),
            QStringLiteral("set-value"), originalCompensationDeadband);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("restore-settings-wavs"),
            QStringLiteral("application.settings-dialog.sync.automatic-wavs"),
            QStringLiteral("set-checked"), originalAutomaticWavs);
        (void)invokeAndReceive(peer,
            peerPrefix + QStringLiteral("restore-settings-count-in"),
            QStringLiteral("application.settings-dialog.recording.input-count-in"),
            QStringLiteral("set-checked"), originalInputCountIn);
        applyAdditionalSettings(QStringLiteral("restore-settings-extra-"), false);
        closeModal(peer, peerPrefix + QStringLiteral("restore-settings"),
            QStringLiteral("application.settings-dialog.save"));

        Snapshot main = snapshotAll(
            peer, peerPrefix + QStringLiteral("before-compensation"));
        const int originalModeIndex = controlState(
            main, QStringLiteral("metronome.mode"))
            .value(QStringLiteral("index")).toInt(-1);
        if (originalModeIndex < 0) {
            fail(QStringLiteral("Metronome mode is not addressable"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("listener-mode"),
            QStringLiteral("metronome.mode"),
            QStringLiteral("set-index"),
            2);
        main = snapshotAll(peer, peerPrefix + QStringLiteral("listener-main"));
        if (!main.controls.contains(QStringLiteral("metronome.compensation")) ||
            controlState(main, QStringLiteral("metronome.mode"))
                .value(QStringLiteral("index")).toInt(-1) != 2) {
            fail(QStringLiteral("Listener compensation opener did not become available"));
        }

        openModal(
            peer,
            peerPrefix + QStringLiteral("open-compensation"),
            QStringLiteral("metronome.compensation"));
        Snapshot compensation = snapshotAll(
            peer, peerPrefix + QStringLiteral("compensation"));
        requireControls(compensation, QStringLiteral("Listener Compensation"), {
            "metronome.compensation-dialog.maximum",
            "metronome.compensation-dialog.smoothing",
            "metronome.compensation-dialog.deadband",
            "metronome.compensation-dialog.slew",
            "metronome.compensation-dialog.apply",
            "metronome.compensation-dialog.cancel",
        });
        const double originalMaximum = controlState(
            compensation, QStringLiteral("metronome.compensation-dialog.maximum"))
            .value(QStringLiteral("value")).toDouble();
        const double originalSmoothing = controlState(
            compensation, QStringLiteral("metronome.compensation-dialog.smoothing"))
            .value(QStringLiteral("value")).toDouble();
        const double originalDeadband = controlState(
            compensation, QStringLiteral("metronome.compensation-dialog.deadband"))
            .value(QStringLiteral("value")).toDouble();
        const double originalSlew = controlState(
            compensation, QStringLiteral("metronome.compensation-dialog.slew"))
            .value(QStringLiteral("value")).toDouble();
        const double changedMaximum = originalMaximum == 321.1 ? 322.1 : 321.1;
        const double changedSmoothing = originalSmoothing == 1234.5 ? 1235.5 : 1234.5;
        const double changedDeadband = originalDeadband == 12.3 ? 13.3 : 12.3;
        const double changedSlew = originalSlew == 77.7 ? 78.7 : 77.7;
        const auto setCompensation = [&](const QString& prefix,
                                         double maximum,
                                         double smoothing,
                                         double deadband,
                                         double slew) {
            (void)invokeAndReceive(peer, prefix + QStringLiteral("-maximum"),
                QStringLiteral("metronome.compensation-dialog.maximum"),
                QStringLiteral("set-value"), maximum);
            (void)invokeAndReceive(peer, prefix + QStringLiteral("-smoothing"),
                QStringLiteral("metronome.compensation-dialog.smoothing"),
                QStringLiteral("set-value"), smoothing);
            (void)invokeAndReceive(peer, prefix + QStringLiteral("-deadband"),
                QStringLiteral("metronome.compensation-dialog.deadband"),
                QStringLiteral("set-value"), deadband);
            (void)invokeAndReceive(peer, prefix + QStringLiteral("-slew"),
                QStringLiteral("metronome.compensation-dialog.slew"),
                QStringLiteral("set-value"), slew);
        };
        setCompensation(
            peerPrefix + QStringLiteral("cancel-compensation"),
            changedMaximum,
            changedSmoothing,
            changedDeadband,
            changedSlew);
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-compensation"),
            QStringLiteral("metronome.compensation-dialog.cancel"));

        openModal(peer, peerPrefix + QStringLiteral("reopen-compensation"),
            QStringLiteral("metronome.compensation"));
        compensation = snapshotAll(
            peer, peerPrefix + QStringLiteral("reopened-compensation"));
        if (controlState(compensation,
                QStringLiteral("metronome.compensation-dialog.maximum"))
                    .value(QStringLiteral("value")).toDouble() != originalMaximum ||
            controlState(compensation,
                QStringLiteral("metronome.compensation-dialog.smoothing"))
                    .value(QStringLiteral("value")).toDouble() != originalSmoothing ||
            controlState(compensation,
                QStringLiteral("metronome.compensation-dialog.deadband"))
                    .value(QStringLiteral("value")).toDouble() != originalDeadband ||
            controlState(compensation,
                QStringLiteral("metronome.compensation-dialog.slew"))
                    .value(QStringLiteral("value")).toDouble() != originalSlew) {
            fail(QStringLiteral("Listener Compensation Cancel leaked edits"));
        }
        setCompensation(
            peerPrefix + QStringLiteral("apply-compensation"),
            changedMaximum,
            changedSmoothing,
            changedDeadband,
            changedSlew);
        closeModal(
            peer,
            peerPrefix + QStringLiteral("apply-compensation"),
            QStringLiteral("metronome.compensation-dialog.apply"));

        main = snapshotAll(peer, peerPrefix + QStringLiteral("applied-compensation"));
        if (controlState(main, QStringLiteral("metronome.compensation.maximum"))
                .value(QStringLiteral("value")).toDouble() != changedMaximum ||
            controlState(main, QStringLiteral("metronome.compensation.smoothing"))
                .value(QStringLiteral("value")).toDouble() != changedSmoothing ||
            controlState(main, QStringLiteral("metronome.compensation.deadband"))
                .value(QStringLiteral("value")).toDouble() != changedDeadband ||
            controlState(main, QStringLiteral("metronome.compensation.slew"))
                .value(QStringLiteral("value")).toDouble() != changedSlew) {
            fail(QStringLiteral("Listener Compensation Apply did not update backing values"));
        }

        openModal(peer, peerPrefix + QStringLiteral("reopen-applied-compensation"),
            QStringLiteral("metronome.compensation"));
        compensation = snapshotAll(
            peer, peerPrefix + QStringLiteral("persisted-compensation"));
        if (controlState(compensation,
                QStringLiteral("metronome.compensation-dialog.maximum"))
                    .value(QStringLiteral("value")).toDouble() != changedMaximum ||
            controlState(compensation,
                QStringLiteral("metronome.compensation-dialog.smoothing"))
                    .value(QStringLiteral("value")).toDouble() != changedSmoothing ||
            controlState(compensation,
                QStringLiteral("metronome.compensation-dialog.deadband"))
                    .value(QStringLiteral("value")).toDouble() != changedDeadband ||
            controlState(compensation,
                QStringLiteral("metronome.compensation-dialog.slew"))
                    .value(QStringLiteral("value")).toDouble() != changedSlew) {
            fail(QStringLiteral("Listener Compensation Apply did not persist values"));
        }
        setCompensation(
            peerPrefix + QStringLiteral("restore-compensation"),
            originalMaximum,
            originalSmoothing,
            originalDeadband,
            originalSlew);
        closeModal(
            peer,
            peerPrefix + QStringLiteral("restore-compensation"),
            QStringLiteral("metronome.compensation-dialog.apply"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("restore-metronome-mode"),
            QStringLiteral("metronome.mode"),
            QStringLiteral("set-index"),
            originalModeIndex);

        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("open-sharing-page"),
            QStringLiteral("workspace.open.looper"), QStringLiteral("click"));
        const QString shareNow = QStringLiteral("looper.share-now");
        const QString exportAudio = QStringLiteral("looper.export");
        const QString listeningToggle = QStringLiteral("looper.listening-tools");
        const QString speedValue = QStringLiteral("looper.speed.value");
        const Snapshot initialSharing = snapshotAll(peer, peerPrefix + QStringLiteral("initial-sharing"));
        resizeWindow(peer, peerPrefix + QStringLiteral("small-track-window"), 1280, 720);
        const bool initialShareEnabled = enabled(initialSharing, shareNow);
        const auto checkSharing = [&](const QString& phase, bool listeningOpen) {
            const Snapshot sharing = snapshotAll(peer, peerPrefix + phase);
            if (sharing.controls.contains(QStringLiteral("looper.sharing-tools")) ||
                !visible(sharing, shareNow) || !visible(sharing, exportAudio) ||
                enabled(sharing, shareNow) != initialShareEnabled || !enabled(sharing, exportAudio) ||
                visible(sharing, speedValue) != listeningOpen) {
                fail(QStringLiteral("Toolbar sharing or independent listening tools mismatch: %1").arg(phase));
            }
            requireTrackToolsUnobscured(peer, peerPrefix + phase + QStringLiteral("-layout"), listeningOpen, true);
        };
        checkSharing(QStringLiteral("sharing-toolbar-default"), false);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("leave-sharing-page"),
            QStringLiteral("workspace.close"), QStringLiteral("click"));
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("return-sharing-page"),
            QStringLiteral("workspace.open.looper"), QStringLiteral("click"));
        checkSharing(QStringLiteral("sharing-toolbar-returned"), false);

        openModal(
            peer,
            peerPrefix + QStringLiteral("open-export-cancel"),
            QStringLiteral("looper.export"));
        const Snapshot exportDialog = snapshotAll(
            peer, peerPrefix + QStringLiteral("export-cancel"));
        requireControls(exportDialog, QStringLiteral("Export Track Audio"), {
            "looper.export-dialog.scope",
            "looper.export-dialog.accept",
            "looper.export-dialog.cancel",
        });
        if (controlState(exportDialog,
                QStringLiteral("looper.export-dialog.scope"))
                    .value(QStringLiteral("index")).toInt(-1) != 0 ||
            !controlState(exportDialog,
                QStringLiteral("looper.export-dialog.accept"))
                    .value(QStringLiteral("enabled")).toBool()) {
            fail(QStringLiteral(
                "Export dialog did not expose its default current-section action"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-export"),
            QStringLiteral("looper.export-dialog.cancel"));

        checkSharing(QStringLiteral("sharing-after-export-cancel"), false);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("expand-listening"),
            listeningToggle, QStringLiteral("click"));
        checkSharing(QStringLiteral("sharing-listening-open"), true);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("restore-listening"),
            listeningToggle, QStringLiteral("click"));
        checkSharing(QStringLiteral("sharing-listening-restored"), false);
        resizeWindow(peer, peerPrefix + QStringLiteral("restore-sharing-window"),
            initialSharing.window.value(QStringLiteral("width")).toInt(),
            initialSharing.window.value(QStringLiteral("height")).toInt());

        Snapshot beforeArrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("before-arrangement"));
        const QJsonObject originalArrangement = beforeArrangement.content
            .value(QStringLiteral("arrangement")).toObject();
        if (originalArrangement.value(QStringLiteral("steps")).toArray().size() != 0 ||
            originalArrangement.value(QStringLiteral("enabled")).toBool() ||
            originalArrangement.value(QStringLiteral("running")).toBool() ||
            originalArrangement.value(QStringLiteral("armed")).toBool()) {
            fail(QStringLiteral("Arrangement modal fixture did not start from an inactive empty model"));
        }
        const bool originalArrangementLoop = originalArrangement
            .value(QStringLiteral("loop")).toBool();

        openModal(
            peer,
            peerPrefix + QStringLiteral("open-arrangement-cancel"),
            QStringLiteral("looper.arrangement"));
        Snapshot arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("arrangement-cancel"));
        requireControls(arrangement, QStringLiteral("Arrangement"), {
            "looper.arrangement-dialog.rows",
            "looper.arrangement-dialog.row.0.section",
            "looper.arrangement-dialog.row.0.repeats",
            "looper.arrangement-dialog.add",
            "looper.arrangement-dialog.remove",
            "looper.arrangement-dialog.up",
            "looper.arrangement-dialog.down",
            "looper.arrangement-dialog.loop",
            "looper.arrangement-dialog.save",
            "looper.arrangement-dialog.toggle-active",
            "looper.arrangement-dialog.cancel",
        });
        setArrangementRow(
            peer, peerPrefix + QStringLiteral("cancel-row-0"), 0, 1, 2);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("cancel-add"),
            QStringLiteral("looper.arrangement-dialog.add"),
            QStringLiteral("click"));
        arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("arrangement-new-row-selected"));
        requireControls(arrangement, QStringLiteral("Arrangement row creation"), {
            "looper.arrangement-dialog.row.1.section",
            "looper.arrangement-dialog.row.1.repeats",
        });
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("remove-new-row-without-edit"),
            QStringLiteral("looper.arrangement-dialog.remove"),
            QStringLiteral("click"));
        arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("arrangement-new-row-removed"));
        if (arrangement.controls.contains(
                QStringLiteral("looper.arrangement-dialog.row.1.section"))) {
            fail(QStringLiteral("Arrangement Add did not select its new row for Remove"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("cancel-readd"),
            QStringLiteral("looper.arrangement-dialog.add"),
            QStringLiteral("click"));
        setArrangementRow(
            peer, peerPrefix + QStringLiteral("cancel-row-1"), 1, 2, 3);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("cancel-loop"),
            QStringLiteral("looper.arrangement-dialog.loop"),
            QStringLiteral("set-checked"),
            !originalArrangementLoop);
        arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("arrangement-two-rows"));

        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("arrangement-up"),
            QStringLiteral("looper.arrangement-dialog.up"),
            QStringLiteral("click"));
        arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("arrangement-after-up"));
        if (controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.0.section"))
                    .value(QStringLiteral("index")).toInt(-1) != 2 ||
            controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.0.repeats"))
                    .value(QStringLiteral("value")).toInt(-1) != 3 ||
            controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.1.section"))
                    .value(QStringLiteral("index")).toInt(-1) != 1 ||
            controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.1.repeats"))
                    .value(QStringLiteral("value")).toInt(-1) != 2) {
            fail(QStringLiteral("Arrangement Up did not preserve and reorder both row values"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("arrangement-down"),
            QStringLiteral("looper.arrangement-dialog.down"),
            QStringLiteral("click"));
        arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("arrangement-after-down"));
        if (controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.0.section"))
                    .value(QStringLiteral("index")).toInt(-1) != 1 ||
            controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.1.section"))
                    .value(QStringLiteral("index")).toInt(-1) != 2) {
            fail(QStringLiteral("Arrangement Down did not restore row order"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("arrangement-remove"),
            QStringLiteral("looper.arrangement-dialog.remove"),
            QStringLiteral("click"));
        arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("arrangement-after-remove"));
        if (arrangement.controls.contains(
                QStringLiteral("looper.arrangement-dialog.row.1.section"))) {
            fail(QStringLiteral("Arrangement Remove retained the selected second row"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("arrangement-readd"),
            QStringLiteral("looper.arrangement-dialog.add"),
            QStringLiteral("click"));
        setArrangementRow(
            peer, peerPrefix + QStringLiteral("cancel-readded-row-1"), 1, 2, 3);
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-arrangement"),
            QStringLiteral("looper.arrangement-dialog.cancel"));

        Snapshot afterArrangementCancel = snapshotAll(
            peer, peerPrefix + QStringLiteral("after-arrangement-cancel"));
        if (afterArrangementCancel.content.value(QStringLiteral("arrangement")).toObject() !=
            originalArrangement) {
            fail(QStringLiteral("Arrangement Cancel changed the maintained model or lifecycle"));
        }

        openModal(
            peer,
            peerPrefix + QStringLiteral("open-arrangement-save"),
            QStringLiteral("looper.arrangement"));
        setArrangementRow(
            peer, peerPrefix + QStringLiteral("save-row-0"), 0, 0, 2);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("save-add"),
            QStringLiteral("looper.arrangement-dialog.add"),
            QStringLiteral("click"));
        setArrangementRow(
            peer, peerPrefix + QStringLiteral("save-row-1"), 1, 2, 3);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("save-loop"),
            QStringLiteral("looper.arrangement-dialog.loop"),
            QStringLiteral("set-checked"),
            false);
        closeModal(
            peer,
            peerPrefix + QStringLiteral("save-arrangement"),
            QStringLiteral("looper.arrangement-dialog.save"));
        Snapshot savedArrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("saved-arrangement"));
        (void)arrangementMatches(
            savedArrangement, {{0, 2}, {2, 3}}, false, false, false, false,
            QStringLiteral("saved"));

        openModal(
            peer,
            peerPrefix + QStringLiteral("reopen-saved-arrangement"),
            QStringLiteral("looper.arrangement"));
        arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("persisted-arrangement"));
        if (controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.0.section"))
                    .value(QStringLiteral("index")).toInt(-1) != 0 ||
            controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.0.repeats"))
                    .value(QStringLiteral("value")).toInt(-1) != 2 ||
            controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.1.section"))
                    .value(QStringLiteral("index")).toInt(-1) != 2 ||
            controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.row.1.repeats"))
                    .value(QStringLiteral("value")).toInt(-1) != 3 ||
            controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.loop"))
                    .value(QStringLiteral("checked")).toBool()) {
            fail(QStringLiteral("Arrangement Save did not repopulate the full editor state"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("start-arrangement"),
            QStringLiteral("looper.arrangement-dialog.toggle-active"));
        Snapshot startedArrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("started-arrangement"));
        (void)arrangementMatches(
            startedArrangement, {{0, 2}, {2, 3}}, false, true, false, true,
            QStringLiteral("started"));

        openModal(
            peer,
            peerPrefix + QStringLiteral("open-active-arrangement"),
            QStringLiteral("looper.arrangement"));
        arrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("active-arrangement"));
        if (controlState(arrangement,
                QStringLiteral("looper.arrangement-dialog.toggle-active"))
                    .value(QStringLiteral("text")).toString() != QStringLiteral("Stop")) {
            fail(QStringLiteral("Active Arrangement dialog did not expose Stop"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("stop-arrangement"),
            QStringLiteral("looper.arrangement-dialog.toggle-active"));
        Snapshot stoppedArrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("stopped-arrangement"));
        (void)arrangementMatches(
            stoppedArrangement, {{0, 2}, {2, 3}}, false, false, false, false,
            QStringLiteral("stopped"));

        openModal(
            peer,
            peerPrefix + QStringLiteral("open-restore-arrangement"),
            QStringLiteral("looper.arrangement"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("select-restore-row-1"),
            QStringLiteral("looper.arrangement-dialog.row.1.repeats"),
            QStringLiteral("set-value"),
            4);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("remove-restore-row-1"),
            QStringLiteral("looper.arrangement-dialog.remove"),
            QStringLiteral("click"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("select-restore-row-0"),
            QStringLiteral("looper.arrangement-dialog.row.0.repeats"),
            QStringLiteral("set-value"),
            3);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("remove-restore-row-0"),
            QStringLiteral("looper.arrangement-dialog.remove"),
            QStringLiteral("click"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("restore-arrangement-loop"),
            QStringLiteral("looper.arrangement-dialog.loop"),
            QStringLiteral("set-checked"),
            originalArrangementLoop);
        closeModal(
            peer,
            peerPrefix + QStringLiteral("restore-arrangement"),
            QStringLiteral("looper.arrangement-dialog.save"));
        Snapshot restoredArrangement = snapshotAll(
            peer, peerPrefix + QStringLiteral("restored-arrangement"));
        if (restoredArrangement.content.value(QStringLiteral("arrangement")).toObject() !=
            originalArrangement) {
            fail(QStringLiteral("Arrangement workflow did not restore the original model"));
        }

        const Snapshot beforeRename = snapshotAll(
            peer, peerPrefix + QStringLiteral("before-lane-rename"));
        const QJsonArray originalLaneNames =
            beforeRename.content.value(QStringLiteral("lane_names")).toArray();
        const QString originalLaneName = originalLaneNames.isEmpty()
            ? QString{} : originalLaneNames.first().toString();
        const QString renamedLane = QStringLiteral("Renamed lane %1").arg(index + 1);
        openModal(
            peer,
            peerPrefix + QStringLiteral("open-lane-rename-cancel"),
            QStringLiteral("looper.lane.0.rename"));
        Snapshot renameLane = snapshotAll(
            peer, peerPrefix + QStringLiteral("lane-rename-cancel"));
        requireControls(renameLane, QStringLiteral("Rename lane"), {
            "looper.lane-rename-dialog.name",
            "looper.lane-rename-dialog.save",
            "looper.lane-rename-dialog.cancel",
        });
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-cancelled-lane-name"),
            QStringLiteral("looper.lane-rename-dialog.name"),
            QStringLiteral("set-text"),
            renamedLane + QStringLiteral(" cancelled"));
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-lane-rename"),
            QStringLiteral("looper.lane-rename-dialog.cancel"));
        const Snapshot cancelledRename = snapshotAll(
            peer, peerPrefix + QStringLiteral("cancelled-lane-rename"));
        const QJsonArray cancelledLaneNames =
            cancelledRename.content.value(QStringLiteral("lane_names")).toArray();
        if (cancelledLaneNames.isEmpty() ||
            cancelledLaneNames.first().toString() != originalLaneName) {
            fail(QStringLiteral("Rename lane Cancel changed the model"));
        }

        openModal(
            peer,
            peerPrefix + QStringLiteral("open-lane-rename-save"),
            QStringLiteral("looper.lane.0.rename"));
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("change-saved-lane-name"),
            QStringLiteral("looper.lane-rename-dialog.name"),
            QStringLiteral("set-text"),
            renamedLane);
        closeModal(
            peer,
            peerPrefix + QStringLiteral("save-lane-rename"),
            QStringLiteral("looper.lane-rename-dialog.save"));
        const Snapshot savedRename = snapshotAll(
            peer, peerPrefix + QStringLiteral("saved-lane-rename"));
        const QJsonArray savedLaneNames =
            savedRename.content.value(QStringLiteral("lane_names")).toArray();
        if (savedLaneNames.isEmpty() ||
            savedLaneNames.first().toString() != renamedLane) {
            fail(QStringLiteral("Rename lane Save did not update the model"));
        }

        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("add-recording-lane"),
            QStringLiteral("looper.lane.add-empty"),
            QStringLiteral("click"));
        openModal(
            peer,
            peerPrefix + QStringLiteral("open-arm-recording"),
            QStringLiteral("looper.lane.0.arm"));
        Snapshot recording = snapshotAll(
            peer, peerPrefix + QStringLiteral("arm-recording"));
        requireControls(recording, QStringLiteral("Recording inputs"),
                        {
                            "looper.recording-dialog.mode",
                            "looper.recording-dialog.input-source",
                            "looper.recording.output-path",
                            "looper.recording-dialog.include-backing",
                            "looper.recording-dialog.include-metronome",
                            "looper.recording-dialog.browse-output",
                            "looper.recording.loopback-source",
                            "looper.recording-dialog.refresh-loopback",
                            "looper.recording-dialog.advanced",
                            "looper.recording.latency-adjustment",
                            "looper.recording.silence-threshold",
                            "looper.recording.tail-silence",
                            "looper.recording.trim-leading",
                            "looper.recording.trim-trailing",
                            "looper.recording-dialog.arm",
                            "looper.recording-dialog.cancel",
                        });
        const int originalRecordingMode = controlState(
            recording, QStringLiteral("looper.recording-dialog.mode"))
            .value(QStringLiteral("index")).toInt(-1);
        const double originalSilence = controlState(
            recording, QStringLiteral("looper.recording.silence-threshold"))
            .value(QStringLiteral("value")).toDouble();
        const int originalTail = controlState(
            recording, QStringLiteral("looper.recording.tail-silence"))
            .value(QStringLiteral("value")).toInt();
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("recording-loopback-mode"),
            QStringLiteral("looper.recording-dialog.mode"),
            QStringLiteral("set-index"),
            2);
        recording = snapshotAll(
            peer, peerPrefix + QStringLiteral("recording-loopback"));
        if (!controlState(recording, QStringLiteral("looper.recording-dialog.arm"))
                .value(QStringLiteral("enabled")).toBool()) {
            fail(QStringLiteral("Loopback recording could not be armed without an engine"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("recording-open-advanced"),
            QStringLiteral("looper.recording-dialog.advanced"),
            QStringLiteral("click"));
        const double changedSilence = originalSilence == -37.5 ? -38.5 : -37.5;
        const int changedTail = originalTail == 2345 ? 2346 : 2345;
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("recording-change-silence"),
            QStringLiteral("looper.recording.silence-threshold"),
            QStringLiteral("set-value"),
            changedSilence);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("recording-change-tail"),
            QStringLiteral("looper.recording.tail-silence"),
            QStringLiteral("set-value"),
            changedTail);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("recording-input-mode"),
            QStringLiteral("looper.recording-dialog.mode"),
            QStringLiteral("set-index"),
            0);
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("recording-return-loopback"),
            QStringLiteral("looper.recording-dialog.mode"),
            QStringLiteral("set-index"),
            2);
        recording = snapshotAll(
            peer, peerPrefix + QStringLiteral("recording-loopback-draft"));
        if (controlState(recording, QStringLiteral("looper.recording.silence-threshold"))
                .value(QStringLiteral("value")).toDouble() != changedSilence ||
            controlState(recording, QStringLiteral("looper.recording.tail-silence"))
                .value(QStringLiteral("value")).toInt() != changedTail) {
            fail(QStringLiteral("Arm Lane Recording did not preserve its per-mode draft"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-arm-recording"),
            QStringLiteral("looper.recording-dialog.cancel"));

        openModal(
            peer,
            peerPrefix + QStringLiteral("reopen-arm-recording"),
            QStringLiteral("looper.lane.0.arm"));
        recording = snapshotAll(
            peer, peerPrefix + QStringLiteral("reopened-arm-recording"));
        if (controlState(recording, QStringLiteral("looper.recording-dialog.mode"))
                .value(QStringLiteral("index")).toInt(-1) != originalRecordingMode) {
            fail(QStringLiteral("Arm Lane Recording Cancel changed the preferred mode"));
        }
        (void)invokeAndReceive(
            peer,
            peerPrefix + QStringLiteral("reopened-recording-loopback"),
            QStringLiteral("looper.recording-dialog.mode"),
            QStringLiteral("set-index"),
            2);
        recording = snapshotAll(
            peer, peerPrefix + QStringLiteral("reopened-recording-loopback-state"));
        if (
            controlState(recording, QStringLiteral("looper.recording.silence-threshold"))
                .value(QStringLiteral("value")).toDouble() != originalSilence ||
            controlState(recording, QStringLiteral("looper.recording.tail-silence"))
                .value(QStringLiteral("value")).toInt() != originalTail) {
            fail(QStringLiteral("Arm Lane Recording Cancel leaked its transient draft"));
        }
        closeModal(
            peer,
            peerPrefix + QStringLiteral("cancel-reopened-arm-recording"),
            QStringLiteral("looper.recording-dialog.cancel"));

        // Exercise the actual modal-to-armed transition, then compete for space
        // with both expanded tool panels at the minimum supported window size.
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-metronome"),
            QStringLiteral("workspace.open.metronome"), QStringLiteral("click"));
        const QString meterControl = QStringLiteral("metronome.beats-per-bar");
        const int originalMeter = controlState(snapshotControl(peer,
            peerPrefix + QStringLiteral("record-length-original-meter"), meterControl), meterControl)
            .value(QStringLiteral("index")).toInt();
        const std::array<int, 4> recordingMeters{4, 3, 5, 1};
        const int recordingMeter = recordingMeters.at(index);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-meter"),
            meterControl, QStringLiteral("set-index"), recordingMeter - 1);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-chords"),
            QStringLiteral("workspace.open.chords"), QStringLiteral("click"));
        const Snapshot beforeRecordingExpansion = snapshotAll(peer,
            peerPrefix + QStringLiteral("record-length-before-expand"));
        const int originalSectionBeats = beforeRecordingExpansion.content
            .value(QStringLiteral("first_section")).toObject().value(QStringLiteral("beats")).toInt();
        for (std::size_t bar = 0; bar <= index; ++bar) {
            (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-expand-%1").arg(bar),
                QStringLiteral("grid.chord.section.expand"), QStringLiteral("click"));
        }
        const int expectedRecordingBars = (originalSectionBeats + recordingMeter - 1) /
            recordingMeter + static_cast<int>(index) + 1;
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-track"),
            QStringLiteral("workspace.open.looper"), QStringLiteral("click"));
        resizeWindow(peer, peerPrefix + QStringLiteral("small-armed-window"), 1280, 720);
        openModal(peer, peerPrefix + QStringLiteral("open-layout-arm"),
            QStringLiteral("looper.lane.0.arm"));
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("layout-loopback-mode"),
            QStringLiteral("looper.recording-dialog.mode"), QStringLiteral("set-index"), 2);
        closeModal(peer, peerPrefix + QStringLiteral("accept-layout-arm"),
            QStringLiteral("looper.recording-dialog.arm"));
        const Snapshot armed = snapshotAll(peer, peerPrefix + QStringLiteral("armed-layout"));
        const QString manualStop = QStringLiteral("looper.recording.manual-stop");
        const QString duration = QStringLiteral("looper.recording.duration");
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-bounded"),
            manualStop, QStringLiteral("set-checked"), false);
        const Snapshot bounded = snapshotControl(peer, peerPrefix + QStringLiteral("record-length-default"), duration);
        if (!enabled(bounded, duration) ||
            controlState(bounded, duration).value(QStringLiteral("value")).toInt() != expectedRecordingBars) {
            fail(QStringLiteral("Bounded recording did not default to the armed section's bar count"));
        }
        const int customRecordingBars = expectedRecordingBars == 3 ? 2 : 3;
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-custom"),
            duration, QStringLiteral("set-value"), customRecordingBars);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-manual"),
            manualStop, QStringLiteral("set-checked"), true);
        const Snapshot manual = snapshotControl(peer, peerPrefix + QStringLiteral("record-length-disabled"), duration);
        if (enabled(manual, duration)) fail(QStringLiteral("Manual-stop recording left the bar limit enabled"));
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-bounded-again"),
            manualStop, QStringLiteral("set-checked"), false);
        const Snapshot custom = snapshotControl(peer, peerPrefix + QStringLiteral("record-length-preserved"), duration);
        if (!enabled(custom, duration) ||
            controlState(custom, duration).value(QStringLiteral("value")).toInt() != customRecordingBars) {
            fail(QStringLiteral("Toggling manual stop overwrote the custom recording length"));
        }
        for (const char* id : {"looper.recording.start-stop", "looper.recording.manual-stop",
                 "looper.recording.count-in"}) {
            requireUnobscured(controlState(armed, QString::fromLatin1(id)), peerPrefix + id);
        }
        for (const char* name : {"RecordingContextTitle", "RecordingContextDetail",
                 "RecordingPeerStates"}) {
            const QString id = peerPrefix + QStringLiteral("inspect-") + name;
            QJsonObject inspected;
            if (send(peer, {
                    {QStringLiteral("type"), QStringLiteral("widget.inspect")},
                    {QStringLiteral("id"), id},
                    {QStringLiteral("object_name"), QString::fromLatin1(name)},
                }) && receiveApplied(peer, id, &inspected)) {
                const QJsonObject state = inspected.value(QStringLiteral("state")).toObject();
                requireUnobscured(state, id);
                if (state.value(QStringLiteral("text")).toString().isEmpty()) {
                    fail(id + QStringLiteral(" had no recording information"));
                }
            }
        }
        for (const char* id : {"looper.listening-tools"}) {
            (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("armed-expand-") + id,
                QString::fromLatin1(id), QStringLiteral("click"));
        }
        requireTrackToolsUnobscured(peer, peerPrefix + QStringLiteral("armed-tools-layout"),
            true, true);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("layout-disarm"),
            QStringLiteral("looper.lane.0.arm"), QStringLiteral("click"));
        const Snapshot disarmed = snapshotAll(peer, peerPrefix + QStringLiteral("disarmed-layout"));
        if (visible(disarmed, QStringLiteral("looper.recording.start-stop")) ||
            !visible(disarmed, QStringLiteral("looper.recording.manual-stop")) ||
            enabled(disarmed, QStringLiteral("looper.edit.record"))) {
            fail(QStringLiteral("Disarming must retain visible recording options and disable Record"));
        }
        for (const char* id : {"looper.listening-tools"}) {
            (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("armed-collapse-") + id,
                QString::fromLatin1(id), QStringLiteral("click"));
        }
        openModal(peer, peerPrefix + QStringLiteral("record-length-rearm"),
            QStringLiteral("looper.lane.0.arm"));
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-rearm-loopback"),
            QStringLiteral("looper.recording-dialog.mode"), QStringLiteral("set-index"), 2);
        closeModal(peer, peerPrefix + QStringLiteral("record-length-rearm-accept"),
            QStringLiteral("looper.recording-dialog.arm"));
        const Snapshot rearmed = snapshotControl(peer, peerPrefix + QStringLiteral("record-length-reset"), duration);
        if (controlState(rearmed, duration).value(QStringLiteral("value")).toInt() != expectedRecordingBars) {
            fail(QStringLiteral("Rearming did not restore the section-length recording default"));
        }
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-disarm"),
            QStringLiteral("looper.lane.0.arm"), QStringLiteral("click"));
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-restore-metronome"),
            QStringLiteral("workspace.open.metronome"), QStringLiteral("click"));
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-restore-meter"),
            meterControl, QStringLiteral("set-index"), originalMeter);
        (void)invokeAndReceive(peer, peerPrefix + QStringLiteral("record-length-return-track"),
            QStringLiteral("workspace.open.looper"), QStringLiteral("click"));
        resizeWindow(peer, peerPrefix + QStringLiteral("restore-armed-window"),
            initialSharing.window.value(QStringLiteral("width")).toInt(),
            initialSharing.window.value(QStringLiteral("height")).toInt());
        openModal(
            peer,
            peerPrefix + QStringLiteral("open-remove-recording-lane"),
            QStringLiteral("looper.lane.0.remove"));
        Snapshot removeLane = snapshotAll(
            peer, peerPrefix + QStringLiteral("remove-recording-lane"));
        requireControls(removeLane, QStringLiteral("Remove lane"), {
            "looper.lane-remove-dialog.accept",
            "looper.lane-remove-dialog.cancel",
        });
        closeModal(
            peer,
            peerPrefix + QStringLiteral("remove-recording-lane-only"),
            QStringLiteral("looper.lane-remove-dialog.accept"));
    }
    }

    if (!startupOnly &&
        !exerciseLocalFakeAudioWorkflow(coordinator.peer(0))) {
        return 1;
    }

    QString priorJoinedInvite;
    if (startupOnly) {
    for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
        const QString id = QStringLiteral("prepare-dialog-runtime-%1").arg(index + 1);
        if (!send(coordinator.peer(index), {
                {QStringLiteral("type"),
                    QStringLiteral("jam.dialog-runtime.prepare")},
                {QStringLiteral("id"), id},
                {QStringLiteral("test_input"), QStringLiteral("tone-440")},
            }) || !receiveApplied(coordinator.peer(index), id)) {
            return 1;
        }
    }
    portReservations.release();

    auto& creator = coordinator.peer(0);
    openModal(creator, QStringLiteral("real-create-open"),
        QStringLiteral("session.start"));
    for (const auto& invalid : {QString{}, QStringLiteral("Bob2"), QStringLiteral("<Alice>"), QStringLiteral("Alexander")}) {
        (void)invokeAndReceive(creator, QStringLiteral("invalid-create-name"),
            QStringLiteral("session.dialog.name"), QStringLiteral("set-text"), invalid);
        const auto state=snapshotControl(creator,QStringLiteral("name-validation"),QStringLiteral("session.start-dialog.accept"));
        if (controlState(state,QStringLiteral("session.start-dialog.accept")).value(QStringLiteral("enabled")).toBool())
            fail(QStringLiteral("create accepted an invalid mandatory name"));
    }
    (void)invokeAndReceive(creator, QStringLiteral("real-create-name"),
        QStringLiteral("session.dialog.name"), QStringLiteral("set-text"), QStringLiteral("Alice"));
    (void)invokeAndReceive(creator, QStringLiteral("real-create-no-stun"),
        QStringLiteral("session.dialog.connection-strategy"), QStringLiteral("set-index"), 2);
    (void)invokeAndReceive(creator, QStringLiteral("real-create-bind"),
        QStringLiteral("session.dialog.bind-host"), QStringLiteral("set-text"),
        QStringLiteral("127.0.0.1"));
    (void)invokeAndReceive(creator, QStringLiteral("real-create-public"),
        QStringLiteral("session.dialog.public-host"), QStringLiteral("set-text"),
        QStringLiteral("127.0.0.1"));
    (void)invokeAndReceive(creator, QStringLiteral("real-create-port"),
        QStringLiteral("session.dialog.port"), QStringLiteral("set-value"),
        static_cast<int>(ports[0]));
    (void)invokeAndReceive(creator, QStringLiteral("real-create-inputs"),
        QStringLiteral("session.dialog.input-channels"),
        QStringLiteral("set-text"), QStringLiteral("1,2"));
    (void)invokeAndReceive(creator, QStringLiteral("real-create-peer-limit"),
        QStringLiteral("session.dialog.maximum-peers"),
        QStringLiteral("set-value"), 4);
    (void)invokeAndReceive(creator, QStringLiteral("real-create-diagnostics"),
        QStringLiteral("session.dialog.diagnostics"),
        QStringLiteral("set-checked"), false);
    (void)invokeAndReceive(creator, "real-save-random-defaults", "session.start-dialog.save-defaults", "click");
    (void)invokeAndReceive(creator, "real-create-static", "session.dialog.key-mode", "set-index", 1);
    closeModal(creator, QStringLiteral("real-create-accept"),
        QStringLiteral("session.start-dialog.accept"));

    const auto creatorState = runtimeSnapshot(
        creator, QStringLiteral("real-create-state"));
    if (!creatorState) return 1;
    const QJsonObject creatorJam = creatorState->value(
        QStringLiteral("jam")).toObject();
    const QString invite = creatorJam.value(QStringLiteral("invite_url")).toString();
    priorJoinedInvite = invite;
    if (creatorJam.value(QStringLiteral("role")).toString() !=
            QStringLiteral("creator") || invite.isEmpty()) {
        fail(QStringLiteral("real Start Jam accept did not create an invite-bearing session"));
        return 1;
    }

    for (std::size_t peer = 1; peer < FourPeerCoordinator::kPeerCount; ++peer) {
        auto& joiner = coordinator.peer(peer);
        const QString prefix = QStringLiteral("real-join-%1").arg(peer + 1);
        openModal(joiner, prefix + QStringLiteral("-open"),
            QStringLiteral("session.join"));
        (void)invokeAndReceive(joiner, prefix + QStringLiteral("-name"),
            QStringLiteral("session.dialog.name"), QStringLiteral("set-text"),
            peer==2 ? QStringLiteral("\u00c9lodie") : QStringLiteral("Alex"));
        (void)invokeAndReceive(joiner, prefix + QStringLiteral("-bind"),
            QStringLiteral("session.dialog.bind-host"),
            QStringLiteral("set-text"), QStringLiteral("127.0.0.1"));
        (void)invokeAndReceive(joiner, prefix + QStringLiteral("-port"),
            QStringLiteral("session.dialog.port"), QStringLiteral("set-value"),
            static_cast<int>(ports[peer]));
        (void)invokeAndReceive(joiner, prefix + QStringLiteral("-inputs"),
            QStringLiteral("session.dialog.input-channels"),
            QStringLiteral("set-text"), QStringLiteral("1,2"));
        (void)invokeAndReceive(joiner, prefix + QStringLiteral("-invite"),
            QStringLiteral("session.dialog.invite-url"),
            QStringLiteral("set-text"), invite);
        (void)invokeAndReceive(joiner, prefix + QStringLiteral("-diagnostics"),
            QStringLiteral("session.dialog.diagnostics"),
            QStringLiteral("set-checked"), false);
        closeModal(joiner, prefix + QStringLiteral("-accept"),
            QStringLiteral("session.join-dialog.accept"));
    }

    std::array<QJsonObject, FourPeerCoordinator::kPeerCount> runtimeStates;
    if (!waitForAll(coordinator, QStringLiteral(
            "four-peer jam created and joined through real dialogs"),
            [](std::size_t peer, const QJsonObject& state) {
                const QJsonObject jam = state.value(
                    QStringLiteral("jam")).toObject();
                const QJsonObject performance = state.value(
                    QStringLiteral("performance")).toObject();
                return jam.value(QStringLiteral("role")).toString() ==
                        (peer == 0 ? QStringLiteral("creator") :
                            QStringLiteral("joiner")) &&
                    jam.value(QStringLiteral("remote_peer_count")).toInt() == 3 &&
                    jam.value(QStringLiteral("active_remote_peer_count")).toInt() == 3 &&
                    jam.value(QStringLiteral("network_attachment_ready")).toBool() &&
                    jam.value(QStringLiteral("network_running")).toBool() &&
                    jam.value(QStringLiteral("failure")).toString().isEmpty() &&
                    performance.value(QStringLiteral("engine_running")).toBool() &&
                    performance.value(QStringLiteral("network_running")).toBool() &&
                    performance.value(QStringLiteral("headless_audio")).toBool() &&
                    performance.value(QStringLiteral("test_input")).toString() ==
                        QStringLiteral("tone-440") &&
                    performance.value(QStringLiteral("callbacks")).toInteger() > 0;
            }, runtimeStates)) {
        return 1;
    }


    for (const auto& state : runtimeStates) {
        const auto bindings=state.value("jam").toObject().value("peers").toArray();
        QSet<QString> ids; QStringList names;
        for (const auto& entry : bindings) { const auto peer=entry.toObject(); ids.insert(peer.value("peer_id").toString()); names.append(peer.value("name").toString()); }
        if (bindings.size()!=4 || ids.size()!=4 || names.count("Alex")!=2 || !names.contains("Alice") || !names.contains(QStringLiteral("\u00c9lodie")))
            fail(QStringLiteral("four-peer names did not bind to four distinct stable IDs"));
        const auto incoming=state.value("jam").toObject().value("incoming_audio_breakdown").toString();
        if (incoming.contains("Peer ")) fail(QStringLiteral("GUI retained a numbered peer fallback"));
    }
    {
        const QString id = QStringLiteral("active-incoming-delay-presentation");
        QJsonObject applied;
        if (!send(creator, {
                {QStringLiteral("type"), QStringLiteral("application.boundary")},
                {QStringLiteral("id"), id},
                {QStringLiteral("action"), QStringLiteral("incoming-delay-presentation")},
            }) || !receiveApplied(creator, id, &applied)) {
            return 1;
        }
        const QJsonObject jam = applied.value(QStringLiteral("jam")).toObject();
        if (!jam.value(QStringLiteral("health_pill")).toString().contains(
                QStringLiteral("IN ~112 ms")) ||
            !jam.value(QStringLiteral("incoming_audio_breakdown")).toString().contains(
                QStringLiteral("Playback ring 69.7 ms (3072 fr)"))) {
            fail(QStringLiteral(
                "active jam health pill or Data drawer omitted the incoming-delay evidence"));
            return 1;
        }
    }

    if (!exerciseActiveCreatorWorkflows(coordinator, runtimeStates)) {
        return 1;
    }

    for (std::size_t peer = 0; peer < FourPeerCoordinator::kPeerCount; ++peer) {
        auto& process = coordinator.peer(peer);
        const QString prefix = QStringLiteral("input-routing-%1").arg(peer + 1);
        const QString source0Include = QStringLiteral(
            "performance.audio-input-dialog.source.0.include");
        const QString source0Level = QStringLiteral(
            "performance.audio-input-dialog.source.0.level");
        const QString source1Include = QStringLiteral(
            "performance.audio-input-dialog.source.1.include");
        const QString source1Level = QStringLiteral(
            "performance.audio-input-dialog.source.1.level");

        openModal(process, prefix + QStringLiteral("-audio-open"),
            QStringLiteral("performance.audio-inputs"));
        Snapshot audio = snapshotAll(
            process, prefix + QStringLiteral("-audio-initial"));
        requireControls(audio, QStringLiteral("Audio Inputs"), {
            "performance.audio-input-dialog.source.0.include",
            "performance.audio-input-dialog.source.0.level",
            "performance.audio-input-dialog.source.1.include",
            "performance.audio-input-dialog.source.1.level",
            "performance.audio-input-dialog.pair.left",
            "performance.audio-input-dialog.pair.right",
            "performance.audio-input-dialog.pair.create",
            "performance.audio-input-dialog.close",
        });
        const QJsonObject initialRouter = audio.performance
            .value(QStringLiteral("input_source_router")).toObject();
        const QJsonObject initialSlot0 = inputSourceSlot(audio, 0);
        const QJsonObject initialSlot1 = inputSourceSlot(audio, 1);
        if (!initialRouter.value(QStringLiteral("available")).toBool() ||
            initialRouter.value(QStringLiteral("physical_channels")).toInt() != 2 ||
            initialRouter.value(QStringLiteral("configured_sources")).toInt() != 2 ||
            initialRouter.value(QStringLiteral("rendered_blocks")).toInteger() <= 0 ||
            initialRouter.value(QStringLiteral("peak_ppm")).toInt() <= 0 ||
            initialRouter.value(QStringLiteral("invalid_configurations")).toInteger() != 0 ||
            !initialSlot0.value(QStringLiteral("configured")).toBool() ||
            !initialSlot1.value(QStringLiteral("configured")).toBool() ||
            initialSlot0.value(QStringLiteral("first_channel")).toInt(-1) != 0 ||
            initialSlot0.value(QStringLiteral("second_channel")).toInt(-2) != -1 ||
            initialSlot1.value(QStringLiteral("first_channel")).toInt(-1) != 1 ||
            initialSlot1.value(QStringLiteral("second_channel")).toInt(-2) != -1) {
            fail(QStringLiteral(
                "Audio Inputs did not expose a healthy two-source live router"));
            std::cerr << "  router="
                      << QJsonDocument(initialRouter).toJson(QJsonDocument::Compact)
                            .toStdString()
                      << '\n';
        }
        const bool originalIncluded = controlState(audio, source0Include)
            .value(QStringLiteral("checked")).toBool();
        const int originalLevel = controlState(audio, source0Level)
            .value(QStringLiteral("value")).toInt(-1);
        const int changedLevel = originalLevel == 73 ? 74 : 73;
        if (controlState(audio, QStringLiteral(
                "performance.audio-input-dialog.pair.left"))
                .value(QStringLiteral("count")).toInt() != 2 ||
            controlState(audio, QStringLiteral(
                "performance.audio-input-dialog.pair.right"))
                .value(QStringLiteral("count")).toInt() != 2 ||
            !controlState(audio, QStringLiteral(
                "performance.audio-input-dialog.pair.create"))
                .value(QStringLiteral("enabled")).toBool()) {
            fail(QStringLiteral("Audio Inputs did not expose two pairable fake inputs"));
        }
        (void)invokeAndReceive(
            process, prefix + QStringLiteral("-audio-include"),
            source0Include, QStringLiteral("set-checked"), !originalIncluded);
        (void)invokeAndReceive(
            process, prefix + QStringLiteral("-audio-level"),
            source0Level, QStringLiteral("set-value"), changedLevel);
        closeModal(process, prefix + QStringLiteral("-audio-close"),
            QStringLiteral("performance.audio-input-dialog.close"));

        openModal(process, prefix + QStringLiteral("-audio-reopen"),
            QStringLiteral("performance.audio-inputs"));
        audio = snapshotAll(process, prefix + QStringLiteral("-audio-persisted"));
        if (controlState(audio, source0Include)
                .value(QStringLiteral("checked")).toBool() == originalIncluded ||
            controlState(audio, source0Level)
                .value(QStringLiteral("value")).toInt(-1) != changedLevel ||
            inputSourceSlot(audio, 0).value(QStringLiteral("enabled")).toBool() ==
                originalIncluded ||
            inputSourceSlot(audio, 0).value(QStringLiteral("level_ppm")).toInt() !=
                changedLevel * 10000) {
            fail(QStringLiteral(
                "Audio Inputs did not apply and retain live router edits after Close/reopen"));
        }
        (void)invokeAndReceive(
            process, prefix + QStringLiteral("-audio-restore-include"),
            source0Include, QStringLiteral("set-checked"), originalIncluded);
        (void)invokeAndReceive(
            process, prefix + QStringLiteral("-audio-restore-level"),
            source0Level, QStringLiteral("set-value"), originalLevel);
        (void)invokeAndReceive(
            process, prefix + QStringLiteral("-audio-pair"),
            QStringLiteral("performance.audio-input-dialog.pair.create"),
            QStringLiteral("click"));
        audio = snapshotAll(process, prefix + QStringLiteral("-audio-grouped"));
        requireControls(audio, QStringLiteral("Grouped Audio Inputs"), {
            "performance.audio-input-dialog.source.0.include",
            "performance.audio-input-dialog.source.0.level",
            "performance.audio-input-dialog.source.0.ungroup",
            "performance.audio-input-dialog.pair.left",
            "performance.audio-input-dialog.pair.right",
            "performance.audio-input-dialog.pair.create",
            "performance.audio-input-dialog.close",
        });
        if (audio.controls.contains(source1Include) ||
            audio.controls.contains(source1Level) ||
            controlState(audio, QStringLiteral(
                "performance.audio-input-dialog.pair.create"))
                .value(QStringLiteral("enabled")).toBool() ||
            audio.performance.value(QStringLiteral("input_source_router")).toObject()
                .value(QStringLiteral("configured_sources")).toInt() != 1 ||
            inputSourceSlot(audio, 0).value(QStringLiteral("second_channel"))
                .toInt(-1) != 1 ||
            inputSourceSlot(audio, 1).value(QStringLiteral("configured")).toBool()) {
            fail(QStringLiteral(
                "Audio Inputs stereo grouping retained a second live router source"));
        }
        (void)invokeAndReceive(
            process, prefix + QStringLiteral("-audio-ungroup"),
            QStringLiteral("performance.audio-input-dialog.source.0.ungroup"),
            QStringLiteral("click"));
        audio = snapshotAll(process, prefix + QStringLiteral("-audio-ungrouped"));
        requireControls(audio, QStringLiteral("Ungrouped Audio Inputs"), {
            "performance.audio-input-dialog.source.0.include",
            "performance.audio-input-dialog.source.0.level",
            "performance.audio-input-dialog.source.1.include",
            "performance.audio-input-dialog.source.1.level",
            "performance.audio-input-dialog.pair.create",
            "performance.audio-input-dialog.close",
        });
        if (audio.performance.value(QStringLiteral("input_source_router")).toObject()
                .value(QStringLiteral("configured_sources")).toInt() != 2 ||
            inputSourceSlot(audio, 0).value(QStringLiteral("second_channel"))
                .toInt(-2) != -1 ||
            !inputSourceSlot(audio, 1).value(QStringLiteral("configured")).toBool() ||
            inputSourceSlot(audio, 1).value(QStringLiteral("first_channel"))
                .toInt(-1) != 1) {
            fail(QStringLiteral(
                "Audio Inputs ungroup did not restore two live router sources"));
        }
        closeModal(process, prefix + QStringLiteral("-audio-final-close"),
            QStringLiteral("performance.audio-input-dialog.close"));

        openModal(process, prefix + QStringLiteral("-midi-open"),
            QStringLiteral("performance.midi-inputs"));
        Snapshot midi = snapshotAll(
            process, prefix + QStringLiteral("-midi"));
        requireControls(midi, QStringLiteral("MIDI Inputs"), {
            "performance.midi-input-dialog.add",
            "performance.midi-input-dialog.close",
        });
        if (!controlState(midi, QStringLiteral(
                "performance.midi-input-dialog.add"))
                .value(QStringLiteral("enabled")).toBool()) {
            fail(QStringLiteral("MIDI input assignment was unexpectedly locked"));
        }
        const qint64 midiDiscoveryCompletions = midi.performance.value(
            QStringLiteral("midi_discovery_completions")).toInteger();
        (void)completionGate(process,
            prefix + QStringLiteral("-midi-discovery-gate-arm"),
            QStringLiteral("arm"), QStringLiteral("midi-enumeration"));
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-discovery-cancel-open"),
            QStringLiteral("performance.midi-input-dialog.add"),
            QStringLiteral("click"));
        Snapshot midiDiscovery = waitForControl(
            process, prefix + QStringLiteral("-midi-discovery"),
            QStringLiteral("performance.midi-discovery.cancel"));
        requireControls(midiDiscovery, QStringLiteral("MIDI Discovery"), {
            "performance.midi-discovery.cancel",
        });
        midiDiscovery = waitForControlState(process,
            prefix + QStringLiteral("-midi-discovery-gate-active"),
            QStringLiteral("performance.midi-discovery.cancel"),
            [](const QJsonObject&, const QJsonObject& performance) {
                return performance.value(QStringLiteral("midi_enumeration_gate"))
                    .toString() == QStringLiteral("active");
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-discovery-cancel"),
            QStringLiteral("performance.midi-discovery.cancel"),
            QStringLiteral("click"));
        (void)completionGate(process,
            prefix + QStringLiteral("-midi-discovery-gate-release"),
            QStringLiteral("release"), QStringLiteral("midi-enumeration"));
        midi = waitForControlState(
            process, prefix + QStringLiteral("-midi-discovery-cancelled"),
            QStringLiteral("performance.midi-input-dialog.add"),
            [midiDiscoveryCompletions](
                const QJsonObject&, const QJsonObject& performance) {
                return performance.value(QStringLiteral("midi_enumeration_gate"))
                        .toString() == QStringLiteral("idle") &&
                    performance.value(QStringLiteral("midi_discovery_completions"))
                        .toInteger() > midiDiscoveryCompletions;
            });
        midi = snapshotAll(
            process, prefix + QStringLiteral("-midi-discovery-late-check"));
        if (!midi.performance.value(QStringLiteral("midi_input_sources"))
                .toArray().isEmpty() ||
            midi.controls.contains(QStringLiteral(
                "performance.midi-add-dialog.accept"))) {
            fail(QStringLiteral(
                "cancelled MIDI discovery applied a late completion"));
        }
        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-add-cancel-open"),
            QStringLiteral("performance.midi-input-dialog.add"),
            QStringLiteral("click"));
        Snapshot midiAdd = waitForControl(
            process, prefix + QStringLiteral("-midi-add-cancel"),
            QStringLiteral("performance.midi-add-dialog.accept"));
        midiAdd = snapshotAll(
            process, prefix + QStringLiteral("-midi-add-cancel-state"));
        requireControls(midiAdd, QStringLiteral("Add MIDI Device Cancel"), {
            "performance.midi-add-dialog.device",
            "performance.midi-add-dialog.mode",
            "performance.midi-add-dialog.accept",
            "performance.midi-add-dialog.cancel",
        });
        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-cancel-device"),
            QStringLiteral("performance.midi-add-dialog.device"),
            QStringLiteral("set-current-row"), 1);
        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-cancel-mode"),
            QStringLiteral("performance.midi-add-dialog.mode"),
            QStringLiteral("set-index"), 1);
        closeModal(process, prefix + QStringLiteral("-midi-add-cancel"),
            QStringLiteral("performance.midi-add-dialog.cancel"));
        midi = waitForControl(
            process, prefix + QStringLiteral("-midi-after-cancel"),
            QStringLiteral("performance.midi-input-dialog.add"));
        if (!midi.performance.value(QStringLiteral("midi_input_sources"))
                .toArray().isEmpty()) {
            fail(QStringLiteral("cancelled MIDI assignment created a source"));
        }

        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-add-open"),
            QStringLiteral("performance.midi-input-dialog.add"),
            QStringLiteral("click"));
        midiAdd = waitForControl(
            process, prefix + QStringLiteral("-midi-add"),
            QStringLiteral("performance.midi-add-dialog.accept"));
        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-add-device"),
            QStringLiteral("performance.midi-add-dialog.device"),
            QStringLiteral("set-current-row"), static_cast<int>(peer % 2));
        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-add-mode"),
            QStringLiteral("performance.midi-add-dialog.mode"),
            QStringLiteral("set-index"), 1);
        closeModal(process, prefix + QStringLiteral("-midi-add-accept"),
            QStringLiteral("performance.midi-add-dialog.accept"));

        const QString midiSourcePrefix = QStringLiteral(
            "performance.midi-input-dialog.source.2");
        midi = waitForControl(
            process, prefix + QStringLiteral("-midi-assigned"),
            midiSourcePrefix + QStringLiteral(".mode"));
        midi = snapshotAll(
            process, prefix + QStringLiteral("-midi-assigned-state"));
        requireControls(midi, QStringLiteral("Assigned MIDI Input"), {
            "performance.midi-input-dialog.source.2.mode",
            "performance.midi-input-dialog.source.2.include",
            "performance.midi-input-dialog.source.2.level",
            "performance.midi-input-dialog.source.2.remove",
            "performance.midi-input-dialog.add",
            "performance.midi-input-dialog.close",
        });
        const QJsonArray assignedSources = midi.performance
            .value(QStringLiteral("midi_input_sources")).toArray();
        const QString expectedDeviceId = QStringLiteral("automation-midi-%1")
            .arg(peer % 2);
        if (assignedSources.size() != 1 ||
            assignedSources.at(0).toObject().value(QStringLiteral("device_id"))
                .toString() != expectedDeviceId ||
            assignedSources.at(0).toObject().value(QStringLiteral("router_slot"))
                .toInt(-1) != 2 ||
            assignedSources.at(0).toObject().value(QStringLiteral("mode"))
                .toString() != QStringLiteral("mpe") ||
            assignedSources.at(0).toObject().value(QStringLiteral("device_open"))
                .toBool() ||
            assignedSources.at(0).toObject().value(QStringLiteral("plugin_loaded"))
                .toBool()) {
            fail(QStringLiteral("assigned MIDI source state did not match its fake device"));
        }

        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-standard"),
            midiSourcePrefix + QStringLiteral(".mode"),
            QStringLiteral("activate-index"), 0);
        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-include"),
            midiSourcePrefix + QStringLiteral(".include"),
            QStringLiteral("set-checked"), false);
        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-level"),
            midiSourcePrefix + QStringLiteral(".level"),
            QStringLiteral("set-value"), 37);
        closeModal(process, prefix + QStringLiteral("-midi-close"),
            QStringLiteral("performance.midi-input-dialog.close"));

        openModal(process, prefix + QStringLiteral("-midi-reopen"),
            QStringLiteral("performance.midi-inputs"));
        midi = waitForControl(
            process, prefix + QStringLiteral("-midi-persisted"),
            midiSourcePrefix + QStringLiteral(".mode"));
        midi = snapshotAll(
            process, prefix + QStringLiteral("-midi-persisted-state"));
        const QJsonObject persistedSource = midi.performance
            .value(QStringLiteral("midi_input_sources")).toArray()
            .at(0).toObject();
        if (controlState(midi, midiSourcePrefix + QStringLiteral(".mode"))
                .value(QStringLiteral("index")).toInt(-1) != 0 ||
            controlState(midi, midiSourcePrefix + QStringLiteral(".include"))
                .value(QStringLiteral("checked")).toBool() ||
            controlState(midi, midiSourcePrefix + QStringLiteral(".level"))
                .value(QStringLiteral("value")).toInt(-1) != 37 ||
            persistedSource.value(QStringLiteral("mode")).toString() !=
                QStringLiteral("standard") ||
            persistedSource.value(QStringLiteral("included")).toBool() ||
            persistedSource.value(QStringLiteral("level_ppm")).toInt(-1) != 370000) {
            fail(QStringLiteral("MIDI source edits did not persist across reopen"));
        }
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-include-for-plugin"),
            midiSourcePrefix + QStringLiteral(".include"),
            QStringLiteral("set-checked"), true);
        closeModal(process, prefix + QStringLiteral("-midi-persisted-close"),
            QStringLiteral("performance.midi-input-dialog.close"));

        openModal(process, prefix + QStringLiteral("-plugins-open"),
            QStringLiteral("performance.plugins"));
        Snapshot plugins = snapshotAll(
            process, prefix + QStringLiteral("-plugins"));
        requireControls(plugins, QStringLiteral("Input Plugins"), {
            "performance.plugin-dialog.audio.0.open",
            "performance.plugin-dialog.audio.0.load",
            "performance.plugin-dialog.audio.0.bypass",
            "performance.plugin-dialog.audio.0.remove",
            "performance.plugin-dialog.audio.1.open",
            "performance.plugin-dialog.audio.1.load",
            "performance.plugin-dialog.audio.1.bypass",
            "performance.plugin-dialog.audio.1.remove",
            "performance.plugin-dialog.midi.2.open",
            "performance.plugin-dialog.midi.2.load",
            "performance.plugin-dialog.midi.2.bypass",
            "performance.plugin-dialog.midi.2.remove",
            "performance.plugin-dialog.close",
        });
        for (int source = 0; source < 2; ++source) {
            const QString pluginPrefix = QStringLiteral(
                "performance.plugin-dialog.audio.%1.").arg(source);
            if (controlState(plugins, pluginPrefix + QStringLiteral("open"))
                    .value(QStringLiteral("enabled")).toBool() ||
                !controlState(plugins, pluginPrefix + QStringLiteral("load"))
                    .value(QStringLiteral("enabled")).toBool() ||
                controlState(plugins, pluginPrefix + QStringLiteral("bypass"))
                    .value(QStringLiteral("enabled")).toBool() ||
                controlState(plugins, pluginPrefix + QStringLiteral("remove"))
                    .value(QStringLiteral("enabled")).toBool()) {
                fail(QStringLiteral(
                    "Input Plugins exposed the wrong empty-source action state"));
            }
        }
        const QString midiPluginPrefix = QStringLiteral(
            "performance.plugin-dialog.midi.2.");
        if (controlState(plugins, midiPluginPrefix + QStringLiteral("open"))
                .value(QStringLiteral("enabled")).toBool() ||
            !controlState(plugins, midiPluginPrefix + QStringLiteral("load"))
                .value(QStringLiteral("enabled")).toBool() ||
            controlState(plugins, midiPluginPrefix + QStringLiteral("bypass"))
                .value(QStringLiteral("enabled")).toBool() ||
            controlState(plugins, midiPluginPrefix + QStringLiteral("remove"))
                .value(QStringLiteral("enabled")).toBool()) {
            fail(QStringLiteral(
                "Input Plugins exposed the wrong uninstrumented MIDI action state"));
        }

        const QString audioPluginPrefix = QStringLiteral(
            "performance.plugin-dialog.audio.0.");
        const qint64 initialPluginCompletions = plugins.performance.value(
            QStringLiteral("input_plugin_load_completions")).toInteger();
        (void)completionGate(process,
            prefix + QStringLiteral("-audio-plugin-initial-gate-arm"),
            QStringLiteral("arm"), QStringLiteral("input-plugin-load"));
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-plugin-load"),
            audioPluginPrefix + QStringLiteral("load"), QStringLiteral("click"));
        (void)waitForControlState(process,
            prefix + QStringLiteral("-audio-plugin-initial-gate-active"),
            QStringLiteral("performance.plugin-dialog.close"),
            [initialPluginCompletions](
                const QJsonObject&, const QJsonObject& performance) {
                return performance.value(QStringLiteral("input_plugin_load_gate"))
                           .toString() == QStringLiteral("active") &&
                    performance.value(QStringLiteral("input_plugin_load_completions"))
                           .toInteger() == initialPluginCompletions;
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-plugin-concurrent-load"),
            QStringLiteral("performance.plugin-dialog.audio.1.load"),
            QStringLiteral("click"));
        (void)completionGate(process,
            prefix + QStringLiteral("-audio-plugin-initial-gate-release"),
            QStringLiteral("release"), QStringLiteral("input-plugin-load"));
        plugins = waitForControlState(process,
            prefix + QStringLiteral("-audio-plugin-loaded"),
            audioPluginPrefix + QStringLiteral("open"),
            [initialPluginCompletions](
                const QJsonObject& state, const QJsonObject& performance) {
                const QJsonObject plugin = inputPlugin(
                    performance, QStringLiteral("audio"), 0);
                return state.value(QStringLiteral("enabled")).toBool() &&
                    plugin.value(QStringLiteral("loaded")).toBool() &&
                    plugin.value(QStringLiteral("healthy")).toBool() &&
                    performance.value(QStringLiteral("input_plugin_load_completions"))
                           .toInteger() == initialPluginCompletions + 1 &&
                    inputSourceSlot(performance, 0)
                        .value(QStringLiteral("renderer_attached")).toBool();
            });
        plugins = snapshotAll(
            process, prefix + QStringLiteral("-audio-plugin-loaded-state"));
        QJsonObject audioPlugin = inputPlugin(
            plugins, QStringLiteral("audio"), 0);
        if (audioPlugin.value(QStringLiteral("name")).toString().isEmpty() ||
            inputPlugin(plugins, QStringLiteral("audio"), 1)
                .value(QStringLiteral("loaded")).toBool() ||
            !inputSourceSlot(plugins, 0).value(
                QStringLiteral("renderer_attached")).toBool() ||
            !controlState(plugins, audioPluginPrefix + QStringLiteral("load"))
                .value(QStringLiteral("enabled")).toBool() ||
            !controlState(plugins, audioPluginPrefix + QStringLiteral("bypass"))
                .value(QStringLiteral("enabled")).toBool() ||
            !controlState(plugins, audioPluginPrefix + QStringLiteral("remove"))
                .value(QStringLiteral("enabled")).toBool()) {
            fail(QStringLiteral("audio plugin did not attach to its live source"));
        }
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-plugin-open"),
            audioPluginPrefix + QStringLiteral("open"), QStringLiteral("click"));
        plugins = waitForControlState(process,
            prefix + QStringLiteral("-audio-plugin-editor"),
            audioPluginPrefix + QStringLiteral("open"),
            [](const QJsonObject&, const QJsonObject& performance) {
                return inputPlugin(performance, QStringLiteral("audio"), 0)
                    .value(QStringLiteral("editor_open")).toBool();
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-plugin-bypass"),
            audioPluginPrefix + QStringLiteral("bypass"),
            QStringLiteral("set-checked"), true);
        (void)waitForControlState(process,
            prefix + QStringLiteral("-audio-plugin-bypassed"),
            audioPluginPrefix + QStringLiteral("bypass"),
            [](const QJsonObject& state, const QJsonObject& performance) {
                return state.value(QStringLiteral("checked")).toBool() &&
                    inputPlugin(performance, QStringLiteral("audio"), 0)
                        .value(QStringLiteral("bypassed")).toBool();
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-plugin-unbypass"),
            audioPluginPrefix + QStringLiteral("bypass"),
            QStringLiteral("set-checked"), false);
        const QString firstAudioPlugin = audioPlugin
            .value(QStringLiteral("name")).toString();
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-plugin-replace"),
            audioPluginPrefix + QStringLiteral("load"), QStringLiteral("click"));
        plugins = waitForControlState(process,
            prefix + QStringLiteral("-audio-plugin-replaced"),
            audioPluginPrefix + QStringLiteral("open"),
            [&firstAudioPlugin](const QJsonObject& state,
                                const QJsonObject& performance) {
                const QJsonObject plugin = inputPlugin(
                    performance, QStringLiteral("audio"), 0);
                return state.value(QStringLiteral("enabled")).toBool() &&
                    plugin.value(QStringLiteral("loaded")).toBool() &&
                    plugin.value(QStringLiteral("name")).toString() != firstAudioPlugin;
            });

        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-plugin-load"),
            midiPluginPrefix + QStringLiteral("load"), QStringLiteral("click"));
        plugins = waitForControlState(process,
            prefix + QStringLiteral("-midi-plugin-loaded"),
            midiPluginPrefix + QStringLiteral("open"),
            [](const QJsonObject& state, const QJsonObject& performance) {
                const QJsonObject plugin = inputPlugin(
                    performance, QStringLiteral("midi-instrument"), 2);
                return state.value(QStringLiteral("enabled")).toBool() &&
                    plugin.value(QStringLiteral("loaded")).toBool() &&
                    plugin.value(QStringLiteral("healthy")).toBool() &&
                    plugin.value(QStringLiteral("device_open")).toBool();
            });
        plugins = snapshotAll(
            process, prefix + QStringLiteral("-midi-plugin-loaded-state"));
        QJsonObject midiPlugin = inputPlugin(
            plugins, QStringLiteral("midi-instrument"), 2);
        if (midiPlugin.value(QStringLiteral("name")).toString().isEmpty() ||
            !inputSourceSlot(plugins, 2).value(QStringLiteral("configured")).toBool() ||
            !inputSourceSlot(plugins, 2).value(
                QStringLiteral("renderer_attached")).toBool()) {
            fail(QStringLiteral("MIDI plugin/device did not attach to its live source"));
        }
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-plugin-open"),
            midiPluginPrefix + QStringLiteral("open"), QStringLiteral("click"));
        (void)waitForControlState(process,
            prefix + QStringLiteral("-midi-plugin-editor"),
            midiPluginPrefix + QStringLiteral("open"),
            [](const QJsonObject&, const QJsonObject& performance) {
                return inputPlugin(performance,
                    QStringLiteral("midi-instrument"), 2)
                    .value(QStringLiteral("editor_open")).toBool();
            });
        const QString injectId = prefix + QStringLiteral("-midi-inject");
        if (send(process, {
                {QStringLiteral("type"), QStringLiteral("midi.inject")},
                {QStringLiteral("id"), injectId},
                {QStringLiteral("device"), expectedDeviceId},
                {QStringLiteral("status"), 0x90},
                {QStringLiteral("data1"), 60 + static_cast<int>(peer)},
                {QStringLiteral("data2"), 100},
                {QStringLiteral("size"), 3},
            })) {
            (void)receiveApplied(process, injectId);
        }
        (void)waitForControlState(process,
            prefix + QStringLiteral("-midi-plugin-rendered-event"),
            midiPluginPrefix + QStringLiteral("open"),
            [](const QJsonObject&, const QJsonObject& performance) {
                return inputPlugin(performance,
                    QStringLiteral("midi-instrument"), 2)
                    .value(QStringLiteral("stats")).toObject()
                    .value(QStringLiteral("midi_events_consumed")).toInteger() >= 1;
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-plugin-bypass"),
            midiPluginPrefix + QStringLiteral("bypass"),
            QStringLiteral("set-checked"), true);
        (void)waitForControlState(process,
            prefix + QStringLiteral("-midi-plugin-bypassed"),
            midiPluginPrefix + QStringLiteral("bypass"),
            [](const QJsonObject& state, const QJsonObject& performance) {
                return state.value(QStringLiteral("checked")).toBool() &&
                    inputPlugin(performance, QStringLiteral("midi-instrument"), 2)
                        .value(QStringLiteral("bypassed")).toBool();
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-plugin-unbypass"),
            midiPluginPrefix + QStringLiteral("bypass"),
            QStringLiteral("set-checked"), false);
        const QString firstMidiPlugin = midiPlugin
            .value(QStringLiteral("name")).toString();
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-plugin-replace"),
            midiPluginPrefix + QStringLiteral("load"), QStringLiteral("click"));
        (void)waitForControlState(process,
            prefix + QStringLiteral("-midi-plugin-replaced"),
            midiPluginPrefix + QStringLiteral("open"),
            [&firstMidiPlugin](const QJsonObject& state,
                               const QJsonObject& performance) {
                const QJsonObject plugin = inputPlugin(
                    performance, QStringLiteral("midi-instrument"), 2);
                return state.value(QStringLiteral("enabled")).toBool() &&
                    plugin.value(QStringLiteral("device_open")).toBool() &&
                    plugin.value(QStringLiteral("name")).toString() != firstMidiPlugin;
            });

        closeModal(process, prefix + QStringLiteral("-plugins-close-for-global"),
            QStringLiteral("performance.plugin-dialog.close"));
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-plugins-global-bypass"),
            QStringLiteral("performance.plugin-bypass"),
            QStringLiteral("set-checked"), true);
        (void)waitForControlState(process,
            prefix + QStringLiteral("-plugins-global-bypassed"),
            QStringLiteral("performance.plugin-bypass"),
            [](const QJsonObject& state, const QJsonObject& performance) {
                return state.value(QStringLiteral("checked")).toBool() &&
                    inputPlugin(performance, QStringLiteral("audio"), 0)
                        .value(QStringLiteral("bypassed")).toBool() &&
                    inputPlugin(performance, QStringLiteral("midi-instrument"), 2)
                        .value(QStringLiteral("bypassed")).toBool();
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-plugins-global-unbypass"),
            QStringLiteral("performance.plugin-bypass"),
            QStringLiteral("set-checked"), false);
        (void)waitForControlState(process,
            prefix + QStringLiteral("-plugins-global-unbypassed"),
            QStringLiteral("performance.plugin-bypass"),
            [](const QJsonObject& state, const QJsonObject& performance) {
                return !state.value(QStringLiteral("checked")).toBool() &&
                    !inputPlugin(performance, QStringLiteral("audio"), 0)
                        .value(QStringLiteral("bypassed")).toBool() &&
                    !inputPlugin(performance, QStringLiteral("midi-instrument"), 2)
                        .value(QStringLiteral("bypassed")).toBool();
            });

        openModal(process, prefix + QStringLiteral("-plugins-remove-open"),
            QStringLiteral("performance.plugins"));
        (void)waitForControlState(process,
            prefix + QStringLiteral("-plugins-remove-ready"),
            audioPluginPrefix + QStringLiteral("remove"),
            [](const QJsonObject& state, const QJsonObject&) {
                return state.value(QStringLiteral("enabled")).toBool();
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-plugin-remove"),
            audioPluginPrefix + QStringLiteral("remove"), QStringLiteral("click"));
        (void)waitForControlState(process,
            prefix + QStringLiteral("-audio-plugin-removed"),
            audioPluginPrefix + QStringLiteral("open"),
            [](const QJsonObject& state, const QJsonObject& performance) {
                return !state.value(QStringLiteral("enabled")).toBool() &&
                    !inputPlugin(performance, QStringLiteral("audio"), 0)
                        .value(QStringLiteral("loaded")).toBool();
            });
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-plugin-remove"),
            midiPluginPrefix + QStringLiteral("remove"), QStringLiteral("click"));
        plugins = waitForControlState(process,
            prefix + QStringLiteral("-midi-plugin-removed"),
            midiPluginPrefix + QStringLiteral("open"),
            [](const QJsonObject& state, const QJsonObject& performance) {
                const QJsonObject plugin = inputPlugin(
                    performance, QStringLiteral("midi-instrument"), 2);
                return !state.value(QStringLiteral("enabled")).toBool() &&
                    !plugin.value(QStringLiteral("loaded")).toBool() &&
                    !plugin.value(QStringLiteral("device_open")).toBool();
            });
        if (inputSourceSlot(plugins, 0).value(
                QStringLiteral("renderer_attached")).toBool() ||
            inputSourceSlot(plugins, 2).value(QStringLiteral("configured")).toBool()) {
            fail(QStringLiteral("removed input plugins retained live renderer topology"));
        }

        Snapshot beforeLatePlugin = snapshotAll(
            process, prefix + QStringLiteral("-late-plugin-baseline"));
        qint64 pluginCompletions = beforeLatePlugin.performance.value(
            QStringLiteral("input_plugin_load_completions")).toInteger();
        (void)completionGate(process,
            prefix + QStringLiteral("-audio-plugin-late-gate-arm"),
            QStringLiteral("arm"), QStringLiteral("input-plugin-load"));
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-plugin-late-group-load"),
            QStringLiteral("performance.plugin-dialog.audio.1.load"),
            QStringLiteral("click"));
        (void)waitForControlState(process,
            prefix + QStringLiteral("-audio-plugin-late-gate-active"),
            QStringLiteral("performance.plugin-dialog.close"),
            [](const QJsonObject&, const QJsonObject& performance) {
                return performance.value(QStringLiteral("input_plugin_load_gate"))
                    .toString() == QStringLiteral("active");
            });
        closeModal(process, prefix + QStringLiteral("-plugins-late-group-close"),
            QStringLiteral("performance.plugin-dialog.close"));
        openModal(process, prefix + QStringLiteral("-audio-late-group-open"),
            QStringLiteral("performance.audio-inputs"));
        (void)waitForControl(process,
            prefix + QStringLiteral("-audio-late-group-ready"),
            QStringLiteral("performance.audio-input-dialog.pair.create"));
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-late-group"),
            QStringLiteral("performance.audio-input-dialog.pair.create"),
            QStringLiteral("click"));
        (void)completionGate(process,
            prefix + QStringLiteral("-audio-plugin-late-gate-release"),
            QStringLiteral("release"), QStringLiteral("input-plugin-load"));
        Snapshot lateGrouped = waitForControlState(process,
            prefix + QStringLiteral("-audio-late-grouped-state"),
            QStringLiteral("performance.audio-input-dialog.source.0.ungroup"),
            [pluginCompletions](
                const QJsonObject&, const QJsonObject& performance) {
                return performance.value(QStringLiteral("input_plugin_load_completions"))
                    .toInteger() > pluginCompletions;
            });
        if (inputPlugin(lateGrouped, QStringLiteral("audio"), 0)
                .value(QStringLiteral("loaded")).toBool() ||
            lateGrouped.performance.value(QStringLiteral("input_source_router"))
                .toObject().value(QStringLiteral("configured_sources")).toInt() != 1 ||
            inputSourceSlot(lateGrouped, 0).value(
                QStringLiteral("renderer_attached")).toBool()) {
            fail(QStringLiteral(
                "late audio plugin completion attached after source grouping changed"));
        }
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-audio-late-ungroup"),
            QStringLiteral("performance.audio-input-dialog.source.0.ungroup"),
            QStringLiteral("click"));
        closeModal(process, prefix + QStringLiteral("-audio-late-group-close"),
            QStringLiteral("performance.audio-input-dialog.close"));

        pluginCompletions = lateGrouped.performance.value(
            QStringLiteral("input_plugin_load_completions")).toInteger();
        (void)completionGate(process,
            prefix + QStringLiteral("-midi-plugin-late-gate-arm"),
            QStringLiteral("arm"), QStringLiteral("input-plugin-load"));
        openModal(process, prefix + QStringLiteral("-midi-late-plugin-open"),
            QStringLiteral("performance.plugins"));
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-late-plugin-load"),
            midiPluginPrefix + QStringLiteral("load"), QStringLiteral("click"));
        (void)waitForControlState(process,
            prefix + QStringLiteral("-midi-plugin-late-gate-active"),
            QStringLiteral("performance.plugin-dialog.close"),
            [](const QJsonObject&, const QJsonObject& performance) {
                return performance.value(QStringLiteral("input_plugin_load_gate"))
                    .toString() == QStringLiteral("active");
            });
        closeModal(process, prefix + QStringLiteral("-midi-late-plugin-close"),
            QStringLiteral("performance.plugin-dialog.close"));

        openModal(process, prefix + QStringLiteral("-midi-remove-open"),
            QStringLiteral("performance.midi-inputs"));
        (void)waitForControl(process, prefix + QStringLiteral("-midi-remove-ready"),
            midiSourcePrefix + QStringLiteral(".remove"));
        (void)invokeAndReceive(process, prefix + QStringLiteral("-midi-remove"),
            midiSourcePrefix + QStringLiteral(".remove"), QStringLiteral("click"));
        midi = waitForControlAbsent(
            process, prefix + QStringLiteral("-midi-removed"),
            midiSourcePrefix + QStringLiteral(".mode"));
        if (!midi.performance.value(QStringLiteral("midi_input_sources"))
                .toArray().isEmpty() ||
            inputSourceSlot(midi, 2).value(QStringLiteral("configured")).toBool()) {
            fail(QStringLiteral("removed MIDI source retained state or router topology"));
        }
        (void)completionGate(process,
            prefix + QStringLiteral("-midi-plugin-late-gate-release"),
            QStringLiteral("release"), QStringLiteral("input-plugin-load"));
        midi = waitForControlState(process,
            prefix + QStringLiteral("-midi-late-plugin-state"),
            QStringLiteral("performance.midi-input-dialog.add"),
            [pluginCompletions](
                const QJsonObject&, const QJsonObject& performance) {
                return performance.value(QStringLiteral("input_plugin_load_completions"))
                    .toInteger() > pluginCompletions;
            });
        if (!midi.performance.value(QStringLiteral("midi_input_sources"))
                .toArray().isEmpty() ||
            !inputPlugin(midi, QStringLiteral("midi-instrument"), 2).isEmpty() ||
            inputSourceSlot(midi, 2).value(QStringLiteral("configured")).toBool()) {
            fail(QStringLiteral(
                "late MIDI plugin/device completion survived source removal"));
        }

        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-reuse-open"),
            QStringLiteral("performance.midi-input-dialog.add"),
            QStringLiteral("click"));
        (void)waitForControl(process,
            prefix + QStringLiteral("-midi-reuse-add"),
            QStringLiteral("performance.midi-add-dialog.accept"));
        const int reusedDevice = static_cast<int>((peer + 1) % 2);
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-reuse-device"),
            QStringLiteral("performance.midi-add-dialog.device"),
            QStringLiteral("set-current-row"), reusedDevice);
        closeModal(process, prefix + QStringLiteral("-midi-reuse-accept"),
            QStringLiteral("performance.midi-add-dialog.accept"));
        (void)waitForControl(process,
            prefix + QStringLiteral("-midi-reused"),
            midiSourcePrefix + QStringLiteral(".mode"));
        midi = snapshotAll(
            process, prefix + QStringLiteral("-midi-reused-state"));
        const QJsonArray reusedSources = midi.performance
            .value(QStringLiteral("midi_input_sources")).toArray();
        if (reusedSources.size() != 1 ||
            reusedSources.at(0).toObject().value(QStringLiteral("device_id"))
                .toString() != QStringLiteral("automation-midi-%1").arg(reusedDevice) ||
            reusedSources.at(0).toObject().value(QStringLiteral("router_slot"))
                .toInt(-1) != 2 ||
            reusedSources.at(0).toObject().value(QStringLiteral("mode"))
                .toString() != QStringLiteral("standard") ||
            controlState(midi, midiSourcePrefix + QStringLiteral(".mode"))
                .value(QStringLiteral("index")).toInt(-1) != 0) {
            fail(QStringLiteral(
                "reassigned MIDI source did not safely reuse the first free slot"));
        }
        (void)invokeAndReceive(process,
            prefix + QStringLiteral("-midi-reuse-remove"),
            midiSourcePrefix + QStringLiteral(".remove"), QStringLiteral("click"));
        midi = waitForControlAbsent(
            process, prefix + QStringLiteral("-midi-reuse-removed"),
            midiSourcePrefix + QStringLiteral(".mode"));
        if (!midi.performance.value(QStringLiteral("midi_input_sources"))
                .toArray().isEmpty() ||
            inputSourceSlot(midi, 2).value(QStringLiteral("configured")).toBool()) {
            fail(QStringLiteral(
                "reused MIDI source retained state or router topology after removal"));
        }
        closeModal(process, prefix + QStringLiteral("-midi-remove-close"),
            QStringLiteral("performance.midi-input-dialog.close"));
    }

    for (std::size_t peer = 0; peer < FourPeerCoordinator::kPeerCount; ++peer) {
        auto& process = coordinator.peer(peer);
        const QString prefix = QStringLiteral("active-settings-%1").arg(peer + 1);
        openModal(process, prefix + QStringLiteral("-open"),
            QStringLiteral("application.settings"));
        const Snapshot settings = snapshotAll(
            process, prefix + QStringLiteral("-state"));
        requireControls(settings, QStringLiteral("active-jam Settings"), {
            "application.settings-dialog.audio.local.sample-rate",
            "application.settings-dialog.audio.local.split-network-by-role",
            "application.settings-dialog.audio.network.input-channels",
            "application.settings-dialog.audio.create.input-channels",
            "application.settings-dialog.audio.join.input-channels",
            "application.settings-dialog.create-connection.bind-host",
            "application.settings-dialog.startup.bpm",
            "application.settings-dialog.save",
            "application.settings-dialog.cancel",
        });
        for (const char* id : {
                 "application.settings-dialog.audio.local.sample-rate",
                 "application.settings-dialog.audio.local.split-network-by-role",
                 "application.settings-dialog.audio.network.input-channels",
                 "application.settings-dialog.audio.create.input-channels",
                 "application.settings-dialog.audio.join.input-channels"}) {
            if (controlState(settings, QString::fromLatin1(id))
                    .value(QStringLiteral("enabled")).toBool()) {
                fail(QStringLiteral("active jam left Settings audio editor enabled: %1")
                    .arg(QString::fromLatin1(id)));
            }
        }
        if (!controlState(settings, QStringLiteral(
                "application.settings-dialog.create-connection.bind-host"))
                .value(QStringLiteral("enabled")).toBool() ||
            !controlState(settings, QStringLiteral(
                "application.settings-dialog.startup.bpm"))
                .value(QStringLiteral("enabled")).toBool()) {
            fail(QStringLiteral(
                "active jam disabled non-audio Settings defaults"));
        }
        closeModal(process, prefix + QStringLiteral("-cancel"),
            QStringLiteral("application.settings-dialog.cancel"));
    }

    if (!waitForAll(coordinator, QStringLiteral(
            "four-peer jam remained active after Settings cancel"),
            [](std::size_t, const QJsonObject& state) {
                const QJsonObject jam = state.value(
                    QStringLiteral("jam")).toObject();
                return jam.value(QStringLiteral("remote_peer_count")).toInt() == 3 &&
                    jam.value(QStringLiteral("active_remote_peer_count")).toInt() == 3 &&
                    jam.value(QStringLiteral("network_running")).toBool();
            }, runtimeStates)) {
        return 1;
    }

    for (std::size_t peer = FourPeerCoordinator::kPeerCount; peer-- > 0;) {
        (void)invokeAndReceive(
            coordinator.peer(peer),
            QStringLiteral("real-leave-%1").arg(peer + 1),
            QStringLiteral("session.leave"),
            QStringLiteral("click"));
    }
    if (!waitForAll(coordinator, QStringLiteral("real dialog jam leave cleanup"),
            [](std::size_t, const QJsonObject& state) {
                const QJsonObject jam = state.value(
                    QStringLiteral("jam")).toObject();
                const QJsonObject performance = state.value(
                    QStringLiteral("performance")).toObject();
                return jam.value(QStringLiteral("role")).toString() ==
                        QStringLiteral("inactive") &&
                    !jam.value(QStringLiteral("network_running")).toBool() &&
                    !performance.value(QStringLiteral("network_running")).toBool();
            }, runtimeStates, 20s)) {
        return 1;
    }
    }

    if (startupOnly) {
        auto& formerJoiner = coordinator.peer(1);
        std::array<QJsonObject, FourPeerCoordinator::kPeerCount> recreatedStates;
        openModal(formerJoiner, QStringLiteral("role-swap-open"), QStringLiteral("session.start"));
        (void)invokeAndReceive(formerJoiner, "role-swap-name", "session.dialog.name", "set-text", "Bob");
        (void)invokeAndReceive(formerJoiner, "role-swap-direct", "session.dialog.connection-strategy", "set-index", 2);
        (void)invokeAndReceive(formerJoiner, "role-swap-bind", "session.dialog.bind-host", "set-text", "127.0.0.1");
        (void)invokeAndReceive(formerJoiner, "role-swap-public", "session.dialog.public-host", "set-text", "127.0.0.1");
        (void)invokeAndReceive(formerJoiner, "role-swap-port", "session.dialog.port", "set-value", int(ports[1]));
        closeModal(formerJoiner, "role-swap-accept", "session.start-dialog.accept");
        const auto recreated = runtimeSnapshot(formerJoiner, "role-swap-created");
        if (!recreated) return 1;
        const auto nextInvite = recreated->value("jam").toObject().value("invite_url").toString();
        if (nextInvite.isEmpty()) { fail("former joiner did not create a new invitation"); return 1; }
        // Every other participant retained the joined identity too. None presses
        // New Session before the former joiner accepts the real Create dialog.
        const auto oldIdentity = jam2::parse_jam_url(
            priorJoinedInvite.toStdString());
        const auto newIdentity = jam2::parse_jam_url(nextInvite.toStdString());
        if (oldIdentity.session_id == newIdentity.session_id || oldIdentity.key == newIdentity.key) {
            fail("accepted Create reused the previously joined session ID or key");
            return 1;
        }
        for (std::size_t peer = 0; peer < FourPeerCoordinator::kPeerCount; ++peer) {
            if (peer == 1) continue;
            if (!send(coordinator.peer(peer), {{"type","jam.join"},{"id",QStringLiteral("role-swap-join-%1").arg(peer)},
                    {"name","Alex"},{"port",ports[peer]},{"invite_url",nextInvite}}) ||
                !receiveApplied(coordinator.peer(peer), QStringLiteral("role-swap-join-%1").arg(peer))) return 1;
        }
        if (!waitForAll(coordinator, "former joiner hosts a freshly authenticated four-peer jam",
                [](std::size_t, const QJsonObject& state) {
                    const auto jam = state.value("jam").toObject();
                    return jam.value("remote_peer_count").toInt() == 3 &&
                        jam.value("active_remote_peer_count").toInt() == 3 && jam.value("network_running").toBool();
                }, recreatedStates)) return 1;
        // Leave the new creator last; its departure closes the remaining jam.
        for (const std::size_t peer : {3U, 2U, 0U, 1U})
            (void)invokeAndReceive(coordinator.peer(peer), QStringLiteral("role-swap-leave-%1").arg(peer),
                "session.leave", "click");
        if (!checkPersonalInvite(coordinator, QString::fromLocal8Bit(argv[1]), arguments[0], ports, priorJoinedInvite))
            return 1;
    }

    for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
        const QDir root(coordinator.storageRoot(index));
        const QString preferencesPath = root.filePath(
            QStringLiteral("config/preferences.ini"));
        const QDir logs(root.filePath(QStringLiteral("logs")));
        if (!startupOnly && !QFileInfo::exists(preferencesPath)) {
            fail(QStringLiteral(
                "peer %1 did not keep saved preferences inside its isolated storage root")
                .arg(index + 1));
        }
        if (logs.entryList({QStringLiteral("jam2_gui_*.log")}, QDir::Files).isEmpty()) {
            fail(QStringLiteral(
                "peer %1 did not keep GUI logs inside its isolated storage root")
                .arg(index + 1));
        }
    }

    for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
        (void)send(coordinator.peer(index), {
            {QStringLiteral("type"), QStringLiteral("shutdown")},
            {QStringLiteral("id"), QStringLiteral("shutdown-%1").arg(index + 1)},
        });
    }
    for (std::size_t index = 0; index < FourPeerCoordinator::kPeerCount; ++index) {
        QJsonObject applied;
        QJsonObject shutdown;
        (void)receive(coordinator.peer(index), QStringLiteral("command_applied"), applied);
        (void)receive(coordinator.peer(index), QStringLiteral("shutdown"), shutdown);
        int exitCode = -1;
        QString waitError;
        if (!coordinator.peer(index).waitForExit(60s, exitCode, waitError)) {
            fail(QStringLiteral("peer %1 exit: %2").arg(index + 1).arg(waitError));
        } else if (exitCode != 0) {
            fail(QStringLiteral("peer %1 returned %2").arg(index + 1).arg(exitCode));
        }
    }

    if (failures != 0) {
        std::cerr << failures << " four-peer GUI modal checks failed\n";
        return 1;
    }
    coordinator.markSuccessful();
    std::cout << "four-peer GUI modal checks passed\n";
    return 0;
}
