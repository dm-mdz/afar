// SPDX-License-Identifier: Apache-2.0
// Afar Desktop Stream HUD Display Arrangement Overlay Controller.
// Wraps shared ui/arrange.js inside a dark liquid-glass modal matching iPad HUD.
'use strict';

(function (root) {
  let active = null;

  const FALLBACK_ERR_ZH = {
    no_tauri: '原生桥接不可用',
    offline: '连不上这台电脑',
    not_found: '未检测到当前连接设备',
    bad_request: '请求参数无效',
    forbidden: '无权操作当前显示会话',
    timeout: '操作超时，请检查局域网连接后重试',
    layout_single: '当前仅有 1 台显示器在线',
    layout_busy: '正在调整显示，请稍候重试',
    layout_failed: '应用屏幕排列失败，请重试',
  };

  const FALLBACK_ERR_EN = {
    no_tauri: 'Native bridge unavailable',
    offline: 'Could not reach this PC',
    not_found: 'No active remote device',
    bad_request: 'Invalid request',
    forbidden: 'Not authorized to control this display session',
    timeout: 'Operation timed out — check local network and try again',
    layout_single: 'Only 1 display is currently online',
    layout_busy: 'Display layout is busy — please try again in a moment',
    layout_failed: 'Failed to apply display layout',
  };

  function defaultInvoke(cmd, args) {
    const t = root && root.__TAURI__;
    if (t && t.core && typeof t.core.invoke === 'function') {
      return t.core.invoke(cmd, args || {});
    }
    return Promise.reject({ code: 'no_tauri', message: 'Native bridge unavailable' });
  }

  function formatError(e, useZh) {
    const i18n = root && root.AF_I18N;
    if (i18n && typeof i18n.trErr === 'function' && typeof i18n.isZh === 'function' && i18n.isZh() === useZh) {
      return i18n.trErr(e);
    }
    const code = e && e.code;
    const raw = (e && (e.message || e.error)) || String(e || '');
    const map = useZh ? FALLBACK_ERR_ZH : FALLBACK_ERR_EN;
    if (code && map[code]) return map[code];
    return raw || (useZh ? '请求失败' : 'Request failed');
  }

  function close() {
    if (!active) return;
    const cur = active;
    active = null;
    if (cur.toastTimer) clearTimeout(cur.toastTimer);
    if (cur.observer) cur.observer.disconnect();
    if (cur.arrCtl && typeof cur.arrCtl.destroy === 'function') cur.arrCtl.destroy();
    if (cur.el) {
      cur.el.onpointerdown = null;
      cur.el.onclick = null;
      cur.el.innerHTML = '';
      cur.el.classList.add('hidden');
    }
  }

  function isOpen() {
    return !!active;
  }

  function isBusy() {
    return !!(active && active.applying);
  }

  function open(opts) {
    close();
    if (!opts || !opts.el) return;

    const el = opts.el;
    const devId = String(opts.devId || '').trim();
    const devName = String(opts.devName || '').trim();
    const i18n = root && root.AF_I18N;
    const useZh = (typeof opts.useZh === 'boolean')
      ? opts.useZh
      : (i18n && typeof i18n.isZh === 'function' ? i18n.isZh() : true);
    const T = (zh, en) => (useZh ? zh : en);
    const invoke = (typeof opts.invoke === 'function') ? opts.invoke : defaultInvoke;
    const onClose = (typeof opts.onClose === 'function') ? opts.onClose : () => {};
    const onSnapshot = (typeof opts.onSnapshot === 'function') ? opts.onSnapshot : () => {};
    const onApplied = (typeof opts.onApplied === 'function') ? opts.onApplied : () => {};

    const card = document.createElement('div');
    card.className = 'ha-card';
    card.setAttribute('role', 'dialog');
    card.setAttribute('aria-modal', 'true');
    card.setAttribute('aria-label', T('屏幕排列', 'Display Arrangement'));

    const hd = document.createElement('div');
    hd.className = 'ha-hd';

    const hdLeft = document.createElement('div');
    hdLeft.className = 'ha-hd-l';

    const titleEl = document.createElement('b');
    titleEl.className = 'ha-title';
    titleEl.textContent = T('屏幕排列', 'Display Arrangement');
    hdLeft.appendChild(titleEl);

    if (devName) {
      const devEl = document.createElement('span');
      devEl.className = 'ha-dev';
      devEl.textContent = devName;
      hdLeft.appendChild(devEl);
    }

    const dirtyEl = document.createElement('span');
    dirtyEl.className = 'ha-dirty hidden';
    dirtyEl.textContent = T('预览未应用', 'Preview');
    hdLeft.appendChild(dirtyEl);

    const closeBtn = document.createElement('button');
    closeBtn.className = 'ha-close';
    closeBtn.type = 'button';
    closeBtn.setAttribute('aria-label', T('关闭', 'Close'));
    closeBtn.innerHTML = '&#215;';

    hd.appendChild(hdLeft);
    hd.appendChild(closeBtn);

    const mountEl = document.createElement('div');
    mountEl.className = 'ha-mount';

    const toastEl = document.createElement('div');
    toastEl.className = 'ha-toast hidden';
    toastEl.setAttribute('role', 'status');
    toastEl.setAttribute('aria-live', 'polite');

    card.appendChild(hd);
    card.appendChild(mountEl);
    card.appendChild(toastEl);

    el.innerHTML = '';
    el.appendChild(card);
    el.classList.remove('hidden');

    const inst = {
      el,
      arrCtl: null,
      observer: null,
      toastTimer: null,
      applying: false,
      lastApplyFailed: false,
    };
    active = inst;

    function showToast(text, isErr, persist) {
      if (active !== inst) return;
      if (inst.toastTimer) {
        clearTimeout(inst.toastTimer);
        inst.toastTimer = null;
      }
      const msg = String(text || '').trim();
      if (!msg) {
        toastEl.classList.add('hidden');
        toastEl.classList.remove('is-err');
        toastEl.textContent = '';
        return;
      }
      toastEl.textContent = msg;
      toastEl.classList.toggle('is-err', !!isErr);
      toastEl.classList.remove('hidden');
      if (!persist) {
        inst.toastTimer = setTimeout(() => {
          if (active !== inst) return;
          toastEl.classList.add('hidden');
        }, isErr ? 5500 : 3200);
      }
    }

    function syncDirty() {
      if (active !== inst) return;
      dirtyEl.classList.toggle('hidden', !mountEl.querySelector('.arr-dirty-pill'));
    }

    function requestClose() {
      if (active !== inst || inst.applying) return;
      close();
      onClose();
    }

    closeBtn.onclick = requestClose;

    let bgDown = false;
    el.onpointerdown = (ev) => { bgDown = (ev.target === el); };
    el.onclick = (ev) => {
      const hitBg = bgDown && ev.target === el;
      bgDown = false;
      if (hitBg) requestClose();
    };

    if (typeof MutationObserver === 'function') {
      inst.observer = new MutationObserver(syncDirty);
      inst.observer.observe(mountEl, { childList: true, subtree: true });
    }

    if (!root || !root.AF_ARRANGE || typeof root.AF_ARRANGE.mount !== 'function') {
      mountEl.innerHTML = '<div class="arr-stage empty-mode"><div class="arr-empty"><b>'
        + T('排列模块未就绪', 'Arrangement module unavailable')
        + '</b></div></div>';
      return;
    }

    inst.arrCtl = root.AF_ARRANGE.mount(mountEl, {
      T,
      fmtErr: (e) => formatError(e, useZh),
      onToast: (text) => {
        const isErr = inst.lastApplyFailed;
        inst.lastApplyFailed = false;
        showToast(text, isErr, false);
      },
      onFetch: async () => {
        if (!devId) {
          throw { code: 'not_found', message: T('未检测到当前连接设备', 'No active remote device') };
        }
        showToast('', false, false);
        const snap = await invoke('get_displays', { id: devId });
        if (active === inst && snap) onSnapshot(snap);
        return snap;
      },
      onApply: async (payload) => {
        if (!devId) {
          inst.lastApplyFailed = true;
          throw { code: 'not_found', message: T('未检测到当前连接设备', 'No active remote device') };
        }
        inst.applying = true;
        inst.lastApplyFailed = false;
        showToast(T('正在应用布局…', 'Applying layout…'), false, true);
        try {
          const snap = await invoke('apply_display_layout', Object.assign({ id: devId }, payload || {}));
          if (active === inst && snap) onSnapshot(snap);
          return snap;
        } catch (err) {
          inst.lastApplyFailed = true;
          throw err;
        } finally {
          inst.applying = false;
        }
      },
      onApplied: (snap) => {
        if (active !== inst) return;
        if (snap) onSnapshot(snap);
        onApplied(snap);
      },
    });
    syncDirty();
  }

  if (root) {
    root.AF_HUD_ARRANGE = { open, close, isBusy, isOpen };
  }
})(typeof window !== 'undefined' ? window : null);
