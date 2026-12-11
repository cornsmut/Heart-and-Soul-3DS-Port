/*
 * The 2D battle's info boxes at the top screen's resolution (3ds_battle_hud.h).
 *
 * Each box battle_interface.c makes is one slot here, by battler: what the
 * box shows - name and gender, level, HP numbers, the HP and EXP bars, the
 * status pill or the caught ball, the Safari Zone's balls - is told as the
 * game draws it into the box's sprites, and the slot's picture is redrawn
 * from it: the port's own art (romfs:/battle/hud.bin, gen_battle_hud.py), the
 * game's font at 1:1, and the game's own small labels ("HP", "EXP", the
 * status pills' letters, localized in the Spanish game) traced smooth at the
 * screen's 1.4x. A palette fade of the box's sprites is measured here and
 * applied by the compositor as a tint, the picture left as it is.
 *
 * Positions are those of the GBA's box, in its sprite's pixels, times
 * CTR_BATTLE_ZOOM, so the picture covers what the sprites did.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "global.h"
#include "battle.h"
#include "battle_interface.h"
#include "battle_anim.h"
#include "battle_gfx_sfx_util.h"
#include "fonts.h"
#include "palette.h"
#include "pokemon.h"
#include "sprite.h"
#include "battle_message.h"
#include "string_util.h"
#include "strings.h"
#include "constants/characters.h"

#include "3ds_battle_hud.h"
#include "3ds_log.h"
#include "3ds_video.h"
#include "3ds_platform.h"
#include "../compat/port_platform.h"

#define ART_MAGIC "EM3DHUD1"
enum
{
    ART_FRAME = 0,           /* + kind */
    ART_HP_TRACK = 8,
    ART_HP_FILL = 9,         /* + colour */
    ART_EXP_FILL = 12,
    ART_PILL = 16,           /* + status - 1 */
    ART_BALL = 21,
    ART_BOX_CAP = 24,
    ART_BOX_MIDDLE = 25,
    ART_HP_TRACK_PILL = 26,  /* painted: the bar beside a status pill (art/hud) */
    ART_COUNT = 32,
};

typedef struct
{
    int x, y, w, h;
    int inkW;                /* columns up to the last one with any ink */
    const uint32_t *pixels;  /* RGBA8 0xRRGGBBAA, straight alpha */
} Art;

/* A traced label: alpha at the screen's resolution, from (x, y) of its origin;
 * its ink's box [x0, x1) x [y0, y1) in its own pixels. */
typedef struct
{
    int x, y, w, h;
    int x0, y0, x1, y1;
    uint8_t alpha[48 * 20];
    bool made;
    uint8_t tries;  /* a trace costs ms: one that keeps failing stops (LABEL_TRIES) */
} Label;

#define LABEL_TRIES 60

typedef struct
{
    uint8_t kind, sprite, battler, bar;
    /* The templates its left half and its bar were made from (SlotAlive). */
    const struct SpriteTemplate *boxTemplate, *barTemplate;
    uint8_t name[POKEMON_NAME_LENGTH + 1];
    uint8_t gender;          /* 0 male, 1 female, 2 none */
    uint8_t level;
    int16_t hp, maxHp;
    uint8_t hpPixels, hpColour, expPixels;
    uint8_t status;
    bool ball;
    uint8_t safariBalls;
    uint8_t marks, shinyTile;   /* CTR_HUD_MARK_*, the star's box tile */
    bool gen4;               /* a Gen 4 box: only its texts drawn (ComposeGen4) */
    bool dirty;
    /* The picture's rows to draw again, [dirtyTop, dirtyBottom) (MarkRows). */
    int16_t dirtyTop, dirtyBottom;
    uint32_t signature;
} Slot;

/* The layout of each kind, in the box sprite's GBA pixels. */
typedef struct
{
    uint8_t nameX, levelRight;
    uint8_t barX, barY;
    uint8_t statusX, statusY;
    bool exp, hpText, safari, numbers;
} Layout;

static const Layout sLayouts[] = {
    [CTR_HUD_SINGLE_OPPONENT] = {8, 87, 24, 17, 8, 16, false, false, false, false},
    [CTR_HUD_SINGLE_PLAYER] = {16, 95, 32, 17, 16, 24, true, true, false, false},
    [CTR_HUD_DOUBLE_OPPONENT] = {8, 87, 24, 17, 8, 16, false, false, false, false},
    [CTR_HUD_DOUBLE_PLAYER] = {16, 95, 32, 17, 16, 16, false, false, false, true},
    [CTR_HUD_SAFARI] = {16, 0, 0, 0, 0, 0, false, false, true, false},
};

#define ZOOM CTR_BATTLE_ZOOM
#define TEXT_FG 0x424242FFu
#define TEXT_SHADOW 0xDED6B5FFu
#define TEXT_MALE 0x42CEFFFFu
#define TEXT_FEMALE 0xFF9C94FFu

static Art sArt[ART_COUNT];
static uint8_t *sArtData;
static bool sArtTried, sArtReady;
static Slot sSlots[CTR_HUD_BOXES];
static CtrHudBox sBoxes[CTR_HUD_BOXES];
static uint32_t sPixels[CTR_HUD_BOXES][CTR_HUD_W * CTR_HUD_H];
static Label sHpLabel, sExpLabel, sPills[5];
/* The rows a picture is drawn in this time (Compose): what is drawn is kept
 * to them. */
static int sRowTop = 0, sRowBottom = CTR_HUD_H;

/* ------------------------------------------------------------------------ */
/* The art                                                                  */
/* ------------------------------------------------------------------------ */

