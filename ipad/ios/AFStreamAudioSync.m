/**
 ******************************************************************************
 * @file    AFStreamAudioSync.m
 * @author  Afar_C
 * @version 1.0.0
 * @brief   iPad 端纯 C11 音频无锁 SPSC、抖动重排、libopus 解码/PLC/FEC 与音画追齐实现。
 ******************************************************************************
 */

#import "AFStreamAudioSync.h"

#include <opus.h>

#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define AF_AUD_SAMPLE_RATE      48000u
#define AF_AUD_CHANNELS         2u
#define AF_AUD_FRAME_SAMPLES    960u
#define AF_AUD_FRAME_US         20000ULL
#define AF_AUD_SPSC_CAP         32u
#define AF_AUD_SPSC_MASK        (AF_AUD_SPSC_CAP - 1u)
#define AF_AUD_JITTER_CAP       16u
#define AF_AUD_JITTER_MASK      (AF_AUD_JITTER_CAP - 1u)
#define AF_AUD_JITTER_MAX_SLOTS 12u
#define AF_AUD_PREBUF_FRAMES    4u   /* 80ms jitter cushion */
#define AF_AUD_FADE_SAMPLES     240u /* 5ms @ 48kHz */
#define AF_AUD_PLC_MAX_FULL     5u   /* 100ms before smooth fade to silence */
#define AF_AUD_PLC_RESET_STREAK 25u  /* 500ms drought -> realign on next pkt */
#define AF_AUD_DEADBAND_US      85000LL
#define AF_AUD_RESAMPLE_MAX_US  180000LL
#define AF_AUD_JUMP_TARGET_US   70000LL
#define AF_AUD_EWMA_RESET_US    500000LL
#define AF_AUD_VIDEO_STALE_US   2000000ULL
#define AF_AUD_MAX_COMP_LAT_US  30000ULL

typedef struct af_aud_pkt_slot
{
  bool occupied;
  uint8_t flags;
  uint8_t channels;
  uint16_t sample_count;
  uint16_t payload_len;
  uint32_t seq;
  uint32_t gen;
  uint64_t capture_us;
  uint8_t payload[AF_DP_AUD_PAYLOAD_MAX];
} af_aud_pkt_slot_t;

typedef struct af_aud_vanchor
{
  _Atomic uint32_t seq;
  _Atomic uint64_t host_us;
  _Atomic uint64_t local_us;
} af_aud_vanchor_t;

struct af_aud_sync
{
  OpusDecoder *dec;

  /* 32-slot lock-free SPSC ring (written by audIoQueue, drained by RT audio pull) */
  af_aud_pkt_slot_t spsc[AF_AUD_SPSC_CAP];
  _Atomic uint32_t spsc_head;
  _Atomic uint32_t spsc_tail;
  _Atomic uint32_t reset_gen;

  /* Atomic seqlock video anchor & output latency */
  af_aud_vanchor_t vanchor;
  _Atomic uint64_t output_latency_us;
  _Atomic uint32_t win_ok;
  _Atomic uint32_t win_lost;
  _Atomic uint64_t spsc_drops;

  /* Consumer-only state (RT audio pull thread exclusively) */
  uint32_t seen_reset_gen;
  af_aud_pkt_slot_t jitter[AF_AUD_JITTER_CAP];
  uint32_t jitter_count;
  uint32_t next_seq;
  bool has_next_seq;
  bool in_dtx_silence;
  bool priming;
  uint32_t plc_streak;

  /* Current decoded frame (index 0 = previous tail stereo sample, 1..960 = current frame) */
  int16_t cur_pcm[(AF_AUD_FRAME_SAMPLES + 1u) * AF_AUD_CHANNELS];
  bool cur_valid;
  double src_pos;
  double ratio;
  uint64_t cur_frame_cap_us;
  bool has_cur_cap_us;

  /* Crossfade / silence insertion state */
  int16_t last_out[AF_AUD_CHANNELS];
  int16_t xfade_from[AF_AUD_CHANNELS];
  uint32_t xfade_pos;
  uint32_t xfade_len;
  uint32_t insert_silence_frames;

  /* EWMA video clock offset state */
  uint32_t last_vanchor_seq;
  uint64_t last_vanchor_local_us;
  int64_t ewma_off_us;
  bool ewma_inited;
  int64_t last_drift_us;

  /* Diagnostics */
  uint64_t frames_ok;
  uint64_t frames_fec;
  uint64_t frames_plc;
  uint64_t frames_silence;
  uint64_t frames_dropped;
  uint64_t discontinuity_fades;
};

