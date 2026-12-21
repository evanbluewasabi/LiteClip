#include "ui/ClipsWindow.h"

#include "core/Log.h"
#include "core/Paths.h"
#include "edit/Waveform.h"
#include "res/resource.h"

#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <set>

namespace lc::ui {
namespace {

constexpr UINT WM_APP_META = WM_APP + 70;
constexpr UINT WM_APP_FOLDER = WM_APP + 71;
constexpr UINT WM_APP_PLAYER = WM_APP + 72;
constexpr UINT WM_APP_WAVE = WM_APP + 73;
constexpr UINT WM_APP_EXPORTED = WM_APP + 74;
constexpr UINT WM_APP_RENAME_END = WM_APP + 75;
constexpr UINT WM_APP_VIDEO_PAINT = WM_APP + 76;
constexpr UINT WM_APP_VIDEO_SIZE = WM_APP + 77;

constexpr UINT_PTR kTimerPosition = 1;
constexpr UINT_PTR kTimerRescan = 2;
constexpr UINT_PTR kTimerProgress = 3;

constexpr wchar_t kVideoClass[] = L"LiteClipVideoView";
constexpr int kMinW = 980, kMinH = 640;
constexpr DWORD kStyle = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
constexpr DWORD kExStyle = WS_EX_CONTROLPARENT | WS_EX_APPWINDOW;

enum FontKind { kBody, kStrong, kTitle, kSmall };

std::wstring Clock(int64_t t, bool tenths) {
    if (t < 0) t = 0;
    const int64_t ms = t / 10'000, s = ms / 1000;
    wchar_t buf[40];
    if (s >= 3600) {
        if (tenths) swprintf_s(buf, L"%lld:%02lld:%02lld.%lld", s / 3600, s / 60 % 60, s % 60, ms % 1000 / 100);
        else swprintf_s(buf, L"%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
    } else if (tenths) {
        swprintf_s(buf, L"%lld:%02lld.%lld", s / 60, s % 60, ms % 1000 / 100);
    } else {
        swprintf_s(buf, L"%lld:%02lld", s / 60, s % 60);
    }
    return buf;
}

std::wstring Megabytes(double bytes) {
    wchar_t buf[32];
    if (bytes >= 1024.0 * 1024 * 1024) swprintf_s(buf, L"%.1f GB", bytes / (1024.0 * 1024 * 1024));
    else swprintf_s(buf, L"%.0f MB", std::max(1.0, bytes / (1024.0 * 1024)));
    return buf;
}

COLORREF TrackColor(const std::wstring& name) {
    const std::wstring k = edit::TrackKind(name);
    if (k == L"game") return RGB(77, 163, 255);
    if (k == L"other") return RGB(178, 132, 255);
    if (k == L"mic") return RGB(60, 201, 140);
    if (IEquals(name, L"Audio")) return RGB(240, 177, 72);
    // Apps (Spotify, Discord, ...): a color picked by name, so an app keeps its color in every clip.
    static constexpr COLORREF kApps[] = {RGB(240, 177, 72), RGB(255, 120, 168), RGB(70, 204, 214), RGB(224, 208, 84),
                                         RGB(255, 140, 100), RGB(150, 212, 90), RGB(130, 170, 255), RGB(220, 150, 255)};
    uint32_t h = 2166136261u;  // FNV-1a
    for (wchar_t c : ToLower(name)) h = (h ^ static_cast<uint32_t>(c)) * 16777619u;
    return kApps[h % std::size(kApps)];
}

std::wstring Key(const std::wstring& path) { return ToLower(path); }

bool IsClass(HWND h, const wchar_t* cls) {
    wchar_t name[64] = {};
    return h && GetClassNameW(h, name, 64) && _wcsicmp(name, cls) == 0;
}

LRESULT CALLBACK VideoProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            SetDCBrushColor(dc, RGB(10, 10, 12));
            FillRect(dc, &ps.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            EndPaint(hwnd, &ps);
            SendMessageW(GetParent(hwnd), WM_APP_VIDEO_PAINT, 0, 0);
            return 0;
        }
        case WM_SIZE:
            SendMessageW(GetParent(hwnd), WM_APP_VIDEO_SIZE, 0, 0);
            return 0;
        case WM_LBUTTONDOWN:
            SendMessageW(GetParent(hwnd), WM_COMMAND, MAKEWPARAM(IDC_ED_PLAY, BN_CLICKED), 0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK RenameEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) {
    HWND owner = reinterpret_cast<HWND>(ref);
    switch (msg) {
        case WM_GETDLGCODE:
            return DLGC_WANTALLKEYS | DefSubclassProc(hwnd, msg, wp, lp);
        case WM_KEYDOWN:
            if (wp == VK_RETURN) { PostMessageW(owner, WM_APP_RENAME_END, 1, 0); return 0; }
            if (wp == VK_ESCAPE) { PostMessageW(owner, WM_APP_RENAME_END, 0, 0); return 0; }
            break;
        case WM_CHAR:
            if (wp == VK_RETURN || wp == VK_ESCAPE) return 0;
            break;
        case WM_KILLFOCUS:
            PostMessageW(owner, WM_APP_RENAME_END, 1, 0);
            break;
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

}  // namespace

ClipsWindow::ClipsWindow(std::function<std::wstring()> folder, std::function<std::wstring()> saveHint,
                         std::function<std::vector<AppVolume>()> appVolumes)
    : folderFn_(std::move(folder)), saveHintFn_(std::move(saveHint)), appVolumesFn_(std::move(appVolumes)) {}

ClipsWindow::~ClipsWindow() { Destroy(); }

// ---------------------------------------------------------------------------------------------
// Window

// Moves keyboard focus only while this window is the active one: SetFocus on an inactive window
// would activate it, taking focus from the game (or whatever the user is in).
void ClipsWindow::FocusControl(HWND control) {
    if (hwnd_ && control && GetForegroundWindow() == hwnd_) SetFocus(control);
}

bool ClipsWindow::EnsureWindow() {
    if (hwnd_) return true;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    if (!GetClassInfoExW(inst, kClipsWindowClass, &wc)) {
        wc = WNDCLASSEXW{sizeof(wc)};
        wc.lpfnWndProc = WndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kClipsWindowClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        LoadIconMetric(inst, MAKEINTRESOURCEW(IDI_APP), LIM_LARGE, &wc.hIcon);
        LoadIconMetric(inst, MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &wc.hIconSm);
        if (!RegisterClassExW(&wc)) return false;
        WNDCLASSEXW vc{sizeof(vc)};
        vc.lpfnWndProc = VideoProc;
        vc.hInstance = inst;
        vc.lpszClassName = kVideoClass;
        vc.hCursor = LoadCursorW(nullptr, IDC_HAND);
        RegisterClassExW(&vc);
    }
    hwnd_ = CreateWindowExW(kExStyle, kClipsWindowClass, L"Clips - LiteClip", kStyle, CW_USEDEFAULT, CW_USEDEFAULT, 800, 600,
                            nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    EnableDarkTitleBar(hwnd_);
    theme_.SetDpi(GetDpiForWindow(hwnd_));

    // Size: 1280x820 DIP, at most 92% of the work area, centered.
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi);
    const int workW = mi.rcWork.right - mi.rcWork.left, workH = mi.rcWork.bottom - mi.rcWork.top;
    RECT rc{0, 0, S(1280), S(820)};
    AdjustWindowRectExForDpi(&rc, kStyle, FALSE, kExStyle, theme_.Dpi());
    const int w = std::min<int>(rc.right - rc.left, workW * 92 / 100), h = std::min<int>(rc.bottom - rc.top, workH * 92 / 100);
    SetWindowPos(hwnd_, nullptr, mi.rcWork.left + (workW - w) / 2, mi.rcWork.top + (workH - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);

    CreateControls();
    favorites_ = std::make_unique<edit::Favorites>(DataDirectory() + L"\\favorites.json");
    StartWorkers();
    SetView(View::Gallery);
    Layout();
    SetTimer(hwnd_, kTimerPosition, 33, nullptr);
    return true;
}

HWND ClipsWindow::Add(const wchar_t* cls, const wchar_t* text, DWORD style, int id, HFONT font) {
    HWND h = CreateWindowExW(0, cls, text, WS_CHILD | style, 0, 0, 10, 10, hwnd_,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : theme_.Body()), FALSE);
    return h;
}

HWND ClipsWindow::AddButton(const wchar_t* text, int id, bool primary) {
    HWND h = Add(WC_BUTTONW, text, (primary ? BS_OWNERDRAW : BS_PUSHBUTTON) | WS_TABSTOP, id);
    if (primary) TrackButtonHover(h);
    else ApplyDarkControl(h);
    return h;
}

void ClipsWindow::CreateControls() {
    // Gallery.
    HWND title = Add(WC_STATICW, L"Clips", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, IDC_CLIPS_TITLE, theme_.Title());
    HWND search = Add(WC_EDITW, L"", ES_AUTOHSCROLL | WS_TABSTOP | WS_BORDER, IDC_CLIPS_SEARCH);
    ApplyDarkControl(search);
    SendMessageW(search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search clips"));
    HWND game = Add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, IDC_CLIPS_GAME);
    ApplyDarkControl(game);
    HWND sort = Add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, IDC_CLIPS_SORT);
    ApplyDarkControl(sort);
    for (const wchar_t* s : {L"Newest first", L"Oldest first", L"Longest first", L"Largest first", L"Name"})
        SendMessageW(sort, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(s));
    SendMessageW(sort, CB_SETCURSEL, 0, 0);
    HWND fav = Add(WC_BUTTONW, L"Favorites only", BS_AUTOCHECKBOX | WS_TABSTOP, IDC_CLIPS_FAVORITES);
    MakeDarkCheckbox(fav, &theme_);
    HWND edit = AddButton(L"Edit clip", IDC_CLIPS_EDIT, true);
    HWND del = AddButton(L"Delete", IDC_CLIPS_DELETE, false);
    HWND folder = AddButton(L"Open folder", IDC_CLIPS_FOLDER, false);
    grid_.Create(hwnd_, IDC_CLIPS_GRID, &theme_);
    ApplyDarkControl(grid_.Hwnd());  // dark scroll bar
    HWND status = Add(WC_STATICW, L"", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, IDC_CLIPS_STATUS, theme_.Small());
    textColors_[status] = Colors().textDim;
    galleryControls_ = {title, search, game, sort, fav, edit, del, folder, grid_.Hwnd(), status};

    grid_.thumbnail = [this](size_t i) -> HBITMAP {
        if (i >= view_list_.size()) return nullptr;
        std::lock_guard lock(metaMutex_);
        auto it = meta_.find(Key(view_list_[i].path));
        return it != meta_.end() ? it->second.thumb : nullptr;
    };
    grid_.onOpen = [this](size_t i) {
        if (i < view_list_.size()) OpenEditor(view_list_[i].path);
    };
    grid_.onSelect = [this](int) { UpdateSelectionButtons(); };
    grid_.onDelete = [this](size_t i) {
        // The bin on a card inside a multiple selection deletes the whole selection.
        if (!grid_.IsSelected(i)) grid_.Select(static_cast<int>(i), false);
        DeleteSelected();
    };
    grid_.onContextMenu = [this](size_t i, POINT pt) { ShowContextMenu(i, pt); };
    grid_.onToggleFavorite = [this](size_t i) { ToggleFavorite(i); };
    grid_.onVisible = [this](size_t first, size_t last) { RequestMetadata(first, last); };
    grid_.onKey = [this](UINT vk) {
        const bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (vk == VK_DELETE) DeleteSelected();
        else if (vk == VK_F2) BeginRename();
        else if (vk == 'C' && ctrl) CopySelected();
        else if (vk == VK_F5) Rescan();
    };

    // Editor.
    std::vector<HWND>& e = editorControls_;
    e.push_back(AddButton(L"\u2190  Clips", IDC_ED_BACK, false));
    e.push_back(AddButton(L"Delete clip", IDC_ED_DELETE_CLIP, false));
    e.push_back(Add(WC_STATICW, L"", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, IDC_ED_TITLE, theme_.Strong()));
    HWND quality = Add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, IDC_ED_QUALITY);
    ApplyDarkControl(quality);
    for (const wchar_t* q : {L"Original quality", L"1080p", L"720p", L"Small file (under 10 MB)"})
        SendMessageW(quality, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(q));
    SendMessageW(quality, CB_SETCURSEL, 0, 0);
    e.push_back(quality);
    e.push_back(AddButton(L"Export", IDC_ED_EXPORT, true));
    e.push_back(AddButton(L"Export as...", IDC_ED_EXPORT_AS, false));
    e.push_back(CreateWindowExW(0, kVideoClass, L"Preview", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 10, 10, hwnd_,
                                reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_ED_VIDEO)), GetModuleHandleW(nullptr), nullptr));
    e.push_back(AddButton(L"Play", IDC_ED_PLAY, true));
    e.push_back(AddButton(L"\u2039", IDC_ED_PREV, false));
    e.push_back(AddButton(L"\u203A", IDC_ED_NEXT, false));
    e.push_back(Add(WC_STATICW, L"", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, IDC_ED_TIME, theme_.Strong()));
    e.push_back(AddButton(L"Trim start", IDC_ED_TRIM_START, false));
    e.push_back(AddButton(L"Trim end", IDC_ED_TRIM_END, false));
    e.push_back(AddButton(L"Split", IDC_ED_SPLIT, false));
    e.push_back(AddButton(L"Delete part", IDC_ED_DELETE, false));
    e.push_back(AddButton(L"Undo", IDC_ED_UNDO, false));
    e.push_back(AddButton(L"Redo", IDC_ED_REDO, false));
    timeline_.Create(hwnd_, IDC_ED_TIMELINE, &theme_);
    e.push_back(timeline_.Hwnd());
    HWND videoLabel = Add(WC_STATICW, L"", SS_LEFT | SS_NOPREFIX, IDC_ED_VIDEO_LABEL, theme_.Small());
    textColors_[videoLabel] = Colors().textDim;
    e.push_back(videoLabel);
    HWND info = Add(WC_STATICW, L"", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS, IDC_ED_INFO, theme_.Small());
    textColors_[info] = Colors().textDim;
    e.push_back(info);
    HWND progress = Add(PROGRESS_CLASSW, L"", PBS_SMOOTH, IDC_ED_PROGRESS);
    SetWindowTheme(progress, L"", L"");
    SendMessageW(progress, PBM_SETRANGE32, 0, 1000);
    SendMessageW(progress, PBM_SETBARCOLOR, 0, Colors().accent);
    SendMessageW(progress, PBM_SETBKCOLOR, 0, Colors().surface);
    AddButton(L"Cancel export", IDC_ED_CANCEL, false);
    AddButton(L"Show in folder", IDC_ED_SHOW, false);
}

