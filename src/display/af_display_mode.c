/**
 * @file af_display_mode.c
 * @brief 解析在线显示组，生成并核对仅作用于目标屏的模式事务。
 */
#include "af_display_mode.h"

#include <stdio.h>
#include <string.h>

static const af_disp_info_st *screen_by_id(const af_disp_info_st *screens, uint32 count, uint32 id)
{
  for (uint32 i = 0; id && i < count; ++i)
  {
    if (screens[i].u32Id == id)
    {
      return &screens[i];
    }
  }
  return NULL;
}

uint32 af_mode_direct_source(const af_disp_info_st *screens, uint32 count, uint32 vd)
{
  const af_disp_info_st *target = screen_by_id(screens, count, vd);
  if (!target)
  {
    return 0u;
  }
  if (!target->u32MirrorOf)
  {
    return (!target->bInactive && target->bHasCur && (target->u32BoundW > 0u) &&
            (target->u32BoundH > 0u))
               ? vd
               : 0u;
  }
  const af_disp_info_st *root = screen_by_id(screens, count, target->u32MirrorOf);
  if (!root || root->bInactive || root->u32MirrorOf || (!root->bHasCur) ||
      (0u == root->u32BoundW) || (0u == root->u32BoundH) ||
      AF_DISP_PHYSICAL != af_disp_classify(DM_FALSE, root->u32Vendor, root->u32Model))
  {
    return 0u;
  }
  return root->u32Id;
}

static af_layout_item_st *item_by_id(af_layout_snap_st *snap, uint32 id)
{
  for (uint32 i = 0; i < snap->u32Count; ++i)
  {
    if (snap->astItems[i].u32DispId == id)
    {
      return &snap->astItems[i];
    }
  }
  return NULL;
}

typedef struct af_mode_pair
{
  uint32 target;
  uint32 companion; /* 内部 SC→VD，或本次平铺后的同源 SC */
} af_mode_pair_st;

void af_mode_link_items(const af_disp_info_st *screens, uint32 count, af_layout_snap_st *snap)
{
  for (uint32 i = 0; i < snap->u32Count; ++i)
  {
    af_layout_item_st *item = &snap->astItems[i];
    const af_disp_info_st *d = screen_by_id(screens, count, item->u32DispId);
    const af_layout_item_st *root = d ? item_by_id(snap, d->u32MirrorOf) : NULL;
    snprintf(item->acMirrorOfKey, sizeof(item->acMirrorOfKey), "%s", root ? root->acKey : "");
  }
}

static bool_t active_or_mirrored(const af_disp_info_st *d)
{
  return !d->bInactive || d->u32MirrorOf || d->bInMirrorSet;
}

static af_mode_pair_st mode_pair(const af_mode_topology_st *t)
{
  const af_disp_info_st *sc = NULL;
  const af_disp_info_st *vd = screen_by_id(t->screens, t->count, t->vd);
  bool_t direct = !strcmp(t->session, "direct");
  af_mode_pair_st pair = {0};
  for (uint32 i = 0; i < t->count; ++i)
  {
    const af_disp_info_st *d = &t->screens[i];
    if (!active_or_mirrored(d) || d == vd ||
        af_disp_classify(DM_FALSE, d->u32Vendor, d->u32Model) != AF_DISP_SIDECAR)
    {
      continue;
    }
    if (sc)
    {
      return pair;
    } /* 无法确定是哪台 iPad */
    sc = d;
  }
  if (direct && (!vd || !active_or_mirrored(vd)))
  {
    return pair;
  }
  if (!sc && !direct)
  {
    return pair;
  } /* 未连接的保活 VD */
  if (vd && sc &&
      (sc->u32MirrorOf == vd->u32Id || (vd->u32MirrorOf && vd->u32MirrorOf == sc->u32MirrorOf)))
  {
    pair.target = vd->u32Id;
    pair.companion = sc->u32Id;
  }
  else
  {
    pair.target = direct ? vd->u32Id : sc->u32Id;
  }
  return pair;
}

