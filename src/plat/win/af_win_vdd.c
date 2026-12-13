/**
 ******************************************************************************
 * @file    af_win_vdd.c
 * @author  Afar_C
 * @version 2.0.0
 * @brief   Windows AfarVDD UMDF2/IddCx 虚拟显示器命名管道 v2 发现、热插拔与生命周期管理（AF-037）。
 ******************************************************************************
 */

#define DM_LOG_MOD "win_vdd"

#include "af_win_int.h"
#include "af_vdd_ioctl.h"

#include <dm/os.h>

#include <stdio.h>
#include <string.h>

#define AF_WIN_VDD_WAIT_POLLS      60u
#define AF_WIN_VDD_WAIT_STEP_MS    50u
#define AF_WIN_VDD_ACTIVATE_AFTER  4u
#define AF_WIN_VDD_ACTIVATE_MAX    2u
#define AF_WIN_VDD_IO_TIMEOUT_MS   3000u
#define AF_WIN_VDD_BUSY_WAIT_MS    300u
#define AF_WIN_VDD_PROBE_CACHE_MS  1000ULL
#define AF_WIN_VDD_PIPE_NAME_CAP   256u

extern int af_win_ccd_activate_target(dm_in LUID stLuid, dm_in uint32 u32TargetId,
                                      dm_in uint32 u32WantW, dm_in uint32 u32WantH);

typedef struct af__win_vdd_slot
{
  uint64 u64Handle;
  uint32 u32ConnectorIdx;
  uint32 u32DispId;
  uint32 u32TargetId;
  LUID stAdapterLuid;
  bool_t bActive;
} af__win_vdd_slot_st;

static SRWLOCK g_stVddLock = SRWLOCK_INIT;
static HANDLE g_hVddPipe = INVALID_HANDLE_VALUE;
static af__win_vdd_slot_st g_astVddSlots[AF_VDD_MAX_MONITORS];
static uint64 g_u64NextVdHandle = 1u;
static volatile LONG g_lLastOpenErr = ERROR_SUCCESS;
static wchar_t g_awcPipeNameOverride[AF_WIN_VDD_PIPE_NAME_CAP];
static uint64 g_u64ProbeCacheMs = 0u;
static bool_t g_bProbeCacheVal = DM_FALSE;
static bool_t g_bProbeCacheValid = DM_FALSE;

/* ============================ 命名管道 v2 建连与 OVERLAPPED 收发 ============================ */

void af_win_vdd_set_pipe_name_for_test(dm_in const wchar_t *pwcPipeName)
{
  AcquireSRWLockExclusive(&g_stVddLock);
  if ((NULL == pwcPipeName) || (L'\0' == pwcPipeName[0]))
  {
    g_awcPipeNameOverride[0] = L'\0';
  }
  else
  {
    wcsncpy(g_awcPipeNameOverride, pwcPipeName, AF_WIN_VDD_PIPE_NAME_CAP - 1u);
    g_awcPipeNameOverride[AF_WIN_VDD_PIPE_NAME_CAP - 1u] = L'\0';
  }
  g_bProbeCacheValid = DM_FALSE;
  ReleaseSRWLockExclusive(&g_stVddLock);
}

void af_win_vdd_reset_cache_for_test(void)
{
  AcquireSRWLockExclusive(&g_stVddLock);
  g_bProbeCacheValid = DM_FALSE;
  g_u64ProbeCacheMs = 0u;
  ReleaseSRWLockExclusive(&g_stVddLock);
}

static void af__win_vdd_copy_pipe_name_locked(dm_out wchar_t awcOut[AF_WIN_VDD_PIPE_NAME_CAP])
{
  const wchar_t *pwcSrc =
      (L'\0' != g_awcPipeNameOverride[0]) ? g_awcPipeNameOverride : AF_VDD_PIPE_NAME;

  wcsncpy(awcOut, pwcSrc, AF_WIN_VDD_PIPE_NAME_CAP - 1u);
  awcOut[AF_WIN_VDD_PIPE_NAME_CAP - 1u] = L'\0';
}

