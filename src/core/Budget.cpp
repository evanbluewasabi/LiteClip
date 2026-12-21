#include "core/Budget.h"

#include <algorithm>
#include <cstdio>

namespace lc {

Size2 PresetSize(ResolutionPreset p) {
    switch (p) {
        case ResolutionPreset::P480: return {854, 480};
        case ResolutionPreset::P720: return {1280, 720};
        case ResolutionPreset::P1080: return {1920, 1080};
        case ResolutionPreset::P1440: return {2560, 1440};
        case ResolutionPreset::P2160: return {3840, 2160};
    }
    return {1920, 1080};
}

const wchar_t* PresetLabel(ResolutionPreset p) {
    switch (p) {
        case ResolutionPreset::P480: return L"480p (854 \u00D7 480)";
        case ResolutionPreset::P720: return L"720p (1280 \u00D7 720)";
        case ResolutionPreset::P1080: return L"1080p (1920 \u00D7 1080)";
        case ResolutionPreset::P1440: return L"1440p (2560 \u00D7 1440)";
        case ResolutionPreset::P2160: return L"4K UHD (3840 \u00D7 2160)";
    }
    return L"";
}

const char* PresetKey(ResolutionPreset p) {
    switch (p) {
        case ResolutionPreset::P480: return "480p";
        case ResolutionPreset::P720: return "720p";
        case ResolutionPreset::P1080: return "1080p";
        case ResolutionPreset::P1440: return "1440p";
        case ResolutionPreset::P2160: return "2160p";
    }
    return "1080p";
}

bool PresetFromKey(const std::string& key, ResolutionPreset* out) {
    for (auto p : {ResolutionPreset::P480, ResolutionPreset::P720, ResolutionPreset::P1080, ResolutionPreset::P1440,
                   ResolutionPreset::P2160}) {
        if (key == PresetKey(p)) { *out = p; return true; }
    }
    if (key == "4k" || key == "4K") { *out = ResolutionPreset::P2160; return true; }
    return false;
}

uint32_t DefaultVideoBitrateKbps(ResolutionPreset p, uint32_t fps) {
    uint32_t at60 = 15000;
    switch (p) {
        case ResolutionPreset::P480: at60 = 4000; break;
        case ResolutionPreset::P720: at60 = 8000; break;
        case ResolutionPreset::P1080: at60 = 15000; break;
        case ResolutionPreset::P1440: at60 = 25000; break;
        case ResolutionPreset::P2160: at60 = 50000; break;
    }
    if (fps <= 30) return (at60 * 2 / 3 + 500) / 1000 * 1000;  // round to whole Mbps
    return at60;
}

BufferPlan PlanBuffer(const BufferRequest& r) {
    BufferPlan plan;
    const uint64_t span = static_cast<uint64_t>(r.replaySeconds) + kGopSeconds + 1;
    const uint64_t bitsPerSecond = (static_cast<uint64_t>(r.videoKbps) + r.audioKbps) * 1000ull;
    const uint64_t raw = bitsPerSecond * span / 8;
    plan.ringBytes = std::max<uint64_t>(raw + raw / 4, 4ull * 1024 * 1024);
    plan.ringBytes = (plan.ringBytes + 65535) & ~65535ull;  // 64 KiB granularity

    const uint64_t audioPacketsPerSecond = r.audioKbps ? (48000 + 1023) / 1024 * std::max<uint32_t>(r.audioTracks, 1) : 0;
    const uint64_t packets = (static_cast<uint64_t>(r.fps) + audioPacketsPerSecond) * span;
    plan.maxPackets = static_cast<uint32_t>(std::min<uint64_t>(packets + packets / 4 + 64, UINT32_MAX));

    // Non-buffer process memory: UI, Media Foundation, driver-side encoder allocations (grow with
    // resolution), audio pipeline and the exporter's write buffer. 1080p/1440p/2160p are the private
    // bytes measured by bench_memory on the reference machine minus the ring (138 / 160 / 248 MB, see
    // docs/bench/memory.txt) plus about 20% margin; 480p and 720p are extrapolated from 1080p.
    // Index entries are small (32 bytes each).
    uint64_t overheadMb = 165;
    switch (r.resolution) {
        case ResolutionPreset::P480: overheadMb = 130; break;
        case ResolutionPreset::P720: overheadMb = 145; break;
        case ResolutionPreset::P1080: overheadMb = 165; break;
        case ResolutionPreset::P1440: overheadMb = 190; break;
        case ResolutionPreset::P2160: overheadMb = 300; break;
    }
    plan.overheadBytes = overheadMb * 1024 * 1024 + static_cast<uint64_t>(plan.maxPackets) * 32;
    plan.estimatedRamBytes = plan.overheadBytes + (r.diskBacked ? 0 : plan.ringBytes);
    plan.fitsInMemory = plan.overheadBytes + plan.ringBytes <= kMemoryBudgetBytes;
    return plan;
}

bool ValidateBufferPlan(const BufferRequest& r, const BufferPlan& plan, uint64_t availablePhysBytes,
                        uint64_t availableDiskBytes, std::wstring* reason) {
    auto mb = [](uint64_t b) { return static_cast<unsigned long long>((b + 1024 * 1024 - 1) / (1024 * 1024)); };
    wchar_t buf[512];
    auto gb = [](uint64_t b) { return static_cast<double>(b) / (1024.0 * 1024 * 1024); };
    if (r.replaySeconds < kMinReplaySeconds) {
        swprintf_s(buf, L"The replay length must be at least %u second.", kMinReplaySeconds);
        if (reason) *reason = buf;
        return false;
    }
    if (r.diskBacked) {
        // The packet index stays in RAM (32 bytes per packet), so even a disk buffer has a RAM cost
        // that grows with the replay length: about 15 MB per replay hour at 60 FPS.
        if (plan.overheadBytes > kMemoryBudgetBytes) {
            swprintf_s(buf, L"A replay this long needs about %llu MB of RAM just to index the disk buffer, above "
                            L"LiteClip's %llu MB budget. Lower the replay length.",
                       mb(plan.overheadBytes), mb(kMemoryBudgetBytes));
            if (reason) *reason = buf;
            return false;
        }
        if (availableDiskBytes != 0 && plan.ringBytes + kDiskReserveBytes > availableDiskBytes) {
            swprintf_s(buf, L"Not enough disk space: the disk buffer needs %.1f GB and %.0f GB must stay free, but "
                            L"only %.1f GB is free. Free up space, or lower the replay length or bitrate.",
                       gb(plan.ringBytes), gb(kDiskReserveBytes), gb(availableDiskBytes));
            if (reason) *reason = buf;
            return false;
        }
        return true;
    }
    if (!plan.fitsInMemory) {
        swprintf_s(buf,
                   L"This configuration needs about %llu MB of RAM for the replay buffer, above LiteClip's %llu MB "
                   L"budget. Lower the duration, resolution or bitrate, or enable the disk-backed buffer.",
                   mb(plan.ringBytes + plan.overheadBytes), mb(kMemoryBudgetBytes));
        if (reason) *reason = buf;
        return false;
    }
    // Keep at least 512 MB of physical memory free for the game and the system.
    if (availablePhysBytes != 0 && plan.ringBytes + 512ull * 1024 * 1024 > availablePhysBytes) {
        swprintf_s(buf, L"Not enough free memory: the replay buffer needs %llu MB but only %llu MB is available. "
                        L"Close other programs, lower the duration, or enable the disk-backed buffer.",
                   mb(plan.ringBytes), mb(availablePhysBytes));
        if (reason) *reason = buf;
        return false;
    }
    return true;
}

}  // namespace lc
