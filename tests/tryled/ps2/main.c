/* Tryled: PS2 button test. Every DualShock 2 button lights up its box while pressed; the two
   sticks move a dot inside their circles. */
#include <kernel.h>
#include <sifrpc.h>
#include <loadfile.h>
#include <libpad.h>
#include <gsKit.h>
#include <dmaKit.h>

static char padBuf[256] __attribute__((aligned(64)));

static u64 col(int r, int g, int b) { return GS_SETREG_RGBAQ(r, g, b, 0x80, 0x00); }

static void box(GSGLOBAL *gs, float x, float y, float w, float h, int on) {
	gsKit_prim_sprite(gs, x, y, x + w, y + h, 1, on ? col(0x20, 0xF0, 0x30) : col(0x48, 0x48, 0x58));
}

int main(void) {
	SifInitRpc(0);
	SifLoadModule("rom0:SIO2MAN", 0, NULL);
	SifLoadModule("rom0:PADMAN", 0, NULL);
	padInit(0);
	padPortOpen(0, 0, padBuf);

	GSGLOBAL *gs = gsKit_init_global();
	gs->PrimAlphaEnable = GS_SETTING_OFF;
	dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC, D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);
	dmaKit_chan_init(DMA_CHANNEL_GIF);
	gsKit_init_screen(gs);
	gsKit_mode_switch(gs, GS_ONESHOT);

	int modeSet = 0;
	for (;;) {
		struct padButtonStatus st;
		u32 b = 0;
		int lx = 128, ly = 128, rx = 128, ry = 128;
		int state = padGetState(0, 0);
		if (state == PAD_STATE_STABLE || state == PAD_STATE_FINDCTP1) {
			if (!modeSet) {
				padSetMainMode(0, 0, PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK);
				modeSet = 1;
			}
			if (padRead(0, 0, &st) != 0) {
				b = 0xFFFF ^ st.btns;
				lx = st.ljoy_h; ly = st.ljoy_v; rx = st.rjoy_h; ry = st.rjoy_v;
			}
		}
		gsKit_clear(gs, col(0x10, 0x10, 0x28));
		/* Shoulders: L2 L1 on the left, R1 R2 on the right */
		box(gs, 40, 20, 90, 22, b & PAD_L2);
		box(gs, 40, 50, 90, 22, b & PAD_L1);
		box(gs, 510, 20, 90, 22, b & PAD_R2);
		box(gs, 510, 50, 90, 22, b & PAD_R1);
		/* D-pad */
		box(gs, 100, 110, 36, 36, b & PAD_UP);
		box(gs, 100, 182, 36, 36, b & PAD_DOWN);
		box(gs, 64, 146, 36, 36, b & PAD_LEFT);
		box(gs, 136, 146, 36, 36, b & PAD_RIGHT);
		/* Face buttons */
		box(gs, 504, 110, 36, 36, b & PAD_TRIANGLE);
		box(gs, 504, 182, 36, 36, b & PAD_CROSS);
		box(gs, 468, 146, 36, 36, b & PAD_SQUARE);
		box(gs, 540, 146, 36, 36, b & PAD_CIRCLE);
		/* Select, Start */
		box(gs, 250, 160, 50, 20, b & PAD_SELECT);
		box(gs, 340, 160, 50, 20, b & PAD_START);
		/* Sticks: square area, dot at the stick position; area lights up for L3 / R3 */
		box(gs, 190, 250, 100, 100, b & PAD_L3);
		box(gs, 350, 250, 100, 100, b & PAD_R3);
		gsKit_prim_sprite(gs, 190 + lx * 100 / 256 - 5, 250 + ly * 100 / 256 - 5, 190 + lx * 100 / 256 + 5, 250 + ly * 100 / 256 + 5, 2, col(0xF0, 0x20, 0x20));
		gsKit_prim_sprite(gs, 350 + rx * 100 / 256 - 5, 250 + ry * 100 / 256 - 5, 350 + rx * 100 / 256 + 5, 250 + ry * 100 / 256 + 5, 2, col(0xF0, 0x20, 0x20));
		gsKit_queue_exec(gs);
		gsKit_sync_flip(gs);
	}
	return 0;
}
