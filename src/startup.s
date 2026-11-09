/* startup.s - Bare-metal RISC-V startup code for prisc+x
 * Sets up stack, zeros .bss, calls main()
 */

.section .text.entry
.global _start
_start:
    /* Set up stack pointer at end of DRAM */
    la sp, _stack_top

    /* Zero .bss section */
    la a0, __bss_start
    la a1, __bss_end
    beq a0, a1, 1f
0:  sd zero, 0(a0)
    addi a0, a0, 8
    bne a0, a1, 0b
1:

    /* Call main() */
    call main

    /* If main returns, halt */
    wfi
    j 1b

.section .bss
.global __bss_start
__bss_start:
.global __bss_end
__bss_end:

.section .data
.global _stack_top
_stack_top:
    /* Stack grows down from here */
    .space 8192
_stack_bottom: