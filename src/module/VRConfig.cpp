#include "VRConfig.hpp"
#include "Logger.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace bf1vr {

namespace {

std::string Trim(std::string s) {
    auto isSpace = [](unsigned char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.front()))) {
        s.erase(s.begin());
    }
    while (!s.empty() && isSpace(static_cast<unsigned char>(s.back()))) {
        s.pop_back();
    }
    return s;
}

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool ParseBoolValue(const std::string& raw, bool& outVal) {
    const std::string v = ToLowerAscii(Trim(raw));
    if (v == "true" || v == "1" || v == "yes" || v == "on") {
        outVal = true;
        return true;
    }
    if (v == "false" || v == "0" || v == "no" || v == "off") {
        outVal = false;
        return true;
    }
    return false;
}

bool ParseFloatValue(const std::string& raw, float& outVal) {
    const std::string v = Trim(raw);
    if (v.empty()) return false;
    char* endPtr = nullptr;
    const float parsed = std::strtof(v.c_str(), &endPtr);
    if (endPtr == v.c_str() || !std::isfinite(parsed)) {
        return false;
    }
    outVal = parsed;
    return true;
}

float SanitizeFloat(float value, float fallback, float minVal, float maxVal) {
    if (!std::isfinite(value)) {
        value = fallback;
    }
    return std::clamp(value, minVal, maxVal);
}

