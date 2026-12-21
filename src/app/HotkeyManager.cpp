#include "app/HotkeyManager.h"

#include "core/Log.h"
#include "core/Util.h"

namespace lc {
namespace {

std::wstring RegistrationError(const Hotkey& hk, DWORD err) {
    if (err == ERROR_HOTKEY_ALREADY_REGISTERED)
        return FormatHotkey(hk) + L" is already used by another application. Choose a different hotkey.";
    return L"Could not register " + FormatHotkey(hk) + L": " + FormatWin32Error(err);
}

}  // namespace

bool HotkeyManager::Register(const Hotkey& hk, std::wstring* error) {
    std::wstring why;
    if (!ValidateHotkey(hk, &why)) {
        if (error) *error = why;
        return false;
    }
    if (registered_ && hk.modifiers == current_.modifiers && hk.vk == current_.vk) return true;
    const bool hadPrevious = registered_;
    const Hotkey previous = current_;
    Unregister();
    if (RegisterHotKey(owner_, kSaveClipId, hk.modifiers | MOD_NOREPEAT, hk.vk)) {
        registered_ = true;
        current_ = hk;
        log::Info(L"hotkey registered: " + FormatHotkey(hk));
        return true;
    }
    const DWORD err = GetLastError();
    if (error) *error = RegistrationError(hk, err);
    log::Warn(L"hotkey registration failed: " + FormatHotkey(hk) + L" " + FormatWin32Error(err));
    if (hadPrevious && RegisterHotKey(owner_, kSaveClipId, previous.modifiers | MOD_NOREPEAT, previous.vk)) {
        registered_ = true;
        current_ = previous;
    }
    return false;
}

void HotkeyManager::Unregister() {
    if (registered_) UnregisterHotKey(owner_, kSaveClipId);
    registered_ = false;
}

bool HotkeyAvailable(HWND owner, const Hotkey& hk, std::wstring* error) {
    std::wstring why;
    if (!ValidateHotkey(hk, &why)) {
        if (error) *error = why;
        return false;
    }
    constexpr int kProbeId = 0x4C44;
    if (RegisterHotKey(owner, kProbeId, hk.modifiers | MOD_NOREPEAT, hk.vk)) {
        UnregisterHotKey(owner, kProbeId);
        return true;
    }
    if (error) *error = RegistrationError(hk, GetLastError());
    return false;
}

}  // namespace lc
