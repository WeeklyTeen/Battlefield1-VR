#pragma once

#include <openxr/openxr.h>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

#include "../module/VRConfig.hpp"
#include "../xr/XrActions.hpp"

namespace bf1vr::input {

/**
 * Spatial body-zone classification for Right Grip (`Right Squeeze`) gestures,
 * evaluated in HMD-yaw-aligned body coordinates (+X right, +Y up, +Forward).
 */
enum class BodyZone {
    WorldPointing = 0, // Default: interact / pickup / enter vehicle (long-press in vehicle = exit)
    RightShoulder,     // Behind/above right shoulder -> SwitchPrimaryWeapon ('1')
    LeftHipHolster,    // Left waist holster -> SwitchSecondaryWeapon ('2')
    RightHipHolster,   // Right waist holster -> SwitchSecondaryWeapon ('2')
    FaceMask,          // Within 0.20m in front of face -> ToggleGasMask ('T')
    Chest              // In front of torso (-0.15m..-0.44m) -> Grenade / Gadget 1 / Gadget 2
};

/**
 * Discrete edge-triggered gameplay actions emitted by VRInputMapper.
 */
enum class GameplayAction {
    None = 0,
    SwitchPrimaryWeapon,          // '1'
    SwitchSecondaryWeapon,        // '2'
    EquipGadget1,                 // '3'
    EquipGadget2,                 // '4'
    EquipOrThrowGrenade,          // 'G'
    ToggleGasMask,                // 'T'
    InteractOrEnterVehicle,       // 'E'
    ExitVehicle,                  // 'E' (long-press Right Grip while in vehicle/turret)
    MeleeAttack,                  // 'F' (short-press L3; triggers Bayonet Charge while sprinting)
    EquipMeleeWeapon,             // Long-press L3 (>= 0.45s)
    ToggleBigMap,                 // 'M' (long-press X >= 0.55s)
    PauseMenu,                    // VK_ESCAPE (short-press Y)
    RecenterHmdAndStandingHeight, // Long-press Y (>= 1.5s) or R3 in Pause Menu
    JumpVault,                    // VK_SPACE (A)
    Reload,                       // 'R' (short-press B)
    ToggleFireMode,               // 'V' (long-press B >= 0.45s)
    SpotTarget,                   // 'Q' (Right Stick Up when Right Grip not held)
    ToggleCrouch,                 // Short-press R3 (infantry)
    ToggleProne,                  // 'Z' (long-press R3 >= 0.45s, infantry)
    ToggleDebugHud,               // Left Grip (> 0.55, not 2H gripping) + short-press X
    CycleVehicleSeat,             // Short-press R3 legacy action (kept for compatibility)
    SwitchVehicleFireType,        // Short-press A while in controlled vehicle seat (cycles primary/secondary fire types)
    SelectVehicleSlot1,           // '1' (Right Grip + Right Stick Up)
    SelectVehicleSlot2,           // '2' (Right Grip + Right Stick Down)
    SelectVehicleSlot3,           // '3' (Right Grip + Right Stick Right)
    SelectVehicleSlot4,           // '4' (Right Grip + Right Stick Left)
    NextVehicleSeat,              // Left Grip + Left Stick Right (human-enterable seat mask forward)
    PrevOrDriverVehicleSeat       // Left Grip + Left Stick Left (human-enterable seat mask backward)
};

/**
 * Two-handed foregrip state & computed orthonormal barrel basis (stage/world space).
 * OpenXR right-handed Y-up convention: local -Z is forward, +X is right, +Y is up.
 */
struct ForegripState {
    bool isTwoHandedGripping = false;
    bool snapEvent = false;
    bool releaseEvent = false;
    bool showProximityHintRing = false;
    float distanceToAnchorMeters = 0.0f;

    XrVector3f foregripAnchorStagePos{ 0.0f, 0.0f, 0.0f };
    XrVector3f barrelForward{ 0.0f, 0.0f, -1.0f };
    XrVector3f barrelUp{ 0.0f, 1.0f, 0.0f };
    XrVector3f barrelRight{ 1.0f, 0.0f, 0.0f };
    XrQuaternionf twoHandedWeaponOrientation{ 0.0f, 0.0f, 0.0f, 1.0f };
    XrPosef alignedLeftHandPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
};

/**
 * Per-frame inputs consumed by VRInputMapper::Update.
 * All poses are in the same OpenXR stage/tracking coordinate space.
 */
struct VRInputFrameInput {
    float deltaTimeSeconds = 0.0f;

