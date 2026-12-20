#ifndef CTR_VIDEO_H
#define CTR_VIDEO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Reserve a voxel transfer (at most a split and a copy) before touching its
 * destination. False means retain the completed CPU job for the next frame. */
bool CtrVideo_TryVoxelUpload(void);
/* How many more uploads TryVoxelUpload would grant this frame. */
unsigned CtrVideo_VoxelUploadsLeft(void);

#define CTR_GAME_WIDTH 400
#define CTR_GAME_HEIGHT 240

/*
 * A GBA stage keeps the native pixel grid: the 240x160 picture sits 1:1 in the
 * middle of the 400x240 screen, and the compositor fills the space around it
 * from the picture's own art (see DrawStageBg in 3ds_video.c).
 */
#define CTR_STAGE_X ((CTR_GAME_WIDTH - 240) / 2)
#define CTR_STAGE_Y ((CTR_GAME_HEIGHT - 160) / 2)
/* A GBA picture magnified to the bottom screen's 320 columns (the summary):
 * 320x213, centred in its 240 rows. */
#define CTR_BOTTOM_SCALE (320.0f / 240.0f)
#define CTR_BOTTOM_SCALED_Y ((240.0f - 160.0f * CTR_BOTTOM_SCALE) / 2.0f)
/* The battle scene: centred across, resting on the bottom edge. */
#define CTR_BATTLE_X CTR_STAGE_X
#define CTR_BATTLE_Y (CTR_GAME_HEIGHT - 160)
/*
 * The battle scene itself is magnified: the middle of its bottom edge (GBA
 * 120,112) sits on screen (200,192), on top of the 1:1 text box. At 1.5 the
 * tile grid still lands on whole screen pixels.
 */
/*
 * CTR_BATTLE_FILL (Heart & Soul): the scene is as wide as the screen, 400 of
 * its 240 GBA columns, 5/3, with no scenery past the picture's sides to
 * make; its top edge 5 lines down. The info boxes' art (gen_battle_hud.py
 * --zoom) and the labels traced at run time (3ds_battle_hud.c) are made at
 * the same N/D.
 */
#include "ctr_battle_view.h"
#if defined(CTR_BATTLE_FILL) && !CTR_BATTLE_EMERALD_SIZE
#define CTR_BATTLE_ZOOM_NUM 5
#define CTR_BATTLE_ZOOM_DEN 3
#else
#define CTR_BATTLE_ZOOM_NUM 7
#define CTR_BATTLE_ZOOM_DEN 5
#endif
#define CTR_BATTLE_ZOOM ((float)CTR_BATTLE_ZOOM_NUM / (float)CTR_BATTLE_ZOOM_DEN)

typedef struct
{
    const uint8_t *vram;
    const uint16_t *palette;
    const uint16_t *oam;
    const uint16_t *regs;
} CtrVideoMemory;

typedef struct
{
    uint32_t frames, tiles, uploads, sprites, errors, stereo;
    /* Layer cells drawn through the compositor's own program (FastCells). */
    uint32_t cells;
    uint16_t display;
    float fps, cpuMs, gpuMs, waitMs;
    /* Of the last frame: when the GPU was set to work, from the frame's start
     * (its early start, or FrameEnd); whether the voxel world was updated. */
    float gpuStartMs;
    bool voxelFrame;
    /* For the frame profiler's records (3ds_prof.c), of the frame just made:
     * the time since the previous FrameBegin and when the CPU got back to it;
     * the preparation before FrameBegin; the voxel stereo's depth read and
     * its two eyes. */
    float gapMs, arriveMs, prepMs, stereoSampleMs, stereoEyesMs;
    /* What the frame was (CTR_MODE_*), how it was drawn (CTR_ROUTE_*), the
     * slider asked for in percent, and why it was less than that
     * (CTR_FLAT_*: flattened groups, or no 3D at all). */
    uint8_t mode, route, sliderPct, flat;
} CtrVideoStats;

