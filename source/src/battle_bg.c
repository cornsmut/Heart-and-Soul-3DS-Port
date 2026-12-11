#ifdef PLATFORM_3DS
/* libc before global.h (its min/max macros): the finished battle backgrounds
 * are made and kept on the SD card (CtrBattleBg_BuildFinished). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif
#include "global.h"
#include "battle.h"
#include "battle_anim.h"
#include "battle_bg.h"
#include "battle_main.h"
#include "battle_message.h"
#include "battle_setup.h"
#include "battle_environment.h"
#include "bg.h"
#include "data.h"
#include "decompress.h"
#include "gpu_regs.h"
#include "graphics.h"
#include "link.h"
#include "load_save.h"
#include "main.h"
#include "malloc.h"
#include "menu.h"
#include "overworld.h"
#include "palette.h"
#include "sound.h"
#include "sprite.h"
#include "task.h"
#include "test_runner.h"
#include "text_window.h"
#include "trig.h"
#include "window.h"
#include "constants/rgb.h"
#include "constants/songs.h"
#include "constants/trainers.h"
#include "constants/battle_anim.h"
#include "rtc.h"
#include "constants/battle_partner.h"
#include "rtc.h"
#include "data/battle_environment.h"

// .rodata

static const struct OamData sVsLetter_V_OamData =
{
    .y = 0,
    .affineMode = ST_OAM_AFFINE_DOUBLE,
    .objMode = ST_OAM_OBJ_NORMAL,
    .mosaic = FALSE,
    .bpp = ST_OAM_4BPP,
    .shape = SPRITE_SHAPE(64x64),
    .x = 0,
    .matrixNum = 0,
    .size = SPRITE_SIZE(64x64),
    .tileNum = 0,
    .priority = 0,
    .paletteNum = 0,
    .affineParam = 0,
};

static const struct OamData sVsLetter_S_OamData =
{
    .y = 0,
    .affineMode = ST_OAM_AFFINE_DOUBLE,
    .objMode = ST_OAM_OBJ_NORMAL,
    .mosaic = FALSE,
    .bpp = ST_OAM_4BPP,
    .shape = SPRITE_SHAPE(64x64),
    .x = 0,
    .matrixNum = 0,
    .size = SPRITE_SIZE(64x64),
    .tileNum = 64,
    .priority = 0,
    .paletteNum = 0,
    .affineParam = 0,
};

static const union AffineAnimCmd sVsLetterAffineAnimCmds0[] =
{
    AFFINEANIMCMD_FRAME(0x0080, 0x0080, 0x00, 0x00),
    AFFINEANIMCMD_END,
};

static const union AffineAnimCmd sVsLetterAffineAnimCmds1[] =
{
    AFFINEANIMCMD_FRAME(0x0080, 0x0080, 0x00, 0x00),
    AFFINEANIMCMD_FRAME(0x0018, 0x0018, 0x00, 0x80),
    AFFINEANIMCMD_FRAME(0x0018, 0x0018, 0x00, 0x80),
    AFFINEANIMCMD_END,
};

static const union AffineAnimCmd *const sVsLetterAffineAnimTable[] =
{
    sVsLetterAffineAnimCmds0,
    sVsLetterAffineAnimCmds1,
};

#define TAG_VS_LETTERS 10000

static const struct SpriteTemplate sVsLetter_V_SpriteTemplate =
{
    .tileTag = TAG_VS_LETTERS,
    .paletteTag = TAG_VS_LETTERS,
    .oam = &sVsLetter_V_OamData,
    .affineAnims = sVsLetterAffineAnimTable,
    .callback = SpriteCB_VsLetterDummy
};

static const struct SpriteTemplate sVsLetter_S_SpriteTemplate =
{
    .tileTag = TAG_VS_LETTERS,
    .paletteTag = TAG_VS_LETTERS,
    .oam = &sVsLetter_S_OamData,
    .affineAnims = sVsLetterAffineAnimTable,
    .callback = SpriteCB_VsLetterDummy
};

static const struct CompressedSpriteSheet sVsLettersSpriteSheet =
{
    gVsLettersGfx, 0x1000, TAG_VS_LETTERS
};

const struct BgTemplate gBattleBgTemplates[] =
{
    {
        .bg = 0,
        .charBaseIndex = 0,
        .mapBaseIndex = 24,
        .screenSize = 2,
        .paletteMode = 0,
        .priority = 0,
        .baseTile = 0
    },
    {
        .bg = 1,
        .charBaseIndex = 1,
        .mapBaseIndex = 28,
        .screenSize = 2,
        .paletteMode = 0,
        .priority = 0,
        .baseTile = 0
    },
    {
        .bg = 2,
        .charBaseIndex = 1,
        .mapBaseIndex = 30,
        .screenSize = 1,
        .paletteMode = 0,
        .priority = 1,
        .baseTile = 0
    },
   {
        .bg = 3,
        .charBaseIndex = 2,
        .mapBaseIndex = 26,
        .screenSize = 1,
        .paletteMode = 0,
        .priority = 3,
        .baseTile = 0
    },
};

static const struct WindowTemplate sStandardBattleWindowTemplates[] =
{
    [B_WIN_MSG] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 15,
        .width = 26,
        .height = 4,
        .paletteNum = 0,
        .baseBlock = 0x0090,
    },
    [B_WIN_ACTION_PROMPT] = {
        .bg = 0,
        .tilemapLeft = 1,
        .tilemapTop = 35,
        .width = 14,
        .height = 4,
        .paletteNum = 0,
        .baseBlock = 0x01c0,
    },
    [B_WIN_ACTION_MENU] = {
        .bg = 0,
        .tilemapLeft = 17,
        .tilemapTop = 35,
        .width = 12,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x0190,
    },
    [B_WIN_MOVE_NAME_1] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 55,
        .width = 16,    //for z move names
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0300,
    },
    [B_WIN_MOVE_NAME_2] = {
        .bg = 0,
        .tilemapLeft = 11,
        .tilemapTop = 55,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0318,
    },
    [B_WIN_MOVE_NAME_3] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 57,
        .width = 16,    //for z effect descriptions
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0328,
    },
    [B_WIN_MOVE_NAME_4] = {
        .bg = 0,
        .tilemapLeft = 11,
        .tilemapTop = 57,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0340,
    },
    [B_WIN_PP] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 55,
        .width = 4,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0290,
    },
    [B_WIN_DUMMY] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 57,
        .width = 0,
        .height = 0,
        .paletteNum = 5,
        .baseBlock = 0x0298,
    },
    [B_WIN_PP_REMAINING] = {
        .bg = 0,
        .tilemapLeft = 25,
        .tilemapTop = 55,
        .width = 4,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0298,
    },
    [B_WIN_MOVE_TYPE] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 57,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x02a0,
    },
    [B_WIN_SWITCH_PROMPT] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 55,
        .width = 8,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x02b0,
    },
    [B_WIN_YESNO] = {
        .bg = 0,
        .tilemapLeft = 26,
        .tilemapTop = 9,
        .width = 3,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x0100,
    },
    [B_WIN_LEVEL_UP_BOX] = {
        .bg = 1,
        .tilemapLeft = 19,
        .tilemapTop = 8,
        .width = 10,
        .height = 11,
        .paletteNum = 5,
        .baseBlock = 0x0100,
    },
    [B_WIN_LEVEL_UP_BANNER] = {
        .bg = 2,
        .tilemapLeft = 18,
        .tilemapTop = 0,
        .width = 12,
        .height = 3,
        .paletteNum = 6,
        .baseBlock = 0x016e,
    },
    [B_WIN_VS_PLAYER] = {
        .bg = 1,
        .tilemapLeft = 2,
        .tilemapTop = 3,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0020,
    },
    [B_WIN_VS_OPPONENT] = {
        .bg = 2,
        .tilemapLeft = 2,
        .tilemapTop = 3,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0040,
    },
    [B_WIN_VS_MULTI_PLAYER_1] = {
        .bg = 1,
        .tilemapLeft = 2,
        .tilemapTop = 2,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0020,
    },
    [B_WIN_VS_MULTI_PLAYER_2] = {
        .bg = 2,
        .tilemapLeft = 2,
        .tilemapTop = 2,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0040,
    },
    [B_WIN_VS_MULTI_PLAYER_3] = {
        .bg = 1,
        .tilemapLeft = 2,
        .tilemapTop = 6,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0060,
    },
    [B_WIN_VS_MULTI_PLAYER_4] = {
        .bg = 2,
        .tilemapLeft = 2,
        .tilemapTop = 6,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0080,
    },
    [B_WIN_VS_OUTCOME_DRAW] = {
        .bg = 0,
        .tilemapLeft = 12,
        .tilemapTop = 2,
        .width = 6,
        .height = 2,
        .paletteNum = 0,
        .baseBlock = 0x00a0,
    },
    [B_WIN_VS_OUTCOME_LEFT] = {
        .bg = 0,
        .tilemapLeft = 4,
        .tilemapTop = 2,
        .width = 7,
        .height = 2,
        .paletteNum = 0,
        .baseBlock = 0x00a0,
    },
    [B_WIN_VS_OUTCOME_RIGHT] = {
        .bg = 0,
        .tilemapLeft = 19,
        .tilemapTop = 2,
        .width = 7,
        .height = 2,
        .paletteNum = 0,
        .baseBlock = 0x00b0,
    },
    [B_WIN_MOVE_DESCRIPTION] = {
        .bg = 0,
        .tilemapLeft = 1,
        .tilemapTop = 47,
        .width = 18,
        .height = 6,
        .paletteNum = 5,
        .baseBlock = 0x0350,
    },
    DUMMY_WIN_TEMPLATE
};

static const struct WindowTemplate sKantoTutorialBattleWindowTemplates[] =
{
    [B_WIN_MSG] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 15,
        .width = 26,
        .height = 4,
        .paletteNum = 0,
        .baseBlock = 0x0090,
    },
    [B_WIN_ACTION_PROMPT] = {
        .bg = 0,
        .tilemapLeft = 1,
        .tilemapTop = 35,
        .width = 14,
        .height = 4,
        .paletteNum = 0,
        .baseBlock = 0x01c0,
    },
    [B_WIN_ACTION_MENU] = {
        .bg = 0,
        .tilemapLeft = 17,
        .tilemapTop = 35,
        .width = 12,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x0190,
    },
    [B_WIN_MOVE_NAME_1] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 55,
        .width = 16,    //for z move names
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0300,
    },
    [B_WIN_MOVE_NAME_2] = {
        .bg = 0,
        .tilemapLeft = 11,
        .tilemapTop = 55,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0318,
    },
    [B_WIN_MOVE_NAME_3] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 57,
        .width = 16,    //for z effect descriptions
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0328,
    },
    [B_WIN_MOVE_NAME_4] = {
        .bg = 0,
        .tilemapLeft = 11,
        .tilemapTop = 57,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0340,
    },
    [B_WIN_PP] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 55,
        .width = 4,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0290,
    },
    [B_WIN_DUMMY] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 57,
        .width = 0,
        .height = 0,
        .paletteNum = 5,
        .baseBlock = 0x0298,
    },
    [B_WIN_PP_REMAINING] = {
        .bg = 0,
        .tilemapLeft = 25,
        .tilemapTop = 55,
        .width = 4,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0298,
    },
    [B_WIN_MOVE_TYPE] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 57,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x02a0,
    },
    [B_WIN_SWITCH_PROMPT] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 55,
        .width = 8,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x02b0,
    },
    [B_WIN_YESNO] = {
        .bg = 0,
        .tilemapLeft = 26,
        .tilemapTop = 9,
        .width = 3,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x0100,
    },
    [B_WIN_LEVEL_UP_BOX] = {
        .bg = 1,
        .tilemapLeft = 19,
        .tilemapTop = 8,
        .width = 10,
        .height = 11,
        .paletteNum = 5,
        .baseBlock = 0x0100,
    },
    [B_WIN_LEVEL_UP_BANNER] = {
        .bg = 2,
        .tilemapLeft = 18,
        .tilemapTop = 0,
        .width = 12,
        .height = 3,
        .paletteNum = 6,
        .baseBlock = 0x016e,
    },
    [B_WIN_VS_PLAYER] = {
        .bg = 1,
        .tilemapLeft = 2,
        .tilemapTop = 3,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0020,
    },
    [B_WIN_VS_OPPONENT] = {
        .bg = 2,
        .tilemapLeft = 2,
        .tilemapTop = 3,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0040,
    },
    [B_WIN_VS_MULTI_PLAYER_1] = {
        .bg = 1,
        .tilemapLeft = 2,
        .tilemapTop = 2,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0020,
    },
    [B_WIN_VS_MULTI_PLAYER_2] = {
        .bg = 2,
        .tilemapLeft = 2,
        .tilemapTop = 2,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0040,
    },
    [B_WIN_VS_MULTI_PLAYER_3] = {
        .bg = 1,
        .tilemapLeft = 2,
        .tilemapTop = 6,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0060,
    },
    [B_WIN_VS_MULTI_PLAYER_4] = {
        .bg = 2,
        .tilemapLeft = 2,
        .tilemapTop = 6,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0080,
    },
    [B_WIN_VS_OUTCOME_DRAW] = {
        .bg = 0,
        .tilemapLeft = 12,
        .tilemapTop = 2,
        .width = 6,
        .height = 2,
        .paletteNum = 0,
        .baseBlock = 0x00a0,
    },
    [B_WIN_VS_OUTCOME_LEFT] = {
        .bg = 0,
        .tilemapLeft = 4,
        .tilemapTop = 2,
        .width = 7,
        .height = 2,
        .paletteNum = 0,
        .baseBlock = 0x00a0,
    },
    [B_WIN_VS_OUTCOME_RIGHT] = {
        .bg = 0,
        .tilemapLeft = 19,
        .tilemapTop = 2,
        .width = 7,
        .height = 2,
        .paletteNum = 0,
        .baseBlock = 0x00b0,
    },
    [B_WIN_MOVE_DESCRIPTION] = {
        .bg = 0,
        .tilemapLeft = 1,
        .tilemapTop = 47,
        .width = 18,
        .height = 6,
        .paletteNum = 5,
        .baseBlock = 0x0350,
    },
    [B_WIN_OAK_OLD_MAN] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 15,
        .width = 26,
        .height = 4,
        .paletteNum = 7,
        .baseBlock = 0x090
    },
    DUMMY_WIN_TEMPLATE
};

static const struct WindowTemplate sBattleArenaWindowTemplates[] =
{
    [B_WIN_MSG] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 15,
        .width = 26,
        .height = 4,
        .paletteNum = 0,
        .baseBlock = 0x0090,
    },
    [B_WIN_ACTION_PROMPT] = {
        .bg = 0,
        .tilemapLeft = 1,
        .tilemapTop = 35,
        .width = 14,
        .height = 4,
        .paletteNum = 0,
        .baseBlock = 0x01c0,
    },
    [B_WIN_ACTION_MENU] = {
        .bg = 0,
        .tilemapLeft = 17,
        .tilemapTop = 35,
        .width = 12,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x0190,
    },
    [B_WIN_MOVE_NAME_1] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 55,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0300,
    },
    [B_WIN_MOVE_NAME_2] = {
        .bg = 0,
        .tilemapLeft = 11,
        .tilemapTop = 55,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0310,
    },
    [B_WIN_MOVE_NAME_3] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 57,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0320,
    },
    [B_WIN_MOVE_NAME_4] = {
        .bg = 0,
        .tilemapLeft = 11,
        .tilemapTop = 57,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0330,
    },
    [B_WIN_PP] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 55,
        .width = 4,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0290,
    },
    [B_WIN_DUMMY] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 57,
        .width = 0,
        .height = 0,
        .paletteNum = 5,
        .baseBlock = 0x0298,
    },
    [B_WIN_PP_REMAINING] = {
        .bg = 0,
        .tilemapLeft = 25,
        .tilemapTop = 55,
        .width = 4,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0298,
    },
    [B_WIN_MOVE_TYPE] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 57,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x02a0,
    },
    [B_WIN_SWITCH_PROMPT] = {
        .bg = 0,
        .tilemapLeft = 21,
        .tilemapTop = 55,
        .width = 8,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x02b0,
    },
    [B_WIN_YESNO] = {
        .bg = 0,
        .tilemapLeft = 26,
        .tilemapTop = 9,
        .width = 3,
        .height = 4,
        .paletteNum = 5,
        .baseBlock = 0x0100,
    },
    [B_WIN_LEVEL_UP_BOX] = {
        .bg = 1,
        .tilemapLeft = 19,
        .tilemapTop = 8,
        .width = 10,
        .height = 11,
        .paletteNum = 5,
        .baseBlock = 0x0100,
    },
    [B_WIN_LEVEL_UP_BANNER] = {
        .bg = 2,
        .tilemapLeft = 18,
        .tilemapTop = 0,
        .width = 12,
        .height = 3,
        .paletteNum = 6,
        .baseBlock = 0x016e,
    },
    [ARENA_WIN_PLAYER_NAME] = {
        .bg = 0,
        .tilemapLeft = 6,
        .tilemapTop = 1,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0100,
    },
    [ARENA_WIN_VS] = {
        .bg = 0,
        .tilemapLeft = 14,
        .tilemapTop = 1,
        .width = 2,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0110,
    },
    [ARENA_WIN_OPPONENT_NAME] = {
        .bg = 0,
        .tilemapLeft = 16,
        .tilemapTop = 1,
        .width = 8,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0114,
    },
    [ARENA_WIN_MIND] = {
        .bg = 0,
        .tilemapLeft = 12,
        .tilemapTop = 4,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0124,
    },
    [ARENA_WIN_SKILL] = {
        .bg = 0,
        .tilemapLeft = 12,
        .tilemapTop = 6,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0130,
    },
    [ARENA_WIN_BODY] = {
        .bg = 0,
        .tilemapLeft = 12,
        .tilemapTop = 8,
        .width = 6,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x013c,
    },
    [ARENA_WIN_JUDGMENT_TITLE] = {
        .bg = 0,
        .tilemapLeft = 8,
        .tilemapTop = 11,
        .width = 14,
        .height = 2,
        .paletteNum = 5,
        .baseBlock = 0x0148,
    },
    [ARENA_WIN_JUDGMENT_TEXT] = {
        .bg = 0,
        .tilemapLeft = 2,
        .tilemapTop = 15,
        .width = 26,
        .height = 4,
        .paletteNum = 7,
        .baseBlock = 0x0090,
    },
    [B_WIN_MOVE_DESCRIPTION] = {
        .bg = 0,
        .tilemapLeft = 1,
        .tilemapTop = 47,
        .width = 18,
        .height = 6,
        .paletteNum = 5,
        .baseBlock = 0x0350,
    },
    DUMMY_WIN_TEMPLATE
};

const struct WindowTemplate *const gBattleWindowTemplates[] =
{
    [B_WIN_TYPE_NORMAL] = sStandardBattleWindowTemplates,
    [B_WIN_TYPE_ARENA]  = sBattleArenaWindowTemplates,
    [B_WIN_TYPE_KANTO_TUTORIAL] = sKantoTutorialBattleWindowTemplates,
};

// If current map scene equals any of the values in sMapBattleSceneMapping,
// use its battle environment value. Otherwise, use the default.
static u8 GetBattleEnvironmentByMapScene(u8 mapBattleScene)
{
    int i;
    for (i = 0; i < NELEMS(sMapBattleSceneMapping); i++)
    {
        if (mapBattleScene == sMapBattleSceneMapping[i].mapScene)
            return sMapBattleSceneMapping[i].battleEnvironment;
    }
    return BATTLE_ENVIRONMENT_PLAIN;
}

static bool32 UseModernBattleEnvironment(void)
{
    return gSaveblock3.challengeSettings.newBackgrounds;
}

enum
{
    BATTLE_TERRAIN_TIME_DAY,
    BATTLE_TERRAIN_TIME_TWILIGHT,
    BATTLE_TERRAIN_TIME_NIGHT,
};

static u32 GetBattleTerrainTimeOfDay(void)
{
    switch (GetTimeOfDay())
    {
    case TIME_DAY:
        return BATTLE_TERRAIN_TIME_DAY;
    case TIME_MORNING:
    case TIME_EVENING:
        return BATTLE_TERRAIN_TIME_TWILIGHT;
    default:
        // The first hour of night is still fading down from evening in the
        // overworld, so keep the sunset backgrounds through it.
        if (IsBetweenHours(GetTimeOfDayHours(), NIGHT_HOUR_BEGIN, NIGHT_HOUR_BEGIN + 1))
            return BATTLE_TERRAIN_TIME_TWILIGHT;
        return BATTLE_TERRAIN_TIME_NIGHT;
    }
}

#ifdef PLATFORM_3DS
/*
 * 3DS: the top screen shows more of the battle than the GBA's 160 lines, so
 * the compositor carries the terrain above its first line, drawing the map's
 * rows 31, 30, ... 20 there (the rows the map wraps round to; HnS keeps a
 * stripe pattern in them that the GBA never shows). Those rows of both of the
 * terrain's screens are filled here from its own top row of tiles, column by
 * column:
 * - open: where the top edge is open sky (or a cave's dark), a flat tile of
 *   that colour - the trees and clouds below simply end against it;
 * - grow: where a wide mass reaches the top edge (a forest canopy, a rock
 *   wall), tiles of that mass picked from the columns around, flipped at
 *   random, so it carries on without repeating;
 * - mirror: anything else (the plain backgrounds' banded fills) its tile
 *   mirrored upwards.
 * A colour is "sky" when most of the top edge it covers lies in flat tiles;
 * colours that only appear lower down the top row (tree trunks) are never
 * grown upwards.
 */
