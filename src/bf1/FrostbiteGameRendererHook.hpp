#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <openxr/openxr.h>
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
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
    UntaggedSkip   = 6, // Branch 1: 驱动层插帧 (Smooth Motion / AFMF) 等未带引擎令牌的合成 Present，零状态污染跳过
};

inline constexpr float kRifleScopeEyepieceHalfAngleRad   = 0.39f; // 步枪/机枪单眼管状倍镜目镜表观半角 (~22.3° 半角 = 44.7° 视场直径)
inline constexpr float kPeriscopeEyepieceHalfAngleRad    = 0.72f; // 战壕潜望镜/望远镜双筒大视场表观半角 (~41.3° 半角 = 82.5° 视场宽度，仅画面外缘保留黑边)
inline constexpr float kVehicleCircularScopeHalfAngleRad = 0.46f; // 载具/火炮圆形光学炮镜表观半角 (~26.4° 半角)
inline constexpr float kVehicleVisorSlitHalfAngleRad     = 0.68f; // 坦克装甲观察缝宽水平视窗表观半角 (~39.0° 半角)
inline constexpr float kVehicleBombSightHalfAngleRad     = 0.54f; // 齐柏林/飞艇向下投弹镜圆形视窗表观半角 (~30.9° 半角)

struct StereoTickSnapshot {
    VRStereoMode activeMode = VRStereoMode::CinemaFlat;
    ActiveCameraKind cameraKind = ActiveCameraKind::NoneOrMenu;
    bool hasValidPoses = false;
    bool requiresComfortVignette = false;
    uint64_t pairId = 0;
    uint64_t enginePassToken = 0; // Branch 1: 单调递增寒霜真实渲染批次硬签名令牌（0 = 未签名）
    float xrDisplayPeriodSeconds = 1.0f / 90.0f; // Branch 5: OpenXR 预测显示周期（秒），供首帧/跳变帧 dt 回退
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

    // Wave 12: Phase 1 载具自修、飞艇升降与向下投弹镜、1..4 直接切槽、原版匹配光学瞄具形态与侧倾防晕暗角强度
    bool vehicleSelfRepairHeld = false;
    float airshipAltitudeAxis = 0.0f;
    bool airshipDownwardBombSightActive = false;
    int8_t requestedVehicleSlot = -1;
    VehicleOpticalSightShape opticalSightShape = VehicleOpticalSightShape::None;
    float vehicleDynamicRollVignetteStrength = 0.0f;
};

/**
 * Wave 12 纯数学函数：载具大幅侧倾 / 侧倾冲击动态防晕暗角强度计算 [0.0f .. 1.0f]
 *   - 侧倾角 <= 9° 且侧倾角速度较低 (<= 0.28 rad/s) 时返回 0.0f（平坦道路/轻微颠簸零干扰）；
 *   - 侧倾角平滑增至 23° (22°–25° 区间) 或遭遇 > 0.75 rad/s 剧烈侧倾冲击时平滑拉满至 1.0f 大范围防晕黑边。
 */
inline float ComputeVehicleRollComfortVignette(
    float absRollRad,
    float absRollRateRadPerSec) noexcept
{
    const float roll = (std::isfinite(absRollRad)) ? std::fabs(absRollRad) : 0.0f;
    const float rate = (std::isfinite(absRollRateRadPerSec)) ? std::fabs(absRollRateRadPerSec) : 0.0f;

    constexpr float kDegToRad       = DirectX::XM_PI / 180.0f;
    constexpr float kRollStartRad   = 9.0f  * kDegToRad;
    constexpr float kRollFullRad    = 23.0f * kDegToRad;
    constexpr float kRateStartRadPs = 0.28f;
    constexpr float kRateFullRadPs  = 0.75f;

    auto smoothStep01 = [](float edge0, float edge1, float x) noexcept -> float {
        if (x <= edge0) return 0.0f;
        if (x >= edge1) return 1.0f;
        const float t = (x - edge0) / (edge1 - edge0);
        return t * t * (3.0f - 2.0f * t);
    };

    const float angleStrength = smoothStep01(kRollStartRad, kRollFullRad, roll);
    const float rateStrength  = smoothStep01(kRateStartRadPs, kRateFullRadPs, rate);
    return std::clamp((std::max)(angleStrength, rateStrength), 0.0f, 1.0f);
}

