/**
 ******************************************************************************
 * @file    dm.c
 * @author  MDZ
 * @version 0.1.0
 * @brief   dm 顶层静态装配与自有 API 实现（版本、分配器代理、默认监听与 dm_main）。
 ******************************************************************************
 */

#define DM_LOG_MOD "dm"
#include <dm.h>
#ifdef DM_ENABLE_GATHER
#include <dm/gather.h>
#endif
#include <dm/link.h>
#ifdef DM_ENABLE_TLS
#include <dm/link_tls.h>
#endif
#include <dm/log.h>
#include <dm/mem.h>
#ifdef DM_ENABLE_MOD
#include <dm/mod.h>
#endif

#include "link/link_internal.h"

#include <signal.h> /* SIGINT / SIGTERM */
#include <stdarg.h> /* dm_loop_configure 用 va_list */
#include <stdio.h>
#include <stdlib.h> /* getenv / strtol */
#include <string.h> /* memset */

#define DM__DEFAULT_LISTEN_PORT 37373
#define DM__DRAIN_FLUSH_DELAY_MS 10u
#define DM__DRAIN_POLL_MS 10u
#define DM__DRAIN_DEFAULT_MS 5000u

#define DM__MAIN_STATE_RUNNING 0u
#define DM__MAIN_STATE_DRAINING 1u
#define DM__MAIN_STATE_STOPPED 2u

#ifdef DM_ENABLE_SYS_SCENE
typedef void (*dm__sys_shutdown_cb)(dm_in int iExitCode, dm_in uint32 u32DrainMs);
extern int dm__sys_scene_init(dm_in dm__sys_shutdown_cb pfOnShutdown);
#endif
extern void dm__mem_mark_custom_allocator(void);
#if defined(_WIN32) && defined(DM_ENABLE_TLS)
extern void dm__tls_win_lock_ensure(void);
#endif

static struct sockaddr_in g_listen_addr4;
static struct sockaddr_in6 g_listen_addr6;
static int g_listen_port = DM__DEFAULT_LISTEN_PORT;
/* 线程亲和与初始化阶段受 dm_once + dm_mutex 保护，跨平台零 TSan 竞态 */
static dm_once_t g_stStateOnce = DM_ONCE_INIT;
static dm_mutex_t g_stStateMutex;
static dm_thread_t g_stLoopThread;
static bool_t g_bLoopThreadSet = DM_FALSE;
static bool_t g_bInInit = DM_FALSE;

static void dm__state_lock_init(void)
{
  (void)dm_mutex_init(&g_stStateMutex);
  return;
}

static void dm__listen_addr_init(void)
{
  g_listen_addr4.sin_family = AF_INET;
  g_listen_addr4.sin_port = htons((unsigned short)g_listen_port);
  g_listen_addr4.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

  g_listen_addr6.sin6_family = AF_INET6;
  g_listen_addr6.sin6_port = htons((unsigned short)g_listen_port);
  g_listen_addr6.sin6_addr = in6addr_loopback;
  return;
}

struct sockaddr_in *dm_get_listen_addr4(void)
{
  if (0 == g_listen_addr4.sin_family)
  {
    dm__listen_addr_init();
  }
  return &g_listen_addr4;
}

struct sockaddr_in6 *dm_get_listen_addr6(void)
{
  if (0 == g_listen_addr6.sin6_family)
  {
    dm__listen_addr_init();
  }
  return &g_listen_addr6;
}

int dm_get_listen_port(void)
{
  return g_listen_port;
}

void dm_set_listen_port(dm_in uint16 u16Port)
{
  g_listen_port = (int)u16Port;
  g_listen_addr4.sin_family = 0;
  g_listen_addr6.sin6_family = 0;
  return;
}

void dm_set_loop_thread(void)
{
  dm_once(&g_stStateOnce, dm__state_lock_init);
  dm_mutex_lock(&g_stStateMutex);
  g_stLoopThread = dm_thread_self();
  g_bLoopThreadSet = DM_TRUE;
  dm_mutex_unlock(&g_stStateMutex);
  return;
}

void dm_set_init_phase(dm_in bool_t bInInit)
{
  dm_once(&g_stStateOnce, dm__state_lock_init);
  dm_mutex_lock(&g_stStateMutex);
  g_bInInit = (DM_FALSE != bInInit) ? DM_TRUE : DM_FALSE;
  dm_mutex_unlock(&g_stStateMutex);
  return;
}

