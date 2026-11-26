# Tryled: Nintendo DS button test ROM

Top screen shows a drawn pad. Each part turns green while pressed:
D-pad, A, B, X, Y, L, R, Start, Select, and the pen box when the touch
screen is touched (a red dot follows the finger).

X, Y and the pen are only readable by the ARM7, which copies them (and the
touch position, read over SPI) to shared main RAM for the ARM9.

Build (clang + ld.lld, no SDK):

    F="--target=armv5te-none-eabi -mfloat-abi=soft -nostdlib -O2"
    clang $F -c crt9.s -o crt9.o; clang $F -c arm9.c -o arm9.o
    ld.lld -Ttext=0x02000000 -e _start crt9.o arm9.o -o arm9.elf
    llvm-objcopy -O binary arm9.elf arm9.bin
    F7="--target=armv4t-none-eabi -mfloat-abi=soft -nostdlib -O2 -marm"
    clang $F7 -c crt7.s -o crt7.o; clang $F7 -c arm7.c -o arm7.o
    ld.lld -Ttext=0x02380000 -e _start crt7.o arm7.o -o arm7.elf
    llvm-objcopy -O binary arm7.elf arm7.bin

Then wrap arm9.bin (load/entry 0x02000000) and arm7.bin (0x02380000) in an
NDS header (see make_nds.py).
