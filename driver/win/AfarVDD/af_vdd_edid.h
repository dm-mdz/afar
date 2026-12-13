/**
 ******************************************************************************
 * @file    af_vdd_edid.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   VESA EDID 1.4 128-byte base block builder & DTD parser for AfarVDD.
 *
 * SPDX-License-Identifier: Apache-2.0
 ******************************************************************************
 */
#ifndef AF_VDD_EDID_H
#define AF_VDD_EDID_H

#include "af_vdd_ioctl.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline uint8_t af_vdd_edid_checksum(const uint8_t au8Edid[AF_VDD_EDID_SIZE])
{
  uint32_t u32Sum = 0u;
  size_t i = 0u;

  for (i = 0u; i < (AF_VDD_EDID_SIZE - 1u); i++)
  {
    u32Sum += (uint32_t)au8Edid[i];
  }
  return (uint8_t)((256u - (u32Sum & 0xFFu)) & 0xFFu);
}

static inline int af_vdd_edid_verify_checksum(const uint8_t au8Edid[AF_VDD_EDID_SIZE])
{
  uint32_t u32Sum = 0u;
  size_t i = 0u;

  if (NULL == au8Edid)
  {
    return 0;
  }
  if ((0x00u != au8Edid[0]) || (0xFFu != au8Edid[1]) || (0xFFu != au8Edid[2]) ||
      (0xFFu != au8Edid[3]) || (0xFFu != au8Edid[4]) || (0xFFu != au8Edid[5]) ||
      (0xFFu != au8Edid[6]) || (0x00u != au8Edid[7]))
  {
    return 0;
  }
  for (i = 0u; i < AF_VDD_EDID_SIZE; i++)
  {
    u32Sum += (uint32_t)au8Edid[i];
  }
  return (0u == (u32Sum & 0xFFu)) ? 1 : 0;
}

static inline void af_vdd_edid_write_text_desc(uint8_t *pu8Desc, uint8_t u8Tag,
                                               const char *pcText)
{
  size_t uLen = 0u;
  size_t i = 0u;

  memset(pu8Desc, 0x20, 18u);
  pu8Desc[0] = 0x00u;
  pu8Desc[1] = 0x00u;
  pu8Desc[2] = 0x00u;
  pu8Desc[3] = u8Tag;
  pu8Desc[4] = 0x00u;
  if (NULL != pcText)
  {
    while ((uLen < 13u) && ('\0' != pcText[uLen]))
    {
      char c = pcText[uLen];
      pu8Desc[5u + uLen] = ((c >= 0x20) && (c <= 0x7E)) ? (uint8_t)c : (uint8_t)' ';
      uLen++;
    }
  }
  if (uLen < 13u)
  {
    pu8Desc[5u + uLen] = 0x0Au;
    for (i = uLen + 1u; i < 13u; i++)
    {
      pu8Desc[5u + i] = 0x20u;
    }
  }
}