void ClipsWindow::ApplyFonts() {
    for (HWND h : {GetDlgItem(hwnd_, IDC_CLIPS_TITLE)}) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.Title()), TRUE);
    for (int id : {IDC_ED_TITLE, IDC_ED_TIME})
        SendMessageW(GetDlgItem(hwnd_, id), WM_SETFONT, reinterpret_cast<WPARAM>(theme_.Strong()), TRUE);
    for (int id : {IDC_CLIPS_STATUS, IDC_ED_VIDEO_LABEL, IDC_ED_INFO})
        SendMessageW(GetDlgItem(hwnd_, id), WM_SETFONT, reinterpret_cast<WPARAM>(theme_.Small()), TRUE);
    for (int id : {IDC_CLIPS_SEARCH, IDC_CLIPS_GAME, IDC_CLIPS_SORT, IDC_CLIPS_FAVORITES, IDC_CLIPS_EDIT, IDC_CLIPS_DELETE,
                   IDC_CLIPS_FOLDER, IDC_ED_BACK, IDC_ED_DELETE_CLIP,
                   IDC_ED_QUALITY, IDC_ED_EXPORT, IDC_ED_EXPORT_AS, IDC_ED_PLAY, IDC_ED_PREV, IDC_ED_NEXT, IDC_ED_TRIM_START,
                   IDC_ED_TRIM_END, IDC_ED_SPLIT, IDC_ED_DELETE, IDC_ED_UNDO, IDC_ED_REDO, IDC_ED_CANCEL, IDC_ED_SHOW})
        SendMessageW(GetDlgItem(hwnd_, id), WM_SETFONT, reinterpret_cast<WPARAM>(theme_.Body()), TRUE);
    for (const auto& r : trackRows_)
        for (HWND h : {r.check, r.label}) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.Body()), TRUE);
}

