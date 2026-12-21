#include "core/Util.h"

#include <mfapi.h>

#include <algorithm>
#include <cwctype>

namespace lc {

std::wstring Utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    if (s.size() > static_cast<size_t>(INT_MAX)) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::string WideToUtf8(std::wstring_view s) {
    if (s.empty()) return {};
    if (s.size() > static_cast<size_t>(INT_MAX)) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring FormatWin32Error(DWORD err) {
    wchar_t* buf = nullptr;
    const DWORD n = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                   nullptr, err, 0, reinterpret_cast<wchar_t*>(&buf), 0, nullptr);
    std::wstring msg = (n && buf) ? std::wstring(buf, n) : std::wstring();
    if (buf) LocalFree(buf);
    while (!msg.empty() && (msg.back() == L'\n' || msg.back() == L'\r' || msg.back() == L' ' || msg.back() == L'.'))
        msg.pop_back();
    return msg;
}

std::wstring HrToString(HRESULT hr) {
    wchar_t code[16];
    swprintf_s(code, L"0x%08X", static_cast<unsigned>(hr));
    std::wstring text = FormatWin32Error(static_cast<DWORD>(hr));
    return text.empty() ? std::wstring(code) : std::wstring(code) + L" (" + text + L")";
}

std::wstring ToLower(std::wstring_view s) {
    std::wstring out(s);
    if (!out.empty())
        CharLowerBuffW(out.data(), static_cast<DWORD>(out.size()));
    return out;
}

bool IEquals(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    if (a.empty()) return true;
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool IEndsWith(std::wstring_view s, std::wstring_view suffix) {
    return s.size() >= suffix.size() && IEquals(s.substr(s.size() - suffix.size()), suffix);
}

bool IStartsWith(std::wstring_view s, std::wstring_view prefix) {
    return s.size() >= prefix.size() && IEquals(s.substr(0, prefix.size()), prefix);
}

bool IContains(std::wstring_view haystack, std::wstring_view needle) {
    if (needle.empty()) return true;
    const std::wstring h = ToLower(haystack), n = ToLower(needle);
    return h.find(n) != std::wstring::npos;
}

std::wstring Trim(std::wstring_view s) {
    size_t b = 0, e = s.size();
    while (b < e && std::iswspace(s[b])) ++b;
    while (e > b && std::iswspace(s[e - 1])) --e;
    return std::wstring(s.substr(b, e - b));
}

std::wstring FileNameOf(std::wstring_view path) {
    const size_t p = path.find_last_of(L"\\/");
    return std::wstring(p == std::wstring_view::npos ? path : path.substr(p + 1));
}

std::wstring DirectoryOf(std::wstring_view path) {
    const size_t p = path.find_last_of(L"\\/");
    return p == std::wstring_view::npos ? std::wstring() : std::wstring(path.substr(0, p));
}

std::wstring StemOf(std::wstring_view path) {
    std::wstring name = FileNameOf(path);
    const size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos && dot > 0) name.resize(dot);
    return name;
}

int64_t QpcFrequency() {
    static const int64_t freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f.QuadPart;
    }();
    return freq;
}

int64_t QpcTo100ns(int64_t ticks) {
    const int64_t f = QpcFrequency();
    // Split to avoid overflow for large tick values.
    const int64_t whole = ticks / f;
    const int64_t part = ticks % f;
    return whole * kTicksPerSecond + (part * kTicksPerSecond) / f;
}

int64_t QpcNow100ns() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return QpcTo100ns(c.QuadPart);
}

MfInit::MfInit() : hr_(MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET)) {}
MfInit::~MfInit() { if (SUCCEEDED(hr_)) MFShutdown(); }

void SetThreadName(const wchar_t* name) { SetThreadDescription(GetCurrentThread(), name); }

}  // namespace lc
