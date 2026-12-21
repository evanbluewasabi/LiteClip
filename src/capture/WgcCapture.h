#pragma once
// Windows Graphics Capture of one window or one monitor. Frames arrive on a system thread; the
// newest one is copied (GPU-to-GPU) into a stable texture that the frame pump samples at the
// output frame rate. Uses only documented WinRT APIs: no hooks, no injection, no drivers.

#include "capture/D3DContext.h"

#include <winrt/Windows.Graphics.Capture.h>

#include <atomic>
#include <functional>
#include <mutex>

namespace lc {

class WgcCapture {
public:
    WgcCapture() = default;
    ~WgcCapture();
    WgcCapture(const WgcCapture&) = delete;
    WgcCapture& operator=(const WgcCapture&) = delete;

    static bool IsSupported();

    // Window capture crops to the client area (no title bar / borders).
    Status StartWindow(std::shared_ptr<D3DContext> d3d, HWND hwnd);
    Status StartMonitor(std::shared_ptr<D3DContext> d3d, HMONITOR monitor);
    void Stop();

    // Called (from a WinRT thread) when the target disappears: window closed, monitor removed.
    void SetClosedCallback(std::function<void()> cb);

    // Runs fn with the newest frame under the capture lock. Returns false if no frame arrived yet.
    bool WithLatest(const std::function<void(ID3D11Texture2D* tex, const RECT& crop)>& fn);

    uint64_t FramesArrived() const { return framesArrived_.load(); }
    SIZE ContentSize() const;
    // Most recent per-frame error (e.g. device removed) or S_OK.
    HRESULT LastError() const { return lastError_.load(); }

private:
    Status StartItem(std::shared_ptr<D3DContext> d3d, winrt::Windows::Graphics::Capture::GraphicsCaptureItem item);
    void OnFrameArrived(winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool const& pool);
    RECT ComputeWindowCrop(uint32_t contentW, uint32_t contentH);

    std::shared_ptr<D3DContext> d3d_;
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem item_{nullptr};
    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool pool_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session_{nullptr};
    winrt::event_token frameToken_{};
    winrt::event_token closedToken_{};

    mutable std::mutex mutex_;
    ComPtr<ID3D11Texture2D> latest_;
    RECT crop_{};
    SIZE poolSize_{};
    SIZE contentSize_{};
    HWND window_ = nullptr;
    int64_t lastCropUpdate_ = 0;
    bool haveFrame_ = false;
    std::function<void()> closed_;
    std::atomic<uint64_t> framesArrived_{0};
    std::atomic<HRESULT> lastError_{S_OK};
};

}  // namespace lc
