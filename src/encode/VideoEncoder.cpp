#include "encode/VideoEncoder.h"

#include "core/Log.h"

#include <codecapi.h>
#include <icodecapi.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>

#include <cstring>

namespace lc {
namespace {

constexpr size_t kSlotCount = 8;
constexpr size_t kMaxPending = VideoEncoder::kMaxPendingInputs;

std::wstring ActivateName(IMFActivate* a) {
    wchar_t* name = nullptr;
    UINT32 len = 0;
    std::wstring out = L"H.264 encoder";
    if (SUCCEEDED(a->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &len)) && name) out = name;
    CoTaskMemFree(name);
    return out;
}

// Enumerates H.264 encoder activation objects. Hardware: restricted to the adapter LUID.
std::vector<ComPtr<IMFActivate>> FindEncoders(LUID adapter, bool hardware) {
    std::vector<ComPtr<IMFActivate>> list;
    MFT_REGISTER_TYPE_INFO in{MFMediaType_Video, MFVideoFormat_NV12};
    MFT_REGISTER_TYPE_INFO out{MFMediaType_Video, MFVideoFormat_H264};
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    HRESULT hr;
    if (hardware) {
        ComPtr<IMFAttributes> attrs;
        MFCreateAttributes(&attrs, 1);
        attrs->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(&adapter), sizeof(adapter));
        hr = MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out,
                      attrs.Get(), &acts, &count);
    } else {
        hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER, &in, &out, &acts,
                       &count);
    }
    if (SUCCEEDED(hr)) {
        for (UINT32 i = 0; i < count; ++i) {
            list.emplace_back(acts[i]);
            acts[i]->Release();
        }
    }
    CoTaskMemFree(acts);
    return list;
}

// IMFAsyncCallback invoked by a tracked sample when the encoder releases it: frees the texture slot.
class SlotReleaser final : public IMFAsyncCallback {
public:
    explicit SlotReleaser(std::shared_ptr<std::atomic<bool>> busy) : busy_(std::move(busy)) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFAsyncCallback)) {
            *ppv = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++refs_; }
    STDMETHODIMP_(ULONG) Release() override {
        const ULONG r = --refs_;
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }
    STDMETHODIMP Invoke(IMFAsyncResult*) override {
        busy_->store(false);
        return S_OK;
    }

private:
    std::atomic<ULONG> refs_{1};
    std::shared_ptr<std::atomic<bool>> busy_;
};

void SetCodecValue(ICodecAPI* api, const GUID& key, VARIANT v, const wchar_t* what) {
    if (!api) return;
    const HRESULT hr = api->SetValue(&key, &v);
    if (FAILED(hr)) log::Debug(std::wstring(L"encoder ignores ") + what + L": " + HrToString(hr));
}

VARIANT U4(ULONG v) {
    VARIANT x;
    VariantInit(&x);
    x.vt = VT_UI4;
    x.ulVal = v;
    return x;
}

VARIANT Bool(bool v) {
    VARIANT x;
    VariantInit(&x);
    x.vt = VT_BOOL;
    x.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE;
    return x;
}

}  // namespace

std::vector<EncoderDescription> EnumerateH264Encoders(LUID adapter) {
    std::vector<EncoderDescription> out;
    for (auto& a : FindEncoders(adapter, true)) out.push_back({ActivateName(a.Get()), true});
    for (auto& a : FindEncoders(adapter, false)) out.push_back({ActivateName(a.Get()), false});
    return out;
}

VideoEncoder::~VideoEncoder() { Shutdown(); }