    // HMD pose (center eye or average of left/right views)
    XrPosef hmdPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 1.65f, 0.0f } };
    bool hmdPoseValid = false;

    // Controller Grip poses (physical hand tracking / body zones / fallback weapon pose)
    xr::HandPoseState leftHandPose;
    xr::HandPoseState rightHandPose;

    // Right controller Aim pose (preferred barrel-aligned weapon pose; falls back to rightHandPose if invalid)
    xr::HandPoseState rightAimPose;

    // Controller button/stick/trigger states
    xr::ControllerInputState leftInput;
    xr::ControllerInputState rightInput;

    // Weapon foregrip anchor & class context.
    // If `hasForegripAnchor` is false, a default anchor along the effective right weapon forward axis is used.
    bool hasForegripAnchor = false;
    XrVector3f foregripAnchorPos{ 0.0f, 0.0f, 0.0f };
    bool allowTwoHandedForegrip = true;
    bool isOneHandedWeapon = false;   // Pistols/sidearms: 1:1 tracking with zero one-handed long-gun weight lag
    int32_t activeWeaponClass = -1;   // Frostbite WeaponClass (3=AT, 17=Shotgun, 18=SMG, 19=LMG, 20=Sniper, etc.)
    bool isFirearmEquipped = true;    // True for firearms (Left Trigger -> Virtual Gunstock); false for gadgets/detonator (Left Trigger -> Engine RMB)

    // Gameplay context flags
    bool isIronSightAiming = false;            // Suppresses outer-ring auto-sprint while aiming down sights
    bool inVehicleOrTurret = false;            // Switches Right Grip world-zone to long-press ExitVehicle
    bool inMountedWeapon = false;              // Stationary emplacements & non-driver vehicle gunner seats (Wave 4)
    bool isMountedWeaponDamped = false;        // True for rate-limited heavy weapons (Field Gun FK96 / D2 combat driver -> Right-Stick continuous aim)
    bool mountedWeaponHasOpticalScope = false; // True for optical/periscope gunner seats (Left Trigger -> optical zoom + fine-aim)
    bool inVehicleDriver = false;              // Phase 1 D1/D2/D3 mobile vehicle driver/pilot seat
    bool inHoverAirshipPilot = false;          // Phase 1 D3 hover airship pilot (Airship L30 / C-Class Airship)
    bool inVehiclePassenger6DoF = false;       // Phase 1 W4 open infantry passenger / repair cabin (Sidecar / Scout Car / Heavy Bomber)
    bool inIndirectArtillery = false;          // Phase 1 W3 indirect-fire artillery map seat (Mortar / BL 9.2 / 305mm / Train / Dreadnought)
    bool airshipBombSlotActive = false;        // Phase 1 D3 active bomb slot eligible for downward HMD bomb sight
    bool inFixedWingPilot = false;             // Phase 2 D4 fixed-wing aircraft pilot (Fighter / Attack / Bomber / Heavy Bomber)
    bool isWarPigeon3P = false;                // Phase 2 vanilla 3P War Pigeon (not a cockpit; no downward bomb sight / cabin leash)
    bool aircraftBombSlotActive = false;       // Phase 2 D4 active downward bomb / cluster / dart / naval-mine slot
    bool inCavalryRider = false;               // Phase 2 D5 Cavalry horse rider (1P saddle view + 360 deg right-hand aim)
    bool inCavalryMeleeWeapon = false;         // Phase 2 D5 Cavalry saber / sword / lance equipped
    bool inCavalryLanceWeapon = false;         // Wave 15: D5 Cavalry Lance equipped (heavier damping, 0.95s CD, couched LT charge)
    bool inCavalryRifleWeapon = false;         // Wave 15: D5 Cavalry Rifle (Winchester 1895) equipped (supports 2H foregrip)
    bool hasCavalryHorseForwardStage = false;  // Wave 15: Current horse horizontal forward axis in Stage space
    XrVector3f cavalryHorseForwardStage{ 0.0f, 0.0f, -1.0f };
    bool inPauseMenu = false;                  // Allows R3 click to recenter HMD & standing height

    // Live Frostbite soldier local camera eye height (e.g. ~1.56m standing, ~1.10m crouched, ~0.40m prone)
    // Used to eliminate vertical double-dip during physical squat crouching.
    bool hasGameEyeHeight = false;
    float gameEyeHeightMeters = 1.56f;

    // Wave 11: Magnified Sniper Scope & Trench Periscope / Binoculars context
    bool hasMagnifiedRifleScope = false;
    bool isTrenchPeriscopeOrBinoculars = false;
    bool isElevatedTrenchPeriscope = false;
    float opticalMagnification = 1.0f;
    bool isWeaponReloading = false;
    bool hasStereoEyePoses = false;
    XrVector3f leftEyeStagePos{ 0.0f, 1.65f, 0.0f };
    XrVector3f rightEyeStagePos{ 0.0f, 1.65f, 0.0f };
};

