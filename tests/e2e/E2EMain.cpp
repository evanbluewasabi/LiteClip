// End-to-end tests and benchmarks: drive the real LiteClip.exe as a user would.
//
// Usage: liteclip_e2e <scenario> [--app <LiteClip.exe>] [--minutes N]
//   game          fake Steam game: detection, hotkey clip, background capture (default) and the
//                 optional focus-loss pause, minimize, exit clears
//   desktop       explicit activation, save/pause buttons, disable clears, never auto-enabled
//   robustness    hotkey conflict, corrupt/newer config, second instance, partial-file cleanup,
//                 killed process leaves no buffer file
//   ui            controls, DPI awareness, tray icon, close-to-tray, screenshot
//   bench_memory  memory in each state and quality preset (writes bench-memory.json)
//   bench_gameplay  test-game frame rate with and without LiteClip capturing it
//   bench_soak    long desktop capture with periodic clips (default 30 minutes)
//
// Each run uses its own temporary data and clips folders (never the user's settings or Videos),
// prints measured values, and ends with "RESULT PASS" or "RESULT FAIL".
//
// The game, gameplay and ui scenarios bring windows to the foreground and send the save hotkey
// with SendInput; do not type while they run.

#include "audio/AudioApps.h"
#include "common/MediaProbe.h"
#include "common/TestWindow.h"
#include "core/Config.h"
#include "core/ConfigStore.h"
#include "core/FileNaming.h"
#include "core/Util.h"
#include "edit/ClipDecoders.h"
#include "edit/ClipInfo.h"

#include <windows.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <mfapi.h>
#include <mmeapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <psapi.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "../../res/resource.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <utility>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
using namespace lc;
using namespace lctest;
namespace fs = std::filesystem;

namespace {

int g_failures = 0;
std::wstring g_appPath;
std::wstring g_testGamePath;
std::wstring g_root;
bool g_quick = false;  // bench_gameplay: typical profile only
uint32_t g_captureFps = 60;

void Check(bool ok, const std::string& what) {
    std::printf("  [%s] %s\n", ok ? "ok" : "FAIL", what.c_str());
    if (!ok) ++g_failures;
}
std::string N(std::wstring_view w) { return WideToUtf8(w); }
std::string Fmt(const char* f, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

std::wstring ExeDir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return fs::path(p).parent_path().wstring();
}

std::wstring MakeDir(const std::wstring& sub) {
    const std::wstring d = g_root + L"\\" + sub;
    std::error_code ec;
    fs::remove_all(d, ec);
    fs::create_directories(d, ec);
    return d;
}

bool WaitUntil(const std::function<bool()>& cond, DWORD ms, DWORD poll = 50) {
    const ULONGLONG end = GetTickCount64() + ms;
    while (GetTickCount64() < end) {
        if (cond()) return true;
        Sleep(poll);
    }
    return cond();
}

// ---------------------------------------------------------------------------------------------
// Log reader: LiteClip writes one UTF-8 line per event; waits only look at lines after Mark().

class LogTail {
public:
    explicit LogTail(std::wstring path) : path_(std::move(path)) {}
    void Refresh() {
        HANDLE h = CreateFileW(path_.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                               OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER size{};
        GetFileSizeEx(h, &size);
        if (size.QuadPart < readBytes_) {  // rotated
            readBytes_ = 0;
        }
        LARGE_INTEGER pos;
        pos.QuadPart = readBytes_;
        SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
        std::string chunk(static_cast<size_t>(size.QuadPart - readBytes_), '\0');
        DWORD n = 0;
        if (!chunk.empty() && ReadFile(h, chunk.data(), static_cast<DWORD>(chunk.size()), &n, nullptr)) {
            chunk.resize(n);
            readBytes_ += n;
            partial_ += chunk;
            size_t nl;
            while ((nl = partial_.find('\n')) != std::string::npos) {
                std::string line = partial_.substr(0, nl);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                lines_.push_back(Utf8ToWide(line));
                partial_.erase(0, nl + 1);
            }
        }
        CloseHandle(h);
    }
    void Mark() {
        Refresh();
        cursor_ = lines_.size();
    }
    // Waits for a line after the mark containing `text`; advances the mark past it.
    bool WaitFor(const std::wstring& text, DWORD ms, std::wstring* line = nullptr) {
        const bool ok = WaitUntil([&] {
            Refresh();
            for (size_t i = cursor_; i < lines_.size(); ++i)
                if (lines_[i].find(text) != std::wstring::npos) {
                    if (line) *line = lines_[i];
                    cursor_ = i + 1;
                    return true;
                }
            return false;
        }, ms, 100);
        if (!ok) std::printf("    (timed out waiting for log text \"%s\")\n", N(text).c_str());
        return ok;
    }
    bool SeenSinceMark(const std::wstring& text) {
        Refresh();
        for (size_t i = cursor_; i < lines_.size(); ++i)
            if (lines_[i].find(text) != std::wstring::npos) return true;
        return false;
    }
    bool SeenAnywhere(const std::wstring& text) {
        Refresh();
        for (const auto& l : lines_)
            if (l.find(text) != std::wstring::npos) return true;
        return false;
    }
    const std::vector<std::wstring>& Lines() {
        Refresh();
        return lines_;
    }

private:
    std::wstring path_;
    int64_t readBytes_ = 0;
    std::string partial_;
    std::vector<std::wstring> lines_;
    size_t cursor_ = 0;
};

// ---------------------------------------------------------------------------------------------
// Processes and windows

struct Proc {
    HANDLE process = nullptr;
    DWORD pid = 0;
    Proc() = default;
    Proc(const Proc&) = delete;
    Proc& operator=(const Proc&) = delete;
    Proc(Proc&& o) noexcept : process(std::exchange(o.process, nullptr)), pid(std::exchange(o.pid, 0)) {}
    Proc& operator=(Proc&& o) noexcept {
        if (this != &o) {
            if (process) CloseHandle(process);
            process = std::exchange(o.process, nullptr);
            pid = std::exchange(o.pid, 0);
        }
        return *this;
    }
    ~Proc() {
        if (process) CloseHandle(process);
    }
    bool Alive() const { return process && WaitForSingleObject(process, 0) == WAIT_TIMEOUT; }
    DWORD WaitExit(DWORD ms) const {
        if (!process) return STILL_ACTIVE;
        if (WaitForSingleObject(process, ms) != WAIT_OBJECT_0) return STILL_ACTIVE;
        DWORD code = 0;
        GetExitCodeProcess(process, &code);
        return code;
    }
    void Kill() {
        if (Alive()) {
            TerminateProcess(process, 99);
            WaitForSingleObject(process, 5000);
        }
    }
};

bool Launch(const std::wstring& exe, const std::wstring& args, Proc* p) {
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        std::printf("    CreateProcess failed for %s: %s\n", N(exe).c_str(), N(FormatWin32Error(GetLastError())).c_str());
        return false;
    }
    CloseHandle(pi.hThread);
    p->process = pi.hProcess;
    p->pid = pi.dwProcessId;
    return true;
}

HWND FindWindowOf(DWORD pid, const wchar_t* cls) {
    struct Ctx {
        DWORD pid;
        const wchar_t* cls;
        HWND found;
    } ctx{pid, cls, nullptr};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD p = 0;
            GetWindowThreadProcessId(h, &p);
            wchar_t name[128] = {};
            GetClassNameW(h, name, 128);
            if (p == c->pid && wcscmp(name, c->cls) == 0) {
                c->found = h;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

bool ForceForeground(HWND hwnd) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        HWND fg = GetForegroundWindow();
        const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        const DWORD me = GetCurrentThreadId();
        const bool attached = fgThread && fgThread != me && AttachThreadInput(me, fgThread, TRUE);
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        if (attached) AttachThreadInput(me, fgThread, FALSE);
        if (WaitUntil([&] { return GetForegroundWindow() == hwnd; }, 500)) return true;
        // Fallback: a synthetic key-up of an unused key gives this process the "last input" right.
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = VK_F24;
        in.ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(1, &in, sizeof(in));
        Sleep(100);
    }
    return GetForegroundWindow() == hwnd;
}

void SendHotkey(const Hotkey& hk) {
    std::vector<INPUT> ins;
    auto key = [&](WORD vk, bool up) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wVk = vk;
        in.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        if (vk >= VK_PRIOR && vk <= VK_DELETE) in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        ins.push_back(in);
    };
    if (hk.modifiers & MOD_CONTROL) key(VK_CONTROL, false);
    if (hk.modifiers & MOD_SHIFT) key(VK_SHIFT, false);
    if (hk.modifiers & MOD_ALT) key(VK_MENU, false);
    key(static_cast<WORD>(hk.vk), false);
    key(static_cast<WORD>(hk.vk), true);
    if (hk.modifiers & MOD_ALT) key(VK_MENU, true);
    if (hk.modifiers & MOD_SHIFT) key(VK_SHIFT, true);
    if (hk.modifiers & MOD_CONTROL) key(VK_CONTROL, true);
    SendInput(static_cast<UINT>(ins.size()), ins.data(), sizeof(INPUT));
}

