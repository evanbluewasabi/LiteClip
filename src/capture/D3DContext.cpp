#include "capture/D3DContext.h"

#include "core/Log.h"

#include <windows.graphics.directx.direct3d11.interop.h>

namespace lc {

Status D3DContext::Create(std::shared_ptr<D3DContext>* out) {
    auto ctx = std::shared_ptr<D3DContext>(new D3DContext());

    ComPtr<IDXGIFactory6> factory;
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return Status::Fail(hr, L"DXGI is unavailable: " + HrToString(hr));

    ComPtr<IDXGIAdapter1> adapter;
    hr = factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter));
    if (FAILED(hr)) return Status::Fail(hr, L"No graphics adapter found: " + HrToString(hr));
    DXGI_ADAPTER_DESC1 desc{};
    adapter->GetDesc1(&desc);
    if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
        return Status::Fail(DXGI_ERROR_UNSUPPORTED, L"Only a software graphics adapter is available.");
    ctx->luid_ = desc.AdapterLuid;
    ctx->vendorId_ = desc.VendorId;
    ctx->adapterName_ = desc.Description;
    adapter.As(&ctx->adapter_);

    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, flags, levels, ARRAYSIZE(levels),
                           D3D11_SDK_VERSION, &ctx->device_, nullptr, &ctx->context_);
    if (FAILED(hr)) return Status::Fail(hr, L"Cannot create a Direct3D 11 device: " + HrToString(hr));

    // Capture callbacks, the frame pump and the encoder all use the immediate context.
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(ctx->context_.As(&mt))) mt->SetMultithreadProtected(TRUE);

    UINT token = 0;
    hr = MFCreateDXGIDeviceManager(&token, &ctx->manager_);
    if (SUCCEEDED(hr)) hr = ctx->manager_->ResetDevice(ctx->device_.Get(), token);
    if (FAILED(hr)) return Status::Fail(hr, L"Cannot share the GPU with Media Foundation: " + HrToString(hr));

    ComPtr<IDXGIDevice> dxgiDevice;
    ctx->device_.As(&dxgiDevice);
    winrt::com_ptr<::IInspectable> inspectable;
    hr = CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.Get(), inspectable.put());
    if (FAILED(hr)) return Status::Fail(hr, L"Cannot create the capture device: " + HrToString(hr));
    ctx->winrtDevice_ = inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();

    log::Info(L"GPU: " + ctx->adapterName_);
    *out = std::move(ctx);
    return Status::Ok();
}

D3DContext::~D3DContext() {
    if (winrtDevice_) {
        try { winrtDevice_.Close(); } catch (...) {}
    }
}

uint64_t D3DContext::LocalVideoMemoryUsage() const {
    if (!adapter_) return 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (FAILED(adapter_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return 0;
    return info.CurrentUsage;
}

}  // namespace lc
