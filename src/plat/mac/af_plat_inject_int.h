/**
 ******************************************************************************
 * @file    af_plat_inject_int.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   macOS 注入子模块内部诊断共享头（仅 src/plat/mac/ 使用，纯 C）。
 ******************************************************************************
 */
#ifndef AF_PLAT_INJECT_INT_H
#define AF_PLAT_INJECT_INT_H

#include <dm/type.h>
#include "plat/af_mac_touch_fsm.h"

#ifdef __cplusplus
extern "C"
{
#endif

typedef struct af_mac_synth_ev_info
{
  uint16 u16Vk;
  bool_t bDown;
  bool_t bFlagsChanged;
  bool_t bPrivateSrc;
  uint32 u32Tap;
  uint64 u64Flags;
  bool_t bMouseMove;
  double dX;
  double dY;
} af_mac_synth_ev_info_st;

typedef struct af_mac_touch_probe_meta
{
  uint32 u32OverlayHitCnt;
  bool_t bAxPenetrated;
  bool_t bAxPermDenied;
} af_mac_touch_probe_meta_st;

typedef enum af_mac_ptr_ev_kind
{
  AF_MAC_PTR_EV_MOUSE = 1,
  AF_MAC_PTR_EV_DRAG = 2,
  AF_MAC_PTR_EV_SCROLL = 3,
  AF_MAC_PTR_EV_TABLET_PROX = 4,
  AF_MAC_PTR_EV_PENCIL = 5
} af_mac_ptr_ev_kind_et;

typedef struct af_mac_ptr_ev_info
{
  af_mac_ptr_ev_kind_et eKind;
  uint32 u32CgType;
  int32 i32SrcStateId;
  bool_t bNonNullSrc;
  uint32 u32Tap;
  uint64 u64Flags;
  double dX;
  double dY;
  int32 i32Dx;
  int32 i32Dy;
  int64 i64Phase;
  int64 i64MomPhase;
} af_mac_ptr_ev_info_st;

typedef void (*af_mac_synth_ev_hook_fn)(dm_in const af_mac_synth_ev_info_st *pstInfo);
typedef void (*af_mac_ptr_ev_hook_fn)(dm_in const af_mac_ptr_ev_info_st *pstInfo);

void *af_mac_hid_event_source(void);
uint64 af_mac_hid_flags_state(void);
void af_mac_ptr_post_hid(dm_in void *pvSrc, dm_in void *pvEv,
                         dm_in af_mac_ptr_ev_kind_et eKind);
void af_mac_inject_set_ptr_hook(dm_in af_mac_ptr_ev_hook_fn pfHook);
void af_mac_inject_set_hid_flags_override(dm_in bool_t bEnable, dm_in uint64 u64Flags);

void af_mac_inj_inc_key(void);
void af_mac_inj_note_fail(dm_in const char *pcOp);
void af_mac_inj_check_ax(void);
void af_mac_post_cmd_key_repeat(dm_in uint16 u16Vk, dm_in int32 i32Cnt);
void af_mac_post_zoom(dm_in double dX, dm_in double dY, dm_in int32 i32Steps);
void af_mac_touch_probe_target(dm_in double dX, dm_in double dY,
                               dm_io af_mac_touch_ev_st *pstEv, dm_in bool_t bL3Trace,
                               dm_out af_mac_touch_probe_meta_st *pstMeta);
void af_mac_inject_set_synth_hook(dm_in af_mac_synth_ev_hook_fn pfHook);
void af_mac_inject_set_phys_mod_override(dm_in bool_t bEnable, dm_in uint8 u8Mask);

#ifdef __cplusplus
}
#endif

#endif /* AF_PLAT_INJECT_INT_H */
