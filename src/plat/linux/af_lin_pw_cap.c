/**
 ******************************************************************************
 * @file    af_lin_pw_cap.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux PipeWire 视频流消费器（DMA-BUF 优先、MemFd/MemPtr SHM 回退与虚屏共享流）。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_pw_cap"

#include "af_lin_int.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <string.h>

_Static_assert((uint32)SPA_CHUNK_FLAG_CORRUPTED == AF_LIN_PW_CHUNK_CORRUPTED,
               "AF_LIN_PW_CHUNK_CORRUPTED must match SPA_CHUNK_FLAG_CORRUPTED");

struct af_lin_pw_cap
{
  uint32 u32DispId;
  uint32 u32NodeId;
  bool_t bUseVdSink;
  bool_t bNoCursor;
  _Atomic bool_t bShmFallback;
  _Atomic bool_t bClosing;
  af_lin_cap_frame_cb pfOnFrame;
  void *pvUser;
  struct pw_thread_loop *pstLoop;
  struct pw_context *pstCtx;
  struct pw_core *pstCore;
  struct pw_stream *pstStream;
  struct spa_hook stStreamListener;
  struct spa_video_info_raw stVideoFmt;
  bool_t bHasFmt;
};

bool_t af_lin_pw_map_pix_fmt(dm_in uint32 u32SpaFmt, dm_out af_lin_pix_fmt_et *peFmt,
                             dm_out uint32 *pu32Fourcc, dm_out uint32 *pu32Bpp)
{
  uint32 u32Bpp = 4u;

  if ((NULL == peFmt) || (NULL == pu32Fourcc))
  {
    return DM_FALSE;
  }
  if (SPA_VIDEO_FORMAT_BGRx == u32SpaFmt)
  {
    *peFmt = AF_LIN_PIX_BGRX;
    *pu32Fourcc = DRM_FORMAT_XRGB8888;
  }
  else if (SPA_VIDEO_FORMAT_BGRA == u32SpaFmt)
  {
    *peFmt = AF_LIN_PIX_BGRA;
    *pu32Fourcc = DRM_FORMAT_ARGB8888;
  }
  else if (SPA_VIDEO_FORMAT_RGBx == u32SpaFmt)
  {
    *peFmt = AF_LIN_PIX_RGBX;
    *pu32Fourcc = DRM_FORMAT_XBGR8888;
  }
  else if (SPA_VIDEO_FORMAT_RGBA == u32SpaFmt)
  {
    *peFmt = AF_LIN_PIX_RGBA;
    *pu32Fourcc = DRM_FORMAT_ABGR8888;
  }
  else if (SPA_VIDEO_FORMAT_NV12 == u32SpaFmt)
  {
    *peFmt = AF_LIN_PIX_NV12;
    *pu32Fourcc = DRM_FORMAT_NV12;
    u32Bpp = 1u;
  }
  else
  {
    return DM_FALSE;
  }
  if (NULL != pu32Bpp)
  {
    *pu32Bpp = u32Bpp;
  }
  return DM_TRUE;
}

bool_t af_lin_pw_chunk_valid(dm_in const af_lin_pw_chunk_in_st *pstIn, dm_out uint32 *pu32Stride,
                             dm_out uint32 *pu32Avail)
{
  uint32 u32Bpp = 4u;
  uint64 u64MinStride = 0ULL;
  uint32 u32Stride = 0u;
  uint32 u32Avail = 0u;
  uint64 u64Need = 0ULL;

  if (NULL != pu32Stride)
  {
    *pu32Stride = 0u;
  }
  if (NULL != pu32Avail)
  {
    *pu32Avail = 0u;
  }
  if ((NULL == pstIn) || (0u == pstIn->u32W) || (0u == pstIn->u32H) || (0u == pstIn->u32Size) ||
      (0u != (pstIn->u32Flags & (uint32)SPA_CHUNK_FLAG_CORRUPTED)))
  {
    return DM_FALSE;
  }
  u32Bpp = (AF_LIN_PIX_NV12 == pstIn->eFmt) ? 1u : 4u;
  u64MinStride = (uint64)pstIn->u32W * (uint64)u32Bpp;
  if (u64MinStride > (uint64)UINT32_MAX)
  {
    return DM_FALSE;
  }
  u32Stride = (pstIn->i32Stride > 0) ? (uint32)pstIn->i32Stride : (uint32)u64MinStride;
  if ((uint64)u32Stride < u64MinStride)
  {
    return DM_FALSE;
  }
  if (pstIn->bIsDmabuf)
  {
    if (pstIn->u32MaxSize > 0u)
    {
      uint32 u32MaxAvail = 0u;
      if (pstIn->u32Offset >= pstIn->u32MaxSize)
      {
        return DM_FALSE;
      }
      u32MaxAvail = pstIn->u32MaxSize - pstIn->u32Offset;
      u32Avail = (pstIn->u32Size < u32MaxAvail) ? pstIn->u32Size : u32MaxAvail;
    }
    else
    {
      u32Avail = pstIn->u32Size;
    }
  }
  else
  {
    uint32 u32MaxAvail = 0u;
    if ((0u == pstIn->u32MaxSize) || (pstIn->u32Offset >= pstIn->u32MaxSize))
    {
      return DM_FALSE;
    }
    u32MaxAvail = pstIn->u32MaxSize - pstIn->u32Offset;
    u32Avail = (pstIn->u32Size < u32MaxAvail) ? pstIn->u32Size : u32MaxAvail;
    if (AF_LIN_PIX_NV12 == pstIn->eFmt)
    {
      u64Need = ((uint64)u32Stride * (uint64)pstIn->u32H * 3ULL) / 2ULL;
    }
    else
    {
      u64Need = (((uint64)pstIn->u32H - 1ULL) * (uint64)u32Stride) + u64MinStride;
    }
    if ((uint64)u32Avail < u64Need)
    {
      return DM_FALSE;
    }
  }
  if (NULL != pu32Stride)
  {
    *pu32Stride = u32Stride;
  }
  if (NULL != pu32Avail)
  {
    *pu32Avail = u32Avail;
  }
  return DM_TRUE;
}

bool_t af_lin_pw_spa_buf_valid(dm_in const void *pvSpaBuf, dm_in const void *pvVidFmt,
                               dm_in bool_t bRequireMapped, dm_out uint32 *pu32Stride,
                               dm_out uint32 *pu32Avail)
{
  const struct spa_buffer *pstBuf = (const struct spa_buffer *)pvSpaBuf;
  const struct spa_video_info_raw *pstFmt = (const struct spa_video_info_raw *)pvVidFmt;
  const struct spa_data *pstD = NULL;
  af_lin_pw_chunk_in_st stIn;
  af_lin_pix_fmt_et eFmt = AF_LIN_PIX_BGRX;
  uint32 u32Fourcc = 0u;
  uint32 u32Bpp = 4u;
  bool_t bDma = DM_FALSE;

  if (NULL != pu32Stride)
  {
    *pu32Stride = 0u;
  }
  if (NULL != pu32Avail)
  {
    *pu32Avail = 0u;
  }
  if ((NULL == pstBuf) || (0u == pstBuf->n_datas) || (NULL == pstFmt))
  {
    return DM_FALSE;
  }
  pstD = &pstBuf->datas[0];
  bDma = (SPA_DATA_DmaBuf == pstD->type) ? DM_TRUE : DM_FALSE;
  if ((NULL == pstD->chunk) || (bDma && (pstD->fd < 0)) ||
      ((!bDma) && bRequireMapped && (NULL == pstD->data)) ||
      (!af_lin_pw_map_pix_fmt((uint32)pstFmt->format, &eFmt, &u32Fourcc, &u32Bpp)))
  {
    return DM_FALSE;
  }
  memset(&stIn, 0, sizeof(stIn));
  stIn.u32Offset = pstD->chunk->offset;
  stIn.u32Size = pstD->chunk->size;
  stIn.u32MaxSize = pstD->maxsize;
  stIn.i32Stride = pstD->chunk->stride;
  stIn.u32Flags = (uint32)pstD->chunk->flags;
  stIn.u32W = pstFmt->size.width;
  stIn.u32H = pstFmt->size.height;
  stIn.eFmt = eFmt;
  stIn.bIsDmabuf = bDma;
  return af_lin_pw_chunk_valid(&stIn, pu32Stride, pu32Avail);
}

static void af__pw_apply_meta(dm_in struct spa_buffer *pstBuf, dm_in uint32 u32Bpp,
                              dm_in uint32 u32Avail, dm_in bool_t bNoCursor,
                              dm_io af_lin_cap_frame_st *pstFrm, dm_io uint32 *pu32RemAvail)
{
  struct spa_meta_region *pstCrop = NULL;
  struct spa_meta_cursor *pstCur = NULL;

  *pu32RemAvail = u32Avail;
  pstCrop = (struct spa_meta_region *)spa_buffer_find_meta_data(pstBuf, SPA_META_VideoCrop,
                                                                sizeof(*pstCrop));
  if ((NULL != pstCrop) && spa_meta_region_is_valid(pstCrop) && (pstCrop->region.size.width > 0u) &&
      (pstCrop->region.size.height > 0u) && (pstCrop->region.position.x >= 0) &&
      (pstCrop->region.position.y >= 0))
  {
    uint32 u32Cx = (uint32)pstCrop->region.position.x;
    uint32 u32Cy = (uint32)pstCrop->region.position.y;
    uint32 u32Cw = pstCrop->region.size.width;
    uint32 u32Ch = pstCrop->region.size.height;
    if ((u32Cx <= pstFrm->u32W) && (u32Cw <= (pstFrm->u32W - u32Cx)) &&
        (u32Cy <= pstFrm->u32H) && (u32Ch <= (pstFrm->u32H - u32Cy)))
    {
      if ((NULL != pstFrm->pu8Data) && (AF_LIN_PIX_NV12 != pstFrm->eFmt))
      {
        uint64 u64Off = ((uint64)u32Cy * (uint64)pstFrm->u32Stride) + ((uint64)u32Cx * u32Bpp);
        uint64 u64End = (((uint64)u32Cy + (uint64)u32Ch - 1ULL) * (uint64)pstFrm->u32Stride) +
                        (((uint64)u32Cx + (uint64)u32Cw) * (uint64)u32Bpp);
        if ((u64Off <= (uint64)u32Avail) && (u64End <= (uint64)u32Avail))
        {
          pstFrm->pu8Data += (size_t)u64Off;
          *pu32RemAvail = (uint32)((uint64)u32Avail - u64Off);
          pstFrm->u32W = u32Cw;
          pstFrm->u32H = u32Ch;
        }
      }
      else
      {
        pstFrm->u32W = u32Cw;
        pstFrm->u32H = u32Ch;
      }
    }
  }
  if (!bNoCursor)
  {
    pstCur = (struct spa_meta_cursor *)spa_buffer_find_meta_data(pstBuf, SPA_META_Cursor,
                                                                 sizeof(*pstCur));
    if ((NULL != pstCur) && spa_meta_cursor_is_valid(pstCur))
    {
      pstFrm->bCursorVisible = DM_TRUE;
      pstFrm->i32CursorX = pstCur->position.x;
      pstFrm->i32CursorY = pstCur->position.y;
    }
  }
}

static bool_t af__pw_frame_fits(dm_in const af_lin_cap_frame_st *pstFrm, dm_in uint32 u32Bpp,
                                dm_in uint32 u32Avail)
{
  uint64 u64Need = 0ULL;

  if ((NULL == pstFrm) || (NULL == pstFrm->pu8Data))
  {
    return DM_TRUE;
  }
  if ((0u == pstFrm->u32W) || (0u == pstFrm->u32H) || (0u == pstFrm->u32Stride))
  {
    return DM_FALSE;
  }
  if (AF_LIN_PIX_NV12 == pstFrm->eFmt)
  {
    if (pstFrm->u32Stride < pstFrm->u32W) { return DM_FALSE; }
    u64Need = ((uint64)pstFrm->u32Stride * (uint64)pstFrm->u32H * 3ULL) / 2ULL;
    return (u64Need <= (uint64)u32Avail) ? DM_TRUE : DM_FALSE;
  }
  if ((uint64)pstFrm->u32Stride < ((uint64)pstFrm->u32W * (uint64)u32Bpp))
  {
    return DM_FALSE;
  }
  u64Need = (((uint64)pstFrm->u32H - 1ULL) * (uint64)pstFrm->u32Stride) +
            ((uint64)pstFrm->u32W * (uint64)u32Bpp);
  return (u64Need <= (uint64)u32Avail) ? DM_TRUE : DM_FALSE;
}

static void af__pw_sync_dmabuf(dm_in int iFd, dm_in bool_t bStart)
{
  struct dma_buf_sync stSync;

  memset(&stSync, 0, sizeof(stSync));
  stSync.flags = (bStart ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_READ;
  (void)ioctl(iFd, DMA_BUF_IOCTL_SYNC, &stSync);
}

static void af__pw_map_data(dm_io af_lin_pw_cap_st *pstCap, dm_in struct spa_data *pstD,
                            dm_io af_lin_cap_frame_st *pstFrm, dm_out void **ppMapped,
                            dm_out size_t *puMapSize, dm_out uint32 *pu32Avail)
{
  uint32 u32MaxAvail = 0u;

  *ppMapped = MAP_FAILED;
  *puMapSize = 0u;
  *pu32Avail = 0u;
  if ((pstD->maxsize > 0u) && (pstD->chunk->offset < pstD->maxsize))
  {
    u32MaxAvail = pstD->maxsize - pstD->chunk->offset;
    *pu32Avail = (pstD->chunk->size < u32MaxAvail) ? pstD->chunk->size : u32MaxAvail;
  }
  if (SPA_DATA_DmaBuf == pstD->type)
  {
    pstFrm->bIsDmabuf = DM_TRUE;
    pstFrm->iDmaFd = (int)pstD->fd;
    pstFrm->u32DmaOffset = pstD->chunk->offset;
    if (0u == *pu32Avail)
    {
      return;
    }
    if (NULL != pstD->data)
    {
      pstFrm->pu8Data = (const uint8 *)pstD->data + pstD->chunk->offset;
    }
    else if ((pstD->fd >= 0) && (0u == pstCap->stVideoFmt.modifier))
    {
      *puMapSize = (size_t)pstD->maxsize;
      *ppMapped = mmap(NULL, *puMapSize, PROT_READ, MAP_SHARED, (int)pstD->fd, 0);
      if (MAP_FAILED != *ppMapped)
      {
        af__pw_sync_dmabuf((int)pstD->fd, DM_TRUE);
        pstFrm->pu8Data = (const uint8 *)(*ppMapped) + pstD->chunk->offset;
      }
    }
    return;
  }
  atomic_store(&pstCap->bShmFallback, DM_TRUE);
  if (0u == *pu32Avail)
  {
    return;
  }
  if (NULL != pstD->data)
  {
    pstFrm->pu8Data = (const uint8 *)pstD->data + pstD->chunk->offset;
  }
  else if ((SPA_DATA_MemFd == pstD->type) && (pstD->fd >= 0))
  {
    *puMapSize = (size_t)pstD->maxsize;
    *ppMapped = mmap(NULL, *puMapSize, PROT_READ, MAP_SHARED, (int)pstD->fd, 0);
    if (MAP_FAILED != *ppMapped)
    {
      pstFrm->pu8Data = (const uint8 *)(*ppMapped) + pstD->chunk->offset;
    }
  }
}

static void af__pw_dispatch_buf(dm_io af_lin_pw_cap_st *pstCap, dm_io struct spa_buffer *pstBuf)
{
  af_lin_cap_frame_st stFrm;
  struct spa_data *pstD = NULL;
  uint32 u32Fourcc = 0u;
  uint32 u32Bpp = 4u;
  uint32 u32Avail = 0u;
  uint32 u32RemAvail = 0u;
  void *pvMapped = MAP_FAILED;
  size_t uMapSize = 0u;

  if ((NULL == pstBuf) || (0u == pstBuf->n_datas) || (!pstCap->bHasFmt))
  {
    return;
  }
  pstD = &pstBuf->datas[0];
  memset(&stFrm, 0, sizeof(stFrm));
  stFrm.iDmaFd = -1;
  if ((!af_lin_pw_spa_buf_valid(pstBuf, &pstCap->stVideoFmt, DM_FALSE, &stFrm.u32Stride, NULL)) ||
      (!af_lin_pw_map_pix_fmt((uint32)pstCap->stVideoFmt.format, &stFrm.eFmt, &u32Fourcc, &u32Bpp)))
  {
    return;
  }
  stFrm.u32W = pstCap->stVideoFmt.size.width;
  stFrm.u32H = pstCap->stVideoFmt.size.height;
  stFrm.u32DrmFourcc = u32Fourcc;
  stFrm.u64DrmModifier = pstCap->stVideoFmt.modifier;
  stFrm.u64CaptureUs = dm_hrtime() / 1000ULL;
  af__pw_map_data(pstCap, pstD, &stFrm, &pvMapped, &uMapSize, &u32Avail);
  if ((NULL != stFrm.pu8Data) || stFrm.bIsDmabuf)
  {
    af__pw_apply_meta(pstBuf, u32Bpp, u32Avail, pstCap->bNoCursor, &stFrm, &u32RemAvail);
    if (af__pw_frame_fits(&stFrm, u32Bpp, u32RemAvail))
    {
      pstCap->pfOnFrame(&stFrm, pstCap->pvUser);
    }
  }
  if ((MAP_FAILED != pvMapped) && (SPA_DATA_DmaBuf == pstD->type))
  {
    af__pw_sync_dmabuf((int)pstD->fd, DM_FALSE);
  }
  if (MAP_FAILED != pvMapped)
  {
    (void)munmap(pvMapped, uMapSize);
  }
}

static void af__pw_on_process(void *pvUser)
{
  af_lin_pw_cap_st *pstCap = (af_lin_pw_cap_st *)pvUser;
  struct pw_buffer *pstLatest = NULL;
  struct pw_buffer *pstNext = NULL;

  if ((NULL == pstCap) || (NULL == pstCap->pstStream) || atomic_load(&pstCap->bClosing))
  {
    return;
  }
  while (NULL != (pstNext = pw_stream_dequeue_buffer(pstCap->pstStream)))
  {
    if (pstCap->bHasFmt &&
        af_lin_pw_spa_buf_valid(pstNext->buffer, &pstCap->stVideoFmt, DM_FALSE, NULL, NULL))
    {
      if (NULL != pstLatest)
      {
        pw_stream_queue_buffer(pstCap->pstStream, pstLatest);
      }
      pstLatest = pstNext;
    }
    else
    {
      pw_stream_queue_buffer(pstCap->pstStream, pstNext);
    }
  }
  if (NULL == pstLatest)
  {
    return;
  }
  af__pw_dispatch_buf(pstCap, pstLatest->buffer);
  pw_stream_queue_buffer(pstCap->pstStream, pstLatest);
}

static void af__pw_on_param_changed(void *pvUser, uint32_t u32Id, const struct spa_pod *pstParam)
{
  af_lin_pw_cap_st *pstCap = (af_lin_pw_cap_st *)pvUser;
  uint8 au8Buf[1024];
  struct spa_pod_builder stB = SPA_POD_BUILDER_INIT(au8Buf, sizeof(au8Buf));
  const struct spa_pod *apParams[3];
  uint32 u32Cnt = 0u;
  uint32 u32DataTypes = (1u << SPA_DATA_MemPtr) | (1u << SPA_DATA_MemFd);

  if ((NULL == pstCap) || (NULL == pstParam) || (SPA_PARAM_Format != u32Id))
  {
    return;
  }
  if (spa_format_video_raw_parse(pstParam, &pstCap->stVideoFmt) < 0)
  {
    return;
  }
  pstCap->bHasFmt = DM_TRUE;
  DM_LOG_INFO("pw format negotiated %ux%u fmt=%u mod=%llu", pstCap->stVideoFmt.size.width,
              pstCap->stVideoFmt.size.height, (unsigned)pstCap->stVideoFmt.format,
              (unsigned long long)pstCap->stVideoFmt.modifier);
  apParams[u32Cnt++] = (const struct spa_pod *)spa_pod_builder_add_object(
      &stB, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers, SPA_PARAM_BUFFERS_buffers,
      SPA_POD_CHOICE_RANGE_Int(4, 2, 8), SPA_PARAM_BUFFERS_dataType,
      SPA_POD_CHOICE_FLAGS_Int((int32_t)u32DataTypes));
  apParams[u32Cnt++] = (const struct spa_pod *)spa_pod_builder_add_object(
      &stB, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
      SPA_POD_Id(SPA_META_VideoCrop), SPA_PARAM_META_size,
      SPA_POD_Int((int32_t)sizeof(struct spa_meta_region)));
  if (!pstCap->bNoCursor)
  {
    apParams[u32Cnt++] = (const struct spa_pod *)spa_pod_builder_add_object(
        &stB, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta, SPA_PARAM_META_type,
        SPA_POD_Id(SPA_META_Cursor), SPA_PARAM_META_size,
        SPA_POD_Int((int32_t)sizeof(struct spa_meta_cursor)));
  }
  (void)pw_stream_update_params(pstCap->pstStream, apParams, u32Cnt);
}

static void af__pw_on_state_changed(void *pvUser, enum pw_stream_state eOld,
                                    enum pw_stream_state eState, const char *pcErr)
{
  (void)pvUser;
  (void)eOld;
  if (PW_STREAM_STATE_ERROR == eState)
  {
    DM_LOG_WARN("pw stream error: %s", (NULL != pcErr) ? pcErr : "unknown");
  }
}

static const struct pw_stream_events g_stPwStreamEvents = {
    PW_VERSION_STREAM_EVENTS,
    .state_changed = af__pw_on_state_changed,
    .param_changed = af__pw_on_param_changed,
    .process = af__pw_on_process,
};

static int af__pw_connect_stream(dm_io af_lin_pw_cap_st *pstCap, dm_in int iPwFd)
{
  uint8 au8Pod[1024];
  struct spa_pod_builder stB = SPA_POD_BUILDER_INIT(au8Pod, sizeof(au8Pod));
  const struct spa_pod *apParams[1];
  struct spa_rectangle stDefSz = SPA_RECTANGLE(1920u, 1080u);
  struct spa_rectangle stMinSz = SPA_RECTANGLE(64u, 64u);
  struct spa_rectangle stMaxSz = SPA_RECTANGLE(7680u, 4320u);
  struct spa_fraction stDefFps = SPA_FRACTION(60u, 1u);
  struct spa_fraction stMinFps = SPA_FRACTION(0u, 1u);
  struct spa_fraction stMaxFps = SPA_FRACTION(120u, 1u);
  struct pw_properties *pstProps = NULL;
  int iDupFd = -1;
  int iRc = 0;

  pstCap->pstCtx = pw_context_new(pw_thread_loop_get_loop(pstCap->pstLoop), NULL, 0u);
  if (NULL == pstCap->pstCtx)
  {
    return DM_FAILD;
  }
  if (iPwFd >= 0)
  {
    iDupFd = fcntl(iPwFd, F_DUPFD_CLOEXEC, 0);
    if (iDupFd < 0)
    {
      return DM_IO;
    }
    pstCap->pstCore = pw_context_connect_fd(pstCap->pstCtx, iDupFd, NULL, 0u);
  }
  else
  {
    pstCap->pstCore = pw_context_connect(pstCap->pstCtx, NULL, 0u);
  }
  if (NULL == pstCap->pstCore)
  {
    if (iDupFd >= 0)
    {
      (void)close(iDupFd);
    }
    return DM_IO;
  }
  pstProps = pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                               PW_KEY_MEDIA_ROLE, "Screen", NULL);
  pstCap->pstStream = pw_stream_new(pstCap->pstCore, "afar-video-capture", pstProps);
  if (NULL == pstCap->pstStream)
  {
    return DM_FAILD;
  }
  pw_stream_add_listener(pstCap->pstStream, &pstCap->stStreamListener, &g_stPwStreamEvents, pstCap);
  apParams[0] = (const struct spa_pod *)spa_pod_builder_add_object(
      &stB, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat, SPA_FORMAT_mediaType,
      SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw),
      SPA_FORMAT_VIDEO_format,
      SPA_POD_CHOICE_ENUM_Id(6, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRA,
                             SPA_VIDEO_FORMAT_RGBx, SPA_VIDEO_FORMAT_RGBA, SPA_VIDEO_FORMAT_NV12),
      SPA_FORMAT_VIDEO_size, SPA_POD_CHOICE_RANGE_Rectangle(&stDefSz, &stMinSz, &stMaxSz),
      SPA_FORMAT_VIDEO_framerate, SPA_POD_CHOICE_RANGE_Fraction(&stDefFps, &stMinFps, &stMaxFps));
  iRc = pw_stream_connect(pstCap->pstStream, PW_DIRECTION_INPUT, pstCap->u32NodeId,
                          (enum pw_stream_flags)(PW_STREAM_FLAG_AUTOCONNECT |
                                                 PW_STREAM_FLAG_MAP_BUFFERS),
                          apParams, 1u);
  return (0 == iRc) ? DM_SUCCESS : DM_IO;
}

int af_lin_pw_cap_open(dm_in const af_lin_pw_cap_cfg_st *pstCfg, dm_out af_lin_pw_cap_st **ppOut)
{
  af_lin_pw_cap_st *pstCap = NULL;
  int iRc = DM_SUCCESS;

  if ((NULL == pstCfg) || (NULL == ppOut) || (NULL == pstCfg->pfOnFrame))
  {
    if (NULL != ppOut)
    {
      *ppOut = NULL;
    }
    return DM_INVALID;
  }
  *ppOut = NULL;
  if ((!pstCfg->bUseVdSink) && (0u == pstCfg->u32NodeId))
  {
    return DM_INVALID;
  }
  pstCap = (af_lin_pw_cap_st *)dm_calloc_tag(1u, sizeof(*pstCap), AF_TAG_STREAM);
  if (NULL == pstCap)
  {
    return DM_ALLOC;
  }
  pstCap->u32DispId = pstCfg->u32DispId;
  pstCap->u32NodeId = pstCfg->u32NodeId;
  pstCap->bUseVdSink = pstCfg->bUseVdSink;
  pstCap->bNoCursor = pstCfg->bNoCursor;
  pstCap->pfOnFrame = pstCfg->pfOnFrame;
  pstCap->pvUser = pstCfg->pvUser;
  if (pstCfg->bUseVdSink)
  {
    iRc = af_lin_vd_attach_sink(pstCfg->u32DispId, pstCfg->pfOnFrame, pstCfg->pvUser);
    if (DM_SUCCESS != iRc)
    {
      dm_free_tag(pstCap);
      return iRc;
    }
    *ppOut = pstCap;
    return DM_SUCCESS;
  }
  af_lin_pw_init_once();
  pstCap->pstLoop = pw_thread_loop_new("af_pw_vid", NULL);
  if ((NULL == pstCap->pstLoop) || (0 != pw_thread_loop_start(pstCap->pstLoop)))
  {
    af_lin_pw_cap_close(pstCap);
    return DM_FAILD;
  }
  pw_thread_loop_lock(pstCap->pstLoop);
  iRc = af__pw_connect_stream(pstCap, pstCfg->iPwFd);
  pw_thread_loop_unlock(pstCap->pstLoop);
  if (DM_SUCCESS != iRc)
  {
    af_lin_pw_cap_close(pstCap);
    return iRc;
  }
  *ppOut = pstCap;
  return DM_SUCCESS;
}

void af_lin_pw_cap_close(dm_io af_lin_pw_cap_st *pstCap)
{
  if (NULL == pstCap)
  {
    return;
  }
  atomic_store(&pstCap->bClosing, DM_TRUE);
  if (pstCap->bUseVdSink)
  {
    af_lin_vd_detach_sink(pstCap->u32DispId);
    dm_free_tag(pstCap);
    return;
  }
  if (NULL != pstCap->pstLoop)
  {
    pw_thread_loop_lock(pstCap->pstLoop);
    if (NULL != pstCap->pstStream)
    {
      spa_hook_remove(&pstCap->stStreamListener);
      pw_stream_destroy(pstCap->pstStream);
      pstCap->pstStream = NULL;
    }
    if (NULL != pstCap->pstCore)
    {
      (void)pw_core_disconnect(pstCap->pstCore);
      pstCap->pstCore = NULL;
    }
    if (NULL != pstCap->pstCtx)
    {
      pw_context_destroy(pstCap->pstCtx);
      pstCap->pstCtx = NULL;
    }
    pw_thread_loop_unlock(pstCap->pstLoop);
    pw_thread_loop_stop(pstCap->pstLoop);
    pw_thread_loop_destroy(pstCap->pstLoop);
    pstCap->pstLoop = NULL;
  }
  dm_free_tag(pstCap);
}

bool_t af_lin_pw_cap_is_shm_fallback(dm_in const af_lin_pw_cap_st *pstCap)
{
  return (NULL != pstCap) ? atomic_load(&pstCap->bShmFallback) : DM_FALSE;
}
