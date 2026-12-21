#include "encode/AudioEncoder.h"

#include "core/Log.h"
#include "media/MediaTime.h"

#include <mfapi.h>
#include <mferror.h>

namespace lc {

Status AacEncoder::Initialize(uint32_t sampleRate, uint32_t channels, uint32_t bitrate, OutputFn out) {
    rate_ = sampleRate;
    channels_ = channels;
    bitrate_ = bitrate;
    out_ = std::move(out);

    MFT_REGISTER_TYPE_INFO in{MFMediaType_Audio, MFAudioFormat_PCM};
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Audio, MFAudioFormat_AAC};
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in,
                           &outInfo, &acts, &count);
    if (SUCCEEDED(hr) && count > 0) hr = acts[0]->ActivateObject(IID_PPV_ARGS(&mft_));
    for (UINT32 i = 0; i < count; ++i) acts[i]->Release();
    CoTaskMemFree(acts);
    if (FAILED(hr) || !mft_) return Status::Fail(FAILED(hr) ? hr : MF_E_TOPO_CODEC_NOT_FOUND, L"The Windows AAC encoder is unavailable.");

    ComPtr<IMFMediaType> inType;
    MFCreateMediaType(&inType);
    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    inType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
    inType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    inType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate_);
    inType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels_);
    inType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, channels_ * 2);
    inType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, rate_ * channels_ * 2);

    ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    outType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    outType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    outType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate_);
    outType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels_);
    outType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bitrate_ / 8);
    outType->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);  // raw AAC frames
    outType->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);

    hr = mft_->SetInputType(0, inType.Get(), 0);
    if (SUCCEEDED(hr)) hr = mft_->SetOutputType(0, outType.Get(), 0);
    if (FAILED(hr)) {
        // Other documented order: output first.
        hr = mft_->SetOutputType(0, outType.Get(), 0);
        if (SUCCEEDED(hr)) hr = mft_->SetInputType(0, inType.Get(), 0);
    }
    if (FAILED(hr)) return Status::Fail(hr, L"The AAC encoder rejected 48 kHz stereo (" + HrToString(hr) + L").");

    MFT_OUTPUT_STREAM_INFO info{};
    mft_->GetOutputStreamInfo(0, &info);
    outSize_ = std::max<DWORD>(info.cbSize, 8192);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    return Status::Ok();
}

void AacEncoder::Shutdown() {
    if (mft_) {
        mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    }
    mft_.Reset();
}

std::vector<uint8_t> AacEncoder::AudioSpecificConfig() const { return BuildAacLcAudioSpecificConfig(rate_, channels_); }

HRESULT AacEncoder::Encode(const int16_t* pcm, size_t frames, int64_t pts) {
    if (!mft_) return E_UNEXPECTED;
    if (frames == 0) return S_OK;
    if (firstPts_ < 0) firstPts_ = pts;
    const DWORD bytes = static_cast<DWORD>(frames * channels_ * sizeof(int16_t));
    ComPtr<IMFMediaBuffer> buf;
    HRESULT hr = MFCreateMemoryBuffer(bytes, &buf);
    if (FAILED(hr)) return hr;
    BYTE* dst = nullptr;
    hr = buf->Lock(&dst, nullptr, nullptr);
    if (FAILED(hr)) return hr;
    memcpy(dst, pcm, bytes);
    buf->Unlock();
    buf->SetCurrentLength(bytes);
    ComPtr<IMFSample> sample;
    MFCreateSample(&sample);
    sample->AddBuffer(buf.Get());
    sample->SetSampleTime(pts);
    sample->SetSampleDuration(static_cast<LONGLONG>(frames) * kTicksPerSecond / rate_);
    hr = mft_->ProcessInput(0, sample.Get(), 0);
    if (hr == MF_E_NOTACCEPTING) {
        hr = DrainOutputs();
        if (SUCCEEDED(hr)) hr = mft_->ProcessInput(0, sample.Get(), 0);
    }
    if (FAILED(hr)) return hr;
    return DrainOutputs();
}

HRESULT AacEncoder::DrainOutputs() {
    for (int i = 0; i < 256; ++i) {
        ComPtr<IMFMediaBuffer> buf;
        ComPtr<IMFSample> sample;
        HRESULT hr = MFCreateMemoryBuffer(outSize_, &buf);
        if (SUCCEEDED(hr)) hr = MFCreateSample(&sample);
        if (SUCCEEDED(hr)) hr = sample->AddBuffer(buf.Get());
        if (FAILED(hr)) return hr;
        MFT_OUTPUT_DATA_BUFFER ob{};
        ob.pSample = sample.Get();
        DWORD status = 0;
        hr = mft_->ProcessOutput(0, 1, &ob, &status);
        if (ob.pEvents) ob.pEvents->Release();
        if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return S_OK;
        if (FAILED(hr)) return hr;
        BYTE* data = nullptr;
        DWORD len = 0;
        hr = buf->Lock(&data, nullptr, &len);
        if (FAILED(hr)) return hr;
        if (len > 0 && out_) {
            // The encoder consumes a contiguous PCM timeline, so frame k is stamped as covering input
            // samples [k*1024, (k+1)*1024). Deriving the time from the frame count avoids rounding
            // drift from per-sample timestamps. Measured end to end (integration test av_sync, after
            // decoding with Media Foundation), audio lands 6 ms ahead of video on the reference
            // machine, well inside the 25 ms sync tolerance, so no extra priming offset is applied.
            const int64_t t = firstPts_ + TicksFromTimescale(static_cast<int64_t>(framesOut_) * kAacFrameSamples, rate_);
            const int64_t d = TicksFromTimescale(static_cast<int64_t>(framesOut_ + 1) * kAacFrameSamples, rate_) -
                              TicksFromTimescale(static_cast<int64_t>(framesOut_) * kAacFrameSamples, rate_);
            out_(data, len, t, d);
            ++framesOut_;
        }
        buf->Unlock();
    }
    return S_OK;
}

}  // namespace lc
