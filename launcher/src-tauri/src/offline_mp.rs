use crate::config::launcher_data_dir;
use crate::detector::{
    detect_install_mode, discover_ea_app_executables, discover_payload_paths,
    find_bf1_offline_pids, find_running_blocking_processes, find_running_pids_by_names,
    is_reparse_point, is_valid_ea_app_executable_candidate, probe_ea_app_readiness,
    profsave_profile_path, redact_for_current_user, resolve_active_vr_sandbox_dir,
    resolve_effective_game_dir,
};
use crate::installer::{
    compute_file_fingerprint, compute_file_sha256_upper, disarm_ea_igo_shared_memory_best_effort,
    enforce_profsave_dx11, ensure_ea_app_running_and_ready, install_vr_mode_for_dir,
    register_vr_sandbox_dgpu_preference, remount_existing_vr_sandbox,
    upsert_managed_user_cfg_for_host,
};
use serde::{Deserialize, Serialize};
use std::fs::{self, File, OpenOptions};
use std::io::{self, Write};
use std::net::{SocketAddr, TcpStream};
use std::os::windows::process::CommandExt;
use std::path::{Component, Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};
use windows::core::{w, BOOL, PCWSTR};
use windows::Win32::Foundation::{CloseHandle, HWND, LPARAM};
use windows::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, Module32FirstW, Module32NextW, MODULEENTRY32W, TH32CS_SNAPMODULE,
    TH32CS_SNAPMODULE32,
};
use windows::Win32::System::Threading::{
    OpenProcess, TerminateProcess, WaitForSingleObject, PROCESS_TERMINATE,
};
use windows::Win32::UI::Shell::{ShellExecuteExW, SEE_MASK_NOCLOSEPROCESS, SHELLEXECUTEINFOW};
use windows::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GetWindowTextW, GetWindowThreadProcessId, IsWindowVisible, SW_HIDE,
};
use winreg::enums::{
    HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE, KEY_READ, KEY_WOW64_64KEY, KEY_WRITE,
};
use winreg::RegKey;

const CREATE_NO_WINDOW: u32 = 0x0800_0000;
const DETACHED_PROCESS: u32 = 0x0000_0008;
const CREATE_NEW_PROCESS_GROUP: u32 = 0x0000_0200;

pub const ORIGIN_CLIENT_PATH_SUBKEY: &str = r"SOFTWARE\WOW6432Node\Origin";
pub const ORIGIN_CLIENT_PATH_VALUE_NAME: &str = "ClientPath";
pub const ORIGIN_BYPASS_CLIENT_PATH: &str = r"C:\Windows\System32\sdiagnhost.exe";

pub const OFFLINE_MP_ZIP_SIZE: u64 = 909_699_125;
pub const OFFLINE_MP_ZIP_SHA256: &str =
    "8E1FEB68DA3D068EEC96712A19A32F5C1FE8148C405C43D26C6C8561DAE26364";
pub const OFFLINE_MP_GITHUB_URL: &str =
    "https://github.com/icarusky1/BF1Bot-AI-Enhanced/releases/download/v1.0.0/BF1BotAI-Full-v1.0.0.zip";
pub const OFFLINE_MP_MIRROR_URLS: &[&str] = &[
    "https://ghfast.top/https://github.com/icarusky1/BF1Bot-AI-Enhanced/releases/download/v1.0.0/BF1BotAI-Full-v1.0.0.zip",
    "https://gh-proxy.com/https://github.com/icarusky1/BF1Bot-AI-Enhanced/releases/download/v1.0.0/BF1BotAI-Full-v1.0.0.zip",
];

pub const LSX_PORT: u16 = 30721;
pub const EA_BACKGROUND_PROCESS_NAMES: &[&str] = &[
    "eadesktop.exe",
    "eabackgroundservice.exe",
    "origin.exe",
    "originwebhelperservice.exe",
];
pub const RESIDUAL_409_WHITELIST: &[&str] = &[
    "eadesktop.exe",
    "eabackgroundservice.exe",
    "origin.exe",
    "originwebhelperservice.exe",
    "bf1offline.exe",
];

pub const REQUIRED_EXTRACTED_FILES: &[&str] = &[
    "BF1BotLauncher.exe",
    "release_assets/offline_base/BF1OFFLINE.exe",
    "release_assets/offline_base/bf1bot.dll",
    "release_assets/offline_base/2042LSX.dll",
    "release_assets/offline_base/dbdata.dll",
    "release_assets/offline_base/navigation.bf1pack",
    "release_assets/third_party_3.6.14/dinput8.dll",
    "release_assets/third_party_3.6.14/bf1bot_patches.txt",
    "release_assets/third_party_3.6.14/bf1bot_spot.ini",
];

const DEPLOY_LOG_MAX_BYTES: u64 = 2 * 1024 * 1024;
const EARLY_CRASH_GRACE_SECS: u64 = 25;

const LIGHT_BASE_MODULES: &[&str] = &[
    "base_patches",
    "targeting_p2_patches",
    "nav_patches",
    "medic_safe_revive",
    "nav_door_fix",
];

const MICRO_PATCHES: &[&str] = &[
    "revive-allow-offroute-nav",
    "revive-allow-offroute-q",
    "door-open-skip",
    "conquest-spawn-ally-weight-4",
    "conquest-spawn-ally-cap-60",
];

const OFFLINE_BASE_FILES: &[&str] = &[
    "BF1OFFLINE.exe",
    "bf1bot.dll",
    "2042LSX.dll",
    "navigation.bf1pack",
    "dbdata.dll",
    "_FUCK_EA_App.reg",
];

const ENHANCED_TUNING_FILES: &[&str] = &[
    "dinput8.dll",
    "bf1bot_patches.txt",
    "bf1bot_spot.ini",
];

// Infantry & Vehicle brain flag constants (verified from brain_loader.py & vehicle_loader.py)
const PHASE2_BASE_ALL: u32 = 0x3FFF;
const PHASE2_BIT_STRONG_WEAPONS: u32 = 1 << 14;
const PHASE2_BIT_DISABLE_INCENDIARY: u32 = 1 << 15;

