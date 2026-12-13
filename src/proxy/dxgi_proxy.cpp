#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <MinHook.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>

#include "../module/Logger.hpp"
#include "../render/VRGamePresenter.hpp"

using Microsoft::WRL::ComPtr;

namespace {

std::unique_ptr<bf1vr::render::VRGamePresenter> g_vrPresenter;
HMODULE g_realDxgi = nullptr;

using PFN_CreateDXGIFactory  = HRESULT(WINAPI*)(REFIID riid, void** ppFactory);
using PFN_CreateDXGIFactory1 = HRESULT(WINAPI*)(REFIID riid, void** ppFactory);
using PFN_CreateDXGIFactory2 = HRESULT(WINAPI*)(UINT Flags, REFIID riid, void** ppFactory);
using PFN_Generic            = void*(WINAPI*)(void);

using PFN_CreateSwapChain = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory* pFactory, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain);
using PFN_CreateSwapChainForHwnd = HRESULT(STDMETHODCALLTYPE*)(
    IDXGIFactory2* pFactory, IUnknown* pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc, IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain);
using PFN_Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags);
using PFN_ResizeBuffers = HRESULT(STDMETHODCALLTYPE*)(
    IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);

PFN_CreateDXGIFactory  g_pfnCreateDXGIFactory  = nullptr;
PFN_CreateDXGIFactory1 g_pfnCreateDXGIFactory1 = nullptr;
PFN_CreateDXGIFactory2 g_pfnCreateDXGIFactory2 = nullptr;

PFN_CreateSwapChain        g_origCreateSwapChain        = nullptr;
PFN_CreateSwapChainForHwnd g_origCreateSwapChainForHwnd = nullptr;
PFN_Present                g_origPresent                = nullptr;
PFN_ResizeBuffers          g_origResizeBuffers          = nullptr;

std::atomic<uint64_t> g_presentFrameCount{ 0 };
FARPROC g_procTable[20] = { nullptr };

void Log(const std::string& msg) {
    bf1vr::Log(msg);
}

FARPROC LoadRealProc(int idx, const char* name) {
    if (!g_realDxgi) return nullptr;
    FARPROC p = GetProcAddress(g_realDxgi, name);
    g_procTable[idx] = p;
    return p;
}

HRESULT STDMETHODCALLTYPE Hooked_Present(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    uint64_t frame = ++g_presentFrameCount;
    if (frame == 1 || frame == 60 || (frame % 600 == 0)) {
        Log("[DXGI Hook] Present intercepted frame: " + std::to_string(frame) +
            " (TID: " + std::to_string(GetCurrentThreadId()) +
            ", SwapChain: " + std::to_string(reinterpret_cast<uintptr_t>(pSwapChain)) +
            ", SyncInterval: " + std::to_string(SyncInterval) + ")");
    }

    if (!g_vrPresenter) {
        g_vrPresenter = std::make_unique<bf1vr::render::VRGamePresenter>();
        Log("[DXGI Proxy] Created VRGamePresenter instance.");
    }

    // 同 Tick 双遍立体渲染的左眼首遍仅捕获左眼纹理，跳过桌面翻转避免双倍 Present 与桌面闪烁
    if (!g_vrPresenter->OnPresent(pSwapChain)) {
        return S_OK;
    }

    // 当 OpenXR 会话激活时，由 xrWaitFrame 唯一主导 90Hz 帧率同步，强制桌面镜像 SyncInterval = 0 防止桌面 VSync 拖慢头显
    UINT effectiveSync = g_vrPresenter->IsOpenXRRunning() ? 0 : SyncInterval;
    return g_origPresent(pSwapChain, effectiveSync, Flags);
}

HRESULT STDMETHODCALLTYPE Hooked_ResizeBuffers(
    IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags)
{
    // Strictly pass through Frostbite's exact requested (Width, Height) so DXGI backbuffer,
    // G-Buffers, DSVs, and viewports stay 100% dimension-locked in D3D11.
    Log("[DXGI Hook] ResizeBuffers intercepted: " + std::to_string(Width) + "x" + std::to_string(Height) +
        ", Format: " + std::to_string(NewFormat) + ", Buffers: " + std::to_string(BufferCount));

    if (g_vrPresenter) {
        g_vrPresenter->OnResizeBuffersPre();
    }

    HRESULT hr = g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    if (SUCCEEDED(hr) && g_vrPresenter) {
        UINT actualW = Width;
        UINT actualH = Height;
        if (pSwapChain) {
            DXGI_SWAP_CHAIN_DESC scd{};
            if (SUCCEEDED(pSwapChain->GetDesc(&scd)) && scd.BufferDesc.Width > 0 && scd.BufferDesc.Height > 0) {
                actualW = scd.BufferDesc.Width;
                actualH = scd.BufferDesc.Height;
            }
        }
        g_vrPresenter->OnResizeBuffersPost(pSwapChain, actualW, actualH);
    }
    return hr;
}

