/**
 ******************************************************************************
 * @file    af_lin_enc_nvenc.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux 零专有 SDK dlopen NVENC HEVC 4:2:0/4:4:4 硬件编码后端。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_nvenc"

#include "af_lin_int.h"
#include "af_lin_nvenc_abi.h"

#include <dlfcn.h>
#include <string.h>

#define AF_NV_VER_FN_LIST    AF_NVENCAPI_STRUCT_VERSION(2u)
#define AF_NV_VER_OPEN_EX    AF_NVENCAPI_STRUCT_VERSION(1u)
#define AF_NV_VER_CAPS       AF_NVENCAPI_STRUCT_VERSION(1u)
#define AF_NV_VER_RC         AF_NVENCAPI_STRUCT_VERSION(1u)
#define AF_NV_VER_PRESET_CFG (AF_NVENCAPI_STRUCT_VERSION(4u) | (1u << 31))
#define AF_NV_VER_CONFIG     (AF_NVENCAPI_STRUCT_VERSION(8u) | (1u << 31))
#define AF_NV_VER_INIT       (AF_NVENCAPI_STRUCT_VERSION(7u) | (1u << 31))
#define AF_NV_VER_RECONFIG   (AF_NVENCAPI_STRUCT_VERSION(2u) | (1u << 31))
#define AF_NV_VER_CREATE_BS  AF_NVENCAPI_STRUCT_VERSION(1u)
#define AF_NV_VER_REG_RES    AF_NVENCAPI_STRUCT_VERSION(4u)
#define AF_NV_VER_MAP_RES    AF_NVENCAPI_STRUCT_VERSION(4u)
#define AF_NV_VER_PIC_PARAMS (AF_NVENCAPI_STRUCT_VERSION(6u) | (1u << 31))
#define AF_NV_VER_LOCK_BS    (AF_NVENCAPI_STRUCT_VERSION(1u) | (1u << 31))

#define AF_NV_BS_BUF_BYTES   (2u * 1024u * 1024u)

typedef struct af__nv_loader
{
  bool_t bReady;
  void *pvCuLib;
  void *pvNvLib;
  af_pfn_cu_init pfInit;
  af_pfn_cu_device_get_count pfDevCnt;
  af_pfn_cu_device_get pfDevGet;
  af_pfn_cu_ctx_create_v2 pfCtxCreate;
  af_pfn_cu_ctx_destroy_v2 pfCtxDestroy;
  af_pfn_cu_ctx_push_current_v2 pfCtxPush;
  af_pfn_cu_ctx_pop_current_v2 pfCtxPop;
  af_pfn_cu_mem_alloc_pitch_v2 pfMemAllocPitch;
  af_pfn_cu_mem_free_v2 pfMemFree;
  af_pfn_cu_memcpy_2d_v2 pfMemcpy2D;
  af_nvenc_api_fn_list_st stFn;
} af__nv_loader_st;

typedef struct af__nv_enc_ctx
{
  CUcontext pCuCtx;
  void *pvEncoder;
  af_nvenc_init_params_st stInit;
  af_nvenc_config_st stCfg;
  CUdeviceptr uCudaBuf;
  size_t uCudaPitch;
  af_nvenc_registered_ptr_t pvRegRes;
  af_nvenc_output_ptr_t pvBsBuf;
  uint8 *pu8Stage;
  size_t uStageSize;
  uint16 u16W;
  uint16 u16H;
  uint16 u16Fps;
  bool_t bEff444;
  uint32 u32FrameIdx;
} af__nv_enc_ctx_st;

static pthread_once_t g_stNvLoadOnce = PTHREAD_ONCE_INIT;
static af__nv_loader_st g_stNv;

static const af_nvenc_guid_st g_stHevcGuid = AF_NV_ENC_CODEC_HEVC_GUID_INIT;
static const af_nvenc_guid_st g_stProfMain = AF_NV_ENC_HEVC_PROFILE_MAIN_GUID_INIT;
static const af_nvenc_guid_st g_stProfFrext = AF_NV_ENC_HEVC_PROFILE_FREXT_GUID_INIT;
static const af_nvenc_guid_st g_stPresetP3 = AF_NV_ENC_PRESET_P3_GUID_INIT;

/* ============================ 进程级单次动态加载 CUDA & NVENC ============================ */

static void *af__nv_sym2(dm_io void *pvLib, dm_in const char *pcA, dm_in const char *pcB)
{
  void *pv = dlsym(pvLib, pcA);
  return (NULL != pv) ? pv : dlsym(pvLib, pcB);
}

