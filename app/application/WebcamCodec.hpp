#pragma once
#include "WebcamTypes.hpp"
#include <QImage>
#include <memory>
#include <optional>

namespace jam2::video {
class Encoder {
public:
    struct Stats { int minimumQp=0; quint64 rateRetries=0; };
    Encoder();
    ~Encoder();
    std::optional<Frame> encode(const QImage& image, Quality quality, bool forceKeyframe, QString& error);
    Stats stats() const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
class Decoder {
public:
    Decoder();
    ~Decoder();
    QImage decode(const Frame& frame, QString& error);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace jam2::video
