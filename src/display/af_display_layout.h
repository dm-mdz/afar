/**
 ******************************************************************************
 * @file    af_display_layout.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   服务层 af_display（ModID 17）双屏并存、逻辑屏归并、几何归一化与布局管理契约（AF-002）。
 ******************************************************************************
 */
#ifndef AF_DISPLAY_LAYOUT_H
#define AF_DISPLAY_LAYOUT_H

#include <dm/type.h>
#include <stddef.h>
#include "../af_store.h"
#include "../af_ui_ipc.h"
#include "../plat/af_plat.h"

#ifdef __cplusplus
extern "C"
{
#endif

#ifndef AF_LAYOUT_MAX
#define AF_LAYOUT_MAX 8u
#endif
#ifndef AF_LAYOUT_SAVE_MAX
#define AF_LAYOUT_SAVE_MAX 16u
#endif
#define AF_LAYOUT_SNAP_PT 32
#define AF_LAYOUT_MIN_OVERLAP 80

typedef enum af_disp_role
{
  AF_LROLE_PHYSICAL = 0,
  AF_LROLE_BUILTIN,
  AF_LROLE_IPAD
} af_disp_role_et;

typedef struct af_layout_item
{
  uint32 u32DispId;
  char acKey[64]; /* "phys:v-m-s[-uN]" 或固定 "ipad" */
  char acName[65];
  af_disp_role_et eRole;
  int32 i32X;
  int32 i32Y;
  uint32 u32W;
  uint32 u32H;
  bool_t bMain;
  char acMirrorOfKey[64];
} af_layout_item_st;

typedef struct af_layout_snap
{
  uint32 u32Gen;
  char acComboKey[24];
  char acMode[16]; /* "direct" | "sidecar" | "idle" */
  bool_t bMirrored;
  bool_t bCanUndo;
  uint32 u32Count;
  af_layout_item_st astItems[AF_LAYOUT_MAX];
  char acDisplayMode[16];
  char acSourceKey[64];
  int iModeError;
  bool_t bCanMirror;
  bool_t bCanExtend;
} af_layout_snap_st;

typedef struct af_layout_apply_req
{
  char acMainKey[64];
  bool_t bUnmirror;
  bool_t bMirror;
  uint32 u32Count; /* 0 = 仅切主屏、仅解镜像或仅镜像 */
  af_layout_item_st astItems[AF_LAYOUT_MAX];
} af_layout_apply_req_st;

typedef void (*af_layout_done_cb)(dm_in int iStatus, dm_in const af_layout_snap_st *pstAfter,
                                  dm_io void *pvCtx);

/* 纯 C 几何归一化、逻辑屏归并与持久化辅助（零 Apple/CoreGraphics 依赖，可独立单测） */
int af_disp_layout_normalize(dm_io af_layout_item_st *pastItems, dm_in uint32 u32Count,
                             dm_in const char *pcAnchorKey);
bool_t af_disp_layout_preserve_exact(dm_io af_layout_item_st *pastItems, dm_in uint32 u32Count);
bool_t af_disp_layout_items_match(dm_in const af_layout_snap_st *pstA,
                                  dm_in const af_layout_snap_st *pstB);
const char *af_disp_layout_main_key(dm_in const af_layout_snap_st *pstSnap);
uint32 af_disp_layout_build_logical(dm_in const af_disp_info_st *pastOnline,
                                    dm_in uint32 u32OnlineCnt, dm_in uint32 u32OurVdId,
                                    dm_in const char *pcIpadId, dm_out af_layout_snap_st *pstOut);
void af_disp_layout_combo_key(dm_in const af_layout_item_st *pastItems, dm_in uint32 u32Count,
                              dm_in const char *pcIpadId, dm_out char *pcOut,
                              dm_in size_t uOutCap);
uint64 af_disp_layout_topo_hash(dm_in const af_layout_snap_st *pstSnap);
bool_t af_disp_layout_needs_realign(dm_in const af_layout_snap_st *pstSnap);
int af_disp_layout_prepare_apply(dm_in const af_layout_snap_st *pstCur,
                                 dm_in const af_layout_apply_req_st *pstReq,
                                 dm_out af_layout_snap_st *pstTarget,
                                 dm_out af_plat_disp_origin_st *pastOrigins,
                                 dm_out uint32 *pu32OriginCnt);
const af_layout_save_entry_st *af_disp_layout_store_find(dm_in const af_state_st *pstState,
                                                         dm_in const char *pcComboKey);
void af_disp_layout_store_upsert(dm_io af_state_st *pstState,
                                 dm_in const af_layout_save_entry_st *pstEntry);
const char *af_disp_layout_role_str(dm_in af_disp_role_et eRole);
const char *af_disp_layout_ipad_side(dm_in const af_layout_snap_st *pstSnap);
int af_disp_layout_to_json(dm_in const af_layout_snap_st *pstSnap, dm_out char *pcBuf,
                           dm_in size_t uCap);

/* DM 线程业务接口 */
void af_display_get_layout_snap(dm_out af_layout_snap_st *pstOut);
int af_display_apply_layout_async(dm_in const af_layout_apply_req_st *pstReq,
                                  dm_in af_layout_done_cb pfDone, dm_io void *pvCtx);
void af_display_set_layout_ui_cb(dm_in af_layout_push_cb pfCb);

#ifdef __cplusplus
}
#endif

#endif /* AF_DISPLAY_LAYOUT_H */