static uint32_t aud_seq_next(uint32_t seq)
{
  uint32_t n = seq + 1u;
  return (n == 0u) ? 1u : n;
}

static int64_t aud_llabs(int64_t v)
{
  return (v < 0LL) ? -v : v;
}

static int16_t aud_clamp_i16(int32_t v)
{
  if (v > 32767) { return 32767; }
  if (v < -32768) { return -32768; }
  return (int16_t)v;
}

static void aud_apply_fade_in(int16_t *pcm, uint32_t fade_frames)
{
  for (uint32_t i = 0u; i < fade_frames; i++) {
    int32_t num = (int32_t)i;
    int32_t den = (int32_t)fade_frames;
    pcm[i * 2u] = (int16_t)(((int32_t)pcm[i * 2u] * num) / den);
    pcm[i * 2u + 1u] = (int16_t)(((int32_t)pcm[i * 2u + 1u] * num) / den);
  }
}

static void aud_apply_fade_out(int16_t *pcm, uint32_t total_frames)
{
  for (uint32_t i = 0u; i < total_frames; i++) {
    int32_t num = (int32_t)(total_frames - 1u - i);
    int32_t den = (int32_t)total_frames;
    pcm[i * 2u] = (int16_t)(((int32_t)pcm[i * 2u] * num) / den);
    pcm[i * 2u + 1u] = (int16_t)(((int32_t)pcm[i * 2u + 1u] * num) / den);
  }
}

static void aud_begin_xfade(af_aud_sync_t *s)
{
  s->xfade_from[0] = s->last_out[0];
  s->xfade_from[1] = s->last_out[1];
  s->xfade_pos = 0u;
  s->xfade_len = AF_AUD_FADE_SAMPLES;
}

static void aud_jitter_clear(af_aud_sync_t *s)
{
  for (uint32_t i = 0u; i < AF_AUD_JITTER_CAP; i++) {
    s->jitter[i].occupied = false;
  }
  s->jitter_count = 0u;
}

static void aud_jitter_drop_to(af_aud_sync_t *s, uint32_t target_keep)
{
  uint32_t guard = 0u;
  while (s->jitter_count > target_keep && guard < AF_AUD_JITTER_CAP * 2u) {
    af_aud_pkt_slot_t *slot = &s->jitter[s->next_seq & AF_AUD_JITTER_MASK];
    if (slot->occupied && slot->seq == s->next_seq) {
      slot->occupied = false;
      s->jitter_count -= 1u;
      s->frames_dropped += 1ULL;
    }
    s->next_seq = aud_seq_next(s->next_seq);
    guard += 1u;
  }
}

static void aud_jitter_insert(af_aud_sync_t *s, const af_aud_pkt_slot_t *pkt)
{
  if (!s->has_next_seq) {
    aud_jitter_clear(s);
    s->next_seq = pkt->seq;
    s->has_next_seq = true;
  }
  int32_t diff = (int32_t)(pkt->seq - s->next_seq);
  bool is_disc = ((pkt->flags & AF_AUD_FLAG_DISCONTINUITY) != 0u);
  if ((is_disc && (s->in_dtx_silence || s->plc_streak > 0u || diff < -6 || diff > 6)) ||
      diff >= (int32_t)AF_AUD_JITTER_CAP) {
    if (s->in_dtx_silence || s->plc_streak > 0u) { s->priming = true; }
    aud_jitter_clear(s);
    s->next_seq = pkt->seq;
    diff = 0;
  } else if (diff < 0) {
    s->frames_dropped += 1ULL;
    return;
  }
  af_aud_pkt_slot_t *dst = &s->jitter[pkt->seq & AF_AUD_JITTER_MASK];
  if (dst->occupied && dst->seq == pkt->seq) {
    return;
  }
  if (!dst->occupied) {
    s->jitter_count += 1u;
  } else {
    s->frames_dropped += 1ULL;
  }
  *dst = *pkt;
  dst->occupied = true;
  if (s->jitter_count > AF_AUD_JITTER_MAX_SLOTS) {
    aud_jitter_drop_to(s, AF_AUD_PREBUF_FRAMES);
  }
}

