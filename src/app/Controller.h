#pragma once
// Application core: owns the configuration, the capture state machine, the active capture
// session and the clip exporter. All decisions run on one worker thread (a serial executor with
// timed tasks), so state transitions are deterministic and the UI thread never blocks on
// capture/encoder setup. The UI is told about changes with posted window messages.

#include "core/CaptureState.h"
#include "core/Config.h"
#include "export/ClipExporter.h"
#include "session/CaptureSession.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lc {

constexpr UINT WM_APP_STATUS = WM_APP + 1;   // controller status changed
constexpr UINT WM_APP_NOTICE = WM_APP + 2;   // controller queued a user notice
constexpr UINT WM_APP_TRAY = WM_APP + 3;     // tray icon callback
constexpr UINT WM_APP_RESCAN = WM_APP + 4;   // game monitor: re-evaluate the foreground window

struct ForegroundInfo {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    bool isGame = false;
    bool capturable = false;   // valid capture target right now (visible, not minimized, big enough)
    std::wstring gameName;
    std::wstring exePath;
};

struct AppStatus {
    CaptureState state = CaptureState::Disabled;
    CaptureMode mode = CaptureMode::Game;
    std::wstring detail;          // game name, display label or error text
    bool exporting = false;
    int64_t available = 0;        // 100 ns of exportable footage
    int64_t retention = 0;
    std::wstring encoder;
    bool hardwareEncoder = false;
    uint64_t bufferUsed = 0, bufferCapacity = 0;
    bool diskBacked = false;
    bool audioActive = false;
    bool desktopEnabled = false;
    bool userPaused = false;
};

struct Notice {
    enum class Kind { Info, ClipSaved, Warning, Error } kind = Kind::Info;
    std::wstring text;
    std::wstring path;  // ClipSaved: the clip
    double seconds = 0; // ClipSaved: its length
};

class Controller {
public:
    Controller(HWND notifyWindow, Config initial, std::wstring configPath);
    ~Controller();
    Controller(const Controller&) = delete;
    Controller& operator=(const Controller&) = delete;

    void Start();
    // Stops capture, waits for exports (bounded) and joins the worker. Idempotent.
    void Shutdown(DWORD exportWaitMs);

    // Commands. Thread-safe; executed asynchronously on the worker in call order.
    void SetCaptureEnabled(bool enabled);        // game mode: arm/disarm; desktop mode: explicit start/stop
    void SetUserPaused(bool paused);             // desktop mode manual suspension
    void ApplyConfig(const Config& cfg);         // persists and restarts the pipeline when needed
    void OnForeground(const ForegroundInfo& fg);
    void OnProcessExited(DWORD pid);
    void OnWorkstationLocked(bool locked);
    void OnSystemSuspend(bool suspended);
    void OnSecureDesktop(bool active);           // UAC / credential prompt on the secure desktop
    void OnDisplaysChanged();
    void SaveClip();

    AppStatus GetStatus() const;
    Config GetConfig() const;
    std::vector<Notice> TakeNotices();
    void PostNotice(Notice::Kind kind, const std::wstring& text, const std::wstring& path = {}, double seconds = 0);

    // Diagnostics for logs/tests: counters since start.
    uint64_t SessionsStarted() const;

private:
    using Task = std::function<void()>;
    void Post(Task t);
    void PostDelayed(DWORD ms, Task t);
    void Run();

    // Worker-thread only.
    void Evaluate();
    void Heartbeat();
    void TakeClip(uint64_t generation);
    void Persist();
    void Transition(CaptureState s, const std::wstring& detail = {});
    bool StartGameSession(const ForegroundInfo& fg);
    bool StartDesktopSession();
    bool StartSession(SessionConfig sc, const std::wstring& label);
    void StopSession(const wchar_t* why);
    void OnSessionError(uint64_t generation, HRESULT hr, const std::wstring& msg);
    void OnSessionClosed(uint64_t generation);
    void ScheduleRetry();
    void WaitForResources(const std::wstring& reason);
    void PublishStatus();
    SessionConfig BaseSessionConfig() const;

    HWND notify_;
    std::wstring configPath_;
    ClipExporter exporter_;

    // Worker queue.
    struct Timed {
        int64_t due;
        uint64_t seq;
        Task task;
    };
    mutable std::mutex qm_;
    std::condition_variable qcv_;
    std::deque<Task> queue_;
    std::vector<Timed> timed_;
    uint64_t timedSeq_ = 0;
    bool quit_ = false;
    std::thread worker_;

    // State (worker thread; mirrored into status_ under statusMutex_).
    Config config_;
    CaptureState state_ = CaptureState::Disabled;
    std::unique_ptr<CaptureSession> session_;
    uint64_t generation_ = 0;
    ForegroundInfo foreground_;
    ForegroundInfo target_;  // game mode: the game being captured
    bool desktopEnabled_ = false;
    bool userPaused_ = false;
    bool locked_ = false;
    bool suspended_ = false;
    bool secureDesktop_ = false;
    bool configError_ = false;  // settings cannot work (budget, missing display): wait for a change
    uint32_t failures_ = 0;
    HWND failedWindow_ = nullptr;
    bool retryPending_ = false;
    uint64_t resourceCheck_ = 0;          // newest free memory/disk re-check; older timers are ignored
    bool resourceNoticeShown_ = false;    // told the user once; the re-checks are silent
    std::wstring errorText_;
    std::wstring detail_;
    std::wstring sessionLabel_;  // what the current session captures (game or display name)
    int64_t lastSaveRequest_ = 0;
    bool audioFallbackWarned_ = false;
    uint64_t sessionsStarted_ = 0;
    uint64_t heartbeats_ = 0;
    bool lowMemoryWarned_ = false;

    mutable std::mutex statusMutex_;
    AppStatus status_;
    Config configSnapshot_;  // last configuration published by the worker
    std::vector<Notice> notices_;
};

}  // namespace lc
