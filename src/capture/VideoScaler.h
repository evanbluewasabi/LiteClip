#pragma once
// GPU scaling + colour conversion with the D3D11 video processor: BGRA capture texture ->
// NV12 encoder input, aspect ratio preserved with black letter/pillarboxing, BT.709 limited range.

#include "capture/D3DContext.h"

#include <unordered_map>

namespace lc {

class VideoScaler {
public:
    Status Initialize(std::shared_ptr<D3DContext> d3d, uint32_t outWidth, uint32_t outHeight, uint32_t fps);
    // Scales the crop rectangle of src (BGRA8) into dst (NV12, outWidth x outHeight).
    HRESULT Convert(ID3D11Texture2D* src, const RECT& crop, ID3D11Texture2D* dst);
    // Creates an NV12 texture suitable as both scaler output and encoder input.
    HRESULT CreateOutputTexture(ID3D11Texture2D** out) const;
    // Drops cached views for textures that are about to be destroyed.
    void ForgetTexture(ID3D11Texture2D* tex);

    // Destination rectangle inside an outW x outH frame for a srcW x srcH image (centered, even).
    static RECT FitRect(uint32_t srcW, uint32_t srcH, uint32_t outW, uint32_t outH);

private:
    HRESULT EnsureProcessor(uint32_t srcW, uint32_t srcH);

    std::shared_ptr<D3DContext> d3d_;
    ComPtr<ID3D11VideoDevice> videoDevice_;
    ComPtr<ID3D11VideoContext> videoContext_;
    ComPtr<ID3D11VideoContext1> videoContext1_;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator_;
    ComPtr<ID3D11VideoProcessor> processor_;
    uint32_t outW_ = 0, outH_ = 0, fps_ = 60;
    uint32_t srcW_ = 0, srcH_ = 0;
    // Views are cached per texture; each entry also holds a reference to its texture so a freed
    // texture's address can never be reused while a stale view for it is cached.
    struct InView { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11VideoProcessorInputView> view; };
    struct OutView { ComPtr<ID3D11Texture2D> tex; ComPtr<ID3D11VideoProcessorOutputView> view; };
    std::unordered_map<ID3D11Texture2D*, InView> inputViews_;
    std::unordered_map<ID3D11Texture2D*, OutView> outputViews_;
};

}  // namespace lc
