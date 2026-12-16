/**
 ******************************************************************************
 * @file    threading_alt.h
 * @brief   mbedTLS Windows MBEDTLS_THREADING_ALT opaque SRWLOCK mutex (no <windows.h>).
 ******************************************************************************
 */
#ifndef DM_MBEDTLS_THREADING_ALT_H
#define DM_MBEDTLS_THREADING_ALT_H

#ifdef _WIN32

#ifdef __cplusplus
extern "C"
{
#endif

/* Opaque SRWLOCK slot (sizeof(SRWLOCK) == sizeof(void *)); zero <windows.h> leak. */
typedef struct mbedtls_threading_mutex_t
{
  void *pvLock;
  int iValid;
} mbedtls_threading_mutex_t;

#ifdef __cplusplus
}
#endif

#endif /* _WIN32 */

#endif /* DM_MBEDTLS_THREADING_ALT_H */
