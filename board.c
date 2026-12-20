/*
 * Copyright (c) 2022 Oliver Schmidt (https://a2retro.de/)
 * Copyright (c) 2026 a2picoMb
 *
 * SPDX-License-Identifier: MIT
 */

#include "a2pico2.pio.h"
#include <a2pico.h>
#include <stddef.h>

#include "board.h"
#include "mb_core.h"

#define PHI0_CYCLES_PER_TICK 1

volatile bool reset;

#define ADDR_FIFO_EMPTY() (A2_PIO->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_ADDR)))

// Run pending Phi0 tick steps and update the physical IRQ pin if it changed.
static __always_inline void tick_steps(void) {
    int irq_level = -1;
    while (mb_core_tick_step(&irq_level)) {
    }
    if (irq_level >= 0) {
        a2pico_irq(irq_level);
    }
}

// Re-evaluate the combined IRQ state and drive the Apple II /IRQ line on edges.
static __always_inline void update_irq(void) {
    if (mb_core_update_irq()) {
        a2pico_irq(mb_diag.irq_line_asserted);
    }
}

// Wait for the next Apple II bus cycle while advancing 1 MHz Phi0 timer ticks.
static __always_inline uint32_t mb_getaddr(void) {
    while (ADDR_FIFO_EMPTY()) {
        if (A2_PIO->irq & 1) {
            pio_interrupt_clear(A2_PIO, 0);
            mb_core_tick_phi0_fast();
        } else {
            int irq_level = -1;
            if (mb_core_tick_step(&irq_level) && irq_level >= 0) {
                a2pico_irq(irq_level);
            }
        }
        tight_loop_contents();
    }
    return A2_PIO->rxf[SM_ADDR];
}

static void __time_critical_func(handler)(bool asserted) {
    if (asserted) {
        a2pico_irq(false);
        mb_core_reset();
    } else {
        reset = true;
    }
}

static void board_hw_init(void) {
    mb_core_init();
    a2pico_resethandler(&handler);
    a2pico_synchandler(NULL, PHI0_CYCLES_PER_TICK);
}

// Handle SSI-263A speech chip window ($Cn40-$Cn7F) off the VIA hot path.
static __always_inline void handle_ssi263_access(uint8_t offset, uint32_t read) {
    if (read) {
        a2pico_putdata(ssi263_bus_read(offset));
    } else {
        tick_steps();
        ssi263_bus_write(offset, (uint8_t)a2pico_getdata());
    }
}

// Handle VIA write off the Read hot path.
static __always_inline void handle_via_write(uint8_t offset) {
    tick_steps();
    mb_core_bus_write(offset, (uint8_t)a2pico_getdata());
    update_irq();
}

#ifdef A2PICO_PHASOR
// Handle /DEVSEL ($C0n0-$C0nF) mode switching; return true if the loop must exit.
static __attribute__((noinline)) bool __time_critical_func(handle_devsel_access)(uint32_t addr,
                                                                               uint32_t read,
                                                                               bool expect_phasor) {
    if (!read) {
        // Drain write data to keep the PIO RX FIFO aligned even though data is ignored.
        (void)a2pico_getdata();
    }
    mb_core_phasor_devsel((uint8_t)(addr & 0x0Fu));
    update_irq();
    return (mb_phasor_mode == PHASOR_MODE_PHASOR) != expect_phasor;
}

// Mirror $Cn10-$Cn1F to VIA #0 in Mockingboard mode (required by Phasor slot probes).
static __attribute__((noinline)) void __time_critical_func(handle_via_mirror_access)(uint8_t reg,
                                                                                     uint32_t read) {
    if (read) {
        uint8_t val = mb_core_bus_read_via(0, reg);
        a2pico_putdata(val);
        mb_core_bus_read_post_via(0, reg);
        tick_steps();
        update_irq();
    } else {
        tick_steps();
        mb_core_bus_write_via(0, reg, (uint8_t)a2pico_getdata());
        update_irq();
    }
}

// Read both VIAs simultaneously ($Cn90-$Cn9F in Phasor mode) with bitwise OR.
static __always_inline uint8_t handle_dual_via_read(uint8_t reg) {
    return mb_core_bus_read_via(0, reg) | mb_core_bus_read_via(1, reg);
}

