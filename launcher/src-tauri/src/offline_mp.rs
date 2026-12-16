use crate::config::launcher_data_dir;
use crate::detector::{
    detect_install_mode, discover_payload_paths, find_bf1_offline_pids, find_running_pids_by_names,
    is_reparse_point, profsave_profile_path, resolve_active_vr_sandbox_dir,
    resolve_effective_game_dir,
};
use crate::installer::{
    compute_file_sha256_upper, disarm_ea_igo_shared_memory_best_effort, enforce_profsave_dx11,
    install_vr_mode_for_dir, remount_existing_vr_sandbox, upsert_managed_user_cfg_for_host,
};
use serde::{Deserialize, Serialize};
use std::fs;
use std::net::{SocketAddr, TcpStream};
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::{Mutex, OnceLock};
use std::time::{Duration, Instant};
use windows::core::BOOL;
use windows::Win32::Foundation::{CloseHandle, HWND, LPARAM};
use windows::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, Module32FirstW, Module32NextW, MODULEENTRY32W, TH32CS_SNAPMODULE,
    TH32CS_SNAPMODULE32,
};
use windows::Win32::System::Threading::{OpenProcess, TerminateProcess, PROCESS_TERMINATE};
use windows::Win32::UI::WindowsAndMessaging::{
    EnumWindows, GetWindowTextW, GetWindowThreadProcessId, IsWindowVisible,
};
use winreg::enums::{HKEY_CURRENT_USER, KEY_READ};
use winreg::RegKey;

const CREATE_NO_WINDOW: u32 = 0x0800_0000;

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
pub const RESIDUAL_409_WHITELIST: &[&str] = &[
    "eadesktop.exe",
    "eabackgroundservice.exe",
    "origin.exe",
    "originwebhelperservice.exe",
    "bf1offline.exe",
];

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

