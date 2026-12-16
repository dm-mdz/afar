/**
 ******************************************************************************
 * @file    af_ipad_unlock.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端 SSH 远程解锁与 PROBE 5 态探测（libssh2 >= 1.11 + mbedTLS 后端）：
 *          主机公钥 wire blob 精确解析固定、password -> keyboard-interactive 双认证回退、
 *          PROBE 无标记防误判保护及全退出路径 mbedtls_platform_zeroize 密码擦零。
 ******************************************************************************
 */

#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#else
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "af_ipad_core.h"

#include <libssh2.h>
#include <mbedtls/base64.h>
#include <mbedtls/platform_util.h>

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define AF_SSH_CONNECT_MS_DEF  10000u
#define AF_SSH_PROBE_MS_DEF    15000u
#define AF_SSH_TOTAL_MS_DEF    30000u
#define AF_SSH_KEY_BLOB_MAX    8192u
#define AF_SSH_KEY_TYPE_MIN    3u
#define AF_SSH_KEY_TYPE_MAX    64u
#define AF_SSH_KEY_LINE_MAX    12000u
#define AF_SSH_PROBE_BUF_MAX   4096u
#define AF_SSH_KBDINT_MAX_LOOP 5u

static const char g_acHostKeyPref[] =
  "ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,"
  "rsa-sha2-512,rsa-sha2-256,ssh-rsa";

static const char g_acProbeCmd[] =
  "u=$(id -u); "
  "if [ ! -f \"$HOME/Library/LaunchAgents/com.afar.agent.plist\" ]; then echo AFAR:NOAGENT; "
  "elif ! launchctl print gui/$u >/dev/null 2>&1; then echo AFAR:NOGUI; "
  "elif ! launchctl print gui/$u/com.afar.agent >/dev/null 2>&1; then echo AFAR:NOGUI; "
  "elif launchctl kickstart -k gui/$u/com.afar.agent >/dev/null 2>&1; then echo AFAR:STARTED; "
  "else echo AFAR:FAILED; fi";

typedef struct af_ssh_ctx
{
  const char        *pcUser;
  char              *pcPassCopy;
  size_t             uPassLen;
  uint32_t           u32KbdCalls;
  const char *const *ppcPinned;
  size_t             uKeyCnt;
  uint32_t           u32ProbeMs;
  uint64_t           u64TotalDl;
  af_unlock_stage_et *peStage;
  char              *pcErrMsg;
  size_t             uErrCap;
} af_ssh_ctx_st;

static pthread_once_t g_stSshInitOnce = PTHREAD_ONCE_INIT;
static int g_iSshInitRc = -1;

static void af__ssh_global_init(void)
{
  g_iSshInitRc = libssh2_init(0);
  return;
}

static void af__set_err(out char *pcErrMsg, in size_t uErrCap, in const char *pcText)
{
  if ((NULL != pcErrMsg) && (uErrCap > 0u))
  {
    (void)snprintf(pcErrMsg, uErrCap, "%s", (NULL != pcText) ? pcText : "");
  }
  return;
}

static uint64_t af__now_ms(void)
{
  struct timespec stTs;

  memset(&stTs, 0, sizeof(stTs));
  if (0 != clock_gettime(CLOCK_MONOTONIC, &stTs))
  {
    return 0u;
  }
  return ((uint64_t)stTs.tv_sec * 1000u) + ((uint64_t)stTs.tv_nsec / 1000000u);
}

static long af__rem_ms(in uint64_t u64DeadlineMs)
{
  uint64_t u64Now = af__now_ms();
  uint64_t u64Diff = (u64Now < u64DeadlineMs) ? (u64DeadlineMs - u64Now) : 0u;
  return (u64Diff > 600000u) ? 600000L : (long)u64Diff;
}

static bool af__apply_timeout(io LIBSSH2_SESSION *pstSess, in uint64_t u64DeadlineMs)
{
  long lRem = af__rem_ms(u64DeadlineMs);
  if (lRem <= 0L) { return false; }
  libssh2_session_set_timeout(pstSess, lRem);
  return true;
}

