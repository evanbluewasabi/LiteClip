#pragma once
// Bounded circular replay buffer of ENCODED packets (H.264 AVCC access units + raw AAC frames).
//
//  * Payload bytes live in one fixed-capacity ByteStore used as a ring, addressed by a monotonic
//    64-bit logical offset (physical = logical % capacity). Nothing grows after creation.
//  * A fixed-capacity index (BoundedRing) records each packet in arrival order.
//  * Time-based eviction is keyframe aware: the oldest retained video packet is always the
//    latest keyframe at or before (newest - retention), so a full-length clip can start on a
//    keyframe. Capacity pressure evicts the oldest packets regardless (counted as forced).
//  * Export never blocks capture: Snapshot() copies only the small index under the lock; payloads
//    are read afterwards, lock-free, and validated with a seqlock-style reservation counter so a
//    payload overwritten during the read is detected instead of silently exported corrupted.

#include "buffer/ByteStore.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace lc {

template <class T>
class BoundedRing {
public:
    explicit BoundedRing(size_t capacity = 0) : items_(capacity) {}
    void reset(size_t capacity) { items_.assign(capacity, T{}); head_ = size_ = 0; }
    size_t capacity() const { return items_.size(); }
    size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    bool full() const { return size_ == items_.size(); }
    void clear() { head_ = size_ = 0; }
    bool push_back(const T& v) {
        if (full()) return false;
        items_[(head_ + size_) % items_.size()] = v;
        ++size_;
        return true;
    }
    void pop_front() {
        if (size_ == 0) return;
        head_ = (head_ + 1) % items_.size();
        --size_;
    }
    T& operator[](size_t i) { return items_[(head_ + i) % items_.size()]; }
    const T& operator[](size_t i) const { return items_[(head_ + i) % items_.size()]; }
    T& front() { return (*this)[0]; }
    const T& front() const { return (*this)[0]; }
    T& back() { return (*this)[size_ - 1]; }
    const T& back() const { return (*this)[size_ - 1]; }

private:
    std::vector<T> items_;
    size_t head_ = 0;
    size_t size_ = 0;
};

enum class StreamKind : uint8_t { Video = 0, Audio = 1 };

struct PacketInfo {
    uint64_t offset = 0;    // logical byte offset of the payload
    int64_t pts = 0;        // presentation time, 100 ns session time (no B-frames: dts == pts)
    int64_t duration = 0;   // 100 ns
    uint32_t size = 0;
    StreamKind stream = StreamKind::Video;
    bool keyframe = false;
    uint8_t track = 0;      // audio: 0 = the mix, 1 + i = source track i
};

struct VideoTrackInfo {
    uint32_t width = 0, height = 0, fps = 0;
    std::vector<uint8_t> sps, pps;  // H.264 parameter sets (without start codes)
};

struct AudioTrackInfo {
    bool present = false;
    std::wstring name;  // source tracks: "Game", "Other apps", "Microphone", ...
    uint32_t sampleRate = 48000, channels = 2, bitrate = 192000;
    std::vector<uint8_t> audioSpecificConfig;
};

struct ClipSnapshot {
    VideoTrackInfo video;
    AudioTrackInfo audio;                     // the mix (packet track 0)
    std::vector<AudioTrackInfo> sourceTracks; // packet track 1 + i
    std::vector<PacketInfo> videoPackets;     // starts with a keyframe
    std::vector<PacketInfo> audioPackets;     // every audio track, in arrival order
    int64_t presentationStart = 0;  // first video pts: the keyframe at or before the requested start
    int64_t presentationEnd = 0;
    uint64_t payloadBytes = 0;
};

struct ReplayBufferStats {
    uint64_t capacityBytes = 0;
    uint64_t usedBytes = 0;
    uint32_t packets = 0;
    uint32_t maxPackets = 0;
    int64_t availableDuration = 0;  // 100 ns of exportable video, capped at retention
    int64_t retention = 0;
    uint64_t forcedEvictions = 0;   // packets evicted early because the store or index was full
    uint64_t rejectedPackets = 0;   // packets that could not be stored at all
    uint64_t videoPacketsAppended = 0;
    uint64_t audioPacketsAppended = 0;
    bool diskBacked = false;
};

class ReplayBuffer {
public:
    // retention: 100 ns span of video to keep (the configured replay duration).
    static std::shared_ptr<ReplayBuffer> Create(std::unique_ptr<ByteStore> store, uint32_t maxPackets, int64_t retention);

    void SetVideoInfo(const VideoTrackInfo& info);
    void SetAudioInfo(const AudioTrackInfo& info);  // the mix
    // Packet track 1 + i = tracks[i]. Replaces the first tracks.size() entries and keeps tracks that
    // were added after them (an app track can be added from the audio thread at any time).
    void SetAudioSourceTracks(const std::vector<AudioTrackInfo>& tracks);
    // Adds or replaces source track `index` (packet track 1 + index), e.g. an app that started
    // playing sound. Call before its first packet.
    void SetAudioSourceTrack(size_t index, const AudioTrackInfo& track);

    // Copies the payload into the ring. Video must start with a keyframe after creation/Clear();
    // leading non-keyframes are dropped. Returns false when the packet was not stored.
    bool Append(StreamKind stream, const uint8_t* data, size_t size, int64_t pts, int64_t duration, bool keyframe,
                uint8_t track = 0);

    // Selects the most recent `duration` of footage ending at the newest video frame. The video
    // list starts at the latest keyframe at or before the requested start (or the oldest keyframe
    // when less footage is buffered). Returns false when no keyframe has been buffered yet.
    bool Snapshot(int64_t duration, ClipSnapshot* out) const;

    // Reads one packet's payload. Returns false if the bytes were overwritten (capture lapped a
    // slow export) or the store failed; the caller must then abandon the export.
    bool ReadPacket(const PacketInfo& p, uint8_t* dst) const;

    // Drops all packets (privacy: called when a session ends or its target changes).
    void Clear();
    ReplayBufferStats Stats() const;
    int64_t Retention() const { return retention_; }

private:
    ReplayBuffer(std::unique_ptr<ByteStore> store, uint32_t maxPackets, int64_t retention);
    void EvictFrontLocked(bool forced);
    void EvictByTimeLocked();
    bool ReadRange(uint64_t logical, uint8_t* dst, size_t size) const;

    mutable std::mutex mutex_;
    std::unique_ptr<ByteStore> store_;
    const uint64_t capacity_;
    const int64_t retention_;
    BoundedRing<PacketInfo> index_;
    BoundedRing<int64_t> keyframes_;  // pts of video keyframes present in index_, ascending
    uint64_t head_ = 0;               // next logical write offset (guarded by mutex_)
    std::atomic<uint64_t> reserved_{0};  // highest logical byte (exclusive) a writer may be touching
    bool haveKeyframe_ = false;
    int64_t lastVideoEnd_ = 0;
    int64_t lastAudioEnd_ = 0;
    VideoTrackInfo video_;
    AudioTrackInfo audio_;
    std::vector<AudioTrackInfo> sourceTracks_;
    uint64_t forcedEvictions_ = 0;
    uint64_t rejected_ = 0;
    uint64_t videoAppended_ = 0;
    uint64_t audioAppended_ = 0;
};

}  // namespace lc
