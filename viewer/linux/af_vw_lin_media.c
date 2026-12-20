/**
 * @file    af_vw_lin_media.c
 * @brief   Linux 媒体与系统集成：PipeWire 音麦防回环、libsecret 密钥环、电池探针与 Avahi mDNS 浏览。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_lin_media"

#include "af_vw_lin_internal.h"

#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-common/error.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/strlst.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <spa/pod/builder.h>

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define AF_VW_AUD_RATE        48000u
#define AF_VW_AUD_PLAY_CH     2u
#define AF_VW_AUD_MIC_CH      1u
#define AF_VW_AUD_FRAME_960   960u
#define AF_VW_RING_CAP        16384u
#define AF_VW_RING_MASK       (AF_VW_RING_CAP - 1u)
#define AF_VW_PLAY_PREBUF_F   1440u
#define AF_VW_PLAY_MAX_LAG_F  7680u
#define AF_VW_PLAY_TRIM_F     1920u

/* ---- libsecret-1 密钥环 ---- */

static const SecretSchema g_stAfarSecSchema = {
    "com.afar.client.secret", SECRET_SCHEMA_NONE,
    {{"key", SECRET_SCHEMA_ATTRIBUTE_STRING}, {NULL, 0}},
    0, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
};

int af_vw_lin_secret_map_gerror(dm_in const GError *pErr) {
  if (NULL == pErr) { return DM_SUCCESS; }
  if ((pErr->domain == SECRET_ERROR) && (SECRET_ERROR_NO_SUCH_OBJECT == pErr->code)) { return DM_NOT_FOUND; }
  if ((pErr->domain == SECRET_ERROR) && (SECRET_ERROR_IS_LOCKED == pErr->code)) { return AF_ERR_CLI_KEYRING_UNAVAIL; }
  if ((pErr->domain == G_DBUS_ERROR) &&
      ((G_DBUS_ERROR_SERVICE_UNKNOWN == pErr->code) || (G_DBUS_ERROR_NAME_HAS_NO_OWNER == pErr->code) ||
       (G_DBUS_ERROR_SPAWN_EXEC_FAILED == pErr->code))) {
    return AF_ERR_CLI_KEYRING_UNAVAIL;
  }
  if ((pErr->domain == G_IO_ERROR) &&
      ((G_IO_ERROR_CLOSED == pErr->code) || (G_IO_ERROR_CANCELLED == pErr->code))) {
    return AF_ERR_CLI_KEYRING_UNAVAIL;
  }
  return AF_ERR_CLI_KEYRING_UNAVAIL;
}

int af_vw_lin_secret_set(dm_in const char *pcKey, dm_in const char *pcVal) {
  GError *pErr = NULL;
  if ((NULL == pcKey) || ('\0' == pcKey[0]) || (NULL == pcVal)) { return AF_ERR_CLI_BAD_ARG; }
  if (!secret_password_store_sync(&g_stAfarSecSchema, SECRET_COLLECTION_DEFAULT,
                                  "Afar Client Credential", pcVal, NULL, &pErr, "key", pcKey, NULL)) {
    int iRc = af_vw_lin_secret_map_gerror(pErr);
    if (NULL != pErr) { g_error_free(pErr); }
    return iRc;
  }
  return DM_SUCCESS;
}

int af_vw_lin_secret_get(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap) {
  GError *pErr = NULL;
  gchar *pcSec = NULL;
  size_t uLen = 0u;
  if ((NULL == pcKey) || ('\0' == pcKey[0]) || (NULL == pcBuf) || (0u == uCap)) { return AF_ERR_CLI_BAD_ARG; }
  pcBuf[0] = '\0';
  pcSec = secret_password_lookup_sync(&g_stAfarSecSchema, NULL, &pErr, "key", pcKey, NULL);
  if (NULL != pErr) {
    int iRc = af_vw_lin_secret_map_gerror(pErr);
    g_error_free(pErr);
    if (NULL != pcSec) { secret_password_free(pcSec); }
    return iRc;
  }
  if (NULL == pcSec) { return DM_NOT_FOUND; }
  uLen = strlen(pcSec);
  if ((uLen + 1u) > uCap) { secret_password_free(pcSec); return DM_OVERFLOW; }
  memcpy(pcBuf, pcSec, uLen + 1u);
  secret_password_free(pcSec);
  return DM_SUCCESS;
}

int af_vw_lin_secret_del(dm_in const char *pcKey) {
  GError *pErr = NULL;
  gboolean bRemoved = FALSE;
  if ((NULL == pcKey) || ('\0' == pcKey[0])) { return AF_ERR_CLI_BAD_ARG; }
  bRemoved = secret_password_clear_sync(&g_stAfarSecSchema, NULL, &pErr, "key", pcKey, NULL);
  if (NULL != pErr) {
    int iRc = af_vw_lin_secret_map_gerror(pErr);
    g_error_free(pErr);
    return iRc;
  }
  return bRemoved ? DM_SUCCESS : DM_NOT_FOUND;
}

/* ---- 电池探针与 UPower GDBus 订阅 ---- */

static bool_t af__read_sysfs_line(dm_in const char *pcPath, dm_out char *pcOut, dm_in size_t uCap) {
  FILE *pFp = NULL;
  size_t uLen = 0u;
  if ((NULL == pcPath) || (NULL == pcOut) || (uCap < 2u)) { return DM_FALSE; }
  pcOut[0] = '\0';
  pFp = fopen(pcPath, "r");
  if (NULL == pFp) { return DM_FALSE; }
  if (NULL == fgets(pcOut, (int)uCap, pFp)) { (void)fclose(pFp); return DM_FALSE; }
  (void)fclose(pFp);
  uLen = strlen(pcOut);
  while ((uLen > 0u) && isspace((unsigned char)pcOut[uLen - 1u])) { pcOut[--uLen] = '\0'; }
  return DM_TRUE;
}

