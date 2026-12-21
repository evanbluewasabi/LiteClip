#include "buffer/ReplayBuffer.h"

#include <algorithm>

namespace lc {

std::shared_ptr<ReplayBuffer> ReplayBuffer::Create(std::unique_ptr<ByteStore> store, uint32_t maxPackets,
                                                   int64_t retention) {
    if (!store || store->Capacity() == 0 || maxPackets < 16 || retention <= 0) return nullptr;
    return std::shared_ptr<ReplayBuffer>(new ReplayBuffer(std::move(store), maxPackets, retention));
}

ReplayBuffer::ReplayBuffer(std::unique_ptr<ByteStore> store, uint32_t maxPackets, int64_t retention)
    : store_(std::move(store)), capacity_(store_->Capacity()), retention_(retention), index_(maxPackets),
      keyframes_(maxPackets) {}

void ReplayBuffer::SetVideoInfo(const VideoTrackInfo& info) {
    std::lock_guard lock(mutex_);
    video_ = info;
}

void ReplayBuffer::SetAudioInfo(const AudioTrackInfo& info) {
    std::lock_guard lock(mutex_);
    audio_ = info;
}

void ReplayBuffer::SetAudioSourceTracks(const std::vector<AudioTrackInfo>& tracks) {
    std::lock_guard lock(mutex_);
    if (sourceTracks_.size() < tracks.size()) sourceTracks_.resize(tracks.size());
    std::copy(tracks.begin(), tracks.end(), sourceTracks_.begin());
}

void ReplayBuffer::SetAudioSourceTrack(size_t index, const AudioTrackInfo& track) {
    if (index >= 254) return;  // packet track numbers are 8-bit
    std::lock_guard lock(mutex_);
    if (sourceTracks_.size() <= index) sourceTracks_.resize(index + 1);
    sourceTracks_[index] = track;
}

void ReplayBuffer::EvictFrontLocked(bool forced) {
    if (index_.empty()) return;
    const PacketInfo p = index_.front();
    index_.pop_front();
    if (p.stream == StreamKind::Video && p.keyframe && !keyframes_.empty() && keyframes_.front() == p.pts)
        keyframes_.pop_front();
    if (forced) ++forcedEvictions_;
}

void ReplayBuffer::EvictByTimeLocked() {
    if (keyframes_.empty()) return;
    const int64_t cutoff = lastVideoEnd_ - retention_;
    // Keep the newest keyframe that is at or before the cutoff; drop older GOPs entirely.
    while (keyframes_.size() >= 2 && keyframes_[1] <= cutoff) keyframes_.pop_front();
    const int64_t keepFrom = keyframes_.front();
    while (!index_.empty() && index_.front().pts < keepFrom) EvictFrontLocked(false);
}

bool ReplayBuffer::Append(StreamKind stream, const uint8_t* data, size_t size, int64_t pts, int64_t duration,
                          bool keyframe, uint8_t track) {
    std::lock_guard lock(mutex_);
    if (stream == StreamKind::Video) {
        if (!haveKeyframe_ && !keyframe) { ++rejected_; return false; }
    }
    // A single packet larger than a quarter of the ring means the ring is far too small for the
    // stream; refuse it rather than wiping the whole buffer.
    if (size == 0 || size > capacity_ / 4 || size > UINT32_MAX) { ++rejected_; return false; }

    // Make room: bytes and index slots.
    while (!index_.empty() && (head_ - index_.front().offset + size > capacity_ || index_.full()))
        EvictFrontLocked(true);
    if (index_.full()) { ++rejected_; return false; }  // capacity 0 guard (cannot happen after Create)

    // Publish the reservation before touching bytes so concurrent readers can detect overwrite.
    reserved_.store(head_ + size, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);

    const uint64_t phys = head_ % capacity_;
    const uint64_t first = std::min<uint64_t>(size, capacity_ - phys);
    bool ok = store_->Write(phys, data, static_cast<size_t>(first));
    if (ok && first < size) ok = store_->Write(0, data + first, static_cast<size_t>(size - first));
    if (!ok) {
        // The bytes in [head_, head_+size) are garbage now but nothing references them; move on.
        head_ += size;
        ++rejected_;
        if (stream == StreamKind::Video) {
            // A missing video frame breaks decoding until the next keyframe: drop everything so the
            // buffer restarts cleanly at the next keyframe.
            index_.clear();
            keyframes_.clear();
            haveKeyframe_ = false;
        }
        return false;
    }

    PacketInfo info;
    info.offset = head_;
    info.pts = pts;
    info.duration = duration;
    info.size = static_cast<uint32_t>(size);
    info.stream = stream;
    info.keyframe = stream == StreamKind::Video && keyframe;
    info.track = stream == StreamKind::Audio ? track : 0;
    index_.push_back(info);
    head_ += size;

    if (stream == StreamKind::Video) {
        ++videoAppended_;
        if (keyframe) {
            haveKeyframe_ = true;
            if (keyframes_.full()) keyframes_.pop_front();
            keyframes_.push_back(pts);
        }
        lastVideoEnd_ = std::max(lastVideoEnd_, pts + duration);
        EvictByTimeLocked();
    } else {
        ++audioAppended_;
        if (track == 0) lastAudioEnd_ = std::max(lastAudioEnd_, pts + duration);
    }
    return true;
}

bool ReplayBuffer::Snapshot(int64_t duration, ClipSnapshot* out) const {
    std::lock_guard lock(mutex_);
    if (keyframes_.empty() || index_.empty()) return false;
    // End where both tracks have data: audio runs ~100 ms behind live (mixing latency), so a clip
    // ending at the last video frame would have a silent tail. A stalled audio stream (no packets
    // for 2 s) does not hold the clip back.
    int64_t end = lastVideoEnd_;
    if (audio_.present && lastAudioEnd_ > lastVideoEnd_ - 2 * 10'000'000LL) end = std::min(end, lastAudioEnd_);
    const int64_t requestedStart = end - duration;
    // Latest keyframe at or before the requested start, else the oldest available keyframe.
    int64_t start = keyframes_.front();
    for (size_t i = 0; i < keyframes_.size(); ++i) {
        if (keyframes_[i] <= requestedStart) start = keyframes_[i];
        else break;
    }
    ClipSnapshot s;
    s.video = video_;
    s.audio = audio_;
    s.sourceTracks = sourceTracks_;
    // Clips start on the keyframe itself (keyframe trimming). Edit-list trimming to the exact
    // requested time is not used: Media Foundation's MP4 source ignores edit-list offsets, so a
    // trimmed clip would show the pre-roll there while reporting a shorter duration.
    s.presentationStart = start;
    s.presentationEnd = end;
    for (size_t i = 0; i < index_.size(); ++i) {
        const PacketInfo& p = index_[i];
        if (p.stream == StreamKind::Video) {
            if (p.pts >= start && p.pts < end) s.videoPackets.push_back(p);
        } else {
            // The audio packet nearest to the video start (within half a packet) begins the
            // audio track, so the tracks line up even in players that ignore edit lists.
            if (p.pts + p.duration / 2 >= start && p.pts < end) s.audioPackets.push_back(p);
        }
    }
    if (s.videoPackets.empty() || !s.videoPackets.front().keyframe) return false;
    for (const auto& p : s.videoPackets) s.payloadBytes += p.size;
    for (const auto& p : s.audioPackets) s.payloadBytes += p.size;
    if (!s.audio.present) s.audioPackets.clear();
    *out = std::move(s);
    return true;
}

bool ReplayBuffer::ReadRange(uint64_t logical, uint8_t* dst, size_t size) const {
    const uint64_t phys = logical % capacity_;
    const uint64_t first = std::min<uint64_t>(size, capacity_ - phys);
    if (!store_->Read(phys, dst, static_cast<size_t>(first))) return false;
    if (first < size && !store_->Read(0, dst + first, static_cast<size_t>(size - first))) return false;
    return true;
}

bool ReplayBuffer::ReadPacket(const PacketInfo& p, uint8_t* dst) const {
    // Fast reject: already overwritten before we start.
    if (reserved_.load(std::memory_order_acquire) > p.offset + capacity_) return false;
    if (!ReadRange(p.offset, dst, p.size)) return false;
    // Seqlock validation: any writer that could have touched these bytes published its
    // reservation before writing; if the reservation now reaches past our start, the copy may be torn.
    std::atomic_thread_fence(std::memory_order_acquire);
    return reserved_.load(std::memory_order_relaxed) <= p.offset + capacity_;
}

void ReplayBuffer::Clear() {
    std::lock_guard lock(mutex_);
    index_.clear();
    keyframes_.clear();
    haveKeyframe_ = false;
    lastVideoEnd_ = 0;
    lastAudioEnd_ = 0;
}

ReplayBufferStats ReplayBuffer::Stats() const {
    std::lock_guard lock(mutex_);
    ReplayBufferStats s;
    s.capacityBytes = capacity_;
    s.usedBytes = index_.empty() ? 0 : head_ - index_.front().offset;
    s.packets = static_cast<uint32_t>(index_.size());
    s.maxPackets = static_cast<uint32_t>(index_.capacity());
    s.retention = retention_;
    if (!keyframes_.empty()) s.availableDuration = std::min(retention_, lastVideoEnd_ - keyframes_.front());
    if (s.availableDuration < 0) s.availableDuration = 0;
    s.forcedEvictions = forcedEvictions_;
    s.rejectedPackets = rejected_;
    s.videoPacketsAppended = videoAppended_;
    s.audioPacketsAppended = audioAppended_;
    s.diskBacked = store_->IsDiskBacked();
    return s;
}

}  // namespace lc
