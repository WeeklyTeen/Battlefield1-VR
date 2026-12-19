#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <imm.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <DirectXMath.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../bf1/FrostbiteGameRendererHook.hpp"
#include "../bf1/FrostbiteWeaponBridge.hpp"
#include "../input/VRInputMapper.hpp"
#include "../input/VirtualXInputHook.hpp"
#include "../math/XrMath.hpp"
#include "../module/VRConfig.hpp"
#include "../telemetry/VRTelemetryServer.hpp"
#include "../xr/XrActions.hpp"
#include "../xr/XrContext.hpp"
#include "D3D11PipelineProbe.hpp"
#include "VRHudOverlay.hpp"

// Forward declarations to avoid pulling <dxgi1_3.h> (DXGIGetDebugInterface1) into dxgi_proxy.cpp
struct ID3D11Device5;
struct ID3D11DeviceContext4;
struct ID3D11Fence;

namespace bf1vr::render {

enum class VRViewMode {
    Cinema,
    DirectHMD,
};

struct ScreenVertex {
    DirectX::XMFLOAT3 pos;
    DirectX::XMFLOAT2 uv;
};

struct alignas(16) ScreenConstantBufferData {
    DirectX::XMMATRIX modelViewProjection;
    DirectX::XMFLOAT4 uvScaleOffset;
    DirectX::XMFLOAT4 borderControl;  // x: 0=normal blit, 1=optical eyecup+reticle, 2=3D Circular Mortar Map; y=tanEyepieceHalf; z=reticleStyle; w=mag
    DirectX::XMFLOAT4 eyeFovTangents; // (tanLeft, tanRight, tanUp, tanDown) of current OpenXR eyeView.fov
    DirectX::XMFLOAT4 scopeTransform; // (centerTanX, centerTanY, cosRoll, sinRoll) for horizon-locked weapon-anchored floating eyepiece
};

struct ColorVertex {
    DirectX::XMFLOAT3 pos;
    DirectX::XMFLOAT4 col;
};

/**
 * Multi-frame (>= 4 frames AND >= 65ms) hardware ScanCode key-pulse queue.
 * Replaces 0-duration SendKeyTap so Frostbite's 60-90Hz BorderInputNode polling
 * never misses Reload / Menu / BigMap / fallback infantry actions.
 * Purely unit-testable via injectable `emitFn(uint16_t scanCode, bool isExtended, bool keyUp)`.
 */
class ScanCodePulseQueue {
public:
    static constexpr uint32_t kDefaultMinFrames = 4;
    static constexpr float    kDefaultMinSeconds = 0.065f;

    using EmitFn = std::function<void(uint16_t scanCode, bool isExtended, bool keyUp)>;

    struct ActivePulse {
        uint16_t vk = 0;
        uint16_t scanCode = 0;
        bool isExtended = false;
        uint32_t remainingFrames = 0;
        float remainingSeconds = 0.0f;
    };

    explicit ScanCodePulseQueue(EmitFn emitter = nullptr)
        : m_emitter(emitter ? std::move(emitter) : EmitWin32ScanCode) {}

    static void EmitWin32ScanCode(uint16_t scanCode, bool isExtended, bool keyUp) {
        if (scanCode == 0) return;
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = scanCode;
        in.ki.dwFlags = KEYEVENTF_SCANCODE |
                        (isExtended ? KEYEVENTF_EXTENDEDKEY : 0u) |
                        (keyUp ? KEYEVENTF_KEYUP : 0u);
        SendInput(1, &in, sizeof(INPUT));
    }

    static bool ResolveScanCode(uint16_t vk, uint16_t& outScan, bool& outExtended) noexcept {
        if (vk == 0) return false;
        const UINT mapped = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC_EX);
        if (mapped == 0) return false;
        outScan = static_cast<uint16_t>(mapped & 0xFFu);
        outExtended = ((mapped & 0xFF00u) == 0xE000u) || ((mapped & 0xFF00u) == 0xE100u);
        return outScan != 0;
    }

    bool Enqueue(uint16_t vk, uint32_t minFrames = kDefaultMinFrames, float minSeconds = kDefaultMinSeconds) {
        uint16_t scan = 0;
        bool ext = false;
        if (!ResolveScanCode(vk, scan, ext)) {
            return false;
        }
        return EnqueueRawScan(vk, scan, ext, minFrames, minSeconds);
    }

    bool EnqueueRawScan(
        uint16_t vk, uint16_t scanCode, bool isExtended,
        uint32_t minFrames = kDefaultMinFrames, float minSeconds = kDefaultMinSeconds)
    {
        if (scanCode == 0) return false;
        const uint32_t reqFrames = (minFrames > 0) ? minFrames : 1u;
        const float reqSec = (minSeconds > 0.0f) ? minSeconds : 0.0f;

        for (auto& p : m_active) {
            if (p.scanCode == scanCode && p.isExtended == isExtended) {
                p.remainingFrames = (std::max)(p.remainingFrames, reqFrames);
                p.remainingSeconds = (std::max)(p.remainingSeconds, reqSec);
                return true;
            }
        }

        m_active.push_back(ActivePulse{ vk, scanCode, isExtended, reqFrames, reqSec });
        ++m_totalPulsesEmitted;
        if (m_emitter) {
            m_emitter(scanCode, isExtended, false);
        }
        return true;
    }

    void Tick(float dtSeconds) {
        const float dt = (dtSeconds > 0.0f) ? dtSeconds : 0.0f;
        for (size_t i = 0; i < m_active.size();) {
            auto& p = m_active[i];
            if (p.remainingFrames > 0) --p.remainingFrames;
            p.remainingSeconds -= dt;

            if (p.remainingFrames == 0 && p.remainingSeconds <= 0.0f) {
                if (m_emitter) {
                    m_emitter(p.scanCode, p.isExtended, true);
                }
                m_active.erase(m_active.begin() + static_cast<ptrdiff_t>(i));
            } else {
                ++i;
            }
        }
    }

    void ReleaseAll() {
        for (const auto& p : m_active) {
            if (m_emitter) {
                m_emitter(p.scanCode, p.isExtended, true);
            }
        }
        m_active.clear();
    }

    bool IsEmpty() const noexcept { return m_active.empty(); }
    size_t ActiveCount() const noexcept { return m_active.size(); }
    uint64_t TotalPulsesEmitted() const noexcept { return m_totalPulsesEmitted; }

private:
    EmitFn m_emitter;
    std::vector<ActivePulse> m_active;
    uint64_t m_totalPulsesEmitted = 0;
};

