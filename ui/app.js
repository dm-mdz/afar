// Afar iPad App 界面逻辑（布局按界面稿 v2，2026-11-11 起线稿风）：首次引导 → 主页卡片；卡片右上角 ··· 是这台 Mac 的设置。
'use strict';

const { isZh, T, toggleLang, trErr, trNote, trDetail, trScale, trStageMsg, trDisplaySummary } = window.AF_I18N;
const $app = document.getElementById('app');
const $layer = document.getElementById('layer');
const $toast = document.getElementById('toast');

function invoke(cmd, args) {
  const t = window.__TAURI__;
  if (!t || !t.core) return Promise.reject({ code: 'no_tauri', message: T('请在 App 里打开', 'Please open inside the Afar app') });
  return t.core.invoke(cmd, Object.assign({ use_zh: isZh() }, args || {}));
}
const msg = (e) => trErr(e);
const esc = (s) => String(s ?? '').replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
// ───────── 电脑外形 ─────────
// 和 App 图标同一个造型（圆角外框 + 内屏 + 右下角小圆点），加上往右上 45° 退的厚度，线稿画成立体的（2026-11-11 定稿）。
// 内屏颜色表示状态：on = 正在连接或显示到这台 iPad（黄），off = 离线（灰），其它白。
const PC = { W: 560, H: 320, R: 104, D: 400, ANG: Math.PI / 4, K: 0.45, SW: 15 };
function pcProfile(w, h, r, n = 12) {
  const p = [], nr = [];
  for (const [cx, cy, a0] of [[w / 2 - r, h / 2 - r, 0], [-w / 2 + r, h / 2 - r, 90], [-w / 2 + r, -h / 2 + r, 180], [w / 2 - r, -h / 2 + r, 270]]) {
    for (let i = 0; i <= n; i++) {
      const t = ((a0 + 90 * i / n) * Math.PI) / 180;
      p.push([cx + r * Math.cos(t), cy + r * Math.sin(t)]);
      nr.push([Math.cos(t), Math.sin(t)]);
    }
  }
  return [p, nr];
}
const [PC_PTS, PC_NOR] = pcProfile(PC.W, PC.H, PC.R);
const [PC_SCR] = pcProfile(PC.W * 0.83, PC.H * 0.76, PC.R * 0.66);
function pcHull(P) {
  P = P.slice().sort((a, b) => a[0] - b[0] || a[1] - b[1]);
  const cr = (o, a, b) => (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0]);
  const lo = [], up = [];
  for (const p of P) { while (lo.length >= 2 && cr(lo[lo.length - 2], lo[lo.length - 1], p) <= 0) lo.pop(); lo.push(p); }
  for (const p of P.reverse()) { while (up.length >= 2 && cr(up[up.length - 2], up[up.length - 1], p) <= 0) up.pop(); up.push(p); }
  return lo.slice(0, -1).concat(up.slice(0, -1));
}
const pcPath = (L) => 'M' + L.map((p) => p[0].toFixed(1) + ',' + p[1].toFixed(1)).join(' L') + ' Z';
let pcClip = 0;
// k：厚度展开程度（0 = 平面正面，PC.K = 定稿）；fill：屏幕上色进度 0..1；dot：圆点大小 0..1；screen：屏幕颜色
function pcInner({ k = PC.K, fill = 1, dot = 1, screen = '', color: forced } = {}) {
  const dx = PC.D * k * Math.cos(PC.ANG), dy = -PC.D * k * Math.sin(PC.ANG);
  const cx = -dx / 2, cy = -dy / 2; // 整体居中
  const f = PC_PTS.map(([x, y]) => [x + cx, -y + cy]);
  const b = PC_PTS.map(([x, y]) => [x + dx + cx, -y + dy + cy]);
  let g = '';
  if (k > 0.002) {
    // 侧面分条着色：朝上的白、朝右的浅灰
    for (let i = 0; i < PC_PTS.length; i++) {
      const j = (i + 1) % PC_PTS.length;
      const mx = (PC_NOR[i][0] + PC_NOR[j][0]) / 2, my = (PC_NOR[i][1] + PC_NOR[j][1]) / 2;
      if (mx * Math.cos(PC.ANG) + my * Math.sin(PC.ANG) <= 0) continue;
      const t = Math.max(0, Math.min(1, (mx - my + 0.2) / 1.2));
      const v = Math.round(255 - (255 - 0xea) * t);
      const c = `rgb(${v},${v},${v - 4})`;
      g += `<path d="${pcPath([f[i], f[j], b[j], b[i]])}" fill="${c}" stroke="${c}" stroke-width="1.5"/>`;
    }
    g += `<path d="${pcPath(pcHull(f.concat(b)))}" fill="none" stroke-width="${PC.SW}"/>`;
  }
  const sc = PC_SCR.map(([x, y]) => [x + cx, -y + cy]);
  const xs = sc.map((p) => p[0]), x0 = Math.min(...xs), x1 = Math.max(...xs);
  const color = forced || (screen === 'on' ? '#ffe45c' : screen === 'off' ? '#ecebe6' : '#fff');
  const id = 'pcs' + (++pcClip);
  g += `<path d="${pcPath(f)}" fill="#fff" stroke-width="${PC.SW}"/>`;
  if (fill > 0 && color !== '#fff') {
    g += `<clipPath id="${id}"><path d="${pcPath(sc)}"/></clipPath><rect x="${x0}" y="-400" width="${((x1 - x0) * fill).toFixed(1)}" height="800" fill="${color}" clip-path="url(#${id})"/>`;
  }
  g += `<path d="${pcPath(sc)}" fill="none" stroke-width="${(PC.SW * 0.62).toFixed(1)}"/>`;
  if (dot > 0) g += `<circle cx="${(PC.W * 0.3 + cx).toFixed(1)}" cy="${(PC.H * 0.24 + cy).toFixed(1)}" r="${(PC.SW * 0.95 * dot).toFixed(1)}" fill="#111" stroke="none"/>`;
  return g;
}
// 定稿外形的大小（展开到 PC.K 时）：动画和静态图共用一个画框，动画过程中图不会跳
const PC_VB = (() => {
  const w = PC.W + PC.D * PC.K * Math.cos(PC.ANG) + PC.SW * 2, h = PC.H + PC.D * PC.K * Math.sin(PC.ANG) + PC.SW * 2;
  return `${(-w / 2).toFixed(0)} ${(-h / 2).toFixed(0)} ${w.toFixed(0)} ${h.toFixed(0)}`;
})();
const pcSvg = (cls, inner) => `<svg class="${cls || ''}" viewBox="${PC_VB}" fill="none" stroke="#111" stroke-linejoin="round" aria-hidden="true">${inner}</svg>`;
// 三种状态的静态图只算一次（主页每 5 秒重画）
const PC_ART = {};
const art = (cls, screen) => pcSvg(cls, (PC_ART[screen || ''] ||= pcInner({ screen: screen || '' }))).replace('<svg ', `<svg data-screen="${screen || ''}" `);

// 欢迎页动画："利落"节奏（2026-11-11 样片定稿）：正面淡入放大 → 停一下 → 厚度展开带一点回弹 → 屏幕从左往右刷黄 → 圆点弹出。
// 弹簧用苹果的 duration + bounce 模型（WWDC23 Animate with springs）。系统设了"减弱动态效果"时直接显示最终样子。
function pcSpring(d, bounce) {
  const w = (2 * Math.PI) / d, z = 1 - bounce, wd = w * Math.sqrt(1 - z * z);
  return (t) => (t <= 0 ? 0 : 1 - Math.exp(-z * w * t) * (Math.cos(wd * t) + ((z * w) / wd) * Math.sin(wd * t)));
}
const PC_ANIM = {
  len: 1.8,
  face: [0, pcSpring(0.5, 0.1)],
  depth: [0.5, pcSpring(0.6, 0.15)],
  fill: [1.0, (u) => 1 - Math.pow(1 - Math.min(1, u / 0.3), 3)],
  dot: [1.25, pcSpring(0.4, 0.35)],
};
const reduceMotion = () => !!(window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches);
const clamp01 = (x) => Math.max(0, Math.min(1, x));
// logo 一段第 t 秒的画面（g 元素内容）
function pcLogoFrame(t) {
  const v = (seg) => seg[1](t - seg[0]);
  const a = v(PC_ANIM.face);
  return `<g transform="scale(${(0.85 + 0.15 * a).toFixed(3)})" opacity="${clamp01(a * 1.6).toFixed(3)}">${pcInner({
    k: PC.K * v(PC_ANIM.depth), fill: clamp01(v(PC_ANIM.fill)), dot: Math.max(0, v(PC_ANIM.dot)), screen: 'on',
  })}</g>`;
}
// 欢迎页：原地播 logo 一段
function pcAnimate(el) {
  if (!el) return;
  if (reduceMotion()) { el.innerHTML = pcInner({ screen: 'on' }); return; }
  const t0 = performance.now();
  const step = (now) => {
    if (!el.isConnected) return; // 已经离开欢迎页
    const t = (now - t0) / 1000;
    if (t >= PC_ANIM.len) { el.innerHTML = pcInner({ screen: 'on' }); return; }
    el.innerHTML = pcLogoFrame(t);
    requestAnimationFrame(step);
  };
  el.innerHTML = '';
  requestAnimationFrame(step);
}

// ───────── 进入主页的动效 ─────────
// 打开 App（冷启动、已有设备）：白屏中央播 logo 一段 → 停一拍 → 这台大电脑缩小飞进主页上"主角"卡片（正在显示到这台 iPad 的，
// 没有就第一张）的位置，落位带一点回弹，途中屏幕颜色换成它真实的状态色；落位同时白底渐隐，标题落下，其它卡片依次从下方弹进来，
// 每张卡片里的电脑从平面转成立体。从引导页回到主页只播后半段（卡片进场）。
const ENTER = { hold: 0.15, fly: pcSpring(0.6, 0.12), flyLen: 0.75, stagger: 0.07, grow: pcSpring(0.55, 0.15) };
const lerp = (a, b, p) => a + (b - a) * p;
function mixColor(a, b, p) {
  const h = (c) => [1, 3, 5].map((i) => parseInt(c.slice(i, i + 2), 16));
  const x = h(a), y = h(b);
  return '#' + x.map((v, i) => Math.round(lerp(v, y[i], clamp01(p))).toString(16).padStart(2, '0')).join('');
}
// 卡片里的电脑：从平面转成立体（delay 秒后开始）
function growArt(el, screen, delay) {
  const t0 = performance.now();
  el.innerHTML = pcInner({ k: 0, screen });
  const step = (now) => {
    if (!el.isConnected) return;
    const t = (now - t0) / 1000 - delay;
    if (t > 1.2) { el.innerHTML = PC_ART[screen] || pcInner({ screen }); return; }
    if (t > 0) el.innerHTML = pcInner({ k: PC.K * ENTER.grow(t), screen });
    requestAnimationFrame(step);
  };
  requestAnimationFrame(step);
}
// 卡片依次进场（hero = 由飞过来的大电脑落位的那张，不在这里画它的电脑）。返回总时长（秒）
function enterCards(hero, base) {
  const cards = [...$app.querySelectorAll('.dev, .add')];
  let i = 0;
  if (hero) { hero.style.setProperty('--d', '0s'); hero.classList.add('enter'); }
  for (const el of cards) {
    if (el === hero) continue;
    const d = base + ENTER.stagger * i++;
    el.style.setProperty('--d', d + 's');
    el.classList.add('enter');
    const a = el.querySelector('svg.art');
    if (a) growArt(a, a.dataset.screen || '', d + 0.08);
  }
  const top = $app.querySelector('.home-top');
  if (top) { top.style.setProperty('--d', Math.max(0, base - 0.05) + 's'); top.classList.add('enter'); }
  return base + ENTER.stagger * i + 0.6;
}
// 开屏：App 一打开就播（index.html 里有一模一样的第一帧，WebView 一出来就有画面），卡片同时在后台加载；
// logo 播完、卡片也到了，就飞进主角卡片（v0.4.3 测试反馈：以前先等卡片加载完才开始播，前面有一段纯白，显得慢）。
// 返回控制器：go(有卡片) 在卡片画好后调用；没有卡片（第一次用）就淡出，交给欢迎页。
const SPLASH_SKIP = 0.35; // 第一帧就是完整的正面（静态那一帧），动画从正面已经出来的这一刻接着播
function startSplash() {
  const sp = document.getElementById('splash');
  if (!sp) return null;
  const fly = sp.querySelector('svg');
  const vb = PC_VB.split(' ').map(Number);
  const calcFrom = () => {
    const vw = window.innerWidth || document.documentElement.clientWidth || 0;
    const vh = window.innerHeight || document.documentElement.clientHeight || 0;
    if (vw <= 0 || vh <= 0) return null;
    const big = Math.min(300, vw * 0.5);
    return { x: (vw - big) / 2, y: (vh - big * (vb[3] / vb[2])) / 2, w: big };
  };
  let from = calcFrom();
  const place = (r) => { fly.style.left = r.x + 'px'; fly.style.top = r.y + 'px'; fly.style.width = r.w + 'px'; };
  if (from) { fly.style.transform = 'none'; place(from); }
  const ctl = { ready: false, home: false, readyAt: 0, done: false };
  let heroId = null, endColor = '#ffffff', cardsStarted = false, flyStart = 0, fadeStart = 0;
  const heroEl = () => heroId && $app.querySelector(`.dev[data-id="${CSS.escape(heroId)}"]`);
  const finish = () => {
    if (ctl.done) return;
    ctl.done = true;
    sp.remove();
    const h = heroEl();
    if (h) { h.classList.remove('hero-wait', 'enter'); h.classList.add('hero-land'); }
  };
  // 兜底：白底挡着点击，无论如何十几秒后都要拿掉（卡片一直加载不出来时也一样）
  setTimeout(finish, 15000);
  const t0 = performance.now() - SPLASH_SKIP * 1000;
  const step = (now) => {
    if (ctl.done) return;
    const t = (now - t0) / 1000;
    if (!flyStart) {
      const cur = calcFrom();
      if (cur) { from = cur; fly.style.transform = 'none'; place(from); }
    }
    if (!ctl.ready || t < PC_ANIM.len + ENTER.hold) {
      fly.innerHTML = pcLogoFrame(Math.min(t, PC_ANIM.len));
      requestAnimationFrame(step);
      return;
    }
    if (!ctl.home) { // 没有卡片（第一次用）：淡出，交给欢迎页
      if (!fadeStart) fadeStart = now; // 从 logo 播完那一刻开始淡出（卡片往往早就到了）
      const u = (now - fadeStart) / 1000;
      sp.style.opacity = String(1 - clamp01(u / 0.3));
      if (u >= 0.3) { finish(); return; }
      requestAnimationFrame(step);
      return;
    }
    if (!flyStart) {
      flyStart = now;
      if (!from) from = calcFrom() || { x: 0, y: 0, w: 200 };
    }
    const u = (now - flyStart) / 1000;
    const p = ENTER.fly(u);
    const h = heroEl();
    const art = h && h.querySelector('svg.art');
    if (!art) { finish(); return; }
    if (!h.classList.contains('hero-wait')) h.classList.add('hero-wait'); // 重画过：重新藏起它自己的电脑
    const tr = art.getBoundingClientRect();
    place({ x: lerp(from.x, tr.left, p), y: lerp(from.y, tr.top, p), w: lerp(from.w, tr.width, p) });
    fly.innerHTML = pcInner({ screen: 'on', color: mixColor('#ffe45c', endColor, u / 0.4) });
    sp.style.background = `rgba(255,255,255,${(1 - clamp01(u / 0.35)).toFixed(3)})`;
    if (!cardsStarted) { cardsStarted = true; enterCards(h, 0.12); }
    if (u >= ENTER.flyLen) { finish(); return; }
    requestAnimationFrame(step);
  };
  requestAnimationFrame(step);
  // 卡片画好了：home = 有卡片（飞进去），没有就淡出
  ctl.go = (home) => {
    if (ctl.done) return; // 兜底已经把白底拿掉了（卡片十几秒才到）：别再藏主角卡片的电脑
    ctl.home = !!home;
    ctl.readyAt = performance.now();
    if (home) {
      const hero = $app.querySelector('.dev.on') || $app.querySelector('.dev');
      if (!hero) { ctl.home = false; } else {
        heroId = hero.dataset.id;
        hero.classList.add('hero-wait');
        const screen = (hero.querySelector('svg.art') || {}).dataset?.screen || '';
        endColor = screen === 'on' ? '#ffe45c' : screen === 'off' ? '#ecebe6' : '#ffffff';
      }
    }
    ctl.ready = true;
  };
  ctl.finish = finish;
  return ctl;
}
// 从引导页回到主页：只播卡片进场
function enterHome() {
  if (reduceMotion() || S.view !== 'home') return;
  enterCards(null, 0.05);
}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
// 版本号 a >= b（"0.4.2" 这种格式；读不出来按旧版）
function verAtLeast(a, b) {
  const p = (v) => String(v || '').split('.').map((n) => parseInt(n, 10) || 0);
  const x = p(a), y = p(b);
  for (let i = 0; i < 3; i++) { if ((x[i] || 0) !== (y[i] || 0)) return (x[i] || 0) > (y[i] || 0); }
  return true;
}

let toastTimer;
function toast(text, ms) {
  $toast.textContent = text;
  $toast.classList.add('on');
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => $toast.classList.remove('on'), ms || 2600);
}

