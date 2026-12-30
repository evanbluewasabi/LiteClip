#include "core/ConfigStore.h"

#include "core/Log.h"
#include "core/Util.h"

namespace lc {

bool ReadWholeFile(const std::wstring& path, std::string* out, size_t maxBytes, DWORD* error) {
    UniqueHandle f(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!f.valid()) { if (error) *error = GetLastError(); return false; }
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f.get(), &size)) { if (error) *error = GetLastError(); return false; }
    if (size.QuadPart < 0 || static_cast<uint64_t>(size.QuadPart) > maxBytes) {
        if (error) *error = ERROR_FILE_TOO_LARGE;
        return false;
    }
    out->assign(static_cast<size_t>(size.QuadPart), '\0');
    size_t done = 0;
    while (done < out->size()) {
        DWORD n = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(out->size() - done, 1 << 20));
        if (!ReadFile(f.get(), out->data() + done, want, &n, nullptr)) { if (error) *error = GetLastError(); return false; }
        if (n == 0) break;
        done += n;
    }
    out->resize(done);
    return true;
}

bool WriteFileAtomic(const std::wstring& path, const std::string& data, DWORD* error) {
    const std::wstring tmp = path + L".tmp";
    {
        UniqueHandle f(CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!f.valid()) { if (error) *error = GetLastError(); return false; }
        DWORD n = 0;
        if (!WriteFile(f.get(), data.data(), static_cast<DWORD>(data.size()), &n, nullptr) || n != data.size() ||
            !FlushFileBuffers(f.get())) {
            if (error) *error = GetLastError();
            f.reset();
            DeleteFileW(tmp.c_str());
            return false;
        }
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (error) *error = GetLastError();
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

ConfigLoadResult LoadConfig(const std::wstring& path) {
    ConfigLoadResult r;
    std::string text;
    DWORD err = 0;
    bool read = ReadWholeFile(path, &text, 1024 * 1024, &err);
    // Another program (antivirus, backup, sync) may have the file open for a moment.
    for (int i = 0; i < 5 && !read && (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION); ++i) {
        Sleep(100);
        read = ReadWholeFile(path, &text, 1024 * 1024, &err);
    }
    if (!read) {
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return r;  // first run: defaults
        r.fileExisted = true;
        if (err != ERROR_FILE_TOO_LARGE) {
            // Not proof of damage: the settings are probably fine, so leave the file alone.
            r.unreadable = true;
            r.notes.push_back(L"The settings file could not be read (" + FormatWin32Error(err) +
                              L"); defaults are used and the file is left unchanged.");
            return r;
        }
        r.corrupted = true;
        r.notes.push_back(L"The settings file is damaged (too large).");
    } else {
        r.fileExisted = true;
        json::ParseError perr;
        auto doc = json::Parse(text, &perr);
        if (!doc || !doc->isObject()) {
            r.corrupted = true;
            r.notes.push_back(L"The settings file is damaged (" +
                              (doc ? std::wstring(L"not an object") : Utf8ToWide(perr.message)) + L").");
        } else if (!MigrateConfigJson(*doc, &r.notes)) {
            r.newerVersion = true;
            r.notes.push_back(L"The settings file was written by a newer LiteClip version; defaults are used and "
                              L"the file is left unchanged.");
        } else {
            r.config = ConfigFromJson(*doc, &r.notes);
            return r;
        }
    }
    if (r.corrupted) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t stamp[32];
        swprintf_s(stamp, L"%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        r.backupPath = path + L".corrupt-" + stamp;
        if (!MoveFileExW(path.c_str(), r.backupPath.c_str(), MOVEFILE_REPLACE_EXISTING)) r.backupPath.clear();
        r.notes.push_back(r.backupPath.empty() ? L"Defaults are used; the damaged file could not be moved aside."
                                               : L"Default settings were restored; the damaged file was kept as " +
                                                     FileNameOf(r.backupPath) + L".");
    }
    return r;
}

bool SaveConfig(const std::wstring& path, const Config& c, std::wstring* error) {
    DWORD err = 0;
    if (!WriteFileAtomic(path, json::Serialize(ConfigToJson(c)), &err)) {
        if (error) *error = FormatWin32Error(err);
        log::Warn(L"config save failed: " + FormatWin32Error(err));
        return false;
    }
    return true;
}

}  // namespace lc
