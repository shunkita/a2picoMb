/*
 * Host stubs for the Core 0 audio synthesis (ay_audio.c needs the Pico SDK). The unit tests
 * exercise the Core 1 bus model only.
 *
 * SPDX-License-Identifier: MIT
 */
#include "mb_core.h"

void ay_audio_init(void) {}
void ay_audio_produce_pcm(int16_t *pcm_buffer, int num_samples) { (void)pcm_buffer; (void)num_samples; }
void ay_audio_handle_event(uint8_t chip_index, const ay_event_t *ev) { (void)chip_index; (void)ev; }
uint32_t ay_audio_get_pcm_calls(void) { return 0; }
uint8_t ay_audio_get_reg(uint8_t chip_index, uint8_t reg) { (void)chip_index; (void)reg; return 0; }
void ay_audio_get_and_reset_pcm_stats(uint32_t *pcm_samples, int16_t *min_val, int16_t *max_val,
                                      uint32_t *silent_samples, uint32_t *max_silent_run) {
    *pcm_samples = 0; *min_val = 0; *max_val = 0; *silent_samples = 0; *max_silent_run = 0;
}
uint32_t ay_audio_get_last_pcm_us(void) { return 0; }
void ay_audio_trigger_timing_sample(void) {}
