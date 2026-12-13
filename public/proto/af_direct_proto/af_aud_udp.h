/**
 ******************************************************************************
 * @file    af_aud_udp.h
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Afar UDP audio DATA & CTL binary wire framing (Apache-2.0, pure C11).
 *          SPDX-License-Identifier: Apache-2.0
 *          Zero OS headers, zero DM headers, zero crypto library coupling.
 *          Explicit alignment-safe little-endian byte serialization.
 ******************************************************************************
 */
#ifndef AF_AUD_UDP_H
#define AF_AUD_UDP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "af_direct_proto.h"

#ifdef __cplusplus
extern "C"
{
#endif

/* ---- AEAD Nonce Direction Domains ---- */
#define AF_DP_DIR_AUD_M2I               5u
#define AF_DP_DIR_AUD_I2M               6u

/* ---- Audio Wire Framing Constants (AF-016 LLD §2.2-§2.4) ---- */
#define AF_DP_AUD_MAGIC                 0x4641u /* wire bytes 'A', 'F' */
#define AF_DP_AUD_VER                   1u
#define AF_AUD_PKT_DATA                 1u
#define AF_AUD_PKT_CTL                  2u

#define AF_AUD_FLAG_DISCONTINUITY       (1u << 0)
#define AF_AUD_FLAG_SILENCE             (1u << 1)
#define AF_AUD_FLAG_MONO                (1u << 2) /* Phase-2 uplink hint; 0 = stereo */

#define AF_DP_AUD_DATA_HDR_LEN          20u
#define AF_DP_AUD_CTL_LEN               16u
#define AF_DP_AUD_PAYLOAD_MAX                                                                      \
  (AF_DP_UDP_MTU_MAX - AF_DP_UDP_OUTER_LEN - AF_DP_AEAD_TAG_LEN - AF_DP_AUD_DATA_HDR_LEN)
#define AF_DP_AUD_MIN_SAMPLES           120u  /* 2.5ms @ 48kHz */
#define AF_DP_AUD_MAX_SAMPLES           2880u /* 60ms @ 48kHz */

/* ---- Control Packet Opcodes, State Bits & Status Codes ---- */
#define AF_AUD_CTL_HELLO                1u
#define AF_AUD_CTL_SET_STATE            2u
#define AF_AUD_CTL_KEEPALIVE            3u
#define AF_AUD_CTL_BYE                  4u
#define AF_AUD_CTL_ACK                  5u

#define AF_AUD_STATE_DOWN_ON            (1u << 0)
#define AF_AUD_STATE_UP_ON              (1u << 1) /* Phase-2 uplink; Phase-1 host always clears */

#define AF_AUD_STATUS_OK                0u
#define AF_AUD_STATUS_NO_OUTPUT_DEVICE  1u
#define AF_AUD_STATUS_CAPTURE_ERR       2u
#define AF_AUD_STATUS_UNSUPPORTED       3u

typedef struct af_dp_aud_data_hdr
{
  uint8_t flags;
  uint8_t channels;
  uint16_t sample_count;
  uint32_t seq;
  uint64_t capture_us;
} af_dp_aud_data_hdr_t;

typedef struct af_dp_aud_ctl
{
  uint8_t op;
  uint8_t state_flags;
  uint8_t status_code;
  uint32_t ctl_seq;
  uint32_t loss_permille;
} af_dp_aud_ctl_t;

/* ---- API (All <= 5 params, pure C11) ---- */
uint8_t af_dp_aud_peek_type(const uint8_t *plain, size_t len);
int af_dp_aud_data_hdr_encode(uint8_t out[AF_DP_AUD_DATA_HDR_LEN],
                              const af_dp_aud_data_hdr_t *h);
int af_dp_aud_data_hdr_decode(af_dp_aud_data_hdr_t *h, const uint8_t *in, size_t len);
int af_dp_aud_data_encode(const af_dp_aud_data_hdr_t *h, const uint8_t *opus, size_t opus_len,
                          uint8_t *out, size_t *io_len);
int af_dp_aud_data_decode(af_dp_aud_data_hdr_t *h, const uint8_t *in, size_t len,
                          const uint8_t **out_opus, size_t *out_opus_len);
int af_dp_aud_ctl_encode(uint8_t out[AF_DP_AUD_CTL_LEN], const af_dp_aud_ctl_t *ctl);
int af_dp_aud_ctl_decode(af_dp_aud_ctl_t *ctl, const uint8_t *in, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* AF_AUD_UDP_H */
