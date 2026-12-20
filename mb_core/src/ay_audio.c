/*
 * Copyright (c) 2026 a2picoMb
 *
 * SPDX-License-Identifier: MIT
 */

#include "mb_core.h"
#include "ayumi.h"
#include <string.h>
#include <pico/stdlib.h>

#define AYUMI_CLOCK_RATE  1022727.0f
#define AYUMI_SAMPLE_RATE 44100
#define AYUMI_IDLE_SETTLE_SAMPLES 1280u

static struct ayumi ayumis[MB_NUM_CHIPS];
static uint8_t ay_regs[MB_NUM_CHIPS][16];
static uint16_t ay_idle_samples[MB_NUM_CHIPS];
static struct dc_filter ay_dc_left;
static struct dc_filter ay_dc_right;
static int ay_dc_index = 0;

static __always_inline float ay_dc_apply(struct dc_filter *dc, int index, float x) {
    dc->sum += -dc->delay[index] + x;
    dc->delay[index] = x;
    return x - dc->sum * (1.0f / (float)DC_FILTER_SIZE);
}

#ifdef A2PICO_PHASOR
static uint32_t ay_last_phasor_state = 0;
static float    ay_current_clock_hz = AYUMI_CLOCK_RATE;
static float    ay_gain = 16384.0f;
#endif

void ay_audio_write_reg(uint8_t chip_index, uint8_t reg, uint8_t value) {
    if (chip_index >= MB_NUM_CHIPS) return;

    struct ayumi *ay = &ayumis[chip_index];
    uint8_t *regs = ay_regs[chip_index];

    reg &= 0x0F;
    regs[reg] = value;

    switch (reg) {
    case 0:
    case 1: { // Tone A Period
        int period = regs[0] | ((regs[1] & 0x0F) << 8);
        ayumi_set_tone(ay, 0, period);
        break;
    }
    case 2:
    case 3: { // Tone B Period
        int period = regs[2] | ((regs[3] & 0x0F) << 8);
        ayumi_set_tone(ay, 1, period);
        break;
    }
    case 4:
    case 5: { // Tone C Period
        int period = regs[4] | ((regs[5] & 0x0F) << 8);
        ayumi_set_tone(ay, 2, period);
        break;
    }
    case 6: { // Noise Period
        ayumi_set_noise(ay, regs[6] & 0x1F);
        break;
    }
    case 7: { // Mixer / Enable
        for (int ch = 0; ch < 3; ch++) {
            int t_off = (regs[7] >> ch) & 1;
            int n_off = (regs[7] >> (ch + 3)) & 1;
            int e_on  = (regs[8 + ch] >> 4) & 1;
            ayumi_set_mixer(ay, ch, t_off, n_off, e_on);
        }
        break;
    }
    case 8:
    case 9:
    case 10: { // Amplitude A, B, C
        int ch = reg - 8;
        int t_off = (regs[7] >> ch) & 1;
        int n_off = (regs[7] >> (ch + 3)) & 1;
        int e_on  = (value >> 4) & 1;
        if ((value & 0x1F) != 0) {
            ay_idle_samples[chip_index] = 0;
        }
        ayumi_set_volume(ay, ch, value & 0x0F);
        ayumi_set_mixer(ay, ch, t_off, n_off, e_on);
        break;
    }
    case 11:
    case 12: { // Envelope Period
        int period = regs[11] | (regs[12] << 8);
        ayumi_set_envelope(ay, period);
        break;
    }
    case 13: { // Envelope Shape
        ayumi_set_envelope_shape(ay, value & 0x0F);
        break;
    }
    default:
        // R14, R15: I/O Ports (no sound effect)
        break;
    }
}

void ay_audio_reset(uint8_t chip_index) {
    if (chip_index >= MB_NUM_CHIPS) return;

    struct ayumi *ay = &ayumis[chip_index];
    uint8_t *regs = ay_regs[chip_index];

    memset(regs, 0, 16);
    ay_idle_samples[chip_index] = AYUMI_IDLE_SETTLE_SAMPLES;
#ifdef A2PICO_PHASOR
    if (chip_index < 2) {
        memset(&ay_dc_left, 0, sizeof(ay_dc_left));
    } else {
        memset(&ay_dc_right, 0, sizeof(ay_dc_right));
    }
    ayumi_configure(ay, 0, ay_current_clock_hz, AYUMI_SAMPLE_RATE);
#else
    if (chip_index == 0) {
        memset(&ay_dc_left, 0, sizeof(ay_dc_left));
    } else {
        memset(&ay_dc_right, 0, sizeof(ay_dc_right));
    }
    ayumi_configure(ay, 0, AYUMI_CLOCK_RATE, AYUMI_SAMPLE_RATE);
#endif
    for (int ch = 0; ch < 3; ch++) {
        // ayumi.c uses mono-optimized processing (pan_left = 1.0f - pan).
        // Set pan = 0.0f so each PSG outputs at unity gain (1.0f) for chip-level L/R routing.
        ayumi_set_pan(ay, ch, 0.0f, 0);
        ayumi_set_mixer(ay, ch, 1, 1, 0); // all off (tone off, noise off, env off)
        ayumi_set_volume(ay, ch, 0);
    }
}

