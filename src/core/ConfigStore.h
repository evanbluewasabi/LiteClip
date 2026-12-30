#pragma once
// Loads and atomically saves config.json.

#include "core/Config.h"

#include <string>
#include <vector>

namespace lc {

struct ConfigLoadResult {
    Config config;
    bool fileExisted = false;
    bool corrupted = false;          // invalid JSON: defaults restored, original backed up (see backupPath)
    bool unreadable = false;         // could not be opened or read (e.g. locked): defaults used, file left untouched
    bool newerVersion = false;       // written by a newer LiteClip: defaults used, file left untouched
    std::wstring backupPath;         // where a corrupted file was moved; empty if that failed (it is still in place)
    std::vector<std::wstring> notes; // validation warnings and migration notes

    // False when the user's settings are still in the file: saving would destroy them.
    bool SafeToSave() const { return !newerVersion && !unreadable && !(corrupted && backupPath.empty()); }
};

ConfigLoadResult LoadConfig(const std::wstring& path);

// Writes path.tmp, flushes it to disk, then atomically replaces path. Never leaves a
// half-written config.json behind.
bool SaveConfig(const std::wstring& path, const Config& c, std::wstring* error = nullptr);

// Low-level helpers shared with tests.
bool ReadWholeFile(const std::wstring& path, std::string* out, size_t maxBytes, DWORD* error = nullptr);
bool WriteFileAtomic(const std::wstring& path, const std::string& data, DWORD* error = nullptr);

}  // namespace lc
