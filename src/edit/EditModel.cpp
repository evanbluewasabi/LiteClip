#include "edit/EditModel.h"

#include <algorithm>

namespace lc::edit {
namespace {
constexpr size_t kMaxUndo = 200;
}

void EditModel::Reset(int64_t duration, size_t tracks, const std::vector<TrackMix>& initial) {
    duration_ = std::max<int64_t>(duration, 0);
    state_.segments.clear();
    if (duration_ > 0) state_.segments.push_back({0, duration_});
    state_.tracks.assign(tracks, TrackMix{});
    for (size_t i = 0; i < tracks && i < initial.size(); ++i) {
        state_.tracks[i] = initial[i];
        state_.tracks[i].volume = std::clamp(state_.tracks[i].volume, 0.0f, 2.0f);
    }
    original_ = state_;
    undo_.clear();
    redo_.clear();
    inGesture_ = false;
}

int64_t EditModel::OutputDuration() const { return KeptLength(state_.segments); }

bool EditModel::IsModified() const { return !(state_ == original_); }

void EditModel::Commit(const State& before) {
    if (inGesture_ || before == state_) return;
    undo_.push_back(before);
    if (undo_.size() > kMaxUndo) undo_.erase(undo_.begin());
    redo_.clear();
}

bool EditModel::Split(int64_t t) {
    const int i = SegmentAt(t);
    if (i < 0) return false;
    const TimeRange s = state_.segments[static_cast<size_t>(i)];
    if (t - s.start < kMinSegment || s.end - t < kMinSegment) return false;
    const State before = state_;
    state_.segments[static_cast<size_t>(i)].end = t;
    state_.segments.insert(state_.segments.begin() + i + 1, TimeRange{t, s.end});
    Commit(before);
    return true;
}

bool EditModel::RemoveSegment(size_t index) {
    if (index >= state_.segments.size() || state_.segments.size() < 2) return false;
    const State before = state_;
    state_.segments.erase(state_.segments.begin() + static_cast<ptrdiff_t>(index));
    Commit(before);
    return true;
}

bool EditModel::SetTrimIn(int64_t t) {
    if (state_.segments.empty()) return false;
    return MoveEdge(0, true, t);
}

bool EditModel::SetTrimOut(int64_t t) {
    if (state_.segments.empty()) return false;
    return MoveEdge(state_.segments.size() - 1, false, t);
}

bool EditModel::KeepFrom(int64_t t) {
    std::vector<TimeRange> next;
    for (const auto& s : state_.segments) {
        if (s.end <= t) continue;
        next.push_back({std::max(s.start, t), s.end});
    }
    if (!next.empty() && next.front().Length() < kMinSegment) next.erase(next.begin());
    if (next.empty() || next == state_.segments) return false;
    const State before = state_;
    state_.segments = std::move(next);
    Commit(before);
    return true;
}

bool EditModel::KeepUntil(int64_t t) {
    std::vector<TimeRange> next;
    for (const auto& s : state_.segments) {
        if (s.start >= t) break;
        next.push_back({s.start, std::min(s.end, t)});
    }
    if (!next.empty() && next.back().Length() < kMinSegment) next.pop_back();
    if (next.empty() || next == state_.segments) return false;
    const State before = state_;
    state_.segments = std::move(next);
    Commit(before);
    return true;
}

bool EditModel::MoveEdge(size_t index, bool startEdge, int64_t t) {
    if (index >= state_.segments.size()) return false;
    auto& segs = state_.segments;
    TimeRange& s = segs[index];
    int64_t lo, hi;
    if (startEdge) {
        lo = index == 0 ? 0 : segs[index - 1].end;
        hi = s.end - kMinSegment;
    } else {
        lo = s.start + kMinSegment;
        hi = index + 1 < segs.size() ? segs[index + 1].start : duration_;
    }
    if (hi < lo) return false;
    t = std::clamp(t, lo, hi);
    if ((startEdge ? s.start : s.end) == t) return false;
    const State before = state_;
    (startEdge ? s.start : s.end) = t;
    Commit(before);
    return true;
}

void EditModel::BeginGesture() {
    if (inGesture_) return;
    gestureStart_ = state_;
    inGesture_ = true;
}

void EditModel::EndGesture() {
    if (!inGesture_) return;
    inGesture_ = false;
    Commit(gestureStart_);
}

bool EditModel::SetTrack(size_t i, const TrackMix& mix) {
    if (i >= state_.tracks.size()) return false;
    TrackMix m = mix;
    m.volume = std::clamp(m.volume, 0.0f, kMaxVolume);
    if (state_.tracks[i] == m) return false;
    const State before = state_;
    state_.tracks[i] = m;
    Commit(before);
    return true;
}

bool EditModel::Undo() {
    if (undo_.empty()) return false;
    inGesture_ = false;
    redo_.push_back(state_);
    state_ = undo_.back();
    undo_.pop_back();
    return true;
}

bool EditModel::Redo() {
    if (redo_.empty()) return false;
    inGesture_ = false;
    undo_.push_back(state_);
    state_ = redo_.back();
    redo_.pop_back();
    return true;
}

int64_t KeptLength(const std::vector<TimeRange>& kept) {
    int64_t total = 0;
    for (const auto& s : kept) total += s.Length();
    return total;
}

int SegmentAt(const std::vector<TimeRange>& kept, int64_t t) {
    for (size_t i = 0; i < kept.size(); ++i)
        if (kept[i].Contains(t)) return static_cast<int>(i);
    return -1;
}

int64_t SourceToOutput(const std::vector<TimeRange>& kept, int64_t t) {
    int64_t out = 0;
    for (const auto& s : kept) {
        if (t < s.start) return out;
        if (t < s.end) return out + (t - s.start);
        out += s.Length();
    }
    return out;
}

int64_t OutputToSource(const std::vector<TimeRange>& kept, int64_t out) {
    if (kept.empty()) return 0;
    if (out <= 0) return kept.front().start;
    for (const auto& s : kept) {
        if (out < s.Length()) return s.start + out;
        out -= s.Length();
    }
    return kept.back().end;
}

int64_t NextKept(const std::vector<TimeRange>& kept, int64_t t) {
    for (const auto& s : kept) {
        if (t < s.start) return s.start;
        if (t < s.end) return t;
    }
    return -1;
}

int EditModel::SegmentAt(int64_t t) const { return edit::SegmentAt(state_.segments, t); }
int64_t EditModel::SourceToOutput(int64_t t) const { return edit::SourceToOutput(state_.segments, t); }
int64_t EditModel::OutputToSource(int64_t out) const { return edit::OutputToSource(state_.segments, out); }
int64_t EditModel::NextKept(int64_t t) const { return edit::NextKept(state_.segments, t); }

}  // namespace lc::edit
