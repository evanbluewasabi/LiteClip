#pragma once
// Process resource measurements for the status display, diagnostics log and benchmarks.

#include <cstdint>
#include <string>

namespace lc {

struct ProcessResources {
    uint64_t workingSetBytes = 0;
    uint64_t privateBytes = 0;     // private commit (PagefileUsage / PrivateUsage)
    uint64_t peakWorkingSetBytes = 0;
    double cpuPercent = 0;         // of all logical processors since the previous sample
};

class ResourceMonitor {
public:
    ResourceMonitor();
    ~ResourceMonitor();
    ProcessResources Sample();
    // True when Windows reports low physical memory (CreateMemoryResourceNotification).
    bool SystemMemoryLow() const;
    static uint64_t AvailablePhysicalMemory();
    // Free bytes for the current user on the drive holding directory; 0 when unknown.
    static uint64_t AvailableDiskBytes(const std::wstring& directory);

private:
    void* lowMemory_ = nullptr;
    uint64_t lastCpu_ = 0;
    uint64_t lastWall_ = 0;
};

}  // namespace lc
