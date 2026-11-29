; mbstress: Mockingboard (a2picoMb) write/read-back stress through the a2kit receiver.
; Loaded at $6000 and run by the receiver (JSR); returns with RTS.
; Each pass, for each chip: write a pseudo-random value (masked as the AY keeps it) into AY
; registers 0-13, then read all 14 back through the VIA and compare. Also writes the VIA's T1
; latch (low and high) and reads it back. 256 passes per run.
; Results at $6400 (RES): +0/+1 mismatches (16-bit), +2 first chip (0 left, 1 right, $FF none),
; +3 first register (0-13 AY, $10/$11 T1 latch low/high), +4 wrote, +5 read back,
; +6 passes done, +7 $A5 when it finished. The host puts the LFSR seed (non-zero) at SEED first.
; Build: cl65 -t none -C mbtest.cfg -D SLOT=5 -o mbstress.bin mbstress.s

.ifndef SLOT
SLOT = 5
.endif
VIA0 = $C000 + SLOT * $100         ; left AY
VIA1 = VIA0 + $80                   ; right AY
V_ORB = 0
V_ORA = 1
V_DDRB = 2
V_DDRA = 3
V_T1LL = 6
V_T1LH = 7
RES = $6400
SEED = $6410
EXP = $6420                         ; expected values, 16 per chip

.macro ONECHIP base, chip
.scope
        ldy #0
wloop:  jsr rnd
        and mask,y
        sta EXP + chip * 16,y
        tya                         ; latch register Y
        sta base + V_ORA
        lda #$07
        sta base + V_ORB
        lda #$04
        sta base + V_ORB
        lda EXP + chip * 16,y       ; write the value
        sta base + V_ORA
        lda #$06
        sta base + V_ORB
        lda #$04
        sta base + V_ORB
        iny
        cpy #14
        bne wloop
        ldy #0
rloop:  lda #$FF
        sta base + V_DDRA
        tya
        sta base + V_ORA
        lda #$07
        sta base + V_ORB
        lda #$04
        sta base + V_ORB
        lda #$00
        sta base + V_DDRA             ; port A in
        lda #$05
        sta base + V_ORB              ; AY read
        lda base + V_ORA
        tax
        lda #$04
        sta base + V_ORB
        txa
        cmp EXP + chip * 16,y
        beq ok
        ldx #chip
        jsr bad
ok:     iny
        cpy #14
        bne rloop
        lda #$FF
        sta base + V_DDRA
        ; VIA T1 latch: write low and high, read both back
        jsr rnd
        sta EXP + chip * 16 + 14
        sta base + V_T1LL
        jsr rnd
        sta EXP + chip * 16 + 15
        sta base + V_T1LH
        lda base + V_T1LL
        cmp EXP + chip * 16 + 14
        beq ok2
        ldx #chip
        ldy #$10
        jsr bad
ok2:    lda base + V_T1LH
        cmp EXP + chip * 16 + 15
        beq ok3
        ldx #chip
        ldy #$11
        jsr bad
ok3:
.endscope
.endmacro

start:  lda #0
        sta RES
        sta RES + 1
        sta RES + 6
        sta RES + 7
        lda #$FF
        sta RES + 2
        lda SEED
        bne :+
        lda #1
        sta SEED
:       lda #$FF                    ; both VIAs: ports out, AY reset, inactive
        sta VIA0 + V_DDRA
        sta VIA0 + V_DDRB
        sta VIA1 + V_DDRA
        sta VIA1 + V_DDRB
        lda #$00
        sta VIA0 + V_ORB
        sta VIA1 + V_ORB
        lda #$04
        sta VIA0 + V_ORB
        sta VIA1 + V_ORB
pass:   ONECHIP VIA0, 0
        ONECHIP VIA1, 1
        inc RES + 6
        beq done
        jmp pass
done:   lda #$00                    ; leave both chips silent: AY reset, inactive
        sta VIA0 + V_ORB
        sta VIA1 + V_ORB
        lda #$04
        sta VIA0 + V_ORB
        sta VIA1 + V_ORB
        lda #$A5
        sta RES + 7
        clc                         ; carry clear: the receiver's restart loop listens again
        rts                         ; (carry set means "a key was pressed": it goes to the Monitor)

; a mismatch: A = read back, X = chip, Y = register (0-13 AY, $10/$11 T1 latch). Keeps Y.
bad:    pha
        inc RES
        bne b1
        inc RES + 1
b1:     lda RES + 2
        cmp #$FF
        beq b2
        pla                         ; not the first: only counted
        rts
b2:     stx RES + 2
        sty RES + 3
        pla
        sta RES + 5
        tya                         ; expected value's index: chip * 16 + (Y, or 14/15 for the latch)
        cmp #$10
        bcc b3
        sbc #2                      ; (carry set) $10 -> 14, $11 -> 15
b3:     cpx #0
        beq b4
        clc
        adc #16
b4:     tax
        lda EXP,x
        sta RES + 4
        rts

; 8-bit Galois LFSR (taps $1D), never zero
rnd:    lda SEED
        asl a
        bcc :+
        eor #$1D
:       sta SEED
        rts

mask:   .byte $FF, $0F, $FF, $0F, $FF, $0F, $1F, $FF, $1F, $1F, $1F, $FF, $FF, $0F
