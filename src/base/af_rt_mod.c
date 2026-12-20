/**
 * @file    af_rt_mod.c
 * @brief   af_rt 主控生命周期：单实例锁、日志、11 模块有序启停排空与信号收口。
 */
#define DM_LOG_MOD "af_rt"
#include "base/af_rt_int.h"

#include <dm/flock.h>
#include <dm/log.h>
#include <dm/mem.h>

#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

struct af_rt_drain {
  bool_t abHolds[AF_RT_DRAIN_HOLD_MAX];
  int iHoldCount;
  bool_t bActive;
  bool_t bDispatched;
};

typedef struct af__rt_state {
  dm_loop_st *pstLoop;
  dm_flock_t *pLock;
  dm_timer_st stDrainTimer;
  dm_signal_st stSigInt;
  dm_signal_st stSigTerm;
  af_rt_module_st astMods[AF_RT_MOD_MAX];
  af_rt_drain_st stDrain;
  uint uiModCount;
  uint uiInitCount;
  uint uiStartCount;
  uint uiExtInited;
  uint32 u32DrainMs;
  int iLastErr;
  atomic_int aQuitting;
  atomic_int aExitCode;
  atomic_int aRunning;
  bool_t bLoopEntered;
  bool_t bDrainStarted;
  bool_t bStopStarted;
  bool_t bLogInited;
  bool_t bDrainTimerInited;
  bool_t bSigIntInited;
  bool_t bSigTermInited;
} af__rt_state_st;

static af_rt_ext_hooks_st g_astExts[AF_RT_EXT_MAX];
static uint g_uiExtCount = 0u;
static af__rt_state_st g_stRt;

static void af__rt_enter_stop(void);

static void af__rt_reg_base_tags(void) {
  dm_mem_tag_init();
  dm_mem_tag_name(AF_TAG_RT, "af_rt");     dm_mem_tag_name(AF_TAG_JSON, "af_json");
  dm_mem_tag_name(AF_TAG_SECRET, "af_secret"); dm_mem_tag_name(AF_TAG_HTTP, "af_http");
  dm_mem_tag_name(AF_TAG_SOCK, "af_sock"); dm_mem_tag_name(AF_TAG_OS, "af_os");
  dm_mem_tag_name(AF_TAG_FS, "af_fs");
}

static void af__rt_on_signal(dm_signal_st *pstSig, int iSigNum) {
  (void)pstSig; (void)iSigNum; af_rt_quit(0);
}

static void af__rt_on_drain_timeout(dm_timer_st *pstTimer) {
  (void)pstTimer;
  DM_LOG_WARN("drain timeout (%u ms), holds=%d, forcing stop", g_stRt.u32DrainMs, g_stRt.stDrain.iHoldCount);
  af__rt_enter_stop();
}

static void af__rt_close_handles(void) {
  if (g_stRt.bDrainTimerInited) {
    (void)dm_timer_stop(&g_stRt.stDrainTimer);
    if (!dm_is_closing((dm_handle_st *)&g_stRt.stDrainTimer)) { dm_close((dm_handle_st *)&g_stRt.stDrainTimer, NULL); }
    g_stRt.bDrainTimerInited = DM_FALSE;
  }
  if (g_stRt.bSigIntInited) {
    (void)dm_signal_stop(&g_stRt.stSigInt);
    if (!dm_is_closing((dm_handle_st *)&g_stRt.stSigInt)) { dm_close((dm_handle_st *)&g_stRt.stSigInt, NULL); }
    g_stRt.bSigIntInited = DM_FALSE;
  }
  if (g_stRt.bSigTermInited) {
    (void)dm_signal_stop(&g_stRt.stSigTerm);
    if (!dm_is_closing((dm_handle_st *)&g_stRt.stSigTerm)) { dm_close((dm_handle_st *)&g_stRt.stSigTerm, NULL); }
    g_stRt.bSigTermInited = DM_FALSE;
  }
}

static void af__rt_enter_stop(void) {
  uint uiIdx = 0u;

  if (g_stRt.bStopStarted) { return; }
  g_stRt.bStopStarted = DM_TRUE;
  g_stRt.stDrain.bActive = DM_FALSE;
  if (g_stRt.bDrainTimerInited) { (void)dm_timer_stop(&g_stRt.stDrainTimer); }
  for (uiIdx = g_stRt.uiStartCount; uiIdx > 0u; uiIdx--) {
    if (NULL != g_stRt.astMods[uiIdx - 1u].pfStop) { g_stRt.astMods[uiIdx - 1u].pfStop(); }
  }
  for (uiIdx = g_stRt.uiExtInited; uiIdx > 0u; uiIdx--) {
    if (NULL != g_astExts[uiIdx - 1u].pfOnTeardown) { g_astExts[uiIdx - 1u].pfOnTeardown(); }
  }
  af_rt__pool_stop();
  af_rt__timers_stop();
  af_rt__ipc_stop();
  af_rt__queue_stop();
  af__rt_close_handles();
}

