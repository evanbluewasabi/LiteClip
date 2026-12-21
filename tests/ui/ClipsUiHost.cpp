// Test host for the Clips window (gallery + editor): opens it on a given folder with its own data
// directory, without starting capture. Used by the e2e "clips" scenario and for screenshots.
//   liteclip_clipsui --data <dir> --folder <dir> [--open <clip.mp4>] [--offscreen] [--shot <png>]
// --shot saves a PNG of the window after 3 s (--shot-delay ms) and closes it. --mute N and
// --keys "LSLSJDH" put the editor into an edited state first (see DemoTimer).
// --offscreen places the window outside the visible desktop and never activates it, so tests do
// not disturb the user's screen; the e2e driver sends it messages and captures it with PrintWindow.

#include "core/Paths.h"
#include "res/resource.h"
#include "core/Util.h"
#include "ui/ClipsWindow.h"
#include "ui/Dialogs.h"
#include "ui/Toast.h"

#include <commctrl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <string>

namespace {

// PrintWindow (PW_RENDERFULLCONTENT also captures the D3D preview) to a PNG.
bool SavePixelsPng(const uint32_t* bits, int w, int h, const std::wstring& path) {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IWICBitmap> src;
    return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
           SUCCEEDED(f->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
           SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
           SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
           SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h))) &&
           SUCCEEDED(f->CreateBitmapFromMemory(static_cast<UINT>(w), static_cast<UINT>(h), GUID_WICPixelFormat32bppBGR,
                                               static_cast<UINT>(w * 4), static_cast<UINT>(w * h * 4),
                                               reinterpret_cast<BYTE*>(const_cast<uint32_t*>(bits)), &src)) &&
           SUCCEEDED(frame->WriteSource(src.Get(), nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
}

// The clip-saved pop-up composited over a game-like backdrop, as it would appear on screen.
int ToastShot(const std::wstring& path, UINT dpi, bool error) {
    std::vector<uint32_t> card;
    int cw = 0, ch = 0;
    const bool ok = lc::ui::Toast::Render(dpi, error ? lc::ui::Toast::Kind::Error : lc::ui::Toast::Kind::Success,
                                          error ? L"LiteClip error" : L"Clip saved  \u00B7  Minecraft",
                                          error ? L"The clip could not be saved: the disk is full (2 GB must stay free)."
                                                : L"LiteClip saved the last 1 minute 23 seconds of gameplay",
                                          &card, &cw, &ch);
    if (!ok) return 4;
    const int m = MulDiv(lc::ui::Toast::kMarginDip, static_cast<int>(dpi), 96);
    const int w = cw + 3 * m, h = ch + 3 * m;
    std::vector<uint32_t> img(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {  // a bright sky-to-grass backdrop: the hardest case for a dark card
            const double t = static_cast<double>(y) / h;
            const int r = static_cast<int>(120 + 60 * t), g = static_cast<int>(180 - 40 * t + 30 * ((x / 40) % 2)), b = static_cast<int>(235 - 150 * t);
            img[static_cast<size_t>(y) * w + x] = (static_cast<uint32_t>(r) << 16) | (g << 8) | b;
        }
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x) {
            const uint32_t s = card[static_cast<size_t>(y) * cw + x];
            uint32_t& d = img[static_cast<size_t>(y + m) * w + x + m];
            const uint32_t a = s >> 24;
            auto c = [&](int sh) { return std::min<uint32_t>(255, ((s >> sh) & 0xFF) + ((d >> sh) & 0xFF) * (255 - a) / 255); };
            d = (c(16) << 16) | (c(8) << 8) | c(0);
        }
    return SavePixelsPng(img.data(), w, h, path) ? 0 : 5;
}

bool SaveWindowPng(HWND hwnd, const std::wstring& path) {
    using Microsoft::WRL::ComPtr;
    RECT rc;
    GetWindowRect(hwnd, &rc);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    const BOOL printed = PrintWindow(hwnd, mem, PW_RENDERFULLCONTENT);
    SelectObject(mem, old);
    bool ok = false;
    ComPtr<IWICImagingFactory> f;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IWICBitmap> src;
    if (printed && SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
        SUCCEEDED(f->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
        SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
        SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) && SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) &&
        SUCCEEDED(frame->Initialize(nullptr)) && SUCCEEDED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h))) &&
        SUCCEEDED(f->CreateBitmapFromMemory(static_cast<UINT>(w), static_cast<UINT>(h), GUID_WICPixelFormat32bppBGR,
                                            static_cast<UINT>(w * 4), static_cast<UINT>(w * h * 4), static_cast<BYTE*>(bits), &src))) {
        ok = SUCCEEDED(frame->WriteSource(src.Get(), nullptr)) && SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
    }
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

