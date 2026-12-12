#include "WebcamCodec.hpp"
namespace jam2::video {
struct Encoder::Impl {};
struct Decoder::Impl {};
Encoder::Encoder(Acceleration mode) : preference_(mode) {}
Encoder::~Encoder()=default;
Encoder::Stats Encoder::stats() const { return {}; }
Decoder::Decoder(Acceleration mode) : preference_(mode) {}
bool Decoder::hardware() const { return false; }
Decoder::~Decoder()=default;
std::optional<Frame> Encoder::encode(const QVideoFrame&,Quality,bool,QString& error) {
    error=QStringLiteral("Webcam H.264 encoding requires Windows or macOS"); return {};
}
QVideoFrame Decoder::decode(const Frame&,QString& error) {
    error=QStringLiteral("Webcam H.264 decoding requires Windows or macOS"); return {};
}
} // namespace jam2::video
