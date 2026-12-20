/**
 * @file    af_vw_lin_gfx.c
 * @brief   Linux 串流窗 GtkOverlay 生命周期、GLES2 双平面 NV12 VBO 渲染与 HUD 透明穿透。
 *          SPDX-License-Identifier: Apache-2.0
 */
#define DM_LOG_MOD "vw_lin_gfx"

#include "af_vw_lin_internal.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct af__gl_sym_ent { size_t uOff; const char *pcName; } af__gl_sym_ent_st;

typedef struct af__gl_api {
  PFNEGLDESTROYIMAGEKHRPROC pfEglDestroyImage;
  void (*pfGenTextures)(GLsizei, GLuint *); void (*pfDeleteTextures)(GLsizei, const GLuint *);
  void (*pfBindTexture)(GLenum, GLuint); void (*pfTexParameteri)(GLenum, GLenum, GLint);
  void (*pfTexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
  void (*pfPixelStorei)(GLenum, GLint); void (*pfGenBuffers)(GLsizei, GLuint *);
  void (*pfDeleteBuffers)(GLsizei, const GLuint *); void (*pfBindBuffer)(GLenum, GLuint);
  void (*pfBufferData)(GLenum, GLsizeiptr, const void *, GLenum);
  void (*pfEnableVertexAttribArray)(GLuint); void (*pfDisableVertexAttribArray)(GLuint);
  void (*pfVertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
  GLint (*pfGetAttribLocation)(GLuint, const GLchar *); void (*pfClearColor)(GLclampf, GLclampf, GLclampf, GLclampf);
  void (*pfClear)(GLbitfield); void (*pfViewport)(GLint, GLint, GLsizei, GLsizei);
  GLuint (*pfCreateShader)(GLenum); void (*pfShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *);
  void (*pfCompileShader)(GLuint); GLuint (*pfCreateProgram)(void);
  void (*pfAttachShader)(GLuint, GLuint); void (*pfLinkProgram)(GLuint);
  void (*pfUseProgram)(GLuint); void (*pfDeleteShader)(GLuint); void (*pfDeleteProgram)(GLuint);
  GLint (*pfGetUniformLocation)(GLuint, const GLchar *); void (*pfUniform1i)(GLint, GLint);
  void (*pfActiveTexture)(GLenum); void (*pfDrawArrays)(GLenum, GLint, GLsizei);
  bool_t bLoaded;
} af__gl_api_st;

typedef struct af__lin_gfx_open_req {
  uint64 u64Gen; char acTitle[96]; uint16 u16W; uint16 u16H; bool_t bChroma444;
} af__lin_gfx_open_req_st;

typedef struct af__lin_hit_req {
  af_vw_hit_rect_st astRects[AF_VW_LIN_HIT_MAX]; uint32 u32Cnt;
} af__lin_hit_req_st;

typedef struct af__lin_gfx_view {
  pthread_mutex_t stPlaneMtx;
  bool_t bPlaneMtxInit;
  uint8 *pu8PlaneY;
  uint8 *pu8PlaneUV;
  uint16 u16PlaneW;
  uint16 u16PlaneH;
  uint16 u16VidW;
  uint16 u16VidH;
  bool_t bFrameReady;
  bool_t bFrameDirty;
  af_vw_lin_rect_f_st stContentRect;
  bool_t bHasContentRect;
  _Atomic bool_t bRenderQueued;
  _Atomic bool_t bCursorKnown;
  _Atomic bool_t bRemoteCursorBaked;
  _Atomic bool_t bCursorQueued;

  /* 以下 GLES 资源仅由 GTK 主线程访问 */
  EGLImageKHR pEglImg;
  GLuint uTexY;
  GLuint uTexUV;
  GLuint uVbo;
  GLuint uProg;
  GLint iLocPos;
  GLint iLocUv;
  GLint iLocY;
  GLint iLocUV;
  af__gl_api_st stGl;
} af__lin_gfx_view_st;

static af__lin_gfx_view_st g_stGfx;

static const char *const k_pcGlesVs =
    "#version 100\nattribute vec2 aPos;\nattribute vec2 aUv;\nvarying vec2 vUv;\n"
    "void main(){vUv=aUv;gl_Position=vec4(aPos,0.0,1.0);}\n";

static const char *const k_pcGlesFs =
    "#version 100\nprecision mediump float;\nvarying vec2 vUv;\n"
    "uniform sampler2D uTexY;\nuniform sampler2D uTexUV;\n"
    "void main(){\n"
    "  float y=(texture2D(uTexY,vUv).r-0.062745)*1.164384;\n"
    "  vec2 uv=texture2D(uTexUV,vUv).ra-vec2(0.5,0.5);\n"
    "  vec3 rgb=vec3(y+1.792741*uv.y,y-0.213249*uv.x-0.532909*uv.y,y+2.112402*uv.x);\n"
    "  gl_FragColor=vec4(clamp(rgb,0.0,1.0),1.0);\n}\n";

/* ---- AfHudPass 透明命中穿透容器与去黑边辅助 ---- */

typedef struct _AfHudPass { GtkWidget parent_instance; GtkWidget *pChild; cairo_region_t *pHitRegion; } AfHudPass;
typedef struct _AfHudPassClass { GtkWidgetClass parent_class; } AfHudPassClass;

static GType af_hud_pass_get_type(void);
G_DEFINE_TYPE(AfHudPass, af_hud_pass, GTK_TYPE_WIDGET)

static gboolean af__hud_pass_contains(GtkWidget *pWidget, double dX, double dY) {
  AfHudPass *pSelf = (AfHudPass *)pWidget;
  return ((NULL != pSelf) && (NULL != pSelf->pHitRegion) && af_vw_lin_gfx_region_hit(pSelf->pHitRegion, (int32)dX, (int32)dY)) ? TRUE : FALSE;
}
static void af__hud_pass_dispose(GObject *pObj) {
  AfHudPass *pSelf = (AfHudPass *)pObj;
  if (NULL != pSelf->pHitRegion) { cairo_region_destroy(pSelf->pHitRegion); pSelf->pHitRegion = NULL; }
  if (NULL != pSelf->pChild) { gtk_widget_unparent(pSelf->pChild); pSelf->pChild = NULL; }
  G_OBJECT_CLASS(af_hud_pass_parent_class)->dispose(pObj);
}
static void af_hud_pass_class_init(AfHudPassClass *pK) {
  G_OBJECT_CLASS(pK)->dispose = af__hud_pass_dispose; GTK_WIDGET_CLASS(pK)->contains = af__hud_pass_contains;
  gtk_widget_class_set_layout_manager_type(GTK_WIDGET_CLASS(pK), GTK_TYPE_BIN_LAYOUT);
}
static void af_hud_pass_init(AfHudPass *pSelf) { (void)pSelf; }
static GtkWidget *af__hud_pass_new(dm_io GtkWidget *pChild) {
  AfHudPass *pSelf = (AfHudPass *)g_object_new(af_hud_pass_get_type(), NULL);
  if ((NULL != pSelf) && (NULL != pChild)) { pSelf->pChild = pChild; gtk_widget_set_parent(pChild, GTK_WIDGET(pSelf)); }
  return GTK_WIDGET(pSelf);
}
static void af__hud_pass_set_region(dm_io GtkWidget *pWidget, dm_io cairo_region_t *pReg) {
  AfHudPass *pSelf = (AfHudPass *)pWidget;
  if (NULL == pSelf) { if (NULL != pReg) { cairo_region_destroy(pReg); } return; }
  if (NULL != pSelf->pHitRegion) { cairo_region_destroy(pSelf->pHitRegion); }
  pSelf->pHitRegion = pReg;
}

cairo_region_t *af_vw_lin_gfx_build_region(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt) {
  cairo_region_t *pReg = cairo_region_create();
  uint32 i = 0u;
  if ((NULL == pReg) || (NULL == pastRects)) { return pReg; }
  for (i = 0u; (i < u32Cnt) && (i < AF_VW_LIN_HIT_MAX); i++) {
    cairo_rectangle_int_t stR = {pastRects[i].i32X, pastRects[i].i32Y, pastRects[i].i32W, pastRects[i].i32H};
    if ((stR.width > 0) && (stR.height > 0)) { (void)cairo_region_union_rectangle(pReg, &stR); }
  }
  return pReg;
}
bool_t af_vw_lin_gfx_region_hit(dm_in const cairo_region_t *pReg, dm_in int32 i32X, dm_in int32 i32Y) {
  return (NULL != pReg) ? (cairo_region_contains_point(pReg, (int)i32X, (int)i32Y) ? DM_TRUE : DM_FALSE) : DM_FALSE;
}
void af_vw_lin_gfx_calc_letterbox(dm_in int32 i32WinW, dm_in int32 i32WinH, dm_in uint16 u16VidW,
                                  dm_in uint16 u16VidH, dm_out af_vw_lin_rect_f_st *pstOut) {
  float fW = (i32WinW > 0) ? (float)i32WinW : 0.0f, fH = (i32WinH > 0) ? (float)i32WinH : 0.0f;
  if (NULL == pstOut) { return; }
  *pstOut = (af_vw_lin_rect_f_st){0.0f, 0.0f, fW, fH};
  if ((fW <= 0.0f) || (fH <= 0.0f) || (0u == u16VidW) || (0u == u16VidH)) { return; }
  if ((fW / fH) > ((float)u16VidW / (float)u16VidH)) {
    pstOut->fW = fH * ((float)u16VidW / (float)u16VidH); pstOut->fX = (fW - pstOut->fW) * 0.5f;
  } else if ((fW / fH) < ((float)u16VidW / (float)u16VidH)) {
    pstOut->fH = fW / ((float)u16VidW / (float)u16VidH); pstOut->fY = (fH - pstOut->fH) * 0.5f;
  }
}
bool_t af_vw_lin_gfx_get_content_rect(dm_out af_vw_lin_rect_f_st *pstOut) {
  bool_t bOk = DM_FALSE;
  if (NULL == pstOut) { return DM_FALSE; }
  memset(pstOut, 0, sizeof(*pstOut));
  if (g_stGfx.bPlaneMtxInit) {
    (void)pthread_mutex_lock(&g_stGfx.stPlaneMtx);
    if (g_stGfx.bHasContentRect) { *pstOut = g_stGfx.stContentRect; bOk = DM_TRUE; }
    (void)pthread_mutex_unlock(&g_stGfx.stPlaneMtx);
  }
  return bOk;
}
void af_vw_lin_gfx_shader_sources(dm_out const char **ppcVs, dm_out const char **ppcFs) {
  if (NULL != ppcVs) { *ppcVs = k_pcGlesVs; }
  if (NULL != ppcFs) { *ppcFs = k_pcGlesFs; }
}

/* ---- GLES 2.0 VBO + NV12 双平面渲染与零泄漏卸载 ---- */

static void af__gl_load_api(dm_io af__gl_api_st *pstG) {
  static const af__gl_sym_ent_st k_astGl[] = {
      {offsetof(af__gl_api_st, pfEglDestroyImage), "eglDestroyImageKHR"}, {offsetof(af__gl_api_st, pfGenTextures), "glGenTextures"},
      {offsetof(af__gl_api_st, pfDeleteTextures), "glDeleteTextures"}, {offsetof(af__gl_api_st, pfBindTexture), "glBindTexture"},
      {offsetof(af__gl_api_st, pfTexParameteri), "glTexParameteri"}, {offsetof(af__gl_api_st, pfTexImage2D), "glTexImage2D"},
      {offsetof(af__gl_api_st, pfPixelStorei), "glPixelStorei"}, {offsetof(af__gl_api_st, pfGenBuffers), "glGenBuffers"},
      {offsetof(af__gl_api_st, pfDeleteBuffers), "glDeleteBuffers"}, {offsetof(af__gl_api_st, pfBindBuffer), "glBindBuffer"},
      {offsetof(af__gl_api_st, pfBufferData), "glBufferData"}, {offsetof(af__gl_api_st, pfEnableVertexAttribArray), "glEnableVertexAttribArray"},
      {offsetof(af__gl_api_st, pfDisableVertexAttribArray), "glDisableVertexAttribArray"},
      {offsetof(af__gl_api_st, pfVertexAttribPointer), "glVertexAttribPointer"}, {offsetof(af__gl_api_st, pfGetAttribLocation), "glGetAttribLocation"},
      {offsetof(af__gl_api_st, pfClearColor), "glClearColor"}, {offsetof(af__gl_api_st, pfClear), "glClear"},
      {offsetof(af__gl_api_st, pfViewport), "glViewport"}, {offsetof(af__gl_api_st, pfCreateShader), "glCreateShader"},
      {offsetof(af__gl_api_st, pfShaderSource), "glShaderSource"}, {offsetof(af__gl_api_st, pfCompileShader), "glCompileShader"},
      {offsetof(af__gl_api_st, pfCreateProgram), "glCreateProgram"}, {offsetof(af__gl_api_st, pfAttachShader), "glAttachShader"},
      {offsetof(af__gl_api_st, pfLinkProgram), "glLinkProgram"}, {offsetof(af__gl_api_st, pfUseProgram), "glUseProgram"},
      {offsetof(af__gl_api_st, pfDeleteShader), "glDeleteShader"}, {offsetof(af__gl_api_st, pfDeleteProgram), "glDeleteProgram"},
      {offsetof(af__gl_api_st, pfGetUniformLocation), "glGetUniformLocation"}, {offsetof(af__gl_api_st, pfUniform1i), "glUniform1i"},
      {offsetof(af__gl_api_st, pfActiveTexture), "glActiveTexture"}, {offsetof(af__gl_api_st, pfDrawArrays), "glDrawArrays"}};
  size_t i = 0u;
  if (pstG->bLoaded) { return; }
  for (i = 0u; i < (sizeof(k_astGl) / sizeof(k_astGl[0])); i++) {
    __eglMustCastToProperFunctionPointerType pfSym = eglGetProcAddress(k_astGl[i].pcName);
    memcpy((uint8 *)pstG + k_astGl[i].uOff, &pfSym, sizeof(pfSym));
  }
  pstG->bLoaded = DM_TRUE;
}
static void af__gl_init_tex(dm_io af__gl_api_st *pstG, dm_io GLuint *puTex) {
  if ((0u != *puTex) || (NULL == pstG->pfGenTextures)) { return; }
  pstG->pfGenTextures(1, puTex); pstG->pfBindTexture(GL_TEXTURE_2D, *puTex);
  pstG->pfTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  pstG->pfTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  pstG->pfTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  pstG->pfTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}
static void af__gl_build_program(dm_io af__gl_api_st *pstG) {
  static const GLfloat k_afQuad[16] = {
      -1.0f, -1.0f, 0.0f, 1.0f, 1.0f, -1.0f, 1.0f, 1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 0.0f};
  GLuint uVs = 0u, uFs = 0u;
  if ((NULL == pstG->pfCreateShader) || (NULL == pstG->pfCreateProgram) || (NULL == pstG->pfGenBuffers)) { return; }
  uVs = pstG->pfCreateShader(GL_VERTEX_SHADER); uFs = pstG->pfCreateShader(GL_FRAGMENT_SHADER);
  pstG->pfShaderSource(uVs, 1, &k_pcGlesVs, NULL); pstG->pfCompileShader(uVs);
  pstG->pfShaderSource(uFs, 1, &k_pcGlesFs, NULL); pstG->pfCompileShader(uFs);
  g_stGfx.uProg = pstG->pfCreateProgram();
  pstG->pfAttachShader(g_stGfx.uProg, uVs); pstG->pfAttachShader(g_stGfx.uProg, uFs);
  pstG->pfLinkProgram(g_stGfx.uProg); pstG->pfDeleteShader(uVs); pstG->pfDeleteShader(uFs);
  g_stGfx.iLocPos = pstG->pfGetAttribLocation(g_stGfx.uProg, "aPos");
  g_stGfx.iLocUv = pstG->pfGetAttribLocation(g_stGfx.uProg, "aUv");
  g_stGfx.iLocY = pstG->pfGetUniformLocation(g_stGfx.uProg, "uTexY");
  g_stGfx.iLocUV = pstG->pfGetUniformLocation(g_stGfx.uProg, "uTexUV");
  pstG->pfGenBuffers(1, &g_stGfx.uVbo); pstG->pfBindBuffer(GL_ARRAY_BUFFER, g_stGfx.uVbo);
  pstG->pfBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)sizeof(k_afQuad), k_afQuad, GL_STATIC_DRAW);
  pstG->pfBindBuffer(GL_ARRAY_BUFFER, 0u);
}
static void af__gl_on_realize(GtkGLArea *pArea, gpointer pvUser) {
  (void)pvUser;
  gtk_gl_area_make_current(pArea);
  if (NULL != gtk_gl_area_get_error(pArea)) { return; }
  af__gl_load_api(&g_stGfx.stGl); af__gl_init_tex(&g_stGfx.stGl, &g_stGfx.uTexY); af__gl_init_tex(&g_stGfx.stGl, &g_stGfx.uTexUV);
  if (0u == g_stGfx.uProg) { af__gl_build_program(&g_stGfx.stGl); }
}
static void af__gl_on_unrealize(GtkGLArea *pArea, gpointer pvUser) {
  EGLDisplay pEglDpy = EGL_NO_DISPLAY;
  (void)pvUser;
  gtk_gl_area_make_current(pArea);
  pEglDpy = eglGetCurrentDisplay();
  if ((EGL_NO_IMAGE_KHR != g_stGfx.pEglImg) && (NULL != g_stGfx.stGl.pfEglDestroyImage) && (EGL_NO_DISPLAY != pEglDpy)) {
    (void)g_stGfx.stGl.pfEglDestroyImage(pEglDpy, g_stGfx.pEglImg); g_stGfx.pEglImg = EGL_NO_IMAGE_KHR;
  }
  if ((0u != g_stGfx.uTexY) && (NULL != g_stGfx.stGl.pfDeleteTextures)) { g_stGfx.stGl.pfDeleteTextures(1, &g_stGfx.uTexY); g_stGfx.uTexY = 0u; }
  if ((0u != g_stGfx.uTexUV) && (NULL != g_stGfx.stGl.pfDeleteTextures)) { g_stGfx.stGl.pfDeleteTextures(1, &g_stGfx.uTexUV); g_stGfx.uTexUV = 0u; }
  if ((0u != g_stGfx.uVbo) && (NULL != g_stGfx.stGl.pfDeleteBuffers)) { g_stGfx.stGl.pfDeleteBuffers(1, &g_stGfx.uVbo); g_stGfx.uVbo = 0u; }
  if ((0u != g_stGfx.uProg) && (NULL != g_stGfx.stGl.pfDeleteProgram)) { g_stGfx.stGl.pfDeleteProgram(g_stGfx.uProg); g_stGfx.uProg = 0u; }
}