static bool_t af__nv_load_cuda_syms(dm_io af__nv_loader_st *pstL)
{
  pstL->pvCuLib = dlopen("libcuda.so.1", RTLD_NOW | RTLD_LOCAL);
  if (NULL == pstL->pvCuLib) { return DM_FALSE; }
  pstL->pfInit = (af_pfn_cu_init)dlsym(pstL->pvCuLib, "cuInit");
  pstL->pfDevCnt = (af_pfn_cu_device_get_count)dlsym(pstL->pvCuLib, "cuDeviceGetCount");
  pstL->pfDevGet = (af_pfn_cu_device_get)dlsym(pstL->pvCuLib, "cuDeviceGet");
  pstL->pfCtxCreate = (af_pfn_cu_ctx_create_v2)af__nv_sym2(pstL->pvCuLib, "cuCtxCreate_v2",
                                                           "cuCtxCreate");
  pstL->pfCtxDestroy = (af_pfn_cu_ctx_destroy_v2)af__nv_sym2(pstL->pvCuLib, "cuCtxDestroy_v2",
                                                             "cuCtxDestroy");
  pstL->pfCtxPush = (af_pfn_cu_ctx_push_current_v2)af__nv_sym2(pstL->pvCuLib, "cuCtxPushCurrent_v2",
                                                               "cuCtxPushCurrent");
  pstL->pfCtxPop = (af_pfn_cu_ctx_pop_current_v2)af__nv_sym2(pstL->pvCuLib, "cuCtxPopCurrent_v2",
                                                             "cuCtxPopCurrent");
  pstL->pfMemAllocPitch = (af_pfn_cu_mem_alloc_pitch_v2)af__nv_sym2(
      pstL->pvCuLib, "cuMemAllocPitch_v2", "cuMemAllocPitch");
  pstL->pfMemFree = (af_pfn_cu_mem_free_v2)af__nv_sym2(pstL->pvCuLib, "cuMemFree_v2", "cuMemFree");
  pstL->pfMemcpy2D =
      (af_pfn_cu_memcpy_2d_v2)af__nv_sym2(pstL->pvCuLib, "cuMemcpy2D_v2", "cuMemcpy2D");
  return ((NULL != pstL->pfInit) && (NULL != pstL->pfDevCnt) && (NULL != pstL->pfDevGet) &&
          (NULL != pstL->pfCtxCreate) && (NULL != pstL->pfCtxDestroy) && (NULL != pstL->pfCtxPush) &&
          (NULL != pstL->pfCtxPop) && (NULL != pstL->pfMemAllocPitch) && (NULL != pstL->pfMemFree) &&
          (NULL != pstL->pfMemcpy2D))
             ? DM_TRUE
             : DM_FALSE;
}

static void af__nv_load_once(void)
{
  af_pfn_nvenc_get_max_ver pfMaxVer = NULL;
  af_pfn_nvenc_create_instance pfCreate = NULL;
  uint32_t u32MaxVer = 0u;
  uint32_t u32Maj = 0u;
  uint32_t u32Min = 0u;
  int iDevCnt = 0;

  memset(&g_stNv, 0, sizeof(g_stNv));
  if (!af__nv_load_cuda_syms(&g_stNv)) { return; }
  g_stNv.pvNvLib = dlopen("libnvidia-encode.so.1", RTLD_NOW | RTLD_LOCAL);
  if (NULL == g_stNv.pvNvLib) { return; }
  pfMaxVer = (af_pfn_nvenc_get_max_ver)dlsym(g_stNv.pvNvLib, "NvEncodeAPIGetMaxSupportedVersion");
  pfCreate = (af_pfn_nvenc_create_instance)dlsym(g_stNv.pvNvLib, "NvEncodeAPICreateInstance");
  if ((NULL == pfMaxVer) || (NULL == pfCreate) || (AF_NV_ENC_SUCCESS != pfMaxVer(&u32MaxVer)))
  {
    return;
  }
  u32Maj = u32MaxVer >> 4;
  u32Min = u32MaxVer & 0xFu;
  if ((u32Maj < AF_NVENCAPI_MAJOR_VERSION) ||
      ((AF_NVENCAPI_MAJOR_VERSION == u32Maj) && (u32Min < AF_NVENCAPI_MINOR_VERSION)))
  {
    DM_LOG_WARN("nvenc driver version %u.%u < required 12.2", u32Maj, u32Min);
    return;
  }
  g_stNv.stFn.version = AF_NV_VER_FN_LIST;
  if (AF_NV_ENC_SUCCESS != pfCreate(&g_stNv.stFn)) { return; }
  if ((NULL == g_stNv.stFn.nvEncOpenEncodeSessionEx) ||
      (NULL == g_stNv.stFn.nvEncInitializeEncoder) || (NULL == g_stNv.stFn.nvEncEncodePicture) ||
      (NULL == g_stNv.stFn.nvEncLockBitstream) || (NULL == g_stNv.stFn.nvEncUnlockBitstream) ||
      (NULL == g_stNv.stFn.nvEncDestroyEncoder))
  {
    return;
  }
  if ((CUDA_SUCCESS != g_stNv.pfInit(0u)) || (CUDA_SUCCESS != g_stNv.pfDevCnt(&iDevCnt)) ||
      (iDevCnt <= 0))
  {
    return;
  }
  DM_LOG_INFO("nvenc loaded (driver max %u.%u, cuda devices=%d)", u32Maj, u32Min, iDevCnt);
  g_stNv.bReady = DM_TRUE;
}

