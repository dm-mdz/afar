/**
 ******************************************************************************
 * @file    af_lin_enc_vaapi.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 多节点 VA-API（/dev/dri/renderD128..135）硬件 HEVC 编码后端。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_vaapi"

#include "af_lin_int.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <va/va.h>
#include <va/va_drm.h>
#include <va/va_enc_hevc.h>

#define AF_VA_RENDER_MIN     128u
#define AF_VA_RENDER_MAX     135u
#define AF_VA_CTU_SIZE       64u
#define AF_VA_DEFAULT_QP     26u
#define AF_VA_CODED_MIN_SIZE (1024u * 1024u)

typedef struct af__va_bw
{
  uint8 au8Buf[128];
  uint32 u32Bits;
} af__va_bw_st;

typedef struct af__va_enc_ctx
{
  int iDrmFd; VADisplay pvDpy; VAConfigID u32CfgId; VAContextID u32CtxId;
  VASurfaceID u32InSurf; VASurfaceID au32Recon[2]; VABufferID u32CodedBuf;
  VAImage stImg; VAEntrypoint eEntrypoint;
  uint32 u32RcMode; uint32 u32PackedMode;
  uint16 u16W; uint16 u16H; uint16 u16AlignedW; uint16 u16AlignedH; uint16 u16Fps;
  uint32 u32Bps; bool_t bRateDirty; uint32 u32FrameIdx; uint32 u32CurRecon;
  int32 i32Poc; int32 i32RefPoc;
  uint8 *pu8Nv12; uint8 au8Headers[256];
  uint32 u32VpsLen; uint32 u32SpsLen; uint32 u32PpsLen;
  char acNode[32];
} af__va_enc_ctx_st;

/* ============================ HEVC Packed VPS/SPS/PPS 位流写入器 ============================ */

static void af__va_bw_put(dm_io af__va_bw_st *pstW, dm_in uint32 u32Val, dm_in uint32 u32N)
{
  uint32 i = 0u;
  for (i = 0u; i < u32N; i++)
  {
    if (0u != ((u32Val >> (u32N - 1u - i)) & 1u))
    {
      pstW->au8Buf[pstW->u32Bits >> 3] |= (uint8)(1u << (7u - (pstW->u32Bits & 7u)));
    }
    pstW->u32Bits++;
  }
}

static void af__va_bw_ue(dm_io af__va_bw_st *pstW, dm_in uint32 u32Val)
{
  uint32 u32Code = u32Val + 1u;
  uint32 u32Len = 0u;
  uint32 u32Tmp = u32Code;
  while (u32Tmp > 1u) { u32Tmp >>= 1; u32Len++; }
  af__va_bw_put(pstW, 0u, u32Len);
  af__va_bw_put(pstW, u32Code, u32Len + 1u);
}

static void af__va_bw_ptl(dm_io af__va_bw_st *pstW)
{
  af__va_bw_put(pstW, 1u, 8u); af__va_bw_put(pstW, 0x40000000u, 32u);
  af__va_bw_put(pstW, 0xB0u, 8u); af__va_bw_put(pstW, 0u, 20u);
  af__va_bw_put(pstW, 0u, 20u); af__va_bw_put(pstW, 123u, 8u);
}

static uint32 af__va_bw_nalu(dm_in const af__va_bw_st *pstW, dm_in uint8 u8Type,
                             dm_out uint8 *pu8Out)
{
  uint32 u32RbspLen = (pstW->u32Bits + 7u) / 8u;
  uint32 u32Pos = 0u;
  uint32 u32Zeros = 0u;
  uint32 i = 0u;

  pu8Out[u32Pos++] = 0u; pu8Out[u32Pos++] = 0u; pu8Out[u32Pos++] = 0u; pu8Out[u32Pos++] = 1u;
  pu8Out[u32Pos++] = (uint8)(u8Type << 1); pu8Out[u32Pos++] = 0x01u;
  for (i = 0u; i < u32RbspLen; i++)
  {
    uint8 u8B = pstW->au8Buf[i];
    if ((u32Zeros >= 2u) && (u8B <= 3u)) { pu8Out[u32Pos++] = 0x03u; u32Zeros = 0u; }
    pu8Out[u32Pos++] = u8B;
    u32Zeros = (0u == u8B) ? (u32Zeros + 1u) : 0u;
  }
  return u32Pos;
}