static inline int af_vdd_edid_build(uint32_t u32Width, uint32_t u32Height, uint32_t u32RefreshHz,
                                    uint32_t u32Serial, const char *pcName,
                                    uint8_t au8Out[AF_VDD_EDID_SIZE])
{
  static const uint8_t kHeader[8] = {0x00u, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0xFFu, 0x00u};
  /* Standard sRGB chromaticity coordinates */
  static const uint8_t kChroma[10] = {0xEEu, 0x91u, 0xA3u, 0x54u, 0x4Cu,
                                      0x99u, 0x26u, 0x0Fu, 0x50u, 0x54u};
  uint32_t u32W = u32Width;
  uint32_t u32H = u32Height;
  uint32_t u32Hz = u32RefreshHz;
  uint32_t u32HBlank = 160u;
  uint32_t u32VBlank = 50u;
  uint32_t u32HSyncOff = 48u;
  uint32_t u32HSyncW = 32u;
  uint32_t u32VSyncOff = 3u;
  uint32_t u32VSyncW = 6u;
  uint32_t u32PhysWmm = 240u;
  uint32_t u32PhysHmm = 170u;
  uint64_t u64Pclk10k = 0u;
  uint8_t *pu8Dtd = NULL;
  char acSer[14];
  uint32_t u32Ser = (0u != u32Serial) ? u32Serial : 1u;
  uint32_t u32Tmp = u32Ser;
  int i = 0;

  if (NULL == au8Out)
  {
    return 0;
  }
  if ((u32W < AF_VDD_MIN_WIDTH) || (u32W > 4095u) ||
      (u32H < AF_VDD_MIN_HEIGHT) || (u32H > 4095u))
  {
    return 0;
  }
  if ((u32Hz < AF_VDD_MIN_REFRESH_HZ) || (u32Hz > AF_VDD_MAX_REFRESH_HZ))
  {
    u32Hz = 60u;
  }

  /* Compute CVT-RB-style pixel clock in 10 kHz units; fall back to 60Hz if 16-bit overflows */
  u64Pclk10k = ((uint64_t)(u32W + u32HBlank) * (uint64_t)(u32H + u32VBlank) *
                (uint64_t)u32Hz + 5000ULL) / 10000ULL;
  if (u64Pclk10k > 65535ULL)
  {
    u32Hz = 60u;
    u64Pclk10k = ((uint64_t)(u32W + u32HBlank) * (uint64_t)(u32H + u32VBlank) *
                  (uint64_t)u32Hz + 5000ULL) / 10000ULL;
    if (u64Pclk10k > 65535ULL)
    {
      u64Pclk10k = 65535ULL;
    }
  }
  if (u64Pclk10k < 1ULL)
  {
    u64Pclk10k = 1ULL;
  }

  /* Derive proportional physical dimensions (240mm width, aspect-matched height) */
  u32PhysHmm = (uint32_t)(((uint64_t)u32PhysWmm * (uint64_t)u32H + (u32W / 2u)) / (uint64_t)u32W);
  if (u32PhysHmm < 80u)
  {
    u32PhysHmm = 80u;
  }
  if (u32PhysHmm > 400u)
  {
    u32PhysHmm = 400u;
  }

  memset(au8Out, 0, AF_VDD_EDID_SIZE);
  memcpy(au8Out, kHeader, sizeof(kHeader));

  /* Bytes 8..9: Manufacturer ID "AFR" big-endian (0x04, 0xD2) */
  au8Out[8] = (uint8_t)((AF_VDD_EDID_MFR_BE >> 8) & 0xFFu);
  au8Out[9] = (uint8_t)(AF_VDD_EDID_MFR_BE & 0xFFu);

  /* Bytes 10..11: Product code (little-endian) */
  au8Out[10] = (uint8_t)(AF_VDD_EDID_PRODUCT_ID & 0xFFu);
  au8Out[11] = (uint8_t)((AF_VDD_EDID_PRODUCT_ID >> 8) & 0xFFu);

  /* Bytes 12..15: 32-bit Serial number (little-endian) */
  au8Out[12] = (uint8_t)(u32Ser & 0xFFu);
  au8Out[13] = (uint8_t)((u32Ser >> 8) & 0xFFu);
  au8Out[14] = (uint8_t)((u32Ser >> 16) & 0xFFu);
  au8Out[15] = (uint8_t)((u32Ser >> 24) & 0xFFu);

  /* Bytes 16..17: Manufacture week (1) & year (2026 -> 36 since 1990) */
  au8Out[16] = 1u;
  au8Out[17] = 36u;

  /* Bytes 18..19: EDID 1.4 */
  au8Out[18] = 1u;
  au8Out[19] = 4u;

  /* Bytes 20..24: Digital input (8-bit DisplayPort), physical size in cm, gamma 2.2, RGB 4:4:4 + Preferred DTD */
  au8Out[20] = 0xA5u;
  au8Out[21] = (uint8_t)((u32PhysWmm + 5u) / 10u);
  au8Out[22] = (uint8_t)((u32PhysHmm + 5u) / 10u);
  au8Out[23] = 0x78u; /* Gamma 2.20 */
  au8Out[24] = 0x06u; /* sRGB/RGB444 + Preferred timing mode includes native pixel format */

  /* Bytes 25..34: Chromaticity */
  memcpy(&au8Out[25], kChroma, sizeof(kChroma));

  /* Bytes 35..37: Established timings (none required) */
  au8Out[35] = 0x00u;
  au8Out[36] = 0x00u;
  au8Out[37] = 0x00u;

  /* Bytes 38..53: Standard timings (unused = 0x01 0x01) */
  for (i = 38; i < 54; i++)
  {
    au8Out[i] = 0x01u;
  }

  /* Descriptor 1 (bytes 54..71): Preferred Detailed Timing Descriptor (DTD) */
  pu8Dtd = &au8Out[54];
  pu8Dtd[0] = (uint8_t)(u64Pclk10k & 0xFFu);
  pu8Dtd[1] = (uint8_t)((u64Pclk10k >> 8) & 0xFFu);
  pu8Dtd[2] = (uint8_t)(u32W & 0xFFu);
  pu8Dtd[3] = (uint8_t)(u32HBlank & 0xFFu);
  pu8Dtd[4] = (uint8_t)((((u32W >> 8) & 0x0Fu) << 4) | ((u32HBlank >> 8) & 0x0Fu));
  pu8Dtd[5] = (uint8_t)(u32H & 0xFFu);
  pu8Dtd[6] = (uint8_t)(u32VBlank & 0xFFu);
  pu8Dtd[7] = (uint8_t)((((u32H >> 8) & 0x0Fu) << 4) | ((u32VBlank >> 8) & 0x0Fu));
  pu8Dtd[8] = (uint8_t)(u32HSyncOff & 0xFFu);
  pu8Dtd[9] = (uint8_t)(u32HSyncW & 0xFFu);
  pu8Dtd[10] = (uint8_t)(((u32VSyncOff & 0x0Fu) << 4) | (u32VSyncW & 0x0Fu));
  pu8Dtd[11] = 0x00u;
  pu8Dtd[12] = (uint8_t)(u32PhysWmm & 0xFFu);
  pu8Dtd[13] = (uint8_t)(u32PhysHmm & 0xFFu);
  pu8Dtd[14] = (uint8_t)((((u32PhysWmm >> 8) & 0x0Fu) << 4) | ((u32PhysHmm >> 8) & 0x0Fu));
  pu8Dtd[15] = 0x00u;
  pu8Dtd[16] = 0x00u;
  pu8Dtd[17] = 0x1Eu; /* Digital separate sync, +H, +V, non-interlaced */

  /* Descriptor 2 (bytes 72..89): Display Product Name (0xFC) */
  af_vdd_edid_write_text_desc(&au8Out[72], 0xFCu,
                              ((NULL != pcName) && ('\0' != pcName[0])) ? pcName : "Afar Virtual");

  /* Descriptor 3 (bytes 90..107): Display Range Limits (0xFD) */
  au8Out[90] = 0x00u;
  au8Out[91] = 0x00u;
  au8Out[92] = 0x00u;
  au8Out[93] = 0xFDu;
  au8Out[94] = 0x00u;
  au8Out[95] = 30u;   /* Min V rate Hz */
  au8Out[96] = 144u;  /* Max V rate Hz */
  au8Out[97] = 30u;   /* Min H rate kHz */
  au8Out[98] = 255u;  /* Max H rate kHz */
  au8Out[99] = 65u;   /* Max pixel clock 650 MHz (units of 10 MHz) */
  au8Out[100] = 0x00u;
  au8Out[101] = 0x0Au;
  memset(&au8Out[102], 0x20, 6u);

  /* Descriptor 4 (bytes 108..125): Display Serial Number (0xFF) */
  acSer[0] = 'A';
  acSer[1] = 'F';
  acSer[2] = 'A';
  acSer[3] = 'R';
  for (i = 11; i >= 4; i--)
  {
    uint32_t u32Nib = u32Tmp & 0x0Fu;
    acSer[i] = (char)((u32Nib < 10u) ? ('0' + u32Nib) : ('A' + (u32Nib - 10u)));
    u32Tmp >>= 4;
  }
  acSer[12] = '\0';
  af_vdd_edid_write_text_desc(&au8Out[108], 0xFFu, acSer);

  /* Byte 126: Extension block count = 0; Byte 127: Checksum */
  au8Out[126] = 0x00u;
  au8Out[127] = af_vdd_edid_checksum(au8Out);
  return 1;
}

