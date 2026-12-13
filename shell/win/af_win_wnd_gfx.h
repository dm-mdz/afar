/**
 ******************************************************************************
 * @file    af_win_wnd_gfx.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   AF-031 Windows GDI+ 抗锯齿矢量原语、配色表与 ClearType 文本绘制内部契约。
 ******************************************************************************
 */
#ifndef AF_WIN_WND_GFX_H
#define AF_WIN_WND_GFX_H

#include "af_win_wnd_ui.h"

/* 色彩表（严格对齐 AF-031 原型：纯白底 + 墨黑描边 + 主题黄点缀） */
#define AF_C_WHITE     0xFFFFFFFFu
#define AF_C_HDR_BG    0xFFFCFCFBu
#define AF_C_INK       0xFF111111u
#define AF_C_SUB       0xFF6B6B6Bu
#define AF_C_LINE      0xFFE2E2DCu
#define AF_C_FILL      0xFFF4F4F1u
#define AF_C_OFF_CODE  0xFFC4C4BEu
#define AF_C_YELLOW    0xFFFFE45Cu
#define AF_C_YELLOW_HV 0xFFFFDC33u
#define AF_C_GREEN     0xFF15803Du
#define AF_C_GREEN_BG  0xFFECFDF3u
#define AF_C_GREEN_BD  0xFFBBF7D0u
#define AF_C_AMBER     0xFFB45309u
#define AF_C_AMBER_BG  0xFFFFFBEBu
#define AF_C_AMBER_BD  0xFFFDE68Au
#define AF_C_RED       0xFFD6331Cu
#define AF_C_RED_BG    0xFFFEF2F2u
#define AF_C_DIM       0x48111111u

#define AF_RGB_INK     RGB(17, 17, 17)
#define AF_RGB_SUB     RGB(107, 107, 107)
#define AF_RGB_OFF     RGB(196, 196, 190)
#define AF_RGB_WHITE   RGB(255, 255, 255)
#define AF_RGB_GREEN   RGB(21, 128, 61)
#define AF_RGB_AMBER   RGB(180, 83, 9)
#define AF_RGB_RED     RGB(214, 51, 28)

#define AF_F_HERO      0
#define AF_F_CODE      1
#define AF_F_MONO      2
#define AF_F_HDR       3
#define AF_F_TITLE     4
#define AF_F_BODY      5
#define AF_F_BTN       6
#define AF_F_LINK      7
#define AF_F_BADGE     8
#define AF_F_COUNT     9

typedef struct af_win_draw_ctx
{
  HDC hDc;
  void *pGfx;
  UINT uDpi;
  int iPxW;
  int iPxH;
  int32 i32ScrollDip;
  HFONT ahFonts[AF_F_COUNT];
  const af_win_ui_state_st *pstSt;
  const af_win_ui_layout_st *pstLay;
} af_win_draw_ctx_st;

float af_gfx_pxf(const af_win_draw_ctx_st *pstC, float fDip);
int af_gfx_pxi(const af_win_draw_ctx_st *pstC, int32 i32Dip);
void af_gfx_open(af_win_draw_ctx_st *pstC);
void af_gfx_close(af_win_draw_ctx_st *pstC);
void af_gfx_fonts_create(af_win_draw_ctx_st *pstC);
void af_gfx_fonts_destroy(af_win_draw_ctx_st *pstC);
void af_gfx_fill_rect_px(af_win_draw_ctx_st *pstC, float fX, float fY, float fW, float fH,
                         UINT32 u32Argb);
void af_gfx_fill_ellipse_dip(af_win_draw_ctx_st *pstC, float fX, float fY, float fD,
                             UINT32 u32Argb);
void af_gfx_fill_round(af_win_draw_ctx_st *pstC, float fX, float fY, float fW, float fH,
                       float fR, UINT32 u32Fill, UINT32 u32Stroke, float fStrokeDip);
void af_gfx_draw_line_dip(af_win_draw_ctx_st *pstC, float fX1, float fY1, float fX2, float fY2,
                          UINT32 u32Argb, float fWidthDip);
void af_gfx_draw_chevron_dip(af_win_draw_ctx_st *pstC, float fCx, float fCy, UINT32 u32Argb);
int af_gfx_measure_text_w(af_win_draw_ctx_st *pstC, int iFont, const char *pcText);
void af_gfx_draw_text_dip(af_win_draw_ctx_st *pstC, int iFont, COLORREF uClr,
                          const RECT *pstDip, const char *pcText, UINT uFlags);
void af_gfx_draw_card_shell(af_win_draw_ctx_st *pstC, const RECT *pstDip, const char *pcTitle,
                            const char *pcMeta);
void af_gfx_draw_mark(af_win_draw_ctx_st *pstC, int32 iDipX, int32 iDipY, bool_t bOk);
int32 af_gfx_draw_pill(af_win_draw_ctx_st *pstC, int32 iDipX, int32 iDipY, int32 iDipH,
                       int32 iMaxW, UINT32 u32Bg, UINT32 u32Bd, COLORREF uTxt, bool_t bDot,
                       bool_t bRightAlign, const char *pcText);
void af_gfx_draw_button(af_win_draw_ctx_st *pstC, const RECT *pstDip, const char *pcText,
                        bool_t bPrimary, bool_t bHover, bool_t bPress);

#endif /* AF_WIN_WND_GFX_H */