static void af__va_build_headers(dm_io af__va_enc_ctx_st *pstC)
{
  af__va_bw_st stW;
  bool_t bCrop = ((pstC->u16AlignedW > pstC->u16W) || (pstC->u16AlignedH > pstC->u16H))
                     ? DM_TRUE
                     : DM_FALSE;

  memset(&stW, 0, sizeof(stW));
  af__va_bw_put(&stW, 0u, 4u); af__va_bw_put(&stW, 3u, 2u); af__va_bw_put(&stW, 0u, 9u);
  af__va_bw_put(&stW, 1u, 1u); af__va_bw_put(&stW, 0xFFFFu, 16u); af__va_bw_ptl(&stW);
  af__va_bw_put(&stW, 0u, 1u); af__va_bw_ue(&stW, 1u); af__va_bw_ue(&stW, 0u);
  af__va_bw_ue(&stW, 0u); af__va_bw_put(&stW, 0u, 6u); af__va_bw_ue(&stW, 0u);
  af__va_bw_put(&stW, 0u, 2u); af__va_bw_put(&stW, 1u, 1u);
  pstC->u32VpsLen = af__va_bw_nalu(&stW, 32u, pstC->au8Headers);

  memset(&stW, 0, sizeof(stW));
  af__va_bw_put(&stW, 0u, 7u); af__va_bw_put(&stW, 1u, 1u); af__va_bw_ptl(&stW);
  af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 1u);
  af__va_bw_ue(&stW, pstC->u16AlignedW); af__va_bw_ue(&stW, pstC->u16AlignedH);
  af__va_bw_put(&stW, bCrop ? 1u : 0u, 1u);
  if (bCrop)
  {
    af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, (uint32)(pstC->u16AlignedW - pstC->u16W) / 2u);
    af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, (uint32)(pstC->u16AlignedH - pstC->u16H) / 2u);
  }
  af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 4u);
  af__va_bw_put(&stW, 0u, 1u); af__va_bw_ue(&stW, 1u); af__va_bw_ue(&stW, 0u);
  af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 3u);
  af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 3u); af__va_bw_ue(&stW, 2u);
  af__va_bw_ue(&stW, 2u); af__va_bw_put(&stW, 0u, 4u);
  /* num_short_term_ref_pic_sets = 1: single L0 ref (delta_poc = -1, used = 1) */
  af__va_bw_ue(&stW, 1u); af__va_bw_ue(&stW, 1u); af__va_bw_ue(&stW, 0u);
  af__va_bw_ue(&stW, 0u); af__va_bw_put(&stW, 1u, 1u);
  af__va_bw_put(&stW, 0u, 2u); af__va_bw_put(&stW, 1u, 1u);
  /* VUI: BT.709 studio-swing colorimetry so decoders match af_lin_enc_frame_to_nv12 */
  af__va_bw_put(&stW, 1u, 1u); af__va_bw_put(&stW, 0u, 2u); af__va_bw_put(&stW, 1u, 1u);
  af__va_bw_put(&stW, 5u, 3u); af__va_bw_put(&stW, 0u, 1u); af__va_bw_put(&stW, 1u, 1u);
  af__va_bw_put(&stW, 1u, 8u); af__va_bw_put(&stW, 1u, 8u); af__va_bw_put(&stW, 1u, 8u);
  af__va_bw_put(&stW, 0u, 7u);
  af__va_bw_put(&stW, 0u, 1u); af__va_bw_put(&stW, 1u, 1u);
  pstC->u32SpsLen = af__va_bw_nalu(&stW, 33u, pstC->au8Headers + pstC->u32VpsLen);

  memset(&stW, 0, sizeof(stW));
  af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 0u); af__va_bw_put(&stW, 0u, 7u);
  af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 0u);
  af__va_bw_put(&stW, 0u, 3u); af__va_bw_ue(&stW, 0u); af__va_bw_ue(&stW, 0u);
  af__va_bw_put(&stW, 0u, 6u); af__va_bw_put(&stW, 1u, 1u); af__va_bw_put(&stW, 0u, 3u);
  af__va_bw_ue(&stW, 0u); af__va_bw_put(&stW, 0u, 2u); af__va_bw_put(&stW, 1u, 1u);
  pstC->u32PpsLen =
      af__va_bw_nalu(&stW, 34u, pstC->au8Headers + pstC->u32VpsLen + pstC->u32SpsLen);
}

static uint32 af__va_build_slice_hdr(dm_in const af__va_enc_ctx_st *pstC, dm_in bool_t bIdr,
                                     dm_out uint8 au8Out[32])
{
  af__va_bw_st stW;

  memset(&stW, 0, sizeof(stW));
  af__va_bw_put(&stW, 1u, 1u); /* first_slice_segment_in_pic_flag */
  if (bIdr) { af__va_bw_put(&stW, 0u, 1u); } /* no_output_of_prior_pics_flag */
  af__va_bw_ue(&stW, 0u);                    /* slice_pic_parameter_set_id */
  af__va_bw_ue(&stW, bIdr ? 2u : 1u);        /* slice_type: I=2, P=1 */
  if (!bIdr)
  {
    af__va_bw_put(&stW, (uint32)pstC->i32Poc & 0xFFu, 8u); /* slice_pic_order_cnt_lsb */
    af__va_bw_put(&stW, 1u, 1u); /* short_term_ref_pic_set_sps_flag = 1 (idx 0) */
    af__va_bw_put(&stW, 0u, 1u); /* num_ref_idx_active_override_flag = 0 */
    af__va_bw_ue(&stW, 0u);      /* five_minus_max_num_merge_cand = 0 */
  }
  af__va_bw_ue(&stW, 0u);      /* slice_qp_delta = se(0) */
  af__va_bw_put(&stW, 1u, 1u); /* slice_loop_filter_across_slices_enabled_flag */
  af__va_bw_put(&stW, 1u, 1u); /* byte_alignment stop bit */
  return af__va_bw_nalu(&stW, bIdr ? 19u : 1u, au8Out);
}