static void LoadArt(void)
{
    FILE *f;
    long size;

    if (sArtTried)
        return;
    sArtTried = true;
    f = fopen("romfs:/battle/hud.bin", "rb");
    if (!f)
    {
        CtrLog_Write(CTR_LOG_ERROR, "battle hud: battle/hud.bin missing, info boxes stay as the GBA's");
        return;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    sArtData = malloc((size_t)size);
    if (!sArtData || fread(sArtData, 1, (size_t)size, f) != (size_t)size || size < 10
        || memcmp(sArtData, ART_MAGIC, 8))
    {
        fclose(f);
        free(sArtData);
        sArtData = NULL;
        CtrLog_Write(CTR_LOG_ERROR, "battle hud: battle/hud.bin unreadable");
        return;
    }
    fclose(f);
    {
        const uint8_t *p = sArtData + 10, *end = sArtData + size;
        unsigned count = sArtData[8] | (sArtData[9] << 8);

        for (unsigned i = 0; i < count && p + 10 <= end; ++i)
        {
            unsigned id = p[0];
            int x = (int16_t)(p[2] | (p[3] << 8)), y = (int16_t)(p[4] | (p[5] << 8));
            int w = p[6] | (p[7] << 8), h = p[8] | (p[9] << 8);

            p += 10;
            if (p + (size_t)w * h * 4 > end)
                break;
            if (id < ART_COUNT && !sArt[id].pixels)
            {
                /* Bytes R, G, B, A: one aligned word each, 0xRRGGBBAA. */
                uint32_t *words = malloc((size_t)w * h * 4);
                int inkW = 0;

                if (!words)
                    break;
                for (int k = 0, col = 0; k < w * h; ++k)
                {
                    const uint8_t *c = p + k * 4;
                    words[k] = ((uint32_t)c[0] << 24) | ((uint32_t)c[1] << 16) | ((uint32_t)c[2] << 8) | c[3];
                    if (c[3] && col + 1 > inkW)
                        inkW = col + 1;
                    if (++col >= w)
                        col = 0;
                }
                sArt[id] = (Art){x, y, w, h, inkW, words};
            }
            p += (size_t)w * h * 4;
        }
    }
    free(sArtData);
    sArtData = NULL;
    sArtReady = sArt[ART_FRAME + CTR_HUD_SINGLE_OPPONENT].pixels && sArt[ART_FRAME + CTR_HUD_SINGLE_PLAYER].pixels
             && sArt[ART_HP_TRACK].pixels && sArt[ART_BOX_CAP].pixels && sArt[ART_BOX_MIDDLE].pixels;
    if (!sArtReady)
        CtrLog_Write(CTR_LOG_ERROR, "battle hud: battle/hud.bin incomplete");
}

static void MakeLabels(const uint16_t *boxTileVram);

/*
 * The art read and the labels traced on a worker of their own, started as the
 * battle's transition begins (CtrBattleHud_Warm), so neither lands in a frame:
 * read and traced as the first battle made its boxes, they were one frame of
 * 140 ms in Azahar (hud.bin's 200 KB 37 ms, the seven labels 100) - the jolt
 * entering the first battle. Whoever needs them before it is done waits for
 * it; the labels' buffers are the worker's until then.
 */
enum { WARM_NONE, WARM_RUNNING, WARM_DONE };
static volatile int sWarm = WARM_NONE;

static void WarmWorker(void *arg)
{
    uint64_t t0 = CtrPlatform_Ticks();

    (void)arg;
    LoadArt();
    if (sArtReady)
        MakeLabels(NULL);
    CtrLog_Write(CTR_LOG_VIDEO, "battle hud: art and labels ready in %.1f ms on the worker",
                 CtrPlatform_TickMs(CtrPlatform_Ticks() - t0));
    __atomic_store_n(&sWarm, WARM_DONE, __ATOMIC_RELEASE);
}

void CtrBattleHud_Warm(void)
{
    if (sWarm != WARM_NONE || (sArtTried && sHpLabel.made))
        return;
    sWarm = WARM_RUNNING;
    if (!CtrPlatform_StartThread(WarmWorker, NULL, 16 * 1024, -2))
        sWarm = WARM_NONE;
}

/* The worker's work, waited for if it is still at it. */
static void WarmWait(void)
{
    while (__atomic_load_n(&sWarm, __ATOMIC_ACQUIRE) == WARM_RUNNING)
        CtrPlatform_SleepUs(500);
}

bool CtrBattleHud_Ready(void)
{
    WarmWait();
    LoadArt();
    return sArtReady;
}

/*
 * The art read and the labels traced ahead of the first box's picture, as
 * the first battle makes its boxes (CtrBattleHud_BoxCreated), under the
 * battle's opening. Not at start-up: its 200 KB taken there left the intro
 * with 3D 0.3 ms dearer on the console (runs I-L). The EXP label, from the
 * player's box in VRAM, is traced at its first picture, small.
 */
void CtrBattleHud_Prepare(void)
{
    if (CtrBattleHud_Ready())
        MakeLabels(NULL);
}

const uint32_t *CtrBattleHud_BoxArt(bool middle, int *x, int *y, int *w, int *h)
{
    const Art *art;

    if (!CtrBattleHud_Ready())
        return NULL;
    art = &sArt[middle ? ART_BOX_MIDDLE : ART_BOX_CAP];
    *x = art->x;
    *y = art->y;
    *w = art->w;
    *h = art->h;
    return art->pixels;
}

/* ------------------------------------------------------------------------ */
/* Drawing into a picture                                                   */
/* ------------------------------------------------------------------------ */

static inline uint32_t Over(uint32_t dst, uint32_t src, unsigned coverage)
{
    unsigned sa = ((src & 0xFF) * coverage + 127) / 255, da, oa;

    if (sa == 0)
        return dst;
    da = dst & 0xFF;
    /* What the general case below gives, without its divisions (the ARM11
     * has none in hardware): over nothing, the source at its coverage; an
     * opaque source, the source. */
    if (da == 0)
        return (src & ~0xFFu) | sa;
    if (sa == 255)
        return src | 0xFF;
    oa = sa + da * (255 - sa) / 255;
    if (oa == 0)
        return 0;
    {
        /* 1 / oa as a 2^32 fraction, rounded up: the quotient below is the
         * division's for every numerator under 2^17 (checked for each oa on
         * the host). The three divisions a pixel were most of a bar's
         * redraw, done in software. */
        static uint64_t inverse[256];
        unsigned out = oa;
        uint64_t k = inverse[oa];

        if (!k)
            k = inverse[oa] = ((1ull << 32) + oa - 1) / oa;
        for (int shift = 24; shift >= 8; shift -= 8)
        {
            unsigned s = (src >> shift) & 0xFF, d = (dst >> shift) & 0xFF;
            unsigned c = (unsigned)(((uint64_t)(s * sa + d * da * (255 - sa) / 255) * k) >> 32);

            out |= (c > 255 ? 255u : c) << shift;
        }
        return out;
    }
}

/* Part [sx0, sx1) of a piece of art at (x, y) of the picture. */
static void BlitPart(uint32_t *pic, const Art *art, int x, int y, int sx0, int sx1)
{
    if (!art->pixels)
        return;
    for (int r = 0; r < art->h; ++r)
    {
        int py = y + r;

        if (py < sRowTop || py >= sRowBottom)
            continue;
        for (int c = sx0; c < sx1 && c < art->w; ++c)
        {
            int px = x + c - sx0;

            if (c < 0 || px < 0 || px >= CTR_HUD_W)
                continue;
            pic[py * CTR_HUD_W + px] = Over(pic[py * CTR_HUD_W + px], art->pixels[r * art->w + c], 255);
        }
    }
}

static void Blit(uint32_t *pic, const Art *art, int x, int y)
{
    BlitPart(pic, art, x + art->x, y + art->y, 0, art->w);
}

/* The first art over rows just cleared: over nothing, Over is the art's own
 * pixel (nothing where it is clear), so its rows are copied. */
static void BlitOverNothing(uint32_t *pic, const Art *art)
{
    int x0 = art->x, c0 = 0, c1 = art->w;

    if (!art->pixels)
        return;
    if (x0 < 0) { c0 = -x0; x0 = 0; }
    if (x0 + (c1 - c0) > CTR_HUD_W) c1 = c0 + CTR_HUD_W - x0;
    if (c1 <= c0)
        return;
    for (int r = 0; r < art->h; ++r)
    {
        int py = art->y + r;

        if (py >= sRowTop && py < sRowBottom)
        {
            uint32_t *out = pic + py * CTR_HUD_W + x0;
            const uint32_t *in = art->pixels + r * art->w + c0;

            for (int c = 0; c < c1 - c0; ++c)
                out[c] = in[c] & 0xFF ? in[c] : 0;
        }
    }
}

/*
 * A bar's fill `width` pixels long: its art is the full fill, a capsule;
 * the left end and the right end are kept, the middle shortened.
 */
static void BlitFill(uint32_t *pic, const Art *art, int x, int y, int pixels, int of)
{
    /* The game's bar of `of` pixels, `pixels` of them full, over the art's
     * inked columns: a sliver of HP still shows (at least its two ends). */
    int cap, left, right, width;

    if (!art->pixels)
        return;
    width = (art->inkW * pixels + of - 1) / of;
    if (pixels > 0 && width < 3)
        width = 3;
    if (width > art->inkW)
        width = art->inkW;
    if (width <= 0)
        return;
    cap = art->h / 2;
    left = width < cap * 2 ? width / 2 : width - cap;
    right = width - left;
    BlitPart(pic, art, x + art->x, y + art->y, 0, left);
    BlitPart(pic, art, x + art->x + left, y + art->y, art->inkW - right, art->inkW);
}

/* A traced label, coloured by a gradient from top to bottom. */
static void BlitLabel(uint32_t *pic, const Label *label, int x, int y, uint32_t top, uint32_t bottom)
{
    if (!label->made)
        return;
    for (int r = 0; r < label->h; ++r)
    {
        float t = label->h > 1 ? (float)r / (label->h - 1) : 0;
        uint32_t colour = 0xFF;

        if (y + label->y + r < sRowTop || y + label->y + r >= sRowBottom)
            continue;

        for (int shift = 24; shift >= 8; shift -= 8)
        {
            float a = (top >> shift) & 0xFF, b = (bottom >> shift) & 0xFF;

            colour |= (uint32_t)(a + (b - a) * t + 0.5f) << shift;
        }
        for (int c = 0; c < label->w; ++c)
        {
            int px = x + label->x + c, py = y + label->y + r;
            unsigned a = label->alpha[r * label->w + c];

            if (a && px >= 0 && py >= sRowTop && px < CTR_HUD_W && py < sRowBottom)
                pic[py * CTR_HUD_W + px] = Over(pic[py * CTR_HUD_W + px], colour, a);
        }
    }
}

/* A traced label with its ink centred on (cx, cy) of the picture. */
static void BlitLabelCentred(uint32_t *pic, const Label *label, float cx, float cy, uint32_t top, uint32_t bottom)
{
    if (!label->made)
        return;
    BlitLabel(pic, label, (int)lroundf(cx - (label->x0 + label->x1) / 2.0f) - label->x,
              (int)lroundf(cy - (label->y0 + label->y1) / 2.0f) - label->y, top, bottom);
}

/*
 * The game's small labels traced smooth: the bits of a GBA mask (w x h, at
 * most 24 x 8) drawn 7 to a GBA pixel, blurred, cut at half and filtered
 * down by 5 - the screen's 1.4 - with two screen pixels of margin.
 */
/* Drawn TRACE_K to a GBA pixel and filtered down by TRACE_D: CTR_BATTLE_ZOOM
 * as N/D, doubled at 5/3 so the blur has room. */
#if CTR_BATTLE_ZOOM_NUM == 7 && CTR_BATTLE_ZOOM_DEN == 5
#define TRACE_K 7
#define TRACE_D 5
#define TRACE_RADIUS 6
#else
#define TRACE_K (2 * CTR_BATTLE_ZOOM_NUM)
#define TRACE_D (2 * CTR_BATTLE_ZOOM_DEN)
#define TRACE_RADIUS (6 * TRACE_K / 7)
#endif
#define TRACE_PAD (2 * TRACE_D)
static void Trace(Label *label, const uint8_t *bits, int w, int h)
{
    static float canvas[(24 * TRACE_K + 2 * TRACE_PAD) * (8 * TRACE_K + 2 * TRACE_PAD)];
    static float blurred[(24 * TRACE_K + 2 * TRACE_PAD) * (8 * TRACE_K + 2 * TRACE_PAD)];
    static float kernel[2 * TRACE_RADIUS + 1];
    static bool kernelMade;
    int cw = w * TRACE_K + 2 * TRACE_PAD, ch = h * TRACE_K + 2 * TRACE_PAD;

    label->made = false;
    if (label->tries < 255)
        ++label->tries;
    if (w > 24 || h > 8)
        return;
    if (!kernelMade)
    {
        float sum = 0;

        for (int i = -TRACE_RADIUS; i <= TRACE_RADIUS; ++i)
            sum += kernel[i + TRACE_RADIUS] = expf(-(float)(i * i) / (2 * (2.2f * TRACE_K / 7) * (2.2f * TRACE_K / 7)));
        for (int i = 0; i <= 2 * TRACE_RADIUS; ++i)
            kernel[i] /= sum;
        kernelMade = true;
    }
    /* The canvas is the mask's rows each TRACE_K times over, and empty rows
     * round them: blurred across once per mask row, then copied. */
    for (int y = 0; y < ch; ++y)
    {
        int gy = y - TRACE_PAD;
        bool ink = gy >= 0 && gy < h * TRACE_K;

        if (ink && (gy % TRACE_K) != 0)
        {
            memcpy(&blurred[y * cw], &blurred[(y - 1) * cw], (size_t)cw * sizeof(float));
            continue;
        }
        for (int x = 0; x < cw; ++x)
        {
            int gx = x - TRACE_PAD;

            canvas[x] = ink && gx >= 0 && gx < w * TRACE_K && bits[(gy / TRACE_K) * w + gx / TRACE_K] ? 1.0f : 0.0f;
        }
        for (int x = 0; x < cw; ++x)
        {
            float v = 0;

            if (ink)
                for (int i = -TRACE_RADIUS; i <= TRACE_RADIUS; ++i)
                    if (x + i >= 0 && x + i < cw)
                        v += canvas[x + i] * kernel[i + TRACE_RADIUS];
            blurred[y * cw + x] = v;
        }
    }
    for (int y = 0; y < ch; ++y)
        for (int x = 0; x < cw; ++x)
        {
            float v = 0;

            for (int i = -TRACE_RADIUS; i <= TRACE_RADIUS; ++i)
                if (y + i >= 0 && y + i < ch)
                    v += blurred[(y + i) * cw + x] * kernel[i + TRACE_RADIUS];
            canvas[y * cw + x] = v >= 0.5f ? 1.0f : 0.0f;
        }
    label->w = cw / TRACE_D;
    label->h = ch / TRACE_D;
    label->x = -TRACE_PAD / TRACE_D;
    label->y = -TRACE_PAD / TRACE_D;
    for (int y = 0; y < label->h; ++y)
        for (int x = 0; x < label->w; ++x)
        {
            float v = 0;

            for (int j = 0; j < TRACE_D; ++j)
                for (int i = 0; i < TRACE_D; ++i)
                    v += canvas[(y * TRACE_D + j) * cw + x * TRACE_D + i];
            label->alpha[y * label->w + x] = (uint8_t)(v * 255 / (TRACE_D * TRACE_D) + 0.5f);
        }
    label->x0 = label->w;
    label->y0 = label->h;
    label->x1 = label->y1 = 0;
    for (int y = 0; y < label->h; ++y)
        for (int x = 0; x < label->w; ++x)
            if (label->alpha[y * label->w + x] >= 64)
            {
                if (x < label->x0) label->x0 = x;
                if (y < label->y0) label->y0 = y;
                if (x + 1 > label->x1) label->x1 = x + 1;
                if (y + 1 > label->y1) label->y1 = y + 1;
            }
    label->made = label->x1 > label->x0;
}

/* A pixel of 4bpp tile data (8x8, two pixels a byte, the left one low). */
static unsigned TilePixel(const uint8_t *tile, int x, int y)
{
    uint8_t b = tile[y * 4 + x / 2];

    return x & 1 ? b >> 4 : b & 15;
}

/* The game's labels, from its own graphics, once. */
static void MakeLabels(const uint16_t *boxTileVram)
{
    uint8_t bits[24 * 8];

    if (!sHpLabel.made && sHpLabel.tries < LABEL_TRIES)
    {
        /* "HP" (Spanish "PS"): the bar's first two tiles, its orange colours. */
        const uint8_t *h = CtrBattleHud_ElementGfx(1), *p = CtrBattleHud_ElementGfx(2);

        for (int y = 0; y < 8; ++y)
            for (int x = 0; x < 16; ++x)
            {
                unsigned v = TilePixel(x < 8 ? h : p, x & 7, y);

                bits[y * 16 + x] = v >= 7 && v <= 9;
            }
        Trace(&sHpLabel, bits, 16, 8);
    }
    for (unsigned s = 0; s < 5; ++s)
    {
        /* A pill's letters: the light colour inside its first 20 columns. */
        static const uint8_t elements[5] = {21, 24, 27, 30, 33};   /* PSN PRZ SLP FRZ BRN, battler 0 */

        if (sPills[s].made || sPills[s].tries >= LABEL_TRIES)
            continue;
        memset(bits, 0, sizeof(bits));
        for (int y = 1; y < 7; ++y)
            for (int x = 1; x < 19; ++x)
                bits[y * 24 + x] = TilePixel(CtrBattleHud_ElementGfx(elements[s] + x / 8), x & 7, y) == 2;
        Trace(&sPills[s], bits, 24, 8);
    }
    if (!sExpLabel.made && sExpLabel.tries < LABEL_TRIES && boxTileVram)
    {
        /* "EXP": the player's box, row 4 of its tiles, columns 2 and 3,
         * lines 2-4 - the label's olive top and yellow letters. */
        memset(bits, 0, sizeof(bits));
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 16; ++x)
            {
                const uint8_t *tile = (const uint8_t *)boxTileVram + (34 + x / 8) * 32;
                unsigned v = TilePixel(tile, x & 7, y + 2);

                bits[y * 16 + x] = (v == 4 || v == 9) && x >= 1 && x <= 12;
            }
        Trace(&sExpLabel, bits, 16, 3);
    }
}

