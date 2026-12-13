/**
 ******************************************************************************
 * @file    af_win_wnd_draw.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-031 Windows 现代纯白线稿卡片各业务区块与二次确认弹窗绘制。
 ******************************************************************************
 */

#include <dm/link.h>
#include <dm/module.h>
#include "af_modules.h"
#include "af_win_wnd_gfx.h"

#include <stdio.h>
#include <string.h>

static bool_t af__is_hit_state(const af_win_draw_ctx_st *pstC, af_win_hit_kind_et eKind,
                               int32 iIdx, bool_t bCheckPress)
{
  int32 iCur = bCheckPress ? pstC->pstSt->i32PressIdx : pstC->pstSt->i32HoverIdx;

  if ((iCur < 0) || ((uint32)iCur >= pstC->pstLay->u32HitCnt))
  {
    return DM_FALSE;
  }
  return ((pstC->pstLay->astHits[iCur].eKind == eKind) &&
          (pstC->pstLay->astHits[iCur].i32Index == iIdx))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__draw_hero(af_win_draw_ctx_st *pstC)
{
  const af_win_ui_state_st *pstSt = pstC->pstSt;
  const af_win_dev_item_st *pstAct = af_win_ui_active_dev(&pstSt->stView);
  uint32 u32Ok = af_win_ui_healthy_count(&pstSt->stSys);
  const char *pcHost = ('\0' != pstSt->stView.acName[0]) ? pstSt->stView.acName
                                                          : pstSt->stSys.acHostName;
  const char *pcIp = ('\0' != pstSt->stSys.acLanIps[0]) ? pstSt->stSys.acLanIps : "127.0.0.1";
  char acSub[220];
  char acPill[96];
  UINT32 uBg = AF_C_GREEN_BG;
  UINT32 uBd = AF_C_GREEN;
  COLORREF uClr = AF_RGB_GREEN;
  int32 iPillW = 0;
  RECT stTitleRc;
  RECT stSubRc;

  if (NULL != pstAct)
  {
    uBg = AF_C_YELLOW;
    uBd = AF_C_INK;
    uClr = AF_RGB_INK;
    snprintf(acPill, sizeof(acPill), pstSt->bZh ? "正在投屏 · %s" : "Streaming · %s",
             pstAct->acName);
  }
  else if (u32Ok < 2u)
  {
    uBg = AF_C_AMBER_BG;
    uBd = AF_C_AMBER;
    uClr = AF_RGB_AMBER;
    snprintf(acPill, sizeof(acPill), pstSt->bZh ? "%u 项组件需注意" : "%u Issue(s)",
             (unsigned)(2u - u32Ok));
  }
  else
  {
    snprintf(acPill, sizeof(acPill), "%s", pstSt->bZh ? "已就绪 · 未连接" : "Ready · Idle");
  }
  iPillW = af_gfx_draw_pill(pstC, pstC->pstLay->stHeroRc.right, pstC->pstLay->stHeroRc.top + 3, 27,
                            188, uBg, uBd, uClr, DM_TRUE, DM_TRUE, acPill);
  SetRect(&stTitleRc, pstC->pstLay->stHeroRc.left, pstC->pstLay->stHeroRc.top,
          pstC->pstLay->stHeroRc.right - iPillW - 10, pstC->pstLay->stHeroRc.top + 28);
  af_gfx_draw_text_dip(pstC, AF_F_HERO, AF_RGB_INK, &stTitleRc,
                       ('\0' != pcHost[0]) ? pcHost : "Afar Host",
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  snprintf(acSub, sizeof(acSub),
           pstSt->stSys.bUsbWired
               ? (pstSt->bZh ? "LAN %s:%u  ·  USB-C 直连就绪" : "LAN %s:%u  ·  USB-C Ready")
               : "LAN %s:%u",
           pcIp, (unsigned)pstSt->stSys.u16Port);
  SetRect(&stSubRc, pstC->pstLay->stHeroRc.left, pstC->pstLay->stHeroRc.top + 30,
          pstC->pstLay->stHeroRc.right, pstC->pstLay->stHeroRc.bottom);
  af_gfx_draw_text_dip(pstC, AF_F_MONO, AF_RGB_SUB, &stSubRc, acSub,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static const char *af__tr_view_error(const char *pcErr, bool_t bZh)
{
  if ((NULL == pcErr) || ('\0' == pcErr[0]) || bZh)
  {
    return (NULL != pcErr) ? pcErr : "";
  }
  if (0 == strcmp(pcErr, "取消了"))
  {
    return "Cancelled";
  }
  if (0 == strcmp(pcErr, "配置失败"))
  {
    return "Configuration failed";
  }
  if (0 == strcmp(pcErr, "脚本构造失败"))
  {
    return "Failed to prepare setup script";
  }
  if (0 == strcmp(pcErr, "后台任务提交失败"))
  {
    return "Failed to submit background task";
  }
  return pcErr;
}

static void af__draw_error(af_win_draw_ctx_st *pstC)
{
  const RECT *pstRc = &pstC->pstLay->stErrRc;
  RECT stTxt;

  if (IsRectEmpty(pstRc))
  {
    return;
  }
  af_gfx_fill_round(pstC, af_gfx_pxf(pstC, (float)pstRc->left),
                    af_gfx_pxf(pstC, (float)(pstRc->top - pstC->i32ScrollDip)),
                    af_gfx_pxf(pstC, (float)(pstRc->right - pstRc->left)),
                    af_gfx_pxf(pstC, (float)(pstRc->bottom - pstRc->top)), af_gfx_pxf(pstC, 9.0f),
                    AF_C_RED_BG, AF_C_RED, 1.5f);
  SetRect(&stTxt, pstRc->left + 12, pstRc->top, pstRc->right - 12, pstRc->bottom);
  af_gfx_draw_text_dip(pstC, AF_F_BODY, AF_RGB_RED, &stTxt,
                       af__tr_view_error(pstC->pstSt->stView.acError, pstC->pstSt->bZh),
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static void af__draw_pair_card(af_win_draw_ctx_st *pstC)
{
  const af_win_ui_state_st *pstSt = pstC->pstSt;
  const RECT *pstCard = &pstC->pstLay->stPairCardRc;
  bool_t bOpen = ((pstSt->stView.u64PairLeft > 0u) && ('\0' != pstSt->stView.acCode[0])) ? DM_TRUE
                                                                                        : DM_FALSE;
  char acCode[32];
  char acHint[160];
  COLORREF uHintClr = AF_RGB_SUB;
  RECT stCodeRc;
  RECT stHintRc;

  af_gfx_draw_card_shell(pstC, pstCard, pstSt->bZh ? "6 位配对码" : "6-Digit Pairing Code",
                         bOpen ? (pstSt->bZh ? "等待 iPad 输入…" : "Waiting for iPad…")
                               : (pstSt->bZh ? "默认关闭更安全" : "Closed by default"));
  af_win_ui_format_code(pstSt->stView.acCode, bOpen, acCode, sizeof(acCode));
  SetRect(&stCodeRc, pstCard->left + 14, pstCard->top + 42, pstCard->right - 14, pstCard->top + 88);
  af_gfx_draw_text_dip(pstC, AF_F_CODE, bOpen ? AF_RGB_INK : AF_RGB_OFF, &stCodeRc, acCode,
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE);

  if (bOpen)
  {
    char acMmss[24];
    af_win_ui_format_mmss(pstSt->stView.u64PairLeft, acMmss, sizeof(acMmss));
    snprintf(acHint, sizeof(acHint),
             pstSt->bZh ? "配对码有效剩余 %s · 请在 iPad 端输入，用过自动轮换"
                        : "Valid for %s · Enter on iPad, rotates after use",
             acMmss);
  }
  else if (pstSt->stView.u64PairLock > 0u)
  {
    uHintClr = AF_RGB_AMBER;
    snprintf(acHint, sizeof(acHint),
             pstSt->bZh ? "尝试次数过多，请等待 %llu 秒" : "Too many attempts, wait %llu s",
             (unsigned long long)pstSt->stView.u64PairLock);
  }
  else if ('\0' != pstSt->stView.acPairDone[0])
  {
    uHintClr = AF_RGB_GREEN;
    snprintf(acHint, sizeof(acHint), pstSt->bZh ? "已成功配对：%s" : "Paired with %s",
             pstSt->stView.acPairDone);
  }
  else
  {
    snprintf(acHint, sizeof(acHint),
             pstSt->bZh ? "点击按钮生成 6 位配对码，10 分钟内未配对自动关闭"
                        : "Generate a 6-digit code; closes automatically after 10 min");
  }
  SetRect(&stHintRc, pstCard->left + 14, pstCard->top + 92, pstCard->right - 14, pstCard->top + 112);
  af_gfx_draw_text_dip(pstC, AF_F_BODY, uHintClr, &stHintRc, acHint,
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  af_gfx_draw_button(pstC, &pstC->pstLay->stPairBtnPrimaryRc,
                     bOpen ? (pstSt->bZh ? "停止配对" : "Stop Pairing")
                           : (pstSt->bZh ? "开启配对码" : "Open Pairing Code"),
                     DM_TRUE, af__is_hit_state(pstC, AF_HIT_PAIR_TOGGLE, 0, DM_FALSE),
                     af__is_hit_state(pstC, AF_HIT_PAIR_TOGGLE, 0, DM_TRUE));
  if (bOpen && (!IsRectEmpty(&pstC->pstLay->stPairBtnRotateRc)))
  {
    af_gfx_draw_button(pstC, &pstC->pstLay->stPairBtnRotateRc, pstSt->bZh ? "换一个码" : "Rotate",
                       DM_FALSE, af__is_hit_state(pstC, AF_HIT_PAIR_ROTATE, 0, DM_FALSE),
                       af__is_hit_state(pstC, AF_HIT_PAIR_ROTATE, 0, DM_TRUE));
  }
}

static void af__draw_dev_row(af_win_draw_ctx_st *pstC, uint32 u32Idx, int32 iRowY)
{
  const af_win_ui_state_st *pstSt = pstC->pstSt;
  const af_win_dev_item_st *pstD = &pstSt->stView.astDevs[u32Idx];
  const RECT *pstCard = &pstC->pstLay->stDevCardRc;
  int32 iUnpR = pstCard->right - 12;
  int32 iUnpL = iUnpR - 62;
  int32 iRightBound = pstD->bShowing ? (iUnpL - 70) : (iUnpL - 8);
  char acDesc[128];
  RECT stNmRc;
  RECT stDescRc;
  RECT stUnpRc;

  if (u32Idx > 0u)
  {
    af_gfx_draw_line_dip(pstC, (float)pstCard->left + 1.0f, (float)(iRowY - pstC->i32ScrollDip),
                         (float)pstCard->right - 1.0f, (float)(iRowY - pstC->i32ScrollDip),
                         AF_C_LINE, 1.0f);
  }
  af_gfx_draw_mark(pstC, pstCard->left + 14, iRowY + 18, DM_TRUE);
  {
    int iNmPx = af_gfx_measure_text_w(pstC, AF_F_TITLE, pstD->acName);
    int32 iNmW = MulDiv(iNmPx, 96, (int)pstC->uDpi) + 4;
    int32 iMaxNmW = iRightBound - (pstCard->left + 44) - (pstD->bShowing ? 64 : 0);
    if (iNmW > iMaxNmW) { iNmW = iMaxNmW; }
    SetRect(&stNmRc, pstCard->left + 44, iRowY + 10, pstCard->left + 44 + iNmW, iRowY + 30);
    af_gfx_draw_text_dip(pstC, AF_F_TITLE, AF_RGB_INK, &stNmRc, pstD->acName,
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (pstD->bShowing)
    {
      (void)af_gfx_draw_pill(pstC, stNmRc.right + 6, iRowY + 11, 19, 68, AF_C_YELLOW, AF_C_INK,
                             AF_RGB_INK, DM_FALSE, DM_FALSE, pstSt->bZh ? "连接中" : "Active");
    }
  }
  snprintf(acDesc, sizeof(acDesc),
           pstD->bShowing ? (pstSt->bZh ? "配对于 %s · 直连投屏中" : "Paired %s · Streaming")
                          : (pstSt->bZh ? "配对于 %s" : "Paired %s"),
           ('\0' != pstD->acDate[0]) ? pstD->acDate : "-");
  SetRect(&stDescRc, pstCard->left + 44, iRowY + 31, iRightBound, iRowY + 49);
  af_gfx_draw_text_dip(pstC, AF_F_BODY, AF_RGB_SUB, &stDescRc, acDesc,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  if (pstD->bShowing)
  {
    RECT stDiscRc;
    SetRect(&stDiscRc, iUnpL - 64, iRowY + 14, iUnpL - 6, iRowY + 42);
    af_gfx_draw_button(pstC, &stDiscRc, pstSt->bZh ? "断开" : "Stop", DM_FALSE,
                       af__is_hit_state(pstC, AF_HIT_DEV_DISCONNECT, (int32)u32Idx, DM_FALSE),
                       af__is_hit_state(pstC, AF_HIT_DEV_DISCONNECT, (int32)u32Idx, DM_TRUE));
  }
  SetRect(&stUnpRc, iUnpL, iRowY + 14, iUnpR, iRowY + 42);
  af_gfx_draw_text_dip(pstC, AF_F_LINK, AF_RGB_RED, &stUnpRc, pstSt->bZh ? "取消配对" : "Unpair",
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void af__draw_dev_card(af_win_draw_ctx_st *pstC)
{
  const af_win_ui_state_st *pstSt = pstC->pstSt;
  const RECT *pstCard = &pstC->pstLay->stDevCardRc;
  char acMeta[48];
  uint32 i = 0u;

  snprintf(acMeta, sizeof(acMeta), pstSt->bZh ? "%u 台设备" : "%u paired",
           (unsigned)pstSt->stView.u32DevCnt);
  af_gfx_draw_card_shell(pstC, pstCard, pstSt->bZh ? "已配对 iPad" : "Paired iPads", acMeta);
  if (0u == pstSt->stView.u32DevCnt)
  {
    int32 iRowY = pstCard->top + 34;
    RECT stT;
    RECT stD;
    af_gfx_draw_mark(pstC, pstCard->left + 14, iRowY + 18, DM_FALSE);
    SetRect(&stT, pstCard->left + 44, iRowY + 10, pstCard->right - 14, iRowY + 30);
    SetRect(&stD, pstCard->left + 44, iRowY + 31, pstCard->right - 14, iRowY + 49);
    af_gfx_draw_text_dip(pstC, AF_F_TITLE, AF_RGB_INK, &stT,
                         pstSt->bZh ? "尚未配对 iPad" : "No Paired iPads",
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    af_gfx_draw_text_dip(pstC, AF_F_BODY, AF_RGB_SUB, &stD,
                         pstSt->bZh ? "点击上方“开启配对码”添加设备"
                                    : "Open a pairing code above to add an iPad",
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    return;
  }
  for (i = 0u; i < pstSt->stView.u32DevCnt; i++)
  {
    af__draw_dev_row(pstC, i, pstCard->top + 34 + (int32)(i * 56u));
  }
}

static void af__draw_sys_row(af_win_draw_ctx_st *pstC, int32 iRowY, bool_t bOk,
                             const char *pcTitle, const char *pcBadge, const char *pcDesc,
                             int32 iRightPad)
{
  const RECT *pstCard = &pstC->pstLay->stSysCardRc;
  int iTitleW = MulDiv(af_gfx_measure_text_w(pstC, AF_F_TITLE, pcTitle), 96, (int)pstC->uDpi) + 4;
  RECT stT;
  RECT stD;

  if (iRowY > (pstCard->top + 34))
  {
    af_gfx_draw_line_dip(pstC, (float)pstCard->left + 1.0f, (float)(iRowY - pstC->i32ScrollDip),
                         (float)pstCard->right - 1.0f, (float)(iRowY - pstC->i32ScrollDip),
                         AF_C_LINE, 1.0f);
  }
  af_gfx_draw_mark(pstC, pstCard->left + 14, iRowY + 17, bOk);
  SetRect(&stT, pstCard->left + 44, iRowY + 9, pstCard->left + 44 + iTitleW, iRowY + 29);
  af_gfx_draw_text_dip(pstC, AF_F_TITLE, AF_RGB_INK, &stT, pcTitle,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  (void)af_gfx_draw_pill(pstC, stT.right + 6, iRowY + 10, 19, 90,
                         bOk ? AF_C_GREEN_BG : AF_C_AMBER_BG, bOk ? AF_C_GREEN_BD : AF_C_AMBER_BD,
                         bOk ? AF_RGB_GREEN : AF_RGB_AMBER, DM_FALSE, DM_FALSE, pcBadge);
  SetRect(&stD, pstCard->left + 44, iRowY + 30, pstCard->right - iRightPad, iRowY + 48);
  af_gfx_draw_text_dip(pstC, AF_F_BODY, AF_RGB_SUB, &stD, pcDesc,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static void af__draw_disp_selector(af_win_draw_ctx_st *pstC, int32 iDispY)
{
  const af_win_ui_state_st *pstSt = pstC->pstSt;
  const RECT *pstCard = &pstC->pstLay->stSysCardRc;
  const RECT *pstBtn = &pstC->pstLay->stDispBtnRc;
  char acLbl[128];
  uint32 i = 0u;
  uint32 u32Sel = 0u;
  RECT stLblRc;
  RECT stValRc;

  af_gfx_draw_line_dip(pstC, (float)pstCard->left + 1.0f, (float)(iDispY - pstC->i32ScrollDip),
                       (float)pstCard->right - 1.0f, (float)(iDispY - pstC->i32ScrollDip),
                       AF_C_LINE, 1.0f);
  SetRect(&stLblRc, pstCard->left + 14, iDispY, pstBtn->left - 8, iDispY + 48);
  af_gfx_draw_text_dip(pstC, AF_F_HDR, AF_RGB_INK, &stLblRc,
                       pstSt->bZh ? "投屏显示器" : "Display", DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  for (i = 0u; i < pstSt->stSys.u32DispCnt; i++)
  {
    if ((0u != pstSt->stSys.u32ActiveDispId) &&
        (pstSt->stSys.astDisps[i].u32Id == pstSt->stSys.u32ActiveDispId))
    {
      u32Sel = i;
      break;
    }
  }
  af_win_ui_disp_label((pstSt->stSys.u32DispCnt > 0u) ? &pstSt->stSys.astDisps[u32Sel] : NULL,
                       u32Sel, pstSt->bZh, acLbl, sizeof(acLbl));
  af_gfx_fill_round(pstC, af_gfx_pxf(pstC, (float)pstBtn->left),
                    af_gfx_pxf(pstC, (float)(pstBtn->top - pstC->i32ScrollDip)),
                    af_gfx_pxf(pstC, (float)(pstBtn->right - pstBtn->left)),
                    af_gfx_pxf(pstC, (float)(pstBtn->bottom - pstBtn->top)), af_gfx_pxf(pstC, 8.0f),
                    af__is_hit_state(pstC, AF_HIT_DISP_SELECT, 0, DM_FALSE) ? AF_C_FILL : AF_C_WHITE,
                    AF_C_INK, 1.8f);
  af_gfx_draw_chevron_dip(pstC, (float)(pstBtn->right - 14),
                          (float)(pstBtn->top - pstC->i32ScrollDip + 15), AF_C_INK);
  SetRect(&stValRc, pstBtn->left + 10, pstBtn->top, pstBtn->right - 24, pstBtn->bottom);
  af_gfx_draw_text_dip(pstC, AF_F_BODY, AF_RGB_INK, &stValRc, acLbl,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

static void af__draw_sys_card(af_win_draw_ctx_st *pstC)
{
  const af_win_ui_state_st *pstSt = pstC->pstSt;
  const af_win_sys_probe_st *pstSys = &pstSt->stSys;
  const RECT *pstCard = &pstC->pstLay->stSysCardRc;
  uint32 u32Ok = af_win_ui_healthy_count(pstSys);
  bool_t bSvcOk = (AF_WIN_SVC_RUNNING == pstSys->eSvcState) ? DM_TRUE : DM_FALSE;
  bool_t bShowElev = (!IsRectEmpty(&pstC->pstLay->stElevBtnRc)) ? DM_TRUE : DM_FALSE;
  char acMeta[32];
  const char *pcSvcBadge = NULL;
  const char *pcSvcDesc = NULL;

  snprintf(acMeta, sizeof(acMeta),
           (2u == u32Ok) ? (pstSt->bZh ? "全部就绪" : "All Healthy")
                         : (pstSt->bZh ? "%u/2 正常" : "%u/2 Healthy"),
           (unsigned)u32Ok);
  af_gfx_draw_card_shell(pstC, pstCard,
                         pstSt->bZh ? "核心驱动与服务状态" : "Drivers & System Service", acMeta);
  af__draw_sys_row(
      pstC, pstCard->top + 34, pstSys->bVddReady, "AfarVDD",
      pstSys->bVddReady ? (pstSt->bZh ? "已加载" : "Ready") : (pstSt->bZh ? "未检测到" : "Missing"),
      pstSys->bVddReady
          ? (pstSt->bZh ? "虚拟扩展屏驱动 (IddCx 1.2) · 支持独立扩展屏"
                        : "Virtual Display (IddCx 1.2) · Extend display ready")
          : (pstSt->bZh ? "虚拟显示器驱动未启用，仅可使用物理主屏镜像"
                        : "Virtual display offline; physical screen mirror only"),
      14);
  if (bSvcOk)
  {
    pcSvcBadge = pstSt->bZh ? "运行中" : "Running";
    pcSvcDesc = pstSt->bZh ? "LocalSystem 系统服务 · 已支持锁屏与管理员 UAC 操控"
                           : "LocalSystem SCM Service · Lockscreen & UAC enabled";
  }
  else if (AF_WIN_SVC_STOPPED == pstSys->eSvcState)
  {
    pcSvcBadge = pstSt->bZh ? "已停止" : "Stopped";
    pcSvcDesc = pstSt->bZh ? "系统服务未启动 · 管理员窗口可能无法遥控"
                           : "Service stopped · Elevated windows need admin mode";
  }
  else
  {
    pcSvcBadge = pstSt->bZh ? "未安装" : "Not Installed";
    pcSvcDesc = pstSys->bAdmin ? (pstSt->bZh ? "管理员权限运行中（未注册系统服务）"
                                             : "Running as Admin (SCM service not installed)")
                               : (pstSt->bZh ? "普通权限运行中（遇管理员窗口可提权重启）"
                                             : "Standard mode (restart as admin for UAC)");
  }
  af__draw_sys_row(pstC, pstCard->top + 88, bSvcOk, "AfarService", pcSvcBadge, pcSvcDesc,
                   bShowElev ? 98 : 14);
  if (bShowElev)
  {
    af_gfx_draw_button(pstC, &pstC->pstLay->stElevBtnRc, pstSt->bZh ? "提权重启" : "Admin",
                       DM_FALSE, af__is_hit_state(pstC, AF_HIT_ELEVATE, 0, DM_FALSE),
                       af__is_hit_state(pstC, AF_HIT_ELEVATE, 0, DM_TRUE));
  }
  af__draw_disp_selector(pstC, pstCard->top + 142);
}

static void af__draw_footer(af_win_draw_ctx_st *pstC)
{
  const af_win_ui_state_st *pstSt = pstC->pstSt;
  const RECT *pstFt = &pstC->pstLay->stFooterRc;
  bool_t bOn = pstSt->stSys.bAutostart;
  float fSy = (float)(pstFt->top + 5 - pstC->i32ScrollDip);
  char acVer[48];
  RECT stLblRc;
  RECT stVerRc;

  af_gfx_fill_round(pstC, af_gfx_pxf(pstC, (float)pstFt->left), af_gfx_pxf(pstC, fSy),
                    af_gfx_pxf(pstC, 34.0f), af_gfx_pxf(pstC, 18.0f), af_gfx_pxf(pstC, 9.0f),
                    bOn ? AF_C_YELLOW : AF_C_FILL, AF_C_INK, 1.8f);
  af_gfx_fill_ellipse_dip(pstC, (float)pstFt->left + (bOn ? 19.0f : 3.5f), fSy + 3.5f, 11.0f,
                          AF_C_INK);
  SetRect(&stLblRc, pstFt->left + 42, pstFt->top, pstFt->left + 170, pstFt->bottom);
  af_gfx_draw_text_dip(pstC, AF_F_HDR, AF_RGB_INK, &stLblRc,
                       pstSt->bZh ? "开机自启动" : "Launch at Startup",
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  af_gfx_draw_text_dip(pstC, AF_F_LINK, AF_RGB_SUB, &pstC->pstLay->stRefreshHitRc,
                       pstSt->bZh ? "刷新" : "Refresh", DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  snprintf(acVer, sizeof(acVer), "Afar v%s",
           ('\0' != pstSt->stView.acVersion[0]) ? pstSt->stView.acVersion : AF_VERSION);
  SetRect(&stVerRc, pstFt->right - 84, pstFt->top, pstFt->right, pstFt->bottom);
  af_gfx_draw_text_dip(pstC, AF_F_BODY, AF_RGB_SUB, &stVerRc, acVer,
                       DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

static void af__draw_modal(af_win_draw_ctx_st *pstC)
{
  const af_win_ui_state_st *pstSt = pstC->pstSt;
  const RECT *pstBox = &pstC->pstLay->stModalBoxRc;
  const RECT *pstYes = &pstC->pstLay->stModalYesRc;
  int32 iSavedScroll = pstC->i32ScrollDip;
  char acTitle[96];
  RECT stT;
  RECT stD;

  if (!pstSt->bModalOpen) { return; }
  pstC->i32ScrollDip = 0;
  af_gfx_fill_rect_px(pstC, 0.0f, 0.0f, (float)pstC->iPxW, (float)pstC->iPxH, AF_C_DIM);
  af_gfx_fill_round(pstC, af_gfx_pxf(pstC, (float)(pstBox->left + 4)),
                    af_gfx_pxf(pstC, (float)(pstBox->top + 5)),
                    af_gfx_pxf(pstC, (float)(pstBox->right - pstBox->left)),
                    af_gfx_pxf(pstC, (float)(pstBox->bottom - pstBox->top)),
                    af_gfx_pxf(pstC, 14.0f), AF_C_INK, 0u, 0.0f);
  af_gfx_fill_round(pstC, af_gfx_pxf(pstC, (float)pstBox->left),
                    af_gfx_pxf(pstC, (float)pstBox->top),
                    af_gfx_pxf(pstC, (float)(pstBox->right - pstBox->left)),
                    af_gfx_pxf(pstC, (float)(pstBox->bottom - pstBox->top)),
                    af_gfx_pxf(pstC, 14.0f), AF_C_WHITE, AF_C_INK, 2.0f);
  snprintf(acTitle, sizeof(acTitle), pstSt->bZh ? "取消配对“%s”？" : "Unpair \"%s\"?",
           pstSt->acModalDevName);
  SetRect(&stT, pstBox->left + 16, pstBox->top + 18, pstBox->right - 16, pstBox->top + 42);
  SetRect(&stD, pstBox->left + 18, pstBox->top + 46, pstBox->right - 18, pstBox->top + 92);
  af_gfx_draw_text_dip(pstC, AF_F_TITLE, AF_RGB_INK, &stT, acTitle,
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  af_gfx_draw_text_dip(pstC, AF_F_BODY, AF_RGB_SUB, &stD,
                       pstSt->bZh ? "这台 iPad 下次连接需重新输入配对码，如正在投屏会先断开。"
                                  : "This iPad will need a new pairing code to reconnect.",
                       DT_CENTER | DT_WORDBREAK);
  af_gfx_fill_round(pstC, af_gfx_pxf(pstC, (float)pstYes->left),
                    af_gfx_pxf(pstC, (float)pstYes->top),
                    af_gfx_pxf(pstC, (float)(pstYes->right - pstYes->left)),
                    af_gfx_pxf(pstC, (float)(pstYes->bottom - pstYes->top)), af_gfx_pxf(pstC, 9.0f),
                    AF_C_RED, AF_C_RED, 1.8f);
  af_gfx_draw_text_dip(pstC, AF_F_BTN, AF_RGB_WHITE, pstYes, pstSt->bZh ? "取消配对" : "Unpair",
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  af_gfx_draw_button(pstC, &pstC->pstLay->stModalNoRc, pstSt->bZh ? "取消" : "Cancel", DM_FALSE,
                     af__is_hit_state(pstC, AF_HIT_MODAL_NO, 0, DM_FALSE),
                     af__is_hit_state(pstC, AF_HIT_MODAL_NO, 0, DM_TRUE));
  pstC->i32ScrollDip = iSavedScroll;
}

void af_win_draw_render(dm_in HDC hDc, dm_in int iPxW, dm_in int iPxH, dm_in UINT uDpi,
                        dm_in const af_win_ui_state_st *pstSt,
                        dm_in const af_win_ui_layout_st *pstLay)
{
  af_win_draw_ctx_st stC;
  RECT stBg = {0, 0, iPxW, iPxH};

  if ((NULL == hDc) || (iPxW <= 0) || (iPxH <= 0) || (NULL == pstSt) || (NULL == pstLay))
  {
    return;
  }
  memset(&stC, 0, sizeof(stC));
  stC.hDc = hDc;
  stC.uDpi = (uDpi > 0u) ? uDpi : 96u;
  stC.iPxW = iPxW;
  stC.iPxH = iPxH;
  stC.i32ScrollDip = pstSt->i32ScrollDip;
  stC.pstSt = pstSt;
  stC.pstLay = pstLay;

  (void)FillRect(hDc, &stBg, (HBRUSH)GetStockObject(WHITE_BRUSH));
  af_gfx_fonts_create(&stC);
  af__draw_hero(&stC);
  af__draw_error(&stC);
  af__draw_pair_card(&stC);
  af__draw_dev_card(&stC);
  af__draw_sys_card(&stC);
  af__draw_footer(&stC);
  af__draw_modal(&stC);
  af_gfx_close(&stC);
  af_gfx_fonts_destroy(&stC);
}
