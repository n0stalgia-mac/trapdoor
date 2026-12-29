| jGNEFilter body. Position-independent 68k.
| The block immediately before this code is TdInj (268 bytes):
| old filter, busy, count, head, tail, then 16 EventRecords.
| Bytes 2..5 of this code are Trapdoor's A5, patched at install.
| Entered with A1 = event and D0 = the GetNextEvent result word.
| The same word sits at 4(A7).
| No toolbox traps: Process Manager calls from inside GetNextEvent
| blow the front application's stack.

        .text
        .globl td_gne_filter
td_gne_filter:
0:
        .byte 0x60,0x06
        .byte 0,0,0,0
        .byte 0,0
        move.l  %a0,-(%sp)
        movem.l %d0-%d2/%a1-%a3,-(%sp)
        lea     0b(%pc),%a0
        suba.l  #268,%a0
        move.l  %a1,%a2
        tst.w   4(%a0)
        bne     bail
        tst.w   6(%a0)
        beq     chain
        tst.w   (%a2)
        bne     chain
        move.w  #1,4(%a0)
        move.l  (%a0),%d1
        beq     after_old
        move.l  %d1,%a3
        move.w  32(%sp),%d0
        move.l  %a2,%a1
        move.w  %d0,-(%sp)
        jsr     (%a3)
        addq.l  #2,%sp
        lea     0b(%pc),%a0
        suba.l  #268,%a0
after_old:
        tst.w   6(%a0)
        beq     clear_busy
        tst.w   (%a2)
        bne     clear_busy
        | Deliver only while another app is inside GetNextEvent.
        | After Trapdoor's WaitNextEvent, that app is the front one.
        | CurrentA5 is absolute 0x904. Our A5 is the long at code+2.
        lea     0b(%pc),%a3
        move.l  2(%a3),%d1
        move.l  0x904.w,%d2
        cmp.l   %d1,%d2
        beq     clear_busy
        move.w  8(%a0),%d1
        move.w  %d1,%d2
        lsl.w   #4,%d2
        lea     12(%a0,%d2.w),%a3
        move.l  (%a3),(%a2)
        move.l  4(%a3),4(%a2)
        move.l  8(%a3),8(%a2)
        move.l  12(%a3),12(%a2)
        addq.w  #1,%d1
        cmp.w   #16,%d1
        bne     head_store
        moveq   #0,%d1
head_store:
        move.w  %d1,8(%a0)
        subq.w  #1,6(%a0)
        move.w  (%a2),%d1
        cmp.w   #1,%d1
        beq     mouse_pos
        cmp.w   #2,%d1
        beq     mouse_pos
        cmp.w   #0x70,%d1
        beq     mouse_pos
        bra     key_check
mouse_pos:
        move.l  10(%a2),%d2
        move.l  %d2,0x0828
        move.l  %d2,0x082C
        move.l  %d2,0x0830
        move.b  #0xFF,0x08CE
        move.b  #0xFF,0x08CF
        cmp.w   #0x70,%d1
        beq     move_only
        | Button up, so StillDown returns false and a click is not a drag.
        move.b  #0x80,0x0172
        bra     force_true
move_only:
        clr.w   (%a2)
        bra     clear_busy
key_check:
        cmp.w   #3,%d1
        beq     key_bit
        cmp.w   #4,%d1
        bne     force_true
key_bit:
        move.l  2(%a2),%d2
        lsr.l   #8,%d2
        and.w   #0x7F,%d2
        move.w  %d2,%d1
        lsr.w   #3,%d1
        and.w   #7,%d2
        moveq   #1,%d0
        lsl.w   %d2,%d0
        move.l  #0x174,%a3
        cmp.w   #3,(%a2)
        bne     key_up
        or.b    %d0,0(%a3,%d1.w)
        bra     force_true
key_up:
        not.b   %d0
        and.b   %d0,0(%a3,%d1.w)
force_true:
        move.l  #0x0100,0(%sp)
        move.w  #0x0100,32(%sp)
clear_busy:
        lea     0b(%pc),%a0
        suba.l  #268,%a0
        clr.w   4(%a0)
bail:
        movem.l (%sp)+,%d0-%d2/%a1-%a3
        addq.l  #4,%sp
        rts
chain:
        move.l  (%a0),24(%sp)
        movem.l (%sp)+,%d0-%d2/%a1-%a3
        move.l  (%sp)+,%a0
        cmpa.l  #0,%a0
        beq     chain_rts
        jmp     (%a0)
chain_rts:
        rts