const VEH_BASE_CORE: u32 = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3) | (1 << 7) | (1 << 8);
const VEH_FLAG_BEHEMOTH_ENABLE: u32 = 1 << 4;
const VEH_FLAG_BEHEMOTH_OVERRIDE: u32 = 1 << 5;
const VEH_FLAG_TURRET_REALISM: u32 = 1 << 6;
const VEH_FLAG_PLANE_CAS_BOOST: u32 = 1 << 9;
const VEH_FLAG_HUMAN_VEH_PRIORITY: u32 = 1 << 10;
const VEH_FLAG_DISABLE_TANKS: u32 = 1 << 11;
const VEH_FLAG_DISABLE_TRANSPORTS: u32 = 1 << 12;
const VEH_FLAG_DISABLE_STATIONARY_AA: u32 = 1 << 13;
const VEH_FLAG_DISABLE_STATIONARY_ALL: u32 = 1 << 14;

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct OfflineMpStatus {
    pub extension_downloaded: bool,
    pub extension_deployed: bool,
    pub ai_mode: String,
    pub download_state: String,
    pub download_progress_pct: f64,
    pub downloaded_bytes: u64,
    pub total_bytes: u64,
    pub download_message: String,
    pub bf1_offline_running: bool,
    pub bf1_offline_pid: Option<u32>,
    pub ai_monitor_state: String,
    pub ai_monitor_message: String,
    pub ai_hooks_mounted: bool,
    pub status_message: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct OfflineMpAccount {
    pub config_exists: bool,
    pub ea_email: String,
    pub has_password: bool,
    pub password_length: usize,
    pub password_mask: String,
    pub player_name: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct OfflineMpAccountInput {
    pub ea_email: String,
    pub ea_password: Option<String>,
    pub player_name: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ResidualProcessInfo {
    pub name: String,
    pub pid: u32,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct OfflineMp409Report {
    pub has_conflict: bool,
    pub residual_processes: Vec<ResidualProcessInfo>,
    pub port30721_occupied: bool,
    pub license_cache_exists: bool,
    pub license_cache_bytes: u64,
    pub summary: String,
}

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct OfflineMpSettings {
    pub ai_mode: String,
    pub match_mode: String,
    pub bot_count: u32,
    pub aim_error_percent: u32,
    pub navigate: bool,
    pub bayonet_charge: bool,
    pub mortars: bool,
    pub behemoths: bool,
    pub auto_board: bool,
    pub enable_player_seat_priority: bool,
    pub enable_passenger_approach: bool,
    pub fixed_aa_pause_ticks: u32,
    pub mortar_enabled: bool,
    pub prefer_ammo_crate: bool,
    pub shotgun_reaction_ms: u32,
    pub smoke_sight: bool,
    pub banned_weapons: String,
    pub difficulty: u32,
    pub strong_weapons: bool,
    pub allow_incendiary: bool,
    pub phase1_yield: bool,
    pub phase1_support_boost: bool,
    pub phase1_cover_crouch: bool,
    pub phase1_bipod: bool,
    pub phase1_range_ext: bool,
    pub phase1_capture_pressure: bool,
    pub perf_silent_log: bool,
    pub vehicle_brain_enabled: bool,
    pub allow_tanks: bool,
    pub allow_transports: bool,
    pub allow_aircraft: bool,
    pub turret_realism: bool,
    pub human_veh_priority: bool,
    pub tank_mode: u32,
    pub stationary_gate: String,
    pub behemoth_ai_mode: String,
    pub human_veh_grace_sec: u32,
}

impl Default for OfflineMpSettings {
    fn default() -> Self {
        Self::preset_battle64()
    }
}

impl OfflineMpSettings {
    pub fn preset_battle64() -> Self {
        Self {
            ai_mode: "OFFLINE_AI_READY".to_string(),
            match_mode: "Conquest".to_string(),
            bot_count: 63,
            aim_error_percent: 0,
            navigate: true,
            bayonet_charge: false,
            mortars: false,
            behemoths: true,
            auto_board: true,
            enable_player_seat_priority: true,
            enable_passenger_approach: true,
            fixed_aa_pause_ticks: 6,
            mortar_enabled: false,
            prefer_ammo_crate: false,
            shotgun_reaction_ms: 300,
            smoke_sight: true,
            banned_weapons: "U_FlareGun_Flash".to_string(),
            difficulty: 2,
            strong_weapons: true,
            allow_incendiary: true,
            phase1_yield: true,
            phase1_support_boost: true,
            phase1_cover_crouch: true,
            phase1_bipod: true,
            phase1_range_ext: true,
            phase1_capture_pressure: true,
            perf_silent_log: true,
            vehicle_brain_enabled: true,
            allow_tanks: true,
            allow_transports: true,
            allow_aircraft: true,
            turret_realism: true,
            human_veh_priority: true,
            tank_mode: 0,
            stationary_gate: "all".to_string(),
            behemoth_ai_mode: "on".to_string(),
            human_veh_grace_sec: 20,
        }
    }

    pub fn preset_range() -> Self {
        Self {
            ai_mode: "OFFLINE_AI_READY".to_string(),
            match_mode: "Conquest".to_string(),
            bot_count: 1,
            aim_error_percent: 100,
            navigate: true,
            bayonet_charge: false,
            mortars: false,
            behemoths: false,
            auto_board: false,
            enable_player_seat_priority: true,
            enable_passenger_approach: false,
            fixed_aa_pause_ticks: 16,
            mortar_enabled: false,
            prefer_ammo_crate: true,
            shotgun_reaction_ms: 1000,
            smoke_sight: false,
            banned_weapons: "U_FlareGun_Flash".to_string(),
            difficulty: 0,
            strong_weapons: false,
            allow_incendiary: false,
            phase1_yield: true,
            phase1_support_boost: false,
            phase1_cover_crouch: false,
            phase1_bipod: false,
            phase1_range_ext: false,
            phase1_capture_pressure: false,
            perf_silent_log: true,
            vehicle_brain_enabled: true,
            allow_tanks: false,
            allow_transports: false,
            allow_aircraft: false,
            turret_realism: true,
            human_veh_priority: true,
            tank_mode: 0,
            stationary_gate: "none".to_string(),
            behemoth_ai_mode: "off".to_string(),
            human_veh_grace_sec: 60,
        }
    }

    pub fn sanitized(&self) -> Self {
        let mut s = self.clone();
        s.ai_mode = match s.ai_mode.as_str() {
            "VANILLA_BF1BOT" => "VANILLA_BF1BOT".to_string(),
            _ => "OFFLINE_AI_READY".to_string(),
        };
        s.match_mode = match s.match_mode.as_str() {
            "Conquest" | "Breakthrough" | "Rush" | "TeamDeathMatch" | "Domination"
            | "Possession" | "AirAssault" => s.match_mode,
            _ => "Conquest".to_string(),
        };
        s.bot_count = s.bot_count.clamp(1, 255);
        s.aim_error_percent = s.aim_error_percent.min(100);
        s.fixed_aa_pause_ticks = s.fixed_aa_pause_ticks.min(16);
        s.shotgun_reaction_ms = s.shotgun_reaction_ms.min(2000);
        s.difficulty = s.difficulty.min(4);
        s.tank_mode = s.tank_mode.min(1);
        s.stationary_gate = match s.stationary_gate.as_str() {
            "no_aa" | "none" => s.stationary_gate,
            _ => "all".to_string(),
        };
        s.behemoth_ai_mode = match s.behemoth_ai_mode.as_str() {
            "off" | "passthrough" => s.behemoth_ai_mode,
            _ => "on".to_string(),
        };
        s.human_veh_grace_sec = s.human_veh_grace_sec.min(120);
        s.banned_weapons = s.banned_weapons.trim().to_string();
        s
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct OfflineMpSaveResult {
    pub settings: OfflineMpSettings,
    pub hot_applied: bool,
    pub needs_restart: bool,
    pub message: String,
}

#[derive(Debug, Clone)]
struct OfflineMpRuntimeState {
    download_state: String,
    download_progress_pct: f64,
    downloaded_bytes: u64,
    total_bytes: u64,
    download_message: String,
    ai_monitor_state: String,
    ai_monitor_message: String,
    ai_hooks_mounted: bool,
    monitor_gen: u64,
}

impl Default for OfflineMpRuntimeState {
    fn default() -> Self {
        Self {
            download_state: "idle".to_string(),
            download_progress_pct: 0.0,
            downloaded_bytes: 0,
            total_bytes: OFFLINE_MP_ZIP_SIZE,
            download_message: String::new(),
            ai_monitor_state: "idle".to_string(),
            ai_monitor_message: String::new(),
            ai_hooks_mounted: false,
            monitor_gen: 0,
        }
    }
}

fn runtime_state_cell() -> &'static Mutex<OfflineMpRuntimeState> {
    static CELL: OnceLock<Mutex<OfflineMpRuntimeState>> = OnceLock::new();
    CELL.get_or_init(|| Mutex::new(OfflineMpRuntimeState::default()))
}

pub fn offline_ext_dir() -> PathBuf {
    launcher_data_dir().join("offline_mp_ext")
}

pub fn offline_zip_cache_path() -> PathBuf {
    launcher_data_dir().join("BF1BotAI-Full-v1.0.0.zip")
}

pub fn offline_settings_json_path() -> PathBuf {
    launcher_data_dir().join("offline_mp_settings.json")
}

pub fn offline_config_backup_path() -> PathBuf {
    launcher_data_dir().join("offline_mp_config_backup.txt")
}

pub fn offline_deploy_log_path() -> PathBuf {
    launcher_data_dir().join("offline_mp_deploy.log")
}

fn deploy_log_mutex() -> &'static Mutex<()> {
    static CELL: OnceLock<Mutex<()>> = OnceLock::new();
    CELL.get_or_init(|| Mutex::new(()))
}

pub fn append_deploy_log_to_path(log_path: &Path, level: &str, category: &str, message: &str) {
    let _guard = deploy_log_mutex().lock().unwrap_or_else(|e| e.into_inner());
    if let Some(parent) = log_path.parent() {
        let _ = fs::create_dir_all(parent);
    }
    if let Ok(meta) = fs::metadata(log_path) {
        if meta.len() >= DEPLOY_LOG_MAX_BYTES {
            let mut old_os = log_path.as_os_str().to_os_string();
            old_os.push(".old");
            let old_path = PathBuf::from(old_os);
            let _ = fs::remove_file(&old_path);
            let _ = fs::rename(log_path, &old_path);
        }
    }
    let ts = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let safe_msg = redact_for_current_user(message).replace(['\r', '\n'], " | ");
    if let Ok(mut f) = OpenOptions::new().create(true).append(true).open(log_path) {
        let _ = writeln!(f, "[{ts}][{level}][{category}] {safe_msg}");
    }
}

pub fn append_deploy_log(level: &str, category: &str, message: &str) {
    let path = offline_deploy_log_path();
    append_deploy_log_to_path(&path, level, category, message);
}

pub fn missing_extracted_extension_files(ext_dir: &Path) -> Vec<&'static str> {
    let mut missing = Vec::new();
    for rel in REQUIRED_EXTRACTED_FILES {
        let mut p = ext_dir.to_path_buf();
        for seg in rel.split('/') {
            p.push(seg);
        }
        if !p.is_file() {
            missing.push(*rel);
        }
    }
    missing
}

pub fn is_extension_extracted(ext_dir: &Path) -> bool {
    missing_extracted_extension_files(ext_dir).is_empty()
}

pub fn detect_sandbox_offline_mode(sandbox_dir: &Path) -> String {
    let has_base = sandbox_dir.join("BF1OFFLINE.exe").is_file()
        && sandbox_dir.join("bf1bot.dll").is_file()
        && sandbox_dir.join("2042LSX.dll").is_file()
        && sandbox_dir.join("navigation.bf1pack").is_file();
    if !has_base {
        return "UNINSTALLED".to_string();
    }
    if sandbox_dir.join("dinput8.dll").is_file()
        && sandbox_dir.join("bf1bot_patches.txt").is_file()
    {
        "OFFLINE_AI_READY".to_string()
    } else {
        "VANILLA_BF1BOT".to_string()
    }
}

pub fn detect_offline_mp_summary(game_dir: Option<&Path>) -> (bool, String) {
    let Some(gdir) = game_dir else {
        return (false, "UNINSTALLED".to_string());
    };
    let Some(sandbox) = resolve_active_vr_sandbox_dir(gdir) else {
        return (false, "UNINSTALLED".to_string());
    };
    let mode = detect_sandbox_offline_mode(&sandbox);
    let installed = mode != "UNINSTALLED";
    (installed, mode)
}

pub fn compose_phase1_mask(s: &OfflineMpSettings) -> u32 {
    let mut mask = 0u32;
    if s.phase1_yield {
        mask |= 1 << 0;
    }
    if s.phase1_support_boost {
        mask |= 1 << 1;
    }
    if s.phase1_cover_crouch {
        mask |= 1 << 2;
    }
    if s.phase1_bipod {
        mask |= 1 << 3;
    }
    if s.phase1_range_ext {
        mask |= 1 << 4;
    }
    if s.phase1_capture_pressure {
        mask |= 1 << 5;
    }
    mask
}

pub fn compose_phase2_mask(s: &OfflineMpSettings) -> u32 {
    let mut mask = PHASE2_BASE_ALL;
    if s.strong_weapons {
        mask |= PHASE2_BIT_STRONG_WEAPONS;
    }
    if !s.allow_incendiary {
        mask |= PHASE2_BIT_DISABLE_INCENDIARY;
    }
    mask
}

pub fn compose_vehicle_flags(s: &OfflineMpSettings) -> u32 {
    let mut flags = VEH_BASE_CORE;
    if s.turret_realism {
        flags |= VEH_FLAG_TURRET_REALISM;
    }
    if s.allow_aircraft {
        flags |= VEH_FLAG_PLANE_CAS_BOOST;
    }
    if s.human_veh_priority {
        flags |= VEH_FLAG_HUMAN_VEH_PRIORITY;
    }
    if !s.allow_tanks {
        flags |= VEH_FLAG_DISABLE_TANKS;
    }
    if !s.allow_transports {
        flags |= VEH_FLAG_DISABLE_TRANSPORTS;
    }
    match s.stationary_gate.as_str() {
        "no_aa" => flags |= VEH_FLAG_DISABLE_STATIONARY_AA,
        "none" => flags |= VEH_FLAG_DISABLE_STATIONARY_ALL,
        _ => {}
    }
    match s.behemoth_ai_mode.as_str() {
        "on" => flags |= VEH_FLAG_BEHEMOTH_OVERRIDE | VEH_FLAG_BEHEMOTH_ENABLE,
        "off" => flags |= VEH_FLAG_BEHEMOTH_OVERRIDE,
        _ => {} // passthrough
    }
    flags
}

// =========================================================================
// config.txt & bf1bot_tweaks.ini Lossless Parsing & Writing
// =========================================================================

pub fn read_offline_account_from_file(cfg_path: &Path) -> OfflineMpAccount {
    let mut ea_email = String::new();
    let mut raw_password = String::new();
    let mut player_name = String::new();
    let config_exists = cfg_path.is_file();

    if let Ok(raw) = fs::read_to_string(cfg_path) {
        let text = raw.strip_prefix('\u{feff}').unwrap_or(&raw);
        let mut cur_sec = String::new();
        for line in text.lines() {
            let trimmed = line.trim();
            if trimmed.is_empty() || trimmed.starts_with(';') || trimmed.starts_with('#') {
                continue;
            }
            if trimmed.starts_with('[') && trimmed.ends_with(']') {
                cur_sec = trimmed[1..trimmed.len() - 1].trim().to_ascii_lowercase();
                continue;
            }
            if let Some((k, v)) = trimmed.split_once('=') {
                let key = k.trim().to_ascii_lowercase();
                let val = v.trim();
                if key == "ea_email" {
                    ea_email = val.to_string();
                } else if key == "ea_password" {
                    raw_password = val.to_string();
                } else if cur_sec == "player" && key == "name" {
                    player_name = val.to_string();
                }
            }
        }
    }

    let pw_len = raw_password.chars().count();
    let has_pw = pw_len > 0;
    OfflineMpAccount {
        config_exists,
        ea_email,
        has_password: has_pw,
        password_length: pw_len,
        password_mask: if has_pw {
            "*".repeat(pw_len.min(16))
        } else {
            String::new()
        },
        player_name,
    }
}

pub fn read_offline_account_in_dir(dir: &Path) -> OfflineMpAccount {
    read_offline_account_from_file(&dir.join("config.txt"))
}

fn upsert_ini_entries(existing: Option<&str>, updates: &[(&str, &str, String)]) -> String {
    let raw = existing.unwrap_or("");
    let has_bom = raw.starts_with('\u{feff}');
    let stripped = raw.strip_prefix('\u{feff}').unwrap_or(raw);
    let newline = if stripped.contains("\r\n") { "\r\n" } else { "\n" };

    let mut lines: Vec<String> = if stripped.is_empty() {
        Vec::new()
    } else {
        stripped.lines().map(|l| l.to_string()).collect()
    };

    let mut seen = vec![false; updates.len()];
    let mut cur_sec = String::new();

    for line in &mut lines {
        let trimmed = line.trim();
        if trimmed.is_empty() || trimmed.starts_with(';') || trimmed.starts_with('#') {
            continue;
        }
        if trimmed.starts_with('[') && trimmed.ends_with(']') {
            cur_sec = trimmed[1..trimmed.len() - 1].trim().to_ascii_lowercase();
            continue;
        }
        if let Some((k, _)) = trimmed.split_once('=') {
            let key_lower = k.trim().to_ascii_lowercase();
            for (idx, (sec, canon_key, new_val)) in updates.iter().enumerate() {
                let sec_matches = sec.is_empty()
                    || cur_sec.eq_ignore_ascii_case(sec)
                    || (sec.eq_ignore_ascii_case("EA")
                        && matches!(cur_sec.as_str(), "ea" | "account" | "login" | ""));
                if sec_matches && key_lower == canon_key.to_ascii_lowercase() {
                    *line = format!("{canon_key}={new_val}");
                    seen[idx] = true;
                    break;
                }
            }
        }
    }

    for (idx, (sec, canon_key, new_val)) in updates.iter().enumerate() {
        if seen[idx] {
            continue;
        }
        let target_sec = if sec.is_empty() { "General" } else { *sec };
        let mut insert_pos: Option<usize> = None;
        for (i, line) in lines.iter().enumerate() {
            let t = line.trim();
            if t.starts_with('[') && t.ends_with(']') {
                let sec_name = t[1..t.len() - 1].trim();
                if sec_name.eq_ignore_ascii_case(target_sec) {
                    let mut end = i + 1;
                    while end < lines.len() {
                        let next_t = lines[end].trim();
                        if next_t.starts_with('[') && next_t.ends_with(']') {
                            break;
                        }
                        end += 1;
                    }
                    while end > i + 1 && lines[end - 1].trim().is_empty() {
                        end -= 1;
                    }
                    insert_pos = Some(end);
                    break;
                }
            }
        }
        let kv_line = format!("{canon_key}={new_val}");
        if let Some(pos) = insert_pos {
            lines.insert(pos, kv_line);
        } else {
            if !lines.is_empty() && !lines.last().unwrap().trim().is_empty() {
                lines.push(String::new());
            }
            lines.push(format!("[{target_sec}]"));
            lines.push(kv_line);
        }
    }

    let mut out = if has_bom {
        "\u{feff}".to_string()
    } else {
        String::new()
    };
    out.push_str(&lines.join(newline));
    if !out.ends_with('\n') {
        out.push_str(newline);
    }
    out
}

pub fn save_offline_account_to_file(
    cfg_path: &Path,
    input: &OfflineMpAccountInput,
    mirror_to_backup: bool,
) -> Result<OfflineMpAccount, String> {
    let trimmed_email = input.ea_email.trim();
    if trimmed_email.is_empty() {
        return Err("请填写 EA 账号邮箱后再点击保存账号。".to_string());
    }

    let existing_acct = read_offline_account_from_file(cfg_path);
    let has_new_password = input
        .ea_password
        .as_deref()
        .is_some_and(|pw| !pw.is_empty());
    if !existing_acct.has_password && !has_new_password {
        return Err("首次配置离线账号请填写 EA 账号密码后再点击保存账号。".to_string());
    }

    if let Some(parent) = cfg_path.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("无法访问离线配置目录: {e}"))?;
    }
    let existing = fs::read_to_string(cfg_path).ok();

    let mut updates: Vec<(&str, &str, String)> = vec![
        ("EA", "EA_email", trimmed_email.to_string()),
        ("Player", "Name", input.player_name.trim().to_string()),
    ];
    if let Some(pw) = &input.ea_password {
        if !pw.is_empty() {
            updates.push(("EA", "EA_password", pw.clone()));
        }
    } else if existing.is_none() {
        updates.push(("EA", "EA_password", String::new()));
    }

    let mut content = upsert_ini_entries(existing.as_deref(), &updates);
    if existing.is_none() {
        let def = OfflineMpSettings::default();
        let defaults = build_config_txt_gameplay_updates(&def);
        content = upsert_ini_entries(Some(&content), &defaults);
    }
    fs::write(cfg_path, content).map_err(|e| format!("写入 config.txt 失败: {e}"))?;

    if mirror_to_backup {
        let bak_path = offline_config_backup_path();
        if bak_path != cfg_path {
            if let Some(parent) = bak_path.parent() {
                let _ = fs::create_dir_all(parent);
            }
            let _ = fs::copy(cfg_path, &bak_path);
        }
    }

    let saved = read_offline_account_from_file(cfg_path);
    append_deploy_log(
        "INFO",
        "Account",
        &format!(
            "Saved offline account to {} (email={}, has_password={}, player={})",
            cfg_path.display(),
            saved.ea_email,
            saved.has_password,
            saved.player_name
        ),
    );
    Ok(saved)
}

pub fn save_offline_account_in_dir(
    dir: &Path,
    input: &OfflineMpAccountInput,
) -> Result<OfflineMpAccount, String> {
    save_offline_account_to_file(&dir.join("config.txt"), input, true)
}

pub fn read_effective_offline_account() -> OfflineMpAccount {
    if let Some(gdir) = resolve_effective_game_dir() {
        if let Some(sandbox) = resolve_active_vr_sandbox_dir(&gdir) {
            let sandbox_cfg = sandbox.join("config.txt");
            if sandbox_cfg.is_file() {
                return read_offline_account_from_file(&sandbox_cfg);
            }
        }
    }
    let backup = offline_config_backup_path();
    if backup.is_file() {
        return read_offline_account_from_file(&backup);
    }
    let legacy = launcher_data_dir().join("config.txt");
    if legacy.is_file() {
        return read_offline_account_from_file(&legacy);
    }
    read_offline_account_from_file(&backup)
}

pub fn save_effective_offline_account(
    input: &OfflineMpAccountInput,
) -> Result<OfflineMpAccount, String> {
    if let Some(gdir) = resolve_effective_game_dir() {
        if let Some(sandbox) = resolve_active_vr_sandbox_dir(&gdir) {
            return save_offline_account_in_dir(&sandbox, input);
        }
    }
    // VR sandbox is not created yet: store cleanly in launcher_data_dir()/offline_mp_config_backup.txt
    // NEVER write config.txt into a live EAAC Vanilla directory!
    let backup_path = offline_config_backup_path();
    save_offline_account_to_file(&backup_path, input, false)
}

fn build_config_txt_gameplay_updates(s: &OfflineMpSettings) -> Vec<(&'static str, &'static str, String)> {
    vec![
        ("Match", "Mode", s.match_mode.clone()),
        ("Bots", "Count", s.bot_count.to_string()),
        ("Bots", "AimErrorPercent", s.aim_error_percent.to_string()),
        ("Bots", "BayonetCharge", if s.bayonet_charge { "1" } else { "0" }.to_string()),
        ("Bots", "Mortars", if s.mortars { "1" } else { "0" }.to_string()),
        ("Bots", "Behemoths", if s.behemoths { "1" } else { "0" }.to_string()),
        ("Bots", "AutoBoard", if s.auto_board { "1" } else { "0" }.to_string()),
        ("Bots", "Navigate", if s.navigate { "1" } else { "0" }.to_string()),
    ]
}

fn build_tweaks_ini_updates(s: &OfflineMpSettings) -> Vec<(&'static str, &'static str, String)> {
    vec![
        (
            "vehicles",
            "enable_player_seat_priority",
            if s.enable_player_seat_priority { "1" } else { "0" }.to_string(),
        ),
        (
            "vehicles",
            "enable_passenger_approach",
            if s.enable_passenger_approach { "1" } else { "0" }.to_string(),
        ),
        (
            "aircraft",
            "fixed_aa_pause_ticks",
            s.fixed_aa_pause_ticks.to_string(),
        ),
        (
            "mortar",
            "enabled",
            if s.mortar_enabled { "1" } else { "0" }.to_string(),
        ),
        (
            "rules",
            "prefer_ammo_crate",
            if s.prefer_ammo_crate { "1" } else { "0" }.to_string(),
        ),
        (
            "rules",
            "shotgun_reaction_ms",
            s.shotgun_reaction_ms.to_string(),
        ),
        (
            "rules",
            "smoke_sight",
            if s.smoke_sight { "1" } else { "0" }.to_string(),
        ),
        ("rules", "banned_weapons", s.banned_weapons.clone()),
    ]
}

pub fn overlay_disk_files_into_settings(dir: &Path, settings: &mut OfflineMpSettings) {
    // 1. config.txt
    if let Ok(raw) = fs::read_to_string(dir.join("config.txt")) {
        let text = raw.strip_prefix('\u{feff}').unwrap_or(&raw);
        let mut cur_sec = String::new();
        for line in text.lines() {
            let t = line.trim();
            if t.is_empty() || t.starts_with(';') || t.starts_with('#') {
                continue;
            }
            if t.starts_with('[') && t.ends_with(']') {
                cur_sec = t[1..t.len() - 1].trim().to_ascii_lowercase();
                continue;
            }
            let Some((k, v)) = t.split_once('=') else {
                continue;
            };
            let key = k.trim().to_ascii_lowercase();
            let val = v.trim();
            match (cur_sec.as_str(), key.as_str()) {
                ("match", "mode") | (_, "mode") => {
                    if matches!(
                        val,
                        "Conquest"
                            | "Breakthrough"
                            | "Rush"
                            | "TeamDeathMatch"
                            | "Domination"
                            | "Possession"
                            | "AirAssault"
                    ) {
                        settings.match_mode = val.to_string();
                    }
                }
                (_, "count") => {
                    if let Ok(n) = val.parse::<u32>() {
                        settings.bot_count = n.clamp(1, 255);
                    }
                }
                (_, "aimerrorpercent") => {
                    if let Ok(n) = val.parse::<u32>() {
                        settings.aim_error_percent = n.min(100);
                    }
                }
                (_, "bayonetcharge") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.bayonet_charge = n != 0;
                    }
                }
                (_, "mortars") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.mortars = n != 0;
                    }
                }
                (_, "behemoths") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.behemoths = n != 0;
                    }
                }
                (_, "autoboard") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.auto_board = n != 0;
                    }
                }
                (_, "navigate") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.navigate = n != 0;
                    }
                }
                _ => {}
            }
        }
    }

    // 2. bf1bot_tweaks.ini
    if let Ok(raw) = fs::read_to_string(dir.join("bf1bot_tweaks.ini")) {
        let text = raw.strip_prefix('\u{feff}').unwrap_or(&raw);
        let mut cur_sec = String::new();
        for line in text.lines() {
            let t = line.trim();
            if t.is_empty() || t.starts_with(';') || t.starts_with('#') {
                continue;
            }
            if t.starts_with('[') && t.ends_with(']') {
                cur_sec = t[1..t.len() - 1].trim().to_ascii_lowercase();
                continue;
            }
            let Some((k, v)) = t.split_once('=') else {
                continue;
            };
            let key = k.trim().to_ascii_lowercase();
            let val = v.trim();
            match (cur_sec.as_str(), key.as_str()) {
                ("vehicles", "enable_player_seat_priority") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.enable_player_seat_priority = n != 0;
                    }
                }
                ("vehicles", "enable_passenger_approach") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.enable_passenger_approach = n != 0;
                    }
                }
                ("aircraft", "fixed_aa_pause_ticks") => {
                    if let Ok(n) = val.parse::<u32>() {
                        settings.fixed_aa_pause_ticks = n.min(16);
                    }
                }
                ("mortar", "enabled") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.mortar_enabled = n != 0;
                    }
                }
                ("rules", "prefer_ammo_crate") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.prefer_ammo_crate = n != 0;
                    }
                }
                ("rules", "shotgun_reaction_ms") => {
                    if let Ok(n) = val.parse::<u32>() {
                        settings.shotgun_reaction_ms = n.min(2000);
                    }
                }
                ("rules", "smoke_sight") => {
                    if let Ok(n) = val.parse::<i32>() {
                        settings.smoke_sight = n != 0;
                    }
                }
                ("rules", "banned_weapons") => {
                    settings.banned_weapons = val.to_string();
                }
                _ => {}
            }
        }
    }
}

