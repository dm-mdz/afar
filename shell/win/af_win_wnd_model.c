/**
 ******************************************************************************
 * @file    af_win_wnd_model.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-031 Windows 配置窗口数据模型解析、真实服务/驱动探针与 DIP 卡片布局计算。
 ******************************************************************************
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <dm/link.h>
#include <dm/module.h>
#include "af_modules.h"
#include "af_store.h"
#include "af_win_wnd_ui.h"

#include <yyjson.h>

#include <stdio.h>
#include <string.h>

#define AF_WIN_SVC_NAME L"AfarService"
#define AF_UI_PAD_X     22
#define AF_UI_GAP       14
#define AF_UI_CARD_HDR  34
#define AF_UI_ROW_H     54
#define AF_UI_DEV_ROW_H 56

extern bool_t af_plat_mic_available(void);

/* ============================ 网络与服务/驱动真实探针 ============================ */

static void af__append_adapter_ips(const IP_ADAPTER_ADDRESSES *pstCur, char *pcOut, size_t uCap,
                                   size_t *puPos)
{
  const IP_ADAPTER_UNICAST_ADDRESS *pstUni = NULL;

  if ((IfOperStatusUp != pstCur->OperStatus) || (IF_TYPE_SOFTWARE_LOOPBACK == pstCur->IfType))
  {
    return;
  }
  for (pstUni = pstCur->FirstUnicastAddress; NULL != pstUni; pstUni = pstUni->Next)
  {
    const struct sockaddr_in *pstSin = (const struct sockaddr_in *)pstUni->Address.lpSockaddr;
    char acIp[32];
    if ((NULL == pstSin) || (AF_INET != pstSin->sin_family))
    {
      continue;
    }
    if ((NULL == inet_ntop(AF_INET, &pstSin->sin_addr, acIp, sizeof(acIp))) ||
        (0 == strncmp(acIp, "169.254.", 8u)) || (0 == strncmp(acIp, "127.", 4u)))
    {
      continue;
    }
    if (*puPos < (uCap - 1u))
    {
      int iN = snprintf(pcOut + *puPos, uCap - *puPos, (*puPos > 0u) ? ", %s" : "%s", acIp);
      if (iN > 0)
      {
        *puPos += ((size_t)iN < (uCap - *puPos)) ? (size_t)iN : (uCap - *puPos - 1u);
      }
    }
  }
}

static void af__probe_lan_ips(char *pcOut, size_t uCap)
{
  ULONG uBufLen = 16384u;
  ULONG uFlags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  IP_ADAPTER_ADDRESSES *pstAddrs = NULL;
  IP_ADAPTER_ADDRESSES *pstCur = NULL;
  size_t uPos = 0u;

  if ((NULL == pcOut) || (0u == uCap))
  {
    return;
  }
  pcOut[0] = '\0';
  pstAddrs = (IP_ADAPTER_ADDRESSES *)dm_malloc_tag(uBufLen, DM_MEM_TAG_JSON);
  if (NULL == pstAddrs)
  {
    return;
  }
  if (ERROR_BUFFER_OVERFLOW == GetAdaptersAddresses(AF_INET, uFlags, NULL, pstAddrs, &uBufLen))
  {
    IP_ADAPTER_ADDRESSES *pstNew = (IP_ADAPTER_ADDRESSES *)dm_realloc_tag(pstAddrs, uBufLen);
    if (NULL == pstNew)
    {
      dm_free_tag(pstAddrs);
      return;
    }
    pstAddrs = pstNew;
  }
  if (NO_ERROR == GetAdaptersAddresses(AF_INET, uFlags, NULL, pstAddrs, &uBufLen))
  {
    for (pstCur = pstAddrs; NULL != pstCur; pstCur = pstCur->Next)
    {
      af__append_adapter_ips(pstCur, pcOut, uCap, &uPos);
    }
  }
  dm_free_tag(pstAddrs);
}