static const char *af__next_tok(in const char *pcP, out const char **ppcTok, out size_t *puLen)
{
  pcP += strspn(pcP, " \t\r\n");
  if ('\0' == *pcP)
  {
    return NULL;
  }
  *ppcTok = pcP;
  *puLen = strcspn(pcP, " \t\r\n");
  return pcP + *puLen;
}

static bool af__ct_bytes_eq(in const char *pcA, in const char *pcB, in size_t uLen)
{
  uint8_t u8Diff = 0u;
  size_t uI = 0u;

  for (uI = 0u; uI < uLen; uI++)
  {
    u8Diff |= (uint8_t)((uint8_t)pcA[uI] ^ (uint8_t)pcB[uI]);
  }
  return (0u == u8Diff);
}

bool af_ipad_ssh_same_key(in const char *pcA, in const char *pcB)
{
  const char *apcTok[4] = {NULL, NULL, NULL, NULL};
  size_t auLen[4] = {0u, 0u, 0u, 0u};
  const char *pcRest = NULL;

  if ((NULL == pcA) || (NULL == pcB))
  {
    return false;
  }
  pcRest = af__next_tok(pcA, &apcTok[0], &auLen[0]);
  if ((NULL == pcRest) || (NULL == af__next_tok(pcRest, &apcTok[1], &auLen[1])))
  {
    return false;
  }
  pcRest = af__next_tok(pcB, &apcTok[2], &auLen[2]);
  if ((NULL == pcRest) || (NULL == af__next_tok(pcRest, &apcTok[3], &auLen[3])))
  {
    return false;
  }
  if ((0u == auLen[0]) || (0u == auLen[1]) || (auLen[0] != auLen[2]) || (auLen[1] != auLen[3]))
  {
    return false;
  }
  return (af__ct_bytes_eq(apcTok[0], apcTok[2], auLen[0]) &&
          af__ct_bytes_eq(apcTok[1], apcTok[3], auLen[1]));
}

static bool af__valid_key_type(in const uint8_t *pu8Type, in size_t uLen)
{
  size_t uI = 0u;

  for (uI = 0u; uI < uLen; uI++)
  {
    uint8_t u8Ch = pu8Type[uI];
    bool bOk = (((u8Ch >= 'a') && (u8Ch <= 'z')) || ((u8Ch >= 'A') && (u8Ch <= 'Z')) ||
                ((u8Ch >= '0') && (u8Ch <= '9')) || ('-' == u8Ch) || ('_' == u8Ch) ||
                ('.' == u8Ch) || ('@' == u8Ch));
    if (!bOk)
    {
      return false;
    }
  }
  return true;
}

int af_ipad_ssh_format_wire_key(in const uint8_t *pu8Blob, in size_t uBlobLen,
                                out char *pcOut, in size_t uOutCap)
{
  uint32_t u32TypeLen = 0u;
  size_t uB64Len = 0u;
  size_t uPrefix = 0u;

  if ((NULL == pu8Blob) || (NULL == pcOut) || (0u == uOutCap))
  {
    return -1;
  }
  pcOut[0] = '\0';
  if ((uBlobLen < 8u) || (uBlobLen > AF_SSH_KEY_BLOB_MAX))
  {
    return -1;
  }
  /* RFC 4253 wire 公钥首 4 字节大端长度为 OpenSSH key-type 字符串 */
  u32TypeLen = ((uint32_t)pu8Blob[0] << 24) | ((uint32_t)pu8Blob[1] << 16) |
               ((uint32_t)pu8Blob[2] << 8) | (uint32_t)pu8Blob[3];
  if ((u32TypeLen < AF_SSH_KEY_TYPE_MIN) || (u32TypeLen > AF_SSH_KEY_TYPE_MAX) ||
      ((size_t)u32TypeLen + 4u >= uBlobLen) ||
      !af__valid_key_type(pu8Blob + 4u, (size_t)u32TypeLen))
  {
    return -1;
  }
  uPrefix = (size_t)u32TypeLen + 1u;
  if (uPrefix >= uOutCap)
  {
    return -1;
  }
  memcpy(pcOut, pu8Blob + 4u, (size_t)u32TypeLen);
  pcOut[u32TypeLen] = ' ';
  if (0 != mbedtls_base64_encode((unsigned char *)(pcOut + uPrefix), uOutCap - uPrefix,
                                 &uB64Len, pu8Blob, uBlobLen))
  {
    pcOut[0] = '\0';
    return -1;
  }
  return 0;
}

