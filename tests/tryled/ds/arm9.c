#include "shared.h"
static volatile unsigned short *const fb = (volatile unsigned short *)0x06800000;
#define RGB(r,g,b) (0x8000 | ((b) << 10) | ((g) << 5) | (r))
static void rect(int x, int y, int w, int h, unsigned short c) {
	for (int j = y; j < y + h; j++)
		for (int i = x; i < x + w; i++)
			if (i >= 0 && i < 256 && j >= 0 && j < 192) fb[j * 256 + i] = c;
}
static unsigned short st(int on) { return on ? RGB(4, 31, 6) : RGB(9, 9, 11); }
int main(void) {
	REG32(0x04000304) = 0x8003;       /* POWCNT1 */
	REG8(0x04000240) = 0x80;          /* VRAM A -> LCDC */
	REG32(0x04000000) = 0x00020000;   /* DISPCNT A: VRAM display */
	rect(0, 0, 256, 192, RGB(2, 2, 5));
	int lastX = -100, lastY = -100;
	for (;;) {
		unsigned short k = ~REG16(0x04000130);   /* 1 = pressed */
		unsigned short e = ~SH_EXTKEYS;
		/* L, R */
		rect(8, 8, 56, 16, st(k & (1 << 9)));
		rect(192, 8, 56, 16, st(k & (1 << 8)));
		/* D-pad */
		rect(36, 60, 20, 20, st(k & (1 << 6)));   /* up */
		rect(36, 100, 20, 20, st(k & (1 << 7)));  /* down */
		rect(16, 80, 20, 20, st(k & (1 << 5)));   /* left */
		rect(56, 80, 20, 20, st(k & (1 << 4)));   /* right */
		/* Face buttons: X top, B bottom, Y left, A right */
		rect(200, 60, 20, 20, st(e & 1));          /* X */
		rect(200, 100, 20, 20, st(k & (1 << 1)));  /* B */
		rect(180, 80, 20, 20, st(e & 2));          /* Y */
		rect(220, 80, 20, 20, st(k & 1));          /* A */
		/* Select, Start */
		rect(96, 150, 28, 12, st(k & (1 << 2)));
		rect(132, 150, 28, 12, st(k & (1 << 3)));
		/* Pen: box, and a dot where the ADC says the finger is (about 16 units per pixel). */
		int pen = e & (1 << 6);
		rect(112, 60, 32, 32, st(pen));
		if (pen) {
			int x = (SH_TOUCHX * 256) / 4096, y = (SH_TOUCHY * 192) / 4096;
			if (x != lastX || y != lastY) {
				rect(lastX - 3, lastY - 3, 7, 7, RGB(2, 2, 5));
				lastX = x; lastY = y;
			}
			rect(x - 3, y - 3, 7, 7, RGB(31, 0, 0));
		}
		/* ARM7 alive: blinking pixel row at the bottom */
		rect(0, 188, (SH_COUNT >> 12) & 255, 4, RGB(10, 10, 31));
		for (volatile int d = 0; d < 20000; d++) {}
	}
}
