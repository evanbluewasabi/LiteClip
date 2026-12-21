#pragma once
// The edit of one clip: which parts of the source are kept (trim and cuts) and how each audio
// track is mixed. Pure logic with undo/redo, shared by the editor UI, the preview player (which
// skips removed parts) and the exporter (which writes only kept parts).
//
// Times are source times in 100 ns. Kept parts ("segments") are sorted, non-overlapping and at
// least kMinSegment long. "Output time" is the time in the edited clip: kept parts back to back.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace lc::edit {

struct TimeRange {
    int64_t start = 0;
    int64_t end = 0;
    int64_t Length() const { return end - start; }
    bool Contains(int64_t t) const { return t >= start && t < end; }
    bool operator==(const TimeRange&) const = default;
};

struct TrackMix {
    float volume = 1.0f;  // 0..2 (200%)
    bool muted = false;
    float Gain() const { return muted ? 0.0f : volume; }
    bool operator==(const TrackMix&) const = default;
};

// Mapping helpers over a sorted list of kept ranges (used by EditModel, the player and the exporter).
int64_t KeptLength(const std::vector<TimeRange>& kept);
int64_t SourceToOutput(const std::vector<TimeRange>& kept, int64_t t);  // removed part -> next kept start
int64_t OutputToSource(const std::vector<TimeRange>& kept, int64_t out);
int64_t NextKept(const std::vector<TimeRange>& kept, int64_t t);       // -1 when nothing is kept after t
int SegmentAt(const std::vector<TimeRange>& kept, int64_t t);           // -1 in a removed part

class EditModel {
public:
    static constexpr int64_t kMinSegment = 1'000'000;  // 0.1 s
    static constexpr float kMaxVolume = 2.0f;

    // `initial`: each track's starting mix (e.g. the user's saved app volumes); it is the
    // unmodified state, so IsModified() stays false until the user changes something.
    void Reset(int64_t duration, size_t tracks, const std::vector<TrackMix>& initial = {});

    int64_t SourceDuration() const { return duration_; }
    const std::vector<TimeRange>& Segments() const { return state_.segments; }
    int64_t OutputDuration() const;
    bool IsModified() const;  // differs from the untouched clip

    // Edits. Each returns false (and changes nothing) when it does not apply; a successful edit
    // can be undone.
    bool Split(int64_t t);                    // splits the segment containing t
    bool RemoveSegment(size_t index);         // never removes the last remaining segment
    bool SetTrimIn(int64_t t);                // start of the first segment
    bool SetTrimOut(int64_t t);               // end of the last segment
    // Removes everything kept before (KeepFrom) or after (KeepUntil) t, across cuts; refused when
    // less than kMinSegment would remain.
    bool KeepFrom(int64_t t);
    bool KeepUntil(int64_t t);
    // Moves one edge of a segment, clamped between its neighbours and the clip, keeping
    // kMinSegment. Use BeginGesture/EndGesture around a drag so it becomes one undo step.
    bool MoveEdge(size_t index, bool startEdge, int64_t t);
    void BeginGesture();
    void EndGesture();

    size_t TrackCount() const { return state_.tracks.size(); }
    const TrackMix& Track(size_t i) const { return state_.tracks[i]; }
    bool SetTrack(size_t i, const TrackMix& mix);

    bool Undo();
    bool Redo();
    bool CanUndo() const { return !undo_.empty(); }
    bool CanRedo() const { return !redo_.empty(); }

    // Mapping between source time and output time.
    int SegmentAt(int64_t t) const;             // -1 in a removed part
    int64_t SourceToOutput(int64_t t) const;    // a removed part maps to the next kept start
    int64_t OutputToSource(int64_t out) const;  // clamped to the kept parts
    // t if it is kept, else the start of the next segment; -1 when nothing is kept after t.
    int64_t NextKept(int64_t t) const;

private:
    struct State {
        std::vector<TimeRange> segments;
        std::vector<TrackMix> tracks;
        bool operator==(const State&) const = default;
    };
    void Commit(const State& before);

    int64_t duration_ = 0;
    State state_;
    State original_;
    std::vector<State> undo_, redo_;
    bool inGesture_ = false;
    State gestureStart_;
};

}  // namespace lc::edit