/*
 * Art made for the strip above a background (3ds_port/art, converted by
 * gen_battle_bg_tops.py): tiles appended after its tileset, the map rows
 * just above the picture that show them (the highest repeated above them),
 * and colours of its own for palette row 3, which battles leave unused. Those
 * are given as the day's: each is recoloured as its nearest colour of the
 * background's palette is by the time of day (night, morning).
 */
struct CtrBattleBgTop
{
    const u32 *tileset;
    u16 base, count;
    const u32 *tiles;
    const u16 (*map)[64];
    const u16 *colors;
    const u8 *refs;
    const u16 *day;
};
/* A painted strip whole, for the 3DS to draw as painted: its tiles, unmerged,
 * and its four rows of map (bank 2). */
struct CtrBattleBgTopFull
{
    const u32 *tileset;
    const u32 *tiles;
    u16 count;
    const u16 (*map)[64];
};
void CtrVideo_SetBattleTopArt(const void *tiles, unsigned count, const u16 (*map)[64]);
#include "data/ctr_battle_bg_tops.h"
/* Strips painted on the exported backgrounds (gen_battle_bg_tops_painted.py). */
#include "data/ctr_battle_bg_tops_painted.h"
#include "3ds_log.h"

static const struct CtrBattleBgTop *CtrFindTerrainTop(const void *tileset)
{
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgTopsPainted); i++)
        if (sCtrBattleBgTopsPainted[i].tileset != NULL && sCtrBattleBgTopsPainted[i].tileset == tileset)
            return &sCtrBattleBgTopsPainted[i];
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgTops); i++)
        if (sCtrBattleBgTops[i].tileset == tileset)
            return &sCtrBattleBgTops[i];
    return NULL;
}

struct CtrBattleBgSides
{
    const void *tileset;
    const u32 *tiles;
    u16 count;
    const u16 (*map)[64];
};
void CtrVideo_SetBattleSideArt(const void *tiles, unsigned count, const u16 (*map)[64]);
void CtrVideo_SetBattleArtPalettes(const u16 *colors, const u8 *refs);
void CtrVideo_SetBattleSideCaughtBase(unsigned base);
/* Sides (and the row under the picture) painted on the exported backgrounds (gen_battle_bg_sides.py). */
#include "data/ctr_battle_bg_sides.h"

/* The second screen's own art (import_battle_bg_caught.py): the picture's
 * mirror image the GBA shows behind a caught Pokemon, back from its Pokedex
 * page, painted out to the 3DS's view. Every cell of the view is in it. */
#include "data/ctr_battle_bg_caught.h"

/*
 * The painted art's own colours past the background's (hns632,
 * gen_battle_bg_extra.py): row 2's entries the game's palette leaves black
 * (first..first+count-1; the caves' 8-15), and for art painted with a second
 * row, row 3's 15. Where the loaded palette has changed a colour's reference
 * entry from the art's palette file (another palette on the same tiles:
 * Groudon's battle on the cave's), the colour is that entry's there.
 */
struct CtrBattleBgExtra
{
    const u32 *key;
    u8 first, count, second;
    const u16 *colors;
    const u8 *refs;      /* | 0x80: a copy of that row-2 entry as loaded */
    const u16 *day;
    const u16 *twilight, *night;   /* colours of their own by time of day, or NULL */
};
#include "data/ctr_battle_bg_extra.h"

/*
 * Painted art in colours of its own (hns636, import_full_colour_bg.py): 16
 * palettes of 16 for its tiles at each time of day, and each colour's
 * reference entry of the background's palette (gen_battle_bg_artpal.py).
 */
struct CtrBattleBgArtPal
{
    const u32 *key;
    const u16 *day, *twilight, *night;
    const u8 *refs;
    const u16 (*own)[16];   /* the background's palette (row 2) by day, twilight, night */
};
#include "data/ctr_battle_bg_artpal.h"

