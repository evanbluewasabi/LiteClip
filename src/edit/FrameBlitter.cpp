#include "edit/FrameBlitter.h"

#include <algorithm>

namespace lc::edit {

RECT FitPicture(UINT srcW, UINT srcH, UINT w, UINT h) {
    RECT r{0, 0, static_cast<LONG>(w), static_cast<LONG>(h)};
    if (srcW == 0 || srcH == 0 || w == 0 || h == 0) return r;
    const uint64_t a = static_cast<uint64_t>(srcW) * h, b = static_cast<uint64_t>(w) * srcH;
    UINT fw = w, fh = h;
    if (a > b) fh = static_cast<UINT>((static_cast<uint64_t>(w) * srcH + srcW / 2) / srcW);
    else if (a < b) fw = static_cast<UINT>((static_cast<uint64_t>(h) * srcW + srcH / 2) / srcH);
    fw = std::max<UINT>(2, std::min(fw, w) & ~1u);
    fh = std::max<UINT>(2, std::min(fh, h) & ~1u);
    r.left = static_cast<LONG>(((w - fw) / 2) & ~1u);
    r.top = static_cast<LONG>(((h - fh) / 2) & ~1u);
    r.right = r.left + static_cast<LONG>(fw);
    r.bottom = r.top + static_cast<LONG>(fh);
    return r;
}

Status FrameBlitter::Initialize(ID3D11Device* device, ID3D11DeviceContext* context) {
    device_ = device;
    HRESULT hr = device->QueryInterface(IID_PPV_ARGS(&videoDevice_));
    if (SUCCEEDED(hr)) hr = context->QueryInterface(IID_PPV_ARGS(&videoContext_));
    if (FAILED(hr)) return Status::Fail(hr, L"The GPU does not expose a video processor: " + HrToString(hr));
    videoContext_.As(&videoContext1_);
    return Status::Ok();
}

void FrameBlitter::ForgetViews() {
    inputs_.clear();
    outputs_.clear();
}

HRESULT FrameBlitter::EnsureProcessor(UINT srcW, UINT srcH, UINT dstW, UINT dstH, DXGI_FORMAT dstFormat) {
    if (processor_ && srcW == srcW_ && srcH == srcH_ && dstW == dstW_ && dstH == dstH_ && dstFormat == dstFormat_) return S_OK;
    processor_.Reset();
    enumerator_.Reset();
    ForgetViews();
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate = {60, 1};
    cd.InputWidth = srcW;
    cd.InputHeight = srcH;
    cd.OutputFrameRate = {60, 1};
    cd.OutputWidth = dstW;
    cd.OutputHeight = dstH;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    HRESULT hr = videoDevice_->CreateVideoProcessorEnumerator(&cd, &enumerator_);
    if (FAILED(hr)) return hr;
    UINT support = 0;
    if (FAILED(enumerator_->CheckVideoProcessorFormat(dstFormat, &support)) ||
        !(support & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT))
        return DXGI_ERROR_UNSUPPORTED;
    hr = videoDevice_->CreateVideoProcessor(enumerator_.Get(), 0, &processor_);
    if (FAILED(hr)) return hr;
    ID3D11VideoProcessor* p = processor_.Get();
    videoContext_->VideoProcessorSetStreamFrameFormat(p, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    videoContext_->VideoProcessorSetStreamAutoProcessingMode(p, 0, FALSE);
    videoContext_->VideoProcessorSetStreamOutputRate(p, 0, D3D11_VIDEO_PROCESSOR_OUTPUT_RATE_NORMAL, FALSE, nullptr);
    const bool rgbOut = dstFormat != DXGI_FORMAT_NV12;
    if (videoContext1_) {
        // LiteClip (and nearly all H.264) video is BT.709 limited range.
        videoContext1_->VideoProcessorSetStreamColorSpace1(p, 0, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
        videoContext1_->VideoProcessorSetOutputColorSpace1(
            p, rgbOut ? DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709 : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
    } else {
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{};
        in.YCbCr_Matrix = 1;
        in.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        D3D11_VIDEO_PROCESSOR_COLOR_SPACE outCs{};
        outCs.RGB_Range = 0;
        outCs.YCbCr_Matrix = 1;
        outCs.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
        videoContext_->VideoProcessorSetStreamColorSpace(p, 0, &in);
        videoContext_->VideoProcessorSetOutputColorSpace(p, &outCs);
    }
    const RECT target{0, 0, static_cast<LONG>(dstW), static_cast<LONG>(dstH)};
    videoContext_->VideoProcessorSetOutputTargetRect(p, TRUE, &target);
    srcW_ = srcW;
    srcH_ = srcH;
    dstW_ = dstW;
    dstH_ = dstH;
    dstFormat_ = dstFormat;
    return S_OK;
}

HRESULT FrameBlitter::Blit(ID3D11Texture2D* src, UINT srcSlice, const RECT& srcRect, ID3D11Texture2D* dst,
                           COLORREF background) {
    if (!src || !dst || !videoDevice_) return E_POINTER;
    D3D11_TEXTURE2D_DESC sd{}, dd{};
    src->GetDesc(&sd);
    dst->GetDesc(&dd);
    HRESULT hr = EnsureProcessor(sd.Width, sd.Height, dd.Width, dd.Height, dd.Format);
    if (FAILED(hr)) return hr;

    const auto key = std::make_pair(src, srcSlice);
    auto in = inputs_.find(key);
    if (in == inputs_.end()) {
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC vd{};
        vd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        vd.Texture2D.ArraySlice = srcSlice;
        ComPtr<ID3D11VideoProcessorInputView> view;
        hr = videoDevice_->CreateVideoProcessorInputView(src, enumerator_.Get(), &vd, &view);
        if (FAILED(hr)) return hr;
        if (inputs_.size() > 64) inputs_.clear();  // decoder pools are small; bound the cache anyway
        in = inputs_.emplace(key, InView{src, view}).first;
    }
    auto out = outputs_.find(dst);
    if (out == outputs_.end()) {
        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC vd{};
        vd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ComPtr<ID3D11VideoProcessorOutputView> view;
        hr = videoDevice_->CreateVideoProcessorOutputView(dst, enumerator_.Get(), &vd, &view);
        if (FAILED(hr)) return hr;
        if (outputs_.size() > 16) outputs_.clear();
        out = outputs_.emplace(dst, OutView{dst, view}).first;
    }

    RECT source = srcRect;
    source.left = std::clamp<LONG>(source.left, 0, static_cast<LONG>(sd.Width));
    source.top = std::clamp<LONG>(source.top, 0, static_cast<LONG>(sd.Height));
    source.right = std::clamp<LONG>(source.right, source.left, static_cast<LONG>(sd.Width));
    source.bottom = std::clamp<LONG>(source.bottom, source.top, static_cast<LONG>(sd.Height));
    if (source.right - source.left < 2 || source.bottom - source.top < 2)
        source = RECT{0, 0, static_cast<LONG>(sd.Width), static_cast<LONG>(sd.Height)};
    const RECT dest = FitPicture(static_cast<UINT>(source.right - source.left), static_cast<UINT>(source.bottom - source.top),
                                 dd.Width, dd.Height);

    ID3D11VideoProcessor* p = processor_.Get();
    D3D11_VIDEO_COLOR bg{};
    const float r = GetRValue(background) / 255.0f, g = GetGValue(background) / 255.0f, b = GetBValue(background) / 255.0f;
    if (dd.Format == DXGI_FORMAT_NV12) {
        // BT.709 limited range.
        const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
        bg.YCbCr = {16.0f / 255 + y * 219.0f / 255, 128.0f / 255 + (b - y) / 1.8556f * 224.0f / 255,
                    128.0f / 255 + (r - y) / 1.5748f * 224.0f / 255, 1.0f};
        videoContext_->VideoProcessorSetOutputBackgroundColor(p, TRUE, &bg);
    } else {
        bg.RGBA = {r, g, b, 1.0f};
        videoContext_->VideoProcessorSetOutputBackgroundColor(p, FALSE, &bg);
    }
    videoContext_->VideoProcessorSetStreamSourceRect(p, 0, TRUE, &source);
    videoContext_->VideoProcessorSetStreamDestRect(p, 0, TRUE, &dest);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = in->second.view.Get();
    return videoContext_->VideoProcessorBlt(p, out->second.view.Get(), 0, 1, &stream);
}

}  // namespace lc::edit
