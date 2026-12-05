#include "ReceivedTransportRecovery.hpp"
#include "session_authority.hpp"
#include "transport_timing.hpp"
#include <iostream>

int main() {
    using Recovery = jam2::cli::ReceivedTransportRecovery;
    using Action = jam2::EngineTransportAction;
    int failures = 0;
    const auto expect = [&](bool ok, const char *message) {
        if (!ok) {
            ++failures;
            std::cerr << "FAIL: " << message << '\n';
        }
    };
    const auto plain = jam2::cli::encode_transport_intent({Action::TrackRestart, 7, 4, 24000, 12000});
    expect(plain.view().size() == 28 && plain.bytes[0] == 2,
           "zero-position transport retains existing compact packet");
    const auto cue = jam2::cli::encode_transport_intent({Action::TrackRestart, 8, 4, 24000, 12000, 432000});
    const auto decoded = jam2::cli::decode_transport_intent(cue.view());
    expect(cue.view().size() == 36 && decoded && decoded->source_frame == 432000 &&
               decoded->event_counter == 8 && decoded->target_sender_frame == 24000,
           "transport carries exact selected start position in bounded cursor extension");
    expect(!jam2::cli::decode_transport_intent(cue.view().first(35)) &&
               !jam2::cli::decode_transport_intent(plain.view().first(27)),
           "truncated transport cursor is rejected");
    auto invalid = cue;
    invalid.bytes[28] = 0xff;
    invalid.bytes[29] = 0xff;
    invalid.bytes[30] = 0xff;
    invalid.bytes[31] = 0xff;
    expect(!jam2::cli::decode_transport_intent(invalid.view()), "out-of-domain transport source rejected");
    invalid = cue;
    invalid.bytes[1] = 255;
    expect(!jam2::cli::decode_transport_intent(invalid.view()), "invalid cursor transport action rejected");
    const std::array<std::uint8_t, 16> key{};
    jam2::protocol::Header header{jam2::protocol::PacketType::TransportState, 42, 7, 48000, 0, 0};
    const auto packet =
        jam2::protocol::encode_packet(header, cue.view(), key, jam2::NetworkAudioFormat::Pcm24Mono);
    expect(jam2::protocol::parse_packet(packet, key, 42, jam2::NetworkAudioFormat::Pcm24Mono).error ==
               jam2::protocol::ParseError::None,
           "authenticated transport accepts cursor extension");
    Recovery recovery;
    jam2::SessionAuthority authority(4, 1, 1);
    const auto receive = [&](std::uint64_t peer, std::uint32_t event, Action action) {
        if (!authority.acceptTransportEvent(peer, event, 0, false))
            return false;
        recovery.retain({{action, event, 0, 24000, 24000}, peer, 1000, 1000});
        return true;
    };
    expect(receive(1, 1, Action::TrackRestart), "authenticated restart accepted");
    expect(recovery.takeDue(0) != nullptr && recovery.takeDue(1) == nullptr,
           "recovery retries are explicitly bounded to one attempt per 20 ms");
    expect(recovery.takeDue(2000000) != nullptr,
           "the receiver retains a deferred intent beyond the sender's one-second window");
    expect(receive(2, 1, Action::TrackStop), "Stop from a different peer replaces deferred restart");
    expect(!receive(1, 1, Action::TrackRestart) && recovery.pending()->transport.action == Action::TrackStop,
           "retransmitted old restart cannot undo a newer Stop");
    expect(receive(1, 2, Action::TrackRestart) && !receive(1, 1, Action::TrackStop),
           "a new restart replaces Stop while reordered older events are rejected");
    recovery.clear();
    expect(!recovery.pending() && !recovery.takeDue(3000000),
           "local Stop or session/source removal clears pending recovery");
    expect(receive(3, 1, Action::TrackRestart) && recovery.takeDue(3000001),
           "a fresh command can recover immediately after cancellation");
    recovery.clear();
    expect(!receive(3, 1, Action::TrackRestart) && !recovery.pending(),
           "completed commands never execute twice");
    return failures == 0 ? 0 : 1;
}