/*
 * Painted art with no limit on colours (hns637; 576 x 176 layout, hns638,
 * import_576_bg.py): every pixel its own colour, the background's pictures
 * for day, twilight and night. Its art tables (sides, caught, strip) name
 * the pictures' cells, which the renderer draws from the picture for the
 * battle's time of day.
 *
 * hns693: the release holds the user's finished pictures whole, boxes
 * included, in their own 8-bit colours (romfs:/battle/bg/, HBG8; the user's
 * decision of 2026-12-01, a named exception in the release audit). A battle
 * reads them (CtrVideo_SetBattleDirectArt). CtrBattleBg_BuildFinished, which
 * finished them on the console from the player's ROM (hns638-692), is no
 * longer called.
 */
struct CtrBattleBgDirect
{
    const void *key;
    const char *name;
    const u32 *tiles, *map;   /* the game's own, for the boxes */
    const u16 *own[3];   /* the palette each picture goes with: day, twilight, night */
};
#include "data/ctr_battle_bg_direct.h"
int CtrVideo_SetBattleDirectArt(const char *name, unsigned picture, const u16 *own);
void CtrVideo_SetBattleDirectArtOn(int on);
void CtrVideo_BattleDirectArtReset(void);
u32 CtrData_EngineAbi(void);

static void CtrDirectArt(const void *art)
{
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgDirect); i++)
        if (sCtrBattleBgDirect[i].key != NULL && sCtrBattleBgDirect[i].key == art)
        {
            u32 time = GetBattleTerrainTimeOfDay();
            u32 k = time == BATTLE_TERRAIN_TIME_NIGHT ? 2 : time == BATTLE_TERRAIN_TIME_TWILIGHT ? 1 : 0;
            u16 own[16];

            /* Copied as the game copies its graphics: the symbol may stand
             * for a file in the data pack. */
            CpuCopy16(sCtrBattleBgDirect[i].own[k], own, sizeof(own));
            CtrVideo_SetBattleDirectArt(sCtrBattleBgDirect[i].name, k, own);
            return;
        }
    CtrVideo_SetBattleDirectArt(NULL, 0, NULL);
}

#define CTR_BGF_PATH "sdmc:/3ds/hns3ds/battle_bg.bin"
/* 2: the boxes' band blended with the fade paintings (HBG4, hns640). */
#define CTR_BGF_VERSION 2
#define CTR_BGF_W 72                 /* cells across: 576 pixels */
#define CTR_BGF_CELLS (72 * 22)

struct CtrBgfEntry
{
    char name[24];
    u32 offset;
    u16 cells, pictures;
};

static bool8 CtrBgfValid(void)
{
    FILE *f = fopen(CTR_BGF_PATH, "rb");
    u32 head[4];
    bool8 ok = FALSE;

    if (f == NULL)
        return FALSE;
    ok = fread(head, 4, 4, f) == 4 && memcmp(head, "HBF1", 4) == 0 && head[1] == CTR_BGF_VERSION
      && head[2] == CtrData_EngineAbi() && head[3] == ARRAY_COUNT(sCtrBattleBgDirect);
    fclose(f);
    return ok;
}

/* One picture's two boxes: the ROM's battle picture (its map's first screen,
 * columns 0-29, rows 0-13) at cells (4, 3), its caught picture (the second
 * screen) at (4, 39); each pixel the palette's colour plus the paintings'
 * change for that entry, its reference entry the palette entry itself. */
/*
 * The fade paintings' band (HBG4): inside each box, 16 pixels from its edge,
 * the painting blended over the ROM's picture by this alpha (0-255) of the
 * distance from the edge, a half cosine (import_576_bg.py's BAND).
 */
static const u8 sCtrBgfBand[16] = {254, 250, 240, 226, 208, 188, 165, 140, 115, 90, 67, 47, 29, 15, 5, 1};

static u16 CtrBgfBlend(u16 paint, u16 rom, u32 alpha)
{
    u16 c = 0x8000;

    for (u32 ch = 0; ch < 3; ch++)
    {
        u32 p = (paint >> (ch * 5)) & 31, r = (rom >> (ch * 5)) & 31;

        c |= ((p * alpha + r * (255 - alpha) + 127) / 255) << (ch * 5);
    }
    return c;
}

static void CtrBgfBoxes(u16 *colors, u8 *refs, const u8 *tiles, u32 tileBytes, const u16 *map,
                        const u16 *pal, const s8 *delta)
{
    u16 table[16];

    for (u32 e = 0; e < 16; e++)
    {
        u16 c = 0;

        for (u32 ch = 0; ch < 3; ch++)
        {
            s32 v = ((pal[e] >> (ch * 5)) & 31) + delta[e * 3 + ch];

            c |= (v < 0 ? 0 : v > 31 ? 31 : v) << (ch * 5);
        }
        table[e] = c | 0x8000;
    }
    for (u32 s = 0; s < 2; s++)
        for (u32 r = 0; r < 14; r++)
            for (u32 c = 0; c < 30; c++)
            {
                u16 entry = map[s * 1024 + r * 32 + c];
                u32 tile = (entry & 0x3FF) * 32;
                bool32 hf = (entry & 0x400) != 0, vf = (entry & 0x800) != 0;
                u32 cell = (4 + r) * CTR_BGF_W + (s ? 39 : 3) + c;

                for (u32 p = 0; p < 64; p++)
                {
                    u32 px = p & 7, py = p >> 3;
                    u32 sx = hf ? 7 - px : px, sy = vf ? 7 - py : py;
                    u32 at = tile + (sy * 8 + sx) / 2;
                    u32 idx = at < tileBytes ? (tiles[at] >> ((sx & 1) * 4)) & 15 : 0;
                    u8 *ref = &refs[cell * 32 + p / 2];
                    /* The band: the painting's colour there (HBG4), the
                     * ROM's picture under it by distance from the edge. */
                    u32 bx = c * 8 + px, by = r * 8 + py;
                    u32 d = bx < 239 - bx ? bx : 239 - bx;
                    u16 paint = colors[cell * 64 + p];

                    if (by < d) d = by;
                    if (111 - by < d) d = 111 - by;
                    colors[cell * 64 + p] = paint & 0x8000 && d < ARRAY_COUNT(sCtrBgfBand)
                                          ? CtrBgfBlend(paint, table[idx], sCtrBgfBand[d]) : table[idx];
                    *ref = (p & 1) ? (*ref & 0x0F) | (idx << 4) : (*ref & 0xF0) | idx;
                }
            }
}

/*
 * Called once at the start, after the game's data is ready (3ds_platform.c):
 * nothing to do while the finished pictures on the SD card are this build's.
 * `status` shows progress (NULL text: done).
 */
/* Why the last build failed, for the log. */
char gCtrBattleBgError[128];

bool8 CtrBattleBg_BuildFinished(void (*status)(const char *text, s32 percent))
{
    const u32 count = ARRAY_COUNT(sCtrBattleBgDirect);
    struct CtrBgfEntry *dir = NULL;
    u16 *colors = NULL;
    u8 *refs = NULL, *tiles = NULL;
    u16 *map = NULL;
    FILE *out = NULL;
    u32 head[4] = {0, CTR_BGF_VERSION, 0, 0};
    bool8 ok = FALSE;

    if (CtrBgfValid())
    {
        status(NULL, 100);
        return TRUE;
    }
    status("Making the battle backgrounds", 0);
    /* Before AgbMain: the game's decompressors take their buffers from its
     * heap, set up here (AgbMain sets it up again from scratch). */
    InitHeap(gHeap, HEAP_SIZE);
    head[2] = CtrData_EngineAbi();
    head[3] = count;
    memcpy(head, "HBF1", 4);
    dir = calloc(count, sizeof(*dir));
    colors = malloc(CTR_BGF_CELLS * 128);
    refs = malloc(CTR_BGF_CELLS * 32);
    out = fopen(CTR_BGF_PATH ".part", "wb");
    if (dir == NULL || colors == NULL || refs == NULL || out == NULL
     || fwrite(head, 4, 4, out) != 4 || fwrite(dir, sizeof(*dir), count, out) != count)
    {
        snprintf(gCtrBattleBgError, sizeof(gCtrBattleBgError), "no memory or %s.part not writable", CTR_BGF_PATH);
        goto done;
    }
    for (u32 i = 0; i < count; i++)
    {
        const struct CtrBattleBgDirect *e = &sCtrBattleBgDirect[i];
        char path[64];
        u8 h[8];
        u32 cells, pictures, tileBytes, mapBytes;
        FILE *in;

        snprintf(path, sizeof(path), "romfs:/battle/bg/%s.bin", e->name);
        in = fopen(path, "rb");
        /* HBG4: HBG3 with the fade paintings' band in the boxes (CtrBgfBoxes). */
        if (in == NULL || fread(h, 1, 8, in) != 8 || (memcmp(h, "HBG3", 4) != 0 && memcmp(h, "HBG4", 4) != 0))
        {
            snprintf(gCtrBattleBgError, sizeof(gCtrBattleBgError), "%s missing or not HBG3/HBG4", path);
            if (in != NULL)
                fclose(in);
            goto done;
        }
        cells = h[4] | h[5] << 8;
        pictures = h[6] | h[7] << 8;
        tileBytes = GetDecompressedDataSize(e->tiles);
        mapBytes = GetDecompressedDataSize(e->map);
        tiles = malloc(tileBytes);
        map = malloc(mapBytes > 4096 ? mapBytes : 4096);
        if (cells != CTR_BGF_CELLS || pictures == 0 || pictures > 3 || tiles == NULL || map == NULL)
        {
            snprintf(gCtrBattleBgError, sizeof(gCtrBattleBgError), "%s: cells %lu pictures %lu tiles %lu map %lu",
                     e->name, (unsigned long)cells, (unsigned long)pictures, (unsigned long)tileBytes,
                     (unsigned long)mapBytes);
            fclose(in);
            goto done;
        }
        memset(map, 0, mapBytes > 4096 ? mapBytes : 4096);
        DecompressDataWithHeaderWram(e->tiles, tiles);
        DecompressDataWithHeaderWram(e->map, map);
        snprintf(dir[i].name, sizeof(dir[i].name), "%s", e->name);
        dir[i].offset = ftell(out);
        dir[i].cells = cells;
        dir[i].pictures = pictures;
        for (u32 k = 0; k < pictures; k++)
        {
            s8 delta[48];
            u16 pal[16];

            if (fread(delta, 1, 48, in) != 48 || fread(colors, 128, cells, in) != cells
             || fread(refs, 32, cells, in) != cells)
            {
                snprintf(gCtrBattleBgError, sizeof(gCtrBattleBgError), "%s: picture %lu short", e->name, (unsigned long)k);
                fclose(in);
                goto done;
            }
            CpuCopy16(e->own[pictures == 1 ? 0 : k], pal, sizeof(pal));
            CtrBgfBoxes(colors, refs, tiles, tileBytes, map, pal, delta);
            if (fwrite(colors, 128, cells, out) != cells || fwrite(refs, 32, cells, out) != cells)
            {
                snprintf(gCtrBattleBgError, sizeof(gCtrBattleBgError), "%s: SD card write failed", e->name);
                fclose(in);
                goto done;
            }
        }
        fclose(in);
        free(tiles);
        free(map);
        tiles = NULL;
        map = NULL;
        status("Making the battle backgrounds", (i + 1) * 100 / count);
    }
    if (fseek(out, 16, SEEK_SET) != 0 || fwrite(dir, sizeof(*dir), count, out) != count)
    {
        snprintf(gCtrBattleBgError, sizeof(gCtrBattleBgError), "directory write failed");
        goto done;
    }
    ok = TRUE;
done:
    if (out != NULL && fclose(out) != 0)
        ok = FALSE;
    if (ok)
    {
        remove(CTR_BGF_PATH);
        ok = rename(CTR_BGF_PATH ".part", CTR_BGF_PATH) == 0;
        if (!ok)
            snprintf(gCtrBattleBgError, sizeof(gCtrBattleBgError), "rename to %s failed", CTR_BGF_PATH);
    }
    else
        remove(CTR_BGF_PATH ".part");
    free(dir);
    free(colors);
    free(refs);
    free(tiles);
    free(map);
    CtrVideo_BattleDirectArtReset();
    status(NULL, ok ? 100 : -1);
    return ok;
}

/* After the background's palette is loaded: its art's own palettes for this
 * battle's time of day, or none (every other background's art as before). */
