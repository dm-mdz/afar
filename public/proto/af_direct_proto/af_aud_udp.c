/**
 ******************************************************************************
 * @file    af_aud_udp.c
 * @author  Afar_C
 * @version 1.0.0
 * @brief   Afar UDP audio DATA & CTL binary wire codec (Apache-2.0, pure C11).
 *          SPDX-License-Identifier: Apache-2.0
 *          Pure C11 standard library only, explicit alignment-safe byte shifts.
 ******************************************************************************
 */

#include "af_direct_proto.h"

#include <string.h>

static void put16(uint8_t *p, uint16_t v)
{
  p[0] = (uint8_t)(v & 0xFFu);
  p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static uint16_t get16(const uint8_t *p)
{
  return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void put32(uint8_t *p, uint32_t v)
{
  put16(p, (uint16_t)(v & 0xFFFFu));
  put16(p + 2u, (uint16_t)(v >> 16));
}

static uint32_t get32(const uint8_t *p)
{
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put64(uint8_t *p, uint64_t v)
{
  put32(p, (uint32_t)(v & 0xFFFFFFFFull));
  put32(p + 4u, (uint32_t)(v >> 32));
}

static uint64_t get64(const uint8_t *p)
{
  return (uint64_t)get32(p) | ((uint64_t)get32(p + 4u) << 32);
}

static int validate_data_hdr(const af_dp_aud_data_hdr_t *h)
{
  if (1u != h->channels && 2u != h->channels)
  {
    return AF_DP_ERR_FORMAT;
  }
  if (0u == h->seq)
  {
    return AF_DP_ERR_LIMIT;
  }
  if (0u == h->sample_count)
  {
    if (0u == (h->flags & AF_AUD_FLAG_SILENCE))
    {
      return AF_DP_ERR_FORMAT;
    }
    return AF_DP_OK;
  }
  if (h->sample_count < AF_DP_AUD_MIN_SAMPLES || h->sample_count > AF_DP_AUD_MAX_SAMPLES)
  {
    return AF_DP_ERR_LIMIT;
  }
  return AF_DP_OK;
}

uint8_t af_dp_aud_peek_type(const uint8_t *plain, size_t len)
{
  if (NULL == plain || len < 4u)
  {
    return 0u;
  }
  if (AF_DP_AUD_MAGIC != get16(plain) || AF_DP_AUD_VER != plain[2])
  {
    return 0u;
  }
  if (AF_AUD_PKT_DATA == plain[3] || AF_AUD_PKT_CTL == plain[3])
  {
    return plain[3];
  }
  return 0u;
}

int af_dp_aud_data_hdr_encode(uint8_t out[AF_DP_AUD_DATA_HDR_LEN],
                              const af_dp_aud_data_hdr_t *h)
{
  int rc = AF_DP_OK;

  if (NULL == out || NULL == h)
  {
    return AF_DP_ERR_ARG;
  }
  rc = validate_data_hdr(h);
  if (AF_DP_OK != rc)
  {
    return rc;
  }
  put16(out, AF_DP_AUD_MAGIC);
  out[2] = AF_DP_AUD_VER;
  out[3] = AF_AUD_PKT_DATA;
  out[4] = h->flags;
  out[5] = h->channels;
  put16(out + 6u, h->sample_count);
  put32(out + 8u, h->seq);
  put64(out + 12u, h->capture_us);
  return AF_DP_OK;
}

int af_dp_aud_data_hdr_decode(af_dp_aud_data_hdr_t *h, const uint8_t *in, size_t len)
{
  af_dp_aud_data_hdr_t t;
  int rc = AF_DP_OK;

  if (NULL == h || NULL == in)
  {
    return AF_DP_ERR_ARG;
  }
  if (len < AF_DP_AUD_DATA_HDR_LEN)
  {
    return AF_DP_ERR_SHORT;
  }
  if (AF_DP_AUD_MAGIC != get16(in))
  {
    return AF_DP_ERR_MAGIC;
  }
  if (AF_DP_AUD_VER != in[2] || AF_AUD_PKT_DATA != in[3])
  {
    return AF_DP_ERR_FORMAT;
  }
  t.flags = in[4];
  t.channels = in[5];
  t.sample_count = get16(in + 6u);
  t.seq = get32(in + 8u);
  t.capture_us = get64(in + 12u);
  rc = validate_data_hdr(&t);
  if (AF_DP_OK != rc)
  {
    return rc;
  }
  *h = t;
  return AF_DP_OK;
}

int af_dp_aud_data_encode(const af_dp_aud_data_hdr_t *h, const uint8_t *opus, size_t opus_len,
                          uint8_t *out, size_t *io_len)
{
  size_t total = 0u;
  int rc = AF_DP_OK;

  if (NULL == h || NULL == out || NULL == io_len)
  {
    return AF_DP_ERR_ARG;
  }
  if (opus_len > 0u && NULL == opus)
  {
    return AF_DP_ERR_ARG;
  }
  if (opus_len > AF_DP_AUD_PAYLOAD_MAX)
  {
    return AF_DP_ERR_LIMIT;
  }
  if (0u == opus_len && 0u == (h->flags & AF_AUD_FLAG_SILENCE))
  {
    return AF_DP_ERR_FORMAT;
  }
  total = AF_DP_AUD_DATA_HDR_LEN + opus_len;
  if (*io_len < total)
  {
    return AF_DP_ERR_SHORT;
  }
  rc = af_dp_aud_data_hdr_encode(out, h);
  if (AF_DP_OK != rc)
  {
    return rc;
  }
  if (opus_len > 0u)
  {
    memcpy(out + AF_DP_AUD_DATA_HDR_LEN, opus, opus_len);
  }
  *io_len = total;
  return AF_DP_OK;
}

int af_dp_aud_data_decode(af_dp_aud_data_hdr_t *h, const uint8_t *in, size_t len,
                          const uint8_t **out_opus, size_t *out_opus_len)
{
  af_dp_aud_data_hdr_t t;
  size_t pay_len = 0u;
  int rc = AF_DP_OK;

  if (NULL == h || NULL == in || NULL == out_opus || NULL == out_opus_len)
  {
    return AF_DP_ERR_ARG;
  }
  rc = af_dp_aud_data_hdr_decode(&t, in, len);
  if (AF_DP_OK != rc)
  {
    return rc;
  }
  pay_len = len - AF_DP_AUD_DATA_HDR_LEN;
  if (pay_len > AF_DP_AUD_PAYLOAD_MAX)
  {
    return AF_DP_ERR_LIMIT;
  }
  if (0u == pay_len && 0u == (t.flags & AF_AUD_FLAG_SILENCE))
  {
    return AF_DP_ERR_FORMAT;
  }
  *h = t;
  *out_opus = (pay_len > 0u) ? (in + AF_DP_AUD_DATA_HDR_LEN) : NULL;
  *out_opus_len = pay_len;
  return AF_DP_OK;
}

int af_dp_aud_ctl_encode(uint8_t out[AF_DP_AUD_CTL_LEN], const af_dp_aud_ctl_t *ctl)
{
  uint32_t loss = 0u;

  if (NULL == out || NULL == ctl)
  {
    return AF_DP_ERR_ARG;
  }
  if (ctl->op < AF_AUD_CTL_HELLO || ctl->op > AF_AUD_CTL_ACK ||
      ctl->status_code > AF_AUD_STATUS_UNSUPPORTED)
  {
    return AF_DP_ERR_FORMAT;
  }
  loss = (ctl->loss_permille > 1000u) ? 1000u : ctl->loss_permille;
  put16(out, AF_DP_AUD_MAGIC);
  out[2] = AF_DP_AUD_VER;
  out[3] = AF_AUD_PKT_CTL;
  out[4] = ctl->op;
  out[5] = ctl->state_flags;
  out[6] = ctl->status_code;
  out[7] = 0u;
  put32(out + 8u, ctl->ctl_seq);
  put32(out + 12u, loss);
  return AF_DP_OK;
}

int af_dp_aud_ctl_decode(af_dp_aud_ctl_t *ctl, const uint8_t *in, size_t len)
{
  uint32_t loss = 0u;

  if (NULL == ctl || NULL == in)
  {
    return AF_DP_ERR_ARG;
  }
  if (len != AF_DP_AUD_CTL_LEN)
  {
    return (len < AF_DP_AUD_CTL_LEN) ? AF_DP_ERR_SHORT : AF_DP_ERR_FORMAT;
  }
  if (AF_DP_AUD_MAGIC != get16(in))
  {
    return AF_DP_ERR_MAGIC;
  }
  if (AF_DP_AUD_VER != in[2] || AF_AUD_PKT_CTL != in[3])
  {
    return AF_DP_ERR_FORMAT;
  }
  if (in[4] < AF_AUD_CTL_HELLO || in[4] > AF_AUD_CTL_ACK ||
      in[6] > AF_AUD_STATUS_UNSUPPORTED || 0u != in[7])
  {
    return AF_DP_ERR_FORMAT;
  }
  loss = get32(in + 12u);
  ctl->op = in[4];
  ctl->state_flags = in[5];
  ctl->status_code = in[6];
  ctl->ctl_seq = get32(in + 8u);
  ctl->loss_permille = (loss > 1000u) ? 1000u : loss;
  return AF_DP_OK;
}
