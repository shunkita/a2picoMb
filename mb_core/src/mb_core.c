/*
 * Copyright (c) 2026 a2picoMb
 *
 * SPDX-License-Identifier: MIT
 */

#include "mb_core.h"
#include <string.h>

// Diagnostic state for Mockingboard state & IRQ inspection
mb_diag_t mb_diag = {0};

// 2 VIA instances (Single Mockingboard):
// mb_vias[0]: VIA #0 ($Cn00-$Cn0F)
// mb_vias[1]: VIA #1 ($Cn80-$Cn8F)
via6522_t mb_vias[MB_NUM_VIAS];

_Static_assert(sizeof(via6522_t) == 24, "via6522_t size must be 24 bytes");
_Static_assert(offsetof(via6522_t, t1_counter) == 14, "t1_counter offset must be 14");
_Static_assert(offsetof(via6522_t, timer_running) == 17, "timer_running offset must be 17");
_Static_assert(offsetof(via6522_t, t2_counter) == 20, "t2_counter offset must be 20");
_Static_assert(offsetof(via6522_t, t2_armed) == 23, "t2_armed offset must be 23");

// Audio Event Queues (Core 1 -> Core 0): VIA #0 (Left) and VIA #1 (Right)
audio_queue_t mb_audio_queues[MB_NUM_QUEUES];

// SSI-263A speech chip bus interface state ($Cn40-$Cn7F)
ssi263_t mb_ssi263;
uint32_t mb_ssi263_ca1_seen;
uint32_t mb_tick_pending_uf;
bool mb_tick_pending_irq;
static mb_time_us_fn_t mb_time_us;

void mb_core_set_time_source(mb_time_us_fn_t fn) {
    mb_time_us = fn;
}

bool MB_TIME_CRITICAL(mb_core_ssi263_sync_ca1)(void) {
    uint32_t word = __atomic_load_n(&mb_ssi263.ca1_word, __ATOMIC_ACQUIRE);
    uint32_t missed = (word >> 1) - (mb_ssi263_ca1_seen >> 1);
    bool level = (mb_ssi263_ca1_seen & 1) != 0;
    bool ifr_set = false;

    // Transitions strictly alternate, so replay them from the last seen level.
    for (uint32_t i = 0; i < missed; i++) {
        level = !level;
        ifr_set |= via6522_ca1_edge(&mb_vias[1], level);
    }
    mb_ssi263_ca1_seen = word;
#ifdef A2PICO_PHASOR
    if (missed > 0 && mb_phasor_mode == PHASOR_MODE_PHASOR) {
        ifr_set = true;
    }
#endif
    return ifr_set;
}

static uint32_t audio_event_count[MB_NUM_QUEUES] = {0};

#ifdef A2PICO_PHASOR
volatile uint8_t  mb_phasor_mode  = PHASOR_MODE_MOCKINGBOARD;
volatile uint32_t mb_phasor_state = 0;
static uint32_t phasor_gen = 0;
#endif

// AY register address latch state for each VIA (R0-R15)
#ifdef A2PICO_PHASOR
static uint8_t ay_selected_reg[MB_NUM_VIAS][2];
static bool    ay_chip_selected[MB_NUM_VIAS][2];
static bool    ay_latched_valid[MB_NUM_VIAS][2];
#else
static uint8_t ay_selected_reg[MB_NUM_VIAS];
#endif