/**
 * D3D11 / OpenXR 呈现与同 Tick 立体帧调度器：
 *   - 实现 IStereoFrameController，与 FrostbiteGameRendererHook 堆影子虚表协同完成：
 *       * 菜单/Bink预渲染视频：自动切换 Cinema 悬浮巨幕 + 3D 手柄激光指针；
 *       * 全部实时 3D 镜头（步兵 / 载具固定武器 / 强制过场与阵亡切人）：自动切换 DirectHMD 同仿真 Tick 双遍真双目立体渲染；
 *       * 强制过场与阵亡切人自动平滑启用外围 Comfort Vignette 防晕黑边；
 *   - 与 SteamVR 1:1 窗口锁步 + 内部 2720px ResolutionScale 同步；
 *   - 完整集成 VRConfigStore、VRInputMapper (AimPose + 符合人体工学偏移)、BorderInputNode 原生输入 + 4 帧 ScanCode 兜底队列、
 *     XrActions 分类触觉震动、FrostbiteWeaponBridge、VRHudOverlay (护木提示环 + 头显微调试卡) 与 VRTelemetryServer。
 */
class VRGamePresenter final : public bf1::IStereoFrameController {
public:
    VRGamePresenter();
    ~VRGamePresenter() override;

    bool InitializeD3D11Resources(IDXGISwapChain* swapChain);

    // 返回 true 表示允许调用底层原版 IDXGISwapChain::Present 更新桌面镜像；
    // 返回 false 表示当前为同 Tick 双遍渲染的左眼中间遍，跳过桌面翻转直接返回 S_OK。
    bool OnPresent(IDXGISwapChain* swapChain);

    // Branch 1: 供 dxgi_proxy 重入护栏 (tl_inPresentHook) 在零锁零状态污染下累计驱动层递归插帧 Present
    void RecordReenteredPresent() noexcept {
        m_reenteredPresentCount.fetch_add(1, std::memory_order_relaxed);
    }

    bool IsOpenXRRunning() const;

    // Branch 4 纯函数：按 GPU 独立显存容量 (DedicatedVideoMemory) 计算安全单眼最大边长上限
    //   <= 8.5 GB -> 2496px | <= 12.5 GB -> 3168px | > 12.5 GB -> 4320px
    static constexpr UINT ComputeVramSafeMaxEyeDimension(uint64_t dedicatedVramBytes) noexcept {
        constexpr uint64_t kMiB = 1024ULL * 1024ULL;
        constexpr uint64_t kTier8_5GB  = 8704ULL * kMiB;
        constexpr uint64_t kTier12_5GB = 12800ULL * kMiB;
        if (dedicatedVramBytes == 0) {
            return 3168u;
        }
        if (dedicatedVramBytes <= kTier8_5GB) {
            return 2496u;
        }
        if (dedicatedVramBytes <= kTier12_5GB) {
            return 3168u;
        }
        return 4320u;
    }

    // Branch 1 纯函数：判定未标记驱动插帧 Present 是否达到 Smooth Motion / AFMF 告警阈值
    static constexpr bool EvaluateFrameGenDetected(uint64_t untaggedCount, uint64_t matchedCount) noexcept {
        return (untaggedCount >= 30u) &&
               (matchedCount > 0u) &&
               (static_cast<double>(untaggedCount) / static_cast<double>(matchedCount) >= 0.40);
    }

    // Branch 3 纯函数：模式切换 SwapChain Resize 最小冷却护栏 (>= 800ms)
    static constexpr bool IsModeResizeCooldownElapsed(double elapsedSeconds, double minCooldownSeconds = 0.80) noexcept {
        return elapsedSeconds >= minCooldownSeconds;
    }

    // 计算对齐至偶像素并限幅到安全 D3D11 区间 [512..maxDimCap] 的目标单眼分辨率维度（Wave 6 + Branch 4 显存安全上限）
    static inline UINT ComputeTargetEyeDimension(
        uint32_t recommendedDim,
        float resolutionScale = 1.0f,
        UINT maxDimCap = 8192u) noexcept
    {
        if (recommendedDim == 0) return 0;
        const float clampedScale = std::clamp(resolutionScale, 0.50f, 2.00f);
        const float scaled = static_cast<float>(recommendedDim) * clampedScale;
        const float upperBound = static_cast<float>(std::clamp(maxDimCap, 512u, 8192u));
        uint32_t clamped = static_cast<uint32_t>(std::clamp(scaled, 512.0f, upperBound));
        clamped &= ~1u; // align to even pixels for half-res / HiZ buffers
        if (clamped < 512u) clamped = 512u;
        return static_cast<UINT>(clamped);
    }

    // Wave 6 纯函数：将可能超出桌面分辨率的客户端屏幕矩形与显示器工作区求交，确保 ClipCursor 与居中光标绝不落入任务栏或屏外
    static inline bool ComputeVisibleClipRectAndCenter(
        const RECT& rawClientScreenRc,
        const RECT& monitorWorkRc,
        RECT& outVisibleRc,
        POINT& outCenter) noexcept
    {
        RECT clipped{};
        clipped.left   = (std::max)(rawClientScreenRc.left,   monitorWorkRc.left);
        clipped.top    = (std::max)(rawClientScreenRc.top,    monitorWorkRc.top);
        clipped.right  = (std::min)(rawClientScreenRc.right,  monitorWorkRc.right);
        clipped.bottom = (std::min)(rawClientScreenRc.bottom, monitorWorkRc.bottom);
        if ((clipped.right - clipped.left) < 32 || (clipped.bottom - clipped.top) < 32) {
            return false;
        }
        outVisibleRc = clipped;
        outCenter = POINT{ (clipped.left + clipped.right) / 2, (clipped.top + clipped.bottom) / 2 };
        return true;
    }

    static constexpr float kMortarMapHalfExtentMeters     = 0.25f;        // 0.50m diameter full 512x512 artillery tactical map board
    static constexpr float kMortarMapForwardOffsetMeters  = 0.485f;
    static constexpr float kMortarMapLeftOffsetMeters     = 0.285f;
    static constexpr float kMortarMapDownOffsetMeters     = 0.420f;
    static constexpr float kMortarMapTiltUpRadians        = -0.95993109f; // -55.0 deg around local +X (tilts +Z normal upward 55 deg toward face)
    static constexpr float kMortarHudCardLocalOffsetY     = 0.335f;       // +8.5cm outside outer top brass rim (r = 0.250m)
    static constexpr float kMortarHudCardLocalOffsetZ     = 0.020f;
    static constexpr float kOpticalEyepieceMinHalfAngleRad = 0.20f;
    static constexpr float kOpticalEyepieceMaxHalfAngleRad = 0.85f;
    static constexpr float kVehicleSeatLeashMeters         = 0.30f; // Wave 12.1: Physical walk-away snapback across all vehicle/emplacement seats & W4 passengers
    static constexpr float kSupportMortarLeashMeters       = 0.45f; // Wave 12.1: Kneeling Support Mortar generous radius
    static constexpr float kVehicleDriverLeashMeters       = kVehicleSeatLeashMeters;
    static constexpr float kVehicleOpenSeatLeashMeters     = kVehicleSeatLeashMeters;