static gboolean af__gl_on_render(GtkGLArea *pArea, GdkGLContext *pCtx, gpointer pvUser) {
  af__gl_api_st *pstG = &g_stGfx.stGl;
  int iW = gtk_widget_get_width(GTK_WIDGET(pArea)), iH = gtk_widget_get_height(GTK_WIDGET(pArea));
  int iScale = gtk_widget_get_scale_factor(GTK_WIDGET(pArea));
  bool_t bReady = DM_FALSE;
  af_vw_lin_rect_f_st stRect = {0.0f, 0.0f, 0.0f, 0.0f};
  (void)pCtx; (void)pvUser;
  if (iScale < 1) { iScale = 1; }
  if (g_stGfx.bPlaneMtxInit) {
    uint16 u16Vw = 0u, u16Vh = 0u;
    (void)pthread_mutex_lock(&g_stGfx.stPlaneMtx);
    u16Vw = g_stGfx.u16PlaneW; u16Vh = g_stGfx.u16PlaneH; bReady = g_stGfx.bFrameReady;
    if (g_stGfx.bFrameDirty && (NULL != g_stGfx.pu8PlaneY) && (NULL != g_stGfx.pu8PlaneUV) &&
        (NULL != pstG->pfTexImage2D) && (0u != g_stGfx.uTexY) && (0u != g_stGfx.uTexUV)) {
      if (NULL != pstG->pfPixelStorei) { pstG->pfPixelStorei(GL_UNPACK_ALIGNMENT, 1); }
      pstG->pfActiveTexture(GL_TEXTURE0); pstG->pfBindTexture(GL_TEXTURE_2D, g_stGfx.uTexY);
      pstG->pfTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, (GLsizei)u16Vw, (GLsizei)u16Vh, 0, GL_LUMINANCE, GL_UNSIGNED_BYTE, g_stGfx.pu8PlaneY);
      pstG->pfActiveTexture(GL_TEXTURE1); pstG->pfBindTexture(GL_TEXTURE_2D, g_stGfx.uTexUV);
      pstG->pfTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, (GLsizei)((u16Vw + 1u) / 2u), (GLsizei)((u16Vh + 1u) / 2u),
                         0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, g_stGfx.pu8PlaneUV);
      g_stGfx.bFrameDirty = DM_FALSE;
    }
    af_vw_lin_gfx_calc_letterbox((int32)iW, (int32)iH, (u16Vw > 0u) ? u16Vw : g_stGfx.u16VidW, (u16Vh > 0u) ? u16Vh : g_stGfx.u16VidH, &stRect);
    g_stGfx.stContentRect = stRect; g_stGfx.bHasContentRect = DM_TRUE;
    (void)pthread_mutex_unlock(&g_stGfx.stPlaneMtx);
  }
  if (NULL != pstG->pfClearColor) { pstG->pfClearColor(0.07f, 0.07f, 0.08f, 1.0f); pstG->pfClear(GL_COLOR_BUFFER_BIT); }
  if (bReady && (0u != g_stGfx.uProg) && (0u != g_stGfx.uVbo) && (NULL != pstG->pfDrawArrays) && (stRect.fW > 0.0f) && (stRect.fH > 0.0f)) {
    pstG->pfViewport((GLint)(stRect.fX * (float)iScale), (GLint)(((float)iH - (stRect.fY + stRect.fH)) * (float)iScale),
                     (GLsizei)(stRect.fW * (float)iScale), (GLsizei)(stRect.fH * (float)iScale));
    pstG->pfUseProgram(g_stGfx.uProg);
    pstG->pfActiveTexture(GL_TEXTURE0); pstG->pfBindTexture(GL_TEXTURE_2D, g_stGfx.uTexY); pstG->pfUniform1i(g_stGfx.iLocY, 0);
    pstG->pfActiveTexture(GL_TEXTURE1); pstG->pfBindTexture(GL_TEXTURE_2D, g_stGfx.uTexUV); pstG->pfUniform1i(g_stGfx.iLocUV, 1);
    pstG->pfBindBuffer(GL_ARRAY_BUFFER, g_stGfx.uVbo);
    if (g_stGfx.iLocPos >= 0) {
      pstG->pfEnableVertexAttribArray((GLuint)g_stGfx.iLocPos);
      pstG->pfVertexAttribPointer((GLuint)g_stGfx.iLocPos, 2, GL_FLOAT, GL_FALSE, (GLsizei)(4u * sizeof(GLfloat)), (const void *)0);
    }
    if (g_stGfx.iLocUv >= 0) {
      pstG->pfEnableVertexAttribArray((GLuint)g_stGfx.iLocUv);
      pstG->pfVertexAttribPointer((GLuint)g_stGfx.iLocUv, 2, GL_FLOAT, GL_FALSE, (GLsizei)(4u * sizeof(GLfloat)), (const void *)(2u * sizeof(GLfloat)));
    }
    pstG->pfDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (g_stGfx.iLocPos >= 0) { pstG->pfDisableVertexAttribArray((GLuint)g_stGfx.iLocPos); }
    if (g_stGfx.iLocUv >= 0) { pstG->pfDisableVertexAttribArray((GLuint)g_stGfx.iLocUv); }
    pstG->pfBindBuffer(GL_ARRAY_BUFFER, 0u);
  }
  return TRUE;
}