static void af__rt_begin_drain(void) {
  uint uiIdx = 0u;

  if (g_stRt.bDrainStarted) { return; }
  g_stRt.bDrainStarted = DM_TRUE;
  memset(&g_stRt.stDrain, 0, sizeof(g_stRt.stDrain));
  g_stRt.stDrain.bActive = DM_TRUE;

  for (uiIdx = g_stRt.uiExtInited; uiIdx > 0u; uiIdx--) {
    if (NULL != g_astExts[uiIdx - 1u].pfOnDrain) { g_astExts[uiIdx - 1u].pfOnDrain(); }
  }
  for (uiIdx = g_stRt.uiInitCount; uiIdx > 0u; uiIdx--) {
    if (NULL != g_stRt.astMods[uiIdx - 1u].pfDrain) { g_stRt.astMods[uiIdx - 1u].pfDrain(&g_stRt.stDrain); }
  }
  g_stRt.stDrain.bDispatched = DM_TRUE;
  if (0 == g_stRt.stDrain.iHoldCount) {
    af__rt_enter_stop();
    return;
  }
  if (g_stRt.bDrainTimerInited) {
    (void)dm_timer_start(&g_stRt.stDrainTimer, af__rt_on_drain_timeout, (uint64)g_stRt.u32DrainMs, 0u);
  }
}

void af_rt__on_quit_wakeup(void) {
  if ((0 != atomic_load(&g_stRt.aQuitting)) && g_stRt.bLoopEntered && !g_stRt.bDrainStarted) {
    af__rt_begin_drain();
  }
}

static int af__rt_acquire_lock(const af_rt_cfg_st *pstCfg) {
  char acPath[512];
  char acPid[64];
  const char *pcLock = NULL;
  int iRc = DM_SUCCESS;
  int iLen = 0;

  if ((NULL == pstCfg->pcDataDir) || ('\0' == pstCfg->pcDataDir[0])) {
    return DM_SUCCESS;
  }
  iRc = af_rt_mkdir_private(pstCfg->pcDataDir);
  if (DM_SUCCESS != iRc) { return iRc; }
  pcLock = (NULL != pstCfg->pcLockName) ? pstCfg->pcLockName : "agent.lock";
  iLen = snprintf(acPath, sizeof(acPath), "%s/%s", pstCfg->pcDataDir, pcLock);
  if ((iLen <= 0) || ((size_t)iLen >= sizeof(acPath))) { return DM_OVERFLOW; }
  iRc = dm_flock_open(acPath, &g_stRt.pLock);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = dm_flock_try_lock(g_stRt.pLock, DM_FLOCK_EXCLUSIVE);
  if (DM_SUCCESS != iRc) {
    dm_flock_close(g_stRt.pLock);
    g_stRt.pLock = NULL;
    return iRc;
  }
  (void)snprintf(acPid, sizeof(acPid), "pid %lld\n", (long long)dm_os_getpid());
  (void)dm_flock_write_info(g_stRt.pLock, acPid);
  return DM_SUCCESS;
}

static int af__rt_validate_mods(const af_rt_module_st *pastMods, uint uiModCount) {
  uint uiI = 0u;
  uint uiJ = 0u;

  if (uiModCount > AF_RT_MOD_MAX) { return DM_RANGE; }
  if ((uiModCount > 0u) && (NULL == pastMods)) { return DM_INVALID; }
  for (uiI = 0u; uiI < uiModCount; uiI++) {
    for (uiJ = uiI + 1u; uiJ < uiModCount; uiJ++) {
      if (pastMods[uiI].u16ModID == pastMods[uiJ].u16ModID) { return DM_EXISTS; }
    }
    g_stRt.astMods[uiI] = pastMods[uiI];
  }
  g_stRt.uiModCount = uiModCount;
  return DM_SUCCESS;
}

