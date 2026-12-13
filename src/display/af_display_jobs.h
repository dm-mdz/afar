/**
 * @file af_display_jobs.h
 * @brief DM 投递给主线程的虚屏及布局任务与完成消息（模块内部）。
 */
#ifndef AF_DISPLAY_JOBS_H
#define AF_DISPLAY_JOBS_H

#include "af_display_mode.h"

typedef enum af__disp_main_op
{
  AF_DISP_OP_CREATE = 1,
  AF_DISP_OP_DESTROY = 2,
  AF_DISP_OP_SCALE = 3,
  AF_DISP_OP_LAYOUT = 4
} af__disp_main_op_et;

typedef struct af__disp_main_done
{
  af__disp_main_op_et eOp;
  int iStatus;
  uint32 u32Serial;
  uint32 u32DispId;
  uint64 u64Handle;
  char acKey[16];
  char acSidecarName[65];
  char acErr[128];
} af__disp_main_done_st;

typedef struct af__disp_scale_job
{
  af_display_ops_st stOps;
  af_scale_preset_st astP[AF_SCALE_COUNT];
  char acSidecarName[65];
  char acKey[16];
  uint32 aau32Extra[16][2];
  uint32 u32ExtraCnt;
  uint32 u32ScId;
  bool_t bMirror;
  uint32 u32VdDispId;
  uint64 u64VdHandle;
  uint32 u32VdSerial;
} af__disp_scale_job_st;

typedef struct af__disp_create_job
{
  int (*pfVdCreate)(dm_in uint32, dm_in uint32, dm_in uint32, dm_in const af_vd_mode_req_st *,
                    dm_in uint32, dm_out uint32 *, dm_out uint64 *);
  uint32 u32Serial;
  uint32 u32MaxPw;
  uint32 u32MaxPh;
  uint32 u32Count;
  af_vd_mode_req_st astModes[AF_VD_MODES_MAX];
} af__disp_create_job_st;

typedef struct af__disp_destroy_job
{
  void (*pfVdDestroy)(dm_in uint64);
  void (*pfVdDestroyAll)(void);
  uint64 u64Handle;
  bool_t bDestroyAll;
} af__disp_destroy_job_st;

typedef struct af__disp_layout_job
{
  int (*pfDispApplyLayout)(dm_in const af_plat_disp_origin_st *, dm_in uint32);
  uint32 (*pfDispOnline)(af_disp_info_st *, uint32);
  af_mode_topology_st before;
  uint32 u32Count;
  af_plat_disp_origin_st astOrigins[AF_DISP_MAX * 2];
} af__disp_layout_job_st;

void af__disp_main_create_job(dm_io void *pvCtx);
void af__disp_main_destroy_job(dm_io void *pvCtx);
void af__disp_main_scale_job(dm_io void *pvCtx);
void af__disp_main_layout_job(dm_io void *pvCtx);
#endif
