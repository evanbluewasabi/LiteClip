#pragma once
// Minimal ISO-BMFF (MP4) writer for one H.264 video track and any number of AAC tracks.
// Writes a "fast start" file: ftyp, moov (sample tables), then one mdat with ~0.5 s chunks
// interleaved by time. Payloads are pulled sample by sample from a callback, so a clip is never
// held in memory as a whole. Edit lists trim the pre-roll between the keyframe the clip must
// start on and the requested start time.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lc::mp4 {

struct Sample {
    uint32_t size = 0;
    uint32_t duration = 0;  // in the track timescale
    bool sync = false;      // keyframe (video); every AAC frame is a sync sample
};

struct Track {
    enum class Kind { Video, Audio } kind = Kind::Video;
    // Track name (hdlr), e.g. "Microphone". Disabled tracks are kept for editing but not played:
    // all audio tracks share one alternate group, so players pick the enabled one (the mix).
    std::string name;
    bool enabled = true;
    uint32_t timescale = 90000;
    std::vector<Sample> samples;
    // Presentation: the track shows from media time `editMediaTime` (track timescale; samples
    // before it are decoded but not shown). If `leadingEmptyMs` > 0 the track starts that much
    // after the movie start (empty edit).
    int64_t editMediaTime = 0;
    int64_t leadingEmptyMs = 0;

    // Video
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> avcConfig;  // AVCDecoderConfigurationRecord
    // Audio
    uint32_t sampleRate = 48000, channels = 2, avgBitrate = 192000;
    std::vector<uint8_t> audioSpecificConfig;
};

class ByteSink {
public:
    virtual ~ByteSink() = default;
    virtual bool Write(const void* data, size_t size) = 0;
};

// Fills buffer with the payload of track t, sample s (exactly Sample::size bytes).
using PayloadFn = std::function<bool(size_t track, size_t sample, std::vector<uint8_t>& buffer)>;

struct MuxResult {
    bool ok = false;
    std::string error;
    uint64_t fileSize = 0;
    uint64_t movieDurationMs = 0;
};

// creationTime: seconds since 1904-01-01 (MP4 epoch); 0 is allowed.
MuxResult WriteMp4(const std::vector<Track>& tracks, ByteSink& sink, const PayloadFn& payload, uint64_t creationTime = 0);

// Seconds since 1904-01-01 for the current UTC time.
uint64_t Mp4TimeNow();

}  // namespace lc::mp4