bool af_ipad_ssh_match_wire_key(in const uint8_t *pu8Blob, in size_t uBlobLen,
                                in const char *const *ppcPinnedKeys, in size_t uKeyCnt)
{
  char *pcFormatted = NULL;
  bool bMatched = false;
  size_t uI = 0u;

  if ((NULL == pu8Blob) || (NULL == ppcPinnedKeys) || (0u == uKeyCnt))
  {
    return false;
  }
  pcFormatted = (char *)malloc(AF_SSH_KEY_LINE_MAX);
  if (NULL == pcFormatted)
  {
    return false;
  }
  if (0 == af_ipad_ssh_format_wire_key(pu8Blob, uBlobLen, pcFormatted, AF_SSH_KEY_LINE_MAX))
  {
    for (uI = 0u; uI < uKeyCnt; uI++)
    {
      if (af_ipad_ssh_same_key(ppcPinnedKeys[uI], pcFormatted))
      {
        bMatched = true;
        break;
      }
    }
  }
  free(pcFormatted);
  return bMatched;
}

static int af__match_probe_mark(in const char *pcMark, in size_t uLen,
                                out af_unlock_stage_et *peStage)
{
  static const struct
  {
    const char        *pcText;
    size_t             uLen;
    af_unlock_stage_et eStage;
  } s_astMap[3] = {
    {"AFAR:STARTED", 12u, AF_UNLOCK_STARTED},
    {"AFAR:NOGUI",   10u, AF_UNLOCK_NEEDS_LOGIN},
    {"AFAR:NOAGENT", 12u, AF_UNLOCK_NO_AGENT}
  };
  size_t uI = 0u;

  for (uI = 0u; uI < 3u; uI++)
  {
    if ((uLen == s_astMap[uI].uLen) && (0 == memcmp(pcMark, s_astMap[uI].pcText, uLen)))
    {
      *peStage = s_astMap[uI].eStage;
      return AF_PROBE_OK;
    }
  }
  return AF_PROBE_FAILED;
}

int af_ipad_ssh_parse_probe(in const char *pcOut, out af_unlock_stage_et *peStage)
{
  const char *pcP = pcOut;

  if ((NULL == pcOut) || (NULL == peStage))
  {
    return AF_PROBE_FAILED;
  }
  while ('\0' != *pcP)
  {
    const char *pcLineEnd = pcP + strcspn(pcP, "\n");
    const char *pcStart = pcP;
    const char *pcEnd = pcLineEnd;
    size_t uLen = 0u;

    while ((pcStart < pcLineEnd) && (NULL != strchr(" \t\r\v\f", *pcStart)))
    {
      pcStart++;
    }
    while ((pcEnd > pcStart) && (NULL != strchr(" \t\r\v\f", *(pcEnd - 1))))
    {
      pcEnd--;
    }
    uLen = (size_t)(pcEnd - pcStart);
    if ((uLen >= 5u) && (0 == strncmp(pcStart, "AFAR:", 5u)))
    {
      return af__match_probe_mark(pcStart, uLen, peStage);
    }
    pcP = ('\n' == *pcLineEnd) ? (pcLineEnd + 1) : pcLineEnd;
  }
  return AF_PROBE_NO_MARKER;
}

static bool af__is_drop_err(in int iErr)
{
  return ((LIBSSH2_ERROR_SOCKET_DISCONNECT == iErr) || (LIBSSH2_ERROR_SOCKET_RECV == iErr) ||
          (LIBSSH2_ERROR_SOCKET_SEND == iErr) || (LIBSSH2_ERROR_TIMEOUT == iErr) ||
          (LIBSSH2_ERROR_SOCKET_TIMEOUT == iErr) || (LIBSSH2_ERROR_BANNER_RECV == iErr));
}

static bool af__is_timeout_err(in int iErr)
{
  return ((LIBSSH2_ERROR_TIMEOUT == iErr) || (LIBSSH2_ERROR_SOCKET_TIMEOUT == iErr));
}