bool ApplyKeyValueUnsanitized(VRConfig& cfg, const std::string& rawKey, const std::string& rawVal) {
    const std::string key = ToLowerAscii(Trim(rawKey));
    const std::string val = Trim(rawVal);

    bool bVal = false;
    float fVal = 0.0f;

    if (key == "enablecomfortvignette" && ParseBoolValue(val, bVal)) {
        cfg.enableComfortVignette = bVal;
        return true;
    }
    if (key == "comfortvignetteinnerradius" && ParseFloatValue(val, fVal)) {
        cfg.comfortVignetteInnerRadius = fVal;
        return true;
    }
    if (key == "comfortvignetteouterradius" && ParseFloatValue(val, fVal)) {
        cfg.comfortVignetteOuterRadius = fVal;
        return true;
    }
    if (key == "enabledynamic3dreticle" && ParseBoolValue(val, bVal)) {
        cfg.enableDynamic3DReticle = bVal;
        return true;
    }
    if ((key == "immersivemode" || key == "enableimmersivemode") && ParseBoolValue(val, bVal)) {
        cfg.immersiveMode = bVal;
        return true;
    }
    if (key == "snapturndegrees" && ParseFloatValue(val, fVal)) {
        cfg.snapTurnDegrees = fVal;
        return true;
    }
    if (key == "resolutionscale" && ParseFloatValue(val, fVal)) {
        cfg.resolutionScale = fVal;
        return true;
    }
    if (key == "cinemafollowyawthresholddeg" && ParseFloatValue(val, fVal)) {
        cfg.cinemaFollowYawThresholdDeg = fVal;
        return true;
    }
    if (key == "cinemafollowpitchthresholddeg" && ParseFloatValue(val, fVal)) {
        cfg.cinemaFollowPitchThresholdDeg = fVal;
        return true;
    }
    if (key == "autosprintstickthreshold" && ParseFloatValue(val, fVal)) {
        cfg.autoSprintStickThreshold = fVal;
        return true;
    }
    if (key == "physicalcrouchdropmeters" && ParseFloatValue(val, fVal)) {
        cfg.physicalCrouchDropMeters = fVal;
        return true;
    }
    if (key == "foregripsnapradiusmeters" && ParseFloatValue(val, fVal)) {
        cfg.foregripSnapRadiusMeters = fVal;
        return true;
    }
    if (key == "foregripreleaseradiusmeters" && ParseFloatValue(val, fVal)) {
        cfg.foregripReleaseRadiusMeters = fVal;
        return true;
    }
    if (key == "foregriphintradiusmeters" && ParseFloatValue(val, fVal)) {
        cfg.foregripHintRadiusMeters = fVal;
        return true;
    }
    if (key == "onehandedweightdamping" && ParseFloatValue(val, fVal)) {
        cfg.oneHandedWeightDamping = fVal;
        return true;
    }
    if (key == "virtualgunstockstrength" && ParseFloatValue(val, fVal)) {
        cfg.virtualGunstockStrength = fVal;
        return true;
    }
    if (key == "hapticsstrength" && ParseFloatValue(val, fVal)) {
        cfg.hapticsStrength = fVal;
        return true;
    }
    if (key == "weaponaimpitchoffsetdeg" && ParseFloatValue(val, fVal)) {
        cfg.weaponAimPitchOffsetDeg = fVal;
        return true;
    }
    if (key == "weaponaimyawoffsetdeg" && ParseFloatValue(val, fVal)) {
        cfg.weaponAimYawOffsetDeg = fVal;
        return true;
    }
    if (key == "weaponaimrolloffsetdeg" && ParseFloatValue(val, fVal)) {
        cfg.weaponAimRollOffsetDeg = fVal;
        return true;
    }
    if (key == "weaponposoffsetright" && ParseFloatValue(val, fVal)) {
        cfg.weaponPosOffsetRight = fVal;
        return true;
    }
    if (key == "weaponposoffsetup" && ParseFloatValue(val, fVal)) {
        cfg.weaponPosOffsetUp = fVal;
        return true;
    }
    if (key == "weaponposoffsetforward" && ParseFloatValue(val, fVal)) {
        cfg.weaponPosOffsetForward = fVal;
        return true;
    }
    if (key == "mountedweaponpitchoffsetdeg" && ParseFloatValue(val, fVal)) {
        cfg.mountedWeaponPitchOffsetDeg = fVal;
        return true;
    }
    if (key == "turretsticksensitivity" && ParseFloatValue(val, fVal)) {
        cfg.turretStickSensitivity = fVal;
        return true;
    }
    if ((key == "tripod_aim_sensitivity" || key == "tripodaimsensitivity") && ParseFloatValue(val, fVal)) {
        cfg.tripodAimSensitivity = fVal;
        return true;
    }
    if (key == "chestgrenadepulldistancemeters" && ParseFloatValue(val, fVal)) {
        cfg.chestGrenadePullDistanceMeters = fVal;
        return true;
    }
    if (key == "tripodtwohandsmoothhz" && ParseFloatValue(val, fVal)) {
        cfg.tripodTwoHandSmoothHz = fVal;
        return true;
    }
    if (key == "hide1ptorsomesh" && ParseBoolValue(val, bVal)) {
        cfg.hide1pTorsoMesh = bVal;
        return true;
    }
    if (key == "enable1parmik" && ParseBoolValue(val, bVal)) {
        cfg.enable1pArmIk = bVal;
        return true;
    }
    if (key == "showinhmddebugpanel" && ParseBoolValue(val, bVal)) {
        cfg.showInHmdDebugPanel = bVal;
        return true;
    }
    if (key == "enableasyncxrsubmit" && ParseBoolValue(val, bVal)) {
        cfg.enableAsyncXrSubmit = bVal;
        return true;
    }
    if (key == "unlockenginemultithreading" && ParseBoolValue(val, bVal)) {
        cfg.unlockEngineMultithreading = bVal;
        return true;
    }
    if (key == "reuselefteyesunshadows" && ParseBoolValue(val, bVal)) {
        cfg.reuseLeftEyeSunShadows = bVal;
        return true;
    }
    if (key == "openxrruntime") {
        cfg.openxrRuntime = val;
        return true;
    }
    return false;
}

} // namespace

std::string VRConfig::NormalizeOpenXrRuntime(const std::string& raw) {
    const std::string normalized = ToLowerAscii(Trim(raw));
    if (normalized == "auto" ||
        normalized == "vdxr" ||
        normalized == "steamvr" ||
        normalized == "oculus" ||
        normalized == "pico")
    {
        return normalized;
    }
    return "auto";
}

