#pragma once
// Global "save clip" hotkey through RegisterHotKey (no keyboard hooks). MOD_NOREPEAT stops
// auto-repeat from producing repeated saves; the controller also debounces requests.

#include "core/Hotkey.h"

#include <windows.h>

#include <string>

namespace lc {

class HotkeyManager {
public:
    static constexpr int kSaveClipId = 0x4C43;

    explicit HotkeyManager(HWND owner) : owner_(owner) {}
    ~HotkeyManager() { Unregister(); }
    HotkeyManager(const HotkeyManager&) = delete;
    HotkeyManager& operator=(const HotkeyManager&) = delete;

    // Registers hk, replacing the current registration. On failure the previous hotkey stays
    // active and error explains why (e.g. another application already uses it).
    bool Register(const Hotkey& hk, std::wstring* error);
    void Unregister();
    bool Registered() const { return registered_; }
    const Hotkey& Current() const { return current_; }

private:
    HWND owner_;
    bool registered_ = false;
    Hotkey current_{};
};

// True if `hk` can be registered right now (tests registration with a temporary id).
bool HotkeyAvailable(HWND owner, const Hotkey& hk, std::wstring* error);

}  // namespace lc
