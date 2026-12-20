#ifndef CTR_GAMECORNER_H
#define CTR_GAMECORNER_H

/*
 * Game Corner HD (gamecorner branch): Voltorb Flip drawn at the 3DS's own
 * size, the board on the top screen and a board to touch on the bottom one.
 * The game keeps running as it does on the GBA (src/voltorb_flip.c); these
 * read its state each frame and hand it the bottom screen's taps.
 */
#include <stdint.h>
#include <stdbool.h>

enum
{
    CTR_VF_PLAY,     /* the board, waiting for a card */
    CTR_VF_QUIT,     /* "Quit the game?" asked */
    CTR_VF_WIN,      /* every 2 and 3 found */
    CTR_VF_LOSE,     /* a Voltorb flipped */
};

/* A card: value 0-3 (1, 2, 3, Voltorb) in bits 0-1, shown in bit 2, the
 * memo marks 1, 2, 3 and Voltorb in bits 3-6. */
#define CTR_VF_CARD_VALUE(c) ((c) & 3)
#define CTR_VF_CARD_SHOWN(c) (((c) >> 2) & 1)
#define CTR_VF_CARD_NOTE(c, n) (((c) >> (3 + (n))) & 1)

typedef struct
{
    uint8_t phase;
    uint8_t level;          /* as shown: 1-8 */
    uint8_t cursorX, cursorY, cursorShown;
    uint8_t memo;           /* 0: a tap flips; 1-3: marks that number; 4: marks a Voltorb */
    uint8_t cards[25];
    uint8_t rowSum[5], rowVoltorbs[5], colSum[5], colVoltorbs[5];
    uint16_t winnings, coins;
    uint8_t boomCard;       /* the Voltorb that went off (0xFF: none) */
    uint8_t boomFrame;      /* frames since it did */
    uint8_t fade;           /* 0 (none) to 16 (black) */
    uint8_t quitCursor;     /* "Quit the game?": 0 YES, 1 NO, where the game's cursor is */
    uint8_t handDip;        /* how far the hand has dipped onto the card (the GBA's 12 down to 0) */
} CtrVoltorbFlipView;

/* Where things are: cards 32 x 32, CTR_VF_PITCH apart. */
#define CTR_VF_PITCH 33
#define CTR_VF_TOP_X 27         /* the top screen's board (with its hints) */
#define CTR_VF_TOP_Y 31
#define CTR_VF_PANEL_CX 299     /* the top screen's panel, its middle */
#define CTR_VF_BOTTOM_X 42      /* the bottom screen's board */
#define CTR_VF_BOTTOM_Y 61
#define CTR_VF_COINS_CX 175     /* the bottom screen's coin box, its middle */
#define CTR_VF_MEMO_X 273       /* the memo buttons' middles */
#define CTR_VF_MEMO_R 18

/* The memo buttons from the top (1-3: that number, 4: Voltorb), and each
 * one's middle as the art has it (they are not evenly spaced). */
extern const uint8_t gCtrVfMemoOrder[4];
extern const uint8_t gCtrVfMemoY[4];

/* The game's state now; false while Voltorb Flip is not on the screen. */
bool CtrVoltorbFlip_View(CtrVoltorbFlipView *view);
/* hns938: Voltorb Flip's ways in and out, as the slots' (CtrSlots_ExitTick). */
uint8_t CtrVoltorbFlip_EnterFade(void);
uint8_t CtrVoltorbFlip_ExitTick(unsigned long frame);
uint8_t CtrVoltorbFlip_ExitPhase(void);
uint8_t CtrVoltorbFlip_ExitFieldFade(void);
/* A card tapped on the bottom screen (0-24): flipped or marked as A would. */
void CtrVoltorbFlip_TapCard(uint8_t card);
/* YES (0) or NO (1) tapped under "Quit the game?". */
void CtrVoltorbFlip_TapQuit(uint8_t answer);
/* A memo button tapped (1-4): that mark chosen, or back to flipping if it was. */
void CtrVoltorbFlip_TapMemo(uint8_t memo);


