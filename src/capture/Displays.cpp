#include "capture/Displays.h"

#include "core/Util.h"

namespace lc {
namespace {

std::wstring FriendlyNameFor(const std::wstring& gdiDevice) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return {};
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) !=
        ERROR_SUCCESS)
        return {};
    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        source.header.size = sizeof(source);
        source.header.adapterId = paths[i].sourceInfo.adapterId;
        source.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS) continue;
        if (!IEquals(source.viewGdiDeviceName, gdiDevice)) continue;
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
        target.header.size = sizeof(target);
        target.header.adapterId = paths[i].targetInfo.adapterId;
        target.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&target.header) == ERROR_SUCCESS) return target.monitorFriendlyDeviceName;
    }
    return {};
}

BOOL CALLBACK EnumProc(HMONITOR m, HDC, LPRECT, LPARAM param) {
    auto* list = reinterpret_cast<std::vector<DisplayInfo>*>(param);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(m, &mi)) return TRUE;
    DisplayInfo d;
    d.monitor = m;
    d.device = mi.szDevice;
    d.bounds = mi.rcMonitor;
    d.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    d.friendlyName = FriendlyNameFor(d.device);
    list->push_back(std::move(d));
    return TRUE;
}

}  // namespace

std::wstring DisplayInfo::Label(size_t index) const {
    wchar_t buf[256];
    const std::wstring name = friendlyName.empty() ? std::wstring(L"Display") : friendlyName;
    swprintf_s(buf, L"Display %zu: %s (%ld \u00D7 %ld%s)", index + 1, name.c_str(), bounds.right - bounds.left,
               bounds.bottom - bounds.top, primary ? L", primary" : L"");
    return buf;
}

std::vector<DisplayInfo> EnumerateDisplays() {
    std::vector<DisplayInfo> list;
    EnumDisplayMonitors(nullptr, nullptr, EnumProc, reinterpret_cast<LPARAM>(&list));
    return list;
}

bool FindDisplay(const std::wstring& device, bool allowFallback, DisplayInfo* out) {
    const auto list = EnumerateDisplays();
    for (const auto& d : list)
        if (!device.empty() && IEquals(d.device, device)) { *out = d; return true; }
    if (!allowFallback) return false;
    for (const auto& d : list)
        if (d.primary) { *out = d; return true; }
    if (!list.empty()) { *out = list.front(); return true; }
    return false;
}

}  // namespace lc
