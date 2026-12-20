/*
 * Copyright (c) 2026 a2picoMb
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef _MB_CORE_H
#define _MB_CORE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#if defined(__arm__) || defined(__thumb__)
#include <hardware/sync.h>
#else
#define __dmb() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif

#include "via6522.h"
#include "ayumi.h"
#include "ssi263.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MB_NUM_VIAS   2
#ifdef A2PICO_PHASOR
#define MB_NUM_CHIPS  4
#define MB_NUM_QUEUES 4

// Applied Engineering Phasor card modes (b2:b0)
typedef enum {
    PHASOR_MODE_MOCKINGBOARD = 0,
    PHASOR_MODE_PHASOR       = 5,
    PHASOR_MODE_ECHOPLUS     = 7
} phasor_mode_t;
#else
#define MB_NUM_CHIPS  2
#define MB_NUM_QUEUES 2
#endif

#define AUDIO_QUEUE_CAPACITY 256

// Audio event types
typedef enum {
    AY_EVENT_REGISTER_WRITE = 0,
    AY_EVENT_RESET          = 1
} ay_event_type_t;

// Audio event representation
typedef struct {
    uint8_t type;
    uint8_t reg;
    uint8_t value;
} ay_event_t;

// Single-Producer Single-Consumer lock-free ring buffer
typedef struct {
    ay_event_t buffer[AUDIO_QUEUE_CAPACITY];
    volatile uint32_t head;
    volatile uint32_t tail;
    volatile uint32_t overflow_count;
    volatile uint32_t high_water_mark;
} audio_queue_t;

// Diagnostic data structure for Mockingboard state & IRQ inspection
typedef struct {
    volatile uint32_t t1_underflow_count[2];
    volatile uint32_t t1_clear_read_t1cl[2];
    volatile uint32_t t1_clear_write_t1ch[2];
    volatile uint32_t t1_clear_write_t1lh[2];
    volatile uint32_t t1_clear_write_ifr[2];
    volatile uint32_t irq_assert_count;
    volatile uint32_t irq_deassert_count;
    volatile uint8_t  last_ifr[2];
    volatile uint8_t  last_ier[2];
    volatile bool     irq_line_asserted;
} mb_diag_t;

extern mb_diag_t mb_diag;
extern via6522_t mb_vias[MB_NUM_VIAS];
extern audio_queue_t mb_audio_queues[MB_NUM_QUEUES];
extern ssi263_t mb_ssi263;
extern uint32_t mb_ssi263_ca1_seen; // Core 1 only: last ca1_word applied to VIA #1

#ifdef A2PICO_PHASOR
extern volatile uint8_t  mb_phasor_mode;  // Core 1 only: active Phasor mode
extern volatile uint32_t mb_phasor_state; // Core 1 -> Core 0: (gen << 3) | (mode & 0x07)

// Handle /DEVSEL ($C0n0-$C0nF) access to switch Phasor mode
void mb_core_phasor_devsel(uint8_t offset);
#endif

// Core 1: apply pending SSI-263A CA1 transitions to VIA #1. Returns true if IFR changed.
bool mb_core_ssi263_sync_ca1(void);

// Time source for Core 0 timing (monotonic microseconds). Supplied by the platform
// layer so mb_core stays independent of SDK headers.
typedef uint64_t (*mb_time_us_fn_t)(void);
void mb_core_set_time_source(mb_time_us_fn_t fn);

// Core 1 bus and emulation engine

// Initialize Mockingboard core state (VIAs, AY registers, audio event queues)
void mb_core_init(void);

// Reset Mockingboard core state on Apple II bus reset
void mb_core_reset(void);

// Fast inline bus read (Apple II slot I/O read: $Cn00-$CnFF)
// Kept strictly inlined on the critical path to meet the 350ns timing budget.
static __always_inline uint8_t mb_core_bus_read(uint8_t offset) {
    int via_idx = (offset >> 7) & 1;
    uint8_t reg = offset & 0x0F;
    via6522_t *target_via = &mb_vias[via_idx];
    return via6522_read(target_via, reg);
}

// Post-read accounting (executed after a2pico_putdata to keep critical path minimal)
static __always_inline void mb_core_bus_read_post(uint8_t offset) {
    int via_idx = (offset >> 7) & 1;
    uint8_t reg = offset & 0x0F;
    if (reg == REG_T1CL) {
        mb_diag.t1_clear_read_t1cl[via_idx]++;
    }
}

// Bus write (Apple II slot I/O write: $Cn00-$CnFF)
void mb_core_bus_write(uint8_t offset, uint8_t data);

#ifdef A2PICO_PHASOR
// Explicit-VIA bus helpers used by Phasor and Echo+ decoding loops
static __always_inline uint8_t mb_core_bus_read_via(int via_idx, uint8_t reg) {
    return via6522_read(&mb_vias[via_idx], reg);
}

static __always_inline void mb_core_bus_read_post_via(int via_idx, uint8_t reg) {
    if (reg == REG_T1CL) {
        mb_diag.t1_clear_read_t1cl[via_idx]++;
    }
}

void mb_core_bus_write_via(int via_idx, uint8_t reg, uint8_t data);
#endif

// SSI-263A bus access ($Cn40-$Cn7F, registers mirrored every 8 bytes).
// Read returns the cached value; write is non-blocking.
static __always_inline uint8_t ssi263_bus_read(uint8_t offset) {
    return ssi263_read(&mb_ssi263, offset & 0x07);
}

static __always_inline void ssi263_bus_write(uint8_t offset, uint8_t data) {
    ssi263_write(&mb_ssi263, offset & 0x07, data);
}

// Check if IRQ line should currently be asserted
static __always_inline bool mb_core_get_irq(void) {
#ifdef A2PICO_PHASOR
    return via6522_get_irq(&mb_vias[0]) || via6522_get_irq(&mb_vias[1]) ||
           (mb_phasor_mode == PHASOR_MODE_PHASOR && (mb_ssi263_ca1_seen & 1u) == 0u);
#else
    return via6522_get_irq(&mb_vias[0]) || via6522_get_irq(&mb_vias[1]);
#endif
}

// Update IRQ state and return true if IRQ line assertion changed
static __always_inline bool mb_core_update_irq(void) {
    bool assert_irq = mb_core_get_irq();

    mb_diag.last_ifr[0] = mb_vias[0].ifr;
    mb_diag.last_ier[0] = mb_vias[0].ier;
    mb_diag.last_ifr[1] = mb_vias[1].ifr;
    mb_diag.last_ier[1] = mb_vias[1].ier;

    if (assert_irq != mb_diag.irq_line_asserted) {
        if (assert_irq) {
            mb_diag.irq_assert_count++;
        } else {
            mb_diag.irq_deassert_count++;
        }
        mb_diag.irq_line_asserted = assert_irq;
        return true;
    }
    return false;
}

// Underflow handlers for timers (called when carry accumulator signals underflow)
void mb_core_handle_t1_underflow(int via_idx, bool *irq_updated);
void mb_core_handle_t2_underflow(int via_idx, bool *irq_updated);

// Timer underflows noted by mb_core_tick_phi0_fast() and not yet handled (Core 1 only).
// Bit 1: T1 VIA 0, bit 0: T1 VIA 1, bit 3: T2 VIA 0, bit 2: T2 VIA 1.
extern uint32_t mb_tick_pending_uf;
extern bool mb_tick_pending_irq;

// Phi0 tick, fast part (invoked on Core 1 for every phi0 cycle): decrement both VIAs' timers and
// note any underflow in mb_tick_pending_uf. The rest of the work is in mb_core_tick_step(), so a
// bus access that arrives meanwhile never waits for more than one small step.
static __always_inline void mb_core_tick_phi0_fast(void) {
    uint32_t ev1;
    uint32_t ev2;
    uint32_t tmp;
    uint32_t cnt;
    uint32_t mask = TIMER_T1_RUNNING;
    via6522_t *ptr = mb_vias;

#if defined(__arm__) || defined(__thumb__)
    // Timer 1: Branchless Carry Accumulator
    __asm__ volatile(
        "movs   %[ev], #0\n\t"
        // --- VIA 0 ---
        "ldrb   %[tmp], [%[ptr], #17]\n\t"
        "ands   %[tmp], %[mask]\n\t"
        "ldrh   %[cnt], [%[ptr], #14]\n\t"
        "subs   %[cnt], %[cnt], %[tmp]\n\t"
        "strh   %[cnt], [%[ptr], #14]\n\t"
        "adcs   %[ev], %[ev]\n\t"
        // --- VIA 1 ---
        "adds   %[ptr], #24\n\t"
        "ldrb   %[tmp], [%[ptr], #17]\n\t"
        "ands   %[tmp], %[mask]\n\t"
        "ldrh   %[cnt], [%[ptr], #14]\n\t"
        "subs   %[cnt], %[cnt], %[tmp]\n\t"
        "strh   %[cnt], [%[ptr], #14]\n\t"
        "adcs   %[ev], %[ev]\n\t"
        // --- Restore ptr ---
        "subs   %[ptr], #24\n\t"
        : [ev] "=&l"(ev1), [tmp] "=&l"(tmp), [cnt] "=&l"(cnt), [ptr] "+l"(ptr)
        : [mask] "l"(mask)
        : "cc", "memory");

    // Timer 2: Branchless Carry Accumulator
    __asm__ volatile(
        "movs   %[ev], #0\n\t"
        // --- VIA 0 ---
        "ldrh   %[cnt], [%[ptr], #20]\n\t"
        "subs   %[cnt], %[cnt], #1\n\t"
        "strh   %[cnt], [%[ptr], #20]\n\t"
        "adcs   %[ev], %[ev]\n\t"
        // --- VIA 1 ---
        "adds   %[ptr], #24\n\t"
        "ldrh   %[cnt], [%[ptr], #20]\n\t"
        "subs   %[cnt], %[cnt], #1\n\t"
        "strh   %[cnt], [%[ptr], #20]\n\t"
        "adcs   %[ev], %[ev]\n\t"
        // --- Restore ptr ---
        "subs   %[ptr], #24\n\t"
        : [ev] "=&l"(ev2), [cnt] "=&l"(cnt), [ptr] "+l"(ptr)
        :
        : "cc", "memory");
#else
    // Portable equivalent of the ARM code above, for host builds (unit tests): subtract and keep
    // the carry (1 = no borrow), VIA 0 in bit 1 and VIA 1 in bit 0, as ADCS accumulates them.
    (void)tmp; (void)cnt;
    ev1 = 0;
    ev2 = 0;
    for (int i = 0; i < 2; i++) {
        uint32_t d = ptr[i].timer_running & mask;
        uint32_t c1 = ptr[i].t1_counter;
        ptr[i].t1_counter = (uint16_t)(c1 - d);
        ev1 = (ev1 << 1) | (c1 >= d);
        uint32_t c2 = ptr[i].t2_counter;
        ptr[i].t2_counter = (uint16_t)(c2 - 1);
        ev2 = (ev2 << 1) | (c2 >= 1);
    }
#endif

    // carry clear = borrow = underflow, kept in the order the code above accumulates it
    mb_tick_pending_uf |= ~(ev1 | (ev2 << 2)) & 0x0F;
}

// Timer underflow handling, inlined into mb_core_tick_step() (same logic as
// mb_core_handle_t1_underflow / _t2_underflow): no call overhead inside a step.
static __always_inline void mb_core_t1_underflow_inline(int via_idx) {
    via6522_t *via = &mb_vias[via_idx];
    mb_diag.t1_underflow_count[via_idx]++;
    if (via->acr & 0x40) {
        via->ifr |= 0x40;
        mb_tick_pending_irq = true;
    } else if (!via->t1_underflowed) {
        via->ifr |= 0x40;
        via->t1_underflowed = true;
        mb_tick_pending_irq = true;
    }
    via->t1_counter = via->t1_latch;
}

static __always_inline void mb_core_t2_underflow_inline(int via_idx) {
    via6522_t *via = &mb_vias[via_idx];
    if (via->t2_armed) {
        via->ifr |= 0x20;
        via->t2_armed = 0;
        mb_tick_pending_irq = true;
    }
}

// Phi0 tick, slow part: one step of the pending work, in this order: T1 VIA 0, T1 VIA 1,
// T2 VIA 0, T2 VIA 1, the SSI-263A CA1 strobe, then the IRQ line. Returns false when there was
// nothing to do. When the IRQ line state changes, sets *irq_level to the new level (0 or 1);
// the caller drives the pin. *irq_level is left alone otherwise.
static __always_inline bool mb_core_tick_step(int *irq_level) {
    uint32_t uf = mb_tick_pending_uf;
    if (__builtin_expect(uf != 0, 0)) {
        if (uf & 0x02) {
            mb_tick_pending_uf = uf & ~0x02;
            mb_core_t1_underflow_inline(0);
        } else if (uf & 0x01) {
            mb_tick_pending_uf = uf & ~0x01;
            mb_core_t1_underflow_inline(1);
        } else if (uf & 0x08) {
            mb_tick_pending_uf = uf & ~0x08;
            mb_core_t2_underflow_inline(0);
        } else {
            mb_tick_pending_uf = uf & ~0x04;
            mb_core_t2_underflow_inline(1);
        }
        return true;
    }
    // SSI-263A phoneme strobe published by Core 0 (A/!R wired to VIA #1 CA1).
    // IFR is only ever modified here on Core 1, so no read-modify-write race.
    if (__builtin_expect(mb_ssi263.ca1_word != mb_ssi263_ca1_seen, 0)) {
        if (mb_core_ssi263_sync_ca1()) {
            mb_tick_pending_irq = true;
        }
        return true;
    }
    // The IRQ line, recomputed from the current IFR/IER and updated in the same step (so a bus
    // access can't clear a flag in between). The mb_diag.last_ifr/last_ier snapshot is left to
    // the next bus access's mb_core_update_irq(), to keep this step short.
    if (__builtin_expect(mb_tick_pending_irq, 0)) {
        mb_tick_pending_irq = false;
        bool assert_irq = mb_core_get_irq();
        if (assert_irq != mb_diag.irq_line_asserted) {
            if (assert_irq) {
                mb_diag.irq_assert_count++;
            } else {
                mb_diag.irq_deassert_count++;
            }
            mb_diag.irq_line_asserted = assert_irq;
            *irq_level = assert_irq;
        }
        return true;
    }
    return false;
}

// Whole phi0 tick: the fast part, then every pending step.
// Returns true if IRQ line state changed (caller should update physical IRQ pin)
static __always_inline bool mb_core_tick_phi0(void) {
    int irq_level = -1;
    mb_core_tick_phi0_fast();
    while (mb_core_tick_step(&irq_level)) {
    }
    return irq_level >= 0;
}

// Queue operations (internal inline helpers)
static inline void audio_queue_init(audio_queue_t *q) {
    q->head = 0;
    q->tail = 0;
    q->overflow_count = 0;
    q->high_water_mark = 0;
}

static __always_inline bool audio_queue_push(audio_queue_t *q, uint8_t reg, uint8_t value) {
    if ((q->head - q->tail) >= AUDIO_QUEUE_CAPACITY) {
        q->overflow_count++;
        return false;
    }
    q->buffer[q->head & (AUDIO_QUEUE_CAPACITY - 1)].type = AY_EVENT_REGISTER_WRITE;
    q->buffer[q->head & (AUDIO_QUEUE_CAPACITY - 1)].reg = reg;
    q->buffer[q->head & (AUDIO_QUEUE_CAPACITY - 1)].value = value;
    __dmb();
    q->head++;
    MB_SEV();
    return true;
}

static __always_inline bool audio_queue_push_reset(audio_queue_t *q) {
    if ((q->head - q->tail) >= AUDIO_QUEUE_CAPACITY) {
        q->overflow_count++;
        return false;
    }
    q->buffer[q->head & (AUDIO_QUEUE_CAPACITY - 1)].type = AY_EVENT_RESET;
    q->buffer[q->head & (AUDIO_QUEUE_CAPACITY - 1)].reg = 0;
    q->buffer[q->head & (AUDIO_QUEUE_CAPACITY - 1)].value = 0;
    __dmb();
    q->head++;
    MB_SEV();
    return true;
}

static inline bool audio_queue_pop(audio_queue_t *q, ay_event_t *ev) {
    if (q->head == q->tail) {
        return false;
    }
    *ev = q->buffer[q->tail & (AUDIO_QUEUE_CAPACITY - 1)];
    __dmb();
    q->tail++;
    return true;
}

// Internal AY synthesis (ay_audio.c)
void ay_audio_init(void);
void ay_audio_produce_pcm(int16_t *pcm_buffer, int num_samples);
void ay_audio_write_reg(uint8_t chip_index, uint8_t reg, uint8_t value);
void ay_audio_reset(uint8_t chip_index);
void ay_audio_handle_event(uint8_t chip_index, const ay_event_t *ev);
uint32_t ay_audio_get_pcm_calls(void);
int16_t ay_audio_get_last_max_amp(void);
uint8_t ay_audio_get_reg(uint8_t chip_index, uint8_t reg);
void ay_audio_get_and_reset_pcm_stats(uint32_t *pcm_samples, int16_t *min_val, int16_t *max_val,
                                      uint32_t *silent_samples, uint32_t *max_silent_run);
uint32_t ay_audio_get_last_pcm_us(void);
void ay_audio_trigger_timing_sample(void);

// Core 0 audio synthesis and task

// Initialize Core 0 audio synthesis subsystem
void mb_core_audio_init(void);

// Periodic task for Core 0: drains event queues and updates AYUMI state
void mb_core_task(void);

// Produce 16-bit stereo PCM audio samples (44.1 kHz)
void mb_core_produce_pcm(int16_t *pcm_buffer, int num_samples);

// Diagnostic getters
uint32_t mb_core_get_pcm_calls(void);
uint8_t mb_core_get_ay_reg(uint8_t chip_index, uint8_t reg);
void mb_core_trigger_timing_sample(void);
uint32_t mb_core_get_last_pcm_us(void);
void mb_core_get_and_reset_pcm_stats(uint32_t *pcm_samples, int16_t *min_val, int16_t *max_val,
                                     uint32_t *silent_samples, uint32_t *max_silent_run);
uint32_t mb_core_get_audio_event_count(uint8_t queue_idx);

// Core 0 mock injection helpers for standalone SSI-263A speech testing
void mb_core_ssi263_inject_reg(uint8_t reg, uint8_t data);
bool mb_core_ssi263_is_active(void);

#ifdef __cplusplus
}
#endif

#endif // _MB_CORE_H

