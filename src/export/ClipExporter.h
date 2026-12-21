#pragma once
// Asynchronous clip export: one worker thread, a bounded queue, temp file + atomic rename, MP4
// structure validation before the clip appears under its final name. Buffering continues while a
// clip is written; payloads are streamed from the replay buffer, never loaded whole into memory.

#include "buffer/ReplayBuffer.h"
#include "core/Util.h"

#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace lc {

struct ExportRequest {
    std::shared_ptr<ReplayBuffer> buffer;  // keeps the payload store alive until the export ends
    ClipSnapshot snapshot;                 // taken at the moment the user asked for the clip
    std::wstring directory;
    std::wstring baseName;                 // "Roblox" / "Desktop"
    SYSTEMTIME localTime{};
};

struct ExportResult {
    bool ok = false;
    std::wstring path;      // final clip path on success
    std::wstring message;   // user-facing description
    double seconds = 0;     // clip duration
    uint64_t bytes = 0;
    double elapsedMs = 0;   // export latency
};

// Writes one clip synchronously (used by the worker and by tests).
ExportResult WriteClip(const ExportRequest& req, const std::atomic<bool>* cancel = nullptr);

// Removes leftover *.liteclip-partial files (from a crash) in directory. They are never clips.
void CleanupPartialFiles(const std::wstring& directory);

class ClipExporter {
public:
    using DoneFn = std::function<void(const ExportResult&)>;

    explicit ClipExporter(DoneFn done);
    ~ClipExporter();
    ClipExporter(const ClipExporter&) = delete;
    ClipExporter& operator=(const ClipExporter&) = delete;

    // Queues a clip. Returns false (and does nothing) when two exports are already waiting.
    bool Enqueue(ExportRequest req);
    bool Busy() const;
    // Waits up to timeoutMs for queued/running exports; then cancels whatever is left (the partial
    // file is deleted). Returns true if everything finished.
    bool Shutdown(DWORD timeoutMs);

private:
    void Run();

    DoneFn done_;
    mutable std::mutex m_;
    std::condition_variable cv_;
    std::deque<ExportRequest> queue_;
    bool running_ = false;
    bool stop_ = false;
    std::atomic<bool> cancel_{false};
    std::thread thread_;
};

}  // namespace lc