static bool af__auth_list_has(in const char *pcList, in const char *pcMethod)
{
  const char *pcP = pcList;
  size_t uMethodLen = (NULL != pcMethod) ? strlen(pcMethod) : 0u;

  if ((NULL == pcList) || (0u == uMethodLen))
  {
    return false;
  }
  while ('\0' != *pcP)
  {
    const char *pcComma = strchr(pcP, ',');
    size_t uTokLen = (NULL != pcComma) ? (size_t)(pcComma - pcP) : strlen(pcP);

    if ((uTokLen == uMethodLen) && (0 == memcmp(pcP, pcMethod, uMethodLen)))
    {
      return true;
    }
    if (NULL == pcComma)
    {
      break;
    }
    pcP = pcComma + 1;
  }
  return false;
}

static int af__connect_one(in const struct addrinfo *pstAi, in uint64_t u64DeadlineMs)
{
  int iSock = socket(pstAi->ai_family, pstAi->ai_socktype, pstAi->ai_protocol);
  int iFlags = 0;
  int iRc = 0;
  int iSoErr = 0;
  socklen_t uSoLen = (socklen_t)sizeof(iSoErr);

  if (iSock < 0)
  {
    return -1;
  }
#ifdef SO_NOSIGPIPE
  iFlags = 1;
  (void)setsockopt(iSock, SOL_SOCKET, SO_NOSIGPIPE, &iFlags, (socklen_t)sizeof(iFlags));
#endif
  iFlags = fcntl(iSock, F_GETFL, 0);
  if ((iFlags < 0) || (0 != fcntl(iSock, F_SETFL, iFlags | O_NONBLOCK)))
  {
    close(iSock);
    return -1;
  }
  iRc = connect(iSock, pstAi->ai_addr, pstAi->ai_addrlen);
  if ((0 != iRc) && (EINPROGRESS != errno))
  {
    close(iSock);
    return -1;
  }
  while (0 != iRc)
  {
    long lRem = af__rem_ms(u64DeadlineMs);
    struct pollfd stPfd = {iSock, POLLOUT, 0};

    iRc = (lRem > 0L) ? poll(&stPfd, 1u, (int)lRem) : 0;
    if ((iRc < 0) && (EINTR == errno))
    {
      continue;
    }
    if ((iRc <= 0) || (0 != getsockopt(iSock, SOL_SOCKET, SO_ERROR, &iSoErr, &uSoLen)) ||
        (0 != iSoErr))
    {
      close(iSock);
      return -1;
    }
    break;
  }
  (void)fcntl(iSock, F_SETFL, iFlags & ~O_NONBLOCK);
  return iSock;
}

static int af__tcp_connect(in const char *pcHost, in uint16_t u16Port, in uint64_t u64DeadlineMs)
{
  struct addrinfo stHints;
  struct addrinfo *pstRes = NULL;
  struct addrinfo *pstCur = NULL;
  char acPort[16];
  int iSock = -1;

  memset(&stHints, 0, sizeof(stHints));
  stHints.ai_family = AF_UNSPEC;
  stHints.ai_socktype = SOCK_STREAM;
  (void)snprintf(acPort, sizeof(acPort), "%u", (unsigned int)u16Port);
  if (0 != getaddrinfo(pcHost, acPort, &stHints, &pstRes))
  {
    return -1;
  }
  for (pstCur = pstRes; (NULL != pstCur) && (af__rem_ms(u64DeadlineMs) > 0L);
       pstCur = pstCur->ai_next)
  {
    iSock = af__connect_one(pstCur, u64DeadlineMs);
    if (iSock >= 0)
    {
      break;
    }
  }
  freeaddrinfo(pstRes);
  return iSock;
}

