/**
 ******************************************************************************
 * @file    rand_plat.c
 * @brief   DM Windows 平台密码学原语实现（BCryptGenRandom）。
 *          仅在 DM_EXT_CRYPTO=ON 且 Windows 平台编译。
 ******************************************************************************
 */

#include <dm/crypto.h>
#include <dm.h>

#include <windows.h> /* ULONG / NTSTATUS */
#include <bcrypt.h>  /* BCryptGenRandom / BCRYPT_USE_SYSTEM_PREFERRED_RNG */

#define DM__WIN_RAND_CHUNK 0x40000000u

int dm__rand_plat_bytes(dm_out uint8 *pu8Out, dm_in size_t uLen);

int dm__rand_plat_bytes(dm_out uint8 *pu8Out, dm_in size_t uLen)
{
  size_t uDone = 0u;

  if (0u == uLen)
  {
    return DM_OK;
  }
  if (NULL == pu8Out)
  {
    return DM_INVALID;
  }
  while (uDone < uLen)
  {
    size_t uRem = uLen - uDone;
    ULONG ulChunk = (uRem > (size_t)DM__WIN_RAND_CHUNK) ? (ULONG)DM__WIN_RAND_CHUNK : (ULONG)uRem;
    NTSTATUS lStatus =
        BCryptGenRandom(NULL, pu8Out + uDone, ulChunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (lStatus < 0)
    {
      return DM_IO;
    }
    uDone += (size_t)ulChunk;
  }
  return DM_OK;
}
