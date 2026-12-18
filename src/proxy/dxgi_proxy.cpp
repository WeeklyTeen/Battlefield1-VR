#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>

#include "../module/Logger.hpp"
#include "../render/VRGamePresenter.hpp"

using Microsoft::WRL::ComPtr;

namespace {

// ============================================================================
// EA App / Origin In-Game Overlay (IGO64.dll) Anti-Contagion & Anti-Crash Shield
// ----------------------------------------------------------------------------
// Root cause addressed:
// 1. EA Desktop maps "IGOSharedMemFileMap" (byte[0]=enableIGO, byte[1]=enableIGOLog,
//    byte[2]=enableIGODebugMenu, byte[3]=enableIGOAPI) and injects IGO64.dll.
// 2. Inside the game, IGO64.dll hooks CreateProcess*/ShellExecute* and calls
//    IGO64.dll!InjectIGODll(hProcess, hThread) on child processes. Its static
//    exclusion table omits SteamVR (vrstartup.exe / vrmonitor.exe / vrserver.exe),
//    causing vrmonitor.exe to get infected and infinite-loop write 70+ GB of
//    IGO_vrmonitor_*.log until C: hits 0 bytes (corrupting openvrpaths.vrpath),
//    while IGO64's ReHookWaitThread crashes BF1 (+0xd0f81) on vrclient unload.
// ============================================================================

std::atomic<bool> g_igoSharedMemDisarmedOnce{ false };
std::atomic<HMODULE> g_igoDisarmedModule{ nullptr };

using PFN_IGO_InjectIGODll = bool(__fastcall*)(HANDLE hProcess, HANDLE hThread);
using PFN_IGO_InjectDllSameBitness = bool(__fastcall*)(HANDLE hProcess, HANDLE hThread, void* arg3, uint8_t arg4);

PFN_IGO_InjectIGODll g_origIgoInjectDll = nullptr;
PFN_IGO_InjectDllSameBitness g_origIgoInjectSameBitness = nullptr;
std::atomic<uint32_t> g_igoBlockedChildCount{ 0 };

// Loader-lock-safe fast disarm: uses only kernel32 section mapping primitives,
// zero heap allocations, zero locks/waits, safe to run in DLL_PROCESS_ATTACH
// BEFORE IGO64.dll's own DllMain checks IGOSharedMemFileMap[0] & [3].
bool DisarmEaIgoSharedMemoryFast() noexcept {
    HANDLE hMap = OpenFileMappingA(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, "IGOSharedMemFileMap");
    if (!hMap) {
        return false;
    }
    bool changed = false;
    void* view = MapViewOfFile(hMap, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, 4);
    if (view) {
        auto* flags = static_cast<volatile uint8_t*>(view);
        if (flags[0] != 0 || flags[1] != 0 || flags[2] != 0 || flags[3] != 0) {
            flags[0] = 0; // enableIGO = false
            flags[1] = 0; // enableIGOLog = false
            flags[2] = 0; // enableIGODebugMenu = false
            flags[3] = 0; // enableIGOAPI = false
            MemoryBarrier();
            changed = true;
        }
        UnmapViewOfFile(view);
    }
    CloseHandle(hMap);
    if (changed) {
        g_igoSharedMemDisarmedOnce.store(true, std::memory_order_relaxed);
    }
    return changed;
}

void* ResolveModuleRel32JumpThunk(HMODULE hMod, void* fnAddr) noexcept {
    if (!hMod || !fnAddr) return fnAddr;
    const auto modBase = reinterpret_cast<uintptr_t>(hMod);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(modBase);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x1000) {
        return fnAddr;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(modBase + static_cast<uintptr_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return fnAddr;
    }
    const size_t modSize = nt->OptionalHeader.SizeOfImage;
    uintptr_t cur = reinterpret_cast<uintptr_t>(fnAddr);

    for (int hop = 0; hop < 2; ++hop) {
        if (cur < modBase || cur + 5 > modBase + modSize) {
            break;
        }
        const auto* code = reinterpret_cast<const uint8_t*>(cur);
        if (code[0] != 0xE9) { // near JMP rel32 thunk
            break;
        }
        int32_t disp = 0;
        std::memcpy(&disp, code + 1, sizeof(disp));
        const intptr_t nextSigned = static_cast<intptr_t>(cur + 5) + static_cast<intptr_t>(disp);
        if (nextSigned <= 0) {
            break;
        }
        const auto next = static_cast<uintptr_t>(nextSigned);
        if (next < modBase || next + 16 > modBase + modSize) {
            break;
        }
        cur = next;
    }
    return reinterpret_cast<void*>(cur);
}

bool __fastcall Hooked_IGO_InjectIGODll(HANDLE hProcess, HANDLE /*hThread*/) {
    const uint32_t n = ++g_igoBlockedChildCount;
    if (n <= 5) {
        DWORD childPid = hProcess ? GetProcessId(hProcess) : 0;
        bf1vr::Log("[IGO Shield] Blocked EA IGO64.dll!InjectIGODll child-process contagion (childPid=" +
                   std::to_string(childPid) + ", count=" + std::to_string(n) + ")");
    }
    return true;
}

bool __fastcall Hooked_IGO_InjectDllSameBitness(HANDLE hProcess, HANDLE /*hThread*/, void* /*arg3*/, uint8_t /*arg4*/) {
    const uint32_t n = ++g_igoBlockedChildCount;
    if (n <= 5) {
        DWORD childPid = hProcess ? GetProcessId(hProcess) : 0;
        bf1vr::Log("[IGO Shield] Blocked EA IGO64.dll!InjectDllSameBitness child-process contagion (childPid=" +
                   std::to_string(childPid) + ", count=" + std::to_string(n) + ")");
    }
    return true;
}

void NeutralizeEaIgoContagion(const char* stageTag) {
    const bool newlyZeroed = DisarmEaIgoSharedMemoryFast();
    static std::atomic<bool> s_loggedSharedMem{ false };
    if ((newlyZeroed || g_igoSharedMemDisarmedOnce.load(std::memory_order_relaxed)) &&
        !s_loggedSharedMem.exchange(true))
    {
        bf1vr::Log(std::string("[IGO Shield] Disarmed EA IGOSharedMemFileMap (enableIGO/Log/Debug/API -> 0) at ") +
                   (stageTag ? stageTag : "init"));
    }

    HMODULE hIgo = GetModuleHandleW(L"IGO64.dll");
    if (!hIgo || g_igoDisarmedModule.load(std::memory_order_acquire) == hIgo) {
        return;
    }
    g_igoDisarmedModule.store(hIgo, std::memory_order_release);

    using PFN_EnableIGOBool = void(__fastcall*)(bool);
    using PFN_SetIGOAPIUsage = void(__fastcall*)(int);

    if (auto pSetApi = reinterpret_cast<PFN_SetIGOAPIUsage>(GetProcAddress(hIgo, "SetIGOAPIUsage"))) {
        pSetApi(0);
    }
    if (auto pEnableLog = reinterpret_cast<PFN_EnableIGOBool>(GetProcAddress(hIgo, "EnableIGOLog"))) {
        pEnableLog(false);
    }
    if (auto pEnableDbg = reinterpret_cast<PFN_EnableIGOBool>(GetProcAddress(hIgo, "EnableIGODebugMenu"))) {
        pEnableDbg(false);
    }
    if (auto pEnableIgo = reinterpret_cast<PFN_EnableIGOBool>(GetProcAddress(hIgo, "EnableIGO"))) {
        pEnableIgo(false);
    }
    DisarmEaIgoSharedMemoryFast();

    bool hookedInject = false;
    if (void* pInjectExport = reinterpret_cast<void*>(GetProcAddress(hIgo, "InjectIGODll"))) {
        void* pTarget = ResolveModuleRel32JumpThunk(hIgo, pInjectExport);
        if (MH_CreateHook(pTarget, reinterpret_cast<void*>(&Hooked_IGO_InjectIGODll),
                          reinterpret_cast<void**>(&g_origIgoInjectDll)) == MH_OK)
        {
            MH_EnableHook(pTarget);
            hookedInject = true;
        }
    }
    bool hookedSameBit = false;
    if (void* pSameBitExport = reinterpret_cast<void*>(GetProcAddress(hIgo, "InjectDllSameBitness"))) {
        void* pTarget = ResolveModuleRel32JumpThunk(hIgo, pSameBitExport);
        if (MH_CreateHook(pTarget, reinterpret_cast<void*>(&Hooked_IGO_InjectDllSameBitness),
                          reinterpret_cast<void**>(&g_origIgoInjectSameBitness)) == MH_OK)
        {
            MH_EnableHook(pTarget);
            hookedSameBit = true;
        }
    }

    bf1vr::Log(std::string("[IGO Shield] Neutralized loaded IGO64.dll at ") + (stageTag ? stageTag : "runtime") +
               " (Log=off, Overlay=off, InjectIGODllHook=" + (hookedInject ? "1" : "0") +
               ", InjectSameBitnessHook=" + (hookedSameBit ? "1" : "0") + ")");
}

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
std::atomic<IDXGISwapChain*> g_primarySwapChain{ nullptr };
std::atomic<HWND> g_primaryGameHwnd{ nullptr };
std::atomic<uint64_t> g_ignoredSecondaryPresentCount{ 0 };
std::atomic<uint64_t> g_ignoredSecondaryResizeCount{ 0 };
FARPROC g_procTable[20] = { nullptr };

// Branch 1: Per-thread re-entrancy guards so recursive driver calls (e.g. RTX 5080 Smooth Motion
// triggering 3x ResizeBuffers and 2x Present inside a single pass) never re-enter VRGamePresenter.
thread_local bool tl_inPresentHook = false;
thread_local bool tl_inResizeBuffersHook = false;

struct ScopedReentrancyGuard {
    bool& flag;
    explicit ScopedReentrancyGuard(bool& f) noexcept : flag(f) { flag = true; }
    ~ScopedReentrancyGuard() noexcept { flag = false; }
};

void Log(const std::string& msg) {
    bf1vr::Log(msg);
}

bool TryRegisterPrimarySwapChain(IDXGISwapChain* sc, HWND hWnd, UINT w, UINT h) {
    if (!sc) return false;
    if (!hWnd) {
        DXGI_SWAP_CHAIN_DESC scd{};
        if (SUCCEEDED(sc->GetDesc(&scd))) {
            hWnd = scd.OutputWindow;
            if (w == 0) w = scd.BufferDesc.Width;
            if (h == 0) h = scd.BufferDesc.Height;
        }
    }

    if (hWnd && IsWindow(hWnd)) {
        DWORD ownerPid = 0;
        GetWindowThreadProcessId(hWnd, &ownerPid);
        if (ownerPid != GetCurrentProcessId()) {
            return false;
        }
    }

    IDXGISwapChain* curPrimary = g_primarySwapChain.load(std::memory_order_acquire);
    HWND curHwnd = g_primaryGameHwnd.load(std::memory_order_acquire);
    if (curPrimary == sc) {
        return true;
    }

    if (curPrimary == nullptr) {
        if (hWnd != nullptr && (w == 0 || w >= 320u) && (h == 0 || h >= 240u)) {
            g_primaryGameHwnd.store(hWnd, std::memory_order_release);
            g_primarySwapChain.store(sc, std::memory_order_release);
            Log("[DXGI Hook] Locked Primary Game SwapChain=" +
                std::to_string(reinterpret_cast<uintptr_t>(sc)) +
                " HWND=" + std::to_string(reinterpret_cast<uintptr_t>(hWnd)) +
                " (" + std::to_string(w) + "x" + std::to_string(h) + ")");
            return true;
        }
        return false;
    }

    // Allow re-locking ONLY if BF1 itself recreates its SwapChain for the same primary game HWND,
    // or if the previously locked HWND was destroyed.
    if (hWnd != nullptr && curHwnd != nullptr && hWnd == curHwnd) {
        g_primarySwapChain.store(sc, std::memory_order_release);
        Log("[DXGI Hook] Re-locked Primary Game SwapChain=" +
            std::to_string(reinterpret_cast<uintptr_t>(sc)) +
            " on existing primary HWND=" + std::to_string(reinterpret_cast<uintptr_t>(hWnd)));
        return true;
    }

    if (curHwnd != nullptr && !IsWindow(curHwnd) && hWnd != nullptr && IsWindow(hWnd)) {
        g_primaryGameHwnd.store(hWnd, std::memory_order_release);
        g_primarySwapChain.store(sc, std::memory_order_release);
        Log("[DXGI Hook] Replaced closed primary HWND; locked new Primary Game SwapChain=" +
            std::to_string(reinterpret_cast<uintptr_t>(sc)));
        return true;
    }

    return false;
}

FARPROC LoadRealProc(int idx, const char* name) {
    if (!g_realDxgi) return nullptr;
    FARPROC p = GetProcAddress(g_realDxgi, name);
    g_procTable[idx] = p;
    return p;
}

HRESULT STDMETHODCALLTYPE Hooked_Present(IDXGISwapChain* pSwapChain, UINT SyncInterval, UINT Flags) {
    // Branch 1: Recursive driver Present re-entrancy guard (e.g. NVIDIA Smooth Motion / AMD AFMF)
    if (tl_inPresentHook) {
        if ((Flags & DXGI_PRESENT_TEST) == 0 &&
            pSwapChain != nullptr &&
            pSwapChain == g_primarySwapChain.load(std::memory_order_acquire) &&
            g_vrPresenter)
        {
            g_vrPresenter->RecordReenteredPresent();
        }
        return g_origPresent(pSwapChain, SyncInterval, Flags);
    }
    ScopedReentrancyGuard reenterGuard(tl_inPresentHook);

    if ((Flags & DXGI_PRESENT_TEST) != 0) {
        return g_origPresent(pSwapChain, SyncInterval, Flags);
    }

    // Branch 1: Primary Game SwapChain Lock — pass secondary / overlay SwapChains straight through untouched
    IDXGISwapChain* primarySc = g_primarySwapChain.load(std::memory_order_acquire);
    if (primarySc == nullptr) {
        TryRegisterPrimarySwapChain(pSwapChain, nullptr, 0, 0);
        primarySc = g_primarySwapChain.load(std::memory_order_acquire);
    }
    if (primarySc != nullptr && pSwapChain != primarySc) {
        const uint64_t ignored = ++g_ignoredSecondaryPresentCount;
        if (ignored <= 3) {
            Log("[DXGI Hook] Passing through secondary/overlay SwapChain Present untouched (SwapChain=" +
                std::to_string(reinterpret_cast<uintptr_t>(pSwapChain)) +
                ", primary=" + std::to_string(reinterpret_cast<uintptr_t>(primarySc)) +
                ", count=" + std::to_string(ignored) + ")");
        }
        return g_origPresent(pSwapChain, SyncInterval, Flags);
    }

    uint64_t frame = ++g_presentFrameCount;
    if (frame == 1 || frame == 120) {
        NeutralizeEaIgoContagion(frame == 1 ? "PresentFrame1" : "PresentFrame120");
    }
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

    // 当 OpenXR 会话激活时，由 xrWaitFrame 唯一主导头显刷新率同步，强制桌面镜像 SyncInterval = 0 防止桌面 VSync 拖慢头显
    UINT effectiveSync = g_vrPresenter->IsOpenXRRunning() ? 0 : SyncInterval;
    return g_origPresent(pSwapChain, effectiveSync, Flags);
}

HRESULT STDMETHODCALLTYPE Hooked_ResizeBuffers(
    IDXGISwapChain* pSwapChain, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags)
{
    // Branch 1: Recursive driver ResizeBuffers re-entrancy guard (Smooth Motion triggers 3x nested ResizeBuffers)
    if (tl_inResizeBuffersHook) {
        return g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    }
    ScopedReentrancyGuard reenterGuard(tl_inResizeBuffersHook);

    // Branch 1: Primary Game SwapChain Lock — pass secondary / overlay SwapChain ResizeBuffers straight through
    IDXGISwapChain* primarySc = g_primarySwapChain.load(std::memory_order_acquire);
    if (primarySc != nullptr && pSwapChain != primarySc) {
        const uint64_t ignored = ++g_ignoredSecondaryResizeCount;
        if (ignored <= 3) {
            Log("[DXGI Hook] Passing through secondary/overlay SwapChain ResizeBuffers untouched (" +
                std::to_string(Width) + "x" + std::to_string(Height) +
                ", SwapChain=" + std::to_string(reinterpret_cast<uintptr_t>(pSwapChain)) +
                ", count=" + std::to_string(ignored) + ")");
        }
        return g_origResizeBuffers(pSwapChain, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    }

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
        TryRegisterPrimarySwapChain(
            *ppSwapChain,
            pDesc ? pDesc->OutputWindow : nullptr,
            pDesc ? pDesc->BufferDesc.Width : 0,
            pDesc ? pDesc->BufferDesc.Height : 0);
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
        TryRegisterPrimarySwapChain(
            *ppSwapChain,
            hWnd,
            pDesc ? pDesc->Width : 0,
            pDesc ? pDesc->Height : 0);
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
    Log("[DXGI Proxy] [v0.0.4-beta2] Clean sideload proxy DLL attached (Zero-Engine-Patch Baseline)!");
    char hostExe[MAX_PATH]{};
    WideCharToMultiByte(CP_UTF8, 0, modulePath, -1, hostExe, MAX_PATH, nullptr, nullptr);
    Log(std::string("[DXGI Proxy] Host process: ") + hostExe + " (PID: " + std::to_string(GetCurrentProcessId()) + ")");

    MH_STATUS status = MH_Initialize();
    if (status == MH_OK || status == MH_ERROR_ALREADY_INITIALIZED) {
        Log("[DXGI Proxy] MinHook initialized successfully (DXGI COM hooks only).");
    } else {
        Log("[DXGI Proxy ERROR] MH_Initialize failed: " + std::to_string(status));
    }

    NeutralizeEaIgoContagion("InitializeProxy");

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
    g_primarySwapChain.store(nullptr, std::memory_order_release);
    g_primaryGameHwnd.store(nullptr, std::memory_order_release);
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
        DisarmEaIgoSharedMemoryFast();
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
