// SPDX-License-Identifier: Apache-2.0
// Afar Desktop WebView bridge shim: WebView2 (Win), WKWebView (Mac), WebKitGTK (Linux).
'use strict';
(function () {
  if (window.__TAURI__ && window.__TAURI__.core && typeof window.__TAURI__.core.invoke === 'function') return;
  const LONG_CMDS = new Set(['pair', 'unlock', 'direct_start', 'apply_display_layout']);
  let nextId = 1;
  const pending = new Map();
  const getWv = () => window.chrome && window.chrome.webview;
  const parseReply = (raw) => (typeof raw === 'string' ? (() => { try { return JSON.parse(raw); } catch (_) { return null; } })() : (raw && typeof raw === 'object' ? raw : null));
  const finish = (id, raw) => {
    const entry = pending.get(id);
    if (!entry) return;
    pending.delete(id); clearTimeout(entry.timer);
    const r = parseReply(raw);
    if (r && r.ok) entry.resolve(r.data); else entry.reject((r && r.err) || { code: 'internal', message: '未知错误' });
  };
  window.__afarNativeReply = finish;
  const initWv = getWv();
  if (initWv && typeof initWv.addEventListener === 'function') {
    initWv.addEventListener('message', (ev) => { const r = parseReply(ev && ev.data); if (r && r.id != null) finish(r.id, r); });
  }
  function invoke(cmd, args) {
    const name = String(cmd), id = nextId++, timeoutMs = LONG_CMDS.has(name) ? 60000 : 30000;
    const env = { id: id, cmd: name, args: (args && typeof args === 'object') ? args : {} };
    return new Promise((resolve, reject) => {
      const fail = (e) => { if (!pending.has(id)) return; pending.delete(id); clearTimeout(timer); reject(e); };
      const timer = setTimeout(() => fail({ code: 'timeout', message: '操作超时，请重试' }), timeoutMs);
      pending.set(id, { resolve: resolve, reject: reject, timer: timer });
      try {
        const wv = getWv();
        if (wv && typeof wv.postMessage === 'function') { wv.postMessage(env); return; }
        const br = window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.afarBridge;
        if (br && typeof br.postMessage === 'function') {
          const ret = br.postMessage(env);
          if (ret && typeof ret.then === 'function') {
            ret.then((r) => finish(id, r), (err) => fail(err && err.code ? err : { code: 'internal', message: String(err || 'Bridge error') }));
          }
          return;
        }
        fail({ code: 'no_tauri', message: 'Native bridge unavailable' });
      } catch (err) {
        fail({ code: 'internal', message: String((err && err.message) || err || 'Bridge error') });
      }
    });
  }
  window.__TAURI__ = { core: { invoke: invoke } };
  if (/\/hud\.html$/i.test((window.location && window.location.pathname) || '')) return;
  const plat = initWv ? 'win' : (/Mac/i.test((navigator && (navigator.platform || navigator.userAgent)) || '') ? 'mac' : 'linux');
  const setChrome = () => { if (document.documentElement) document.documentElement.setAttribute('data-desktop-chrome', plat); };
  setChrome();
  if (plat !== 'win') { if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', setChrome, { once: true }); return; }
  const ICO_LOGO = '<svg class="af-wb-ico" width="18" height="12" viewBox="0 0 18 12" fill="none" stroke="#111" stroke-linejoin="round" aria-hidden="true"><rect x="1" y="1" width="16" height="10" rx="3" fill="#fff" stroke-width="1.4"/><rect x="3" y="2.6" width="12" height="6.8" rx="1.6" fill="#ffe45c" stroke-width="1"/><circle cx="13.2" cy="7.6" r="0.85" fill="#111" stroke="none"/></svg>';
  const ICO_MIN = '<svg viewBox="0 0 10 10" fill="none" stroke="currentColor" stroke-width="1.2" stroke-linecap="round" aria-hidden="true"><path d="M1.2 5h7.6"/></svg>';
  const ICO_MAX = '<svg viewBox="0 0 10 10" fill="none" stroke="currentColor" stroke-width="1.15" aria-hidden="true"><rect x="1.5" y="1.5" width="7" height="7" rx="1"/></svg>';
  const ICO_RESTORE = '<svg viewBox="0 0 10 10" fill="none" stroke="currentColor" stroke-width="1.15" aria-hidden="true"><rect x="1.3" y="2.8" width="5.8" height="5.8" rx="0.9"/><path d="M3.2 2.8V2.1a.8.8 0 0 1 .8-.8h3.9a.8.8 0 0 1 .8.8v3.9a.8.8 0 0 1-.8.8h-.8"/></svg>';
  const ICO_CLOSE = '<svg viewBox="0 0 10 10" fill="none" stroke="currentColor" stroke-width="1.2" stroke-linecap="round" aria-hidden="true"><path d="M1.6 1.6l6.8 6.8M8.4 1.6l-6.8 6.8"/></svg>';
  let maxBtnRef = null, lastMaximized = false;
  const winAct = (a) => invoke('win_chrome', { action: a }).catch(() => {});
  function applyWinState(st) {
    lastMaximized = !!(st && st.maximized);
    if (!maxBtnRef) return;
    const lbl = lastMaximized ? '还原' : '最大化';
    maxBtnRef.innerHTML = lastMaximized ? ICO_RESTORE : ICO_MAX;
    maxBtnRef.setAttribute('aria-label', lbl); maxBtnRef.setAttribute('title', lbl); maxBtnRef.setAttribute('data-maximized', String(lastMaximized));
  }
  window.__afarWinState = applyWinState;
  function mountWinTitlebar() {
    setChrome();
    if (!document.body || document.getElementById('af-win-bar')) return;
    const bar = document.createElement('header');
    bar.id = 'af-win-bar'; bar.className = 'af-win-bar';
    bar.innerHTML = '<div class="af-wb-brand">' + ICO_LOGO + '<span class="af-wb-title">Afar</span></div><div class="af-wb-drag"></div><div class="af-wb-btns"><button type="button" class="af-wb-btn af-wb-min" aria-label="最小化" title="最小化">' + ICO_MIN + '</button><button type="button" class="af-wb-btn af-wb-max" aria-label="最大化" title="最大化">' + ICO_MAX + '</button><button type="button" class="af-wb-btn af-wb-close" aria-label="关闭" title="关闭">' + ICO_CLOSE + '</button></div>';
    maxBtnRef = bar.querySelector('.af-wb-max');
    applyWinState({ maximized: lastMaximized });
    let lastDownTs = 0, lastDownX = 0, lastDownY = 0, lastToggleTs = 0;
    const isBtn = (ev) => ev.target && ev.target.closest && ev.target.closest('button');
    bar.addEventListener('mousedown', (ev) => {
      if (ev.button !== 0 || isBtn(ev)) return;
      ev.preventDefault(); const now = Date.now();
      if (ev.detail >= 2 || ((now - lastDownTs) < 350 && Math.abs(ev.screenX - lastDownX) <= 4 && Math.abs(ev.screenY - lastDownY) <= 4)) {
        lastDownTs = 0; lastToggleTs = now; winAct('toggle_maximize');
      } else { lastDownTs = now; lastDownX = ev.screenX; lastDownY = ev.screenY; winAct('drag'); }
    });
    bar.addEventListener('dblclick', (ev) => {
      if (isBtn(ev)) return; ev.preventDefault(); const now = Date.now();
      if ((now - lastToggleTs) > 400) { lastToggleTs = now; winAct('toggle_maximize'); }
    });
    [['.af-wb-min', 'minimize'], ['.af-wb-max', 'toggle_maximize'], ['.af-wb-close', 'close']].forEach(([s, a]) => bar.querySelector(s).addEventListener('click', () => winAct(a)));
    document.body.insertBefore(bar, document.body.firstChild);
    invoke('win_chrome', { action: 'state' }).then(applyWinState).catch(() => {});
  }
  if (document.readyState === 'loading' || !document.body) document.addEventListener('DOMContentLoaded', mountWinTitlebar, { once: true });
  else mountWinTitlebar();
})();
