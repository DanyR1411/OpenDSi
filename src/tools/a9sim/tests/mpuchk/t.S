@ a9sim T42 synthetic test (tests/mpuchk/run.sh): set MPU, call ITCM code at TARGET, then _exit(r0).
    .section .text, "ax"
    .global _start
_start:
    ldr r0, =0x04000033;  mcr p15, 0, r0, c6, c0, 0     @ region 0: I/O
    ldr r0, =0x0200002F;  mcr p15, 0, r0, c6, c6, 0     @ region 6: main RAM 16 MB
    ldr r0, =REG4;        mcr p15, 0, r0, c6, c4, 0     @ region 4: ITCM (under test)
    ldr r0, =0x00000017;  mcr p15, 0, r0, c6, c2, 0     @ region 2: 4 KB null trap
#ifdef SIMPLE
    ldr r0, =IPERM;       mcr p15, 0, r0, c5, c0, 1     @ simple instruction permissions
#else
    ldr r0, =IPERM;       mcr p15, 0, r0, c5, c0, 3     @ extended instruction permissions
#endif
    mrc p15, 0, r0, c1, c0, 0
    orr r0, r0, #CTRLBIT                                @ 1: MPU on
    mcr p15, 0, r0, c1, c0, 0
    ldr r1, =TARGET
    mov lr, pc
    bx r1                                               @ ITCM code returns r0 = 42
    b _exit
    .global _exit
_exit:
    b _exit
    .ltorg
    .section .itcm, "ax"
itcm_fn:
    mov r0, #42
    bx lr
    .section .itcm_end, "ax"
    nop                                                 @ 0x01007FF8: runs on into 0x01008000 (= mirror of itcm_fn)
    nop
