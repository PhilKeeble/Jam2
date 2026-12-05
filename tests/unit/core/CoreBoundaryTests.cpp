#include "audio_device.hpp"
#include "audio_ring.hpp"
#include "common.hpp"
#include "midi.hpp"
#include "network_session.hpp"
#include "peer_mixer.hpp"
#include "peer_stream.hpp"
#include "prepared_track_source.hpp"
#include "protocol.hpp"
#include "session_authority.hpp"
#include "stun.hpp"
#include "track_take_recorder.hpp"
#include "tuning_profile.hpp"
#include "udp_socket.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void expect(bool condition, const char* message)
{
    if (condition) return;
    ++failures;
    std::cerr << "FAIL: " << message << '\n';
}

template <typename Callable>
void expectThrows(Callable&& callable, const char* message)
{
    try {
        callable();
    } catch (const std::exception&) {
        return;
    }
    expect(false, message);
}

class BufferSink final : public jam2::PeerStreamPlayback {
public:
    std::size_t depthFrames() const noexcept override { return depth; }

    std::size_t pushFrames(std::span<const std::int32_t> frames) noexcept override
    {
        depth += frames.size();
        pushed += frames.size();
        return frames.size();
    }

    void requestDropFrames(std::size_t frames) noexcept override
    {
        const std::size_t dropped = (std::min)(depth, frames);
        depth -= dropped;
        requestedDrops += dropped;
    }

    void setResamplerRatio(double value) noexcept override { ratio = value; }
    std::uint64_t underrunFrames() const noexcept override { return underruns; }
    std::size_t callbackFrames() const noexcept override { return callback; }
    void observeDeliveryGap(const jam2::PeerDeliveryGap&) noexcept override { ++deliveryGaps; }

    std::size_t depth = 0;
    std::size_t pushed = 0;
    std::size_t requestedDrops = 0;
    std::uint64_t underruns = 0;
    double ratio = 1.0;
    std::uint64_t deliveryGaps = 0;
    std::size_t callback = 0;
};

class CollectingSink final : public jam2::PeerStreamPlayback {
public:
    std::size_t depthFrames() const noexcept override { return depth; }

    std::size_t pushFrames(std::span<const std::int32_t> frames) noexcept override
    {
        depth += frames.size();
        samples.insert(samples.end(), frames.begin(), frames.end());
        return frames.size();
    }

    void requestDropFrames(std::size_t frames) noexcept override
    {
        depth -= (std::min)(depth, frames);
    }

    void setResamplerRatio(double) noexcept override {}

    std::size_t depth = 0;
    std::vector<std::int32_t> samples;
};

void putU16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value)
{
    bytes[offset] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 1] = static_cast<std::uint8_t>(value & 0xffU);
}

void putU32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    bytes[offset] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
    bytes[offset + 1] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    bytes[offset + 2] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    bytes[offset + 3] = static_cast<std::uint8_t>(value & 0xffU);
}

std::vector<std::uint8_t> stunResponse(
    std::span<const std::uint8_t, 12> transaction,
    std::uint32_t address,
    std::uint16_t port)
{
    constexpr std::uint32_t magicCookie = 0x2112a442U;
    std::vector<std::uint8_t> response(32, 0);
    putU16(response, 0, 0x0101U);
    putU16(response, 2, 12U);
    putU32(response, 4, magicCookie);
    std::copy(transaction.begin(), transaction.end(), response.begin() + 8);
    putU16(response, 20, 0x0020U);
    putU16(response, 22, 8U);
    response[25] = 0x01U;
    putU16(response, 26, static_cast<std::uint16_t>(port ^ (magicCookie >> 16U)));
    putU32(response, 28, address ^ magicCookie);
    return response;
}

jam2::PeerStreamConfig peerConfig()
{
    jam2::PeerStreamConfig config;
    config.audio_format = jam2::NetworkAudioFormat::Pcm16Mono;
    config.sample_rate = 48000;
    config.frames_per_packet = 64;
    config.playback_queue_capacity_frames = 512;
    config.playback_max_frames = 1024;
    config.collect_diagnostics = true;
    return config;
}

void testAudioTimelineRecoveryBoundaries()
{
    jam2::NetworkPacketSchedule schedule(48000, 64, 1000);
    expect(schedule.setAudioSampleTime(960000) && schedule.sampleTime() == 960000 &&
        schedule.audioSequence() == 1 && schedule.nextAudioSendUs() == 1000,
        "capture time can skip a gap independently of packet sequence and wall pacing");
    expect(!schedule.setAudioSampleTime(0) &&
        !schedule.setAudioSampleTime((std::numeric_limits<std::uint64_t>::max)()) && schedule.sampleTime() == 960000,
        "capture schedule rejects rewinds and packet-end overflow without mutation");
    schedule.commitAudioPacket();
    expect(schedule.sampleTime() == 960064 && schedule.audioSequence() == 2,
        "normal packet commit follows the capture timestamp");

    auto config = peerConfig();
    config.drift_correction = false;
    config.adaptive_playback_cushion = false;
    BufferSink sink;
    jam2::PeerStream stream(config, 0, &sink);
    const std::array<std::uint8_t, 128> payload{};
    auto receive = [&](std::uint32_t sequence, std::uint64_t frame, std::uint64_t now) {
        return stream.receiveAudio({jam2::protocol::PacketType::Audio, 1, sequence, frame, 128, 0}, payload, now);
    };
    expect(receive(1, 0, 1000) == jam2::PeerAudioResult::Accepted, "initial audio establishes its timeline");
    expect(receive(3, 960000, 20001000) == jam2::PeerAudioResult::Accepted && sink.pushed == 64,
        "forward timestamp waits in the bounded reorder queue");
    expect(receive(3, 960000, 20001100) == jam2::PeerAudioResult::Duplicate,
        "accepting forward time does not bypass duplicate protection");
    expect(receive(2, 64, 20001200) == jam2::PeerAudioResult::Accepted && sink.pushed == 192 &&
        stream.stats().missing_audio_frames_inserted == 0 && stream.stats().missing_audio_frames_retired == 960000 - 128 &&
        stream.stats().audio_timeline_rebases == 1 && sink.depth == 64,
        "reordered future audio does not reject its predecessor or generate a huge silence queue");
    expect(receive(4, 0, 20001300) == jam2::PeerAudioResult::StaleSampleTime,
        "large backward timestamps remain rejected");
    expect(receive(5, (std::numeric_limits<std::uint64_t>::max)() - 32, 20001400) == jam2::PeerAudioResult::FutureSampleTime,
        "packet-end arithmetic overflow remains rejected");
    expect(receive(6, (std::numeric_limits<std::uint64_t>::max)() - 128, 20001500) == jam2::PeerAudioResult::FutureSampleTime,
        "an impossible forward timestamp cannot poison the continuing stream's timing baseline");
    constexpr std::uint64_t huge = 3600000000ULL;
    constexpr std::uint64_t resumedAt = huge * 1000000ULL / 48000 + 1000;
    expect(receive(7, huge, resumedAt) == jam2::PeerAudioResult::Accepted && sink.pushed == 256 && sink.depth == 64 &&
        stream.stats().missing_audio_frames_inserted == 0,
        "even a many-hour real gap consumes constant packet work and bounded storage");
    stream.advance(resumedAt + 2999999);
    expect(!stream.stats().audio_suspended, "brief audio absence retains source participation");
    stream.advance(resumedAt + 3000000);
    stream.advance(resumedAt + 9000000);
    expect(stream.stats().audio_suspended && stream.stats().audio_suspensions == 1 && sink.depth == 0,
        "audio inactivity suspends only once and clears the affected source");
    expect(receive(8, huge + 64, resumedAt + 9000100) == jam2::PeerAudioResult::Accepted && !stream.stats().audio_suspended,
        "the suspended source resumes without a new connection");

    BufferSink queuedSink;
    jam2::PeerStream queued(config, 0, &queuedSink);
    expect(queued.receiveAudio({jam2::protocol::PacketType::Audio, 1, 1, 0, 128, 0}, payload, 1000) == jam2::PeerAudioResult::Accepted &&
        queued.receiveAudio({jam2::protocol::PacketType::Audio, 1, 2, 64, 128, 0}, payload, 20001000) == jam2::PeerAudioResult::Accepted &&
        queued.receiveAudio({jam2::protocol::PacketType::Audio, 1, 3, 960000, 128, 0}, payload, 20001100) == jam2::PeerAudioResult::Accepted &&
        queued.nextPlayoutRemoteSampleTime() == 960064 && queuedSink.depth == 64,
        "old queued capture arriving after a stall cannot close the admission window on the following live audio");

    BufferSink staleBaselineSink;
    jam2::PeerStream staleBaseline(config, 0, &staleBaselineSink);
    expect(staleBaseline.receiveAudio({jam2::protocol::PacketType::Audio, 1, 1, 0, 128, 0}, payload, 20000000) == jam2::PeerAudioResult::Accepted,
        "a first packet may contain capture queued before the receiver started");
    expect(staleBaseline.receiveAudio({jam2::protocol::PacketType::Audio, 1, 2, 960000, 128, 0}, payload, 20001000) == jam2::PeerAudioResult::FutureSampleTime &&
        staleBaseline.receiveAudio({jam2::protocol::PacketType::Audio, 1, 3, 960064, 128, 0}, payload, 20002333) == jam2::PeerAudioResult::FutureSampleTime &&
        staleBaseline.receiveAudio({jam2::protocol::PacketType::Audio, 1, 4, 960128, 128, 0}, payload, 20003666) == jam2::PeerAudioResult::Accepted &&
        staleBaseline.stats().sample_time_forward_resyncs == 1 && staleBaseline.nextPlayoutRemoteSampleTime() == 960192 &&
        staleBaselineSink.depth == 64,
        "three coherent live packets recover a stale first-packet baseline without a permanent rejection loop");

    BufferSink outlierSink;
    jam2::PeerStream outlier(config, 0, &outlierSink);
    outlier.receiveAudio({jam2::protocol::PacketType::Audio, 1, 1, 0, 128, 0}, payload, 1000);
    expect(outlier.receiveAudio({jam2::protocol::PacketType::Audio, 1, 2, 960000, 128, 0}, payload, 1100) == jam2::PeerAudioResult::FutureSampleTime &&
        outlier.receiveAudio({jam2::protocol::PacketType::Audio, 1, 3, 128, 128, 0}, payload, 1200) == jam2::PeerAudioResult::Accepted &&
        outlier.receiveAudio({jam2::protocol::PacketType::Audio, 1, 4, 960064, 128, 0}, payload, 1300) == jam2::PeerAudioResult::FutureSampleTime &&
        outlier.receiveAudio({jam2::protocol::PacketType::Audio, 1, 5, 256, 128, 0}, payload, 1400) == jam2::PeerAudioResult::Accepted &&
        outlier.stats().sample_time_forward_resyncs == 0 && outlier.nextPlayoutRemoteSampleTime() == 320,
        "interleaved timestamp outliers cannot combine into a new baseline or strand healthy audio");
}