static HANDLE af__win_vdd_open_pipe(dm_in const wchar_t *pwcPipeName)
{
  HANDLE hPipe = INVALID_HANDLE_VALUE;
  DWORD dwMode = PIPE_READMODE_MESSAGE;
  uint64 u64Deadline = GetTickCount64() + (uint64)AF_WIN_VDD_BUSY_WAIT_MS;
  uint32 u32Attempt = 0u;

  for (u32Attempt = 0u; u32Attempt < 8u; u32Attempt++)
  {
    hPipe = CreateFileW(pwcPipeName, GENERIC_READ | GENERIC_WRITE, 0u, NULL, OPEN_EXISTING,
                        FILE_FLAG_OVERLAPPED, NULL);
    if (INVALID_HANDLE_VALUE != hPipe)
    {
      if (!SetNamedPipeHandleState(hPipe, &dwMode, NULL, NULL))
      {
        (void)CloseHandle(hPipe);
        return INVALID_HANDLE_VALUE;
      }
      (void)InterlockedExchange(&g_lLastOpenErr, ERROR_SUCCESS);
      return hPipe;
    }
    {
      DWORD dwErr = GetLastError();
      uint64 u64Now = GetTickCount64();
      if ((ERROR_PIPE_BUSY == dwErr) && (u64Now < u64Deadline))
      {
        DWORD dwRem = (DWORD)(u64Deadline - u64Now);
        (void)WaitNamedPipeW(pwcPipeName, (dwRem > 0u) ? dwRem : 1u);
        continue;
      }
      if ((LONG)dwErr != InterlockedExchange(&g_lLastOpenErr, (LONG)dwErr))
      {
        DM_LOG_WARN("CreateFileW(AfarVDD pipe) failed err=%lu", (unsigned long)dwErr);
      }
      break;
    }
  }
  return INVALID_HANDLE_VALUE;
}

static bool_t af__win_vdd_wait_ov(dm_in HANDLE hPipe, dm_io OVERLAPPED *pstOv,
                                  dm_in DWORD dwTimeoutMs, dm_out DWORD *pdwBytes)
{
  DWORD dwWait = WaitForSingleObject(pstOv->hEvent, dwTimeoutMs);
  DWORD dwDummy = 0u;

  if (WAIT_OBJECT_0 == dwWait)
  {
    return GetOverlappedResult(hPipe, pstOv, pdwBytes, FALSE) ? DM_TRUE : DM_FALSE;
  }
  (void)CancelIoEx(hPipe, pstOv);
  (void)GetOverlappedResult(hPipe, pstOv, &dwDummy, TRUE);
  return DM_FALSE;
}

static bool_t af__win_vdd_io_write(dm_in HANDLE hPipe, dm_in HANDLE hEv, dm_in const void *pvBuf,
                                   dm_in DWORD dwLen)
{
  OVERLAPPED stOv;
  DWORD dwWritten = 0u;

  memset(&stOv, 0, sizeof(stOv));
  stOv.hEvent = hEv;
  (void)ResetEvent(hEv);
  if (WriteFile(hPipe, pvBuf, dwLen, &dwWritten, &stOv))
  {
    return (dwWritten == dwLen) ? DM_TRUE : DM_FALSE;
  }
  if (ERROR_IO_PENDING != GetLastError())
  {
    return DM_FALSE;
  }
  return (af__win_vdd_wait_ov(hPipe, &stOv, AF_WIN_VDD_IO_TIMEOUT_MS, &dwWritten) &&
          (dwWritten == dwLen))
             ? DM_TRUE
             : DM_FALSE;
}

static bool_t af__win_vdd_io_read(dm_in HANDLE hPipe, dm_in HANDLE hEv, dm_out void *pvBuf,
                                  dm_in DWORD dwLen, dm_out DWORD *pdwRead)
{
  OVERLAPPED stOv;
  DWORD dwGot = 0u;

  *pdwRead = 0u;
  memset(&stOv, 0, sizeof(stOv));
  stOv.hEvent = hEv;
  (void)ResetEvent(hEv);
  if (ReadFile(hPipe, pvBuf, dwLen, &dwGot, &stOv))
  {
    *pdwRead = dwGot;
    return DM_TRUE;
  }
  if (ERROR_IO_PENDING != GetLastError())
  {
    return DM_FALSE;
  }
  if (!af__win_vdd_wait_ov(hPipe, &stOv, AF_WIN_VDD_IO_TIMEOUT_MS, &dwGot))
  {
    return DM_FALSE;
  }
  *pdwRead = dwGot;
  return DM_TRUE;
}