void ClipsWindow::Layout() {
    if (!hwnd_) return;
    RECT rc;
    GetClientRect(hwnd_, &rc);
    const int W = rc.right, H = rc.bottom;
    auto place = [&](int id, int x, int y, int w, int h) {
        if (HWND c = GetDlgItem(hwnd_, id)) MoveWindow(c, x, y, std::max(w, 0), std::max(h, 0), TRUE);
    };
    auto combo = [&](int id, int x, int y, int w, int h) {
        HWND c = GetDlgItem(hwnd_, id);
        SendMessageW(c, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), h - S(8));
        MoveWindow(c, x, y, w, S(300), TRUE);
    };
    if (view_ == View::Gallery) {
        // Top: title, search (takes the spare width), filters, Open folder.
        const int y = S(16), h = S(32);
        const int folderX = W - S(24) - S(120);
        const int searchW = std::clamp(folderX - S(12) - S(130) - S(504), S(140), S(260));
        int x = S(130);
        place(IDC_CLIPS_TITLE, S(24), S(12), S(96), S(40));
        place(IDC_CLIPS_SEARCH, x, y + S(3), searchW, h - S(6));
        x += searchW + S(10);
        combo(IDC_CLIPS_GAME, x, y, S(190), h);
        x += S(200);
        combo(IDC_CLIPS_SORT, x, y, S(150), h);
        x += S(164);
        place(IDC_CLIPS_FAVORITES, x, y + S(4), S(130), S(24));
        place(IDC_CLIPS_FOLDER, folderX, y, S(120), h);
        // Bottom bar: status on the left, actions on the selection on the right.
        const int barH = S(48), barY = H - barH, bh = S(32), by = barY + (barH - bh) / 2;
        place(IDC_CLIPS_EDIT, W - S(24) - S(110), by, S(110), bh);
        place(IDC_CLIPS_DELETE, W - S(24) - S(110) - S(8) - S(120), by, S(120), bh);
        MoveWindow(grid_.Hwnd(), 0, S(62), W, barY - S(62), TRUE);
        place(IDC_CLIPS_STATUS, S(24), by, W - S(48) - S(246), bh);
    } else {
        const int y0 = S(12), h = S(32);
        place(IDC_ED_BACK, S(16), y0, S(96), h);
        place(IDC_ED_TITLE, S(124), y0, W - S(124) - S(626), h);
        place(IDC_ED_DELETE_CLIP, W - S(610), y0, S(110), h);
        combo(IDC_ED_QUALITY, W - S(484), y0, S(180), h);
        place(IDC_ED_EXPORT, W - S(296), y0, S(130), h);
        place(IDC_ED_EXPORT_AS, W - S(158), y0, S(142), h);

        const int statusH = S(30), statusY = H - S(10) - statusH;
        place(IDC_ED_INFO, S(16), statusY, W - S(32) - S(160), statusH);
        place(IDC_ED_PROGRESS, S(16), statusY + S(9), W - S(32) - S(150), S(12));
        place(IDC_ED_CANCEL, W - S(16) - S(130), statusY, S(130), statusH);
        place(IDC_ED_SHOW, W - S(16) - S(140), statusY, S(140), statusH);

        const int gutter = S(270);
        // Audio rows shrink (down to Timeline::kMinTrackH) while the preview would be under 220 DIP.
        int trackH = Timeline::kTrackH;
        auto previewH = [&](int th) { return statusY - S(8) - S(Timeline::HeightFor(trackRows_.size(), th)) - S(46) - S(10) - S(56); };
        while (trackH > Timeline::kMinTrackH && previewH(trackH) < S(220)) trackH -= 2;
        timeline_.SetTrackHeight(trackH);
        const int tlH = S(Timeline::HeightFor(trackRows_.size(), trackH));
        const int tlY = statusY - S(8) - tlH;
        MoveWindow(timeline_.Hwnd(), S(16) + gutter, tlY, W - S(32) - gutter, tlH, TRUE);
        place(IDC_ED_VIDEO_LABEL, S(16), tlY + S(Timeline::kRulerH) + S(6), gutter - S(16), S(Timeline::kVideoH) - S(6));
        for (size_t i = 0; i < trackRows_.size(); ++i) {
            const int top = tlY + S(Timeline::RowTop(i, trackH)), rowH = S(trackH);
            const int checkH = std::min(S(26), rowH), sliderH = std::min(S(30), rowH);
            MoveWindow(trackRows_[i].check, S(16), top + (rowH - checkH) / 2, S(134), checkH, TRUE);
            MoveWindow(trackRows_[i].slider, S(152), top + (rowH - sliderH) / 2, S(76), sliderH, TRUE);
            MoveWindow(trackRows_[i].label, S(230), top, S(48), rowH, TRUE);
        }

        const int trH = S(34), trY = tlY - S(46);
        place(IDC_ED_PLAY, S(16), trY, S(96), trH);
        place(IDC_ED_PREV, S(118), trY, S(40), trH);
        place(IDC_ED_NEXT, S(162), trY, S(40), trH);
        place(IDC_ED_TIME, S(214), trY, S(260), trH);
        int x = W - S(16);
        for (auto [id, w] : {std::pair{IDC_ED_REDO, 70}, {IDC_ED_UNDO, 70}, {IDC_ED_DELETE, 108}, {IDC_ED_SPLIT, 72},
                             {IDC_ED_TRIM_END, 92}, {IDC_ED_TRIM_START, 96}}) {
            x -= S(w);
            place(id, x, trY, S(w), trH);
            x -= S(6);
        }
        place(IDC_ED_VIDEO, S(16), S(56), W - S(32), trY - S(10) - S(56));
    }
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void ClipsWindow::SetView(View v) {
    view_ = v;
    const bool gallery = v == View::Gallery;
    for (HWND h : galleryControls_) ShowWindow(h, gallery ? SW_SHOWNA : SW_HIDE);
    for (HWND h : editorControls_) ShowWindow(h, gallery ? SW_HIDE : SW_SHOWNA);
    for (const auto& r : trackRows_)
        for (HWND h : {r.check, r.slider, r.label}) ShowWindow(h, gallery ? SW_HIDE : SW_SHOWNA);
    const bool exporting = !gallery && exporting_;
    ShowWindow(GetDlgItem(hwnd_, IDC_ED_PROGRESS), exporting ? SW_SHOWNA : SW_HIDE);
    ShowWindow(GetDlgItem(hwnd_, IDC_ED_CANCEL), exporting ? SW_SHOWNA : SW_HIDE);
    ShowWindow(GetDlgItem(hwnd_, IDC_ED_INFO), gallery || exporting ? SW_HIDE : SW_SHOWNA);
    ShowWindow(GetDlgItem(hwnd_, IDC_ED_SHOW), !gallery && !exporting && !lastExport_.empty() ? SW_SHOWNA : SW_HIDE);
    SetWindowTextW(hwnd_, gallery ? L"Clips - LiteClip" : (info_.path.empty() ? L"Edit - LiteClip"
                                                                             : (FileNameOf(info_.path) + L" - Edit - LiteClip").c_str()));
    Layout();
    FocusControl(gallery ? grid_.Hwnd() : timeline_.Hwnd());
}

