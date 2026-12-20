    .syntax unified
    .arm
    .equ IO, 0x9a4
    .equ CPSR, 0x40
    .equ EPOCH, 0xf4
    .equ MW, 0xf8
    .equ IOREADS, 0xfc
    .equ IOMASK, 0x108
    .equ PFLIVE, 0x87
    .equ BUSSITE, 0xec
    .equ DL, 0x104
    .equ XLUSED, 0xb4
    .equ TICKP, 0x16a4
    .equ NEXTEV, 0x16a8
    .equ INSP, 0x16b0
irqregs:
    ldr   r0, [r12, #DL]
    sub   r0, r0, r10
    sub   r0, r0, r10, lsl #16
    cmp   r0, #0
    blt   generic
    ldrb  r0, [r12, #PFLIVE]
    cmp   r0, #0
    bne   generic
    add   r0, r12, #0x1600      @ v151g: a timer IRQ not in IE (irq_lazy): IF may lag: all to C
    ldrh  r0, [r0, #0xBA]
    cmp   r0, #0
    bne   generic
    push  {r1-r9}
    ldr   r1, [lr]
    mov   r2, r1, lsr #24
    cmp   r2, #0xEA
    bne   out
    mov   r1, r1, lsl #8
    add   r1, lr, r1, asr #6
    add   r1, r1, #8
    mov   r2, r10, lsl #16
    mov   r2, r2, lsr #16
    add   r2, r2, r10, lsr #16
    ldr   r3, [r1]
    bic   r0, r3, #0xFF
    eor   r0, r0, #0xE2000000
    eor   r0, r0, #0x008A0000
    eors  r0, r0, #0xA000
    andeq r0, r3, #0xFF
    addeq r2, r2, r0
    ldreq r3, [r1, #4]!
    bic   r0, r3, #0xFF
    eor   r0, r0, #0xE2000000
    eor   r0, r0, #0x008A0000
    eors  r0, r0, #0xA800
    andeq r0, r3, #0xFF
    addeq r2, r2, r0
    add   r1, r12, #4096
    ldr   r0, [r1, #TICKP-4096]
    add   r2, r2, r0
    ldr   r0, [r1, #INSP-4096]
    add   r2, r2, r0
    ldr   r0, [r12, #XLUSED]
    add   r2, r2, r0
    ldr   r0, [r1, #NEXTEV-4096]
    cmp   r2, r0
    bhs   out
    ldr   r1, [lr, #4]
    sub   r0, r11, #0x04000000
    sub   r6, r0, #0x200
    add   r5, r12, #0xB00
    add   r5, r5, #0xA4
    bic   r2, r1, #0xF000
    mov   r3, r1, lsr #12
    and   r3, r3, #15
    eor   r4, r2, #0xE1000000
    eor   r4, r4, #0x00CB0000
    eors  r4, r4, #0xB0
    beq   store
    eor   r4, r2, #0xE1000000
    eor   r4, r4, #0x00DB0000
    eors  r4, r4, #0xB0
    beq   load16
    eor   r4, r2, #0xE5000000
    eors  r4, r4, #0x009B0000
    beq   load32
    b     out
store:
    cmp   r3, #9
    bhi   out
    cmp   r6, #10
    beq   out
    subs  r4, r3, #1
    ldrmi r4, [sp, #40]
    ldrpl r4, [sp, r4, lsl #2]
    mov   r4, r4, lsl #16
    mov   r4, r4, lsr #16
    ldrh  r7, [r5]
    ldrh  r8, [r5, #2]
    ldrh  r9, [r5, #8]
    cmp   r6, #0
    moveq r7, r4
    cmp   r6, #2
    biceq r8, r8, r4
    cmp   r6, #8
    moveq r9, r4
    tst   r9, #1
    beq   1f
    and   r0, r7, r8
    bics  r0, r0, #0xC000
    beq   1f
    ldr   r0, [r12, #CPSR]
    tst   r0, #0x80
    beq   out
1:  strh  r7, [r5]
    strh  r8, [r5, #2]
    strh  r9, [r5, #8]
    ldr   r0, [r12, #MW]
    add   r0, r0, #1
    str   r0, [r12, #MW]
    ldr   r0, [r12, #EPOCH]
    add   r0, r0, #1
    str   r0, [r12, #EPOCH]
    add   r10, r10, #0x10000
    ldr   r11, sinkp
    b     hit
load16:
    cmp   r6, #10
    beq   out
    ldrh  r4, [r5, r6]
    ldr   r0, [r12, #IOREADS]
    add   r0, r0, #1
    str   r0, [r12, #IOREADS]
    add   r10, r10, #0x20000
    b     loadend
load32:
    cmp   r6, #0
    bne   out
    ldr   r4, [r5]
    ldr   r0, [r12, #IOREADS]
    add   r0, r0, #2
    str   r0, [r12, #IOREADS]
    add   r10, r10, #0x30000
loadend:
    str   lr, [r12, #BUSSITE]
    ldr   r11, sinkp
    str   r4, [r11]
hit:
    pop   {r1-r9}
    ldr   r0, [sp], #4
    msr   cpsr_f, r0
    ldr   r0, [sp], #4
    add   pc, lr, #4
out:
    pop   {r1-r9}
    b     generic
sinkp:
    .word 0
generic:
    nop