/*
 * The slot machine (src/slot_machine.c): its counters and what it waits for,
 * for the bottom screen's control panel and the top screen's sharp numbers.
 */
enum
{
    CTR_SLOT_BUSY,   /* spinning, paying out, Reel Time, a message: no input */
    CTR_SLOT_BET,    /* waiting for a bet, SPIN (once one is in) or QUIT */
    CTR_SLOT_STOP,   /* a reel spinning, waiting for its STOP */
    CTR_SLOT_QUIT,   /* "Quit the game?" asked */
    CTR_SLOT_INFO,   /* the game's payout panel (SELECT) open on the top screen */
};
enum
{
    CTR_SLOT_TAP_BET, CTR_SLOT_TAP_SPIN, CTR_SLOT_TAP_STOP, CTR_SLOT_TAP_QUIT,
    CTR_SLOT_TAP_YES, CTR_SLOT_TAP_NO,
    CTR_SLOT_TAP_PAYOUTS,    /* hns860: the game's own SELECT (opens and closes its payout panel) */
};
#define CTR_SLOT_PAYOUTS 9   /* the game's matches: cherry .. blue 7s */

typedef struct
{
    uint8_t phase;
    uint8_t reel;            /* the reel to stop next (0-2) */
    uint8_t bet;
    uint8_t quitCursor;
    uint16_t coins, payout;
    uint16_t payouts[CTR_SLOT_PAYOUTS];
    uint8_t fade;
    uint8_t infoReady;       /* the payout panel is up and waits for SELECT or B to close */
    uint8_t bulbs;           /* the marquee bulbs lit (gCtrSlotBulbs), set by the bottom screen */
    uint8_t winning;         /* hns862: a win being paid out (the bulbs flash all together) */
    uint8_t buttons;         /* hns863: during a win, the STOP buttons lit (bit 0 green .. 2 red),
                                gCtrSlotWinButtons, set by the bottom screen */
} CtrSlotsView;

bool CtrSlots_View(CtrSlotsView *view);
/* hns937: the way out of the slots, as the roulette's (CtrRoulette_ExitTick). */
uint8_t CtrSlots_ExitTick(unsigned long frame);
uint8_t CtrSlots_ExitPhase(void);
uint8_t CtrSlots_ExitFieldFade(void);
/* hns938: on the way in to the slots or the roulette, the field's fade level
 * for the bottom screen (0-16, 16 once the field is gone), 0xFF otherwise. */
uint8_t CtrSlots_EnterFade(void);
uint8_t CtrRoulette_EnterFade(void);
/* A panel button tapped (CTR_SLOT_TAP_*): the game takes it as that button. */
void CtrSlots_Tap(uint8_t which);

/* 3ds_gamecorner.c. The top screen as 400 x 240 RGBA5551 (by rows), drawn
 * again when the game's state changed (*changed); false when Voltorb Flip is
 * not up. The bottom screen's page into its canvas (by columns, bottom up). */
bool CtrGameCorner_TopFrame(uint16_t *rgba5551, bool *changed);
void CtrGameCorner_DrawBottom(uint16_t *canvas, int width, int height, const CtrVoltorbFlipView *view);
/* The slot machine's panel art and numbers into the bottom canvas (labels and
 * the table's words are 3ds_bottom_ui.c's, in its font). */
void CtrGameCorner_DrawSlots(uint16_t *canvas, int width, int height, const CtrSlotsView *view, uint8_t pressed);
/* hns860: the bottom screen's bulb strip alone (rows 0 .. CTR_SLOT_BULB_H-1),
 * for the bulbs' flashing without the whole panel drawn again. */
#define CTR_SLOT_BULB_H 20
void CtrGameCorner_DrawSlotBulbs(uint16_t *canvas, int width, int height, uint8_t bulbs);
/* Which marquee bulbs are lit, as the top screen's cabinet has them now
 * (3ds_video.c): 0 or 1 every other bulb (at rest, half a second each);
 * 2, 3 or 4 every third (the chase while the reels start); 5 all of them,
 * 6 none (hns862: a win, flashing all together). */
