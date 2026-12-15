/**
 ******************************************************************************
 * @file    af_lin_mdns.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Linux Avahi _afar._tcp mDNS 广播、冲突更名、守护重连与零泄漏停止实现。
 ******************************************************************************
 */

#define DM_LOG_MOD "lin_mdns"

#include "af_lin_int.h"

#include <avahi-client/client.h>
#include <avahi-client/publish.h>
#include <avahi-common/alternative.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>
#include <avahi-common/thread-watch.h>

#include <stdio.h>
#include <string.h>

#define AF_LIN_MDNS_NAME_MAX  63u
#define AF_LIN_MDNS_SVC_TYPE  "_afar._tcp"
#define AF_LIN_MDNS_ALT_LIMIT 8u

typedef struct af__lin_mdns_ctx
{
  AvahiThreadedPoll *pstPoll;
  AvahiClient *pstClient;
  AvahiEntryGroup *pstGroup;
  char acName[AF_LIN_MDNS_NAME_MAX + 1u];
  uint16 u16Port;
  uint32 u32Collisions;
  _Atomic bool_t bStopping;
} af__lin_mdns_ctx_st;

static pthread_mutex_t g_stMdnsMtx = PTHREAD_MUTEX_INITIALIZER;
static af__lin_mdns_ctx_st *g_pstMdnsCtx = NULL;

static void af__lin_mdns_create_services(dm_io AvahiClient *pstClient,
                                         dm_io af__lin_mdns_ctx_st *pstCtx);

static void af__lin_mdns_sanitize_name(dm_in const char *pcName, dm_out char *pcOut,
                                       dm_in size_t uCap)
{
  size_t uLen = 0u;
  size_t uOut = 0u;
  size_t i = 0u;

  if ((NULL == pcOut) || (0u == uCap))
  {
    return;
  }
  if ((NULL == pcName) || ('\0' == pcName[0]))
  {
    snprintf(pcOut, uCap, "Afar");
    return;
  }
  uLen = strlen(pcName);
  if (uLen > AF_LIN_MDNS_NAME_MAX)
  {
    uLen = AF_LIN_MDNS_NAME_MAX;
    while ((uLen > 0u) && (0x80u == (((unsigned char)pcName[uLen]) & 0xC0u)))
    {
      uLen--;
    }
  }
  for (i = 0u; (i < uLen) && ((uOut + 1u) < uCap); i++)
  {
    unsigned char uc = (unsigned char)pcName[i];
    if ((uc < 0x20u) || (0x7Fu == uc) || ('.' == pcName[i]))
    {
      pcOut[uOut++] = '-';
    }
    else
    {
      pcOut[uOut++] = pcName[i];
    }
  }
  pcOut[uOut] = '\0';
  if ('\0' == pcOut[0])
  {
    snprintf(pcOut, uCap, "Afar");
  }
}

static bool_t af__lin_mdns_bump_name(dm_io af__lin_mdns_ctx_st *pstCtx)
{
  char *pcAlt = NULL;

  if (pstCtx->u32Collisions >= AF_LIN_MDNS_ALT_LIMIT)
  {
    return DM_FALSE;
  }
  pcAlt = avahi_alternative_service_name(pstCtx->acName);
  if (NULL == pcAlt)
  {
    return DM_FALSE;
  }
  af__lin_mdns_sanitize_name(pcAlt, pstCtx->acName, sizeof(pstCtx->acName));
  avahi_free(pcAlt);
  pstCtx->u32Collisions++;
  return DM_TRUE;
}

