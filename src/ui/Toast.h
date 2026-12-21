#pragma once
// LiteClip's own pop-up notification (replaces Windows balloon notifications for clips): a small
// card that slides in from the left edge at the top-left of the monitor the user is looking at
// (the game's), stays a few seconds and slides back out to the left.
//
// It never takes focus or clicks (no-activate, click-through), stays on top of borderless and
// windowed games, and is excluded from screen capture so it never appears in a clip. Exclusive
// fullscreen games draw over every window, so it cannot be seen there.

#include "ui/Theme.h"

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace lc::ui {

class Toast {
public:
    enum class Kind { Success, Error };

    Toast() = default;
    ~Toast();
    Toast(const Toast&) = delete;
    Toast& operator=(const Toast&) = delete;

    // Shows (or, while one is showing, replaces) the notification.
    void Show(Kind kind, std::wstring title, std::wstring body);
    void Hide();
    bool Visible() const { return phase_ != Phase::Hidden; }
    HWND Hwnd() const { return hwnd_; }
    // Tests: use this work area and DPI instead of the foreground window's monitor (an area beyond
    // the desktop keeps the test invisible).
    void SetPlacementForTesting(RECT work, UINT dpi) {
        testWork_ = work;
        testDpi_ = dpi;
    }

    // Renders a card exactly as shown (premultiplied BGRA, top-down) for tests and screenshots.
    static bool Render(UINT dpi, Kind kind, const std::wstring& title, const std::wstring& body, std::vector<uint32_t>* pixels,
                       int* width, int* height);

    // "the last 20 minutes", "the last 1 minute 23 seconds", "the last 45 seconds".
    static std::wstring LastDuration(double seconds);

    static constexpr int kWidthDip = 410, kHeightDip = 76, kMarginDip = 20;
    static constexpr DWORD kInMs = 280, kHoldMs = 3500, kOutMs = 240;

private:
    enum class Phase { Hidden, In, Hold, Out };
    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    bool EnsureWindow();
    void Place();      // picks the monitor and DPI, renders
    void Step();       // one animation frame
    void Apply(int x, BYTE alpha);

    HWND hwnd_ = nullptr;
    Kind kind_ = Kind::Success;
    std::wstring title_, body_;
    Phase phase_ = Phase::Hidden;
    ULONGLONG phaseStart_ = 0;
    double phaseFrom_ = 0;  // Out started part-way through In: slide from here
    RECT work_{};          // work area of the chosen monitor
    UINT dpi_ = 96;
    RECT testWork_{};
    UINT testDpi_ = 0;
    int w_ = 0, h_ = 0;
    HDC memDc_ = nullptr;
    HBITMAP bitmap_ = nullptr;
    HGDIOBJ oldBitmap_ = nullptr;
    static constexpr UINT_PTR kTimer = 1;
};

}  // namespace lc::ui