static bool_t af__nv_open_session(dm_io af__nv_enc_ctx_st *pstC)
{
  CUdevice iDev = 0;
  af_nvenc_open_session_ex_params_st stOpen;
  CUcontext pPop = NULL;

  (void)pthread_once(&g_stNvLoadOnce, af__nv_load_once);
  if (!g_stNv.bReady) { return DM_FALSE; }
  if ((CUDA_SUCCESS != g_stNv.pfDevGet(&iDev, 0)) ||
      (CUDA_SUCCESS != g_stNv.pfCtxCreate(&pstC->pCuCtx, 0u, iDev)))
  {
    return DM_FALSE;
  }
  memset(&stOpen, 0, sizeof(stOpen));
  stOpen.version = AF_NV_VER_OPEN_EX;
  stOpen.deviceType = AF_NV_ENC_DEVICE_TYPE_CUDA;
  stOpen.device = pstC->pCuCtx;
  stOpen.apiVersion = AF_NVENCAPI_VERSION;
  if (AF_NV_ENC_SUCCESS != g_stNv.stFn.nvEncOpenEncodeSessionEx(&stOpen, &pstC->pvEncoder))
  {
    (void)g_stNv.pfCtxPop(&pPop);
    return DM_FALSE;
  }
  (void)g_stNv.pfCtxPop(&pPop);
  return DM_TRUE;
}

static void af__nv_close_ctx(dm_io af__nv_enc_ctx_st *pstC)
{
  CUcontext pPop = NULL;
  bool_t bPushed = DM_FALSE;

  if (NULL == pstC) { return; }
  if ((NULL != pstC->pCuCtx) && (NULL != g_stNv.pfCtxPush))
  {
    bPushed = (CUDA_SUCCESS == g_stNv.pfCtxPush(pstC->pCuCtx)) ? DM_TRUE : DM_FALSE;
  }
  if (NULL != pstC->pvEncoder)
  {
    if ((NULL != pstC->pvRegRes) && (NULL != g_stNv.stFn.nvEncUnregisterResource))
    {
      (void)g_stNv.stFn.nvEncUnregisterResource(pstC->pvEncoder, pstC->pvRegRes);
    }
    if ((NULL != pstC->pvBsBuf) && (NULL != g_stNv.stFn.nvEncDestroyBitstreamBuffer))
    {
      (void)g_stNv.stFn.nvEncDestroyBitstreamBuffer(pstC->pvEncoder, pstC->pvBsBuf);
    }
    if (NULL != g_stNv.stFn.nvEncDestroyEncoder)
    {
      (void)g_stNv.stFn.nvEncDestroyEncoder(pstC->pvEncoder);
    }
  }
  if ((0u != pstC->uCudaBuf) && (NULL != g_stNv.pfMemFree))
  {
    (void)g_stNv.pfMemFree(pstC->uCudaBuf);
  }
  if (bPushed && (NULL != g_stNv.pfCtxPop)) { (void)g_stNv.pfCtxPop(&pPop); }
  if ((NULL != pstC->pCuCtx) && (NULL != g_stNv.pfCtxDestroy))
  {
    (void)g_stNv.pfCtxDestroy(pstC->pCuCtx);
  }
  if (NULL != pstC->pu8Stage) { dm_free_tag(pstC->pu8Stage); }
  dm_free_tag(pstC);
}

/* ============================ NVENC 会话初始化与编码 ============================ */