// ───────── 数据 ─────────
const S = {
  view: 'loading', // loading | home | flow
  consoleVisible: true,
  directActive: false, // 日常直连串流拉起或运行期间暂停 5s 轮询
  reordering: false, // 长按拖拽排序期间暂停 5s 重画
  persistingOrder: false, // 排序落盘期间暂停 5s 自动刷新，避免旧顺序回闪
  cards: [],
  busy: {}, // id -> 文案（操作进行中，卡片显示"连接中"样式）
  unlocking: {}, // id -> 截止时间（解锁后等 Mac 开机）
  flow: null,
  prev: {}, // id -> 上次看到的状态（随航断开后提示把键盘连回 iPad）
  lost: {}, // id -> true：刚才显示在这台 iPad 上、现在断了（卡片写"已断开，点一下连回"）
  kbBackAt: {}, // id -> 上次提示"连回 iPad"的时间（防重复）
  caps: { platform: 'ipad', is_desktop: false, sidecar: true, bt_kbd: true, has_battery: true, escape_hotkey: '', self_id: '' },
};

const isSelfTarget = (x) => !!(x && (x.is_self === true || (S.caps.self_id && x.fingerprint === S.caps.self_id)));
const hostSupportsSidecar = (c) => !(c && (c.host_os === 'windows' || c.host_os === 'linux' || (c.capabilities && c.capabilities.sidecar === false)));
const supportsDirect = (c) => !!(c && c.capabilities && c.capabilities.direct === true);
const supportsSidecar = (c) => S.caps.sidecar && hostSupportsSidecar(c);
const supportsVirtualDisplay = (c) => (
  c && c.capabilities && typeof c.capabilities.virtual_display === 'boolean'
    ? c.capabilities.virtual_display
    : hostSupportsSidecar(c)
);
const supportsNativeTouch = (c) => Boolean(c && c.capabilities && c.capabilities.native_touch);
const supportsBtKeyboard = (c) => S.caps.bt_kbd && supportsSidecar(c) && !(c && c.capabilities && c.capabilities.bt_keyboard === false);
const supportsHevc444 = (c) => (S.caps.hevc_444 !== false && S.caps.codec444 !== false) && !(c && c.capabilities && c.capabilities.hevc_444 === false);
const supportsPassword = (c) => !(c && c.host_os === 'windows');
const isMacHost = (c) => !!(c && c.host_os === 'macos');
const cardMode = (c) => (supportsSidecar(c) ? (c && c.mode === 'prodraw' ? 'prodraw' : 'daily') : 'daily');

function advSummaryText(c) {
  const canSc = supportsSidecar(c);
  const canBt = supportsBtKeyboard(c);
  const can444 = supportsHevc444(c);
  const showProDrawOpts = cardMode(c) !== 'daily' && canSc;
  const hasScales = Array.isArray(c.scales) && c.scales.length > 0;
  let n = 3; // 设备名称 + 重新配对 + 重启
  if (hasScales) n += 1;
  if (can444 && !showProDrawOpts) n += 1;
  if (c.version && canBt && showProDrawOpts) n += 1;
  if (recoveryText(c)) n += 1;
  if (supportsPassword(c)) n += 1;
  return hasScales
    ? T(`名称、显示大小、重配对与重启等 ${n} 项`, `Name, display scale, re-pair, restart & more (${n})`)
    : T(`名称、重配对与重启等 ${n} 项`, `Name, re-pair, restart & more (${n})`);
}

function syncSheetModeUI(id) {
  const sheet = $layer.querySelector('.sheet');
  const sid = sheet && sheet.dataset ? sheet.dataset.id : null;
  if (!sid || (id && sid !== id)) return;
  const sc = cardOf(sid);
  if (!sc) return;
  const mode = cardMode(sc);
  const allowSc = supportsSidecar(sc);
  const allowBt = supportsBtKeyboard(sc);
  const allow444 = supportsHevc444(sc);
  $layer.querySelectorAll('#sheetModeSeg [data-mode]').forEach((b) => {
    b.classList.toggle('on', b.dataset.mode === mode);
  });
  const row444 = $layer.querySelector('#row444');
  if (row444) row444.classList.toggle('hidden', !allow444 || (mode !== 'daily' && allowSc));
  const grpBt = $layer.querySelector('#grpBt');
  if (grpBt) grpBt.classList.toggle('hidden', mode === 'daily' || !allowBt);
  const grpBtErr = $layer.querySelector('#grpBtErr');
  if (grpBtErr) grpBtErr.classList.toggle('hidden', mode === 'daily' || !allowBt);
  const advSub = $layer.querySelector('#advSub');
  if (advSub) advSub.textContent = advSummaryText(sc);
}

async function setCardMode(id, nextMode) {
  const c = cardOf(id);
  if (!c || !supportsSidecar(c)) return;
  const mode = nextMode === 'prodraw' ? 'prodraw' : 'daily';
  const prev = cardMode(c);
  c.mode = mode;
  syncSheetModeUI(id);
  if (mode !== prev) {
    try {
      const r = await invoke('set_mac_mode', { id, mode });
      const saved = r && (r.mode === 'daily' || r.mode === 'prodraw') ? r.mode : mode;
      const cur = cardOf(id);
      if (cur) cur.mode = saved;
      c.mode = saved;
    } catch (e) {
      c.mode = prev;
      const cur = cardOf(id);
      if (cur) cur.mode = prev;
      toast(msg(e));
    }
    syncSheetModeUI(id);
  }
  const cur = cardOf(id) || c;
  if (S.view === 'home' && cur.state === 'showing' && cur.showing_me && !S.busy[cur.id]) {
    if (cardMode(cur) === 'daily' && cur.active_mode !== 'direct' && supportsDirect(cur)) {
      if ($layer.innerHTML) $layer.innerHTML = '';
      return startDirect(cur, true);
    }
  }
  if (S.view === 'home') renderHome();
}

let refreshing = false;
let refreshSeq = 0;
async function refresh() {
  if (refreshing || S.reordering || S.persistingOrder) return; // 上一次还没回来、正在拖拽排序或落盘中，不叠加
  refreshing = true;
  const seq = ++refreshSeq;
  try {
    const cards = await invoke('cards');
    if (seq === refreshSeq && !S.reordering && !S.persistingOrder) S.cards = cards;
  } catch (e) {
    toast(msg(e));
  } finally {
    refreshing = false;
  }
  if (S.reordering || S.persistingOrder) return;
  for (const c of S.cards) {
    if (S.unlocking[c.id] && (c.state !== 'offline' && c.state !== 'unlock' || Date.now() > S.unlocking[c.id])) {
      delete S.unlocking[c.id];
    }
    // 从随航侧边栏断开、回到 App 时：提醒把键盘连回 iPad
    track(c);
  }
  if (S.view === 'home') renderHome();
}

// 随航从"正在显示"变回"在线"、Mac 刚松开键盘：提示连回 iPad（随航期间 App 在后台，回到前台的第一次刷新就能看到）
function track(c) {
  if (S.prev[c.id] === 'showing' && c.state !== 'showing') keyboardBack(c);
  if (c.state === 'showing' && c.showing_me) S.lost[c.id] = 'mine';
  else if (c.state === 'online' && S.lost[c.id] === 'mine') S.lost[c.id] = true;
  else if (c.state !== 'online') delete S.lost[c.id];
  S.prev[c.id] = c.state;
}

async function refreshOne(id) {
  refreshSeq++; // 单张刷新更新，作废正在进行的整页刷新结果
  try {
    const c = await invoke('card', { id });
    const i = S.cards.findIndex((x) => x.id === id);
    if (i >= 0) S.cards[i] = c;
    track(c);
  } catch (_) { /* 已删除 */ }
  if (S.view === 'home') renderHome();
}

// ───────── 主页 ─────────
function pillOf(st) {
  return ({
    online: ['p-green', T('在线', 'Online')],
    probing: ['p-blue', T('检测中', 'Checking')],
    connecting: ['p-blue', T('连接中', 'Connecting')],
    showing: ['p-blue', T('正在显示', 'Showing')],
    unlock: ['p-orange', T('等待解锁', 'Locked')],
    attention: ['p-red', T('需处理', 'Attention')],
    offline: ['p-gray', T('离线', 'Offline')],
  })[st] || ['p-gray', T('离线', 'Offline')];
}

function pillHtml(c) {
  if (S.busy[c.id]) return `<span class="pill p-blue"><span class="spin"></span>${esc(S.busy[c.id])}</span>`;
  if (S.unlocking[c.id]) return `<span class="pill p-blue"><span class="spin"></span>${c.state === 'unlock' ? T('确认中', 'Checking') : T('正在开机', 'Booting')}</span>`;
  // 远程解锁后停在登录窗口：不是故障，是等人登录
  const [cls, text] = c.state === 'attention' && c.reason === 'needs_login' ? ['p-orange', T('等待登录', 'Sign In')]
    : elsewhere(c) ? ['p-gray', T('显示在别处', 'Elsewhere')] : pillOf(c.state);
  const dot = (c.state === 'connecting' || c.state === 'probing') ? '<span class="spin"></span>' : '<i></i>';
  return `<span class="pill ${cls}">${dot}${text}</span>`;
}

// Mac 正显示到另一台 iPad（确定）。还有一种"不确定"：这台 iPad 还没从 App 连过，Mac 不知道它在随航里叫什么
const elsewhere = (c) => c.state === 'showing' && !c.showing_me && c.showing_other;
const unsure = (c) => c.state === 'showing' && !c.showing_me && !c.showing_other;

// 卡片上直接写一行"怎么回事 / 点了会怎样"（iPad 上没有悬停提示，不写就看不到）
function whyText(c) {
  if (S.busy[c.id] || S.unlocking[c.id]) return '';
  if (elsewhere(c) || unsure(c)) return T(`在"${c.showing || '另一台设备'}"上`, `On "${c.showing || 'another device'}"`);
  if (c.state === 'online' && S.lost[c.id] === true) return T('已断开，点一下连回', 'Disconnected — tap to reconnect');
  if (c.state === 'unlock') return T('点一下远程处理', 'Tap to unlock remotely');
  if (c.state === 'offline') return T('关机、断网或不在同一网络', 'Off, offline, or different Wi-Fi');
  if (c.state !== 'attention') return '';
  return {
    no_password: T('点一下设置登录密码', 'Tap to set login password'),
    unpaired: T('需要重新配对', 'Needs re-pairing'),
    needs_login: T('请在电脑上登录一次', 'Sign in on your PC once'),
    agent_down: T('Afar 没响应，点一下处理', 'Afar not responding — tap to fix'),
    not_ready: T('这次请在电脑上解锁', 'Unlock on your PC this time'),
  }[c.reason] || trDetail(c.detail) || '';
}

// 卡片右上角这么大一块归 ···（按钮 32px 贴边 6px，点击区往左下再扩 14px，见 style.css .more::after）
const MORE_ZONE = 56;
const DRAG_HOLD_MS = 350;
const DRAG_CANCEL_PX = 10;
let dragSuppressClickUntil = 0;

function applyLocalCardOrder(ids) {
  const byId = new Map(S.cards.map((c) => [c.id, c]));
  const seen = new Set();
  const next = [];
  for (const id of ids) {
    if (byId.has(id) && !seen.has(id)) {
      next.push(byId.get(id));
      seen.add(id);
    }
  }
  for (const c of S.cards) {
    if (!seen.has(c.id)) next.push(c);
  }
  S.cards = next;
}

let persistOrderSeq = 0;
async function persistCardOrder(ids) {
  refreshSeq++;
  const seq = ++persistOrderSeq;
  S.persistingOrder = true;
  let failed = false;
  try {
    await invoke('reorderCards', { ids });
  } catch (e) {
    failed = true;
    toast(msg(e));
  } finally {
    if (seq === persistOrderSeq) S.persistingOrder = false;
  }
  if (failed) refresh();
}

function bindCardReorder(cardsEl) {
  if (!cardsEl || S.cards.length < 2) return;
  cardsEl.addEventListener('pointerdown', (ev) => {
    if (S.reordering || $layer.innerHTML || ev.isPrimary === false) return;
    if (ev.pointerType === 'mouse' && ev.button !== 0) return;
    const card = ev.target && ev.target.closest ? ev.target.closest('.dev') : null;
    if (!card || ev.target.closest('.more, [data-disc], .go')) return;
    const initRect = card.getBoundingClientRect();
    if (ev.clientX >= initRect.right - MORE_ZONE && ev.clientY <= initRect.top + MORE_ZONE) return;

    const pointerId = ev.pointerId;
    const startX = ev.clientX;
    const startY = ev.clientY;
    let lastX = startX;
    let lastY = startY;
    let active = false;
    let ended = false;
    let slotEl = null;
    let startIdx = -1;
    let curIdx = -1;
    let startRect = null;
    let slotCenters = [];

    const onTouchMove = (te) => { if (active) te.preventDefault(); };

    const detachListeners = () => {
      window.removeEventListener('pointermove', onMove, true);
      window.removeEventListener('pointerup', onUp, true);
      window.removeEventListener('pointercancel', onCancel, true);
      window.removeEventListener('touchmove', onTouchMove, { capture: true, passive: false });
    };

    const moveSlotTo = (targetIdx) => {
      const items = [...cardsEl.querySelectorAll('.dev:not(.dragging), .dev-slot')];
      if (targetIdx < 0 || targetIdx >= items.length || targetIdx === curIdx) return;
      const siblings = [...cardsEl.querySelectorAll('.dev:not(.dragging)')];
      const first = new Map(siblings.map((s) => [s, s.getBoundingClientRect()]));
      for (const s of siblings) { s.style.transition = 'none'; s.style.transform = 'none'; }
      if (targetIdx < curIdx) cardsEl.insertBefore(slotEl, items[targetIdx]);
      else cardsEl.insertBefore(slotEl, items[targetIdx].nextSibling);
      for (const s of siblings) {
        const f = first.get(s);
        const l = s.getBoundingClientRect();
        const sdx = f.left - l.left;
        const sdy = f.top - l.top;
        if (Math.abs(sdx) > 0.5 || Math.abs(sdy) > 0.5) {
          s.style.transform = `translate3d(${sdx}px, ${sdy}px, 0)`;
          void s.offsetWidth;
          s.style.transition = 'transform .22s cubic-bezier(.2, .9, .3, 1)';
          s.style.transform = '';
        } else {
          s.style.transition = '';
          s.style.transform = '';
        }
      }
      curIdx = targetIdx;
    };

    const beginDrag = () => {
      if (ended || !card.isConnected || S.reordering || $layer.innerHTML) return;
      active = true;
      S.reordering = true;
      dragSuppressClickUntil = Date.now() + 800;
      const allCards = [...cardsEl.querySelectorAll('.dev')];
      startIdx = allCards.indexOf(card);
      curIdx = startIdx;
      slotCenters = allCards.map((el) => {
        const r = el.getBoundingClientRect();
        return { x: r.left + r.width / 2, y: r.top + r.height / 2 };
      });
      startRect = card.getBoundingClientRect();

      slotEl = document.createElement('div');
      slotEl.className = 'dev-slot';
      slotEl.style.width = startRect.width + 'px';
      slotEl.style.height = startRect.height + 'px';
      cardsEl.insertBefore(slotEl, card);
      cardsEl.classList.add('reordering');

      card.classList.add('dragging');
      card.style.left = startRect.left + 'px';
      card.style.top = startRect.top + 'px';
      card.style.width = startRect.width + 'px';
      card.style.height = startRect.height + 'px';
      card.style.transition = 'transform .16s cubic-bezier(.2, .9, .3, 1), box-shadow .16s';
      card.style.transform = `translate3d(${lastX - startX}px, ${lastY - startY}px, 0) scale(1.05)`;
      try { if (card.setPointerCapture) card.setPointerCapture(pointerId); } catch (_) { /* ignore */ }
    };

    const holdTimer = setTimeout(beginDrag, DRAG_HOLD_MS);

    const onMove = (me) => {
      if (ended || me.pointerId !== pointerId) return;
      lastX = me.clientX;
      lastY = me.clientY;
      const dx = lastX - startX;
      const dy = lastY - startY;
      if (!active) {
        if (Math.hypot(dx, dy) > DRAG_CANCEL_PX) {
          ended = true;
          clearTimeout(holdTimer);
          detachListeners();
        }
        return;
      }
      me.preventDefault();
      card.style.transition = 'none';
      card.style.transform = `translate3d(${dx}px, ${dy}px, 0) scale(1.05)`;
      const cx = startRect.left + dx + startRect.width / 2;
      const cy = startRect.top + dy + startRect.height / 2;
      let bestIdx = curIdx;
      let bestDist = Infinity;
      slotCenters.forEach((sc, idx) => {
        const d = Math.hypot(cx - sc.x, cy - sc.y);
        if (d < bestDist) { bestDist = d; bestIdx = idx; }
      });
      if (bestIdx !== curIdx) moveSlotTo(bestIdx);
    };

    const finishDrag = (commit) => {
      if (ended) return;
      ended = true;
      clearTimeout(holdTimer);
      detachListeners();
      if (!active) return;
      dragSuppressClickUntil = Date.now() + 500;
      if (!commit && curIdx !== startIdx) moveSlotTo(startIdx);
      const targetRect = slotEl.getBoundingClientRect();
      card.classList.add('drag-snap');
      card.style.transition = '';
      card.style.transform = `translate3d(${targetRect.left - startRect.left}px, ${targetRect.top - startRect.top}px, 0) scale(1)`;
      let settled = false;
      const settle = () => {
        if (settled) return;
        settled = true;
        if (slotEl && slotEl.parentNode === cardsEl) {
          cardsEl.insertBefore(card, slotEl);
          slotEl.remove();
        }
        card.classList.remove('dragging', 'drag-snap');
        card.style.left = '';
        card.style.top = '';
        card.style.width = '';
        card.style.height = '';
        card.style.transform = '';
        card.style.transition = '';
        cardsEl.classList.remove('reordering');
        cardsEl.querySelectorAll('.dev').forEach((s) => { s.style.transition = ''; s.style.transform = ''; });
        S.reordering = false;
        if (commit && curIdx !== startIdx) {
          const newIds = [...cardsEl.querySelectorAll('.dev')].map((el) => el.dataset.id);
          applyLocalCardOrder(newIds);
          persistCardOrder(newIds);
        }
      };
      card.addEventListener('transitionend', settle, { once: true });
      setTimeout(settle, 240);
    };

    const onUp = (ue) => { if (ue.pointerId === pointerId) finishDrag(true); };
    const onCancel = (ce) => { if (ce.pointerId === pointerId) finishDrag(false); };

    window.addEventListener('pointermove', onMove, true);
    window.addEventListener('pointerup', onUp, true);
    window.addEventListener('pointercancel', onCancel, true);
    window.addEventListener('touchmove', onTouchMove, { capture: true, passive: false });
  });
}

