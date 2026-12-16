/**
 ******************************************************************************
 * @file    mem.c
 * @brief   dm 极简 SLUB（8 档防碎片 + TLS 弹夹 + 空页还 OS）+ 现网标签/Double-Free 定位。
 ******************************************************************************
 */

#include <dm/mem.h>
#include <dm.h>
#include <errno.h>
#include <stdalign.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <sys/mman.h>
#endif

#if defined(__SANITIZE_ADDRESS__)
#define DM__SLUB_BYPASS 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define DM__SLUB_BYPASS 1
#else
#define DM__SLUB_BYPASS 0
#endif
#else
#define DM__SLUB_BYPASS 0
#endif

#define DM__CLS_NUM 8u
#define DM__CLS_BIG 0xFEu
#define DM__MAGIC_LIVE 0xA5u
#define DM__MAGIC_FREE 0x5Au
#define DM__PAGE_BYTES 65536u
#define DM__TLS_CAP 32u
#define DM__TLS_BATCH 16u
#define DM__SHARDS 16u
/* 每档保留至多 16 页（1 MB）空闲热页滞回，消除 1 MB 级批分配/释放的 mmap/munmap 抖动；
 * dm_mem_trim() 会无条件冲刷并归还全部空页给操作系统。 */
#define DM__KEEP_EMPTY 16u

typedef struct dm__slab_page dm__slab_page_st;

/* 16 字节对齐块头：0 额外膨胀 */
typedef struct
{
  uint32 u32Size; /* 请求字节数（同档 realloc 原地 O(1) 返回） */
  uint16 u16Tag;  /* 业务标签 ID */
  uint8 u8Cls;    /* 0..7 = SLUB 档位；0xFE = >4KB 系统 malloc */
  uint8 u8Magic;  /* 0xA5=存活 / 0x5A=已释放（现网 1 条指令拦 Double-Free） */
  void *pvPage;   /* SLUB 块指页头；大块存 64 位真实 uSize */
} dm__mem_hdr_st;

_Static_assert(sizeof(dm__mem_hdr_st) == 16u, "dm__mem_hdr_st must be 16 bytes");

struct dm__slab_page
{
  dm__slab_page_st *pstPrev;
  dm__slab_page_st *pstNext;
  void *pvFree;
  uint16 u16InUse;
  uint16 u16Total;
  uint8 u8Cls;
  uint8 u8InEmpty;
};