static gboolean af__gl_queue_render_idle(gpointer pvData) {
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  (void)pvData;
  atomic_store(&g_stGfx.bRenderQueued, DM_FALSE);
  if (NULL != pstC->pGlArea) { gtk_gl_area_queue_render(GTK_GL_AREA(pstC->pGlArea)); }
  return G_SOURCE_REMOVE;
}

static gboolean af__cursor_update_idle(gpointer pvData) {
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  (void)pvData;
  atomic_store(&g_stGfx.bCursorQueued, DM_FALSE);
  if (NULL == pstC->pGlArea) { return G_SOURCE_REMOVE; }
  if (atomic_load(&g_stGfx.bRemoteCursorBaked)) {
    GdkCursor *pNone = gdk_cursor_new_from_name("none", NULL);
    gtk_widget_set_cursor(pstC->pGlArea, pNone);
    if (NULL != pNone) { g_object_unref(pNone); }
  } else {
    gtk_widget_set_cursor(pstC->pGlArea, NULL);
  }
  return G_SOURCE_REMOVE;
}

/* ---- 解码子模块双平面交换与光标同步桥接 ---- */

void af_vw_lin_gfx_plane_swap(dm_io uint8 **ppu8Y, dm_io uint8 **ppu8Uv,
                              dm_io uint16 *pu16W, dm_io uint16 *pu16H) {
  if ((!g_stGfx.bPlaneMtxInit) || (NULL == ppu8Y) || (NULL == ppu8Uv) ||
      (NULL == pu16W) || (NULL == pu16H)) { return; }
  (void)pthread_mutex_lock(&g_stGfx.stPlaneMtx);
  {
    uint8 *pu8TmpY = g_stGfx.pu8PlaneY, *pu8TmpUv = g_stGfx.pu8PlaneUV;
    uint16 u16TmpW = g_stGfx.u16PlaneW, u16TmpH = g_stGfx.u16PlaneH;
    g_stGfx.pu8PlaneY = *ppu8Y; g_stGfx.pu8PlaneUV = *ppu8Uv;
    g_stGfx.u16PlaneW = *pu16W; g_stGfx.u16PlaneH = *pu16H;
    *ppu8Y = pu8TmpY; *ppu8Uv = pu8TmpUv;
    *pu16W = u16TmpW; *pu16H = u16TmpH;
    g_stGfx.u16VidW = g_stGfx.u16PlaneW; g_stGfx.u16VidH = g_stGfx.u16PlaneH;
    g_stGfx.bFrameReady = DM_TRUE; g_stGfx.bFrameDirty = DM_TRUE;
  }
  (void)pthread_mutex_unlock(&g_stGfx.stPlaneMtx);
  if (af_vw_lin_ctx()->bGtkReady && (!atomic_exchange(&g_stGfx.bRenderQueued, DM_TRUE))) {
    (void)g_idle_add(af__gl_queue_render_idle, NULL);
  }
}