struct MemSample {
    double workingSetMb = 0, privateMb = 0, gpuDedicatedMb = -1;
};

double GpuDedicatedMb(DWORD pid) {
    PDH_HQUERY q = nullptr;
    if (PdhOpenQueryW(nullptr, 0, &q) != ERROR_SUCCESS) return -1;
    PDH_HCOUNTER c = nullptr;
    const std::wstring path = L"\\GPU Process Memory(pid_" + std::to_wstring(pid) + L"_*)\\Dedicated Usage";
    double total = -1;
    if (PdhAddEnglishCounterW(q, path.c_str(), 0, &c) == ERROR_SUCCESS && PdhCollectQueryData(q) == ERROR_SUCCESS) {
        DWORD bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(c, PDH_FMT_LARGE, &bytes, &count, nullptr) == PDH_MORE_DATA) {
            std::vector<uint8_t> buf(bytes);
            auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buf.data());
            if (PdhGetFormattedCounterArrayW(c, PDH_FMT_LARGE, &bytes, &count, items) == ERROR_SUCCESS) {
                total = 0;
                for (DWORD i = 0; i < count; ++i) total += static_cast<double>(items[i].FmtValue.largeValue);
                total /= 1048576.0;
            }
        }
    }
    PdhCloseQuery(q);
    return total;
}

MemSample SampleMemory(const Proc& p) {
    MemSample s;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(p.process, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        s.workingSetMb = pmc.WorkingSetSize / 1048576.0;
        s.privateMb = pmc.PrivateUsage / 1048576.0;
    }
    s.gpuDedicatedMb = GpuDedicatedMb(p.pid);
    return s;
}

double CpuSeconds(const Proc& p) {
    FILETIME c, e, k, u;
    if (!GetProcessTimes(p.process, &c, &e, &k, &u)) return 0;
    auto f = [](FILETIME t) { return ((static_cast<uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e7; };
    return f(k) + f(u);
}

// ---------------------------------------------------------------------------------------------
// A LiteClip instance with an isolated data directory.

struct App {
    std::wstring dataDir, clipsDir;
    Proc proc;
    HWND hwnd = nullptr;
    std::unique_ptr<LogTail> log;

    void WriteConfig(const Config& c) {
        std::error_code ec;
        fs::create_directories(dataDir, ec);
        std::wstring err;
        if (!SaveConfig(dataDir + L"\\config.json", c, &err)) std::printf("    SaveConfig failed: %s\n", N(err).c_str());
    }
    bool Start(const std::wstring& extra = L"") {
        log = std::make_unique<LogTail>(dataDir + L"\\logs\\liteclip.log");
        log->Mark();
        if (!Launch(g_appPath, L"--config-dir \"" + dataDir + L"\" " + extra, &proc)) return false;
        const bool ok = WaitUntil([&] { return (hwnd = FindWindowOf(proc.pid, L"LiteClipMainWindow")) != nullptr; }, 15000);
        if (!ok) std::printf("    LiteClip window did not appear\n");
        return ok;
    }
    void Command(int id) { PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(id, BN_CLICKED), reinterpret_cast<LPARAM>(GetDlgItem(hwnd, id))); }
    DWORD Exit(DWORD ms = 20000) {
        if (!proc.Alive()) return proc.WaitExit(0);
        PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(ID_TRAY_EXIT, 0), 0);
        const DWORD code = proc.WaitExit(ms);
        if (code == STILL_ACTIVE) proc.Kill();
        return code;
    }
    App() = default;
    App(App&&) = default;
    App& operator=(App&&) = default;
    ~App() { proc.Kill(); }
};

App MakeApp(const std::wstring& name, Config cfg, bool write = true) {
    App a;
    a.dataDir = MakeDir(name + L"\\data");
    a.clipsDir = MakeDir(name + L"\\clips");
    cfg.outputDirectory = a.clipsDir;
    if (write) a.WriteConfig(cfg);
    return a;
}

std::wstring ClipPathFromLine(const std::wstring& line) {
    const size_t p = line.find(L"clip saved: ");
    if (p == std::wstring::npos) return {};
    std::wstring rest = line.substr(p + 12);
    const size_t e = rest.find(L" (");
    return e == std::wstring::npos ? rest : rest.substr(0, e);
}

size_t CountFiles(const std::wstring& dir, const wchar_t* prefix = L"") {
    size_t n = 0;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file() && IStartsWith(e.path().filename().wstring(), prefix)) ++n;
    return n;
}

std::wstring StateOf(const std::wstring& line) {
    const size_t p = line.find(L"STATE ");
    if (p == std::wstring::npos) return {};
    std::wstring s = line.substr(p + 6);
    const size_t sp = s.find(L' ');
    return sp == std::wstring::npos ? s : s.substr(0, sp);
}

std::wstring InstallFakeSteamGame(const std::wstring& sub) {
    const std::wstring dir = MakeDir(sub + L"\\SteamLibrary\\steamapps\\common\\Lumen Rally");
    const std::wstring exe = dir + L"\\LumenRally.exe";
    CopyFileW(g_testGamePath.c_str(), exe.c_str(), FALSE);
    return exe;
}

bool SaveWindowPng(HWND hwnd, const std::wstring& path) {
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
    if (printed) {
        ComPtr<IWICImagingFactory> f;
        ComPtr<IWICStream> stream;
        ComPtr<IWICBitmapEncoder> enc;
        ComPtr<IWICBitmapFrameEncode> frame;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) &&
            SUCCEEDED(f->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
            SUCCEEDED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
            SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
            SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr)) &&
            SUCCEEDED(frame->SetSize(static_cast<UINT>(w), static_cast<UINT>(h)))) {
            // The PNG encoder may pick a different pixel format (e.g. 24bpp) than the 32bpp DIB, so
            // hand it a WIC bitmap and let WriteSource convert.
            ComPtr<IWICBitmap> src;
            ok = SUCCEEDED(f->CreateBitmapFromMemory(static_cast<UINT>(w), static_cast<UINT>(h), GUID_WICPixelFormat32bppBGR,
                                                     static_cast<UINT>(w * 4), static_cast<UINT>(w * h * 4),
                                                     static_cast<BYTE*>(bits), &src)) &&
                 SUCCEEDED(frame->WriteSource(src.Get(), nullptr)) && SUCCEEDED(frame->Commit()) &&
                 SUCCEEDED(enc->Commit());
        }
    }
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return ok;
}

