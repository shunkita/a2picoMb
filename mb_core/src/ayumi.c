/*
 * Copyright (c) Peter Sovietov, http://sovietov.com
 *
 * Source: https://github.com/true-grue/ayumi
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>
#include <math.h>
#include "ayumi.h"

#if defined(__arm__) || defined(__thumb__)
static const float __attribute__((section(".time_critical.ay_dac_table"))) AY_dac_table[] = {
#else
static const float AY_dac_table[] = {
#endif
  0.0f, 0.0f,
  0.00999465934234f, 0.00999465934234f,
  0.0144502937362f, 0.0144502937362f,
  0.0210574502174f, 0.0210574502174f,
  0.0307011520562f, 0.0307011520562f,
  0.0455481803616f, 0.0455481803616f,
  0.0644998855573f, 0.0644998855573f,
  0.107362478065f, 0.107362478065f,
  0.126588845655f, 0.126588845655f,
  0.20498970016f, 0.20498970016f,
  0.292210269322f, 0.292210269322f,
  0.372838941024f, 0.372838941024f,
  0.492530708782f, 0.492530708782f,
  0.635324635691f, 0.635324635691f,
  0.805584802014f, 0.805584802014f,
  1.0f, 1.0f
};

#if defined(__arm__) || defined(__thumb__)
static const float __attribute__((section(".time_critical.ym_dac_table"))) YM_dac_table[] = {
#else
static const float YM_dac_table[] = {
#endif
  0.0f, 0.0f,
  0.00465400167849f, 0.00772106507973f,
  0.0109559777218f, 0.0139620050355f,
  0.0169985503929f, 0.0200198367285f,
  0.024368657969f, 0.029694056611f,
  0.0350652323186f, 0.0403906309606f,
  0.0485389486534f, 0.0583352407111f,
  0.0680552376593f, 0.0777752346075f,
  0.0925154497597f, 0.111085679408f,
  0.129747463188f, 0.148485542077f,
  0.17666895552f, 0.211551079576f,
  0.246387426566f, 0.281101701381f,
  0.333730067903f, 0.400427252613f,
  0.467383840696f, 0.53443198291f,
  0.635172045472f, 0.75800717174f,
  0.879926756695f, 1.0f
};

static void reset_segment(struct ayumi* ay);

static int MB_TIME_CRITICAL(update_tone)(struct ayumi* ay, int index) {
  struct tone_channel* ch = &ay->channels[index];
  ch->tone_counter += 1;
  if (ch->tone_counter >= ch->tone_period) {
    ch->tone_counter = 0;
    ch->tone ^= 1;
  }
  return ch->tone;
}

static int MB_TIME_CRITICAL(update_noise)(struct ayumi* ay) {
  int bit0x3;
  ay->noise_counter += 1;
  if (ay->noise_counter >= (ay->noise_period << 1)) {
    ay->noise_counter = 0;
    bit0x3 = ((ay->noise ^ (ay->noise >> 3)) & 1);
    ay->noise = (ay->noise >> 1) | (bit0x3 << 16);
  }
  return ay->noise & 1;
}

static void slide_up(struct ayumi* ay) {
  ay->envelope += 1;
  if (ay->envelope > 31) {
    ay->envelope_segment ^= 1;
    reset_segment(ay);
  }
}

static void slide_down(struct ayumi* ay) {
  ay->envelope -= 1;
  if (ay->envelope < 0) {
    ay->envelope_segment ^= 1;
    reset_segment(ay);
  }
}

static void hold_top(struct ayumi* ay) {
  (void) ay;
}

static void hold_bottom(struct ayumi* ay) {
  (void) ay;
}

static void (* const Envelopes[][2])(struct ayumi*) = {
  {slide_down, hold_bottom},
  {slide_down, hold_bottom},
  {slide_down, hold_bottom},
  {slide_down, hold_bottom},
  {slide_up, hold_bottom},
  {slide_up, hold_bottom},
  {slide_up, hold_bottom},
  {slide_up, hold_bottom},
  {slide_down, slide_down},
  {slide_down, hold_bottom},
  {slide_down, slide_up},
  {slide_down, hold_top},
  {slide_up, slide_up},
  {slide_up, hold_top},
  {slide_up, slide_down},
  {slide_up, hold_bottom}
};

static void reset_segment(struct ayumi* ay) {
  if (Envelopes[ay->envelope_shape][ay->envelope_segment] == slide_down
    || Envelopes[ay->envelope_shape][ay->envelope_segment] == hold_top) {
    ay->envelope = 31;
    return;
  }
  ay->envelope = 0;
}

static int MB_TIME_CRITICAL(update_envelope)(struct ayumi* ay) {
  ay->envelope_counter += 1;
  if (ay->envelope_counter >= ay->envelope_period) {
    ay->envelope_counter = 0;
    Envelopes[ay->envelope_shape][ay->envelope_segment](ay);
  }
  return ay->envelope;
}

static void MB_TIME_CRITICAL(update_mixer)(struct ayumi* ay) {
  int i;
  int out;
  int noise = update_noise(ay);
  int envelope = update_envelope(ay);
  float sum = 0.0f;
  for (i = 0; i < TONE_CHANNELS; i += 1) {
    out = (update_tone(ay, i) | ay->channels[i].t_off) & (noise | ay->channels[i].n_off);
    out *= ay->channels[i].e_on ? envelope : ay->channels[i].volume * 2 + 1;
    sum += ay->dac_table[out];
  }
  ay->left = sum;
  ay->right = sum;
}

int ayumi_configure(struct ayumi* ay, int is_ym, float clock_rate, int sr) {
  int i;
  memset(ay, 0, sizeof(struct ayumi));
  ay->step = clock_rate / ((float)sr * 8.0f);
  ay->dac_table = is_ym ? YM_dac_table : AY_dac_table;
  ay->noise = 1;
  ayumi_set_envelope(ay, 1);
  for (i = 0; i < TONE_CHANNELS; i += 1) {
    ayumi_set_tone(ay, i, 1);
  }
  return 1;
}

void ayumi_set_pan(struct ayumi* ay, int index, float pan, int is_eqp) {
  if (is_eqp) {
    ay->channels[index].pan_left = sqrtf(1.0f - pan);
  } else {
    ay->channels[index].pan_left = 1.0f - pan;
  }
}

void ayumi_set_tone(struct ayumi* ay, int index, int period) {
  period &= 0xfff;
  ay->channels[index].tone_period = (period == 0) | period;
}

void ayumi_set_noise(struct ayumi* ay, int period) {
  period &= 0x1f;
  ay->noise_period = (period == 0) | period;
}

void ayumi_set_mixer(struct ayumi* ay, int index, int t_off, int n_off, int e_on) {
  ay->channels[index].t_off = t_off & 1;
  ay->channels[index].n_off = n_off & 1;
  ay->channels[index].e_on = e_on;
}

void ayumi_set_volume(struct ayumi* ay, int index, int volume) {
  ay->channels[index].volume = volume & 0xf;
}

void ayumi_set_envelope(struct ayumi* ay, int period) {
  period &= 0xffff;
  ay->envelope_period = (period == 0) | period;
}

void ayumi_set_envelope_shape(struct ayumi* ay, int shape) {
  ay->envelope_shape = shape & 0xf;
  ay->envelope_counter = 0;
  ay->envelope_segment = 0;
  reset_segment(ay);
}

#if defined(__arm__) || defined(__thumb__)
static const float __attribute__((section(".time_critical.ay_inv_ticks"))) ay_inv_ticks[16] = {
#else
static const float ay_inv_ticks[16] = {
#endif
  0.0f,
  1.0f,
  0.5f,
  1.0f / 3.0f,
  0.25f,
  0.2f,
  1.0f / 6.0f,
  1.0f / 7.0f,
  0.125f,
  1.0f / 9.0f,
  0.1f,
  1.0f / 11.0f,
  1.0f / 12.0f,
  1.0f / 13.0f,
  1.0f / 14.0f,
  1.0f / 15.0f
};

void MB_TIME_CRITICAL(ayumi_process)(struct ayumi* ay) {
  // Direct tick accumulation (boxcar averaging over PSG ticks per output sample)
  ay->x += ay->step;
  float acc = 0.0f;
  int ticks = 0;
  while (ay->x >= 1.0f) {
    ay->x -= 1.0f;
    update_mixer(ay);
    acc += ay->left;
    ticks++;
  }
  if (ticks > 0) {
    float inv = (ticks < 16) ? ay_inv_ticks[ticks] : (1.0f / (float)ticks);
    ay->left = acc * inv;
    ay->right = ay->left;
  }
}

void MB_TIME_CRITICAL(ayumi_remove_dc)(struct ayumi* ay) {
  // DC removal is performed post-mix per stereo channel in ay_audio.c
  (void)ay;
}