    // Wave 12.1 / 13 纯函数：计算任意载具/固定阵地武器席位（含 W4 乘客、D4 飞机、D5 骑兵）的物理走离回弹半径（米）：
    //   - 空中跟弹视角 (inMortarShellCamera) 或 3P 信鸽 (isWarPigeon3P)：0.0f（无需座椅回弹）；
    //   - 支援兵跪姿迫击炮 (inDeployedMortar && !inMortarShellCamera)：0.45m；
    //   - 其余所有受控载具/固定阵地武器席位（含 D4 飞机、D5 骑兵马鞍及 W4 乘客）：统一 0.30m（配合渲染端 0.22m 硬球形限位，绝不穿出装甲板）。
    static constexpr float ComputeVehicleSeatLeashRadiusMeters(
        bool inVehicleDriver,
        bool inMountedWeapon,
        bool isMountedWeaponDamped,
        bool inIndirectArtillery,
        bool inVehiclePassenger6DoF,
        bool isStationaryMount,
        bool inDeployedMortar,
        bool inMortarShellCamera,
        bool isWarPigeon3P = false) noexcept
    {
        (void)isMountedWeaponDamped;
        (void)isStationaryMount;
        if (inMortarShellCamera || isWarPigeon3P) {
            return 0.0f;
        }
        if (inDeployedMortar) {
            return kSupportMortarLeashMeters;
        }
        const bool inAnyVehicleSeat =
            inVehicleDriver || inMountedWeapon || inIndirectArtillery || inVehiclePassenger6DoF;
        if (!inAnyVehicleSeat) {
            return 0.0f;
        }
        return kVehicleSeatLeashMeters;
    }

    // Wave 12.1 / 13 纯函数：填充 DirectHMD 下的虚拟 XInput 载具/步兵驱动轴与开火/瞄具扳机映射：
    //   - Case A (D1_TransportDriver / InputConcepts_Car): xinputPolled 时 thumbLX=antiDeadzone(bodyMoveX), thumbLY=0,
    //     RT=forward gas, LT=reverse/brake, LB=fire (M.A.S. 15 鱼雷 / 汽车喇叭)；
    //   - Case B (W1/W2/W3/D2/D3/D4/D5): xinputPolled 时 RT=fire (ConceptFire), LT=zoom/charge (ConceptZoom),
    //     thumbLX/LY=antiDeadzone({bodyMoveX, bodyMoveY}) 平滑模拟驾驶/飞行油门方向舵/战马控缰，D5 疾驰冲刺置 L3；
    //   - W4 乘客：thumbLX/LY=0，RT=fire，LT=zoom；
    //   - 步兵：thumbLX/LY=antiDeadzone({bodyMoveX, bodyMoveY})，RT=fire，LT=zoom。
    static inline void PopulateDirectHmdXInputDriveAndTriggers(
        bf1::VehicleSeatArchetype seatArchetype,
        bool inControlledVehicleSeat,
        bool inVehiclePassenger6DoF,
        bool xinputPolled,
        float bodyMoveX,
        float bodyMoveY,
        bool fireAllowed,
        bool engineSecondaryUseHeld,
        input::VirtualGamepadFrameState& ioPad,
        bool cavalrySprintHeld = false) noexcept
    {
        if (inControlledVehicleSeat) {
            if (!xinputPolled) {
                ioPad.thumbLX = 0.0f;
                ioPad.thumbLY = 0.0f;
                ioPad.rightTrigger = 0.0f;
                ioPad.leftTrigger  = 0.0f;
                return;
            }
            if (seatArchetype == bf1::VehicleSeatArchetype::D1_TransportDriver) {
                const XrVector2f compSteer = input::VRInputMapper::ApplyBf1GamepadAntiDeadzone(
                    { bodyMoveX, 0.0f }, 0.225f);
                ioPad.thumbLX = compSteer.x;
                ioPad.thumbLY = 0.0f;
                ioPad.rightTrigger = (bodyMoveY >  0.02f) ? std::clamp(bodyMoveY,  0.0f, 1.0f) : 0.0f;
                ioPad.leftTrigger  = (bodyMoveY < -0.02f) ? std::clamp(-bodyMoveY, 0.0f, 1.0f) : 0.0f;
                if (fireAllowed) {
                    ioPad.heldButtons |= input::kXInputBtnLeftShoulder;
                }
            } else {
                const XrVector2f compMove = input::VRInputMapper::ApplyBf1GamepadAntiDeadzone(
                    { bodyMoveX, bodyMoveY }, 0.225f);
                ioPad.thumbLX = compMove.x;
                ioPad.thumbLY = compMove.y;
                ioPad.rightTrigger = fireAllowed ? 1.0f : 0.0f;
                ioPad.leftTrigger  = engineSecondaryUseHeld ? 1.0f : 0.0f;
                if (seatArchetype == bf1::VehicleSeatArchetype::D5_CavalryRider && cavalrySprintHeld) {
                    ioPad.heldButtons |= input::kXInputBtnLeftThumb;
                }
            }
            return;
        }

        if (!inVehiclePassenger6DoF) {
            const XrVector2f compMove = input::VRInputMapper::ApplyBf1GamepadAntiDeadzone(
                { bodyMoveX, bodyMoveY }, 0.225f);
            ioPad.thumbLX = compMove.x;
            ioPad.thumbLY = compMove.y;
        }
        ioPad.rightTrigger = fireAllowed ? 1.0f : 0.0f;
        ioPad.leftTrigger  = engineSecondaryUseHeld ? 1.0f : 0.0f;
    }

    // Wave 13.1 纯函数：受控载具/战马左摇杆单次逆旋分流：
    //   - XInput (pad.thumbLX/LY) 与 IKB/Win32 兜底路径在此将马身左摇杆逆旋至 ClientAimEntity 瞄准空间（精确一次）；
    //   - BorderInputNode (m_sharedNativeInput) 透传原始马身左摇杆，由 FrostbiteWeaponBridge::OnSimulationOrRenderTick
    //     用同帧实测 cavalryAimYawRad 逆旋一次，彻底杜绝双重旋转！
    static inline void RouteControlledVehicleDriveStick(
        const XrVector2f& rawVehicleDriveStick,
        bool inCavalryRider,
        bool hasMountHullTransform,
        bool hasCavalryAimYaw,
        float mountHullYawRad,
        float cavalryAimYawRad,
        float& outXInputAndFallbackMoveX,
        float& outXInputAndFallbackMoveY,
        float& outNativeBorderMoveX,
        float& outNativeBorderMoveY) noexcept
    {
        const float rawX = std::clamp(rawVehicleDriveStick.x, -1.0f, 1.0f);
        const float rawY = std::clamp(rawVehicleDriveStick.y, -1.0f, 1.0f);
        outNativeBorderMoveX = rawX;
        outNativeBorderMoveY = rawY;
        outXInputAndFallbackMoveX = rawX;
        outXInputAndFallbackMoveY = rawY;
        if (inCavalryRider && hasMountHullTransform && hasCavalryAimYaw) {
            bf1::FrostbiteWeaponBridge::TransformCavalryStickToAimRelative(
                rawX,
                rawY,
                mountHullYawRad,
                cavalryAimYawRad,
                outXInputAndFallbackMoveX,
                outXInputAndFallbackMoveY);
        }
    }