static void af__nv_fill_config(dm_io af__nv_enc_ctx_st *pstC, dm_in const af_lin_enc_cfg_st *pstCfg,
                               dm_in bool_t b444)
{
  uint32 u32Bps = (0u != pstCfg->u32AvgBps) ? pstCfg->u32AvgBps : AF_LIN_DEFAULT_BPS;
  uint16 u16Fps = (0u != pstCfg->u16Fps) ? pstCfg->u16Fps : 60u;
  af_nvenc_config_hevc_st *pstHevc = &pstC->stCfg.encodeCodecConfig.hevcConfig;

  pstC->stCfg.version = AF_NV_VER_CONFIG;
  pstC->stCfg.profileGUID = b444 ? g_stProfFrext : g_stProfMain;
  pstC->stCfg.gopLength = AF_NV_ENC_INFINITE_GOPLENGTH;
  pstC->stCfg.frameIntervalP = 1;
  pstC->stCfg.rcParams.version = AF_NV_VER_RC;
  pstC->stCfg.rcParams.rateControlMode = AF_NV_ENC_PARAMS_RC_CBR;
  pstC->stCfg.rcParams.averageBitRate = u32Bps;
  pstC->stCfg.rcParams.maxBitRate = u32Bps;
  pstC->stCfg.rcParams.vbvBufferSize = (u32Bps / (uint32)u16Fps) * 2u;
  pstC->stCfg.rcParams.vbvInitialDelay = pstC->stCfg.rcParams.vbvBufferSize;
  pstHevc->idrPeriod = AF_NV_ENC_INFINITE_GOPLENGTH;
  pstHevc->bitFields = (pstHevc->bitFields & ~AF_NV_HEVC_BF_CHROMA_MASK) |
                       ((b444 ? 3u : 1u) << AF_NV_HEVC_BF_CHROMA_SHIFT) |
                       AF_NV_HEVC_BF_REPEAT_SPSPPS;
  pstHevc->hevcVUIParameters.videoSignalTypePresentFlag = 1u;
  pstHevc->hevcVUIParameters.videoFormat = 5u;
  pstHevc->hevcVUIParameters.videoFullRangeFlag = 0u;
  pstHevc->hevcVUIParameters.colourDescriptionPresentFlag = 1u;
  pstHevc->hevcVUIParameters.colourPrimaries = 1u;
  pstHevc->hevcVUIParameters.transferCharacteristics = 1u;
  pstHevc->hevcVUIParameters.colourMatrix = 1u;

  memset(&pstC->stInit, 0, sizeof(pstC->stInit));
  pstC->stInit.version = AF_NV_VER_INIT;
  pstC->stInit.encodeGUID = g_stHevcGuid;
  pstC->stInit.presetGUID = g_stPresetP3;
  pstC->stInit.encodeWidth = pstCfg->u16EncW;
  pstC->stInit.encodeHeight = pstCfg->u16EncH;
  pstC->stInit.darWidth = pstCfg->u16EncW;
  pstC->stInit.darHeight = pstCfg->u16EncH;
  pstC->stInit.frameRateNum = u16Fps;
  pstC->stInit.frameRateDen = 1u;
  pstC->stInit.enableEncodeAsync = 0u;
  pstC->stInit.enablePTD = 1u;
  pstC->stInit.encodeConfig = &pstC->stCfg;
  pstC->stInit.maxEncodeWidth = pstCfg->u16EncW;
  pstC->stInit.maxEncodeHeight = pstCfg->u16EncH;
  pstC->stInit.tuningInfo = AF_NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY;
  pstC->stInit.bufferFormat =
      b444 ? AF_NV_ENC_BUFFER_FORMAT_YUV444 : AF_NV_ENC_BUFFER_FORMAT_NV12;
}

