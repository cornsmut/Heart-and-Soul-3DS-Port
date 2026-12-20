#ifndef GUARD_PORT_PROF_H
#define GUARD_PORT_PROF_H

/*
 * Frame profiler: where a frame's time goes, by section. Each section adds
 * the ticks between its begin and end to this frame's total; sections nest,
 * so the figures are inclusive (the I/O inside a decompression counts in
 * both). The platform reports the frame and clears it at present.
 * Reachable from game translation units: no SDK header here.
 */

#include <stdint.h>

enum
{
    PORT_PROF_TASKS,      /* RunTasks */
    PORT_PROF_SPRITES,    /* AnimateSprites + BuildOamBuffer */
    PORT_PROF_FADE,       /* UpdatePaletteFade */
    PORT_PROF_VBLANK,     /* the game's VBlank handler */
    PORT_PROF_VBLANK_CB,  /* gMain.vblankCallback */
    PORT_PROF_DMA3,       /* ProcessDma3Requests */
    PORT_PROF_MIX,        /* m4aSoundMain */
    PORT_PROF_IO,         /* asset payloads read from storage */
    PORT_PROF_LZ,         /* LZ77 / RL decompression */
    PORT_PROF_COPY,       /* CpuSet, CpuFastSet, DMA */
    PORT_PROF_LINES,      /* scanline registers played through */
    PORT_PROF_PALETTE,    /* compositor: palette and fade detection */
    PORT_PROF_LAYERS,     /* compositor: layer textures */
    PORT_PROF_DRAW,       /* compositor: geometry for the frame */
    PORT_PROF_FRAMEEND,   /* C3D_FrameEnd */
    /* Inside draw, a battle over the voxel world (RenderBattleWorld): */
    PORT_PROF_BW_WORLD,   /* the world's geometry (CtrVoxel_Draw) */
    PORT_PROF_BW_POST,    /* the world to the screen: blur, glow, shadows, curtain */
    PORT_PROF_BW_SCENE,   /* the battle's own picture: scene and layers over it */
    /* Inside draw, a battle with 3D (RenderBattleStereo, 2D or voxel): */
    PORT_PROF_BS_PREP,    /* scenery, sprite groups and slots planned */
    PORT_PROF_BS_SLOTS,   /* each group composed into its slot */
    PORT_PROF_BS_TEXT,    /* the text box composed once */
    PORT_PROF_BS_EYES,    /* both eyes put together */
    PORT_PROF_BS_WHOLE,   /* both eyes composed whole (groups not apart) */
    /* Parts of the above, to find an Old 3DS's 13 ms (hns588): */
    PORT_PROF_BS_COMPOSE, /* prep: the scenery composed (BattleSceneCompose) */
    PORT_PROF_BS_SPRITES, /* prep: the sprite groups and slots planned */
    PORT_PROF_BS_SKY,     /* eyes: the scenery placed, sky and ground lines */
    PORT_PROF_BS_PUT,     /* in sky: the kept scenery placed */
    PORT_PROF_BS_GROUND,  /* in sky: the ground beside the text box */
    PORT_PROF_BS_PLACE,   /* eyes: the slots placed */
    PORT_PROF_BS_HUD,     /* eyes: the info boxes */
    PORT_PROF_BS_FINISH,  /* eyes: the text box's band, the curtain, the flush */
    /* A battle transition over the field (RenderTransition, hns613): */
    PORT_PROF_TR_FIELD,   /* the field composed whole */
    PORT_PROF_TR_COMPOSE, /* the transition's own picture composed */
    PORT_PROF_TR_DRAW,    /* the field drawn to the screen in bands */
    PORT_PROF_TR_PICTURE, /* the transition's picture drawn over it */
    /* hns898: parts of draw, to find the battle's 17 ms frames: */
    PORT_PROF_D_TOP,      /* the top screen's picture (whichever route) */
    PORT_PROF_D_EXTRA,    /* corner, badges, poison veil over it */
    PORT_PROF_D_EMU,      /* the emulator's bottom screen (EmuBottomDraw) */
    PORT_PROF_D_FILL,     /* in it: the texture refilled from the copy */
    PORT_PROF_COUNT
};

uint32_t Port_ProfTick(void);
void Port_ProfAdd(unsigned section, uint32_t start);
/* The screen the frame belongs to, named in the log by its callback. */
void Port_ProfScene(const void *callback2);

#define PORT_PROF_BEGIN(name) uint32_t portProf_##name = Port_ProfTick()
#define PORT_PROF_END(name, section) Port_ProfAdd((section), portProf_##name)

#endif
