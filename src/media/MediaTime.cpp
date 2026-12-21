#include "media/MediaTime.h"

namespace lc {

int64_t RescaleTicks(int64_t ticks, uint32_t timescale) {
    const int64_t den = 10'000'000;
    const int64_t whole = ticks / den;
    int64_t rem = ticks % den;
    // rem * timescale fits easily: |rem| < 1e7, timescale < 2^32.
    int64_t frac = rem * static_cast<int64_t>(timescale);
    const int64_t half = den / 2;
    frac = frac >= 0 ? (frac + half) / den : -((-frac + half) / den);
    return whole * timescale + frac;
}

int64_t TicksFromTimescale(int64_t units, uint32_t timescale) {
    if (timescale == 0) return 0;
    const int64_t whole = units / timescale;
    const int64_t rem = units % timescale;
    int64_t frac = rem * 10'000'000;
    const int64_t half = timescale / 2;
    frac = frac >= 0 ? (frac + half) / timescale : -((-frac + half) / timescale);
    return whole * 10'000'000 + frac;
}

int64_t FrameTime(int64_t index, uint32_t fps) {
    if (fps == 0) return 0;
    const int64_t whole = index / fps;
    const int64_t rem = index % fps;
    return whole * 10'000'000 + (rem * 10'000'000) / fps;
}

std::vector<uint8_t> BuildAacLcAudioSpecificConfig(uint32_t sampleRate, uint32_t channels) {
    static const uint32_t kRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    int index = -1;
    for (int i = 0; i < 13; ++i)
        if (kRates[i] == sampleRate) { index = i; break; }
    if (index < 0 || channels == 0 || channels > 7) return {};
    const uint32_t objectType = 2;  // AAC LC
    // 5 bits object type | 4 bits frequency index | 4 bits channel config | 3 bits GASpecificConfig (0)
    const uint16_t v = static_cast<uint16_t>((objectType << 11) | (static_cast<uint32_t>(index) << 7) | (channels << 3));
    return {static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v & 0xFF)};
}

}  // namespace lc