static void aud_apply_pending_reset(af_aud_sync_t *s)
{
  uint32_t rg = atomic_load_explicit(&s->reset_gen, memory_order_acquire);
  if (rg == s->seen_reset_gen) {
    return;
  }
  aud_jitter_clear(s);
  s->next_seq = 0u;
  s->has_next_seq = false;
  s->in_dtx_silence = false;
  s->priming = true;
  s->plc_streak = 0u;
  memset(s->cur_pcm, 0, sizeof(s->cur_pcm));
  s->cur_valid = false;
  s->src_pos = 0.0;
  s->ratio = 1.0;
  s->cur_frame_cap_us = 0ULL;
  s->has_cur_cap_us = false;
  s->last_out[0] = 0;
  s->last_out[1] = 0;
  s->xfade_from[0] = 0;
  s->xfade_from[1] = 0;
  s->xfade_pos = 0u;
  s->xfade_len = 0u;
  s->insert_silence_frames = 0u;
  s->last_vanchor_seq = 0u;
  s->last_vanchor_local_us = 0ULL;
  s->ewma_off_us = 0LL;
  s->ewma_inited = false;
  s->last_drift_us = 0LL;
  s->frames_ok = 0ULL;
  s->frames_fec = 0ULL;
  s->frames_plc = 0ULL;
  s->frames_silence = 0ULL;
  s->frames_dropped = 0ULL;
  s->discontinuity_fades = 0ULL;
  atomic_store_explicit(&s->win_ok, 0u, memory_order_relaxed);
  atomic_store_explicit(&s->win_lost, 0u, memory_order_relaxed);
  atomic_store_explicit(&s->spsc_drops, 0ULL, memory_order_relaxed);
  if (s->dec != NULL) {
    (void)opus_decoder_ctl(s->dec, OPUS_RESET_STATE);
  }
  s->seen_reset_gen = rg;
}

static void aud_drain_spsc(af_aud_sync_t *s)
{
  uint32_t head = atomic_load_explicit(&s->spsc_head, memory_order_relaxed);
  uint32_t tail = atomic_load_explicit(&s->spsc_tail, memory_order_acquire);
  while (head != tail) {
    const af_aud_pkt_slot_t *slot = &s->spsc[head & AF_AUD_SPSC_MASK];
    if (slot->gen == s->seen_reset_gen) {
      aud_jitter_insert(s, slot);
    }
    head += 1u;
  }
  atomic_store_explicit(&s->spsc_head, head, memory_order_release);
}

static void aud_read_video_anchor(af_aud_sync_t *s)
{
  for (uint32_t tries = 0u; tries < 4u; tries++) {
    uint32_t s1 = atomic_load_explicit(&s->vanchor.seq, memory_order_acquire);
    if (s1 == 0u || (s1 & 1u) != 0u) {
      continue;
    }
    uint64_t host_us = atomic_load_explicit(&s->vanchor.host_us, memory_order_relaxed);
    uint64_t local_us = atomic_load_explicit(&s->vanchor.local_us, memory_order_relaxed);
    atomic_thread_fence(memory_order_acquire);
    uint32_t s2 = atomic_load_explicit(&s->vanchor.seq, memory_order_relaxed);
    if (s1 != s2) {
      continue;
    }
    if (s1 != s->last_vanchor_seq) {
      int64_t sample_off = (int64_t)local_us - (int64_t)host_us;
      if (!s->ewma_inited || aud_llabs(sample_off - s->ewma_off_us) > AF_AUD_EWMA_RESET_US) {
        s->ewma_off_us = sample_off;
        s->ewma_inited = true;
      } else {
        s->ewma_off_us += (sample_off - s->ewma_off_us) / 16LL;
      }
      s->last_vanchor_seq = s1;
      s->last_vanchor_local_us = local_us;
    }
    break;
  }
}

