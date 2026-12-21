#pragma once
// A real top-level window, owned by its own UI thread, whose client area is painted in two known
// colors (left/right halves). Used to verify window and monitor capture pixel-for-pixel.

#include <windows.h>

#include <atomic>
#include <thread>

namespace lctest {

class TestWindow {
public:
    TestWindow() = default;
    ~TestWindow() { Close(); }
    TestWindow(const TestWindow&) = delete;
    TestWindow& operator=(const TestWindow&) = delete;

    // Creates the window with the given client size at (x, y) in screen coordinates.
    bool Create(int x, int y, int clientW, int clientH, COLORREF left, COLORREF right, bool topmost,
                const wchar_t* className = L"LiteClipTestWindow", const wchar_t* title = L"LiteClip test window");
    void SetColors(COLORREF left, COLORREF right);
    HWND Hwnd() const { return hwnd_; }
    RECT ClientRectOnScreen() const;
    void Close();

private:
    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l);
    std::thread thread_;
    HWND hwnd_ = nullptr;
    std::atomic<COLORREF> left_{0}, right_{0};
};

}  // namespace lctest
