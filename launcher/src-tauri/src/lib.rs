pub mod config;
pub mod detector;
pub mod installer;
pub mod offline_mp;

use crate::config::{
    load_launcher_settings, load_vr_config_from_path, save_launcher_settings,
    save_vr_config_to_path, LauncherSettings, VrUserConfig,
};
use crate::detector::{
    build_environment_doctor_report, build_launcher_state, detect_install_mode,
    discover_payload_paths, export_redacted_diagnostic_bundle, is_valid_bf1_dir_or_sandbox,
    normalize_game_dir, profsave_profile_path, resolve_active_bf1vr_ini_path,
    resolve_active_vr_sandbox_dir, resolve_effective_game_dir, DiagnosticBundleResult,
    EnvironmentDoctorReport, LauncherState,
};
use crate::installer::{
    install_vr_mode_for_dir, launch_vr_game_for_dir_with_progress, remount_existing_vr_sandbox,
    restore_vanilla_mode_for_dir,
};
use serde::Serialize;
use tauri::Emitter;
use crate::offline_mp::{
    deploy_cached_offline_mp_now, diagnose_409_in_dir, fix_409_in_dir, get_offline_mp_status_now,
    launch_offline_mp_vr_now_with_progress, load_persisted_offline_settings,
    read_effective_offline_account, save_effective_offline_account, save_offline_mp_settings_now,
    set_offline_mp_ai_mode_now, start_download_offline_mp_extension, start_import_offline_mp_zip,
    OfflineMp409Report, OfflineMpAccount, OfflineMpAccountInput, OfflineMpSaveResult,
    OfflineMpSettings, OfflineMpStatus,
};
use std::path::{Path, PathBuf};
use windows::core::{HRESULT, PCWSTR};
use windows::Win32::Foundation::{ERROR_CANCELLED, RPC_E_CHANGED_MODE};
use windows::Win32::System::Com::{
    CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, CLSCTX_INPROC_SERVER,
    COINIT_APARTMENTTHREADED, COINIT_DISABLE_OLE1DDE,
};
use windows::Win32::UI::Shell::Common::COMDLG_FILTERSPEC;
use windows::Win32::UI::Shell::{
    FileOpenDialog, IFileOpenDialog, FOS_FILEMUSTEXIST, FOS_FORCEFILESYSTEM, FOS_PATHMUSTEXIST,
    FOS_PICKFOLDERS, SIGDN_FILESYSPATH,
};

fn pick_win32_path(title: &str, pick_folders: bool) -> Result<Option<String>, String> {
    let title_owned = title.to_string();
    // Run IFileOpenDialog on a fresh STA thread so COM apartment mode never clashes with Tokio MTA workers.
    let handle = std::thread::spawn(move || -> Result<Option<String>, String> {
        let mut title_wide: Vec<u16> = title_owned.encode_utf16().collect();
        title_wide.push(0);

        let mut filter_name_wide: Vec<u16> = "离线扩展包 (*.zip)".encode_utf16().collect();
        filter_name_wide.push(0);
        let mut filter_spec_wide: Vec<u16> = "*.zip".encode_utf16().collect();
        filter_spec_wide.push(0);

        unsafe {
            let hr = CoInitializeEx(None, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            let should_uninit = hr.is_ok();
            if hr.is_err() && hr != RPC_E_CHANGED_MODE {
                return Err(format!(
                    "初始化系统文件选择对话框失败 (HRESULT 0x{:08X})",
                    hr.0 as u32
                ));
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
                    .map_err(|e| format!("创建文件选择对话框失败: {e}"))?;

            let opts = dialog
                .GetOptions()
                .map_err(|e| format!("读取对话框选项失败: {e}"))?;
            if pick_folders {
                dialog
                    .SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST)
                    .map_err(|e| format!("配置目录选择模式失败: {e}"))?;
            } else {
                dialog
                    .SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_FILEMUSTEXIST)
                    .map_err(|e| format!("配置文件选择模式失败: {e}"))?;
                let filters = [COMDLG_FILTERSPEC {
                    pszName: PCWSTR(filter_name_wide.as_ptr()),
                    pszSpec: PCWSTR(filter_spec_wide.as_ptr()),
                }];
                let _ = dialog.SetFileTypes(&filters);
                let _ = dialog.SetFileTypeIndex(1);
            }
            dialog
                .SetTitle(PCWSTR(title_wide.as_ptr()))
                .map_err(|e| format!("设置对话框标题失败: {e}"))?;

            let cancelled_hr = HRESULT::from_win32(ERROR_CANCELLED.0);
            match dialog.Show(None) {
                Ok(()) => {}
                Err(err) if err.code() == cancelled_hr => return Ok(None),
                Err(err) => return Err(format!("打开选择对话框失败: {err}")),
            }

            let item = dialog
                .GetResult()
                .map_err(|e| format!("读取所选路径失败: {e}"))?;
            let pwstr = item
                .GetDisplayName(SIGDN_FILESYSPATH)
                .map_err(|e| format!("读取路径名称失败: {e}"))?;
            let path_res = pwstr
                .to_string()
                .map_err(|e| format!("解析路径编码失败: {e}"));
            CoTaskMemFree(Some(pwstr.0 as *const core::ffi::c_void));
            let chosen = path_res?;
            Ok(Some(chosen))
        }
    });

    handle
        .join()
        .map_err(|_| "文件选择线程异常退出。".to_string())?
}

