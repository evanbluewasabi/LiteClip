#include "Test.h"
#include "edit/EditModel.h"

using namespace lc::edit;

namespace {
constexpr int64_t S = 10'000'000;  // one second
}

TEST(edit_starts_with_the_whole_clip) {
    EditModel m;
    m.Reset(60 * S, 3);
    REQUIRE(m.Segments().size() == 1);
    CHECK(m.Segments()[0] == (TimeRange{0, 60 * S}));
    CHECK_EQ(m.OutputDuration(), 60 * S);
    CHECK(!m.IsModified());
    CHECK(!m.CanUndo());
    CHECK_EQ(m.TrackCount(), size_t{3});
    CHECK(m.Track(2).Gain() == 1.0f);
}

TEST(edit_trim_in_and_out) {
    EditModel m;
    m.Reset(60 * S, 1);
    CHECK(m.SetTrimIn(10 * S));
    CHECK(m.SetTrimOut(50 * S));
    CHECK_EQ(m.OutputDuration(), 40 * S);
    CHECK(m.IsModified());
    // Trim cannot cross itself: the segment keeps kMinSegment.
    CHECK(m.SetTrimIn(55 * S));
    CHECK_EQ(m.Segments()[0].start, 50 * S - EditModel::kMinSegment);
    CHECK(!m.SetTrimIn(55 * S));  // already clamped there: no change
    // Out of range values clamp to the clip.
    EditModel n;
    n.Reset(30 * S, 0);
    CHECK(!n.SetTrimIn(-5 * S));   // already at 0
    CHECK(!n.SetTrimOut(90 * S));  // already at the end
}

TEST(edit_split_and_remove_a_section) {
    EditModel m;
    m.Reset(60 * S, 1);
    CHECK(m.Split(20 * S));
    CHECK(m.Split(30 * S));
    REQUIRE(m.Segments().size() == 3);
    CHECK(m.RemoveSegment(1));  // cut 20..30 s
    REQUIRE(m.Segments().size() == 2);
    CHECK(m.Segments()[0] == (TimeRange{0, 20 * S}));
    CHECK(m.Segments()[1] == (TimeRange{30 * S, 60 * S}));
    CHECK_EQ(m.OutputDuration(), 50 * S);
    CHECK(!m.Split(25 * S));           // inside the removed part
    CHECK(!m.Split(S / 50));           // too close to an edge
    CHECK(m.RemoveSegment(0));
    CHECK(!m.RemoveSegment(0));        // the last segment stays
    CHECK_EQ(m.OutputDuration(), 30 * S);
}

TEST(edit_time_mapping_skips_removed_parts) {
    EditModel m;
    m.Reset(60 * S, 1);
    m.Split(20 * S);
    m.Split(30 * S);
    m.RemoveSegment(1);
    CHECK_EQ(m.SourceToOutput(10 * S), 10 * S);
    CHECK_EQ(m.SourceToOutput(25 * S), 20 * S);  // removed: maps to where the next part starts
    CHECK_EQ(m.SourceToOutput(35 * S), 25 * S);
    CHECK_EQ(m.OutputToSource(25 * S), 35 * S);
    CHECK_EQ(m.OutputToSource(20 * S), 30 * S);
    CHECK_EQ(m.OutputToSource(99 * S), 60 * S);
    CHECK_EQ(m.NextKept(25 * S), 30 * S);
    CHECK_EQ(m.NextKept(5 * S), 5 * S);
    CHECK_EQ(m.NextKept(60 * S), int64_t{-1});
    CHECK_EQ(m.SegmentAt(25 * S), -1);
    CHECK_EQ(m.SegmentAt(30 * S), 1);
}

TEST(edit_move_edge_clamps_between_neighbours) {
    EditModel m;
    m.Reset(60 * S, 1);
    m.Split(20 * S);
    m.Split(40 * S);
    m.RemoveSegment(1);  // keep 0..20 and 40..60
    CHECK(m.MoveEdge(0, false, 50 * S));  // end of the first part cannot pass the next part
    CHECK_EQ(m.Segments()[0].end, 40 * S);
    CHECK(!m.MoveEdge(1, true, 10 * S));  // the second part's start cannot pass the first part
    CHECK_EQ(m.Segments()[1].start, 40 * S);
    CHECK(m.MoveEdge(1, true, 45 * S));
    CHECK_EQ(m.Segments()[1].start, 45 * S);
}

TEST(edit_undo_redo_and_gestures) {
    EditModel m;
    m.Reset(60 * S, 2);
    m.SetTrimIn(5 * S);
    m.Split(30 * S);
    CHECK(m.Undo());
    CHECK_EQ(m.Segments().size(), size_t{1});
    CHECK(m.Undo());
    CHECK_EQ(m.Segments()[0].start, int64_t{0});
    CHECK(!m.Undo());
    CHECK(m.Redo());
    CHECK_EQ(m.Segments()[0].start, 5 * S);
    // A drag is one undo step however many moves it makes.
    m.BeginGesture();
    for (int i = 1; i <= 10; ++i) m.MoveEdge(0, false, 60 * S - i * S);
    m.EndGesture();
    CHECK_EQ(m.Segments()[0].end, 50 * S);
    CHECK(m.Undo());
    CHECK_EQ(m.Segments()[0].end, 60 * S);
    CHECK_EQ(m.Segments()[0].start, 5 * S);
    // A new edit clears redo.
    CHECK(m.SetTrack(1, TrackMix{0.5f, true}));
    CHECK(!m.CanRedo());
    CHECK(m.Track(1).Gain() == 0.0f);
    CHECK(m.SetTrack(1, TrackMix{9.0f, false}));
    CHECK(m.Track(1).volume == EditModel::kMaxVolume);
}

TEST(edit_keep_from_and_until_cross_cuts) {
    EditModel m;
    m.Reset(60 * S, 1);
    m.Split(20 * S);
    m.Split(30 * S);
    m.RemoveSegment(1);  // keep 0..20, 30..60
    CHECK(m.KeepFrom(35 * S));  // drops the whole first part in one step
    REQUIRE(m.Segments().size() == 1);
    CHECK(m.Segments()[0] == (TimeRange{35 * S, 60 * S}));
    CHECK(m.Undo());
    CHECK_EQ(m.Segments().size(), size_t{2});
    CHECK(m.KeepUntil(10 * S));
    REQUIRE(m.Segments().size() == 1);
    CHECK(m.Segments()[0] == (TimeRange{0, 10 * S}));
    CHECK(!m.KeepUntil(0));       // nothing would remain
    CHECK(!m.KeepFrom(10 * S));   // nothing would remain
    CHECK(!m.KeepUntil(10 * S));  // no change
}
