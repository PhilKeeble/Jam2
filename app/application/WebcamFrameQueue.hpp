#pragma once

#include "WebcamTypes.hpp"
#include <deque>
#include <optional>
#include <utility>

namespace jam2::video {
// Raw camera pictures may be replaced freely. Encoded H.264 pictures must keep
// their reference chain until decoded. Bound this queue to 200 ms at 30 fps;
// on overflow resume only at an independently decodable keyframe.
class FrameQueue {
public:
    static constexpr std::size_t kCapacity = 6;
    bool push(Frame frame) {
        if ((lastSequence_ && frame.sequence!=lastSequence_+1) || frames_.size()==kCapacity) {
            dropped_+=frames_.size(); frames_.clear(); waitingKeyframe_=true; refresh_=true;
        }
        lastSequence_=frame.sequence;
        if (waitingKeyframe_ && !frame.keyframe) { ++dropped_; refresh_=true; return false; }
        if (frame.keyframe) refresh_=false;
        waitingKeyframe_=false;
        frames_.push_back(std::move(frame));
        return true;
    }
    std::optional<Frame> take() {
        if (frames_.empty()) return {};
        Frame frame=std::move(frames_.front()); frames_.pop_front(); return frame;
    }
    void clear() { frames_.clear(); lastSequence_=0; waitingKeyframe_=true; refresh_=false; }
    bool empty() const { return frames_.empty(); }
    std::size_t size() const { return frames_.size(); }
    quint64 dropped() const { return dropped_; }
    bool takeRefresh() { return std::exchange(refresh_,false); }
private:
    std::deque<Frame> frames_;
    quint64 lastSequence_=0, dropped_=0;
    bool waitingKeyframe_=true, refresh_=false;
};
} // namespace jam2::video
