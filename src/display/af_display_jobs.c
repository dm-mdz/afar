/**
 * @file af_display_jobs.c
 * @brief 执行主线程显示事务，归还任务内存并向 DM 回报原始结果。
 */
#include "af_display_jobs.h"
#include "../af_modules.h"
#include <dm.h>
#include <dm/link.h>
#include <stdio.h>
#include <string.h>

void af__disp_main_create_job(dm_io void *pvCtx)
{
  af__disp_create_job_st *pstJob = (af__disp_create_job_st *)pvCtx;
  af__disp_main_done_st stDone;
  memset(&stDone, 0, sizeof(stDone));
  stDone.eOp = AF_DISP_OP_CREATE; stDone.u32Serial = pstJob->u32Serial;
  stDone.iStatus = pstJob->pfVdCreate(pstJob->u32Serial, pstJob->u32MaxPw, pstJob->u32MaxPh,
                                      pstJob->astModes, pstJob->u32Count, &stDone.u32DispId, &stDone.u64Handle);
  dm_free_tag(pstJob);
  (void)dm_queue_post_async(AF_LINK_DISP_MAIN_DONE, &stDone, (uint32)sizeof(stDone));
}

void af__disp_main_destroy_job(dm_io void *pvCtx)
{
  af__disp_destroy_job_st *pstJob = (af__disp_destroy_job_st *)pvCtx;
  af__disp_main_done_st stDone;
  memset(&stDone, 0, sizeof(stDone));
  stDone.eOp = AF_DISP_OP_DESTROY; stDone.iStatus = DM_SUCCESS; stDone.u64Handle = pstJob->u64Handle;
  if ((0u != pstJob->u64Handle) && (NULL != pstJob->pfVdDestroy)) { pstJob->pfVdDestroy(pstJob->u64Handle); }
  if (pstJob->bDestroyAll && (NULL != pstJob->pfVdDestroyAll)) { pstJob->pfVdDestroyAll(); }
  dm_free_tag(pstJob);
  (void)dm_queue_post_async(AF_LINK_DISP_MAIN_DONE, &stDone, (uint32)sizeof(stDone));
}

void af__disp_main_scale_job(dm_io void *pvCtx)
{
  af__disp_scale_job_st *pstJob = (af__disp_scale_job_st *)pvCtx;
  af__disp_main_done_st stDone;
  memset(&stDone, 0, sizeof(stDone));
  stDone.eOp = AF_DISP_OP_SCALE;
  snprintf(stDone.acKey, sizeof(stDone.acKey), "%s", pstJob->acKey);
  snprintf(stDone.acSidecarName, sizeof(stDone.acSidecarName), "%s", pstJob->acSidecarName);
  stDone.u32DispId = pstJob->u32VdDispId; stDone.u64Handle = pstJob->u64VdHandle; stDone.u32Serial = pstJob->u32VdSerial;
  stDone.iStatus = af_disp_scale_fallback_exec(
      &pstJob->stOps, pstJob->astP, pstJob->acKey, pstJob->aau32Extra, pstJob->u32ExtraCnt,
      pstJob->u32ScId, pstJob->bMirror, &stDone.u32DispId, &stDone.u64Handle, &stDone.u32Serial,
      stDone.acErr, sizeof(stDone.acErr));
  dm_free_tag(pstJob);
  (void)dm_queue_post_async(AF_LINK_DISP_MAIN_DONE, &stDone, (uint32)sizeof(stDone));
}

void af__disp_main_layout_job(dm_io void *pvCtx)
{
  af__disp_layout_job_st *pstJob = (af__disp_layout_job_st *)pvCtx;
  af__disp_main_done_st stDone;
  memset(&stDone, 0, sizeof(stDone));
  stDone.eOp = AF_DISP_OP_LAYOUT;
  stDone.iStatus = DM_INVALID;
  bool_t valid = DM_TRUE;
  if (pstJob->before.count)
  {
    af_mode_topology_st live = pstJob->before;
    live.count = pstJob->pfDispOnline(live.screens, AF_DISP_MAX);
    valid = af_mode_topology_matches(&pstJob->before, &live, DM_TRUE);
    if (!valid) { stDone.iStatus = DM_CANCELED; }
  }
  if (valid && pstJob->pfDispApplyLayout)
  {
    stDone.iStatus = pstJob->pfDispApplyLayout(pstJob->astOrigins, pstJob->u32Count);
  }
  dm_free_tag(pstJob);
  (void)dm_queue_post_async(AF_LINK_DISP_MAIN_DONE, &stDone, (uint32)sizeof(stDone));
}