void af_vw_lin_gfx_plane_reset(dm_in uint16 u16W, dm_in uint16 u16H, dm_in bool_t bSetSize) {
  if (!g_stGfx.bPlaneMtxInit) { return; }
  (void)pthread_mutex_lock(&g_stGfx.stPlaneMtx);
  if (bSetSize) { g_stGfx.u16VidW = u16W; g_stGfx.u16VidH = u16H; }
  g_stGfx.bFrameReady = DM_FALSE; g_stGfx.bFrameDirty = DM_FALSE; g_stGfx.bHasContentRect = DM_FALSE;
  (void)pthread_mutex_unlock(&g_stGfx.stPlaneMtx);
}

void af_vw_lin_gfx_plane_set_size(dm_in uint16 u16W, dm_in uint16 u16H) {
  if (!g_stGfx.bPlaneMtxInit) { return; }
  (void)pthread_mutex_lock(&g_stGfx.stPlaneMtx);
  g_stGfx.u16VidW = u16W; g_stGfx.u16VidH = u16H;
  (void)pthread_mutex_unlock(&g_stGfx.stPlaneMtx);
}

void af_vw_lin_gfx_update_cursor_flags(dm_in uint32 u32Flags) {
  bool_t bBaked = DM_FALSE;
  bool_t bChanged = DM_FALSE;
  if (0u == (u32Flags & AF_VFLAG_CURSOR_VALID)) { return; }
  bBaked = (0u == (u32Flags & AF_VFLAG_NO_CURSOR)) ? DM_TRUE : DM_FALSE;
  bChanged = (!atomic_exchange(&g_stGfx.bCursorKnown, DM_TRUE)) ||
             (bBaked != atomic_exchange(&g_stGfx.bRemoteCursorBaked, bBaked));
  if (bChanged && af_vw_lin_ctx()->bGtkReady && (!atomic_exchange(&g_stGfx.bCursorQueued, DM_TRUE))) {
    (void)g_idle_add(af__cursor_update_idle, NULL);
  }
}