static bool_t af__win_vdd_transact(dm_in HANDLE hPipe, dm_in const af_vdd_pipe_req_t *pstReq,
                                   dm_out af_vdd_pipe_resp_t *pstResp)
{
  HANDLE hEv = NULL;
  DWORD dwRead = 0u;
  bool_t bOk = DM_FALSE;

  if ((INVALID_HANDLE_VALUE == hPipe) || (NULL == pstReq) || (NULL == pstResp))
  {
    return DM_FALSE;
  }
  memset(pstResp, 0, sizeof(*pstResp));
  hEv = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (NULL == hEv)
  {
    return DM_FALSE;
  }
  if (af__win_vdd_io_write(hPipe, hEv, pstReq, (DWORD)sizeof(*pstReq)) &&
      af__win_vdd_io_read(hPipe, hEv, pstResp, (DWORD)sizeof(*pstResp), &dwRead) &&
      (dwRead == (DWORD)sizeof(*pstResp)) && (AF_VDD_PIPE_MAGIC == pstResp->u32Magic) &&
      (AF_VDD_PROTO_VER == pstResp->u32ProtoVer) && (pstResp->i32NtStatus >= 0))
  {
    bOk = DM_TRUE;
  }
  (void)CloseHandle(hEv);
  return bOk;
}

static bool_t af__win_vdd_query_caps(dm_in HANDLE hPipe, dm_out af_vdd_caps_out_t *pstCaps)
{
  af_vdd_pipe_req_t stReq;
  af_vdd_pipe_resp_t stResp;

  if (INVALID_HANDLE_VALUE == hPipe)
  {
    return DM_FALSE;
  }
  memset(&stReq, 0, sizeof(stReq));
  stReq.u32Magic = AF_VDD_PIPE_MAGIC;
  stReq.u32ProtoVer = AF_VDD_PROTO_VER;
  stReq.u32Op = AF_VDD_OP_QUERY_CAPS;
  if (!af__win_vdd_transact(hPipe, &stReq, &stResp))
  {
    return DM_FALSE;
  }
  if ((stResp.u32BodyLen < (uint32_t)sizeof(af_vdd_caps_out_t)) ||
      (AF_VDD_PROTO_VER != stResp.u.stCaps.u32ProtoVer) || (0u == stResp.u.stCaps.u32MaxMonitors))
  {
    return DM_FALSE;
  }
  if (NULL != pstCaps)
  {
    *pstCaps = stResp.u.stCaps;
  }
  return DM_TRUE;
}

static uint32 af__win_vdd_active_count_locked(void)
{
  uint32 u32Cnt = 0u;
  uint32 i = 0u;

  for (i = 0u; i < AF_VDD_MAX_MONITORS; i++)
  {
    if (g_astVddSlots[i].bActive)
    {
      u32Cnt++;
    }
  }
  return u32Cnt;
}

static HANDLE af__win_vdd_ensure_open_locked(void)
{
  af_vdd_caps_out_t stCaps;
  wchar_t awcPipeName[AF_WIN_VDD_PIPE_NAME_CAP];

  if (INVALID_HANDLE_VALUE != g_hVddPipe)
  {
    if (af__win_vdd_query_caps(g_hVddPipe, &stCaps))
    {
      return g_hVddPipe;
    }
    (void)CloseHandle(g_hVddPipe);
    g_hVddPipe = INVALID_HANDLE_VALUE;
    memset(g_astVddSlots, 0, sizeof(g_astVddSlots));
  }
  af__win_vdd_copy_pipe_name_locked(awcPipeName);
  g_hVddPipe = af__win_vdd_open_pipe(awcPipeName);
  if ((INVALID_HANDLE_VALUE != g_hVddPipe) && (!af__win_vdd_query_caps(g_hVddPipe, &stCaps)))
  {
    (void)CloseHandle(g_hVddPipe);
    g_hVddPipe = INVALID_HANDLE_VALUE;
    memset(g_astVddSlots, 0, sizeof(g_astVddSlots));
  }
  return g_hVddPipe;
}

/* ============================ 请求构造与内部识别 ============================ */

