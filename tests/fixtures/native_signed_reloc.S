    .text
    .globl esnb_main
    .type esnb_main, @function
esnb_main:
    mov $os_test_object, %rax
    xor %eax, %eax
    ret
    .data
os_test_object:
    .long 0
