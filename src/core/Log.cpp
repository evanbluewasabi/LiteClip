#include "core/Log.h"

#include "core/Util.h"

#include <mutex>

namespace lc::log {
namespace {

struct LogState {
    std::mutex mutex;
    UniqueHandle file;
    std::wstring directory;
    std::wstring path;
    size_t maxBytes = 1024 * 1024;
    size_t written = 0;
};

LogState& State() {
    static LogState s;
    return s;
}

const wchar_t* LevelName(Level l) {
    switch (l) {
        case Level::Debug: return L"DEBUG";
        case Level::Info: return L"INFO ";
        case Level::Warn: return L"WARN ";
        case Level::Error: return L"ERROR";
    }
    return L"?";
}

void OpenLocked(LogState& s) {
    s.file.reset(CreateFileW(s.path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    s.written = 0;
    if (s.file.valid()) {
        LARGE_INTEGER size{};
        if (GetFileSizeEx(s.file.get(), &size)) s.written = static_cast<size_t>(size.QuadPart);
    }
}

void RotateLocked(LogState& s) {
    s.file.reset();
    const std::wstring old = s.directory + L"\\liteclip.1.log";
    MoveFileExW(s.path.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING);
    OpenLocked(s);
}

}  // namespace

void Init(const std::wstring& directory, size_t maxBytes) {
    LogState& s = State();
    std::lock_guard lock(s.mutex);
    CreateDirectoryW(directory.c_str(), nullptr);
    s.directory = directory;
    s.path = directory + L"\\liteclip.log";
    s.maxBytes = maxBytes < 64 * 1024 ? 64 * 1024 : maxBytes;
    OpenLocked(s);
}

void Shutdown() {
    LogState& s = State();
    std::lock_guard lock(s.mutex);
    s.file.reset();
}

std::wstring CurrentPath() {
    LogState& s = State();
    std::lock_guard lock(s.mutex);
    return s.path;
}

void Write(Level level, std::wstring_view message) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t prefix[64];
    swprintf_s(prefix, L"%04u-%02u-%02u %02u:%02u:%02u.%03u %s [%5lu] ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
               t.wSecond, t.wMilliseconds, LevelName(level), GetCurrentThreadId());
    std::wstring line = prefix;
    // Strip control characters so a log line is always one line.
    for (wchar_t c : message) line.push_back((c < 0x20 && c != L'\t') ? L' ' : c);
    line += L"\r\n";

#ifndef NDEBUG
    OutputDebugStringW(line.c_str());
#endif
    const std::string utf8 = WideToUtf8(line);

    LogState& s = State();
    std::lock_guard lock(s.mutex);
    if (!s.file.valid()) return;
    if (s.written + utf8.size() > s.maxBytes) RotateLocked(s);
    if (!s.file.valid()) return;
    DWORD n = 0;
    if (WriteFile(s.file.get(), utf8.data(), static_cast<DWORD>(utf8.size()), &n, nullptr)) s.written += n;
}

}  // namespace lc::log