bool_t dm_in_loop(void)
{
  dm_thread_t stCur;
  dm_thread_t stLoop;
  bool_t bSet = DM_FALSE;

  dm_once(&g_stStateOnce, dm__state_lock_init);
  dm_mutex_lock(&g_stStateMutex);
  bSet = g_bLoopThreadSet;
  stLoop = g_stLoopThread;
  dm_mutex_unlock(&g_stStateMutex);
  if (DM_FALSE == bSet)
  {
    return DM_FALSE;
  }
  stCur = dm_thread_self();
  return (0 != dm_thread_equal(&stCur, &stLoop)) ? DM_TRUE : DM_FALSE;
}

bool_t dm_in_init(void)
{
  bool_t bInInit = DM_FALSE;

  dm_once(&g_stStateOnce, dm__state_lock_init);
  dm_mutex_lock(&g_stStateMutex);
  bInInit = g_bInInit;
  dm_mutex_unlock(&g_stStateMutex);
  return bInInit;
}

typedef struct
{
  dm_malloc_func local_malloc;
  dm_realloc_func local_realloc;
  dm_calloc_func local_calloc;
  dm_free_func local_free;
} dm__allocator_st;

static void *dm__slub_malloc(size_t size)
{
  return dm_mem_tag_alloc(size, DM_MEM_TAG_UV_OTHER);
}

static void *dm__slub_realloc(void *ptr, size_t size)
{
  return dm_mem_tag_realloc(ptr, size);
}

static void *dm__slub_calloc(size_t count, size_t size)
{
  return dm_mem_tag_calloc(count, size, DM_MEM_TAG_UV_OTHER);
}

static void dm__slub_free(void *ptr)
{
  dm_mem_tag_free(ptr);
}

static dm__allocator_st g_stAllocator = {
    dm__slub_malloc,
    dm__slub_realloc,
    dm__slub_calloc,
    dm__slub_free,
};

unsigned int dm_version(void)
{
  return DM_VERSION_HEX;
}

unsigned int dm_version_hex(void)
{
  return DM_VERSION_HEX;
}

const char *dm_version_string(void)
{
  return DM_VERSION_STRING;
}

int dm_hello(void)
{
  DM_LOG_INFO("[dm] hello from dm %s (libuv %s)", dm_version_string(), dm_uv_version_string());
  return DM_SUCCESS;
}

int dm_loop_configure(dm_loop_st *loop, dm_loop_option_et option, ...)
{
  va_list ap;
  int signal = 0;

  va_start(ap, option);
  if (option == DM_LOOP_BLOCK_SIGNAL)
  {
    signal = va_arg(ap, int);
  }
  va_end(ap);

  if (option == DM_LOOP_BLOCK_SIGNAL)
  {
    return uv_loop_configure(loop, option, signal);
  }
  return uv_loop_configure(loop, option);
}

void *dm_malloc(size_t size)
{
  if (size > 0)
  {
    return g_stAllocator.local_malloc(size);
  }
  return NULL;
}

void dm_free(void *ptr)
{
  int saved_errno = errno;
  g_stAllocator.local_free(ptr);
  errno = saved_errno;
  return;
}

void *dm_calloc(size_t count, size_t size)
{
  return g_stAllocator.local_calloc(count, size);
}

void *dm_realloc(void *ptr, size_t size)
{
  if (size > 0)
  {
    return g_stAllocator.local_realloc(ptr, size);
  }
  dm_free(ptr);
  return NULL;
}

void *dm_reallocf(void *ptr, size_t size)
{
  void *newptr = dm_realloc(ptr, size);
  if (NULL == newptr)
  {
    if (size > 0)
    {
      dm_free(ptr);
    }
  }
  return newptr;
}

int dm_replace_allocator(dm_malloc_func malloc_func, dm_realloc_func realloc_func,
                         dm_calloc_func calloc_func, dm_free_func free_func)
{
  if ((NULL == malloc_func) || (NULL == realloc_func) || (NULL == calloc_func) ||
      (NULL == free_func))
  {
    return DM_INVALID;
  }

  dm__mem_mark_custom_allocator();
  g_stAllocator.local_malloc = malloc_func;
  g_stAllocator.local_realloc = realloc_func;
  g_stAllocator.local_calloc = calloc_func;
  g_stAllocator.local_free = free_func;

  return uv_replace_allocator(malloc_func, realloc_func, calloc_func, free_func);
}

void *dm_malloc_tag(size_t size, int tag)
{
  return dm_mem_tag_alloc(size, tag);
}

