#pragma once
// The LiteClip window: status, primary actions and every setting on one dark, DPI-aware,
// keyboard-navigable page; plus the notification-area icon, hotkey, session and power events.

#include "app/Controller.h"
#include "app/GameMonitor.h"
#include "app/HotkeyManager.h"
#include "audio/AudioDevices.h"
#include "audio/SoundEffect.h"
#include "capture/Displays.h"
#include "ui/ClipsWindow.h"
#include "ui/Theme.h"
#include "ui/Toast.h"
#include "ui/Tray.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace lc::ui {

constexpr wchar_t kMainWindowClass[] = L"LiteClipMainWindow";
constexpr wchar_t kInstanceProp[] = L"LiteClip.Instance";
constexpr UINT WM_APP_ACTIVATE = WM_APP + 20;  // second instance asks the first to show itself

class MainWindow {
public:
    MainWindow(Config config, std::wstring configPath, std::vector<std::wstring> startupNotes, uintptr_t instanceTag);
    ~MainWindow();
    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;

    bool Create(bool startHidden, int showCommand);
    int Run();

private:
    struct DipRect {
        int x, y, w, h;
    };
    enum class FontKind { Body, Strong, Title, Small };
    struct Placed {
        HWND hwnd;
        DipRect r;
        FontKind font;
        bool combo;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);

    // Construction and layout.
    HWND Add(const wchar_t* cls, const wchar_t* text, DWORD style, int id, DipRect r, FontKind font = FontKind::Body);
    HWND AddLabel(const wchar_t* text, DipRect r, FontKind font = FontKind::Body, int id = -1);
    HWND AddHeading(const wchar_t* text, int x, int y, int w);
    HWND AddCombo(int id, DipRect r);
    HWND AddButton(const wchar_t* text, int id, DipRect r, bool ownerDraw);
    HWND AddCheck(const wchar_t* text, int id, DipRect r);
    void CreateControls();
    void Layout();
    void ResizeForDpi(const RECT* suggested);
    HWND Ctl(int id) const;

    // Settings <-> controls.
    void PopulateStaticLists();
    void RefreshDisplays();
    void RefreshMicrophones();
    void LoadControlsFromConfig();
    void ApplyChange(Config next);
    void CommitCustomDuration();
    void ShowCustomDuration(bool show);
    void UpdateBudgetText(const Config& c, const std::wstring& error = {});
    void UpdateModeDependentControls();
    void OnCommand(int id, int code, HWND control);

    // Status.
    void RefreshStatus();
    void HandleNotices();
    void SetNotice(const std::wstring& text, COLORREF color, bool autoClear);
    void ShowFromTray();
    void HideToTray();
    void OnTrayEvent(WPARAM wp, LPARAM lp);
    void OpenClipsFolder();
    void OpenGallery();
    void RevealClip(const std::wstring& path);
    TrayMenuState MenuState() const;
    void ToggleCapture();
    bool SetLaunchAtStartup(bool enable, std::wstring* error);
    void BeginExit();
    // Clip-saved sound: (re)decodes cfg_.saveSoundFile when it changed; `force` also loads it
    // while the sound is off (the Play button). Problems are shown as a notice.
    void LoadSaveSound(bool force = false);
    // Asks for a sound file, decodes it to check it, and copies it to <data>\sounds.
    bool ChooseSaveSound(std::wstring* storedPath);

    HWND hwnd_ = nullptr;
    Theme theme_;
    Tray tray_;
    Config cfg_;
    std::wstring configPath_;
    std::vector<std::wstring> startupNotes_;
    uintptr_t instanceTag_;
    std::unique_ptr<Controller> controller_;
    std::unique_ptr<GameMonitor> monitor_;
    std::unique_ptr<HotkeyManager> hotkeys_;
    std::unique_ptr<ClipsWindow> clips_;
    std::vector<Placed> placed_;
    std::map<HWND, COLORREF> textColors_;
    std::vector<int> dividers_;  // DIP y positions
    std::vector<DisplayInfo> displays_;
    std::vector<AudioDeviceInfo> mics_;
    AppStatus status_;
    std::wstring lastClipPath_;
    audio::SoundEffect saveSound_;
    Toast toast_;
    bool processLoopback_ = false;
    bool exiting_ = false;
    bool trayHintShown_ = false;
    bool loading_ = false;  // suppress change notifications while filling controls
    static constexpr UINT_PTR kNoticeTimer = 0x4C20;
};

}  // namespace lc::ui
