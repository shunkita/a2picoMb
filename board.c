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

// The Apple II allows ~350 ns (70 cycles at 200 MHz) from the select edge to read data on the
// bus. The phi0 tick runs between bus accesses: its fast part every cycle, the rest
// (timer underflows, SSI-263 strobe, IRQ line) one small step at a time, and only while no access
// is waiting, so a read never waits for a whole underflow. See tests/timing/read_latency.py.
static __always_inline void tick_steps(void) {
  int irq_level = -1;
  while (mb_core_tick_step(&irq_level)) {
  }
  if (irq_level >= 0) {
    a2pico_irq(irq_level);
  }
}

static __always_inline uint32_t mb_getaddr(void) {
  while (ADDR_FIFO_EMPTY()) {
    if (A2_PIO->irq & 1) {
      pio_interrupt_clear(A2_PIO, 0);

      // Tick 2 VIAs for 1 MHz Phi0 clock tick: the decrements now, the rest step by step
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

static __always_inline uint32_t mb_getdata(void) {
  uint retry = 256;
  while (A2_PIO->fstat & (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_WRITE)) && --retry) {
    tight_loop_contents();
  }
  return A2_PIO->rxf[SM_WRITE];
}

static void __time_critical_func(handler)(bool asserted) {
  if (asserted) {
    a2pico_irq(false);
    mb_core_reset();
  } else {
    reset = true;
  }
}

static void init_sync_sm(PIO pio, uint sm) {
  uint offset = pio_add_program(pio, &sync_program);
  pio_sm_config config = sync_program_get_default_config(offset);
  pio_sm_init(pio, sm, offset, &config);
  pio_sm_set_enabled(pio, sm, false);
  pio_interrupt_clear(pio, 0);
  pio_sm_put(pio, sm, PHI0_CYCLES_PER_TICK - 1);
  pio_sm_set_enabled(pio, sm, true);
}

void __time_critical_func(board)(void) {
  mb_core_init();
  init_sync_sm(A2_PIO, SM_SYNC);

  a2pico_resethandler(&handler);

  while (true) {
    uint32_t pico = mb_getaddr();

    uint32_t addr = pico & 0x0FFF;
    uint32_t io = pico & 0x0F00;   // IOSTRB or IOSEL
    uint32_t strb = pico & 0x0800; // IOSTRB
    uint32_t read = pico & RW_BIT; // R/W

    // IOSEL ($Cn00-$CnFF, where n = slot)
    if (io && !strb) {
      uint8_t offset = addr & 0xFF;

      // Addresses with bits 4-6 (0x70) set are outside the VIA register
      // windows. Handled on this cold side so the VIA hot path below gains
      // no extra instructions.
      if ((offset & 0x70) != 0) {
        // SSI-263A window ($Cn40-$Cn7F): A7:A6 == 01
        if ((offset & 0xC0) == 0x40) {
          if (read) {
            a2pico_putdata(ssi263_bus_read(offset));
          } else {
            tick_steps();
            ssi263_bus_write(offset, (uint8_t)mb_getdata());
          }
          continue;
        }
        // Unmapped ($Cn10-$Cn3F, $Cn90-$CFFE)
        if (!read) {
          // Drain and discard write data to prevent PIO RX FIFO deadlock
          mb_getdata();
        }
        continue;
      }

      // IOSEL Read
      if (read) {
        uint8_t val = mb_core_bus_read(offset);
        a2pico_putdata(val);

        mb_core_bus_read_post(offset);
        tick_steps();
        if (mb_core_update_irq()) {
          a2pico_irq(mb_diag.irq_line_asserted);
        }
      }
      // IOSEL Write
      else {
        tick_steps();
        uint32_t data = mb_getdata();
        mb_core_bus_write(offset, data);
        if (mb_core_update_irq()) {
          a2pico_irq(mb_diag.irq_line_asserted);
        }
      }
    }
    // DEVSEL ($C080-$C0FF) or IOSTRB ($C800-$CFFE) Read
    else if (read) {
      ;
    }
    // DEVSEL or IOSTRB Write
    else {
      mb_getdata();
    }
  }
}
