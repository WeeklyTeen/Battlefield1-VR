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
inline constexpr float kVehicleCircularScopeHalfAngleRad   = 0.46f; // 载具/火炮圆形光学炮镜表观半角 (~26.4° 半角)
inline constexpr float kVehicleVisorSlitHalfAngleRad       = 0.68f; // 坦克装甲观察缝宽水平视窗表观半角 (~39.0° 半角)
inline constexpr float kVehicleBombSightHalfAngleRad       = 0.54f; // 齐柏林/飞艇向下投弹镜圆形视窗表观半角 (~30.9° 半角)
inline constexpr float kVehicleCabinHeadClampRadiusMeters  = 0.22f; // Wave 12.1: 载具/炮座舱内硬球形头部中心限位半径（保真 IPD，绝不穿出装甲板）

/**
 * Wave 12.1 纯数学函数：将相对座椅重定位原点的头部中心 Stage 位移 (relX, relY, relZ) 硬钳制至球形半径 maxRadiusMeters (0.22m) 内。
 * 仅作用于头部中心偏移，绝不缩放双眼基线向量 (eyePos - centerHeadPos)，100% 保留物理双目 IPD 视差！
 */
inline void ClampStageHeadOffsetSphere(
    float& ioRelX,
    float& ioRelY,
    float& ioRelZ,
    float maxRadiusMeters = kVehicleCabinHeadClampRadiusMeters) noexcept
{
    if (!std::isfinite(ioRelX)) ioRelX = 0.0f;
    if (!std::isfinite(ioRelY)) ioRelY = 0.0f;
    if (!std::isfinite(ioRelZ)) ioRelZ = 0.0f;
    if (!std::isfinite(maxRadiusMeters) || maxRadiusMeters <= 0.0f) {
        return;
    }
    const float distSq = ioRelX * ioRelX + ioRelY * ioRelY + ioRelZ * ioRelZ;
    const float maxSq  = maxRadiusMeters * maxRadiusMeters;
    if (distSq > maxSq && distSq > 1e-12f) {
        const float scale = maxRadiusMeters / std::sqrt(distSq);
        ioRelX *= scale;
        ioRelY *= scale;
        ioRelZ *= scale;
    }
}

/**
 * Wave 12.1 纯数学函数：计算等效 Stage 重定位原点 effectiveOrigin，使任意 Stage 坐标 P（左眼/右眼/双手/HUD 逆变换）
 * 在扣除 effectiveOrigin 后满足：
 *   P - effectiveOrigin == ClampSphere(centerHeadPos - recenterStagePos, maxRadiusMeters) + (P - centerHeadPos)
 * 由此保证：
 *   1. 头部中心被硬钳制在座椅中心 0.22m 球壳内，绝不穿出坦克装甲板；
 *   2. 左右眼 IPD 差向量 (rightEye - leftEye) 100% 比特精确保持不变；
 *   3. 360° 物理头部转动完全自由，W4/W1 双手及 3D HUD 锚点与钳制后的相机 100% 同源对齐！
 */
inline XrVector3f ComputeClampedStageRecenterOrigin(
    const XrVector3f& centerHeadPos,
    const XrVector3f& recenterStagePos,
    float maxRadiusMeters = kVehicleCabinHeadClampRadiusMeters) noexcept
{
    float relX = centerHeadPos.x - recenterStagePos.x;
    float relY = centerHeadPos.y - recenterStagePos.y;
    float relZ = centerHeadPos.z - recenterStagePos.z;
    ClampStageHeadOffsetSphere(relX, relY, relZ, maxRadiusMeters);
    return XrVector3f{
        centerHeadPos.x - relX,
        centerHeadPos.y - relY,
        centerHeadPos.z - relZ
    };
}

/**
 * Wave 12.1 纯数学函数：对单眼 Stage 位姿应用 0.22m 头部中心硬球形钳制，严格保留双眼 IPD 偏移与旋转四元数。
 */