void HookSwapChainMethods(IDXGISwapChain* pSwapChain) {
    static std::atomic<bool> s_swapChainHooked{ false };
    if (s_swapChainHooked.exchange(true)) return;

    void** vtable = *reinterpret_cast<void***>(pSwapChain);
    void* pPresent = vtable[8];
    void* pResizeBuffers = vtable[13];

    Log("[DXGI Hook] Hooking IDXGISwapChain methods... Present: " +
        std::to_string(reinterpret_cast<uintptr_t>(pPresent)) +
        ", ResizeBuffers: " + std::to_string(reinterpret_cast<uintptr_t>(pResizeBuffers)));

    if (MH_CreateHook(pPresent, reinterpret_cast<void*>(&Hooked_Present), reinterpret_cast<void**>(&g_origPresent)) == MH_OK) {
        MH_EnableHook(pPresent);
        Log("[DXGI Hook] Present hook enabled successfully.");
    } else {
        Log("[DXGI Hook ERROR] Failed to create hook for Present.");
    }

    if (MH_CreateHook(pResizeBuffers, reinterpret_cast<void*>(&Hooked_ResizeBuffers), reinterpret_cast<void**>(&g_origResizeBuffers)) == MH_OK) {
        MH_EnableHook(pResizeBuffers);
        Log("[DXGI Hook] ResizeBuffers hook enabled successfully.");
    } else {
        Log("[DXGI Hook ERROR] Failed to create hook for ResizeBuffers.");
    }
}

HRESULT STDMETHODCALLTYPE Hooked_CreateSwapChain(
    IDXGIFactory* pFactory, IUnknown* pDevice, DXGI_SWAP_CHAIN_DESC* pDesc, IDXGISwapChain** ppSwapChain)
{
    Log("[DXGI Hook] IDXGIFactory::CreateSwapChain called.");
    if (pDesc) {
        Log("  -> HWND: " + std::to_string(reinterpret_cast<uintptr_t>(pDesc->OutputWindow)) +
            ", Size: " + std::to_string(pDesc->BufferDesc.Width) + "x" + std::to_string(pDesc->BufferDesc.Height) +
            ", Format: " + std::to_string(pDesc->BufferDesc.Format) +
            ", Windowed: " + std::to_string(pDesc->Windowed));
    }

    HRESULT hr = g_origCreateSwapChain(pFactory, pDevice, pDesc, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain) {
        Log("[DXGI Hook] CreateSwapChain succeeded. SwapChain: " + std::to_string(reinterpret_cast<uintptr_t>(*ppSwapChain)));
        HookSwapChainMethods(*ppSwapChain);
    }
    return hr;
}

HRESULT STDMETHODCALLTYPE Hooked_CreateSwapChainForHwnd(
    IDXGIFactory2* pFactory, IUnknown* pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc,
    const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* pFullscreenDesc, IDXGIOutput* pRestrictToOutput, IDXGISwapChain1** ppSwapChain)
{
    Log("[DXGI Hook] IDXGIFactory2::CreateSwapChainForHwnd called. HWND: " + std::to_string(reinterpret_cast<uintptr_t>(hWnd)));
    if (pDesc) {
        Log("  -> Size: " + std::to_string(pDesc->Width) + "x" + std::to_string(pDesc->Height) +
            ", Format: " + std::to_string(pDesc->Format));
    }

    HRESULT hr = g_origCreateSwapChainForHwnd(pFactory, pDevice, hWnd, pDesc, pFullscreenDesc, pRestrictToOutput, ppSwapChain);
    if (SUCCEEDED(hr) && ppSwapChain && *ppSwapChain) {
        Log("[DXGI Hook] CreateSwapChainForHwnd succeeded. SwapChain: " + std::to_string(reinterpret_cast<uintptr_t>(*ppSwapChain)));
        HookSwapChainMethods(*ppSwapChain);
    }
    return hr;
}

