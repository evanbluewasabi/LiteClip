#pragma once
// WASAPI audio acquisition for a capture session:
//  * game audio via per-process loopback (Windows 11 / build 20348+),
//  * each other app that plays sound via its own per-process loopback client (Spotify, Discord,
//    a browser...), found from the audio sessions of every playback device while recording,
//  * the microphone,
//  * without per-process loopback: the whole playback device as one source.
// One worker thread polls the clients every 10 ms, aligns their QPC-stamped packets on the session
// timeline (AudioTimelineMixer), mixes, and feeds one AAC encoder for the mix plus one per track
// (separate tracks for the clip editor). An app gets its track when it first makes a sound, so a
// clip only holds tracks for apps that played. Handles device invalidation and default-device changes.

#include "core/AppVolume.h"
#include "core/Util.h"
#include "encode/AudioEncoder.h"
#include "media/AudioMixer.h"
#include "session/SessionClock.h"

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace lc {

// One recorded audio source. Every source becomes its own track in a clip (so the editor can mute
// or rebalance it), and the mix of all sources is the clip's main track.
enum class AudioSourceKind : uint8_t {
    Game,        // per-process loopback of the game's process tree (needs Windows build 20348+)
    OtherApps,   // every app except the game in one track (process loopback, exclude mode); without
                 // process loopback support: the whole default playback device
    System,      // every app except LiteClip itself in one track (or the whole playback device)
    Microphone,
};

struct AudioSourceSpec {
    AudioSourceKind kind = AudioSourceKind::Game;
    std::wstring name;  // track name shown in the editor: "Game", "Other apps", "System audio", "Microphone"
};

struct AudioCaptureConfig {
    std::vector<AudioSourceSpec> sources;  // track order; empty = no audio
    DWORD processId = 0;                   // the game (Game and OtherApps sources; never recorded as an app)
    std::wstring microphoneId;             // empty: default capture device
    // Record every other app that plays sound on its own track (needs per-process loopback).
    bool recordApps = false;
    std::vector<AppVolume> appVolumes;     // each app's level in the mix (its own track stays at 100%)
    // Called on the audio thread when an app's track is created, before its first packet.
    // track: packet track number (1 + source track index).
    std::function<void(size_t track, const std::wstring& name, const std::vector<uint8_t>& asc)> onTrackAdded;
    // Tests: generated audio instead of devices, called for every source: index i < sources.size()
    // for sources[i], sources.size() + j for syntheticApps[j] (apps "discovered" at start).
    std::function<void(size_t source, int64_t frame, float* out, size_t frames)> synthetic;
    struct SyntheticApp {
        std::wstring key, name;
    };
    std::vector<SyntheticApp> syntheticApps;
};

// Bitrates: the mix keeps the full quality; per-source tracks are for editing.
constexpr uint32_t kMixBitrate = 192000;
constexpr uint32_t kSourceTrackBitrate = 128000;

struct AudioCaptureStats {
    bool gameSourceActive = false;
    bool micActive = false;
    uint32_t appsCapturing = 0;  // app clients open right now
    uint32_t appTracks = 0;      // app tracks created so far
    uint64_t framesMixed = 0;
    uint64_t packetsEncoded = 0;
    uint64_t framesPadded = 0;
    uint64_t framesDropped = 0;
    uint32_t restarts = 0;
};

class AudioCapture {
public:
    // track 0 = the mix, track 1 + i = cfg.sources[i], then app tracks in the order they appear.
    using PacketFn = std::function<void(size_t track, const uint8_t* data, size_t size, int64_t pts, int64_t duration)>;
    // Called from the audio thread for non-fatal problems the user should know about.
    using NoticeFn = std::function<void(const std::wstring&)>;

    AudioCapture();
    ~AudioCapture();
    AudioCapture(const AudioCapture&) = delete;
    AudioCapture& operator=(const AudioCapture&) = delete;

    // Opens the sources and the encoder; the thread starts immediately (sources run while not paused).
    Status Start(const AudioCaptureConfig& cfg, std::shared_ptr<SessionClock> clock, PacketFn packets, NoticeFn notice);
    void Pause();   // stops every audio client immediately; nothing is acquired while paused
    void Resume();
    void Stop();
    // Changes the apps' levels in the mix from now on (settings changed while recording).
    void SetAppVolumes(std::vector<AppVolume> volumes);

    // AAC configuration of a track (0 = the mix), available after Start.
    std::vector<uint8_t> AudioSpecificConfig(size_t track = 0) const;
    size_t TrackCount() const;
    AudioCaptureStats Stats() const;
    static constexpr uint32_t kSampleRate = 48000;
    static constexpr uint32_t kChannels = 2;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace lc
