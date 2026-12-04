#include "audio_device.hpp"
#include "coreaudio_device_setup.hpp"
#include "engine.hpp"

#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace {
using namespace jam2::audio;
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
std::size_t privateAggregates() {
    AudioObjectPropertyAddress property{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    UInt32 size = 0;
    require(AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &property, 0, nullptr, &size) == noErr, "enumerate HAL devices");
    std::vector<AudioObjectID> ids(size / sizeof(AudioObjectID));
    require(AudioObjectGetPropertyData(kAudioObjectSystemObject, &property, 0, nullptr, &size, ids.data()) == noErr, "read HAL devices");
    std::size_t count = 0;
    for (auto id : ids) {
        AudioObjectPropertyAddress uidProperty{kAudioDevicePropertyDeviceUID, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
        CFStringRef uid = nullptr; UInt32 uidSize = sizeof(uid);
        if (AudioObjectGetPropertyData(id, &uidProperty, 0, nullptr, &uidSize, &uid) == noErr && uid) {
            if (CFStringHasPrefix(uid, CFSTR("org.jam2.private."))) {
                ++count;
                AudioObjectPropertyAddress compositionProperty{kAudioAggregateDevicePropertyComposition, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
                CFDictionaryRef composition = nullptr; UInt32 compositionSize = sizeof(composition);
                const auto status = AudioObjectGetPropertyData(id, &compositionProperty, 0, nullptr, &compositionSize, &composition);
                bool isPrivate = false;
                if (status == noErr && composition) {
                    auto value = static_cast<CFNumberRef>(CFDictionaryGetValue(composition, CFSTR(kAudioAggregateDeviceIsPrivateKey)));
                    int enabled = 0;
                    isPrivate = value && CFGetTypeID(value) == CFNumberGetTypeID() && CFNumberGetValue(value, kCFNumberIntType, &enabled) && enabled == 1;
                    CFRelease(composition);
                }
                CFRelease(uid);
                require(isPrivate, "Jam2 aggregate must be process private");
            } else CFRelease(uid);
        }
    }
    return count;
}
void released(std::size_t count) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (privateAggregates() != count && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    require(privateAggregates() == count, "aggregate must be destroyed on stop or startup failure");
}
}
int main(int argc, char** argv) {
    const auto* outputUid = std::getenv("JAM2_COREAUDIO_OUTPUT_UID");
    const auto* inputUid = std::getenv("JAM2_COREAUDIO_INPUT_UID");
    const bool withSecondary = argc > 1 && std::string_view(argv[1]) == "--secondary-input";
    const auto* secondaryUid = std::getenv("JAM2_COREAUDIO_SECONDARY_UID");
    if (!outputUid || !inputUid || (withSecondary && !secondaryUid)) {
        std::cout << "Set JAM2_COREAUDIO_OUTPUT_UID and JAM2_COREAUDIO_INPUT_UID"
            << (withSecondary ? " and JAM2_COREAUDIO_SECONDARY_UID" : "") << " for explicit hardware validation.\n";
        return 77;
    }
    try {
        const auto devices = list_devices();
        const auto output = std::find_if(devices.begin(), devices.end(), [&](const auto& device) { return stable_device_id(device) == outputUid; });
        require(output != devices.end(), "profiled output must be available");
        require(output->output_channel_count > 0, "profiled device must support output");
        for (const auto* uid : {outputUid, inputUid}) {
            const auto device = std::find_if(devices.begin(), devices.end(), [&](const auto& item) { return stable_device_id(item) == uid; });
            require(device != devices.end(), "profiled capability device must be available");
            const auto capabilities = test_device(device->id);
            require(capabilities.device.input_channel_count == device->input_channel_count &&
                capabilities.device.output_channel_count == device->output_channel_count,
                "Test Device must retain both physical CoreAudio channel counts");
            std::cout << "Test Device: " << device->name << " input_channels=" << capabilities.device.input_channel_count
                << " output_channels=" << capabilities.device.output_channel_count << '\n';
        }
        CoreAudioConfig config; config.setup = AudioDeviceSetup::SeparateInputOutput;
        config.output_device_uid = outputUid; config.input_device_uid = inputUid;
        SecondaryInputConfig secondary;
        if (withSecondary) { secondary.backend = SecondaryInputBackend::CoreAudio; secondary.device_id = secondaryUid; }
        ChannelSelection channels{{0}, output->output_channel_count == 1 ? std::vector<int>{0} : std::vector<int>{0, 1}};
        const auto initialCount = privateAggregates();
        for (bool input : {true, false, true}) {
            MonoRingBuffer capture(8192), pitch(8192), playback(8192); StreamControl control;
            InputSourceRouter router(8192, (input ? 1U : 0U) + (withSecondary ? 1U : 0U));
            for (std::size_t channel = 0; channel < (input ? 1U : 0U) + (withSecondary ? 1U : 0U); ++channel)
                require(router.configure(channel, {InputSourceKind::Audio, channel, kNoInputChannel, 1000000, true}),
                    "configure real aggregate source routing");
            control.input_source_router = &router;
            control.network_capture_enabled.store(true);
            control.network_playback_enabled.store(true);
            config.input_device_uid = input ? inputUid : "";
            const auto plan = plan_coreaudio_devices(config, channels, devices, secondary);
            const std::vector<std::int32_t> silence(playback.capacity(), 0);
            require(playback.push(silence) == silence.size(), "prefill hardware playback ring");
            auto stream = start_duplex_stream(output->id, 48000, 0, InputChannels::Mono, channels,
                capture, pitch, playback, 0, control, nullptr, nullptr, {}, config, secondary);
            const auto info = stream->info();
            require(info.private_aggregate == plan.aggregate && info.input_drift_compensation == info.private_aggregate &&
                info.coreaudio_devices.size() == plan.subdevices.size() && info.coreaudio_channels.input == plan.stream_channels.input,
                "physical devices require the planned native aggregate, selected channels and drift correction");
            require(info.secondary_input == secondary, "hardware stream retains secondary channel selection");
            require(info.channels.input == (input ? channels.input : std::vector<int>{}) && info.channels.output == channels.output,
                "public channel selection must stay relative to each physical device");
            require(stable_device_id(info.device) == outputUid, "aggregate must retain the physical output identity");
            require(privateAggregates() == initialCount + (info.private_aggregate ? 1 : 0), "only one private aggregate may be owned");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (stream->callbacks() < 10 && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            require(stream->callbacks() >= 10, "CoreAudio callbacks must advance");
            require(playback.available_read() < silence.size(), "CoreAudio output must consume playback frames");
            require((!input && !withSecondary) || capture.available_read() > 0, "selected CoreAudio input must publish capture frames");
            require(stream->secondary_input_status().coreaudio_managed == withSecondary,
                "native aggregate diagnostics must distinguish CoreAudio capture from a buffered secondary");
            std::cout << "input=" << input << " aggregate=" << info.private_aggregate
                << " callbacks=" << stream->callbacks() << " capture_frames=" << capture.available_read()
                << " playback_remaining=" << playback.available_read() << '\n';
            stream.reset(); released(initialCount);
        }
        config.input_device_uid = inputUid;
        MonoRingBuffer capture(8192), pitch(8192), playback(8192); StreamControl control;
        bool failed = false;
        try {
            auto stream = start_duplex_stream(output->id, 48000, 0, InputChannels::Mono, channels,
                capture, pitch, playback, playback.capacity() + 1, control, nullptr, nullptr, {}, config, secondary);
        } catch (const std::exception&) { failed = true; }
        require(failed, "invalid prefill must fail after aggregate creation"); released(initialCount);
        if (withSecondary) {
            auto missing = secondary; missing.device_id = "org.jam2.test.missing-secondary";
            failed = false;
            try {
                auto stream = start_duplex_stream(output->id, 48000, 0, InputChannels::Mono, channels,
                    capture, pitch, playback, 0, control, nullptr, nullptr, {}, config, missing);
            } catch (const std::exception&) { failed = true; }
            require(failed, "missing secondary must fail startup without choosing another input"); released(initialCount);
            jam2::EngineConfig request; request.audio_device_id = output->id; request.sample_rate = 48000;
            request.coreaudio = config; request.channels = channels; request.secondary_input = secondary;
            jam2::Engine engine; engine.start(request);
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (engine.snapshot().callbacks < 10 && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            const auto snapshot = engine.snapshot();
            require(snapshot.callbacks >= 10 && snapshot.secondary_input_status.enabled &&
                snapshot.secondary_input_status.coreaudio_managed && snapshot.secondary_input_status.capacity_frames == 0,
                "production Engine must use native CoreAudio aggregation without opening a secondary queue");
            engine.requestStop(); engine.join(); released(initialCount);
        }
        std::cout << "CoreAudio private aggregate, playback-only callbacks and rollback cleanup passed\n";
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