/* ------------------------------------------------------------------------ */
/* Text: the game's normal font, 1:1                                        */
/* ------------------------------------------------------------------------ */

static const u16 *FontGlyphs(void)
{
    const void *resolved = Port_ResolveFontPointer(gFontNormalLatinGlyphs);

    if (resolved == (const void *)gFontNormalLatinGlyphs)
        resolved = Port_ResolveAssetPointer(gFontNormalLatinGlyphs);
    return resolved;
}

static int GlyphWidth(unsigned glyph)
{
    return gFontNormalLatinGlyphWidths[glyph];
}

/* A game string's next glyph, past its control codes; -1 at its end. */
static int NextGlyph(const uint8_t **str)
{
    for (;;)
    {
        uint8_t c = *(*str)++;

        switch (c)
        {
        case EOS:
            --*str;
            return -1;
        case EXT_CTRL_CODE_BEGIN:
            if (**str == EOS)
                return -1;
            *str += GetExtCtrlCodeLength(**str);
            break;
        case PLACEHOLDER_BEGIN:
        case CHAR_DYNAMIC:
        case CHAR_KEYPAD_ICON:
            if (**str != EOS)
                ++*str;
            break;
        case CHAR_EXTRA_SYMBOL:
            if (**str == EOS)
                return -1;
            ++*str;
            break;
        case CHAR_NEWLINE:
        case CHAR_PROMPT_SCROLL:
        case CHAR_PROMPT_CLEAR:
            break;
        default:
            return c;
        }
    }
}

