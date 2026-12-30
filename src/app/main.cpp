// LiteClip entry point: single instance per data directory, logging, configuration, window.

#include "core/ConfigStore.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Util.h"
#include "export/ClipExporter.h"
#include "ui/MainWindow.h"

#include <windows.h>
#include <winrt/base.h>
#include <commctrl.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <atomic>
#include <csignal>
#include <exception>
#include <string>
#include <vector>

namespace {

constexpr char kVersion[] = "1.0.2";

struct Args {
    bool tray = false;
    std::wstring configDir;
};

Args ParseArgs() {
    Args a;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return a;
    for (int i = 1; i < argc; ++i) {
        const std::wstring arg = argv[i];
        if (arg == L"--tray") a.tray = true;
        else if (arg == L"--config-dir" && i + 1 < argc) a.configDir = argv[++i];
    }
    LocalFree(argv);
    return a;
}

// FNV-1a of the lower-cased data directory: one instance per data directory, so tests with an
// isolated --config-dir never interfere with the user's own LiteClip.
uintptr_t InstanceTag(const std::wstring& dataDir) {
    uint64_t h = 1469598103934665603ull;
    for (wchar_t c : lc::ToLower(dataDir)) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ull;
    }
    return static_cast<uintptr_t>(h & 0x7fffffff) | 1;
}

struct FindCtx {
    uintptr_t tag;
    HWND found;
};

BOOL CALLBACK FindInstance(HWND hwnd, LPARAM lp) {
    auto* ctx = reinterpret_cast<FindCtx*>(lp);
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, lc::ui::kMainWindowClass) == 0 &&
        reinterpret_cast<uintptr_t>(GetPropW(hwnd, lc::ui::kInstanceProp)) == ctx->tag) {
        ctx->found = hwnd;
        return FALSE;
    }
    return TRUE;
}

enum class Existing { TakenOver, Activated, Stuck };

// Another LiteClip owns the mutex. Show its window if it answers. If it is just closing, wait for
// it and start normally. If it neither shows a window nor exits, report that: exiting silently here
// would make every later start (also as administrator) look as if nothing happened.
Existing HandleExistingInstance(HANDLE mutex, uintptr_t tag, bool activate) {
    const ULONGLONG deadline = GetTickCount64() + 10000;
    do {
        const DWORD w = WaitForSingleObject(mutex, 200);
        if (w == WAIT_OBJECT_0 || w == WAIT_ABANDONED) return Existing::TakenOver;
        FindCtx ctx{tag, nullptr};
        EnumWindows(FindInstance, reinterpret_cast<LPARAM>(&ctx));
        DWORD_PTR ignored = 0;
        if (ctx.found && SendMessageTimeoutW(ctx.found, WM_NULL, 0, 0, SMTO_ABORTIFHUNG, 2000, &ignored)) {
            if (activate) {
                AllowSetForegroundWindow(ASFW_ANY);
                PostMessageW(ctx.found, lc::ui::WM_APP_ACTIVATE, 0, 0);
            }
            return Existing::Activated;
        }
    } while (GetTickCount64() < deadline);
    return Existing::Stuck;
}

// Last-resort crash report, so LiteClip never just disappears. Uses fixed buffers and its own file:
// the heap or the log's lock may be unusable at this point.
wchar_t g_crashFile[1024] = {};
std::atomic_flag g_crashReported = ATOMIC_FLAG_INIT;

void ReportCrash(DWORD code, const void* address) {
    if (g_crashReported.test_and_set()) return;
    const auto base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    const auto at = reinterpret_cast<uintptr_t>(address);
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[160];
    const int n = sprintf_s(line, "%04u-%02u-%02u %02u:%02u:%02u LiteClip %s crashed: code 0x%08lX, offset 0x%llX\r\n", t.wYear,
                            t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, kVersion, code,
                            static_cast<unsigned long long>(at >= base ? at - base : at));
    HANDLE f = CreateFileW(g_crashFile, FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD done = 0;
        if (n > 0) WriteFile(f, line, static_cast<DWORD>(n), &done, nullptr);
        CloseHandle(f);
    }
    wchar_t msg[1400];
    swprintf_s(msg, L"LiteClip stopped because of an unexpected error (0x%08lX).\n\nDetails were saved to:\n%s", code, g_crashFile);
    MessageBoxW(nullptr, msg, L"LiteClip", MB_ICONERROR | MB_OK | MB_SETFOREGROUND);
}

