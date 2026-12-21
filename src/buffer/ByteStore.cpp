#include "buffer/ByteStore.h"

#include <cstring>

namespace lc {

std::unique_ptr<MemoryByteStore> MemoryByteStore::Create(uint64_t capacity) {
    if (capacity == 0 || capacity > (1ull << 40)) return nullptr;
    void* p = VirtualAlloc(nullptr, static_cast<SIZE_T>(capacity), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!p) return nullptr;
    return std::unique_ptr<MemoryByteStore>(new MemoryByteStore(static_cast<uint8_t*>(p), capacity));
}

MemoryByteStore::~MemoryByteStore() {
    // Released pages are zeroed by the OS before reuse by any process; buffered footage does not
    // outlive the session.
    if (base_) VirtualFree(base_, 0, MEM_RELEASE);
}

bool MemoryByteStore::Write(uint64_t offset, const void* data, size_t size) {
    if (offset > capacity_ || size > capacity_ - offset) return false;
    std::memcpy(base_ + offset, data, size);
    return true;
}

bool MemoryByteStore::Read(uint64_t offset, void* dst, size_t size) const {
    if (offset > capacity_ || size > capacity_ - offset) return false;
    std::memcpy(dst, base_ + offset, size);
    return true;
}

std::unique_ptr<FileByteStore> FileByteStore::Create(const std::wstring& directory, uint64_t capacity,
                                                     std::wstring* error) {
    wchar_t name[MAX_PATH];
    if (!GetTempFileNameW(directory.c_str(), L"lcb", 0, name)) {
        if (error) *error = L"Cannot create the disk buffer in " + directory + L": " + FormatWin32Error(GetLastError());
        return nullptr;
    }
    // GetTempFileName created an empty file; reopen it with delete-on-close semantics.
    UniqueHandle h(CreateFileW(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, TRUNCATE_EXISTING,
                               FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_HIDDEN | FILE_FLAG_DELETE_ON_CLOSE |
                                   FILE_FLAG_RANDOM_ACCESS,
                               nullptr));
    if (!h.valid()) {
        if (error) *error = L"Cannot open the disk buffer: " + FormatWin32Error(GetLastError());
        DeleteFileW(name);
        return nullptr;
    }
    // Reserve the full size up front so the buffer cannot fail later for lack of space.
    FILE_END_OF_FILE_INFO eof{};
    eof.EndOfFile.QuadPart = static_cast<LONGLONG>(capacity);
    if (!SetFileInformationByHandle(h.get(), FileEndOfFileInfo, &eof, sizeof(eof))) {
        if (error) *error = L"Not enough disk space for the disk buffer: " + FormatWin32Error(GetLastError());
        return nullptr;  // handle closes -> file deleted
    }
    return std::unique_ptr<FileByteStore>(new FileByteStore(std::move(h), name, capacity));
}

bool FileByteStore::Write(uint64_t offset, const void* data, size_t size) {
    if (offset > capacity_ || size > capacity_ - offset) return false;
    const auto* p = static_cast<const uint8_t*>(data);
    while (size > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size, 1u << 30));
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(offset);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD n = 0;
        if (!WriteFile(file_.get(), p, chunk, &n, &ov) || n != chunk) return false;
        p += chunk;
        offset += chunk;
        size -= chunk;
    }
    return true;
}

bool FileByteStore::Read(uint64_t offset, void* dst, size_t size) const {
    if (offset > capacity_ || size > capacity_ - offset) return false;
    auto* p = static_cast<uint8_t*>(dst);
    while (size > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size, 1u << 30));
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(offset);
        ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD n = 0;
        if (!ReadFile(file_.get(), p, chunk, &n, &ov) || n != chunk) return false;
        p += chunk;
        offset += chunk;
        size -= chunk;
    }
    return true;
}

}  // namespace lc
