(() => {
  'use strict';

  const DEFAULT_CONFIG = Object.freeze({
    snapTurnDegrees: 45.0,
    enableDynamic3DReticle: true,
    immersiveMode: false,
    enableComfortVignette: true,
    turretStickSensitivity: 1.0,
    tripodAimSensitivity: 1.0,
    oneHandedWeightDamping: 1.0,
    weaponAimPitchOffsetDeg: 0.0,
    resolutionScale: 1.0,
    openxrRuntime: 'auto',
  });

  const DEFAULT_OFFLINE_SETTINGS = Object.freeze({
    aiMode: 'OFFLINE_AI_READY',
    matchMode: 'Conquest',
    botCount: 63,
    aimErrorPercent: 0,
    navigate: true,
    bayonetCharge: true,
    mortars: true,
    behemoths: true,
    autoBoard: true,
    enablePlayerSeatPriority: true,
    enablePassengerApproach: true,
    fixedAaPauseTicks: 0,
    mortarEnabled: true,
    preferAmmoCrate: true,
    shotgunReactionMs: 250,
    smokeSight: false,
    bannedWeapons: '',
    difficulty: 2,
    strongWeapons: true,
    allowIncendiary: true,
    phase1Yield: true,
    phase1SupportBoost: true,
    phase1CoverCrouch: true,
    phase1Bipod: true,
    phase1RangeExt: true,
    phase1CapturePressure: true,
    perfSilentLog: true,
    vehicleBrainEnabled: true,
    allowTanks: true,
    allowTransports: true,
    allowAircraft: true,
    turretRealism: true,
    humanVehPriority: true,
    tankMode: 0,
    stationaryGate: 'all',
    behemothAiMode: 'on',
    humanVehGraceSec: 30,
  });

  const DEFAULT_OFFLINE_STATUS = Object.freeze({
    extensionDownloaded: false,
    extensionDeployed: false,
    aiMode: 'UNINSTALLED',
    downloadState: 'idle',
    downloadProgressPct: 0,
    downloadedBytes: 0,
    totalBytes: 0,
    downloadMessage: '',
    bf1OfflineRunning: false,
    bf1OfflinePid: null,
    aiMonitorState: 'idle',
    aiMonitorMessage: '',
    aiHooksMounted: false,
    statusMessage: '',
  });

  const DEFAULT_OFFLINE_ACCOUNT = Object.freeze({
    configExists: false,
    eaEmail: '',
    hasPassword: false,
    passwordLength: 0,
    passwordMask: '',
    playerName: '',
  });

  const PREVIEW_STATE = Object.freeze({
    launcherVersion: '0.0.4-beta3',
    gameDir: '',
    platform: 'Unknown',
    installMode: 'Uninstalled',
    dx11Ready: true,
    openxrRuntime: '未检测到',
    openxrReady: false,
    payloadReady: false,
    gameRunning: false,
    offlineMpInstalled: false,
    offlineMpAiMode: 'UNINSTALLED',
    offlineMpRunning: false,
    statusMessage: '当前为浏览器静态预览模式，请通过 Tauri 启动器运行完整功能。',
  });

  const PREVIEW_DOCTOR = Object.freeze({
    gpuName: '预览模式显卡（示例 12.0 GB）',
    gpuVramMb: 12288,
    gpuVramGb: 12.0,
    gpuAdapters: [],
    isDualGpuOptimus: false,
    dgpuPreferenceBound: false,
    recommendedResolutionScale: 0.9,
    cpuPhysicalCores: 8,
    cpuPCores: 8,
    cpuECores: 0,
    cpuLogicalThreads: 16,
    cpuIsHybrid: false,
    frostbiteWorkerCount: 8,
    activeOpenxrRuntime: '未检测到',
    openxrReady: false,
    configuredOpenxrRuntime: 'auto',
    profsaveExists: false,
    profsaveDx11Ready: true,
    profsaveWindowedReady: false,
    profsaveVsyncOff: true,
    profsaveHdrOff: true,
    profsaveVrReady: false,
    profsaveBackupExists: false,
    runningVrProcesses: [],
    runningConflictProcesses: [],
    frameGenWarningDetected: false,
    overallStatus: 'warn',
    hints: [
      {
        severity: 'info',
        title: '驱动插帧与覆盖层提醒',
        detail: '如使用 RTX 50 系 Smooth Motion、AMD AFMF 或 Lossless Scaling，建议在驱动中为 bf1.exe 关闭全局插帧。',
      },
    ],
  });

  const OPENXR_RUNTIME_LABELS = Object.freeze({
    auto: '自动识别',
    vdxr: 'Virtual Desktop (VDXR)',
    steamvr: 'SteamVR',
    oculus: 'Meta Quest Link',
    pico: 'PICO Connect',
  });

  const DIFFICULTY_LABELS = Object.freeze(['萌新', '休闲', '无限制', '硬核', '地狱']);

  const STATIONARY_GATE_LABELS = Object.freeze({
    all: '全部允许',
    no_aa: '仅禁防空炮 AA',
    none: '禁用全部固定武器',
  });

  const MONITOR_STATE_LABELS = Object.freeze({
    idle: '待机',
    waiting_process: '等待进程',
    waiting_module: '等待模块',
    injecting: '挂载中',
    active: '已激活',
    error: '异常',
  });

  const state = {
    activeTab: 'launch',
    busy: false,
    launcher: null,
    doctor: null,
    config: { ...DEFAULT_CONFIG },
    configLoaded: false,
    configDirty: false,

    offlineStatus: { ...DEFAULT_OFFLINE_STATUS },
    offlineAccount: { ...DEFAULT_OFFLINE_ACCOUNT },
    offlineSettings: { ...DEFAULT_OFFLINE_SETTINGS },
    offlineLoaded: false,
    offlineDirty: false,
    accountDirty: false,
    offlinePollTimer: null,
    offlinePollInFlight: false,
    prevDownloadState: 'idle',
    prevMonitorState: 'idle',

    launchNotice: null, // { tone: 'neutral' | 'ok' | 'warn' | 'err', text: string }
    offlineNotice: null,
    settingsNotice: null,
    activeLaunchTarget: null, // 'launch' | 'offline' | null
  };

  const els = {
    version: document.getElementById('launcher-version'),
    tabLaunch: document.getElementById('tab-launch'),
    tabOffline: document.getElementById('tab-offline'),
    tabSettings: document.getElementById('tab-settings'),
    panelLaunch: document.getElementById('panel-launch'),
    panelOffline: document.getElementById('panel-offline'),
    panelSettings: document.getElementById('panel-settings'),
    footerLaunch: document.getElementById('footer-launch'),
    footerOffline: document.getElementById('footer-offline'),
    footerSettings: document.getElementById('footer-settings'),

    // Launch tab
    platformTag: document.getElementById('platform-tag'),
    gameDirText: document.getElementById('game-dir-text'),
    btnRefresh: document.getElementById('btn-refresh'),
    btnPickDir: document.getElementById('btn-pick-dir'),
    envInstallStatus: document.getElementById('env-install-status'),
    envDx11Status: document.getElementById('env-dx11-status'),
    envOpenxrStatus: document.getElementById('env-openxr-status'),
    envOfflineStatus: document.getElementById('env-offline-status'),
    doctorOverallTag: document.getElementById('doctor-overall-tag'),
    btnDoctorRefresh: document.getElementById('btn-doctor-refresh'),
    btnExportDiag: document.getElementById('btn-export-diag'),
    doctorGpuText: document.getElementById('doctor-gpu-text'),
    doctorGpuTag: document.getElementById('doctor-gpu-tag'),
    doctorCpuText: document.getElementById('doctor-cpu-text'),
    doctorCpuTag: document.getElementById('doctor-cpu-tag'),
    doctorOpenxrText: document.getElementById('doctor-openxr-text'),
    doctorOpenxrTag: document.getElementById('doctor-openxr-tag'),
    doctorProfsaveTag: document.getElementById('doctor-profsave-tag'),
    doctorProfsaveBakTag: document.getElementById('doctor-profsave-bak-tag'),
    doctorHintsList: document.getElementById('doctor-hints-list'),
    launchNotice: document.getElementById('launch-notice'),
    launchFooterHint: document.getElementById('launch-footer-hint'),
    btnTertiaryAction: document.getElementById('btn-tertiary-action'),
    btnSecondaryAction: document.getElementById('btn-secondary-action'),
    btnPrimaryAction: document.getElementById('btn-primary-action'),

    // Offline tab: Package & AI mode
    offlinePkgStatus: document.getElementById('offline-pkg-status'),
    offlinePkgDesc: document.getElementById('offline-pkg-desc'),
    btnOfflineRefresh: document.getElementById('btn-offline-refresh'),
    offlineProgressWrap: document.getElementById('offline-progress-wrap'),
    offlineProgressStage: document.getElementById('offline-progress-stage'),
    offlineProgressMeta: document.getElementById('offline-progress-meta'),
    offlineProgressBar: document.getElementById('offline-progress-bar'),
    offlineProgressFill: document.getElementById('offline-progress-fill'),
    btnOfflineDownload: document.getElementById('btn-offline-download'),
    btnOfflineDownloadMirror: document.getElementById('btn-offline-download-mirror'),
    btnOfflineImport: document.getElementById('btn-offline-import'),
    btnOfflineDeployCached: document.getElementById('btn-offline-deploy-cached'),
    offlineMonitorRow: document.getElementById('offline-monitor-row'),
    offlineMonitorTag: document.getElementById('offline-monitor-tag'),
    offlineMonitorMsg: document.getElementById('offline-monitor-msg'),
    valAiEngineMode: document.getElementById('val-ai-engine-mode'),
    ctrlAiEngineMode: document.getElementById('ctrl-ai-engine-mode'),

    // Offline tab: Account & 409
    ctrlEaEmail: document.getElementById('ctrl-ea-email'),
    ctrlEaPassword: document.getElementById('ctrl-ea-password'),
    ctrlPlayerName: document.getElementById('ctrl-player-name'),
    btnSaveAccount: document.getElementById('btn-save-account'),
    offline409Status: document.getElementById('offline-409-status'),
    btnDiagnose409: document.getElementById('btn-diagnose-409'),
    btnFix409: document.getElementById('btn-fix-409'),

    // Offline tab: Match & presets
    btnPresetRange: document.getElementById('btn-preset-range'),
    btnPresetBattle: document.getElementById('btn-preset-battle'),
    ctrlMatchMode: document.getElementById('ctrl-match-mode'),
    ctrlBotCount: document.getElementById('ctrl-bot-count'),
    ctrlBotCountRange: document.getElementById('ctrl-bot-count-range'),
    ctrlAimError: document.getElementById('ctrl-aim-error'),
    ctrlAimErrorRange: document.getElementById('ctrl-aim-error-range'),
    ctrlBotNavigate: document.getElementById('ctrl-bot-navigate'),

    // Offline tab: Infantry brain
    valAiDifficulty: document.getElementById('val-ai-difficulty'),
    ctrlAiDifficulty: document.getElementById('ctrl-ai-difficulty'),
    ctrlProWeapons: document.getElementById('ctrl-pro-weapons'),
    ctrlBayonetCharge: document.getElementById('ctrl-bayonet-charge'),
    ctrlMortars: document.getElementById('ctrl-mortars'),
    ctrlMortarEnabled: document.getElementById('ctrl-mortar-enabled'),
    ctrlIncendiary: document.getElementById('ctrl-incendiary'),
    ctrlCoverCrouch: document.getElementById('ctrl-cover-crouch'),
    ctrlBipod: document.getElementById('ctrl-bipod'),
    ctrlSupportBoost: document.getElementById('ctrl-support-boost'),
    ctrlRangeExt: document.getElementById('ctrl-range-ext'),
    ctrlCapturePressure: document.getElementById('ctrl-capture-pressure'),
    ctrlMedicYield: document.getElementById('ctrl-medic-yield'),
    ctrlPreferAmmo: document.getElementById('ctrl-prefer-ammo'),
    ctrlSmokeSight: document.getElementById('ctrl-smoke-sight'),
    ctrlPerfSilent: document.getElementById('ctrl-perf-silent'),
    ctrlShotgunReactionMs: document.getElementById('ctrl-shotgun-reaction-ms'),
    ctrlBannedWeapons: document.getElementById('ctrl-banned-weapons'),

    // Offline tab: Vehicle brain
    ctrlVehicleBrainEnabled: document.getElementById('ctrl-vehicle-brain-enabled'),
    valStationaryGate: document.getElementById('val-stationary-gate'),
    ctrlStationaryGate: document.getElementById('ctrl-stationary-gate'),
    ctrlTankMode: document.getElementById('ctrl-tank-mode'),
    ctrlBehemothAiMode: document.getElementById('ctrl-behemoth-ai-mode'),
    ctrlAllowTanks: document.getElementById('ctrl-allow-tanks'),
    ctrlAllowTransports: document.getElementById('ctrl-allow-transports'),
    ctrlAllowAircraft: document.getElementById('ctrl-allow-aircraft'),
    ctrlTurretRealism: document.getElementById('ctrl-turret-realism'),
    ctrlHumanVehPriority: document.getElementById('ctrl-human-veh-priority'),
    ctrlBehemoths: document.getElementById('ctrl-behemoths'),
    ctrlPlayerSeatPriority: document.getElementById('ctrl-player-seat-priority'),
    ctrlAutoBoard: document.getElementById('ctrl-auto-board'),
    ctrlPassengerApproach: document.getElementById('ctrl-passenger-approach'),
    ctrlFixedAaPauseTicks: document.getElementById('ctrl-fixed-aa-pause-ticks'),
    ctrlVehicleGraceSec: document.getElementById('ctrl-vehicle-grace-sec'),

    offlineNotice: document.getElementById('offline-notice'),
    offlineFooterHint: document.getElementById('offline-footer-hint'),
    btnOfflineSave: document.getElementById('btn-offline-save'),
    btnOfflineLaunch: document.getElementById('btn-offline-launch'),

    // Settings tab
    ctrlOpenxrRuntime: document.getElementById('ctrl-openxr-runtime'),
    valOpenxrRuntime: document.getElementById('val-openxr-runtime'),
    tagResRecommend: document.getElementById('tag-res-recommend'),
    valResScale: document.getElementById('val-res-scale'),
    ctrlResScalePresets: document.getElementById('ctrl-res-scale-presets'),
    ctrlResScale: document.getElementById('ctrl-res-scale'),
    ctrlSnapTurn: document.getElementById('ctrl-snap-turn'),
    valSnapTurn: document.getElementById('val-snap-turn'),
    ctrlTurretSens: document.getElementById('ctrl-turret-sens'),
    valTurretSens: document.getElementById('val-turret-sens'),
    ctrlTripodSens: document.getElementById('ctrl-tripod-sens'),
    valTripodSens: document.getElementById('val-tripod-sens'),
    ctrlWeightDamp: document.getElementById('ctrl-weight-damp'),
    valWeightDamp: document.getElementById('val-weight-damp'),
    ctrlPitchOffset: document.getElementById('ctrl-pitch-offset'),
    valPitchOffset: document.getElementById('val-pitch-offset'),
    ctrlReticle: document.getElementById('ctrl-reticle'),
    ctrlImmersiveMode: document.getElementById('ctrl-immersive-mode'),
    ctrlVignette: document.getElementById('ctrl-vignette'),
    settingsNotice: document.getElementById('settings-notice'),
    btnResetConfig: document.getElementById('btn-reset-config'),
    btnSaveConfig: document.getElementById('btn-save-config'),
  };

  function getTauriInvoke() {
    if (window.__TAURI__ && window.__TAURI__.core && typeof window.__TAURI__.core.invoke === 'function') {
      return window.__TAURI__.core.invoke;
    }
    return null;
  }

  async function invokeCommand(cmd, args) {
    const invoke = getTauriInvoke();
    if (!invoke) {
      if (cmd === 'get_launcher_state') {
        return { ...PREVIEW_STATE };
      }
      if (cmd === 'get_environment_doctor') {
        return { ...PREVIEW_DOCTOR };
      }
      if (cmd === 'export_diagnostic_bundle') {
        return {
          savedPath: '<USER>\\Desktop\\BF1VR_Diagnostic_preview.txt',
          fileSizeBytes: 2048,
          summary: '预览模式下已模拟生成脱敏诊断包（正式运行将写入桌面）。',
        };
      }
      if (cmd === 'load_vr_config' || cmd === 'reset_vr_config') {
        return { ...DEFAULT_CONFIG };
      }
      if (cmd === 'save_vr_config' && args && args.config) {
        return { ...args.config };
      }
      if (cmd === 'get_offline_mp_status') {
        return { ...DEFAULT_OFFLINE_STATUS };
      }
      if (cmd === 'deploy_offline_mp_to_sandbox') {
        return {
          ...DEFAULT_OFFLINE_STATUS,
          extensionDownloaded: true,
          extensionDeployed: true,
          downloadState: 'ready',
          statusMessage: '预览模式下已模拟将缓存扩展部署至 VR 沙盒。',
        };
      }
      if (cmd === 'get_offline_mp_account') {
        return { ...DEFAULT_OFFLINE_ACCOUNT };
      }
      if (cmd === 'load_offline_mp_settings') {
        return { ...DEFAULT_OFFLINE_SETTINGS };
      }
      if (cmd === 'save_offline_mp_settings' && args && args.settings) {
        return {
          settings: { ...DEFAULT_OFFLINE_SETTINGS, ...args.settings },
          hotApplied: false,
          needsRestart: false,
          message: '预览模式下已更新当前参数。',
        };
      }
      if (cmd === 'apply_offline_mp_preset' && args) {
        const next = args.preset === 'range'
          ? { ...state.offlineSettings, botCount: 1, aimErrorPercent: 100 }
          : { ...DEFAULT_OFFLINE_SETTINGS, botCount: 63, aimErrorPercent: 0 };
        return {
          settings: next,
          hotApplied: false,
          needsRestart: false,
          message: args.preset === 'range' ? '已应用单人靶场练习预设（预览）。' : '已应用 64 人标准大战预设（预览）。',
        };
      }
      throw new Error('当前处于浏览器预览环境，无法调用本地启动器接口。');
    }
    return args === undefined ? invoke(cmd) : invoke(cmd, args);
  }

  function formatError(err) {
    if (typeof err === 'string' && err.trim().length > 0) {
      return err.trim();
    }
    if (err && typeof err.message === 'string' && err.message.trim().length > 0) {
      return err.message.trim();
    }
    return '操作未能完成，请检查游戏目录权限与运行环境后重试。';
  }

  function clampInt(val, min, max, fallback) {
    const num = Math.round(Number(val));
    if (!Number.isFinite(num)) {
      return fallback;
    }
    return Math.min(max, Math.max(min, num));
  }

  function formatMegabytes(bytes) {
    const num = Number(bytes);
    if (!Number.isFinite(num) || num <= 0) {
      return '0.0 MB';
    }
    return `${(num / (1024 * 1024)).toFixed(1)} MB`;
  }

  function setNotice(el, notice) {
    if (!notice || !notice.text) {
      el.textContent = '';
      el.className = 'notice-bar is-hidden';
      return;
    }
    const toneClass =
      notice.tone === 'ok' ? 'is-ok'
        : notice.tone === 'warn' ? 'is-warn'
        : notice.tone === 'err' ? 'is-err'
        : '';
    el.textContent = notice.text;
    el.className = toneClass ? `notice-bar ${toneClass}` : 'notice-bar';
  }

  function formatPitch(deg) {
    const num = Number(deg);
    if (!Number.isFinite(num) || Math.abs(num) < 0.05) {
      return '0.0°';
    }
    const sign = num > 0 ? '+' : '';
    return `${sign}${num.toFixed(1)}°`;
  }

  function isDownloadActive(dlState) {
    return dlState === 'downloading' || dlState === 'verifying' || dlState === 'extracting';
  }

  function isMonitorActive(monState) {
    return monState === 'waiting_process' || monState === 'waiting_module' || monState === 'injecting';
  }

  function updateSegmentedGroup(container, activeValue, disabled) {
    const buttons = container.querySelectorAll('.seg-btn');
    const target = String(activeValue);
    buttons.forEach((btn) => {
      const selected = btn.dataset.value === target;
      btn.classList.toggle('is-selected', selected);
      btn.setAttribute('aria-checked', String(selected));
      btn.disabled = disabled;
    });
  }

  function renderAllPanels() {
    renderLaunchPanel();
    renderOfflinePanel();
    renderSettingsPanel();
  }

  function setActiveTab(tab) {
    state.activeTab = tab;
    const isLaunch = tab === 'launch';
    const isOffline = tab === 'offline';
    const isSettings = tab === 'settings';

    els.tabLaunch.classList.toggle('is-active', isLaunch);
    els.tabLaunch.setAttribute('aria-selected', String(isLaunch));
    els.tabOffline.classList.toggle('is-active', isOffline);
    els.tabOffline.setAttribute('aria-selected', String(isOffline));
    els.tabSettings.classList.toggle('is-active', isSettings);
    els.tabSettings.setAttribute('aria-selected', String(isSettings));

    els.panelLaunch.hidden = !isLaunch;
    els.panelOffline.hidden = !isOffline;
    els.panelSettings.hidden = !isSettings;

    els.footerLaunch.hidden = !isLaunch;
    els.footerOffline.hidden = !isOffline;
    els.footerSettings.hidden = !isSettings;

    if (isSettings && !state.configLoaded) {
      loadConfig(false);
    }
    if (isOffline && !state.offlineLoaded) {
      loadOfflineData(false);
    }
  }

  function renderLaunchPanel() {
    const info = state.launcher;
    if (!info) {
      return;
    }

    els.version.textContent = info.launcherVersion || '0.0.4-beta2';

    // Platform badge
    const platformLabel =
      info.platform === 'Steam' ? 'Steam'
        : info.platform === 'EA App' ? 'EA App'
        : '未识别';
    els.platformTag.textContent = platformLabel;
    els.platformTag.className = 'tag tag-neutral';

    // Game directory path
    const hasDir = Boolean(info.gameDir && info.gameDir.trim().length > 0);
    if (hasDir) {
      els.gameDirText.textContent = info.gameDir;
      els.gameDirText.title = info.gameDir;
      els.gameDirText.classList.remove('is-empty');
    } else {
      els.gameDirText.textContent = '未检测到游戏安装目录，请点击右侧更改目录';
      els.gameDirText.title = '';
      els.gameDirText.classList.add('is-empty');
    }

    const anyGameRunning = Boolean(info.gameRunning || info.offlineMpRunning);

    // Row 1: Install / runtime status
    if (anyGameRunning) {
      els.envInstallStatus.textContent = info.offlineMpRunning ? '离线战局运行中' : '游戏运行中';
      els.envInstallStatus.className = 'tag tag-warn';
    } else if (!hasDir) {
      els.envInstallStatus.textContent = '未指定目录';
      els.envInstallStatus.className = 'tag tag-warn';
    } else if (info.installMode === 'VRReady') {
      els.envInstallStatus.textContent = 'VR 模式已启用';
      els.envInstallStatus.className = 'tag tag-ok';
    } else if (info.installMode === 'VanillaOnline') {
      els.envInstallStatus.textContent = '原版纯净可联机';
      els.envInstallStatus.className = 'tag tag-ok';
    } else {
      els.envInstallStatus.textContent = '待安装';
      els.envInstallStatus.className = 'tag tag-warn';
    }

    // Row 2: Graphics API (DX11)
    if (info.dx11Ready) {
      els.envDx11Status.textContent = 'DirectX 11（就绪）';
      els.envDx11Status.className = 'env-text';
    } else {
      els.envDx11Status.textContent = '需切换 DX11';
      els.envDx11Status.className = 'tag tag-warn';
    }

    // Row 3: OpenXR Runtime
    if (info.openxrReady && info.openxrRuntime && info.openxrRuntime !== '未检测到') {
      els.envOpenxrStatus.textContent = info.openxrRuntime;
      els.envOpenxrStatus.className = 'env-text';
    } else {
      els.envOpenxrStatus.textContent = info.openxrRuntime || '未检测到';
      els.envOpenxrStatus.className = 'tag tag-warn';
    }

    // Row 4: Offline Multiplayer component
    const offlineInstalled = Boolean(info.offlineMpInstalled);
    const offlineAiMode = info.offlineMpAiMode || 'UNINSTALLED';
    if (info.offlineMpRunning) {
      els.envOfflineStatus.textContent = '运行中';
      els.envOfflineStatus.className = 'tag tag-warn';
    } else if (!offlineInstalled || offlineAiMode === 'UNINSTALLED') {
      els.envOfflineStatus.textContent = '未安装';
      els.envOfflineStatus.className = 'tag tag-neutral';
    } else if (offlineAiMode === 'OFFLINE_AI_READY') {
      els.envOfflineStatus.textContent = '已就绪（强化 AI）';
      els.envOfflineStatus.className = 'tag tag-ok';
    } else {
      els.envOfflineStatus.textContent = '已就绪（原版 bf1bot）';
      els.envOfflineStatus.className = 'tag tag-ok';
    }

    // Footer buttons & contextual hint
    const mode = info.installMode || 'Uninstalled';
    if (mode === 'VRReady' && offlineInstalled) {
      els.btnTertiaryAction.textContent = '还原正版联机';
      els.btnTertiaryAction.dataset.action = 'restore';
      els.btnTertiaryAction.classList.remove('is-hidden');
      els.btnSecondaryAction.textContent = '启动离线战局';
      els.btnSecondaryAction.dataset.action = 'launch_offline';
      els.btnPrimaryAction.textContent = '启动单人战役';
      els.btnPrimaryAction.dataset.action = 'launch';
      els.launchFooterHint.textContent = '支持单人战役与离线多人战局，在线联机前请还原正版。';
    } else if (mode === 'VRReady') {
      els.btnTertiaryAction.classList.add('is-hidden');
      els.btnTertiaryAction.dataset.action = '';
      els.btnSecondaryAction.textContent = '还原正版联机';
      els.btnSecondaryAction.dataset.action = 'restore';
      els.btnPrimaryAction.textContent = '启动单人战役';
      els.btnPrimaryAction.dataset.action = 'launch';
      els.launchFooterHint.textContent = '仅限单人战役离线体验，多人联机前请先还原正版。';
    } else if (mode === 'VanillaOnline') {
      els.btnTertiaryAction.classList.add('is-hidden');
      els.btnTertiaryAction.dataset.action = '';
      els.btnSecondaryAction.textContent = '仅启用 VR 模式';
      els.btnSecondaryAction.dataset.action = 'install';
      els.btnPrimaryAction.textContent = '启用并启动 VR';
      els.btnPrimaryAction.dataset.action = 'launch';
      els.launchFooterHint.textContent = '当前为官方纯净原版，可正常进行在线多人联机。';
    } else {
      els.btnTertiaryAction.classList.add('is-hidden');
      els.btnTertiaryAction.dataset.action = '';
      els.btnSecondaryAction.textContent = '安装并启动游戏';
      els.btnSecondaryAction.dataset.action = 'launch';
      els.btnPrimaryAction.textContent = '安装 VR 模式';
      els.btnPrimaryAction.dataset.action = 'install';
      els.launchFooterHint.textContent = '采用目录隔离方案，不修改原版游戏资产文件。';
    }

    // Notice priority
    let activeNotice = state.launchNotice;
    if (!activeNotice) {
      if (!info.payloadReady && mode === 'Uninstalled') {
        activeNotice = {
          tone: 'err',
          text: '未在启动器同级目录找到 mod/dxgi.dll 或 runtime/bf1.exe，请完整解压发布包后再安装。',
        };
      } else if (anyGameRunning) {
        activeNotice = {
          tone: 'warn',
          text: '检测到游戏进程正在运行，请先关闭游戏再执行模式切换或重新启动。',
        };
      } else if (info.statusMessage) {
        activeNotice = { tone: 'neutral', text: info.statusMessage };
      }
    }
    setNotice(els.launchNotice, activeNotice);

    const cannotMutate = state.busy || !hasDir || anyGameRunning || isDownloadActive(state.offlineStatus.downloadState);
    const needsPayloadForInstall = !info.payloadReady && mode === 'Uninstalled';

    els.btnRefresh.disabled = state.busy;
    els.btnPickDir.disabled = state.busy;
    els.btnDoctorRefresh.disabled = state.busy;
    els.btnExportDiag.disabled = state.busy;

    if (mode === 'VRReady' || mode === 'VanillaOnline') {
      els.btnTertiaryAction.disabled = cannotMutate;
      els.btnPrimaryAction.disabled = cannotMutate;
      els.btnSecondaryAction.disabled = cannotMutate;
    } else {
      els.btnTertiaryAction.disabled = true;
      els.btnPrimaryAction.disabled = cannotMutate || needsPayloadForInstall;
      els.btnSecondaryAction.disabled = cannotMutate || needsPayloadForInstall;
    }

    renderDoctorCard();
  }

  function renderDoctorCard() {
    const doc = state.doctor;
    if (!doc) {
      els.doctorOverallTag.textContent = '检测中';
      els.doctorOverallTag.className = 'tag tag-neutral';
      return;
    }

    if (doc.overallStatus === 'ok') {
      els.doctorOverallTag.textContent = '状态良好';
      els.doctorOverallTag.className = 'tag tag-ok';
    } else if (doc.overallStatus === 'err') {
      els.doctorOverallTag.textContent = '需处理';
      els.doctorOverallTag.className = 'tag tag-err';
    } else {
      els.doctorOverallTag.textContent = '建议关注';
      els.doctorOverallTag.className = 'tag tag-warn';
    }

    // GPU & VRAM + Optimus dGPU binding status
    const vramStr = doc.gpuVramMb > 0 ? ` · ${Number(doc.gpuVramGb).toFixed(1)} GB` : '';
    els.doctorGpuText.textContent = `${doc.gpuName || '未检测到硬件显卡'}${vramStr}`;
    if (doc.isDualGpuOptimus) {
      els.doctorGpuTag.classList.remove('is-hidden');
      if (doc.dgpuPreferenceBound) {
        els.doctorGpuTag.textContent = '双显卡 · 独显已绑定';
        els.doctorGpuTag.className = 'tag tag-ok';
      } else {
        els.doctorGpuTag.textContent = '双显卡 · 待绑定独显';
        els.doctorGpuTag.className = 'tag tag-warn';
      }
    } else if (doc.dgpuPreferenceBound) {
      els.doctorGpuTag.classList.remove('is-hidden');
      els.doctorGpuTag.textContent = '已绑定高性能独显';
      els.doctorGpuTag.className = 'tag tag-ok';
    } else {
      els.doctorGpuTag.classList.add('is-hidden');
    }

    // CPU Topology & Frostbite worker count
    const workerCount = Number(doc.frostbiteWorkerCount) || 4;
    if (doc.cpuIsHybrid) {
      els.doctorCpuText.textContent = `${doc.cpuPhysicalCores}核 / ${doc.cpuLogicalThreads}线程（${doc.cpuPCores}P + ${doc.cpuECores}E）`;
      els.doctorCpuTag.classList.remove('is-hidden');
      els.doctorCpuTag.textContent = `寒霜 ${workerCount} P核线程`;
      els.doctorCpuTag.className = 'tag tag-ok';
    } else {
      els.doctorCpuText.textContent = `${doc.cpuPhysicalCores}核 / ${doc.cpuLogicalThreads}线程`;
      els.doctorCpuTag.classList.remove('is-hidden');
      els.doctorCpuTag.textContent = `寒霜 ${workerCount} 线程`;
      els.doctorCpuTag.className = 'tag tag-neutral';
    }

    // OpenXR runtime + route preference
    const cfgRt = OPENXR_RUNTIME_LABELS[doc.configuredOpenxrRuntime] || doc.configuredOpenxrRuntime || '自动识别';
    els.doctorOpenxrText.textContent = `${doc.activeOpenxrRuntime || '未检测到'} · 策略: ${cfgRt}`;
    if (Array.isArray(doc.runningVrProcesses) && doc.runningVrProcesses.length > 0) {
      els.doctorOpenxrTag.classList.remove('is-hidden');
      els.doctorOpenxrTag.textContent = `运行中: ${doc.runningVrProcesses.slice(0, 2).join(', ')}`;
      els.doctorOpenxrTag.className = 'tag tag-ok';
    } else if (!doc.openxrReady) {
      els.doctorOpenxrTag.classList.remove('is-hidden');
      els.doctorOpenxrTag.textContent = '未就绪';
      els.doctorOpenxrTag.className = 'tag tag-err';
    } else {
      els.doctorOpenxrTag.classList.add('is-hidden');
    }

    // PROFSAVE_profile VR health
    if (!doc.profsaveExists) {
      els.doctorProfsaveTag.textContent = '未生成配置文件（首次启动游戏后创建）';
      els.doctorProfsaveTag.className = 'tag tag-neutral';
    } else if (doc.profsaveVrReady) {
      els.doctorProfsaveTag.textContent = 'DX11 + 窗口化 + 无锁帧已就绪';
      els.doctorProfsaveTag.className = 'tag tag-ok';
    } else {
      const missing = [];
      if (!doc.profsaveDx11Ready) missing.push('DX12');
      if (!doc.profsaveWindowedReady) missing.push('全屏/无边框');
      if (!doc.profsaveVsyncOff) missing.push('垂直同步');
      if (!doc.profsaveHdrOff) missing.push('HDR');
      els.doctorProfsaveTag.textContent = `启动时自动规范化（${missing.join(' / ')}）`;
      els.doctorProfsaveTag.className = 'tag tag-warn';
    }
    if (doc.profsaveBackupExists) {
      els.doctorProfsaveBakTag.classList.remove('is-hidden');
      els.doctorProfsaveBakTag.className = 'tag tag-ok';
    } else {
      els.doctorProfsaveBakTag.classList.add('is-hidden');
    }

    // Actionable hints list
    const hints = Array.isArray(doc.hints) ? doc.hints : [];
    els.doctorHintsList.textContent = '';
    if (hints.length === 0) {
      els.doctorHintsList.classList.add('is-hidden');
      return;
    }

    els.doctorHintsList.classList.remove('is-hidden');
    const severityLabels = {
      ok: { text: '就绪', cls: 'tag-ok', itemCls: 'is-ok' },
      warn: { text: '注意', cls: 'tag-warn', itemCls: 'is-warn' },
      err: { text: '异常', cls: 'tag-err', itemCls: 'is-err' },
      info: { text: '建议', cls: 'tag-neutral', itemCls: '' },
    };

    hints.forEach((hint) => {
      const meta = severityLabels[hint.severity] || severityLabels.info;
      const li = document.createElement('li');
      li.className = meta.itemCls ? `doctor-hint-item ${meta.itemCls}` : 'doctor-hint-item';

      const badge = document.createElement('span');
      badge.className = `tag ${meta.cls} doctor-hint-badge`;
      badge.textContent = meta.text;

      const copy = document.createElement('div');
      copy.className = 'doctor-hint-copy';

      const title = document.createElement('span');
      title.className = 'doctor-hint-title';
      title.textContent = hint.title || '';

      const detail = document.createElement('span');
      detail.className = 'doctor-hint-detail';
      detail.textContent = hint.detail || '';

      copy.appendChild(title);
      copy.appendChild(detail);
      li.appendChild(badge);
      li.appendChild(copy);
      els.doctorHintsList.appendChild(li);
    });
  }

  function renderOfflinePanel() {
    const st = state.offlineStatus;
    const acc = state.offlineAccount;
    const cfg = state.offlineSettings;
    const dlState = st.downloadState || 'idle';
    const dlActive = isDownloadActive(dlState);
    const hasDir = Boolean(state.launcher && state.launcher.gameDir && state.launcher.gameDir.trim().length > 0);
    const disabledAll = state.busy || dlActive;

    // Package status badge
    if (dlState === 'downloading') {
      els.offlinePkgStatus.textContent = '下载中';
      els.offlinePkgStatus.className = 'tag tag-warn';
    } else if (dlState === 'verifying') {
      els.offlinePkgStatus.textContent = '校验中';
      els.offlinePkgStatus.className = 'tag tag-warn';
    } else if (dlState === 'extracting') {
      els.offlinePkgStatus.textContent = '解压部署中';
      els.offlinePkgStatus.className = 'tag tag-warn';
    } else if (dlState === 'error') {
      els.offlinePkgStatus.textContent = '部署异常';
      els.offlinePkgStatus.className = 'tag tag-err';
    } else if (st.extensionDeployed) {
      els.offlinePkgStatus.textContent = '已部署';
      els.offlinePkgStatus.className = 'tag tag-ok';
    } else {
      els.offlinePkgStatus.textContent = '未安装';
      els.offlinePkgStatus.className = 'tag tag-neutral';
    }

    // Download progress bar
    if (dlActive) {
      const pct = Math.max(0, Math.min(100, Number(st.downloadProgressPct) || 0));
      const stageText =
        st.downloadMessage
        || (dlState === 'downloading' ? '正在下载离线多人扩展包…'
          : dlState === 'verifying' ? '正在校验 SHA-256 完整性…'
          : '正在解压并部署至 VR 沙盒…');
      els.offlineProgressWrap.classList.remove('is-hidden');
      els.offlineProgressStage.textContent = stageText;
      const bytesText =
        st.totalBytes > 0
          ? `${pct.toFixed(1)}% · ${formatMegabytes(st.downloadedBytes)} / ${formatMegabytes(st.totalBytes)}`
          : `${pct.toFixed(1)}%`;
      els.offlineProgressMeta.textContent = bytesText;
      els.offlineProgressBar.setAttribute('aria-valuenow', String(Math.round(pct)));
      els.offlineProgressFill.style.width = `${pct.toFixed(1)}%`;
    } else {
      els.offlineProgressWrap.classList.add('is-hidden');
    }

    // Live AI monitor status row
    const monState = st.aiMonitorState || 'idle';
    if (st.bf1OfflineRunning || monState !== 'idle') {
      els.offlineMonitorRow.classList.remove('is-hidden');
      els.offlineMonitorTag.textContent = MONITOR_STATE_LABELS[monState] || monState;
      if (monState === 'active' || st.aiHooksMounted) {
        els.offlineMonitorTag.className = 'tag tag-ok';
      } else if (monState === 'error') {
        els.offlineMonitorTag.className = 'tag tag-err';
      } else if (isMonitorActive(monState) || st.bf1OfflineRunning) {
        els.offlineMonitorTag.className = 'tag tag-warn';
      } else {
        els.offlineMonitorTag.className = 'tag tag-neutral';
      }
      const pidSuffix = st.bf1OfflinePid ? ` (PID ${st.bf1OfflinePid})` : '';
      els.offlineMonitorMsg.textContent = st.aiMonitorMessage || (st.bf1OfflineRunning ? `BF1OFFLINE.exe 运行中${pidSuffix}` : '');
    } else {
      els.offlineMonitorRow.classList.add('is-hidden');
    }

    els.btnOfflineRefresh.disabled = state.busy;
    els.btnOfflineDownload.disabled = disabledAll || !hasDir;
    els.btnOfflineDownloadMirror.disabled = disabledAll || !hasDir;
    els.btnOfflineImport.disabled = disabledAll || !hasDir;
    const showDeployCached = Boolean(st.extensionDownloaded && (!st.extensionDeployed || dlState === 'error'));
    els.btnOfflineDeployCached.classList.toggle('is-hidden', !showDeployCached);
    els.btnOfflineDeployCached.disabled = disabledAll || !hasDir;

    // AI Engine Mode segmented toggle
    const activeAiMode = cfg.aiMode === 'VANILLA_BF1BOT' ? 'VANILLA_BF1BOT' : 'OFFLINE_AI_READY';
    els.valAiEngineMode.textContent = activeAiMode === 'OFFLINE_AI_READY' ? '强化双大脑 AI' : '纯净原版 bf1bot';
    updateSegmentedGroup(els.ctrlAiEngineMode, activeAiMode, disabledAll || Boolean(st.bf1OfflineRunning));

    // Account inputs (never overwrite unsaved user typing during polling, focus, or button clicks)
    if (!state.accountDirty && document.activeElement !== els.ctrlEaEmail) {
      els.ctrlEaEmail.value = acc.eaEmail || '';
    }
    if (!state.accountDirty && document.activeElement !== els.ctrlPlayerName) {
      els.ctrlPlayerName.value = acc.playerName || '';
    }
    els.ctrlEaPassword.placeholder = acc.hasPassword
      ? `已保存密码（${acc.passwordMask || '已加密存储'}，留空保持不变）`
      : '未设置密码';

    els.ctrlEaEmail.disabled = disabledAll;
    els.ctrlEaPassword.disabled = disabledAll;
    els.ctrlPlayerName.disabled = disabledAll;
    els.btnSaveAccount.disabled = disabledAll || !hasDir;
    els.btnDiagnose409.disabled = disabledAll;
    els.btnFix409.disabled = disabledAll;

    // Match & presets
    els.btnPresetRange.disabled = disabledAll;
    els.btnPresetBattle.disabled = disabledAll;
    els.ctrlMatchMode.value = cfg.matchMode || 'Conquest';
    els.ctrlMatchMode.disabled = disabledAll;

    const botCount = clampInt(cfg.botCount, 1, 255, 63);
    els.ctrlBotCount.value = String(botCount);
    els.ctrlBotCountRange.value = String(botCount);
    els.ctrlBotCount.disabled = disabledAll;
    els.ctrlBotCountRange.disabled = disabledAll;

    const aimError = clampInt(cfg.aimErrorPercent, 0, 100, 0);
    els.ctrlAimError.value = String(aimError);
    els.ctrlAimErrorRange.value = String(aimError);
    els.ctrlAimError.disabled = disabledAll;
    els.ctrlAimErrorRange.disabled = disabledAll;

    els.ctrlBotNavigate.checked = Boolean(cfg.navigate);
    els.ctrlBotNavigate.disabled = disabledAll;

    // Infantry brain
    const diff = clampInt(cfg.difficulty, 0, 4, 2);
    els.valAiDifficulty.textContent = DIFFICULTY_LABELS[diff] || '无限制';
    updateSegmentedGroup(els.ctrlAiDifficulty, diff, disabledAll);

    els.ctrlProWeapons.checked = Boolean(cfg.strongWeapons);
    els.ctrlProWeapons.disabled = disabledAll;
    els.ctrlBayonetCharge.checked = Boolean(cfg.bayonetCharge);
    els.ctrlBayonetCharge.disabled = disabledAll;
    els.ctrlMortars.checked = Boolean(cfg.mortars);
    els.ctrlMortars.disabled = disabledAll;
    els.ctrlMortarEnabled.checked = Boolean(cfg.mortarEnabled);
    els.ctrlMortarEnabled.disabled = disabledAll;
    els.ctrlIncendiary.checked = Boolean(cfg.allowIncendiary);
    els.ctrlIncendiary.disabled = disabledAll;
    els.ctrlCoverCrouch.checked = Boolean(cfg.phase1CoverCrouch);
    els.ctrlCoverCrouch.disabled = disabledAll;
    els.ctrlBipod.checked = Boolean(cfg.phase1Bipod);
    els.ctrlBipod.disabled = disabledAll;
    els.ctrlSupportBoost.checked = Boolean(cfg.phase1SupportBoost);
    els.ctrlSupportBoost.disabled = disabledAll;
    els.ctrlRangeExt.checked = Boolean(cfg.phase1RangeExt);
    els.ctrlRangeExt.disabled = disabledAll;
    els.ctrlCapturePressure.checked = Boolean(cfg.phase1CapturePressure);
    els.ctrlCapturePressure.disabled = disabledAll;
    els.ctrlMedicYield.checked = Boolean(cfg.phase1Yield);
    els.ctrlMedicYield.disabled = disabledAll;
    els.ctrlPreferAmmo.checked = Boolean(cfg.preferAmmoCrate);
    els.ctrlPreferAmmo.disabled = disabledAll;
    els.ctrlSmokeSight.checked = Boolean(cfg.smokeSight);
    els.ctrlSmokeSight.disabled = disabledAll;
    els.ctrlPerfSilent.checked = Boolean(cfg.perfSilentLog);
    els.ctrlPerfSilent.disabled = disabledAll;

    if (document.activeElement !== els.ctrlShotgunReactionMs) {
      els.ctrlShotgunReactionMs.value = String(clampInt(cfg.shotgunReactionMs, 0, 2000, 250));
    }
    els.ctrlShotgunReactionMs.disabled = disabledAll;

    if (document.activeElement !== els.ctrlBannedWeapons) {
      els.ctrlBannedWeapons.value = cfg.bannedWeapons || '';
    }
    els.ctrlBannedWeapons.disabled = disabledAll;

    // Vehicle brain
    els.ctrlVehicleBrainEnabled.checked = Boolean(cfg.vehicleBrainEnabled);
    els.ctrlVehicleBrainEnabled.disabled = disabledAll;

    const gate = STATIONARY_GATE_LABELS[cfg.stationaryGate] ? cfg.stationaryGate : 'all';
    els.valStationaryGate.textContent = STATIONARY_GATE_LABELS[gate];
    updateSegmentedGroup(els.ctrlStationaryGate, gate, disabledAll);

    els.ctrlTankMode.value = String(cfg.tankMode === 1 ? 1 : 0);
    els.ctrlTankMode.disabled = disabledAll;

    const behMode = (cfg.behemothAiMode === 'off' || cfg.behemothAiMode === 'passthrough')
      ? cfg.behemothAiMode
      : 'on';
    els.ctrlBehemothAiMode.value = behMode;
    els.ctrlBehemothAiMode.disabled = disabledAll;

    els.ctrlAllowTanks.checked = Boolean(cfg.allowTanks);
    els.ctrlAllowTanks.disabled = disabledAll;
    els.ctrlAllowTransports.checked = Boolean(cfg.allowTransports);
    els.ctrlAllowTransports.disabled = disabledAll;
    els.ctrlAllowAircraft.checked = Boolean(cfg.allowAircraft);
    els.ctrlAllowAircraft.disabled = disabledAll;
    els.ctrlTurretRealism.checked = Boolean(cfg.turretRealism);
    els.ctrlTurretRealism.disabled = disabledAll;
    els.ctrlHumanVehPriority.checked = Boolean(cfg.humanVehPriority);
    els.ctrlHumanVehPriority.disabled = disabledAll;
    els.ctrlBehemoths.checked = Boolean(cfg.behemoths);
    els.ctrlBehemoths.disabled = disabledAll;
    els.ctrlPlayerSeatPriority.checked = Boolean(cfg.enablePlayerSeatPriority);
    els.ctrlPlayerSeatPriority.disabled = disabledAll;
    els.ctrlAutoBoard.checked = Boolean(cfg.autoBoard);
    els.ctrlAutoBoard.disabled = disabledAll;
    els.ctrlPassengerApproach.checked = Boolean(cfg.enablePassengerApproach);
    els.ctrlPassengerApproach.disabled = disabledAll;

    if (document.activeElement !== els.ctrlFixedAaPauseTicks) {
      els.ctrlFixedAaPauseTicks.value = String(clampInt(cfg.fixedAaPauseTicks, 0, 16, 0));
    }
    els.ctrlFixedAaPauseTicks.disabled = disabledAll;

    if (document.activeElement !== els.ctrlVehicleGraceSec) {
      els.ctrlVehicleGraceSec.value = String(clampInt(cfg.humanVehGraceSec, 0, 120, 30));
    }
    els.ctrlVehicleGraceSec.disabled = disabledAll;

    // Footer buttons & notice
    els.btnOfflineSave.disabled = disabledAll || !hasDir;
    const canLaunchOffline = !disabledAll && hasDir && st.extensionDeployed && !st.bf1OfflineRunning
      && !(state.launcher && state.launcher.gameRunning);
    els.btnOfflineLaunch.disabled = !canLaunchOffline;
    els.offlineFooterHint.textContent = st.bf1OfflineRunning
      ? '检测到 BF1OFFLINE.exe 运行中，保存后将自动热应用步兵与载具大脑参数。'
      : '参数写入本地配置文件，运行期间支持保存并热应用。';

    // Never allow a stale ok/neutral notice to mask an active deployment or AI monitor error!
    let activeNotice = state.offlineNotice;
    if (dlState === 'error' && st.downloadMessage) {
      if (!activeNotice || activeNotice.tone !== 'err') {
        activeNotice = { tone: 'err', text: st.downloadMessage };
      }
    } else if (monState === 'error' && st.aiMonitorMessage) {
      if (!activeNotice || activeNotice.tone !== 'err') {
        activeNotice = { tone: 'err', text: st.aiMonitorMessage };
      }
    } else if (!activeNotice && st.statusMessage) {
      activeNotice = { tone: 'neutral', text: st.statusMessage };
    }
    setNotice(els.offlineNotice, activeNotice);
  }

  function renderSettingsPanel() {
    const cfg = state.config;

    const runtimeVal = OPENXR_RUNTIME_LABELS[cfg.openxrRuntime] ? cfg.openxrRuntime : 'auto';
    els.ctrlOpenxrRuntime.value = runtimeVal;
    els.ctrlOpenxrRuntime.disabled = state.busy;
    els.valOpenxrRuntime.textContent = OPENXR_RUNTIME_LABELS[runtimeVal] || runtimeVal;

    const resRaw = Number(cfg.resolutionScale);
    const resScale = Number.isFinite(resRaw) ? Math.min(2.0, Math.max(0.5, resRaw)) : 1.0;
    els.ctrlResScale.value = resScale.toFixed(2);
    els.valResScale.textContent = `${resScale.toFixed(2)}x`;
    els.ctrlResScale.disabled = state.busy;

    const recScale = state.doctor && Number.isFinite(Number(state.doctor.recommendedResolutionScale))
      ? Number(state.doctor.recommendedResolutionScale)
      : null;
    if (recScale !== null && state.doctor && state.doctor.gpuVramMb > 0) {
      els.tagResRecommend.textContent = `本机显存推荐 ${recScale.toFixed(2)}x`;
      els.tagResRecommend.classList.remove('is-hidden');
    } else {
      els.tagResRecommend.classList.add('is-hidden');
    }

    const resPresetButtons = els.ctrlResScalePresets.querySelectorAll('.seg-btn');
    resPresetButtons.forEach((btn) => {
      const btnVal = Number(btn.dataset.value);
      const selected = Math.abs(btnVal - resScale) < 0.015;
      const recommended = recScale !== null && state.doctor && state.doctor.gpuVramMb > 0
        && Math.abs(btnVal - recScale) < 0.015;
      btn.classList.toggle('is-selected', selected);
      btn.classList.toggle('is-recommended', recommended);
      btn.setAttribute('aria-checked', String(selected));
      btn.disabled = state.busy;
    });

    const snapValue = Math.round(Number(cfg.snapTurnDegrees) || 45);
    els.valSnapTurn.textContent = `${snapValue}°`;
    updateSegmentedGroup(els.ctrlSnapTurn, snapValue, state.busy);

    const turret = Number(cfg.turretStickSensitivity);
    els.ctrlTurretSens.value = Number.isFinite(turret) ? turret.toFixed(2) : '1.00';
    els.valTurretSens.textContent = Number(els.ctrlTurretSens.value).toFixed(2);
    els.ctrlTurretSens.disabled = state.busy;

    const tripodRaw = Number(cfg.tripodAimSensitivity);
    const tripod = Number.isFinite(tripodRaw) ? Math.min(4.0, Math.max(0.25, tripodRaw)) : 1.0;
    els.ctrlTripodSens.value = tripod.toFixed(2);
    els.valTripodSens.textContent = tripod.toFixed(2);
    els.ctrlTripodSens.disabled = state.busy;

    const damp = Number(cfg.oneHandedWeightDamping);
    els.ctrlWeightDamp.value = Number.isFinite(damp) ? damp.toFixed(2) : '1.00';
    els.valWeightDamp.textContent = Number(els.ctrlWeightDamp.value).toFixed(2);
    els.ctrlWeightDamp.disabled = state.busy;

    const pitch = Number(cfg.weaponAimPitchOffsetDeg);
    els.ctrlPitchOffset.value = Number.isFinite(pitch) ? pitch.toFixed(1) : '0.0';
    els.valPitchOffset.textContent = formatPitch(els.ctrlPitchOffset.value);
    els.ctrlPitchOffset.disabled = state.busy;

    els.ctrlReticle.checked = Boolean(cfg.enableDynamic3DReticle);
    els.ctrlReticle.disabled = state.busy;
    els.ctrlImmersiveMode.checked = Boolean(cfg.immersiveMode);
    els.ctrlImmersiveMode.disabled = state.busy;
    els.ctrlVignette.checked = Boolean(cfg.enableComfortVignette);
    els.ctrlVignette.disabled = state.busy;

    els.btnResetConfig.disabled = state.busy;
    els.btnSaveConfig.disabled = state.busy;

    setNotice(els.settingsNotice, state.settingsNotice);
  }

  function setBusy(busy, launchBusyText) {
    state.busy = busy;
    if (busy && launchBusyText) {
      state.launchNotice = { tone: 'neutral', text: launchBusyText };
    }
    renderAllPanels();
  }

  function stopOfflineStatusPolling() {
    if (state.offlinePollTimer !== null) {
      window.clearInterval(state.offlinePollTimer);
      state.offlinePollTimer = null;
    }
  }

  function ensureOfflineStatusPolling() {
    const st = state.offlineStatus;
    const shouldPoll = isDownloadActive(st.downloadState) || isMonitorActive(st.aiMonitorState);
    if (!shouldPoll) {
      stopOfflineStatusPolling();
      return;
    }
    if (state.offlinePollTimer !== null || !getTauriInvoke()) {
      return;
    }
    state.offlinePollTimer = window.setInterval(async () => {
      if (state.offlinePollInFlight) {
        return;
      }
      state.offlinePollInFlight = true;
      try {
        const next = await invokeCommand('get_offline_mp_status');
        const wasDownloading = isDownloadActive(state.prevDownloadState);
        const wasMonitoring = isMonitorActive(state.prevMonitorState);
        state.offlineStatus = { ...DEFAULT_OFFLINE_STATUS, ...next };
        state.prevDownloadState = state.offlineStatus.downloadState;
        state.prevMonitorState = state.offlineStatus.aiMonitorState;

        if (wasDownloading && state.offlineStatus.downloadState === 'ready') {
          state.offlineNotice = {
            tone: state.offlineStatus.extensionDeployed ? 'ok' : 'warn',
            text: state.offlineStatus.downloadMessage
              || (state.offlineStatus.extensionDeployed
                ? '离线多人扩展包已下载校验并部署完成。'
                : '扩展包已解压至本地缓存，请选择游戏目录后点击「部署已缓存扩展」。'),
          };
          await refreshLauncherState(true);
          await loadOfflineData(false);
        } else if (wasDownloading && state.offlineStatus.downloadState === 'error') {
          state.offlineNotice = {
            tone: 'err',
            text: state.offlineStatus.downloadMessage || '扩展包下载、校验或部署失败，请检查错误详情或导出诊断包。',
          };
        } else if (wasMonitoring && state.offlineStatus.aiMonitorState === 'error') {
          state.offlineNotice = {
            tone: 'err',
            text: state.offlineStatus.aiMonitorMessage || '双大脑 AI 挂载异常，请检查离线账号或 409 排障。',
          };
        } else if (wasMonitoring && state.offlineStatus.aiMonitorState === 'active') {
          state.offlineNotice = {
            tone: 'ok',
            text: state.offlineStatus.aiMonitorMessage || '双大脑 30 钩已自动挂载并激活。',
          };
        }

        renderAllPanels();
        if (!isDownloadActive(state.offlineStatus.downloadState) && !isMonitorActive(state.offlineStatus.aiMonitorState)) {
          stopOfflineStatusPolling();
        }
      } catch (_err) {
        stopOfflineStatusPolling();
      } finally {
        state.offlinePollInFlight = false;
      }
    }, 700);
  }

  async function refreshLauncherState(silent) {
    if (state.busy && !silent) {
      return;
    }
    if (!silent) {
      setBusy(true, '正在刷新本地环境与目录状态…');
    }
    try {
      const [next, doctor] = await Promise.all([
        invokeCommand('get_launcher_state'),
        invokeCommand('get_environment_doctor').catch(() => state.doctor),
      ]);
      state.launcher = next;
      if (doctor) {
        state.doctor = doctor;
      }
      if (!silent) {
        state.launchNotice = next.statusMessage
          ? { tone: 'neutral', text: next.statusMessage }
          : null;
      }
    } catch (err) {
      if (!silent) {
        state.launchNotice = { tone: 'err', text: formatError(err) };
      }
    } finally {
      if (!silent) {
        state.busy = false;
      }
      renderAllPanels();
    }
  }

  async function refreshDoctorReport(showFeedback) {
    if (state.busy && showFeedback) {
      return;
    }
    if (showFeedback) {
      setBusy(true, '正在执行显卡、CPU 大小核、OpenXR 与画质配置体检…');
    }
    try {
      const report = await invokeCommand('get_environment_doctor');
      state.doctor = report;
      if (showFeedback) {
        state.launchNotice = {
          tone: report.overallStatus === 'ok' ? 'ok' : report.overallStatus === 'err' ? 'err' : 'warn',
          text: `环境体检完成：${report.gpuName}（${Number(report.gpuVramGb).toFixed(1)} GB）· 推荐分辨率倍率 ${Number(report.recommendedResolutionScale).toFixed(2)}x`,
        };
      }
    } catch (err) {
      if (showFeedback) {
        state.launchNotice = { tone: 'err', text: formatError(err) };
      }
    } finally {
      if (showFeedback) {
        state.busy = false;
      }
      renderAllPanels();
    }
  }

  async function handleExportDiagnosticBundle() {
    if (state.busy) {
      return;
    }
    setBusy(true, '正在收集日志与硬件摘要并执行用户名脱敏导出…');
    try {
      const res = await invokeCommand('export_diagnostic_bundle');
      state.launchNotice = {
        tone: 'ok',
        text: (res && res.summary) ? res.summary : `已导出脱敏诊断包：${res && res.savedPath ? res.savedPath : ''}`,
      };
    } catch (err) {
      state.launchNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function loadOfflineData(showErrors) {
    try {
      const [status, account, settings] = await Promise.all([
        invokeCommand('get_offline_mp_status'),
        invokeCommand('get_offline_mp_account'),
        invokeCommand('load_offline_mp_settings'),
      ]);
      state.offlineStatus = { ...DEFAULT_OFFLINE_STATUS, ...status };
      state.prevDownloadState = state.offlineStatus.downloadState;
      state.prevMonitorState = state.offlineStatus.aiMonitorState;
      if (!state.accountDirty) {
        state.offlineAccount = { ...DEFAULT_OFFLINE_ACCOUNT, ...account };
        state.accountDirty = false;
      } else {
        state.offlineAccount = {
          ...DEFAULT_OFFLINE_ACCOUNT,
          ...account,
          eaEmail: state.offlineAccount.eaEmail,
          playerName: state.offlineAccount.playerName,
        };
      }
      state.offlineSettings = { ...DEFAULT_OFFLINE_SETTINGS, ...settings };
      if (state.offlineStatus.aiMode === 'OFFLINE_AI_READY' || state.offlineStatus.aiMode === 'VANILLA_BF1BOT') {
        state.offlineSettings.aiMode = state.offlineStatus.aiMode;
      }
      state.offlineLoaded = true;
      state.offlineDirty = false;
      ensureOfflineStatusPolling();
      renderAllPanels();
    } catch (err) {
      if (showErrors) {
        state.offlineNotice = { tone: 'err', text: formatError(err) };
        renderOfflinePanel();
      }
    }
  }

  async function handlePickFolder() {
    if (state.busy) {
      return;
    }
    setBusy(true, '正在等待选择游戏目录…');
    try {
      const updated = await invokeCommand('pick_game_folder');
      if (updated) {
        state.launcher = updated;
        state.launchNotice = {
          tone: 'ok',
          text: updated.statusMessage || '已更新游戏目录并完成环境检测。',
        };
        state.configLoaded = false;
        state.offlineLoaded = false;
        state.accountDirty = false;
        refreshDoctorReport(false);
      } else {
        state.launchNotice = null;
      }
    } catch (err) {
      state.launchNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleLaunchOfflineMp(fromLaunchTab) {
    if (state.busy) {
      return;
    }
    state.busy = true;
    state.activeLaunchTarget = fromLaunchTab ? 'launch' : 'offline';
    const busyNotice = { tone: 'neutral', text: '正在检测 EA App 并启动离线多人战局（BF1OFFLINE.exe）…' };
    if (fromLaunchTab) {
      state.launchNotice = busyNotice;
    } else {
      state.offlineNotice = busyNotice;
    }
    renderAllPanels();

    try {
      const status = await invokeCommand('launch_offline_mp_vr');
      state.offlineStatus = { ...DEFAULT_OFFLINE_STATUS, ...status };
      state.prevDownloadState = state.offlineStatus.downloadState;
      state.prevMonitorState = state.offlineStatus.aiMonitorState;
      const okNotice = {
        tone: 'ok',
        text: status.statusMessage || '已启动离线多人 VR，后台监控将在进入游戏后自动挂载双大脑 AI。',
      };
      if (fromLaunchTab) {
        state.launchNotice = okNotice;
      } else {
        state.offlineNotice = okNotice;
      }
      ensureOfflineStatusPolling();
      window.setTimeout(() => {
        if (!state.busy && getTauriInvoke()) {
          refreshLauncherState(true);
        }
      }, 3000);
    } catch (err) {
      const errNotice = { tone: 'err', text: formatError(err) };
      if (fromLaunchTab) {
        state.launchNotice = errNotice;
      } else {
        state.offlineNotice = errNotice;
      }
    } finally {
      state.activeLaunchTarget = null;
      state.busy = false;
      renderAllPanels();
    }
  }

  async function runLaunchAction(action) {
    if (state.busy || !action) {
      return;
    }
    const mode = state.launcher ? state.launcher.installMode : 'Uninstalled';

    if (action === 'launch_offline') {
      await handleLaunchOfflineMp(true);
      return;
    }

    if (action === 'install') {
      const busyMsg =
        mode === 'VanillaOnline'
          ? '正在切换目录至 VR 沙盒并核验 DirectX 11 配置…'
          : '正在建立零拷贝 VR 沙盒目录并部署模组文件…';
      setBusy(true, busyMsg);
      try {
        const updated = await invokeCommand('install_vr_mode');
        state.launcher = updated;
        state.launchNotice = {
          tone: 'ok',
          text: updated.statusMessage || 'VR 模式已就绪。',
        };
        state.configLoaded = false;
        state.offlineLoaded = false;
        state.accountDirty = false;
        refreshDoctorReport(false);
      } catch (err) {
        state.launchNotice = { tone: 'err', text: formatError(err) };
      } finally {
        state.busy = false;
        renderAllPanels();
      }
      return;
    }

    if (action === 'restore') {
      setBusy(true, '正在卸载 VR 与离线多人目录挂载并执行原版纯净校验…');
      try {
        const updated = await invokeCommand('restore_vanilla_mode');
        state.launcher = updated;
        state.launchNotice = {
          tone: 'ok',
          text: updated.statusMessage || '已恢复纯净官方原版，可安全进行在线联机。',
        };
        state.offlineLoaded = false;
        refreshDoctorReport(false);
      } catch (err) {
        state.launchNotice = { tone: 'err', text: formatError(err) };
      } finally {
        state.busy = false;
        renderAllPanels();
      }
      return;
    }

    if (action === 'launch') {
      const busyMsg =
        mode === 'Uninstalled'
          ? '正在安装 VR 模式并检测 EA App 运行状态…'
          : mode === 'VanillaOnline'
            ? '正在启用 VR 模式并检测 EA App 运行状态…'
            : '正在检测 EA App 并启动《战地风云 1》单人战役 VR…';
      state.activeLaunchTarget = 'launch';
      setBusy(true, busyMsg);
      try {
        const updated = await invokeCommand('launch_vr_game');
        state.launcher = updated;
        state.launchNotice = {
          tone: 'ok',
          text: updated.statusMessage || '已发送游戏启动请求，请佩戴头显并等待游戏加载。',
        };
        state.configLoaded = false;
        window.setTimeout(() => {
          if (!state.busy && getTauriInvoke()) {
            refreshLauncherState(true);
          }
        }, 3000);
      } catch (err) {
        state.launchNotice = { tone: 'err', text: formatError(err) };
      } finally {
        state.activeLaunchTarget = null;
        state.busy = false;
        renderAllPanels();
      }
    }
  }

  async function handleDownloadOfflineExtension(useMirror) {
    if (state.busy || isDownloadActive(state.offlineStatus.downloadState)) {
      return;
    }
    state.busy = true;
    state.offlineNotice = {
      tone: 'neutral',
      text: useMirror ? '正在通过镜像源请求离线多人扩展包…' : '正在开始下载离线多人扩展包（约 909 MB）…',
    };
    renderAllPanels();

    try {
      const status = await invokeCommand('download_offline_mp_extension', { useMirror: Boolean(useMirror) });
      state.offlineStatus = { ...DEFAULT_OFFLINE_STATUS, ...status };
      state.prevDownloadState = state.offlineStatus.downloadState;
      if (state.offlineStatus.downloadState === 'ready') {
        state.offlineNotice = {
          tone: 'ok',
          text: state.offlineStatus.downloadMessage || '离线多人扩展包已就绪。',
        };
        await refreshLauncherState(true);
        await loadOfflineData(false);
      } else {
        state.offlineNotice = null;
        ensureOfflineStatusPolling();
      }
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleImportOfflineZip() {
    if (state.busy || isDownloadActive(state.offlineStatus.downloadState)) {
      return;
    }
    state.busy = true;
    state.offlineNotice = { tone: 'neutral', text: '请选择本地 BF1BotAI-Full 压缩包（.zip）…' };
    renderAllPanels();

    try {
      const status = await invokeCommand('pick_and_import_offline_mp_zip');
      if (status) {
        state.offlineStatus = { ...DEFAULT_OFFLINE_STATUS, ...status };
        state.prevDownloadState = state.offlineStatus.downloadState;
        if (isDownloadActive(state.offlineStatus.downloadState)) {
          // Let background polling own progress and surface any async verification/deploy errors cleanly
          state.offlineNotice = null;
          ensureOfflineStatusPolling();
        } else if (state.offlineStatus.downloadState === 'error') {
          state.offlineNotice = {
            tone: 'err',
            text: status.downloadMessage || status.statusMessage || '本地压缩包校验或部署失败。',
          };
        } else {
          state.offlineNotice = {
            tone: state.offlineStatus.extensionDeployed ? 'ok' : 'warn',
            text: status.downloadMessage || status.statusMessage || '已导入并部署离线多人扩展包。',
          };
          await refreshLauncherState(true);
          await loadOfflineData(false);
        }
      } else {
        state.offlineNotice = null;
      }
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleDeployCachedOfflineExtension() {
    if (state.busy || isDownloadActive(state.offlineStatus.downloadState)) {
      return;
    }
    state.busy = true;
    state.offlineNotice = { tone: 'neutral', text: '正在将本地缓存的离线多人组件部署至 VR 沙盒…' };
    renderAllPanels();

    try {
      const status = await invokeCommand('deploy_offline_mp_to_sandbox');
      state.offlineStatus = { ...DEFAULT_OFFLINE_STATUS, ...status };
      state.prevDownloadState = state.offlineStatus.downloadState;
      state.offlineNotice = {
        tone: 'ok',
        text: status.statusMessage || status.downloadMessage || '已将本地缓存的离线多人组件部署至 VR 沙盒。',
      };
      await refreshLauncherState(true);
      await loadOfflineData(false);
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleSetAiEngineMode(nextMode) {
    if (state.busy || isDownloadActive(state.offlineStatus.downloadState)) {
      return;
    }
    state.offlineSettings.aiMode = nextMode;
    state.offlineDirty = true;

    if (!state.offlineStatus.extensionDeployed) {
      state.offlineNotice = null;
      renderOfflinePanel();
      return;
    }

    state.busy = true;
    state.offlineNotice = { tone: 'neutral', text: '正在切换离线多人 AI 引擎模式…' };
    renderAllPanels();

    try {
      const status = await invokeCommand('set_offline_mp_ai_mode', { aiMode: nextMode });
      state.offlineStatus = { ...DEFAULT_OFFLINE_STATUS, ...status };
      state.offlineSettings.aiMode = nextMode;
      state.offlineNotice = {
        tone: 'ok',
        text: status.statusMessage || (nextMode === 'OFFLINE_AI_READY' ? '已切换至强化双大脑 AI 模式。' : '已切换至纯净原版 bf1bot 模式。'),
      };
      await refreshLauncherState(true);
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleSaveAccount() {
    if (state.busy) {
      return;
    }
    // Capture live DOM input values FIRST before setting busy or re-rendering panels!
    const rawEmail = els.ctrlEaEmail.value.trim();
    const rawPassword = els.ctrlEaPassword.value;
    const rawPlayerName = els.ctrlPlayerName.value.trim();

    if (!rawEmail) {
      state.offlineNotice = { tone: 'err', text: '请先填写 EA 账号邮箱后再点击保存账号。' };
      renderOfflinePanel();
      return;
    }
    if (rawPassword.length === 0 && !state.offlineAccount.hasPassword) {
      state.offlineNotice = { tone: 'err', text: '首次配置离线账号请填写 EA 账号密码后再点击保存账号。' };
      renderOfflinePanel();
      return;
    }

    state.offlineAccount.eaEmail = rawEmail;
    state.offlineAccount.playerName = rawPlayerName;
    const payload = {
      eaEmail: rawEmail,
      eaPassword: rawPassword.length > 0 ? rawPassword : null,
      playerName: rawPlayerName,
    };

    state.busy = true;
    state.offlineNotice = { tone: 'neutral', text: '正在保存本地离线账号至 config.txt…' };
    renderAllPanels();

    try {
      const saved = await invokeCommand('save_offline_mp_account', { account: payload });
      state.offlineAccount = { ...DEFAULT_OFFLINE_ACCOUNT, ...saved };
      state.accountDirty = false;
      els.ctrlEaPassword.value = '';
      state.offlineNotice = {
        tone: 'ok',
        text: '已保存本地离线账号信息至 config.txt。',
      };
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleDiagnose409() {
    if (state.busy) {
      return;
    }
    state.busy = true;
    state.offlineNotice = { tone: 'neutral', text: '正在诊断 EA 进程、30721 端口与 license_cache.txt…' };
    renderAllPanels();

    try {
      const report = await invokeCommand('diagnose_offline_mp_409');
      els.offline409Status.textContent = report.summary || (report.hasConflict ? '检测到 409 冲突风险。' : '未发现 409 冲突项。');
      state.offlineNotice = {
        tone: report.hasConflict ? 'warn' : 'ok',
        text: report.summary || (report.hasConflict ? '存在潜在 409 冲突，请点击一键修复 409。' : '环境正常，未检测到 409 冲突。'),
      };
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleFix409() {
    if (state.busy) {
      return;
    }
    state.busy = true;
    state.offlineNotice = { tone: 'neutral', text: '正在清理残留 EA 进程并重置本地授权缓存…' };
    renderAllPanels();

    try {
      const report = await invokeCommand('fix_offline_mp_409');
      els.offline409Status.textContent = report.summary || '已完成 409 冲突清理。';
      state.offlineNotice = {
        tone: report.hasConflict ? 'warn' : 'ok',
        text: report.summary || '409 冲突项已清理完成。',
      };
      await refreshLauncherState(true);
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  function buildOfflineSettingsPayload() {
    const cfg = state.offlineSettings;
    return {
      aiMode: cfg.aiMode === 'VANILLA_BF1BOT' ? 'VANILLA_BF1BOT' : 'OFFLINE_AI_READY',
      matchMode: String(cfg.matchMode || 'Conquest'),
      botCount: clampInt(cfg.botCount, 1, 255, 63),
      aimErrorPercent: clampInt(cfg.aimErrorPercent, 0, 100, 0),
      navigate: Boolean(cfg.navigate),
      bayonetCharge: Boolean(cfg.bayonetCharge),
      mortars: Boolean(cfg.mortars),
      behemoths: Boolean(cfg.behemoths),
      autoBoard: Boolean(cfg.autoBoard),
      enablePlayerSeatPriority: Boolean(cfg.enablePlayerSeatPriority),
      enablePassengerApproach: Boolean(cfg.enablePassengerApproach),
      fixedAaPauseTicks: clampInt(cfg.fixedAaPauseTicks, 0, 16, 0),
      mortarEnabled: Boolean(cfg.mortarEnabled),
      preferAmmoCrate: Boolean(cfg.preferAmmoCrate),
      shotgunReactionMs: clampInt(cfg.shotgunReactionMs, 0, 2000, 250),
      smokeSight: Boolean(cfg.smokeSight),
      bannedWeapons: String(cfg.bannedWeapons || '').trim(),
      difficulty: clampInt(cfg.difficulty, 0, 4, 2),
      strongWeapons: Boolean(cfg.strongWeapons),
      allowIncendiary: Boolean(cfg.allowIncendiary),
      phase1Yield: Boolean(cfg.phase1Yield),
      phase1SupportBoost: Boolean(cfg.phase1SupportBoost),
      phase1CoverCrouch: Boolean(cfg.phase1CoverCrouch),
      phase1Bipod: Boolean(cfg.phase1Bipod),
      phase1RangeExt: Boolean(cfg.phase1RangeExt),
      phase1CapturePressure: Boolean(cfg.phase1CapturePressure),
      perfSilentLog: Boolean(cfg.perfSilentLog),
      vehicleBrainEnabled: Boolean(cfg.vehicleBrainEnabled),
      allowTanks: Boolean(cfg.allowTanks),
      allowTransports: Boolean(cfg.allowTransports),
      allowAircraft: Boolean(cfg.allowAircraft),
      turretRealism: Boolean(cfg.turretRealism),
      humanVehPriority: Boolean(cfg.humanVehPriority),
      tankMode: cfg.tankMode === 1 ? 1 : 0,
      stationaryGate: STATIONARY_GATE_LABELS[cfg.stationaryGate] ? cfg.stationaryGate : 'all',
      behemothAiMode: (cfg.behemothAiMode === 'off' || cfg.behemothAiMode === 'passthrough')
        ? cfg.behemothAiMode
        : 'on',
      humanVehGraceSec: clampInt(cfg.humanVehGraceSec, 0, 120, 30),
    };
  }

  async function handleSaveOfflineSettings() {
    if (state.busy) {
      return;
    }
    // Sync live numeric/text inputs from DOM BEFORE disabling/rendering panels!
    state.offlineSettings.botCount = clampInt(els.ctrlBotCount.value, 1, 255, state.offlineSettings.botCount);
    state.offlineSettings.aimErrorPercent = clampInt(els.ctrlAimError.value, 0, 100, state.offlineSettings.aimErrorPercent);
    state.offlineSettings.shotgunReactionMs = clampInt(els.ctrlShotgunReactionMs.value, 0, 2000, state.offlineSettings.shotgunReactionMs);
    state.offlineSettings.fixedAaPauseTicks = clampInt(els.ctrlFixedAaPauseTicks.value, 0, 16, state.offlineSettings.fixedAaPauseTicks);
    state.offlineSettings.humanVehGraceSec = clampInt(els.ctrlVehicleGraceSec.value, 0, 120, state.offlineSettings.humanVehGraceSec);
    state.offlineSettings.bannedWeapons = els.ctrlBannedWeapons.value;
    const payload = buildOfflineSettingsPayload();

    state.busy = true;
    state.offlineNotice = { tone: 'neutral', text: '正在保存离线战局与双大脑 AI 参数…' };
    renderAllPanels();

    try {
      const res = await invokeCommand('save_offline_mp_settings', {
        settings: payload,
        hotApply: true,
      });
      if (res && res.settings) {
        state.offlineSettings = { ...DEFAULT_OFFLINE_SETTINGS, ...res.settings };
      } else {
        state.offlineSettings = { ...payload };
      }
      state.offlineDirty = false;
      const defaultMsg = res && res.hotApplied
        ? '参数已保存并实时热应用至运行中的离线战局。'
        : (res && res.needsRestart
          ? '参数已保存，部分基础规则将在下次重启战局时生效。'
          : '参数已保存至本地配置文件。');
      state.offlineNotice = {
        tone: 'ok',
        text: (res && res.message) ? res.message : defaultMsg,
      };
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleApplyOfflinePreset(preset) {
    if (state.busy) {
      return;
    }
    state.busy = true;
    state.offlineNotice = {
      tone: 'neutral',
      text: preset === 'range' ? '正在应用单人靶场练习预设…' : '正在应用 64 人标准大战预设…',
    };
    renderAllPanels();

    try {
      const res = await invokeCommand('apply_offline_mp_preset', { preset });
      if (res && res.settings) {
        state.offlineSettings = { ...DEFAULT_OFFLINE_SETTINGS, ...res.settings };
      }
      state.offlineDirty = false;
      state.offlineNotice = {
        tone: 'ok',
        text: (res && res.message) ? res.message : '预设已应用并保存。',
      };
    } catch (err) {
      state.offlineNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function loadConfig(showErrors) {
    try {
      const loaded = await invokeCommand('load_vr_config');
      state.config = { ...DEFAULT_CONFIG, ...loaded };
      state.configLoaded = true;
      state.configDirty = false;
      renderSettingsPanel();
    } catch (err) {
      if (showErrors) {
        state.settingsNotice = { tone: 'err', text: formatError(err) };
        renderSettingsPanel();
      }
    }
  }

  async function handleSaveConfig() {
    if (state.busy) {
      return;
    }
    const payload = {
      snapTurnDegrees: Number(state.config.snapTurnDegrees),
      enableDynamic3DReticle: Boolean(state.config.enableDynamic3DReticle),
      immersiveMode: Boolean(state.config.immersiveMode),
      enableComfortVignette: Boolean(state.config.enableComfortVignette),
      turretStickSensitivity: Number(state.config.turretStickSensitivity),
      tripodAimSensitivity: Number(state.config.tripodAimSensitivity),
      oneHandedWeightDamping: Number(state.config.oneHandedWeightDamping),
      weaponAimPitchOffsetDeg: Number(state.config.weaponAimPitchOffsetDeg),
      resolutionScale: Number(state.config.resolutionScale),
      openxrRuntime: String(state.config.openxrRuntime || 'auto'),
    };

    state.busy = true;
    state.settingsNotice = { tone: 'neutral', text: '正在保存配置至 bf1vr.ini…' };
    renderAllPanels();

    try {
      const saved = await invokeCommand('save_vr_config', { config: payload });
      state.config = { ...DEFAULT_CONFIG, ...saved };
      state.configLoaded = true;
      state.configDirty = false;
      state.settingsNotice = {
        tone: 'ok',
        text: '已保存至 bf1vr.ini（支持游戏内热重载）',
      };
      refreshDoctorReport(false);
    } catch (err) {
      state.settingsNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  async function handleResetConfig() {
    if (state.busy) {
      return;
    }
    state.busy = true;
    state.settingsNotice = { tone: 'neutral', text: '正在恢复默认参数…' };
    renderAllPanels();

    try {
      const reset = await invokeCommand('reset_vr_config');
      state.config = { ...DEFAULT_CONFIG, ...reset };
      state.configLoaded = true;
      state.configDirty = false;
      state.settingsNotice = {
        tone: 'ok',
        text: '已恢复默认设置并保存至 bf1vr.ini（支持游戏内热重载）',
      };
      refreshDoctorReport(false);
    } catch (err) {
      state.settingsNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderAllPanels();
    }
  }

  function bindOfflineToggle(el, key) {
    el.addEventListener('change', () => {
      state.offlineSettings[key] = el.checked;
      state.offlineDirty = true;
      state.offlineNotice = null;
      setNotice(els.offlineNotice, null);
    });
  }

  function bindEvents() {
    // Top tabs
    els.tabLaunch.addEventListener('click', () => setActiveTab('launch'));
    els.tabOffline.addEventListener('click', () => setActiveTab('offline'));
    els.tabSettings.addEventListener('click', () => setActiveTab('settings'));

    // Launch tab
    els.btnRefresh.addEventListener('click', () => refreshLauncherState(false));
    els.btnPickDir.addEventListener('click', handlePickFolder);
    els.btnDoctorRefresh.addEventListener('click', () => refreshDoctorReport(true));
    els.btnExportDiag.addEventListener('click', handleExportDiagnosticBundle);
    els.btnTertiaryAction.addEventListener('click', () => runLaunchAction(els.btnTertiaryAction.dataset.action));
    els.btnSecondaryAction.addEventListener('click', () => runLaunchAction(els.btnSecondaryAction.dataset.action));
    els.btnPrimaryAction.addEventListener('click', () => runLaunchAction(els.btnPrimaryAction.dataset.action));

    // Offline tab: Package & AI engine
    els.btnOfflineRefresh.addEventListener('click', () => loadOfflineData(true));
    els.btnOfflineDownload.addEventListener('click', () => handleDownloadOfflineExtension(false));
    els.btnOfflineDownloadMirror.addEventListener('click', () => handleDownloadOfflineExtension(true));
    els.btnOfflineImport.addEventListener('click', handleImportOfflineZip);
    els.btnOfflineDeployCached.addEventListener('click', handleDeployCachedOfflineExtension);

    els.ctrlAiEngineMode.addEventListener('click', (event) => {
      const btn = event.target.closest('.seg-btn');
      if (!btn || btn.disabled) {
        return;
      }
      handleSetAiEngineMode(btn.dataset.value);
    });

    // Offline tab: Account & 409
    els.ctrlEaEmail.addEventListener('input', () => {
      state.offlineAccount.eaEmail = els.ctrlEaEmail.value;
      state.accountDirty = true;
      state.offlineNotice = null;
      setNotice(els.offlineNotice, null);
    });
    els.ctrlPlayerName.addEventListener('input', () => {
      state.offlineAccount.playerName = els.ctrlPlayerName.value;
      state.accountDirty = true;
      state.offlineNotice = null;
      setNotice(els.offlineNotice, null);
    });
    els.ctrlEaPassword.addEventListener('input', () => {
      state.accountDirty = true;
      state.offlineNotice = null;
      setNotice(els.offlineNotice, null);
    });
    els.btnSaveAccount.addEventListener('click', handleSaveAccount);
    els.btnDiagnose409.addEventListener('click', handleDiagnose409);
    els.btnFix409.addEventListener('click', handleFix409);

    // Offline tab: Match & presets
    els.btnPresetRange.addEventListener('click', () => handleApplyOfflinePreset('range'));
    els.btnPresetBattle.addEventListener('click', () => handleApplyOfflinePreset('battle64'));

    els.ctrlMatchMode.addEventListener('change', () => {
      state.offlineSettings.matchMode = els.ctrlMatchMode.value;
      state.offlineDirty = true;
      state.offlineNotice = null;
      setNotice(els.offlineNotice, null);
    });

    els.ctrlBotCountRange.addEventListener('input', () => {
      const v = clampInt(els.ctrlBotCountRange.value, 1, 255, 63);
      state.offlineSettings.botCount = v;
      els.ctrlBotCount.value = String(v);
      state.offlineDirty = true;
      state.offlineNotice = null;
      setNotice(els.offlineNotice, null);
    });
    els.ctrlBotCount.addEventListener('input', () => {
      const v = clampInt(els.ctrlBotCount.value, 1, 255, 63);
      state.offlineSettings.botCount = v;
      els.ctrlBotCountRange.value = String(v);
      state.offlineDirty = true;
    });
    els.ctrlBotCount.addEventListener('change', () => {
      const v = clampInt(els.ctrlBotCount.value, 1, 255, 63);
      state.offlineSettings.botCount = v;
      els.ctrlBotCount.value = String(v);
      els.ctrlBotCountRange.value = String(v);
      state.offlineDirty = true;
    });

    els.ctrlAimErrorRange.addEventListener('input', () => {
      const v = clampInt(els.ctrlAimErrorRange.value, 0, 100, 0);
      state.offlineSettings.aimErrorPercent = v;
      els.ctrlAimError.value = String(v);
      state.offlineDirty = true;
      state.offlineNotice = null;
      setNotice(els.offlineNotice, null);
    });
    els.ctrlAimError.addEventListener('input', () => {
      const v = clampInt(els.ctrlAimError.value, 0, 100, 0);
      state.offlineSettings.aimErrorPercent = v;
      els.ctrlAimErrorRange.value = String(v);
      state.offlineDirty = true;
    });
    els.ctrlAimError.addEventListener('change', () => {
      const v = clampInt(els.ctrlAimError.value, 0, 100, 0);
      state.offlineSettings.aimErrorPercent = v;
      els.ctrlAimError.value = String(v);
      els.ctrlAimErrorRange.value = String(v);
      state.offlineDirty = true;
    });

    bindOfflineToggle(els.ctrlBotNavigate, 'navigate');

    // Offline tab: Infantry brain
    els.ctrlAiDifficulty.addEventListener('click', (event) => {
      const btn = event.target.closest('.seg-btn');
      if (!btn || btn.disabled) {
        return;
      }
      state.offlineSettings.difficulty = clampInt(btn.dataset.value, 0, 4, 2);
      state.offlineDirty = true;
      state.offlineNotice = null;
      renderOfflinePanel();
    });

    bindOfflineToggle(els.ctrlProWeapons, 'strongWeapons');
    bindOfflineToggle(els.ctrlBayonetCharge, 'bayonetCharge');
    bindOfflineToggle(els.ctrlMortars, 'mortars');
    bindOfflineToggle(els.ctrlMortarEnabled, 'mortarEnabled');
    bindOfflineToggle(els.ctrlIncendiary, 'allowIncendiary');
    bindOfflineToggle(els.ctrlCoverCrouch, 'phase1CoverCrouch');
    bindOfflineToggle(els.ctrlBipod, 'phase1Bipod');
    bindOfflineToggle(els.ctrlSupportBoost, 'phase1SupportBoost');
    bindOfflineToggle(els.ctrlRangeExt, 'phase1RangeExt');
    bindOfflineToggle(els.ctrlCapturePressure, 'phase1CapturePressure');
    bindOfflineToggle(els.ctrlMedicYield, 'phase1Yield');
    bindOfflineToggle(els.ctrlPreferAmmo, 'preferAmmoCrate');
    bindOfflineToggle(els.ctrlSmokeSight, 'smokeSight');
    bindOfflineToggle(els.ctrlPerfSilent, 'perfSilentLog');

    els.ctrlShotgunReactionMs.addEventListener('input', () => {
      const v = clampInt(els.ctrlShotgunReactionMs.value, 0, 2000, 250);
      state.offlineSettings.shotgunReactionMs = v;
      state.offlineDirty = true;
    });
    els.ctrlShotgunReactionMs.addEventListener('change', () => {
      const v = clampInt(els.ctrlShotgunReactionMs.value, 0, 2000, 250);
      state.offlineSettings.shotgunReactionMs = v;
      els.ctrlShotgunReactionMs.value = String(v);
      state.offlineDirty = true;
    });

    els.ctrlBannedWeapons.addEventListener('input', () => {
      state.offlineSettings.bannedWeapons = els.ctrlBannedWeapons.value;
      state.offlineDirty = true;
    });

    // Offline tab: Vehicle brain
    bindOfflineToggle(els.ctrlVehicleBrainEnabled, 'vehicleBrainEnabled');
    bindOfflineToggle(els.ctrlAllowTanks, 'allowTanks');
    bindOfflineToggle(els.ctrlAllowTransports, 'allowTransports');
    bindOfflineToggle(els.ctrlAllowAircraft, 'allowAircraft');
    bindOfflineToggle(els.ctrlTurretRealism, 'turretRealism');
    bindOfflineToggle(els.ctrlHumanVehPriority, 'humanVehPriority');
    bindOfflineToggle(els.ctrlBehemoths, 'behemoths');
    bindOfflineToggle(els.ctrlPlayerSeatPriority, 'enablePlayerSeatPriority');
    bindOfflineToggle(els.ctrlAutoBoard, 'autoBoard');
    bindOfflineToggle(els.ctrlPassengerApproach, 'enablePassengerApproach');

    els.ctrlStationaryGate.addEventListener('click', (event) => {
      const btn = event.target.closest('.seg-btn');
      if (!btn || btn.disabled) {
        return;
      }
      state.offlineSettings.stationaryGate = btn.dataset.value;
      state.offlineDirty = true;
      state.offlineNotice = null;
      renderOfflinePanel();
    });

    els.ctrlTankMode.addEventListener('change', () => {
      state.offlineSettings.tankMode = Number(els.ctrlTankMode.value) === 1 ? 1 : 0;
      state.offlineDirty = true;
    });

    els.ctrlBehemothAiMode.addEventListener('change', () => {
      state.offlineSettings.behemothAiMode = els.ctrlBehemothAiMode.value;
      state.offlineDirty = true;
    });

    els.ctrlFixedAaPauseTicks.addEventListener('input', () => {
      const v = clampInt(els.ctrlFixedAaPauseTicks.value, 0, 16, 0);
      state.offlineSettings.fixedAaPauseTicks = v;
      state.offlineDirty = true;
    });
    els.ctrlFixedAaPauseTicks.addEventListener('change', () => {
      const v = clampInt(els.ctrlFixedAaPauseTicks.value, 0, 16, 0);
      state.offlineSettings.fixedAaPauseTicks = v;
      els.ctrlFixedAaPauseTicks.value = String(v);
      state.offlineDirty = true;
    });

    els.ctrlVehicleGraceSec.addEventListener('input', () => {
      const v = clampInt(els.ctrlVehicleGraceSec.value, 0, 120, 30);
      state.offlineSettings.humanVehGraceSec = v;
      state.offlineDirty = true;
    });
    els.ctrlVehicleGraceSec.addEventListener('change', () => {
      const v = clampInt(els.ctrlVehicleGraceSec.value, 0, 120, 30);
      state.offlineSettings.humanVehGraceSec = v;
      els.ctrlVehicleGraceSec.value = String(v);
      state.offlineDirty = true;
    });

    els.btnOfflineSave.addEventListener('click', handleSaveOfflineSettings);
    els.btnOfflineLaunch.addEventListener('click', () => handleLaunchOfflineMp(false));

    // Settings tab
    els.ctrlOpenxrRuntime.addEventListener('change', () => {
      state.config.openxrRuntime = els.ctrlOpenxrRuntime.value || 'auto';
      state.configDirty = true;
      state.settingsNotice = null;
      renderSettingsPanel();
    });

    els.ctrlResScalePresets.addEventListener('click', (event) => {
      const btn = event.target.closest('.seg-btn');
      if (!btn || state.busy) {
        return;
      }
      state.config.resolutionScale = Number(btn.dataset.value);
      state.configDirty = true;
      state.settingsNotice = null;
      renderSettingsPanel();
    });

    els.ctrlResScale.addEventListener('input', () => {
      state.config.resolutionScale = Number(els.ctrlResScale.value);
      state.configDirty = true;
      state.settingsNotice = null;
      renderSettingsPanel();
    });

    els.ctrlSnapTurn.addEventListener('click', (event) => {
      const btn = event.target.closest('.seg-btn');
      if (!btn || state.busy) {
        return;
      }
      state.config.snapTurnDegrees = Number(btn.dataset.value);
      state.configDirty = true;
      state.settingsNotice = null;
      renderSettingsPanel();
    });

    els.ctrlTurretSens.addEventListener('input', () => {
      state.config.turretStickSensitivity = Number(els.ctrlTurretSens.value);
      state.configDirty = true;
      state.settingsNotice = null;
      els.valTurretSens.textContent = state.config.turretStickSensitivity.toFixed(2);
      setNotice(els.settingsNotice, null);
    });

    els.ctrlTripodSens.addEventListener('input', () => {
      state.config.tripodAimSensitivity = Number(els.ctrlTripodSens.value);
      state.configDirty = true;
      state.settingsNotice = null;
      els.valTripodSens.textContent = state.config.tripodAimSensitivity.toFixed(2);
      setNotice(els.settingsNotice, null);
    });

    els.ctrlWeightDamp.addEventListener('input', () => {
      state.config.oneHandedWeightDamping = Number(els.ctrlWeightDamp.value);
      state.configDirty = true;
      state.settingsNotice = null;
      els.valWeightDamp.textContent = state.config.oneHandedWeightDamping.toFixed(2);
      setNotice(els.settingsNotice, null);
    });

    els.ctrlPitchOffset.addEventListener('input', () => {
      state.config.weaponAimPitchOffsetDeg = Number(els.ctrlPitchOffset.value);
      state.configDirty = true;
      state.settingsNotice = null;
      els.valPitchOffset.textContent = formatPitch(state.config.weaponAimPitchOffsetDeg);
      setNotice(els.settingsNotice, null);
    });

    els.ctrlReticle.addEventListener('change', () => {
      state.config.enableDynamic3DReticle = els.ctrlReticle.checked;
      state.configDirty = true;
      state.settingsNotice = null;
      setNotice(els.settingsNotice, null);
    });

    els.ctrlImmersiveMode.addEventListener('change', () => {
      state.config.immersiveMode = els.ctrlImmersiveMode.checked;
      state.configDirty = true;
      state.settingsNotice = null;
      setNotice(els.settingsNotice, null);
    });

    els.ctrlVignette.addEventListener('change', () => {
      state.config.enableComfortVignette = els.ctrlVignette.checked;
      state.configDirty = true;
      state.settingsNotice = null;
      setNotice(els.settingsNotice, null);
    });

    els.btnSaveConfig.addEventListener('click', handleSaveConfig);
    els.btnResetConfig.addEventListener('click', handleResetConfig);

    window.addEventListener('focus', () => {
      if (!state.busy && getTauriInvoke()) {
        refreshLauncherState(true);
        if (state.activeTab === 'offline') {
          loadOfflineData(false);
        }
      }
    });

    window.addEventListener('keydown', (event) => {
      if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === 's') {
        if (state.activeTab === 'settings') {
          event.preventDefault();
          handleSaveConfig();
        } else if (state.activeTab === 'offline') {
          event.preventDefault();
          handleSaveOfflineSettings();
        }
      }
    });
  }

  function bindTauriEvents() {
    if (window.__TAURI__ && window.__TAURI__.event && typeof window.__TAURI__.event.listen === 'function') {
      window.__TAURI__.event.listen('launch-status', (event) => {
        const payload = event && event.payload;
        if (!payload || !payload.message || !state.busy) {
          return;
        }
        const nextNotice = { tone: 'neutral', text: String(payload.message) };
        if (state.activeLaunchTarget === 'offline') {
          state.offlineNotice = nextNotice;
          setNotice(els.offlineNotice, state.offlineNotice);
        } else {
          state.launchNotice = nextNotice;
          setNotice(els.launchNotice, state.launchNotice);
        }
      }).catch(() => {});
    }
  }

  async function init() {
    bindEvents();
    bindTauriEvents();
    renderAllPanels();
    await refreshLauncherState(false);
    await loadConfig(false);
    await loadOfflineData(false);
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', init);
  } else {
    init();
  }
})();
