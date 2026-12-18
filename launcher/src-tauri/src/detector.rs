use crate::config::{launcher_data_dir, load_launcher_settings, load_vr_config_from_path};
use crate::installer::{
    compute_file_fingerprint, compute_frostbite_safe_worker_count, detect_host_cpu_core_counts,
    profsave_vr_backup_path, USER_GPU_PREFERENCES_SUBKEY,
};
use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};
use std::os::windows::fs::MetadataExt;
use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};
use windows::core::{GUID, HRESULT};
use windows::Win32::Foundation::CloseHandle;
use windows::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W, TH32CS_SNAPPROCESS,
};
use winreg::enums::{
    HKEY_CLASSES_ROOT, HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE, KEY_READ, KEY_WOW64_32KEY,
    KEY_WOW64_64KEY,
};
use winreg::RegKey;

pub const LAUNCHER_VERSION: &str = "0.0.4-beta2";
pub const LEGACY_BF1_EXE_SIZE: u64 = 208_568_744;
pub const LEGACY_BF1_EXE_SHA256: &str =
    "85AB9372867DA52E0E490E315499A2B06281CB0A9B524C50CAE0BA41D59139AA";
pub const BF1_STEAM_APP_ID: &str = "1238840";

const FILE_ATTRIBUTE_REPARSE_POINT: u32 = 0x0000_0400;

pub const BLOCKING_PROCESS_NAMES: &[&str] = &[
    "bf1.exe",
    "bf1offline.exe",
    "bf1trial.exe",
    "eaanticheat.gameservicelauncher.exe",
    "eaanticheat.installer.exe",
];

pub const VR_RUNTIME_PROCESS_NAMES: &[&str] = &[
    "vrserver.exe",
    "vrcompositor.exe",
    "virtualdesktop.streamer.exe",
    "oculusdash.exe",
    "ovrserver_x64.exe",
    "pico connect.exe",
    "picoconnect.exe",
    "streamingassistant.exe",
];

pub const CONFLICT_OVERLAY_PROCESS_NAMES: &[&str] = &[
    "losslessscaling.exe",
    "rtss.exe",
    "msiafterburner.exe",
];