/**
 * Wave 12 纯数学辅助：构造飞艇向下投弹镜世界空间相机矩阵（右手系 row0=Right, row1=Up=飞艇水平前向, row2=Back=(0,+1,0)=-Forward）
 */
inline DirectX::XMFLOAT4X4 BuildDownwardBombSightCameraMatrix(
    const DirectX::XMFLOAT3& eyeWorldPos,
    const DirectX::XMFLOAT3& airshipForwardWorld,
    float stereoIpdOffsetMeters = 0.0f) noexcept
{
    using namespace DirectX;
    float fx = std::isfinite(airshipForwardWorld.x) ? airshipForwardWorld.x : 0.0f;
    float fz = std::isfinite(airshipForwardWorld.z) ? airshipForwardWorld.z : -1.0f;
    const float horizLen = std::sqrt(fx * fx + fz * fz);
    if (horizLen > 1e-4f) {
        fx /= horizLen;
        fz /= horizLen;
    } else {
        fx = 0.0f;
        fz = -1.0f;
    }

    // Forward = (0, -1, 0) -> Back = (0, +1, 0); Up = horizontal nose direction of the airship
    // Right-handed basis: Right = cross(Up, Back) = (-fz, 0, fx), det([Right; Up; Back]) = +1
    const XMVECTOR up    = XMVectorSet(fx, 0.0f, fz, 0.0f);
    const XMVECTOR back  = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
    const XMVECTOR right = XMVector3Normalize(XMVector3Cross(up, back));
    const XMVECTOR pos   = XMVectorAdd(
        XMVectorSet(eyeWorldPos.x, eyeWorldPos.y, eyeWorldPos.z, 1.0f),
        XMVectorScale(right, stereoIpdOffsetMeters));

    XMFLOAT4X4 out{};
    XMStoreFloat4x4(&out, XMMATRIX(
        XMVectorSetW(right, 0.0f),
        XMVectorSetW(up,    0.0f),
        XMVectorSetW(back,  0.0f),
        XMVectorSetW(pos,   1.0f)));
    return out;
}

/**
 * Wave 12 纯数学状态机：载具全三维姿态四元数球面平滑器（SmoothedVehicleAttitudeState）
 *   - 针对移动载具（坦克/汽车/舰船/列车/飞艇等 `isStationaryMount == false`）的 `mountBaseWorldMatrix` 3x3 旋转基底，
 *     以 ~11.0 Hz 指数系数执行最短弧四元数 SLERP，彻底避免 ±90° 俯仰万向节死锁并滤除履带/悬架微抖；
 *   - 切换席位/载具（entryPtr 变化）或 HMD 重定位（recenterEpoch 变化）时零延迟瞬时对齐；
 *   - 固定阵地武器（`isStationaryMount == true`）强制保持严格水平地平线（零俯仰、零横滚）。
 */
struct SmoothedVehicleAttitudeState {
    static constexpr float kDefaultSmoothHz = 11.0f;

    bool initialized = false;
    DirectX::XMFLOAT4 smoothedQuat{ 0.0f, 0.0f, 0.0f, 1.0f };
    uintptr_t lastEntryPtr = 0;
    uint64_t lastRecenterEpoch = 0;
    bool lastWasStationary = false;
    float lastRawRollRad = 0.0f;
    float lastRollRateRadPerSec = 0.0f;

