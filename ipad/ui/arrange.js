// Afar iPad UI Display Arrangement Engine & Wireframe Canvas
// Pure geometry engine matches Mac af_disp_layout_normalize() and iPad af_ipad_layout.c 1:1.
'use strict';

(function (root) {
  const MAX_DISPLAYS = 8;
  const SNAP_ALIGN = 32;
  const MIN_OVERLAP = 80;

  // Half-up division by 2: exact match to C af_half_div2(diff)
  function halfDiv2(diff) {
    return diff >= 0 ? Math.trunc((diff + 1) / 2) : Math.trunc(diff / 2);
  }

  function clamp(v, lo, hi) {
    return v < lo ? lo : v > hi ? hi : v;
  }

  function validateItems(items) {
    if (!Array.isArray(items) || items.length === 0 || items.length > MAX_DISPLAYS) return false;
    for (let i = 0; i < items.length; i++) {
      const it = items[i];
      if (!it || !(it.w > 0) || !(it.h > 0)) return false;
      if (!Number.isFinite(it.x) || !Number.isFinite(it.y) || !Number.isFinite(it.w) || !Number.isFinite(it.h)) {
        return false;
      }
    }
    return true;
  }

  function cloneItems(items) {
    return items.map((d) => ({
      key: String(d.key ?? d.id ?? ''),
      name: String(d.name ?? ''),
      role: String(d.role ?? 'physical'),
      x: Math.round(d.x),
      y: Math.round(d.y),
      w: Math.round(d.w),
      h: Math.round(d.h),
      main: !!d.main,
    }));
  }

  function ensureSingleMain(items) {
    let mainIdx = -1;
    for (let i = 0; i < items.length; i++) {
      if (items[i].main) {
        if (mainIdx < 0) mainIdx = i;
        else items[i].main = false;
      }
    }
    if (mainIdx < 0) {
      mainIdx = 0;
      items[0].main = true;
    }
    return mainIdx;
  }

  function shiftOriginToMain(items, mainIdx) {
    const ox = items[mainIdx].x;
    const oy = items[mainIdx].y;
    for (let i = 0; i < items.length; i++) {
      items[i].x -= ox;
      items[i].y -= oy;
    }
  }

  function rectsOverlap(ax, ay, aw, ah, b) {
    return ax < b.x + b.w && ax + aw > b.x && ay < b.y + b.h && ay + ah > b.y;
  }

  function overlapsAny(x, y, w, h, others) {
    for (let i = 0; i < others.length; i++) {
      if (rectsOverlap(x, y, w, h, others[i])) return true;
    }
    return false;
  }

  function alignAxis(val, refPos, refDim, curDim) {
    const targets = [
      { v: refPos, g: refPos },
      { v: refPos + refDim - curDim, g: refPos + refDim },
      { v: refPos + halfDiv2(refDim - curDim), g: refPos + halfDiv2(refDim) },
    ];
    let bestDiff = SNAP_ALIGN + 1;
    let bestIdx = -1;
    for (let i = 0; i < targets.length; i++) {
      const d = Math.abs(val - targets[i].v);
      if (d <= SNAP_ALIGN && d < bestDiff) {
        bestDiff = d;
        bestIdx = i;
      }
    }
    if (bestIdx >= 0) return { val: targets[bestIdx].v, guide: targets[bestIdx].g };
    return { val, guide: null };
  }

  function preferredSide(cur, ref) {
    const dx2 = (2 * cur.x + cur.w) - (2 * ref.x + ref.w);
    const dy2 = (2 * cur.y + cur.h) - (2 * ref.y + ref.h);
    if (Math.abs(dx2) >= Math.abs(dy2)) return dx2 >= 0 ? 0 : 1; // 0:R, 1:L
    return dy2 >= 0 ? 2 : 3; // 2:B, 3:T
  }

  function snapOneToSet(cur, others) {
    let bestPref = null;
    let bestAny = null;
    for (let i = 0; i < others.length; i++) {
      const ref = others[i];
      const ovY = Math.min(MIN_OVERLAP, cur.h, ref.h);
      const ovX = Math.min(MIN_OVERLAP, cur.w, ref.w);
      const yAl = alignAxis(clamp(cur.y, ref.y - cur.h + ovY, ref.y + ref.h - ovY), ref.y, ref.h, cur.h);
      const xAl = alignAxis(clamp(cur.x, ref.x - cur.w + ovX, ref.x + ref.w - ovX), ref.x, ref.w, cur.w);
      const pref = preferredSide(cur, ref);
      const cands = [
        { side: 0, x: ref.x + ref.w, y: yAl.val, guideX: ref.x + ref.w, guideY: yAl.guide },
        { side: 1, x: ref.x - cur.w, y: yAl.val, guideX: ref.x, guideY: yAl.guide },
        { side: 2, x: xAl.val, y: ref.y + ref.h, guideX: xAl.guide, guideY: ref.y + ref.h },
        { side: 3, x: xAl.val, y: ref.y - cur.h, guideX: xAl.guide, guideY: ref.y },
      ];
      for (let s = 0; s < cands.length; s++) {
        const c = cands[s];
        if (overlapsAny(c.x, c.y, cur.w, cur.h, others)) continue;
        const dx = c.x - cur.x;
        const dy = c.y - cur.y;
        const distSq = dx * dx + dy * dy;
        if (!bestAny || distSq < bestAny.distSq) bestAny = { ...c, distSq };
        if (c.side === pref && (!bestPref || distSq < bestPref.distSq)) bestPref = { ...c, distSq };
      }
    }
    const pick = bestPref || bestAny;
    if (pick) return { x: pick.x, y: pick.y, guideX: pick.guideX, guideY: pick.guideY };
    let maxR = others[0].x + others[0].w;
    for (let i = 1; i < others.length; i++) {
      const r = others[i].x + others[i].w;
      if (r > maxR) maxR = r;
    }
    return { x: maxR, y: 0, guideX: maxR, guideY: null };
  }

  function distToPlaced(item, placed) {
    let minGap = Infinity;
    let minCtr = Infinity;
    const ax0 = item.x, ax1 = item.x + item.w, ay0 = item.y, ay1 = item.y + item.h;
    for (let i = 0; i < placed.length; i++) {
      const b = placed[i];
      const bx0 = b.x, bx1 = b.x + b.w, by0 = b.y, by1 = b.y + b.h;
      const gx = ax1 < bx0 ? bx0 - ax1 : bx1 < ax0 ? ax0 - bx1 : 0;
      const gy = ay1 < by0 ? by0 - ay1 : by1 < ay0 ? ay0 - by1 : 0;
      const gapSq = gx * gx + gy * gy;
      const dx2 = (ax0 + ax1) - (bx0 + bx1);
      const dy2 = (ay0 + ay1) - (by0 + by1);
      const ctrSq = dx2 * dx2 + dy2 * dy2;
      if (gapSq < minGap || (gapSq === minGap && ctrSq < minCtr)) {
        minGap = gapSq;
        minCtr = ctrSq;
      }
    }
    return { gapSq: minGap, ctrSq: minCtr };
  }

  function bfsPack(items, anchorIdx) {
    const used = new Array(items.length).fill(false);
    const placed = [];
    used[anchorIdx] = true;
    placed.push(items[anchorIdx]);
    while (placed.length < items.length) {
      let bestIdx = -1;
      let bestGap = Infinity;
      let bestCtr = Infinity;
      for (let i = 0; i < items.length; i++) {
        if (used[i]) continue;
        const d = distToPlaced(items[i], placed);
        if (bestIdx < 0 || d.gapSq < bestGap || (d.gapSq === bestGap && d.ctrSq < bestCtr)) {
          bestIdx = i;
          bestGap = d.gapSq;
          bestCtr = d.ctrSq;
        }
      }
      const pos = snapOneToSet(items[bestIdx], placed);
      items[bestIdx].x = pos.x;
      items[bestIdx].y = pos.y;
      used[bestIdx] = true;
      placed.push(items[bestIdx]);
    }
  }

  function normalizeLayout(rawItems, anchorKey) {
    if (!validateItems(rawItems)) return null;
    const items = cloneItems(rawItems);
    const mainIdx = ensureSingleMain(items);
    if (items.length === 1) {
      items[0].x = 0;
      items[0].y = 0;
      return items;
    }
    let anchorIdx = mainIdx;
    if (anchorKey) {
      const idx = items.findIndex((d) => d.key === anchorKey);
      if (idx >= 0) anchorIdx = idx;
    }
    bfsPack(items, anchorIdx);
    shiftOriginToMain(items, mainIdx);
    return items;
  }

  function snapLayout(rawItems, dragIdx) {
    if (!validateItems(rawItems) || dragIdx < 0 || dragIdx >= rawItems.length) return null;
    const items = cloneItems(rawItems);
    if (items.length === 1) return { items, guideX: null, guideY: null };
    const others = items.filter((_, i) => i !== dragIdx);
    const pos = snapOneToSet(items[dragIdx], others);
    items[dragIdx].x = pos.x;
    items[dragIdx].y = pos.y;
    return { items, guideX: pos.guideX, guideY: pos.guideY };
  }

  function quickPlaceLayout(rawItems, targetIdx, side) {
    if (!validateItems(rawItems) || targetIdx < 0 || targetIdx >= rawItems.length) return null;
    if (!['left', 'right', 'top', 'bottom'].includes(side)) return null;
    const items = cloneItems(rawItems);
    const mainIdx = ensureSingleMain(items);
    if (items.length === 1) {
      items[0].x = 0;
      items[0].y = 0;
      return items;
    }
    const others = [];
    const mapIdx = [];
    for (let i = 0; i < items.length; i++) {
      if (i !== targetIdx) { others.push(items[i]); mapIdx.push(i); }
    }
    if (others.length > 1) {
      const oa = Math.max(0, others.findIndex((d) => d.main));
      bfsPack(others, oa);
    }
    let minX = others[0].x, minY = others[0].y;
    let maxX = others[0].x + others[0].w, maxY = others[0].y + others[0].h;
    for (let i = 1; i < others.length; i++) {
      minX = Math.min(minX, others[i].x);
      minY = Math.min(minY, others[i].y);
      maxX = Math.max(maxX, others[i].x + others[i].w);
      maxY = Math.max(maxY, others[i].y + others[i].h);
    }
    const t = items[targetIdx];
    if (side === 'left') { t.x = minX - t.w; t.y = halfDiv2(minY + maxY - t.h); }
    else if (side === 'right') { t.x = maxX; t.y = halfDiv2(minY + maxY - t.h); }
    else if (side === 'top') { t.x = halfDiv2(minX + maxX - t.w); t.y = minY - t.h; }
    else { t.x = halfDiv2(minX + maxX - t.w); t.y = maxY; }
    const pos = snapOneToSet(t, others);
    t.x = pos.x;
    t.y = pos.y;
    for (let i = 0; i < others.length; i++) items[mapIdx[i]] = others[i];
    shiftOriginToMain(items, mainIdx);
    return items;
  }

  // ───────── Wireframe Canvas UI Widget (Browser) ─────────
  const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => (
    { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]
  ));

  function roleIconSvg(role) {
    if (role === 'ipad') {
      return '<svg width="18" height="14" viewBox="0 0 18 14" fill="none" stroke="currentColor" stroke-width="1.6"><rect x="1" y="1" width="16" height="12" rx="2.2"/><circle cx="15" cy="7" r=".8" fill="currentColor" stroke="none"/></svg>';
    }
    if (role === 'builtin') {
      return '<svg width="20" height="14" viewBox="0 0 20 14" fill="none" stroke="currentColor" stroke-width="1.6"><rect x="3" y="1.5" width="14" height="9.5" rx="1.4"/><path d="M1 12.5h18" stroke-linecap="round"/></svg>';
    }
    return '<svg width="20" height="15" viewBox="0 0 20 15" fill="none" stroke="currentColor" stroke-width="1.6"><rect x="1.5" y="1" width="17" height="10.5" rx="1.6"/><path d="M7 14h6M10 11.5V14" stroke-linecap="round"/></svg>';
  }

  function mount(mountEl, opts) {
    const T = (opts && opts.T) || ((zh) => zh);
    const onToast = (opts && opts.onToast) || (() => {});
    const onFetch = opts.onFetch;
    const onApply = opts.onApply;
    const onApplied = (opts && opts.onApplied) || (() => {});

    const st = {
      loading: true,
      applying: false,
      error: '',
      mirrored: false,
      orig: [],
      draft: [],
      dirty: false,
      selectedKey: '',
      scale: 0.12,
      offX: 0,
      offY: 0,
      destroyed: false,
      reqSeq: 0,
    };

    function pickSelected(list) {
      if (list.some((d) => d.key === st.selectedKey)) return;
      const ipad = list.find((d) => d.role === 'ipad');
      st.selectedKey = (ipad || list[0] || {}).key || '';
    }

    function applySnapshot(snap) {
      const list = Array.isArray(snap && snap.displays) ? cloneItems(snap.displays) : [];
      st.mirrored = !!(snap && snap.mirrored);
      st.orig = list;
      st.draft = cloneItems(list);
      st.dirty = false;
      st.error = '';
      pickSelected(st.draft);
    }

    async function load() {
      const seq = ++st.reqSeq;
      st.loading = true;
      st.error = '';
      render();
      try {
        const snap = await onFetch();
        if (st.destroyed || seq !== st.reqSeq) return;
        st.loading = false;
        applySnapshot(snap);
      } catch (e) {
        if (st.destroyed || seq !== st.reqSeq) return;
        st.loading = false;
        st.error = opts.fmtErr ? opts.fmtErr(e) : String((e && e.message) || e || '');
      }
      render();
    }

    function computeTransform(sw, sh, list) {
      if (!list.length) return;
      let minX = list[0].x, minY = list[0].y;
      let maxX = list[0].x + list[0].w, maxY = list[0].y + list[0].h;
      for (let i = 1; i < list.length; i++) {
        minX = Math.min(minX, list[i].x);
        minY = Math.min(minY, list[i].y);
        maxX = Math.max(maxX, list[i].x + list[i].w);
        maxY = Math.max(maxY, list[i].y + list[i].h);
      }
      const spanW = Math.max(maxX - minX, 1600);
      const spanH = Math.max(maxY - minY, 1000);
      const sx = (sw - 80) / (spanW + 800);
      const sy = (sh - 72) / (spanH + 640);
      st.scale = Math.max(0.05, Math.min(0.14, sx, sy));
      st.offX = sw / 2 - ((minX + maxX) / 2) * st.scale;
      st.offY = sh / 2 - ((minY + maxY) / 2) * st.scale;
    }

    async function submitPayload(payload, okToast) {
      if (st.applying) return;
      const seq = ++st.reqSeq;
      st.applying = true;
      render();
      try {
        const snap = await onApply(payload);
        if (st.destroyed || seq !== st.reqSeq) return;
        st.applying = false;
        if (snap && Array.isArray(snap.displays)) applySnapshot(snap);
        else {
          st.dirty = false;
          if (payload.unmirror) st.mirrored = false;
          else if (payload.mirror) st.mirrored = true;
        }
        onToast(okToast);
        onApplied(snap);
      } catch (e) {
        if (st.destroyed || seq !== st.reqSeq) return;
        st.applying = false;
        const msgText = opts.fmtErr ? opts.fmtErr(e) : String((e && e.message) || e || '');
        onToast(msgText);
        if (e && e.code === 'bad_request') {
          load();
          return;
        }
      }
      render();
    }

    function commitDraft(nextList) {
      if (!nextList) return;
      st.draft = nextList;
      st.dirty = true;
      pickSelected(st.draft);
      render();
    }

    function bindMenubarDrag(stage, disp, startEv) {
      const ghost = stage.querySelector('[data-mbghost]');
      const sr = stage.getBoundingClientRect();
      let targetKey = disp.key;
      const moveGhost = (ev) => {
        ghost.style.left = (ev.clientX - sr.left - 44) + 'px';
        ghost.style.top = (ev.clientY - sr.top - 9) + 'px';
        ghost.style.display = 'flex';
      };
      moveGhost(startEv);
      const onMove = (ev) => {
        moveGhost(ev);
        targetKey = disp.key;
        stage.querySelectorAll('.disp-tile').forEach((el) => {
          const r = el.getBoundingClientRect();
          const hit = ev.clientX >= r.left && ev.clientX <= r.right && ev.clientY >= r.top && ev.clientY <= r.bottom;
          el.classList.toggle('drop-main-target', hit && el.dataset.dispKey !== disp.key);
          if (hit) targetKey = el.dataset.dispKey;
        });
      };
      const cleanup = () => {
        window.removeEventListener('pointermove', onMove);
        window.removeEventListener('pointerup', onUp);
        window.removeEventListener('pointercancel', onCancel);
        ghost.style.display = 'none';
        stage.querySelectorAll('.disp-tile').forEach((el) => el.classList.remove('drop-main-target'));
      };
      const onCancel = () => { cleanup(); render(); };
      const onUp = () => {
        cleanup();
        if (targetKey && targetKey !== disp.key) {
          st.selectedKey = targetKey;
          const next = cloneItems(st.draft).map((d) => ({ ...d, main: d.key === targetKey }));
          commitDraft(normalizeLayout(next, targetKey));
        } else {
          render();
        }
      };
      window.addEventListener('pointermove', onMove);
      window.addEventListener('pointerup', onUp);
      window.addEventListener('pointercancel', onCancel);
    }

    function bindTileDrag(stage, tile, dispIdx, startEv) {
      const disp = st.draft[dispIdx];
      const gv = stage.querySelector('[data-gv]');
      const gh = stage.querySelector('[data-gh]');
      const coordEl = tile.querySelector('.disp-coord');
      const sx = startEv.clientX, sy = startEv.clientY;
      const ox = disp.x, oy = disp.y;
      let moved = false;
      let lastSnap = { items: cloneItems(st.draft), guideX: null, guideY: null };
      tile.classList.add('dragging');

      const onMove = (ev) => {
        const dxPx = ev.clientX - sx;
        const dyPx = ev.clientY - sy;
        if (!moved && Math.hypot(dxPx, dyPx) < 4) return;
        moved = true;
        const raw = cloneItems(st.draft);
        raw[dispIdx].x = Math.round(ox + dxPx / st.scale);
        raw[dispIdx].y = Math.round(oy + dyPx / st.scale);
        const sn = snapLayout(raw, dispIdx);
        if (!sn) return;
        lastSnap = sn;
        const d = sn.items[dispIdx];
        tile.style.left = (st.offX + d.x * st.scale).toFixed(1) + 'px';
        tile.style.top = (st.offY + d.y * st.scale).toFixed(1) + 'px';
        if (coordEl) coordEl.textContent = `(${d.x}, ${d.y})`;
        if (sn.guideX !== null) {
          gv.style.left = (st.offX + sn.guideX * st.scale).toFixed(1) + 'px';
          gv.style.display = 'block';
        } else { gv.style.display = 'none'; }
        if (sn.guideY !== null) {
          gh.style.top = (st.offY + sn.guideY * st.scale).toFixed(1) + 'px';
          gh.style.display = 'block';
        } else { gh.style.display = 'none'; }
      };

      const cleanup = () => {
        window.removeEventListener('pointermove', onMove);
        window.removeEventListener('pointerup', onUp);
        window.removeEventListener('pointercancel', onCancel);
        tile.classList.remove('dragging');
        gv.style.display = 'none';
        gh.style.display = 'none';
      };
      const onCancel = () => { cleanup(); render(); };
      const onUp = () => {
        cleanup();
        if (!moved) { render(); return; }
        const anchor = lastSnap.items.find((d, i) => i !== dispIdx && d.main)
          || lastSnap.items.find((_, i) => i !== dispIdx);
        commitDraft(normalizeLayout(lastSnap.items, anchor ? anchor.key : null));
      };
      window.addEventListener('pointermove', onMove);
      window.addEventListener('pointerup', onUp);
      window.addEventListener('pointercancel', onCancel);
    }

    function renderTiles(stage, list) {
      const sw = stage.clientWidth || 460;
      const sh = stage.clientHeight || 228;
      if (st.mirrored) {
        const w = Math.min(230, sw - 40), h = 128;
        const tile = document.createElement('div');
        tile.className = 'disp-tile sel';
        tile.style.cssText = `left:${(sw - w) / 2}px;top:${(sh - h) / 2}px;width:${w}px;height:${h}px;cursor:default`;
        tile.innerHTML = `<div class="disp-menubar is-main"><span> ${T('镜像输出', 'Mirrored')}</span><span class="mb-badge">${T(`${list.length} 屏同步`, `${list.length} Synced`)}</span></div>
          <div class="disp-body"><div class="disp-name">${esc(list.map((d) => d.name).join(' ⇄ '))}</div>
          <div class="disp-meta">${T('共享同一画面 · 不可独立排布', 'Mirroring active')}</div></div>`;
        stage.appendChild(tile);
        return;
      }
      computeTransform(sw, sh, list);
      list.forEach((d, idx) => {
        const tile = document.createElement('div');
        tile.className = 'disp-tile' + (d.key === st.selectedKey ? ' sel' : '');
        tile.dataset.dispKey = d.key;
        tile.style.left = (st.offX + d.x * st.scale).toFixed(1) + 'px';
        tile.style.top = (st.offY + d.y * st.scale).toFixed(1) + 'px';
        tile.style.width = Math.max(84, d.w * st.scale).toFixed(1) + 'px';
        tile.style.height = Math.max(60, d.h * st.scale).toFixed(1) + 'px';
        const mbHtml = d.main
          ? `<div class="disp-menubar is-main" data-mbdrag="${esc(d.key)}"><span></span><span class="mb-badge">${T('主屏', 'Main')}</span></div>`
          : `<div class="disp-menubar is-sub"><span>${T('副屏', 'Sub')}</span><span></span></div>`;
        tile.innerHTML = `${mbHtml}<div class="disp-body"><span class="disp-ico">${roleIconSvg(d.role)}</span>
          <div class="disp-name">${esc(d.name)}</div><div class="disp-meta">${d.w}×${d.h}</div>
          <div class="disp-coord">(${d.x}, ${d.y})</div></div>`;
        const mb = tile.querySelector('[data-mbdrag]');
        if (mb) {
          mb.addEventListener('pointerdown', (ev) => {
            if (st.applying) return;
            ev.stopPropagation();
            ev.preventDefault();
            bindMenubarDrag(stage, d, ev);
          });
        }
        tile.addEventListener('pointerdown', (ev) => {
          if (st.applying || ev.target.closest('[data-mbdrag]')) return;
          ev.preventDefault();
          if (st.selectedKey !== d.key) {
            st.selectedKey = d.key;
            stage.querySelectorAll('.disp-tile').forEach((el) => {
              el.classList.toggle('sel', el.dataset.dispKey === d.key);
            });
          }
          bindTileDrag(stage, tile, idx, ev);
        });
        stage.appendChild(tile);
      });
    }

    function render() {
      if (st.destroyed) return;
      if (st.loading) {
        mountEl.innerHTML = `<div class="arr-stage empty-mode"><div class="arr-empty"><span class="spin"></span><p style="margin-top:8px">${T('正在获取显示器列表…', 'Loading displays…')}</p></div></div>`;
        return;
      }
      if (st.error) {
        mountEl.innerHTML = `<div class="arr-stage empty-mode"><div class="arr-empty"><b>${T('未能读取屏幕信息', 'Could Not Load Displays')}</b><p>${esc(st.error)}</p><button class="btn-sec" data-act="retry" style="margin-top:10px">${T('重试', 'Retry')}</button></div></div>`;
        const retry = mountEl.querySelector('[data-act="retry"]');
        if (retry) retry.onclick = load;
        return;
      }
      const list = st.draft;
      const isSingle = list.length < 2;
      const selIdx = list.findIndex((d) => d.key === st.selectedKey);
      const sel = selIdx >= 0 ? list[selIdx] : list[0];

      const canMirror = !isSingle || st.mirrored;
      const modeBarHtml = `<div class="arr-mode-bar">
        <div class="seg arr-mode-seg" role="tablist" aria-label="${T('显示模式', 'Display Mode')}">
          <button data-act="mode-extend" class="${!st.mirrored ? 'on' : ''}" ${st.applying ? 'disabled' : ''}>${T('扩展屏', 'Extend')}</button>
          <button data-act="mode-mirror" class="${st.mirrored ? 'on' : ''}" ${(st.applying || !canMirror) ? 'disabled' : ''}>${T('复制主屏', 'Mirror Main')}</button>
        </div>
        ${!canMirror ? `<span class="arr-mode-hint">${T('仅 1 屏，不可复制', 'Single display')}</span>` : ''}
      </div>`;

      const bannerHtml = st.mirrored ? `<div class="arr-banner"><div>
        <b>${T('当前已设为复制主屏（镜像）', 'Displays Are Currently Mirrored')}</b>
        <span>${T('镜像状态下两块屏画面相同，切换为「扩展屏」后可独立排布位置。', 'Mirroring duplicates screens. Switch to Extend to position displays independently.')}</span>
      </div><button class="btn-ink" data-act="unmirror" ${st.applying ? 'disabled' : ''}>${T('恢复双屏扩展', 'Restore Extended')}</button></div>` : '';

      const stageHtml = isSingle
        ? `<div class="arr-stage empty-mode"><div class="arr-empty"><div class="ico">${T('1 屏', '1 Disp')}</div>
            <b>${T('当前仅有 1 台显示器在线', 'Only 1 Display Online')}</b>
            <p>${T('接入 Mac 实体显示器并连接 iPad 后，即可在此指定主屏与拖动调整相对位置。', 'Connect a physical display and iPad to arrange displays and choose the main screen.')}</p></div></div>`
        : `<div class="arr-stage" data-stage>
            <div class="arr-guide-v" data-gv></div><div class="arr-guide-h" data-gh></div>
            <div class="mb-ghost" data-mbghost> ${T('主屏菜单栏', 'Menu Bar')}</div>
            ${st.dirty ? `<span class="arr-dirty-pill">${T('预览中 · 点「应用布局」生效', 'Preview · Tap Apply to save')}</span>` : ''}
            <div class="arr-hud-tip">${T('拖动屏幕磁吸贴边 · 拖动顶部黑色条可换主屏', 'Drag to snap · Drag black bar to switch main')}</div>
          </div>`;

      const controlsHtml = (!isSingle && !st.mirrored && sel) ? `<div class="arr-controls">
        <div class="arr-sel-info"><b>${esc(sel.name)}</b>
          ${sel.main ? `<span class="pill-m">${T('当前主屏', 'Main')}</span>` : `<span class="pill-s">${T('副屏', 'Sub')}</span>`}
        </div>
        <div class="arr-acts">
          <button class="${sel.main ? 'btn-ghost' : 'btn-ink'}" data-act="set-main" ${(sel.main || st.applying) ? 'disabled' : ''}>${sel.main ? T('已为主显示器', 'Main Display') : T('设为主显示器', 'Set as Main')}</button>
          <div class="dir-grp">
            <button data-dir="left" ${st.applying ? 'disabled' : ''}>${T('← 左', '← L')}</button>
            <button data-dir="right" ${st.applying ? 'disabled' : ''}>${T('右 →', 'R →')}</button>
            <button data-dir="top" ${st.applying ? 'disabled' : ''}>${T('↑ 上', '↑ T')}</button>
            <button data-dir="bottom" ${st.applying ? 'disabled' : ''}>${T('↓ 下', '↓ B')}</button>
          </div>
        </div></div>` : '';

      const footHtml = `<div class="arr-foot">
        <div class="arr-foot-note"><i></i><span>${(isSingle || st.mirrored) ? T('双屏扩展在线后即可调整并自动记住', 'Auto-saved once extended displays are online') : T('已自动记住组合布局 · 确认后防误触生效', 'Auto-saved per display combo · Confirm to apply')}</span></div>
        <div class="arr-foot-btns">
          ${(!isSingle && !st.mirrored) ? `<button class="btn-ghost" data-act="reset" ${(!st.dirty || st.applying) ? 'disabled' : ''}>${T('还原', 'Reset')}</button>` : ''}
          ${(!isSingle && !st.mirrored) ? `<button class="btn-ink" data-act="apply" ${(!st.dirty || st.applying) ? 'disabled' : ''}>${st.applying ? T('应用中…', 'Applying…') : T('应用布局', 'Apply Layout')}</button>` : ''}
        </div></div>`;

      mountEl.innerHTML = `<div class="arr-wrap compact">${modeBarHtml}${bannerHtml}${stageHtml}${controlsHtml}${footHtml}</div>`;

      const q = (s) => mountEl.querySelector(s);
      if (q('[data-act="mode-extend"]')) {
        q('[data-act="mode-extend"]').onclick = () => {
          if (!st.mirrored || st.applying) return;
          submitPayload(
            { unmirror: true },
            T('已恢复双屏扩展', 'Extended displays restored')
          );
        };
      }
      if (q('[data-act="mode-mirror"]')) {
        q('[data-act="mode-mirror"]').onclick = () => {
          if (st.mirrored || isSingle || st.applying) return;
          submitPayload(
            { mirror: true },
            T('已切换为复制主屏', 'Switched to Mirror Main')
          );
        };
      }
      if (q('[data-act="unmirror"]')) {
        q('[data-act="unmirror"]').onclick = () => submitPayload(
          { unmirror: true },
          T('已恢复双屏扩展并存', 'Extended dual display restored')
        );
      }
      if (q('[data-act="set-main"]')) {
        q('[data-act="set-main"]').onclick = () => {
          const next = cloneItems(st.draft).map((d) => ({ ...d, main: d.key === st.selectedKey }));
          commitDraft(normalizeLayout(next, st.selectedKey));
        };
      }
      mountEl.querySelectorAll('[data-dir]').forEach((btn) => {
        btn.onclick = () => {
          const idx = st.draft.findIndex((d) => d.key === st.selectedKey);
          if (idx >= 0) commitDraft(quickPlaceLayout(st.draft, idx, btn.dataset.dir));
        };
      });
      if (q('[data-act="reset"]')) {
        q('[data-act="reset"]').onclick = () => {
          st.draft = cloneItems(st.orig);
          st.dirty = false;
          pickSelected(st.draft);
          render();
        };
      }
      if (q('[data-act="apply"]')) {
        q('[data-act="apply"]').onclick = () => {
          const norm = normalizeLayout(st.draft, null);
          if (!norm) return;
          const mainD = norm.find((d) => d.main) || norm[0];
          submitPayload({
            unmirror: false,
            main_key: mainD.key,
            items: norm.map((d) => ({ key: d.key, x: d.x, y: d.y, main: !!d.main })),
          }, T('布局已应用并自动记住', 'Layout applied and saved'));
        };
      }
      const stage = q('[data-stage]');
      if (stage && !isSingle) renderTiles(stage, list);
    }

    load();
    return {
      destroy() { st.destroyed = true; st.reqSeq++; },
      reload: load,
    };
  }

  const api = {
    SNAP_ALIGN,
    MIN_OVERLAP,
    halfDiv2,
    normalizeLayout,
    snapLayout,
    quickPlaceLayout,
    mount,
  };

  if (typeof module !== 'undefined' && module.exports) module.exports = api;
  if (root) root.AF_ARRANGE = api;
})(typeof window !== 'undefined' ? window : null);