static int TextWidth(const uint8_t *str)
{
    int width = 0;

    for (int g; (g = NextGlyph(&str)) >= 0;)
        width += GlyphWidth(g);
    return width;
}

static int DrawGlyph(uint32_t *pic, const u16 *glyphs, unsigned glyph, int x, int y, uint32_t fg, uint32_t shadow)
{
    int width = GlyphWidth(glyph);

    for (int row = 0; row < 16; ++row)
        for (int half = 0; half < 2 && half * 8 < width; ++half)
        {
            u16 bits = glyphs[glyph * 0x20 + (row >= 8 ? 0x10 : 0) + half * 8 + (row & 7)];

            if (!bits)
                continue;
            for (int k = 0; k < 8 && half * 8 + k < width; ++k)
            {
                uint8_t byte = k < 4 ? bits >> 8 : bits & 0xFF;
                unsigned v = (byte >> (6 - 2 * (k & 3))) & 3;
                int px = x + half * 8 + k, py = y + row;

                if ((v == 1 || v == 2) && px >= 0 && py >= sRowTop && px < CTR_HUD_W && py < sRowBottom)
                    pic[py * CTR_HUD_W + x + half * 8 + k] = v == 1 ? fg : shadow;
            }
        }
    return width;
}

/* The texts' shadow: the Gen 4 boxes' own (ComposeGen4). */
static uint32_t sTextShadow = TEXT_SHADOW;

static int DrawText(uint32_t *pic, const uint8_t *str, int x, int y, uint32_t fg)
{
    const u16 *glyphs;

    /* Outside the rows being drawn again (Compose): only where it ends. */
    if (y + 16 <= sRowTop || y >= sRowBottom)
        return x + TextWidth(str);
    glyphs = FontGlyphs();

    if (!glyphs)
        return x;
    for (int g; (g = NextGlyph(&str)) >= 0;)
        x += DrawGlyph(pic, glyphs, g, x, y, fg, sTextShadow);
    return x;
}

static void DrawTextRight(uint32_t *pic, const uint8_t *str, int right, int y)
{
    DrawText(pic, str, right - TextWidth(str), y, TEXT_FG);
}

static void DrawTextRightIn(uint32_t *pic, const uint8_t *str, int right, int y, uint32_t fg)
{
    DrawText(pic, str, right - TextWidth(str), y, fg);
}

/* A number in the game's characters; returns the end of the string. */
static uint8_t *Digits(uint8_t *out, int value)
{
    char digits[8];
    int n = snprintf(digits, sizeof(digits), "%d", value < 0 ? 0 : value);

    for (int i = 0; i < n; ++i)
        *out++ = CHAR_0 + (digits[i] - '0');
    *out = EOS;
    return out;
}

/* ------------------------------------------------------------------------ */
/* A box's picture                                                          */
/* ------------------------------------------------------------------------ */

static int Px(float gba)
{
    return (int)lroundf(gba * ZOOM);
}

/*
 * A GBA 8x8 tile magnified smoothly at (x, y): each screen pixel the share of
 * its 4x4 samples on the tile's opaque pixels, in their colours (palette
 * `paletteNum` of the sprites, unfaded: the compositor tints the picture).
 */
