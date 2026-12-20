/*
 * Native half of the bottom screen: the only part that touches libctru.
 *
 * CtrLog_Init leaves the bottom screen as a single RGB565 buffer that nothing
 * else draws to (the diagnostic console only takes it over on a fatal error),
 * and Citro3D never renders to it. The game-side canvas already has the
 * framebuffer's layout, so presenting is a copy of whole columns and a data
 * cache flush over the same range: the LCD reads the buffer from memory.
 */
#include <3ds.h>
#include <stdio.h>
#include <string.h>
#include "3ds_bottom.h"
#include "3ds_log.h"
#include "3ds_platform.h"
#include "3ds_video.h"

/*
 * Two buffers since hns604. With one, the LCD read the buffer while the CPU
 * was still copying a new screen into it (several ms on an Old 3DS): for a
 * frame the screen was part old picture and part new - a line down the left
 * while a menu faded, a trainer card half dimmed (the user's 120 fps videos,
 * 2026-11-24). Now every write goes to the buffer that is not shown, and
 * CtrBottom_Commit, called once a frame before the wait for the VBlank,
 * swaps the two at that VBlank.
 *
 * The buffer written next is the one shown before the last: it lacks what
 * the last frame changed. What was written to one buffer is noted as stale
 * for the other (a rectangle), and brought over from the canvas before the
 * first write of a frame, or by the commit. The canvas there may be newer
 * than what was shown; that part then shows a frame early, never wrong.
 *
 * On every console (see Framebuffer); sdmc:/3ds/hns3ds/singlebuf.txt keeps
 * the one buffer, as does the diagnostic console once it has taken the
 * screen (CtrBottom_SingleBuffer).
 */
#define W CTR_BOTTOM_WIDTH
#define H CTR_BOTTOM_HEIGHT

typedef struct { int x0, x1, r0, r1; } Stale; /* columns [x0, x1), rows of a column [r0, r1) */

static bool sDouble, sDoubleAsked, sSingleForced;
/*
 * Two buffers allowed (the console and the files above), and used outside
 * battles only (hns627): in a battle's menus a New 3DS XL showed the action
 * menu's POKeMON button left in the move menu with them (the user's 120 fps
 * video), as the Old 3DS XL had in hns606. A battle has one buffer, as before
 * hns604; the field's menus, bag, party, Pokedex and the rest keep two.
 */
static bool sDoubleAllowed;
/* The buffer written (0 or 1; always 0 with one buffer). */
static int sBack;
/* The back buffer: written since the last commit; brought up to date. */
static bool sDirty, sSynced;
/* When the back buffer was first written since the last commit. */
static u64 sCommitTick;
static const u16 *sLastCanvas;
/* Columns [0, sGpuColumns) are the compositor's (its transfer writes them). */
static int sGpuColumns;
static Stale sStale[2] = {{0, W, 0, H}, {0, W, 0, H}};
/* Columns from here on are in sShown as the buffer has them (W: none). */
static int sValidFrom[2] = {W, W};

static void StaleAdd(Stale *s, int x0, int x1, int r0, int r1)
{
    if (x0 >= x1 || r0 >= r1) return;
    if (s->x0 >= s->x1 || s->r0 >= s->r1) { s->x0 = x0; s->x1 = x1; s->r0 = r0; s->r1 = r1; return; }
    if (x0 < s->x0) s->x0 = x0;
    if (x1 > s->x1) s->x1 = x1;
    if (r0 < s->r0) s->r0 = r0;
    if (r1 > s->r1) s->r1 = r1;
}

void CtrBottom_SingleBuffer(void)
{
    sSingleForced = true;
    sDouble = false;
    sBack = 0;
    sValidFrom[0] = W;
}

