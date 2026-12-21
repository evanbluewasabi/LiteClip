#include "ui/MainWindow.h"

#include "core/Budget.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "resource/ResourceMonitor.h"
#include "res/resource.h"
#include "edit/ClipLibrary.h"
#include "ui/Dialogs.h"

#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cmath>

namespace lc::ui {
namespace {

// "Clip saved · Minecraft" (the game comes from the clip's file name).
std::wstring ClipToastTitle(const std::wstring& path) {
    const std::wstring game = edit::GameFromFileName(FileNameOf(path));
    return game.empty() ? L"Clip saved" : L"Clip saved  \u00B7  " + game;
}

constexpr int kClientW = 780;
constexpr int kClientH = 644;
constexpr int kCol0 = 24, kCol1 = 402, kColW = 354;
constexpr int kLabelW = 110;
constexpr int kRowH = 28;
const uint32_t kBitrateTable[] = {4000, 8000, 15000, 25000, 50000};
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"LiteClip";
constexpr DWORD kWindowStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
constexpr DWORD kWindowExStyle = WS_EX_CONTROLPARENT | WS_EX_APPWINDOW;

std::wstring FormatDuration(int64_t ticks) {
    const int64_t s = std::max<int64_t>(0, ticks / kTicksPerSecond);
    wchar_t buf[48];
    if (s >= 3600) swprintf_s(buf, L"%lld:%02lld:%02lld", s / 3600, s / 60 % 60, s % 60);
    else swprintf_s(buf, L"%lld:%02lld", s / 60, s % 60);
    return buf;
}

std::wstring DurationLabel(uint32_t s) {
    if (s % 60 == 0 && s >= 60) return std::to_wstring(s / 60) + (s == 60 ? L" minute" : L" minutes");
    return std::to_wstring(s) + L" seconds";
}

std::wstring FormatMb(uint64_t bytes) {
    wchar_t buf[32];
    if (bytes >= 1024ull * 1024 * 1024) swprintf_s(buf, L"%.1f GB", bytes / (1024.0 * 1024 * 1024));
    else swprintf_s(buf, L"%llu MB", (bytes + 512 * 1024) / (1024 * 1024));
    return buf;
}

StatusColor ColorFor(CaptureState s) {
    switch (s) {
        case CaptureState::Buffering: return StatusColor::Green;
        case CaptureState::WaitingForGame:
        case CaptureState::Initializing:
        case CaptureState::Paused:
        case CaptureState::Stopping: return StatusColor::Yellow;
        case CaptureState::Error: return StatusColor::Red;
        default: return StatusColor::Gray;
    }
}

std::wstring OutputDirectoryOf(const Config& c) {
    return c.outputDirectory.empty() ? DefaultClipsDirectory() : c.outputDirectory;
}

}  // namespace

MainWindow::MainWindow(Config config, std::wstring configPath, std::vector<std::wstring> startupNotes, uintptr_t tag)
    : cfg_(std::move(config)), configPath_(std::move(configPath)), startupNotes_(std::move(startupNotes)),
      instanceTag_(tag) {}

MainWindow::~MainWindow() {
    if (hwnd_) DestroyWindow(hwnd_);
}

// ---------------------------------------------------------------------------------------------
// Creation

bool MainWindow::Create(bool startHidden, int showCommand) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kMainWindowClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;  // painted in WM_ERASEBKGND
    LoadIconMetric(inst, MAKEINTRESOURCEW(IDI_APP), LIM_LARGE, &wc.hIcon);
    LoadIconMetric(inst, MAKEINTRESOURCEW(IDI_APP), LIM_SMALL, &wc.hIconSm);
    if (!RegisterClassExW(&wc)) return false;

    hwnd_ = CreateWindowExW(kWindowExStyle, kMainWindowClass, L"LiteClip", kWindowStyle, CW_USEDEFAULT, CW_USEDEFAULT,
                            kClientW, kClientH, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    SetPropW(hwnd_, kInstanceProp, reinterpret_cast<HANDLE>(instanceTag_));
    EnableDarkTitleBar(hwnd_);
    theme_.SetDpi(GetDpiForWindow(hwnd_));
    processLoopback_ = IsProcessLoopbackSupported();

    CreateControls();
    PopulateStaticLists();
    RefreshDisplays();
    RefreshMicrophones();
    LoadControlsFromConfig();
    LoadSaveSound();
    ResizeForDpi(nullptr);

    // Center on the work area of the monitor the window landed on.
    RECT wr;
    GetWindowRect(hwnd_, &wr);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi);
    const int w = wr.right - wr.left, h = wr.bottom - wr.top;
    SetWindowPos(hwnd_, nullptr, mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - w) / 2,
                 mi.rcWork.top + std::max(0L, (mi.rcWork.bottom - mi.rcWork.top - h) / 2), 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    tray_.Create(hwnd_, WM_APP_TRAY);
    WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION);
    RegisterPowerSettingNotification(hwnd_, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);

    hotkeys_ = std::make_unique<HotkeyManager>(hwnd_);
    controller_ = std::make_unique<Controller>(hwnd_, cfg_, configPath_);
    for (const auto& n : startupNotes_) controller_->PostNotice(Notice::Kind::Warning, n);
    std::wstring hkError;
    if (!hotkeys_->Register(cfg_.hotkey, &hkError)) controller_->PostNotice(Notice::Kind::Error, hkError);
    controller_->Start();
    monitor_ = std::make_unique<GameMonitor>(hwnd_, controller_.get());
    monitor_->SetRules({cfg_.userGames, cfg_.ignoredApps});
    monitor_->Start();

    if (cfg_.launchAtStartup) SetLaunchAtStartup(true, nullptr);  // keep the path current (portable)

    if (!startHidden) {
        ShowWindow(hwnd_, showCommand == SW_SHOWMINNOACTIVE || showCommand == SW_SHOWMINIMIZED ? showCommand : SW_SHOW);
        UpdateWindow(hwnd_);
    }
    RefreshStatus();
    log::Info(L"window created (dpi " + std::to_wstring(theme_.Dpi()) + L")");
    return true;
}

HWND MainWindow::Add(const wchar_t* cls, const wchar_t* text, DWORD style, int id, DipRect r, FontKind font) {
    HWND h = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, hwnd_,
                             reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    const bool combo = _wcsicmp(cls, WC_COMBOBOXW) == 0;
    placed_.push_back({h, r, font, combo});
    return h;
}

HWND MainWindow::AddLabel(const wchar_t* text, DipRect r, FontKind font, int id) {
    return Add(WC_STATICW, text, SS_LEFT | SS_CENTERIMAGE | SS_ENDELLIPSIS, id, r, font);
}

HWND MainWindow::AddHeading(const wchar_t* text, int x, int y, int w) {
    HWND h = Add(WC_STATICW, text, SS_LEFT | SS_NOPREFIX, -1, {x, y, w, 22}, FontKind::Strong);
    textColors_[h] = Colors().textDim;
    return h;
}

HWND MainWindow::AddCombo(int id, DipRect r) {
    HWND h = Add(WC_COMBOBOXW, L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, id, r);
    ApplyDarkControl(h);
    return h;
}

