/*
 * Copyright (c) Peter Sovietov, http://sovietov.com
 *
 * Source: https://github.com/true-grue/ayumi
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AYUMI_H
#define AYUMI_H

#ifndef MB_TIME_CRITICAL
#if defined(__arm__) || defined(__thumb__)
#define MB_TIME_CRITICAL(name) __attribute__((section(".time_critical." #name))) name
#else
#define MB_TIME_CRITICAL(name) name
#endif
#endif

enum {
  TONE_CHANNELS = 3,
  DC_FILTER_SIZE = 1024
};

struct tone_channel {
  int tone_period;
  int tone_counter;
  int tone;
  int t_off;
  int n_off;
  int e_on;
  int volume;
  float pan_left;
};

struct dc_filter {
  float sum;
  float delay[DC_FILTER_SIZE];
};

struct ayumi {
  struct tone_channel channels[TONE_CHANNELS];
  int noise_period;
  int noise_counter;
  int noise;
  int envelope_counter;
  int envelope_period;
  int envelope_shape;
  int envelope_segment;
  int envelope;
  const float* dac_table;
  float step;
  float x;
  float left;
  float right;
};

int ayumi_configure(struct ayumi* ay, int is_ym, float clock_rate, int sr);
void ayumi_set_pan(struct ayumi* ay, int index, float pan, int is_eqp);
void ayumi_set_tone(struct ayumi* ay, int index, int period);
void ayumi_set_noise(struct ayumi* ay, int period);
void ayumi_set_mixer(struct ayumi* ay, int index, int t_off, int n_off, int e_on);
void ayumi_set_volume(struct ayumi* ay, int index, int volume);
void ayumi_set_envelope(struct ayumi* ay, int period);
void ayumi_set_envelope_shape(struct ayumi* ay, int shape);
void ayumi_process(struct ayumi* ay);
void ayumi_remove_dc(struct ayumi* ay);

#endif
