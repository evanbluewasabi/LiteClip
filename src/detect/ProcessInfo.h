#pragma once
// Read-only process/window queries for game detection. Uses PROCESS_QUERY_LIMITED_INFORMATION
// only: no memory access, no injection, works without administrator rights.

#include <windows.h>

#include <string>

namespace lc {

struct WindowProcess {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::wstring exePath;
    std::wstring windowClass;
    std::wstring windowTitle;
};

bool QueryWindowProcess(HWND hwnd, WindowProcess* out);
// A window WGC can sensibly capture as a game: visible, top-level, not minimized, not cloaked,
// not a tool window, at least 320x240. Fills reason when it is not.
bool IsCapturableGameWindow(HWND hwnd, std::wstring* reason);
// ProductName (or FileDescription) from the executable's version resource.
std::wstring ProductNameOf(const std::wstring& exePath);
bool PathExists(const std::wstring& path);

}  // namespace lc
