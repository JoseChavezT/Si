    .arm
    .global _start
_start:
    ldr sp, =0x023F0000
    bl main
1:  b 1b