bool_t af_vw_lin_battery_probe_dir(dm_in const char *pcSysPowerDir, dm_out int32 *pi32Pct,
                                   dm_out bool_t *pbCharging) {
  DIR *pDir = NULL;
  struct dirent *pstEnt = NULL;
  const char *pcRoot = (NULL != pcSysPowerDir) ? pcSysPowerDir : "/sys/class/power_supply";
  if (NULL != pi32Pct) { *pi32Pct = -1; }
  if (NULL != pbCharging) { *pbCharging = DM_FALSE; }
  pDir = opendir(pcRoot);
  if (NULL == pDir) { return DM_FALSE; }
  while (NULL != (pstEnt = readdir(pDir))) {
    char acPath[AF_VW_LIN_PATH_MAX], acVal[64];
    if (0 != strncmp(pstEnt->d_name, "BAT", 3u)) { continue; }
    (void)snprintf(acPath, sizeof(acPath), "%s/%s/type", pcRoot, pstEnt->d_name);
    if ((!af__read_sysfs_line(acPath, acVal, sizeof(acVal))) || (0 != strcmp(acVal, "Battery"))) { continue; }
    (void)snprintf(acPath, sizeof(acPath), "%s/%s/present", pcRoot, pstEnt->d_name);
    if ((!af__read_sysfs_line(acPath, acVal, sizeof(acVal))) || (0 != strcmp(acVal, "1"))) { continue; }
    if (NULL != pi32Pct) {
      long lPct = 0L;
      (void)snprintf(acPath, sizeof(acPath), "%s/%s/capacity", pcRoot, pstEnt->d_name);
      if (af__read_sysfs_line(acPath, acVal, sizeof(acVal))) {
        lPct = strtol(acVal, NULL, 10);
        *pi32Pct = (lPct < 0L) ? 0 : ((lPct > 100L) ? 100 : (int32)lPct);
      } else { *pi32Pct = 0; }
    }
    if (NULL != pbCharging) {
      (void)snprintf(acPath, sizeof(acPath), "%s/%s/status", pcRoot, pstEnt->d_name);
      if (af__read_sysfs_line(acPath, acVal, sizeof(acVal)) && (0 == strcmp(acVal, "Charging"))) { *pbCharging = DM_TRUE; }
    }
    (void)closedir(pDir);
    return DM_TRUE;
  }
  (void)closedir(pDir);
  return DM_FALSE;
}

static GDBusConnection *g_pSysBus = NULL;
static guint g_uUpowerSubId = 0u;
static guint g_uSleepSubId = 0u;

static void af__on_upower_changed(GDBusConnection *pC, const gchar *pcS, const gchar *pcO,
                                  const gchar *pcI, const gchar *pcSig, GVariant *pP, gpointer pvU) {
  int32 i32Pct = -1;
  bool_t bChg = DM_FALSE;
  bool_t bHas = af_vw_lin_battery_probe_dir("/sys/class/power_supply", &i32Pct, &bChg);
  (void)pC; (void)pcS; (void)pcO; (void)pcI; (void)pcSig; (void)pP; (void)pvU;
  af_client_on_battery_changed(bHas, i32Pct, bChg);
}

static void af__on_prepare_for_sleep(GDBusConnection *pC, const gchar *pcS, const gchar *pcO,
                                     const gchar *pcI, const gchar *pcSig, GVariant *pP, gpointer pvU) {
  gboolean bSleep = FALSE;
  (void)pC; (void)pcS; (void)pcO; (void)pcI; (void)pcSig; (void)pvU;
  if ((NULL != pP) && g_variant_is_of_type(pP, G_VARIANT_TYPE("(b)"))) {
    g_variant_get(pP, "(b)", &bSleep);
    af_client_on_power_event(bSleep ? DM_TRUE : DM_FALSE);
  }
}

void af_vw_lin_probe_caps(dm_out af_cli_caps_st *pstCaps) {
  af_vw_codec_probe_st stCodec;
  int32 i32Pct = -1;
  bool_t bChg = DM_FALSE;
  uint16 u16Fps = 0u;
  if (NULL == pstCaps) { return; }
  (void)snprintf(pstCaps->acPlatform, sizeof(pstCaps->acPlatform), "linux");
  pstCaps->bIsDesktop = DM_TRUE; pstCaps->bSidecar = DM_FALSE; pstCaps->bBtKbd = DM_FALSE;
  (void)snprintf(pstCaps->acEscapeHotkey, sizeof(pstCaps->acEscapeHotkey), "Ctrl+Alt+Shift+Q");
  pstCaps->bHasBattery = af_vw_lin_battery_probe_dir("/sys/class/power_supply", &i32Pct, &bChg);
  pstCaps->i32BatteryPct = pstCaps->bHasBattery ? i32Pct : -1;
  pstCaps->bBatteryCharging = pstCaps->bHasBattery ? bChg : DM_FALSE;
  memset(&stCodec, 0, sizeof(stCodec));
  af_vw_lin_gfx_probe(&stCodec);
  pstCaps->bCodec444 = stCodec.bHevc444;
  u16Fps = atomic_load(&af_vw_lin_ctx()->u16MaxFps);
  pstCaps->u16MaxFps = (u16Fps >= 110u) ? 120u : 60u;
}

int af_vw_lin_biometric_auth(dm_in const char *pcReason, dm_out char *pcErrCode, dm_in size_t uCap) {
  (void)pcReason;
  if ((NULL != pcErrCode) && (uCap > 0u)) { (void)snprintf(pcErrCode, uCap, "not_available"); }
  return AF_ERR_CLI_UNSUPPORTED;
}

/* ---- PipeWire 48kHz 播放与防回环采麦 ---- */

typedef struct af__pw_play_ctx {
  struct pw_thread_loop *pstLoop; struct pw_stream *pstStream;
  int16 ai16Ring[AF_VW_RING_CAP * AF_VW_AUD_PLAY_CH];
  _Atomic uint32 u32Wr; _Atomic uint32 u32Rd; _Atomic bool_t bStopping; _Atomic bool_t bPrimed;
} af__pw_play_ctx_st;

typedef struct af__pw_mic_ctx {
  struct pw_thread_loop *pstLoop; struct pw_context *pstCtx; struct pw_core *pstCore;
  struct pw_registry *pstReg; struct pw_stream *pstStream;
  struct spa_hook stCoreHook; struct spa_hook stRegHook; struct spa_hook stStreamHook;
  bool_t bCoreHooked; bool_t bRegHooked; bool_t bSyncDone; int iSyncSeq;
  af_vw_lin_mic_sel_st stSel;
  int16 ai16Accum[AF_VW_AUD_FRAME_960]; uint32 u32Accum;
  _Atomic bool_t bStopping; _Atomic bool_t bVirtualBlocked;
} af__pw_mic_ctx_st;