Status VideoEncoder::Initialize(std::shared_ptr<D3DContext> d3d, const VideoEncoderConfig& cfg, OutputFn out) {
    d3d_ = std::move(d3d);
    cfg_ = cfg;
    out_ = std::move(out);
    if (cfg_.width % 2 || cfg_.height % 2 || cfg_.width == 0 || cfg_.height == 0)
        return Status::Fail(E_INVALIDARG, L"Output size must be even.");

    // Software encoding is strictly opt-in: even the diagnostic forceSoftware flag needs it.
    if (cfg_.forceSoftware && !cfg_.allowSoftware)
        return Status::Fail(E_INVALIDARG, L"Software encoding was requested but is not enabled.");
    Status st = Status::Fail(MF_E_TOPO_CODEC_NOT_FOUND, L"No hardware H.264 encoder is available on this GPU.");
    if (!cfg_.forceSoftware) {
        st = CreateTransform(d3d_->AdapterLuid(), true);
        if (!st) log::Warn(L"hardware encoder unavailable: " + st.message);
    }
    if (!st) {
        if (!cfg_.allowSoftware)
            return Status::Fail(st.hr, st.message + L" Enable \"Allow the software encoder\" to use the CPU instead "
                                                    L"(higher CPU usage).");
        st = CreateTransform(d3d_->AdapterLuid(), false);
        if (!st) return st;
    }

    // Input texture pool. The software path reads the texture back synchronously, so its slots are
    // free again as soon as Submit returns.
    for (size_t i = 0; i < kSlotCount; ++i) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = cfg_.width;
        d.Height = cfg_.height;
        d.MipLevels = 1;
        d.ArraySize = 1;
        d.Format = DXGI_FORMAT_NV12;
        d.SampleDesc.Count = 1;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        Slot s;
        const HRESULT hr = d3d_->Device()->CreateTexture2D(&d, nullptr, &s.texture);
        if (FAILED(hr)) return Status::Fail(hr, L"Cannot allocate encoder input textures: " + HrToString(hr));
        s.busy = std::make_shared<std::atomic<bool>>(false);
        slots_.push_back(std::move(s));
    }
    if (!hardware_) {
        D3D11_TEXTURE2D_DESC d{};
        slots_[0].texture->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING;
        d.BindFlags = 0;
        d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        const HRESULT hr = d3d_->Device()->CreateTexture2D(&d, nullptr, &staging_);
        if (FAILED(hr)) return Status::Fail(hr, L"Cannot allocate the software encoder staging texture.");
    }
    log::Info(L"video encoder: " + name_ + (hardware_ ? L" (hardware)" : L" (software)") + L", " +
              std::to_wstring(cfg_.width) + L"x" + std::to_wstring(cfg_.height) + L"@" + std::to_wstring(cfg_.fps) +
              L", " + std::to_wstring(cfg_.bitrateKbps) + L" kbps CBR, GOP " + std::to_wstring(cfg_.gopFrames));
    return Status::Ok();
}

Status VideoEncoder::CreateTransform(LUID adapter, bool hardware) {
    auto candidates = FindEncoders(adapter, hardware);
    if (candidates.empty())
        return Status::Fail(MF_E_TOPO_CODEC_NOT_FOUND,
                            hardware ? L"No hardware H.264 encoder was found for this GPU."
                                     : L"The Windows software H.264 encoder is not available.");
    Status last = Status::Fail(E_FAIL, L"");
    for (auto& act : candidates) {
        mft_.Reset();
        events_.Reset();
        activate_ = act;
        name_ = ActivateName(act.Get());
        hardware_ = hardware;
        HRESULT hr = act->ActivateObject(IID_PPV_ARGS(&mft_));
        if (FAILED(hr)) {
            last = Status::Fail(hr, L"Cannot start " + name_ + L": " + HrToString(hr));
            continue;
        }
        last = ConfigureTransform();
        if (last) return last;
        log::Warn(L"encoder " + name_ + L" rejected the configuration: " + last.message);
        act->ShutdownObject();
    }
    mft_.Reset();
    activate_.Reset();
    return last;
}

