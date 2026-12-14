use crate::config::{launcher_data_dir, load_launcher_settings};
use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::fs;
use std::os::windows::fs::MetadataExt;
use std::path::{Path, PathBuf};
use windows::Win32::Foundation::CloseHandle;
use windows::Win32::System::Diagnostics::ToolHelp::{
    CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W, TH32CS_SNAPPROCESS,
};
use winreg::enums::{HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE, KEY_READ, KEY_WOW64_32KEY, KEY_WOW64_64KEY};
use winreg::RegKey;

pub const LAUNCHER_VERSION: &str = "0.0.2";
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
    } else {
        Path::new(runtime_path)
            .file_stem()
            .and_then(|s| s.to_str())
            .filter(|s| !s.is_empty())
            .unwrap_or("OpenXR")
            .to_string()
    }
}

pub fn detect_openxr_runtime() -> (String, bool) {
    if let Some(active) = read_registry_string(
        HKEY_LOCAL_MACHINE,
        r"SOFTWARE\Khronos\OpenXR\1",
        "ActiveRuntime",
    ) {
        if Path::new(&active).is_file() {
            return (classify_openxr_runtime_path(&active), true);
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
                return ("SteamVR".to_string(), true);
            }
        }
    }

    ("未检测到".to_string(), false)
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

pub fn resolve_active_vr_sandbox_dir(game_dir: &Path) -> Option<PathBuf> {
    if let Some(target) = resolve_junction_target(game_dir) {
        if target.is_dir() {
            return Some(target);
        }
    }
    if let Some(vr_dir) = sibling_vr_dir(game_dir) {
        if vr_dir.is_dir() {
            return Some(vr_dir);
        }
    }
    if game_dir.is_dir() && !is_reparse_point(game_dir) {
        return Some(game_dir.to_path_buf());
    }
    None
}

pub fn resolve_active_bf1vr_ini_path(game_dir: Option<&Path>) -> PathBuf {
    if let Some(dir) = game_dir {
        if let Some(target) = resolve_junction_target(dir) {
            if target.is_dir() {
                return target.join("bf1vr.ini");
            }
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

pub fn find_running_blocking_processes() -> Vec<String> {
    let mut found = Vec::new();
    let mut seen = HashSet::new();
    for (proc_name, _) in find_running_pids_by_names(BLOCKING_PROCESS_NAMES) {
        let lower = proc_name.to_ascii_lowercase();
        if seen.insert(lower) {
            found.push(proc_name);
        }
    }
    found
}

pub fn is_game_running() -> bool {
    !find_running_blocking_processes().is_empty()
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
        status_message: status_message.into(),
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
}