void VRConfig::Sanitize() {
    comfortVignetteInnerRadius = SanitizeFloat(comfortVignetteInnerRadius, 0.36f, 0.05f, 0.90f);
    comfortVignetteOuterRadius = SanitizeFloat(
        comfortVignetteOuterRadius,
        0.54f,
        comfortVignetteInnerRadius + 0.02f,
        1.00f);

    resolutionScale = SanitizeFloat(resolutionScale, 1.0f, 0.50f, 2.00f);
    cinemaFollowYawThresholdDeg   = SanitizeFloat(cinemaFollowYawThresholdDeg, 28.0f, 10.0f, 60.0f);
    cinemaFollowPitchThresholdDeg = SanitizeFloat(cinemaFollowPitchThresholdDeg, 18.0f, 8.0f, 45.0f);
    snapTurnDegrees = SanitizeFloat(snapTurnDegrees, 45.0f, 15.0f, 90.0f);
    autoSprintStickThreshold = SanitizeFloat(autoSprintStickThreshold, 0.88f, 0.50f, 0.99f);
    physicalCrouchDropMeters = SanitizeFloat(physicalCrouchDropMeters, 0.32f, 0.15f, 0.65f);

    foregripSnapRadiusMeters = SanitizeFloat(foregripSnapRadiusMeters, 0.38f, 0.08f, 0.60f);
    const float minRelease = std::max(foregripSnapRadiusMeters + 0.03f, 0.12f);
    foregripReleaseRadiusMeters = SanitizeFloat(foregripReleaseRadiusMeters, 0.48f, minRelease, 0.80f);
    foregripHintRadiusMeters = SanitizeFloat(foregripHintRadiusMeters, 0.40f, 0.10f, 0.60f);
    oneHandedWeightDamping = SanitizeFloat(oneHandedWeightDamping, 1.0f, 0.0f, 2.5f);
    virtualGunstockStrength = SanitizeFloat(virtualGunstockStrength, 0.75f, 0.0f, 1.0f);
    hapticsStrength = SanitizeFloat(hapticsStrength, 1.0f, 0.0f, 2.0f);

    weaponAimPitchOffsetDeg = SanitizeFloat(weaponAimPitchOffsetDeg, 0.0f, -60.0f, 60.0f);
    weaponAimYawOffsetDeg   = SanitizeFloat(weaponAimYawOffsetDeg, 0.0f, -45.0f, 45.0f);
    weaponAimRollOffsetDeg  = SanitizeFloat(weaponAimRollOffsetDeg, 0.0f, -45.0f, 45.0f);
    weaponPosOffsetRight    = SanitizeFloat(weaponPosOffsetRight, 0.0f, -0.25f, 0.25f);
    weaponPosOffsetUp       = SanitizeFloat(weaponPosOffsetUp, 0.0f, -0.25f, 0.25f);
    weaponPosOffsetForward  = SanitizeFloat(weaponPosOffsetForward, 0.0f, -0.35f, 0.35f);

    mountedWeaponPitchOffsetDeg    = SanitizeFloat(mountedWeaponPitchOffsetDeg, -25.0f, -60.0f, 45.0f);
    turretStickSensitivity         = SanitizeFloat(turretStickSensitivity, 1.0f, 0.15f, 4.0f);
    tripodAimSensitivity           = SanitizeFloat(tripodAimSensitivity, 1.0f, 0.25f, 4.00f);
    chestGrenadePullDistanceMeters = SanitizeFloat(chestGrenadePullDistanceMeters, 0.22f, 0.10f, 0.45f);
    tripodTwoHandSmoothHz          = SanitizeFloat(tripodTwoHandSmoothHz, 8.5f, 2.0f, 30.0f);

    openxrRuntime = NormalizeOpenXrRuntime(openxrRuntime);
}

bool VRConfig::SetKeyValue(const std::string& key, const std::string& value) {
    if (!ApplyKeyValueUnsanitized(*this, key, value)) {
        return false;
    }
    Sanitize();
    return true;
}

