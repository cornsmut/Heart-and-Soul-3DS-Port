#ifndef CTR_BATTLE_LAYOUT_H
#define CTR_BATTLE_LAYOUT_H

/*
 * Where the 2D battle puts its two sides on the top screen (3DS only).
 *
 * The battle scene is shown magnified (CTR_BATTLE_ZOOM) above a text box
 * drawn 1:1 along the bottom of the screen. That box floats over the scene
 * (3ds_video.c, DrawBattleText), so the scene carries on behind its edges and
 * the screen has room the GBA's 240x160 did not: the opponent's side - its
 * Pokemon, trainers, terrain platform and info boxes - is moved up, and the
 * player's side moved down a little, into the band the GBA's dark border
 * took.
 *
 * Sprites move in the game's own coordinates (battle_anim_mons.c,
 * CtrBattleSideShift), so every animation aimed at a battler follows. The
 * terrain moves in the compositor: the battle terrain has the opponent's
 * platform above line CTR_BATTLE_SIDE_SPLIT and the player's below it - the
 * line the battle intro already slides the two halves apart at - and each
 * half is drawn moved by its side's shift, the lines left between them
 * filled from the open ground just below the split, four lines repeated
 * (the terrain's stripes repeat every four lines).
 *
 * In GBA pixels. Contests use the same animation code and keep the GBA's
 * places.
 */
#include "ctr_battle_view.h"
#if defined(CTR_BATTLE_FILL) && !CTR_BATTLE_EMERALD_SIZE
/*
 * Heart & Soul's HD scene fills the screen's width: there is no room above
 * it for the opponent to rise into. The player's side drops 4 lines, so its
 * Pokemon's lower edge goes under the floating text box instead of stopping
 * a few lines above it: its sprites in the game's coordinates, its half of
 * the terrain in the compositor (the 4 lines left at the split filled with
 * the open ground under it).
 */
#define CTR_BATTLE_ENEMY_RISE 0
#define CTR_BATTLE_PLAYER_DROP 4
#elif defined(CTR_BATTLE_FILL)
/* Heart & Soul at Emerald 3DS's size: the opponent's side where the game
 * puts it; the player's side, its terrain and its Pokémon and trainer, down
 * 2 lines, as Emerald 3DS has it. Their pictures and the platform end on the
 * GBA's line 112, where its text box began; the 3DS's box starts a few
 * screen lines lower, and the cut-off edges showed above it. */
#define CTR_BATTLE_ENEMY_RISE 0
#define CTR_BATTLE_PLAYER_DROP 2
#define CTR_BATTLE_PLAYER_SPRITE_DROP 2
#else
#define CTR_BATTLE_ENEMY_RISE 8
#define CTR_BATTLE_PLAYER_DROP 2
#endif
/* The player's sprites go down with its terrain, unless set apart above. */
#ifndef CTR_BATTLE_PLAYER_SPRITE_DROP
#define CTR_BATTLE_PLAYER_SPRITE_DROP CTR_BATTLE_PLAYER_DROP
#endif
#define CTR_BATTLE_SIDE_SPLIT 80

/* The screen line the battle text box's frame starts at. */
#define CTR_BATTLE_BOX_TOP 195

#if defined(PLATFORM_3DS) && defined(CTR_BATTLE_FILL)
/* For the game's battle code (battle_anim_mons.c): the shift of a side. */
#define BATTLE_SIDE_SHIFT(side) CtrBattleSideShiftOf(side)
#else
#define BATTLE_SIDE_SHIFT(side) 0
#endif

#ifdef PLATFORM_3DS
/*
 * The vertical shift of a battler's side: up for the opponent, down for the
 * player, nothing in a contest. Defined in battle_anim_mons.c.
 */
int CtrBattleSideShift(unsigned char battler);
/* The same for a side (B_SIDE_PLAYER, B_SIDE_OPPONENT). */
int CtrBattleSideShiftOf(unsigned char side);
#endif

#endif
