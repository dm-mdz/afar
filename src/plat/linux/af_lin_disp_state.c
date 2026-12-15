/**
 ******************************************************************************
 * @file    af_lin_disp_state.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux Mutter DisplayConfig GetCurrentState GVariant 解析与标识哈希工具。
 ******************************************************************************
 */

#include "af_lin_int.h"

#include <gio/gio.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ============================ ID、UUID 与连接器识别 ============================ */

static uint32 af__lin_fnv1a(dm_in uint32 u32H, dm_in const char *pcStr)
{
  if (NULL == pcStr)
  {
    return u32H;
  }
  while ('\0' != *pcStr)
  {
    u32H = (u32H ^ (uint8)(*pcStr++)) * 16777619u;
  }
  return u32H;
}

static uint32 af__lin_hash_spec(dm_in uint32 u32Seed, dm_in const char *pcSep,
                                dm_in const char *const apcParts[4])
{
  uint32 u32H = u32Seed;
  uint32 i = 0u;

  for (i = 0u; i < 4u; i++)
  {
    if (i > 0u)
    {
      u32H = af__lin_fnv1a(u32H, pcSep);
    }
    u32H = af__lin_fnv1a(u32H, apcParts[i]);
  }
  return u32H;
}

uint32 af_lin_disp_make_id(dm_in const char *pcConn, dm_in const char *pcVend,
                           dm_in const char *pcProd, dm_in const char *pcSer)
{
  const char *const apcP[4] = {pcConn, pcVend, pcProd, pcSer};
  uint32 u32H = af__lin_hash_spec(2166136261u, "|", apcP);
  return (0u == u32H) ? 1u : u32H;
}

static void af__lin_make_uuid(dm_out uint8 au8Uuid[16], dm_in const char *pcConn,
                              dm_in const char *pcVend, dm_in const char *pcProd,
                              dm_in const char *pcSer)
{
  const char *const apcP[4] = {pcConn, pcVend, pcProd, pcSer};
  uint32 au32H[4] = {0x811c9dc5u, 0x9e3779b9u, 0x85ebca6bu, 0xc2b2ae35u};
  uint32 i = 0u;

  for (i = 0u; i < 4u; i++)
  {
    au32H[i] = af__lin_hash_spec(au32H[i], ":", apcP);
  }
  memcpy(au8Uuid, au32H, 16u);
}

static uint32 af__lin_parse_u32(dm_in const char *pcStr, dm_in uint32 u32Fb)
{
  char *pcEnd = NULL;
  unsigned long uVal = 0u;

  if ((NULL == pcStr) || ('\0' == pcStr[0]))
  {
    return u32Fb;
  }
  if (('0' == pcStr[0]) && (('x' == pcStr[1]) || ('X' == pcStr[1])))
  {
    uVal = strtoul(pcStr, &pcEnd, 16);
    if ((pcEnd != pcStr) && (0u != uVal))
    {
      return (uint32)uVal;
    }
  }
  uVal = af__lin_fnv1a(2166136261u, pcStr);
  return (0u == uVal) ? u32Fb : (uint32)uVal;
}

bool_t af_lin_disp_is_virtual_connector(dm_in const char *pcConnector)
{
  return ((NULL != pcConnector) && (0 == strncmp(pcConnector, "Meta-", 5u))) ? DM_TRUE : DM_FALSE;
}

static bool_t af__lin_is_builtin_conn(dm_in const char *pcConn)
{
  return ((NULL != pcConn) && ((0 == strncmp(pcConn, "eDP", 3u)) ||
                               (0 == strncmp(pcConn, "LVDS", 4u)) ||
                               (0 == strncmp(pcConn, "DSI", 3u))))
             ? DM_TRUE
             : DM_FALSE;
}

/* ============================ GetCurrentState GVariant 解析 ============================ */