/* ============================ 多渲染节点探测 (/dev/dri/renderD128..135) ============================ */

static bool_t af__va_node_has_hevc_enc(dm_io VADisplay pvDpy, dm_out VAEntrypoint *peEp)
{
  VAEntrypoint aeEps[16];
  int iNum = 0;
  int i = 0;

  if (VA_STATUS_SUCCESS != vaQueryConfigEntrypoints(pvDpy, VAProfileHEVCMain, aeEps, &iNum))
  {
    return DM_FALSE;
  }
  for (i = 0; i < iNum; i++)
  {
    if ((VAEntrypointEncSlice == aeEps[i]) || (VAEntrypointEncSliceLP == aeEps[i]))
    {
      *peEp = aeEps[i];
      return DM_TRUE;
    }
  }
  return DM_FALSE;
}

static bool_t af__va_open_first_node(dm_out int *piFd, dm_out VADisplay *ppDpy,
                                     dm_out VAEntrypoint *peEp, dm_out char acNode[32])
{
  uint32 u32Idx = 0u;

  *piFd = -1;
  *ppDpy = NULL;
  acNode[0] = '\0';
  for (u32Idx = AF_VA_RENDER_MIN; u32Idx <= AF_VA_RENDER_MAX; u32Idx++)
  {
    char acPath[32];
    int iFd = -1;
    VADisplay pvDpy = NULL;
    int iMaj = 0;
    int iMin = 0;

    snprintf(acPath, sizeof(acPath), "/dev/dri/renderD%u", u32Idx);
    iFd = open(acPath, O_RDWR | O_CLOEXEC);
    if (iFd < 0) { continue; }
    pvDpy = vaGetDisplayDRM(iFd);
    if (NULL != pvDpy)
    {
      if ((VA_STATUS_SUCCESS == vaInitialize(pvDpy, &iMaj, &iMin)) &&
          af__va_node_has_hevc_enc(pvDpy, peEp))
      {
        *piFd = iFd;
        *ppDpy = pvDpy;
        snprintf(acNode, 32u, "%s", acPath);
        DM_LOG_INFO("vaapi selected %s (VA %d.%d ep=%d)", acNode, iMaj, iMin, (int)(*peEp));
        return DM_TRUE;
      }
      (void)vaTerminate(pvDpy);
    }
    (void)close(iFd);
  }
  return DM_FALSE;
}

/* ============================ NV12 上传 VASurface ============================ */

static void af__va_copy_plane(dm_out uint8 *pu8Dst, dm_in uint32 u32Pitch,
                              dm_in const uint8 *pu8Src, dm_in uint16 u16W, dm_in uint16 u16H)
{
  uint32 y = 0u;
  for (y = 0u; y < u16H; y++)
  {
    memcpy(pu8Dst + ((size_t)y * u32Pitch), pu8Src + ((size_t)y * u16W), u16W);
  }
}

static int af__va_upload_surface(dm_io af__va_enc_ctx_st *pstC,
                                 dm_in const af_lin_cap_frame_st *pstFrame)
{
  void *pvBuf = NULL;
  uint8 *pu8Y = NULL;
  uint8 *pu8Uv = NULL;
  VAStatus iSt = VA_STATUS_SUCCESS;
  int iRc = DM_SUCCESS;

  iRc = af_lin_enc_frame_to_nv12(pstFrame, pstC->u16W, pstC->u16H, pstC->pu8Nv12);
  if (DM_SUCCESS != iRc) { return iRc; }
  /* 走 vaCreateImage + vaPutImage 上传线性 NV12，避免 AMD radeonsi tiled surface 丢色度 */
  if (VA_STATUS_SUCCESS != vaMapBuffer(pstC->pvDpy, pstC->stImg.buf, &pvBuf)) { return DM_IO; }
  pu8Y = (uint8 *)pvBuf + pstC->stImg.offsets[0];
  pu8Uv = (uint8 *)pvBuf + pstC->stImg.offsets[1];
  memset(pu8Y, 16, (size_t)pstC->stImg.pitches[0] * pstC->u16AlignedH);
  memset(pu8Uv, 128, (size_t)pstC->stImg.pitches[1] * (pstC->u16AlignedH / 2u));
  af__va_copy_plane(pu8Y, pstC->stImg.pitches[0], pstC->pu8Nv12, pstC->u16W, pstC->u16H);
  af__va_copy_plane(pu8Uv, pstC->stImg.pitches[1],
                    pstC->pu8Nv12 + ((size_t)pstC->u16W * pstC->u16H), pstC->u16W,
                    (uint16)(pstC->u16H / 2u));
  (void)vaUnmapBuffer(pstC->pvDpy, pstC->stImg.buf);
  iSt = vaPutImage(pstC->pvDpy, pstC->u32InSurf, pstC->stImg.image_id, 0, 0, pstC->u16AlignedW,
                   pstC->u16AlignedH, 0, 0, pstC->u16AlignedW, pstC->u16AlignedH);
  return (VA_STATUS_SUCCESS == iSt) ? DM_SUCCESS : DM_IO;
}

/* ============================ VA-API HEVC 参数与 Packed Headers 提交 ============================ */

