#include "ui/ClipGrid.h"

#include <windowsx.h>

#include <algorithm>

namespace lc::ui {
namespace {

constexpr wchar_t kClass[] = L"LiteClipGrid";
constexpr int kMinCardW = 250, kGap = 16, kPad = 20, kTextH = 56;

COLORREF Mix(COLORREF a, COLORREF b, float t) {
    auto ch = [&](int x, int y) { return static_cast<BYTE>(x + (y - x) * t); };
    return RGB(ch(GetRValue(a), GetRValue(b)), ch(GetGValue(a), GetGValue(b)), ch(GetBValue(a), GetBValue(b)));
}

void RoundFill(HDC dc, const RECT& r, int radius, COLORREF fill, COLORREF border) {
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, border);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
    HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, ob);
    SelectObject(dc, op);
}

std::wstring Length(int64_t t) {
    if (t < 0) return L"";
    const int64_t s = (t + 5'000'000) / 10'000'000;
    wchar_t buf[32];
    if (s >= 3600) swprintf_s(buf, L"%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
    else swprintf_s(buf, L"%lld:%02lld", s / 60, s % 60);
    return buf;
}

std::wstring Size(uint64_t b) {
    wchar_t buf[32];
    if (b >= 1024ull * 1024 * 1024) swprintf_s(buf, L"%.1f GB", b / (1024.0 * 1024 * 1024));
    else if (b >= 1024 * 1024) swprintf_s(buf, L"%.0f MB", b / (1024.0 * 1024));
    else swprintf_s(buf, L"%.0f KB", b / 1024.0);
    return buf;
}

std::wstring When(const FILETIME& ft) {
    FILETIME local;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return L"";
    wchar_t d[64] = {}, t[64] = {};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, d, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, t, 64);
    return std::wstring(d) + L" " + t;
}

}  // namespace

ClipGrid::~ClipGrid() {
    if (hwnd_) DestroyWindow(hwnd_);
    if (symbolFont_) DeleteObject(symbolFont_);
    if (iconFont_) DeleteObject(iconFont_);
}

HWND ClipGrid::Create(HWND parent, int id, const Theme* theme) {
    theme_ = theme;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    if (!GetClassInfoExW(inst, kClass, &wc)) {
        wc = WNDCLASSEXW{sizeof(wc)};
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = Proc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
    }
    hwnd_ = CreateWindowExW(0, kClass, L"Clips", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | WS_CLIPSIBLINGS, 0, 0, 10, 10, parent,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, this);
    return hwnd_;
}

void ClipGrid::Reset(const std::vector<edit::ClipEntry>* items, int select, const std::vector<size_t>& marked) {
    items_ = items;
    hover_ = -1;
    selected_ = Count() == 0 ? -1 : std::clamp(select, -1, static_cast<int>(Count()) - 1);
    anchor_ = selected_;
    UpdateScroll();
    if (selected_ >= 0) Select(selected_, true);
    for (size_t i : marked)
        if (i < marked_.size()) marked_[i] = 1;
    Redraw();
    Notify();
}

void ClipGrid::SetMarks(int focus, size_t from, size_t to, bool keepOthers) {
    marked_.resize(Count(), 0);
    if (!keepOthers) std::fill(marked_.begin(), marked_.end(), char{0});
    for (size_t i = std::min(from, to); i <= std::max(from, to) && i < marked_.size(); ++i) marked_[i] = 1;
    selected_ = focus;
    Redraw();
    Notify();
}

void ClipGrid::SelectAll() {
    if (Count() == 0) return;
    SetMarks(selected_ < 0 ? 0 : selected_, 0, Count() - 1, false);
}

std::vector<size_t> ClipGrid::SelectedItems() const {
    std::vector<size_t> out;
    for (size_t i = 0; i < marked_.size() && i < Count(); ++i)
        if (marked_[i]) out.push_back(i);
    return out;
}