static void DrawTileSmooth(uint32_t *pic, const uint8_t *tile, unsigned paletteNum, int x, int y)
{
    const u16 *palette = gPlttBufferUnfaded + 0x100 + paletteNum * 16;
    int size = (int)ceilf(8 * ZOOM);

    for (int py = 0; py < size; ++py)
    {
        if (y + py < sRowTop || y + py >= sRowBottom)
            continue;
        for (int px = 0; px < size; ++px)
        {
            unsigned r = 0, g = 0, b = 0, n = 0;

            if (x + px < 0 || x + px >= CTR_HUD_W)
                continue;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx)
                {
                    int tx = (int)((px + (sx + 0.5f) / 4) / ZOOM), ty = (int)((py + (sy + 0.5f) / 4) / ZOOM);
                    unsigned index = tx < 8 && ty < 8 ? TilePixel(tile, tx, ty) : 0;

                    if (index)
                    {
                        u16 c = palette[index];

                        r += (c & 31) * 255 / 31;
                        g += ((c >> 5) & 31) * 255 / 31;
                        b += ((c >> 10) & 31) * 255 / 31;
                        ++n;
                    }
                }
            if (n)
                pic[(y + py) * CTR_HUD_W + x + px] = Over(pic[(y + py) * CTR_HUD_W + x + px],
                                                          (r / n) << 24 | (g / n) << 16 | (b / n) << 8 | 0xFF,
                                                          n * 255 / 16);
        }
    }
}

/* The fade the box's palette is under: strength 0..1 towards a colour. */
static uint32_t FadeOf(const Slot *slot, float *strength, uint32_t *colour)
{
    const struct Sprite *sprite = &gSprites[slot->sprite];
    unsigned base = 0x100 + sprite->oam.paletteNum * 16;
    /* The panel's cream and the outline's dark green, far apart in every channel. */
    u16 u2 = gPlttBufferUnfaded[base + 2], u7 = gPlttBufferUnfaded[base + 7];
    u16 f2 = gPlttBufferFaded[base + 2], f7 = gPlttBufferFaded[base + 7];
    float k = 0;
    int best = 0;

    *strength = 0;
    *colour = 0;
    for (int ch = 0; ch < 3; ++ch)
    {
        int a = (u2 >> (ch * 5)) & 31, b = (u7 >> (ch * 5)) & 31;
        int d = a > b ? a - b : b - a;

        if (d > best)
        {
            int fa = (f2 >> (ch * 5)) & 31, fb = (f7 >> (ch * 5)) & 31;

            best = d;
            k = 1.0f - (float)(fa - fb) / (float)(a - b);
        }
    }
    /* A fast fade (BeginFastPaletteFade, the end of a battle) does not mix:
     * it takes the same steps off every channel, or adds them, so the two
     * colours keep their distance and the mix above reads no fade - the
     * boxes stayed lit while the rest went black (hardware, 2026-11-17).
     * Read it from how far the panel's cream has gone towards black, or the
     * outline's green towards white. */
    if ((best == 0 || k < 0.02f) && f2 != u2)
    {
        int ub = 0, fb = 0, uw = 31, fw = 31;

        for (int ch = 0; ch < 3; ++ch)
        {
            int a = (u2 >> (ch * 5)) & 31, f = (f2 >> (ch * 5)) & 31;
            int a7 = (u7 >> (ch * 5)) & 31, f7c = (f7 >> (ch * 5)) & 31;

            if (a > ub) { ub = a; fb = f; }
            if (a7 < uw) { uw = a7; fw = f7c; }
        }
        if (fb < ub && ub > 0)
        {
            *strength = 1.0f - (float)fb / (float)ub;
            *colour = 0;
        }
        else if (fw > uw && uw < 31)
        {
            *strength = (float)(fw - uw) / (float)(31 - uw);
            *colour = 0xFFFFFF00u;
        }
        if (*strength > 1) *strength = 1;
        return (uint32_t)u2 << 16 | f2;
    }
    if (best == 0 || k < 0.02f)
        return (uint32_t)u2 << 16 | f2;
    if (k > 1)
        k = 1;
    *strength = k;
    {
        uint32_t rgb = 0;

        for (int ch = 0; ch < 3; ++ch)
        {
            float u = (u2 >> (ch * 5)) & 31, f = (f2 >> (ch * 5)) & 31;
            float t = (f - u * (1 - k)) / k;
            int v = (int)(t * 255 / 31 + 0.5f);

            v = v < 0 ? 0 : v > 255 ? 255 : v;
            rgb |= (uint32_t)v << (24 - ch * 8);
        }
        *colour = rgb;
    }
    return (uint32_t)u2 << 16 | f2;
}

/* Colour `index` of the box's sprite palette, unfaded (the compositor tints). */
static uint32_t BoxColour(const Slot *slot, unsigned index)
{
    u16 c = gPlttBufferUnfaded[0x100 + gSprites[slot->sprite].oam.paletteNum * 16 + index];

    return (uint32_t)((c & 31) * 255 / 31) << 24 | (uint32_t)(((c >> 5) & 31) * 255 / 31) << 16
         | (uint32_t)(((c >> 10) & 31) * 255 / 31) << 8 | 0xFF;
}

/* A rectangle of the box, GBA pixels [x0, x1) x [y0, y1), filled. */
static void FillBox(uint32_t *pic, float x0, float y0, float x1, float y1, uint32_t colour)
{
    int sx0 = Px(x0), sx1 = Px(x1), sy0 = Px(y0), sy1 = Px(y1);

    if (sy0 < sRowTop) sy0 = sRowTop;
    if (sy1 > sRowBottom) sy1 = sRowBottom;
    if (sx1 > CTR_HUD_W) sx1 = CTR_HUD_W;
    for (int y = sy0; y < sy1; ++y)
        for (int x = sx0 < 0 ? 0 : sx0; x < sx1; ++x)
            pic[y * CTR_HUD_W + x] = colour;
}

/*
 * Heart & Soul's Gen 4 boxes: their art is the game's sprites, drawn as they
 * are; the picture covers only where the game prints its texts - the name
 * and level (box lines 5-15, its colour 2, as the game's text window fills
 * them) and the singles player's HP (lines 24-31, colour 3) - and draws them
 * in the game's normal font at the screen's resolution, the level as "Lv"
 * (the Gen 3 boxes' symbol: the Gen 4 boxes' own came out like an "m").
 * Places from battle_interface.c's Gen 4 branches: the name from box x 16
 * (the player's) or 8 to the level's 24 pixels, from x 72 or 64.
 */
static void ComposeGen4(Slot *slot, uint32_t *pic)
{
    const Layout *layout = &sLayouts[slot->kind];
    bool player = slot->kind == CTR_HUD_SINGLE_PLAYER || slot->kind == CTR_HUD_DOUBLE_PLAYER;
    float nameX = player ? 16 : 8, levelEnd = player ? 96 : 88;
    uint32_t panel = BoxColour(slot, 2), fg = BoxColour(slot, 1);
    int y = Px(7) - 3;
    uint8_t text[16];

    FillBox(pic, nameX, 5, levelEnd, 16, panel);
    sTextShadow = BoxColour(slot, 3);
    {
        int x = DrawText(pic, slot->name, Px(nameX), y, fg);

        if (slot->gender == 0)
            DrawGlyph(pic, FontGlyphs(), CHAR_MALE, x, y, TEXT_MALE, sTextShadow);
        else if (slot->gender == 1)
            DrawGlyph(pic, FontGlyphs(), CHAR_FEMALE, x, y, TEXT_FEMALE, sTextShadow);
    }
    text[0] = CHAR_LV;
    Digits(text + 1, slot->level);
    DrawTextRightIn(pic, text, Px(levelEnd - 0.5f), y, fg);
    if (layout->hpText)
    {
        uint8_t *p;

        FillBox(pic, slot->maxHp >= 1000 ? 40 : 48, 24, 96, 32, BoxColour(slot, 3));
        sTextShadow = BoxColour(slot, 4);
        p = Digits(text, slot->hp);
        *p++ = CHAR_SLASH;
        Digits(p, slot->maxHp);
        DrawTextRightIn(pic, text, Px(95.5f), Px(24) - 3, fg);
    }
    sTextShadow = TEXT_SHADOW;
}

