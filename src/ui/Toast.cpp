#include "ui/Toast.h"

#include <shellscalingapi.h>

#include <algorithm>
#include <cmath>

namespace lc::ui {

namespace {

constexpr wchar_t kClass[] = L"LiteClipToast";

double EaseOut(double t) { return 1 - std::pow(1 - std::clamp(t, 0.0, 1.0), 3); }
double EaseIn(double t) { return std::pow(std::clamp(t, 0.0, 1.0), 3); }

COLORREF Blend(COLORREF a, COLORREF b, double t) {
    auto mix = [&](int x, int y) { return static_cast<BYTE>(std::lround(x + (y - x) * t)); };
    return RGB(mix(GetRValue(a), GetRValue(b)), mix(GetGValue(a), GetGValue(b)), mix(GetBValue(a), GetBValue(b)));
}

// Pixels are BGRA in a top-down DIB: 0x00RRGGBB in a uint32_t.
uint32_t Px(COLORREF c) { return (static_cast<uint32_t>(GetRValue(c)) << 16) | (GetGValue(c) << 8) | GetBValue(c); }
COLORREF Cr(uint32_t p) { return RGB((p >> 16) & 0xFF, (p >> 8) & 0xFF, p & 0xFF); }

// An anti-aliased filled circle (GDI's Ellipse has hard edges).
void FillCircle(uint32_t* bits, int w, int h, double cx, double cy, double r, COLORREF color) {
    for (int y = std::max(0, static_cast<int>(cy - r - 1)); y < std::min(h, static_cast<int>(cy + r + 2)); ++y)
        for (int x = std::max(0, static_cast<int>(cx - r - 1)); x < std::min(w, static_cast<int>(cx + r + 2)); ++x) {
            const double d = std::hypot(x + 0.5 - cx, y + 0.5 - cy);
            const double cover = std::clamp(r - d + 0.5, 0.0, 1.0);
            if (cover <= 0) continue;
            uint32_t& p = bits[static_cast<size_t>(y) * w + x];
            p = Px(Blend(Cr(p), color, cover));
        }
}

// Coverage of a rounded rectangle (0..1) at pixel (x, y): the card's soft corners.
double RoundedCover(int x, int y, int w, int h, double r) {
    const double px = x + 0.5, py = y + 0.5;
    const double cx = std::clamp(px, r, w - r), cy = std::clamp(py, r, h - r);
    const double d = std::hypot(px - cx, py - cy);
    return std::clamp(r - d + 0.5, 0.0, 1.0);
}

HFONT IconFont(int px) {
    for (const wchar_t* face : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}) {
        HFONT f = CreateFontW(-px, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ o = SelectObject(dc, f);
        wchar_t name[LF_FACESIZE] = {};
        GetTextFaceW(dc, LF_FACESIZE, name);
        SelectObject(dc, o);
        DeleteDC(dc);
        if (_wcsicmp(name, face) == 0) return f;
        DeleteObject(f);
    }
    return nullptr;
}

struct Card {
    HBITMAP bitmap = nullptr;
    uint32_t* bits = nullptr;
    int w = 0, h = 0;
};

Card RenderCard(UINT dpi, bool error, const std::wstring& title, const std::wstring& body) {
    Theme theme;
    theme.SetDpi(dpi);
    auto S = [&](int v) { return theme.Scale(v); };
    const Palette& p = Colors();
    const COLORREF bg = RGB(30, 31, 36), accent = error ? p.danger : p.success;

    Card c;
    c.w = S(Toast::kWidthDip);
    const int textX = S(68), textW = c.w - textX - S(18);
    // Height: at least the standard card; longer (error) text wraps onto more lines.
    HDC measure = CreateCompatibleDC(nullptr);
    HGDIOBJ of = SelectObject(measure, theme.Body());
    RECT br{0, 0, textW, 0};
    DrawTextW(measure, body.c_str(), -1, &br, DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
    SelectObject(measure, theme.Strong());
    RECT tr{0, 0, textW, 0};
    DrawTextW(measure, title.c_str(), -1, &tr, DT_SINGLELINE | DT_CALCRECT | DT_NOPREFIX);
    SelectObject(measure, of);
    DeleteDC(measure);
    const int bodyH = std::min<int>(br.bottom, S(60)), titleH = tr.bottom;
    c.h = std::max(S(Toast::kHeightDip), S(15) + titleH + S(3) + bodyH + S(15));

    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), c.w, -c.h, 1, 32, BI_RGB};
    void* bits = nullptr;
    c.bitmap = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!c.bitmap) return c;
    c.bits = static_cast<uint32_t*>(bits);
    std::fill(c.bits, c.bits + static_cast<size_t>(c.w) * c.h, Px(bg));
    GdiFlush();

