#pragma once
// Global clip hotkey description: RegisterHotKey modifiers + virtual key, with text round-trip.

#include <windows.h>

#include <optional>
#include <string>

namespace lc {

struct Hotkey {
    UINT modifiers = MOD_CONTROL | MOD_SHIFT;  // MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN
    UINT vk = VK_F10;

    bool operator==(const Hotkey&) const = default;
};

constexpr UINT kHotkeyModifierMask = MOD_ALT | MOD_CONTROL | MOD_SHIFT | MOD_WIN;

// "Ctrl+Shift+F10"
std::wstring FormatHotkey(const Hotkey& h);
// Accepts "ctrl+shift+f10", "Alt + F9", "Ctrl+Shift+S" ... Returns nullopt on unknown tokens.
std::optional<Hotkey> ParseHotkey(const std::wstring& text);
// A usable clip hotkey: a known key, no modifier-only combination, and either at least one of
// Ctrl/Alt (Win-only and Shift-only combinations collide with text entry or the OS) or a key
// that never types text (F1-F24, Pause, Scroll Lock, Insert, Home, ...). Fills reason on failure.
bool ValidateHotkey(const Hotkey& h, std::wstring* reason = nullptr);
std::wstring KeyName(UINT vk);

// Converts between HOTKEY_CLASS control encoding (HOTKEYF_*) and RegisterHotKey modifiers.
Hotkey FromHotkeyControl(WORD value);
WORD ToHotkeyControl(const Hotkey& h);

}  // namespace lc
