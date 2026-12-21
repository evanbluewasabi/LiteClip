#include "core/Hotkey.h"

#include "core/Util.h"

#include <commctrl.h>

#include <vector>

namespace lc {
namespace {

struct NamedKey {
    UINT vk;
    const wchar_t* name;
};

const NamedKey kNamedKeys[] = {
    {VK_PAUSE, L"Pause"},       {VK_SCROLL, L"ScrollLock"}, {VK_INSERT, L"Insert"},  {VK_DELETE, L"Delete"},
    {VK_HOME, L"Home"},         {VK_END, L"End"},           {VK_PRIOR, L"PageUp"},   {VK_NEXT, L"PageDown"},
    {VK_SNAPSHOT, L"PrintScreen"}, {VK_SPACE, L"Space"},    {VK_TAB, L"Tab"},        {VK_RETURN, L"Enter"},
    {VK_BACK, L"Backspace"},    {VK_UP, L"Up"},             {VK_DOWN, L"Down"},      {VK_LEFT, L"Left"},
    {VK_RIGHT, L"Right"},       {VK_NUMPAD0, L"Num0"},      {VK_NUMPAD1, L"Num1"},   {VK_NUMPAD2, L"Num2"},
    {VK_NUMPAD3, L"Num3"},      {VK_NUMPAD4, L"Num4"},      {VK_NUMPAD5, L"Num5"},   {VK_NUMPAD6, L"Num6"},
    {VK_NUMPAD7, L"Num7"},      {VK_NUMPAD8, L"Num8"},      {VK_NUMPAD9, L"Num9"},   {VK_MULTIPLY, L"NumMultiply"},
    {VK_ADD, L"NumAdd"},        {VK_SUBTRACT, L"NumSubtract"}, {VK_DECIMAL, L"NumDecimal"}, {VK_DIVIDE, L"NumDivide"},
    {VK_OEM_3, L"`"},           {VK_OEM_MINUS, L"-"},       {VK_OEM_PLUS, L"="},     {VK_OEM_4, L"["},
    {VK_OEM_6, L"]"},           {VK_OEM_5, L"\\"},          {VK_OEM_1, L";"},        {VK_OEM_7, L"'"},
    {VK_OEM_COMMA, L","},       {VK_OEM_PERIOD, L"."},      {VK_OEM_2, L"/"},
};

bool IsNonTypingKey(UINT vk) {
    if (vk >= VK_F1 && vk <= VK_F24) return true;
    switch (vk) {
        case VK_PAUSE: case VK_SCROLL: case VK_INSERT: case VK_HOME: case VK_END: case VK_PRIOR: case VK_NEXT:
        case VK_SNAPSHOT:
            return true;
        default:
            return false;
    }
}

bool IsModifierKey(UINT vk) {
    switch (vk) {
        case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
        case VK_MENU: case VK_LMENU: case VK_RMENU: case VK_LWIN: case VK_RWIN:
            return true;
        default:
            return false;
    }
}

std::vector<std::wstring> SplitPlus(const std::wstring& text) {
    std::vector<std::wstring> parts;
    std::wstring cur;
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        // A '+' that is the final token ("Ctrl++") names the plus key; otherwise it separates.
        if (c == L'+' && !Trim(cur).empty()) {
            parts.push_back(Trim(cur));
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!Trim(cur).empty()) parts.push_back(Trim(cur));
    return parts;
}

}  // namespace

std::wstring KeyName(UINT vk) {
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::wstring(1, static_cast<wchar_t>(vk));
    for (const auto& k : kNamedKeys)
        if (k.vk == vk) return k.name;
    wchar_t buf[16];
    swprintf_s(buf, L"VK%02X", vk);
    return buf;
}

std::wstring FormatHotkey(const Hotkey& h) {
    std::wstring s;
    if (h.modifiers & MOD_CONTROL) s += L"Ctrl+";
    if (h.modifiers & MOD_ALT) s += L"Alt+";
    if (h.modifiers & MOD_SHIFT) s += L"Shift+";
    if (h.modifiers & MOD_WIN) s += L"Win+";
    s += KeyName(h.vk);
    return s;
}

std::optional<Hotkey> ParseHotkey(const std::wstring& text) {
    const auto parts = SplitPlus(text);
    if (parts.empty()) return std::nullopt;
    Hotkey h{0, 0};
    for (size_t i = 0; i < parts.size(); ++i) {
        const std::wstring& p = parts[i];
        const bool last = i + 1 == parts.size();
        if (!last) {
            if (IEquals(p, L"ctrl") || IEquals(p, L"control")) h.modifiers |= MOD_CONTROL;
            else if (IEquals(p, L"alt")) h.modifiers |= MOD_ALT;
            else if (IEquals(p, L"shift")) h.modifiers |= MOD_SHIFT;
            else if (IEquals(p, L"win") || IEquals(p, L"windows")) h.modifiers |= MOD_WIN;
            else return std::nullopt;
            continue;
        }
        // Key token.
        if (p.size() >= 2 && (p[0] == L'F' || p[0] == L'f')) {
            bool digits = true;
            for (size_t j = 1; j < p.size(); ++j) digits = digits && iswdigit(p[j]);
            if (digits) {
                const int n = _wtoi(p.c_str() + 1);
                if (n < 1 || n > 24) return std::nullopt;
                h.vk = VK_F1 + static_cast<UINT>(n - 1);
                continue;
            }
        }
        if (p.size() == 1 && ((p[0] >= L'0' && p[0] <= L'9') || (towupper(p[0]) >= L'A' && towupper(p[0]) <= L'Z'))) {
            h.vk = static_cast<UINT>(towupper(p[0]));
            continue;
        }
        bool found = false;
        for (const auto& k : kNamedKeys) {
            if (IEquals(p, k.name)) { h.vk = k.vk; found = true; break; }
        }
        if (!found && p == L"+") { h.vk = VK_OEM_PLUS; found = true; }
        if (!found) return std::nullopt;
    }
    if (h.vk == 0) return std::nullopt;
    return h;
}

bool ValidateHotkey(const Hotkey& h, std::wstring* reason) {
    auto fail = [&](const wchar_t* r) { if (reason) *reason = r; return false; };
    if ((h.modifiers & ~kHotkeyModifierMask) != 0) return fail(L"Unknown modifier.");
    if (h.vk == 0 || h.vk > 0xFE) return fail(L"Choose a key.");
    if (IsModifierKey(h.vk)) return fail(L"A hotkey needs a key besides Ctrl, Alt, Shift or Win.");
    const bool strongModifier = (h.modifiers & (MOD_CONTROL | MOD_ALT)) != 0;
    if (!strongModifier && !IsNonTypingKey(h.vk))
        return fail(L"Combine this key with Ctrl or Alt so the hotkey does not interfere with typing.");
    if (h.vk == VK_DELETE && (h.modifiers & MOD_CONTROL) && (h.modifiers & MOD_ALT))
        return fail(L"Ctrl+Alt+Delete is reserved by Windows.");
    if (h.vk == VK_SNAPSHOT && h.modifiers == 0)
        return fail(L"Print Screen alone is reserved by Windows.");
    return true;
}

Hotkey FromHotkeyControl(WORD value) {
    const BYTE vk = LOBYTE(value);
    const BYTE f = HIBYTE(value);
    Hotkey h{0, vk};
    if (f & HOTKEYF_CONTROL) h.modifiers |= MOD_CONTROL;
    if (f & HOTKEYF_ALT) h.modifiers |= MOD_ALT;
    if (f & HOTKEYF_SHIFT) h.modifiers |= MOD_SHIFT;
    return h;
}

WORD ToHotkeyControl(const Hotkey& h) {
    BYTE f = 0;
    if (h.modifiers & MOD_CONTROL) f |= HOTKEYF_CONTROL;
    if (h.modifiers & MOD_ALT) f |= HOTKEYF_ALT;
    if (h.modifiers & MOD_SHIFT) f |= HOTKEYF_SHIFT;
    return MAKEWORD(static_cast<BYTE>(h.vk), f);
}

}  // namespace lc
