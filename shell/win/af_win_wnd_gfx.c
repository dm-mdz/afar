/**
 ******************************************************************************
 * @file    af_win_wnd_gfx.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-031 Windows GDI+ 抗锯齿矢量原语、字体管理、通用控件绘制与离屏 BMP 导出。
 ******************************************************************************
 */

#include <dm/link.h>
#include <dm/module.h>
#include "af_win_wnd_gfx.h"

#include <string.h>

typedef struct af__gdip_startup_in
{
  UINT32 u32Version;
  void *pvDebugEventCb;
  BOOL bSuppressBgThread;
  BOOL bSuppressExtCodecs;
} af__gdip_startup_in_st;

typedef struct af__gp_ptf
{
  float X;
  float Y;
} af__gp_ptf_st;

extern int __stdcall GdiplusStartup(ULONG_PTR *puTok, const af__gdip_startup_in_st *pstIn,
                                    void *pvOut);
extern void __stdcall GdiplusShutdown(ULONG_PTR uTok);
extern int __stdcall GdipCreateFromHDC(HDC hDc, void **ppGfx);
extern int __stdcall GdipDeleteGraphics(void *pGfx);
extern int __stdcall GdipSetSmoothingMode(void *pGfx, int iMode);
extern int __stdcall GdipSetPixelOffsetMode(void *pGfx, int iMode);
extern int __stdcall GdipCreateSolidFill(UINT32 u32Argb, void **ppBrush);
extern int __stdcall GdipDeleteBrush(void *pBrush);
extern int __stdcall GdipCreatePen1(UINT32 u32Argb, float fWidth, int iUnit, void **ppPen);
extern int __stdcall GdipDeletePen(void *pPen);
extern int __stdcall GdipSetPenStartCap(void *pPen, int iCap);
extern int __stdcall GdipSetPenEndCap(void *pPen, int iCap);
extern int __stdcall GdipSetPenLineJoin(void *pPen, int iJoin);
extern int __stdcall GdipCreatePath(int iFillMode, void **ppPath);
extern int __stdcall GdipDeletePath(void *pPath);
extern int __stdcall GdipAddPathArc(void *pPath, float fX, float fY, float fW, float fH,
                                    float fStart, float fSweep);
extern int __stdcall GdipClosePathFigure(void *pPath);
extern int __stdcall GdipFillPath(void *pGfx, void *pBrush, void *pPath);
extern int __stdcall GdipDrawPath(void *pGfx, void *pPen, void *pPath);
extern int __stdcall GdipFillEllipse(void *pGfx, void *pBrush, float fX, float fY, float fW,
                                     float fH);
extern int __stdcall GdipDrawEllipse(void *pGfx, void *pPen, float fX, float fY, float fW,
                                     float fH);
extern int __stdcall GdipDrawLine(void *pGfx, void *pPen, float fX1, float fY1, float fX2,
                                  float fY2);
extern int __stdcall GdipDrawLines(void *pGfx, void *pPen, const af__gp_ptf_st *pstPts, int iCnt);
extern int __stdcall GdipFillRectangle(void *pGfx, void *pBrush, float fX, float fY, float fW,
                                       float fH);
extern int __stdcall GdipSetClipPath(void *pGfx, void *pPath, int iCombine);
extern int __stdcall GdipResetClip(void *pGfx);

static ULONG_PTR g_uGdipToken = 0u;
static uint32 g_u32GdipRefs = 0u;

bool_t af_win_draw_startup(void)
{
  af__gdip_startup_in_st stIn;

  if (g_u32GdipRefs > 0u)
  {
    g_u32GdipRefs++;
    return DM_TRUE;
  }
  memset(&stIn, 0, sizeof(stIn));
  stIn.u32Version = 1u;
  if (0 == GdiplusStartup(&g_uGdipToken, &stIn, NULL))
  {
    g_u32GdipRefs = 1u;
    return DM_TRUE;
  }
  return DM_FALSE;
}

