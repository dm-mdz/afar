/**
 * @file    af_client_internal.h
 * @brief   libaf_client 内部共享状态、结构体与跨子模块契约（供 零冲突并行开发）。
 *          SPDX-License-Identifier: Apache-2.0
 */
#ifndef AF_CLIENT_INTERNAL_H
#define AF_CLIENT_INTERNAL_H

#include "af_client.h"
#include "base/af_json.h"

#include <dm.h>
#include <dm/crypto.h>
#include <dm/diag.h>
#include <dm/log.h>
#include <dm/mem.h>
#include <dm/sha256.h>

#include <stdatomic.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- 1. 内存标签与容量常量 ---- */
#define AF_TAG_CLIENT_STORE      AF_TAG_CLIENT_CORE

#define AF_CLI_ID_MAX            65u
#define AF_CLI_NAME_MAX          65u
#define AF_CLI_ADDR_MAX          96u
#define AF_CLI_HOST_OS_MAX       16u
#define AF_CLI_PATH_MAX          512u
#define AF_CLI_TOKEN_MAX         256u
#define AF_CLI_STORE_VER         1u
#define AF_CLI_STORE_FILE_MAX    (1024u * 1024u)
#define AF_CLI_CERT_FILE_MAX     (64u * 1024u)
#define AF_CLI_SEC_KEY_MAX       96u
#define AF_CLI_HUD_DISPS_MAX     4096u

#define AF_CLI_HTTP_CONN_MS      3000u
#define AF_CLI_HTTP_READ_MS      10000u
#define AF_CLI_HTTP_PROBE_MS     800u
#define AF_CLI_HTTP_JSON_MAX     (1024u * 1024u)
#define AF_CLI_HTTP_BODY_MAX     AF_CLI_CLIP_PNG_MAX

#define AF_CLI_DEFAULT_SCREEN_W  1920u
#define AF_CLI_DEFAULT_SCREEN_H  1080u

/* ---- 2. 已配对设备元数据（clients.json 持久化，严禁落盘明文 Token/密码） ---- */
typedef struct af_cli_dev
{
  char acId[AF_CLI_ID_MAX];
  char acName[AF_CLI_NAME_MAX];
  char acFp[AF_CLI_FP_HEX_LEN + 1u];
  char acHostOs[AF_CLI_HOST_OS_MAX];
  char aacAddrs[AF_CLI_MAX_ADDRS][AF_CLI_ADDR_MAX];
  uint32 u32AddrCnt;
  char aacWiredAddrs[AF_CLI_MAX_ADDRS][AF_CLI_ADDR_MAX];
  uint32 u32WiredAddrCnt;
  char acLastAddr[AF_CLI_ADDR_MAX];
  char acMode[16];
  bool_t bChroma444;
  char acChroma444Src[16]; /* "auto" | "user" | "fallback" */
  bool_t bMicEnabled;
  bool_t bAudioDown;
  bool_t bFileVault;
  bool_t bCanRemote;
  bool_t bPasswordSaved;
  bool_t bSupportsDirect;
  bool_t bDirectCapSet;
  bool_t bSwitchProbing;
  uint64 u64LastUsedMs;
  uint64 u64PairedAtMs;
  char acLastState[16];
} af_cli_dev_st;

/* ---- 3. 直连活动会话状态与 5 把 HKDF-SHA256 派生子密钥 ---- */
typedef struct af_cli_sess
{
  uint64 u64Gen;
  char acDevId[AF_CLI_ID_MAX];
  char acDevName[AF_CLI_NAME_MAX];
  char acPeerAddr[AF_CLI_ADDR_MAX];
  char acPeerFp[AF_CLI_FP_HEX_LEN + 1u];
  char acSessionId[32];
  uint8 au8SidBe[8];
  uint16 u16HttpPort;
  uint16 u16VideoPort;
  uint16 u16InputPort;
  uint16 u16AudioPort;
  uint16 u16Width;
  uint16 u16Height;
  uint16 u16Fps;
  bool_t bChroma444;
  bool_t bNoCursor;
  bool_t bAudioDown;
  bool_t bMicOn;
  bool_t bAudioUpAvailable;
  bool_t bLoopbackGuard;
  bool_t bFirstFrameSeen;
  bool_t bWiredTransport;
  bool_t bWiredLowJitter;
  bool_t bHostSuspended;
  uint32 u32ProbeRttMs;
  uint32 u32ProbeRttUs;
  uint64 u64StartMs;
  uint64 u64LastHbMs;
  uint32 u32ReconnAttempt;
  af_cli_end_reason_et eEndReason;
  uint8 au8KeyVidAuth[32];
  uint8 au8KeyInI2M[32];
  uint8 au8KeyCtlM2I[32];
  uint8 au8KeyAudM2I[32];
  uint8 au8KeyAudI2M[32];
} af_cli_sess_st;