bool VRConfig::ParseFromString(const std::string& content) {
    std::istringstream stream(content);
    std::string line;
    bool firstLine = true;
    bool parsedAny = false;

    while (std::getline(stream, line)) {
        if (firstLine) {
            firstLine = false;
            if (line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }

        // Strip inline comments (# or ;)
        const size_t hashPos = line.find('#');
        const size_t semiPos = line.find(';');
        const size_t commentPos = std::min(hashPos, semiPos);
        if (commentPos != std::string::npos) {
            line.erase(commentPos);
        }

        line = Trim(line);
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') continue;

        const size_t eqPos = line.find('=');
        if (eqPos == std::string::npos) continue;

        const std::string key = line.substr(0, eqPos);
        const std::string val = line.substr(eqPos + 1);
        if (ApplyKeyValueUnsanitized(*this, key, val)) {
            parsedAny = true;
        }
    }

    Sanitize();
    return parsedAny;
}

std::string VRConfig::SerializeToString() const {
    VRConfig clean = *this;
    clean.Sanitize();

    std::ostringstream ss;
    ss << std::fixed << std::setprecision(3);
    ss << "# Battlefield 1 VR Mod Configuration (bf1vr.ini)\n";
    ss << "# Changes saved to this file are hot-reloaded automatically at runtime.\n\n";

    ss << "[ComfortAndVisuals]\n";
    ss << "# Smooth peripheral black vignette during forced 3D cameras (cutscenes/death/melee takedowns)\n";
    ss << "enableComfortVignette = " << (clean.enableComfortVignette ? "true" : "false") << "\n";
    ss << "# Vignette normalized inner/outer fade radii around optical center [0.05..1.00]\n";
    ss << "comfortVignetteInnerRadius = " << clean.comfortVignetteInnerRadius << "\n";
    ss << "comfortVignetteOuterRadius = " << clean.comfortVignetteOuterRadius << "\n";
    ss << "# Toggle 3D hit-depth dynamic reticle (false = pure hardcore iron sights)\n";
    ss << "enableDynamic3DReticle = " << (clean.enableDynamic3DReticle ? "true" : "false") << "\n";
    ss << "# Immersive zero-UI mode during combat (hides all native BF1 UI and VR 3D overlays; menus & X-peek still restore UI)\n";
    ss << "immersiveMode = " << (clean.immersiveMode ? "true" : "false") << "\n";
    ss << "# Multiplier on SteamVR recommended per-eye square resolution [0.50..2.00]\n";
    ss << "resolutionScale = " << clean.resolutionScale << "\n";
    ss << "# Cinema screen horizontal gaze deadzone (degrees) before lazy-follow recentering [10.0..60.0]\n";
    ss << "cinemaFollowYawThresholdDeg = " << clean.cinemaFollowYawThresholdDeg << "\n";
    ss << "# Cinema screen vertical gaze deadzone (degrees) before lazy-follow recentering [8.0..45.0]\n";
    ss << "cinemaFollowPitchThresholdDeg = " << clean.cinemaFollowPitchThresholdDeg << "\n\n";

    ss << "[LocomotionAndStance]\n";
    ss << "# Right-stick horizontal snap turn angle in degrees [15.0..90.0]\n";
    ss << "snapTurnDegrees = " << clean.snapTurnDegrees << "\n";
    ss << "# Left-stick outer-ring radial threshold for auto-sprint when not aiming down sights [0.50..0.99]\n";
    ss << "autoSprintStickThreshold = " << clean.autoSprintStickThreshold << "\n";
    ss << "# Physical HMD height drop from calibrated standing eye height to trigger crouch (meters) [0.15..0.65]\n";
    ss << "physicalCrouchDropMeters = " << clean.physicalCrouchDropMeters << "\n\n";

    ss << "[ForegripAndHaptics]\n";
    ss << "# Left-hand proximity radius to snap onto weapon foregrip (meters) [0.08..0.60]\n";
    ss << "foregripSnapRadiusMeters = " << clean.foregripSnapRadiusMeters << "\n";
    ss << "# Legacy foregrip release radius (meters) [0.12..0.80] (two-handed grip now stays locked until Left Grip is released)\n";
    ss << "foregripReleaseRadiusMeters = " << clean.foregripReleaseRadiusMeters << "\n";
    ss << "# Left-hand proximity radius to display subtle 3D foregrip snap hint ring (meters) [0.10..0.60]\n";
    ss << "foregripHintRadiusMeters = " << clean.foregripHintRadiusMeters << "\n";
    ss << "# Simulated one-handed long-gun weight inertia multiplier (0 = off, 1 = default, 2.5 = heavy) [0.00..2.50]\n";
    ss << "oneHandedWeightDamping = " << clean.oneHandedWeightDamping << "\n";
    ss << "# Left-Trigger pure VR virtual gunstock micro-tremor stabilization strength [0.00..1.00]\n";
    ss << "virtualGunstockStrength = " << clean.virtualGunstockStrength << "\n";
    ss << "# Global OpenXR haptic feedback strength multiplier [0.00..2.00]\n";
    ss << "hapticsStrength = " << clean.hapticsStrength << "\n\n";

    ss << "[WeaponErgonomics]\n";
    ss << "# Local controller Aim-pose angular offsets in degrees (Pitch [-60..60], Yaw/Roll [-45..45])\n";
    ss << "weaponAimPitchOffsetDeg = " << clean.weaponAimPitchOffsetDeg << "\n";
    ss << "weaponAimYawOffsetDeg = " << clean.weaponAimYawOffsetDeg << "\n";
    ss << "weaponAimRollOffsetDeg = " << clean.weaponAimRollOffsetDeg << "\n";
    ss << "# Local weapon translation offsets in meters (Right/Up [-0.25..0.25], Forward [-0.35..0.35])\n";
    ss << "weaponPosOffsetRight = " << clean.weaponPosOffsetRight << "\n";
    ss << "weaponPosOffsetUp = " << clean.weaponPosOffsetUp << "\n";
    ss << "weaponPosOffsetForward = " << clean.weaponPosOffsetForward << "\n\n";

    ss << "# ---- Mounted Weapons & Vehicle Turrets ----\n";
    ss << "[MountedWeaponsAndTurrets]\n";
    ss << "# Extra local +X pitch offset (degrees) added on top of -45 deg for controller-pointed mounted MGs [-60.0..45.0]\n";
    ss << "mountedWeaponPitchOffsetDeg = " << clean.mountedWeaponPitchOffsetDeg << "\n";
    ss << "# Right-stick sensitivity multiplier for damped tank/cannon turret seats [0.15..4.00]\n";
    ss << "turretStickSensitivity = " << clean.turretStickSensitivity << "\n";
    ss << "# Unified sensitivity multiplier for bracket/pintle/tripod mounted weapons [0.25..4.00]\n";
    ss << "tripod_aim_sensitivity = " << clean.tripodAimSensitivity << "\n";
    ss << "# Pull distance from chest grab point (body-local meters) to quick-throw grenade [0.10..0.45]\n";
    ss << "chestGrenadePullDistanceMeters = " << clean.chestGrenadePullDistanceMeters << "\n";
    ss << "# Low-pass smoothing cutoff (Hz) when holding BOTH spade grips on a tripod MG [2.00..30.00]\n";
    ss << "tripodTwoHandSmoothHz = " << clean.tripodTwoHandSmoothHz << "\n\n";

    ss << "[FirstPersonBodyAndDebug]\n";
    ss << "# Hide headless 1P soldier torso/collar mesh to prevent near-plane HMD clipping\n";
    ss << "hide1pTorsoMesh = " << (clean.hide1pTorsoMesh ? "true" : "false") << "\n";
    ss << "# Enable post-Ant analytical 2-bone 1P arm IK driven by VR controllers\n";
    ss << "enable1pArmIk = " << (clean.enable1pArmIk ? "true" : "false") << "\n";
    ss << "# Show compact 3D in-HMD input/profile/IK debug card above Left-Wrist HUD (Left Grip + X toggles)\n";
    ss << "showInHmdDebugPanel = " << (clean.showInHmdDebugPanel ? "true" : "false") << "\n\n";

    ss << "[Performance]\n";
    ss << "# Dedicated cross-core D3D11.4 pipelined OpenXR submit thread (false = synchronous TID_Dx fallback)\n";
    ss << "enableAsyncXrSubmit = " << (clean.enableAsyncXrSubmit ? "true" : "false") << "\n";
    ss << "# Runtime Frostbite parallel culling & DX11 command-list dispatcher job scaling across logical CPU threads\n";
    ss << "unlockEngineMultithreading = " << (clean.unlockEngineMultithreading ? "true" : "false") << "\n";
    ss << "# Reuse Pass-0 directional shadowmaps on same-tick Pass-1 right eye when verified visually lossless\n";
    ss << "reuseLeftEyeSunShadows = " << (clean.reuseLeftEyeSunShadows ? "true" : "false") << "\n\n";

    ss << "[OpenXR]\n";
    ss << "# Preferred OpenXR runtime: auto | vdxr | steamvr | oculus | pico\n";
    ss << "openxrRuntime = " << clean.openxrRuntime << "\n";

    return ss.str();
}

bool VRConfig::LoadFromFile(const std::wstring& path, bool createIfMissing) {
    if (path.empty()) {
        Sanitize();
        return false;
    }

    std::ifstream in(std::filesystem::path(path), std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        Sanitize();
        if (createIfMissing) {
            const bool saved = SaveToFile(path);
            if (saved) {
                bf1vr::Log("[VRConfig] Created default bf1vr.ini next to dxgi.dll.");
            }
            return saved;
        }
        return false;
    }

    std::ostringstream buffer;
    buffer << in.rdbuf();
    in.close();

    ParseFromString(buffer.str());
    Sanitize();
    return true;
}

bool VRConfig::SaveToFile(const std::wstring& path) const {
    if (path.empty()) return false;

    std::ofstream out(std::filesystem::path(path), std::ios::out | std::ios::trunc | std::ios::binary);
    if (!out.is_open()) {
        return false;
    }

    const std::string text = SerializeToString();
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    return out.good();
}

std::wstring VRConfig::GetDefaultIniPath() {
    wchar_t modulePath[MAX_PATH]{};
    HMODULE hThis = nullptr;
    if (GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&VRConfig::GetDefaultIniPath),
            &hThis) &&
        hThis != nullptr)
    {
        const DWORD len = GetModuleFileNameW(hThis, modulePath, MAX_PATH);
        if (len > 0 && len < MAX_PATH) {
            std::wstring full(modulePath, len);
            const size_t slash = full.find_last_of(L"\\/");
            if (slash != std::wstring::npos) {
                return full.substr(0, slash + 1) + L"bf1vr.ini";
            }
        }
    }
    return L"bf1vr.ini";
}

