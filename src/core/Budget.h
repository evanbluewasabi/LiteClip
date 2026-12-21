#pragma once
// Video presets, default bitrates and replay-buffer memory budgeting (pure functions).

#include <cstdint>
#include <string>

namespace lc {

enum class ResolutionPreset : uint8_t { P480, P720, P1080, P1440, P2160 };

struct Size2 {
    uint32_t width = 0, height = 0;
};

Size2 PresetSize(ResolutionPreset p);           // 854x480 ... 3840x2160
const wchar_t* PresetLabel(ResolutionPreset p);  // "1080p (1920×1080)"
const char* PresetKey(ResolutionPreset p);       // "1080p" (config value)
bool PresetFromKey(const std::string& key, ResolutionPreset* out);

// Spec starting points for H.264 at 60 FPS; 30 FPS uses two thirds of the 60 FPS rate.
uint32_t DefaultVideoBitrateKbps(ResolutionPreset p, uint32_t fps);

constexpr uint32_t kAudioBitrateKbps = 192;       // the mixed track
constexpr uint32_t kAudioSourceTrackKbps = 128;   // each fixed source track (game, microphone, all audio)
constexpr uint32_t kAppTrackKbps = 96;            // each app's own track (Spotify, Discord, ...)
constexpr uint32_t kMaxAppTracks = 8;             // named app tracks; further apps share "Other apps"
constexpr uint32_t kAppTrackSlots = kMaxAppTracks + 1;
constexpr uint32_t kMinBitrateKbps = 1000;
constexpr uint32_t kMaxBitrateKbps = 150000;
// There is no maximum replay length: a memory buffer is bounded by kMemoryBudgetBytes, a disk
// buffer by the free space on its drive (minus kDiskReserveBytes).
constexpr uint32_t kMinReplaySeconds = 1;
constexpr uint32_t kGopSeconds = 1;  // one keyframe per second: clip starts land within 1 s

// The application-wide RAM target from the specification.
constexpr uint64_t kMemoryBudgetBytes = 1536ull * 1024 * 1024;

struct BufferPlan {
    uint64_t ringBytes = 0;        // payload store capacity (RAM or disk)
    uint32_t maxPackets = 0;       // index capacity
    uint64_t overheadBytes = 0;    // estimated non-buffer process memory (UI, encoder, audio, export)
    uint64_t estimatedRamBytes = 0;
    bool fitsInMemory = false;     // ring + overhead within kMemoryBudgetBytes
};

struct BufferRequest {
    uint32_t videoKbps = 15000;
    uint32_t audioKbps = kAudioBitrateKbps;  // all audio tracks together; 0 when audio is off
    uint32_t audioTracks = 1;                // encoded audio tracks (the mix + one per source)
    uint32_t replaySeconds = 60;
    uint32_t fps = 60;
    ResolutionPreset resolution = ResolutionPreset::P1080;
    bool diskBacked = false;
};

// Ring size = combined bitrate x (duration + one GOP + 1 s slack) / 8 x 1.25 headroom for
// rate-control fluctuation. Packets = (video fps + AAC frames/s) x the same span x 1.25.
// Audio rate and track count for `sources` fixed sources (game, microphone, ...) plus `appSlots`
// possible app tracks (each its own track) and the mix. App tracks only exist once an app plays
// sound, so this is the most they can use.
inline void SetAudioSources(BufferRequest& r, uint32_t sources, uint32_t appSlots = 0) {
    const bool any = sources + appSlots > 0;
    r.audioTracks = any ? sources + appSlots + 1 : 0;
    r.audioKbps = any ? kAudioBitrateKbps + kAudioSourceTrackKbps * sources + kAppTrackKbps * appSlots : 0;
}

BufferPlan PlanBuffer(const BufferRequest& r);

// Human-readable reason when the request cannot be satisfied in the selected storage mode.
// Returns true when acceptable. availablePhysBytes / availableDiskBytes (free space on the disk
// buffer's drive) may be 0 to skip that check.
bool ValidateBufferPlan(const BufferRequest& r, const BufferPlan& plan, uint64_t availablePhysBytes,
                        uint64_t availableDiskBytes, std::wstring* reason);

// The disk buffer never leaves less than this much free space on its drive.
constexpr uint64_t kDiskReserveBytes = 2ull * 1024 * 1024 * 1024;

}  // namespace lc
