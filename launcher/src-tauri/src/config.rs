use serde::{Deserialize, Serialize};
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LauncherSettings {
    pub game_dir: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase", default)]
pub struct VrUserConfig {
    pub snap_turn_degrees: f64,
    #[serde(rename = "enableDynamic3DReticle")]
    pub enable_dynamic_3d_reticle: bool,
    pub immersive_mode: bool,
    pub enable_comfort_vignette: bool,
    pub turret_stick_sensitivity: f64,
    pub tripod_aim_sensitivity: f64,
    pub one_handed_weight_damping: f64,
    pub weapon_aim_pitch_offset_deg: f64,
    pub resolution_scale: f64,
    pub openxr_runtime: String,
}

impl Default for VrUserConfig {
    fn default() -> Self {
        Self {
            snap_turn_degrees: 45.0,
            enable_dynamic_3d_reticle: true,
            immersive_mode: false,
            enable_comfort_vignette: true,
            turret_stick_sensitivity: 1.0,
            tripod_aim_sensitivity: 1.0,
            one_handed_weight_damping: 1.0,
            weapon_aim_pitch_offset_deg: 0.0,
            resolution_scale: 1.0,
            openxr_runtime: "auto".to_string(),
        }
    }
}

pub fn normalize_openxr_runtime_setting(raw: &str) -> String {
    match raw.trim().to_ascii_lowercase().as_str() {
        "vdxr" => "vdxr".to_string(),
        "steamvr" => "steamvr".to_string(),
        "oculus" => "oculus".to_string(),
        "pico" => "pico".to_string(),
        "auto" => "auto".to_string(),
        _ => "auto".to_string(),
    }
}

fn sanitize_f64(val: f64, fallback: f64, min_v: f64, max_v: f64) -> f64 {
    if !val.is_finite() {
        fallback
    } else {
        val.clamp(min_v, max_v)
    }
}

impl VrUserConfig {
    pub fn sanitized(&self) -> Self {
        Self {
            snap_turn_degrees: sanitize_f64(self.snap_turn_degrees, 45.0, 15.0, 90.0),
            enable_dynamic_3d_reticle: self.enable_dynamic_3d_reticle,
            immersive_mode: self.immersive_mode,
            enable_comfort_vignette: self.enable_comfort_vignette,
            turret_stick_sensitivity: sanitize_f64(self.turret_stick_sensitivity, 1.0, 0.15, 4.0),
            tripod_aim_sensitivity: sanitize_f64(self.tripod_aim_sensitivity, 1.0, 0.25, 4.00),
            one_handed_weight_damping: sanitize_f64(self.one_handed_weight_damping, 1.0, 0.0, 2.5),
            weapon_aim_pitch_offset_deg: sanitize_f64(
                self.weapon_aim_pitch_offset_deg,
                0.0,
                -60.0,
                60.0,
            ),
            resolution_scale: sanitize_f64(self.resolution_scale, 1.0, 0.50, 2.00),
            openxr_runtime: normalize_openxr_runtime_setting(&self.openxr_runtime),
        }
    }
}

#[cfg(test)]
pub fn launcher_data_dir() -> PathBuf {
    use std::sync::OnceLock;
    static TEST_DATA_DIR: OnceLock<PathBuf> = OnceLock::new();
    TEST_DATA_DIR
        .get_or_init(|| {
            let dir = std::env::temp_dir().join(format!(
                "bf1vr_launcher_test_data_{}",
                std::process::id()
            ));
            let _ = fs::create_dir_all(&dir);
            dir
        })
        .clone()
}

#[cfg(not(test))]
pub fn launcher_data_dir() -> PathBuf {
    if let Ok(local_app_data) = std::env::var("LOCALAPPDATA") {
        let trimmed = local_app_data.trim();
        if !trimmed.is_empty() {
            return PathBuf::from(trimmed).join("BF1VRLauncher");
        }
    }
    std::env::temp_dir().join("BF1VRLauncher")
}

pub fn launcher_settings_path() -> PathBuf {
    launcher_data_dir().join("launcher_settings.json")
}

pub fn load_launcher_settings() -> LauncherSettings {
    let path = launcher_settings_path();
    let Ok(content) = fs::read_to_string(&path) else {
        return LauncherSettings::default();
    };
    serde_json::from_str(&content).unwrap_or_default()
}

pub fn save_launcher_settings(settings: &LauncherSettings) -> Result<(), String> {
    let path = launcher_settings_path();
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("无法创建配置目录: {e}"))?;
    }
    let json = serde_json::to_string_pretty(settings)
        .map_err(|e| format!("序列化启动器配置失败: {e}"))?;
    fs::write(&path, json).map_err(|e| format!("写入启动器配置失败: {e}"))
}