extern uint8_t gCtrSlotBulbs;
/* hns863: while a win is paid out, the three buttons light in a pattern
 * (green, yellow, red, all, none, all; 8 frames each), the same on both
 * screens: bit 0 green, 1 yellow, 2 red. 0 when there is no win. */
extern uint8_t gCtrSlotWinButtons;
static inline bool CtrSlot_BulbLit(int i, uint8_t code)
{
    return code >= 5 ? code == 5 : code < 2 ? (i + code) % 2 == 0 : (i + code - 2) % 3 == 0;
}
/* Where the panel's buttons are: CTR_SLOT_TAP_* to a rectangle. */
void CtrGameCorner_SlotButton(uint8_t which, int index, int *x, int *y, int *w, int *h);

/*
 * The reel symbols (slot_machine.c): each one's first OBJ tile, its 32 x 32
 * pixels as palette indices (0 see-through), the reels' palette unfaded and
 * the fade it is under (0..16 towards black, or white).
 */
#define CTR_SLOT_SYMBOLS 7   /* red 7, blue 7, Azurill, Lotad, cherry, Power, Replay */
typedef struct
{
    uint16_t tile[CTR_SLOT_SYMBOLS];
    uint8_t pixels[CTR_SLOT_SYMBOLS][32 * 32];
    uint16_t palette[16];
    uint8_t paletteNum, fade, fadeWhite;
} CtrSlotSymbols;
bool CtrSlots_Symbols(CtrSlotSymbols *out);

/*
 * hns873: the roulette tables (roulette.c), Fable's layout
 * (claude/ROULETTE_3DS_LAYOUT.md). The bottom screen's panel shows the bet
 * grid and takes touches as the game's own input.
 */
enum
{
    CTR_ROULETTE_BUSY,   /* the wheel turning, the grid sliding, a fade */
    CTR_ROULETTE_GRID,   /* choosing a bet (Task_HandleBetGridInput) */
    CTR_ROULETTE_WAIT,   /* a message waiting for A (or B) */
    CTR_ROULETTE_YESNO,  /* "Keep playing?" */
};
#define CTR_ROULETTE_MESSAGE 96 /* hns918 */
#define CTR_ROULETTE_IDS 20  /* selection ids 0-19: 1-4 columns, 5/10/15 rows, the rest squares */
typedef struct
{
    uint8_t phase;
    uint8_t selection;          /* the game's tSelectionId */
    uint8_t ballsLeft;          /* of the six */
    uint8_t minBet;             /* coins a ball */
    uint8_t fade;
    uint8_t iconsReady;         /* icons[] read from the game's loaded graphics */
    uint8_t yesNoCursor;        /* hns908: "Keep playing?": 0 YES, 1 NO (the game's cursor) */
    uint16_t coins;
    uint32_t hitFlags;          /* the game's own flags of squares hit */
    uint8_t hit[CTR_ROULETTE_IDS];        /* a square, or every square of a header, hit */
    uint8_t multiplier[CTR_ROULETTE_IDS]; /* GetMultiplier, 0 when nothing left to win */
    /* hns916: the game's own grid colours (BGR555), read from the palette it
     * loaded for its grid (sWheel_Pal), the entries its grid tiles use:
     * [0] column headers, [1-3] the rows' headers, [4-6] the rows' squares;
     * all 0 until the palette is loaded. */
    uint16_t gridColour[7];
    /* hns918: the message in the game's box (game text, EOS ended; empty
     * when its box is closed), shown on the bottom screen. */
    uint8_t message[CTR_ROULETTE_MESSAGE];
    /* hns924: the message shows as a pop-up over the grid (message is empty
     * when it is not up); the game's multiplier frame for the selection
     * (0 blank, 1 x3, 2 x4, 3 x6, 4 x12). */
    uint8_t popup;
    uint8_t multiplierFrame;
} CtrRouletteView;
bool CtrRoulette_View(CtrRouletteView *view);
/* hns918: the credit box and ball counter, 64 x 40 (see roulette.c). */
#define CTR_ROULETTE_HUD_X 176
#define CTR_ROULETTE_HUD_W 64
#ifndef CTR_ROULETTE_ICON
#define CTR_ROULETTE_ICON 16
#endif
#define CTR_ROULETTE_HUD_H 40
bool CtrRoulette_Hud(uint16_t *out);
/* hns918: the top screen shows the wheel alone in the table art's round
 * window (3ds_video.c); the game then keeps its table off that picture. */