fn apply_selected_game_folder(raw_path: &str) -> Result<LauncherState, String> {
    let trimmed = raw_path.trim().trim_matches('"');
    if trimmed.is_empty() {
        return Err("目录路径不能为空。".to_string());
    }
    let normalized = normalize_game_dir(Path::new(trimmed));
    if !is_valid_bf1_dir_or_sandbox(&normalized) {
        return Err(format!(
            "所选目录中未找到 bf1.exe 或 BF1OFFLINE.exe，请确认选择的是《战地风云 1》游戏根目录（当前：{}）。",
            normalized.display()
        ));
    }

    let mut settings: LauncherSettings = load_launcher_settings();
    settings.game_dir = Some(normalized.to_string_lossy().to_string());
    save_launcher_settings(&settings)?;

    Ok(build_launcher_state("已更新游戏目录。"))
}

// =========================================================================
// Wave 7 Core Launcher Commands (9)
// =========================================================================

#[tauri::command]
fn get_launcher_state() -> Result<LauncherState, String> {
    Ok(build_launcher_state(""))
}

#[tauri::command]
async fn pick_game_folder() -> Result<Option<LauncherState>, String> {
    let picked = tauri::async_runtime::spawn_blocking(|| {
        pick_win32_path("选择《战地风云 1》游戏安装目录", true)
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

#[derive(Debug, Clone, Serialize)]
#[serde(rename_all = "camelCase")]
struct LaunchStatusEvent {
    stage: String,
    message: String,
}

#[tauri::command]
async fn launch_vr_game(app: tauri::AppHandle) -> Result<LauncherState, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let game_dir = resolve_effective_game_dir()
            .ok_or_else(|| "未检测到《战地风云 1》游戏目录，请先手动选择目录。".to_string())?;
        let payload = discover_payload_paths();
        let profsave = profsave_profile_path();
        let msg = launch_vr_game_for_dir_with_progress(
            &game_dir,
            payload.as_ref(),
            profsave.as_deref(),
            |stage, message| {
                let _ = app.emit(
                    "launch-status",
                    LaunchStatusEvent {
                        stage: stage.to_string(),
                        message: message.to_string(),
                    },
                );
            },
        )?;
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

#[tauri::command]
async fn get_environment_doctor() -> Result<EnvironmentDoctorReport, String> {
    tauri::async_runtime::spawn_blocking(build_environment_doctor_report)
        .await
        .map_err(|e| format!("环境体检任务中断: {e}"))
}

#[tauri::command]
async fn export_diagnostic_bundle() -> Result<DiagnosticBundleResult, String> {
    tauri::async_runtime::spawn_blocking(export_redacted_diagnostic_bundle)
        .await
        .map_err(|e| format!("导出诊断包任务中断: {e}"))?
}

// =========================================================================
// Wave 8 Offline Multiplayer (BF1BotAI-Full) IPC Commands (13)
// =========================================================================

#[tauri::command]
fn get_offline_mp_status() -> Result<OfflineMpStatus, String> {
    Ok(get_offline_mp_status_now(""))
}

#[tauri::command]
fn download_offline_mp_extension(use_mirror: Option<bool>) -> Result<OfflineMpStatus, String> {
    start_download_offline_mp_extension(use_mirror.unwrap_or(false))
}

#[tauri::command]
async fn pick_and_import_offline_mp_zip() -> Result<Option<OfflineMpStatus>, String> {
    let picked = tauri::async_runtime::spawn_blocking(|| {
        pick_win32_path("选择离线多人扩展包 (BF1BotAI-Full-v1.0.0.zip)", false)
    })
    .await
    .map_err(|e| format!("文件选择任务中断: {e}"))??;

    let Some(zip_str) = picked else {
        return Ok(None);
    };
    let status = start_import_offline_mp_zip(PathBuf::from(zip_str))?;
    Ok(Some(status))
}

#[tauri::command]
fn import_offline_mp_zip(zip_path: String) -> Result<OfflineMpStatus, String> {
    start_import_offline_mp_zip(PathBuf::from(zip_path.trim().trim_matches('"')))
}

#[tauri::command]
async fn deploy_offline_mp_to_sandbox() -> Result<OfflineMpStatus, String> {
    tauri::async_runtime::spawn_blocking(deploy_cached_offline_mp_now)
        .await
        .map_err(|e| format!("部署已缓存扩展任务中断: {e}"))?
}

#[tauri::command]
async fn set_offline_mp_ai_mode(ai_mode: String) -> Result<OfflineMpStatus, String> {
    tauri::async_runtime::spawn_blocking(move || set_offline_mp_ai_mode_now(&ai_mode))
        .await
        .map_err(|e| format!("切换 AI 模式任务中断: {e}"))?
}

#[tauri::command]
fn get_offline_mp_account() -> Result<OfflineMpAccount, String> {
    Ok(read_effective_offline_account())
}

#[tauri::command]
fn save_offline_mp_account(account: OfflineMpAccountInput) -> Result<OfflineMpAccount, String> {
    save_effective_offline_account(&account)
}

#[tauri::command]
fn diagnose_offline_mp_409() -> Result<OfflineMp409Report, String> {
    let target = resolve_effective_game_dir().and_then(|g| resolve_active_vr_sandbox_dir(&g));
    Ok(diagnose_409_in_dir(target.as_deref()))
}

#[tauri::command]
async fn fix_offline_mp_409() -> Result<OfflineMp409Report, String> {
    tauri::async_runtime::spawn_blocking(|| {
        let target = resolve_effective_game_dir().and_then(|g| resolve_active_vr_sandbox_dir(&g));
        fix_409_in_dir(target.as_deref())
    })
    .await
    .map_err(|e| format!("409 修复任务中断: {e}"))?
}

#[tauri::command]
fn load_offline_mp_settings() -> Result<OfflineMpSettings, String> {
    Ok(load_persisted_offline_settings())
}

#[tauri::command]
async fn save_offline_mp_settings(
    settings: OfflineMpSettings,
    hot_apply: Option<bool>,
) -> Result<OfflineMpSaveResult, String> {
    tauri::async_runtime::spawn_blocking(move || {
        save_offline_mp_settings_now(settings, hot_apply.unwrap_or(true))
    })
    .await
    .map_err(|e| format!("保存离线设置任务中断: {e}"))?
}

#[tauri::command]
async fn apply_offline_mp_preset(preset: String) -> Result<OfflineMpSaveResult, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let current = load_persisted_offline_settings();
        let mut next = match preset.as_str() {
            "range" => OfflineMpSettings::preset_range(),
            "battle64" => OfflineMpSettings::preset_battle64(),
            _ => return Err(format!("未知的战局预设: {preset}")),
        };
        next.ai_mode = current.ai_mode;
        save_offline_mp_settings_now(next, true)
    })
    .await
    .map_err(|e| format!("应用预设任务中断: {e}"))?
}