void HookFactoryMethods(void* pFactory) {
    static std::atomic<bool> s_factoryHooked{ false };
    if (s_factoryHooked.exchange(true)) return;

    void** vtable = *reinterpret_cast<void***>(pFactory);
    void* pCreateSwapChain = vtable[10];

    Log("[DXGI Hook] Hooking IDXGIFactory::CreateSwapChain at: " + std::to_string(reinterpret_cast<uintptr_t>(pCreateSwapChain)));
    if (MH_CreateHook(pCreateSwapChain, reinterpret_cast<void*>(&Hooked_CreateSwapChain), reinterpret_cast<void**>(&g_origCreateSwapChain)) == MH_OK) {
        MH_EnableHook(pCreateSwapChain);
        Log("[DXGI Hook] CreateSwapChain hook enabled.");
    }

    ComPtr<IDXGIFactory2> factory2;
    auto* f = reinterpret_cast<IDXGIFactory*>(pFactory);
    if (SUCCEEDED(f->QueryInterface(IID_PPV_ARGS(&factory2)))) {
        void** vtable2 = *reinterpret_cast<void***>(factory2.Get());
        void* pCreateForHwnd = vtable2[15];
        Log("[DXGI Hook] Hooking IDXGIFactory2::CreateSwapChainForHwnd at: " + std::to_string(reinterpret_cast<uintptr_t>(pCreateForHwnd)));
        if (MH_CreateHook(pCreateForHwnd, reinterpret_cast<void*>(&Hooked_CreateSwapChainForHwnd), reinterpret_cast<void**>(&g_origCreateSwapChainForHwnd)) == MH_OK) {
            MH_EnableHook(pCreateForHwnd);
            Log("[DXGI Hook] CreateSwapChainForHwnd hook enabled.");
        }
    }
}

std::once_flag g_initOnce;

void InitializeProxy() {
    wchar_t modulePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, modulePath, MAX_PATH);

    Log("=================================================");
    Log("[DXGI Proxy] Clean sideload proxy DLL attached (Zero-Engine-Patch Baseline)!");
    char hostExe[MAX_PATH]{};
    WideCharToMultiByte(CP_UTF8, 0, modulePath, -1, hostExe, MAX_PATH, nullptr, nullptr);
    Log(std::string("[DXGI Proxy] Host process: ") + hostExe + " (PID: " + std::to_string(GetCurrentProcessId()) + ")");

    MH_STATUS status = MH_Initialize();
    if (status == MH_OK || status == MH_ERROR_ALREADY_INITIALIZED) {
        Log("[DXGI Proxy] MinHook initialized successfully (DXGI COM hooks only).");
    } else {
        Log("[DXGI Proxy ERROR] MH_Initialize failed: " + std::to_string(status));
    }

    wchar_t sysDir[MAX_PATH]{};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    std::wstring realDxgiPath = std::wstring(sysDir) + L"\\dxgi.dll";

    g_realDxgi = LoadLibraryW(realDxgiPath.c_str());
    if (!g_realDxgi) {
        Log("[DXGI Proxy FATAL] Failed to load real dxgi.dll from system32.");
        return;
    }
    Log("[DXGI Proxy] Successfully linked to system dxgi.dll.");

    g_pfnCreateDXGIFactory  = reinterpret_cast<PFN_CreateDXGIFactory>(GetProcAddress(g_realDxgi, "CreateDXGIFactory"));
    g_pfnCreateDXGIFactory1 = reinterpret_cast<PFN_CreateDXGIFactory1>(GetProcAddress(g_realDxgi, "CreateDXGIFactory1"));
    g_pfnCreateDXGIFactory2 = reinterpret_cast<PFN_CreateDXGIFactory2>(GetProcAddress(g_realDxgi, "CreateDXGIFactory2"));

    LoadRealProc(0,  "ApplyCompatResolutionQuirking");
    LoadRealProc(1,  "CompatString");
    LoadRealProc(2,  "CompatValue");
    LoadRealProc(6,  "DXGID3D10CreateDevice");
    LoadRealProc(7,  "DXGID3D10CreateLayeredDevice");
    LoadRealProc(8,  "DXGID3D10GetLayeredDeviceSize");
    LoadRealProc(9,  "DXGID3D10RegisterLayers");
    LoadRealProc(10, "DXGIDeclareAdapterRemovalSupport");
    LoadRealProc(11, "DXGIDisableVBlankVirtualization");
    LoadRealProc(12, "DXGIDumpJournal");
    LoadRealProc(13, "DXGIGetDebugInterface1");
    LoadRealProc(14, "DXGIReportAdapterConfiguration");
    LoadRealProc(15, "PIXBeginCapture");
    LoadRealProc(16, "PIXEndCapture");
    LoadRealProc(17, "PIXGetCaptureState");
    LoadRealProc(18, "SetAppCompatStringPointer");
    LoadRealProc(19, "UpdateHMDEmulationStatus");
}