static pthread_once_t g_stVwPwOnce = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_stAudMtx = PTHREAD_MUTEX_INITIALIZER;
static af__pw_play_ctx_st *g_pstPlay = NULL;
static af__pw_mic_ctx_st *g_pstMic = NULL;
static pthread_mutex_t g_stHpMtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_stHpCond = PTHREAD_COND_INITIALIZER;
static pthread_t g_stHpThr;
static bool_t g_bHpThrRun = DM_FALSE;
static _Atomic bool_t g_bHpStop = DM_FALSE;
static bool_t g_bHpOutPend = DM_FALSE;
static bool_t g_bHpMicPend = DM_FALSE;

static void af__schedule_aud_hotplug(dm_in bool_t bOut, dm_in bool_t bMic) {
  (void)pthread_mutex_lock(&g_stHpMtx);
  if (bOut) { g_bHpOutPend = DM_TRUE; }
  if (bMic) { g_bHpMicPend = DM_TRUE; }
  (void)pthread_cond_signal(&g_stHpCond);
  (void)pthread_mutex_unlock(&g_stHpMtx);
}

static void af__vw_pw_init_cb(void) { pw_init(NULL, NULL); }

bool_t af_vw_lin_mic_is_virtual(dm_in const char *pcName) {
  static const char *const k_apcV[4] = {
      "afar_virtual_mic", "afar-virtual-mic", "afar virtual mic", "afar wireless microphone"};
  size_t i = 0u;
  if ((NULL == pcName) || ('\0' == pcName[0])) { return DM_FALSE; }
  for (i = 0u; i < 4u; i++) { if (NULL != strcasestr(pcName, k_apcV[i])) { return DM_TRUE; } }
  return DM_FALSE;
}

static void af__mic_id_add(dm_io uint32 *pu32Arr, dm_io uint32 *pu32Cnt, dm_in uint32 u32Id) {
  uint32 i = 0u;
  for (i = 0u; i < *pu32Cnt; i++) { if (pu32Arr[i] == u32Id) { return; } }
  if (*pu32Cnt < AF_VW_LIN_MIC_MAX) { pu32Arr[(*pu32Cnt)++] = u32Id; }
}

static void af__mic_id_del(dm_io uint32 *pu32Arr, dm_io uint32 *pu32Cnt, dm_in uint32 u32Id) {
  uint32 i = 0u;
  for (i = 0u; i < *pu32Cnt; i++) {
    if (pu32Arr[i] == u32Id) {
      if ((i + 1u) < *pu32Cnt) {
        memmove(&pu32Arr[i], &pu32Arr[i + 1u], (size_t)(*pu32Cnt - i - 1u) * sizeof(uint32));
      }
      (*pu32Cnt)--;
      return;
    }
  }
}

void af_vw_lin_mic_sel_on_node(dm_io af_vw_lin_mic_sel_st *pstSel, dm_in uint32 u32Id,
                               dm_in const char *pcMediaClass, dm_in const char *pcName,
                               dm_in const char *pcDesc) {
  if ((NULL == pstSel) || (NULL == pcMediaClass) || (0 != strncmp(pcMediaClass, "Audio/Source", 12u))) { return; }
  if (af_vw_lin_mic_is_virtual(pcName) || af_vw_lin_mic_is_virtual(pcDesc)) {
    af__mic_id_add(pstSel->au32VirtIds, &pstSel->u32VirtCnt, u32Id);
  } else {
    af__mic_id_add(pstSel->au32PhysIds, &pstSel->u32PhysCnt, u32Id);
  }
}

void af_vw_lin_mic_sel_on_remove(dm_io af_vw_lin_mic_sel_st *pstSel, dm_in uint32 u32Id) {
  if (NULL == pstSel) { return; }
  af__mic_id_del(pstSel->au32PhysIds, &pstSel->u32PhysCnt, u32Id);
  af__mic_id_del(pstSel->au32VirtIds, &pstSel->u32VirtCnt, u32Id);
  if (pstSel->u32SelectedPhysId == u32Id) { pstSel->u32SelectedPhysId = 0u; }
}

bool_t af_vw_lin_mic_sel_resolve(dm_in const af_vw_lin_mic_sel_st *pstSel,
                                 dm_in bool_t bLoopbackGuard, dm_out uint32 *pu32TargetId,
                                 dm_out bool_t *pbBlocked) {
  if (NULL != pu32TargetId) { *pu32TargetId = 0u; }
  if (NULL != pbBlocked) { *pbBlocked = DM_TRUE; }
  if ((NULL == pstSel) || bLoopbackGuard || (0u == pstSel->u32PhysCnt)) { return DM_FALSE; }
  if (NULL != pu32TargetId) { *pu32TargetId = pstSel->au32PhysIds[0]; }
  if (NULL != pbBlocked) { *pbBlocked = DM_FALSE; }
  return DM_TRUE;
}