void ClipGrid::Redraw() const {
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void ClipGrid::RedrawItem(size_t index) const {
    if (!hwnd_ || index >= Count()) return;
    const RECT r = CardRect(index);
    InvalidateRect(hwnd_, &r, FALSE);
}

void ClipGrid::SetEmptyText(std::wstring text) {
    emptyText_ = std::move(text);
    Redraw();
}

ClipGrid::Metrics ClipGrid::Measure() const {
    Metrics m;
    RECT rc{};
    if (hwnd_) GetClientRect(hwnd_, &rc);
    m.gap = Dip(kGap);
    m.pad = Dip(kPad);
    const int avail = std::max<int>(rc.right - 2 * m.pad, Dip(kMinCardW));
    m.cols = std::max(1, (avail + m.gap) / (Dip(kMinCardW) + m.gap));
    m.cardW = (avail - (m.cols - 1) * m.gap) / m.cols;
    m.thumbH = m.cardW * 9 / 16;
    m.cardH = m.thumbH + Dip(kTextH);
    return m;
}

RECT ClipGrid::CardRect(size_t index) const {
    const Metrics m = Measure();
    const int row = static_cast<int>(index) / m.cols, col = static_cast<int>(index) % m.cols;
    const int x = m.pad + col * (m.cardW + m.gap);
    const int y = m.pad + row * (m.cardH + m.gap) - scrollY_;
    return RECT{x, y, x + m.cardW, y + m.cardH};
}

RECT ClipGrid::TitleRect(size_t index) const {
    const RECT card = CardRect(index);
    const int thumbBottom = card.top + (card.right - card.left) * 9 / 16;
    return RECT{card.left + Dip(8), thumbBottom + Dip(6), card.right - Dip(8), thumbBottom + Dip(32)};
}

RECT ClipGrid::StarRect(const RECT& card) const {
    const int s = Dip(30);
    return RECT{card.right - s - Dip(6), card.top + Dip(6), card.right - Dip(6), card.top + Dip(6) + s};
}

RECT ClipGrid::BinRect(const RECT& card) const {
    const RECT star = StarRect(card);
    const int s = star.right - star.left;
    return RECT{star.left - s - Dip(4), star.top, star.left - Dip(4), star.bottom};
}

int ClipGrid::HitTest(int x, int y) const {
    const Metrics m = Measure();
    const int yy = y + scrollY_ - m.pad, xx = x - m.pad;
    if (xx < 0 || yy < 0) return -1;
    const int col = xx / (m.cardW + m.gap), row = yy / (m.cardH + m.gap);
    if (col >= m.cols || xx % (m.cardW + m.gap) >= m.cardW || yy % (m.cardH + m.gap) >= m.cardH) return -1;
    const size_t index = static_cast<size_t>(row) * m.cols + col;
    return index < Count() ? static_cast<int>(index) : -1;
}

void ClipGrid::UpdateScroll() {
    if (!hwnd_) return;
    const Metrics m = Measure();
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int rows = static_cast<int>((Count() + m.cols - 1) / m.cols);
    const int content = rows > 0 ? 2 * m.pad + rows * m.cardH + (rows - 1) * m.gap : 0;
    SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS | SIF_DISABLENOSCROLL};
    si.nMin = 0;
    si.nMax = std::max(content - 1, 0);
    si.nPage = static_cast<UINT>(std::max<LONG>(rc.bottom, 1));
    scrollY_ = std::clamp(scrollY_, 0, std::max(0, content - static_cast<int>(rc.bottom)));
    si.nPos = scrollY_;
    SetScrollInfo(hwnd_, SB_VERT, &si, TRUE);
}

