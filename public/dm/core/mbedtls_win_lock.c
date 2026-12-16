/**
 ******************************************************************************
 * @file    mbedtls_win_lock.c
 * @brief   Win32 SRWLOCK implementation for mbedTLS MBEDTLS_THREADING_ALT.
 *          Idempotent InitOnceExecuteOnce registration with host-override probe
 *          and CRT pre-main hook (.CRT$XCU / constructor); zero exit-time UAF.
 ******************************************************************************
 */

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <mbedtls/threading.h>
#include <string.h>
#include <windows.h>

_Static_assert(sizeof(SRWLOCK) <= sizeof(((mbedtls_threading_mutex_t *)0)->pvLock),
               "SRWLOCK exceeds mbedtls_threading_mutex_t.pvLock");
_Static_assert(_Alignof(SRWLOCK) <= _Alignof(void *), "SRWLOCK alignment exceeds void*");

static INIT_ONCE g_stTlsWinLockOnce = INIT_ONCE_STATIC_INIT;

void dm__tls_win_lock_ensure(void);

static void dm__tls_win_mtx_init(mbedtls_threading_mutex_t *pstMtx)
{
  if (NULL == pstMtx)
  {
    return;
  }
  pstMtx->pvLock = NULL;
  InitializeSRWLock((PSRWLOCK)(void *)&pstMtx->pvLock);
  pstMtx->iValid = 1;
  return;
}

static void dm__tls_win_mtx_free(mbedtls_threading_mutex_t *pstMtx)
{
  if ((NULL == pstMtx) || (0 == pstMtx->iValid))
  {
    return;
  }
  pstMtx->iValid = 0;
  pstMtx->pvLock = NULL;
  return;
}

static int dm__tls_win_mtx_lock(mbedtls_threading_mutex_t *pstMtx)
{
  if ((NULL == pstMtx) || (0 == pstMtx->iValid))
  {
    return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
  }
  AcquireSRWLockExclusive((PSRWLOCK)(void *)&pstMtx->pvLock);
  return 0;
}

static int dm__tls_win_mtx_unlock(mbedtls_threading_mutex_t *pstMtx)
{
  if ((NULL == pstMtx) || (0 == pstMtx->iValid))
  {
    return MBEDTLS_ERR_THREADING_BAD_INPUT_DATA;
  }
  ReleaseSRWLockExclusive((PSRWLOCK)(void *)&pstMtx->pvLock);
  return 0;
}

static BOOL CALLBACK dm__tls_win_lock_init_cb(PINIT_ONCE pstOnce, PVOID pvParam, PVOID *ppvCtx)
{
  mbedtls_threading_mutex_t stProbe;

  (void)pstOnce;
  (void)pvParam;
  (void)ppvCtx;
  memset(&stProbe, 0, sizeof(stProbe));
  mbedtls_mutex_init(&stProbe);
  if (0 == mbedtls_mutex_lock(&stProbe))
  {
    (void)mbedtls_mutex_unlock(&stProbe);
    mbedtls_mutex_free(&stProbe);
    return TRUE;
  }
  mbedtls_threading_set_alt(dm__tls_win_mtx_init, dm__tls_win_mtx_free, dm__tls_win_mtx_lock,
                            dm__tls_win_mtx_unlock);
  return TRUE;
}

void dm__tls_win_lock_ensure(void)
{
  (void)InitOnceExecuteOnce(&g_stTlsWinLockOnce, dm__tls_win_lock_init_cb, NULL, NULL);
  return;
}

#if defined(_MSC_VER)
#pragma section(".CRT$XCU", read)
static void dm__tls_win_crt_init(void)
{
  dm__tls_win_lock_ensure();
  return;
}
/* 非 static 外链符号，配合 CMake /INCLUDE 防止静态库死剥离与 Release /OPT:REF 丢弃 */
__declspec(allocate(".CRT$XCU")) void (*const g_pfDmTlsWinCrtInit)(void) = dm__tls_win_crt_init;
#elif defined(__GNUC__) || defined(__clang__)
static void __attribute__((constructor)) dm__tls_win_crt_init(void)
{
  dm__tls_win_lock_ensure();
  return;
}
#endif

#else

typedef enum dm__tls_win_lock_stub
{
  DM__TLS_WIN_LOCK_STUB_UNUSED = 0
} dm__tls_win_lock_stub_et;

#endif /* _WIN32 */