function renderHome() {
  // 每 5 秒重画一次：记住键盘选中的是哪张卡片，画完还给它（否则 Tab 选中后按回车会失效）
  const act = document.activeElement;
  const focusId = act && act.closest ? (act.closest('.more') ? null : (act.closest('.dev') || {}).dataset?.id) : null;
  const cards = S.cards.map((c) => {
    const why = whyText(c);
    // 正在显示到这台 iPad 或正在连接：卡片底部直接放主操作 + 断开/取消按钮
    const lit = (c.state === 'showing' && c.showing_me) || c.state === 'connecting' || ['连接中', '正在连接', '正在切过去', '切换中', 'Connecting', 'Switching'].includes(S.busy[c.id]);
    const go = c.state === 'showing' && c.showing_me && !S.busy[c.id];
    const cancelConn = c.state === 'connecting' && !S.busy[c.id];
    const hasActions = go || cancelConn;
    const cls = ['dev', c.state === 'showing' && !elsewhere(c) ? 'on' : '', c.state === 'offline' && !S.busy[c.id] ? 'off' : '', why ? 'has-why' : '', hasActions ? 'has-go' : ''].join(' ');
    const actionHtml = go
      ? `<div class="go-row"><button class="go" tabindex="-1">${(cardMode(c) === 'daily' && c.active_mode !== 'direct' && supportsDirect(c)) ? T('切日常', 'Daily') : T('回桌面', 'Desktop')}</button><button class="go go-disc" data-disc="${esc(c.id)}" aria-label="${T('断开连接', 'Disconnect')}">${T('断开', 'Stop')}</button></div>`
      : cancelConn
        ? `<div class="go-row"><button class="go go-disc" data-disc="${esc(c.id)}" aria-label="${T('取消连接', 'Cancel Connection')}">${T('取消连接', 'Cancel')}</button></div>`
        : '';
    return `<div class="${cls}" data-id="${esc(c.id)}" role="button" tabindex="0" aria-label="${esc(c.name)}${T('：', ': ')}${esc(why || trDetail(c.detail))}">
      <button class="more" data-more="${esc(c.id)}" aria-label="${T('设置', 'Settings')}"><svg width="16" height="4" viewBox="0 0 16 4" fill="currentColor" aria-hidden="true"><circle cx="2" cy="2" r="1.5"/><circle cx="8" cy="2" r="1.5"/><circle cx="14" cy="2" r="1.5"/></svg></button>
      ${art('art', lit ? 'on' : c.state === 'offline' && !S.busy[c.id] ? 'off' : '')}
      <div class="name">${esc(c.name)}</div>${pillHtml(c)}
      ${why ? `<div class="why">${esc(why)}</div>` : ''}
      ${actionHtml}
    </div>`;
  }).join('');
  $app.innerHTML = `
    <div class="home-top"><h1>${T('我的设备', 'My Devices')}</h1>
      <div class="home-top-right">
        <button class="lang-btn" id="langbtn" aria-label="${T('切换语言', 'Switch language')}">${isZh() ? 'EN' : '中文'}</button>
      </div>
    </div>
    <div class="cards">${cards}
      <button class="add" id="add"><div class="plus">+</div><div>${T('添加设备', 'Add Device')}</div></button>
    </div>`;
  $app.querySelector('#langbtn').onclick = () => { toggleLang(); invoke('set_language', { use_zh: isZh() }).catch(() => {}); renderHome(); };
  $app.querySelector('#add').onclick = () => startFlow('add');
  $app.querySelectorAll('.dev').forEach((el) => {
    el.onclick = (ev) => {
      if (Date.now() < dragSuppressClickUntil || S.reordering) return;
      if (ev.target.closest('.more') || ev.target.closest('[data-disc]')) return;
      // 点在右上角 ··· 那一块（含扩大的点击区）却落到了卡片上——卡片进场动画、每 5 秒重画、按下时卡片缩小的一瞬间
      // 按钮还没在原位——按点 ··· 处理，不触发"回到 Mac 桌面"等卡片操作（v0.4.6 测试：App 刚重启后 3 次误触）
      const r = el.getBoundingClientRect();
      if (ev.clientX >= r.right - MORE_ZONE && ev.clientY <= r.top + MORE_ZONE) return openSheet(el.dataset.id);
      tapCard(el.dataset.id);
    };
    // 接了键盘的用户：回车 / 空格也能点卡片
    el.onkeydown = (ev) => {
      if (ev.target !== el || (ev.key !== 'Enter' && ev.key !== ' ')) return;
      ev.preventDefault();
      tapCard(el.dataset.id);
    };
    if (focusId && el.dataset.id === focusId) el.focus({ preventScroll: true });
  });
  bindCardReorder($app.querySelector('.cards'));
  $app.querySelectorAll('[data-disc]').forEach((el) => {
    el.onclick = (ev) => {
      ev.stopPropagation();
      disconnectCard(el.dataset.disc);
    };
  });
  $app.querySelectorAll('.more').forEach((el) => {
    el.onclick = (ev) => {
      ev.stopPropagation();
      openSheet(el.dataset.more);
    };
  });
}

const cardOf = (id) => S.cards.find((c) => c.id === id);

async function disconnectCard(id) {
  const c = cardOf(id);
  if (!c || S.busy[id]) return;
  try {
    await withBusy(id, T('断开中', 'Disconnecting'), () => invoke('disconnect', { id }));
    toast(T('已断开，电脑照常在后台运行', 'Disconnected — your PC keeps running'));
  } catch (e) {
    return toast(msg(e));
  }
  if (c.keyboard && c.keyboard_auto && (await pollUntil(id, (x) => x.keyboard_released, 8000))) {
    keyboardBack(cardOf(id) || c);
  }
}

async function withBusy(id, text, fn) {
  S.busy[id] = text;
  renderHome();
  try {
    return await fn();
  } finally {
    delete S.busy[id];
    await refreshOne(id);
  }
}

// 点卡片：按状态做"该做的事"
async function tapCard(id) {
  const c = cardOf(id);
  if (!c || S.busy[id] || S.unlocking[id]) return;
  if (isSelfTarget(c)) {
    return alertBox({
      title: T('不能连接本机', 'Cannot Connect to This Computer'),
      message: msg({ code: 'self_loop' }),
      buttons: [{ text: T('好', 'OK'), bold: true }],
    });
  }
  switch (c.state) {
    case 'online': {
      delete S.lost[id];
      if (cardMode(c) === 'daily') {
        if (supportsDirect(c)) return startDirect(c, false);
        if (S.caps.is_desktop) {
          return alertBox({
            title: T('请升级电脑端 Afar', 'Update Afar on Host'),
            message: T('该设备版本暂不支持直连控屏，请将目标电脑上的 Afar 更新到最新版本后重试。', 'This host does not support direct streaming yet. Please update Afar on the target computer and try again.'),
            buttons: [{ text: T('好', 'OK'), bold: true }],
          });
        }
        if (!supportsSidecar(c)) return toast(T('该设备暂不支持直连模式', 'This host does not support direct mode'), 3000);
        toast(T('该 Mac 为旧版本，已自动用画板模式连接', 'Older Mac version — connecting with Pro Draw mode'), 3000);
      }
      const h = await keyboardHandover(c);
      return h && connect(c, null, h === 'go');
    }
    case 'connecting': return toast(T('正在连接，请稍候…', 'Connecting, please wait…'));
    case 'showing': {
      if (c.showing_me) {
        if (c.active_mode === 'direct' && cardMode(c) !== 'prodraw') return startDirect(c, false);
        if (cardMode(c) === 'daily' && supportsDirect(c)) return startDirect(c, true);
        if (cardMode(c) === 'prodraw' && c.active_mode === 'direct') {
          const h = await keyboardHandover(c);
          return h && connect(c, null, h === 'go');
        }
        return backToMac(c);
      }
      // 显示在另一台 iPad 上（或不确定是不是这台）：可以切到这台
      const other = elsewhere(c);
      const canSc = supportsSidecar(c);
      const sw = await alertBox({
        title: T(`正在显示到"${c.showing || '另一台设备'}"`, `Showing on "${c.showing || 'another device'}"`),
        message: (other || !canSc)
          ? T('要改成显示到这台设备吗？另一台设备会被断开。', 'Switch display to this device? The other device will be disconnected.')
          : T('如果那就是这台 iPad：点程序坞里的"随航"图标就是 Mac 桌面。\n如果是另一台，可以改成显示到这台。', 'If that is this iPad, tap Sidecar in the Dock to return to your Mac desktop.\nIf it is another iPad, you can switch display to this one.'),
        buttons: (other || !canSc)
          ? [{ text: T('显示到这台设备', 'Switch to This Device'), value: true, bold: true }, { text: T('取消', 'Cancel'), value: false }]
          : [{ text: T('好', 'OK'), value: false, bold: true }, { text: T('改成显示到这台设备', 'Switch to This Device'), value: true }],
      });
      if (!sw) return;
      if (cardMode(c) === 'daily' && supportsDirect(c)) return startDirect(c, true);
      try { await withBusy(id, T('切换中', 'Switching'), () => invoke('disconnect', { id })); } catch (e) { return toast(msg(e)); }
      const h = await keyboardHandover(cardOf(id) || c);
      return h && connect(cardOf(id) || c, null, h === 'go');
    }
    case 'unlock': return unlock(c);
    case 'attention': return fixAttention(c);
    default:
      await withBusy(id, T('正在查找', 'Searching'), refresh);
      if (cardOf(id)?.state === 'offline') toast(trDetail(cardOf(id).detail), 3600);
  }
}

// 日常直连模式：暂停主页 5s 轮询，发起 direct_start，遇 412 弹出无头 Mac 权限救生艇引导
async function startDirect(c, takeover) {
  S.directActive = true;
  S.busy[c.id] = T('连接中', 'Connecting');
  renderHome();
  try {
    const res = await invoke('direct_start', {
      id: c.id,
      chroma444: !!c.chroma444,
      mic_enabled: c.mic_enabled !== false,
      takeover: !!takeover,
      use_zh: isZh(),
      supports_sidecar: supportsSidecar(c),
      supports_virtual_display: supportsVirtualDisplay(c),
      supportsVirtualDisplay: supportsVirtualDisplay(c),
      native_touch: supportsNativeTouch(c),
      nativeTouch: supportsNativeTouch(c),
    });
    if (res && res.codec_fallback_420) toast(msg({ code: 'codec_fallback_420' }), 3600);
  } catch (e) {
    S.directActive = false;
    delete S.busy[c.id];
    await refreshOne(c.id);
    if (e && e.code === 'self_loop') {
      return alertBox({
        title: T('不能连接本机', 'Cannot Connect to This Computer'),
        message: msg(e),
        buttons: [{ text: T('好', 'OK'), bold: true }],
      });
    }
    if (e && e.code === 'codec_fallback_420') return toast(msg(e), 3600);
    if (e && e.code === 'perm_missing') return showPermRescue(c, e);
    if (e && e.code === 'local_busy') {
      if (!S.caps.is_desktop) {
        return alertBox({
          title: T('已有正在进行的直连', 'Direct Stream Already Active'),
          message: T('当前已有直连会话在运行，请先关闭当前串流后再连接。', 'A direct stream session is already active. Close the current stream before connecting.'),
          buttons: [{ text: T('好', 'OK'), bold: true }],
        });
      }
      const sw = await alertBox({
        title: T('已有正在进行的直连', 'Direct Stream Already Active'),
        message: T('本机已有直连窗口在运行，要直接切换到这台电脑吗？当前串流窗口将会关闭。', 'A direct stream window is already active on this computer. Switch directly to this PC? The current stream window will close.'),
        buttons: [{ text: T('切换到这台电脑', 'Switch to This PC'), value: true, bold: true }, { text: T('取消', 'Cancel'), value: false }],
      });
      if (sw) {
        S.directActive = true;
        S.busy[c.id] = T('切换中', 'Switching');
        renderHome();
        try {
          await invoke('hud_action', { action: 'switch_device', target_id: c.id });
        } catch (err) {
          S.directActive = false;
          delete S.busy[c.id];
          await refreshOne(c.id);
          return alertBox({ title: T('没连上', 'Connection Failed'), message: msg(err), buttons: [{ text: T('好', 'OK') }] });
        }
        delete S.busy[c.id];
        if (S.view === 'home') renderHome();
      }
      return;
    }
    if (e && e.code === 'stream_busy' && !takeover) {
      const ok = await alertBox({
        title: T('另一台设备正在使用', 'In Use by Another Device'),
        message: S.caps.is_desktop
          ? T('要改成在这台电脑上直连显示吗？另一台设备会被断开。', 'Switch display to this computer? The other device will be disconnected.')
          : T('要改成在这台设备上直连显示吗？另一台设备会被断开。', 'Switch display to this device? The other device will be disconnected.'),
        buttons: [{ text: T('接管显示', 'Take Over'), value: true, bold: true }, { text: T('取消', 'Cancel'), value: false }],
      });
      if (ok) return startDirect(c, true);
      return;
    }
    return alertBox({ title: T('没连上', 'Connection Failed'), message: msg(e), buttons: [{ text: T('好', 'OK') }] });
  }
  delete S.busy[c.id];
  if (S.view === 'home') renderHome();
}

function showPermRescue(c, err) {
  const scOk = !!(err && err.perm_sc);
  const axOk = !!(err && err.perm_ax);
  const isMac = isMacHost(c);
  const canRescue = isMac && S.caps.sidecar && supportsSidecar(c);
  const badge = (ok) => `<span class="perm-badge ${ok ? 'ok' : 'miss'}">${ok ? T('✓ 已开启', '✓ Granted') : T('✕ 未开启', '✕ Missing')}</span>`;
  const intro = isMac
    ? T(`日常模式需要在「${esc(c.name)}」的系统设置 › 隐私与安全性 中勾选以下两项：`, `Daily mode requires enabling both permissions on "${esc(c.name)}" under System Settings › Privacy & Security:`)
    : T(`日常模式需要在目标电脑「${esc(c.name)}」上开启以下屏幕录制与输入控制权限：`, `Daily mode requires enabling Screen Recording and input permissions on "${esc(c.name)}":`);
  $layer.innerHTML = `<div class="dim" id="pdim"><div class="sheet" role="dialog" aria-label="${T('需要电脑权限', 'PC Permissions Needed')}">
    <div class="hd"><b>${T('需要电脑权限', 'PC Permissions Needed')}</b><button class="link" id="pclose"><b>${T('关闭', 'Close')}</b></button></div>
    <div class="sub">${intro}</div>
    <div class="grp">
      <div class="r"><span>${T('屏幕录制', 'Screen Recording')}</span>${badge(scOk)}</div>
      <div class="r"><span>${isMac ? T('辅助功能', 'Accessibility') : T('输入控制', 'Input Control')}</span>${badge(axOk)}</div>
    </div>
    ${canRescue ? `<div class="sub" style="margin-top:10px">${T('如果 Mac 没接显示器，可先临时用「画板模式（随航）」进入桌面打勾，完成后返回点重试。', 'On a headless Mac, temporarily connect via Pro Draw (Sidecar) to enable these checkboxes in System Settings, then return and retry.')}</div>` : ''}
    <div class="sheet-actions">
      ${canRescue ? `<button class="cta" id="prescue">${T('临时用画板模式连入设置', 'Connect via Pro Draw to Set Up')}</button>` : ''}
      <button class="${canRescue ? 'sec-btn' : 'cta'}" id="pretry">${canRescue ? T('已开启，重试日常模式', 'Enabled — Retry Daily Mode') : T('我已授权，重试', 'Authorized — Retry')}</button>
    </div>
  </div></div>`;
  const close = () => { $layer.innerHTML = ''; };
  const q = (s) => $layer.querySelector(s);
  q('#pdim').onclick = (ev) => { if (ev.target.id === 'pdim') close(); };
  q('#pclose').onclick = close;
  if (q('#prescue')) {
    q('#prescue').onclick = async () => {
      close();
      const latest = cardOf(c.id) || c;
      const h = await keyboardHandover(latest);
      if (h) connect(latest, null, h === 'go');
    };
  }
  q('#pretry').onclick = () => {
    close();
    startDirect(cardOf(c.id) || c, false);
  };
}

