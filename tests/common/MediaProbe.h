#pragma once
// Decodes a media file with the Media Foundation Source Reader (the same decoders Windows apps
// use) and extracts what the tests verify: track formats, frame count and timestamps, per-frame
// colors at sample points, flash onsets (bright frames) and beep onsets (audio bursts).

#include <windows.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace lctest {

struct SamplePoint {
    double fx, fy;  // fraction of width/height
};

struct ProbeOptions {
    bool decodeVideo = true;
    bool decodeAudio = true;
    std::vector<SamplePoint> samplePoints = {{0.5, 0.5}};  // average 5x5 block colors recorded per frame
    uint32_t maxFramesWithColors = 100000;
};

struct ProbeResult {
    bool ok = false;
    std::wstring error;
    int64_t durationHns = 0;  // MF_PD_DURATION

    bool hasVideo = false;
    uint32_t width = 0, height = 0;            // visible picture (display aperture)
    uint32_t codedWidth = 0, codedHeight = 0;  // decoder output buffer size
    double frameRate = 0;
    std::vector<int64_t> videoTimestamps;                     // decoded presentation times (100 ns)
    std::vector<std::vector<std::array<uint8_t, 3>>> colors;  // [frame][point] = RGB

    bool hasAudio = false;
    uint32_t sampleRate = 0, channels = 0;
    uint64_t audioFrames = 0;
    int64_t firstAudioTs = -1;
    std::vector<float> envelope;  // RMS per 1 ms, index 0 = firstAudioTs
    uint32_t decodeErrors = 0;
};

ProbeResult ProbeMedia(const std::wstring& path, const ProbeOptions& opts = {});

// Times (100 ns) where the probed color at point `point` turns bright (luma > threshold after
// being dark).
std::vector<int64_t> FlashOnsets(const ProbeResult& r, size_t point = 0, int threshold = 180);
// Times (100 ns) where the audio envelope rises above `threshold` after at least 100 ms below.
std::vector<int64_t> BeepOnsets(const ProbeResult& r, float threshold = 0.1f);

}  // namespace lctest
