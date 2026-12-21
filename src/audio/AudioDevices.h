#pragma once
// Audio endpoint enumeration (microphone picker) and platform capability checks.

#include <string>
#include <vector>

namespace lc {

struct AudioDeviceInfo {
    std::wstring id;    // IMMDevice id
    std::wstring name;  // friendly name
    bool isDefault = false;
};

std::vector<AudioDeviceInfo> EnumerateMicrophones();

// Per-process loopback capture (AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK) requires Windows 10
// build 20348 or Windows 11. Windows 10 22H2 (19045) does not have it.
bool IsProcessLoopbackSupported();
// Documented version check (VerifyVersionInfo); requires the Windows 10 compatibility manifest.
bool IsWindowsBuildAtLeast(unsigned long build);

}  // namespace lc
