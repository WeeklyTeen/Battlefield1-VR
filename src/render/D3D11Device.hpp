#pragma once

#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <string>
#include <cstdint>

namespace bf1vr::render {

using Microsoft::WRL::ComPtr;

class D3D11Device {
public:
    D3D11Device() = default;
    ~D3D11Device() = default;

    // 初始化 D3D11 设备，按需要匹配 OpenXR 要求的 Adapter LUID
    bool Initialize(LUID* requiredAdapterLuid = nullptr, D3D_FEATURE_LEVEL minFeatureLevel = D3D_FEATURE_LEVEL_11_0);

    ID3D11Device* GetDevice() const { return m_device.Get(); }
    ID3D11DeviceContext* GetContext() const { return m_context.Get(); }
    IDXGIAdapter* GetAdapter() const { return m_adapter.Get(); }
    const std::wstring& GetAdapterDescription() const { return m_adapterDesc; }
    LUID GetAdapterLuid() const { return m_luid; }

private:
    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<IDXGIAdapter1> m_adapter;
    std::wstring m_adapterDesc;
    LUID m_luid{ 0, 0 };
};

} // namespace bf1vr::render
