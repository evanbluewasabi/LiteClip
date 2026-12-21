#pragma once
// Sequential decoders over one clip stream, used by the preview player and the exporter.
//  * VideoDecoder: Media Foundation Source Reader with GPU (DXVA) decoding into NV12 textures, frame
//    accurate seeking (decodes from the preceding keyframe and returns the frame that covers the
//    target time). Falls back to uploading software-decoded frames.
//  * AudioDecoder: decodes one audio track to 48 kHz stereo float and hands out exactly the frames
//    asked for, position by position: silence where the track has no data, overlaps dropped.

#include "core/Util.h"

#include <d3d11_4.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include <memory>
#include "edit/ClipInfo.h"
#include <string>
#include <vector>

namespace lc::edit {

struct DecodedFrame {
    ComPtr<IMFSample> sample;          // keeps the decoder surface alive
    ComPtr<ID3D11Texture2D> texture;   // NV12
    UINT slice = 0;                    // array slice of texture
    int64_t pts = 0, duration = 0;     // 100 ns
    explicit operator bool() const { return texture != nullptr; }
};

class VideoDecoder {
public:
    Status Open(const std::wstring& path, DWORD stream, ID3D11Device* device, IMFDXGIDeviceManager* manager);
    // Positions at t and returns the frame shown at t (pts <= t < pts + duration, or the last frame
    // before t). The next call to Next returns the following frame.
    HRESULT Seek(int64_t t, DecodedFrame* frame);
    // The next frame in decode order; an empty frame at the end of the stream.
    HRESULT Next(DecodedFrame* frame);
    // Visible picture inside the decoded texture.
    const RECT& Picture() const { return picture_; }
    bool HardwareDecoding() const { return hardware_; }

private:
    HRESULT ReadOne(DecodedFrame* frame, bool* eos);
    HRESULT ToFrame(IMFSample* sample, DecodedFrame* frame);
    void ReadOutputType();

    ComPtr<IMFSourceReader> reader_;
    ComPtr<ID3D11Device> device_;
    DWORD stream_ = 0;
    RECT picture_{};
    UINT codedW_ = 0, codedH_ = 0;
    int64_t frameDuration_ = 166'667;
    bool hardware_ = true;
    std::vector<ComPtr<ID3D11Texture2D>> uploads_;  // software path ring
    size_t uploadNext_ = 0;
    DecodedFrame lookahead_;
};

class AudioDecoder {
public:
    static constexpr uint32_t kRate = 48000;
    static constexpr uint32_t kChannels = 2;

    // track.trackId != 0: reads that MP4 track's AAC samples directly and decodes them with the
    // system AAC decoder; otherwise uses the Media Foundation Source Reader stream.
    Status Open(const std::wstring& path, const struct ClipAudioTrack& track);
    // The next Read starts at source time t.
    HRESULT Seek(int64_t t);
    // Writes exactly `frames` interleaved stereo frames (48 kHz) continuing from the current position.
    HRESULT Read(size_t frames, float* out);

private:
    Status OpenReader(const std::wstring& path, DWORD stream);
    Status OpenTrack(const std::wstring& path, uint32_t trackId);
    HRESULT Decode(bool* eos);
    HRESULT DecodeReader(bool* eos);
    HRESULT DecodeTrack(bool* eos);
    HRESULT DeliverFloat(const float* f, size_t srcFrames, int64_t time);
    void Append(int64_t frame, const float* data, size_t frames);

    // Source Reader backend.
    ComPtr<IMFSourceReader> reader_;
    // MP4 track backend.
    ComPtr<IMFTransform> aac_;
    UniqueHandle file_;
    std::vector<uint64_t> offsets_;
    std::vector<uint32_t> sizes_;
    std::vector<int64_t> times_;   // presentation time of each sample (100 ns)
    size_t nextSample_ = 0;
    bool outputFloat_ = true;
    bool aacProvidesSamples_ = false;
    DWORD aacOutSize_ = 0;
    std::vector<uint8_t> packet_;
    std::vector<float> floatBuf_;

    DWORD stream_ = 0;
    uint32_t srcRate_ = kRate, srcChannels_ = kChannels;
    bool convert_ = false;
    std::vector<float> pending_;   // stereo frames starting at pendingStart_
    int64_t pendingStart_ = 0;
    bool havePending_ = false;
    int64_t pos_ = 0;              // next frame to hand out (48 kHz frames from source time 0)
    bool eos_ = false;
    std::vector<float> convertBuf_;
};

}  // namespace lc::edit