// 回到 Mac 桌面（随航已连在这台 iPad 上，但 App 在前台）：让 Mac 把随航重新连一次，iPad 会自动切到随航画面。
// 几秒后 App 还在前台（没切过去），就画给用户看：程序坞里点"随航"。
const dockPic = () => `<svg viewBox="0 0 260 128" fill="none" stroke="#111" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round">
  <path d="M8 8 H252 V112 Q252 120 244 120 H16 Q8 120 8 112 Z"/>
  <rect x="34" y="62" width="192" height="40" rx="13"/>
  <rect x="44" y="70" width="24" height="24" rx="6"/><rect x="74" y="70" width="24" height="24" rx="6"/><rect x="104" y="70" width="24" height="24" rx="6"/><rect x="134" y="70" width="24" height="24" rx="6"/>
  <path d="M166 70 V94" stroke-width="1.6" opacity=".5"/>
  <rect x="176" y="68" width="40" height="28" rx="8" fill="#ffe45c" stroke-width="2.6"/>
  <rect x="184" y="74" width="24" height="14" rx="3" stroke-width="2"/><path d="M192 92 H200" stroke-width="2"/>
  <path d="M168 34 Q190 36 194 58" /><path d="M188 52 L194 60 L199 51" />
  <text x="150" y="39" font-size="14" fill="#111" stroke="none" text-anchor="end" font-family="-apple-system, PingFang SC, sans-serif" font-weight="700">${T('点"随航"', 'Tap Sidecar')}</text>
  <path d="M130 118 V108" stroke-width="2.6"/><path d="M124 112 L130 106 L136 112" stroke-width="2.6"/>
</svg>`;

async function backToMac(c) {
  if (S.busy[c.id]) return;
  // 切过去了 App 会进后台。只要这期间进过一次后台就算成功（App 在后台时计时会停，回来时不能再弹图解）
  let left = false;
  const onVis = () => { if (document.visibilityState !== 'visible') left = true; };
  document.addEventListener('visibilitychange', onVis);
  try {
    await withBusy(c.id, T('正在切过去', 'Switching'), async () => {
      await invoke('front', { id: c.id });
      // Mac 断开再连回要 3～6 秒：最多等 10 秒
      for (let i = 0; i < 20 && !left && document.visibilityState === 'visible'; i++) await new Promise((r) => setTimeout(r, 500));
    });
  } catch (_) { /* 切不过去也给引导 */ }
  document.removeEventListener('visibilitychange', onVis);
  if (left || document.visibilityState !== 'visible') return;
  await alertBox({
    title: T('回到 Mac 桌面', 'Return to Mac Desktop'),
    pic: dockPic(),
    message: T(
      '1. 从屏幕底部往上轻轻滑一点，调出程序坞\n2. 点右边的"随航"图标\n\n程序坞里没有：从底部上滑并停住，在多任务里点"随航"。',
      '1. Swipe up slightly from the bottom edge to show the Dock\n2. Tap the Sidecar icon on the right\n\nIf it is not in the Dock, swipe up and hold to open the App Switcher and tap Sidecar.'
    ),
    buttons: [{ text: T('好', 'OK'), bold: true }],
    long: true,
  });
}

// keyboard：这次连上后让 Mac 接管蓝牙键盘。意图跟着连接请求发给 Mac——随航一全屏本 App 就被系统挂起，连上之后发不了指令
// auto：App 回到前台时自动发起的（Mac 在用户刚断开 / 随航刚断开时不接；失败不弹框）
async function connect(c, sidecarName, keyboard, auto) {
  // 一台 iPad 同时只能显示一台 Mac：先断开正在显示到"这台 iPad"的那台（显示到别的 iPad 的不动）。
  // 在线但没在显示的也发一次断开：它可能还在补试连接这台 iPad，不停掉会和新连的 Mac 来回抢
  for (const o of S.cards) {
    if (o.id !== c.id && ((o.state === 'showing' && o.showing_me) || o.state === 'online')) {
      try { await invoke('disconnect', { id: o.id }); } catch (_) { /* 忽略 */ }
    }
  }
  let r;
  try {
    r = await withBusy(c.id, T('连接中', 'Connecting'), () => invoke('connect', { id: c.id, sidecarName: sidecarName || null, keyboard: !!keyboard, auto: !!auto }));
  } catch (e) {
    if (auto) return; // 自动连没连上：卡片写"已断开，点一下连回"
    return alertBox({ title: T('没连上', 'Connection Failed'), message: msg(e), buttons: [{ text: T('好', 'OK') }] });
  }
  if (!r.ok && r.choose && r.choose.length) {
    if (auto) return; // 自动连不弹框让用户选
    const pick = await alertBox({
      title: T('选择这台 iPad', 'Select This iPad'),
      message: T('附近有多台 iPad，请选你手上这台（只问一次）。', 'Multiple iPads are nearby. Choose the one you are holding (asked only once).'),
      buttons: [...r.choose.map((n) => ({ text: n, value: n })), { text: T('取消', 'Cancel'), value: null, bold: true }],
    });
    if (pick) return connect(c, pick, keyboard, auto);
    return;
  }
  const remind = keyboard && !(c.keyboard && c.keyboard.connected);
  toast(
    remind
      ? T(`正在切到 Mac 桌面…记得在控制中心断开"${kbName(c)}"`, `Switching to Mac… Remember to disconnect "${kbName(c)}" in Control Center`)
      : T('正在切到 Mac 桌面…', 'Switching to Mac desktop…'),
    remind ? 5000 : 2600
  );
  pollUntil(c.id, (x) => x.state === 'showing', 20000);
}

async function pollUntil(id, done, ms) {
  const end = Date.now() + ms;
  while (Date.now() < end) {
    await sleep(2500);
    await refreshOne(id);
    const c = cardOf(id);
    if (!c || done(c)) return true;
  }
  return false;
}

async function biometric(reason) {
  try {
    await invoke('plugin:biometric|authenticate', { reason, allowDeviceCredential: true, cancelTitle: T('取消', 'Cancel') });
    return true;
  } catch (e) {
    const s = msg(e) + ' ' + ((e && e.code) || '');
    // 设备没有 Touch ID 也没设锁屏密码（或在电脑上调试）：没法验证，直接放行
    if (/not ?available|not supported|passcode ?not ?set|not ?enrolled|no_tauri/i.test(s)) return true;
    toast(T('已取消', 'Cancelled'));
    return false;
  }
}

// 远程解锁 / 唤醒：Mac 开着但 Afar 连不上时，用保存的密码通过"远程登录"登录一次，按实际情况分阶段处理（AFAR-009）
async function unlock(c, password) {
  if (!password && !S.caps.is_desktop && !(await biometric(T(`远程处理"${c.name}"`, `Remotely unlock "${c.name}"`)))) return;
  let r;
  try {
    r = await withBusy(c.id, T('正在连接', 'Connecting'), () => invoke('unlock', { id: c.id, password: password || null }));
  } catch (e) {
    if (e && e.code === 'mac_locked_local_only') {
      const retry = await alertBox({
        title: T(`请在「${c.name}」上解锁`, `Unlock on "${c.name}"`),
        message: msg(e),
        buttons: [{ text: T('取消', 'Cancel'), value: false }, { text: T('重试', 'Retry'), value: true, bold: true }],
        row: true,
      });
      if (retry) {
        await refreshOne(c.id);
        const latest = cardOf(c.id);
        if (latest) return tapCard(latest.id);
      }
      return;
    }
    if (e && (e.code === 'wrong_password' || e.code === 'no_password')) {
      // Mac 停在开机解锁界面时 Afar 没运行，只能用 SSH 验证新密码：直接拿这次输入的去试，成功才保存
      const pw = await alertBox({
        title: T(`"${c.name}" 的登录密码`, `Login Password for "${c.name}"`),
        message: msg(e),
        input: { type: 'password', placeholder: T('电脑登录密码', 'PC login password') },
        buttons: [{ text: T('取消', 'Cancel'), value: null }, { text: T('继续', 'Continue'), value: 'input', bold: true }], row: true,
      });
      if (pw) return unlock(cardOf(c.id) || c, pw);
      return;
    }
    return alertBox({ title: T('没能处理', 'Could Not Unlock'), message: msg(e), buttons: [{ text: T('好', 'OK') }] });
  }
  switch (r.stage) {
    case 'started': {
      toast(trStageMsg(r.stage, r.message), 3600);
      const ok = await pollUntil(c.id, (x) => ['online', 'showing', 'connecting'].includes(x.state), 30000);
      if (!ok) alertBox({
        title: T('Afar 没有响应', 'Afar Not Responding'),
        message: T('Afar 已重新启动，但 30 秒内没有响应。请到电脑上看看菜单栏或系统托盘里的 Afar 图标，或重启这台电脑。', 'Afar was restarted on your PC, but did not respond within 30 seconds. Check the Afar icon in the menu bar or system tray, or restart your PC.'),
        buttons: [{ text: T('好', 'OK') }],
      });
      return;
    }
    case 'needs_login': return needsLogin(cardOf(c.id) || c);
    case 'no_agent': return alertBox({ title: T('没装开机自启', 'Login Item Not Installed'), message: trStageMsg(r.stage, r.message), buttons: [{ text: T('好', 'OK') }] });
    default: return waitBoot(c, r, password);
  }
}

// 磁盘解锁后：等 Mac 开机，按最终状态告诉用户下一步；超时也要说清楚（AFAR-009）
// 连接中途断开（dropped）时还不知道解锁没有：Mac 重新出现 SSH 但 Afar 还没上线时，再登录查看一次（最多 2 次）
async function waitBoot(c, r, password) {
  toast(trStageMsg(r.stage, r.message), 4000);
  const limit = 3 * 60 * 1000;
  const start = Date.now();
  S.unlocking[c.id] = start + limit;
  renderHome();
  let ok = false;
  let sawOffline = false;
  let probes = 0;
  while (Date.now() < start + limit) {
    await sleep(2500);
    await refreshOne(c.id);
    const x = cardOf(c.id);
    if (!x) break;
    if (x.state === 'offline') sawOffline = true;
    if (x.state !== 'offline' && x.state !== 'unlock') { ok = true; break; }
    if (x.state === 'unlock' && probes < 2 && (sawOffline || Date.now() - start > 45000)) {
      probes++;
      sawOffline = false;
      let again;
      try { again = await invoke('unlock', { id: c.id, password: password || null }); } catch (_) { continue; }
      if (again.stage === 'needs_login' || again.stage === 'started' || again.stage === 'no_agent') {
        delete S.unlocking[c.id];
        renderHome();
        if (again.stage === 'needs_login') return needsLogin(cardOf(c.id) || x);
        if (again.stage === 'no_agent') return alertBox({ title: T('没装开机自启', 'Login Item Not Installed'), message: trStageMsg(again.stage, again.message), buttons: [{ text: T('好', 'OK') }] });
        toast(trStageMsg(again.stage, again.message), 3600);
        S.unlocking[c.id] = start + limit;
      }
    }
  }
  delete S.unlocking[c.id];
  renderHome();
  const x = cardOf(c.id) || c;
  if (ok) {
    if (x.state === 'attention' && x.reason === 'needs_login') return needsLogin(x);
    if (x.state === 'attention') return fixAttention(x);
    return toast(T('电脑已开机', 'PC is online'), 3000);
  }
  const still = x.state === 'unlock';
  const again = await alertBox({
    title: still ? T('电脑没有继续开机', 'PC Did Not Continue Booting') : T('没等到电脑上线', 'PC Did Not Come Online'),
    message: still
      ? T('3 分钟里电脑一直停在原来的状态：磁盘可能没有解锁成功。可以再试一次；仍不行请到电脑前直接输入密码。', 'Your PC stayed in the same state for 3 minutes — the disk may not have unlocked. Try again, or enter your password directly on your PC.')
      : T('3 分钟里没等到电脑重新出现：可能还在开机，或开机后没连上网络。稍后点卡片会重新查找；也可以到电脑前查看。', 'Your PC did not come back online within 3 minutes. It may still be booting or not connected to the network. Tap the card later to retry.'),
    buttons: still ? [{ text: T('再试一次', 'Try Again'), value: true, bold: true }, { text: T('好', 'OK'), value: false }] : [{ text: T('好', 'OK'), value: false }],
  });
  if (again) return unlock(x);
}

// 开着 FileVault 时远程解锁后 macOS 停在登录窗口：说明原因 + 给出免登录的做法（方案 A）
async function needsLogin(c) {
  const v = await alertBox({
    title: T('请在 Mac 上登录一次', 'Sign In on Your Mac Once'), long: true,
    message: T(
      '磁盘已解锁，Mac 停在登录窗口。开着 FileVault 时 macOS 不会自动登录，需要在这台 Mac 上输一次密码；登录后 Afar 会自动重连。\n\n不想每次断电都去 Mac 前？可以关闭 FileVault 并打开自动登录。',
      'The disk is unlocked, and your Mac is at the login window. macOS does not allow automatic login while FileVault is on. Sign in once on your Mac, and Afar will reconnect automatically.\n\nWant hands-free recovery after power outages? Turn off FileVault and enable Automatic Login.'
    ),
    buttons: [{ text: T('了解免登录设置', 'Hands-Free Setup'), value: 'how', bold: true }, { text: T('已登录，重新检查', 'Signed In — Check Again'), value: 'check' }, { text: T('好', 'OK'), value: null }],
  });
  if (v === 'how') return showRecovery(c);
  if (v === 'check') return unlock(c);
}

// "断电后怎么恢复"：按 Mac 当前设置说明，FileVault 开着时引导二选一
function recoveryText(c) {
  if (!c.version || !supportsSidecar(c)) return '';
  if (!c.filevault && c.auto_login) return c.auto_restart ? T('自动进桌面', 'Auto-Boot') : T('需开断电自启', 'Enable Auto-Start');
  if (!c.filevault) return T('需开自动登录', 'Enable Auto-Login');
  return c.remote_login ? T('解锁后需登录', 'Unlock + Sign In') : T('需在 Mac 上解锁', 'Unlock on Mac');
}

async function showRecovery(c, onboarding) {
  const now = !c.version ? '' : !c.filevault && c.auto_login && c.auto_restart
    ? T('现在：断电来电后自动开机、自动登录，iPad 自动连上。', 'Current: After a power outage, your Mac boots and logs in automatically, and iPad reconnects.')
    : !c.filevault && c.auto_login ? T('现在：已开自动登录，但断电后不会自动开机，来电后需按一下电源键。', 'Current: Automatic login is on, but auto-start after power failure is off — press the power button after an outage.')
      : !c.filevault ? T('现在：没开自动登录，断电重启后需在 Mac 上登录一次。', 'Current: Automatic login is off — sign in on your Mac once after a reboot.')
        : c.remote_login ? T('现在：开着 FileVault。断电后在 iPad 上远程解锁磁盘，然后需在 Mac 上登录一次。', 'Current: FileVault is on. Unlock the disk remotely from iPad, then sign in once on your Mac.')
          : T('现在：开着 FileVault，但没开"远程登录"，断电后只能在 Mac 上解锁。', 'Current: FileVault is on and Remote Login is off — unlock directly on your Mac after a reboot.');
  const fv = c.filevault;
  const v = await alertBox({
    title: onboarding ? T('断电后怎么恢复？', 'Power Outage Recovery') : T('断电恢复', 'Power Recovery'), long: true,
    message: T(
      `${now}\n\n① 免登录（推荐放在家里的 Mac）\n关闭 FileVault、打开自动登录：来电自动开机进桌面，iPad 自动连上。\n代价：Mac 被人拿走时硬盘数据不加密。\n\n② 保持 FileVault\n断电后在 iPad 上远程解锁磁盘，再到 Mac 前登录一次。`,
      `${now}\n\n1. Hands-Free (recommended for a home Mac)\nTurn off FileVault and enable Automatic Login so your Mac boots straight to the desktop and reconnects to iPad.\nTrade-off: The drive is not encrypted if the Mac is physically stolen.\n\n2. Keep FileVault\nUnlock the disk remotely from iPad after an outage, then sign in once on your Mac.`
    ),
    buttons: [
      { text: fv ? T('我选 ①，看怎么设置', 'Choose 1 — How to Set Up') : T('看怎么设置', 'How to Set Up'), value: 'a', bold: true },
      ...(fv ? [{ text: T('保持 FileVault', 'Keep FileVault'), value: 'b' }] : []),
      { text: onboarding ? T('以后再说', 'Later') : T('好', 'OK'), value: null },
    ],
  });
  if (v === 'a') {
    return alertBox({
      title: T('在 Mac 上设置免登录', 'Set Up Hands-Free Boot'), long: true,
      message: T(
        `${fv ? '1. 系统设置 › 隐私与安全 › 文件保险箱 › 关掉开关（解密要一段时间，期间照常使用）\n2' : '1'}. 系统设置 › 用户与群组 › 自动以此身份登录 › 选你的账户\n${fv ? '3' : '2'}. 系统设置 › 能耗 › "接入电源时启动"选"断电后"\n\n改完后这里会显示"自动进桌面"。`,
        `${fv ? '1. System Settings › Privacy & Security › FileVault › Turn Off (decryption runs in the background)\n2' : '1'}. System Settings › Users & Groups › Automatically log in as › Choose your account\n${fv ? '3' : '2'}. System Settings › Energy › Enable "Start up automatically after a power failure"\n\nOnce done, this page will show "Auto-Boot".`
      ),
      buttons: [{ text: T('好', 'OK') }],
    });
  }
  if (v === 'b' && !c.remote_login) {
    return alertBox({
      title: T('请打开"远程登录"', 'Enable Remote Login'),
      message: T('在 Mac 上：系统设置 › 通用 › 共享 › 打开"远程登录"。\n断电重启后 iPad 要靠它远程解锁。', 'On your Mac: System Settings › General › Sharing › Turn on "Remote Login".\niPad uses it to remotely unlock your Mac after a reboot.'),
      buttons: [{ text: T('好', 'OK') }],
    });
  }
}