HWND MainWindow::AddButton(const wchar_t* text, int id, DipRect r, bool ownerDraw) {
    HWND h = Add(WC_BUTTONW, text, (ownerDraw ? BS_OWNERDRAW : BS_PUSHBUTTON) | WS_TABSTOP, id, r);
    if (ownerDraw) TrackButtonHover(h);
    else ApplyDarkControl(h);
    return h;
}

HWND MainWindow::AddCheck(const wchar_t* text, int id, DipRect r) {
    HWND h = Add(WC_BUTTONW, text, BS_AUTOCHECKBOX | WS_TABSTOP, id, r);
    MakeDarkCheckbox(h, &theme_);
    return h;
}

void MainWindow::CreateControls() {
    // Header: status and primary actions.
    AddLabel(L"", {44, 14, 460, 36}, FontKind::Title, IDC_STATUS);
    AddLabel(L"", {44, 50, 460, 20}, FontKind::Body, IDC_STATUS_DETAIL);
    AddLabel(L"", {44, 70, 460, 20}, FontKind::Body, IDC_REPLAY);
    HWND enc = AddLabel(L"", {44, 92, 460, 18}, FontKind::Small, IDC_ENCODER);
    textColors_[enc] = Colors().textDim;
    AddButton(L"Turn off game capture", IDC_TOGGLE, {520, 20, 236, 34}, true);
    AddButton(L"Save clip", IDC_SAVE, {520, 62, 236, 34}, true);
    dividers_.push_back(124);

    // Left column: capture and video.
    int y = 138;
    AddHeading(L"Capture", kCol0, y, kColW);
    y += 26;
    AddLabel(L"&Mode", {kCol0, y, kLabelW, kRowH});
    AddCombo(IDC_MODE, {kCol0 + 114, y, kColW - 114, kRowH});
    y += 34;
    AddLabel(L"&Display", {kCol0, y, kLabelW, kRowH});
    AddCombo(IDC_DISPLAY, {kCol0 + 114, y, kColW - 114, kRowH});
    y += 34;
    AddButton(L"Manage &games...", IDC_GAMES, {kCol0 + 114, y, 116, kRowH}, false);
    AddButton(L"&Pause", IDC_PAUSE, {kCol0 + 238, y, 116, kRowH}, false);
    y += 34;
    AddCheck(L"Pause when the game is in the bac&kground", IDC_PAUSE_UNFOCUSED, {kCol0, y, kColW, 24});
    y += 36;
    AddHeading(L"Video", kCol0, y, kColW);
    y += 26;
    AddLabel(L"&Resolution", {kCol0, y, kLabelW, kRowH});
    AddCombo(IDC_RESOLUTION, {kCol0 + 114, y, kColW - 114, kRowH});
    y += 34;
    AddLabel(L"&Frame rate", {kCol0, y, kLabelW, kRowH});
    AddCombo(IDC_FPS, {kCol0 + 114, y, kColW - 114, kRowH});
    y += 34;
    AddLabel(L"&Bitrate", {kCol0, y, kLabelW, kRowH});
    AddCombo(IDC_BITRATE, {kCol0 + 114, y, kColW - 114, kRowH});
    y += 34;
    AddLabel(L"Replay &length", {kCol0, y, kLabelW, kRowH});
    AddCombo(IDC_DURATION, {kCol0 + 114, y, 108, kRowH});
    // Custom length: minutes and seconds, shown when "Custom" is selected. No maximum.
    HWND minutes = Add(WC_EDITW, L"", ES_NUMBER | ES_AUTOHSCROLL | ES_RIGHT | WS_TABSTOP | WS_BORDER,
                       IDC_DURATION_MIN, {kCol0 + 228, y + 1, 50, kRowH - 2});
    ApplyDarkControl(minutes);
    SendMessageW(minutes, EM_SETLIMITTEXT, 8, 0);
    AddLabel(L"min", {kCol0 + 281, y, 26, kRowH}, FontKind::Body, IDC_DURATION_MIN_LABEL);
    HWND seconds = Add(WC_EDITW, L"", ES_NUMBER | ES_AUTOHSCROLL | ES_RIGHT | WS_TABSTOP | WS_BORDER,
                       IDC_DURATION_SEC, {kCol0 + 309, y + 1, 32, kRowH - 2});
    ApplyDarkControl(seconds);
    SendMessageW(seconds, EM_SETLIMITTEXT, 4, 0);
    AddLabel(L"s", {kCol0 + 344, y, 10, kRowH}, FontKind::Body, IDC_DURATION_SEC_LABEL);
    y += 34;
    HWND budget = Add(WC_STATICW, L"", SS_LEFT | SS_NOPREFIX, IDC_BUDGET, {kCol0, y, kColW, 36}, FontKind::Small);
    textColors_[budget] = Colors().textDim;
    y += 40;
    AddCheck(L"Keep the replay buffer on &disk (long replays)", IDC_DISK_BUFFER, {kCol0, y, kColW, 24});
    y += 26;
    AddCheck(L"Allow the &software encoder (high CPU use)", IDC_SOFTWARE, {kCol0, y, kColW, 24});

    // Right column: audio, clips, startup.
    y = 138;
    AddHeading(L"Audio", kCol1, y, kColW);
    y += 26;
    AddCheck(L"Record game &audio", IDC_AUDIO, {kCol1, y, kColW, 24});
    y += 26;
    AddCheck(L"Record audio from &other apps (voice chat, music)", IDC_OTHER_AUDIO, {kCol1, y, kColW, 24});
    y += 26;
    AddCheck(L"Record &microphone", IDC_MIC, {kCol1, y, kColW, 24});
    y += 28;
    AddLabel(L"Mi&crophone", {kCol1, y, kLabelW, kRowH});
    AddCombo(IDC_MIC_DEVICE, {kCol1 + 114, y, kColW - 114, kRowH});
    y += 34;
    AddLabel(L"Apps", {kCol1, y, kLabelW, kRowH});
    AddButton(L"App &volumes...", IDC_APP_VOLUMES, {kCol1 + 114, y, 130, kRowH}, false);
    y += 42;
    AddHeading(L"Clips", kCol1, y, kColW);
    y += 26;
    AddLabel(L"Save &to", {kCol1, y, kLabelW, kRowH});
    HWND folder = Add(WC_EDITW, L"", ES_READONLY | ES_AUTOHSCROLL | WS_TABSTOP | WS_BORDER, IDC_FOLDER,
                      {kCol1 + 114, y + 1, kColW - 114 - 78, kRowH - 2});
    ApplyDarkControl(folder);
    AddButton(L"Br&owse...", IDC_BROWSE, {kCol1 + kColW - 72, y, 72, kRowH}, false);
    y += 34;
    AddLabel(L"&Hotkey", {kCol1, y, kLabelW, kRowH});
    AddLabel(L"", {kCol1 + 114, y, kColW - 114 - 86, kRowH}, FontKind::Strong, IDC_HOTKEY_LABEL);
    AddButton(L"Cha&nge...", IDC_HOTKEY_CHANGE, {kCol1 + kColW - 80, y, 80, kRowH}, false);
    y += 34;
    // Clip-saved sound: on/off, the file's name, choose a file, preview.
    AddCheck(L"Save so&und", IDC_SAVE_SOUND, {kCol1, y + 2, kLabelW, 24});
    HWND soundFile = AddLabel(L"", {kCol1 + 114, y, kColW - 114 - 128, kRowH}, FontKind::Body, IDC_SAVE_SOUND_FILE);
    textColors_[soundFile] = Colors().textDim;
    AddButton(L"Choose...", IDC_SAVE_SOUND_CHOOSE, {kCol1 + kColW - 122, y, 76, kRowH}, false);
    AddButton(L"Play", IDC_SAVE_SOUND_TEST, {kCol1 + kColW - 42, y, 42, kRowH}, false);
    y += 34;
    AddButton(L"Clip &gallery && editor", IDC_GALLERY, {kCol1, y, 170, kRowH}, false);
    AddButton(L"Open clips &folder", IDC_OPEN_FOLDER, {kCol1 + 178, y, kColW - 178, kRowH}, false);
    y += 44;
    AddHeading(L"Startup", kCol1, y, kColW);
    y += 26;
    AddCheck(L"Start LiteClip when I sign &in", IDC_STARTUP, {kCol1, y, kColW, 24});
    y += 26;
    // The window's X (and Alt+F4) never quits: LiteClip keeps running in the notification area.
    HWND closeHint = Add(WC_STATICW, L"Closing this window keeps LiteClip running in the notification area. "
        L"To quit, right-click its icon and choose Exit.", SS_LEFT | SS_NOPREFIX, IDC_CLOSE_TRAY, {kCol1, y + 2, kColW, 36}, FontKind::Small);
    textColors_[closeHint] = Colors().textDim;

    dividers_.push_back(600);
    AddLabel(L"", {kCol0, 610, kClientW - 2 * kCol0, 24}, FontKind::Body, IDC_NOTICE);
}

