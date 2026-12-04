#pragma once

#include "audio_device.hpp"

namespace jam2::audio {

// Channel numbers remain relative to each selected physical device in the UI.
// Unique devices are stacked output first, then primary and secondary input.
struct CoreAudioDevicePlan {
    DeviceInfo output;
    DeviceInfo input;
    DeviceInfo secondary_input;
    bool has_input = false;
    bool has_secondary_input = false;
    bool aggregate = false;
    std::vector<DeviceInfo> subdevices;
    ChannelSelection device_channels;
    ChannelSelection stream_channels;
};

CoreAudioDevicePlan plan_coreaudio_devices(const CoreAudioConfig& config,
    const ChannelSelection& channels, std::span<const DeviceInfo> devices,
    const SecondaryInputConfig& secondary = {});

std::vector<std::uint32_t> coreaudio_stream_usage(std::span<const int> selected,
    std::span<const std::uint32_t> stream_channel_counts);

} // namespace jam2::audio