async function fixAttention(c) {
  const d = trDetail(c.detail || '');
  switch (c.reason) {
    case 'no_password':
      return askPassword(c, d);
    case 'unpaired': {
      const ok = await alertBox({ title: c.name, message: d, buttons: [{ text: T('重新配对', 'Pair Again'), value: true, bold: true }, { text: T('取消', 'Cancel'), value: false }] });
      if (ok) startFlow('repair', c);
      return;
    }
    case 'needs_login':
      return needsLogin(c);
    case 'agent_down': {
      if (!c.can_remote || !c.password_saved) {
        return alertBox({ title: c.name, message: T(d + '。\n在电脑上登录并打开 Afar，或重启这台电脑。', d + '.\nSign in on your PC and open Afar, or restart the PC.'), buttons: [{ text: T('好', 'OK') }] });
      }
      const go = await alertBox({
        title: c.name,
        message: T(d + '。\n可以用保存的密码远程查看：已登录就重新启动 Afar，停在登录窗口会告诉你。', d + '.\nUse your saved password to check remotely: Afar will restart if signed in, or let you know if it is at the login window.'),
        buttons: [{ text: T('远程查看并启动', 'Check & Start Remotely'), value: true, bold: true }, { text: T('取消', 'Cancel'), value: false }],
      });
      if (go) return unlock(c);
      return;
    }
    default:
      return alertBox({ title: c.name, message: d || T('这台电脑需要处理', 'This PC needs attention'), buttons: [{ text: T('好', 'OK') }] });
  }
}

// ───────── ··· 设置 ─────────
function openSheet(id) {
  const c = cardOf(id);
  if (!c) return;
  const canSc = supportsSidecar(c);
  const canPw = supportsPassword(c);
  const canVd = supportsVirtualDisplay(c);
  const canBt = supportsBtKeyboard(c);
  const can444 = supportsHevc444(c);
  const isMac = isMacHost(c);
  const hostZh = '电脑';
  const hostEn = 'PC';
  const mode = cardMode(c);
  const defDispMode = c.default_display_mode === 'mirror' ? 'mirror' : 'extend';
  const showProDrawOpts = mode !== 'daily' && canSc;
  const show444 = can444 && !showProDrawOpts;
  const scales = (c.scales || []).map((s) =>
    `<button data-scale="${esc(s.key)}" class="${s.key === c.scale ? 'on' : ''}" title="${s.w}×${s.h}">${esc(trScale(s))}</button>`).join('');
  const modeRow = canSc
    ? `<div class="r">
        <span>${T('使用模式', 'Mode')}</span>
        <div class="seg" id="sheetModeSeg">
          <button data-mode="daily" class="${mode === 'daily' ? 'on' : ''}">${T('日常', 'Daily')}</button>
          <button data-mode="prodraw" class="${mode === 'prodraw' ? 'on' : ''}">${T('画板', 'Pro Draw')}</button>
        </div>
      </div>`
    : '';
  const defDispRow = (canVd && c.version)
    ? `<div class="r" id="rowDefDispMode">
        <span>${T('默认显示', 'Default Display')}</span>
        <div class="seg" id="sheetDefDispSeg">
          <button data-defmode="extend" class="${defDispMode === 'extend' ? 'on' : ''}">${T('扩展屏', 'Extend')}</button>
          <button data-defmode="mirror" class="${defDispMode === 'mirror' ? 'on' : ''}">${T('复制主屏', 'Mirror')}</button>
        </div>
      </div>`
    : '';
  const showArrangeRow = (canVd || (Number(c.display_count) || 0) >= 2) && !!c.version;
  const canArrange = showArrangeRow && !!(c.display_mirrored || (Number(c.display_count) || 0) >= 2);
  const arrangeRow = canArrange
    ? `<button class="r${c.display_mirrored ? ' row-warn' : ''}" id="openArrange"><span>${T('屏幕排列', 'Display Arrangement')}</span><span class="v" id="arrangeSum">${esc(trDisplaySummary(c))} ›</span></button>`
    : '';
  const coreRows = `${modeRow}${defDispRow}${arrangeRow}`;
  const isConn = c.state === 'showing' || c.state === 'connecting';
  $layer.innerHTML = `<div class="dim" id="dim"><div class="sheet" id="sheetBox" role="dialog" data-id="${esc(c.id)}" aria-label="${esc(c.name)}">
    <div id="sheetMain">
      <div class="hd"><b>${esc(c.name)}</b><button class="link" id="done"><b>${T('完成', 'Done')}</b></button></div>
      <div class="sub">${esc([trDetail(c.detail), c.version ? (c.host_os === 'linux' ? T(`Linux 端 v${c.version}`, `Linux v${c.version}`) : c.host_os === 'windows' ? T(`Windows 端 v${c.version}`, `Windows v${c.version}`) : isMac ? T(`Mac 端 v${c.version}`, `Mac v${c.version}`) : T(`电脑端 v${c.version}`, `PC v${c.version}`)) : ''].filter(Boolean).join(' · '))}</div>
      ${isConn ? `<div class="grp">
        <button class="r" id="disc"><span style="color:var(--red);font-weight:700">${c.state === 'connecting' ? T('取消连接', 'Cancel Connection') : T('断开显示', 'Disconnect Display')}</span><span class="v">${c.state === 'connecting' ? T('正在连接…', 'Connecting…') : T('当前正在连接', 'Connected')}</span></button>
      </div>` : ''}
      ${coreRows ? `<div class="grp">${coreRows}</div>` : ''}
      <div class="grp">
        <button class="r" id="openAdvanced">
          <div class="r-stack">
            <span>${T('高级设置', 'Advanced Settings')}</span>
            <span class="r-sub" id="advSub">${esc(advSummaryText(c))}</span>
          </div>
          <span class="v">›</span>
        </button>
      </div>
      <div class="grp">
        <button class="r" id="remove"><span style="color:var(--red)">${T('删除设备', 'Remove Device')}</span></button>
      </div>
    </div>
    <div id="sheetAdvanced" class="hidden">
      <div class="hd">
        <button class="link" id="advBack">${T('‹ 返回', '‹ Back')}</button>
        <b>${T('高级设置', 'Advanced Settings')}</b>
        <button class="link" id="advDone"><b>${T('完成', 'Done')}</b></button>
      </div>
      <div class="sub">${esc(c.name)}</div>
      <div class="grp">
        <button class="r" id="rename"><span>${T('设备名称', 'Device Name')}</span><span class="v">${esc(c.name)} ›</span></button>
        ${scales ? `<div class="r"><span>${T('显示大小', 'Display Scale')}</span><div class="seg">${scales}</div></div>` : ''}
        <div class="r${show444 ? '' : ' hidden'}" id="row444">
          <div class="r-stack">
            <span>${T('文字锐利模式', 'Sharp Text Mode')}</span>
            <span class="r-sub">${T('小字与彩色代码更清晰，耗电略高', 'Sharper small text & code, slightly more power')}</span>
          </div>
          <button class="sw ${c.chroma444 ? 'on' : ''}" id="sw444" aria-label="${T('文字锐利模式', 'Sharp Text Mode')}"><i></i></button>
        </div>
      </div>
      ${(c.version && canBt) ? `<div class="grp${showProDrawOpts ? '' : ' hidden'}" id="grpBt">
        <button class="r" id="kb"><span>${T('蓝牙键盘（画板专用）', 'Bluetooth Keyboard (Pro Draw)')}</span><span class="v">${esc(c.keyboard ? c.keyboard.name : T('未设置', 'Not Set'))} ›</span></button>
        ${c.keyboard ? `<div class="r"><span>${T('用随航时把键盘交给 Mac', 'Hand Over Keyboard on Sidecar')}</span><button class="sw ${c.keyboard_auto ? 'on' : ''}" id="kbauto" aria-label="${T('用随航时把键盘交给 Mac', 'Hand Over Keyboard on Sidecar')}"><i></i></button></div>` : ''}
        ${c.keyboard && c.state === 'showing' ? `<button class="r" id="kbnow"><span>${c.keyboard.connected ? T('现在把键盘还给 iPad', 'Return Keyboard to iPad Now') : T('现在把键盘交给 Mac', 'Hand Over Keyboard to Mac Now')}</span><span class="v">${c.keyboard.connected ? T('在 Mac 上', 'On Mac') : c.keyboard_taking ? T('Mac 正在等…', 'Mac Waiting…') : T('在 iPad 上', 'On iPad')}</span></button>` : ''}
      </div>${c.keyboard_error ? `<div class="sub warn${showProDrawOpts ? '' : ' hidden'}" id="grpBtErr">${esc(trNote(c.keyboard_error))}</div>` : ''}` : ''}
      ${recoveryText(c) ? `<div class="grp"><button class="r" id="recovery"><span>${T('断电恢复', 'Power Recovery')}</span><span class="v">${esc(recoveryText(c))} ›</span></button></div>` : ''}
      <div class="grp">
        ${canPw ? `<button class="r" id="pw"><span>${T('更新电脑登录密码', 'Update PC Login Password')}</span><span class="v">›</span></button>` : ''}
        <button class="r" id="repair"><span>${T('重新配对', 'Pair Again')}</span><span class="v">›</span></button>
      </div>
      <div class="grp">
        <button class="r" id="restart"><span style="color:var(--orange)">${T(`重启电脑（${esc(c.name)}）`, `Restart PC (${esc(c.name)})`)}</span></button>
      </div>
    </div>
    <div id="sheetArrange" class="hidden">
      <div class="hd">
        <button class="link" id="arrBack">${T('‹ 返回', '‹ Back')}</button>
        <b>${T('屏幕排列', 'Display Arrangement')}</b>
        <button class="link" id="arrDone"><b>${T('完成', 'Done')}</b></button>
      </div>
      <div class="sub" style="margin-bottom:10px">${T(`拖动调整屏幕相对位置，点「应用布局」后即时同步到${hostZh}（防误触）。`, `Drag displays to arrange, then tap Apply Layout to sync to ${hostEn}.`)}</div>
      <div id="arrMount"></div>
    </div>
  </div></div>`;
  let arrCtl = null;
  const close = () => {
    if (arrCtl) { arrCtl.destroy(); arrCtl = null; }
    $layer.innerHTML = '';
  };
  const q = (s) => $layer.querySelector(s);
  q('#dim').onclick = (e) => { if (e.target.id === 'dim') close(); };
  q('#done').onclick = close;
  q('#advDone').onclick = close;
  q('#arrDone').onclick = close;
  q('#openAdvanced').onclick = () => {
    q('#sheetMain').classList.add('hidden');
    q('#sheetAdvanced').classList.remove('hidden');
    q('#sheetBox').scrollTop = 0;
  };
  q('#advBack').onclick = () => {
    q('#sheetAdvanced').classList.add('hidden');
    q('#sheetMain').classList.remove('hidden');
    q('#sheetBox').scrollTop = 0;
    const latest = cardOf(c.id) || c;
    const advSub = q('#advSub');
    if (advSub) advSub.textContent = advSummaryText(latest);
  };
  q('#arrBack').onclick = () => {
    if (arrCtl) { arrCtl.destroy(); arrCtl = null; }
    q('#sheetArrange').classList.add('hidden');
    q('#sheetMain').classList.remove('hidden');
    q('#sheetBox').classList.remove('wide');
    const latest = cardOf(c.id) || c;
    const ok = !!(latest.display_mirrored || (Number(latest.display_count) || 0) >= 2);
    const arrBtn = q('#openArrange');
    if (arrBtn) {
      arrBtn.classList.toggle('hidden', !ok);
      const grp = arrBtn.closest('.grp');
      if (grp) grp.classList.toggle('hidden', !Array.from(grp.children).some((el) => !el.classList.contains('hidden')));
    }
    const sumEl = q('#arrangeSum');
    if (sumEl) sumEl.textContent = trDisplaySummary(latest) + (ok ? ' ›' : '');
  };
  if (q('#openArrange') && canArrange) {
    q('#openArrange').onclick = () => {
      q('#sheetMain').classList.add('hidden');
      q('#sheetArrange').classList.remove('hidden');
      q('#sheetBox').classList.add('wide');
      if (arrCtl) { arrCtl.destroy(); arrCtl = null; }
      if (window.AF_ARRANGE) {
        arrCtl = window.AF_ARRANGE.mount(q('#arrMount'), {
          T,
          fmtErr: msg,
          onToast: (t) => toast(t),
          onFetch: () => invoke('get_displays', { id: c.id }),
          onApply: (payload) => invoke('apply_display_layout', { id: c.id, ...payload }),
          onApplied: () => { refreshOne(c.id); },
        });
      }
    };
  }
  $layer.querySelectorAll('#sheetModeSeg [data-mode]').forEach((b) => {
    b.onclick = () => setCardMode(c.id, b.dataset.mode);
  });
  const paintDefDisp = (m) => $layer.querySelectorAll('#sheetDefDispSeg [data-defmode]').forEach((x) => {
    x.classList.toggle('on', x.dataset.defmode === m);
  });
  $layer.querySelectorAll('#sheetDefDispSeg [data-defmode]').forEach((b) => {
    b.onclick = async () => {
      const next = b.dataset.defmode === 'mirror' ? 'mirror' : 'extend';
      const curCard = cardOf(c.id) || c;
      const prev = curCard.default_display_mode === 'mirror' ? 'mirror' : 'extend';
      if (next === prev) return;
      paintDefDisp(next);
      try {
        const r = await invoke('set_default_display_mode', { id: c.id, mode: next });
        const saved = (r && (r.default_display_mode === 'mirror' || r.default_display_mode === 'extend'))
          ? r.default_display_mode
          : next;
        c.default_display_mode = saved;
        const latest = cardOf(c.id);
        if (latest) latest.default_display_mode = saved;
        paintDefDisp(saved);
        toast(saved === 'mirror'
          ? T('已设为默认复制主屏，下次连接生效', 'Default set to Mirror — applies on next connect')
          : T('已设为默认扩展屏，下次连接生效', 'Default set to Extend — applies on next connect'));
      } catch (e) {
        paintDefDisp(prev);
        toast(msg(e));
      }
    };
  });
  if (q('#sw444')) q('#sw444').onclick = async () => {
    const on = !c.chroma444;
    q('#sw444').classList.toggle('on', on);
    try {
      await invoke('set_mac_chroma444', { id: c.id, chroma444: on });
      c.chroma444 = on;
      const cur = cardOf(c.id);
      if (cur) cur.chroma444 = on;
      toast(on ? T('已开启文字锐利模式', 'Sharp Text Mode enabled') : T('已关闭文字锐利模式', 'Sharp Text Mode disabled'));
    } catch (e) {
      toast(msg(e));
      q('#sw444').classList.toggle('on', !on);
    }
  };
  q('#rename').onclick = async () => {
    close();
    const name = await alertBox({ title: T('名称', 'Name'), input: { value: c.name, placeholder: T('比如：书房电脑', 'e.g. Studio PC') }, buttons: [{ text: T('取消', 'Cancel'), value: null }, { text: T('保存', 'Save'), value: 'input', bold: true }], row: true });
    if (name == null || !name.trim() || name.trim() === c.name) return;
    try { await withBusy(c.id, T('保存中', 'Saving'), () => invoke('rename', { id: c.id, name: name.trim() })); toast(T('已改名', 'Renamed')); } catch (e) { toast(msg(e)); }
  };
  if (q('#recovery')) q('#recovery').onclick = () => { close(); showRecovery(c); };
  // 显示大小：Mac 端换档要几秒（失败时会重建虚拟屏），以 Mac 报回的实际档位为准（AFAR-003）
  const paintScale = (key) => $layer.querySelectorAll('[data-scale]').forEach((x) => x.classList.toggle('on', x.dataset.scale === key));
  $layer.querySelectorAll('[data-scale]').forEach((b) => {
    b.onclick = async () => {
      const key = b.dataset.scale;
      if (key === (cardOf(c.id) || c).scale) return;
      paintScale(key);
      toast(T('正在调整显示大小…', 'Updating display scale…'));
      try { await invoke('set_scale', { id: c.id, key }); } catch (e) { toast(msg(e)); paintScale((cardOf(c.id) || c).scale); return; }
      // Mac 端可能要重建虚拟屏、再替随航屏对一次尺寸，切不成还会自动回到"默认"：最多等 60 秒。
      // v0.4.2 起的 Mac 报"正在换"（scale_busy），以它报"换完了"为准；更早的 Mac 没有这个字段，按老规矩：
      // 档位对上算成功，出现错误算失败。头几次可能读到 Mac 还没开始换时的旧状态，不能当成失败
      const busyAware = verAtLeast((cardOf(c.id) || c).version, '0.4.2');
      let x = c;
      for (let i = 0; i < 40; i++) {
        await sleep(1500);
        await refreshOne(c.id);
        x = cardOf(c.id);
        if (!x) return;
        if (busyAware) {
          if (x.scale_busy) continue;
          if (x.scale === key && !x.scale_error) return toast(T('已调整显示大小', 'Display scale updated'));
          if (!x.scale_error && i < 3) continue; // 还没开始换
          break;
        }
        if (x.scale === key) return toast(T('已调整显示大小', 'Display scale updated'));
        if (x.scale_error) break;
      }
      paintScale(x.scale);
      toast(
        x.scale_busy
          ? T(`${hostZh}还在调整显示大小，稍后再看`, `${hostEn} is still updating display scale — check back in a moment`)
          : trNote(x.scale_error) || T('没能调整显示大小，已保持原来的大小', 'Could not change display scale — kept previous setting'),
        4000
      );
    };
  });
  if (q('#disc')) q('#disc').onclick = async () => {
    close();
    await disconnectCard(c.id);
  };
  if (q('#kb')) q('#kb').onclick = () => { close(); keyboardSetup(c); };
  // Mac 自己连上随航（没经过"交键盘"提示）时，在这里手动交 / 还
  if (q('#kbnow')) q('#kbnow').onclick = async () => {
    close();
    const give = !c.keyboard.connected;
    try { await invoke('keyboard', { id: c.id, action: give ? 'take' : 'release_now', address: null, auto: null }); } catch (e) { return toast(msg(e)); }
    toast(
      give
        ? T(`下拉控制中心 › 长按蓝牙 › 点"${kbName(c)}"断开，Mac 会在 60 秒内接上`, `Open Control Center › Long-press Bluetooth › Tap "${kbName(c)}" to disconnect. Mac will connect within 60s.`)
        : T(`Mac 已松开：下拉控制中心 › 长按蓝牙 › 点"${kbName(c)}"连回 iPad`, `Mac released it: Open Control Center › Long-press Bluetooth › Tap "${kbName(c)}" to reconnect to iPad.`),
      6000
    );
    setTimeout(() => refreshOne(c.id), 3000);
  };
  if (q('#kbauto')) q('#kbauto').onclick = async () => {
    const on = !c.keyboard_auto;
    q('#kbauto').classList.toggle('on', on);
    kbQuiet.set(c.id, false); // 重新开关一次，连接前的说明会再出现
    try { await invoke('keyboard', { id: c.id, action: 'auto', address: null, auto: on }); c.keyboard_auto = on; toast(on ? T('已打开：用随航时把键盘交给 Mac', 'Enabled: hand over keyboard to Mac on Sidecar') : T('已关闭：键盘一直留在 iPad', 'Disabled: keep keyboard on iPad')); refreshOne(c.id); } catch (e) { toast(msg(e)); q('#kbauto').classList.toggle('on', !on); }
  };
  if (q('#pw')) q('#pw').onclick = () => { close(); askPassword(c, T('电脑上改过登录密码后，在这里更新。', 'Update this if you changed your PC login password.')); };
  q('#repair').onclick = () => { close(); startFlow('repair', c); };
  q('#restart').onclick = async () => {
    close();
    // 和苹果菜单"重新启动…"一样可以选"登录时重新打开窗口"；记住上次的选择（默认不勾）
    let last = false;
    try { last = localStorage.getItem('afar.reopen.' + c.id) === '1'; } catch (_) { /* 没有存储也能用 */ }
    const check = isMac ? { label: T('登录时重新打开窗口', 'Reopen windows when logging back in'), value: last } : null;
    const ok = await alertBox({
      title: T(`重启"${c.name}"？`, `Restart "${c.name}"?`),
      check,
      message: isMac
        ? T(
          '和在 Mac 上点苹果菜单 › 重新启动一样：各程序正常退出，有没保存的文件会先在 Mac 上问你，可能拦下这次重启。当前设备不受影响。\n' + (c.filevault
            ? '开着 FileVault：重启后卡片显示"等待解锁"，点一下远程解锁，然后需在 Mac 上登录一次。'
            : c.auto_login ? '重启后会自动登录，并自动连回。' : '重启后需在电脑上登录一次（可在"断电恢复"里设置免登录）。'),
          'Just like Apple Menu › Restart: apps quit normally and unsaved documents may prompt before restarting. This device is unaffected.\n' + (c.filevault
            ? 'FileVault is on: after reboot, tap the card to unlock remotely, then sign in once on your Mac.'
            : c.auto_login ? 'Your Mac will log back in and reconnect automatically.' : 'You will need to sign in once on your PC (configure hands-free boot under Power Recovery).')
        )
        : T('电脑将正常重启，未保存的文档可能会提示保存。当前设备不受影响。', 'Your PC will restart normally. Unsaved documents may prompt before restarting. This device is unaffected.'),
      buttons: [{ text: T('取消', 'Cancel'), value: false }, { text: T('重启', 'Restart'), value: true, danger: true }], row: true,
    });
    if (!ok) return;
    if (check) { try { localStorage.setItem('afar.reopen.' + c.id, check.value ? '1' : '0'); } catch (_) { /* 忽略 */ } }
    try { await invoke('restart', { id: c.id, reopen: !!(check && check.value) }); toast(T('正在重启…', 'Restarting…')); } catch (e) { return toast(msg(e)); }
    // 重启不了时电脑会报原因（Mac 最常见：没允许控制 System Events），不能让用户干等
    const done = await pollUntil(c.id, (x) => x.restart_error || !['online', 'showing', 'connecting'].includes(x.state), 30000);
    const x = cardOf(c.id);
    if (x && x.restart_error) return restartBlocked(x);
    if (!done) alertBox({
      title: T(`${hostZh}没有重启`, `${hostEn} Did Not Restart`),
      message: isMac
        ? T(
          '30 秒里 Mac 一直在线。常见原因：Mac 上有程序没保存的文件，正在问要不要保存（重启被它拦下）；或者弹出了授权框。请在 Mac 桌面处理后再试。',
          'Your Mac stayed online for 30 seconds. An app may have unsaved changes blocking restart, or a permission prompt is waiting on screen. Check your Mac desktop and try again.'
        )
        : T('30 秒里电脑一直在线。可能有未保存的文档或系统提示拦下了重启，请在电脑桌面上查看后再试。', 'Your PC stayed online for 30 seconds. An app or system prompt may be blocking restart. Check your PC desktop and try again.'),
      buttons: [{ text: T('好', 'OK') }],
    });
  };
  q('#remove').onclick = async () => {
    close();
    const ok = await alertBox({
      title: T(`删除"${c.name}"？`, `Remove "${c.name}"?`),
      message: c.password_saved
        ? T('会在电脑上取消配对，并删掉本机保存的密码。以后要用需重新添加。', 'This unpairs from this PC and deletes the saved password on this device. You will need to pair again to reconnect.')
        : T('会在电脑上取消配对。以后要用需重新添加。', 'This unpairs from this PC. You will need to pair again to reconnect.'),
      buttons: [{ text: T('取消', 'Cancel'), value: false }, { text: T('删除', 'Remove'), value: true, danger: true }], row: true,
    });
    if (!ok) return;
    try { await invoke('remove', { id: c.id }); } catch (e) { toast(msg(e)); }
    await refresh();
    if (!S.cards.length) startFlow('onboard');
  };
}

