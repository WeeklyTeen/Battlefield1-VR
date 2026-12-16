#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <openxr/openxr.h>
#include <DirectXMath.h>
#include <cstdint>

#include "FrostbiteWeaponBridge.hpp"

namespace bf1vr::bf1 {

enum class VRStereoMode : int {
    StereoDualPass = 0, // 同仿真 Tick 双遍真双目立体渲染 + 6DoF (Phase 1 默认模式)
    Mono6DoF       = 1, // 单遍 6DoF 头部追踪 (性能与特效排障对比档)
    CinemaFlat     = 2, // 悬浮 16:9 影院巨幕模式 (菜单/Bink视频自动启用，零相机覆写)
};

enum class EnginePassKind : uint8_t {
    CinemaFlat     = 0, // 常规平面 / 菜单 / Bink 预渲染视频悬浮巨幕帧
    Mono6DoF       = 1, // 单遍 6DoF 视野直投帧
    StereoLeft     = 2, // 双遍左眼
    StereoRight    = 3, // 双遍右眼
    StereoSplitSBS = 4, // 同仿真 Tick 引擎原生单遍双视图真立体 (左右分屏)
    StereoSplitTB  = 5, // 同仿真 Tick 引擎原生单遍双视图真立体 (上下分屏)
};

inline constexpr float kRifleScopeEyepieceHalfAngleRad = 0.39f; // 步枪/机枪单眼管状倍镜目镜表观半角 (~22.3° 半角 = 44.7° 视场直径)
inline constexpr float kPeriscopeEyepieceHalfAngleRad  = 0.72f; // 战壕潜望镜/望远镜双筒大视场表观半角 (~41.3° 半角 = 82.5° 视场宽度，仅画面外缘保留黑边)

struct StereoTickSnapshot {
    VRStereoMode activeMode = VRStereoMode::CinemaFlat;
    ActiveCameraKind cameraKind = ActiveCameraKind::NoneOrMenu;
    bool hasValidPoses = false;
    bool requiresComfortVignette = false;
    uint64_t pairId = 0;
    XrView views[2]{ { XR_TYPE_VIEW }, { XR_TYPE_VIEW } }; // [0] = Left Eye, [1] = Right Eye
    XrView monoCenterView{ XR_TYPE_VIEW };
    XrVector3f recenterStagePos{ 0.0f, 0.0f, 0.0f };
    float recenterHeadYaw = 0.0f;
    float snapTurnYaw = 0.0f;

    // 物理屈膝下蹲垂直高度补偿（米，正值向上补偿，消除寒霜蹲伏眼高降幅与物理下蹲的二次下沉）
    float stanceHeightCompensationMeters = 0.0f;
    float liveLocalEyeHeightMeters = 1.56f;

    // 寒霜内部 3D WorldRenderer 分辨率缩放（GameRenderSettings::ResolutionScale +0x0014，[0.5..2.0]，0 = 不覆写）
    float desiredEngineResolutionScale = 0.0f;

    // HMD 重定位纪元计数（每次 PerformHmdRecenter 自增，用于刷新权威解耦偏航锁存）
    uint64_t recenterEpoch = 0;

    // TID_Dx -> TID_Client 武器与手部 6DoF 桥接快照（供 FrostbiteWeaponBridge::OnSimulationOrRenderTick 在主线程消费）
    bool isFiring = false;
    bool isTwoHandedGripping = false;
    bool isRightHandTracked = false;
    bool isLeftHandTracked = false;
    bool allowVanillaHudPeek = false;
    bool isPhysicalCrouching = false;
    bool hide1pTorsoMesh = true;
    bool enable1pArmIk = true;
    NativeActionInput nativeInput{};
    XrPosef rightHandStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    XrPosef leftHandStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    bool hasPrecomputedTwoHandedPose = false;
    XrPosef twoHandedWeaponStagePose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };

    // Wave 4: 固定武器与载具非驾驶炮手位输入（由 VRGamePresenter 透传至 FrostbiteWeaponBridge）
    XrVector2f turretAimStick{ 0.0f, 0.0f };
    bool stabilizeAimHeld = false;
    bool opticalScopeActive = false;

    // Wave 4: 本帧精确 Stage -> World 刚体矩阵（供 VRGamePresenter 逆变换世界空间准星与挂枪 HUD 锚点回 Stage 立体空间）
    DirectX::XMFLOAT4X4 stageToWorldMatrix = MakeIdentityFloat4x4();
    bool hasStageToWorldMatrix = false;