typedef struct af_cli_sess_snap
{
  af_cli_state_et eState;
  uint64 u64Gen;
  char acDevId[AF_CLI_ID_MAX];
  char acDevName[AF_CLI_NAME_MAX];
  char acPeerAddr[AF_CLI_ADDR_MAX];
  char acPeerFp[AF_CLI_FP_HEX_LEN + 1u];
  char acHudMode[16];
  uint16 u16HttpPort;
  bool_t bAudioDown;
  bool_t bMicOn;
  bool_t bAudioUpAvailable;
  bool_t bLoopbackGuard;
  bool_t bWiredLowJitter;
  bool_t bHostSuspended;
  uint32 u32ProbeRttUs;
} af_cli_sess_snap_st;

/* ---- 4. DFX L1 原子计数 / L2 环形跃迁与 5s 限流 / L3 动态追踪 ---- */
typedef struct af_cli_dfx
{
  dm_diag_u64_st stVidRxPkts;
  dm_diag_u64_st stVidFecRec;
  dm_diag_u64_st stVidDecFrames;
  dm_diag_u64_st stVidDropFrames;
  dm_diag_u64_st stIdrReqCnt;
  dm_diag_u64_st stInTxPkts;
  dm_diag_u64_st stAudRxUnderrun;
  dm_diag_u64_st stAudTxPkts;
  dm_diag_u64_st stAeadErrCnt;
  dm_diag_u64_st stRttMs;
  dm_diag_u64_st stFpsAvg;

  dm_mutex_t stRingMtx;
  bool_t bRingMtxInit;
  af_cli_diag_trans_st astTrans[AF_CLI_DIAG_RING_MAX];
  uint32 u32TransHead;
  uint32 u32TransCnt;

  dm_diag_u64_st stWarnVidNs;
  dm_diag_u64_st stWarnAudNs;
  dm_diag_u64_st stWarnInNs;
  dm_diag_u64_st stWarnNetNs;
  dm_diag_u64_st stWarnSecNs;

  dm_diag_u64_st stTraceVidNs;
  dm_diag_u64_st stTraceInNs;
  dm_diag_u64_st stTraceAudNs;
  dm_diag_u64_st stTraceHudNs;
} af_cli_dfx_st;

/* ---- 5. libaf_client 全局唯一内部上下文 ---- */
typedef struct af_cli_ctx
{
  bool_t bInited;
  bool_t bStarted;
  _Atomic bool_t bStopping;

  char acDataDir[AF_CLI_PATH_MAX];
  char acClientsPath[AF_CLI_PATH_MAX];
  char acCertPath[AF_CLI_PATH_MAX];
  char acDeviceName[AF_CLI_NAME_MAX];
  af_cli_plat_ops_st stOps;
  af_cli_caps_st stCaps;
  bool_t bCodec444RuntimeBlocked;

  dm_mutex_t stStoreMtx;
  bool_t bStoreMtxInit;
  dm_mutex_t stSecretMtx;
  bool_t bSecretMtxInit;
  dm_mutex_t stSessMtx;
  bool_t bSessMtxInit;
  af_cli_dev_st astDevs[AF_CLI_MAX_DEVS];
  uint32 u32DevCnt;
  uint64 u64Rev;
  uint64 u64NextGen;
  char acSelfFp[AF_CLI_FP_HEX_LEN + 1u];
  uint64 u64SelfFpLastCheckMs;

  _Atomic bool_t bUseZh;
  bool_t bSwitchProbing;
  uint64 u64SwitchProbeGen;
  uint32 u32ScreenW;
  uint32 u32ScreenH;
  af_cli_state_et eState;
  char acHudMode[16];
  uint32 u32TickTimer;
  uint64 u64HudDispGen;
  bool_t bHudDispMirrored;
  char acHudDispsJson[AF_CLI_HUD_DISPS_MAX];

  af_cli_sess_st stSess;
  af_cli_dfx_st stDfx;
} af_cli_ctx_st;