// ───────── 蓝牙键盘（可选功能，默认关）─────────
// iPad 上的 App 断不开系统蓝牙设备，所以要用户在控制中心点一下；Mac 端随航连上后 60 秒内自动接管，断开后自动松开。
const kbName = (c) => (c.keyboard && c.keyboard.name) || T('键盘', 'Keyboard');

// "交键盘"的说明看过、选了以后不再提示（只存在这台 iPad 上；读写失败就当没存）
const kbQuiet = {
  get(id) { try { return localStorage.getItem('afar.kbquiet.' + id) === '1'; } catch (_) { return false; } },
  set(id, v) { try { v ? localStorage.setItem('afar.kbquiet.' + id, '1') : localStorage.removeItem('afar.kbquiet.' + id); } catch (_) { /* 忽略 */ } },
};

// 连接前：开着"交给 Mac"时先提示把键盘从 iPad 断开。
// 返回 false = 取消连接；'go' = 连接并让 Mac 接管键盘；'skip' = 连接，键盘留在 iPad；true = 没开这个功能
async function keyboardHandover(c) {
  if (!c.keyboard || !c.keyboard_auto) return true;
  if (c.keyboard.connected || kbQuiet.get(c.id)) return 'go';
  const v = await alertBox({
    title: T('把键盘交给 Mac', 'Hand Over Keyboard to Mac'), long: true,
    message: T(
      `下拉控制中心 › 长按蓝牙 › 点"${kbName(c)}"断开。\n连上随航后 60 秒内，Mac 会自动接上它，随航画面里就有指针了。\n\n（也可以连上后在随航画面里再下拉控制中心断开。）`,
      `Open Control Center › Long-press Bluetooth › Tap "${kbName(c)}" to disconnect.\nWithin 60s of connecting Sidecar, your Mac will connect to it automatically so you get a native cursor.\n\n(You can also disconnect it from Control Center after Sidecar opens.)`
    ),
    buttons: [
      { text: T('好，连接', 'Connect'), value: 'go', bold: true },
      { text: T('连接，以后不再提示', 'Connect & Don’t Ask Again'), value: 'quiet' },
      { text: T('这次键盘留在 iPad', 'Keep on iPad This Time'), value: 'skip' },
      { text: T('取消', 'Cancel'), value: null },
    ],
  });
  if (v === 'quiet') { kbQuiet.set(c.id, true); return 'go'; }
  return v === null ? false : v;
}

// 断开随航后：Mac 已松开键盘，提示连回 iPad
function keyboardBack(c) {
  if (!c.keyboard || !c.keyboard_released) return;
  // 同一次断开只提示一次
  if (S.kbBackAt[c.id] && Date.now() - S.kbBackAt[c.id] < 30000) return;
  S.kbBackAt[c.id] = Date.now();
  toast(T(`键盘已还给 iPad：下拉控制中心 › 长按蓝牙 › 点"${kbName(c)}"连回`, `Keyboard returned to iPad: Open Control Center › Long-press Bluetooth › Tap "${kbName(c)}" to reconnect`), 6000);
}

// 选键盘：列出 Mac 上已配对的蓝牙外设
async function keyboardSetup(c) {
  let list;
  try { list = await invoke('keyboards', { id: c.id }); } catch (e) {
    // 没有蓝牙权限时列表是空的，不能让用户以为"没配对"
    return alertBox({ title: T('读不到 Mac 的蓝牙设备', 'Cannot Read Mac Bluetooth Devices'), message: msg(e), buttons: [{ text: T('好', 'OK') }] });
  }
  const usable = list.filter((k) => !k.ble);
  const v = await alertBox({
    title: T('蓝牙键盘', 'Bluetooth Keyboard'), long: !usable.length,
    message: usable.length
      ? T('选你的蓝牙键盘（只列出 Mac 上已配对的）。打开"交给 Mac"后，用随航时键盘和触控板会接到 Mac 上，随航画面里就有指针。', 'Choose your Bluetooth keyboard (showing devices paired with this Mac). When Handover is on, your keyboard and trackpad connect to the Mac during Sidecar.')
      : T('没有找到能交接的蓝牙键盘。\n• 还没在 Mac 上配对过：点"配对新键盘"。\n• 标着"不支持"的是低功耗蓝牙（BLE）键盘：Mac 松不开它，Afar 没法交接。键盘上有 1/2/3 这类切换设备的键的话，直接按它切换。\n（带触控板的键盘是一个设备；键盘和触控板分开的，选触控板才有指针。）', 'No compatible Bluetooth keyboards found.\n• Not paired with this Mac yet: tap "Pair New Keyboard".\n• Keyboards marked "Unsupported" use BLE — macOS cannot cleanly release them for handover. If your keyboard has host-switch keys (1/2/3), use those instead.\n(Combo keyboard-trackpads appear as one device; if separate, pick the trackpad for pointer support.)'),
    buttons: [
      ...list.map((k, i) => k.ble
        ? { text: k.name + T('（低功耗蓝牙，不支持）', ' (BLE — Unsupported)'), value: 'b' + i }
        : { text: k.name + (c.keyboard && c.keyboard.address === k.address ? ' ✓' : ''), value: 'k' + i }),
      { text: T('配对新键盘', 'Pair New Keyboard'), value: 'new', bold: !usable.length },
      { text: T('在 Mac 的设置里手动配对', 'Pair Manually in Mac Settings'), value: 'pair' },
      ...(c.keyboard ? [{ text: T('不使用蓝牙键盘', 'Disable Bluetooth Keyboard'), value: 'none' }] : []),
      { text: T('取消', 'Cancel'), value: null },
    ],
  });
  if (v === 'pair') return keyboardPairHelp(c);
  if (v === 'new') return keyboardPair(c);
  if (v === 'none') {
    try { await invoke('keyboard', { id: c.id, action: 'set', address: '', auto: null }); toast(T('已不使用蓝牙键盘', 'Bluetooth keyboard disabled')); refreshOne(c.id); } catch (e) { toast(msg(e)); }
    return;
  }
  if (!v) return;
  if (v[0] === 'b') {
    await alertBox({
      title: T('这块键盘用不了交接', 'Handover Not Supported'), long: true, buttons: [{ text: T('好', 'OK') }],
      message: T(
        `"${list[+v.slice(1)].name}"是低功耗蓝牙（BLE）键盘：Mac 让它断开时系统说成功，实际还连着，所以 Afar 没法把它在 Mac 和 iPad 之间交接。\n键盘上有 1/2/3 这类切换设备的键的话，按它切换；没有的话这块键盘只能固定给一台设备用。`,
        `"${list[+v.slice(1)].name}" uses Bluetooth Low Energy (BLE). macOS cannot reliably release BLE keyboards, so Afar cannot hand it off between Mac and iPad.\nIf your keyboard has host-switch keys (1/2/3), use those to switch devices.`
      ),
    });
    return keyboardSetup(c);
  }
  const k = list[+v.slice(1)];
  try { await invoke('keyboard', { id: c.id, action: 'set', address: k.address, auto: null }); } catch (e) { return toast(msg(e)); }
  return askAuto(c, k);
}

// 选好键盘后：问要不要打开"用随航时交给 Mac"
async function askAuto(c, k) {
  const on = await alertBox({
    title: T('用随航时把键盘交给 Mac？', 'Hand Over Keyboard on Sidecar?'),
    message: T(
      `打开后：每次连接前提示你在 iPad 控制中心断开"${k.name}"，Mac 自动接上；断开随航后 Mac 自动松开，你再在控制中心点一下连回 iPad。\n以后可以在 ··· 里随时关掉。`,
      `When enabled, Afar prompts you to disconnect "${k.name}" in Control Center before connecting so your Mac takes over, and releases it when Sidecar ends.\nYou can change this anytime in ··· Settings.`
    ),
    buttons: [{ text: T('打开', 'Enable'), value: true, bold: true }, { text: T('先不用', 'Not Now'), value: false }], row: true,
  });
  try { await invoke('keyboard', { id: c.id, action: 'auto', address: null, auto: !!on }); } catch (e) { toast(msg(e)); }
  refreshOne(c.id);
}

// 在 App 里配对新键盘：Mac 搜索处在配对模式的外设 → 点一下配对 → 需要时显示要在键盘上输入的数字
async function keyboardPair(c) {
  const kb = (cmd, address) => invoke('keyboard', { id: c.id, action: cmd, address: address || null, auto: null });
  const go = await alertBox({
    title: T('配对新键盘', 'Pair New Keyboard'), long: true,
    message: T(
      '1. 让键盘进入配对模式：长按键盘上的蓝牙键或配对键，直到指示灯快闪。\n2. 点"开始搜索"，Mac 会找到它。\n\n只需要做这一次。',
      '1. Put your keyboard into pairing mode (hold its Bluetooth/pairing key until the LED blinks rapidly).\n2. Tap "Start Search" so your Mac can discover it.\n\nYou only need to do this once.'
    ),
    buttons: [{ text: T('开始搜索', 'Start Search'), value: true, bold: true }, { text: T('取消', 'Cancel'), value: false }], row: true,
  });
  if (!go) return;
  try { await kb('pair_search'); } catch (e) { return toast(msg(e)); }
  let picked = null;
  let closed = false;
  const box = () => $layer.querySelector('#pairbox');
  const stop = async () => { closed = true; $layer.innerHTML = ''; try { await kb('pair_cancel'); } catch (_) { /* 忽略 */ } };
  const paint = (p) => {
    const st = p ? p.stage : 'searching';
    const found = (p && p.found) || [];
    const name = (found.find((k) => k.address === (p && p.address)) || {}).name || T('键盘', 'Keyboard');
    let body = '';
    let btns = '';
    if (st === 'searching' || st === 'searched') {
      body = found.length
        ? T('点你的键盘开始配对：', 'Tap your keyboard to pair:')
        : st === 'searching'
          ? `<span class="spin"></span> ${T('正在搜索附近处在配对模式的键盘…', 'Searching for nearby keyboards in pairing mode…')}`
          : T('没搜到。确认键盘指示灯在快闪，再搜一次。<br>Mac 的蓝牙设置里能搜到、这里搜不到：它是低功耗蓝牙（BLE）键盘，Afar 暂时用不了。', 'No keyboards found. Make sure the pairing LED is blinking rapidly and try again.<br>If it appears in Mac Bluetooth settings but not here, it is a BLE keyboard which Afar does not support for handover.');
      btns = found.map((k, i) => `<button data-p="${i}" class="bold">${esc(k.name)}</button>`).join('')
        + (st === 'searched' ? `<button data-act="again">${T('再搜一次', 'Search Again')}</button>` : '');
    } else if (st === 'pairing') {
      body = p.code
        ? `${T('在键盘上输入下面的数字，然后按回车：', 'Type these digits on the keyboard, then press Return:')}<div class="bigcode">${esc(p.code)}</div>`
        : `<span class="spin"></span> ${T(`正在和"${esc(name)}"配对…`, `Pairing with "${esc(name)}"…`)}`;
    } else if (st === 'failed') {
      body = esc(trNote(p.message) || T('配对没成功', 'Pairing failed'));
      btns = `<button data-act="again" class="bold">${T('再试一次', 'Try Again')}</button>`;
    }
    btns += `<button data-act="cancel">${T('取消', 'Cancel')}</button>`;
    $layer.innerHTML = `<div class="dim"><div class="alert long" role="alertdialog" id="pairbox">
      <div class="t">${T('配对新键盘', 'Pair New Keyboard')}</div><div class="m">${body}</div><div class="a">${btns}</div></div></div>`;
    $layer.querySelectorAll('[data-p]').forEach((b) => {
      b.onclick = async () => { picked = found[+b.dataset.p]; try { await kb('pair', picked.address); } catch (e) { toast(msg(e)); } };
    });
    $layer.querySelectorAll('[data-act]').forEach((b) => {
      b.onclick = async () => {
        if (b.dataset.act === 'cancel') return stop();
        try { await kb('pair_search'); } catch (e) { toast(msg(e)); }
      };
    });
  };
  paint(null);
  let last = '';
  for (let i = 0; i < 200 && !closed; i++) {
    await sleep(1200);
    if (closed || !box()) break;
    await refreshOne(c.id);
    const x = cardOf(c.id);
    const p = x && x.keyboard_pair;
    if (p && p.stage === 'done') {
      $layer.innerHTML = '';
      try { await kb('pair_cancel'); } catch (_) { /* 只是清掉进度 */ }
      const k = (x.keyboard && x.keyboard.address === p.address) ? x.keyboard : (p.found.find((f) => f.address === p.address) || { name: T('键盘', 'Keyboard') });
      // 配对完键盘连在 Mac 上：先让 Mac 松开，否则 iPad 一定连不回，会误以为键盘不兼容
      toast(T('配对成功，正在让 Mac 松开键盘…', 'Paired — releasing keyboard from Mac…'), 4000);
      try { await kb('release_now'); } catch (_) { /* 下面按实际状态提示 */ }
      await sleep(3500);
      await refreshOne(c.id);
      // 以 Mac 报回的实际状态为准：没松开就不能让用户去验证（否则连不回会误判键盘不兼容）
      const held = (cardOf(c.id) || {}).keyboard;
      const verify = T(
        '在 iPad 控制中心长按蓝牙，点它看能不能连回 iPad：\n· 能连回：这块键盘能同时记住两台设备，可以自动切换。\n· 连不回（要重新配对）：这块键盘只能记住一台，用不了自动切换。',
        'Long-press Bluetooth in iPad Control Center and tap it to check if it reconnects:\n• Reconnects: this keyboard remembers both hosts and supports handover.\n• Requires re-pairing: this keyboard only remembers one host and cannot hand over.'
      );
      await alertBox({
        title: T(`已配对"${k.name}"`, `Paired "${k.name}"`), long: true,
        message: held && held.connected
          ? T(`Mac 还没松开它。请先在 Mac 的 系统设置 › 蓝牙 里点它"断开连接"，然后再验证：\n\n${verify}`, `Your Mac has not released it yet. Disconnect it in System Settings › Bluetooth on Mac, then verify:\n\n${verify}`)
          : T(`Mac 已经松开它。先别按键盘上的键（有的键盘一按就连回 Mac）。\n\n现在${verify}`, `Your Mac released it. Do not press any keys yet (some keyboards immediately reconnect to Mac).\n\nNow ${verify}`),
        buttons: [{ text: T('好', 'OK') }],
      });
      return askAuto(cardOf(c.id) || c, k);
    }
    const key = JSON.stringify(p);
    if (key !== last && box()) { last = key; paint(p); }
  }
  if (!closed && box()) stop();
}

