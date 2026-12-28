/*
 * Startup & TC32 vector table for Hanshow Nebular 350R-N XIP app at flash 0x0D000.
 * Compatible with the stock Hanshow bootloader (0x00000) and Telink liblt_8258.a.
 */
    .code 16

    .equ __RAM_START_ADDR, 0x00840000
    .equ __RAM_SIZE_MAX,   (64 * 1024)
    .equ IRQ_STK_SIZE,     0x200

    .section .vectors,"ax"
    .global __start
    .global __reset
    .global __irq

__start:
    .extern irq_handler
    .extern main
    .extern _icload_size_div_16_
    .extern _ictag_addr_div_256_
    .extern _ictag_start_
    .extern _ictag_end_
    .extern _dstored_vma_
    .extern _start_data_
    .extern _end_data_
    .extern _start_bss_
    .extern _end_bss_
    .extern _bin_size_

    .org 0x0
    tj      __reset

    .org 0x8
    .word   0x544c4e4b                         @ "KNLT"
    .word   (0x00880000 + _icload_size_div_16_)

    .org 0x10
    tj      __irq

    .org 0x18
    .word   _bin_size_                         @ tools/mk_app_image.py stamps +0x1A = _icload_size_
    .word   0

    .org 0x20
    .align 4
    .global start_suspend
    .thumb_func
    .type start_suspend, %function
start_suspend:
    tpush   {r2-r3}
    tmovs   r2, #129                           @ 0x81
    tloadr  r3, __suspend_data                 @ 0x80006f
    tstorerb r2, [r3, #0]

    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8
    tmov    r8, r8

    tpop    {r2-r3}
    tjex    lr

    .align 4
__suspend_data:
    .word   0x80006f

__reset:
    /* Wake SPI flash (cmd 0xAB) before enabling XIP icache */
    tloadr  r0, FLASH_RECOVER
    tmov    r1, #0
    tstorerb r1, [r0, #1]
    tmov    r1, #171                           @ 0xAB
    tstorerb r1, [r0, #0]
    tmov    r2, #0
    tmov    r3, #6
flash_wake_loop:
    tadd    r2, #1
    tcmp    r2, r3
    tjle    flash_wake_loop
    tmov    r1, #1
    tstorerb r1, [r0, #1]

    /* Set IRQ stack (mode 0x12) and SVC stack (mode 0x13) */
    tmov    r0, #0x12
    tmcsr   r0
    tloadr  r0, DAT0 + 0
    tmov    r13, r0

    tmov    r0, #0x13
    tmcsr   r0
    tloadr  r0, DAT0 + 4
    tmov    r13, r0

    /* Zero .bss */
    tmov    r0, #0
    tloadr  r1, DAT0 + 8
    tloadr  r2, DAT0 + 12
zero_bss:
    tcmp    r1, r2
    tjge    zero_bss_done
    tstorer r0, [r1, #0]
    tadd    r1, #4
    tj      zero_bss
zero_bss_done:

    /* Zero icache tag RAM (0x848000..0x848100) */
    tloadr  r1, DAT0 + 20
    tloadr  r2, DAT0 + 24
zero_ictag:
    tcmp    r1, r2
    tjge    zero_ictag_done
    tstorer r0, [r1, #0]
    tadd    r1, #4
    tj      zero_ictag
zero_ictag_done:

    /* Program icache start register 0x80060c = 0x80 (32 KiB) */
    tloadr  r1, DAT0 + 16
    tloadr  r0, DAT0 + 28
    tstorerb r0, [r1, #0]
    tadd    r0, #1
    tstorerb r0, [r1, #1]

    /* Copy .data from XIP flash (_dstored_vma_) to SRAM (_start_data_.._end_data_) */
    tloadr  r1, DATA_I + 0
    tloadr  r2, DATA_I + 4
    tloadr  r3, DATA_I + 8
copy_data:
    tcmp    r2, r3
    tjge    copy_data_done
    tloadr  r0, [r1, #0]
    tstorer r0, [r2, #0]
    tadd    r1, #4
    tadd    r2, #4
    tj      copy_data
copy_data_done:

    tjl     main
halt_loop:
    tj      halt_loop

    .balign 4
DAT0:
    .word   (irq_stk + IRQ_STK_SIZE)           @ +0
    .word   (__RAM_START_ADDR + __RAM_SIZE_MAX) @ +4
    .word   _start_bss_                        @ +8
    .word   _end_bss_                          @ +12
    .word   0x80060c                           @ +16
    .word   _ictag_start_                      @ +20
    .word   _ictag_end_                        @ +24
    .word   _ictag_addr_div_256_               @ +28

DATA_I:
    .word   _dstored_vma_                      @ +0: flash XIP VMA of .data image
    .word   _start_data_                       @ +4
    .word   _end_data_                         @ +8

FLASH_RECOVER:
    .word   0x80000c

    .align 4
__irq:
    tpush   {r14}
    tpush   {r0-r7}
    tmrss   r0
    tmov    r1, r8
    tmov    r2, r9
    tmov    r3, r10
    tmov    r4, r11
    tmov    r5, r12
    tpush   {r0-r5}

    tjl     irq_handler

    tpop    {r0-r5}
    tmov    r8, r1
    tmov    r9, r2
    tmov    r10, r3
    tmov    r11, r4
    tmov    r12, r5
    tmssr   r0
    tpop    {r0-r7}
    treti   {r15}

    .section .bss
    .align 4
    .lcomm  irq_stk, IRQ_STK_SIZE
    .end