/**
 * Per-frame mapped VR gameplay state, discrete action events, foregrip basis,
 * physical crouch compensation, and recommended haptic cues.
 */
struct VRInputFrameOutput {
    // ---- Locomotion ----
    XrVector2f moveHmdLocal{ 0.0f, 0.0f };       // Deadzoned stick in HMD-yaw frame (+X right, +Y forward)
    XrVector3f moveWorldDir{ 0.0f, 0.0f, 0.0f }; // Horizontal movement vector in stage/world space (HMD-yaw oriented)
    bool moveW = false;
    bool moveS = false;
    bool moveA = false;
    bool moveD = false;
    bool autoSprintHeld = false;

    // ---- Snap Turn & Damped Turret Continuous Aim ----
    float snapTurnDeltaDegrees = 0.0f; // Non-zero only on trigger frame (right-handed +Y-up yaw: -deg = turn RIGHT, +deg = turn LEFT)
    float snapTurnDeltaRadians = 0.0f;
    XrVector2f turretAimStick{ 0.0f, 0.0f }; // Continuous yaw (x) / pitch (y) [-1..1] when inMountedWeapon && isMountedWeaponDamped

    // ---- Continuous Combat & UI States ----
    bool fireHeld = false;
    bool fireJustPressed = false;
    bool stabilizeAimHeld = false;       // Left Trigger raw analog hold
    bool virtualGunstockActive = false;  // Pure VR Left-Trigger low-pass stabilization (suppresses engine RMB ADS on open-sight guns)
    bool opticalScopeActive = false;     // True when inMountedWeapon && mountedWeaponHasOpticalScope && stabilizeAimHeld
    bool engineSecondaryUseHeld = false; // Forwarded to engine RMB/Zoom for optical scopes, non-firearm gadgets, or generic vehicles
    bool jumpVaultHeld = false;          // A button (Space)
    bool crouchHeld = false;       // Effective crouch (physical squat OR R3 crouch toggle)
    bool proneHeld = false;        // R3 long-press prone state
    bool peekFullHudHeld = false;  // X button held (before big-map long-press, suppressed while Left Grip > 0.55)

    // ---- Effective Right Weapon Pose (AimPose + Ergonomic Offset, fallback to GripPose) ----
    XrPosef effectiveRightWeaponPose{ { 0.0f, 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f } };
    bool effectiveRightWeaponPoseValid = false;

    // ---- Physical Squat Crouch & Stance Compensation ----
    bool isPhysicalCrouching = false;
    float physicalCrouchDropMeters = 0.0f;
    // Positive upward compensation (meters) to add to the VR camera vertical offset so that
    // Frostbite's stance drop (e.g. 1.56m -> 1.10m) does NOT double-dip on top of the player's squat.
    float stanceHeightCompensationMeters = 0.0f;

    // ---- Two-Handed Foregrip ----
    ForegripState foregrip;

    // ---- Right Grip Body Zone & Wave 5 Mounted / Chest Grenade Flags ----
    BodyZone currentRightHandZone = BodyZone::WorldPointing;
    bool bodyZoneHoverEvent = false;
    bool bodyZoneSelectEvent = false;
    bool mountedLeftGripHeld = false;    // Wave 5: Left Grip held while in non-damped mounted weapon (spade-grip grab)
    bool mountedRightGripHeld = false;   // Wave 5: Right Grip held while in non-damped mounted weapon (spade-grip grab)
    bool chestGrenadeArmed = false;      // Wave 5: Left or Right hand is currently holding an armed grenade at Chest
    bool worldPickupHoldActive = false;  // Wave 5.1: Free Left Grip or Right Grip held >= 0.25s in WorldPointing -> hold weapon pickup (X / R + E)
    uint8_t worldPickupPreAlignHand = 0; // Wave 5.2: 0=None, 1=Right, 2=Left (0.00s immediate WorldPointing grip pre-alignment)

    // ---- Wave 11: Single-Eye Sniper Scope & Dual-Eye Trench Periscope / Binoculars ----
    uint8_t infantryOpticalEyeMask = 0;  // 0=None, 1=Left Eye, 2=Right Eye, 3=Both Eyes (Periscope/Binoculars)
    uint8_t dominantAimingEyeIndex = 1;  // 0=Left Eye, 1=Right Eye
    bool sniperBreathHoldActive = false; // Auto in-process LeftShift breath control while stationary & scoped