static void af__win_vdd_pick_primary(dm_in uint32 u32MaxPw,
                                     dm_in const af_vd_mode_req_st *pastModes,
                                     dm_in uint32 u32Count, dm_out uint32 *pu32W,
                                     dm_out uint32 *pu32H)
{
  uint32 u32W = pastModes[0].u32W;
  uint32 u32H = pastModes[0].u32H;
  uint32 i = 0u;

  /* 优先挑首个合法且在 AfarVDD 支持范围内的模式；HiDPI 模式下优先原生物理像素 */
  for (i = 0u; i < u32Count; i++)
  {
    uint32 u32CandW = pastModes[i].u32W;
    uint32 u32CandH = pastModes[i].u32H;
    if ((u32CandW >= AF_VDD_MIN_WIDTH) && (u32CandW <= AF_VDD_MAX_WIDTH) &&
        (u32CandH >= AF_VDD_MIN_HEIGHT) && (u32CandH <= AF_VDD_MAX_HEIGHT))
    {
      u32W = u32CandW;
      u32H = u32CandH;
      if ((0u == u32MaxPw) || (u32CandW >= (u32MaxPw / 2u)))
      {
        break;
      }
    }
  }
  if (u32W < AF_VDD_MIN_WIDTH) { u32W = 1920u; }
  if (u32W > AF_VDD_MAX_WIDTH) { u32W = AF_VDD_MAX_WIDTH; }
  if (u32H < AF_VDD_MIN_HEIGHT) { u32H = 1080u; }
  if (u32H > AF_VDD_MAX_HEIGHT) { u32H = AF_VDD_MAX_HEIGHT; }
  *pu32W = u32W;
  *pu32H = u32H;
}

int af_win_vdd_build_add_req(dm_in uint32 u32Serial, dm_in uint32 u32MaxPw,
                             dm_in const af_vd_mode_req_st *pastModes, dm_in uint32 u32Count,
                             dm_out void *pvReqOut)
{
  af_vdd_add_monitor_in_t *pstReq = (af_vdd_add_monitor_in_t *)pvReqOut;
  uint32 u32PrimaryW = 0u;
  uint32 u32PrimaryH = 0u;
  uint32 u32OutCnt = 0u;
  uint32 i = 0u;

  if ((NULL == pastModes) || (0u == u32Count) || (NULL == pstReq))
  {
    return DM_INVALID;
  }
  memset(pstReq, 0, sizeof(*pstReq));
  af__win_vdd_pick_primary(u32MaxPw, pastModes, u32Count, &u32PrimaryW, &u32PrimaryH);
  pstReq->u32ProtoVer = AF_VDD_PROTO_VER;
  pstReq->u32Width = u32PrimaryW;
  pstReq->u32Height = u32PrimaryH;
  pstReq->u32RefreshHz = 120u;
  pstReq->u32Flags = (u32MaxPw > 0u) ? AF_VDD_FLAG_HIDPI : AF_VDD_FLAG_NONE;
  pstReq->u32Serial = (0u != u32Serial) ? u32Serial : 1u;
  snprintf(pstReq->acName, sizeof(pstReq->acName), "Afar Virtual");

  for (i = 0u; (i < u32Count) && (u32OutCnt < AF_VDD_MAX_EXTRA_MODES); i++)
  {
    if ((pastModes[i].u32W < AF_VDD_MIN_WIDTH) || (pastModes[i].u32W > AF_VDD_MAX_WIDTH) ||
        (pastModes[i].u32H < AF_VDD_MIN_HEIGHT) || (pastModes[i].u32H > AF_VDD_MAX_HEIGHT))
    {
      continue;
    }
    pstReq->astExtraModes[u32OutCnt].u32Width = pastModes[i].u32W;
    pstReq->astExtraModes[u32OutCnt].u32Height = pastModes[i].u32H;
    pstReq->astExtraModes[u32OutCnt].u32RefreshHz = 60u;
    u32OutCnt++;
  }
  pstReq->u32ExtraModeCount = u32OutCnt;
  return DM_SUCCESS;
}

