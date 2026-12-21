#include "session/SessionClock.h"

#include "core/Util.h"

namespace lc {

void SessionClock::Start(int64_t t) {
    std::lock_guard lock(m_);
    start_ = t;
    pausedTotal_ = 0;
    pausedAt_ = 0;
    paused_ = false;
}

void SessionClock::Pause(int64_t t) {
    std::lock_guard lock(m_);
    if (paused_) return;
    paused_ = true;
    pausedAt_ = t;
}

void SessionClock::Resume(int64_t t) {
    std::lock_guard lock(m_);
    if (!paused_) return;
    if (t > pausedAt_) pausedTotal_ += t - pausedAt_;
    paused_ = false;
}

bool SessionClock::IsPaused() const {
    std::lock_guard lock(m_);
    return paused_;
}

int64_t SessionClock::ToSession(int64_t t) const {
    std::lock_guard lock(m_);
    if (paused_ && t > pausedAt_) t = pausedAt_;
    return t - start_ - pausedTotal_;
}

int64_t SessionClock::Now() const { return ToSession(QpcNow100ns()); }

int64_t SessionClock::ToQpc(int64_t s) const {
    std::lock_guard lock(m_);
    return s + start_ + pausedTotal_;
}

}  // namespace lc