    // Wave 12 纯函数：计算短按 A (SwitchVehicleFireType) 时的目标载具武器槽索引 (0..2)：
    //   - 常规双武器席位（坦克主/副武器、迫击炮 HE/SMOKE）：在 0 <-> 1 间切换；
    //   - 三弹种曲射火炮（如 BL 9.2 攻城巨炮 高爆/毒气/烟雾）：在 0 -> 1 -> 2 -> 0 间循环！
    static constexpr int32_t ComputeNextVehicleFireTypeSlot(
        int32_t observedSlot,
        int32_t lastToggleSlot,
        bool stuckOnSameObservedSlot,
        bool inIndirectArtillery,
        int32_t vehicleSlotCount,
        bool hasMultipleWeapons) noexcept
    {
        const int32_t cycleCount =
            (inIndirectArtillery && vehicleSlotCount >= 3)
                ? ((vehicleSlotCount < 3) ? vehicleSlotCount : 3)
                : 2;
        int32_t baseSlot = lastToggleSlot;
        if (hasMultipleWeapons && !stuckOnSameObservedSlot &&
            observedSlot >= 0 && observedSlot < cycleCount)
        {
            baseSlot = observedSlot;
        }
        if (baseSlot < 0 || baseSlot >= cycleCount) {
            baseSlot = 0;
        }
        return (baseSlot + 1) % cycleCount;
    }

    // Wave 11.3 纯函数：按 DICE 原生 MPSoldierHudWidget EBX 解包的迫击炮专属放大版大地图完整尺寸重新采样：
    //   - 步兵常态小地图为 Vec2(256, 256)，而架设迫击炮/火炮时 DynamicDataContainer 自动将 MinimapWidget.Size 切换为 Vec2(512, 512)，
    //     锚点 Anchor=(0.0, 1.0) 左下角、Offset=(50.0, -50.0)，即虚拟 1920x1080 画布下完整圆盘位于 [50..562] x [50..562]，
    //     圆心严格在 (306.0, 306.0)、半径 256.0！
    //   - 取外框直径 kVirtDiam = 544.0 (left=34.0, bottom=34.0)，令 PS 内圈铜框边界 (r = 0.948 -> 0.948 * 272 = 257.86 px)
    //     100% 完整包裹整张 512x512 迫击炮火炮大地图、红点与街道底图（同时放开 16:9 下 mapDv=544/1080=0.5037 的上限至 0.85）！
    static inline DirectX::XMFLOAT4 ComputeMortarMapUvScaleOffset(UINT screenWidth, UINT screenHeight) noexcept {
        const float W = static_cast<float>((std::max)(screenWidth, 1u));
        const float H = static_cast<float>((std::max)(screenHeight, 1u));
        const float uiScale = (std::min)(W / 1920.0f, H / 1080.0f);
        constexpr float kVirtDiam   = 544.0f;
        constexpr float kVirtLeft   = 34.0f;
        constexpr float kVirtBottom = 34.0f;
        const float diamPx = kVirtDiam * uiScale;
        const float leftPx = kVirtLeft * uiScale;
        const float botPx  = kVirtBottom * uiScale;
        const float mapDu  = std::clamp(diamPx / W, 0.08f, 0.85f);
        const float mapDv  = std::clamp(diamPx / H, 0.08f, 0.85f);
        const float mapU0  = std::clamp(leftPx / W, 0.0f, 1.0f - mapDu);
        const float mapV0  = std::clamp(1.0f - (botPx + diamPx) / H, 0.0f, 1.0f - mapDv);
        return DirectX::XMFLOAT4(mapDu, mapDv, mapU0, mapV0);
    }

    // Wave 11.2 纯函数：迫击炮跪姿左下方侧置斜面战术地图世界矩阵
    //   - 相对 mortar1pEyeWorldPos 前方 +0.485m、左侧 -0.285m、下方 -0.420m（约 36.8° 舒适俯视俯角，与升空跟弹俯视角度一致）；
    //   - 绕局部 X 轴朝脸仰起 55° 并水平朝向人眼，使盘面法线 (+Z) 正对玩家俯视视线 (dot > 0.94)。
    static inline DirectX::XMMATRIX ComputeMortarMapBoardToWorld(
        const DirectX::XMFLOAT3& eyeWorldPos,
        const DirectX::XMFLOAT2& rawFwdXZ,
        DirectX::XMFLOAT3* outBoardCenterWorld = nullptr) noexcept
    {
        const float fLen = std::sqrt(rawFwdXZ.x * rawFwdXZ.x + rawFwdXZ.y * rawFwdXZ.y);
        const DirectX::XMFLOAT2 fwdXZ = (std::isfinite(fLen) && fLen > 1e-4f)
            ? DirectX::XMFLOAT2(rawFwdXZ.x / fLen, rawFwdXZ.y / fLen)
            : DirectX::XMFLOAT2(0.0f, -1.0f);
        const DirectX::XMFLOAT2 rightXZ(-fwdXZ.y, fwdXZ.x); // cross((fwdX,0,fwdZ), (0,1,0)) = (-fwdZ, 0, fwdX)

        const DirectX::XMFLOAT3 boardCenterW(
            eyeWorldPos.x + fwdXZ.x * kMortarMapForwardOffsetMeters - rightXZ.x * kMortarMapLeftOffsetMeters,
            eyeWorldPos.y - kMortarMapDownOffsetMeters,
            eyeWorldPos.z + fwdXZ.y * kMortarMapForwardOffsetMeters - rightXZ.y * kMortarMapLeftOffsetMeters);
        if (outBoardCenterWorld != nullptr) {
            *outBoardCenterWorld = boardCenterW;
        }
        const float toEyeX = eyeWorldPos.x - boardCenterW.x;
        const float toEyeZ = eyeWorldPos.z - boardCenterW.z;
        const float boardYawW = std::atan2(toEyeX, toEyeZ);
        return DirectX::XMMatrixRotationX(kMortarMapTiltUpRadians) *
               DirectX::XMMatrixRotationY(boardYawW) *
               DirectX::XMMatrixTranslation(boardCenterW.x, boardCenterW.y, boardCenterW.z);
    }

    void OnResizeBuffersPre();
    void OnResizeBuffersPost(IDXGISwapChain* swapChain, UINT width, UINT height);
    void Shutdown();