Status VideoEncoder::ConfigureTransform() {
    HRESULT hr = S_OK;
    ComPtr<IMFAttributes> attrs;
    async_ = false;
    if (SUCCEEDED(mft_->GetAttributes(&attrs)) && attrs) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(attrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            async_ = true;
            hr = attrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            if (FAILED(hr)) return Status::Fail(hr, L"Cannot unlock the asynchronous encoder.");
        }
        attrs->SetUINT32(MF_LOW_LATENCY, TRUE);
    }
    if (hardware_) {
        UINT32 d3dAware = 0;
        if (!attrs || FAILED(attrs->GetUINT32(MF_SA_D3D11_AWARE, &d3dAware)) || !d3dAware)
            return Status::Fail(MF_E_UNSUPPORTED_D3D_TYPE, L"The encoder cannot read GPU textures.");
        hr = mft_->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(d3d_->DeviceManager()));
        if (FAILED(hr)) return Status::Fail(hr, L"The encoder rejected the GPU device: " + HrToString(hr));
    }
    if (async_) {
        hr = mft_.As(&events_);
        if (FAILED(hr)) return Status::Fail(hr, L"Asynchronous encoder without an event generator.");
    }

    DWORD inCount = 0, outCount = 0;
    mft_->GetStreamCount(&inCount, &outCount);
    if (inCount != 1 || outCount != 1) return Status::Fail(E_UNEXPECTED, L"Unexpected encoder stream layout.");
    hr = mft_->GetStreamIDs(1, &inId_, 1, &outId_);
    if (hr == E_NOTIMPL) { inId_ = 0; outId_ = 0; }

    ComPtr<ICodecAPI> codec;
    mft_.As(&codec);
    SetCodecValue(codec.Get(), CODECAPI_AVEncCommonRateControlMode, U4(eAVEncCommonRateControlMode_CBR), L"CBR");
    SetCodecValue(codec.Get(), CODECAPI_AVEncCommonMeanBitRate, U4(cfg_.bitrateKbps * 1000), L"bitrate");
    SetCodecValue(codec.Get(), CODECAPI_AVEncMPVGOPSize, U4(cfg_.gopFrames), L"GOP size");
    SetCodecValue(codec.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, U4(0), L"B-frame count");
    SetCodecValue(codec.Get(), CODECAPI_AVLowLatencyMode, Bool(true), L"low latency");

    ComPtr<IMFMediaType> outType;
    MFCreateMediaType(&outType);
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, cfg_.bitrateKbps * 1000);
    MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, cfg_.width, cfg_.height);
    MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, cfg_.fps, 1);
    MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
    outType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    outType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    outType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    outType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    hr = mft_->SetOutputType(outId_, outType.Get(), 0);
    if (FAILED(hr)) {
        // Some encoders lack High profile at this size; retry with Main.
        outType->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
        hr = mft_->SetOutputType(outId_, outType.Get(), 0);
    }
    if (FAILED(hr)) return Status::Fail(hr, L"The encoder does not support this resolution/frame rate (" + HrToString(hr) + L").");

    ComPtr<IMFMediaType> inType;
    for (DWORD i = 0;; ++i) {
        ComPtr<IMFMediaType> t;
        if (FAILED(mft_->GetInputAvailableType(inId_, i, &t))) break;
        GUID sub{};
        if (SUCCEEDED(t->GetGUID(MF_MT_SUBTYPE, &sub)) && sub == MFVideoFormat_NV12) { inType = t; break; }
    }
    if (!inType) {
        MFCreateMediaType(&inType);
        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
    }
    MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, cfg_.width, cfg_.height);
    MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, cfg_.fps, 1);
    MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    inType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    inType->SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709);
    inType->SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709);
    inType->SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_709);
    hr = mft_->SetInputType(inId_, inType.Get(), 0);
    if (FAILED(hr)) return Status::Fail(hr, L"The encoder rejected NV12 input (" + HrToString(hr) + L").");

    // Re-apply rate control after the types are set; some encoders reset it on type changes.
    SetCodecValue(codec.Get(), CODECAPI_AVEncCommonMeanBitRate, U4(cfg_.bitrateKbps * 1000), L"bitrate");

    MFT_OUTPUT_STREAM_INFO info{};
    hr = mft_->GetOutputStreamInfo(outId_, &info);
    if (FAILED(hr)) return Status::Fail(hr, L"Encoder output stream info unavailable.");
    providesSamples_ = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    outBufferSize_ = std::max<DWORD>(info.cbSize, cfg_.width * cfg_.height * 3 / 2);

    mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
    hr = mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    if (SUCCEEDED(hr)) hr = mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);
    if (FAILED(hr)) return Status::Fail(hr, L"The encoder failed to start streaming (" + HrToString(hr) + L").");
    started_ = true;
    return Status::Ok();
}