    // Wave 5 / 5.1 / 5.2: 固定三脚架机枪抓握离合、双手平滑频率、胸口拉雷视线锁定与地面武器拾取预对准
    bool mountedLeftGripHeld = false;
    bool mountedRightGripHeld = false;
    float tripodTwoHandSmoothHz = 8.5f;
    bool grenadeQuickThrowTriggered = false;
    bool worldPickupHoldActive = false;
    uint8_t worldPickupPreAlignHand = 0; // 0=None, 1=Right, 2=Left

    // Wave 9: 100% 视觉无损多线程与同帧阴影复用开关（由 bf1vr.ini 热重载透传）
    bool unlockEngineMultithreading = true;
    bool reuseLeftEyeSunShadows = true;

    // Wave 11 / 11.2: 单眼高倍光学狙击镜 (bit0=左眼, bit1=右眼) 与双眼战壕潜望镜/望远镜 (3=双眼) 窄视锥渲染与地平线锁定浮动目镜参数
    uint8_t opticalScopeEyeMask = 0;            // 0=None, 1=Left Eye, 2=Right Eye, 3=Both Eyes (Periscope/Binoculars)
    float opticalScopeRenderHalfFovRad = 0.08f; // Frostbite 对称渲染半角: atan(tan(eyepieceHalf) / magnification)
    float opticalEyepieceHalfAngleRad = kRifleScopeEyepieceHalfAngleRad; // HMD 目镜表观半视场角（步枪 0.39 rad，潜望镜 0.72 rad）
    float opticalMagnification = 1.0f;
    bool opticalScopeIsPeriscope = false;
    bool opticalScopeIsElevatedPeriscope = false;
    float elevatedPeriscopeLiftMeters = 0.38f;
    bool hasOpticalCameraMatrices = false;
    DirectX::XMFLOAT4X4 opticalCameraWorldMat[2]{ MakeIdentityFloat4x4(), MakeIdentityFloat4x4() };
};

/**
 * 权威解耦 VR 水平基准偏航锁存器（Wave 2）：
 *   仅在进入 InfantryFirstPerson、切换/重生本地士兵指针、或触发 HMD 重定位时锁存引擎来流偏航角；
 *   其余步兵帧保持锁存偏航绝对不变，彻底隔离 FrostbiteWeaponBridge 同步 aimSim.m_yaw 导致的 HMD 自旋反馈环！
 */
struct DecoupledRigYawState {
    bool latched = false;
    float authoritativeYaw = 0.0f;
    uintptr_t lastSoldierPtr = 0;
    uint64_t lastRecenterEpoch = 0;

    void Reset() noexcept {
        latched = false;
        authoritativeYaw = 0.0f;
        lastSoldierPtr = 0;
        lastRecenterEpoch = 0;
    }

    float Update(
        bool isInfantryFirstPerson,
        uintptr_t localSoldierPtr,
        uint64_t recenterEpoch,
        float incomingViewYaw) noexcept
    {
        if (!isInfantryFirstPerson) {
            latched = false;
            lastSoldierPtr = localSoldierPtr;
            lastRecenterEpoch = recenterEpoch;
            authoritativeYaw = incomingViewYaw;
            return incomingViewYaw;
        }

        const bool soldierChanged = (localSoldierPtr != 0 && lastSoldierPtr != 0 && localSoldierPtr != lastSoldierPtr);
        const bool recentered = (recenterEpoch != lastRecenterEpoch);

        if (!latched || soldierChanged || recentered) {
            authoritativeYaw = incomingViewYaw;
            latched = true;
            lastRecenterEpoch = recenterEpoch;
        }
        if (localSoldierPtr != 0) {
            lastSoldierPtr = localSoldierPtr;
        }
        return authoritativeYaw;
    }

    // Wave 4: 固定武器与载具炮手位地平线锁定偏航更新：
    //   - InfantryFirstPerson：保持原有步兵偏航锁存语义；
    //   - VehicleOrTurret3D + 固定武器/炮手位 (hasMountHullTransform)：锁定炮座/载具车体水平偏航 mountHullYawRad，
    //     彻底隔离手柄摆动无阻尼机枪炮管带来的 incomingViewYaw 偏转，并剥离一切坡度俯仰/横滚！
    float UpdateForCamera(
        ActiveCameraKind camKind,
        uintptr_t localSoldierPtr,
        uint64_t recenterEpoch,
        float incomingViewYaw,
        bool inMountedWeapon,
        bool hasMountHullTransform,
        float mountHullYawRad) noexcept
    {
        if (camKind == ActiveCameraKind::InfantryFirstPerson) {
            return Update(true, localSoldierPtr, recenterEpoch, incomingViewYaw);
        }
        if (camKind == ActiveCameraKind::VehicleOrTurret3D && inMountedWeapon && hasMountHullTransform) {
            latched = true;
            authoritativeYaw = mountHullYawRad;
            lastRecenterEpoch = recenterEpoch;
            return authoritativeYaw;
        }
        return Update(false, localSoldierPtr, recenterEpoch, incomingViewYaw);
    }
};

