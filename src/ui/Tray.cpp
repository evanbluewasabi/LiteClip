#include "ui/Tray.h"

#include "res/resource.h"

#include <shellapi.h>

namespace lc::ui {

Tray::~Tray() { Destroy(); }

UINT Tray::TaskbarCreatedMessage() {
    static const UINT msg = RegisterWindowMessageW(L"TaskbarCreated");
    return msg;
}

void Tray::ReloadIcons() {
    for (auto& i : icons_) {
        if (i) DestroyIcon(i);
        i = nullptr;
    }
    const UINT dpi = owner_ ? GetDpiForWindow(owner_) : 96;
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    for (int c = 0; c < 4; ++c) icons_[c] = CreateStatusIcon(static_cast<StatusColor>(c), size);
}

bool Tray::Create(HWND owner, UINT callbackMessage) {
    owner_ = owner;
    callback_ = callbackMessage;
    ReloadIcons();
    return Add();
}

bool Tray::Add() {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner_;
    nid.uID = 1;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = callback_;
    nid.hIcon = icons_[static_cast<int>(color_)];
    wcsncpy_s(nid.szTip, tooltip_.c_str(), _TRUNCATE);
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
        // Already present (e.g. after a crash and restart with the same window): modify instead.
        if (!Shell_NotifyIconW(NIM_MODIFY, &nid)) return false;
    }
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    added_ = true;
    return true;
}

void Tray::Destroy() {
    if (added_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = owner_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        added_ = false;
    }
    for (auto& i : icons_) {
        if (i) DestroyIcon(i);
        i = nullptr;
    }
}

void Tray::Recreate() {
    if (added_) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = owner_;
        nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        added_ = false;
    }
    ReloadIcons();
    Add();
}

void Tray::SetStatus(StatusColor color, const std::wstring& tooltip) {
    if (color == color_ && tooltip == tooltip_) return;
    color_ = color;
    tooltip_ = tooltip;
    if (!added_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner_;
    nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.hIcon = icons_[static_cast<int>(color_)];
    wcsncpy_s(nid.szTip, tooltip_.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void Tray::ShowBalloon(const std::wstring& title, const std::wstring& text, bool error) {
    if (!added_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = owner_;
    nid.uID = 1;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = (error ? NIIF_ERROR : NIIF_INFO) | NIIF_RESPECT_QUIET_TIME;
    wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, text.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

UINT Tray::ShowMenu(POINT pt, const TrayMenuState& state) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return 0;
    AppendMenuW(menu, MF_STRING | (state.canSave ? 0 : MF_GRAYED), ID_TRAY_SAVE, state.saveLabel.c_str());
    AppendMenuW(menu, MF_STRING, ID_TRAY_TOGGLE, state.toggleLabel.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_GALLERY, L"Clip gallery and editor");
    AppendMenuW(menu, MF_STRING, ID_TRAY_OPEN_FOLDER, L"Open clips folder");
    AppendMenuW(menu, MF_STRING, ID_TRAY_SHOW, L"Show LiteClip");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_TRAY_EXIT, L"Exit");
    SetMenuDefaultItem(menu, ID_TRAY_SHOW, FALSE);
    // Required so the menu closes when the user clicks elsewhere.
    SetForegroundWindow(owner_);
    const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(
        menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON |
                  (GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN) | TPM_BOTTOMALIGN,
        pt.x, pt.y, owner_, nullptr));
    PostMessageW(owner_, WM_NULL, 0, 0);
    DestroyMenu(menu);
    return cmd;
}

}  // namespace lc::ui
