#include "VirtualXInputHook.hpp"
#include "../module/Logger.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <MinHook.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>

namespace bf1vr::input {

namespace {

// Exact binary-compatible Windows XInput ABI structures (avoids xinput.lib link dependency)
struct XInputGamepadRaw {
    uint16_t wButtons;
    uint8_t  bLeftTrigger;
    uint8_t  bRightTrigger;
    int16_t  sThumbLX;
    int16_t  sThumbLY;
    int16_t  sThumbRX;
    int16_t  sThumbRY;
};
static_assert(sizeof(XInputGamepadRaw) == 12, "XINPUT_GAMEPAD must be 12 bytes");

struct XInputStateRaw {
    uint32_t         dwPacketNumber;
    XInputGamepadRaw Gamepad;
};
static_assert(sizeof(XInputStateRaw) == 16, "XINPUT_STATE must be 16 bytes");

// Ordinal 100 (XInputGetStateEx) adds 4 trailing bytes (20 bytes total)
struct XInputStateExRaw {
    uint32_t         dwPacketNumber;
    XInputGamepadRaw Gamepad;
    uint32_t         dwPaddingReserved;
};
static_assert(sizeof(XInputStateExRaw) == 20, "XINPUT_STATE_EX must be 20 bytes");

struct XInputVibrationRaw {
    uint16_t wLeftMotorSpeed;
    uint16_t wRightMotorSpeed;
};
static_assert(sizeof(XInputVibrationRaw) == 4, "XINPUT_VIBRATION must be 4 bytes");

struct XInputCapabilitiesRaw {
    uint8_t            Type;      // 1 = XINPUT_DEVTYPE_GAMEPAD
    uint8_t            SubType;   // 1 = XINPUT_DEVSUBTYPE_GAMEPAD
    uint16_t           Flags;     // 0
    XInputGamepadRaw   Gamepad;
    XInputVibrationRaw Vibration;
};
static_assert(sizeof(XInputCapabilitiesRaw) == 20, "XINPUT_CAPABILITIES must be 20 bytes");

using PFN_XInputGetState        = DWORD(WINAPI*)(DWORD dwUserIndex, XInputStateRaw* pState);
using PFN_XInputGetStateEx      = DWORD(WINAPI*)(DWORD dwUserIndex, XInputStateExRaw* pState);
using PFN_XInputGetCapabilities = DWORD(WINAPI*)(DWORD dwUserIndex, DWORD dwFlags, XInputCapabilitiesRaw* pCapabilities);
using PFN_XInputSetState        = DWORD(WINAPI*)(DWORD dwUserIndex, XInputVibrationRaw* pVibration);

struct ButtonPulseEntry {
    bool active = false;
    uint16_t buttonMask = 0;
    uint32_t minEnginePolls = 4;
    uint32_t pollsObserved = 0;
    float remainingSeconds = 0.0f;
};

constexpr size_t kMaxButtonPulses = 24;

struct XInputHookInternals {
    std::mutex lifecycleMutex;
    std::mutex stateMutex;

    std::atomic<bool> installed{ false };
    std::atomic<bool> enabled{ false };
    std::atomic<uint64_t> totalPollCount{ 0 };
    std::atomic<int64_t> lastPollQpc{ 0 };
    std::atomic<float> rumbleLowFreqLeft{ 0.0f };
    std::atomic<float> rumbleHighFreqRight{ 0.0f };
    int64_t qpcFrequency = 0;

    // Hooked system DLL targets & trampolines (ONLY inside xinput1_4.dll / xinput1_3.dll / xinput9_1_0.dll)
    void* targetGetState = nullptr;
    void* targetGetStateEx = nullptr;
    void* targetGetCapabilities = nullptr;
    void* targetSetState = nullptr;

    PFN_XInputGetState origGetState = nullptr;
    PFN_XInputGetStateEx origGetStateEx = nullptr;
    PFN_XInputGetCapabilities origGetCapabilities = nullptr;
    PFN_XInputSetState origSetState = nullptr;

