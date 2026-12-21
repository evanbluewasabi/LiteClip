#pragma once
// Session timeline shared by video and audio: QPC time minus the session start and minus every
// paused interval, so footage before and after a pause joins without a frozen gap and both media
// stay aligned on one clock.

#include <cstdint>
#include <mutex>

namespace lc {

class SessionClock {
public:
    void Start(int64_t qpc100ns);
    void Pause(int64_t qpc100ns);
    void Resume(int64_t qpc100ns);
    bool IsPaused() const;
    // Maps an absolute QPC time (100 ns) to session time. Times inside a pause map to the pause start.
    int64_t ToSession(int64_t qpc100ns) const;
    int64_t Now() const;
    // Inverse of ToSession for times after the last resume (used to schedule the frame pump).
    int64_t ToQpc(int64_t session100ns) const;

private:
    mutable std::mutex m_;
    int64_t start_ = 0;
    int64_t pausedTotal_ = 0;
    int64_t pausedAt_ = 0;
    bool paused_ = false;
};

}  // namespace lc
