// Afar iPad UI bilingual helper (zh-CN / en), auto-detected from iPadOS system language
// with optional in-app toggle saved in localStorage ('afar.lang').
'use strict';

(function () {
  const KEY = 'afar.lang';
  const qp = (typeof location !== 'undefined' && location.search)
    ? new URLSearchParams(location.search).get('lang')
    : null;
  const sysLang = (navigator.languages && navigator.languages[0]) || navigator.language || 'en';

  function loadSaved() {
    try { return localStorage.getItem(KEY) || ''; } catch (_) { return ''; }
  }

  let curZh = qp ? /^zh/i.test(qp)
    : loadSaved() ? /^zh/i.test(loadSaved())
    : /^zh\b/i.test(sysLang);

  function syncHtmlLang() {
    document.documentElement.lang = curZh ? 'zh-CN' : 'en';
  }
  syncHtmlLang();

  const isZh = () => curZh;
  const T = (zh, en) => (curZh ? zh : en);

  function setLang(lang) {
    curZh = /^zh/i.test(String(lang || ''));
    try { localStorage.setItem(KEY, curZh ? 'zh' : 'en'); } catch (_) { /* ignore */ }
    syncHtmlLang();
    return curZh;
  }

  function toggleLang() {
    return setLang(curZh ? 'en' : 'zh');
  }

  const ERR_EN = {
    no_tauri: 'Please open inside the Afar app',
    offline: 'Could not reach this computer',
    unauthorized: 'Pairing expired — please pair again',
    upgrade_required: 'Please update Afar and try again',
    bad_request: 'Invalid request',
    not_found: 'Computer not found',
    mitm: 'Server identity verification failed',
    wrong_code: 'Incorrect pairing code',
    wrong_password: 'Incorrect Mac login password',
    no_password: 'Mac login password is not saved yet',
    not_ready: 'Remote unlock info not saved yet — unlock on your Mac once while Afar is online',
    biometric_cancelled: 'Cancelled',
    no_ipad: 'No nearby iPad found for Sidecar',
    choose_ipad: 'Multiple iPads found nearby — please choose one',
    pair_closed: 'Pairing is closed — open "Pair New iPad…" on your computer first',
    pairing_closed: 'Pairing is closed — open "Pair New iPad…" on your computer first',
    locked: 'Too many failed attempts — please wait and try again',
    busy: 'Another operation is in progress — try again in a moment',
    perm_missing: 'Screen Recording and Accessibility permissions are required on this Mac',
    bt_denied: 'Bluetooth permission is required on this Mac',
    stream_busy: 'Another device is currently using this computer’s display',
    stream_stopping: 'Direct stream is stopping — please try again in a moment',
    draining: 'Afar on this computer is shutting down',
    forbidden: 'Not authorized to control another device’s session',
    unsupported: 'This mode is not supported on this computer',
    unavailable: 'Direct streaming is not available in this environment',
    unknown_command: 'Unsupported action — please update Afar',
    CERT_NOT_READY: 'TLS certificate fingerprint is not ready on this computer',
    layout_single: 'Only 1 display is currently online',
    layout_busy: 'Display layout is busy — please try again in a moment',
    layout_failed: 'Failed to apply display layout',
    default_mode_failed: 'Failed to update default display mode',
  };

  const ERR_ZH = {
    layout_single: '当前仅有 1 台显示器在线',
    layout_busy: '正在调整显示，请稍候重试',
    layout_failed: '应用屏幕排列失败，请重试',
    forbidden: '无权操作其他设备的显示会话',
    draining: '电脑端 Afar 正在退出',
    pair_closed: '配对窗口未打开，请先在电脑端点击“配对新 iPad…”',
    pairing_closed: '配对窗口未打开，请先在电脑端点击“配对新 iPad…”',
    unsupported: '当前主机不支持此模式',
    bt_denied: '请先在 Mac 系统设置中允许 Afar 使用蓝牙',
  };

  function trErr(e) {
    const raw = (e && (e.message || e.error)) || String(e || '');
    const code = e && e.code;
    if (curZh) {
      if (code && ERR_ZH[code] && (!raw || raw === code || !/[\u4e00-\u9fff]/.test(raw))) {
        return ERR_ZH[code];
      }
      return raw || (code && ERR_ZH[code]) || '请求失败';
    }
    if (code && code !== 'bad_request' && code !== 'internal' && ERR_EN[code]) return ERR_EN[code];
    if (/[\u4e00-\u9fff]/.test(raw)) {
      if (raw.includes('60 秒内未能接管键盘')) return 'Could not take over the keyboard within 60s — please make sure it is disconnected on iPad';
      if (raw.includes('6 位')) return 'Please enter the 6-digit pairing code';
      if (raw.includes('地址')) return 'Invalid host address format';
      if (raw.includes('密码不能为空')) return 'Password cannot be empty';
      if (raw.includes('密码')) return 'Password verification failed';
      if (raw.includes('名称')) return 'Name cannot be empty';
      if (raw.includes('证书指纹') || raw.includes('服务端证书')) return 'Could not verify the host certificate';
      if (raw.includes('配对窗口')) return ERR_EN.pairing_closed;
      if (raw.includes('配对')) return 'Pairing failed';
      if (raw.includes('超时')) return 'Connection timed out';
      if (raw.includes('安全连接')) return 'Secure connection failed';
      if (raw.includes('远程登录') || raw.includes('SSH')) return 'Could not connect to Remote Login (SSH) on Mac';
      if (raw.includes('连接') || raw.includes('连不上')) return 'Could not connect to this computer';
      if (raw.includes('蓝牙')) return 'Could not access Bluetooth keyboards on Mac';
      if (raw.includes('钥匙串')) return 'Failed to save credentials to Keychain';
      if (raw.includes('缩放') || raw.includes('显示大小')) return 'Failed to change display scaling';
      if (raw.includes('System Events') || raw.includes('自动化')) return 'Mac did not allow restart via System Events';
      if (raw.includes('重启')) return 'Failed to restart the computer';
      if (raw.includes('屏幕录制') || raw.includes('辅助功能')) return ERR_EN.perm_missing;
      if (raw.includes('直连正在停止')) return ERR_EN.stream_stopping;
      if (raw.includes('直连通道正忙') || raw.includes('正在直连显示') || raw.includes('正在随航显示') || raw.includes('当前处于直连显示模式')) return ERR_EN.stream_busy;
      if (raw.includes('虚拟屏')) return 'Virtual display is not ready';
      if (raw.includes('排序')) return 'Failed to save device order';
      if (raw.includes('麦克风')) return 'Failed to save microphone setting';
      if (raw.includes('4:4:4')) return 'Failed to save Sharp Text Mode setting';
      if (raw.includes('使用模式')) return 'Failed to save display mode';
      if (raw.includes('显示方式')) return 'Failed to update default display mode';
      if (raw.includes('显示器列表')) return 'Failed to load displays';
      if (raw.includes('屏幕排列') || raw.includes('显示器布局')) return ERR_EN.layout_failed;
      if (raw.includes('采集源')) return 'Capture source is not ready on this computer';
      if (raw.includes('内存不足')) return 'Out of memory';
      if (raw.includes('直连')) return 'Direct stream failed';
      if (code === 'bad_request') return ERR_EN.bad_request;
      if (code === 'internal') return 'Internal error';
      return 'Request failed';
    }
    if (code && ERR_EN[code]) return ERR_EN[code];
    return raw || 'Unknown error';
  }

  function trNote(s) {
    if (curZh || !s) return s || '';
    if (!/[\u4e00-\u9fff]/.test(s)) return s;
    return trErr({ message: s });
  }

  function trDetail(s) {
    if (curZh || !s) return s || '';
    const mShow = s.match(/^正在显示到\s+(.+)$/);
    if (mShow) return `Showing on ${mShow[1]}`;
    if (s.includes('正在连接')) return 'Connecting…';
    if (s.includes('点一下开始使用')) return 'Tap to connect';
    if (s.includes('找不到这台 Mac') || s.includes('找不到这台电脑') || s.includes('找不到这台设备')) return 'Computer unreachable (powered off, offline, or different network)';
    if (s.includes('磁盘已解锁，请在 Mac 上登录一次')) return 'Disk unlocked — please sign in on your Mac once';
    if (s.includes('还没记下远程解锁信息')) return 'Waiting for unlock — unlock directly on your Mac this time';
    if (s.includes('等待解锁')) return 'Waiting for unlock, or Afar is not running';
    if (s.includes('Afar 没响应')) return 'Computer is awake, but Afar is not responding (at login screen or quit)';
    if (s.includes('密码')) return 'Tap to set your Mac login password';
    if (s.includes('重新配对') || s.includes('失效')) return 'Pairing expired — please pair again';
    if (/[\u4e00-\u9fff]/.test(s)) return trErr({ message: s });
    return s;
  }

  function trScale(s) {
    if (!s) return '';
    if (curZh) return s.label || s.key;
    return ({ larger: 'Larger Text', default: 'Default', more: 'More Space' }[s.key]) || s.label || s.key;
  }

  function trStageMsg(stage, raw) {
    if (curZh) return raw || '';
    const mapped = {
      started: 'Afar has been restarted on your Mac — waiting for it to come online…',
      unlocked: 'Disk unlocked — your Mac is booting up…',
      dropped: 'Unlock command sent — waiting for your Mac to finish booting…',
      needs_login: 'Disk unlocked — please sign in on your Mac once.',
      no_agent: 'Afar login item is not installed on this Mac. Open Afar from Applications on your Mac first.',
    }[stage];
    if (mapped) return mapped;
    if (raw && /[\u4e00-\u9fff]/.test(raw)) return 'Unknown status';
    return raw || '';
  }

  function trDisplaySummary(c) {
    if (!c) return T('连接后可调位置', 'Connect to arrange');
    if (c.display_mirrored) return T('镜像中 · 点此恢复双屏扩展', 'Mirrored · Restore Extended');
    const cnt = Number(c.display_count) || 0;
    if (cnt < 2) {
      return c.state === 'showing'
        ? T('仅单屏在线', 'Single display only')
        : T('连接后可调位置', 'Connect to arrange');
    }
    const isWin = !!(c.host_os === 'windows' || (c.capabilities && c.capabilities.sidecar === false));
    const sideZh = { left: '左侧', right: '右侧', top: '上方', bottom: '下方' }[c.ipad_side] || '';
    const sideEn = { left: 'left', right: 'right', top: 'top', bottom: 'bottom' }[c.ipad_side] || '';
    const mainZh = c.display_main_role === 'ipad'
      ? 'iPad 为主屏'
      : c.display_main_role === 'builtin'
        ? (isWin ? '笔记本为主屏' : 'MacBook 为主屏')
        : c.display_main_role === 'physical'
          ? (isWin ? '电脑为主屏' : 'Mac 为主屏')
          : '';
    const mainEn = c.display_main_role === 'ipad'
      ? 'iPad main'
      : c.display_main_role === 'builtin'
        ? (isWin ? 'Laptop main' : 'MacBook main')
        : c.display_main_role === 'physical'
          ? (isWin ? 'PC main' : 'Mac main')
          : '';
    if (curZh) {
      const parts = [sideZh ? `iPad 在${sideZh}` : '', mainZh].filter(Boolean);
      return parts.length ? parts.join(' · ') : `${cnt} 屏扩展`;
    }
    const parts = [sideEn ? `iPad on ${sideEn}` : '', mainEn].filter(Boolean);
    return parts.length ? parts.join(' · ') : `${cnt} displays`;
  }

  window.AF_I18N = { isZh, T, setLang, toggleLang, trErr, trNote, trDetail, trScale, trStageMsg, trDisplaySummary };
})();