    // Accent strip on the left edge, and the round icon.
    for (int y = 0; y < c.h; ++y)
        for (int x = 0; x < S(5); ++x) c.bits[static_cast<size_t>(y) * c.w + x] = Px(accent);
    const double r = S(16), cx = S(20) + r, cy = c.h / 2.0;
    FillCircle(c.bits, c.w, c.h, cx, cy, r, Blend(bg, accent, 0.22));
    FillCircle(c.bits, c.w, c.h, cx, cy, r - S(4), accent);

    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ ob = SelectObject(dc, c.bitmap);
    SetBkMode(dc, TRANSPARENT);
    if (HFONT icon = IconFont(S(14))) {
        HGDIOBJ oi = SelectObject(dc, icon);
        SetTextColor(dc, RGB(255, 255, 255));
        RECT ir{static_cast<LONG>(cx - r), static_cast<LONG>(cy - r), static_cast<LONG>(cx + r), static_cast<LONG>(cy + r)};
        DrawTextW(dc, error ? L"\uE711" : L"\uE73E", -1, &ir, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, oi);
        DeleteObject(icon);
    }
    const int top = (c.h - (titleH + S(3) + bodyH)) / 2;
    SelectObject(dc, theme.Strong());
    SetTextColor(dc, RGB(245, 245, 248));
    RECT t{textX, top, textX + textW, top + titleH};
    DrawTextW(dc, title.c_str(), -1, &t, DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, theme.Body());
    SetTextColor(dc, RGB(196, 198, 206));
    RECT b{textX, t.bottom + S(3), textX + textW, t.bottom + S(3) + bodyH};
    DrawTextW(dc, body.c_str(), -1, &b, DT_WORDBREAK | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(dc, ob);
    DeleteDC(dc);
    GdiFlush();

    // GDI leaves alpha undefined: set it from the rounded shape and premultiply for the layered window.
    const double radius = S(12);
    for (int y = 0; y < c.h; ++y)
        for (int x = 0; x < c.w; ++x) {
            uint32_t& px = c.bits[static_cast<size_t>(y) * c.w + x];
            const double a = RoundedCover(x, y, c.w, c.h, radius) * (247.0 / 255.0);  // a touch see-through
            const auto ch = [&](int shift) { return static_cast<uint32_t>(std::lround(((px >> shift) & 0xFF) * a)); };
            px = (static_cast<uint32_t>(std::lround(a * 255)) << 24) | (ch(16) << 16) | (ch(8) << 8) | ch(0);
        }
    return c;
}

}  // namespace

Toast::~Toast() {
    if (hwnd_) DestroyWindow(hwnd_);
    if (memDc_) {
        SelectObject(memDc_, oldBitmap_);
        DeleteDC(memDc_);
    }
    if (bitmap_) DeleteObject(bitmap_);
}

std::wstring Toast::LastDuration(double seconds) {
    const long long total = std::max(1LL, std::llround(seconds));
    const long long m = total / 60, s = total % 60;
    auto unit = [](long long n, const wchar_t* one, const wchar_t* many) { return std::to_wstring(n) + L" " + (n == 1 ? one : many); };
    std::wstring text;
    if (m > 0) text = unit(m, L"minute", L"minutes");
    if (s > 0 || m == 0) text += (text.empty() ? L"" : L" ") + unit(s, L"second", L"seconds");
    return L"the last " + text;
}

bool Toast::EnsureWindow() {
    if (hwnd_) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    if (!GetClassInfoExW(inst, kClass, &wc)) {
        wc.lpfnWndProc = Proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
    }
    // Layered (per-pixel alpha), click-through, never activated, not in the taskbar or Alt+Tab.
    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT, kClass,
                            L"LiteClip notification", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    // Never part of a capture: desktop-mode clips, screenshots and other recorders skip it.
    SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE);
    return true;
}

LRESULT CALLBACK Toast::Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
    }
    auto* self = reinterpret_cast<Toast*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_TIMER:
            if (self && wp == kTimer) self->Step();
            return 0;
        case WM_NCHITTEST:
            return HTTRANSPARENT;
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_NCDESTROY:
            if (self) self->hwnd_ = nullptr;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool Toast::Render(UINT dpi, Kind kind, const std::wstring& title, const std::wstring& body, std::vector<uint32_t>* pixels,
                   int* width, int* height) {
    Card c = RenderCard(dpi, kind == Kind::Error, title, body);
    if (!c.bitmap) return false;
    pixels->assign(c.bits, c.bits + static_cast<size_t>(c.w) * c.h);
    *width = c.w;
    *height = c.h;
    DeleteObject(c.bitmap);
    return true;
}

