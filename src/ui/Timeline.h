#pragma once
// The clip editor's timeline: a time ruler, the video row with the kept parts of the clip (drag a
// part's edge to trim it, click a part to select it) and one waveform row per audio track. A
// playhead runs through all rows; click or drag anywhere to move it. Ctrl+wheel zooms around the
// mouse, wheel scrolls when zoomed in. Keyboard input is forwarded to the parent window.

#include "edit/EditModel.h"
#include "ui/Theme.h"

#include <string>
#include <vector>

namespace lc::ui {

// Notifications sent to the parent with WM_COMMAND-style SendMessage(parent, kTimelineMsg, code, 0).
constexpr UINT kTimelineMsg = WM_APP + 60;
enum TimelineNotify : WPARAM {
    kTimelineSeek = 1,        // the user moved the playhead (Playhead())
    kTimelineSeekDone = 2,    // the drag ended
    kTimelineEdited = 3,      // a trim drag changed the model
    kTimelineSelection = 4,   // SelectedSegment() changed
};

class Timeline {
public:
    // Row heights (DIP), used by the parent to place the controls beside each audio row. Audio rows
    // shrink from kTrackH to kMinTrackH when a clip has many tracks (one per app).
    static constexpr int kRulerH = 26, kVideoH = 52, kTrackH = 44, kMinTrackH = 24;
    static int Gap(int trackH) { return trackH >= 36 ? 6 : 3; }
    static int RowTop(size_t audioIndex, int trackH = kTrackH) {
        return kRulerH + kVideoH + Gap(trackH) + static_cast<int>(audioIndex) * (trackH + Gap(trackH));
    }
    static int HeightFor(size_t audioTracks, int trackH = kTrackH) { return RowTop(audioTracks, trackH) + 4; }
    void SetTrackHeight(int dip);
    int TrackHeight() const { return trackH_; }

    Timeline() = default;
    ~Timeline();
    Timeline(const Timeline&) = delete;
    Timeline& operator=(const Timeline&) = delete;

    HWND Create(HWND parent, int id, const Theme* theme);
    HWND Hwnd() const { return hwnd_; }

    void SetModel(edit::EditModel* model, int64_t frameDuration);
    struct TrackView {
        std::wstring name;
        COLORREF color;
    };
    void SetTracks(std::vector<TrackView> tracks);
    void SetPeaks(size_t track, std::vector<float> peaks);
    void SetPlayhead(int64_t t);
    int64_t Playhead() const { return playhead_; }
    int SelectedSegment() const { return selected_; }
    bool Dragging() const { return drag_ != Drag::None; }
    void SelectSegment(int index);
    void ModelChanged();  // the model was edited elsewhere (undo, split...)
    void ZoomToFit();
    void Zoom(double factor, int64_t around);

private:
    int trackH_ = kTrackH;
    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT msg, WPARAM wp, LPARAM lp);
    void Paint(HDC dc, const RECT& rc);
    int X(int64_t t) const;
    int64_t T(int x) const;
    RECT Area() const;  // drawing area for time (client minus margins)
    int Dip(int v) const { return theme_ ? theme_->Scale(v) : v; }
    // Edge under the mouse: segment index and which edge, or -1.
    int HitEdge(int x, int y, bool* startEdge) const;
    void Notify(WPARAM code);
    void ClampView();

    HWND hwnd_ = nullptr;
    const Theme* theme_ = nullptr;
    edit::EditModel* model_ = nullptr;
    int64_t frame_ = 166'667;
    std::vector<TrackView> tracks_;
    std::vector<std::vector<float>> peaks_;
    int64_t playhead_ = 0;
    int selected_ = -1;
    int64_t viewStart_ = 0, viewLen_ = 0;
    enum class Drag { None, Seek, Edge } drag_ = Drag::None;
    int dragSegment_ = -1;
    bool dragStartEdge_ = false;
    int hoverEdge_ = -1;
    bool hoverStartEdge_ = false;
};

}  // namespace lc::ui