static bool aud_decode_missing_frame(af_aud_sync_t *s, int16_t *out_pcm)
{
  if (!s->has_next_seq || s->in_dtx_silence) {
    memset(out_pcm, 0, AF_AUD_FRAME_SAMPLES * AF_AUD_CHANNELS * sizeof(int16_t));
    return false;
  }

  /* Missing next_seq: peek next_seq + 1 for in-band Opus FEC recovery */
  uint32_t next1 = aud_seq_next(s->next_seq);
  af_aud_pkt_slot_t *peek = &s->jitter[next1 & AF_AUD_JITTER_MASK];
  if (peek->occupied && peek->seq == next1 &&
      peek->payload_len > 0u && (peek->flags & AF_AUD_FLAG_SILENCE) == 0u) {
    int n = opus_decode(s->dec, peek->payload, (opus_int32)peek->payload_len,
                        out_pcm, (int)AF_AUD_FRAME_SAMPLES, 1);
    if (n <= 0) {
      memset(out_pcm, 0, AF_AUD_FRAME_SAMPLES * AF_AUD_CHANNELS * sizeof(int16_t));
    }
    if (peek->capture_us >= AF_AUD_FRAME_US) {
      s->cur_frame_cap_us = peek->capture_us - AF_AUD_FRAME_US;
      s->has_cur_cap_us = true;
    } else if (s->has_cur_cap_us) {
      s->cur_frame_cap_us += AF_AUD_FRAME_US;
    }
    s->next_seq = next1;
    s->plc_streak = 0u;
    s->frames_fec += 1ULL;
    atomic_fetch_add_explicit(&s->win_lost, 1u, memory_order_relaxed);
    return true;
  }

  /* Explicit Opus PLC; fade smoothly to silence after >5 consecutive frames (100ms) */
  s->plc_streak += 1u;
  s->frames_plc += 1ULL;
  atomic_fetch_add_explicit(&s->win_lost, 1u, memory_order_relaxed);
  if (s->plc_streak <= AF_AUD_PLC_MAX_FULL) {
    int n = opus_decode(s->dec, NULL, 0, out_pcm, (int)AF_AUD_FRAME_SAMPLES, 0);
    if (n <= 0) {
      memset(out_pcm, 0, AF_AUD_FRAME_SAMPLES * AF_AUD_CHANNELS * sizeof(int16_t));
    }
  } else if (s->plc_streak == (AF_AUD_PLC_MAX_FULL + 1u)) {
    int n = opus_decode(s->dec, NULL, 0, out_pcm, (int)AF_AUD_FRAME_SAMPLES, 0);
    if (n > 0) {
      aud_apply_fade_out(out_pcm, AF_AUD_FRAME_SAMPLES);
    } else {
      memset(out_pcm, 0, AF_AUD_FRAME_SAMPLES * AF_AUD_CHANNELS * sizeof(int16_t));
    }
  } else {
    memset(out_pcm, 0, AF_AUD_FRAME_SAMPLES * AF_AUD_CHANNELS * sizeof(int16_t));
  }
  if (s->has_cur_cap_us) {
    s->cur_frame_cap_us += AF_AUD_FRAME_US;
  }
  s->next_seq = next1;
  if (s->plc_streak >= AF_AUD_PLC_RESET_STREAK && s->jitter_count == 0u) {
    s->has_next_seq = false;
    s->priming = true;
  }
  return (s->plc_streak <= (AF_AUD_PLC_MAX_FULL + 1u));
}

static bool aud_decode_next_frame(af_aud_sync_t *s, int16_t *out_pcm)
{
  af_aud_pkt_slot_t *cur = &s->jitter[s->next_seq & AF_AUD_JITTER_MASK];
  bool exited_priming = false;
  if (s->priming) {
    bool cur_sil = s->has_next_seq && cur->occupied && (cur->seq == s->next_seq) &&
                   ((cur->flags & AF_AUD_FLAG_SILENCE) != 0u || cur->payload_len == 0u);
    if (!s->has_next_seq || (s->jitter_count < AF_AUD_PREBUF_FRAMES && !cur_sil)) {
      memset(out_pcm, 0, AF_AUD_FRAME_SAMPLES * AF_AUD_CHANNELS * sizeof(int16_t));
      return false;
    }
    s->priming = false;
    exited_priming = !cur_sil;
  }
  if (!s->has_next_seq || !cur->occupied || cur->seq != s->next_seq) {
    return aud_decode_missing_frame(s, out_pcm);
  }
  af_aud_pkt_slot_t pkt = *cur;
  cur->occupied = false;
  s->jitter_count -= 1u;
  s->next_seq = aud_seq_next(s->next_seq);
  if (pkt.capture_us != 0ULL) { s->cur_frame_cap_us = pkt.capture_us; s->has_cur_cap_us = true; }
  if ((pkt.flags & AF_AUD_FLAG_SILENCE) != 0u || pkt.payload_len == 0u) {
    memset(out_pcm, 0, AF_AUD_FRAME_SAMPLES * AF_AUD_CHANNELS * sizeof(int16_t));
    s->in_dtx_silence = true;
    s->priming = true;
    s->plc_streak = 0u;
    s->frames_silence += 1ULL;
    s->frames_ok += 1ULL;
    atomic_fetch_add_explicit(&s->win_ok, 1u, memory_order_relaxed);
    return true;
  }
  int n = opus_decode(s->dec, pkt.payload, (opus_int32)pkt.payload_len,
                      out_pcm, (int)AF_AUD_FRAME_SAMPLES, 0);
  if (n <= 0) { memset(out_pcm, 0, AF_AUD_FRAME_SAMPLES * AF_AUD_CHANNELS * sizeof(int16_t)); }
  bool disc_fade = s->in_dtx_silence || (pkt.flags & AF_AUD_FLAG_DISCONTINUITY) != 0u ||
                   s->plc_streak > AF_AUD_PLC_MAX_FULL;
  if (exited_priming || disc_fade) {
    aud_apply_fade_in(out_pcm, AF_AUD_FADE_SAMPLES);
    if (disc_fade) { s->discontinuity_fades += 1ULL; }
  }
  s->in_dtx_silence = false;
  s->plc_streak = 0u;
  s->frames_ok += 1ULL;
  atomic_fetch_add_explicit(&s->win_ok, 1u, memory_order_relaxed);
  return true;
}

