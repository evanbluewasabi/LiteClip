#pragma once
// Monitor enumeration for desktop capture.

#include <windows.h>

#include <string>
#include <vector>

namespace lc {

struct DisplayInfo {
    HMONITOR monitor = nullptr;
    std::wstring device;        // "\\.\DISPLAY1" (stable key stored in the config)
    std::wstring friendlyName;  // "DELL U2720Q" when available
    RECT bounds{};              // desktop coordinates, physical pixels
    bool primary = false;
    std::wstring Label(size_t index) const;  // "Display 1: DELL U2720Q (3840 × 2160, primary)"
};

std::vector<DisplayInfo> EnumerateDisplays();
// Finds the display with the given device name; falls back to the primary display when
// allowFallback is set. Returns false if nothing suitable exists.
bool FindDisplay(const std::wstring& device, bool allowFallback, DisplayInfo* out);

}  // namespace lc