void ClipGrid::ScrollTo(int y) {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE};
    GetScrollInfo(hwnd_, SB_VERT, &si);
    const int maxPos = std::max(0, si.nMax - static_cast<int>(si.nPage) + 1);
    y = std::clamp(y, 0, maxPos);
    if (y == scrollY_) return;
    scrollY_ = y;
    SetScrollPos(hwnd_, SB_VERT, scrollY_, TRUE);
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void ClipGrid::Select(int index, bool scrollIntoView) {
    if (Count() == 0) index = -1;
    else index = std::clamp(index, 0, static_cast<int>(Count()) - 1);
    const int old = selected_;
    selected_ = index;
    anchor_ = index;
    // A plain selection replaces a multiple one.
    bool hadOthers = false;
    for (size_t i = 0; i < marked_.size(); ++i) hadOthers = hadOthers || (marked_[i] && static_cast<int>(i) != old);
    marked_.assign(Count(), 0);
    if (index >= 0) marked_[static_cast<size_t>(index)] = 1;
    if (hadOthers) Redraw();
    if (old >= 0) RedrawItem(static_cast<size_t>(old));
    if (index >= 0) {
        if (scrollIntoView) {
            RECT rc;
            GetClientRect(hwnd_, &rc);
            const RECT r = CardRect(static_cast<size_t>(index));
            const int pad = Dip(kPad);
            if (r.top < pad) ScrollTo(scrollY_ + r.top - pad);
            else if (r.bottom > rc.bottom - pad) ScrollTo(scrollY_ + r.bottom - rc.bottom + pad);
        }
        RedrawItem(static_cast<size_t>(index));
    }
    if ((old != index || hadOthers) && onSelect) onSelect(index);
}