/* ---- 串流窗 GtkOverlay 生命周期与对外契约 ---- */

static void af__calc_stream_default_size(dm_in uint16 u16W, dm_in uint16 u16H,
                                         dm_out int *piOutW, dm_out int *piOutH) {
  GdkDisplay *pDpy = gdk_display_get_default();
  GListModel *pMons = (NULL != pDpy) ? gdk_display_get_monitors(pDpy) : NULL;
  GdkMonitor *pMon = ((NULL != pMons) && (g_list_model_get_n_items(pMons) > 0u))
                         ? GDK_MONITOR(g_list_model_get_item(pMons, 0u))
                         : NULL;
  GdkRectangle stGeo = {0, 0, 1920, 1080};
  int iScale = 1;
  double dW = (double)((u16W > 0u) ? u16W : 1280u), dH = (double)((u16H > 0u) ? u16H : 720u);
  double dMaxW = 1600.0, dMaxH = 900.0;
  if (NULL != pMon) {
    iScale = gdk_monitor_get_scale_factor(pMon);
    if (iScale < 1) { iScale = 1; }
    gdk_monitor_get_geometry(pMon, &stGeo);
    g_object_unref(pMon);
  }
  dW /= (double)iScale;
  dH /= (double)iScale;
  if ((stGeo.width > 0) && (stGeo.height > 0)) {
    dMaxW = (double)stGeo.width * 0.88;
    dMaxH = (double)stGeo.height * 0.88;
  }
  if ((dW > dMaxW) || (dH > dMaxH)) {
    double dScale = ((dMaxW / dW) < (dMaxH / dH)) ? (dMaxW / dW) : (dMaxH / dH);
    dW *= dScale; dH *= dScale;
  }
  if (dW < 640.0) { dW = 640.0; }
  if (dH < 360.0) { dH = 360.0; }
  *piOutW = (int)dW; *piOutH = (int)dH;
}