void af_win_draw_shutdown(void)
{
  if (g_u32GdipRefs > 0u)
  {
    g_u32GdipRefs--;
    if ((0u == g_u32GdipRefs) && (0u != g_uGdipToken))
    {
      GdiplusShutdown(g_uGdipToken);
      g_uGdipToken = 0u;
    }
  }
}

/* ============================ DPI 换算、GDI+ 矢量与字体 ============================ */

float af_gfx_pxf(const af_win_draw_ctx_st *pstC, float fDip)
{
  return (fDip * (float)pstC->uDpi) / 96.0f;
}

int af_gfx_pxi(const af_win_draw_ctx_st *pstC, int32 i32Dip)
{
  return MulDiv((int)i32Dip, (int)pstC->uDpi, 96);
}

static void af__u8_to_w(const char *pcUtf8, wchar_t *pwcOut, size_t uCap)
{
  if ((NULL == pwcOut) || (0u == uCap))
  {
    return;
  }
  pwcOut[0] = L'\0';
  if ((NULL == pcUtf8) || ('\0' == pcUtf8[0]))
  {
    return;
  }
  if (MultiByteToWideChar(CP_UTF8, 0u, pcUtf8, -1, pwcOut, (int)uCap) <= 0)
  {
    pwcOut[uCap - 1u] = L'\0';
  }
}

void af_gfx_open(af_win_draw_ctx_st *pstC)
{
  if (NULL != pstC->pGfx)
  {
    return;
  }
  if ((0 == GdipCreateFromHDC(pstC->hDc, &pstC->pGfx)) && (NULL != pstC->pGfx))
  {
    (void)GdipSetSmoothingMode(pstC->pGfx, 4);
    (void)GdipSetPixelOffsetMode(pstC->pGfx, 2);
  }
}

void af_gfx_close(af_win_draw_ctx_st *pstC)
{
  if (NULL != pstC->pGfx)
  {
    (void)GdipDeleteGraphics(pstC->pGfx);
    pstC->pGfx = NULL;
  }
}

static HFONT af__mk_font(UINT uDpi, int iDipH, int iWeight, BOOL bUnder, const wchar_t *pwcFace)
{
  return CreateFontW(-MulDiv(iDipH, (int)uDpi, 96), 0, 0, 0, iWeight, FALSE, bUnder, FALSE,
                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                     DEFAULT_PITCH, pwcFace);
}

void af_gfx_fonts_create(af_win_draw_ctx_st *pstC)
{
  pstC->ahFonts[AF_F_HERO] = af__mk_font(pstC->uDpi, 20, FW_BOLD, FALSE, L"Microsoft YaHei UI");
  pstC->ahFonts[AF_F_CODE] = af__mk_font(pstC->uDpi, 34, FW_BOLD, FALSE, L"Consolas");
  pstC->ahFonts[AF_F_MONO] = af__mk_font(pstC->uDpi, 12, FW_NORMAL, FALSE, L"Consolas");
  pstC->ahFonts[AF_F_HDR] = af__mk_font(pstC->uDpi, 13, FW_BOLD, FALSE, L"Microsoft YaHei UI");
  pstC->ahFonts[AF_F_TITLE] = af__mk_font(pstC->uDpi, 14, FW_BOLD, FALSE, L"Microsoft YaHei UI");
  pstC->ahFonts[AF_F_BODY] = af__mk_font(pstC->uDpi, 12, FW_NORMAL, FALSE, L"Microsoft YaHei UI");
  pstC->ahFonts[AF_F_BTN] = af__mk_font(pstC->uDpi, 13, FW_BOLD, FALSE, L"Microsoft YaHei UI");
  pstC->ahFonts[AF_F_LINK] = af__mk_font(pstC->uDpi, 12, FW_BOLD, TRUE, L"Microsoft YaHei UI");
  pstC->ahFonts[AF_F_BADGE] = af__mk_font(pstC->uDpi, 11, FW_BOLD, FALSE, L"Microsoft YaHei UI");
}

