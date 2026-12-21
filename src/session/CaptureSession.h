#pragma once
// One active capture pipeline:
//   capture source -> (GPU) scale + NV12 -> hardware H.264 -> AVCC packets -> ReplayBuffer
//   WASAPI sources -> mixer -> AAC -> ReplayBuffer
// A frame pump thread samples the newest captured frame at the configured constant frame rate on
// the shared SessionClock (duplicating the last frame when the content is static), so encoder
// timestamps are regular and aligned with audio. Export never touches the pump.

#include "audio/AudioCapture.h"
#include "buffer/ReplayBuffer.h"
#include "capture/D3DContext.h"
#include "session/SessionClock.h"

#include <functional>
#include <memory>
#include <string>

namespace lc {

struct SessionConfig {
    enum class Target { Window, Monitor, Synthetic } target = Target::Monitor;
    HWND window = nullptr;
    HMONITOR monitor = nullptr;

    uint32_t width = 1920, height = 1080, fps = 60;
    uint32_t bitrateKbps = 15000;
    uint32_t replaySeconds = 60;
    bool diskBacked = false;
    std::wstring diskBufferDirectory;
    bool allowSoftwareEncoder = false;
    bool forceSoftwareEncoder = false;  // tests

    bool audioEnabled = false;
    AudioCaptureConfig audio;

    // Synthetic source (tests): renders the frame for a session time into a BGRA texture.
    uint32_t syntheticWidth = 1920, syntheticHeight = 1080;
    std::function<void(ID3D11DeviceContext*, ID3D11Texture2D*, int64_t sessionTime)> syntheticVideo;
};

struct SessionStats {
    uint64_t sourceFrames = 0;     // frames delivered by the capture API
    uint64_t framesEncoded = 0;    // frames submitted to the encoder
    uint64_t framesDropped = 0;    // ticks without an encoded frame after the first frame (stall/overload)
    uint64_t packetsProduced = 0;
    std::wstring encoderName;
    bool hardwareEncoder = false;
    SIZE sourceSize{};
    ReplayBufferStats buffer;
    AudioCaptureStats audio;
    bool audioEnabled = false;
    uint64_t gpuMemoryBytes = 0;
};

class CaptureSession {
public:
    using ErrorFn = std::function<void(HRESULT hr, const std::wstring& message)>;  // fatal, any thread
    using NoticeFn = std::function<void(const std::wstring& message)>;             // non-fatal, any thread
    using ClosedFn = std::function<void()>;                                        // target vanished

    static Status Create(const SessionConfig& cfg, ErrorFn onError, NoticeFn onNotice, ClosedFn onClosed,
                         std::unique_ptr<CaptureSession>* out);
    ~CaptureSession();
    CaptureSession(const CaptureSession&) = delete;
    CaptureSession& operator=(const CaptureSession&) = delete;

    void Pause();
    void Resume();
    // Apps' levels in the playable mix, from now on (their own tracks stay at full volume).
    void SetAppVolumes(std::vector<AppVolume> volumes);
    bool IsPaused() const;
    // Stops every thread and releases capture, encoder and audio resources. Idempotent.
    void Stop();

    std::shared_ptr<ReplayBuffer> Buffer() const { return buffer_; }
    SessionStats Stats() const;
    const SessionConfig& Config() const { return cfg_; }

private:
    CaptureSession() = default;
    struct Impl;
    std::unique_ptr<Impl> impl_;
    SessionConfig cfg_;
    std::shared_ptr<ReplayBuffer> buffer_;
};

}  // namespace lc
