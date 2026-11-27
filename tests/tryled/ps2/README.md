# Tryled: PS2 button test

Every DualShock 2 button lights its box while pressed; the sticks move a red dot.
Built with the ps2dev toolchain (ps2sdk + gsKit), only to make this test:

    export PS2DEV=... PS2SDK=$PS2DEV/ps2sdk GSKIT=$PS2DEV/gsKit
    make
