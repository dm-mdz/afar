/**
 ******************************************************************************
 * @file    af_lin_nvenc_abi.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   零专有 SDK 依赖的 Apache-2.0 纯净 C11 NVENC 12.x/13.0 与 CUDA Driver 最小 ABI 声明。
 *          SPDX-License-Identifier: Apache-2.0
 ******************************************************************************
 */
#ifndef AF_LIN_NVENC_ABI_H
#define AF_LIN_NVENC_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* ============================ 1. CUDA Driver 最小 ABI ============================ */

typedef int CUresult;
typedef int CUdevice;
typedef void *CUcontext;
typedef void *CUstream;
typedef void *CUarray;
typedef void *CUgraphicsResource;
typedef uintptr_t CUdeviceptr;

#define CUDA_SUCCESS 0

typedef enum af_cu_memorytype
{
  AF_CU_MEMORYTYPE_HOST = 0x01,
  AF_CU_MEMORYTYPE_DEVICE = 0x02,
  AF_CU_MEMORYTYPE_ARRAY = 0x03
} af_cu_memorytype_et;

typedef struct af_cuda_memcpy2d
{
  size_t srcXInBytes;
  size_t srcY;
  af_cu_memorytype_et srcMemoryType;
  const void *srcHost;
  CUdeviceptr srcDevice;
  CUarray srcArray;
  size_t srcPitch;

  size_t dstXInBytes;
  size_t dstY;
  af_cu_memorytype_et dstMemoryType;
  void *dstHost;
  CUdeviceptr dstDevice;
  CUarray dstArray;
  size_t dstPitch;

  size_t WidthInBytes;
  size_t Height;
} af_cuda_memcpy2d_st;

typedef struct af_cu_egl_frame
{
  union
  {
    CUarray pArray[3];
    void *pPitch[3];
  } frame;
  uint32_t width;
  uint32_t height;
  uint32_t depth;
  uint32_t pitch;
  uint32_t planeCount;
  uint32_t numChannels;
  uint32_t frameType;
  uint32_t eglColorFormat;
  uint32_t cuFormat;
} af_cu_egl_frame_st;

typedef CUresult (*af_pfn_cu_init)(unsigned int flags);
typedef CUresult (*af_pfn_cu_device_get_count)(int *count);
typedef CUresult (*af_pfn_cu_device_get)(CUdevice *device, int ordinal);
typedef CUresult (*af_pfn_cu_ctx_create_v2)(CUcontext *pctx, unsigned int flags, CUdevice dev);
typedef CUresult (*af_pfn_cu_ctx_destroy_v2)(CUcontext ctx);
typedef CUresult (*af_pfn_cu_ctx_push_current_v2)(CUcontext ctx);
typedef CUresult (*af_pfn_cu_ctx_pop_current_v2)(CUcontext *pctx);
typedef CUresult (*af_pfn_cu_mem_alloc_pitch_v2)(CUdeviceptr *dptr, size_t *pPitch,
                                                 size_t widthInBytes, size_t height,
                                                 unsigned int elementSizeBytes);
typedef CUresult (*af_pfn_cu_mem_free_v2)(CUdeviceptr dptr);
typedef CUresult (*af_pfn_cu_memcpy_2d_v2)(const af_cuda_memcpy2d_st *pCopy);
typedef CUresult (*af_pfn_cu_graphics_egl_register_image)(CUgraphicsResource *pCudaResource,
                                                          void *image, unsigned int flags);
typedef CUresult (*af_pfn_cu_graphics_unregister_resource)(CUgraphicsResource resource);
typedef CUresult (*af_pfn_cu_graphics_resource_get_mapped_egl_frame)(
    af_cu_egl_frame_st *eglFrame, CUgraphicsResource resource, unsigned int index,
    unsigned int mipLevel);

/* ============================ 2. NVENC 12.x / 13.0 最小 ABI ============================ */

#define AF_NVENCAPI_MAJOR_VERSION 12u
#define AF_NVENCAPI_MINOR_VERSION 2u
#define AF_NVENCAPI_VERSION       (AF_NVENCAPI_MAJOR_VERSION | (AF_NVENCAPI_MINOR_VERSION << 24))
#define AF_NVENCAPI_STRUCT_VERSION_EX(api_ver, ver) \
  ((uint32_t)(api_ver) | ((uint32_t)(ver) << 16) | (0x7u << 28))