bool_t af_win_vdd_is_virtual_target(dm_in LUID stLuid, dm_in uint32 u32TargetId)
{
  bool_t bHit = DM_FALSE;
  uint32 i = 0u;

  AcquireSRWLockShared(&g_stVddLock);
  for (i = 0u; i < AF_VDD_MAX_MONITORS; i++)
  {
    if (g_astVddSlots[i].bActive &&
        (g_astVddSlots[i].stAdapterLuid.LowPart == stLuid.LowPart) &&
        (g_astVddSlots[i].stAdapterLuid.HighPart == stLuid.HighPart) &&
        (g_astVddSlots[i].u32TargetId == u32TargetId))
    {
      bHit = DM_TRUE;
      break;
    }
  }
  ReleaseSRWLockShared(&g_stVddLock);
  return bHit;
}

/* ============================ af_plat 虚拟显示器公开契约 ============================ */

bool_t af_plat_has_virtual_display(void)
{
  wchar_t awcPipeName[AF_WIN_VDD_PIPE_NAME_CAP];
  HANDLE hProbe = INVALID_HANDLE_VALUE;
  uint64 u64Now = GetTickCount64();
  bool_t bReady = DM_FALSE;

  AcquireSRWLockExclusive(&g_stVddLock);
  if (g_bProbeCacheValid && ((u64Now - g_u64ProbeCacheMs) < AF_WIN_VDD_PROBE_CACHE_MS))
  {
    bReady = g_bProbeCacheVal;
    ReleaseSRWLockExclusive(&g_stVddLock);
    return bReady;
  }
  if (INVALID_HANDLE_VALUE != g_hVddPipe)
  {
    bReady = af__win_vdd_query_caps(g_hVddPipe, NULL);
    if (bReady)
    {
      g_bProbeCacheVal = DM_TRUE;
      g_u64ProbeCacheMs = GetTickCount64();
      g_bProbeCacheValid = DM_TRUE;
      ReleaseSRWLockExclusive(&g_stVddLock);
      return DM_TRUE;
    }
    (void)CloseHandle(g_hVddPipe);
    g_hVddPipe = INVALID_HANDLE_VALUE;
    memset(g_astVddSlots, 0, sizeof(g_astVddSlots));
  }
  af__win_vdd_copy_pipe_name_locked(awcPipeName);
  ReleaseSRWLockExclusive(&g_stVddLock);

  hProbe = af__win_vdd_open_pipe(awcPipeName);
  if (INVALID_HANDLE_VALUE != hProbe)
  {
    bReady = af__win_vdd_query_caps(hProbe, NULL);
    (void)CloseHandle(hProbe);
  }
  AcquireSRWLockExclusive(&g_stVddLock);
  g_bProbeCacheVal = bReady;
  g_u64ProbeCacheMs = GetTickCount64();
  g_bProbeCacheValid = DM_TRUE;
  ReleaseSRWLockExclusive(&g_stVddLock);
  return bReady;
}

static uint32 af__win_vdd_wait_disp_id(dm_in LUID stLuid, dm_in uint32 u32TargetId,
                                       dm_in uint32 u32WantW, dm_in uint32 u32WantH)
{
  uint32 u32DispId = 0u;
  uint32 u32ActTries = 0u;
  bool_t bActivated = DM_FALSE;
  uint32 i = 0u;

  for (i = 0u; i < AF_WIN_VDD_WAIT_POLLS; i++)
  {
    af_win_disp_force_refresh();
    if (af_win_disp_find_by_target(stLuid, u32TargetId, &u32DispId))
    {
      return u32DispId;
    }
    if ((i >= AF_WIN_VDD_ACTIVATE_AFTER) && (!bActivated) &&
        (u32ActTries < AF_WIN_VDD_ACTIVATE_MAX) && (0u == ((i - AF_WIN_VDD_ACTIVATE_AFTER) % 4u)))
    {
      int iActRc = af_win_ccd_activate_target(stLuid, u32TargetId, u32WantW, u32WantH);
      if (DM_SUCCESS == iActRc)
      {
        bActivated = DM_TRUE;
        if (af_win_disp_find_by_target(stLuid, u32TargetId, &u32DispId))
        {
          return u32DispId;
        }
      }
      else if (DM_NOT_FOUND != iActRc)
      {
        u32ActTries++;
      }
    }
    dm_sleep(AF_WIN_VDD_WAIT_STEP_MS);
  }
  DM_LOG_WARN("AfarVDD target=%u did not enter QDC_ONLY_ACTIVE_PATHS after %ums (act=%d tries=%u)",
              (unsigned)u32TargetId, (unsigned)(AF_WIN_VDD_WAIT_POLLS * AF_WIN_VDD_WAIT_STEP_MS),
              (int)bActivated, (unsigned)u32ActTries);
  return 0u;
}