    // ---- IStereoFrameController 跨线程双阶段立体调度实现 ----
    bool LatchStereoTickOnMainThread(
        bf1::ActiveCameraKind activeCameraKind,
        bool allowRealtime3DStereo,
        float liveLocalEyeHeightMeters,
        bf1::StereoTickSnapshot& outSnapshot) override;
    void EnqueueSubmittedEnginePass(bf1::EnginePassKind kind, const bf1::StereoTickSnapshot& snapshot) override;
    void UpdateEnqueuedEnginePassKind(uint64_t pairId, bf1::EnginePassKind newKind) override;
    void CancelEnqueuedEnginePassIfUntouched(bf1::EnginePassKind kind, uint64_t pairId) override;

private:
    struct QueuedEnginePass {
        bf1::EnginePassKind kind = bf1::EnginePassKind::CinemaFlat;
        bf1::ActiveCameraKind cameraKind = bf1::ActiveCameraKind::NoneOrMenu;
        bool requiresComfortVignette = false;
        uint64_t pairId = 0;
        uint64_t enginePassToken = 0;
        bool hasEnginePassToken = false;
        XrView leftView{ XR_TYPE_VIEW };
        XrView rightView{ XR_TYPE_VIEW };
        XrView monoCenterView{ XR_TYPE_VIEW };
        bool hasValidPoses = false;
        DirectX::XMFLOAT4X4 stageToWorldMatrix = bf1::MakeIdentityFloat4x4();
        bool hasStageToWorldMatrix = false;
        uint8_t opticalScopeEyeMask = 0;
        float opticalEyepieceHalfAngleRad = bf1::kRifleScopeEyepieceHalfAngleRad;
        float opticalMagnification = 1.0f;
        bool opticalScopeIsPeriscope = false;
        bool hasOpticalCameraMatrices = false;
        DirectX::XMFLOAT4X4 opticalCameraWorldMat[2]{ bf1::MakeIdentityFloat4x4(), bf1::MakeIdentityFloat4x4() };
        bf1::VehicleOpticalSightShape opticalSightShape = bf1::VehicleOpticalSightShape::None;
        float vehicleDynamicRollVignetteStrength = 0.0f;
    };

    static constexpr uint32_t kAsyncSlots = 2;

    struct AsyncSharedEyeSlot {
        // Owned by Frostbite's m_device (written on TID_Dx via CopyResource)
        // Wave 9.2: Deduplicated to 2 shared textures per slot (left also holds single-buffer CinemaFlat/Mono6DoF)
        Microsoft::WRL::ComPtr<ID3D11Texture2D> gameLeftTex;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> gameRightTex;

        // Opened on secondary m_xrDevice (read on TID_XrSubmit after GPU fence Wait)
        Microsoft::WRL::ComPtr<ID3D11Texture2D> xrLeftTex;
        Microsoft::WRL::ComPtr<ID3D11Texture2D> xrRightTex;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> xrLeftSRV;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> xrLeftSRV_sRGB;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> xrRightSRV;
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> xrRightSRV_sRGB;
    };

    struct AsyncXrFramePacket {
        uint32_t slotIdx = 0;
        uint64_t fenceValue = 0;
        VRViewMode activeViewMode = VRViewMode::Cinema;
        bool useSeparateStereoTextures = false;
        bool useStereoViews = false;
        bool singleBufferInRightTex = false;
        QueuedEnginePass currentPass{};
        bf1::WeaponBridgeState weaponState{};
        VRConfig activeConfig{};
        float dtSeconds = 1.0f / 90.0f;
        uint64_t presentCount = 0;
        UINT screenWidth = 0;
        UINT screenHeight = 0;
        bool enter3DTransition = false;
        bool leave3DTransition = false;
        bf1::ActiveCameraKind activeCameraKind = bf1::ActiveCameraKind::NoneOrMenu;
        float liveLocalEyeHeight = 1.56f;
    };

    ID3D11Device* GetVrDevice() const noexcept {
        return (m_asyncXrPipelineActive && m_xrDevice) ? m_xrDevice.Get() : m_device.Get();
    }
    ID3D11DeviceContext* GetVrContext() const noexcept {
        return (m_asyncXrPipelineActive && m_xrImmediateContext) ? m_xrImmediateContext.Get() : m_context.Get();
    }

    bool InitializeSecondaryXrDevice();
    void ShutdownSecondaryXrDevice();
    void PaceGpuInFlightDepth();
    bool CreateSharedTexturePair(
        const D3D11_TEXTURE2D_DESC& baseDesc,
        DXGI_FORMAT unormFormat,
        DXGI_FORMAT srgbFormat,
        Microsoft::WRL::ComPtr<ID3D11Texture2D>& outGameTex,
        Microsoft::WRL::ComPtr<ID3D11Texture2D>& outXrTex,
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outXrSrvUnorm,
        Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>& outXrSrvSrgb);
    void StartAsyncXrWorker();
    void DrainAsyncXrWorker();
    void StopAsyncXrWorker();
    void AsyncXrWorkerLoop();
    void ProcessOpenXrFrame(const AsyncXrFramePacket& pkt, bool onAsyncWorker);

