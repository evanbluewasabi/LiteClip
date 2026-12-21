#include "core/FileNaming.h"

#include "core/Util.h"

namespace lc {
namespace {

bool IsReservedDeviceName(const std::wstring& n) {
    static const wchar_t* kReserved[] = {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4",
                                         L"COM5", L"COM6", L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2", L"LPT3",
                                         L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9"};
    for (const wchar_t* r : kReserved)
        if (IEquals(n, r)) return true;
    return false;
}

}  // namespace

std::wstring SanitizeFileComponent(const std::wstring& name, const std::wstring& fallback) {
    std::wstring out;
    out.reserve(name.size());
    bool lastUnderscore = false;
    for (wchar_t c : name) {
        const bool invalid = c < 0x20 || c == 0x7F || wcschr(L"<>:\"/\\|?*", c) != nullptr;
        const bool space = c == L' ' || c == L'\t' || c == 0x00A0;
        if (invalid || space) {
            if (!lastUnderscore && !out.empty()) out.push_back(L'_');
            lastUnderscore = true;
            continue;
        }
        // Drop unpaired surrogates so the name is valid UTF-16.
        if (c >= 0xD800 && c <= 0xDFFF) continue;
        out.push_back(c);
        lastUnderscore = (c == L'_');
    }
    // Trim leading/trailing underscores, dots and spaces (Windows strips trailing dots/spaces).
    while (!out.empty() && (out.back() == L'_' || out.back() == L'.' || out.back() == L' ')) out.pop_back();
    size_t b = 0;
    while (b < out.size() && (out[b] == L'_' || out[b] == L'.' || out[b] == L' ')) ++b;
    out.erase(0, b);
    if (out.size() > 64) {
        out.resize(64);
        while (!out.empty() && (out.back() == L'_' || out.back() == L'.' || out.back() == L' ')) out.pop_back();
    }
    if (out.empty()) return fallback;
    // "CON.txt" is also reserved: compare the part before the first dot.
    const std::wstring stem = out.substr(0, out.find(L'.'));
    if (IsReservedDeviceName(stem)) out = L"_" + out;
    return out;
}

std::wstring BuildClipFileName(const std::wstring& baseName, const SYSTEMTIME& t) {
    wchar_t stamp[32];
    swprintf_s(stamp, L"%04u-%02u-%02u_%02u-%02u-%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    return SanitizeFileComponent(baseName) + L"_" + stamp + L".mp4";
}

std::wstring UniqueClipPath(const std::wstring& directory, const std::wstring& fileName,
                            const std::function<bool(const std::wstring&)>& exists) {
    std::wstring dir = directory;
    while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
    const std::wstring stem = StemOf(fileName);
    std::wstring ext = fileName.substr(stem.size());
    for (int i = 1; i <= 999; ++i) {
        const std::wstring candidate =
            dir + L"\\" + (i == 1 ? stem : stem + L" (" + std::to_wstring(i) + L")") + ext;
        if (!exists(candidate) && !exists(PartialPathFor(candidate))) return candidate;
    }
    return {};
}

std::wstring PartialPathFor(const std::wstring& finalPath) { return finalPath + kPartialSuffix; }

}  // namespace lc
