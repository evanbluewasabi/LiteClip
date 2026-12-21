#include "detect/ProcessInfo.h"

#include "core/Util.h"

#include <dwmapi.h>

#include <vector>

namespace lc {

bool QueryWindowProcess(HWND hwnd, WindowProcess* out) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return false;
    UniqueHandle p(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid));
    if (!p.valid()) return false;
    std::wstring path(1024, L'\0');
    DWORD size = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameW(p.get(), 0, path.data(), &size)) return false;
    path.resize(size);
    out->hwnd = hwnd;
    out->pid = pid;
    out->exePath = std::move(path);
    wchar_t cls[256] = {};
    GetClassNameW(hwnd, cls, 256);
    out->windowClass = cls;
    wchar_t title[256] = {};
    GetWindowTextW(hwnd, title, 256);
    out->windowTitle = title;
    return true;
}

bool IsCapturableGameWindow(HWND hwnd, std::wstring* reason) {
    auto fail = [&](const wchar_t* r) { if (reason) *reason = r; return false; };
    if (!IsWindow(hwnd)) return fail(L"window closed");
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) return fail(L"not a top-level window");
    if (!IsWindowVisible(hwnd)) return fail(L"window hidden");
    if (IsIconic(hwnd)) return fail(L"window minimized");
    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)
        return fail(L"window cloaked");
    if (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return fail(L"tool window");
    RECT r{};
    if (!GetClientRect(hwnd, &r) || r.right - r.left < 320 || r.bottom - r.top < 240)
        return fail(L"window too small");
    return true;
}

std::wstring ProductNameOf(const std::wstring& exePath) {
    DWORD handle = 0;
    const DWORD size = GetFileVersionInfoSizeW(exePath.c_str(), &handle);
    if (size == 0 || size > 4 * 1024 * 1024) return {};
    std::vector<uint8_t> data(size);
    if (!GetFileVersionInfoW(exePath.c_str(), 0, size, data.data())) return {};
    struct LangCp { WORD lang, cp; };
    LangCp* tr = nullptr;
    UINT trLen = 0;
    if (!VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&tr), &trLen) || trLen < sizeof(LangCp))
        return {};
    for (const wchar_t* key : {L"ProductName", L"FileDescription"}) {
        wchar_t q[128];
        swprintf_s(q, L"\\StringFileInfo\\%04x%04x\\%s", tr[0].lang, tr[0].cp, key);
        wchar_t* value = nullptr;
        UINT len = 0;
        if (VerQueryValueW(data.data(), q, reinterpret_cast<void**>(&value), &len) && value && len > 1) {
            std::wstring v = Trim(std::wstring(value, wcsnlen(value, len)));
            if (!v.empty() && v.size() <= 64) return v;
        }
    }
    return {};
}

bool PathExists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

}  // namespace lc
