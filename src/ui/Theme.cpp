#include "ui/Theme.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <vssym32.h>
#include <windowsx.h>

#include <algorithm>
#include <string>

namespace lc::ui {
namespace {

constexpr wchar_t kHotProp[] = L"LiteClip.Hot";
constexpr UINT_PTR kCheckboxSubclass = 0x4C10;
constexpr UINT_PTR kHoverSubclass = 0x4C11;

LRESULT CALLBACK HoverProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    switch (msg) {
        case WM_MOUSEMOVE:
            if (!GetPropW(h, kHotProp)) {
                SetPropW(h, kHotProp, reinterpret_cast<HANDLE>(1));
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(h, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            RemovePropW(h, kHotProp);
            InvalidateRect(h, nullptr, FALSE);
            break;
        case WM_NCDESTROY:
            RemovePropW(h, kHotProp);
            RemoveWindowSubclass(h, HoverProc, kHoverSubclass);
            break;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

void PaintCheckbox(HWND h, HDC dc, const Theme* theme) {
    RECT rc;
    GetClientRect(h, &rc);
    const Palette& p = Colors();
    HBRUSH bg = CreateSolidBrush(p.window);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    const UINT dpi = GetDpiForWindow(h);
    const bool enabled = IsWindowEnabled(h) != FALSE;
    const LRESULT check = SendMessageW(h, BM_GETCHECK, 0, 0);
    const LRESULT bstate = SendMessageW(h, BM_GETSTATE, 0, 0);
    const bool pressed = (bstate & BST_PUSHED) != 0;
    const bool hot = GetPropW(h, kHotProp) != nullptr;
    int state;
    if (check == BST_CHECKED)
        state = !enabled ? CBS_CHECKEDDISABLED : pressed ? CBS_CHECKEDPRESSED : hot ? CBS_CHECKEDHOT : CBS_CHECKEDNORMAL;
    else
        state = !enabled ? CBS_UNCHECKEDDISABLED : pressed ? CBS_UNCHECKEDPRESSED : hot ? CBS_UNCHECKEDHOT : CBS_UNCHECKEDNORMAL;

    SIZE box{MulDiv(13, static_cast<int>(dpi), 96), MulDiv(13, static_cast<int>(dpi), 96)};
    HTHEME th = OpenThemeDataForDpi(h, L"Button", dpi);
    if (th) GetThemePartSize(th, dc, BP_CHECKBOX, state, nullptr, TS_DRAW, &box);
    RECT boxRc{rc.left, rc.top + (rc.bottom - rc.top - box.cy) / 2, rc.left + box.cx, 0};
    boxRc.bottom = boxRc.top + box.cy;
    if (th) {
        DrawThemeBackground(th, dc, BP_CHECKBOX, state, &boxRc, nullptr);
        CloseThemeData(th);
    } else {
        DrawFrameControl(dc, &boxRc, DFC_BUTTON, DFCS_BUTTONCHECK | (check == BST_CHECKED ? DFCS_CHECKED : 0) |
                                                     (enabled ? 0 : DFCS_INACTIVE));
    }

    wchar_t text[256] = {};
    GetWindowTextW(h, text, 256);
    HFONT font = reinterpret_cast<HFONT>(SendMessageW(h, WM_GETFONT, 0, 0));
    if (!font && theme) font = theme->Body();
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, enabled ? p.text : p.textDim);
    RECT textRc = rc;
    textRc.left = boxRc.right + MulDiv(8, static_cast<int>(dpi), 96);
    const UINT ui = static_cast<UINT>(SendMessageW(h, WM_QUERYUISTATE, 0, 0));
    UINT fmt = DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS;
    if (ui & UISF_HIDEACCEL) fmt |= DT_HIDEPREFIX;
    DrawTextW(dc, text, -1, &textRc, fmt);
    if (GetFocus() == h && !(ui & UISF_HIDEFOCUS)) {
        RECT measure = textRc;
        DrawTextW(dc, text, -1, &measure, fmt | DT_CALCRECT);
        measure.top = textRc.top + (textRc.bottom - textRc.top - (measure.bottom - measure.top)) / 2 - 1;
        measure.bottom = measure.top + (measure.bottom - measure.top) + 2;
        measure.left -= 2;
        measure.right = (std::min)(measure.right + 2, rc.right);
        SetTextColor(dc, p.text);
        SetBkColor(dc, p.window);
        DrawFocusRect(dc, &measure);
    }
    SelectObject(dc, old);
}

LRESULT CALLBACK CheckboxProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
    const Theme* theme = reinterpret_cast<const Theme*>(ref);
    switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            HDC mem = nullptr;
            HPAINTBUFFER buf = BeginBufferedPaint(dc, &rc, BPBF_COMPATIBLEBITMAP, nullptr, &mem);
            if (buf && mem) {
                PaintCheckbox(h, mem, theme);
                EndBufferedPaint(buf, TRUE);
            } else {
                PaintCheckbox(h, dc, theme);
            }
            EndPaint(h, &ps);
            return 0;
        }
        case WM_PRINTCLIENT:
            PaintCheckbox(h, reinterpret_cast<HDC>(wp), theme);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE:
            if (!GetPropW(h, kHotProp)) {
                SetPropW(h, kHotProp, reinterpret_cast<HANDLE>(1));
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, h, 0};
                TrackMouseEvent(&tme);
                InvalidateRect(h, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE:
            RemovePropW(h, kHotProp);
            InvalidateRect(h, nullptr, FALSE);
            break;
        case WM_NCDESTROY:
            RemovePropW(h, kHotProp);
            RemoveWindowSubclass(h, CheckboxProc, kCheckboxSubclass);
            break;
        case WM_ENABLE:
        case WM_SETTEXT:
        case BM_SETCHECK:
        case BM_SETSTATE:
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
        case WM_UPDATEUISTATE: {
            // The default handlers paint directly with the light theme; repaint ours afterwards.
            const LRESULT r = DefSubclassProc(h, msg, wp, lp);
            InvalidateRect(h, nullptr, FALSE);
            return r;
        }
    }
    return DefSubclassProc(h, msg, wp, lp);
}

}  // namespace

const Palette& Colors() {
    static const Palette p{
        RGB(0x17, 0x19, 0x1d),  // window
        RGB(0x25, 0x28, 0x2e),  // surface
        RGB(0x30, 0x34, 0x3b),  // surfaceHot
        RGB(0x3c, 0x41, 0x4a),  // border
        RGB(0xec, 0xee, 0xf1),  // text
        RGB(0x9a, 0xa1, 0xac),  // textDim
        RGB(0x2f, 0x6f, 0xeb),  // accent
        RGB(0x47, 0x82, 0xf2),  // accentHot
        RGB(0xff, 0xff, 0xff),  // accentText
        RGB(0x3f, 0xc1, 0x6b),  // success
        RGB(0xf0, 0xb4, 0x29),  // warning
        RGB(0xef, 0x5a, 0x5a),  // danger
        RGB(0x8a, 0x91, 0x9c),  // neutral
    };
    return p;
}

Theme::~Theme() {
    DestroyFonts();
    if (windowBrush_) DeleteObject(windowBrush_);
    if (surfaceBrush_) DeleteObject(surfaceBrush_);
}

void Theme::DestroyFonts() {
    for (HFONT* f : {&body_, &strong_, &title_, &small_}) {
        if (*f) DeleteObject(*f);
        *f = nullptr;
    }
}

void Theme::SetDpi(UINT dpi) {
    dpi_ = dpi ? dpi : 96;
    DestroyFonts();
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    LOGFONTW base{};
    if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi_)) {
        base = ncm.lfMessageFont;
    } else {
        base.lfHeight = -MulDiv(9, static_cast<int>(dpi_), 72);
        wcscpy_s(base.lfFaceName, L"Segoe UI");
    }
    base.lfQuality = CLEARTYPE_QUALITY;
    body_ = CreateFontIndirectW(&base);
    LOGFONTW lf = base;
    lf.lfWeight = FW_SEMIBOLD;
    strong_ = CreateFontIndirectW(&lf);
    lf.lfHeight = -MulDiv(15, static_cast<int>(dpi_), 72);
    title_ = CreateFontIndirectW(&lf);
    lf = base;
    lf.lfHeight = MulDiv(base.lfHeight, 9, 10);
    small_ = CreateFontIndirectW(&lf);
    if (!windowBrush_) windowBrush_ = CreateSolidBrush(Colors().window);
    if (!surfaceBrush_) surfaceBrush_ = CreateSolidBrush(Colors().surface);
}