    QueuedEnginePass PopNextEnginePassForPresent(bool* outMatchedEnginePass = nullptr);
    void CheckAndTriggerFrameGenWarning();
    bool IsModeResizeCooldownActive(double minCooldownSec = 0.80) const noexcept;
    void RecordModeResizeTimestamp() noexcept;
    void PublishPoseSnapshotToMainThread(
        const std::vector<XrView>& nextTickViews,
        bool posesValid,
        const XrPosef& rightWeaponPose,
        bool rightWeaponTracked,
        const XrPosef& leftHandPose,
        bool leftHandTracked,
        VRViewMode activeViewMode,
        const VRConfig& cfg);
    bool InitializeOpenXR();
    bool CreateScreenResources(UINT width, UINT height, DXGI_FORMAT backBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM);
    void UpdateCinemaQuadAspect();
    void UpdateCinemaLazyFollowPose(const std::vector<XrView>& views, float dtSeconds, const VRConfig& cfg);
    DirectX::XMMATRIX GetCinemaScreenToStageMatrix() const noexcept;
    void UpdateDesiredVrResolutionFromOpenXR();
    void SyncWindowToSteamVrResolution(IDXGISwapChain* swapChain);
    void SyncWindowToCinemaDesktopWorkArea(IDXGISwapChain* swapChain);
    void RestoreDesktopWindowRect(const char* reason);
    void EnsureVrWindowSubclassInstalled();
    void UninstallVrWindowSubclass();
    bool GetRawAndVisibleClientScreenRect(RECT& outRawRc, RECT& outVisibleRc, POINT& outCenter) const;
    bool GetClientScreenRectAndCenter(RECT& outScreenRect, POINT& outCenter) const;
    void ResetCinemaInteractionState(bool releaseMouseLeftUp);
    void ReclaimGameWindowForeground(bool forceImmediate);
    void EnsureGameWindowFocusedAndCursorLocked();
    void ReleaseVrCursorClip();
    void DisableWin32ImeOnGameWindow();
    void PollDesktopHotkeys();
    void PerformHmdRecenter(const std::vector<XrView>& views, const char* reason);
    void AlignStagePoseAndYawWithoutStandingCalib(const std::vector<XrView>& views, const char* reason, bool restoreStandingStageY = false);
    void SnapStagePositionToHmdPreservingYaw(const XrPosef& centerHmdPose, const char* reason);
    void SnapStageHorizontalPositionPreservingYawAndHeight(const XrPosef& centerHmdPose, const char* reason);
    void CyclePreferredStereoMode(const char* triggerSource);
    void ReleaseHeldGameplayInputs();
    void BuildControllerGeometry(
        std::vector<ColorVertex>& verts,
        const DirectX::XMMATRIX& worldFromTracking,
        VRViewMode activeViewMode);
    void DispatchDiscreteAction(
        input::GameplayAction action,
        bool nativeInputActive,
        uint32_t& ioNativeTriggerMask,
        const std::vector<XrView>& views,
        const bf1::WeaponBridgeState& weaponState,
        VRConfig& cfg);
    void UpdateInteraction(
        const DirectX::XMMATRIX& worldFromTracking,
        const std::vector<XrView>& views,
        float dtSeconds,
        const bf1::WeaponBridgeState& weaponState,
        VRViewMode activeViewMode,
        VRConfig& cfg,
        const DirectX::XMFLOAT4X4* stageToWorldMat = nullptr);
    void DispatchWeaponAndWallHaptics(
        const bf1::WeaponBridgeState& weaponState,
        VRViewMode activeViewMode,
        const VRConfig& cfg);
    void CompositeAndSubmitOpenXRFrame(
        const XrFrameState& frameState,
        const std::vector<XrView>& views,
        bool viewsLocated,
        VRViewMode activeViewMode,
        bool useSeparateStereoTextures,
        const QueuedEnginePass& currentPass,
        const bf1::WeaponBridgeState& weaponState,
        float dtSeconds,
        ID3D11ShaderResourceView* copySrvUnorm,
        ID3D11ShaderResourceView* copySrvSrgb,
        ID3D11ShaderResourceView* leftSrvUnorm,
        ID3D11ShaderResourceView* leftSrvSrgb,
        ID3D11ShaderResourceView* rightSrvUnorm,
        ID3D11ShaderResourceView* rightSrvSrgb,
        const VRConfig& cfg);
    void RecordFrameTimingStats();

    // ---- 配置、输入映射、多帧 ScanCode 队列与双向遥测 ----
    VRConfigStore m_configStore;
    VRConfig m_activeConfig{};
    input::VRInputMapper m_inputMapper;
    input::VRInputFrameOutput m_lastInputOutput{};
    ScanCodePulseQueue m_scanCodeQueue;
    telemetry::VRTelemetryServer m_telemetryServer;

    // ---- D3D11 资源（Game Device = TID_Dx；Secondary VR Device = TID_XrSubmit）----
    Microsoft::WRL::ComPtr<ID3D11Device> m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_context;
    Microsoft::WRL::ComPtr<ID3D11Device5> m_gameDevice5;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> m_gameContext4;
    Microsoft::WRL::ComPtr<ID3D11Fence> m_gameFence;

    Microsoft::WRL::ComPtr<ID3D11Device> m_xrDevice;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> m_xrImmediateContext;
    Microsoft::WRL::ComPtr<ID3D11Device5> m_xrDevice5;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext4> m_xrContext4;
    Microsoft::WRL::ComPtr<ID3D11Fence> m_xrFence;
    uint64_t m_sharedFenceValue = 0;
    uint64_t m_lastPacedFenceTarget = 0;
    HANDLE m_gpuPaceEvent = nullptr;
    UINT m_savedGameMaxFrameLatency = 0;
    bool m_hasSavedGameMaxFrameLatency = false;

    bool m_asyncXrPipelineActive = false;
    std::array<AsyncSharedEyeSlot, kAsyncSlots> m_asyncSlots{};
    uint32_t m_asyncWriteSlot = 0;
    uint32_t m_capturedLeftSlot = 0;

    std::mutex m_asyncMutex;
    std::condition_variable m_asyncQueueCv;
    std::condition_variable m_asyncSlotFreeCv;
    std::deque<AsyncXrFramePacket> m_asyncPacketQueue;
    std::array<bool, kAsyncSlots> m_asyncSlotInUse{ false, false };
    uint32_t m_asyncInFlightCount = 0;
    bool m_asyncStopRequested = false;
    std::atomic<bool> m_asyncExitRequested{ false };
    std::thread m_asyncXrThread;
    std::atomic<uint32_t> m_xrEyeRecommendedW{ 0 };
    std::atomic<uint32_t> m_xrEyeRecommendedH{ 0 };
    std::atomic<bool> m_xrSessionRunningAtomic{ false };
    std::atomic<bool> m_xrSessionFocusedAtomic{ false };
    std::atomic<float> m_xrDisplayPeriodSecAtomic{ 1.0f / 90.0f };

    // Branch 4: GPU 适配器信息与按显存容量限定的单眼安全分辨率上限
    std::string m_gpuAdapterName;
    uint64_t m_gpuDedicatedVramBytes = 0;
    UINT m_vramSafeMaxEyeDim = 4320u;

    // Branch 1: 驱动层插帧 (Smooth Motion / AFMF) 检测与一次性 8s HUD 告警状态
    uint64_t m_nextFallbackEnginePassToken = 0;
    bool m_hasIssuedEnginePassToken = false;
    uint64_t m_matchedEnginePresentCount = 0;
    uint64_t m_untaggedInterpolatedPresentCount = 0;
    uint32_t m_consecutiveUntaggedCinemaPresents = 0;
    std::atomic<uint64_t> m_reenteredPresentCount{ 0 };
    std::atomic<bool> m_frameGenWarningTriggered{ false };
    std::atomic<bool> m_frameGenBannerArmPending{ false };
    float m_frameGenBannerRemainingSec = 0.0f;

    // Branch 3 & 4: 模式切换 Resize 防抖冷却锁 (>=800ms) 与无边框窗口归一化记录
    LARGE_INTEGER m_lastModeResizeQpc{};
    bool m_hasNormalizedPopupWindow = false;

    HWND m_hWnd = nullptr;
    UINT m_screenWidth = 0;
    UINT m_screenHeight = 0;
    float m_cinemaHalfW = 1.6f;
    float m_cinemaHalfH = 0.9f;