    // ---- Wave 12: Phase 1 Vehicle Driving, D3 Airship & Grip+Stick 4-Way Chords ----
    XrVector2f vehicleDriveStick{ 0.0f, 0.0f }; // Deadzoned seat-local vehicle drive stick (muted while vehicleLeftChordHeld)
    float airshipAltitudeAxis = 0.0f;           // D3 Right-Stick Y vertical ascent/descent [-1..1] (muted in chord or optical scope)
    bool vehicleSelfRepairHeld = false;         // Left Grip + Left Stick Down (<= -0.50f) continuous self-repair hold
    bool airshipDownwardBombSightActive = false;// D3 HMD downward pitch latch (-35 deg engage / -27 deg release)
    bool vehicleLeftChordHeld = false;          // Left Grip vehicle 4-way chord modifier active
    bool vehicleRightChordHeld = false;         // Right Grip vehicle 4-way chord modifier active
    uint8_t vehicleLeftChordDir = 0;            // 0=None, 1=Up(Spot), 2=Right(Seat+), 3=Down(Repair), 4=Left(Seat-)
    uint8_t vehicleRightChordDir = 0;           // 0=None, 1=Up(Slot1), 2=Right(Slot3), 3=Down(Slot2), 4=Left(Slot4)

    // ---- Wave 13: Phase 2 D4 Fixed-Wing Aircraft & D5 Cavalry Horse ----
    bool aircraftDownwardBombSightActive = false; // D4 pure Left Trigger downward bomb sight (when in bomb slot)
    bool cavalrySprintHeld = false;               // D5 outer-ring forward Left Stick push -> Cavalry Gallop Sprint
    bool cavalrySwingFireActive = false;          // D5 physical right-hand saber/lance swing or RT attack pulse -> fire hold
    bool cavalryLanceChargeActive = false;        // Wave 16: D5 couched lance + sprint + hold-LT impale charge active
    bool showLanceChargeRing = false;             // Wave 16: Circular arc progress ring around reticle for lance charge & cooldown
    float lanceChargeRingProgress = 1.0f;         // [1.0->0.0 draining while charging; 0.0->1.0 refilling during cooldown]
    bool lanceChargeRingIsCooldown = false;       // true = gray-white refill arc, false = bright white draining arc
    float lanceChargeRingAlpha = 0.0f;
    bool showMeleeRechargeBar = false;            // Wave 15: MC-style horizontal recharge bar below reticle on cavalry melee swing
    float meleeRechargeProgress = 1.0f;           // [0.0 = just swung .. 1.0 = cooldown ready]
    float meleeRechargeBarAlpha = 0.0f;           // [0.0 .. 1.0] smooth fade-out ~0.38s after reaching 1.0f

    // ---- Discrete Edge-Triggered Actions & Recommended Haptics ----
    std::vector<GameplayAction> triggeredActions;
    std::vector<xr::WeaponHapticKind> hapticEvents;

    bool HasAction(GameplayAction action) const;
};

/**
 * Complete Battlefield 1 VR input, body-zone, two-handed foregrip, and physical crouch mapper
 * implementing `docs/phase1-vr-design-spec.md` §4.
 */