#define AF_NVENCAPI_STRUCT_VERSION(ver) AF_NVENCAPI_STRUCT_VERSION_EX(AF_NVENCAPI_VERSION, (ver))

typedef struct af_nvenc_guid
{
  uint32_t Data1;
  uint16_t Data2;
  uint16_t Data3;
  uint8_t Data4[8];
} af_nvenc_guid_st;

#define AF_NV_ENC_CODEC_HEVC_GUID_INIT \
  {0x790cdc88u, 0x4522u, 0x4d7bu, {0x94u, 0x25u, 0xbdu, 0xa9u, 0x97u, 0x5fu, 0x76u, 0x03u}}

#define AF_NV_ENC_HEVC_PROFILE_MAIN_GUID_INIT \
  {0xb514c39au, 0xb55bu, 0x40fau, {0x87u, 0x8fu, 0xf1u, 0x25u, 0x3bu, 0x4du, 0xfdu, 0xeau}}

#define AF_NV_ENC_HEVC_PROFILE_FREXT_GUID_INIT \
  {0x51ec32b5u, 0x1b4cu, 0x453cu, {0x9cu, 0xbdu, 0xb6u, 0x16u, 0xbdu, 0x62u, 0x13u, 0x41u}}

#define AF_NV_ENC_PRESET_P1_GUID_INIT \
  {0xfc0a8d3eu, 0x45f8u, 0x4cf8u, {0x80u, 0xc7u, 0x29u, 0x88u, 0x71u, 0x59u, 0x0eu, 0xbfu}}

#define AF_NV_ENC_PRESET_P3_GUID_INIT \
  {0x36850110u, 0x3a07u, 0x441fu, {0x94u, 0xd5u, 0x36u, 0x70u, 0x63u, 0x1fu, 0x91u, 0xf6u}}

#define AF_NV_ENC_PRESET_P4_GUID_INIT \
  {0x90a7b826u, 0xdf06u, 0x4862u, {0xb9u, 0xd2u, 0xcdu, 0x6du, 0x73u, 0xa0u, 0x86u, 0x81u}}

typedef enum af_nvenc_status
{
  AF_NV_ENC_SUCCESS = 0,
  AF_NV_ENC_ERR_NO_ENCODE_DEVICE = 1,
  AF_NV_ENC_ERR_UNSUPPORTED_DEVICE = 2,
  AF_NV_ENC_ERR_INVALID_ENCODERDEVICE = 3,
  AF_NV_ENC_ERR_INVALID_DEVICE = 4,
  AF_NV_ENC_ERR_DEVICE_NOT_EXIST = 5,
  AF_NV_ENC_ERR_INVALID_PTR = 6,
  AF_NV_ENC_ERR_INVALID_EVENT = 7,
  AF_NV_ENC_ERR_INVALID_PARAM = 8,
  AF_NV_ENC_ERR_INVALID_CALL = 9,
  AF_NV_ENC_ERR_OUT_OF_MEMORY = 10,
  AF_NV_ENC_ERR_ENCODER_NOT_INITIALIZED = 11,
  AF_NV_ENC_ERR_UNSUPPORTED_PARAM = 12,
  AF_NV_ENC_ERR_LOCK_BUSY = 13,
  AF_NV_ENC_ERR_NOT_ENOUGH_BUFFER = 14,
  AF_NV_ENC_ERR_INVALID_VERSION = 15,
  AF_NV_ENC_ERR_MAP_FAILED = 16,
  AF_NV_ENC_ERR_NEED_MORE_INPUT = 17,
  AF_NV_ENC_ERR_ENCODER_BUSY = 18,
  AF_NV_ENC_ERR_EVENT_NOT_REGISTERD = 19,
  AF_NV_ENC_ERR_GENERIC = 20,
  AF_NV_ENC_ERR_INCOMPATIBLE_CLIENT_KEY = 21,
  AF_NV_ENC_ERR_UNIMPLEMENTED = 22,
  AF_NV_ENC_ERR_RESOURCE_REGISTER_FAILED = 23,
  AF_NV_ENC_ERR_RESOURCE_NOT_REGISTERED = 24,
  AF_NV_ENC_ERR_RESOURCE_NOT_MAPPED = 25,
  AF_NV_ENC_ERR_NEED_MORE_OUTPUT = 26
} af_nvenc_status_et;