static int af__va_render_buf(dm_io af__va_enc_ctx_st *pstC, dm_in VABufferType eType,
                             dm_in uint32 u32Size, dm_in const void *pvData)
{
  VABufferID u32Id = VA_INVALID_ID;
  VAStatus iSt = vaCreateBuffer(pstC->pvDpy, pstC->u32CtxId, eType, u32Size, 1u, (void *)pvData,
                                &u32Id);

  if (VA_STATUS_SUCCESS != iSt) { return DM_IO; }
  iSt = vaRenderPicture(pstC->pvDpy, pstC->u32CtxId, &u32Id, 1);
  (void)vaDestroyBuffer(pstC->pvDpy, u32Id);
  return (VA_STATUS_SUCCESS == iSt) ? DM_SUCCESS : DM_IO;
}

static void af__va_submit_packed(dm_io af__va_enc_ctx_st *pstC, dm_in uint32 u32Type,
                                 dm_in const uint8 *pu8Data, dm_in uint32 u32Bytes)
{
  VAEncPackedHeaderParameterBuffer stHdr;

  memset(&stHdr, 0, sizeof(stHdr));
  stHdr.type = u32Type;
  stHdr.bit_length = u32Bytes * 8u;
  stHdr.has_emulation_bytes = 1u;
  if (DM_SUCCESS ==
      af__va_render_buf(pstC, VAEncPackedHeaderParameterBufferType, (uint32)sizeof(stHdr), &stHdr))
  {
    (void)af__va_render_buf(pstC, VAEncPackedHeaderDataBufferType, u32Bytes, pu8Data);
  }
}

static int af__va_submit_seq_and_rc(dm_io af__va_enc_ctx_st *pstC)
{
  VAEncSequenceParameterBufferHEVC stSeq;
  struct { VAEncMiscParameterBuffer stHdr; VAEncMiscParameterRateControl stRc; } stRcBuf;
  struct { VAEncMiscParameterBuffer stHdr; VAEncMiscParameterFrameRate stFr; } stFrBuf;
  struct { VAEncMiscParameterBuffer stHdr; VAEncMiscParameterHRD stHrd; } stHrdBuf;

  memset(&stSeq, 0, sizeof(stSeq));
  stSeq.general_profile_idc = 1u; stSeq.general_level_idc = 123u;
  stSeq.intra_period = (uint32)pstC->u16Fps * 10u;
  stSeq.intra_idr_period = stSeq.intra_period; stSeq.ip_period = 1u;
  stSeq.bits_per_second = pstC->u32Bps;
  stSeq.pic_width_in_luma_samples = pstC->u16AlignedW;
  stSeq.pic_height_in_luma_samples = pstC->u16AlignedH;
  stSeq.seq_fields.bits.chroma_format_idc = 1u;
  stSeq.seq_fields.bits.strong_intra_smoothing_enabled_flag = 1u;
  stSeq.seq_fields.bits.low_delay_seq = 1u;
  stSeq.log2_diff_max_min_luma_coding_block_size = 3u;
  stSeq.log2_diff_max_min_transform_block_size = 3u;
  stSeq.max_transform_hierarchy_depth_inter = 2u; stSeq.max_transform_hierarchy_depth_intra = 2u;
  if (DM_SUCCESS !=
      af__va_render_buf(pstC, VAEncSequenceParameterBufferType, (uint32)sizeof(stSeq), &stSeq))
  {
    return DM_IO;
  }
  memset(&stFrBuf, 0, sizeof(stFrBuf));
  stFrBuf.stHdr.type = VAEncMiscParameterTypeFrameRate; stFrBuf.stFr.framerate = pstC->u16Fps;
  (void)af__va_render_buf(pstC, VAEncMiscParameterBufferType, (uint32)sizeof(stFrBuf), &stFrBuf);
  memset(&stRcBuf, 0, sizeof(stRcBuf));
  stRcBuf.stHdr.type = VAEncMiscParameterTypeRateControl;
  stRcBuf.stRc.bits_per_second = pstC->u32Bps; stRcBuf.stRc.target_percentage = 95u;
  stRcBuf.stRc.window_size = 1000u; stRcBuf.stRc.initial_qp = AF_VA_DEFAULT_QP;
  stRcBuf.stRc.min_qp = 12u; stRcBuf.stRc.max_qp = 48u;
  (void)af__va_render_buf(pstC, VAEncMiscParameterBufferType, (uint32)sizeof(stRcBuf), &stRcBuf);
  memset(&stHrdBuf, 0, sizeof(stHrdBuf));
  stHrdBuf.stHdr.type = VAEncMiscParameterTypeHRD;
  stHrdBuf.stHrd.buffer_size = pstC->u32Bps; stHrdBuf.stHrd.initial_buffer_fullness = pstC->u32Bps / 2u;
  (void)af__va_render_buf(pstC, VAEncMiscParameterBufferType, (uint32)sizeof(stHrdBuf), &stHrdBuf);
  return DM_SUCCESS;
}