static int af__nv_alloc_buffers(dm_io af__nv_enc_ctx_st *pstC)
{
  af_nvenc_create_bitstream_buf_st stBs;
  af_nvenc_register_resource_st stReg;
  size_t uRows = pstC->bEff444 ? ((size_t)pstC->u16H * 3u) : ((size_t)pstC->u16H * 3u / 2u);

  pstC->uStageSize = (size_t)pstC->u16W * uRows;
  pstC->pu8Stage = (uint8 *)dm_malloc_tag(pstC->uStageSize, AF_TAG_STREAM);
  if (NULL == pstC->pu8Stage) { return DM_ALLOC; }
  if (CUDA_SUCCESS != g_stNv.pfMemAllocPitch(&pstC->uCudaBuf, &pstC->uCudaPitch,
                                             (size_t)pstC->u16W, uRows, 16u))
  {
    return DM_ALLOC;
  }
  memset(&stReg, 0, sizeof(stReg));
  stReg.version = AF_NV_VER_REG_RES;
  stReg.resourceType = AF_NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR;
  stReg.width = pstC->u16W;
  stReg.height = pstC->u16H;
  stReg.pitch = (uint32_t)pstC->uCudaPitch;
  stReg.resourceToRegister = (void *)pstC->uCudaBuf;
  stReg.bufferFormat =
      pstC->bEff444 ? AF_NV_ENC_BUFFER_FORMAT_YUV444 : AF_NV_ENC_BUFFER_FORMAT_NV12;
  if (AF_NV_ENC_SUCCESS != g_stNv.stFn.nvEncRegisterResource(pstC->pvEncoder, &stReg))
  {
    return DM_FAILD;
  }
  pstC->pvRegRes = stReg.registeredResource;
  memset(&stBs, 0, sizeof(stBs));
  stBs.version = AF_NV_VER_CREATE_BS;
  stBs.size = AF_NV_BS_BUF_BYTES;
  if (AF_NV_ENC_SUCCESS != g_stNv.stFn.nvEncCreateBitstreamBuffer(pstC->pvEncoder, &stBs))
  {
    return DM_ALLOC;
  }
  pstC->pvBsBuf = stBs.bitstreamBuffer;
  return DM_SUCCESS;
}

static bool_t af__nv_init_hevc_session(dm_io af__nv_enc_ctx_st *pstC,
                                       dm_in const af_lin_enc_cfg_st *pstCfg,
                                       dm_io bool_t *pbTry444)
{
  af_nvenc_preset_config_st stPreset;
  af_nvenc_caps_param_st stCaps;
  int iSup444 = 0;
  af_nvenc_status_et eSt = AF_NV_ENC_SUCCESS;

  if ((*pbTry444) && (NULL != g_stNv.stFn.nvEncGetEncodeCaps))
  {
    memset(&stCaps, 0, sizeof(stCaps));
    stCaps.version = AF_NV_VER_CAPS;
    stCaps.capsToQuery = AF_NV_ENC_CAPS_SUPPORT_YUV444_ENCODE;
    if ((AF_NV_ENC_SUCCESS !=
         g_stNv.stFn.nvEncGetEncodeCaps(pstC->pvEncoder, g_stHevcGuid, &stCaps, &iSup444)) ||
        (0 == iSup444))
    {
      *pbTry444 = DM_FALSE;
    }
  }
  memset(&stPreset, 0, sizeof(stPreset));
  stPreset.version = AF_NV_VER_PRESET_CFG;
  stPreset.presetCfg.version = AF_NV_VER_CONFIG;
  if (NULL != g_stNv.stFn.nvEncGetEncodePresetConfigEx)
  {
    eSt = g_stNv.stFn.nvEncGetEncodePresetConfigEx(pstC->pvEncoder, g_stHevcGuid, g_stPresetP3,
                                                   AF_NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY,
                                                   &stPreset);
  }
  if (AF_NV_ENC_SUCCESS == eSt) { pstC->stCfg = stPreset.presetCfg; }
  af__nv_fill_config(pstC, pstCfg, *pbTry444);
  eSt = g_stNv.stFn.nvEncInitializeEncoder(pstC->pvEncoder, &pstC->stInit);
  if ((AF_NV_ENC_SUCCESS != eSt) && (*pbTry444))
  {
    *pbTry444 = DM_FALSE;
    af__nv_fill_config(pstC, pstCfg, DM_FALSE);
    eSt = g_stNv.stFn.nvEncInitializeEncoder(pstC->pvEncoder, &pstC->stInit);
  }
  if (AF_NV_ENC_SUCCESS != eSt)
  {
    const char *pcErr = (NULL != g_stNv.stFn.nvEncGetLastErrorString)
                            ? g_stNv.stFn.nvEncGetLastErrorString(pstC->pvEncoder)
                            : "";
    DM_LOG_WARN("nvEncInitializeEncoder failed status=%d err=%s", (int)eSt,
                (NULL != pcErr) ? pcErr : "");
    return DM_FALSE;
  }
  return DM_TRUE;
}