typedef enum af_nvenc_device_type
{
  AF_NV_ENC_DEVICE_TYPE_DIRECTX = 0x0,
  AF_NV_ENC_DEVICE_TYPE_CUDA = 0x1,
  AF_NV_ENC_DEVICE_TYPE_OPENGL = 0x2
} af_nvenc_device_type_et;

typedef enum af_nvenc_input_resource_type
{
  AF_NV_ENC_INPUT_RESOURCE_TYPE_DIRECTX = 0x0,
  AF_NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR = 0x1,
  AF_NV_ENC_INPUT_RESOURCE_TYPE_CUDAARRAY = 0x2,
  AF_NV_ENC_INPUT_RESOURCE_TYPE_OPENGL_TEX = 0x3
} af_nvenc_input_resource_type_et;

typedef enum af_nvenc_buffer_format
{
  AF_NV_ENC_BUFFER_FORMAT_UNDEFINED = 0x00000000,
  AF_NV_ENC_BUFFER_FORMAT_NV12 = 0x00000001,
  AF_NV_ENC_BUFFER_FORMAT_YV12 = 0x00000010,
  AF_NV_ENC_BUFFER_FORMAT_IYUV = 0x00000100,
  AF_NV_ENC_BUFFER_FORMAT_YUV444 = 0x00001000,
  AF_NV_ENC_BUFFER_FORMAT_ARGB = 0x01000000,
  AF_NV_ENC_BUFFER_FORMAT_ABGR = 0x10000000
} af_nvenc_buffer_format_et;

typedef enum af_nvenc_tuning_info
{
  AF_NV_ENC_TUNING_INFO_UNDEFINED = 0,
  AF_NV_ENC_TUNING_INFO_HIGH_QUALITY = 1,
  AF_NV_ENC_TUNING_INFO_LOW_LATENCY = 2,
  AF_NV_ENC_TUNING_INFO_ULTRA_LOW_LATENCY = 3,
  AF_NV_ENC_TUNING_INFO_LOSSLESS = 4
} af_nvenc_tuning_info_et;

typedef enum af_nvenc_rc_mode
{
  AF_NV_ENC_PARAMS_RC_CONSTQP = 0x0,
  AF_NV_ENC_PARAMS_RC_VBR = 0x1,
  AF_NV_ENC_PARAMS_RC_CBR = 0x2
} af_nvenc_rc_mode_et;

typedef enum af_nvenc_pic_struct
{
  AF_NV_ENC_PIC_STRUCT_FRAME = 0x01
} af_nvenc_pic_struct_et;

typedef enum af_nvenc_pic_type
{
  AF_NV_ENC_PIC_TYPE_P = 0x0,
  AF_NV_ENC_PIC_TYPE_B = 0x1,
  AF_NV_ENC_PIC_TYPE_I = 0x2,
  AF_NV_ENC_PIC_TYPE_IDR = 0x3,
  AF_NV_ENC_PIC_TYPE_BI = 0x4,
  AF_NV_ENC_PIC_TYPE_SKIPPED = 0x5,
  AF_NV_ENC_PIC_TYPE_INTRA_REFRESH = 0x6,
  AF_NV_ENC_PIC_TYPE_NONREF_P = 0x7
} af_nvenc_pic_type_et;

typedef enum af_nvenc_caps
{
  AF_NV_ENC_CAPS_SUPPORT_YUV444_ENCODE = 13,
  AF_NV_ENC_CAPS_WIDTH_MAX = 20,
  AF_NV_ENC_CAPS_HEIGHT_MAX = 21
} af_nvenc_caps_et;

#define AF_NV_ENC_PIC_FLAG_FORCEINTRA    0x01u
#define AF_NV_ENC_PIC_FLAG_FORCEIDR      0x02u
#define AF_NV_ENC_PIC_FLAG_OUTPUT_SPSPPS 0x04u
#define AF_NV_ENC_PIC_FLAG_EOS           0x08u

#define AF_NV_ENC_INFINITE_GOPLENGTH     0xFFFFFFFFu

typedef void *af_nvenc_input_ptr_t;
typedef void *af_nvenc_output_ptr_t;
typedef void *af_nvenc_registered_ptr_t;