async function keyboardPairHelp(c) {
  const v = await alertBox({
    title: T('在 Mac 上配对蓝牙键盘', 'Pair Keyboard in Mac Settings'), long: true,
    message: T(
      '1. 先连上随航（这样能在 iPad 上看到 Mac 桌面）。\n2. 让键盘进入配对模式（一般是长按键盘上的蓝牙键或配对键，指示灯快闪）。\n3. 在 Mac 上打开 系统设置 › 蓝牙，在"附近的设备"里点这块键盘的"连接"，按提示在键盘上输数字并回车。\n4. 回到这里选它。\n\n注意：有的键盘只能记住一台设备，配对 Mac 后 iPad 那边要重新配对，这种键盘用不了自动切换。',
      '1. Connect Sidecar first so you can view your Mac desktop.\n2. Put your keyboard into pairing mode (blinking LED).\n3. On Mac, open System Settings › Bluetooth, click Connect under Nearby Devices, and enter any pairing code on the keyboard.\n4. Return here to select it.\n\nNote: Keyboards that only remember one host cannot auto-switch.'
    ),
    buttons: [{ text: T('在 Mac 上打开蓝牙设置', 'Open Bluetooth Settings on Mac'), value: 'open', bold: true }, { text: T('好', 'OK'), value: null }],
  });
  if (v === 'open') {
    try { await invoke('keyboard', { id: c.id, action: 'open_settings', address: null, auto: null }); toast(T('已在 Mac 上打开蓝牙设置，在随航画面里操作', 'Opened Bluetooth Settings on your Mac')); } catch (e) { toast(msg(e)); }
  }
}

function restartBlocked(c) {
  if (!isMacHost(c)) {
    return alertBox({
      title: T('电脑没有重启', 'PC Did Not Restart'), long: true,
      message: T(
        `${c.restart_error}。\n\n请检查电脑桌面是否有未保存的文档或系统确认提示，然后重试。`,
        `${trNote(c.restart_error)}.\n\nCheck your PC desktop for unsaved documents or system prompts, then try again.`
      ),
      buttons: [{ text: T('好', 'OK') }],
    });
  }
  return alertBox({
    title: T('Mac 没有重启', 'Mac Did Not Restart'), long: true,
    message: T(
      `${c.restart_error}。\n\n在 Mac 上：系统设置 › 隐私与安全 › 自动化 › afar-agent，打开"System Events"，再重启一次。`,
      `${trNote(c.restart_error)}.\n\nOn your Mac: System Settings › Privacy & Security › Automation › afar-agent › Enable "System Events", then try restarting again.`
    ),
    buttons: [{ text: T('好', 'OK') }],
  });
}

// 首次设置的教程（实机截图收齐后逐步配图，见 TEST-REQUEST-2026-11-09-screenshots.md）
// 电脑端下载地址：官网建好后填上（填了会写进给 AI 的提示词里）
const DOWNLOAD_URL = 'https://github.com/dm-mdz/afar/releases/latest';

// 给电脑上的 AI 助手（Claude、ChatGPT 等能操作电脑的）的提示词：让它按本机系统替用户装好电脑端。不让 AI 代输密码。
function aiInstallPrompt() {
  if (!isZh()) {
    return [
      'Please help me install Afar on this PC (Windows / Linux / macOS) so I can remotely control or extend this PC’s desktop. Follow these steps in order and report each result:',
      `1. Detect this PC’s OS and architecture, then download the matching latest installer from ${DOWNLOAD_URL} (Windows: .exe, Linux: .deb, macOS: .dmg); if a recent one is already in Downloads, use it.`,
      '2. Install Afar for this OS (Windows: run the .exe installer; Linux: install the .deb package; macOS: mount the .dmg, copy Afar.app into /Applications replacing any older version, and eject the .dmg).',
      '3. Launch Afar.',
      '4. Remind me to click Allow if the system firewall asks about incoming network connections.',
      '5. Walk me through initial setup and screen/input permissions; let me type any administrator password myself — never type passwords for me.',
      '6. Confirm the Afar icon appears in the system tray or menu bar, and show me how to open "Pair New Device…" for the 6-digit pairing code.',
      S.caps.is_desktop
        ? 'Also verify both computers are on the same local network / Wi-Fi.'
        : 'Also verify both devices are on the same local network / Wi-Fi (if using Mac Pro Draw / Sidecar mode with an iPad, also check same Apple Account, Bluetooth, and Handoff).',
    ].join('\n');
  }
  const from = DOWNLOAD_URL ? `从 ${DOWNLOAD_URL} 下载` : '从 Afar 官网下载';
  return [
    '请帮我在这台电脑（Windows / Linux / Mac）上装好 Afar 电脑端，以便从另一台设备远程控屏或扩展屏幕。按顺序做，每步做完告诉我结果：',
    `1. 先识别本机操作系统和架构，${from}对应的最新安装包（Windows 选 .exe，Linux 选 .deb，Mac 选 .dmg）；如果"下载"文件夹里已经有最新版，就直接用。`,
    '2. 按本机系统完成安装（Windows 运行 .exe 安装向导；Linux 安装 .deb 包；Mac 打开 .dmg 把 Afar.app 复制到"应用程序"替换旧版后推出 dmg）。',
    '3. 启动 Afar。',
    '4. 系统防火墙询问"是否允许传入网络连接"或弹出放行提示时，提醒我点"允许"。',
    '5. 带我完成初始设置及所需的录屏/输入权限；要输管理员密码或系统授权的地方让我自己操作，不要替我输任何密码。',
    '6. 最后确认系统托盘或顶部菜单栏里出现 Afar 图标，告诉我点它里面的"配对新设备…"就能看到 6 位配对码。',
    S.caps.is_desktop
      ? '另外帮我检查：两台电脑连在同一个局域网 / Wi-Fi。'
      : '另外帮我检查：两台设备连在同一个局域网 / Wi-Fi（如果还要在 iPad 上用 Mac 原生随航画板模式，再检查同一 Apple 账户、蓝牙和接力）。',
  ].join('\n');
}

async function copyText(t) {
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) { await navigator.clipboard.writeText(t); return true; }
  } catch (_) { /* 退回下面的做法 */ }
  const ta = document.createElement('textarea');
  ta.value = t;
  ta.setAttribute('readonly', '');
  ta.style.cssText = 'position:fixed;top:0;left:0;opacity:0';
  document.body.appendChild(ta);
  ta.select();
  ta.setSelectionRange(0, t.length);
  let ok = false;
  try { ok = document.execCommand('copy'); } catch (_) { ok = false; }
  ta.remove();
  return ok;
}

async function showAiInstall() {
  const text = aiInstallPrompt();
  let copied = null;
  const go = await alertBox({
    title: T('用 AI 一键装好电脑端', 'Install PC App with AI'), long: true,
    message: T(
      `把下面这段话复制给目标电脑（Windows / Linux / Mac）上能操作电脑的 AI 助手（比如 Claude、ChatGPT 等），它会自动识别系统并一步步替你装好。\n\n${text}`,
      `Copy this prompt and paste it into an AI assistant on your target PC (Windows / Linux / macOS, such as Claude or ChatGPT) to detect the OS and install Afar step by step.\n\n${text}`
    ),
    buttons: [{ text: T('关闭', 'Close'), value: false }, { text: T('复制提示词', 'Copy Prompt'), value: true, bold: true, onTap: () => { copied = copyText(text); } }],
    row: true,
  });
  if (!go) return;
  const ok = await copied;
  await alertBox({
    title: ok ? T('已复制', 'Copied') : T('没能复制', 'Copy Failed'),
    message: ok
      ? T('到目标电脑上打开 AI 助手，粘贴发送即可。装好后回到这里点"已装好，下一步"。', 'Paste this into an AI assistant on your target PC. Once installed, return here and tap "Installed, Next".')
      : T('请长按上一页的文字手动选中复制。', 'Please select and copy the text manually.'),
  });
}

function showSetupGuide() {
  return alertBox({
    title: T('开始前要设好的几项', 'Before You Begin'), long: true,
    message: S.caps.is_desktop
      ? T(
        '1. 同一局域网：目标电脑（Windows / Linux / Mac）与本机连同一个局域网或 Wi-Fi。\n2. 防火墙放行：首次运行 Afar 遇到系统防火墙询问"是否允许传入网络连接"时，请点"允许"。\n3. 系统权限：在目标电脑上按提示开启屏幕录制与输入控制权限。',
        '1. Same network: Connect your target PC (Windows / Linux / macOS) and this computer to the same local network or Wi-Fi.\n2. Firewall: Click "Allow" when the OS firewall asks about incoming network connections for Afar.\n3. System permissions: Grant screen capture and input control permissions on the target PC when prompted.'
      )
      : T(
        '1. 同一局域网：目标电脑（Windows / Linux / Mac）与本机连同一个局域网或 Wi-Fi（iPad 也支持 USB-C 直连）。\n2. 防火墙放行：首次运行 Afar 遇到系统防火墙询问"是否允许传入网络连接"时，请点"允许"。\n3. 本地网络与系统权限：iPad 若未自动发现电脑，请到 iPad 设置 › 隐私与安全性 › 本地网络 中打开 Afar；目标电脑按提示开启录屏与输入权限。\n4. 仅 Mac 原生随航画板模式（可选）：需要 Mac 和 iPad 登录同一个 Apple 账户、开启蓝牙与接力，并保持在 10 米以内。',
        '1. Same network: Connect your target PC (Windows / Linux / macOS) and this device to the same local network or Wi-Fi (iPad also supports direct USB-C).\n2. Firewall: Click "Allow" when the OS firewall asks about incoming network connections for Afar.\n3. Local Network & permissions: If iPad does not discover your PC automatically, enable Afar under iPad Settings › Privacy & Security › Local Network; grant screen capture and input permissions on the target PC when prompted.\n4. Mac Pro Draw / Sidecar mode only (optional): Sign in to the same Apple Account on Mac and iPad with Bluetooth and Handoff enabled within 10 meters.'
      ),
    buttons: [{ text: T('好', 'OK') }],
  });
}

async function askPassword(c, message, after) {
  let note = message || '';
  for (;;) {
    const pw = await alertBox({
      title: T(`"${c.name}" 的登录密码`, `Login Password for "${c.name}"`),
      message: note,
      input: { type: 'password', placeholder: T('电脑登录密码', 'PC login password') },
      buttons: [{ text: T('取消', 'Cancel'), value: null }, { text: T('验证', 'Verify'), value: 'input', bold: true }], row: true,
    });
    if (pw == null) return false;
    try {
      await withBusy(c.id, T('验证中', 'Verifying'), () => invoke('set_password', { id: c.id, password: pw }));
      toast(T('密码已更新', 'Password updated'));
      if (after) after();
      return true;
    } catch (e) {
      note = msg(e);
      if (e && e.code === 'offline') return alertBox({ title: T('连不上这台电脑', 'Cannot Reach This PC'), message: T('更新密码需要电脑开着并运行 Afar。', 'Your PC must be awake and running Afar to update the password.'), buttons: [{ text: T('好', 'OK') }] });
    }
  }
}

// ───────── 弹窗 ─────────
function alertBox({ title, message, pic, input, check, buttons, row, long }) {
  // 没给按钮就是一个"好"：下面点按处理也要用同一份（以前用 buttons[i]，没给按钮时点"好"会报错、关不掉）
  const list = buttons || [{ text: T('好', 'OK') }];
  return new Promise((resolve) => {
    const btns = list.map((b, i) =>
      `<button data-i="${i}" class="${b.danger ? 'danger' : ''} ${b.bold ? 'bold' : ''}">${esc(b.text)}</button>`).join('');
    $layer.innerHTML = `<div class="dim"><div class="alert${long ? ' long' : ''}" role="alertdialog">
      <div class="t">${esc(title)}</div>
      ${pic ? `<div class="pic">${pic}</div>` : ''}
      ${message ? `<div class="m">${esc(message)}</div>` : ''}
      ${check ? `<label class="chk"><input type="checkbox" id="achk" ${check.value ? 'checked' : ''}><span>${esc(check.label)}</span></label>` : ''}
      ${input ? `<div class="in"><input class="field" id="ain" type="${input.type || 'text'}" placeholder="${esc(input.placeholder || '')}" value="${esc(input.value || '')}" autocomplete="off" autocapitalize="off" spellcheck="false"></div>` : ''}
      <div class="a ${row && list.length === 2 ? 'row' : ''}">${btns}</div>
    </div></div>`;
    const inp = $layer.querySelector('#ain');
    const finish = (b) => {
      // onTap 在点按的同一个事件里执行（复制到剪贴板必须这样，等 Promise 回来就不算用户操作了）
      if (b.onTap) b.onTap();
      // 勾选框的结果写回传进来的 check 对象（调用方关掉后读 check.value）
      if (check) check.value = $layer.querySelector('#achk').checked;
      const v = b.value === 'input' ? inp.value : b.value;
      $layer.innerHTML = '';
      resolve(v === undefined ? true : v);
    };
    $layer.querySelectorAll('.a button').forEach((el) => { el.onclick = () => finish(list[+el.dataset.i]); });
    if (inp) {
      setTimeout(() => inp.focus(), 50);
      inp.onkeydown = (e) => { if (e.key === 'Enter') { const b = list.find((x) => x.value === 'input'); if (b) finish(b); } };
    }
  });
}

// ───────── 引导 / 添加设备 / 重新配对 ─────────
// onboard：欢迎 → 安装 Mac 端 → 找 Mac → 配对码 → 密码；add：从"找 Mac"开始；repair：直接配对码
function startFlow(kind, card) {
  const steps = kind === 'onboard' ? ['welcome', 'install', 'find', 'code', 'password']
    : kind === 'add' ? ['find', 'code', 'password'] : ['code', 'password'];
  S.flow = { kind, steps, i: 0, addr: card ? card.addr : '', macName: card ? card.name : '', id: null, found: [], err: '' };
  S.view = 'flow';
  renderFlow();
}

async function endFlow() {
  S.flow = null;
  // 先拿到最新列表再切回主页，避免刚添加的卡片闪一下空白
  try { S.cards = await invoke('cards'); } catch (_) { /* 主页定时刷新会补上 */ }
  S.view = 'home';
  renderHome();
  enterHome();
}

function go(step) {
  const f = S.flow;
  f.i = f.steps.indexOf(step);
  f.err = '';
  renderFlow();
}