enum
{
    CTR_MODE_OTHER,         /* menus and every other 2D screen */
    CTR_MODE_FIELD,         /* the 2D overworld */
    CTR_MODE_FIELD_VOXEL,   /* the voxel overworld (or its warm-up) */
    CTR_MODE_BATTLE,        /* the 2D battle */
    CTR_MODE_BATTLE_VOXEL,  /* the battle over the voxel world */
    CTR_MODE_STAGE,         /* intro, title, credits */
    CTR_MODE_CENTRED,       /* GBA screens shown centred */
    CTR_MODE_BOTTOM,        /* the game on the bottom screen */
    CTR_MODE_COUNT
};

enum
{
    CTR_ROUTE_MONO, CTR_ROUTE_EYES, CTR_ROUTE_PLANES, CTR_ROUTE_BATTLE_STEREO,
    CTR_ROUTE_VOXEL, CTR_ROUTE_VOXEL_STEREO, CTR_ROUTE_BATTLE_WORLD, CTR_ROUTE_BATTLE_WORLD_STEREO,
    CTR_ROUTE_TRANSITION, CTR_ROUTE_BLANK, CTR_ROUTE_BOTTOM,
    CTR_ROUTE_COUNT
};

enum
{
    /* A 3D battle frame composed whole per eye, and why (RenderBattleStereo). */
    CTR_FLAT_BLEND = 1 << 0, CTR_FLAT_MOSAIC = 1 << 1, CTR_FLAT_BG_FRONT = 1 << 2,
    CTR_FLAT_SLOTS = 1 << 3,
    /* Slider up, no 3D: voxel stereo off or unavailable; no shared surface
     * for the voxel battle yet; no planes for a 2D screen; anything else
     * (transition, blank, bottom screen). */
    CTR_FLAT_NO_VOXEL = 1 << 4, CTR_FLAT_NO_SURFACE = 1 << 5, CTR_FLAT_NO_PLANES = 1 << 6,
    CTR_FLAT_OTHER = 1 << 7
};

bool CtrVideo_Init(void);
void CtrVideo_Shutdown(void);
void CtrVideo_Bind(CtrVideoMemory memory);
void CtrVideo_Present(void);
/* Keep showing the last top-screen frame instead of the game's screen. */
void CtrVideo_HoldTop(bool hold);
/* The map tour (3ds_tour.c): the top screen as next shown, saved to `path`. */
void CtrVideo_RequestShot(const char *path);
/* OAM entries belonging to field weather, tagged while BuildOamBuffer sorts sprites. */
/*
 * The true y of the sprite that wrote OAM entries [first, end). OAM keeps 8
 * bits of it, which a 160-line GBA screen never confuses, but the 240-line
 * field view does: a sprite just below it reads as one just above.
 */
void CtrVideo_ClearOamAnchors(void);
void CtrVideo_SetOamAnchor(unsigned first, unsigned end, int y);
void CtrVideo_ClearVoxelWeatherOam(void);
void CtrVideo_MarkVoxelWeatherOam(unsigned first, unsigned end);
/* OAM entries of the fog's sprites, one picture on a 64-pixel lattice: the
 * compositor repeats it over the whole view (src/sprite.c). */
void CtrVideo_ClearFogOam(void);
void CtrVideo_MarkFogOam(unsigned first, unsigned end);
/* Weather the GBA lays over its 240x160 screen, carried over the whole view:
 * one picture on a 64-pixel lattice (ash, the sandstorm), or particles that
 * wrap round the screen (rain, snow, sand swirls, bubbles). Cleared with the
 * fog's (CtrVideo_ClearFogOam). */
void CtrVideo_MarkWeatherOam(unsigned first, unsigned end, bool lattice);
/*
 * The OBJ palettes past the GBA's sixteen (include/palette.h, PLTT_EXT_*):
 * the faded colours of all CTR_EXT_PALETTES, handed over when the game copies
 * its palette to PLTT, and which are in use, a bit each (none: nothing here
 * is looked at). OAM entries [first, end) of a sprite drawn with one are
 * marked with it, as BuildOamBuffer writes them (src/sprite.c): attr2's four
 * bits of palette cannot name it. The voxel field reads them for its cards.
 */