typedef struct af_nvenc_open_session_ex_params
{
  uint32_t version;
  af_nvenc_device_type_et deviceType;
  void *device;
  void *reserved;
  uint32_t apiVersion;
  uint32_t reserved1[253];
  void *reserved2[64];
} af_nvenc_open_session_ex_params_st;

typedef struct af_nvenc_caps_param
{
  uint32_t version;
  af_nvenc_caps_et capsToQuery;
  uint32_t reserved[62];
} af_nvenc_caps_param_st;

typedef struct af_nvenc_qp
{
  uint32_t qpInterP;
  uint32_t qpInterB;
  uint32_t qpIntra;
} af_nvenc_qp_st;

typedef struct af_nvenc_rc_params
{
  uint32_t version;
  af_nvenc_rc_mode_et rateControlMode;
  af_nvenc_qp_st constQP;
  uint32_t averageBitRate;
  uint32_t maxBitRate;
  uint32_t vbvBufferSize;
  uint32_t vbvInitialDelay;
  uint32_t bitFields;
  af_nvenc_qp_st minQP;
  af_nvenc_qp_st maxQP;
  af_nvenc_qp_st initialRCQP;
  uint32_t temporallayerIdxMask;
  uint8_t temporalLayerQP[8];
  uint8_t targetQuality;
  uint8_t targetQualityLSB;
  uint16_t lookaheadDepth;
  uint8_t lowDelayKeyFrameScale;
  int8_t yDcQPIndexOffset;
  int8_t uDcQPIndexOffset;
  int8_t vDcQPIndexOffset;
  uint32_t qpMapMode;
  uint32_t multiPass;
  uint32_t alphaLayerBitrateRatio;
  int8_t cbQPIndexOffset;
  int8_t crQPIndexOffset;
  uint16_t reserved2;
  uint32_t lookaheadLevel;
  uint32_t reserved[3];
} af_nvenc_rc_params_st;

typedef struct af_nvenc_hevc_vui
{
  uint32_t overscanInfoPresentFlag;
  uint32_t overscanInfo;
  uint32_t videoSignalTypePresentFlag;
  uint32_t videoFormat;
  uint32_t videoFullRangeFlag;
  uint32_t colourDescriptionPresentFlag;
  uint32_t colourPrimaries;
  uint32_t transferCharacteristics;
  uint32_t colourMatrix;
  uint32_t chromaSampleLocationFlag;
  uint32_t chromaSampleLocationTop;
  uint32_t chromaSampleLocationBot;
  uint32_t bitstreamRestrictionFlag;
  uint32_t reserved[15];
} af_nvenc_hevc_vui_st;

typedef struct af_nvenc_config_hevc
{
  uint32_t level;
  uint32_t tier;
  uint32_t minCUSize;
  uint32_t maxCUSize;
  uint32_t bitFields;
  uint32_t idrPeriod;
  uint32_t intraRefreshPeriod;
  uint32_t intraRefreshCnt;
  uint32_t maxNumRefFramesInDPB;
  uint32_t ltrNumFrames;
  uint32_t vpsId;
  uint32_t spsId;
  uint32_t ppsId;
  uint32_t sliceMode;
  uint32_t sliceModeData;
  uint32_t maxTemporalLayersMinus1;
  af_nvenc_hevc_vui_st hevcVUIParameters;
  uint32_t ltrTrustMode;
  uint32_t useBFramesAsRef;
  uint32_t numRefL0;
  uint32_t numRefL1;
  uint32_t outputBitDepth;
  uint32_t inputBitDepth;
  uint32_t tfLevel;
  uint32_t reserved1[214];
  void *reserved2[64];
} af_nvenc_config_hevc_st;

/* Bitfield helpers for af_nvenc_config_hevc_st.bitFields */
#define AF_NV_HEVC_BF_REPEAT_SPSPPS (1u << 7)
#define AF_NV_HEVC_BF_CHROMA_SHIFT  9u
#define AF_NV_HEVC_BF_CHROMA_MASK   (3u << AF_NV_HEVC_BF_CHROMA_SHIFT)

typedef union af_nvenc_codec_config
{
  af_nvenc_config_hevc_st hevcConfig;
  uint32_t reserved[320];
} af_nvenc_codec_config_ut;

