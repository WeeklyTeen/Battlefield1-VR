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
    m_l3State = HoldButtonState{};
    m_r3State = HoldButtonState{};
    m_xState = HoldButtonState{};
    m_yState = HoldButtonState{};
    m_bState = HoldButtonState{};
    m_isPhysicalCrouching = false;
    m_buttonCrouchActive = false;
    m_buttonProneActive = false;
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

XrPosef VRInputMapper::BuildBaseRightWeaponPose(
    const xr::HandPoseState& rightGripPose,
    const xr::HandPoseState& rightAimPose,
    const VRConfig& cfg,
    float extraLocalPitchDeg)
{
    const bool gripValid = rightGripPose.isActive && rightGripPose.isPoseValid;
    const bool aimValid  = rightAimPose.isActive  && rightAimPose.isPoseValid;

    XrPosef palmAnchoredBase{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    if (!gripValid && !aimValid) {
        return palmAnchoredBase;
    }

    // Anchor BOTH position and base orientation on GripPose (palm center & handle frame)
    // when available, falling back to AimPose only when GripPose is invalid.
    const XrPosef& sourcePose = gripValid ? rightGripPose.pose : rightAimPose.pose;
    palmAnchoredBase.position = sourcePose.position;

    // Unconditionally apply natural -45 deg (+ optional mounted MG extra pitch) around local +X
    // so PICO 4 / Touch handles aim dead-level horizontally.
    const float safeExtraPitch = std::isfinite(extraLocalPitchDeg) ? extraLocalPitchDeg : 0.0f;
    const float totalPitchDeg = kDefaultNaturalBarrelPitchDeg + safeExtraPitch;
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
    float extraLocalPitchDeg)
{
    const bool gripValid = leftGripPose.isActive && leftGripPose.isPoseValid;
    const bool aimValid  = leftAimPose.isActive  && leftAimPose.isPoseValid;

    XrPosef palmAnchoredBase{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    if (!gripValid && !aimValid) {
        return palmAnchoredBase;
    }

    // Anchor BOTH position and base orientation on leftGripPose (fallback leftAimPose),
    // applying the exact same (-45 deg + extraLocalPitchDeg) local +X pitch as BuildBaseRightWeaponPose.
    const XrPosef& sourcePose = gripValid ? leftGripPose.pose : leftAimPose.pose;
    palmAnchoredBase.position = sourcePose.position;

    const float safeExtraPitch = std::isfinite(extraLocalPitchDeg) ? extraLocalPitchDeg : 0.0f;
    const float totalPitchDeg = kDefaultNaturalBarrelPitchDeg + safeExtraPitch;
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
    float currentGameEyeHeightMeters)
{
    if (!isPhysicalCrouching || isButtonProne) {
        return 0.0f;
    }
    if (!std::isfinite(standingGameEyeHeightMeters) || !std::isfinite(currentGameEyeHeightMeters)) {
        return 0.0f;
    }
    const float engineDrop = standingGameEyeHeightMeters - currentGameEyeHeightMeters;
    return std::clamp(engineDrop, 0.0f, 0.65f);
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
    // 0. Base Effective Right Weapon Pose (Palm-Centered GripPose + AimPose Orientation + Ergonomic Offset)
    // =========================================================================
    const bool rightAimValid  = input.rightAimPose.isActive  && input.rightAimPose.isPoseValid;
    const bool rightGripValid = input.rightHandPose.isActive && input.rightHandPose.isPoseValid;
    const bool leftHandValid  = input.leftHandPose.isActive  && input.leftHandPose.isPoseValid;
    const bool rightWeaponValid = rightAimValid || rightGripValid;

    // Handheld weapons and Trench Periscope / Binoculars share the natural pistol/handgun grip
    // posture (0.0 deg extra pitch on top of kDefaultNaturalBarrelPitchDeg = -45.0 deg), keeping
    // the periscope optical axis horizontal, its twin green masts vertical, and 1P wrist untwisted.
    const float extraWeaponPitchDeg = (input.inMountedWeapon && !input.isMountedWeaponDamped)
        ? safeCfg.mountedWeaponPitchOffsetDeg
        : 0.0f;

    XrPosef rawRightWeaponPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    if (rightWeaponValid) {
        rawRightWeaponPose = BuildBaseRightWeaponPose(
            input.rightHandPose,
            input.rightAimPose,
            safeCfg,
            extraWeaponPitchDeg);
    }

    // =========================================================================
    // 1. Left Stick Locomotion (HMD-Yaw Oriented in Infantry; Seat-Local in Mounted Weapons)
    // =========================================================================
    const bool effectiveInVehicleOrTurret = input.inVehicleOrTurret || input.inMountedWeapon;

    const XrVector2f rawLeftStick = input.leftInput.thumbstick;
    const float rawLeftStickLen = std::sqrt(rawLeftStick.x * rawLeftStick.x + rawLeftStick.y * rawLeftStick.y);
    out.moveHmdLocal = ApplyRadialDeadzone(rawLeftStick, kStickRadialDeadzone);

    if (input.inMountedWeapon) {
        // Keep seat-local A/D/W/S completely decoupled from HMD head-look yaw so wheeling
        // a Field Gun carriage (A/D) stays predictable while looking around in 6DoF.
        out.moveWorldDir.x = out.moveHmdLocal.x;
        out.moveWorldDir.y = 0.0f;
        out.moveWorldDir.z = -out.moveHmdLocal.y;
    } else {
        const float hmdYaw = input.hmdPoseValid ? ExtractYawRadians(input.hmdPose.orientation) : 0.0f;
        const float cosY = std::cos(hmdYaw);
        const float sinY = std::sin(hmdYaw);

        // horizontalRight = (cosY, 0, -sinY), horizontalForward = (-sinY, 0, -cosY)
        out.moveWorldDir.x = out.moveHmdLocal.x * cosY - out.moveHmdLocal.y * sinY;
        out.moveWorldDir.y = 0.0f;
        out.moveWorldDir.z = -out.moveHmdLocal.x * sinY - out.moveHmdLocal.y * cosY;
    }

    out.moveW = (out.moveHmdLocal.y >  kMoveKeyThreshold);
    out.moveS = (out.moveHmdLocal.y < -kMoveKeyThreshold);
    out.moveD = (out.moveHmdLocal.x >  kMoveKeyThreshold);
    out.moveA = (out.moveHmdLocal.x < -kMoveKeyThreshold);

    // Outer-ring auto-sprint: infantry only (disabled in mounted weapons)
    out.autoSprintHeld =
        !input.inMountedWeapon &&
        std::isfinite(rawLeftStickLen) &&
        (rawLeftStickLen > safeCfg.autoSprintStickThreshold) &&
        (rawLeftStick.y >= -0.25f) &&
        !input.isIronSightAiming;

    // =========================================================================
    // 2. Right Trigger (Fire) & Left Trigger (Virtual Gunstock / Optical Scope / Engine RMB)
    // =========================================================================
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

    if (m_stabilizeAimDown) {
        if (input.inMountedWeapon) {
            if (input.mountedWeaponHasOpticalScope) {
                // Optical/periscope gunner seat: allow engine zoom + fine-aim smoothing
                out.opticalScopeActive = true;
                out.engineSecondaryUseHeld = true;
                out.virtualGunstockActive = true;
            } else {
                // Open-sight emplacement (Vickers/Maxim HMG, AA): pure VR fine-aim, suppress HMD FOV zoom
                out.opticalScopeActive = false;
                out.engineSecondaryUseHeld = false;
                out.virtualGunstockActive = true;
            }
        } else if (!input.inVehicleOrTurret && input.isFirearmEquipped) {
            out.opticalScopeActive = false;
            out.virtualGunstockActive = true;
            out.engineSecondaryUseHeld = false;
        } else {
            out.opticalScopeActive = false;
            out.virtualGunstockActive = !input.inVehicleOrTurret && !input.isOneHandedWeapon;
            out.engineSecondaryUseHeld = true;
        }
    } else {
        out.opticalScopeActive = false;
        out.virtualGunstockActive = false;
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
        !input.inMountedWeapon &&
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
    if (input.inMountedWeapon) {
        // Wave 5: Do NOT run infantry foregrip snap while on a mounted weapon;
        // tripod spade-grips are reported explicitly via mountedLeftGripHeld / mountedRightGripHeld.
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
        !input.inMountedWeapon &&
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
    if (!input.inMountedWeapon && !input.inPauseMenu && !input.isWeaponReloading && rightWeaponValid) {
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
            const bool applyWeightDamping =
                !input.inMountedWeapon &&
                !input.isOneHandedWeapon &&
                !m_isTwoHandedGripping &&
                (safeCfg.oneHandedWeightDamping > 0.001f);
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

                if (applyWeightDamping) {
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

    // Subtle hover haptic on rising entry into any non-WorldPointing body zone (outside vehicles/emplacements)
    if (!effectiveInVehicleOrTurret &&
        out.currentRightHandZone != BodyZone::WorldPointing &&
        out.currentRightHandZone != m_prevRightHandZone)
    {
        out.bodyZoneHoverEvent = true;
        EmitHaptic(xr::WeaponHapticKind::BodyZoneHover);
    }
    m_prevRightHandZone = out.currentRightHandZone;

    const bool rightGripNow = m_rightGripDown
        ? (input.rightInput.grip >= kRightGripReleaseThreshold)
        : (input.rightInput.grip > kRightGripPressThreshold);

    const bool leftGripNow = m_leftGripDown
        ? (input.leftInput.grip >= kRightGripReleaseThreshold)
        : (input.leftInput.grip > kRightGripPressThreshold);

    if (effectiveInVehicleOrTurret) {
        m_rightChestGrenadeArmed = false;
        m_rightGripStartedInChest = false;
        m_rightChestStickLatched = false;
        m_rightChestGadgetSelected = false;
        m_leftChestGrenadeArmed = false;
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

        if (!effectiveInVehicleOrTurret) {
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
                EmitAction(GameplayAction::InteractOrEnterVehicle);
                m_rightGripStartedInWorld = true;
                if (m_rightGripHeldSeconds >= kWorldPickupHoldSeconds) {
                    out.worldPickupHoldActive = true;
                    m_rightPickupHapticFired = true;
                    EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
                }
                break;
            }
        }
        // Inside vehicle/emplacement: ExitVehicle moved to long-press B (>= 0.55s);
        // Right Grip NEVER triggers ExitVehicle (short-tap in FaceMask toggles GasMask on release).
    } else if (rightGripNow && m_rightGripDown) {
        m_rightGripHeldSeconds += dt;
        const bool inChestChordContext =
            !effectiveInVehicleOrTurret &&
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

        if (!effectiveInVehicleOrTurret && m_rightChestGrenadeArmed && !m_rightChestGadgetSelected) {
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
        } else if (!effectiveInVehicleOrTurret &&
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
        if (effectiveInVehicleOrTurret &&
            m_rightGripStartedInFaceMask &&
            m_rightGripHeldSeconds < kLongPressExitVehicleSeconds)
        {
            // Short-tap (< 0.55s) in FaceMask zone toggles gas mask cleanly.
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
    }

    // --- 4b. Free Left Hand Chest Pull-Away Grenade & WorldPointing Weapon Pickup Hold ---
    if (m_isTwoHandedGripping || periscopeTwoHandStabilize) {
        m_leftChestGrenadeArmed = false;
        m_leftGripStartedInWorld = false;
        m_leftGripHeldSeconds = 0.0f;
        m_leftPickupHapticFired = false;
    } else if (!effectiveInVehicleOrTurret) {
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
                } else if (leftZone != BodyZone::FaceMask) {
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
            } else if (m_leftGripStartedInWorld) {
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
    if (!effectiveInVehicleOrTurret) {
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
    if (input.inMountedWeapon && !input.isMountedWeaponDamped) {
        out.mountedLeftGripHeld  = leftGripNow  && leftHandValid;
        out.mountedRightGripHeld = rightGripNow && rightWeaponValid && !m_rightGripStartedInFaceMask;
    } else {
        out.mountedLeftGripHeld  = false;
        out.mountedRightGripHeld = false;
    }

    // =========================================================================
    // 5. Right Stick: Damped Turret Continuous Aim OR Snap Turn & Spot Target
    // =========================================================================
    const float rStickX = input.rightInput.thumbstick.x;
    const float rStickY = input.rightInput.thumbstick.y;

    if (input.inMountedWeapon && input.isMountedWeaponDamped) {
        // Damped heavy weapons (e.g. Field Gun FK96 / Mark V sponson): deadzoned turret yaw/pitch
        // with 0.40x fine-aim scaling when Left Trigger is held (VRGamePresenter applies ShapeDampedTurretStick once).
        XrVector2f aimStick = ApplyRadialDeadzone(input.rightInput.thumbstick, kStickRadialDeadzone);
        if (out.stabilizeAimHeld) {
            aimStick.x *= 0.40f;
            aimStick.y *= 0.40f;
        }
        out.turretAimStick = aimStick;
        m_snapTurnLatched = false;
        m_spotLatched = false;
    } else {
        out.turretAimStick = XrVector2f{ 0.0f, 0.0f };

        const bool suppressSnapForChestGadget =
            !effectiveInVehicleOrTurret &&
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

        const bool inChestZone = (!effectiveInVehicleOrTurret && out.currentRightHandZone == BodyZone::Chest);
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

    // A: Mounted Weapon => SwitchVehicleFireType (0.30s debounce, jumpVaultHeld=false); Infantry => Jump / Vault (Space)
    if (m_switchFireTypeCooldownSec > 0.0f) {
        m_switchFireTypeCooldownSec = std::max(0.0f, m_switchFireTypeCooldownSec - dt);
    }
    if (input.inMountedWeapon) {
        out.jumpVaultHeld = false;
        if (input.rightInput.primaryButton && !m_prevAButton && m_switchFireTypeCooldownSec <= 0.0f) {
            EmitAction(GameplayAction::SwitchVehicleFireType);
            m_switchFireTypeCooldownSec = kSwitchFireTypeCooldownSeconds;
        }
    } else {
        out.jumpVaultHeld = input.rightInput.primaryButton;
        if (input.rightInput.primaryButton && !m_prevAButton) {
            EmitAction(GameplayAction::JumpVault);
            m_buttonCrouchActive = false;
            m_buttonProneActive = false;
        }
    }
    m_prevAButton = input.rightInput.primaryButton;

    // B: Vehicle/Mounted => Short (< 0.55s) = Reload ('R'), Long (>= 0.55s) = Unified ExitVehicle ('E');
    //    Infantry => Short (< 0.45s) = Reload ('R'), Long (>= 0.45s) = ToggleFireMode ('V')
    {
        bool shortRel = false;
        bool longTrig = false;
        const float bLongSec = effectiveInVehicleOrTurret
            ? kLongPressExitVehicleSeconds
            : kLongPressFireModeSeconds;
        StepHoldButton(m_bState, input.rightInput.secondaryButton, dt, bLongSec, shortRel, longTrig);
        if (shortRel) EmitAction(GameplayAction::Reload);
        if (longTrig) {
            if (effectiveInVehicleOrTurret) {
                EmitAction(GameplayAction::ExitVehicle);
                out.bodyZoneSelectEvent = true;
                EmitHaptic(xr::WeaponHapticKind::BodyZoneSelect);
            } else {
                EmitAction(GameplayAction::ToggleFireMode);
            }
        }
    }

    // L3: Mounted Weapon => Short = SpotTarget ('Q', suppresses Melee);
    //     Infantry => Short = MeleeAttack ('F', Bayonet Charge while sprinting), Long (>= 0.45s) = EquipMeleeWeapon
    {
        bool shortRel = false;
        bool longTrig = false;
        StepHoldButton(m_l3State, input.leftInput.thumbstickClick, dt, kLongPressMeleeSeconds, shortRel, longTrig);
        if (input.inMountedWeapon) {
            if (shortRel) EmitAction(GameplayAction::SpotTarget);
        } else {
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
    //     In Mounted Weapon => Short = CycleVehicleSeat (suppresses Crouch/Prone);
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
        } else if (input.inMountedWeapon) {
            bool shortRel = false;
            bool longTrig = false;
            StepHoldButton(m_r3State, input.rightInput.thumbstickClick, dt, kLongPressProneSeconds, shortRel, longTrig);
            if (shortRel) {
                EmitAction(GameplayAction::CycleVehicleSeat);
            }
        } else {
            bool shortRel = false;
            bool longTrig = false;
            StepHoldButton(m_r3State, input.rightInput.thumbstickClick, dt, kLongPressProneSeconds, shortRel, longTrig);
            if (shortRel) {
                if (m_buttonProneActive) {
                    m_buttonProneActive = false;
                    m_buttonCrouchActive = true;
                } else {
                    m_buttonCrouchActive = !m_buttonCrouchActive;
                }
                EmitAction(GameplayAction::ToggleCrouch);
            }
            if (longTrig) {
                m_buttonProneActive = !m_buttonProneActive;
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
    if (input.inMountedWeapon) {
        // Suppress physical squat crouch & stance compensation while seated/manning emplacements
        m_isPhysicalCrouching = false;
        m_buttonCrouchActive = false;
        m_buttonProneActive = false;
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

        out.isPhysicalCrouching = m_isPhysicalCrouching;
        out.crouchHeld = (m_isPhysicalCrouching || m_buttonCrouchActive) && !m_buttonProneActive;
        out.proneHeld = m_buttonProneActive;

        const float currentGameEye = input.hasGameEyeHeight
            ? input.gameEyeHeightMeters
            : (out.isPhysicalCrouching ? 1.10f : m_standingGameEyeHeight);
        out.stanceHeightCompensationMeters = ComputeStanceHeightCompensation(
            out.isPhysicalCrouching,
            m_buttonProneActive,
            m_standingGameEyeHeight,
            currentGameEye);
    }

    return out;
}

} // namespace bf1vr::input
