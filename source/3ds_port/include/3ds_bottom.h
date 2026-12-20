#ifndef CTR_BOTTOM_H
#define CTR_BOTTOM_H

#include <stdbool.h>
#include <stdint.h>

/*
 * The bottom screen: a touch companion to the game on the top screen (party,
 * region map, bag and trainer card in the field; action and move buttons in
 * battle). See docs/ARCHITECTURE.md.
 *
 * It is drawn by the CPU into a 320x240 canvas laid out exactly like the
 * bottom framebuffer (RGB565, column-major, each column bottom-to-top), and
 * only when what it shows changes. There is no GPU pass, no texture and no
 * VRAM: on an Old 3DS the compositor and the voxel overworld need all of it.
 */
#define CTR_BOTTOM_WIDTH 320
#define CTR_BOTTOM_HEIGHT 240

/* Native side (libctru): copy columns [x0, x1) of the canvas to the screen. */
void CtrBottom_Blit(const uint16_t *canvas, int x0, int x1);
/* Same, restricted to rows [y0, y1) of those columns. */
void CtrBottom_BlitRect(const uint16_t *canvas, int x0, int y0, int x1, int y1);
/* What the last Blit or BlitRect spent copying to the screen and flushing the
 * data cache, in system ticks (0 if nothing was sent): the slow-redraw log. */
void CtrBottom_LastBlitTicks(uint64_t *copy, uint64_t *flush);
/* The whole canvas at level/4 of its brightness (0..4), for fades. */
void CtrBottom_BlitDim(const uint16_t *canvas, int level);
/* hns934: the whole canvas at k/16 of its brightness (0..16). */
void CtrBottom_BlitFade(const uint16_t *canvas, int k);
/* True while a battle's entrance fade owns the bottom screen (3ds_bottom_ui.c). */
bool CtrBottom_IntroRunning(void);
/* Something other than the blits wrote the framebuffer: the next blit copies all it covers. */
void CtrBottom_Forget(void);
/* Once a frame, before the wait for the VBlank: what was written since the
 * last is shown from that VBlank on (two buffers, hns604). */
void CtrBottom_Commit(void);
/* The compositor has columns [0, columns) of the screen this frame (0: none);
 * wrote: its transfer into them is queued. */
void CtrBottom_GpuColumns(int columns, bool wrote);
/* The diagnostic console has the screen: one buffer from now on. */
void CtrBottom_SingleBuffer(void);
/* hns881: in an emulator (Citra's IS_CITRA, asked once) the bottom screen
 * is drawn by the GPU from a copy the CPU writes (CtrBottom_Shadow, laid out
 * as the framebuffer; *version changes with every write). */
void CtrBottom_EmuCheck(void);
bool CtrBottom_EmuGpu(void);
const uint16_t *CtrBottom_Shadow(uint32_t *version);
/* Every copy to the screen from now on scaled channel by channel (out of
 * 256; 256 256 256 leaves it as it is): the light of the hour. Whether it
 * changed - a whole copy is then due. */
bool CtrBottom_SetTint(int r, int g, int b);
/* The tint set, and whether there is one: the compositor's bottom screens
 * (the PokéNav, the PC, the Pokédex) take it on too. */
bool CtrBottom_GetTint(int rgb[3]);
/* hns897: the area written since the last call (columns [x0, x1), rows of
 * a framebuffer column [r0, r1)); false if none. Emulator GPU route only. */
bool CtrBottom_ShadowDirty(int *x0, int *x1, int *r0, int *r1);

/* Game side. Init before AgbMain; Frame once per frame, after input is
 * scanned and before the game reads its keys. */
void CtrBottom_Init(void);
void CtrBottom_Frame(void);
/* The game's soft reset: forget the game it was in (back to the title's
 * screen, no menu session, plan or focus) and let the top screen go. */
void CtrBottom_SoftReset(void);
/* Keys the bottom screen presses on the player's behalf this frame. */
uint16_t CtrBottom_InjectedKeys(void);
/* The player's keys as the game should see them: none while the button
 * column has the X focus, or until the keys that left it are let go. */
uint16_t CtrBottom_FilterKeys(uint16_t held);

/*
 * The light green the bottom screen's sections sit on (its own screens, and
 * the party menu's and the bag's backgrounds, which the compositor replaces
 * with it): flat, a frame line one pixel in with a light line inside, and a
 * faint Poké Ball in the middle. Colours are BGR555.
 */
#define CTR_SECTION_RGB(r, g, b) ((uint16_t)((r) | ((g) << 5) | ((b) << 10)))
#define CTR_SECTION_BASE CTR_SECTION_RGB(30, 27, 20)
#define CTR_SECTION_LINE CTR_SECTION_RGB(25, 21, 13)
#define CTR_SECTION_LIGHT CTR_SECTION_RGB(31, 30, 26)
#define CTR_SECTION_BALL CTR_SECTION_RGB(28, 24, 17)
#define CTR_SECTION_BALL_TOP CTR_SECTION_RGB(29, 26, 19)
#define CTR_SECTION_BALL_RADIUS 64
/* The Poké Ball, 2R x 2R from the section's centre minus R: 0 nothing, 1
 * the line colour, 2 the bottom (lighter) half's. Ready after CtrBottom_Init. */
const uint8_t *CtrBottom_BallMask(void);

#endif