void ay_audio_handle_event(uint8_t chip_index, const ay_event_t *ev) {
    if (!ev || chip_index >= MB_NUM_CHIPS) return;

    if (ev->type == AY_EVENT_REGISTER_WRITE) {
        ay_audio_write_reg(chip_index, ev->reg, ev->value);
    } else if (ev->type == AY_EVENT_RESET) {
        ay_audio_reset(chip_index);
    }
}

void ay_audio_init(void) {
    ay_dc_index = 0;
#ifdef A2PICO_PHASOR
    ay_last_phasor_state = 0;
    ay_current_clock_hz = AYUMI_CLOCK_RATE;
    ay_gain = 16384.0f;
#endif
    // Initialize AYUMI instances (2 for Mockingboard, 4 for Phasor)
    for (int q = 0; q < MB_NUM_CHIPS; q++) {
        ay_audio_reset(q);
    }
    ssi263_set_sample_rate(&mb_ssi263, AYUMI_SAMPLE_RATE);
}

#ifdef A2PICO_PHASOR
static void ay_audio_reconfigure_clock(float clock_hz) {
    for (int q = 0; q < MB_NUM_CHIPS; q++) {
        struct ayumi *ay = &ayumis[q];
        ayumi_configure(ay, 0, clock_hz, AYUMI_SAMPLE_RATE);
        for (int ch = 0; ch < 3; ch++) {
            ayumi_set_pan(ay, ch, 0.0f, 0);
        }
        // Re-apply current register state so active tones survive mode transitions
        for (uint8_t r = 0; r <= 12; r++) {
            ay_audio_write_reg((uint8_t)q, r, ay_regs[q][r]);
        }
    }
}
#endif

static uint32_t ay_pcm_call_count = 0;
static int16_t ay_last_max_amp = 0;

static uint32_t stat_pcm_samples = 0;
static int16_t  stat_min_val = 32767;
static int16_t  stat_max_val = -32768;
static uint32_t stat_silent_samples = 0;
static uint32_t stat_current_silent_run = 0;
static uint32_t stat_max_silent_run = 0;

static uint32_t last_pcm_total_us = 0;
static volatile bool need_timing_sample = true;

void ay_audio_trigger_timing_sample(void) {
    need_timing_sample = true;
}