static void af__lin_parse_modes(dm_io af_lin_disp_ent_st *pstE, dm_in GVariant *pstModesVar)
{
  GVariantIter stIt;
  const gchar *pcId = NULL;
  gint32 i32W = 0;
  gint32 i32H = 0;
  gdouble dHz = 60.0;
  gdouble dPref = 1.0;
  GVariant *pstScales = NULL;
  GVariant *pstProps = NULL;

  g_variant_iter_init(&stIt, pstModesVar);
  while ((pstE->u32ModeCnt < AF_DISP_MODES_MAX) &&
         g_variant_iter_next(&stIt, "(&siidd@ad@a{sv})", &pcId, &i32W, &i32H, &dHz, &dPref,
                             &pstScales, &pstProps))
  {
    af_lin_mode_ent_st *pstM = &pstE->astModes[pstE->u32ModeCnt];
    gboolean bCur = FALSE;
    GVariantIter stSIt;
    gdouble dS = 1.0;

    memset(pstM, 0, sizeof(*pstM));
    snprintf(pstM->acId, sizeof(pstM->acId), "%s", (NULL != pcId) ? pcId : "");
    pstM->stMode.u32Pw = (i32W > 0) ? (uint32)i32W : 0u;
    pstM->stMode.u32Ph = (i32H > 0) ? (uint32)i32H : 0u;
    pstM->stMode.u32W = pstM->stMode.u32Pw;
    pstM->stMode.u32H = pstM->stMode.u32Ph;
    pstM->stMode.u32Hz100 = (dHz > 0.0) ? (uint32)llround(dHz * 100.0) : 6000u;
    pstM->stMode.bUsable = ((i32W > 0) && (i32H > 0)) ? DM_TRUE : DM_FALSE;
    g_variant_iter_init(&stSIt, pstScales);
    while ((pstM->u32ScaleCnt < AF_LIN_SCALES_MAX) && g_variant_iter_next(&stSIt, "d", &dS))
    {
      pstM->adScales[pstM->u32ScaleCnt++] = dS;
    }
    if (g_variant_lookup(pstProps, "is-current", "b", &bCur) && bCur)
    {
      memcpy(pstE->acCurModeId, pstM->acId, sizeof(pstE->acCurModeId));
      pstE->acCurModeId[sizeof(pstE->acCurModeId) - 1u] = '\0';
      pstE->stInfo.stCur = pstM->stMode;
      pstE->stInfo.bHasCur = pstM->stMode.bUsable;
    }
    g_variant_unref(pstScales);
    g_variant_unref(pstProps);
    pstE->u32ModeCnt++;
  }
}

static void af__lin_parse_monitors(dm_in GVariant *pstMonsVar,
                                   dm_out af_lin_disp_ent_st astOut[AF_DISP_MAX],
                                   dm_out uint32 *pu32Cnt)
{
  GVariantIter stIt;
  GVariant *pstSpec = NULL;
  GVariant *pstModes = NULL;
  GVariant *pstProps = NULL;

  *pu32Cnt = 0u;
  g_variant_iter_init(&stIt, pstMonsVar);
  while ((*pu32Cnt < AF_DISP_MAX) &&
         g_variant_iter_next(&stIt, "(@(ssss)@a(siiddada{sv})@a{sv})", &pstSpec, &pstModes,
                             &pstProps))
  {
    af_lin_disp_ent_st *pstE = &astOut[*pu32Cnt];
    const gchar *pcConn = NULL;
    const gchar *pcVend = NULL;
    const gchar *pcProd = NULL;
    const gchar *pcSer = NULL;
    const gchar *pcName = NULL;
    gboolean bBuiltin = FALSE;

    memset(pstE, 0, sizeof(*pstE));
    g_variant_get(pstSpec, "(&s&s&s&s)", &pcConn, &pcVend, &pcProd, &pcSer);
    snprintf(pstE->acConnector, sizeof(pstE->acConnector), "%s", (NULL != pcConn) ? pcConn : "");
    pstE->dScale = 1.0;
    pstE->bVirtual = af_lin_disp_is_virtual_connector(pstE->acConnector);
    pstE->stInfo.u32Id = af_lin_disp_make_id(pcConn, pcVend, pcProd, pcSer);
    af__lin_make_uuid(pstE->stInfo.au8Uuid, pcConn, pcVend, pcProd, pcSer);
    pstE->stInfo.u32UnitNum = (*pu32Cnt) + 1u;
    if (pstE->bVirtual)
    {
      pstE->stInfo.u32Vendor = 0x4D50u;
      pstE->stInfo.u32Model = 0x0001u;
    }
    else
    {
      pstE->stInfo.u32Vendor = af__lin_parse_u32(pcVend, 0x4C49u);
      pstE->stInfo.u32Model = af__lin_parse_u32(pcProd, 1u);
      pstE->stInfo.u32Serial = af__lin_parse_u32(pcSer, 0u);
      pstE->stInfo.bBuiltin = g_variant_lookup(pstProps, "is-builtin", "b", &bBuiltin)
                                  ? (bBuiltin ? DM_TRUE : DM_FALSE)
                                  : af__lin_is_builtin_conn(pstE->acConnector);
    }
    if (g_variant_lookup(pstProps, "display-name", "&s", &pcName) && (NULL != pcName) &&
        ('\0' != pcName[0]))
    {
      snprintf(pstE->stInfo.acName, sizeof(pstE->stInfo.acName), "%s", pcName);
    }
    else
    {
      snprintf(pstE->stInfo.acName, sizeof(pstE->stInfo.acName), "%s",
               pstE->bVirtual ? "Afar Virtual Display" : pstE->acConnector);
    }
    af__lin_parse_modes(pstE, pstModes);
    g_variant_unref(pstSpec);
    g_variant_unref(pstModes);
    g_variant_unref(pstProps);
    (*pu32Cnt)++;
  }
}