fn parse_bool_ini(raw: &str) -> Option<bool> {
    match raw.trim().to_ascii_lowercase().as_str() {
        "true" | "1" | "yes" | "on" => Some(true),
        "false" | "0" | "no" | "off" => Some(false),
        _ => None,
    }
}

pub fn parse_bf1vr_ini(content: &str) -> VrUserConfig {
    let mut cfg = VrUserConfig::default();
    for raw_line in content.lines() {
        let line = raw_line.trim();
        if line.is_empty() || line.starts_with('#') || line.starts_with(';') || line.starts_with('[')
        {
            continue;
        }
        let Some((k, v)) = line.split_once('=') else {
            continue;
        };
        let key = k.trim().to_ascii_lowercase();
        let val = v.trim();
        match key.as_str() {
            "snapturndegrees" => {
                if let Ok(n) = val.parse::<f64>() {
                    cfg.snap_turn_degrees = n;
                }
            }
            "enabledynamic3dreticle" => {
                if let Some(b) = parse_bool_ini(val) {
                    cfg.enable_dynamic_3d_reticle = b;
                }
            }
            "immersivemode" | "enableimmersivemode" => {
                if let Some(b) = parse_bool_ini(val) {
                    cfg.immersive_mode = b;
                }
            }
            "enablecomfortvignette" => {
                if let Some(b) = parse_bool_ini(val) {
                    cfg.enable_comfort_vignette = b;
                }
            }
            "turretsticksensitivity" => {
                if let Ok(n) = val.parse::<f64>() {
                    cfg.turret_stick_sensitivity = n;
                }
            }
            "tripod_aim_sensitivity" | "tripodaimsensitivity" => {
                if let Ok(n) = val.parse::<f64>() {
                    cfg.tripod_aim_sensitivity = n;
                }
            }
            "onehandedweightdamping" => {
                if let Ok(n) = val.parse::<f64>() {
                    cfg.one_handed_weight_damping = n;
                }
            }
            "weaponaimpitchoffsetdeg" => {
                if let Ok(n) = val.parse::<f64>() {
                    cfg.weapon_aim_pitch_offset_deg = n;
                }
            }
            "resolutionscale" => {
                if let Ok(n) = val.parse::<f64>() {
                    cfg.resolution_scale = n;
                }
            }
            "openxrruntime" => {
                cfg.openxr_runtime = normalize_openxr_runtime_setting(val);
            }
            _ => {}
        }
    }
    cfg.sanitized()
}