static int af__rt_init_subsystems(const af_rt_cfg_st *pstCfg) {
  dm_log_level_et eLvl = pstCfg->bLogLevelSet ? (dm_log_level_et)pstCfg->u8LogLevel
                                              : DM_LOG_LEVEL_INFO;
  int iMaxMb = (pstCfg->u16LogMaxMb > 0u) ? (int)pstCfg->u16LogMaxMb : 10;
  int iKeep = (pstCfg->u16LogKeep > 0u) ? (int)pstCfg->u16LogKeep : 5;
  int iRc = DM_SUCCESS;

  (void)dm_log_init(pstCfg->pcLogDir, (NULL != pstCfg->pcLogName) ? pstCfg->pcLogName : "agent",
                    eLvl, iMaxMb, iKeep);
  g_stRt.bLogInited = DM_TRUE;
  g_stRt.pstLoop = dm_default_loop();
  if (NULL == g_stRt.pstLoop) { return DM_ALLOC; }
  iRc = dm_timer_init(g_stRt.pstLoop, &g_stRt.stDrainTimer);
  if (DM_SUCCESS != iRc) { return iRc; }
  g_stRt.bDrainTimerInited = DM_TRUE;

  if (DM_SUCCESS == dm_signal_init(g_stRt.pstLoop, &g_stRt.stSigInt)) {
    g_stRt.bSigIntInited = DM_TRUE;
    (void)dm_signal_start(&g_stRt.stSigInt, af__rt_on_signal, SIGINT);
  }
#ifndef _WIN32
  if (DM_SUCCESS == dm_signal_init(g_stRt.pstLoop, &g_stRt.stSigTerm)) {
    g_stRt.bSigTermInited = DM_TRUE;
    (void)dm_signal_start(&g_stRt.stSigTerm, af__rt_on_signal, SIGTERM);
  }
#endif
  iRc = af_rt__queue_init(g_stRt.pstLoop);
  if (DM_SUCCESS != iRc) { return iRc; }
  iRc = af_rt__pool_init(g_stRt.pstLoop);
  if (DM_SUCCESS != iRc) { return iRc; }
  return af_rt__ipc_start(pstCfg);
}

static int af__rt_start_modules(const af_rt_cfg_st *pstCfg) {
  uint uiIdx = 0u;
  int iRc = DM_SUCCESS;

  for (uiIdx = 0u; uiIdx < g_uiExtCount; uiIdx++) {
    if (NULL != g_astExts[uiIdx].pfBeforeInit) {
      iRc = g_astExts[uiIdx].pfBeforeInit(pstCfg);
      if (DM_SUCCESS != iRc) { return iRc; }
    }
    g_stRt.uiExtInited = uiIdx + 1u;
  }
  for (uiIdx = 0u; uiIdx < g_stRt.uiModCount; uiIdx++) {
    if (NULL != g_stRt.astMods[uiIdx].pfInit) {
      iRc = g_stRt.astMods[uiIdx].pfInit();
      if (DM_SUCCESS != iRc) { return iRc; }
    }
    g_stRt.uiInitCount = uiIdx + 1u;
  }
  for (uiIdx = 0u; uiIdx < g_stRt.uiModCount; uiIdx++) {
    if (NULL != g_stRt.astMods[uiIdx].pfStart) {
      iRc = g_stRt.astMods[uiIdx].pfStart();
      if (DM_SUCCESS != iRc) { return iRc; }
    }
    g_stRt.uiStartCount = uiIdx + 1u;
  }
  return DM_SUCCESS;
}

static void af__rt_finalize_all(void) {
  uint uiIdx = 0u;

  if (!g_stRt.bStopStarted) { af__rt_enter_stop(); }
  if (NULL != g_stRt.pstLoop) { (void)dm_run(g_stRt.pstLoop, DM_RUN_DEFAULT); }
  for (uiIdx = g_stRt.uiInitCount; uiIdx > 0u; uiIdx--) {
    if (NULL != g_stRt.astMods[uiIdx - 1u].pfFini) { g_stRt.astMods[uiIdx - 1u].pfFini(); }
  }
  for (uiIdx = g_stRt.uiExtInited; uiIdx > 0u; uiIdx--) {
    if (NULL != g_astExts[uiIdx - 1u].pfOnEnd) { g_astExts[uiIdx - 1u].pfOnEnd(); }
  }
  af_rt__ipc_fini();
  af_rt__pool_fini();
  af_rt__queue_fini();
  if (NULL != g_stRt.pstLoop) { (void)dm_loop_close(g_stRt.pstLoop); g_stRt.pstLoop = NULL; }
  if (g_stRt.bLogInited) { dm_log_close(); g_stRt.bLogInited = DM_FALSE; }
  if (NULL != g_stRt.pLock) { dm_flock_close(g_stRt.pLock); g_stRt.pLock = NULL; }
  atomic_store(&g_stRt.aRunning, 0);
}

int af_rt_ext_register(dm_in const af_rt_ext_hooks_st *pstHooks) {
  if (NULL == pstHooks) { return DM_INVALID; }
  if (g_uiExtCount >= AF_RT_EXT_MAX) { return DM_RANGE; }
  g_astExts[g_uiExtCount++] = *pstHooks;
  return DM_SUCCESS;
}

void af_rt_ext_clear(void) {
  memset(g_astExts, 0, sizeof(g_astExts));
  g_uiExtCount = 0u;
}