pub fn write_disk_gameplay_files(dir: &Path, settings: &OfflineMpSettings) -> Result<(), String> {
    fs::create_dir_all(dir).map_err(|e| format!("无法访问离线沙盒目录: {e}"))?;

    // 1. config.txt (strictly preserving EA_email, EA_password, [Player] Name!)
    let cfg_path = dir.join("config.txt");
    let existing_cfg = fs::read_to_string(&cfg_path).ok();
    let cfg_updates = build_config_txt_gameplay_updates(settings);
    let updated_cfg = upsert_ini_entries(existing_cfg.as_deref(), &cfg_updates);
    fs::write(&cfg_path, updated_cfg).map_err(|e| format!("写入 config.txt 失败: {e}"))?;

    // 2. bf1bot_tweaks.ini (only write when in OFFLINE_AI_READY mode or file already exists)
    let twk_path = dir.join("bf1bot_tweaks.ini");
    if settings.ai_mode == "OFFLINE_AI_READY" || twk_path.is_file() {
        let existing_twk = fs::read_to_string(&twk_path).ok();
        let twk_updates = build_tweaks_ini_updates(settings);
        let updated_twk = upsert_ini_entries(existing_twk.as_deref(), &twk_updates);
        fs::write(&twk_path, updated_twk)
            .map_err(|e| format!("写入 bf1bot_tweaks.ini 失败: {e}"))?;
    }

    Ok(())
}

pub fn load_persisted_offline_settings() -> OfflineMpSettings {
    let path = offline_settings_json_path();
    let mut settings = fs::read_to_string(&path)
        .ok()
        .and_then(|txt| serde_json::from_str::<OfflineMpSettings>(&txt).ok())
        .unwrap_or_default()
        .sanitized();

    if let Some(gdir) = resolve_effective_game_dir() {
        if let Some(sandbox) = resolve_active_vr_sandbox_dir(&gdir) {
            overlay_disk_files_into_settings(&sandbox, &mut settings);
            let detected_mode = detect_sandbox_offline_mode(&sandbox);
            if detected_mode == "OFFLINE_AI_READY" || detected_mode == "VANILLA_BF1BOT" {
                settings.ai_mode = detected_mode;
            }
        }
    }
    settings.sanitized()
}

pub fn save_persisted_offline_settings_json(settings: &OfflineMpSettings) -> Result<(), String> {
    let path = offline_settings_json_path();
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).map_err(|e| format!("无法创建离线设置目录: {e}"))?;
    }
    let json = serde_json::to_string_pretty(settings)
        .map_err(|e| format!("序列化离线设置失败: {e}"))?;
    fs::write(&path, json).map_err(|e| format!("保存离线设置 JSON 失败: {e}"))
}

// =========================================================================
// 409 LSX Conflict Diagnostics & Whitelisted Repair
// =========================================================================

pub fn is_port_30721_occupied() -> bool {
    let addr = SocketAddr::from(([127, 0, 0, 1], LSX_PORT));
    TcpStream::connect_timeout(&addr, Duration::from_millis(250)).is_ok()
}

pub fn is_whitelisted_409_process_name(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    RESIDUAL_409_WHITELIST.contains(&lower.as_str())
}

pub fn is_origin_client_path_bypassed(val: Option<&str>) -> bool {
    val.map(|s| {
        s.trim()
            .trim_matches('"')
            .eq_ignore_ascii_case(ORIGIN_BYPASS_CLIENT_PATH)
    })
    .unwrap_or(false)
}

pub fn read_origin_client_path() -> Option<String> {
    let key = RegKey::predef(HKEY_LOCAL_MACHINE)
        .open_subkey_with_flags(ORIGIN_CLIENT_PATH_SUBKEY, KEY_READ | KEY_WOW64_64KEY)
        .ok()?;
    let val: String = key.get_value(ORIGIN_CLIENT_PATH_VALUE_NAME).ok()?;
    let trimmed = val.trim().to_string();
    if trimmed.is_empty() {
        None
    } else {
        Some(trimmed)
    }
}

pub fn origin_client_path_backup_file() -> PathBuf {
    launcher_data_dir().join("origin_client_path_backup.txt")
}

pub fn backup_origin_client_path_if_needed(backup_path: &Path, current: Option<&str>) {
    let Some(cur) = current.map(str::trim).filter(|s| !s.is_empty()) else {
        return;
    };
    if is_origin_client_path_bypassed(Some(cur)) {
        return;
    }
    if backup_path.is_file() {
        return;
    }
    if let Some(parent) = backup_path.parent() {
        let _ = fs::create_dir_all(parent);
    }
    let _ = fs::write(backup_path, format!("{cur}\n"));
}

fn run_elevated_reg_set_origin_client_path_value(target_value: &str) -> Result<(), String> {
    let params = format!(
        "add \"HKLM\\{ORIGIN_CLIENT_PATH_SUBKEY}\" /v {ORIGIN_CLIENT_PATH_VALUE_NAME} /t REG_SZ /d \"{target_value}\" /f"
    );
    let mut params_wide: Vec<u16> = params.encode_utf16().collect();
    params_wide.push(0);

    unsafe {
        let mut sei = SHELLEXECUTEINFOW {
            cbSize: std::mem::size_of::<SHELLEXECUTEINFOW>() as u32,
            fMask: SEE_MASK_NOCLOSEPROCESS,
            lpVerb: w!("runas"),
            lpFile: w!("reg.exe"),
            lpParameters: PCWSTR(params_wide.as_ptr()),
            nShow: SW_HIDE.0,
            ..Default::default()
        };
        if let Err(e) = ShellExecuteExW(&mut sei) {
            return Err(format!("ShellExecuteExW(runas reg.exe) 失败: {e}"));
        }
        if !sei.hProcess.is_invalid() {
            let _ = WaitForSingleObject(sei.hProcess, 30_000);
            let _ = CloseHandle(sei.hProcess);
        }
    }
    Ok(())
}

fn run_elevated_reg_set_origin_client_path() -> Result<(), String> {
    run_elevated_reg_set_origin_client_path_value(ORIGIN_BYPASS_CLIENT_PATH)
}

pub fn resolve_origin_client_path_restore_target(
    backup_path: &Path,
    discovered_desktop_exe: Option<&Path>,
) -> Option<String> {
    if let Ok(raw) = fs::read_to_string(backup_path) {
        let trimmed = raw.trim().trim_matches('"');
        if !trimmed.is_empty()
            && !is_origin_client_path_bypassed(Some(trimmed))
            && is_valid_ea_app_executable_candidate(Path::new(trimmed))
        {
            return Some(trimmed.to_string());
        }
    }
    discovered_desktop_exe.and_then(|p| {
        if is_valid_ea_app_executable_candidate(p) {
            Some(p.to_string_lossy().to_string())
        } else {
            None
        }
    })
}

/// Restores `HKLM\SOFTWARE\WOW6432Node\Origin\ClientPath` from `origin_client_path_backup.txt`
/// (or discovered `EADesktop.exe`) if it was previously set to `sdiagnhost.exe` by Offline MP.
/// Returns `true` if the value was restored.
pub fn restore_origin_client_path_if_bypassed_best_effort(allow_uac: bool) -> bool {
    let current = read_origin_client_path();
    if !is_origin_client_path_bypassed(current.as_deref()) {
        return false;
    }

    let executables = discover_ea_app_executables();
    let backup_file = origin_client_path_backup_file();
    let Some(target) = resolve_origin_client_path_restore_target(
        &backup_file,
        executables.desktop_exe.as_deref(),
    ) else {
        append_deploy_log(
            "WARN",
            "OriginRestore",
            "Origin ClientPath is bypassed, but no restore target (backup or EADesktop.exe) was found",
        );
        return false;
    };

    let direct_ok = match RegKey::predef(HKEY_LOCAL_MACHINE)
        .create_subkey_with_flags(ORIGIN_CLIENT_PATH_SUBKEY, KEY_WRITE | KEY_WOW64_64KEY)
    {
        Ok((key, _)) => key
            .set_value(ORIGIN_CLIENT_PATH_VALUE_NAME, &target)
            .is_ok(),
        Err(_) => false,
    };
    if direct_ok && !is_origin_client_path_bypassed(read_origin_client_path().as_deref()) {
        append_deploy_log(
            "INFO",
            "OriginRestore",
            &format!("Directly restored HKLM Origin ClientPath -> {target}"),
        );
        return true;
    }

    if allow_uac {
        if let Err(e) = run_elevated_reg_set_origin_client_path_value(&target) {
            append_deploy_log("WARN", "OriginRestore", &e);
        }
        if !is_origin_client_path_bypassed(read_origin_client_path().as_deref()) {
            append_deploy_log(
                "INFO",
                "OriginRestore",
                &format!("Restored HKLM Origin ClientPath via elevated reg.exe -> {target}"),
            );
            return true;
        }
    }

    append_deploy_log(
        "WARN",
        "OriginRestore",
        "Could not restore HKLM Origin ClientPath (not elevated or UAC cancelled); continuing",
    );
    false
}

pub fn ensure_origin_client_path_bypass() -> Result<(), String> {
    let current = read_origin_client_path();
    if is_origin_client_path_bypassed(current.as_deref()) {
        append_deploy_log(
            "INFO",
            "OriginBypass",
            "ClientPath already set to sdiagnhost.exe",
        );
        return Ok(());
    }

    let cur_desc = current.as_deref().unwrap_or("<unset>");
    append_deploy_log(
        "INFO",
        "OriginBypass",
        &format!("Current HKLM\\{ORIGIN_CLIENT_PATH_SUBKEY}\\ClientPath = {cur_desc}; applying sdiagnhost.exe bypass"),
    );

    let backup_file = origin_client_path_backup_file();
    backup_origin_client_path_if_needed(&backup_file, current.as_deref());

    // 1. Try direct HKLM write first (succeeds immediately if launcher is elevated)
    let direct_ok = match RegKey::predef(HKEY_LOCAL_MACHINE)
        .create_subkey_with_flags(ORIGIN_CLIENT_PATH_SUBKEY, KEY_WRITE | KEY_WOW64_64KEY)
    {
        Ok((key, _)) => key
            .set_value(ORIGIN_CLIENT_PATH_VALUE_NAME, &ORIGIN_BYPASS_CLIENT_PATH)
            .is_ok(),
        Err(_) => false,
    };

    if direct_ok && is_origin_client_path_bypassed(read_origin_client_path().as_deref()) {
        append_deploy_log(
            "INFO",
            "OriginBypass",
            "Directly updated HKLM Origin ClientPath -> sdiagnhost.exe",
        );
        return Ok(());
    }

    // 2. Elevate via UAC ShellExecuteExW("runas", "reg.exe", ...) and wait up to 30s
    if let Err(e) = run_elevated_reg_set_origin_client_path() {
        append_deploy_log("WARN", "OriginBypass", &e);
    }

    let after = read_origin_client_path();
    if is_origin_client_path_bypassed(after.as_deref()) {
        append_deploy_log(
            "INFO",
            "OriginBypass",
            "Elevated reg.exe succeeded: HKLM Origin ClientPath -> sdiagnhost.exe",
        );
        return Ok(());
    }

    let msg = "启动离线战局需要写入防 EA App 劫持注册表项（HKLM\\SOFTWARE\\WOW6432Node\\Origin\\ClientPath -> sdiagnhost.exe），请在弹出的系统管理员权限确认框点击「是」，否则 BF1OFFLINE.exe 会被 EA App 拦截并自动退出。".to_string();
    append_deploy_log(
        "ERROR",
        "OriginBypass",
        &format!(
            "Origin ClientPath bypass failed or UAC cancelled (current={})",
            after.as_deref().unwrap_or("<unset>")
        ),
    );
    Err(msg)
}

pub fn diagnose_409_in_dir(sandbox_dir: Option<&Path>) -> OfflineMp409Report {
    let mut residual_processes: Vec<ResidualProcessInfo> =
        find_running_pids_by_names(RESIDUAL_409_WHITELIST)
            .into_iter()
            .map(|(name, pid)| ResidualProcessInfo { name, pid })
            .collect();
    residual_processes.sort_by(|a, b| a.name.to_lowercase().cmp(&b.name.to_lowercase()).then(a.pid.cmp(&b.pid)));

    let port30721_occupied = is_port_30721_occupied();
    let (license_cache_exists, license_cache_bytes) = sandbox_dir
        .map(|d| d.join("license_cache.txt"))
        .and_then(|p| fs::metadata(p).ok())
        .filter(|m| m.is_file())
        .map(|m| (true, m.len()))
        .unwrap_or((false, 0));

    let origin_client_path = read_origin_client_path();
    let origin_hijack_risk = origin_client_path
        .as_deref()
        .is_some_and(|p| !is_origin_client_path_bypassed(Some(p)));

    let has_conflict = !residual_processes.is_empty() || port30721_occupied || origin_hijack_risk;
    let summary = if has_conflict {
        let mut parts = Vec::new();
        if origin_hijack_risk {
            parts.push("Origin ClientPath 仍指向 EA App（需写入 sdiagnhost.exe 防劫持）".to_string());
        }
        if !residual_processes.is_empty() {
            parts.push(format!("发现 {} 个残留 EA/离线进程", residual_processes.len()));
        }
        if port30721_occupied {
            parts.push(format!("端口 {LSX_PORT} 被占用"));
        }
        if license_cache_exists {
            parts.push("存在 license_cache.txt".to_string());
        }
        format!("检测到潜在 409 / EA App 劫持冲突：{}。", parts.join("，"))
    } else if license_cache_exists && license_cache_bytes == 0 {
        "进程、30721 端口与 Origin 防劫持项均正常（检测到 0 字节无效 license_cache.txt，启动离线战局时将自动清理）。".to_string()
    } else if license_cache_exists {
        "进程、30721 端口与 Origin 防劫持项均正常（存在 license_cache.txt，若登录报 409 可点击一键修复清理）。".to_string()
    } else {
        "未发现 409 或 EA App 劫持冲突，环境正常。".to_string()
    };

    OfflineMp409Report {
        has_conflict,
        residual_processes,
        port30721_occupied,
        license_cache_exists,
        license_cache_bytes,
        summary,
    }
}

fn terminate_pid_safely(pid: u32) {
    unsafe {
        if let Ok(handle) = OpenProcess(PROCESS_TERMINATE, false, pid) {
            let _ = TerminateProcess(handle, 1);
            let _ = CloseHandle(handle);
            return;
        }
    }
    let _ = Command::new("taskkill")
        .args(["/F", "/PID", &pid.to_string()])
        .creation_flags(CREATE_NO_WINDOW)
        .output();
}

pub fn backup_and_clear_license_cache(sandbox_dir: &Path) -> Result<bool, String> {
    let cache_path = sandbox_dir.join("license_cache.txt");
    if !cache_path.is_file() {
        return Ok(false);
    }
    let bak_dir = sandbox_dir.join("_bf1_ai_online_backup");
    fs::create_dir_all(&bak_dir).map_err(|e| format!("创建 license_cache 备份目录失败: {e}"))?;
    let bak_path = bak_dir.join("license_cache.bak");
    fs::copy(&cache_path, &bak_path).map_err(|e| format!("备份 license_cache.txt 失败: {e}"))?;
    fs::remove_file(&cache_path).map_err(|e| format!("清理 license_cache.txt 失败: {e}"))?;
    Ok(true)
}

pub fn fix_409_in_dir(sandbox_dir: Option<&Path>) -> Result<OfflineMp409Report, String> {
    let procs = find_running_pids_by_names(RESIDUAL_409_WHITELIST);
    for (name, pid) in procs {
        if is_whitelisted_409_process_name(&name) && pid != 0 && pid != std::process::id() {
            terminate_pid_safely(pid);
        }
    }

    if let Some(dir) = sandbox_dir {
        let _ = backup_and_clear_license_cache(dir)?;
    }

    ensure_origin_client_path_bypass()?;

    std::thread::sleep(Duration::from_millis(350));
    let mut report = diagnose_409_in_dir(sandbox_dir);
    if !report.has_conflict {
        report.summary = "409 与 EA App 劫持修复完成（已清理残留进程、重置 license_cache.txt 并写入 sdiagnhost.exe 防劫持注册表项）。".to_string();
    }
    Ok(report)
}

// =========================================================================
// Win32 Process / Module / Window Inspection + Bundled Zero-Python Runner
// =========================================================================

pub fn is_module_loaded_in_pid(pid: u32, module_name_lower: &str) -> bool {
    unsafe {
        let Ok(snap) = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid) else {
            return false;
        };
        let mut entry = MODULEENTRY32W {
            dwSize: std::mem::size_of::<MODULEENTRY32W>() as u32,
            ..Default::default()
        };
        let mut found = false;
        if Module32FirstW(snap, &mut entry).is_ok() {
            loop {
                let len = entry
                    .szModule
                    .iter()
                    .position(|&c| c == 0)
                    .unwrap_or(entry.szModule.len());
                let name = String::from_utf16_lossy(&entry.szModule[..len]);
                if name.eq_ignore_ascii_case(module_name_lower) {
                    found = true;
                    break;
                }
                if Module32NextW(snap, &mut entry).is_err() {
                    break;
                }
            }
        }
        let _ = CloseHandle(snap);
        found
    }
}