pub fn default_bf1vr_ini_content(config: &VrUserConfig) -> String {
    let c = config.sanitized();
    format!(
        "# Battlefield 1 VR Mod Configuration (bf1vr.ini)\n\
# Changes saved to this file are hot-reloaded automatically at runtime.\n\
\n\
[ComfortAndVisuals]\n\
# Smooth peripheral black vignette during forced 3D cameras (cutscenes/death/melee takedowns)\n\
enableComfortVignette = {}\n\
# Vignette normalized inner/outer fade radii around optical center [0.05..1.00]\n\
comfortVignetteInnerRadius = 0.380\n\
comfortVignetteOuterRadius = 0.780\n\
# Toggle 3D hit-depth dynamic reticle (false = pure hardcore iron sights)\n\
enableDynamic3DReticle = {}\n\
# Immersive zero-UI mode during combat (hides all native BF1 UI and VR 3D overlays; menus & X-peek still restore UI)\n\
immersiveMode = {}\n\
# Multiplier on OpenXR recommended per-eye square resolution [0.50..2.00]\n\
resolutionScale = {:.3}\n\
# Cinema screen horizontal gaze deadzone (degrees) before lazy-follow recentering [10.0..60.0]\n\
cinemaFollowYawThresholdDeg = 28.000\n\
# Cinema screen vertical gaze deadzone (degrees) before lazy-follow recentering [8.0..45.0]\n\
cinemaFollowPitchThresholdDeg = 20.000\n\
\n\
[LocomotionAndStance]\n\
# Right-stick horizontal snap turn angle in degrees [15.0..90.0]\n\
snapTurnDegrees = {:.3}\n\
# Left-stick outer-ring radial threshold for auto-sprint when not aiming down sights [0.50..0.99]\n\
autoSprintStickThreshold = 0.850\n\
# Physical HMD height drop from calibrated standing eye height to trigger crouch (meters) [0.15..0.65]\n\
physicalCrouchDropMeters = 0.350\n\
\n\
[ForegripAndHaptics]\n\
# Left-hand proximity radius to snap onto weapon foregrip (meters) [0.08..0.60]\n\
foregripSnapRadiusMeters = 0.350\n\
# Legacy foregrip release radius (meters) [0.12..0.80] (two-handed grip now stays locked until Left Grip is released)\n\
foregripReleaseRadiusMeters = 0.420\n\
# Left-hand proximity radius to display subtle 3D foregrip snap hint ring (meters) [0.10..0.60]\n\
foregripHintRadiusMeters = 0.380\n\
# Simulated one-handed long-gun weight inertia multiplier (0 = off, 1 = default, 2.5 = heavy) [0.00..2.50]\n\
oneHandedWeightDamping = {:.3}\n\
# Left-Trigger pure VR virtual gunstock micro-tremor stabilization strength [0.00..1.00]\n\
virtualGunstockStrength = 0.650\n\
# Global OpenXR haptic feedback strength multiplier [0.00..2.00]\n\
hapticsStrength = 1.000\n\
\n\
[WeaponErgonomics]\n\
# Local controller Aim-pose angular offsets in degrees (Pitch [-60..60], Yaw/Roll [-45..45])\n\
weaponAimPitchOffsetDeg = {:.3}\n\
weaponAimYawOffsetDeg = 0.000\n\
weaponAimRollOffsetDeg = 0.000\n\
# Local weapon translation offsets in meters (Right/Up [-0.25..0.25], Forward [-0.35..0.35])\n\
weaponPosOffsetRight = 0.000\n\
weaponPosOffsetUp = 0.000\n\
weaponPosOffsetForward = 0.000\n\
\n\
# ---- Mounted Weapons & Vehicle Turrets ----\n\
[MountedWeaponsAndTurrets]\n\
# Extra local +X pitch offset (degrees) added on top of -45 deg for controller-pointed mounted MGs [-60.0..45.0]\n\
mountedWeaponPitchOffsetDeg = 0.000\n\
# Right-stick sensitivity multiplier for damped tank/cannon turret seats [0.15..4.00]\n\
turretStickSensitivity = {:.3}\n\
# Unified sensitivity multiplier for bracket/pintle/tripod mounted weapons [0.25..4.00]\n\
tripod_aim_sensitivity = {:.3}\n\
# Pull distance from chest grab point (body-local meters) to quick-throw grenade [0.10..0.45]\n\
chestGrenadePullDistanceMeters = 0.240\n\
# Low-pass smoothing cutoff (Hz) when holding BOTH spade grips on a tripod MG [2.00..30.00]\n\
tripodTwoHandSmoothHz = 8.500\n\
\n\
[FirstPersonBodyAndDebug]\n\
# Hide headless 1P soldier torso/collar mesh to prevent near-plane HMD clipping\n\
hide1pTorsoMesh = true\n\
# Enable post-Ant analytical 2-bone 1P arm IK driven by VR controllers\n\
enable1pArmIk = true\n\
# Show compact 3D in-HMD input/profile/IK debug card above Left-Wrist HUD (Left Grip + X toggles)\n\
showInHmdDebugPanel = false\n\
\n\
[Performance]\n\
# Dedicated cross-core D3D11.4 pipelined OpenXR submit thread (false = synchronous TID_Dx fallback)\n\
enableAsyncXrSubmit = true\n\
# Runtime Frostbite parallel culling & DX11 command-list dispatcher job scaling across logical CPU threads\n\
unlockEngineMultithreading = true\n\
# Reuse Pass-0 directional shadowmaps on same-tick Pass-1 right eye when verified visually lossless\n\
reuseLeftEyeSunShadows = true\n\
\n\
[OpenXR]\n\
# Explicit OpenXR runtime selection: auto | vdxr | steamvr | oculus | pico\n\
openxrRuntime = {}\n",
        if c.enable_comfort_vignette { "true" } else { "false" },
        if c.enable_dynamic_3d_reticle { "true" } else { "false" },
        if c.immersive_mode { "true" } else { "false" },
        c.resolution_scale,
        c.snap_turn_degrees,
        c.one_handed_weight_damping,
        c.weapon_aim_pitch_offset_deg,
        c.turret_stick_sensitivity,
        c.tripod_aim_sensitivity,
        c.openxr_runtime,
    )
}