extern af_cli_ctx_st g_stAfCli;

/* ---- 6. HTTPS/1.1 短连接与地址解析契约（af_client_http.c） ---- */
typedef struct af_cli_http_addr
{
  char acHost[AF_CLI_ADDR_MAX];
  uint16 u16Port;
  bool_t bIsIpv6;
  bool_t bIsLoopback;
} af_cli_http_addr_st;

typedef struct af_cli_http_req
{
  const char *pcMethod;
  const char *pcAddr;
  const char *pcPath;
  const char *pcBearer;
  const char *pcContentType;
  const uint8 *pu8Body;
  uint32 u32BodyLen;
  const char *pcPinFp;
  bool_t bCaptureFp;
  bool_t bSensitiveResp;
  uint32 u32ConnMs;
  uint32 u32ReadMs;
  uint32 u32MaxResp;
} af_cli_http_req_st;

typedef struct af_cli_http_resp
{
  uint32 u32Status;
  uint8 *pu8Body;
  uint32 u32BodyLen;
  uint32 u32BodyCap;
  bool_t bSensitive;
  char acPeerFp[AF_CLI_FP_HEX_LEN + 1u];
} af_cli_http_resp_st;

typedef struct af_cli_probe_res
{
  char acBestAddr[AF_CLI_ADDR_MAX];
  uint32 u32RttMs;
  bool_t bIsWired;
} af_cli_probe_res_st;

/* ---- 7. store 模块内部契约（af_client_store.c） ---- */
int af_cli_store_init(dm_in const char *pcDataDir);
void af_cli_store_fini(void);
int af_cli_store_load(void);
int af_cli_store_save_async(void);
int af_cli_store_find(dm_in const char *pcId, dm_out af_cli_dev_st *pstOut);
int af_cli_store_find_by_fp(dm_in const char *pcFp, dm_out af_cli_dev_st *pstOut);
uint32 af_cli_store_snapshot(dm_out af_cli_dev_st *pastOut, dm_in uint32 u32Cap);
int af_cli_store_upsert(dm_in const af_cli_dev_st *pstDev, dm_out uint64 *pu64Rev);
int af_cli_store_remove(dm_in const char *pcId, dm_out uint64 *pu64Rev);
int af_cli_store_reorder(dm_in const char *const *ppcIds, dm_in uint32 u32Cnt,
                         dm_out uint64 *pu64Rev);
int af_cli_store_refresh_self_fp(dm_out char *pcOutHex, dm_in size_t uCap);
bool_t af_cli_is_self_fp(dm_in const char *pcFpHex);
bool_t af_cli_is_loopback_host(dm_in const char *pcHostOrAddr);
bool_t af_cli_is_self_mdns_item(dm_in const af_cli_mdns_item_st *pstItem);
void af_cli_store_set_state(dm_in const char *pcId, dm_in const char *pcState);
bool_t af_cli_store_effective_chroma444(dm_in const af_cli_dev_st *pstDev, dm_in bool_t bCap444);

/* ---- 7b. 统一密钥环 Key 构造、AF_LANE_DB 串行访问与会话只读快照（af_client_store.c） ---- */
void af_cli_sec_key_token(dm_in const char *pcId, dm_out char *pcOut, dm_in size_t uCap);
void af_cli_sec_key_password(dm_in const char *pcId, dm_out char *pcOut, dm_in size_t uCap);
int af_cli_secret_get(dm_in const char *pcKey, dm_out char *pcBuf, dm_in size_t uCap);
int af_cli_secret_set(dm_in const char *pcKey, dm_in const char *pcVal);
int af_cli_secret_del(dm_in const char *pcKey);
int af_cli_secret_get_token(dm_in const char *pcId, dm_out char *pcBuf, dm_in size_t uCap);
int af_cli_secret_get_token_on_db(dm_in const char *pcId, dm_out char *pcBuf, dm_in size_t uCap);
int af_cli_secret_set_token(dm_in const char *pcId, dm_in const char *pcVal);
int af_cli_secret_get_pw(dm_in const char *pcId, dm_out char *pcBuf, dm_in size_t uCap);
int af_cli_secret_set_pw(dm_in const char *pcId, dm_in const char *pcVal);
void af_cli_secret_del_dev(dm_in const char *pcId);
void af_cli_sess_lock(void);
void af_cli_sess_unlock(void);
void af_cli_sess_snapshot(dm_out af_cli_sess_snap_st *pstOut);
void af_cli_eval_js(dm_in const char *pcTarget, dm_in const char *pcFn, dm_in const char *pcArg);