void *dm_calloc_tag(size_t count, size_t size, int tag)
{
  return dm_mem_tag_calloc(count, size, tag);
}

void *dm_realloc_tag(void *ptr, size_t size)
{
  return dm_mem_tag_realloc(ptr, size);
}

void dm_free_tag(void *ptr)
{
  dm_mem_tag_free(ptr);
  return;
}

/* ============================ dm_main 装配与停机 ============================ */

static dm_signal_st g_stSigInt;
static dm_signal_st g_stSigTerm;
static dm_timer_st *g_pstDrainTimer = NULL;
static uint64 g_u64DrainDeadlineMs = 0u;
static uint8 g_u8MainState = DM__MAIN_STATE_RUNNING;
static int g_iMainExitCode = DM_SUCCESS;

#if defined(DM_ENABLE_PROTO_TCP) || defined(DM_ENABLE_PROTO_UDP) || defined(DM_ENABLE_TLS)
static int dm__env_parse_port(dm_in const char *pcEnvName, dm_in int iDefault)
{
  const char *pcVal = getenv(pcEnvName);
  char *pcEnd = NULL;
  long lVal = 0;

  if ((NULL == pcVal) || ('\0' == pcVal[0]))
  {
    return iDefault;
  }
  lVal = strtol(pcVal, &pcEnd, 10);
  if ((pcEnd == pcVal) || ('\0' != *pcEnd) || (lVal < 0) || (lVal > 65535))
  {
    return iDefault;
  }
  return (int)lVal;
}
#endif

static void dm__main_timer_close_cb(dm_in dm_handle_st *pstHandle)
{
  dm_free_tag(pstHandle);
  return;
}

static void dm__main_do_shutdown(void)
{
  if (DM__MAIN_STATE_STOPPED == g_u8MainState)
  {
    return;
  }
  g_u8MainState = DM__MAIN_STATE_STOPPED;

  if (NULL != g_pstDrainTimer)
  {
    dm_timer_st *pstT = g_pstDrainTimer;
    g_pstDrainTimer = NULL;
    (void)dm_timer_stop(pstT);
    if (!dm_is_closing((dm_handle_st *)pstT))
    {
      dm_close((dm_handle_st *)pstT, dm__main_timer_close_cb);
    }
  }

  /* 严格倒序清理：动态模块 -> 通信层 -> 服务层 -> 进程信号句柄 */
#ifdef DM_ENABLE_MOD
  dm_mod_fini();
#endif
  dm_link_fini();
#ifdef DM_ENABLE_GATHER
  dm_gather_fini();
#endif
  if (!dm_is_closing((dm_handle_st *)&g_stSigInt))
  {
    dm_close((dm_handle_st *)&g_stSigInt, NULL);
  }
  if (!dm_is_closing((dm_handle_st *)&g_stSigTerm))
  {
    dm_close((dm_handle_st *)&g_stSigTerm, NULL);
  }
  return;
}

static void dm__main_on_drain_timer(dm_in dm_timer_st *pstTimer)
{
  uint32 u32InFlight = dm__link_total_inflight_get();
  uint64 u64Now = dm_now(dm_default_loop());

  (void)pstTimer;
  if ((0u == u32InFlight) || (u64Now >= g_u64DrainDeadlineMs))
  {
    if (0u != u32InFlight)
    {
      DM_LOG_WARN("[dm] drain timeout with %u inflight tasks remaining, forcing shutdown",
                  (unsigned)u32InFlight);
    }
    dm__main_do_shutdown();
  }
  return;
}

static void dm__main_request_drain(dm_in int iExitCode, dm_in uint32 u32DrainMs)
{
  dm_loop_st *pstLoop = dm_default_loop();
  uint32 u32EffMs = (0u == u32DrainMs) ? DM__DRAIN_DEFAULT_MS : u32DrainMs;

  if (DM__MAIN_STATE_RUNNING != g_u8MainState)
  {
    return; /* RUNNING -> DRAINING -> STOPPED 幂等状态机，防信号与停机命令重入 */
  }
  g_u8MainState = DM__MAIN_STATE_DRAINING;
  g_iMainExitCode = iExitCode;
  g_u64DrainDeadlineMs = dm_now(pstLoop) + (uint64)u32EffMs;
  DM_LOG_INFO("[dm] graceful drain started (exit_code=%d drain_ms=%u)", iExitCode,
              (unsigned)u32EffMs);

  /* 立即停接新连并拒收新 REQ（老连接仍可刷完在途回包与 SHUTDOWN 响应） */
  dm__link_stop_accept();

  g_pstDrainTimer = (dm_timer_st *)dm_calloc_tag(1u, sizeof(dm_timer_st), DM_MEM_TAG_UV_TIMER);
  if ((NULL != g_pstDrainTimer) && (DM_SUCCESS == dm_timer_init(pstLoop, g_pstDrainTimer)))
  {
    (void)dm_timer_start(g_pstDrainTimer, dm__main_on_drain_timer, DM__DRAIN_FLUSH_DELAY_MS,
                         DM__DRAIN_POLL_MS);
    return;
  }
  if (NULL != g_pstDrainTimer)
  {
    dm_free_tag(g_pstDrainTimer);
    g_pstDrainTimer = NULL;
  }
  dm__main_do_shutdown();
  return;
}

