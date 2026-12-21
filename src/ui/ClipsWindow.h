#pragma once
// The Clips window: a gallery of every clip in the clips folder and an editor for one clip.
//  * Gallery: thumbnails, length, game, date and size; search, filter by game, sort, favorites;
//    rename, copy, show in folder, delete to the Recycle Bin. Updates when clips are added.
//  * Editor: preview with sound, a timeline to trim the clip, cut parts out (split, delete part),
//    and one row per audio track (Game, Other apps, Microphone) to mute it or change its volume;
//    undo/redo; export to a new file in a chosen quality. The original clip is never changed.
// Everything heavy (thumbnails, waveforms, decoding, export) runs on background threads.

#include "edit/ClipInfo.h"
#include "edit/ClipLibrary.h"
#include "edit/ClipPlayer.h"
#include "edit/ClipRender.h"
#include "edit/EditModel.h"
#include "core/AppVolume.h"
#include "ui/ClipGrid.h"
#include "ui/Theme.h"
#include "ui/Timeline.h"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace lc::ui {

constexpr wchar_t kClipsWindowClass[] = L"LiteClipClipsWindow";

class ClipsWindow {
public:
    // folder: the clips folder (read each time, it can change in settings). saveHint: how to save
    // a clip, shown when the gallery is empty ("Press Ctrl+Shift+F10 ...").
    // appVolumes: the user's saved per-app volumes, the editor's starting values for app tracks.
    ClipsWindow(std::function<std::wstring()> folder, std::function<std::wstring()> saveHint,
                std::function<std::vector<AppVolume>()> appVolumes = {});
    ~ClipsWindow();
    ClipsWindow(const ClipsWindow&) = delete;
    ClipsWindow& operator=(const ClipsWindow&) = delete;

    // Creates the (hidden) window; Show* create it on demand. activate = false shows it without
    // taking focus (automated tests).
    bool Create() { return EnsureWindow(); }
    void ShowGallery(bool activate = true);
    void OpenEditor(const std::wstring& path, bool activate = true);
    void OnClipSaved(const std::wstring& path);
    // Keyboard handling for the message loop. Returns true when the message was consumed.
    bool PreTranslate(MSG* msg);
    // App exit: cancels an export, closes everything without asking.
    void Destroy();
    HWND Hwnd() const { return hwnd_; }

private:
    enum class View { Gallery, Editor };
    struct TrackRow {
        HWND check = nullptr, slider = nullptr, label = nullptr;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);
    bool EnsureWindow();
    void FocusControl(HWND control);
    HWND Add(const wchar_t* cls, const wchar_t* text, DWORD style, int id, HFONT font = nullptr);
    HWND AddButton(const wchar_t* text, int id, bool primary);
    void CreateControls();
    void Layout();
    void SetView(View v);
    void ApplyFonts();
    int S(int dip) const { return theme_.Scale(dip); }

    // Gallery.
    void Rescan();
    void ApplyFilter(const std::wstring& keepSelected);
    void RefreshGameList();
    void UpdateGalleryStatus();
    void RequestMetadata(size_t first, size_t last);
    void OnMetadata();
    void StartWorkers();
    void StopWorkers();
    void ShowContextMenu(size_t index, POINT pt);
    void OnClipCommand(int id);
    const edit::ClipEntry* SelectedClip() const;
    void ToggleFavorite(size_t index);
    void BeginRename();
    void EndRename(bool commit);
    void DeleteSelected();                 // every selected clip in the gallery
    void DeleteOpenClip();                 // the clip open in the editor
    Status RecycleClips(const std::vector<std::wstring>& paths);
    void UpdateSelectionButtons();
    void CopySelected();
    void RevealInFolder(const std::wstring& path);

    // Editor.
    bool LoadClip(const std::wstring& path);
    bool CloseEditor(bool ask);
    void OnModelChanged();
    void SyncTrackControls();
    void UpdateEditorText();
    void UpdateTime();
    void Seek(int64_t t);
    void TogglePlay();
    void Step(int dir);
    void SplitAtPlayhead();
    void DeletePart();
    void Undo(bool redo);
    void StartExport(bool chooseFile);
    void CancelExport();
    void OnExportDone();
    void StartWaveforms();
    void StopWaveforms();
    bool EditorKey(UINT vk, bool ctrl, bool shift);
    bool ConfirmDiscard();

    HWND hwnd_ = nullptr;
    Theme theme_;
    View view_ = View::Gallery;
    std::function<std::wstring()> folderFn_;
    std::function<std::wstring()> saveHintFn_;
    std::function<std::vector<AppVolume>()> appVolumesFn_;
    std::vector<HWND> galleryControls_, editorControls_;
    std::map<HWND, COLORREF> textColors_;

    // Gallery state (UI thread).
    std::wstring folder_;
    std::unique_ptr<edit::Favorites> favorites_;
    std::vector<edit::ClipEntry> all_, view_list_;
    ClipGrid grid_;
    HWND renameEdit_ = nullptr;
    int renameIndex_ = -1;

    // Metadata worker: durations and thumbnails, keyed by lower-case path.
    struct Meta {
        int64_t duration = -1;
        HBITMAP thumb = nullptr;
        bool done = false;
        FILETIME modified{};
    };
    std::mutex metaMutex_;
    std::map<std::wstring, Meta> meta_;
    std::deque<std::wstring> metaQueue_;
    std::condition_variable metaCv_;
    bool metaStop_ = false;
    std::thread metaThread_;
    std::thread watchThread_;
    UniqueHandle watchStop_;

    // Editor state.
    std::wstring clipPath_;
    edit::ClipInfo info_;
    edit::EditModel model_;
    edit::ClipPlayer player_;
    Timeline timeline_;
    std::vector<TrackRow> trackRows_;
    bool sliderGesture_ = false;
    bool dirty_ = false;
    int64_t shownPos_ = -1;
    std::wstring lastExport_;

    std::thread waveThread_;
    std::atomic<bool> waveCancel_{false};
    std::mutex waveMutex_;
    std::vector<std::vector<float>> wavePeaks_;
    std::vector<bool> waveDirty_;

    std::thread exportThread_;
    std::atomic<bool> exportCancel_{false};
    std::atomic<int> exportPermille_{0};
    std::unique_ptr<edit::RenderResult> exportResult_;
    bool exporting_ = false;
};

}  // namespace lc::ui