void VideoEncoder::Shutdown() {
    if (mft_) {
        if (started_) {
            mft_->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            mft_->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        }
        ComPtr<IMFShutdown> sd;
        if (SUCCEEDED(mft_.As(&sd))) sd->Shutdown();
    }
    pending_.clear();
    events_.Reset();
    mft_.Reset();
    if (activate_) activate_->ShutdownObject();
    activate_.Reset();
    slots_.clear();
    staging_.Reset();
    started_ = false;
}

ID3D11Texture2D* VideoEncoder::AcquireInputTexture() {
    for (auto& s : slots_) {
        bool expected = false;
        if (s.busy->compare_exchange_strong(expected, true)) return s.texture.Get();
    }
    return nullptr;
}

void VideoEncoder::ReleaseInputTexture(ID3D11Texture2D* texture) {
    for (auto& s : slots_)
        if (s.texture.Get() == texture) s.busy->store(false);
}

HRESULT VideoEncoder::MakeSoftwareSample(ID3D11Texture2D* tex, IMFSample** out) {
    ID3D11DeviceContext* ctx = d3d_->Context();
    ctx->CopyResource(staging_.Get(), tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    HRESULT hr = ctx->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) return hr;
    const DWORD frameBytes = cfg_.width * cfg_.height * 3 / 2;
    ComPtr<IMFMediaBuffer> buf;
    hr = MFCreateMemoryBuffer(frameBytes, &buf);
    if (SUCCEEDED(hr)) {
        BYTE* dst = nullptr;
        hr = buf->Lock(&dst, nullptr, nullptr);
        if (SUCCEEDED(hr)) {
            const auto* src = static_cast<const uint8_t*>(m.pData);
            for (uint32_t y = 0; y < cfg_.height; ++y)  // Y plane
                memcpy(dst + static_cast<size_t>(y) * cfg_.width, src + static_cast<size_t>(y) * m.RowPitch, cfg_.width);
            const uint8_t* uvSrc = src + static_cast<size_t>(m.RowPitch) * cfg_.height;
            uint8_t* uvDst = dst + static_cast<size_t>(cfg_.width) * cfg_.height;
            for (uint32_t y = 0; y < cfg_.height / 2; ++y)  // interleaved UV plane
                memcpy(uvDst + static_cast<size_t>(y) * cfg_.width, uvSrc + static_cast<size_t>(y) * m.RowPitch, cfg_.width);
            buf->Unlock();
            buf->SetCurrentLength(frameBytes);
        }
    }
    ctx->Unmap(staging_.Get(), 0);
    if (FAILED(hr)) return hr;
    ComPtr<IMFSample> sample;
    hr = MFCreateSample(&sample);
    if (SUCCEEDED(hr)) hr = sample->AddBuffer(buf.Get());
    if (SUCCEEDED(hr)) *out = sample.Detach();
    return hr;
}