static void af__kbd_interactive_cb(in const char *pcName, in int iNameLen,
                                   in const char *pcInstr, in int iInstrLen,
                                   in int iNumPrompts,
                                   in const LIBSSH2_USERAUTH_KBDINT_PROMPT *pstPrompts,
                                   out LIBSSH2_USERAUTH_KBDINT_RESPONSE *pstResponses,
                                   io void **ppvAbstract)
{
  af_ssh_ctx_st *pstCtx = NULL;
  int iIdx = 0;

  (void)pcName;
  (void)iNameLen;
  (void)pcInstr;
  (void)iInstrLen;
  (void)pstPrompts;
  if ((NULL == ppvAbstract) || (NULL == *ppvAbstract) || (NULL == pstResponses) ||
      (iNumPrompts <= 0))
  {
    return;
  }
  pstCtx = (af_ssh_ctx_st *)(*ppvAbstract);
  if ((NULL == pstCtx->pcPassCopy) || (pstCtx->u32KbdCalls >= AF_SSH_KBDINT_MAX_LOOP))
  {
    return;
  }
  pstCtx->u32KbdCalls++;
  /* libssh2 契约：responses[i].text 必须由 malloc 分配并移交 libssh2 释放 */
  for (iIdx = 0; iIdx < iNumPrompts; iIdx++)
  {
    char *pcDup = (char *)malloc(pstCtx->uPassLen + 1u);

    if (NULL == pcDup)
    {
      pstResponses[iIdx].text = NULL;
      pstResponses[iIdx].length = 0u;
      continue;
    }
    memcpy(pcDup, pstCtx->pcPassCopy, pstCtx->uPassLen + 1u);
    pstResponses[iIdx].text = pcDup;
    pstResponses[iIdx].length = (unsigned int)pstCtx->uPassLen;
  }
  return;
}

static af_unlock_err_et af__ssh_auth_kbdint(io LIBSSH2_SESSION *pstSess, io af_ssh_ctx_st *pstCtx,
                                            in unsigned int uiUserLen, in bool bPwDenied)
{
  int iRc = 0;
  if (!af__apply_timeout(pstSess, pstCtx->u64TotalDl)) { af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "SSH 交互认证超时"); return AF_UNLOCK_ERR_UNREACHABLE; }
  iRc = libssh2_userauth_keyboard_interactive_ex(pstSess, pstCtx->pcUser, uiUserLen, af__kbd_interactive_cb);
  if (0 == iRc) { return AF_UNLOCK_OK; }
  if (af__is_drop_err(iRc)) { *pstCtx->peStage = AF_UNLOCK_DROPPED; return AF_UNLOCK_OK; }
  if ((LIBSSH2_ERROR_AUTHENTICATION_FAILED == iRc) || ((LIBSSH2_ERROR_METHOD_NOT_SUPPORTED == iRc) && bPwDenied))
  {
    af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "密码不对，请输入这台 Mac 现在的登录密码");
    return AF_UNLOCK_ERR_WRONG_PW;
  }
  af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "SSH 交互认证出错");
  return AF_UNLOCK_ERR_OTHER;
}

static af_unlock_err_et af__ssh_authenticate(io LIBSSH2_SESSION *pstSess, io af_ssh_ctx_st *pstCtx)
{
  unsigned int uiUserLen = (unsigned int)strlen(pstCtx->pcUser);
  const char *pcMethods = NULL;
  bool bPwDenied = false;
  if (!af__apply_timeout(pstSess, pstCtx->u64TotalDl)) { af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "SSH 认证协商超时"); return AF_UNLOCK_ERR_UNREACHABLE; }
  pcMethods = libssh2_userauth_list(pstSess, pstCtx->pcUser, uiUserLen);
  if ((NULL == pcMethods) && (0 != libssh2_userauth_authenticated(pstSess))) { return AF_UNLOCK_OK; }
  if ((NULL == pcMethods) && af__is_drop_err(libssh2_session_last_errno(pstSess))) { af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "SSH 认证协商前连接断开"); return AF_UNLOCK_ERR_UNREACHABLE; }
  if ((NULL == pcMethods) || af__auth_list_has(pcMethods, "password"))
  {
    int iRc = 0;
    if (!af__apply_timeout(pstSess, pstCtx->u64TotalDl)) { af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "SSH 密码认证超时"); return AF_UNLOCK_ERR_UNREACHABLE; }
    iRc = libssh2_userauth_password_ex(pstSess, pstCtx->pcUser, uiUserLen, pstCtx->pcPassCopy, (unsigned int)pstCtx->uPassLen, NULL);
    if (0 == iRc) { return AF_UNLOCK_OK; }
    if (af__is_drop_err(iRc)) { *pstCtx->peStage = AF_UNLOCK_DROPPED; return AF_UNLOCK_OK; }
    bPwDenied = ((LIBSSH2_ERROR_AUTHENTICATION_FAILED == iRc) || (LIBSSH2_ERROR_PASSWORD_EXPIRED == iRc) || (LIBSSH2_ERROR_METHOD_NOT_SUPPORTED == iRc));
    if (!bPwDenied) { af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "SSH 密码登录出错"); return AF_UNLOCK_ERR_OTHER; }
  }
  if ((NULL == pcMethods) || af__auth_list_has(pcMethods, "keyboard-interactive") || bPwDenied) { return af__ssh_auth_kbdint(pstSess, pstCtx, uiUserLen, bPwDenied); }
  af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "服务端不支持密码或键盘交互认证");
  return AF_UNLOCK_ERR_OTHER;
}