pub fn update_bf1vr_ini_preserving_all(existing: Option<&str>, config: &VrUserConfig) -> String {
    let c = config.sanitized();
    let Some(raw) = existing else {
        return default_bf1vr_ini_content(&c);
    };
    if raw.trim().is_empty() {
        return default_bf1vr_ini_content(&c);
    }

    let line_ending = if raw.contains("\r\n") { "\r\n" } else { "\n" };

    let entries: [(&[&str], &str, &str, String); 10] = [
        (
            &["enablecomfortvignette"],
            "enableComfortVignette",
            "ComfortAndVisuals",
            if c.enable_comfort_vignette { "true" } else { "false" }.to_string(),
        ),
        (
            &["enabledynamic3dreticle"],
            "enableDynamic3DReticle",
            "ComfortAndVisuals",
            if c.enable_dynamic_3d_reticle { "true" } else { "false" }.to_string(),
        ),
        (
            &["immersivemode", "enableimmersivemode"],
            "immersiveMode",
            "ComfortAndVisuals",
            if c.immersive_mode { "true" } else { "false" }.to_string(),
        ),
        (
            &["resolutionscale"],
            "resolutionScale",
            "ComfortAndVisuals",
            format!("{:.3}", c.resolution_scale),
        ),
        (
            &["snapturndegrees"],
            "snapTurnDegrees",
            "LocomotionAndStance",
            format!("{:.3}", c.snap_turn_degrees),
        ),
        (
            &["onehandedweightdamping"],
            "oneHandedWeightDamping",
            "ForegripAndHaptics",
            format!("{:.3}", c.one_handed_weight_damping),
        ),
        (
            &["weaponaimpitchoffsetdeg"],
            "weaponAimPitchOffsetDeg",
            "WeaponErgonomics",
            format!("{:.3}", c.weapon_aim_pitch_offset_deg),
        ),
        (
            &["turretsticksensitivity"],
            "turretStickSensitivity",
            "MountedWeaponsAndTurrets",
            format!("{:.3}", c.turret_stick_sensitivity),
        ),
        (
            &["tripod_aim_sensitivity", "tripodaimsensitivity"],
            "tripod_aim_sensitivity",
            "MountedWeaponsAndTurrets",
            format!("{:.3}", c.tripod_aim_sensitivity),
        ),
        (
            &["openxrruntime"],
            "openxrRuntime",
            "OpenXR",
            c.openxr_runtime.clone(),
        ),
    ];

    let mut seen = [false; 10];
    let mut lines: Vec<String> = Vec::new();

    for raw_line in raw.lines() {
        let trimmed = raw_line.trim();
        if trimmed.is_empty()
            || trimmed.starts_with('#')
            || trimmed.starts_with(';')
            || trimmed.starts_with('[')
        {
            lines.push(raw_line.to_string());
            continue;
        }
        let Some((k, _)) = trimmed.split_once('=') else {
            lines.push(raw_line.to_string());
            continue;
        };
        let key_lower = k.trim().to_ascii_lowercase();
        let mut matched_idx: Option<usize> = None;
        for (idx, (match_keys, _, _, _)) in entries.iter().enumerate() {
            if match_keys.contains(&key_lower.as_str()) {
                matched_idx = Some(idx);
                break;
            }
        }
        if let Some(idx) = matched_idx {
            if !seen[idx] {
                let (_, canon_key, _, ref new_val) = entries[idx];
                lines.push(format!("{canon_key} = {new_val}"));
                seen[idx] = true;
            }
            // Drop duplicate alias lines for the same managed key so the canonical line stays authoritative.
        } else {
            lines.push(raw_line.to_string());
        }
    }

    // Insert any missing keys under their canonical section (or append the section if absent)
    for (idx, (_, canon_key, section, new_val)) in entries.iter().enumerate() {
        if seen[idx] {
            continue;
        }
        let target_header = format!("[{}]", section.to_ascii_lowercase());
        let mut insert_pos: Option<usize> = None;
        for (i, line) in lines.iter().enumerate() {
            if line.trim().to_ascii_lowercase() == target_header {
                let mut end = i + 1;
                while end < lines.len() && !lines[end].trim().starts_with('[') {
                    end += 1;
                }
                while end > i + 1 && lines[end - 1].trim().is_empty() {
                    end -= 1;
                }
                insert_pos = Some(end);
                break;
            }
        }
        let kv_line = format!("{canon_key} = {new_val}");
        if let Some(pos) = insert_pos {
            lines.insert(pos, kv_line);
        } else {
            if !lines.is_empty() && !lines.last().unwrap().trim().is_empty() {
                lines.push(String::new());
            }
            lines.push(format!("[{section}]"));
            lines.push(kv_line);
        }
    }

    let mut out = lines.join(line_ending);
    out.push_str(line_ending);
    out
}

