/*
 * Host unit tests for mb_core: the 6522 VIA model and the AY register protocol as the Apple II
 * drives them through mb_core_bus_read() / mb_core_bus_write(), and the per-phi0 tick.
 *
 * Build and run: make -C tests/host
 *
 * CHECK() failures fail the run. KNOWN() reports a documented difference from the 6522
 * datasheet without failing, so the list stays visible.
 *
 * SPDX-License-Identifier: MIT
 */
#include <stdio.h>
#include <string.h>

#include "mb_core.h"

static int checks, failures, known;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; \
    printf("  FAIL %s:%d: ", __func__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#define KNOWN(cond, ...) do { if (!(cond)) { known++; \
    printf("  KNOWN DIFFERENCE %s: ", __func__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- the Apple II side: offsets within $Cn00-$CnFF ---- */
enum { ORB = 0, ORA = 1, DDRB = 2, DDRA = 3, T1CL = 4, T1CH = 5, T1LL = 6, T1LH = 7,
       T2CL = 8, T2CH = 9, SR = 10, ACR = 11, PCR = 12, IFR = 13, IER = 14, ORA_NH = 15 };
#define LEFT 0x00
#define RIGHT 0x80

static uint8_t rd(int via, int reg) {
    uint8_t v = mb_core_bus_read(via | reg);
    mb_core_bus_read_post(via | reg);
    return v;
}
static void wr(int via, int reg, uint8_t v) { mb_core_bus_write(via | reg, v); }
static bool tick(void) { return mb_core_tick_phi0(); }
static void ticks(int n) { while (n--) tick(); }

/* AY access the way Mockingboard software does it: ORB control codes 7 latch, 6 write, 5 read,
 * 4 inactive, 0 reset; register number and data through ORA. */
static void ay_write(int via, int reg, uint8_t val) {
    wr(via, DDRA, 0xFF); wr(via, DDRB, 0xFF);
    wr(via, ORA, reg); wr(via, ORB, 7); wr(via, ORB, 4);
    wr(via, ORA, val); wr(via, ORB, 6); wr(via, ORB, 4);
}
static uint8_t ay_read(int via, int reg) {
    wr(via, DDRA, 0xFF);
    wr(via, ORA, reg); wr(via, ORB, 7); wr(via, ORB, 4);
    wr(via, DDRA, 0x00); wr(via, ORB, 5);
    uint8_t v = rd(via, ORA);
    wr(via, ORB, 4); wr(via, DDRA, 0xFF);
    return v;
}

static void fresh(void) { mb_core_init(); }

/* ---- VIA registers ---- */
static void test_reset_state(void) {
    fresh();
    for (int via = 0; via <= 0x80; via += 0x80) {
        CHECK(rd(via, DDRA) == 0x00 && rd(via, DDRB) == 0x00, "DDRs 0 after reset");
        CHECK(rd(via, IER) == 0x80, "IER reads $80 with nothing enabled (got %02X)", rd(via, IER));
        CHECK((rd(via, IFR) & 0x7F) == 0, "IFR clear after reset");
        CHECK(rd(via, ORA) == 0xFF, "port A reads $FF as inputs (AY inactive)");
        CHECK(rd(via, T1LL) == 0xFF && rd(via, T1LH) == 0xFF, "T1 latch $FFFF after reset");
    }
    CHECK(!mb_core_get_irq(), "no IRQ after reset");
}

static void test_ports_and_ddr(void) {
    fresh();
    wr(LEFT, DDRA, 0xF0); wr(LEFT, ORA, 0x5A);
    CHECK(rd(LEFT, ORA) == ((0x5A & 0xF0) | 0x0F), "ORA read mixes outputs and inputs (got %02X)", rd(LEFT, ORA));
    CHECK(rd(LEFT, ORA_NH) == rd(LEFT, ORA), "$F reads port A like $1");
    wr(LEFT, DDRB, 0xFF); wr(LEFT, ORB, 0x04);
    CHECK(rd(LEFT, ORB) == 0x04, "ORB read back");
    CHECK(rd(RIGHT, DDRA) == 0x00, "the right VIA is separate");
}

static void test_registers_read_back(void) {
    fresh();
    for (int v = 0; v < 256; v += 37) {
        wr(LEFT, T1LL, v); wr(LEFT, T1LH, v ^ 0xFF);
        CHECK(rd(LEFT, T1LL) == v && rd(LEFT, T1LH) == (v ^ 0xFF), "T1 latch read back %02X", v);
        wr(RIGHT, ACR, v & 0x1F); wr(RIGHT, PCR, v);
        CHECK(rd(RIGHT, ACR) == (v & 0x1F) && rd(RIGHT, PCR) == v, "ACR/PCR read back %02X", v);
        wr(LEFT, SR, v);
        CHECK(rd(LEFT, SR) == v, "SR read back %02X", v);
    }
}

static void test_ier_ifr(void) {
    fresh();
    wr(LEFT, IER, 0x80 | 0x40);
    CHECK(rd(LEFT, IER) == 0xC0, "IER bit 7 set sets bits (got %02X)", rd(LEFT, IER));
    wr(LEFT, IER, 0x40);
    CHECK(rd(LEFT, IER) == 0x80, "IER bit 7 clear clears bits");
    /* T1 one-shot with IER on: IFR6 then the IRQ line */
    wr(LEFT, IER, 0xC0);
    wr(LEFT, T1CL, 3); wr(LEFT, T1CH, 0);
    bool changed = false;
    for (int i = 0; i < 10; i++) changed |= tick();
    CHECK(rd(LEFT, IFR) == 0xC0, "IFR6 and bit 7 after T1 times out (got %02X)", rd(LEFT, IFR));
    CHECK(mb_core_get_irq() && changed, "IRQ line asserted, and the tick said it changed");
    wr(LEFT, IFR, 0x40);
    CHECK((rd(LEFT, IFR) & 0x40) == 0, "writing 1 to IFR6 clears it");
    mb_core_update_irq();
    CHECK(!mb_core_get_irq(), "IRQ released once the flag is clear");
}

static void test_t1_documented_count(void) {
    /* via6522.c: "after 15 Phi0 ticks, exactly 14 decrements have taken effect, yielding N - 14
     * ($F1 for N=$FF)" */
    fresh();
    wr(LEFT, T1CL, 0xFF); wr(LEFT, T1CH, 0x00);
    ticks(15);
    CHECK(rd(LEFT, T1CL) == 0xF1, "T1 = N - 14 after 15 ticks (got %02X)", rd(LEFT, T1CL));
    fresh();
    wr(LEFT, T2CL, 0xFF); wr(LEFT, T2CH, 0x00);
    ticks(15);
    CHECK(rd(LEFT, T2CL) == 0xF1, "T2 = N - 14 after 15 ticks (got %02X)", rd(LEFT, T2CL));
}

static int ticks_until_ifr(int via, uint8_t bit, int limit) {
    for (int i = 1; i <= limit; i++) {
        tick();
        if (mb_vias[via ? 1 : 0].ifr & bit) return i;
    }
    return -1;
}

static void test_t1_one_shot(void) {
    fresh();
    const int n = 100;
    wr(LEFT, T1CL, n); wr(LEFT, T1CH, 0);
    int t = ticks_until_ifr(LEFT, 0x40, 1000);
    CHECK(t > 0, "one-shot T1 sets IFR6");
    KNOWN(t == n + 2, "T1 one-shot IFR6 after %d ticks; the datasheet says N + 1.5 cycles, so N + 2 = %d here", t, n + 2);
    rd(LEFT, T1CL);                                   /* reading T1C-L clears IFR6 */
    CHECK((rd(LEFT, IFR) & 0x40) == 0, "reading T1C-L clears IFR6");
    ticks(3 * (n + 2));
    CHECK((rd(LEFT, IFR) & 0x40) == 0, "one-shot: no second IFR6 without a new T1C-H write");
}

static void test_t1_free_run(void) {
    fresh();
    const int n = 50;
    wr(LEFT, ACR, 0x40);
    wr(LEFT, T1CL, n); wr(LEFT, T1CH, 0);
    int first = ticks_until_ifr(LEFT, 0x40, 1000);
    CHECK(first > 0, "free-run T1 sets IFR6");
    int periods[4];
    for (int k = 0; k < 4; k++) {
        wr(LEFT, IFR, 0x40);
        periods[k] = ticks_until_ifr(LEFT, 0x40, 1000);
    }
    CHECK(periods[0] > 0 && periods[0] == periods[1] && periods[1] == periods[2] && periods[2] == periods[3],
          "free-run period is steady (%d %d %d %d)", periods[0], periods[1], periods[2], periods[3]);
    KNOWN(periods[0] == n + 2, "T1 free-run period is %d ticks; the 6522 datasheet gives N + 2 = %d", periods[0], n + 2);
}

static void test_t2_one_shot(void) {
    fresh();
    wr(RIGHT, T2CL, 20); wr(RIGHT, T2CH, 0);
    int t = ticks_until_ifr(RIGHT, 0x20, 1000);
    CHECK(t > 0, "T2 sets IFR5");
    rd(RIGHT, T2CL);
    CHECK((rd(RIGHT, IFR) & 0x20) == 0, "reading T2C-L clears IFR5");
    ticks(70000);                                     /* T2 rolls over at $FFFF: no second flag */
    CHECK((rd(RIGHT, IFR) & 0x20) == 0, "T2 one-shot: no second IFR5 on roll-over");
}

static void test_full_range_timers(void) {
    /* A timer started from $FFFF counts the whole range: a 6522 times out after N + 2 = 65537 cycles,
     * not on the next one. */
    fresh();
    wr(LEFT, T2CL, 0xFF); wr(LEFT, T2CH, 0xFF);
    ticks(15);
    CHECK(rd(LEFT, T2CH) == 0xFF && (rd(LEFT, IFR) & 0x20) == 0,
          "T2 from $FFFF: still $FFxx and no IFR5 after 15 ticks (got %02X, IFR %02X)", rd(LEFT, T2CH), rd(LEFT, IFR));
    int t = 15 + ticks_until_ifr(LEFT, 0x20, 70000);
    CHECK(t > 65000, "T2 from $FFFF times out after the full range (IFR5 after %d ticks)", t);
    KNOWN(t == 65537, "T2 from $FFFF times out after %d ticks; N + 2 = 65537", t);
    fresh();
    wr(LEFT, T1CL, 0xFF); wr(LEFT, T1CH, 0xFF);
    t = ticks_until_ifr(LEFT, 0x40, 70000);
    CHECK(t > 65000, "T1 one-shot from $FFFF times out after the full range (IFR6 after %d ticks)", t);
    KNOWN(t == 65537, "T1 one-shot from $FFFF times out after %d ticks; N + 2 = 65537", t);
}

/* ---- the AY protocol ---- */
static const uint8_t mask[14] = { 0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF, 0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F };

static void test_ay_write_read_all(void) {
    fresh();
    for (int via = 0; via <= 0x80; via += 0x80) {
        wr(via, DDRB, 0xFF); wr(via, ORB, 0); wr(via, ORB, 4);
        for (int pass = 0; pass < 8; pass++) {
            for (int r = 0; r < 14; r++) {
                uint8_t v = (uint8_t)(r * 29 + pass * 71 + via);
                ay_write(via, r, v);
                CHECK(ay_read(via, r) == (v & mask[r]), "%s AY reg %d: wrote %02X read %02X",
                      via ? "right" : "left", r, v, ay_read(via, r));
            }
        }
    }
}

static void test_ay_chips_independent(void) {
    fresh();
    ay_write(LEFT, 0, 0x11);
    ay_write(RIGHT, 0, 0x22);
    CHECK(ay_read(LEFT, 0) == 0x11 && ay_read(RIGHT, 0) == 0x22, "each VIA has its own AY");
}

static void test_ay_reset_and_inactive(void) {
    fresh();
    ay_write(LEFT, 8, 0x0F);
    wr(LEFT, ORB, 0); wr(LEFT, ORB, 4);
    CHECK(ay_read(LEFT, 8) == 0, "ORB code 0 resets the AY registers");
    wr(LEFT, DDRA, 0x00); wr(LEFT, ORB, 4);
    CHECK(rd(LEFT, ORA) == 0xFF, "inactive: port A floats high");
}

static void test_ay_writes_queued(void) {
    fresh();
    uint32_t h0 = mb_audio_queues[0].head;
    ay_write(LEFT, 7, 0x3E);
    CHECK(mb_audio_queues[0].head == h0 + 1, "an AY write goes into the left queue");
    CHECK(mb_audio_queues[1].head == 0, "and not the right one");
    for (int i = 0; i < 100000; i++) ay_write(LEFT, 0, i);      /* nothing drains it here */
    CHECK(mb_audio_queues[0].overflow_count > 0, "a full queue counts overflows instead of blocking");
    CHECK(ay_read(LEFT, 0) == (99999 & 0xFF), "registers still track writes when the queue is full");
}

int main(void) {
    test_reset_state();
    test_ports_and_ddr();
    test_registers_read_back();
    test_ier_ifr();
    test_t1_documented_count();
    test_t1_one_shot();
    test_t1_free_run();
    test_t2_one_shot();
    test_full_range_timers();
    test_ay_write_read_all();
    test_ay_chips_independent();
    test_ay_reset_and_inactive();
    test_ay_writes_queued();
    printf("mb_core host tests: %d checks, %d failed, %d known difference(s) from the 6522 datasheet\n",
           checks, failures, known);
    return failures ? 1 : 0;
}