static bool af__ssh_read_channel(io LIBSSH2_SESSION *pstSess, io LIBSSH2_CHANNEL *pstChan,
                                 in uint64_t u64ProbeDl, out char *pcOut, in size_t uOutCap,
                                 out bool *pbTimedOut)
{
  size_t uUsed = 0u;

  *pbTimedOut = false;
  pcOut[0] = '\0';
  for (;;)
  {
    char acChunk[512];
    ssize_t ssN = 0;
    long lRem = af__rem_ms(u64ProbeDl);

    if (lRem <= 0L)
    {
      *pbTimedOut = true;
      return false;
    }
    libssh2_session_set_timeout(pstSess, lRem);
    ssN = libssh2_channel_read(pstChan, acChunk, sizeof(acChunk));
    if (ssN > 0)
    {
      size_t uTake = ((size_t)ssN < ((uOutCap - 1u) - uUsed)) ? (size_t)ssN : ((uOutCap - 1u) - uUsed);

      if (uTake > 0u)
      {
        memcpy(pcOut + uUsed, acChunk, uTake);
        uUsed += uTake;
        pcOut[uUsed] = '\0';
      }
      continue;
    }
    if (0 == ssN)
    {
      if (1 == libssh2_channel_eof(pstChan))
      {
        int iW = libssh2_channel_wait_closed(pstChan);
        if (0 != iW) { *pbTimedOut = af__is_timeout_err(iW); return false; }
        return true;
      }
      continue;
    }
    *pbTimedOut = af__is_timeout_err((int)ssN);
    return false;
  }
}

static af_unlock_err_et af__probe_open_fail(io af_ssh_ctx_st *pstCtx, in int iRc)
{
  if (af__is_timeout_err(iRc))
  {
    af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "Mac 已开机，但检查 Afar 状态超时");
    return AF_UNLOCK_ERR_OTHER;
  }
  *pstCtx->peStage = AF_UNLOCK_UNLOCKED;
  return AF_UNLOCK_OK;
}

static af_unlock_err_et af__ssh_run_probe(io LIBSSH2_SESSION *pstSess, io af_ssh_ctx_st *pstCtx,
                                          in uint64_t u64ProbeDl)
{
  LIBSSH2_CHANNEL *pstChan = NULL;
  char acOut[AF_SSH_PROBE_BUF_MAX];
  bool bCleanClose = false;
  bool bTimedOut = false;
  int iRc = 0;

  if (!af__apply_timeout(pstSess, u64ProbeDl)) { return af__probe_open_fail(pstCtx, LIBSSH2_ERROR_TIMEOUT); }
  pstChan = libssh2_channel_open_session(pstSess);
  if (NULL == pstChan)
  {
    return af__probe_open_fail(pstCtx, libssh2_session_last_errno(pstSess));
  }
  if (!af__apply_timeout(pstSess, u64ProbeDl))
  {
    libssh2_channel_free(pstChan);
    return af__probe_open_fail(pstCtx, LIBSSH2_ERROR_TIMEOUT);
  }
  iRc = libssh2_channel_exec(pstChan, g_acProbeCmd);
  if (0 != iRc)
  {
    libssh2_channel_free(pstChan);
    return af__probe_open_fail(pstCtx, iRc);
  }
  bCleanClose = af__ssh_read_channel(pstSess, pstChan, u64ProbeDl,
                                     acOut, sizeof(acOut), &bTimedOut);
  libssh2_channel_free(pstChan);
  if (bTimedOut)
  {
    af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "Mac 已开机，但检查 Afar 状态超时");
    return AF_UNLOCK_ERR_OTHER;
  }
  iRc = af_ipad_ssh_parse_probe(acOut, pstCtx->peStage);
  if (AF_PROBE_OK == iRc)
  {
    return AF_UNLOCK_OK;
  }
  if (AF_PROBE_FAILED == iRc)
  {
    af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap,
                "Mac 已开机，但没能拉起 Afar（launchctl kickstart 失败）");
    return AF_UNLOCK_ERR_OTHER;
  }
  if (!bCleanClose)
  {
    *pstCtx->peStage = AF_UNLOCK_UNLOCKED;
    return AF_UNLOCK_OK;
  }
  af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "Mac 已开机，但检查脚本没有返回结果");
  return AF_UNLOCK_ERR_OTHER;
}

