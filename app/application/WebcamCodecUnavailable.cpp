#include "WebcamCodec.hpp"
namespace jam2::video {
struct Encoder::Impl {};
struct Decoder::Impl {};
Encoder::Encoder()=default;
Encoder::~Encoder()=default;
Encoder::Stats Encoder::stats() const { return {}; }
Decoder::Decoder()=default;
Decoder::~Decoder()=default;
std::optional<Frame> Encoder::encode(const QImage&,Quality,bool,QString& error) {
    error=QStringLiteral("Webcam H.264 encoding requires Windows or macOS"); return {};
}
QImage Decoder::decode(const Frame&,QString& error) {
    error=QStringLiteral("Webcam H.264 decoding requires Windows or macOS"); return {};
}
} // namespace jam2::video
