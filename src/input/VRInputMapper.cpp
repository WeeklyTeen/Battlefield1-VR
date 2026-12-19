#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "VRInputMapper.hpp"
#include "../bf1/FrostbiteWeaponBridge.hpp"
#include "../math/XrMath.hpp"

#include <DirectXMath.h>
#include <algorithm>
#include <cmath>

namespace bf1vr::input {

using namespace DirectX;

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kStickRadialDeadzone = 0.12f;
constexpr float kMoveKeyThreshold = 0.35f;

inline XMVECTOR SafeNormalizeQuaternion(const XrQuaternionf& q) {
    const float lenSq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
    if (!std::isfinite(lenSq) || lenSq < 1e-8f) {
        return XMQuaternionIdentity();
    }
    return XMQuaternionNormalize(XMVectorSet(q.x, q.y, q.z, q.w));
}

inline float Distance3(const XrVector3f& a, const XrVector3f& b) {
    const float dx = a.x - b.x;
    const float dy = a.y - b.y;
    const float dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

inline XrVector3f RotateVecByQuat(const XrQuaternionf& q, const XrVector3f& v) {
    const XMVECTOR qv = SafeNormalizeQuaternion(q);
    const XMMATRIX rot = XMMatrixRotationQuaternion(qv);
    const XMVECTOR res = XMVector3TransformNormal(XMVectorSet(v.x, v.y, v.z, 0.0f), rot);
    return math::XMToXrVector3(res);
}

inline XrVector2f ApplyRadialDeadzone(const XrVector2f& raw, float deadzone) {
    const float len = std::sqrt(raw.x * raw.x + raw.y * raw.y);
    if (!std::isfinite(len) || len <= deadzone) {
        return XrVector2f{ 0.0f, 0.0f };
    }
    const float scaled = std::clamp((len - deadzone) / (1.0f - deadzone), 0.0f, 1.0f);
    const float factor = scaled / len;
    return XrVector2f{ raw.x * factor, raw.y * factor };
}

inline XrVector3f LerpVec3(const XrVector3f& a, const XrVector3f& b, float t) {
    const float s = std::clamp(t, 0.0f, 1.0f);
    return XrVector3f{
        a.x + (b.x - a.x) * s,
        a.y + (b.y - a.y) * s,
        a.z + (b.z - a.z) * s
    };
}

inline XrQuaternionf SlerpQuatShortestArc(const XrQuaternionf& a, const XrQuaternionf& b, float t) {
    const XMVECTOR qa = SafeNormalizeQuaternion(a);
    XMVECTOR qb = SafeNormalizeQuaternion(b);
    if (XMVectorGetX(XMQuaternionDot(qa, qb)) < 0.0f) {
        qb = XMVectorNegate(qb);
    }
    const XMVECTOR res = XMQuaternionNormalize(XMQuaternionSlerp(qa, qb, std::clamp(t, 0.0f, 1.0f)));
    return math::XMToXrQuaternion(res);
}

} // namespace

bool VRInputFrameOutput::HasAction(GameplayAction action) const {
    return std::find(triggeredActions.begin(), triggeredActions.end(), action) != triggeredActions.end();
}

void VRInputMapper::Reset() {
    m_isTwoHandedGripping = false;
    m_hasSmoothedWeaponPose = false;
    m_smoothedWeaponPos = XrVector3f{ 0.0f, 0.0f, 0.0f };
    m_smoothedWeaponRot = XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f };
    m_hasSmoothedTwoHandedRot = false;
    m_smoothedTwoHandedRot = XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f };
    m_fireDown = false;
    m_stabilizeAimDown = false;
    m_rightGripDown = false;
    m_rightGripHeldSeconds = 0.0f;
    m_rightGripVehicleExitTriggered = false;
    m_rightGripStartedInFaceMask = false;
    m_rightGripStartedInChest = false;
    m_rightChestStickLatched = false;
    m_rightChestGadgetSelected = false;
    m_rightGripStartedInWorld = false;
    m_rightPickupHapticFired = false;
    m_leftGripDown = false;
    m_leftGripStartedInWorld = false;
    m_leftGripHeldSeconds = 0.0f;
    m_leftPickupHapticFired = false;
    m_rightChestGrenadeArmed = false;
    m_rightChestGrabBodyLocal = XrVector3f{ 0.0f, 0.0f, 0.0f };
    m_leftChestGrenadeArmed = false;
    m_leftChestGrabBodyLocal = XrVector3f{ 0.0f, 0.0f, 0.0f };
    m_switchFireTypeCooldownSec = 0.0f;
    m_prevRightHandZone = BodyZone::WorldPointing;
    m_snapTurnLatched = false;
    m_spotLatched = false;
    m_prevAButton = false;
    m_xDebugComboLatched = false;
    m_sniperScopeActive = false;
    m_periscopeScopeActive = false;
    m_lastAimingEyeIdx = 1;
    m_periscopeSpotCooldownSec = 0.0f;
    m_rightVehicleChordLatched = false;
    m_rightVehicleChordLatchedDir = 0;
    m_rightVehicleChordTriggeredThisHold = false;
    m_leftVehicleChordLatched = false;
    m_leftVehicleChordLatchedDir = 0;
    m_leftVehicleSelfRepairWasHeld = false;
    m_airshipBombSightLatched = false;
    m_aircraftBombSightLatched = false;
    m_hasPrevCavalryHandSample = false;
    m_prevCavalryRightHandRelPos = XrVector3f{ 0.0f, 0.0f, 0.0f };
    m_prevCavalryRightHandRot = XrQuaternionf{ 0.0f, 0.0f, 0.0f, 1.0f };
    m_cavalrySwingHoldTimerSec = 0.0f;
    m_cavalrySwingCooldownSec = 0.0f;
    m_cavalrySwingReArmed = true;
    m_cavalrySwingCooldownDurationSec = kCavalrySaberAttackCooldownSeconds;
    m_cavalryMeleeBarFadeTimerSec = 0.0f;
    m_cavalryMeleeEverTriggered = false;
    m_cavalryLanceChargeActive = false;
    m_cavalryLanceChargeTimerSec = 0.0f;
    m_cavalryLanceChargeCooldownSec = 0.0f;
    m_cavalryLanceChargeCooldownDurSec = kCavalryLanceChargeCooldownSeconds;
    m_cavalryLanceChargeNeedsRelease = false;
    m_cavalrySprintLatched = false;
    m_l3State = HoldButtonState{};
    m_r3State = HoldButtonState{};
    m_xState = HoldButtonState{};
    m_yState = HoldButtonState{};
    m_bState = HoldButtonState{};
    m_isPhysicalCrouching = false;
    m_buttonCrouchActive = false;
    m_buttonProneActive = false;
    m_observedEngineProne = false;
}

void VRInputMapper::CalibrateStandingHeight(float hmdStageY, float gameStandingEyeHeightMeters) {
    if (std::isfinite(hmdStageY) && hmdStageY > 0.30f && hmdStageY < 2.60f) {
        m_standingHmdY = hmdStageY;
        m_hasStandingCalibration = true;
    }
    if (std::isfinite(gameStandingEyeHeightMeters) &&
        gameStandingEyeHeightMeters > 1.20f &&
        gameStandingEyeHeightMeters < 2.10f)
    {
        m_standingGameEyeHeight = gameStandingEyeHeightMeters;
    }
}

float VRInputMapper::ExtractYawRadians(const XrQuaternionf& orientation) {
    const XMVECTOR q = SafeNormalizeQuaternion(orientation);
    const XMMATRIX rot = XMMatrixRotationQuaternion(q);
    XMFLOAT4X4 m{};
    XMStoreFloat4x4(&m, rot);

    // Matches FrostbiteRenderView::ExtractHorizontalYaw:
    // XMMatrixRotationY(yaw): row0 = (cos, 0, -sin), row2 = (sin, 0, cos)
    const float horizLenSq = m._31 * m._31 + m._33 * m._33;
    if (horizLenSq > 1e-4f) {
        return std::atan2(m._31, m._33);
    }
    return std::atan2(-m._13, m._11);
}

float VRInputMapper::ExtractPitchDegrees(const XrQuaternionf& orientation) noexcept {
    // OpenXR right-handed Y-up, -Z forward: looking up = positive pitch, looking down = negative pitch.
    const XrVector3f fwd = RotateVecByQuat(orientation, XrVector3f{ 0.0f, 0.0f, -1.0f });
    if (!std::isfinite(fwd.x) || !std::isfinite(fwd.y) || !std::isfinite(fwd.z)) {
        return 0.0f;
    }
    const float horiz = std::sqrt(fwd.x * fwd.x + fwd.z * fwd.z);
    return std::atan2(fwd.y, horiz) * (180.0f / kPi);
}

uint8_t VRInputMapper::ClassifyChordStickDirection(
    XrVector2f stick,
    float engageThreshold) noexcept
{
    if (!std::isfinite(stick.x) || !std::isfinite(stick.y)) {
        return 0u;
    }
    const float thresh = std::isfinite(engageThreshold)
        ? std::clamp(engageThreshold, 0.05f, 1.0f)
        : kVehicleChordEngageThreshold;
    const float ax = std::abs(stick.x);
    const float ay = std::abs(stick.y);
    if (std::max(ax, ay) < thresh) {
        return 0u;
    }
    if (ay >= ax) {
        return (stick.y > 0.0f) ? 1u : 3u; // 1=Up, 3=Down
    }
    return (stick.x > 0.0f) ? 2u : 4u; // 2=Right, 4=Left
}

bool VRInputMapper::UpdateAirshipDownwardBombSightLatch(
    bool currentlyActive,
    bool eligible,
    float hmdPitchDegrees,
    float engageDeg,
    float releaseDeg) noexcept
{
    if (!eligible || !std::isfinite(hmdPitchDegrees)) {
        return false;
    }
    const float safeEngage = std::isfinite(engageDeg) ? engageDeg : kAirshipBombSightEngagePitchDeg;
    const float safeRelease = std::isfinite(releaseDeg) ? releaseDeg : kAirshipBombSightReleasePitchDeg;
    if (!currentlyActive) {
        return (hmdPitchDegrees <= safeEngage);
    }
    return !(hmdPitchDegrees > safeRelease);
}

XrVector2f VRInputMapper::MapCircularStickToSquareGate(
    XrVector2f stick,
    float rimSaturation) noexcept
{
    if (!std::isfinite(stick.x) || !std::isfinite(stick.y)) {
        return XrVector2f{ 0.0f, 0.0f };
    }
    const float r = std::min(1.0f, std::sqrt(stick.x * stick.x + stick.y * stick.y));
    const float m = std::max(std::abs(stick.x), std::abs(stick.y));
    if (!std::isfinite(r) || !std::isfinite(m) || m <= 1e-6f) {
        return XrVector2f{ 0.0f, 0.0f };
    }
    const float sat = std::isfinite(rimSaturation)
        ? std::clamp(rimSaturation, 1.0f, 1.25f)
        : kAircraftSquareGateRimSaturation;
    const float scale = (r / m) * sat;
    return XrVector2f{
        std::clamp(stick.x * scale, -1.0f, 1.0f),
        std::clamp(stick.y * scale, -1.0f, 1.0f)
    };
}

XrVector2f VRInputMapper::ShapeAircraftFlightStick(XrVector2f deadzonedStick) noexcept {
    if (!std::isfinite(deadzonedStick.x) || !std::isfinite(deadzonedStick.y)) {
        return XrVector2f{ 0.0f, 0.0f };
    }
    const float magIn = std::sqrt(deadzonedStick.x * deadzonedStick.x + deadzonedStick.y * deadzonedStick.y);
    if (!std::isfinite(magIn) || magIn <= 1e-6f) {
        return XrVector2f{ 0.0f, 0.0f };
    }
    const float clampedMag = std::clamp(magIn, 0.0f, 1.0f);
    const float magOut = std::clamp(std::pow(clampedMag, 1.25f), 0.0f, 1.0f);
    const float scale = magOut / magIn;
    return XrVector2f{
        std::clamp(deadzonedStick.x * scale, -1.0f, 1.0f),
        std::clamp(deadzonedStick.y * scale, -1.0f, 1.0f)
    };
}

bool VRInputMapper::EvaluateCavalryMeleeSwingTrigger(
    float handRelLinearSpeedMps,
    float handAngularSpeedRadPs,
    bool meleeEquipped,
    bool rightGripHeld,
    float cooldownRemainingSec,
    bool swingReArmed) noexcept
{
    if (!meleeEquipped || rightGripHeld || !swingReArmed) {
        return false;
    }
    if (!std::isfinite(cooldownRemainingSec) || cooldownRemainingSec > 0.0f) {
        return false;
    }
    if (!std::isfinite(handRelLinearSpeedMps)) {
        return false;
    }
    const float safeAngular = std::isfinite(handAngularSpeedRadPs) ? handAngularSpeedRadPs : 0.0f;
    return (handRelLinearSpeedMps >= kCavalrySwingLinearSpeedThresholdMps) ||
           (handRelLinearSpeedMps >= kCavalrySwingComboLinearSpeedMps &&
            safeAngular >= kCavalrySwingComboAngularSpeedRadPs);
}