HRESULT VideoEncoder::Submit(ID3D11Texture2D* texture, int64_t pts, int64_t duration) {
    if (!mft_) return E_UNEXPECTED;
    Slot* slot = nullptr;
    for (auto& s : slots_)
        if (s.texture.Get() == texture) slot = &s;
    if (!slot) return E_INVALIDARG;

    ComPtr<IMFSample> sample;
    HRESULT hr = S_OK;
    if (hardware_) {
        ComPtr<IMFMediaBuffer> buf;
        hr = MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), texture, 0, FALSE, &buf);
        if (FAILED(hr)) { slot->busy->store(false); return hr; }
        ComPtr<IMF2DBuffer> b2;
        DWORD len = 0;
        if (SUCCEEDED(buf.As(&b2)) && SUCCEEDED(b2->GetContiguousLength(&len))) buf->SetCurrentLength(len);
        ComPtr<IMFTrackedSample> tracked;
        hr = MFCreateTrackedSample(&tracked);
        if (SUCCEEDED(hr)) hr = tracked.As(&sample);
        if (SUCCEEDED(hr)) hr = sample->AddBuffer(buf.Get());
        if (SUCCEEDED(hr)) {
            auto* releaser = new SlotReleaser(slot->busy);
            hr = tracked->SetAllocator(releaser, nullptr);
            releaser->Release();
        }
        if (FAILED(hr)) { slot->busy->store(false); return hr; }
    } else {
        hr = MakeSoftwareSample(texture, &sample);
        slot->busy->store(false);  // readback done: the texture is free again
        if (FAILED(hr)) return hr;
    }
    sample->SetSampleTime(pts);
    sample->SetSampleDuration(duration);
    ++submitted_;

    if (!async_) return SubmitSample(sample.Get());

    // Asynchronous MFT: input is only accepted after METransformNeedInput.
    pending_.push_back(sample);
    bool dropped = false;
    if (pending_.size() > kMaxPending) {
        pending_.pop_front();  // encoder overload: drop the oldest waiting frame (frees its texture)
        dropped = true;
    }
    while (needInput_ > 0 && !pending_.empty()) {
        --needInput_;
        ComPtr<IMFSample> s = pending_.front();
        pending_.pop_front();
        hr = SubmitSample(s.Get());
        if (FAILED(hr)) return hr;
    }
    return dropped ? S_FALSE : S_OK;
}

HRESULT VideoEncoder::SubmitSample(IMFSample* sample) {
    HRESULT hr = mft_->ProcessInput(inId_, sample, 0);
    if (!async_) {
        if (hr == MF_E_NOTACCEPTING) {
            hr = DrainSyncOutputs();
            if (SUCCEEDED(hr)) hr = mft_->ProcessInput(inId_, sample, 0);
        }
        if (SUCCEEDED(hr)) hr = DrainSyncOutputs();
    }
    return hr;
}

HRESULT VideoEncoder::DrainSyncOutputs() {
    for (int i = 0; i < 64; ++i) {
        bool needMore = false;
        const HRESULT hr = ProcessOneOutput(&needMore);
        if (needMore) return S_OK;
        if (FAILED(hr)) return hr;
    }
    return S_OK;
}

HRESULT VideoEncoder::ProcessOneOutput(bool* needMoreInput) {
    *needMoreInput = false;
    MFT_OUTPUT_DATA_BUFFER ob{};
    ob.dwStreamID = outId_;
    ComPtr<IMFSample> own;
    if (!providesSamples_) {
        ComPtr<IMFMediaBuffer> buf;
        HRESULT hr = MFCreateMemoryBuffer(outBufferSize_, &buf);
        if (SUCCEEDED(hr)) hr = MFCreateSample(&own);
        if (SUCCEEDED(hr)) hr = own->AddBuffer(buf.Get());
        if (FAILED(hr)) return hr;
        ob.pSample = own.Get();
    }
    DWORD status = 0;
    HRESULT hr = mft_->ProcessOutput(0, 1, &ob, &status);
    if (ob.pEvents) ob.pEvents->Release();
    ComPtr<IMFSample> sample;
    if (providesSamples_) sample.Attach(ob.pSample);
    else sample = own;

    if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) { *needMoreInput = true; return S_OK; }
    if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
        ComPtr<IMFMediaType> t;
        hr = mft_->GetOutputAvailableType(outId_, 0, &t);
        if (SUCCEEDED(hr)) hr = mft_->SetOutputType(outId_, t.Get(), 0);
        MFT_OUTPUT_STREAM_INFO info{};
        if (SUCCEEDED(hr) && SUCCEEDED(mft_->GetOutputStreamInfo(outId_, &info))) {
            providesSamples_ = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            outBufferSize_ = std::max<DWORD>(info.cbSize, outBufferSize_);
        }
        return hr;
    }
    if (FAILED(hr)) return hr;
    if (!sample) return S_OK;

    LONGLONG pts = 0, dur = 0;
    sample->GetSampleTime(&pts);
    if (FAILED(sample->GetSampleDuration(&dur)) || dur <= 0) dur = kTicksPerSecond / cfg_.fps;
    UINT32 clean = 0;
    sample->GetUINT32(MFSampleExtension_CleanPoint, &clean);
    ComPtr<IMFMediaBuffer> buf;
    hr = sample->ConvertToContiguousBuffer(&buf);
    if (FAILED(hr)) return hr;
    BYTE* data = nullptr;
    DWORD len = 0;
    hr = buf->Lock(&data, nullptr, &len);
    if (FAILED(hr)) return hr;
    ++produced_;
    if (out_ && len > 0) out_(data, len, pts, dur, clean != 0);
    buf->Unlock();
    return S_OK;
}

