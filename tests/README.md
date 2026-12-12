# Tests

Four kinds, from quickest to the real thing. The first two run anywhere and in CI
(`.github/workflows/ci.yml`); the last two need the card in an Apple II.

## 1. Host unit tests: `tests/host`

```
make -C tests/host
```

The Core 1 bus model (`mb_core`: the two 6522 VIAs and the AY register protocol) compiled for
the host and driven the way the Apple II drives it, through `mb_core_bus_read()`,
`mb_core_bus_write()` and `mb_core_tick_phi0()`. Covers reset state, ports and DDRs, register
read-back, IER/IFR and the IRQ line, Timer 1 and Timer 2 (one-shot, free-run, the documented
"N - 14 after 15 ticks"), and AY latch/write/read/reset with each register's bit mask, both chips,
and the non-blocking audio queue. Core 0's audio synthesis (`ay_audio.c`) is stubbed out.

`mb_core_tick_phi0()` is ARM assembly; for host builds `mb_core.h` has a C equivalent behind
`#if defined(__arm__)`, so the firmware itself is unchanged.

Failures fail the run. Documented differences from the 6522 datasheet are listed as
`KNOWN DIFFERENCE` without failing: currently that Timer 1's free-run period is N + 1 ticks
(the datasheet gives N + 2).

## 2. Core 1 read latency: `tests/timing/read_latency.py`

```
pip install -r tests/timing/requirements.txt
python3 tests/timing/read_latency.py build/a2picoMb-USB-DEV_<version>.elf
```

The Apple II gives a card about 350 ns from the select edge to drive read data (AGENTS.md: 70
cycles at 200 MHz). On Core 1, `board()` polls the PIO address FIFO and, while it waits, runs the
VIA tick on each phi0 sync IRQ, so a read that arrives just after a tick has started waits for it.

The test loads the **built ELF** into Unicorn (an emulated Cortex-M33), emulates the PIO0 and SIO
registers `board()` uses, runs `board()` to its idle loop, and then, for each timer situation
(nothing due, Timer 2 roll-over, Timer 2 or Timer 1 firing, free-run with IRQ enabled, all four
at once), raises a sync IRQ and drops a read into the address FIFO 0, 1, 2 ... cycles later,
measuring the cycles until the data is pushed to the read state machine.

**Pass/fail:** a timer event must not add more than `--max-extra` (default 8) cycles to the worst
case of an ordinary tick. That holds whatever the cost model's calibration. Cycle counts come
from a simple Cortex-M33 model (loads 2, stores 1, taken branches +1, push/pop 1 + registers,
peripheral reads as loads); they compare builds fairly but are estimates, so the absolute 70-cycle
budget is reported and only fails with `--strict`. `--trace` prints the worst cases instruction by
instruction.

The RP2350's GPIO coprocessor instructions (`mcrr p0, ...`, used by `gpio_set_dir()`), which
Unicorn doesn't have, are replaced by one-cycle `nop.w` at load.

## 3. On a real Apple II: `tests/hardware`

6502 programs, run through an [a2kit](https://github.com/arguingbananas/a2kit) receiver over a
Super Serial Card. `make -C tests/hardware SLOT=n` assembles them (cc65).

- **`mbstress.s` + `stress_run.py`**: 256 passes per run of writing pseudo-random values to AY
  registers 0-13 on both chips and the VIAs' T1 latches, and reading every one back. The runner
  repeats it (by default once a minute), logs every mismatch with chip, register, value written
  and read, optionally compares the ROM every N rounds, and stops (with a grabber screenshot if
  one is attached) if the receiver stops answering.
- **`mbexp.s` + `timer_load_run.py`**: 131,072 reads per run of a register that must read `$FF`,
  under three Timer 1 loads (quiet, free-run every 257 cycles, free-run every 3 cycles),
  interleaved. A read the card misses shows the Apple II's floating bus (`$A0`, `$00`, a screen
  character): this is how the read-deadline misses were first measured.

Code run through the a2kit receiver must return with carry clear (`CLC`, `RTS`); with carry set
the receiver drops to the Monitor.

### What they found on a II+ (28 Nov 2026, firmware 2026-11-28, USB_DEVICE)

- `stress_run.py` overnight: 4,718,592 card writes in 576 rounds, 354 read-back mismatches in 259
  rounds, on both chips and every register. 252 of the 259 first mismatches of a round read back
  floating-bus values (`$A0`, `$00`, `$D4`, a character on screen); 7 read `$FF`.
- Reads of a register that must be `$FF`, 655,360 per condition, with Timer 1 on both VIAs:

  | Timer 1 | Reads that missed |
  |---|---|
  | one-shot, latch `$FFFF` (an underflow every 65,536 cycles) | 0 |
  | free-run, latch `$0100` (every 257 cycles) | 4,290 (1 in 152) |
  | free-run, latch `$0002` (every 3 cycles) | 215,421 (1 in 3) |

- `read_latency.py` on the same build: a timer event adds 24 to 176 cycles to a read's worst case.

## 4. USB-DEV stream open/close: `tests/hardware/usb_reopen.py`

```
pip install -r tests/hardware/requirements.txt
python3 tests/hardware/usb_reopen.py [--cycles 1000]
python3 PATH/tests/hardware/usb_reopen.py --port /dev/ttyS0     (from an a2kit checkout)
```

For the USB-DEV build, with the card's USB connected to a computer. Each cycle opens a capture
stream on the card, records half a second, and closes it: opening selects the streaming
interface (`SET_INTERFACE` alt 1) and closing deselects it (alt 0). That is the sequence that
crashed Core 0 in #13, where a second alt 1 found the isochronous IN packet still armed from the
first. Linux's `snd-usb-audio` does it a few times while it probes the card, so on Linux the card
died as soon as it was plugged in; a host that opens the stream only once never sees it.

Each cycle must open and deliver samples. With `--port`, the Apple II also plays `mbtone.s`
through an a2kit receiver (a steady 440.9 Hz tone on the left AY, 659.1 Hz on the right), and each
cycle must carry both tones on the right channels. Without `--port` the card only needs to be in a
powered slot. The test stops at the first failure; a card that has crashed no longer answers USB
control requests.

It uses PortAudio through `sounddevice`. On Linux, nothing else may hold the card's capture
device while it runs (PipeWire and PulseAudio let go of it when idle, but a loopback or a
recording keeps it open).

On a II+ (A2Pico2Lite W, Linux 7.0, firmware 2026-12-11): 1,000 cycles with `--port` in about
10 minutes, every one with both tones right, and no USB errors in the kernel log.
On firmware from before #14 (the same source at 7e51404) it fails before the first cycle, because
the kernel's probe has already crashed Core 0 by then (`usb_set_interface failed (-110)` in the
kernel log) and PortAudio can't open the card; the Apple II side still works. Put back on
2026-12-11 (BOOTSEL and an Apple II power cycle), the same run passes again.