static void af__lin_mdns_group_cb(AvahiEntryGroup *pstGroup, AvahiEntryGroupState eState,
                                  void *pvUser)
{
  af__lin_mdns_ctx_st *pstCtx = (af__lin_mdns_ctx_st *)pvUser;

  if ((NULL == pstCtx) || atomic_load_explicit(&pstCtx->bStopping, memory_order_acquire))
  {
    return;
  }
  pstCtx->pstGroup = pstGroup;
  if (AVAHI_ENTRY_GROUP_ESTABLISHED == eState)
  {
    DM_LOG_INFO("avahi published %s.%s port=%u", pstCtx->acName, AF_LIN_MDNS_SVC_TYPE,
                (unsigned)pstCtx->u16Port);
  }
  else if (AVAHI_ENTRY_GROUP_COLLISION == eState)
  {
    if (af__lin_mdns_bump_name(pstCtx))
    {
      DM_LOG_WARN("avahi name collision, retrying as '%s'", pstCtx->acName);
      af__lin_mdns_create_services(avahi_entry_group_get_client(pstGroup), pstCtx);
    }
  }
  else if (AVAHI_ENTRY_GROUP_FAILURE == eState)
  {
    AvahiClient *pstCli = avahi_entry_group_get_client(pstGroup);
    int iErr = (NULL != pstCli) ? avahi_client_errno(pstCli) : AVAHI_ERR_FAILURE;
    DM_LOG_WARN("avahi entry group failure: %s", avahi_strerror(iErr));
  }
}

static void af__lin_mdns_create_services(dm_io AvahiClient *pstClient,
                                         dm_io af__lin_mdns_ctx_st *pstCtx)
{
  int iRc = 0;

  if ((NULL == pstClient) || (NULL == pstCtx) ||
      atomic_load_explicit(&pstCtx->bStopping, memory_order_acquire))
  {
    return;
  }
  if (NULL == pstCtx->pstGroup)
  {
    pstCtx->pstGroup = avahi_entry_group_new(pstClient, af__lin_mdns_group_cb, pstCtx);
    if (NULL == pstCtx->pstGroup)
    {
      DM_LOG_WARN("avahi_entry_group_new failed: %s",
                  avahi_strerror(avahi_client_errno(pstClient)));
      return;
    }
  }
  if (0 == avahi_entry_group_is_empty(pstCtx->pstGroup))
  {
    return;
  }
  for (;;)
  {
    iRc = avahi_entry_group_add_service(pstCtx->pstGroup, AVAHI_IF_UNSPEC, AVAHI_PROTO_UNSPEC,
                                        (AvahiPublishFlags)0, pstCtx->acName, AF_LIN_MDNS_SVC_TYPE,
                                        NULL, NULL, pstCtx->u16Port, "os=linux", "proto=1",
                                        (char *)NULL);
    if (AVAHI_ERR_COLLISION == iRc)
    {
      if (af__lin_mdns_bump_name(pstCtx))
      {
        continue;
      }
      DM_LOG_WARN("avahi service name collision limit reached");
      return;
    }
    if (iRc < 0)
    {
      DM_LOG_WARN("avahi_entry_group_add_service failed: %s", avahi_strerror(iRc));
      return;
    }
    break;
  }
  iRc = avahi_entry_group_commit(pstCtx->pstGroup);
  if (iRc < 0)
  {
    DM_LOG_WARN("avahi_entry_group_commit failed: %s", avahi_strerror(iRc));
  }
}

static void af__lin_mdns_client_cb(AvahiClient *pstClient, AvahiClientState eState, void *pvUser)
{
  af__lin_mdns_ctx_st *pstCtx = (af__lin_mdns_ctx_st *)pvUser;

  if ((NULL == pstCtx) || atomic_load_explicit(&pstCtx->bStopping, memory_order_acquire))
  {
    return;
  }
  pstCtx->pstClient = pstClient;
  if (AVAHI_CLIENT_S_RUNNING == eState)
  {
    af__lin_mdns_create_services(pstClient, pstCtx);
  }
  else if ((AVAHI_CLIENT_S_COLLISION == eState) || (AVAHI_CLIENT_S_REGISTERING == eState))
  {
    if (NULL != pstCtx->pstGroup)
    {
      (void)avahi_entry_group_reset(pstCtx->pstGroup);
    }
  }
  else if (AVAHI_CLIENT_FAILURE == eState)
  {
    int iErr = avahi_client_errno(pstClient);
    if (AVAHI_ERR_DISCONNECTED == iErr)
    {
      int iNewErr = 0;
      DM_LOG_WARN("avahi daemon disconnected, scheduling reconnect");
      if (NULL != pstCtx->pstGroup)
      {
        (void)avahi_entry_group_free(pstCtx->pstGroup);
        pstCtx->pstGroup = NULL;
      }
      avahi_client_free(pstClient);
      pstCtx->pstClient = avahi_client_new(avahi_threaded_poll_get(pstCtx->pstPoll),
                                           AVAHI_CLIENT_NO_FAIL, af__lin_mdns_client_cb, pstCtx,
                                           &iNewErr);
      if (NULL == pstCtx->pstClient)
      {
        DM_LOG_WARN("avahi reconnect failed: %s", avahi_strerror(iNewErr));
      }
    }
    else
    {
      DM_LOG_WARN("avahi client failure: %s", avahi_strerror(iErr));
    }
  }
}

