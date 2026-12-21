#pragma once
// Timestamp conversions and small audio-codec helpers (pure functions).

#include <cstdint>
#include <vector>

namespace lc {

// Converts 100 ns units to a timescale with round-to-nearest, overflow-safe for multi-day values.
int64_t RescaleTicks(int64_t ticks100ns, uint32_t timescale);
// Converts timescale units back to 100 ns.
int64_t TicksFromTimescale(int64_t units, uint32_t timescale);

// Presentation time of frame `index` at a constant frame rate, in 100 ns (exact rational
// arithmetic, no accumulated drift).
int64_t FrameTime(int64_t index, uint32_t fps);

// MPEG-4 AudioSpecificConfig for AAC-LC (2 bytes). Returns empty for unsupported sample rates.
std::vector<uint8_t> BuildAacLcAudioSpecificConfig(uint32_t sampleRate, uint32_t channels);

constexpr uint32_t kAacFrameSamples = 1024;

}  // namespace lc
