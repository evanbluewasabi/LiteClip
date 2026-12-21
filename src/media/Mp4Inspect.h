#pragma once
// Structural MP4 validator used after every export (and by the tests). Reads box headers and the
// moov box only, then checks that the sample tables are self-consistent and every chunk lies
// inside the mdat payload.

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace lc::mp4 {

struct InspectTrack {
    std::string handler;      // "vide" / "soun"
    std::string name;         // hdlr name (UTF-8)
    uint32_t trackId = 0;
    bool enabled = true;      // tkhd track_enabled
    std::string codec;        // "avc1" / "mp4a"
    uint32_t timescale = 0;
    uint64_t mediaDuration = 0;
    uint32_t sampleCount = 0;
    uint32_t syncSampleCount = 0;  // == sampleCount when there is no stss
    bool firstSampleIsSync = false;
    uint64_t sttsTotal = 0;
    uint32_t chunkCount = 0;
    uint32_t width = 0, height = 0;
    uint32_t sampleRate = 0, channels = 0;
    int64_t editMediaTime = 0;        // media_time of the first non-empty edit
    uint64_t editLeadingEmpty = 0;    // movie-timescale duration of a leading empty edit
    uint32_t editCount = 0;
    std::vector<uint32_t> sampleSizes;
    std::vector<uint64_t> sampleOffsets;  // file offset of each sample
    std::vector<uint32_t> sampleDeltas;   // duration of each sample (track timescale)
};

struct InspectResult {
    bool ok = false;
    std::string error;
    uint32_t movieTimescale = 0;
    uint64_t movieDuration = 0;
    bool moovBeforeMdat = false;
    uint64_t fileSize = 0;
    std::vector<InspectTrack> tracks;
};

using ReadAtFn = std::function<bool(uint64_t offset, void* dst, size_t size)>;

InspectResult InspectMp4(uint64_t fileSize, const ReadAtFn& readAt);
InspectResult InspectMp4File(const std::wstring& path);
InspectResult InspectMp4Bytes(const std::vector<uint8_t>& bytes);

}  // namespace lc::mp4
