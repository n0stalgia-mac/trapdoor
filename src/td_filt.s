| jGNEFilter body. Position-independent 68k.
| The block immediately before this code is TdInj (320 bytes):
| old filter, busy, count, head, tail, 16 EventRecords, 16 dest bytes.
| Bytes 2..5 of this code are Trapdoor's A5, patched at install.
| Byte 6 is a scratch counter for the window walk.
| Byte 7 stores the destination byte, including bit 7 (hold).
| Entered with A1 = event and D0 = the GetNextEvent result word.
| The same word sits at 4(A7).
| No toolbox traps: Process Manager calls from inside GetNextEvent
| blow the front application's stack.
| Dest byte, low 7 bits: 0 other app, 1 Trapdoor, 2 anywhere
| (cursor move), 3 the front process (a click or a key).
| Bit 7 (0x80) on a mouseDown leaves the button down. Every other
| mouse event still forces the button up. The low bits are the
| destination; bit 7 is not part of the comparison.
| Dest 3 is copied when this GetNextEvent is the front process.
| A visible hilited window means that. Otherwise the mode word at
| 316 decides: 1 compares CurApName with the Pascal name at 284,
| 2 is the only process (System 6), 3 is Trapdoor in front
| (CurrentA5 matches the patched A5).
| The block is 320 bytes. The Process Manager sees the mouse-down
| after this filter returns and switches if the point is in another
| application's window. This code calls no traps.
| Window offsets: visible 0x6E, hilited 0x6F, nextWindow 0x90.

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
        suba.l  #320,%a0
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
        suba.l  #320,%a0
after_old:
        tst.w   6(%a0)
        beq     clear_busy
        tst.w   (%a2)
        bne     clear_busy
        clr.l   %d1
        move.w  8(%a0),%d1
        lea     268(%a0),%a3
        move.b  (%a3,%d1.w),%d2
        move.b  %d2,327(%a0)
        and.b   #0x7F,%d2
        cmp.b   #2,%d2
        beq     deliver
        cmp.b   #3,%d2
        beq     front_chk
        lea     0b(%pc),%a3
        move.l  2(%a3),%d0
        move.l  0x904.w,%d1
        cmp.l   %d0,%d1
        beq     a5_ours
        tst.b   %d2
        bne     clear_busy
        bra     other_hit
a5_ours:
        cmp.b   #1,%d2
        bne     clear_busy
        bra     deliver
other_hit:
        clr.l   %d1
        move.w  8(%a0),%d1
        move.w  %d1,%d0
        lsl.w   #4,%d0
        lea     12(%a0,%d0.w),%a3
        move.w  (%a3),%d0
        cmp.w   #1,%d0
        beq     mouse_hit
        cmp.w   #2,%d0
        beq     mouse_hit
        bra     deliver
mouse_hit:
        move.w  10(%a3),%d2
        move.w  12(%a3),%d1
        tst.w   %d2
        blt     win_scan
        move.w  0x0BAA.w,%d0
        cmp.w   %d0,%d2
        blt     deliver
win_scan:
        lea     0b(%pc),%a3
        move.b  #33,6(%a3)
        move.l  0x09D6.w,%a3
win_loop:
        lea     0b(%pc),%a1
        subq.b  #1,6(%a1)
        beq     clear_busy
        cmpa.l  #0x2000,%a3
        blo     clear_busy
        move.l  %a3,%d0
        btst    #0,%d0
        bne     clear_busy
        tst.b   0x6E(%a3)
        beq     win_next
        move.l  0x72(%a3),%a1
        cmpa.l  #0x2000,%a1
        blo     win_next
        move.l  %a1,%d0
        btst    #0,%d0
        bne     win_next
        move.l  (%a1),%a1
        cmpa.l  #0x2000,%a1
        blo     win_next
        move.l  %a1,%d0
        btst    #0,%d0
        bne     win_next
        cmp.w   2(%a1),%d2
        blt     win_next
        cmp.w   6(%a1),%d2
        bge     win_next
        cmp.w   4(%a1),%d1
        blt     win_next
        cmp.w   8(%a1),%d1
        bge     win_next
        bra     deliver
win_next:
        move.l  0x90(%a3),%a3
        bra     win_loop
front_chk:
        moveq   #8,%d0
        move.l  0x09D6.w,%a3
hilite_loop:
        cmpa.l  #0x2000,%a3
        blo     hilite_fall
        move.l  %a3,%d1
        btst    #0,%d1
        bne     hilite_fall
        tst.b   0x6E(%a3)
        beq     hilite_next
        tst.b   0x6F(%a3)
        bne     deliver
hilite_next:
        move.l  0x90(%a3),%a3
        subq.w  #1,%d0
        bne     hilite_loop
hilite_fall:
        move.w  316(%a0),%d0
        cmp.w   #2,%d0
        beq     deliver
        cmp.w   #3,%d0
        beq     front_a5
        cmp.w   #1,%d0
        bne     clear_busy
        lea     284(%a0),%a3
        lea     0x0910.w,%a1
        moveq   #0,%d0
        move.b  (%a3),%d0
        cmp.b   (%a1),%d0
        bne     clear_busy
        cmp.b   #31,%d0
        bhi     clear_busy
        addq.w  #1,%d0
name_cmp:
        cmpm.b  (%a3)+,(%a1)+
        bne     clear_busy
        subq.w  #1,%d0
        bne     name_cmp
        bra     deliver
front_a5:
        lea     0b(%pc),%a3
        move.l  2(%a3),%d0
        move.l  0x904.w,%d1
        cmp.l   %d0,%d1
        beq     deliver
        bra     clear_busy
deliver:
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
        | Bit 7 of the stashed dest, and a mouseDown, leaves the button
        | down so MenuSelect can track. Anything else forces it up, so a
        | normal click is not a drag.
        btst    #7,327(%a0)
        beq     button_up
        cmp.w   #1,%d1
        bne     button_up
        clr.b   0x0172
        bra     force_true
button_up:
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
        suba.l  #320,%a0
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