static bool aud_load_next_cur_frame(af_aud_sync_t *s)
{
  if (s->cur_valid) {
    s->cur_pcm[0] = s->cur_pcm[AF_AUD_FRAME_SAMPLES * 2u];
    s->cur_pcm[1] = s->cur_pcm[AF_AUD_FRAME_SAMPLES * 2u + 1u];
  } else {
    s->cur_pcm[0] = 0;
    s->cur_pcm[1] = 0;
  }
  bool active = aud_decode_next_frame(s, s->cur_pcm + 2u);
  s->cur_valid = active;
  return active;
}

static void aud_handle_large_late_drift(af_aud_sync_t *s, uint64_t now_local_us, uint64_t comp_lat)
{
  uint32_t dropped = 0u;
  while (s->jitter_count > AF_AUD_PREBUF_FRAMES && dropped < AF_AUD_JITTER_CAP) {
    af_aud_pkt_slot_t *peek = &s->jitter[s->next_seq & AF_AUD_JITTER_MASK];
    if (peek->occupied && peek->seq == s->next_seq && peek->capture_us != 0ULL) {
      int64_t est = (int64_t)(now_local_us + comp_lat) - ((int64_t)peek->capture_us + s->ewma_off_us);
      if (est <= AF_AUD_JUMP_TARGET_US) {
        break;
      }
    }
    if (peek->occupied && peek->seq == s->next_seq) {
      peek->occupied = false;
      s->jitter_count -= 1u;
      s->frames_dropped += 1ULL;
    }
    s->next_seq = aud_seq_next(s->next_seq);
    dropped += 1u;
  }
  if (dropped > 0u) {
    aud_begin_xfade(s);
    s->src_pos = 0.0;
    (void)aud_load_next_cur_frame(s);
  }
  s->ratio = (dropped > 0u || s->jitter_count <= AF_AUD_PREBUF_FRAMES) ? 1.0 : 1.01;
}

static void aud_update_sync_ratio(af_aud_sync_t *s, uint64_t now_local_us)
{
  aud_read_video_anchor(s);
  int64_t anchor_age = (int64_t)now_local_us - (int64_t)s->last_vanchor_local_us;
  bool video_fresh = s->ewma_inited &&
                     (anchor_age <= (int64_t)AF_AUD_VIDEO_STALE_US) &&
                     (anchor_age >= -(int64_t)AF_AUD_VIDEO_STALE_US);
  if (video_fresh && s->has_cur_cap_us) {
    uint64_t out_lat = atomic_load_explicit(&s->output_latency_us, memory_order_relaxed);
    uint64_t comp_lat = (out_lat < AF_AUD_MAX_COMP_LAT_US) ? out_lat : AF_AUD_MAX_COMP_LAT_US;
    uint64_t play_cap_us = s->cur_frame_cap_us + (uint64_t)((s->src_pos * 1000000.0) / 48000.0);
    int64_t drift = (int64_t)(now_local_us + comp_lat) - ((int64_t)play_cap_us + s->ewma_off_us);
    s->last_drift_us = drift;
    if (aud_llabs(drift) <= AF_AUD_DEADBAND_US) {
      s->ratio = 1.0;
    } else if (aud_llabs(drift) <= AF_AUD_RESAMPLE_MAX_US) {
      s->ratio = (drift > 0LL) ? ((s->jitter_count > AF_AUD_PREBUF_FRAMES) ? 1.01 : 1.0) : 0.99;
    } else if (drift > AF_AUD_RESAMPLE_MAX_US) {
      aud_handle_large_late_drift(s, now_local_us, comp_lat);
    } else {
      int64_t excess_us = -drift - AF_AUD_JUMP_TARGET_US;
      uint32_t sil = (uint32_t)((excess_us * (int64_t)AF_AUD_SAMPLE_RATE) / 1000000LL);
      uint32_t headroom = (s->jitter_count + 1u < AF_AUD_JITTER_MAX_SLOTS)
                              ? (AF_AUD_JITTER_MAX_SLOTS - s->jitter_count - 1u)
                              : 1u;
      if (headroom > 5u) { headroom = 5u; }
      uint32_t max_sil = headroom * AF_AUD_FRAME_SAMPLES;
      if (sil < AF_AUD_FRAME_SAMPLES) { sil = AF_AUD_FRAME_SAMPLES; }
      if (sil > max_sil) { sil = max_sil; }
      s->insert_silence_frames = sil;
      aud_begin_xfade(s);
      s->ratio = 1.0;
    }
    return;
  }

  /* Static desktop (>2s without new video anchor): degrade to jitter-level loop */
  if (s->jitter_count > AF_AUD_JITTER_MAX_SLOTS) {
    aud_jitter_drop_to(s, AF_AUD_PREBUF_FRAMES);
    aud_begin_xfade(s);
    s->ratio = 1.0;
  } else if (s->jitter_count > AF_AUD_PREBUF_FRAMES + 1u) {
    s->ratio = 1.01;
  } else {
    s->ratio = 1.0;
  }
}