static int af__va_submit_pic_and_slice(dm_io af__va_enc_ctx_st *pstC, dm_in bool_t bIdr)
{
  VAEncPictureParameterBufferHEVC stPic;
  VAEncSliceParameterBufferHEVC stSlice;
  uint32 u32Cur = pstC->u32CurRecon;
  uint32 u32Ref = 1u - u32Cur;
  uint32 i = 0u;
  uint32 u32CtuW = ((uint32)pstC->u16AlignedW + (AF_VA_CTU_SIZE - 1u)) / AF_VA_CTU_SIZE;
  uint32 u32CtuH = ((uint32)pstC->u16AlignedH + (AF_VA_CTU_SIZE - 1u)) / AF_VA_CTU_SIZE;

  memset(&stPic, 0, sizeof(stPic));
  stPic.decoded_curr_pic.picture_id = pstC->au32Recon[u32Cur];
  stPic.decoded_curr_pic.pic_order_cnt = pstC->i32Poc;
  for (i = 0u; i < 15u; i++)
  {
    stPic.reference_frames[i].picture_id = VA_INVALID_SURFACE;
    stPic.reference_frames[i].flags = VA_PICTURE_HEVC_INVALID;
  }
  if (!bIdr)
  {
    stPic.reference_frames[0].picture_id = pstC->au32Recon[u32Ref];
    stPic.reference_frames[0].pic_order_cnt = pstC->i32RefPoc;
    stPic.reference_frames[0].flags = VA_PICTURE_HEVC_RPS_ST_CURR_BEFORE;
  }
  stPic.coded_buf = pstC->u32CodedBuf; stPic.collocated_ref_pic_index = 0xFFu;
  stPic.pic_init_qp = AF_VA_DEFAULT_QP; stPic.nal_unit_type = bIdr ? 19u : 1u;
  stPic.pic_fields.bits.idr_pic_flag = bIdr ? 1u : 0u;
  stPic.pic_fields.bits.coding_type = bIdr ? 1u : 2u;
  stPic.pic_fields.bits.reference_pic_flag = 1u;
  stPic.pic_fields.bits.pps_loop_filter_across_slices_enabled_flag = 1u;
  if (DM_SUCCESS !=
      af__va_render_buf(pstC, VAEncPictureParameterBufferType, (uint32)sizeof(stPic), &stPic))
  {
    return DM_IO;
  }
  if (bIdr && (0u != (pstC->u32PackedMode & VA_ENC_PACKED_HEADER_SEQUENCE)))
  {
    af__va_submit_packed(pstC, VAEncPackedHeaderSequence, pstC->au8Headers, pstC->u32VpsLen);
    af__va_submit_packed(pstC, VAEncPackedHeaderSequence, pstC->au8Headers + pstC->u32VpsLen,
                         pstC->u32SpsLen);
  }
  if (bIdr && (0u != (pstC->u32PackedMode & VA_ENC_PACKED_HEADER_PICTURE)))
  {
    af__va_submit_packed(pstC, VAEncPackedHeaderPicture,
                         pstC->au8Headers + pstC->u32VpsLen + pstC->u32SpsLen, pstC->u32PpsLen);
  }
  memset(&stSlice, 0, sizeof(stSlice));
  stSlice.num_ctu_in_slice = u32CtuW * u32CtuH; stSlice.slice_type = bIdr ? 2u : 1u;
  for (i = 0u; i < 15u; i++)
  {
    stSlice.ref_pic_list0[i].picture_id = VA_INVALID_SURFACE;
    stSlice.ref_pic_list0[i].flags = VA_PICTURE_HEVC_INVALID;
    stSlice.ref_pic_list1[i].picture_id = VA_INVALID_SURFACE;
    stSlice.ref_pic_list1[i].flags = VA_PICTURE_HEVC_INVALID;
  }
  if (!bIdr) { stSlice.ref_pic_list0[0] = stPic.reference_frames[0]; }
  stSlice.max_num_merge_cand = 5u;
  stSlice.slice_fields.bits.last_slice_of_pic_flag = 1u;
  stSlice.slice_fields.bits.slice_loop_filter_across_slices_enabled_flag = 1u;
  if (0u != (pstC->u32PackedMode & VA_ENC_PACKED_HEADER_SLICE))
  {
    uint8 au8Sh[32];
    af__va_submit_packed(pstC, VAEncPackedHeaderSlice, au8Sh,
                         af__va_build_slice_hdr(pstC, bIdr, au8Sh));
  }
  return af__va_render_buf(pstC, VAEncSliceParameterBufferType, (uint32)sizeof(stSlice), &stSlice);
}

static bool_t af__va_buf_has_ps(dm_in const uint8 *pu8Buf, dm_in size_t uLen)
{
  size_t i = 0u;
  for (i = 0u; (i + 4u) < uLen; i++)
  {
    if ((0u == pu8Buf[i]) && (0u == pu8Buf[i + 1u]) && (0u == pu8Buf[i + 2u]) &&
        (1u == pu8Buf[i + 3u]))
    {
      uint8 u8T = (uint8)((pu8Buf[i + 4u] >> 1) & 0x3Fu);
      if ((32u == u8T) || (33u == u8T)) { return DM_TRUE; }
    }
  }
  return DM_FALSE;
}