void testRingMidiAndDownmixBoundaries()
{
    jam2::audio::MonoRingBuffer ring(4);
    expect(ring.available_write() == 4, "empty ring reports its writable capacity");
    const std::array<std::int32_t, 2> frames{10, 20};
    expect(ring.push(frames) == frames.size() && ring.available_write() == 2,
        "ring writable capacity follows pushes");
    ring.set_diagnostics_enabled(true);
    std::array<std::int32_t, 3> output{};
    expect(ring.pop(output) == 2 && output[2] == 0,
        "ring zero-fills a bounded underrun");
    ring.reset();
    const auto resetStats = ring.stats();
    expect(ring.available_read() == 0 && ring.available_write() == 4 &&
            resetStats.underruns == 0 && resetStats.overruns == 0,
        "ring reset restores capacity and clears diagnostics");

    jam2::audio::MonoRingBuffer exactRing(4);
    const std::array<std::int32_t, 2> exactFirst{31, 32};
    expect(exactRing.push(exactFirst) == exactFirst.size(),
        "exact ring fixture queues its partial packet");
    std::array<std::int32_t, 3> exactOutput{7, 8, 9};
    expect(exactRing.pop_exact(exactOutput) == 0 &&
            exactRing.available_read() == exactFirst.size() &&
            exactOutput == std::array<std::int32_t, 3>{7, 8, 9} &&
            exactRing.stats().underruns == 0,
        "exact ring pop preserves partial capture data and caller output");
    const std::array<std::int32_t, 1> exactLast{33};
    expect(exactRing.push(exactLast) == exactLast.size() &&
            exactRing.pop_exact(exactOutput) == exactOutput.size() &&
            exactOutput == std::array<std::int32_t, 3>{31, 32, 33} &&
            exactRing.available_read() == 0,
        "exact ring pop consumes one complete fixed packet in order");

    jam2::midi::EventQueue queue;
    expect(queue.push({1, 0, 0x90, 60, 100, 3}), "MIDI clear fixture enqueues");
    queue.clear();
    jam2::midi::Event event;
    expect(queue.depth() == 0 && !queue.pop(event),
        "MIDI clear atomically discards pending events");

    jam2::audio::SmoothedMonoDownmix downmix;
    downmix.configure(2, 48000.0, 64);
    const std::array<double, 2> peaks{0.5, 0.25};
    for (int block = 0; block < 8; ++block) downmix.beginBlock(peaks);
    expect(downmix.channelCount() == 2 && downmix.effectiveWeight() > 0.0 &&
            downmix.maxGainChangePerBlock() >= 0.0,
        "smoothed downmix publishes configured channel diagnostics");
    expect(jam2::audio::block_downmix_channel_active(0.5, 0.5) &&
            jam2::audio::block_downmix_active_channels(peaks) == 2,
        "offline downmix identifies channels relative to the loudest input");
    expect(jam2::audio::downmix_unit_to_ppm(-1.0) == 0 &&
            jam2::audio::downmix_unit_to_ppm(5.0) == 4000000,
        "downmix diagnostic conversion clamps its public range");
    jam2::audio::StreamControl control;
    jam2::audio::publish_downmix_diagnostics(control, downmix);
    expect(control.input_downmix_selected_channels.load() == 2 &&
            control.input_downmix_transition_count.load() >= 2,
        "downmix diagnostics publish to the callback control surface");
}

