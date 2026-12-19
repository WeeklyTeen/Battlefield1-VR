use crate::config::{default_bf1vr_ini_content, VrUserConfig};
use crate::detector::{
    detect_install_mode, detect_platform, discover_ea_app_executables,
    find_running_blocking_processes, is_legacy_vr_dir, is_reparse_point, probe_ea_app_readiness,
    resolve_active_vr_sandbox_dir, resolve_junction_target, sibling_vanilla_dir, sibling_vr_dir,
    strip_verbatim_prefix, EaAppReadinessSnapshot, EaSessionAuthState, PayloadPaths,
    BF1_STEAM_APP_ID, LEGACY_BF1_EXE_SHA256, LEGACY_BF1_EXE_SIZE,
};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};
use windows::core::{w, PCWSTR};
use windows::Win32::System::Com::{
    CoInitializeEx, CoUninitialize, COINIT_APARTMENTTHREADED, COINIT_DISABLE_OLE1DDE,
};
use windows::Win32::System::SystemInformation::{
    GetLogicalProcessorInformationEx, RelationProcessorCore, GROUP_AFFINITY,
    PROCESSOR_RELATIONSHIP, SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX,
};
use windows::Win32::UI::Shell::{
    ShellExecuteExW, SEE_MASK_FLAG_NO_UI, SEE_MASK_NOASYNC, SHELLEXECUTEINFOW,
};
use windows::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;
use winreg::enums::{HKEY_CURRENT_USER, KEY_READ, KEY_WRITE};
use winreg::RegKey;