pub fn is_extension_extracted(ext_dir: &Path) -> bool {
    ext_dir.join("BF1BotLauncher.exe").is_file()
        && ext_dir
            .join("release_assets")
            .join("offline_base")
            .join("BF1OFFLINE.exe")
            .is_file()
        && ext_dir
            .join("release_assets")
            .join("offline_base")
            .join("bf1bot.dll")
            .is_file()
        && ext_dir
            .join("release_assets")
            .join("third_party_3.6.14")
            .join("dinput8.dll")
            .is_file()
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

pub fn read_offline_account_in_dir(dir: &Path) -> OfflineMpAccount {
    let cfg_path = dir.join("config.txt");
    let mut ea_email = String::new();
    let mut raw_password = String::new();
    let mut player_name = String::new();
    let config_exists = cfg_path.is_file();

    if let Ok(raw) = fs::read_to_string(&cfg_path) {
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

pub fn save_offline_account_in_dir(
    dir: &Path,
    input: &OfflineMpAccountInput,
) -> Result<OfflineMpAccount, String> {
    fs::create_dir_all(dir).map_err(|e| format!("无法访问离线配置目录: {e}"))?;
    let cfg_path = dir.join("config.txt");
    let existing = fs::read_to_string(&cfg_path).ok();

    let mut updates: Vec<(&str, &str, String)> = vec![
        ("EA", "EA_email", input.ea_email.trim().to_string()),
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
    fs::write(&cfg_path, content).map_err(|e| format!("写入 config.txt 失败: {e}"))?;

    // Maintain a private backup copy in launcher data dir
    let _ = fs::copy(
        &cfg_path,
        launcher_data_dir().join("offline_mp_config_backup.txt"),
    );

    Ok(read_offline_account_in_dir(dir))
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

    let has_conflict = !residual_processes.is_empty() || port30721_occupied;
    let summary = if has_conflict {
        let mut parts = Vec::new();
        if !residual_processes.is_empty() {
            parts.push(format!("发现 {} 个残留 EA/离线进程", residual_processes.len()));
        }
        if port30721_occupied {
            parts.push(format!("端口 {LSX_PORT} 被占用"));
        }
        if license_cache_exists {
            parts.push("存在 license_cache.txt".to_string());
        }
        format!("检测到潜在 409 冲突：{}。", parts.join("，"))
    } else if license_cache_exists {
        "进程与 30721 端口正常（存在 license_cache.txt，若登录报 409 可点击一键修复清理）。".to_string()
    } else {
        "未发现 409 冲突项，环境正常。".to_string()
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

    std::thread::sleep(Duration::from_millis(350));
    let mut report = diagnose_409_in_dir(sandbox_dir);
    if !report.has_conflict {
        report.summary = "409 冲突修复完成（已清理白名单残留进程并备份重置 license_cache.txt）。".to_string();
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
        .map_err(|e| format!("调用内置模块 {module_name} 失败: {e}"))?;
    let code = output.status.code().unwrap_or(-1);
    let mut combined = String::from_utf8_lossy(&output.stdout).to_string();
    let err = String::from_utf8_lossy(&output.stderr);
    if !err.trim().is_empty() {
        if !combined.is_empty() {
            combined.push('\n');
        }
        combined.push_str(&err);
    }
    Ok((code, combined))
}

pub fn inject_and_sync_pid(
    ext_dir: &Path,
    pid: u32,
    settings: &OfflineMpSettings,
) -> Result<String, String> {
    let s = settings.sanitized();
    let pid_str = pid.to_string();
    let p1_mask = format!("0x{:02X}", compose_phase1_mask(&s));
    let p2_mask = format!("0x{:04X}", compose_phase2_mask(&s));
    let veh_flags = format!("0x{:X}", compose_vehicle_flags(&s));
    let perf_arg = if s.perf_silent_log { "on" } else { "off" };

    // 1. Base chassis modules (5, idempotent)
    for m in LIGHT_BASE_MODULES {
        let _ = run_bundled_worker_module(
            ext_dir,
            "bf1_loader",
            &["--pid".into(), pid_str.clone(), "apply".into(), (*m).into()],
        );
    }

    // 2. Micro-patches (5, idempotent)
    for p in MICRO_PATCHES {
        let _ = run_bundled_worker_module(
            ext_dir,
            "patch_tool",
            &["apply".into(), (*p).into(), "--pid".into(), pid_str.clone()],
        );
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
            return Err(format!("挂载步兵大脑失败: {}", out.trim()));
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
        let _ = run_bundled_worker_module(ext_dir, "brain_loader", &args);
    }

    // 4. Vehicle brain (bf1_vehicle_brain)
    let veh_state = ext_dir.join("backups").join(format!("vehicle_state_{pid}.json"));
    if s.vehicle_brain_enabled {
        if !veh_state.is_file() {
            let _ = run_bundled_worker_module(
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
            );
        } else {
            let _ = run_bundled_worker_module(
                ext_dir,
                "vehicle_loader",
                &["enable".into(), "--pid".into(), pid_str.clone(), "1".into()],
            );
            let _ = run_bundled_worker_module(
                ext_dir,
                "vehicle_loader",
                &["flags".into(), "--pid".into(), pid_str.clone(), veh_flags.clone()],
            );
        }
        let _ = run_bundled_worker_module(
            ext_dir,
            "vehicle_loader",
            &["tank-mode".into(), "--pid".into(), pid_str.clone(), s.tank_mode.to_string()],
        );
        let _ = run_bundled_worker_module(
            ext_dir,
            "vehicle_loader",
            &[
                "human-grace".into(),
                "--pid".into(),
                pid_str.clone(),
                s.human_veh_grace_sec.to_string(),
            ],
        );
        let _ = run_bundled_worker_module(
            ext_dir,
            "vehicle_loader",
            &[
                "behemoth".into(),
                "--pid".into(),
                pid_str.clone(),
                s.behemoth_ai_mode.clone(),
            ],
        );
    } else if veh_state.is_file() {
        let _ = run_bundled_worker_module(
            ext_dir,
            "vehicle_loader",
            &["enable".into(), "--pid".into(), pid_str.clone(), "0".into()],
        );
    }

    // 5. Optional bot identity sync
    let _ = run_bundled_worker_module(
        ext_dir,
        "bot_identity",
        &["--pid".into(), pid_str, "apply-if-needed".into()],
    );

    Ok("双大脑 30 钩已自动挂载并同步全部战术参数。".to_string())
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

fn copy_if_needed(src: &Path, dst: &Path) -> Result<(), String> {
    let src_len = fs::metadata(src)
        .map_err(|e| format!("读取源文件失败 {}: {e}", src.display()))?
        .len();
    if let Ok(dst_meta) = fs::metadata(dst) {
        if dst_meta.is_file() && dst_meta.len() == src_len {
            return Ok(());
        }
    }
    fs::copy(src, dst).map_err(|e| {
        format!(
            "复制文件失败 ({} -> {}): {e}",
            src.display(),
            dst.display()
        )
    })?;
    Ok(())
}

pub fn deploy_extension_to_sandbox(
    ext_dir: &Path,
    sandbox_dir: &Path,
    ai_mode: &str,
) -> Result<(), String> {
    if !is_extension_extracted(ext_dir) {
        return Err("离线扩展包尚未解压完整，请先下载或导入 BF1BotAI-Full-v1.0.0.zip。".to_string());
    }
    fs::create_dir_all(sandbox_dir)
        .map_err(|e| format!("无法访问 VR 沙盒目录 {}: {e}", sandbox_dir.display()))?;

    let base_src = ext_dir.join("release_assets").join("offline_base");
    let tp_src = ext_dir.join("release_assets").join("third_party_3.6.14");

    // 1. Copy core offline base files (skip unchanged large navigation.bf1pack / BF1OFFLINE.exe)
    for name in OFFLINE_BASE_FILES {
        let src = base_src.join(name);
        if src.is_file() {
            copy_if_needed(&src, &sandbox_dir.join(name))?;
        }
    }

    // 2. Restore backed-up config.txt if absent in sandbox
    let dst_cfg = sandbox_dir.join("config.txt");
    if !dst_cfg.is_file() {
        let bak_cfg = launcher_data_dir().join("offline_mp_config_backup.txt");
        if bak_cfg.is_file() {
            let _ = fs::copy(&bak_cfg, &dst_cfg);
        }
    }

    // 3. Apply Enhanced AI vs Pure Vanilla bf1bot file set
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
    Ok(())
}

fn ensure_vr_sandbox_ready_for_offline(game_dir: &Path) -> Result<PathBuf, String> {
    let mode = detect_install_mode(game_dir);
    let profsave = profsave_profile_path();
    if mode == "Uninstalled" {
        if let Some(payload) = discover_payload_paths() {
            let _ = install_vr_mode_for_dir(game_dir, &payload, profsave.as_deref())?;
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

    resolve_active_vr_sandbox_dir(game_dir)
        .ok_or_else(|| "无法定位 VR 沙盒目录，请先在「启动」页安装 VR 模式。".to_string())
}

fn extract_zip_archive(zip_path: &Path, dest_dir: &Path) -> Result<(), String> {
    fs::create_dir_all(dest_dir)
        .map_err(|e| format!("无法创建扩展包解压目录 {}: {e}", dest_dir.display()))?;

    let output = Command::new("tar.exe")
        .args([
            "-xf",
            &zip_path.to_string_lossy(),
            "-C",
            &dest_dir.to_string_lossy(),
        ])
        .creation_flags(CREATE_NO_WINDOW)
        .output()
        .map_err(|e| format!("调用 tar.exe 解压扩展包失败: {e}"))?;

    if !output.status.success() {
        let stderr = String::from_utf8_lossy(&output.stderr);
        return Err(format!("解压扩展包失败: {}", stderr.trim()));
    }
    Ok(())
}

fn verify_extract_and_deploy_zip(zip_path: &Path) -> Result<(), String> {
    {
        let mut st = runtime_state_cell().lock().unwrap();
        st.download_state = "verifying".to_string();
        st.download_progress_pct = 100.0;
        st.download_message = "正在校验扩展包 SHA-256 指纹…".to_string();
    }

    let meta = fs::metadata(zip_path)
        .map_err(|e| format!("无法读取压缩包 {}: {e}", zip_path.display()))?;
    if meta.len() != OFFLINE_MP_ZIP_SIZE {
        return Err(format!(
            "压缩包大小不匹配（当前 {} 字节，预期 {} 字节）。",
            meta.len(),
            OFFLINE_MP_ZIP_SIZE
        ));
    }
    let sha = compute_file_sha256_upper(zip_path)?;
    if sha != OFFLINE_MP_ZIP_SHA256 {
        return Err(format!("压缩包 SHA-256 校验失败（实际 {sha}）。"));
    }

    {
        let mut st = runtime_state_cell().lock().unwrap();
        st.download_state = "extracting".to_string();
        st.download_message = "校验通过，正在解压并部署离线多人组件…".to_string();
    }

    let ext_dir = offline_ext_dir();
    extract_zip_archive(zip_path, &ext_dir)?;
    if !is_extension_extracted(&ext_dir) {
        return Err("压缩包解压完成但缺少核心组件，请确认导入的是 BF1BotAI-Full-v1.0.0.zip。".to_string());
    }

    let settings = load_persisted_offline_settings();
    if let Some(gdir) = resolve_effective_game_dir() {
        if let Ok(sandbox) = ensure_vr_sandbox_ready_for_offline(&gdir) {
            deploy_extension_to_sandbox(&ext_dir, &sandbox, &settings.ai_mode)?;
            let _ = write_disk_gameplay_files(&sandbox, &settings);
        }
    }

    {
        let mut st = runtime_state_cell().lock().unwrap();
        st.download_state = "ready".to_string();
        st.download_progress_pct = 100.0;
        st.downloaded_bytes = OFFLINE_MP_ZIP_SIZE;
        st.total_bytes = OFFLINE_MP_ZIP_SIZE;
        st.download_message = "离线多人扩展包已校验并部署就绪。".to_string();
    }
    Ok(())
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

    std::thread::spawn(move || {
        let zip_path = offline_zip_cache_path();
        if let Some(parent) = zip_path.parent() {
            let _ = fs::create_dir_all(parent);
        }

        // Reuse already-verified cached archive if present
        let mut already_valid = false;
        if let Ok(meta) = fs::metadata(&zip_path) {
            if meta.len() == OFFLINE_MP_ZIP_SIZE {
                if let Ok(sha) = compute_file_sha256_upper(&zip_path) {
                    if sha == OFFLINE_MP_ZIP_SHA256 {
                        already_valid = true;
                    }
                }
            }
        }

        if !already_valid {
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
                {
                    let mut st = runtime_state_cell().lock().unwrap();
                    st.download_state = "downloading".to_string();
                    st.download_message = if idx == 0 {
                        "正在下载 BF1BotAI-Full-v1.0.0.zip (约 868 MB)…".to_string()
                    } else {
                        format!("正在切换备用源重试下载 ({}/{})…", idx + 1, candidates.len())
                    };
                }

                let mut cmd = Command::new("curl.exe");
                cmd.args([
                    "-fL",
                    "--retry",
                    "2",
                    "--connect-timeout",
                    "20",
                    "-C",
                    "-",
                    "-o",
                    &zip_path.to_string_lossy(),
                ]);
                if let Some(proxy_url) = px {
                    cmd.args(["-x", proxy_url]);
                }
                cmd.arg(url);
                cmd.creation_flags(CREATE_NO_WINDOW);

                match cmd.spawn() {
                    Ok(mut child) => loop {
                        if let Ok(meta) = fs::metadata(&zip_path) {
                            let cur = meta.len().min(OFFLINE_MP_ZIP_SIZE);
                            let pct = (cur as f64 / OFFLINE_MP_ZIP_SIZE as f64) * 100.0;
                            let mut st = runtime_state_cell().lock().unwrap();
                            st.downloaded_bytes = cur;
                            st.total_bytes = OFFLINE_MP_ZIP_SIZE;
                            st.download_progress_pct = (pct * 10.0).round() / 10.0;
                        }
                        match child.try_wait() {
                            Ok(Some(status)) => {
                                if status.success() {
                                    downloaded_ok = true;
                                } else {
                                    last_err = format!("curl 退出码 {:?}", status.code());
                                }
                                break;
                            }
                            Ok(None) => std::thread::sleep(Duration::from_millis(250)),
                            Err(e) => {
                                last_err = format!("监控下载进程失败: {e}");
                                break;
                            }
                        }
                    },
                    Err(e) => {
                        last_err = format!("启动 curl.exe 失败: {e}");
                    }
                }

                if downloaded_ok {
                    break;
                }
            }

            if !downloaded_ok {
                let mut st = runtime_state_cell().lock().unwrap();
                st.download_state = "error".to_string();
                st.download_message = format!("下载失败：{last_err}（也可手动下载后使用「导入本地压缩包」）。");
                return;
            }
        }

        if let Err(err) = verify_extract_and_deploy_zip(&zip_path) {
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
        if let Err(err) = verify_extract_and_deploy_zip(&zip_path) {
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
    if !find_bf1_offline_pids().is_empty() {
        return Ok(get_offline_mp_status_now(
            "检测到 BF1OFFLINE.exe 已在运行中，无需重复启动。",
        ));
    }

    let game_dir = resolve_effective_game_dir()
        .ok_or_else(|| "未检测到《战地风云 1》游戏目录，请先选择游戏目录。".to_string())?;
    let ext_dir = offline_ext_dir();
    let settings = load_persisted_offline_settings();

    let sandbox = ensure_vr_sandbox_ready_for_offline(&game_dir)?;
    if is_extension_extracted(&ext_dir) {
        deploy_extension_to_sandbox(&ext_dir, &sandbox, &settings.ai_mode)?;
    }

    // Ensure DX11, managed multicore user.cfg & gameplay disk files are up-to-date before launch
    if let Some(p) = profsave_profile_path() {
        let _ = enforce_profsave_dx11(&p)?;
    }
    let _ = upsert_managed_user_cfg_for_host(&sandbox);
    let _ = write_disk_gameplay_files(&sandbox, &settings);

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

    let _ = disarm_ea_igo_shared_memory_best_effort();

    Command::new(&offline_exe)
        .current_dir(&launch_dir)
        .spawn()
        .map_err(|e| format!("启动 BF1OFFLINE.exe 失败: {e}"))?;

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
            let mut last_pid: Option<u32> = None;

            loop {
                {
                    let st = runtime_state_cell().lock().unwrap();
                    if st.monitor_gen != my_gen {
                        return;
                    }
                }
                if started.elapsed() >= max_wait {
                    let mut st = runtime_state_cell().lock().unwrap();
                    if st.monitor_gen == my_gen {
                        st.ai_monitor_state = "error".to_string();
                        st.ai_monitor_message = "等待游戏窗口与 bf1bot.dll 超时（180s），请检查 409 排障。".to_string();
                    }
                    return;
                }

                // Always query the latest running BF1OFFLINE.exe PID so EA/LSX respawn ("换壳重启") is tolerated seamlessly!
                let pids = find_bf1_offline_pids();
                if let Some(&pid) = pids.last() {
                    if last_pid != Some(pid) {
                        last_pid = Some(pid);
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
                                let mut st = runtime_state_cell().lock().unwrap();
                                if st.monitor_gen == my_gen {
                                    st.ai_monitor_state = "active".to_string();
                                    st.ai_monitor_message = ok_msg;
                                    st.ai_hooks_mounted = true;
                                }
                            }
                            Err(err_msg) => {
                                let mut st = runtime_state_cell().lock().unwrap();
                                if st.monitor_gen == my_gen {
                                    st.ai_monitor_state = "error".to_string();
                                    st.ai_monitor_message = err_msg;
                                }
                            }
                        }
                        return;
                    }
                }
                std::thread::sleep(Duration::from_millis(800));
            }
        });

        Ok(get_offline_mp_status_now(
            "已启动离线多人 VR（BF1OFFLINE.exe），后台将在游戏就绪后自动挂载 30 钩双大脑 AI。",
        ))
    } else {
        Ok(get_offline_mp_status_now(
            "已启动离线多人 VR（纯净原版 bf1bot 模式），请佩戴头显等待加载。",
        ))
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
}