inline XrPosef ClampEyeStagePoseToHeadSphere(
    const XrPosef& eyePose,
    const XrVector3f& centerHeadPos,
    const XrVector3f& recenterStagePos,
    float maxRadiusMeters = kVehicleCabinHeadClampRadiusMeters) noexcept
{
    XrPosef out = eyePose;
    float relX = centerHeadPos.x - recenterStagePos.x;
    float relY = centerHeadPos.y - recenterStagePos.y;
    float relZ = centerHeadPos.z - recenterStagePos.z;
    ClampStageHeadOffsetSphere(relX, relY, relZ, maxRadiusMeters);

    out.position.x = recenterStagePos.x + relX + (eyePose.position.x - centerHeadPos.x);
    out.position.y = recenterStagePos.y + relY + (eyePose.position.y - centerHeadPos.y);
    out.position.z = recenterStagePos.z + relZ + (eyePose.position.z - centerHeadPos.z);
    return out;
}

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
    bool immersiveMode = false;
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

    // Wave 5 / 5.1 / 5.2 / 14: 固定三脚架与开放支架机枪抓握离合、双手平滑频率、统一灵敏度、胸口拉雷视线锁定与地面武器拾取预对准
    bool mountedLeftGripHeld = false;
    bool mountedRightGripHeld = false;
    float tripodTwoHandSmoothHz = 8.5f;
    float tripodAimSensitivity = 1.0f;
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

    // Wave 13 / 16: 固定翼飞机向下投弹镜（低头 + LT）与骑兵疾驰/端枪冲刺跨线程快照
    bool aircraftDownwardBombSightActive = false;
    bool cavalrySprintHeld = false;
    bool cavalryLanceChargeActive = false;
};

/**
 * Wave 12 / 12.2 纯数学函数：载具大幅侧倾 / 侧倾冲击 / 快速转向自动收窄视野黑边强度计算 [0.0f .. 1.0f]
 *   - 侧倾角 <= 9°、侧倾角速度 <= 0.28 rad/s 且水平转向角速度 <= 0.35 rad/s (~20°/s) 时返回 0.0f（平坦道路/微调转向零干扰）；
 *   - 侧倾角平滑增至 23° (22°–25° 区间) 或遭遇 > 0.75 rad/s 剧烈侧倾冲击时平滑拉满至 1.0f 大范围防晕黑边；
 *   - 车体/炮塔快速转向 (0.35..1.05 rad/s, ~20°/s..60°/s) 时平滑收窄外围黑边至最多 0.82f，保持中央观察窗清晰同时隔绝周边旋转光流。
 */
inline float ComputeVehicleRollComfortVignette(
    float absRollRad,
    float absRollRateRadPerSec,
    float absYawRateRadPerSec = 0.0f) noexcept
{
    const float roll    = (std::isfinite(absRollRad)) ? std::fabs(absRollRad) : 0.0f;
    const float rate    = (std::isfinite(absRollRateRadPerSec)) ? std::fabs(absRollRateRadPerSec) : 0.0f;
    const float yawRate = (std::isfinite(absYawRateRadPerSec)) ? std::fabs(absYawRateRadPerSec) : 0.0f;

    constexpr float kDegToRad           = DirectX::XM_PI / 180.0f;
    constexpr float kRollStartRad       = 9.0f  * kDegToRad;
    constexpr float kRollFullRad        = 23.0f * kDegToRad;
    constexpr float kRateStartRadPs     = 0.28f;
    constexpr float kRateFullRadPs      = 0.75f;
    constexpr float kYawRateStartRadPs  = 0.35f; // ~20 deg/s — gentle steering adjustments have zero vignette
    constexpr float kYawRateFullRadPs   = 1.05f; // ~60 deg/s — fast hull/turret turns narrow the border smoothly
    constexpr float kMaxYawTurnStrength = 0.82f; // leaves central observation window crisp while masking peripheral optical flow

    auto smoothStep01 = [](float edge0, float edge1, float x) noexcept -> float {
        if (x <= edge0) return 0.0f;
        if (x >= edge1) return 1.0f;
        const float t = (x - edge0) / (edge1 - edge0);
        return t * t * (3.0f - 2.0f * t);
    };

    const float angleStrength   = smoothStep01(kRollStartRad, kRollFullRad, roll);
    const float rateStrength    = smoothStep01(kRateStartRadPs, kRateFullRadPs, rate);
    const float yawTurnStrength = kMaxYawTurnStrength * smoothStep01(kYawRateStartRadPs, kYawRateFullRadPs, yawRate);
    return std::clamp((std::max)({ angleStrength, rateStrength, yawTurnStrength }), 0.0f, 1.0f);
}