static af_unlock_err_et af__ssh_run_session(in int iSock, io af_ssh_ctx_st *pstCtx)
{
  LIBSSH2_SESSION *pstSess = libssh2_session_init_ex(NULL, NULL, NULL, pstCtx);
  const char *pcHostKey = NULL;
  size_t uHostKeyLen = 0u;
  int iHostKeyType = LIBSSH2_HOSTKEY_TYPE_UNKNOWN;
  uint64_t u64ProbeDl = 0u;
  af_unlock_err_et eErr = AF_UNLOCK_ERR_OTHER;

  if (NULL == pstSess)
  {
    af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "创建 SSH 会话失败");
    return AF_UNLOCK_ERR_OTHER;
  }
  libssh2_session_set_blocking(pstSess, 1);
  if (!af__apply_timeout(pstSess, pstCtx->u64TotalDl))
  {
    af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "SSH 握手超时");
    eErr = AF_UNLOCK_ERR_UNREACHABLE;
    goto cleanup;
  }
  (void)libssh2_session_method_pref(pstSess, LIBSSH2_METHOD_HOSTKEY, g_acHostKeyPref);
  if (0 != libssh2_session_handshake(pstSess, iSock))
  {
    af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap, "SSH 握手失败");
    eErr = AF_UNLOCK_ERR_UNREACHABLE;
    goto cleanup;
  }
  pcHostKey = libssh2_session_hostkey(pstSess, &uHostKeyLen, &iHostKeyType);
  (void)iHostKeyType;
  if ((NULL == pcHostKey) || (0u == uHostKeyLen) ||
      !af_ipad_ssh_match_wire_key((const uint8_t *)pcHostKey, uHostKeyLen,
                                  pstCtx->ppcPinned, pstCtx->uKeyCnt))
  {
    af__set_err(pstCtx->pcErrMsg, pstCtx->uErrCap,
                "这个地址上不是你的 Mac（身份对不上），为安全没有发送密码");
    eErr = AF_UNLOCK_ERR_HOST_KEY;
    goto cleanup;
  }
  *pstCtx->peStage = AF_UNLOCK_UNLOCKED;
  eErr = af__ssh_authenticate(pstSess, pstCtx);
  if ((AF_UNLOCK_OK != eErr) || (AF_UNLOCK_DROPPED == *pstCtx->peStage))
  {
    goto cleanup;
  }
  u64ProbeDl = af__now_ms() +
               ((0u != pstCtx->u32ProbeMs) ? (uint64_t)pstCtx->u32ProbeMs : AF_SSH_PROBE_MS_DEF);
  u64ProbeDl = (u64ProbeDl > pstCtx->u64TotalDl) ? pstCtx->u64TotalDl : u64ProbeDl;
  eErr = af__ssh_run_probe(pstSess, pstCtx, u64ProbeDl);

cleanup:
  if (AF_UNLOCK_OK == eErr)
  {
    libssh2_session_set_timeout(pstSess, 500L);
    (void)libssh2_session_disconnect(pstSess, "done");
  }
  (void)libssh2_session_free(pstSess);
  return eErr;
}

