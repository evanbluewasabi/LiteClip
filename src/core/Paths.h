#pragma once
// Well-known locations. All application state is per-user and local.

#include <string>

namespace lc {

// Overrides the data directory (tests / portable use via --config-dir). Must be called before
// any other function here.
void SetDataDirectoryOverride(const std::wstring& dir);

std::wstring DataDirectory();     // %LOCALAPPDATA%\LiteClip (created on demand)
std::wstring LogDirectory();      // <data>\logs
std::wstring BufferDirectory();   // <data>\buffer (disk-backed replay buffer temp files)
std::wstring ConfigPath();        // <data>\config.json
std::wstring DefaultClipsDirectory();  // Videos known folder (default %USERPROFILE%\Videos) + \Clips
std::wstring ExecutablePath();

// Creates the directory and any missing parents. Returns false with GetLastError() set on failure.
bool EnsureDirectory(const std::wstring& dir);
bool DirectoryExists(const std::wstring& dir);
bool FileExists(const std::wstring& path);

}  // namespace lc