struct WindowSearchCtx {
    target_pid: u32,
    found: bool,
}

unsafe extern "system" fn enum_bf1_window_proc(hwnd: HWND, lparam: LPARAM) -> BOOL {
    let ctx = &mut *(lparam.0 as *mut WindowSearchCtx);
    let mut win_pid: u32 = 0;
    GetWindowThreadProcessId(hwnd, Some(&mut win_pid));
    if win_pid == ctx.target_pid && IsWindowVisible(hwnd).as_bool() {
        let mut buf = [0u16; 256];
        let n = GetWindowTextW(hwnd, &mut buf);
        if n > 0 {
            let title = String::from_utf16_lossy(&buf[..n as usize]).to_ascii_lowercase();
            if title.contains("battlefield") {
                ctx.found = true;
                return BOOL(0); // stop enumeration
            }
        }
    }
    BOOL(1)
}

pub fn has_bf1_game_window(pid: u32) -> bool {
    let mut ctx = WindowSearchCtx {
        target_pid: pid,
        found: false,
    };
    unsafe {
        let _ = EnumWindows(
            Some(enum_bf1_window_proc),
            LPARAM(&mut ctx as *mut WindowSearchCtx as isize),
        );
    }
    ctx.found
}

pub fn purge_stale_pid_state_files(ext_dir: &Path, live_pids: &[u32]) -> usize {
    let backups_dir = ext_dir.join("backups");
    let Ok(entries) = fs::read_dir(&backups_dir) else {
        return 0;
    };
    let mut removed = 0usize;
    for entry_res in entries.flatten() {
        let path = entry_res.path();
        if !path.is_file() {
            continue;
        }
        let name = entry_res.file_name().to_string_lossy().to_string();
        let lower = name.to_ascii_lowercase();
        let stem = lower
            .strip_suffix(".json.tmp")
            .or_else(|| lower.strip_suffix(".json"));
        let Some(stem) = stem else {
            continue;
        };
        let pid_str = stem
            .strip_prefix("brain_state_")
            .or_else(|| stem.strip_prefix("vehicle_state_"))
            .or_else(|| stem.strip_prefix("loader_state_"));
        let Some(pid_str) = pid_str else {
            continue;
        };
        if let Ok(pid) = pid_str.parse::<u32>() {
            if !live_pids.contains(&pid) && fs::remove_file(&path).is_ok() {
                removed += 1;
                append_deploy_log(
                    "INFO",
                    "PidCleanup",
                    &format!("Removed stale dead-PID state file: {name}"),
                );
            }
        }
    }
    removed
}

/// Deletes `license_cache.txt` in `dir` if it is 0 bytes or contains only whitespace.
/// Never touches a valid non-empty cached license file. Returns `true` if a broken file was removed.
pub fn cleanup_empty_license_cache(dir: &Path) -> bool {
    let cache_path = dir.join("license_cache.txt");
    let Ok(meta) = fs::metadata(&cache_path) else {
        return false;
    };
    if !meta.is_file() {
        return false;
    }
    let is_empty_or_whitespace = if meta.len() == 0 {
        true
    } else if meta.len() <= 4096 {
        fs::read_to_string(&cache_path)
            .map(|s| s.trim().is_empty())
            .unwrap_or(false)
    } else {
        false
    };
    if !is_empty_or_whitespace {
        return false;
    }
    if fs::remove_file(&cache_path).is_ok() {
        append_deploy_log(
            "INFO",
            "LicenseCache",
            &format!(
                "Removed 0-byte/whitespace-only license_cache.txt ({} bytes): {}",
                meta.len(),
                cache_path.display()
            ),
        );
        return true;
    }
    false
}

fn has_valid_nonempty_license_cache(sandbox_dir: &Path) -> bool {
    let path = sandbox_dir.join("license_cache.txt");
    let Ok(meta) = fs::metadata(&path) else {
        return false;
    };
    if !meta.is_file() || meta.len() == 0 {
        return false;
    }
    if meta.len() <= 4096 {
        fs::read_to_string(&path)
            .map(|s| !s.trim().is_empty())
            .unwrap_or(true)
    } else {
        true
    }
}

pub fn check_offline_launch_credentials(sandbox_dir: &Path) -> Result<(), String> {
    check_offline_launch_credentials_with_ea_app(sandbox_dir, false)
}

pub fn check_offline_launch_credentials_with_ea_app(
    sandbox_dir: &Path,
    ea_app_available: bool,
) -> Result<(), String> {
    let acct = read_offline_account_in_dir(sandbox_dir);
    let has_email = !acct.ea_email.trim().is_empty();
    let has_password = acct.has_password;

    if has_email && has_password {
        return Ok(());
    }

    if has_valid_nonempty_license_cache(sandbox_dir) {
        return Ok(());
    }

    // When EA App is installed/running, EADesktop.exe supplies the Battlefield 1 license over LSX (port 3216)
    // once authenticated, so empty EA_email / EA_password in config.txt is valid in EA App session mode!
    if ea_app_available {
        return Ok(());
    }

    let db_ok = fs::metadata(sandbox_dir.join("BF1Offline.db"))
        .map(|m| m.is_file() && m.len() > 0)
        .unwrap_or(false);
    if db_ok && (has_email || has_password) {
        return Ok(());
    }

    if has_password && !has_email {
        Err(
            "当前 config.txt 已保存密码，但「EA 账号邮箱」为空且未检测到 EA App。请安装并登录 EA App，或在「本地离线账号与 409 排障」补填 EA 邮箱并点击「保存账号」后再启动。"
                .to_string(),
        )
    } else if has_email && !has_password {
        Err(
            "当前 config.txt 已填写邮箱，但尚未保存「EA 账号密码」且未检测到 EA App。请安装并登录 EA App，或填写密码并点击「保存账号」后再启动。"
                .to_string(),
        )
    } else {
        Err(
            "尚未配置离线登录凭证且未检测到 EA App。请先安装并登录 EA App，或在「本地离线账号与 409 排障」填写 EA 账号邮箱与密码并点击「保存账号」后再启动。"
                .to_string(),
        )
    }
}

pub fn cleanup_residual_ea_processes_before_launch() -> Vec<(String, u32)> {
    let procs = find_running_pids_by_names(EA_BACKGROUND_PROCESS_NAMES);
    let mut terminated = Vec::new();
    for (name, pid) in procs {
        if pid != 0 && pid != std::process::id() {
            terminate_pid_safely(pid);
            terminated.push((name, pid));
        }
    }
    if !terminated.is_empty() {
        let summary: Vec<String> = terminated
            .iter()
            .map(|(n, p)| format!("{n}(PID={p})"))
            .collect();
        append_deploy_log(
            "INFO",
            "PreLaunch409",
            &format!(
                "Terminated {} residual EA background process(es) while preserving license_cache.txt: {}",
                terminated.len(),
                summary.join(", ")
            ),
        );
        std::thread::sleep(Duration::from_millis(350));
    }
    terminated
}

fn run_bundled_worker_module(
    ext_dir: &Path,
    module_name: &str,
    args: &[String],
) -> Result<(i32, String), String> {
    let launcher_exe = ext_dir.join("BF1BotLauncher.exe");
    if !launcher_exe.is_file() {
        return Err("未找到离线扩展核心程序 BF1BotLauncher.exe，请先下载或导入扩展包。".to_string());
    }

    let mut cmd = Command::new(&launcher_exe);
    cmd.arg("--run-module").arg(module_name);
    for a in args {
        cmd.arg(a);
    }
    cmd.current_dir(ext_dir);
    cmd.creation_flags(CREATE_NO_WINDOW);

    let output = cmd
        .output()
        .map_err(|e| {
            let msg = format!("调用内置模块 {module_name} 失败: {e}");
            append_deploy_log("ERROR", "Worker", &msg);
            msg
        })?;
    let code = output.status.code().unwrap_or(-1);
    let mut combined = String::from_utf8_lossy(&output.stdout).to_string();
    let err = String::from_utf8_lossy(&output.stderr);
    if !err.trim().is_empty() {
        if !combined.is_empty() {
            combined.push('\n');
        }
        combined.push_str(&err);
    }
    let condensed = combined.trim();
    let preview = if condensed.chars().count() > 260 {
        let head: String = condensed.chars().take(260).collect();
        format!("{head}...")
    } else {
        condensed.to_string()
    };
    append_deploy_log(
        if code == 0 { "INFO" } else { "WARN" },
        "Worker",
        &format!(
            "module={module_name} args=[{}] rc={code} out={}",
            args.join(" "),
            if preview.is_empty() { "<empty>" } else { &preview }
        ),
    );
    Ok((code, combined))
}

pub fn inject_and_sync_pid(
    ext_dir: &Path,
    pid: u32,
    settings: &OfflineMpSettings,
) -> Result<String, String> {
    // Purge stale dead-PID state files first so recycled Windows PIDs never skip fresh injection
    let live_pids = find_bf1_offline_pids();
    let _ = purge_stale_pid_state_files(ext_dir, &live_pids);

    let s = settings.sanitized();
    let pid_str = pid.to_string();
    let p1_mask = format!("0x{:02X}", compose_phase1_mask(&s));
    let p2_mask = format!("0x{:04X}", compose_phase2_mask(&s));
    let veh_flags = format!("0x{:X}", compose_vehicle_flags(&s));
    let perf_arg = if s.perf_silent_log { "on" } else { "off" };
    let mut warnings: Vec<String> = Vec::new();

    // 1. Base chassis modules (5, idempotent)
    for m in LIGHT_BASE_MODULES {
        match run_bundled_worker_module(
            ext_dir,
            "bf1_loader",
            &["--pid".into(), pid_str.clone(), "apply".into(), (*m).into()],
        ) {
            Ok((0, _)) => {}
            Ok((rc, out)) => warnings.push(format!("bf1_loader:{m}(rc={rc}: {})", out.trim())),
            Err(e) => warnings.push(e),
        }
    }

    // 2. Micro-patches (5, idempotent)
    for p in MICRO_PATCHES {
        match run_bundled_worker_module(
            ext_dir,
            "patch_tool",
            &["apply".into(), (*p).into(), "--pid".into(), pid_str.clone()],
        ) {
            Ok((0, _)) => {}
            Ok((rc, out)) => warnings.push(format!("patch_tool:{p}(rc={rc}: {})", out.trim())),
            Err(e) => warnings.push(e),
        }
    }

    // 3. Infantry brain (bf1_ai_brain)
    let brain_state = ext_dir.join("backups").join(format!("brain_state_{pid}.json"));
    if !brain_state.is_file() {
        let (rc, out) = run_bundled_worker_module(
            ext_dir,
            "brain_loader",
            &["--pid".into(), pid_str.clone(), "inject".into()],
        )?;
        if rc != 0 {
            return Err(format!("挂载步兵大脑失败 (rc={rc}): {}", out.trim()));
        }
    }

    for args in [
        vec!["--pid".into(), pid_str.clone(), "enable".into(), "1".into()],
        vec!["--pid".into(), pid_str.clone(), "combat-enable".into(), "1".into()],
        vec!["--pid".into(), pid_str.clone(), "difficulty".into(), s.difficulty.to_string()],
        vec!["--pid".into(), pid_str.clone(), "phase1-flags".into(), p1_mask],
        vec!["--pid".into(), pid_str.clone(), "phase2-flags".into(), p2_mask],
        vec!["--pid".into(), pid_str.clone(), "perf-mode".into(), perf_arg.into()],
    ] {
        if let Ok((rc, out)) = run_bundled_worker_module(ext_dir, "brain_loader", &args) {
            if rc != 0 {
                warnings.push(format!("brain_loader(rc={rc}: {})", out.trim()));
            }
        }
    }

    // 4. Vehicle brain (bf1_vehicle_brain)
    let veh_state = ext_dir.join("backups").join(format!("vehicle_state_{pid}.json"));
    if s.vehicle_brain_enabled {
        if !veh_state.is_file() {
            let (rc, out) = run_bundled_worker_module(
                ext_dir,
                "vehicle_loader",
                &[
                    "inject".into(),
                    "--pid".into(),
                    pid_str.clone(),
                    "--enable".into(),
                    "--flags".into(),
                    veh_flags.clone(),
                ],
            )?;
            if rc != 0 {
                return Err(format!("挂载载具大脑失败 (rc={rc}): {}", out.trim()));
            }
        } else {
            for args in [
                vec!["enable".into(), "--pid".into(), pid_str.clone(), "1".into()],
                vec!["flags".into(), "--pid".into(), pid_str.clone(), veh_flags.clone()],
            ] {
                if let Ok((rc, out)) = run_bundled_worker_module(ext_dir, "vehicle_loader", &args) {
                    if rc != 0 {
                        warnings.push(format!("vehicle_loader(rc={rc}: {})", out.trim()));
                    }
                }
            }
        }
        for args in [
            vec!["tank-mode".into(), "--pid".into(), pid_str.clone(), s.tank_mode.to_string()],
            vec![
                "human-grace".into(),
                "--pid".into(),
                pid_str.clone(),
                s.human_veh_grace_sec.to_string(),
            ],
            vec![
                "behemoth".into(),
                "--pid".into(),
                pid_str.clone(),
                s.behemoth_ai_mode.clone(),
            ],
        ] {
            if let Ok((rc, out)) = run_bundled_worker_module(ext_dir, "vehicle_loader", &args) {
                if rc != 0 {
                    warnings.push(format!("vehicle_loader(rc={rc}: {})", out.trim()));
                }
            }
        }
    } else if veh_state.is_file() {
        if let Ok((rc, out)) = run_bundled_worker_module(
            ext_dir,
            "vehicle_loader",
            &["enable".into(), "--pid".into(), pid_str.clone(), "0".into()],
        ) {
            if rc != 0 {
                warnings.push(format!("vehicle_loader disable(rc={rc}: {})", out.trim()));
            }
        }
    }

    // 5. Optional bot identity sync
    if let Ok((rc, out)) = run_bundled_worker_module(
        ext_dir,
        "bot_identity",
        &["--pid".into(), pid_str, "apply-if-needed".into()],
    ) {
        if rc != 0 {
            warnings.push(format!("bot_identity(rc={rc}: {})", out.trim()));
        }
    }

    if warnings.is_empty() {
        Ok("双大脑 30 钩已自动挂载并同步全部战术参数。".to_string())
    } else {
        Ok(format!(
            "双大脑核心已挂载（{} 个辅助同步项有警告，详情见脱敏诊断包）。",
            warnings.len()
        ))
    }
}

pub fn hot_sync_running_pid(ext_dir: &Path, pid: u32, settings: &OfflineMpSettings) -> bool {
    if !is_extension_extracted(ext_dir) {
        return false;
    }
    let s = settings.sanitized();
    let pid_str = pid.to_string();
    let mut synced_any = false;

    let brain_state = ext_dir.join("backups").join(format!("brain_state_{pid}.json"));
    if brain_state.is_file() {
        let p1_mask = format!("0x{:02X}", compose_phase1_mask(&s));
        let p2_mask = format!("0x{:04X}", compose_phase2_mask(&s));
        let perf_arg = if s.perf_silent_log { "on" } else { "off" };
        for args in [
            vec!["--pid".into(), pid_str.clone(), "difficulty".into(), s.difficulty.to_string()],
            vec!["--pid".into(), pid_str.clone(), "phase1-flags".into(), p1_mask],
            vec!["--pid".into(), pid_str.clone(), "phase2-flags".into(), p2_mask],
            vec!["--pid".into(), pid_str.clone(), "perf-mode".into(), perf_arg.into()],
        ] {
            if let Ok((0, _)) = run_bundled_worker_module(ext_dir, "brain_loader", &args) {
                synced_any = true;
            }
        }
    }

    let veh_state = ext_dir.join("backups").join(format!("vehicle_state_{pid}.json"));
    if veh_state.is_file() {
        let en = if s.vehicle_brain_enabled { "1" } else { "0" };
        let veh_flags = format!("0x{:X}", compose_vehicle_flags(&s));
        for args in [
            vec!["enable".into(), "--pid".into(), pid_str.clone(), en.into()],
            vec!["flags".into(), "--pid".into(), pid_str.clone(), veh_flags],
            vec!["tank-mode".into(), "--pid".into(), pid_str.clone(), s.tank_mode.to_string()],
            vec!["human-grace".into(), "--pid".into(), pid_str.clone(), s.human_veh_grace_sec.to_string()],
            vec!["behemoth".into(), "--pid".into(), pid_str.clone(), s.behemoth_ai_mode.clone()],
        ] {
            if let Ok((0, _)) = run_bundled_worker_module(ext_dir, "vehicle_loader", &args) {
                synced_any = true;
            }
        }
    } else if s.vehicle_brain_enabled && brain_state.is_file() {
        let veh_flags = format!("0x{:X}", compose_vehicle_flags(&s));
        if let Ok((0, _)) = run_bundled_worker_module(
            ext_dir,
            "vehicle_loader",
            &["inject".into(), "--pid".into(), pid_str, "--enable".into(), "--flags".into(), veh_flags],
        ) {
            synced_any = true;
        }
    }

    synced_any
}