static void af__stream_clear_widgets(dm_in bool_t bDestroyWin) {
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  af_vw_lin_input_detach_stream(); pstC->bHudLoaded = DM_FALSE;
  if ((NULL != pstC->pApp) && (0u != pstC->uIdleInhibitCookie)) {
    gtk_application_uninhibit(pstC->pApp, pstC->uIdleInhibitCookie);
    pstC->uIdleInhibitCookie = 0u;
  }
  atomic_store(&g_stGfx.bCursorKnown, DM_FALSE);
  atomic_store(&g_stGfx.bRemoteCursorBaked, DM_FALSE);
  if (pstC->bLockInit) {
    (void)pthread_mutex_lock(&pstC->stLock); af_vw_lin_hud_q_clear(&pstC->stHudQueue); (void)pthread_mutex_unlock(&pstC->stLock);
  }
  if (NULL != pstC->pHudView) {
    WebKitUserContentManager *pUcm = webkit_web_view_get_user_content_manager(pstC->pHudView);
    if (bDestroyWin && (NULL != pUcm)) { webkit_user_content_manager_unregister_script_message_handler(pUcm, "afarBridge", NULL); }
    webkit_web_view_terminate_web_process(pstC->pHudView); pstC->pHudView = NULL;
  }
  pstC->pHudPass = NULL; pstC->pGlArea = NULL; pstC->pOverlay = NULL;
  if (NULL != pstC->pStreamWin) {
    GtkWindow *pWin = pstC->pStreamWin;
    if (0ul != pstC->uFullscreenSig) {
      g_signal_handler_disconnect(pWin, pstC->uFullscreenSig);
      pstC->uFullscreenSig = 0ul;
    }
    pstC->pStreamWin = NULL;
    atomic_store(&pstC->bStreamFullscreen, DM_FALSE);
    if (bDestroyWin) { gtk_window_destroy(pWin); }
  }
}

static void af__on_stream_fullscreen_notify(GObject *pObj, GParamSpec *pSpec, gpointer pvUser) {
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  bool_t bFs = DM_FALSE;
  (void)pSpec; (void)pvUser;
  if ((NULL == pObj) || (GTK_WINDOW(pObj) != pstC->pStreamWin)) { return; }
  bFs = gtk_window_is_fullscreen(GTK_WINDOW(pObj)) ? DM_TRUE : DM_FALSE;
  atomic_store(&pstC->bStreamFullscreen, bFs);
  af_vw_lin_eval_js("hud",
                    bFs ? "window.__afarHudFullscreen&&window.__afarHudFullscreen(true);"
                        : "window.__afarHudFullscreen&&window.__afarHudFullscreen(false);");
}