// AY-3-8913 register bit masks (R0-R15), kept in SRAM on ARM to avoid XIP stalls on Core 1
#if defined(__arm__) || defined(__thumb__)
static const uint8_t __attribute__((section(".time_critical.ay_reg_mask"))) ay_reg_mask[16] = {
#else
static const uint8_t ay_reg_mask[16] = {
#endif
    0xFF, // R0: Channel A Tone Period Fine (8-bit)
    0x0F, // R1: Channel A Tone Period Coarse (4-bit)
    0xFF, // R2: Channel B Tone Period Fine (8-bit)
    0x0F, // R3: Channel B Tone Period Coarse (4-bit)
    0xFF, // R4: Channel C Tone Period Fine (8-bit)
    0x0F, // R5: Channel C Tone Period Coarse (4-bit)
    0x1F, // R6: Noise Period (5-bit)
    0xFF, // R7: Enable / Mixer (8-bit)
    0x1F, // R8: Channel A Amplitude / Mode (5-bit)
    0x1F, // R9: Channel B Amplitude / Mode (5-bit)
    0x1F, // R10: Channel C Amplitude / Mode (5-bit)
    0xFF, // R11: Envelope Period Fine (8-bit)
    0xFF, // R12: Envelope Period Coarse (8-bit)
    0x0F, // R13: Envelope Shape / Cycle (4-bit)
    0x00, // R14: I/O Port A (not connected on AY-3-8913)
    0x00  // R15: I/O Port B (not connected on AY-3-8913)
};

// AY register shadow state for each VIA
#ifdef A2PICO_PHASOR
static uint8_t ay_regs[MB_NUM_VIAS][2][16];

static __always_inline void handle_ay_orb_write(via6522_t *target_via, uint8_t data) {
    int via_idx = (int)(target_via - mb_vias);

    // ORB.b2 == 0: direct /RESET to both AY-3-8913 chips on this VIA
    if ((data & 0x04u) == 0u) {
        for (int ay = 0; ay < 2; ay++) {
            ay_selected_reg[via_idx][ay] = 0;
            ay_latched_valid[via_idx][ay] = (mb_phasor_mode == PHASOR_MODE_MOCKINGBOARD && ay == 0);
            ay_chip_selected[via_idx][ay] = (mb_phasor_mode != PHASOR_MODE_PHASOR && ay == 0);
            for (int r = 0; r < 16; r++) {
                ay_regs[via_idx][ay][r] = 0;
            }
            audio_queue_push_reset(&mb_audio_queues[via_idx * 2 + ay]);
        }
        target_via->in_a = 0xFF;
        return;
    }

    // Active-low chip selects in ORB[4:3]: b4 = /CS1 (kAY1=2), b3 = /CS2 (kAY2=1)
    uint8_t mode = mb_phasor_mode;
    uint8_t ay_cs = (mode == PHASOR_MODE_PHASOR || mode == PHASOR_MODE_ECHOPLUS)
                        ? (uint8_t)((~(data >> 3)) & 0x03u)
                        : 0x02u;
    uint8_t ctrl = data & 0x07u;

    if (ctrl == 0x07u) { // LATCH
        if (target_via->ora <= 0x0Fu) {
            uint8_t reg = target_via->ora & 0x0Fu;
            if (ay_cs & 0x02u) { // AY1
                ay_selected_reg[via_idx][0] = reg;
                ay_chip_selected[via_idx][0] = true;
                ay_latched_valid[via_idx][0] = true;
                if (mode == PHASOR_MODE_PHASOR) {
                    ay_chip_selected[via_idx][1] = false;
                }
            }
            if (ay_cs & 0x01u) { // AY2 (evaluated after AY1 so AY2 latch selects both)
                ay_selected_reg[via_idx][1] = reg;
                ay_chip_selected[via_idx][1] = true;
                ay_latched_valid[via_idx][1] = true;
                if (mode == PHASOR_MODE_PHASOR) {
                    ay_chip_selected[via_idx][0] = true;
                    ay_selected_reg[via_idx][0] = reg;
                    ay_latched_valid[via_idx][0] = true;
                }
            }
        }
    } else if (ctrl == 0x06u) { // WRITE
        uint8_t mask = ay_cs;
        if (mode == PHASOR_MODE_PHASOR && (ay_cs & 0x02u) && ay_chip_selected[via_idx][1]) {
            mask |= 0x01u;
        }
        for (int ay = 0; ay < 2; ay++) {
            if ((mask & (2u >> ay)) && ay_chip_selected[via_idx][ay] && ay_latched_valid[via_idx][ay]) {
                uint8_t reg = ay_selected_reg[via_idx][ay];
                ay_regs[via_idx][ay][reg] = target_via->ora & ay_reg_mask[reg];
                audio_queue_push(&mb_audio_queues[via_idx * 2 + ay], reg, target_via->ora);
            }
        }
    } else if (ctrl == 0x05u) { // READ
        uint8_t mask = ay_cs;
        if (mode == PHASOR_MODE_PHASOR && (ay_cs & 0x02u) && ay_chip_selected[via_idx][1]) {
            mask |= 0x01u;
        }
        uint8_t val = 0;
        bool driven = false;
        for (int ay = 0; ay < 2; ay++) {
            if ((mask & (2u >> ay)) && ay_chip_selected[via_idx][ay] && ay_latched_valid[via_idx][ay]) {
                val |= ay_regs[via_idx][ay][ay_selected_reg[via_idx][ay]];
                driven = true;
            }
        }
        target_via->in_a = driven ? val : 0xFF;
    } else if (ctrl == 0x04u) { // INACTIVE
        target_via->in_a = 0xFF;
    }
}
#else
// AY register shadow state for each VIA (2 VIAs x 16 registers)
static uint8_t ay_regs[MB_NUM_VIAS][16];

static __always_inline void handle_ay_orb_write(via6522_t *target_via, uint8_t data) {
    uint8_t ctrl = data & 0x07;
    int via_idx = target_via - mb_vias;

    if (ctrl == 0x07) { // LATCH
        ay_selected_reg[via_idx] = target_via->ora & 0x0F;
    } else if (ctrl == 0x06) { // WRITE
        uint8_t reg = ay_selected_reg[via_idx];
        ay_regs[via_idx][reg] = target_via->ora & ay_reg_mask[reg];
        audio_queue_push(&mb_audio_queues[via_idx], reg, target_via->ora);
    } else if (ctrl == 0x05) { // READ
        uint8_t reg = ay_selected_reg[via_idx];
        target_via->in_a = ay_regs[via_idx][reg];
    } else if (ctrl == 0x04) { // INACTIVE
        target_via->in_a = 0xFF;
    } else if (ctrl == 0x00) { // RESET
        for (int r = 0; r < 16; r++) {
            ay_regs[via_idx][r] = 0;
        }
        target_via->in_a = 0xFF;
        audio_queue_push_reset(&mb_audio_queues[via_idx]);
    }
}
#endif

void mb_core_init(void) {
    mb_tick_pending_uf = 0;
    mb_tick_pending_irq = false;
#ifdef A2PICO_PHASOR
    mb_phasor_mode = PHASOR_MODE_MOCKINGBOARD;
    phasor_gen = 0;
    __atomic_store_n(&mb_phasor_state, 0u, __ATOMIC_RELEASE);
#endif
    for (int i = 0; i < MB_NUM_VIAS; i++) {
        via6522_init(&mb_vias[i]);
#ifdef A2PICO_PHASOR
        for (int ay = 0; ay < 2; ay++) {
            ay_selected_reg[i][ay] = 0;
            ay_chip_selected[i][ay] = (ay == 0);
            ay_latched_valid[i][ay] = (ay == 0);
            for (int r = 0; r < 16; r++) {
                ay_regs[i][ay][r] = 0;
            }
        }
#else
        ay_selected_reg[i] = 0;
        for (int r = 0; r < 16; r++) {
            ay_regs[i][r] = 0;
        }
#endif
    }
    for (int i = 0; i < MB_NUM_QUEUES; i++) {
        audio_queue_init(&mb_audio_queues[i]);
    }
    ssi263_init(&mb_ssi263);
    mb_ssi263_ca1_seen = mb_ssi263.ca1_word;
}

void MB_TIME_CRITICAL(mb_core_reset)(void) {
    mb_tick_pending_uf = 0;
    mb_tick_pending_irq = false;
    mb_diag.irq_line_asserted = false;
#ifdef A2PICO_PHASOR
    mb_phasor_mode = PHASOR_MODE_MOCKINGBOARD;
    phasor_gen++;
    __atomic_store_n(&mb_phasor_state, (phasor_gen << 3) | PHASOR_MODE_MOCKINGBOARD, __ATOMIC_RELEASE);
    MB_SEV();
#endif
    for (int i = 0; i < MB_NUM_VIAS; i++) {
        via6522_reset(&mb_vias[i]);
#ifdef A2PICO_PHASOR
        for (int ay = 0; ay < 2; ay++) {
            ay_selected_reg[i][ay] = 0;
            ay_chip_selected[i][ay] = (ay == 0);
            ay_latched_valid[i][ay] = (ay == 0);
            for (int r = 0; r < 16; r++) {
                ay_regs[i][ay][r] = 0;
            }
            audio_queue_push_reset(&mb_audio_queues[i * 2 + ay]);
        }
#else
        ay_selected_reg[i] = 0;
        for (int r = 0; r < 16; r++) {
            ay_regs[i][r] = 0;
        }
        audio_queue_push_reset(&mb_audio_queues[i]);
#endif
    }
    ssi263_reset(&mb_ssi263);
}

#ifdef A2PICO_PHASOR
void MB_TIME_CRITICAL(mb_core_phasor_devsel)(uint8_t offset) {
    uint8_t bits = mb_phasor_mode;
    if (offset & 0x08u) {
        bits = 0u;
    }
    bits |= (offset & 0x07u);

    if (bits != mb_phasor_mode) {
        mb_phasor_mode = bits;
        if (bits == PHASOR_MODE_MOCKINGBOARD) {
            ay_chip_selected[0][0] = true;
            ay_chip_selected[1][0] = true;
        }
        phasor_gen++;
        __atomic_store_n(&mb_phasor_state, (phasor_gen << 3) | (bits & 0x07u), __ATOMIC_RELEASE);
        MB_SEV();
    }
}

void MB_TIME_CRITICAL(mb_core_bus_write_via)(int via_idx, uint8_t reg, uint8_t data) {
    via6522_t *target_via = &mb_vias[via_idx];
    reg &= 0x0F;

    if (reg == REG_T1CH && (target_via->ifr & 0x40)) {
        mb_diag.t1_clear_write_t1ch[via_idx]++;
    } else if (reg == REG_T1LH && (target_via->ifr & 0x40)) {
        mb_diag.t1_clear_write_t1lh[via_idx]++;
    } else if (reg == REG_IFR && (data & 0x40) && (target_via->ifr & 0x40)) {
        mb_diag.t1_clear_write_ifr[via_idx]++;
    }

    via6522_write(target_via, reg, data);

    if (reg == REG_ORB) {
        handle_ay_orb_write(target_via, data);
    }
}

void MB_TIME_CRITICAL(mb_core_bus_write)(uint8_t offset, uint8_t data) {
    mb_core_bus_write_via((offset >> 7) & 1, offset & 0x0F, data);
}
#else
void MB_TIME_CRITICAL(mb_core_bus_write)(uint8_t offset, uint8_t data) {
    int via_idx = (offset >> 7) & 1;
    via6522_t *target_via = &mb_vias[via_idx];
    uint8_t reg = offset & 0x0F;

    if (reg == REG_T1CH && (target_via->ifr & 0x40)) {
        mb_diag.t1_clear_write_t1ch[via_idx]++;
    } else if (reg == REG_T1LH && (target_via->ifr & 0x40)) {
        mb_diag.t1_clear_write_t1lh[via_idx]++;
    } else if (reg == REG_IFR && (data & 0x40) && (target_via->ifr & 0x40)) {
        mb_diag.t1_clear_write_ifr[via_idx]++;
    }

    via6522_write(target_via, reg, data);

    if (reg == REG_ORB) {
        handle_ay_orb_write(target_via, data);
    }
}
#endif

void MB_TIME_CRITICAL(mb_core_handle_t1_underflow)(int via_idx, bool *irq_updated) {
    via6522_t *via = &mb_vias[via_idx];
    mb_diag.t1_underflow_count[via_idx]++;

    if (via->acr & 0x40) {
        via->ifr |= 0x40;
        *irq_updated = true;
    } else {
        if (!via->t1_underflowed) {
            via->ifr |= 0x40;
            via->t1_underflowed = true;
            *irq_updated = true;
        }
    }
    via->t1_counter = via->t1_latch;
}

void MB_TIME_CRITICAL(mb_core_handle_t2_underflow)(int via_idx, bool *irq_updated) {
    via6522_t *via = &mb_vias[via_idx];
    if (via->t2_armed) {
        via->ifr |= 0x20;
        via->t2_armed = 0;
        *irq_updated = true;
    }
}

// Core 0 audio and task

void mb_core_audio_init(void) {
    ay_audio_init();
}

void mb_core_task(void) {
    if (mb_time_us) {
        uint64_t now_us = mb_time_us();
        ssi263_process_events(&mb_ssi263, now_us);
        ssi263_tick(&mb_ssi263, now_us);
    }

    for (int q = 0; q < MB_NUM_QUEUES; q++) {
        audio_queue_t *queue = &mb_audio_queues[q];
        uint32_t used = queue->head - queue->tail;
        if (used > queue->high_water_mark) {
            queue->high_water_mark = used;
        }

        ay_event_t ev;
        while (audio_queue_pop(queue, &ev)) {
            audio_event_count[q]++;
            ay_audio_handle_event(q, &ev);
        }
    }
}

void mb_core_produce_pcm(int16_t *pcm_buffer, int num_samples) {
    ay_audio_produce_pcm(pcm_buffer, num_samples);
}

uint32_t mb_core_get_pcm_calls(void) {
    return ay_audio_get_pcm_calls();
}

uint8_t mb_core_get_ay_reg(uint8_t chip_index, uint8_t reg) {
    return ay_audio_get_reg(chip_index, reg);
}

void mb_core_trigger_timing_sample(void) {
    ay_audio_trigger_timing_sample();
}

uint32_t mb_core_get_last_pcm_us(void) {
    return ay_audio_get_last_pcm_us();
}

void mb_core_get_and_reset_pcm_stats(uint32_t *pcm_samples, int16_t *min_val, int16_t *max_val,
                                     uint32_t *silent_samples, uint32_t *max_silent_run) {
    ay_audio_get_and_reset_pcm_stats(pcm_samples, min_val, max_val, silent_samples, max_silent_run);
}

uint32_t mb_core_get_audio_event_count(uint8_t queue_idx) {
    if (queue_idx >= MB_NUM_QUEUES) return 0;
    return audio_event_count[queue_idx];
}

void mb_core_ssi263_inject_reg(uint8_t reg, uint8_t data) {
    uint64_t now_us = mb_time_us ? mb_time_us() : 0;
    ssi263_inject_reg(&mb_ssi263, reg, data, now_us);
}

bool mb_core_ssi263_is_active(void) {
    return mb_ssi263.phoneme_active;
}
