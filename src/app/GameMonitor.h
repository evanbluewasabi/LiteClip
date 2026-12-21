#pragma once
// Event-driven foreground tracking. WinEvent hooks (out of context, no injection) report
// foreground changes, minimize/restore and move/size ends; the UI thread coalesces them and
// classifies the foreground window once. A slow re-check runs only while a recognized game's
// window is not yet capturable (e.g. a small splash screen). The game's process exit is watched
// with a thread-pool wait on its process handle.

#include "app/Controller.h"
#include "detect/GameClassifier.h"

#include <windows.h>

#include <map>
#include <mutex>
#include <string>

namespace lc {

class GameMonitor {
public:
    GameMonitor(HWND notifyWindow, Controller* controller);
    ~GameMonitor();
    GameMonitor(const GameMonitor&) = delete;
    GameMonitor& operator=(const GameMonitor&) = delete;

    bool Start();
    void Stop();
    void SetRules(const ClassifierRules& rules);

    // UI thread: called for WM_APP_RESCAN (coalesced through a short timer) and WM_TIMER.
    void RequestRescan();
    bool OnTimer(UINT_PTR id);
    // Forces a report even when nothing changed (e.g. after the rules changed).
    void Rescan(bool force);

    static constexpr UINT_PTR kCoalesceTimer = 0x4C01;
    static constexpr UINT_PTR kSlowTimer = 0x4C02;

private:
    static void CALLBACK WinEventProc(HWINEVENTHOOK hook, DWORD event, HWND hwnd, LONG idObject, LONG idChild,
                                      DWORD thread, DWORD time);
    static void CALLBACK ProcessExited(PVOID context, BOOLEAN timedOut);
    void CheckInputDesktop();
    void WatchProcess(DWORD pid);
    void UnwatchProcess();
    std::wstring CachedProductName(const std::wstring& exePath);

    HWND notify_;
    Controller* controller_;
    HWINEVENTHOOK hooks_[4] = {};
    bool secureDesktop_ = false;
    ClassifierRules rules_;
    ForegroundInfo last_;
    bool haveLast_ = false;
    bool slowTimer_ = false;
    std::map<std::wstring, std::wstring> productNames_;

    // Process-exit wait for the current game.
    DWORD watchedPid_ = 0;
    HANDLE watchedProcess_ = nullptr;
    HANDLE waitHandle_ = nullptr;
};

}  // namespace lc
