#ifndef CTR_BATTLE_VIEW_H
#define CTR_BATTLE_VIEW_H

/*
 * How the 2D battle is laid out on the top screen, for every translation unit
 * that draws or describes it (the compositor, the HD info boxes, the options).
 * A header rather than a Makefile flag: the bridge's units (3ds_battle_hud.c,
 * 3ds_extras.c) are not built with the compositor's flags, and an info box
 * composed 160 pixels wide was read back 192 wide - the boxes came out as
 * stripes.
 *
 * CTR_BATTLE_FILL (Heart & Soul): the HD scene is as wide as the screen, 5/3
 * (3ds_video.h CTR_BATTLE_ZOOM), no side's terrain moved
 * (ctr_battle_layout.h), and OPTIONS has BATTLE VIEW to show the GBA's
 * picture instead (3ds_extras.c, 3ds_video.c).
 */
#if defined(POKEMON_HNS) && !defined(CTR_BATTLE_FILL)
#define CTR_BATTLE_FILL 1
#endif
/*
 * CTR_BATTLE_EMERALD_SIZE (Heart & Soul, by default): the HD scene at
 * Emerald 3DS's size, 7/5, the scene 336 pixels wide on its sides' scenery,
 * its sides placed as Emerald 3DS has them; BATTLE VIEW as it is. 0: as wide
 * as the screen, 5/3.
 */
#if defined(CTR_BATTLE_FILL) && !defined(CTR_BATTLE_EMERALD_SIZE)
#define CTR_BATTLE_EMERALD_SIZE 1
#endif

#endif