#[tauri::command]
async fn launch_offline_mp_vr(
    app: tauri::AppHandle,
    game_dir: Option<String>,
) -> Result<OfflineMpStatus, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let override_dir = game_dir
            .as_deref()
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .map(|s| normalize_game_dir(Path::new(s)));
        launch_offline_mp_vr_now_with_progress(override_dir.as_deref(), |stage, message| {
            let _ = app.emit(
                "launch-status",
                LaunchStatusEvent {
                    stage: stage.to_string(),
                    message: message.to_string(),
                },
            );
        })
    })
    .await
    .map_err(|e| format!("启动离线多人任务中断: {e}"))?
}

fn cleanup_stale_prev_exe_best_effort() {
    let Ok(cur_exe) = std::env::current_exe() else {
        return;
    };
    let Some(dir) = cur_exe.parent() else {
        return;
    };
    let prev = dir.join("BF1VRLauncher.prev.exe");
    if prev.is_file()
        && !prev
            .to_string_lossy()
            .eq_ignore_ascii_case(&cur_exe.to_string_lossy())
    {
        let _ = std::fs::remove_file(&prev);
    }
}

pub fn run() {
    cleanup_stale_prev_exe_best_effort();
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
            get_environment_doctor,
            export_diagnostic_bundle,
            get_offline_mp_status,
            download_offline_mp_extension,
            pick_and_import_offline_mp_zip,
            import_offline_mp_zip,
            deploy_offline_mp_to_sandbox,
            set_offline_mp_ai_mode,
            get_offline_mp_account,
            save_offline_mp_account,
            diagnose_offline_mp_409,
            fix_offline_mp_409,
            load_offline_mp_settings,
            save_offline_mp_settings,
            apply_offline_mp_preset,
            launch_offline_mp_vr,
        ])
        .run(tauri::generate_context!())
        .expect("error while running BF1 VR Launcher");
}