int af_rt_run(dm_in const af_rt_cfg_st *pstCfg, dm_in const af_rt_module_st *pastMods,
              dm_in uint uiModCount) {
  af_rt_cfg_st stCfg;
  int iRc = DM_SUCCESS;

  if (0 != atomic_load(&g_stRt.aRunning)) {
    g_stRt.iLastErr = DM_BUSY;
    return 1;
  }
  memset(&g_stRt, 0, sizeof(g_stRt));
  atomic_init(&g_stRt.aQuitting, 0);
  atomic_init(&g_stRt.aExitCode, 0);
  atomic_init(&g_stRt.aRunning, 1);
  memset(&stCfg, 0, sizeof(stCfg));
  if (NULL != pstCfg) { stCfg = *pstCfg; }
  g_stRt.u32DrainMs = (stCfg.u32DrainMs > 0u) ? stCfg.u32DrainMs : AF_RT_DRAIN_DEFAULT_MS;

  dm_set_loop_thread();
  dm_set_init_phase(DM_TRUE);
  af__rt_reg_base_tags();

  {
    const char *pcStage = "validate_mods";
    iRc = af__rt_validate_mods(pastMods, uiModCount);
    if (DM_SUCCESS == iRc) { pcStage = "acquire_lock"; iRc = af__rt_acquire_lock(&stCfg); }
    if (DM_SUCCESS == iRc) { pcStage = "init_subsystems"; iRc = af__rt_init_subsystems(&stCfg); }
    if (DM_SUCCESS == iRc) { pcStage = "start_modules"; iRc = af__rt_start_modules(&stCfg); }
    dm_set_init_phase(DM_FALSE);
    if (DM_SUCCESS != iRc) {
      if (g_stRt.bLogInited) {
        DM_LOG_ERROR("af_rt_run failed at stage=%s rc=%d data_dir=%s", pcStage, iRc,
                     (NULL != stCfg.pcDataDir) ? stCfg.pcDataDir : "(none)");
      }
      {
        char acDbg[384];
        (void)snprintf(acDbg, sizeof(acDbg), "[af_rt] startup failed stage=%s rc=%d data_dir=%s\n",
                       pcStage, iRc, (NULL != stCfg.pcDataDir) ? stCfg.pcDataDir : "(none)");
        af_rt_debug_output(acDbg);
      }
      g_stRt.iLastErr = iRc;
      atomic_store(&g_stRt.aQuitting, 1);
      af__rt_finalize_all();
      return 1;
    }
  }

  g_stRt.bLoopEntered = DM_TRUE;
  if (0 != atomic_load(&g_stRt.aQuitting)) {
    af__rt_begin_drain();
  } else {
    (void)af_rt_ev_pub(AF_EV_READY, NULL, 0u);
  }
  (void)dm_run(g_stRt.pstLoop, DM_RUN_DEFAULT);
  af__rt_finalize_all();
  return atomic_load(&g_stRt.aExitCode);
}

void af_rt_quit(dm_in int iExitCode) {
  int iExpected = 0;

  if (atomic_compare_exchange_strong(&g_stRt.aQuitting, &iExpected, 1)) {
    atomic_store(&g_stRt.aExitCode, iExitCode);
  }
  if (0 == atomic_load(&g_stRt.aRunning)) { return; }
  if (dm_in_loop() && g_stRt.bLoopEntered) {
    af__rt_begin_drain();
    return;
  }
  af_rt__queue_wake();
}

int af_rt_last_err(void) { return g_stRt.iLastErr; }

bool_t af_rt_is_quitting(void) {
  return (0 != atomic_load(&g_stRt.aQuitting)) ? DM_TRUE : DM_FALSE;
}

int af_rt_drain_hold(dm_io af_rt_drain_st *pstDrain) {
  uint uiIdx = 0u;

  if ((NULL == pstDrain) || !pstDrain->bActive) { return DM_INVALID; }
  for (uiIdx = 0u; uiIdx < AF_RT_DRAIN_HOLD_MAX; uiIdx++) {
    if (!pstDrain->abHolds[uiIdx]) {
      pstDrain->abHolds[uiIdx] = DM_TRUE;
      pstDrain->iHoldCount++;
      return (int)(uiIdx + 1u);
    }
  }
  return DM_RANGE;
}

void af_rt_drain_release(dm_in int iHold) {
  uint uiIdx = 0u;

  if ((iHold < 1) || ((uint)iHold > AF_RT_DRAIN_HOLD_MAX)) { return; }
  uiIdx = (uint)(iHold - 1);
  if (!g_stRt.stDrain.bActive || !g_stRt.stDrain.abHolds[uiIdx]) { return; }
  g_stRt.stDrain.abHolds[uiIdx] = DM_FALSE;
  if (g_stRt.stDrain.iHoldCount > 0) { g_stRt.stDrain.iHoldCount--; }
  if ((0 == g_stRt.stDrain.iHoldCount) && g_stRt.stDrain.bDispatched) {
    af__rt_enter_stop();
  }
}

dm_loop_st *af_rt_loop(void) { return g_stRt.pstLoop; }