static inline int af_vdd_edid_parse_dtd(const uint8_t *pu8Edid, size_t uLen,
                                        uint32_t *pu32Width, uint32_t *pu32Height,
                                        uint32_t *pu32RefreshHz)
{
  const uint8_t *pu8Dtd = NULL;
  uint32_t u32Pclk10k = 0u;
  uint32_t u32W = 0u;
  uint32_t u32HBlank = 0u;
  uint32_t u32H = 0u;
  uint32_t u32VBlank = 0u;
  uint64_t u64Den = 0u;
  uint32_t u32Hz = 60u;

  if ((NULL == pu8Edid) || (uLen < AF_VDD_EDID_SIZE) || (!af_vdd_edid_verify_checksum(pu8Edid)))
  {
    return 0;
  }
  pu8Dtd = &pu8Edid[54];
  u32Pclk10k = (uint32_t)pu8Dtd[0] | ((uint32_t)pu8Dtd[1] << 8);
  if (0u == u32Pclk10k)
  {
    return 0;
  }
  u32W = (uint32_t)pu8Dtd[2] | (((uint32_t)(pu8Dtd[4] >> 4) & 0x0Fu) << 8);
  u32HBlank = (uint32_t)pu8Dtd[3] | (((uint32_t)pu8Dtd[4] & 0x0Fu) << 8);
  u32H = (uint32_t)pu8Dtd[5] | (((uint32_t)(pu8Dtd[7] >> 4) & 0x0Fu) << 8);
  u32VBlank = (uint32_t)pu8Dtd[6] | (((uint32_t)pu8Dtd[7] & 0x0Fu) << 8);
  if ((0u == u32W) || (0u == u32H))
  {
    return 0;
  }
  u64Den = (uint64_t)(u32W + u32HBlank) * (uint64_t)(u32H + u32VBlank);
  if (u64Den > 0u)
  {
    u32Hz = (uint32_t)(((uint64_t)u32Pclk10k * 10000ULL + (u64Den / 2ULL)) / u64Den);
  }
  if ((u32Hz < AF_VDD_MIN_REFRESH_HZ) || (u32Hz > AF_VDD_MAX_REFRESH_HZ))
  {
    u32Hz = 60u;
  }
  if (NULL != pu32Width)
  {
    *pu32Width = u32W;
  }
  if (NULL != pu32Height)
  {
    *pu32Height = u32H;
  }
  if (NULL != pu32RefreshHz)
  {
    *pu32RefreshHz = u32Hz;
  }
  return 1;
}

#ifdef __cplusplus
}
#endif

#endif /* AF_VDD_EDID_H */
