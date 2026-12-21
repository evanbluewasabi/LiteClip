#pragma once
// AAC-LC encoding with the Windows AAC encoder MFT (16-bit PCM in, raw AAC frames out).

#include "core/Util.h"

#include <mftransform.h>

#include <functional>
#include <vector>

namespace lc {

class AacEncoder {
public:
    // One raw AAC frame (1024 samples), its presentation time and duration in 100 ns.
    using OutputFn = std::function<void(const uint8_t* data, size_t size, int64_t pts, int64_t duration)>;

    Status Initialize(uint32_t sampleRate, uint32_t channels, uint32_t bitrate, OutputFn out);
    // pcm: interleaved 16-bit samples; pts: timeline time of the first frame (100 ns).
    HRESULT Encode(const int16_t* pcm, size_t frames, int64_t pts);
    void Shutdown();

    std::vector<uint8_t> AudioSpecificConfig() const;
    uint32_t SampleRate() const { return rate_; }
    uint32_t Channels() const { return channels_; }
    uint32_t Bitrate() const { return bitrate_; }

private:
    HRESULT DrainOutputs();

    ComPtr<IMFTransform> mft_;
    OutputFn out_;
    uint32_t rate_ = 48000, channels_ = 2, bitrate_ = 192000;
    DWORD outSize_ = 0;
    int64_t firstPts_ = -1;
    uint64_t framesOut_ = 0;  // AAC frames emitted (timestamps derived from the input timeline)
};

}  // namespace lc