static void CtrPaintedArtPalettes(const void *art)
{
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgArtPal); i++)
    {
        const struct CtrBattleBgArtPal *e = &sCtrBattleBgArtPal[i];
        u32 time;

        if (e->key == NULL || e->key != art)
            continue;
        time = GetBattleTerrainTimeOfDay();
        if (e->own != NULL)
        {
            /* Another palette on the same tiles than this time's own (Pond in
             * a cave, Water's Kyogre palette): more than two entries apart
             * (one may be a colour set after loading, the gray caves' line).
             * Each colour moved by its reference entry's difference from
             * the day palette. */
            static u16 sMoved[256];
            const u16 *own = e->own[time == BATTLE_TERRAIN_TIME_NIGHT ? 2 : time == BATTLE_TERRAIN_TIME_TWILIGHT ? 1 : 0];
            const u16 *now = &gPlttBufferUnfaded[BG_PLTT_ID(2)];
            u32 apart = 0;

            for (u32 k = 1; k < 16; k++)
                apart += now[k] != own[k];
            if (apart > 2)
            {
                for (u32 k = 0; k < 256; k++)
                {
                    u32 r = e->refs[k] & 15;
                    u16 out = 0;

                    for (u32 shift = 0; shift <= 10 && (k & 15); shift += 5)
                    {
                        s32 v = ((e->day[k] >> shift) & 31) + ((now[r] >> shift) & 31) - ((e->own[0][r] >> shift) & 31);

                        out |= (v < 0 ? 0 : v > 31 ? 31 : v) << shift;
                    }
                    sMoved[k] = out;
                }
                CtrVideo_SetBattleArtPalettes(sMoved, e->refs);
                return;
            }
        }
        CtrVideo_SetBattleArtPalettes(time == BATTLE_TERRAIN_TIME_NIGHT ? e->night
                                      : time == BATTLE_TERRAIN_TIME_TWILIGHT ? e->twilight : e->day, e->refs);
        return;
    }
    CtrVideo_SetBattleArtPalettes(NULL, NULL);
}

/* After the background's palette is loaded. TRUE if the art has a row 3 of
 * its own (the strip's colours are then not loaded there). */
static bool32 CtrPaintedExtraColours(const void *art)
{
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgExtra); i++)
    {
        const struct CtrBattleBgExtra *e = &sCtrBattleBgExtra[i];
        u16 colors[8 + 15];
        u32 n = e->count + e->second;

        if (e->key == NULL || e->key != art)
            continue;
        for (u32 k = 0; k < n; k++)
        {
            u16 now = gPlttBufferUnfaded[BG_PLTT_ID(2) + (e->refs[k] & 15)];

            /* A copy of one of the background's own colours: as loaded, so it
             * changes with the time of day's palette as that colour does. */
            if (e->refs[k] & 0x80)
            {
                colors[k] = now;
                continue;
            }
            /* Clouds and far hills that follow the sky (hns635). */
            if (e->night != NULL)
            {
                u32 time = GetBattleTerrainTimeOfDay();

                colors[k] = time == BATTLE_TERRAIN_TIME_NIGHT ? e->night[k]
                          : time == BATTLE_TERRAIN_TIME_TWILIGHT ? e->twilight[k] : e->colors[k];
                continue;
            }

            /* Another palette on the same tiles (Groudon's battle on the
             * cave's art): the colour its reference entry has there - the art
             * as it was in seven colours - since scaling each channel by
             * that palette's made patches of unrelated colours. */
            colors[k] = now == e->day[e->refs[k]] ? e->colors[k] : now;
        }
        if (e->count)
            LoadPalette(colors, BG_PLTT_ID(2) + e->first, PLTT_SIZEOF(e->count));
        if (e->second)
            LoadPalette(colors + e->count, BG_PLTT_ID(3) + 1, PLTT_SIZEOF(e->second));
        return e->second != 0;
    }
    return FALSE;
}
/* The terrain loaded last, for it. */
static const void *sCtrTerrainTileset;

/* That art in place of the first screen's, the map left where it is
 * (battle_script_commands.c, Cmd_displaydexinfo). */
bool8 CtrBattleBg_ShowCaughtArt(void)
{
    bool8 shown = FALSE;

    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgCaughtSides); i++)
        if (sCtrBattleBgCaughtSides[i].tileset != NULL && sCtrBattleBgCaughtSides[i].tileset == sCtrTerrainTileset)
        {
            CtrVideo_SetBattleSideArt(sCtrBattleBgCaughtSides[i].tiles, sCtrBattleBgCaughtSides[i].count,
                                      sCtrBattleBgCaughtSides[i].map);
            shown = TRUE;
        }
    if (!shown)
        return FALSE;
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgCaughtTops); i++)
        if (sCtrBattleBgCaughtTops[i].tileset != NULL && sCtrBattleBgCaughtTops[i].tileset == sCtrTerrainTileset)
            CtrVideo_SetBattleTopArt(sCtrBattleBgCaughtTops[i].tiles, sCtrBattleBgCaughtTops[i].count,
                                     sCtrBattleBgCaughtTops[i].map);
    /* The terrain's pictures (hns637), turned off by setting the art. */
    CtrVideo_SetBattleDirectArtOn(TRUE);
    return TRUE;
}

/*
 * The two screens' paintings as one, for the intro's slide across the map
 * (the GBA's own: from its second screen, the picture the caught Pokemon is
 * shown on, to its first): the first screen's art with the second's where the
 * map has the second screen, columns 33-60 - its picture's columns 1-28 and
 * the strip above them - in place of the first's mirror image, which had the
 * first screen's platforms and no painting of its own. Columns 61-63 of the
 * second, for the start of the slide (3ds_video.c, CtrVideo_SetBattleSlideArt).
 * FALSE when a terrain has not got all four paintings, or they do not fit.
 */
void CtrVideo_SetBattleSlideArt(const u16 (*side)[8], const u16 (*top)[8]);
#define CTR_SIDE_TILES 2048
#define CTR_TOP_TILES 512

static u16 CtrFusedEntry(u16 entry, u32 base)
{
    return entry == 0xFFFF ? 0xFFFF : (entry & 0xFC00) | ((entry & 0x3FF) + base);
}

static bool32 CtrFuseTerrainArt(const void *tileset)
{
    static u32 sideTiles[CTR_SIDE_TILES * 8], topTiles[CTR_TOP_TILES * 8];
    static u16 sideMap[20][64], topMap[4][64], slideSide[20][8], slideTop[4][8];
    const struct CtrBattleBgSides *side = NULL, *caught = NULL;
    const struct CtrBattleBgTopFull *top = NULL, *caughtTop = NULL;

    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgSides); i++)
        if (sCtrBattleBgSides[i].tileset != NULL && sCtrBattleBgSides[i].tileset == tileset)
            side = &sCtrBattleBgSides[i];
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgCaughtSides); i++)
        if (sCtrBattleBgCaughtSides[i].tileset != NULL && sCtrBattleBgCaughtSides[i].tileset == tileset)
            caught = &sCtrBattleBgCaughtSides[i];
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgTopsFull); i++)
        if (sCtrBattleBgTopsFull[i].tileset != NULL && sCtrBattleBgTopsFull[i].tileset == tileset)
            top = &sCtrBattleBgTopsFull[i];
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgCaughtTops); i++)
        if (sCtrBattleBgCaughtTops[i].tileset != NULL && sCtrBattleBgCaughtTops[i].tileset == tileset)
            caughtTop = &sCtrBattleBgCaughtTops[i];
    if (side == NULL || caught == NULL || top == NULL || caughtTop == NULL
     || side->count + caught->count > CTR_SIDE_TILES || top->count + caughtTop->count > CTR_TOP_TILES)
        return FALSE;

    memcpy(sideTiles, side->tiles, side->count * 32);
    memcpy(sideTiles + side->count * 8, caught->tiles, caught->count * 32);
    memcpy(sideMap, side->map, sizeof(sideMap));
    for (u32 row = 0; row < 20; row++)
    {
        // Map column 32 + j is the second picture's column j: cell 6 + j of
        // its art's rows; its right margin is cells 3 and 4.
        for (u32 col = 33; col <= 60; col++)
            sideMap[row][36 + col - 33] = CtrFusedEntry(caught->map[row][6 + col - 32], 0);
        // Columns 29-32, 61-63 and 0 as the second screen has them: its left
        // margin and first column, its last column and right margin.
        {
            static const u8 sCells[8] = {0, 1, 2, 6, 6 + 29, 3, 4, 5};

            for (u32 k = 0; k < 8; k++)
                slideSide[row][k] = CtrFusedEntry(caught->map[row][sCells[k]], 0);
        }
    }
    memcpy(topTiles, top->tiles, top->count * 32);
    memcpy(topTiles + top->count * 8, caughtTop->tiles, caughtTop->count * 32);
    memcpy(topMap, top->map, sizeof(topMap));
    for (u32 row = 0; row < 4; row++)
    {
        // The strip's map is by the second picture's column, its margin after.
        for (u32 col = 33; col <= 60; col++)
            topMap[row][col] = CtrFusedEntry(caughtTop->map[row][col - 32], top->count);
        {
            static const u8 sCells[8] = {61, 62, 63, 0, 29, 30, 31, 32};

            for (u32 k = 0; k < 8; k++)
                slideTop[row][k] = CtrFusedEntry(caughtTop->map[row][sCells[k]], top->count);
        }
    }
    CtrVideo_SetBattleSideArt(sideTiles, side->count + caught->count, sideMap);
    CtrVideo_SetBattleSideCaughtBase(side->count);
    CtrVideo_SetBattleTopArt(topTiles, top->count + caughtTop->count, topMap);
    CtrVideo_SetBattleSlideArt(slideSide, slideTop);
    return TRUE;
}

static bool32 CtrPaintedTerrainTop(const void *tileset)
{
    const struct CtrBattleBgTop *top = CtrFindTerrainTop(tileset);
    u16 *map = (u16 *)BG_SCREEN_ADDR(26);
    bool32 fused;

    sCtrTerrainTileset = tileset;
    CtrVideo_SetBattleTopArt(NULL, 0, NULL);
    CtrVideo_SetBattleSideArt(NULL, 0, NULL);
    fused = CtrFuseTerrainArt(tileset);
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgSides) && !fused; i++)
        if (sCtrBattleBgSides[i].tileset != NULL && sCtrBattleBgSides[i].tileset == tileset)
            CtrVideo_SetBattleSideArt(sCtrBattleBgSides[i].tiles, sCtrBattleBgSides[i].count,
                                      sCtrBattleBgSides[i].map);
    if (top == NULL)
        return FALSE;
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgTopsFull) && !fused; i++)
        if (sCtrBattleBgTopsFull[i].tileset != NULL && sCtrBattleBgTopsFull[i].tileset == tileset)
            CtrVideo_SetBattleTopArt(sCtrBattleBgTopsFull[i].tiles, sCtrBattleBgTopsFull[i].count,
                                     sCtrBattleBgTopsFull[i].map);
    memcpy((u8 *)BG_CHAR_ADDR(2) + top->base * 32, top->tiles, top->count * 32);
    for (u32 row = 20; row < 32; row++)
    {
        u32 from = row < 32 - CTR_TOP_ROWS ? 0 : row - (32 - CTR_TOP_ROWS);
        /* Above the strip, the 3DS's top lines: its first row mirrored, then
         * again as it is, so the art runs on without a seam. Repeated as it is
         * the row's bottom edge sat on its top one, the art cut short there. */
        u16 flip = row < 32 - CTR_TOP_ROWS && ((32 - CTR_TOP_ROWS - row) & 1) ? 0x800 : 0;

        for (u32 col = 0; col < 64; col++)
            map[(col >> 5) * 1024 + row * 32 + (col & 31)] = top->map[from][col] ^ flip;
    }
    return TRUE;
}

/* After the background's palette is loaded: the strip's own colours, in row 3. */
static void CtrPaintedTerrainTopPalette(const void *tileset)
{
    const struct CtrBattleBgTop *top = CtrFindTerrainTop(tileset);
    u16 colors[15];

    if (top == NULL)
        return;
    for (u32 i = 0; i < 15; i++)
    {
        u16 day = top->day[top->refs[i]], now = gPlttBufferUnfaded[BG_PLTT_ID(2) + top->refs[i]];
        u16 c = top->colors[i], out = 0;

        for (u32 shift = 0; shift <= 10; shift += 5)
        {
            u32 d = (day >> shift) & 31, n = (now >> shift) & 31, v = (c >> shift) & 31;

            v = d ? v * n / d : n;
            out |= (v > 31 ? 31 : v) << shift;
        }
        colors[i] = out;
    }
    LoadPalette(colors, BG_PLTT_ID(3) + 1, sizeof(colors));
}

/*
 * The row of the map just below the picture (map row 14, lines 112-119): the
 * GBA's text box covered it, and its maps leave it empty; the 3DS's box
 * starts a few lines lower, and those lines show. Art painted for it
 * (gen_battle_bg_bottoms.py: tiles after the tileset and the top strip's,
 * palette row 2), or else the picture's last row mirrored, so the player's
 * platform, of which the map holds the top half, closes as an ellipse.
 */
struct CtrBattleBgBottom
{
    const u32 *tileset;
    u16 base, count;
    const u32 *tiles;
    const u16 *map;
};
#include "data/ctr_battle_bg_bottoms.h"