typedef struct af_nvenc_config
{
  uint32_t version;
  af_nvenc_guid_st profileGUID;
  uint32_t gopLength;
  int32_t frameIntervalP;
  uint32_t monoChromeEncoding;
  uint32_t frameFieldMode;
  uint32_t mvPrecision;
  af_nvenc_rc_params_st rcParams;
  af_nvenc_codec_config_ut encodeCodecConfig;
  uint32_t reserved[278];
  void *reserved2[64];
} af_nvenc_config_st;

typedef struct af_nvenc_preset_config
{
  uint32_t version;
  uint32_t reserved;
  af_nvenc_config_st presetCfg;
  uint32_t reserved1[256];
  void *reserved2[64];
} af_nvenc_preset_config_st;

typedef struct af_nvenc_me_hint_counts
{
  uint32_t bitFields;
  uint32_t reserved1[3];
} af_nvenc_me_hint_counts_st;

typedef struct af_nvenc_init_params
{
  uint32_t version;
  af_nvenc_guid_st encodeGUID;
  af_nvenc_guid_st presetGUID;
  uint32_t encodeWidth;
  uint32_t encodeHeight;
  uint32_t darWidth;
  uint32_t darHeight;
  uint32_t frameRateNum;
  uint32_t frameRateDen;
  uint32_t enableEncodeAsync;
  uint32_t enablePTD;
  uint32_t bitFields;
  uint32_t privDataSize;
  uint32_t reserved;
  void *privData;
  af_nvenc_config_st *encodeConfig;
  uint32_t maxEncodeWidth;
  uint32_t maxEncodeHeight;
  af_nvenc_me_hint_counts_st maxMEHintCountsPerBlock[2];
  af_nvenc_tuning_info_et tuningInfo;
  af_nvenc_buffer_format_et bufferFormat;
  uint32_t numStateBuffers;
  uint32_t outputStatsLevel;
  uint32_t reserved1[285];
  void *reserved2[64];
} af_nvenc_init_params_st;

typedef struct af_nvenc_reconfig_params
{
  uint32_t version;
  af_nvenc_init_params_st reInitEncodeParams;
  uint32_t bitFields;
} af_nvenc_reconfig_params_st;

typedef struct af_nvenc_create_input_buf
{
  uint32_t version;
  uint32_t width;
  uint32_t height;
  uint32_t memoryHeap;
  af_nvenc_buffer_format_et bufferFmt;
  uint32_t reserved;
  af_nvenc_input_ptr_t inputBuffer;
  void *pSysMemBuffer;
  uint32_t reserved1[57];
  void *reserved2[63];
} af_nvenc_create_input_buf_st;

typedef struct af_nvenc_lock_input_buf
{
  uint32_t version;
  uint32_t bitFields;
  af_nvenc_input_ptr_t inputBuffer;
  void *bufferDataPtr;
  uint32_t pitch;
  uint32_t reserved1[251];
  void *reserved2[64];
} af_nvenc_lock_input_buf_st;

typedef struct af_nvenc_create_bitstream_buf
{
  uint32_t version;
  uint32_t size;
  uint32_t memoryHeap;
  uint32_t reserved;
  af_nvenc_output_ptr_t bitstreamBuffer;
  void *bitstreamBufferPtr;
  uint32_t reserved1[58];
  void *reserved2[64];
} af_nvenc_create_bitstream_buf_st;

typedef struct af_nvenc_lock_bitstream
{
  uint32_t version;
  uint32_t bitFields;
  af_nvenc_output_ptr_t outputBitstream;
  uint32_t *sliceOffsets;
  uint32_t frameIdx;
  uint32_t hwEncodeStatus;
  uint32_t numSlices;
  uint32_t bitstreamSizeInBytes;
  uint64_t outputTimeStamp;
  uint64_t outputDuration;
  void *bitstreamBufferPtr;
  af_nvenc_pic_type_et pictureType;
  af_nvenc_pic_struct_et pictureStruct;
  uint32_t frameAvgQP;
  uint32_t frameSatd;
  uint32_t ltrFrameIdx;
  uint32_t ltrFrameBitmap;
  uint32_t temporalId;
  uint32_t intraMBCount;
  uint32_t interMBCount;
  int32_t averageMVX;
  int32_t averageMVY;
  uint32_t alphaLayerSizeInBytes;
  uint32_t reserved[218];
  void *reserved2[64];
} af_nvenc_lock_bitstream_st;