class VRInputMapper {
public:
    // Threshold constants (spec §4)
    static constexpr float kForegripGrabThreshold = 0.55f;
    static constexpr float kForegripReleaseThreshold = 0.35f;
    static constexpr float kRightGripPressThreshold = 0.55f;
    static constexpr float kRightGripReleaseThreshold = 0.35f;
    static constexpr float kTriggerPressThreshold = 0.45f;
    static constexpr float kTriggerReleaseThreshold = 0.30f;
    static constexpr float kStickZoneAxisThreshold = 0.55f;
    static constexpr float kStickZoneResetThreshold = 0.25f;
    static constexpr float kSnapTurnEngageThreshold = 0.65f;
    static constexpr float kSnapTurnResetThreshold = 0.35f;
    static constexpr float kSpotEngageThreshold = 0.65f;
    static constexpr float kSpotResetThreshold = 0.35f;
    static constexpr float kVehicleChordEngageThreshold = 0.58f;
    static constexpr float kVehicleChordResetThreshold = 0.28f;
    static constexpr float kVehicleSelfRepairStickThreshold = -0.50f;
    static constexpr float kAirshipBombSightEngagePitchDeg = -35.0f;
    static constexpr float kAirshipBombSightReleasePitchDeg = -27.0f;
    static constexpr float kAircraftBombSightEngagePitchDeg = -28.0f;
    static constexpr float kAircraftBombSightReleasePitchDeg = -20.0f;
    static constexpr float kAircraftSquareGateRimSaturation = 1.04f;
    static constexpr float kCavalrySwingLinearSpeedThresholdMps = 1.75f;
    static constexpr float kCavalrySwingComboLinearSpeedMps = 1.25f;
    static constexpr float kCavalrySwingComboAngularSpeedRadPs = 4.5f;
    static constexpr float kCavalrySwingReArmSpeedMps = 0.95f;
    static constexpr float kCavalrySwingHoldSeconds = 0.12f;
    static constexpr float kCavalrySwingCooldownSeconds = 0.65f;
    static constexpr float kCavalrySaberAttackCooldownSeconds = 0.65f;
    static constexpr float kCavalryLanceAttackCooldownSeconds = 0.95f;
    static constexpr float kCavalryMeleeBarPostFullFadeSeconds = 0.38f;
    static constexpr float kCavalryLanceChargeDurationSeconds = 3.60f;
    static constexpr float kCavalryLanceChargeCooldownSeconds = 2.80f;
    static constexpr float kCavalryLanceCouchMaxYawDeg = 48.0f;
    static constexpr float kCavalryLanceCouchMinPitchDeg = -38.0f;
    static constexpr float kCavalryLanceCouchMaxPitchDeg = 32.0f;
    static constexpr float kCavalryLanceContinueMaxYawDeg = 65.0f;
    static constexpr float kCavalryLanceContinueMinPitchDeg = -50.0f;
    static constexpr float kCavalryLanceContinueMaxPitchDeg = 46.0f;
    static constexpr float kPhysicalCrouchReleaseHysteresisMeters = 0.05f;

    // Long-press durations (seconds)
    static constexpr float kLongPressMeleeSeconds = 0.45f;
    static constexpr float kLongPressFireModeSeconds = 0.45f;
    static constexpr float kLongPressProneSeconds = 0.45f;
    static constexpr float kLongPressBigMapSeconds = 0.55f;
    static constexpr float kLongPressExitVehicleSeconds = 0.55f;
    static constexpr float kLongPressRecenterSeconds = 1.50f;
    static constexpr float kWorldPickupHoldSeconds = 0.25f;
    static constexpr float kSwitchFireTypeCooldownSeconds = 0.30f;

    // Default local +X pitch offset (degrees) applied unconditionally to align
    // PICO 4 / Touch +45 deg handle-parallel axis to dead-level horizontal barrel aim
    static constexpr float kDefaultNaturalBarrelPitchDeg = -45.0f;

    VRInputMapper() = default;

    // Reset all transient button/hold/foregrip edge states (preserves calibrated standing height).
    void Reset();

    // Calibrate standing HMD stage height and Frostbite standing soldier eye height (default ~1.56m).
    void CalibrateStandingHeight(float hmdStageY, float gameStandingEyeHeightMeters = 1.56f);

    bool HasCalibratedStandingHeight() const { return m_hasStandingCalibration; }
    float GetCalibratedStandingHmdY() const { return m_standingHmdY; }
    float GetCalibratedStandingGameEyeHeight() const { return m_standingGameEyeHeight; }
    bool IsTwoHandedGripping() const { return m_isTwoHandedGripping; }
    bool IsPhysicalCrouching() const { return m_isPhysicalCrouching; }

    // Advance state machine by one frame.
    VRInputFrameOutput Update(const VRInputFrameInput& input, const VRConfig& config);

    // ---- Pure Spatial & Math Helpers (Unit-Testable Without State) ----

    // Extract horizontal yaw (radians, OpenXR Y-up -Z forward convention) from an XrQuaternionf.
    static float ExtractYawRadians(const XrQuaternionf& orientation);

    // Extract vertical pitch (degrees, OpenXR Y-up -Z forward: looking down = negative, looking up = positive).
    static float ExtractPitchDegrees(const XrQuaternionf& orientation) noexcept;

    // Classify 4-way Grip+Stick modifier chord direction (0=None, 1=Up, 2=Right, 3=Down, 4=Left; dominant axis wins).
    static uint8_t ClassifyChordStickDirection(
        XrVector2f stick,
        float engageThreshold = kVehicleChordEngageThreshold) noexcept;