static int af__lin_nvenc_open(dm_in const af_lin_enc_cfg_st *pstCfg, dm_out void **ppCtx,
                              dm_out bool_t *pbEff444)
{
  af__nv_enc_ctx_st *pstC = NULL;
  CUcontext pPop = NULL;
  bool_t bTry444 = DM_FALSE;

  if ((NULL == pstCfg) || (NULL == ppCtx) || (0u == pstCfg->u16EncW) || (0u == pstCfg->u16EncH))
  {
    return DM_INVALID;
  }
  *ppCtx = NULL;
  if (NULL != pbEff444) { *pbEff444 = DM_FALSE; }
  pstC = (af__nv_enc_ctx_st *)dm_calloc_tag(1u, sizeof(*pstC), AF_TAG_STREAM);
  if (NULL == pstC) { return DM_ALLOC; }
  if (!af__nv_open_session(pstC)) { af__nv_close_ctx(pstC); return DM_UNSUPPORTED; }
  if (CUDA_SUCCESS != g_stNv.pfCtxPush(pstC->pCuCtx)) { af__nv_close_ctx(pstC); return DM_FAILD; }
  bTry444 = (pstCfg->bTry444 && (!pstCfg->bForce420)) ? DM_TRUE : DM_FALSE;
  if (!af__nv_init_hevc_session(pstC, pstCfg, &bTry444))
  {
    (void)g_stNv.pfCtxPop(&pPop);
    af__nv_close_ctx(pstC);
    return DM_FAILD;
  }
  pstC->u16W = pstCfg->u16EncW;
  pstC->u16H = pstCfg->u16EncH;
  pstC->u16Fps = (0u != pstCfg->u16Fps) ? pstCfg->u16Fps : 60u;
  pstC->bEff444 = bTry444;
  if (DM_SUCCESS != af__nv_alloc_buffers(pstC))
  {
    (void)g_stNv.pfCtxPop(&pPop);
    af__nv_close_ctx(pstC);
    return DM_ALLOC;
  }
  (void)g_stNv.pfCtxPop(&pPop);
  *ppCtx = pstC;
  if (NULL != pbEff444) { *pbEff444 = pstC->bEff444; }
  return DM_SUCCESS;
}

static int af__nv_upload_frame(dm_io af__nv_enc_ctx_st *pstC,
                               dm_in const af_lin_cap_frame_st *pstFrame)
{
  af_cuda_memcpy2d_st stCp;
  size_t uRows = pstC->bEff444 ? ((size_t)pstC->u16H * 3u) : ((size_t)pstC->u16H * 3u / 2u);
  int iRc = DM_SUCCESS;

  iRc = pstC->bEff444 ? af_lin_enc_frame_to_yuv444(pstFrame, pstC->u16W, pstC->u16H, pstC->pu8Stage)
                      : af_lin_enc_frame_to_nv12(pstFrame, pstC->u16W, pstC->u16H, pstC->pu8Stage);
  if (DM_SUCCESS != iRc) { return iRc; }
  memset(&stCp, 0, sizeof(stCp));
  stCp.srcMemoryType = AF_CU_MEMORYTYPE_HOST;
  stCp.srcHost = pstC->pu8Stage;
  stCp.srcPitch = pstC->u16W;
  stCp.dstMemoryType = AF_CU_MEMORYTYPE_DEVICE;
  stCp.dstDevice = pstC->uCudaBuf;
  stCp.dstPitch = pstC->uCudaPitch;
  stCp.WidthInBytes = pstC->u16W;
  stCp.Height = uRows;
  return (CUDA_SUCCESS == g_stNv.pfMemcpy2D(&stCp)) ? DM_SUCCESS : DM_IO;
}

