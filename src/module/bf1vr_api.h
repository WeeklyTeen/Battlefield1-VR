#pragma once

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdint.h>

#ifdef BF1VR_EXPORTS
#define BF1VR_API __declspec(dllexport)
#else
#define BF1VR_API __declspec(dllimport)
#endif

#ifdef __cplusplus
extern "C" {
#endif

struct BF1VRHostContext {
    HWND hWnd;
    ID3D11Device* d3d11Device;
    ID3D11DeviceContext* d3d11Context;
    IDXGISwapChain* swapChain;
    uint32_t width;
    uint32_t height;
};

// 宿主显式初始化入口（避开 DllMain Loader Lock）
BF1VR_API bool BF1VR_InitializeForHost(const BF1VRHostContext* context);

// 宿主显式通知窗口大小变更（用于释放和重建资源）
BF1VR_API void BF1VR_OnResize(uint32_t width, uint32_t height);

// 宿主显式安全关闭入口
BF1VR_API void BF1VR_Shutdown();

// 模块版本查询
BF1VR_API const char* BF1VR_GetVersion();

#ifdef __cplusplus
}
#endif