    void Reset() noexcept {
        initialized = false;
        smoothedQuat = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f);
        lastEntryPtr = 0;
        lastRecenterEpoch = 0;
        lastWasStationary = false;
        lastRawRollRad = 0.0f;
        lastRollRateRadPerSec = 0.0f;
    }

    static inline DirectX::XMMATRIX OrthonormalizeRotation3x3(const DirectX::XMFLOAT4X4& mat) noexcept {
        using namespace DirectX;
        XMVECTOR right = XMVectorSet(mat._11, mat._12, mat._13, 0.0f);
        XMVECTOR up    = XMVectorSet(mat._21, mat._22, mat._23, 0.0f);
        if (!std::isfinite(mat._11) || !std::isfinite(mat._12) || !std::isfinite(mat._13) ||
            XMVectorGetX(XMVector3LengthSq(right)) < 1e-6f)
        {
            right = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
        } else {
            right = XMVector3Normalize(right);
        }

        if (!std::isfinite(mat._21) || !std::isfinite(mat._22) || !std::isfinite(mat._23) ||
            XMVectorGetX(XMVector3LengthSq(up)) < 1e-6f)
        {
            up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
        } else {
            up = XMVector3Normalize(up);
        }

        XMVECTOR back = XMVector3Cross(right, up);
        if (XMVectorGetX(XMVector3LengthSq(back)) < 1e-5f) {
            XMVECTOR fallbackUp = (std::fabs(XMVectorGetY(right)) < 0.9f)
                ? XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f)
                : XMVectorSet(0.0f, 0.0f, 1.0f, 0.0f);
            back = XMVector3Normalize(XMVector3Cross(right, fallbackUp));
        } else {
            back = XMVector3Normalize(back);
        }
        up = XMVector3Normalize(XMVector3Cross(back, right));

        return XMMATRIX(
            XMVectorSetW(right, 0.0f),
            XMVectorSetW(up,    0.0f),
            XMVectorSetW(back,  0.0f),
            XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f));
    }

    static inline float ExtractHorizontalYawFromRotation(const DirectX::XMMATRIX& rotMat) noexcept {
        DirectX::XMFLOAT4X4 f{};
        DirectX::XMStoreFloat4x4(&f, rotMat);
        const float horizLenSq = f._31 * f._31 + f._33 * f._33;
        if (horizLenSq > 1e-4f) {
            return std::atan2(f._31, f._33);
        }
        return std::atan2(-f._13, f._11);
    }

    // 独立于车体纵坡俯仰角，精确提取车体绕纵轴的侧倾角（弧度）
    static inline float ExtractRollRadians(const DirectX::XMFLOAT4X4& mat) noexcept {
        const DirectX::XMMATRIX ortho = OrthonormalizeRotation3x3(mat);
        DirectX::XMFLOAT4X4 f{};
        DirectX::XMStoreFloat4x4(&f, ortho);
        // row0 = Right, row1 = Up: for R = Rz(roll) * Rx(pitch) * Ry(yaw),
        // right.y = sin(roll)*cos(pitch), up.y = cos(roll)*cos(pitch) => atan2(right.y, up.y) == roll
        if (std::fabs(f._12) < 1e-5f && std::fabs(f._22) < 1e-5f) {
            return 0.0f;
        }
        return std::atan2(f._12, f._22);
    }

    DirectX::XMFLOAT4X4 Update(
        const DirectX::XMFLOAT4X4& mountBaseWorldMatrix,
        bool isStationaryMount,
        uintptr_t entryPtr,
        uint64_t recenterEpoch,
        float dtSeconds,
        float smoothHz = kDefaultSmoothHz) noexcept
    {
        using namespace DirectX;
        const XMMATRIX orthoRot = OrthonormalizeRotation3x3(mountBaseWorldMatrix);
        XMMATRIX targetRot = orthoRot;
        float rawRollRad = 0.0f;
        if (isStationaryMount) {
            const float flatYaw = ExtractHorizontalYawFromRotation(orthoRot);
            targetRot = XMMatrixRotationY(flatYaw);
            rawRollRad = 0.0f;
        } else {
            XMFLOAT4X4 orthoF{};
            XMStoreFloat4x4(&orthoF, orthoRot);
            rawRollRad = (std::fabs(orthoF._12) < 1e-5f && std::fabs(orthoF._22) < 1e-5f)
                ? 0.0f
                : std::atan2(orthoF._12, orthoF._22);
        }

        XMVECTOR targetQ = XMQuaternionNormalize(XMQuaternionRotationMatrix(targetRot));
        const bool entryChanged = (entryPtr != 0 && lastEntryPtr != 0 && entryPtr != lastEntryPtr);
        const bool recentered = (recenterEpoch != lastRecenterEpoch);
        const bool stationaryChanged = (initialized && (isStationaryMount != lastWasStationary));
        const float safeDt = (std::isfinite(dtSeconds)) ? std::clamp(dtSeconds, 0.0005f, 0.10f) : (1.0f / 90.0f);

        XMVECTOR outQ = targetQ;
        if (!initialized || entryChanged || recentered || stationaryChanged || isStationaryMount) {
            outQ = targetQ;
            lastRawRollRad = rawRollRad;
            lastRollRateRadPerSec = 0.0f;
        } else {
            XMVECTOR curQ = XMQuaternionNormalize(XMLoadFloat4(&smoothedQuat));
            if (XMVectorGetX(XMVector4Dot(curQ, targetQ)) < 0.0f) {
                targetQ = XMVectorNegate(targetQ);
            }
            const float clampedHz = std::isfinite(smoothHz) ? std::clamp(smoothHz, 0.5f, 120.0f) : kDefaultSmoothHz;
            const float alpha = 1.0f - std::exp(-clampedHz * safeDt);
            outQ = XMQuaternionNormalize(XMQuaternionSlerp(curQ, targetQ, alpha));

            float deltaRoll = rawRollRad - lastRawRollRad;
            while (deltaRoll > XM_PI)  deltaRoll -= XM_2PI;
            while (deltaRoll < -XM_PI) deltaRoll += XM_2PI;
            lastRollRateRadPerSec = std::clamp(std::fabs(deltaRoll) / safeDt, 0.0f, 20.0f);
            lastRawRollRad = rawRollRad;
        }

        XMStoreFloat4(&smoothedQuat, outQ);
        if (entryPtr != 0) {
            lastEntryPtr = entryPtr;
        }
        lastRecenterEpoch = recenterEpoch;
        lastWasStationary = isStationaryMount;
        initialized = true;

        XMFLOAT4X4 outMat{};
        XMStoreFloat4x4(&outMat, XMMatrixRotationQuaternion(outQ));
        return outMat;
    }

    DirectX::XMFLOAT4X4 CurrentRotationMatrix() const noexcept {
        DirectX::XMFLOAT4X4 outMat{};
        if (!initialized) {
            return MakeIdentityFloat4x4();
        }
        const DirectX::XMVECTOR q = DirectX::XMQuaternionNormalize(DirectX::XMLoadFloat4(&smoothedQuat));
        DirectX::XMStoreFloat4x4(&outMat, DirectX::XMMatrixRotationQuaternion(q));
        return outMat;
    }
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

    // Branch 5 纯函数：72/80/90/120/144Hz 动态帧间隔 dt 钳制 [1/240s .. 1/20s]，首帧或长卡顿跳变回退 OpenXR 显示周期或 1/90s
    static constexpr float kMinFrameDtSeconds     = 1.0f / 240.0f;
    static constexpr float kMaxFrameDtSeconds     = 1.0f / 20.0f;
    static constexpr float kDefaultFrameDtSeconds = 1.0f / 90.0f;

    static inline float ComputeClampedFrameDtSeconds(
        double measuredSeconds,
        bool hasPreviousTick,
        float xrDisplayPeriodSeconds = kDefaultFrameDtSeconds) noexcept
    {
        const float fallbackDt =
            (std::isfinite(xrDisplayPeriodSeconds) &&
             xrDisplayPeriodSeconds >= kMinFrameDtSeconds &&
             xrDisplayPeriodSeconds <= kMaxFrameDtSeconds)
                ? xrDisplayPeriodSeconds
                : kDefaultFrameDtSeconds;
        if (!hasPreviousTick || !std::isfinite(measuredSeconds) || measuredSeconds <= 0.0 || measuredSeconds > 0.25) {
            return fallbackDt;
        }
        return std::clamp(static_cast<float>(measuredSeconds), kMinFrameDtSeconds, kMaxFrameDtSeconds);
    }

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