// =========================================================================
// Extension Deployment, Download (Proxy + Mirror), ZIP Import & Launch
// =========================================================================

fn read_windows_system_http_proxy() -> Option<String> {
    let key = RegKey::predef(HKEY_CURRENT_USER)
        .open_subkey_with_flags(
            r"Software\Microsoft\Windows\CurrentVersion\Internet Settings",
            KEY_READ,
        )
        .ok()?;
    let enabled: u32 = key.get_value("ProxyEnable").ok()?;
    if enabled == 0 {
        return None;
    }
    let server: String = key.get_value("ProxyServer").ok()?;
    let trimmed = server.trim();
    if trimmed.is_empty() {
        return None;
    }
    // Handle both "127.0.0.1:7897" and "http=127.0.0.1:7897;https=127.0.0.1:7897"
    let raw_addr = if trimmed.contains('=') {
        trimmed
            .split(';')
            .find_map(|part| {
                let (k, v) = part.split_once('=')?;
                if k.trim().eq_ignore_ascii_case("https") || k.trim().eq_ignore_ascii_case("http")
                {
                    Some(v.trim())
                } else {
                    None
                }
            })
            .unwrap_or(trimmed)
    } else {
        trimmed
    };
    if raw_addr.contains("://") {
        Some(raw_addr.to_string())
    } else {
        Some(format!("http://{raw_addr}"))
    }
}

pub fn copy_if_needed(src: &Path, dst: &Path) -> Result<bool, String> {
    let src_fp = compute_file_fingerprint(src)?;
    if dst.is_file() {
        if let Ok(dst_fp) = compute_file_fingerprint(dst) {
            if dst_fp == src_fp {
                return Ok(false);
            }
        }
    }
    fs::copy(src, dst).map_err(|e| {
        let os_code = e
            .raw_os_error()
            .map(|c| format!("os_error={c}"))
            .unwrap_or_else(|| "os_error=none".to_string());
        let blocking = find_running_blocking_processes();
        let lock_hint = if blocking.is_empty() {
            String::new()
        } else {
            format!("（检测到可能占用文件的运行进程：{}）", blocking.join(", "))
        };
        let msg = format!(
            "复制文件失败 ({} -> {}, {os_code}): {e}{lock_hint}",
            src.display(),
            dst.display()
        );
        append_deploy_log("ERROR", "DeployCopy", &msg);
        msg
    })?;
    append_deploy_log(
        "INFO",
        "DeployCopy",
        &format!(
            "Copied {} -> {} ({} bytes)",
            src.file_name().and_then(|s| s.to_str()).unwrap_or("file"),
            dst.display(),
            src_fp.0
        ),
    );
    Ok(true)
}

pub fn deploy_extension_to_sandbox(
    ext_dir: &Path,
    sandbox_dir: &Path,
    ai_mode: &str,
) -> Result<(), String> {
    let missing = missing_extracted_extension_files(ext_dir);
    if !missing.is_empty() {
        let msg = format!(
            "离线扩展包核心文件缺失（{}），可能被 Windows Defender / 杀毒软件误删隔离，请添加白名单后重新解压或下载。",
            missing.join(", ")
        );
        append_deploy_log("ERROR", "Deploy", &msg);
        return Err(msg);
    }
    fs::create_dir_all(sandbox_dir)
        .map_err(|e| format!("无法访问 VR 沙盒目录 {}: {e}", sandbox_dir.display()))?;

    let base_src = ext_dir.join("release_assets").join("offline_base");
    let tp_src = ext_dir.join("release_assets").join("third_party_3.6.14");

    // 1. Protect any existing original dbdata.dll before overwriting with offline dbdata.dll
    let src_dbdata = base_src.join("dbdata.dll");
    let dst_dbdata = sandbox_dir.join("dbdata.dll");
    let online_bak_dbdata = sandbox_dir.join("_bf1_ai_online_backup").join("dbdata.dll");
    if src_dbdata.is_file() && dst_dbdata.is_file() && !online_bak_dbdata.is_file() {
        let different = match (
            compute_file_fingerprint(&src_dbdata),
            compute_file_fingerprint(&dst_dbdata),
        ) {
            (Ok(a), Ok(b)) => a != b,
            _ => true,
        };
        if different {
            if let Some(parent) = online_bak_dbdata.parent() {
                fs::create_dir_all(parent)
                    .map_err(|e| format!("创建原版 dbdata.dll 备份目录失败: {e}"))?;
            }
            fs::copy(&dst_dbdata, &online_bak_dbdata)
                .map_err(|e| format!("备份原有 dbdata.dll 失败: {e}"))?;
            append_deploy_log(
                "INFO",
                "Deploy",
                &format!(
                    "Backed up pre-existing dbdata.dll to {}",
                    online_bak_dbdata.display()
                ),
            );
        }
    }

    // 2. Copy core offline base files (hash/fingerprint-verified so same-size mismatched files are always repaired)
    for name in OFFLINE_BASE_FILES {
        let src = base_src.join(name);
        if src.is_file() {
            copy_if_needed(&src, &sandbox_dir.join(name))?;
        }
    }

    // 3. Sync backed-up config.txt if absent in sandbox OR sandbox config.txt lacks credentials that backup has
    let dst_cfg = sandbox_dir.join("config.txt");
    let bak_cfg = offline_config_backup_path();
    if bak_cfg.is_file() {
        let should_restore = if !dst_cfg.is_file() {
            true
        } else {
            let dst_acct = read_offline_account_from_file(&dst_cfg);
            let bak_acct = read_offline_account_from_file(&bak_cfg);
            dst_acct.ea_email.trim().is_empty()
                && !dst_acct.has_password
                && (!bak_acct.ea_email.trim().is_empty() || bak_acct.has_password)
        };
        if should_restore {
            let _ = fs::copy(&bak_cfg, &dst_cfg);
            append_deploy_log(
                "INFO",
                "Deploy",
                &format!("Synced backed-up offline config.txt into {}", dst_cfg.display()),
            );
        }
    }

    // 4. Apply Enhanced AI vs Pure Vanilla bf1bot file set
    if ai_mode == "VANILLA_BF1BOT" {
        for name in ENHANCED_TUNING_FILES {
            let p = sandbox_dir.join(name);
            if p.is_file() {
                let _ = fs::remove_file(&p);
            }
        }
        let twk = sandbox_dir.join("bf1bot_tweaks.ini");
        if twk.is_file() {
            let _ = fs::remove_file(&twk);
        }
    } else {
        for name in ENHANCED_TUNING_FILES {
            let src = tp_src.join(name);
            if src.is_file() {
                copy_if_needed(&src, &sandbox_dir.join(name))?;
            }
        }
        let dst_twk = sandbox_dir.join("bf1bot_tweaks.ini");
        if !dst_twk.is_file() {
            let src_twk = tp_src.join("bf1bot_tweaks.ini");
            if src_twk.is_file() {
                fs::copy(&src_twk, &dst_twk)
                    .map_err(|e| format!("复制默认 bf1bot_tweaks.ini 失败: {e}"))?;
            }
        }
    }

    let _ = upsert_managed_user_cfg_for_host(sandbox_dir);
    let _ = register_vr_sandbox_dgpu_preference(sandbox_dir);
    append_deploy_log(
        "INFO",
        "Deploy",
        &format!(
            "Deployed offline MP extension to {} (ai_mode={ai_mode})",
            sandbox_dir.display()
        ),
    );
    Ok(())
}

fn ensure_vr_sandbox_ready_for_offline(game_dir: &Path) -> Result<PathBuf, String> {
    let mode = detect_install_mode(game_dir);
    let profsave = profsave_profile_path();
    append_deploy_log(
        "INFO",
        "Sandbox",
        &format!(
            "Ensuring VR sandbox ready for {} (current mode={mode})",
            game_dir.display()
        ),
    );
    if mode == "Uninstalled" {
        if let Some(payload) = discover_payload_paths() {
            let _ = install_vr_mode_for_dir(game_dir, &payload, profsave.as_deref())?;
        } else {
            return Err(
                "尚未安装 VR 沙盒，且启动器同目录下缺少 mod/dxgi.dll 或 runtime/bf1.exe；请先完整解压发布包并在「启动」页安装 VR 模式。"
                    .to_string(),
            );
        }
    } else if mode == "VanillaOnline" {
        if let Some(payload) = discover_payload_paths() {
            let _ = install_vr_mode_for_dir(game_dir, &payload, profsave.as_deref())?;
        } else {
            let _ = remount_existing_vr_sandbox(game_dir, profsave.as_deref(), false)?;
        }
    } else if let Some(p) = profsave.as_deref() {
        let _ = enforce_profsave_dx11(p)?;
    }

    let sandbox = resolve_active_vr_sandbox_dir(game_dir)
        .ok_or_else(|| "无法定位隔离的 VR 沙盒目录（已阻止向原版联机目录写入），请先在「启动」页安装 VR 模式。".to_string())?;
    let payload = discover_payload_paths();
    if crate::installer::sync_vr_mod_dxgi_if_outdated(&sandbox, payload.as_ref())? {
        append_deploy_log(
            "INFO",
            "Sandbox",
            &format!("Auto-synced updated mod/dxgi.dll into {}", sandbox.display()),
        );
    }
    Ok(sandbox)
}

pub fn extract_zip_archive(zip_path: &Path, dest_dir: &Path) -> Result<(), String> {
    fs::create_dir_all(dest_dir)
        .map_err(|e| format!("无法创建扩展包解压目录 {}: {e}", dest_dir.display()))?;

    let file = File::open(zip_path)
        .map_err(|e| format!("无法打开压缩包 {}: {e}", zip_path.display()))?;
    let mut archive = zip::ZipArchive::new(file)
        .map_err(|e| format!("解析 ZIP 压缩包失败（文件可能已损坏）: {e}"))?;

    // Detect if a user re-zipped with a single root wrapper folder (e.g. BF1BotAI-Full-v1.0.0/...)
    let mut root_has_launcher = false;
    let mut single_top_dir: Option<String> = None;
    let mut multiple_top_entries = false;
    let mut wrapper_has_launcher = false;

    for idx in 0..archive.len() {
        let Ok(entry) = archive.by_index(idx) else {
            continue;
        };
        let Some(enclosed) = entry.enclosed_name() else {
            continue;
        };
        let mut comps = enclosed.components().filter_map(|c| match c {
            Component::Normal(s) => s.to_str().map(|v| v.to_string()),
            _ => None,
        });
        let Some(first) = comps.next() else {
            continue;
        };
        let second = comps.next();
        if first.eq_ignore_ascii_case("BF1BotLauncher.exe") && second.is_none() {
            root_has_launcher = true;
        }
        if let Some(sec) = second.as_deref() {
            if sec.eq_ignore_ascii_case("BF1BotLauncher.exe") && comps.next().is_none() {
                wrapper_has_launcher = true;
            }
        }
        match &single_top_dir {
            None => single_top_dir = Some(first),
            Some(prev) if !prev.eq_ignore_ascii_case(&first) => {
                multiple_top_entries = true;
            }
            _ => {}
        }
    }

    let strip_prefix: Option<String> =
        if !root_has_launcher && !multiple_top_entries && wrapper_has_launcher {
            single_top_dir
        } else {
            None
        };

    if let Some(ref prefix) = strip_prefix {
        append_deploy_log(
            "INFO",
            "Extract",
            &format!("Detected nested wrapper folder '{prefix}/'; auto-flattening during extraction"),
        );
    }

    let mut extracted_files = 0usize;
    for idx in 0..archive.len() {
        let mut entry = archive
            .by_index(idx)
            .map_err(|e| format!("读取 ZIP 条目 #{idx} 失败: {e}"))?;
        let Some(enclosed) = entry.enclosed_name() else {
            append_deploy_log(
                "WARN",
                "Extract",
                &format!("Skipped unsafe zip-slip path entry: {}", entry.name()),
            );
            continue;
        };

        let rel_path: PathBuf = if let Some(ref prefix) = strip_prefix {
            let mut it = enclosed.components();
            let first = it.next();
            let matches_prefix = first
                .and_then(|c| match c {
                    Component::Normal(s) => s.to_str(),
                    _ => None,
                })
                .is_some_and(|s| s.eq_ignore_ascii_case(prefix));
            if matches_prefix {
                it.as_path().to_path_buf()
            } else {
                enclosed.to_path_buf()
            }
        } else {
            enclosed.to_path_buf()
        };

        if rel_path.as_os_str().is_empty() {
            continue;
        }

        let out_path = dest_dir.join(&rel_path);
        if entry.is_dir() {
            fs::create_dir_all(&out_path)
                .map_err(|e| format!("创建解压子目录失败 {}: {e}", out_path.display()))?;
        } else {
            if let Some(parent) = out_path.parent() {
                fs::create_dir_all(parent)
                    .map_err(|e| format!("创建解压父目录失败 {}: {e}", parent.display()))?;
            }
            let mut out_file = File::create(&out_path)
                .map_err(|e| format!("创建解压文件失败 {}: {e}", out_path.display()))?;
            io::copy(&mut entry, &mut out_file)
                .map_err(|e| format!("写入解压文件失败 {}: {e}", out_path.display()))?;
            extracted_files += 1;
        }
    }

    append_deploy_log(
        "INFO",
        "Extract",
        &format!(
            "Extracted {extracted_files} file(s) from {} into {}",
            zip_path.display(),
            dest_dir.display()
        ),
    );
    Ok(())
}

fn verify_extract_and_deploy_zip(zip_path: &Path, purge_on_corrupt: bool) -> Result<(), String> {
    {
        let mut st = runtime_state_cell().lock().unwrap();
        st.download_state = "verifying".to_string();
        st.download_progress_pct = 100.0;
        st.download_message = "正在校验扩展包 SHA-256 指纹…".to_string();
    }

    let meta = fs::metadata(zip_path)
        .map_err(|e| format!("无法读取压缩包 {}: {e}", zip_path.display()))?;
    if meta.len() != OFFLINE_MP_ZIP_SIZE {
        let msg = format!(
            "压缩包大小不匹配（当前 {} 字节，预期 {} 字节）。",
            meta.len(),
            OFFLINE_MP_ZIP_SIZE
        );
        append_deploy_log("ERROR", "Verify", &msg);
        if purge_on_corrupt {
            let _ = fs::remove_file(zip_path);
            append_deploy_log("WARN", "Verify", "Purged corrupted cached zip after size mismatch");
        }
        return Err(msg);
    }
    let sha = compute_file_sha256_upper(zip_path)?;
    if sha != OFFLINE_MP_ZIP_SHA256 {
        let msg = format!("压缩包 SHA-256 校验失败（实际 {sha}）。");
        append_deploy_log("ERROR", "Verify", &msg);
        if purge_on_corrupt {
            let _ = fs::remove_file(zip_path);
            append_deploy_log("WARN", "Verify", "Purged corrupted cached zip after SHA-256 mismatch");
        }
        return Err(msg);
    }
    append_deploy_log("INFO", "Verify", "SHA-256 verification passed");

    {
        let mut st = runtime_state_cell().lock().unwrap();
        st.download_state = "extracting".to_string();
        st.download_message = "校验通过，正在解压并部署离线多人组件…".to_string();
    }

    let ext_dir = offline_ext_dir();
    extract_zip_archive(zip_path, &ext_dir)?;
    let missing = missing_extracted_extension_files(&ext_dir);
    if !missing.is_empty() {
        let msg = format!(
            "压缩包 SHA-256 已通过，但解压后缺少关键组件（{}）——大概率被 Windows Defender / 杀毒软件静默隔离！请将启动器数据目录加入白名单后重试。",
            missing.join(", ")
        );
        append_deploy_log("ERROR", "Extract", &msg);
        return Err(msg);
    }

    let settings = load_persisted_offline_settings();
    let final_msg = if let Some(gdir) = resolve_effective_game_dir() {
        let sandbox = ensure_vr_sandbox_ready_for_offline(&gdir)?;
        deploy_extension_to_sandbox(&ext_dir, &sandbox, &settings.ai_mode)?;
        write_disk_gameplay_files(&sandbox, &settings)?;
        "离线多人扩展包已校验并部署就绪。".to_string()
    } else {
        append_deploy_log(
            "WARN",
            "Deploy",
            "Extension extracted to cache, but no BF1 game directory is selected yet",
        );
        "扩展包已校验并解压至本地缓存，但尚未指定《战地风云 1》游戏目录；请先在「启动」页选择目录后点击「部署已缓存扩展」。"
            .to_string()
    };

    {
        let mut st = runtime_state_cell().lock().unwrap();
        st.download_state = "ready".to_string();
        st.download_progress_pct = 100.0;
        st.downloaded_bytes = OFFLINE_MP_ZIP_SIZE;
        st.total_bytes = OFFLINE_MP_ZIP_SIZE;
        st.download_message = final_msg;
    }
    Ok(())
}

