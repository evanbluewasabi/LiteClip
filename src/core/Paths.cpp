#include "core/Paths.h"

#include "core/Util.h"

#include <knownfolders.h>
#include <shlobj.h>

namespace lc {
namespace {

std::wstring& Override() {
    static std::wstring dir;
    return dir;
}

std::wstring KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &p)) && p) out = p;
    CoTaskMemFree(p);
    return out;
}

}  // namespace

void SetDataDirectoryOverride(const std::wstring& dir) { Override() = dir; }

std::wstring DataDirectory() {
    std::wstring dir = Override();
    if (dir.empty()) {
        std::wstring base = KnownFolder(FOLDERID_LocalAppData);
        if (base.empty()) {
            wchar_t buf[MAX_PATH];
            const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
            base = (n > 0 && n < MAX_PATH) ? std::wstring(buf, n) : L".";
        }
        dir = base + L"\\LiteClip";
    }
    EnsureDirectory(dir);
    return dir;
}

std::wstring LogDirectory() {
    const std::wstring d = DataDirectory() + L"\\logs";
    EnsureDirectory(d);
    return d;
}

std::wstring BufferDirectory() {
    const std::wstring d = DataDirectory() + L"\\buffer";
    EnsureDirectory(d);
    return d;
}

std::wstring ConfigPath() { return DataDirectory() + L"\\config.json"; }

std::wstring DefaultClipsDirectory() {
    std::wstring videos = KnownFolder(FOLDERID_Videos);
    if (videos.empty()) {
        const std::wstring profile = KnownFolder(FOLDERID_Profile);
        videos = profile.empty() ? L"C:\\" : profile + L"\\Videos";
    }
    return videos + L"\\Clips";
}

std::wstring ExecutablePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (n == 0) return {};
        if (n < buf.size()) { buf.resize(n); return buf; }
        if (buf.size() > 32768) return {};
        buf.resize(buf.size() * 2);
    }
}

bool DirectoryExists(const std::wstring& dir) {
    const DWORD a = GetFileAttributesW(dir.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool FileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool EnsureDirectory(const std::wstring& dir) {
    if (dir.empty()) { SetLastError(ERROR_INVALID_NAME); return false; }
    if (DirectoryExists(dir)) return true;
    const int r = SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    if (r == ERROR_SUCCESS || r == ERROR_ALREADY_EXISTS || r == ERROR_FILE_EXISTS) return DirectoryExists(dir);
    SetLastError(static_cast<DWORD>(r));
    return false;
}

}  // namespace lc