void af_gfx_fonts_destroy(af_win_draw_ctx_st *pstC)
{
  int i = 0;

  for (i = 0; i < AF_F_COUNT; i++)
  {
    if (NULL != pstC->ahFonts[i])
    {
      (void)DeleteObject(pstC->ahFonts[i]);
      pstC->ahFonts[i] = NULL;
    }
  }
}

static void *af__make_round_path(float fX, float fY, float fW, float fH, float fR)
{
  void *pPath = NULL;
  float fD = fR * 2.0f;

  if (fD > fW) { fD = fW; }
  if (fD > fH) { fD = fH; }
  if (fD < 1.0f) { fD = 1.0f; }
  if ((0 != GdipCreatePath(0, &pPath)) || (NULL == pPath))
  {
    return NULL;
  }
  (void)GdipAddPathArc(pPath, fX, fY, fD, fD, 180.0f, 90.0f);
  (void)GdipAddPathArc(pPath, fX + fW - fD, fY, fD, fD, 270.0f, 90.0f);
  (void)GdipAddPathArc(pPath, fX + fW - fD, fY + fH - fD, fD, fD, 0.0f, 90.0f);
  (void)GdipAddPathArc(pPath, fX, fY + fH - fD, fD, fD, 90.0f, 90.0f);
  (void)GdipClosePathFigure(pPath);
  return pPath;
}

void af_gfx_fill_rect_px(af_win_draw_ctx_st *pstC, float fX, float fY, float fW, float fH,
                         UINT32 u32Argb)
{
  void *pBr = NULL;

  af_gfx_open(pstC);
  if ((NULL != pstC->pGfx) && (0 == GdipCreateSolidFill(u32Argb, &pBr)) && (NULL != pBr))
  {
    (void)GdipFillRectangle(pstC->pGfx, pBr, fX, fY, fW, fH);
    (void)GdipDeleteBrush(pBr);
  }
}

void af_gfx_fill_ellipse_dip(af_win_draw_ctx_st *pstC, float fX, float fY, float fD,
                             UINT32 u32Argb)
{
  void *pBr = NULL;

  af_gfx_open(pstC);
  if ((NULL != pstC->pGfx) && (0 == GdipCreateSolidFill(u32Argb, &pBr)) && (NULL != pBr))
  {
    float fDp = af_gfx_pxf(pstC, fD);
    (void)GdipFillEllipse(pstC->pGfx, pBr, af_gfx_pxf(pstC, fX), af_gfx_pxf(pstC, fY), fDp, fDp);
    (void)GdipDeleteBrush(pBr);
  }
}

void af_gfx_fill_round(af_win_draw_ctx_st *pstC, float fX, float fY, float fW, float fH,
                       float fR, UINT32 u32Fill, UINT32 u32Stroke, float fStrokeDip)
{
  void *pPath = NULL;

  af_gfx_open(pstC);
  if (NULL == pstC->pGfx) { return; }
  pPath = af__make_round_path(fX, fY, fW, fH, fR);
  if (NULL == pPath) { return; }
  if (0u != u32Fill)
  {
    void *pBr = NULL;
    if ((0 == GdipCreateSolidFill(u32Fill, &pBr)) && (NULL != pBr))
    {
      (void)GdipFillPath(pstC->pGfx, pBr, pPath);
      (void)GdipDeleteBrush(pBr);
    }
  }
  if ((0u != u32Stroke) && (fStrokeDip > 0.0f))
  {
    void *pPen = NULL;
    float fSw = af_gfx_pxf(pstC, fStrokeDip);
    if (fSw < 1.0f) { fSw = 1.0f; }
    if ((0 == GdipCreatePen1(u32Stroke, fSw, 2, &pPen)) && (NULL != pPen))
    {
      (void)GdipDrawPath(pstC->pGfx, pPen, pPath);
      (void)GdipDeletePen(pPen);
    }
  }
  (void)GdipDeletePath(pPath);
}