    // SteamVR 1:1 原生单眼窗口锁步状态（Wave 6: 直接跟随 OpenXR recommendedImageRectWidth x Height，engineResolutionScale = 1.0）
    UINT m_desiredVrWidth = 0;
    UINT m_desiredVrHeight = 0;
    float m_computedEngineResScale = 1.0f;
    RECT m_savedDesktopWindowRect{};
    bool m_hasSavedDesktopWindowRect = false;
    UINT m_lastTriggeredVrWidth = 0;
    UINT m_lastTriggeredVrHeight = 0;
    uint32_t m_resizeTriggerAttempts = 0;
    uint64_t m_lastResizeTriggerFrame = 0;
    UINT m_lastTriggeredCinemaWidth = 0;
    UINT m_lastTriggeredCinemaHeight = 0;
    uint32_t m_cinemaResizeTriggerAttempts = 0;
    uint64_t m_lastCinemaResizeTriggerFrame = 0;
    uint32_t m_continuousCinemaFrames = 0;
    bool m_loggedFullscreenAutoExit = false;

    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_vs;
    Microsoft::WRL::ComPtr<ID3D11VertexShader> m_colorVS;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_ps;
    Microsoft::WRL::ComPtr<ID3D11PixelShader> m_colorPS;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> m_layout;
    Microsoft::WRL::ComPtr<ID3D11InputLayout> m_colorLayout;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_screenVB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_screenIB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_fullscreenVB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_fullscreenIB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_mortarMapVB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_dynamicLinesVB;
    Microsoft::WRL::ComPtr<ID3D11Buffer> m_constantBuffer;
    Microsoft::WRL::ComPtr<ID3D11SamplerState> m_samplerState;
    Microsoft::WRL::ComPtr<ID3D11RasterizerState> m_rasterizerState;
    Microsoft::WRL::ComPtr<ID3D11DepthStencilState> m_depthStencilState;

    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_copyTexture;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_leftTexture;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> m_rightTexture;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_copySRV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_leftSRV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_rightSRV;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_copySRV_sRGB;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_leftSRV_sRGB;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> m_rightSRV_sRGB;
    DXGI_FORMAT m_backBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    bool m_hasLeftEyeCapture = false;
    bool m_hasStereoEyeFrames = false;
    uint64_t m_capturedLeftPairId = 0;

    bool m_d3d11Initialized = false;
    UINT m_dynamicLinesCapacity = 1024;
    VRHudOverlay m_hudOverlay;

    // ---- OpenXR、6DoF 重定位与双线程 (TID_Main <-> TID_Dx) 同步状态 ----
    VRViewMode m_viewMode = VRViewMode::Cinema;
    bf1::ActiveCameraKind m_activeCameraKind = bf1::ActiveCameraKind::NoneOrMenu;
    bf1::VRStereoMode m_preferredStereoMode = bf1::VRStereoMode::StereoDualPass;

    bf1vr::math::TrackingOrigin m_trackingOrigin;
    XrVector3f m_hmdRecenterStagePos{ 0.0f, 0.0f, 0.0f };
    float m_hmdRecenterHeadYaw = 0.0f;
    float m_gameplaySnapTurnYaw = 0.0f;
    uint64_t m_recenterEpoch = 0;
    bool m_hasHmdRecenter = false;
    std::atomic<bool> m_pendingRecenter{ false };
    float m_lastLiveLocalEyeHeight = 1.56f;

    bool m_xrActive = false;
    std::unique_ptr<bf1vr::xr::XrContext> m_xrContext;
    std::unique_ptr<bf1vr::xr::XrActions> m_xrActions;

    mutable std::mutex m_syncMutex;
    std::deque<QueuedEnginePass> m_passQueue;
    bool m_sharedXrRunning = false;
    bool m_sharedPosesValid = false;
    bool m_sharedWasRealtime3DActive = false;
    bool m_pendingEnter3DTransition = false;
    bool m_pendingLeave3DTransition = false;
    bf1::ActiveCameraKind m_sharedActiveCameraKind = bf1::ActiveCameraKind::NoneOrMenu;
    float m_sharedLiveLocalEyeHeight = 1.56f;
    bf1::VRStereoMode m_sharedPreferredStereoMode = bf1::VRStereoMode::StereoDualPass;
    uint64_t m_nextStereoPairId = 0;
    XrView m_sharedViews[2]{ { XR_TYPE_VIEW }, { XR_TYPE_VIEW } };
    XrVector3f m_sharedRecenterStagePos{ 0.0f, 0.0f, 0.0f };
    float m_sharedRecenterHeadYaw = 0.0f;
    float m_sharedSnapTurnYaw = 0.0f;
    uint64_t m_sharedRecenterEpoch = 0;
    float m_sharedXrDisplayPeriodSec = 1.0f / 90.0f;