static gboolean af__on_stream_close_req(GtkWindow *pWin, gpointer pvUser) {
  uint64 u64Gen = af_vw_lin_ctx()->u64StreamGen;
  (void)pWin; (void)pvUser;
  af__stream_clear_widgets(DM_FALSE); af_client_on_stream_win_closed(u64Gen); af_vw_lin_on_win_closed(DM_TRUE);
  return FALSE;
}

static gboolean af__stream_open_idle(gpointer pvData) {
  af__lin_gfx_open_req_st *pstR = (af__lin_gfx_open_req_st *)pvData;
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  GtkWidget *pWin = NULL;
  if (NULL == pstR) { return G_SOURCE_REMOVE; }
  if ((!pstC->bGtkReady) || (!af_vw_lin_gfx_dec_gen_valid(pstR->u64Gen))) {
    dm_free_tag(pstR);
    return G_SOURCE_REMOVE;
  }
  if (NULL != pstC->pStreamWin) { af__stream_clear_widgets(DM_TRUE); }
  pWin = (NULL != pstC->pApp) ? gtk_application_window_new(pstC->pApp) : gtk_window_new();
  pstC->pStreamWin = GTK_WINDOW(pWin); pstC->u64StreamGen = pstR->u64Gen;
  atomic_store(&pstC->bStreamFullscreen, DM_FALSE);
  atomic_store(&g_stGfx.bCursorKnown, DM_FALSE);
  atomic_store(&g_stGfx.bRemoteCursorBaked, DM_FALSE);
  gtk_window_set_title(pstC->pStreamWin, ('\0' != pstR->acTitle[0]) ? pstR->acTitle : "Afar Stream");
  {
    int iLogW = 1280, iLogH = 720;
    af__calc_stream_default_size(pstR->u16W, pstR->u16H, &iLogW, &iLogH);
    gtk_window_set_default_size(pstC->pStreamWin, iLogW, iLogH);
  }
  (void)g_signal_connect(pstC->pStreamWin, "close-request", G_CALLBACK(af__on_stream_close_req), NULL);
  pstC->uFullscreenSig = g_signal_connect(pstC->pStreamWin, "notify::fullscreened",
                                          G_CALLBACK(af__on_stream_fullscreen_notify), NULL);
  pstC->pOverlay = gtk_overlay_new(); pstC->pGlArea = gtk_gl_area_new();
  gtk_gl_area_set_allowed_apis(GTK_GL_AREA(pstC->pGlArea), GDK_GL_API_GLES);
  gtk_widget_set_hexpand(pstC->pGlArea, TRUE); gtk_widget_set_vexpand(pstC->pGlArea, TRUE);
  (void)g_signal_connect(pstC->pGlArea, "realize", G_CALLBACK(af__gl_on_realize), NULL);
  (void)g_signal_connect(pstC->pGlArea, "unrealize", G_CALLBACK(af__gl_on_unrealize), NULL);
  (void)g_signal_connect(pstC->pGlArea, "render", G_CALLBACK(af__gl_on_render), NULL);
  gtk_overlay_set_child(GTK_OVERLAY(pstC->pOverlay), pstC->pGlArea);
  pstC->bHudLoaded = DM_FALSE; pstC->pHudView = af_vw_lin_create_webview("afar://ui/hud.html", DM_TRUE, DM_TRUE);
  if (NULL != pstC->pHudView) {
    gtk_widget_set_hexpand(GTK_WIDGET(pstC->pHudView), TRUE); gtk_widget_set_vexpand(GTK_WIDGET(pstC->pHudView), TRUE);
    pstC->pHudPass = af__hud_pass_new(GTK_WIDGET(pstC->pHudView));
    gtk_overlay_add_overlay(GTK_OVERLAY(pstC->pOverlay), pstC->pHudPass);
  }
  gtk_window_set_child(pstC->pStreamWin, pstC->pOverlay);
  af_vw_lin_input_attach_stream(pstC->pStreamWin, pstC->pGlArea);
  if ((NULL != pstC->pApp) && (0u == pstC->uIdleInhibitCookie)) {
    pstC->uIdleInhibitCookie = gtk_application_inhibit(
        pstC->pApp, pstC->pStreamWin, GTK_APPLICATION_INHIBIT_IDLE, "Afar Remote Stream");
  }
  atomic_store(&pstC->bStreamOpen, DM_TRUE); gtk_window_present(pstC->pStreamWin); dm_free_tag(pstR);
  return G_SOURCE_REMOVE;
}

static gboolean af__stream_close_idle(gpointer pvData) {
  uint64 u64Gen = (uint64)(uintptr_t)pvData;
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  if ((0u == u64Gen) || (u64Gen == pstC->u64StreamGen)) { af__stream_clear_widgets(DM_TRUE); af_vw_lin_on_win_closed(DM_TRUE); }
  return G_SOURCE_REMOVE;
}

static gboolean af__set_hit_rects_idle(gpointer pvData) {
  af__lin_hit_req_st *pstReq = (af__lin_hit_req_st *)pvData;
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  if (NULL == pstReq) { return G_SOURCE_REMOVE; }
  if (NULL != pstC->pHudPass) { af__hud_pass_set_region(pstC->pHudPass, af_vw_lin_gfx_build_region(pstReq->astRects, pstReq->u32Cnt)); }
  dm_free_tag(pstReq);
  return G_SOURCE_REMOVE;
}