static void af__play_on_process(void *pvData) {
  af__pw_play_ctx_st *pstP = (af__pw_play_ctx_st *)pvData;
  struct pw_buffer *pstBuf = NULL;
  struct spa_data *pstD = NULL;
  uint32 u32Stride = AF_VW_AUD_PLAY_CH * (uint32)sizeof(int16);
  if ((NULL == pstP) || (NULL == pstP->pstStream) || atomic_load(&pstP->bStopping)) { return; }
  pstBuf = pw_stream_dequeue_buffer(pstP->pstStream);
  if (NULL == pstBuf) { return; }
  pstD = &pstBuf->buffer->datas[0];
  if (NULL != pstD->data) {
    uint32 u32MaxF = pstD->maxsize / u32Stride;
    uint32 u32Want = (pstBuf->requested > 0u) ? (uint32)pstBuf->requested : AF_VW_AUD_FRAME_960;
    uint32 u32Rd = atomic_load_explicit(&pstP->u32Rd, memory_order_relaxed);
    uint32 u32Wr = atomic_load_explicit(&pstP->u32Wr, memory_order_acquire);
    uint32 u32Avail = u32Wr - u32Rd, u32Take = 0u;
    int16 *pi16Dst = (int16 *)pstD->data;
    if (u32Want > u32MaxF) { u32Want = u32MaxF; }
    if (!atomic_load_explicit(&pstP->bPrimed, memory_order_acquire)) {
      if (u32Avail >= AF_VW_PLAY_PREBUF_F) { atomic_store_explicit(&pstP->bPrimed, DM_TRUE, memory_order_release); }
      else { u32Avail = 0u; }
    } else if (u32Avail > AF_VW_PLAY_MAX_LAG_F) {
      u32Rd = u32Wr - AF_VW_PLAY_TRIM_F; u32Avail = AF_VW_PLAY_TRIM_F;
    }
    u32Take = (u32Want < u32Avail) ? u32Want : u32Avail;
    if (u32Take > 0u) {
      uint32 u32Idx = u32Rd & AF_VW_RING_MASK, u32First = AF_VW_RING_CAP - u32Idx;
      if (u32First > u32Take) { u32First = u32Take; }
      memcpy(pi16Dst, pstP->ai16Ring + ((size_t)u32Idx * AF_VW_AUD_PLAY_CH), (size_t)u32First * u32Stride);
      if (u32Take > u32First) {
        memcpy(pi16Dst + ((size_t)u32First * AF_VW_AUD_PLAY_CH), pstP->ai16Ring, (size_t)(u32Take - u32First) * u32Stride);
      }
      atomic_store_explicit(&pstP->u32Rd, u32Rd + u32Take, memory_order_release);
    } else if (atomic_load_explicit(&pstP->bPrimed, memory_order_acquire)) {
      atomic_store_explicit(&pstP->bPrimed, DM_FALSE, memory_order_release);
    }
    if (u32Take < u32Want) { memset(pi16Dst + ((size_t)u32Take * AF_VW_AUD_PLAY_CH), 0, (size_t)(u32Want - u32Take) * u32Stride); }
    pstD->chunk->offset = 0u; pstD->chunk->stride = (int32)u32Stride; pstD->chunk->size = u32Want * u32Stride;
  }
  (void)pw_stream_queue_buffer(pstP->pstStream, pstBuf);
}

static void af__play_on_state(void *pvD, enum pw_stream_state eO, enum pw_stream_state eN, const char *pcE) {
  (void)pvD; (void)eO; (void)pcE;
  if (PW_STREAM_STATE_ERROR == eN) { af__schedule_aud_hotplug(DM_TRUE, DM_FALSE); }
}

static const struct pw_stream_events g_stPlayEv = {
    PW_VERSION_STREAM_EVENTS, .state_changed = af__play_on_state, .process = af__play_on_process};

static int af__play_ensure_locked(void) {
  af__pw_play_ctx_st *pstP = NULL;
  uint8 au8Pod[256];
  struct spa_pod_builder stB = SPA_POD_BUILDER_INIT(au8Pod, sizeof(au8Pod));
  struct spa_audio_info_raw stInfo;
  const struct spa_pod *apstParams[1];
  if (NULL != g_pstPlay) { return DM_SUCCESS; }
  (void)pthread_once(&g_stVwPwOnce, af__vw_pw_init_cb);
  pstP = (af__pw_play_ctx_st *)dm_calloc_tag(1u, sizeof(*pstP), AF_TAG_VIEWER_OS);
  if (NULL == pstP) { return DM_ALLOC; }
  pstP->pstLoop = pw_thread_loop_new("af_vw_play", NULL);
  if (NULL == pstP->pstLoop) { dm_free_tag(pstP); return DM_FAILD; }
  pstP->pstStream = pw_stream_new_simple(
      pw_thread_loop_get_loop(pstP->pstLoop), "Afar Playback",
      pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Playback",
                        PW_KEY_MEDIA_ROLE, "Screen", PW_KEY_APP_ID, "com.afar.viewer", NULL),
      &g_stPlayEv, pstP);
  if (NULL == pstP->pstStream) { pw_thread_loop_destroy(pstP->pstLoop); dm_free_tag(pstP); return DM_FAILD; }
  memset(&stInfo, 0, sizeof(stInfo));
  stInfo.format = SPA_AUDIO_FORMAT_S16_LE; stInfo.rate = AF_VW_AUD_RATE; stInfo.channels = AF_VW_AUD_PLAY_CH;
  apstParams[0] = spa_format_audio_raw_build(&stB, SPA_PARAM_EnumFormat, &stInfo);
  (void)pw_stream_connect(pstP->pstStream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                          PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                          apstParams, 1u);
  if (0 != pw_thread_loop_start(pstP->pstLoop)) {
    pw_stream_destroy(pstP->pstStream); pw_thread_loop_destroy(pstP->pstLoop); dm_free_tag(pstP); return DM_FAILD;
  }
  g_pstPlay = pstP;
  return DM_SUCCESS;
}

int af_vw_lin_audio_play(dm_in const af_cli_aud_pcm_st *pstPcm) {
  af__pw_play_ctx_st *pstP = NULL;
  uint32 u32Wr = 0u, u32Rd = 0u, u32Free = 0u, u32Put = 0u;
  if ((NULL == pstPcm) || (NULL == pstPcm->pi16Samples) || (0u == pstPcm->u32Frames)) { return DM_INVALID; }
  (void)pthread_mutex_lock(&g_stAudMtx);
  if (DM_SUCCESS != af__play_ensure_locked()) { (void)pthread_mutex_unlock(&g_stAudMtx); return DM_UNSUPPORTED; }
  pstP = g_pstPlay;
  if (pstPcm->bDiscontinuity) { atomic_store_explicit(&pstP->bPrimed, DM_FALSE, memory_order_release); }
  u32Wr = atomic_load_explicit(&pstP->u32Wr, memory_order_relaxed);
  u32Rd = atomic_load_explicit(&pstP->u32Rd, memory_order_acquire);
  u32Free = AF_VW_RING_CAP - (u32Wr - u32Rd);
  u32Put = (pstPcm->u32Frames < u32Free) ? pstPcm->u32Frames : u32Free;
  if (u32Put > 0u) {
    uint32 u32Idx = u32Wr & AF_VW_RING_MASK, u32First = AF_VW_RING_CAP - u32Idx;
    if (u32First > u32Put) { u32First = u32Put; }
    memcpy(pstP->ai16Ring + ((size_t)u32Idx * AF_VW_AUD_PLAY_CH), pstPcm->pi16Samples,
           (size_t)u32First * AF_VW_AUD_PLAY_CH * sizeof(int16));
    if (u32Put > u32First) {
      memcpy(pstP->ai16Ring, pstPcm->pi16Samples + ((size_t)u32First * AF_VW_AUD_PLAY_CH),
             (size_t)(u32Put - u32First) * AF_VW_AUD_PLAY_CH * sizeof(int16));
    }
    atomic_store_explicit(&pstP->u32Wr, u32Wr + u32Put, memory_order_release);
  }
  (void)pthread_mutex_unlock(&g_stAudMtx);
  return DM_SUCCESS;
}