FrostbiteThreadBudget ComputeFrostbiteThreadBudget(
    uint32_t logicalThreads,
    uint32_t physicalCores)
{
    FrostbiteThreadBudget b{};

    if (logicalThreads == 0) {
        logicalThreads = (physicalCores > 0) ? physicalCores : 8u;
    }
    logicalThreads = std::clamp(logicalThreads, 2u, 64u);

    if (physicalCores == 0) {
        physicalCores = (std::max)(1u, logicalThreads / 2u);
    }
    physicalCores = std::clamp(physicalCores, 1u, logicalThreads);

    b.logicalThreads = logicalThreads;
    b.physicalCores = physicalCores;
    b.maxProcessorCount = std::clamp(logicalThreads, 4u, 32u);
    b.minFreeProcessorCount = 0u;

    const uint32_t reservedMainThreads = (b.maxProcessorCount >= 8u) ? 2u : 1u;
    b.workerJobCount = std::clamp(b.maxProcessorCount - reservedMainThreads, 2u, 24u);

    const uint32_t scaledJobs = (b.workerJobCount * 3u) / 4u;
    b.parallelDispatchers = std::clamp(scaledJobs, 2u, 16u);
    b.cullJobCount = std::clamp(scaledJobs, 2u, 16u);
    return b;
}