/*
 * The picture, rows [top, bottom) of it: everything is drawn as for the whole
 * picture, kept to those rows. A bar going down draws its own rows again, a
 * fifth of the picture: the whole of it was drawn and uploaded every frame of
 * the slide, 3 ms a box in Azahar.
 */
static void Compose(int index, int top, int bottom)
{
    Slot *slot = &sSlots[index];
    const Layout *layout = &sLayouts[slot->kind];
    uint32_t *pic = sPixels[index];
    int barX = Px(layout->barX), barY = Px(layout->barY);
    bool numbers = layout->numbers && gBattleSpritesDataPtr
                && gBattleSpritesDataPtr->battlerData[slot->battler].hpNumbersNoBars;

    sRowTop = top < 0 ? 0 : top;
    sRowBottom = bottom > CTR_HUD_H ? CTR_HUD_H : bottom;
    if (sRowTop >= sRowBottom)
    {
        sRowTop = 0;
        sRowBottom = CTR_HUD_H;
        return;
    }
    memset(pic + sRowTop * CTR_HUD_W, 0, (size_t)(sRowBottom - sRowTop) * CTR_HUD_W * sizeof(pic[0]));
    if (slot->gen4)
    {
        ComposeGen4(slot, pic);
        sRowTop = 0;
        sRowBottom = CTR_HUD_H;
        return;
    }
    /* The EXP label is only on the player's singles box. */
    MakeLabels(slot->kind == CTR_HUD_SINGLE_PLAYER
               ? (const uint16_t *)(OBJ_VRAM0 + gSprites[slot->sprite].oam.tileNum * TILE_SIZE_4BPP) : NULL);
    BlitOverNothing(pic, &sArt[ART_FRAME + slot->kind]);

    if (!layout->safari)
    {
        if (numbers)
        {
            /* The doubles' HP numbers, in place of the bar (SwapHpBarsWithHpText). */
            uint8_t text[16], *p = Digits(text, slot->hp);

            *p++ = CHAR_SLASH;
            Digits(p, slot->maxHp);
            DrawTextRight(pic, text, barX + Px(64), barY - 5);
        }
        else
        {
            const Art *fill = &sArt[ART_HP_FILL + (slot->hpColour > 2 ? 0 : slot->hpColour)];

            /* With a pill in the HP label's place the game leaves the bar's
             * first tile empty (the box's white shows) and makes its second
             * the bar's white-edged end (UpdateStatusIconInHealthbox): the
             * box as it was there before the bar, kept to put back. */
            bool pillEnd = slot->status != CTR_HUD_STATUS_NONE && slot->kind != CTR_HUD_SINGLE_PLAYER;
            enum { END_W = 16 * 3, END_H = 8 * 3 };
            static uint32_t sEnd[END_W * END_H];
            /* Up to the bar's own white end, which the HUD's art draws at
             * GBA x 13 (its dark label end is what goes): the game's bar
             * end tile there (HEALTHBOX_GFX_65), drawn over it too, stood
             * apart from the art's bar as a little bracket (hardware,
             * 2026-11-19). The art's rows are 9 lines, all taken. */
            int endW = (int)(13 * ZOOM), endH = (int)ceilf(9 * ZOOM);

            if (endW > END_W) endW = END_W;
            if (endH > END_H) endH = END_H;
            /* A bar painted by hand for beside the pill (art/hud/hp_bar_pill):
             * it, transparent where the box shows, in place of the cut one. */
            const Art *pillTrack = pillEnd && sArt[ART_HP_TRACK_PILL].pixels ? &sArt[ART_HP_TRACK_PILL] : NULL;

            if (pillTrack)
                pillEnd = false;
            if (pillEnd)
                for (int y = 0; y < endH; ++y)
                    for (int x = 0; x < endW; ++x)
                        sEnd[y * END_W + x] = barX + x >= 0 && barX + x < CTR_HUD_W && barY + y >= 0 && barY + y < CTR_HUD_H
                                            ? pic[(barY + y) * CTR_HUD_W + barX + x] : 0;
            Blit(pic, pillTrack ? pillTrack : &sArt[ART_HP_TRACK], barX, barY);
            BlitFill(pic, fill, barX, barY, slot->hpPixels, 48);
            if (pillEnd)
                for (int y = 0; y < endH; ++y)
                    for (int x = 0; x < endW; ++x)
                        if (barX + x >= 0 && barX + x < CTR_HUD_W && barY + y >= sRowTop && barY + y < sRowBottom)
                            pic[(barY + y) * CTR_HUD_W + barX + x] = sEnd[y * END_W + x];
            /* The "HP" label, but where a status pill takes its place. */
            if (slot->status == CTR_HUD_STATUS_NONE || slot->kind == CTR_HUD_SINGLE_PLAYER)
                /* Centred in the bar's dark left end: GBA x 0-15, y 0-6 of the bar. */
                BlitLabelCentred(pic, &sHpLabel, barX + 7.5f * ZOOM, barY + 3.0f * ZOOM, 0xFFC48CFF, 0xE26254FF);
        }
        if (slot->status != CTR_HUD_STATUS_NONE && slot->status <= CTR_HUD_STATUS_BRN)
        {
            int x = Px(layout->statusX), y = Px(layout->statusY);

            Blit(pic, &sArt[ART_PILL + slot->status - 1], x, y);
            /* The letters centred on the pill (GBA 20 x 8). */
            BlitLabelCentred(pic, &sPills[slot->status - 1], x + 10 * ZOOM, y + 4 * ZOOM, 0xFFFFF6FF, 0xF0ECD6FF);
        }
        else if (slot->ball)
            Blit(pic, &sArt[ART_BALL], Px(layout->statusX), Px(layout->statusY));
        else if (slot->marks & CTR_HUD_MARK_FIRST)
            DrawTileSmooth(pic, (const uint8_t *)(OBJ_VRAM0 + (gSprites[slot->bar].oam.tileNum + 8) * TILE_SIZE_4BPP),
                           gSprites[slot->bar].oam.paletteNum, Px(layout->statusX), Px(layout->statusY));
        /* The star where the game puts it, box tile 17 or 18: row 2, columns 1-2. */
        if ((slot->marks & CTR_HUD_MARK_SHINY) && slot->status == CTR_HUD_STATUS_NONE)
            DrawTileSmooth(pic, (const uint8_t *)(OBJ_VRAM0 + (gSprites[slot->sprite].oam.tileNum + slot->shinyTile) * TILE_SIZE_4BPP),
                           gSprites[slot->sprite].oam.paletteNum, Px((slot->shinyTile & 7) * 8), Px((slot->shinyTile / 8) * 8));
    }
    if (layout->exp)
    {
        const Art *fill = &sArt[ART_EXP_FILL];

        BlitLabel(pic, &sExpLabel, Px(16), Px(34), 0xFFF478FF, 0xE6B400FF);
        BlitFill(pic, fill, 0, 0, slot->expPixels, 64);
    }

    /* The texts: the GBA's glyph tops are on its line 7, the font's on its line 3. */
    {
        int y = Px(7) - 3;

        if (layout->safari)
        {
            uint8_t text[24], *p;

            DrawText(pic, gText_SafariBalls, Px(layout->nameX), y, TEXT_FG);
            p = (uint8_t *)StringCopy(text, gText_SafariBallLeft);
            Digits(p, slot->safariBalls);
            DrawTextRight(pic, text, Px(95.5f), Px(23) - 3);
        }
        else
        {
            uint8_t text[16];
            int x = DrawText(pic, slot->name, Px(layout->nameX), y, TEXT_FG);

            if (slot->gender == 0)
                DrawGlyph(pic, FontGlyphs(), CHAR_MALE, x, y, TEXT_MALE, TEXT_SHADOW);
            else if (slot->gender == 1)
                DrawGlyph(pic, FontGlyphs(), CHAR_FEMALE, x, y, TEXT_FEMALE, TEXT_SHADOW);
            text[0] = CHAR_LV;
            Digits(text + 1, slot->level);
            DrawTextRight(pic, text, Px(layout->levelRight + 0.5f), y);
            if (layout->hpText)
            {
                uint8_t *p = Digits(text, slot->hp);

                *p++ = CHAR_SLASH;
                Digits(p, slot->maxHp);
                DrawTextRight(pic, text, Px(96.5f), Px(24) - 3);
            }
        }
    }
    sRowTop = 0;
    sRowBottom = CTR_HUD_H;
}

