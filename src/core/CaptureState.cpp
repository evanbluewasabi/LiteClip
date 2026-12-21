#include "core/CaptureState.h"

namespace lc {

const wchar_t* CaptureStateName(CaptureState s) {
    switch (s) {
        case CaptureState::Disabled: return L"DISABLED";
        case CaptureState::Idle: return L"IDLE";
        case CaptureState::WaitingForGame: return L"WAITING_FOR_GAME";
        case CaptureState::Initializing: return L"INITIALIZING";
        case CaptureState::Buffering: return L"BUFFERING";
        case CaptureState::Paused: return L"PAUSED";
        case CaptureState::Stopping: return L"STOPPING";
        case CaptureState::Error: return L"ERROR";
    }
    return L"UNKNOWN";
}

const wchar_t* CaptureStateLabel(CaptureState s) {
    switch (s) {
        case CaptureState::Disabled: return L"Disabled";
        case CaptureState::Idle: return L"Idle";
        case CaptureState::WaitingForGame: return L"Waiting for game";
        case CaptureState::Initializing: return L"Starting capture";
        case CaptureState::Buffering: return L"Buffering";
        case CaptureState::Paused: return L"Capture paused";
        case CaptureState::Stopping: return L"Stopping";
        case CaptureState::Error: return L"Capture error";
    }
    return L"Unknown";
}

bool IsTransitionAllowed(CaptureState from, CaptureState to) {
    using S = CaptureState;
    if (from == to) return false;
    switch (from) {
        case S::Disabled:
            return to == S::Idle || to == S::WaitingForGame || to == S::Initializing;
        case S::Idle:
            return to == S::Disabled || to == S::WaitingForGame || to == S::Initializing;
        case S::WaitingForGame:
            return to == S::Initializing || to == S::Disabled || to == S::Idle || to == S::Error;
        case S::Initializing:
            return to == S::Buffering || to == S::Paused || to == S::Error || to == S::Stopping;
        case S::Buffering:
            return to == S::Paused || to == S::Stopping || to == S::Error;
        case S::Paused:
            return to == S::Buffering || to == S::Stopping || to == S::Error;
        case S::Stopping:
            return to == S::Disabled || to == S::Idle || to == S::WaitingForGame || to == S::Initializing ||
                   to == S::Error;
        case S::Error:
            return to == S::Disabled || to == S::Idle || to == S::WaitingForGame || to == S::Initializing;
    }
    return false;
}

bool StateHasSession(CaptureState s) {
    return s == CaptureState::Initializing || s == CaptureState::Buffering || s == CaptureState::Paused ||
           s == CaptureState::Stopping;
}

}  // namespace lc