static void aud_emit_sample(af_aud_sync_t *s, int16_t *dst, int16_t l, int16_t r)
{
  if (s->xfade_pos < s->xfade_len) {
    int32_t a = (int32_t)s->xfade_pos;
    int32_t inv = (int32_t)(s->xfade_len - s->xfade_pos);
    int32_t den = (int32_t)s->xfade_len;
    l = aud_clamp_i16(((int32_t)s->xfade_from[0] * inv + (int32_t)l * a) / den);
    r = aud_clamp_i16(((int32_t)s->xfade_from[1] * inv + (int32_t)r * a) / den);
    s->xfade_pos += 1u;
  }
  dst[0] = l;
  dst[1] = r;
  s->last_out[0] = l;
  s->last_out[1] = r;
}

static void aud_sample_cur(const af_aud_sync_t *s, int16_t *out_l, int16_t *out_r)
{
  uint32_t idx = (uint32_t)s->src_pos;
  if (idx >= AF_AUD_FRAME_SAMPLES) {
    idx = AF_AUD_FRAME_SAMPLES - 1u;
  }
  double frac = s->src_pos - (double)idx;
  if (frac < 1e-6) {
    *out_l = s->cur_pcm[idx * 2u];
    *out_r = s->cur_pcm[idx * 2u + 1u];
    return;
  }
  double inv = 1.0 - frac;
  double fl = (double)s->cur_pcm[idx * 2u] * inv + (double)s->cur_pcm[(idx + 1u) * 2u] * frac;
  double fr = (double)s->cur_pcm[idx * 2u + 1u] * inv + (double)s->cur_pcm[(idx + 1u) * 2u + 1u] * frac;
  *out_l = aud_clamp_i16((int32_t)lrint(fl));
  *out_r = aud_clamp_i16((int32_t)lrint(fr));
}

af_aud_sync_t *af_aud_sync_create(void)
{
  af_aud_sync_t *s = (af_aud_sync_t *)calloc(1u, sizeof(af_aud_sync_t));
  if (s == NULL) {
    return NULL;
  }
  int err = OPUS_OK;
  s->dec = opus_decoder_create((opus_int32)AF_AUD_SAMPLE_RATE, (int)AF_AUD_CHANNELS, &err);
  if (s->dec == NULL || err != OPUS_OK) {
    free(s);
    return NULL;
  }
  atomic_init(&s->spsc_head, 0u);
  atomic_init(&s->spsc_tail, 0u);
  atomic_init(&s->reset_gen, 0u);
  atomic_init(&s->vanchor.seq, 0u);
  atomic_init(&s->vanchor.host_us, 0ULL);
  atomic_init(&s->vanchor.local_us, 0ULL);
  atomic_init(&s->output_latency_us, 0ULL);
  atomic_init(&s->win_ok, 0u);
  atomic_init(&s->win_lost, 0u);
  atomic_init(&s->spsc_drops, 0ULL);
  s->ratio = 1.0;
  s->src_pos = 0.0;
  s->priming = true;
  return s;
}

