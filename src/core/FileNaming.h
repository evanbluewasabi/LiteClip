#pragma once
// Clip file naming: <Base>_YYYY-MM-DD_HH-MM-SS.mp4 with filesystem-safe sanitizing.

#include <windows.h>

#include <functional>
#include <string>

namespace lc {

// Replaces characters invalid in Windows file names (<>:"/\|?* and control characters), collapses
// whitespace runs to '_', trims dots/spaces, avoids reserved device names (CON, NUL, COM1...) and
// limits the length to 64 characters. Returns fallback if nothing usable remains.
std::wstring SanitizeFileComponent(const std::wstring& name, const std::wstring& fallback = L"Clip");

// "Roblox_2026-12-20_14-03-09.mp4" for the given local time.
std::wstring BuildClipFileName(const std::wstring& baseName, const SYSTEMTIME& localTime);

// Picks a name in directory that does not exist yet: name.mp4, name (2).mp4, ... name (999).mp4.
// exists() is injectable for tests. Returns an empty string if every candidate is taken.
std::wstring UniqueClipPath(const std::wstring& directory, const std::wstring& fileName,
                            const std::function<bool(const std::wstring&)>& exists);

// Temporary name used while a clip is written; finalized with an atomic rename.
std::wstring PartialPathFor(const std::wstring& finalPath);
constexpr const wchar_t* kPartialSuffix = L".liteclip-partial";

}  // namespace lc
