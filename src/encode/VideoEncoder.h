#pragma once
// H.264 encoding through Media Foundation transforms.
//  * Hardware path (default): the GPU vendor's MFT (NVIDIA NVENC, AMD AMF, Intel Quick Sync) found
//    with MFTEnum2 on the same adapter as the capture device. NV12 textures are passed as DXGI
//    surfaces, so frames never leave GPU memory. Asynchronous MFT event model.
//  * Software path (explicit opt-in only): the Microsoft H.264 MFT, fed by a GPU readback.
// No B-frames (decode order == presentation order), CBR, one keyframe per GOP.

#include "capture/D3DContext.h"

#include <mftransform.h>

#include <atomic>
#include <deque>
#include <functional>
#include <string>
#include <vector>

namespace lc {

struct VideoEncoderConfig {
    uint32_t width = 1920, height = 1080, fps = 60;
    uint32_t bitrateKbps = 15000;
    uint32_t gopFrames = 60;
    bool allowSoftware = false;  // may fall back to the CPU encoder if no hardware encoder works
    bool forceSoftware = false;  // tests / diagnostics only
};

struct EncoderDescription {
    std::wstring name;
    bool hardware = false;
};

// Lists H.264 encoders usable with the given adapter (hardware first, then software).
std::vector<EncoderDescription> EnumerateH264Encoders(LUID adapter);

class VideoEncoder {
public:
    // Annex B access unit, presentation time and duration (100 ns), keyframe flag.
    using OutputFn = std::function<void(const uint8_t* data, size_t size, int64_t pts, int64_t duration, bool keyframe)>;

    VideoEncoder() = default;
    ~VideoEncoder();
    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;

    Status Initialize(std::shared_ptr<D3DContext> d3d, const VideoEncoderConfig& cfg, OutputFn out);
    void Shutdown();

    // Returns a free NV12 input texture from the encoder's pool, or nullptr when every texture is
    // still in use by the encoder (the caller then drops the frame: encoder overload).
    ID3D11Texture2D* AcquireInputTexture();
    // Returns an acquired texture that will not be submitted after all.
    void ReleaseInputTexture(ID3D11Texture2D* texture);
    // Encodes a texture previously returned by AcquireInputTexture.
    HRESULT Submit(ID3D11Texture2D* texture, int64_t pts, int64_t duration);
    // Processes encoder events and delivers finished packets. Call regularly (each frame tick).
    HRESULT Poll();
    // Frames submitted but not yet accepted by an asynchronous encoder. Submitting while this is
    // at its limit drops the oldest waiting frame (live capture); offline encoding waits instead.
    size_t PendingInputs() const { return pending_.size(); }
    static constexpr size_t kMaxPendingInputs = 2;
    // End of stream: encodes everything submitted and delivers the remaining packets. Used by
    // offline encoding (clip editor export); live capture never drains.
    HRESULT Drain(DWORD timeoutMs);

    const std::wstring& Name() const { return name_; }
    bool IsHardware() const { return hardware_; }
    // SPS/PPS as reported on the output media type (Annex B), if the encoder publishes them.
    std::vector<uint8_t> SequenceHeader() const;
    uint64_t FramesSubmitted() const { return submitted_; }
    uint64_t PacketsProduced() const { return produced_; }

private:
    struct Slot {
        ComPtr<ID3D11Texture2D> texture;
        std::shared_ptr<std::atomic<bool>> busy;
    };

    Status CreateTransform(LUID adapter, bool hardware);
    Status ConfigureTransform();
    HRESULT ProcessOneOutput(bool* needMoreInput);
    HRESULT SubmitSample(IMFSample* sample);
    HRESULT MakeSoftwareSample(ID3D11Texture2D* tex, IMFSample** out);
    HRESULT DrainSyncOutputs();

    std::shared_ptr<D3DContext> d3d_;
    VideoEncoderConfig cfg_;
    OutputFn out_;
    ComPtr<IMFActivate> activate_;
    ComPtr<IMFTransform> mft_;
    ComPtr<IMFMediaEventGenerator> events_;
    DWORD inId_ = 0, outId_ = 0;
    bool async_ = false;
    bool hardware_ = false;
    bool providesSamples_ = false;
    DWORD outBufferSize_ = 0;
    std::wstring name_;
    uint32_t needInput_ = 0;
    std::deque<ComPtr<IMFSample>> pending_;  // async path: samples waiting for METransformNeedInput
    std::vector<Slot> slots_;
    ComPtr<ID3D11Texture2D> staging_;        // software path readback
    std::vector<uint8_t> annexB_;
    uint64_t submitted_ = 0;
    uint64_t produced_ = 0;
    bool started_ = false;
    bool drainComplete_ = false;
};

}  // namespace lc
