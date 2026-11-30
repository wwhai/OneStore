.section .text.esnb_main,"ax",@progbits
.literal_position
.literal .Lapi_plus_four, es_gpio_read@PLT+4
.global esnb_main
.type esnb_main,@function
esnb_main:
    entry a1, 32
    l32r a10, .Lapi_plus_four
.Lstart:
    beq a2, a3, .Ltarget
    bne a2, a3, .Ltarget
    blt a2, a3, .Ltarget
    bge a2, a3, .Ltarget
    bltu a2, a3, .Ltarget
    bgeu a2, a3, .Ltarget
    beqi a2, 1, .Ltarget
    bnei a2, 1, .Ltarget
    blti a2, 1, .Ltarget
    bgei a2, 1, .Ltarget
    bbci a2, 1, .Ltarget
    bbsi a2, 1, .Ltarget
    bbc a2, a3, .Ltarget
    bbs a2, a3, .Ltarget
    call8 os_test_branch_helper
    j .Ltarget
.Ltarget:
    bne a2, a3, .Lstart
    j .Lstart
    loop a2, .Lloop_end
    nop
.Lloop_end:
    loopnez a3, .Lloopnez_end
    nop
.Lloopnez_end:
    loopgtz a4, .Lloopgtz_end
    nop
.Lloopgtz_end:
    retw.n
.size esnb_main, .-esnb_main

.section .text.helper,"ax",@progbits
.align 4
os_test_branch_helper:
    entry a1, 32
    retw.n