static int af__va_read_coded(dm_io af__va_enc_ctx_st *pstC, dm_in bool_t bIdr,
                             dm_in uint64 u64CapUs, dm_out af_lin_enc_pkt_st *pstOut)
{
  VACodedBufferSegment *pstSeg = NULL;
  VACodedBufferSegment *pstCur = NULL;
  size_t uTotal = 0u;
  size_t uHdrLen = 0u;
  size_t uOff = 0u;
  uint8 *pu8Buf = NULL;

  if (VA_STATUS_SUCCESS != vaMapBuffer(pstC->pvDpy, pstC->u32CodedBuf, (void **)&pstSeg))
  {
    return DM_IO;
  }
  for (pstCur = pstSeg; NULL != pstCur; pstCur = (VACodedBufferSegment *)pstCur->next)
  {
    uTotal += pstCur->size;
  }
  if (0u == uTotal) { (void)vaUnmapBuffer(pstC->pvDpy, pstC->u32CodedBuf); return DM_IO; }
  if (bIdr && (NULL != pstSeg->buf) && (!af__va_buf_has_ps((const uint8 *)pstSeg->buf, pstSeg->size)))
  {
    uHdrLen = (size_t)pstC->u32VpsLen + (size_t)pstC->u32SpsLen + (size_t)pstC->u32PpsLen;
  }
  pu8Buf = (uint8 *)dm_malloc_tag(uHdrLen + uTotal, AF_TAG_STREAM_FRAME);
  if (NULL == pu8Buf) { (void)vaUnmapBuffer(pstC->pvDpy, pstC->u32CodedBuf); return DM_ALLOC; }
  if (uHdrLen > 0u)
  {
    memcpy(pu8Buf, pstC->au8Headers, uHdrLen);
    uOff = uHdrLen;
  }
  for (pstCur = pstSeg; NULL != pstCur; pstCur = (VACodedBufferSegment *)pstCur->next)
  {
    if ((pstCur->size > 0u) && (NULL != pstCur->buf))
    {
      memcpy(pu8Buf + uOff, pstCur->buf, pstCur->size);
      uOff += pstCur->size;
    }
  }
  (void)vaUnmapBuffer(pstC->pvDpy, pstC->u32CodedBuf);
  pstOut->pu8AnnexB = pu8Buf; pstOut->u32Len = (uint32)uOff;
  pstOut->bIsKey = bIdr; pstOut->u64CaptureUs = u64CapUs;
  return DM_SUCCESS;
}

static void af__lin_vaapi_close(dm_io void *pvCtx)
{
  af__va_enc_ctx_st *pstC = (af__va_enc_ctx_st *)pvCtx;
  VASurfaceID au32Surfs[3];
  int iCnt = 0;

  if (NULL == pstC) { return; }
  if (NULL != pstC->pvDpy)
  {
    if (VA_INVALID_ID != pstC->stImg.image_id) { (void)vaDestroyImage(pstC->pvDpy, pstC->stImg.image_id); }
    if (VA_INVALID_ID != pstC->u32CodedBuf) { (void)vaDestroyBuffer(pstC->pvDpy, pstC->u32CodedBuf); }
    if (VA_INVALID_ID != pstC->u32CtxId) { (void)vaDestroyContext(pstC->pvDpy, pstC->u32CtxId); }
    if (VA_INVALID_SURFACE != pstC->u32InSurf) { au32Surfs[iCnt++] = pstC->u32InSurf; }
    if (VA_INVALID_SURFACE != pstC->au32Recon[0]) { au32Surfs[iCnt++] = pstC->au32Recon[0]; }
    if (VA_INVALID_SURFACE != pstC->au32Recon[1]) { au32Surfs[iCnt++] = pstC->au32Recon[1]; }
    if (iCnt > 0) { (void)vaDestroySurfaces(pstC->pvDpy, au32Surfs, iCnt); }
    if (VA_INVALID_ID != pstC->u32CfgId) { (void)vaDestroyConfig(pstC->pvDpy, pstC->u32CfgId); }
    (void)vaTerminate(pstC->pvDpy);
  }
  if (pstC->iDrmFd >= 0) { (void)close(pstC->iDrmFd); }
  if (NULL != pstC->pu8Nv12) { dm_free_tag(pstC->pu8Nv12); }
  dm_free_tag(pstC);
}

