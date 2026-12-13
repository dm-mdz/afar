/**
 * @file af_display_mode.h
 * @brief 在线镜像拓扑、目标事务与回读契约。
 */
#ifndef AF_DISPLAY_MODE_H
#define AF_DISPLAY_MODE_H

#include "af_display.h"

/* 原始在线拓扑保留逻辑 iPad 后面被折叠的 Sidecar 从屏。 */
typedef struct af_mode_topology
{
  af_disp_info_st screens[AF_DISP_MAX];
  uint32 count;
  uint32 vd;
  char session[16];
  char device[65];
} af_mode_topology_st;

typedef struct af_mode_plan
{
  af_mode_topology_st before;
  af_mode_topology_st expected;
  af_plat_disp_origin_st ops[AF_DISP_MAX * 2];
  uint32 count;
  bool_t restore;
  bool_t mirror;
} af_mode_plan_st;

typedef struct af_mode_request
{
  bool_t mirror;
  const char *sourceKey;
} af_mode_request_st;

uint32 af_mode_direct_source(dm_in const af_disp_info_st *screens, dm_in uint32 count,
                             dm_in uint32 vd);
void af_mode_describe(dm_in const af_mode_topology_st *topo, dm_io af_layout_snap_st *snap);
void af_mode_link_items(dm_in const af_disp_info_st *screens, dm_in uint32 count,
                        dm_io af_layout_snap_st *snap);
int af_mode_prepare(dm_in const af_mode_topology_st *topo, dm_in const af_layout_snap_st *snap,
                    dm_in const af_mode_topology_st *saved, dm_in af_mode_request_st request,
                    dm_out af_mode_plan_st *plan);
bool_t af_mode_topology_matches(dm_in const af_mode_topology_st *expected,
                                dm_in const af_mode_topology_st *live, dm_in bool_t positions);
bool_t af_mode_same_devices(dm_in const af_mode_topology_st *a, dm_in const af_mode_topology_st *b);
bool_t af_mode_verify(dm_in const af_mode_plan_st *plan, dm_in const af_mode_topology_st *live);

#endif