#define CTR_EXT_PALETTES 16
/*
 * Neighbour banks: a connected map whose tilesets are not the current map's
 * is drawn with its own. Its 1024 BG tiles (4bpp) and 13 BG palettes as its
 * tilesets hold them go in a bank; the current map's own 13, likewise, are
 * the base its colours are measured against (3ds_video.c). Field cells are
 * marked with the bank they are drawn from by the metatile (its top-left
 * tilemap offset in the 64x32 field map, as field_camera.c writes them).
 */
#define CTR_NB_BANKS 4
#define CTR_NB_PALETTES 13
void CtrVideo_LoadNeighbourBank(unsigned bank, const void *tiles, unsigned bytes, const uint16_t *colors);
void CtrVideo_SetNeighbourBase(const uint16_t *colors);
void CtrVideo_SetNeighbourCell(unsigned offset, unsigned bank);
void CtrVideo_ClearNeighbourCells(void);
void CtrVideo_LatchExtPalettes(const uint16_t *colors, unsigned inUse);
const uint16_t *CtrVideo_ExtPalette(unsigned index);
void CtrVideo_ClearExtPaletteOam(void);
void CtrVideo_MarkExtPaletteOam(unsigned first, unsigned end, unsigned index);
void CtrVideo_NotifyTilesetAnimWrite(const void *dest, unsigned bytes);
/*
 * A write the game made through its BIOS copies (3ds_prof_wrap.c): VRAM,
 * palette or OAM, by address. Phase F1, part B: which VRAM changed is
 * announced instead of found by comparing; a block that changed without
 * being announced is logged (CONTRACT) - the writers still to cover.
 */
/* Tiles decoded since the last call, by reason, and frames that decoded or
 * redrew layer cells: {new, bytes, palette, unchanged (audit), decode frames,
 * cell frames, cells, tiles}. */
void CtrVideo_DecodeCounts(uint32_t counts[8]);
/* Frames with palettes held, tiles against them, since the last call. */
void CtrVideo_HoldCounts(uint32_t counts[2]);
void CtrVideo_NotifyWrite(const void *dest, unsigned bytes);
const uint8_t *CtrVideo_GetBgVram(void);
/* Frees the 2D compositor's 3D depth planes before the next frame, for the
 * overworld when it cannot place an atlas. */
void CtrVideo_RequestPlaneRelease(void);
/*
 * Whether the frames that follow are a GBA stage: a screen composed as one
 * 240x160 picture (intro, title, credits), shown 1:1 in the middle of the top
 * screen with the space around it filled from its own art. See docs/ARCHITECTURE.md.
 */
void CtrVideo_SetStage(bool stage);
/* A stage background's picture painted out to the whole top screen: 50 x 30
 * cells of the tiles given (4bpp, at most 1536), in palette bank `bank`,
 * drawn for background `bg` while the title screen is up. NULL: none. */
void CtrVideo_SetStageArt(const void *tiles, unsigned count, const uint16_t (*map)[50], int bg, unsigned bank);
/* Every layer of the stage fades into the margins, scrolling or not (the
 * cable car). */
void CtrVideo_SetStageFaded(bool faded);
/* A stage shown magnified, as large as the top screen holds what can be seen
 * of it, centred (the legendaries' cutscenes; 3ds_video.c, RenderEye). */
void CtrVideo_SetStageZoomed(bool zoomed);
bool CtrVideo_StageZoomed(void);
/* Whether a field move's banner is up: BG0 then wraps across the whole
 * screen instead of being the text band (src/field_effect.c). */
void CtrVideo_SetFieldBanner(bool banner);
void CtrVideo_SetFieldBannerSpan(int x0, int x1);
/*
 * Which GBA screen shown centred the frames that follow are, if any: 1:1 at
 * the stage position, with the layers that wrap on the GBA and sprites
 * reaching into the margins. Some screens also carry their background out to
 * the edges of the top screen (3ds_video.c, sCentredFills).
 */