void ClipsWindow::ShowGallery(bool activate) {
    if (!EnsureWindow()) return;
    const std::wstring folder = folderFn_ ? folderFn_() : DefaultClipsDirectory();
    if (!IEquals(folder, folder_)) {
        StopWorkers();
        folder_ = folder;
        StartWorkers();
    }
    if (view_ != View::Gallery && !exporting_ && CloseEditor(true)) SetView(View::Gallery);
    Rescan();
    if (!activate) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        return;
    }
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void ClipsWindow::OpenEditor(const std::wstring& path, bool activate) {
    if (!EnsureWindow()) return;
    if (exporting_) {
        MessageBoxW(hwnd_, L"Wait for the export to finish (or cancel it) before opening another clip.", L"LiteClip",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (view_ == View::Editor && !CloseEditor(true)) return;
    if (!LoadClip(path)) {
        SetView(View::Gallery);
        return;
    }
    if (!activate || IsWindowVisible(hwnd_) && GetForegroundWindow() != hwnd_ && !IsIconic(hwnd_)) {
        // Opened from the gallery (already visible) or by a test: no focus change needed.
        if (!IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        return;
    }
    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void ClipsWindow::OnClipSaved(const std::wstring&) {
    if (hwnd_) SetTimer(hwnd_, kTimerRescan, 300, nullptr);
}

void ClipsWindow::Destroy() {
    if (exportThread_.joinable()) {
        exportCancel_ = true;
        exportThread_.join();
    }
    exporting_ = false;
    if (hwnd_) DestroyWindow(hwnd_);
    StopWaveforms();
    player_.Close();
    StopWorkers();
}

bool ClipsWindow::PreTranslate(MSG* m) {
    if (!hwnd_ || (m->hwnd != hwnd_ && !IsChild(hwnd_, m->hwnd))) return false;
    if (renameEdit_ && m->hwnd == renameEdit_) return false;  // the rename box gets every key
    if (m->message == WM_KEYDOWN || m->message == WM_SYSKEYDOWN) {
        const UINT vk = static_cast<UINT>(m->wParam);
        const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
        HWND focus = GetFocus();
        const bool text = IsClass(focus, WC_EDITW) || IsClass(focus, WC_COMBOBOXW);
        const bool slider = IsClass(focus, TRACKBAR_CLASSW);
        if (view_ == View::Editor && m->message == WM_KEYDOWN && !text) {
            const bool sliderKey = vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == VK_HOME ||
                                   vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT;
            if (!(slider && sliderKey) && EditorKey(vk, ctrl, shift)) return true;
        }
        if (view_ == View::Gallery && m->message == WM_KEYDOWN) {
            if (ctrl && vk == 'F') {
                HWND s = GetDlgItem(hwnd_, IDC_CLIPS_SEARCH);
                FocusControl(s);
                SendMessageW(s, EM_SETSEL, 0, -1);
                return true;
            }
            if (vk == VK_F5) {
                Rescan();
                return true;
            }
            if (vk == VK_ESCAPE && focus == GetDlgItem(hwnd_, IDC_CLIPS_SEARCH) && GetWindowTextLengthW(focus) > 0) {
                SetWindowTextW(focus, L"");
                return true;
            }
            if (vk == VK_RETURN && focus == GetDlgItem(hwnd_, IDC_CLIPS_SEARCH)) {
                FocusControl(grid_.Hwnd());
                return true;
            }
        }
    }
    return IsDialogMessageW(hwnd_, m) != FALSE;
}

LRESULT CALLBACK ClipsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    ClipsWindow* self = reinterpret_cast<ClipsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = static_cast<ClipsWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->hwnd_ = nullptr;
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    return self->Handle(msg, wp, lp);
}

LRESULT ClipsWindow::Handle(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(hwnd_, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, theme_.WindowBrush());
            if (view_ == View::Gallery) {
                RECT line{S(24), S(60), rc.right - S(24), S(61)};
                SetDCBrushColor(reinterpret_cast<HDC>(wp), Colors().border);
                FillRect(reinterpret_cast<HDC>(wp), &line, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
            }
            return 1;
        }
        case WM_SIZE:
            Layout();
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            RECT rc{0, 0, S(kMinW), S(kMinH)};
            AdjustWindowRectExForDpi(&rc, kStyle, FALSE, kExStyle, theme_.Dpi());
            mm->ptMinTrackSize = POINT{rc.right - rc.left, rc.bottom - rc.top};
            return 0;
        }
        case WM_DPICHANGED: {
            theme_.SetDpi(HIWORD(wp));
            ApplyFonts();
            const RECT* r = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            Layout();
            return 0;
        }
        case WM_CTLCOLORSTATIC:
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
        case WM_CTLCOLORBTN: {
            HWND c = reinterpret_cast<HWND>(lp);
            auto it = textColors_.find(c);
            return reinterpret_cast<LRESULT>(HandleCtlColor(msg, reinterpret_cast<HDC>(wp), c, theme_,
                                                            it != textColors_.end() ? it->second : CLR_INVALID));
        }
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            if (dis->CtlType == ODT_BUTTON) {
                DrawButton(dis, theme_, true);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            const int id = LOWORD(wp), code = HIWORD(wp);
            switch (id) {
                case IDC_CLIPS_SEARCH:
                    if (code == EN_CHANGE) ApplyFilter(SelectedClip() ? SelectedClip()->path : L"");
                    return 0;
                case IDC_CLIPS_GAME:
                case IDC_CLIPS_SORT:
                    if (code == CBN_SELCHANGE) ApplyFilter(SelectedClip() ? SelectedClip()->path : L"");
                    return 0;
                case IDC_CLIPS_FAVORITES:
                    if (code == BN_CLICKED) ApplyFilter(SelectedClip() ? SelectedClip()->path : L"");
                    return 0;
                case IDC_CLIPS_EDIT:
                    if (const auto* c = SelectedClip()) OpenEditor(c->path);
                    return 0;
                case IDC_CLIPS_DELETE:
                    DeleteSelected();
                    return 0;
                case IDC_ED_DELETE_CLIP:
                    DeleteOpenClip();
                    return 0;
                case ID_CLIP_SELECT_ALL:
                    grid_.SelectAll();
                    return 0;
                case IDC_CLIPS_FOLDER:
                    EnsureDirectory(folder_);
                    ShellExecuteW(hwnd_, L"open", folder_.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    return 0;
                case ID_CLIP_EDIT:
                case ID_CLIP_PLAY:
                case ID_CLIP_SHOW:
                case ID_CLIP_FAVORITE:
                case ID_CLIP_RENAME:
                case ID_CLIP_COPY:
                case ID_CLIP_DELETE:
                    OnClipCommand(id);
                    return 0;
                case IDC_ED_BACK:
                    if (exporting_) {
                        if (MessageBoxW(hwnd_, L"An export is running. Cancel it and go back to your clips?", L"LiteClip",
                                        MB_YESNO | MB_ICONQUESTION) != IDYES)
                            return 0;
                    }
                    if (CloseEditor(!exporting_)) {
                        SetView(View::Gallery);
                        Rescan();
                    }
                    return 0;
                case IDC_ED_PLAY: TogglePlay(); return 0;
                case IDC_ED_PREV: Step(-1); FocusControl(timeline_.Hwnd()); return 0;
                case IDC_ED_NEXT: Step(1); FocusControl(timeline_.Hwnd()); return 0;
                case IDC_ED_TRIM_START: EditorKey('I', false, false); FocusControl(timeline_.Hwnd()); return 0;
                case IDC_ED_TRIM_END: EditorKey('O', false, false); FocusControl(timeline_.Hwnd()); return 0;
                case IDC_ED_SPLIT: SplitAtPlayhead(); FocusControl(timeline_.Hwnd()); return 0;
                case IDC_ED_DELETE: DeletePart(); FocusControl(timeline_.Hwnd()); return 0;
                case IDC_ED_UNDO: Undo(false); FocusControl(timeline_.Hwnd()); return 0;
                case IDC_ED_REDO: Undo(true); FocusControl(timeline_.Hwnd()); return 0;
                case IDC_ED_EXPORT: StartExport(false); return 0;
                case IDC_ED_EXPORT_AS: StartExport(true); return 0;
                case IDC_ED_CANCEL: CancelExport(); return 0;
                case IDC_ED_SHOW:
                    if (!lastExport_.empty()) RevealInFolder(lastExport_);
                    return 0;
                case IDC_ED_QUALITY:
                    if (code == CBN_SELCHANGE) UpdateEditorText();
                    return 0;
            }
            if (id >= IDC_ED_TRACK_BASE && id < IDC_ED_TRACK_BASE + 4 * static_cast<int>(trackRows_.size()) &&
                (id - IDC_ED_TRACK_BASE) % 4 == 0 && code == BN_CLICKED) {
                const size_t i = static_cast<size_t>(id - IDC_ED_TRACK_BASE) / 4;
                edit::TrackMix mix = model_.Track(i);
                mix.muted = Button_GetCheck(trackRows_[i].check) != BST_CHECKED;
                if (model_.SetTrack(i, mix)) OnModelChanged();
                return 0;
            }
            break;
        }
        case WM_HSCROLL: {
            HWND c = reinterpret_cast<HWND>(lp);
            for (size_t i = 0; i < trackRows_.size(); ++i) {
                if (trackRows_[i].slider != c) continue;
                const int pos = static_cast<int>(SendMessageW(c, TBM_GETPOS, 0, 0));
                if (LOWORD(wp) == TB_ENDTRACK) {
                    if (sliderGesture_) {
                        sliderGesture_ = false;
                        model_.EndGesture();
                        OnModelChanged();
                    }
                    return 0;
                }
                if (!sliderGesture_) {
                    sliderGesture_ = true;
                    model_.BeginGesture();
                }
                edit::TrackMix mix = model_.Track(i);
                mix.volume = pos / 100.0f;
                if (model_.SetTrack(i, mix)) {
                    std::vector<float> gains;
                    for (size_t k = 0; k < model_.TrackCount(); ++k) gains.push_back(model_.Track(k).Gain());
                    player_.SetGains(gains);
                    SetWindowTextW(trackRows_[i].label, (std::to_wstring(pos) + L"%").c_str());
                    timeline_.ModelChanged();
                }
                return 0;
            }
            break;
        }
        case kTimelineMsg:
            switch (wp) {
                case kTimelineSeek: Seek(timeline_.Playhead()); break;
                case kTimelineEdited: OnModelChanged(); break;
                default: break;
            }
            return 0;
        case WM_KEYDOWN:
            EditorKey(static_cast<UINT>(wp), GetKeyState(VK_CONTROL) < 0, GetKeyState(VK_SHIFT) < 0);
            return 0;
        case WM_TIMER:
            if (wp == kTimerPosition) {
                if (view_ == View::Editor) UpdateTime();
            } else if (wp == kTimerRescan) {
                KillTimer(hwnd_, kTimerRescan);
                Rescan();
            } else if (wp == kTimerProgress) {
                SendMessageW(GetDlgItem(hwnd_, IDC_ED_PROGRESS), PBM_SETPOS, exportPermille_.load(), 0);
            }
            return 0;
        case WM_APP_META:
            OnMetadata();
            return 0;
        case WM_APP_FOLDER:
            SetTimer(hwnd_, kTimerRescan, 400, nullptr);
            return 0;
        case WM_APP_PLAYER:
            if (wp == 2) {
                HWND info = GetDlgItem(hwnd_, IDC_ED_INFO);
                textColors_[info] = Colors().danger;
                SetWindowTextW(info, (L"Preview problem: " + player_.Error()).c_str());
            }
            UpdateTime();
            return 0;
        case WM_APP_WAVE: {
            std::lock_guard lock(waveMutex_);
            for (size_t i = 0; i < waveDirty_.size(); ++i)
                if (waveDirty_[i]) {
                    waveDirty_[i] = false;
                    timeline_.SetPeaks(i, wavePeaks_[i]);
                }
            return 0;
        }
        case WM_APP_EXPORTED:
            exportResult_.reset(reinterpret_cast<edit::RenderResult*>(lp));
            OnExportDone();
            return 0;
        case WM_APP_RENAME_END:
            EndRename(wp != 0);
            return 0;
        case WM_APP_VIDEO_PAINT:
            player_.Repaint();
            return 0;
        case WM_APP_VIDEO_SIZE:
            player_.Resize();
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE && view_ == View::Gallery) SetTimer(hwnd_, kTimerRescan, 50, nullptr);
            break;
        case WM_SETFOCUS:
            // Activation with no focused child (e.g. first activation): focus the view's main control.
            SetFocus(view_ == View::Gallery ? grid_.Hwnd() : timeline_.Hwnd());
            return 0;
        case WM_CLOSE:
            if (view_ == View::Editor) {
                if (exporting_ && MessageBoxW(hwnd_, L"An export is running. Cancel it and close?", L"LiteClip",
                                              MB_YESNO | MB_ICONQUESTION) != IDYES)
                    return 0;
                if (!CloseEditor(!exporting_)) return 0;
            }
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            KillTimer(hwnd_, kTimerPosition);
            KillTimer(hwnd_, kTimerProgress);
            if (exportThread_.joinable()) {
                exportCancel_ = true;
                exportThread_.join();
            }
            exporting_ = false;
            StopWaveforms();
            player_.Close();
            StopWorkers();
            trackRows_.clear();
            galleryControls_.clear();
            editorControls_.clear();
            textColors_.clear();
            renameEdit_ = nullptr;
            view_ = View::Gallery;
            info_ = edit::ClipInfo{};
            folder_.clear();
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

// ---------------------------------------------------------------------------------------------
// Gallery

void ClipsWindow::Rescan() {
    if (!hwnd_) return;
    std::vector<edit::ClipEntry> clips = edit::ScanClips(folder_);
    {
        std::lock_guard lock(metaMutex_);
        for (auto& c : clips) {
            c.favorite = favorites_ && favorites_->Contains(c.fileName);
            auto it = meta_.find(Key(c.path));
            if (it != meta_.end() && CompareFileTime(&it->second.modified, &c.modified) != 0) {
                // The file changed (or a new file has the old name): load it again.
                if (it->second.thumb) DeleteObject(it->second.thumb);
                meta_.erase(it);
                it = meta_.end();
            }
            if (it == meta_.end()) {
                Meta m;
                m.modified = c.modified;
                meta_.emplace(Key(c.path), m);
                metaQueue_.push_back(c.path);
            } else {
                c.duration = it->second.duration;
            }
        }
        // Forget files that are gone.
        std::set<std::wstring> present;
        for (const auto& c : clips) present.insert(Key(c.path));
        for (auto it = meta_.begin(); it != meta_.end();) {
            if (!present.count(it->first)) {
                if (it->second.thumb) DeleteObject(it->second.thumb);
                it = meta_.erase(it);
            } else {
                ++it;
            }
        }
    }
    metaCv_.notify_one();
    all_ = std::move(clips);
    RefreshGameList();
    ApplyFilter(SelectedClip() ? SelectedClip()->path : L"");
}

void ClipsWindow::RefreshGameList() {
    HWND combo = GetDlgItem(hwnd_, IDC_CLIPS_GAME);
    wchar_t cur[256] = {};
    const LRESULT sel = SendMessageW(combo, CB_GETCURSEL, 0, 0);
    if (sel > 0) SendMessageW(combo, CB_GETLBTEXT, sel, reinterpret_cast<LPARAM>(cur));
    std::set<std::wstring, bool (*)(const std::wstring&, const std::wstring&)> games(
        [](const std::wstring& a, const std::wstring& b) { return _wcsicmp(a.c_str(), b.c_str()) < 0; });
    for (const auto& c : all_)
        if (!c.game.empty()) games.insert(c.game);
    SendMessageW(combo, CB_RESETCONTENT, 0, 0);
    SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"All games"));
    int select = 0, i = 1;
    for (const auto& g : games) {
        SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(g.c_str()));
        if (sel > 0 && IEquals(g, cur)) select = i;
        ++i;
    }
    SendMessageW(combo, CB_SETCURSEL, select, 0);
}

