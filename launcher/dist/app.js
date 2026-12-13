(() => {
  'use strict';

  const DEFAULT_CONFIG = Object.freeze({
    snapTurnDegrees: 45.0,
    enableDynamic3DReticle: true,
    enableComfortVignette: true,
    turretStickSensitivity: 1.0,
    oneHandedWeightDamping: 1.0,
    weaponAimPitchOffsetDeg: 0.0,
  });

  const PREVIEW_STATE = Object.freeze({
    launcherVersion: '0.0.1',
    gameDir: '',
    platform: 'Unknown',
    installMode: 'Uninstalled',
    dx11Ready: true,
    openxrRuntime: '未检测到',
    openxrReady: false,
    payloadReady: false,
    gameRunning: false,
    statusMessage: '当前为浏览器静态预览模式，请通过 Tauri 启动器运行完整功能。',
  });

  const state = {
    activeTab: 'launch',
    busy: false,
    launcher: null,
    config: { ...DEFAULT_CONFIG },
    configLoaded: false,
    configDirty: false,
    launchNotice: null, // { tone: 'neutral' | 'ok' | 'warn' | 'err', text: string }
    settingsNotice: null,
  };

  const els = {
    version: document.getElementById('launcher-version'),
    tabLaunch: document.getElementById('tab-launch'),
    tabSettings: document.getElementById('tab-settings'),
    panelLaunch: document.getElementById('panel-launch'),
    panelSettings: document.getElementById('panel-settings'),
    footerLaunch: document.getElementById('footer-launch'),
    footerSettings: document.getElementById('footer-settings'),

    platformTag: document.getElementById('platform-tag'),
    gameDirText: document.getElementById('game-dir-text'),
    btnRefresh: document.getElementById('btn-refresh'),
    btnPickDir: document.getElementById('btn-pick-dir'),

    envInstallStatus: document.getElementById('env-install-status'),
    envDx11Status: document.getElementById('env-dx11-status'),
    envOpenxrStatus: document.getElementById('env-openxr-status'),
    launchNotice: document.getElementById('launch-notice'),
    launchFooterHint: document.getElementById('launch-footer-hint'),
    btnPrimaryAction: document.getElementById('btn-primary-action'),
    btnSecondaryAction: document.getElementById('btn-secondary-action'),

    ctrlSnapTurn: document.getElementById('ctrl-snap-turn'),
    valSnapTurn: document.getElementById('val-snap-turn'),
    ctrlTurretSens: document.getElementById('ctrl-turret-sens'),
    valTurretSens: document.getElementById('val-turret-sens'),
    ctrlWeightDamp: document.getElementById('ctrl-weight-damp'),
    valWeightDamp: document.getElementById('val-weight-damp'),
    ctrlPitchOffset: document.getElementById('ctrl-pitch-offset'),
    valPitchOffset: document.getElementById('val-pitch-offset'),
    ctrlReticle: document.getElementById('ctrl-reticle'),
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
      if (cmd === 'load_vr_config' || cmd === 'reset_vr_config') {
        return { ...DEFAULT_CONFIG };
      }
      if (cmd === 'save_vr_config' && args && args.config) {
        return { ...args.config };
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

  function setActiveTab(tab) {
    state.activeTab = tab;
    const isLaunch = tab === 'launch';

    els.tabLaunch.classList.toggle('is-active', isLaunch);
    els.tabLaunch.setAttribute('aria-selected', String(isLaunch));
    els.tabSettings.classList.toggle('is-active', !isLaunch);
    els.tabSettings.setAttribute('aria-selected', String(!isLaunch));

    els.panelLaunch.hidden = !isLaunch;
    els.panelSettings.hidden = isLaunch;
    els.footerLaunch.hidden = !isLaunch;
    els.footerSettings.hidden = isLaunch;

    if (!isLaunch && !state.configLoaded) {
      loadConfig(false);
    }
  }

  function renderLaunchPanel() {
    const info = state.launcher;
    if (!info) {
      return;
    }

    els.version.textContent = info.launcherVersion || '0.0.1';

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

    // Row 1: Install / runtime status
    if (info.gameRunning) {
      els.envInstallStatus.textContent = '游戏运行中';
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

    // Footer buttons & contextual hint
    const mode = info.installMode || 'Uninstalled';
    if (mode === 'VRReady') {
      els.btnPrimaryAction.textContent = '启动游戏';
      els.btnPrimaryAction.dataset.action = 'launch';
      els.btnSecondaryAction.textContent = '切回原版（在线联机）';
      els.btnSecondaryAction.dataset.action = 'restore';
      els.launchFooterHint.textContent = '仅限单人战役离线体验，多人联机前请先切回原版。';
    } else if (mode === 'VanillaOnline') {
      els.btnPrimaryAction.textContent = '启用并启动 VR';
      els.btnPrimaryAction.dataset.action = 'launch';
      els.btnSecondaryAction.textContent = '仅启用 VR 模式';
      els.btnSecondaryAction.dataset.action = 'install';
      els.launchFooterHint.textContent = '当前为官方纯净原版，可正常进行在线多人联机。';
    } else {
      els.btnPrimaryAction.textContent = '安装 VR 模式';
      els.btnPrimaryAction.dataset.action = 'install';
      els.btnSecondaryAction.textContent = '安装并启动游戏';
      els.btnSecondaryAction.dataset.action = 'launch';
      els.launchFooterHint.textContent = '采用目录隔离方案，不修改原版游戏资产文件。';
    }

    // Notice priority: explicit busy/user notice > missing payload > game running > backend statusMessage
    let activeNotice = state.launchNotice;
    if (!activeNotice) {
      if (!info.payloadReady && mode === 'Uninstalled') {
        activeNotice = {
          tone: 'err',
          text: '未在启动器同级目录找到 mod/dxgi.dll 或 runtime/bf1.exe，请完整解压发布包后再安装。',
        };
      } else if (info.gameRunning) {
        activeNotice = {
          tone: 'warn',
          text: '检测到战地风云 1 正在运行，请先关闭游戏再执行模式切换或重新启动。',
        };
      } else if (info.statusMessage) {
        activeNotice = { tone: 'neutral', text: info.statusMessage };
      }
    }
    setNotice(els.launchNotice, activeNotice);

    // Disable logic to prevent races and invalid operations
    const cannotMutate = state.busy || !hasDir || info.gameRunning;
    const needsPayloadForInstall = !info.payloadReady && mode === 'Uninstalled';

    els.btnRefresh.disabled = state.busy;
    els.btnPickDir.disabled = state.busy;

    if (mode === 'VRReady') {
      els.btnPrimaryAction.disabled = cannotMutate;
      els.btnSecondaryAction.disabled = cannotMutate;
    } else if (mode === 'VanillaOnline') {
      els.btnPrimaryAction.disabled = cannotMutate;
      els.btnSecondaryAction.disabled = cannotMutate;
    } else {
      els.btnPrimaryAction.disabled = cannotMutate || needsPayloadForInstall;
      els.btnSecondaryAction.disabled = cannotMutate || needsPayloadForInstall;
    }
  }

  function renderSettingsPanel() {
    const cfg = state.config;
    const snapValue = Math.round(Number(cfg.snapTurnDegrees) || 45);
    els.valSnapTurn.textContent = `${snapValue}°`;

    const segButtons = els.ctrlSnapTurn.querySelectorAll('.seg-btn');
    segButtons.forEach((btn) => {
      const val = Number(btn.dataset.value);
      const selected = val === snapValue;
      btn.classList.toggle('is-selected', selected);
      btn.setAttribute('aria-checked', String(selected));
      btn.disabled = state.busy;
    });

    const turret = Number(cfg.turretStickSensitivity);
    els.ctrlTurretSens.value = Number.isFinite(turret) ? turret.toFixed(2) : '1.00';
    els.valTurretSens.textContent = Number(els.ctrlTurretSens.value).toFixed(2);
    els.ctrlTurretSens.disabled = state.busy;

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
    renderLaunchPanel();
    renderSettingsPanel();
  }

  async function refreshLauncherState(silent) {
    if (state.busy) {
      return;
    }
    if (!silent) {
      setBusy(true, '正在刷新本地环境与目录状态…');
    }
    try {
      const next = await invokeCommand('get_launcher_state');
      state.launcher = next;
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
      renderLaunchPanel();
      renderSettingsPanel();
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
      } else {
        state.launchNotice = null;
      }
    } catch (err) {
      state.launchNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderLaunchPanel();
      renderSettingsPanel();
    }
  }

  async function runLaunchAction(action) {
    if (state.busy) {
      return;
    }
    const mode = state.launcher ? state.launcher.installMode : 'Uninstalled';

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
      } catch (err) {
        state.launchNotice = { tone: 'err', text: formatError(err) };
      } finally {
        state.busy = false;
        renderLaunchPanel();
        renderSettingsPanel();
      }
      return;
    }

    if (action === 'restore') {
      setBusy(true, '正在卸载 VR 目录挂载并执行原版纯净校验…');
      try {
        const updated = await invokeCommand('restore_vanilla_mode');
        state.launcher = updated;
        state.launchNotice = {
          tone: 'ok',
          text: updated.statusMessage || '已恢复纯净官方原版，可安全进行在线联机。',
        };
      } catch (err) {
        state.launchNotice = { tone: 'err', text: formatError(err) };
      } finally {
        state.busy = false;
        renderLaunchPanel();
        renderSettingsPanel();
      }
      return;
    }

    if (action === 'launch') {
      const busyMsg =
        mode === 'Uninstalled'
          ? '正在安装 VR 模式并启动《战地风云 1》…'
          : mode === 'VanillaOnline'
            ? '正在启用 VR 模式并启动《战地风云 1》…'
            : '正在启动《战地风云 1》VR 模式…';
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
        state.busy = false;
        renderLaunchPanel();
        renderSettingsPanel();
      }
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
    state.busy = true;
    state.settingsNotice = { tone: 'neutral', text: '正在保存配置至 bf1vr.ini…' };
    renderLaunchPanel();
    renderSettingsPanel();

    const payload = {
      snapTurnDegrees: Number(state.config.snapTurnDegrees),
      enableDynamic3DReticle: Boolean(state.config.enableDynamic3DReticle),
      enableComfortVignette: Boolean(state.config.enableComfortVignette),
      turretStickSensitivity: Number(state.config.turretStickSensitivity),
      oneHandedWeightDamping: Number(state.config.oneHandedWeightDamping),
      weaponAimPitchOffsetDeg: Number(state.config.weaponAimPitchOffsetDeg),
    };

    try {
      const saved = await invokeCommand('save_vr_config', { config: payload });
      state.config = { ...DEFAULT_CONFIG, ...saved };
      state.configLoaded = true;
      state.configDirty = false;
      state.settingsNotice = {
        tone: 'ok',
        text: '已保存至 bf1vr.ini（支持游戏内热重载）',
      };
    } catch (err) {
      state.settingsNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderLaunchPanel();
      renderSettingsPanel();
    }
  }

  async function handleResetConfig() {
    if (state.busy) {
      return;
    }
    state.busy = true;
    state.settingsNotice = { tone: 'neutral', text: '正在恢复默认参数…' };
    renderLaunchPanel();
    renderSettingsPanel();

    try {
      const reset = await invokeCommand('reset_vr_config');
      state.config = { ...DEFAULT_CONFIG, ...reset };
      state.configLoaded = true;
      state.configDirty = false;
      state.settingsNotice = {
        tone: 'ok',
        text: '已恢复默认设置并保存至 bf1vr.ini（支持游戏内热重载）',
      };
    } catch (err) {
      state.settingsNotice = { tone: 'err', text: formatError(err) };
    } finally {
      state.busy = false;
      renderLaunchPanel();
      renderSettingsPanel();
    }
  }

  function bindEvents() {
    els.tabLaunch.addEventListener('click', () => setActiveTab('launch'));
    els.tabSettings.addEventListener('click', () => setActiveTab('settings'));

    els.btnRefresh.addEventListener('click', () => refreshLauncherState(false));
    els.btnPickDir.addEventListener('click', handlePickFolder);

    els.btnPrimaryAction.addEventListener('click', () => {
      runLaunchAction(els.btnPrimaryAction.dataset.action);
    });
    els.btnSecondaryAction.addEventListener('click', () => {
      runLaunchAction(els.btnSecondaryAction.dataset.action);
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
      }
    });

    window.addEventListener('keydown', (event) => {
      if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === 's' && state.activeTab === 'settings') {
        event.preventDefault();
        handleSaveConfig();
      }
    });
  }

  async function init() {
    bindEvents();
    renderSettingsPanel();
    await refreshLauncherState(false);
    await loadConfig(false);
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', init);
  } else {
    init();
  }
})();
