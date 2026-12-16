/**
 * @file    af_json.c
 * @brief   yyjson 0.13.0 SLUB 标签分配器与敏感内存强制擦零封装实现。
 */
#include "base/af_json.h"
#include "base/af_rt.h"

#include <dm/mem.h>

#include <stdalign.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

typedef struct af__json_sens_hdr
{
  _Alignas(16) size_t uSize;
} af__json_sens_hdr_st;

static _Atomic(af_json_free_hook_fn) g_pfFreeHook = NULL;

static void *af__json_std_malloc(void *pvCtx, size_t uSize)
{
  (void)pvCtx;
  if (0u == uSize)
  {
    uSize = 1u;
  }
  return dm_malloc_tag(uSize, AF_TAG_JSON);
}

static void *af__json_std_realloc(void *pvCtx, void *pvPtr, size_t uOldSize, size_t uSize)
{
  (void)pvCtx;
  (void)uOldSize;
  if (NULL == pvPtr)
  {
    return af__json_std_malloc(NULL, uSize);
  }
  if (0u == uSize)
  {
    dm_free_tag(pvPtr);
    return NULL;
  }
  return dm_realloc_tag(pvPtr, uSize);
}

static void af__json_std_free(void *pvCtx, void *pvPtr)
{
  (void)pvCtx;
  if (NULL != pvPtr)
  {
    dm_free_tag(pvPtr);
  }
}

static void *af__json_sens_malloc(void *pvCtx, size_t uSize)
{
  af__json_sens_hdr_st *pstHdr = NULL;
  size_t uAlloc = 0u;

  (void)pvCtx;
  if (uSize > (SIZE_MAX - sizeof(*pstHdr)))
  {
    return NULL;
  }
  uAlloc = sizeof(*pstHdr) + uSize;
  pstHdr = (af__json_sens_hdr_st *)dm_malloc_tag(uAlloc, AF_TAG_SECRET);
  if (NULL == pstHdr)
  {
    return NULL;
  }
  pstHdr->uSize = uSize;
  return (void *)(pstHdr + 1);
}

static void af__json_sens_free(void *pvCtx, void *pvPtr)
{
  af__json_sens_hdr_st *pstHdr = NULL;
  size_t uPayload = 0u;

  af_json_free_hook_fn pfHook = NULL;

  (void)pvCtx;
  if (NULL == pvPtr)
  {
    return;
  }
  pstHdr = ((af__json_sens_hdr_st *)pvPtr) - 1;
  uPayload = pstHdr->uSize;
  dm_mem_zeroize(pstHdr, sizeof(*pstHdr) + uPayload);
  pfHook = atomic_load(&g_pfFreeHook);
  if (NULL != pfHook)
  {
    pfHook(pvPtr, uPayload);
  }
  dm_free_tag(pstHdr);
}

static void *af__json_sens_realloc(void *pvCtx, void *pvPtr, size_t uOldSize, size_t uSize)
{
  af__json_sens_hdr_st *pstOld = NULL;
  void *pvNew = NULL;
  size_t uCopy = 0u;

  (void)uOldSize;
  if (NULL == pvPtr)
  {
    return af__json_sens_malloc(pvCtx, uSize);
  }
  if (0u == uSize)
  {
    af__json_sens_free(pvCtx, pvPtr);
    return NULL;
  }
  pstOld = ((af__json_sens_hdr_st *)pvPtr) - 1;
  pvNew = af__json_sens_malloc(pvCtx, uSize);
  if (NULL == pvNew)
  {
    return NULL;
  }
  uCopy = (pstOld->uSize < uSize) ? pstOld->uSize : uSize;
  if (uCopy > 0u)
  {
    memcpy(pvNew, pvPtr, uCopy);
  }
  af__json_sens_free(pvCtx, pvPtr);
  return pvNew;
}

static const yyjson_alc g_stStdAlc = {
  af__json_std_malloc,
  af__json_std_realloc,
  af__json_std_free,
  NULL
};

static const yyjson_alc g_stSensAlc = {
  af__json_sens_malloc,
  af__json_sens_realloc,
  af__json_sens_free,
  NULL
};

const yyjson_alc *af_json_alc(void)
{
  return &g_stStdAlc;
}

const yyjson_alc *af_json_alc_sensitive(void)
{
  return &g_stSensAlc;
}

static yyjson_doc *af__json_read_impl(const char *pcText, size_t uLen, size_t uMax,
                                      const yyjson_alc *pstAlc, int *piErr)
{
  yyjson_read_err stErr;
  yyjson_doc *pstDoc = NULL;

  if (NULL != piErr)
  {
    *piErr = DM_SUCCESS;
  }
  if ((NULL == pcText) || (0u == uLen))
  {
    if (NULL != piErr)
    {
      *piErr = DM_INVALID;
    }
    return NULL;
  }
  if ((uMax > 0u) && (uLen > uMax))
  {
    if (NULL != piErr)
    {
      *piErr = AF_ERR_TOO_BIG;
    }
    return NULL;
  }
  memset(&stErr, 0, sizeof(stErr));
  pstDoc = yyjson_read_opts((char *)(uintptr_t)pcText, uLen, YYJSON_READ_NOFLAG, pstAlc, &stErr);
  if (NULL == pstDoc)
  {
    if (NULL != piErr)
    {
      *piErr = (YYJSON_READ_ERROR_MEMORY_ALLOCATION == stErr.code) ? DM_ALLOC : DM_INVALID;
    }
  }
  return pstDoc;
}

yyjson_doc *af_json_read(dm_in const char *pcText, dm_in size_t uLen, dm_in size_t uMax,
                         dm_out int *piErr)
{
  return af__json_read_impl(pcText, uLen, uMax, &g_stStdAlc, piErr);
}

yyjson_doc *af_json_read_sensitive(dm_in const char *pcText, dm_in size_t uLen, dm_in size_t uMax,
                                   dm_out int *piErr)
{
  return af__json_read_impl(pcText, uLen, uMax, &g_stSensAlc, piErr);
}

char *af_json_write_mut(dm_in const yyjson_mut_doc *pstDoc, dm_out size_t *puLen)
{
  if (NULL == pstDoc)
  {
    if (NULL != puLen)
    {
      *puLen = 0u;
    }
    return NULL;
  }
  return yyjson_mut_write_opts(pstDoc, YYJSON_WRITE_NOFLAG, &g_stStdAlc, puLen, NULL);
}

char *af_json_write_mut_sensitive(dm_in const yyjson_mut_doc *pstDoc, dm_out size_t *puLen)
{
  if (NULL == pstDoc)
  {
    if (NULL != puLen)
    {
      *puLen = 0u;
    }
    return NULL;
  }
  return yyjson_mut_write_opts(pstDoc, YYJSON_WRITE_NOFLAG, &g_stSensAlc, puLen, NULL);
}

void af_json_free_str(dm_io char *pcText)
{
  af__json_std_free(NULL, pcText);
}

void af_json_free_str_sensitive(dm_io char *pcText)
{
  af__json_sens_free(NULL, pcText);
}

void af_json_set_test_free_hook(dm_in af_json_free_hook_fn pfHook)
{
  atomic_store(&g_pfFreeHook, pfHook);
}