void EnsureProxyInitialized() {
    std::call_once(g_initOnce, InitializeProxy);
}

void ShutdownProxy() {
    Log("[DXGI Proxy] Detaching proxy DLL...");
    if (g_vrPresenter) {
        g_vrPresenter->Shutdown();
        g_vrPresenter.reset();
    }
    MH_DisableHook(MH_ALL_HOOKS);
    MH_Uninitialize();
    if (g_realDxgi) {
        FreeLibrary(g_realDxgi);
        g_realDxgi = nullptr;
    }
    Log("[DXGI Proxy] Unloaded successfully.");
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE hinstDLL, DWORD fdwReason, LPVOID lpvReserved) {
    switch (fdwReason) {
    case DLL_PROCESS_ATTACH:
        DisableThreadLibraryCalls(hinstDLL);
        break;
    case DLL_PROCESS_DETACH:
        // 进程正常退出 (lpvReserved != nullptr) 时不强制在 Loader Lock 内调 FreeLibrary/MH_Uninitialize
        if (lpvReserved == nullptr) {
            ShutdownProxy();
        }
        break;
    }
    return TRUE;
}

extern "C" {

HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** ppFactory) {
    EnsureProxyInitialized();
    Log("[DXGI Proxy] CreateDXGIFactory called.");
    if (!g_pfnCreateDXGIFactory) return E_FAIL;
    HRESULT hr = g_pfnCreateDXGIFactory(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        HookFactoryMethods(*ppFactory);
    }
    return hr;
}

HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** ppFactory) {
    EnsureProxyInitialized();
    Log("[DXGI Proxy] CreateDXGIFactory1 called.");
    if (!g_pfnCreateDXGIFactory1) return E_FAIL;
    HRESULT hr = g_pfnCreateDXGIFactory1(riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        HookFactoryMethods(*ppFactory);
    }
    return hr;
}

HRESULT WINAPI CreateDXGIFactory2(UINT Flags, REFIID riid, void** ppFactory) {
    EnsureProxyInitialized();
    Log("[DXGI Proxy] CreateDXGIFactory2 called. Flags: " + std::to_string(Flags));
    if (!g_pfnCreateDXGIFactory2) return E_FAIL;
    HRESULT hr = g_pfnCreateDXGIFactory2(Flags, riid, ppFactory);
    if (SUCCEEDED(hr) && ppFactory && *ppFactory) {
        HookFactoryMethods(*ppFactory);
    }
    return hr;
}

#define FORWARD_STUB(idx, name) \
    void* WINAPI name() { \
        EnsureProxyInitialized(); \
        FARPROC p = g_procTable[idx]; \
        if (!p) p = LoadRealProc(idx, #name); \
        if (p) return reinterpret_cast<PFN_Generic>(p)(); \
        return nullptr; \
    }

FORWARD_STUB(0,  ApplyCompatResolutionQuirking)
FORWARD_STUB(1,  CompatString)
FORWARD_STUB(2,  CompatValue)
FORWARD_STUB(6,  DXGID3D10CreateDevice)
FORWARD_STUB(7,  DXGID3D10CreateLayeredDevice)
FORWARD_STUB(8,  DXGID3D10GetLayeredDeviceSize)
FORWARD_STUB(9,  DXGID3D10RegisterLayers)
FORWARD_STUB(10, DXGIDeclareAdapterRemovalSupport)
FORWARD_STUB(11, DXGIDisableVBlankVirtualization)
FORWARD_STUB(12, DXGIDumpJournal)
FORWARD_STUB(13, DXGIGetDebugInterface1)
FORWARD_STUB(14, DXGIReportAdapterConfiguration)
FORWARD_STUB(15, PIXBeginCapture)
FORWARD_STUB(16, PIXEndCapture)
FORWARD_STUB(17, PIXGetCaptureState)
FORWARD_STUB(18, SetAppCompatStringPointer)
FORWARD_STUB(19, UpdateHMDEmulationStatus)

} // extern "C"
