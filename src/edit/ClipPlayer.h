#pragma once
// Preview playback for the clip editor.
//  * Video: GPU-decoded frames (VideoDecoder) drawn into a flip-model swap chain on a child window,
//    letterboxed by the video processor.
//  * Audio: every editable track is decoded separately and mixed live with the current gains, so
//    muting the microphone or turning the game down is heard immediately. The mix goes to the
//    default playback device (WASAPI shared mode); the samples it has played are the clock.
//  * Removed parts of the clip are skipped: playback runs over the kept ranges back to back and
//    stops at the end of the last one.
// All decoding and presenting happens on one player thread; the methods only queue commands.

#include "capture/D3DContext.h"
#include "edit/ClipInfo.h"
#include "edit/EditModel.h"

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace lc::edit {

class ClipPlayer {
public:
    ClipPlayer();
    ~ClipPlayer();
    ClipPlayer(const ClipPlayer&) = delete;
    ClipPlayer& operator=(const ClipPlayer&) = delete;

    // Opens the clip and shows its first frame in `videoWindow`. notifyWindow receives notifyMsg
    // (wParam 1 = playback reached the end, 2 = error) from the player thread.
    Status Open(const ClipInfo& info, HWND videoWindow, HWND notifyWindow, UINT notifyMsg);
    void Close();

    void Play();
    void Pause();
    bool Playing() const { return playing_; }
    // Shows the frame at source time t (exact). While playing, playback continues from there.
    void Seek(int64_t t);
    // Paused only: shows the next (+1) or previous (-1) frame.
    void Step(int direction);
    void SetKept(std::vector<TimeRange> kept);
    void SetGains(const std::vector<float>& gains);
    void Resize();   // the video window changed size
    void Repaint();

    // Source time of what is shown/heard. Right after Seek() it is the seek target, even before the
    // player thread gets to it, so the UI never shows the old position again.
    int64_t Position() const {
        const int64_t s = seekTarget_;
        return s >= 0 ? s : position_.load();
    }
    bool HasAudioOutput() const { return audioOut_; }
    std::wstring Error() const;
    uint64_t FramesPresented() const { return presented_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::atomic<bool> playing_{false};
    std::atomic<int64_t> position_{0};
    std::atomic<int64_t> seekTarget_{-1};  // pending Seek(), -1 when none
    std::atomic<bool> audioOut_{false};
    std::atomic<uint64_t> presented_{0};
};

}  // namespace lc::edit