static af_win_svc_state_et af__probe_afar_service(void)
{
  SC_HANDLE hScm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
  SC_HANDLE hSvc = NULL;
  SERVICE_STATUS_PROCESS stSsp;
  DWORD dwNeed = 0u;
  af_win_svc_state_et eState = AF_WIN_SVC_NOT_INSTALLED;

  if (NULL == hScm)
  {
    return AF_WIN_SVC_NOT_INSTALLED;
  }
  hSvc = OpenServiceW(hScm, AF_WIN_SVC_NAME, SERVICE_QUERY_STATUS);
  if (NULL != hSvc)
  {
    memset(&stSsp, 0, sizeof(stSsp));
    if (QueryServiceStatusEx(hSvc, SC_STATUS_PROCESS_INFO, (LPBYTE)&stSsp, (DWORD)sizeof(stSsp),
                             &dwNeed) &&
        ((SERVICE_RUNNING == stSsp.dwCurrentState) ||
         (SERVICE_START_PENDING == stSsp.dwCurrentState)))
    {
      eState = AF_WIN_SVC_RUNNING;
    }
    else
    {
      eState = AF_WIN_SVC_STOPPED;
    }
    (void)CloseServiceHandle(hSvc);
  }
  (void)CloseServiceHandle(hScm);
  return eState;
}