static void af__mic_on_core_done(void *pvData, uint32_t u32Id, int iSeq) {
  af__pw_mic_ctx_st *pstM = (af__pw_mic_ctx_st *)pvData;
  if ((NULL != pstM) && (PW_ID_CORE == u32Id) && (iSeq == pstM->iSyncSeq)) {
    pstM->bSyncDone = DM_TRUE;
    pw_thread_loop_signal(pstM->pstLoop, false);
  }
}

static void af__mic_on_global(void *pvData, uint32_t u32Id, uint32_t u32Perm, const char *pcType,
                              uint32_t u32Ver, const struct spa_dict *pstProps) {
  af__pw_mic_ctx_st *pstM = (af__pw_mic_ctx_st *)pvData;
  const char *pcClass = NULL, *pcName = NULL, *pcDesc = NULL;
  (void)u32Perm; (void)u32Ver;
  if ((NULL == pstM) || (NULL == pcType) || (NULL == pstProps) || (0 != strcmp(pcType, PW_TYPE_INTERFACE_Node))) { return; }
  pcClass = spa_dict_lookup(pstProps, PW_KEY_MEDIA_CLASS);
  pcName = spa_dict_lookup(pstProps, PW_KEY_NODE_NAME);
  pcDesc = spa_dict_lookup(pstProps, PW_KEY_NODE_DESCRIPTION);
  af_vw_lin_mic_sel_on_node(&pstM->stSel, u32Id, pcClass, pcName, pcDesc);
  if (af_vw_lin_mic_is_virtual(pcName) || af_vw_lin_mic_is_virtual(pcDesc)) {
    DM_LOG_INFO("vw_lin_media excluding virtual mic node id=%u name=%s", (unsigned)u32Id, (NULL != pcName) ? pcName : "");
    if (0u == pstM->stSel.u32PhysCnt) { atomic_store(&pstM->bVirtualBlocked, DM_TRUE); }
  }
}

static void af__mic_on_global_remove(void *pvData, uint32_t u32Id) {
  af__pw_mic_ctx_st *pstM = (af__pw_mic_ctx_st *)pvData;
  uint32 u32Bound = 0u;
  if (NULL == pstM) { return; }
  u32Bound = pstM->stSel.u32SelectedPhysId;
  af_vw_lin_mic_sel_on_remove(&pstM->stSel, u32Id);
  if (((0u != u32Bound) && (u32Bound == u32Id)) || (0u == pstM->stSel.u32PhysCnt)) {
    atomic_store(&pstM->bVirtualBlocked, DM_TRUE);
    af__schedule_aud_hotplug(DM_FALSE, DM_TRUE);
  }
}

static void af__mic_on_process(void *pvData) {
  af__pw_mic_ctx_st *pstM = (af__pw_mic_ctx_st *)pvData;
  struct pw_buffer *pstBuf = NULL;
  struct spa_data *pstD = NULL;
  if ((NULL == pstM) || (NULL == pstM->pstStream) || atomic_load(&pstM->bStopping)) { return; }
  pstBuf = pw_stream_dequeue_buffer(pstM->pstStream);
  if (NULL == pstBuf) { return; }
  pstD = &pstBuf->buffer->datas[0];
  if ((NULL != pstD->data) && (NULL != pstD->chunk) && (!atomic_load(&pstM->bVirtualBlocked))) {
    uint32 u32Frames = pstD->chunk->size / (uint32)sizeof(int16), u32Off = 0u;
    const int16 *pi16Src = (const int16 *)(const void *)((const uint8 *)pstD->data + pstD->chunk->offset);
    while (u32Off < u32Frames) {
      uint32 u32Need = AF_VW_AUD_FRAME_960 - pstM->u32Accum;
      uint32 u32Take = ((u32Frames - u32Off) < u32Need) ? (u32Frames - u32Off) : u32Need;
      memcpy(pstM->ai16Accum + pstM->u32Accum, pi16Src + u32Off, (size_t)u32Take * sizeof(int16));
      pstM->u32Accum += u32Take; u32Off += u32Take;
      if (pstM->u32Accum >= AF_VW_AUD_FRAME_960) {
        af_cli_aud_pcm_st stPcm = {pstM->ai16Accum, AF_VW_AUD_FRAME_960, AF_VW_AUD_MIC_CH, DM_FALSE};
        (void)af_client_push_mic_pcm(&stPcm);
        pstM->u32Accum = 0u;
      }
    }
  }
  (void)pw_stream_queue_buffer(pstM->pstStream, pstBuf);
}

static void af__mic_on_state(void *pvD, enum pw_stream_state eO, enum pw_stream_state eN, const char *pcE) {
  (void)pvD; (void)eO; (void)pcE;
  if (PW_STREAM_STATE_ERROR == eN) { af__schedule_aud_hotplug(DM_FALSE, DM_TRUE); }
}

static const struct pw_core_events g_stMicCoreEv = {PW_VERSION_CORE_EVENTS, .done = af__mic_on_core_done};
static const struct pw_registry_events g_stMicRegEv = {
    PW_VERSION_REGISTRY_EVENTS, .global = af__mic_on_global, .global_remove = af__mic_on_global_remove};
static const struct pw_stream_events g_stMicEv = {
    PW_VERSION_STREAM_EVENTS, .state_changed = af__mic_on_state, .process = af__mic_on_process};

static void af__mic_stop_locked(void) {
  af__pw_mic_ctx_st *pstM = g_pstMic;
  if (NULL == pstM) { return; }
  g_pstMic = NULL; atomic_store(&pstM->bStopping, DM_TRUE);
  if (NULL != pstM->pstLoop) { pw_thread_loop_stop(pstM->pstLoop); }
  if (NULL != pstM->pstStream) { pw_stream_destroy(pstM->pstStream); }
  if (NULL != pstM->pstReg) {
    if (pstM->bRegHooked) { spa_hook_remove(&pstM->stRegHook); }
    pw_proxy_destroy((struct pw_proxy *)pstM->pstReg);
  }
  if (NULL != pstM->pstCore) {
    if (pstM->bCoreHooked) { spa_hook_remove(&pstM->stCoreHook); }
    (void)pw_core_disconnect(pstM->pstCore);
  }
  if (NULL != pstM->pstCtx) { pw_context_destroy(pstM->pstCtx); }
  if (NULL != pstM->pstLoop) { pw_thread_loop_destroy(pstM->pstLoop); }
  dm_free_tag(pstM);
}