/**
 * Wave 15 / 16 纯数学函数：骑兵动态按需抗晕黑边强度 [0.0f .. 0.85f]
 *   - 驻停或慢走/轻跑 (!sprintHeld && !lanceChargeActive 且 horizSpeedMps < 6.8 && absVertSpeedMps < 1.35 && absYawRate < 0.45)：返回 0.0f；
 *   - 端枪冲刺 (lanceChargeActive == true)：强制拉升强烈外围隧道暗角 (>= 0.80f，11.5/s 快速渐入) 凸显速度感与防晕；
 *   - 全速冲刺、陡坡高速升降/跨障跳跃或高速急转弯时平滑渐入外围暗角，恢复平稳后自动完全淡出。
 */
inline float ComputeCavalryMotionComfortVignette(
    bool sprintHeld,
    float horizSpeedMps,
    float absVertSpeedMps,
    float absHorsePitchRad,
    float absYawRateRadPerSec,
    float dtSeconds,
    float& ioSmoothedStrength,
    bool lanceChargeActive = false) noexcept
{
    const float safeHoriz = (std::isfinite(horizSpeedMps) && horizSpeedMps > 0.0f) ? horizSpeedMps : 0.0f;
    const float safeVert  = (std::isfinite(absVertSpeedMps)) ? std::fabs(absVertSpeedMps) : 0.0f;
    const float safePitch = (std::isfinite(absHorsePitchRad)) ? std::fabs(absHorsePitchRad) : 0.0f;
    const float safeYaw   = (std::isfinite(absYawRateRadPerSec)) ? std::fabs(absYawRateRadPerSec) : 0.0f;
    const float safeDt    = (std::isfinite(dtSeconds) && dtSeconds > 0.0f)
        ? std::clamp(dtSeconds, 0.001f, 0.10f)
        : 0.0111f;

    float target = 0.0f;
    const bool calmCruise =
        !sprintHeld &&
        !lanceChargeActive &&
        safeHoriz < 6.8f &&
        safeVert < 1.35f &&
        safeYaw < 0.45f;
    if (!calmCruise) {
        float sprintTerm = 0.0f;
        if (sprintHeld && safeHoriz > 4.2f) {
            sprintTerm = std::clamp((safeHoriz - 4.2f) / 5.5f, 0.0f, 1.0f) * 0.48f;
        } else if (!sprintHeld && safeHoriz > 7.2f) {
            sprintTerm = std::clamp((safeHoriz - 7.2f) / 4.5f, 0.0f, 1.0f) * 0.38f;
        }
        const float vertTerm = std::clamp((safeVert - 1.35f) / 3.40f, 0.0f, 1.0f) * 0.78f;
        const float pitchTerm = (safeHoriz > 4.0f && safePitch > 0.22f)
            ? std::clamp((safePitch - 0.22f) / 0.35f, 0.0f, 1.0f) * 0.52f
            : 0.0f;
        const float slopeJumpTerm = (std::max)(vertTerm, pitchTerm);
        const float turnTerm = ComputeVehicleRollComfortVignette(0.0f, 0.0f, safeYaw);
        const float chargeTerm = lanceChargeActive ? 0.80f : 0.0f;
        target = std::clamp((std::max)({ sprintTerm, slopeJumpTerm, turnTerm, chargeTerm }), 0.0f, 0.85f);
    }

    const float prev = std::isfinite(ioSmoothedStrength) ? std::clamp(ioSmoothedStrength, 0.0f, 0.85f) : 0.0f;
    const float riseRate = lanceChargeActive ? 11.5f : 9.0f;
    const float rate = (target > prev) ? riseRate : 3.8f;
    const float alpha = 1.0f - std::exp(-rate * safeDt);
    float next = prev + (target - prev) * alpha;
    if (next < 0.005f && target <= 0.001f) {
        next = 0.0f;
    }
    ioSmoothedStrength = next;
    return next;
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
 * Wave 14 纯数学辅助：判断当前光学瞄具 Pass 是否应对 1P 前景相机施加 +25m 剔除。
 *   - 步兵第一人称光学镜 (InfantryFirstPerson + isOpticalPass)：剔除 1P 枪模；
 *   - 载具向下投弹镜 (DownwardBombSight + isOpticalPass)：剔除 1P 座舱地板、飞行员腿部与 #56 前景黑色相机遮罩网格，
 *     同时绝不影响常态 1P 驾驶舱或前向圆筒机枪光学镜 (CircularTelescopic)。
 */
inline bool ShouldCull1pForegroundForOpticalPass(
    ActiveCameraKind cameraKind,
    bool isOpticalPass,
    VehicleOpticalSightShape sightShape) noexcept
{
    if (!isOpticalPass) {
        return false;
    }
    if (cameraKind == ActiveCameraKind::InfantryFirstPerson) {
        return true;
    }
    // Wave 17.1: 飞机/飞艇按住 LT 开启向下投弹镜 (DownwardBombSight) 时恢复 +0x0FD0 1P 前景相机 +25m 剔除，
    //            消除 Salmson 2 / Rumpler C.I 独有 ForegroundRenderCockpitMesh 座舱网格拉伸遮挡；
    //            前向坦克/机枪光学镜 (CircularTelescopic / RectangularVisorSlit / DualTubeBinocular) 仍保持完整前景渲染。
    return (cameraKind == ActiveCameraKind::VehicleOrTurret3D &&
            sightShape == VehicleOpticalSightShape::DownwardBombSight);
}

/**
 * Wave 14 纯数学辅助：为 D4 固定翼 / D3 飞艇向下投弹镜计算无机身/吊舱遮挡的物镜世界坐标。
 *   - 若当前已是 #56 机腹投弹相机 (isBellyBombCam == true)，沿机身向下偏移 0.45m 彻底避开机腹蒙皮与投弹窗边缘；
 *   - 若当前仍位于驾驶舱或飞艇吊舱内 (isBellyBombCam == false)，沿机身/世界向下偏移 1.25m 彻底避开座舱地板与吊舱底壳；
 *   - 倒飞姿态 (refUp.y < 0.25f) 时退回世界垂直向下 (0,-1,0)，确保物镜永远位于机体下方开阔视野内。
 */
inline DirectX::XMFLOAT3 ComputeUnobstructedBombSightEyeWorldPos(
    const DirectX::XMFLOAT3& rawEyeWorldPos,
    const DirectX::XMFLOAT4X4& refCamMat,
    bool hasFullAttitude,
    bool isBellyBombCam) noexcept
{
    const float clearanceMeters = isBellyBombCam ? 0.45f : 1.25f;
    float downX = 0.0f;
    float downY = -1.0f;
    float downZ = 0.0f;
    if (hasFullAttitude &&
        std::isfinite(refCamMat._21) && std::isfinite(refCamMat._22) && std::isfinite(refCamMat._23))
    {
        const float ux = refCamMat._21;
        const float uy = refCamMat._22;
        const float uz = refCamMat._23;
        const float len = std::sqrt(ux * ux + uy * uy + uz * uz);
        if (len > 1e-4f && (uy / len) >= 0.25f) {
            downX = -ux / len;
            downY = -uy / len;
            downZ = -uz / len;
        }
    }
    const float rx = std::isfinite(rawEyeWorldPos.x) ? rawEyeWorldPos.x : 0.0f;
    const float ry = std::isfinite(rawEyeWorldPos.y) ? rawEyeWorldPos.y : 0.0f;
    const float rz = std::isfinite(rawEyeWorldPos.z) ? rawEyeWorldPos.z : 0.0f;
    return DirectX::XMFLOAT3(
        rx + downX * clearanceMeters,
        ry + downY * clearanceMeters,
        rz + downZ * clearanceMeters);
}

/**
 * Wave 14 纯数学辅助：无奇异点向下投弹镜目镜防歪头滚转角计算。
 *   - Wave 13.1 纯 LT 触发允许玩家平视 (pitch=0°) 或抬头时开启投弹镜，此时水平机头向量 optUp 与 eyeFwd 平行，
 *     直接投影 optUp 会产生 ±90°..180° 剧烈翻转奇异点！
 *   - 改为优先投影 Stage 重力向上 (0,1,0) 至 HMD (eyeRight, eyeUp) 平面补偿歪头；仅当玩家低头接近 -90°
 *     (stageUp 投影模长 < 0.40) 时平滑过渡至 optUp，实现 [-90°..+85°] 全俯仰角零翻转、机头恒朝上。
 */
inline float ComputeDownwardBombSightEyepieceRollRad(
    const DirectX::XMFLOAT3& eyeRightStage,
    const DirectX::XMFLOAT3& eyeUpStage,
    const DirectX::XMFLOAT3& optUpStage) noexcept
{
    const float sX = std::isfinite(eyeRightStage.y) ? eyeRightStage.y : 0.0f;
    const float sY = std::isfinite(eyeUpStage.y) ? eyeUpStage.y : 1.0f;
    const float sLen = std::sqrt(sX * sX + sY * sY);

    const float oX = (std::isfinite(optUpStage.x) && std::isfinite(optUpStage.y) && std::isfinite(optUpStage.z))
        ? (optUpStage.x * eyeRightStage.x + optUpStage.y * eyeRightStage.y + optUpStage.z * eyeRightStage.z)
        : 0.0f;
    const float oY = (std::isfinite(optUpStage.x) && std::isfinite(optUpStage.y) && std::isfinite(optUpStage.z))
        ? (optUpStage.x * eyeUpStage.x + optUpStage.y * eyeUpStage.y + optUpStage.z * eyeUpStage.z)
        : 1.0f;
    const float oLen = std::sqrt(oX * oX + oY * oY);

    const float sNx = (sLen > 1e-4f) ? (sX / sLen) : 0.0f;
    const float sNy = (sLen > 1e-4f) ? (sY / sLen) : 1.0f;
    const float oNx = (oLen > 1e-4f) ? (oX / oLen) : 0.0f;
    const float oNy = (oLen > 1e-4f) ? (oY / oLen) : 1.0f;

    const float wStage = std::clamp((sLen - 0.15f) / 0.25f, 0.0f, 1.0f);
    float bX = wStage * sNx + (1.0f - wStage) * oNx;
    float bY = wStage * sNy + (1.0f - wStage) * oNy;
    const float bLen = std::sqrt(bX * bX + bY * bY);
    if (bLen > 1e-4f) {
        bX /= bLen;
        bY /= bLen;
    } else if (sLen >= oLen && sLen > 1e-4f) {
        bX = sNx;
        bY = sNy;
    } else if (oLen > 1e-4f) {
        bX = oNx;
        bY = oNy;
    } else {
        bX = 0.0f;
        bY = 1.0f;
    }
    return std::atan2(bX, bY);
}

/**
 * Wave 13.1 纯数学函数：载具感知的右摇杆视角旋转 (Snap Turn) 状态更新：
 *   - 切换或进入载具席位 (`currentEntryPtr != inOutLastEntryPtr`) 时，若处于载具席位则归零 `0.0f`（始终正对席位中心）；
 *   - 封闭/驾驶/骑兵/乘员席位 (`inAnyVehicleSeat && !allowSeatRigSnapTurn`) 严格锁定 `0.0f`；
 *   - 开放式机枪炮座 (`W1_OpenPintle`, `allowSeatRigSnapTurn == true`)：
 *       * `seatSnapTurnWrap360 == true`（360° 环形机枪/三脚架）允许 `[-PI, +PI]` 连续环绕；
 *       * `seatSnapTurnWrap360 == false`（有限射界机枪）严格钳制在 `[minYaw, maxYaw]` 射界内；
 *   - 步兵常态 (`!inAnyVehicleSeat`) 保持 `[-PI, +PI]` 连续环绕。
 */
inline float ApplyVehicleAwareSnapTurnYaw(
    float currentSnapTurnYawRad,
    float snapTurnDeltaRad,
    bool inAnyVehicleSeat,
    bool allowSeatRigSnapTurn,
    bool seatSnapTurnWrap360,
    float seatSnapTurnMinYawRad,
    float seatSnapTurnMaxYawRad,
    uintptr_t currentEntryPtr,
    uintptr_t& inOutLastEntryPtr) noexcept
{
    float base = std::isfinite(currentSnapTurnYawRad) ? currentSnapTurnYawRad : 0.0f;
    if (currentEntryPtr != inOutLastEntryPtr) {
        inOutLastEntryPtr = currentEntryPtr;
        if (inAnyVehicleSeat) {
            base = 0.0f;
        }
    }
    if (inAnyVehicleSeat && !allowSeatRigSnapTurn) {
        return 0.0f;
    }
    const float delta = std::isfinite(snapTurnDeltaRad) ? snapTurnDeltaRad : 0.0f;
    float next = base + delta;
    if (inAnyVehicleSeat && allowSeatRigSnapTurn && !seatSnapTurnWrap360) {
        const float minY = std::isfinite(seatSnapTurnMinYawRad) ? seatSnapTurnMinYawRad : -DirectX::XM_PI;
        const float maxY = std::isfinite(seatSnapTurnMaxYawRad) ? seatSnapTurnMaxYawRad : DirectX::XM_PI;
        const float lo = (std::min)(minY, maxY);
        const float hi = (std::max)(minY, maxY);
        return std::clamp(next, lo, hi);
    }
    next = std::fmod(next + DirectX::XM_PI, DirectX::XM_2PI);
    if (next < 0.0f) {
        next += DirectX::XM_2PI;
    }
    return next - DirectX::XM_PI;
}

/**
 * Wave 12 / 12.2 纯数学状态机：载具解耦三维姿态平滑器（SmoothedVehicleAttitudeState）
 *   - 针对移动载具（坦克/汽车/舰船/列车/飞艇等 `isStationaryMount == false`）的 `mountBaseWorldMatrix` 3x3 旋转基底，
 *     按行向量精确解耦为 `targetTiltRot = targetRot * RotY(-targetYaw)` 与水平偏航 `targetYawRad`：
 *     1) 三维坡度俯仰/横滚以 ~11.0 Hz (tau ≈ 0.09s) 最短弧四元数 SLERP 稳定跟随，零万向节死锁并滤除悬架微抖；
 *     2) 水平车体偏航以 ~4.5 Hz (tau ≈ 0.222s) 自然旋转惯性阻尼跟转 + <= 12° 最大窗口滞后角钳制，
 *        起停转向柔和防晕同时保证狭小装甲观察缝绝不偏出视野；
 *     3) 单帧 > 110° 离散反向切槽（如 Putilov-Garford 前舱 <-> 后炮 180° 翻转）瞬时对齐且零转向黑边脉冲；
 *   - 切换席位/载具（entryPtr 变化）或 HMD 重定位（recenterEpoch 变化）时零延迟瞬时对齐；
 *   - 固定阵地武器（`isStationaryMount == true`）强制保持严格水平地平线（零俯仰、零横滚）。
 */
struct SmoothedVehicleAttitudeState {
    static constexpr float kDefaultSmoothHz = 11.0f;
    static constexpr float kAirframeSmoothHz = 8.5f;   // Wave 13: pure SO(3) fixed-wing airframe SLERP bandwidth
    static constexpr float kDefaultYawSmoothHz = 4.5f; // tau = 1 / 4.5 ≈ 0.222s natural hull-yaw inertia damping
    static constexpr float kMaxYawLagRad = 12.0f * (DirectX::XM_PI / 180.0f);
    static constexpr float kInstantFlipSnapThresholdRad = 110.0f * (DirectX::XM_PI / 180.0f);

    bool initialized = false;
    DirectX::XMFLOAT4 smoothedQuat{ 0.0f, 0.0f, 0.0f, 1.0f };
    DirectX::XMFLOAT4 smoothedTiltQuat{ 0.0f, 0.0f, 0.0f, 1.0f };
    DirectX::XMFLOAT4 lastRawQuat{ 0.0f, 0.0f, 0.0f, 1.0f };
    float smoothedYawRad = 0.0f;
    float lastRawYawRad = 0.0f;
    float lastYawRateRadPerSec = 0.0f;
    uintptr_t lastEntryPtr = 0;
    uint64_t lastRecenterEpoch = 0;
    bool lastWasStationary = false;
    bool lastWasFull3DAirframe = false;
    float lastRawRollRad = 0.0f;
    float lastRollRateRadPerSec = 0.0f;

    void Reset() noexcept {
        initialized = false;
        smoothedQuat = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f);
        smoothedTiltQuat = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f);
        lastRawQuat = DirectX::XMFLOAT4(0.0f, 0.0f, 0.0f, 1.0f);
        smoothedYawRad = 0.0f;
        lastRawYawRad = 0.0f;
        lastYawRateRadPerSec = 0.0f;
        lastEntryPtr = 0;
        lastRecenterEpoch = 0;
        lastWasStationary = false;
        lastWasFull3DAirframe = false;
        lastRawRollRad = 0.0f;
        lastRollRateRadPerSec = 0.0f;
    }

    static inline float WrapAngleSignedPi(float a) noexcept {
        if (!std::isfinite(a)) {
            return 0.0f;
        }
        a = std::fmod(a + DirectX::XM_PI, DirectX::XM_2PI);
        if (a < 0.0f) {
            a += DirectX::XM_2PI;
        }
        return a - DirectX::XM_PI;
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
        float smoothHz = kDefaultSmoothHz,
        float yawSmoothHz = kDefaultYawSmoothHz,
        bool isFull3DAirframe = false) noexcept
    {
        using namespace DirectX;
        const XMMATRIX orthoRot = OrthonormalizeRotation3x3(mountBaseWorldMatrix);
        const bool entryChanged = (entryPtr != 0 && lastEntryPtr != 0 && entryPtr != lastEntryPtr);
        const bool recentered = (recenterEpoch != lastRecenterEpoch);
        const bool stationaryChanged = (initialized && (isStationaryMount != lastWasStationary));
        const float safeDt = (std::isfinite(dtSeconds)) ? std::clamp(dtSeconds, 0.0005f, 0.10f) : (1.0f / 90.0f);

        // Wave 13: Zenith-flip-free pure 3D SO(3) quaternion SLERP mode for fixed-wing airframes
        // (D4 Pilot, Airborne W1 gunners, Airborne W4 Heavy Bomber cabin).
        // Zero horizontal-yaw atan2 decomposition -> 100% continuous through +-90 deg loops & inverted barrel rolls!
        if (isFull3DAirframe && !isStationaryMount) {
            XMFLOAT4X4 orthoF{};
            XMStoreFloat4x4(&orthoF, orthoRot);
            const float rawRollRad = (std::fabs(orthoF._12) < 1e-5f && std::fabs(orthoF._22) < 1e-5f)
                ? 0.0f
                : std::atan2(orthoF._12, orthoF._22);
            const XMVECTOR targetQ = XMQuaternionNormalize(XMQuaternionRotationMatrix(orthoRot));

            XMVECTOR outQ = targetQ;
            if (!initialized || entryChanged || recentered || stationaryChanged) {
                outQ = targetQ;
                lastYawRateRadPerSec = 0.0f;
                lastRollRateRadPerSec = 0.0f;
                lastRawRollRad = rawRollRad;
                XMStoreFloat4(&lastRawQuat, targetQ);
            } else {
                XMVECTOR curQ = XMQuaternionNormalize(XMLoadFloat4(&smoothedQuat));
                XMVECTOR slerpTargetQ = targetQ;
                if (XMVectorGetX(XMVector4Dot(curQ, slerpTargetQ)) < 0.0f) {
                    slerpTargetQ = XMVectorNegate(slerpTargetQ);
                }
                const float airframeHz = (std::isfinite(smoothHz) && smoothHz != kDefaultSmoothHz)
                    ? std::clamp(smoothHz, 0.5f, 120.0f)
                    : kAirframeSmoothHz;
                const float alpha = 1.0f - std::exp(-airframeHz * safeDt);
                outQ = XMQuaternionNormalize(XMQuaternionSlerp(curQ, slerpTargetQ, alpha));

                XMVECTOR prevRawQ = lastWasFull3DAirframe
                    ? XMQuaternionNormalize(XMLoadFloat4(&lastRawQuat))
                    : curQ;
                const float dotAbs = std::clamp(std::fabs(XMVectorGetX(XMVector4Dot(prevRawQ, targetQ))), 0.0f, 1.0f);
                const float deltaAngleRad = 2.0f * std::acos(dotAbs);
                const float instAngRate = std::clamp(deltaAngleRad / safeDt, 0.0f, 20.0f);
                const float rateAlpha = 1.0f - std::exp(-14.0f * safeDt);
                lastYawRateRadPerSec  += (instAngRate - lastYawRateRadPerSec) * rateAlpha;
                lastRollRateRadPerSec += (instAngRate - lastRollRateRadPerSec) * rateAlpha;
                lastRawRollRad = rawRollRad;
                XMStoreFloat4(&lastRawQuat, targetQ);
            }

            const XMMATRIX outRotMat = XMMatrixRotationQuaternion(outQ);
            const float syncedYawRad = WrapAngleSignedPi(ExtractHorizontalYawFromRotation(outRotMat));
            const XMMATRIX syncedTiltRot = outRotMat * XMMatrixRotationY(-syncedYawRad);
            const XMVECTOR syncedTiltQ = XMQuaternionNormalize(XMQuaternionRotationMatrix(syncedTiltRot));

            XMStoreFloat4(&smoothedQuat, outQ);
            XMStoreFloat4(&smoothedTiltQuat, syncedTiltQ);
            smoothedYawRad = syncedYawRad;
            lastRawYawRad = WrapAngleSignedPi(ExtractHorizontalYawFromRotation(orthoRot));
            if (entryPtr != 0) {
                lastEntryPtr = entryPtr;
            }
            lastRecenterEpoch = recenterEpoch;
            lastWasStationary = false;
            lastWasFull3DAirframe = true;
            initialized = true;

            XMFLOAT4X4 outMat{};
            XMStoreFloat4x4(&outMat, outRotMat);
            return outMat;
        }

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

        const float targetYawRad = WrapAngleSignedPi(ExtractHorizontalYawFromRotation(targetRot));
        const XMMATRIX targetTiltRot = targetRot * XMMatrixRotationY(-targetYawRad);
        XMVECTOR targetTiltQ = XMQuaternionNormalize(XMQuaternionRotationMatrix(targetTiltRot));

        XMVECTOR outTiltQ = targetTiltQ;
        if (!initialized || entryChanged || recentered || stationaryChanged || isStationaryMount) {
            outTiltQ = targetTiltQ;
            smoothedYawRad = targetYawRad;
            lastRawYawRad = targetYawRad;
            lastYawRateRadPerSec = 0.0f;
            lastRawRollRad = rawRollRad;
            lastRollRateRadPerSec = 0.0f;
        } else {
            const float rawDeltaYaw = WrapAngleSignedPi(targetYawRad - lastRawYawRad);
            if (std::fabs(rawDeltaYaw) > kInstantFlipSnapThresholdRad) {
                // Instant 180-deg slot-flip safeguard (e.g. Putilov-Garford Front Cab <-> Rear Turret):
                // snap immediately without whipping or spiking the fast-turn comfort vignette.
                smoothedYawRad = targetYawRad;
                lastYawRateRadPerSec = 0.0f;
            } else {
                const float clampedYawHz = std::isfinite(yawSmoothHz)
                    ? std::clamp(yawSmoothHz, 0.5f, 60.0f)
                    : kDefaultYawSmoothHz;
                const float yawAlpha = 1.0f - std::exp(-clampedYawHz * safeDt);
                const float lagBefore = WrapAngleSignedPi(targetYawRad - smoothedYawRad);
                smoothedYawRad = WrapAngleSignedPi(smoothedYawRad + lagBefore * yawAlpha);

                // Enforce max 12-deg observation-window lag clamp so narrow visor slits never drift out of view.
                const float lagAfter = WrapAngleSignedPi(targetYawRad - smoothedYawRad);
                if (lagAfter > kMaxYawLagRad) {
                    smoothedYawRad = WrapAngleSignedPi(targetYawRad - kMaxYawLagRad);
                } else if (lagAfter < -kMaxYawLagRad) {
                    smoothedYawRad = WrapAngleSignedPi(targetYawRad + kMaxYawLagRad);
                }

                // EMA-filtered horizontal turn rate for smooth fast-turn vignette without single-frame spikes.
                const float instYawRate = std::clamp(std::fabs(rawDeltaYaw) / safeDt, 0.0f, 20.0f);
                const float rateAlpha = 1.0f - std::exp(-14.0f * safeDt);
                lastYawRateRadPerSec += (instYawRate - lastYawRateRadPerSec) * rateAlpha;
            }
            lastRawYawRad = targetYawRad;

            XMVECTOR curTiltQ = XMQuaternionNormalize(XMLoadFloat4(&smoothedTiltQuat));
            if (XMVectorGetX(XMVector4Dot(curTiltQ, targetTiltQ)) < 0.0f) {
                targetTiltQ = XMVectorNegate(targetTiltQ);
            }
            const float clampedHz = std::isfinite(smoothHz) ? std::clamp(smoothHz, 0.5f, 120.0f) : kDefaultSmoothHz;
            const float alpha = 1.0f - std::exp(-clampedHz * safeDt);
            outTiltQ = XMQuaternionNormalize(XMQuaternionSlerp(curTiltQ, targetTiltQ, alpha));

            const float deltaRoll = WrapAngleSignedPi(rawRollRad - lastRawRollRad);
            lastRollRateRadPerSec = std::clamp(std::fabs(deltaRoll) / safeDt, 0.0f, 20.0f);
            lastRawRollRad = rawRollRad;
        }

        const XMMATRIX outRotMat = XMMatrixRotationQuaternion(outTiltQ) * XMMatrixRotationY(smoothedYawRad);
        XMStoreFloat4(&smoothedTiltQuat, outTiltQ);
        XMStoreFloat4(&smoothedQuat, XMQuaternionNormalize(XMQuaternionRotationMatrix(outRotMat)));
        XMStoreFloat4(&lastRawQuat, XMQuaternionNormalize(XMQuaternionRotationMatrix(targetRot)));
        if (entryPtr != 0) {
            lastEntryPtr = entryPtr;
        }
        lastRecenterEpoch = recenterEpoch;
        lastWasStationary = isStationaryMount;
        lastWasFull3DAirframe = false;
        initialized = true;

        XMFLOAT4X4 outMat{};
        XMStoreFloat4x4(&outMat, outRotMat);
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