// Native Phasor bus loop (noinline to avoid register pressure on loop_mockingboard).
static void __attribute__((noinline)) __time_critical_func(loop_phasor)(void) {
    while (mb_phasor_mode == PHASOR_MODE_PHASOR) {
        uint32_t pico = mb_getaddr();

        uint32_t addr = pico & 0x0FFF;
        uint32_t io = pico & 0x0F00;   // IOSTRB or IOSEL
        uint32_t read = pico & RW_BIT; // R/W

        if (io && !(pico & 0x0800)) {
            uint8_t offset = addr & 0xFF;
            uint8_t cs = ((offset & 0x80u) >> 6) | ((offset & 0x10u) >> 4);
            uint8_t reg = offset & 0x0Fu;

            if (read) {
                if (cs != 0) {
                    uint8_t val = (cs == 3u)
                                      ? handle_dual_via_read(reg)
                                      : mb_core_bus_read_via((cs & 2u) ? 1 : 0, reg);
                    a2pico_putdata(val);
                    if (cs & 1u) {
                        mb_core_bus_read_post_via(0, reg);
                    }
                    if (cs & 2u) {
                        mb_core_bus_read_post_via(1, reg);
                    }
                    tick_steps();
                    update_irq();
                } else if (!(offset & 0x90u) && (offset & 0x40u)) {
                    a2pico_putdata(ssi263_bus_read(offset));
                }
            } else {
                tick_steps();
                uint8_t data = (uint8_t)a2pico_getdata();
                if (cs & 1u) {
                    mb_core_bus_write_via(0, reg, data);
                }
                if (cs & 2u) {
                    mb_core_bus_write_via(1, reg, data);
                }
                if (offset & 0x40u) {
                    ssi263_bus_write(offset, data);
                }
                update_irq();
            }
        } else if (!io) {
            if (handle_devsel_access(addr, read, true)) {
                break;
            }
        } else if (!read) {
            (void)a2pico_getdata();
        }
    }
}
#else
// Non-Phasor stubs compile away in loop_mockingboard() with zero overhead.
static __always_inline bool handle_devsel_access(uint32_t addr, uint32_t read, bool expect_phasor) {
    (void)addr;
    (void)expect_phasor;
    if (!read) {
        (void)a2pico_getdata();
    }
    return false;
}

static __always_inline void handle_via_mirror_access(uint8_t reg, uint32_t read) {
    (void)reg;
    if (!read) {
        (void)a2pico_getdata();
    }
}
#endif

// Inlined into board() so inspect_critical_path.sh analyzes the Mockingboard Read hot path.
static __always_inline void loop_mockingboard(void) {
    while (true) {
        uint32_t pico = mb_getaddr();

        uint32_t addr = pico & 0x0FFF;
        uint32_t io = pico & 0x0F00;   // IOSTRB or IOSEL
        uint32_t read = pico & RW_BIT; // R/W

        // IOSEL ($Cn00-$CnFF, where n = slot)
        if (io && !(pico & 0x0800)) {
            uint8_t offset = addr & 0xFF;

            // Keep non-VIA windows on this cold branch to protect the VIA Read budget.
            if ((offset & 0x70) != 0) {
                if ((offset & 0xC0) == 0x40) {
                    handle_ssi263_access(offset, read);
                } else if ((offset & 0xF0) == 0x10) {
                    handle_via_mirror_access(offset & 0x0Fu, read);
                } else if (!read) {
                    // Drain unmapped writes ($Cn20-$Cn3F, $Cn90-$CFFE) to prevent FIFO deadlock.
                    (void)a2pico_getdata();
                }
                continue;
            }

            if (read) {
                uint8_t val = mb_core_bus_read(offset);
                a2pico_putdata(val);

                mb_core_bus_read_post(offset);
                tick_steps();
                update_irq();
            } else {
                handle_via_write(offset);
            }
        } else if (!io) {
            if (handle_devsel_access(addr, read, false)) {
                break;
            }
        } else if (!read) {
            (void)a2pico_getdata();
        }
    }
}

void __time_critical_func(board)(void) {
    board_hw_init();

#ifdef A2PICO_PHASOR
    while (true) {
        if (mb_phasor_mode == PHASOR_MODE_PHASOR) {
            loop_phasor();
        } else {
            loop_mockingboard();
        }
    }
#else
    loop_mockingboard();
#endif
}