static int af__mic_connect_phys(dm_io af__pw_mic_ctx_st *pstM, dm_in uint32 u32TargetId) {
  uint8 au8Pod[256];
  struct spa_pod_builder stB = SPA_POD_BUILDER_INIT(au8Pod, sizeof(au8Pod));
  struct spa_audio_info_raw stInfo;
  const struct spa_pod *apstParams[1];
  char acTarget[24];
  (void)snprintf(acTarget, sizeof(acTarget), "%u", (unsigned)u32TargetId);
  pstM->pstStream = pw_stream_new(
      pstM->pstCore, "Afar Mic Capture",
      pw_properties_new(PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture",
                        PW_KEY_MEDIA_ROLE, "Communication", PW_KEY_APP_ID, "com.afar.viewer",
                        PW_KEY_TARGET_OBJECT, acTarget, PW_KEY_NODE_DONT_RECONNECT, "true", NULL));
  if (NULL == pstM->pstStream) { return DM_FAILD; }
  pw_stream_add_listener(pstM->pstStream, &pstM->stStreamHook, &g_stMicEv, pstM);
  memset(&stInfo, 0, sizeof(stInfo));
  stInfo.format = SPA_AUDIO_FORMAT_S16_LE; stInfo.rate = AF_VW_AUD_RATE; stInfo.channels = AF_VW_AUD_MIC_CH;
  apstParams[0] = spa_format_audio_raw_build(&stB, SPA_PARAM_EnumFormat, &stInfo);
  if (0 != pw_stream_connect(pstM->pstStream, PW_DIRECTION_INPUT, u32TargetId,
                             PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                             apstParams, 1u)) {
    return DM_FAILD;
  }
  pstM->stSel.u32SelectedPhysId = u32TargetId;
  return DM_SUCCESS;
}

int af_vw_lin_audio_mic_ctrl(dm_in bool_t bEnable, dm_in bool_t bLoopbackGuard) {
  af__pw_mic_ctx_st *pstM = NULL;
  uint32 u32TargetId = 0u;
  bool_t bBlocked = DM_TRUE;
  int iRc = DM_SUCCESS;
  (void)pthread_mutex_lock(&g_stAudMtx);
  if ((!bEnable) || bLoopbackGuard) { af__mic_stop_locked(); (void)pthread_mutex_unlock(&g_stAudMtx); return DM_SUCCESS; }
  if (NULL != g_pstMic) { (void)pthread_mutex_unlock(&g_stAudMtx); return DM_SUCCESS; }
  (void)pthread_once(&g_stVwPwOnce, af__vw_pw_init_cb);
  pstM = (af__pw_mic_ctx_st *)dm_calloc_tag(1u, sizeof(*pstM), AF_TAG_VIEWER_OS);
  if (NULL == pstM) { (void)pthread_mutex_unlock(&g_stAudMtx); return DM_ALLOC; }
  atomic_store(&pstM->bVirtualBlocked, DM_TRUE);
  pstM->pstLoop = pw_thread_loop_new("af_vw_mic", NULL);
  if (NULL != pstM->pstLoop) { pstM->pstCtx = pw_context_new(pw_thread_loop_get_loop(pstM->pstLoop), NULL, 0); }
  if (NULL != pstM->pstCtx) { pstM->pstCore = pw_context_connect(pstM->pstCtx, NULL, 0); }
  if ((NULL == pstM->pstCore) || (0 != pw_thread_loop_start(pstM->pstLoop))) {
    g_pstMic = pstM; af__mic_stop_locked(); (void)pthread_mutex_unlock(&g_stAudMtx); return DM_UNSUPPORTED;
  }
  pw_thread_loop_lock(pstM->pstLoop);
  pw_core_add_listener(pstM->pstCore, &pstM->stCoreHook, &g_stMicCoreEv, pstM); pstM->bCoreHooked = DM_TRUE;
  pstM->pstReg = pw_core_get_registry(pstM->pstCore, PW_VERSION_REGISTRY, 0);
  if (NULL != pstM->pstReg) { pw_registry_add_listener(pstM->pstReg, &pstM->stRegHook, &g_stMicRegEv, pstM); pstM->bRegHooked = DM_TRUE; }
  pstM->iSyncSeq = pw_core_sync(pstM->pstCore, PW_ID_CORE, 0);
  while (!pstM->bSyncDone) { if (0 != pw_thread_loop_timed_wait(pstM->pstLoop, 1)) { break; } }
  if (!af_vw_lin_mic_sel_resolve(&pstM->stSel, bLoopbackGuard, &u32TargetId, &bBlocked) || bBlocked) {
    atomic_store(&pstM->bVirtualBlocked, DM_TRUE);
    iRc = AF_ERR_CLI_UNSUPPORTED;
  } else {
    iRc = af__mic_connect_phys(pstM, u32TargetId);
    if (DM_SUCCESS == iRc) { atomic_store(&pstM->bVirtualBlocked, DM_FALSE); }
  }
  pw_thread_loop_unlock(pstM->pstLoop);
  g_pstMic = pstM;
  if (DM_SUCCESS != iRc) { af__mic_stop_locked(); }
  (void)pthread_mutex_unlock(&g_stAudMtx);
  return iRc;
}

/* ---- Avahi _afar._tcp mDNS 浏览 ---- */

typedef struct af__mdns_browse {
  AvahiSimplePoll *pPoll; af_cli_mdns_item_st *pastOut;
  uint32 u32Cap; uint32 u32Cnt; uint32 u32PendingRes; bool_t bAllForNow;
} af__mdns_browse_st;

static void af__mdns_add_addr(dm_io af_cli_mdns_item_st *pstIt, dm_in const char *pcAddr) {
  uint32 i = 0u;
  for (i = 0u; i < pstIt->u32AddrCnt; i++) { if (0 == strcmp(pstIt->aacAddrs[i], pcAddr)) { return; } }
  if (pstIt->u32AddrCnt < AF_CLI_MAX_ADDRS) {
    (void)snprintf(pstIt->aacAddrs[pstIt->u32AddrCnt++], sizeof(pstIt->aacAddrs[0]), "%s", pcAddr);
  }
}