/*
 * hns881 (Fable's option 1, Cornsmut's choice): in an emulator the bottom
 * screen is never written by the CPU. Azahar above 1x shows a framebuffer
 * the GPU wrote as an upscaled surface (sharp), and drops that surface at
 * any CPU store into it (rasterizer_cache.h InvalidateRegion), showing the
 * memory stretched from 320x240 instead (soft): MAP, the trainer card,
 * SAVE and OPTION were soft beside POKeMON and BAG. So in an emulator every
 * write below goes into sShadow, laid out as the framebuffer, and the video
 * code draws sShadow into its bottom render target each frame and copies
 * that to the framebuffer (CtrVideo: the bottom screen's GPU route). One
 * bottom buffer in this mode. Decided once, at the first write, by Citra's
 * IS_CITRA (svcGetSystemInfo 0x20000, 0); Azahar for Android answers 2, a
 * 3DS an error: on a 3DS nothing here runs and the CPU path is as before.
 */
static bool sEmuAsked, sEmu;
static u16 *sShadow;
static u32 sShadowVersion;
/* hns897: what was written since the GPU route last took it (columns
 * [x0, x1), rows of a column [r0, r1)), so it refills only that. */
static Stale sShadowDirty = {0, W, 0, H};

void CtrBottom_EmuCheck(void)
{
    s64 out = 0;
    Result rc;

    if (sEmuAsked) return;
    sEmuAsked = true;
    rc = svcGetSystemInfo(&out, 0x20000, 0);   /* Citra's CITRA_INFORMATION, IS_CITRA */
    sEmu = R_SUCCEEDED(rc) && out != 0;
    if (sEmu)
    {
        sShadow = linearAlloc((size_t)CTR_BOTTOM_WIDTH * CTR_BOTTOM_HEIGHT * sizeof(u16));
        if (sShadow)
            memset(sShadow, 0, (size_t)CTR_BOTTOM_WIDTH * CTR_BOTTOM_HEIGHT * sizeof(u16));
    }
    CtrLog_Write(CTR_LOG_VIDEO, "emulator check: %s (rc %08lx, value %lld)%s", sEmu ? "yes" : "no", (unsigned long)rc,
                 (long long)out,
                 !sEmu ? ": bottom screen written by the CPU"
                 : sShadow ? ": bottom screen drawn by the GPU (one buffer)" : ": no memory for the copy, CPU as on a 3DS");
    if (sEmu && !sShadow)
        sEmu = false;
    if (sEmu)
    {
        CtrBottom_SingleBuffer();
        gfxSetDoubleBuffering(GFX_BOTTOM, false);
    }
}

bool CtrBottom_EmuGpu(void)
{
    if (!sEmuAsked) CtrBottom_EmuCheck();
    return sEmu;
}

const uint16_t *CtrBottom_Shadow(uint32_t *version)
{
    *version = sShadowVersion;
    return sShadow;
}

bool CtrBottom_ShadowDirty(int *x0, int *x1, int *r0, int *r1)
{
    Stale d = sShadowDirty;

    sShadowDirty = (Stale){0, 0, 0, 0};
    *x0 = d.x0; *x1 = d.x1; *r0 = d.r0; *r1 = d.r1;
    return d.x0 < d.x1 && d.r0 < d.r1;
}