/* Rows [top, bottom) of the slot's picture to draw again. */
static void MarkRows(Slot *slot, int top, int bottom)
{
    if (!slot->dirty)
    {
        slot->dirtyTop = (int16_t)top;
        slot->dirtyBottom = (int16_t)bottom;
    }
    else
    {
        if (top < slot->dirtyTop) slot->dirtyTop = (int16_t)top;
        if (bottom > slot->dirtyBottom) slot->dirtyBottom = (int16_t)bottom;
    }
    slot->dirty = true;
}

static void MarkAll(Slot *slot)
{
    MarkRows(slot, 0, CTR_HUD_H);
}

/* The rows a piece of art Blit puts at y of the picture covers. */
static void MarkArt(Slot *slot, const Art *art, int y)
{
    if (art->pixels)
        MarkRows(slot, y + art->y - 1, y + art->y + art->h + 1);
}

/* A line of text at y (DrawText): its glyphs' 16 rows. */
static void MarkText(Slot *slot, int y)
{
    MarkRows(slot, y - 1, y + 17);
}

/* ------------------------------------------------------------------------ */
/* What the game tells                                                      */
/* ------------------------------------------------------------------------ */

static Slot *SlotOf(unsigned char healthboxSpriteId)
{
    for (int i = 0; i < CTR_HUD_BOXES; ++i)
        if (sBoxes[i].used && sSlots[i].sprite == healthboxSpriteId)
            return &sSlots[i];
    return NULL;
}

void CtrBattleHud_BoxCreated(unsigned char healthboxSpriteId, unsigned char battler, unsigned char kind)
{
    const struct Sprite *left = &gSprites[healthboxSpriteId];
    Slot *slot;
    CtrHudBox *box;

    if (battler >= CTR_HUD_BOXES)
        return;
    /* The first box of a battle: the last battle's are gone. */
    if (battler == 0)
    {
        CtrBattleHud_Clear();
        CtrBattleHud_Prepare();
    }
    slot = &sSlots[battler];
    box = &sBoxes[battler];
    memset(slot, 0, sizeof(*slot));
    slot->kind = kind;
    slot->sprite = healthboxSpriteId;
    slot->boxTemplate = left->template;
    slot->battler = battler;
    slot->name[0] = EOS;
    slot->gender = 2;
    slot->gen4 = UseGen4BattleUI() && kind != CTR_HUD_SAFARI;
    MarkAll(slot);
    box->used = true;
    box->overlay = slot->gen4;
    box->boxTile = left->oam.tileNum;
    box->boxTiles = (kind == CTR_HUD_SINGLE_PLAYER || kind == CTR_HUD_SINGLE_OPPONENT || kind == CTR_HUD_SAFARI) ? 128 : 64;
    if (kind == CTR_HUD_SAFARI)
    {
        box->barTile = 0;
        box->barTiles = 0;
    }
    else
    {
        slot->bar = (uint8_t)left->data[5];  /* hMain_HealthBarSpriteId */
        slot->barTemplate = gSprites[slot->bar].template;
        box->barTile = gSprites[slot->bar].oam.tileNum;
        box->barTiles = (kind == CTR_HUD_SINGLE_OPPONENT || kind == CTR_HUD_DOUBLE_OPPONENT) ? 9 : 8;
    }
    box->rightTile = left->oam.affineParam < MAX_SPRITES ? gSprites[left->oam.affineParam].oam.tileNum : box->boxTile;
    box->pixels = sPixels[battler];
    box->changedTop = 0;
    box->changedBottom = CTR_HUD_H;
    box->version++;
}

void CtrBattleHud_SetName(unsigned char id, const unsigned char *name, unsigned char gender)
{
    Slot *slot = SlotOf(id);

    if (!slot)
        return;
    StringCopyN(slot->name, name, POKEMON_NAME_LENGTH);
    slot->name[POKEMON_NAME_LENGTH] = EOS;
    slot->gender = gender == MON_MALE ? 0 : gender == MON_FEMALE ? 1 : 2;
    MarkAll(slot);
}

void CtrBattleHud_SetLevel(unsigned char id, unsigned char level)
{
    Slot *slot = SlotOf(id);

    if (slot && slot->level != level)
    {
        slot->level = level;
        MarkAll(slot);
    }
}

void CtrBattleHud_SetHp(unsigned char id, short value, bool max)
{
    Slot *slot = SlotOf(id);

    if (!slot)
        return;
    /* Dirty only on a change: each recompose clears and redraws the box. */
    int16_t *field = max ? &slot->maxHp : &slot->hp;

    if (*field != value)
    {
        const Layout *layout = &sLayouts[slot->kind];

        *field = value;
        /* Only the boxes that show it: the singles player's numbers, the
         * doubles' in place of the bar. The opponent's were a whole picture
         * drawn and uploaded for nothing, every frame of its bar's slide. */
        if (layout->hpText)
            MarkText(slot, Px(24) - 3);
        if (layout->numbers)
            MarkText(slot, Px(layout->barY) - 5);
    }
}

void CtrBattleHud_SetBar(unsigned char id, bool exp, unsigned char pixels, unsigned char colour)
{
    Slot *slot = SlotOf(id);

    if (!slot)
        return;
    if (exp)
    {
        if (slot->expPixels != pixels)
            MarkArt(slot, &sArt[ART_EXP_FILL], 0);
        slot->expPixels = pixels;
    }
    else
    {
        if (slot->hpPixels != pixels || slot->hpColour != colour)
        {
            int barY = Px(sLayouts[slot->kind].barY);

            MarkArt(slot, &sArt[ART_HP_TRACK], barY);
            for (unsigned c = 0; c < 3; ++c)
                MarkArt(slot, &sArt[ART_HP_FILL + c], barY);
        }
        slot->hpPixels = pixels;
        slot->hpColour = colour;
    }
}