/* ---- 8. http 模块内部契约（af_client_http.c） ---- */
int af_cli_http_parse_addr(dm_in const char *pcAddr, dm_out af_cli_http_addr_st *pstOut);
int af_cli_http_verify_fp(dm_in const char *pcPeerFp, dm_in const char *pcPinFp,
                          dm_in bool_t bCapture);
int af_cli_http_req_raw(dm_in const af_cli_http_req_st *pstReq,
                        dm_out af_cli_http_resp_st *pstResp);
int af_cli_http_req(dm_in const af_cli_http_req_st *pstReq, dm_out af_cli_http_resp_st *pstResp);
void af_cli_http_resp_free(dm_io af_cli_http_resp_st *pstResp);
int af_cli_http_probe_wired(dm_in const char *const *ppcAddrs, dm_in uint32 u32Cnt,
                            dm_in const char *pcPinFp, dm_out af_cli_probe_res_st *pstOut);
int af_cli_http_probe_wired_fast(dm_in const char *const *ppcAddrs, dm_in uint32 u32Cnt,
                                 dm_out char acWinner[AF_CLI_ADDR_MAX], dm_out uint32 *pu32RttUs);
#ifdef AF_CLIENT_TEST_HOOKS
void af_cli_http_test_set_dial_alias(dm_in const char *pcFromHost, dm_in const char *pcToHost);
#endif

/* ---- 8b. switch / bilingual / wired-route 辅助契约（af_client_switch.c） ---- */
const char *af_cli_loc(dm_in const char *pcZh, dm_in const char *pcEn);
void af_cli_store_apply_status(dm_io af_cli_dev_st *pstDev, dm_in yyjson_val *pstSt);
void af_cli_switch_open_async(dm_in uint64 u64ReqId);
void af_cli_direct_select_route(dm_in const af_cli_dev_st *pstDev, dm_in const char *pcArgsJson,
                                dm_io af_cli_sess_st *pstSess);
void af_cli_switch_handle_aud_ctl(dm_in uint64 u64Gen, dm_in uint8 u8Op, dm_in uint8 u8Flags,
                                  dm_in uint8 u8Status);
void af_cli_switch_handle_aud_dev_lost(dm_in bool_t bOutputLost, dm_in bool_t bMicLost);
void af_cli_switch_handle_power(dm_in bool_t bWillSleep);

/* ---- 9. pair / cards 模块内部契约（af_client_pair.c / af_client_cards.c） ---- */
int af_cli_pair_exec(dm_in const char *pcAddr, dm_in const char *pcCode,
                     dm_out af_cli_dev_st *pstOutDev, dm_out char *pcErrCode,
                     dm_in size_t uErrCap);
int af_cli_pair_cleanup_stale(dm_in const char *pcFp, dm_in const char *pcKeepId);
int af_cli_on_rt_cmd(dm_io af_rt_msg_st *pstMsg);
void af_cli_cards_push_hud_sync(void);
void af_cli_cards_push_hud_banner(dm_in const char *pcText, dm_in uint32 u32Ms);
void af_cli_cards_push_direct_ended(dm_in const char *pcId, dm_in af_cli_end_reason_et eReason,
                                    dm_in const char *pcMsg);
void af_cli_cards_push_direct_minimized(dm_in const char *pcId);

#define AF_CLI_CARDS_PROBE_MAX_WORKERS 8u
#define AF_CLI_CARDS_PROBE_CONN_MS     800u
#define AF_CLI_CARDS_PROBE_READ_MS     1500u
typedef struct af_cli_card_meta { const char *pcState; const char *pcReason; const char *pcDetail; } af_cli_card_meta_st;
typedef struct af_cli_cards_probe_res { int iRc; af_cli_http_resp_st stResp; } af_cli_cards_probe_res_st;
yyjson_mut_val *af_cli_cards_build_card(dm_io yyjson_mut_doc *pstD, dm_in const af_cli_dev_st *pstDev,
                                        dm_in const af_cli_card_meta_st *pstMeta, dm_in yyjson_val *pstSt);