void af_gfx_draw_line_dip(af_win_draw_ctx_st *pstC, float fX1, float fY1, float fX2, float fY2,
                          UINT32 u32Argb, float fWidthDip)
{
  void *pPen = NULL;
  float fW = af_gfx_pxf(pstC, fWidthDip);

  af_gfx_open(pstC);
  if (NULL == pstC->pGfx) { return; }
  if (fW < 1.0f) { fW = 1.0f; }
  if ((0 == GdipCreatePen1(u32Argb, fW, 2, &pPen)) && (NULL != pPen))
  {
    (void)GdipDrawLine(pstC->pGfx, pPen, af_gfx_pxf(pstC, fX1), af_gfx_pxf(pstC, fY1),
                       af_gfx_pxf(pstC, fX2), af_gfx_pxf(pstC, fY2));
    (void)GdipDeletePen(pPen);
  }
}

void af_gfx_draw_chevron_dip(af_win_draw_ctx_st *pstC, float fCx, float fCy, UINT32 u32Argb)
{
  af__gp_ptf_st astPts[3];
  void *pPen = NULL;

  af_gfx_open(pstC);
  if (NULL == pstC->pGfx) { return; }
  astPts[0].X = af_gfx_pxf(pstC, fCx - 4.0f);
  astPts[0].Y = af_gfx_pxf(pstC, fCy - 2.0f);
  astPts[1].X = af_gfx_pxf(pstC, fCx);
  astPts[1].Y = af_gfx_pxf(pstC, fCy + 2.0f);
  astPts[2].X = af_gfx_pxf(pstC, fCx + 4.0f);
  astPts[2].Y = af_gfx_pxf(pstC, fCy - 2.0f);
  if ((0 == GdipCreatePen1(u32Argb, af_gfx_pxf(pstC, 1.8f), 2, &pPen)) && (NULL != pPen))
  {
    (void)GdipSetPenStartCap(pPen, 2);
    (void)GdipSetPenEndCap(pPen, 2);
    (void)GdipSetPenLineJoin(pPen, 2);
    (void)GdipDrawLines(pstC->pGfx, pPen, astPts, 3);
    (void)GdipDeletePen(pPen);
  }
}

/* ============================ 文本测量、卡片壳、徽章与按钮 ============================ */

int af_gfx_measure_text_w(af_win_draw_ctx_st *pstC, int iFont, const char *pcText)
{
  wchar_t awc[256];
  RECT stRc = {0, 0, 0, 0};
  HGDIOBJ hOld = NULL;

  af_gfx_close(pstC);
  af__u8_to_w(pcText, awc, 256u);
  hOld = SelectObject(pstC->hDc, pstC->ahFonts[iFont]);
  (void)DrawTextW(pstC->hDc, awc, -1, &stRc, DT_SINGLELINE | DT_CALCRECT | DT_NOPREFIX);
  if (NULL != hOld) { (void)SelectObject(pstC->hDc, hOld); }
  return stRc.right - stRc.left;
}

void af_gfx_draw_text_dip(af_win_draw_ctx_st *pstC, int iFont, COLORREF uClr,
                          const RECT *pstDip, const char *pcText, UINT uFlags)
{
  wchar_t awc[256];
  RECT stPx;
  HGDIOBJ hOld = NULL;

  if ((NULL == pcText) || ('\0' == pcText[0])) { return; }
  af_gfx_close(pstC);
  af__u8_to_w(pcText, awc, 256u);
  stPx.left = af_gfx_pxi(pstC, pstDip->left);
  stPx.top = af_gfx_pxi(pstC, pstDip->top - pstC->i32ScrollDip);
  stPx.right = af_gfx_pxi(pstC, pstDip->right);
  stPx.bottom = af_gfx_pxi(pstC, pstDip->bottom - pstC->i32ScrollDip);
  (void)SetBkMode(pstC->hDc, TRANSPARENT);
  (void)SetTextColor(pstC->hDc, uClr);
  hOld = SelectObject(pstC->hDc, pstC->ahFonts[iFont]);
  (void)DrawTextW(pstC->hDc, awc, -1, &stPx, uFlags | DT_NOPREFIX);
  if (NULL != hOld) { (void)SelectObject(pstC->hDc, hOld); }
}

