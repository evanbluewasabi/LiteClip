#pragma once
// A short sound effect (for example the "clip saved" sound): any file Media Foundation can decode
// (MP3, WAV, M4A/AAC, WMA, FLAC) is decoded once to 16-bit PCM, wrapped in an in-memory WAV and
// played asynchronously with PlaySound. LiteClip's own sounds are never recorded: per-app capture
// skips LiteClip's process.

#include "core/Util.h"

#include <cstdint>
#include <string>
#include <vector>

namespace lc::audio {

class SoundEffect {
public:
    static constexpr double kMaxSeconds = 10.0;             // longer sounds are cut here
    static constexpr uint64_t kMaxFileBytes = 32ull << 20;  // refuse bigger files

    SoundEffect() = default;
    ~SoundEffect();
    SoundEffect(const SoundEffect&) = delete;
    SoundEffect& operator=(const SoundEffect&) = delete;

    // Decodes the file (needs Media Foundation started on this thread's process). On failure the
    // previous sound is kept.
    Status Load(const std::wstring& path);
    void Unload();
    bool Loaded() const { return !wav_.empty(); }
    const std::wstring& Path() const { return path_; }
    double Seconds() const { return seconds_; }
    // The complete in-memory WAV file (RIFF header + PCM data).
    const std::vector<uint8_t>& Wav() const { return wav_; }

    // Starts playing (stops any LiteClip sound still playing). False when nothing is loaded.
    bool Play() const;
    static void StopAll();

private:
    std::wstring path_;
    std::vector<uint8_t> wav_;
    double seconds_ = 0;
};

// Decodes a sound file to an in-memory WAV, at most maxSeconds long.
Status DecodeSoundToWav(const std::wstring& path, double maxSeconds, std::vector<uint8_t>* wav, double* seconds);

}  // namespace lc::audio
