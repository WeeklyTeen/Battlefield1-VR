#include "D3D11Device.hpp"
#include <iostream>
#include <vector>

namespace bf1vr::render {

bool D3D11Device::Initialize(LUID* requiredAdapterLuid, D3D_FEATURE_LEVEL minFeatureLevel) {
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        std::cerr << "[D3D11Device] Failed to create DXGI factory. HR: " << std::hex << hr << std::dec << std::endl;
        return false;
    }

    ComPtr<IDXGIAdapter1> selectedAdapter;
    ComPtr<IDXGIAdapter1> currentAdapter;

    for (UINT i = 0; factory->EnumAdapters1(i, &currentAdapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 desc;
        currentAdapter->GetDesc1(&desc);

        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
            continue;
        }

        if (requiredAdapterLuid) {
            if (desc.AdapterLuid.LowPart == requiredAdapterLuid->LowPart &&
                desc.AdapterLuid.HighPart == requiredAdapterLuid->HighPart) {
                selectedAdapter = currentAdapter;
                m_adapterDesc = desc.Description;
                m_luid = desc.AdapterLuid;
                std::wcout << L"[D3D11Device] Matched requested OpenXR adapter: " << m_adapterDesc << std::endl;
                break;
            }
        } else {
            // 没有指定时，选择枚举到的第一个硬件适配器
            selectedAdapter = currentAdapter;
            m_adapterDesc = desc.Description;
            m_luid = desc.AdapterLuid;
            std::wcout << L"[D3D11Device] Selected default hardware adapter: " << m_adapterDesc << std::endl;
            break;
        }
    }

    if (!selectedAdapter) {
        std::cerr << "[D3D11Device] Could not find a suitable DXGI adapter matching requirements." << std::endl;
        return false;
    }

    m_adapter = selectedAdapter;

    UINT creationFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(_DEBUG)
    creationFlags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    std::vector<D3D_FEATURE_LEVEL> featureLevels = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };

    // 过滤掉低于 minFeatureLevel 的等级
    std::vector<D3D_FEATURE_LEVEL> validLevels;
    for (auto lvl : featureLevels) {
        if (lvl >= minFeatureLevel) {
            validLevels.push_back(lvl);
        }
    }

    D3D_FEATURE_LEVEL obtainedLevel;
    hr = D3D11CreateDevice(
        m_adapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN, // 使用明确传入的 adapter 时必须指定 D3D_DRIVER_TYPE_UNKNOWN
        nullptr,
        creationFlags,
        validLevels.data(),
        static_cast<UINT>(validLevels.size()),
        D3D11_SDK_VERSION,
        &m_device,
        &obtainedLevel,
        &m_context
    );

#if defined(_DEBUG)
    if (FAILED(hr)) {
        // 调试层可能未在用户系统安装，降级重试
        creationFlags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = D3D11CreateDevice(
            m_adapter.Get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            creationFlags,
            validLevels.data(),
            static_cast<UINT>(validLevels.size()),
            D3D11_SDK_VERSION,
            &m_device,
            &obtainedLevel,
            &m_context
        );
    }
#endif

    if (FAILED(hr)) {
        std::cerr << "[D3D11Device] D3D11CreateDevice failed. HR: " << std::hex << hr << std::dec << std::endl;
        return false;
    }

    std::cout << "[D3D11Device] D3D11 Device initialized successfully. Feature level: 0x"
              << std::hex << obtainedLevel << std::dec << std::endl;
    return true;
}

} // namespace bf1vr::render
