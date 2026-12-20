/*
 * Game Corner HD (gamecorner branch): Voltorb Flip at the 3DS's own size.
 *
 * Cornsmut's pixel art (assets/artwork/gamecorner, gen_gamecorner_art.py)
 * drawn from the game's state (CtrVoltorbFlip_View, src/voltorb_flip.c):
 * the whole board on the top screen, 400 x 240, given to 3ds_video.c as
 * RGBA5551 to put over the GBA's magnified picture; and a board to touch on
 * the bottom screen, drawn into its canvas by 3ds_bottom_ui.c's page.
 */
#include "global.h"
#include "3ds_gamecorner.h"
#include "3ds_gamecorner_art.h"
#include "3ds_slot_panel.h"
#include "3ds_log.h"

#define TOP_W 400
#define TOP_H 240

/* The palette in the two screens' formats. */
static u16 sTopLut[256], sBottomLut[256];
static bool8 sLutReady;

static void LutPrepare(void)
{
    int i;

    if (sLutReady)
        return;
    for (i = 0; i < 256; ++i)
    {
        u16 c = sGcPalette[i];
        u16 r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;

        sTopLut[i] = (u16)(r << 11 | g << 6 | b << 1 | ((c >> 15) & 1));
        sBottomLut[i] = (u16)(r << 11 | ((g << 1) | (g >> 4)) << 5 | b);
    }
    sLutReady = TRUE;
}

/* ------------------------------------------------------------------------ */
/* Surfaces: the top's rows, or the bottom canvas's columns                 */
/* ------------------------------------------------------------------------ */

typedef struct
{
    u16 *px;
    int w, h;
    bool8 columns;   /* the bottom canvas: pixel (x, y) at x * h + h - 1 - y */
    const u16 *lut;
} Surface;

static inline void Put(const Surface *s, int x, int y, u16 c)
{
    if ((unsigned)x >= (unsigned)s->w || (unsigned)y >= (unsigned)s->h)
        return;
    if (s->columns)
        s->px[x * s->h + s->h - 1 - y] = c;
    else
        s->px[y * s->w + x] = c;
}

static void Blit(const Surface *s, const u8 *img, int w, int h, int x, int y)
{
    int i, j;

    for (j = 0; j < h; ++j)
        for (i = 0; i < w; ++i)
        {
            u8 k = img[j * w + i];

            if (k)
                Put(s, x + i, y + j, s->lut[k]);
        }
}

/* Each pixel as a 2 x 2 block: the panel's memo marks and buttons. */
static void Blit2(const Surface *s, const u8 *img, int w, int h, int x, int y)
{
    int i, j;

    for (j = 0; j < h; ++j)
        for (i = 0; i < w; ++i)
        {
            u8 k = img[j * w + i];

            if (k)
            {
                u16 c = s->lut[k];

                Put(s, x + 2 * i, y + 2 * j, c);
                Put(s, x + 2 * i + 1, y + 2 * j, c);
                Put(s, x + 2 * i, y + 2 * j + 1, c);
                Put(s, x + 2 * i + 1, y + 2 * j + 1, c);
            }
        }
}

/* Corner brackets, 8 long and 2 thick, a 1-pixel outline round them. */
static void Brackets(const Surface *s, int x, int y, int w, int h, u16 fill, u16 edge)
{
    static const s8 dirs[4][2] = {{1, 1}, {-1, 1}, {1, -1}, {-1, -1}};
    int k, t, u;

    for (k = 0; k < 4; ++k)
    {
        int cx = dirs[k][0] > 0 ? x : x + w - 1, cy = dirs[k][1] > 0 ? y : y + h - 1;
        int dx = dirs[k][0], dy = dirs[k][1];

        /* The outline first: one pixel round each arm. */
        for (t = -1; t <= 8; ++t)
            for (u = -1; u <= 2; ++u)
            {
                Put(s, cx + dx * t, cy + dy * u, edge);
                Put(s, cx + dx * u, cy + dy * t, edge);
            }
        for (t = 0; t < 8; ++t)
            for (u = 0; u < 2; ++u)
            {
                Put(s, cx + dx * t, cy + dy * u, fill);
                Put(s, cx + dx * u, cy + dy * t, fill);
            }
    }
}