void af_aud_sync_destroy(af_aud_sync_t *sync)
{
  if (sync == NULL) {
    return;
  }
  if (sync->dec != NULL) {
    opus_decoder_destroy(sync->dec);
    sync->dec = NULL;
  }
  free(sync);
}

void af_aud_sync_reset(af_aud_sync_t *sync)
{
  if (sync == NULL) {
    return;
  }
  atomic_fetch_add_explicit(&sync->reset_gen, 1u, memory_order_release);
}

bool af_aud_sync_push_packet(af_aud_sync_t *sync,
                             const af_dp_aud_data_hdr_t *hdr,
                             const uint8_t *opus_payload,
                             size_t payload_len)
{
  if (sync == NULL || hdr == NULL || payload_len > AF_DP_AUD_PAYLOAD_MAX) {
    return false;
  }
  if (payload_len > 0u && opus_payload == NULL) {
    return false;
  }
  uint32_t tail = atomic_load_explicit(&sync->spsc_tail, memory_order_relaxed);
  uint32_t head = atomic_load_explicit(&sync->spsc_head, memory_order_acquire);
  if ((tail - head) >= AF_AUD_SPSC_CAP) {
    atomic_fetch_add_explicit(&sync->spsc_drops, 1ULL, memory_order_relaxed);
    return false;
  }
  af_aud_pkt_slot_t *slot = &sync->spsc[tail & AF_AUD_SPSC_MASK];
  slot->occupied = true;
  slot->flags = hdr->flags;
  slot->channels = hdr->channels;
  slot->sample_count = hdr->sample_count;
  slot->payload_len = (uint16_t)payload_len;
  slot->seq = hdr->seq;
  slot->gen = atomic_load_explicit(&sync->reset_gen, memory_order_acquire);
  slot->capture_us = hdr->capture_us;
  if (payload_len > 0u) {
    memcpy(slot->payload, opus_payload, payload_len);
  }
  atomic_store_explicit(&sync->spsc_tail, tail + 1u, memory_order_release);
  return true;
}

void af_aud_sync_set_video_anchor(af_aud_sync_t *sync,
                                  uint64_t host_capture_us,
                                  uint64_t local_us)
{
  if (sync == NULL || host_capture_us == 0ULL || local_us == 0ULL) {
    return;
  }
  uint32_t v = atomic_load_explicit(&sync->vanchor.seq, memory_order_relaxed);
  atomic_store_explicit(&sync->vanchor.seq, v + 1u, memory_order_relaxed);
  atomic_thread_fence(memory_order_release);
  atomic_store_explicit(&sync->vanchor.host_us, host_capture_us, memory_order_relaxed);
  atomic_store_explicit(&sync->vanchor.local_us, local_us, memory_order_relaxed);
  atomic_store_explicit(&sync->vanchor.seq, v + 2u, memory_order_release);
}

void af_aud_sync_set_output_latency_us(af_aud_sync_t *sync, uint64_t latency_us)
{
  if (sync == NULL) {
    return;
  }
  atomic_store_explicit(&sync->output_latency_us, latency_us, memory_order_relaxed);
}

uint32_t af_aud_sync_pull_pcm(af_aud_sync_t *sync,
                              int16_t *out_interleaved_pcm,
                              uint32_t frame_count,
                              uint64_t now_local_us)
{
  if (sync == NULL || out_interleaved_pcm == NULL || frame_count == 0u) {
    return 0u;
  }
  aud_apply_pending_reset(sync);
  aud_drain_spsc(sync);
  uint32_t active_frames = 0u;
  for (uint32_t i = 0u; i < frame_count; i++) {
    if (sync->insert_silence_frames > 0u) {
      sync->insert_silence_frames -= 1u;
      aud_emit_sample(sync, out_interleaved_pcm + i * 2u, 0, 0);
      continue;
    }
    if (!sync->cur_valid || sync->src_pos >= (double)AF_AUD_FRAME_SAMPLES) {
      if (sync->cur_valid) {
        sync->src_pos -= (double)AF_AUD_FRAME_SAMPLES;
      } else {
        sync->src_pos = 0.0;
      }
      if (!aud_load_next_cur_frame(sync)) {
        uint32_t rem = frame_count - i;
        memset(out_interleaved_pcm + i * 2u, 0, (size_t)rem * 2u * sizeof(int16_t));
        sync->last_out[0] = 0;
        sync->last_out[1] = 0;
        break;
      }
      uint64_t sample_now = now_local_us + ((uint64_t)i * 1000000ULL) / AF_AUD_SAMPLE_RATE;
      aud_update_sync_ratio(sync, sample_now);
      if (sync->insert_silence_frames > 0u) {
        sync->insert_silence_frames -= 1u;
        aud_emit_sample(sync, out_interleaved_pcm + i * 2u, 0, 0);
        continue;
      }
    }
    int16_t l = 0;
    int16_t r = 0;
    aud_sample_cur(sync, &l, &r);
    aud_emit_sample(sync, out_interleaved_pcm + i * 2u, l, r);
    sync->src_pos += sync->ratio;
    active_frames += 1u;
  }
  return active_frames;
}