static bool_t af__probe_usb_wired(void)
{
  af_wired_addr_st astAddrs[AF_WIRED_ADDR_MAX];
  uint32 u32Cnt = af_plat_wired_addrs(astAddrs, AF_WIRED_ADDR_MAX);
  uint32 i = 0u;

  for (i = 0u; i < u32Cnt; i++)
  {
    if ((AF_WIRED_KIND_USB_NCM == astAddrs[i].eKind) ||
        (AF_WIRED_KIND_THUNDERBOLT == astAddrs[i].eKind))
    {
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static void af__probe_displays(af_win_sys_probe_st *pstOut, uint32 u32ActiveDispId)
{
  af_disp_info_st astRaw[AF_DISP_MAX];
  uint32 u32Cnt = af_plat_disp_online(astRaw, AF_DISP_MAX);
  uint32 i = 0u;

  pstOut->u32DispCnt = 0u;
  pstOut->u32ActiveDispId = u32ActiveDispId;
  for (i = 0u; (i < u32Cnt) && (i < AF_DISP_MAX); i++)
  {
    af_win_disp_item_st *pstD = &pstOut->astDisps[pstOut->u32DispCnt++];
    pstD->u32Id = astRaw[i].u32Id;
    pstD->u32W = (astRaw[i].stCur.u32Pw > 0u) ? astRaw[i].stCur.u32Pw : astRaw[i].stCur.u32W;
    pstD->u32H = (astRaw[i].stCur.u32Ph > 0u) ? astRaw[i].stCur.u32Ph : astRaw[i].stCur.u32H;
    pstD->bPrimary = (astRaw[i].bMain || (0u == i)) ? DM_TRUE : DM_FALSE;
    pstD->bVirtual = (0 == af_plat_strcasecmp(astRaw[i].acName, "Afar Virtual")) ||
                             (0 == strncmp(astRaw[i].acName, "Afar", 4u))
                         ? DM_TRUE
                         : DM_FALSE;
    snprintf(pstD->acName, sizeof(pstD->acName), "%s", astRaw[i].acName);
  }
}

void af_win_ui_probe_sys(dm_out af_win_sys_probe_st *pstOut, dm_in uint32 u32ActiveDispId)
{
  const af_config_st *pstCfg = af_store_cfg();

  if (NULL == pstOut)
  {
    return;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->bAdmin = af_plat_is_elevated();
  pstOut->bVddReady = af_plat_has_virtual_display();
  pstOut->eSvcState = af__probe_afar_service();
  pstOut->bAudioMicReady = af_plat_mic_available();
  pstOut->bAudioLoopReady = af_plat_audio_is_available();
  pstOut->bUsbWired = af__probe_usb_wired();
  pstOut->bAutostart = af_win_tray_is_autostart();
  pstOut->u16Port = ((NULL != pstCfg) && (pstCfg->u16Port > 0u)) ? pstCfg->u16Port : AF_DEFAULT_PORT;
  af_plat_host_name(pstOut->acHostName, sizeof(pstOut->acHostName));
  af__probe_lan_ips(pstOut->acLanIps, sizeof(pstOut->acLanIps));
  af__probe_displays(pstOut, u32ActiveDispId);
}

/* ============================ View JSON 解析与文案格式化 ============================ */

void af_win_ui_parse_view(dm_in const char *pcJson, dm_out af_win_view_st *pstOut)
{
  yyjson_doc *pstDoc = NULL;
  yyjson_val *pstRoot = NULL;
  yyjson_val *pstDevs = NULL;
  yyjson_val *pstItem = NULL;
  const char *pcStr = NULL;
  size_t uIdx = 0u;
  size_t uMax = 0u;

  if ((NULL == pcJson) || ('\0' == pcJson[0]) || (NULL == pstOut))
  {
    return;
  }
  pstDoc = yyjson_read(pcJson, strlen(pcJson), 0u);
  if (NULL == pstDoc)
  {
    return;
  }
  pstRoot = yyjson_doc_get_root(pstDoc);
  if (!yyjson_is_obj(pstRoot))
  {
    yyjson_doc_free(pstDoc);
    return;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  pcStr = yyjson_get_str(yyjson_obj_get(pstRoot, "version"));
  snprintf(pstOut->acVersion, sizeof(pstOut->acVersion), "%s",
           (NULL != pcStr) ? pcStr : AF_VERSION);
  pcStr = yyjson_get_str(yyjson_obj_get(pstRoot, "name"));
  snprintf(pstOut->acName, sizeof(pstOut->acName), "%s", (NULL != pcStr) ? pcStr : "");
  pcStr = yyjson_get_str(yyjson_obj_get(pstRoot, "code"));
  snprintf(pstOut->acCode, sizeof(pstOut->acCode), "%s", (NULL != pcStr) ? pcStr : "");
  pstOut->u64PairLeft = yyjson_get_uint(yyjson_obj_get(pstRoot, "pair_left"));
  pstOut->u64PairLock = yyjson_get_uint(yyjson_obj_get(pstRoot, "pair_lock"));
  pcStr = yyjson_get_str(yyjson_obj_get(pstRoot, "pair_done"));
  snprintf(pstOut->acPairDone, sizeof(pstOut->acPairDone), "%s", (NULL != pcStr) ? pcStr : "");
  pcStr = yyjson_get_str(yyjson_obj_get(pstRoot, "showing"));
  snprintf(pstOut->acShowing, sizeof(pstOut->acShowing), "%s", (NULL != pcStr) ? pcStr : "");
  pcStr = yyjson_get_str(yyjson_obj_get(pstRoot, "error"));
  snprintf(pstOut->acError, sizeof(pstOut->acError), "%s", (NULL != pcStr) ? pcStr : "");

  pstDevs = yyjson_obj_get(pstRoot, "devices");
  if (yyjson_is_arr(pstDevs))
  {
    yyjson_arr_foreach(pstDevs, uIdx, uMax, pstItem)
    {
      if ((pstOut->u32DevCnt >= AF_WIN_DEV_MAX) || (!yyjson_is_obj(pstItem)))
      {
        continue;
      }
      {
        af_win_dev_item_st *pstD = &pstOut->astDevs[pstOut->u32DevCnt++];
        const char *pcId = yyjson_get_str(yyjson_obj_get(pstItem, "id"));
        const char *pcNm = yyjson_get_str(yyjson_obj_get(pstItem, "name"));
        const char *pcDt = yyjson_get_str(yyjson_obj_get(pstItem, "date"));
        snprintf(pstD->acId, sizeof(pstD->acId), "%s", (NULL != pcId) ? pcId : "");
        snprintf(pstD->acName, sizeof(pstD->acName), "%s", (NULL != pcNm) ? pcNm : "iPad");
        snprintf(pstD->acDate, sizeof(pstD->acDate), "%s", (NULL != pcDt) ? pcDt : "");
        pstD->bShowing = yyjson_get_bool(yyjson_obj_get(pstItem, "showing")) ? DM_TRUE : DM_FALSE;
      }
    }
  }
  yyjson_doc_free(pstDoc);
}

void af_win_ui_format_code(dm_in const char *pcCode, dm_in bool_t bOpen, dm_out char *pcOut,
                           dm_in size_t uCap)
{
  if ((NULL == pcOut) || (0u == uCap))
  {
    return;
  }
  if (bOpen && (NULL != pcCode) && (strlen(pcCode) >= 6u))
  {
    snprintf(pcOut, uCap, "%c%c%c  %c%c%c", pcCode[0], pcCode[1], pcCode[2], pcCode[3], pcCode[4],
             pcCode[5]);
  }
  else
  {
    snprintf(pcOut, uCap, "\xe2\x80\x94 \xe2\x80\x94 \xe2\x80\x94   \xe2\x80\x94 \xe2\x80\x94 \xe2\x80\x94");
  }
}

void af_win_ui_format_mmss(dm_in uint64 u64Sec, dm_out char *pcOut, dm_in size_t uCap)
{
  unsigned long long ullMin = (unsigned long long)(u64Sec / 60u);
  unsigned long long ullRem = (unsigned long long)(u64Sec % 60u);

  if ((NULL == pcOut) || (0u == uCap))
  {
    return;
  }
  snprintf(pcOut, uCap, "%llu:%02llu", ullMin, ullRem);
}

uint32 af_win_ui_healthy_count(dm_in const af_win_sys_probe_st *pstSys)
{
  uint32 u32Ok = 0u;

  if (NULL == pstSys)
  {
    return 0u;
  }
  if (pstSys->bVddReady)
  {
    u32Ok++;
  }
  if (AF_WIN_SVC_RUNNING == pstSys->eSvcState)
  {
    u32Ok++;
  }
  return u32Ok;
}

const af_win_dev_item_st *af_win_ui_active_dev(dm_in const af_win_view_st *pstView)
{
  uint32 i = 0u;

  if (NULL == pstView)
  {
    return NULL;
  }
  for (i = 0u; i < pstView->u32DevCnt; i++)
  {
    if (pstView->astDevs[i].bShowing)
    {
      return &pstView->astDevs[i];
    }
  }
  return NULL;
}

void af_win_ui_disp_label(dm_in const af_win_disp_item_st *pstDisp, dm_in uint32 u32Idx,
                          dm_in bool_t bZh, dm_out char *pcOut, dm_in size_t uCap)
{
  if ((NULL == pcOut) || (0u == uCap))
  {
    return;
  }
  if (NULL == pstDisp)
  {
    snprintf(pcOut, uCap, "%s", bZh ? "未检测到显示器" : "No displays detected");
    return;
  }
  if (pstDisp->bVirtual)
  {
    snprintf(pcOut, uCap,
             bZh ? "显示器 %u · AfarVDD 扩展屏 (%u×%u)" : "Display %u · AfarVDD (%ux%u)",
             (unsigned)(u32Idx + 1u), (unsigned)pstDisp->u32W, (unsigned)pstDisp->u32H);
  }
  else
  {
    snprintf(pcOut, uCap, bZh ? "显示器 %u (%u×%u)%s" : "Display %u (%ux%u)%s",
             (unsigned)(u32Idx + 1u), (unsigned)pstDisp->u32W, (unsigned)pstDisp->u32H,
             pstDisp->bPrimary ? (bZh ? " [主屏]" : " [Primary]") : "");
  }
}

/* ============================ DIP 流式卡片布局与命中测试 ============================ */

static void af__add_hit(af_win_ui_layout_st *pstLay, int32 iL, int32 iT, int32 iR, int32 iB,
                        af_win_hit_kind_et eKind, int32 i32Idx)
{
  af_win_hit_rect_st *pstH = NULL;

  if (pstLay->u32HitCnt >= AF_WIN_HIT_MAX)
  {
    return;
  }
  pstH = &pstLay->astHits[pstLay->u32HitCnt++];
  pstH->stRc.left = iL;
  pstH->stRc.top = iT;
  pstH->stRc.right = iR;
  pstH->stRc.bottom = iB;
  pstH->eKind = eKind;
  pstH->i32Index = i32Idx;
}

static int32 af__layout_pair_card(const af_win_ui_state_st *pstSt, af_win_ui_layout_st *pstLay,
                                  int32 iX, int32 iW, int32 iY)
{
  bool_t bOpen = ((pstSt->stView.u64PairLeft > 0u) && ('\0' != pstSt->stView.acCode[0])) ? DM_TRUE
                                                                                        : DM_FALSE;
  int32 iCardH = AF_UI_CARD_HDR + 134;
  int32 iBtnY = iY + AF_UI_CARD_HDR + 86;
  int32 iBtnH = 34;

  pstLay->stPairCardRc.left = iX;
  pstLay->stPairCardRc.top = iY;
  pstLay->stPairCardRc.right = iX + iW;
  pstLay->stPairCardRc.bottom = iY + iCardH;

  if (bOpen)
  {
    int32 iRotW = 104;
    int32 iGap = 10;
    int32 iPriW = iW - 32 - iRotW - iGap;
    SetRect(&pstLay->stPairBtnPrimaryRc, iX + 16, iBtnY, iX + 16 + iPriW, iBtnY + iBtnH);
    SetRect(&pstLay->stPairBtnRotateRc, iX + 16 + iPriW + iGap, iBtnY, iX + iW - 16,
            iBtnY + iBtnH);
    af__add_hit(pstLay, pstLay->stPairBtnPrimaryRc.left, pstLay->stPairBtnPrimaryRc.top,
                pstLay->stPairBtnPrimaryRc.right, pstLay->stPairBtnPrimaryRc.bottom,
                AF_HIT_PAIR_TOGGLE, 0);
    af__add_hit(pstLay, pstLay->stPairBtnRotateRc.left, pstLay->stPairBtnRotateRc.top,
                pstLay->stPairBtnRotateRc.right, pstLay->stPairBtnRotateRc.bottom,
                AF_HIT_PAIR_ROTATE, 0);
  }
  else
  {
    SetRect(&pstLay->stPairBtnPrimaryRc, iX + 16, iBtnY, iX + iW - 16, iBtnY + iBtnH);
    SetRectEmpty(&pstLay->stPairBtnRotateRc);
    af__add_hit(pstLay, pstLay->stPairBtnPrimaryRc.left, pstLay->stPairBtnPrimaryRc.top,
                pstLay->stPairBtnPrimaryRc.right, pstLay->stPairBtnPrimaryRc.bottom,
                AF_HIT_PAIR_TOGGLE, 0);
  }
  return iY + iCardH + AF_UI_GAP;
}

static int32 af__layout_dev_card(const af_win_ui_state_st *pstSt, af_win_ui_layout_st *pstLay,
                                 int32 iX, int32 iW, int32 iY)
{
  uint32 u32Rows = (pstSt->stView.u32DevCnt > 0u) ? pstSt->stView.u32DevCnt : 1u;
  int32 iCardH = AF_UI_CARD_HDR + (int32)(u32Rows * AF_UI_DEV_ROW_H);
  uint32 i = 0u;

  SetRect(&pstLay->stDevCardRc, iX, iY, iX + iW, iY + iCardH);
  for (i = 0u; i < pstSt->stView.u32DevCnt; i++)
  {
    int32 iRowY = iY + AF_UI_CARD_HDR + (int32)(i * AF_UI_DEV_ROW_H);
    int32 iUnpW = 62;
    int32 iUnpR = iX + iW - 12;
    int32 iUnpL = iUnpR - iUnpW;
    int32 iBtnT = iRowY + 14;
    int32 iBtnB = iBtnT + 28;
    af__add_hit(pstLay, iUnpL, iBtnT, iUnpR, iBtnB, AF_HIT_DEV_UNPAIR, (int32)i);
    if (pstSt->stView.astDevs[i].bShowing)
    {
      int32 iDiscW = 58;
      int32 iDiscR = iUnpL - 6;
      af__add_hit(pstLay, iDiscR - iDiscW, iBtnT, iDiscR, iBtnB, AF_HIT_DEV_DISCONNECT, (int32)i);
    }
  }
  return iY + iCardH + AF_UI_GAP;
}

static int32 af__layout_sys_card(const af_win_ui_state_st *pstSt, af_win_ui_layout_st *pstLay,
                                 int32 iX, int32 iW, int32 iY)
{
  int32 iDispH = 48;
  int32 iCardH = AF_UI_CARD_HDR + (2 * AF_UI_ROW_H) + iDispH;
  int32 iSvcY = iY + AF_UI_CARD_HDR + AF_UI_ROW_H;
  int32 iDispY = iY + AF_UI_CARD_HDR + (2 * AF_UI_ROW_H);

  SetRect(&pstLay->stSysCardRc, iX, iY, iX + iW, iY + iCardH);
  if ((AF_WIN_SVC_RUNNING != pstSt->stSys.eSvcState) && (!pstSt->stSys.bAdmin))
  {
    SetRect(&pstLay->stElevBtnRc, iX + iW - 92, iSvcY + 13, iX + iW - 14, iSvcY + 41);
    af__add_hit(pstLay, pstLay->stElevBtnRc.left, pstLay->stElevBtnRc.top,
                pstLay->stElevBtnRc.right, pstLay->stElevBtnRc.bottom, AF_HIT_ELEVATE, 0);
  }
  else
  {
    SetRectEmpty(&pstLay->stElevBtnRc);
  }
  SetRect(&pstLay->stDispBtnRc, iX + 104, iDispY + 9, iX + iW - 14, iDispY + 39);
  af__add_hit(pstLay, pstLay->stDispBtnRc.left, pstLay->stDispBtnRc.top,
              pstLay->stDispBtnRc.right, pstLay->stDispBtnRc.bottom, AF_HIT_DISP_SELECT, 0);
  return iY + iCardH + 12;
}

static void af__layout_modal(af_win_ui_layout_st *pstLay, int32 iClientW, int32 iViewH)
{
  int32 iMw = 308;
  int32 iMh = 186;
  int32 iMx = (iClientW - iMw) / 2;
  int32 iMy = (iViewH - iMh) / 2;

  if (iMy < 24)
  {
    iMy = 24;
  }
  SetRect(&pstLay->stModalBoxRc, iMx, iMy, iMx + iMw, iMy + iMh);
  SetRect(&pstLay->stModalYesRc, iMx + 18, iMy + 102, iMx + iMw - 18, iMy + 134);
  SetRect(&pstLay->stModalNoRc, iMx + 18, iMy + 142, iMx + iMw - 18, iMy + 174);
  af__add_hit(pstLay, pstLay->stModalYesRc.left, pstLay->stModalYesRc.top,
              pstLay->stModalYesRc.right, pstLay->stModalYesRc.bottom, AF_HIT_MODAL_YES, 0);
  af__add_hit(pstLay, pstLay->stModalNoRc.left, pstLay->stModalNoRc.top, pstLay->stModalNoRc.right,
              pstLay->stModalNoRc.bottom, AF_HIT_MODAL_NO, 0);
}

void af_win_ui_compute_layout(dm_in const af_win_ui_state_st *pstSt, dm_in int32 i32ClientW,
                              dm_in int32 i32ViewH, dm_out af_win_ui_layout_st *pstOut)
{
  int32 iW = (i32ClientW >= 360) ? i32ClientW : AF_WIN_UI_CLIENT_W;
  int32 iCardX = AF_UI_PAD_X;
  int32 iCardW = iW - (2 * AF_UI_PAD_X);
  int32 iY = 18;
  int32 iEffViewH = 0;

  if ((NULL == pstSt) || (NULL == pstOut))
  {
    return;
  }
  memset(pstOut, 0, sizeof(*pstOut));
  pstOut->i32ClientW = iW;

  SetRect(&pstOut->stHeroRc, iCardX, iY, iCardX + iCardW, iY + 48);
  iY += 48 + AF_UI_GAP;

  if ('\0' != pstSt->stView.acError[0])
  {
    SetRect(&pstOut->stErrRc, iCardX, iY, iCardX + iCardW, iY + 34);
    iY += 34 + 10;
  }
  else
  {
    SetRectEmpty(&pstOut->stErrRc);
  }

  iY = af__layout_pair_card(pstSt, pstOut, iCardX, iCardW, iY);
  iY = af__layout_dev_card(pstSt, pstOut, iCardX, iCardW, iY);
  iY = af__layout_sys_card(pstSt, pstOut, iCardX, iCardW, iY);

  SetRect(&pstOut->stFooterRc, iCardX, iY, iCardX + iCardW, iY + 28);
  SetRect(&pstOut->stAutoHitRc, iCardX, iY + 2, iCardX + 150, iY + 26);
  SetRect(&pstOut->stRefreshHitRc, iCardX + iCardW - 140, iY + 2, iCardX + iCardW - 84, iY + 26);
  af__add_hit(pstOut, pstOut->stAutoHitRc.left, pstOut->stAutoHitRc.top, pstOut->stAutoHitRc.right,
              pstOut->stAutoHitRc.bottom, AF_HIT_AUTOSTART, 0);
  af__add_hit(pstOut, pstOut->stRefreshHitRc.left, pstOut->stRefreshHitRc.top,
              pstOut->stRefreshHitRc.right, pstOut->stRefreshHitRc.bottom, AF_HIT_REFRESH, 0);

  pstOut->i32ContentH = iY + 28 + 16;
  iEffViewH = (i32ViewH > 0) ? i32ViewH : pstOut->i32ContentH;
  if (pstSt->bModalOpen)
  {
    af__layout_modal(pstOut, iW, iEffViewH);
  }
}

int32 af_win_ui_hit_test(dm_in const af_win_ui_layout_st *pstLay, dm_in int32 i32DipX,
                         dm_in int32 i32DipY, dm_in bool_t bModalOpen)
{
  uint32 i = 0u;

  if (NULL == pstLay)
  {
    return -1;
  }
  for (i = pstLay->u32HitCnt; i > 0u; i--)
  {
    const af_win_hit_rect_st *pstH = &pstLay->astHits[i - 1u];
    bool_t bIsModal = (AF_HIT_MODAL_YES == pstH->eKind) || (AF_HIT_MODAL_NO == pstH->eKind);
    if (bModalOpen && (!bIsModal))
    {
      continue;
    }
    if ((!bModalOpen) && bIsModal)
    {
      continue;
    }
    if ((i32DipX >= pstH->stRc.left) && (i32DipX < pstH->stRc.right) &&
        (i32DipY >= pstH->stRc.top) && (i32DipY < pstH->stRc.bottom))
    {
      return (int32)(i - 1u);
    }
  }
  return -1;
}