bool VRConfigStore::Initialize(const std::wstring& iniPath) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_iniPath = iniPath.empty() ? VRConfig::GetDefaultIniPath() : iniPath;
    m_config = VRConfig{};

    const bool ok = m_config.LoadFromFile(m_iniPath, true);
    m_lastWriteTime = 0;
    QueryFileWriteTimeLocked(m_lastWriteTime);
    m_lastCheckTime = std::chrono::steady_clock::now();
    m_initialized = true;

    std::ostringstream ss;
    ss << std::fixed << std::setprecision(2)
       << "[VRConfig] Loaded config: vignette=" << (m_config.enableComfortVignette ? "on" : "off")
       << " (" << m_config.comfortVignetteInnerRadius << ".." << m_config.comfortVignetteOuterRadius << ")"
       << " reticle3D=" << (m_config.enableDynamic3DReticle ? "on" : "off")
       << " immersive=" << (m_config.immersiveMode ? "on" : "off")
       << " resScale=" << m_config.resolutionScale
       << " snapDeg=" << m_config.snapTurnDegrees
       << " haptics=" << m_config.hapticsStrength
       << " weightDamp=" << m_config.oneHandedWeightDamping
       << " gunstock=" << m_config.virtualGunstockStrength
       << " mountedPitch=" << m_config.mountedWeaponPitchOffsetDeg
       << " turretSens=" << m_config.turretStickSensitivity
       << " tripodSens=" << m_config.tripodAimSensitivity
       << " chestPull=" << m_config.chestGrenadePullDistanceMeters
       << " tripodHz=" << m_config.tripodTwoHandSmoothHz
       << " hide1pTorso=" << (m_config.hide1pTorsoMesh ? "1" : "0")
       << " armIk=" << (m_config.enable1pArmIk ? "1" : "0")
       << " debugHud=" << (m_config.showInHmdDebugPanel ? "1" : "0")
       << " asyncXr=" << (m_config.enableAsyncXrSubmit ? "1" : "0")
       << " multicore=" << (m_config.unlockEngineMultithreading ? "1" : "0")
       << " reuseShadow=" << (m_config.reuseLeftEyeSunShadows ? "1" : "0")
       << " openxrRuntime=" << m_config.openxrRuntime
       << " aimOfs=(" << m_config.weaponAimPitchOffsetDeg << "," << m_config.weaponAimYawOffsetDeg << "," << m_config.weaponAimRollOffsetDeg << ")";
    bf1vr::Log(ss.str());
    return ok;
}

