#pragma once

#include "engine.hpp"
#include "protocol.hpp"
#include "runtime_limits.hpp"
#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace jam2::cli {
struct TransportIntent {
    EngineTransportAction action = EngineTransportAction::None;
    std::uint32_t event_counter = 0, grid_revision = 0;
    std::uint64_t target_sender_frame = 0, countdown_start_sender_frame = 0;
    // Prepared audio position at the scheduled start, distinct from the engine clock.
    std::uint64_t source_frame = 0;
};
struct EncodedTransportIntent {
    std::array<std::uint8_t, protocol::kTransportCursorPayloadSize> bytes{};
    std::size_t size = protocol::kTransportStatePayloadSize;
    std::span<const std::uint8_t> view() const noexcept { return {bytes.data(), size}; }
};
inline EncodedTransportIntent encode_transport_intent(const TransportIntent& intent) noexcept {
    EncodedTransportIntent out;
    out.size =
        intent.source_frame ? protocol::kTransportCursorPayloadSize : protocol::kTransportStatePayloadSize;
    out.bytes[0] = intent.source_frame ? 3 : 2;
    out.bytes[1] = static_cast<std::uint8_t>(intent.action);
    const auto put = [&](std::size_t at, std::uint64_t n) {
        for (int i = 0; i < 8; ++i)
            out.bytes[at + i] = static_cast<std::uint8_t>(n >> (i * 8));
    };
    put(4, (static_cast<std::uint64_t>(intent.grid_revision) << 32) | intent.event_counter);
    put(12, intent.target_sender_frame);
    put(20, intent.countdown_start_sender_frame);
    if (intent.source_frame)
        put(28, intent.source_frame);
    return out;
}
inline std::optional<TransportIntent> decode_transport_intent(std::span<const std::uint8_t> bytes) noexcept {
    if (!((bytes.size() == protocol::kTransportStatePayloadSize && bytes[0] == 2) ||
          (bytes.size() == protocol::kTransportCursorPayloadSize && bytes[0] == 3)))
        return std::nullopt;
    const auto action = static_cast<EngineTransportAction>(bytes[1]);
    if (action != EngineTransportAction::TrackRestart && action != EngineTransportAction::TrackStop &&
        action != EngineTransportAction::TrackPlay && action != EngineTransportAction::RecordStart &&
        action != EngineTransportAction::RecordStop)
        return std::nullopt;
    const auto get = [&](std::size_t at) {
        std::uint64_t n = 0;
        for (int i = 0; i < 8; ++i)
            n |= static_cast<std::uint64_t>(bytes[at + i]) << (i * 8);
        return n;
    };
    const auto identity = get(4);
    const auto source = bytes[0] == 3 ? get(28) : 0;
    if (source > 300ULL * limits::kMaximumSampleRate)
        return std::nullopt;
    return TransportIntent{action,
                           static_cast<std::uint32_t>(identity),
                           static_cast<std::uint32_t>(identity >> 32),
                           get(12),
                           get(20),
                           source};
}

// One owned intent per receiver, independent of the sender's retry lifetime.
// The authenticated authority gate must accept an event before retaining it.
class ReceivedTransportRecovery {
public:
    struct Pending {
        TransportIntent transport;
        std::uint64_t peer_id = 0, sender_frame = 0, receiver_frame = 0;
    };
    static constexpr std::uint64_t retry_us = 20000;
    void retain(Pending value) noexcept { pending_ = value; next_retry_us_ = 0; }
    void clear() noexcept { pending_.reset(); next_retry_us_ = 0; }
    const Pending* pending() const noexcept { return pending_ ? &*pending_ : nullptr; }
    const Pending* takeDue(std::uint64_t now) noexcept {
        if (!pending_ || now < next_retry_us_) return nullptr;
        next_retry_us_ = now + retry_us;
        return &*pending_;
    }
private:
    std::optional<Pending> pending_;
    std::uint64_t next_retry_us_ = 0;
};
} // namespace jam2::cli