static void dm__main_on_signal(dm_in dm_signal_st *pstSignal, dm_in int iSignum)
{
  (void)pstSignal;
  DM_LOG_INFO("[dm] signal %d, starting graceful drain", iSignum);
  dm__main_request_drain(DM_SUCCESS, DM__DRAIN_DEFAULT_MS);
  return;
}

static int dm__main_start_listeners(void)
{
#if defined(DM_ENABLE_PROTO_TCP) || defined(DM_ENABLE_PROTO_UDP)
  int iPort = dm__env_parse_port("DM_LISTEN_PORT", dm_get_listen_port());
#endif
#ifdef DM_ENABLE_PROTO_IPC
  const char *pcIpc = getenv("DM_IPC_PATH");
#endif
#if defined(DM_ENABLE_PROTO_TCP) || defined(DM_ENABLE_PROTO_IPC) || defined(DM_ENABLE_TLS)
  int iRc = DM_SUCCESS;
#endif

#if defined(DM_ENABLE_PROTO_TCP) || defined(DM_ENABLE_PROTO_UDP)
  if (iPort > 0)
  {
#ifdef DM_ENABLE_PROTO_TCP
    iRc = dm_link_listen(DM_LINK_PROTO_TCP, "127.0.0.1", (uint16)iPort);
    if (DM_SUCCESS != iRc)
    {
      DM_LOG_ERROR("[dm] TCP listen 127.0.0.1:%d failed: %s", iPort, dm_errno_str(iRc));
      return iRc;
    }
    if (DM_SUCCESS != dm_link_listen(DM_LINK_PROTO_TCP, "::1", (uint16)iPort))
    {
      DM_LOG_WARN("[dm] TCP listen [::1]:%d skipped", iPort);
    }
#endif
#ifdef DM_ENABLE_PROTO_UDP
    if (DM_SUCCESS != dm_link_listen(DM_LINK_PROTO_UDP, "127.0.0.1", (uint16)iPort))
    {
      DM_LOG_WARN("[dm] UDP listen 127.0.0.1:%d skipped", iPort);
    }
    if (DM_SUCCESS != dm_link_listen(DM_LINK_PROTO_UDP, "::1", (uint16)iPort))
    {
      DM_LOG_WARN("[dm] UDP listen [::1]:%d skipped", iPort);
    }
#endif
    DM_LOG_INFO("[dm] listening loopback:%d", iPort);
  }
#endif
#ifdef DM_ENABLE_PROTO_IPC
  if ((NULL != pcIpc) && ('\0' != pcIpc[0]))
  {
    iRc = dm_link_listen(DM_LINK_PROTO_IPC, pcIpc, 0u);
    if (DM_SUCCESS != iRc)
    {
      DM_LOG_ERROR("[dm] IPC listen '%s' failed: %s", pcIpc, dm_errno_str(iRc));
      return iRc;
    }
    DM_LOG_INFO("[dm] listening IPC on %s", pcIpc);
  }
#endif
#ifdef DM_ENABLE_TLS
  {
    int iTlsPort = dm__env_parse_port("DM_TLS_PORT", 0);
    const char *pcCert = getenv("DM_TLS_CERT");
    const char *pcKey = getenv("DM_TLS_KEY");
    const char *pcCa = getenv("DM_TLS_CA");
    const char *pcVerify = getenv("DM_TLS_VERIFY");

    if ((iTlsPort > 0) && (NULL != pcCert) && (NULL != pcKey))
    {
      dm_link_tls_opt_st stTls;
      memset(&stTls, 0, sizeof(stTls));
      stTls.pcCertPem = pcCert;
      stTls.pcKeyPem = pcKey;
      stTls.pcCaPem = ((NULL != pcCa) && ('\0' != pcCa[0])) ? pcCa : NULL;
      stTls.bVerifyPeer = ((NULL != pcVerify) && ('1' == pcVerify[0])) ? 1u : 0u;
      iRc = dm_link_tls_config_set(&stTls);
      if (DM_SUCCESS != iRc)
      {
        DM_LOG_ERROR("[dm] TLS config failed: %s", dm_errno_str(iRc));
        return iRc;
      }
      iRc = dm_link_listen(DM_LINK_PROTO_TLS, "127.0.0.1", (uint16)iTlsPort);
      if (DM_SUCCESS != iRc)
      {
        DM_LOG_ERROR("[dm] TLS listen 127.0.0.1:%d failed: %s", iTlsPort, dm_errno_str(iRc));
        return iRc;
      }
      DM_LOG_INFO("[dm] listening TLS on 127.0.0.1:%d", iTlsPort);
    }
  }
#endif
#if !defined(DM_ENABLE_PROTO_TCP) && !defined(DM_ENABLE_PROTO_UDP) &&                              \
    !defined(DM_ENABLE_PROTO_IPC) && !defined(DM_ENABLE_TLS)
  DM_LOG_INFO("[dm] no built-in transport enabled");
#endif
  return DM_SUCCESS;
}

