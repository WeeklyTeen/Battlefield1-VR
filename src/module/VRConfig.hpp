#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

namespace bf1vr {

/**
 * Lightweight runtime configuration for Battlefield 1 VR Mod.
 * Loaded from / saved to `bf1vr.ini` next to `dxgi.dll` with automatic
 * commented default generation and file-timestamp hot-reload support.
 */
struct VRConfig {
    // ---- Comfort & Visuals ----
    bool enableComfortVignette = true;
    float comfortVignetteInnerRadius = 0.36f;
    float comfortVignetteOuterRadius = 0.54f;
    bool enableDynamic3DReticle = true;
    bool immersiveMode = false;
    float resolutionScale = 1.0f;
    float cinemaFollowYawThresholdDeg = 28.0f;   // [10.0 .. 60.0] horizontal gaze deadzone before Cinema screen glides back to center
    float cinemaFollowPitchThresholdDeg = 18.0f; // [8.0 .. 45.0] vertical gaze deadzone before Cinema screen glides back to center

    // ---- Locomotion & Stance ----
    float snapTurnDegrees = 45.0f;
    float autoSprintStickThreshold = 0.88f;
    float physicalCrouchDropMeters = 0.32f;

    // ---- Two-Handed Foregrip, Weapon Weight, Gunstock & Haptics ----
    float foregripSnapRadiusMeters = 0.38f;
    float foregripReleaseRadiusMeters = 0.48f;
    float foregripHintRadiusMeters = 0.40f;
    float oneHandedWeightDamping = 1.0f;    // [0.0 .. 2.5] simulated one-handed long-gun inertia
    float virtualGunstockStrength = 0.75f;  // [0.0 .. 1.0] Left-Trigger VR virtual gunstock low-pass strength
    float hapticsStrength = 1.0f;

    // ---- Weapon Ergonomic Offsets (Controller Aim Space -> 1P Weapon) ----
    float weaponAimPitchOffsetDeg = 0.0f;  // [-60.0 .. 60.0]
    float weaponAimYawOffsetDeg = 0.0f;    // [-45.0 .. 45.0]
    float weaponAimRollOffsetDeg = 0.0f;   // [-45.0 .. 45.0]
    float weaponPosOffsetRight = 0.0f;     // [-0.25 .. 0.25] meters
    float weaponPosOffsetUp = 0.0f;        // [-0.25 .. 0.25] meters
    float weaponPosOffsetForward = 0.0f;   // [-0.35 .. 0.35] meters

    // ---- Mounted Weapons & Vehicle Turrets ----
    float mountedWeaponPitchOffsetDeg = -25.0f; // [-60.0 .. 45.0] extra local +X pitch (deg) on top of -45 deg for controller-pointed mounted MGs
    float turretStickSensitivity = 1.0f;        // [0.15 .. 4.0] right-stick sensitivity multiplier for damped tank/cannon seats
    float tripodAimSensitivity = 1.0f;          // [0.25 .. 4.00] unified bracket/pintle/tripod mounted weapon aiming sensitivity multiplier
    float chestGrenadePullDistanceMeters = 0.22f; // [0.10 .. 0.45] pull distance from chest grab point to trigger quick-throw grenade
    float tripodTwoHandSmoothHz = 8.5f;           // [2.0 .. 30.0] low-pass smoothing cutoff (Hz) when holding BOTH spade grips on a tripod MG

    // ---- 1P Body / Arm IK & Diagnostics ----
    bool hide1pTorsoMesh = true;
    bool enable1pArmIk = true;
    bool showInHmdDebugPanel = false;

    // ---- Performance & Lossless Multi-Core ----
    bool enableAsyncXrSubmit = true;         // Dedicated cross-core D3D11.4 pipelined OpenXR submit thread (TID_XrSubmit)
    bool unlockEngineMultithreading = true;  // Runtime Frostbite parallel cull & DX11 command-list dispatcher job scaling
    bool reuseLeftEyeSunShadows = true;      // Same-tick Pass-1 reuse of Pass-0 directional shadowmaps when verified lossless

    // ---- OpenXR Runtime Selection ----
    std::string openxrRuntime = "auto";      // "auto" (default), "vdxr", "steamvr", "oculus", "pico"

    // Normalize openxrRuntime string (case-insensitive) to one of the supported values, falling back to "auto".
    static std::string NormalizeOpenXrRuntime(const std::string& raw);

    // Clamp all numeric fields into valid runtime bounds and enforce ordering invariants
    // (outerRadius > innerRadius, foregripReleaseRadius >= foregripSnapRadius).
    void Sanitize();

    // Update a single key (case-insensitive) from string value and re-sanitize.
    // Returns true if key was recognized and value was valid.
    bool SetKeyValue(const std::string& key, const std::string& value);

    // Parse INI key=value text into this struct. Unknown keys, comments (# / ;) and [sections]
    // are safely ignored. Returns true if at least one recognized key was parsed.
    bool ParseFromString(const std::string& content);

    // Serialize this configuration to a human-readable, commented INI document.
    std::string SerializeToString() const;

    // Load configuration from disk. When createIfMissing is true and the file does not exist,
    // writes a commented default INI file to `path`.
    bool LoadFromFile(const std::wstring& path, bool createIfMissing = true);

    // Write this configuration to disk.
    bool SaveToFile(const std::wstring& path) const;

    // Resolve `bf1vr.ini` in the same directory as the loaded DLL (`dxgi.dll`).
    static std::wstring GetDefaultIniPath();
};

/**
 * Topology-aware lossless Frostbite multi-core threading & parallel job budget.
 * Tuned around 8C/16T as the primary benchmark while scaling cleanly across 4C/4T..32C/64T.
 */
struct FrostbiteThreadBudget {
    uint32_t logicalThreads = 16;
    uint32_t physicalCores = 8;
    uint32_t maxProcessorCount = 16;
    uint32_t minFreeProcessorCount = 0;
    uint32_t workerJobCount = 14;
    uint32_t parallelDispatchers = 10;
    uint32_t cullJobCount = 10;
};

FrostbiteThreadBudget ComputeFrostbiteThreadBudget(
    uint32_t logicalThreads,
    uint32_t physicalCores = 0);

/**
 * Thread-safe configuration holder with low-overhead hot-reload polling.
 */
class VRConfigStore {
public:
    VRConfigStore() = default;

    // Load from `iniPath` (or `VRConfig::GetDefaultIniPath()` when empty),
    // auto-creating commented defaults if absent.
    bool Initialize(const std::wstring& iniPath = L"");

    // Check file last-write timestamp at most once every `minIntervalSeconds`.
    // Returns true if the file changed on disk and was reloaded.
    bool PollHotReload(double minIntervalSeconds = 1.0);

    // Thread-safe copy of the active configuration.
    VRConfig GetSnapshot() const;

    // Thread-safe runtime update (optionally persisting back to `bf1vr.ini`).
    void Update(const VRConfig& newConfig, bool saveToDisk = false);

    std::wstring GetPath() const;

private:
    bool QueryFileWriteTimeLocked(uint64_t& outWriteTime) const;

    mutable std::mutex m_mutex;
    std::wstring m_iniPath;
    VRConfig m_config;
    uint64_t m_lastWriteTime = 0;
    std::chrono::steady_clock::time_point m_lastCheckTime{};
    bool m_initialized = false;
};

} // namespace bf1vr