enum
{
    CTR_CENTRED_NONE,
    /* The fly map, the Town Map. */
    CTR_CENTRED_PLAIN,
    /* The title menu and the professor's speech. */
    CTR_CENTRED_MAIN_MENU,
    CTR_CENTRED_NAMING,
    CTR_CENTRED_CLOCK,
    /* The choice of starter from the professor's bag. */
    CTR_CENTRED_STARTER,
    /*
     * The PokéNav, composed as the others but shown on the bottom screen: its
     * 240x240 area left of the button column, its header on the top edge,
     * its help bar on the bottom one and the rest in the middle (NavBand).
     * The top screen keeps the frame it last showed meanwhile.
     */
    CTR_CENTRED_POKENAV,
    /*
     * The PC's boxes, also on the bottom screen: the GBA screen 1:1 in the
     * middle of the 240x240 area, its scrolling background carried on above
     * and below it.
     */
    CTR_CENTRED_STORAGE,
    /* A Pokémon's summary, on the bottom screen the same way. */
    CTR_CENTRED_SUMMARY,
    /*
     * The bag: opened from the field, in the 240x240 area left of the column,
     * the picture in its middle; opened from anything else (a battle, a
     * shop, the PC, giving an item) over the whole bottom screen. Its striped
     * backdrop is carried on around it.
     */
    CTR_CENTRED_BAG,
    CTR_CENTRED_BAG_WHOLE,
    /* The Pokédex, opened from the field: left of the column as the bag. */
    CTR_CENTRED_POKEDEX,
    /*
     * The party menu: opened from the field (the start menu, an item used or
     * given from the bag) left of the column, the picture in its middle;
     * from a battle, a contest or a facility over the whole bottom screen.
     * Its olive frame is carried on around it.
     */
    CTR_CENTRED_PARTY,
    CTR_CENTRED_PARTY_WHOLE,
    /*
     * The shop's BUY screen, over the whole bottom screen on its light green
     * as the bag from a shop is, without the GBA screen's copy of the map
     * and of the people in it (shop.c): the top screen keeps the world.
     */
    CTR_CENTRED_SHOP,
    /*
     * A trade, over the whole bottom screen while the top keeps the room it
     * started from (the Trade Center, the Union Room, the person met):
     * the menu of both parties on its blue stripes, then the trade itself.
     */
    CTR_CENTRED_TRADE_MENU,
    CTR_CENTRED_TRADE,
    /* The Berry Blender: its bowl, an affine layer, kept to the picture;
     * magnified to the top screen's height as CTR_CENTRED_ZOOMED is. */
    CTR_CENTRED_BLENDER,
    /* The Ruins of Alph's Unown puzzles (sliding_puzzle.c): over the whole
     * bottom screen, magnified to its width, taking touches (drag a piece,
     * tap one to turn it); the top keeps the ruins. */
    CTR_CENTRED_PUZZLE,
    CTR_CENTRED_POKEDEX_CAUGHT,
    /* The Battle Frontier's screens (the Factory's rentals and swaps, the
     * Dome's tourney, the Frontier Pass, the Pyramid's bag): the GBA picture
     * alone, magnified to the top screen's height as the battle is. */
    CTR_CENTRED_ZOOMED,
    /* The Pokégear's radio, opened from the PokéNav (pokenav_radio.c): drawn
     * as the Pokédex is, the GBA picture 1:1 in the middle of the area left
     * of the column, the layer at its back carried on above and below. */
    CTR_CENTRED_RADIO,
    /* "SAVING... DON'T TURN OFF THE POWER." after a link battle (start_menu.c,
     * CB2_SetUpSaveAfterLinkBattle): its message box is the GBA screen's
     * bottom, so the picture is centred across the top screen and lowered to
     * put the box just above its bottom edge (8 pixels). It sat at the left
     * before (hns567, on two consoles). */
    CTR_CENTRED_LINK_SAVE,
    /* The Game Corners' slot machine (slot_machine.c): the GBA picture 1:1,
     * sharp, at x 80-319, y 40-199 of the top screen, inside Cornsmut's
     * cabinet (3ds_slot_cabinet.h), whose window is there. */
    CTR_CENTRED_SLOTS,
    /* hns873: the roulette tables (roulette.c) the same, 1:1 at x 80-319,
     * y 40-199, inside Cornsmut's frame (3ds_roulette_art.h). */
    CTR_CENTRED_ROULETTE,
    CTR_CENTRED_SCREENS
};
void CtrVideo_SetCentred(unsigned screen);
/* The HOME button was pressed while it is not allowed: a sign for a moment. */
void CtrVideo_ShowNoHome(void);
/*
 * The window edges an HBlank DMA writes line by line (the PokéNav's glow
 * behind its chosen option, its condition graph): values holds WIN0H for each
 * line, or WIN0H and WIN1H with both; NULL turns it off. Only the PokéNav's
 * screens are composed with them.
 */