af_unlock_err_et af_ipad_ssh_unlock_ex(in const char *pcHost, in uint16_t u16Port,
                                       in const char *pcUser, in const char *pcPass,
                                       in const char *const *ppcPinnedKeys, in size_t uKeyCnt,
                                       in uint32_t u32ConnectMs, in uint32_t u32ProbeMs,
                                       in uint32_t u32TotalMs,
                                       out af_unlock_stage_et *peStage,
                                       out char *pcErrMsg, in size_t uErrCap)
{
  af_unlock_err_et eErr = AF_UNLOCK_ERR_OTHER;
  af_ssh_ctx_st stCtx;
  int iSock = -1;
  uint64_t u64Now = 0u;
  uint64_t u64ConnDl = 0u;

  memset(&stCtx, 0, sizeof(stCtx));
  af__set_err(pcErrMsg, uErrCap, "");
  if (NULL != peStage)
  {
    *peStage = AF_UNLOCK_UNLOCKED;
  }
  if ((NULL == ppcPinnedKeys) || (0u == uKeyCnt))
  {
    af__set_err(pcErrMsg, uErrCap, "这个地址上不是你的 Mac（身份对不上），为安全没有发送密码");
    return AF_UNLOCK_ERR_HOST_KEY;
  }
  if ((NULL == pcHost) || ('\0' == pcHost[0]) || (0u == u16Port) ||
      (NULL == pcUser) || ('\0' == pcUser[0]) || (NULL == pcPass) || ('\0' == pcPass[0]) ||
      (NULL == peStage))
  {
    af__set_err(pcErrMsg, uErrCap, "SSH 解锁参数无效");
    return AF_UNLOCK_ERR_OTHER;
  }
  (void)pthread_once(&g_stSshInitOnce, af__ssh_global_init);
  if (0 != g_iSshInitRc)
  {
    af__set_err(pcErrMsg, uErrCap, "libssh2 初始化失败");
    return AF_UNLOCK_ERR_OTHER;
  }
  stCtx.pcUser = pcUser;
  stCtx.uPassLen = strlen(pcPass);
  stCtx.pcPassCopy = (char *)malloc(stCtx.uPassLen + 1u);
  if (NULL == stCtx.pcPassCopy)
  {
    af__set_err(pcErrMsg, uErrCap, "内存不足");
    return AF_UNLOCK_ERR_OTHER;
  }
  memcpy(stCtx.pcPassCopy, pcPass, stCtx.uPassLen + 1u);
  stCtx.ppcPinned = ppcPinnedKeys;
  stCtx.uKeyCnt = uKeyCnt;
  stCtx.u32ProbeMs = u32ProbeMs;
  stCtx.peStage = peStage;
  stCtx.pcErrMsg = pcErrMsg;
  stCtx.uErrCap = uErrCap;
  u64Now = af__now_ms();
  stCtx.u64TotalDl = u64Now + ((0u != u32TotalMs) ? (uint64_t)u32TotalMs : AF_SSH_TOTAL_MS_DEF);
  u64ConnDl = u64Now + ((0u != u32ConnectMs) ? (uint64_t)u32ConnectMs : AF_SSH_CONNECT_MS_DEF);
  u64ConnDl = (u64ConnDl > stCtx.u64TotalDl) ? stCtx.u64TotalDl : u64ConnDl;
  iSock = af__tcp_connect(pcHost, u16Port, u64ConnDl);
  if (iSock < 0)
  {
    af__set_err(pcErrMsg, uErrCap, "连接 SSH 端口失败或超时");
    eErr = AF_UNLOCK_ERR_UNREACHABLE;
  }
  else
  {
    eErr = af__ssh_run_session(iSock, &stCtx);
    close(iSock);
  }
  mbedtls_platform_zeroize(stCtx.pcPassCopy, stCtx.uPassLen + 1u);
  free(stCtx.pcPassCopy);
  mbedtls_platform_zeroize(&stCtx, sizeof(stCtx));
  return eErr;
}

af_unlock_err_et af_ipad_ssh_unlock(in const char *pcHost, in uint16_t u16Port,
                                    in const char *pcUser, in const char *pcPass,
                                    in const char *const *ppcPinnedKeys, in size_t uKeyCnt,
                                    out af_unlock_stage_et *peStage,
                                    out char *pcErrMsg, in size_t uErrCap)
{
  return af_ipad_ssh_unlock_ex(pcHost, u16Port, pcUser, pcPass, ppcPinnedKeys, uKeyCnt,
                               AF_SSH_CONNECT_MS_DEF, AF_SSH_PROBE_MS_DEF, AF_SSH_TOTAL_MS_DEF,
                               peStage, pcErrMsg, uErrCap);
}
