#include "capture/WgcCapture.h"


#include <dwmapi.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>

#include <algorithm>

namespace lc {

namespace wgc = winrt::Windows::Graphics::Capture;
using winrt::Windows::Foundation::Metadata::ApiInformation;

namespace {

template <class T>
ComPtr<T> SurfaceTexture(winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface const& surface) {
    ComPtr<T> tex;
    auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
    access->GetInterface(IID_PPV_ARGS(&tex));
    return tex;
}

}  // namespace

WgcCapture::~WgcCapture() { Stop(); }

bool WgcCapture::IsSupported() {
    try {
        return wgc::GraphicsCaptureSession::IsSupported();
    } catch (...) {
        return false;
    }
}

Status WgcCapture::StartWindow(std::shared_ptr<D3DContext> d3d, HWND hwnd) {
    if (!IsWindow(hwnd)) return Status::Fail(E_INVALIDARG, L"The game window no longer exists.");
    // Respect applications that exclude themselves from capture (SetWindowDisplayAffinity).
    DWORD affinity = 0;
    if (GetWindowDisplayAffinity(hwnd, &affinity) && affinity != WDA_NONE)
        return Status::Fail(E_ACCESSDENIED, L"This game blocks screen capture (protected content). LiteClip does not "
                                            L"bypass capture protection.");
    try {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(interop->CreateForWindow(hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                      winrt::put_abi(item)));
        window_ = hwnd;
        return StartItem(std::move(d3d), item);
    } catch (const winrt::hresult_error& e) {
        return Status::Fail(e.code(), L"Windows cannot capture this window: " + std::wstring(e.message()));
    }
}

Status WgcCapture::StartMonitor(std::shared_ptr<D3DContext> d3d, HMONITOR monitor) {
    try {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{nullptr};
        winrt::check_hresult(interop->CreateForMonitor(monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                       winrt::put_abi(item)));
        window_ = nullptr;
        return StartItem(std::move(d3d), item);
    } catch (const winrt::hresult_error& e) {
        return Status::Fail(e.code(), L"Windows cannot capture this display: " + std::wstring(e.message()));
    }
}

Status WgcCapture::StartItem(std::shared_ptr<D3DContext> d3d, wgc::GraphicsCaptureItem item) {
    if (!IsSupported()) return Status::Fail(E_NOTIMPL, L"Windows Graphics Capture is not supported on this system.");
    d3d_ = std::move(d3d);
    item_ = item;
    const auto size = item_.Size();
    if (size.Width <= 0 || size.Height <= 0) return Status::Fail(E_FAIL, L"The capture target has no visible area.");
    try {
        // Ask once for borderless capture (Windows 11). Unpackaged desktop apps are allowed; if the
        // request is unavailable the OS draws its yellow capture border instead.
        static const bool borderAllowed = [] {
            try {
                if (!ApiInformation::IsTypePresent(L"Windows.Graphics.Capture.GraphicsCaptureAccess")) return false;
                const auto r = wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
                return r == winrt::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus::Allowed;
            } catch (...) {
                return false;
            }
        }();

        pool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            d3d_->WinrtDevice(), winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, size);
        poolSize_ = {size.Width, size.Height};
        session_ = pool_.CreateCaptureSession(item_);
        session_.IsCursorCaptureEnabled(true);
        if (borderAllowed && ApiInformation::IsPropertyPresent(L"Windows.Graphics.Capture.GraphicsCaptureSession",
                                                               L"IsBorderRequired"))
            session_.IsBorderRequired(false);
        // GraphicsCaptureSession.MinUpdateInterval is deliberately not used: measured on the reference
        // machine it raised the game's frame-time cost (9.6% vs 7.8% fps impact, docs/BENCHMARKS.md).
        frameToken_ = pool_.FrameArrived([this](auto const& p, auto const&) { OnFrameArrived(p); });
        closedToken_ = item_.Closed([this](auto const&, auto const&) {
            std::function<void()> cb;
            {
                std::lock_guard lock(mutex_);
                cb = closed_;
            }
            if (cb) cb();
        });
        session_.StartCapture();
    } catch (const winrt::hresult_error& e) {
        Stop();
        return Status::Fail(e.code(), L"Cannot start screen capture: " + std::wstring(e.message()));
    }
    return Status::Ok();
}

void WgcCapture::Stop() {
    try {
        if (pool_ && frameToken_) pool_.FrameArrived(frameToken_);
        if (item_ && closedToken_) item_.Closed(closedToken_);
    } catch (...) {
    }
    frameToken_ = {};
    closedToken_ = {};
    try {
        if (session_) session_.Close();
        if (pool_) pool_.Close();
    } catch (...) {
    }
    session_ = nullptr;
    pool_ = nullptr;
    item_ = nullptr;
    std::lock_guard lock(mutex_);
    latest_.Reset();
    haveFrame_ = false;
    closed_ = nullptr;
}