static int af__win_vdd_send_add_locked(dm_in const af_vdd_add_monitor_in_t *pstIn,
                                       dm_out af_vdd_add_monitor_out_t *pstOut,
                                       dm_out uint32 *pu32Slot)
{
  HANDLE hPipe = af__win_vdd_ensure_open_locked();
  af_vdd_pipe_req_t stReq;
  af_vdd_pipe_resp_t stResp;
  uint32 u32Slot = AF_VDD_MAX_MONITORS;
  uint32 i = 0u;

  if (INVALID_HANDLE_VALUE == hPipe)
  {
    return DM_UNSUPPORTED;
  }
  for (i = 0u; i < AF_VDD_MAX_MONITORS; i++)
  {
    if (!g_astVddSlots[i].bActive)
    {
      u32Slot = i;
      break;
    }
  }
  if (u32Slot >= AF_VDD_MAX_MONITORS)
  {
    return DM_BUSY;
  }
  memset(&stReq, 0, sizeof(stReq));
  stReq.u32Magic = AF_VDD_PIPE_MAGIC;
  stReq.u32ProtoVer = AF_VDD_PROTO_VER;
  stReq.u32Op = AF_VDD_OP_ADD_MONITOR;
  stReq.u32BodyLen = (uint32_t)sizeof(stReq.u.stAdd);
  stReq.u.stAdd = *pstIn;

  memset(pstOut, 0, sizeof(*pstOut));
  if ((!af__win_vdd_transact(hPipe, &stReq, &stResp)) ||
      (stResp.u32BodyLen < (uint32_t)sizeof(af_vdd_add_monitor_out_t)) ||
      (AF_VDD_PROTO_VER != stResp.u.stAdd.u32ProtoVer))
  {
    DM_LOG_WARN("AfarVDD ADD_MONITOR pipe op failed st=0x%08X len=%u",
                (unsigned)stResp.i32NtStatus, (unsigned)stResp.u32BodyLen);
    if (0u == af__win_vdd_active_count_locked())
    {
      (void)CloseHandle(g_hVddPipe);
      g_hVddPipe = INVALID_HANDLE_VALUE;
    }
    return DM_FAILD;
  }
  *pstOut = stResp.u.stAdd;
  *pu32Slot = u32Slot;
  return DM_SUCCESS;
}

static void af__win_vdd_ensure_extended(dm_in uint32 u32DispId)
{
  af_disp_info_st astDisps[AF_DISP_MAX];
  uint32 u32Cnt = af_plat_disp_online(astDisps, AF_DISP_MAX);
  uint32 i = 0u;

  for (i = 0u; i < u32Cnt; i++)
  {
    if ((astDisps[i].u32Id == u32DispId) && astDisps[i].bInMirrorSet &&
        (0u != astDisps[i].u32MirrorOf))
    {
      int iRc = af_plat_disp_mirror(u32DispId, 0u);
      DM_LOG_INFO("AfarVDD dispId=%u came online mirrored to %u; auto-unmirror rc=%d",
                  (unsigned)u32DispId, (unsigned)astDisps[i].u32MirrorOf, iRc);
      af_win_disp_force_refresh();
      break;
    }
  }
}