static void af__mdns_parse_txt(dm_io af_cli_mdns_item_st *pstIt, dm_in AvahiStringList *pTxt) {
  AvahiStringList *pCur = NULL;
  for (pCur = pTxt; NULL != pCur; pCur = avahi_string_list_get_next(pCur)) {
    const char *pcS = (const char *)avahi_string_list_get_text(pCur);
    if (NULL == pcS) { continue; }
    if (0 == strncmp(pcS, "os=", 3u)) { (void)snprintf(pstIt->acHostOs, sizeof(pstIt->acHostOs), "%s", pcS + 3u); }
    else if (0 == strncmp(pcS, "fp=", 3u)) { (void)snprintf(pstIt->acFpHint, sizeof(pstIt->acFpHint), "%s", pcS + 3u); }
    else if (0 == strncmp(pcS, "fingerprint=", 12u)) { (void)snprintf(pstIt->acFpHint, sizeof(pstIt->acFpHint), "%s", pcS + 12u); }
  }
}

static void af__mdns_resolve_cb(AvahiServiceResolver *pRes, AvahiIfIndex iIf, AvahiProtocol eProto,
                                AvahiResolverEvent eEv, const char *pcName, const char *pcType,
                                const char *pcDom, const char *pcHost, const AvahiAddress *pAddr,
                                uint16_t u16Port, AvahiStringList *pTxt, AvahiLookupResultFlags uFl, void *pvU) {
  af__mdns_browse_st *pstB = (af__mdns_browse_st *)pvU;
  (void)iIf; (void)eProto; (void)pcType; (void)pcDom; (void)uFl;
  if ((NULL != pstB) && (AVAHI_RESOLVER_FOUND == eEv) && (NULL != pAddr) && (NULL != pcName)) {
    char acIp[AVAHI_ADDRESS_STR_MAX], acHostPort[64];
    uint32 i = 0u;
    af_cli_mdns_item_st *pstSlot = NULL;
    avahi_address_snprint(acIp, sizeof(acIp), pAddr);
    (void)snprintf(acHostPort, sizeof(acHostPort), (AVAHI_PROTO_INET6 == pAddr->proto) ? "[%s]:%u" : "%s:%u",
                   acIp, (unsigned)u16Port);
    for (i = 0u; i < pstB->u32Cnt; i++) {
      if (0 == strcmp(pstB->pastOut[i].acName, pcName)) { pstSlot = &pstB->pastOut[i]; break; }
    }
    if ((NULL == pstSlot) && (pstB->u32Cnt < pstB->u32Cap)) {
      pstSlot = &pstB->pastOut[pstB->u32Cnt++];
      memset(pstSlot, 0, sizeof(*pstSlot));
      (void)snprintf(pstSlot->acName, sizeof(pstSlot->acName), "%s", pcName);
      (void)snprintf(pstSlot->acHost, sizeof(pstSlot->acHost), "%s", (NULL != pcHost) ? pcHost : "");
      pstSlot->u16Port = u16Port;
    }
    if (NULL != pstSlot) { af__mdns_add_addr(pstSlot, acHostPort); af__mdns_parse_txt(pstSlot, pTxt); }
  }
  if ((NULL != pstB) && (pstB->u32PendingRes > 0u)) { pstB->u32PendingRes--; }
  avahi_service_resolver_free(pRes);
}

static void af__mdns_browse_cb(AvahiServiceBrowser *pBr, AvahiIfIndex iIf, AvahiProtocol eProto,
                               AvahiBrowserEvent eEv, const char *pcName, const char *pcType,
                               const char *pcDom, AvahiLookupResultFlags uFl, void *pvU) {
  af__mdns_browse_st *pstB = (af__mdns_browse_st *)pvU;
  AvahiClient *pCli = avahi_service_browser_get_client(pBr);
  (void)uFl;
  if (NULL == pstB) { return; }
  if ((AVAHI_BROWSER_NEW == eEv) && (NULL != pCli)) {
    if (NULL != avahi_service_resolver_new(pCli, iIf, eProto, pcName, pcType, pcDom,
                                           AVAHI_PROTO_UNSPEC, (AvahiLookupFlags)0, af__mdns_resolve_cb, pstB)) {
      pstB->u32PendingRes++;
    }
  } else if (AVAHI_BROWSER_ALL_FOR_NOW == eEv) { pstB->bAllForNow = DM_TRUE; }
}

int af_vw_lin_mdns_browse(dm_in uint32 u32TimeoutMs, dm_out af_cli_mdns_item_st *pastOut,
                          dm_in uint32 u32Cap, dm_out uint32 *pu32Count) {
  af__mdns_browse_st stB;
  AvahiClient *pCli = NULL;
  AvahiServiceBrowser *pBr = NULL;
  int iErr = 0;
  uint64 u64EndNs = 0u;
  if ((NULL == pastOut) || (0u == u32Cap) || (NULL == pu32Count)) { return DM_INVALID; }
  *pu32Count = 0u; memset(&stB, 0, sizeof(stB));
  stB.pastOut = pastOut; stB.u32Cap = u32Cap;
  stB.pPoll = avahi_simple_poll_new();
  if (NULL == stB.pPoll) { return DM_ALLOC; }
  pCli = avahi_client_new(avahi_simple_poll_get(stB.pPoll), AVAHI_CLIENT_NO_FAIL, NULL, NULL, &iErr);
  if (NULL == pCli) { avahi_simple_poll_free(stB.pPoll); return DM_UNSUPPORTED; }
  pBr = avahi_service_browser_new(pCli, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC, "_afar._tcp", NULL,
                                  (AvahiLookupFlags)0, af__mdns_browse_cb, &stB);
  if (NULL != pBr) {
    uint32 u32Tmo = (u32TimeoutMs > 0u) ? u32TimeoutMs : 1500u;
    u64EndNs = dm_hrtime() + ((uint64)u32Tmo * 1000000ULL);
    while (dm_hrtime() < u64EndNs) {
      if (stB.bAllForNow && (0u == stB.u32PendingRes)) { break; }
      if (0 != avahi_simple_poll_iterate(stB.pPoll, 50)) { break; }
    }
    (void)avahi_service_browser_free(pBr);
  }
  avahi_client_free(pCli); avahi_simple_poll_free(stB.pPoll);
  *pu32Count = stB.u32Cnt;
  return DM_SUCCESS;
}

