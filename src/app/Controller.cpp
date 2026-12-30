#include "app/Controller.h"

#include "audio/AudioDevices.h"
#include "capture/Displays.h"
#include "core/ConfigStore.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "resource/ResourceMonitor.h"

#include <mferror.h>

#include <algorithm>

namespace lc {
namespace {

constexpr uint32_t kMaxRetries = 3;
const DWORD kRetryDelaysMs[kMaxRetries] = {2000, 5000, 10000};
constexpr DWORD kResourceCheckMs = 15000;
constexpr int64_t kSaveDebounce = 1 * kTicksPerSecond;

std::wstring OutputDirectoryOf(const Config& c) {
    return c.outputDirectory.empty() ? DefaultClipsDirectory() : c.outputDirectory;
}

}  // namespace

Controller::Controller(HWND notifyWindow, Config initial, std::wstring configPath)
    : notify_(notifyWindow), configPath_(std::move(configPath)),
      exporter_([this](const ExportResult& r) {
          if (r.ok) PostNotice(Notice::Kind::ClipSaved, r.message, r.path, r.seconds);
          else PostNotice(Notice::Kind::Error, r.message);
          Post([this] { PublishStatus(); });
      }),
      config_(std::move(initial)) {
    std::lock_guard lock(statusMutex_);
    status_.mode = config_.mode;
    configSnapshot_ = config_;
}

Controller::~Controller() { Shutdown(0); }

void Controller::Start() {
    worker_ = std::thread([this] { Run(); });
    Post([this] {
        log::Info(std::wstring(L"STATE ") + CaptureStateName(state_) + L" (startup)");
        Evaluate();
    });
    PostDelayed(1000, [this] { Heartbeat(); });
}

// Once a second: refresh the published buffer statistics; once a minute: a diagnostics line
// (memory, buffer, frame counters) for troubleshooting and soak analysis.
void Controller::Heartbeat() {
    if (session_) PublishStatus();
    if (++heartbeats_ % 60 == 0) {
        static ResourceMonitor monitor;
        const ProcessResources r = monitor.Sample();
        std::wstring line = L"STATS state=" + std::wstring(CaptureStateName(state_)) +
                            L" ws_mb=" + std::to_wstring(r.workingSetBytes / (1024 * 1024)) +
                            L" private_mb=" + std::to_wstring(r.privateBytes / (1024 * 1024));
        if (session_) {
            const SessionStats st = session_->Stats();
            line += L" buffer_mb=" + std::to_wstring(st.buffer.usedBytes / (1024 * 1024)) + L"/" +
                    std::to_wstring(st.buffer.capacityBytes / (1024 * 1024)) +
                    L" available_s=" + std::to_wstring(st.buffer.availableDuration / kTicksPerSecond) +
                    L" frames=" + std::to_wstring(st.framesEncoded) + L" dropped=" + std::to_wstring(st.framesDropped) +
                    L" forced_evictions=" + std::to_wstring(st.buffer.forcedEvictions);
        }
        log::Info(line);
        if (session_ && monitor.SystemMemoryLow() && !lowMemoryWarned_) {
            lowMemoryWarned_ = true;
            PostNotice(Notice::Kind::Warning,
                       L"Windows reports low memory. Consider a shorter replay duration, a lower resolution or the "
                       L"disk-backed buffer.");
        }
    }
    PostDelayed(1000, [this] { Heartbeat(); });
}

void Controller::Shutdown(DWORD exportWaitMs) {
    if (!worker_.joinable()) return;
    // Stop capture on the worker so no session outlives the controller.
    Post([this] {
        StopSession(L"application exit");
        if (state_ != CaptureState::Disabled && IsTransitionAllowed(state_, CaptureState::Disabled))
            Transition(CaptureState::Disabled);
    });
    {
        std::lock_guard lock(qm_);
        quit_ = true;
    }
    qcv_.notify_all();
    worker_.join();
    exporter_.Shutdown(exportWaitMs);
}

void Controller::Post(Task t) {
    {
        std::lock_guard lock(qm_);
        if (quit_) return;
        if (queue_.size() >= 1024) {
            log::Warn(L"controller queue full; dropping a command");
            return;
        }
        queue_.push_back(std::move(t));
    }
    qcv_.notify_one();
}

void Controller::PostDelayed(DWORD ms, Task t) {
    {
        std::lock_guard lock(qm_);
        if (quit_) return;
        timed_.push_back({QpcNow100ns() + static_cast<int64_t>(ms) * 10000, ++timedSeq_, std::move(t)});
    }
    qcv_.notify_one();
}

void Controller::Run() {
    SetThreadName(L"LiteClip controller");
    ComInit com(COINIT_MULTITHREADED);
    for (;;) {
        Task task;
        {
            std::unique_lock lock(qm_);
            for (;;) {
                // Drain queued commands first, including the shutdown command posted before quit_.
                if (!queue_.empty()) {
                    task = std::move(queue_.front());
                    queue_.pop_front();
                    break;
                }
                if (quit_) break;
                const int64_t now = QpcNow100ns();
                auto due = std::min_element(timed_.begin(), timed_.end(), [](const Timed& a, const Timed& b) {
                    return a.due != b.due ? a.due < b.due : a.seq < b.seq;
                });
                if (due != timed_.end() && due->due <= now) {
                    task = std::move(due->task);
                    timed_.erase(due);
                    break;
                }
                if (due != timed_.end())
                    qcv_.wait_for(lock, std::chrono::microseconds((due->due - now) / 10 + 1));
                else
                    qcv_.wait(lock);
            }
            if (!task) {
                timed_.clear();
                break;
            }
        }
        try {
            task();
        } catch (const std::exception& e) {
            log::Error(L"controller task failed: " + Utf8ToWide(e.what()));
        } catch (...) {
            log::Error(L"controller task failed with an unknown exception");
        }
    }
    StopSession(L"worker exit");
}

// ---------------------------------------------------------------------------------------------
// Commands

void Controller::Persist() {
    if (configPath_.empty()) return;  // the settings file must not be overwritten (see SafeToSave)
    std::wstring err;
    if (!SaveConfig(configPath_, config_, &err)) PostNotice(Notice::Kind::Warning, L"Settings could not be saved: " + err);
}

void Controller::SetCaptureEnabled(bool enabled) {
    Post([this, enabled] {
        configError_ = false;
        failures_ = 0;
        retryPending_ = false;
        resourceNoticeShown_ = false;
        failedWindow_ = nullptr;
        errorText_.clear();
        if (config_.mode == CaptureMode::Game) {
            if (config_.gameCaptureEnabled != enabled) {
                config_.gameCaptureEnabled = enabled;
                Persist();
            }
        } else {
            desktopEnabled_ = enabled;
            userPaused_ = false;
        }
        log::Info(std::wstring(L"capture ") + (enabled ? L"enabled" : L"disabled") + L" by the user");
        Evaluate();
    });
}

void Controller::SetUserPaused(bool paused) {
    Post([this, paused] {
        userPaused_ = paused;
        Evaluate();
    });
}

void Controller::ApplyConfig(const Config& cfg) {
    Post([this, cfg] {
        const Config old = config_;
        config_ = cfg;
        configError_ = false;
        Persist();
        if (old.mode != cfg.mode) {
            // Switching modes ends the previous session and clears its buffer. Desktop capture
            // always needs a fresh explicit activation.
            StopSession(L"capture mode changed");
            desktopEnabled_ = false;
            userPaused_ = false;
            failures_ = 0;
            errorText_.clear();
            log::Info(std::wstring(L"capture mode: ") + (cfg.mode == CaptureMode::Game ? L"game detection" : L"desktop"));
        } else if (session_ && RequiresPipelineRestart(old, cfg)) {
            StopSession(L"settings changed");
        } else if (session_ && old.appVolumes != cfg.appVolumes) {
            session_->SetAppVolumes(cfg.appVolumes);  // the running recording's mix, from now on
        }
        // Remove leftovers of interrupted exports in the new folder, but never while an export is in
        // progress: its partial file may be in that folder.
        if (old.outputDirectory != cfg.outputDirectory && !exporter_.Busy()) CleanupPartialFiles(OutputDirectoryOf(cfg));
        failures_ = 0;
        retryPending_ = false;  // a settings change is a fresh start; a pending retry timer is harmless
        resourceNoticeShown_ = false;
        failedWindow_ = nullptr;
        Evaluate();
        PublishStatus();
    });
}

void Controller::OnForeground(const ForegroundInfo& fg) {
    Post([this, fg] {
        foreground_ = fg;
        if (fg.hwnd != failedWindow_) {
            failedWindow_ = nullptr;
            failures_ = 0;
        }
        Evaluate();
    });
}

void Controller::OnProcessExited(DWORD pid) {
    Post([this, pid] {
        if (session_ && config_.mode == CaptureMode::Game && target_.pid == pid) {
            log::Info(L"game process exited");
            StopSession(L"game exited");
            target_ = {};
        }
        if (foreground_.pid == pid) foreground_ = {};
        Evaluate();
    });
}

void Controller::OnWorkstationLocked(bool locked) {
    Post([this, locked] {
        if (locked_ == locked) return;
        locked_ = locked;
        log::Info(locked ? L"workstation locked: capture suspended" : L"workstation unlocked");
        Evaluate();
    });
}

void Controller::OnSecureDesktop(bool active) {
    Post([this, active] {
        if (secureDesktop_ == active) return;
        secureDesktop_ = active;
        log::Info(active ? L"secure desktop active: capture suspended" : L"secure desktop closed");
        Evaluate();
    });
}

void Controller::OnSystemSuspend(bool suspended) {
    Post([this, suspended] {
        if (suspended_ == suspended) return;
        suspended_ = suspended;
        log::Info(suspended ? L"system suspending: capture stopped" : L"system resumed");
        Evaluate();
    });
}

void Controller::OnDisplaysChanged() {
    Post([this] {
        if (config_.mode != CaptureMode::Desktop || !session_) return;
        DisplayInfo d;
        if (!FindDisplay(config_.displayDevice, config_.displayDevice.empty(), &d)) {
            StopSession(L"display disconnected");
            desktopEnabled_ = false;
            errorText_ = L"The selected display was disconnected. Choose a display and enable capture again.";
            Transition(CaptureState::Error, errorText_);
            PostNotice(Notice::Kind::Error, errorText_);
        }
    });
}

void Controller::SaveClip() {
    Post([this] {
        const int64_t now = QpcNow100ns();
        if (lastSaveRequest_ != 0 && now - lastSaveRequest_ < kSaveDebounce) {
            log::Info(L"save clip ignored (repeat within 1 s)");
            return;
        }
        lastSaveRequest_ = now;
        if (!session_ || (state_ != CaptureState::Buffering && state_ != CaptureState::Paused)) {
            PostNotice(Notice::Kind::Warning, L"Nothing to save: capture is not active.");
            return;
        }
        log::Info(L"save clip requested");
        // Snapshot shortly after the request so the audio pipeline (which runs ~100 ms behind
        // live) has delivered the moment the user reacted to.
        const uint64_t gen = generation_;
        PostDelayed(300, [this, gen] { TakeClip(gen); });
    });
}

void Controller::TakeClip(uint64_t gen) {
    {
        if (gen != generation_ || !session_) {
            PostNotice(Notice::Kind::Warning, L"Nothing to save: capture stopped before the clip was taken.");
            return;
        }
        auto buffer = session_->Buffer();
        ExportRequest req;
        req.buffer = buffer;
        if (!buffer->Snapshot(buffer->Retention(), &req.snapshot)) {
            PostNotice(Notice::Kind::Warning, L"Nothing to save yet: the replay buffer is still empty.");
            return;
        }
        req.directory = OutputDirectoryOf(config_);
        req.baseName = config_.mode == CaptureMode::Game ? (target_.gameName.empty() ? L"Game" : target_.gameName) : L"Desktop";
        GetLocalTime(&req.localTime);
        if (!exporter_.Enqueue(std::move(req))) {
            PostNotice(Notice::Kind::Warning, L"Two clips are already being saved; try again in a moment.");
            return;
        }
        PublishStatus();
    }
}

// ---------------------------------------------------------------------------------------------
// State machine (worker thread)

void Controller::Transition(CaptureState s, const std::wstring& detail) {
    if (s != state_) {
        if (!IsTransitionAllowed(state_, s)) {
            // Route through the nearest legal path rather than jumping illegally.
            if (StateHasSession(state_) && IsTransitionAllowed(state_, CaptureState::Stopping) &&
                IsTransitionAllowed(CaptureState::Stopping, s)) {
                log::Info(std::wstring(L"STATE ") + CaptureStateName(CaptureState::Stopping));
                state_ = CaptureState::Stopping;
            } else {
                log::Warn(std::wstring(L"unexpected transition ") + CaptureStateName(state_) + L" -> " + CaptureStateName(s));
            }
        }
        state_ = s;
        log::Info(std::wstring(L"STATE ") + CaptureStateName(s) + (detail.empty() ? L"" : L" (" + detail + L")"));
    }
    detail_ = detail;
    PublishStatus();
}

void Controller::PublishStatus() {
    AppStatus s;
    s.state = state_;
    s.mode = config_.mode;
    s.detail = detail_;
    s.exporting = exporter_.Busy();
    s.desktopEnabled = desktopEnabled_;
    s.userPaused = userPaused_;
    if (session_) {
        const SessionStats st = session_->Stats();
        s.available = st.buffer.availableDuration;
        s.retention = st.buffer.retention;
        s.encoder = st.encoderName;
        s.hardwareEncoder = st.hardwareEncoder;
        s.bufferUsed = st.buffer.usedBytes;
        s.bufferCapacity = st.buffer.capacityBytes;
        s.diskBacked = st.buffer.diskBacked;
        s.audioActive = st.audioEnabled;
    }
    {
        std::lock_guard lock(statusMutex_);
        status_ = s;
        configSnapshot_ = config_;
    }
    if (notify_) PostMessageW(notify_, WM_APP_STATUS, 0, 0);
}

AppStatus Controller::GetStatus() const {
    std::lock_guard lock(statusMutex_);
    return status_;
}

Config Controller::GetConfig() const {
    std::lock_guard lock(statusMutex_);
    return configSnapshot_;
}

void Controller::PostNotice(Notice::Kind kind, const std::wstring& text, const std::wstring& path, double seconds) {
    {
        std::lock_guard lock(statusMutex_);
        if (notices_.size() >= 32) notices_.erase(notices_.begin());
        notices_.push_back({kind, text, path, seconds});
    }
    if (notify_) PostMessageW(notify_, WM_APP_NOTICE, 0, 0);
}

std::vector<Notice> Controller::TakeNotices() {
    std::lock_guard lock(statusMutex_);
    std::vector<Notice> out;
    out.swap(notices_);
    return out;
}

uint64_t Controller::SessionsStarted() const {
    std::lock_guard lock(statusMutex_);
    return sessionsStarted_;
}

SessionConfig Controller::BaseSessionConfig() const {
    SessionConfig sc;
    const Size2 size = PresetSize(config_.resolution);
    sc.width = size.width;
    sc.height = size.height;
    sc.fps = config_.fps;
    sc.bitrateKbps = config_.EffectiveVideoBitrateKbps();
    sc.replaySeconds = config_.replaySeconds;
    sc.diskBacked = config_.diskBackedBuffer;
    sc.diskBufferDirectory = BufferDirectory();
    sc.allowSoftwareEncoder = config_.allowSoftwareEncoder;
    sc.audio.microphoneId = config_.microphoneDeviceId;
    sc.audio.appVolumes = config_.appVolumes;
    return sc;
}

bool Controller::StartSession(SessionConfig sc, const std::wstring& label) {
    // Budget check before allocating anything.
    BufferRequest req = config_.ToBufferRequest();
    SetAudioSources(req, sc.audioEnabled ? static_cast<uint32_t>(sc.audio.sources.size()) : 0,
                    sc.audioEnabled && sc.audio.recordApps ? kAppTrackSlots : 0);
    const BufferPlan plan = PlanBuffer(req);
    std::wstring reason;
    if (!ValidateBufferPlan(req, plan, 0, 0, &reason)) {
        // A configuration problem: no automatic retries until the settings change.
        configError_ = true;
        errorText_ = reason;
        Transition(CaptureState::Error, reason);
        PostNotice(Notice::Kind::Error, reason);
        return false;
    }
    // Free memory and disk space change on their own: keep checking instead of giving up.
    if (!ValidateBufferPlan(req, plan, ResourceMonitor::AvailablePhysicalMemory(),
                            req.diskBacked ? ResourceMonitor::AvailableDiskBytes(BufferDirectory()) : 0, &reason)) {
        WaitForResources(reason);
        return false;
    }

    Transition(CaptureState::Initializing, label);
    const uint64_t gen = ++generation_;
    std::unique_ptr<CaptureSession> s;
    const Status st = CaptureSession::Create(
        sc, [this, gen](HRESULT hr, const std::wstring& msg) { Post([this, gen, hr, msg] { OnSessionError(gen, hr, msg); }); },
        [this](const std::wstring& msg) { PostNotice(Notice::Kind::Warning, msg); },
        [this, gen] { Post([this, gen] { OnSessionClosed(gen); }); }, &s);
    if (!st) {
        log::Error(L"session start failed: " + st.message + L" " + HrToString(st.hr));
        errorText_ = st.message;
        ++failures_;
        Transition(CaptureState::Error, st.message);
        PostNotice(Notice::Kind::Error, st.message);
        // Protected content and missing encoders will not fix themselves; device errors may.
        if (st.hr == E_ACCESSDENIED || st.hr == MF_E_TOPO_CODEC_NOT_FOUND) failures_ = kMaxRetries + 1;
        ScheduleRetry();
        return false;
    }
    session_ = std::move(s);
    sessionLabel_ = label;
    resourceNoticeShown_ = false;
    {
        std::lock_guard lock(statusMutex_);
        ++sessionsStarted_;
    }
    const SessionStats stats = session_->Stats();
    log::Info(L"capture started: " + label + L" | " + std::to_wstring(sc.width) + L"x" + std::to_wstring(sc.height) + L"@" +
              std::to_wstring(sc.fps) + L" " + std::to_wstring(sc.bitrateKbps) + L" kbps, " +
              std::to_wstring(sc.replaySeconds) + L" s, buffer " + std::to_wstring(plan.ringBytes / (1024 * 1024)) +
              (sc.diskBacked ? L" MB on disk" : L" MB RAM") + L", encoder " + stats.encoderName +
              L", audio " + (sc.audioEnabled ? L"on" : L"off"));
    Transition(CaptureState::Buffering, label);
    return true;
}

bool Controller::StartGameSession(const ForegroundInfo& fg) {
    SessionConfig sc = BaseSessionConfig();
    sc.target = SessionConfig::Target::Window;
    sc.window = fg.hwnd;
    // Each source is its own clip track (the editor can mute any of them); the mix of all of them
    // is the track players use. Every other app that plays sound gets its own track too.
    sc.audio.processId = fg.pid;
    const bool processLoopback = IsProcessLoopbackSupported();
    if (config_.captureAudio && processLoopback) sc.audio.sources.push_back({AudioSourceKind::Game, L"Game"});
    if (config_.captureOtherAudio && processLoopback) {
        sc.audio.recordApps = true;
    } else if (config_.captureOtherAudio || (config_.captureAudio && !processLoopback)) {
        // Without per-process loopback (before Windows build 20348) the game cannot be separated:
        // one track holds everything that plays.
        sc.audio.sources.push_back({AudioSourceKind::OtherApps, L"All audio"});
        if (config_.captureAudio && !processLoopback && !audioFallbackWarned_) {
            audioFallbackWarned_ = true;
            PostNotice(Notice::Kind::Info, L"Separate game audio needs Windows 11; game and other apps share one track.");
        }
    }
    if (config_.microphoneEnabled) sc.audio.sources.push_back({AudioSourceKind::Microphone, L"Microphone"});
    sc.audioEnabled = !sc.audio.sources.empty() || sc.audio.recordApps;
    target_ = fg;
    return StartSession(std::move(sc), fg.gameName);
}

bool Controller::StartDesktopSession() {
    DisplayInfo d;
    if (!FindDisplay(config_.displayDevice, config_.displayDevice.empty(), &d)) {
        errorText_ = L"The selected display is not connected.";
        configError_ = true;
        Transition(CaptureState::Error, errorText_);
        PostNotice(Notice::Kind::Error, errorText_);
        return false;
    }
    SessionConfig sc = BaseSessionConfig();
    sc.target = SessionConfig::Target::Monitor;
    sc.monitor = d.monitor;
    // Each app that plays sound on its own track; without per-process loopback, one track for all.
    if (config_.captureAudio && IsProcessLoopbackSupported()) sc.audio.recordApps = true;
    else if (config_.captureAudio) sc.audio.sources.push_back({AudioSourceKind::System, L"System audio"});
    if (config_.microphoneEnabled) sc.audio.sources.push_back({AudioSourceKind::Microphone, L"Microphone"});
    sc.audioEnabled = !sc.audio.sources.empty() || sc.audio.recordApps;
    const auto displays = EnumerateDisplays();
    size_t index = 0;
    for (size_t i = 0; i < displays.size(); ++i)
        if (displays[i].device == d.device) index = i;
    return StartSession(std::move(sc), d.Label(index));
}

void Controller::StopSession(const wchar_t* why) {
    if (!session_) return;
    if (StateHasSession(state_) && state_ != CaptureState::Stopping) Transition(CaptureState::Stopping, why);
    ++generation_;  // ignore late callbacks from the old session
    auto buffer = session_->Buffer();
    session_->Stop();
    // Privacy: footage does not outlive its session. An export already running keeps its own
    // reference to the payload store until it finishes, then the memory is released.
    buffer->Clear();
    session_.reset();
    log::Info(std::wstring(L"capture stopped (") + why + L"); replay buffer cleared");
}

void Controller::OnSessionError(uint64_t gen, HRESULT hr, const std::wstring& msg) {
    if (gen != generation_ || !session_) return;
    StopSession(L"error");
    ++failures_;
    errorText_ = msg;
    Transition(CaptureState::Error, msg);
    PostNotice(Notice::Kind::Error, msg + L" (" + HrToString(hr) + L")");
    ScheduleRetry();
}

void Controller::OnSessionClosed(uint64_t gen) {
    if (gen != generation_ || !session_) return;
    if (config_.mode == CaptureMode::Game) {
        log::Info(L"game window closed");
        StopSession(L"game window closed");
        target_ = {};
        if (foreground_.hwnd && !IsWindow(foreground_.hwnd)) foreground_ = {};
    } else {
        StopSession(L"display removed");
        desktopEnabled_ = false;
        errorText_ = L"The captured display was disconnected.";
        Transition(CaptureState::Error, errorText_);
        PostNotice(Notice::Kind::Error, errorText_);
        return;
    }
    Evaluate();
}

void Controller::ScheduleRetry() {
    if (failures_ == 0 || failures_ > kMaxRetries || retryPending_) {
        if (failures_ > kMaxRetries) failedWindow_ = foreground_.hwnd;
        return;
    }
    retryPending_ = true;
    const DWORD delay = kRetryDelaysMs[std::min<uint32_t>(failures_ - 1, kMaxRetries - 1)];
    log::Info(L"retrying capture in " + std::to_wstring(delay) + L" ms");
    PostDelayed(delay, [this] {
        retryPending_ = false;
        Evaluate();
    });
}

// Too little free memory or disk space right now. Not a capture failure (it does not use up the
// retries): check again until there is room, the settings change or capture is turned off.
void Controller::WaitForResources(const std::wstring& reason) {
    errorText_ = reason + L" LiteClip will start capturing by itself when there is enough.";
    Transition(CaptureState::Error, errorText_);
    if (!resourceNoticeShown_) {
        resourceNoticeShown_ = true;
        PostNotice(Notice::Kind::Error, errorText_);
    }
    retryPending_ = true;
    const uint64_t check = ++resourceCheck_;
    PostDelayed(kResourceCheckMs, [this, check] {
        if (check != resourceCheck_) return;
        retryPending_ = false;
        Evaluate();
    });
}

void Controller::Evaluate() {
    const bool gameMode = config_.mode == CaptureMode::Game;
    const bool enabled = gameMode ? config_.gameCaptureEnabled : desktopEnabled_;

    if (!enabled) {
        StopSession(L"capture disabled");
        target_ = {};
        Transition(CaptureState::Disabled);
        return;
    }
    if (locked_ || suspended_) {
        StopSession(locked_ ? L"workstation locked" : L"system suspend");
        target_ = {};
        Transition(CaptureState::Idle, locked_ ? L"workstation locked" : L"system sleeping");
        return;
    }
    if (secureDesktop_) {
        StopSession(L"secure desktop");
        target_ = {};
        Transition(CaptureState::Idle, L"secure desktop active");
        return;
    }
    if (configError_) {
        StopSession(L"configuration error");
        if (state_ != CaptureState::Error) Transition(CaptureState::Error, errorText_);
        return;
    }
    const bool gaveUp = failures_ > kMaxRetries;

    if (!gameMode) {
        if (!session_) {
            if (gaveUp || retryPending_) {
                if (state_ != CaptureState::Error) Transition(CaptureState::Error, errorText_);
                return;
            }
            if (!StartDesktopSession()) return;
        }
        if (userPaused_ && state_ != CaptureState::Paused) {
            session_->Pause();
            Transition(CaptureState::Paused, sessionLabel_);
        } else if (!userPaused_ && state_ == CaptureState::Paused) {
            session_->Resume();
            Transition(CaptureState::Buffering, sessionLabel_);
        }
        return;
    }

    // Game detection mode.
    const ForegroundInfo& fg = foreground_;
    // Keep capturing the current game while its window exists and is not minimized, and either it
    // (or another window of the same game process, such as an in-game dialog) is focused, or
    // background capture is allowed and the focused window is not a different capturable game.
    // Background capture records only the game window's own content (window capture), never what
    // covers it, so another app in front is not recorded.
    bool keepCapturing = false;
    if (session_ && IsWindow(target_.hwnd) && !IsIconic(target_.hwnd)) {
        if (fg.pid != 0 && fg.pid == target_.pid) keepCapturing = fg.hwnd == target_.hwnd ? fg.capturable : fg.isGame;
        else keepCapturing = !config_.pauseWhenUnfocused && !(fg.isGame && fg.capturable);
    }
    if (keepCapturing) {
        if (state_ == CaptureState::Paused) {
            session_->Resume();
            log::Info(L"game visible again: capture resumed");
            Transition(CaptureState::Buffering, target_.gameName);
        }
        return;
    }
    if (fg.isGame && fg.capturable) {
        if (session_) StopSession(L"capture target changed");  // a different game: new session, new buffer
        if ((gaveUp && fg.hwnd == failedWindow_) || retryPending_) {
            if (state_ != CaptureState::Error) Transition(CaptureState::Error, errorText_);
            return;
        }
        log::Info(L"game detected: " + fg.gameName);
        StartGameSession(fg);
        return;
    }

    // The foreground window is not a capturable game.
    if (session_) {
        const bool targetAlive = IsWindow(target_.hwnd) != FALSE;
        if (targetAlive) {
            if (state_ != CaptureState::Paused) {
                session_->Pause();  // stop acquiring immediately; keep what is buffered
                log::Info(IsIconic(target_.hwnd) ? L"game minimized: capture paused" : L"game lost focus: capture paused");
                Transition(CaptureState::Paused, target_.gameName);
            }
            return;
        }
        StopSession(L"game window gone");
        target_ = {};
    }
    if (state_ == CaptureState::Error && (gaveUp || retryPending_) && fg.hwnd == failedWindow_) return;
    Transition(CaptureState::WaitingForGame);
}

}  // namespace lc
