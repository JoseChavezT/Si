#include "shared.h"
#define SPICNT  REG16(0x040001C0)
#define SPIDATA REG16(0x040001C2)
static void spi_wait(void) { while (SPICNT & 0x80) {} }
/* 12-bit touch screen ADC read through SPI (TSC2046 style). */
static unsigned tsc(unsigned cmd) {
	SPICNT = 0x8000 | (2 << 8) | (1 << 11) | 1;  /* enable, touch, hold CS, 2 MHz */
	SPIDATA = cmd; spi_wait();
	SPIDATA = 0; spi_wait();
	unsigned hi = SPIDATA & 0xFF;
	SPICNT = 0x8000 | (2 << 8) | 1;
	SPIDATA = 0; spi_wait();
	unsigned lo = SPIDATA & 0xFF;
	return ((hi << 8) | lo) >> 3;
}
int main(void) {
	for (;;) {
		unsigned short ext = REG16(0x04000136);
		SH_EXTKEYS = ext;
		if (!(ext & (1 << 6))) {        /* pen down */
			SH_TOUCHX = tsc(0xD4);
			SH_TOUCHY = tsc(0x94);
		}
		SH_COUNT++;
	}
}