#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct GpuAdapterInfo {
    pub name: String,
    pub vendor_id: u32,
    pub dedicated_vram_mb: u64,
    pub dedicated_vram_gb: f64,
    pub is_integrated_likely: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct ProfSaveVrHealth {
    pub exists: bool,
    pub dx11_ready: bool,
    pub windowed_ready: bool,
    pub vsync_off: bool,
    pub hdr_off: bool,
    pub vr_ready: bool,
    pub backup_exists: bool,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DoctorHint {
    pub severity: String,
    pub title: String,
    pub detail: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct EnvironmentDoctorReport {
    pub gpu_name: String,
    pub gpu_vram_mb: u64,
    pub gpu_vram_gb: f64,
    pub gpu_adapters: Vec<GpuAdapterInfo>,
    pub is_dual_gpu_optimus: bool,
    pub dgpu_preference_bound: bool,
    pub recommended_resolution_scale: f64,
    pub cpu_physical_cores: u32,
    pub cpu_p_cores: u32,
    pub cpu_e_cores: u32,
    pub cpu_logical_threads: u32,
    pub cpu_is_hybrid: bool,
    pub frostbite_worker_count: u32,
    pub active_openxr_runtime: String,
    pub openxr_ready: bool,
    pub configured_openxr_runtime: String,
    pub profsave_exists: bool,
    pub profsave_dx11_ready: bool,
    pub profsave_windowed_ready: bool,
    pub profsave_vsync_off: bool,
    pub profsave_hdr_off: bool,
    pub profsave_vr_ready: bool,
    pub profsave_backup_exists: bool,
    pub running_vr_processes: Vec<String>,
    pub running_conflict_processes: Vec<String>,
    pub frame_gen_warning_detected: bool,
    pub overall_status: String,
    pub hints: Vec<DoctorHint>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct DiagnosticBundleResult {
    pub saved_path: String,
    pub file_size_bytes: u64,
    pub summary: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct LauncherState {
    pub launcher_version: String,
    pub game_dir: String,
    pub platform: String,
    pub install_mode: String,
    pub dx11_ready: bool,
    pub openxr_runtime: String,
    pub openxr_ready: bool,
    pub payload_ready: bool,
    pub game_running: bool,
    pub status_message: String,
    pub offline_mp_installed: bool,
    pub offline_mp_ai_mode: String,
    pub offline_mp_running: bool,
}

#[derive(Debug, Clone)]
pub struct PayloadPaths {
    pub mod_dir: PathBuf,
    pub mod_dxgi: PathBuf,
    pub mod_ini: Option<PathBuf>,
    pub runtime_dir: PathBuf,
    pub runtime_bf1_exe: PathBuf,
}

pub fn strip_verbatim_prefix(path: &Path) -> PathBuf {
    let s = path.to_string_lossy();
    if let Some(rest) = s.strip_prefix(r"\\?\UNC\") {
        return PathBuf::from(format!(r"\\{rest}"));
    }
    if let Some(rest) = s.strip_prefix(r"\\?\") {
        return PathBuf::from(rest);
    }
    path.to_path_buf()
}

pub fn normalize_game_dir(raw: &Path) -> PathBuf {
    let cleaned_str = raw
        .to_string_lossy()
        .trim()
        .trim_matches('"')
        .replace('/', "\\");
    let trimmed = cleaned_str.trim_end_matches('\\');
    let p = strip_verbatim_prefix(Path::new(trimmed));
    if let (Some(parent), Some(name)) = (p.parent(), p.file_name().and_then(|n| n.to_str())) {
        let lower = name.to_ascii_lowercase();
        if lower == "battlefield 1_vanilla" || lower == "battlefield 1_vr" {
            return parent.join("Battlefield 1");
        }
    }
    p
}

pub fn sibling_vanilla_dir(game_dir: &Path) -> Option<PathBuf> {
    let parent = game_dir.parent()?;
    let name = game_dir.file_name()?.to_str()?;
    Some(parent.join(format!("{name}_Vanilla")))
}

pub fn sibling_vr_dir(game_dir: &Path) -> Option<PathBuf> {
    let parent = game_dir.parent()?;
    let name = game_dir.file_name()?.to_str()?;
    Some(parent.join(format!("{name}_VR")))
}

pub fn is_reparse_point(path: &Path) -> bool {
    match fs::symlink_metadata(path) {
        Ok(meta) => (meta.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT) != 0,
        Err(_) => false,
    }
}

pub fn resolve_junction_target(path: &Path) -> Option<PathBuf> {
    if !is_reparse_point(path) {
        return None;
    }
    fs::canonicalize(path).ok().map(|p| strip_verbatim_prefix(&p))
}

pub fn has_bf1_executable(dir: &Path) -> bool {
    dir.join("bf1.exe").is_file() || dir.join("BF1OFFLINE.exe").is_file()
}

pub fn is_legacy_vr_dir(dir: &Path) -> bool {
    if !dir.join("dxgi.dll").is_file() {
        return false;
    }
    if dir.join("EAAntiCheat.GameServiceLauncher.exe").exists() {
        return false;
    }
    if dir.join("BF1OFFLINE.exe").is_file() {
        return true;
    }
    match fs::metadata(dir.join("bf1.exe")) {
        Ok(meta) => meta.is_file() && meta.len() == LEGACY_BF1_EXE_SIZE,
        Err(_) => false,
    }
}

pub fn is_valid_bf1_dir_or_sandbox(game_dir: &Path) -> bool {
    if game_dir.as_os_str().is_empty() {
        return false;
    }
    if has_bf1_executable(game_dir) {
        return true;
    }
    if let Some(vanilla) = sibling_vanilla_dir(game_dir) {
        if has_bf1_executable(&vanilla) {
            return true;
        }
    }
    if let Some(vr) = sibling_vr_dir(game_dir) {
        if has_bf1_executable(&vr) {
            return true;
        }
    }
    false
}

pub fn detect_platform(game_dir: &Path) -> String {
    if game_dir.as_os_str().is_empty() || !is_valid_bf1_dir_or_sandbox(game_dir) {
        return "Unknown".to_string();
    }
    let lower = game_dir.to_string_lossy().to_ascii_lowercase();
    if lower.contains("steamapps") {
        return "Steam".to_string();
    }
    if let Some(steamapps_dir) = game_dir.parent().and_then(|p| p.parent()) {
        let manifest = steamapps_dir.join(format!("appmanifest_{BF1_STEAM_APP_ID}.acf"));
        if manifest.is_file() {
            return "Steam".to_string();
        }
    }
    "EA App".to_string()
}

pub fn detect_install_mode(game_dir: &Path) -> String {
    if game_dir.as_os_str().is_empty() {
        return "Uninstalled".to_string();
    }
    let vanilla_exists = sibling_vanilla_dir(game_dir)
        .map(|v| v.is_dir() && !is_reparse_point(&v) && v.join("bf1.exe").is_file())
        .unwrap_or(false);

    if is_reparse_point(game_dir) {
        if let Some(target) = resolve_junction_target(game_dir) {
            if is_legacy_vr_dir(&target) && vanilla_exists {
                return "VRReady".to_string();
            }
        }
    }

    // Standalone legacy VR or BF1OFFLINE.exe sandbox directory selected directly (no EAAC)
    if game_dir.is_dir() && !is_reparse_point(game_dir) && is_legacy_vr_dir(game_dir) {
        return "VRReady".to_string();
    }

    let normal_game_present =
        (game_dir.is_dir() && !is_reparse_point(game_dir) && has_bf1_executable(game_dir))
            || vanilla_exists;

    if normal_game_present {
        if let Some(vr_dir) = sibling_vr_dir(game_dir) {
            if vr_dir.is_dir() && is_legacy_vr_dir(&vr_dir) {
                return "VanillaOnline".to_string();
            }
        }
    }

    "Uninstalled".to_string()
}

pub fn parse_steam_library_folders_vdf(content: &str) -> Vec<PathBuf> {
    let mut results = Vec::new();
    let mut seen = HashSet::new();

    for raw_line in content.lines() {
        let trimmed = raw_line.trim();
        if trimmed.is_empty() || trimmed.starts_with("//") {
            continue;
        }
        let tokens = extract_quoted_tokens(trimmed);
        if tokens.len() < 2 {
            continue;
        }
        let key = tokens[0].trim();
        let val = tokens[1].trim();
        let is_path_entry =
            key.eq_ignore_ascii_case("path") || (!key.is_empty() && key.chars().all(|c| c.is_ascii_digit()));
        if !is_path_entry || val.is_empty() {
            continue;
        }
        let unescaped = val.replace('/', r"\");
        // Only treat values that look like a Windows drive or UNC path as library folders
        let looks_like_path =
            (unescaped.len() >= 2 && unescaped.as_bytes()[1] == b':') || unescaped.starts_with(r"\\");
        if !looks_like_path {
            continue;
        }
        let normalized = unescaped.trim_end_matches('\\').to_string();
        let dedup_key = normalized.to_ascii_lowercase();
        if seen.insert(dedup_key) {
            results.push(PathBuf::from(normalized));
        }
    }

    results
}

fn extract_quoted_tokens(line: &str) -> Vec<String> {
    let mut tokens = Vec::new();
    let mut chars = line.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '"' {
            let mut buf = String::new();
            while let Some(ch) = chars.next() {
                if ch == '\\' {
                    if let Some(&next_ch) = chars.peek() {
                        if next_ch == '\\' {
                            chars.next();
                            buf.push('\\');
                            continue;
                        }
                        if next_ch == '"' {
                            chars.next();
                            buf.push('"');
                            continue;
                        }
                    }
                    buf.push('\\');
                } else if ch == '"' {
                    break;
                } else {
                    buf.push(ch);
                }
            }
            tokens.push(buf);
        }
    }
    tokens
}

fn read_registry_string(root: winreg::HKEY, subkey: &str, value_name: &str) -> Option<String> {
    for flags in [KEY_READ | KEY_WOW64_64KEY, KEY_READ | KEY_WOW64_32KEY] {
        if let Ok(key) = RegKey::predef(root).open_subkey_with_flags(subkey, flags) {
            if let Ok(val) = key.get_value::<String, _>(value_name) {
                let trimmed = val.trim().trim_matches('"').to_string();
                if !trimmed.is_empty() {
                    return Some(trimmed);
                }
            }
        }
    }
    None
}

fn discover_steam_roots() -> Vec<PathBuf> {
    let mut roots = Vec::new();
    let mut seen = HashSet::new();
    let candidates = [
        read_registry_string(HKEY_CURRENT_USER, r"Software\Valve\Steam", "SteamPath"),
        read_registry_string(HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"),
        read_registry_string(HKEY_LOCAL_MACHINE, r"SOFTWARE\Valve\Steam", "InstallPath"),
    ];
    for opt in candidates.into_iter().flatten() {
        let p = normalize_game_dir(Path::new(&opt));
        if p.is_dir() && seen.insert(p.to_string_lossy().to_ascii_lowercase()) {
            roots.push(p);
        }
    }
    roots
}

pub fn detect_steam_bf1_dirs() -> Vec<PathBuf> {
    let mut found = Vec::new();
    let mut seen = HashSet::new();

    for steam_root in discover_steam_roots() {
        let mut libs = vec![steam_root.clone()];
        let vdf_path = steam_root.join("steamapps").join("libraryfolders.vdf");
        if let Ok(vdf) = fs::read_to_string(&vdf_path) {
            for lib in parse_steam_library_folders_vdf(&vdf) {
                if !libs.iter().any(|existing| {
                    existing
                        .to_string_lossy()
                        .eq_ignore_ascii_case(&lib.to_string_lossy())
                }) {
                    libs.push(lib);
                }
            }
        }

        for lib in libs {
            let steamapps = lib.join("steamapps");
            let manifest = steamapps.join(format!("appmanifest_{BF1_STEAM_APP_ID}.acf"));
            let common_bf1 = steamapps.join("common").join("Battlefield 1");
            let common_vanilla = steamapps.join("common").join("Battlefield 1_Vanilla");
            if manifest.is_file() || common_bf1.is_dir() || common_vanilla.is_dir() {
                let normalized = normalize_game_dir(&common_bf1);
                if is_valid_bf1_dir_or_sandbox(&normalized)
                    && seen.insert(normalized.to_string_lossy().to_ascii_lowercase())
                {
                    found.push(normalized);
                }
            }
        }
    }

    found
}

pub fn detect_ea_app_bf1_dirs() -> Vec<PathBuf> {
    let mut found = Vec::new();
    let mut seen = HashSet::new();

    let reg_candidates = [
        read_registry_string(HKEY_LOCAL_MACHINE, r"SOFTWARE\EA Games\Battlefield 1", "Install Dir"),
        read_registry_string(
            HKEY_LOCAL_MACHINE,
            r"SOFTWARE\WOW6432Node\EA Games\Battlefield 1",
            "Install Dir",
        ),
        read_registry_string(
            HKEY_LOCAL_MACHINE,
            r"SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\{335B50BC-6130-4BAF-9A6A-F1561270587B}",
            "InstallLocation",
        ),
    ];

    for raw in reg_candidates.into_iter().flatten() {
        let norm = normalize_game_dir(Path::new(&raw));
        if is_valid_bf1_dir_or_sandbox(&norm)
            && seen.insert(norm.to_string_lossy().to_ascii_lowercase())
        {
            found.push(norm);
        }
    }

    // Fallback scan of standard EA App / Origin install directories on mounted local drives
    for drive in b'C'..=b'Z' {
        let root = format!("{}:\\", drive as char);
        if !Path::new(&root).exists() {
            continue;
        }
        for rel in [
            r"Program Files\EA Games\Battlefield 1",
            r"EA Games\Battlefield 1",
            r"Program Files (x86)\Origin Games\Battlefield 1",
            r"Origin Games\Battlefield 1",
        ] {
            let candidate = normalize_game_dir(&PathBuf::from(&root).join(rel));
            if is_valid_bf1_dir_or_sandbox(&candidate)
                && seen.insert(candidate.to_string_lossy().to_ascii_lowercase())
            {
                found.push(candidate);
            }
        }
    }

    found
}

pub fn auto_detect_game_dir() -> Option<PathBuf> {
    if let Some(first_steam) = detect_steam_bf1_dirs().into_iter().next() {
        return Some(first_steam);
    }
    detect_ea_app_bf1_dirs().into_iter().next()
}

pub fn resolve_effective_game_dir() -> Option<PathBuf> {
    let settings = load_launcher_settings();
    if let Some(saved) = settings.game_dir {
        let trimmed = saved.trim();
        if !trimmed.is_empty() {
            let norm = normalize_game_dir(Path::new(trimmed));
            if is_valid_bf1_dir_or_sandbox(&norm) {
                return Some(norm);
            }
        }
    }
    auto_detect_game_dir()
}

pub fn profsave_profile_path() -> Option<PathBuf> {
    let user_profile = std::env::var("USERPROFILE").ok()?;
    let trimmed = user_profile.trim();
    if trimmed.is_empty() {
        return None;
    }
    Some(
        PathBuf::from(trimmed)
            .join("Documents")
            .join("Battlefield 1")
            .join("settings")
            .join("PROFSAVE_profile"),
    )
}

pub fn is_dx11_ready_in_content(content: &str) -> bool {
    for raw_line in content.lines() {
        let trimmed = raw_line.trim();
        let mut parts = trimmed.split_whitespace();
        if let (Some(key), Some(val)) = (parts.next(), parts.next()) {
            if key.eq_ignore_ascii_case("GstRender.Dx12Enabled") {
                if let Ok(num) = val.parse::<i32>() {
                    return num == 0;
                }
            }
        }
    }
    true
}

pub fn check_dx11_ready() -> bool {
    let Some(path) = profsave_profile_path() else {
        return true;
    };
    match fs::read_to_string(&path) {
        Ok(content) => is_dx11_ready_in_content(&content),
        Err(_) => true,
    }
}

pub fn classify_openxr_runtime_path(runtime_path: &str) -> String {
    let lower = runtime_path.to_ascii_lowercase();
    if lower.contains("steamxr") || lower.contains("steamvr") {
        "SteamVR".to_string()
    } else if lower.contains("pico") {
        "PICO Connect".to_string()
    } else if lower.contains("virtualdesktop") || lower.contains("vdxr") {
        "Virtual Desktop".to_string()
    } else if lower.contains("oculus") || lower.contains("meta") {
        "Meta Quest Link".to_string()
    } else if lower.contains("mixedreality") || lower.contains("wmr") {
        "Windows Mixed Reality".to_string()
    } else {
        Path::new(runtime_path)
            .file_stem()
            .and_then(|s| s.to_str())
            .filter(|s| !s.is_empty())
            .unwrap_or("OpenXR")
            .to_string()
    }
}

pub fn detect_openxr_runtime_detail() -> (String, Option<String>, bool) {
    if let Some(active) = read_registry_string(
        HKEY_LOCAL_MACHINE,
        r"SOFTWARE\Khronos\OpenXR\1",
        "ActiveRuntime",
    ) {
        if Path::new(&active).is_file() {
            return (classify_openxr_runtime_path(&active), Some(active), true);
        }
    }

    for steam_root in discover_steam_roots() {
        let mut libs = vec![steam_root.clone()];
        let vdf_path = steam_root.join("steamapps").join("libraryfolders.vdf");
        if let Ok(vdf) = fs::read_to_string(&vdf_path) {
            libs.extend(parse_steam_library_folders_vdf(&vdf));
        }
        for lib in libs {
            let steamxr = lib
                .join("steamapps")
                .join("common")
                .join("SteamVR")
                .join("steamxr_win64.json");
            if steamxr.is_file() {
                return (
                    "SteamVR".to_string(),
                    Some(steamxr.to_string_lossy().to_string()),
                    true,
                );
            }
        }
    }

    ("未检测到".to_string(), None, false)
}

pub fn detect_openxr_runtime() -> (String, bool) {
    let (name, _, ready) = detect_openxr_runtime_detail();
    (name, ready)
}

pub fn discover_payload_paths() -> Option<PayloadPaths> {
    let exe_path = std::env::current_exe().ok()?;
    let exe_dir = exe_path.parent()?;
    discover_payload_paths_in(exe_dir)
}

pub fn discover_payload_paths_in(base_dir: &Path) -> Option<PayloadPaths> {
    let mod_dir = base_dir.join("mod");
    let mod_dxgi = mod_dir.join("dxgi.dll");
    let runtime_dir = base_dir.join("runtime");
    let runtime_bf1_exe = runtime_dir.join("bf1.exe");

    if !mod_dxgi.is_file() || !runtime_bf1_exe.is_file() {
        return None;
    }

    let mod_ini_candidate = mod_dir.join("bf1vr.ini");
    let mod_ini = if mod_ini_candidate.is_file() {
        Some(mod_ini_candidate)
    } else {
        None
    };

    Some(PayloadPaths {
        mod_dir,
        mod_dxgi,
        mod_ini,
        runtime_dir,
        runtime_bf1_exe,
    })
}

pub fn is_standalone_vr_or_offline_sandbox(dir: &Path) -> bool {
    dir.is_dir()
        && !is_reparse_point(dir)
        && !dir.join("EAAntiCheat.GameServiceLauncher.exe").exists()
        && (is_legacy_vr_dir(dir)
            || dir.join("BF1OFFLINE.exe").is_file()
            || dir.join("dxgi.dll").is_file())
}

pub fn resolve_active_vr_sandbox_dir(game_dir: &Path) -> Option<PathBuf> {
    // 1. Active NTFS Junction always resolves to its real VR sandbox target
    if let Some(target) = resolve_junction_target(game_dir) {
        if target.is_dir() {
            return Some(target);
        }
    }
    // 2. If game_dir itself is a standalone EAAC-free VR/offline sandbox, prefer it over any stray unmounted _VR sibling
    if is_standalone_vr_or_offline_sandbox(game_dir) {
        return Some(game_dir.to_path_buf());
    }
    // 3. Otherwise (e.g. VanillaOnline with EAAC), resolve to sibling Battlefield 1_VR if present
    if let Some(vr_dir) = sibling_vr_dir(game_dir) {
        if vr_dir.is_dir() {
            return Some(vr_dir);
        }
    }
    None
}

pub const EA_DESKTOP_LSX_PORTS: &[u16] = &[3216, 3217];

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct EaAppExecutables {
    pub launcher_exe: Option<PathBuf>,
    pub desktop_exe: Option<PathBuf>,
}

impl EaAppExecutables {
    pub fn preferred_launch_exe(&self) -> Option<&PathBuf> {
        self.launcher_exe.as_ref().or(self.desktop_exe.as_ref())
    }

    pub fn fallback_desktop_exe(&self) -> Option<&PathBuf> {
        let desktop = self.desktop_exe.as_ref()?;
        if let Some(pref) = self.preferred_launch_exe() {
            if pref
                .to_string_lossy()
                .eq_ignore_ascii_case(&desktop.to_string_lossy())
            {
                return None;
            }
        }
        Some(desktop)
    }

    pub fn is_installed(&self) -> bool {
        self.preferred_launch_exe().is_some()
    }
}

#[derive(Debug, Clone, Copy, Default, PartialEq, Eq)]
pub enum EaSessionAuthState {
    #[default]
    Unknown,
    AwaitingAuth,
    Authenticated,
}

#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct EaAppReadinessSnapshot {
    pub ea_desktop_pids: Vec<u32>,
    pub ea_launcher_running: bool,
    pub ea_launch_helper_running: bool,
    pub ea_cef_running: bool,
    pub lsx_port_ready: bool,
    pub any_ea_desktop_listener_ready: bool,
    pub session_auth_state: EaSessionAuthState,
}

impl EaAppReadinessSnapshot {
    pub fn is_ea_desktop_running(&self) -> bool {
        !self.ea_desktop_pids.is_empty()
    }

    pub fn is_any_ea_bootstrapper_running(&self) -> bool {
        self.ea_launcher_running || self.ea_launch_helper_running
    }
}

pub fn parse_command_executable_path(cmd: &str) -> Option<PathBuf> {
    let trimmed = cmd.trim();
    if trimmed.is_empty() {
        return None;
    }
    if let Some(rest) = trimmed.strip_prefix('"') {
        let end = rest.find('"')?;
        let candidate = rest[..end].trim();
        if !candidate.is_empty() {
            return Some(PathBuf::from(candidate));
        }
        return None;
    }
    let lower = trimmed.to_ascii_lowercase();
    if let Some(exe_idx) = lower.find(".exe") {
        let end = exe_idx + 4;
        let candidate = trimmed[..end].trim();
        if !candidate.is_empty() {
            return Some(PathBuf::from(candidate));
        }
    }
    let first = trimmed.split_whitespace().next()?.trim();
    if first.is_empty() {
        None
    } else {
        Some(PathBuf::from(first))
    }
}

pub fn is_valid_ea_app_executable_candidate(path: &Path) -> bool {
    let Some(name) = path.file_name().and_then(|n| n.to_str()) else {
        return false;
    };
    let lower = name.to_ascii_lowercase();
    if lower == "sdiagnhost.exe" || !lower.ends_with(".exe") {
        return false;
    }
    true
}

fn record_ea_candidate_path(result: &mut EaAppExecutables, candidate: &Path) {
    if !is_valid_ea_app_executable_candidate(candidate) || !candidate.is_file() {
        return;
    }
    let clean = strip_verbatim_prefix(candidate);
    let lower_name = clean
        .file_name()
        .and_then(|n| n.to_str())
        .unwrap_or("")
        .to_ascii_lowercase();

    if lower_name == "ealauncher.exe" && result.launcher_exe.is_none() {
        result.launcher_exe = Some(clean.clone());
    } else if lower_name == "eadesktop.exe" && result.desktop_exe.is_none() {
        result.desktop_exe = Some(clean.clone());
    }

    if let Some(parent) = clean.parent() {
        record_ea_candidate_dir(result, parent);
    }
}

fn record_ea_candidate_dir(result: &mut EaAppExecutables, dir: &Path) {
    if !dir.is_dir() {
        return;
    }
    for sub in [dir.to_path_buf(), dir.join("EA Desktop")] {
        if result.launcher_exe.is_none() {
            let p = sub.join("EALauncher.exe");
            if p.is_file() {
                result.launcher_exe = Some(strip_verbatim_prefix(&p));
            }
        }
        if result.desktop_exe.is_none() {
            let p = sub.join("EADesktop.exe");
            if p.is_file() {
                result.desktop_exe = Some(strip_verbatim_prefix(&p));
            }
        }
    }
}

pub fn discover_ea_app_executables() -> EaAppExecutables {
    let mut found = EaAppExecutables::default();

    // 1. Official EA Desktop registry keys (64-bit & WOW6432Node)
    for subkey in [
        r"SOFTWARE\Electronic Arts\EA Desktop",
        r"SOFTWARE\WOW6432Node\Electronic Arts\EA Desktop",
    ] {
        for value_name in [
            "LauncherAppPath",
            "DesktopAppPath",
            "ClientPath",
            "EaConnectLink2EAAppPath",
            "EaSteam2EAAppPath",
        ] {
            if let Some(raw) = read_registry_string(HKEY_LOCAL_MACHINE, subkey, value_name) {
                record_ea_candidate_path(&mut found, Path::new(&raw));
            }
        }
        if let Some(loc) = read_registry_string(HKEY_LOCAL_MACHINE, subkey, "InstallLocation") {
            record_ea_candidate_dir(&mut found, Path::new(&loc));
        }
        if found.launcher_exe.is_some() && found.desktop_exe.is_some() {
            return found;
        }
    }

    // 2. Protocol handler commands (origin2:// and link2ea://)
    for (root, subkey) in [
        (HKEY_CLASSES_ROOT, r"origin2\shell\open\command"),
        (HKEY_CLASSES_ROOT, r"link2ea\shell\open\command"),
        (HKEY_LOCAL_MACHINE, r"SOFTWARE\Classes\origin2\shell\open\command"),
        (HKEY_LOCAL_MACHINE, r"SOFTWARE\Classes\link2ea\shell\open\command"),
    ] {
        if let Some(cmd) = read_registry_string(root, subkey, "") {
            if let Some(exe) = parse_command_executable_path(&cmd) {
                record_ea_candidate_path(&mut found, &exe);
            }
        }
        if found.launcher_exe.is_some() && found.desktop_exe.is_some() {
            return found;
        }
    }

    // 3. Preserved Origin ClientPath backup (from Offline MP bypass, ignoring sdiagnhost.exe)
    let backup_path = launcher_data_dir().join("origin_client_path_backup.txt");
    if let Ok(raw) = fs::read_to_string(&backup_path) {
        let trimmed = raw.trim().trim_matches('"');
        if !trimmed.is_empty() {
            record_ea_candidate_path(&mut found, Path::new(trimmed));
        }
    }
    if found.launcher_exe.is_some() && found.desktop_exe.is_some() {
        return found;
    }

    // 4. Standard Windows installation paths
    let mut std_roots: Vec<PathBuf> = Vec::new();
    for env_key in ["ProgramFiles", "ProgramFiles(x86)", "LOCALAPPDATA"] {
        if let Ok(val) = std::env::var(env_key) {
            let trimmed = val.trim();
            if !trimmed.is_empty() {
                std_roots.push(PathBuf::from(trimmed));
            }
        }
    }
    std_roots.push(PathBuf::from(r"C:\Program Files"));
    for root in std_roots {
        record_ea_candidate_dir(
            &mut found,
            &root.join("Electronic Arts").join("EA Desktop"),
        );
        if found.launcher_exe.is_some() && found.desktop_exe.is_some() {
            break;
        }
    }

    found
}

/// Parses a Windows `MIB_TCPTABLE_OWNER_PID` byte buffer returned by `GetExtendedTcpTable`
/// into `(local_port, owning_pid)` tuples.
pub fn parse_extended_tcp_table_v4_listeners(buf: &[u8]) -> Vec<(u16, u32)> {
    const ROW_SIZE: usize = 24; // 6 x DWORD (MIB_TCPROW_OWNER_PID)
    if buf.len() < 4 {
        return Vec::new();
    }
    let num_entries = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
    let max_rows = (buf.len() - 4) / ROW_SIZE;
    let count = num_entries.min(max_rows);
    let mut out = Vec::with_capacity(count);
    for i in 0..count {
        let base = 4 + i * ROW_SIZE;
        let local_port_raw = u32::from_ne_bytes([
            buf[base + 8],
            buf[base + 9],
            buf[base + 10],
            buf[base + 11],
        ]);
        let owning_pid = u32::from_ne_bytes([
            buf[base + 20],
            buf[base + 21],
            buf[base + 22],
            buf[base + 23],
        ]);
        let port = u16::from_be((local_port_raw & 0xFFFF) as u16);
        out.push((port, owning_pid));
    }
    out
}

/// Parses a Windows `MIB_TCP6TABLE_OWNER_PID` byte buffer returned by `GetExtendedTcpTable(AF_INET6)`
/// into `(local_port, owning_pid)` tuples.
pub fn parse_extended_tcp_table_v6_listeners(buf: &[u8]) -> Vec<(u16, u32)> {
    // MIB_TCP6ROW_OWNER_PID:
    //   ucLocalAddr[16]  (0..16)
    //   dwLocalScopeId   (16..20)
    //   dwLocalPort      (20..24, network byte order in low 16 bits)
    //   ucRemoteAddr[16] (24..40)
    //   dwRemoteScopeId  (40..44)
    //   dwRemotePort     (44..48)
    //   dwState          (48..52)
    //   dwOwningPid      (52..56)
    const ROW_SIZE: usize = 56;
    if buf.len() < 4 {
        return Vec::new();
    }
    let num_entries = u32::from_ne_bytes([buf[0], buf[1], buf[2], buf[3]]) as usize;
    let max_rows = (buf.len() - 4) / ROW_SIZE;
    let count = num_entries.min(max_rows);
    let mut out = Vec::with_capacity(count);
    for i in 0..count {
        let base = 4 + i * ROW_SIZE;
        let local_port_raw = u32::from_ne_bytes([
            buf[base + 20],
            buf[base + 21],
            buf[base + 22],
            buf[base + 23],
        ]);
        let owning_pid = u32::from_ne_bytes([
            buf[base + 52],
            buf[base + 53],
            buf[base + 54],
            buf[base + 55],
        ]);
        let port = u16::from_be((local_port_raw & 0xFFFF) as u16);
        out.push((port, owning_pid));
    }
    out
}

fn query_extended_tcp_table_raw(af: u32) -> Option<Vec<u8>> {
    const TCP_TABLE_OWNER_PID_LISTENER: u32 = 3;
    const ERROR_INSUFFICIENT_BUFFER: u32 = 122;
    const NO_ERROR: u32 = 0;

    #[link(name = "iphlpapi")]
    extern "system" {
        fn GetExtendedTcpTable(
            p_tcp_table: *mut u8,
            pdw_size: *mut u32,
            b_order: i32,
            ul_af: u32,
            table_class: u32,
            reserved: u32,
        ) -> u32;
    }

    let mut size: u32 = 0;
    unsafe {
        let rc = GetExtendedTcpTable(
            core::ptr::null_mut(),
            &mut size,
            0,
            af,
            TCP_TABLE_OWNER_PID_LISTENER,
            0,
        );
        if rc != ERROR_INSUFFICIENT_BUFFER || size < 4 || size > 16 * 1024 * 1024 {
            return None;
        }
        // Allocate slightly larger buffer in case new sockets open between the two calls
        let mut buf = vec![0u8; (size as usize).saturating_add(4096)];
        let mut cap = buf.len() as u32;
        let rc2 = GetExtendedTcpTable(
            buf.as_mut_ptr(),
            &mut cap,
            0,
            af,
            TCP_TABLE_OWNER_PID_LISTENER,
            0,
        );
        if rc2 != NO_ERROR {
            return None;
        }
        let valid_len = (cap as usize).min(buf.len());
        buf.truncate(valid_len);
        Some(buf)
    }
}

/// Passively queries Windows IPv4 TCP listeners (`GetExtendedTcpTable`, zero network packets sent).
pub fn list_ipv4_tcp_listeners_with_pid() -> Vec<(u16, u32)> {
    const AF_INET: u32 = 2;
    query_extended_tcp_table_raw(AF_INET)
        .map(|buf| parse_extended_tcp_table_v4_listeners(&buf))
        .unwrap_or_default()
}

/// Passively queries Windows IPv6 TCP listeners (`GetExtendedTcpTable(AF_INET6)`, zero network packets sent).
pub fn list_ipv6_tcp_listeners_with_pid() -> Vec<(u16, u32)> {
    const AF_INET6: u32 = 23;
    query_extended_tcp_table_raw(AF_INET6)
        .map(|buf| parse_extended_tcp_table_v6_listeners(&buf))
        .unwrap_or_default()
}

/// Passively queries BOTH IPv4 and IPv6 Windows TCP listeners (`AF_INET` + `AF_INET6`).
pub fn list_tcp_listeners_with_pid() -> Vec<(u16, u32)> {
    let mut out = list_ipv4_tcp_listeners_with_pid();
    out.extend(list_ipv6_tcp_listeners_with_pid());
    out
}

/// Parses the latest DesktopFSM authentication state for active `EADesktop.exe` PID(s)
/// from `EADesktop.log` tail text (read-only).
pub fn parse_ea_desktop_session_auth_from_log(
    log_tail: &str,
    ea_desktop_pids: &[u32],
) -> EaSessionAuthState {
    if ea_desktop_pids.is_empty() || log_tail.is_empty() {
        return EaSessionAuthState::Unknown;
    }

    let mut state = EaSessionAuthState::Unknown;
    for line in log_tail.lines() {
        let parsed_pid = line
            .split_once("PID:")
            .and_then(|(_, rest)| rest.trim_start().split_whitespace().next())
            .and_then(|tok| tok.parse::<u32>().ok());
        let Some(pid) = parsed_pid else {
            continue;
        };
        if !ea_desktop_pids.contains(&pid) {
            continue;
        }
        if line.contains("DesktopFSM[shutdown]")
            || line.contains("exiting state authenticated")
            || line.contains("entering state shutdown")
        {
            state = EaSessionAuthState::AwaitingAuth;
        } else if line.contains("DesktopFSM[authenticated]")
            || line.contains("entering state authenticated")
            || line.contains("EventEntitlementsLoaded")
            || line.contains("EventReadyForExternalActions")
        {
            state = EaSessionAuthState::Authenticated;
        } else if line.contains("DesktopFSM[awaitingAuthentication]")
            || line.contains("DesktopFSM[awaitingMainAppReady]")
            || line.contains("DesktopFSM[mainAppReady]")
            || line.contains("entering state awaitingAuthentication")
        {
            state = EaSessionAuthState::AwaitingAuth;
        }
    }
    state
}

pub fn probe_ea_desktop_session_auth_state(ea_desktop_pids: &[u32]) -> EaSessionAuthState {
    if ea_desktop_pids.is_empty() {
        return EaSessionAuthState::Unknown;
    }
    let Ok(local_app_data) = std::env::var("LOCALAPPDATA") else {
        return EaSessionAuthState::Unknown;
    };
    let log_path = PathBuf::from(local_app_data.trim())
        .join("Electronic Arts")
        .join("EA Desktop")
        .join("Logs")
        .join("EADesktop.log");
    let Ok(mut file) = File::open(&log_path) else {
        return EaSessionAuthState::Unknown;
    };
    const MAX_TAIL_BYTES: u64 = 96 * 1024;
    if let Ok(meta) = file.metadata() {
        let len = meta.len();
        if len > MAX_TAIL_BYTES {
            let _ = file.seek(SeekFrom::Start(len - MAX_TAIL_BYTES));
        }
    }
    let mut buf = Vec::new();
    if file.read_to_end(&mut buf).is_err() {
        return EaSessionAuthState::Unknown;
    }
    let text = String::from_utf8_lossy(&buf);
    parse_ea_desktop_session_auth_from_log(&text, ea_desktop_pids)
}

pub fn probe_ea_app_readiness() -> EaAppReadinessSnapshot {
    let procs = find_running_pids_by_names(&[
        "eadesktop.exe",
        "ealauncher.exe",
        "ealaunchhelper.exe",
        "eacefsubprocess.exe",
    ]);

    let mut ea_desktop_pids = Vec::new();
    let mut ea_launcher_running = false;
    let mut ea_launch_helper_running = false;
    let mut ea_cef_running = false;

    for (name, pid) in procs {
        let lower = name.to_ascii_lowercase();
        if lower == "eadesktop.exe" {
            if !ea_desktop_pids.contains(&pid) {
                ea_desktop_pids.push(pid);
            }
        } else if lower == "ealauncher.exe" {
            ea_launcher_running = true;
        } else if lower == "ealaunchhelper.exe" {
            ea_launch_helper_running = true;
        } else if lower == "eacefsubprocess.exe" {
            ea_cef_running = true;
        }
    }

    let mut lsx_port_ready = false;
    let mut any_ea_desktop_listener_ready = false;
    let mut session_auth_state = EaSessionAuthState::Unknown;
    if !ea_desktop_pids.is_empty() {
        for (port, pid) in list_tcp_listeners_with_pid() {
            if ea_desktop_pids.contains(&pid) {
                any_ea_desktop_listener_ready = true;
                if EA_DESKTOP_LSX_PORTS.contains(&port) {
                    lsx_port_ready = true;
                }
            }
        }
        session_auth_state = probe_ea_desktop_session_auth_state(&ea_desktop_pids);
    }

    EaAppReadinessSnapshot {
        ea_desktop_pids,
        ea_launcher_running,
        ea_launch_helper_running,
        ea_cef_running,
        lsx_port_ready,
        any_ea_desktop_listener_ready,
        session_auth_state,
    }
}

pub fn find_other_launcher_instance_pids() -> Vec<u32> {
    let self_pid = std::process::id();
    let mut pids: Vec<u32> = find_running_pids_by_names(&[
        "bf1vrlauncher.exe",
        "bf1vr-launcher.exe",
        "bf1vrlauncher.prev.exe",
    ])
    .into_iter()
    .map(|(_, pid)| pid)
    .filter(|&pid| pid != 0 && pid != self_pid)
    .collect();
    pids.sort_unstable();
    pids.dedup();
    pids
}

pub fn resolve_active_bf1vr_ini_path(game_dir: Option<&Path>) -> PathBuf {
    if let Some(dir) = game_dir {
        if let Some(target) = resolve_junction_target(dir) {
            if target.is_dir() {
                return target.join("bf1vr.ini");
            }
        }
        if is_standalone_vr_or_offline_sandbox(dir) {
            return dir.join("bf1vr.ini");
        }
        if let Some(vr_dir) = sibling_vr_dir(dir) {
            if vr_dir.is_dir() {
                return vr_dir.join("bf1vr.ini");
            }
        }
    }
    if let Ok(exe_path) = std::env::current_exe() {
        if let Some(exe_dir) = exe_path.parent() {
            let mod_dir = exe_dir.join("mod");
            if mod_dir.is_dir() {
                return mod_dir.join("bf1vr.ini");
            }
        }
    }
    launcher_data_dir().join("bf1vr.ini")
}

pub fn find_running_pids_by_names(names_lower: &[&str]) -> Vec<(String, u32)> {
    let mut found = Vec::new();

    unsafe {
        let Ok(snapshot) = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0) else {
            return found;
        };
        let mut entry = PROCESSENTRY32W {
            dwSize: std::mem::size_of::<PROCESSENTRY32W>() as u32,
            ..Default::default()
        };

        if Process32FirstW(snapshot, &mut entry).is_ok() {
            loop {
                let len = entry
                    .szExeFile
                    .iter()
                    .position(|&c| c == 0)
                    .unwrap_or(entry.szExeFile.len());
                let proc_name = String::from_utf16_lossy(&entry.szExeFile[..len]);
                let lower = proc_name.to_ascii_lowercase();
                if names_lower.contains(&lower.as_str()) {
                    found.push((proc_name, entry.th32ProcessID));
                }
                if Process32NextW(snapshot, &mut entry).is_err() {
                    break;
                }
            }
        }
        let _ = CloseHandle(snapshot);
    }

    found
}

pub fn find_bf1_offline_pids() -> Vec<u32> {
    let mut pids: Vec<u32> = find_running_pids_by_names(&["bf1offline.exe"])
        .into_iter()
        .map(|(_, pid)| pid)
        .collect();
    pids.sort_unstable();
    pids
}

pub fn find_running_unique_process_names(names_lower: &[&str]) -> Vec<String> {
    let mut found = Vec::new();
    let mut seen = HashSet::new();
    for (proc_name, _) in find_running_pids_by_names(names_lower) {
        let lower = proc_name.to_ascii_lowercase();
        if seen.insert(lower) {
            found.push(proc_name);
        }
    }
    found.sort_by_key(|s| s.to_ascii_lowercase());
    found
}

pub fn find_running_blocking_processes() -> Vec<String> {
    find_running_unique_process_names(BLOCKING_PROCESS_NAMES)
}

pub fn is_game_running() -> bool {
    !find_running_blocking_processes().is_empty()
}

pub fn is_integrated_gpu_heuristic(name: &str, vendor_id: u32, vram_mb: u64) -> bool {
    let lower = name.to_ascii_lowercase();
    if vendor_id == 0x8086 {
        // Intel integrated graphics (UHD / Iris / Xe) unless discrete Arc with >= 4GB VRAM
        let is_discrete_arc = lower.contains("arc") && vram_mb >= 3584;
        return !is_discrete_arc;
    }
    if vendor_id == 0x1002 {
        // AMD APU integrated Radeon Graphics typically reports <= 2GB dedicated VRAM
        if vram_mb <= 1024 {
            return true;
        }
        if (lower.contains("radeon(tm) graphics") || lower.contains("radeon graphics"))
            && vram_mb <= 2048
        {
            return true;
        }
    }
    false
}

pub fn recommend_resolution_scale_for_vram_mb(vram_mb: u64) -> f64 {
    if vram_mb == 0 {
        return 1.00;
    }
    let vram_gb = vram_mb as f64 / 1024.0;
    if vram_gb <= 8.5 {
        0.75
    } else if vram_gb <= 12.5 {
        0.90
    } else {
        1.00
    }
}

pub fn summarize_gpu_adapters(adapters: &[GpuAdapterInfo]) -> (String, u64, f64, bool, f64) {
    if adapters.is_empty() {
        return ("未检测到硬件显卡".to_string(), 0, 0.0, false, 1.00);
    }

    let has_igpu = adapters.iter().any(|a| a.is_integrated_likely);
    let has_dgpu = adapters.iter().any(|a| !a.is_integrated_likely);
    let is_dual_gpu_optimus = adapters.len() >= 2 && has_igpu && has_dgpu;

    let primary = adapters
        .iter()
        .max_by(|a, b| {
            (!a.is_integrated_likely)
                .cmp(&(!b.is_integrated_likely))
                .then_with(|| a.dedicated_vram_mb.cmp(&b.dedicated_vram_mb))
        })
        .unwrap_or(&adapters[0]);

    let rec_scale = recommend_resolution_scale_for_vram_mb(primary.dedicated_vram_mb);
    (
        primary.name.clone(),
        primary.dedicated_vram_mb,
        primary.dedicated_vram_gb,
        is_dual_gpu_optimus,
        rec_scale,
    )
}

#[repr(C)]
struct DxgiAdapterDesc1 {
    description: [u16; 128],
    vendor_id: u32,
    device_id: u32,
    sub_sys_id: u32,
    revision: u32,
    dedicated_video_memory: usize,
    dedicated_system_memory: usize,
    shared_system_memory: usize,
    adapter_luid_low: u32,
    adapter_luid_high: i32,
    flags: u32,
}

#[link(name = "dxgi")]
extern "system" {
    fn CreateDXGIFactory1(
        riid: *const GUID,
        ppfactory: *mut *mut core::ffi::c_void,
    ) -> HRESULT;
}

pub fn enumerate_hardware_gpu_adapters() -> Vec<GpuAdapterInfo> {
    const IID_IDXGIFACTORY1: GUID = GUID::from_u128(0x770aae78_f26f_4dba_a829_253c83d1b387);
    const DXGI_ERROR_NOT_FOUND: HRESULT = HRESULT(0x887A0002u32 as i32);
    const DXGI_ADAPTER_FLAG_SOFTWARE: u32 = 2;

    let mut adapters = Vec::new();
    unsafe {
        let mut factory_ptr: *mut core::ffi::c_void = core::ptr::null_mut();
        let hr = CreateDXGIFactory1(&IID_IDXGIFACTORY1, &mut factory_ptr);
        if hr.is_err() || factory_ptr.is_null() {
            return adapters;
        }

        let factory_vtbl = *(factory_ptr as *const *const *const core::ffi::c_void);
        let release_factory: unsafe extern "system" fn(*mut core::ffi::c_void) -> u32 =
            core::mem::transmute(*factory_vtbl.add(2));
        let enum_adapters1: unsafe extern "system" fn(
            *mut core::ffi::c_void,
            u32,
            *mut *mut core::ffi::c_void,
        ) -> HRESULT = core::mem::transmute(*factory_vtbl.add(12));

        let mut idx = 0u32;
        while idx < 16 {
            let mut adapter_ptr: *mut core::ffi::c_void = core::ptr::null_mut();
            let ehr = enum_adapters1(factory_ptr, idx, &mut adapter_ptr);
            idx += 1;
            if ehr == DXGI_ERROR_NOT_FOUND || ehr.is_err() || adapter_ptr.is_null() {
                break;
            }

            let adapter_vtbl = *(adapter_ptr as *const *const *const core::ffi::c_void);
            let release_adapter: unsafe extern "system" fn(*mut core::ffi::c_void) -> u32 =
                core::mem::transmute(*adapter_vtbl.add(2));
            let get_desc1: unsafe extern "system" fn(
                *mut core::ffi::c_void,
                *mut DxgiAdapterDesc1,
            ) -> HRESULT = core::mem::transmute(*adapter_vtbl.add(10));

            let mut desc: DxgiAdapterDesc1 = core::mem::zeroed();
            if get_desc1(adapter_ptr, &mut desc).is_ok() {
                let is_software =
                    (desc.flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || desc.vendor_id == 0x1414;
                if !is_software {
                    let len = desc
                        .description
                        .iter()
                        .position(|&c| c == 0)
                        .unwrap_or(desc.description.len());
                    let name = String::from_utf16_lossy(&desc.description[..len])
                        .trim()
                        .to_string();
                    let vram_mb = (desc.dedicated_video_memory as u64) / (1024 * 1024);
                    let vram_gb = ((vram_mb as f64) / 1024.0 * 10.0).round() / 10.0;
                    let is_integrated_likely =
                        is_integrated_gpu_heuristic(&name, desc.vendor_id, vram_mb);
                    adapters.push(GpuAdapterInfo {
                        name,
                        vendor_id: desc.vendor_id,
                        dedicated_vram_mb: vram_mb,
                        dedicated_vram_gb: vram_gb,
                        is_integrated_likely,
                    });
                }
            }
            let _ = release_adapter(adapter_ptr);
        }

        let _ = release_factory(factory_ptr);
    }

    adapters
}

pub fn check_vr_sandbox_dgpu_preference(vr_sandbox_dir: &Path) -> bool {
    let clean_dir = strip_verbatim_prefix(vr_sandbox_dir);
    let exe_value = clean_dir.join("bf1.exe").to_string_lossy().to_string();
    let Ok(key) = RegKey::predef(HKEY_CURRENT_USER)
        .open_subkey_with_flags(USER_GPU_PREFERENCES_SUBKEY, KEY_READ)
    else {
        return false;
    };
    let Ok(val) = key.get_value::<String, _>(&exe_value) else {
        return false;
    };
    val.to_ascii_lowercase().contains("gpupreference=2")
}

pub fn inspect_profsave_vr_health_content(content: &str, backup_exists: bool) -> ProfSaveVrHealth {
    let mut dx12_val: Option<i32> = None;
    let mut fullscreen_enabled: Option<i32> = None;
    let mut fullscreen_mode: Option<i32> = None;
    let mut vsync_val: Option<i32> = None;
    let mut hdr_mode_val: Option<i32> = None;
    let mut hdr_enable_val: Option<i32> = None;

    for raw_line in content.lines() {
        let trimmed = raw_line.trim();
        let mut parts = trimmed.split_whitespace();
        let (Some(key), Some(val)) = (parts.next(), parts.next()) else {
            continue;
        };
        let Ok(num) = val.parse::<i32>() else {
            continue;
        };
        if key.eq_ignore_ascii_case("GstRender.Dx12Enabled") {
            dx12_val = Some(num);
        } else if key.eq_ignore_ascii_case("GstRender.FullscreenEnabled") {
            fullscreen_enabled = Some(num);
        } else if key.eq_ignore_ascii_case("GstRender.FullscreenMode") {
            fullscreen_mode = Some(num);
        } else if key.eq_ignore_ascii_case("GstRender.VSyncEnabled") {
            vsync_val = Some(num);
        } else if key.eq_ignore_ascii_case("GstRender.HighDynamicRangeMode") {
            hdr_mode_val = Some(num);
        } else if key.eq_ignore_ascii_case("GstRender.HdrEnable") {
            hdr_enable_val = Some(num);
        }
    }

    let dx11_ready = dx12_val.unwrap_or(0) == 0;
    let windowed_ready = fullscreen_enabled == Some(0) && fullscreen_mode == Some(1);
    let vsync_off = vsync_val.unwrap_or(0) == 0;
    let hdr_off = hdr_mode_val.unwrap_or(0) == 0 && hdr_enable_val.unwrap_or(0) == 0;
    let vr_ready = dx11_ready && windowed_ready && vsync_off && hdr_off;

    ProfSaveVrHealth {
        exists: true,
        dx11_ready,
        windowed_ready,
        vsync_off,
        hdr_off,
        vr_ready,
        backup_exists,
    }
}

pub fn inspect_profsave_vr_health(profile_path: Option<&Path>) -> ProfSaveVrHealth {
    let Some(path) = profile_path else {
        return ProfSaveVrHealth {
            exists: false,
            dx11_ready: true,
            windowed_ready: false,
            vsync_off: true,
            hdr_off: true,
            vr_ready: false,
            backup_exists: false,
        };
    };
    let backup_exists = profsave_vr_backup_path(path).is_file();
    match fs::read_to_string(path) {
        Ok(content) => inspect_profsave_vr_health_content(&content, backup_exists),
        Err(_) => ProfSaveVrHealth {
            exists: false,
            dx11_ready: true,
            windowed_ready: false,
            vsync_off: true,
            hdr_off: true,
            vr_ready: false,
            backup_exists,
        },
    }
}

pub fn find_latest_dxgi_proxy_log(game_dir: Option<&Path>) -> Option<PathBuf> {
    let mut candidates: Vec<PathBuf> = Vec::new();
    if let Some(dir) = game_dir {
        if let Some(sandbox) = resolve_active_vr_sandbox_dir(dir) {
            candidates.push(sandbox.join("dxgi_proxy.log"));
            candidates.push(sandbox.join("vr_logs").join("dxgi_proxy.log"));
        }
        if let Some(vr_dir) = sibling_vr_dir(dir) {
            candidates.push(vr_dir.join("dxgi_proxy.log"));
            candidates.push(vr_dir.join("vr_logs").join("dxgi_proxy.log"));
        }
        candidates.push(dir.join("dxgi_proxy.log"));
    }

    let mut best: Option<(SystemTime, PathBuf)> = None;
    for path in candidates {
        if let Ok(meta) = fs::metadata(&path) {
            if meta.is_file() {
                let mtime = meta.modified().unwrap_or(UNIX_EPOCH);
                if best.as_ref().is_none_or(|(best_t, _)| mtime > *best_t) {
                    best = Some((mtime, path));
                }
            }
        }
    }
    best.map(|(_, p)| p)
}

pub fn log_contains_frame_gen_warning(log_content: &str) -> bool {
    log_content.contains("[FrameGenWarning]")
}

fn replace_case_insensitive(haystack: &str, needle: &str, replacement: &str) -> String {
    if needle.is_empty() {
        return haystack.to_string();
    }
    let needle_chars: Vec<char> = needle.chars().flat_map(|c| c.to_lowercase()).collect();
    if needle_chars.is_empty() {
        return haystack.to_string();
    }

    let hay_chars: Vec<(usize, char)> = haystack.char_indices().collect();
    let mut out = String::with_capacity(haystack.len());
    let mut i = 0usize;
    while i < hay_chars.len() {
        let mut matched = true;
        let mut hay_cursor = i;
        let mut needle_cursor = 0usize;
        while needle_cursor < needle_chars.len() {
            if hay_cursor >= hay_chars.len() {
                matched = false;
                break;
            }
            let lower_seq: Vec<char> = hay_chars[hay_cursor].1.to_lowercase().collect();
            if needle_cursor + lower_seq.len() > needle_chars.len()
                || lower_seq.as_slice()
                    != &needle_chars[needle_cursor..needle_cursor + lower_seq.len()]
            {
                matched = false;
                break;
            }
            needle_cursor += lower_seq.len();
            hay_cursor += 1;
        }

        if matched {
            out.push_str(replacement);
            i = hay_cursor;
        } else {
            out.push(hay_chars[i].1);
            i += 1;
        }
    }
    out
}

pub fn redact_email_local_parts(input: &str) -> String {
    let bytes = input.as_bytes();
    let mut out = String::with_capacity(input.len());
    let mut cursor = 0usize;
    let is_local_char = |b: u8| {
        b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b'%' | b'+' | b'-')
    };
    let is_domain_char = |b: u8| b.is_ascii_alphanumeric() || matches!(b, b'.' | b'-');

    let mut i = 0usize;
    while i < bytes.len() {
        if bytes[i] == b'@' {
            let mut local_start = i;
            while local_start > cursor && is_local_char(bytes[local_start - 1]) {
                local_start -= 1;
            }
            let mut dom_end = i + 1;
            while dom_end < bytes.len() && is_domain_char(bytes[dom_end]) {
                dom_end += 1;
            }
            let domain = &input[i + 1..dom_end];
            if local_start < i
                && dom_end > i + 1
                && domain.contains('.')
                && !domain.starts_with('.')
                && !domain.ends_with('.')
            {
                out.push_str(&input[cursor..local_start]);
                out.push_str("<EMAIL>@");
                out.push_str(domain);
                cursor = dom_end;
                i = dom_end;
                continue;
            }
        }
        i += 1;
    }
    out.push_str(&input[cursor..]);
    out
}

pub fn redact_ea_password_fields(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    for (idx, line) in input.split_inclusive('\n').enumerate() {
        let _ = idx;
        let lower = line.to_ascii_lowercase();
        if let Some(pos) = lower.find("ea_password") {
            let after_key = &line[pos + "ea_password".len()..];
            if let Some(eq_off) = after_key.find('=') {
                let prefix_end = pos + "ea_password".len() + eq_off + 1;
                let suffix_nl = if line.ends_with("\r\n") {
                    "\r\n"
                } else if line.ends_with('\n') {
                    "\n"
                } else {
                    ""
                };
                out.push_str(&line[..prefix_end]);
                out.push_str("<REDACTED>");
                out.push_str(suffix_nl);
                continue;
            }
        }
        out.push_str(line);
    }
    out
}

pub fn redact_sensitive_text(
    input: &str,
    username: Option<&str>,
    userprofile: Option<&str>,
) -> String {
    let mut out = redact_ea_password_fields(input);
    out = redact_email_local_parts(&out);
    let mut tokens: Vec<String> = Vec::new();

    if let Some(up) = userprofile.map(str::trim).filter(|s| !s.is_empty()) {
        let back = up.replace('/', "\\").trim_end_matches('\\').to_string();
        let fwd = back.replace('\\', "/");
        tokens.push(back.clone());
        if fwd != back {
            tokens.push(fwd);
        }
        if let Some(leaf) = Path::new(&back).file_name().and_then(|n| n.to_str()) {
            let trimmed_leaf = leaf.trim();
            if trimmed_leaf.len() >= 2 {
                tokens.push(trimmed_leaf.to_string());
            }
        }
    }

    if let Some(user) = username.map(str::trim).filter(|s| s.len() >= 2) {
        tokens.push(user.to_string());
    }

    // Sort longest first so full %USERPROFILE% paths are replaced cleanly before bare %USERNAME%
    tokens.sort_by(|a, b| b.len().cmp(&a.len()));
    tokens.dedup_by(|a, b| a.eq_ignore_ascii_case(b));

    for token in tokens {
        out = replace_case_insensitive(&out, &token, "<USER>");
    }

    out
}

pub fn redact_for_current_user(input: &str) -> String {
    let username = std::env::var("USERNAME").ok();
    let userprofile = std::env::var("USERPROFILE").ok();
    redact_sensitive_text(input, username.as_deref(), userprofile.as_deref())
}

pub fn extract_diagnostic_log_excerpt(log_content: &str, tail_lines: usize) -> String {
    let all_lines: Vec<&str> = log_content.lines().collect();
    let key_tags = [
        "[ERROR]",
        "[WARN]",
        "[FrameGenWarning]",
        "[XrContext]",
        "[Presenter]",
    ];

    let mut key_lines: Vec<String> = Vec::new();
    for (idx, line) in all_lines.iter().enumerate() {
        if key_tags.iter().any(|tag| line.contains(tag)) {
            key_lines.push(format!("L{:05}: {}", idx + 1, line));
        }
    }

    let mut out = String::new();
    out.push_str(&format!(
        "Total lines: {} | Key diagnostic lines: {}\n",
        all_lines.len(),
        key_lines.len()
    ));

    out.push_str("\n--- Key Lines ([ERROR]/[WARN]/[FrameGenWarning]/[XrContext]/[Presenter]) ---\n");
    if key_lines.is_empty() {
        out.push_str("(none)\n");
    } else if key_lines.len() <= 400 {
        for line in &key_lines {
            out.push_str(line);
            out.push('\n');
        }
    } else {
        for line in &key_lines[..100] {
            out.push_str(line);
            out.push('\n');
        }
        out.push_str(&format!(
            "... ({} middle key lines omitted) ...\n",
            key_lines.len() - 400
        ));
        for line in &key_lines[key_lines.len() - 300..] {
            out.push_str(line);
            out.push('\n');
        }
    }

    let start_tail = all_lines.len().saturating_sub(tail_lines);
    out.push_str(&format!("\n--- Tail (last {} lines) ---\n", all_lines.len() - start_tail));
    for (offset, line) in all_lines[start_tail..].iter().enumerate() {
        out.push_str(&format!("L{:05}: {}\n", start_tail + offset + 1, line));
    }

    out
}

pub fn build_environment_doctor_report() -> EnvironmentDoctorReport {
    let game_dir_opt = resolve_effective_game_dir();
    let vr_sandbox_opt = game_dir_opt
        .as_deref()
        .and_then(resolve_active_vr_sandbox_dir);

    let gpu_adapters = enumerate_hardware_gpu_adapters();
    let (gpu_name, gpu_vram_mb, gpu_vram_gb, is_dual_gpu_optimus, recommended_resolution_scale) =
        summarize_gpu_adapters(&gpu_adapters);

    let dgpu_preference_bound = vr_sandbox_opt
        .as_deref()
        .map(check_vr_sandbox_dgpu_preference)
        .unwrap_or(false);

    let cpu_counts = detect_host_cpu_core_counts();
    let cpu_is_hybrid = cpu_counts.p_cores > 0 && cpu_counts.e_cores > 0;
    let frostbite_worker_count = compute_frostbite_safe_worker_count(&cpu_counts);

    let (active_openxr_runtime, _, openxr_ready) = detect_openxr_runtime_detail();
    let ini_path = resolve_active_bf1vr_ini_path(game_dir_opt.as_deref());
    let vr_cfg = load_vr_config_from_path(&ini_path);
    let configured_openxr_runtime = vr_cfg.openxr_runtime;

    let profsave_path = profsave_profile_path();
    let profsave = inspect_profsave_vr_health(profsave_path.as_deref());

    let running_vr_processes = find_running_unique_process_names(VR_RUNTIME_PROCESS_NAMES);
    let running_conflict_processes =
        find_running_unique_process_names(CONFLICT_OVERLAY_PROCESS_NAMES);

    let frame_gen_warning_detected = find_latest_dxgi_proxy_log(game_dir_opt.as_deref())
        .and_then(|p| fs::read_to_string(p).ok())
        .map(|text| log_contains_frame_gen_warning(&text))
        .unwrap_or(false);

    let mut hints = Vec::new();
    let mut has_warn = false;
    let mut has_err = false;

    if !openxr_ready {
        has_err = true;
        hints.push(DoctorHint {
            severity: "err".to_string(),
            title: "未检测到 OpenXR 运行时".to_string(),
            detail: "请先安装并启用 Virtual Desktop (VDXR)、SteamVR、Meta Quest Link 或 PICO Connect。".to_string(),
        });
    } else {
        hints.push(DoctorHint {
            severity: "ok".to_string(),
            title: format!("OpenXR 就绪（{active_openxr_runtime}）"),
            detail: if configured_openxr_runtime == "auto" {
                "当前为自动路由模式：原生尊重 VDXR / Meta Link / SteamVR，仅在 PICO Connect + SteamVR 并存时自动纠偏。".to_string()
            } else {
                format!("当前已在 bf1vr.ini 中显式指定运行时：{configured_openxr_runtime}。")
            },
        });
    }

    if is_dual_gpu_optimus {
        if dgpu_preference_bound {
            hints.push(DoctorHint {
                severity: "ok".to_string(),
                title: "双显卡设备已绑定高性能独显".to_string(),
                detail: "已为 VR 沙盒写入 Windows 独显偏好（GpuPreference=2），如仍遇 LUID 不匹配请检查独显直连（MUX Switch）。".to_string(),
            });
        } else {
            has_warn = true;
            hints.push(DoctorHint {
                severity: "warn".to_string(),
                title: "检测到双显卡（核显 + 独显）设备".to_string(),
                detail: "安装或启动 VR 模式时将自动向 HKCU 写入高性能独显绑定（零残留可还原），避免核显/独显 LUID 冲突。".to_string(),
            });
        }
    }

    if gpu_vram_mb > 0 && gpu_vram_gb <= 8.5 {
        hints.push(DoctorHint {
            severity: "info".to_string(),
            title: format!("显存自适应建议（{gpu_vram_gb:.1} GB）"),
            detail: "建议在「设置」中将 VR 渲染分辨率倍率设为 0.75x 流畅档，避免与寒霜延迟渲染叠加爆显存。".to_string(),
        });
    } else if gpu_vram_mb > 0 && gpu_vram_gb <= 12.5 {
        hints.push(DoctorHint {
            severity: "info".to_string(),
            title: format!("显存自适应建议（{gpu_vram_gb:.1} GB）"),
            detail: "建议在「设置」中使用 0.90x 均衡档，在清晰度与帧率间取得最佳平衡。".to_string(),
        });
    }

    if cpu_is_hybrid {
        hints.push(DoctorHint {
            severity: "ok".to_string(),
            title: format!(
                "已识别大小核 CPU（{}P + {}E）",
                cpu_counts.p_cores, cpu_counts.e_cores
            ),
            detail: format!(
                "user.cfg 将精准分配 {frostbite_worker_count} 个寒霜工作线程在高性能 P 核运行，避免掉入 E 核导致微卡顿。"
            ),
        });
    }

    if profsave.exists && !profsave.vr_ready {
        has_warn = true;
        let mut issues = Vec::new();
        if !profsave.dx11_ready {
            issues.push("DX12 已开启");
        }
        if !profsave.windowed_ready {
            issues.push("非标准窗口化");
        }
        if !profsave.vsync_off {
            issues.push("垂直同步已开启");
        }
        if !profsave.hdr_off {
            issues.push("HDR 已开启");
        }
        hints.push(DoctorHint {
            severity: "warn".to_string(),
            title: format!("游戏画质配置待规范化（{}）", issues.join(" / ")),
            detail: "安装或启动 VR 模式时会自动备份 PROFSAVE_profile.vr_bak 并切换为 DX11 + 窗口化 + 关垂直同步/HDR；还原原版联机时 100% 无损恢复。".to_string(),
        });
    }

    let lossless_running = running_conflict_processes
        .iter()
        .any(|p| p.eq_ignore_ascii_case("losslessscaling.exe"));
    if frame_gen_warning_detected || lossless_running {
        has_warn = true;
        hints.push(DoctorHint {
            severity: "warn".to_string(),
            title: "检测到驱动插帧或帧生成软件（Smooth Motion / AFMF / Lossless Scaling）".to_string(),
            detail: "VR 模组已自动过滤未标记插帧保障双眼立体正常，但仍建议在显卡驱动中为 bf1.exe 关闭 Smooth Motion / AFMF，或退出 Lossless Scaling 以节省约 15%~25% 显卡开销。".to_string(),
        });
    } else {
        hints.push(DoctorHint {
            severity: "info".to_string(),
            title: "驱动插帧与覆盖层提醒".to_string(),
            detail: "如使用 RTX 50 系 NVIDIA Smooth Motion、AMD AFMF 或 Lossless Scaling，建议为 bf1.exe 单独关闭，避免无谓的帧生成开销。".to_string(),
        });
    }

    let overall_status = if has_err {
        "err".to_string()
    } else if has_warn {
        "warn".to_string()
    } else {
        "ok".to_string()
    };

    EnvironmentDoctorReport {
        gpu_name,
        gpu_vram_mb,
        gpu_vram_gb,
        gpu_adapters,
        is_dual_gpu_optimus,
        dgpu_preference_bound,
        recommended_resolution_scale,
        cpu_physical_cores: cpu_counts.physical_cores,
        cpu_p_cores: cpu_counts.p_cores,
        cpu_e_cores: cpu_counts.e_cores,
        cpu_logical_threads: cpu_counts.logical_threads,
        cpu_is_hybrid,
        frostbite_worker_count,
        active_openxr_runtime,
        openxr_ready,
        configured_openxr_runtime,
        profsave_exists: profsave.exists,
        profsave_dx11_ready: profsave.dx11_ready,
        profsave_windowed_ready: profsave.windowed_ready,
        profsave_vsync_off: profsave.vsync_off,
        profsave_hdr_off: profsave.hdr_off,
        profsave_vr_ready: profsave.vr_ready,
        profsave_backup_exists: profsave.backup_exists,
        running_vr_processes,
        running_conflict_processes,
        frame_gen_warning_detected,
        overall_status,
        hints,
    }
}

pub fn build_redacted_diagnostic_bundle_text(
    report: &EnvironmentDoctorReport,
    game_dir: Option<&Path>,
    profsave_path: Option<&Path>,
    ini_path: &Path,
    username: Option<&str>,
    userprofile: Option<&str>,
) -> String {
    let mut raw = String::new();
    let ts = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);

    raw.push_str("============================================================\n");
    raw.push_str(&format!(
        "Battlefield 1 VR Mod - Redacted Diagnostic Bundle (v{LAUNCHER_VERSION})\n"
    ));
    raw.push_str(&format!("Generated Unix Timestamp: {ts}\n"));
    raw.push_str("Privacy Notice: Windows %USERNAME% and %USERPROFILE% redacted to <USER>\n");
    raw.push_str("============================================================\n\n");

    raw.push_str("[1. ENVIRONMENT DOCTOR SUMMARY]\n");
    raw.push_str(&format!("Overall Status: {}\n", report.overall_status));
    raw.push_str(&format!(
        "Primary GPU: {} ({} MB / {:.1} GB)\n",
        report.gpu_name, report.gpu_vram_mb, report.gpu_vram_gb
    ));
    raw.push_str(&format!(
        "Dual-GPU Optimus: {} | Sandbox HKCU dGPU Bound: {} | Recommended Scale: {:.2}x\n",
        report.is_dual_gpu_optimus,
        report.dgpu_preference_bound,
        report.recommended_resolution_scale
    ));
    for (idx, adapter) in report.gpu_adapters.iter().enumerate() {
        raw.push_str(&format!(
            "  Adapter #{idx}: {} (Vendor=0x{:04X}, VRAM={} MB, iGPU={})\n",
            adapter.name,
            adapter.vendor_id,
            adapter.dedicated_vram_mb,
            adapter.is_integrated_likely
        ));
    }
    raw.push_str(&format!(
        "CPU Topology: {}C/{}T (P-cores={}, E-cores={}, Hybrid={}) -> Frostbite Workers={}\n",
        report.cpu_physical_cores,
        report.cpu_logical_threads,
        report.cpu_p_cores,
        report.cpu_e_cores,
        report.cpu_is_hybrid,
        report.frostbite_worker_count
    ));
    let (_, active_xr_manifest, _) = detect_openxr_runtime_detail();
    raw.push_str(&format!(
        "OpenXR Active: {} (ready={}, configured={}, manifest={})\n",
        report.active_openxr_runtime,
        report.openxr_ready,
        report.configured_openxr_runtime,
        active_xr_manifest.as_deref().unwrap_or("<none>")
    ));
    raw.push_str(&format!(
        "PROFSAVE_profile: exists={} dx11={} windowed={} vsync_off={} hdr_off={} vr_ready={} bak_exists={}\n",
        report.profsave_exists,
        report.profsave_dx11_ready,
        report.profsave_windowed_ready,
        report.profsave_vsync_off,
        report.profsave_hdr_off,
        report.profsave_vr_ready,
        report.profsave_backup_exists
    ));
    raw.push_str(&format!(
        "Running VR Processes: {}\n",
        if report.running_vr_processes.is_empty() {
            "(none)".to_string()
        } else {
            report.running_vr_processes.join(", ")
        }
    ));
    raw.push_str(&format!(
        "Running Overlay/Conflict Processes: {}\n",
        if report.running_conflict_processes.is_empty() {
            "(none)".to_string()
        } else {
            report.running_conflict_processes.join(", ")
        }
    ));
    raw.push_str(&format!(
        "FrameGenWarning in latest log: {}\n",
        report.frame_gen_warning_detected
    ));
    if let Some(dir) = game_dir {
        raw.push_str(&format!(
            "Game Dir: {} (mode={}, platform={})\n",
            dir.display(),
            detect_install_mode(dir),
            detect_platform(dir)
        ));
    }

    raw.push_str("\n[2. bf1vr.ini]\n");
    raw.push_str(&format!("Path: {}\n", ini_path.display()));
    match fs::read_to_string(ini_path) {
        Ok(content) => {
            raw.push_str(&content);
            if !content.ends_with('\n') {
                raw.push('\n');
            }
        }
        Err(_) => raw.push_str("(bf1vr.ini not found)\n"),
    }

    raw.push_str("\n[3. user.cfg]\n");
    let user_cfg_path = game_dir
        .and_then(resolve_active_vr_sandbox_dir)
        .map(|d| d.join("user.cfg"))
        .or_else(|| game_dir.map(|d| d.join("user.cfg")));
    if let Some(cfg_p) = user_cfg_path {
        raw.push_str(&format!("Path: {}\n", cfg_p.display()));
        match fs::read_to_string(&cfg_p) {
            Ok(content) => {
                raw.push_str(&content);
                if !content.ends_with('\n') {
                    raw.push('\n');
                }
            }
            Err(_) => raw.push_str("(user.cfg not found)\n"),
        }
    } else {
        raw.push_str("(game dir unresolved)\n");
    }

    raw.push_str("\n[4. PROFSAVE_profile (GstRender.*)]\n");
    if let Some(prof_p) = profsave_path {
        raw.push_str(&format!("Path: {}\n", prof_p.display()));
        match fs::read_to_string(prof_p) {
            Ok(content) => {
                let mut count = 0usize;
                for line in content.lines() {
                    if line.trim_start().starts_with("GstRender.") {
                        raw.push_str(line.trim());
                        raw.push('\n');
                        count += 1;
                    }
                }
                if count == 0 {
                    raw.push_str("(no GstRender.* entries found)\n");
                }
            }
            Err(_) => raw.push_str("(PROFSAVE_profile not found)\n"),
        }
    } else {
        raw.push_str("(PROFSAVE_profile path unresolved)\n");
    }

    raw.push_str("\n[5. dxgi_proxy.log EXCERPT]\n");
    if let Some(log_path) = find_latest_dxgi_proxy_log(game_dir) {
        raw.push_str(&format!("Path: {}\n", log_path.display()));
        match fs::read_to_string(&log_path) {
            Ok(content) => {
                raw.push_str(&extract_diagnostic_log_excerpt(&content, 400));
            }
            Err(e) => raw.push_str(&format!("(failed to read log: {e})\n")),
        }
    } else {
        raw.push_str("(dxgi_proxy.log not found)\n");
    }

    raw.push_str("\n[6. OFFLINE MP SANDBOX INTEGRITY]\n");
    let origin_cp = crate::offline_mp::read_origin_client_path();
    let origin_bypassed = crate::offline_mp::is_origin_client_path_bypassed(origin_cp.as_deref());
    raw.push_str(&format!(
        "Origin ClientPath: {} (bypassed={origin_bypassed})\n",
        origin_cp.as_deref().unwrap_or("<unset>")
    ));
    let sandbox_opt = game_dir.and_then(resolve_active_vr_sandbox_dir);
    if let Some(sandbox) = sandbox_opt.as_deref() {
        raw.push_str(&format!("Sandbox: {}\n", sandbox.display()));
        for fname in [
            "BF1OFFLINE.exe",
            "bf1bot.dll",
            "2042LSX.dll",
            "dbdata.dll",
            "dinput8.dll",
            "navigation.bf1pack",
            "license_cache.txt",
        ] {
            let fp = sandbox.join(fname);
            if fp.is_file() {
                match compute_file_fingerprint(&fp) {
                    Ok((len, hash)) => {
                        let short_hash = if hash.len() > 21 {
                            &hash[..21]
                        } else {
                            &hash
                        };
                        raw.push_str(&format!(
                            "  [OK] {fname:<20} size={len:<12} hash={short_hash}\n"
                        ));
                    }
                    Err(e) => {
                        raw.push_str(&format!("  [ERR] {fname:<19} ({e})\n"));
                    }
                }
            } else {
                raw.push_str(&format!("  [MISSING] {fname}\n"));
            }
        }
    } else {
        raw.push_str("(active VR sandbox not yet created or resolved)\n");
    }

    raw.push_str("\n[7. offline_mp_deploy.log EXCERPT (last 300 lines)]\n");
    let deploy_log = crate::offline_mp::offline_deploy_log_path();
    if deploy_log.is_file() {
        raw.push_str(&format!("Path: {}\n", deploy_log.display()));
        match fs::read_to_string(&deploy_log) {
            Ok(content) => {
                let lines: Vec<&str> = content.lines().collect();
                let start = lines.len().saturating_sub(300);
                for (i, line) in lines[start..].iter().enumerate() {
                    raw.push_str(&format!("L{:05}: {}\n", start + i + 1, line));
                }
            }
            Err(e) => raw.push_str(&format!("(failed to read offline_mp_deploy.log: {e})\n")),
        }
    } else {
        raw.push_str("(offline_mp_deploy.log not found)\n");
    }

    raw.push_str("\n[8. bf1bot_patch.log EXCERPT (last 120 lines)]\n");
    let patch_log = sandbox_opt
        .as_deref()
        .map(|d| d.join("bf1bot_patch.log"))
        .filter(|p| p.is_file())
        .or_else(|| game_dir.map(|d| d.join("bf1bot_patch.log")).filter(|p| p.is_file()));
    if let Some(patch_log_path) = patch_log {
        raw.push_str(&format!("Path: {}\n", patch_log_path.display()));
        match fs::read_to_string(&patch_log_path) {
            Ok(content) => {
                let lines: Vec<&str> = content.lines().collect();
                let start = lines.len().saturating_sub(120);
                for (i, line) in lines[start..].iter().enumerate() {
                    raw.push_str(&format!("L{:05}: {}\n", start + i + 1, line));
                }
            }
            Err(e) => raw.push_str(&format!("(failed to read bf1bot_patch.log: {e})\n")),
        }
    } else {
        raw.push_str("(bf1bot_patch.log not found)\n");
    }

    redact_sensitive_text(&raw, username, userprofile)
}

pub fn export_redacted_diagnostic_bundle() -> Result<DiagnosticBundleResult, String> {
    let report = build_environment_doctor_report();
    let game_dir = resolve_effective_game_dir();
    let profsave = profsave_profile_path();
    let ini_path = resolve_active_bf1vr_ini_path(game_dir.as_deref());
    let username = std::env::var("USERNAME").ok();
    let userprofile = std::env::var("USERPROFILE").ok();

    let bundle_text = build_redacted_diagnostic_bundle_text(
        &report,
        game_dir.as_deref(),
        profsave.as_deref(),
        &ini_path,
        username.as_deref(),
        userprofile.as_deref(),
    );

    let ts = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let file_name = format!("BF1VR_Diagnostic_{ts}.txt");

    let target_dir = userprofile
        .as_deref()
        .map(|p| PathBuf::from(p).join("Desktop"))
        .filter(|d| d.is_dir())
        .unwrap_or_else(launcher_data_dir);

    fs::create_dir_all(&target_dir)
        .map_err(|e| format!("无法创建诊断包输出目录 {}: {e}", target_dir.display()))?;

    let saved_path = target_dir.join(file_name);
    fs::write(&saved_path, bundle_text.as_bytes())
        .map_err(|e| format!("写入脱敏诊断包失败 {}: {e}", saved_path.display()))?;

    let saved_str = saved_path.to_string_lossy().to_string();
    let bytes = bundle_text.len() as u64;
    Ok(DiagnosticBundleResult {
        saved_path: saved_str.clone(),
        file_size_bytes: bytes,
        summary: format!("已导出脱敏诊断包至：{saved_str}（已自动隐藏 Windows 用户名与路径敏感信息）"),
    })
}

pub fn build_launcher_state(status_message: impl Into<String>) -> LauncherState {
    let game_dir_opt = resolve_effective_game_dir();
    let (game_dir_str, platform, install_mode) = match &game_dir_opt {
        Some(dir) => (
            dir.to_string_lossy().to_string(),
            detect_platform(dir),
            detect_install_mode(dir),
        ),
        None => (String::new(), "Unknown".to_string(), "Uninstalled".to_string()),
    };

    let (openxr_runtime, openxr_ready) = detect_openxr_runtime();
    let dx11_ready = check_dx11_ready();
    let payload_ready = discover_payload_paths().is_some();
    let game_running = is_game_running();
    let offline_mp_running = !find_bf1_offline_pids().is_empty();
    let (offline_mp_installed, offline_mp_ai_mode) =
        crate::offline_mp::detect_offline_mp_summary(game_dir_opt.as_deref());
    let mut status_msg = status_message.into();
    if status_msg.is_empty() {
        let other_launchers = find_other_launcher_instance_pids();
        if !other_launchers.is_empty() {
            status_msg = format!(
                "检测到后台仍有 {} 个其他启动器窗口运行（PID: {}），建议关闭旧窗口以免操作冲突。",
                other_launchers.len(),
                other_launchers
                    .iter()
                    .map(|p| p.to_string())
                    .collect::<Vec<_>>()
                    .join(", ")
            );
        }
    }

    LauncherState {
        launcher_version: LAUNCHER_VERSION.to_string(),
        game_dir: game_dir_str,
        platform,
        install_mode,
        dx11_ready,
        openxr_runtime,
        openxr_ready,
        payload_ready,
        game_running,
        status_message: status_msg,
        offline_mp_installed,
        offline_mp_ai_mode,
        offline_mp_running,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_modern_and_legacy_steam_libraryfolders_vdf() {
        let vdf = r#"
"libraryfolders"
{
    "0"
    {
        "path"      "C:\\Program Files (x86)\\Steam"
        "label"     ""
        "apps"
        {
            "228980"    "12345"
        }
    }
    "1"
    {
        "path"      "E:\\Games\\SteamLibrary\\"
        "apps"
        {
            "1238840"   "80000000000"
        }
    }
    "2"     "G:\\LegacySteamLib"
}
"#;
        let libs = parse_steam_library_folders_vdf(vdf);
        assert_eq!(libs.len(), 3);
        assert_eq!(libs[0], PathBuf::from(r"C:\Program Files (x86)\Steam"));
        assert_eq!(libs[1], PathBuf::from(r"E:\Games\SteamLibrary"));
        assert_eq!(libs[2], PathBuf::from(r"G:\LegacySteamLib"));
    }

    #[test]
    fn normalizes_vanilla_and_vr_sibling_paths() {
        let vanilla = Path::new(r"E:\SteamLibrary\steamapps\common\Battlefield 1_Vanilla\");
        let vr = Path::new(r"E:\EA Games\Battlefield 1_VR");
        assert_eq!(
            normalize_game_dir(vanilla),
            PathBuf::from(r"E:\SteamLibrary\steamapps\common\Battlefield 1")
        );
        assert_eq!(
            normalize_game_dir(vr),
            PathBuf::from(r"E:\EA Games\Battlefield 1")
        );
    }

    #[test]
    fn detects_dx12_enabled_in_profsave_profile() {
        assert!(is_dx11_ready_in_content("GstRender.Dx12Enabled 0\nGstRender.FullscreenEnabled 1\n"));
        assert!(!is_dx11_ready_in_content("GstRender.Dx12Enabled 1\r\nGstRender.FullscreenEnabled 1\r\n"));
        assert!(is_dx11_ready_in_content("GstRender.FullscreenEnabled 1\n"));
    }

    #[test]
    fn classifies_openxr_runtimes_cleanly() {
        assert_eq!(
            classify_openxr_runtime_path(r"C:\Program Files\Steam\steamapps\common\SteamVR\steamxr_win64.json"),
            "SteamVR"
        );
        assert_eq!(
            classify_openxr_runtime_path(r"C:\Program Files\PICO Connect\openxr\pico_openxr.json"),
            "PICO Connect"
        );
        assert_eq!(
            classify_openxr_runtime_path(r"C:\Program Files\Virtual Desktop Streamer\OpenXR\vdxr_win64.json"),
            "Virtual Desktop"
        );
        assert_eq!(
            classify_openxr_runtime_path(r"C:\Program Files\Oculus\Support\oculus-runtime\oculus_openxr_64.json"),
            "Meta Quest Link"
        );
        assert_eq!(
            classify_openxr_runtime_path(r"C:\WINDOWS\system32\MixedRealityRuntime.json"),
            "Windows Mixed Reality"
        );
    }

    #[test]
    fn vram_resolution_scale_recommendations_and_optimus_detection() {
        assert_eq!(recommend_resolution_scale_for_vram_mb(0), 1.00);
        assert_eq!(recommend_resolution_scale_for_vram_mb(6144), 0.75);
        assert_eq!(recommend_resolution_scale_for_vram_mb(8192), 0.75);
        assert_eq!(recommend_resolution_scale_for_vram_mb(10240), 0.90);
        assert_eq!(recommend_resolution_scale_for_vram_mb(12288), 0.90);
        assert_eq!(recommend_resolution_scale_for_vram_mb(16384), 1.00);
        assert_eq!(recommend_resolution_scale_for_vram_mb(24576), 1.00);

        let laptop_adapters = vec![
            GpuAdapterInfo {
                name: "Intel(R) UHD Graphics".to_string(),
                vendor_id: 0x8086,
                dedicated_vram_mb: 128,
                dedicated_vram_gb: 0.1,
                is_integrated_likely: is_integrated_gpu_heuristic("Intel(R) UHD Graphics", 0x8086, 128),
            },
            GpuAdapterInfo {
                name: "NVIDIA GeForce RTX 4060 Laptop GPU".to_string(),
                vendor_id: 0x10DE,
                dedicated_vram_mb: 8192,
                dedicated_vram_gb: 8.0,
                is_integrated_likely: is_integrated_gpu_heuristic(
                    "NVIDIA GeForce RTX 4060 Laptop GPU",
                    0x10DE,
                    8192,
                ),
            },
        ];
        let (primary, vram_mb, _, is_optimus, rec) = summarize_gpu_adapters(&laptop_adapters);
        assert_eq!(primary, "NVIDIA GeForce RTX 4060 Laptop GPU");
        assert_eq!(vram_mb, 8192);
        assert!(is_optimus);
        assert_eq!(rec, 0.75);
    }

    #[test]
    fn inspects_profsave_full_vr_health_flags() {
        let dirty = "\
GstRender.Dx12Enabled 1
GstRender.FullscreenEnabled 1
GstRender.FullscreenMode 2
GstRender.VSyncEnabled 1
GstRender.HighDynamicRangeMode 1
GstRender.HdrEnable 1
";
        let h_dirty = inspect_profsave_vr_health_content(dirty, false);
        assert!(!h_dirty.dx11_ready);
        assert!(!h_dirty.windowed_ready);
        assert!(!h_dirty.vsync_off);
        assert!(!h_dirty.hdr_off);
        assert!(!h_dirty.vr_ready);

        let clean = "\
GstRender.Dx12Enabled 0
GstRender.FullscreenEnabled 0
GstRender.FullscreenMode 1
GstRender.VSyncEnabled 0
GstRender.HighDynamicRangeMode 0
GstRender.HdrEnable 0
";
        let h_clean = inspect_profsave_vr_health_content(clean, true);
        assert!(h_clean.dx11_ready);
        assert!(h_clean.windowed_ready);
        assert!(h_clean.vsync_off);
        assert!(h_clean.hdr_off);
        assert!(h_clean.vr_ready);
        assert!(h_clean.backup_exists);
    }

    #[test]
    fn redacts_username_and_userprofile_case_insensitively_in_diagnostics() {
        let sample = "\
Path: C:\\Users\\AliceSmith\\Documents\\Battlefield 1\\settings\\PROFSAVE_profile
Fwd:  c:/users/alicesmith/Desktop/BF1VR_Diagnostic.txt
Log:  [XrContext] Loaded runtime for user ALICESMITH from C:\\Users\\AliceProfile\\AppData
User: alicesmith logged in
EA_email=secret.pilot42@example.com
EA_password=TopSecretPassword99!
";
        let redacted = redact_sensitive_text(
            sample,
            Some("AliceSmith"),
            Some(r"C:\Users\AliceProfile"),
        );
        let lower = redacted.to_ascii_lowercase();
        assert!(!lower.contains("alicesmith"), "username leaked: {redacted}");
        assert!(!lower.contains("aliceprofile"), "userprofile leaked: {redacted}");
        assert!(!lower.contains("secret.pilot42"), "email local-part leaked: {redacted}");
        assert!(!redacted.contains("TopSecretPassword99!"), "EA_password leaked: {redacted}");
        assert!(redacted.contains("<EMAIL>@example.com"));
        assert!(redacted.contains("EA_password=<REDACTED>"));
        assert!(redacted.contains("<USER>"));
        assert!(redacted.contains("[XrContext]"));
    }

    #[test]
    fn resolve_active_vr_sandbox_dir_never_returns_eaac_vanilla_dir() {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let root = std::env::temp_dir().join(format!(
            "bf1vr_sandbox_guard_{}_{}",
            std::process::id(),
            nanos
        ));
        let vanilla = root.join("Battlefield 1");
        fs::create_dir_all(&vanilla).unwrap();
        fs::write(vanilla.join("bf1.exe"), b"MODERN_VANILLA_EXE").unwrap();
        fs::write(vanilla.join("EAAntiCheat.GameServiceLauncher.exe"), b"EAAC").unwrap();

        // Live EAAC Vanilla dir without Battlefield 1_VR sibling MUST return None!
        assert!(resolve_active_vr_sandbox_dir(&vanilla).is_none());

        // Even without EAAC file, a plain non-VR vanilla folder (no dxgi.dll / BF1OFFLINE.exe) MUST return None!
        fs::remove_file(vanilla.join("EAAntiCheat.GameServiceLauncher.exe")).unwrap();
        assert!(resolve_active_vr_sandbox_dir(&vanilla).is_none());

        // Adding BF1OFFLINE.exe without EAAC makes it a valid standalone offline sandbox
        fs::write(vanilla.join("BF1OFFLINE.exe"), b"OFFLINE").unwrap();
        assert_eq!(resolve_active_vr_sandbox_dir(&vanilla), Some(vanilla.clone()));

        // Re-adding EAAC blocks it again immediately!
        fs::write(vanilla.join("EAAntiCheat.GameServiceLauncher.exe"), b"EAAC").unwrap();
        assert!(resolve_active_vr_sandbox_dir(&vanilla).is_none());

        // When a sibling _VR dir exists:
        // - VanillaOnline with EAAC resolves to sibling _VR
        // - Standalone EAAC-free VR/offline dir prefers itself over a stray unmounted _VR sibling!
        let sibling_vr = root.join("Battlefield 1_VR");
        fs::create_dir_all(&sibling_vr).unwrap();
        assert_eq!(resolve_active_vr_sandbox_dir(&vanilla), Some(sibling_vr.clone()));

        fs::remove_file(vanilla.join("EAAntiCheat.GameServiceLauncher.exe")).unwrap();
        assert_eq!(resolve_active_vr_sandbox_dir(&vanilla), Some(vanilla.clone()));

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn builds_full_redacted_diagnostic_bundle_and_enumerates_dxgi_safely() {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let root = std::env::temp_dir().join(format!(
            "bf1vr_diag_bundle_{}_{}",
            std::process::id(),
            nanos
        ));
        let game_dir = root.join("Battlefield 1");
        fs::create_dir_all(&game_dir).unwrap();
        let ini_path = game_dir.join("bf1vr.ini");
        let prof_path = root.join("PROFSAVE_profile");
        fs::write(&ini_path, "[OpenXR]\nopenxrRuntime = vdxr\n[ComfortAndVisuals]\nresolutionScale = 0.900\n").unwrap();
        fs::write(game_dir.join("user.cfg"), "Thread.ProcessorCount 6\n").unwrap();
        fs::write(
            &prof_path,
            "GstRender.Dx12Enabled 0\nGstRender.FullscreenMode 1\nGstAudio.Volume 0.5\n",
        )
        .unwrap();
        fs::write(
            game_dir.join("dxgi_proxy.log"),
            "[XrContext] Active runtime C:\\Users\\SecretPilot\\AppData\\vdxr.json\n\
[FrameGenWarning] Driver-level frame interpolation detected for SECRETPILOT\n\
[ERROR] Sample error line\n",
        )
        .unwrap();

        // Exercise live DXGI adapter enumeration + report builder safely
        let adapters = enumerate_hardware_gpu_adapters();
        let _ = summarize_gpu_adapters(&adapters);
        let report = build_environment_doctor_report();

        let bundle = build_redacted_diagnostic_bundle_text(
            &report,
            Some(&game_dir),
            Some(&prof_path),
            &ini_path,
            Some("SecretPilot"),
            Some(r"C:\Users\SecretPilot"),
        );

        assert!(bundle.contains("[1. ENVIRONMENT DOCTOR SUMMARY]"));
        assert!(bundle.contains("[2. bf1vr.ini]"));
        assert!(bundle.contains("openxrRuntime = vdxr"));
        assert!(bundle.contains("[3. user.cfg]"));
        assert!(bundle.contains("Thread.ProcessorCount 6"));
        assert!(bundle.contains("[4. PROFSAVE_profile (GstRender.*)]"));
        assert!(bundle.contains("GstRender.FullscreenMode 1"));
        assert!(!bundle.contains("GstAudio.Volume 0.5"));
        assert!(bundle.contains("[5. dxgi_proxy.log EXCERPT]"));
        assert!(bundle.contains("[FrameGenWarning]"));
        assert!(bundle.contains("[6. OFFLINE MP SANDBOX INTEGRITY]"));
        assert!(bundle.contains("[7. offline_mp_deploy.log EXCERPT (last 300 lines)]"));
        assert!(bundle.contains("[8. bf1bot_patch.log EXCERPT (last 120 lines)]"));
        assert!(!bundle.to_ascii_lowercase().contains("secretpilot"));
        assert!(bundle.contains("<USER>"));

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn accepts_bf1offline_only_sandbox_and_classifies_vr_ready_vs_uninstalled() {
        let nanos = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let root = std::env::temp_dir().join(format!(
            "bf1vr_detector_offline_only_{}_{}",
            std::process::id(),
            nanos
        ));
        fs::create_dir_all(&root).unwrap();
        fs::write(root.join("BF1OFFLINE.exe"), b"OFFLINE_HOST").unwrap();

        // BF1OFFLINE.exe-only without dxgi.dll -> valid BF1 root, Uninstalled
        assert!(is_valid_bf1_dir_or_sandbox(&root));
        assert_eq!(detect_install_mode(&root), "Uninstalled");

        // Add dxgi.dll (without EAAC) -> VRReady
        fs::write(root.join("dxgi.dll"), b"VR_PROXY").unwrap();
        assert_eq!(detect_install_mode(&root), "VRReady");

        // If EAAntiCheat.GameServiceLauncher.exe is present -> must NOT report VRReady
        fs::write(root.join("EAAntiCheat.GameServiceLauncher.exe"), b"EAAC").unwrap();
        assert_eq!(detect_install_mode(&root), "Uninstalled");

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn parses_protocol_command_and_tcp_listener_table_for_ea_app() {
        assert_eq!(
            parse_command_executable_path(
                r#""C:\Program Files\Electronic Arts\EA Desktop\EA Desktop\Link2EA.exe" "%1" "%2""#
            ),
            Some(PathBuf::from(
                r"C:\Program Files\Electronic Arts\EA Desktop\EA Desktop\Link2EA.exe"
            ))
        );
        assert_eq!(
            parse_command_executable_path(
                r#"C:\Program Files\Electronic Arts\EA Desktop\EA Desktop\EALauncher.exe "%1""#
            ),
            Some(PathBuf::from(
                r"C:\Program Files\Electronic Arts\EA Desktop\EA Desktop\EALauncher.exe"
            ))
        );
        assert!(!is_valid_ea_app_executable_candidate(Path::new(
            r"C:\Windows\System32\sdiagnhost.exe"
        )));
        assert!(is_valid_ea_app_executable_candidate(Path::new(
            r"C:\Program Files\Electronic Arts\EA Desktop\EA Desktop\EALauncher.exe"
        )));

        // Synthetic MIB_TCPTABLE_OWNER_PID buffer with 2 rows: port 3216 (PID 4242) and port 8080 (PID 999)
        let mut buf = Vec::new();
        buf.extend_from_slice(&2u32.to_ne_bytes());
        for (port, pid) in [(3216u16, 4242u32), (8080u16, 999u32)] {
            buf.extend_from_slice(&2u32.to_ne_bytes()); // MIB_TCP_STATE_LISTEN
            buf.extend_from_slice(&0x0100007Fu32.to_ne_bytes()); // 127.0.0.1
            buf.extend_from_slice(&(port.to_be() as u32).to_ne_bytes());
            buf.extend_from_slice(&0u32.to_ne_bytes());
            buf.extend_from_slice(&0u32.to_ne_bytes());
            buf.extend_from_slice(&pid.to_ne_bytes());
        }
        let parsed = parse_extended_tcp_table_v4_listeners(&buf);
        assert_eq!(parsed, vec![(3216, 4242), (8080, 999)]);

        // Synthetic MIB_TCP6TABLE_OWNER_PID buffer (56 bytes per row): port 3216 (PID 7777) and port 3217 (PID 8888)
        let mut buf6 = Vec::new();
        buf6.extend_from_slice(&2u32.to_ne_bytes());
        for (port, pid) in [(3216u16, 7777u32), (3217u16, 8888u32)] {
            let mut row = [0u8; 56];
            row[15] = 1; // ::1
            row[20..24].copy_from_slice(&(port.to_be() as u32).to_ne_bytes());
            row[48..52].copy_from_slice(&2u32.to_ne_bytes()); // MIB_TCP_STATE_LISTEN
            row[52..56].copy_from_slice(&pid.to_ne_bytes());
            buf6.extend_from_slice(&row);
        }
        let parsed6 = parse_extended_tcp_table_v6_listeners(&buf6);
        assert_eq!(parsed6, vec![(3216, 7777), (3217, 8888)]);

        // Parse DesktopFSM session auth state from EADesktop.log snippets
        let log_authenticating = "\
[2026-12-17T14:31:05.891Z]\tPID: 32844\tTID: 33124\tINFO\tDesktopFSM[mainAppReady]: state changed: mainAppReady -> awaitingAuthentication\n\
[2026-12-17T14:31:05.891Z]\tPID: 32844\tTID: 33124\tINFO\tDesktopFSM[awaitingAuthentication]: entering state awaitingAuthentication\n";
        assert_eq!(
            parse_ea_desktop_session_auth_from_log(log_authenticating, &[32844]),
            EaSessionAuthState::AwaitingAuth
        );
        assert_eq!(
            parse_ea_desktop_session_auth_from_log(log_authenticating, &[99999]),
            EaSessionAuthState::Unknown
        );

        let log_authenticated = format!(
            "{log_authenticating}\
[2026-12-17T14:31:19.026Z]\tPID: 32844\tTID: 33124\tINFO\tDesktopFSM[authenticated]: entering state authenticated\n\
[2026-12-17T14:31:19.052Z]\tPID: 32844\tTID: 33124\tINFO\tDesktopFSM[authenticated]: dequeue event 'EventEntitlementsLoaded'\n"
        );
        assert_eq!(
            parse_ea_desktop_session_auth_from_log(&log_authenticated, &[32844]),
            EaSessionAuthState::Authenticated
        );

        // Right-aligned 3-digit & 4-digit PIDs (e.g. "PID:  3564\t", "PID:   356\t") without prefix collisions
        let log_padded_pids = "\
[2026-12-17T14:31:05.891Z]\tPID:  3564\tTID: 1122\tINFO\tDesktopFSM[awaitingAuthentication]: entering state awaitingAuthentication\n\
[2026-12-17T14:31:19.026Z]\tPID:   356\tTID: 1123\tINFO\tDesktopFSM[authenticated]: entering state authenticated\n";
        assert_eq!(
            parse_ea_desktop_session_auth_from_log(log_padded_pids, &[3564]),
            EaSessionAuthState::AwaitingAuth
        );
        assert_eq!(
            parse_ea_desktop_session_auth_from_log(log_padded_pids, &[356]),
            EaSessionAuthState::Authenticated
        );
        assert_eq!(
            parse_ea_desktop_session_auth_from_log(log_padded_pids, &[35]),
            EaSessionAuthState::Unknown
        );

        // Live read-only smoke check on the host OS (never fails if EA App is absent/stopped)
        let discovered = discover_ea_app_executables();
        if let Some(ref p) = discovered.launcher_exe {
            assert!(p.is_file());
            assert!(is_valid_ea_app_executable_candidate(p));
        }
        if let Some(ref p) = discovered.desktop_exe {
            assert!(p.is_file());
            assert!(is_valid_ea_app_executable_candidate(p));
        }
        let _listeners_v4 = list_ipv4_tcp_listeners_with_pid();
        let _listeners_v6 = list_ipv6_tcp_listeners_with_pid();
        let _listeners_all = list_tcp_listeners_with_pid();

        // Live Windows kernel verification: bind real ephemeral IPv4 & IPv6 loopback listeners
        // and confirm GetExtendedTcpTable (AF_INET + AF_INET6) matches (port, current_pid)!
        let my_pid = std::process::id();
        if let Ok(sock4) = std::net::TcpListener::bind("127.0.0.1:0") {
            let port4 = sock4.local_addr().unwrap().port();
            let v4 = list_ipv4_tcp_listeners_with_pid();
            assert!(
                v4.contains(&(port4, my_pid)),
                "Expected IPv4 listener ({port4}, {my_pid}) in GetExtendedTcpTable(AF_INET)"
            );
            assert!(list_tcp_listeners_with_pid().contains(&(port4, my_pid)));
        }
        if let Ok(sock6) = std::net::TcpListener::bind("[::1]:0") {
            let port6 = sock6.local_addr().unwrap().port();
            let v6 = list_ipv6_tcp_listeners_with_pid();
            assert!(
                v6.contains(&(port6, my_pid)),
                "Expected IPv6 listener ({port6}, {my_pid}) in GetExtendedTcpTable(AF_INET6)"
            );
            assert!(list_tcp_listeners_with_pid().contains(&(port6, my_pid)));
        }

        let snap = probe_ea_app_readiness();
        if snap.lsx_port_ready {
            assert!(snap.is_ea_desktop_running());
            assert!(snap.any_ea_desktop_listener_ready);
        }
    }

    #[test]
    fn resolve_active_bf1vr_ini_path_supports_standalone_sandbox() {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let root = std::env::temp_dir().join(format!(
            "bf1vr_ini_path_standalone_{}_{}",
            std::process::id(),
            nanos
        ));
        fs::create_dir_all(&root).unwrap();
        fs::write(root.join("dxgi.dll"), b"VR_PROXY").unwrap();
        fs::write(root.join("BF1OFFLINE.exe"), b"OFFLINE").unwrap();

        assert_eq!(
            resolve_active_bf1vr_ini_path(Some(&root)),
            root.join("bf1vr.ini")
        );

        let _ = fs::remove_dir_all(&root);
    }
}
