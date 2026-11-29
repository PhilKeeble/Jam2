#pragma once

#include "audio_device.hpp"
#include <functional>

namespace jam2::audio {

// Native device ownership only. DSP remains in the existing device callback.
// suspendProcessing must quiesce processing before returning; a suspended
// driver may still deliver callbacks, which must only silence its outputs.
class RecoverableDeviceStream : public DeviceStream {
public:
    virtual void suspendProcessing() noexcept = 0;
    virtual void resumeProcessing() noexcept = 0;
    virtual std::uint64_t hardwareCallbacks() const noexcept = 0;
    virtual long closeDevice() noexcept = 0;
};

struct DeviceRecoveryConfig {
    std::uint32_t callback_timeout_ms = 100;
    std::uint32_t retry_min_ms = 500;
    std::uint32_t retry_max_ms = 2000;
};

using DeviceStreamOpener = std::function<std::unique_ptr<RecoverableDeviceStream>()>;

// The opener runs on one owner thread and returns a started, suspended device.
// Native open/close cannot block the software clock used during an outage.
std::unique_ptr<DeviceStream> start_recovering_device_stream(
    DeviceStreamOpener opener, StreamControl& control,
    MonoRingBuffer& capture, MonoRingBuffer& pitch, MonoRingBuffer& playback,
    std::size_t playback_prefill_frames, OutputRecorder* recorder,
    TrackTakeRecorder* track_take_recorder, DeviceRecoveryConfig config = {});

} // namespace jam2::audio