int af_plat_vd_create(uint32 u32Serial, uint32 u32MaxPw, uint32 u32MaxPh,
                      const af_vd_mode_req_st *pastModes, uint32 u32Count, uint32 *pu32DispId,
                      uint64 *pu64Handle)
{
  af_vdd_add_monitor_in_t stIn;
  af_vdd_add_monitor_out_t stOut;
  LUID stLuid;
  uint32 u32Slot = AF_VDD_MAX_MONITORS;
  uint64 u64Handle = 0u;
  int iRc = DM_SUCCESS;

  (void)u32MaxPh;
  if ((NULL == pastModes) || (0u == u32Count) || (NULL == pu32DispId) || (NULL == pu64Handle))
  {
    return DM_INVALID;
  }
  *pu32DispId = 0u;
  *pu64Handle = 0u;
  if (DM_SUCCESS != af_win_vdd_build_add_req(u32Serial, u32MaxPw, pastModes, u32Count, &stIn))
  {
    return DM_INVALID;
  }

  AcquireSRWLockExclusive(&g_stVddLock);
  iRc = af__win_vdd_send_add_locked(&stIn, &stOut, &u32Slot);
  if (DM_SUCCESS != iRc)
  {
    ReleaseSRWLockExclusive(&g_stVddLock);
    return iRc;
  }
  stLuid.LowPart = stOut.u32AdapterLuidLow;
  stLuid.HighPart = stOut.i32AdapterLuidHigh;
  u64Handle = g_u64NextVdHandle++;
  g_astVddSlots[u32Slot].bActive = DM_TRUE;
  g_astVddSlots[u32Slot].u64Handle = u64Handle;
  g_astVddSlots[u32Slot].u32ConnectorIdx = stOut.u32ConnectorIndex;
  g_astVddSlots[u32Slot].stAdapterLuid = stLuid;
  g_astVddSlots[u32Slot].u32TargetId = stOut.u32TargetId;
  g_astVddSlots[u32Slot].u32DispId = af_win_disp_id_from_target(stLuid, stOut.u32TargetId);
  g_bProbeCacheVal = DM_TRUE;
  g_u64ProbeCacheMs = GetTickCount64();
  g_bProbeCacheValid = DM_TRUE;
  ReleaseSRWLockExclusive(&g_stVddLock);

  *pu32DispId = af__win_vdd_wait_disp_id(stLuid, stOut.u32TargetId, stIn.u32Width, stIn.u32Height);
  if (0u == *pu32DispId)
  {
    DM_LOG_WARN("AfarVDD monitor conn=%u target=%u failed to activate; removing slot",
                (unsigned)stOut.u32ConnectorIndex, (unsigned)stOut.u32TargetId);
    af_plat_vd_destroy(u64Handle);
    return DM_FAILD;
  }
  AcquireSRWLockExclusive(&g_stVddLock);
  if (g_astVddSlots[u32Slot].bActive && (g_astVddSlots[u32Slot].u64Handle == u64Handle))
  {
    g_astVddSlots[u32Slot].u32DispId = *pu32DispId;
  }
  ReleaseSRWLockExclusive(&g_stVddLock);

  af__win_vdd_ensure_extended(*pu32DispId);
  *pu64Handle = u64Handle;
  DM_LOG_INFO("created AfarVDD monitor conn=%u target=%u dispId=%u (%ux%u)",
              (unsigned)stOut.u32ConnectorIndex, (unsigned)stOut.u32TargetId,
              (unsigned)(*pu32DispId), (unsigned)stIn.u32Width, (unsigned)stIn.u32Height);
  return DM_SUCCESS;
}

int af_plat_vd_apply(uint64 u64Handle, const af_vd_mode_req_st *pastModes, uint32 u32Count)
{
  af_vdd_pipe_req_t stReq;
  af_vdd_pipe_resp_t stResp;
  uint32 u32OutCnt = 0u;
  uint32 i = 0u;
  int iRc = DM_NOT_FOUND;

  if ((0u == u64Handle) || (NULL == pastModes) || (0u == u32Count))
  {
    return DM_INVALID;
  }
  memset(&stReq, 0, sizeof(stReq));
  stReq.u32Magic = AF_VDD_PIPE_MAGIC;
  stReq.u32ProtoVer = AF_VDD_PROTO_VER;
  stReq.u32Op = AF_VDD_OP_UPDATE_MODES;
  stReq.u32BodyLen = (uint32_t)sizeof(stReq.u.stUpdate);
  stReq.u.stUpdate.u32ProtoVer = AF_VDD_PROTO_VER;
  for (i = 0u; (i < u32Count) && (u32OutCnt < AF_VDD_MAX_EXTRA_MODES); i++)
  {
    if ((pastModes[i].u32W < AF_VDD_MIN_WIDTH) || (pastModes[i].u32W > AF_VDD_MAX_WIDTH) ||
        (pastModes[i].u32H < AF_VDD_MIN_HEIGHT) || (pastModes[i].u32H > AF_VDD_MAX_HEIGHT))
    {
      continue;
    }
    stReq.u.stUpdate.astModes[u32OutCnt].u32Width = pastModes[i].u32W;
    stReq.u.stUpdate.astModes[u32OutCnt].u32Height = pastModes[i].u32H;
    stReq.u.stUpdate.astModes[u32OutCnt].u32RefreshHz = 60u;
    u32OutCnt++;
  }
  if (0u == u32OutCnt)
  {
    return DM_INVALID;
  }
  stReq.u.stUpdate.u32ModeCount = u32OutCnt;

  AcquireSRWLockExclusive(&g_stVddLock);
  for (i = 0u; i < AF_VDD_MAX_MONITORS; i++)
  {
    if (g_astVddSlots[i].bActive && (g_astVddSlots[i].u64Handle == u64Handle))
    {
      stReq.u.stUpdate.u32ConnectorIndex = g_astVddSlots[i].u32ConnectorIdx;
      iRc = af__win_vdd_transact(g_hVddPipe, &stReq, &stResp) ? DM_SUCCESS : DM_FAILD;
      break;
    }
  }
  ReleaseSRWLockExclusive(&g_stVddLock);
  return iRc;
}