pub fn load_vr_config_from_path(ini_path: &Path) -> VrUserConfig {
    match fs::read_to_string(ini_path) {
        Ok(content) => parse_bf1vr_ini(&content),
        Err(_) => VrUserConfig::default(),
    }
}

pub fn save_vr_config_to_path(ini_path: &Path, config: &VrUserConfig) -> Result<VrUserConfig, String> {
    let clean = config.sanitized();
    let existing = fs::read_to_string(ini_path).ok();
    let updated = update_bf1vr_ini_preserving_all(existing.as_deref(), &clean);
    if let Some(parent) = ini_path.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("无法创建配置文件目录: {e}"))?;
    }
    fs::write(ini_path, updated).map_err(|e| format!("写入 bf1vr.ini 失败: {e}"))?;
    Ok(clean)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn vr_user_config_json_keys_match_contract() {
        let cfg = VrUserConfig::default();
        let val = serde_json::to_value(&cfg).unwrap();
        let obj = val.as_object().unwrap();
        assert_eq!(obj.get("snapTurnDegrees").and_then(|v| v.as_f64()), Some(45.0));
        assert_eq!(
            obj.get("enableDynamic3DReticle").and_then(|v| v.as_bool()),
            Some(true)
        );
        assert_eq!(
            obj.get("immersiveMode").and_then(|v| v.as_bool()),
            Some(false)
        );
        assert_eq!(
            obj.get("enableComfortVignette").and_then(|v| v.as_bool()),
            Some(true)
        );
        assert_eq!(
            obj.get("turretStickSensitivity").and_then(|v| v.as_f64()),
            Some(1.0)
        );
        assert_eq!(
            obj.get("tripodAimSensitivity").and_then(|v| v.as_f64()),
            Some(1.0)
        );
        assert_eq!(
            obj.get("oneHandedWeightDamping").and_then(|v| v.as_f64()),
            Some(1.0)
        );
        assert_eq!(
            obj.get("weaponAimPitchOffsetDeg").and_then(|v| v.as_f64()),
            Some(0.0)
        );
        assert_eq!(
            obj.get("resolutionScale").and_then(|v| v.as_f64()),
            Some(1.0)
        );
        assert_eq!(
            obj.get("openxrRuntime").and_then(|v| v.as_str()),
            Some("auto")
        );
        assert!(obj.get("enableDynamic3dReticle").is_none());

        // Backward-compatible deserialization when older clients omit new fields
        let legacy_json = r#"{
            "snapTurnDegrees": 60.0,
            "enableDynamic3DReticle": false,
            "enableComfortVignette": true,
            "turretStickSensitivity": 1.2,
            "oneHandedWeightDamping": 0.8,
            "weaponAimPitchOffsetDeg": -4.0
        }"#;
        let parsed_legacy: VrUserConfig = serde_json::from_str(legacy_json).unwrap();
        assert_eq!(parsed_legacy.snap_turn_degrees, 60.0);
        assert_eq!(parsed_legacy.immersive_mode, false);
        assert_eq!(parsed_legacy.tripod_aim_sensitivity, 1.0);
        assert_eq!(parsed_legacy.resolution_scale, 1.0);
        assert_eq!(parsed_legacy.openxr_runtime, "auto");
    }

    #[test]
    fn bf1vr_ini_roundtrip_preserves_comments_and_other_23_keys() {
        let initial = default_bf1vr_ini_content(&VrUserConfig::default());
        let custom = VrUserConfig {
            snap_turn_degrees: 60.0,
            enable_dynamic_3d_reticle: false,
            immersive_mode: true,
            enable_comfort_vignette: false,
            turret_stick_sensitivity: 1.75,
            tripod_aim_sensitivity: 1.65,
            one_handed_weight_damping: 0.45,
            weapon_aim_pitch_offset_deg: -6.5,
            resolution_scale: 0.90,
            openxr_runtime: "vdxr".to_string(),
        };

        let updated = update_bf1vr_ini_preserving_all(Some(&initial), &custom);

        // Comments and untouched keys must remain intact verbatim
        assert!(updated.contains("# Battlefield 1 VR Mod Configuration (bf1vr.ini)"));
        assert!(updated.contains("comfortVignetteInnerRadius = 0.380"));
        assert!(updated.contains("autoSprintStickThreshold = 0.850"));
        assert!(updated.contains("foregripSnapRadiusMeters = 0.350"));
        assert!(updated.contains("virtualGunstockStrength = 0.650"));
        assert!(updated.contains("tripod_aim_sensitivity = 1.650"));
        assert!(updated.contains("chestGrenadePullDistanceMeters = 0.240"));
        assert!(updated.contains("tripodTwoHandSmoothHz = 8.500"));
        assert!(updated.contains("hide1pTorsoMesh = true"));
        assert!(updated.contains("enable1pArmIk = true"));
        assert!(updated.contains("showInHmdDebugPanel = false"));
        assert!(updated.contains("resolutionScale = 0.900"));
        assert!(updated.contains("immersiveMode = true"));
        assert!(updated.contains("[OpenXR]"));
        assert!(updated.contains("openxrRuntime = vdxr"));

        // Updated 8 keys must round-trip cleanly
        let parsed = parse_bf1vr_ini(&updated);
        assert_eq!(parsed, custom);
    }

    #[test]
    fn bf1vr_ini_inserts_missing_keys_into_existing_partial_file() {
        let partial = "# user custom file\n[ComfortAndVisuals]\nresolutionScale = 1.000\n";
        let cfg = VrUserConfig {
            snap_turn_degrees: 30.0,
            enable_dynamic_3d_reticle: true,
            immersive_mode: true,
            enable_comfort_vignette: false,
            turret_stick_sensitivity: 1.25,
            tripod_aim_sensitivity: 2.35,
            one_handed_weight_damping: 1.5,
            weapon_aim_pitch_offset_deg: 3.5,
            resolution_scale: 0.75,
            openxr_runtime: "oculus".to_string(),
        };
        let out = update_bf1vr_ini_preserving_all(Some(partial), &cfg);
        assert!(out.contains("# user custom file"));
        assert!(out.contains("resolutionScale = 0.750"));
        assert!(out.contains("immersiveMode = true"));
        assert!(out.contains("tripod_aim_sensitivity = 2.350"));
        assert!(out.contains("[OpenXR]"));
        assert!(out.contains("openxrRuntime = oculus"));
        assert_eq!(parse_bf1vr_ini(&out), cfg);
    }

    #[test]
    fn bf1vr_ini_clamps_resolution_scale_and_normalizes_openxr_runtime() {
        let raw = "\
[ComfortAndVisuals]
resolutionScale = 3.5
[OpenXR]
openxrRuntime = VDXR
";
        let parsed = parse_bf1vr_ini(raw);
        assert_eq!(parsed.resolution_scale, 2.0);
        assert_eq!(parsed.openxr_runtime, "vdxr");

        let raw_low = "\
[ComfortAndVisuals]
resolutionScale = 0.1
[OpenXR]
openxrRuntime = PICO
";
        let parsed_low = parse_bf1vr_ini(raw_low);
        assert_eq!(parsed_low.resolution_scale, 0.5);
        assert_eq!(parsed_low.openxr_runtime, "pico");

        let raw_bad = "\
[OpenXR]
openxrRuntime = unsupported_runtime
";
        assert_eq!(parse_bf1vr_ini(raw_bad).openxr_runtime, "auto");
        assert_eq!(normalize_openxr_runtime_setting("  SteamVR "), "steamvr");
        assert_eq!(normalize_openxr_runtime_setting("OCULUS"), "oculus");
    }

    #[test]
    fn bf1vr_ini_clamps_tripod_aim_sensitivity_and_deduplicates_aliases() {
        let low = parse_bf1vr_ini("[MountedWeaponsAndTurrets]\ntripod_aim_sensitivity = 0.05\n");
        assert_eq!(low.tripod_aim_sensitivity, 0.25);

        let high = parse_bf1vr_ini("[MountedWeaponsAndTurrets]\ntripod_aim_sensitivity = 9.99\n");
        assert_eq!(high.tripod_aim_sensitivity, 4.00);

        let alias = parse_bf1vr_ini("[MountedWeaponsAndTurrets]\ntripodAimSensitivity = 2.40\n");
        assert_eq!(alias.tripod_aim_sensitivity, 2.40);

        let nan_cfg = VrUserConfig {
            tripod_aim_sensitivity: f64::NAN,
            ..VrUserConfig::default()
        }
        .sanitized();
        assert_eq!(nan_cfg.tripod_aim_sensitivity, 1.0);

        let inf_cfg = VrUserConfig {
            tripod_aim_sensitivity: f64::INFINITY,
            ..VrUserConfig::default()
        }
        .sanitized();
        assert_eq!(inf_cfg.tripod_aim_sensitivity, 1.0);

        let dup_ini = "# keep me\n[MountedWeaponsAndTurrets]\ntripodAimSensitivity = 1.100\ntripod_aim_sensitivity = 1.200\nmountedWeaponPitchOffsetDeg = -25.000\n";
        let next = VrUserConfig {
            tripod_aim_sensitivity: 1.85,
            ..VrUserConfig::default()
        };
        let rewritten = update_bf1vr_ini_preserving_all(Some(dup_ini), &next);
        assert!(rewritten.contains("# keep me"));
        assert!(rewritten.contains("mountedWeaponPitchOffsetDeg = -25.000"));
        assert_eq!(rewritten.matches("tripod_aim_sensitivity =").count(), 1);
        assert!(!rewritten.contains("tripodAimSensitivity"));
        assert!(rewritten.contains("tripod_aim_sensitivity = 1.850"));
    }

    #[test]
    fn bf1vr_ini_deduplicates_immersive_mode_alias() {
        let alias = parse_bf1vr_ini("[ComfortAndVisuals]\nenableImmersiveMode = 1\n");
        assert!(alias.immersive_mode);

        let dup_ini = "# keep\n[ComfortAndVisuals]\nenableImmersiveMode = true\nimmersiveMode = false\n";
        let next = VrUserConfig {
            immersive_mode: true,
            ..VrUserConfig::default()
        };
        let rewritten = update_bf1vr_ini_preserving_all(Some(dup_ini), &next);
        assert!(rewritten.contains("# keep"));
        assert_eq!(rewritten.matches("immersiveMode =").count(), 1);
        assert!(!rewritten.contains("enableImmersiveMode"));
        assert!(rewritten.contains("immersiveMode = true"));
    }

    #[test]
    fn test_data_dir_is_isolated_under_temp_and_never_touches_real_localappdata() {
        let dir = launcher_data_dir();
        let temp_root = std::env::temp_dir();
        assert!(
            dir.starts_with(&temp_root),
            "Test launcher_data_dir must live under temp_dir: {}",
            dir.display()
        );
        if let Ok(local_app_data) = std::env::var("LOCALAPPDATA") {
            let real_dir = PathBuf::from(local_app_data.trim()).join("BF1VRLauncher");
            assert_ne!(
                dir.to_string_lossy().to_ascii_lowercase(),
                real_dir.to_string_lossy().to_ascii_lowercase(),
                "Unit tests must NEVER touch real %LOCALAPPDATA%\\BF1VRLauncher"
            );
        }
        assert!(dir.is_dir());
    }
}