    // Pure hysteresis latch for D3 Airship downward bomb sight (engages at <= engageDeg, releases above releaseDeg).
    static bool UpdateAirshipDownwardBombSightLatch(
        bool currentlyActive,
        bool eligible,
        float hmdPitchDegrees,
        float engageDeg = kAirshipBombSightEngagePitchDeg,
        float releaseDeg = kAirshipBombSightReleasePitchDeg) noexcept;

    // Wave 13: Analytical circle-to-square radial expansion for D4 fixed-wing left stick
    // so 45-degree diagonal push delivers 100% full throttle + 100% full rudder with zero cardinal bleed.
    static XrVector2f MapCircularStickToSquareGate(
        XrVector2f stick,
        float rimSaturation = kAircraftSquareGateRimSaturation) noexcept;

    // Wave 13: Smooth D4 fixed-wing flight-stick response curve (gentle pow(mag, 1.25) reaching 1.0 at full deflection).
    static XrVector2f ShapeAircraftFlightStick(XrVector2f deadzonedStick) noexcept;

    // Wave 13.1: Pure LT-gated latch for D4 Fixed-Wing downward bomb sight.
    // Default (requireHeadLookDown == false): returns true immediately whenever bombSlotEligible && leftTriggerHeld
    // (zero head-down pitch requirement). Set requireHeadLookDown = true for optional pitch hysteresis behavior.
    static inline bool UpdateAircraftDownwardBombSightLatch(
        bool currentlyLatched,
        bool bombSlotEligible,
        bool leftTriggerHeld,
        float hmdPitchDeg = 0.0f,
        float engagePitchDeg = kAircraftBombSightEngagePitchDeg,
        float releasePitchDeg = kAircraftBombSightReleasePitchDeg,
        bool requireHeadLookDown = false) noexcept
    {
        if (!bombSlotEligible || !leftTriggerHeld) {
            return false;
        }
        if (!requireHeadLookDown) {
            return true;
        }
        if (!std::isfinite(hmdPitchDeg)) {
            return false;
        }
        const float safeEngage = std::isfinite(engagePitchDeg) ? engagePitchDeg : kAircraftBombSightEngagePitchDeg;
        const float safeRelease = std::isfinite(releasePitchDeg) ? releasePitchDeg : kAircraftBombSightReleasePitchDeg;
        if (!currentlyLatched) {
            return (hmdPitchDeg <= safeEngage);
        }
        return !(hmdPitchDeg > safeRelease);
    }

    // Wave 13: Pure physical motion saber/lance swing trigger for D5 Cavalry Rider.
    static bool EvaluateCavalryMeleeSwingTrigger(
        float handRelLinearSpeedMps,
        float handAngularSpeedRadPs,
        bool meleeEquipped,
        bool rightGripHeld,
        float cooldownRemainingSec,
        bool swingReArmed) noexcept;

    // Build palm-centered right weapon base pose:
    //   - Anchors BOTH position and base orientation on rightGripPose when active & valid
    //     (falls back to rightAimPose only when GripPose is invalid), eliminating 6-8cm AimPose ring arc.
    //   - Applies calibrated per-(runtime, controllerProfile) natural barrel pitch (default -45 deg;
    //     resolved from baseNaturalPitchDeg if finite, else sourcePose.naturalBarrelPitchDeg, else kDefaultNaturalBarrelPitchDeg)
    //     plus optional extraLocalPitchDeg around local +X.
    //   - Applies ApplyWeaponErgonomicOffset around the palm anchor (0.0-centered user fine-tune).
    static XrPosef BuildBaseRightWeaponPose(
        const xr::HandPoseState& rightGripPose,
        const xr::HandPoseState& rightAimPose,
        const VRConfig& cfg,
        float extraLocalPitchDeg = 0.0f,
        float baseNaturalPitchDeg = std::numeric_limits<float>::quiet_NaN());

    // Build palm-centered left weapon/spade-grip base pose with identical
    // (resolvedBasePitchDeg + extraLocalPitchDeg) local +X pitch parity to BuildBaseRightWeaponPose
    // (mirroring lateral right/yaw/roll ergonomic offsets).
    static XrPosef BuildBaseLeftWeaponPose(
        const xr::HandPoseState& leftGripPose,
        const xr::HandPoseState& leftAimPose,
        const VRConfig& cfg,
        float extraLocalPitchDeg = 0.0f,
        float baseNaturalPitchDeg = std::numeric_limits<float>::quiet_NaN());

    // Smooth damped tank/cannon Right-Stick response curve:
    //   Radial power curve: magOut = clamp(pow(magIn, 1.45f) * 1.35f * clamp(turretStickSensitivity, 0.15f, 4.0f), 0.0f, 1.0f),
    //   preserving 2D stick direction (fine center precision + ~78% stick deflection reaches 1.0 full turret traverse).
    static XrVector2f ShapeDampedTurretStick(
        XrVector2f deadzonedStick,
        float turretStickSensitivity = 1.0f) noexcept;