void EnableDarkTitleBar(HWND hwnd) {
    const BOOL dark = TRUE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE (20): Windows 10 20H1+ and Windows 11.
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
}

void ApplyDarkControl(HWND control) {
    wchar_t cls[64] = {};
    GetClassNameW(control, cls, 64);
    if (_wcsicmp(cls, WC_COMBOBOXW) == 0 || _wcsicmp(cls, WC_EDITW) == 0) {
        SetWindowTheme(control, L"DarkMode_CFD", nullptr);
    } else if (_wcsicmp(cls, WC_LISTVIEWW) == 0) {
        SetWindowTheme(control, L"DarkMode_Explorer", nullptr);
        if (HWND header = ListView_GetHeader(control)) SetWindowTheme(header, L"DarkMode_ItemsView", nullptr);
        const Palette& p = Colors();
        ListView_SetBkColor(control, p.surface);
        ListView_SetTextBkColor(control, p.surface);
        ListView_SetTextColor(control, p.text);
    } else {
        SetWindowTheme(control, L"DarkMode_Explorer", nullptr);
    }
}

void MakeDarkCheckbox(HWND checkbox, const Theme* theme) {
    SetWindowTheme(checkbox, L"DarkMode_Explorer", nullptr);
    SetWindowSubclass(checkbox, CheckboxProc, kCheckboxSubclass, reinterpret_cast<DWORD_PTR>(theme));
}