void Toast::Place() {
    // The monitor the user is looking at: the foreground window's (the game), else the cursor's.
    HWND fg = GetForegroundWindow();
    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR mon = fg ? MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    work_ = mi.rcWork;
    UINT dx = 96, dy = 96;
    if (FAILED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dx, &dy))) dx = 96;
    dpi_ = dx;
    if (testDpi_) {
        work_ = testWork_;
        dpi_ = testDpi_;
    }

    Card c = RenderCard(dpi_, kind_ == Kind::Error, title_, body_);
    if (!c.bitmap) return;
    if (!memDc_) {
        memDc_ = CreateCompatibleDC(nullptr);
        oldBitmap_ = GetCurrentObject(memDc_, OBJ_BITMAP);
    }
    SelectObject(memDc_, c.bitmap);
    if (bitmap_) DeleteObject(bitmap_);
    bitmap_ = c.bitmap;
    w_ = c.w;
    h_ = c.h;
}

void Toast::Apply(int contentLeft, BYTE alpha) {
    // The card slides out of the monitor's left edge: only the part right of the edge is shown, so
    // it never appears on a monitor to the left.
    const int edge = work_.left;
    const int winX = std::max(contentLeft, static_cast<int>(edge));
    const int visible = contentLeft + w_ - winX;
    if (visible <= 0) {
        ShowWindow(hwnd_, SW_HIDE);
        return;
    }
    const int margin = MulDiv(kMarginDip, static_cast<int>(dpi_), 96);
    POINT dst{winX, work_.top + margin}, src{winX - contentLeft, 0};
    SIZE size{visible, h_};
    BLENDFUNCTION blend{AC_SRC_OVER, 0, alpha, AC_SRC_ALPHA};
    UpdateLayeredWindow(hwnd_, nullptr, &dst, &size, memDc_, &src, 0, &blend, ULW_ALPHA);
    if (!IsWindowVisible(hwnd_)) {
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
}

void Toast::Show(Kind kind, std::wstring title, std::wstring body) {
    if (!EnsureWindow()) return;
    kind_ = kind;
    title_ = std::move(title);
    body_ = std::move(body);
    const Phase was = phase_;
    double pos = 0;
    if (was == Phase::Hold) pos = 1;
    else if (was == Phase::In || was == Phase::Out) {
        // Continue from where the card is now.
        const double t = static_cast<double>(GetTickCount64() - phaseStart_);
        pos = was == Phase::In ? phaseFrom_ + (1 - phaseFrom_) * EaseOut(t / kInMs) : phaseFrom_ * (1 - EaseIn(t / kOutMs));
    }
    Place();
    if (pos >= 1) {
        phase_ = Phase::Hold;  // already fully out: show the new text and start the wait again
    } else {
        phase_ = Phase::In;
        phaseFrom_ = pos;
    }
    phaseStart_ = GetTickCount64();
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    Step();
    SetTimer(hwnd_, kTimer, 10, nullptr);  // about 60 steps a second (the system timer's resolution)
}

void Toast::Hide() {
    if (!hwnd_) return;
    KillTimer(hwnd_, kTimer);
    ShowWindow(hwnd_, SW_HIDE);
    phase_ = Phase::Hidden;
}

void Toast::Step() {
    const double t = static_cast<double>(GetTickCount64() - phaseStart_);
    double pos = 0;
    switch (phase_) {
        case Phase::Hidden:
            KillTimer(hwnd_, kTimer);
            return;
        case Phase::In:
            pos = phaseFrom_ + (1 - phaseFrom_) * EaseOut(t / kInMs);
            if (t >= kInMs) {
                phase_ = Phase::Hold;
                phaseStart_ = GetTickCount64();
                pos = 1;
            }
            break;
        case Phase::Hold:
            pos = 1;
            if (t >= kHoldMs) {
                phase_ = Phase::Out;
                phaseFrom_ = 1;
                phaseStart_ = GetTickCount64();
            }
            break;
        case Phase::Out:
            pos = phaseFrom_ * (1 - EaseIn(t / kOutMs));
            if (t >= kOutMs) {
                Hide();
                return;
            }
            break;
    }
    const int margin = MulDiv(kMarginDip, static_cast<int>(dpi_), 96);
    const int shown = work_.left + margin, hidden = work_.left - w_;
    const int x = hidden + static_cast<int>(std::lround((shown - hidden) * pos));
    Apply(x, static_cast<BYTE>(std::lround(255 * std::clamp(0.35 + 0.65 * pos, 0.0, 1.0))));
}

}  // namespace lc::ui