    // Pre-compensates BF1's default Xbox gamepad deadzones (PROFSAVE_profile_synced: Center=0.22, Axis=0.15):
    //   For each axis independently: if |a| <= 0.005f -> 0.0f; else sign(a) * clamp(axialFloor + (1.0f - axialFloor) * |a|, 0.0f, 1.0f).
    static XrVector2f ApplyBf1GamepadAntiDeadzone(
        XrVector2f stick,
        float axialFloor = 0.225f) noexcept;

    // Wave 5: Computes [0.0 = hip-fire .. 1.0 = weapon raised to aiming eye] smooth alignment factor
    // from HMD pose and weapon world/stage position + forward/up basis, driving white-circle reticle ADS shrink.
    static float ComputeIronSightEyeAlignment(
        const XrPosef& hmdPose,
        const XrVector3f& weaponPos,
        const XrVector3f& weaponForward,
        const XrVector3f& weaponUp) noexcept;

    // Apply user ergonomic weapon translation (+Right/+Up/+Forward in local controller space)
    // and local Pitch/Yaw/Roll degree offsets onto a base Aim/Grip pose.
    static XrPosef ApplyWeaponErgonomicOffset(const XrPosef& baseAimPose, const VRConfig& cfg);

    // Compute weapon-class mass factor for simulated one-handed long-gun weight inertia:
    //   LMG (19) -> 1.45, Sniper (20) / AT (3) -> 1.25, SMG (18) -> 0.72, default rifle/shotgun -> 1.00,
    //   multiplied by clamped oneHandedWeightDamping.
    static float ComputeOneHandedMassFactor(int32_t activeWeaponClass, float oneHandedWeightDamping);

    // Transform a hand position into HMD-yaw-aligned body coordinates:
    //   outLocal.x = Right (+X right, -X left)
    //   outLocal.y = Up    (+Y above HMD, -Y below HMD)
    //   outLocal.z = Forward (+Z in front of body, -Z behind body)
    static XrVector3f WorldToBodyLocal(const XrPosef& hmdPose, const XrVector3f& handPos);

    // Classify right-hand position relative to HMD pose & body yaw into spatial equipment zones.
    static BodyZone ClassifyRightGripBodyZone(const XrPosef& hmdPose, const XrVector3f& rightHandPos);

    // Compute default weapon foregrip anchor offset forward along the right hand's aim/grip axis.
    static XrVector3f ComputeDefaultForegripAnchor(const XrPosef& rightHandPose, float forwardOffsetMeters = 0.28f);

    // Compute two-handed barrel forward/up/right basis and weapon orientation quaternion
    // from right-hand weapon pose and left-hand foregrip position (preserving right-hand roll).
    static bool ComputeTwoHandedBasis(
        const XrPosef& rightHandPose,
        const XrVector3f& leftHandPos,
        XrVector3f& outForward,
        XrVector3f& outUp,
        XrVector3f& outRight,
        XrQuaternionf& outWeaponOrientation);

    // Compute vertical camera height compensation (meters) to prevent double-dipping
    // when Frostbite drops soldier eye height from standing (~1.56m) to crouched (~1.10m)
    // or prone (~0.25m) while the player is physically squatting or seated.
    static float ComputeStanceHeightCompensation(
        bool isPhysicalCrouching,
        bool isButtonProne,
        float standingGameEyeHeightMeters,
        float currentGameEyeHeightMeters,
        float physicalHeadDropMeters = 0.0f);

    // Map a GameplayAction to its default Battlefield 1 Windows Virtual-Key code (0 if non-VK).
    static uint16_t GetDefaultVirtualKey(GameplayAction action);

private:
    struct HoldButtonState {
        bool isDown = false;
        float heldSeconds = 0.0f;
        bool longTriggered = false;
    };

    // Advance a short/long-press button state machine.
    // Sets `outShortRelease` when released before `longThresholdSec`,
    // and `outLongTrigger` once when held duration crosses `longThresholdSec`.
    static void StepHoldButton(
        HoldButtonState& state,
        bool currentlyDown,
        float dt,
        float longThresholdSec,
        bool& outShortRelease,
        bool& outLongTrigger);