XrPosef VRInputMapper::BuildBaseRightWeaponPose(
    const xr::HandPoseState& rightGripPose,
    const xr::HandPoseState& rightAimPose,
    const VRConfig& cfg,
    float extraLocalPitchDeg,
    float baseNaturalPitchDeg)
{
    const bool gripValid = rightGripPose.isActive && rightGripPose.isPoseValid;
    const bool aimValid  = rightAimPose.isActive  && rightAimPose.isPoseValid;

    XrPosef palmAnchoredBase{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    if (!gripValid && !aimValid) {
        return palmAnchoredBase;
    }

    // Anchor BOTH position and base orientation on GripPose (palm center & handle frame)
    // when available, falling back to AimPose only when GripPose is invalid.
    const xr::HandPoseState& sourceState = gripValid ? rightGripPose : rightAimPose;
    const XrPosef& sourcePose = sourceState.pose;
    palmAnchoredBase.position = sourcePose.position;

    // Apply calibrated (runtime + controllerProfile) natural barrel pitch (+ optional mounted MG extra pitch)
    // around local +X so the active headset's grip pose aims dead-level horizontally.
    float resolvedBasePitch = kDefaultNaturalBarrelPitchDeg;
    if (std::isfinite(baseNaturalPitchDeg)) {
        resolvedBasePitch = std::clamp(baseNaturalPitchDeg, -85.0f, 45.0f);
    } else if (std::isfinite(sourceState.naturalBarrelPitchDeg)) {
        resolvedBasePitch = std::clamp(sourceState.naturalBarrelPitchDeg, -85.0f, 45.0f);
    }
    const float safeExtraPitch = std::isfinite(extraLocalPitchDeg) ? extraLocalPitchDeg : 0.0f;
    const float totalPitchDeg = resolvedBasePitch + safeExtraPitch;
    const XMVECTOR qBase = SafeNormalizeQuaternion(sourcePose.orientation);
    const XMMATRIX baseRot = XMMatrixRotationQuaternion(qBase);
    const XMMATRIX pitchRot = XMMatrixRotationX(totalPitchDeg * kDegToRad);
    const XMMATRIX barrelRot = pitchRot * baseRot;
    const XMVECTOR qBarrel = XMQuaternionNormalize(XMQuaternionRotationMatrix(barrelRot));
    palmAnchoredBase.orientation = math::XMToXrQuaternion(qBarrel);

    return ApplyWeaponErgonomicOffset(palmAnchoredBase, cfg);
}

XrPosef VRInputMapper::BuildBaseLeftWeaponPose(
    const xr::HandPoseState& leftGripPose,
    const xr::HandPoseState& leftAimPose,
    const VRConfig& cfg,
    float extraLocalPitchDeg,
    float baseNaturalPitchDeg)
{
    const bool gripValid = leftGripPose.isActive && leftGripPose.isPoseValid;
    const bool aimValid  = leftAimPose.isActive  && leftAimPose.isPoseValid;

    XrPosef palmAnchoredBase{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    if (!gripValid && !aimValid) {
        return palmAnchoredBase;
    }

    // Anchor BOTH position and base orientation on leftGripPose (fallback leftAimPose),
    // applying the exact same (resolvedBasePitch + extraLocalPitchDeg) local +X pitch as BuildBaseRightWeaponPose.
    const xr::HandPoseState& sourceState = gripValid ? leftGripPose : leftAimPose;
    const XrPosef& sourcePose = sourceState.pose;
    palmAnchoredBase.position = sourcePose.position;

    float resolvedBasePitch = kDefaultNaturalBarrelPitchDeg;
    if (std::isfinite(baseNaturalPitchDeg)) {
        resolvedBasePitch = std::clamp(baseNaturalPitchDeg, -85.0f, 45.0f);
    } else if (std::isfinite(sourceState.naturalBarrelPitchDeg)) {
        resolvedBasePitch = std::clamp(sourceState.naturalBarrelPitchDeg, -85.0f, 45.0f);
    }
    const float safeExtraPitch = std::isfinite(extraLocalPitchDeg) ? extraLocalPitchDeg : 0.0f;
    const float totalPitchDeg = resolvedBasePitch + safeExtraPitch;
    const XMVECTOR qBase = SafeNormalizeQuaternion(sourcePose.orientation);
    const XMMATRIX baseRot = XMMatrixRotationQuaternion(qBase);
    const XMMATRIX pitchRot = XMMatrixRotationX(totalPitchDeg * kDegToRad);
    const XMMATRIX barrelRot = pitchRot * baseRot;
    const XMVECTOR qBarrel = XMQuaternionNormalize(XMQuaternionRotationMatrix(barrelRot));
    palmAnchoredBase.orientation = math::XMToXrQuaternion(qBarrel);

    // Mirror lateral ergonomic offsets (Right/Yaw/Roll) while keeping Pitch/Up/Forward identical
    VRConfig mirroredCfg = cfg;
    mirroredCfg.weaponPosOffsetRight   = -cfg.weaponPosOffsetRight;
    mirroredCfg.weaponAimYawOffsetDeg  = -cfg.weaponAimYawOffsetDeg;
    mirroredCfg.weaponAimRollOffsetDeg = -cfg.weaponAimRollOffsetDeg;
    return ApplyWeaponErgonomicOffset(palmAnchoredBase, mirroredCfg);
}

XrVector2f VRInputMapper::ShapeDampedTurretStick(
    XrVector2f deadzonedStick,
    float turretStickSensitivity) noexcept
{
    if (!std::isfinite(deadzonedStick.x) || !std::isfinite(deadzonedStick.y)) {
        return XrVector2f{ 0.0f, 0.0f };
    }
    const float magIn = std::sqrt(deadzonedStick.x * deadzonedStick.x + deadzonedStick.y * deadzonedStick.y);
    if (!std::isfinite(magIn) || magIn <= 1e-6f) {
        return XrVector2f{ 0.0f, 0.0f };
    }
    const float sens = std::isfinite(turretStickSensitivity)
        ? std::clamp(turretStickSensitivity, 0.15f, 4.0f)
        : 1.0f;
    const float magOut = std::clamp(std::pow(magIn, 1.45f) * 1.35f * sens, 0.0f, 1.0f);
    const float scale = magOut / magIn;
    return XrVector2f{ deadzonedStick.x * scale, deadzonedStick.y * scale };
}

XrVector2f VRInputMapper::ApplyBf1GamepadAntiDeadzone(
    XrVector2f stick,
    float axialFloor) noexcept
{
    const float floor = std::isfinite(axialFloor) ? std::clamp(axialFloor, 0.0f, 0.90f) : 0.225f;
    auto remapAxis = [floor](float a) -> float {
        if (!std::isfinite(a) || std::abs(a) <= 0.005f) {
            return 0.0f;
        }
        const float sign = (a > 0.0f) ? 1.0f : -1.0f;
        const float mag = std::clamp(floor + (1.0f - floor) * std::abs(a), 0.0f, 1.0f);
        return sign * mag;
    };
    return XrVector2f{ remapAxis(stick.x), remapAxis(stick.y) };
}

float VRInputMapper::ComputeIronSightEyeAlignment(
    const XrPosef& hmdPose,
    const XrVector3f& weaponPos,
    const XrVector3f& weaponForward,
    const XrVector3f& weaponUp) noexcept
{
    auto IsFinite3 = [](const XrVector3f& v) {
        return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
    };
    if (!IsFinite3(hmdPose.position) || !IsFinite3(weaponPos) ||
        !IsFinite3(weaponForward) || !IsFinite3(weaponUp))
    {
        return 0.0f;
    }

    const float fwdLenSq = weaponForward.x * weaponForward.x +
                           weaponForward.y * weaponForward.y +
                           weaponForward.z * weaponForward.z;
    const float upLenSq  = weaponUp.x * weaponUp.x +
                           weaponUp.y * weaponUp.y +
                           weaponUp.z * weaponUp.z;
    if (fwdLenSq < 1e-6f || upLenSq < 1e-6f) {
        return 0.0f;
    }

    const float invFwdLen = 1.0f / std::sqrt(fwdLenSq);
    const float invUpLen  = 1.0f / std::sqrt(upLenSq);
    const XrVector3f wf{ weaponForward.x * invFwdLen, weaponForward.y * invFwdLen, weaponForward.z * invFwdLen };
    const XrVector3f wu{ weaponUp.x * invUpLen,       weaponUp.y * invUpLen,       weaponUp.z * invUpLen };

    const XrVector3f hmdFwd   = RotateVecByQuat(hmdPose.orientation, XrVector3f{ 0.0f, 0.0f, -1.0f });
    const XrVector3f hmdRight = RotateVecByQuat(hmdPose.orientation, XrVector3f{ 1.0f, 0.0f,  0.0f });

    const float fwdDot = hmdFwd.x * wf.x + hmdFwd.y * wf.y + hmdFwd.z * wf.z;
    if (fwdDot <= 0.35f) {
        return 0.0f;
    }

    // Iron-sight line sits ~7.5cm above palm grip along weaponUp
    const XrVector3f sightOrigin{
        weaponPos.x + wu.x * 0.075f,
        weaponPos.y + wu.y * 0.075f,
        weaponPos.z + wu.z * 0.075f
    };

    const XrVector3f leftEye{
        hmdPose.position.x - hmdRight.x * 0.032f,
        hmdPose.position.y - hmdRight.y * 0.032f,
        hmdPose.position.z - hmdRight.z * 0.032f
    };
    const XrVector3f rightEye{
        hmdPose.position.x + hmdRight.x * 0.032f,
        hmdPose.position.y + hmdRight.y * 0.032f,
        hmdPose.position.z + hmdRight.z * 0.032f
    };

    auto EyePerpDist = [&](const XrVector3f& eye) -> float {
        const float vx = eye.x - sightOrigin.x;
        const float vy = eye.y - sightOrigin.y;
        const float vz = eye.z - sightOrigin.z;
        // Projection along weaponForward: negative = eye behind rear sight; reject > 0.35m in front
        const float tAlong = vx * wf.x + vy * wf.y + vz * wf.z;
        if (tAlong > 0.35f) {
            return 1e6f;
        }
        const float px = vx - wf.x * tAlong;
        const float py = vy - wf.y * tAlong;
        const float pz = vz - wf.z * tAlong;
        return std::sqrt(px * px + py * py + pz * pz);
    };

    const float dPerp = std::min(EyePerpDist(leftEye), EyePerpDist(rightEye));
    if (dPerp >= 0.24f) {
        return 0.0f;
    }

    auto SmoothStep01 = [](float x) -> float {
        const float t = std::clamp(x, 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };

    const float distFactor = SmoothStep01((0.24f - dPerp) / (0.24f - 0.065f));
    const float fwdFactor  = SmoothStep01((fwdDot - 0.35f) / 0.45f);
    return std::clamp(distFactor * fwdFactor, 0.0f, 1.0f);
}

XrPosef VRInputMapper::ApplyWeaponErgonomicOffset(const XrPosef& baseAimPose, const VRConfig& cfg) {
    VRConfig safeCfg = cfg;
    safeCfg.Sanitize();

    const XMVECTOR qBase = SafeNormalizeQuaternion(baseAimPose.orientation);
    const XMMATRIX baseRot = XMMatrixRotationQuaternion(qBase);

    // Local translation offset in OpenXR right-handed controller frame (+X Right, +Y Up, -Z Forward)
    const XMVECTOR localOffset = XMVectorSet(
        safeCfg.weaponPosOffsetRight,
        safeCfg.weaponPosOffsetUp,
        -safeCfg.weaponPosOffsetForward,
        0.0f);
    const XMVECTOR worldOffset = XMVector3TransformNormal(localOffset, baseRot);
    const XrVector3f offsetDelta = math::XMToXrVector3(worldOffset);

    // Local ergonomic angular offset (Pitch about +X, Yaw about +Y, Roll about +Z)
    const float pitchRad = safeCfg.weaponAimPitchOffsetDeg * kDegToRad;
    const float yawRad   = safeCfg.weaponAimYawOffsetDeg   * kDegToRad;
    const float rollRad  = safeCfg.weaponAimRollOffsetDeg  * kDegToRad;

    const XMMATRIX localRot =
        XMMatrixRotationZ(rollRad) *
        XMMatrixRotationX(pitchRad) *
        XMMatrixRotationY(yawRad);

    // DirectXMath row-vector convention: v_world = v_local * localRot * baseRot
    const XMMATRIX effectiveRot = localRot * baseRot;
    const XMVECTOR qEffective = XMQuaternionNormalize(XMQuaternionRotationMatrix(effectiveRot));

    XrPosef out{};
    out.orientation = math::XMToXrQuaternion(qEffective);
    out.position = XrVector3f{
        baseAimPose.position.x + offsetDelta.x,
        baseAimPose.position.y + offsetDelta.y,
        baseAimPose.position.z + offsetDelta.z
    };
    return out;
}

float VRInputMapper::ComputeOneHandedMassFactor(int32_t activeWeaponClass, float oneHandedWeightDamping) {
    if (!std::isfinite(oneHandedWeightDamping) || oneHandedWeightDamping <= 0.0f) {
        return 0.0f;
    }
    const float damping = std::clamp(oneHandedWeightDamping, 0.0f, 2.5f);
    float baseMass = 1.00f;
    switch (activeWeaponClass) {
    case 19: // LMG
        baseMass = 1.45f;
        break;
    case 20: // Sniper
    case 3:  // AT
        baseMass = 1.25f;
        break;
    case 18: // SMG
        baseMass = 0.72f;
        break;
    default: // Rifles, Shotguns, unknown two-handed long guns
        baseMass = 1.00f;
        break;
    }
    return baseMass * damping;
}

XrVector3f VRInputMapper::WorldToBodyLocal(const XrPosef& hmdPose, const XrVector3f& handPos) {
    const float yaw = ExtractYawRadians(hmdPose.orientation);
    const float cosY = std::cos(yaw);
    const float sinY = std::sin(yaw);

    // OpenXR right-handed Y-up (-Z forward) horizontal body frame:
    //   horizontalRight   = ( cosY, 0, -sinY)
    //   horizontalForward = (-sinY, 0, -cosY)
    const float dx = handPos.x - hmdPose.position.x;
    const float dy = handPos.y - hmdPose.position.y;
    const float dz = handPos.z - hmdPose.position.z;

    const float localRight   =  dx * cosY - dz * sinY;
    const float localUp      =  dy;
    const float localForward = -dx * sinY - dz * cosY;

    return XrVector3f{ localRight, localUp, localForward };
}

BodyZone VRInputMapper::ClassifyRightGripBodyZone(const XrPosef& hmdPose, const XrVector3f& rightHandPos) {
    const XrVector3f local = WorldToBodyLocal(hmdPose, rightHandPos);
    const float x = local.x;   // +Right, -Left
    const float y = local.y;   // +Up, -Down
    const float fwd = local.z; // +Front, -Behind

    const float distToHmd = std::sqrt(x * x + y * y + fwd * fwd);

    // 1. Face / Mask Zone: within 20cm in front of HMD -> ToggleGasMask ('T')
    if (distToHmd < 0.20f && fwd > -0.05f) {
        return BodyZone::FaceMask;
    }

    // 2. Right Shoulder Zone (widened slightly for PICO 4 inside-out tracking):
    //    behind / above right shoulder -> SwitchPrimaryWeapon ('1')
    //    Keep clean separation from sternum/pectoral Chest zone (even when controller is pressed flat against chest under HMD).
    if (x >= 0.08f && x <= 0.62f &&
        y >= -0.22f && y <= 0.42f &&
        fwd >= -0.52f &&
        ((y > -0.14f && fwd <= 0.06f) || fwd <= -0.10f || (x >= 0.28f && fwd <= 0.02f)))
    {
        return BodyZone::RightShoulder;
    }

    // 3. Left Hip OR Right Hip Holster Zone (Wave 5.2 tightened forward reach <= +0.14m so
    //    reaching forward-downward for dropped ground weapons cleanly classifies as WorldPointing):
    //    waist (-0.45m..-0.92m), |x| in [0.14m..0.55m], fwd in [-0.35m..+0.14m] -> SwitchSecondaryWeapon ('2')
    if (y <= -0.45f && y >= -0.92f &&
        std::abs(x) >= 0.14f && std::abs(x) <= 0.55f &&
        fwd >= -0.35f && fwd <= 0.14f)
    {
        return (x < 0.0f) ? BodyZone::LeftHipHolster : BodyZone::RightHipHolster;
    }

    // 4. Chest Zone: -0.14m..-0.48m below HMD, in front of torso (fwd down to -0.09m accounts for HMD lenses
    //    projecting ~8-11cm ahead of the sternum when pressing controller directly against chest) -> Grenade / Gadget 1 / Gadget 2
    if (y <= -0.14f && y >= -0.48f &&
        std::abs(x) <= 0.34f &&
        fwd >= -0.09f && fwd <= 0.40f)
    {
        return BodyZone::Chest;
    }

    // 5. Default: World Pointing / Interact / Vehicle
    return BodyZone::WorldPointing;
}

XrVector3f VRInputMapper::ComputeDefaultForegripAnchor(const XrPosef& rightHandPose, float forwardOffsetMeters) {
    const XrVector3f rightForward = RotateVecByQuat(rightHandPose.orientation, XrVector3f{ 0.0f, 0.0f, -1.0f });
    return XrVector3f{
        rightHandPose.position.x + rightForward.x * forwardOffsetMeters,
        rightHandPose.position.y + rightForward.y * forwardOffsetMeters,
        rightHandPose.position.z + rightForward.z * forwardOffsetMeters
    };
}

bool VRInputMapper::ComputeTwoHandedBasis(
    const XrPosef& rightHandPose,
    const XrVector3f& leftHandPos,
    XrVector3f& outForward,
    XrVector3f& outUp,
    XrVector3f& outRight,
    XrQuaternionf& outWeaponOrientation)
{
    const XMVECTOR rPos = math::XrVector3ToXM(rightHandPose.position);
    const XMVECTOR lPos = math::XrVector3ToXM(leftHandPos);
    const XMVECTOR diff = XMVectorSubtract(lPos, rPos);
    const float distSq = XMVectorGetX(XMVector3LengthSq(diff));
    if (!std::isfinite(distSq) || distSq < 1e-6f) {
        return false;
    }

    const XMVECTOR fwd = XMVector3Normalize(diff);

    // Extract right-hand up & right vectors so weapon preserves natural right-hand roll
    const XMVECTOR qRight = SafeNormalizeQuaternion(rightHandPose.orientation);
    const XMMATRIX rightRot = XMMatrixRotationQuaternion(qRight);
    const XMVECTOR rhRight = XMVector3Normalize(rightRot.r[0]);
    const XMVECTOR rhUp    = XMVector3Normalize(rightRot.r[1]);

    // Right-handed Y-up -Z forward: cross(forward, up) = right, cross(right, forward) = up
    // Hardened 1e-4f pole threshold prevents roll discontinuities at steep/vertical aim angles.
    XMVECTOR right = XMVector3Cross(fwd, rhUp);
    XMVECTOR up{};
    if (XMVectorGetX(XMVector3LengthSq(right)) < 1e-4f) {
        up = XMVector3Cross(rhRight, fwd);
        if (XMVectorGetX(XMVector3LengthSq(up)) < 1e-6f) {
            const XMVECTOR worldUp = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
            const XMVECTOR worldRight = XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f);
            const XMVECTOR fallbackRight = XMVector3Cross(fwd, worldUp);
            if (XMVectorGetX(XMVector3LengthSq(fallbackRight)) < 1e-4f) {
                up = XMVector3Normalize(XMVector3Cross(worldRight, fwd));
            } else {
                up = XMVector3Normalize(XMVector3Cross(XMVector3Normalize(fallbackRight), fwd));
            }
        } else {
            up = XMVector3Normalize(up);
        }
        right = XMVector3Normalize(XMVector3Cross(fwd, up));
    } else {
        right = XMVector3Normalize(right);
        up = XMVector3Normalize(XMVector3Cross(right, fwd));
    }

    // Orthonormal rotation matrix with local +X = right, +Y = up, +Z = -forward (OpenXR -Z forward)
    const XMVECTOR back = XMVectorNegate(fwd);
    const XMMATRIX basisMat(
        XMVectorSetW(right, 0.0f),
        XMVectorSetW(up,    0.0f),
        XMVectorSetW(back,  0.0f),
        XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f));

    const XMVECTOR weaponQuat = XMQuaternionNormalize(XMQuaternionRotationMatrix(basisMat));

    outForward = math::XMToXrVector3(fwd);
    outUp      = math::XMToXrVector3(up);
    outRight   = math::XMToXrVector3(right);
    outWeaponOrientation = math::XMToXrQuaternion(weaponQuat);
    return true;
}

float VRInputMapper::ComputeStanceHeightCompensation(
    bool isPhysicalCrouching,
    bool isButtonProne,
    float standingGameEyeHeightMeters,
    float currentGameEyeHeightMeters,
    float physicalHeadDropMeters)
{
    if (!std::isfinite(standingGameEyeHeightMeters) || !std::isfinite(currentGameEyeHeightMeters)) {
        return 0.0f;
    }

    const float safePhysicalDrop = std::isfinite(physicalHeadDropMeters)
        ? std::clamp(physicalHeadDropMeters, 0.0f, 1.45f)
        : 0.0f;

    const float engineDrop = standingGameEyeHeightMeters - currentGameEyeHeightMeters;
    const float crouchComp = (isPhysicalCrouching && (!isButtonProne || safePhysicalDrop > 1e-4f))
        ? std::clamp(engineDrop, 0.0f, 0.65f)
        : 0.0f;

    // Wave 13.2: Smoothly cancel physical squat/sit drop as Frostbite lowers eye height into prone
    // (< 1.00m -> <= 0.42m), preventing physical crouch/chair offset from subtracting a second time
    // below vanilla prone height (~0.25m) and pushing the camera underground.
    constexpr float kProneBlendStartEyeMeters = 1.00f;
    constexpr float kProneBlendFullEyeMeters  = 0.42f;
    const float proneBlend = std::clamp(
        (kProneBlendStartEyeMeters - currentGameEyeHeightMeters) /
            (kProneBlendStartEyeMeters - kProneBlendFullEyeMeters),
        0.0f,
        1.0f);

    if (proneBlend <= 0.0f) {
        return crouchComp;
    }
    return crouchComp + (safePhysicalDrop - crouchComp) * proneBlend;
}

uint16_t VRInputMapper::GetDefaultVirtualKey(GameplayAction action) {
    switch (action) {
    case GameplayAction::SwitchPrimaryWeapon:          return '1';
    case GameplayAction::SwitchSecondaryWeapon:        return '2';
    case GameplayAction::EquipGadget1:                 return '3';
    case GameplayAction::EquipGadget2:                 return '4';
    case GameplayAction::EquipOrThrowGrenade:          return 'G';
    case GameplayAction::ToggleGasMask:                return 'T';
    case GameplayAction::InteractOrEnterVehicle:       return 'E';
    case GameplayAction::ExitVehicle:                  return 'E';
    case GameplayAction::MeleeAttack:                  return 'F';
    case GameplayAction::EquipMeleeWeapon:             return 'F';
    case GameplayAction::ToggleBigMap:                 return 'M';
    case GameplayAction::PauseMenu:                    return 0x1B; // VK_ESCAPE
    case GameplayAction::RecenterHmdAndStandingHeight: return 0;
    case GameplayAction::JumpVault:                    return 0x20; // VK_SPACE
    case GameplayAction::Reload:                       return 'R';
    case GameplayAction::ToggleFireMode:               return 'V';
    case GameplayAction::SpotTarget:                   return 'Q';
    case GameplayAction::ToggleCrouch:                 return 0xA2; // VK_LCONTROL
    case GameplayAction::ToggleProne:                  return 'Z';
    case GameplayAction::ToggleDebugHud:               return 0;
    case GameplayAction::CycleVehicleSeat:             return 0;
    case GameplayAction::SwitchVehicleFireType:        return 'F';
    case GameplayAction::SelectVehicleSlot1:           return '1';
    case GameplayAction::SelectVehicleSlot2:           return '2';
    case GameplayAction::SelectVehicleSlot3:           return '3';
    case GameplayAction::SelectVehicleSlot4:           return '4';
    case GameplayAction::NextVehicleSeat:              return 0;
    case GameplayAction::PrevOrDriverVehicleSeat:      return 0;
    case GameplayAction::None:
    default:
        return 0;
    }
}

void VRInputMapper::StepHoldButton(
    HoldButtonState& state,
    bool currentlyDown,
    float dt,
    float longThresholdSec,
    bool& outShortRelease,
    bool& outLongTrigger)
{
    outShortRelease = false;
    outLongTrigger = false;

    if (currentlyDown) {
        if (!state.isDown) {
            state.isDown = true;
            state.heldSeconds = dt;
            state.longTriggered = false;
        } else {
            state.heldSeconds += dt;
        }

        if (!state.longTriggered && state.heldSeconds >= longThresholdSec) {
            state.longTriggered = true;
            outLongTrigger = true;
        }
    } else if (state.isDown) {
        if (!state.longTriggered) {
            outShortRelease = true;
        }
        state.isDown = false;
        state.heldSeconds = 0.0f;
        state.longTriggered = false;
    }
}

VRInputFrameOutput VRInputMapper::Update(const VRInputFrameInput& input, const VRConfig& config) {
    VRConfig safeCfg = config;
    safeCfg.Sanitize();

    const float dt = (std::isfinite(input.deltaTimeSeconds) && input.deltaTimeSeconds > 0.0f)
        ? std::min(input.deltaTimeSeconds, 5.0f)
        : 0.0f;

    VRInputFrameOutput out{};

    auto EmitAction = [&](GameplayAction action) {
        if (action != GameplayAction::None) {
            out.triggeredActions.push_back(action);
        }
    };

    auto EmitHaptic = [&](xr::WeaponHapticKind kind) {
        out.hapticEvents.push_back(kind);
    };

    // =========================================================================
    // 0. Seat Mode Classification, Grip States & Base Effective Right Weapon Pose
    // =========================================================================
    const bool inControlledVehicleSeat =
        input.inMountedWeapon ||
        input.inVehicleDriver ||
        input.inIndirectArtillery ||
        input.inHoverAirshipPilot ||
        input.inFixedWingPilot ||
        input.inCavalryRider;
    const bool inAnyVehicleSeat =
        input.inVehicleOrTurret ||
        inControlledVehicleSeat ||
        input.inVehiclePassenger6DoF;
    const bool isInfantryPassenger6DoF =
        input.inVehiclePassenger6DoF && !inControlledVehicleSeat;
    const bool suppressInfantryBodyZones =
        inControlledVehicleSeat || (input.inVehicleOrTurret && !input.inVehiclePassenger6DoF);
    const bool inOpenPintleSpadeGrip =
        input.inMountedWeapon &&
        !input.isMountedWeaponDamped &&
        !input.inVehicleDriver &&
        !input.inIndirectArtillery &&
        !input.inHoverAirshipPilot &&
        !input.inFixedWingPilot &&
        !input.inCavalryRider;

    const bool rightGripNow = m_rightGripDown
        ? (input.rightInput.grip >= kRightGripReleaseThreshold)
        : (input.rightInput.grip > kRightGripPressThreshold);
    const bool leftGripNow = m_leftGripDown
        ? (input.leftInput.grip >= kForegripReleaseThreshold)
        : (input.leftInput.grip > kForegripGrabThreshold);

    const bool rightAimValid  = input.rightAimPose.isActive  && input.rightAimPose.isPoseValid;
    const bool rightGripValid = input.rightHandPose.isActive && input.rightHandPose.isPoseValid;
    const bool leftHandValid  = input.leftHandPose.isActive  && input.leftHandPose.isPoseValid;
    const bool rightWeaponValid = rightAimValid || rightGripValid;

    // Handheld weapons, W4 passenger firearms, and Trench Periscope / Binoculars share the natural
    // pistol/handgun grip posture (0.0 deg extra pitch on top of active calibrated runtime/controller preset).
    const float extraWeaponPitchDeg = inOpenPintleSpadeGrip
        ? safeCfg.mountedWeaponPitchOffsetDeg
        : 0.0f;

    float resolvedBasePitchDeg = kDefaultNaturalBarrelPitchDeg;
    if (std::isfinite(input.rightInput.naturalBarrelPitchDeg) &&
        std::abs(input.rightInput.naturalBarrelPitchDeg - kDefaultNaturalBarrelPitchDeg) > 1e-4f)
    {
        resolvedBasePitchDeg = input.rightInput.naturalBarrelPitchDeg;
    } else if (rightWeaponValid) {
        const xr::HandPoseState& srcState = rightGripValid ? input.rightHandPose : input.rightAimPose;
        if (std::isfinite(srcState.naturalBarrelPitchDeg)) {
            resolvedBasePitchDeg = srcState.naturalBarrelPitchDeg;
        }
    }

    XrPosef rawRightWeaponPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    if (rightWeaponValid) {
        rawRightWeaponPose = BuildBaseRightWeaponPose(
            input.rightHandPose,
            input.rightAimPose,
            safeCfg,
            extraWeaponPitchDeg,
            resolvedBasePitchDeg);
    }

    // =========================================================================
    // 1. Left Stick Locomotion & Seat-Local Vehicle Driving
    // =========================================================================
    const XrVector2f rawLeftStick = input.leftInput.thumbstick;
    const float rawLeftStickLen = std::sqrt(rawLeftStick.x * rawLeftStick.x + rawLeftStick.y * rawLeftStick.y);
    const XrVector2f deadzonedLeftStick = ApplyRadialDeadzone(rawLeftStick, kStickRadialDeadzone);

    if (inControlledVehicleSeat) {
        if (leftGripNow) {
            m_cavalrySprintLatched = false;
            // Left Grip Chord active: mute seat-local driving & WASD movement completely
            out.vehicleDriveStick = XrVector2f{ 0.0f, 0.0f };
            out.moveHmdLocal      = XrVector2f{ 0.0f, 0.0f };
            out.moveWorldDir      = XrVector3f{ 0.0f, 0.0f, 0.0f };
            out.moveW = out.moveS = out.moveA = out.moveD = false;
            out.cavalrySprintHeld = false;
        } else {
            // Raw seat-local driving / carriage movement (NEVER rotated by HMD head-look yaw)
            // D4 Fixed-Wing Aircraft: square-gate left stick so 45-degree diagonal delivers 100% rudder + 100% throttle.
            const XrVector2f seatDriveStick = input.inFixedWingPilot
                ? MapCircularStickToSquareGate(deadzonedLeftStick, kAircraftSquareGateRimSaturation)
                : deadzonedLeftStick;
            out.vehicleDriveStick = seatDriveStick;
            out.moveHmdLocal      = seatDriveStick;
            out.moveWorldDir.x    = seatDriveStick.x;
            out.moveWorldDir.y    = 0.0f;
            out.moveWorldDir.z    = -seatDriveStick.y;
            out.moveW = (out.moveHmdLocal.y >  kMoveKeyThreshold);
            out.moveS = (out.moveHmdLocal.y < -kMoveKeyThreshold);
            out.moveD = (out.moveHmdLocal.x >  kMoveKeyThreshold);
            out.moveA = (out.moveHmdLocal.x < -kMoveKeyThreshold);
            if (!input.inCavalryRider || rawLeftStick.y < 0.05f || rawLeftStickLen < 0.25f) {
                m_cavalrySprintLatched = false;
            } else if (input.leftInput.thumbstickClick && rawLeftStick.y >= 0.15f) {
                m_cavalrySprintLatched = true;
            }
            out.cavalrySprintHeld =
                input.inCavalryRider &&
                std::isfinite(rawLeftStickLen) &&
                (rawLeftStick.y >= -0.15f) &&
                ((rawLeftStickLen > safeCfg.autoSprintStickThreshold) || m_cavalrySprintLatched);
        }
        out.autoSprintHeld = false;
    } else if (isInfantryPassenger6DoF) {
        // W4 Open Infantry Passenger (Sidecar / Scout Car / Heavy Bomber Repair Cabin):
        // seated passenger has zero locomotion movement and zero auto-sprint.
        out.vehicleDriveStick = XrVector2f{ 0.0f, 0.0f };
        out.moveHmdLocal      = XrVector2f{ 0.0f, 0.0f };
        out.moveWorldDir      = XrVector3f{ 0.0f, 0.0f, 0.0f };
        out.moveW = out.moveS = out.moveA = out.moveD = false;
        out.autoSprintHeld    = false;
    } else if (inAnyVehicleSeat) {
        // Generic vehicle fallback (e.g. D4/D5 stubs): seat-local movement, zero auto-sprint leak.
        out.vehicleDriveStick = deadzonedLeftStick;
        out.moveHmdLocal      = deadzonedLeftStick;
        out.moveWorldDir.x    = deadzonedLeftStick.x;
        out.moveWorldDir.y    = 0.0f;
        out.moveWorldDir.z    = -deadzonedLeftStick.y;
        out.moveW = (out.moveHmdLocal.y >  kMoveKeyThreshold);
        out.moveS = (out.moveHmdLocal.y < -kMoveKeyThreshold);
        out.moveD = (out.moveHmdLocal.x >  kMoveKeyThreshold);
        out.moveA = (out.moveHmdLocal.x < -kMoveKeyThreshold);
        out.autoSprintHeld    = false;
    } else {
        out.vehicleDriveStick = XrVector2f{ 0.0f, 0.0f };
        out.moveHmdLocal      = deadzonedLeftStick;
        const float hmdYaw = input.hmdPoseValid ? ExtractYawRadians(input.hmdPose.orientation) : 0.0f;
        const float cosY = std::cos(hmdYaw);
        const float sinY = std::sin(hmdYaw);

        // horizontalRight = (cosY, 0, -sinY), horizontalForward = (-sinY, 0, -cosY)
        out.moveWorldDir.x = out.moveHmdLocal.x * cosY - out.moveHmdLocal.y * sinY;
        out.moveWorldDir.y = 0.0f;
        out.moveWorldDir.z = -out.moveHmdLocal.x * sinY - out.moveHmdLocal.y * cosY;

        out.moveW = (out.moveHmdLocal.y >  kMoveKeyThreshold);
        out.moveS = (out.moveHmdLocal.y < -kMoveKeyThreshold);
        out.moveD = (out.moveHmdLocal.x >  kMoveKeyThreshold);
        out.moveA = (out.moveHmdLocal.x < -kMoveKeyThreshold);

        // Outer-ring auto-sprint: pure infantry only (disabled in all vehicle seats)
        out.autoSprintHeld =
            std::isfinite(rawLeftStickLen) &&
            (rawLeftStickLen > safeCfg.autoSprintStickThreshold) &&
            (rawLeftStick.y >= -0.25f) &&
            !input.isIronSightAiming;
    }

    // =========================================================================
    // 2. D3/D4 Downward Bomb Sight, Right Trigger (Fire) & Left Trigger (Gunstock / Optical Scope)
    // =========================================================================
    {
        const bool bombSightEligible =
            input.inHoverAirshipPilot && input.airshipBombSlotActive && input.hmdPoseValid;
        const float hmdPitchDeg = bombSightEligible ? ExtractPitchDegrees(input.hmdPose.orientation) : 0.0f;
        m_airshipBombSightLatched = UpdateAirshipDownwardBombSightLatch(
            m_airshipBombSightLatched,
            bombSightEligible,
            hmdPitchDeg,
            kAirshipBombSightEngagePitchDeg,
            kAirshipBombSightReleasePitchDeg);
        out.airshipDownwardBombSightActive = m_airshipBombSightLatched;
    }

    const bool prevFire = m_fireDown;
    m_fireDown = m_fireDown
        ? (input.rightInput.trigger >= kTriggerReleaseThreshold)
        : (input.rightInput.trigger > kTriggerPressThreshold);
    out.fireHeld = m_fireDown;
    out.fireJustPressed = (m_fireDown && !prevFire);

    const bool prevStabilizeAim = m_stabilizeAimDown;
    m_stabilizeAimDown = m_stabilizeAimDown
        ? (input.leftInput.trigger >= kTriggerReleaseThreshold)
        : (input.leftInput.trigger > kTriggerPressThreshold);
    out.stabilizeAimHeld = m_stabilizeAimDown;
    const bool leftTriggerJustPressed = (m_stabilizeAimDown && !prevStabilizeAim);

    if (input.inFixedWingPilot && !input.isWarPigeon3P) {
        const bool aircraftBombEligible = input.aircraftBombSlotActive;
        m_aircraftBombSightLatched = UpdateAircraftDownwardBombSightLatch(
            m_aircraftBombSightLatched,
            aircraftBombEligible,
            out.stabilizeAimHeld);
        out.aircraftDownwardBombSightActive = m_aircraftBombSightLatched;
    } else {
        m_aircraftBombSightLatched = false;
        out.aircraftDownwardBombSightActive = false;
    }

    if (input.isWarPigeon3P) {
        out.opticalScopeActive     = false;
        out.engineSecondaryUseHeld = out.stabilizeAimHeld;
        out.virtualGunstockActive  = out.stabilizeAimHeld;
    } else if (input.inFixedWingPilot) {
        if (input.aircraftBombSlotActive) {
            out.opticalScopeActive     = false;
            out.engineSecondaryUseHeld = out.aircraftDownwardBombSightActive;
        } else {
            out.opticalScopeActive     = (input.mountedWeaponHasOpticalScope && out.stabilizeAimHeld);
            out.engineSecondaryUseHeld = out.stabilizeAimHeld;
        }
        out.virtualGunstockActive  = out.stabilizeAimHeld;
    } else if (input.inCavalryRider) {
        out.opticalScopeActive     = false;
        out.engineSecondaryUseHeld = input.inCavalryMeleeWeapon ? false : out.stabilizeAimHeld;
        out.virtualGunstockActive  = out.stabilizeAimHeld;
    } else if (inControlledVehicleSeat) {
        out.opticalScopeActive     = (input.mountedWeaponHasOpticalScope && out.stabilizeAimHeld);
        out.engineSecondaryUseHeld = out.opticalScopeActive || out.airshipDownwardBombSightActive;
        out.virtualGunstockActive  = out.stabilizeAimHeld;
    } else if (m_stabilizeAimDown) {
        if (!suppressInfantryBodyZones && input.isFirearmEquipped) {
            // Infantry & W4 passenger firearm: pure VR Virtual Gunstock (suppresses engine RMB ADS)
            out.opticalScopeActive     = false;
            out.virtualGunstockActive  = true;
            out.engineSecondaryUseHeld = false;
        } else {
            out.opticalScopeActive     = false;
            out.virtualGunstockActive  = !suppressInfantryBodyZones && !input.isOneHandedWeapon;
            out.engineSecondaryUseHeld = true;
        }
    } else {
        out.opticalScopeActive     = false;
        out.virtualGunstockActive  = false;
        out.engineSecondaryUseHeld = false;
    }

    // =========================================================================
    // 3. Two-Handed Foregrip State Machine, One-Handed Weight Inertia & Virtual Gunstock
    // =========================================================================
    const bool bothHandsValid = rightWeaponValid && leftHandValid;
    // Disable rifle foregrip (leftPos - rightPos) on Trench Periscope so two side-by-side hands never twist aim 90 deg sideways
    const bool effectiveAllowForegrip = input.allowTwoHandedForegrip && !input.isTrenchPeriscopeOrBinoculars;
    const XrVector3f& rightPalmPos = rightGripValid ? input.rightHandPose.pose.position : input.rightAimPose.pose.position;
    const bool periscopeTwoHandStabilize =
        !suppressInfantryBodyZones &&
        input.isTrenchPeriscopeOrBinoculars &&
        bothHandsValid &&
        (input.leftInput.grip > 0.50f) &&
        (Distance3(input.leftHandPose.pose.position, rightPalmPos) <= 0.42f);

    const XrVector3f foregripAnchor = input.hasForegripAnchor
        ? input.foregripAnchorPos
        : ComputeDefaultForegripAnchor(rawRightWeaponPose);
    out.foregrip.foregripAnchorStagePos = foregripAnchor;

    const float distToForegrip = bothHandsValid
        ? Distance3(input.leftHandPose.pose.position, foregripAnchor)
        : 999.0f;
    out.foregrip.distanceToAnchorMeters = distToForegrip;

    const bool wasTwoHanded = m_isTwoHandedGripping;
    const bool allowSeatForegrip = !suppressInfantryBodyZones || (input.inCavalryRider && input.inCavalryRifleWeapon);
    if (!allowSeatForegrip) {
        // Wave 5 / Wave 12: Do NOT run infantry foregrip snap in controlled vehicle seats;
        // tripod spade-grips are reported explicitly via mountedLeftGripHeld / mountedRightGripHeld.
        // W4 Open Infantry Passenger & Wave 15 D5 Cavalry Rifle keep full 2H foregrip!
        m_isTwoHandedGripping = false;
    } else if (!m_isTwoHandedGripping) {
        if (effectiveAllowForegrip &&
            bothHandsValid &&
            input.leftInput.grip > kForegripGrabThreshold &&
            distToForegrip <= safeCfg.foregripSnapRadiusMeters)
        {
            m_isTwoHandedGripping = true;
        }
    } else {
        // Never force-detach by distance while Left Grip stays held — release ONLY on
        // Left Grip release (< 0.35), weapon switch to 1H, or tracking loss.
        if (!effectiveAllowForegrip ||
            !bothHandsValid ||
            input.leftInput.grip < kForegripReleaseThreshold)
        {
            m_isTwoHandedGripping = false;
        }
    }

    out.foregrip.isTwoHandedGripping = m_isTwoHandedGripping;
    out.foregrip.snapEvent    = (!wasTwoHanded && m_isTwoHandedGripping);
    out.foregrip.releaseEvent = (wasTwoHanded && !m_isTwoHandedGripping);
    out.foregrip.showProximityHintRing =
        !suppressInfantryBodyZones &&
        effectiveAllowForegrip &&
        bothHandsValid &&
        !m_isTwoHandedGripping &&
        (distToForegrip <= safeCfg.foregripHintRadiusMeters);

    if (out.foregrip.snapEvent) {
        EmitHaptic(xr::WeaponHapticKind::ForegripSnap);
    } else if (out.foregrip.releaseEvent) {
        EmitHaptic(xr::WeaponHapticKind::ForegripRelease);
    }

    // Wave 11.3: Pure trigger-gated optical scope activation (zero proximity auto-open):
    //   - Trench Periscope / Binoculars: hold EITHER Left Trigger OR Right Trigger to enter dual-tube view;
    //   - All Magnified Firearm Scopes: require Two-Handed Gripping + Left Trigger held to enter single-eye scope view.
    // Evaluated BEFORE weapon pose smoothing so high-magnification angular damping locks 100% coaxially onto BOTH
    // FrostbiteGameRendererHook's optical lens camera AND ClientWeapon::m_shootSpace!
    if (m_periscopeSpotCooldownSec > 0.0f) {
        m_periscopeSpotCooldownSec = std::max(0.0f, m_periscopeSpotCooldownSec - dt);
    }
    if (!suppressInfantryBodyZones && !input.inPauseMenu && !input.isWeaponReloading && rightWeaponValid) {
        if (input.isTrenchPeriscopeOrBinoculars) {
            m_sniperScopeActive = false;
            m_periscopeScopeActive = (out.stabilizeAimHeld || out.fireHeld);
            out.engineSecondaryUseHeld = false; // Never trigger vanilla 2D FadeToBlack overlay
            if (m_periscopeScopeActive) {
                out.infantryOpticalEyeMask = 3u;
                out.virtualGunstockActive = true;
                out.autoSprintHeld = false;
                if ((out.fireJustPressed || leftTriggerJustPressed) && m_periscopeSpotCooldownSec <= 0.0f) {
                    EmitAction(GameplayAction::SpotTarget);
                    m_periscopeSpotCooldownSec = 0.20f;
                }
            }
        } else if (input.hasMagnifiedRifleScope) {
            m_periscopeScopeActive = false;
            const bool wantRifleScope = m_isTwoHandedGripping && bothHandsValid && out.stabilizeAimHeld;
            uint8_t chosenEye = m_lastAimingEyeIdx;
            if (wantRifleScope && (input.hmdPoseValid || input.hasStereoEyePoses)) {
                XrVector3f rawCheckFwd = RotateVecByQuat(rawRightWeaponPose.orientation, XrVector3f{ 0.0f, 0.0f, -1.0f });
                XrVector3f rawCheckUp  = RotateVecByQuat(rawRightWeaponPose.orientation, XrVector3f{ 0.0f, 1.0f,  0.0f });
                XrVector3f tmpFwd{}, tmpUp{}, tmpRight{};
                XrQuaternionf tmpQuat{};
                if (ComputeTwoHandedBasis(rawRightWeaponPose, input.leftHandPose.pose.position, tmpFwd, tmpUp, tmpRight, tmpQuat)) {
                    rawCheckFwd = tmpFwd;
                    rawCheckUp  = tmpUp;
                }

                XrVector3f lEye = input.leftEyeStagePos;
                XrVector3f rEye = input.rightEyeStagePos;
                if (!input.hasStereoEyePoses) {
                    const XrVector3f hmdRight = input.hmdPoseValid
                        ? RotateVecByQuat(input.hmdPose.orientation, XrVector3f{ 1.0f, 0.0f, 0.0f })
                        : XrVector3f{ 1.0f, 0.0f, 0.0f };
                    lEye = XrVector3f{
                        input.hmdPose.position.x - hmdRight.x * 0.032f,
                        input.hmdPose.position.y - hmdRight.y * 0.032f,
                        input.hmdPose.position.z - hmdRight.z * 0.032f
                    };
                    rEye = XrVector3f{
                        input.hmdPose.position.x + hmdRight.x * 0.032f,
                        input.hmdPose.position.y + hmdRight.y * 0.032f,
                        input.hmdPose.position.z + hmdRight.z * 0.032f
                    };
                }

                chosenEye = bf1::FrostbiteWeaponBridge::PickClosestAimingEyeForScope(
                    XMFLOAT3(lEye.x, lEye.y, lEye.z),
                    XMFLOAT3(rEye.x, rEye.y, rEye.z),
                    XMFLOAT3(rawRightWeaponPose.position.x, rawRightWeaponPose.position.y, rawRightWeaponPose.position.z),
                    XMFLOAT3(rawCheckFwd.x, rawCheckFwd.y, rawCheckFwd.z),
                    XMFLOAT3(rawCheckUp.x, rawCheckUp.y, rawCheckUp.z),
                    m_lastAimingEyeIdx,
                    m_sniperScopeActive);
            }
            m_lastAimingEyeIdx = chosenEye;
            m_sniperScopeActive = wantRifleScope;
            out.dominantAimingEyeIndex = chosenEye;
            if (m_sniperScopeActive) {
                out.infantryOpticalEyeMask = (chosenEye == 0u) ? 1u : 2u;
                out.sniperBreathHoldActive = (rawLeftStickLen < 0.25f);
                out.virtualGunstockActive = true;
                out.engineSecondaryUseHeld = false;
                out.autoSprintHeld = false;
            }
        } else {
            m_sniperScopeActive = false;
            m_periscopeScopeActive = false;
        }
    } else {
        m_sniperScopeActive = false;
        m_periscopeScopeActive = false;
    }

    const bool highMagOpticalSmoothing = (out.infantryOpticalEyeMask != 0u);
    float highMagRotHz = highMagOpticalSmoothing
        ? std::clamp(22.0f / std::clamp(input.opticalMagnification, 2.0f, 12.0f), 3.2f, 7.5f)
        : 1e6f;
    if (highMagOpticalSmoothing && periscopeTwoHandStabilize) {
        highMagRotHz *= 0.65f;
    }

    // Apply frame-rate-independent exponential inertia smoothing (one-handed long-gun weight)
    // and/or Left-Trigger Virtual Gunstock low-pass stabilization to effectiveRightWeaponPose.
    XrPosef effectiveRightWeaponPose = rawRightWeaponPose;
    if (!rightWeaponValid) {
        m_hasSmoothedWeaponPose = false;
        m_hasSmoothedTwoHandedRot = false;
    } else {
        const XrQuaternionf targetRot = math::XMToXrQuaternion(SafeNormalizeQuaternion(rawRightWeaponPose.orientation));
        const XrVector3f targetPos = rawRightWeaponPose.position;

        if (!m_hasSmoothedWeaponPose || Distance3(m_smoothedWeaponPos, targetPos) > 1.5f) {
            m_smoothedWeaponPos = targetPos;
            m_smoothedWeaponRot = targetRot;
            m_hasSmoothedWeaponPose = true;
        } else {
            const bool cavalryMeleeDamping = input.inCavalryRider && input.inCavalryMeleeWeapon;
            const bool applyInfantryOrCavRifleDamping =
                (!suppressInfantryBodyZones || (input.inCavalryRider && input.inCavalryRifleWeapon)) &&
                !input.isOneHandedWeapon &&
                !m_isTwoHandedGripping &&
                (safeCfg.oneHandedWeightDamping > 0.001f);
            const bool applyWeightDamping = cavalryMeleeDamping || applyInfantryOrCavRifleDamping;
            const bool applyVirtualGunstock =
                (out.virtualGunstockActive && (safeCfg.virtualGunstockStrength > 0.001f)) ||
                highMagOpticalSmoothing;

            if (!applyWeightDamping && !applyVirtualGunstock) {
                // 1:1 tracking (pistols, two-handed gripping without virtual gunstock, or damping=0)
                m_smoothedWeaponPos = targetPos;
                m_smoothedWeaponRot = targetRot;
            } else {
                float rotHz = 1e6f;
                float posHz = 1e6f;

                if (cavalryMeleeDamping) {
                    const float dampScale = std::clamp(safeCfg.oneHandedWeightDamping, 0.45f, 2.50f);
                    if (input.inCavalryLanceWeapon) {
                        rotHz = std::min(rotHz, 5.5f / dampScale);
                        posHz = std::min(posHz, 12.5f / dampScale);
                    } else {
                        rotHz = std::min(rotHz, 9.5f / dampScale);
                        posHz = std::min(posHz, 18.0f / dampScale);
                    }
                } else if (applyInfantryOrCavRifleDamping) {
                    const float mass = std::max(0.05f, ComputeOneHandedMassFactor(input.activeWeaponClass, safeCfg.oneHandedWeightDamping));
                    rotHz = std::min(rotHz, 13.5f / mass);
                    posHz = std::min(posHz, 22.0f / mass);
                }
                if (out.virtualGunstockActive && safeCfg.virtualGunstockStrength > 0.001f) {
                    const float strength = safeCfg.virtualGunstockStrength;
                    rotHz = std::min(rotHz, 45.0f - 34.0f * strength);
                    posHz = std::min(posHz, 50.0f - 36.0f * strength);
                }
                if (highMagOpticalSmoothing) {
                    rotHz = std::min(rotHz, highMagRotHz);
                    posHz = std::min(posHz, 16.0f);
                }

                const float alphaRot = (dt > 0.0f) ? (1.0f - std::exp(-rotHz * dt)) : 1.0f;
                const float alphaPos = (dt > 0.0f) ? (1.0f - std::exp(-posHz * dt)) : 1.0f;
                m_smoothedWeaponPos = LerpVec3(m_smoothedWeaponPos, targetPos, alphaPos);
                m_smoothedWeaponRot = SlerpQuatShortestArc(m_smoothedWeaponRot, targetRot, alphaRot);
            }
        }

        effectiveRightWeaponPose.position = m_smoothedWeaponPos;
        effectiveRightWeaponPose.orientation = m_smoothedWeaponRot;
    }

    out.effectiveRightWeaponPose = effectiveRightWeaponPose;
    out.effectiveRightWeaponPoseValid = rightWeaponValid;

    const bool wasLanceChargeCoolingDown = (m_cavalryLanceChargeCooldownSec > 0.0f);
    if (m_cavalryLanceChargeCooldownSec > 0.0f) {
        m_cavalryLanceChargeCooldownSec = std::max(0.0f, m_cavalryLanceChargeCooldownSec - dt);
    }
    if (!out.stabilizeAimHeld) {
        m_cavalryLanceChargeNeedsRelease = false;
    }

    // Wave 16: D5 Cavalry Lance Impale Charge (枪尖大致朝前 + 冲刺状态 + 长按 LT 持续维持；松开 LT 立即结束进入冷却)
    if (input.inCavalryRider && input.inCavalryLanceWeapon) {
        if (wasLanceChargeCoolingDown && m_cavalryLanceChargeCooldownSec <= 0.0f) {
            EmitHaptic(xr::WeaponHapticKind::ForegripSnap);
        }

        XrVector3f horseFwdStage{ 0.0f, 0.0f, -1.0f };
        if (input.hasCavalryHorseForwardStage) {
            horseFwdStage = input.cavalryHorseForwardStage;
        } else if (input.hmdPoseValid) {
            horseFwdStage = RotateVecByQuat(input.hmdPose.orientation, XrVector3f{ 0.0f, 0.0f, -1.0f });
        }
        // Wave 16.1: 按真实视觉 2.5m 长枪枪尖向量（手柄握把/虎口轴，相对枪管前向轴上扬 +38°）判定端枪冲刺扇区！
        DirectX::XMFLOAT3 lanceTipStage(0.0f, 1.0f, 0.0f);
        if (rightWeaponValid) {
            const XrVector3f barrelFwdStage =
                RotateVecByQuat(effectiveRightWeaponPose.orientation, XrVector3f{ 0.0f, 0.0f, -1.0f });
            const XrVector3f barrelUpStage =
                RotateVecByQuat(effectiveRightWeaponPose.orientation, XrVector3f{ 0.0f, 1.0f, 0.0f });
            lanceTipStage = bf1::FrostbiteWeaponBridge::ComputeCavalryLanceTipDirectionFromXrAxes(
                DirectX::XMFLOAT3(barrelFwdStage.x, barrelFwdStage.y, barrelFwdStage.z),
                DirectX::XMFLOAT3(barrelUpStage.x, barrelUpStage.y, barrelUpStage.z));
        }
        const bool couchedStart = bf1::FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            lanceTipStage,
            DirectX::XMFLOAT3(horseFwdStage.x, 0.0f, horseFwdStage.z),
            kCavalryLanceCouchMaxYawDeg,
            kCavalryLanceCouchMaxPitchDeg,
            kCavalryLanceCouchMinPitchDeg);
        const bool couchedContinue = bf1::FrostbiteWeaponBridge::IsCavalryLanceCouchedForwardPose(
            lanceTipStage,
            DirectX::XMFLOAT3(horseFwdStage.x, 0.0f, horseFwdStage.z),
            kCavalryLanceContinueMaxYawDeg,
            kCavalryLanceContinueMaxPitchDeg,
            kCavalryLanceContinueMinPitchDeg);

        const bool sprintAndForwardStart =
            out.cavalrySprintHeld &&
            (out.vehicleDriveStick.y >= 0.20f);
        const bool sprintAndForwardKeep =
            out.cavalrySprintHeld &&
            (out.vehicleDriveStick.y >= 0.15f);

        if (!m_cavalryLanceChargeActive) {
            if ((leftTriggerJustPressed || out.stabilizeAimHeld) &&
                !m_cavalryLanceChargeNeedsRelease &&
                m_cavalryLanceChargeCooldownSec <= 0.0f &&
                sprintAndForwardStart &&
                couchedStart)
            {
                m_cavalryLanceChargeActive = true;
                m_cavalryLanceChargeTimerSec = kCavalryLanceChargeDurationSeconds;
                EmitHaptic(xr::WeaponHapticKind::Shotgun);
            }
        } else {
            m_cavalryLanceChargeTimerSec = std::max(0.0f, m_cavalryLanceChargeTimerSec - dt);
            const bool keepCharging =
                out.stabilizeAimHeld &&
                sprintAndForwardKeep &&
                couchedContinue &&
                (m_cavalryLanceChargeTimerSec > 0.0f);
            if (!keepCharging) {
                const float usedFrac = std::clamp(
                    1.0f - (m_cavalryLanceChargeTimerSec / kCavalryLanceChargeDurationSeconds),
                    0.25f,
                    1.0f);
                m_cavalryLanceChargeCooldownDurSec = kCavalryLanceChargeCooldownSeconds * usedFrac;
                m_cavalryLanceChargeCooldownSec = m_cavalryLanceChargeCooldownDurSec;
                if (out.stabilizeAimHeld) {
                    m_cavalryLanceChargeNeedsRelease = true;
                }
                m_cavalryLanceChargeActive = false;
                m_cavalryLanceChargeTimerSec = 0.0f;
            }
        }

        out.cavalryLanceChargeActive = m_cavalryLanceChargeActive;
        // 长按维持 BF1 原生 Zoom / LT 输入；松开 LT 即刻退出端枪冲刺！
        out.engineSecondaryUseHeld = m_cavalryLanceChargeActive;

        if (m_cavalryLanceChargeActive) {
            out.showLanceChargeRing = true;
            out.lanceChargeRingIsCooldown = false;
            out.lanceChargeRingProgress = std::clamp(
                m_cavalryLanceChargeTimerSec / kCavalryLanceChargeDurationSeconds,
                0.0f,
                1.0f);
            out.lanceChargeRingAlpha = 1.0f;
        } else if (m_cavalryLanceChargeCooldownSec > 0.0f) {
            out.showLanceChargeRing = true;
            out.lanceChargeRingIsCooldown = true;
            out.lanceChargeRingProgress = std::clamp(
                1.0f - (m_cavalryLanceChargeCooldownSec / std::max(0.10f, m_cavalryLanceChargeCooldownDurSec)),
                0.0f,
                1.0f);
            out.lanceChargeRingAlpha = 0.72f;
        } else {
            out.showLanceChargeRing = false;
            out.lanceChargeRingIsCooldown = false;
            out.lanceChargeRingProgress = 1.0f;
            out.lanceChargeRingAlpha = 0.0f;
        }
    } else {
        m_cavalryLanceChargeActive = false;
        m_cavalryLanceChargeTimerSec = 0.0f;
        m_cavalryLanceChargeNeedsRelease = false;
        out.cavalryLanceChargeActive = false;
        out.showLanceChargeRing = false;
        out.lanceChargeRingIsCooldown = false;
        out.lanceChargeRingProgress = 1.0f;
        out.lanceChargeRingAlpha = 0.0f;
    }

    if (m_isTwoHandedGripping && bothHandsValid) {
        XrVector3f rawFwd{}, rawUp{}, rawRight{};
        XrQuaternionf rawTwoHandedQuat{ 0.0f, 0.0f, 0.0f, 1.0f };
        if (ComputeTwoHandedBasis(
                effectiveRightWeaponPose,
                input.leftHandPose.pose.position,
                rawFwd,
                rawUp,
                rawRight,
                rawTwoHandedQuat))
        {
            if ((out.virtualGunstockActive && safeCfg.virtualGunstockStrength > 0.001f) || highMagOpticalSmoothing) {
                if (!m_hasSmoothedTwoHandedRot) {
                    m_smoothedTwoHandedRot = rawTwoHandedQuat;
                    m_hasSmoothedTwoHandedRot = true;
                } else {
                    float gsRotHz = (safeCfg.virtualGunstockStrength > 0.001f)
                        ? (45.0f - 34.0f * safeCfg.virtualGunstockStrength)
                        : 1e6f;
                    if (highMagOpticalSmoothing) {
                        gsRotHz = std::min(gsRotHz, highMagRotHz);
                    }
                    const float alphaRot = (dt > 0.0f) ? (1.0f - std::exp(-gsRotHz * dt)) : 1.0f;
                    m_smoothedTwoHandedRot = SlerpQuatShortestArc(m_smoothedTwoHandedRot, rawTwoHandedQuat, alphaRot);
                }
                out.foregrip.twoHandedWeaponOrientation = m_smoothedTwoHandedRot;
                out.foregrip.barrelForward = RotateVecByQuat(m_smoothedTwoHandedRot, XrVector3f{ 0.0f, 0.0f, -1.0f });
                out.foregrip.barrelUp      = RotateVecByQuat(m_smoothedTwoHandedRot, XrVector3f{ 0.0f, 1.0f,  0.0f });
                out.foregrip.barrelRight   = RotateVecByQuat(m_smoothedTwoHandedRot, XrVector3f{ 1.0f, 0.0f,  0.0f });
            } else {
                m_smoothedTwoHandedRot = rawTwoHandedQuat;
                m_hasSmoothedTwoHandedRot = true;
                out.foregrip.barrelForward = rawFwd;
                out.foregrip.barrelUp      = rawUp;
                out.foregrip.barrelRight   = rawRight;
                out.foregrip.twoHandedWeaponOrientation = rawTwoHandedQuat;
            }

            // Align virtual 1P left hand onto the weapon foregrip along the live two-handed barrel axis
            const float anchorDistFromRight = std::clamp(
                Distance3(foregripAnchor, effectiveRightWeaponPose.position),
                0.14f,
                0.55f);
            out.foregrip.alignedLeftHandPose.orientation = out.foregrip.twoHandedWeaponOrientation;
            out.foregrip.alignedLeftHandPose.position = XrVector3f{
                effectiveRightWeaponPose.position.x + out.foregrip.barrelForward.x * anchorDistFromRight,
                effectiveRightWeaponPose.position.y + out.foregrip.barrelForward.y * anchorDistFromRight,
                effectiveRightWeaponPose.position.z + out.foregrip.barrelForward.z * anchorDistFromRight
            };
        }
    } else {
        m_hasSmoothedTwoHandedRot = false;
        if (rightWeaponValid) {
            out.foregrip.barrelForward = RotateVecByQuat(effectiveRightWeaponPose.orientation, XrVector3f{ 0.0f, 0.0f, -1.0f });
            out.foregrip.barrelUp      = RotateVecByQuat(effectiveRightWeaponPose.orientation, XrVector3f{ 0.0f, 1.0f,  0.0f });
            out.foregrip.barrelRight   = RotateVecByQuat(effectiveRightWeaponPose.orientation, XrVector3f{ 1.0f, 0.0f,  0.0f });
            out.foregrip.twoHandedWeaponOrientation = effectiveRightWeaponPose.orientation;
            out.foregrip.alignedLeftHandPose = input.leftHandPose.pose;
        }
    }

    // =========================================================================
    // 4. Right/Left Grip Body Zones, Chest Pull-Away Grenade & Tripod Spade-Grips
    // =========================================================================
    const XrVector3f bodyZoneHandPos = rightGripValid
        ? input.rightHandPose.pose.position
        : input.rightAimPose.pose.position;

    if (input.hmdPoseValid && rightWeaponValid) {
        out.currentRightHandZone = ClassifyRightGripBodyZone(input.hmdPose, bodyZoneHandPos);
    } else {
        out.currentRightHandZone = BodyZone::WorldPointing;
    }

    // Subtle hover haptic on rising entry into any non-WorldPointing body zone (infantry, W4 passenger, or Cavalry Chest)
    const bool hoverZoneEligible =
        (!suppressInfantryBodyZones && out.currentRightHandZone != BodyZone::WorldPointing) ||
        (input.inCavalryRider && out.currentRightHandZone == BodyZone::Chest);
    if (hoverZoneEligible && out.currentRightHandZone != m_prevRightHandZone) {
        out.bodyZoneHoverEvent = true;
        EmitHaptic(xr::WeaponHapticKind::BodyZoneHover);
    }
    m_prevRightHandZone = out.currentRightHandZone;

    const bool prevRightGripDown = m_rightGripDown;
    const bool prevLeftGripDown  = m_leftGripDown;

    if (suppressInfantryBodyZones) {
        if (!input.inCavalryRider) {
            m_rightChestGrenadeArmed = false;
            m_leftChestGrenadeArmed = false;
        }
        m_rightGripStartedInChest = false;
        m_rightChestStickLatched = false;
        m_rightChestGadgetSelected = false;
        m_rightGripStartedInWorld = false;
        m_rightPickupHapticFired = false;
        m_leftGripStartedInWorld = false;
        m_leftGripHeldSeconds = 0.0f;
        m_leftPickupHapticFired = false;
    }

    // --- 4a. Right Grip ---
    if (rightGripNow && !m_rightGripDown) {
        m_rightGripDown = true;
        m_rightGripHeldSeconds = dt;
        m_rightGripVehicleExitTriggered = false;
        m_rightGripStartedInFaceMask = (out.currentRightHandZone == BodyZone::FaceMask);
        m_rightGripStartedInChest = (out.currentRightHandZone == BodyZone::Chest);
        m_rightChestStickLatched = false;
        m_rightChestGadgetSelected = false;
        m_rightGripStartedInWorld = false;
        m_rightPickupHapticFired = false;
        m_rightVehicleChordTriggeredThisHold = false;

        if (!suppressInfantryBodyZones) {
            switch (out.currentRightHandZone) {
            case BodyZone::RightShoulder:
                EmitAction(GameplayAction::SwitchPrimaryWeapon);
                out.bodyZoneSelectEvent = true;
                EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                break;
            case BodyZone::LeftHipHolster:
            case BodyZone::RightHipHolster:
                EmitAction(GameplayAction::SwitchSecondaryWeapon);
                out.bodyZoneSelectEvent = true;
                EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                break;
            case BodyZone::FaceMask:
                EmitAction(GameplayAction::ToggleGasMask);
                out.bodyZoneSelectEvent = true;
                EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                break;
            case BodyZone::Chest:
                if (input.rightInput.thumbstick.y > kStickZoneAxisThreshold) {
                    EmitAction(GameplayAction::EquipGadget1);
                    out.bodyZoneSelectEvent = true;
                    EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                    m_rightChestGadgetSelected = true;
                    m_rightChestStickLatched = true;
                    m_rightChestGrenadeArmed = false;
                } else if (input.rightInput.thumbstick.y < -kStickZoneAxisThreshold) {
                    EmitAction(GameplayAction::EquipGadget2);
                    out.bodyZoneSelectEvent = true;
                    EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                    m_rightChestGadgetSelected = true;
                    m_rightChestStickLatched = true;
                    m_rightChestGrenadeArmed = false;
                } else if (input.hmdPoseValid && rightWeaponValid) {
                    // Wave 5: Arm Right-Hand Chest Grenade (canceled automatically if Right Stick selects Gadget 1/2 while held)
                    m_rightChestGrenadeArmed = true;
                    m_rightChestGrabBodyLocal = WorldToBodyLocal(input.hmdPose, bodyZoneHandPos);
                    EmitHaptic(xr::WeaponHapticKind::BodyZoneHover);
                }
                break;
            case BodyZone::WorldPointing:
            default:
                // Never emit 'E' Interact/Enter or world weapon pickup inside any vehicle (including W4 passenger)
                if (!inAnyVehicleSeat) {
                    EmitAction(GameplayAction::InteractOrEnterVehicle);
                    m_rightGripStartedInWorld = true;
                    if (m_rightGripHeldSeconds >= kWorldPickupHoldSeconds) {
                        out.worldPickupHoldActive = true;
                        m_rightPickupHapticFired = true;
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                    }
                }
                break;
            }
        }
        // Inside vehicle/emplacement: ExitVehicle is unified on long-press B (>= 0.55s);
        // Right Grip NEVER triggers ExitVehicle (short-tap in FaceMask without chord toggles GasMask on release).
    } else if (rightGripNow && m_rightGripDown) {
        m_rightGripHeldSeconds += dt;
        const bool inChestChordContext =
            !suppressInfantryBodyZones &&
            (m_rightGripStartedInChest || out.currentRightHandZone == BodyZone::Chest);
        if (inChestChordContext) {
            const float chestStickY = input.rightInput.thumbstick.y;
            if (!m_rightChestStickLatched && chestStickY > kStickZoneAxisThreshold) {
                EmitAction(GameplayAction::EquipGadget1);
                out.bodyZoneSelectEvent = true;
                EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                m_rightGripStartedInChest = true;
                m_rightChestGadgetSelected = true;
                m_rightChestStickLatched = true;
                m_rightChestGrenadeArmed = false;
                m_rightGripStartedInWorld = false;
            } else if (!m_rightChestStickLatched && chestStickY < -kStickZoneAxisThreshold) {
                EmitAction(GameplayAction::EquipGadget2);
                out.bodyZoneSelectEvent = true;
                EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                m_rightGripStartedInChest = true;
                m_rightChestGadgetSelected = true;
                m_rightChestStickLatched = true;
                m_rightChestGrenadeArmed = false;
                m_rightGripStartedInWorld = false;
            } else if (m_rightChestStickLatched && std::abs(chestStickY) < kStickZoneResetThreshold) {
                m_rightChestStickLatched = false;
            }
        }

        if (!suppressInfantryBodyZones && m_rightChestGrenadeArmed && !m_rightChestGadgetSelected) {
            if (input.hmdPoseValid && rightWeaponValid) {
                const XrVector3f curLocal = WorldToBodyLocal(input.hmdPose, bodyZoneHandPos);
                if (Distance3(curLocal, m_rightChestGrabBodyLocal) >= safeCfg.chestGrenadePullDistanceMeters) {
                    EmitAction(GameplayAction::EquipOrThrowGrenade);
                    out.bodyZoneSelectEvent = true;
                    EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                    m_rightChestGrenadeArmed = false;
                }
            } else {
                m_rightChestGrenadeArmed = false;
            }
        } else if (!inAnyVehicleSeat &&
                   m_rightGripStartedInWorld &&
                   m_rightGripHeldSeconds >= kWorldPickupHoldSeconds)
        {
            out.worldPickupHoldActive = true;
            if (!m_rightPickupHapticFired) {
                m_rightPickupHapticFired = true;
                EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
            }
        }
    } else if (!rightGripNow && m_rightGripDown) {
        if (suppressInfantryBodyZones &&
            m_rightGripStartedInFaceMask &&
            !m_rightVehicleChordTriggeredThisHold &&
            m_rightGripHeldSeconds < kLongPressExitVehicleSeconds)
        {
            // Short-tap (< 0.55s) in FaceMask zone (without using slot chord) toggles gas mask cleanly.
            EmitAction(GameplayAction::ToggleGasMask);
            out.bodyZoneSelectEvent = true;
            EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
        }
        // Releasing Right Grip before crossing pull distance silently cancels chest grenade.
        m_rightChestGrenadeArmed = false;
        m_rightGripStartedInChest = false;
        m_rightChestStickLatched = false;
        m_rightChestGadgetSelected = false;
        m_rightGripDown = false;
        m_rightGripHeldSeconds = 0.0f;
        m_rightGripVehicleExitTriggered = false;
        m_rightGripStartedInFaceMask = false;
        m_rightGripStartedInWorld = false;
        m_rightPickupHapticFired = false;
        m_rightVehicleChordTriggeredThisHold = false;
    }

    // --- 4b. Free Left Hand Chest Pull-Away Grenade & WorldPointing Weapon Pickup Hold ---
    if (m_isTwoHandedGripping || periscopeTwoHandStabilize) {
        m_leftChestGrenadeArmed = false;
        m_leftGripStartedInWorld = false;
        m_leftGripHeldSeconds = 0.0f;
        m_leftPickupHapticFired = false;
    } else if (!suppressInfantryBodyZones) {
        if (leftGripNow && !m_leftGripDown) {
            m_leftGripStartedInWorld = false;
            m_leftGripHeldSeconds = 0.0f;
            m_leftPickupHapticFired = false;

            if (input.hmdPoseValid && leftHandValid) {
                const BodyZone leftZone = ClassifyRightGripBodyZone(input.hmdPose, input.leftHandPose.pose.position);
                if (leftZone == BodyZone::Chest) {
                    m_leftChestGrenadeArmed = true;
                    m_leftChestGrabBodyLocal = WorldToBodyLocal(input.hmdPose, input.leftHandPose.pose.position);
                    EmitHaptic(xr::WeaponHapticKind::BodyZoneHover);
                } else if (!inAnyVehicleSeat && leftZone != BodyZone::FaceMask) {
                    // Wave 5.2: Free Left Hand only has Chest (grenade) vs World pickup — never hijacked by hip/shoulder.
                    m_leftGripStartedInWorld = true;
                    m_leftGripHeldSeconds = dt;
                    if (m_leftGripHeldSeconds >= kWorldPickupHoldSeconds) {
                        out.worldPickupHoldActive = true;
                        m_leftPickupHapticFired = true;
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                    }
                }
            }
        } else if (leftGripNow && m_leftGripDown) {
            if (m_leftChestGrenadeArmed) {
                if (input.hmdPoseValid && leftHandValid) {
                    const XrVector3f curLocal = WorldToBodyLocal(input.hmdPose, input.leftHandPose.pose.position);
                    if (Distance3(curLocal, m_leftChestGrabBodyLocal) >= safeCfg.chestGrenadePullDistanceMeters) {
                        EmitAction(GameplayAction::EquipOrThrowGrenade);
                        out.bodyZoneSelectEvent = true;
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                        m_leftChestGrenadeArmed = false;
                    }
                } else {
                    m_leftChestGrenadeArmed = false;
                }
            } else if (!inAnyVehicleSeat && m_leftGripStartedInWorld) {
                m_leftGripHeldSeconds += dt;
                if (m_leftGripHeldSeconds >= kWorldPickupHoldSeconds) {
                    out.worldPickupHoldActive = true;
                    if (!m_leftPickupHapticFired) {
                        m_leftPickupHapticFired = true;
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                    }
                }
            }
        } else if (!leftGripNow && m_leftGripDown) {
            // Releasing Left Grip before crossing pull distance silently cancels chest grenade.
            m_leftChestGrenadeArmed = false;
            m_leftGripStartedInWorld = false;
            m_leftGripHeldSeconds = 0.0f;
            m_leftPickupHapticFired = false;
        }
    }
    m_leftGripDown = leftGripNow;

    out.chestGrenadeArmed = (m_rightChestGrenadeArmed || m_leftChestGrenadeArmed);

    // Wave 5.2: 0.00s immediate pre-alignment hand output (0=None, 1=Right, 2=Left; prefer free Left if both held)
    if (!inAnyVehicleSeat) {
        if (leftGripNow && m_leftGripStartedInWorld && !m_isTwoHandedGripping && !periscopeTwoHandStabilize && !m_leftChestGrenadeArmed) {
            out.worldPickupPreAlignHand = 2;
        } else if (rightGripNow && m_rightGripStartedInWorld && !m_rightChestGrenadeArmed) {
            out.worldPickupPreAlignHand = 1;
        } else {
            out.worldPickupPreAlignHand = 0;
        }
    } else {
        out.worldPickupPreAlignHand = 0;
    }

    // --- 4c. Tripod / Non-Damped Mounted MG Spade-Grip Hold Flags ---
    if (inOpenPintleSpadeGrip) {
        out.mountedLeftGripHeld  = leftGripNow  && leftHandValid;
        out.mountedRightGripHeld = rightGripNow && rightWeaponValid && !m_rightGripStartedInFaceMask;
    } else {
        out.mountedLeftGripHeld  = false;
        out.mountedRightGripHeld = false;
    }

    // --- 4d. Wave 12: Grip + Stick 4-Way Vehicle Modifier Chords (Zero L3/R3 Dependency) ---
    const float rStickX = input.rightInput.thumbstick.x;
    const float rStickY = input.rightInput.thumbstick.y;

    // Right Grip Chord (inControlledVehicleSeat, excluding W1_OpenPintle spade-grip gunners):
    //   Up=Slot1, Down=Slot2, Right=Slot3, Left=Slot4
    if (inControlledVehicleSeat && !inOpenPintleSpadeGrip && rightGripNow) {
        out.vehicleRightChordHeld = true;
        const uint8_t rDir = ClassifyChordStickDirection(
            input.rightInput.thumbstick, kVehicleChordEngageThreshold);
        const float rMaxAxis = (std::isfinite(rStickX) && std::isfinite(rStickY))
            ? std::max(std::abs(rStickX), std::abs(rStickY))
            : 0.0f;

        if (!m_rightVehicleChordLatched) {
            if (rDir != 0u) {
                GameplayAction slotAction = GameplayAction::None;
                switch (rDir) {
                case 1u: slotAction = GameplayAction::SelectVehicleSlot1; break; // Up
                case 3u: slotAction = GameplayAction::SelectVehicleSlot2; break; // Down
                case 2u: slotAction = GameplayAction::SelectVehicleSlot3; break; // Right
                case 4u: slotAction = GameplayAction::SelectVehicleSlot4; break; // Left
                default: break;
                }
                if (slotAction != GameplayAction::None) {
                    EmitAction(slotAction);
                    EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                    m_rightVehicleChordLatched = true;
                    m_rightVehicleChordLatchedDir = rDir;
                    m_rightVehicleChordTriggeredThisHold = true;
                }
            }
        } else if (rMaxAxis < kVehicleChordResetThreshold) {
            m_rightVehicleChordLatched = false;
            m_rightVehicleChordLatchedDir = 0u;
        }

        out.vehicleRightChordDir = (rDir != 0u)
            ? rDir
            : (m_rightVehicleChordLatched ? m_rightVehicleChordLatchedDir : 0u);
    } else {
        out.vehicleRightChordHeld = false;
        out.vehicleRightChordDir = 0u;
        m_rightVehicleChordLatched = false;
        m_rightVehicleChordLatchedDir = 0u;
    }

    // Left Grip Chord (inControlledVehicleSeat OR free Left Grip in W4 passenger):
    //   Up=SpotTarget, Right=NextVehicleSeat, Left=PrevOrDriverVehicleSeat,
    //   Down (<= -0.50f continuous, controlled seats only)=vehicleSelfRepairHeld
    {
        const bool w4LeftChordEligible =
            isInfantryPassenger6DoF &&
            leftGripNow &&
            !m_isTwoHandedGripping &&
            !periscopeTwoHandStabilize &&
            !m_leftChestGrenadeArmed;
        const bool cavalryRifleTwoHandLock = input.inCavalryRider && m_isTwoHandedGripping;
        const bool leftChordActive =
            !cavalryRifleTwoHandLock &&
            ((inControlledVehicleSeat && leftGripNow) || w4LeftChordEligible);

        if (leftChordActive) {
            out.vehicleLeftChordHeld = true;
            const float lStickX = input.leftInput.thumbstick.x;
            const float lStickY = input.leftInput.thumbstick.y;
            const bool lFinite = std::isfinite(lStickX) && std::isfinite(lStickY);
            const float lMaxAxis = lFinite ? std::max(std::abs(lStickX), std::abs(lStickY)) : 0.0f;

            const bool repairStickHeld =
                inControlledVehicleSeat &&
                lFinite &&
                (lStickY <= kVehicleSelfRepairStickThreshold) &&
                (std::abs(lStickY) >= std::abs(lStickX));

            if (repairStickHeld) {
                out.vehicleSelfRepairHeld = true;
                out.vehicleLeftChordDir = 3u;
                m_leftVehicleChordLatched = false;
                m_leftVehicleChordLatchedDir = 0u;
                if (!m_leftVehicleSelfRepairWasHeld) {
                    EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                    m_leftVehicleSelfRepairWasHeld = true;
                }
            } else {
                out.vehicleSelfRepairHeld = false;
                m_leftVehicleSelfRepairWasHeld = false;

                const uint8_t lDir = ClassifyChordStickDirection(
                    input.leftInput.thumbstick, kVehicleChordEngageThreshold);

                if (!m_leftVehicleChordLatched) {
                    if (lDir == 1u) {
                        EmitAction(GameplayAction::SpotTarget);
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                        m_leftVehicleChordLatched = true;
                        m_leftVehicleChordLatchedDir = 1u;
                    } else if (lDir == 2u) {
                        EmitAction(GameplayAction::NextVehicleSeat);
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                        m_leftVehicleChordLatched = true;
                        m_leftVehicleChordLatchedDir = 2u;
                    } else if (lDir == 4u) {
                        EmitAction(GameplayAction::PrevOrDriverVehicleSeat);
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                        m_leftVehicleChordLatched = true;
                        m_leftVehicleChordLatchedDir = 4u;
                    }
                } else if (lMaxAxis < kVehicleChordResetThreshold) {
                    m_leftVehicleChordLatched = false;
                    m_leftVehicleChordLatchedDir = 0u;
                }

                const uint8_t activeDir = (lDir == 1u || lDir == 2u || lDir == 4u) ? lDir : 0u;
                out.vehicleLeftChordDir = (activeDir != 0u)
                    ? activeDir
                    : (m_leftVehicleChordLatched ? m_leftVehicleChordLatchedDir : 0u);
            }
        } else {
            out.vehicleLeftChordHeld = false;
            out.vehicleLeftChordDir = 0u;
            out.vehicleSelfRepairHeld = false;
            m_leftVehicleChordLatched = false;
            m_leftVehicleChordLatchedDir = 0u;
            m_leftVehicleSelfRepairWasHeld = false;
        }
    }

    // --- 4e. Wave 13: D5 Cavalry Chest Pull-Away AT Grenade (Coexisting Cleanly with 4-Way Chords) ---
    if (input.inCavalryRider) {
        // Right Hand Chest AT Grenade: arm on Grip press in Chest; cancel immediately if Right 4-way chord triggers.
        if (rightGripNow && !prevRightGripDown) {
            if (!m_rightVehicleChordTriggeredThisHold &&
                out.vehicleRightChordDir == 0u &&
                out.currentRightHandZone == BodyZone::Chest &&
                input.hmdPoseValid && rightWeaponValid)
            {
                m_rightChestGrenadeArmed = true;
                m_rightChestGrabBodyLocal = WorldToBodyLocal(input.hmdPose, bodyZoneHandPos);
                EmitHaptic(xr::WeaponHapticKind::BodyZoneHover);
            } else {
                m_rightChestGrenadeArmed = false;
            }
        } else if (rightGripNow && prevRightGripDown) {
            if (m_rightVehicleChordTriggeredThisHold || out.vehicleRightChordDir != 0u) {
                m_rightChestGrenadeArmed = false;
            } else if (m_rightChestGrenadeArmed) {
                if (input.hmdPoseValid && rightWeaponValid) {
                    const XrVector3f curLocal = WorldToBodyLocal(input.hmdPose, bodyZoneHandPos);
                    if (Distance3(curLocal, m_rightChestGrabBodyLocal) >= safeCfg.chestGrenadePullDistanceMeters) {
                        EmitAction(GameplayAction::EquipOrThrowGrenade);
                        out.bodyZoneSelectEvent = true;
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                        m_rightChestGrenadeArmed = false;
                    }
                } else {
                    m_rightChestGrenadeArmed = false;
                }
            }
        } else {
            m_rightChestGrenadeArmed = false;
        }

        // Free Left Hand Chest AT Grenade: arm on Grip press in Chest; cancel immediately if Left 4-way chord or self-repair triggers.
        if (leftGripNow && !prevLeftGripDown) {
            if (!m_leftVehicleChordLatched &&
                !out.vehicleSelfRepairHeld &&
                out.vehicleLeftChordDir == 0u &&
                input.hmdPoseValid && leftHandValid &&
                ClassifyRightGripBodyZone(input.hmdPose, input.leftHandPose.pose.position) == BodyZone::Chest)
            {
                m_leftChestGrenadeArmed = true;
                m_leftChestGrabBodyLocal = WorldToBodyLocal(input.hmdPose, input.leftHandPose.pose.position);
                EmitHaptic(xr::WeaponHapticKind::BodyZoneHover);
            } else {
                m_leftChestGrenadeArmed = false;
            }
        } else if (leftGripNow && prevLeftGripDown) {
            if (m_leftVehicleChordLatched || out.vehicleSelfRepairHeld || out.vehicleLeftChordDir != 0u) {
                m_leftChestGrenadeArmed = false;
            } else if (m_leftChestGrenadeArmed) {
                if (input.hmdPoseValid && leftHandValid) {
                    const XrVector3f curLocal = WorldToBodyLocal(input.hmdPose, input.leftHandPose.pose.position);
                    if (Distance3(curLocal, m_leftChestGrabBodyLocal) >= safeCfg.chestGrenadePullDistanceMeters) {
                        EmitAction(GameplayAction::EquipOrThrowGrenade);
                        out.bodyZoneSelectEvent = true;
                        EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                        m_leftChestGrenadeArmed = false;
                    }
                } else {
                    m_leftChestGrenadeArmed = false;
                }
            }
        } else {
            m_leftChestGrenadeArmed = false;
        }
    }
    out.chestGrenadeArmed = (m_rightChestGrenadeArmed || m_leftChestGrenadeArmed);

    // --- 4f. Wave 13 / 15: D5 Cavalry Melee Dual Trigger (Swing + RT), Strict Cooldown (0.65s/0.95s) & MC Recharge Bar ---
    if (m_cavalrySwingHoldTimerSec > 0.0f) {
        m_cavalrySwingHoldTimerSec = std::max(0.0f, m_cavalrySwingHoldTimerSec - dt);
    }
    const bool wasCoolingDown = (m_cavalrySwingCooldownSec > 0.0f);
    if (m_cavalrySwingCooldownSec > 0.0f) {
        m_cavalrySwingCooldownSec = std::max(0.0f, m_cavalrySwingCooldownSec - dt);
    }

    if (input.inCavalryRider && input.inCavalryMeleeWeapon) {
        if (wasCoolingDown && m_cavalrySwingCooldownSec <= 0.0f) {
            // Cooldown just hit 100% ready: emit light tactile snap & start post-full bar fade-out
            EmitHaptic(xr::WeaponHapticKind::ForegripSnap);
            m_cavalryMeleeBarFadeTimerSec = kCavalryMeleeBarPostFullFadeSeconds;
        } else if (m_cavalrySwingCooldownSec <= 0.0f && m_cavalryMeleeBarFadeTimerSec > 0.0f) {
            m_cavalryMeleeBarFadeTimerSec = std::max(0.0f, m_cavalryMeleeBarFadeTimerSec - dt);
        }

        const bool rawRtJustPressed = out.fireJustPressed;
        bool swingTriggered = false;
        if (rightWeaponValid) {
            const XrVector3f curRelPos = input.hmdPoseValid
                ? XrVector3f{
                    rightPalmPos.x - input.hmdPose.position.x,
                    rightPalmPos.y - input.hmdPose.position.y,
                    rightPalmPos.z - input.hmdPose.position.z }
                : rightPalmPos;
            const XrQuaternionf& rawHandRot = rightGripValid
                ? input.rightHandPose.pose.orientation
                : input.rightAimPose.pose.orientation;
            const XMVECTOR qCurr = SafeNormalizeQuaternion(rawHandRot);

            if (m_hasPrevCavalryHandSample && dt > 1e-4f && dt < 0.25f) {
                const float linearSpeedMps = Distance3(curRelPos, m_prevCavalryRightHandRelPos) / dt;
                const XMVECTOR qPrev = SafeNormalizeQuaternion(m_prevCavalryRightHandRot);
                const float dotAbs = std::clamp(std::abs(XMVectorGetX(XMQuaternionDot(qPrev, qCurr))), 0.0f, 1.0f);
                const float angularSpeedRadPs = (2.0f * std::acos(dotAbs)) / dt;

                if (std::isfinite(linearSpeedMps) && linearSpeedMps < kCavalrySwingReArmSpeedMps) {
                    m_cavalrySwingReArmed = true;
                }

                if (EvaluateCavalryMeleeSwingTrigger(
                        linearSpeedMps,
                        angularSpeedRadPs,
                        true,
                        rightGripNow,
                        m_cavalrySwingCooldownSec,
                        m_cavalrySwingReArmed))
                {
                    swingTriggered = true;
                }
            }

            m_prevCavalryRightHandRelPos = curRelPos;
            m_prevCavalryRightHandRot = math::XMToXrQuaternion(qCurr);
            m_hasPrevCavalryHandSample = true;
        } else {
            m_hasPrevCavalryHandSample = false;
        }

        if (out.cavalryLanceChargeActive) {
            // Suppress normal melee swings & RT clicks during couched Lance Charge so the impale charge isn't interrupted
            m_cavalrySwingHoldTimerSec = 0.0f;
            out.cavalrySwingFireActive = false;
            out.fireHeld = false;
            out.fireJustPressed = false;
        } else {
            const bool rtMeleeTriggered = rawRtJustPressed && (m_cavalrySwingCooldownSec <= 0.0f);
            bool attackTriggeredNow = false;
            if ((swingTriggered || rtMeleeTriggered) && m_cavalrySwingCooldownSec <= 0.0f) {
                const float cdDur = input.inCavalryLanceWeapon
                    ? kCavalryLanceAttackCooldownSeconds
                    : kCavalrySaberAttackCooldownSeconds;
                m_cavalrySwingHoldTimerSec = kCavalrySwingHoldSeconds;
                m_cavalrySwingCooldownSec = cdDur;
                m_cavalrySwingCooldownDurationSec = cdDur;
                m_cavalryMeleeBarFadeTimerSec = kCavalryMeleeBarPostFullFadeSeconds;
                m_cavalryMeleeEverTriggered = true;
                m_cavalrySwingReArmed = false;
                EmitHaptic(xr::WeaponHapticKind::Shotgun);
                attackTriggeredNow = true;
            }
            out.cavalrySwingFireActive = (m_cavalrySwingHoldTimerSec > 0.0f);
            out.fireHeld = out.cavalrySwingFireActive;
            out.fireJustPressed = attackTriggeredNow;
        }

        if (m_cavalrySwingCooldownSec > 0.0f) {
            out.showMeleeRechargeBar = true;
            out.meleeRechargeProgress = std::clamp(
                1.0f - (m_cavalrySwingCooldownSec / std::max(0.05f, m_cavalrySwingCooldownDurationSec)),
                0.0f,
                1.0f);
            out.meleeRechargeBarAlpha = 1.0f;
        } else if (m_cavalryMeleeEverTriggered && m_cavalryMeleeBarFadeTimerSec > 0.0f) {
            out.showMeleeRechargeBar = true;
            out.meleeRechargeProgress = 1.0f;
            out.meleeRechargeBarAlpha = std::clamp(
                m_cavalryMeleeBarFadeTimerSec / kCavalryMeleeBarPostFullFadeSeconds,
                0.0f,
                1.0f);
        } else {
            out.showMeleeRechargeBar = false;
            out.meleeRechargeProgress = 1.0f;
            out.meleeRechargeBarAlpha = 0.0f;
        }
    } else {
        m_hasPrevCavalryHandSample = false;
        m_cavalrySwingHoldTimerSec = 0.0f;
        m_cavalrySwingReArmed = true;
        m_cavalryMeleeBarFadeTimerSec = 0.0f;
        m_cavalryMeleeEverTriggered = false;
        out.cavalrySwingFireActive = false;
        out.showMeleeRechargeBar = false;
        out.meleeRechargeProgress = 1.0f;
        out.meleeRechargeBarAlpha = 0.0f;
    }

    // =========================================================================
    // 5. Right Stick: D4 Flight Stick / D5 Cavalry / D3 Airship Altitude / D2-W2-W3 Turret Aim / Snap Turn & Spot
    // =========================================================================
    const XrVector2f deadzonedRightStick = ApplyRadialDeadzone(input.rightInput.thumbstick, kStickRadialDeadzone);

    if (out.vehicleRightChordHeld) {
        // Right Grip Chord active: mute turret aim, airship altitude, snap turn, and spot target
        out.turretAimStick      = XrVector2f{ 0.0f, 0.0f };
        out.airshipAltitudeAxis = 0.0f;
        m_snapTurnLatched       = false;
        m_spotLatched           = false;
    } else if (input.inFixedWingPilot) {
        // D4 Fixed-Wing Aircraft & 3P War Pigeon:
        //   Smooth flight-stick response curve (pitch + roll) with ZERO 0.40x LT attenuation
        //   so pilots retain 100% elevator/aileron authority while aiming through gunsight or bombsight.
        out.turretAimStick      = ShapeAircraftFlightStick(deadzonedRightStick);
        out.airshipAltitudeAxis = 0.0f;
        m_snapTurnLatched       = false;
        m_spotLatched           = false;
    } else if (input.inCavalryRider) {
        // D5 Cavalry Rider:
        //   Right hand spatial pointing owns 360-degree saddle aim; keep Right Stick quiet.
        out.turretAimStick      = XrVector2f{ 0.0f, 0.0f };
        out.airshipAltitudeAxis = 0.0f;
        m_snapTurnLatched       = false;
        m_spotLatched           = false;
    } else if (input.inHoverAirshipPilot) {
        // D3 Hover Airship Pilot:
        //   - Normal flight: Right Stick Y drives vertical altitude axis [-1..1]
        //   - Holding LT in 11 deg call-in binoculars (opticalScopeActive): Right Stick aims with 0.40x fine-aim
        if (out.opticalScopeActive) {
            XrVector2f aimStick = ShapeDampedTurretStick(deadzonedRightStick, safeCfg.turretStickSensitivity);
            aimStick.x *= 0.40f;
            aimStick.y *= 0.40f;
            out.turretAimStick      = aimStick;
            out.airshipAltitudeAxis = 0.0f;
        } else {
            out.turretAimStick      = XrVector2f{ 0.0f, 0.0f };
            out.airshipAltitudeAxis = std::clamp(deadzonedRightStick.y, -1.0f, 1.0f);
        }
        m_snapTurnLatched = false;
        m_spotLatched     = false;
    } else if (inControlledVehicleSeat && (input.isMountedWeaponDamped || input.inIndirectArtillery)) {
        // D2 Combat Driver, W2 Damped Gunner, W3 Indirect Artillery:
        //   Shaped damped turret/reticle aim with 0.40x fine-aim scaling when Left Trigger is held.
        XrVector2f aimStick = ShapeDampedTurretStick(deadzonedRightStick, safeCfg.turretStickSensitivity);
        if (out.stabilizeAimHeld) {
            aimStick.x *= 0.40f;
            aimStick.y *= 0.40f;
        }
        out.turretAimStick      = aimStick;
        out.airshipAltitudeAxis = 0.0f;
        m_snapTurnLatched       = false;
        m_spotLatched           = false;
    } else if (input.inVehicleDriver) {
        // D1 Transport Driver (Scout Car / Motorcycle / Armored Car / Boat):
        //   Relies on 6DoF HMD free-look; keep Right Stick quiet (no snap turn, no accidental SpotTarget).
        out.turretAimStick      = XrVector2f{ 0.0f, 0.0f };
        out.airshipAltitudeAxis = 0.0f;
        m_snapTurnLatched       = false;
        m_spotLatched           = false;
    } else {
        out.turretAimStick      = XrVector2f{ 0.0f, 0.0f };
        out.airshipAltitudeAxis = 0.0f;

        const bool suppressSnapForChestGadget =
            !suppressInfantryBodyZones &&
            m_rightGripDown &&
            (m_rightGripStartedInChest || out.currentRightHandZone == BodyZone::Chest) &&
            (std::abs(rStickY) > 0.30f);

        // In DirectXMath right-handed +Y-up space, (0,0,-1) * RotY(theta) = (-sin(theta), 0, -cos(theta)):
        // negative theta turns clockwise toward +X (RIGHT); positive theta turns CCW toward -X (LEFT).
        if (!m_snapTurnLatched && !suppressSnapForChestGadget) {
            if (std::abs(rStickX) > kSnapTurnEngageThreshold) {
                const float sign = (rStickX > 0.0f) ? -1.0f : 1.0f;
                out.snapTurnDeltaDegrees = sign * safeCfg.snapTurnDegrees;
                out.snapTurnDeltaRadians = out.snapTurnDeltaDegrees * kDegToRad;
                m_snapTurnLatched = true;
            }
        } else if (std::abs(rStickX) < kSnapTurnResetThreshold) {
            m_snapTurnLatched = false;
        }

        const bool inChestZone = (!suppressInfantryBodyZones && out.currentRightHandZone == BodyZone::Chest);
        if (!m_rightGripDown && !inChestZone) {
            if (!m_spotLatched && rStickY > kSpotEngageThreshold) {
                EmitAction(GameplayAction::SpotTarget);
                m_spotLatched = true;
            } else if (m_spotLatched && rStickY < kSpotResetThreshold) {
                m_spotLatched = false;
            }
        } else if (rStickY < kSpotResetThreshold) {
            m_spotLatched = false;
        }
    }

    // =========================================================================
    // 6. Face & Stick Buttons: A, B, X, Y, L3, R3
    // =========================================================================

    // A: Controlled Vehicle Seat => SwitchVehicleFireType (0.30s debounce, jumpVaultHeld=false);
    //    W4 Passenger => suppressed (jumpVaultHeld=false); Infantry => Jump / Vault (Space)
    if (m_switchFireTypeCooldownSec > 0.0f) {
        m_switchFireTypeCooldownSec = std::max(0.0f, m_switchFireTypeCooldownSec - dt);
    }
    if (inControlledVehicleSeat) {
        out.jumpVaultHeld = false;
        if (input.rightInput.primaryButton && !m_prevAButton && m_switchFireTypeCooldownSec <= 0.0f) {
            EmitAction(GameplayAction::SwitchVehicleFireType);
            m_switchFireTypeCooldownSec = kSwitchFireTypeCooldownSeconds;
        }
    } else if (isInfantryPassenger6DoF) {
        out.jumpVaultHeld = false;
    } else {
        out.jumpVaultHeld = input.rightInput.primaryButton;
        if (input.rightInput.primaryButton && !m_prevAButton) {
            EmitAction(GameplayAction::JumpVault);
            m_buttonCrouchActive = false;
            m_buttonProneActive = false;
            m_observedEngineProne = false;
        }
    }
    m_prevAButton = input.rightInput.primaryButton;

    // B: Any Vehicle Seat (incl. W4) => Short (< 0.55s) = Reload ('R'), Long (>= 0.55s) = Unified ExitVehicle ('E');
    //    Infantry => Short (< 0.45s) = Reload ('R'), Long (>= 0.45s) = ToggleFireMode ('V')
    {
        bool shortRel = false;
        bool longTrig = false;
        const float bLongSec = inAnyVehicleSeat
            ? kLongPressExitVehicleSeconds
            : kLongPressFireModeSeconds;
        StepHoldButton(m_bState, input.rightInput.secondaryButton, dt, bLongSec, shortRel, longTrig);
        if (shortRel) EmitAction(GameplayAction::Reload);
        if (longTrig) {
            if (inAnyVehicleSeat) {
                EmitAction(GameplayAction::ExitVehicle);
                out.bodyZoneSelectEvent = true;
                EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
            } else {
                EmitAction(GameplayAction::ToggleFireMode);
            }
        }
    }

    // L3: Any Vehicle Seat => Suppressed (zero L3 high-frequency dependency; Spot is Left Grip + Stick Up);
    //     Infantry => Short = MeleeAttack ('F', Bayonet Charge while sprinting), Long (>= 0.45s) = EquipMeleeWeapon
    {
        bool shortRel = false;
        bool longTrig = false;
        StepHoldButton(m_l3State, input.leftInput.thumbstickClick, dt, kLongPressMeleeSeconds, shortRel, longTrig);
        if (!inAnyVehicleSeat) {
            if (shortRel) EmitAction(GameplayAction::MeleeAttack);
            if (longTrig) EmitAction(GameplayAction::EquipMeleeWeapon);
        }
    }

    // X: Left Grip (> 0.55 & !2H) + short-press X = ToggleDebugHud (suppresses peekFullHudHeld while Left Grip > 0.55);
    //    Otherwise Hold / Short = PeekFullHud, Long (>= 0.55s) = ToggleBigMap ('M')
    {
        const bool leftGripHeld = (input.leftInput.grip > kForegripGrabThreshold);
        const bool prevXDown = m_xState.isDown;
        if (input.leftInput.primaryButton && !prevXDown) {
            m_xDebugComboLatched = (leftGripHeld && !m_isTwoHandedGripping);
        }

        bool shortRel = false;
        bool longTrig = false;
        StepHoldButton(m_xState, input.leftInput.primaryButton, dt, kLongPressBigMapSeconds, shortRel, longTrig);

        if (shortRel) {
            if (m_xDebugComboLatched || (leftGripHeld && !m_isTwoHandedGripping)) {
                EmitAction(GameplayAction::ToggleDebugHud);
            }
            m_xDebugComboLatched = false;
        } else if (longTrig) {
            if (!m_xDebugComboLatched) {
                EmitAction(GameplayAction::ToggleBigMap);
            }
        }
        if (!m_xState.isDown) {
            m_xDebugComboLatched = false;
        }

        out.peekFullHudHeld = (m_xState.isDown && !m_xState.longTriggered && !leftGripHeld && !m_xDebugComboLatched);
    }

    // Y: Short = PauseMenu (ESC), Long (>= 1.50s) = RecenterHmdAndStandingHeight
    {
        bool shortRel = false;
        bool longTrig = false;
        StepHoldButton(m_yState, input.leftInput.secondaryButton, dt, kLongPressRecenterSeconds, shortRel, longTrig);
        if (shortRel) {
            EmitAction(GameplayAction::PauseMenu);
        }
        if (longTrig) {
            EmitAction(GameplayAction::RecenterHmdAndStandingHeight);
            if (input.hmdPoseValid) {
                const float gameEye = (input.hasGameEyeHeight && input.gameEyeHeightMeters > 1.30f)
                    ? input.gameEyeHeightMeters
                    : m_standingGameEyeHeight;
                CalibrateStandingHeight(input.hmdPose.position.y, gameEye);
            }
        }
    }

    // R3: In Pause Menu => RecenterHmdAndStandingHeight;
    //     In Any Vehicle Seat => Suppressed (zero R3 dependency; seat switch is Left Grip + Stick Left/Right);
    //     In Infantry => Short = ToggleCrouch, Long (>= 0.45s) = ToggleProne ('Z')
    {
        if (input.inPauseMenu) {
            if (input.rightInput.thumbstickClick && !m_r3State.isDown) {
                m_r3State.isDown = true;
                m_r3State.longTriggered = true;
                m_r3State.heldSeconds = 0.0f;
                EmitAction(GameplayAction::RecenterHmdAndStandingHeight);
                if (input.hmdPoseValid) {
                    const float gameEye = (input.hasGameEyeHeight && input.gameEyeHeightMeters > 1.30f)
                        ? input.gameEyeHeightMeters
                        : m_standingGameEyeHeight;
                    CalibrateStandingHeight(input.hmdPose.position.y, gameEye);
                }
            } else if (!input.rightInput.thumbstickClick) {
                m_r3State = HoldButtonState{};
            }
        } else if (inAnyVehicleSeat) {
            bool shortRel = false;
            bool longTrig = false;
            StepHoldButton(m_r3State, input.rightInput.thumbstickClick, dt, kLongPressProneSeconds, shortRel, longTrig);
        } else {
            bool shortRel = false;
            bool longTrig = false;
            StepHoldButton(m_r3State, input.rightInput.thumbstickClick, dt, kLongPressProneSeconds, shortRel, longTrig);
            if (shortRel) {
                if (m_buttonProneActive) {
                    m_buttonProneActive = false;
                    m_observedEngineProne = false;
                    m_buttonCrouchActive = true;
                } else {
                    m_buttonCrouchActive = !m_buttonCrouchActive;
                }
                EmitAction(GameplayAction::ToggleCrouch);
            }
            if (longTrig) {
                m_buttonProneActive = !m_buttonProneActive;
                m_observedEngineProne = false;
                if (m_buttonProneActive) {
                    m_buttonCrouchActive = false;
                }
                EmitAction(GameplayAction::ToggleProne);
            }
        }
    }

    // =========================================================================
    // 7. Physical Height-Linked Squat Crouch & Vertical Stance Compensation
    // =========================================================================
    if (inAnyVehicleSeat) {
        // Suppress physical squat crouch & stance compensation across ALL vehicle seats
        // so seated players never leak LeftCtrl (e.g. airship descent) or double-dip camera height.
        m_isPhysicalCrouching = false;
        m_buttonCrouchActive = false;
        m_buttonProneActive = false;
        m_observedEngineProne = false;
        out.isPhysicalCrouching = false;
        out.physicalCrouchDropMeters = 0.0f;
        out.crouchHeld = false;
        out.proneHeld = false;
        out.stanceHeightCompensationMeters = 0.0f;
    } else {
        if (input.hmdPoseValid && std::isfinite(input.hmdPose.position.y)) {
            if (!m_hasStandingCalibration && input.hmdPose.position.y > 0.50f) {
                CalibrateStandingHeight(
                    input.hmdPose.position.y,
                    input.hasGameEyeHeight ? input.gameEyeHeightMeters : m_standingGameEyeHeight);
            }

            const float drop = m_standingHmdY - input.hmdPose.position.y;
            out.physicalCrouchDropMeters = std::max(0.0f, drop);

            const float releaseThreshold = std::max(
                0.05f,
                safeCfg.physicalCrouchDropMeters - kPhysicalCrouchReleaseHysteresisMeters);

            if (!m_isPhysicalCrouching) {
                if (drop >= safeCfg.physicalCrouchDropMeters) {
                    m_isPhysicalCrouching = true;
                }
            } else {
                if (drop < releaseThreshold) {
                    m_isPhysicalCrouching = false;
                }
            }
        }

        // Auto-sync button-prone latch when Frostbite stands the soldier back up (e.g. sprinting out of prone)
        if (m_buttonProneActive && input.hasGameEyeHeight && std::isfinite(input.gameEyeHeightMeters)) {
            if (input.gameEyeHeightMeters < 0.78f) {
                m_observedEngineProne = true;
            } else if (m_observedEngineProne && input.gameEyeHeightMeters > 1.28f) {
                m_buttonProneActive = false;
                m_observedEngineProne = false;
            }
        } else if (!m_buttonProneActive) {
            m_observedEngineProne = false;
        }

        // Track live Frostbite standing eye height while upright so compensation matches soldier stance exactly
        if (input.hasGameEyeHeight &&
            !m_isPhysicalCrouching &&
            !m_buttonCrouchActive &&
            !m_buttonProneActive &&
            input.gameEyeHeightMeters > 1.35f &&
            input.gameEyeHeightMeters < 2.00f)
        {
            m_standingGameEyeHeight = input.gameEyeHeightMeters;
        }

        const bool engineCurrentlyProne =
            input.hasGameEyeHeight && std::isfinite(input.gameEyeHeightMeters) && (input.gameEyeHeightMeters < 0.72f);
        out.isPhysicalCrouching = m_isPhysicalCrouching;
        out.crouchHeld = (m_isPhysicalCrouching || m_buttonCrouchActive) && !m_buttonProneActive && !engineCurrentlyProne;
        out.proneHeld = m_buttonProneActive || engineCurrentlyProne;

        const float currentGameEye = input.hasGameEyeHeight
            ? input.gameEyeHeightMeters
            : (out.isPhysicalCrouching ? 1.10f : m_standingGameEyeHeight);
        out.stanceHeightCompensationMeters = ComputeStanceHeightCompensation(
            out.isPhysicalCrouching,
            m_buttonProneActive,
            m_standingGameEyeHeight,
            currentGameEye,
            out.physicalCrouchDropMeters);
    }

    return out;
}

} // namespace bf1vr::input