int af_vw_lin_gfx_init(void) {
  memset(&g_stGfx, 0, sizeof(g_stGfx)); g_stGfx.pEglImg = EGL_NO_IMAGE_KHR;
  g_stGfx.iLocPos = -1; g_stGfx.iLocUv = -1; g_stGfx.iLocY = -1; g_stGfx.iLocUV = -1;
  atomic_init(&g_stGfx.bRenderQueued, DM_FALSE);
  atomic_init(&g_stGfx.bCursorKnown, DM_FALSE);
  atomic_init(&g_stGfx.bRemoteCursorBaked, DM_FALSE);
  atomic_init(&g_stGfx.bCursorQueued, DM_FALSE);
  if (0 == pthread_mutex_init(&g_stGfx.stPlaneMtx, NULL)) { g_stGfx.bPlaneMtxInit = DM_TRUE; }
  af_vw_lin_gfx_dec_init();
  return DM_SUCCESS;
}

void af_vw_lin_gfx_fini(void) {
  af_vw_lin_gfx_dec_fini();
  if (g_stGfx.bPlaneMtxInit) {
    (void)pthread_mutex_lock(&g_stGfx.stPlaneMtx);
    if (NULL != g_stGfx.pu8PlaneY) { dm_free_tag(g_stGfx.pu8PlaneY); g_stGfx.pu8PlaneY = NULL; }
    if (NULL != g_stGfx.pu8PlaneUV) { dm_free_tag(g_stGfx.pu8PlaneUV); g_stGfx.pu8PlaneUV = NULL; }
    (void)pthread_mutex_unlock(&g_stGfx.stPlaneMtx);
    (void)pthread_mutex_destroy(&g_stGfx.stPlaneMtx);
    g_stGfx.bPlaneMtxInit = DM_FALSE;
  }
}

int af_vw_lin_gfx_open(dm_in uint64 u64Gen, dm_in const char *pcTitle, dm_in uint16 u16W,
                       dm_in uint16 u16H, dm_in bool_t bChroma444) {
  af__lin_gfx_open_req_st *pstReq = NULL;
  int iRc = af_vw_lin_gfx_dec_open(u64Gen, u16W, u16H, bChroma444);
  if (DM_SUCCESS != iRc) { return iRc; }
  if (!af_vw_lin_ctx()->bGtkReady) { return DM_SUCCESS; }
  pstReq = (af__lin_gfx_open_req_st *)dm_calloc_tag(1u, sizeof(*pstReq), AF_TAG_VIEWER_GFX);
  if (NULL == pstReq) { return DM_ALLOC; }
  pstReq->u64Gen = u64Gen; pstReq->u16W = u16W; pstReq->u16H = u16H; pstReq->bChroma444 = bChroma444;
  (void)snprintf(pstReq->acTitle, sizeof(pstReq->acTitle), "%s", (NULL != pcTitle) ? pcTitle : "Afar");
  (void)g_idle_add(af__stream_open_idle, pstReq);
  return DM_SUCCESS;
}

void af_vw_lin_gfx_close(dm_in uint64 u64Gen) {
  af_vw_lin_gfx_dec_close(u64Gen);
  if (af_vw_lin_ctx()->bGtkReady) { (void)g_idle_add(af__stream_close_idle, (gpointer)(uintptr_t)u64Gen); }
}

static void af__toggle_fullscreen_on_main(void) {
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  if (NULL == pstC->pStreamWin) { return; }
  if (gtk_window_is_fullscreen(pstC->pStreamWin)) {
    gtk_window_unfullscreen(pstC->pStreamWin);
  } else {
    gtk_window_fullscreen(pstC->pStreamWin);
  }
}
static gboolean af__toggle_fullscreen_idle(gpointer pvData) {
  (void)pvData;
  af__toggle_fullscreen_on_main();
  return G_SOURCE_REMOVE;
}
void af_vw_lin_gfx_toggle_fullscreen(void) {
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  if (!pstC->bGtkReady) { return; }
  if (g_main_context_is_owner(g_main_context_default())) {
    af__toggle_fullscreen_on_main();
    return;
  }
  (void)g_idle_add(af__toggle_fullscreen_idle, NULL);
}
bool_t af_vw_lin_gfx_is_fullscreen(void) {
  af_vw_lin_ctx_st *pstC = af_vw_lin_ctx();
  if (pstC->bGtkReady && g_main_context_is_owner(g_main_context_default()) &&
      (NULL != pstC->pStreamWin)) {
    bool_t bFs = gtk_window_is_fullscreen(pstC->pStreamWin) ? DM_TRUE : DM_FALSE;
    atomic_store(&pstC->bStreamFullscreen, bFs);
    return bFs;
  }
  return atomic_load(&pstC->bStreamFullscreen) ? DM_TRUE : DM_FALSE;
}
void af_vw_lin_gfx_set_hit_rects(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt) {
  af__lin_hit_req_st *pstReq = NULL;
  uint32 u32Copy = (u32Cnt > AF_VW_LIN_HIT_MAX) ? AF_VW_LIN_HIT_MAX : u32Cnt;
  if (!af_vw_lin_ctx()->bGtkReady) { return; }
  pstReq = (af__lin_hit_req_st *)dm_calloc_tag(1u, sizeof(*pstReq), AF_TAG_VIEWER_GFX);
  if (NULL == pstReq) { return; }
  if ((NULL != pastRects) && (u32Copy > 0u)) { memcpy(pstReq->astRects, pastRects, (size_t)u32Copy * sizeof(af_vw_hit_rect_st)); pstReq->u32Cnt = u32Copy; }
  (void)g_idle_add(af__set_hit_rects_idle, pstReq);
}
void af_vw_plat_set_hud_hit_rects(dm_in const af_vw_hit_rect_st *pastRects, dm_in uint32 u32Cnt) { af_vw_lin_gfx_set_hit_rects(pastRects, u32Cnt); }