static void CtrTerrainBottom(const void *tileset)
{
    u16 *map = (u16 *)BG_SCREEN_ADDR(26);
    u32 i, col;

    for (i = 0; i < ARRAY_COUNT(sCtrBattleBgBottoms); i++)
    {
        const struct CtrBattleBgBottom *bottom = &sCtrBattleBgBottoms[i];

        if (bottom->tileset != tileset)
            continue;
        memcpy((u8 *)BG_CHAR_ADDR(2) + bottom->base * 32, bottom->tiles, bottom->count * 32);
        for (col = 0; col < 64; col++)
            map[(col >> 5) * 1024 + 14 * 32 + (col & 31)] = bottom->map[col];
        return;
    }
    for (col = 0; col < 64; col++)
    {
        u32 at = (col >> 5) * 1024 + (col & 31);

        map[at + 14 * 32] = map[at + 13 * 32] ^ 0x800;
    }
}

#define CTR_TERRAIN_COLUMNS 64
#define CTR_TERRAIN_BANDS 12
#define CTR_NO_SKY 0xFFFF

static u32 CtrTerrainHash(u32 a)
{
    a *= 2654435761u;
    a ^= a >> 15;
    a *= 0x2c1b3c6du;
    a ^= a >> 12;
    return a;
}

static u16 *CtrTerrainEntryPtr(u32 col, u32 row)
{
    return (u16 *)BG_SCREEN_ADDR(26) + (col >> 5) * 1024 + row * 32 + (col & 31);
}

/* The colour (palette bank << 4 | index) of pixel (x, y) of a map entry. */
static u8 CtrTerrainPixel(u16 entry, u32 x, u32 y)
{
    const u8 *chars = (const u8 *)BG_CHAR_ADDR(2);
    u32 tile = entry & 0x3FF, sx = (entry & 0x400) ? 7 - x : x, sy = (entry & 0x800) ? 7 - y : y;
    u8 byte;

    if (tile * 32 >= 0x4000)
        return entry >> 12 << 4;
    byte = chars[tile * 32 + sy * 4 + sx / 2];
    return (entry >> 12 << 4) | ((sx & 1) ? byte >> 4 : byte & 15);
}

static void CtrTerrainHist(u16 entry, u8 *hist, u32 y0, u32 y1)
{
    memset(hist, 0, 256);
    for (u32 y = y0; y < y1; y++)
        for (u32 x = 0; x < 8; x++)
            hist[CtrTerrainPixel(entry, x, y)]++;
}

static u8 CtrTerrainDominant(const u8 *hist)
{
    u32 best = 0;

    for (u32 k = 1; k < 256; k++)
        if (hist[k] > hist[best])
            best = k;
    return best;
}

enum { OPEN_MODE, GROW_MODE, MIRROR_MODE };
static const u8 sAutoWidths[] = {4, 8, 12};

/*
 * The indoor backgrounds (a gym's, a Gym Leader's stadium, buildings): every
 * row of tiles one tile across, a heavy band along the top edge (rows 0-1)
 * and regular stripes under it. On the GBA the band is the top of the
 * screen; on the 3DS the screen goes on above the picture, and the band came
 * out as a bar partway down. Moved up to the top of the 3DS's screen: rows
 * 20-30, the band (its first row carried on above it, beyond the top edge),
 * and rows 31, 0 and 1 the stripes, so they run on unbroken down to the
 * platforms.
 */
static bool32 CtrBandedTerrainTop(void)
{
    u16 band0 = *CtrTerrainEntryPtr(0, 0), band1 = *CtrTerrainEntryPtr(0, 1), stripes = *CtrTerrainEntryPtr(0, 2);

    if (band0 == band1 || band1 == stripes || band0 == stripes)
        return FALSE;
    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
        for (u32 row = 0; row < 5; row++)
            if (*CtrTerrainEntryPtr(col, row) != (row == 0 ? band0 : row == 1 ? band1 : stripes))
                return FALSE;
    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
    {
        for (u32 row = 20; row < 30; row++)
            *CtrTerrainEntryPtr(col, row) = band0;
        *CtrTerrainEntryPtr(col, 30) = band1;
        *CtrTerrainEntryPtr(col, 31) = stripes;
        *CtrTerrainEntryPtr(col, 0) = stripes;
        *CtrTerrainEntryPtr(col, 1) = stripes;
    }
    return TRUE;
}

/*
 * The caves: their pillars and dark hollows run into the top edge, and grown
 * or cut off above it they came out as stepped blocks. Above the picture,
 * column by column from its top row of tiles: a hollow (a tile of the
 * hollows' colour, the uniform colour most of that row's flat tiles show)
 * stays dark; a pillar's edge tile is tiled up, mirrored at every join; and
 * a tile of rock alone is carried up with rock tiles of its own colour
 * picked from the four rows below the top edge in the columns around,
 * flipped at random, so the pillar runs on up without repeating.
 */
static const u32 *const sCtrCaveTerrains[] = {
    gBattleEnvironmentTiles_CaveModern,
    gBattleEnvironmentTiles_SnowCaveModern,
    gBattleEnvironmentTiles_VolcanoModern,
    gBattleEnvironmentTiles_CaveWaterModern,
};

static bool32 CtrCaveTerrainTop(const void *tileset)
{
    u8 hist[256], count[256];
    u32 dark = 0;
    bool32 cave = FALSE;

    for (u32 i = 0; i < ARRAY_COUNT(sCtrCaveTerrains); i++)
        if (sCtrCaveTerrains[i] == tileset)
            cave = TRUE;
    if (!cave)
        return FALSE;
    memset(count, 0, sizeof(count));
    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
    {
        u8 k;

        CtrTerrainHist(*CtrTerrainEntryPtr(col, 0), hist, 0, 8);
        k = CtrTerrainDominant(hist);
        if (hist[k] >= 60)
            count[k]++;
    }
    for (u32 k = 1; k < 256; k++)
        if (count[k] > count[dark])
            dark = k;
    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
    {
        u16 top = *CtrTerrainEntryPtr(col, 0), cands[13 * 4];
        u32 count = 0, dom;
        bool32 rock;

        CtrTerrainHist(top, hist, 0, 8);
        rock = hist[dark] == 0;
        dom = CtrTerrainDominant(hist);
        if (rock)
            for (s32 d = -6; d <= 6; d++)
                for (u32 r = 0; r < 4; r++)
                {
                    u16 e = *CtrTerrainEntryPtr((col + CTR_TERRAIN_COLUMNS + d) % CTR_TERRAIN_COLUMNS, r);

                    CtrTerrainHist(e, hist, 0, 8);
                    if (hist[dark] == 0 && CtrTerrainDominant(hist) == dom)
                        cands[count++] = e;
                }
        for (u32 band = 0; band < CTR_TERRAIN_BANDS; band++)
        {
            u16 e;

            if (rock && count != 0)
            {
                u32 h = CtrTerrainHash(col * 131 + band * 7919 + 1);

                e = cands[h % count] ^ (((h >> 8) & 1) << 10) ^ (((h >> 9) & 1) << 11);
            }
            else
            {
                e = top ^ ((band & 1) ? 0 : 0x800);
            }
            *CtrTerrainEntryPtr(col, 31 - band) = e;
        }
    }
    return TRUE;
}

static void CtrMirrorTerrainTop(const void *tileset)
{
    u32 modes[3] = {0};
    static u8 sHist[CTR_TERRAIN_COLUMNS][256];
    static u8 sTop[CTR_TERRAIN_COLUMNS][256];
    static u16 sUniformEntry[256];
    static u8 sUniformCount[256];
    static u16 sTops[256], sFlat[256];
    static u16 sSky[CTR_TERRAIN_COLUMNS];
    u8 hist[256], upper[256], lower[256], dominant[CTR_TERRAIN_COLUMNS];
    u16 entry[CTR_TERRAIN_COLUMNS], cands[2 * 12 + 1];
    bool8 isSky[256], forbid[256], good[CTR_TERRAIN_COLUMNS];

    if (CtrPaintedTerrainTop(tileset))
        return;
    if (CtrBandedTerrainTop())
        return;
    if (CtrCaveTerrainTop(tileset))
        return;
    memset(sUniformCount, 0, sizeof(sUniformCount));
    memset(sTops, 0, sizeof(sTops));
    memset(sFlat, 0, sizeof(sFlat));
    memset(upper, 0, sizeof(upper));
    memset(lower, 0, sizeof(lower));

    /* The flattest tile of every colour anywhere in the picture's rows. */
    for (u32 row = 0; row < 14; row++)
    {
        for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
        {
            u16 e = *CtrTerrainEntryPtr(col, row);
            u8 k;

            CtrTerrainHist(e, hist, 0, 8);
            k = CtrTerrainDominant(hist);
            if (hist[k] >= 60 && hist[k] > sUniformCount[k])
            {
                sUniformCount[k] = hist[k];
                sUniformEntry[k] = e & ~0xC00;
            }
        }
    }
    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
    {
        entry[col] = *CtrTerrainEntryPtr(col, 0);
        CtrTerrainHist(entry[col], sHist[col], 0, 8);
        CtrTerrainHist(entry[col], sTop[col], 0, 1);
        dominant[col] = CtrTerrainDominant(sHist[col]);
        CtrTerrainHist(entry[col], hist, 0, 2);
        for (u32 k = 0; k < 256; k++)
            upper[k] |= hist[k] != 0;
        CtrTerrainHist(entry[col], hist, 3, 8);
        for (u32 k = 0; k < 256; k++)
            lower[k] |= hist[k] != 0;
        for (u32 k = 0; k < 256; k++)
            if (sTop[col][k] && sUniformCount[k])
                sTops[k] += sTop[col][k];
        if (sHist[col][dominant[col]] >= 60)
            sFlat[dominant[col]] += sTop[col][dominant[col]];
    }
    for (u32 k = 0; k < 256; k++)
    {
        isSky[k] = sUniformCount[k] && sTops[k] >= 16 && sFlat[k] * 2 >= sTops[k];
        forbid[k] = lower[k] && !upper[k];
    }
    /* The open colour each column's top edge shows, if any. */
    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
    {
        u32 best = CTR_NO_SKY;

        for (u32 k = 0; k < 256; k++)
        {
            if (!isSky[k])
                continue;
            if (best == CTR_NO_SKY || sHist[col][k] > sHist[col][best]
             || (sHist[col][k] == sHist[col][best] && sTop[col][k] > sTop[col][best]))
                best = k;
        }
        if (best != CTR_NO_SKY && !(sHist[col][best] >= 24 || sTop[col][best] >= 4))
            best = CTR_NO_SKY;
        sSky[col] = best;
    }
    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
    {
        bool32 ok = sSky[col] == CTR_NO_SKY;

        for (u32 k = 0; k < 256 && ok; k++)
            if (sHist[col][k] && (forbid[k] || isSky[k]))
                ok = FALSE;
        good[col] = ok;
    }

    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
    {
        u32 mode = MIRROR_MODE;
        u32 sky = sSky[col], count = 0, nearBest = CTR_NO_SKY, nearBestCount = 0;

        /* The open colour most of the columns around show, if any do: a
         * narrow tree or palm among them is cut off rather than grown. */
        for (s32 d = -2; d <= 2; d++)
        {
            u16 k = sSky[(col + CTR_TERRAIN_COLUMNS + d) % CTR_TERRAIN_COLUMNS];
            u32 n = 0;

            if (k == CTR_NO_SKY)
                continue;
            for (s32 d2 = -2; d2 <= 2; d2++)
                n += sSky[(col + CTR_TERRAIN_COLUMNS + d2) % CTR_TERRAIN_COLUMNS] == k;
            if (n > nearBestCount)
            {
                nearBest = k;
                nearBestCount = n;
            }
        }
        if (sky != CTR_NO_SKY)
        {
            mode = OPEN_MODE;
        }
        else if (sHist[col][dominant[col]] < 58)
        {
            for (u32 w = 0; w < ARRAY_COUNT(sAutoWidths) && count == 0; w++)
                for (s32 d = -(s32)sAutoWidths[w]; d <= (s32)sAutoWidths[w]; d++)
                {
                    u32 c = (col + CTR_TERRAIN_COLUMNS + d) % CTR_TERRAIN_COLUMNS;

                    if (good[c] && dominant[c] == dominant[col])
                        cands[count++] = c;
                }
            if (count == 0)
                for (s32 d = -12; d <= 12; d++)
                {
                    u32 c = (col + CTR_TERRAIN_COLUMNS + d) % CTR_TERRAIN_COLUMNS;

                    if (good[c])
                        cands[count++] = c;
                }
            if (nearBest != CTR_NO_SKY)
            {
                mode = OPEN_MODE;
                sky = nearBest;
            }
            else if (count != 0)
            {
                mode = GROW_MODE;
            }
        }
        /*
         * A banded fill (a gym's or a building's stripes): the tile its
         * column repeats most in the picture's rows 1-11, between the top
         * band and the player's platform - its regular stripes carried on
         * up. Mirrored, its top row of tiles (the heavy band some have along
         * the top edge) came out as thick bands above the picture.
         */
        u32 clean = CTR_NO_SKY;

        if (mode == MIRROR_MODE)
        {
            u32 bestCount = 0;

            for (u32 r = 1; r < 12; r++)
            {
                u16 e = *CtrTerrainEntryPtr(col, r);
                u32 n = 0;

                for (u32 r2 = 1; r2 < 12; r2++)
                    n += *CtrTerrainEntryPtr(col, r2) == e;
                if (n > bestCount)
                {
                    bestCount = n;
                    clean = e;
                }
            }
            if (bestCount < 4)
                clean = CTR_NO_SKY;
        }
        for (u32 band = 0; band < CTR_TERRAIN_BANDS; band++)
        {
            u16 e;

            if (mode == OPEN_MODE)
            {
                e = sUniformEntry[sky];
            }
            else if (mode == GROW_MODE)
            {
                u32 r = CtrTerrainHash(col * 131 + band * 7919 + 1);

                e = entry[cands[r % count]] ^ (((r >> 8) & 1) << 10) ^ (((r >> 9) & 1) << 11);
            }
            else if (clean != CTR_NO_SKY)
            {
                e = clean;
            }
            else
            {
                e = entry[col] ^ ((band & 1) ? 0 : 0x800);
            }
            *CtrTerrainEntryPtr(col, 31 - band) = e;
        }
        modes[mode]++;
    }
}
#endif