static af_layout_item_st *resolve_ipad(const af_mode_topology_st *t, af_layout_snap_st *snap,
                                       const af_disp_info_st *target)
{
  af_layout_item_st *ipad = NULL;
  for (uint32 i = 0; i < snap->u32Count; ++i)
  {
    if (snap->astItems[i].eRole == AF_LROLE_IPAD)
    {
      ipad = &snap->astItems[i];
    }
    for (uint32 j = 0; j < i; ++j)
    {
      if (!strcmp(snap->astItems[i].acKey, snap->astItems[j].acKey))
      {
        return NULL;
      }
    }
  }
  if (ipad && target && ipad->u32DispId != target->u32Id)
  {
    ipad->acMirrorOfKey[0] = '\0';
    ipad->u32DispId = target->u32Id;
    ipad->bMain = target->bMain;
    ipad->i32X = target->i32X;
    ipad->i32Y = target->i32Y;
    ipad->u32W = target->u32BoundW;
    ipad->u32H = target->u32BoundH;
    if (*target->acName)
    {
      snprintf(ipad->acName, sizeof(ipad->acName), "%s", target->acName);
    }
    af_mode_link_items(t->screens, t->count, snap);
  }
  return ipad;
}

/* 统计方向时一并核对每条从属边。截断、缺根或嵌套的拓扑都不能据此提交事务。 */
static bool_t count_sources(const af_mode_topology_st *t, af_layout_snap_st *snap,
                            af_mode_pair_st pair, uint32 *sources, uint32 *reverseFollowers)
{
  for (uint32 i = 0; i < t->count; ++i)
  {
    const af_disp_info_st *d = &t->screens[i];
    af_layout_item_st *item = item_by_id(snap, d->u32Id);
    if (!active_or_mirrored(d))
    {
      continue;
    }
    if (!item && af_disp_classify(t->vd == d->u32Id, d->u32Vendor, d->u32Model) == AF_DISP_PHYSICAL)
    {
      return DM_FALSE;
    } /* 逻辑列表放不下这组设备 */
    if (!d->u32MirrorOf)
    {
      if (item && item->eRole != AF_LROLE_IPAD && !d->bInactive)
      {
        ++*sources;
      }
      if (d->bInMirrorSet)
      {
        uint32 j = 0;
        while (j < t->count && t->screens[j].u32MirrorOf != d->u32Id)
        {
          ++j;
        }
        if (j == t->count)
        {
          return DM_FALSE;
        }
      }
      continue;
    }
    const af_disp_info_st *root = screen_by_id(t->screens, t->count, d->u32MirrorOf);
    if (!root || root->u32MirrorOf || root->bInactive)
    {
      return DM_FALSE;
    }
    if (root->u32Id == pair.target && d->u32Id != pair.companion)
    {
      if (item && item->eRole != AF_LROLE_IPAD)
      {
        ++*reverseFollowers;
      }
      else
      {
        return DM_FALSE;
      }
    }
    af_layout_item_st *rootItem = item_by_id(snap, root->u32Id);
    if (d->u32Id == pair.target && (!rootItem || rootItem->eRole == AF_LROLE_IPAD))
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

void af_mode_describe(const af_mode_topology_st *t, af_layout_snap_st *snap)
{
  af_mode_pair_st pair = mode_pair(t);
  const af_disp_info_st *target = screen_by_id(t->screens, t->count, pair.target);
  af_layout_item_st *ipad = resolve_ipad(t, snap, target);
  uint32 sources = 0, reverseFollowers = 0;
  snprintf(snap->acDisplayMode, sizeof(snap->acDisplayMode), "unavailable");
  snap->acSourceKey[0] = '\0';
  snap->bCanExtend = snap->bCanMirror = DM_FALSE;
  if (!target || !ipad || (!target->u32MirrorOf && target->bInactive) || t->count >= AF_DISP_MAX ||
      !count_sources(t, snap, pair, &sources, &reverseFollowers))
  {
    return;
  }
  if (reverseFollowers)
  {
    if (reverseFollowers == 1 && !target->u32MirrorOf)
    {
      snprintf(snap->acDisplayMode, sizeof(snap->acDisplayMode), "mirror");
      snprintf(snap->acSourceKey, sizeof(snap->acSourceKey), "%s", ipad->acKey);
      snap->bCanExtend = DM_TRUE;
    }
    return;
  }
  if (!sources)
  {
    return;
  }
  snprintf(snap->acDisplayMode, sizeof(snap->acDisplayMode), "%s",
           target->u32MirrorOf ? "mirror" : "extend");
  snprintf(snap->acSourceKey, sizeof(snap->acSourceKey), "%s", ipad->acMirrorOfKey);
  snap->bCanExtend = snap->bCanMirror = DM_TRUE;
}

bool_t af_mode_same_devices(const af_mode_topology_st *a, const af_mode_topology_st *b)
{
  if (a->count != b->count || a->vd != b->vd || strcmp(a->device, b->device) ||
      strcmp(a->session, b->session))
  {
    return DM_FALSE;
  }
  for (uint32 i = 0; i < a->count; ++i)
  {
    const af_disp_info_st *x = &a->screens[i];
    const af_disp_info_st *y = screen_by_id(b->screens, b->count, x->u32Id);
    if (!y || y->u32Vendor != x->u32Vendor || y->u32Model != x->u32Model ||
        y->u32Serial != x->u32Serial || y->u32UnitNum != x->u32UnitNum ||
        memcmp(y->au8Uuid, x->au8Uuid, sizeof(x->au8Uuid)))
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

bool_t af_mode_topology_matches(const af_mode_topology_st *a, const af_mode_topology_st *b,
                                bool_t positions)
{
  if (!af_mode_same_devices(a, b))
  {
    return DM_FALSE;
  }
  for (uint32 i = 0; i < a->count; ++i)
  {
    const af_disp_info_st *x = &a->screens[i];
    const af_disp_info_st *y = screen_by_id(b->screens, b->count, x->u32Id);
    if (x->u32MirrorOf != y->u32MirrorOf)
    {
      return DM_FALSE;
    }
    if (positions && (active_or_mirrored(x) != active_or_mirrored(y) || x->bMain != y->bMain ||
                      (!x->u32MirrorOf && (x->i32X != y->i32X || x->i32Y != y->i32Y))))
    {
      return DM_FALSE;
    }
  }
  return DM_TRUE;
}

static uint32 select_source(const af_mode_topology_st *t, const af_layout_snap_st *snap,
                            const char *key)
{
  uint32 candidate = 0;
  bool_t ambiguous = DM_FALSE;
  for (uint32 i = 0; i < snap->u32Count; ++i)
  {
    const af_layout_item_st *item = &snap->astItems[i];
    if (item->eRole == AF_LROLE_IPAD)
    {
      continue;
    }
    const af_disp_info_st *d = screen_by_id(t->screens, t->count, item->u32DispId);
    if (!d || !active_or_mirrored(d))
    {
      continue;
    }
    uint32 id = d->u32MirrorOf ? d->u32MirrorOf : d->u32Id;
    const af_disp_info_st *root = screen_by_id(t->screens, t->count, id);
    if (!root || root->u32MirrorOf || root->bInactive ||
        af_disp_classify(root->u32Id == t->vd, root->u32Vendor, root->u32Model) != AF_DISP_PHYSICAL)
    {
      continue;
    }
    if (*key)
    {
      if (!strcmp(key, item->acKey))
      {
        return id;
      }
      continue;
    }
    if (item->bMain)
    {
      return id;
    }
    if (candidate && candidate != id)
    {
      ambiguous = DM_TRUE;
    }
    candidate = id;
  }
  return ambiguous ? 0 : candidate;
}

static void set_parent(af_mode_plan_st *plan, uint32 id, uint32 parent)
{
  for (uint32 i = 0; i < plan->expected.count; ++i)
  {
    af_disp_info_st *d = &plan->expected.screens[i];
    if (d->u32Id != id || d->u32MirrorOf == parent)
    {
      continue;
    }
    plan->ops[plan->count++] =
        (af_plat_disp_origin_st){.u32DispId = id, .u32MirrorOf = parent, .bUnmirror = !parent};
    d->u32MirrorOf = parent;
    return;
  }
}

static int restore_layout(const af_mode_topology_st *t, const af_mode_topology_st *saved,
                          af_mode_plan_st *plan);

int af_mode_prepare(const af_mode_topology_st *t, const af_layout_snap_st *snap,
                    const af_mode_topology_st *saved, af_mode_request_st request,
                    af_mode_plan_st *plan)
{
  bool_t mirror = request.mirror;
  if (mirror ? !snap->bCanMirror : !snap->bCanExtend)
  {
    return DM_INVALID;
  }
  memset(plan, 0, sizeof(*plan));
  plan->before = plan->expected = *t;
  plan->mirror = mirror;
  af_mode_pair_st pair = mode_pair(t);
  if (saved && !af_mode_same_devices(saved, t))
  {
    return DM_INVALID;
  }
  if (mirror)
  {
    uint32 source = select_source(t, snap, request.sourceKey);
    if (!source)
    {
      return DM_INVALID;
    }
    /* 先把 Sidecar 从 VD 移到最终来源，不构建 macOS 不支持的嵌套镜像。 */
    if (saved)
    {
      pair = mode_pair(saved);
    }
    if (!saved && pair.companion && !strcmp(snap->acDisplayMode, "mirror"))
    {
      if (strcmp(t->session, "direct"))
      {
        pair.target = pair.companion;
      }
      pair.companion = 0;
    }
    set_parent(plan, pair.companion, source);
    set_parent(plan, pair.target, source);
    return DM_SUCCESS;
  }
  if (saved)
  {
    return restore_layout(t, saved, plan);
  }
  if (!strcmp(snap->acDisplayMode, "extend"))
  {
    return DM_SUCCESS;
  }
  if (!strcmp(snap->acSourceKey, "ipad"))
  {
    for (uint32 i = 0; i < snap->u32Count; ++i)
    {
      const af_layout_item_st *item = &snap->astItems[i];
      if (item->eRole != AF_LROLE_IPAD && !strcmp(item->acMirrorOfKey, "ipad"))
      {
        set_parent(plan, item->u32DispId, 0);
        return DM_SUCCESS;
      }
    }
    return DM_INVALID;
  }
  /* 无本次快照时不推断另一从屏原本属于谁。 */
  uint32 target = pair.companion && strcmp(t->session, "direct") ? pair.companion : pair.target;
  set_parent(plan, target, 0);
  return DM_SUCCESS;
}

static int restore_layout(const af_mode_topology_st *t, const af_mode_topology_st *saved,
                          af_mode_plan_st *plan)
{
  /* 只还原原属于本次目标的边。无关镜像已被外部改动时拒绝整笔事务。 */
  af_mode_pair_st pair = mode_pair(t);
  af_mode_pair_st original = mode_pair(saved);
  if (original.target != pair.target && original.target != pair.companion)
  {
    return DM_INVALID;
  }
  const af_disp_info_st *origTarget = screen_by_id(saved->screens, saved->count, original.target);
  if (!origTarget)
  {
    return DM_INVALID;
  }
  for (uint32 i = 0; i < saved->count; ++i)
  {
    const af_disp_info_st *d = &saved->screens[i];
    const af_disp_info_st *current = screen_by_id(t->screens, t->count, d->u32Id);
    if (d->u32Id != original.target && d->u32Id != original.companion &&
        d->u32MirrorOf != current->u32MirrorOf)
    {
      return DM_INVALID;
    }
  }
  set_parent(plan, original.target, 0);
  if (original.companion)
  {
    set_parent(plan, original.companion, original.target);
  }
  /* 来源解除后，原主屏先归零；CG 可能重定位整片桌面，随后定下其他根的绝对原点。 */
  for (int main = 1; main >= 0; --main)
  {
    for (uint32 i = 0; i < saved->count; ++i)
    {
      const af_disp_info_st *d = &saved->screens[i];
      if (d->u32MirrorOf || d->bInactive || !!d->bMain != main)
      {
        continue;
      }
      const af_disp_info_st *current = screen_by_id(t->screens, t->count, d->u32Id);
      if (!origTarget->bMain && d->u32Id != original.target && current->bMain == d->bMain &&
          current->i32X == d->i32X && current->i32Y == d->i32Y)
      {
        continue;
      }
      plan->ops[plan->count++] = (af_plat_disp_origin_st){
          .u32DispId = d->u32Id, .bSetOrigin = DM_TRUE, .i32X = d->i32X, .i32Y = d->i32Y};
    }
  }
  plan->expected = *saved;
  plan->restore = DM_TRUE;
  return DM_SUCCESS;
}

bool_t af_mode_verify(const af_mode_plan_st *plan, const af_mode_topology_st *live)
{
  if (!af_mode_topology_matches(&plan->expected, live, plan->restore))
  {
    return DM_FALSE;
  }
  if (plan->restore)
  {
    return DM_TRUE;
  }
  /* 镜像原主屏会使整个桌面换原点。仍独立的根只准一起平移。 */
  bool_t anchored = DM_FALSE;
  int64 dx = 0, dy = 0;
  for (uint32 i = 0; i < plan->before.count; ++i)
  {
    const af_disp_info_st *old = &plan->before.screens[i];
    const af_disp_info_st *now = screen_by_id(live->screens, live->count, old->u32Id);
    if (old->bInactive || old->u32MirrorOf || now->u32MirrorOf)
    {
      continue;
    }
    int64 shiftX = (int64)now->i32X - old->i32X, shiftY = (int64)now->i32Y - old->i32Y;
    if (old->bMain && (!now->bMain || shiftX || shiftY))
    {
      return DM_FALSE;
    }
    if (anchored && (shiftX != dx || shiftY != dy))
    {
      return DM_FALSE;
    }
    anchored = DM_TRUE;
    dx = shiftX;
    dy = shiftY;
  }
  return DM_TRUE;
}

/* ============================ 逻辑屏单槽归并 ============================ */

static bool_t af__disp_is_offline(dm_in const af_disp_info_st *pstD)
{
  return (pstD->bInactive && (!pstD->bInMirrorSet) && (0u == pstD->u32MirrorOf)) ? DM_TRUE
                                                                                : DM_FALSE;
}

static bool_t af__has_dup_phys_id(dm_in const af_disp_info_st *pastOnline, dm_in uint32 u32OnlineCnt,
                                  dm_in uint32 u32OurVdId, dm_in const af_disp_info_st *pstSelf)
{
  uint32 u32Hits = 0u, i = 0u;
  for (i = 0u; i < u32OnlineCnt; i++)
  {
    bool_t bOurs = (0u != u32OurVdId) && (pastOnline[i].u32Id == u32OurVdId);
    if (af__disp_is_offline(&pastOnline[i])) { continue; }
    if (AF_DISP_PHYSICAL != af_disp_classify(bOurs, pastOnline[i].u32Vendor, pastOnline[i].u32Model)) { continue; }
    if ((pastOnline[i].u32Vendor == pstSelf->u32Vendor) && (pastOnline[i].u32Model == pstSelf->u32Model) &&
        (pastOnline[i].u32Serial == pstSelf->u32Serial)) { u32Hits++; }
  }
  return (u32Hits > 1u) ? DM_TRUE : DM_FALSE;
}

static void af__fill_logical_item(dm_out af_layout_item_st *pstDst, dm_in const af_disp_info_st *pstSrc,
                                  dm_in af_disp_role_et eRole, dm_in const char *pcKey,
                                  dm_in const char *pcFallbackName)
{
  memset(pstDst, 0, sizeof(*pstDst));
  pstDst->u32DispId = pstSrc->u32Id;
  snprintf(pstDst->acKey, sizeof(pstDst->acKey), "%s", pcKey);
  if ('\0' != pstSrc->acName[0]) { snprintf(pstDst->acName, sizeof(pstDst->acName), "%s", pstSrc->acName); }
  else if ((NULL != pcFallbackName) && ('\0' != pcFallbackName[0])) { snprintf(pstDst->acName, sizeof(pstDst->acName), "%s", pcFallbackName); }
  else if (AF_LROLE_BUILTIN == eRole) { snprintf(pstDst->acName, sizeof(pstDst->acName), "Built-in Display"); }
  else if (AF_LROLE_IPAD == eRole) { snprintf(pstDst->acName, sizeof(pstDst->acName), "iPad"); }
  else { snprintf(pstDst->acName, sizeof(pstDst->acName), "Display %u", (unsigned)pstSrc->u32Id); }
  pstDst->eRole = eRole;
  pstDst->i32X = pstSrc->i32X; pstDst->i32Y = pstSrc->i32Y;
  pstDst->u32W = (pstSrc->u32BoundW > 0u) ? pstSrc->u32BoundW : (pstSrc->bHasCur ? pstSrc->stCur.u32W : 0u);
  pstDst->u32H = (pstSrc->u32BoundH > 0u) ? pstSrc->u32BoundH : (pstSrc->bHasCur ? pstSrc->stCur.u32H : 0u);
  pstDst->bMain = pstSrc->bMain;
}

uint32 af_disp_layout_build_logical(dm_in const af_disp_info_st *pastOnline, dm_in uint32 u32OnlineCnt,
                                    dm_in uint32 u32OurVdId, dm_in const char *pcIpadId,
                                    dm_out af_layout_snap_st *pstOut)
{
  const af_disp_info_st *pstVd = NULL, *pstSc = NULL, *pstIpad = NULL;
  uint32 i = 0u;

  if (NULL == pstOut) { return 0u; }
  memset(pstOut, 0, sizeof(*pstOut));
  for (i = 0u; (NULL != pastOnline) && (i < u32OnlineCnt); i++)
  {
    bool_t bOurs = (0u != u32OurVdId) && (pastOnline[i].u32Id == u32OurVdId);
    af_disp_kind_et eK = af_disp_classify(bOurs, pastOnline[i].u32Vendor, pastOnline[i].u32Model);
    if (af__disp_is_offline(&pastOnline[i]) || (AF_DISP_OTHER == eK)) { continue; }
    if (AF_DISP_OURS == eK) { pstVd = &pastOnline[i]; }
    else if (AF_DISP_SIDECAR == eK) { pstSc = &pastOnline[i]; }
    else if (AF_DISP_PHYSICAL == eK)
    {
      char acKey[64];
      af_disp_role_et eRole = pastOnline[i].bBuiltin ? AF_LROLE_BUILTIN : AF_LROLE_PHYSICAL;
      if (pastOnline[i].bInMirrorSet || (0u != pastOnline[i].u32MirrorOf)) { pstOut->bMirrored = DM_TRUE; }
      if (pstOut->u32Count >= AF_LAYOUT_MAX) { continue; }
      if ((0u == pastOnline[i].u32Serial) && af__has_dup_phys_id(pastOnline, u32OnlineCnt, u32OurVdId, &pastOnline[i]))
      {
        snprintf(acKey, sizeof(acKey), "phys:%u-%u-0-u%u", (unsigned)pastOnline[i].u32Vendor,
                 (unsigned)pastOnline[i].u32Model, (unsigned)pastOnline[i].u32UnitNum);
      }
      else
      {
        snprintf(acKey, sizeof(acKey), "phys:%u-%u-%u", (unsigned)pastOnline[i].u32Vendor,
                 (unsigned)pastOnline[i].u32Model, (unsigned)pastOnline[i].u32Serial);
      }
      af__fill_logical_item(&pstOut->astItems[pstOut->u32Count++], &pastOnline[i], eRole, acKey, NULL);
    }
  }
  pstIpad = (NULL != pstVd) ? pstVd : pstSc;
  if (NULL != pstIpad)
  {
    if ((0u != pstIpad->u32MirrorOf) && ((0u == u32OurVdId) || (pstIpad->u32MirrorOf != u32OurVdId)))
    {
      pstOut->bMirrored = DM_TRUE;
    }
    if (pstOut->u32Count < AF_LAYOUT_MAX)
    {
      af__fill_logical_item(&pstOut->astItems[pstOut->u32Count++], pstIpad, AF_LROLE_IPAD, "ipad", pcIpadId);
    }
  }
  af_disp_layout_combo_key(pstOut->astItems, pstOut->u32Count, pcIpadId, pstOut->acComboKey, sizeof(pstOut->acComboKey));
  af_mode_link_items(pastOnline, u32OnlineCnt, pstOut);
  return pstOut->u32Count;
}