/* ---- PipeWire 离回调热插拔重建工作线程 ---- */

static void af__play_destroy_detached(dm_io af__pw_play_ctx_st *pstP) {
  if (NULL == pstP) { return; }
  atomic_store(&pstP->bStopping, DM_TRUE);
  if (NULL != pstP->pstLoop) { pw_thread_loop_stop(pstP->pstLoop); }
  if (NULL != pstP->pstStream) { pw_stream_destroy(pstP->pstStream); }
  if (NULL != pstP->pstLoop) { pw_thread_loop_destroy(pstP->pstLoop); }
  dm_free_tag(pstP);
}

static bool_t af__hp_rebuild_play(void) {
  af__pw_play_ctx_st *pstOld = NULL;
  (void)pthread_mutex_lock(&g_stAudMtx);
  pstOld = g_pstPlay; g_pstPlay = NULL;
  (void)pthread_mutex_unlock(&g_stAudMtx);
  if (NULL == pstOld) { return DM_TRUE; }
  af__play_destroy_detached(pstOld);
  for (uint32 uTry = 0u; uTry < 3u; uTry++) {
    int iRc = DM_FAILD;
    if (uTry > 0u) { (void)usleep(200000u); }
    if (atomic_load(&g_bHpStop)) { return DM_TRUE; }
    (void)pthread_mutex_lock(&g_stAudMtx);
    iRc = af__play_ensure_locked();
    (void)pthread_mutex_unlock(&g_stAudMtx);
    if (DM_SUCCESS == iRc) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static bool_t af__hp_rebuild_mic(void) {
  bool_t bHad = DM_FALSE;
  (void)pthread_mutex_lock(&g_stAudMtx);
  bHad = (NULL != g_pstMic) ? DM_TRUE : DM_FALSE;
  if (bHad) { af__mic_stop_locked(); }
  (void)pthread_mutex_unlock(&g_stAudMtx);
  if (!bHad) { return DM_TRUE; }
  for (uint32 uTry = 0u; uTry < 3u; uTry++) {
    if (uTry > 0u) { (void)usleep(200000u); }
    if (atomic_load(&g_bHpStop)) { return DM_TRUE; }
    if (DM_SUCCESS == af_vw_lin_audio_mic_ctrl(DM_TRUE, DM_FALSE)) { return DM_TRUE; }
  }
  return DM_FALSE;
}

static void *af__hp_worker(void *pvArg) {
  (void)pvArg;
  for (;;) {
    bool_t bOut = DM_FALSE, bMic = DM_FALSE, bStop = DM_FALSE;
    (void)pthread_mutex_lock(&g_stHpMtx);
    while ((!atomic_load(&g_bHpStop)) && (!g_bHpOutPend) && (!g_bHpMicPend)) {
      (void)pthread_cond_wait(&g_stHpCond, &g_stHpMtx);
    }
    bStop = atomic_load(&g_bHpStop); bOut = g_bHpOutPend; bMic = g_bHpMicPend;
    g_bHpOutPend = DM_FALSE; g_bHpMicPend = DM_FALSE;
    (void)pthread_mutex_unlock(&g_stHpMtx);
    if (bStop) { break; }
    {
      bool_t bOutLost = (bOut && (!af__hp_rebuild_play())) ? DM_TRUE : DM_FALSE;
      bool_t bMicLost = (bMic && (!af__hp_rebuild_mic())) ? DM_TRUE : DM_FALSE;
      if (bOutLost || bMicLost) { af_client_on_audio_dev_changed(bOutLost, bMicLost); }
    }
  }
  return NULL;
}

/* ---- 媒体子系统生命周期 ---- */

int af_vw_lin_media_init(void) {
  GError *pErr = NULL;
  atomic_store(&g_bHpStop, DM_FALSE); g_bHpOutPend = DM_FALSE; g_bHpMicPend = DM_FALSE;
  if ((!g_bHpThrRun) && (0 == pthread_create(&g_stHpThr, NULL, af__hp_worker, NULL))) { g_bHpThrRun = DM_TRUE; }
  g_pSysBus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &pErr);
  if (NULL != pErr) { g_error_free(pErr); }
  if (NULL != g_pSysBus) {
    g_uUpowerSubId = g_dbus_connection_signal_subscribe(
        g_pSysBus, "org.freedesktop.UPower", "org.freedesktop.DBus.Properties", "PropertiesChanged",
        NULL, "org.freedesktop.UPower.Device", G_DBUS_SIGNAL_FLAGS_NONE, af__on_upower_changed, NULL, NULL);
    g_uSleepSubId = g_dbus_connection_signal_subscribe(
        g_pSysBus, "org.freedesktop.login1", "org.freedesktop.login1.Manager", "PrepareForSleep",
        "/org/freedesktop/login1", NULL, G_DBUS_SIGNAL_FLAGS_NONE, af__on_prepare_for_sleep, NULL, NULL);
  }
  return DM_SUCCESS;
}

void af_vw_lin_media_fini(void) {
  af__pw_play_ctx_st *pstP = NULL;
  if (g_bHpThrRun) {
    (void)pthread_mutex_lock(&g_stHpMtx);
    atomic_store(&g_bHpStop, DM_TRUE); (void)pthread_cond_signal(&g_stHpCond);
    (void)pthread_mutex_unlock(&g_stHpMtx);
    (void)pthread_join(g_stHpThr, NULL);
    g_bHpThrRun = DM_FALSE;
  }
  if ((NULL != g_pSysBus) && (0u != g_uSleepSubId)) {
    g_dbus_connection_signal_unsubscribe(g_pSysBus, g_uSleepSubId); g_uSleepSubId = 0u;
  }
  if ((NULL != g_pSysBus) && (0u != g_uUpowerSubId)) {
    g_dbus_connection_signal_unsubscribe(g_pSysBus, g_uUpowerSubId); g_uUpowerSubId = 0u;
  }
  if (NULL != g_pSysBus) { g_object_unref(g_pSysBus); g_pSysBus = NULL; }
  (void)pthread_mutex_lock(&g_stAudMtx);
  af__mic_stop_locked();
  pstP = g_pstPlay; g_pstPlay = NULL;
  (void)pthread_mutex_unlock(&g_stAudMtx);
  af__play_destroy_detached(pstP);
}