void testPreparedAndRecorderBoundaries()
{
    jam2::audio::PreparedTrackSource source(32);
    const int loading = source.claimLoadingSlot();
    expect(loading >= 0 && source.loadingData(loading) != nullptr,
        "prepared source exposes a claimed loading slot");
    source.abandonLoadingSlot(loading);
    const int ready = source.claimLoadingSlot();
    expect(ready == loading && source.publishReady(ready, 16, 48000),
        "abandoned loading slot is immediately reusable");
    source.abandonReadySlot(ready);
    expect(source.claimLoadingSlot() == ready,
        "abandoned ready slot is immediately reusable");
    source.abandonLoadingSlot(-1);
    source.abandonReadySlot(99);

    const std::filesystem::path takePath =
        std::filesystem::temp_directory_path() /
        ("jam2-track-take-boundary-" + std::to_string(jam2::monotonic_us()) + ".wav");
    {
        jam2::audio::TrackTakeRecorder recorder(128);
        const auto stats = recorder.stats();
        expect(!recorder.armed() && !stats.armed && !stats.recording && !stats.finalized &&
                stats.queue_capacity_frames == 4096,
            "track-take recorder stats expose a clean state and minimum queue bound");
        std::string error;
        expect(recorder.arm("boundary-take", takePath, 48000, error) && recorder.armed(),
            "armed track-take recorder publishes callback-side activity");
        expect(recorder.consume_gui_peak_ppm() == 0 && recorder.start_at(100, error), "new take clears GUI envelope");
        std::array<std::int32_t, 64> captured{};
        captured.fill(-1073741824);
        recorder.record(100, captured);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (recorder.snapshot().frames_written < captured.size() && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        expect(recorder.snapshot().frames_written == captured.size() && recorder.consume_gui_peak_ppm() == 500000,
            "writer publishes peaks from the actual captured PCM without a device or GUI");
        expect(recorder.consume_gui_peak_ppm() == 0, "GUI recording peak resets per interval");
        recorder.cancel();
        expect(!recorder.armed(),
            "canceled track-take recorder clears callback-side activity");
    }
    std::error_code removeError;
    (void)std::filesystem::remove(takePath, removeError);
}

void testProtocolPeerAndMixerBoundaries()
{
    jam2::NetworkPacketSchedule packetSchedule(48000, 64, 1000);
    expect(jam2::capture_audio_pacing(32, 64) ==
                jam2::NetworkAudioPacing::CaptureClock &&
            jam2::capture_audio_pacing(64, 64) ==
                jam2::NetworkAudioPacing::CaptureClock &&
            jam2::capture_audio_pacing(128, 64) ==
                jam2::NetworkAudioPacing::CaptureSynchronized &&
            jam2::capture_audio_pacing(0, 64) ==
                jam2::NetworkAudioPacing::CaptureSynchronized,
        "capture-clock pacing is limited to valid callbacks no larger than one packet");
    jam2::NetworkCapturePacketPacer captureClockPacer(
        jam2::NetworkAudioPacing::CaptureClock, 64);
    expect(captureClockPacer.captureClockActive() &&
            captureClockPacer.captureReady(64) &&
            !captureClockPacer.catchupReady(64),
        "one freshly published callback-sized packet may lead its wall deadline");
    captureClockPacer.observePacketSent(64);
    expect(captureClockPacer.packetRequiresSpacing() &&
            !captureClockPacer.captureReady(64) &&
            !captureClockPacer.catchupReady(64),
        "one packet left from an accumulated callback remains wall-clock spaced");
    expect(captureClockPacer.catchupReady(128),
        "capture backlog catches up only while more than one packet remains");
    captureClockPacer.observePacketSent(0);
    expect(!captureClockPacer.packetRequiresSpacing() &&
            captureClockPacer.captureReady(64),
        "draining capture to the live edge re-enables device-clock dispatch");
    jam2::NetworkCapturePacketPacer largeCallbackPacer(
        jam2::NetworkAudioPacing::CaptureSynchronized, 64);
    expect(!largeCallbackPacer.captureClockActive() &&
            !largeCallbackPacer.captureReady(64) &&
            largeCallbackPacer.catchupReady(128),
        "large callbacks retain scheduled anti-burst pacing and bounded catch-up");
    expect(!packetSchedule.audioSendReady(
               999, jam2::NetworkAudioPacing::Scheduled) &&
            !packetSchedule.audioSendReady(
               999, jam2::NetworkAudioPacing::CaptureSynchronized) &&
            packetSchedule.audioSendReady(
               999, jam2::NetworkAudioPacing::CaptureSynchronized, true) &&
            packetSchedule.audioSendReady(
               999, jam2::NetworkAudioPacing::CaptureClock, true) &&
            packetSchedule.audioSendReady(
               1000, jam2::NetworkAudioPacing::Scheduled),
        "capture synchronization overrides only an explicit stale device deadline");
    expect(packetSchedule.audioSendWaitBudgetUs(0, 1000) == 1000 &&
            packetSchedule.audioSendWaitBudgetUs(500, 1000) == 500 &&
            packetSchedule.audioSendWaitBudgetUs(1000, 1000) == 0,
        "network receive wait is bounded by the next audio-send deadline");
    packetSchedule.commitAudioPacket();
    expect(packetSchedule.audioSendWaitBudgetUs(1500, 1000) == 833,
        "fractional packet schedule exposes its exact remaining receive wait");
    packetSchedule.resynchronizeAudioSend(5000);
    expect(packetSchedule.nextAudioSendUs() == 5000,
        "capture synchronization rebases the wall deadline without changing packet ownership");

    for (int value = static_cast<int>(jam2::protocol::ParseError::None);
         value <= static_cast<int>(jam2::protocol::ParseError::AuthenticationFailed);
         ++value) {
        expect(jam2::protocol::parse_error_text(
                   static_cast<jam2::protocol::ParseError>(value)) != nullptr,
            "every packet parse error has diagnostic text");
    }
    const std::uint64_t peerIdentity = 0xfedcba9876543210ULL;
    const auto encodedPeerIdentity = jam2::protocol::encode_peer_identity(peerIdentity);
    expect(jam2::protocol::decode_peer_identity(encodedPeerIdentity) == peerIdentity &&
            !jam2::protocol::decode_peer_identity(
                std::span<const std::uint8_t>(encodedPeerIdentity).first(7)) &&
            !jam2::protocol::decode_peer_identity(
                jam2::protocol::encode_peer_identity(0)),
        "UDP proof identity has a fixed nonzero eight-byte representation");
    jam2::protocol::ReplayWindow replay;
    expect(replay.observe(10) == jam2::protocol::ReplayResult::New,
        "replay window accepts its first sequence");
    replay.reset();
    expect(replay.observe(10) == jam2::protocol::ReplayResult::New,
        "replay reset forgets the previous window");

    BufferSink firstSink;
    BufferSink secondSink;
    const jam2::PeerStreamConfig streamConfig = peerConfig();
    expect(firstSink.acceptsFrames(),
        "default peer playback sink accepts frames");
    jam2::PeerStream first(streamConfig, jam2::monotonic_us(), &firstSink);
    jam2::PeerStream second(streamConfig, jam2::monotonic_us(), &secondSink);
    first = std::move(second);
    expect(first.config().frames_per_packet == 64 &&
            first.effectivePlayoutDelayFrames() == 0,
        "peer-stream move assignment retains immutable tuning");

    jam2::PeerMixerConfig mixerConfig;
    mixerConfig.sample_rate = 48000;
    mixerConfig.frames_per_block = 64;
    mixerConfig.output_max_frames = 1024;
    jam2::PeerMixer firstMixer(mixerConfig, &firstSink);
    jam2::PeerMixer secondMixer(mixerConfig, &secondSink);
    jam2::PeerStreamPlayback* slot = firstMixer.addPeer(44, 256);
    expect(slot != nullptr, "peer mixer creates a bounded peer slot");
    expect(firstMixer.setPeerActive(44, true),
        "peer mixer explicitly activates a new slot before contribution");
    const std::array<std::int32_t, 4> samples{1, 2, 3, 4};
    expect(slot->pushFrames(samples) > 0,
        "peer mixer slot accepts bounded source frames");
    expect(firstMixer.peerStats(44)->unity_resampler_fast_frames == samples.size(),
        "aligned unity peer audio bypasses scalar interpolation exactly");
    slot->setResamplerRatio(1.001);
    expect(slot->pushFrames(samples) > 0 &&
            firstMixer.peerStats(44)->unity_resampler_fast_frames == samples.size(),
        "non-unity peer audio retains the continuity-preserving resampler");
    slot->setResamplerRatio(1.0);
    expect(slot->pushFrames(samples) > 0 &&
            firstMixer.peerStats(44)->unity_resampler_fast_frames == samples.size(),
        "fractional resampler state is not discarded when correction returns to unity");
    slot->requestDropFrames(2);
    expect(firstMixer.setPeerGain(44, 750000) && firstMixer.setPeerMuted(44, true),
        "peer mixer applies per-peer gain and mute controls");
    const auto* peerStats = firstMixer.peerStats(44);
    expect(peerStats != nullptr && peerStats->gain_ppm == 750000 && peerStats->muted,
        "peer mixer diagnostics reflect gain and mute controls");
    secondMixer = std::move(firstMixer);
    expect(secondMixer.peerStats(44) != nullptr,
        "peer-mixer move assignment preserves owned slots");

    BufferSink recoverySink;
    mixerConfig.adaptive_playback_cushion = true;
    mixerConfig.adaptive_target_frames = 128;
    mixerConfig.adaptive_min_frames = 128;
    mixerConfig.adaptive_max_frames = 256;
    jam2::PeerMixer recoveryMixer(mixerConfig, &recoverySink);
    auto* recoverySlot = recoveryMixer.addPeer(55, 256);
    expect(recoveryMixer.setPeerActive(55, true),
        "idle-gated mixer activates its recovery fixture");
    const std::array<std::int32_t, 64> recoveryFrames{};
    expect(recoverySlot->pushFrames(recoveryFrames) == recoveryFrames.size(),
        "idle-gated mixer queues its first complete block");
    recoveryMixer.advance(1000);
    const std::size_t pushedBeforeIdle = recoverySink.pushed;
    recoveryMixer.advance(2000);
    expect(recoverySink.pushed == pushedBeforeIdle,
        "idle mixer advancement does not manufacture output without new work");
    recoverySink.depth = 0;
    recoverySink.underruns = 64;
    recoveryMixer.advance(10000);
    expect(recoverySink.pushed > pushedBeforeIdle &&
            recoveryMixer.stats().deadline_slots > 0 &&
            recoveryMixer.stats().adaptive_raise_events > 0,
        "idle mixer gate still observes asynchronous output underruns and advances recovery");
}

void testInterpolationWorkerRunway()
{
    BufferSink sink;sink.callback=32;
    jam2::PeerMixerConfig config;config.frames_per_block=128;config.sample_rate=48000;
    config.adaptive_playback_cushion=true;config.adaptive_min_frames=config.adaptive_target_frames=64;
    config.adaptive_max_frames=config.output_max_frames=512;
    jam2::PeerMixer mixer(config,&sink);
    std::array<jam2::PeerStreamPlayback*,3> sources{};std::array<std::int32_t,128> block{};block.fill(1000000);
    for (std::size_t i=0;i<sources.size();++i) {
        sources[i]=mixer.addPeer(i+1,2048);mixer.setPeerActive(i+1,true);
        sources[i]->setResamplerRatio(.99998);sources[i]->pushFrames(block);
    }
    mixer.advance(1000);
    expect(sink.depth==128,"four-peer interpolation fixture established one complete output block");
    // A fractional callback consumed 33 input frames. The next network turn
    // can be 96 frames away even though the callback quantum is only 32.
    sink.depth=95;mixer.advance(3000);
    expect(mixer.stats().worker_runway_frames==96,"fixture models the measured ASIO worker runway");
    expect(sink.depth==96 && mixer.stats().lookahead_hold_frames==3,
        "held interpolation neighbours reach the callback before worker runway expires");
    expect(mixer.stats().adaptive_padding_frames==0 && mixer.stats().adaptive_target_frames==64,
        "interpolation runway adds neither silence nor a higher latency target");
    for (auto* source:sources) source->pushFrames(block);
    mixer.advance(4000);
    expect(mixer.stats().output_frames==256,"early interpolation neighbour is not replayed when the next packet arrives");
    BufferSink readySink;readySink.callback=32;jam2::PeerMixer ready(config,&readySink);
    std::array<jam2::PeerStreamPlayback*,3> readySources{};
    for (std::size_t i=0;i<readySources.size();++i) {
        readySources[i]=ready.addPeer(i+1,2048);ready.setPeerActive(i+1,true);
        readySources[i]->setResamplerRatio(.99998);readySources[i]->pushFrames(block);
    }
    ready.advance(1000);readySink.depth=95;
    for (auto* source:readySources) source->pushFrames(std::span(block).first(40));
    ready.advance(3000);
    expect(ready.stats().lookahead_hold_frames==0 && readySink.depth>=96,
        "available real frames cover worker runway without predicting an unnecessary neighbour");
    for (const auto depth : {64U, 96U}) {
        BufferSink coveredSink;
        coveredSink.callback = 32;
        jam2::PeerMixer covered(config, &coveredSink);
        for (std::size_t i = 0; i < sources.size(); ++i) {
            sources[i] = covered.addPeer(i + 1, 2048);
            covered.setPeerActive(i + 1, true);
            sources[i]->setResamplerRatio(.99998);
            sources[i]->pushFrames(block);
        }
        covered.advance(1000);
        coveredSink.depth = depth;
        covered.advance(3000);
        expect(covered.stats().lookahead_hold_frames == 0,
            "early interpolation fallback covers only a one/two-frame shortfall, never an adequate or whole-callback path");
    }
}

void testMinimumTargetCallbackSurplus()
{
    BufferSink sink;
    sink.callback = 32;
    jam2::PeerMixerConfig config;
    config.sample_rate = 48000;
    config.frames_per_block = 128;
    config.adaptive_playback_cushion = true;
    config.adaptive_min_frames = config.adaptive_target_frames = 64;
    config.adaptive_max_frames = config.output_max_frames = 1024;
    config.adaptive_surplus_stable_us = 1000;
    jam2::PeerMixer mixer(config, &sink);
    std::array<jam2::PeerStreamPlayback*, 3> sources{};
    std::array<std::int32_t, 128> block{};
    for (std::size_t i = 0; i < sources.size(); ++i) {
        sources[i] = mixer.addPeer(i + 1, 2048);
        mixer.setPeerActive(i + 1, true);
        sources[i]->pushFrames(block);
    }
    mixer.advance(1000);
    // Model stable real audio at six callback quanta: below two packets, but
    // comfortably above the observed 96-frame worker runway and 64-frame target.
    sink.depth = 192;
    mixer.advance(3000);
    for (auto* source : sources) source->pushFrames(std::span(block).first(64));
    mixer.advance(4000); // Complete the explicit 1000 us stable interval at 192 frames.
    expect(sink.ratio > 1.0,
        "minimum target retires sustained callback surplus below two packet blocks");
    expect(mixer.stats().adaptive_target_frames == 64 && mixer.stats().adaptive_padding_frames == 0,
        "callback surplus release needs neither padding nor a higher target");
    sink.depth = 64;
    mixer.advance(4500);
    expect(sink.ratio == 1.0, "release stops when measured worker runway is no longer covered");

    BufferSink runwaySink;
    runwaySink.callback = 32;
    jam2::PeerMixer guarded(config, &runwaySink);
    for (std::size_t i = 0; i < sources.size(); ++i) {
        sources[i] = guarded.addPeer(i + 1, 2048);
        guarded.setPeerActive(i + 1, true);
        sources[i]->pushFrames(block);
    }
    guarded.advance(1000);
    runwaySink.depth = 96;
    guarded.advance(3000);
    runwaySink.depth = 96;
    for (auto* source : sources) source->pushFrames(std::span(block).first(64));
    guarded.advance(5000);
    expect(guarded.stats().worker_runway_frames == 96 && runwaySink.ratio == 1.0,
        "a stable-surplus interval must cover worker runway plus a callback, not just two callbacks");

    auto smallConfig = config;
    smallConfig.frames_per_block = 64;
    BufferSink changingWorkerSink;
    changingWorkerSink.callback = 32;
    jam2::PeerMixer changingWorker(smallConfig, &changingWorkerSink);
    for (std::size_t i = 0; i < sources.size(); ++i) {
        sources[i] = changingWorker.addPeer(i + 1, 2048);
        changingWorker.setPeerActive(i + 1, true);
        sources[i]->pushFrames(std::span(block).first(64));
    }
    changingWorker.advance(1000);
    changingWorkerSink.depth = 112;
    changingWorker.advance(2000);
    for (auto* source : sources) source->pushFrames(std::span(block).first(64));
    changingWorker.advance(3500);
    expect(changingWorkerSink.ratio == 1.0,
        "two-callback packets retain their original stable-surplus margin as worker timing changes");

    BufferSink nonDivisorSink;
    nonDivisorSink.callback = 96;
    jam2::PeerMixer nonDivisor(config, &nonDivisorSink);
    for (std::size_t i = 0; i < sources.size(); ++i) {
        sources[i] = nonDivisor.addPeer(i + 1, 2048);
        nonDivisor.setPeerActive(i + 1, true);
        sources[i]->pushFrames(block);
    }
    nonDivisor.advance(1000);
    nonDivisorSink.depth = 272;
    nonDivisor.advance(5000);
    for (auto* source : sources) source->pushFrames(block);
    nonDivisor.advance(6000);
    expect(nonDivisorSink.ratio > 1.0,
        "a callback quantum that does not divide the packet cannot raise the original surplus floor");
}

void testShortDeliveryGapQualification()
{
    BufferSink sink;auto config=peerConfig();config.sample_time_playout=false;config.playback_max_frames=0;
    config.drift_correction=false;
    auto invalid=config;invalid.adaptive_delivery_gap_confirmations=0;
    expectThrows([&] {jam2::PeerStream bad(invalid,0,&sink);},"zero gap confirmations rejected");
    invalid=config;invalid.adaptive_delivery_gap_confirmation_window_us=0;
    expectThrows([&] {jam2::PeerStream bad(invalid,0,&sink);},"zero gap observation window rejected");
    jam2::PeerStream stream(config,0,&sink);std::array<std::uint8_t,128> payload{};std::uint32_t sequence=0;
    const auto send=[&](std::uint64_t now) {
        ++sequence;const jam2::protocol::Header header{jam2::protocol::PacketType::Audio,1,sequence,
            std::uint64_t(sequence)*64,std::uint16_t(payload.size()),0};
        expect(stream.receiveAudio(header,payload,now)==jam2::PeerAudioResult::Accepted,"gap fixture packet accepted");
    };
    send(1000);send(5000);send(5001);send(9000);
    expect(sink.deliveryGaps==0,"isolated short gaps do not select additional protection");
    send(9001);send(13000);
    expect(sink.deliveryGaps==1,"repeated short batching is reported after explicit confirmation count");
    send(64000);
    expect(sink.deliveryGaps==2,"a large delivery interruption retains immediate reporting");
    send(2200000);const auto before=sink.deliveryGaps;send(2204000);
    expect(sink.deliveryGaps==before,"expired short-gap evidence cannot qualify an isolated later gap");
}

void testPeerStreamDriftCalibrationRejectsDequeuedBurst()
{
    BufferSink sink;
    jam2::PeerStreamConfig config = peerConfig();
    config.sample_time_playout = false;
    config.playback_max_frames = 0;
    config.stats_warmup_us = 3000000;
    config.drift_smoothing = 1.0;
    config.drift_deadband_ppm = 25;
    config.drift_max_correction_ppm = 500;
    jam2::PeerStream stream(config, 0, &sink);

    std::array<std::uint8_t, 128> payload{};
    auto receive = [&](std::uint32_t sequence, std::uint64_t receiveTimeUs) {
        const jam2::protocol::Header header{
            jam2::protocol::PacketType::Audio,
            1,
            sequence,
            static_cast<std::uint64_t>(sequence) * 64ULL,
            static_cast<std::uint16_t>(payload.size()),
            0,
        };
        expect(stream.receiveAudio(header, payload, receiveTimeUs) ==
                jam2::PeerAudioResult::Accepted,
            "drift calibration accepts each contiguous audio packet");
    };
    auto nominalReceiveTime = [](std::uint32_t sequence) {
        return 1000ULL + static_cast<std::uint64_t>(sequence) * 64ULL *
            1000000ULL / 48000ULL;
    };

    for (std::uint32_t sequence = 0; sequence < 2250; ++sequence) {
        receive(sequence, nominalReceiveTime(sequence));
    }
    // The first post-warmup packet waited 90 ms in the socket queue. The rest
    // of the queued packets are then timestamped within microseconds while the
    // receiver drains them, matching the runtime's bounded UDP receive loop.
    for (std::uint32_t sequence = 2250; sequence < 2318; ++sequence) {
        receive(sequence, 3090000ULL + static_cast<std::uint64_t>(sequence - 2250));
    }
    for (std::uint32_t sequence = 2318; sequence < 6000; ++sequence) {
        receive(sequence, nominalReceiveTime(sequence));
    }

    const auto& stats = stream.stats();
    expect(stats.drift_valid,
        "drift calibration becomes valid after the dequeued burst");
    expect(std::abs(stats.raw_drift_ppm) < 100.0,
        "dequeued startup burst does not become permanent remote clock drift");
    expect(stats.resampler_ratio > 0.9999 && stats.resampler_ratio < 1.0001,
        "dequeued startup burst does not pin peer resampling at its correction limit");
    expect(!stats.drift_baseline_calibrating &&
            stats.drift_baseline_calibration_packets > 68 &&
            stats.drift_baseline_delay_improvement_us > 80000,
        "drift diagnostics expose the bounded baseline calibration and burst delay");

    BufferSink driftingSink;
    config.stats_warmup_us = 0;
    jam2::PeerStream drifting(config, 0, &driftingSink);
    for (std::uint32_t sequence = 0; sequence < 4000; ++sequence) {
        const long double remoteTimeUs =
            static_cast<long double>(sequence) * 64.0L * 1000000.0L / 48000.0L;
        const std::uint64_t receiveTimeUs = 1000ULL +
            static_cast<std::uint64_t>(std::llround(remoteTimeUs / 1.0002L));
        const jam2::protocol::Header header{
            jam2::protocol::PacketType::Audio,
            1,
            sequence,
            static_cast<std::uint64_t>(sequence) * 64ULL,
            static_cast<std::uint16_t>(payload.size()),
            0,
        };
        expect(drifting.receiveAudio(header, payload, receiveTimeUs) ==
                jam2::PeerAudioResult::Accepted,
            "drift calibration accepts genuine clock-drift packets");
    }
    const auto& driftingStats = drifting.stats();
    expect(driftingStats.raw_drift_ppm > 150.0 &&
            driftingStats.raw_drift_ppm < 250.0,
        "baseline calibration preserves genuine positive remote clock drift");
    expect(driftingStats.resampler_ratio > 1.00015 &&
            driftingStats.resampler_ratio < 1.00025,
        "genuine clock drift still drives proportional peer resampling");

    BufferSink recurringBurstSink;
    config.stats_warmup_us = 0;
    config.drift_smoothing = 0.02;
    config.collect_diagnostics = true;
    jam2::PeerStream recurringBursts(config, 0, &recurringBurstSink);
    for (std::uint32_t sequence = 0; sequence < 12000; ++sequence) {
        const std::uint64_t nominal = nominalReceiveTime(sequence);
        const std::uint32_t position = sequence % 750U;
        const std::uint64_t secondStart = nominalReceiveTime(sequence - position);
        const std::uint64_t receiveTimeUs = position < 68U
            ? secondStart + 90000ULL + static_cast<std::uint64_t>(position)
            : nominal;
        const jam2::protocol::Header header{
            jam2::protocol::PacketType::Audio,
            1,
            sequence,
            static_cast<std::uint64_t>(sequence) * 64ULL,
            static_cast<std::uint16_t>(payload.size()),
            0,
        };
        expect(recurringBursts.receiveAudio(header, payload, receiveTimeUs) ==
                jam2::PeerAudioResult::Accepted,
            "drift estimator accepts recurring lossless dequeue bursts");
    }
    const auto& recurringStats = recurringBursts.stats();
    const double recurringAverageRatio = recurringStats.resampler_ratio_samples > 0
        ? recurringStats.resampler_ratio_sum /
            static_cast<double>(recurringStats.resampler_ratio_samples)
        : 0.0;
    expect(std::abs(recurringStats.raw_drift_ppm) < 25.0 &&
            std::abs(recurringStats.drift_ppm) < 25.0,
        "recurring dequeue bursts do not masquerade as clock drift");
    expect(recurringStats.drift_correction_clamped_samples == 0 &&
            recurringAverageRatio > 0.999975 && recurringAverageRatio < 1.000025,
        "recurring dequeue bursts neither clamp nor bias peer resampling");
    expect(recurringStats.resampler_ratio_change_max_ppm_per_second <= 101.0,
        "peer drift correction obeys its bounded ratio slew");
}

void testJitterBufferTracksOccupancyAcrossClockDrift()
{
    constexpr std::uint32_t packetCount = 60000;
    std::array<std::uint8_t, 128> payload{};
    for (const long double clockScale : {1.0005L, 0.9995L}) {
        BufferSink sink;
        jam2::PeerStreamConfig config = peerConfig();
        config.sample_time_playout = false;
        config.playback_max_frames = 0;
        config.jitter_buffer_frames = 512;
        config.jitter_buffer_max_frames = 1024;
        config.stats_warmup_us = 0;
        jam2::PeerStream stream(config, 0, &sink);

        std::uint64_t lastReceiveTime = 0;
        for (std::uint32_t sequence = 0; sequence < packetCount; ++sequence) {
            const long double remoteTimeUs =
                static_cast<long double>(sequence) * 64.0L * 1000000.0L / 48000.0L;
            lastReceiveTime = 1000ULL + static_cast<std::uint64_t>(
                std::llround(remoteTimeUs / clockScale));
            const jam2::protocol::Header header{
                jam2::protocol::PacketType::Audio,
                1,
                sequence,
                static_cast<std::uint64_t>(sequence) * 64ULL,
                static_cast<std::uint16_t>(payload.size()),
                0,
            };
            expect(stream.receiveAudio(header, payload, lastReceiveTime) ==
                    jam2::PeerAudioResult::Accepted,
                "drifting jitter stream accepts ordered audio");
            stream.advance(lastReceiveTime);
        }
        stream.advance(lastReceiveTime + 20000ULL);

        const auto& stats = stream.stats();
        expect(stats.jitter_buffer_forced_releases == 0 &&
                stats.jitter_capacity_drops == 0,
            "clock drift does not drive the jitter queue into forced release or capacity pressure");
        expect(stats.jitter_buffer_depth_max_frames <= 512 &&
                stats.jitter_pending_high_water <= 8,
            "drift-safe jitter scheduling stays within one configured target window");
        expect(stats.jitter_buffer_target_releases > packetCount - 16 &&
                stats.jitter_buffer_released_packets == packetCount,
            "drift-safe jitter scheduling releases the complete ordered stream");
    }
}

void testJitterBufferPreservesOrderAndRebasesDiscontinuities()
{
    auto payloadForMarker = [](std::uint16_t marker) {
        std::array<std::uint8_t, 128> payload{};
        for (std::size_t offset = 0; offset < payload.size(); offset += 2) {
            payload[offset] = static_cast<std::uint8_t>(marker & 0xffU);
            payload[offset + 1] = static_cast<std::uint8_t>(marker >> 8U);
        }
        return payload;
    };
    auto receive = [](jam2::PeerStream& stream,
                      std::uint32_t sequence,
                      std::uint64_t receiveTimeUs,
                      std::span<const std::uint8_t> payload) {
        const jam2::protocol::Header header{
            jam2::protocol::PacketType::Audio,
            1,
            sequence,
            static_cast<std::uint64_t>(sequence) * 64ULL,
            static_cast<std::uint16_t>(payload.size()),
            0,
        };
        return stream.receiveAudio(header, payload, receiveTimeUs);
    };

    jam2::PeerStreamConfig config = peerConfig();
    config.sample_time_playout = false;
    config.playback_max_frames = 0;
    config.jitter_buffer_frames = 256;
    config.jitter_buffer_max_frames = 512;
    config.stats_warmup_us = 0;

    CollectingSink orderedSink;
    jam2::PeerStream ordered(config, 0, &orderedSink);
    const auto first = payloadForMarker(1);
    const auto second = payloadForMarker(2);
    const auto third = payloadForMarker(3);
    const auto fourth = payloadForMarker(4);
    expect(receive(ordered, 0, 1000, first) == jam2::PeerAudioResult::Accepted &&
            receive(ordered, 2, 2000, third) == jam2::PeerAudioResult::Accepted &&
            receive(ordered, 1, 3000, second) == jam2::PeerAudioResult::Accepted &&
            receive(ordered, 3, 4000, fourth) == jam2::PeerAudioResult::Accepted,
        "jitter buffer accepts bounded packet reordering");
    ordered.advance(10000);

    const auto& orderedStats = ordered.stats();
    expect(orderedSink.samples.size() == 256 &&
            orderedSink.samples[0] == 65536 &&
            orderedSink.samples[64] == 131072 &&
            orderedSink.samples[128] == 196608 &&
            orderedSink.samples[192] == 262144,
        "jitter buffer releases reordered packets in sequence order");
    expect(orderedStats.jitter_buffer_target_releases == 1 &&
            orderedStats.jitter_buffer_timeout_releases == 3 &&
            orderedStats.jitter_buffer_queued_packets == 4 &&
            orderedStats.jitter_buffer_released_packets == 4 &&
            orderedStats.reordered_recovered == 1,
        "bounded packet handoff preserves reordered target-depth and residence-time releases");

    CollectingSink discontinuitySink;
    config.jitter_buffer_frames = 512;
    config.jitter_buffer_max_frames = 1024;
    jam2::PeerStream discontinuity(config, 0, &discontinuitySink);
    expect(receive(discontinuity, 0, 1000, first) == jam2::PeerAudioResult::Accepted &&
            receive(discontinuity, 1, 2000, second) == jam2::PeerAudioResult::Accepted,
        "jitter discontinuity fixture queues its original stream");
    expect(receive(discontinuity, 1000, 3000, third) ==
                jam2::PeerAudioResult::ForwardGapRejected &&
            receive(discontinuity, 1001, 4000, third) ==
                jam2::PeerAudioResult::ForwardGapRejected &&
            receive(discontinuity, 1002, 5000, fourth) ==
                jam2::PeerAudioResult::Accepted,
        "jitter buffer confirms a large forward discontinuity before rebasing");
    discontinuity.advance(20000);

    const auto& discontinuityStats = discontinuity.stats();
    expect(discontinuityStats.forward_gap_resyncs == 1 &&
            discontinuityStats.jitter_buffer_rebases == 1 &&
            discontinuityStats.jitter_buffer_dropped_packets == 2 &&
            discontinuityStats.jitter_buffer_dropped_frames == 128,
        "jitter rebase discards only packets from the obsolete sequence timeline");
    expect(discontinuitySink.samples.size() == 64 &&
            discontinuitySink.samples.front() == 262144,
        "jitter rebase releases only the confirmed replacement timeline");
}

void testUdpStunAndSessionBoundaries()
{
    jam2::NetworkRuntime networkRuntime;

    jam2::UdpSocket movedFrom;
    jam2::UdpSocket movedTo;
    movedTo = std::move(movedFrom);
    movedTo.bind({"127.0.0.1", 0});
    movedTo.set_send_buffer_size(65536);
    movedTo.set_recv_buffer_size(65536);
    expect(movedTo.send_buffer_size() > 0 && movedTo.recv_buffer_size() > 0,
        "UDP socket applies and reports positive buffer sizes");
    expectThrows([&] { movedTo.set_send_buffer_size(0); },
        "UDP socket rejects a zero send buffer");
    expectThrows([&] { movedTo.set_recv_buffer_size(-1); },
        "UDP socket rejects a negative receive buffer");
    const std::array<std::uint8_t, 1> invalidPacket{0};
    const auto invalidSend = movedFrom.send_to({}, invalidPacket);
    expect(invalidSend.outcome == jam2::UdpSendOutcome::Fatal,
        "moved-from UDP send reports a classified fatal socket error");

    jam2::RealtimeWakeSignal captureReadyWake;
    jam2::audio::MonoRingBuffer captureReadyRing(8);
    jam2::audio::StreamControl captureReadyControl;
    captureReadyControl.network_capture_wake_signal.store(
        &captureReadyWake, std::memory_order_relaxed);
    captureReadyControl.network_capture_wake_frames.store(
        4, std::memory_order_relaxed);
    captureReadyControl.network_capture_requested_enabled.store(
        true, std::memory_order_relaxed);
    captureReadyControl.network_capture_generation_requested.store(
        1, std::memory_order_relaxed);
    expect(jam2::audio::prepare_network_capture_callback(
               captureReadyControl, captureReadyRing, 0),
        "capture-ready fixture enables its callback attachment");
    const std::array<std::int32_t, 2> firstCaptureFrames{1, 2};
    const std::array<std::int32_t, 2> secondCaptureFrames{3, 4};
    const std::array<std::int32_t, 4> dormantCaptureFrames{1, 2, 3, 4};
    (void)jam2::audio::push_network_capture_callback(
        captureReadyControl, captureReadyRing, dormantCaptureFrames, 50);
    expect(captureReadyWake.signalCount() == 0,
        "complete capture packet stays dormant when the network worker has not requested a wake");
    (void)captureReadyRing.discard_all();
    captureReadyWake.requestWake();
    (void)jam2::audio::push_network_capture_callback(
        captureReadyControl, captureReadyRing, firstCaptureFrames, 100);
    expect(captureReadyWake.signalCount() == 0,
        "capture callback does not wake before a complete packet is ready");
    (void)jam2::audio::push_network_capture_callback(
        captureReadyControl, captureReadyRing, secondCaptureFrames, 200);
    const auto wakeWaitStarted = std::chrono::steady_clock::now();
    std::array<std::uint8_t, 8> wakeBuffer{};
    const auto wakeDatagram = movedTo.recv_from_for(
        wakeBuffer, 250000, &captureReadyWake);
    const auto wakeWaitElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - wakeWaitStarted);
    expect(!wakeDatagram && wakeWaitElapsed < std::chrono::milliseconds(50) &&
            captureReadyWake.signalCount() == 1 &&
            captureReadyWake.consumptionCount() == 1 &&
            captureReadyWake.lastSignalTimeUs() == 200,
        "complete capture packet wakes an otherwise idle UDP receive immediately");

    jam2::UdpSocket simultaneousWakeSender;
    simultaneousWakeSender.bind({"127.0.0.1", 0});
    const auto simultaneousWakeTarget =
        jam2::resolve_udp_endpoint(movedTo.local_endpoint());
    const std::array<std::uint8_t, 1> simultaneousWakePacket{9};
    expect(simultaneousWakeSender.send_to(
               simultaneousWakeTarget, simultaneousWakePacket).outcome ==
               jam2::UdpSendOutcome::Sent,
        "simultaneous UDP/capture-wake fixture queues its datagram");
    const std::array<const jam2::UdpSocket*, 1> wakeSockets{&movedTo};
    jam2::UdpSocket::waitForDatagrams(wakeSockets, 250000, nullptr);
    captureReadyWake.signal(300);
    const auto simultaneousWakeDatagram = movedTo.recv_from_for(
        wakeBuffer, 250000, &captureReadyWake);
    expect(simultaneousWakeDatagram && simultaneousWakeDatagram->size == 1 &&
            wakeBuffer[0] == 9 && captureReadyWake.signalCount() == 2 &&
            captureReadyWake.consumptionCount() == 2,
        "UDP readiness consumes a simultaneous capture notification without losing the datagram");
    captureReadyWake.cancelWakeRequest();

    jam2::UdpSocket duplicateBind;
    expectThrows([&] { duplicateBind.bind(movedTo.local_endpoint()); },
        "UDP bind collision reports its platform socket error");

    jam2::UdpSocket burstSender;
    burstSender.bind({"127.0.0.1", 0});
    const auto burstTarget = jam2::resolve_udp_endpoint(movedTo.local_endpoint());
    const std::array<std::uint8_t, 1> burstOne{1};
    const std::array<std::uint8_t, 1> burstTwo{2};
    const std::array<std::uint8_t, 1> burstThree{3};
    expect(burstSender.send_to(burstTarget, burstOne).outcome ==
                jam2::UdpSendOutcome::Sent &&
            burstSender.send_to(burstTarget, burstTwo).outcome ==
                jam2::UdpSendOutcome::Sent &&
            burstSender.send_to(burstTarget, burstThree).outcome ==
                jam2::UdpSendOutcome::Sent,
        "nonblocking UDP fixture queues a three-datagram receive burst");
    std::array<std::uint8_t, 8> burstBuffer{};
    const auto burstFirst = movedTo.recv_from_for(burstBuffer, 500000);
    const bool firstMatches = burstFirst && burstFirst->size == 1 &&
        burstBuffer[0] == 1;
    jam2::UdpSocket::waitForDatagrams(wakeSockets, 250000, nullptr);
    const auto burstSecond = movedTo.recv_from_for(burstBuffer, 0);
    const bool secondMatches = burstSecond && burstSecond->size == 1 &&
        burstBuffer[0] == 2;
    jam2::UdpSocket::waitForDatagrams(wakeSockets, 250000, nullptr);
    const auto burstThird = movedTo.recv_from_for(burstBuffer, 0);
    const bool thirdMatches = burstThird && burstThird->size == 1 &&
        burstBuffer[0] == 3;
    const auto burstEmpty = movedTo.recv_from_for(burstBuffer, 0);
    expect(firstMatches && secondMatches && thirdMatches && !burstEmpty,
        "zero-timeout UDP drains queued datagrams in order and stops at would-block");

    const auto request = jam2::stun::make_binding_request();
    expect(request.bytes.size() == 20,
        "STUN binding request uses the fixed RFC header shape");
    const auto directResponse = stunResponse(
        request.transaction_id, 0xcb007109U, 54321);
    const auto directEndpoint = jam2::stun::parse_binding_response(
        directResponse, request.transaction_id);
    expect(directEndpoint.host == "203.0.113.9" && directEndpoint.port == 54321,
        "STUN parser decodes XOR-mapped IPv4 and port");
    expectThrows([&] {
        std::array<std::uint8_t, 4> shortPacket{};
        (void)jam2::stun::parse_binding_response(shortPacket, request.transaction_id);
    }, "STUN parser rejects a short response");

    jam2::UdpSocket stunServer;
    stunServer.bind({"127.0.0.1", 0});
    std::exception_ptr serverFailure;
    std::thread serverThread([&] {
        try {
            std::array<std::uint8_t, 128> buffer{};
            const auto received = stunServer.recv_from(buffer, 1000);
            if (!received || received->size != 20) {
                throw std::runtime_error("fake STUN server did not receive a fixed request");
            }
            std::array<std::uint8_t, 12> transaction{};
            std::copy_n(buffer.begin() + 8, transaction.size(), transaction.begin());
            const auto response = stunResponse(transaction, 0xc6336407U, 45678);
            const auto sent = stunServer.send_to(received->endpoint, response);
            if (sent.outcome != jam2::UdpSendOutcome::Sent) {
                throw std::runtime_error("fake STUN server could not send its response");
            }
        } catch (...) {
            serverFailure = std::current_exception();
        }
    });
    jam2::UdpSocket stunClient;
    stunClient.bind({"127.0.0.1", 0});
    jam2::Endpoint discovered;
    try {
        testAudioTimelineRecoveryBoundaries();
        discovered = jam2::stun::discover_public_endpoint(
            stunClient, stunServer.local_endpoint(), 500, 1);
    } catch (...) {
        serverThread.join();
        throw;
    }
    serverThread.join();
    if (serverFailure) std::rethrow_exception(serverFailure);
    expect(discovered.host == "198.51.100.7" && discovered.port == 45678,
        "STUN discovery accepts a matching local server response");
    expectThrows([&] {
        (void)jam2::stun::discover_public_endpoint(
            stunClient, stunServer.local_endpoint(), 0, 1);
    }, "STUN discovery rejects an invalid timeout");

    BufferSink outputSink;
    jam2::UdpSocket receiverOne;
    receiverOne.bind({"127.0.0.1", 0});
    jam2::UdpSocket sender;
    sender.bind({"127.0.0.1", 0});
    jam2::SessionInfo sessionInfo;
    sessionInfo.session_id = 0x1122334455667788ULL;
    sessionInfo.key.fill(0x5aU);
    jam2::NetworkSessionContract contract;
    contract.audio_format = jam2::NetworkAudioFormat::Pcm16Mono;
    contract.frames_per_packet = 64;
    const jam2::NetworkPeerDescriptor remote{
        jam2::PeerId{2},
        jam2::resolve_udp_endpoint(receiverOne.local_endpoint()),
        jam2::PeerEndpointState::Active,
    };
    jam2::PeerStreamConfig fixedTargetConfig = peerConfig();
    fixedTargetConfig.sample_time_playout = false;
    fixedTargetConfig.playout_delay_frames = 128;
    fixedTargetConfig.playback_max_frames = 1536;
    fixedTargetConfig.playback_queue_capacity_frames = 4096;
    fixedTargetConfig.adaptive_playback_cushion = false;
    fixedTargetConfig.adaptive_playback_target_frames = 0;
    fixedTargetConfig.adaptive_playback_min_frames = 0;
    fixedTargetConfig.adaptive_playback_max_frames = 0;
    jam2::NetworkSession networkSession(
        std::move(sender), sessionInfo, contract,
        jam2::SessionBootstrapRole::Creator, jam2::PeerId{1}, remote,
        fixedTargetConfig, &outputSink);
    expect(networkSession.sessionId() == sessionInfo.session_id &&
            networkSession.activePeerCount() == 1 &&
            networkSession.remotePeer().peer_id == jam2::PeerId{2} &&
            networkSession.recognizesEndpoint(remote.endpoint),
        "network session exposes its fixed identity and active endpoint");
    expect(networkSession.setPeerGain({2}, 700000) &&
            networkSession.setPeerMuted({2}, true),
        "network session applies peer gain and mute through its mixer");
    auto snapshot = networkSession.snapshot();
    expect(snapshot.peers.size() == 1 && snapshot.peers[0].has_mix_stats &&
            snapshot.peers[0].mix.gain_ppm == 700000 &&
            snapshot.peers[0].mix.muted,
        "network session snapshot publishes exact peer mixer state");
    const auto accessById = networkSession.accessPeer(jam2::PeerId{2});
    const auto accessByEndpoint = networkSession.accessPeer(remote.endpoint);
    expect(accessById && accessByEndpoint &&
            accessById.descriptor == accessByEndpoint.descriptor &&
            accessById.stream == accessByEndpoint.stream &&
            accessById.descriptor->peer_id == jam2::PeerId{2},
        "network session resolves one typed peer view by identity or endpoint");

    const std::array<std::uint8_t, 128> fixedBurstPayload{};
    bool fixedBurstAccepted = true;
    for (std::uint32_t sequence = 0; sequence < 38; ++sequence) {
        const jam2::protocol::Header header{
            jam2::protocol::PacketType::Audio,
            1,
            sequence,
            static_cast<std::uint64_t>(sequence) * 64ULL,
            static_cast<std::uint16_t>(fixedBurstPayload.size()),
            0,
        };
        fixedBurstAccepted = fixedBurstAccepted &&
            networkSession.peerStream({2}).receiveAudio(
                header,
                fixedBurstPayload,
                1000ULL + static_cast<std::uint64_t>(sequence) * 1333ULL) ==
                jam2::PeerAudioResult::Accepted;
    }
    networkSession.advance(52000);
    const auto* fixedMix = networkSession.peerMixStats({2});
    expect(fixedBurstAccepted && fixedMix != nullptr &&
            !networkSession.mixStats().adaptive_playback_cushion_enabled &&
            networkSession.mixStats().adaptive_target_frames == 0 &&
            outputSink.depth + fixedMix->queue_depth_frames <= 192,
        "network session wires adaptive-off playout delay into the fixed mixer target");

    const std::size_t packetSize = networkSession.send(
        jam2::protocol::PacketType::Ping, 1, 99, {});
    std::array<std::uint8_t, jam2::protocol::kMaxDatagramSize> packet{};
    const auto receivedOne = receiverOne.recv_from(packet, 500);
    expect(packetSize == jam2::protocol::kHeaderSize && receivedOne &&
            receivedOne->size == packetSize &&
            networkSession.parse(std::span<const std::uint8_t>(
                packet.data(), receivedOne ? receivedOne->size : 0)),
        "network session sends and authenticates a fixed-shape ping");
    const std::array<std::uint8_t, 128> audioPayload{};
    const std::size_t audioPacketSize = networkSession.send(
        jam2::protocol::PacketType::Audio, 2, 0, audioPayload);
    const auto receivedAudio = receiverOne.recv_from(packet, 500);
    const auto* categorizedSend = networkSession.peerSendStats({2});
    expect(receivedAudio && receivedAudio->size == audioPacketSize &&
            categorizedSend != nullptr && categorizedSend->sent_packets == 2 &&
            categorizedSend->audio_sent_packets == 1 &&
            categorizedSend->audio_sent_bytes == audioPacketSize,
        "network send ownership counts audio without per-packet runtime peer rescans");

    jam2::UdpSocket receiverTwo;
    receiverTwo.bind({"127.0.0.1", 0});
    const auto replacementEndpoint = jam2::resolve_udp_endpoint(
        receiverTwo.local_endpoint());
    expect(networkSession.updatePeerEndpoint(
               {2}, replacementEndpoint, jam2::PeerEndpointState::Probing) &&
            networkSession.activePeerCount() == 0 &&
            networkSession.recognizesEndpoint(replacementEndpoint) &&
            !networkSession.acceptsEndpoint(replacementEndpoint) &&
            networkSession.peerMixStats({2}) != nullptr &&
            networkSession.peerMixStats({2})->gain_ppm == 700000 &&
            networkSession.peerMixStats({2})->muted,
        "network endpoint replacement resets the stream without losing peer mix controls");
    expect(networkSession.setPeerEndpointState({2}, jam2::PeerEndpointState::Active) &&
            networkSession.activePeerCount() == 1,
        "network endpoint promotion restores active fan-out");
    const std::size_t replacementPacketSize = networkSession.send(
        jam2::protocol::PacketType::Ping, 2, 100, {});
    const auto receivedTwo = receiverTwo.recv_from(packet, 500);
    expect(replacementPacketSize == jam2::protocol::kHeaderSize && receivedTwo &&
            receivedTwo->size == replacementPacketSize &&
            !receiverOne.recv_from(packet, 0),
        "network endpoint replacement sends only to the promoted endpoint");

    jam2::UdpSocket receiverThree;
    receiverThree.bind({"127.0.0.1", 0});
    const auto reboundEndpoint = jam2::resolve_udp_endpoint(
        receiverThree.local_endpoint());
    const auto* streamBeforeRebind = &networkSession.peerStream({2});
    expect(networkSession.rebindPeerEndpoint(
               {2}, reboundEndpoint, jam2::PeerEndpointState::Probing) &&
            &networkSession.peerStream({2}) == streamBeforeRebind &&
            networkSession.recognizesEndpoint(reboundEndpoint) &&
            !networkSession.recognizesEndpoint(replacementEndpoint) &&
            networkSession.peerMixStats({2}) != nullptr &&
            networkSession.peerMixStats({2})->gain_ppm == 700000 &&
            networkSession.peerMixStats({2})->muted,
        "authenticated endpoint rebinding preserves the peer stream and mix controls");
    expect(networkSession.setPeerEndpointState({2}, jam2::PeerEndpointState::Active),
        "authenticated endpoint rebinding can promote the preserved stream");
    const std::size_t reboundPacketSize = networkSession.send(
        jam2::protocol::PacketType::Ping, 3, 101, {});
    const auto receivedThree = receiverThree.recv_from(packet, 500);
    expect(reboundPacketSize == jam2::protocol::kHeaderSize && receivedThree &&
            receivedThree->size == reboundPacketSize &&
            !receiverTwo.recv_from(packet, 0),
        "authenticated endpoint rebinding sends only to the newly observed endpoint");

    jam2::UdpSocket placeholderSocket;
    placeholderSocket.bind({"127.0.0.1", 0});
    const jam2::NetworkPeerDescriptor placeholderPeer{
        jam2::PeerId{10}, remote.endpoint, jam2::PeerEndpointState::Active};
    jam2::NetworkSession owner(
        std::move(placeholderSocket), sessionInfo, contract,
        jam2::SessionBootstrapRole::Joiner, jam2::PeerId{9}, placeholderPeer,
        peerConfig(), &outputSink);
    owner = std::move(networkSession);
    expect(owner.sessionId() == sessionInfo.session_id && owner.peerCount() == 1,
        "network-session move assignment preserves the owned session");
    owner.close();
    expect(owner.bootstrapState() == jam2::SessionBootstrapState::Closed &&
            !owner.recognizesEndpoint(reboundEndpoint),
        "network session close rejects every former endpoint");
    expectThrows([&] {
        (void)owner.send(jam2::protocol::PacketType::Ping, 2, 100, {});
    }, "closed network session rejects sends");
}