#if !DM__SLUB_BYPASS
#if defined(_WIN32)
typedef SRWLOCK dm__lock_t;
static inline void dm__lock_init(dm__lock_t *l)
{
  InitializeSRWLock(l);
}
static inline void dm__lock_acq(dm__lock_t *l)
{
  AcquireSRWLockExclusive(l);
}
static inline int dm__lock_try(dm__lock_t *l)
{
  return TryAcquireSRWLockExclusive(l) != 0;
}
static inline void dm__lock_rel(dm__lock_t *l)
{
  ReleaseSRWLockExclusive(l);
}
static inline void *dm__os_alloc(void)
{
  return VirtualAlloc(NULL, DM__PAGE_BYTES, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
}
static inline void dm__os_free(void *p)
{
  if (p)
  {
    VirtualFree(p, 0, MEM_RELEASE);
  }
}
#else
typedef pthread_mutex_t dm__lock_t;
static inline void dm__lock_init(dm__lock_t *l)
{
  pthread_mutex_init(l, NULL);
}
static inline void dm__lock_acq(dm__lock_t *l)
{
  pthread_mutex_lock(l);
}
static inline int dm__lock_try(dm__lock_t *l)
{
  return pthread_mutex_trylock(l) == 0;
}
static inline void dm__lock_rel(dm__lock_t *l)
{
  pthread_mutex_unlock(l);
}
static inline void *dm__os_alloc(void)
{
  void *p = mmap(NULL, DM__PAGE_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  return (p == MAP_FAILED) ? NULL : p;
}
static inline void dm__os_free(void *p)
{
  if (p)
  {
    munmap(p, DM__PAGE_BYTES);
  }
}
#endif

typedef struct
{
  _Alignas(128) dm__lock_t stLock;
  dm__slab_page_st *pstPartial;
  dm__slab_page_st *pstEmpty;
  uint32 u32Pages, u32EmptyPages;
  uint64 u64Active, u64OsAlloc, u64OsFree;
} dm__cls_pool_st;

typedef struct
{
  void *apvHead[DM__CLS_NUM];
  uint16 au16Cnt[DM__CLS_NUM];
  uint32 u32Shard;
} dm__tls_st;

static const uint32 g_au32ClsCap[DM__CLS_NUM] = {32u, 64u, 128u, 256u, 512u, 1024u, 2048u, 4096u};
static dm__cls_pool_st g_astPools[DM__CLS_NUM];
static _Thread_local dm__tls_st *g_pstTls = NULL;
static _Thread_local uint8 g_u8NoTls = 0u;
#endif /* !DM__SLUB_BYPASS */

typedef struct
{
  _Alignas(128) _Atomic int64 ai64Bytes[DM_MEM_TAG_COUNT];
  _Atomic int64 ai64Blocks[DM_MEM_TAG_COUNT];
  _Atomic uint64 au64Allocs[DM_MEM_TAG_COUNT];
} dm__tag_shard_st;

static dm__tag_shard_st g_astShards[DM__SHARDS];
static _Atomic uint32 g_u32NextShard = 0u;
static _Atomic uint64 g_u64BadFrees = 0u;
static _Thread_local uint32 g_u32Shard = 0u;

static _Atomic(const char *) g_apcTagName[DM_MEM_TAG_COUNT] = {
    [DM_MEM_TAG_UV_LOOP] = "uv_loop",
    [DM_MEM_TAG_UV_TIMER] = "uv_timer",
    [DM_MEM_TAG_UV_ASYNC] = "uv_async",
    [DM_MEM_TAG_UV_TCP] = "uv_tcp",
    [DM_MEM_TAG_UV_PIPE] = "uv_pipe",
    [DM_MEM_TAG_UV_FS] = "uv_fs",
    [DM_MEM_TAG_UV_WORK] = "uv_work",
    [DM_MEM_TAG_UV_DNS] = "uv_dns",
    [DM_MEM_TAG_UV_SIGNAL] = "uv_signal",
    [DM_MEM_TAG_UV_OTHER] = "uv_other",
    [DM_MEM_TAG_LINK_CALLBACK] = "link_callback",
    [DM_MEM_TAG_LINK_CONN] = "link_conn",
    [DM_MEM_TAG_LINK_SESSION] = "link_session",
    [DM_MEM_TAG_LINK_FRAME] = "link_frame",
    [DM_MEM_TAG_LINK_TX] = "link_tx",
    [DM_MEM_TAG_LINK_RX] = "link_rx",
    [DM_MEM_TAG_INFRA_HASH] = "infra.hash",
    [DM_MEM_TAG_INFRA_FLOCK] = "infra.flock",
    [DM_MEM_TAG_INFRA_OS] = "infra.os",
    [DM_MEM_TAG_SERVICE_GATHER] = "svc.gather",
    [DM_MEM_TAG_MOD] = "mod",
    [DM_MEM_TAG_SCENARIO] = "scenario",
};

/* ============================ SLUB 内部引擎 ============================ */
#if !DM__SLUB_BYPASS

#if defined(_WIN32)
static INIT_ONCE g_stOnce = INIT_ONCE_STATIC_INIT;
static DWORD g_dwFls = FLS_OUT_OF_INDEXES;
#else
static pthread_once_t g_stOnce = PTHREAD_ONCE_INIT;
static pthread_key_t g_stKey;
static int g_iKeyOk = 0;
#endif

static inline void **dm__next(dm__mem_hdr_st *h)
{
  return (void **)(h + 1);
}

static inline uint8 dm__cls(size_t uSize)
{
  uint8 c = 0u;
  for (c = 0u; c < DM__CLS_NUM; c++)
  {
    if (uSize <= g_au32ClsCap[c])
    {
      return c;
    }
  }
  return DM__CLS_BIG;
}

static void dm__list_add(dm__slab_page_st **ppH, dm__slab_page_st *p)
{
  p->pstPrev = NULL;
  p->pstNext = *ppH;
  if (*ppH)
  {
    (*ppH)->pstPrev = p;
  }
  *ppH = p;
}

static void dm__list_del(dm__slab_page_st **ppH, dm__slab_page_st *p)
{
  if (p->pstPrev)
  {
    p->pstPrev->pstNext = p->pstNext;
  }
  else
  {
    *ppH = p->pstNext;
  }
  if (p->pstNext)
  {
    p->pstNext->pstPrev = p->pstPrev;
  }
  p->pstPrev = p->pstNext = NULL;
}

static dm__slab_page_st *dm__page_new(uint8 u8Cls)
{
  uint8 *pu8Raw = (uint8 *)dm__os_alloc();
  uint32 u32Stride = (uint32)sizeof(dm__mem_hdr_st) + g_au32ClsCap[u8Cls];
  uint32 u32Off = 64u;
  uint16 u16Cnt = 0u;
  void *pvHead = NULL;
  dm__slab_page_st *p = NULL;

  if (!pu8Raw)
  {
    return NULL;
  }
  p = (dm__slab_page_st *)pu8Raw;
  memset(p, 0, sizeof(*p));
  p->u8Cls = u8Cls;
  while ((u32Off + u32Stride) <= DM__PAGE_BYTES)
  {
    dm__mem_hdr_st *h = (dm__mem_hdr_st *)(pu8Raw + u32Off);
    h->u8Cls = u8Cls;
    h->u8Magic = DM__MAGIC_FREE;
    h->pvPage = p;
    *dm__next(h) = pvHead;
    pvHead = h;
    u32Off += u32Stride;
    u16Cnt++;
  }
  p->pvFree = pvHead;
  p->u16Total = u16Cnt;
  return p;
}

static void dm__pool_free_list(uint8 u8Cls, dm__mem_hdr_st *pstL, int iTryOnly)
{
  dm__cls_pool_st *pstPool = &g_astPools[u8Cls];
  dm__slab_page_st *pstUnmap = NULL;

  if (iTryOnly)
  {
    if (!dm__lock_try(&pstPool->stLock))
    {
      return;
    }
  }
  else
  {
    dm__lock_acq(&pstPool->stLock);
  }

  while (pstL)
  {
    dm__mem_hdr_st *pstNx = (dm__mem_hdr_st *)(*dm__next(pstL));
    dm__slab_page_st *pstPg = (dm__slab_page_st *)pstL->pvPage;
    int iWasFull = (pstPg->u16InUse == pstPg->u16Total);

    *dm__next(pstL) = pstPg->pvFree;
    pstPg->pvFree = pstL;
    pstPg->u16InUse--;
    pstPool->u64Active--;

    if (0u == pstPg->u16InUse)
    {
      if (!iWasFull)
      {
        dm__list_del(&pstPool->pstPartial, pstPg);
      }
      if (pstPool->u32EmptyPages < DM__KEEP_EMPTY)
      {
        pstPg->u8InEmpty = 1u;
        dm__list_add(&pstPool->pstEmpty, pstPg);
        pstPool->u32EmptyPages++;
      }
      else
      {
        pstPool->u32Pages--;
        pstPool->u64OsFree++;
        pstPg->pstNext = pstUnmap;
        pstUnmap = pstPg;
      }
    }
    else if (iWasFull)
    {
      dm__list_add(&pstPool->pstPartial, pstPg);
    }
    pstL = pstNx;
  }
  dm__lock_rel(&pstPool->stLock);
  while (pstUnmap)
  {
    dm__slab_page_st *nx = pstUnmap->pstNext;
    dm__os_free(pstUnmap);
    pstUnmap = nx;
  }
}

static uint32 dm__pool_alloc_batch(uint8 u8Cls, uint32 u32Want, dm__mem_hdr_st **ppOut)
{
  dm__cls_pool_st *pstPool = &g_astPools[u8Cls];
  dm__mem_hdr_st *pstHead = NULL;
  uint32 u32Got = 0u;

  dm__lock_acq(&pstPool->stLock);
  while (u32Got < u32Want)
  {
    dm__slab_page_st *p = pstPool->pstPartial;
    if (!p)
    {
      if (pstPool->pstEmpty)
      {
        p = pstPool->pstEmpty;
        dm__list_del(&pstPool->pstEmpty, p);
        p->u8InEmpty = 0u;
        pstPool->u32EmptyPages--;
        dm__list_add(&pstPool->pstPartial, p);
      }
      else
      {
        dm__lock_rel(&pstPool->stLock);
        p = dm__page_new(u8Cls);
        if (!p)
        {
          *ppOut = pstHead;
          return u32Got;
        }
        dm__lock_acq(&pstPool->stLock);
        pstPool->u32Pages++;
        pstPool->u64OsAlloc++;
        dm__list_add(&pstPool->pstPartial, p);
      }
    }
    while ((u32Got < u32Want) && p->pvFree)
    {
      dm__mem_hdr_st *h = (dm__mem_hdr_st *)p->pvFree;
      p->pvFree = *dm__next(h);
      p->u16InUse++;
      pstPool->u64Active++;
      *dm__next(h) = pstHead;
      pstHead = h;
      u32Got++;
    }
    if (!p->pvFree)
    {
      dm__list_del(&pstPool->pstPartial, p);
    }
  }
  dm__lock_rel(&pstPool->stLock);
  *ppOut = pstHead;
  return u32Got;
}

static void dm__tls_flush(dm__tls_st *t, int iTryOnly)
{
  uint8 c = 0u;
  if (!t)
  {
    return;
  }
  for (c = 0u; c < DM__CLS_NUM; c++)
  {
    if (t->apvHead[c])
    {
      dm__mem_hdr_st *l = (dm__mem_hdr_st *)t->apvHead[c];
      t->apvHead[c] = NULL;
      t->au16Cnt[c] = 0u;
      dm__pool_free_list(c, l, iTryOnly);
    }
  }
}

#if defined(_WIN32)
static VOID WINAPI dm__tls_dtor(PVOID p)
{
  dm__tls_st *t = (dm__tls_st *)p;
  if (t)
  {
    dm__tls_flush(t, 1);
    free(t);
  }
}
static BOOL CALLBACK dm__once_cb(PINIT_ONCE o, PVOID p, PVOID *c)
{
  uint8 i = 0u;
  (void)o;
  (void)p;
  (void)c;
  for (i = 0u; i < DM__CLS_NUM; i++)
  {
    dm__lock_init(&g_astPools[i].stLock);
  }
  g_dwFls = FlsAlloc(dm__tls_dtor);
  return TRUE;
}
#else
static void dm__tls_dtor(void *p)
{
  dm__tls_st *t = (dm__tls_st *)p;
  if (t)
  {
    dm__tls_flush(t, 0);
    free(t);
  }
}
static void dm__once_cb(void)
{
  uint8 i = 0u;
  for (i = 0u; i < DM__CLS_NUM; i++)
  {
    dm__lock_init(&g_astPools[i].stLock);
  }
  g_iKeyOk = (pthread_key_create(&g_stKey, dm__tls_dtor) == 0);
}
#endif

static void dm__ensure_global(void)
{
#if defined(_WIN32)
  InitOnceExecuteOnce(&g_stOnce, dm__once_cb, NULL, NULL);
#else
  pthread_once(&g_stOnce, dm__once_cb);
#endif
}

static dm__tls_st *dm__tls_get(void)
{
  dm__tls_st *t = g_pstTls;
  if (t || g_u8NoTls)
  {
    return t;
  }
  dm__ensure_global();
  t = (dm__tls_st *)calloc(1u, sizeof(dm__tls_st));
  if (!t)
  {
    g_u8NoTls = 1u;
    return NULL;
  }
#if defined(_WIN32)
  if ((FLS_OUT_OF_INDEXES == g_dwFls) || !FlsSetValue(g_dwFls, t))
  {
    free(t);
    g_u8NoTls = 1u;
    return NULL;
  }
#else
  if (!g_iKeyOk || (pthread_setspecific(g_stKey, t) != 0))
  {
    free(t);
    g_u8NoTls = 1u;
    return NULL;
  }
#endif
  t->u32Shard =
      atomic_fetch_add_explicit(&g_u32NextShard, 1u, memory_order_relaxed) & (DM__SHARDS - 1u);
  g_u32Shard = t->u32Shard + 1u;
  g_pstTls = t;
  return t;
}
#endif /* !DM__SLUB_BYPASS */

static inline uint32 dm__shard(void)
{
  if (0u == g_u32Shard)
  {
    g_u32Shard =
        (atomic_fetch_add_explicit(&g_u32NextShard, 1u, memory_order_relaxed) & (DM__SHARDS - 1u)) +
        1u;
  }
  return g_u32Shard - 1u;
}

static inline int dm__tag(int iTag)
{
  return ((iTag < 0) || (iTag >= DM_MEM_TAG_COUNT)) ? DM_MEM_TAG_UV_OTHER : iTag;
}

/* ============================ libuv 分配器接管 ============================ */

/* 0 = 未接管，1 = 已接管为 SLUB，2 = 已被用户自定义 dm_replace_allocator 替换 */
static _Atomic int g_iUvAllocState = 0;

static void *dm__uv_slub_malloc(size_t uSize)
{
  return (0u != uSize) ? dm_mem_tag_alloc(uSize, DM_MEM_TAG_UV_OTHER) : NULL;
}

static void *dm__uv_slub_realloc(void *pvPtr, size_t uSize)
{
  return dm_mem_tag_realloc(pvPtr, uSize);
}

static void *dm__uv_slub_calloc(size_t uCount, size_t uSize)
{
  return dm_mem_tag_calloc(uCount, uSize, DM_MEM_TAG_UV_OTHER);
}

static void dm__uv_slub_free(void *pvPtr)
{
  dm_mem_tag_free(pvPtr);
}

void dm__mem_mark_custom_allocator(void)
{
  atomic_store_explicit(&g_iUvAllocState, 2, memory_order_release);
}

/* ============================ 公开接口 ============================ */

void dm_mem_tag_init(void)
{
  int iExpected = 0;
#if !DM__SLUB_BYPASS
  (void)dm__tls_get();
#endif
  if (atomic_compare_exchange_strong(&g_iUvAllocState, &iExpected, 1))
  {
    (void)uv_replace_allocator(dm__uv_slub_malloc, dm__uv_slub_realloc, dm__uv_slub_calloc,
                               dm__uv_slub_free);
  }
}

void dm_mem_tag_name(int iTag, const char *pcName)
{
  if ((iTag >= 0) && (iTag < DM_MEM_TAG_COUNT))
  {
    atomic_store_explicit(&g_apcTagName[iTag], pcName, memory_order_release);
  }
  return;
}

const char *dm_mem_tag_get_name(int iTag)
{
  if ((iTag >= 0) && (iTag < DM_MEM_TAG_COUNT))
  {
    return atomic_load_explicit(&g_apcTagName[iTag], memory_order_acquire);
  }
  return NULL;
}

void *dm_mem_tag_alloc(size_t uSize, int iTag)
{
  dm__mem_hdr_st *h = NULL;
  uint8 u8Cls = DM__CLS_BIG;
  uint32 u32S = 0u;

  if (uSize > (((size_t)-1) - sizeof(dm__mem_hdr_st)))
  {
    return NULL;
  }
  iTag = dm__tag(iTag);
#if !DM__SLUB_BYPASS
  u8Cls = dm__cls(uSize);
  if (u8Cls < DM__CLS_NUM)
  {
    dm__tls_st *t = dm__tls_get();
    if (t)
    {
      if (!t->apvHead[u8Cls])
      {
        dm__mem_hdr_st *b = NULL;
        t->au16Cnt[u8Cls] = (uint16)dm__pool_alloc_batch(u8Cls, DM__TLS_BATCH, &b);
        t->apvHead[u8Cls] = b;
      }
      h = (dm__mem_hdr_st *)t->apvHead[u8Cls];
      if (h)
      {
        t->apvHead[u8Cls] = *dm__next(h);
        t->au16Cnt[u8Cls]--;
      }
      u32S = t->u32Shard;
    }
    else
    {
      (void)dm__pool_alloc_batch(u8Cls, 1u, &h);
      u32S = dm__shard();
    }
  }
  else
#endif
  {
    h = (dm__mem_hdr_st *)malloc(sizeof(dm__mem_hdr_st) + uSize);
    if (h)
    {
      h->u8Cls = DM__CLS_BIG;
      h->pvPage = (void *)(uintptr_t)uSize;
    }
    u32S = dm__shard();
  }
  if (!h)
  {
    return NULL;
  }
  h->u32Size = (u8Cls < DM__CLS_NUM) ? (uint32)uSize : 0u;
  h->u16Tag = (uint16)iTag;
  h->u8Magic = DM__MAGIC_LIVE;
  atomic_fetch_add_explicit(&g_astShards[u32S].ai64Bytes[iTag], (int64)uSize, memory_order_relaxed);
  atomic_fetch_add_explicit(&g_astShards[u32S].ai64Blocks[iTag], 1, memory_order_relaxed);
  atomic_fetch_add_explicit(&g_astShards[u32S].au64Allocs[iTag], 1u, memory_order_relaxed);
  return h + 1;
}

void *dm_mem_tag_calloc(size_t uCount, size_t uSize, int iTag)
{
  void *p = NULL;
  if ((0u != uSize) && (uCount > (((size_t)-1) / uSize)))
  {
    return NULL;
  }
  p = dm_mem_tag_alloc(uCount * uSize, iTag);
  if (p)
  {
    memset(p, 0, uCount * uSize);
  }
  return p;
}

void *dm_mem_tag_realloc(void *pvPtr, size_t uSize)
{
  dm__mem_hdr_st *h = NULL;
  int iTag = DM_MEM_TAG_UV_OTHER;
  size_t uOld = 0u;
  void *pvNew = NULL;

  if (!pvPtr)
  {
    return dm_mem_tag_alloc(uSize, DM_MEM_TAG_UV_OTHER);
  }
  if (0u == uSize)
  {
    dm_mem_tag_free(pvPtr);
    return NULL;
  }
  h = (dm__mem_hdr_st *)pvPtr - 1;
  if (DM__MAGIC_LIVE != h->u8Magic)
  {
    atomic_fetch_add_explicit(&g_u64BadFrees, 1u, memory_order_relaxed);
    return NULL;
  }
  iTag = dm__tag((int)h->u16Tag);
  uOld = (h->u8Cls < DM__CLS_NUM) ? (size_t)h->u32Size : (size_t)(uintptr_t)h->pvPage;

#if !DM__SLUB_BYPASS
  if ((h->u8Cls < DM__CLS_NUM) && (uSize <= g_au32ClsCap[h->u8Cls]))
  {
    h->u32Size = (uint32)uSize;
    atomic_fetch_add_explicit(&g_astShards[dm__shard()].ai64Bytes[iTag], (int64)uSize - (int64)uOld,
                              memory_order_relaxed);
    return pvPtr;
  }
#endif
  if (DM__CLS_BIG == h->u8Cls)
  {
    dm__mem_hdr_st *n = NULL;
    if (uSize > (((size_t)-1) - sizeof(dm__mem_hdr_st)))
    {
      return NULL;
    }
    n = (dm__mem_hdr_st *)realloc(h, sizeof(dm__mem_hdr_st) + uSize);
    if (!n)
    {
      return NULL;
    }
    n->pvPage = (void *)(uintptr_t)uSize;
    atomic_fetch_add_explicit(&g_astShards[dm__shard()].ai64Bytes[iTag], (int64)uSize - (int64)uOld,
                              memory_order_relaxed);
    return n + 1;
  }
  pvNew = dm_mem_tag_alloc(uSize, iTag);
  if (!pvNew)
  {
    return NULL;
  }
  memcpy(pvNew, pvPtr, (uOld < uSize) ? uOld : uSize);
  dm_mem_tag_free(pvPtr);
  return pvNew;
}

void dm_mem_tag_free(void *pvPtr)
{
  dm__mem_hdr_st *h = NULL;
  int iSavedErrno = errno;
  int iTag = DM_MEM_TAG_UV_OTHER;
  size_t uSize = 0u;
  uint8 u8Cls = DM__CLS_BIG;
  uint32 u32S = 0u;

  if (!pvPtr)
  {
    errno = iSavedErrno;
    return;
  }
  h = (dm__mem_hdr_st *)pvPtr - 1;
  if (DM__MAGIC_LIVE != h->u8Magic)
  {
    atomic_fetch_add_explicit(&g_u64BadFrees, 1u, memory_order_relaxed);
    fprintf(stderr, "[mem] ERROR: double-free or invalid ptr=%p (magic=0x%02x, tag=%u)\n", pvPtr,
            (unsigned)h->u8Magic, (unsigned)h->u16Tag);
    errno = iSavedErrno;
    return;
  }
  h->u8Magic = DM__MAGIC_FREE;
  iTag = dm__tag((int)h->u16Tag);
  u8Cls = h->u8Cls;
  uSize = (u8Cls < DM__CLS_NUM) ? (size_t)h->u32Size : (size_t)(uintptr_t)h->pvPage;
  u32S = dm__shard();
  atomic_fetch_sub_explicit(&g_astShards[u32S].ai64Bytes[iTag], (int64)uSize, memory_order_relaxed);
  atomic_fetch_sub_explicit(&g_astShards[u32S].ai64Blocks[iTag], 1, memory_order_relaxed);

#if !DM__SLUB_BYPASS
  if (u8Cls < DM__CLS_NUM)
  {
    dm__tls_st *t = dm__tls_get();
    if (t)
    {
      *dm__next(h) = t->apvHead[u8Cls];
      t->apvHead[u8Cls] = h;
      t->au16Cnt[u8Cls]++;
      if (t->au16Cnt[u8Cls] >= DM__TLS_CAP)
      {
        dm__mem_hdr_st *cut = (dm__mem_hdr_st *)t->apvHead[u8Cls];
        uint32 i = 0u;
        for (i = 1u; i < DM__TLS_BATCH; i++)
        {
          cut = (dm__mem_hdr_st *)(*dm__next(cut));
        }
        dm__mem_hdr_st *tail = (dm__mem_hdr_st *)(*dm__next(cut));
        *dm__next(cut) = NULL;
        t->au16Cnt[u8Cls] = DM__TLS_BATCH;
        dm__pool_free_list(u8Cls, tail, 0);
      }
    }
    else
    {
      *dm__next(h) = NULL;
      dm__pool_free_list(u8Cls, h, 0);
    }
    errno = iSavedErrno;
    return;
  }
#endif
  free(h);
  errno = iSavedErrno;
}

void dm_mem_tag_stat(int iTag, dm_mem_tag_stat_st *pstOut)
{
  int64 i64Blk = 0;
  int64 i64Byt = 0;
  uint64 u64All = 0u;
  uint32 s = 0u;
  if (!pstOut)
  {
    return;
  }
  iTag = dm__tag(iTag);
  for (s = 0u; s < DM__SHARDS; s++)
  {
    i64Blk += atomic_load_explicit(&g_astShards[s].ai64Blocks[iTag], memory_order_relaxed);
    i64Byt += atomic_load_explicit(&g_astShards[s].ai64Bytes[iTag], memory_order_relaxed);
    u64All += atomic_load_explicit(&g_astShards[s].au64Allocs[iTag], memory_order_relaxed);
  }
  pstOut->u64LiveBlocks = (i64Blk > 0) ? (uint64)i64Blk : 0u;
  pstOut->u64LiveBytes = (i64Byt > 0) ? (uint64)i64Byt : 0u;
  pstOut->u64TotalAllocs = u64All;
}

size_t dm_mem_tag_count(void)
{
  uint64 u64Tot = 0u;
  int i = 0;
  for (i = 0; i < DM_MEM_TAG_COUNT; i++)
  {
    dm_mem_tag_stat_st st;
    dm_mem_tag_stat(i, &st);
    u64Tot += st.u64LiveBlocks;
  }
  return (size_t)u64Tot;
}

size_t dm_mem_leaked_bytes(void)
{
  uint64 u64Tot = 0u;
  int i = 0;

  for (i = 0; i < DM_MEM_TAG_COUNT; i++)
  {
    dm_mem_tag_stat_st st;
    dm_mem_tag_stat(i, &st);
    u64Tot += st.u64LiveBytes;
  }
  return (size_t)u64Tot;
}

uint64 dm_mem_bad_free_count(void)
{
  return atomic_load_explicit(&g_u64BadFrees, memory_order_relaxed);
}

void dm_mem_trim(void)
{
#if !DM__SLUB_BYPASS
  uint8 c = 0u;
  dm__ensure_global();
  dm__tls_flush(g_pstTls, 0);
  for (c = 0u; c < DM__CLS_NUM; c++)
  {
    dm__cls_pool_st *p = &g_astPools[c];
    dm__slab_page_st *u = NULL;
    dm__lock_acq(&p->stLock);
    u = p->pstEmpty;
    p->pstEmpty = NULL;
    p->u32Pages -= p->u32EmptyPages;
    p->u64OsFree += p->u32EmptyPages;
    p->u32EmptyPages = 0u;
    dm__lock_rel(&p->stLock);
    while (u)
    {
      dm__slab_page_st *nx = u->pstNext;
      dm__os_free(u);
      u = nx;
    }
  }
#endif
}

void dm_mem_dump(void)
{
  uint64 u64LB = 0u;
  uint64 u64LY = 0u;
  int i = 0;
  fprintf(stderr, "[mem] ==== By Business Tag (bad_frees=%llu) ====\n",
          (unsigned long long)dm_mem_bad_free_count());
  for (i = 0; i < DM_MEM_TAG_COUNT; i++)
  {
    dm_mem_tag_stat_st st;
    dm_mem_tag_stat(i, &st);
    if ((st.u64LiveBlocks > 0u) || (st.u64TotalAllocs > 0u))
    {
      const char *pcTag = atomic_load_explicit(&g_apcTagName[i], memory_order_acquire);
      fprintf(stderr, "  [%-14s] live=%llu blk (%llu B) | total_allocs=%llu\n",
              (NULL != pcTag) ? pcTag : "unknown", (unsigned long long)st.u64LiveBlocks,
              (unsigned long long)st.u64LiveBytes, (unsigned long long)st.u64TotalAllocs);
      u64LB += st.u64LiveBlocks;
      u64LY += st.u64LiveBytes;
    }
  }
  fprintf(stderr, "[mem] total live: %llu blocks, %llu bytes\n", (unsigned long long)u64LB,
          (unsigned long long)u64LY);
#if !DM__SLUB_BYPASS
  dm__ensure_global();
  fprintf(stderr, "[mem] ==== SLUB Tiers (64KB pages, /proc/slabinfo) ====\n");
  for (i = 0; i < (int)DM__CLS_NUM; i++)
  {
    dm__cls_pool_st *p = &g_astPools[i];
    uint32 per = (DM__PAGE_BYTES - 64u) / ((uint32)sizeof(dm__mem_hdr_st) + g_au32ClsCap[i]);
    uint32 pgs;
    uint32 emp;
    uint64 act;
    uint64 osa;
    uint64 osf;
    dm__lock_acq(&p->stLock);
    pgs = p->u32Pages;
    emp = p->u32EmptyPages;
    act = p->u64Active;
    osa = p->u64OsAlloc;
    osf = p->u64OsFree;
    dm__lock_rel(&p->stLock);
    if (osa > 0u)
    {
      fprintf(stderr,
              "  [%4uB] pages=%u (empty=%u) | active=%llu/%llu | os_alloc=%llu os_free=%llu\n",
              g_au32ClsCap[i], pgs, emp, (unsigned long long)act,
              ((unsigned long long)pgs * (unsigned long long)per), (unsigned long long)osa,
              (unsigned long long)osf);
    }
  }
#endif
}

void dm_mem_zeroize(void *pvBuf, size_t uLen)
{
  volatile unsigned char *volatile pu8Cur = (volatile unsigned char *)pvBuf;
  size_t uIdx = 0u;

  if ((NULL == pvBuf) || (0u == uLen))
  {
    return;
  }
  for (uIdx = 0u; uIdx < uLen; uIdx++)
  {
    pu8Cur[uIdx] = 0u;
  }
  return;
}

void dm_mem_tag_dump(void)
{
  dm_mem_dump();
}
