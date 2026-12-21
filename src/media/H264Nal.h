#pragma once
// H.264 Annex B <-> AVCC helpers and small bitstream utilities (pure functions).

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace lc::h264 {

enum NalType : uint8_t {
    kNalSlice = 1,
    kNalIdr = 5,
    kNalSei = 6,
    kNalSps = 7,
    kNalPps = 8,
    kNalAud = 9,
};

inline uint8_t NalTypeOf(uint8_t header) { return header & 0x1F; }

// Splits an Annex B byte stream into NAL units (start codes removed). Accepts 3- and 4-byte
// start codes; trailing zero bytes before a start code are trimmed per the spec.
std::vector<std::span<const uint8_t>> SplitAnnexB(std::span<const uint8_t> data);

struct AccessUnit {
    std::vector<uint8_t> avcc;  // 4-byte big-endian length-prefixed NAL units for the MP4 sample
    bool keyframe = false;      // contains an IDR slice
    std::vector<uint8_t> sps;   // last SPS seen in this unit (empty if none)
    std::vector<uint8_t> pps;   // last PPS seen in this unit (empty if none)
};

// Converts one Annex B access unit to an MP4 sample: parameter sets and access-unit delimiters are
// moved out (MP4 'avc1' keeps SPS/PPS in the avcC box), everything else is length-prefixed.
// Returns false if no NAL unit was found.
bool AnnexBToAvcc(std::span<const uint8_t> annexB, AccessUnit* out);

// Builds the AVCDecoderConfigurationRecord (avcC payload) from one SPS and one PPS. Returns an
// empty vector if the SPS is too short.
std::vector<uint8_t> BuildAvcDecoderConfig(std::span<const uint8_t> sps, std::span<const uint8_t> pps);

// Parses width/height from an SPS (handles frame cropping and the High-profile chroma fields).
bool ParseSpsDimensions(std::span<const uint8_t> sps, uint32_t* width, uint32_t* height);

}  // namespace lc::h264
