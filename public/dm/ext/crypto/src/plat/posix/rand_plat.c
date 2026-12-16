/**
 ******************************************************************************
 * @file    rand_plat.c
 * @brief   DM POSIX 平台密码学原语实现（OS CSPRNG）。
 *          仅在 DM_EXT_CRYPTO=ON 且非 Windows 平台编译。
 ******************************************************************************
 */

#include <dm/crypto.h>
#include <dm.h>

#include <errno.h>  /* errno / EINTR */
#include <stdlib.h> /* arc4random_buf */

#if defined(__linux__)
#include <sys/random.h> /* getrandom */
#elif !defined(__APPLE__) && !defined(__FreeBSD__) && !defined(__OpenBSD__)
#include <fcntl.h>  /* open / O_RDONLY / O_CLOEXEC */
#include <unistd.h> /* read / close */
#endif

int dm__rand_plat_bytes(dm_out uint8 *pu8Out, dm_in size_t uLen);

int dm__rand_plat_bytes(dm_out uint8 *pu8Out, dm_in size_t uLen)
{
  if (0u == uLen)
  {
    return DM_OK;
  }
  if (NULL == pu8Out)
  {
    return DM_INVALID;
  }

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__)
  arc4random_buf(pu8Out, uLen);
  return DM_OK;
#elif defined(__linux__)
  size_t uDone = 0u;
  while (uDone < uLen)
  {
    ssize_t iGot = getrandom(pu8Out + uDone, uLen - uDone, 0u);
    if (iGot < 0)
    {
      if (EINTR == errno)
      {
        continue;
      }
      return DM_IO;
    }
    if (0 == iGot)
    {
      return DM_IO;
    }
    uDone += (size_t)iGot;
  }
  return DM_OK;
#else
  int iFd = -1;
  size_t uDone = 0u;

  do
  {
    iFd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  } while ((iFd < 0) && (EINTR == errno));
  if (iFd < 0)
  {
    return DM_IO;
  }
  while (uDone < uLen)
  {
    ssize_t iGot = read(iFd, pu8Out + uDone, uLen - uDone);
    if (iGot < 0)
    {
      if (EINTR == errno)
      {
        continue;
      }
      (void)close(iFd);
      return DM_IO;
    }
    if (0 == iGot)
    {
      (void)close(iFd);
      return DM_IO;
    }
    uDone += (size_t)iGot;
  }
  (void)close(iFd);
  return DM_OK;
#endif
}