static int af__nv_lock_and_copy(dm_io af__nv_enc_ctx_st *pstC, dm_in bool_t bForceKey,
                                dm_in uint64 u64CapUs, dm_out af_lin_enc_pkt_st *pstOut)
{
  af_nvenc_lock_bitstream_st stLock;
  af_nvenc_status_et eSt = AF_NV_ENC_SUCCESS;
  int iRc = DM_SUCCESS;

  memset(&stLock, 0, sizeof(stLock));
  stLock.version = AF_NV_VER_LOCK_BS;
  stLock.outputBitstream = pstC->pvBsBuf;
  eSt = g_stNv.stFn.nvEncLockBitstream(pstC->pvEncoder, &stLock);
  if ((AF_NV_ENC_SUCCESS != eSt) || (0u == stLock.bitstreamSizeInBytes) ||
      (NULL == stLock.bitstreamBufferPtr))
  {
    const char *pcErr = (NULL != g_stNv.stFn.nvEncGetLastErrorString)
                            ? g_stNv.stFn.nvEncGetLastErrorString(pstC->pvEncoder)
                            : "";
    DM_LOG_WARN("nvEncLockBitstream failed status=%d size=%u err=%s", (int)eSt,
                stLock.bitstreamSizeInBytes, (NULL != pcErr) ? pcErr : "");
    if (AF_NV_ENC_SUCCESS == eSt)
    {
      (void)g_stNv.stFn.nvEncUnlockBitstream(pstC->pvEncoder, pstC->pvBsBuf);
    }
    return DM_IO;
  }
  pstOut->pu8AnnexB = (uint8 *)dm_malloc_tag(stLock.bitstreamSizeInBytes, AF_TAG_STREAM_FRAME);
  if (NULL == pstOut->pu8AnnexB) { iRc = DM_ALLOC; }
  else
  {
    memcpy(pstOut->pu8AnnexB, stLock.bitstreamBufferPtr, stLock.bitstreamSizeInBytes);
    pstOut->u32Len = stLock.bitstreamSizeInBytes;
    pstOut->bIsKey = ((AF_NV_ENC_PIC_TYPE_IDR == stLock.pictureType) ||
                      (AF_NV_ENC_PIC_TYPE_I == stLock.pictureType) || bForceKey)
                         ? DM_TRUE
                         : DM_FALSE;
    pstOut->u64CaptureUs = u64CapUs;
  }
  (void)g_stNv.stFn.nvEncUnlockBitstream(pstC->pvEncoder, pstC->pvBsBuf);
  return iRc;
}

static int af__lin_nvenc_encode(dm_io void *pvCtx, dm_in const af_lin_cap_frame_st *pstFrame,
                                dm_in bool_t bForceIdr, dm_out af_lin_enc_pkt_st *pstOut)
{
  af__nv_enc_ctx_st *pstC = (af__nv_enc_ctx_st *)pvCtx;
  af_nvenc_map_input_resource_st stMap;
  af_nvenc_pic_params_st stPic;
  CUcontext pPop = NULL;
  af_nvenc_status_et eSt = AF_NV_ENC_SUCCESS;
  bool_t bKey = DM_FALSE;
  int iRc = DM_SUCCESS;

  if ((NULL == pstC) || (NULL == pstFrame) || (NULL == pstOut)) { return DM_INVALID; }
  memset(pstOut, 0, sizeof(*pstOut));
  if (CUDA_SUCCESS != g_stNv.pfCtxPush(pstC->pCuCtx)) { return DM_IO; }
  iRc = af__nv_upload_frame(pstC, pstFrame);
  if (DM_SUCCESS != iRc) { (void)g_stNv.pfCtxPop(&pPop); return iRc; }
  memset(&stMap, 0, sizeof(stMap));
  stMap.version = AF_NV_VER_MAP_RES;
  stMap.registeredResource = pstC->pvRegRes;
  if (AF_NV_ENC_SUCCESS != g_stNv.stFn.nvEncMapInputResource(pstC->pvEncoder, &stMap))
  {
    DM_LOG_WARN("nvEncMapInputResource failed");
    (void)g_stNv.pfCtxPop(&pPop);
    return DM_IO;
  }
  memset(&stPic, 0, sizeof(stPic));
  stPic.version = AF_NV_VER_PIC_PARAMS;
  stPic.inputWidth = pstC->u16W;
  stPic.inputHeight = pstC->u16H;
  stPic.inputPitch = (uint32_t)pstC->uCudaPitch;
  stPic.inputBuffer = stMap.mappedResource;
  stPic.outputBitstream = pstC->pvBsBuf;
  stPic.bufferFmt = stMap.mappedBufferFmt;
  stPic.pictureStruct = AF_NV_ENC_PIC_STRUCT_FRAME;
  stPic.frameIdx = pstC->u32FrameIdx++;
  stPic.inputTimeStamp = pstFrame->u64CaptureUs;
  bKey = (bForceIdr || (0u == stPic.frameIdx)) ? DM_TRUE : DM_FALSE;
  if (bKey)
  {
    stPic.encodePicFlags = AF_NV_ENC_PIC_FLAG_FORCEIDR | AF_NV_ENC_PIC_FLAG_OUTPUT_SPSPPS;
  }
  eSt = g_stNv.stFn.nvEncEncodePicture(pstC->pvEncoder, &stPic);
  if (AF_NV_ENC_SUCCESS == eSt)
  {
    iRc = af__nv_lock_and_copy(pstC, bKey, pstFrame->u64CaptureUs, pstOut);
  }
  else
  {
    DM_LOG_WARN("nvEncEncodePicture failed status=%d", (int)eSt);
    iRc = DM_IO;
  }
  (void)g_stNv.stFn.nvEncUnmapInputResource(pstC->pvEncoder, stMap.mappedResource);
  (void)g_stNv.pfCtxPop(&pPop);
  return iRc;
}