pub fn deploy_cached_offline_mp_now() -> Result<OfflineMpStatus, String> {
    if !find_bf1_offline_pids().is_empty() {
        return Err("BF1OFFLINE.exe 正在运行，请先退出游戏后再部署或修复组件。".to_string());
    }
    let ext_dir = offline_ext_dir();
    if !is_extension_extracted(&ext_dir) {
        let zip_path = offline_zip_cache_path();
        if zip_path.is_file() {
            append_deploy_log(
                "INFO",
                "DeployCached",
                "Extracted dir incomplete; verifying and re-extracting cached zip",
            );
            verify_extract_and_deploy_zip(&zip_path, true)?;
            return Ok(get_offline_mp_status_now(
                "已从本地缓存压缩包重新解压并部署至 VR 沙盒。",
            ));
        }
        let missing = missing_extracted_extension_files(&ext_dir);
        return Err(format!(
            "本地缓存尚未就绪（缺少：{}），请先下载或导入 BF1BotAI-Full-v1.0.0.zip。",
            missing.join(", ")
        ));
    }

    let gdir = resolve_effective_game_dir()
        .ok_or_else(|| "尚未检测到《战地风云 1》游戏目录，请先在「启动」页选择游戏目录。".to_string())?;
    let settings = load_persisted_offline_settings();
    let sandbox = ensure_vr_sandbox_ready_for_offline(&gdir)?;
    deploy_extension_to_sandbox(&ext_dir, &sandbox, &settings.ai_mode)?;
    write_disk_gameplay_files(&sandbox, &settings)?;

    {
        let mut st = runtime_state_cell().lock().unwrap();
        st.download_state = "ready".to_string();
        st.download_progress_pct = 100.0;
        st.downloaded_bytes = OFFLINE_MP_ZIP_SIZE;
        st.total_bytes = OFFLINE_MP_ZIP_SIZE;
        st.download_message = "已将本地缓存的离线多人组件部署至 VR 沙盒。".to_string();
    }
    Ok(get_offline_mp_status_now(
        "已将本地缓存的离线多人组件部署至 VR 沙盒。",
    ))
}

fn cleanup_candidate_part_files(data_dir: &Path) {
    if let Ok(entries) = fs::read_dir(data_dir) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if (name.starts_with("BF1BotAI-Full-v1.0.0.cand") && name.ends_with(".part"))
                || (name.starts_with("curl_stderr_cand") && name.ends_with(".tmp"))
            {
                let _ = fs::remove_file(entry.path());
            }
        }
    }
}

pub fn start_download_offline_mp_extension(use_mirror: bool) -> Result<OfflineMpStatus, String> {
    {
        let mut st = runtime_state_cell().lock().unwrap();
        if matches!(
            st.download_state.as_str(),
            "downloading" | "verifying" | "extracting"
        ) {
            return Ok(build_offline_mp_status_locked(&st, "扩展包正在处理中，请稍候。"));
        }
        st.download_state = "downloading".to_string();
        st.download_progress_pct = 0.0;
        st.downloaded_bytes = 0;
        st.total_bytes = OFFLINE_MP_ZIP_SIZE;
        st.download_message = "正在连接下载服务器…".to_string();
    }

    append_deploy_log(
        "INFO",
        "Download",
        &format!("Starting offline MP extension download (use_mirror={use_mirror})"),
    );

    std::thread::spawn(move || {
        let data_dir = launcher_data_dir();
        let zip_path = offline_zip_cache_path();
        if let Some(parent) = zip_path.parent() {
            let _ = fs::create_dir_all(parent);
        }

        // Reuse already-verified cached archive if present; immediately purge corrupted cache to avoid HTTP 416 deadlocks!
        let mut already_valid = false;
        if let Ok(meta) = fs::metadata(&zip_path) {
            if meta.len() == OFFLINE_MP_ZIP_SIZE {
                if let Ok(sha) = compute_file_sha256_upper(&zip_path) {
                    if sha == OFFLINE_MP_ZIP_SHA256 {
                        already_valid = true;
                        append_deploy_log("INFO", "Download", "Reusing verified cached zip archive");
                    } else {
                        append_deploy_log(
                            "WARN",
                            "Download",
                            &format!("Purging cached zip with bad SHA-256 ({sha})"),
                        );
                        let _ = fs::remove_file(&zip_path);
                    }
                }
            } else {
                append_deploy_log(
                    "WARN",
                    "Download",
                    &format!(
                        "Purging incomplete/corrupt cached zip (size={}, expected={OFFLINE_MP_ZIP_SIZE})",
                        meta.len()
                    ),
                );
                let _ = fs::remove_file(&zip_path);
            }
        }

        if !already_valid {
            cleanup_candidate_part_files(&data_dir);
            let proxy = read_windows_system_http_proxy();
            let mut candidates: Vec<(&str, Option<&str>)> = Vec::new();
            if use_mirror {
                for m in OFFLINE_MP_MIRROR_URLS {
                    candidates.push((*m, None));
                }
                if let Some(px) = proxy.as_deref() {
                    candidates.push((OFFLINE_MP_GITHUB_URL, Some(px)));
                }
                candidates.push((OFFLINE_MP_GITHUB_URL, None));
            } else {
                if let Some(px) = proxy.as_deref() {
                    candidates.push((OFFLINE_MP_GITHUB_URL, Some(px)));
                }
                candidates.push((OFFLINE_MP_GITHUB_URL, None));
                for m in OFFLINE_MP_MIRROR_URLS {
                    candidates.push((*m, None));
                }
            }

            let mut downloaded_ok = false;
            let mut last_err = String::new();
            for (idx, (url, px)) in candidates.iter().enumerate() {
                let part_path = data_dir.join(format!("BF1BotAI-Full-v1.0.0.cand{idx}.part"));
                let stderr_path = data_dir.join(format!("curl_stderr_cand{idx}.tmp"));
                let _ = fs::remove_file(&part_path);
                let _ = fs::remove_file(&stderr_path);

                let proxy_mode = if px.is_some() { "system-proxy" } else { "direct" };
                append_deploy_log(
                    "INFO",
                    "Download",
                    &format!(
                        "Attempt {}/{}: url={url} proxy={proxy_mode}",
                        idx + 1,
                        candidates.len()
                    ),
                );

                {
                    let mut st = runtime_state_cell().lock().unwrap();
                    st.download_state = "downloading".to_string();
                    st.downloaded_bytes = 0;
                    st.download_progress_pct = 0.0;
                    st.download_message = if idx == 0 {
                        "正在下载 BF1BotAI-Full-v1.0.0.zip (约 868 MB)…".to_string()
                    } else {
                        format!("正在切换备用源重试下载 ({}/{})…", idx + 1, candidates.len())
                    };
                }

                let mut cmd = Command::new("curl.exe");
                cmd.args([
                    "-fL",
                    "-sS",
                    "--retry",
                    "2",
                    "--connect-timeout",
                    "20",
                    "--speed-limit",
                    "10240",
                    "--speed-time",
                    "25",
                    "-o",
                    &part_path.to_string_lossy(),
                ]);
                if let Some(proxy_url) = px {
                    cmd.args(["-x", proxy_url]);
                }
                cmd.arg(url);
                cmd.stdout(Stdio::null());
                if let Ok(stderr_file) = File::create(&stderr_path) {
                    cmd.stderr(Stdio::from(stderr_file));
                } else {
                    cmd.stderr(Stdio::null());
                }
                cmd.creation_flags(CREATE_NO_WINDOW);

                let mut curl_ok = false;
                match cmd.spawn() {
                    Ok(mut child) => loop {
                        if let Ok(meta) = fs::metadata(&part_path) {
                            let cur = meta.len().min(OFFLINE_MP_ZIP_SIZE);
                            let pct = (cur as f64 / OFFLINE_MP_ZIP_SIZE as f64) * 100.0;
                            let mut st = runtime_state_cell().lock().unwrap();
                            st.downloaded_bytes = cur;
                            st.total_bytes = OFFLINE_MP_ZIP_SIZE;
                            st.download_progress_pct = (pct * 10.0).round() / 10.0;
                        }
                        match child.try_wait() {
                            Ok(Some(status)) => {
                                let stderr_txt = fs::read_to_string(&stderr_path)
                                    .unwrap_or_default()
                                    .trim()
                                    .to_string();
                                if status.success() {
                                    curl_ok = true;
                                } else {
                                    let code_str = format!("{:?}", status.code());
                                    last_err = if stderr_txt.is_empty() {
                                        format!("curl 退出码 {code_str}")
                                    } else {
                                        format!("curl 退出码 {code_str}: {stderr_txt}")
                                    };
                                    append_deploy_log(
                                        "WARN",
                                        "Download",
                                        &format!(
                                            "Attempt {} failed (url={url}, proxy={proxy_mode}, {last_err})",
                                            idx + 1
                                        ),
                                    );
                                }
                                break;
                            }
                            Ok(None) => std::thread::sleep(Duration::from_millis(250)),
                            Err(e) => {
                                last_err = format!("监控下载进程失败: {e}");
                                append_deploy_log("ERROR", "Download", &last_err);
                                break;
                            }
                        }
                    },
                    Err(e) => {
                        last_err = format!("启动 curl.exe 失败: {e}");
                        append_deploy_log("ERROR", "Download", &last_err);
                    }
                }
                let _ = fs::remove_file(&stderr_path);

                if curl_ok {
                    // Verify candidate .part BEFORE promoting to canonical zip_path
                    let part_size_ok = fs::metadata(&part_path)
                        .map(|m| m.len() == OFFLINE_MP_ZIP_SIZE)
                        .unwrap_or(false);
                    if !part_size_ok {
                        let actual_len = fs::metadata(&part_path).map(|m| m.len()).unwrap_or(0);
                        last_err = format!(
                            "候选源返回大小异常（{actual_len} / {OFFLINE_MP_ZIP_SIZE} 字节）"
                        );
                        append_deploy_log("WARN", "Download", &last_err);
                        let _ = fs::remove_file(&part_path);
                        continue;
                    }
                    {
                        let mut st = runtime_state_cell().lock().unwrap();
                        st.download_state = "verifying".to_string();
                        st.download_progress_pct = 100.0;
                        st.download_message = "下载完成，正在校验 SHA-256 指纹…".to_string();
                    }
                    match compute_file_sha256_upper(&part_path) {
                        Ok(sha) if sha == OFFLINE_MP_ZIP_SHA256 => {
                            let _ = fs::remove_file(&zip_path);
                            if let Err(e) = fs::rename(&part_path, &zip_path) {
                                last_err = format!("重命名下载缓存失败: {e}");
                                append_deploy_log("ERROR", "Download", &last_err);
                                let _ = fs::remove_file(&part_path);
                                continue;
                            }
                            downloaded_ok = true;
                            append_deploy_log(
                                "INFO",
                                "Download",
                                &format!("Candidate {} verified and promoted to cache zip", idx + 1),
                            );
                            break;
                        }
                        Ok(sha) => {
                            last_err = format!("候选源 SHA-256 不匹配（实际 {sha}）");
                            append_deploy_log("WARN", "Download", &last_err);
                            let _ = fs::remove_file(&part_path);
                        }
                        Err(e) => {
                            last_err = e;
                            append_deploy_log("WARN", "Download", &last_err);
                            let _ = fs::remove_file(&part_path);
                        }
                    }
                } else {
                    let _ = fs::remove_file(&part_path);
                }
            }

            cleanup_candidate_part_files(&data_dir);

            if !downloaded_ok {
                let msg = format!(
                    "下载失败：{last_err}（也可手动下载后使用「导入本地压缩包」）。"
                );
                append_deploy_log("ERROR", "Download", &msg);
                let mut st = runtime_state_cell().lock().unwrap();
                st.download_state = "error".to_string();
                st.download_message = msg;
                return;
            }
        }

        if let Err(err) = verify_extract_and_deploy_zip(&zip_path, true) {
            append_deploy_log("ERROR", "Deploy", &err);
            let mut st = runtime_state_cell().lock().unwrap();
            st.download_state = "error".to_string();
            st.download_message = err;
        }
    });

    Ok(get_offline_mp_status_now("已开始下载离线多人扩展包…"))
}

pub fn start_import_offline_mp_zip(zip_path: PathBuf) -> Result<OfflineMpStatus, String> {
    if !zip_path.is_file() {
        return Err(format!("所选压缩包不存在: {}", zip_path.display()));
    }
    append_deploy_log(
        "INFO",
        "Import",
        &format!("Starting local zip import from {}", zip_path.display()),
    );
    {
        let mut st = runtime_state_cell().lock().unwrap();
        if matches!(
            st.download_state.as_str(),
            "downloading" | "verifying" | "extracting"
        ) {
            return Ok(build_offline_mp_status_locked(&st, "扩展包正在处理中，请稍候。"));
        }
        st.download_state = "verifying".to_string();
        st.download_progress_pct = 100.0;
        st.downloaded_bytes = fs::metadata(&zip_path).map(|m| m.len()).unwrap_or(0);
        st.total_bytes = OFFLINE_MP_ZIP_SIZE;
        st.download_message = "正在校验本地压缩包 SHA-256…".to_string();
    }

    std::thread::spawn(move || {
        // Never delete a user's external local zip on verification mismatch (purge_on_corrupt=false)
        if let Err(err) = verify_extract_and_deploy_zip(&zip_path, false) {
            append_deploy_log("ERROR", "Import", &err);
            let mut st = runtime_state_cell().lock().unwrap();
            st.download_state = "error".to_string();
            st.download_message = err;
        }
    });

    Ok(get_offline_mp_status_now("正在校验并导入本地压缩包…"))
}

pub fn set_offline_mp_ai_mode_now(ai_mode: &str) -> Result<OfflineMpStatus, String> {
    let normalized = match ai_mode {
        "VANILLA_BF1BOT" => "VANILLA_BF1BOT",
        "OFFLINE_AI_READY" => "OFFLINE_AI_READY",
        _ => return Err(format!("不支持的离线 AI 模式: {ai_mode}")),
    };

    if !find_bf1_offline_pids().is_empty() {
        return Err("BF1OFFLINE.exe 正在运行，请先退出游戏再切换 AI 引擎模式。".to_string());
    }

    let mut settings = load_persisted_offline_settings();
    settings.ai_mode = normalized.to_string();
    save_persisted_offline_settings_json(&settings)?;

    let ext_dir = offline_ext_dir();
    if let Some(gdir) = resolve_effective_game_dir() {
        if let Some(sandbox) = resolve_active_vr_sandbox_dir(&gdir) {
            if is_extension_extracted(&ext_dir) {
                deploy_extension_to_sandbox(&ext_dir, &sandbox, normalized)?;
                let _ = write_disk_gameplay_files(&sandbox, &settings);
            }
        }
    }

    let msg = if normalized == "OFFLINE_AI_READY" {
        "已切换为强化双大脑 AI 模式（bf1_ai_brain + bf1_vehicle_brain）。"
    } else {
        "已切换为纯净原版 bf1bot 模式。"
    };
    Ok(get_offline_mp_status_now(msg))
}

pub fn save_offline_mp_settings_now(
    settings: OfflineMpSettings,
    hot_apply: bool,
) -> Result<OfflineMpSaveResult, String> {
    let clean = settings.sanitized();
    save_persisted_offline_settings_json(&clean)?;

    let mut disk_saved = false;
    if let Some(gdir) = resolve_effective_game_dir() {
        if let Some(sandbox) = resolve_active_vr_sandbox_dir(&gdir) {
            write_disk_gameplay_files(&sandbox, &clean)?;
            disk_saved = true;
        }
    }

    let running_pid = find_bf1_offline_pids().into_iter().last();
    let mut hot_applied = false;
    if hot_apply && clean.ai_mode == "OFFLINE_AI_READY" {
        if let Some(pid) = running_pid {
            let ext_dir = offline_ext_dir();
            hot_applied = hot_sync_running_pid(&ext_dir, pid, &clean);
        }
    }

    let needs_restart = running_pid.is_some() && disk_saved;
    let message = if hot_applied {
        "已保存至本地配置，双大脑实时参数已热应用到运行中的战局（Bot 人数/模式等开局项将于下次重启生效）。".to_string()
    } else if running_pid.is_some() {
        "已保存至 config.txt 与 bf1bot_tweaks.ini（开局项将于下次重启生效）。".to_string()
    } else {
        "离线战局参数已保存。".to_string()
    };

    Ok(OfflineMpSaveResult {
        settings: clean,
        hot_applied,
        needs_restart,
        message,
    })
}

pub fn launch_offline_mp_vr_now() -> Result<OfflineMpStatus, String> {
    launch_offline_mp_vr_now_with_progress(None, |_, _| {})
}