bool CtrRoulette_WheelOnly(void);
/* hns926 (Cornsmut, Fable): the top screen's pieces from the game, each
 * frame (roulette.c CtrRoulette_Top). Images are RGB565, 0x0001 where
 * nothing is; places are from the game's wheel centre (116, 80), in its
 * pixels. */
typedef struct CtrRouletteBall {
    bool shown;
    bool rolling;           /* rolling on its own (not landed, not carried) */
    uint8_t dropFrame;      /* 0-9 in its drop-in, else 0xFF */
    int16_t x, y;
} CtrRouletteBall;
typedef struct CtrRouletteTop {
    uint16_t icon[12][CTR_ROULETTE_ICON * CTR_ROULETTE_ICON];
    int16_t iconX[12], iconY[12];
    bool iconShown[12];
    uint16_t centre[64 * 64];
    bool centreReady;
    CtrRouletteBall balls[6]; /* hns928: drawn from Cornsmut's ball */
    int16_t shakeY;         /* hns929: the game's screen shake, its pixels */
    bool clearMonShown;     /* hns929: Shroomish or Taillow out */
    uint8_t shadow[16 * 8]; /* the ball shadow's shape, 1 where it is */
    uint16_t hud[CTR_ROULETTE_HUD_W * CTR_ROULETTE_HUD_H];
    uint8_t flash[13];      /* each wheel slot's colour flash, and the outer edge's, 0-255 */
} CtrRouletteTop;
bool CtrRoulette_Top(CtrRouletteTop *out);
/* hns918: degrees the game's wheel has turned, clockwise (0 when not up). */
int CtrRoulette_WheelAngle(void);
/* hns940: the roulette's game is up (its play task running). */
bool CtrRoulette_Up(void);
/* hns934: the way out of the roulette, both screens: 0 none, 1 the game's
 * fade to black, 2 black until the field's first frame, 3 the field fading
 * in. ExitTick steps it once a frame (the video, which numbers the frames);
 * ExitFieldFade is the level for the bottom screen (0 none, 16 black). */
uint8_t CtrRoulette_ExitTick(unsigned long frame);
uint8_t CtrRoulette_ExitPhase(void);
uint8_t CtrRoulette_ExitFieldFade(void);
/* A header or square tapped: the game moves its selection there, as the D-pad
 * would (the next frame its grid takes input). No bet is placed. */
void CtrRoulette_Select(uint8_t selectionId);
/* The four Pokémon's grid icons (16 x 16, Wynaut, Azurill, Skitty, Makuhita
 * in Emerald) and the ball, as RGB565 with see-through as 0x0001, read from
 * the graphics the game has loaded (OBJ VRAM and its palettes); false when
 * they are not loaded. */
#define CTR_ROULETTE_HEADER 32
#define CTR_ROULETTE_MULT_FRAMES 5
#define CTR_ROULETTE_MULT_W 32
#define CTR_ROULETTE_MULT_H 16
typedef struct
{
    uint16_t poke[4][CTR_ROULETTE_ICON * CTR_ROULETTE_ICON];
    uint16_t ball[CTR_ROULETTE_ICON * CTR_ROULETTE_ICON];
    bool ballReady;
    /* hns917: the table's headers, 32 x 32: [0-3] the Pokemon, [4-6] the
     * rows' Poke Balls (yellow, green, purple). */
    uint16_t header[7][CTR_ROULETTE_HEADER * CTR_ROULETTE_HEADER];
    bool headerReady;
    /* hns924: the game's multiplier graphic, its five frames, 32 x 16. */
    uint16_t multiplier[CTR_ROULETTE_MULT_FRAMES][CTR_ROULETTE_MULT_W * CTR_ROULETTE_MULT_H];
    bool multiplierReady;
} CtrRouletteIcons;
bool CtrRoulette_Icons(CtrRouletteIcons *out);

#endif
