/**
 ******************************************************************************
 * @file    threading_alt.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   mbedTLS Windows MBEDTLS_THREADING_ALT 互斥锁不透明定义（零 <windows.h> 泄露）。
 ******************************************************************************
 */
#ifndef AF_MBEDTLS_THREADING_ALT_H
#define AF_MBEDTLS_THREADING_ALT_H

#ifdef _WIN32

#ifdef __cplusplus
extern "C"
{
#endif

/* 不透明 64B 8 字节对齐存储，容纳 x64 CRITICAL_SECTION (40B)，不向任何单元泄露 <windows.h> */
typedef struct mbedtls_threading_mutex_t
{
#if defined(__STDC_VERSION__) && (__STDC_VERSION__ >= 201112L)
  _Alignas(8) unsigned char cs_buf[64];
#elif defined(_MSC_VER)
  __declspec(align(8)) unsigned char cs_buf[64];
#else
  unsigned long long cs_buf[8];
#endif
  int is_valid;
} mbedtls_threading_mutex_t;

#ifdef __cplusplus
}
#endif

#endif /* _WIN32 */

#endif /* AF_MBEDTLS_THREADING_ALT_H */
