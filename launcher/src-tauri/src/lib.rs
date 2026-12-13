pub mod config;
pub mod detector;
pub mod installer;

use crate::config::{
    load_launcher_settings, load_vr_config_from_path, save_launcher_settings,
    save_vr_config_to_path, LauncherSettings, VrUserConfig,
};
use crate::detector::{
    build_launcher_state, detect_install_mode, discover_payload_paths, is_valid_bf1_dir_or_sandbox,
    normalize_game_dir, profsave_profile_path, resolve_active_bf1vr_ini_path,
    resolve_effective_game_dir, LauncherState,
};
use crate::installer::{
    install_vr_mode_for_dir, launch_vr_game_for_dir, remount_existing_vr_sandbox,
    restore_vanilla_mode_for_dir,
};
use std::path::Path;
use windows::core::{HRESULT, PCWSTR};
use windows::Win32::Foundation::{ERROR_CANCELLED, RPC_E_CHANGED_MODE};
use windows::Win32::System::Com::{
    CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, CLSCTX_INPROC_SERVER,
    COINIT_APARTMENTTHREADED, COINIT_DISABLE_OLE1DDE,
};
use windows::Win32::UI::Shell::{
    FileOpenDialog, IFileOpenDialog, FOS_FORCEFILESYSTEM, FOS_PATHMUSTEXIST, FOS_PICKFOLDERS,
    SIGDN_FILESYSPATH,
};

fn pick_folder_win32(title: &str) -> Result<Option<String>, String> {
    let title_owned = title.to_string();
    // Run IFileOpenDialog on a fresh STA thread so COM apartment mode never clashes with Tokio MTA workers.
    let handle = std::thread::spawn(move || -> Result<Option<String>, String> {
        let mut title_wide: Vec<u16> = title_owned.encode_utf16().collect();
        title_wide.push(0);

        unsafe {
            let hr = CoInitializeEx(None, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            let should_uninit = hr.is_ok();
            if hr.is_err() && hr != RPC_E_CHANGED_MODE {
                return Err(format!("初始化系统文件选择对话框失败 (HRESULT 0x{:08X})", hr.0 as u32));
            }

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

            let dialog: IFileOpenDialog =
                CoCreateInstance(&FileOpenDialog, None, CLSCTX_INPROC_SERVER)
                    .map_err(|e| format!("创建目录选择对话框失败: {e}"))?;

            let opts = dialog
                .GetOptions()
                .map_err(|e| format!("读取对话框选项失败: {e}"))?;
            dialog
                .SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST)
                .map_err(|e| format!("配置目录选择模式失败: {e}"))?;
            dialog
                .SetTitle(PCWSTR(title_wide.as_ptr()))
                .map_err(|e| format!("设置对话框标题失败: {e}"))?;

            let cancelled_hr = HRESULT::from_win32(ERROR_CANCELLED.0);
            match dialog.Show(None) {
                Ok(()) => {}
                Err(err) if err.code() == cancelled_hr => return Ok(None),
                Err(err) => return Err(format!("打开目录选择对话框失败: {err}")),
            }

            let item = dialog
                .GetResult()
                .map_err(|e| format!("读取所选目录失败: {e}"))?;
            let pwstr = item
                .GetDisplayName(SIGDN_FILESYSPATH)
                .map_err(|e| format!("读取目录路径失败: {e}"))?;
            let path_res = pwstr
                .to_string()
                .map_err(|e| format!("解析目录路径编码失败: {e}"));
            CoTaskMemFree(Some(pwstr.0 as *const core::ffi::c_void));
            let chosen = path_res?;
            Ok(Some(chosen))
        }
    });

    handle
        .join()
        .map_err(|_| "目录选择线程异常退出。".to_string())?
}

fn apply_selected_game_folder(raw_path: &str) -> Result<LauncherState, String> {
    let trimmed = raw_path.trim().trim_matches('"');
    if trimmed.is_empty() {
        return Err("目录路径不能为空。".to_string());
    }
    let normalized = normalize_game_dir(Path::new(trimmed));
    if !is_valid_bf1_dir_or_sandbox(&normalized) {
        return Err(format!(
            "所选目录中未找到 bf1.exe，请确认选择的是《战地风云 1》游戏根目录（当前：{}）。",
            normalized.display()
        ));
    }

    let mut settings: LauncherSettings = load_launcher_settings();
    settings.game_dir = Some(normalized.to_string_lossy().to_string());
    save_launcher_settings(&settings)?;

    Ok(build_launcher_state("已更新游戏目录。"))
}

