#pragma once
// Shared file output helpers for writing clips: a buffered sequential sink for the MP4 muxer and
// user-facing descriptions of common write errors.

#include "core/Util.h"
#include "media/Mp4Muxer.h"

#include <algorithm>
#include <string>
#include <vector>

namespace lc {

// Buffered sequential file writer (1 MiB).
class FileSink final : public mp4::ByteSink {
public:
    explicit FileSink(HANDLE h) : h_(h) { buf_.reserve(1 << 20); }
    bool Write(const void* data, size_t size) override {
        const auto* p = static_cast<const uint8_t*>(data);
        while (size > 0) {
            const size_t n = std::min(size, buf_.capacity() - buf_.size());
            buf_.insert(buf_.end(), p, p + n);
            p += n;
            size -= n;
            if (buf_.size() == buf_.capacity() && !Flush()) return false;
        }
        return true;
    }
    bool Flush() {
        size_t done = 0;
        while (done < buf_.size()) {
            DWORD w = 0;
            if (!WriteFile(h_, buf_.data() + done, static_cast<DWORD>(buf_.size() - done), &w, nullptr) || w == 0) {
                error_ = GetLastError();
                return false;
            }
            done += w;
        }
        buf_.clear();
        return true;
    }
    DWORD Error() const { return error_; }

private:
    HANDLE h_;
    std::vector<uint8_t> buf_;
    DWORD error_ = 0;
};

inline std::wstring DescribeFileError(DWORD err) {
    switch (err) {
        case ERROR_DISK_FULL:
        case ERROR_HANDLE_DISK_FULL: return L"the disk is full";
        case ERROR_ACCESS_DENIED: return L"access to the output folder was denied";
        case ERROR_PATH_NOT_FOUND:
        case ERROR_FILE_NOT_FOUND: return L"the output folder does not exist";
        default: return FormatWin32Error(err);
    }
}

}  // namespace lc
