#pragma once
// The capture lifecycle finite-state machine. Clip export is deliberately NOT a state: it runs
// concurrently and never moves the capture engine out of Buffering.

#include <cstdint>

namespace lc {

enum class CaptureState : uint8_t {
    Disabled,        // capture switched off by the user
    Idle,            // enabled, but activation is blocked (workstation locked, asleep, display gone)
    WaitingForGame,  // game mode armed: only lightweight foreground detection runs
    Initializing,    // building capture + encoder + buffer for a target
    Buffering,       // frames and audio flow into the replay buffer
    Paused,          // session kept, acquisition stopped (game unfocused/minimized, or user pause)
    Stopping,        // tearing down a session
    Error,           // the last session failed; see the status message
};

const wchar_t* CaptureStateName(CaptureState s);   // "BUFFERING" (log/test token)
const wchar_t* CaptureStateLabel(CaptureState s);  // "Buffering" (UI text)
bool IsTransitionAllowed(CaptureState from, CaptureState to);
// True when a capture session (and therefore buffered footage) can exist in this state.
bool StateHasSession(CaptureState s);

}  // namespace lc