HRESULT VideoEncoder::Poll() {
    if (!mft_) return E_UNEXPECTED;
    if (!async_) return S_OK;
    for (int guard = 0; guard < 256; ++guard) {
        ComPtr<IMFMediaEvent> ev;
        HRESULT hr = events_->GetEvent(MF_EVENT_FLAG_NO_WAIT, &ev);
        if (hr == MF_E_NO_EVENTS_AVAILABLE) break;
        if (FAILED(hr)) return hr;
        MediaEventType type = MEUnknown;
        ev->GetType(&type);
        HRESULT evStatus = S_OK;
        ev->GetStatus(&evStatus);
        if (FAILED(evStatus)) return evStatus;
        if (type == METransformNeedInput) {
            if (!pending_.empty()) {
                ComPtr<IMFSample> s = pending_.front();
                pending_.pop_front();
                hr = SubmitSample(s.Get());
                if (FAILED(hr)) return hr;
            } else {
                ++needInput_;
            }
        } else if (type == METransformHaveOutput) {
            bool needMore = false;
            hr = ProcessOneOutput(&needMore);
            if (FAILED(hr)) return hr;
        } else if (type == METransformDrainComplete) {
            drainComplete_ = true;
        } else if (type == MEError) {
            return evStatus == S_OK ? E_FAIL : evStatus;
        }
    }
    return S_OK;
}

HRESULT VideoEncoder::Drain(DWORD timeoutMs) {
    if (!mft_) return E_UNEXPECTED;
    const int64_t deadline = QpcNow100ns() + static_cast<int64_t>(timeoutMs) * 10'000;
    HRESULT hr = S_OK;
    if (async_) {
        // Hand over the frames still waiting for METransformNeedInput first.
        while (!pending_.empty()) {
            hr = Poll();
            if (FAILED(hr)) return hr;
            if (pending_.empty()) break;
            if (QpcNow100ns() > deadline) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            Sleep(1);
        }
    }
    drainComplete_ = false;
    hr = mft_->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    if (FAILED(hr)) return hr;
    if (!async_) {
        for (int i = 0; i < 4096; ++i) {
            bool needMore = false;
            hr = ProcessOneOutput(&needMore);
            if (FAILED(hr)) return hr;
            if (needMore) return S_OK;
        }
        return S_OK;
    }
    while (!drainComplete_) {
        hr = Poll();
        if (FAILED(hr)) return hr;
        if (drainComplete_) break;
        if (QpcNow100ns() > deadline) return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
        Sleep(1);
    }
    return S_OK;
}

std::vector<uint8_t> VideoEncoder::SequenceHeader() const {
    std::vector<uint8_t> out;
    if (!mft_) return out;
    ComPtr<IMFMediaType> t;
    if (FAILED(mft_->GetOutputCurrentType(outId_, &t))) return out;
    UINT32 size = 0;
    if (SUCCEEDED(t->GetBlobSize(MF_MT_MPEG_SEQUENCE_HEADER, &size)) && size > 0 && size < 4096) {
        out.resize(size);
        if (FAILED(t->GetBlob(MF_MT_MPEG_SEQUENCE_HEADER, out.data(), size, nullptr))) out.clear();
    }
    return out;
}

}  // namespace lc
