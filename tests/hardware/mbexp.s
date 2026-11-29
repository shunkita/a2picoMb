; mbexp: read-only timing experiment for a2picoMb, run through the a2kit receiver.
; Sets both VIAs' DDRB to $FF, sets up Timer 1 on both VIAs as the host asks, then reads DDRB on
; the left and right VIA alternately 65,536 times each. Every value that isn't $FF is a read the
; card didn't answer in time (floating bus) or answered wrong. Then Timer 1 is put back to quiet.
; Parameters (host writes them first): ACRV = ACR value ($00 one-shot, $40 free-run),
; LATL/LATH = Timer 1 latch. Results at RES: +0/+1 bad reads left, +2/+3 bad reads right,
; +4 number of bad values logged (max 16), +7 $A5 when done, +16..+31 the first 16 bad values.
; Build: cl65 -t none -C mbtest.cfg -D SLOT=5 -o mbexp.bin mbexp.s

.ifndef SLOT
SLOT = 5
.endif
VIA0 = $C000 + SLOT * $100
VIA1 = VIA0 + $80
V_DDRB = 2
V_T1CL = 4
V_T1CH = 5
V_T1LL = 6
V_T1LH = 7
V_ACR  = 11
RES  = $6400
ACRV = $6440                         ; (outside RES..RES+31, which start: clears)
LATL = $6441
LATH = $6442

start:  ldx #31
        lda #0
clr:    sta RES,x
        dex
        bpl clr
        lda #$FF
        sta VIA0 + V_DDRB
        sta VIA1 + V_DDRB
        lda ACRV
        sta VIA0 + V_ACR
        sta VIA1 + V_ACR
        lda LATL
        sta VIA0 + V_T1CL           ; T1C-L writes the latch low byte
        sta VIA1 + V_T1CL
        lda LATH
        sta VIA0 + V_T1CH           ; T1C-H: latch high, load the counter, start
        sta VIA1 + V_T1CH
        ldy #0
outer:  ldx #0
inner:  lda VIA0 + V_DDRB
        cmp #$FF
        bne badl
okl:    lda VIA1 + V_DDRB
        cmp #$FF
        bne badr
okr:    dex
        bne inner
        dey
        bne outer
        lda #$00                    ; Timer 1 quiet again: one-shot, latch $FFFF
        sta VIA0 + V_ACR
        sta VIA1 + V_ACR
        lda #$FF
        sta VIA0 + V_T1LL
        sta VIA1 + V_T1LL
        sta VIA0 + V_T1LH
        sta VIA1 + V_T1LH
        lda #$A5
        sta RES + 7
        clc                         ; carry clear: the receiver listens again
        rts

badl:   inc RES
        bne :+
        inc RES + 1
:       jsr logv
        jmp okl
badr:   inc RES + 2
        bne :+
        inc RES + 3
:       jsr logv
        jmp okr

; log A (a bad value) if there's room; keeps X and Y
logv:   pha
        stx RES + 5
        ldx RES + 4
        cpx #16
        bcs :+
        sta RES + 16,x
        inc RES + 4
:       ldx RES + 5
        pla
        rts