void CtrBattleHud_SetStatus(unsigned char id, unsigned char status)
{
    Slot *slot = SlotOf(id);

    if (slot && slot->status != status)
    {
        slot->status = status;
        MarkAll(slot);
    }
}

void CtrBattleHud_SetBall(unsigned char id, bool shown)
{
    Slot *slot = SlotOf(id);

    if (slot && slot->ball != shown)
    {
        slot->ball = shown;
        MarkAll(slot);
    }
}

void CtrBattleHud_SetMark(unsigned char id, unsigned char mark, bool shown, unsigned char tile)
{
    Slot *slot = SlotOf(id);
    uint8_t marks;

    if (!slot)
        return;
    marks = shown ? slot->marks | mark : slot->marks & ~mark;
    if (marks != slot->marks || (shown && mark == CTR_HUD_MARK_SHINY && slot->shinyTile != tile))
    {
        slot->marks = marks;
        if (mark == CTR_HUD_MARK_SHINY && shown)
            slot->shinyTile = tile;
        MarkAll(slot);
    }
}

void CtrBattleHud_SetSafariBalls(unsigned char id, unsigned char balls)
{
    Slot *slot = SlotOf(id);

    if (slot && slot->safariBalls != balls)
    {
        slot->safariBalls = balls;
        MarkAll(slot);
    }
}

/*
 * The player's trainer, while the text box slides in under it (a battle over
 * the voxel world, 3ds_video.c BoxFrame): moved down with the box, `lift` GBA
 * pixels, so the bottom edge of its picture - the box's to cover - never shows.
 * Its y2 only: the intro's slide across is the game's. Only the trainer's own
 * picture (the battler's sprite, still the trainer before anything is sent
 * out), and only while y2 is what this put there; 0 lets it go.
 *
 * The lift is always even. When the slide across ends while the trainer is
 * still lifted, the game takes y2 for the multi battle's vertical slide
 * (SpriteCB_TrainerSlideVertical: two pixels a frame until y2 is exactly 0)
 * and the picture is let go here; an odd y2 would step past 0 and go on up
 * for ever, and the intro with it (CompleteOnBattlerSpriteCallbackDummy).
 */
void CtrBattleHud_LiftPlayerTrainer(int lift)
{
    static u8 sOwned = 0xFF;
    static s16 sWritten;
    u8 id = gBattlerSpriteIds[GetBattlerAtPosition(B_POSITION_PLAYER_LEFT)];
    struct Sprite *sprite;

    lift = (lift + 1) & ~1;
    if (lift == 0 && sOwned == 0xFF)
        return;
    if (sOwned != 0xFF && sOwned != id)
    {
        if (gSprites[sOwned].inUse && gSprites[sOwned].y2 == sWritten)
            gSprites[sOwned].y2 = 0;
        sOwned = 0xFF;
    }
    if (id >= MAX_SPRITES)
        return;
    sprite = &gSprites[id];
    if (!sprite->inUse || sprite->template != &gMultiuseSpriteTemplate
        || (sprite->callback != SpriteCB_TrainerSlideIn && sprite->callback != SpriteCallbackDummy))
    {
        /* Taken by the game's vertical slide with the lift still on it: an
         * even y2 reaches 0 on its own. */
        if (sOwned == id && sprite->inUse && (sprite->y2 & 1))
            sprite->y2 += 1;
        sOwned = 0xFF;
        return;
    }
    if (sOwned == 0xFF)
    {
        if (sprite->y2 != 0)
            return;
        sOwned = id;
    }
    else if (sprite->y2 != sWritten)
    {
        sOwned = 0xFF;
        return;
    }
    sprite->y2 = (s16)lift;
    sWritten = (s16)lift;
    if (lift == 0)
        sOwned = 0xFF;
}

/*
 * Whether a box's sprites are still the ones it was made for. Nothing tells
 * this module when they go: the battle's end frees them with the rest
 * (ResetSpriteData), and the evolution scene and the egg hatching that follow
 * are composed as a battle; their mon, given the tiles the box had, was drawn
 * as the box (over the evolving Pokemon), or cut into pieces of it in 3D. The
 * bag and the party menu's return (reshow_battle_screen) makes the battlers'
 * sprites before their boxes, on the old boxes' tiles too. A box whose left
 * half is gone or another sprite's is forgotten; a bar that is, left out.
 */
static bool SlotAlive(int i)
{
    const Slot *slot = &sSlots[i];
    CtrHudBox *box = &sBoxes[i];
    const struct Sprite *sprite;

    if (slot->sprite >= MAX_SPRITES)
        return false;
    sprite = &gSprites[slot->sprite];
    if (!sprite->inUse || sprite->template != slot->boxTemplate || sprite->oam.tileNum != box->boxTile)
        return false;
    if (box->barTiles)
    {
        sprite = slot->bar < MAX_SPRITES ? &gSprites[slot->bar] : NULL;
        if (!sprite || !sprite->inUse || sprite->template != slot->barTemplate
            || sprite->oam.tileNum != box->barTile)
            box->barTiles = 0;
    }
    return true;
}

void CtrBattleHud_Clear(void)
{
    for (int i = 0; i < CTR_HUD_BOXES; ++i)
        sBoxes[i].used = false;
}

void CtrBattleHud_Uploaded(unsigned index)
{
    if (index < CTR_HUD_BOXES)
        sBoxes[index].changedTop = sBoxes[index].changedBottom = 0;
}

const CtrHudBox *CtrBattleHud_Boxes(void)
{
    if (!CtrBattleHud_Ready())
        return NULL;
    for (int i = 0; i < CTR_HUD_BOXES; ++i)
    {
        Slot *slot = &sSlots[i];
        float fade;
        uint32_t fadeColour, signature;

        if (!sBoxes[i].used)
            continue;
        if (!SlotAlive(i))
        {
            sBoxes[i].used = false;
            continue;
        }
        sBoxes[i].shown = !gSprites[slot->sprite].invisible;
        /* What can change without the game telling: the doubles' numbers, the
         * box's palette. The palette fade is the compositor's tint, not a new
         * picture: one each step would be the whole box drawn again. */
        signature = (FadeOf(slot, &fade, &fadeColour) >> 16) * 3u;
        sBoxes[i].fade = fade;
        sBoxes[i].fadeColour = fadeColour;
        if (sLayouts[slot->kind].numbers && gBattleSpritesDataPtr)
            signature += gBattleSpritesDataPtr->battlerData[slot->battler].hpNumbersNoBars;
        if (signature != slot->signature)
            MarkAll(slot);
        if (slot->dirty)
        {
            int top = slot->dirtyTop < 0 ? 0 : slot->dirtyTop;
            int bottom = slot->dirtyBottom > CTR_HUD_H ? CTR_HUD_H : slot->dirtyBottom;

            slot->signature = signature;
            slot->dirty = false;
            Compose(i, top, bottom);
            /* What the compositor uploads again (CtrBattleHud_Uploaded). */
            if (sBoxes[i].changedBottom <= sBoxes[i].changedTop)
            {
                sBoxes[i].changedTop = (uint8_t)top;
                sBoxes[i].changedBottom = (uint8_t)bottom;
            }
            else
            {
                if (top < sBoxes[i].changedTop) sBoxes[i].changedTop = (uint8_t)top;
                if (bottom > sBoxes[i].changedBottom) sBoxes[i].changedBottom = (uint8_t)bottom;
            }
            sBoxes[i].version++;
        }
    }
    return sBoxes;
}
