// LiteClip entry point: single instance per data directory, logging, configuration, window.

#include "core/ConfigStore.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Util.h"
#include "export/ClipExporter.h"
#include "ui/MainWindow.h"

#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <uxtheme.h>

#include <string>
#include <vector>

namespace {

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

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int showCommand) {
    HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    SetSearchPathMode(BASE_SEARCH_PATH_ENABLE_SAFE_SEARCHMODE | BASE_SEARCH_PATH_PERMANENT);

    const Args args = ParseArgs();
    if (!args.configDir.empty()) lc::SetDataDirectoryOverride(args.configDir);
    const std::wstring dataDir = lc::DataDirectory();
    const uintptr_t tag = InstanceTag(dataDir);

    const std::wstring mutexName = L"Local\\LiteClip-" + std::to_wstring(tag);
    lc::UniqueHandle mutex(CreateMutexW(nullptr, TRUE, mutexName.c_str()));
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        FindCtx ctx{tag, nullptr};
        EnumWindows(FindInstance, reinterpret_cast<LPARAM>(&ctx));
        if (ctx.found) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(ctx.found, lc::ui::WM_APP_ACTIVATE, 0, 0);
        }
        return 0;
    }

    lc::log::Init(lc::LogDirectory());
    lc::log::Info(L"LiteClip 1.0.0 starting (data " + dataDir + L")");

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
    if (loaded.corrupted)
        notes.push_back(L"Your settings file was unreadable and has been reset. A copy was kept at " + loaded.backupPath);
    if (loaded.newerVersion) {
        notes.push_back(L"Your settings were saved by a newer LiteClip; defaults are used and changes will not be saved.");
        configPath.clear();
    }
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