HWND MainWindow::Ctl(int id) const { return GetDlgItem(hwnd_, id); }

void MainWindow::Layout() {
    HDWP dwp = BeginDeferWindowPos(static_cast<int>(placed_.size()));
    for (const auto& p : placed_) {
        HFONT f = p.font == FontKind::Title ? theme_.Title() : p.font == FontKind::Strong ? theme_.Strong()
                : p.font == FontKind::Small ? theme_.Small() : theme_.Body();
        SendMessageW(p.hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(f), FALSE);
        int h = theme_.Scale(p.r.h);
        int y = theme_.Scale(p.r.y);
        if (p.combo) {
            // Field height follows the item height; the window height includes the drop-down list.
            SendMessageW(p.hwnd, CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), theme_.Scale(p.r.h - 8));
            h = theme_.Scale(260);
        }
        if (dwp) dwp = DeferWindowPos(dwp, p.hwnd, nullptr, theme_.Scale(p.r.x), y, theme_.Scale(p.r.w), h,
                                      SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (dwp) EndDeferWindowPos(dwp);
    InvalidateRect(hwnd_, nullptr, TRUE);
}

void MainWindow::ResizeForDpi(const RECT* suggested) {
    const UINT dpi = GetDpiForWindow(hwnd_);
    theme_.SetDpi(dpi);
    RECT rc{0, 0, theme_.Scale(kClientW), theme_.Scale(kClientH)};
    AdjustWindowRectExForDpi(&rc, kWindowStyle, FALSE, kWindowExStyle, dpi);
    if (suggested) {
        SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, rc.right - rc.left, rc.bottom - rc.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        SetWindowPos(hwnd_, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    Layout();
}

// ---------------------------------------------------------------------------------------------
// Settings

void MainWindow::PopulateStaticLists() {
    HWND mode = Ctl(IDC_MODE);
    SendMessageW(mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Automatic game detection"));
    SendMessageW(mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Desktop (one display)"));
    HWND res = Ctl(IDC_RESOLUTION);
    for (int p = 0; p <= static_cast<int>(ResolutionPreset::P2160); ++p)
        SendMessageW(res, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(PresetLabel(static_cast<ResolutionPreset>(p))));
    HWND fps = Ctl(IDC_FPS);
    SendMessageW(fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"30 FPS"));
    SendMessageW(fps, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"60 FPS"));
    HWND dur = Ctl(IDC_DURATION);
    for (uint32_t s : kReplayPresets) SendMessageW(dur, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(DurationLabel(s).c_str()));
    SendMessageW(dur, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Custom"));
}

void MainWindow::RefreshDisplays() {
    displays_ = EnumerateDisplays();
    HWND c = Ctl(IDC_DISPLAY);
    const bool wasLoading = loading_;
    loading_ = true;
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    int sel = -1;
    for (size_t i = 0; i < displays_.size(); ++i) {
        SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(displays_[i].Label(i).c_str()));
        if (IEquals(displays_[i].device, cfg_.displayDevice) || (cfg_.displayDevice.empty() && displays_[i].primary))
            sel = static_cast<int>(i);
    }
    if (sel < 0 && !cfg_.displayDevice.empty()) {
        // The configured display is not connected; show it rather than silently switching.
        SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>((cfg_.displayDevice + L" (not connected)").c_str()));
        sel = static_cast<int>(displays_.size());
    }
    SendMessageW(c, CB_SETCURSEL, sel, 0);
    loading_ = wasLoading;
}

void MainWindow::RefreshMicrophones() {
    mics_ = EnumerateMicrophones();
    HWND c = Ctl(IDC_MIC_DEVICE);
    const bool wasLoading = loading_;
    loading_ = true;
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Default microphone"));
    int sel = 0;
    for (size_t i = 0; i < mics_.size(); ++i) {
        SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(mics_[i].name.c_str()));
        if (!cfg_.microphoneDeviceId.empty() && mics_[i].id == cfg_.microphoneDeviceId) sel = static_cast<int>(i + 1);
    }
    if (sel == 0 && !cfg_.microphoneDeviceId.empty()) {
        SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"Selected microphone (not connected)"));
        sel = static_cast<int>(mics_.size() + 1);
    }
    SendMessageW(c, CB_SETCURSEL, sel, 0);
    loading_ = wasLoading;
}

