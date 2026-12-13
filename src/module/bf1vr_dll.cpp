#define BF1VR_EXPORTS
#include "bf1vr_api.h"
#include <MinHook.h>
#include <iostream>
#include <atomic>
#include <mutex>
#include <cstdint>

static HMODULE g_hModule = nullptr;
static std::atomic<bool> g_initialized{ false };
static std::mutex g_stateMutex;
static BF1VRHostContext g_hostContext{};

// 原函数指针类型定义
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D11_Present)(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags);
typedef HRESULT (STDMETHODCALLTYPE *PFN_D3D11_ResizeBuffers)(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);

static PFN_D3D11_Present g_origPresent = nullptr;
static PFN_D3D11_ResizeBuffers g_origResizeBuffers = nullptr;
static std::atomic<uint64_t> g_hookedPresentFrameCount{ 0 };

// 拦截 IDXGISwapChain::Present
static HRESULT STDMETHODCALLTYPE Hooked_Present(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    uint64_t frame = ++g_hookedPresentFrameCount;
    if (frame % 30 == 0) {
        std::cout << "[bf1vr.dll Hook] Present intercepted frame: " << frame
                  << " (SwapChain: " << pSwapChain << ")" << std::endl;
    }
    return g_origPresent(pSwapChain, SyncInterval, Flags);
}

// 拦截 IDXGISwapChain::ResizeBuffers
static HRESULT STDMETHODCALLTYPE Hooked_ResizeBuffers(IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
    std::cout << "[bf1vr.dll Hook] ResizeBuffers intercepted: " << Width << "x" << Height
              << ", Format: " << NewFormat << std::endl;
    return g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
}

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        g_hModule = hinstDLL;
        DisableThreadLibraryCalls(hinstDLL);
        std::cout << "[bf1vr.dll] DLL_PROCESS_ATTACH: Module handle " << hinstDLL << std::endl;
        break;
    case DLL_PROCESS_DETACH:
        std::cout << "[bf1vr.dll] DLL_PROCESS_DETACH: Unloading module." << std::endl;
        break;
    }
    return TRUE;
}

BF1VR_API bool BF1VR_InitializeForHost(const BF1VRHostContext* context) {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    std::cout << "[bf1vr.dll] BF1VR_InitializeForHost called." << std::endl;

    if (g_initialized) {
        std::cerr << "[bf1vr.dll] Warning: Already initialized." << std::endl;
        return true;
    }

    if (!context || !context->d3d11Device || !context->swapChain) {
        std::cerr << "[bf1vr.dll] Error: Invalid host context passed." << std::endl;
        return false;
    }

    g_hostContext = *context;

    // 1. 获取 IDXGISwapChain 虚函数表 (vtable)
    void** vtable = *reinterpret_cast<void***>(context->swapChain);
    void* pPresent = vtable[8];         // IDXGISwapChain::Present
    void* pResizeBuffers = vtable[13];  // IDXGISwapChain::ResizeBuffers

    std::cout << "[bf1vr.dll] SwapChain vtable: " << vtable
              << ", Present addr: " << pPresent
              << ", ResizeBuffers addr: " << pResizeBuffers << std::endl;

    // 2. 初始化 MinHook 并挂钩
    MH_STATUS status = MH_Initialize();
    if (status != MH_OK && status != MH_ERROR_ALREADY_INITIALIZED) {
        std::cerr << "[bf1vr.dll Hook] MH_Initialize failed with status: " << status << std::endl;
        return false;
    }

    if (MH_CreateHook(pPresent, reinterpret_cast<void*>(&Hooked_Present), reinterpret_cast<void**>(&g_origPresent)) != MH_OK) {
        std::cerr << "[bf1vr.dll Hook] Failed to hook Present." << std::endl;
        return false;
    }

    if (MH_CreateHook(pResizeBuffers, reinterpret_cast<void*>(&Hooked_ResizeBuffers), reinterpret_cast<void**>(&g_origResizeBuffers)) != MH_OK) {
        std::cerr << "[bf1vr.dll Hook] Failed to hook ResizeBuffers." << std::endl;
        return false;
    }

    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        std::cerr << "[bf1vr.dll Hook] Failed to enable MinHook hooks." << std::endl;
        return false;
    }

    std::cout << "[bf1vr.dll Hook] MinHook successfully hooked Present & ResizeBuffers." << std::endl;

    g_initialized = true;
    std::cout << "[bf1vr.dll] Initialization successful. Target HWND: " << context->hWnd
              << ", Resolution: " << context->width << "x" << context->height
              << ", D3D11Device: " << context->d3d11Device << std::endl;
    return true;
}

BF1VR_API void BF1VR_OnResize(uint32_t width, uint32_t height) {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    if (!g_initialized) return;

    g_hostContext.width = width;
    g_hostContext.height = height;
    std::cout << "[bf1vr.dll] BF1VR_OnResize notified: " << width << "x" << height << std::endl;
}

BF1VR_API void BF1VR_Shutdown() {
    std::lock_guard<std::mutex> lock(g_stateMutex);
    std::cout << "[bf1vr.dll] BF1VR_Shutdown called." << std::endl;

    if (!g_initialized) {
        std::cout << "[bf1vr.dll] Already stopped or not initialized." << std::endl;
        return;
    }

    // 禁用并清理 MinHook 钩子
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    std::cout << "[bf1vr.dll Hook] MinHook disabled and uninitialized cleanly." << std::endl;

    g_initialized = false;
    g_hostContext = {};
    std::cout << "[bf1vr.dll] Resources released and state reset." << std::endl;
}

BF1VR_API const char* BF1VR_GetVersion() {
    return "0.1.0-alpha (Phase 1 Baseline)";
}