typedef struct af_nvenc_register_resource
{
  uint32_t version;
  af_nvenc_input_resource_type_et resourceType;
  uint32_t width;
  uint32_t height;
  uint32_t pitch;
  uint32_t subResourceIndex;
  void *resourceToRegister;
  af_nvenc_registered_ptr_t registeredResource;
  af_nvenc_buffer_format_et bufferFormat;
  uint32_t bufferUsage;
  void *pInputFencePoint;
  uint32_t chromaOffset[2];
  uint32_t chromaOffsetIn[2];
  uint32_t reservedInt[244];
  void *reservedPtr[61];
} af_nvenc_register_resource_st;

typedef struct af_nvenc_map_input_resource
{
  uint32_t version;
  uint32_t subResourceIndex;
  void *inputResource;
  af_nvenc_registered_ptr_t registeredResource;
  af_nvenc_input_ptr_t mappedResource;
  af_nvenc_buffer_format_et mappedBufferFmt;
  uint32_t reserved1[251];
  void *reserved2[63];
} af_nvenc_map_input_resource_st;

typedef struct af_nvenc_pic_params
{
  uint32_t version;
  uint32_t inputWidth;
  uint32_t inputHeight;
  uint32_t inputPitch;
  uint32_t encodePicFlags;
  uint32_t frameIdx;
  uint64_t inputTimeStamp;
  uint64_t inputDuration;
  af_nvenc_input_ptr_t inputBuffer;
  af_nvenc_output_ptr_t outputBitstream;
  void *completionEvent;
  af_nvenc_buffer_format_et bufferFmt;
  af_nvenc_pic_struct_et pictureStruct;
  af_nvenc_pic_type_et pictureType;
  struct
  {
    uint32_t reserved[256];
    void *reserved2[64];
  } codecPicParams;
  af_nvenc_me_hint_counts_st meHintCountsPerBlock[2];
  void *meExternalHints;
  uint32_t reserved1[6];
  void *reserved2[2];
  int8_t *qpDeltaMap;
  uint32_t qpDeltaMapSize;
  uint32_t reservedBitFields;
  uint16_t meHintRefPicDist[2];
  af_nvenc_input_ptr_t alphaBuffer;
  void *meExternalSbHints;
  uint32_t meSbHintsCount;
  uint32_t stateBufferIdx;
  af_nvenc_output_ptr_t outputReconBuffer;
  uint32_t reserved3[284];
  void *reserved4[57];
} af_nvenc_pic_params_st;

