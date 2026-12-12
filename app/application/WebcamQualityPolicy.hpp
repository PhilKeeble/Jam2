#pragma once
#include "WebcamTypes.hpp"

namespace jam2::video {
// Numeric, observable fallback only. Selecting a quality explicitly resets the maximum.
class QualityPolicy {
public:
    static constexpr qint64 kConstrainedMs=5000, kDecisionIntervalMs=10000;
    void select(Quality maximum,qint64 now) { maximum_=effective_=maximum; badSince_=-1; lastChange_=now; }
    bool observe(bool constrained,qint64 now) {
        if (!constrained) { badSince_=-1; return false; }
        if (badSince_<0) badSince_=now;
        if (now-badSince_<kConstrainedMs || now-lastChange_<kDecisionIntervalMs || effective_==Quality::P480) return false;
        effective_=effective_==Quality::P1080 ? Quality::P720 : Quality::P480;
        lastChange_=now; badSince_=-1; return true;
    }
    Quality effective() const { return effective_; }
    Quality maximum() const { return maximum_; }
private:
    Quality maximum_=Quality::P720, effective_=Quality::P720;
    qint64 badSince_=-1,lastChange_=0;
};
} // namespace jam2::video
