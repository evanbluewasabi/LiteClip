#pragma once
// Small shared helpers: status values, string conversion, clocks, RAII handles.

#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace lc {

using Microsoft::WRL::ComPtr;

// A failure code plus a user-presentable message. ok() == SUCCEEDED(hr) && message empty is not
// required: a successful Status may still carry an informational message.
struct Status {
    HRESULT hr = S_OK;
    std::wstring message;

    static Status Ok() { return {}; }
    static Status Fail(HRESULT code, std::wstring msg) { return {FAILED(code) ? code : E_FAIL, std::move(msg)}; }
    bool ok() const { return SUCCEEDED(hr); }
    explicit operator bool() const { return ok(); }
};

std::wstring Utf8ToWide(std::string_view s);
std::string WideToUtf8(std::wstring_view s);
std::wstring HrToString(HRESULT hr);           // "0x887A0005 (The GPU device instance has been suspended...)"
std::wstring FormatWin32Error(DWORD err);
std::wstring ToLower(std::wstring_view s);
bool IEquals(std::wstring_view a, std::wstring_view b);
bool IEndsWith(std::wstring_view s, std::wstring_view suffix);
bool IStartsWith(std::wstring_view s, std::wstring_view prefix);
bool IContains(std::wstring_view haystack, std::wstring_view needle);
std::wstring Trim(std::wstring_view s);
std::wstring FileNameOf(std::wstring_view path);    // "C:\a\b.exe" -> "b.exe"
std::wstring DirectoryOf(std::wstring_view path);   // "C:\a\b.exe" -> "C:\a"
std::wstring StemOf(std::wstring_view path);        // "C:\a\b.exe" -> "b"

// Monotonic clock in 100 ns units (QueryPerformanceCounter based).
int64_t QpcNow100ns();
int64_t QpcTo100ns(int64_t qpcTicks);
int64_t QpcFrequency();

// Media time: 100 ns units (the Media Foundation convention).
constexpr int64_t kTicksPerSecond = 10'000'000;

class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE h) : h_(h) {}
    ~UniqueHandle() { reset(); }
    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;
    UniqueHandle(UniqueHandle&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    UniqueHandle& operator=(UniqueHandle&& o) noexcept {
        if (this != &o) { reset(); h_ = std::exchange(o.h_, nullptr); }
        return *this;
    }
    void reset(HANDLE h = nullptr) {
        if (valid()) CloseHandle(h_);
        h_ = h;
    }
    HANDLE get() const { return h_; }
    bool valid() const { return h_ != nullptr && h_ != INVALID_HANDLE_VALUE; }
    HANDLE release() { return std::exchange(h_, nullptr); }

private:
    HANDLE h_ = nullptr;
};

template <class F>
class ScopeExit {
public:
    explicit ScopeExit(F f) : f_(std::move(f)) {}
    ~ScopeExit() { if (active_) f_(); }
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    void dismiss() { active_ = false; }

private:
    F f_;
    bool active_ = true;
};

// Initializes COM for the calling thread for the lifetime of the object.
class ComInit {
public:
    explicit ComInit(DWORD model = COINIT_MULTITHREADED) : hr_(CoInitializeEx(nullptr, model)) {}
    ~ComInit() { if (SUCCEEDED(hr_)) CoUninitialize(); }
    ComInit(const ComInit&) = delete;
    ComInit& operator=(const ComInit&) = delete;
    HRESULT hr() const { return hr_; }

private:
    HRESULT hr_;
};

// Media Foundation startup for the lifetime of the object.
class MfInit {
public:
    MfInit();
    ~MfInit();
    MfInit(const MfInit&) = delete;
    MfInit& operator=(const MfInit&) = delete;
    HRESULT hr() const { return hr_; }

private:
    HRESULT hr_;
};

void SetThreadName(const wchar_t* name);

}  // namespace lc