void MainWindow::LoadControlsFromConfig() {
    loading_ = true;
    SendMessageW(Ctl(IDC_MODE), CB_SETCURSEL, cfg_.mode == CaptureMode::Game ? 0 : 1, 0);
    SendMessageW(Ctl(IDC_RESOLUTION), CB_SETCURSEL, static_cast<int>(cfg_.resolution), 0);
    SendMessageW(Ctl(IDC_FPS), CB_SETCURSEL, cfg_.fps == 30 ? 0 : 1, 0);

    HWND br = Ctl(IDC_BITRATE);
    SendMessageW(br, CB_RESETCONTENT, 0, 0);
    const std::wstring autoLabel =
        L"Automatic (" + std::to_wstring(DefaultVideoBitrateKbps(cfg_.resolution, cfg_.fps) / 1000) + L" Mbps)";
    SendMessageW(br, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(autoLabel.c_str()));
    int brSel = 0;
    for (size_t i = 0; i < std::size(kBitrateTable); ++i) {
        SendMessageW(br, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>((std::to_wstring(kBitrateTable[i] / 1000) + L" Mbps").c_str()));
        if (!cfg_.autoBitrate && cfg_.manualBitrateKbps == kBitrateTable[i]) brSel = static_cast<int>(i + 1);
    }
    if (!cfg_.autoBitrate && brSel == 0) {
        wchar_t buf[64];
        swprintf_s(buf, L"Custom (%.1f Mbps)", cfg_.manualBitrateKbps / 1000.0);
        SendMessageW(br, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(buf));
        brSel = static_cast<int>(std::size(kBitrateTable) + 1);
    }
    SendMessageW(br, CB_SETCURSEL, brSel, 0);

    int durSel = static_cast<int>(std::size(kReplayPresets));  // Custom
    for (size_t i = 0; i < std::size(kReplayPresets); ++i)
        if (kReplayPresets[i] == cfg_.replaySeconds) durSel = static_cast<int>(i);
    SendMessageW(Ctl(IDC_DURATION), CB_SETCURSEL, durSel, 0);
    const bool custom = durSel == static_cast<int>(std::size(kReplayPresets));
    ShowCustomDuration(custom);

    Button_SetCheck(Ctl(IDC_PAUSE_UNFOCUSED), cfg_.pauseWhenUnfocused ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(Ctl(IDC_DISK_BUFFER), cfg_.diskBackedBuffer ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(Ctl(IDC_SOFTWARE), cfg_.allowSoftwareEncoder ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(Ctl(IDC_AUDIO), cfg_.captureAudio ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(Ctl(IDC_OTHER_AUDIO), cfg_.captureOtherAudio ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(Ctl(IDC_MIC), cfg_.microphoneEnabled ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(Ctl(IDC_STARTUP), cfg_.launchAtStartup ? BST_CHECKED : BST_UNCHECKED);
    SetWindowTextW(Ctl(IDC_FOLDER), OutputDirectoryOf(cfg_).c_str());
    SetWindowTextW(Ctl(IDC_HOTKEY_LABEL), FormatHotkey(cfg_.hotkey).c_str());
    Button_SetCheck(Ctl(IDC_SAVE_SOUND), cfg_.saveSoundEnabled ? BST_CHECKED : BST_UNCHECKED);
    SetWindowTextW(Ctl(IDC_SAVE_SOUND_FILE), cfg_.saveSoundFile.empty() ? L"No sound chosen" : FileNameOf(cfg_.saveSoundFile).c_str());
    EnableWindow(Ctl(IDC_SAVE_SOUND_TEST), !cfg_.saveSoundFile.empty());
    loading_ = false;
    UpdateBudgetText(cfg_);
    UpdateModeDependentControls();
}

void MainWindow::UpdateBudgetText(const Config& c, const std::wstring& error) {
    HWND h = Ctl(IDC_BUDGET);
    if (!error.empty()) {
        textColors_[h] = Colors().danger;
        SetWindowTextW(h, error.c_str());
        InvalidateRect(h, nullptr, TRUE);
        return;
    }
    const BufferRequest req = c.ToBufferRequest();
    const BufferPlan plan = PlanBuffer(req);
    std::wstring text = L"Replay buffer: " + FormatMb(plan.ringBytes) +
                        (c.diskBackedBuffer ? L" in a temporary file on disk" : L" of memory") +
                        L". Estimated LiteClip memory while capturing: " + FormatMb(plan.estimatedRamBytes) + L".";
    textColors_[h] = plan.estimatedRamBytes > 1024ull * 1024 * 1024 ? Colors().warning : Colors().textDim;
    SetWindowTextW(h, text.c_str());
    InvalidateRect(h, nullptr, TRUE);
}

void MainWindow::UpdateModeDependentControls() {
    const bool game = cfg_.mode == CaptureMode::Game;
    EnableWindow(Ctl(IDC_DISPLAY), !game);
    EnableWindow(Ctl(IDC_GAMES), game);
    EnableWindow(Ctl(IDC_PAUSE_UNFOCUSED), game);
    ShowWindow(Ctl(IDC_PAUSE), game ? SW_HIDE : SW_SHOWNA);
    // Each app that plays sound gets its own clip track (Spotify, Discord, a browser...); that
    // needs per-process loopback (Windows 11). Desktop mode records the apps only.
    SetWindowTextW(Ctl(IDC_AUDIO), game ? L"Record game &audio"
                                        : processLoopback_ ? L"Record app &audio (each app on its own track)" : L"Record system &audio");
    EnableWindow(Ctl(IDC_OTHER_AUDIO), game);
    SetWindowTextW(Ctl(IDC_OTHER_AUDIO), !game ? L"Record &other apps (part of app audio)"
                                         : processLoopback_ ? L"Record &other apps, each on its own track"
                                                            : L"Record all &other audio (game audio is not separable here)");
    EnableWindow(Ctl(IDC_APP_VOLUMES), processLoopback_);
    EnableWindow(Ctl(IDC_MIC_DEVICE), cfg_.microphoneEnabled);
}

void MainWindow::ApplyChange(Config next) {
    // Never accept a configuration that cannot fit the memory budget: explain and revert.
    const BufferRequest req = next.ToBufferRequest();
    const BufferPlan plan = PlanBuffer(req);
    std::wstring reason;
    if (!ValidateBufferPlan(req, plan, ResourceMonitor::AvailablePhysicalMemory(),
                            req.diskBacked ? ResourceMonitor::AvailableDiskBytes(BufferDirectory()) : 0, &reason)) {
        LoadControlsFromConfig();  // revert the control that changed
        UpdateBudgetText(cfg_, reason);
        SetNotice(L"Setting not applied: " + reason, Colors().danger, false);
        log::Info(L"setting rejected: " + reason);
        return;
    }
    cfg_ = std::move(next);
    LoadSaveSound();
    controller_->ApplyConfig(cfg_);
    monitor_->SetRules({cfg_.userGames, cfg_.ignoredApps});
    LoadControlsFromConfig();
    RefreshStatus();
}

void MainWindow::LoadSaveSound(bool force) {
    if (cfg_.saveSoundFile.empty() || (!cfg_.saveSoundEnabled && !force)) {
        saveSound_.Unload();
        return;
    }
    if (saveSound_.Loaded() && IEquals(saveSound_.Path(), cfg_.saveSoundFile)) return;
    const Status st = saveSound_.Load(cfg_.saveSoundFile);
    if (!st) {
        saveSound_.Unload();
        SetNotice(L"Clip-saved sound: " + st.message, Colors().warning, false);
        log::Info(L"save sound not loaded: " + st.message);
    } else {
        log::Info(L"save sound loaded: " + cfg_.saveSoundFile + L" (" + std::to_wstring(saveSound_.Seconds()) + L" s)");
    }
}

bool MainWindow::ChooseSaveSound(std::wstring* storedPath) {
    std::wstring picked;
    if (!PickSoundFile(hwnd_, &picked)) return false;
    // Decode first: refuse files Windows cannot play, before anything is copied.
    std::vector<uint8_t> wav;
    double seconds = 0;
    const Status st = audio::DecodeSoundToWav(picked, audio::SoundEffect::kMaxSeconds, &wav, &seconds);
    if (!st) {
        MessageBoxW(hwnd_, st.message.c_str(), L"Clip-saved sound", MB_OK | MB_ICONWARNING);
        return false;
    }
    // Keep a copy in <data>\sounds so the sound keeps working if the original is moved or deleted.
    const std::wstring dir = DataDirectory() + L"\\sounds";
    std::wstring target = dir + L"\\" + FileNameOf(picked);
    if (IEquals(DirectoryOf(picked), dir)) {
        target = picked;
    } else if (!EnsureDirectory(dir) || !CopyFileW(picked.c_str(), target.c_str(), FALSE)) {
        const DWORD err = GetLastError();
        log::Info(L"save sound: copy failed (" + FormatWin32Error(err) + L"); using the original file");
        target = picked;
    }
    if (saveSound_.Loaded() && IEquals(saveSound_.Path(), target)) saveSound_.Unload();  // re-read a replaced file
    *storedPath = target;
    return true;
}

void MainWindow::ShowCustomDuration(bool show) {
    const int sw = show ? SW_SHOWNA : SW_HIDE;
    for (int id : {IDC_DURATION_MIN, IDC_DURATION_MIN_LABEL, IDC_DURATION_SEC, IDC_DURATION_SEC_LABEL})
        ShowWindow(Ctl(id), sw);
    SetWindowTextW(Ctl(IDC_DURATION_MIN), show ? std::to_wstring(cfg_.replaySeconds / 60).c_str() : L"");
    SetWindowTextW(Ctl(IDC_DURATION_SEC), show ? std::to_wstring(cfg_.replaySeconds % 60).c_str() : L"");
}

void MainWindow::CommitCustomDuration() {
    const int count = static_cast<int>(std::size(kReplayPresets));
    if (SendMessageW(Ctl(IDC_DURATION), CB_GETCURSEL, 0, 0) != count) return;
    auto field = [this](int id) {
        wchar_t buf[16] = {};
        GetWindowTextW(Ctl(id), buf, 16);
        return static_cast<uint64_t>(wcstoull(buf, nullptr, 10));  // ES_NUMBER: digits only, empty = 0
    };
    // Seconds above 59 are accepted and carried into minutes (0 min 90 s = 1 min 30 s).
    const uint64_t total = field(IDC_DURATION_MIN) * 60 + field(IDC_DURATION_SEC);
    if (total < kMinReplaySeconds || total > UINT32_MAX) {
        UpdateBudgetText(cfg_, total < kMinReplaySeconds ? L"Enter a replay length of at least 1 second."
                                                         : L"That replay length is too long to store.");
        return;
    }
    const auto seconds = static_cast<uint32_t>(total);
    if (seconds == cfg_.replaySeconds) {
        ShowCustomDuration(true);  // normalize the fields, e.g. 0:90 -> 1:30
        UpdateBudgetText(cfg_);
        return;
    }
    Config next = cfg_;
    next.replaySeconds = seconds;
    // Too long for the memory budget: offer the disk buffer instead of refusing.
    if (!next.diskBackedBuffer && !PlanBuffer(next.ToBufferRequest()).fitsInMemory) {
        Config onDisk = next;
        onDisk.diskBackedBuffer = true;
        const BufferPlan disk = PlanBuffer(onDisk.ToBufferRequest());
        const std::wstring msg = L"A replay of " + FormatDuration(static_cast<int64_t>(seconds) * kTicksPerSecond) +
                                 L" needs about " + FormatMb(PlanBuffer(next.ToBufferRequest()).estimatedRamBytes) +
                                 L" of memory, more than LiteClip's " + FormatMb(kMemoryBudgetBytes) +
                                 L" limit.\n\nKeep the replay buffer on disk instead? While capturing it uses a " +
                                 FormatMb(disk.ringBytes) + L" temporary file in\n" + BufferDirectory() +
                                 L"\nthat is deleted when capture stops.";
        if (MessageBoxW(hwnd_, msg.c_str(), L"LiteClip", MB_YESNO | MB_ICONQUESTION) != IDYES) {
            ShowCustomDuration(true);  // back to the current length
            UpdateBudgetText(cfg_);
            return;
        }
        next = std::move(onDisk);
    }
    ApplyChange(std::move(next));
}

bool MainWindow::SetLaunchAtStartup(bool enable, std::wstring* error) {
    HKEY key = nullptr;
    LSTATUS st = RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE | KEY_QUERY_VALUE, &key);
    if (st != ERROR_SUCCESS) {
        if (error) *error = FormatWin32Error(static_cast<DWORD>(st));
        return false;
    }
    if (enable) {
        const std::wstring cmd = L"\"" + ExecutablePath() + L"\" --tray";
        st = RegSetValueExW(key, kRunValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(key, kRunValue);
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(key);
    if (st != ERROR_SUCCESS && error) *error = FormatWin32Error(static_cast<DWORD>(st));
    return st == ERROR_SUCCESS;
}

void MainWindow::OnCommand(int id, int code, HWND) {
    if (loading_ || !controller_ || !monitor_) return;
    // Tray-menu commands also arrive as WM_COMMAND (e.g. from automation or accessibility tools).
    switch (id) {
        case ID_TRAY_SAVE: controller_->SaveClip(); return;
        case ID_TRAY_TOGGLE: ToggleCapture(); return;
        case ID_TRAY_OPEN_FOLDER: OpenClipsFolder(); return;
        case ID_TRAY_GALLERY: OpenGallery(); return;
        case ID_TRAY_SHOW: ShowFromTray(); return;
        case ID_TRAY_EXIT: BeginExit(); return;
    }
    Config next = cfg_;
    switch (id) {
        case IDC_TOGGLE:
            if (code == BN_CLICKED) ToggleCapture();
            return;
        case IDC_SAVE:
            if (code == BN_CLICKED) controller_->SaveClip();
            return;
        case IDC_GALLERY:
            if (code == BN_CLICKED) OpenGallery();
            return;
        case IDC_OPEN_FOLDER:
            if (code == BN_CLICKED) OpenClipsFolder();
            return;
        case IDC_PAUSE:
            if (code == BN_CLICKED) controller_->SetUserPaused(!status_.userPaused);
            return;
        case IDC_MODE:
            if (code != CBN_SELCHANGE) return;
            next.mode = SendMessageW(Ctl(IDC_MODE), CB_GETCURSEL, 0, 0) == 1 ? CaptureMode::Desktop : CaptureMode::Game;
            break;
        case IDC_DISPLAY: {
            if (code == CBN_DROPDOWN) {
                RefreshDisplays();
                return;
            }
            if (code != CBN_SELCHANGE) return;
            const LRESULT sel = SendMessageW(Ctl(IDC_DISPLAY), CB_GETCURSEL, 0, 0);
            if (sel < 0 || static_cast<size_t>(sel) >= displays_.size()) return;
            next.displayDevice = displays_[static_cast<size_t>(sel)].device;
            break;
        }
        case IDC_GAMES:
            if (code != BN_CLICKED) return;
            if (!ShowGamesDialog(hwnd_, theme_, &next.userGames, &next.ignoredApps)) return;
            break;
        case IDC_APP_VOLUMES:
            if (code != BN_CLICKED) return;
            if (!ShowAppVolumesDialog(hwnd_, theme_, &next.appVolumes)) return;
            break;
        case IDC_RESOLUTION:
            if (code != CBN_SELCHANGE) return;
            next.resolution = static_cast<ResolutionPreset>(SendMessageW(Ctl(IDC_RESOLUTION), CB_GETCURSEL, 0, 0));
            break;
        case IDC_FPS:
            if (code != CBN_SELCHANGE) return;
            next.fps = SendMessageW(Ctl(IDC_FPS), CB_GETCURSEL, 0, 0) == 0 ? 30 : 60;
            break;
        case IDC_BITRATE: {
            if (code != CBN_SELCHANGE) return;
            const LRESULT sel = SendMessageW(Ctl(IDC_BITRATE), CB_GETCURSEL, 0, 0);
            if (sel == 0) {
                next.autoBitrate = true;
            } else if (sel >= 1 && sel <= static_cast<LRESULT>(std::size(kBitrateTable))) {
                next.autoBitrate = false;
                next.manualBitrateKbps = kBitrateTable[sel - 1];
            } else {
                return;  // the existing custom value
            }
            break;
        }
        case IDC_DURATION: {
            if (code != CBN_SELCHANGE) return;
            const LRESULT sel = SendMessageW(Ctl(IDC_DURATION), CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < static_cast<LRESULT>(std::size(kReplayPresets))) {
                next.replaySeconds = kReplayPresets[sel];
                break;
            }
            ShowCustomDuration(true);
            SetFocus(Ctl(IDC_DURATION_MIN));
            SendMessageW(Ctl(IDC_DURATION_MIN), EM_SETSEL, 0, -1);
            return;
        }
        case IDC_DURATION_MIN:
        case IDC_DURATION_SEC: {
            if (code != EN_KILLFOCUS) return;
            // Moving between the two fields is not a commit; leaving the pair is.
            const HWND to = GetFocus();
            if (to == Ctl(IDC_DURATION_MIN) || to == Ctl(IDC_DURATION_SEC)) return;
            CommitCustomDuration();
            return;
        }
        case IDC_PAUSE_UNFOCUSED:
            next.pauseWhenUnfocused = Button_GetCheck(Ctl(IDC_PAUSE_UNFOCUSED)) == BST_CHECKED;
            break;
        case IDC_DISK_BUFFER:
            next.diskBackedBuffer = Button_GetCheck(Ctl(IDC_DISK_BUFFER)) == BST_CHECKED;
            break;
        case IDC_SOFTWARE:
            next.allowSoftwareEncoder = Button_GetCheck(Ctl(IDC_SOFTWARE)) == BST_CHECKED;
            break;
        case IDC_AUDIO:
            next.captureAudio = Button_GetCheck(Ctl(IDC_AUDIO)) == BST_CHECKED;
            break;
        case IDC_OTHER_AUDIO:
            next.captureOtherAudio = Button_GetCheck(Ctl(IDC_OTHER_AUDIO)) == BST_CHECKED;
            break;
        case IDC_MIC:
            next.microphoneEnabled = Button_GetCheck(Ctl(IDC_MIC)) == BST_CHECKED;
            break;
        case IDC_MIC_DEVICE: {
            if (code == CBN_DROPDOWN) {
                RefreshMicrophones();
                return;
            }
            if (code != CBN_SELCHANGE) return;
            const LRESULT sel = SendMessageW(Ctl(IDC_MIC_DEVICE), CB_GETCURSEL, 0, 0);
            if (sel == 0) next.microphoneDeviceId.clear();
            else if (sel > 0 && static_cast<size_t>(sel) <= mics_.size()) next.microphoneDeviceId = mics_[sel - 1].id;
            else return;
            break;
        }
        case IDC_BROWSE: {
            if (code != BN_CLICKED) return;
            std::wstring dir;
            if (!PickFolder(hwnd_, OutputDirectoryOf(cfg_), &dir)) return;
            // Verify the folder is writable now rather than failing at the first clip.
            const std::wstring probe = dir + L"\\.liteclip-write-test";
            HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                   FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                const DWORD err = GetLastError();
                if (err != ERROR_FILE_EXISTS) {
                    SetNotice(L"Clips cannot be saved in " + dir + L": " + FormatWin32Error(err), Colors().danger, false);
                    return;
                }
            } else {
                CloseHandle(h);
            }
            next.outputDirectory = IEquals(dir, DefaultClipsDirectory()) ? std::wstring() : dir;
            break;
        }
        case IDC_HOTKEY_CHANGE: {
            if (code != BN_CLICKED) return;
            Hotkey chosen = cfg_.hotkey;
            const bool changed = ShowHotkeyDialog(hwnd_, theme_, cfg_.hotkey, [&](const Hotkey& hk, std::wstring* err) {
                if (!hotkeys_->Register(hk, err)) return false;
                chosen = hk;
                return true;
            });
            if (!changed) return;
            next.hotkey = chosen;
            break;
        }
        case IDC_STARTUP: {
            const bool want = Button_GetCheck(Ctl(IDC_STARTUP)) == BST_CHECKED;
            std::wstring err;
            if (!SetLaunchAtStartup(want, &err)) {
                SetNotice(L"Could not change the startup setting: " + err, Colors().danger, false);
                LoadControlsFromConfig();
                return;
            }
            next.launchAtStartup = want;
            break;
        }
        case IDC_SAVE_SOUND:
            if (code != BN_CLICKED) return;
            next.saveSoundEnabled = Button_GetCheck(Ctl(IDC_SAVE_SOUND)) == BST_CHECKED;
            if (next.saveSoundEnabled && next.saveSoundFile.empty()) {
                // Nothing chosen yet: choosing a file turns the sound on.
                Button_SetCheck(Ctl(IDC_SAVE_SOUND), BST_UNCHECKED);
                std::wstring file;
                if (!ChooseSaveSound(&file)) return;
                next.saveSoundFile = file;
            }
            break;
        case IDC_SAVE_SOUND_CHOOSE: {
            if (code != BN_CLICKED) return;
            std::wstring file;
            if (!ChooseSaveSound(&file)) return;
            next.saveSoundFile = file;
            next.saveSoundEnabled = true;
            break;
        }
        case IDC_SAVE_SOUND_TEST:
            if (code != BN_CLICKED) return;
            if (!saveSound_.Loaded()) LoadSaveSound(true);
            saveSound_.Play();
            return;
        case IDOK:
            // Enter: commit the custom duration if it has focus.
            if (GetFocus() == Ctl(IDC_DURATION_MIN) || GetFocus() == Ctl(IDC_DURATION_SEC)) CommitCustomDuration();
            return;
        case IDCANCEL:
            return;
        default:
            return;
    }
    ApplyChange(std::move(next));
}

// ---------------------------------------------------------------------------------------------
// Status

void MainWindow::RefreshStatus() {
    if (!controller_) return;
    status_ = controller_->GetStatus();
    const AppStatus& s = status_;
    const bool game = s.mode == CaptureMode::Game;
    const bool session = s.state == CaptureState::Buffering || s.state == CaptureState::Paused;

    std::wstring label = CaptureStateLabel(s.state);
    if (s.state == CaptureState::Initializing && game) label = L"Game detected";
    if (s.exporting) label = L"Exporting clip";
    SetWindowTextW(Ctl(IDC_STATUS), label.c_str());

    std::wstring detail;
    switch (s.state) {
        case CaptureState::Disabled:
            detail = game ? L"Game capture is off." : L"Desktop capture is off. Choose a display, then start capture.";
            break;
        case CaptureState::Idle:
            detail = L"Capture suspended: " + s.detail + L". The replay buffer was cleared.";
            break;
        case CaptureState::WaitingForGame:
            detail = L"Waiting for a supported game to be in focus. Nothing is being recorded.";
            break;
        case CaptureState::Initializing:
            detail = (game ? L"Starting capture for " : L"Starting capture of ") + s.detail;
            break;
        case CaptureState::Buffering:
            detail = (game ? L"Capturing " : L"Capturing ") + s.detail;
            break;
        case CaptureState::Paused:
            detail = game ? s.detail + (cfg_.pauseWhenUnfocused ? L" is in the background or minimized: capture paused, buffer kept."
                                                                : L" is minimized: capture paused, buffer kept.")
                          : L"Paused by you: " + s.detail + L". Buffer kept.";
            break;
        case CaptureState::Stopping:
            detail = L"Stopping capture...";
            break;
        case CaptureState::Error:
            detail = s.detail;
            break;
    }
    SetWindowTextW(Ctl(IDC_STATUS_DETAIL), detail.c_str());
    textColors_[Ctl(IDC_STATUS_DETAIL)] = s.state == CaptureState::Error ? Colors().danger : Colors().text;

    std::wstring replay;
    if (session && s.retention > 0)
        replay = L"Replay available: " + FormatDuration(s.available) + L" of " + FormatDuration(s.retention);
    SetWindowTextW(Ctl(IDC_REPLAY), replay.c_str());

    std::wstring enc;
    if (session) {
        enc = s.encoder + (s.hardwareEncoder ? L" (hardware)" : L" (software)") + L"  |  buffer " +
              FormatMb(s.bufferUsed) + L" of " + FormatMb(s.bufferCapacity) + (s.diskBacked ? L" on disk" : L"") +
              L"  |  audio " + (s.audioActive ? L"on" : L"off");
    }
    SetWindowTextW(Ctl(IDC_ENCODER), enc.c_str());

    const bool enabled = game ? cfg_.gameCaptureEnabled : s.desktopEnabled;
    SetWindowTextW(Ctl(IDC_TOGGLE), game ? (enabled ? L"Turn off game capture" : L"Turn on game capture")
                                         : (enabled ? L"Stop desktop capture" : L"Start desktop capture"));
    const std::wstring saveText = L"Save clip  (" + FormatHotkey(cfg_.hotkey) + L")";
    SetWindowTextW(Ctl(IDC_SAVE), saveText.c_str());
    EnableWindow(Ctl(IDC_SAVE), session);
    EnableWindow(Ctl(IDC_PAUSE), !game && session);
    SetWindowTextW(Ctl(IDC_PAUSE), s.userPaused ? L"Res&ume" : L"&Pause");

    std::wstring tip = L"LiteClip: " + label;
    if (session && !s.detail.empty()) tip += L" (" + s.detail + L")";
    if (session) tip += L" " + FormatDuration(s.available);
    tray_.SetStatus(ColorFor(s.state), tip);

    const int dot = theme_.Scale(12);
    RECT dotRc{theme_.Scale(24), theme_.Scale(26), theme_.Scale(24) + dot, theme_.Scale(26) + dot};
    InvalidateRect(hwnd_, &dotRc, TRUE);
    for (int id : {IDC_STATUS, IDC_STATUS_DETAIL, IDC_REPLAY, IDC_ENCODER}) InvalidateRect(Ctl(id), nullptr, TRUE);
}

void MainWindow::SetNotice(const std::wstring& text, COLORREF color, bool autoClear) {
    HWND h = Ctl(IDC_NOTICE);
    textColors_[h] = color;
    SetWindowTextW(h, text.c_str());
    InvalidateRect(h, nullptr, TRUE);
    KillTimer(hwnd_, kNoticeTimer);
    if (autoClear) SetTimer(hwnd_, kNoticeTimer, 20000, nullptr);
}

void MainWindow::HandleNotices() {
    const bool visible = IsWindowVisible(hwnd_) && !IsIconic(hwnd_);
    for (const Notice& n : controller_->TakeNotices()) {
        switch (n.kind) {
            case Notice::Kind::ClipSaved:
                lastClipPath_ = n.path;
                SetNotice(n.text, Colors().success, true);
                if (clips_) clips_->OnClipSaved(n.path);
                if (cfg_.saveSoundEnabled) saveSound_.Play();
                // LiteClip's own pop-up instead of a Windows notification (none goes to the Action Center).
                toast_.Show(Toast::Kind::Success, ClipToastTitle(n.path),
                            L"LiteClip saved " + Toast::LastDuration(n.seconds) + L" of gameplay");
                break;
            case Notice::Kind::Info:
                SetNotice(n.text, Colors().text, true);
                break;
            case Notice::Kind::Warning:
                SetNotice(n.text, Colors().warning, false);
                if (!visible || GetForegroundWindow() != hwnd_) toast_.Show(Toast::Kind::Error, L"LiteClip", n.text);
                break;
            case Notice::Kind::Error:
                SetNotice(n.text, Colors().danger, false);
                if (!visible || GetForegroundWindow() != hwnd_) toast_.Show(Toast::Kind::Error, L"LiteClip error", n.text);
                break;
        }
    }
}

void MainWindow::ToggleCapture() {
    if (cfg_.mode == CaptureMode::Game) {
        cfg_.gameCaptureEnabled = !cfg_.gameCaptureEnabled;
        controller_->SetCaptureEnabled(cfg_.gameCaptureEnabled);
    } else {
        controller_->SetCaptureEnabled(!status_.desktopEnabled);
    }
}

void MainWindow::OpenClipsFolder() {
    const std::wstring dir = OutputDirectoryOf(cfg_);
    if (!EnsureDirectory(dir)) {
        SetNotice(L"Cannot open " + dir + L": " + FormatWin32Error(GetLastError()), Colors().danger, false);
        return;
    }
    ShellExecuteW(hwnd_, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void MainWindow::OpenGallery() {
    if (!clips_) {
        clips_ = std::make_unique<ClipsWindow>([this] { return OutputDirectoryOf(cfg_); },
                                               [this] { return L"Press " + FormatHotkey(cfg_.hotkey) + L" while playing to save a clip."; },
                                               [this] { return cfg_.appVolumes; });
    }
    clips_->ShowGallery();
}

void MainWindow::RevealClip(const std::wstring& path) {
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr))) {
        SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
        CoTaskMemFree(pidl);
    } else {
        OpenClipsFolder();
    }
}

TrayMenuState MainWindow::MenuState() const {
    TrayMenuState m;
    const bool game = cfg_.mode == CaptureMode::Game;
    m.captureEnabled = game ? cfg_.gameCaptureEnabled : status_.desktopEnabled;
    m.canSave = status_.state == CaptureState::Buffering || status_.state == CaptureState::Paused;
    m.saveLabel = L"Save clip\t" + FormatHotkey(cfg_.hotkey);
    m.toggleLabel = game ? (m.captureEnabled ? L"Turn off game capture" : L"Turn on game capture")
                         : (m.captureEnabled ? L"Stop desktop capture" : L"Start desktop capture");
    return m;
}

void MainWindow::ShowFromTray() {
    ShowWindow(hwnd_, IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void MainWindow::HideToTray() {
    ShowWindow(hwnd_, SW_HIDE);
    if (!trayHintShown_) {
        trayHintShown_ = true;
        tray_.ShowBalloon(L"LiteClip is still running", L"Use the notification-area icon to open LiteClip or exit.", false);
    }
}

void MainWindow::OnTrayEvent(WPARAM wp, LPARAM lp) {
    switch (LOWORD(lp)) {
        case NIN_SELECT:
        case NIN_KEYSELECT:
            ShowFromTray();
            break;
        case NIN_BALLOONUSERCLICK:
            if (!lastClipPath_.empty()) RevealClip(lastClipPath_);
            else ShowFromTray();
            break;
        case WM_CONTEXTMENU: {
            const POINT pt{GET_X_LPARAM(wp), GET_Y_LPARAM(wp)};
            switch (tray_.ShowMenu(pt, MenuState())) {
                case ID_TRAY_SAVE: controller_->SaveClip(); break;
                case ID_TRAY_TOGGLE: ToggleCapture(); break;
                case ID_TRAY_OPEN_FOLDER: OpenClipsFolder(); break;
                case ID_TRAY_GALLERY: OpenGallery(); break;
                case ID_TRAY_SHOW: ShowFromTray(); break;
                case ID_TRAY_EXIT: BeginExit(); break;
            }
            break;
        }
    }
}

void MainWindow::BeginExit() {
    exiting_ = true;
    if (clips_) clips_->Destroy();  // cancels an editor export; the original clip is never touched
    ShowWindow(hwnd_, SW_HIDE);
    DestroyWindow(hwnd_);
}

// ---------------------------------------------------------------------------------------------
// Window procedure

LRESULT CALLBACK MainWindow::WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        self = static_cast<MainWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    const LRESULT r = self->Handle(msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        self->hwnd_ = nullptr;
    }
    return r;
}

LRESULT MainWindow::Handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == Tray::TaskbarCreatedMessage() && msg != 0) {
        tray_.Recreate();
        return 0;
    }
    switch (msg) {
        case WM_ERASEBKGND: {
            RECT rc;
            GetClientRect(hwnd_, &rc);
            FillRect(reinterpret_cast<HDC>(wp), &rc, theme_.WindowBrush());
            return 1;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd_, &ps);
            // Status dot.
            const int d = theme_.Scale(12);
            const int x = theme_.Scale(24), y = theme_.Scale(26);
            HBRUSH b = CreateSolidBrush(StatusColorRgb(ColorFor(status_.state)));
            HGDIOBJ ob = SelectObject(dc, b);
            HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
            Ellipse(dc, x, y, x + d + 1, y + d + 1);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(b);
            // Dividers.
            HBRUSH line = CreateSolidBrush(Colors().border);
            for (int dy : dividers_) {
                RECT r{theme_.Scale(24), theme_.Scale(dy), theme_.Scale(kClientW - 24), theme_.Scale(dy) + 1};
                FillRect(dc, &r, line);
            }
            DeleteObject(line);
            EndPaint(hwnd_, &ps);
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
                DrawButton(dis, theme_, dis->CtlID == IDC_SAVE);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND:
            OnCommand(LOWORD(wp), HIWORD(wp), reinterpret_cast<HWND>(lp));
            return 0;
        case WM_HOTKEY:
            if (wp == HotkeyManager::kSaveClipId) {
                log::Info(L"hotkey pressed");
                controller_->SaveClip();
            }
            return 0;
        case WM_APP_STATUS:
            RefreshStatus();
            return 0;
        case WM_APP_NOTICE:
            HandleNotices();
            return 0;
        case WM_APP_RESCAN:
            if (monitor_) monitor_->RequestRescan();
            return 0;
        case WM_APP_TRAY:
            OnTrayEvent(wp, lp);
            return 0;
        case WM_APP_ACTIVATE:
            ShowFromTray();
            return 0;
        case WM_TIMER:
            if (monitor_ && monitor_->OnTimer(wp)) return 0;
            if (wp == kNoticeTimer) {
                KillTimer(hwnd_, kNoticeTimer);
                SetWindowTextW(Ctl(IDC_NOTICE), L"");
            }
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (!controller_) return 0;
            if (wp == WTS_SESSION_LOCK || wp == WTS_CONSOLE_DISCONNECT || wp == WTS_REMOTE_DISCONNECT)
                controller_->OnWorkstationLocked(true);
            else if (wp == WTS_SESSION_UNLOCK)
                controller_->OnWorkstationLocked(false);
            return 0;
        case WM_POWERBROADCAST:
            if (!controller_) return TRUE;
            if (wp == PBT_APMSUSPEND) {
                controller_->OnSystemSuspend(true);
            } else if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {
                controller_->OnSystemSuspend(false);
            } else if (wp == PBT_POWERSETTINGCHANGE) {
                auto* ps = reinterpret_cast<POWERBROADCAST_SETTING*>(lp);
                if (ps && IsEqualGUID(ps->PowerSetting, GUID_SESSION_DISPLAY_STATUS) && ps->DataLength >= sizeof(DWORD)) {
                    const DWORD state = *reinterpret_cast<const DWORD*>(ps->Data);
                    if (state == 0) controller_->OnSystemSuspend(true);       // display off (incl. modern standby)
                    else if (state == 1) controller_->OnSystemSuspend(false);  // display on
                }
            }
            return TRUE;
        case WM_DISPLAYCHANGE:
            RefreshDisplays();
            if (controller_) controller_->OnDisplaysChanged();
            return 0;
        case WM_DPICHANGED:
            ResizeForDpi(reinterpret_cast<RECT*>(lp));
            tray_.Recreate();
            return 0;
        case WM_CLOSE:
            // The X button and Alt+F4 only hide the window; capture keeps running. LiteClip quits
            // from the tray icon's Exit command (BeginExit sets exiting_), when Windows signs out
            // or shuts down, or when it is ended from Task Manager.
            if (!exiting_) {
                HideToTray();
                return 0;
            }
            BeginExit();
            return 0;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            if (wp) {
                exiting_ = true;
                if (monitor_) monitor_->Stop();
                if (controller_) controller_->Shutdown(5000);
            }
            return 0;
        case WM_DESTROY:
            WTSUnRegisterSessionNotification(hwnd_);
            if (monitor_) monitor_->Stop();
            if (hotkeys_) hotkeys_->Unregister();
            // Finish a clip that is being written (bounded), then stop capture and free buffers.
            if (controller_) controller_->Shutdown(15000);
            tray_.Destroy();
            RemovePropW(hwnd_, kInstanceProp);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

int MainWindow::Run() {
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (clips_ && clips_->PreTranslate(&msg)) continue;
        if (hwnd_ && IsDialogMessageW(hwnd_, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

}  // namespace lc::ui