DM_API int dm_main(int argc, char **argv)
{
  int iErrCode = DM_FAILD;
  dm_loop_st *loop = NULL;

  (void)argc;
  (void)argv;
  g_u8MainState = DM__MAIN_STATE_RUNNING;
  g_pstDrainTimer = NULL;
  g_u64DrainDeadlineMs = 0u;
  g_iMainExitCode = DM_SUCCESS;

  dm_set_loop_thread();
  dm_set_init_phase(DM_TRUE);
  dm_mem_tag_init();
#if defined(_WIN32) && defined(DM_ENABLE_TLS)
  dm__tls_win_lock_ensure();
#endif
  loop = dm_default_loop();
  (void)dm_hello();

  iErrCode = dm_link_init();
  if (DM_SUCCESS != iErrCode)
  {
    fprintf(stderr, "[dm] dm_link_init failed: %s\n", dm_errno_str(iErrCode));
    dm_set_init_phase(DM_FALSE);
    return iErrCode;
  }
#ifdef DM_ENABLE_MOD
  iErrCode = dm_mod_init(NULL);
  if (DM_SUCCESS != iErrCode)
  {
    fprintf(stderr, "[dm] dm_mod_init failed: %s\n", dm_errno_str(iErrCode));
    dm_link_fini();
    dm_set_init_phase(DM_FALSE);
    return iErrCode;
  }
#endif
#ifdef DM_ENABLE_SYS_SCENE
  iErrCode = dm__sys_scene_init(dm__main_request_drain);
  if (DM_SUCCESS != iErrCode)
  {
    fprintf(stderr, "[dm] dm__sys_scene_init failed: %s\n", dm_errno_str(iErrCode));
#ifdef DM_ENABLE_MOD
    dm_mod_fini();
#endif
    dm_link_fini();
    dm_set_init_phase(DM_FALSE);
    return iErrCode;
  }
#endif
  iErrCode = dm__main_start_listeners();
  if (DM_SUCCESS != iErrCode)
  {
    fprintf(stderr, "[dm] start listeners failed: %s\n", dm_errno_str(iErrCode));
#ifdef DM_ENABLE_MOD
    dm_mod_fini();
#endif
    dm_link_fini();
    dm_set_init_phase(DM_FALSE);
    return iErrCode;
  }

  (void)dm_signal_init(loop, &g_stSigInt);
  (void)dm_signal_start(&g_stSigInt, dm__main_on_signal, SIGINT);
  (void)dm_signal_init(loop, &g_stSigTerm);
  (void)dm_signal_start(&g_stSigTerm, dm__main_on_signal, SIGTERM);

  dm_set_init_phase(DM_FALSE);
  iErrCode = dm_run(loop, DM_RUN_DEFAULT);
  if (DM_SUCCESS != iErrCode)
  {
    fprintf(stderr, "[dm] dm_run failed: %s\n", dm_errno_str(iErrCode));
    return iErrCode;
  }
  iErrCode = dm_loop_close(loop);
  if (DM_SUCCESS != iErrCode)
  {
    fprintf(stderr, "[dm] dm_loop_close failed: %s\n", dm_errno_str(iErrCode));
    return iErrCode;
  }
  return g_iMainExitCode;
}