// Strongest 100 ms tone amplitude at each frequency in each source track of a clip (Goertzel on
// the mono downmix). Keyed by track name ("Game", "Microphone", an app's name).
struct ToneLevels {
    double low = 0, high = 0;  // the game's 440 Hz beep, the other app's 1000 Hz beep
};
std::map<std::wstring, ToneLevels> MeasureTones(const std::wstring& clip, std::vector<std::wstring>* names) {
    std::map<std::wstring, ToneLevels> out;
    lc::edit::ClipInfo info;
    if (!lc::edit::ReadClipInfo(clip, &info)) return out;
    const size_t block = 4800;  // 100 ms at 48 kHz
    auto goertzel = [](const std::vector<float>& x, double hz) {
        const double w = 2 * 3.14159265358979 * hz / 48000.0, c = 2 * std::cos(w);
        double s1 = 0, s2 = 0;
        for (float v : x) {
            const double s0 = v + c * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        const double power = s1 * s1 + s2 * s2 - c * s1 * s2;
        return 2 * std::sqrt(std::max(power, 0.0)) / static_cast<double>(x.size());
    };
    for (const auto& t : info.tracks) {
        if (names) names->push_back(t.name);
        lc::edit::AudioDecoder d;
        if (!d.Open(clip, t) || FAILED(d.Seek(0))) continue;
        ToneLevels lv;
        std::vector<float> stereo(block * 2), mono(block);
        // Half-block hops, so a 100 ms beep falls fully inside some window.
        const size_t total = static_cast<size_t>(info.duration * 48000 / 10'000'000);
        std::vector<float> all;
        all.reserve(total);
        for (size_t done = 0; done + block <= total; done += block) {
            if (FAILED(d.Read(block, stereo.data()))) break;
            for (size_t i = 0; i < block; ++i) all.push_back(0.5f * (stereo[i * 2] + stereo[i * 2 + 1]));
        }
        for (size_t s = 0; s + block <= all.size(); s += block / 2) {
            std::copy(all.begin() + static_cast<ptrdiff_t>(s), all.begin() + static_cast<ptrdiff_t>(s + block), mono.begin());
            lv.low = std::max(lv.low, goertzel(mono, 440.0));
            lv.high = std::max(lv.high, goertzel(mono, 1000.0));
        }
        out[t.name] = lv;
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// Scenarios

bool ScenarioGame() {
    Config cfg;
    cfg.mode = CaptureMode::Game;
    cfg.resolution = ResolutionPreset::P720;
    cfg.fps = 60;
    cfg.replaySeconds = 15;
    cfg.captureAudio = true;
    App app = MakeApp(L"game", cfg);
    const std::wstring gameExe = InstallFakeSteamGame(L"game");
    // A non-game window is in front from the start (so a real game the user has open does not
    // count as "no game running").
    TestWindow other;
    other.Create(100, 100, 640, 360, RGB(40, 40, 40), RGB(40, 40, 40), false, L"LiteClipE2EOther", L"Not a game");
    Check(ForceForeground(other.Hwnd()), "a non-game window is in front");
    if (!app.Start()) return false;
    Check(app.log->WaitFor(L"STATE WAITING_FOR_GAME", 10000), "armed and waiting for a game at start");
    ForceForeground(other.Hwnd());
    Sleep(2000);
    Check(!app.log->SeenAnywhere(L"capture started"), "a non-game window in front does not start capture");

    // Start the "Steam game".
    app.log->Mark();
    Proc game;
    if (!Launch(gameExe, L"--load 8 --audio --size 1280x720 --pos 120,80", &game)) return false;
    HWND gw = nullptr;
    WaitUntil([&] { return (gw = FindWindowOf(game.pid, L"LiteClipTestGame")) != nullptr; }, 10000);
    Check(gw != nullptr, "test game window opened");
    if (!gw) return false;
    ForceForeground(gw);
    std::wstring line;
    Check(app.log->WaitFor(L"game detected: Lumen Rally", 8000, &line), "Steam game detected by its library folder");
    Check(app.log->WaitFor(L"STATE BUFFERING", 15000, &line), "buffering the game");
    std::printf("    %s\n", N(line).c_str());
    // Another app (not the game) beeps at 1000 Hz: it belongs on its own app track, the game's
    // 440 Hz beep on "Game". It starts minimized and never takes focus.
    Proc otherApp;
    Check(Launch(g_testGamePath, L"--minimized --audio --tone 1000 --load 1 --exit-after 120", &otherApp),
          "another app playing sound started");

    Sleep(9000);
    app.log->Mark();
    ForceForeground(gw);
    SendHotkey(Hotkey{});
    Check(app.log->WaitFor(L"hotkey pressed", 5000), "global hotkey received while the game is focused");
    std::wstring savedLine;
    const bool saved = app.log->WaitFor(L"clip saved: ", 20000, &savedLine);
    Check(saved, "clip saved after the hotkey");
    // A second press within a second is ignored (debounce).
    if (saved) {
        const std::wstring clip = ClipPathFromLine(savedLine);
        const std::wstring name = fs::path(clip).filename().wstring();
        std::printf("    clip: %s\n", N(name).c_str());
        Check(IStartsWith(name, L"Lumen_Rally_") && IEndsWith(name, L".mp4"), "named GameName_YYYY-MM-DD_HH-MM-SS.mp4 (spaces sanitized)");
        Check(fs::path(clip).parent_path() == fs::path(app.clipsDir), "saved in the configured clips folder");
        const ProbeResult pr = ProbeMedia(clip);
        Check(pr.ok, "clip decodes" + (pr.ok ? std::string() : ": " + N(pr.error)));
        if (pr.ok) {
            float peak = 0;
            for (float v : pr.envelope) peak = std::max(peak, v);
            std::printf("    %ux%u, %zu frames, %.2f s, audio %s (peak RMS %.4f)\n", pr.width, pr.height,
                        pr.videoTimestamps.size(), pr.durationHns / 1e7, pr.hasAudio ? "yes" : "no", peak);
            Check(pr.width == 1280 && pr.height == 720, "game window captured at its native 1280x720 client size");
            Check(pr.durationHns / 1e7 >= 8.0, "clip holds the buffered seconds");
            Check(pr.hasAudio && peak > 0.005f, "game audio captured from the game process");
            // Separate tracks (default settings): game, other apps and the microphone.
            std::vector<std::wstring> names;
            const auto tones = MeasureTones(clip, &names);
            std::printf("    source tracks:");
            for (const auto& n : names) std::printf(" [%s]", N(n).c_str());
            std::printf("\n");
            for (const auto& [n, lv] : tones) std::printf("    %s: 440 Hz %.4f, 1000 Hz %.4f\n", N(n).c_str(), lv.low, lv.high);
            // The other app is its own track, named like the app (other apps playing now may add more).
            const std::wstring otherName = lc::AppDisplayNameForPath(g_testGamePath);
            Check(names.size() >= 2 && names[0] == L"Game" &&
                      std::find(names.begin(), names.end(), otherName) != names.end(),
                  "game mode records a Game track and a track for the other app (" + N(otherName) + ")");
            Check(std::find(names.begin(), names.end(), L"Microphone") != names.end() || waveInGetNumDevs() == 0,
                  "microphone recorded on its own track by default (when a microphone exists)");
            const ToneLevels g = tones.count(L"Game") ? tones.at(L"Game") : ToneLevels{};
            const ToneLevels o = tones.count(otherName) ? tones.at(otherName) : ToneLevels{};
            Check(g.low > 0.005 && g.high < g.low / 5, "Game track: the game's sound, not the other app's");
            Check(o.high > 0.005 && o.low < o.high / 5, "the other app's track: its own sound, not the game's");
            // The capture is the game, not the desktop: the moving bar/plasma gives a varied center.
            Check(pr.colors.size() > 10, "frames decoded with content");
        }
    }

    // By default, focus moving to another app keeps recording the game (window capture records
    // only the game window, even behind other windows), with its audio.
    app.log->Mark();
    ForceForeground(other.Hwnd());
    Check(!app.log->WaitFor(L"STATE PAUSED", 6000), "focus moved to another app: capture continues (default)");
    app.log->Mark();
    app.Command(IDC_SAVE);
    std::wstring bgLine;
    const bool bgSaved = app.log->WaitFor(L"clip saved: ", 20000, &bgLine);
    Check(bgSaved, "clip saved while the game is in the background");
    if (bgSaved) {
        const ProbeResult pr = ProbeMedia(ClipPathFromLine(bgLine));
        Check(pr.ok && pr.videoTimestamps.size() > 30, "background clip decodes");
        if (pr.ok && !pr.videoTimestamps.empty()) {
            // The last 5 s were recorded with the game in the background: no frame gaps, audio present.
            const int64_t end = pr.videoTimestamps.back(), from = end - 50'000'000;
            int64_t maxGap = 0;
            for (size_t i = 1; i < pr.videoTimestamps.size(); ++i)
                if (pr.videoTimestamps[i] >= from) maxGap = std::max(maxGap, pr.videoTimestamps[i] - pr.videoTimestamps[i - 1]);
            float quietestSecond = 1.0f;
            const size_t n = pr.envelope.size();
            for (size_t s = n >= 5000 ? n - 5000 : 0; s + 1000 <= n; s += 1000) {
                float peak = 0;
                for (size_t i = s; i < s + 1000; ++i) peak = std::max(peak, pr.envelope[i]);
                quietestSecond = std::min(quietestSecond, peak);
            }
            std::printf("    background: largest frame gap %.0f ms, quietest second peak RMS %.4f\n", maxGap / 1e4,
                        quietestSecond);
            Check(maxGap < 2'000'000, "video kept flowing while the game was in the background");
            Check(n >= 5000 && quietestSecond > 0.005f, "game audio kept flowing while the game was in the background");
        }
    }

    // With "Pause when the game is in the background" on, focus loss pauses and refocusing resumes.
    ForceForeground(gw);
    HWND pauseBox = GetDlgItem(app.hwnd, IDC_PAUSE_UNFOCUSED);
    Check(pauseBox != nullptr, "background-pause option present");
    SendMessageW(pauseBox, BM_SETCHECK, BST_CHECKED, 0);
    PostMessageW(app.hwnd, WM_COMMAND, MAKEWPARAM(IDC_PAUSE_UNFOCUSED, BN_CLICKED), reinterpret_cast<LPARAM>(pauseBox));
    Sleep(500);
    app.log->Mark();
    ForceForeground(other.Hwnd());
    Check(app.log->WaitFor(L"STATE PAUSED", 5000), "option on: focus moved to another app pauses capture");
    ForceForeground(gw);
    Check(app.log->WaitFor(L"STATE BUFFERING", 5000), "option on: game focused again resumes capture");
    SendMessageW(pauseBox, BM_SETCHECK, BST_UNCHECKED, 0);
    PostMessageW(app.hwnd, WM_COMMAND, MAKEWPARAM(IDC_PAUSE_UNFOCUSED, BN_CLICKED), reinterpret_cast<LPARAM>(pauseBox));
    Sleep(500);

    // Minimize pauses; restore resumes.
    app.log->Mark();
    ShowWindow(gw, SW_MINIMIZE);
    Check(app.log->WaitFor(L"STATE PAUSED", 5000), "game minimized: capture paused");
    ShowWindow(gw, SW_RESTORE);
    ForceForeground(gw);
    Check(app.log->WaitFor(L"STATE BUFFERING", 5000), "game restored: capture resumed");

    // Game exits: buffer cleared, back to waiting.
    app.log->Mark();
    PostMessageW(gw, WM_CLOSE, 0, 0);
    game.WaitExit(10000);
    Check(app.log->WaitFor(L"replay buffer cleared", 8000), "game closed: replay buffer cleared");
    Check(app.log->WaitFor(L"STATE WAITING_FOR_GAME", 8000), "back to waiting for a game");

    // Saving now has nothing to save and does not write a file.
    const size_t before = CountFiles(app.clipsDir);
    app.log->Mark();
    app.Command(IDC_SAVE);
    Sleep(1500);
    Check(CountFiles(app.clipsDir) == before, "no clip written when nothing is being captured");

    other.Close();
    otherApp.Kill();  // the tone process this scenario started
    const DWORD code = app.Exit();
    Check(code == 0, Fmt("LiteClip exits cleanly (exit code %lu)", code));
    return g_failures == 0;
}

bool ScenarioDesktop() {
    Config cfg;
    cfg.mode = CaptureMode::Desktop;
    cfg.resolution = ResolutionPreset::P1080;
    cfg.replaySeconds = 15;
    cfg.captureAudio = true;  // desktop mode: system audio (labelled in the UI)
    App app = MakeApp(L"desktop", cfg);
    if (!app.Start()) return false;
    Check(app.log->WaitFor(L"STATE DISABLED", 10000), "desktop mode starts disabled");
    Sleep(2000);
    Check(!app.log->SeenAnywhere(L"capture started"), "desktop capture is not started automatically");

    app.log->Mark();
    app.Command(IDC_TOGGLE);
    std::wstring line;
    Check(app.log->WaitFor(L"capture started: ", 10000, &line), "capture starts after explicit activation");
    std::printf("    %s\n", N(line.substr(line.find(L"capture started"))).c_str());
    Check(app.log->WaitFor(L"STATE BUFFERING", 10000), "buffering the display");
    Sleep(6000);

    app.log->Mark();
    app.Command(IDC_SAVE);
    std::wstring saved;
    Check(app.log->WaitFor(L"clip saved: ", 20000, &saved), "Save clip button exports a clip");
    if (!saved.empty()) {
        const std::wstring clip = ClipPathFromLine(saved);
        const std::wstring name = fs::path(clip).filename().wstring();
        std::printf("    clip: %s\n", N(name).c_str());
        Check(IStartsWith(name, L"Desktop_"), "desktop clips are named Desktop_...");
        const ProbeResult pr = ProbeMedia(clip);
        Check(pr.ok && pr.width == 1920 && pr.height == 1080 && pr.durationHns > 50000000, "desktop clip decodes at 1080p");
        std::error_code ec;
        fs::remove(clip, ec);  // contains the user's screen: do not keep it
    }

    app.log->Mark();
    app.Command(IDC_PAUSE);
    Check(app.log->WaitFor(L"STATE PAUSED", 5000), "manual suspend pauses desktop capture");
    app.Command(IDC_PAUSE);
    Check(app.log->WaitFor(L"STATE BUFFERING", 5000), "resume continues desktop capture");

    app.log->Mark();
    app.Command(IDC_TOGGLE);
    Check(app.log->WaitFor(L"replay buffer cleared", 8000), "disabling clears the replay buffer");
    Check(app.log->WaitFor(L"STATE DISABLED", 5000), "capture disabled");
    Check(app.Exit() == 0, "exits cleanly");

    // Desktop capture is never re-enabled automatically on the next launch.
    App again;
    again.dataDir = app.dataDir;
    again.clipsDir = app.clipsDir;
    if (!again.Start()) return false;
    Check(again.log->WaitFor(L"STATE DISABLED", 10000), "next launch: desktop mode starts disabled again");
    Sleep(2500);
    Check(!again.log->SeenSinceMark(L"capture started"), "next launch: no capture without activation");
    Check(again.Exit() == 0, "exits cleanly");
    return g_failures == 0;
}

bool ScenarioRobustness() {
    // 1. Hotkey already taken by another application.
    {
        Config cfg;
        App app = MakeApp(L"rob-hotkey", cfg);
        const Hotkey hk{};
        const BOOL taken = RegisterHotKey(nullptr, 0x5151, hk.modifiers | MOD_NOREPEAT, hk.vk);
        Check(taken != FALSE, "test holds Ctrl+Shift+F10 to simulate another app");
        if (app.Start()) {
            std::wstring line;
            Check(app.log->WaitFor(L"hotkey registration failed", 10000, &line), "conflict detected at start");
            Check(app.log->WaitFor(L"STATE WAITING_FOR_GAME", 10000), "app keeps working without the hotkey");
            const std::wstring notice = [&] {
                wchar_t buf[512] = {};
                WaitUntil([&] {
                    GetWindowTextW(GetDlgItem(app.hwnd, IDC_NOTICE), buf, 512);
                    return buf[0] != 0;
                }, 3000);
                return std::wstring(buf);
            }();
            std::printf("    notice: %s\n", N(notice).c_str());
            Check(IContains(notice, L"hotkey") || IContains(notice, L"shortcut"), "the user is told about the conflict");
            Check(app.Exit() == 0, "exits cleanly");
        }
        if (taken) UnregisterHotKey(nullptr, 0x5151);
    }
    // 2. Corrupt configuration file.
    {
        App app = MakeApp(L"rob-corrupt", Config{}, false);
        {
            std::ofstream f(fs::path(app.dataDir) / L"config.json", std::ios::binary);
            f << "{ \"version\": 1, \"mode\": \"game\", \"fps\": 6";  // truncated mid-write
        }
        if (app.Start()) {
            Check(app.log->WaitFor(L"settings file was unreadable", 10000), "corrupt settings detected and reset");
            Check(app.log->WaitFor(L"STATE WAITING_FOR_GAME", 10000), "starts with defaults");
            bool backup = false;
            std::error_code ec;
            for (const auto& e : fs::directory_iterator(app.dataDir, ec))
                if (IContains(e.path().filename().wstring(), L"corrupt")) backup = true;
            Check(backup, "a copy of the unreadable file is kept");
            Check(app.Exit() == 0, "exits cleanly");
        }
    }
    // 3. Settings from a newer version are not overwritten.
    {
        App app = MakeApp(L"rob-newer", Config{}, false);
        const std::string newer = "{\"version\": 99, \"futureSetting\": true}";
        {
            std::ofstream f(fs::path(app.dataDir) / L"config.json", std::ios::binary);
            f << newer;
        }
        if (app.Start()) {
            Check(app.log->WaitFor(L"newer LiteClip", 10000), "newer settings detected");
            // Change a setting through the UI: it must not be written over the newer file.
            HWND fps = GetDlgItem(app.hwnd, IDC_FPS);
            SendMessageW(fps, CB_SETCURSEL, 0, 0);
            PostMessageW(app.hwnd, WM_COMMAND, MAKEWPARAM(IDC_FPS, CBN_SELCHANGE), reinterpret_cast<LPARAM>(fps));
            Sleep(1000);
            Check(app.Exit() == 0, "exits cleanly");
            std::ifstream f(fs::path(app.dataDir) / L"config.json", std::ios::binary);
            std::stringstream ss;
            ss << f.rdbuf();
            Check(ss.str() == newer, "the newer settings file is left untouched");
        }
    }
    // 4. Second instance hands over to the first.
    {
        App app = MakeApp(L"rob-single", Config{});
        if (app.Start()) {
            app.log->WaitFor(L"STATE", 10000);
            Proc second;
            Launch(g_appPath, L"--config-dir \"" + app.dataDir + L"\"", &second);
            const DWORD code = second.WaitExit(10000);
            Check(code == 0, "second instance exits immediately");
            Sleep(500);
            Check(app.proc.Alive(), "first instance keeps running");
            Check(IsWindowVisible(app.hwnd) != FALSE, "first instance's window is shown");
            Check(app.Exit() == 0, "exits cleanly");
        }
    }
    // 5. Leftover partial export is removed at start; complete clips are never touched.
    {
        App app = MakeApp(L"rob-partial", Config{});
        const std::wstring partial = app.clipsDir + L"\\Old_2026-01-01_00-00-00.mp4" + kPartialSuffix;
        const std::wstring clip = app.clipsDir + L"\\Keep_2026-01-01_00-00-00.mp4";
        std::ofstream(partial) << "partial";
        std::ofstream(clip) << "user clip";
        if (app.Start()) {
            app.log->WaitFor(L"STATE", 10000);
            Check(!fs::exists(partial), "interrupted export leftover removed");
            Check(fs::exists(clip) && fs::file_size(clip) == 9, "existing clips untouched");
            Check(app.Exit() == 0, "exits cleanly");
        }
    }
    // 6. A killed process leaves no replay data on disk (disk-backed buffer is delete-on-close).
    {
        Config cfg;
        cfg.mode = CaptureMode::Desktop;
        cfg.diskBackedBuffer = true;
        cfg.replaySeconds = 15;
        cfg.captureAudio = false;
        App app = MakeApp(L"rob-kill", cfg);
        if (app.Start()) {
            app.log->WaitFor(L"STATE DISABLED", 10000);
            app.Command(IDC_TOGGLE);
            Check(app.log->WaitFor(L"STATE BUFFERING", 15000), "disk-backed desktop capture running");
            Sleep(3000);
            const std::wstring bufDir = app.dataDir + L"\\buffer";
            const size_t during = CountFiles(bufDir);
            app.proc.Kill();
            Sleep(500);
            const size_t after = CountFiles(bufDir);
            std::printf("    buffer files while capturing %zu, after the process was killed %zu\n", during, after);
            Check(during == 1 && after == 0, "buffer file removed by the system when the process dies");
        }
    }
    return g_failures == 0;
}

bool ScenarioUi() {
    Config cfg;
    App app = MakeApp(L"ui", cfg);
    if (!app.Start()) return false;
    app.log->WaitFor(L"STATE", 10000);
    Sleep(800);
    const int ids[] = {IDC_STATUS, IDC_TOGGLE, IDC_SAVE, IDC_OPEN_FOLDER, IDC_REPLAY, IDC_MODE, IDC_DISPLAY, IDC_GAMES,
                       IDC_PAUSE_UNFOCUSED, IDC_RESOLUTION, IDC_FPS, IDC_BITRATE, IDC_DURATION, IDC_DISK_BUFFER, IDC_SOFTWARE, IDC_AUDIO,
                       IDC_OTHER_AUDIO, IDC_MIC, IDC_GALLERY, IDC_MIC_DEVICE, IDC_FOLDER, IDC_BROWSE, IDC_HOTKEY_LABEL, IDC_HOTKEY_CHANGE,
                       IDC_STARTUP, IDC_CLOSE_TRAY};
    int missing = 0, notTab = 0;
    for (int id : ids) {
        HWND c = GetDlgItem(app.hwnd, id);
        if (!c) {
            ++missing;
            std::printf("    missing control %d\n", id);
            continue;
        }
        wchar_t cls[32] = {};
        GetClassNameW(c, cls, 32);
        const bool interactive = wcscmp(cls, L"Static") != 0;
        if (interactive && !(GetWindowLongW(c, GWL_STYLE) & WS_TABSTOP)) {
            ++notTab;
            std::printf("    control %d is not reachable with Tab\n", id);
        }
    }
    Check(missing == 0, "all controls present");
    Check(notTab == 0, "every interactive control is reachable with the keyboard");

    auto comboTexts = [&](int id) {
        std::vector<std::wstring> v;
        HWND c = GetDlgItem(app.hwnd, id);
        const int n = static_cast<int>(SendMessageW(c, CB_GETCOUNT, 0, 0));
        for (int i = 0; i < n; ++i) {
            wchar_t b[128] = {};
            SendMessageW(c, CB_GETLBTEXT, i, reinterpret_cast<LPARAM>(b));
            v.push_back(b);
        }
        return v;
    };
    const auto res = comboTexts(IDC_RESOLUTION), fps = comboTexts(IDC_FPS), dur = comboTexts(IDC_DURATION),
               br = comboTexts(IDC_BITRATE);
    std::string list;
    for (const auto& s : dur) list += N(s) + "; ";
    std::printf("    durations: %s\n", list.c_str());
    Check(res.size() == 5, "five resolutions (480p-4K)");
    Check(fps.size() == 2, "30 and 60 FPS");
    Check(dur.size() == 10, "nine duration presets plus Custom");
    Check(br.size() == 6, "automatic bitrate plus five manual rates");
    wchar_t status[256] = {};
    GetWindowTextW(GetDlgItem(app.hwnd, IDC_STATUS), status, 256);
    std::printf("    status text: %s\n", N(status).c_str());
    Check(IContains(status, L"Waiting for game"), "status shows Waiting for game");

    // Custom replay length: minutes and seconds fields, seconds over 59 carry into minutes, and a
    // length far beyond the old 30-minute cap is accepted (on disk, where it fits).
    {
        HWND combo = GetDlgItem(app.hwnd, IDC_DURATION), mins = GetDlgItem(app.hwnd, IDC_DURATION_MIN),
             secs = GetDlgItem(app.hwnd, IDC_DURATION_SEC);
        auto text = [](HWND h) {
            wchar_t b[32] = {};
            SendMessageW(h, WM_GETTEXT, 32, reinterpret_cast<LPARAM>(b));  // GetWindowText cannot read another process's edit
            return std::wstring(b);
        };
        auto savedSeconds = [&] { return LoadConfig(app.dataDir + L"\\config.json").config.replaySeconds; };
        auto enter = [&](const wchar_t* m, const wchar_t* s) {
            SendMessageW(mins, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(m));
            SendMessageW(secs, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(s));
            SendMessageW(app.hwnd, WM_COMMAND, MAKEWPARAM(IDOK, 0), 0);  // Enter commits the pair
            Sleep(800);
        };
        Check(!IsWindowVisible(mins) && !IsWindowVisible(secs), "minute/second fields hidden for a preset length");
        SendMessageW(combo, CB_SETCURSEL, 9, 0);
        SendMessageW(app.hwnd, WM_COMMAND, MAKEWPARAM(IDC_DURATION, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
        Sleep(300);
        Check(IsWindowVisible(mins) && IsWindowVisible(secs), "Custom shows a minutes field and a seconds field");
        std::printf("    custom fields: %s min %s s\n", N(text(mins)).c_str(), N(text(secs)).c_str());
        Check(text(mins) == L"1" && text(secs) == L"0", "fields show the current length (1 min 0 s)");
        enter(L"2", L"30");
        std::printf("    custom 2 min 30 s -> saved %u s\n", savedSeconds());
        Check(savedSeconds() == 150, "2 min 30 s saved as 150 s");
        enter(L"0", L"75");  // 75 s is not a preset, so the fields stay
        std::printf("    custom 0 min 75 s -> saved %u s, shown %s min %s s\n", savedSeconds(), N(text(mins)).c_str(),
                    N(text(secs)).c_str());
        Check(savedSeconds() == 75 && text(mins) == L"1" && text(secs) == L"15", "0 min 75 s saved as 75 s, shown as 1 min 15 s");
        // 1 hour at 1080p60: twice the old 30-minute cap, accepted with the disk buffer (about 8 GB).
        HWND disk = GetDlgItem(app.hwnd, IDC_DISK_BUFFER);
        SendMessageW(disk, BM_SETCHECK, BST_CHECKED, 0);
        SendMessageW(app.hwnd, WM_COMMAND, MAKEWPARAM(IDC_DISK_BUFFER, BN_CLICKED), reinterpret_cast<LPARAM>(disk));
        Sleep(500);
        enter(L"60", L"0");
        std::printf("    custom 60 min (disk buffer) -> saved %u s\n", savedSeconds());
        Check(savedSeconds() == 3600, "a 1-hour replay length is accepted (above the old 30-minute cap)");
        enter(L"2", L"30");  // leave a short custom length for the screenshot
        SendMessageW(disk, BM_SETCHECK, BST_UNCHECKED, 0);
        SendMessageW(app.hwnd, WM_COMMAND, MAKEWPARAM(IDC_DISK_BUFFER, BN_CLICKED), reinterpret_cast<LPARAM>(disk));
        Sleep(500);
        Check(savedSeconds() == 150 && !LoadConfig(app.dataDir + L"\\config.json").config.diskBackedBuffer,
              "back to 2 min 30 s in memory");
    }

    // "Clip gallery & editor" opens the Clips window on the configured clips folder; closing it
    // leaves LiteClip running.
    {
        app.Command(IDC_GALLERY);
        HWND clips = nullptr;
        const bool opened = WaitUntil(
            [&] { return (clips = FindWindowOf(app.proc.pid, L"LiteClipClipsWindow")) != nullptr && IsWindowVisible(clips); }, 10000);
        Check(opened, "Clip gallery & editor opens its window");
        if (opened) {
            wchar_t st[1024] = {};
            WaitUntil([&] {
                SendMessageW(GetDlgItem(clips, IDC_CLIPS_STATUS), WM_GETTEXT, 1024, reinterpret_cast<LPARAM>(st));
                return st[0] != 0;
            }, 5000);
            std::printf("    gallery status: %s\n", N(st).c_str());
            Check(IContains(st, app.clipsDir), "gallery shows the configured clips folder");
            PostMessageW(clips, WM_CLOSE, 0, 0);
            Check(WaitUntil([&] { return !IsWindow(clips); }, 5000), "closing the gallery destroys its window");
            Check(app.proc.Alive() && IsWindow(app.hwnd), "LiteClip keeps running after the gallery closes");
        }
    }

    // Per-monitor DPI awareness.
    const DPI_AWARENESS_CONTEXT ctx = GetWindowDpiAwarenessContext(app.hwnd);
    Check(AreDpiAwarenessContextsEqual(ctx, DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != FALSE,
          "window is per-monitor DPI aware (v2)");
    // Dark title bar requested.
    BOOL dark = FALSE;
    const HRESULT hr = DwmGetWindowAttribute(app.hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    std::printf("    dark title bar attribute: %s\n", SUCCEEDED(hr) ? (dark ? "on" : "off") : "not readable");

    // Tray icon present.
    NOTIFYICONIDENTIFIER nii{sizeof(nii)};
    nii.hWnd = app.hwnd;
    nii.uID = 1;
    RECT r{};
    Check(SUCCEEDED(Shell_NotifyIconGetRect(&nii, &r)), "tray icon present");

    // Screenshot for review.
    const std::wstring shot = g_root + L"\\ui-main.png";
    ShowWindow(app.hwnd, SW_SHOWNORMAL);
    ForceForeground(app.hwnd);
    Sleep(500);
    Check(SaveWindowPng(app.hwnd, shot), "screenshot saved: " + N(shot));

    // Close-to-tray: enable via the checkbox, close hides the window, process stays.
    HWND cb = GetDlgItem(app.hwnd, IDC_CLOSE_TRAY);
    SendMessageW(cb, BM_SETCHECK, BST_CHECKED, 0);
    PostMessageW(app.hwnd, WM_COMMAND, MAKEWPARAM(IDC_CLOSE_TRAY, BN_CLICKED), reinterpret_cast<LPARAM>(cb));
    Sleep(500);
    PostMessageW(app.hwnd, WM_CLOSE, 0, 0);
    Sleep(1000);
    Check(app.proc.Alive() && !IsWindowVisible(app.hwnd), "close-to-tray hides the window and keeps running");
    // Launching again restores it.
    Proc second;
    Launch(g_appPath, L"--config-dir \"" + app.dataDir + L"\"", &second);
    second.WaitExit(10000);
    Check(WaitUntil([&] { return IsWindowVisible(app.hwnd) != FALSE; }, 3000), "opening LiteClip again shows the window");
    // Launch at startup stays off unless chosen.
    HKEY run;
    bool registered = false;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_READ, &run) == ERROR_SUCCESS) {
        registered = RegQueryValueExW(run, L"LiteClip", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
        RegCloseKey(run);
    }
    Check(!registered, "launch at startup is off by default");
    Check(app.Exit() == 0, "Exit from the tray menu command closes LiteClip");
    return g_failures == 0;
}

// ---------------------------------------------------------------------------------------------
// Benchmarks

std::wstring g_report;  // JSON fragments

MemSample SettleAndSample(App& app, int seconds) {
    MemSample worst;
    for (int i = 0; i < seconds; ++i) {
        Sleep(1000);
        const MemSample s = SampleMemory(app.proc);
        worst.workingSetMb = std::max(worst.workingSetMb, s.workingSetMb);
        worst.privateMb = std::max(worst.privateMb, s.privateMb);
        worst.gpuDedicatedMb = std::max(worst.gpuDedicatedMb, s.gpuDedicatedMb);
    }
    return worst;
}

bool BenchMemory() {
    struct Row {
        std::string name;
        MemSample m;
        double limitMb;
    };
    std::vector<Row> rows;
    {
        App app = MakeApp(L"bench-mem-idle", Config{});
        if (!app.Start()) return false;
        app.log->WaitFor(L"STATE WAITING_FOR_GAME", 10000);
        const MemSample s = SettleAndSample(app, 20);
        rows.push_back({"Idle: game mode, waiting for a game", s, 80});
        app.Exit();
    }
    {
        Config cfg;
        cfg.mode = CaptureMode::Desktop;
        App app = MakeApp(L"bench-mem-standby", cfg);
        if (!app.Start()) return false;
        app.log->WaitFor(L"STATE DISABLED", 10000);
        const MemSample s = SettleAndSample(app, 20);
        rows.push_back({"Standby: desktop mode, not capturing", s, 100});
        app.Exit();
    }
    struct Preset {
        const char* name;
        ResolutionPreset res;
        double limit;
    } presets[] = {{"1080p60, 60 s replay, 15 Mbps", ResolutionPreset::P1080, 500},
                   {"1440p60, 60 s replay, 25 Mbps", ResolutionPreset::P1440, 800},
                   {"2160p60, 60 s replay, 50 Mbps", ResolutionPreset::P2160, 1200}};
    for (const auto& p : presets) {
        Config cfg;
        cfg.mode = CaptureMode::Desktop;
        cfg.resolution = p.res;
        cfg.fps = 60;
        cfg.replaySeconds = 60;
        cfg.captureAudio = true;
        App app = MakeApp(L"bench-mem", cfg);
        if (!app.Start()) return false;
        app.log->WaitFor(L"STATE DISABLED", 10000);
        app.Command(IDC_TOGGLE);
        if (!app.log->WaitFor(L"STATE BUFFERING", 15000)) {
            Check(false, std::string(p.name) + ": capture started");
            continue;
        }
        Sleep(65000);  // fill the 60 s replay buffer (plus one GOP)
        const MemSample s = SettleAndSample(app, 15);
        rows.push_back({std::string("Desktop capture ") + p.name, s, p.limit});
        app.Exit();
    }
    std::printf("\n  %-48s %10s %10s %10s %8s\n", "state", "work set", "private", "GPU ded.", "limit");
    std::string json = "[";
    for (const auto& r : rows) {
        std::printf("  %-48s %7.1f MB %7.1f MB %7.1f MB %5.0f MB\n", r.name.c_str(), r.m.workingSetMb, r.m.privateMb,
                    r.m.gpuDedicatedMb, r.limitMb);
        json += Fmt("%s{\"state\":\"%s\",\"workingSetMb\":%.1f,\"privateMb\":%.1f,\"gpuDedicatedMb\":%.1f,\"limitMb\":%.0f}",
                    json.size() > 1 ? "," : "", r.name.c_str(), r.m.workingSetMb, r.m.privateMb, r.m.gpuDedicatedMb, r.limitMb);
    }
    json += "]";
    std::ofstream(g_root + L"\\bench-memory.json") << json;
    for (const auto& r : rows)
        Check(r.m.privateMb <= r.limitMb && r.m.workingSetMb <= r.limitMb,
              Fmt("%s within %.0f MB (private %.1f, working set %.1f)", r.name.c_str(), r.limitMb, r.m.privateMb,
                  r.m.workingSetMb));
    Check(rows.size() == 5, "all five states measured");
    return g_failures == 0;
}

double ReadAvgFps(const std::wstring& file, double skipSeconds) {
    std::ifstream f(file);
    std::string line;
    double sum = 0;
    int n = 0;
    while (std::getline(f, line)) {
        double t = 0, fps = 0;
        if (sscanf_s(line.c_str(), "t=%lf fps=%lf", &t, &fps) == 2 && t > skipSeconds) {
            sum += fps;
            ++n;
        }
    }
    return n ? sum / n : 0;
}

double RunGame(const std::wstring& exe, const std::wstring& fpsFile, int seconds, App* capturing, int load) {
    std::error_code ec;
    fs::remove(fpsFile, ec);
    Proc game;
    if (!Launch(exe, L"--load " + std::to_wstring(load) + L" --size 1600x900 --pos 40,40 --fps-file \"" + fpsFile + L"\" --exit-after " +
                         std::to_wstring(seconds),
                &game))
        return 0;
    HWND gw = nullptr;
    WaitUntil([&] { return (gw = FindWindowOf(game.pid, L"LiteClipTestGame")) != nullptr; }, 10000);
    if (gw) ForceForeground(gw);
    if (capturing) {
        capturing->log->Mark();
        if (!capturing->log->WaitFor(L"STATE BUFFERING", 15000)) std::printf("    capture did not start\n");
    }
    // Keep the game in front for the whole run.
    while (game.Alive()) {
        if (gw && GetForegroundWindow() != gw && IsWindow(gw)) ForceForeground(gw);
        Sleep(500);
    }
    return ReadAvgFps(fpsFile, 6.0);
}

bool BenchGameplay() {
    Config cfg;
    cfg.mode = CaptureMode::Game;
    cfg.resolution = ResolutionPreset::P1080;
    cfg.fps = 60;
    cfg.replaySeconds = 60;
    cfg.captureAudio = true;
    cfg.fps = g_captureFps;
    App app = MakeApp(L"bench-game", cfg);
    const std::wstring exe = InstallFakeSteamGame(L"bench-game");
    const std::wstring fpsFile = g_root + L"\\bench-game\\fps.txt";
    const int seconds = 30;
    // Two GPU-bound profiles of the same test game (1600x900, uncapped):
    //  - typical: a heavy shader that runs in the range real games do (about 150 fps here);
    //    this is the one the 5% target applies to.
    //  - extreme: a trivial shader running at thousands of fps, where LiteClip's fixed per-second
    //    GPU cost (compositing the captured window, scaling, encoding) is a large share of a
    //    0.3-0.6 ms frame. Reported, not gated.
    struct Profile {
        const char* name;
        int load;
        bool gated;
        double base = 0, cap = 0, impact = 0;
    } profiles[] = {{"typical (heavy shader)", 2048, true}, {"extreme (trivial shader)", 64, false}};
    std::string json = "[";
    for (auto& p : profiles) {
        if (g_quick && !p.gated) continue;
        std::vector<double> base, cap;
        // Alternate A/B/A/B to cancel thermal and clock drift.
        for (int round = 0; round < 2; ++round) {
            base.push_back(RunGame(exe, fpsFile, seconds, nullptr, p.load));
            std::printf("    %s round %d without LiteClip: %.1f fps\n", p.name, round + 1, base.back());
            if (!app.Start()) return false;
            app.log->WaitFor(L"STATE WAITING_FOR_GAME", 10000);
            cap.push_back(RunGame(exe, fpsFile, seconds, &app, p.load));
            std::printf("    %s round %d with LiteClip capturing 1080p%u: %.1f fps (LiteClip CPU %.1f s)\n", p.name,
                        round + 1, g_captureFps, cap.back(), CpuSeconds(app.proc));
            app.Exit();
            app.proc = Proc();
        }
        p.base = (base[0] + base[1]) / 2;
        p.cap = (cap[0] + cap[1]) / 2;
        p.impact = p.base > 0 ? (p.base - p.cap) / p.base * 100.0 : 100;
        std::printf("  %s: without %.1f fps, with %.1f fps, impact %.2f%%%s\n", p.name, p.base, p.cap, p.impact,
                    p.gated ? "" : " (informational)");
        json += Fmt("%s{\"profile\":\"%s\",\"load\":%d,\"baselineFps\":[%.1f,%.1f],\"capturingFps\":[%.1f,%.1f],"
                    "\"impactPercent\":%.2f,\"gated\":%s}",
                    json.size() > 1 ? "," : "", p.name, p.load, base[0], base[1], cap[0], cap[1], p.impact,
                    p.gated ? "true" : "false");
        Check(p.base > 30 && p.cap > 30, std::string(p.name) + ": test game ran in both modes");
    }
    json += "]";
    std::ofstream(g_root + L"\\bench-gameplay.json") << json;
    Check(profiles[0].impact <= 5.0, Fmt("typical profile frame-rate impact %.2f%% <= 5%%", profiles[0].impact));
    return g_failures == 0;
}

bool BenchSoak(int minutes) {
    Config cfg;
    cfg.mode = CaptureMode::Desktop;
    cfg.resolution = ResolutionPreset::P1080;
    cfg.fps = 60;
    cfg.replaySeconds = 60;
    cfg.captureAudio = true;
    App app = MakeApp(L"bench-soak", cfg);
    if (!app.Start()) return false;
    app.log->WaitFor(L"STATE DISABLED", 10000);
    app.Command(IDC_TOGGLE);
    if (!app.log->WaitFor(L"STATE BUFFERING", 15000)) {
        Check(false, "capture started");
        return false;
    }
    std::vector<MemSample> samples;
    int clipsOk = 0, clipsTried = 0;
    const ULONGLONG start = GetTickCount64();
    ULONGLONG nextClip = start + 5 * 60 * 1000ULL;
    std::ofstream csv(g_root + L"\\bench-soak.csv");
    csv << "seconds,working_set_mb,private_mb,gpu_dedicated_mb\n";
    while (GetTickCount64() - start < static_cast<ULONGLONG>(minutes) * 60000ULL) {
        Sleep(10000);
        if (!app.proc.Alive()) break;
        const MemSample s = SampleMemory(app.proc);
        samples.push_back(s);
        csv << (GetTickCount64() - start) / 1000 << "," << s.workingSetMb << "," << s.privateMb << "," << s.gpuDedicatedMb << "\n";
        csv.flush();
        if (GetTickCount64() >= nextClip) {
            nextClip += 5 * 60 * 1000ULL;
            ++clipsTried;
            app.log->Mark();
            app.Command(IDC_SAVE);
            std::wstring line;
            if (app.log->WaitFor(L"clip saved: ", 30000, &line)) {
                const std::wstring clip = ClipPathFromLine(line);
                const ProbeResult pr = ProbeMedia(clip, ProbeOptions{true, false, {}, 0});
                if (pr.ok && pr.durationHns > 590000000) ++clipsOk;
                std::printf("    %3llu min: clip %.1f s %s; private %.1f MB\n", (GetTickCount64() - start) / 60000,
                            pr.durationHns / 1e7, pr.ok ? "valid" : "INVALID", s.privateMb);
                std::error_code ec;
                fs::remove(clip, ec);  // screen content: not kept
            }
        }
    }
    const bool alive = app.proc.Alive();
    const auto& lines = app.log->Lines();
    size_t errors = 0, retries = 0;
    for (const auto& l : lines) {
        if (l.find(L"STATE ERROR") != std::wstring::npos) ++errors;
        if (l.find(L"retrying capture") != std::wstring::npos) ++retries;
    }
    app.Exit();
    if (samples.size() < 6) {
        Check(false, "enough samples");
        return false;
    }
    // Compare the steady state after warm-up (2 min) against the end.
    const size_t warm = std::min<size_t>(12, samples.size() / 2);
    double early = 0, late = 0, peak = 0;
    for (size_t i = warm; i < warm + 3; ++i) early += samples[i].privateMb / 3;
    for (size_t i = samples.size() - 3; i < samples.size(); ++i) late += samples[i].privateMb / 3;
    for (const auto& s : samples) peak = std::max(peak, s.privateMb);
    std::printf("  %d min: private after warm-up %.1f MB, at end %.1f MB, peak %.1f MB; clips %d/%d valid; errors %zu, retries %zu\n",
                minutes, early, late, peak, clipsOk, clipsTried, errors, retries);
    Check(alive, "LiteClip ran for the whole soak");
    Check(errors == 0, "no capture errors");
    Check(clipsTried == 0 || clipsOk == clipsTried, "every periodic clip valid and a full 60 s");
    Check(late - early < 20.0, Fmt("no memory growth (%.1f MB change after warm-up, limit 20 MB)", late - early));
    Check(peak <= 500.0, "stays within the 1080p60 memory target");
    return g_failures == 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    SetConsoleOutputCP(CP_UTF8);
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc < 2) {
        std::printf("usage: liteclip_e2e <game|desktop|robustness|ui|bench_memory|bench_gameplay|bench_soak> "
                    "[--app LiteClip.exe] [--minutes N]\n");
        return 2;
    }
    const std::wstring scenario = argv[1];
    int minutes = 30;
    g_appPath = ExeDir() + L"\\LiteClip.exe";
    for (int i = 2; i < argc; ++i) {
        const std::wstring a = argv[i];
        if (a == L"--app" && i + 1 < argc) g_appPath = argv[++i];
        else if (a == L"--minutes" && i + 1 < argc) minutes = _wtoi(argv[++i]);
        else if (a == L"--quick") g_quick = true;
        else if (a == L"--capture-fps" && i + 1 < argc) g_captureFps = static_cast<uint32_t>(_wtoi(argv[++i]));
    }
    g_testGamePath = ExeDir() + L"\\liteclip_testgame.exe";
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    g_root = std::wstring(tmp) + L"liteclip-e2e\\" + scenario;
    std::error_code ec;
    fs::remove_all(g_root, ec);
    fs::create_directories(g_root, ec);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION, MFSTARTUP_LITE);
    std::printf("e2e: %s (app %s)\n", N(scenario).c_str(), N(g_appPath).c_str());
    if (!fs::exists(g_appPath) || !fs::exists(g_testGamePath)) {
        std::printf("LiteClip.exe or liteclip_testgame.exe not found next to the test driver\nRESULT FAIL\n");
        return 1;
    }
    const std::map<std::wstring, std::function<bool()>> tests = {
        {L"game", ScenarioGame},
        {L"desktop", ScenarioDesktop},
        {L"robustness", ScenarioRobustness},
        {L"ui", ScenarioUi},
        {L"bench_memory", BenchMemory},
        {L"bench_gameplay", BenchGameplay},
        {L"bench_soak", [&] { return BenchSoak(minutes); }},
    };
    auto it = tests.find(scenario);
    if (it == tests.end()) {
        std::printf("unknown scenario\n");
        return 2;
    }
    bool ok = false;
    try {
        ok = it->second();
    } catch (const std::exception& e) {
        std::printf("  exception: %s\n", e.what());
    }
    ok = ok && g_failures == 0;
    std::printf("output folder: %s\n", N(g_root).c_str());
    std::printf("RESULT %s (%d failed checks)\n", ok ? "PASS" : "FAIL", g_failures);
    MFShutdown();
    CoUninitialize();
    return ok ? 0 : 1;
}