void ClipsWindow::ApplyFilter(const std::wstring& keepSelected) {
    // Keep a multiple selection across rescans (a clip saved meanwhile must not drop it).
    std::vector<std::wstring> keepMarked;
    for (size_t i : grid_.SelectedItems())
        if (i < view_list_.size()) keepMarked.push_back(view_list_[i].path);
    wchar_t query[256] = {};
    GetWindowTextW(GetDlgItem(hwnd_, IDC_CLIPS_SEARCH), query, 256);
    HWND gameCombo = GetDlgItem(hwnd_, IDC_CLIPS_GAME);
    std::wstring game;
    const LRESULT gs = SendMessageW(gameCombo, CB_GETCURSEL, 0, 0);
    if (gs > 0) {
        wchar_t g[256] = {};
        SendMessageW(gameCombo, CB_GETLBTEXT, gs, reinterpret_cast<LPARAM>(g));
        game = g;
    }
    const bool favOnly = Button_GetCheck(GetDlgItem(hwnd_, IDC_CLIPS_FAVORITES)) == BST_CHECKED;
    view_list_.clear();
    for (const auto& c : all_) {
        if (favOnly && !c.favorite) continue;
        if (!game.empty() && !IEquals(c.game, game)) continue;
        if (!edit::MatchesQuery(c, query)) continue;
        view_list_.push_back(c);
    }
    const LRESULT sort = SendMessageW(GetDlgItem(hwnd_, IDC_CLIPS_SORT), CB_GETCURSEL, 0, 0);
    edit::SortClips(view_list_, static_cast<edit::ClipSort>(std::clamp<LRESULT>(sort, 0, 4)));
    int select = view_list_.empty() ? -1 : 0;
    for (size_t i = 0; i < view_list_.size(); ++i)
        if (!keepSelected.empty() && IEquals(view_list_[i].path, keepSelected)) select = static_cast<int>(i);
    grid_.SetEmptyText(all_.empty() ? L"No clips yet.\n\n" + (saveHintFn_ ? saveHintFn_() : std::wstring()) +
                                          L"\n\nClips are saved to " + folder_
                                    : L"No clips match the search or filter.");
    std::vector<size_t> marked;
    if (keepMarked.size() > 1)
        for (size_t i = 0; i < view_list_.size(); ++i)
            for (const auto& m : keepMarked)
                if (IEquals(view_list_[i].path, m)) marked.push_back(i);
    grid_.Reset(&view_list_, select, marked);
    UpdateGalleryStatus();
}

void ClipsWindow::UpdateGalleryStatus() {
    uint64_t bytes = 0;
    for (const auto& c : view_list_) bytes += c.bytes;
    std::wstring s = std::to_wstring(view_list_.size()) + (view_list_.size() == 1 ? L" clip" : L" clips");
    if (view_list_.size() != all_.size()) s += L" (of " + std::to_wstring(all_.size()) + L")";
    if (!view_list_.empty()) s += L"  \u00B7  " + Megabytes(static_cast<double>(bytes));
    s += L"  \u00B7  " + folder_;
    s += L"      Ctrl+click or Shift+click to select several  \u00B7  Ctrl+A all  \u00B7  Del delete  \u00B7  F2 rename";
    SetWindowTextW(GetDlgItem(hwnd_, IDC_CLIPS_STATUS), s.c_str());
}

const edit::ClipEntry* ClipsWindow::SelectedClip() const {
    const int i = grid_.Selected();
    return i >= 0 && static_cast<size_t>(i) < view_list_.size() ? &view_list_[static_cast<size_t>(i)] : nullptr;
}

void ClipsWindow::RequestMetadata(size_t first, size_t last) {
    bool queued = false;
    {
        std::lock_guard lock(metaMutex_);
        // Visible cards first: move them to the front of the queue.
        for (size_t i = std::min(last, view_list_.size() - 1) + 1; i-- > first;) {
            if (i >= view_list_.size()) continue;
            auto it = meta_.find(Key(view_list_[i].path));
            if (it == meta_.end() || it->second.done) continue;
            auto q = std::find(metaQueue_.begin(), metaQueue_.end(), view_list_[i].path);
            if (q != metaQueue_.end()) metaQueue_.erase(q);
            metaQueue_.push_front(view_list_[i].path);
            queued = true;
        }
    }
    if (queued) metaCv_.notify_one();
}

void ClipsWindow::OnMetadata() {
    bool changed = false;
    {
        std::lock_guard lock(metaMutex_);
        for (auto* list : {&all_, &view_list_})
            for (auto& c : *list) {
                auto it = meta_.find(Key(c.path));
                if (it != meta_.end() && it->second.done && c.duration != it->second.duration) {
                    c.duration = it->second.duration;
                    changed = true;
                }
            }
    }
    (void)changed;
    grid_.Redraw();
}

void ClipsWindow::StartWorkers() {
    if (folder_.empty()) folder_ = folderFn_ ? folderFn_() : DefaultClipsDirectory();
    {
        std::lock_guard lock(metaMutex_);
        metaStop_ = false;
    }
    HWND hwnd = hwnd_;
    metaThread_ = std::thread([this, hwnd] {
        SetThreadName(L"LiteClip gallery");
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
        ComInit com(COINIT_MULTITHREADED);
        MfInit mf;
        for (;;) {
            std::wstring path;
            {
                std::unique_lock lock(metaMutex_);
                metaCv_.wait(lock, [&] { return metaStop_ || !metaQueue_.empty(); });
                if (metaStop_) break;
                path = metaQueue_.front();
                metaQueue_.pop_front();
                auto it = meta_.find(Key(path));
                if (it == meta_.end() || it->second.done) continue;
            }
            const int64_t duration = edit::ReadClipDuration(path);
            HBITMAP thumb = edit::MakeClipThumbnail(path, 480, 270);
            {
                std::lock_guard lock(metaMutex_);
                auto it = meta_.find(Key(path));
                if (it == meta_.end()) {
                    if (thumb) DeleteObject(thumb);
                    continue;
                }
                if (it->second.thumb) DeleteObject(it->second.thumb);
                it->second.thumb = thumb;
                it->second.duration = duration;
                it->second.done = true;
            }
            PostMessageW(hwnd, WM_APP_META, 0, 0);
        }
        SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    });

    watchStop_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const std::wstring folder = folder_;
    HANDLE stop = watchStop_.get();
    watchThread_ = std::thread([folder, stop, hwnd] {
        SetThreadName(L"LiteClip folder watch");
        EnsureDirectory(folder);
        HANDLE change = FindFirstChangeNotificationW(
            folder.c_str(), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE);
        if (change == INVALID_HANDLE_VALUE) return;
        HANDLE waits[2] = {stop, change};
        for (;;) {
            const DWORD r = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
            if (r != WAIT_OBJECT_0 + 1) break;
            PostMessageW(hwnd, WM_APP_FOLDER, 0, 0);
            if (!FindNextChangeNotification(change)) break;
        }
        FindCloseChangeNotification(change);
    });
}

void ClipsWindow::StopWorkers() {
    {
        std::lock_guard lock(metaMutex_);
        metaStop_ = true;
        metaQueue_.clear();
    }
    metaCv_.notify_all();
    if (metaThread_.joinable()) metaThread_.join();
    if (watchStop_.valid()) SetEvent(watchStop_.get());
    if (watchThread_.joinable()) watchThread_.join();
    watchStop_.reset();
    std::lock_guard lock(metaMutex_);
    for (auto& [k, m] : meta_)
        if (m.thumb) DeleteObject(m.thumb);
    meta_.clear();
}

void ClipsWindow::ShowContextMenu(size_t index, POINT pt) {
    if (index >= view_list_.size()) return;
    const edit::ClipEntry& c = view_list_[index];
    HMENU menu = CreatePopupMenu();
    const size_t count = grid_.SelectedItems().size();
    if (count > 1) {
        const std::wstring del = L"&Delete " + std::to_wstring(count) + L" clips\tDel";
        AppendMenuW(menu, MF_STRING, ID_CLIP_DELETE, del.c_str());
        AppendMenuW(menu, MF_STRING, ID_CLIP_SELECT_ALL, L"Select &all\tCtrl+A");
        const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd_, nullptr));
        DestroyMenu(menu);
        if (cmd == ID_CLIP_DELETE) DeleteSelected();
        else if (cmd == ID_CLIP_SELECT_ALL) grid_.SelectAll();
        return;
    }
    AppendMenuW(menu, MF_STRING, ID_CLIP_EDIT, L"&Edit clip\tEnter");
    AppendMenuW(menu, MF_STRING, ID_CLIP_PLAY, L"&Play in default player");
    AppendMenuW(menu, MF_STRING, ID_CLIP_SHOW, L"Show in &folder");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_CLIP_FAVORITE, c.favorite ? L"Remove from f&avorites" : L"Add to f&avorites");
    AppendMenuW(menu, MF_STRING, ID_CLIP_RENAME, L"&Rename\tF2");
    AppendMenuW(menu, MF_STRING, ID_CLIP_COPY, L"&Copy file\tCtrl+C");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, ID_CLIP_DELETE, L"&Delete\tDel");
    SetMenuDefaultItem(menu, ID_CLIP_EDIT, FALSE);
    const UINT cmd = static_cast<UINT>(TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd_, nullptr));
    DestroyMenu(menu);
    if (cmd) OnClipCommand(static_cast<int>(cmd));
}