void testSmallDiagnosticBoundaries()
{
    jam2::SessionAuthority authority(7, 7, 9);
    expect(authority.localPeerId() == 7,
        "session authority exposes its local peer identity");
    expect(!jam2::tuning_profile_names().empty(),
        "tuning profile diagnostics enumerate maintained profiles");
    const jam2::JoinProfile* fast = jam2::find_join_profile("fast");
    const jam2::CreateProfile* fast_create = jam2::find_create_profile("fast");
    expect(fast != nullptr && fast_create != nullptr && fast_create->local == fast &&
            fast_create->sample_rate == 48000 && fast_create->frame_size == 64 &&
            fast->audio_buffer_size == 32 && fast->playback_prefill_frames == 64 &&
            fast->drift_deadband_ppm == 0 &&
            fast->playback_max_frames == 1024 &&
            fast->playout_delay_frames == 64 && fast->jitter_buffer_frames == 64 &&
            fast->jitter_buffer_max_frames == 512 &&
            fast->adaptive_playback_target_frames == 64 &&
            fast->adaptive_playback_min_frames == 64 &&
            fast->adaptive_playback_max_frames == 512,
        "fast create and join profiles preserve the 64-frame floor, 512-frame adaptive bound, and 1024-frame safety ceiling");
    for (const auto& profile : jam2::join_profiles()) {
        expect(profile.drift_correction && profile.drift_deadband_ppm == 0,
            "every maintained profile corrects small clock differences without deadband");
    }
    const auto* standard = jam2::find_join_profile("standard");
    const auto* standardCreate = jam2::find_create_profile("standard");
    expect(standard && standardCreate && standardCreate->local == standard &&
            standard->label == "Standard" && standardCreate->frame_size == 128 &&
            standard->audio_buffer_size == 64 && standard->playback_prefill_frames == 128 &&
            standard->playback_ring_frames == 16384 && standard->playback_max_frames == 8192 &&
            standard->playout_delay_frames == 128 && standard->jitter_buffer_frames == 128 &&
            standard->jitter_buffer_max_frames == 3072 && standard->adaptive_playback_target_frames == 128 &&
            standard->adaptive_playback_min_frames == 128 && standard->adaptive_playback_max_frames == 8192,
        "Standard exposes the tested low floor and adaptive/playback headroom");
    expect(&jam2::default_join_profile() == standard && &jam2::default_create_profile() == standardCreate &&
            jam2::find_join_profile("moderate") == standard && jam2::find_create_profile("moderate") == standardCreate &&
            jam2::tuning_profile_names() == "fast, standard, safe",
        "Standard is the public default and Moderate is a compatibility alias only");

}

