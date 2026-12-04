#include "coreaudio_device_setup.hpp"

#include <algorithm>
#include <stdexcept>

namespace jam2::audio {
std::vector<std::uint32_t> coreaudio_stream_usage(std::span<const int> selected,
    std::span<const std::uint32_t> stream_channel_counts)
{
    std::vector<std::uint32_t> usage(stream_channel_counts.size(), 0);
    for (const int channel : selected) {
        if (channel < 0) throw std::runtime_error("invalid CoreAudio stream channel");
        std::size_t offset = 0;
        bool found = false;
        for (std::size_t i = 0; i < stream_channel_counts.size(); ++i) {
            if (static_cast<std::size_t>(channel) >= offset && static_cast<std::size_t>(channel) - offset < stream_channel_counts[i]) {
                usage[i] = 1; found = true; break;
            }
            offset += stream_channel_counts[i];
        }
        if (!found) throw std::runtime_error("selected CoreAudio channel has no stream");
    }
    return usage;
}

CoreAudioDevicePlan plan_coreaudio_devices(const CoreAudioConfig& config,
    const ChannelSelection& channels, std::span<const DeviceInfo> devices,
    const SecondaryInputConfig& secondary)
{
    if (config.setup != AudioDeviceSetup::SingleDevice && config.setup != AudioDeviceSetup::SeparateInputOutput)
        throw std::runtime_error("invalid CoreAudio device setup");
    const auto find = [&](const std::string& uid) -> DeviceInfo {
        for (const auto& device : devices)
            if (!uid.empty() && device.backend == "CoreAudio" && stable_device_id(device) == uid) return device;
        throw std::runtime_error("selected CoreAudio device is unavailable: " + uid);
    };
    CoreAudioDevicePlan plan;
    plan.output = find(config.output_device_uid);
    plan.has_input = config.setup == AudioDeviceSetup::SingleDevice || !config.input_device_uid.empty();
    if (plan.has_input) plan.input = config.setup == AudioDeviceSetup::SingleDevice ? plan.output : find(config.input_device_uid);
    plan.has_secondary_input = secondary.enabled();
    if (plan.has_secondary_input) {
        if (secondary.backend != SecondaryInputBackend::CoreAudio)
            throw std::runtime_error("CoreAudio requires a CoreAudio secondary input");
        plan.secondary_input = find(secondary.device_id);
        if (plan.has_input && stable_device_id(plan.secondary_input) == stable_device_id(plan.input))
            throw std::runtime_error("Primary and secondary input must use different devices");
    }
    plan.device_channels = channels;
    if (!plan.has_input) plan.device_channels.input.clear();
    const auto validate = [](const std::vector<int>& selected, std::size_t count, const char* direction) {
        if (selected.empty() || count == 0 || count > 1024) throw std::runtime_error(std::string("select valid CoreAudio ") + direction + " channels");
        for (std::size_t i = 0; i < selected.size(); ++i)
            if (selected[i] < 0 || static_cast<std::size_t>(selected[i]) >= count ||
                std::find(selected.begin(), selected.begin() + i, selected[i]) != selected.begin() + i)
                throw std::runtime_error(std::string("invalid CoreAudio ") + direction + " channel selection");
    };
    validate(plan.device_channels.output, plan.output.output_channel_count, "output");
    if (plan.has_input) validate(plan.device_channels.input, plan.input.input_channel_count, "input");
    if (plan.has_secondary_input) {
        validate(secondary.channels, plan.secondary_input.input_channel_count, "secondary input");
        if (plan.device_channels.input.size() + secondary.channels.size() > kMaximumInputSources)
            throw std::runtime_error("Primary and secondary inputs together support up to 16 selected channels");
    }
    plan.subdevices.push_back(plan.output);
    const auto append = [&](const DeviceInfo& device) {
        if (std::none_of(plan.subdevices.begin(), plan.subdevices.end(), [&](const auto& existing) {
                return stable_device_id(existing) == stable_device_id(device);
            })) plan.subdevices.push_back(device);
    };
    if (plan.has_input) append(plan.input);
    if (plan.has_secondary_input) append(plan.secondary_input);
    plan.aggregate = plan.subdevices.size() > 1;
    plan.stream_channels = plan.device_channels;
    const auto input_offset = [&](const DeviceInfo& selected) {
        std::size_t offset = 0;
        for (const auto& device : plan.subdevices) {
            if (device.input_channel_count > 1024 || device.output_channel_count > 1024)
                throw std::runtime_error("invalid CoreAudio aggregate channel layout");
            if (stable_device_id(device) == stable_device_id(selected)) return static_cast<int>(offset);
            offset += device.input_channel_count;
        }
        throw std::runtime_error("selected CoreAudio input has no aggregate device");
    };
    if (plan.has_input)
        for (auto& channel : plan.stream_channels.input) channel += input_offset(plan.input);
    if (plan.has_secondary_input) {
        const auto offset = input_offset(plan.secondary_input);
        for (int channel : secondary.channels) plan.stream_channels.input.push_back(offset + channel);
    }
    return plan;
}
} // namespace jam2::audio
