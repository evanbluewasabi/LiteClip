#include "capture/VideoScaler.h"

#include "core/Log.h"

#include <algorithm>

namespace lc {

RECT VideoScaler::FitRect(uint32_t srcW, uint32_t srcH, uint32_t outW, uint32_t outH) {
    RECT r{0, 0, static_cast<LONG>(outW), static_cast<LONG>(outH)};
    if (srcW == 0 || srcH == 0) return r;
    // Compare aspect ratios with integer math: srcW/srcH vs outW/outH.
    const uint64_t a = static_cast<uint64_t>(srcW) * outH;
    const uint64_t b = static_cast<uint64_t>(outW) * srcH;
    uint32_t w = outW, h = outH;
    if (a > b) {
        h = static_cast<uint32_t>((static_cast<uint64_t>(outW) * srcH + srcW / 2) / srcW);  // wider: letterbox
    } else if (a < b) {
        w = static_cast<uint32_t>((static_cast<uint64_t>(outH) * srcW + srcH / 2) / srcH);  // taller: pillarbox
    }
    w = std::max<uint32_t>(2, std::min(w, outW) & ~1u);
    h = std::max<uint32_t>(2, std::min(h, outH) & ~1u);
    r.left = static_cast<LONG>(((outW - w) / 2) & ~1u);
    r.top = static_cast<LONG>(((outH - h) / 2) & ~1u);
    r.right = r.left + static_cast<LONG>(w);
    r.bottom = r.top + static_cast<LONG>(h);
    return r;
}

Status VideoScaler::Initialize(std::shared_ptr<D3DContext> d3d, uint32_t outWidth, uint32_t outHeight, uint32_t fps) {
    d3d_ = std::move(d3d);
    outW_ = outWidth;
    outH_ = outHeight;
    fps_ = fps;
    HRESULT hr = d3d_->Device()->QueryInterface(IID_PPV_ARGS(&videoDevice_));
    if (SUCCEEDED(hr)) hr = d3d_->Context()->QueryInterface(IID_PPV_ARGS(&videoContext_));
    if (FAILED(hr)) return Status::Fail(hr, L"The GPU does not expose a video processor: " + HrToString(hr));
    videoContext_.As(&videoContext1_);
    hr = EnsureProcessor(outW_, outH_);
    if (FAILED(hr)) return Status::Fail(hr, L"Cannot create the GPU scaler: " + HrToString(hr));
    return Status::Ok();
}

HRESULT VideoScaler::EnsureProcessor(uint32_t srcW, uint32_t srcH) {
    if (processor_ && srcW == srcW_ && srcH == srcH_) return S_OK;
    processor_.Reset();
    enumerator_.Reset();
    inputViews_.clear();
    outputViews_.clear();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = {fps_, 1};
    cd.InputWidth = srcW;
    cd.InputHeight = srcH;
    cd.OutputFrameRate = {fps_, 1};
    cd.OutputWidth = outW_;
    cd.OutputHeight = outH_;
    cd.Usage = D3D11_VIDEO_USAGE_OPTIMAL_SPEED;
    HRESULT hr = videoDevice_->CreateVideoProcessorEnumerator(&cd, &enumerator_);
    if (FAILED(hr)) return hr;
    UINT support = 0;
    if (FAILED(enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_B8G8R8A8_UNORM, &support)) ||
        !(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT))
        return DXGI_ERROR_UNSUPPORTED;
    support = 0;
    if (FAILED(enumerator_->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &support)) ||
        !(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT))
        return DXGI_ERROR_UNSUPPORTED;
    hr = videoDevice_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
    if (FAILED(hr)) return hr;

    ID3D11VideoProcessor* p = processor_.Get();
    videoContext_->VideoProcessorSetStreamFrameFormat(p, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    videoContext_->VideoProcessorSetStreamAutoProcessingMode(p, 0, FALSE);
    videoContext_->VideoProcessorSetStreamOutputRate(p, 0, D3D11_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL, FALSE, nullptr);
    if (videoContext1_) {
        videoContext1_->VideoProcessorSetStreamColorSpace1(p, 0, DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
        videoContext1_->VideoProcessorSetOutputColorSpace1(p, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{};
        in.RGB_Range = 0;  // full range RGB
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
        outCs.YCbCr_Matrix = 1;  // BT.709
        outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        videoContext_->VideoProcessorSetStreamColorSpace(p, 0, &in);
        videoContext_->VideoProcessorSetOutputColorSpace(p, &outCs);
    }
    D3D11_VIDEO_COLOR black{};
    black.YCbCr = {0.0625f, 0.5f, 0.5f, 1.0f};
    videoContext_->VideoProcessorSetOutputBackgroundColor(p, TRUE, &black);
    const RECT target{0, 0, static_cast<LONG>(outW_), static_cast<LONG>(outH_)};
    videoContext_->VideoProcessorSetOutputTargetRect(p, TRUE, &target);
    srcW_ = srcW;
    srcH_ = srcH;
    return S_OK;
}

HRESULT VideoScaler::CreateOutputTexture(ID3D11Texture2D** out) const {
    D3D11_TEXTURE2D_DESC d{};
    d.Width = outW_;
    d.Height = outH_;
    d.MipLevels = 1;
    d.ArraySize = 1;
    d.Format = DXGI_FORMAT_NV12;
    d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_RENDER_TARGET;
    return d3d_->Device()->CreateTexture2D(&d, nullptr, out);
}

void VideoScaler::ForgetTexture(ID3D11Texture2D* tex) {
    inputViews_.erase(tex);
    outputViews_.erase(tex);
}

HRESULT VideoScaler::Convert(ID3D11Texture2D* src, const RECT& crop, ID3D11Texture2D* dst) {
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    HRESULT hr = EnsureProcessor(sd.Width, sd.Height);
    if (FAILED(hr)) return hr;

    auto in = inputViews_.find(src);
    if (in == inputViews_.end()) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC vd{};
        vd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11VideoProcessorInputView> view;
        hr = videoDevice_->CreateVideoProcessorInputView(src, enumerator_.Get(), &vd, &view);
        if (FAILED(hr)) return hr;
        if (inputViews_.size() > 8) inputViews_.clear();  // bounded cache
        in = inputViews_.emplace(src, InView{src, view}).first;
    }
    auto out = outputViews_.find(dst);
    if (out == outputViews_.end()) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC vd{};
        vd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11VideoProcessorOutputView> view;
        hr = videoDevice_->CreateVideoProcessorOutputView(dst, enumerator_.Get(), &vd, &view);
        if (FAILED(hr)) return hr;
        if (outputViews_.size() > 32) outputViews_.clear();
        out = outputViews_.emplace(dst, OutView{dst, view}).first;
    }

    RECT source = crop;
    source.left = std::clamp<LONG>(source.left, 0, static_cast<LONG>(sd.Width));
    source.top = std::clamp<LONG>(source.top, 0, static_cast<LONG>(sd.Height));
    source.right = std::clamp<LONG>(source.right, source.left, static_cast<LONG>(sd.Width));
    source.bottom = std::clamp<LONG>(source.bottom, source.top, static_cast<LONG>(sd.Height));
    if (source.right - source.left < 2 || source.bottom - source.top < 2)
        source = RECT{0, 0, static_cast<LONG>(sd.Width), static_cast<LONG>(sd.Height)};
    const RECT dest = FitRect(static_cast<uint32_t>(source.right - source.left),
                              static_cast<uint32_t>(source.bottom - source.top), outW_, outH_);

    ID3D11VideoProcessor* p = processor_.Get();
    videoContext_->VideoProcessorSetStreamSourceRect(p, 0, TRUE, &source);
    videoContext_->VideoProcessorSetStreamDestRect(p, 0, TRUE, &dest);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = in->second.view.Get();
    return videoContext_->VideoProcessorBlt(p, out->second.view.Get(), 0, 1, &stream);
}

}  // namespace lc
