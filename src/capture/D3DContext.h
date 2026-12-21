#pragma once
// One Direct3D 11 device shared by capture, GPU scaling and the hardware encoder, so frames stay
// in GPU memory from capture to encode (no readback on the hardware path).

#include "core/Util.h"

#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <mfobjects.h>
#include <mfapi.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <memory>
#include <string>

namespace lc {

class D3DContext {
public:
    // Creates the device on the high-performance adapter (the discrete GPU on hybrid systems).
    static Status Create(std::shared_ptr<D3DContext>* out);

    ID3D11Device* Device() const { return device_.Get(); }
    ID3D11DeviceContext* Context() const { return context_.Get(); }
    IMFDXGIDeviceManager* DeviceManager() const { return manager_.Get(); }
    const winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice& WinrtDevice() const { return winrtDevice_; }
    LUID AdapterLuid() const { return luid_; }
    const std::wstring& AdapterName() const { return adapterName_; }
    UINT VendorId() const { return vendorId_; }

    // S_OK while the device is healthy; otherwise the DXGI removal reason (e.g. driver reset).
    HRESULT DeviceRemovedReason() const { return device_->GetDeviceRemovedReason(); }
    // Bytes of dedicated GPU memory this process uses on the adapter (0 if unavailable).
    uint64_t LocalVideoMemoryUsage() const;

    D3DContext(const D3DContext&) = delete;
    D3DContext& operator=(const D3DContext&) = delete;
    ~D3DContext();

private:
    D3DContext() = default;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IMFDXGIDeviceManager> manager_;
    ComPtr<IDXGIAdapter3> adapter_;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice winrtDevice_{nullptr};
    LUID luid_{};
    UINT vendorId_ = 0;
    std::wstring adapterName_;
};

}  // namespace lc