static void LoadBattleEnvironmentGfx(u16 environment)
{
    const void *tileset, *tilemap, *palette;

    if (environment >= NELEMS(gBattleEnvironmentInfo))
        environment = BATTLE_ENVIRONMENT_PLAIN;

    tileset = gBattleEnvironmentInfo[environment].background.tileset;
    tilemap = gBattleEnvironmentInfo[environment].background.tilemap;
    palette = gBattleEnvironmentInfo[environment].palette;

    if (UseModernBattleEnvironment())
    {
        const struct ModernBattleGfx *modern = &sModernBattleGfx[environment];
        if (modern->background.tileset)
            tileset = modern->background.tileset;
        if (modern->background.tilemap)
            tilemap = modern->background.tilemap;
        if (modern->palette)
        {
            u32 terrainTime = GetBattleTerrainTimeOfDay();
            palette = modern->palette;
            if (terrainTime == BATTLE_TERRAIN_TIME_NIGHT && modern->paletteNight)
                palette = modern->paletteNight;
            else if (terrainTime == BATTLE_TERRAIN_TIME_TWILIGHT && modern->paletteTwilight)
                palette = modern->paletteTwilight;
        }
    }

    DecompressDataWithHeaderVram(tileset, (void *)(BG_CHAR_ADDR(2)));
    DecompressDataWithHeaderVram(tilemap, (void *)(BG_SCREEN_ADDR(26)));
#ifdef PLATFORM_3DS
    {
        /*
         * The painted art is found by the terrain's tileset. Gray caves share
         * the cave's tileset in other colours, and have art of their own
         * (hns624, the user's gray panorama): found by their palette, which
         * the generated tables give in place of a tileset (GrayCaveModern).
         */
        const void *art = tileset;

        if (environment == BATTLE_ENVIRONMENT_GRAY_CAVE
         && CtrFindTerrainTop(gBattleEnvironmentPalette_GrayCaveModern) != NULL)
            art = gBattleEnvironmentPalette_GrayCaveModern;
        if (environment == BATTLE_ENVIRONMENT_GRAY_CAVE_WATER
         && CtrFindTerrainTop(gBattleEnvironmentPalette_GrayCaveWaterModern) != NULL)
            art = gBattleEnvironmentPalette_GrayCaveWaterModern;
        CtrMirrorTerrainTop(art);
        CtrTerrainBottom(tileset);
        LoadPalette(palette, BG_PLTT_ID(2), 3 * PLTT_SIZE_4BPP);
        /* The gray caves' lines in the painting's own shade (#293141, hns626),
         * lighter than the palette's near-black: the colour the user's gray
         * panorama draws them in. Gray caves' art only uses it as lines. */
        if (art == (const void *)gBattleEnvironmentPalette_GrayCaveModern
         || art == (const void *)gBattleEnvironmentPalette_GrayCaveWaterModern)
        {
            u16 line = RGB(5, 6, 8);

            LoadPalette(&line, BG_PLTT_ID(2) + 4, PLTT_SIZEOF(1));
        }
        if (!CtrPaintedExtraColours(art))
            CtrPaintedTerrainTopPalette(art);
        CtrPaintedArtPalettes(art);
        CtrDirectArt(art);
    }
#else
    LoadPalette(palette, BG_PLTT_ID(2), 3 * PLTT_SIZE_4BPP);
#endif
}

static void LoadBattleEnvironmentEntryGfx(u16 environment)
{
    const void *tileset, *tilemap;

    if (environment >= NELEMS(gBattleEnvironmentInfo))
        environment = BATTLE_ENVIRONMENT_PLAIN;

    tileset = gBattleEnvironmentInfo[environment].entry.tileset;
    tilemap = gBattleEnvironmentInfo[environment].entry.tilemap;

    if (UseModernBattleEnvironment())
    {
        const struct ModernBattleGfx *modern = &sModernBattleGfx[environment];
        if (modern->entry.tileset)
            tileset = modern->entry.tileset;
        if (modern->entry.tilemap)
            tilemap = modern->entry.tilemap;
    }

    DecompressDataWithHeaderVram(tileset, (void *)BG_CHAR_ADDR(1));
    DecompressDataWithHeaderVram(tilemap, (void *)BG_SCREEN_ADDR(28));
}

static u8 GetBattleEnvironmentOverride(void)
{
    u8 battleScene = GetCurrentMapBattleScene();

    if (TestRunner_Battle_GetForcedEnvironment()
     && gBattleEnvironmentInfo[gBattleEnvironment].background.tilemap
     && gBattleEnvironmentInfo[gBattleEnvironment].background.tileset)
    {
        return gBattleEnvironment;
    }
    else if (gBattleTypeFlags & (BATTLE_TYPE_FRONTIER | BATTLE_TYPE_LINK | BATTLE_TYPE_RECORDED_LINK | BATTLE_TYPE_EREADER_TRAINER))
        return BATTLE_ENVIRONMENT_FRONTIER;
    else if (gBattleTypeFlags & BATTLE_TYPE_LEGENDARY)
    {
        switch (GetMonData(&gEnemyParty[0], MON_DATA_SPECIES))
        {
    #if !IS_HNS
        case SPECIES_GROUDON:
            return BATTLE_ENVIRONMENT_GROUDON;
        case SPECIES_KYOGRE:
            return BATTLE_ENVIRONMENT_KYOGRE;
        case SPECIES_RAYQUAZA:
            return BATTLE_ENVIRONMENT_RAYQUAZA;
    #endif
        default:
            return gBattleEnvironment;
        }
    }
    else if (gBattleTypeFlags & BATTLE_TYPE_TRAINER)
    {
        u32 trainerClass = GetTrainerClassFromId(TRAINER_BATTLE_PARAM.opponentA);
    #if IS_HNS
        // Clair's first battle and Blaine use the volcano cave background instead of the usual stadium.
        if (TRAINER_BATTLE_PARAM.opponentA == TRAINER_CLAIR_1_HNS
         || TRAINER_BATTLE_PARAM.opponentA == TRAINER_BLAINE_HNS)
            return BATTLE_ENVIRONMENT_VOLCANO_CAVE;
    #endif
        if (trainerClass == TRAINER_CLASS_LEADER || trainerClass == TRAINER_CLASS_LEADER_FRLG || trainerClass == TRAINER_CLASS_LEADER_HNS || trainerClass == TRAINER_CLASS_LEADER_KANTO_HNS)
            return BATTLE_ENVIRONMENT_LEADER;
        else if (trainerClass == TRAINER_CLASS_CHAMPION || trainerClass == TRAINER_CLASS_CHAMPION_FRLG || trainerClass == TRAINER_CLASS_CHAMPION_HNS)
            return BATTLE_ENVIRONMENT_CHAMPION;
    }

    if (battleScene == MAP_BATTLE_SCENE_NORMAL)
        return gBattleEnvironment;

    return GetBattleEnvironmentByMapScene(battleScene);
}

void BattleInitBgsAndWindows(void)
{
    ResetBgsAndClearDma3BusyFlags(0);
    InitBgsFromTemplates(0, gBattleBgTemplates, ARRAY_COUNT(gBattleBgTemplates));

    if (gBattleTypeFlags & BATTLE_TYPE_ARENA)
    {
        gBattleScripting.windowsType = B_WIN_TYPE_ARENA;
        SetBgTilemapBuffer(1, gBattleAnimBgTilemapBuffer);
        SetBgTilemapBuffer(2, gBattleAnimBgTilemapBuffer);
    }
    else if (IS_FRLG && (gBattleTypeFlags & (BATTLE_TYPE_FIRST_BATTLE | BATTLE_TYPE_CATCH_TUTORIAL)))
    {
        gBattleScripting.windowsType = B_WIN_TYPE_KANTO_TUTORIAL;
    }
    else
    {
        gBattleScripting.windowsType = B_WIN_TYPE_NORMAL;
    }

    InitWindows(gBattleWindowTemplates[gBattleScripting.windowsType]);
    DeactivateAllTextPrinters();
}

void InitBattleBgsVideo(void)
{
    DisableInterrupts(INTR_FLAG_HBLANK);
    EnableInterrupts(INTR_FLAG_VBLANK | INTR_FLAG_VCOUNT | INTR_FLAG_TIMER3 | INTR_FLAG_SERIAL);
    BattleInitBgsAndWindows();
    SetGpuReg(REG_OFFSET_BLDCNT, 0);
    SetGpuReg(REG_OFFSET_BLDALPHA, 0);
    SetGpuReg(REG_OFFSET_BLDY, 0);
    SetGpuReg(REG_OFFSET_DISPCNT, DISPCNT_OBJWIN_ON | DISPCNT_WIN0_ON | DISPCNT_OBJ_ON | DISPCNT_OBJ_1D_MAP);
}

void LoadBattleMenuWindowGfx(void)
{
    LoadUserWindowBorderGfx(2, 0x12, BG_PLTT_ID(1));
    LoadUserWindowBorderGfx(2, 0x22, BG_PLTT_ID(1));
    LoadPalette(gBattleWindowTextPalette, BG_PLTT_ID(5), PLTT_SIZE_4BPP);

    if ((gBattleTypeFlags & (BATTLE_TYPE_ARENA | BATTLE_TYPE_POKEDUDE))
    || (IS_FRLG && (gBattleTypeFlags & BATTLE_TYPE_FIRST_BATTLE)))
    {
        // Load graphics for the Battle Arena referee's mid-battle messages.
        Menu_LoadStdPalAt(BG_PLTT_ID(7));
        LoadMessageBoxGfx(0, 0x30, BG_PLTT_ID(7));
        gPlttBufferUnfaded[BG_PLTT_ID(7) + 6] = 0;
        CpuCopy16(&gPlttBufferUnfaded[BG_PLTT_ID(7) + 6], &gPlttBufferFaded[BG_PLTT_ID(7) + 6], PLTT_SIZEOF(1));
    }
}

#ifdef PLATFORM_3DS
// The 3DS can draw the overworld in 3D in place of the battle's scenery on
// BG3. A move's background is loaded into the same BG3 (LoadMoveBg) and has to
// be shown instead, so the renderer asks which of the two BG3 holds.
static bool8 sCtrMoveBgShown;

bool8 CtrBattleBg_MoveBgShown(void)
{
    return sCtrMoveBgShown;
}

void CtrBattleBg_SetMoveBgShown(bool8 shown)
{
    sCtrMoveBgShown = shown;
}

// A move's background painted out to the 3DS's view (import_move_bg.py, the
// user's Midjourney extensions): the cells round the picture and the strip
// above it, handed to the renderer in place of the terrain's while the move's
// background is up. The terrain's come back with the terrain (the loads
// below).
struct CtrMoveBgArt
{
    u16 bgId;
    const u32 *tiles;
    u16 count;
    const u16 (*map)[64];
    const u32 *topTiles;
    u16 topCount;
    const u16 (*topMap)[64];
    // hns693: the painted tiles that are the game picture's own, left out of
    // the release (move_bg_fill.py): pairs of {target (bit 15: the strip
    // above), the picture's tile (bits 10-11: flips)}, filled from the
    // picture the game has just decompressed from the player's data.
    const u16 *fill;
    u16 fillCount;
};
#include "constants/battle_anim.h"
#include "data/ctr_move_bg_art.h"
static bool8 sCtrMoveArtShown;