std::wstring g_shot, g_keys;
bool g_selectAll = false;
POINT g_hover{-1, -1};  // grid client point to hover before the screenshot
int g_mute = -1;
HWND g_target = nullptr;

// --mute N unticks audio row N; --keys posts editor keys like a user would (letters as typed,
// D = Delete, H = Home, E = End). Used to put the editor in an edited state for screenshots.
void CALLBACK DemoTimer(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    if (g_mute >= 0) {
        HWND check = GetDlgItem(g_target, IDC_ED_TRACK_BASE + 4 * g_mute);
        SendMessageW(check, BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(g_target, WM_COMMAND, MAKEWPARAM(IDC_ED_TRACK_BASE + 4 * g_mute, BN_CLICKED), reinterpret_cast<LPARAM>(check));
    }
    HWND timeline = GetDlgItem(g_target, IDC_ED_TIMELINE);
    for (wchar_t c : g_keys) {
        const UINT vk = c == L'D' ? VK_DELETE : c == L'H' ? VK_HOME : c == L'E' ? VK_END : static_cast<UINT>(towupper(c));
        PostMessageW(timeline, WM_KEYDOWN, vk, 1);
    }
}

// --app-volumes-dialog: the dialog opens over the off-screen window; this hook keeps every window
// of the host from being activated, so the test never takes the foreground.
HWND g_dialog = nullptr;
LRESULT CALLBACK NoActivateHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HCBT_ACTIVATE) return 1;
    if (code == HCBT_CREATEWND) {
        auto* cw = reinterpret_cast<CBT_CREATEWNDW*>(lp);
        if (cw->lpcs->lpszClass == MAKEINTATOM(32770) && !g_dialog) g_dialog = reinterpret_cast<HWND>(wp);
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// Off-screen runs: message boxes (delete confirmations) open beside the off-screen window instead
// of centered on a monitor, so a test never shows anything on the user's screen.
int g_offscreenX = 0;
LRESULT CALLBACK OffscreenDialogHook(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto* m = reinterpret_cast<const CWPRETSTRUCT*>(lp);
        wchar_t cls[16] = {};
        if (m->message == WM_INITDIALOG && GetClassNameW(m->hwnd, cls, 16) && wcscmp(cls, L"#32770") == 0)
            SetWindowPos(m->hwnd, nullptr, g_offscreenX, 0, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

void CALLBACK ShotTimer(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    HWND target = g_dialog ? g_dialog : g_target;
    if (g_selectAll) SendMessageW(g_target, WM_COMMAND, MAKEWPARAM(ID_CLIP_SELECT_ALL, 0), 0);
    if (g_hover.x >= 0) {
        HWND grid = GetDlgItem(g_target, IDC_CLIPS_GRID);
        SendMessageW(grid, WM_MOUSEMOVE, 0, MAKELPARAM(g_hover.x, g_hover.y));
    }
    RedrawWindow(target, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    SaveWindowPng(target, g_shot);
    PostMessageW(target, WM_CLOSE, 0, 0);
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    std::wstring data, folder, open;
    // --toast-shot <png> [--dpi N] [--error]: render the clip-saved pop-up only.
    for (int i = 1; i < argc; ++i)
        if (std::wstring(argv[i]) == L"--toast-shot" && i + 1 < argc) {
            UINT dpi = 96;
            bool error = false;
            for (int j = 1; j < argc; ++j) {
                if (std::wstring(argv[j]) == L"--dpi" && j + 1 < argc) dpi = static_cast<UINT>(_wtoi(argv[j + 1]));
                if (std::wstring(argv[j]) == L"--error") error = true;
            }
            lc::ComInit com(COINIT_APARTMENTTHREADED);
            return ToastShot(argv[i + 1], dpi, error);
        }
    bool offscreen = false, volumesDialog = false;
    std::vector<lc::AppVolume> volumes;
    UINT shotDelay = 3000;
    for (int i = 1; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--data" && i + 1 < argc) data = argv[++i];
        else if (a == L"--folder" && i + 1 < argc) folder = argv[++i];
        else if (a == L"--open" && i + 1 < argc) open = argv[++i];
        else if (a == L"--offscreen") offscreen = true;
        else if (a == L"--select-all") g_selectAll = true;
        else if (a == L"--hover" && i + 2 < argc) {
            g_hover.x = _wtoi(argv[++i]);
            g_hover.y = _wtoi(argv[++i]);
        }
        else if (a == L"--shot" && i + 1 < argc) g_shot = argv[++i];
        else if (a == L"--keys" && i + 1 < argc) g_keys = argv[++i];
        else if (a == L"--mute" && i + 1 < argc) g_mute = _wtoi(argv[++i]);
        else if (a == L"--shot-delay" && i + 1 < argc) shotDelay = static_cast<UINT>(_wtoi(argv[++i]));
        else if (a == L"--app-volumes-dialog") volumesDialog = true;
        else if (a == L"--app-volumes" && i + 1 < argc) {
            // "Spotify=50,Discord=150,Firefox=mute": saved volumes by app name (key = name.exe).
            std::wstring list = argv[++i];
            size_t pos = 0;
            while (pos <= list.size()) {
                const size_t end = std::min(list.find(L',', pos), list.size());
                const std::wstring item = list.substr(pos, end - pos);
                const size_t eq = item.find(L'=');
                if (eq != std::wstring::npos) {
                    lc::AppVolume v;
                    v.name = item.substr(0, eq);
                    v.app = lc::ToLower(v.name) + L".exe";
                    const std::wstring val = item.substr(eq + 1);
                    v.muted = val == L"mute";
                    if (!v.muted) v.volume = static_cast<float>(_wtoi(val.c_str())) / 100.0f;
                    volumes.push_back(v);
                }
                pos = end + 1;
            }
        }
    }
    if (data.empty() || folder.empty()) return 2;
    lc::SetDataDirectoryOverride(data);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    lc::ComInit com(COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    lc::MfInit mf;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES | ICC_PROGRESS_CLASS | ICC_LISTVIEW_CLASSES};
    InitCommonControlsEx(&icc);

    lc::ui::ClipsWindow w([folder] { return folder; }, [] { return std::wstring(L"Press Ctrl+Shift+F10 while playing to save a clip."); },
                          [volumes] { return volumes; });
    if (!w.Create()) return 3;
    HHOOK noActivate = nullptr, dialogs = nullptr;
    if (offscreen) {
        RECT r;
        GetWindowRect(w.Hwnd(), &r);
        const int x = GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) + 200;
        SetWindowPos(w.Hwnd(), nullptr, x, 0, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        g_offscreenX = x + 100;
        if (!volumesDialog) {
            noActivate = SetWindowsHookExW(WH_CBT, NoActivateHook, nullptr, GetCurrentThreadId());
            dialogs = SetWindowsHookExW(WH_CALLWNDPROCRET, OffscreenDialogHook, nullptr, GetCurrentThreadId());
        }
    }
    if (open.empty()) w.ShowGallery(!offscreen);
    else w.OpenEditor(open, !offscreen);
    g_target = w.Hwnd();
    if (g_mute >= 0 || !g_keys.empty()) SetTimer(nullptr, 0, 1500, DemoTimer);
    if (!g_shot.empty()) {
        SetTimer(nullptr, 0, shotDelay, ShotTimer);  // metadata, thumbnails and waveforms have loaded by then
    }
    if (volumesDialog) {
        // The settings dialog for saved app volumes, owned by the (off-screen) window.
        HHOOK hook = offscreen ? SetWindowsHookExW(WH_CBT, NoActivateHook, nullptr, GetCurrentThreadId()) : nullptr;
        lc::ui::Theme theme;
        theme.SetDpi(GetDpiForWindow(w.Hwnd()));
        lc::ui::ShowAppVolumesDialog(w.Hwnd(), theme, &volumes);
        if (hook) UnhookWindowsHookEx(hook);
        w.Destroy();
        return 0;
    }
    MSG msg;
    while (w.Hwnd() && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (w.PreTranslate(&msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (noActivate) UnhookWindowsHookEx(noActivate);
    if (dialogs) UnhookWindowsHookEx(dialogs);
    w.Destroy();
    return 0;
}
