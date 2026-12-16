/**
 ******************************************************************************
 * @file    af_ipad_core.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端纯 C 核心总头文件（卡片状态机、EC-JPAKE v:2 客户端、libssh2 远程解锁）。
 *          零 libdm / Apple 框架依赖，可在 macOS 宿主与 iPadOS 双端独立编译；
 *          本文件为独立叶子头，末尾在 __OBJC__ 下自动解除 in/out/io 宏。
 ******************************************************************************
 */

#ifndef AF_IPAD_CORE_H
#define AF_IPAD_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* iPad 不链接 libdm，本头文件自包含 in/out/io 标注宏；内存擦零统一调 mbedtls_platform_zeroize */
#ifndef in
#define in
#endif
#ifndef out
#define out
#endif
#ifndef io
#define io
#endif

#ifdef __cplusplus
extern "C"
{
#endif

#define AF_IPAD_AWAIT_GRACE_SEC 300u
#define AF_IPAD_PAIR_BUF_MAX    512u
#define AF_IPAD_ADDR_MAX        6u

#define AF_PROBE_OK        0
#define AF_PROBE_NO_MARKER 1
#define AF_PROBE_FAILED    (-1)

typedef enum af_ipad_card_state
{
  AF_CARD_ONLINE = 0,
  AF_CARD_CONNECTING,
  AF_CARD_SHOWING,
  AF_CARD_UNLOCK,
  AF_CARD_ATTENTION,
  AF_CARD_OFFLINE
} af_ipad_card_state_et;

typedef enum af_unlock_stage
{
  AF_UNLOCK_UNLOCKED = 0,
  AF_UNLOCK_DROPPED,
  AF_UNLOCK_STARTED,
  AF_UNLOCK_NEEDS_LOGIN,
  AF_UNLOCK_NO_AGENT
} af_unlock_stage_et;

typedef enum af_unlock_err
{
  AF_UNLOCK_OK = 0,
  AF_UNLOCK_ERR_UNREACHABLE,
  AF_UNLOCK_ERR_HOST_KEY,
  AF_UNLOCK_ERR_WRONG_PW,
  AF_UNLOCK_ERR_OTHER
} af_unlock_err_et;

typedef struct af_ipad_card_sort_item
{
  uint64_t u64LastUsed; /* 最近使用 Unix 秒 */
  size_t   uIndex;      /* 原始索引 */
} af_ipad_card_sort_item_st;

/* ---- 1. 卡片 6 态判定、错误映射、屏幕规整与排序合并（af_ipad_cards.c） ---- */

/* Q1：缺密码不阻断普通随航；仅按 pcMacState 区分 showing / connecting / online */
void af_ipad_eval_online_card(in const char *pcMacState, in const char *pcShowing,
                              in bool bLocalPwSaved,
                              out af_ipad_card_state_et *peState,
                              out char *pcReason, in size_t uReasonCap,
                              out char *pcDetail, in size_t uDetailCap);

/* 离线 5 分支判定与 300s 解锁后等待登录宽限窗口 */
void af_ipad_eval_offline_card(in bool bSshUp, in bool bFileVault, in bool bCanRemote,
                               in uint64_t u64AwaitSince, in uint64_t u64NowSec,
                               out af_ipad_card_state_et *peState,
                               out char *pcReason, in size_t uReasonCap,
                               out char *pcDetail, in size_t uDetailCap,
                               out bool *pbClearAwait);

const char *af_ipad_card_state_str(in af_ipad_card_state_et eState);
const char *af_ipad_unlock_stage_str(in af_unlock_stage_et eStage);
const char *af_ipad_unlock_stage_msg(in af_unlock_stage_et eStage);
const char *af_ipad_unlock_err_code(in af_unlock_err_et eErr);

/* 规整 iPad 物理像素为长边在前，超出合法区间返回 false */
bool af_ipad_normalize_screen(in uint32_t u32InW, in uint32_t u32InH,
                              out uint32_t *pu32Long, out uint32_t *pu32Short);

/* 按 u64LastUsed 降序稳定排序卡片索引项 */
void af_ipad_sort_cards_desc(io af_ipad_card_sort_item_st *pastItems, in size_t uCount);

/* 将首选地址置顶并与既有地址列表去重合并（最多 uMaxAddrs 条，调用方仅借用原指针） */
size_t af_ipad_merge_addrs(in const char *pcPrimary,
                           in const char *const *ppcExisting, in size_t uExistCnt,
                           in size_t uMaxAddrs, out const char **ppcOut);

/* ---- 2. EC-JPAKE v:2 客户端（af_ipad_pair.c，mbedTLS 3.6.8） ---- */

typedef struct af_ipad_pair_ctx af_ipad_pair_ctx_st;

/* 新建客户端上下文（调用方负责调 af_ipad_pair_free 释放并擦零） */
af_ipad_pair_ctx_st *af_ipad_pair_new(in const char *pcCode6);

int af_ipad_pair_step1(io af_ipad_pair_ctx_st *pstCtx, out uint8_t *pu8CR1, io size_t *puLen);

int af_ipad_pair_step2(io af_ipad_pair_ctx_st *pstCtx,
                       in const uint8_t au8SeenFp[32],
                       in const uint8_t *pu8SR1, in size_t uSR1Len,
                       in const uint8_t *pu8SR2, in size_t uSR2Len,
                       out uint8_t *pu8CR2, io size_t *puCR2Len,
                       out uint8_t au8ConfirmC[32]);

bool af_ipad_pair_verify_s(in const af_ipad_pair_ctx_st *pstCtx,
                           in const uint8_t au8ConfirmS[32]);

void af_ipad_pair_free(io af_ipad_pair_ctx_st *pstCtx);

/* ---- 3. SSH 远程解锁与 PROBE 5 态探测（af_ipad_unlock.c，libssh2 >= 1.11） ---- */

/* 标准 30s 总超时（建连 10s / PROBE 15s）入口 */
af_unlock_err_et af_ipad_ssh_unlock(in const char *pcHost, in uint16_t u16Port,
                                    in const char *pcUser, in const char *pcPass,
                                    in const char *const *ppcPinnedKeys, in size_t uKeyCnt,
                                    out af_unlock_stage_et *peStage,
                                    out char *pcErrMsg, in size_t uErrCap);

/* 可配超时扩展入口（供测试参数化快测，生产请直接调 af_ipad_ssh_unlock） */
af_unlock_err_et af_ipad_ssh_unlock_ex(in const char *pcHost, in uint16_t u16Port,
                                       in const char *pcUser, in const char *pcPass,
                                       in const char *const *ppcPinnedKeys, in size_t uKeyCnt,
                                       in uint32_t u32ConnectMs, in uint32_t u32ProbeMs,
                                       in uint32_t u32TotalMs,
                                       out af_unlock_stage_et *peStage,
                                       out char *pcErrMsg, in size_t uErrCap);

/* 比对两行 OpenSSH 公钥（要求前两段 type + base64 均非空且精确一致，忽略注释） */
bool af_ipad_ssh_same_key(in const char *pcA, in const char *pcB);

/* 将 SSH wire 主机公钥 blob 转为 OpenSSH "<type> <base64>" 格式（支持 RSA/ECDSA/Ed25519） */
int af_ipad_ssh_format_wire_key(in const uint8_t *pu8Blob, in size_t uBlobLen,
                                out char *pcOut, in size_t uOutCap);

/* 校验 SSH wire 主机公钥 blob 是否命中固定列表 */
bool af_ipad_ssh_match_wire_key(in const uint8_t *pu8Blob, in size_t uBlobLen,
                                in const char *const *ppcPinnedKeys, in size_t uKeyCnt);

/* 解析 PROBE 输出：AF_PROBE_OK(0) 命中有效态、AF_PROBE_NO_MARKER(1) 无标记、AF_PROBE_FAILED(-1) 失败 */
int af_ipad_ssh_parse_probe(in const char *pcOut, out af_unlock_stage_et *peStage);

#ifdef __cplusplus
}
#endif

/* 治本 N-05：Objective-C 编译单元自动解除 in/out/io 宏，避免破坏 for (id x in arr) */
#ifdef __OBJC__
#undef in
#undef out
#undef io
#endif

#endif /* AF_IPAD_CORE_H */
