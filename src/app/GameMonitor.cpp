#include "app/GameMonitor.h"

#include "core/Log.h"
#include "core/Util.h"
#include "detect/ProcessInfo.h"

namespace lc {
namespace {
GameMonitor* g_monitor = nullptr;  // WinEvent callbacks carry no context; one monitor per process
HWND g_notify = nullptr;
}  // namespace

GameMonitor::GameMonitor(HWND notifyWindow, Controller* controller) : notify_(notifyWindow), controller_(controller) {}

GameMonitor::~GameMonitor() { Stop(); }

bool GameMonitor::Start() {
    g_monitor = this;
    g_notify = notify_;
    const DWORD flags = WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS;
    hooks_[0] = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0, flags);
    hooks_[1] = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0, flags);
    hooks_[2] = SetWinEventHook(EVENT_SYSTEM_MOVESIZEEND, EVENT_SYSTEM_MOVESIZEEND, nullptr, WinEventProc, 0, 0, flags);
    hooks_[3] = SetWinEventHook(EVENT_SYSTEM_DESKTOPSWITCH, EVENT_SYSTEM_DESKTOPSWITCH, nullptr, WinEventProc, 0, 0, flags);
    if (!hooks_[0]) {
        log::Error(L"SetWinEventHook failed: " + FormatWin32Error(GetLastError()));
        return false;
    }
    Rescan(true);
    return true;
}

void GameMonitor::Stop() {
    for (auto& h : hooks_) {
        if (h) UnhookWinEvent(h);
        h = nullptr;
    }
    if (notify_) {
        KillTimer(notify_, kCoalesceTimer);
        KillTimer(notify_, kSlowTimer);
    }
    UnwatchProcess();
    if (g_monitor == this) g_monitor = nullptr;
}

void GameMonitor::SetRules(const ClassifierRules& rules) {
    rules_ = rules;
    Rescan(true);
}

void CALLBACK GameMonitor::WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (event != EVENT_SYSTEM_DESKTOPSWITCH && (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd)) return;
    if (g_notify) PostMessageW(g_notify, WM_APP_RESCAN, 0, 0);
}

// The secure desktop (UAC, credential prompts, Ctrl+Alt+Del) is a different desktop that this
// process cannot open; while it is the input desktop, capture is suspended.
void GameMonitor::CheckInputDesktop() {
    bool secure = true;
    if (HDESK d = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS)) {
        wchar_t name[64] = {};
        DWORD needed = 0;
        if (GetUserObjectInformationW(d, UOI_NAME, name, sizeof(name), &needed)) secure = _wcsicmp(name, L"Default") != 0;
        CloseDesktop(d);
    }
    if (secure != secureDesktop_) {
        secureDesktop_ = secure;
        controller_->OnSecureDesktop(secure);
    }
}

void GameMonitor::RequestRescan() {
    // Coalesce bursts (alt-tab, restore animations) into one evaluation.
    SetTimer(notify_, kCoalesceTimer, 120, nullptr);
}

bool GameMonitor::OnTimer(UINT_PTR id) {
    if (id == kCoalesceTimer) {
        KillTimer(notify_, kCoalesceTimer);
        Rescan(false);
        return true;
    }
    if (id == kSlowTimer) {
        Rescan(false);
        return true;
    }
    return false;
}

std::wstring GameMonitor::CachedProductName(const std::wstring& exePath) {
    const std::wstring key = ToLower(exePath);
    auto it = productNames_.find(key);
    if (it != productNames_.end()) return it->second;
    if (productNames_.size() >= 256) productNames_.clear();
    std::wstring name = ProductNameOf(exePath);
    productNames_.emplace(key, name);
    return name;
}

void GameMonitor::Rescan(bool force) {
    CheckInputDesktop();
    ForegroundInfo info;
    HWND fg = GetForegroundWindow();
    if (fg) fg = GetAncestor(fg, GA_ROOT);
    WindowProcess wp;
    if (fg && QueryWindowProcess(fg, &wp) && wp.pid != GetCurrentProcessId()) {
        ProcessFacts facts;
        facts.exePath = wp.exePath;
        facts.windowClass = wp.windowClass;
        facts.windowTitle = wp.windowTitle;
        // Version resources are read only for user-registered programs (for a friendly name);
        // other rules derive the name from the install layout.
        for (const auto& g : rules_.userGames) {
            if (IEquals(Trim(g), wp.exePath) || IEquals(Trim(g), FileNameOf(wp.exePath))) {
                facts.productName = CachedProductName(wp.exePath);
                break;
            }
        }
        const Classification c = ClassifyProcess(facts, rules_, PathExists);
        info.hwnd = fg;
        info.pid = wp.pid;
        info.exePath = wp.exePath;
        info.isGame = c.isGame;
        info.gameName = c.displayName;
        info.capturable = c.isGame && IsCapturableGameWindow(fg, nullptr);
    }

    const bool changed = !haveLast_ || info.hwnd != last_.hwnd || info.pid != last_.pid || info.isGame != last_.isGame ||
                         info.capturable != last_.capturable || info.gameName != last_.gameName;
    // Keep re-checking slowly only while a recognized game is in front but not capturable yet.
    const bool wantSlow = info.isGame && !info.capturable && !IsIconic(info.hwnd);
    if (wantSlow != slowTimer_) {
        slowTimer_ = wantSlow;
        if (wantSlow) SetTimer(notify_, kSlowTimer, 1000, nullptr);
        else KillTimer(notify_, kSlowTimer);
    }
    if (!changed && !force) return;
    if (changed) {
        // Only the executable name is logged (never window titles).
        log::Info(L"foreground: " + (info.exePath.empty() ? std::wstring(L"(none)") : FileNameOf(info.exePath)) +
                  (info.isGame ? L" [game: " + info.gameName + (info.capturable ? L"]" : L", not capturable]") : L""));
    }
    last_ = info;
    haveLast_ = true;
    if (info.isGame) WatchProcess(info.pid);
    controller_->OnForeground(info);
}

void GameMonitor::WatchProcess(DWORD pid) {
    if (pid == watchedPid_) return;
    UnwatchProcess();
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return;
    // The context carries the pid itself; the callback never touches `this`.
    if (!RegisterWaitForSingleObject(&waitHandle_, h, ProcessExited, reinterpret_cast<PVOID>(static_cast<uintptr_t>(pid)),
                                     INFINITE, WT_EXECUTEONLYONCE)) {
        CloseHandle(h);
        waitHandle_ = nullptr;
        return;
    }
    watchedProcess_ = h;
    watchedPid_ = pid;
}

void GameMonitor::UnwatchProcess() {
    if (waitHandle_) {
        UnregisterWaitEx(waitHandle_, INVALID_HANDLE_VALUE);  // waits for a running callback
        waitHandle_ = nullptr;
    }
    if (watchedProcess_) {
        CloseHandle(watchedProcess_);
        watchedProcess_ = nullptr;
    }
    watchedPid_ = 0;
}

void CALLBACK GameMonitor::ProcessExited(PVOID context, BOOLEAN) {
    const DWORD pid = static_cast<DWORD>(reinterpret_cast<uintptr_t>(context));
    if (g_monitor) g_monitor->controller_->OnProcessExited(pid);
    if (g_notify) PostMessageW(g_notify, WM_APP_RESCAN, 0, 0);
}

}  // namespace lc
