#pragma once
// Dark theme for native Win32 controls: palette, DPI-aware fonts, dark title bar, themed
// combo/edit/list controls, checkboxes painted with the system dark checkbox glyphs and light
// text (they stay real BS_AUTOCHECKBOX controls for keyboard and screen-reader support), and
// owner-drawn accent buttons.

#include <windows.h>

namespace lc::ui {

struct Palette {
    COLORREF window;      // background
    COLORREF surface;     // inputs, secondary buttons
    COLORREF surfaceHot;
    COLORREF border;
    COLORREF text;
    COLORREF textDim;
    COLORREF accent;      // primary button
    COLORREF accentHot;
    COLORREF accentText;
    COLORREF success;
    COLORREF warning;
    COLORREF danger;
    COLORREF neutral;
};

const Palette& Colors();

class Theme {
public:
    Theme() = default;
    ~Theme();
    Theme(const Theme&) = delete;
    Theme& operator=(const Theme&) = delete;

    void SetDpi(UINT dpi);  // (re)creates fonts for this DPI
    UINT Dpi() const { return dpi_; }
    int Scale(int dip) const { return MulDiv(dip, static_cast<int>(dpi_), 96); }

    HFONT Body() const { return body_; }
    HFONT Strong() const { return strong_; }
    HFONT Title() const { return title_; }
    HFONT Small() const { return small_; }
    HBRUSH WindowBrush() const { return windowBrush_; }
    HBRUSH SurfaceBrush() const { return surfaceBrush_; }

private:
    void DestroyFonts();
    UINT dpi_ = 96;
    HFONT body_ = nullptr, strong_ = nullptr, title_ = nullptr, small_ = nullptr;
    HBRUSH windowBrush_ = nullptr, surfaceBrush_ = nullptr;
};

void EnableDarkTitleBar(HWND hwnd);
// Applies the dark visual style to a standard control (button, combo, edit, list view).
void ApplyDarkControl(HWND control);
// Paints a checkbox with light text on the dark window background.
void MakeDarkCheckbox(HWND checkbox, const Theme* theme);
// Tracks hover for an owner-drawn button so it can render a hot state.
void TrackButtonHover(HWND button);
bool IsButtonHot(HWND button);
// Draws an owner-drawn push button: primary = accent colored.
void DrawButton(const DRAWITEMSTRUCT* dis, const Theme& theme, bool primary);
// Handles WM_CTLCOLOR* for dark controls; returns the brush or nullptr if not handled.
HBRUSH HandleCtlColor(UINT msg, HDC dc, HWND control, const Theme& theme, COLORREF textOverride = CLR_INVALID);

}  // namespace lc::ui
