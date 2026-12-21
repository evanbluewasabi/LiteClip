#pragma once
// Notification-area icon: status color (gray / yellow / green / red), tooltip, context menu and
// balloon notifications. Re-adds itself when Explorer restarts (TaskbarCreated).

#include "ui/Icons.h"

#include <windows.h>

#include <string>

namespace lc::ui {

struct TrayMenuState {
    bool captureEnabled = false;
    bool canSave = false;
    std::wstring toggleLabel;   // "Turn off game capture" / "Start desktop capture" ...
    std::wstring saveLabel;     // "Save clip (Ctrl+Shift+F10)"
};

class Tray {
public:
    Tray() = default;
    ~Tray();
    Tray(const Tray&) = delete;
    Tray& operator=(const Tray&) = delete;

    bool Create(HWND owner, UINT callbackMessage);
    void Destroy();
    void SetStatus(StatusColor color, const std::wstring& tooltip);
    void ShowBalloon(const std::wstring& title, const std::wstring& text, bool error);
    void Recreate();              // after TaskbarCreated or a DPI change
    // Shows the context menu at pt and returns the chosen command id (0 = none).
    UINT ShowMenu(POINT pt, const TrayMenuState& state);
    static UINT TaskbarCreatedMessage();

private:
    bool Add();
    void ReloadIcons();

    HWND owner_ = nullptr;
    UINT callback_ = 0;
    bool added_ = false;
    StatusColor color_ = StatusColor::Gray;
    std::wstring tooltip_ = L"LiteClip";
    HICON icons_[4] = {};
};

}  // namespace lc::ui