pub fn launch_offline_mp_vr_now_with_progress<F>(
    override_game_dir: Option<&Path>,
    mut on_status: F,
) -> Result<OfflineMpStatus, String>
where
    F: FnMut(&str, &str),
{
    if !find_bf1_offline_pids().is_empty() {
        return Ok(get_offline_mp_status_now(
            "检测到 BF1OFFLINE.exe 已在运行中，无需重复启动。",
        ));
    }

    let game_dir = override_game_dir
        .map(|p| p.to_path_buf())
        .or_else(resolve_effective_game_dir)
        .ok_or_else(|| "未检测到《战地风云 1》游戏目录，请先选择游戏目录。".to_string())?;
    let ext_dir = offline_ext_dir();
    let settings = load_persisted_offline_settings();

    on_status("preparing", "正在核验 VR 沙盒与离线多人扩展组件…");
    let sandbox = ensure_vr_sandbox_ready_for_offline(&game_dir)?;
    if is_extension_extracted(&ext_dir) {
        deploy_extension_to_sandbox(&ext_dir, &sandbox, &settings.ai_mode)?;
    }

    // Ensure DX11/Windowed, managed multicore user.cfg, dGPU preference & gameplay disk files are up-to-date
    if let Some(p) = profsave_profile_path() {
        let _ = enforce_profsave_dx11(&p)?;
    }
    let _ = upsert_managed_user_cfg_for_host(&sandbox);
    let _ = register_vr_sandbox_dgpu_preference(&sandbox);
    let _ = write_disk_gameplay_files(&sandbox, &settings);

    // Pre-Launch Guard (0): Remove any 0-byte or whitespace-only license_cache.txt left by an earlier failed launch
    let _ = cleanup_empty_license_cache(&sandbox);
    if !game_dir
        .to_string_lossy()
        .eq_ignore_ascii_case(&sandbox.to_string_lossy())
    {
        let _ = cleanup_empty_license_cache(&game_dir);
    }

    let ea_app_available = discover_ea_app_executables().is_installed()
        || probe_ea_app_readiness().is_ea_desktop_running();

    // Pre-Launch Guard (a): Verify valid license_cache.txt, config.txt credentials, OR available EA App session
    if let Err(cred_err) = check_offline_launch_credentials_with_ea_app(&sandbox, ea_app_available) {
        append_deploy_log("WARN", "PreLaunchGuard", &cred_err);
        return Err(cred_err);
    }

    // Pre-Launch Guard (b): Clean residual EA processes ONLY if TCP port 30721 is occupied BEFORE starting EA App!
    if is_port_30721_occupied() {
        on_status("clearing_409", "检测到 30721 端口被占用，正在清理残留进程…");
        append_deploy_log(
            "WARN",
            "PreLaunch409",
            "TCP port 30721 is occupied before launch; cleaning residual EA processes",
        );
        let _ = cleanup_residual_ea_processes_before_launch();
    }

    // Pre-Launch Guard (c): Auto-start EA App and wait until EADesktop.exe + LSX (3216/3217) + authenticated session are ready!
    // BF1OFFLINE.exe / Core\Activation64.dll / dbdata.dll connects to EADesktop.exe LSX port 3216 to check out the BF1 license
    // whenever EA_email is empty or license_cache.txt is absent.
    let ea_auto_started = if ea_app_available {
        ensure_ea_app_running_and_ready("EA App", &mut on_status)?
    } else {
        append_deploy_log(
            "INFO",
            "EaBoot",
            "EA App not installed; proceeding with local config.txt / license_cache.txt offline credentials",
        );
        false
    };

    // Pre-Launch Guard (d): Ensure HKLM\SOFTWARE\WOW6432Node\Origin\ClientPath == sdiagnhost.exe
    // so Core\Activation64.dll / dbdata.dll does NOT hijack/re-launch BF1OFFLINE.exe through EA App.
    ensure_origin_client_path_bypass()?;

    // Purge stale dead-PID state files before launching BF1OFFLINE.exe
    let _ = purge_stale_pid_state_files(&ext_dir, &[]);

    let launch_dir = if is_reparse_point(&game_dir) {
        game_dir.clone()
    } else {
        sandbox.clone()
    };
    let offline_exe = launch_dir.join("BF1OFFLINE.exe");
    if !offline_exe.is_file() {
        return Err(
            "当前 VR 沙盒中缺少 BF1OFFLINE.exe，请先下载或导入离线多人扩展包。".to_string(),
        );
    }

    // Disarm EA App IGO shared memory AFTER EA App is running & ready and BEFORE spawning BF1OFFLINE.exe!
    let _ = disarm_ea_igo_shared_memory_best_effort();

    on_status(
        "launching_game",
        if ea_auto_started {
            "EA App 已自动就绪，正在启动离线多人 VR（BF1OFFLINE.exe）…"
        } else {
            "正在启动离线多人 VR（BF1OFFLINE.exe）…"
        },
    );

    append_deploy_log(
        "INFO",
        "Launch",
        &format!(
            "Spawning {} (ai_mode={}, ea_auto_started={}, flags=DETACHED_PROCESS|CREATE_NEW_PROCESS_GROUP)",
            offline_exe.display(),
            settings.ai_mode,
            ea_auto_started
        ),
    );
    Command::new(&offline_exe)
        .current_dir(&launch_dir)
        .creation_flags(DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP)
        .spawn()
        .map_err(|e| {
            let msg = format!("启动 BF1OFFLINE.exe 失败: {e}");
            append_deploy_log("ERROR", "Launch", &msg);
            msg
        })?;

    if settings.ai_mode == "OFFLINE_AI_READY" && is_extension_extracted(&ext_dir) {
        let my_gen = {
            let mut st = runtime_state_cell().lock().unwrap();
            st.monitor_gen = st.monitor_gen.wrapping_add(1);
            st.ai_monitor_state = "waiting_process".to_string();
            st.ai_monitor_message = "已启动 BF1OFFLINE.exe，等待游戏主窗口与 bf1bot.dll 加载…".to_string();
            st.ai_hooks_mounted = false;
            st.monitor_gen
        };

        std::thread::spawn(move || {
            let started = Instant::now();
            let max_wait = Duration::from_secs(180);
            let early_crash_grace = Duration::from_secs(EARLY_CRASH_GRACE_SECS);
            let mut last_pid: Option<u32> = None;
            let mut absent_since: Option<Instant> = None;

            loop {
                {
                    let st = runtime_state_cell().lock().unwrap();
                    if st.monitor_gen != my_gen {
                        return;
                    }
                }
                if started.elapsed() >= max_wait {
                    let msg = "等待游戏窗口与 bf1bot.dll 超时（180s），请检查 409 排障。".to_string();
                    append_deploy_log("ERROR", "Monitor", &msg);
                    let mut st = runtime_state_cell().lock().unwrap();
                    if st.monitor_gen == my_gen {
                        st.ai_monitor_state = "error".to_string();
                        st.ai_monitor_message = msg;
                    }
                    return;
                }

                // Always query the latest running BF1OFFLINE.exe PID so EA/LSX respawn ("换壳重启") is tolerated seamlessly!
                let pids = find_bf1_offline_pids();
                if let Some(&pid) = pids.last() {
                    absent_since = None;
                    if last_pid != Some(pid) {
                        last_pid = Some(pid);
                        append_deploy_log(
                            "INFO",
                            "Monitor",
                            &format!("Observed BF1OFFLINE.exe PID={pid}"),
                        );
                        let mut st = runtime_state_cell().lock().unwrap();
                        if st.monitor_gen == my_gen {
                            st.ai_monitor_state = "waiting_module".to_string();
                            st.ai_monitor_message = format!("检测到 BF1OFFLINE.exe (PID={pid})，等待游戏窗口与 bf1bot.dll 就绪…");
                        }
                    }

                    if has_bf1_game_window(pid) && is_module_loaded_in_pid(pid, "bf1bot.dll") {
                        {
                            let mut st = runtime_state_cell().lock().unwrap();
                            if st.monitor_gen != my_gen {
                                return;
                            }
                            st.ai_monitor_state = "injecting".to_string();
                            st.ai_monitor_message = format!("bf1bot.dll 已就绪 (PID={pid})，正在挂载 30 钩双大脑 AI…");
                        }
                        let latest_settings = load_persisted_offline_settings();
                        match inject_and_sync_pid(&ext_dir, pid, &latest_settings) {
                            Ok(ok_msg) => {
                                append_deploy_log("INFO", "Monitor", &ok_msg);
                                let mut st = runtime_state_cell().lock().unwrap();
                                if st.monitor_gen == my_gen {
                                    st.ai_monitor_state = "active".to_string();
                                    st.ai_monitor_message = ok_msg;
                                    st.ai_hooks_mounted = true;
                                }
                            }
                            Err(err_msg) => {
                                append_deploy_log("ERROR", "Monitor", &err_msg);
                                let mut st = runtime_state_cell().lock().unwrap();
                                if st.monitor_gen == my_gen {
                                    st.ai_monitor_state = "error".to_string();
                                    st.ai_monitor_message = err_msg;
                                }
                            }
                        }
                        return;
                    }
                } else {
                    let missing_start = *absent_since.get_or_insert_with(Instant::now);
                    if missing_start.elapsed() >= early_crash_grace {
                        let msg = "检测到 BF1OFFLINE.exe 启动后提前退出或未能拉起（已持续 25 秒无进程），请检查 EA App 登录状态、本地离线账号密码、409 冲突或杀软拦截。".to_string();
                        append_deploy_log("ERROR", "Monitor", &msg);
                        let mut st = runtime_state_cell().lock().unwrap();
                        if st.monitor_gen == my_gen {
                            st.ai_monitor_state = "error".to_string();
                            st.ai_monitor_message = msg;
                        }
                        return;
                    }
                }
                std::thread::sleep(Duration::from_millis(800));
            }
        });

        Ok(get_offline_mp_status_now(if ea_auto_started {
            "已自动拉起 EA App 并启动离线多人 VR（BF1OFFLINE.exe），后台将在游戏就绪后自动挂载 30 钩双大脑 AI。"
        } else {
            "已启动离线多人 VR（BF1OFFLINE.exe），后台将在游戏就绪后自动挂载 30 钩双大脑 AI。"
        }))
    } else {
        Ok(get_offline_mp_status_now(if ea_auto_started {
            "已自动拉起 EA App 并启动离线多人 VR（纯净原版 bf1bot 模式），请佩戴头显等待加载。"
        } else {
            "已启动离线多人 VR（纯净原版 bf1bot 模式），请佩戴头显等待加载。"
        }))
    }
}

fn build_offline_mp_status_locked(
    st: &OfflineMpRuntimeState,
    status_message: &str,
) -> OfflineMpStatus {
    let ext_dir = offline_ext_dir();
    let extension_downloaded = is_extension_extracted(&ext_dir);
    let game_dir = resolve_effective_game_dir();
    let (extension_deployed, ai_mode) = detect_offline_mp_summary(game_dir.as_deref());
    let pids = find_bf1_offline_pids();
    let bf1_offline_pid = pids.last().copied();
    let bf1_offline_running = bf1_offline_pid.is_some();

    let ai_hooks_mounted = if let Some(pid) = bf1_offline_pid {
        st.ai_hooks_mounted
            || ext_dir
                .join("backups")
                .join(format!("brain_state_{pid}.json"))
                .is_file()
    } else {
        false
    };

    let download_state = if st.download_state == "idle" && extension_downloaded && extension_deployed
    {
        "ready".to_string()
    } else {
        st.download_state.clone()
    };

    let ai_monitor_state = if !bf1_offline_running
        && (st.ai_monitor_state == "active" || st.ai_monitor_state == "injecting")
    {
        "idle".to_string()
    } else {
        st.ai_monitor_state.clone()
    };

    OfflineMpStatus {
        extension_downloaded,
        extension_deployed,
        ai_mode,
        download_state,
        download_progress_pct: st.download_progress_pct,
        downloaded_bytes: st.downloaded_bytes,
        total_bytes: st.total_bytes,
        download_message: st.download_message.clone(),
        bf1_offline_running,
        bf1_offline_pid,
        ai_monitor_state,
        ai_monitor_message: st.ai_monitor_message.clone(),
        ai_hooks_mounted,
        status_message: status_message.to_string(),
    }
}