void ClipsWindow::OnClipCommand(int id) {
    const edit::ClipEntry* c = SelectedClip();
    if (!c) return;
    const std::wstring path = c->path;
    switch (id) {
        case ID_CLIP_EDIT: OpenEditor(path); break;
        case ID_CLIP_PLAY: ShellExecuteW(hwnd_, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
        case ID_CLIP_SHOW: RevealInFolder(path); break;
        case ID_CLIP_FAVORITE: ToggleFavorite(static_cast<size_t>(grid_.Selected())); break;
        case ID_CLIP_RENAME: BeginRename(); break;
        case ID_CLIP_COPY: CopySelected(); break;
        case ID_CLIP_DELETE: DeleteSelected(); break;
    }
}

void ClipsWindow::ToggleFavorite(size_t index) {
    if (index >= view_list_.size() || !favorites_) return;
    edit::ClipEntry& c = view_list_[index];
    c.favorite = !c.favorite;
    favorites_->Set(c.fileName, c.favorite);
    favorites_->Save();
    for (auto& a : all_)
        if (IEquals(a.path, c.path)) a.favorite = c.favorite;
    if (Button_GetCheck(GetDlgItem(hwnd_, IDC_CLIPS_FAVORITES)) == BST_CHECKED) ApplyFilter(c.path);
    else grid_.RedrawItem(index);
}

void ClipsWindow::BeginRename() {
    const int i = grid_.Selected();
    if (i < 0 || static_cast<size_t>(i) >= view_list_.size() || renameEdit_) return;
    grid_.Select(i, true);
    RECT r = grid_.TitleRect(static_cast<size_t>(i));
    MapWindowPoints(grid_.Hwnd(), hwnd_, reinterpret_cast<POINT*>(&r), 2);
    renameIndex_ = i;
    renameEdit_ = CreateWindowExW(0, WC_EDITW, view_list_[static_cast<size_t>(i)].title.c_str(),
                                  WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, r.left, r.top, r.right - r.left,
                                  r.bottom - r.top, hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(IDC_CLIPS_RENAME)),
                                  GetModuleHandleW(nullptr), nullptr);
    SendMessageW(renameEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(theme_.Strong()), FALSE);
    ApplyDarkControl(renameEdit_);
    SetWindowSubclass(renameEdit_, RenameEditProc, 1, reinterpret_cast<DWORD_PTR>(hwnd_));
    SetWindowPos(renameEdit_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    SetFocus(renameEdit_);
    SendMessageW(renameEdit_, EM_SETSEL, 0, -1);
}

void ClipsWindow::EndRename(bool commit) {
    if (!renameEdit_) return;
    HWND edit = renameEdit_;
    renameEdit_ = nullptr;
    const int len = GetWindowTextLengthW(edit);
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(edit, text.data(), len + 1);
    text.resize(static_cast<size_t>(len));
    RemoveWindowSubclass(edit, RenameEditProc, 1);
    DestroyWindow(edit);
    FocusControl(grid_.Hwnd());
    if (!commit || renameIndex_ < 0 || static_cast<size_t>(renameIndex_) >= view_list_.size()) return;
    const edit::ClipEntry c = view_list_[static_cast<size_t>(renameIndex_)];
    if (text == c.title) return;
    std::wstring newPath;
    const Status st = edit::RenameClip(c.path, text, &newPath);
    if (!st) {
        MessageBoxW(hwnd_, st.message.c_str(), L"Rename clip", MB_OK | MB_ICONWARNING);
        return;
    }
    if (favorites_) {
        favorites_->Rename(c.fileName, FileNameOf(newPath));
        favorites_->Save();
    }
    // Keep the selection on the renamed clip.
    for (auto& a : view_list_)
        if (IEquals(a.path, c.path)) a.path = newPath;
    Rescan();
}

void ClipsWindow::UpdateSelectionButtons() {
    const size_t n = grid_.SelectedItems().size();
    EnableWindow(GetDlgItem(hwnd_, IDC_CLIPS_EDIT), n == 1);
    HWND del = GetDlgItem(hwnd_, IDC_CLIPS_DELETE);
    EnableWindow(del, n > 0);
    SetWindowTextW(del, n > 1 ? (L"Delete " + std::to_wstring(n) + L" clips").c_str() : L"Delete");
}

Status ClipsWindow::RecycleClips(const std::vector<std::wstring>& paths) {
    // The thumbnail worker may have one of the files open for a moment: retry once.
    Status st = edit::RecycleFiles(hwnd_, paths);
    if (!st) {
        Sleep(400);
        st = edit::RecycleFiles(hwnd_, paths);
    }
    if (!st) return st;
    for (const auto& p : paths) {
        const std::wstring name = FileNameOf(p);
        if (favorites_ && favorites_->Contains(name)) favorites_->Set(name, false);
        log::Info(L"gallery: moved " + name + L" to the Recycle Bin");
    }
    if (favorites_) favorites_->Save();
    all_.erase(std::remove_if(all_.begin(), all_.end(),
                              [&](const edit::ClipEntry& e) {
                                  return std::any_of(paths.begin(), paths.end(), [&](const std::wstring& p) { return IEquals(e.path, p); });
                              }),
               all_.end());
    return st;
}

void ClipsWindow::DeleteSelected() {
    const std::vector<size_t> sel = grid_.SelectedItems();
    if (sel.empty()) return;
    std::vector<std::wstring> paths;
    uint64_t bytes = 0;
    for (size_t i : sel) {
        paths.push_back(view_list_[i].path);
        bytes += view_list_[i].bytes;
    }
    const std::wstring q = sel.size() == 1
                               ? L"Move \"" + view_list_[sel[0]].title + L"\" to the Recycle Bin?"
                               : L"Move " + std::to_wstring(sel.size()) + L" clips (" + Megabytes(static_cast<double>(bytes)) +
                                     L") to the Recycle Bin?";
    if (MessageBoxW(hwnd_, q.c_str(), sel.size() == 1 ? L"Delete clip" : L"Delete clips", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    const size_t first = sel.front(), last = sel.back();
    const Status st = RecycleClips(paths);
    if (!st) {
        MessageBoxW(hwnd_, st.message.c_str(), L"Delete clip", MB_OK | MB_ICONWARNING);
        Rescan();  // some files may have gone
        return;
    }
    // Select the clip after the deleted ones (or the one before them).
    std::wstring next;
    if (last + 1 < view_list_.size()) next = view_list_[last + 1].path;
    else if (first > 0) next = view_list_[first - 1].path;
    ApplyFilter(next);
}

void ClipsWindow::DeleteOpenClip() {
    if (view_ != View::Editor || clipPath_.empty()) return;
    if (exporting_) {
        MessageBoxW(hwnd_, L"Wait for the export to finish (or cancel it) before deleting the clip.", L"LiteClip",
                    MB_OK | MB_ICONINFORMATION);
        return;
    }
    const std::wstring path = clipPath_;
    std::wstring q = L"Move \"" + StemOf(path) + L"\" to the Recycle Bin?";
    if (dirty_ && model_.IsModified()) q += L"\n\nYour unsaved edits to it will be lost.";
    if (MessageBoxW(hwnd_, q.c_str(), L"Delete clip", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    CloseEditor(false);  // the player and waveform readers let go of the file
    const Status st = RecycleClips({path});
    SetView(View::Gallery);
    if (!st) MessageBoxW(hwnd_, st.message.c_str(), L"Delete clip", MB_OK | MB_ICONWARNING);
    Rescan();
}

void ClipsWindow::CopySelected() {
    const edit::ClipEntry* c = SelectedClip();
    if (!c || !OpenClipboard(hwnd_)) return;
    EmptyClipboard();
    // CF_HDROP: a DROPFILES header followed by the double-null-terminated path list.
    const size_t chars = c->path.size() + 2;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    if (mem) {
        auto* df = static_cast<DROPFILES*>(GlobalLock(mem));
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        memcpy(reinterpret_cast<BYTE*>(df) + sizeof(DROPFILES), c->path.c_str(), c->path.size() * sizeof(wchar_t));
        GlobalUnlock(mem);
        if (!SetClipboardData(CF_HDROP, mem)) GlobalFree(mem);
    }
    const UINT effectFormat = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    HGLOBAL eff = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (eff) {
        *static_cast<DWORD*>(GlobalLock(eff)) = DROPEFFECT_COPY;
        GlobalUnlock(eff);
        if (!SetClipboardData(effectFormat, eff)) GlobalFree(eff);
    }
    CloseClipboard();
    SetWindowTextW(GetDlgItem(hwnd_, IDC_CLIPS_STATUS), (L"Copied " + c->fileName + L": paste it into a chat or folder.").c_str());
}

void ClipsWindow::RevealInFolder(const std::wstring& path) {
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr))) {
        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        CoTaskMemFree(pidl);
    }
}

// ---------------------------------------------------------------------------------------------
// Editor

bool ClipsWindow::LoadClip(const std::wstring& path) {
    edit::ClipInfo info;
    const Status st = edit::ReadClipInfo(path, &info);
    if (!st) {
        MessageBoxW(hwnd_, (L"This clip cannot be edited.\n\n" + st.message).c_str(), L"LiteClip", MB_OK | MB_ICONWARNING);
        return false;
    }
    if (info.duration <= 0) {
        MessageBoxW(hwnd_, L"This clip is empty.", L"LiteClip", MB_OK | MB_ICONWARNING);
        return false;
    }
    info_ = info;
    clipPath_ = path;
    // App tracks start at the user's saved volume for that app (the clip's own mix used it too).
    std::vector<edit::TrackMix> initial(info_.tracks.size());
    if (info_.perSourceTracks && appVolumesFn_) {
        const std::vector<AppVolume> saved = appVolumesFn_();
        for (size_t i = 0; i < info_.tracks.size(); ++i)
            if (const AppVolume* v = FindAppVolumeByName(saved, info_.tracks[i].name))
                initial[i] = edit::TrackMix{std::clamp(v->volume, 0.0f, kMaxAppVolume), v->muted};
    }
    model_.Reset(info_.duration, info_.tracks.size(), initial);
    lastExport_.clear();
    dirty_ = false;
    shownPos_ = -1;

    // One row per audio track: on/off, volume, percent.
    for (auto& r : trackRows_)
        for (HWND h : {r.check, r.slider, r.label}) DestroyWindow(h);
    trackRows_.clear();
    std::vector<Timeline::TrackView> views;
    for (size_t i = 0; i < info_.tracks.size(); ++i) {
        const int base = IDC_ED_TRACK_BASE + 4 * static_cast<int>(i);
        TrackRow r;
        r.check = Add(WC_BUTTONW, info_.tracks[i].name.c_str(), BS_AUTOCHECKBOX | WS_TABSTOP, base);
        MakeDarkCheckbox(r.check, &theme_);
        textColors_[r.check] = TrackColor(info_.tracks[i].name);
        r.slider = Add(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | TBS_BOTH | WS_TABSTOP, base + 1);
        SendMessageW(r.slider, TBM_SETRANGE, FALSE, MAKELPARAM(0, 200));
        SendMessageW(r.slider, TBM_SETPAGESIZE, 0, 10);
        SendMessageW(r.slider, TBM_SETLINESIZE, 0, 5);
        const std::wstring accName = info_.tracks[i].name + L" volume";
        SetWindowTextW(r.slider, accName.c_str());
        r.label = Add(WC_STATICW, L"100%", SS_LEFT | SS_CENTERIMAGE | SS_NOPREFIX, base + 2);
        textColors_[r.label] = Colors().textDim;
        trackRows_.push_back(r);
        views.push_back({info_.tracks[i].name, TrackColor(info_.tracks[i].name)});
    }

    SetView(View::Editor);  // shows the preview window before the player attaches to it
    const Status ps = player_.Open(info_, GetDlgItem(hwnd_, IDC_ED_VIDEO), hwnd_, WM_APP_PLAYER);
    if (!ps) {
        MessageBoxW(hwnd_, (L"The clip cannot be previewed.\n\n" + ps.message).c_str(), L"LiteClip", MB_OK | MB_ICONWARNING);
        CloseEditor(false);
        return false;
    }
    timeline_.SetModel(&model_, static_cast<int64_t>(10'000'000.0 / std::max(info_.fps, 1.0)));
    timeline_.SetTracks(views);
    StartWaveforms();
    textColors_[GetDlgItem(hwnd_, IDC_ED_INFO)] = Colors().textDim;
    OnModelChanged();
    dirty_ = false;
    FocusControl(timeline_.Hwnd());
    log::Info(L"editor: opened " + FileNameOf(path) + L" (" + std::to_wstring(info_.tracks.size()) + L" audio tracks)");
    return true;
}

bool ClipsWindow::ConfirmDiscard() {
    if (!dirty_ || !model_.IsModified()) return true;
    return MessageBoxW(hwnd_, L"Discard your changes to this clip?\n\nExport first to keep them. The original clip is not changed either way.",
                       L"LiteClip", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
}

bool ClipsWindow::CloseEditor(bool ask) {
    if (ask && !ConfirmDiscard()) return false;
    if (exportThread_.joinable()) {
        exportCancel_ = true;
        exportThread_.join();
    }
    exporting_ = false;
    KillTimer(hwnd_, kTimerProgress);
    StopWaveforms();
    player_.Close();
    for (auto& r : trackRows_)
        for (HWND h : {r.check, r.slider, r.label}) {
            textColors_.erase(h);
            DestroyWindow(h);
        }
    trackRows_.clear();
    clipPath_.clear();
    info_ = edit::ClipInfo{};
    model_.Reset(0, 0);
    timeline_.SetModel(nullptr, 166'667);
    return true;
}

void ClipsWindow::OnModelChanged() {
    dirty_ = true;
    player_.SetKept(model_.Segments());
    std::vector<float> gains;
    for (size_t i = 0; i < model_.TrackCount(); ++i) gains.push_back(model_.Track(i).Gain());
    player_.SetGains(gains);
    timeline_.ModelChanged();
    SyncTrackControls();
    EnableWindow(GetDlgItem(hwnd_, IDC_ED_UNDO), model_.CanUndo());
    EnableWindow(GetDlgItem(hwnd_, IDC_ED_REDO), model_.CanRedo());
    UpdateEditorText();
    shownPos_ = -1;
    UpdateTime();
}

void ClipsWindow::SyncTrackControls() {
    for (size_t i = 0; i < trackRows_.size() && i < model_.TrackCount(); ++i) {
        const edit::TrackMix& m = model_.Track(i);
        Button_SetCheck(trackRows_[i].check, m.muted ? BST_UNCHECKED : BST_CHECKED);
        const int pct = static_cast<int>(std::lround(m.volume * 100));
        if (!sliderGesture_) SendMessageW(trackRows_[i].slider, TBM_SETPOS, TRUE, pct);
        EnableWindow(trackRows_[i].slider, !m.muted);
        SetWindowTextW(trackRows_[i].label, m.muted ? L"Off" : (std::to_wstring(pct) + L"%").c_str());
    }
}

void ClipsWindow::UpdateEditorText() {
    if (info_.path.empty()) return;
    wchar_t head[160];
    swprintf_s(head, L"   %ux%u  \u00B7  %.0f fps  \u00B7  %s", info_.width, info_.height, info_.fps,
               Clock(info_.duration, true).c_str());
    SetWindowTextW(GetDlgItem(hwnd_, IDC_ED_TITLE), (FileNameOf(info_.path) + head).c_str());

    const auto& segs = model_.Segments();
    const int64_t out = model_.OutputDuration();
    std::wstring video = L"Video\n" + Clock(out, true) + L" of " + Clock(info_.duration, true) + L" kept";
    if (segs.size() > 1) video += L"\n" + std::to_wstring(segs.size()) + L" parts";
    SetWindowTextW(GetDlgItem(hwnd_, IDC_ED_VIDEO_LABEL), video.c_str());

    if (exporting_) return;
    HWND infoLabel = GetDlgItem(hwnd_, IDC_ED_INFO);
    const LRESULT q = SendMessageW(GetDlgItem(hwnd_, IDC_ED_QUALITY), CB_GETCURSEL, 0, 0);
    const edit::RenderPlan plan = edit::PlanRender(info_, out, static_cast<edit::ExportQuality>(std::clamp<LRESULT>(q, 0, 3)));
    size_t stems = 0;
    std::vector<std::wstring> muted;
    for (size_t i = 0; i < model_.TrackCount(); ++i) {
        if (model_.Track(i).muted) muted.push_back(info_.tracks[i].name);
        else if (info_.perSourceTracks && plan.sourceTracks) ++stems;
    }
    const bool anyAudio = muted.size() < model_.TrackCount();
    const double kbps = plan.videoKbps + (anyAudio ? plan.mixKbps + 128.0 * stems : 0);
    std::wstring text = L"Export: " + Clock(out, true) + L", " + std::to_wstring(plan.width) + L"x" + std::to_wstring(plan.height) +
                        L", about " + Megabytes(out / 1e7 * kbps * 1000 / 8);
    if (info_.tracks.empty()) text += L"  \u00B7  This clip has no audio.";
    else if (!muted.empty()) {
        std::wstring names;
        for (const auto& n : muted) names += (names.empty() ? L"" : L", ") + n;
        text += L"  \u00B7  Muted: " + names + L" (left out of the exported file)";
    }
    if (!lastExport_.empty() && !dirty_) text = L"Saved " + FileNameOf(lastExport_);
    textColors_[infoLabel] = Colors().textDim;
    SetWindowTextW(infoLabel, text.c_str());
    InvalidateRect(infoLabel, nullptr, TRUE);
}

void ClipsWindow::UpdateTime() {
    if (info_.path.empty()) return;
    const bool playing = player_.Playing();
    SetWindowTextW(GetDlgItem(hwnd_, IDC_ED_PLAY), playing ? L"Pause" : L"Play");
    int64_t pos = player_.Position();
    if (timeline_.Dragging()) pos = timeline_.Playhead();
    else timeline_.SetPlayhead(pos);
    if (pos == shownPos_) return;
    shownPos_ = pos;
    const std::wstring t = Clock(model_.SourceToOutput(pos), true) + L"  /  " + Clock(model_.OutputDuration(), true);
    SetWindowTextW(GetDlgItem(hwnd_, IDC_ED_TIME), t.c_str());
}

void ClipsWindow::Seek(int64_t t) {
    if (info_.path.empty()) return;
    t = std::clamp<int64_t>(t, 0, std::max<int64_t>(info_.duration - 1, 0));
    player_.Seek(t);
    timeline_.SetPlayhead(t);
    shownPos_ = -1;
    const std::wstring s = Clock(model_.SourceToOutput(t), true) + L"  /  " + Clock(model_.OutputDuration(), true);
    SetWindowTextW(GetDlgItem(hwnd_, IDC_ED_TIME), s.c_str());
}

void ClipsWindow::TogglePlay() {
    if (info_.path.empty()) return;
    // The player switches state on its own thread; label the button for the requested state now.
    const bool play = !player_.Playing();
    if (play) player_.Play();
    else player_.Pause();
    SetWindowTextW(GetDlgItem(hwnd_, IDC_ED_PLAY), play ? L"Pause" : L"Play");
}

void ClipsWindow::Step(int dir) {
    if (info_.path.empty()) return;
    if (player_.Playing()) player_.Pause();
    player_.Step(dir);
}

void ClipsWindow::SplitAtPlayhead() {
    if (model_.Split(timeline_.Playhead())) {
        OnModelChanged();
    } else {
        HWND info = GetDlgItem(hwnd_, IDC_ED_INFO);
        SetWindowTextW(info, L"Move the playhead inside a kept part (not at its very edge) to split it.");
    }
}

void ClipsWindow::DeletePart() {
    int index = timeline_.SelectedSegment();
    if (index < 0) index = model_.SegmentAt(timeline_.Playhead());
    HWND info = GetDlgItem(hwnd_, IDC_ED_INFO);
    if (index < 0) {
        SetWindowTextW(info, L"Select a part on the timeline (or move the playhead into one) to delete it.");
        return;
    }
    if (model_.Segments().size() < 2) {
        SetWindowTextW(info, L"This is the only part left. Split it first (S), or drag its edges to trim it.");
        return;
    }
    if (!model_.RemoveSegment(static_cast<size_t>(index))) return;
    timeline_.SelectSegment(-1);
    OnModelChanged();
    int64_t next = model_.NextKept(timeline_.Playhead());
    if (next < 0) next = model_.Segments().back().start;
    Seek(next);
}

void ClipsWindow::Undo(bool redo) {
    if (redo ? model_.Redo() : model_.Undo()) OnModelChanged();
}

bool ClipsWindow::EditorKey(UINT vk, bool ctrl, bool shift) {
    if (view_ != View::Editor || info_.path.empty()) return false;
    const int64_t frame = static_cast<int64_t>(10'000'000.0 / std::max(info_.fps, 1.0));
    const int64_t pos = timeline_.Playhead();
    if (ctrl) {
        switch (vk) {
            case 'Z': Undo(shift); return true;
            case 'Y': Undo(true); return true;
            case 'S':
            case 'E': StartExport(shift); return true;
            case '0': timeline_.ZoomToFit(); return true;
            case VK_OEM_PLUS: case VK_ADD: timeline_.Zoom(1.5, pos); return true;
            case VK_OEM_MINUS: case VK_SUBTRACT: timeline_.Zoom(1 / 1.5, pos); return true;
        }
        return false;
    }
    switch (vk) {
        case VK_SPACE:
        case 'K': TogglePlay(); return true;
        case VK_LEFT:
            if (shift) Seek(pos - 10'000'000);
            else Step(-1);
            return true;
        case VK_RIGHT:
            if (shift) Seek(pos + 10'000'000);
            else Step(1);
            return true;
        case 'J': Seek(pos - 50'000'000); return true;
        case 'L': Seek(pos + 50'000'000); return true;
        case VK_HOME: Seek(model_.Segments().empty() ? 0 : model_.Segments().front().start); return true;
        case VK_END: Seek(model_.Segments().empty() ? 0 : model_.Segments().back().end - frame); return true;
        case 'I':
            if (model_.KeepFrom(pos)) OnModelChanged();
            else SetWindowTextW(GetDlgItem(hwnd_, IDC_ED_INFO), L"Move the playhead to where the clip should start.");
            return true;
        case 'O':
            if (model_.KeepUntil(pos)) OnModelChanged();
            else SetWindowTextW(GetDlgItem(hwnd_, IDC_ED_INFO), L"Move the playhead to where the clip should end.");
            return true;
        case 'S': SplitAtPlayhead(); return true;
        case VK_DELETE:
        case VK_BACK: DeletePart(); return true;
        case VK_ESCAPE: SendMessageW(hwnd_, WM_COMMAND, MAKEWPARAM(IDC_ED_BACK, BN_CLICKED), 0); return true;
    }
    return false;
}

void ClipsWindow::StartWaveforms() {
    StopWaveforms();
    const size_t n = info_.tracks.size();
    {
        std::lock_guard lock(waveMutex_);
        wavePeaks_.assign(n, {});
        waveDirty_.assign(n, false);
    }
    if (n == 0) return;
    waveCancel_ = false;
    const edit::ClipInfo info = info_;
    HWND hwnd = hwnd_;
    waveThread_ = std::thread([this, info, hwnd] {
        SetThreadName(L"LiteClip waveform");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        ComInit com(COINIT_MULTITHREADED);
        for (size_t i = 0; i < info.tracks.size() && !waveCancel_; ++i) {
            std::vector<float> peaks;
            const Status st = edit::ComputePeaks(info.path, info.tracks[i], info.duration, &waveCancel_, &peaks,
                                                 [&](const std::vector<float>& p) {
                                                     {
                                                         std::lock_guard lock(waveMutex_);
                                                         wavePeaks_[i] = p;
                                                         waveDirty_[i] = true;
                                                     }
                                                     PostMessageW(hwnd, WM_APP_WAVE, 0, 0);
                                                 });
            if (!st && st.hr != E_ABORT) log::Warn(L"editor: waveform for " + info.tracks[i].name + L" failed: " + st.message);
        }
    });
}

void ClipsWindow::StopWaveforms() {
    waveCancel_ = true;
    if (waveThread_.joinable()) waveThread_.join();
}

void ClipsWindow::StartExport(bool chooseFile) {
    if (exporting_ || info_.path.empty()) return;
    edit::RenderRequest req;
    req.info = info_;
    req.kept = model_.Segments();
    for (size_t i = 0; i < model_.TrackCount(); ++i) req.mix.push_back(model_.Track(i));
    const LRESULT q = SendMessageW(GetDlgItem(hwnd_, IDC_ED_QUALITY), CB_GETCURSEL, 0, 0);
    req.quality = static_cast<edit::ExportQuality>(std::clamp<LRESULT>(q, 0, 3));
    const std::wstring suggested = edit::SuggestEditedPath(info_.path);
    if (chooseFile) {
        ComPtr<IFileSaveDialog> dlg;
        if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
        const COMDLG_FILTERSPEC types[] = {{L"MP4 video", L"*.mp4"}};
        dlg->SetFileTypes(1, types);
        dlg->SetDefaultExtension(L"mp4");
        dlg->SetTitle(L"Export edited clip");
        DWORD opts = 0;
        dlg->GetOptions(&opts);
        dlg->SetOptions(opts | FOS_OVERWRITEPROMPT | FOS_FORCEFILESYSTEM | FOS_STRICTFILETYPES | FOS_NOREADONLYRETURN);
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(DirectoryOf(info_.path).c_str(), nullptr, IID_PPV_ARGS(&folder))))
            dlg->SetFolder(folder.Get());
        dlg->SetFileName(FileNameOf(suggested.empty() ? info_.path : suggested).c_str());
        if (dlg->Show(hwnd_) != S_OK) return;
        ComPtr<IShellItem> item;
        PWSTR chosen = nullptr;
        if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) return;
        req.outputPath = chosen;
        CoTaskMemFree(chosen);
        req.replaceExisting = FileExists(req.outputPath);  // the dialog asked about overwriting
    } else {
        req.outputPath = suggested;
    }
    if (req.outputPath.empty()) {
        MessageBoxW(hwnd_, L"Could not find a free file name next to the clip.", L"LiteClip", MB_OK | MB_ICONWARNING);
        return;
    }
    player_.Pause();
    exporting_ = true;
    exportCancel_ = false;
    exportPermille_ = 0;
    lastExport_.clear();
    EnableWindow(GetDlgItem(hwnd_, IDC_ED_EXPORT), FALSE);
    EnableWindow(GetDlgItem(hwnd_, IDC_ED_EXPORT_AS), FALSE);
    SendMessageW(GetDlgItem(hwnd_, IDC_ED_PROGRESS), PBM_SETPOS, 0, 0);
    SetView(View::Editor);
    SetTimer(hwnd_, kTimerProgress, 100, nullptr);
    HWND hwnd = hwnd_;
    log::Info(L"editor: exporting " + FileNameOf(info_.path) + L" -> " + req.outputPath);
    exportThread_ = std::thread([this, req, hwnd] {
        SetThreadName(L"LiteClip editor export");
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        ComInit com(COINIT_MULTITHREADED);
        auto* result = new edit::RenderResult(edit::RenderClip(req, &exportCancel_, [this](double p) {
            exportPermille_ = static_cast<int>(p * 1000);
        }));
        if (!PostMessageW(hwnd, WM_APP_EXPORTED, 0, reinterpret_cast<LPARAM>(result))) delete result;
    });
}

void ClipsWindow::CancelExport() {
    if (exporting_) exportCancel_ = true;
}

void ClipsWindow::OnExportDone() {
    if (exportThread_.joinable()) exportThread_.join();
    const bool wasExporting = exporting_;
    exporting_ = false;
    KillTimer(hwnd_, kTimerProgress);
    EnableWindow(GetDlgItem(hwnd_, IDC_ED_EXPORT), TRUE);
    EnableWindow(GetDlgItem(hwnd_, IDC_ED_EXPORT_AS), TRUE);
    if (!exportResult_ || !wasExporting || view_ != View::Editor) {
        exportResult_.reset();
        SetView(view_);
        return;
    }
    const edit::RenderResult r = *exportResult_;
    exportResult_.reset();
    HWND info = GetDlgItem(hwnd_, IDC_ED_INFO);
    if (r.ok) {
        lastExport_ = r.path;
        dirty_ = false;
        SetView(View::Editor);
        textColors_[info] = Colors().success;
        SetWindowTextW(info, (L"Saved " + FileNameOf(r.path) + L" (" + Clock(static_cast<int64_t>(r.seconds * 1e7), true) + L", " +
                              Megabytes(static_cast<double>(r.bytes)) + L"). It is in your clips gallery; the original is unchanged.")
                                 .c_str());
        log::Info(L"editor: " + r.message);
    } else {
        SetView(View::Editor);
        textColors_[info] = r.cancelled ? Colors().textDim : Colors().danger;
        SetWindowTextW(info, r.message.c_str());
        log::Warn(L"editor: export failed: " + r.message);
    }
    InvalidateRect(info, nullptr, TRUE);
    FocusControl(timeline_.Hwnd());
}

}  // namespace lc::ui