static u16 *Framebuffer(void)
{
    if (!sEmuAsked) CtrBottom_EmuCheck();
    if (sEmu) return sShadow;
    if (gfxGetScreenFormat(GFX_BOTTOM) != GSP_RGB565_OES)
        return NULL;
    if (!sDoubleAsked && !sSingleForced)
    {
        /*
         * Two buffers on every console (hns807); on a New 3DS since hns607.
         * The Old 3DS XL's faults with them (hns606) were in the battle
         * menus, and battles keep one buffer since hns627; the user's Old 3DS
         * XL run with them (hns802 + doublebuf.txt, 2026-12-10) looked right
         * and cost no more frames opening menus than one buffer.
         * singlebuf.txt refuses them anywhere.
         */
        FILE *f = fopen("sdmc:/3ds/hns3ds/singlebuf.txt", "rb");

        sDoubleAsked = true;
        if (f) fclose(f);
        sDoubleAllowed = f == NULL;
        sDouble = sDoubleAllowed && !CtrVideo_InBattle();
        gfxSetDoubleBuffering(GFX_BOTTOM, sDouble);
        CtrLog_Write(CTR_LOG_VIDEO, "bottom screen: %s", sDoubleAllowed ? "two buffers outside battles" : "one buffer (singlebuf.txt)");
    }
    /* With two buffers libctru gives the one not shown. */
    return (u16 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
}

/*
 * The light of the hour (CtrBottom_SetTint): each RGB565 channel through a
 * table, the three summed. Off, the copies are the plain memcpy.
 */
static bool sTintOn;
static int sTint[3] = {256, 256, 256};
static u16 sTintR[32], sTintG[64], sTintB[32];
/* Red and green together (the pixel's top 11 bits), one lookup for both:
 * 4 KiB, within an Old 3DS's 16 KiB data cache. */
static u16 sTintRG[2048];

bool CtrBottom_SetTint(int r, int g, int b)
{
    if (r == sTint[0] && g == sTint[1] && b == sTint[2])
        return false;
    sTint[0] = r;
    sTint[1] = g;
    sTint[2] = b;
    sTintOn = r < 256 || g < 256 || b < 256;
    sValidFrom[0] = sValidFrom[1] = W;
    /* Both buffers hold the old light. */
    sStale[0] = sStale[1] = (Stale){0, W, 0, H};
    for (int i = 0; i < 32; ++i)
    {
        sTintR[i] = (u16)(((i * r) >> 8) << 11);
        sTintB[i] = (u16)((i * b) >> 8);
    }
    for (int i = 0; i < 64; ++i)
        sTintG[i] = (u16)(((i * g) >> 8) << 5);
    for (int i = 0; i < 2048; ++i)
        sTintRG[i] = sTintR[i >> 6] | sTintG[i & 63];
    return true;
}

bool CtrBottom_GetTint(int rgb[3])
{
    rgb[0] = sTint[0];
    rgb[1] = sTint[1];
    rgb[2] = sTint[2];
    return sTintOn;
}

static void Copy(u16 *dst, const u16 *src, size_t count)
{
    if (!sTintOn)
    {
        memcpy(dst, src, count * sizeof(u16));
        return;
    }
    for (size_t i = 0; i < count; ++i)
    {
        u16 v = src[i];

        dst[i] = sTintRG[v >> 5] | sTintB[v & 31];
    }
}

/*
 * What the framebuffer holds, as the canvas it was copied from: a redraw
 * copies only the part of each column that differs from it. On an Old 3DS a
 * whole copy in the light of the hour is 6.2 ms (three table lookups a
 * pixel), and a battle menu opening, mostly the same backdrop, went over the
 * frame with it (bottom 7 ms, hns576). Forgotten whenever something else
 * writes the framebuffer (the fades, the compositor's transfer) or the tint
 * changes, and then copied whole again.
 */
static u16 sShownBuf[2][CTR_BOTTOM_WIDTH * CTR_BOTTOM_HEIGHT] __attribute__((aligned(32)));
#define sShown (sShownBuf[sBack])

void CtrBottom_Forget(void)
{
    sValidFrom[0] = sValidFrom[1] = W;
}

/*
 * To the framebuffer (tinted) and to sShown (as it is) in one pass: a copy
 * then a memcpy read the canvas twice, and the whole screen cost 8 ms where
 * the plain copy had cost 6.2 (hns578).
 */
static void CopyShown(u16 *dst, u16 *shown, const u16 *src, size_t count)
{
    if (!sTintOn)
    {
        memcpy(dst, src, count * sizeof(u16));
        memcpy(shown, src, count * sizeof(u16));
        return;
    }
    for (size_t i = 0; i < count; ++i)
    {
        u16 v = src[i];

        shown[i] = v;
        dst[i] = sTintRG[v >> 5] | sTintB[v & 31];
    }
}

/* Rows [*first, *end) of a column run hold what differs (none: *first == *end). */
static void DiffRun(const u16 *a, const u16 *b, int count, int *first, int *end)
{
    const u32 *wa = (const u32 *)a, *wb = (const u32 *)b;
    int words = count / 2, lo = 0, hi = words;

    while (lo < hi && wa[lo] == wb[lo])
        ++lo;
    while (hi > lo && wa[hi - 1] == wb[hi - 1])
        --hi;
    *first = lo * 2;
    *end = hi * 2;
    if ((count & 1) && a[count - 1] != b[count - 1])
    {
        if (*first == *end)
            *first = count - 1;
        *end = count;
    }
}

/* Columns [x0, x1), rows [first, first + count) of each (column order). */
static void CopyChanged(u16 *fb, const uint16_t *canvas, int x0, int x1, int first, int count)
{
    for (int x = x0; x < x1; ++x)
    {
        size_t at = (size_t)x * CTR_BOTTOM_HEIGHT + first;
        int a = 0, b = count;
        bool whole = x < sValidFrom[sBack];

        if (!whole)
            DiffRun(canvas + at, sShown + at, count, &a, &b);
        if (a >= b)
            continue;
        CopyShown(fb + at + a, sShown + at + a, canvas + at + a, (size_t)(b - a));
    }
}

/* The last Blit's or BlitRect's copy and flush, in system ticks: on an Old
 * 3DS the copy is most of what presenting a redraw costs, and the slow-redraw
 * log splits the two (CtrBottom_LastBlitTicks). */
static u64 sCopyTicks, sFlushTicks;

void CtrBottom_LastBlitTicks(uint64_t *copy, uint64_t *flush)
{
    *copy = sCopyTicks;
    *flush = sFlushTicks;
}

/* The back buffer's stale part brought over from the canvas (the CPU's
 * columns only). */
static void Sync(u16 *fb)
{
    Stale r = sStale[sBack];

    sStale[sBack] = (Stale){0, 0, 0, 0};
    sSynced = true;
    if (r.x0 < sGpuColumns) r.x0 = sGpuColumns;
    if (!sLastCanvas || r.x0 >= r.x1 || r.r0 >= r.r1) return;
    CopyChanged(fb, sLastCanvas, r.x0, r.x1, r.r0, r.r1 - r.r0);
    if (r.r0 == 0 && r.r1 == H && r.x1 == W && r.x0 < sValidFrom[sBack]) sValidFrom[sBack] = r.x0;
    GSPGPU_FlushDataCache(fb + r.x0 * H, (u32)(r.x1 - r.x0) * H * sizeof(u16));
}

void CtrBottom_Commit(void)
{
    bool want;

    if (sDouble && sDirty)
    {
        if (!sSynced)
        {
            u16 *fb = Framebuffer();

            if (fb) Sync(fb);
        }
        gfxScreenSwapBuffers(GFX_BOTTOM, false);
        sBack ^= 1;
        sDirty = sSynced = false;
    }
    if (!sDoubleAsked || sSingleForced) return;
    /* One buffer in a battle, two elsewhere: switched here, once a frame,
     * after the swap. sBack is always the buffer written: with two the one
     * not shown, with one the one shown. The other holds an older picture
     * and is brought over whole before it is next written. */
    /* hns749: and two through a battle's entrance fade (BattleIntro's
     * whole-screen BlitDim steps), so the fade is not written into the
     * buffer being scanned (the seam the user saw, Fable 03:10). */
    want = sDoubleAllowed && (!CtrVideo_InBattle() || CtrBottom_IntroRunning());
    if (want == sDouble) return;
    sDouble = want;
    gfxSetDoubleBuffering(GFX_BOTTOM, want);
    sBack ^= 1;
    sStale[sBack ^ 1] = (Stale){0, W, 0, H};
    sValidFrom[sBack ^ 1] = W;
    if (want)
    {
        /* The buffer now written is the one that was not shown. */
        sStale[sBack] = (Stale){0, W, 0, H};
        sValidFrom[sBack] = W;
        sStale[sBack ^ 1] = (Stale){0, 0, 0, 0};
    }
    sDirty = sSynced = false;
    CtrLog_Write(CTR_LOG_VIDEO, "bottom screen: %s", want ? (CtrVideo_InBattle() ? "two buffers (battle entrance)" : "two buffers (out of battle)") : "one buffer (battle)");
}

/* The buffer to write, up to date (unless all of it is about to be
 * written). */
static u16 *BeginWrite(const uint16_t *canvas, bool all)
{
    u16 *fb = Framebuffer();

    if (!fb) return NULL;
    sLastCanvas = canvas;
    if (!sDouble) return fb;
    /* Nothing presents (a loop that draws without the compositor): what was
     * written is shown now, and this goes to the other buffer. */
    if (sDirty && svcGetSystemTick() - sCommitTick > (u64)SYSCLOCK_ARM11 / 8)
    {
        CtrBottom_Commit();
        fb = Framebuffer();
        if (!fb) return NULL;
    }
    if (!sSynced)
    {
        if (all) { sStale[sBack] = (Stale){0, 0, 0, 0}; sSynced = true; }
        else Sync(fb);
    }
    return fb;
}

static void Wrote(int x0, int x1, int r0, int r1)
{
    ++sShadowVersion;
    StaleAdd(&sShadowDirty, x0, x1, r0, r1);
    if (!sDirty) sCommitTick = svcGetSystemTick();
    sDirty = true;
    if (sDouble) StaleAdd(&sStale[sBack ^ 1], x0, x1, r0, r1);
}

/* The compositor's transfer is in the queue for the back buffer's columns
 * [0, columns) (0: it has no screen there this frame). */
void CtrBottom_GpuColumns(int columns, bool wrote)
{
    if (columns != sGpuColumns)
    {
        /* Its picture, or the canvas under it, is in both buffers' columns. */
        sGpuColumns = columns;
        sValidFrom[0] = sValidFrom[1] = W;
        sStale[0] = sStale[1] = (Stale){0, W, 0, H};
    }
    if (!wrote) return;
    if (sValidFrom[sBack] < columns) sValidFrom[sBack] = columns;
    if (!sDouble) { sValidFrom[sBack] = W; return; }
    if (!sDirty) sCommitTick = svcGetSystemTick();
    sDirty = true;
}

void CtrBottom_Blit(const uint16_t *canvas, int x0, int x1)
{
    u16 *fb = BeginWrite(canvas, x0 == 0 && x1 == W);
    u64 t0, t1;

    sCopyTicks = sFlushTicks = 0;
    if (!fb || x0 >= x1) return;
    t0 = svcGetSystemTick();
    CopyChanged(fb, canvas, x0, x1, 0, CTR_BOTTOM_HEIGHT);
    if (x1 == W && x0 < sValidFrom[sBack]) sValidFrom[sBack] = x0;
    Wrote(x0, x1, 0, H);
    t1 = svcGetSystemTick();
    GSPGPU_FlushDataCache(fb + x0 * CTR_BOTTOM_HEIGHT, (u32)(x1 - x0) * CTR_BOTTOM_HEIGHT * sizeof(u16));
    sCopyTicks = t1 - t0;
    sFlushTicks = svcGetSystemTick() - t1;
}

void CtrBottom_BlitRect(const uint16_t *canvas, int x0, int y0, int x1, int y1)
{
    u16 *fb = BeginWrite(canvas, false);
    /* A column runs bottom-to-top, so rows [y0, y1) are one contiguous run. */
    int first = CTR_BOTTOM_HEIGHT - y1, count = y1 - y0;
    u64 t0, t1;

    sCopyTicks = sFlushTicks = 0;
    if (!fb || x0 >= x1 || count <= 0) return;
    t0 = svcGetSystemTick();
    CopyChanged(fb, canvas, x0, x1, first, count);
    Wrote(x0, x1, first, first + count);
    t1 = svcGetSystemTick();
    /* Only the columns written: [x0, x1) is one range of the framebuffer. */
    GSPGPU_FlushDataCache(fb + x0 * CTR_BOTTOM_HEIGHT, (u32)(x1 - x0) * CTR_BOTTOM_HEIGHT * sizeof(u16));
    sCopyTicks = t1 - t0;
    sFlushTicks = svcGetSystemTick() - t1;
}

/*
 * The whole canvas at level/4 of its brightness (0 black, 4 as it is), for
 * the fades. RGB565 halves and quarters with a shift and a mask, two pixels
 * to a word; nothing is allocated and nothing is drawn.
 */
void CtrBottom_BlitDim(const uint16_t *canvas, int level)
{
    u16 *fb = BeginWrite(canvas, true);
    size_t pixels = (size_t)CTR_BOTTOM_WIDTH * CTR_BOTTOM_HEIGHT;

    if (!fb) return;
    sValidFrom[sBack] = W;
    Wrote(0, W, 0, H);
    if (level >= 4)
    {
        Copy(fb, canvas, pixels);
    }
    else if (level <= 0)
    {
        memset(fb, 0, pixels * sizeof(u16));
    }
    else if (sTintOn)
    {
        /* In the light of the hour first, so a fade (the battle's way in)
         * dims the screen as it was, not brightened back to plain first. */
        for (size_t i = 0; i < pixels; ++i)
        {
            u16 v = canvas[i], half, quarter;

            v = sTintR[v >> 11] | sTintG[(v >> 5) & 63] | sTintB[v & 31];
            half = (v >> 1) & 0x7BEF;
            quarter = (v >> 2) & 0x39E7;
            fb[i] = level == 3 ? half + quarter : level == 2 ? half : quarter;
        }
    }
    else if ((((uintptr_t)canvas | (uintptr_t)fb) & 3) == 0)
    {
        const u32 *src = (const u32 *)canvas;
        u32 *dst = (u32 *)fb;

        for (size_t i = 0; i < pixels / 2; ++i)
        {
            u32 v = src[i], half = (v >> 1) & 0x7BEF7BEFu, quarter = (v >> 2) & 0x39E739E7u;

            dst[i] = level == 3 ? half + quarter : level == 2 ? half : quarter;
        }
    }
    else
    {
        for (size_t i = 0; i < pixels; ++i)
        {
            u16 v = canvas[i], half = (v >> 1) & 0x7BEF, quarter = (v >> 2) & 0x39E7;

            fb[i] = level == 3 ? half + quarter : level == 2 ? half : quarter;
        }
    }
    GSPGPU_FlushDataCache(fb, (u32)(pixels * sizeof(u16)));
}

/*
 * hns934: the whole canvas at k/16 of its brightness (0 black, 16 as it is),
 * in the light of the hour as BlitDim: the field coming in after the
 * roulette, at the level the top screen fades in at.
 */
void CtrBottom_BlitFade(const uint16_t *canvas, int k)
{
    u16 *fb;
    size_t pixels = (size_t)CTR_BOTTOM_WIDTH * CTR_BOTTOM_HEIGHT;

    if (k >= 16)
    {
        CtrBottom_BlitDim(canvas, 4);
        return;
    }
    if (k <= 0)
    {
        CtrBottom_BlitDim(canvas, 0);
        return;
    }
    fb = BeginWrite(canvas, true);
    if (!fb) return;
    sValidFrom[sBack] = W;
    Wrote(0, W, 0, H);
    /* hns940: through two byte tables (the pixel's high and low byte, each
     * channel part scaled; green's two parts summed, at most 1 below the
     * exact level). Per channel it took 11 ms a frame in Azahar's Old 3DS:
     * 57 fps through the fades. */
    {
        u16 hi[256], lo[256];

        for (unsigned b = 0; b < 256; ++b)
        {
            unsigned r = b >> 3, gHi = (b & 7) << 3, gLo = b >> 5, bl = b & 31;

            hi[b] = (u16)(((r * k >> 4) << 11) | ((gHi * k >> 4) << 5));
            lo[b] = (u16)(((gLo * k >> 4) << 5) | (bl * k >> 4));
        }
        if (sTintOn)
            for (size_t i = 0; i < pixels; ++i)
            {
                unsigned v = canvas[i];

                v = sTintRG[v >> 5] | sTintB[v & 31];
                fb[i] = (u16)(hi[v >> 8] + lo[v & 255]);
            }
        else
            for (size_t i = 0; i < pixels; ++i)
            {
                unsigned v = canvas[i];

                fb[i] = (u16)(hi[v >> 8] + lo[v & 255]);
            }
    }
    GSPGPU_FlushDataCache(fb, (u32)(pixels * sizeof(u16)));
}
