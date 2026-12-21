#include "common/TestWindow.h"

namespace lctest {

LRESULT CALLBACK TestWindow::Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<TestWindow*>(GetWindowLongPtrW(h, GWLP_USERDATA));
    switch (m) {
        case WM_NCCREATE:
            SetWindowLongPtrW(h, GWLP_USERDATA,
                              reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
            break;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            RECT left = rc, right = rc;
            left.right = rc.right / 2;
            right.left = left.right;
            HBRUSH bl = CreateSolidBrush(self ? self->left_.load() : 0);
            HBRUSH br = CreateSolidBrush(self ? self->right_.load() : 0);
            FillRect(dc, &left, bl);
            FillRect(dc, &right, br);
            DeleteObject(bl);
            DeleteObject(br);
            EndPaint(h, &ps);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

bool TestWindow::Create(int x, int y, int clientW, int clientH, COLORREF left, COLORREF right, bool topmost,
                        const wchar_t* className, const wchar_t* title) {
    left_ = left;
    right_ = right;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([=, this] {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = Proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = className;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        const DWORD ex = topmost ? WS_EX_TOPMOST : 0;
        RECT rc{0, 0, clientW, clientH};
        AdjustWindowRectExForDpi(&rc, style, FALSE, ex, GetDpiForSystem());
        hwnd_ = CreateWindowExW(ex, className, title, style, x, y, rc.right - rc.left, rc.bottom - rc.top, nullptr,
                                nullptr, GetModuleHandleW(nullptr), this);
        if (hwnd_) {
            // Fix the client size exactly at the window's actual DPI.
            RECT cr;
            GetClientRect(hwnd_, &cr);
            RECT wr;
            GetWindowRect(hwnd_, &wr);
            SetWindowPos(hwnd_, nullptr, 0, 0, (wr.right - wr.left) + (clientW - cr.right),
                         (wr.bottom - wr.top) + (clientH - cr.bottom), SWP_NOMOVE | SWP_NOZORDER);
            ShowWindow(hwnd_, SW_SHOW);
            UpdateWindow(hwnd_);
            SetForegroundWindow(hwnd_);
        }
        SetEvent(ready);
        if (!hwnd_) return;
        MSG msg;
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        hwnd_ = nullptr;
    });
    WaitForSingleObject(ready, 10000);
    CloseHandle(ready);
    Sleep(300);  // let DWM compose the first frame
    return hwnd_ != nullptr;
}

void TestWindow::SetColors(COLORREF left, COLORREF right) {
    left_ = left;
    right_ = right;
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }
}

RECT TestWindow::ClientRectOnScreen() const {
    RECT rc{};
    if (!hwnd_) return rc;
    GetClientRect(hwnd_, &rc);
    POINT tl{rc.left, rc.top}, br{rc.right, rc.bottom};
    ClientToScreen(hwnd_, &tl);
    ClientToScreen(hwnd_, &br);
    return {tl.x, tl.y, br.x, br.y};
}

void TestWindow::Close() {
    if (hwnd_) PostMessageW(hwnd_, WM_CLOSE, 0, 0);
    if (thread_.joinable()) thread_.join();
    hwnd_ = nullptr;
}

}  // namespace lctest