void af_plat_vd_destroy(uint64 u64Handle)
{
  af_vdd_pipe_req_t stReq;
  af_vdd_pipe_resp_t stResp;
  uint32 i = 0u;
  bool_t bFound = DM_FALSE;

  if (0u == u64Handle)
  {
    return;
  }
  AcquireSRWLockExclusive(&g_stVddLock);
  for (i = 0u; i < AF_VDD_MAX_MONITORS; i++)
  {
    if (g_astVddSlots[i].bActive && (g_astVddSlots[i].u64Handle == u64Handle))
    {
      memset(&stReq, 0, sizeof(stReq));
      stReq.u32Magic = AF_VDD_PIPE_MAGIC;
      stReq.u32ProtoVer = AF_VDD_PROTO_VER;
      stReq.u32Op = AF_VDD_OP_REMOVE_MONITOR;
      stReq.u32BodyLen = (uint32_t)sizeof(stReq.u.stRemove);
      stReq.u.stRemove.u32ProtoVer = AF_VDD_PROTO_VER;
      stReq.u.stRemove.u32ConnectorIndex = g_astVddSlots[i].u32ConnectorIdx;
      if (!af__win_vdd_transact(g_hVddPipe, &stReq, &stResp))
      {
        DM_LOG_WARN("vdd remove monitor idx=%u failed ntstatus=0x%08x",
                    g_astVddSlots[i].u32ConnectorIdx, (unsigned)stResp.i32NtStatus);
      }
      memset(&g_astVddSlots[i], 0, sizeof(g_astVddSlots[i]));
      bFound = DM_TRUE;
      break;
    }
  }
  if ((INVALID_HANDLE_VALUE != g_hVddPipe) && (0u == af__win_vdd_active_count_locked()))
  {
    (void)CloseHandle(g_hVddPipe);
    g_hVddPipe = INVALID_HANDLE_VALUE;
    memset(g_astVddSlots, 0, sizeof(g_astVddSlots));
  }
  ReleaseSRWLockExclusive(&g_stVddLock);

  if (bFound)
  {
    af_win_disp_force_refresh();
  }
}

void af_plat_vd_destroy_all(void)
{
  af_vdd_pipe_req_t stReq;
  af_vdd_pipe_resp_t stResp;

  AcquireSRWLockExclusive(&g_stVddLock);
  if (INVALID_HANDLE_VALUE != g_hVddPipe)
  {
    memset(&stReq, 0, sizeof(stReq));
    stReq.u32Magic = AF_VDD_PIPE_MAGIC;
    stReq.u32ProtoVer = AF_VDD_PROTO_VER;
    stReq.u32Op = AF_VDD_OP_REMOVE_ALL;
    if (!af__win_vdd_transact(g_hVddPipe, &stReq, &stResp))
    {
      DM_LOG_WARN("vdd remove all monitors failed ntstatus=0x%08x",
                  (unsigned)stResp.i32NtStatus);
    }
    (void)CloseHandle(g_hVddPipe);
    g_hVddPipe = INVALID_HANDLE_VALUE;
  }
  memset(g_astVddSlots, 0, sizeof(g_astVddSlots));
  ReleaseSRWLockExclusive(&g_stVddLock);
  af_win_disp_force_refresh();
}