function renderFlow() {
  const f = S.flow;
  const step = f.steps[f.i];
  const dots = f.steps.length > 1 ? `<div class="dots">${f.steps.map((_, i) => `<i class="${i === f.i ? 'on' : ''}"></i>`).join('')}</div>` : '';
  const canClose = f.kind !== 'onboard' || S.cards.length > 0;
  const back = f.i > 0 ? `<button class="link" id="back">${T('‹ 上一步', '‹ Back')}</button>` : '<span></span>';
  const langBtn = `<button class="lang-btn" id="langbtn" aria-label="${T('切换语言', 'Switch language')}">${isZh() ? 'EN' : '中文'}</button>`;
  const top = `<div class="flow-top">${back}<div class="flow-right">${langBtn}${canClose ? `<button class="link" id="close">${T('关闭', 'Close')}</button>` : ''}</div></div>`;
  let body = '';
  switch (step) {
    case 'welcome':
      body = S.caps.is_desktop
        ? `${art('big-art', 'on')}<h2>${T('用这台电脑控制局域网设备', 'Control your computers from this PC')}</h2>
          <p>${T('支持 Mac、Windows 和 Linux，点一下即可低延迟远程控屏，自带音频与剪贴板同步。', 'Works with Mac, Windows, and Linux — click once for low-latency desktop control with audio and clipboard sync.')}</p>
          <button class="cta" id="next">${T('开始', 'Get Started')}</button>`
        : `${art('big-art', 'on')}<h2>${T('把 iPad 变成电脑的扩展屏', 'Turn your iPad into a display for your computer')}</h2>
          <p>${T('支持 Windows、Linux 和 Mac，不用接实体显示器。点一下，iPad 就显示电脑桌面，支持触控、键盘与 Apple Pencil。', 'Works with Windows, Linux, and Mac — no physical monitor needed. Tap once to bring your desktop to iPad with Touch, keyboard, and Apple Pencil support.')}</p>
          <button class="cta" id="next">${T('开始', 'Get Started')}</button>`;
      break;
    case 'install':
      body = `<h2>${T('先在电脑上装好 Afar', 'Install Afar on your computer')}</h2>
        <p>${S.caps.is_desktop
          ? T('在被控的 Windows、Linux 或 Mac 电脑上安装并运行 Afar，系统托盘或菜单栏会出现 Afar 图标。<br>确保目标电脑与本机连在同一局域网，并放行防火墙传入连接。', 'Install and run Afar on the target Windows, Linux, or Mac computer so the Afar icon appears in the system tray or menu bar.<br>Make sure both computers are on the same local network and allow incoming firewall connections.')
          : T('在 Windows、Linux 或 Mac 电脑上从 GitHub Releases 下载并安装 Afar，运行后系统托盘或菜单栏会出现 Afar 图标。<br>让电脑和 iPad 连同一个 Wi-Fi（或 USB-C 直连）；仅 Mac 原生随航画板模式需要同一 Apple 账户、蓝牙与接力。', 'Download and install Afar for Windows, Linux, or Mac from GitHub Releases so the Afar icon appears in your system tray or menu bar.<br>Connect both devices to the same Wi-Fi (or USB-C). Same Apple Account, Bluetooth, and Handoff are only required for Mac Pro Draw (Sidecar) mode.')}</p>
        <button class="cta" id="next">${T('已装好，下一步', 'Installed, Next')}</button>
        <button class="ghost" id="aiinstall">${T('用 AI 一键装好（复制提示词）', 'Install via AI Assistant (Copy Prompt)')}</button>
        <button class="ghost" id="howto">${T('不会设置？看教程', 'Setup Checklist')}</button>`;
      break;
    case 'find': {
      const list = f.found.length
        ? f.found.map((m, i) => {
          const self = isSelfTarget(m);
          return `<button class="found${self ? ' is-self' : ''}" data-f="${i}"${self ? ' disabled aria-disabled="true"' : ''}>${art()}<div><b>${esc(m.name)}</b><small>${esc(m.addr)}</small></div>${self ? `<span class="card-self-badge">${T('本机', 'This PC')}</span>` : ''}</button>`;
        }).join('')
        : `<p>${f.searching
          ? T('正在查找同一网络里的电脑…', 'Searching for computers on your network…')
          : S.caps.is_desktop
            ? T('没找到。请确认：① 目标电脑上 Afar 正在运行；② 目标电脑与本机连在同一局域网；③ 系统防火墙已放行 Afar。', 'No computer found. Check that: 1) Afar is running on the target computer; 2) both computers are on the same local network; 3) the firewall allows Afar.')
            : T('没找到。请确认：① 电脑上 Afar 在运行；② 两台设备连同一个 Wi-Fi；③ 允许了 Afar 使用"本地网络"——之前点过"不允许"的话，到 iPad 设置 › 隐私与安全 › 本地网络 里打开 Afar。', 'No computer found. Check that: 1) Afar is running on your computer; 2) both devices are on the same Wi-Fi; 3) Local Network access is enabled for Afar in iPad Settings › Privacy & Security › Local Network.')}</p>`;
      body = `<h2>${T('找到你的电脑', 'Find Your Computer')}</h2><p>${S.caps.is_desktop ? T('同一局域网下自动发现，点一下选择', 'Discovered automatically on the same network — click to select') : T('同一 Wi-Fi 下自动发现，点一下选择', 'Discovered automatically on the same Wi-Fi — tap to select')}</p>
        <div class="found-list">${list}</div>
        <div class="err">${esc(f.err)}</div>
        <button class="ghost" id="rescan">${T('重新查找', 'Search Again')}</button>
        <button class="ghost" id="manual">${T('找不到？手动输入地址', 'Enter Address Manually')}</button>`;
      break;
    }
    case 'code':
      body = `<h2>${T('输入配对码', 'Enter Pairing Code')}</h2><p>${S.caps.is_desktop
        ? T(`在 ${esc(f.macName || '目标电脑')} 的菜单栏或托盘点 Afar › 配对新设备…，输入出现的 6 位数字`, `On ${esc(f.macName || 'the target computer')}, click Afar › Pair New Device… in the menu bar or system tray and enter the 6-digit code`)
        : T(`在 ${esc(f.macName || '电脑')} 的菜单栏或托盘点 Afar › 配对新设备…，输入出现的 6 位数字`, `On ${esc(f.macName || 'your computer')}, click Afar › Pair New Device… in the menu bar or system tray and enter the 6-digit code`)}</p>
        <label class="code" id="codebox">${'<span></span>'.repeat(6)}
          <input id="code" inputmode="numeric" pattern="[0-9]*" maxlength="6" autocomplete="one-time-code" aria-label="${T('配对码', 'Pairing code')}"></label>
        <div class="err">${esc(f.err)}</div>`;
      break;
    case 'password':
      body = `<h2>${T('输入电脑登录密码', 'Enter PC Login Password')}</h2>
        <p>${T('只输这一次。断电重启后用于远程解锁这台电脑。加密保存在本机和电脑的密钥存储中，不上传。', 'Entered only once — used to remotely unlock this PC after a reboot. Stored encrypted locally only and never uploaded.')}</p>
        <input class="field" id="pw" type="password" placeholder="${T('电脑登录密码', 'PC login password')}" autocomplete="off">
        <div class="err">${esc(f.err)}</div>
        <button class="cta" id="next">${T('验证并完成', 'Verify & Finish')}</button>
        <p class="small">${T('输错会当场提示，不会进入下一步', 'Verified immediately with your PC before continuing')}</p>`;
      break;
  }
  $app.innerHTML = `<div class="flow">${top}<div class="ob">${body}</div>${dots}</div>`;
  if (step === 'welcome' && !S.splashed) pcAnimate($app.querySelector('.big-art'));
  const q = (s) => $app.querySelector(s);
  if (q('#back')) q('#back').onclick = () => { f.i -= 1; f.err = ''; renderFlow(); };
  if (q('#langbtn')) q('#langbtn').onclick = () => { toggleLang(); invoke('set_language', { use_zh: isZh() }).catch(() => {}); S.splashed = true; renderFlow(); };
  if (q('#close')) q('#close').onclick = endFlow;

  if (q('#howto')) q('#howto').onclick = showSetupGuide;
  if (q('#aiinstall')) q('#aiinstall').onclick = showAiInstall;
  if (step === 'welcome' || step === 'install') q('#next').onclick = () => { f.i += 1; renderFlow(); if (f.steps[f.i] === 'find') scan(); };
  if (step === 'find') {
    if (!f.scanned && !f.searching) scan();
    q('#rescan').onclick = scan;
    q('#manual').onclick = async () => {
      const a = await alertBox({
        title: T('输入电脑的地址', 'Enter Computer Address'),
        message: T('电脑的 IP 地址或主机名（Windows / Linux 在 Afar 状态窗顶部或网络设置可见，Mac 在系统设置 › Wi-Fi › 详细信息）', 'IP address or hostname of your PC (Windows / Linux: shown in Afar or network settings; macOS: System Settings › Wi-Fi › Details)'),
        input: { placeholder: T('例如 192.168.1.20', 'e.g. 192.168.1.20') },
        buttons: [{ text: T('取消', 'Cancel'), value: null }, { text: T('下一步', 'Next'), value: 'input', bold: true }], row: true,
      });
      if (a && a.trim()) { f.addr = a.trim(); f.macName = ''; go('code'); }
    };
    $app.querySelectorAll('[data-f]').forEach((b) => {
      b.onclick = () => {
        const m = f.found[+b.dataset.f];
        if (!m || isSelfTarget(m)) return;
        f.addr = m.addr; f.macName = m.name; go('code');
      };
    });
  }
  if (step === 'code') {
    const inp = q('#code');
    const boxes = $app.querySelectorAll('#codebox span');
    const paint = () => {
      const v = inp.value.replace(/\D/g, '').slice(0, 6);
      inp.value = v;
      boxes.forEach((b, i) => { b.textContent = v[i] || ''; b.classList.toggle('cur', i === v.length); });
      return v;
    };
    paint();
    setTimeout(() => inp.focus(), 80);
    inp.oninput = async () => {
      const v = paint();
      if (v.length < 6 || f.pairing) return;
      f.pairing = true;
      q('.err').textContent = T('正在配对…', 'Pairing…');
      try {
        const card = await invoke('pair', { addr: f.addr, code: v });
        f.id = card.id;
        f.macName = card.name;
        if (f.kind === 'repair' && card.state !== 'attention') { toast(T('已重新配对', 'Re-paired')); f.pairing = false; return endFlow(); }
        if (!supportsSidecar(card)) { toast(T('配对成功', 'Paired')); f.pairing = false; return endFlow(); }
        go('password');
      } catch (e) {
        inp.value = '';
        paint();
        q('.err').textContent = msg(e);
        if (e && e.code === 'self_loop') {
          await alertBox({
            title: T('不能连接本机', 'Cannot Connect to This Computer'),
            message: msg(e),
            buttons: [{ text: T('好', 'OK'), bold: true }],
          });
        }
      }
      f.pairing = false;
    };
  }
  if (step === 'password') {
    const inp = q('#pw');
    setTimeout(() => inp.focus(), 80);
    const submit = async () => {
      if (!inp.value) return;
      const btn = q('#next');
      btn.disabled = true;
      q('.err').textContent = T('正在验证…', 'Verifying…');
      try {
        await invoke('set_password', { id: f.id, password: inp.value });
        toast(T(`"${f.macName}" 已添加`, `"${f.macName}" added`));
        // 开着 FileVault：断电后要靠人登录，第一次就讲清楚、让用户二选一（方案 A）
        let card = null;
        try { card = await invoke('card', { id: f.id }); } catch (_) { /* 主页再看 */ }
        if (card && card.filevault) await showRecovery(card, true);
        endFlow();
      } catch (e) {
        q('.err').textContent = msg(e);
        btn.disabled = false;
        inp.select();
      }
    };
    q('#next').onclick = submit;
    inp.onkeydown = (e) => { if (e.key === 'Enter') submit(); };
  }
}

async function scan() {
  const f = S.flow;
  if (!f) return;
  f.searching = true;
  f.err = '';
  renderFlow();
  try {
    const found = await invoke('discover');
    f.found = Array.isArray(found) ? found : [];
  } catch (e) {
    f.found = [];
    f.err = msg(e);
  }
  f.searching = false;
  f.scanned = true;
  if (S.flow === f && f.steps[f.i] === 'find') renderFlow();
}

// ───────── 启动 ─────────
async function boot() {
  $app.innerHTML = '';
  // 告诉核心这台 iPad 的屏幕物理像素：连接时转给 Mac，Mac 按它算三档显示大小（不同型号 iPad 屏幕不一样大）
  const dpr = window.devicePixelRatio || 2;
  invoke('set_screen', { px: [Math.round(screen.width * dpr), Math.round(screen.height * dpr)] }).catch(() => {});
  const capsReady = Promise.race([
    invoke('get_capabilities').then((c) => {
      if (c && typeof c === 'object') Object.assign(S.caps, c);
    }).catch(() => {}),
    sleep(150),
  ]);
  // 清除旧版遗留的跨进程自动重连标记，冷启动始终停留在断开主页由用户按需新建连接
  try { localStorage.removeItem('afar.mine'); } catch (_) {}
  const isDesktop = Boolean(
    (document.documentElement && document.documentElement.hasAttribute('data-desktop-chrome'))
    || S.caps.is_desktop
    || window.__AFAR_DESKTOP__
  );
  // 桌面与 iPad 冷启动统一保留开屏动效（仅遵守系统"减弱动态效果"）
  const splash = reduceMotion() ? null : startSplash();
  // 不播开屏（减弱动态效果）：静态的那一帧电脑先留着挡住空白，卡片画好再淡出
  const still = splash ? null : document.getElementById('splash');
  const dropStill = () => {
    if (!still || !still.isConnected) return;
    still.style.transition = 'opacity .2s';
    still.style.opacity = '0';
    setTimeout(() => still.remove(), 220);
  };
  if (still) setTimeout(dropStill, 15000); // 兜底：卡片一直加载不出来也要拿掉
  let uiReadySent = false;
  const signalUiReady = () => {
    if (uiReadySent) return;
    uiReadySent = true;
    requestAnimationFrame(() => invoke('win_chrome', { action: 'ui_ready' }).catch(() => {}));
  };
  if (isDesktop) signalUiReady();
  window.__afarConsoleVis = (vis) => {
    S.consoleVisible = !!vis;
    if (vis && S.view === 'home' && !S.directActive) refresh();
  };
  window.__afarOnWake = () => {
    S.consoleVisible = true;
    if (S.view === 'home' && !S.directActive) refresh();
  };
  window.__afarOpenArrange = async (id) => {
    const cid = id ? String(id) : '';
    if (!cid) return;
    let c = cardOf(cid);
    if (!c) {
      try { await refresh(); } catch (_) {}
      c = cardOf(cid);
    }
    if (!c) return;
    if (S.view !== 'home') {
      S.view = 'home';
      renderHome();
    }
    if (!c.version || (!c.display_mirrored && (Number(c.display_count) || 0) < 2)) {
      try { await refreshOne(cid); } catch (_) {}
    }
    openSheet(cid);
    const arrBtn = $layer.querySelector('#openArrange');
    if (arrBtn && !arrBtn.classList.contains('hidden')) arrBtn.click();
  };
  window.__afarDirectMinimized = (info) => {
    const cid = info && info.id ? String(info.id) : '';
    S.directActive = false;
    if (cid) {
      for (const card of S.cards) {
        if (card.id === cid) {
          card.state = 'showing';
          card.showing_me = true;
          card.showing_other = false;
          card.active_mode = 'direct';
          card.reason = '';
        } else if (card.state === 'showing' && card.showing_me) {
          card.state = 'online';
          card.showing_me = false;
          card.active_mode = 'idle';
        }
      }
      if (S.view === 'home') renderHome();
      refreshOne(cid);
    }
    if (S.view === 'home') refresh();
  };
  window.__afarDirectEnded = (info) => {
    S.directActive = false;
    const cid = info && info.id ? String(info.id) : '';
    const reason = info && typeof info.reason === 'number' ? info.reason : 0;
    const m = info && info.message ? trErr({ message: info.message }) : '';
    if (reason === 1) {
      const cur = cid ? cardOf(cid) : null;
      if (cur && supportsSidecar(cur)) {
        cur.mode = 'prodraw';
        syncSheetModeUI(cid);
      }
      if (cid && (!cur || supportsSidecar(cur))) {
        invoke('set_mac_mode', { id: cid, mode: 'prodraw' }).catch(() => {});
      }
      toast(T('正在切至画板模式（随航）…', 'Switching to Pro Draw (Sidecar)…'), 3200);
    } else {
      if (cid) {
        const cur = cardOf(cid);
        if (cur && cur.state === 'showing' && cur.showing_me) {
          cur.state = 'online';
          cur.showing_me = false;
          cur.active_mode = 'idle';
          if (S.view === 'home') renderHome();
        }
      }
      if (reason === 4) {
        toast(m || T('直连安全校验失败，请重试', 'Direct stream verification failed — please retry'), 4000);
      } else if ((reason === 3 || reason === 5) && m) {
        toast(m, 3600);
      }
    }
    if (cid) refreshOne(cid);
    if (S.view === 'home') refresh();
  };
  let needBgRefresh = false;
  if (isDesktop) {
    try {
      S.cards = await invoke('cards_cached');
      needBgRefresh = true;
    } catch (_) {
      try { S.cards = await invoke('cards'); } catch (__) { S.cards = []; }
    }
  } else {
    try {
      S.cards = await invoke('cards');
    } catch (e) {
      S.cards = [];
    }
  }
  await capsReady;
  const desktopNow = isDesktop || Boolean(S.caps.is_desktop);
  for (const c of S.cards) track(c);
  if (S.cards.length) {
    S.view = 'home';
    renderHome();
  } else {
    S.splashed = !!splash; // 欢迎页就不再从头播一遍 logo
    startFlow('onboard');
  }
  if (desktopNow) signalUiReady();
  if (splash) {
    splash.go(S.cards.length > 0);
  } else {
    requestAnimationFrame(dropStill); // 等新画面排好版再淡出
  }
  if (needBgRefresh && S.cards.length) refresh();
  // 主页每 5 秒刷新一次；隐藏态、直连串流与拖拽排序期间暂停轮询，切回前台时立即刷新
  setInterval(() => {
    if (S.view === 'home' && S.consoleVisible && !S.directActive && !S.reordering && !S.persistingOrder && !$layer.innerHTML && document.visibilityState === 'visible') refresh();
  }, 5000);
  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState !== 'visible' || !S.consoleVisible || S.directActive) return;
    if (S.view === 'home') refresh();
  });
}

window.addEventListener('DOMContentLoaded', boot);
