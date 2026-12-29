| jGNEFilter body. Position-independent 68k.
| The block immediately before this code is TdInj (268 bytes):
| old filter, busy, count, head, tail, then 16 EventRecords.
| Entered with A1 = event and D0 = the GetNextEvent result word.
| The same word sits at 4(A7).

        .text
        .globl td_gne_filter
td_gne_filter:
0:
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
        | Toolbox _OSDispatch returns OSErr in a caller-allocated word and
        | pops every argument. Layout: result(2) cur(8) front(8) bool(2).
        | SameProcess arguments are pushed left to right, result pointer last.
        suba.w  #20,%sp
        pea     2(%sp)
        move.w  #0x0037,-(%sp)
        .short  0xA88F
        tst.w   (%sp)
        bne     pop_psn
        pea     10(%sp)
        move.w  #0x0039,-(%sp)
        .short  0xA88F
        tst.w   (%sp)
        bne     pop_psn
        pea     2(%sp)
        pea     14(%sp)
        pea     26(%sp)
        move.w  #0x003D,-(%sp)
        .short  0xA88F
        move.b  18(%sp),%d1
        or.b    19(%sp),%d1
        tst.w   (%sp)
pop_psn:
        adda.w  #20,%sp
        bne     clear_busy
        tst.b   %d1
        beq     clear_busy
        lea     0b(%pc),%a0
        suba.l  #268,%a0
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