bool8 CtrBattleBg_MoveArtShown(void)
{
    return sCtrMoveBgShown && sCtrMoveArtShown;
}

// A background whose whole map is one picture that repeats in every
// direction (Cosmic's starfield, made to scroll): the 3DS carries it on past
// the GBA's screen as it is, above the picture too.
static bool8 sCtrMoveBgWraps;

bool8 CtrBattleBg_MoveBgWraps(void)
{
    return sCtrMoveBgShown && sCtrMoveBgWraps;
}

// One tile of the game's picture (4 bits a pixel), flipped as asked.
static void CtrMoveArtTile(u8 *out, const u8 *in, bool8 flipX, bool8 flipY)
{
    for (u32 y = 0; y < 8; y++)
        for (u32 x = 0; x < 8; x++)
        {
            u32 sx = flipX ? 7 - x : x, sy = flipY ? 7 - y : y;
            u8 v = (in[sy * 4 + sx / 2] >> ((sx & 1) * 4)) & 15;
            u8 *b = &out[y * 4 + x / 2];

            *b = (x & 1) ? (u8)((*b & 15) | (v << 4)) : (u8)((*b & 0xF0) | v);
        }
}

// The painting's tiles with the game picture's own put back (fill), from the
// picture now in BG_CHAR_ADDR(2). Static: the renderer copies them at once.
static u32 sCtrMoveArtSide[512 * 8], sCtrMoveArtTop[512 * 8];
static u32 sCtrMoveArtFilled, sCtrMoveArtLogged;

static const u32 *CtrMoveArtFilled(const struct CtrMoveBgArt *art, bool8 top)
{
    const u32 *src = top ? art->topTiles : art->tiles;
    u32 count = top ? art->topCount : art->count;
    u32 *dst = top ? sCtrMoveArtTop : sCtrMoveArtSide;
    const u8 *picture = (const u8 *)BG_CHAR_ADDR(2);

    if (art->fillCount == 0 || count > 512)
        return src;
    memcpy(dst, src, count * 32);
    for (u32 i = 0; i < art->fillCount; i++)
    {
        u16 target = art->fill[i * 2], ref = art->fill[i * 2 + 1];

        if (((target & 0x8000) != 0) != (top != 0) || (target & 0x7FFF) >= count || (ref & 1023) >= 1024)
            continue;
        CtrMoveArtTile((u8 *)&dst[(target & 0x7FFF) * 8], picture + (ref & 1023) * 32, (ref >> 10) & 1, (ref >> 11) & 1);
        sCtrMoveArtFilled++;
    }
    return dst;
}

void CtrBattleBg_SetMoveArt(u16 bgId)
{
    sCtrMoveArtShown = FALSE;
    sCtrMoveBgWraps = bgId == BG_COSMIC;
    for (u32 i = 0; i < ARRAY_COUNT(sCtrMoveBgArt); i++)
        if (sCtrMoveBgArt[i].bgId == bgId)
        {
            const struct CtrMoveBgArt *art = &sCtrMoveBgArt[i];

            sCtrMoveArtFilled = 0;
            CtrVideo_SetBattleSideArt(CtrMoveArtFilled(art, FALSE), art->count, art->map);
            CtrVideo_SetBattleTopArt(CtrMoveArtFilled(art, TRUE), art->topCount, art->topMap);
            if (art->fillCount && sCtrMoveArtLogged < 40)
            {
                sCtrMoveArtLogged++;
                CtrLog_Write(CTR_LOG_VIDEO, "move bg %u: %lu of %u painted tiles filled from the game's picture",
                             bgId, (unsigned long)sCtrMoveArtFilled, art->fillCount);
            }
            sCtrMoveArtShown = TRUE;
            return;
        }
}
#endif

#ifdef PLATFORM_3DS
void CtrVideo_PrefetchBattleDirectArt(const char *name, unsigned picture);

/*
 * hns707: the painted picture the coming battle will want, guessed as the
 * battle transition starts (battle_transition.c) and read ahead in slices
 * over its frames: as LoadBattleEnvironmentGfx and CtrDirectArt would find
 * it, with the environment BattleIntroGetMonsData's caller will set
 * (BattleSetup_GetEnvironmentId; the player does not move in between). A
 * wrong guess costs nothing but the read: the battle reads its own picture
 * whole, as before.
 */
void CtrBattleBg_Prefetch(void)
{
    u8 saved = gBattleEnvironment;
    u16 environment;
    const void *art;

    gBattleEnvironment = BattleSetup_GetEnvironmentId();
    if (gBattleTypeFlags & BATTLE_TYPE_RECORDED)
        gBattleEnvironment = BATTLE_ENVIRONMENT_BUILDING;
    environment = GetBattleEnvironmentOverride();
    gBattleEnvironment = saved;
    if (environment >= NELEMS(gBattleEnvironmentInfo))
        environment = BATTLE_ENVIRONMENT_PLAIN;
    art = gBattleEnvironmentInfo[environment].background.tileset;
    if (UseModernBattleEnvironment() && sModernBattleGfx[environment].background.tileset)
        art = sModernBattleGfx[environment].background.tileset;
    if (environment == BATTLE_ENVIRONMENT_GRAY_CAVE
     && CtrFindTerrainTop(gBattleEnvironmentPalette_GrayCaveModern) != NULL)
        art = gBattleEnvironmentPalette_GrayCaveModern;
    if (environment == BATTLE_ENVIRONMENT_GRAY_CAVE_WATER
     && CtrFindTerrainTop(gBattleEnvironmentPalette_GrayCaveWaterModern) != NULL)
        art = gBattleEnvironmentPalette_GrayCaveWaterModern;
    for (u32 i = 0; i < ARRAY_COUNT(sCtrBattleBgDirect); i++)
        if (sCtrBattleBgDirect[i].key != NULL && sCtrBattleBgDirect[i].key == art)
        {
            u32 time = GetBattleTerrainTimeOfDay();

            CtrVideo_PrefetchBattleDirectArt(sCtrBattleBgDirect[i].name,
                                             time == BATTLE_TERRAIN_TIME_NIGHT ? 2 : time == BATTLE_TERRAIN_TIME_TWILIGHT ? 1 : 0);
            return;
        }
}
#endif

void DrawMainBattleBackground(void)
{
#ifdef PLATFORM_3DS
    sCtrMoveBgShown = FALSE;
#endif
    LoadBattleEnvironmentGfx(GetBattleEnvironmentOverride());
}

void LoadBattleTextboxAndBackground(void)
{
    DecompressDataWithHeaderVram(gBattleTextboxTiles, (void *)(BG_CHAR_ADDR(0)));
    CopyToBgTilemapBuffer(0, gBattleTextboxTilemap, 0, 0);
    CopyBgTilemapBufferToVram(0);
    LoadPalette(gBattleTextboxPalette, BG_PLTT_ID(0), 2 * PLTT_SIZE_4BPP);
    LoadBattleMenuWindowGfx();
    if (B_TERRAIN_BG_CHANGE == TRUE)
        DrawTerrainTypeBattleBackground();
    else
        DrawMainBattleBackground();
}

static void DrawLinkBattleParticipantPokeballs(u8 taskId, u8 multiplayerId, u8 bgId, u8 destX, u8 destY)
{
    s32 i;
    u16 pokeballStatuses = 0;
    u16 tiles[6];

    if (gBattleTypeFlags & BATTLE_TYPE_MULTI)
    {
        if (gTasks[taskId].data[5] != 0)
        {
            switch (multiplayerId)
            {
            case 0:
                pokeballStatuses = 0x3F & gTasks[taskId].data[3];
                break;
            case 1:
                pokeballStatuses = (0xFC0 & gTasks[taskId].data[4]) >> 6;
                break;
            case 2:
                pokeballStatuses = (0xFC0 & gTasks[taskId].data[3]) >> 6;
                break;
            case 3:
                pokeballStatuses = 0x3F & gTasks[taskId].data[4];
                break;
            }
        }
        else
        {
            switch (multiplayerId)
            {
            case 0:
                pokeballStatuses = 0x3F & gTasks[taskId].data[3];
                break;
            case 1:
                pokeballStatuses = 0x3F & gTasks[taskId].data[4];
                break;
            case 2:
                pokeballStatuses = (0xFC0 & gTasks[taskId].data[3]) >> 6;
                break;
            case 3:
                pokeballStatuses = (0xFC0 & gTasks[taskId].data[4]) >> 6;
                break;
            }
        }

        for (i = 0; i < 3; i++)
            tiles[i] = ((pokeballStatuses & (3 << (i * 2))) >> (i * 2)) + 0x6001;

        CopyToBgTilemapBufferRect_ChangePalette(bgId, tiles, destX, destY, 3, 1, 0x11);
        CopyBgTilemapBufferToVram(bgId);
    }
    else
    {
        if (multiplayerId == gBattleScripting.multiplayerId)
            pokeballStatuses = gTasks[taskId].data[3];
        else
            pokeballStatuses = gTasks[taskId].data[4];

        for (i = 0; i < 6; i++)
            tiles[i] = ((pokeballStatuses & (3 << (i * 2))) >> (i * 2)) + 0x6001;

        CopyToBgTilemapBufferRect_ChangePalette(bgId, tiles, destX, destY, 6, 1, 0x11);
        CopyBgTilemapBufferToVram(bgId);
    }
}

static void DrawLinkBattleVsScreenOutcomeText(void)
{
    if (gBattleOutcome == B_OUTCOME_DREW)
    {
        BattlePutTextOnWindow(gText_Draw, B_WIN_VS_OUTCOME_DRAW);
    }
    else if (gBattleTypeFlags & BATTLE_TYPE_MULTI)
    {
        if (gBattleOutcome == B_OUTCOME_WON)
        {
            switch (gLinkPlayers[gBattleScripting.multiplayerId].id)
            {
            case 0:
                BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_LEFT);
                BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_RIGHT);
                break;
            case 1:
                BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_RIGHT);
                BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_LEFT);
                break;
            case 2:
                BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_LEFT);
                BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_RIGHT);
                break;
            case 3:
                BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_RIGHT);
                BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_LEFT);
                break;
            }
        }
        else
        {
            switch (gLinkPlayers[gBattleScripting.multiplayerId].id)
            {
            case 0:
                BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_RIGHT);
                BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_LEFT);
                break;
            case 1:
                BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_LEFT);
                BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_RIGHT);
                break;
            case 2:
                BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_RIGHT);
                BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_LEFT);
                break;
            case 3:
                BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_LEFT);
                BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_RIGHT);
                break;
            }
        }
    }
    else if (gBattleOutcome == B_OUTCOME_WON)
    {
        if (gLinkPlayers[gBattleScripting.multiplayerId].id != 0)
        {
            BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_RIGHT);
            BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_LEFT);
        }
        else
        {
            BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_LEFT);
            BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_RIGHT);
        }
    }
    else
    {
        if (gLinkPlayers[gBattleScripting.multiplayerId].id != 0)
        {
            BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_LEFT);
            BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_RIGHT);
        }
        else
        {
            BattlePutTextOnWindow(gText_Win, B_WIN_VS_OUTCOME_RIGHT);
            BattlePutTextOnWindow(gText_Loss, B_WIN_VS_OUTCOME_LEFT);
        }
    }
}

