#include "coreaudio_device_setup.hpp"

#include <iostream>
#include <stdexcept>

using namespace jam2::audio;
namespace {
void require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
template<class F> void rejects(F&& action) {
    bool rejected = false;
    try { action(); } catch (const std::runtime_error&) { rejected = true; }
    require(rejected, "invalid CoreAudio device/channel selection must fail");
}
void secondaryInputs() {
    DeviceInfo output; output.backend = "CoreAudio"; output.clsid = "output";
    output.input_channel_count = 4; output.output_channel_count = 6;
    DeviceInfo primary; primary.backend = "CoreAudio"; primary.clsid = "amp";
    primary.input_channel_count = 2; primary.output_channel_count = 2;
    DeviceInfo microphone; microphone.backend = "CoreAudio"; microphone.clsid = "mic";
    microphone.input_channel_count = 2;
    std::vector<DeviceInfo> devices{output, primary, microphone};
    CoreAudioConfig config; config.setup = AudioDeviceSetup::SeparateInputOutput;
    config.output_device_uid = "output"; config.input_device_uid = "amp";
    ChannelSelection channels{{1}, {1, 0}};
    SecondaryInputConfig secondary; secondary.backend = SecondaryInputBackend::CoreAudio;
    secondary.device_id = "mic"; secondary.channels = {1, 0};
    // The Windows queue controls have no role in native aggregation.
    secondary.target_ms = 0; secondary.capacity_ms = 0; secondary.maximum_correction_ppm = 0;
    auto plan = plan_coreaudio_devices(config, channels, devices, secondary);
    require(plan.aggregate && plan.has_secondary_input && plan.subdevices.size() == 3 &&
        stable_device_id(plan.subdevices[0]) == "output" && stable_device_id(plan.subdevices[1]) == "amp" &&
        stable_device_id(plan.subdevices[2]) == "mic" && plan.device_channels.input == std::vector<int>{1} &&
        plan.stream_channels.input == std::vector<int>({5, 7, 6}) && plan.stream_channels.output == channels.output,
        "three physical devices must map independently ordered inputs and preserve output selection");
    config.setup = AudioDeviceSetup::SingleDevice;
    plan = plan_coreaudio_devices(config, channels, devices, secondary);
    require(plan.subdevices.size() == 2 && plan.stream_channels.input == std::vector<int>({1, 5, 4}),
        "duplex interface plus mic must add each physical device once");
    config.setup = AudioDeviceSetup::SeparateInputOutput;
    secondary.device_id = "output"; secondary.channels = {3, 0};
    plan = plan_coreaudio_devices(config, channels, devices, secondary);
    require(plan.subdevices.size() == 2 && plan.stream_channels.input == std::vector<int>({5, 3, 0}),
        "secondary capture on the output device must reuse its existing aggregate member");
    config.input_device_uid.clear();
    plan = plan_coreaudio_devices(config, channels, devices, secondary);
    require(!plan.aggregate && !plan.has_input && plan.has_secondary_input && plan.subdevices.size() == 1 &&
        plan.device_channels.input.empty() && plan.stream_channels.input == secondary.channels,
        "output with secondary-only capture must retain its native channel layout");
    secondary.device_id = "mic"; secondary.channels = {1};
    plan = plan_coreaudio_devices(config, channels, devices, secondary);
    require(plan.aggregate && plan.stream_channels.input == std::vector<int>{5},
        "secondary-only capture on another device must offset past output inputs");
    config.input_device_uid = "amp";
    secondary.device_id = "amp"; rejects([&] { plan_coreaudio_devices(config, channels, devices, secondary); });
    secondary.device_id = "missing"; rejects([&] { plan_coreaudio_devices(config, channels, devices, secondary); });
    secondary.device_id = "mic";
    for (auto invalid : {std::vector<int>{}, std::vector<int>{-1}, std::vector<int>{2}, std::vector<int>{0, 0}}) {
        secondary.channels = invalid; rejects([&] { plan_coreaudio_devices(config, channels, devices, secondary); });
    }
    secondary.channels = {0};
    secondary.backend = SecondaryInputBackend::Wasapi;
    rejects([&] { plan_coreaudio_devices(config, channels, devices, secondary); });
    secondary.backend = SecondaryInputBackend::CoreAudio;
    devices.back().input_channel_count = 0;
    rejects([&] { plan_coreaudio_devices(config, channels, devices, secondary); });
    devices.back().input_channel_count = 2;
    devices[1].input_channel_count = 16;
    channels.input.clear(); for (int i = 0; i < 16; ++i) channels.input.push_back(i);
    rejects([&] { plan_coreaudio_devices(config, channels, devices, secondary); });
    channels.input.pop_back();
    require(plan_coreaudio_devices(config, channels, devices, secondary).stream_channels.input.size() == 16,
        "sixteen combined selected channels must be supported");
}
}
int main() {
    try {
        secondaryInputs();
        const std::vector<std::uint32_t> streams{2, 2, 1};
        require(coreaudio_stream_usage(std::vector<int>{3, 4}, streams) == std::vector<std::uint32_t>{0, 1, 1},
            "aggregate stream usage must enable only the selected physical device streams");
        require(coreaudio_stream_usage({}, streams) == std::vector<std::uint32_t>{0, 0, 0},
            "playback only must disable every input stream");
        rejects([&] { coreaudio_stream_usage(std::vector<int>{5}, streams); });
        rejects([&] { coreaudio_stream_usage(std::vector<int>{-1}, streams); });
        DeviceInfo output; output.backend = "CoreAudio"; output.clsid = "speakers";
        output.input_channel_count = 4; output.output_channel_count = 6;
        DeviceInfo input; input.backend = "CoreAudio"; input.clsid = "microphone";
        input.input_channel_count = 2; input.output_channel_count = 2;
        const std::vector<DeviceInfo> devices{output, input};
        CoreAudioConfig config; config.output_device_uid = "speakers";
        ChannelSelection channels{{1}, {0, 1}};
        auto plan = plan_coreaudio_devices(config, channels, devices);
        require(!plan.aggregate && plan.has_input && plan.stream_channels.input == channels.input,
            "single device must use its native layout without creating an aggregate");
        config.setup = AudioDeviceSetup::SeparateInputOutput; config.input_device_uid = "microphone";
        plan = plan_coreaudio_devices(config, channels, devices);
        require(plan.aggregate && plan.stream_channels.input == std::vector<int>{5} &&
            plan.device_channels.input == std::vector<int>{1} && plan.stream_channels.output == channels.output,
            "split device must offset capture past output-device inputs while preserving physical channel labels");
        config.input_device_uid = "speakers";
        plan = plan_coreaudio_devices(config, channels, devices);
        require(!plan.aggregate && plan.stream_channels.input == channels.input,
            "same input/output device must bypass aggregation even in separate mode");
        config.input_device_uid.clear();
        plan = plan_coreaudio_devices(config, channels, devices);
        require(!plan.aggregate && !plan.has_input && plan.stream_channels.input.empty(),
            "optional input must produce playback only without an aggregate");
        config.input_device_uid = "missing"; rejects([&] { plan_coreaudio_devices(config, channels, devices); });
        config.input_device_uid = "microphone";
        channels.input = {2}; rejects([&] { plan_coreaudio_devices(config, channels, devices); });
        channels.input = {0, 0}; rejects([&] { plan_coreaudio_devices(config, channels, devices); });
        channels.input.clear(); rejects([&] { plan_coreaudio_devices(config, channels, devices); });
        channels.input = {0}; channels.output = {6}; rejects([&] { plan_coreaudio_devices(config, channels, devices); });
        channels.output = {-1}; rejects([&] { plan_coreaudio_devices(config, channels, devices); });
        channels.output = {0}; config.output_device_uid = "missing";
        rejects([&] { plan_coreaudio_devices(config, channels, devices); });
        config.output_device_uid = "speakers";
        auto noOutput = devices; noOutput[0].output_channel_count = 0;
        rejects([&] { plan_coreaudio_devices(config, channels, noOutput); });
        auto noInput = devices; noInput[1].input_channel_count = 0;
        rejects([&] { plan_coreaudio_devices(config, channels, noInput); });
        config.setup = static_cast<AudioDeviceSetup>(99);
        rejects([&] { plan_coreaudio_devices(config, channels, devices); });
        std::cout << "CoreAudio single/split planning, channel mapping and validation passed\n";
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