typedef struct af_nvenc_api_fn_list
{
  uint32_t version;
  uint32_t reserved;
  af_nvenc_status_et (*nvEncOpenEncodeSession)(void *device, uint32_t deviceType, void **encoder);
  af_nvenc_status_et (*nvEncGetEncodeGUIDCount)(void *encoder, uint32_t *count);
  af_nvenc_status_et (*nvEncGetEncodeProfileGUIDCount)(void *encoder, af_nvenc_guid_st encodeGUID,
                                                       uint32_t *count);
  af_nvenc_status_et (*nvEncGetEncodeProfileGUIDs)(void *encoder, af_nvenc_guid_st encodeGUID,
                                                   af_nvenc_guid_st *profileGUIDs,
                                                   uint32_t guidArraySize, uint32_t *guidCount);
  af_nvenc_status_et (*nvEncGetEncodeGUIDs)(void *encoder, af_nvenc_guid_st *GUIDs,
                                            uint32_t guidArraySize, uint32_t *guidCount);
  af_nvenc_status_et (*nvEncGetInputFormatCount)(void *encoder, af_nvenc_guid_st encodeGUID,
                                                 uint32_t *count);
  af_nvenc_status_et (*nvEncGetInputFormats)(void *encoder, af_nvenc_guid_st encodeGUID,
                                             af_nvenc_buffer_format_et *inputFmts,
                                             uint32_t inputFmtArraySize, uint32_t *inputFmtCount);
  af_nvenc_status_et (*nvEncGetEncodeCaps)(void *encoder, af_nvenc_guid_st encodeGUID,
                                           af_nvenc_caps_param_st *capsParam, int *capsVal);
  af_nvenc_status_et (*nvEncGetEncodePresetCount)(void *encoder, af_nvenc_guid_st encodeGUID,
                                                  uint32_t *count);
  af_nvenc_status_et (*nvEncGetEncodePresetGUIDs)(void *encoder, af_nvenc_guid_st encodeGUID,
                                                  af_nvenc_guid_st *presetGUIDs,
                                                  uint32_t guidArraySize, uint32_t *guidCount);
  af_nvenc_status_et (*nvEncGetEncodePresetConfig)(void *encoder, af_nvenc_guid_st encodeGUID,
                                                   af_nvenc_guid_st presetGUID,
                                                   af_nvenc_preset_config_st *presetConfig);
  af_nvenc_status_et (*nvEncInitializeEncoder)(void *encoder, af_nvenc_init_params_st *createParams);
  af_nvenc_status_et (*nvEncCreateInputBuffer)(void *encoder,
                                               af_nvenc_create_input_buf_st *createInputBufParams);
  af_nvenc_status_et (*nvEncDestroyInputBuffer)(void *encoder, af_nvenc_input_ptr_t inputBuffer);
  af_nvenc_status_et (*nvEncCreateBitstreamBuffer)(
      void *encoder, af_nvenc_create_bitstream_buf_st *createBitstreamBufParams);
  af_nvenc_status_et (*nvEncDestroyBitstreamBuffer)(void *encoder,
                                                    af_nvenc_output_ptr_t bitstreamBuffer);
  af_nvenc_status_et (*nvEncEncodePicture)(void *encoder, af_nvenc_pic_params_st *encodePicParams);
  af_nvenc_status_et (*nvEncLockBitstream)(void *encoder,
                                           af_nvenc_lock_bitstream_st *lockBitstreamParams);
  af_nvenc_status_et (*nvEncUnlockBitstream)(void *encoder, af_nvenc_output_ptr_t bitstreamBuffer);
  af_nvenc_status_et (*nvEncLockInputBuffer)(void *encoder,
                                             af_nvenc_lock_input_buf_st *lockInputBufParams);
  af_nvenc_status_et (*nvEncUnlockInputBuffer)(void *encoder, af_nvenc_input_ptr_t inputBuffer);
  void *nvEncGetEncodeStats;
  void *nvEncGetSequenceParams;
  void *nvEncRegisterAsyncEvent;
  void *nvEncUnregisterAsyncEvent;
  af_nvenc_status_et (*nvEncMapInputResource)(void *encoder,
                                              af_nvenc_map_input_resource_st *mapParams);
  af_nvenc_status_et (*nvEncUnmapInputResource)(void *encoder,
                                                af_nvenc_input_ptr_t mappedInputBuffer);
  af_nvenc_status_et (*nvEncDestroyEncoder)(void *encoder);
  void *nvEncInvalidateRefFrames;
  af_nvenc_status_et (*nvEncOpenEncodeSessionEx)(af_nvenc_open_session_ex_params_st *openParams,
                                                 void **encoder);
  af_nvenc_status_et (*nvEncRegisterResource)(void *encoder,
                                              af_nvenc_register_resource_st *regParams);
  af_nvenc_status_et (*nvEncUnregisterResource)(void *encoder,
                                                af_nvenc_registered_ptr_t registeredResource);
  af_nvenc_status_et (*nvEncReconfigureEncoder)(void *encoder,
                                                af_nvenc_reconfig_params_st *reInitParams);
  void *reserved1;
  void *nvEncCreateMVBuffer;
  void *nvEncDestroyMVBuffer;
  void *nvEncRunMotionEstimationOnly;
  const char *(*nvEncGetLastErrorString)(void *encoder);
  void *nvEncSetIOCudaStreams;
  af_nvenc_status_et (*nvEncGetEncodePresetConfigEx)(void *encoder, af_nvenc_guid_st encodeGUID,
                                                     af_nvenc_guid_st presetGUID,
                                                     af_nvenc_tuning_info_et tuningInfo,
                                                     af_nvenc_preset_config_st *presetConfig);
  void *nvEncGetSequenceParamEx;
  void *nvEncRestoreEncoderState;
  void *nvEncLookaheadPicture;
  void *reserved2[275];
} af_nvenc_api_fn_list_st;

typedef af_nvenc_status_et (*af_pfn_nvenc_get_max_ver)(uint32_t *version);
typedef af_nvenc_status_et (*af_pfn_nvenc_create_instance)(af_nvenc_api_fn_list_st *functionList);

#ifdef __cplusplus
}
#endif

#endif /* AF_LIN_NVENC_ABI_H */