static void af__lin_apply_logical_entry(dm_io af_lin_disp_ent_st *past, dm_in uint32 u32Cnt,
                                        dm_in uint32 u32LMode, dm_in GVariant *pstLm)
{
  gint32 i32X = 0;
  gint32 i32Y = 0;
  gdouble dScale = 1.0;
  guint32 u32Tf = 0u;
  gboolean bPrim = FALSE;
  GVariant *pstMons = NULL;
  GVariant *pstProps = NULL;
  GVariantIter stMIt;
  const gchar *pcConn = NULL;
  const gchar *pcV = NULL;
  const gchar *pcP = NULL;
  const gchar *pcS = NULL;
  uint32 au32Idx[AF_DISP_MAX];
  uint32 u32MCnt = 0u;
  uint32 u32Root = 0u;
  uint32 i = 0u;
  uint32 j = 0u;

  g_variant_get(pstLm, "(iidub@a(ssss)@a{sv})", &i32X, &i32Y, &dScale, &u32Tf, &bPrim, &pstMons,
                &pstProps);
  if (dScale <= 0.1)
  {
    dScale = 1.0;
  }
  g_variant_iter_init(&stMIt, pstMons);
  while ((u32MCnt < AF_DISP_MAX) &&
         g_variant_iter_next(&stMIt, "(&s&s&s&s)", &pcConn, &pcV, &pcP, &pcS))
  {
    for (j = 0u; j < u32Cnt; j++)
    {
      if (0 == strcmp(past[j].acConnector, pcConn))
      {
        au32Idx[u32MCnt++] = j;
        break;
      }
    }
  }
  for (i = 1u; i < u32MCnt; i++)
  {
    if (past[au32Idx[u32Root]].bVirtual && (!past[au32Idx[i]].bVirtual))
    {
      u32Root = i;
    }
  }
  for (i = 0u; i < u32MCnt; i++)
  {
    af_lin_disp_ent_st *pstE = &past[au32Idx[i]];
    uint32 u32Ew = (0u != (u32Tf & 1u)) ? pstE->stInfo.stCur.u32Ph : pstE->stInfo.stCur.u32Pw;
    uint32 u32Eh = (0u != (u32Tf & 1u)) ? pstE->stInfo.stCur.u32Pw : pstE->stInfo.stCur.u32Ph;
    pstE->i32RawX = (int32)i32X;
    pstE->i32RawY = (int32)i32Y;
    pstE->dScale = dScale;
    pstE->u32Transform = (uint32)u32Tf;
    pstE->stInfo.bMain = (bPrim && (i == u32Root)) ? DM_TRUE : DM_FALSE;
    pstE->stInfo.bInactive = DM_FALSE;
    pstE->stInfo.u32BoundW = (2u == u32LMode) ? u32Ew : (uint32)llround((double)u32Ew / dScale);
    pstE->stInfo.u32BoundH = (2u == u32LMode) ? u32Eh : (uint32)llround((double)u32Eh / dScale);
    pstE->stInfo.stCur.u32W = pstE->stInfo.u32BoundW;
    pstE->stInfo.stCur.u32H = pstE->stInfo.u32BoundH;
    if (u32MCnt >= 2u)
    {
      pstE->stInfo.bInMirrorSet = DM_TRUE;
      pstE->stInfo.u32MirrorOf = (i == u32Root) ? 0u : past[au32Idx[u32Root]].stInfo.u32Id;
    }
  }
  g_variant_unref(pstMons);
  g_variant_unref(pstProps);
}

