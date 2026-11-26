#define REG32(a) (*(volatile unsigned int *)(a))
#define REG16(a) (*(volatile unsigned short *)(a))
#define REG8(a)  (*(volatile unsigned char *)(a))
/* Shared main RAM, written by the ARM7, read by the ARM9. */
#define SH_EXTKEYS REG16(0x023FF000)
#define SH_TOUCHX  REG16(0x023FF004)
#define SH_TOUCHY  REG16(0x023FF008)
#define SH_COUNT   REG32(0x023FF00C)