bool VRConfigStore::PollHotReload(double minIntervalSeconds) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_initialized || m_iniPath.empty()) {
        return false;
    }

    const auto now = std::chrono::steady_clock::now();
    const double elapsed = std::chrono::duration<double>(now - m_lastCheckTime).count();
    if (elapsed < minIntervalSeconds) {
        return false;
    }
    m_lastCheckTime = now;

    uint64_t currentWriteTime = 0;
    if (!QueryFileWriteTimeLocked(currentWriteTime)) {
        return false;
    }
    if (currentWriteTime == m_lastWriteTime) {
        return false;
    }

    VRConfig reloaded = m_config;
    if (!reloaded.LoadFromFile(m_iniPath, false)) {
        return false;
    }

    m_config = reloaded;
    m_lastWriteTime = currentWriteTime;
    std::ostringstream ss;
    ss << "[VRConfig] Hot-reloaded bf1vr.ini after disk change: reticle3D="
       << (m_config.enableDynamic3DReticle ? "on" : "off")
       << " immersive=" << (m_config.immersiveMode ? "on" : "off")
       << " vignette=" << (m_config.enableComfortVignette ? "on" : "off");
    bf1vr::Log(ss.str());
    return true;
}

VRConfig VRConfigStore::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_config;
}

void VRConfigStore::Update(const VRConfig& newConfig, bool saveToDisk) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_config = newConfig;
    m_config.Sanitize();
    if (saveToDisk && !m_iniPath.empty()) {
        if (m_config.SaveToFile(m_iniPath)) {
            QueryFileWriteTimeLocked(m_lastWriteTime);
        }
    }
}

std::wstring VRConfigStore::GetPath() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_iniPath;
}

bool VRConfigStore::QueryFileWriteTimeLocked(uint64_t& outWriteTime) const {
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(m_iniPath.c_str(), GetFileExInfoStandard, &attr)) {
        return false;
    }
    ULARGE_INTEGER li{};
    li.LowPart = attr.ftLastWriteTime.dwLowDateTime;
    li.HighPart = attr.ftLastWriteTime.dwHighDateTime;
    outWriteTime = li.QuadPart;
    return true;
}

} // namespace bf1vr