static int af__lin_nvenc_set_bitrate(dm_io void *pvCtx, dm_in uint32 u32AvgBps)
{
  af__nv_enc_ctx_st *pstC = (af__nv_enc_ctx_st *)pvCtx;
  af_nvenc_reconfig_params_st stRec;
  CUcontext pPop = NULL;
  af_nvenc_status_et eSt = AF_NV_ENC_SUCCESS;

  if ((NULL == pstC) || (0u == u32AvgBps) || (NULL == g_stNv.stFn.nvEncReconfigureEncoder))
  {
    return DM_INVALID;
  }
  if (CUDA_SUCCESS != g_stNv.pfCtxPush(pstC->pCuCtx)) { return DM_IO; }
  pstC->stCfg.rcParams.averageBitRate = u32AvgBps;
  pstC->stCfg.rcParams.maxBitRate = u32AvgBps;
  pstC->stCfg.rcParams.vbvBufferSize = (u32AvgBps / (uint32)pstC->u16Fps) * 2u;
  pstC->stCfg.rcParams.vbvInitialDelay = pstC->stCfg.rcParams.vbvBufferSize;
  memset(&stRec, 0, sizeof(stRec));
  stRec.version = AF_NV_VER_RECONFIG;
  stRec.reInitEncodeParams = pstC->stInit;
  stRec.reInitEncodeParams.encodeConfig = &pstC->stCfg;
  eSt = g_stNv.stFn.nvEncReconfigureEncoder(pstC->pvEncoder, &stRec);
  (void)g_stNv.pfCtxPop(&pPop);
  return (AF_NV_ENC_SUCCESS == eSt) ? DM_SUCCESS : DM_FAILD;
}

static void af__lin_nvenc_close(dm_io void *pvCtx)
{
  af__nv_close_ctx((af__nv_enc_ctx_st *)pvCtx);
}

static bool_t af__lin_nvenc_probe(dm_out bool_t *pbSupport444)
{
  af_lin_enc_cfg_st stCfg = {256u, 256u, 60u, 4000000u, DM_TRUE, DM_FALSE};
  void *pvCtx = NULL;
  bool_t bEff444 = DM_FALSE;
  bool_t bSps444 = DM_FALSE;
  uint8 *pu8Bg = NULL;
  af_lin_cap_frame_st stFrm;
  af_lin_enc_pkt_st stPkt;

  if (NULL != pbSupport444) { *pbSupport444 = DM_FALSE; }
  if (DM_SUCCESS != af__lin_nvenc_open(&stCfg, &pvCtx, &bEff444)) { return DM_FALSE; }
  if (bEff444)
  {
    pu8Bg = (uint8 *)dm_calloc_tag(1u, 256u * 256u * 4u, AF_TAG_STREAM);
    if (NULL != pu8Bg)
    {
      memset(&stFrm, 0, sizeof(stFrm));
      stFrm.pu8Data = pu8Bg;
      stFrm.u32Stride = 256u * 4u;
      stFrm.u32W = 256u;
      stFrm.u32H = 256u;
      stFrm.eFmt = AF_LIN_PIX_BGRA;
      stFrm.iDmaFd = -1;
      if ((DM_SUCCESS == af__lin_nvenc_encode(pvCtx, &stFrm, DM_TRUE, &stPkt)) &&
          (NULL != stPkt.pu8AnnexB))
      {
        bSps444 = af_lin_hevc_sps_is_444(stPkt.pu8AnnexB, stPkt.u32Len);
        dm_free_tag(stPkt.pu8AnnexB);
      }
      dm_free_tag(pu8Bg);
    }
  }
  af__lin_nvenc_close(pvCtx);
  if (NULL != pbSupport444) { *pbSupport444 = bSps444; }
  return DM_TRUE;
}

static const af_lin_enc_ops_st g_stNvencOps = {
    "nvenc",
    AF_LIN_ENC_NVENC,
    af__lin_nvenc_probe,
    af__lin_nvenc_open,
    af__lin_nvenc_encode,
    af__lin_nvenc_set_bitrate,
    af__lin_nvenc_close,
};

const af_lin_enc_ops_st *af_lin_enc_nvenc_ops(void)
{
  return &g_stNvencOps;
}