/**
 * 跨线程双阶段立体帧调度接口：
 *   寒霜 3 采用“主线程构建渲染命令 (GameRenderer::render, TID_Main) -> 独立渲染线程提交 D3D11 与 Present (DxRenderer, TID_Dx)”双线程流水线。
 *   - TID_Main 绝不直接调用任何 OpenXR 会话函数或 D3D11DeviceContext，仅锁存最新预测姿态快照并按严格 FIFO 入队已派发的引擎渲染遍标签；
 *   - TID_Dx 独占所有 OpenXR (xrWaitFrame / xrBeginFrame / xrEndFrame) 与 D3D11 合成操作，消除跨线程竞态与空帧导致的 SteamVR“等待中...”。
 */
struct IStereoFrameController {
    virtual ~IStereoFrameController() = default;

    // 在 TID_Client (GameRenderer::prepareViews/render 入口) 原子锁存本 Tick 的目标 VR 模式与最新预测双眼位姿快照
    virtual bool LatchStereoTickOnMainThread(
        ActiveCameraKind activeCameraKind,
        bool allowRealtime3DStereo,
        float liveLocalEyeHeightMeters,
        StereoTickSnapshot& outSnapshot) = 0;

    // 在调用 g_origRender 前将本遍标签与位姿压入跨线程 FIFO 队列 (供 TID_Dx Present 消费)
    virtual void EnqueueSubmittedEnginePass(EnginePassKind kind, const StereoTickSnapshot& snapshot) = 0;

    // 在 g_origRender 内部 (+03A3 vtable[12]，早于 renderDispatch 创建) 根据实际生成的活动视图数更新本帧提交类型
    virtual void UpdateEnqueuedEnginePassKind(uint64_t pairId, EnginePassKind newKind) = 0;

    // 若 g_origRender 走了最小化/跳帧快速退出分支 (+0B0A，未向 DxRenderer 派发 Present)，撤销刚入队的遍标签
    virtual void CancelEnqueuedEnginePassIfUntouched(EnginePassKind kind, uint64_t pairId) = 0;
};

struct StereoPerfSubStageStats {
    uint32_t stereoTicks = 0;
    uint32_t simGapTicks = 0;
    double simGapSumMs = 0.0;
    double eye0PrepSumMs = 0.0;
    double eye0RenderSumMs = 0.0;
    double eye0SyncWaitSumMs = 0.0;
    double eye1PrepSumMs = 0.0;
    double eye1RenderSumMs = 0.0;
    uint32_t renderTid = 0;
};

/**
 * 零代码段补丁 (Zero-Code-Patch) 寒霜 3 GameRenderer 堆实例 Shadow VTable 引擎钩子。
 */
class FrostbiteGameRendererHook {
public:
    static bool EnsureInstalled(IStereoFrameController* controller);
    static void Uninstall();
    static bool IsFirstPersonCameraActive();
    static ActiveCameraKind GetActiveCameraKind();
    static bool IsInstalled();
    static bool ConsumePerfSubStageStats(StereoPerfSubStageStats& out);

    // Wave 5.2 纯函数：判定活跃 3D 战斗期间是否应抑制 HUD 嵌入式小视频（如拾取新武器弹窗 Bink）导致的 CinemaFlat 误切
    static constexpr bool ShouldSuppressEmbeddedHudBink(
        uint32_t stable3DFrames,
        uint32_t engageDebounceFrames,
        bool worldRenderEnabled,
        size_t dispatchedViewCount,
        ActiveCameraKind camKind,
        bool isAlive,
        bool validSoldier,
        bool inMountedWeapon) noexcept
    {
        return (stable3DFrames >= engageDebounceFrames) &&
               worldRenderEnabled &&
               (dispatchedViewCount >= 1) &&
               (camKind == ActiveCameraKind::InfantryFirstPerson ||
                camKind == ActiveCameraKind::VehicleOrTurret3D) &&
               isAlive &&
               (validSoldier || inMountedWeapon);
    }
};

} // namespace bf1vr::bf1