pub fn get_offline_mp_status_now(status_message: &str) -> OfflineMpStatus {
    let st = runtime_state_cell().lock().unwrap();
    build_offline_mp_status_locked(&st, status_message)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::installer::{audit_vanilla_purity, cleanup_offline_mp_residue_preserving_config};
    use std::time::{SystemTime, UNIX_EPOCH};

    fn make_temp_dir(tag: &str) -> PathBuf {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = std::env::temp_dir().join(format!(
            "bf1vr_offline_mp_test_{tag}_{}_{}",
            std::process::id(),
            nanos
        ));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn config_txt_preserves_credentials_across_gameplay_and_empty_password_saves() {
        let dir = make_temp_dir("config_creds");

        // 1. Save initial credentials
        let acct1 = save_offline_account_in_dir(
            &dir,
            &OfflineMpAccountInput {
                ea_email: "pilot@example.com".to_string(),
                ea_password: Some("SuperSecret123!".to_string()),
                player_name: "AcePilot".to_string(),
            },
        )
        .unwrap();
        assert!(acct1.config_exists);
        assert_eq!(acct1.ea_email, "pilot@example.com");
        assert!(acct1.has_password);
        assert_eq!(acct1.password_length, 15);
        assert_eq!(acct1.password_mask, "***************");
        assert_eq!(acct1.player_name, "AcePilot");
        // Verify JSON never leaks plaintext password
        let acct_json = serde_json::to_string(&acct1).unwrap();
        assert!(!acct_json.contains("SuperSecret123!"));

        // 2. Update email & playerName with EMPTY password -> must preserve existing password!
        let acct2 = save_offline_account_in_dir(
            &dir,
            &OfflineMpAccountInput {
                ea_email: "pilot2@example.com".to_string(),
                ea_password: Some(String::new()),
                player_name: "AcePilotVR".to_string(),
            },
        )
        .unwrap();
        assert_eq!(acct2.ea_email, "pilot2@example.com");
        assert!(acct2.has_password);
        assert_eq!(acct2.password_length, 15);
        assert_eq!(acct2.player_name, "AcePilotVR");

        // 3. Write gameplay settings -> credentials must stay 100% intact!
        let range = OfflineMpSettings::preset_range();
        write_disk_gameplay_files(&dir, &range).unwrap();
        let raw_cfg = fs::read_to_string(dir.join("config.txt")).unwrap();
        assert!(raw_cfg.contains("EA_email=pilot2@example.com"));
        assert!(raw_cfg.contains("EA_password=SuperSecret123!"));
        assert!(raw_cfg.contains("Name=AcePilotVR"));
        assert!(raw_cfg.contains("Count=1"));
        assert!(raw_cfg.contains("AimErrorPercent=100"));

        let mut loaded = OfflineMpSettings::preset_battle64();
        overlay_disk_files_into_settings(&dir, &mut loaded);
        assert_eq!(loaded.bot_count, 1);
        assert_eq!(loaded.aim_error_percent, 100);
        assert!(!loaded.auto_board);
        assert!(!loaded.behemoths);

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn tweaks_ini_roundtrip_preserves_comments_and_untouched_sections() {
        let dir = make_temp_dir("tweaks_roundtrip");
        let original = "; comment header\r\n[grenades]\r\nbase_cooldown_pct=40\r\n\r\n[vehicles]\r\nenable_player_seat_priority=1\r\nenable_passenger_approach=1\r\ndriver_retry_ticks=600\r\n\r\n[aircraft]\r\nfixed_aa_pause_ticks=6\r\n\r\n[rules]\r\nprefer_ammo_crate=0\r\nshotgun_reaction_ms=300\r\nsmoke_sight=1\r\nbanned_weapons=U_FlareGun_Flash\r\n\r\n[mortar]\r\nenabled=1\r\npost_shot_ticks=120\r\n";
        fs::write(dir.join("bf1bot_tweaks.ini"), original).unwrap();

        let mut s = OfflineMpSettings::preset_battle64();
        s.enable_player_seat_priority = false;
        s.enable_passenger_approach = false;
        s.fixed_aa_pause_ticks = 12;
        s.mortar_enabled = false;
        s.prefer_ammo_crate = true;
        s.shotgun_reaction_ms = 450;
        s.smoke_sight = false;
        s.banned_weapons = "U_FlareGun_Flash,Tripwire".to_string();

        write_disk_gameplay_files(&dir, &s).unwrap();
        let written = fs::read_to_string(dir.join("bf1bot_tweaks.ini")).unwrap();
        assert!(written.contains("; comment header"));
        assert!(written.contains("base_cooldown_pct=40"));
        assert!(written.contains("driver_retry_ticks=600"));
        assert!(written.contains("post_shot_ticks=120"));

        let mut read_back = OfflineMpSettings::preset_battle64();
        overlay_disk_files_into_settings(&dir, &mut read_back);
        assert!(!read_back.enable_player_seat_priority);
        assert!(!read_back.enable_passenger_approach);
        assert_eq!(read_back.fixed_aa_pause_ticks, 12);
        assert!(!read_back.mortar_enabled);
        assert!(read_back.prefer_ammo_crate);
        assert_eq!(read_back.shotgun_reaction_ms, 450);
        assert!(!read_back.smoke_sight);
        assert_eq!(read_back.banned_weapons, "U_FlareGun_Flash,Tripwire");

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn bitmask_composers_match_dual_brain_contracts() {
        let mut s = OfflineMpSettings::preset_battle64();
        assert_eq!(compose_phase1_mask(&s), 0x3F);
        assert_eq!(compose_phase2_mask(&s), 0x3FFF | (1 << 14));
        assert_eq!(
            compose_vehicle_flags(&s),
            VEH_BASE_CORE
                | VEH_FLAG_TURRET_REALISM
                | VEH_FLAG_PLANE_CAS_BOOST
                | VEH_FLAG_HUMAN_VEH_PRIORITY
                | VEH_FLAG_BEHEMOTH_OVERRIDE
                | VEH_FLAG_BEHEMOTH_ENABLE
        );

        s.allow_incendiary = false;
        s.strong_weapons = false;
        assert_eq!(compose_phase2_mask(&s), 0x3FFF | (1 << 15));

        s.stationary_gate = "no_aa".to_string();
        assert_ne!(compose_vehicle_flags(&s) & VEH_FLAG_DISABLE_STATIONARY_AA, 0);
        assert_eq!(compose_vehicle_flags(&s) & VEH_FLAG_DISABLE_STATIONARY_ALL, 0);

        s.stationary_gate = "none".to_string();
        assert_eq!(compose_vehicle_flags(&s) & VEH_FLAG_DISABLE_STATIONARY_AA, 0);
        assert_ne!(compose_vehicle_flags(&s) & VEH_FLAG_DISABLE_STATIONARY_ALL, 0);

        s.behemoth_ai_mode = "passthrough".to_string();
        assert_eq!(
            compose_vehicle_flags(&s) & (VEH_FLAG_BEHEMOTH_OVERRIDE | VEH_FLAG_BEHEMOTH_ENABLE),
            0
        );
    }

    #[test]
    fn diag_409_whitelist_and_license_cache_backup_clear() {
        assert!(is_whitelisted_409_process_name("EADesktop.exe"));
        assert!(is_whitelisted_409_process_name("bf1offline.exe"));
        assert!(!is_whitelisted_409_process_name("explorer.exe"));
        assert!(!is_whitelisted_409_process_name("steam.exe"));

        let dir = make_temp_dir("409_cache");
        fs::write(dir.join("license_cache.txt"), b"TOKEN_DATA").unwrap();
        let rep = diagnose_409_in_dir(Some(&dir));
        assert!(rep.license_cache_exists);
        assert_eq!(rep.license_cache_bytes, 10);

        assert!(backup_and_clear_license_cache(&dir).unwrap());
        assert!(!dir.join("license_cache.txt").exists());
        assert_eq!(
            fs::read(dir.join("_bf1_ai_online_backup").join("license_cache.bak")).unwrap(),
            b"TOKEN_DATA"
        );

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn zero_residue_offline_mp_cleanup_restores_dbdata_and_protects_config() {
        let dir = make_temp_dir("offline_cleanup");
        let backup_cfg = dir.join("safe_external_config_backup.txt");
        let game = dir.join("Battlefield 1");
        fs::create_dir_all(game.join("_bf1_ai_online_backup")).unwrap();
        fs::write(game.join("bf1.exe"), b"VANILLA").unwrap();
        fs::write(game.join("dbdata.dll"), b"MODIFIED_DBDATA").unwrap();
        fs::write(
            game.join("_bf1_ai_online_backup").join("dbdata.dll"),
            b"ORIGINAL_DBDATA",
        )
        .unwrap();
        fs::write(game.join("config.txt"), b"[EA]\nEA_email=a@b.c\n").unwrap();
        for f in [
            "BF1OFFLINE.exe",
            "bf1bot.dll",
            "dinput8.dll",
            "2042LSX.dll",
            "navigation.bf1pack",
            "bf1bot_tweaks.ini",
            "bf1bot_patches.txt",
            "license_cache.txt",
        ] {
            fs::write(game.join(f), b"ARTIFACT").unwrap();
        }

        cleanup_offline_mp_residue_preserving_config(&game, Some(&backup_cfg)).unwrap();

        assert_eq!(fs::read(game.join("dbdata.dll")).unwrap(), b"ORIGINAL_DBDATA");
        assert!(backup_cfg.is_file());
        assert!(fs::read_to_string(&backup_cfg).unwrap().contains("EA_email=a@b.c"));
        assert!(audit_vanilla_purity(&game).unwrap().is_empty());

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn pure_rust_zip_extract_auto_flattens_wrapper_and_blocks_zip_slip() {
        use zip::write::SimpleFileOptions;
        let dir = make_temp_dir("zip_extract");
        let zip_path = dir.join("wrapped.zip");
        let out_dir = dir.join("out");

        {
            let file = File::create(&zip_path).unwrap();
            let mut writer = zip::ZipWriter::new(file);
            let opts = SimpleFileOptions::default();
            for rel in REQUIRED_EXTRACTED_FILES {
                writer
                    .start_file(format!("BF1BotAI-Full-v1.0.0/{rel}"), opts)
                    .unwrap();
                writer.write_all(format!("CONTENT:{rel}").as_bytes()).unwrap();
            }
            // Malicious zip-slip entry must be skipped safely
            writer
                .start_file("BF1BotAI-Full-v1.0.0/../../evil_escape.txt", opts)
                .unwrap();
            writer.write_all(b"ESCAPE").unwrap();
            writer.finish().unwrap();
        }

        extract_zip_archive(&zip_path, &out_dir).unwrap();
        assert!(missing_extracted_extension_files(&out_dir).is_empty());
        assert!(is_extension_extracted(&out_dir));
        assert!(!dir.join("evil_escape.txt").exists());
        assert_eq!(
            fs::read_to_string(out_dir.join("BF1BotLauncher.exe")).unwrap(),
            "CONTENT:BF1BotLauncher.exe"
        );

        // Simulate Windows Defender quarantining dinput8.dll -> exact missing filename reported!
        fs::remove_file(
            out_dir
                .join("release_assets")
                .join("third_party_3.6.14")
                .join("dinput8.dll"),
        )
        .unwrap();
        let missing = missing_extracted_extension_files(&out_dir);
        assert_eq!(missing, vec!["release_assets/third_party_3.6.14/dinput8.dll"]);

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn copy_if_needed_repairs_same_size_mismatched_file_and_backs_up_dbdata() {
        let dir = make_temp_dir("hash_copy");
        let ext_dir = dir.join("ext");
        let sandbox = dir.join("sandbox");
        fs::create_dir_all(&sandbox).unwrap();

        for rel in REQUIRED_EXTRACTED_FILES {
            let p = ext_dir.join(rel.replace('/', "\\"));
            if let Some(parent) = p.parent() {
                fs::create_dir_all(parent).unwrap();
            }
            let payload = if rel.ends_with("dbdata.dll") {
                b"OFFLINE_DBDATA_BYTES".to_vec()
            } else if rel.ends_with("BF1OFFLINE.exe") {
                b"OFFLINE_EXE_BYTES_01".to_vec()
            } else {
                b"ASSET_OK".to_vec()
            };
            fs::write(&p, payload).unwrap();
        }

        // Pre-populate sandbox with SAME-SIZE mismatched BF1OFFLINE.exe and original dbdata.dll
        fs::write(sandbox.join("BF1OFFLINE.exe"), b"VANILLA_EXE_BYTES_99").unwrap();
        fs::write(sandbox.join("dbdata.dll"), b"ORIG_ONLINE_DBDATA!!").unwrap();

        deploy_extension_to_sandbox(&ext_dir, &sandbox, "OFFLINE_AI_READY").unwrap();

        // Same-size BF1OFFLINE.exe must have been overwritten with the genuine offline bytes!
        assert_eq!(
            fs::read(sandbox.join("BF1OFFLINE.exe")).unwrap(),
            b"OFFLINE_EXE_BYTES_01"
        );
        // Original dbdata.dll must be backed up before overwrite!
        assert_eq!(
            fs::read(sandbox.join("_bf1_ai_online_backup").join("dbdata.dll")).unwrap(),
            b"ORIG_ONLINE_DBDATA!!"
        );
        assert_eq!(
            fs::read(sandbox.join("dbdata.dll")).unwrap(),
            b"OFFLINE_DBDATA_BYTES"
        );

        // Second copy_if_needed on identical file is a fast no-op returning Ok(false)
        assert!(!copy_if_needed(
            &ext_dir.join("release_assets").join("offline_base").join("BF1OFFLINE.exe"),
            &sandbox.join("BF1OFFLINE.exe")
        )
        .unwrap());

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn purges_stale_dead_pid_state_files_and_preserves_live_pid() {
        let dir = make_temp_dir("stale_pids");
        let backups = dir.join("backups");
        fs::create_dir_all(&backups).unwrap();

        fs::write(backups.join("brain_state_1111.json"), b"{}").unwrap();
        fs::write(backups.join("vehicle_state_1111.json"), b"{}").unwrap();
        fs::write(backups.join("loader_state_2222.json.tmp"), b"{}").unwrap();
        fs::write(backups.join("brain_state_9999.json"), b"{}").unwrap();
        fs::write(backups.join("unrelated.txt"), b"keep").unwrap();

        let removed = purge_stale_pid_state_files(&dir, &[9999]);
        assert_eq!(removed, 3);
        assert!(!backups.join("brain_state_1111.json").exists());
        assert!(!backups.join("vehicle_state_1111.json").exists());
        assert!(!backups.join("loader_state_2222.json.tmp").exists());
        assert!(backups.join("brain_state_9999.json").is_file());
        assert!(backups.join("unrelated.txt").is_file());

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn prelaunch_credentials_guard_and_deploy_log_redaction() {
        let dir = make_temp_dir("prelaunch_guard");
        // Empty sandbox -> blocked with missing-both message!
        let err_empty = check_offline_launch_credentials(&dir).unwrap_err();
        assert!(err_empty.contains("尚未配置离线登录凭证"));

        // Save account validation rejects empty email and missing initial password!
        let err_no_email = save_offline_account_in_dir(
            &dir,
            &OfflineMpAccountInput {
                ea_email: "   ".to_string(),
                ea_password: Some("Secret123!".to_string()),
                player_name: "Pilot".to_string(),
            },
        )
        .unwrap_err();
        assert!(err_no_email.contains("请填写 EA 账号邮箱"));

        let err_no_pw = save_offline_account_in_dir(
            &dir,
            &OfflineMpAccountInput {
                ea_email: "pilot@example.com".to_string(),
                ea_password: None,
                player_name: "Pilot".to_string(),
            },
        )
        .unwrap_err();
        assert!(err_no_pw.contains("请填写 EA 账号密码"));

        // Email without password -> blocked with exact missing-password message!
        fs::write(dir.join("config.txt"), "[EA]\nEA_email=a@b.com\nEA_password=\n").unwrap();
        let err_missing_pw = check_offline_launch_credentials(&dir).unwrap_err();
        assert!(err_missing_pw.contains("尚未保存「EA 账号密码」"));

        // Password without email -> blocked with exact missing-email message!
        fs::write(dir.join("config.txt"), "[EA]\nEA_email=\nEA_password=OnlyPw!\n").unwrap();
        let err_missing_email = check_offline_launch_credentials(&dir).unwrap_err();
        assert!(err_missing_email.contains("已保存密码，但「EA 账号邮箱」为空"));

        // Non-empty BF1Offline.db with password (or email) present -> allowed!
        fs::write(dir.join("BF1Offline.db"), b"SQLITE_DATA").unwrap();
        assert!(check_offline_launch_credentials(&dir).is_ok());

        // Non-empty BF1Offline.db with NEITHER email nor password -> still blocked!
        fs::remove_file(dir.join("config.txt")).unwrap();
        assert!(check_offline_launch_credentials(&dir).is_err());
        fs::remove_file(dir.join("BF1Offline.db")).unwrap();

        // Non-empty license_cache.txt -> allowed!
        fs::write(dir.join("license_cache.txt"), b"CACHED_TOKEN").unwrap();
        assert!(check_offline_launch_credentials(&dir).is_ok());

        // Remove license_cache.txt, add valid email + password -> allowed!
        fs::remove_file(dir.join("license_cache.txt")).unwrap();
        fs::write(
            dir.join("config.txt"),
            "[EA]\nEA_email=pilot@example.com\nEA_password=MyRealPass!\n",
        )
        .unwrap();
        assert!(check_offline_launch_credentials(&dir).is_ok());

        // Verify deploy logger redacts email local-part and EA_password plaintext
        let log_file = dir.join("offline_mp_deploy.log");
        append_deploy_log_to_path(
            &log_file,
            "INFO",
            "Test",
            "Saved email=secret.user@example.com EA_password=NeverLeakThis99",
        );
        let logged = fs::read_to_string(&log_file).unwrap();
        assert!(!logged.contains("secret.user"));
        assert!(!logged.contains("NeverLeakThis99"));
        assert!(logged.contains("<EMAIL>@example.com"));
        assert!(logged.contains("EA_password=<REDACTED>"));

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn origin_client_path_bypass_helper_and_reg_zero_residue_parity() {
        assert!(is_origin_client_path_bypassed(Some(
            r"C:\Windows\System32\sdiagnhost.exe"
        )));
        assert!(is_origin_client_path_bypassed(Some(
            r#" "c:\windows\system32\SDIAGNHOST.EXE" "#
        )));
        assert!(!is_origin_client_path_bypassed(Some(
            r"C:\Program Files\Electronic Arts\EA Desktop\EA Desktop\EADesktop.exe"
        )));
        assert!(!is_origin_client_path_bypassed(None));
        assert!(!is_origin_client_path_bypassed(Some("")));

        // Backup helper saves original EA path once and never overwrites with sdiagnhost.exe
        let dir = make_temp_dir("origin_bak");
        let bak_file = dir.join("origin_client_path_backup.txt");
        backup_origin_client_path_if_needed(&bak_file, Some(ORIGIN_BYPASS_CLIENT_PATH));
        assert!(!bak_file.exists());

        let orig_ea = r"C:\Program Files\Electronic Arts\EA Desktop\EA Desktop\EADesktop.exe";
        backup_origin_client_path_if_needed(&bak_file, Some(orig_ea));
        assert_eq!(fs::read_to_string(&bak_file).unwrap().trim(), orig_ea);

        backup_origin_client_path_if_needed(&bak_file, Some(r"D:\Other\Origin.exe"));
        assert_eq!(fs::read_to_string(&bak_file).unwrap().trim(), orig_ea);

        // Verify _FUCK_EA_App.reg is deployed in OFFLINE_BASE_FILES AND stripped by Zero-Residue cleanup/purity audit
        assert!(OFFLINE_BASE_FILES.contains(&"_FUCK_EA_App.reg"));
        let game = dir.join("Battlefield 1");
        fs::create_dir_all(&game).unwrap();
        fs::write(game.join("bf1.exe"), b"VANILLA").unwrap();
        fs::write(game.join("_FUCK_EA_App.reg"), b"REGEDIT4").unwrap();
        assert!(!audit_vanilla_purity(&game).unwrap().is_empty());
        cleanup_offline_mp_residue_preserving_config(&game, None).unwrap();
        assert!(!game.join("_FUCK_EA_App.reg").exists());
        assert!(audit_vanilla_purity(&game).unwrap().is_empty());

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn cleans_zero_byte_and_whitespace_license_cache_and_allows_ea_app_session_mode() {
        let dir = make_temp_dir("empty_license_cache");

        // 1. 0-byte license_cache.txt is removed automatically
        let cache = dir.join("license_cache.txt");
        fs::write(&cache, b"").unwrap();
        assert!(cleanup_empty_license_cache(&dir));
        assert!(!cache.exists());

        // 2. Whitespace-only license_cache.txt is also removed automatically
        fs::write(&cache, b"   \r\n\t  ").unwrap();
        assert!(cleanup_empty_license_cache(&dir));
        assert!(!cache.exists());

        // 3. Non-empty valid license_cache.txt is preserved untouched!
        fs::write(&cache, b"VALID_EA_LICENSE_TOKEN_XYZ").unwrap();
        assert!(!cleanup_empty_license_cache(&dir));
        assert_eq!(fs::read(&cache).unwrap(), b"VALID_EA_LICENSE_TOKEN_XYZ");
        fs::remove_file(&cache).unwrap();

        // 4. Empty config.txt + no license_cache.txt:
        //    - Blocked when EA App is NOT available
        //    - Allowed when EA App IS available (EA App session mode over LSX 3216)
        fs::write(dir.join("config.txt"), "[EA]\nEA_email=\nEA_password=\n").unwrap();
        assert!(check_offline_launch_credentials_with_ea_app(&dir, false).is_err());
        assert!(check_offline_launch_credentials_with_ea_app(&dir, true).is_ok());

        // 5. Whitespace-only license_cache.txt does NOT count as valid credentials when EA App is absent
        fs::write(&cache, b"  \r\n ").unwrap();
        assert!(check_offline_launch_credentials_with_ea_app(&dir, false).is_err());

        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn resolves_origin_client_path_restore_target_from_backup_or_discovered_desktop() {
        let dir = make_temp_dir("origin_restore_target");
        let bak_file = dir.join("origin_client_path_backup.txt");
        let desktop_fallback =
            PathBuf::from(r"C:\Program Files\Electronic Arts\EA Desktop\EA Desktop\EADesktop.exe");

        // 1. No backup file -> falls back to discovered EADesktop.exe
        assert_eq!(
            resolve_origin_client_path_restore_target(&bak_file, Some(&desktop_fallback)),
            Some(desktop_fallback.to_string_lossy().to_string())
        );

        // 2. Backup file polluted with sdiagnhost.exe -> ignored, falls back to EADesktop.exe
        fs::write(&bak_file, format!("{ORIGIN_BYPASS_CLIENT_PATH}\n")).unwrap();
        assert_eq!(
            resolve_origin_client_path_restore_target(&bak_file, Some(&desktop_fallback)),
            Some(desktop_fallback.to_string_lossy().to_string())
        );

        // 3. Valid backed-up original EA path -> preferred over fallback
        let backed_up = r"D:\EA\EADesktop.exe";
        fs::write(&bak_file, format!("{backed_up}\n")).unwrap();
        assert_eq!(
            resolve_origin_client_path_restore_target(&bak_file, Some(&desktop_fallback)),
            Some(backed_up.to_string())
        );

        // 4. Neither valid backup nor discovered desktop -> None
        fs::write(&bak_file, format!("{ORIGIN_BYPASS_CLIENT_PATH}\n")).unwrap();
        assert_eq!(resolve_origin_client_path_restore_target(&bak_file, None), None);

        let _ = fs::remove_dir_all(&dir);
    }
}