void testQ31NetworkAudioConversion()
{
    constexpr auto minimum = (std::numeric_limits<std::int32_t>::min)();
    constexpr auto maximum = (std::numeric_limits<std::int32_t>::max)();
    const std::array<std::int32_t, 9> q31{
        minimum, -65537, -65536, -1, 0, 1, 65535, 65536, maximum,
    };
    std::array<std::int32_t, q31.size()> signed24{};
    for (std::size_t i = 0; i < q31.size(); ++i) {
        signed24[i] = q31[i] / 256;
    }
    for (const auto format : {
             jam2::NetworkAudioFormat::Pcm16Mono,
             jam2::NetworkAudioFormat::Pcm24Mono}) {
        const std::size_t bytes = jam2::protocol::audio_payload_size(format, q31.size());
        std::vector<std::uint8_t> legacy(bytes);
        std::vector<std::uint8_t> direct(bytes);
        expect(jam2::protocol::pack_audio_into(format, signed24, legacy) &&
                jam2::protocol::pack_audio_q31_into(format, q31, direct) &&
                direct == legacy,
            "direct Q31 network packing preserves the exact PCM wire bytes");

        std::array<std::int32_t, q31.size()> legacyDecoded{};
        std::array<std::int32_t, q31.size()> directDecoded{};
        expect(jam2::protocol::unpack_audio_into(format, legacy, legacyDecoded) &&
                jam2::protocol::unpack_audio_q31_into(format, legacy, directDecoded),
            "direct Q31 network unpacking accepts the maintained PCM formats");
        for (std::int32_t& sample : legacyDecoded) {
            sample *= 256;
        }
        expect(directDecoded == legacyDecoded,
            "direct Q31 network unpacking preserves the exact mixer samples");
    }

    std::array<std::uint8_t, 1> invalidBytes{};
    std::array<std::int32_t, 1> invalidOutput{};
    expect(!jam2::protocol::pack_audio_q31_into(
               jam2::NetworkAudioFormat::Pcm24Mono, q31, invalidBytes) &&
            !jam2::protocol::unpack_audio_q31_into(
                jam2::NetworkAudioFormat::Pcm24Mono, invalidBytes, invalidOutput),
        "direct Q31 conversion rejects mismatched fixed-shape buffers");
}