    // TID_Dx -> TID_Client 武器桥接、物理蹲伏补偿与寒霜原生输入共享快照
    float m_sharedStanceHeightComp = 0.0f;
    float m_sharedDesiredEngineResScale = 0.0f;
    bool m_sharedIsFiring = false;
    bool m_sharedIsTwoHandedGripping = false;
    bool m_sharedIsRightHandTracked = false;
    bool m_sharedIsLeftHandTracked = false;
    bool m_sharedAllowVanillaHudPeek = false;
    bool m_sharedImmersiveMode = false;
    bool m_sharedIsPhysicalCrouching = false;
    bool m_sharedHide1pTorsoMesh = true;
    bool m_sharedEnable1pArmIk = true;
    bf1::NativeActionInput m_sharedNativeInput{};
    uint32_t m_sharedPendingNativeTriggerMask = 0;
    XrPosef m_sharedRightHandStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    XrPosef m_sharedLeftHandStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    bool m_sharedHasTwoHandedPose = false;
    XrPosef m_sharedTwoHandedStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };

    // Wave 4: 固定武器与载具非驾驶炮手位输入透传快照
    XrVector2f m_sharedTurretAimStick{ 0.0f, 0.0f };
    bool m_sharedStabilizeAimHeld = false;
    bool m_sharedOpticalScopeActive = false;

    // Wave 5 / 5.1 / 14: 固定三脚架与开放支架机枪抓握离合、双手平滑频率、统一灵敏度、胸口拉雷视线锁定与地面武器拾取视线同步
    bool m_sharedMountedLeftGripHeld = false;
    bool m_sharedMountedRightGripHeld = false;
    float m_sharedTripodTwoHandSmoothHz = 8.5f;
    float m_sharedTripodAimSensitivity = 1.0f;
    bool m_sharedPendingGrenadeQuickThrow = false;
    bool m_sharedWorldPickupHoldActive = false;
    uint8_t m_sharedWorldPickupPreAlignHand = 0; // 0=None, 1=Right, 2=Left
    bool m_sharedUnlockEngineMultithreading = true;
    bool m_sharedReuseLeftEyeSunShadows = true;
    uint8_t m_sharedOpticalScopeEyeMask = 0;
    bool m_sharedOpticalScopeIsPeriscope = false;
    bool m_sharedOpticalScopeIsElevatedPeriscope = false;
    float m_sharedOpticalMagnification = 1.0f;
    // Wave 12 / 13: Phase 1+2 载具自修、飞艇升降、向下投弹镜、1..4 槽位直选与骑兵冲刺跨线程快照
    bool m_sharedVehicleSelfRepairHeld = false;
    float m_sharedAirshipAltitudeAxis = 0.0f;
    bool m_sharedAirshipDownwardBombSightActive = false;
    bool m_sharedAircraftDownwardBombSightActive = false;
    bool m_sharedCavalrySprintHeld = false;
    bool m_sharedCavalryLanceChargeActive = false;
    int8_t m_sharedPendingRequestedVehicleSlot = -1;
    bool m_hasSmoothedMortarMapFwd = false;
    DirectX::XMFLOAT2 m_smoothedMortarMapFwdXZ{ 0.0f, -1.0f };
    bool m_hasSmoothedScopeCenter[2]{ false, false };
    DirectX::XMFLOAT2 m_smoothedScopeCenterTan[2]{ { 0.0f, 0.0f }, { 0.0f, 0.0f } };

    // Wave 5.1: Borderless Cinema screen smooth lazy-follow state (OpenXR Stage space)
    bool m_cinemaPoseInitialized = false;
    bool m_cinemaFollowLatched = false;
    XrVector3f m_cinemaAnchorEyeStagePos{ 0.0f, 1.5f, 0.0f };
    float m_cinemaYawRad = 0.0f;
    float m_cinemaPitchRad = 0.0f;

    // ---- 手柄与热键边沿状态 ----
    bool m_laserHit = false;
    DirectX::XMFLOAT3 m_laserOrigin{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT3 m_laserDir{ 0.0f, 0.0f, -1.0f };
    DirectX::XMFLOAT3 m_laserHitPoint{ 0.0f, 0.0f, 0.0f };
    DirectX::XMFLOAT2 m_laserUV{ 0.0f, 0.0f };

    // Win32 焦点守卫、光标围栏与 IME 禁用状态
    bool m_cursorClippedByVr = false;
    LARGE_INTEGER m_lastFocusReclaimQpc{};
    HIMC m_savedImmContext = nullptr;
    bool m_immDisabledByVr = false;

    bool m_prevAButton = false;
    bool m_prevBButton = false;
    bool m_prevMenuButton = false;
    bool m_prevTriggerDown = false;
    bool m_prevStickUp = false;
    bool m_prevStickDown = false;
    bool m_prevStickLeft = false;
    bool m_prevStickRight = false;
    bool m_prevL3R3Chord = false;

    // Wave 8 / 10: CinemaFlat laser click/scroll, anti-jitter focus guard & zero-misfire gamepad UI navigation states
    bool m_wasInCinemaMode = false;
    bool m_cinemaTriggerWaitRelease = false;
    bool m_hasCinemaAnchoredLaserUv = false;
    DirectX::XMFLOAT2 m_cinemaAnchoredLaserUv{ 0.5f, 0.5f };
    uint32_t m_cinemaMinClickHoldFrames = 0;
    int m_cinemaStickDir = 0;
    float m_cinemaStickRepeatTimerSec = 0.0f;
    int m_cinemaTabStickDir = 0;
    float m_cinemaWheelAccum = 0.0f;
    bool m_prevCinemaWheelActive = false;
    bool m_prevCinemaLeftGrip = false;
    bool m_prevCinemaRightGrip = false;
    bool m_prevCinemaLeftX = false;
    float m_cinemaLeftXHoldSec = 0.0f;
    bool m_cinemaLeftXSuppressed = false;

    // DirectHMD 实机手柄虚拟键按下保持态（仅边沿触发，不干扰物理键鼠）
    bool m_gpMoveW = false;
    bool m_gpMoveS = false;
    bool m_gpMoveA = false;
    bool m_gpMoveD = false;
    bool m_gpSprintDown = false;
    bool m_gpFireDown = false;
    bool m_gpAdsDown = false;
    bool m_gpJumpDown = false;
    bool m_gpCrouchDown = false;

    // 远程动作火控脉冲与最近动作名
    uint32_t m_remoteFirePulseFrames = 0;
    std::string m_lastTriggeredActionName;
    uint32_t m_lastLiveButtonBits = 0;

    // 武器/碰墙/固定武器过热震动去重与 Wave 4 炮手位后备状态
    int32_t m_lastHapticAmmoInMag = -1;
    uintptr_t m_lastHapticWeaponPtr = 0;
    bool m_prevWallBumpHaptic = false;
    LARGE_INTEGER m_lastOverheatHapticQpc{};
    uint32_t m_nextFallbackSeatIndex = 0;
    float m_dampedMouseAccumX = 0.0f;
    float m_dampedMouseAccumY = 0.0f;
    bool m_prevInAnyVehicleSeat = false;
    bf1::ActiveCameraKind m_prevDirectHmdCameraKind = bf1::ActiveCameraKind::NoneOrMenu;
    uintptr_t m_lastLeashedEntryPtr = 0;
    uintptr_t m_lastSnapTurnMountedEntryPtr = 0;
    bool m_pendingSeatSwitchSnapPos = false;
    int32_t m_lastMountedSeatToggleSlot = 0;
    uintptr_t m_lastSwitchVehicleEntryPtr = 0;
    int32_t m_lastSwitchObservedSlot = -1;
    XrVector2f m_lastShapedTurretStick{ 0.0f, 0.0f };

    bool m_prevF6Key = false;
    bool m_prevF7Key = false;
    bool m_prevF8Key = false;
    bool m_prevF9Key = false;

    // ---- 帧计时与只读诊断 ----
    LARGE_INTEGER m_qpcFreq{};
    LARGE_INTEGER m_lastInteractionQpc{};
    uint64_t m_presentCount = 0;
    uint32_t m_vrFrameCount = 0;
    D3D11PipelineProbe m_pipelineProbe;

    // Wave 8.1 / 9: Lightweight QPC CPU sub-stage profiling accumulators (m_perfMutex guards cross-thread TID_Dx <-> TID_XrSubmit)
    std::mutex m_perfMutex;
    double m_perfEye0CapSumMs = 0.0;
    uint32_t m_perfEye0CapTicks = 0;
    double m_perfDxDispatchWaitSumMs = 0.0;
    uint32_t m_perfDxDispatchWaitTicks = 0;
    double m_perfGpuPaceWaitSumMs = 0.0;
    uint32_t m_perfGpuPaceWaitTicks = 0;
    double m_perfXrWaitFrameSumMs = 0.0;
    uint32_t m_perfXrWaitFrameTicks = 0;
    double m_perfXrSubmitEndSumMs = 0.0;
    uint32_t m_perfXrSubmitEndTicks = 0;
};

} // namespace bf1vr::render