static void af__lin_mdns_destroy(dm_io af__lin_mdns_ctx_st *pstCtx)
{
  if (NULL == pstCtx)
  {
    return;
  }
  atomic_store_explicit(&pstCtx->bStopping, DM_TRUE, memory_order_release);
  if (NULL != pstCtx->pstPoll)
  {
    (void)avahi_threaded_poll_stop(pstCtx->pstPoll);
  }
  if (NULL != pstCtx->pstGroup)
  {
    (void)avahi_entry_group_free(pstCtx->pstGroup);
    pstCtx->pstGroup = NULL;
  }
  if (NULL != pstCtx->pstClient)
  {
    avahi_client_free(pstCtx->pstClient);
    pstCtx->pstClient = NULL;
  }
  if (NULL != pstCtx->pstPoll)
  {
    avahi_threaded_poll_free(pstCtx->pstPoll);
    pstCtx->pstPoll = NULL;
  }
  dm_free_tag(pstCtx);
}

int af_plat_bonjour_start(dm_in const char *pcName, dm_in uint16 u16Port)
{
  af__lin_mdns_ctx_st *pstCtx = NULL;
  int iErr = 0;

  if (0u == u16Port)
  {
    return DM_INVALID;
  }
  af_plat_bonjour_stop();

  pstCtx = (af__lin_mdns_ctx_st *)dm_calloc_tag(1u, sizeof(*pstCtx), DM_MEM_TAG_SOCK);
  if (NULL == pstCtx)
  {
    return DM_ALLOC;
  }
  atomic_init(&pstCtx->bStopping, DM_FALSE);
  af__lin_mdns_sanitize_name(pcName, pstCtx->acName, sizeof(pstCtx->acName));
  pstCtx->u16Port = u16Port;

  pstCtx->pstPoll = avahi_threaded_poll_new();
  if (NULL == pstCtx->pstPoll)
  {
    dm_free_tag(pstCtx);
    return DM_ALLOC;
  }
  pstCtx->pstClient = avahi_client_new(avahi_threaded_poll_get(pstCtx->pstPoll),
                                       AVAHI_CLIENT_NO_FAIL, af__lin_mdns_client_cb, pstCtx, &iErr);
  if (NULL == pstCtx->pstClient)
  {
    DM_LOG_WARN("avahi unavailable (degraded): %s", avahi_strerror(iErr));
    avahi_threaded_poll_free(pstCtx->pstPoll);
    dm_free_tag(pstCtx);
    return DM_SUCCESS;
  }
  if (0 != avahi_threaded_poll_start(pstCtx->pstPoll))
  {
    DM_LOG_WARN("avahi_threaded_poll_start failed");
    if (NULL != pstCtx->pstGroup) { (void)avahi_entry_group_free(pstCtx->pstGroup); }
    avahi_client_free(pstCtx->pstClient);
    avahi_threaded_poll_free(pstCtx->pstPoll);
    dm_free_tag(pstCtx);
    return DM_FAILD;
  }

  (void)pthread_mutex_lock(&g_stMdnsMtx);
  g_pstMdnsCtx = pstCtx;
  (void)pthread_mutex_unlock(&g_stMdnsMtx);
  return DM_SUCCESS;
}

void af_plat_bonjour_stop(void)
{
  af__lin_mdns_ctx_st *pstCtx = NULL;

  (void)pthread_mutex_lock(&g_stMdnsMtx);
  pstCtx = g_pstMdnsCtx;
  g_pstMdnsCtx = NULL;
  (void)pthread_mutex_unlock(&g_stMdnsMtx);
  af__lin_mdns_destroy(pstCtx);
}
