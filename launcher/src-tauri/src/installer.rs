use crate::config::{default_bf1vr_ini_content, VrUserConfig};
use crate::detector::{
    detect_install_mode, detect_platform, find_running_blocking_processes, is_legacy_vr_dir,
    is_reparse_point, resolve_junction_target, sibling_vanilla_dir, sibling_vr_dir, PayloadPaths,
    BF1_STEAM_APP_ID, LEGACY_BF1_EXE_SHA256, LEGACY_BF1_EXE_SIZE,
};
use sha2::{Digest, Sha256};
use std::fs::{self, File};
use std::io::Read;
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::Command;

const CREATE_NO_WINDOW: u32 = 0x0800_0000;
const HEAVY_VANILLA_SUBDIRS: &[&str] = &["Data", "Patch", "__Installer", "Support", "__overlay"];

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

pub fn patch_profsave_dx12_to_dx11_content(content: &str) -> (String, bool) {
    let line_ending = if content.contains("\r\n") { "\r\n" } else { "\n" };
    let mut changed = false;
    let mut lines: Vec<String> = Vec::new();

    for raw_line in content.lines() {
        let trimmed = raw_line.trim();
        let mut parts = trimmed.split_whitespace();
        if let (Some(key), Some(val)) = (parts.next(), parts.next()) {
            if key.eq_ignore_ascii_case("GstRender.Dx12Enabled") {
                if let Ok(num) = val.parse::<i32>() {
                    if num != 0 {
                        lines.push("GstRender.Dx12Enabled 0".to_string());
                        changed = true;
                        continue;
                    }
                }
            }
        }
        lines.push(raw_line.to_string());
    }

    if !changed {
        return (content.to_string(), false);
    }

    let mut out = lines.join(line_ending);
    if content.ends_with('\n') {
        out.push_str(line_ending);
    }
    (out, true)
}

pub fn enforce_profsave_dx11(profile_path: &Path) -> Result<bool, String> {
    if !profile_path.is_file() {
        return Ok(false);
    }
    let content = fs::read_to_string(profile_path)
        .map_err(|e| format!("读取 PROFSAVE_profile 失败: {e}"))?;
    let (patched, changed) = patch_profsave_dx12_to_dx11_content(&content);
    if !changed {
        return Ok(false);
    }

    let mut backup_os = profile_path.as_os_str().to_os_string();
    backup_os.push(".vr_bak");
    let backup_path = PathBuf::from(backup_os);
    if !backup_path.exists() {
        fs::copy(profile_path, &backup_path)
            .map_err(|e| format!("备份 PROFSAVE_profile.vr_bak 失败: {e}"))?;
    }

    fs::write(profile_path, patched)
        .map_err(|e| format!("将 PROFSAVE_profile 切换为 DX11 失败: {e}"))?;
    Ok(true)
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
    ];
    if EXACT_PATTERNS.contains(&lower.as_str()) {
        return true;
    }
    if lower.starts_with("xinput") && lower.ends_with(".dll") {
        return true;
    }
    if lower.starts_with("bf1vr") {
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
                let dx11_patched = match profsave_path {
                    Some(p) => enforce_profsave_dx11(p)?,
                    None => false,
                };
                return Ok(if dx11_patched {
                    "已更新现有 VR 沙盒模组，并自动切换为 DX11 模式。".to_string()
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

    // 5. Enforce DX11 in PROFSAVE_profile
    let dx11_patched = match profsave_path {
        Some(p) => enforce_profsave_dx11(p)?,
        None => false,
    };

    Ok(if dx11_patched {
        "VR 模式安装完成（零拷贝沙盒已挂载，并已自动关闭 DX12 切换至 DX11）。".to_string()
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

    Ok("已切换至 VR 模式。".to_string())
}

pub fn restore_vanilla_mode_for_dir(game_dir: &Path) -> Result<String, String> {
    restore_vanilla_mode_impl(game_dir, false)
}

pub(crate) fn restore_vanilla_mode_impl(
    game_dir: &Path,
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

    remove_ntfs_junction_only(game_dir)?;
    fs::rename(&vanilla_dir, game_dir).map_err(|e| {
        format!(
            "恢复原版目录名称失败（{} -> {}）: {e}",
            vanilla_dir.display(),
            game_dir.display()
        )
    })?;

    let residues = audit_vanilla_purity(game_dir)?;
    if !residues.is_empty() {
        return Err(format!(
            "原版目录已还原，但纯净度审计检测到意外残留文件：{}，请先手动清理后再进入在线联机！",
            residues.join(", ")
        ));
    }

    Ok("已恢复纯净官方原版，可安全进行在线联机。".to_string())
}

pub fn launch_vr_game_for_dir(
    game_dir: &Path,
    payload: Option<&PayloadPaths>,
    profsave_path: Option<&Path>,
) -> Result<String, String> {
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
        install_vr_mode_for_dir(game_dir, p, profsave_path)?;
    } else if mode == "VanillaOnline" {
        if let Some(p) = payload {
            install_vr_mode_for_dir(game_dir, p, profsave_path)?;
        } else {
            remount_existing_vr_sandbox(game_dir, profsave_path, false)?;
        }
    } else if let Some(p) = profsave_path {
        let _ = enforce_profsave_dx11(p)?;
    }

    let platform = detect_platform(game_dir);
    if platform == "Steam" {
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
        Ok("已通过 Steam 启动战地风云 1 VR，请佩戴头显等待游戏加载。".to_string())
    } else {
        let exe_path = game_dir.join("bf1.exe");
        if !exe_path.is_file() {
            return Err(format!("未找到游戏主程序 {}", exe_path.display()));
        }
        Command::new(&exe_path)
            .current_dir(game_dir)
            .spawn()
            .map_err(|e| format!("启动 {} 失败: {e}", exe_path.display()))?;
        Ok("已启动战地风云 1 VR（EA App），请佩戴头显等待游戏加载。".to_string())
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

        // Verify PROFSAVE_profile patched to DX11
        assert!(fs::read_to_string(&prof).unwrap().contains("GstRender.Dx12Enabled 0"));

        // 2. Restore Vanilla Mode -> removes ONLY the Junction and restores original folder
        let restore_msg = restore_vanilla_mode_impl(&game_dir, true).unwrap();
        assert_eq!(restore_msg, "已恢复纯净官方原版，可安全进行在线联机。");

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
}