void CtrVideo_SetLineWindow(const uint16_t *values, unsigned lines, bool both);
/*
 * The circle of light of a dark cave (Flash) or the Battle Pyramid, which the
 * field draws as window 0 edges line by line: its centre in the field's screen
 * coordinates (the sprites' frame) and its radius in pixels. Off with false.
 */
void CtrVideo_SetFieldLight(bool on, int x, int y, int radius);
/* hns728: Flash used in fog: the fog thinned round (x, y), sprite coordinates. */
void CtrVideo_SetFogClear(bool on, int x, int y);
/* Whether the last frame drew a game screen into the bottom screen: the
 * PokéNav or the bag into its left area, or one over all of it. */
bool CtrVideo_BottomInUse(void);
/* Whether it drew the whole bottom screen: the PC's boxes, a summary, the bag
 * opened from anywhere but the field. */
bool CtrVideo_BottomWhole(void);
bool CtrVideo_BottomScaled(void);
/*
 * The PokéNav's line of the picture a tap on line y of the bottom screen
 * lands on: its header stays on the top edge, its help bar on the bottom
 * edge and its body in between (3ds_video.c, NavBand). -1 between them.
 */
int CtrVideo_BottomPictureY(int y);
/*
 * Whether the frames that follow are the battle scene: the 240x160 picture 1:1
 * at (CTR_BATTLE_X, CTR_BATTLE_Y), so that its text box lies on the bottom
 * edge of the top screen, the text box stretched to the full width and the
 * scene above and beside it carried on from its own layers. See docs/ARCHITECTURE.md.
 */
void CtrVideo_SetBattle(bool battle);
/* Sprites wholly off the GBA's screen left out of the battle's composition. */
void CtrVideo_SetObjectsOnGbaScreen(bool only);
/* Heart & Soul: a painted battle top drawn as painted (NULL: none). */
void CtrVideo_SetBattleTopArt(const void *tiles, unsigned count, const uint16_t (*map)[64]);
/*
 * Heart & Soul (hns636): the painted battle background in colours of its own -
 * CTR_ART_PALETTES palettes of 16 for its tiles, which then name one of them
 * in their map entries' bank bits in place of the GBA's bank. colors: the
 * palettes for this battle's time of day; refs: for each colour, the entry of
 * the background's own palette (BG palette 2) nearest it, through which the
 * game's effects on that palette (the send-out flash, a move darkening the
 * scene) reach it. NULL: the art in the GBA's banks as before.
 */
#define CTR_ART_PALETTES 16
void CtrVideo_SetBattleArtPalettes(const uint16_t *colors, const uint8_t *refs);
/* The side art's second screen's tiles start here (hns637): set after
 * CtrVideo_SetBattleSideArt, which resets it to 0. */
void CtrVideo_SetBattleSideCaughtBase(unsigned base);
/* hns637: the painted battle background with no limit on its colours - its
 * picture for the battle's time of day (0 day, 1 twilight, 2 night) from
 * romfs:/battle/bg/<name>.bin (import_direct_bg.py), with the game's palette
 * (row 2) it goes with; NULL for none. The art's
 * tiles then name the picture's cells. CtrVideo_SetBattleSideArt turns it off;
 * CtrVideo_SetBattleDirectArtOn turns the loaded one on again. */
int CtrVideo_SetBattleDirectArt(const char *name, unsigned picture, const uint16_t *own);
/* hns707: start reading a battle's painted picture ahead, in slices, one a
 * frame (CtrVideo_DirectPrefetchStep); CtrVideo_SetBattleDirectArt then
 * takes it, or reads another picture whole. */