#[tauri::command]
fn get_launcher_state() -> Result<LauncherState, String> {
    Ok(build_launcher_state(""))
}

#[tauri::command]
async fn pick_game_folder() -> Result<Option<LauncherState>, String> {
    let picked = tauri::async_runtime::spawn_blocking(|| {
        pick_folder_win32("选择《战地风云 1》游戏安装目录")
    })
    .await
    .map_err(|e| format!("目录选择任务中断: {e}"))??;

    let Some(path) = picked else {
        return Ok(None);
    };
    let state = apply_selected_game_folder(&path)?;
    Ok(Some(state))
}

#[tauri::command]
fn set_game_folder(path: String) -> Result<LauncherState, String> {
    apply_selected_game_folder(&path)
}

#[tauri::command]
async fn install_vr_mode() -> Result<LauncherState, String> {
    tauri::async_runtime::spawn_blocking(|| {
        let game_dir = resolve_effective_game_dir()
            .ok_or_else(|| "未检测到《战地风云 1》游戏目录，请先手动选择目录。".to_string())?;
        let profsave = profsave_profile_path();
        let msg = if let Some(payload) = discover_payload_paths() {
            install_vr_mode_for_dir(&game_dir, &payload, profsave.as_deref())?
        } else if detect_install_mode(&game_dir) == "VanillaOnline" {
            remount_existing_vr_sandbox(&game_dir, profsave.as_deref(), false)?
        } else {
            return Err(
                "启动器同目录下缺少 mod/dxgi.dll 或 runtime/bf1.exe，无法安装 VR 模式。"
                    .to_string(),
            );
        };
        Ok(build_launcher_state(msg))
    })
    .await
    .map_err(|e| format!("安装任务中断: {e}"))?
}

#[tauri::command]
async fn restore_vanilla_mode() -> Result<LauncherState, String> {
    tauri::async_runtime::spawn_blocking(|| {
        let game_dir = resolve_effective_game_dir()
            .ok_or_else(|| "未检测到《战地风云 1》游戏目录，请先手动选择目录。".to_string())?;
        let msg = restore_vanilla_mode_for_dir(&game_dir)?;
        Ok(build_launcher_state(msg))
    })
    .await
    .map_err(|e| format!("还原任务中断: {e}"))?
}

#[tauri::command]
async fn launch_vr_game() -> Result<LauncherState, String> {
    tauri::async_runtime::spawn_blocking(|| {
        let game_dir = resolve_effective_game_dir()
            .ok_or_else(|| "未检测到《战地风云 1》游戏目录，请先手动选择目录。".to_string())?;
        let payload = discover_payload_paths();
        let profsave = profsave_profile_path();
        let msg = launch_vr_game_for_dir(&game_dir, payload.as_ref(), profsave.as_deref())?;
        Ok(build_launcher_state(msg))
    })
    .await
    .map_err(|e| format!("启动任务中断: {e}"))?
}

#[tauri::command]
fn load_vr_config() -> Result<VrUserConfig, String> {
    let game_dir = resolve_effective_game_dir();
    let ini_path = resolve_active_bf1vr_ini_path(game_dir.as_deref());
    Ok(load_vr_config_from_path(&ini_path))
}

#[tauri::command]
fn save_vr_config(config: VrUserConfig) -> Result<VrUserConfig, String> {
    let game_dir = resolve_effective_game_dir();
    let ini_path = resolve_active_bf1vr_ini_path(game_dir.as_deref());
    save_vr_config_to_path(&ini_path, &config)
}

#[tauri::command]
fn reset_vr_config() -> Result<VrUserConfig, String> {
    let game_dir = resolve_effective_game_dir();
    let ini_path = resolve_active_bf1vr_ini_path(game_dir.as_deref());
    save_vr_config_to_path(&ini_path, &VrUserConfig::default())
}

pub fn run() {
    tauri::Builder::default()
        .invoke_handler(tauri::generate_handler![
            get_launcher_state,
            pick_game_folder,
            set_game_folder,
            install_vr_mode,
            restore_vanilla_mode,
            launch_vr_game,
            load_vr_config,
            save_vr_config,
            reset_vr_config,
        ])
        .run(tauri::generate_context!())
        .expect("error while running BF1 VR Launcher");
}
