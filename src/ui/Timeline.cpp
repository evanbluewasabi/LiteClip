#include "ui/Timeline.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>

namespace lc::ui {
namespace {

constexpr wchar_t kClass[] = L"LiteClipTimeline";
constexpr int kMarginX = 10;  // DIP: room for the playhead handle at the ends

COLORREF Mix(COLORREF a, COLORREF b, float t) {
    auto ch = [&](int x, int y) { return static_cast<BYTE>(x + (y - x) * t); };
    return RGB(ch(GetRValue(a), GetRValue(b)), ch(GetGValue(a), GetGValue(b)), ch(GetBValue(a), GetBValue(b)));
}

void Fill(HDC dc, const RECT& r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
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

std::wstring Clock(int64_t t, bool fine) {
    if (t < 0) t = 0;
    const int64_t ms = t / 10'000;
    const int64_t s = ms / 1000;
    wchar_t buf[32];
    if (s >= 3600) swprintf_s(buf, L"%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
    else if (fine) swprintf_s(buf, L"%lld:%02lld.%01lld", s / 60, s % 60, ms % 1000 / 100);
    else swprintf_s(buf, L"%lld:%02lld", s / 60, s % 60);
    return buf;
}

}  // namespace

Timeline::~Timeline() {
    if (hwnd_) DestroyWindow(hwnd_);
}

HWND Timeline::Create(HWND parent, int id, const Theme* theme) {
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
    hwnd_ = CreateWindowExW(0, kClass, L"Timeline", WS_CHILD | WS_VISIBLE | WS_TABSTOP, 0, 0, 10, 10, parent,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, this);
    return hwnd_;
}

void Timeline::SetModel(edit::EditModel* model, int64_t frameDuration) {
    model_ = model;
    frame_ = std::max<int64_t>(frameDuration, 10'000);
    selected_ = -1;
    playhead_ = 0;
    drag_ = Drag::None;
    ZoomToFit();
}

void Timeline::SetTracks(std::vector<TrackView> tracks) {
    tracks_ = std::move(tracks);
    peaks_.assign(tracks_.size(), {});
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Timeline::SetTrackHeight(int dip) {
    dip = std::clamp(dip, kMinTrackH, kTrackH);
    if (dip == trackH_) return;
    trackH_ = dip;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Timeline::SetPeaks(size_t track, std::vector<float> peaks) {
    if (track >= peaks_.size()) return;
    peaks_[track] = std::move(peaks);
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Timeline::SetPlayhead(int64_t t) {
    if (!model_) return;
    t = std::clamp<int64_t>(t, 0, model_->SourceDuration());
    if (t == playhead_) return;
    const int oldX = X(playhead_);
    playhead_ = t;
    // Keep the playhead visible while playing when zoomed in.
    if (viewLen_ < model_->SourceDuration() && (t < viewStart_ || t > viewStart_ + viewLen_)) {
        viewStart_ = t - viewLen_ / 10;
        ClampView();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    const int newX = X(playhead_);
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int pad = Dip(8);
    RECT a{std::min(oldX, newX) - pad, 0, std::max(oldX, newX) + pad, rc.bottom};
    InvalidateRect(hwnd_, &a, FALSE);
}

void Timeline::SelectSegment(int index) {
    if (selected_ == index) return;
    selected_ = index;
    InvalidateRect(hwnd_, nullptr, FALSE);
    Notify(kTimelineSelection);
}

void Timeline::ModelChanged() {
    if (model_ && selected_ >= static_cast<int>(model_->Segments().size())) selected_ = -1;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Timeline::ZoomToFit() {
    viewStart_ = 0;
    viewLen_ = model_ ? std::max<int64_t>(model_->SourceDuration(), 1) : 1;
    if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
}

void Timeline::Zoom(double factor, int64_t around) {
    if (!model_) return;
    const int64_t total = std::max<int64_t>(model_->SourceDuration(), 1);
    const int64_t minLen = std::min<int64_t>(total, 10'000'000);  // at most 1 s across the width
    const int64_t newLen = std::clamp<int64_t>(static_cast<int64_t>(viewLen_ / factor), minLen, total);
    const double rel = viewLen_ > 0 ? static_cast<double>(around - viewStart_) / static_cast<double>(viewLen_) : 0.5;
    viewStart_ = around - static_cast<int64_t>(rel * static_cast<double>(newLen));
    viewLen_ = newLen;
    ClampView();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void Timeline::ClampView() {
    const int64_t total = model_ ? std::max<int64_t>(model_->SourceDuration(), 1) : 1;
    viewLen_ = std::clamp<int64_t>(viewLen_, 1, total);
    viewStart_ = std::clamp<int64_t>(viewStart_, 0, total - viewLen_);
}

RECT Timeline::Area() const {
    RECT rc;
    GetClientRect(hwnd_, &rc);
    rc.left += Dip(kMarginX);
    rc.right -= Dip(kMarginX);
    if (rc.right <= rc.left) rc.right = rc.left + 1;
    return rc;
}

int Timeline::X(int64_t t) const {
    const RECT a = Area();
    const double f = viewLen_ > 0 ? static_cast<double>(t - viewStart_) / static_cast<double>(viewLen_) : 0;
    return a.left + static_cast<int>(std::lround(f * (a.right - a.left)));
}

int64_t Timeline::T(int x) const {
    const RECT a = Area();
    const double f = static_cast<double>(x - a.left) / std::max<LONG>(a.right - a.left, 1);
    const int64_t total = model_ ? model_->SourceDuration() : 0;
    return std::clamp<int64_t>(viewStart_ + static_cast<int64_t>(f * static_cast<double>(viewLen_)), 0, total);
}

int Timeline::HitEdge(int x, int y, bool* startEdge) const {
    if (!model_) return -1;
    const int top = Dip(kRulerH), bottom = top + Dip(kVideoH);
    if (y < top || y >= bottom) return -1;
    const int tol = Dip(6);
    int best = -1, bestDist = tol + 1;
    const auto& segs = model_->Segments();
    for (size_t i = 0; i < segs.size(); ++i) {
        const int xs = X(segs[i].start), xe = X(segs[i].end);
        if (std::abs(x - xs) < bestDist) { best = static_cast<int>(i); bestDist = std::abs(x - xs); *startEdge = true; }
        if (std::abs(x - xe) < bestDist || (std::abs(x - xe) == bestDist && x > xe)) {
            best = static_cast<int>(i);
            bestDist = std::abs(x - xe);
            *startEdge = false;
        }
    }
    return best;
}

void Timeline::Notify(WPARAM code) {
    SendMessageW(GetParent(hwnd_), kTimelineMsg, code, reinterpret_cast<LPARAM>(hwnd_));
}

void Timeline::Paint(HDC dc, const RECT& rc) {
    const Palette& p = Colors();
    Fill(dc, rc, p.window);
    if (!model_) return;
    const RECT a = Area();
    SetBkMode(dc, TRANSPARENT);
    HGDIOBJ oldFont = SelectObject(dc, theme_->Small());
    const int64_t total = model_->SourceDuration();
    const auto& segs = model_->Segments();

    // Ruler: pick a tick step giving ~90 DIP between labels.
    {
        const int rulerH = Dip(kRulerH);
        static const int64_t steps[] = {1'000'000, 2'000'000, 5'000'000, 10'000'000, 20'000'000, 50'000'000, 100'000'000,
                                        150'000'000, 300'000'000, 600'000'000, 1'200'000'000, 3'000'000'000,
                                        6'000'000'000, 18'000'000'000, 36'000'000'000};
        const double pxPerTick = static_cast<double>(a.right - a.left) / static_cast<double>(std::max<int64_t>(viewLen_, 1));
        int64_t step = steps[std::size(steps) - 1];
        for (int64_t s : steps)
            if (s * pxPerTick >= Dip(90)) { step = s; break; }
        const bool fine = step < 10'000'000;
        SetTextColor(dc, p.textDim);
        for (int64_t t = (viewStart_ / step) * step; t <= viewStart_ + viewLen_; t += step) {
            const int x = X(t);
            if (x < a.left - 1) continue;
            RECT tick{x, rulerH - Dip(8), x + 1, rulerH - 2};
            Fill(dc, tick, p.border);
            for (int k = 1; k < 5; ++k) {
                const int xm = X(t + step * k / 5);
                RECT minor{xm, rulerH - Dip(4), xm + 1, rulerH - 2};
                if (xm < a.right) Fill(dc, minor, p.border);
            }
            const std::wstring label = Clock(t, fine);
            RECT tr{x + Dip(3), 0, x + Dip(80), rulerH - Dip(6)};
            DrawTextW(dc, label.c_str(), -1, &tr, DT_SINGLELINE | DT_LEFT | DT_BOTTOM | DT_NOPREFIX);
        }
    }

    // Video row: removed parts hatched, kept parts as blocks.
    const int vTop = Dip(kRulerH), vBottom = vTop + Dip(kVideoH);
    {
        RECT row{X(0), vTop, X(total), vBottom};
        Fill(dc, row, Mix(p.window, p.surface, 0.6f));
        // Diagonal stripes over the removed background.
        HPEN stripe = CreatePen(PS_SOLID, 1, Mix(p.window, p.border, 0.7f));
        HGDIOBJ op = SelectObject(dc, stripe);
        HRGN clip = CreateRectRgn(std::max(row.left, a.left - Dip(kMarginX)), row.top, std::min(row.right, a.right + Dip(kMarginX)), row.bottom);
        SelectClipRgn(dc, clip);
        for (int x = row.left - (vBottom - vTop); x < row.right; x += Dip(8)) {
            MoveToEx(dc, x, vBottom, nullptr);
            LineTo(dc, x + (vBottom - vTop), vTop);
        }
        SelectClipRgn(dc, nullptr);
        DeleteObject(clip);
        SelectObject(dc, op);
        DeleteObject(stripe);

        for (size_t i = 0; i < segs.size(); ++i) {
            RECT r{X(segs[i].start), vTop + Dip(2), X(segs[i].end), vBottom - Dip(2)};
            if (r.right <= r.left) r.right = r.left + 1;
            const bool sel = static_cast<int>(i) == selected_;
            const COLORREF fill = sel ? Mix(p.accent, p.window, 0.15f) : Mix(p.accent, p.window, 0.45f);
            RoundFill(dc, r, Dip(8), fill, sel ? p.text : Mix(p.accent, p.window, 0.2f));
            // Trim handles.
            for (int side = 0; side < 2; ++side) {
                const bool hot = hoverEdge_ == static_cast<int>(i) && hoverStartEdge_ == (side == 0);
                const int hx = side == 0 ? r.left : r.right;
                RECT h{side == 0 ? hx : hx - Dip(5), r.top + Dip(10), side == 0 ? hx + Dip(5) : hx, r.bottom - Dip(10)};
                if (h.bottom > h.top) RoundFill(dc, h, Dip(3), hot ? p.text : Mix(p.text, fill, 0.4f), hot ? p.text : Mix(p.text, fill, 0.4f));
            }
            // Length of the part.
            if (r.right - r.left > Dip(60)) {
                SetTextColor(dc, p.accentText);
                RECT tr{r.left + Dip(10), r.top, r.right - Dip(10), r.bottom};
                const std::wstring label = Clock(segs[i].Length(), true);
                DrawTextW(dc, label.c_str(), -1, &tr, DT_SINGLELINE | DT_LEFT | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
            }
        }
    }

    // Audio rows.
    for (size_t ti = 0; ti < tracks_.size(); ++ti) {
        const int top = Dip(Timeline::RowTop(ti, trackH_)), bottom = top + Dip(trackH_);
        const TrackView& tv = tracks_[ti];
        const bool muted = model_ && ti < model_->TrackCount() && model_->Track(ti).muted;
        const float vol = model_ && ti < model_->TrackCount() ? model_->Track(ti).volume : 1.0f;
        RECT row{X(0), top, X(total), bottom};
        RoundFill(dc, row, Dip(6), Mix(p.window, p.surface, 0.7f), Mix(p.window, p.surface, 0.7f));
        const int mid = (top + bottom) / 2, half = (bottom - top) / 2 - Dip(3);
        const auto& pk = ti < peaks_.size() ? peaks_[ti] : std::vector<float>{};
        if (!pk.empty()) {
            for (int x = std::max<int>(a.left, X(0)); x < std::min<int>(a.right, X(total)); ++x) {
                const int64_t t0 = T(x), t1 = std::max(T(x + 1), t0 + 1);
                const size_t i0 = static_cast<size_t>(t0 / 100'000), i1 = std::min(pk.size(), static_cast<size_t>(t1 / 100'000) + 1);
                if (i0 >= pk.size()) break;
                float v = 0;
                for (size_t i = i0; i < i1; ++i) v = std::max(v, pk[i]);
                v = std::min(1.0f, v * vol);
                // sqrt scale: quiet sounds stay visible.
                const int h = std::max(1, static_cast<int>(std::sqrt(v) * half));
                const bool kept = edit::SegmentAt(segs, t0) >= 0;
                COLORREF c = muted ? p.neutral : tv.color;
                if (!kept) c = Mix(c, p.window, 0.7f);
                RECT bar{x, mid - h, x + 1, mid + h};
                Fill(dc, bar, c);
            }
        }
        if (muted) {
            // A small pill so the label stays readable over the waveform.
            SIZE ext{};
            GetTextExtentPoint32W(dc, L"Muted", 5, &ext);
            const int x0 = std::max<int>(a.left, X(0)) + Dip(8), cy = (top + bottom) / 2;
            RECT pill{x0, cy - ext.cy / 2 - Dip(2), x0 + ext.cx + Dip(14), cy + (ext.cy + 1) / 2 + Dip(2)};
            RoundFill(dc, pill, Dip(8), p.window, p.border);
            SetTextColor(dc, p.textDim);
            DrawTextW(dc, L"Muted", -1, &pill, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
        }
    }

    // Playhead.
    {
        const int x = X(playhead_);
        if (x >= a.left - Dip(kMarginX) && x <= a.right + Dip(kMarginX)) {
            RECT line{x, Dip(4), x + std::max(1, Dip(2)) , rc.bottom};
            Fill(dc, line, p.text);
            POINT tri[3] = {{x - Dip(6), Dip(2)}, {x + Dip(7), Dip(2)}, {x + 1, Dip(12)}};
            SetDCBrushColor(dc, p.text);
            SetDCPenColor(dc, p.text);
            HGDIOBJ ob = SelectObject(dc, GetStockObject(DC_BRUSH));
            HGDIOBJ op = SelectObject(dc, GetStockObject(DC_PEN));
            Polygon(dc, tri, 3);
            SelectObject(dc, ob);
            SelectObject(dc, op);
        }
    }
    // Focus cue.
    if (GetFocus() == hwnd_) {
        RECT f = rc;
        SetDCBrushColor(dc, p.border);
        FrameRect(dc, &f, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    }
    SelectObject(dc, oldFont);
}

LRESULT CALLBACK Timeline::Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    Timeline* self = reinterpret_cast<Timeline*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = static_cast<Timeline*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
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

LRESULT Timeline::Handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd_, &ps);
            RECT rc;
            GetClientRect(hwnd_, &rc);
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, std::max<LONG>(rc.right, 1), std::max<LONG>(rc.bottom, 1));
            HGDIOBJ old = SelectObject(mem, bmp);
            Paint(mem, rc);
            BitBlt(dc, ps.rcPaint.left, ps.rcPaint.top, ps.rcPaint.right - ps.rcPaint.left, ps.rcPaint.bottom - ps.rcPaint.top,
                   mem, ps.rcPaint.left, ps.rcPaint.top, SRCCOPY);
            SelectObject(mem, old);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_SIZE:
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_GETDLGCODE:
            return DLGC_WANTARROWS | DLGC_WANTCHARS;
        case WM_KEYDOWN:
        case WM_CHAR:
            // Editor shortcuts are handled by the window that owns the model.
            SendMessageW(GetParent(hwnd_), msg, wp, lp);
            return 0;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK: {
            if (!model_) return 0;
            SetFocus(hwnd_);
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            bool startEdge = false;
            const int edge = HitEdge(x, y, &startEdge);
            SetCapture(hwnd_);
            if (edge >= 0) {
                drag_ = Drag::Edge;
                dragSegment_ = edge;
                dragStartEdge_ = startEdge;
                model_->BeginGesture();
                SelectSegment(edge);
                return 0;
            }
            drag_ = Drag::Seek;
            const int64_t t = T(x);
            const int vTop = Dip(kRulerH), vBottom = vTop + Dip(kVideoH);
            if (y >= vTop && y < vBottom) SelectSegment(edit::SegmentAt(model_->Segments(), t));
            playhead_ = t;
            InvalidateRect(hwnd_, nullptr, FALSE);
            Notify(kTimelineSeek);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!model_) return 0;
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            if (drag_ == Drag::Seek) {
                const int64_t t = T(x);
                if (t != playhead_) {
                    SetPlayhead(t);
                    Notify(kTimelineSeek);
                }
            } else if (drag_ == Drag::Edge) {
                const int64_t t = T(x);
                if (model_->MoveEdge(static_cast<size_t>(dragSegment_), dragStartEdge_, t)) {
                    const auto& s = model_->Segments()[static_cast<size_t>(dragSegment_)];
                    // Show the frame at the edge being dragged.
                    playhead_ = dragStartEdge_ ? s.start : std::max(s.start, s.end - frame_);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    Notify(kTimelineEdited);
                    Notify(kTimelineSeek);
                }
            } else {
                bool startEdge = false;
                const int edge = HitEdge(x, y, &startEdge);
                if (edge != hoverEdge_ || startEdge != hoverStartEdge_) {
                    hoverEdge_ = edge;
                    hoverStartEdge_ = startEdge;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
                TrackMouseEvent(&tme);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            if (hoverEdge_ != -1) {
                hoverEdge_ = -1;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && (hoverEdge_ >= 0 || drag_ == Drag::Edge)) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                return TRUE;
            }
            break;
        case WM_LBUTTONUP:
        case WM_CAPTURECHANGED:
            if (drag_ != Drag::None) {
                const Drag d = drag_;
                drag_ = Drag::None;
                if (msg == WM_LBUTTONUP) ReleaseCapture();
                if (d == Drag::Edge) {
                    model_->EndGesture();
                    Notify(kTimelineEdited);
                }
                Notify(kTimelineSeekDone);
            }
            return 0;
        case WM_MOUSEWHEEL: {
            if (!model_) return 0;
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd_, &pt);
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (GET_KEYSTATE_WPARAM(wp) & MK_CONTROL) {
                Zoom(delta > 0 ? 1.25 : 0.8, T(pt.x));
            } else {
                viewStart_ -= static_cast<int64_t>(static_cast<double>(viewLen_) * delta / WHEEL_DELTA / 10);
                ClampView();
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSEHWHEEL: {
            viewStart_ += static_cast<int64_t>(static_cast<double>(viewLen_) * GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA / 10);
            ClampView();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

}  // namespace lc::ui