void ClipGrid::PaintCard(HDC dc, size_t index, const RECT& card) const {
    const Palette& p = Colors();
    const edit::ClipEntry& e = (*items_)[index];
    const bool sel = IsSelected(index);
    const bool hot = static_cast<int>(index) == hover_;
    const int radius = Dip(10);
    const bool focused = GetFocus() == hwnd_;
    RoundFill(dc, card, radius, hot ? p.surfaceHot : p.surface, sel ? (focused ? p.accent : p.textDim) : (hot ? p.border : p.surface));
    if (sel) {
        RECT inner{card.left + 1, card.top + 1, card.right - 1, card.bottom - 1};
        SetDCPenColor(dc, focused ? p.accent : p.textDim);
        HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        RoundRect(dc, inner.left, inner.top, inner.right, inner.bottom, radius, radius);
        SelectObject(dc, ob);
        SelectObject(dc, op);
    }

    // Thumbnail (aspect kept, letterboxed), clipped to a rounded rectangle.
    const int inset = Dip(sel ? 3 : 1);
    RECT thumb{card.left + inset, card.top + inset, card.right - inset, card.top + (card.right - card.left) * 9 / 16};
    HRGN clip = CreateRoundRectRgn(thumb.left, thumb.top, thumb.right + 1, thumb.bottom + radius, radius, radius);
    HRGN rectClip = CreateRectRgn(thumb.left, thumb.top, thumb.right, thumb.bottom);
    CombineRgn(clip, clip, rectClip, RGN_AND);
    DeleteObject(rectClip);
    SelectClipRgn(dc, clip);
    SetDCBrushColor(dc, RGB(8, 8, 10));
    FillRect(dc, &thumb, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    HBITMAP bmp = thumbnail ? thumbnail(index) : nullptr;
    BITMAP bm{};
    if (bmp && GetObjectW(bmp, sizeof(bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0) {
        const int tw = thumb.right - thumb.left, th = thumb.bottom - thumb.top;
        int w = tw, h = static_cast<int>(static_cast<int64_t>(tw) * bm.bmHeight / bm.bmWidth);
        if (h > th) {
            h = th;
            w = static_cast<int>(static_cast<int64_t>(th) * bm.bmWidth / bm.bmHeight);
        }
        HDC mem = CreateCompatibleDC(dc);
        HGDIOBJ old = SelectObject(mem, bmp);
        SetStretchBltMode(dc, HALFTONE);
        SetBrushOrgEx(dc, 0, 0, nullptr);
        StretchBlt(dc, thumb.left + (tw - w) / 2, thumb.top + (th - h) / 2, w, h, mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
        SelectObject(mem, old);
        DeleteDC(mem);
    } else {
        SetTextColor(dc, p.textDim);
        SetBkMode(dc, TRANSPARENT);
        HGDIOBJ of = SelectObject(dc, symbolFont_ ? symbolFont_ : theme_->Title());
        DrawTextW(dc, L"\u25B6", -1, &thumb, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, of);
    }
    SelectClipRgn(dc, nullptr);
    DeleteObject(clip);

    SetBkMode(dc, TRANSPARENT);
    // Length badge.
    const std::wstring len = Length(e.duration);
    if (!len.empty()) {
        HGDIOBJ of = SelectObject(dc, theme_->Strong());
        SIZE sz{};
        GetTextExtentPoint32W(dc, len.c_str(), static_cast<int>(len.size()), &sz);
        RECT b{thumb.right - sz.cx - Dip(18), thumb.bottom - sz.cy - Dip(14), thumb.right - Dip(8), thumb.bottom - Dip(8)};
        RoundFill(dc, b, Dip(6), RGB(15, 15, 18), RGB(15, 15, 18));
        SetTextColor(dc, RGB(240, 240, 245));
        DrawTextW(dc, len.c_str(), -1, &b, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, of);
    }
    // "Edited" pill.
    if (e.edited) {
        HGDIOBJ of = SelectObject(dc, theme_->Small());
        RECT b{thumb.left + Dip(8), thumb.top + Dip(8), thumb.left + Dip(62), thumb.top + Dip(28)};
        RoundFill(dc, b, Dip(6), p.accent, p.accent);
        SetTextColor(dc, p.accentText);
        DrawTextW(dc, L"Edited", -1, &b, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, of);
    }
    // Favorite star: always shown when set, outline on hover to set it.
    if (e.favorite || hot) {
        const RECT s = StarRect(card);
        if (hot && hoverStar_) RoundFill(dc, s, Dip(8), RGB(15, 15, 18), RGB(15, 15, 18));
        HGDIOBJ of = SelectObject(dc, symbolFont_ ? symbolFont_ : theme_->Title());
        SetTextColor(dc, e.favorite ? RGB(255, 196, 61) : RGB(235, 235, 240));
        RECT tr = s;
        DrawTextW(dc, e.favorite ? L"\u2605" : L"\u2606", -1, &tr, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, of);
    }
    // Delete (bin) button on hover.
    if (hot) {
        const RECT b = BinRect(card);
        const COLORREF bg = hoverBin_ ? RGB(196, 43, 28) : RGB(15, 15, 18);
        RoundFill(dc, b, Dip(8), bg, bg);
        HGDIOBJ of = SelectObject(dc, iconFont_ ? iconFont_ : theme_->Body());
        SetTextColor(dc, RGB(240, 240, 245));
        RECT tr = b;
        DrawTextW(dc, iconFont_ ? L"\uE74D" : L"X", -1, &tr, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        SelectObject(dc, of);
    }

    // Text: name, then game - date - size.
    RECT t1{card.left + Dip(12), thumb.bottom + Dip(8), card.right - Dip(12), thumb.bottom + Dip(30)};
    HGDIOBJ of = SelectObject(dc, theme_->Strong());
    SetTextColor(dc, p.text);
    DrawTextW(dc, e.title.c_str(), -1, &t1, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, theme_->Small());
    SetTextColor(dc, p.textDim);
    RECT t2{t1.left, t1.bottom, card.right - Dip(12), card.bottom - Dip(6)};
    const std::wstring size = Size(e.bytes);
    DrawTextW(dc, size.c_str(), -1, &t2, DT_SINGLELINE | DT_RIGHT | DT_VCENTER | DT_NOPREFIX);
    SIZE sz{};
    GetTextExtentPoint32W(dc, size.c_str(), static_cast<int>(size.size()), &sz);
    t2.right -= sz.cx + Dip(10);
    const std::wstring info = (e.game.empty() ? std::wstring() : e.game + L"  \u00B7  ") + When(e.modified);
    DrawTextW(dc, info.c_str(), -1, &t2, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, of);
}

LRESULT CALLBACK ClipGrid::Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ClipGrid* self = reinterpret_cast<ClipGrid*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = static_cast<ClipGrid*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        self->hwnd_ = nullptr;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return self->Handle(msg, wp, lp);
}

LRESULT ClipGrid::Handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd_, &ps);
            RECT rc;
            GetClientRect(hwnd_, &rc);
            const UINT dpi = theme_ ? theme_->Dpi() : 96;
            if (!symbolFont_ || symbolDpi_ != dpi) {
                if (symbolFont_) DeleteObject(symbolFont_);
                symbolFont_ = CreateFontW(-Dip(22), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                          CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI Symbol");
                // Bin glyph (E74D "Delete"): Segoe Fluent Icons on Windows 11, MDL2 Assets on 10.
                if (iconFont_) DeleteObject(iconFont_);
                iconFont_ = nullptr;
                for (const wchar_t* face : {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}) {
                    HFONT f = CreateFontW(-Dip(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                          CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
                    HDC probe = GetDC(hwnd_);
                    HGDIOBJ o = SelectObject(probe, f);
                    wchar_t name[LF_FACESIZE] = {};
                    GetTextFaceW(probe, LF_FACESIZE, name);
                    SelectObject(probe, o);
                    ReleaseDC(hwnd_, probe);
                    if (_wcsicmp(name, face) == 0) {
                        iconFont_ = f;
                        break;
                    }
                    DeleteObject(f);
                }
                symbolDpi_ = dpi;
            }
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, std::max<LONG>(rc.right, 1), std::max<LONG>(rc.bottom, 1));
            HGDIOBJ old = SelectObject(mem, bmp);
            SetDCBrushColor(mem, Colors().window);
            FillRect(mem, &rc, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            if (Count() == 0) {
                SetBkMode(mem, TRANSPARENT);
                SetTextColor(mem, Colors().textDim);
                HGDIOBJ of = SelectObject(mem, theme_->Body());
                RECT tr{Dip(40), Dip(60), rc.right - Dip(40), rc.bottom};
                DrawTextW(mem, emptyText_.c_str(), -1, &tr, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
                SelectObject(mem, of);
            } else {
                size_t first = SIZE_MAX, last = 0;
                for (size_t i = 0; i < Count(); ++i) {
                    const RECT r = CardRect(i);
                    if (r.bottom < ps.rcPaint.top) continue;
                    if (r.top > ps.rcPaint.bottom) break;
                    PaintCard(mem, i, r);
                    first = std::min(first, i);
                    last = std::max(last, i);
                }
                if (first != SIZE_MAX && onVisible) onVisible(first, last);
            }
            BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
                   mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_SIZE:
            UpdateScroll();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            if (selected_ >= 0) RedrawItem(static_cast<size_t>(selected_));
            return 0;
        case WM_VSCROLL: {
            SCROLLINFO si{sizeof(si), SIF_ALL};
            GetScrollInfo(hwnd_, SB_VERT, &si);
            int y = scrollY_;
            const int line = Dip(60);
            switch (LOWORD(wp)) {
                case SB_LINEUP: y -= line; break;
                case SB_LINEDOWN: y += line; break;
                case SB_PAGEUP: y -= static_cast<int>(si.nPage); break;
                case SB_PAGEDOWN: y += static_cast<int>(si.nPage); break;
                case SB_THUMBTRACK:
                case SB_THUMBPOSITION: y = si.nTrackPos; break;
                case SB_TOP: y = 0; break;
                case SB_BOTTOM: y = si.nMax; break;
            }
            ScrollTo(y);
            return 0;
        }
        case WM_MOUSEWHEEL:
            ScrollTo(scrollY_ - GET_WHEEL_DELTA_WPARAM(wp) * Dip(120) / WHEEL_DELTA);
            return 0;
        case WM_MOUSEMOVE: {
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            const int hit = HitTest(x, y);
            bool star = false, bin = false;
            if (hit >= 0) {
                const RECT card = CardRect(static_cast<size_t>(hit));
                const RECT s = StarRect(card), b = BinRect(card);
                star = PtInRect(&s, POINT{x, y}) != FALSE;
                bin = PtInRect(&b, POINT{x, y}) != FALSE;
            }
            if (hit != hover_ || star != hoverStar_ || bin != hoverBin_) {
                if (hover_ >= 0) RedrawItem(static_cast<size_t>(hover_));
                hover_ = hit;
                hoverStar_ = star;
                hoverBin_ = bin;
                if (hover_ >= 0) RedrawItem(static_cast<size_t>(hover_));
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
                TrackMouseEvent(&tme);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (hover_ >= 0) RedrawItem(static_cast<size_t>(hover_));
            hover_ = -1;
            hoverStar_ = false;
            hoverBin_ = false;
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && hover_ >= 0) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            SetFocus(hwnd_);
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            const int hit = HitTest(x, y);
            if (hit < 0) return 0;
            const RECT card = CardRect(static_cast<size_t>(hit));
            const RECT s = StarRect(card), b = BinRect(card);
            if (PtInRect(&s, POINT{x, y})) {
                if (onToggleFavorite) onToggleFavorite(static_cast<size_t>(hit));
                return 0;
            }
            if (PtInRect(&b, POINT{x, y})) {
                if (onDelete) onDelete(static_cast<size_t>(hit));
                return 0;
            }
            const bool ctrl = (wp & MK_CONTROL) != 0, shift = (wp & MK_SHIFT) != 0;
            if (shift && anchor_ >= 0) {
                SetMarks(hit, static_cast<size_t>(anchor_), static_cast<size_t>(hit), ctrl);
            } else if (ctrl) {
                marked_.resize(Count(), 0);
                marked_[static_cast<size_t>(hit)] ^= 1;
                selected_ = hit;
                anchor_ = hit;
                Redraw();
                Notify();
            } else {
                Select(hit);
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            const int hit = HitTest(x, y);
            if (hit < 0) return 0;
            const RECT card = CardRect(static_cast<size_t>(hit));
            const RECT s = StarRect(card), b = BinRect(card);
            if (PtInRect(&s, POINT{x, y}) || PtInRect(&b, POINT{x, y})) return 0;
            Select(hit);
            if (onOpen) onOpen(static_cast<size_t>(hit));
            return 0;
        }
        case WM_RBUTTONDOWN: {
            SetFocus(hwnd_);
            const int hit = HitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            // Right-click inside a multiple selection keeps it (the menu acts on all of them).
            if (hit >= 0 && !IsSelected(static_cast<size_t>(hit))) Select(hit, false);
            else if (hit >= 0) {
                selected_ = hit;
                Redraw();
            }
            return 0;
        }
        case WM_CONTEXTMENU: {
            if (selected_ < 0 || !onContextMenu) return 0;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (pt.x == -1 && pt.y == -1) {  // keyboard: at the selected card
                const RECT r = CardRect(static_cast<size_t>(selected_));
                pt = POINT{r.left + Dip(24), r.top + Dip(24)};
                ClientToScreen(hwnd_, &pt);
            }
            onContextMenu(static_cast<size_t>(selected_), pt);
            return 0;
        }
        case WM_GETDLGCODE:
            return DLGC_WANTARROWS | (wp == VK_RETURN ? DLGC_WANTALLKEYS : 0);
        case WM_KEYDOWN: {
            const Metrics m = Measure();
            const int n = static_cast<int>(Count());
            if (n == 0) return 0;
            RECT rc;
            GetClientRect(hwnd_, &rc);
            const int perPage = std::max(1, static_cast<int>(rc.bottom) / (m.cardH + m.gap)) * m.cols;
            const int cur = selected_ < 0 ? 0 : selected_;
            switch (wp) {
                case VK_LEFT: Select(std::max(0, cur - 1)); return 0;
                case VK_RIGHT: Select(std::min(n - 1, selected_ < 0 ? 0 : cur + 1)); return 0;
                case VK_UP: Select(std::max(0, cur - m.cols)); return 0;
                case VK_DOWN: Select(std::min(n - 1, selected_ < 0 ? 0 : cur + m.cols)); return 0;
                case VK_HOME: Select(0); return 0;
                case VK_END: Select(n - 1); return 0;
                case VK_PRIOR: Select(std::max(0, cur - perPage)); return 0;
                case VK_NEXT: Select(std::min(n - 1, cur + perPage)); return 0;
                case 'A':
                    if (GetKeyState(VK_CONTROL) < 0) {
                        SelectAll();
                        return 0;
                    }
                    if (onKey) onKey(static_cast<UINT>(wp));
                    return 0;
                case VK_RETURN:
                    if (selected_ >= 0 && onOpen) onOpen(static_cast<size_t>(selected_));
                    return 0;
                default:
                    if (onKey) onKey(static_cast<UINT>(wp));
                    return 0;
            }
        }
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace lc::ui
