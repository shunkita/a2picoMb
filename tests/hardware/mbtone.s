; mbtone: a steady tone on each AY (a2picoMb), for checking the audio output (usb_reopen.py).
; Loaded at $6000 and run by the a2kit receiver (JSR); returns with CLC/RTS at once, and the
; tones keep sounding until the next run.
;   $6000  tones on: left AY channel A period $91 (440.9 Hz), right AY channel A period $61
;          (659.1 Hz) at 1.023 MHz, volume 15; channels B, C and noise off.
;   $6003  tones off: both AYs' volumes to 0.
; Build: cl65 -t none -C mbtest.cfg -D SLOT=5 -o mbtone.bin mbtone.s

.ifndef SLOT
SLOT = 5
.endif
VIA0 = $C000 + SLOT * $100         ; left AY
VIA1 = VIA0 + $80                   ; right AY
V_ORB = 0
V_ORA = 1
V_DDRB = 2
V_DDRA = 3

.macro AYW base, reg, val           ; latch register reg, then write val
        lda #reg
        sta base + V_ORA
        lda #$07
        sta base + V_ORB
        lda #$04
        sta base + V_ORB
        lda #val
        sta base + V_ORA
        lda #$06
        sta base + V_ORB
        lda #$04
        sta base + V_ORB
.endmacro

.macro SETUP base
        lda #$FF
        sta base + V_DDRA
        sta base + V_DDRB
        lda #$00                    ; AY reset, then inactive
        sta base + V_ORB
        lda #$04
        sta base + V_ORB
.endmacro

        jmp on
        jmp off

on:     SETUP VIA0
        SETUP VIA1
        AYW VIA0, 7, $3E            ; tone A only
        AYW VIA0, 0, $91
        AYW VIA0, 1, $00
        AYW VIA0, 8, 15
        AYW VIA1, 7, $3E
        AYW VIA1, 0, $61
        AYW VIA1, 1, $00
        AYW VIA1, 8, 15
        clc
        rts

off:    AYW VIA0, 8, 0
        AYW VIA1, 8, 0
        clc
        rts