/* A colour given as 8-bit RGB, in the surface's format. */
static u16 Colour(const Surface *s, u8 r, u8 g, u8 b)
{
    if (s->lut == sTopLut)
        return (u16)((r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | 1);
    return (u16)((r >> 3) << 11 | (g >> 2) << 5 | (b >> 3));
}

static const u8 *const sDigits[10] = {
    sGc_VfDigit0, sGc_VfDigit1, sGc_VfDigit2, sGc_VfDigit3, sGc_VfDigit4,
    sGc_VfDigit5, sGc_VfDigit6, sGc_VfDigit7, sGc_VfDigit8, sGc_VfDigit9,
};
static const u8 sDigitW[10] = {
    sGc_VfDigit0_W, sGc_VfDigit1_W, sGc_VfDigit2_W, sGc_VfDigit3_W, sGc_VfDigit4_W,
    sGc_VfDigit5_W, sGc_VfDigit6_W, sGc_VfDigit7_W, sGc_VfDigit8_W, sGc_VfDigit9_W,
};
/* The same digits white, outlined in black: the level and the coins. */
static const u8 *const sWhiteDigits[10] = {
    sGc_VfWdigit0, sGc_VfWdigit1, sGc_VfWdigit2, sGc_VfWdigit3, sGc_VfWdigit4,
    sGc_VfWdigit5, sGc_VfWdigit6, sGc_VfWdigit7, sGc_VfWdigit8, sGc_VfWdigit9,
};
/* Which digits DrawNumber and DrawNumberRight use: the cards' unless set. */
static const u8 *const *sDigitSet = sDigits;
static const u8 *const sSmall[10] = {
    sGc_VfSmall0, sGc_VfSmall1, sGc_VfSmall2, sGc_VfSmall3, sGc_VfSmall4,
    sGc_VfSmall5, sGc_VfSmall6, sGc_VfSmall7, sGc_VfSmall8, sGc_VfSmall9,
};
static const u8 sSmallW[10] = {
    sGc_VfSmall0_W, sGc_VfSmall1_W, sGc_VfSmall2_W, sGc_VfSmall3_W, sGc_VfSmall4_W,
    sGc_VfSmall5_W, sGc_VfSmall6_W, sGc_VfSmall7_W, sGc_VfSmall8_W, sGc_VfSmall9_W,
};
static const u8 *const sHints[5] = {sGc_VfHint0, sGc_VfHint1, sGc_VfHint2, sGc_VfHint3, sGc_VfHint4};
static const u8 *const sBoom[4] = {sGc_VfBoom0, sGc_VfBoom1, sGc_VfBoom2, sGc_VfBoom3};

/* A number in the big digits; its width. width4: padded to 4 with zeros. */
static int NumberWidth(unsigned n, int digits)
{
    int w = 0, i;
    char text[8];

    snprintf(text, sizeof(text), "%0*u", digits, n);
    for (i = 0; text[i]; ++i)
        w += sDigitW[text[i] - '0'];
    return w;
}

static void DrawNumber(const Surface *s, unsigned n, int digits, int cx, int y)
{
    char text[8];
    int x = cx - NumberWidth(n, digits) / 2, i;

    snprintf(text, sizeof(text), "%0*u", digits, n);
    for (i = 0; text[i]; ++i)
    {
        int d = text[i] - '0';

        Blit(s, sDigitSet[d], sDigitW[d], sGc_VfDigit0_H, x, y);
        x += sDigitW[d];
    }
}

/* A number in the big digits, no zeros in front, its right edge at right. */
static void DrawNumberRight(const Surface *s, unsigned n, int right, int y)
{
    char text[8];
    int x = right - NumberWidth(n, 1), i;

    snprintf(text, sizeof(text), "%u", n);
    for (i = 0; text[i]; ++i)
    {
        int d = text[i] - '0';

        Blit(s, sDigitSet[d], sDigitW[d], sGc_VfDigit0_H, x, y);
        x += sDigitW[d];
    }
}

static void DrawSmall(const Surface *s, unsigned n, int digits, int right, int y)
{
    char text[8];
    int i, x = right;

    snprintf(text, sizeof(text), "%0*u", digits, n);
    for (i = (int)strlen(text) - 1; i >= 0; --i)
    {
        int d = text[i] - '0';

        x -= sSmallW[d];
        Blit(s, sSmall[d], sSmallW[d], sGc_VfSmall0_H, x, y);
        x += 1;   /* the outlines overlap */
    }
}

/* The memo marks' colours, for the cursor while one is chosen. */
static u16 MemoColour(const Surface *s, u8 memo)
{
    switch (memo)
    {
    case 1: return Colour(s, 40, 110, 230);
    case 2: return Colour(s, 60, 190, 60);
    case 3: return Colour(s, 240, 120, 30);
    case 4: return Colour(s, 230, 40, 40);
    }
    return Colour(s, 255, 200, 40);
}

/* The Voltorb's explosion: which frame of the four, or -1 when it is over. */
static int BoomFrame(u8 frames)
{
    if (frames < 5) return 0;
    if (frames < 10) return 1;
    if (frames < 22) return 2;
    if (frames < 40) return 3;
    return -1;
}

/* One card at (x, y): its face, its marks while face down. */
static void DrawCard(const Surface *s, const CtrVoltorbFlipView *v, int i, int x, int y)
{
    u8 c = v->cards[i];

    if (!CTR_VF_CARD_SHOWN(c))
    {
        Blit(s, sGc_VfCard0, sGc_VfCard0_W, sGc_VfCard0_H, x, y);
        /* The marks in the GBA's corners: Voltorb top left, 1 top right,
         * 2 bottom left, 3 bottom right; 1-3 white, outlined in their colours. */
        if (CTR_VF_CARD_NOTE(c, 3)) Blit(s, sGc_VfMemo3, sGc_VfMemo3_W, sGc_VfMemo3_H, x + 2, y + 2);
        if (CTR_VF_CARD_NOTE(c, 0)) Blit(s, sGc_VfCmemo0, sGc_VfCmemo0_W, sGc_VfCmemo0_H, x + 30 - sGc_VfCmemo0_W, y + 2);
        if (CTR_VF_CARD_NOTE(c, 1)) Blit(s, sGc_VfCmemo1, sGc_VfCmemo1_W, sGc_VfCmemo1_H, x + 2, y + 30 - sGc_VfCmemo1_H);
        if (CTR_VF_CARD_NOTE(c, 2))
            Blit(s, sGc_VfCmemo2, sGc_VfCmemo2_W, sGc_VfCmemo2_H, x + 30 - sGc_VfCmemo2_W, y + 30 - sGc_VfCmemo2_H);
    }
    else if (CTR_VF_CARD_VALUE(c) == 3)
        Blit(s, sGc_VfCard2, sGc_VfCard2_W, sGc_VfCard2_H, x, y);
    else
    {
        int d = CTR_VF_CARD_VALUE(c) + 1;

        Blit(s, sGc_VfCard1, sGc_VfCard1_W, sGc_VfCard1_H, x, y);
        Blit(s, sDigits[d], sDigitW[d], sGc_VfDigit0_H, x + (32 - sDigitW[d]) / 2, y + 8);
    }
}

/* The 5 x 5 cards at (x0, y0), each pitch apart; with the hints if asked. */
static void DrawBoard(const Surface *s, const CtrVoltorbFlipView *v, int x0, int y0, bool8 hints)
{
    int i, boom = v->boomCard < 25 ? BoomFrame(v->boomFrame) : -1;

    for (i = 0; i < 25; ++i)
        DrawCard(s, v, i, x0 + (i % 5) * CTR_VF_PITCH, y0 + (i / 5) * CTR_VF_PITCH);
    if (hints)
        for (i = 0; i < 5; ++i)
        {
            int rx = x0 + 5 * CTR_VF_PITCH, ry = y0 + i * CTR_VF_PITCH;
            int cx = x0 + i * CTR_VF_PITCH, cy = y0 + 5 * CTR_VF_PITCH;

            Blit(s, sHints[i], 32, 32, rx, ry);
            DrawSmall(s, v->rowSum[i], 1, rx + 29, ry + 3);
            DrawSmall(s, v->rowVoltorbs[i], 1, rx + 29, ry + 17);
            Blit(s, sHints[i], 32, 32, cx, cy);
            DrawSmall(s, v->colSum[i], 1, cx + 29, cy + 3);
            DrawSmall(s, v->colVoltorbs[i], 1, cx + 29, cy + 17);
        }
    if (v->cursorShown)
    {
        int x = x0 + v->cursorX * CTR_VF_PITCH - 1, y = y0 + v->cursorY * CTR_VF_PITCH - 1;
        u16 c = MemoColour(s, v->memo);

        /* The GBA's cursor: a bracket at each corner (in the memo's colour
         * while marking), and Cornsmut's pointing hand over the card's top,
         * dipping onto it as a card is flipped or marked as the GBA's does. */
        Brackets(s, x - 1, y - 1, 36, 36, c, Colour(s, 70, 35, 20));
        if (v->memo == 0)
            Blit(s, sGc_VfHand, sGc_VfHand_W, sGc_VfHand_H, x + 16, y - 13 + v->handDip);
        else   /* marking: the pencil, as the GBA's */
            Blit(s, sGc_VfPencil, sGc_VfPencil_W, sGc_VfPencil_H, x + 16, y - 13 + v->handDip);
    }
    if (boom >= 0)
        Blit(s, sBoom[boom], 32, 32, x0 + (v->boomCard % 5) * CTR_VF_PITCH, y0 + (v->boomCard / 5) * CTR_VF_PITCH);
}

/* Each pixel darkened as the game's fade to black has it (fade of 16). */
static void Darken(const Surface *s, u8 fade)
{
    int n = s->w * s->h, k = 16 - (fade > 16 ? 16 : fade), i;

    if (fade == 0)
        return;
    for (i = 0; i < n; ++i)
    {
        u16 c = s->px[i];
        u16 r = (c >> 11) & 31;

        if (s->lut == sTopLut)
        {
            u16 g = (c >> 6) & 31, b = (c >> 1) & 31;

            s->px[i] = (u16)((r * k / 16) << 11 | (g * k / 16) << 6 | (b * k / 16) << 1 | (c & 1));
        }
        else
        {
            u16 g = (c >> 5) & 63, b = c & 31;

            s->px[i] = (u16)((r * k / 16) << 11 | (g * k / 16) << 5 | (b * k / 16));
        }
    }
}

/* ------------------------------------------------------------------------ */
/* The top screen                                                           */
/* ------------------------------------------------------------------------ */

/*
 * The panel right of the board, as the GBA's: NOTES and its row - flipping
 * (the square), then the marks 1, 2, 3 and Voltorb - with an arrow under the
 * one in use, L and R that move it, the level, and COINS: this game's.
 */
static void DrawPanel(const Surface *s, const CtrVoltorbFlipView *v)
{
    static const u8 *const marks[4] = {sGc_VfMemo0, sGc_VfMemo1, sGc_VfMemo2, sGc_VfMemo3};
    static const u8 markW[4] = {sGc_VfMemo0_W, sGc_VfMemo1_W, sGc_VfMemo2_W, sGc_VfMemo3_W};
    const int cx = CTR_VF_PANEL_CX, gap = 7, rowY = 74;
    int widths[5], total = 0, x, i;

    Blit(s, sGc_VfLabelNotes, sGc_VfLabelNotes_W, sGc_VfLabelNotes_H, cx - sGc_VfLabelNotes_W / 2, 44);
    Blit(s, sGc_VfUnderNotes, sGc_VfUnderNotes_W, sGc_VfUnderNotes_H, cx - sGc_VfUnderNotes_W / 2, 64);
    widths[0] = sGc_VfFlipmark_W;
    for (i = 0; i < 4; ++i)
        widths[i + 1] = markW[i] * 2;
    for (i = 0; i < 5; ++i)
        total += widths[i] + (i ? gap : 0);
    x = cx - total / 2;
    for (i = 0; i < 5; ++i)
    {
        if (i == 0)
            Blit(s, sGc_VfFlipmark, sGc_VfFlipmark_W, sGc_VfFlipmark_H, x, rowY + (20 - sGc_VfFlipmark_H) / 2);
        else
            Blit2(s, marks[i - 1], markW[i - 1], 10, x, rowY);
        if (v->memo == i)
            Blit(s, sGc_VfArrow, sGc_VfArrow_W, sGc_VfArrow_H, x + widths[i] / 2 - sGc_VfArrow_W / 2, rowY + 24);
        x += widths[i] + gap;
    }
    Blit2(s, sGc_VfBtnl, sGc_VfBtnl_W, sGc_VfBtnl_H, cx - 32, 108);
    Blit2(s, sGc_VfBtnr, sGc_VfBtnr_W, sGc_VfBtnr_H, cx + 4, 108);
    sDigitSet = sWhiteDigits;
    Blit(s, sGc_VfLabelLv, sGc_VfLabelLv_W, sGc_VfLabelLv_H, cx - 30, 136);
    DrawNumber(s, v->level, 1, cx + 24, 135);
    Blit(s, sGc_VfLabelCoins, sGc_VfLabelCoins_W, sGc_VfLabelCoins_H, cx - sGc_VfLabelCoins_W / 2, 166);
    Blit(s, sGc_VfUnderCoins, sGc_VfUnderCoins_W, sGc_VfUnderCoins_H, cx - sGc_VfUnderCoins_W / 2, 184);
    DrawNumber(s, v->winnings, 1, cx, 191);   /* no zeros in front */
    sDigitSet = sDigits;
}

static u16 sTopBase[TOP_W * TOP_H];
static bool8 sTopBaseReady;
static CtrVoltorbFlipView sTopShown;
static bool8 sTopShownValid;

bool CtrGameCorner_TopFrame(uint16_t *rgba5551, bool *changed)
{
    CtrVoltorbFlipView v;
    Surface s = {rgba5551, TOP_W, TOP_H, FALSE, sTopLut};
    int i;

    *changed = false;
    memset(&v, 0, sizeof(v));
    if (!CtrVoltorbFlip_View(&v))
    {
        sTopShownValid = FALSE;
        /* hns853: the slot machine's picture is 1:1 in its cabinet, its
         * digits already sharp; no counters drawn over it. */
        return false;
    }
    if (sTopShownValid && memcmp(&v, &sTopShown, sizeof(v)) == 0)
        return true;
    LutPrepare();
    if (!sTopBaseReady)
    {
        for (i = 0; i < TOP_W * TOP_H; ++i)
            sTopBase[i] = sTopLut[sGc_VfTop[i]] | 1;
        sTopBaseReady = TRUE;
    }
    memcpy(rgba5551, sTopBase, sizeof(sTopBase));
    DrawBoard(&s, &v, CTR_VF_TOP_X, CTR_VF_TOP_Y, TRUE);
    DrawPanel(&s, &v);
    Darken(&s, v.fade);
    if (!sTopShownValid || sTopShown.phase != v.phase)
        CtrLog_Write(CTR_LOG_GAME, "corner: HD top screen, phase %u level %u", v.phase, v.level);
    sTopShown = v;
    sTopShownValid = TRUE;
    *changed = true;
    return true;
}

/* ------------------------------------------------------------------------ */
/* The bottom screen                                                        */
/* ------------------------------------------------------------------------ */

/* The memo buttons from the top: Voltorb, 1, 3, 2 (the art's red, blue,
 * orange and cream). */
const u8 gCtrVfMemoOrder[4] = {4, 1, 2, 3};   /* Voltorb, 1, 2, 3 (Cornsmut, hns842) */
const u8 gCtrVfMemoY[4] = {83, 122, 162, 201};  /* the discs' middles in vf_bottom.png */

static void DrawRing(const Surface *s, int cx, int cy, int r0, int r1, u16 c)
{
    int x, y;

    for (y = -r1; y <= r1; ++y)
        for (x = -r1; x <= r1; ++x)
        {
            int d = x * x + y * y;

            if (d <= r1 * r1 && d > r0 * r0)
                Put(s, cx + x, cy + y, c);
        }
}

void CtrGameCorner_DrawBottom(uint16_t *canvas, int width, int height, const CtrVoltorbFlipView *v)
{
    Surface s = {canvas, width, height, TRUE, sBottomLut};
    int i;

    LutPrepare();
    Blit(&s, sGc_VfBottom, sGc_VfBottom_W, sGc_VfBottom_H, 0, 0);
    /* The coin box: CREDIT and how many, as they are (no zeros in front).
     * hns872: CREDIT, as the slot machine says it (Cornsmut); was YOUR COINS. */
    Blit(&s, sGc_VfLabelCredit, sGc_VfLabelCredit_W, sGc_VfLabelCredit_H, 52, 25);
    sDigitSet = sWhiteDigits;
    DrawNumberRight(&s, v->coins, 292, 24);
    sDigitSet = sDigits;
    /* No board here any more: the paper is the notepad (3ds_bottom_ui.c). */
    /* Each memo button its mark; the one chosen in a gold ring. */
    for (i = 0; i < 4; ++i)
    {
        static const u8 *const marks[5] = {NULL, sGc_VfMemo0, sGc_VfMemo1, sGc_VfMemo2, sGc_VfMemo3};
        static const u8 markW[5] = {0, sGc_VfMemo0_W, sGc_VfMemo1_W, sGc_VfMemo2_W, sGc_VfMemo3_W};
        u8 memo = gCtrVfMemoOrder[i];
        int cy = gCtrVfMemoY[i];

        Blit(&s, marks[memo], markW[memo], 10, CTR_VF_MEMO_X - markW[memo] / 2, cy - 5);
        if (v->memo == memo)
        {
            DrawRing(&s, CTR_VF_MEMO_X, cy, 19, 22, Colour(&s, 255, 230, 0));
            DrawRing(&s, CTR_VF_MEMO_X, cy, 22, 23, Colour(&s, 120, 80, 16));
        }
    }
    /* The fade is the page's last step (3ds_bottom_ui.c's DrawVoltorb),
     * after the notepad, its buttons and the ink are on it. */
}

/* ------------------------------------------------------------------------ */
/* The slot machine's bottom screen (Cornsmut's art, made in Gemini)        */
/* ------------------------------------------------------------------------ */

/*
 * hns860: Fable's play screen (claude/REPLY_FABLE_SLOT_BOTTOM_DECLUTTER.md,
 * section 0) with Cornsmut's sizes: the CREDIT and BET plaques in the red
 * band, BET and SPIN on the felt, the three STOPs, PAYOUTS and QUIT on the
 * cream deck, each clear of the background's trim and border. No payout
 * table: PAYOUTS is the game's own SELECT, its panel on the top screen.
 */
void CtrGameCorner_SlotButton(uint8_t which, int index, int *x, int *y, int *w, int *h)
{
    switch (which)
    {
    case CTR_SLOT_TAP_BET:     *x = 62;  *y = 70;  *w = 84; *h = 46; break;
    case CTR_SLOT_TAP_SPIN:    *x = 174; *y = 70;  *w = 84; *h = 46; break;
    case CTR_SLOT_TAP_STOP:    *x = 76 + index * 60; *y = 146; *w = 48; *h = 48; break;
    case CTR_SLOT_TAP_PAYOUTS: *x = 16;  *y = 203; *w = 58; *h = 24; break;
    case CTR_SLOT_TAP_QUIT:    *x = 246; *y = 203; *w = 58; *h = 24; break;
    case CTR_SLOT_TAP_YES:     *x = 76;  *y = 112; *w = 68; *h = 38; break;
    case CTR_SLOT_TAP_NO:      *x = 176; *y = 112; *w = 68; *h = 38; break;
    default:                   *x = *y = *w = *h = 0; break;
    }
}

/* An RGB565 piece onto the bottom canvas (x down the columns), its key
 * colour see-through; dim halves it. */
static void PanelBlit(uint16_t *canvas, int width, int height, const unsigned short *src, int w, int h, int x0,
                      int y0, bool8 dim)
{
    for (int y = 0; y < h; ++y)
    {
        int cy = y0 + y;

        if ((unsigned)cy >= (unsigned)height)
            continue;
        for (int x = 0; x < w; ++x)
        {
            int cx = x0 + x;
            unsigned short c = src[y * w + x];

            if (c == SLOT_PANEL_KEY || (unsigned)cx >= (unsigned)width)
                continue;
            canvas[cx * height + height - 1 - cy] = dim ? (u16)((c >> 1) & 0x7BEF) : c;
        }
    }
}

static void PanelDim(uint16_t *canvas, int width, int height, int x0, int y0, int w, int h)
{
    for (int x = x0; x < x0 + w && x < width; ++x)
        for (int y = y0; y < y0 + h && y < height; ++y)
        {
            u16 *p = &canvas[x * height + height - 1 - y];

            *p = (u16)((*p >> 1) & 0x7BEF);
        }
}

uint8_t gCtrSlotBulbs;
uint8_t gCtrSlotWinButtons;

/* The bulb strip: each column from the lit or the dark strip, by the bulb
 * nearest it (the columns between bulbs are the same in both). */
void CtrGameCorner_DrawSlotBulbs(uint16_t *canvas, int width, int height, uint8_t bulbs)
{
    int b = 0;

    for (int x = 0; x < width && x < 320; ++x)
    {
        bool8 lit;
        const unsigned short *src;

        while (b + 1 < SLOT_PANEL_BULBS && x * 2 >= sSlotPanelBulbX[b] + sSlotPanelBulbX[b + 1])
            ++b;
        lit = CtrSlot_BulbLit(b, bulbs);
        src = lit ? sSlotPanelBulbsLit : sSlotPanelBulbsDark;
        for (int y = 0; y < SLOT_PANEL_BULB_H && y < height; ++y)
            canvas[x * height + height - 1 - y] = src[y * 320 + x];
    }
}

void CtrGameCorner_DrawSlots(uint16_t *canvas, int width, int height, const CtrSlotsView *v, uint8_t pressed)
{
    bool8 bet = v->phase == CTR_SLOT_BET;
    bool8 payouts = bet || (v->phase == CTR_SLOT_INFO && v->infoReady);
    int x, y, w, h, i;

    PanelBlit(canvas, width, height, sSlotPanelBg, sSlotPanelBg_W, sSlotPanelBg_H, 0, 0, FALSE);
    CtrGameCorner_DrawSlotBulbs(canvas, width, height, v->bulbs);
    for (i = 0; i < 2; ++i)
        PanelBlit(canvas, width, height, sSlotPanelPlaque, sSlotPanelPlaque_W, sSlotPanelPlaque_H, 16 + i * 152, 23,
                  FALSE);

    CtrGameCorner_SlotButton(CTR_SLOT_TAP_BET, 0, &x, &y, &w, &h);
    PanelBlit(canvas, width, height, sSlotPanelButtonTeal, w, h, x, y + (pressed == CTR_SLOT_TAP_BET),
              !bet || v->coins == 0 || v->bet >= 3);
    CtrGameCorner_SlotButton(CTR_SLOT_TAP_SPIN, 0, &x, &y, &w, &h);
    PanelBlit(canvas, width, height, sSlotPanelButtonGold, w, h, x, y + (pressed == CTR_SLOT_TAP_SPIN),
              !bet || v->bet == 0);
    for (i = 0; i < 3; ++i)
    {
        static const unsigned short *const off[3] = {sSlotPanelStopGreenOff, sSlotPanelStopYellowOff,
                                                     sSlotPanelStopRedOff};
        static const unsigned short *const on[3] = {sSlotPanelStopGreenOn, sSlotPanelStopYellowOn,
                                                    sSlotPanelStopRedOn};
        /* hns861: lit by the bet (1: green, 2: and yellow, 3: all three);
         * while the reels turn, the one to stop next. */
        bool8 lit = v->winning ? (v->buttons >> i) & 1 : v->phase == CTR_SLOT_STOP ? v->reel == i : i < v->bet;

        CtrGameCorner_SlotButton(CTR_SLOT_TAP_STOP, i, &x, &y, &w, &h);
        PanelBlit(canvas, width, height, lit ? on[i] : off[i], w, h, x, y + (lit && pressed == CTR_SLOT_TAP_STOP),
                  v->phase == CTR_SLOT_INFO);
    }
    CtrGameCorner_SlotButton(CTR_SLOT_TAP_PAYOUTS, 0, &x, &y, &w, &h);
    PanelBlit(canvas, width, height, sSlotPanelButtonRed, w, h, x, y + (pressed == CTR_SLOT_TAP_PAYOUTS), !payouts);
    CtrGameCorner_SlotButton(CTR_SLOT_TAP_QUIT, 0, &x, &y, &w, &h);
    PanelBlit(canvas, width, height, sSlotPanelButtonRed, w, h, x, y + (pressed == CTR_SLOT_TAP_QUIT), !bet);

    if (v->phase == CTR_SLOT_QUIT)
    {
        PanelDim(canvas, width, height, 0, 0, width, height);
        PanelBlit(canvas, width, height, sSlotPanelPlaqueBig, sSlotPanelPlaqueBig_W, sSlotPanelPlaqueBig_H, 60, 84,
                  FALSE);
        CtrGameCorner_SlotButton(CTR_SLOT_TAP_YES, 0, &x, &y, &w, &h);
        PanelBlit(canvas, width, height, sSlotPanelButtonTealBig, w, h, x, y + (pressed == CTR_SLOT_TAP_YES), FALSE);
        CtrGameCorner_SlotButton(CTR_SLOT_TAP_NO, 0, &x, &y, &w, &h);
        PanelBlit(canvas, width, height, sSlotPanelButtonRedBig, w, h, x, y + (pressed == CTR_SLOT_TAP_NO), FALSE);
    }
}