    // Protected by stateMutex
    VirtualGamepadFrameState frameState{};
    std::array<ButtonPulseEntry, kMaxButtonPulses> pulses{};
    XInputGamepadRaw lastReportedGamepad{};
    uint32_t packetNumber = 0;
};

XInputHookInternals& State() noexcept {
    static XInputHookInternals s_state;
    return s_state;
}

inline int16_t PickMaxMagnitudeAxis(int16_t a, int16_t b) noexcept {
    const int32_t absA = (a < 0) ? -static_cast<int32_t>(a) : static_cast<int32_t>(a);
    const int32_t absB = (b < 0) ? -static_cast<int32_t>(b) : static_cast<int32_t>(b);
    return (absA >= absB) ? a : b;
}

inline int64_t QueryNowQpc() noexcept {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    return li.QuadPart;
}

thread_local bool t_inXInputHook = false;

struct ScopedXInputReentrancyGuard {
    bool& flag;
    explicit ScopedXInputReentrancyGuard(bool& f) noexcept : flag(f) { flag = true; }
    ~ScopedXInputReentrancyGuard() noexcept { flag = false; }
};

void BuildVirtualPad0State(
    const XInputGamepadRaw* physicalPad,
    XInputStateRaw& outState) noexcept
{
    auto& st = State();

    XInputGamepadRaw virt{};
    uint32_t outPacket = 0;

    {
        std::lock_guard<std::mutex> lock(st.stateMutex);

        uint16_t pulseButtons = 0;
        for (auto& p : st.pulses) {
            if (!p.active) continue;
            pulseButtons |= p.buttonMask;
            if (p.pollsObserved < 0xFFFFFFFFu) {
                ++p.pollsObserved;
            }
            // Expire AFTER reporting pressed on the final required poll once min duration has also elapsed
            if (p.pollsObserved >= p.minEnginePolls && p.remainingSeconds <= 0.0f) {
                p.active = false;
            }
        }

        virt.wButtons      = static_cast<uint16_t>(st.frameState.heldButtons | pulseButtons);
        virt.bLeftTrigger  = VirtualXInputHook::FloatToTriggerByte(st.frameState.leftTrigger);
        virt.bRightTrigger = VirtualXInputHook::FloatToTriggerByte(st.frameState.rightTrigger);
        virt.sThumbLX      = VirtualXInputHook::FloatToThumbShort(st.frameState.thumbLX);
        virt.sThumbLY      = VirtualXInputHook::FloatToThumbShort(st.frameState.thumbLY);
        virt.sThumbRX      = VirtualXInputHook::FloatToThumbShort(st.frameState.thumbRX);
        virt.sThumbRY      = VirtualXInputHook::FloatToThumbShort(st.frameState.thumbRY);

        XInputGamepadRaw merged = virt;
        if (physicalPad != nullptr) {
            merged.wButtons      = static_cast<uint16_t>(physicalPad->wButtons | virt.wButtons);
            merged.bLeftTrigger  = std::max(physicalPad->bLeftTrigger, virt.bLeftTrigger);
            merged.bRightTrigger = std::max(physicalPad->bRightTrigger, virt.bRightTrigger);
            merged.sThumbLX      = PickMaxMagnitudeAxis(virt.sThumbLX, physicalPad->sThumbLX);
            merged.sThumbLY      = PickMaxMagnitudeAxis(virt.sThumbLY, physicalPad->sThumbLY);
            merged.sThumbRX      = PickMaxMagnitudeAxis(virt.sThumbRX, physicalPad->sThumbRX);
            merged.sThumbRY      = PickMaxMagnitudeAxis(virt.sThumbRY, physicalPad->sThumbRY);
        }

        if (st.packetNumber == 0 ||
            std::memcmp(&merged, &st.lastReportedGamepad, sizeof(XInputGamepadRaw)) != 0)
        {
            ++st.packetNumber;
            if (st.packetNumber == 0) {
                st.packetNumber = 1;
            }
            st.lastReportedGamepad = merged;
        }
        outPacket = st.packetNumber;
        outState.Gamepad = merged;
    }

    outState.dwPacketNumber = outPacket;
    st.totalPollCount.fetch_add(1, std::memory_order_relaxed);
    st.lastPollQpc.store(QueryNowQpc(), std::memory_order_release);
}

DWORD WINAPI Hooked_XInputGetState(DWORD dwUserIndex, XInputStateRaw* pState) {
    auto& st = State();
    if (!t_inXInputHook && dwUserIndex == 0 && st.enabled.load(std::memory_order_acquire)) {
        if (!pState) {
            return ERROR_BAD_ARGUMENTS;
        }
        ScopedXInputReentrancyGuard guard(t_inXInputHook);
        XInputStateRaw phys{};
        const bool hasPhys = (st.origGetState != nullptr && st.origGetState(0, &phys) == ERROR_SUCCESS);
        XInputStateRaw outState{};
        BuildVirtualPad0State(hasPhys ? &phys.Gamepad : nullptr, outState);
        // Strictly 16 bytes for XINPUT_STATE
        std::memcpy(pState, &outState, sizeof(XInputStateRaw));
        return ERROR_SUCCESS;
    }
    if (st.origGetState) {
        return st.origGetState(dwUserIndex, pState);
    }
    return ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI Hooked_XInputGetStateEx(DWORD dwUserIndex, XInputStateExRaw* pStateEx) {
    auto& st = State();
    if (!t_inXInputHook && dwUserIndex == 0 && st.enabled.load(std::memory_order_acquire)) {
        if (!pStateEx) {
            return ERROR_BAD_ARGUMENTS;
        }
        ScopedXInputReentrancyGuard guard(t_inXInputHook);
        XInputStateExRaw phys{};
        const bool hasPhys = (st.origGetStateEx != nullptr && st.origGetStateEx(0, &phys) == ERROR_SUCCESS);
        XInputStateRaw outState{};
        BuildVirtualPad0State(hasPhys ? &phys.Gamepad : nullptr, outState);
        // Strictly 20 bytes for XINPUT_STATE_EX (16-byte state + zeroed 4-byte reserved field)
        pStateEx->dwPacketNumber    = outState.dwPacketNumber;
        pStateEx->Gamepad           = outState.Gamepad;
        pStateEx->dwPaddingReserved = 0;
        return ERROR_SUCCESS;
    }
    if (st.origGetStateEx) {
        return st.origGetStateEx(dwUserIndex, pStateEx);
    }
    return ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI Hooked_XInputGetCapabilities(DWORD dwUserIndex, DWORD dwFlags, XInputCapabilitiesRaw* pCapabilities) {
    auto& st = State();
    if (!t_inXInputHook && dwUserIndex == 0 && st.enabled.load(std::memory_order_acquire)) {
        if (!pCapabilities) {
            return ERROR_BAD_ARGUMENTS;
        }
        std::memset(pCapabilities, 0, sizeof(XInputCapabilitiesRaw));
        pCapabilities->Type                   = 1; // XINPUT_DEVTYPE_GAMEPAD
        pCapabilities->SubType                = 1; // XINPUT_DEVSUBTYPE_GAMEPAD
        pCapabilities->Flags                  = 0;
        pCapabilities->Gamepad.wButtons       = 0xF3FF;
        pCapabilities->Gamepad.bLeftTrigger   = 0xFF;
        pCapabilities->Gamepad.bRightTrigger  = 0xFF;
        pCapabilities->Gamepad.sThumbLX       = static_cast<int16_t>(-32768);
        pCapabilities->Gamepad.sThumbLY       = static_cast<int16_t>(-32768);
        pCapabilities->Gamepad.sThumbRX       = static_cast<int16_t>(-32768);
        pCapabilities->Gamepad.sThumbRY       = static_cast<int16_t>(-32768);
        pCapabilities->Vibration.wLeftMotorSpeed  = 65535;
        pCapabilities->Vibration.wRightMotorSpeed = 65535;
        return ERROR_SUCCESS;
    }
    if (st.origGetCapabilities) {
        return st.origGetCapabilities(dwUserIndex, dwFlags, pCapabilities);
    }
    return ERROR_DEVICE_NOT_CONNECTED;
}

DWORD WINAPI Hooked_XInputSetState(DWORD dwUserIndex, XInputVibrationRaw* pVibration) {
    auto& st = State();
    if (!t_inXInputHook && dwUserIndex == 0 && st.enabled.load(std::memory_order_acquire)) {
        if (!pVibration) {
            return ERROR_BAD_ARGUMENTS;
        }
        ScopedXInputReentrancyGuard guard(t_inXInputHook);
        const float left  = std::clamp(static_cast<float>(pVibration->wLeftMotorSpeed)  / 65535.0f, 0.0f, 1.0f);
        const float right = std::clamp(static_cast<float>(pVibration->wRightMotorSpeed) / 65535.0f, 0.0f, 1.0f);
        st.rumbleLowFreqLeft.store(left, std::memory_order_release);
        st.rumbleHighFreqRight.store(right, std::memory_order_release);

        if (st.origSetState) {
            (void)st.origSetState(0, pVibration);
        }
        return ERROR_SUCCESS;
    }
    if (st.origSetState) {
        return st.origSetState(dwUserIndex, pVibration);
    }
    return ERROR_DEVICE_NOT_CONNECTED;
}

bool CreateAndEnableOneHook(void* target, void* detour, void** outOrig) noexcept {
    if (!target || !detour || !outOrig) return false;
    const MH_STATUS stCreate = MH_CreateHook(target, detour, outOrig);
    if (stCreate != MH_OK && stCreate != MH_ERROR_ALREADY_CREATED) {
        return false;
    }
    const MH_STATUS stEnable = MH_EnableHook(target);
    return (stEnable == MH_OK || stEnable == MH_ERROR_ENABLED);
}

void DisableAndRemoveOneHook(void*& target) noexcept {
    if (target) {
        MH_DisableHook(target);
        MH_RemoveHook(target);
        target = nullptr;
    }
}

HMODULE ResolveXInputModule(const char*& outDllName) noexcept {
    struct Candidate {
        const wchar_t* wideName;
        const char* asciiName;
    };
    static constexpr Candidate kCandidates[] = {
        { L"xinput1_4.dll",   "xinput1_4.dll" },
        { L"xinput1_3.dll",   "xinput1_3.dll" },
        { L"xinput9_1_0.dll", "xinput9_1_0.dll" }
    };

    // First prefer an already-loaded system XInput DLL (bf1.exe imports xinput1_4.dll)
    for (const auto& c : kCandidates) {
        if (HMODULE h = GetModuleHandleW(c.wideName)) {
            outDllName = c.asciiName;
            return h;
        }
    }
    // Otherwise load system XInput DLL explicitly
    for (const auto& c : kCandidates) {
        if (HMODULE h = LoadLibraryW(c.wideName)) {
            outDllName = c.asciiName;
            return h;
        }
    }
    outDllName = nullptr;
    return nullptr;
}

} // namespace

VirtualXInputHook& VirtualXInputHook::Instance() noexcept {
    static VirtualXInputHook s_instance;
    return s_instance;
}

bool VirtualXInputHook::Initialize() noexcept {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.lifecycleMutex);

    if (st.installed.load(std::memory_order_acquire)) {
        return true;
    }

    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    st.qpcFrequency = (freq.QuadPart > 0) ? freq.QuadPart : 10000000LL;

    const MH_STATUS mhStatus = MH_Initialize();
    if (mhStatus != MH_OK && mhStatus != MH_ERROR_ALREADY_INITIALIZED) {
        bf1vr::Log(std::string("[VirtualXInput] MH_Initialize failed with status ") + std::to_string(mhStatus));
        return false;
    }

    const char* dllName = nullptr;
    HMODULE hXInput = ResolveXInputModule(dllName);
    if (!hXInput) {
        bf1vr::Log("[VirtualXInput] No system XInput DLL (xinput1_4/1_3/9_1_0) found.");
        return false;
    }

    void* pGetState        = reinterpret_cast<void*>(GetProcAddress(hXInput, "XInputGetState"));
    void* pGetCapabilities = reinterpret_cast<void*>(GetProcAddress(hXInput, "XInputGetCapabilities"));
    void* pSetState        = reinterpret_cast<void*>(GetProcAddress(hXInput, "XInputSetState"));
    void* pGetStateEx      = reinterpret_cast<void*>(GetProcAddress(hXInput, reinterpret_cast<LPCSTR>(100)));

    if (!pGetState || !pGetCapabilities) {
        bf1vr::Log(std::string("[VirtualXInput] Required exports missing in ") + (dllName ? dllName : "xinput"));
        return false;
    }

    bool ok = true;
    if (CreateAndEnableOneHook(pGetState, reinterpret_cast<void*>(&Hooked_XInputGetState), reinterpret_cast<void**>(&st.origGetState))) {
        st.targetGetState = pGetState;
    } else {
        ok = false;
    }

    if (ok && CreateAndEnableOneHook(pGetCapabilities, reinterpret_cast<void*>(&Hooked_XInputGetCapabilities), reinterpret_cast<void**>(&st.origGetCapabilities))) {
        st.targetGetCapabilities = pGetCapabilities;
    } else {
        ok = false;
    }

    if (ok && pSetState) {
        if (CreateAndEnableOneHook(pSetState, reinterpret_cast<void*>(&Hooked_XInputSetState), reinterpret_cast<void**>(&st.origSetState))) {
            st.targetSetState = pSetState;
        }
    }

    if (ok && pGetStateEx && pGetStateEx != pGetState) {
        if (CreateAndEnableOneHook(pGetStateEx, reinterpret_cast<void*>(&Hooked_XInputGetStateEx), reinterpret_cast<void**>(&st.origGetStateEx))) {
            st.targetGetStateEx = pGetStateEx;
        }
    }

    if (!ok) {
        DisableAndRemoveOneHook(st.targetGetStateEx);
        DisableAndRemoveOneHook(st.targetSetState);
        DisableAndRemoveOneHook(st.targetGetCapabilities);
        DisableAndRemoveOneHook(st.targetGetState);
        st.origGetState = nullptr;
        st.origGetStateEx = nullptr;
        st.origGetCapabilities = nullptr;
        st.origSetState = nullptr;
        bf1vr::Log(std::string("[VirtualXInput] Failed to install hooks on ") + (dllName ? dllName : "xinput"));
        return false;
    }

    st.installed.store(true, std::memory_order_release);
    bf1vr::Log(std::string("[VirtualXInput] Installed system-DLL hooks on ") + (dllName ? dllName : "xinput") +
               " (GetState=1, GetCaps=1, SetState=" + (st.targetSetState ? "1" : "0") +
               ", Ord100=" + (st.targetGetStateEx ? "1" : "0") + "; 0 bytes of bf1.exe patched).");
    return true;
}

void VirtualXInputHook::Shutdown() noexcept {
    auto& st = State();
    std::lock_guard<std::mutex> lock(st.lifecycleMutex);

    st.enabled.store(false, std::memory_order_release);
    st.installed.store(false, std::memory_order_release);

    // Disable & remove ONLY our XInput hooks — NEVER call MH_Uninitialize() (shared with DXGIProxy)
    DisableAndRemoveOneHook(st.targetGetStateEx);
    DisableAndRemoveOneHook(st.targetSetState);
    DisableAndRemoveOneHook(st.targetGetCapabilities);
    DisableAndRemoveOneHook(st.targetGetState);

    st.origGetState = nullptr;
    st.origGetStateEx = nullptr;
    st.origGetCapabilities = nullptr;
    st.origSetState = nullptr;

    {
        std::lock_guard<std::mutex> stateLock(st.stateMutex);
        st.frameState = VirtualGamepadFrameState{};
        for (auto& p : st.pulses) {
            p = ButtonPulseEntry{};
        }
        st.lastReportedGamepad = XInputGamepadRaw{};
        st.packetNumber = 0;
    }

    st.rumbleLowFreqLeft.store(0.0f, std::memory_order_release);
    st.rumbleHighFreqRight.store(0.0f, std::memory_order_release);
    st.lastPollQpc.store(0, std::memory_order_release);
}

bool VirtualXInputHook::IsInstalled() const noexcept {
    return State().installed.load(std::memory_order_acquire);
}

bool VirtualXInputHook::IsActivelyPolledByEngine() const noexcept {
    auto& st = State();
    if (!st.installed.load(std::memory_order_acquire) ||
        !st.enabled.load(std::memory_order_acquire))
    {
        return false;
    }
    const int64_t lastQpc = st.lastPollQpc.load(std::memory_order_acquire);
    if (lastQpc <= 0 || st.qpcFrequency <= 0) {
        return false;
    }
    const int64_t nowQpc = QueryNowQpc();
    if (nowQpc < lastQpc) {
        return true;
    }
    const double elapsedSec = static_cast<double>(nowQpc - lastQpc) / static_cast<double>(st.qpcFrequency);
    return elapsedSec <= 0.50;
}

uint64_t VirtualXInputHook::GetTotalPollCount() const noexcept {
    return State().totalPollCount.load(std::memory_order_relaxed);
}

void VirtualXInputHook::UpdateFrameState(const VirtualGamepadFrameState& state, float dtSeconds) noexcept {
    auto& st = State();
    const float dt = (std::isfinite(dtSeconds) && dtSeconds > 0.0f)
        ? std::min(dtSeconds, 0.5f)
        : 0.0f;

    {
        std::lock_guard<std::mutex> lock(st.stateMutex);
        st.frameState = state;
        for (auto& p : st.pulses) {
            if (!p.active) continue;
            p.remainingSeconds = std::max(0.0f, p.remainingSeconds - dt);
            if (p.pollsObserved >= p.minEnginePolls && p.remainingSeconds <= 0.0f) {
                p.active = false;
            }
        }
    }

    st.enabled.store(state.enabled, std::memory_order_release);
}

void VirtualXInputHook::QueueButtonPulse(
    uint16_t buttonMask,
    uint32_t minEnginePolls,
    float minDurationSeconds) noexcept
{
    if (buttonMask == 0) return;

    const uint32_t safeMinPolls = std::max<uint32_t>(1u, minEnginePolls);
    const float safeMinDuration = (std::isfinite(minDurationSeconds) && minDurationSeconds > 0.0f)
        ? std::clamp(minDurationSeconds, 0.0f, 5.0f)
        : 0.0f;

    auto& st = State();
    std::lock_guard<std::mutex> lock(st.stateMutex);

    // Refresh existing matching pulse slot if already active
    for (auto& p : st.pulses) {
        if (p.active && p.buttonMask == buttonMask) {
            p.minEnginePolls = std::max(p.minEnginePolls, safeMinPolls);
            p.pollsObserved = 0;
            p.remainingSeconds = std::max(p.remainingSeconds, safeMinDuration);
            return;
        }
    }

    // Allocate first free slot
    for (auto& p : st.pulses) {
        if (!p.active) {
            p.active = true;
            p.buttonMask = buttonMask;
            p.minEnginePolls = safeMinPolls;
            p.pollsObserved = 0;
            p.remainingSeconds = safeMinDuration;
            return;
        }
    }

    // Queue full (unlikely with 24 slots): overwrite oldest/most-observed slot
    ButtonPulseEntry* best = &st.pulses[0];
    for (auto& p : st.pulses) {
        if (p.pollsObserved > best->pollsObserved) {
            best = &p;
        }
    }
    best->active = true;
    best->buttonMask = buttonMask;
    best->minEnginePolls = safeMinPolls;
    best->pollsObserved = 0;
    best->remainingSeconds = safeMinDuration;
}

void VirtualXInputHook::ClearAllInputs(bool keepConnected) noexcept {
    auto& st = State();
    {
        std::lock_guard<std::mutex> lock(st.stateMutex);
        st.frameState = VirtualGamepadFrameState{};
        st.frameState.enabled = keepConnected;
        for (auto& p : st.pulses) {
            p = ButtonPulseEntry{};
        }
    }
    st.enabled.store(keepConnected, std::memory_order_release);
}

void VirtualXInputHook::GetLatestRumble(float& outLowFreqLeft, float& outHighFreqRight) const noexcept {
    auto& st = State();
    outLowFreqLeft   = st.rumbleLowFreqLeft.load(std::memory_order_acquire);
    outHighFreqRight = st.rumbleHighFreqRight.load(std::memory_order_acquire);
}

int16_t VirtualXInputHook::FloatToThumbShort(float v) noexcept {
    if (!std::isfinite(v)) {
        return 0;
    }
    const float clamped = std::clamp(v, -1.0f, 1.0f);
    const long rounded = std::lround(clamped * 32767.0f);
    return static_cast<int16_t>(std::clamp<long>(rounded, -32767L, 32767L));
}

uint8_t VirtualXInputHook::FloatToTriggerByte(float v) noexcept {
    if (!std::isfinite(v)) {
        return 0;
    }
    const float clamped = std::clamp(v, 0.0f, 1.0f);
    const long rounded = std::lround(clamped * 255.0f);
    return static_cast<uint8_t>(std::clamp<long>(rounded, 0L, 255L));
}

} // namespace bf1vr::input