void InitLinkBattleVsScreen(u8 taskId)
{
    struct LinkPlayer *linkPlayer;
    u8 *name;
    s32 i, palId;

    switch (gTasks[taskId].data[0])
    {
    case 0:
        if (gBattleTypeFlags & BATTLE_TYPE_MULTI)
        {
            for (i = 0; i < MAX_LINK_PLAYERS; i++)
            {
                name = gLinkPlayers[i].name;
                linkPlayer = &gLinkPlayers[i];

                switch (linkPlayer->id)
                {
                case 0:
                    BattlePutTextOnWindow(name, B_WIN_VS_MULTI_PLAYER_1);
                    DrawLinkBattleParticipantPokeballs(taskId, linkPlayer->id, 1, 2, 4);
                    break;
                case 1:
                    BattlePutTextOnWindow(name, B_WIN_VS_MULTI_PLAYER_2);
                    DrawLinkBattleParticipantPokeballs(taskId, linkPlayer->id, 2, 2, 4);
                    break;
                case 2:
                    BattlePutTextOnWindow(name, B_WIN_VS_MULTI_PLAYER_3);
                    DrawLinkBattleParticipantPokeballs(taskId, linkPlayer->id, 1, 2, 8);
                    break;
                case 3:
                    BattlePutTextOnWindow(name, B_WIN_VS_MULTI_PLAYER_4);
                    DrawLinkBattleParticipantPokeballs(taskId, linkPlayer->id, 2, 2, 8);
                    break;
                }
            }
        }
        else
        {
            u8 playerId = gBattleScripting.multiplayerId;
            u8 opponentId = playerId ^ BIT_SIDE;
            u8 opponentId_copy = opponentId;

            if (gLinkPlayers[playerId].id != 0)
                opponentId = playerId, playerId = opponentId_copy;

            name = gLinkPlayers[playerId].name;
            BattlePutTextOnWindow(name, B_WIN_VS_PLAYER);

            name = gLinkPlayers[opponentId].name;
            BattlePutTextOnWindow(name, B_WIN_VS_OPPONENT);

            DrawLinkBattleParticipantPokeballs(taskId, playerId, 1, 2, 7);
            DrawLinkBattleParticipantPokeballs(taskId, opponentId, 2, 2, 7);
        }
        gTasks[taskId].data[0]++;
        break;
    case 1:
        palId = AllocSpritePalette(TAG_VS_LETTERS);
        gPlttBufferUnfaded[OBJ_PLTT_ID(palId) + 15] = gPlttBufferFaded[OBJ_PLTT_ID(palId) + 15] = RGB_WHITE;
        gBattleStruct->linkBattleVsSpriteId_V = CreateSprite(&sVsLetter_V_SpriteTemplate, 111, 80, 0);
        gBattleStruct->linkBattleVsSpriteId_S = CreateSprite(&sVsLetter_S_SpriteTemplate, 129, 80, 0);
        gSprites[gBattleStruct->linkBattleVsSpriteId_V].invisible = TRUE;
        gSprites[gBattleStruct->linkBattleVsSpriteId_S].invisible = TRUE;
        gTasks[taskId].data[0]++;
        break;
    case 2:
        if (gTasks[taskId].data[5] != 0)
        {
            gBattle_BG1_X = -(20) - (Sin2(gTasks[taskId].data[1]) / 32);
            gBattle_BG2_X = -(140) - (Sin2(gTasks[taskId].data[2]) / 32);
            gBattle_BG1_Y = -36;
            gBattle_BG2_Y = -36;
        }
        else
        {
            gBattle_BG1_X = -(20) - (Sin2(gTasks[taskId].data[1]) / 32);
            gBattle_BG1_Y = (Cos2(gTasks[taskId].data[1]) / 32) - 164;
            gBattle_BG2_X = -(140) - (Sin2(gTasks[taskId].data[2]) / 32);
            gBattle_BG2_Y = (Cos2(gTasks[taskId].data[2]) / 32) - 164;
        }

        if (gTasks[taskId].data[2] != 0)
        {
            gTasks[taskId].data[2] -= 2;
            gTasks[taskId].data[1] += 2;
        }
        else
        {
            if (gTasks[taskId].data[5] != 0)
                DrawLinkBattleVsScreenOutcomeText();

            PlaySE(SE_M_HARDEN);
            DestroyTask(taskId);
            gSprites[gBattleStruct->linkBattleVsSpriteId_V].invisible = FALSE;
            gSprites[gBattleStruct->linkBattleVsSpriteId_S].invisible = FALSE;
            gSprites[gBattleStruct->linkBattleVsSpriteId_S].oam.tileNum += 0x40;
            gSprites[gBattleStruct->linkBattleVsSpriteId_V].data[0] = 0;
            gSprites[gBattleStruct->linkBattleVsSpriteId_S].data[0] = 1;
            gSprites[gBattleStruct->linkBattleVsSpriteId_V].data[1] = gSprites[gBattleStruct->linkBattleVsSpriteId_V].x;
            gSprites[gBattleStruct->linkBattleVsSpriteId_S].data[1] = gSprites[gBattleStruct->linkBattleVsSpriteId_S].x;
            gSprites[gBattleStruct->linkBattleVsSpriteId_V].data[2] = 0;
            gSprites[gBattleStruct->linkBattleVsSpriteId_S].data[2] = 0;
        }
        break;
    }
}

void DrawBattleEntryBackground(void)
{
    if (gBattleTypeFlags & BATTLE_TYPE_LINK)
    {
        DecompressDataWithHeaderVram(gBattleVSFrame_Gfx, (void *)(BG_CHAR_ADDR(1)));
        DecompressDataWithHeaderVram(gVsLettersGfx, (void *)OBJ_VRAM0);
        LoadPalette(gBattleVSFrame_Pal, BG_PLTT_ID(6), PLTT_SIZE_4BPP);
        SetBgAttribute(1, BG_ATTR_SCREENSIZE, 1);
        SetGpuReg(REG_OFFSET_BG1CNT, 0x5C04);
        CopyToBgTilemapBuffer(1, gBattleVSFrame_Tilemap, 0, 0);
        CopyToBgTilemapBuffer(2, gBattleVSFrame_Tilemap, 0, 0);
        CopyBgTilemapBufferToVram(1);
        CopyBgTilemapBufferToVram(2);
        SetGpuReg(REG_OFFSET_WININ, WININ_WIN0_BG1 | WININ_WIN0_BG2 | WININ_WIN0_OBJ | WININ_WIN0_CLR);
        SetGpuReg(REG_OFFSET_WINOUT, WINOUT_WIN01_BG1 | WINOUT_WIN01_BG2 | WINOUT_WIN01_OBJ | WINOUT_WIN01_CLR);
        gBattle_BG1_Y = 0xFF5C;
        gBattle_BG2_Y = 0xFF5C;
        LoadCompressedSpriteSheetUsingHeap(&sVsLettersSpriteSheet);
    }
    else if (gBattleTypeFlags & (BATTLE_TYPE_FRONTIER | BATTLE_TYPE_LINK | BATTLE_TYPE_RECORDED_LINK | BATTLE_TYPE_EREADER_TRAINER))
    {
        if (TestRunner_Battle_GetForcedEnvironment()
         && gBattleEnvironmentInfo[gBattleEnvironment].background.tilemap
         && gBattleEnvironmentInfo[gBattleEnvironment].background.tileset)
        {
            LoadBattleEnvironmentEntryGfx(gBattleEnvironment);
        }
        else if (!(gBattleTypeFlags & BATTLE_TYPE_INGAME_PARTNER) || gPartnerTrainerId > TRAINER_PARTNER(PARTNER_NONE))
        {
            LoadBattleEnvironmentEntryGfx(BATTLE_ENVIRONMENT_BUILDING);
        }
        else
        {
            // Set up bg for the multi battle intro where both teams slide in facing the screen.
            // Note Steven's multi battle (which has a dedicated back pic) is excluded above.
            SetBgAttribute(1, BG_ATTR_CHARBASEINDEX, 2);
            SetBgAttribute(2, BG_ATTR_CHARBASEINDEX, 2);
            CopyToBgTilemapBuffer(1, gMultiBattleIntroBg_Opponent_Tilemap, 0, 0);
            CopyToBgTilemapBuffer(2, gMultiBattleIntroBg_Player_Tilemap, 0, 0);
            CopyBgTilemapBufferToVram(1);
            CopyBgTilemapBufferToVram(2);
        }
    }
    else if (gBattleTypeFlags & BATTLE_TYPE_LEGENDARY)
    {
        LoadBattleEnvironmentEntryGfx(GetBattleEnvironmentOverride());
    }
    else
    {
        if (gBattleTypeFlags & BATTLE_TYPE_TRAINER)
        {
            enum TrainerClassID trainerClass = GetTrainerClassFromId(TRAINER_BATTLE_PARAM.opponentA);
            if (trainerClass == TRAINER_CLASS_LEADER || trainerClass == TRAINER_CLASS_CHAMPION)
            {
                LoadBattleEnvironmentEntryGfx(GetBattleEnvironmentOverride());
                return;
            }
        }

        LoadBattleEnvironmentEntryGfx(gBattleEnvironment);
    }
}

bool8 LoadChosenBattleElement(u8 caseId)
{
    bool8 ret = FALSE;

    switch (caseId)
    {
    case 0:
        DecompressDataWithHeaderVram(gBattleTextboxTiles, (void *)(BG_CHAR_ADDR(0)));
        break;
    case 1:
        CopyToBgTilemapBuffer(0, gBattleTextboxTilemap, 0, 0);
        CopyBgTilemapBufferToVram(0);
        break;
    case 2:
        LoadPalette(gBattleTextboxPalette, BG_PLTT_ID(0), 2 * PLTT_SIZE_4BPP);
        break;
    case 3:
        DecompressDataWithHeaderVram(gBattleEnvironmentInfo[GetBattleEnvironmentOverride()].background.tileset, (void *)(BG_CHAR_ADDR(2)));
        break;
    case 4:
#ifdef PLATFORM_3DS
        sCtrMoveBgShown = FALSE;
#endif
        DecompressDataWithHeaderVram(gBattleEnvironmentInfo[GetBattleEnvironmentOverride()].background.tilemap, (void *)(BG_SCREEN_ADDR(26)));
#ifdef PLATFORM_3DS
        CtrMirrorTerrainTop(gBattleEnvironmentInfo[GetBattleEnvironmentOverride()].background.tileset);
#endif
        break;
    case 5:
        LoadPalette(gBattleEnvironmentInfo[GetBattleEnvironmentOverride()].palette, BG_PLTT_ID(2), 3 * PLTT_SIZE_4BPP);
        break;
    case 6:
        LoadBattleMenuWindowGfx();
        break;
    default:
        ret = TRUE;
        break;
    }

    return ret;
}

#ifdef PLATFORM_3DS
/*
 * Under the text box with a terrain's picture up: map rows 14-19, of which
 * the 3DS shows a few lines below the box. Mirroring the last row
 * (CtrTerrainBottom) closed the player's platform there, and its black
 * outline came out as two stubs under the box; below it the picture's empty
 * rows showed what was left in VRAM (a brown band). Each column instead
 * takes the lowest of its rows 0-13 with no outline in it: the terrain's
 * plain haze, carried down.
 */
static void CtrTerrainUnderBox(void)
{
    u32 dark = 1, darkest = ~0u;

    for (u32 i = 1; i < 16; i++)
    {
        u16 c = gPlttBufferUnfaded[BG_PLTT_ID(2) + i];
        u32 l = (c & 31) * 3 + ((c >> 5) & 31) * 6 + ((c >> 10) & 31);

        if (l < darkest)
        {
            darkest = l;
            dark = i;
        }
    }
    for (u32 col = 0; col < CTR_TERRAIN_COLUMNS; col++)
    {
        u16 entry = *CtrTerrainEntryPtr(col, 13);

        for (s32 row = 13; row >= 0; row--)
        {
            u16 e = *CtrTerrainEntryPtr(col, row);
            bool32 outline = FALSE;

            for (u32 y = 0; y < 8 && !outline; y++)
                for (u32 x = 0; x < 8 && !outline; x++)
                    outline = (CtrTerrainPixel(e, x, y) & 15) == dark;
            if (!outline)
            {
                entry = e;
                break;
            }
        }
        for (u32 row = 14; row < 20; row++)
            *CtrTerrainEntryPtr(col, row) = entry;
    }
}

struct CtrTerrainTop
{
    u16 bgId;
    const u32 *tiles;
    u16 count;
    const u16 (*map)[64];
};
#include "data/ctr_terrain_tops.h"
#endif

void DrawTerrainTypeBattleBackground(void)
{
    u16 bgId;

    switch (gFieldStatuses & STATUS_FIELD_TERRAIN_ANY)
    {
    case STATUS_FIELD_GRASSY_TERRAIN:
        bgId = BG_GRASSY_TERRAIN;
        break;
    case STATUS_FIELD_MISTY_TERRAIN:
        bgId = BG_MISTY_TERRAIN;
        break;
    case STATUS_FIELD_ELECTRIC_TERRAIN:
        bgId = BG_ELECTRIC_TERRAIN;
        break;
    case STATUS_FIELD_PSYCHIC_TERRAIN:
        bgId = BG_PSYCHIC_TERRAIN;
        break;
    default:
        DrawMainBattleBackground();
        return;
    }
    LoadMoveBg(bgId);
#ifdef PLATFORM_3DS
    /*
     * The terrain's picture stands in for the battle's until it fades, and
     * covers only the GBA's 160 lines: above them the 3DS still drew the
     * battle background's painted strip (the Route 45 mountain at night, black
     * over Grassy Terrain's pale green). Its own top carried upwards instead,
     * as a battle background's is; the strip comes back with the background
     * (DrawMainBattleBackground).
     */
    if (!IsContest())
    {
        CtrMirrorTerrainTop(gBattleAnimBackgroundTable[bgId].image);
        CtrTerrainUnderBox();
        /* The strip painted for the terrain (gen_terrain_tops.py), where
         * there is one, over that mirrored top. */
        for (u32 i = 0; i < ARRAY_COUNT(sCtrTerrainTops); i++)
            if (sCtrTerrainTops[i].bgId == bgId && sCtrTerrainTops[i].tiles != NULL)
                CtrVideo_SetBattleTopArt(sCtrTerrainTops[i].tiles, sCtrTerrainTops[i].count,
                                         sCtrTerrainTops[i].map);
    }
#endif
}

