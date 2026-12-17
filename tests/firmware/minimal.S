// SPDX-License-Identifier: Apache-2.0
    .syntax unified
    .cpu cortex-m0plus
    .thumb
    .section .text
    .word 0x20001000
    .word reset
    .global reset
    .thumb_func
reset:
    wfi
1:  b 1b