void af_gfx_draw_card_shell(af_win_draw_ctx_st *pstC, const RECT *pstDip, const char *pcTitle,
                            const char *pcMeta)
{
  float fX = af_gfx_pxf(pstC, (float)pstDip->left);
  float fY = af_gfx_pxf(pstC, (float)(pstDip->top - pstC->i32ScrollDip));
  float fW = af_gfx_pxf(pstC, (float)(pstDip->right - pstDip->left));
  float fH = af_gfx_pxf(pstC, (float)(pstDip->bottom - pstDip->top));
  float fR = af_gfx_pxf(pstC, 12.0f);
  void *pClip = NULL;
  void *pBr = NULL;
  RECT stT;
  RECT stM;

  af_gfx_fill_round(pstC, fX, fY, fW, fH, fR, AF_C_WHITE, 0u, 0.0f);
  pClip = af__make_round_path(fX, fY, fW, fH, fR);
  if ((NULL != pClip) && (NULL != pstC->pGfx))
  {
    (void)GdipSetClipPath(pstC->pGfx, pClip, 0);
    if ((0 == GdipCreateSolidFill(AF_C_HDR_BG, &pBr)) && (NULL != pBr))
    {
      (void)GdipFillRectangle(pstC->pGfx, pBr, fX, fY, fW, af_gfx_pxf(pstC, 34.0f));
      (void)GdipDeleteBrush(pBr);
    }
    (void)GdipResetClip(pstC->pGfx);
    (void)GdipDeletePath(pClip);
  }
  af_gfx_draw_line_dip(pstC, (float)pstDip->left + 1.0f,
                       (float)(pstDip->top + 34 - pstC->i32ScrollDip), (float)pstDip->right - 1.0f,
                       (float)(pstDip->top + 34 - pstC->i32ScrollDip), AF_C_LINE, 1.0f);
  af_gfx_fill_round(pstC, fX, fY, fW, fH, fR, 0u, AF_C_INK, 2.0f);
  SetRect(&stT, pstDip->left + 14, pstDip->top, pstDip->right - 140, pstDip->top + 34);
  SetRect(&stM, pstDip->right - 160, pstDip->top, pstDip->right - 14, pstDip->top + 34);
  af_gfx_draw_text_dip(pstC, AF_F_HDR, AF_RGB_INK, &stT, pcTitle,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE);
  af_gfx_draw_text_dip(pstC, AF_F_BODY, AF_RGB_SUB, &stM, pcMeta,
                       DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

void af_gfx_draw_mark(af_win_draw_ctx_st *pstC, int32 iDipX, int32 iDipY, bool_t bOk)
{
  float fX = af_gfx_pxf(pstC, (float)iDipX);
  float fY = af_gfx_pxf(pstC, (float)(iDipY - pstC->i32ScrollDip));
  float fD = af_gfx_pxf(pstC, 20.0f);
  void *pBr = NULL;
  void *pPen = NULL;

  af_gfx_open(pstC);
  if (NULL == pstC->pGfx) { return; }
  if (bOk)
  {
    af__gp_ptf_st astChk[3] = {
        {fX + (fD * 0.27f), fY + (fD * 0.52f)},
        {fX + (fD * 0.44f), fY + (fD * 0.69f)},
        {fX + (fD * 0.74f), fY + (fD * 0.34f)},
    };
    if ((0 == GdipCreateSolidFill(AF_C_INK, &pBr)) && (NULL != pBr))
    {
      (void)GdipFillEllipse(pstC->pGfx, pBr, fX, fY, fD, fD);
      (void)GdipDeleteBrush(pBr);
    }
    if ((0 == GdipCreatePen1(AF_C_WHITE, af_gfx_pxf(pstC, 2.0f), 2, &pPen)) && (NULL != pPen))
    {
      (void)GdipSetPenStartCap(pPen, 2);
      (void)GdipSetPenEndCap(pPen, 2);
      (void)GdipSetPenLineJoin(pPen, 2);
      (void)GdipDrawLines(pstC->pGfx, pPen, astChk, 3);
      (void)GdipDeletePen(pPen);
    }
    return;
  }
  {
    RECT stEx;
    if ((0 == GdipCreateSolidFill(AF_C_AMBER_BG, &pBr)) && (NULL != pBr))
    {
      (void)GdipFillEllipse(pstC->pGfx, pBr, fX, fY, fD, fD);
      (void)GdipDeleteBrush(pBr);
    }
    if ((0 == GdipCreatePen1(AF_C_AMBER, af_gfx_pxf(pstC, 1.8f), 2, &pPen)) && (NULL != pPen))
    {
      (void)GdipDrawEllipse(pstC->pGfx, pPen, fX, fY, fD, fD);
      (void)GdipDeletePen(pPen);
    }
    SetRect(&stEx, iDipX, iDipY, iDipX + 20, iDipY + 20);
    af_gfx_draw_text_dip(pstC, AF_F_BADGE, AF_RGB_AMBER, &stEx, "!",
                         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  }
}

int32 af_gfx_draw_pill(af_win_draw_ctx_st *pstC, int32 iDipX, int32 iDipY, int32 iDipH,
                       int32 iMaxW, UINT32 u32Bg, UINT32 u32Bd, COLORREF uTxt, bool_t bDot,
                       bool_t bRightAlign, const char *pcText)
{
  int iTxtPx = af_gfx_measure_text_w(pstC, AF_F_BADGE, pcText);
  int32 iTxtDip = MulDiv(iTxtPx, 96, (int)pstC->uDpi) + 2;
  int32 iPad = bDot ? 10 : 8;
  int32 iDotSpace = bDot ? 13 : 0;
  int32 iW = (2 * iPad) + iDotSpace + iTxtDip;
  int32 iL = iDipX;
  RECT stTxt;

  if (iW > iMaxW) { iW = iMaxW; }
  if (bRightAlign) { iL = iDipX - iW; }
  af_gfx_fill_round(pstC, af_gfx_pxf(pstC, (float)iL),
                    af_gfx_pxf(pstC, (float)(iDipY - pstC->i32ScrollDip)),
                    af_gfx_pxf(pstC, (float)iW), af_gfx_pxf(pstC, (float)iDipH),
                    af_gfx_pxf(pstC, (float)iDipH * 0.5f), u32Bg, u32Bd, bDot ? 1.8f : 1.4f);
  if (bDot)
  {
    UINT32 uDot = 0xFF000000u | ((UINT32)GetRValue(uTxt) << 16) |
                  ((UINT32)GetGValue(uTxt) << 8) | (UINT32)GetBValue(uTxt);
    af_gfx_fill_ellipse_dip(pstC, (float)(iL + 9),
                            (float)(iDipY - pstC->i32ScrollDip) + (((float)iDipH - 7.0f) * 0.5f),
                            7.0f, uDot);
  }
  SetRect(&stTxt, iL + iPad + iDotSpace, iDipY, iL + iW - iPad + 2, iDipY + iDipH);
  af_gfx_draw_text_dip(pstC, AF_F_BADGE, uTxt, &stTxt, pcText,
                       DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
  return iW;
}

void af_gfx_draw_button(af_win_draw_ctx_st *pstC, const RECT *pstDip, const char *pcText,
                        bool_t bPrimary, bool_t bHover, bool_t bPress)
{
  int32 iOff = (bPrimary && bPress) ? 2 : 0;
  float fX = af_gfx_pxf(pstC, (float)(pstDip->left + iOff));
  float fY = af_gfx_pxf(pstC, (float)(pstDip->top - pstC->i32ScrollDip + iOff));
  float fW = af_gfx_pxf(pstC, (float)(pstDip->right - pstDip->left));
  float fH = af_gfx_pxf(pstC, (float)(pstDip->bottom - pstDip->top));
  float fR = af_gfx_pxf(pstC, bPrimary ? 10.0f : 9.0f);
  UINT32 uBg = bPrimary ? (bHover ? AF_C_YELLOW_HV : AF_C_YELLOW)
                        : (bHover ? AF_C_FILL : AF_C_WHITE);
  RECT stTxt;

  if (bPrimary && (!bPress))
  {
    af_gfx_fill_round(pstC, fX + af_gfx_pxf(pstC, 2.0f), fY + af_gfx_pxf(pstC, 3.0f), fW, fH, fR,
                      AF_C_INK, 0u, 0.0f);
  }
  af_gfx_fill_round(pstC, fX, fY, fW, fH, fR, uBg, AF_C_INK, bPrimary ? 2.0f : 1.8f);
  SetRect(&stTxt, pstDip->left + iOff, pstDip->top + iOff, pstDip->right + iOff,
          pstDip->bottom + iOff);
  af_gfx_draw_text_dip(pstC, bPrimary ? AF_F_BTN : AF_F_BODY, AF_RGB_INK, &stTxt, pcText,
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

bool_t af_win_draw_save_bmp(dm_in const af_win_ui_state_st *pstSt, dm_in UINT uDpi,
                            dm_in const wchar_t *pwcPath)
{
  af_win_ui_layout_st stLay;
  UINT uEffDpi = (uDpi > 0u) ? uDpi : 96u;
  int iW = 0;
  int iH = 0;
  BITMAPINFO stBi;
  void *pvBits = NULL;
  HDC hMemDc = NULL;
  HBITMAP hBmp = NULL;
  HGDIOBJ hOld = NULL;
  HANDLE hFile = INVALID_HANDLE_VALUE;
  bool_t bOk = DM_FALSE;

  if ((NULL == pstSt) || (NULL == pwcPath) || (!af_win_draw_startup()))
  {
    return DM_FALSE;
  }
  af_win_ui_compute_layout(pstSt, AF_WIN_UI_CLIENT_W, 0, &stLay);
  iW = MulDiv(stLay.i32ClientW, (int)uEffDpi, 96);
  iH = MulDiv(stLay.i32ContentH, (int)uEffDpi, 96);
  memset(&stBi, 0, sizeof(stBi));
  stBi.bmiHeader.biSize = (DWORD)sizeof(BITMAPINFOHEADER);
  stBi.bmiHeader.biWidth = iW;
  stBi.bmiHeader.biHeight = -iH;
  stBi.bmiHeader.biPlanes = 1u;
  stBi.bmiHeader.biBitCount = 32u;
  stBi.bmiHeader.biCompression = BI_RGB;

  hMemDc = CreateCompatibleDC(NULL);
  hBmp = (NULL != hMemDc) ? CreateDIBSection(hMemDc, &stBi, DIB_RGB_COLORS, &pvBits, NULL, 0u)
                          : NULL;
  if ((NULL != hBmp) && (NULL != pvBits))
  {
    hOld = SelectObject(hMemDc, hBmp);
    af_win_draw_render(hMemDc, iW, iH, uEffDpi, pstSt, &stLay);
    GdiFlush();
    hFile = CreateFileW(pwcPath, GENERIC_WRITE, 0u, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (INVALID_HANDLE_VALUE != hFile)
    {
      DWORD dwImg = (DWORD)(iW * iH * 4);
      DWORD dwWr = 0u;
      BITMAPFILEHEADER stFh;
      memset(&stFh, 0, sizeof(stFh));
      stFh.bfType = 0x4D42u;
      stFh.bfOffBits = (DWORD)(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER));
      stFh.bfSize = stFh.bfOffBits + dwImg;
      if (WriteFile(hFile, &stFh, (DWORD)sizeof(stFh), &dwWr, NULL) &&
          WriteFile(hFile, &stBi.bmiHeader, (DWORD)sizeof(BITMAPINFOHEADER), &dwWr, NULL) &&
          WriteFile(hFile, pvBits, dwImg, &dwWr, NULL))
      {
        bOk = DM_TRUE;
      }
      (void)CloseHandle(hFile);
    }
    if (NULL != hOld) { (void)SelectObject(hMemDc, hOld); }
  }
  if (NULL != hBmp) { (void)DeleteObject(hBmp); }
  if (NULL != hMemDc) { (void)DeleteDC(hMemDc); }
  af_win_draw_shutdown();
  return bOk;
}
