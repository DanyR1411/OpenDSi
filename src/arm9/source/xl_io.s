@ OpenDSi translator: loads and stores that are not RAM or Game Pak ROM.
@ A memory stub jumps here (ldr pc, [r12, #xl_io]) with:
@   r11 = GBA address, r12 = g, lr = the miss word after the block's `bl`
@   stack: [sp] = saved CPSR (flags), [sp, #4] = saved r0
@ Hit: r11 = host address for the block's load/store, return to lr + 4, the
@ data cost added to r10. Miss: return to lr (the block leaves; the
@ interpreter runs the instruction). Regions 0, 1 (v123), 4-7, 10-15 (v151b: 10-13) go to C.
    .syntax unified
    .section .itcm.text.xlio, "ax", %progbits   @ v151n: ITCM (was NWRAM: a9lib 0.4 % est)
    .arm
    .global odsi_xl_io
    .type   odsi_xl_io, %function
odsi_xl_io:
    mov     r0, r11, lsr #24
    cmp     r0, #2              @ v123: 0x00 BIOS / 0x01 unmapped -> C (v105 loads;
    blo     3f                  @ the filter below sent them to the miss)
    sub     r0, r0, #4
    cmp     r0, #4              @ 4..7 -> lower
    subhs   r0, r0, #6          @ v151b: 10..15 -> 0..5 (Game Pak WS1/WS2 loads, save)
    cmphs   r0, #6
    bhs     2f
3:  push    {r1-r12, lr}        @ 13 words: sp 8-byte aligned here
    mov     r0, r12             @ g
    add     r1, r12, #0x1600    @ v152e (review E3): g->hbl_lazy (0x16BB) set: gba_xl_io_hbl
    ldrb    r1, [r1, #0xBB]     @ (checks for a lazy VBlank-line HBlank DMA in the pending cycles)
    cmp     r1, #0
    ldreq   ip, =gba_xl_io      @ (ip = r12: g is in r0 and on the stack)
    ldrne   ip, =gba_xl_io_hbl
    mov     r1, r11             @ address
    mov     r2, sp              @ saved r1-r12, lr, CPSR, r0 (see gba_xl_io)
    mov     r3, lr              @ the miss word; the access instruction follows
    blx     ip                  @ r0 = host address or 0, r1 = data cost
    movs    r11, r0             @ Z = miss (flags are restored below)
    addne   r10, r10, r1, lsl #16
    pop     {r1-r9}
    add     sp, sp, #8          @ keep r10 (counts) and r11 (result)
    pop     {r12, lr}
    pop     {r0}                @ saved CPSR
    beq     1f
    msr     cpsr_f, r0
    pop     {r0}
    add     pc, lr, #4          @ done: skip the miss word
1:  msr     cpsr_f, r0
    pop     {r0}
    mov     pc, lr              @ miss
2:  pop     {r0}                @ other region: miss
    msr     cpsr_f, r0
    pop     {r0}
    mov     pc, lr
    .ltorg
    .size   odsi_xl_io, . - odsi_xl_io