void WgcCapture::SetClosedCallback(std::function<void()> cb) {
    std::lock_guard lock(mutex_);
    closed_ = std::move(cb);
}

SIZE WgcCapture::ContentSize() const {
    std::lock_guard lock(mutex_);
    return contentSize_;
}

RECT WgcCapture::ComputeWindowCrop(uint32_t contentW, uint32_t contentH) {
    RECT full{0, 0, static_cast<LONG>(contentW), static_cast<LONG>(contentH)};
    if (!window_) return full;
    RECT frame{};
    if (FAILED(DwmGetWindowAttribute(window_, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) return full;
    RECT client{};
    if (!GetClientRect(window_, &client)) return full;
    POINT tl{client.left, client.top};
    if (!ClientToScreen(window_, &tl)) return full;
    RECT crop{tl.x - frame.left, tl.y - frame.top, tl.x - frame.left + (client.right - client.left),
              tl.y - frame.top + (client.bottom - client.top)};
    crop.left = std::clamp<LONG>(crop.left, 0, full.right);
    crop.top = std::clamp<LONG>(crop.top, 0, full.bottom);
    crop.right = std::clamp<LONG>(crop.right, crop.left, full.right);
    crop.bottom = std::clamp<LONG>(crop.bottom, crop.top, full.bottom);
    if (crop.right - crop.left < 16 || crop.bottom - crop.top < 16) return full;
    return crop;
}

void WgcCapture::OnFrameArrived(wgc::Direct3D11CaptureFramePool const& pool) {
    try {
        auto frame = pool.TryGetNextFrame();
        if (!frame) return;
        // When the game presents faster than this handler runs, frames queue up in the pool: keep
        // only the newest one, so each burst costs one GPU copy and the copy is never stale.
        for (auto next = pool.TryGetNextFrame(); next; next = pool.TryGetNextFrame()) {
            frame.Close();
            frame = next;
        }
        const auto cs = frame.ContentSize();
        if (cs.Width <= 0 || cs.Height <= 0) return;  // minimized window
        bool recreate = false;
        {
            auto src = SurfaceTexture<ID3D11Texture2D>(frame.Surface());
            if (!src) return;
            D3D11_TEXTURE2D_DESC sd{};
            src->GetDesc(&sd);
            const uint32_t w = std::min<uint32_t>(static_cast<uint32_t>(cs.Width), sd.Width);
            const uint32_t h = std::min<uint32_t>(static_cast<uint32_t>(cs.Height), sd.Height);

            std::lock_guard lock(mutex_);
            if (!latest_) {
                D3D11_TEXTURE2D_DESC d{};
                d.Width = w;
                d.Height = h;
                d.MipLevels = 1;
                d.ArraySize = 1;
                d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                d.SampleDesc.Count = 1;
                d.Usage = D3D11_USAGE_DEFAULT;
                d.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
                HRESULT hr = d3d_->Device()->CreateTexture2D(&d, nullptr, &latest_);
                if (FAILED(hr)) { lastError_ = hr; return; }
            }
            D3D11_TEXTURE2D_DESC ld{};
            latest_->GetDesc(&ld);
            if (ld.Width != w || ld.Height != h) {
                latest_.Reset();  // recreated on the next frame at the new size
                recreate = true;
            } else {
                const D3D11_BOX box{0, 0, 0, w, h, 1};
                d3d_->Context()->CopySubresourceRegion(latest_.Get(), 0, 0, 0, 0, src.Get(), 0, &box);
                contentSize_ = {static_cast<LONG>(w), static_cast<LONG>(h)};
                const int64_t now = QpcNow100ns();
                if (!haveFrame_ || now - lastCropUpdate_ > 2'500'000) {  // refresh the client crop every 250 ms
                    crop_ = ComputeWindowCrop(w, h);
                    lastCropUpdate_ = now;
                }
                haveFrame_ = true;
                framesArrived_.fetch_add(1);
            }
            if (cs.Width != poolSize_.cx || cs.Height != poolSize_.cy) recreate = true;
        }
        frame.Close();
        if (recreate) {
            pool.Recreate(d3d_->WinrtDevice(), winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                          2, cs);
            std::lock_guard lock(mutex_);
            poolSize_ = {cs.Width, cs.Height};
            lastCropUpdate_ = 0;
        }
        const HRESULT removed = d3d_->DeviceRemovedReason();
        if (FAILED(removed)) lastError_ = removed;
    } catch (const winrt::hresult_error& e) {
        lastError_ = e.code();
    }
}

bool WgcCapture::WithLatest(const std::function<void(ID3D11Texture2D*, const RECT&)>& fn) {
    std::lock_guard lock(mutex_);
    if (!haveFrame_ || !latest_) return false;
    fn(latest_.Get(), crop_);
    return true;
}

}  // namespace lc