void testLiveLoopOverdub() {
    jam2::audio::LiveLoopOverdub loop;
    std::string error;
    expect(!loop.configure(1, 48000, 0, 1, 1000000, error), "overdub rejects sub-10ms loop");
    expect(!loop.configure(480, 48000, 400, 900, 1000000, error), "overdub rejects window longer than loop");
    expect(loop.configure(480, 48000, 0, 480, 1000000, error), "overdub allocates bounded loop");
    loop.publish_stats();
    expect(loop.frames() == 480 && loop.enabled(), "overdub storage exposed in stats");
    loop.start_at(100);
    std::array<std::int32_t, 480> in;
    in.fill(1000 * 65536);
    std::array<std::int32_t, 480> out{};
    loop.capture(100, in);
    loop.mix(100, out);
    expect(out[0] == 0 && out[479] == 0, "first pass excludes its own live input");
    loop.mix(580, out);
    expect(out[0] == 1000 * 65536 && out[479] == 1000 * 65536, "next loop hears first completed layer");
    in.fill(2000 * 65536);
    loop.capture(580, in);
    loop.capture(580, in);
    out.fill(0);
    loop.mix(580, out);
    expect(out[0] == 1000 * 65536, "capture ahead of render excludes current pass and duplicate callback");
    out.fill(0);
    loop.mix(1060, out);
    expect(out[0] == 3000 * 65536, "completed passes sum exactly once");
    loop.end_monitor_at(1200);
    out.fill(0);
    loop.mix(1060, out);
    expect(out[139] == 3000 * 65536 && out[140] == 0,
           "prepared mix handoff ends monitor at exact scheduled frame");
    loop.clear();
    out.fill(0);
    loop.mix(1060, out);
    expect(out[0] == 0 && !loop.enabled(), "cancellation silences live monitor");
    expect(loop.configure(480, 48000, 400, 560, 1000000, error), "wrapped punch gate accepted");
    loop.start_at(0);
    in.fill(-1000 * 65536);
    loop.capture(0, in);
    out.fill(0);
    loop.mix(480, out);
    expect(out[0] == -1000 * 65536 && out[79] == -1000 * 65536 && out[80] == 0 && out[399] == 0 &&
               out[400] == -1000 * 65536,
           "wrapped gate monitors only captured punch samples");
    for (const auto sample : {2147418112, -2147483647}) {
        expect(loop.configure(480, 48000, 0, 480, 16000000, error), "high gain overdub configures");
        loop.start_at(0);
        const std::array<std::int32_t, 1> input{sample};
        for (std::uint64_t pass = 0; pass < 70000; ++pass)
            loop.capture(pass * 480, input);
        std::array<std::int32_t, 1> clipped{};
        loop.mix(70000 * 480, clipped);
        expect(clipped[0] == (sample > 0 ? (std::numeric_limits<std::int32_t>::max)()
                                         : (std::numeric_limits<std::int32_t>::min)()),
               "long high gain overdub saturates safely across pass-tag wrap");
    }
    std::atomic<bool> done = false;
    std::thread callback([&] {
        std::array<std::int32_t, 64> samples{};
        while (!done.load())
            loop.mix(480, samples);
    });
    expect(loop.configure(960, 48000, 0, 960, 1000000, error),
           "control thread safely replaces buffer while render callback runs");
    done.store(true);
    callback.join();
    expect(loop.configure(0, 48000, 0, 0, 1000000, error) && !loop.enabled(),
           "ordinary take releases overdub storage");
}

} // namespace

int main()
{
    try {
        testRingMidiAndDownmixBoundaries();
        testPreparedAndRecorderBoundaries();
        testLiveLoopOverdub();
        testProtocolPeerAndMixerBoundaries();
        testPeerStreamDriftCalibrationRejectsDequeuedBurst();
        testShortDeliveryGapQualification();
        testInterpolationWorkerRunway();
        testMinimumTargetCallbackSurplus();
        testJitterBufferTracksOccupancyAcrossClockDrift();
        testJitterBufferPreservesOrderAndRebasesDiscontinuities();
        testUdpStunAndSessionBoundaries();
        testQ31NetworkAudioConversion();
        testSmallDiagnosticBoundaries();
    } catch (const std::exception& exception) {
        ++failures;
        std::cerr << "FAIL: unexpected core-boundary exception: "
                  << exception.what() << '\n';
    }

    if (failures != 0) {
        std::cerr << failures << " core-boundary checks failed\n";
        return 1;
    }
    std::cout << "core boundary checks passed\n";
    return 0;
}