static int af__va_init_pipeline(dm_io af__va_enc_ctx_st *pstC)
{
  VAConfigAttrib astQuery[3];
  VAConfigAttrib astSet[3];
  VASurfaceAttrib stSurfAttr;
  VASurfaceID au32Surfs[3] = {VA_INVALID_SURFACE, VA_INVALID_SURFACE, VA_INVALID_SURFACE};
  size_t uCodedSize = ((size_t)pstC->u16AlignedW * (size_t)pstC->u16AlignedH * 3u) / 2u;

  memset(astQuery, 0, sizeof(astQuery));
  astQuery[0].type = VAConfigAttribRTFormat; astQuery[1].type = VAConfigAttribRateControl;
  astQuery[2].type = VAConfigAttribEncPackedHeaders;
  (void)vaGetConfigAttributes(pstC->pvDpy, VAProfileHEVCMain, pstC->eEntrypoint, astQuery, 3);
  if (0u != (astQuery[1].value & VA_RC_CBR)) { pstC->u32RcMode = VA_RC_CBR; }
  else if (0u != (astQuery[1].value & VA_RC_VBR)) { pstC->u32RcMode = VA_RC_VBR; }
  else { pstC->u32RcMode = VA_RC_CQP; }
  pstC->u32PackedMode =
      astQuery[2].value & (VA_ENC_PACKED_HEADER_SEQUENCE | VA_ENC_PACKED_HEADER_PICTURE |
                           VA_ENC_PACKED_HEADER_SLICE);
  astSet[0].type = VAConfigAttribRTFormat; astSet[0].value = VA_RT_FORMAT_YUV420;
  astSet[1].type = VAConfigAttribRateControl; astSet[1].value = pstC->u32RcMode;
  astSet[2].type = VAConfigAttribEncPackedHeaders; astSet[2].value = pstC->u32PackedMode;
  if (VA_STATUS_SUCCESS != vaCreateConfig(pstC->pvDpy, VAProfileHEVCMain, pstC->eEntrypoint, astSet,
                                          3, &pstC->u32CfgId)) { return DM_FAILD; }
  memset(&stSurfAttr, 0, sizeof(stSurfAttr));
  stSurfAttr.type = VASurfaceAttribPixelFormat; stSurfAttr.flags = VA_SURFACE_ATTRIB_SETTABLE;
  stSurfAttr.value.type = VAGenericValueTypeInteger; stSurfAttr.value.value.i = VA_FOURCC_NV12;
  if (VA_STATUS_SUCCESS != vaCreateSurfaces(pstC->pvDpy, VA_RT_FORMAT_YUV420, pstC->u16AlignedW,
                                            pstC->u16AlignedH, au32Surfs, 3u, &stSurfAttr, 1u))
  {
    return DM_ALLOC;
  }
  pstC->u32InSurf = au32Surfs[0]; pstC->au32Recon[0] = au32Surfs[1]; pstC->au32Recon[1] = au32Surfs[2];
  if (VA_STATUS_SUCCESS != vaCreateContext(pstC->pvDpy, pstC->u32CfgId, pstC->u16AlignedW,
                                           pstC->u16AlignedH, VA_PROGRESSIVE, au32Surfs, 3,
                                           &pstC->u32CtxId)) { return DM_FAILD; }
  if (uCodedSize < AF_VA_CODED_MIN_SIZE) { uCodedSize = AF_VA_CODED_MIN_SIZE; }
  if (VA_STATUS_SUCCESS != vaCreateBuffer(pstC->pvDpy, pstC->u32CtxId, VAEncCodedBufferType,
                                          (unsigned int)uCodedSize, 1u, NULL, &pstC->u32CodedBuf))
  {
    return DM_ALLOC;
  }
  {
    VAImageFormat astFmts[32];
    VAImageFormat stNv12;
    int iNum = vaMaxNumImageFormats(pstC->pvDpy);
    int i = 0;

    memset(&stNv12, 0, sizeof(stNv12));
    stNv12.fourcc = VA_FOURCC_NV12; stNv12.byte_order = VA_LSB_FIRST; stNv12.bits_per_pixel = 12u;
    if ((iNum > 0) && (iNum <= 32) &&
        (VA_STATUS_SUCCESS == vaQueryImageFormats(pstC->pvDpy, astFmts, &iNum)))
    {
      for (i = 0; i < iNum; i++) { if (VA_FOURCC_NV12 == astFmts[i].fourcc) { stNv12 = astFmts[i]; break; } }
    }
    if (VA_STATUS_SUCCESS !=
        vaCreateImage(pstC->pvDpy, &stNv12, pstC->u16AlignedW, pstC->u16AlignedH, &pstC->stImg))
    {
      return DM_ALLOC;
    }
  }
  return DM_SUCCESS;
}

static int af__lin_vaapi_open(dm_in const af_lin_enc_cfg_st *pstCfg, dm_out void **ppCtx,
                              dm_out bool_t *pbEff444)
{
  af__va_enc_ctx_st *pstC = NULL;
  int iRc = DM_SUCCESS;

  if ((NULL == pstCfg) || (NULL == ppCtx) || (0u == pstCfg->u16EncW) || (0u == pstCfg->u16EncH))
  {
    return DM_INVALID;
  }
  *ppCtx = NULL;
  if (NULL != pbEff444) { *pbEff444 = DM_FALSE; }
  pstC = (af__va_enc_ctx_st *)dm_calloc_tag(1u, sizeof(*pstC), AF_TAG_STREAM);
  if (NULL == pstC) { return DM_ALLOC; }
  pstC->iDrmFd = -1; pstC->u32CfgId = VA_INVALID_ID; pstC->u32CtxId = VA_INVALID_ID;
  pstC->u32InSurf = VA_INVALID_SURFACE; pstC->au32Recon[0] = VA_INVALID_SURFACE;
  pstC->au32Recon[1] = VA_INVALID_SURFACE; pstC->u32CodedBuf = VA_INVALID_ID;
  pstC->stImg.image_id = VA_INVALID_ID; pstC->stImg.buf = VA_INVALID_ID;
  if (!af__va_open_first_node(&pstC->iDrmFd, &pstC->pvDpy, &pstC->eEntrypoint, pstC->acNode))
  {
    af__lin_vaapi_close(pstC);
    return DM_UNSUPPORTED;
  }
  pstC->u16W = pstCfg->u16EncW; pstC->u16H = pstCfg->u16EncH;
  pstC->u16AlignedW = (uint16)((pstCfg->u16EncW + 15u) & ~15u);
  pstC->u16AlignedH = (uint16)((pstCfg->u16EncH + 15u) & ~15u);
  pstC->u16Fps = (0u != pstCfg->u16Fps) ? pstCfg->u16Fps : 60u;
  pstC->u32Bps = (0u != pstCfg->u32AvgBps) ? pstCfg->u32AvgBps : AF_LIN_DEFAULT_BPS;
  pstC->pu8Nv12 = (uint8 *)dm_malloc_tag(((size_t)pstC->u16W * pstC->u16H * 3u) / 2u, AF_TAG_STREAM);
  if (NULL == pstC->pu8Nv12) { af__lin_vaapi_close(pstC); return DM_ALLOC; }
  af__va_build_headers(pstC);
  iRc = af__va_init_pipeline(pstC);
  if (DM_SUCCESS != iRc) { af__lin_vaapi_close(pstC); return iRc; }
  *ppCtx = pstC;
  return DM_SUCCESS;
}