void TrackButtonHover(HWND button) { SetWindowSubclass(button, HoverProc, kHoverSubclass, 0); }

bool IsButtonHot(HWND button) { return GetPropW(button, kHotProp) != nullptr; }

void DrawButton(const DRAWITEMSTRUCT* dis, const Theme& theme, bool primary) {
    const Palette& p = Colors();
    HDC dc = dis->hDC;
    RECT rc = dis->rcItem;
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool focus = (dis->itemState & ODS_FOCUS) != 0 && !(dis->itemState & ODS_NOFOCUSRECT);
    const bool hot = IsButtonHot(dis->hwndItem);

    HBRUSH bg = CreateSolidBrush(p.window);
    FillRect(dc, &rc, bg);
    DeleteObject(bg);

    COLORREF fill, border, text;
    if (primary) {
        fill = disabled ? p.surface : (pressed || hot) ? p.accentHot : p.accent;
        border = fill;
        text = disabled ? p.textDim : p.accentText;
    } else {
        fill = disabled ? p.window : (pressed || hot) ? p.surfaceHot : p.surface;
        border = p.border;
        text = disabled ? p.textDim : p.text;
    }
    const int radius = theme.Scale(6);
    HBRUSH fb = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, focus ? p.text : border);
    HGDIOBJ ob = SelectObject(dc, fb);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, rc.left, rc.top, rc.right, rc.bottom, radius, radius);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(fb);
    DeleteObject(pen);

    wchar_t label[128] = {};
    GetWindowTextW(dis->hwndItem, label, 128);
    HGDIOBJ of = SelectObject(dc, primary ? theme.Strong() : theme.Body());
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text);
    UINT fmt = DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_END_ELLIPSIS;
    if (dis->itemState & ODS_NOACCEL) fmt |= DT_HIDEPREFIX;
    if (pressed) OffsetRect(&rc, 0, 1);
    DrawTextW(dc, label, -1, &rc, fmt);
    SelectObject(dc, of);
}

HBRUSH HandleCtlColor(UINT msg, HDC dc, HWND control, const Theme& theme, COLORREF textOverride) {
    const Palette& p = Colors();
    switch (msg) {
        case WM_CTLCOLORSTATIC: {
            // Read-only edits report as static; give them the input surface.
            wchar_t cls[16] = {};
            GetClassNameW(control, cls, 16);
            const bool edit = _wcsicmp(cls, L"Edit") == 0;
            SetTextColor(dc, textOverride != CLR_INVALID ? textOverride : IsWindowEnabled(control) ? p.text : p.textDim);
            SetBkColor(dc, edit ? p.surface : p.window);
            return edit ? theme.SurfaceBrush() : theme.WindowBrush();
        }
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
            SetTextColor(dc, p.text);
            SetBkColor(dc, p.surface);
            return theme.SurfaceBrush();
        case WM_CTLCOLORDLG:
        case WM_CTLCOLORBTN:
            SetTextColor(dc, p.text);
            SetBkColor(dc, p.window);
            return theme.WindowBrush();
    }
    return nullptr;
}

}  // namespace lc::ui