LONG WINAPI OnUnhandledException(EXCEPTION_POINTERS* e) {
    ReportCrash(e->ExceptionRecord->ExceptionCode, e->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH;  // Windows Error Reporting still records it
}

void OnAbort(int) { ReportCrash(static_cast<DWORD>(STATUS_FATAL_APP_EXIT), nullptr); }

int RunApp(const Args& args, uintptr_t tag, int showCommand);

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int showCommand) {
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT);

    const Args args = ParseArgs();
    if (!args.configDir.empty()) lc::SetDataDirectoryOverride(args.configDir);
    const std::wstring dataDir = lc::DataDirectory();
    const uintptr_t tag = InstanceTag(dataDir);
    wcsncpy_s(g_crashFile, (dataDir + L"\\logs\\crash.log").c_str(), _TRUNCATE);
    SetUnhandledExceptionFilter(OnUnhandledException);
    std::signal(SIGABRT, OnAbort);

    const std::wstring mutexName = L"Local\\LiteClip-" + std::to_wstring(tag);
    lc::UniqueHandle mutex(CreateMutexW(nullptr, TRUE, mutexName.c_str()));
    if (mutex.valid() && GetLastError() == ERROR_ALREADY_EXISTS) {
        switch (HandleExistingInstance(mutex.get(), tag, !args.tray)) {
            case Existing::TakenOver: break;
            case Existing::Activated: return 0;
            case Existing::Stuck:
                if (!args.tray)
                    MessageBoxW(nullptr,
                                L"LiteClip is already running but is not responding, so its window cannot be shown.\n\n"
                                L"Open Task Manager (Ctrl+Shift+Esc), end every \"LiteClip\" entry, then start LiteClip again.",
                                L"LiteClip", MB_ICONWARNING | MB_OK | MB_SETFOREGROUND);
                return 2;
        }
    }

    lc::log::Init(lc::LogDirectory());
    lc::log::Info(L"LiteClip " + lc::Utf8ToWide(kVersion) + L" starting (data " + dataDir + L")");
    std::string what;
    try {
        return RunApp(args, tag, showCommand);
    } catch (const std::exception& e) {
        what = e.what();
    } catch (const winrt::hresult_error& e) {
        what = lc::WideToUtf8(e.message());
    }
    lc::log::Error(L"unexpected error: " + lc::Utf8ToWide(what));
    MessageBoxW(nullptr, (L"LiteClip could not continue: " + lc::Utf8ToWide(what) + L"\n\nThe log is in:\n" + dataDir + L"\\logs").c_str(),
                L"LiteClip", MB_ICONERROR | MB_OK | MB_SETFOREGROUND);
    return 1;
}

namespace {

int RunApp(const Args& args, uintptr_t tag, int showCommand) {
    lc::ComInit com(COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    lc::MfInit mf;
    if (FAILED(mf.hr())) {
        lc::log::Error(L"Media Foundation unavailable: " + lc::HrToString(mf.hr()));
        MessageBoxW(nullptr,
                    L"LiteClip needs Windows Media Foundation, which is not available on this PC.\n\n"
                    L"On Windows N editions, install the Media Feature Pack from Settings > Apps > Optional features.",
                    L"LiteClip", MB_ICONERROR | MB_OK);
        return 1;
    }
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_HOTKEY_CLASS};
    InitCommonControlsEx(&icc);
    BufferedPaintInit();

    lc::ConfigLoadResult loaded = lc::LoadConfig(lc::ConfigPath());
    std::vector<std::wstring> notes = loaded.notes;
    std::wstring configPath = lc::ConfigPath();
    if (loaded.corrupted && !loaded.backupPath.empty())
        notes.push_back(L"Your settings file was unreadable and has been reset. A copy was kept at " + loaded.backupPath);
    if (loaded.newerVersion)
        notes.push_back(L"Your settings were saved by a newer LiteClip; defaults are used and changes will not be saved.");
    else if (!loaded.SafeToSave())
        notes.push_back(L"Your settings file could not be opened or backed up, so it was left as it is. Defaults are used and "
                        L"changes will not be saved. Restart LiteClip to try again.");
    if (!loaded.SafeToSave()) configPath.clear();
    for (const auto& n : notes) lc::log::Warn(L"config: " + n);

    // Remove leftovers of an interrupted export (never complete clips).
    const std::wstring clips = loaded.config.outputDirectory.empty() ? lc::DefaultClipsDirectory() : loaded.config.outputDirectory;
    if (lc::DirectoryExists(clips)) lc::CleanupPartialFiles(clips);

    int code = 0;
    {
        lc::ui::MainWindow window(loaded.config, configPath, notes, tag);
        if (!window.Create(args.tray, showCommand)) {
            lc::log::Error(L"window creation failed: " + lc::FormatWin32Error(GetLastError()));
            MessageBoxW(nullptr, L"LiteClip could not create its window.", L"LiteClip", MB_ICONERROR | MB_OK);
            return 1;
        }
        code = window.Run();
    }
    BufferedPaintUnInit();
    lc::log::Info(L"LiteClip exited");
    lc::log::Shutdown();
    return code;
}

}  // namespace