void MB_TIME_CRITICAL(ay_audio_produce_pcm)(int16_t *pcm_buffer, int num_samples) {
    ay_pcm_call_count++;

    bool do_measure = need_timing_sample;
    uint32_t t_start = 0;
    if (do_measure) {
        t_start = to_us_since_boot(get_absolute_time());
    }

#ifdef A2PICO_PHASOR
    uint32_t state = __atomic_load_n(&mb_phasor_state, __ATOMIC_ACQUIRE);
    if (state != ay_last_phasor_state) {
        ay_last_phasor_state = state;
        uint8_t mode = (uint8_t)(state & 0x07u);
        ay_gain = (mode == PHASOR_MODE_MOCKINGBOARD) ? 16384.0f : 8192.0f;
        float target_clk = (mode == PHASOR_MODE_PHASOR) ? (AYUMI_CLOCK_RATE * 2.0f) : AYUMI_CLOCK_RATE;
        if (target_clk != ay_current_clock_hz) {
            ay_current_clock_hz = target_clk;
            ay_audio_reconfigure_clock(target_clk);
        }
    }

    bool ssi_active = !ssi263_is_silent(&mb_ssi263);
    bool ay_silent_regs[MB_NUM_CHIPS];
    for (int q = 0; q < MB_NUM_CHIPS; q++) {
        ay_silent_regs[q] = (((ay_regs[q][8] | ay_regs[q][9] | ay_regs[q][10]) & 0x1Fu) == 0u);
    }

    for (int i = 0; i < num_samples; i++) {
        float l = 0.0f;
        float r = 0.0f;

        for (int q = 0; q < 2; q++) {
            if (!ay_silent_regs[q] || ay_idle_samples[q] < AYUMI_IDLE_SETTLE_SAMPLES) {
                if (ay_silent_regs[q]) {
                    ay_idle_samples[q]++;
                }
                ayumi_process(&ayumis[q]);
                l += ayumis[q].left * ay_gain;
            }
        }

        for (int q = 2; q < 4; q++) {
            if (!ay_silent_regs[q] || ay_idle_samples[q] < AYUMI_IDLE_SETTLE_SAMPLES) {
                if (ay_silent_regs[q]) {
                    ay_idle_samples[q]++;
                }
                ayumi_process(&ayumis[q]);
                r += ayumis[q].left * ay_gain;
            }
        }
#else
    // Single unified loop: synthesize AY0 (Left) & AY1 (Right) and SSI-263A (Center), clip, and store stereo PCM
    bool ssi_active = !ssi263_is_silent(&mb_ssi263);
    bool ay0_silent_regs = (((ay_regs[0][8] | ay_regs[0][9] | ay_regs[0][10]) & 0x1Fu) == 0u);
    bool ay1_silent_regs = (((ay_regs[1][8] | ay_regs[1][9] | ay_regs[1][10]) & 0x1Fu) == 0u);

    for (int i = 0; i < num_samples; i++) {
        float l = 0.0f;
        float r = 0.0f;

        if (!ay0_silent_regs || ay_idle_samples[0] < AYUMI_IDLE_SETTLE_SAMPLES) {
            if (ay0_silent_regs) {
                ay_idle_samples[0]++;
            }
            ayumi_process(&ayumis[0]);
            l = ayumis[0].left * 16384.0f;
        }

        if (!ay1_silent_regs || ay_idle_samples[1] < AYUMI_IDLE_SETTLE_SAMPLES) {
            if (ay1_silent_regs) {
                ay_idle_samples[1]++;
            }
            ayumi_process(&ayumis[1]);
            r = ayumis[1].left * 16384.0f;
        }
#endif

        l = ay_dc_apply(&ay_dc_left, ay_dc_index, l);
        r = ay_dc_apply(&ay_dc_right, ay_dc_index, r);
        ay_dc_index = (ay_dc_index + 1) & (DC_FILTER_SIZE - 1);

        if (ssi_active) {
            float speech = ssi263_render_sample(&mb_ssi263) * 30000.0f;
            l += speech;
            r += speech;
        }

        if (l > 32767.0f) l = 32767.0f;
        if (l < -32768.0f) l = -32768.0f;
        if (r > 32767.0f) r = 32767.0f;
        if (r < -32768.0f) r = -32768.0f;

        pcm_buffer[i * 2]     = (int16_t)l;
        pcm_buffer[i * 2 + 1] = (int16_t)r;
    }

    if (do_measure) {
        last_pcm_total_us = to_us_since_boot(get_absolute_time()) - t_start;
        need_timing_sample = false;
    }

    stat_pcm_samples += num_samples;
}

uint32_t ay_audio_get_last_pcm_us(void) {
    return last_pcm_total_us;
}

uint32_t ay_audio_get_pcm_calls(void) {
    return ay_pcm_call_count;
}

int16_t ay_audio_get_last_max_amp(void) {
    return ay_last_max_amp;
}

uint8_t ay_audio_get_reg(uint8_t chip_index, uint8_t reg) {
    if (chip_index >= MB_NUM_CHIPS || reg >= 16) return 0;
    return ay_regs[chip_index][reg];
}

void ay_audio_get_and_reset_pcm_stats(uint32_t *pcm_samples, int16_t *min_val, int16_t *max_val,
                                      uint32_t *silent_samples, uint32_t *max_silent_run) {
    if (pcm_samples) *pcm_samples = stat_pcm_samples;
    if (min_val) *min_val = (stat_pcm_samples > 0) ? stat_min_val : 0;
    if (max_val) *max_val = (stat_pcm_samples > 0) ? stat_max_val : 0;
    if (silent_samples) *silent_samples = stat_silent_samples;
    if (max_silent_run) *max_silent_run = stat_max_silent_run;

    stat_pcm_samples = 0;
    stat_min_val = 32767;
    stat_max_val = -32768;
    stat_silent_samples = 0;
    stat_max_silent_run = 0;
}