static int af__lin_vaapi_encode(dm_io void *pvCtx, dm_in const af_lin_cap_frame_st *pstFrame,
                                dm_in bool_t bForceIdr, dm_out af_lin_enc_pkt_st *pstOut)
{
  af__va_enc_ctx_st *pstC = (af__va_enc_ctx_st *)pvCtx;
  bool_t bIdr = DM_FALSE;
  int iRc = DM_SUCCESS;

  if ((NULL == pstC) || (NULL == pstFrame) || (NULL == pstOut)) { return DM_INVALID; }
  memset(pstOut, 0, sizeof(*pstOut));
  bIdr = (bForceIdr || (0u == pstC->u32FrameIdx)) ? DM_TRUE : DM_FALSE;
  if (bIdr) { pstC->i32Poc = 0; }
  iRc = af__va_upload_surface(pstC, pstFrame);
  if (DM_SUCCESS != iRc) { return iRc; }
  if (VA_STATUS_SUCCESS != vaBeginPicture(pstC->pvDpy, pstC->u32CtxId, pstC->u32InSurf))
  {
    return DM_IO;
  }
  if ((bIdr || pstC->bRateDirty) && (DM_SUCCESS != af__va_submit_seq_and_rc(pstC)))
  {
    (void)vaEndPicture(pstC->pvDpy, pstC->u32CtxId);
    return DM_IO;
  }
  pstC->bRateDirty = DM_FALSE;
  if (DM_SUCCESS != af__va_submit_pic_and_slice(pstC, bIdr))
  {
    (void)vaEndPicture(pstC->pvDpy, pstC->u32CtxId);
    return DM_IO;
  }
  if ((VA_STATUS_SUCCESS != vaEndPicture(pstC->pvDpy, pstC->u32CtxId)) ||
      (VA_STATUS_SUCCESS != vaSyncSurface(pstC->pvDpy, pstC->u32InSurf)))
  {
    return DM_IO;
  }
  iRc = af__va_read_coded(pstC, bIdr, pstFrame->u64CaptureUs, pstOut);
  if (DM_SUCCESS == iRc)
  {
    pstC->i32RefPoc = pstC->i32Poc; pstC->i32Poc += 1;
    pstC->u32CurRecon = 1u - pstC->u32CurRecon; pstC->u32FrameIdx++;
  }
  return iRc;
}

static int af__lin_vaapi_set_bitrate(dm_io void *pvCtx, dm_in uint32 u32AvgBps)
{
  af__va_enc_ctx_st *pstC = (af__va_enc_ctx_st *)pvCtx;

  if ((NULL == pstC) || (0u == u32AvgBps)) { return DM_INVALID; }
  pstC->u32Bps = u32AvgBps;
  pstC->bRateDirty = DM_TRUE;
  return DM_SUCCESS;
}

static bool_t af__lin_vaapi_probe(dm_out bool_t *pbSupport444)
{
  int iFd = -1;
  VADisplay pvDpy = NULL;
  VAEntrypoint eEp = VAEntrypointEncSlice;
  char acNode[32];

  if (NULL != pbSupport444) { *pbSupport444 = DM_FALSE; }
  if (!af__va_open_first_node(&iFd, &pvDpy, &eEp, acNode)) { return DM_FALSE; }
  (void)vaTerminate(pvDpy);
  (void)close(iFd);
  return DM_TRUE;
}

static const af_lin_enc_ops_st g_stVaapiOps = {
    "vaapi",
    AF_LIN_ENC_VAAPI,
    af__lin_vaapi_probe,
    af__lin_vaapi_open,
    af__lin_vaapi_encode,
    af__lin_vaapi_set_bitrate,
    af__lin_vaapi_close,
};

const af_lin_enc_ops_st *af_lin_enc_vaapi_ops(void)
{
  return &g_stVaapiOps;
}