    // Two-handed foregrip latch & smoothed weapon pose state (one-handed weight inertia & Virtual Gunstock)
    bool m_isTwoHandedGripping = false;
    bool m_hasSmoothedWeaponPose = false;
    XrVector3f m_smoothedWeaponPos{ 0.0f, 0.0f, 0.0f };
    XrQuaternionf m_smoothedWeaponRot{ 0.0f, 0.0f, 0.0f, 1.0f };
    bool m_hasSmoothedTwoHandedRot = false;
    XrQuaternionf m_smoothedTwoHandedRot{ 0.0f, 0.0f, 0.0f, 1.0f };

    // Analog trigger/grip hysteresis latches
    bool m_fireDown = false;
    bool m_stabilizeAimDown = false;
    bool m_rightGripDown = false;
    float m_rightGripHeldSeconds = 0.0f;
    bool m_rightGripVehicleExitTriggered = false;
    bool m_rightGripStartedInFaceMask = false;
    bool m_rightGripStartedInChest = false;
    bool m_rightChestStickLatched = false;
    bool m_rightChestGadgetSelected = false;
    bool m_rightGripStartedInWorld = false;
    bool m_rightPickupHapticFired = false;
    bool m_leftGripDown = false;
    bool m_leftGripStartedInWorld = false;
    float m_leftGripHeldSeconds = 0.0f;
    bool m_leftPickupHapticFired = false;
    bool m_rightChestGrenadeArmed = false;
    XrVector3f m_rightChestGrabBodyLocal{ 0.0f, 0.0f, 0.0f };
    bool m_leftChestGrenadeArmed = false;
    XrVector3f m_leftChestGrabBodyLocal{ 0.0f, 0.0f, 0.0f };
    float m_switchFireTypeCooldownSec = 0.0f;

    // Body-zone hover tracking
    BodyZone m_prevRightHandZone = BodyZone::WorldPointing;

    // Stick & button edge latches
    bool m_snapTurnLatched = false;
    bool m_spotLatched = false;
    bool m_prevAButton = false;
    bool m_xDebugComboLatched = false;

    // Short/long-press buttons
    HoldButtonState m_l3State;
    HoldButtonState m_r3State;
    HoldButtonState m_xState;
    HoldButtonState m_yState;
    HoldButtonState m_bState;

    // Stance & physical crouch calibration
    bool m_hasStandingCalibration = false;
    float m_standingHmdY = 1.65f;
    float m_standingGameEyeHeight = 1.56f;
    bool m_isPhysicalCrouching = false;
    bool m_buttonCrouchActive = false;
    bool m_buttonProneActive = false;
    bool m_observedEngineProne = false;

    // Wave 11: Single-eye Sniper Scope & Dual-eye Trench Periscope hysteresis state
    bool m_sniperScopeActive = false;
    bool m_periscopeScopeActive = false;
    uint8_t m_lastAimingEyeIdx = 1;
    float m_periscopeSpotCooldownSec = 0.0f;

    // Wave 12: Vehicle Grip+Stick 4-way chord latches & D3 downward bomb-sight hysteresis
    bool m_rightVehicleChordLatched = false;
    uint8_t m_rightVehicleChordLatchedDir = 0;
    bool m_rightVehicleChordTriggeredThisHold = false;
    bool m_leftVehicleChordLatched = false;
    uint8_t m_leftVehicleChordLatchedDir = 0;
    bool m_leftVehicleSelfRepairWasHeld = false;
    bool m_airshipBombSightLatched = false;

    // Wave 13: D4 downward bomb sight latch & D5 Cavalry physical saber/lance swing detector
    bool m_aircraftBombSightLatched = false;
    bool m_hasPrevCavalryHandSample = false;
    XrVector3f m_prevCavalryRightHandRelPos{ 0.0f, 0.0f, 0.0f };
    XrQuaternionf m_prevCavalryRightHandRot{ 0.0f, 0.0f, 0.0f, 1.0f };
    float m_cavalrySwingHoldTimerSec = 0.0f;
    float m_cavalrySwingCooldownSec = 0.0f;
    bool m_cavalrySwingReArmed = true;
    float m_cavalrySwingCooldownDurationSec = 0.65f;
    float m_cavalryMeleeBarFadeTimerSec = 0.0f;
    bool m_cavalryMeleeEverTriggered = false;
    bool m_cavalryLanceChargeActive = false;
    float m_cavalryLanceChargeTimerSec = 0.0f;
    float m_cavalryLanceChargeCooldownSec = 0.0f;
    float m_cavalryLanceChargeCooldownDurSec = 2.80f;
    bool m_cavalryLanceChargeNeedsRelease = false;
    bool m_cavalrySprintLatched = false;
};

} // namespace bf1vr::input
