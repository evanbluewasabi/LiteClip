#include "resource/ResourceMonitor.h"

#include <windows.h>
#include <psapi.h>

namespace lc {

namespace {
uint64_t FileTimeU64(const FILETIME& f) { return (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime; }
}  // namespace

ResourceMonitor::ResourceMonitor() { lowMemory_ = CreateMemoryResourceNotification(LowMemoryResourceNotification); }

ResourceMonitor::~ResourceMonitor() {
    if (lowMemory_) CloseHandle(lowMemory_);
}

ProcessResources ResourceMonitor::Sample() {
    ProcessResources r;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        r.workingSetBytes = pmc.WorkingSetSize;
        r.peakWorkingSetBytes = pmc.PeakWorkingSetSize;
        r.privateBytes = pmc.PrivateUsage;
    }
    FILETIME create, exit, kernel, user, now;
    if (GetProcessTimes(GetCurrentProcess(), &create, &exit, &kernel, &user)) {
        GetSystemTimeAsFileTime(&now);
        const uint64_t cpu = FileTimeU64(kernel) + FileTimeU64(user);
        const uint64_t wall = FileTimeU64(now);
        if (lastWall_ != 0 && wall > lastWall_) {
            SYSTEM_INFO si;
            GetSystemInfo(&si);
            r.cpuPercent = 100.0 * static_cast<double>(cpu - lastCpu_) /
                           (static_cast<double>(wall - lastWall_) * si.dwNumberOfProcessors);
        }
        lastCpu_ = cpu;
        lastWall_ = wall;
    }
    return r;
}

bool ResourceMonitor::SystemMemoryLow() const {
    BOOL low = FALSE;
    return lowMemory_ && QueryMemoryResourceNotification(lowMemory_, &low) && low;
}

uint64_t ResourceMonitor::AvailablePhysicalMemory() {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    return GlobalMemoryStatusEx(&ms) ? ms.ullAvailPhys : 0;
}

uint64_t ResourceMonitor::AvailableDiskBytes(const std::wstring& directory) {
    ULARGE_INTEGER free{};
    return GetDiskFreeSpaceExW(directory.c_str(), &free, nullptr, nullptr) ? free.QuadPart : 0;
}

}  // namespace lc
