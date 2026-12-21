#pragma once
// Scales and converts decoded video frames with the D3D11 video processor: NV12 decoder surfaces
// (texture-array slices) to a BGRA swap-chain buffer for preview, or to an NV12 encoder texture for
// export. Aspect ratio is preserved; the rest of the target is filled with the background color.

#include "core/Util.h"

#include <d3d11_4.h>

#include <map>
#include <utility>

namespace lc::edit {

class FrameBlitter {
public:
    Status Initialize(ID3D11Device* device, ID3D11DeviceContext* context);
    // src: a decoded frame (slice `srcSlice` of a texture array or a plain texture); srcRect: the
    // visible picture in it. dst: the whole target texture (BGRA8 or NV12). background: sRGB color.
    HRESULT Blit(ID3D11Texture2D* src, UINT srcSlice, const RECT& srcRect, ID3D11Texture2D* dst, COLORREF background);
    // Drops cached views (call before a swap chain resizes its buffers or textures are freed).
    void ForgetViews();

private:
    HRESULT EnsureProcessor(UINT srcW, UINT srcH, UINT dstW, UINT dstH, DXGI_FORMAT dstFormat);

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11VideoDevice> videoDevice_;
    ComPtr<ID3D11VideoContext> videoContext_;
    ComPtr<ID3D11VideoContext1> videoContext1_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
    UINT srcW_ = 0, srcH_ = 0, dstW_ = 0, dstH_ = 0;
    DXGI_FORMAT dstFormat_ = DXGI_FORMAT_UNKNOWN;
    struct InView { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11VideoProcessorInputView> view; };
    struct OutView { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11VideoProcessorOutputView> view; };
    std::map<std::pair<ID3D11Texture2D*, UINT>, InView> inputs_;
    std::map<ID3D11Texture2D*, OutView> outputs_;
};

// Destination rectangle inside a w x h target for a srcW x srcH picture (centered, aspect kept).
RECT FitPicture(UINT srcW, UINT srcH, UINT w, UINT h);

}  // namespace lc::edit