const CREATE_NO_WINDOW: u32 = 0x0800_0000;
const CREATE_NEW_PROCESS_GROUP: u32 = 0x0000_0200;
pub const EA_COLD_START_TIMEOUT_MS: u64 = 90_000;
pub const EA_COLD_START_POLL_INTERVAL_MS: u64 = 500;
pub const EA_COLD_START_SETTLE_MS: u64 = 1_500;
pub const EA_COLD_START_FALLBACK_RETRY_MS: u64 = 2_500;
pub const EA_COLD_START_UNKNOWN_AUTH_MIN_MS: u64 = 5_000;
pub const EA_COLD_START_ALT_PORT_FALLBACK_MS: u64 = 15_000;
const HEAVY_VANILLA_SUBDIRS: &[&str] = &["Data", "Patch", "__Installer", "Support", "__overlay"];
const USER_CFG_MANAGED_BEGIN: &str = "// >>> BF1VR MANAGED MULTICORE BEGIN";
const USER_CFG_MANAGED_END: &str = "// <<< BF1VR MANAGED MULTICORE END";
pub const USER_GPU_PREFERENCES_SUBKEY: &str = r"Software\Microsoft\DirectX\UserGpuPreferences";
pub const HIGH_PERF_GPU_PREFERENCE_VALUE: &str = "GpuPreference=2;";

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct HostCpuCoreCounts {
    pub physical_cores: u32,
    pub p_cores: u32,
    pub e_cores: u32,
    pub logical_threads: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FrostbiteThreadBudget {
    pub logical_threads: u32,
    pub physical_cores: u32,
    pub p_cores: u32,
    pub e_cores: u32,
    pub safe_fb_workers: u32,
    pub max_processor_count: u32,
    pub min_free_processor_count: u32,
    pub worker_job_count: u32,
    pub parallel_dispatchers: u32,
    pub cull_job_count: u32,
}

pub fn compute_frostbite_safe_worker_count(counts: &HostCpuCoreCounts) -> u32 {
    if counts.p_cores > 0 && counts.e_cores > 0 {
        counts.p_cores.clamp(4, 8)
    } else {
        counts.physical_cores.clamp(4, 8)
    }
}

/// Pure thread-budget formula mirrored 1:1 with `bf1vr::ComputeFrostbiteThreadBudget` in `VRConfig.cpp`.
pub fn compute_frostbite_thread_budget(
    logical_threads: u32,
    physical_cores: u32,
) -> FrostbiteThreadBudget {
    let counts = HostCpuCoreCounts {
        physical_cores,
        p_cores: physical_cores,
        e_cores: 0,
        logical_threads,
    };
    compute_frostbite_thread_budget_for_cores(&counts)
}

pub fn compute_frostbite_thread_budget_for_cores(
    counts: &HostCpuCoreCounts,
) -> FrostbiteThreadBudget {
    let mut logical_threads = counts.logical_threads;
    let mut physical_cores = counts.physical_cores;

    if logical_threads == 0 {
        logical_threads = if physical_cores > 0 { physical_cores } else { 8 };
    }
    logical_threads = logical_threads.clamp(2, 64);

    if physical_cores == 0 {
        physical_cores = (logical_threads / 2).max(1);
    }
    physical_cores = physical_cores.clamp(1, logical_threads);

    let (p_cores, e_cores) = if counts.p_cores > 0 && counts.e_cores > 0 {
        (counts.p_cores, counts.e_cores)
    } else {
        (physical_cores, 0)
    };
    let normalized_counts = HostCpuCoreCounts {
        physical_cores,
        p_cores,
        e_cores,
        logical_threads,
    };
    let safe_fb_workers = compute_frostbite_safe_worker_count(&normalized_counts);

    let max_processor_count = logical_threads.clamp(4, 32);
    let min_free_processor_count = 0u32;
    let reserved_main_threads = if max_processor_count >= 8 { 2 } else { 1 };
    let worker_job_count = (max_processor_count - reserved_main_threads).clamp(2, 24);
    let scaled_jobs = (worker_job_count * 3) / 4;
    let parallel_dispatchers = scaled_jobs.clamp(2, 16);
    let cull_job_count = scaled_jobs.clamp(2, 16);

    FrostbiteThreadBudget {
        logical_threads,
        physical_cores,
        p_cores,
        e_cores,
        safe_fb_workers,
        max_processor_count,
        min_free_processor_count,
        worker_job_count,
        parallel_dispatchers,
        cull_job_count,
    }
}

pub fn parse_processor_core_counts_buffer(buf: &[u8]) -> HostCpuCoreCounts {
    let mut core_classes: Vec<u8> = Vec::new();
    let mut logical_threads = 0u32;

    let header_sz = std::mem::offset_of!(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Anonymous);
    let eff_class_off = header_sz + std::mem::offset_of!(PROCESSOR_RELATIONSHIP, EfficiencyClass);
    let group_count_off = header_sz + std::mem::offset_of!(PROCESSOR_RELATIONSHIP, GroupCount);
    let group_mask_off = header_sz + std::mem::offset_of!(PROCESSOR_RELATIONSHIP, GroupMask);
    let ga_sz = std::mem::size_of::<GROUP_AFFINITY>();
    let mask_off = std::mem::offset_of!(GROUP_AFFINITY, Mask);
    let mask_sz = std::mem::size_of::<usize>();

    let total = buf.len();
    let mut offset = 0usize;
    while offset + header_sz <= total {
        let rel = i32::from_ne_bytes([
            buf[offset],
            buf[offset + 1],
            buf[offset + 2],
            buf[offset + 3],
        ]);
        let rec_size = u32::from_ne_bytes([
            buf[offset + 4],
            buf[offset + 5],
            buf[offset + 6],
            buf[offset + 7],
        ]) as usize;
        if rec_size < header_sz || rec_size > total - offset {
            break;
        }
        if rel == RelationProcessorCore.0 && rec_size >= group_mask_off {
            let group_count = u16::from_ne_bytes([
                buf[offset + group_count_off],
                buf[offset + group_count_off + 1],
            ]) as usize;
            let needed = group_mask_off.saturating_add(group_count.saturating_mul(ga_sz));
            if rec_size >= needed {
                let eff_class = buf[offset + eff_class_off];
                core_classes.push(eff_class);
                for g in 0..group_count {
                    let ga_mask_off = offset + group_mask_off + g * ga_sz + mask_off;
                    if let Ok(bytes) = buf[ga_mask_off..ga_mask_off + mask_sz].try_into() {
                        let mask = usize::from_ne_bytes(bytes);
                        logical_threads += mask.count_ones();
                    }
                }
            }
        }
        offset += rec_size;
    }

    let physical_cores = core_classes.len() as u32;
    let (p_cores, e_cores) = if let (Some(&min_c), Some(&max_c)) =
        (core_classes.iter().min(), core_classes.iter().max())
    {
        if max_c > min_c {
            let p = core_classes.iter().filter(|&&c| c == max_c).count() as u32;
            let e = physical_cores.saturating_sub(p);
            (p, e)
        } else {
            (physical_cores, 0)
        }
    } else {
        (0, 0)
    };

    HostCpuCoreCounts {
        physical_cores,
        p_cores,
        e_cores,
        logical_threads,
    }
}

pub fn parse_processor_core_topology_buffer(buf: &[u8]) -> (u32, u32) {
    let counts = parse_processor_core_counts_buffer(buf);
    (counts.physical_cores, counts.logical_threads)
}

pub fn detect_host_cpu_core_counts() -> HostCpuCoreCounts {
    let mut counts = HostCpuCoreCounts {
        physical_cores: 0,
        p_cores: 0,
        e_cores: 0,
        logical_threads: 0,
    };

    unsafe {
        let mut req_len: u32 = 0;
        let _ = GetLogicalProcessorInformationEx(RelationProcessorCore, None, &mut req_len);
        if req_len > 0 && req_len < 1024 * 1024 {
            let mut buf = vec![0u8; req_len as usize];
            if GetLogicalProcessorInformationEx(
                RelationProcessorCore,
                Some(buf.as_mut_ptr() as *mut SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX),
                &mut req_len,
            )
            .is_ok()
            {
                counts = parse_processor_core_counts_buffer(&buf[..req_len as usize]);
            }
        }
    }

    if counts.logical_threads == 0 {
        counts.logical_threads = std::thread::available_parallelism()
            .map(|n| n.get() as u32)
            .unwrap_or(8);
    }
    if counts.physical_cores == 0 {
        counts.physical_cores = (counts.logical_threads / 2).max(1);
        counts.p_cores = counts.physical_cores;
        counts.e_cores = 0;
    }
    counts
}

pub fn detect_host_cpu_topology() -> (u32, u32) {
    let counts = detect_host_cpu_core_counts();
    (counts.physical_cores, counts.logical_threads)
}

pub fn build_managed_user_cfg_block(budget: &FrostbiteThreadBudget) -> String {
    // Frostbite 3 (BF1 Build 3779779) allocates fixed 8-slot per-worker pools in JobManager / render jobs:
    // setting Thread.ProcessorCount / MaxProcessorCount > 8 (e.g. 16 -> worker #15 / 0x0F) overflows the
    // per-worker pool array (0xC0000005 @ +0x8CE47E6). On Intel P+E hybrid CPUs, clamp strictly to
    // p_cores.clamp(4, 8) so Frostbite render workers stay on high-frequency P-cores without E-core stalls.
    let safe_fb_threads = budget.safe_fb_workers;
    let topology_note = if budget.p_cores > 0 && budget.e_cores > 0 {
        format!(
            "{}C/{}T, {}P+{}E hybrid -> {} P-core workers",
            budget.physical_cores,
            budget.logical_threads,
            budget.p_cores,
            budget.e_cores,
            safe_fb_threads
        )
    } else {
        format!("{}C/{}T", budget.physical_cores, budget.logical_threads)
    };
    format!(
        "{USER_CFG_MANAGED_BEGIN}\r\n\
// Auto-managed by BF1VRLauncher for host CPU ({topology_note}) — 100% visually lossless (Frostbite BF1 safe <=8 worker cap)\r\n\
Thread.ProcessorCount {safe_fb_threads}\r\n\
Thread.MaxProcessorCount {safe_fb_threads}\r\n\
Thread.MinFreeProcessorCount 0\r\n\
Thread.JobThreadPriority 0\r\n\
RenderDevice.RenderAheadLimit 1\r\n\
RenderDevice.Dx11Enable 1\r\n\
RenderDevice.Dx11Dot1Enable 1\r\n\
RenderDevice.Dx11Dot1RuntimeEnable 1\r\n\
{USER_CFG_MANAGED_END}"
    )
}

pub fn strip_managed_user_cfg_block(existing: &str) -> String {
    let newline = if existing.contains("\r\n") { "\r\n" } else { "\n" };
    let mut kept: Vec<&str> = Vec::new();
    let mut in_block = false;
    for line in existing.lines() {
        let trimmed = line.trim();
        if trimmed == USER_CFG_MANAGED_BEGIN {
            in_block = true;
            continue;
        }
        if in_block {
            if trimmed == USER_CFG_MANAGED_END {
                in_block = false;
            }
            continue;
        }
        kept.push(line);
    }
    while kept.last().is_some_and(|l| l.trim().is_empty()) {
        kept.pop();
    }
    while kept.first().is_some_and(|l| l.trim().is_empty()) {
        kept.remove(0);
    }
    if kept.is_empty() {
        String::new()
    } else {
        format!("{}{newline}", kept.join(newline))
    }
}

pub fn upsert_managed_user_cfg_for_cores(
    target_dir: &Path,
    counts: &HostCpuCoreCounts,
) -> Result<(), String> {
    let budget = compute_frostbite_thread_budget_for_cores(counts);
    let block = build_managed_user_cfg_block(&budget);
    let cfg_path = target_dir.join("user.cfg");
    let custom_part = fs::read_to_string(&cfg_path)
        .ok()
        .map(|raw| strip_managed_user_cfg_block(&raw))
        .unwrap_or_default();

    let final_text = if custom_part.trim().is_empty() {
        format!("{block}\r\n")
    } else {
        format!("{}\r\n\r\n{block}\r\n", custom_part.trim_end())
    };
    fs::write(&cfg_path, final_text)
        .map_err(|e| format!("写入多核优化 user.cfg 失败 {}: {e}", cfg_path.display()))
}

pub fn upsert_managed_user_cfg(
    target_dir: &Path,
    physical_cores: u32,
    logical_threads: u32,
) -> Result<(), String> {
    let counts = HostCpuCoreCounts {
        physical_cores,
        p_cores: physical_cores,
        e_cores: 0,
        logical_threads,
    };
    upsert_managed_user_cfg_for_cores(target_dir, &counts)
}

pub fn upsert_managed_user_cfg_for_host(target_dir: &Path) -> Result<(), String> {
    let counts = detect_host_cpu_core_counts();
    upsert_managed_user_cfg_for_cores(target_dir, &counts)
}

pub fn strip_or_remove_managed_user_cfg(target_dir: &Path) -> Result<(), String> {
    let cfg_path = target_dir.join("user.cfg");
    if !cfg_path.is_file() {
        return Ok(());
    }
    let raw = fs::read_to_string(&cfg_path)
        .map_err(|e| format!("读取 user.cfg 失败 {}: {e}", cfg_path.display()))?;
    if !raw.contains(USER_CFG_MANAGED_BEGIN) {
        return Ok(());
    }
    let remaining = strip_managed_user_cfg_block(&raw);
    if remaining.trim().is_empty() {
        fs::remove_file(&cfg_path)
            .map_err(|e| format!("清理托管 user.cfg 失败 {}: {e}", cfg_path.display()))?;
    } else {
        fs::write(&cfg_path, remaining)
            .map_err(|e| format!("还原自定义 user.cfg 失败 {}: {e}", cfg_path.display()))?;
    }
    Ok(())
}

pub fn compute_file_sha256_upper(path: &Path) -> Result<String, String> {
    let mut file = File::open(path)
        .map_err(|e| format!("无法打开校验文件 {}: {e}", path.display()))?;
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 65536];
    loop {
        let n = file
            .read(&mut buf)
            .map_err(|e| format!("读取校验文件失败 {}: {e}", path.display()))?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    let digest = hasher.finalize();
    let mut hex = String::with_capacity(64);
    for b in digest {
        use std::fmt::Write;
        let _ = write!(&mut hex, "{b:02X}");
    }
    Ok(hex)
}

/// Computes an integrity fingerprint for a file:
/// - Full SHA-256 for files <= 32 MB (`dbdata.dll`, `bf1bot.dll`, `2042LSX.dll`, `dinput8.dll`, etc.)
/// - Size + head/middle/tail 64 KB sampled SHA-256 (`FAST:...`) for huge files > 32 MB
///   (`BF1OFFLINE.exe`, `navigation.bf1pack`) so same-size mismatched executables are always caught quickly.
pub fn compute_file_fingerprint(path: &Path) -> Result<(u64, String), String> {
    const FULL_HASH_THRESHOLD: u64 = 32 * 1024 * 1024;
    const SAMPLE_CHUNK: usize = 65536;

    let meta = fs::metadata(path)
        .map_err(|e| format!("无法读取文件元数据 {}: {e}", path.display()))?;
    let len = meta.len();
    if len <= FULL_HASH_THRESHOLD {
        let sha = compute_file_sha256_upper(path)?;
        return Ok((len, sha));
    }

    let mut file = File::open(path)
        .map_err(|e| format!("无法打开采样校验文件 {}: {e}", path.display()))?;
    let mut hasher = Sha256::new();
    hasher.update(len.to_le_bytes());

    let mut buf = vec![0u8; SAMPLE_CHUNK];
    let offsets = [
        0u64,
        (len / 2).saturating_sub((SAMPLE_CHUNK / 2) as u64),
        len.saturating_sub(SAMPLE_CHUNK as u64),
    ];
    for off in offsets {
        file.seek(SeekFrom::Start(off))
            .map_err(|e| format!("定位采样校验文件失败 {}: {e}", path.display()))?;
        let mut read_total = 0usize;
        while read_total < SAMPLE_CHUNK {
            let n = file
                .read(&mut buf[read_total..])
                .map_err(|e| format!("读取采样校验文件失败 {}: {e}", path.display()))?;
            if n == 0 {
                break;
            }
            read_total += n;
        }
        hasher.update(&buf[..read_total]);
    }

    let digest = hasher.finalize();
    let mut hex = String::with_capacity(69);
    hex.push_str("FAST:");
    for b in digest {
        use std::fmt::Write;
        let _ = write!(&mut hex, "{b:02X}");
    }
    Ok((len, hex))
}

pub fn verify_runtime_bf1_exe(runtime_bf1: &Path) -> Result<(), String> {
    let meta = fs::metadata(runtime_bf1)
        .map_err(|e| format!("未找到运行依赖 runtime/bf1.exe: {e}"))?;
    if meta.len() != LEGACY_BF1_EXE_SIZE {
        return Err(format!(
            "运行依赖 runtime/bf1.exe 大小不匹配（当前 {} 字节，预期 {} 字节）。",
            meta.len(),
            LEGACY_BF1_EXE_SIZE
        ));
    }
    let hash = compute_file_sha256_upper(runtime_bf1)?;
    if hash != LEGACY_BF1_EXE_SHA256 {
        return Err(format!(
            "运行依赖 runtime/bf1.exe SHA-256 校验失败（实际 {hash}）。"
        ));
    }
    Ok(())
}

pub fn ensure_no_blocking_processes() -> Result<(), String> {
    let running = find_running_blocking_processes();
    if running.is_empty() {
        Ok(())
    } else {
        Err(format!(
            "检测到相关进程正在运行（{}），请先关闭游戏与反作弊程序后再操作。",
            running.join(", ")
        ))
    }
}

pub const PROFSAVE_VR_NORMALIZED_KEYS: &[(&str, &str)] = &[
    ("GstRender.Dx12Enabled", "0"),
    ("GstRender.FullscreenEnabled", "0"),
    ("GstRender.FullscreenMode", "1"),
    ("GstRender.VSyncEnabled", "0"),
    ("GstRender.HighDynamicRangeMode", "0"),
    ("GstRender.HdrEnable", "0"),
];

pub fn profsave_vr_backup_path(profile_path: &Path) -> PathBuf {
    let mut backup_os = profile_path.as_os_str().to_os_string();
    backup_os.push(".vr_bak");
    PathBuf::from(backup_os)
}

pub fn patch_profsave_vr_content(content: &str) -> (String, bool) {
    let line_ending = if content.contains("\r\n") { "\r\n" } else { "\n" };
    let mut changed = false;
    let mut seen = [false; 6];
    let mut lines: Vec<String> = Vec::new();

    for raw_line in content.lines() {
        let trimmed = raw_line.trim();
        let mut parts = trimmed.split_whitespace();
        let mut handled = false;
        if let (Some(key), Some(val)) = (parts.next(), parts.next()) {
            for (idx, (canon_key, target_val)) in PROFSAVE_VR_NORMALIZED_KEYS.iter().enumerate() {
                if key.eq_ignore_ascii_case(canon_key) {
                    seen[idx] = true;
                    handled = true;
                    if val.trim() != *target_val {
                        lines.push(format!("{canon_key} {target_val}"));
                        changed = true;
                    } else {
                        lines.push(raw_line.to_string());
                    }
                    break;
                }
            }
        }
        if !handled {
            lines.push(raw_line.to_string());
        }
    }

    for (idx, (canon_key, target_val)) in PROFSAVE_VR_NORMALIZED_KEYS.iter().enumerate() {
        if !seen[idx] {
            lines.push(format!("{canon_key} {target_val}"));
            changed = true;
        }
    }

    if !changed {
        return (content.to_string(), false);
    }

    let mut out = lines.join(line_ending);
    if content.ends_with('\n') || content.is_empty() {
        out.push_str(line_ending);
    }
    (out, true)
}

pub fn patch_profsave_dx12_to_dx11_content(content: &str) -> (String, bool) {
    patch_profsave_vr_content(content)
}

pub fn enforce_profsave_dx11(profile_path: &Path) -> Result<bool, String> {
    if !profile_path.is_file() {
        return Ok(false);
    }
    let content = fs::read_to_string(profile_path)
        .map_err(|e| format!("读取 PROFSAVE_profile 失败: {e}"))?;
    let (patched, changed) = patch_profsave_vr_content(&content);
    if !changed {
        return Ok(false);
    }

    let backup_path = profsave_vr_backup_path(profile_path);
    if !backup_path.exists() {
        fs::copy(profile_path, &backup_path)
            .map_err(|e| format!("备份 PROFSAVE_profile.vr_bak 失败: {e}"))?;
    }

    fs::write(profile_path, patched)
        .map_err(|e| format!("规范化 PROFSAVE_profile 为 VR 窗口化 DX11 失败: {e}"))?;
    Ok(true)
}

pub fn restore_profsave_from_vr_backup(profile_path: &Path) -> Result<bool, String> {
    let backup_path = profsave_vr_backup_path(profile_path);
    if !backup_path.is_file() {
        return Ok(false);
    }
    fs::copy(&backup_path, profile_path)
        .map_err(|e| format!("从 PROFSAVE_profile.vr_bak 还原画质配置失败: {e}"))?;
    fs::remove_file(&backup_path)
        .map_err(|e| format!("清理 PROFSAVE_profile.vr_bak 失败: {e}"))?;
    Ok(true)
}

pub fn register_dgpu_preferences_in_subkey(
    subkey: &str,
    vr_sandbox_dir: &Path,
) -> Result<Vec<String>, String> {
    let clean_dir = strip_verbatim_prefix(vr_sandbox_dir);
    let mut targets = vec![clean_dir.join("bf1.exe")];
    let offline_exe = clean_dir.join("BF1OFFLINE.exe");
    if offline_exe.is_file() {
        targets.push(offline_exe);
    }

    let hkcu = RegKey::predef(HKEY_CURRENT_USER);
    let (key, _) = hkcu
        .create_subkey(subkey)
        .map_err(|e| format!("打开或创建 Windows 高性能独显注册表项失败: {e}"))?;

    let mut written = Vec::new();
    for exe_path in targets {
        let value_name = exe_path.to_string_lossy().to_string();
        key.set_value(&value_name, &HIGH_PERF_GPU_PREFERENCE_VALUE)
            .map_err(|e| format!("写入高性能独显偏好失败 ({value_name}): {e}"))?;
        written.push(value_name);
    }
    Ok(written)
}

pub fn unregister_dgpu_preferences_in_subkey(
    subkey: &str,
    vr_sandbox_dir: &Path,
) -> Result<usize, String> {
    let clean_dir = strip_verbatim_prefix(vr_sandbox_dir);
    let hkcu = RegKey::predef(HKEY_CURRENT_USER);
    let Ok(key) = hkcu.open_subkey_with_flags(subkey, KEY_READ | KEY_WRITE) else {
        return Ok(0);
    };

    let mut removed = 0usize;
    for exe_name in ["bf1.exe", "BF1OFFLINE.exe"] {
        let value_name = clean_dir.join(exe_name).to_string_lossy().to_string();
        match key.delete_value(&value_name) {
            Ok(()) => removed += 1,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {}
            Err(e) => return Err(format!("清理高性能独显偏好失败 ({value_name}): {e}")),
        }
    }
    Ok(removed)
}

pub fn register_vr_sandbox_dgpu_preference(vr_sandbox_dir: &Path) -> Result<Vec<String>, String> {
    register_dgpu_preferences_in_subkey(USER_GPU_PREFERENCES_SUBKEY, vr_sandbox_dir)
}

pub fn unregister_vr_sandbox_dgpu_preference(vr_sandbox_dir: &Path) -> Result<usize, String> {
    unregister_dgpu_preferences_in_subkey(USER_GPU_PREFERENCES_SUBKEY, vr_sandbox_dir)
}

pub fn create_ntfs_junction(link: &Path, target: &Path) -> Result<(), String> {
    if link.exists() || is_reparse_point(link) {
        return Err(format!("联接点路径已存在: {}", link.display()));
    }
    if !target.is_dir() {
        return Err(format!("联接点目标目录不存在: {}", target.display()));
    }

    let link_str = link.to_string_lossy().to_string();
    let target_str = target.to_string_lossy().to_string();
    let output = Command::new("cmd")
        .args(["/C", "mklink", "/J", &link_str, &target_str])
        .creation_flags(CREATE_NO_WINDOW)
        .output()
        .map_err(|e| format!("执行 mklink /J 失败: {e}"))?;

    if !output.status.success() || !is_reparse_point(link) {
        let stderr = String::from_utf8_lossy(&output.stderr);
        let stdout = String::from_utf8_lossy(&output.stdout);
        return Err(format!(
            "创建 NTFS 目录联接失败（{} -> {}）: {} {}",
            link.display(),
            target.display(),
            stdout.trim(),
            stderr.trim()
        ));
    }
    Ok(())
}

pub fn remove_ntfs_junction_only(link: &Path) -> Result<(), String> {
    if !is_reparse_point(link) {
        return Err(format!(
            "安全拦截：{} 不是 NTFS 目录联接，已中止移除操作。",
            link.display()
        ));
    }
    // On Windows, std::fs::remove_dir invokes RemoveDirectoryW which detaches the junction
    // reparse point itself without deleting any files inside the target directory.
    fs::remove_dir(link).map_err(|e| format!("卸载目录联接失败 {}: {e}", link.display()))
}

fn is_forbidden_anticheat_name(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    lower.starts_with("eaanticheat") || lower == "preloader_l.dll"
}

fn copy_dir_recursive_excluding_anticheat(src: &Path, dst: &Path) -> Result<(), String> {
    fs::create_dir_all(dst)
        .map_err(|e| format!("创建目标目录失败 {}: {e}", dst.display()))?;
    let entries = fs::read_dir(src)
        .map_err(|e| format!("读取运行依赖目录失败 {}: {e}", src.display()))?;

    for entry_res in entries {
        let entry = entry_res.map_err(|e| format!("枚举运行依赖项失败: {e}"))?;
        let name_os = entry.file_name();
        let name = name_os.to_string_lossy();
        if is_forbidden_anticheat_name(&name) {
            continue;
        }
        let src_path = entry.path();
        let dst_path = dst.join(&name_os);
        let file_type = entry
            .file_type()
            .map_err(|e| format!("读取文件类型失败 {}: {e}", src_path.display()))?;

        if file_type.is_dir() {
            copy_dir_recursive_excluding_anticheat(&src_path, &dst_path)?;
        } else if file_type.is_file() {
            fs::copy(&src_path, &dst_path).map_err(|e| {
                format!(
                    "复制运行依赖文件失败 ({} -> {}): {e}",
                    src_path.display(),
                    dst_path.display()
                )
            })?;
        }
    }
    Ok(())
}

fn verify_and_strip_anticheat_in_vr_dir(vr_dir: &Path) -> Result<(), String> {
    let Ok(entries) = fs::read_dir(vr_dir) else {
        return Ok(());
    };
    for entry_res in entries {
        let entry = entry_res.map_err(|e| format!("扫描 VR 沙盒目录失败: {e}"))?;
        let name = entry.file_name().to_string_lossy().to_string();
        if is_forbidden_anticheat_name(&name) {
            let p = entry.path();
            if p.is_dir() && !is_reparse_point(&p) {
                fs::remove_dir_all(&p)
                    .map_err(|e| format!("清理残留反作弊目录失败 {}: {e}", p.display()))?;
            } else {
                fs::remove_file(&p)
                    .map_err(|e| format!("清理残留反作弊文件失败 {}: {e}", p.display()))?;
            }
        }
    }
    Ok(())
}

/// 18-pattern Zero-Residue Anti-Cheat Purity Audit on restored vanilla directory.
/// Returns all offending top-level filenames/directory names (empty = 100% clean).
pub fn audit_vanilla_purity(vanilla_dir: &Path) -> Result<Vec<String>, String> {
    let entries = fs::read_dir(vanilla_dir)
        .map_err(|e| format!("无法执行纯净度审计 {}: {e}", vanilla_dir.display()))?;

    let mut residues = Vec::new();
    for entry_res in entries {
        let entry = entry_res.map_err(|e| format!("审计枚举目录失败: {e}"))?;
        let name = entry.file_name().to_string_lossy().to_string();
        if is_mod_residue_name(&name) {
            residues.push(name);
        }
    }
    residues.sort();
    Ok(residues)
}

pub fn is_mod_residue_name(name: &str) -> bool {
    let lower = name.to_ascii_lowercase();
    const EXACT_PATTERNS: &[&str] = &[
        "dxgi.dll",
        "dinput8.dll",
        "d3d11.dll",
        "version.dll",
        "winmm.dll",
        "steam_appid.txt",
        "moddata",
        "plugins",
        "vr_logs",
        "dxgi.dll.old",
        "opengl32.dll",
        "dsound.dll",
        // Wave 8 Offline Multiplayer (BF1BotAI-Full) zero-residue patterns
        "bf1offline.exe",
        "bf1bot.dll",
        "2042lsx.dll",
        "navigation.bf1pack",
        "license_cache.txt",
        "bf1offline.db",
        "_fuck_ea_app.reg",
    ];
    if EXACT_PATTERNS.contains(&lower.as_str()) {
        return true;
    }
    if lower.starts_with("xinput") && lower.ends_with(".dll") {
        return true;
    }
    if lower.starts_with("bf1vr")
        || lower.starts_with("bf1bot_")
        || lower.starts_with("_bf1_ai_")
    {
        return true;
    }
    if lower.ends_with(".log")
        || lower.ends_with(".asi")
        || lower.ends_with(".fbmod")
        || lower.ends_with(".vr_bak")
    {
        return true;
    }
    false
}

/// Clean any accidental offline MP files out of a restored vanilla game directory,
/// safely backing up `config.txt` (user credentials) outside the game dir and restoring
/// original `dbdata.dll` if an `_bf1_ai_online_backup/dbdata.dll` snapshot exists.
pub fn cleanup_offline_mp_residue_preserving_config(
    target_dir: &Path,
    config_backup_dest: Option<&Path>,
) -> Result<(), String> {
    if !target_dir.is_dir() {
        return Ok(());
    }

    // 1. Preserve user's config.txt credentials safely outside the vanilla directory if present
    let cfg_src = target_dir.join("config.txt");
    if cfg_src.is_file() {
        if let Some(backup_dst) = config_backup_dest {
            if let Some(parent) = backup_dst.parent() {
                let _ = fs::create_dir_all(parent);
            }
            let _ = fs::copy(&cfg_src, backup_dst);
        }
    }

    // 2. Restore original online dbdata.dll if an online backup snapshot exists
    let online_bak_dbdata = target_dir.join("_bf1_ai_online_backup").join("dbdata.dll");
    if online_bak_dbdata.is_file() {
        fs::copy(&online_bak_dbdata, target_dir.join("dbdata.dll"))
            .map_err(|e| format!("还原原版 dbdata.dll 失败: {e}"))?;
    }

    // 3. Remove offline MP files & _bf1_ai_* helper directories (never deleting non-mod files)
    let entries = fs::read_dir(target_dir)
        .map_err(|e| format!("扫描待清理目录失败 {}: {e}", target_dir.display()))?;
    for entry_res in entries {
        let entry = entry_res.map_err(|e| format!("枚举目录项失败: {e}"))?;
        let name = entry.file_name().to_string_lossy().to_string();
        let lower = name.to_ascii_lowercase();
        let is_offline_mp_artifact = matches!(
            lower.as_str(),
            "bf1offline.exe"
                | "bf1bot.dll"
                | "dinput8.dll"
                | "2042lsx.dll"
                | "navigation.bf1pack"
                | "license_cache.txt"
                | "bf1offline.db"
                | "_fuck_ea_app.reg"
        ) || lower.starts_with("bf1bot_")
            || lower.starts_with("_bf1_ai_");

        if is_offline_mp_artifact {
            let p = entry.path();
            if p.is_dir() && !is_reparse_point(&p) {
                fs::remove_dir_all(&p)
                    .map_err(|e| format!("清理离线目录失败 {}: {e}", p.display()))?;
            } else if p.is_dir() && is_reparse_point(&p) {
                let _ = remove_ntfs_junction_only(&p);
            } else if p.exists() {
                fs::remove_file(&p)
                    .map_err(|e| format!("清理离线文件失败 {}: {e}", p.display()))?;
            }
        }
    }
    Ok(())
}

fn ensure_bf1vr_ini_present(target_dir: &Path, mod_ini: Option<&Path>) -> Result<(), String> {
    let dst_ini = target_dir.join("bf1vr.ini");
    if dst_ini.is_file() {
        return Ok(());
    }
    if let Some(src_ini) = mod_ini {
        if src_ini.is_file() {
            fs::copy(src_ini, &dst_ini)
                .map_err(|e| format!("复制默认 bf1vr.ini 失败: {e}"))?;
            return Ok(());
        }
    }
    let default_text = default_bf1vr_ini_content(&VrUserConfig::default());
    fs::write(&dst_ini, default_text).map_err(|e| format!("生成默认 bf1vr.ini 失败: {e}"))
}

pub fn install_vr_mode_for_dir(
    game_dir: &Path,
    payload: &PayloadPaths,
    profsave_path: Option<&Path>,
) -> Result<String, String> {
    install_vr_mode_impl(game_dir, payload, profsave_path, false, true)
}

pub(crate) fn install_vr_mode_impl(
    game_dir: &Path,
    payload: &PayloadPaths,
    profsave_path: Option<&Path>,
    skip_process_check: bool,
    verify_runtime_hash: bool,
) -> Result<String, String> {
    if !skip_process_check {
        ensure_no_blocking_processes()?;
    }

    if !payload.mod_dxgi.is_file() {
        return Err("未找到模组文件 mod/dxgi.dll，请确认安装包完整。".to_string());
    }
    if !payload.runtime_bf1_exe.is_file() {
        return Err("未找到运行依赖 runtime/bf1.exe，请确认安装包完整。".to_string());
    }

    let vr_dir = sibling_vr_dir(game_dir)
        .ok_or_else(|| "无法解析 VR 沙盒目录路径。".to_string())?;
    let vanilla_dir = sibling_vanilla_dir(game_dir)
        .ok_or_else(|| "无法解析原版备份目录路径。".to_string())?;

    // Case A: game_dir is ALREADY an NTFS Junction pointing to an external sandbox
    // (e.g., an existing custom BF1_Legacy folder). Update dxgi.dll in place without breaking it.
    if is_reparse_point(game_dir) {
        if let Some(target) = resolve_junction_target(game_dir) {
            let is_external_sandbox = !target
                .to_string_lossy()
                .eq_ignore_ascii_case(&vr_dir.to_string_lossy());
            if is_external_sandbox && target.is_dir() {
                fs::copy(&payload.mod_dxgi, target.join("dxgi.dll"))
                    .map_err(|e| format!("更新 VR 沙盒 dxgi.dll 失败: {e}"))?;
                ensure_bf1vr_ini_present(&target, payload.mod_ini.as_deref())?;
                upsert_managed_user_cfg_for_host(&target)?;
                let _ = register_vr_sandbox_dgpu_preference(&target);
                let dx11_patched = match profsave_path {
                    Some(p) => enforce_profsave_dx11(p)?,
                    None => false,
                };
                return Ok(if dx11_patched {
                    "已更新现有 VR 沙盒模组，并自动规范化 DX11/窗口化配置。".to_string()
                } else {
                    "已更新现有 VR 沙盒模组（dxgi.dll 已同步至最新版本）。".to_string()
                });
            }
        }
    }

    // Standard installation path: strictly verify legacy runtime/bf1.exe before touching directories
    if verify_runtime_hash {
        verify_runtime_bf1_exe(&payload.runtime_bf1_exe)?;
    }

    // Case B: Standalone BF1OFFLINE.exe sandbox directory (no EAAC) — deploy runtime/bf1.exe + mod/dxgi.dll + bf1vr.ini in place
    if game_dir.is_dir()
        && !is_reparse_point(game_dir)
        && game_dir.join("BF1OFFLINE.exe").is_file()
        && !game_dir.join("EAAntiCheat.GameServiceLauncher.exe").exists()
    {
        copy_dir_recursive_excluding_anticheat(&payload.runtime_dir, game_dir)?;
        fs::copy(&payload.mod_dxgi, game_dir.join("dxgi.dll"))
            .map_err(|e| format!("复制 mod/dxgi.dll 至离线沙盒失败: {e}"))?;
        ensure_bf1vr_ini_present(game_dir, payload.mod_ini.as_deref())?;
        upsert_managed_user_cfg_for_host(game_dir)?;
        verify_and_strip_anticheat_in_vr_dir(game_dir)?;
        let _ = register_vr_sandbox_dgpu_preference(game_dir);
        let dx11_patched = match profsave_path {
            Some(p) => enforce_profsave_dx11(p)?,
            None => false,
        };
        return Ok(if dx11_patched {
            "已向离线沙盒部署 VR 模组与战役运行依赖，并自动规范化 DX11/窗口化配置。".to_string()
        } else {
            "已向离线沙盒部署 VR 模组与战役运行依赖（支持单人战役与离线多人双启动）。".to_string()
        });
    }

    let _ = disarm_ea_igo_shared_memory_best_effort();

    let platform = detect_platform(game_dir);

    // 1. If game_dir is a normal directory (not Junction), remove accidental manual drop-ins and rename -> Battlefield 1_Vanilla
    if game_dir.is_dir() && !is_reparse_point(game_dir) {
        for accidental in ["dxgi.dll", "bf1vr.ini"] {
            let p = game_dir.join(accidental);
            if p.is_file() {
                let _ = fs::remove_file(&p);
            }
        }
        if !vanilla_dir.exists() {
            fs::rename(game_dir, &vanilla_dir).map_err(|e| {
                format!(
                    "将原版目录重命名为 {} 失败（请确认游戏与 Steam/EA App 未占用该目录）: {e}",
                    vanilla_dir.display()
                )
            })?;
        } else {
            return Err(format!(
                "检测到 {} 与 {} 同时存在，请先手动确认目录状态以避免覆盖。",
                game_dir.display(),
                vanilla_dir.display()
            ));
        }
    }

    if !vanilla_dir.is_dir() || is_reparse_point(&vanilla_dir) {
        return Err(format!(
            "未找到有效原版目录 {}，无法建立零拷贝 VR 沙盒。",
            vanilla_dir.display()
        ));
    }

    // 2. Create / update sibling Battlefield 1_VR with 0-byte NTFS Junctions for heavy assets
    fs::create_dir_all(&vr_dir)
        .map_err(|e| format!("创建 VR 沙盒目录 {} 失败: {e}", vr_dir.display()))?;

    for heavy in HEAVY_VANILLA_SUBDIRS {
        let src_heavy = vanilla_dir.join(heavy);
        let dst_heavy = vr_dir.join(heavy);
        if src_heavy.is_dir() && !dst_heavy.exists() && !is_reparse_point(&dst_heavy) {
            create_ntfs_junction(&dst_heavy, &src_heavy)?;
        }
    }

    // 3. Copy runtime/* (including runtime/Core/*), mod/dxgi.dll, optional bf1vr.ini, EAStore.ini, steam_appid.txt
    copy_dir_recursive_excluding_anticheat(&payload.runtime_dir, &vr_dir)?;
    fs::copy(&payload.mod_dxgi, vr_dir.join("dxgi.dll"))
        .map_err(|e| format!("复制 mod/dxgi.dll 至 VR 沙盒失败: {e}"))?;
    ensure_bf1vr_ini_present(&vr_dir, payload.mod_ini.as_deref())?;
    upsert_managed_user_cfg_for_host(&vr_dir)?;

    let ea_store_src = vanilla_dir.join("EAStore.ini");
    if ea_store_src.is_file() {
        let _ = fs::copy(&ea_store_src, vr_dir.join("EAStore.ini"));
    }

    if platform == "Steam" {
        fs::write(vr_dir.join("steam_appid.txt"), format!("{BF1_STEAM_APP_ID}\n"))
            .map_err(|e| format!("写入 steam_appid.txt 失败: {e}"))?;
    }

    verify_and_strip_anticheat_in_vr_dir(&vr_dir)?;

    // 4. Mount Battlefield 1 -> Battlefield 1_VR NTFS Junction if not already mounted
    if !game_dir.exists() && !is_reparse_point(game_dir) {
        create_ntfs_junction(game_dir, &vr_dir)?;
    }

    // 4b. Pre-register high-performance dGPU preference for VR sandbox executables (HKCU, zero admin)
    let _ = register_vr_sandbox_dgpu_preference(&vr_dir);

    // 5. Enforce VR-safe DX11/Windowed/NoVSync/NoHDR in PROFSAVE_profile (with lossless .vr_bak)
    let dx11_patched = match profsave_path {
        Some(p) => enforce_profsave_dx11(p)?,
        None => false,
    };

    Ok(if dx11_patched {
        "VR 模式安装完成（零拷贝沙盒已挂载，已自动规范化 DX11/窗口化并绑定高性能独显）。"
            .to_string()
    } else {
        "VR 模式安装完成（零拷贝沙盒已挂载，可直接启动游戏）。".to_string()
    })
}

pub fn remount_existing_vr_sandbox(
    game_dir: &Path,
    profsave_path: Option<&Path>,
    skip_process_check: bool,
) -> Result<String, String> {
    if !skip_process_check {
        ensure_no_blocking_processes()?;
    }

    let vr_dir = sibling_vr_dir(game_dir)
        .ok_or_else(|| "无法解析 VR 沙盒目录路径。".to_string())?;
    let vanilla_dir = sibling_vanilla_dir(game_dir)
        .ok_or_else(|| "无法解析原版备份目录路径。".to_string())?;

    if !vr_dir.is_dir() || !is_legacy_vr_dir(&vr_dir) {
        return Err("未找到已安装的 VR 沙盒目录，请先安装 VR 模式。".to_string());
    }

    if game_dir.is_dir() && !is_reparse_point(game_dir) {
        if vanilla_dir.exists() {
            return Err("检测到原版备份目录已存在，无法直接重挂载。".to_string());
        }
        fs::rename(game_dir, &vanilla_dir)
            .map_err(|e| format!("重命名原版目录失败: {e}"))?;
    }

    if !game_dir.exists() && !is_reparse_point(game_dir) {
        create_ntfs_junction(game_dir, &vr_dir)?;
    }

    if let Some(p) = profsave_path {
        let _ = enforce_profsave_dx11(p)?;
    }
    let _ = upsert_managed_user_cfg_for_host(&vr_dir);
    let _ = register_vr_sandbox_dgpu_preference(&vr_dir);

    Ok("已切换至 VR 模式。".to_string())
}

pub fn restore_vanilla_mode_for_dir(game_dir: &Path) -> Result<String, String> {
    let profsave = crate::detector::profsave_profile_path();
    restore_vanilla_mode_impl(game_dir, profsave.as_deref(), false)
}

pub(crate) fn restore_vanilla_mode_impl(
    game_dir: &Path,
    profsave_path: Option<&Path>,
    skip_process_check: bool,
) -> Result<String, String> {
    if !skip_process_check {
        ensure_no_blocking_processes()?;
    }

    let vanilla_dir = sibling_vanilla_dir(game_dir)
        .ok_or_else(|| "无法解析原版备份目录路径。".to_string())?;

    if !is_reparse_point(game_dir) {
        return Err("当前游戏目录不是 VR 联接点，无需还原。".to_string());
    }
    if !vanilla_dir.is_dir() || is_reparse_point(&vanilla_dir) {
        return Err(format!(
            "安全拦截：未找到真实的原版备份目录 {}，已取消卸载。",
            vanilla_dir.display()
        ));
    }

    let active_vr_target = resolve_junction_target(game_dir);

    remove_ntfs_junction_only(game_dir)?;
    fs::rename(&vanilla_dir, game_dir).map_err(|e| {
        format!(
            "恢复原版目录名称失败（{} -> {}）: {e}",
            vanilla_dir.display(),
            game_dir.display()
        )
    })?;

    // Clean any accidental offline MP files out of the restored vanilla directory,
    // preserving config.txt credentials safely in launcher data dir before running purity audit.
    let cfg_backup = crate::config::launcher_data_dir().join("offline_mp_config_backup.txt");
    cleanup_offline_mp_residue_preserving_config(game_dir, Some(&cfg_backup))?;
    strip_or_remove_managed_user_cfg(game_dir)?;

    // Losslessly restore player's original PROFSAVE_profile (DX12 / Fullscreen / VSync / HDR) from .vr_bak
    if let Some(p) = profsave_path {
        let _ = restore_profsave_from_vr_backup(p)?;
    }

    // Zero-residue cleanup of HKCU high-performance dGPU registry values for VR sandbox executables
    if let Some(target_dir) = active_vr_target.as_deref() {
        let _ = unregister_vr_sandbox_dgpu_preference(target_dir);
    }
    if let Some(vr_dir) = sibling_vr_dir(game_dir) {
        let same_as_target = active_vr_target.as_ref().is_some_and(|t| {
            t.to_string_lossy()
                .eq_ignore_ascii_case(&vr_dir.to_string_lossy())
        });
        if !same_as_target {
            let _ = unregister_vr_sandbox_dgpu_preference(&vr_dir);
        }
    }

    // Restore HKLM Origin\ClientPath if Offline MP had set it to sdiagnhost.exe (skipped in isolated tests)
    if !skip_process_check {
        let _ = crate::offline_mp::restore_origin_client_path_if_bypassed_best_effort(true);
    }

    let residues = audit_vanilla_purity(game_dir)?;
    if !residues.is_empty() {
        return Err(format!(
            "原版目录已还原，但纯净度审计检测到意外残留文件：{}，请先手动清理后再进入在线联机！",
            residues.join(", ")
        ));
    }

    Ok("已恢复纯净官方原版，可安全进行在线联机。".to_string())
}

/// Disarm EA App / Origin In-Game Overlay shared configuration (`IGOSharedMemFileMap`)
/// right before launching `bf1.exe` or `BF1OFFLINE.exe`.
/// Zeroing bytes `[0..3]` (`enableIGO`, `enableIGOLog`, `enableIGODebugMenu`, `enableIGOAPI`)
/// causes `IGO64.dll` DllMain to exit immediately ("IGO disabled for this process")
/// without hooking DXGI/XInput/CreateProcess or infecting child `vrmonitor.exe` processes.
pub fn disarm_ea_igo_shared_memory_best_effort() -> bool {
    const FILE_MAP_READ_WRITE: u32 = 0x0004 | 0x0002;
    #[link(name = "kernel32")]
    extern "system" {
        fn OpenFileMappingA(dwDesiredAccess: u32, bInheritHandle: i32, lpName: *const u8) -> *mut core::ffi::c_void;
        fn MapViewOfFile(
            hFileMappingObject: *mut core::ffi::c_void,
            dwDesiredAccess: u32,
            dwFileOffsetHigh: u32,
            dwFileOffsetLow: u32,
            dwNumberOfBytesToMap: usize,
        ) -> *mut u8;
        fn UnmapViewOfFile(lpBaseAddress: *const core::ffi::c_void) -> i32;
        fn CloseHandle(hObject: *mut core::ffi::c_void) -> i32;
    }

    unsafe {
        let h_map = OpenFileMappingA(FILE_MAP_READ_WRITE, 0, b"IGOSharedMemFileMap\0".as_ptr());
        if h_map.is_null() {
            return false;
        }
        let mut changed = false;
        let view = MapViewOfFile(h_map, FILE_MAP_READ_WRITE, 0, 0, 4);
        if !view.is_null() {
            for i in 0..4usize {
                let p = view.add(i);
                if core::ptr::read_volatile(p) != 0 {
                    core::ptr::write_volatile(p, 0);
                    changed = true;
                }
            }
            core::sync::atomic::fence(core::sync::atomic::Ordering::SeqCst);
            let _ = UnmapViewOfFile(view as *const core::ffi::c_void);
        }
        let _ = CloseHandle(h_map);
        changed
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EaReadinessDecision {
    Ready { settle_ms: u64 },
    WaitingForProcess,
    WaitingForLsxService,
    WaitingForSessionAuth,
    RetryDesktopFallback,
}

pub fn evaluate_ea_cold_start_readiness(
    snap: &EaAppReadinessSnapshot,
    elapsed_ms: u64,
    cold_started: bool,
) -> EaReadinessDecision {
    if !cold_started {
        if snap.is_ea_desktop_running()
            && (snap.lsx_port_ready || (snap.ea_cef_running && snap.any_ea_desktop_listener_ready))
        {
            if snap.session_auth_state == EaSessionAuthState::AwaitingAuth {
                return EaReadinessDecision::WaitingForSessionAuth;
            }
            return EaReadinessDecision::Ready { settle_ms: 0 };
        }
        if snap.is_ea_desktop_running() {
            return EaReadinessDecision::WaitingForLsxService;
        }
        return EaReadinessDecision::WaitingForProcess;
    }

    if snap.is_ea_desktop_running() && snap.lsx_port_ready {
        match snap.session_auth_state {
            EaSessionAuthState::Authenticated => {
                return EaReadinessDecision::Ready {
                    settle_ms: EA_COLD_START_SETTLE_MS,
                };
            }
            EaSessionAuthState::AwaitingAuth => {
                return EaReadinessDecision::WaitingForSessionAuth;
            }
            EaSessionAuthState::Unknown => {
                if (snap.ea_cef_running && elapsed_ms >= EA_COLD_START_UNKNOWN_AUTH_MIN_MS)
                    || elapsed_ms >= 10_000
                {
                    return EaReadinessDecision::Ready { settle_ms: 2_500 };
                }
                return EaReadinessDecision::WaitingForSessionAuth;
            }
        }
    }

    if snap.is_ea_desktop_running()
        && snap.ea_cef_running
        && snap.any_ea_desktop_listener_ready
        && elapsed_ms >= EA_COLD_START_ALT_PORT_FALLBACK_MS
    {
        if snap.session_auth_state == EaSessionAuthState::AwaitingAuth {
            return EaReadinessDecision::WaitingForSessionAuth;
        }
        return EaReadinessDecision::Ready {
            settle_ms: EA_COLD_START_SETTLE_MS,
        };
    }

    if snap.is_ea_desktop_running() {
        return EaReadinessDecision::WaitingForLsxService;
    }

    if !snap.is_any_ea_bootstrapper_running() && elapsed_ms >= EA_COLD_START_FALLBACK_RETRY_MS {
        return EaReadinessDecision::RetryDesktopFallback;
    }

    EaReadinessDecision::WaitingForProcess
}

fn try_shell_execute_ea_app(exe_path: &Path, work_dir: Option<&Path>) -> Result<(), String> {
    let mut exe_wide: Vec<u16> = exe_path.as_os_str().to_string_lossy().encode_utf16().collect();
    exe_wide.push(0);

    let dir_wide: Option<Vec<u16>> = work_dir.map(|d| {
        let mut wbuf: Vec<u16> = d.as_os_str().to_string_lossy().encode_utf16().collect();
        wbuf.push(0);
        wbuf
    });

    unsafe {
        let hr = CoInitializeEx(None, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        let should_uninit = hr.is_ok();
        struct ComGuard(bool);
        impl Drop for ComGuard {
            fn drop(&mut self) {
                if self.0 {
                    unsafe {
                        CoUninitialize();
                    }
                }
            }
        }
        let _com_guard = ComGuard(should_uninit);

        let mut sei = SHELLEXECUTEINFOW {
            cbSize: std::mem::size_of::<SHELLEXECUTEINFOW>() as u32,
            fMask: SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI,
            lpVerb: w!("open"),
            lpFile: PCWSTR(exe_wide.as_ptr()),
            lpDirectory: dir_wide
                .as_ref()
                .map(|v| PCWSTR(v.as_ptr()))
                .unwrap_or(PCWSTR::null()),
            nShow: SW_SHOWNORMAL.0,
            ..Default::default()
        };
        ShellExecuteExW(&mut sei)
            .map_err(|e| format!("ShellExecuteExW({}) 失败: {e}", exe_path.display()))
    }
}

pub fn spawn_ea_app_executable(exe_path: &Path) -> Result<(), String> {
    if !exe_path.is_file() {
        return Err(format!("EA App 可执行文件不存在: {}", exe_path.display()));
    }
    let work_dir = exe_path.parent().filter(|p| p.is_dir());

    if try_shell_execute_ea_app(exe_path, work_dir).is_ok() {
        crate::offline_mp::append_deploy_log(
            "INFO",
            "EaBoot",
            &format!("Spawned {} via ShellExecuteExW(open, SW_SHOWNORMAL)", exe_path.display()),
        );
        return Ok(());
    }

    let mut cmd = Command::new(exe_path);
    if let Some(dir) = work_dir {
        cmd.current_dir(dir);
    }
    cmd.stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .creation_flags(CREATE_NEW_PROCESS_GROUP)
        .spawn()
        .map_err(|e| format!("拉起 EA App ({}) 失败: {e}", exe_path.display()))?;
    crate::offline_mp::append_deploy_log(
        "INFO",
        "EaBoot",
        &format!("Spawned {} via Command::spawn fallback", exe_path.display()),
    );
    Ok(())
}

/// Ensures EA App (`EADesktop.exe`) is running, listening on local LSX IPC (`3216`/`3217`, IPv4 or IPv6),
/// and authenticated before launching `bf1.exe`, `BF1OFFLINE.exe`, or handing off via Steam.
/// Returns `Ok(true)` if EA App was cold-started by the launcher, or `Ok(false)` if already ready.
pub fn ensure_ea_app_running_and_ready<F>(platform: &str, mut on_status: F) -> Result<bool, String>
where
    F: FnMut(&str, &str),
{
    on_status("ea_check", "正在检测 EA App 运行状态…");
    let initial = probe_ea_app_readiness();
    let initial_decision = evaluate_ea_cold_start_readiness(&initial, 0, false);
    if matches!(initial_decision, EaReadinessDecision::Ready { .. }) {
        crate::offline_mp::append_deploy_log(
            "INFO",
            "EaBoot",
            &format!(
                "EA App already ready (pids={:?}, lsx={}, auth={:?})",
                initial.ea_desktop_pids, initial.lsx_port_ready, initial.session_auth_state
            ),
        );
        return Ok(false);
    }

    let executables = discover_ea_app_executables();
    let mut did_spawn_ea = false;

    if !initial.is_ea_desktop_running() && !initial.is_any_ea_bootstrapper_running() {
        let Some(launch_exe) = executables.preferred_launch_exe() else {
            if platform == "Steam" {
                return Ok(false);
            }
            return Err(
                "未检测到 EA App（EALauncher.exe / EADesktop.exe），请先安装 EA App 后再启动战地风云 1 VR。"
                    .to_string(),
            );
        };
        on_status(
            "ea_starting",
            "未检测到 EA App，正在自动拉起 EA App 并等待就绪…",
        );
        spawn_ea_app_executable(launch_exe)?;
        did_spawn_ea = true;
    } else if matches!(initial_decision, EaReadinessDecision::WaitingForSessionAuth) {
        on_status(
            "ea_auth_wait",
            "检测到 EA App 正在登录，正在等待自动登录与游戏授权库就绪（如弹出登录窗口请先登录）…",
        );
    } else {
        on_status(
            "ea_waiting",
            "检测到 EA App 正在启动，正在等待本地授权服务就绪…",
        );
    }

    let start = Instant::now();
    let timeout = Duration::from_millis(EA_COLD_START_TIMEOUT_MS);
    let poll_interval = Duration::from_millis(EA_COLD_START_POLL_INTERVAL_MS);
    let mut desktop_fallback_tried = false;
    let mut last_stage = if did_spawn_ea { "ea_starting" } else { "ea_waiting" };

    while start.elapsed() < timeout {
        std::thread::sleep(poll_interval);
        let elapsed_ms = start.elapsed().as_millis() as u64;
        let snap = probe_ea_app_readiness();

        match evaluate_ea_cold_start_readiness(&snap, elapsed_ms, true) {
            EaReadinessDecision::Ready { settle_ms } => {
                crate::offline_mp::append_deploy_log(
                    "INFO",
                    "EaBoot",
                    &format!(
                        "EA App became ready in {}ms (pids={:?}, lsx={}, cef={}, auth={:?}, settle={}ms)",
                        elapsed_ms,
                        snap.ea_desktop_pids,
                        snap.lsx_port_ready,
                        snap.ea_cef_running,
                        snap.session_auth_state,
                        settle_ms
                    ),
                );
                if settle_ms > 0 {
                    on_status("ea_settling", "EA App 授权服务已就绪，正在完成启动前准备…");
                    std::thread::sleep(Duration::from_millis(settle_ms));
                }
                return Ok(did_spawn_ea);
            }
            EaReadinessDecision::WaitingForLsxService => {
                if last_stage != "ea_lsx_wait" {
                    on_status(
                        "ea_lsx_wait",
                        "EA App 已启动，正在等待本地授权服务就绪（如弹出登录窗口请先登录）…",
                    );
                    last_stage = "ea_lsx_wait";
                }
            }
            EaReadinessDecision::WaitingForSessionAuth => {
                if last_stage != "ea_auth_wait" {
                    on_status(
                        "ea_auth_wait",
                        "EA App 已启动，正在等待自动登录与游戏授权库加载完成（如弹出登录窗口请先登录）…",
                    );
                    last_stage = "ea_auth_wait";
                }
            }
            EaReadinessDecision::RetryDesktopFallback => {
                if !desktop_fallback_tried {
                    desktop_fallback_tried = true;
                    if let Some(desktop_exe) = executables.fallback_desktop_exe() {
                        crate::offline_mp::append_deploy_log(
                            "WARN",
                            "EaBoot",
                            &format!(
                                "EALauncher/EALaunchHelper exited without EADesktop after {}ms; falling back to {}",
                                elapsed_ms,
                                desktop_exe.display()
                            ),
                        );
                        on_status(
                            "ea_retry_desktop",
                            "正在直接拉起 EADesktop.exe 并等待服务就绪…",
                        );
                        last_stage = "ea_retry_desktop";
                        let _ = spawn_ea_app_executable(desktop_exe);
                        did_spawn_ea = true;
                    }
                }
            }
            EaReadinessDecision::WaitingForProcess => {}
        }
    }

    let final_snap = probe_ea_app_readiness();
    crate::offline_mp::append_deploy_log(
        "ERROR",
        "EaBoot",
        &format!(
            "EA App cold-start timed out after {}ms (pids={:?}, launcher={}, helper={}, cef={}, lsx={}, auth={:?})",
            EA_COLD_START_TIMEOUT_MS,
            final_snap.ea_desktop_pids,
            final_snap.ea_launcher_running,
            final_snap.ea_launch_helper_running,
            final_snap.ea_cef_running,
            final_snap.lsx_port_ready,
            final_snap.session_auth_state
        ),
    );
    if final_snap.is_ea_desktop_running() {
        Err(
            "EA App 已自动拉起，但等待自动登录或本地授权服务就绪超时（可能正在更新或等待登录/二次验证）。请在 EA App 窗口完成登录后重新点击启动。"
                .to_string(),
        )
    } else {
        Err(
            "已尝试自动拉起 EA App，但超时未能检测到 EADesktop.exe 进程，请检查 EA App 安装是否完整或手动打开 EA App 后重试。"
                .to_string(),
        )
    }
}

pub fn launch_vr_game_for_dir(
    game_dir: &Path,
    payload: Option<&PayloadPaths>,
    profsave_path: Option<&Path>,
) -> Result<String, String> {
    launch_vr_game_for_dir_with_progress(game_dir, payload, profsave_path, |_, _| {})
}

pub fn sync_vr_mod_dxgi_if_outdated(
    sandbox_dir: &Path,
    payload: Option<&PayloadPaths>,
) -> Result<bool, String> {
    let Some(p) = payload else {
        return Ok(false);
    };
    if !p.mod_dxgi.is_file() {
        return Ok(false);
    }
    let dst = sandbox_dir.join("dxgi.dll");
    if dst.is_file() {
        let src_len = fs::metadata(&p.mod_dxgi)
            .map_err(|e| format!("读取模组源文件信息失败 {}: {e}", p.mod_dxgi.display()))?
            .len();
        let dst_len = fs::metadata(&dst)
            .map_err(|e| format!("读取沙盒 dxgi.dll 信息失败 {}: {e}", dst.display()))?
            .len();
        if src_len == dst_len {
            let src_sha = compute_file_sha256_upper(&p.mod_dxgi)?;
            let dst_sha = compute_file_sha256_upper(&dst)?;
            if src_sha == dst_sha {
                return Ok(false);
            }
        }
    }
    fs::copy(&p.mod_dxgi, &dst)
        .map_err(|e| format!("同步最新 mod/dxgi.dll 至 {} 失败: {e}", dst.display()))?;
    Ok(true)
}

pub fn launch_vr_game_for_dir_with_progress<F>(
    game_dir: &Path,
    payload: Option<&PayloadPaths>,
    profsave_path: Option<&Path>,
    mut on_status: F,
) -> Result<String, String>
where
    F: FnMut(&str, &str),
{
    let running = find_running_blocking_processes();
    if !running.is_empty() {
        return Ok(format!(
            "检测到游戏进程已在运行中（{}），无需重复启动。",
            running.join(", ")
        ));
    }

    let mode = detect_install_mode(game_dir);
    if mode == "Uninstalled" {
        let p = payload.ok_or_else(|| {
            "尚未安装 VR 模式，且启动器同目录缺少 mod/dxgi.dll 或 runtime/bf1.exe。".to_string()
        })?;
        on_status("installing", "正在安装 VR 沙盒并配置 DirectX 11…");
        install_vr_mode_for_dir(game_dir, p, profsave_path)?;
    } else if mode == "VanillaOnline" {
        on_status("mounting", "正在切换至 VR 沙盒并核验配置…");
        if let Some(p) = payload {
            install_vr_mode_for_dir(game_dir, p, profsave_path)?;
        } else {
            remount_existing_vr_sandbox(game_dir, profsave_path, false)?;
        }
    } else {
        if let Some(p) = profsave_path {
            let _ = enforce_profsave_dx11(p)?;
        }
        if let Some(vr_sandbox) = resolve_active_vr_sandbox_dir(game_dir) {
            if sync_vr_mod_dxgi_if_outdated(&vr_sandbox, payload)? {
                on_status("updating_mod", "检测到新版模组，已自动同步最新 dxgi.dll…");
            }
            let _ = register_vr_sandbox_dgpu_preference(&vr_sandbox);
        }
    }

    let platform = detect_platform(game_dir);

    // If Offline MP previously set HKLM Origin\ClientPath -> sdiagnhost.exe, restore it for normal bf1.exe
    if crate::offline_mp::is_origin_client_path_bypassed(
        crate::offline_mp::read_origin_client_path().as_deref(),
    ) {
        on_status(
            "origin_restore",
            "正在还原标准单人模式所需的 EA App 客户端注册表路径…",
        );
        let _ = crate::offline_mp::restore_origin_client_path_if_bypassed_best_effort(true);
    }

    let ea_auto_started = ensure_ea_app_running_and_ready(&platform, &mut on_status)?;

    // Disarm EA App IGO shared memory AFTER EA App is running and ready so IGO64.dll exits cleanly.
    let _ = disarm_ea_igo_shared_memory_best_effort();

    if platform == "Steam" {
        on_status("launching_game", "EA App 已就绪，正在通过 Steam 启动战地风云 1 VR…");
        Command::new("cmd")
            .args([
                "/C",
                "start",
                "",
                &format!("steam://rungameid/{BF1_STEAM_APP_ID}"),
            ])
            .creation_flags(CREATE_NO_WINDOW)
            .spawn()
            .map_err(|e| format!("通过 Steam 启动战地风云 1 失败: {e}"))?;
        if ea_auto_started {
            Ok("已自动拉起 EA App 并通过 Steam 启动战地风云 1 VR，请佩戴头显等待游戏加载。".to_string())
        } else {
            Ok("已通过 Steam 启动战地风云 1 VR，请佩戴头显等待游戏加载。".to_string())
        }
    } else {
        let exe_path = game_dir.join("bf1.exe");
        if !exe_path.is_file() {
            return Err(format!("未找到游戏主程序 {}", exe_path.display()));
        }
        on_status("launching_game", "EA App 已就绪，正在启动战地风云 1 VR…");
        Command::new(&exe_path)
            .current_dir(game_dir)
            .spawn()
            .map_err(|e| format!("启动 {} 失败: {e}", exe_path.display()))?;
        if ea_auto_started {
            Ok("已自动拉起 EA App 并启动战地风云 1 VR，请佩戴头显等待游戏加载。".to_string())
        } else {
            Ok("已启动战地风云 1 VR（EA App），请佩戴头显等待游戏加载。".to_string())
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::time::{SystemTime, UNIX_EPOCH};

    fn make_temp_test_root(tag: &str) -> PathBuf {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = std::env::temp_dir().join(format!(
            "bf1vr_launcher_test_{tag}_{}_{}",
            std::process::id(),
            nanos
        ));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn patches_profsave_dx12_to_dx11_and_creates_backup_once() {
        let root = make_temp_test_root("profsave");
        let prof = root.join("PROFSAVE_profile");
        let original = "GstRender.AmbientOcclusion 2\r\nGstRender.Dx12Enabled 1\r\nGstRender.FullscreenMode 2\r\n";
        fs::write(&prof, original).unwrap();

        assert!(enforce_profsave_dx11(&prof).unwrap());
        let updated = fs::read_to_string(&prof).unwrap();
        assert!(updated.contains("GstRender.Dx12Enabled 0"));
        assert!(!updated.contains("GstRender.Dx12Enabled 1"));

        let bak = root.join("PROFSAVE_profile.vr_bak");
        assert!(bak.is_file());
        assert_eq!(fs::read_to_string(&bak).unwrap(), original);

        // Second run is a clean no-op
        assert!(!enforce_profsave_dx11(&prof).unwrap());

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn purity_audit_catches_all_18_residue_categories() {
        for bad in [
            "dxgi.dll",
            "dinput8.dll",
            "d3d11.dll",
            "version.dll",
            "winmm.dll",
            "xinput1_4.dll",
            "xinput9_1_0.dll",
            "bf1vr.ini",
            "bf1vr_runtime.log",
            "debug.log",
            "steam_appid.txt",
            "test.asi",
            "skin.fbmod",
            "ModData",
            "plugins",
            "vr_logs",
            "dxgi.dll.old",
            "PROFSAVE_profile.vr_bak",
            "opengl32.dll",
            "dsound.dll",
        ] {
            assert!(is_mod_residue_name(bad), "Expected residue match for {bad}");
        }
        for good in ["bf1.exe", "Data", "Patch", "EAStore.ini", "dbdata.dll", "Core"] {
            assert!(!is_mod_residue_name(good), "Unexpected false positive for {good}");
        }
    }

    #[test]
    fn ntfs_junction_sandbox_install_and_safe_restore_roundtrip() {
        let root = make_temp_test_root("junction_roundtrip");

        // Prepare mock Steam-style game directory with Data/Patch heavy dirs & vanilla bf1.exe
        let common = root.join("steamapps").join("common");
        let game_dir = common.join("Battlefield 1");
        fs::create_dir_all(game_dir.join("Data")).unwrap();
        fs::create_dir_all(game_dir.join("Patch")).unwrap();
        fs::write(game_dir.join("Data").join("big_asset.cas"), b"asset_bytes").unwrap();
        fs::write(game_dir.join("Patch").join("patch.toc"), b"patch_bytes").unwrap();
        fs::write(game_dir.join("bf1.exe"), b"VANILLA_EXE").unwrap();
        fs::write(game_dir.join("EAStore.ini"), b"[EA]\n").unwrap();

        // Prepare mock launcher payload (mod/ + runtime/ with Core/ + forbidden EAAntiCheat dummy)
        let payload_root = root.join("launcher_pkg");
        let mod_dir = payload_root.join("mod");
        let runtime_dir = payload_root.join("runtime");
        fs::create_dir_all(&mod_dir).unwrap();
        fs::create_dir_all(runtime_dir.join("Core")).unwrap();
        fs::write(mod_dir.join("dxgi.dll"), b"VR_DXGI_DLL").unwrap();
        fs::write(runtime_dir.join("bf1.exe"), b"LEGACY_EXE").unwrap();
        fs::write(runtime_dir.join("Core").join("activation64.dll"), b"ACT").unwrap();
        fs::write(runtime_dir.join("EAAntiCheat.GameServiceLauncher.exe"), b"SKIP_ME").unwrap();

        let payload = PayloadPaths {
            mod_dir: mod_dir.clone(),
            mod_dxgi: mod_dir.join("dxgi.dll"),
            mod_ini: None,
            runtime_dir: runtime_dir.clone(),
            runtime_bf1_exe: runtime_dir.join("bf1.exe"),
        };

        let prof = root.join("PROFSAVE_profile");
        fs::write(&prof, "GstRender.Dx12Enabled 1\n").unwrap();

        // 1. Install VR Mode (skipping 208MB hash check & live process check in isolated test)
        let msg = install_vr_mode_impl(&game_dir, &payload, Some(&prof), true, false).unwrap();
        assert!(msg.contains("VR 模式安装完成"));

        let vanilla_dir = common.join("Battlefield 1_Vanilla");
        let vr_dir = common.join("Battlefield 1_VR");

        // Verify Battlefield 1 is now a Junction -> Battlefield 1_VR
        assert!(is_reparse_point(&game_dir));
        assert!(vanilla_dir.is_dir() && !is_reparse_point(&vanilla_dir));
        assert!(vr_dir.is_dir() && !is_reparse_point(&vr_dir));

        // Verify heavy folders Data/Patch are 0-byte NTFS Junctions pointing to Vanilla
        assert!(is_reparse_point(&vr_dir.join("Data")));
        assert!(is_reparse_point(&vr_dir.join("Patch")));
        assert_eq!(
            fs::read(game_dir.join("Data").join("big_asset.cas")).unwrap(),
            b"asset_bytes"
        );

        // Verify VR files & Core copied, steam_appid.txt created, and EAAntiCheat skipped
        assert_eq!(fs::read(vr_dir.join("dxgi.dll")).unwrap(), b"VR_DXGI_DLL");
        assert_eq!(fs::read(vr_dir.join("bf1.exe")).unwrap(), b"LEGACY_EXE");
        assert!(vr_dir.join("Core").join("activation64.dll").is_file());
        assert!(vr_dir.join("bf1vr.ini").is_file());
        assert!(vr_dir.join("steam_appid.txt").is_file());
        assert!(!vr_dir.join("EAAntiCheat.GameServiceLauncher.exe").exists());

        // Verify PROFSAVE_profile patched to DX11 + Windowed + NoVSync + NoHDR
        let prof_patched = fs::read_to_string(&prof).unwrap();
        assert!(prof_patched.contains("GstRender.Dx12Enabled 0"));
        assert!(prof_patched.contains("GstRender.FullscreenEnabled 0"));
        assert!(prof_patched.contains("GstRender.FullscreenMode 1"));
        assert!(prof_patched.contains("GstRender.VSyncEnabled 0"));
        assert!(prof_patched.contains("GstRender.HighDynamicRangeMode 0"));
        assert!(prof_patched.contains("GstRender.HdrEnable 0"));
        assert!(profsave_vr_backup_path(&prof).is_file());

        // Verify HKCU UserGpuPreferences registered for VR sandbox bf1.exe
        let expected_reg_name = strip_verbatim_prefix(&vr_dir)
            .join("bf1.exe")
            .to_string_lossy()
            .to_string();
        let reg_val_after_install: Option<String> = RegKey::predef(HKEY_CURRENT_USER)
            .open_subkey_with_flags(USER_GPU_PREFERENCES_SUBKEY, KEY_READ)
            .ok()
            .and_then(|k| k.get_value(&expected_reg_name).ok());
        assert_eq!(
            reg_val_after_install.as_deref(),
            Some(HIGH_PERF_GPU_PREFERENCE_VALUE)
        );

        // 2. Restore Vanilla Mode -> removes ONLY the Junction, restores original folder,
        //    losslessly restores PROFSAVE_profile from .vr_bak, and cleans HKCU dGPU registry value!
        let restore_msg = restore_vanilla_mode_impl(&game_dir, Some(&prof), true).unwrap();
        assert_eq!(restore_msg, "已恢复纯净官方原版，可安全进行在线联机。");

        // Verify PROFSAVE_profile restored byte-for-byte and .vr_bak removed
        assert_eq!(fs::read_to_string(&prof).unwrap(), "GstRender.Dx12Enabled 1\n");
        assert!(!profsave_vr_backup_path(&prof).exists());

        // Verify HKCU UserGpuPreferences cleaned with zero residue
        let reg_val_after_restore: Option<String> = RegKey::predef(HKEY_CURRENT_USER)
            .open_subkey_with_flags(USER_GPU_PREFERENCES_SUBKEY, KEY_READ)
            .ok()
            .and_then(|k| k.get_value(&expected_reg_name).ok());
        assert!(reg_val_after_restore.is_none());

        // Verify Battlefield 1 is back as a real directory with 0 residue, and Battlefield 1_VR survived intact!
        assert!(game_dir.is_dir() && !is_reparse_point(&game_dir));
        assert!(!vanilla_dir.exists());
        assert_eq!(fs::read(game_dir.join("bf1.exe")).unwrap(), b"VANILLA_EXE");
        assert_eq!(
            fs::read(game_dir.join("Data").join("big_asset.cas")).unwrap(),
            b"asset_bytes"
        );
        assert!(audit_vanilla_purity(&game_dir).unwrap().is_empty());

        // Crucial safety check: removing the junction did NOT delete files inside Battlefield 1_VR!
        assert!(vr_dir.join("dxgi.dll").is_file());
        assert!(vr_dir.join("bf1vr.ini").is_file());

        // Cleanup junctions cleanly before deleting temp root
        let _ = remove_ntfs_junction_only(&vr_dir.join("Data"));
        let _ = remove_ntfs_junction_only(&vr_dir.join("Patch"));
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn managed_user_cfg_8c16t_generation_and_zero_residue_restore() {
        let root = make_temp_test_root("managed_user_cfg");

        // 1. Pure managed user.cfg on 8C/16T -> capped safely at <=8 Frostbite workers and deleted completely on strip
        let dir_pure = root.join("pure");
        fs::create_dir_all(&dir_pure).unwrap();
        upsert_managed_user_cfg(&dir_pure, 8, 16).unwrap();
        let txt = fs::read_to_string(dir_pure.join("user.cfg")).unwrap();
        assert!(txt.contains("Thread.ProcessorCount 8"));
        assert!(txt.contains("Thread.MaxProcessorCount 8"));
        assert!(txt.contains("Thread.MinFreeProcessorCount 0"));
        assert!(txt.contains("RenderDevice.RenderAheadLimit 1"));
        assert!(!txt.contains("DriverInternalThreadingEnable"));
        assert!(!txt.contains("RenderDevice.RenderAheadLimit 2"));
        assert!(!txt.contains("Thread.MaxProcessorCount 16"));
        assert!(!txt.contains("EndFrameJobEnable"));
        assert!(!txt.contains("ReleaseCmdJobsEnable"));

        strip_or_remove_managed_user_cfg(&dir_pure).unwrap();
        assert!(!dir_pure.join("user.cfg").exists());
        assert!(audit_vanilla_purity(&dir_pure).unwrap().is_empty());

        // 2. Existing user custom lines -> preserved verbatim across upsert & strip!
        let dir_custom = root.join("custom");
        fs::create_dir_all(&dir_custom).unwrap();
        fs::write(dir_custom.join("user.cfg"), "PerfOverlay.DrawFps 1\r\nGameTime.MaxVariableFps 144\r\n").unwrap();
        upsert_managed_user_cfg(&dir_custom, 8, 16).unwrap();
        let merged = fs::read_to_string(dir_custom.join("user.cfg")).unwrap();
        assert!(merged.contains("PerfOverlay.DrawFps 1"));
        assert!(merged.contains("GameTime.MaxVariableFps 144"));
        assert!(merged.contains("Thread.MaxProcessorCount 8"));

        // Re-upsert with 6C/12T replaces block cleanly without duplicating
        upsert_managed_user_cfg(&dir_custom, 6, 12).unwrap();
        let merged2 = fs::read_to_string(dir_custom.join("user.cfg")).unwrap();
        assert_eq!(merged2.matches(USER_CFG_MANAGED_BEGIN).count(), 1);
        assert!(merged2.contains("Thread.MaxProcessorCount 6"));

        // Strip removes ONLY managed block, keeping custom lines intact
        strip_or_remove_managed_user_cfg(&dir_custom).unwrap();
        let restored = fs::read_to_string(dir_custom.join("user.cfg")).unwrap();
        assert!(restored.contains("PerfOverlay.DrawFps 1"));
        assert!(restored.contains("GameTime.MaxVariableFps 144"));
        assert!(!restored.contains(USER_CFG_MANAGED_BEGIN));
        assert!(!restored.contains("Thread.MaxProcessorCount"));

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn parses_synthetic_8c16t_48byte_processor_core_topology_buffer() {
        let header_sz = std::mem::offset_of!(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Anonymous);
        let group_count_off = header_sz + std::mem::offset_of!(PROCESSOR_RELATIONSHIP, GroupCount);
        let group_mask_off = header_sz + std::mem::offset_of!(PROCESSOR_RELATIONSHIP, GroupMask);
        let ga_sz = std::mem::size_of::<GROUP_AFFINITY>();
        let rec_size = group_mask_off + ga_sz;
        assert_eq!(rec_size, 48);

        let mut buf = vec![0u8; 8 * rec_size];
        for core in 0..8usize {
            let base = core * rec_size;
            buf[base..base + 4].copy_from_slice(&RelationProcessorCore.0.to_ne_bytes());
            buf[base + 4..base + 8].copy_from_slice(&(rec_size as u32).to_ne_bytes());
            buf[base + group_count_off..base + group_count_off + 2]
                .copy_from_slice(&1u16.to_ne_bytes());
            let smt_mask: usize = 0b11usize << (core * 2);
            let mask_off = base + group_mask_off + std::mem::offset_of!(GROUP_AFFINITY, Mask);
            buf[mask_off..mask_off + std::mem::size_of::<usize>()]
                .copy_from_slice(&smt_mask.to_ne_bytes());
        }

        let (phys, logi) = parse_processor_core_topology_buffer(&buf);
        assert_eq!((phys, logi), (8, 16));

        let budget = compute_frostbite_thread_budget(logi, phys);
        let block = build_managed_user_cfg_block(&budget);
        assert!(block.contains("(8C/16T)"));
        assert!(block.contains("Thread.ProcessorCount 8"));
        assert!(block.contains("Thread.MaxProcessorCount 8"));
        assert!(block.contains("RenderDevice.RenderAheadLimit 1"));
        assert!(!block.contains("DriverInternalThreadingEnable"));
    }

    fn build_synthetic_core_buffer(cores: &[(u8, u32)]) -> Vec<u8> {
        let header_sz = std::mem::offset_of!(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX, Anonymous);
        let eff_class_off =
            header_sz + std::mem::offset_of!(PROCESSOR_RELATIONSHIP, EfficiencyClass);
        let group_count_off = header_sz + std::mem::offset_of!(PROCESSOR_RELATIONSHIP, GroupCount);
        let group_mask_off = header_sz + std::mem::offset_of!(PROCESSOR_RELATIONSHIP, GroupMask);
        let ga_sz = std::mem::size_of::<GROUP_AFFINITY>();
        let rec_size = group_mask_off + ga_sz;

        let mut buf = vec![0u8; cores.len() * rec_size];
        let mut bit_cursor = 0usize;
        for (idx, &(eff_class, thread_count)) in cores.iter().enumerate() {
            let base = idx * rec_size;
            buf[base..base + 4].copy_from_slice(&RelationProcessorCore.0.to_ne_bytes());
            buf[base + 4..base + 8].copy_from_slice(&(rec_size as u32).to_ne_bytes());
            buf[base + eff_class_off] = eff_class;
            buf[base + group_count_off..base + group_count_off + 2]
                .copy_from_slice(&1u16.to_ne_bytes());
            let mut mask: usize = 0;
            for t in 0..(thread_count as usize) {
                let shift = (bit_cursor + t) % (usize::BITS as usize);
                mask |= 1usize << shift;
            }
            bit_cursor += thread_count as usize;
            let mask_off = base + group_mask_off + std::mem::offset_of!(GROUP_AFFINITY, Mask);
            buf[mask_off..mask_off + std::mem::size_of::<usize>()]
                .copy_from_slice(&mask.to_ne_bytes());
        }
        buf
    }

    #[test]
    fn hybrid_pe_core_efficiency_class_topology_and_worker_counts() {
        // 1. Intel i5-13600K / 14600K: 6P (SMT=2, EffClass=1) + 8E (1T, EffClass=0) = 14C/20T -> 6 workers!
        let mut cores_6p8e = vec![(1u8, 2u32); 6];
        cores_6p8e.extend(vec![(0u8, 1u32); 8]);
        let buf_6p8e = build_synthetic_core_buffer(&cores_6p8e);
        let counts_6p8e = parse_processor_core_counts_buffer(&buf_6p8e);
        assert_eq!(
            counts_6p8e,
            HostCpuCoreCounts {
                physical_cores: 14,
                p_cores: 6,
                e_cores: 8,
                logical_threads: 20,
            }
        );
        assert_eq!(compute_frostbite_safe_worker_count(&counts_6p8e), 6);
        let block_6p8e =
            build_managed_user_cfg_block(&compute_frostbite_thread_budget_for_cores(&counts_6p8e));
        assert!(block_6p8e.contains("6P+8E hybrid -> 6 P-core workers"));
        assert!(block_6p8e.contains("Thread.ProcessorCount 6"));
        assert!(block_6p8e.contains("Thread.MaxProcessorCount 6"));

        // 2. Intel i7/i9: 8P (SMT=2, EffClass=1) + 8E (1T, EffClass=0) = 16C/24T -> 8 workers
        let mut cores_8p8e = vec![(1u8, 2u32); 8];
        cores_8p8e.extend(vec![(0u8, 1u32); 8]);
        let counts_8p8e = parse_processor_core_counts_buffer(&build_synthetic_core_buffer(&cores_8p8e));
        assert_eq!(counts_8p8e.p_cores, 8);
        assert_eq!(counts_8p8e.e_cores, 8);
        assert_eq!(compute_frostbite_safe_worker_count(&counts_8p8e), 8);

        // 3. Homogeneous 8C/16T (all EffClass=0): 8P+0E -> 8 workers
        let cores_8p0e = vec![(0u8, 2u32); 8];
        let counts_8p0e = parse_processor_core_counts_buffer(&build_synthetic_core_buffer(&cores_8p0e));
        assert_eq!(
            counts_8p0e,
            HostCpuCoreCounts {
                physical_cores: 8,
                p_cores: 8,
                e_cores: 0,
                logical_threads: 16,
            }
        );
        assert_eq!(compute_frostbite_safe_worker_count(&counts_8p0e), 8);
    }

    #[test]
    fn profsave_full_vr_normalization_and_lossless_restore_roundtrip() {
        let root = make_temp_test_root("profsave_full_vr");
        let prof = root.join("PROFSAVE_profile");
        let original = "\
GstRender.AmbientOcclusion 2\r\n\
GstRender.Dx12Enabled 1\r\n\
GstRender.FullscreenEnabled 1\r\n\
GstRender.FullscreenMode 2\r\n\
GstRender.VSyncEnabled 1\r\n\
GstRender.HighDynamicRangeMode 2\r\n\
GstRender.HdrEnable 1\r\n\
GstAudio.Volume 0.800000\r\n";
        fs::write(&prof, original).unwrap();

        assert!(enforce_profsave_dx11(&prof).unwrap());
        let normalized = fs::read_to_string(&prof).unwrap();
        assert!(normalized.contains("GstRender.Dx12Enabled 0"));
        assert!(normalized.contains("GstRender.FullscreenEnabled 0"));
        assert!(normalized.contains("GstRender.FullscreenMode 1"));
        assert!(normalized.contains("GstRender.VSyncEnabled 0"));
        assert!(normalized.contains("GstRender.HighDynamicRangeMode 0"));
        assert!(normalized.contains("GstRender.HdrEnable 0"));
        assert!(normalized.contains("GstRender.AmbientOcclusion 2"));
        assert!(normalized.contains("GstAudio.Volume 0.800000"));

        // Backup preserves untouched original vanilla file
        let bak = profsave_vr_backup_path(&prof);
        assert!(bak.is_file());
        assert_eq!(fs::read_to_string(&bak).unwrap(), original);

        // Idempotent second run
        assert!(!enforce_profsave_dx11(&prof).unwrap());

        // Lossless restore brings back every vanilla setting and deletes .vr_bak
        assert!(restore_profsave_from_vr_backup(&prof).unwrap());
        assert_eq!(fs::read_to_string(&prof).unwrap(), original);
        assert!(!bak.exists());

        // Calling restore again is a clean no-op
        assert!(!restore_profsave_from_vr_backup(&prof).unwrap());

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn hkcu_dgpu_preference_register_and_zero_residue_cleanup() {
        let root = make_temp_test_root("dgpu_reg");
        let vr_dir = root.join("Battlefield 1_VR");
        fs::create_dir_all(&vr_dir).unwrap();
        fs::write(vr_dir.join("bf1.exe"), b"EXE").unwrap();
        fs::write(vr_dir.join("BF1OFFLINE.exe"), b"OFFLINE").unwrap();

        let test_subkey = format!(
            r"Software\BF1VRLauncher_Test_{}_{}",
            std::process::id(),
            SystemTime::now()
                .duration_since(UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        );

        let written = register_dgpu_preferences_in_subkey(&test_subkey, &vr_dir).unwrap();
        assert_eq!(written.len(), 2);

        let hkcu = RegKey::predef(HKEY_CURRENT_USER);
        {
            let key = hkcu.open_subkey_with_flags(&test_subkey, KEY_READ).unwrap();
            for val_name in &written {
                let got: String = key.get_value(val_name).unwrap();
                assert_eq!(got, HIGH_PERF_GPU_PREFERENCE_VALUE);
            }
        }

        let removed = unregister_dgpu_preferences_in_subkey(&test_subkey, &vr_dir).unwrap();
        assert_eq!(removed, 2);

        {
            let key = hkcu.open_subkey_with_flags(&test_subkey, KEY_READ).unwrap();
            for val_name in &written {
                assert!(key.get_value::<String, _>(val_name).is_err());
            }
        }

        let _ = hkcu.delete_subkey_all(&test_subkey);
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn ea_cold_start_readiness_state_machine_handles_warm_cold_and_fallback_paths() {
        // 1. Warm path: EADesktop already running, listening on LSX 3216, authenticated -> instant Ready (0ms)
        let warm = EaAppReadinessSnapshot {
            ea_desktop_pids: vec![1234],
            ea_launcher_running: false,
            ea_launch_helper_running: false,
            ea_cef_running: true,
            lsx_port_ready: true,
            any_ea_desktop_listener_ready: true,
            session_auth_state: EaSessionAuthState::Authenticated,
        };
        assert_eq!(
            evaluate_ea_cold_start_readiness(&warm, 0, false),
            EaReadinessDecision::Ready { settle_ms: 0 }
        );

        // 1b. Warm path: EADesktop open on login screen (AwaitingAuth) -> must wait instead of firing early!
        let warm_login = EaAppReadinessSnapshot {
            session_auth_state: EaSessionAuthState::AwaitingAuth,
            ..warm.clone()
        };
        assert_eq!(
            evaluate_ea_cold_start_readiness(&warm_login, 0, false),
            EaReadinessDecision::WaitingForSessionAuth
        );

        // 2. Cold start: EALauncher exited in 10ms, EALaunchHelper is still running -> WaitingForProcess (no premature fallback!)
        let helper_bootstrapping = EaAppReadinessSnapshot {
            ea_desktop_pids: vec![],
            ea_launcher_running: false,
            ea_launch_helper_running: true,
            ea_cef_running: false,
            lsx_port_ready: false,
            any_ea_desktop_listener_ready: false,
            session_auth_state: EaSessionAuthState::Unknown,
        };
        assert_eq!(
            evaluate_ea_cold_start_readiness(&helper_bootstrapping, 8_000, true),
            EaReadinessDecision::WaitingForProcess
        );

        // 3. Cold start: BOTH EALauncher and EALaunchHelper exited without EADesktop after 2.5s -> fast RetryDesktopFallback!
        let stalled = EaAppReadinessSnapshot::default();
        assert_eq!(
            evaluate_ea_cold_start_readiness(&stalled, 1_500, true),
            EaReadinessDecision::WaitingForProcess
        );
        assert_eq!(
            evaluate_ea_cold_start_readiness(&stalled, EA_COLD_START_FALLBACK_RETRY_MS, true),
            EaReadinessDecision::RetryDesktopFallback
        );

        // 4. Cold start: EADesktop running without LSX yet -> WaitingForLsxService
        let lsx_wait = EaAppReadinessSnapshot {
            ea_desktop_pids: vec![5678],
            ea_launcher_running: false,
            ea_launch_helper_running: false,
            ea_cef_running: true,
            lsx_port_ready: false,
            any_ea_desktop_listener_ready: false,
            session_auth_state: EaSessionAuthState::AwaitingAuth,
        };
        assert_eq!(
            evaluate_ea_cold_start_readiness(&lsx_wait, 25_000, true),
            EaReadinessDecision::WaitingForLsxService
        );

        // 5. Cold start: LSX 3216 bound early while still in awaitingAuthentication -> WaitingForSessionAuth (prevents "Entitlement not found"!)
        let auth_wait = EaAppReadinessSnapshot {
            ea_desktop_pids: vec![5678],
            ea_launcher_running: false,
            ea_launch_helper_running: false,
            ea_cef_running: true,
            lsx_port_ready: true,
            any_ea_desktop_listener_ready: true,
            session_auth_state: EaSessionAuthState::AwaitingAuth,
        };
        assert_eq!(
            evaluate_ea_cold_start_readiness(&auth_wait, 12_000, true),
            EaReadinessDecision::WaitingForSessionAuth
        );

        // 6. Cold start: EADesktop + LSX 3216 + Authenticated -> Ready with settle grace
        let cold_ready = EaAppReadinessSnapshot {
            session_auth_state: EaSessionAuthState::Authenticated,
            ..auth_wait.clone()
        };
        assert_eq!(
            evaluate_ea_cold_start_readiness(&cold_ready, 3_500, true),
            EaReadinessDecision::Ready {
                settle_ms: EA_COLD_START_SETTLE_MS
            }
        );

        // 7. Safe fallback when EADesktop.log is unavailable (Unknown): waits >= 5s with CEF + LSX, then Ready
        let unknown_log = EaAppReadinessSnapshot {
            session_auth_state: EaSessionAuthState::Unknown,
            ..auth_wait.clone()
        };
        assert_eq!(
            evaluate_ea_cold_start_readiness(&unknown_log, 2_000, true),
            EaReadinessDecision::WaitingForSessionAuth
        );
        assert_eq!(
            evaluate_ea_cold_start_readiness(&unknown_log, EA_COLD_START_UNKNOWN_AUTH_MIN_MS, true),
            EaReadinessDecision::Ready { settle_ms: 2_500 }
        );

        // 8. Future-proof alt-port fallback: EADesktop + CEF + non-3216 listener + Authenticated after 15s -> Ready
        let alt_port = EaAppReadinessSnapshot {
            ea_desktop_pids: vec![5678],
            ea_launcher_running: false,
            ea_launch_helper_running: false,
            ea_cef_running: true,
            lsx_port_ready: false,
            any_ea_desktop_listener_ready: true,
            session_auth_state: EaSessionAuthState::Authenticated,
        };
        assert_eq!(
            evaluate_ea_cold_start_readiness(&alt_port, 10_000, true),
            EaReadinessDecision::WaitingForLsxService
        );
        assert_eq!(
            evaluate_ea_cold_start_readiness(&alt_port, EA_COLD_START_ALT_PORT_FALLBACK_MS, true),
            EaReadinessDecision::Ready {
                settle_ms: EA_COLD_START_SETTLE_MS
            }
        );
    }

    #[test]
    fn sync_vr_mod_dxgi_updates_stale_and_skips_identical() {
        let root = std::env::temp_dir().join(format!(
            "bf1vr_sync_dxgi_test_{}_{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        let mod_dir = root.join("mod");
        let rt_dir = root.join("runtime");
        let sandbox = root.join("sandbox");
        fs::create_dir_all(&mod_dir).unwrap();
        fs::create_dir_all(&rt_dir).unwrap();
        fs::create_dir_all(&sandbox).unwrap();

        let src_dxgi = mod_dir.join("dxgi.dll");
        fs::write(&src_dxgi, b"NEW_DLL_1234").unwrap();
        let rt_exe = rt_dir.join("bf1.exe");
        fs::write(&rt_exe, b"EXE").unwrap();

        let payload = PayloadPaths {
            mod_dir: mod_dir.clone(),
            mod_dxgi: src_dxgi.clone(),
            mod_ini: None,
            runtime_dir: rt_dir,
            runtime_bf1_exe: rt_exe,
        };

        // 1. None payload -> no-op
        assert_eq!(sync_vr_mod_dxgi_if_outdated(&sandbox, None).unwrap(), false);

        // 2. Missing destination -> copies and returns true
        assert_eq!(sync_vr_mod_dxgi_if_outdated(&sandbox, Some(&payload)).unwrap(), true);
        assert_eq!(fs::read(sandbox.join("dxgi.dll")).unwrap(), b"NEW_DLL_1234");

        // 3. Identical destination -> skips and returns false
        assert_eq!(sync_vr_mod_dxgi_if_outdated(&sandbox, Some(&payload)).unwrap(), false);

        // 4. Same-size stale destination -> detects SHA-256 mismatch and updates
        fs::write(sandbox.join("dxgi.dll"), b"OLD_DLL_9999").unwrap();
        assert_eq!(sync_vr_mod_dxgi_if_outdated(&sandbox, Some(&payload)).unwrap(), true);
        assert_eq!(fs::read(sandbox.join("dxgi.dll")).unwrap(), b"NEW_DLL_1234");

        // 5. Different-size stale destination -> updates
        fs::write(sandbox.join("dxgi.dll"), b"OLD").unwrap();
        assert_eq!(sync_vr_mod_dxgi_if_outdated(&sandbox, Some(&payload)).unwrap(), true);
        assert_eq!(fs::read(sandbox.join("dxgi.dll")).unwrap(), b"NEW_DLL_1234");

        let _ = fs::remove_dir_all(&root);
    }
}
