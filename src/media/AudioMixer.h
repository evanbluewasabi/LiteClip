#pragma once
// Aligns several audio sources (game/system loopback, microphone) on the session timeline and
// mixes them into one stereo float stream. Pure logic; the WASAPI side lives in AudioCapture.
//
// Every source pushes interleaved float frames tagged with the timeline frame they belong to
// (derived from the WASAPI QPC timestamp). Small timestamp jitter (<= tolerance) is absorbed;
// larger gaps (silence: loopback delivers nothing while nothing plays) are filled with zeros and
// late/overlapping frames are dropped, so the mix stays locked to the clock that video uses.

#include <cstdint>
#include <vector>

namespace lc {

struct MixerSourceStats {
    uint64_t framesPushed = 0;
    uint64_t framesPadded = 0;   // silence inserted for gaps
    uint64_t framesDropped = 0;  // overlapping or too-late frames discarded
};

class AudioTimelineMixer {
public:
    AudioTimelineMixer(uint32_t sampleRate, uint32_t channels, size_t sources, uint32_t maxBufferedMs = 2000);

    // Starts (or restarts) the output timeline at `frame`. Clears all source data.
    void Reset(int64_t frame);
    void Push(size_t source, int64_t frame, const float* interleaved, size_t frames);
    // Sources can be added while running (an app starts playing); a new source starts at the
    // current output position. ClearSource empties one so its slot can be reused.
    size_t AddSource();
    void ClearSource(size_t source);
    size_t SourceCount() const { return sources_.size(); }
    // Produces the mix for [Position(), until). Returns the number of frames written to out
    // (resized to frames * channels). Sources without data for part of the range contribute silence.
    // perSource (optional): also receives each source's own frames for the same range (resized to
    // the source count; each entry frames * channels, silence where the source had no data).
    size_t Pull(int64_t until, std::vector<float>& out, std::vector<std::vector<float>>* perSource = nullptr);
    int64_t Position() const { return outPos_; }
    const MixerSourceStats& Stats(size_t source) const { return sources_[source].stats; }
    uint32_t ToleranceFrames() const { return tolerance_; }

private:
    struct Source {
        std::vector<float> ring;  // interleaved, capacity frames * channels
        size_t head = 0;          // index (frames) of the first stored frame in ring
        size_t count = 0;         // frames stored; they cover [outPos_, outPos_ + count)
        int64_t writePos = 0;     // timeline frame just after the stored data
        MixerSourceStats stats;
    };
    void Append(Source& s, const float* data, size_t frames);
    void AppendSilence(Source& s, size_t frames);

    uint32_t rate_, channels_;
    size_t capacityFrames_;
    uint32_t tolerance_;
    int64_t outPos_ = 0;
    std::vector<Source> sources_;
};

// Interleaved float [-1, 1] to 16-bit PCM with clamping.
void FloatToPcm16(const float* in, int16_t* out, size_t samples);

}  // namespace lc