void CtrVideo_PrefetchBattleDirectArt(const char *name, unsigned picture);
void CtrVideo_DirectPrefetchStep(void);
void CtrVideo_SetBattleDirectArtOn(int on);
/* The finished pictures' file was made anew: read its directory again. */
void CtrVideo_BattleDirectArtReset(void);
/*
 * Per-scanline values of background scroll registers for the next frame: reg
 * is the offset from BG0HOFS, wide means two registers per line (32-bit DMA),
 * values holds one unit per line. NULL values turns it off.
 */
void CtrVideo_SetLineScroll(unsigned reg, bool wide, const void *values, unsigned lines);
/*
 * Whether the frames that follow show a battle transition: GBA geometry
 * (compat/ctr_gba_transition.h), composed over the field - 2D or voxel - at
 * the battle scene's scale. See 3ds_video.c, RenderTransition.
 */
void CtrVideo_SetTransition(bool transition);
/*
 * The registers from BG0HOFS to BLDY (CTR_LINE_REG_FIRST, CTR_LINE_REGS of
 * them) as each of the GBA's 160 lines of a transition's frame shows them:
 * lines x CTR_LINE_REGS values, NULL when there is no transition.
 */
#define CTR_GBA_LINES 160
#define CTR_LINE_REG_FIRST 0x10
#define CTR_LINE_REGS 35
void CtrVideo_SetLineRegisters(const uint16_t *regs, unsigned lines);
/* Sprites the game places on the screen rather than on the map: a battle
 * transition's, drawn with it (src/sprite.c). */
void CtrVideo_ClearScreenOam(void);
void CtrVideo_MarkScreenOam(unsigned first, unsigned end);
/* Among those, the ones placed by hand on the 240x160 picture around the
 * player (the healing machine's balls and monitors): drawn where the map has
 * the machine rather than where the window layer has its text. */
void CtrVideo_MarkMachineOam(unsigned first, unsigned end);
/* Fly's bird and its rider, placed on the GBA picture around the player. */
void CtrVideo_MarkFlyOam(unsigned first, unsigned end);
const CtrVideoStats *CtrVideo_GetStats(void);
void CtrScene_Init(void);
void CtrScene_Update(void);
unsigned CtrScene_Mode(void);
void CtrCursor_Init(const void *tiles, const uint16_t *palette);
void CtrCursor_Update(bool visible);
void CtrCursor_GetPosition(int *x, int *y);

/* Pure, SDK-free address/format helpers, also used by host regression tests. */
uint32_t CtrVideo_TextMapOffset(unsigned x, unsigned y, unsigned size);
uint32_t CtrVideo_Texel(unsigned x, unsigned y, unsigned width);
uint32_t CtrVideo_RGBA8(uint16_t color, bool opaque);
uint16_t CtrVideo_RGBA5551(uint16_t color);
/* Without VIVID COLORS: for per-channel tables (sDirectLut). */
uint16_t CtrVideo_RGBA5551Raw(uint16_t color);
/* hns883 VIVID COLORS (emulator only): 0 off, 1 low, 2 high. The level's
 * tables (BGR555 for the two conversions above, RGB565 for painted art), the
 * painted pictures' 8-bit pixels in place; gCtrVividGeneration changes with
 * each new level, so anything made from them knows to make itself again. */
int CtrVideo_VividLevel(void);
bool CtrVideo_SetVividLevel(int level);
uint16_t CtrVideo_Vivid565(uint16_t color);
void CtrVideo_Vivid8(uint8_t *rgb, size_t pixels);
extern uint32_t gCtrVividGeneration;
/* The setting read again and every colour shown made again (3ds_video.c). */
void CtrVideo_VividChanged(void);
unsigned CtrVideo_ObjTile(unsigned base, unsigned x, unsigned y,
                          unsigned width, bool color256, bool mapping1d);
int32_t CtrVideo_AffineReference(uint32_t value);
/* A battle is on (its transition included): OPTIONS' REAL-TIME PACING is
 * for the field, where the voxel world costs the frame (3ds_platform.c). */
bool CtrVideo_InBattle(void);

#endif