yyjson_mut_val *af_cli_cards_eval_card(dm_io yyjson_mut_doc *pstD, dm_io af_cli_dev_st *pstDev,
                                       dm_in int iRc, dm_in const af_cli_http_resp_st *pstResp);
void af_cli_cards_probe_parallel(dm_io af_cli_dev_st *pastDevs, dm_in uint32 u32N,
                                 dm_out af_cli_cards_probe_res_st *pastRes);
void af_cli_cards_cache_put(dm_in const char *pcId, dm_in const char *pcState,
                            dm_in const char *pcStatusJson, dm_in uint64 u64ProbeMs);
bool_t af_cli_cards_cache_get(dm_in const char *pcId, dm_out char *pcStateOut,
                              dm_in size_t uStateCap, dm_out char **ppcJsonCopyOut);
void af_cli_cards_cache_evict(dm_in const char *pcId);
void af_cli_cards_cache_clear(void);

/* ---- 10. direct / in_tx 模块内部契约（af_client_direct.c / af_client_in_tx.c） ---- */
int af_cli_direct_start(dm_in const char *pcDevId, dm_in const char *pcArgsJson,
                        dm_in uint64 u64ReqId);
void af_cli_direct_stop(dm_in af_cli_end_reason_et eReason, dm_in const char *pcMsg);
int af_cli_direct_switch(dm_in const char *pcTargetId, dm_in uint64 u64ReqId);
int af_cli_direct_derive_keys(dm_in const uint8 *pu8Master, dm_in size_t uMasterLen,
                              dm_out af_cli_sess_st *pstSess);
void af_cli_direct_set_state(dm_in af_cli_state_et eNext, dm_in const char *pcReason);
void af_cli_direct_log_summary(dm_in af_cli_end_reason_et eReason);
void af_cli_direct_on_timer(void);
void af_cli_direct_on_timer_at(dm_in uint64 u64Now);
void af_cli_direct_set_hud_popover(dm_in bool_t bOpen);
void af_cli_direct_on_first_frame(dm_in uint64 u64Gen);
void af_cli_direct_on_peer_bye(dm_in uint64 u64Gen);
void af_cli_direct_on_aud_ctl(dm_in uint64 u64Gen, dm_in uint8 u8Op, dm_in uint8 u8Flags,
                              dm_in uint8 u8Status);
void af_cli_direct_on_aud_dev_lost(dm_in bool_t bOutputLost, dm_in bool_t bMicLost);
void af_cli_direct_trigger_paste_local(void);
void af_cli_direct_touch_hb(void);
void af_cli_direct_req_hud_sync(void);

int af_cli_in_start(dm_in const af_cli_sess_st *pstSess);
void af_cli_in_stop(void);
void af_cli_in_fini(void);
int af_cli_in_push(dm_in const af_cli_in_ev_st *pstEv);
void af_cli_in_send_release_all(dm_in uint32 u32Repeat);
int af_cli_in_send_text_chunks(dm_in const char *pcUtf8, dm_in uint32 u32Len);
void af_cli_in_req_idr(void);

/* ---- 11. vid_rx / aud 模块内部契约（af_client_vid_rx.c / af_client_aud.c） ---- */
int af_cli_vid_start(dm_in const af_cli_sess_st *pstSess);
void af_cli_vid_stop(void);
void af_cli_vid_req_idr(void);
int af_cli_vid_rx_wire_feed(dm_in const uint8 *pu8Wire, dm_in size_t uLen);

int af_cli_aud_start(dm_in const af_cli_sess_st *pstSess);
void af_cli_aud_stop(void);
int af_cli_aud_set_state(dm_in bool_t bDownOn, dm_in bool_t bUpOn);
int af_cli_aud_push_mic(dm_in const af_cli_aud_pcm_st *pstPcm);
int af_cli_aud_rx_wire_feed(dm_in const uint8 *pu8Wire, dm_in size_t uLen);
#ifdef AF_CLIENT_TEST_HOOKS
typedef void (*af_cli_aud_tx_hook_fn)(dm_in const uint8 *pu8Opus, dm_in size_t uOpusLen);
void af_cli_aud_test_set_tx_hook(dm_in af_cli_aud_tx_hook_fn pfHook,
                                 dm_in bool_t bBypassLoopbackGuard);
#endif

#ifdef __cplusplus
}
#endif

#endif /* AF_CLIENT_INTERNAL_H */