uint32 af_lin_disp_parse_state_var(dm_in const void *pvState,
                                   dm_out af_lin_disp_ent_st astOut[AF_DISP_MAX],
                                   dm_out uint32 *pu32Serial, dm_out uint32 *pu32LMode)
{
  guint32 u32Ser = 0u;
  guint32 u32Mode = 1u;
  GVariant *pstMons = NULL;
  GVariant *pstLms = NULL;
  GVariant *pstProps = NULL;
  GVariant *pstLm = NULL;
  GVariantIter stIt;
  uint32 u32Cnt = 0u;
  uint32 i = 0u;
  int32 i32Px = 0;
  int32 i32Py = 0;

  if ((NULL == pvState) || (NULL == astOut))
  {
    return 0u;
  }
  g_variant_get((GVariant *)pvState, "(u@a((ssss)a(siiddada{sv})a{sv})@a(iiduba(ssss)a{sv})@a{sv})",
                &u32Ser, &pstMons, &pstLms, &pstProps);
  (void)g_variant_lookup(pstProps, "layout-mode", "u", &u32Mode);
  af__lin_parse_monitors(pstMons, astOut, &u32Cnt);
  for (i = 0u; i < u32Cnt; i++)
  {
    astOut[i].stInfo.bInactive = DM_TRUE;
  }
  g_variant_iter_init(&stIt, pstLms);
  while (NULL != (pstLm = g_variant_iter_next_value(&stIt)))
  {
    af__lin_apply_logical_entry(astOut, u32Cnt, (uint32)u32Mode, pstLm);
    g_variant_unref(pstLm);
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    if (astOut[i].stInfo.bMain)
    {
      i32Px = astOut[i].i32RawX;
      i32Py = astOut[i].i32RawY;
      break;
    }
  }
  for (i = 0u; i < u32Cnt; i++)
  {
    if (!astOut[i].stInfo.bInactive)
    {
      astOut[i].stInfo.i32X = astOut[i].i32RawX - i32Px;
      astOut[i].stInfo.i32Y = astOut[i].i32RawY - i32Py;
    }
  }
  for (i = 1u; i < u32Cnt; i++)
  {
    if (astOut[i].stInfo.bMain && (0u == astOut[i].stInfo.u32MirrorOf))
    {
      af_lin_disp_ent_st stTmp = astOut[0];
      astOut[0] = astOut[i];
      astOut[i] = stTmp;
      break;
    }
  }
  g_variant_unref(pstMons);
  g_variant_unref(pstLms);
  g_variant_unref(pstProps);
  if (NULL != pu32Serial)
  {
    *pu32Serial = (uint32)u32Ser;
  }
  if (NULL != pu32LMode)
  {
    *pu32LMode = (uint32)u32Mode;
  }
  return u32Cnt;
}

int af_lin_disp_parse_state_for_test(dm_in const void *pvVariant, dm_out af_disp_info_st *pastOut,
                                     dm_in uint32 u32Cap)
{
  af_lin_disp_ent_st astTmp[AF_DISP_MAX];
  uint32 u32Cnt = 0u;
  uint32 u32Ret = 0u;
  uint32 i = 0u;

  if ((NULL == pvVariant) || (NULL == pastOut) || (0u == u32Cap))
  {
    return 0;
  }
  u32Cnt = af_lin_disp_parse_state_var(pvVariant, astTmp, NULL, NULL);
  u32Ret = (u32Cnt < u32Cap) ? u32Cnt : u32Cap;
  for (i = 0u; i < u32Ret; i++)
  {
    pastOut[i] = astTmp[i].stInfo;
  }
  return (int)u32Ret;
}

int af_lin_disp_plan_scale_for_test(dm_in const void *pvVariant, dm_in uint32 u32DispId,
                                    dm_in double dWantScale, dm_out af_lin_lm_rect_st *pastOut,
                                    dm_in uint32 u32Cap)
{
  af_lin_disp_ent_st astCur[AF_DISP_MAX];
  af_lin_lm_plan_st astLms[AF_DISP_MAX];
  uint32 u32LMode = 1u;
  uint32 u32Cnt = 0u;
  uint32 u32LmCnt = 0u;
  uint32 u32Ret = 0u;
  uint32 i = 0u;

  if ((NULL == pvVariant) || (NULL == pastOut) || (0u == u32Cap))
  {
    return 0;
  }
  u32Cnt = af_lin_disp_parse_state_var(pvVariant, astCur, NULL, &u32LMode);
  for (i = 0u; i < u32Cnt; i++)
  {
    if (astCur[i].stInfo.u32Id == u32DispId)
    {
      astCur[i].dScale = af_lin_disp_snap_scale(&astCur[i], astCur[i].acCurModeId, dWantScale);
      break;
    }
  }
  u32LmCnt = af_lin_disp_build_lms(astCur, u32Cnt, u32LMode, astLms);
  u32Ret = (u32LmCnt < u32Cap) ? u32LmCnt : u32Cap;
  for (i = 0u; i < u32Ret; i++)
  {
    pastOut[i].i32X = astLms[i].i32X;
    pastOut[i].i32Y = astLms[i].i32Y;
    pastOut[i].u32W = astLms[i].u32W;
    pastOut[i].u32H = astLms[i].u32H;
    pastOut[i].bPrimary = astLms[i].bPrimary;
  }
  return (int)u32Ret;
}