uint32_t af_aud_sync_take_loss_permille(af_aud_sync_t *sync)
{
  if (sync == NULL) {
    return 0u;
  }
  uint32_t ok = atomic_exchange_explicit(&sync->win_ok, 0u, memory_order_relaxed);
  uint32_t lost = atomic_exchange_explicit(&sync->win_lost, 0u, memory_order_relaxed);
  uint32_t tot = ok + lost;
  if (tot == 0u) {
    return 0u;
  }
  uint32_t pm = (uint32_t)(((uint64_t)lost * 1000ULL) / (uint64_t)tot);
  return (pm > 1000u) ? 1000u : pm;
}

void af_aud_sync_get_stats(const af_aud_sync_t *sync, af_aud_sync_stats_t *out_stats)
{
  if (sync == NULL || out_stats == NULL) {
    return;
  }
  if (atomic_load_explicit(&sync->reset_gen, memory_order_acquire) != sync->seen_reset_gen) {
    memset(out_stats, 0, sizeof(*out_stats));
    out_stats->last_ratio = 1.0;
    return;
  }
  out_stats->frames_ok = sync->frames_ok;
  out_stats->frames_fec = sync->frames_fec;
  out_stats->frames_plc = sync->frames_plc;
  out_stats->frames_silence = sync->frames_silence;
  out_stats->frames_dropped = sync->frames_dropped +
                              atomic_load_explicit(&sync->spsc_drops, memory_order_relaxed);
  out_stats->discontinuity_fades = sync->discontinuity_fades;
  out_stats->jitter_depth = sync->jitter_count;
  out_stats->ewma_offset_us = sync->ewma_off_us;
  out_stats->last_drift_us = sync->last_drift_us;
  out_stats->last_ratio = sync->ratio;
}

@interface AFStreamAudioSync () {
  af_aud_sync_t *_rawSync;
}
@end

@implementation AFStreamAudioSync

- (instancetype)init {
  self = [super init];
  if (self != nil) {
    _rawSync = af_aud_sync_create();
  }
  return self;
}

- (void)dealloc {
  if (_rawSync != NULL) {
    af_aud_sync_destroy(_rawSync);
    _rawSync = NULL;
  }
}

- (nullable af_aud_sync_t *)rawSync {
  return _rawSync;
}

- (void)reset {
  af_aud_sync_reset(_rawSync);
}

- (BOOL)pushPacketWithHeader:(af_dp_aud_data_hdr_t)hdr
                     payload:(nullable const uint8_t *)payload
               payloadLength:(NSUInteger)payloadLength {
  return af_aud_sync_push_packet(_rawSync, &hdr, payload, (size_t)payloadLength) ? YES : NO;
}

- (void)setVideoAnchorHostUs:(uint64_t)hostCaptureUs localUs:(uint64_t)localUs {
  af_aud_sync_set_video_anchor(_rawSync, hostCaptureUs, localUs);
}

- (void)setOutputLatencyUs:(uint64_t)latencyUs {
  af_aud_sync_set_output_latency_us(_rawSync, latencyUs);
}

- (uint32_t)pullPcm:(int16_t *)outInterleavedPcm
         frameCount:(uint32_t)frameCount
         nowLocalUs:(uint64_t)nowLocalUs {
  return af_aud_sync_pull_pcm(_rawSync, outInterleavedPcm, frameCount, nowLocalUs);
}

- (uint32_t)takeLossPermille {
  return af_aud_sync_take_loss_permille(_rawSync);
}

- (af_aud_sync_stats_t)statsSnapshot {
  af_aud_sync_stats_t st;
  memset(&st, 0, sizeof(st));
  af_aud_sync_get_stats(_rawSync, &st);
  return st;
}

@end
