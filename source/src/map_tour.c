// The map tour: every Heart & Soul map visited in turn and its picture taken,
// for comparing the 3DS build's pictures with the GBA's own
// (3ds_port/scripts/map_tour/). The same code runs in both builds, so both
// visit the same maps from the same state and take each picture on the same
// frame:
//
// - a new game's data; the game's own saves (a Battle Frontier challenge,
//   a save prompt) are written to the card as a player's would be;
// - the clock fixed at noon, no weather, no map name pop-up, no trainer
//   battles (but in a challenge: the Trainer Hill's trainers spot the
//   player), and the random numbers seeded afresh for every map;
// - the player put down on the map's first warp (its middle if it has none),
//   and the picture taken once the field has been up and unfaded for
//   MAP_TOUR_SETTLE frames.
//
// The GBA build (built with MAP_TOUR, run in the headless mGBA) writes each
// picture's VRAM, palette, OAM and display registers to mGBA's debug log,
// and render_gba.py draws it. The 3DS build (sdmc:/3ds/hns3ds/tour.txt)
// saves its top screen as it was shown (3ds_port/src/3ds_tour.c).
#include "global.h"
#include "string_util.h"
#include "map_tour.h"
#include "field_weather.h"
#include "main.h"
#include "event_data.h"
#include "safari_zone.h"
#include "berry_blender.h"
#include "item.h"
#include "coins.h"
#include "fieldmap.h"
#include "metatile_behavior.h"
#include "constants/metatile_behaviors.h"
#include "gpu_regs.h"
#include "load_save.h"
#include "malloc.h"
#include "new_game.h"
#include "overworld.h"
#include "palette.h"
#include "constants/rgb.h"
#include "random.h"
#include "save.h"
#include "sprite.h"
#include "string.h"
#include "battle.h"
#include "constants/abilities.h"
#include "menu.h"
#include "battle_util.h"
#include "battle_anim.h"
#include "battle_setup.h"
#include "trainer_see.h"
#include "battle_bg.h"
#include "scanline_effect.h"
#include "script.h"
#include "party_menu.h"
#include "battle_main.h"
#include "constants/party_menu.h"
#include "constants/script_menu.h"
#include "script_pokemon_util.h"
#include "event_object_movement.h"
#include "field_player_avatar.h"
#include "constants/moves.h"
#include "constants/battle_frontier.h"
#include "constants/battle_anim.h"
#include "pokemon.h"
#include "wild_encounter.h"
#include "constants/maps.h"
#include "constants/species.h"
#include "item.h"
#include "m4a.h"
#include "constants/songs.h"
#include <stdio.h>
#include "battle_pyramid_bag.h"
#include "battle_pyramid.h"
#include "constants/items.h"

#include "data/map_tour_list.h"

#define MAP_TOUR_SETTLE 40
// A map that never gets to the field (a scene that takes over, a battle):
// left after this many frames.
#define MAP_TOUR_GIVE_UP 1200

enum
{
    TOUR_OFF,
    TOUR_STARTING,
    TOUR_VISITING,
    TOUR_SHOT,
    TOUR_DONE,
    TOUR_BATTLE,
    TOUR_SCENE_LOADING,
    TOUR_SCENE_RUNNING,
    // pyramidbag=: a screen opened for trying by hand; the tour does nothing.
    TOUR_WAITING,
    // songs=: tracks played and recorded one by one.
    TOUR_SONGS,
    TOUR_WEATHER_LIVE,
    // corner=: on the way into a Game Corner, then the player plays by hand.
    TOUR_CORNER,
};

static EWRAM_DATA u8 sTourState = TOUR_OFF;
static EWRAM_DATA u16 sTourIndex = 0;
static EWRAM_DATA u16 sTourEnd = 0;
static EWRAM_DATA u16 sTourWait = 0;
static EWRAM_DATA u16 sTourSettled = 0;

#ifdef PLATFORM_3DS
// 3ds_port/src/3ds_tour.c
bool8 CtrTour_Requested(void);
void CtrTour_Range(u16 *start, u16 *end);
s32 CtrTour_Battle(void);
s32 CtrTour_Transition(void);
bool8 WallClock_ConfirmShown(void);
u16 CtrTour_Move(void);
u16 CtrTour_FoeMove(void);
u8 CtrTour_Backgrounds(void);
void LoadMoveBg(u16 bgId);
u8 CtrTour_Hour(void);
void CtrTour_SetHour(u8 hour);
u8 CtrTour_Check(void);
u8 CtrTour_Caught(void);
u8 CtrTour_View(void);
u16 CtrTour_CheckMove(u16 i);
u8 CtrTour_Sweep(void);
u16 CtrTour_Trainer(void);
u8 CtrTour_HashShots(void);
u8 CtrTour_FadeTest(void);
u8 CtrTour_MenuFlashTest(void);
void CtrTour_Mark(u16 turn, u16 move);
u16 CtrTour_Foe(void);
u8 CtrTour_Scenes(void);
void CtrVideo_RequestSheetShot(u8 slot);
void CtrVideo_WriteSheet(const char *path);
u8 CtrTour_SwapStatus(void);
u8 CtrTour_PyramidBag(void);
u8 CtrTour_Hand(void);
u8 CtrTour_Corner(void);
u16 CtrTour_CornerCoins(void);
void CtrRunOff_LogLeftovers(void);
bool8 CtrTour_At(u16 *x, u16 *y);
u8 CtrTour_Songs(void);
u8 CtrTour_Weather(void);
u8 CtrTour_WeatherLive(void);
u8 CtrTour_WeatherHold(void);
u8 CtrTour_SnowLevel(void);
u8 CtrTour_Var(u16 *id, u16 *value);
u8 CtrTour_FlashFog(void);
bool32 CtrFlash_FogAllowed(void);
void CtrTour_SetSnowLevel(unsigned level);
#define CtrTour_WeatherShown() CtrTour_Weather()
void CtrAudio_Record(const char *path, unsigned frames);
u8 CtrAudio_Recording(void);
void RtcCalcLocalTime(void);
void CtrTour_Shot(u16 index, u8 group, u8 num, u8 atGroup, u8 atNum, s16 x, s16 y);
void CtrTour_Note(const char *what, u16 index, u8 group, u8 num);
void CtrTour_Warping(u16 index, u8 group, u8 num);
bool8 CtrTour_Skip(u16 index);
void CtrTour_State(u16 index, const void *regs, const void *pltt, const void *oam, const void *vram);
void CtrTour_StateExtra(u16 index, const void *data, u32 size);

// The game's own state for the picture, as the GBA build logs it: the frame
// after the shot, when the VBlank between has put the frame's palette, OAM
// and VRAM into the (emulated) hardware.
static void TourAfterShot(u16 index, u16 frame)
{
    u8 regs[0x60];
    u32 i;

    if (frame != 1)
        return;
    for (i = 0; i < sizeof(regs); i += 2)
    {
        u16 value = GetGpuReg(i);

        regs[i] = value & 0xFF;
        regs[i + 1] = value >> 8;
    }
    CtrTour_State(index, regs, (const void *)PLTT, (const void *)OAM, (const void *)VRAM);
    // The port's own sprite palettes: ext palettes, and each sprite's.
    {
        static u8 extra[4 + 4 + PLTT_SIZEOF(PLTT_ID(PLTT_EXT_COUNT)) * 2 + MAX_SPRITES * 8];
        u8 *p = extra;
        u32 inUse = gPlttExtInUse;

        memcpy(p, "EXT1", 4), p += 4;
        memcpy(p, &inUse, 4), p += 4;
        memcpy(p, &gPlttBufferUnfaded[PLTT_EXT_OFFSET], PLTT_SIZEOF(PLTT_ID(PLTT_EXT_COUNT))), p += PLTT_SIZEOF(PLTT_ID(PLTT_EXT_COUNT));
        memcpy(p, &gPlttBufferFaded[PLTT_EXT_OFFSET], PLTT_SIZEOF(PLTT_ID(PLTT_EXT_COUNT))), p += PLTT_SIZEOF(PLTT_ID(PLTT_EXT_COUNT));
        for (i = 0; i < MAX_SPRITES; i++, p += 8)
        {
            const struct Sprite *sprite = &gSprites[i];
            s16 y = sprite->y + sprite->y2;

            p[0] = sprite->inUse | (sprite->invisible << 1);
            p[1] = sprite->oam.paletteNum;
            p[2] = GetSpriteExtPalette(sprite);
            p[3] = sprite->oam.objMode;
            p[4] = sprite->oam.tileNum & 0xFF;
            p[5] = sprite->oam.tileNum >> 8;
            p[6] = y & 0xFF;
            p[7] = (u16)y >> 8;
        }
        CtrTour_StateExtra(index, extra, p - extra);
    }
}

#define TourSkip CtrTour_Skip

bool8 MapTour_Active(void)
{
    return CtrTour_Requested();
}

#elif defined(MAP_TOUR)
#define CtrTour_WeatherShown() FALSE
bool8 MapTour_Active(void)
{
    return TRUE;
}

// mGBA's debug log (as libisagbprn.c's MgbaPrintf, without the formatting).
#define TOUR_DEBUG_ENABLE (*(vu16 *)0x4FFF780)
#define TOUR_DEBUG_FLAGS (*(vu16 *)0x4FFF700)
#define TOUR_DEBUG_STRING ((vu8 *)0x4FFF600)
#define TOUR_LOG_INFO 3

static void TourEmit(const char *text)
{
    u32 i;

    for (i = 0; text[i] != '\0' && i < 255; i++)
        TOUR_DEBUG_STRING[i] = text[i];
    TOUR_DEBUG_STRING[i] = 0;
    TOUR_DEBUG_FLAGS = TOUR_LOG_INFO | 0x100;
}

static char *TourHex(char *out, u32 value, u32 digits)
{
    static const char sDigits[] = "0123456789abcdef";

    while (digits-- != 0)
        *out++ = sDigits[(value >> (digits * 4)) & 15];
    return out;
}

static char *TourDec(char *out, s32 value)
{
    char digits[12];
    u32 n = 0, magnitude = value < 0 ? -value : value;

    if (value < 0)
        *out++ = '-';
    do
    {
        digits[n++] = '0' + magnitude % 10;
        magnitude /= 10;
    } while (magnitude != 0);
    while (n != 0)
        *out++ = digits[--n];
    return out;
}

// One memory block as lines "<tag> <offset> <hex>", 120 bytes a line; a
// line of zeros is left out (the renderer starts from zeros).
static void TourDump(char tag, const vu8 *base, u32 size)
{
    char line[256];
    u32 offset, i;

    for (offset = 0; offset < size; offset += 120)
    {
        u32 count = size - offset < 120 ? size - offset : 120;
        bool32 any = FALSE;
        char *p = line;

        for (i = 0; i < count; i++)
            any |= base[offset + i] != 0;
        if (!any)
            continue;
        *p++ = tag;
        *p++ = ' ';
        p = TourHex(p, offset, 5);
        *p++ = ' ';
        for (i = 0; i < count; i++)
            p = TourHex(p, base[offset + i], 2);
        *p = '\0';
        TourEmit(line);
    }
}

static void TourLine(const char *what, u16 index, u8 group, u8 num, u8 atGroup, u8 atNum, s16 x, s16 y)
{
    char line[96], *p = line;

    while (*what)
        *p++ = *what++;
    *p++ = ' ';
    p = TourDec(p, index);
    *p++ = ' ';
    p = TourDec(p, group);
    *p++ = ' ';
    p = TourDec(p, num);
    *p++ = ' ';
    p = TourDec(p, atGroup);
    *p++ = ' ';
    p = TourDec(p, atNum);
    *p++ = ' ';
    p = TourDec(p, x);
    *p++ = ' ';
    p = TourDec(p, y);
    *p = '\0';
    TourEmit(line);
}

// Where the tour starts and ends: the runner (run_gba_tour.py) patches it
// into the ROM to go on past a map that reset the game.
const volatile u16 gMapTourRange[2] = {0, 0xFFFF};

static void CtrTour_Range(u16 *start, u16 *end)
{
    *start = gMapTourRange[0];
    *end = gMapTourRange[1];
}

static void CtrTour_Warping(u16 index, u8 group, u8 num)
{
    TourLine("TOUR WARP", index, group, num, 0, 0, 0, 0);
}

static void CtrTour_Shot(u16 index, u8 group, u8 num, u8 atGroup, u8 atNum, s16 x, s16 y)
{
    TourLine("TOUR SHOT", index, group, num, atGroup, atNum, x, y);
}

// The frame after CtrTour_Shot: the VBlank between has put that frame's
// palette, OAM and VRAM into the hardware, the picture the GBA showed.
static void TourDumpShown(void)
{
    u8 regs[0x60];
    u32 i;

    // The display registers as the game last set them (gpu_regs.c keeps the
    // write-only ones too).
    for (i = 0; i < sizeof(regs); i += 2)
    {
        u16 value = GetGpuReg(i);

        regs[i] = value & 0xFF;
        regs[i + 1] = value >> 8;
    }
    TourDump('R', regs, sizeof(regs));
    TourDump('P', (const vu8 *)PLTT, PLTT_SIZE);
    TourDump('O', (const vu8 *)OAM, OAM_SIZE);
    TourDump('V', (const vu8 *)VRAM, 0x18000);
    // A scanline effect (Dark Cave's and the Battle Pyramid's lit circle,
    // waves): the register it writes line by line and the shown frame's
    // values, 160 lines of 32 bits (16-bit effects use the first 320 bytes).
    if (gScanlineEffect.state == 1)
    {
        static u8 scan[8 + 160 * 4];
        u32 dest = (u32)gScanlineEffect.dmaDest - REG_BASE;
        u32 wide = (gScanlineEffect.dmaControl >> 16) & DMA_32BIT ? 1 : 0;

        memcpy(scan, &dest, 4);
        memcpy(scan + 4, &wide, 4);
        memcpy(scan + 8, gScanlineEffect.dmaSrcBuffers[gScanlineEffect.srcBuffer ^ 1], 160 * 4);
        TourDump('S', scan, sizeof(scan));
    }
    TourEmit("TOUR END SHOT");
}

static void CtrTour_Note(const char *what, u16 index, u8 group, u8 num)
{
    TourLine(what, index, group, num, 0, 0, 0, 0);
}

static void TourAfterShot(u16 index, u16 frame)
{
    (void)index;
    if (frame == 1)
        TourDumpShown();
}

#define TourSkip(index) FALSE

#else
bool8 MapTour_Active(void)
{
    return FALSE;
}
#endif

#ifdef PLATFORM_3DS
// corner=1/2: straight into Goldenrod's or Celadon's Game Corner, by its
// door, whatever the map list or an earlier run's index says.
static bool8 TourCornerWarp(void)
{
    u16 map = CtrTour_Corner() == 2 ? MAP_CELADON_CITY_GAME_CORNER_HNS : MAP_GOLDENROD_CITY_GAME_CORNER_HNS;
    const struct MapHeader *header = Overworld_GetMapHeaderByGroupAndId(MAP_GROUP(map), MAP_NUM(map));

    if (header == NULL || header->events == NULL || header->events->warpCount == 0)
    {
        CtrTour_Note("TOUR NOMAP", CtrTour_Corner(), MAP_GROUP(map), MAP_NUM(map));
        return FALSE;
    }
    CtrTour_Note("TOUR CORNERWARP", CtrTour_Corner(), MAP_GROUP(map), MAP_NUM(map));
    SetWarpDestination(MAP_GROUP(map), MAP_NUM(map), WARP_ID_NONE,
                       header->events->warps[0].x, header->events->warps[0].y - 1);
    WarpIntoMap();
    SetMainCallback2(CB2_LoadMap);
    sTourState = TOUR_CORNER;
    return TRUE;
}
#endif

#if defined(PLATFORM_3DS) || defined(MAP_TOUR)
static void TourWarp(void)
{
    while (sTourIndex < sTourEnd)
    {
        u8 group = sMapTourList[sTourIndex][0], num = sMapTourList[sTourIndex][1];
        const struct MapHeader *header = Overworld_GetMapHeaderByGroupAndId(group, num);
        s16 x, y;

        if (TourSkip(sTourIndex))
        {
            sTourIndex++;
            continue;
        }
#ifdef PLATFORM_3DS
        {
            u16 id, value;

            if (CtrTour_Var(&id, &value))
                VarSet(id, value);
        }
#endif
        if (header == NULL || header->mapLayout == NULL)
        {
            CtrTour_Note("TOUR NOMAP", sTourIndex, group, num);
            sTourIndex++;
            continue;
        }
        if (header->events != NULL && header->events->warpCount != 0)
        {
            x = header->events->warps[0].x;
            y = header->events->warps[0].y;
        }
        else
        {
            x = header->mapLayout->width / 2;
            y = header->mapLayout->height / 2;
        }
        // Every map from the same random numbers, whatever came before.
        SeedRng(0x48C5u + sTourIndex);
        CtrTour_Warping(sTourIndex, group, num);
        SetWarpDestination(group, num, WARP_ID_NONE, x, y);
        WarpIntoMap();
        SetMainCallback2(CB2_LoadMap);
        sTourWait = 0;
        sTourSettled = 0;
        return;
    }
    sTourState = TOUR_DONE;
    CtrTour_Note("TOUR DONE", sTourIndex, 0, 0);
}

bool8 MapTour_Boot(void)
{
    if (!MapTour_Active())
        return FALSE;
    // As CB2_InitCopyrightScreenAfterBootup does, without reading the save:
    // a new game's data, never saved.
    SetSaveBlocksPointers(GetSaveBlocksPointersBaseOffset());
    ResetMenuAndMonGlobals();
    Save_ResetSaveCounters();
    Sav2_ClearSetDefault();
    ClearSav3();
    SetDefaultChallengeSettings();
    InitHeap(gHeap, HEAP_SIZE);
    SeedRng(0x48C5u);
    CtrTour_Range(&sTourIndex, &sTourEnd);
    if (sTourEnd > ARRAY_COUNT(sMapTourList))
        sTourEnd = ARRAY_COUNT(sMapTourList);
#ifdef PLATFORM_3DS
    if (CtrTour_Scenes())
        CtrTour_Range(&sTourIndex, &sTourEnd);
#endif
    sTourState = TOUR_STARTING;
    sTourWait = sTourSettled = 0;
    CtrTour_Note("TOUR START", sTourIndex, 0, 0);
    SetMainCallback2(CB2_NewGame);
    return TRUE;
}

#ifdef PLATFORM_3DS
// The move backgrounds' preview (tour.txt's backgrounds=1, with battle=):
// once the battle has settled, each move background (LoadMoveBg, as a move's
// fadetobg) in turn, pictured at rest (2000 + 2 * id) and slid 40 pixels
// sideways and 24 up as AnimTask_StartSlidingBg slides them (2001 + 2 * id).
static void TourBackgrounds(void)
{
    static u16 sFrame;
    u16 step, bg;

    if (++sFrame < 900)
        return;
    step = (sFrame - 900) / 10;
    bg = 1 + step / 2;
    if (bg >= BG_COUNT)
    {
        if (step == (BG_COUNT - 1) * 2 && (sFrame - 900) % 10 == 0)
            CtrTour_Note("TOUR DONE", 0, 0, 0);
        return;
    }
    switch ((sFrame - 900) % 10)
    {
    case 0:
        // The moved picture as a sliding background has it
        // (AnimTask_StartSlidingBg): one screen wide, so its map wraps.
        if (!(step & 1))
            LoadMoveBg(bg);
        UpdateAnimBg3ScreenSize(!(step & 1));
        gBattle_BG3_X = (step & 1) ? 40 : 0;
        gBattle_BG3_Y = (step & 1) ? 24 : 0;
        break;
    case 7:
        CtrTour_Shot(2000 + step, bg, step & 1, 0, 0, 0, 0);
        break;
    }
}
#endif

#ifdef PLATFORM_3DS
// The fix check (tour.txt's check=1, with battle= and moves=). Part one: the
// battle uses each of moves= in turn, one a turn (the A presses of
// MapTour_Keys pick the first move), and a picture is taken every
// CHECK_EVERY frames: 3000 on, their index lines giving the turn and move.
// Part two, once the moves are used: every battle background
// (DrawMainBattleBackground, as the battle loads it) at morning, day and
// night, pictured 6000 + 3 * environment + {0 morning, 1 day, 2 night}.
#define CHECK_EVERY 10
static EWRAM_DATA u16 sCheckFrame = 0;
static EWRAM_DATA u16 sCheckShots = 0;
static EWRAM_DATA u16 sCheckMove = 0;
static EWRAM_DATA u8 sCheckTurn = 0;
static EWRAM_DATA bool8 sCheckBgs = FALSE;
static EWRAM_DATA bool8 sCheckEndNoted = FALSE;
#ifdef PLATFORM_3DS
bool8 CtrTour_Rebattle(void);
bool8 CtrTour_RebattleHeal(void);
bool8 CtrTour_FieldPress(void);
static EWRAM_DATA bool8 sStrayNoted = FALSE;
static EWRAM_DATA bool8 sRebattleOut = FALSE;   // out of the ended battle (hns782)
static EWRAM_DATA u16 sRebattleWait = 0;
static void TourCheckBattleMons(void);
#endif
static EWRAM_DATA u16 sCheckIdle = 0;   // the check's wait, frames (hns758)
static EWRAM_DATA u16 sCheckMenuBack = 0;   // the wait when back from the menu (hns758)
static EWRAM_DATA u16 sCheckBgFrame = 0;
static const u8 sCheckHours[] = {7, 12, 22};

static void TourCheckSetMove(u16 move)
{
    u8 pp = 30;

    SetMonData(&gPlayerParty[0], MON_DATA_MOVE1, &move);
    SetMonData(&gPlayerParty[0], MON_DATA_PP1, &pp);
    gBattleMons[0].moves[0] = move;
    gBattleMons[0].pp[0] = pp;
}

static bool32 TourSweepSkips(u16 move)
{
    switch (GetMoveEffect(move))
    {
    case EFFECT_ROAR:
    case EFFECT_HEALING_WISH:
    case EFFECT_LUNAR_DANCE:
    case EFFECT_PERISH_SONG:
    case EFFECT_BATON_PASS:
    case EFFECT_TELEPORT:
    case EFFECT_MEMENTO:
    case EFFECT_HIT_ESCAPE:
    case EFFECT_HIT_SWITCH_TARGET:
    case EFFECT_FINAL_GAMBIT:
    case EFFECT_REVIVAL_BLESSING:
    case EFFECT_PLACEHOLDER:
        return TRUE;
    default:
        break;
    }
    return move == MOVE_EXPLOSION || move == MOVE_SELF_DESTRUCT || move == MOVE_MISTY_EXPLOSION
        || move == MOVE_STRUGGLE;
}

// view=1: the painted backgrounds one at a time, held until a key: the 8
// that change with the time of day at morning, day and night, then the 6
// that don't. sViewKeys is what was pressed (MapTour_Keys keeps it from the
// battle's menus).
static const u8 sViewEnvs[] = {
    BATTLE_ENVIRONMENT_GRASS, BATTLE_ENVIRONMENT_LONG_GRASS, BATTLE_ENVIRONMENT_SAND,
    BATTLE_ENVIRONMENT_WATER, BATTLE_ENVIRONMENT_POND, BATTLE_ENVIRONMENT_MOUNTAIN,
    BATTLE_ENVIRONMENT_ROCK_SNOW, BATTLE_ENVIRONMENT_MOUNTAIN_SNOW,
    BATTLE_ENVIRONMENT_CAVE, BATTLE_ENVIRONMENT_GRAY_CAVE, BATTLE_ENVIRONMENT_CAVE_WATER,
    BATTLE_ENVIRONMENT_GRAY_CAVE_WATER, BATTLE_ENVIRONMENT_VOLCANO_CAVE, BATTLE_ENVIRONMENT_SNOW_CAVE,
};
#define VIEW_TIMED 8
#define VIEW_PICTURES (VIEW_TIMED * 3 + ARRAY_COUNT(sViewEnvs) - VIEW_TIMED)
static EWRAM_DATA u16 sViewKeys = 0;
static EWRAM_DATA s8 sViewPicture = -1;
static EWRAM_DATA bool8 sViewCaught = FALSE;

static void TourView(void)
{
    s32 pic = sViewPicture;
    bool8 caught = sViewCaught;
    u8 env, hour;

    if (pic < 0)
        pic = 0;
    else if (sViewKeys & DPAD_RIGHT)
        pic = (pic + 1) % VIEW_PICTURES;
    else if (sViewKeys & DPAD_LEFT)
        pic = (pic + VIEW_PICTURES - 1) % VIEW_PICTURES;
    if (sViewKeys & A_BUTTON)
        caught = !caught;
    sViewKeys = 0;
    if (pic == sViewPicture && caught == sViewCaught)
        return;
    if (pic < VIEW_TIMED * 3)
        env = sViewEnvs[pic / 3], hour = sCheckHours[pic % 3];
    else
        env = sViewEnvs[VIEW_TIMED + pic - VIEW_TIMED * 3], hour = 12;
    if (pic != sViewPicture)
    {
        CtrTour_SetHour(hour);
        RtcCalcLocalTime();
        gBattleEnvironment = env;
        DrawMainBattleBackground();
    }
    gBattle_BG3_X = caught ? 256 : 0;
    sViewPicture = pic;
    sViewCaught = caught;
    CtrTour_Note(caught ? "VIEW caught" : "VIEW battle", pic, env, hour);
}

#ifdef PLATFORM_3DS
// hns781: rebattle's new battle, as the first one is set up (TourStep):
// the list's next move with a burn on the player's side, and a level 100
// foe knowing only Splash, poisoned.
static void TourCheckBattleMons(void)
{
    u16 move = CtrTour_CheckMove(sCheckMove);
    u8 pp = 30, foePp = 40;
    u32 status = CtrTour_SwapStatus() ? STATUS1_POISON : STATUS1_BURN;
    u32 foeStatus = CtrTour_SwapStatus() ? STATUS1_BURN : STATUS1_POISON;
    u16 moves[MAX_MON_MOVES] = {MOVE_SPLASH, MOVE_NONE, MOVE_NONE, MOVE_NONE};
    u32 i;

    SetMonData(&gPlayerParty[0], MON_DATA_MOVE1, &move);
    SetMonData(&gPlayerParty[0], MON_DATA_PP1, &pp);
    SetMonData(&gPlayerParty[0], MON_DATA_STATUS, &status);
    CalculatePlayerPartyCount();
    ZeroEnemyPartyMons();
    CreateMonWithIVs(&gEnemyParty[0], CtrTour_Foe() ? CtrTour_Foe() : SPECIES_LAPRAS, 100, 0xFF, OTID_STRUCT_PLAYER_ID, 0);
    for (i = 0; i < MAX_MON_MOVES; i++)
        SetMonData(&gEnemyParty[0], MON_DATA_MOVE1 + i, &moves[i]);
    SetMonData(&gEnemyParty[0], MON_DATA_PP1, &foePp);
    SetMonData(&gEnemyParty[0], MON_DATA_STATUS, &foeStatus);
}
#endif

static void TourCheck(void)
{
    if (sCheckBgs && CtrTour_View())
    {
        TourView();
        return;
    }
    if (sCheckBgs)
    {
        u16 step = sCheckBgFrame / 12, env = step / 3;

        if (env >= BATTLE_ENVIRONMENT_SOARING)
        {
            if (sCheckBgFrame % 12 == 0 && step == BATTLE_ENVIRONMENT_SOARING * 3)
                CtrTour_Note("TOUR DONE", 0, 0, 0);
            if (step <= BATTLE_ENVIRONMENT_SOARING * 3)
                sCheckBgFrame++;
            return;
        }
        switch (sCheckBgFrame % 12)
        {
        case 0:
            CtrTour_SetHour(sCheckHours[step % 3]);
            RtcCalcLocalTime();
            gBattleEnvironment = env;
            DrawMainBattleBackground();
            gBattle_BG3_X = 0;
            break;
        case 8:
            CtrTour_Shot(6000 + step, env, step % 3, 0, 0, sCheckHours[step % 3], 0);
            break;
        case 9:
            // caught=1: then the screen a caught Pokemon is shown on (set
            // after the shot is taken: it is taken from a later frame).
            if (CtrTour_Caught())
                gBattle_BG3_X = 256;
            break;
        case 11:
            // The shot shows this frame's state: the scroll goes back at the
            // next step's start, not here.
            if (CtrTour_Caught())
                CtrTour_Shot(6500 + step, env, step % 3, 0, 0, sCheckHours[step % 3], 256);
            break;
        }
        sCheckBgFrame++;
        return;
    }
#ifdef PLATFORM_3DS
    // hns781: rebattle=1 - the battle ended on a move of the list (back in
    // the field, after any whiteout's scripts): a new one with the next move.
    if (CtrTour_Rebattle() && sCheckEndNoted && !sCheckBgs)
    {
        // Out of the battle with its only mon fainted (Self-Destruct won
        // it), the party is healed at once: a fainted party in the field
        // led into a battle lost at its start and a whiteout.
        if (CtrTour_RebattleHeal() && !gMain.inBattle && GetMonData(&gPlayerParty[0], MON_DATA_HP) == 0)
            HealPlayerParty();
        // hns782: a battle that starts before the next rebattle (none should):
        // its type flags, whether a script runs, and what the player faces.
        if (!gMain.inBattle)
            sRebattleOut = TRUE;
        if (gMain.inBattle && sRebattleOut && !sStrayNoted)
        {
            s16 x, y;

            sStrayNoted = TRUE;
            GetXYCoordsOneStepInFrontOfPlayer(&x, &y);
            CtrTour_Note("CHECK STRAY", gBattleTypeFlags & 0xFFFF, gBattleTypeFlags >> 16, ScriptContext_IsEnabled());
            CtrTour_Note("CHECK STRAYFACE", MapGridGetMetatileBehaviorAt(x, y),
                         GetObjectEventIdByPosition(x, y, gObjectEvents[gPlayerAvatar.objectEventId].currentElevation),
                         GetPlayerFacingDirection());
            CtrTour_Note("CHECK STRAYPARTY", GetMonData(&gPlayerParty[0], MON_DATA_HP), gPlayerPartyCount, gEnemyParty[0].box.personality ? GetMonData(&gEnemyParty[0], MON_DATA_SPECIES) : 0);
        }
        if (gMain.inBattle)
            return;
        if (gMain.callback2 != CB2_Overworld || gPaletteFade.active || ScriptContext_IsEnabled())
        {
            sRebattleWait = 0;
            return;
        }
        if (++sRebattleWait < 60)
            return;
        sRebattleWait = 0;
        sCheckMove++;
        if (CtrTour_CheckMove(sCheckMove) == MOVE_NONE)
        {
            CtrTour_Note("TOUR DONE", 0, 0, 0);
            sCheckBgs = TRUE;
            sCheckBgFrame = BATTLE_ENVIRONMENT_SOARING * 3 * 12 + 12;
            return;
        }
        sCheckEndNoted = FALSE;
        sStrayNoted = FALSE;
        sRebattleOut = FALSE;
        sCheckFrame = 0;
        HealPlayerParty();
        TourCheckBattleMons();
        CtrTour_Note("CHECK REBATTLE", CtrTour_CheckMove(sCheckMove), sCheckMove, 0);
        // hns783: the last battle's outcome stays set until the new battle
        // starts, so the end notes fired again at once (stale) and the whole
        // new battle ran with sCheckEndNoted set: no turn marks, no HP
        // refills, no next move per turn, no loss -> run away.
        gBattleOutcome = 0;
        // hns784: the turn counter too (the battle zeroes it only once it
        // starts): its stale value made a "turn" at the new battle's start,
        // which skipped the rebattle's own move.
        gBattleResults.battleTurnCounter = 0;
        BattleSetup_StartWildBattle();
        return;
    }
#endif
    if (sCheckFrame == 400)
    {
        CtrTour_Note("CHECK FOE", gBattleMons[1].species, gBattleMons[1].level, gBattleMons[1].maxHP > 255 ? 255 : gBattleMons[1].maxHP);
        CtrTour_Note("CHECK FOEHP", gBattleMons[1].maxHP, gBattleMons[1].hp > 255 ? 255 : gBattleMons[1].hp, gBattleMons[1].ability);
        CtrTour_Note("CHECK PLAYERHP", gBattleMons[0].maxHP, gBattleMons[0].level, gBattleMons[0].ability);
    }
    if (sCheckFrame == 0)
    {
        sCheckTurn = gBattleResults.battleTurnCounter;
        // The check ended at its first turn because the player's INSTANT
        // VICTORY cheat fainted the foe (hns669; battle_main.c now skips it
        // under check=1). The turn's start puts both back to full.
    }
    // A double battle (trainer= a double trainer, hns670): four battlers,
    // and a level 100 Totodile's partner knocks out the other foe in one
    // hit. Every battler gets 999 HP once (as the foe is noted, before the
    // first move), so nobody faints from one move.
    if (sCheckFrame == 400 && IsDoubleBattle())
    {
        u32 b;

        for (b = 0; b < gBattlersCount; b++)
        {
            if (gBattleMons[b].hp == 0)
                continue;
            gBattleMons[b].maxHP = 999;
            gBattleMons[b].hp = 999;
        }
        CtrTour_Note("CHECK DOUBLE", gBattlersCount, 999, 0);
    }
    // Neither side faints: the HP back to full every frame (the bars still
    // move during a turn's damage).
    {
        u32 b;

        for (b = 0; b < (IsDoubleBattle() ? gBattlersCount : 2u); b++)
            if (gBattleMons[b].hp != 0 && (gBattleMons[b].hp < gBattleMons[b].maxHP / 2 || CtrTour_Sweep()))
                gBattleMons[b].hp = gBattleMons[b].maxHP;
    }
    // The sweep's Totodile shakes off what would stop the next move.
    if (CtrTour_Sweep())
    {
        gBattleMons[0].status1 = STATUS1_NONE;
        // And the foe's Splash never runs out: after 40 turns it Struggled,
        // and with Swagger's boost that was the end of Totodile (move 207).
        gBattleMons[1].pp[0] = 40;
    }
    // The battle ending before its moves are used: what ended it, and each
    // side's HP (percent), in index.tsv and the log.
    {
#ifdef PLATFORM_3DS
        // hns781: rebattle=1 - a move that faints the player's only mon
        // (Self-Destruct, Explosion, Memento...) would white out, and the
        // whiteout's message waits for a key, so the run stopped there.
        // hns782: ended as run away instead (a draw still whites out, Fable
        // 17:00): back to the field on the same map, healed by the next
        // rebattle. Only with rebattle=1 (and not with rebattleheal=0).
        if (CtrTour_Rebattle() && CtrTour_RebattleHeal() && gBattleOutcome == B_OUTCOME_LOST)
            gBattleOutcome = B_OUTCOME_RAN;
#endif
        if (gBattleOutcome != 0 && !sCheckEndNoted)
        {
            sCheckEndNoted = TRUE;
            CtrTour_Note("CHECK END", gBattleOutcome, gBattleMons[0].maxHP ? gBattleMons[0].hp * 100 / gBattleMons[0].maxHP : 0,
                         gBattleMons[1].maxHP ? gBattleMons[1].hp * 100 / gBattleMons[1].maxHP : 0);
            CtrTour_Note("CHECK ENDMOVE", CtrTour_CheckMove(sCheckMove), sCheckMove, sCheckTurn);
            CtrTour_Note("CHECK FOE", gBattleMons[1].species, gBattleMons[1].level, gBattleMons[1].ability);
            CtrTour_Note("CHECK PLAYER", gBattleMons[0].species, gBattleMons[0].level, gBattleMons[0].ability);
        }
    }
    if (gBattleResults.battleTurnCounter != sCheckTurn)
    {
        CtrTour_Note("CHECK TURN", gBattleResults.battleTurnCounter,
                     gBattleMons[0].maxHP ? gBattleMons[0].hp * 100 / gBattleMons[0].maxHP : 0,
                     gBattleMons[1].maxHP ? gBattleMons[1].hp * 100 / gBattleMons[1].maxHP : 0);
        sCheckTurn = gBattleResults.battleTurnCounter;
        sCheckMove++;
        if (!CtrTour_Sweep())
        {
            u32 b;

            for (b = 0; b < (IsDoubleBattle() ? gBattlersCount : 2u); b++)
                if (gBattleMons[b].hp != 0)
                    gBattleMons[b].hp = gBattleMons[b].maxHP;
        }
        // The sweep leaves out what ends the battle or opens a menu.
        while (CtrTour_Sweep() && CtrTour_CheckMove(sCheckMove) != MOVE_NONE && TourSweepSkips(CtrTour_CheckMove(sCheckMove)))
            sCheckMove++;
        if (CtrTour_CheckMove(sCheckMove) != MOVE_NONE)
            TourCheckSetMove(CtrTour_CheckMove(sCheckMove));
        // hns774: the move list's turns marked too (the Old 3DS XL test reads
        // them against perf.bin), not only the sweep's.
        if (CtrTour_CheckMove(sCheckMove) != MOVE_NONE || CtrTour_Sweep())
            CtrTour_Mark(sCheckTurn, CtrTour_CheckMove(sCheckMove));
    }
    if (++sCheckFrame % (CtrTour_HashShots() ? 3 : CHECK_EVERY) == 0 && (sCheckShots < 3000 || CtrTour_HashShots()))
    {
        CtrTour_Shot(3000 + sCheckShots % 3000, sCheckTurn, sCheckMove, 0, 0, CtrTour_CheckMove(sCheckMove), sCheckTurn);
        sCheckShots++;
    }
    // Every move used (MapTour_Keys stops at the next turn's menu) and the
    // battle settled: the backgrounds.
    if (CtrTour_CheckMove(sCheckMove) == MOVE_NONE)
    {
        u16 sIdle = sCheckIdle;

        // hns758: fadetest=2 - BG banks 1-3 to white and back, as a
        // send-out's flash, at 300 (before) and 700 (after the party menu,
        // which MapTour_Keys opens at 400 and leaves).
        if (CtrTour_MenuFlashTest() && (sIdle == 500 || (sCheckMenuBack && sIdle == sCheckMenuBack + 200)))
        {
            CtrTour_Note("CHECK MENUFLASH", sIdle == 500 ? 1 : 2, sIdle, 0);
            BeginNormalPaletteFade(0xE, 0, 0, 16, RGB_WHITE);
        }
        if (CtrTour_MenuFlashTest() && (sIdle == 530 || (sCheckMenuBack && sIdle == sCheckMenuBack + 230)))
            BeginNormalPaletteFade(0xE, 0, 16, 0, RGB_WHITE);

        // hns753: fadetest=1 - the battle's closing fade (the fast fade to
        // black) run once while the battle waits, then the colours put back,
        // to picture its every step with the hold on and off.
        if (CtrTour_FadeTest() && sIdle == 420)
        {
            CtrTour_Note("CHECK FADETEST", 1, 0, 0);
            BeginFastPaletteFade(FAST_FADE_OUT_TO_BLACK);
        }
        if (CtrTour_FadeTest() && sIdle == 490)
        {
            CpuCopy16(gPlttBufferUnfaded, gPlttBufferFaded, PLTT_SIZE);
            gPaletteFade.active = FALSE;
            CtrTour_Note("CHECK FADETEST", 2, 0, 0);
        }
        // view=1 waits longer: no moves, so the intro may still be running.
        sCheckIdle = ++sIdle;
        if (CtrTour_MenuFlashTest() ? (sCheckMenuBack && sIdle >= sCheckMenuBack + 400) || sIdle >= 4000
                                     : sIdle >= (CtrTour_View() || CtrTour_FadeTest() ? 600 : 240))
            sCheckBgs = TRUE;
    }
}
#endif

#ifdef PLATFORM_3DS
/*
 * The scene tour (tour.txt's scenes=1): each scene of gen_scene_tour.py's
 * list played by itself, to see it on the 3DS's wider screen. Its cast's
 * hide flags set as the story would have them, its variable at the value
 * that starts it, the player warped to where it starts it; then the trigger
 * tile's script or the person's is run (a frame script runs by itself). A is
 * pressed every 30 frames while it runs (its text, its battles: a level 100
 * Mewtwo fights them). Pictures are taken while anyone moves (and every
 * few seconds besides), half size, 30 to a contact sheet,
 * tour/scene_NNN_a.png and _b.png. A scene that hasn't finished after
 * SCENE_TIMEOUT frames ends the run with a soft reset; the tour starts
 * again past it (index.tsv).
 */
struct MapTourScene
{
    u8 mapGroup, mapNum;
    s16 x, y;
    u8 kind, localId;
    u16 var, value;
    u8 show[6], hide[6];
};
#include "data/map_tour_scenes.h"

#define SCENE_TIMEOUT 5400
#define SCENE_SHOTS 30

static EWRAM_DATA u16 sSceneFrame = 0;
static EWRAM_DATA u16 sSceneTotal = 0;   // every frame, battles and menus too
static EWRAM_DATA u16 sSceneIdle = 0;
static EWRAM_DATA u16 sSceneSinceShot = 0;
static EWRAM_DATA u8 sSceneShots = 0;
static EWRAM_DATA u8 sSceneSheet = 0;
static EWRAM_DATA bool8 sSceneStarted = FALSE;
static EWRAM_DATA bool8 sSceneEnding = FALSE;
static EWRAM_DATA bool8 sSceneMenuEnd = FALSE;   // MapTour_SceneMenu
static EWRAM_DATA u32 sChallengeTotal = 0;  // a challenge's frames (kind 3)
static EWRAM_DATA bool8 sChallengeLeft = FALSE;  // it has left the lobby
#define CHALLENGE_TIMEOUT (25 * 60 * 60)
#define CHALLENGE_SHEETS 8
#define SceneIsChallenge() (sMapTourScenes[sTourIndex].kind == 3)

static const struct ObjectEventTemplate *SceneTemplate(const struct MapHeader *header, u8 localId)
{
    u32 i;

    if (header == NULL || header->events == NULL)
        return NULL;
    for (i = 0; i < header->events->objectEventCount; i++)
        if (header->events->objectEvents[i].localId == localId)
            return &header->events->objectEvents[i];
    return NULL;
}

static const u8 sText_TourPlayerName[] = _("GOLD");

static void SceneGiveParty(void)
{
    u16 move = MOVE_PSYCHIC;
    u8 pp = 40;
    u32 i;

    // A name for the scenes' {PLAYER}: the tour's game never had one given.
    StringCopy(gSaveBlock2Ptr->playerName, sText_TourPlayerName);
    // No "switch Pokemon?" between the foe's: its YES opened the party
    // and A kept trying to send out the one already in (Giovanni).
    gSaveBlock2Ptr->optionsBattleStyle = OPTIONS_BATTLE_STYLE_SET;
    ZeroPlayerPartyMons();
    // A challenge's team: four at level 50, none banned or alike, as the
    // Battle Frontier's rules ask (no Mewtwo, no two of one species).
    if (sTourIndex < ARRAY_COUNT(sMapTourScenes) && SceneIsChallenge())
    {
        static const u16 sSpecies[4] = {SPECIES_ALAKAZAM, SPECIES_LUCARIO, SPECIES_GENGAR, SPECIES_GARCHOMP};
        // A picks the first move every turn, so it is one no type is immune
        // to (Gengar's Shadow Ball did nothing to an Azurill, turn after
        // turn, on the Trainer Hill's 2F); the second is the strong one.
        static const u16 sTeamMoves[4] = {MOVE_DAZZLING_GLEAM, MOVE_FLASH_CANNON, MOVE_DARK_PULSE, MOVE_IRON_HEAD};
        static const u16 sTeamMoves2[4] = {MOVE_PSYCHIC, MOVE_AURA_SPHERE, MOVE_SHADOW_BALL, MOVE_EARTHQUAKE};
        u8 level = 50;

        for (i = 0; i < 4; i++)
        {
            CreateMonWithIVs(&gPlayerParty[i], sSpecies[i], level, 0, OTID_STRUCT_PLAYER_ID, 31);
            move = sTeamMoves[i];
            SetMonData(&gPlayerParty[i], MON_DATA_MOVE1, &move);
            SetMonData(&gPlayerParty[i], MON_DATA_PP1, &pp);
            move = sTeamMoves2[i];
            SetMonData(&gPlayerParty[i], MON_DATA_MOVE2, &move);
            SetMonData(&gPlayerParty[i], MON_DATA_PP2, &pp);
        }
        CalculatePlayerPartyCount();
        return;
    }
    // Three, for the multi battles that ask for a team (Ariana's); the
    // second and third with moves for what Psychic can't touch (Silver's
    // Sneasel, which outlasted the first on Victory Road).
    static const u16 sMoves[3] = {MOVE_PSYCHIC, MOVE_AURA_SPHERE, MOVE_SHADOW_BALL};

    for (i = 0; i < 3; i++)
    {
        move = sMoves[i];
        CreateMonWithIVs(&gPlayerParty[i], SPECIES_MEWTWO, 100, 0, OTID_STRUCT_PLAYER_ID, 31);
        SetMonData(&gPlayerParty[i], MON_DATA_MOVE1, &move);
        SetMonData(&gPlayerParty[i], MON_DATA_PP1, &pp);
    }
    CalculatePlayerPartyCount();
}

static void SceneWarp(void)
{
    const struct MapTourScene *scene;
    const struct MapHeader *header;
    u32 i;

    // only=: just these scenes of the range. Also passed over: the Contest
    // Hall's contest frame script, which only the Contest Lobby starts, once
    // it has picked the contest and its four contestants; on its own it has
    // none and froze. The contest is played from the lobby instead (the
    // Contest challenge at the end of the list).
    while (sTourIndex < sTourEnd && sTourIndex < ARRAY_COUNT(sMapTourScenes)
        && (TourSkip(sTourIndex) || sMapTourScenes[sTourIndex].var == VAR_CONTEST_HALL_STATE))
        sTourIndex++;
    if (sTourIndex >= sTourEnd || sTourIndex >= ARRAY_COUNT(sMapTourScenes))
    {
        sTourState = TOUR_DONE;
        CtrTour_Note("TOUR DONE", sTourIndex, 0, 0);
        return;
    }
    scene = &sMapTourScenes[sTourIndex];
    header = Overworld_GetMapHeaderByGroupAndId(scene->mapGroup, scene->mapNum);
    for (i = 0; i < 6; i++)
    {
        const struct ObjectEventTemplate *t;

        if (scene->show[i] && (t = SceneTemplate(header, scene->show[i])) != NULL && t->flagId)
            FlagClear(t->flagId);
        if (scene->hide[i] && (t = SceneTemplate(header, scene->hide[i])) != NULL && t->flagId)
            FlagSet(t->flagId);
    }
    // A challenge's attendant at the counter (the Trainer Hill's is put
    // there only by the map's return script).
    if (scene->kind == 3 && scene->localId)
    {
        const struct ObjectEventTemplate *t = SceneTemplate(header, scene->localId);

        if (t != NULL && t->flagId)
            FlagClear(t->flagId);
    }
    // Challenges are for after the League (the Trainer Hill was closed).
    if (scene->kind == 3)
        FlagSet(FLAG_SYS_GAME_CLEAR);
    if (scene->var && scene->kind != 3)
        VarSet(scene->var, scene->value);
    SceneGiveParty();
    // Jasmine's lighthouse scene (a story step): the SecretPotion she is
    // given, from Cianwood's pharmacy.
    if (scene->var == VAR_OLIVINE_CITY_STATE && scene->value == 4 && !CheckBagHasItem(ITEM_SECRET_POTION, 1))
        AddBagItem(ITEM_SECRET_POTION, 1);
    SeedRng(0x48C5u + sTourIndex);
    CtrTour_Warping(sTourIndex, scene->mapGroup, scene->mapNum);
    {
        // at=X,Y: somewhere else for the player than the scene's place.
        u16 atX = scene->x, atY = scene->y;

        if (CtrTour_At(&atX, &atY))
            CtrTour_Note("TOUR AT", atX, atY, 0);
        SetWarpDestination(scene->mapGroup, scene->mapNum, WARP_ID_NONE, atX, atY);
        WarpIntoMap();
        // SetWarpDestination's coordinates are signed bytes: a place past
        // column or row 127 (the Olivine lighthouse's top, x 156) wrapped round
        // to the map's middle.
        gSaveBlock1Ptr->location.x = gSaveBlock1Ptr->pos.x = atX;
        gSaveBlock1Ptr->location.y = gSaveBlock1Ptr->pos.y = atY;
    }
    SetMainCallback2(CB2_LoadMap);
    sTourState = TOUR_SCENE_LOADING;
    sSceneFrame = sSceneIdle = sSceneSinceShot = sSceneTotal = 0;
    sSceneShots = sSceneSheet = 0;
    sSceneStarted = FALSE;
    sSceneEnding = FALSE;
    sChallengeTotal = 0;
    sChallengeLeft = FALSE;
    sTourSettled = 0;
}

static void SceneSheetDone(void)
{
    char path[48];

    if (sSceneShots == 0)
        return;
    sprintf(path, "sdmc:/3ds/hns3ds/tour/scene_%03u_%c.png", sTourIndex, 'a' + sSceneSheet);
    CtrVideo_WriteSheet(path);
    sSceneShots = 0;
    sSceneSheet++;
}

static bool8 SceneSomeoneMoves(void)
{
    u32 i;

    for (i = 0; i < OBJECT_EVENTS_COUNT; i++)
        if (gObjectEvents[i].active && gObjectEvents[i].heldMovementActive && !gObjectEvents[i].heldMovementFinished)
            return TRUE;
    return FALSE;
}

static void SceneStart(void)
{
    const struct MapTourScene *scene = &sMapTourScenes[sTourIndex];
    u32 i;

    if (scene->var)
        VarSet(scene->var, scene->value);
    // A challenge begun by stepping on its tile (the Trainer Hill's entry,
    // localId 0) runs it as a trigger does.
    if ((scene->kind == 0 || (scene->kind == 3 && scene->localId == 0)) && gMapHeader.events != NULL)
    {
        for (i = 0; i < gMapHeader.events->coordEventCount; i++)
        {
            const struct CoordEvent *c = &gMapHeader.events->coordEvents[i];

            if (c->x == scene->x && c->y == scene->y && c->script != NULL)
            {
                ScriptContext_SetupScript(c->script);
                break;
            }
        }
    }
    else if (scene->kind == 2 || scene->kind == 3)
    {
        const struct ObjectEventTemplate *t = SceneTemplate(&gMapHeader, scene->localId);
        u8 id;

        if (t != NULL && t->script != NULL && !TryGetObjectEventIdByLocalIdAndMap(scene->localId, gSaveBlock1Ptr->location.mapNum, gSaveBlock1Ptr->location.mapGroup, &id))
        {
            ObjectEventTurn(&gObjectEvents[gPlayerAvatar.objectEventId], DIR_NORTH);
            gSpecialVar_LastTalked = scene->localId;
            gSelectedObjectEvent = id;
            ScriptContext_SetupScript(t->script);
        }
    }
    CtrTour_Note("TOUR SCENE", sTourIndex, scene->mapGroup, scene->mapNum);
}

// A scene's script still going: running, or waiting on a choice (a YES/NO,
// a menu), when its context stops and only the locked controls tell.
static bool8 SceneScriptBusy(void)
{
    return ScriptContext_IsEnabled() || ArePlayerFieldControlsLocked();
}

/*
 * A challenge (kind 3): begun by talking to its attendant, played through to
 * its end - back in the lobby it began in, idle - or for 25 minutes at most.
 * Pictures as a scene's, up to CHALLENGE_SHEETS sheets, every 3 seconds on
 * the field and while anyone moves.
 */
static void TourChallenge(void)
{
    const struct MapTourScene *scene = &sMapTourScenes[sTourIndex];
    bool32 home = gSaveBlock1Ptr->location.mapGroup == scene->mapGroup
               && gSaveBlock1Ptr->location.mapNum == scene->mapNum;
    bool32 busy = SceneScriptBusy() || gMain.callback2 != CB2_Overworld || gPaletteFade.active;

    sChallengeTotal++;
    if (!home && gMain.callback2 == CB2_Overworld)
        sChallengeLeft = TRUE;
    if (sChallengeTotal >= CHALLENGE_TIMEOUT)
    {
        SceneSheetDone();
        CtrTour_Note("TOUR TIMEOUT", sTourIndex, sSceneSheet, 0);
        DoSoftReset();
        return;
    }
    sSceneIdle = busy ? 0 : sSceneIdle + 1;
    sSceneSinceShot++;
    if (gMain.callback2 == CB2_Overworld && sSceneSinceShot >= 16
     && (sSceneSinceShot >= 180 || SceneSomeoneMoves()) && sSceneSheet < CHALLENGE_SHEETS && sSceneShots < SCENE_SHOTS)
    {
        CtrVideo_RequestSheetShot(sSceneShots);
        sSceneShots++;
        sSceneSinceShot = 0;
    }
    if (sSceneShots >= SCENE_SHOTS && sSceneSinceShot >= 3)
        SceneSheetDone();
    // Over: back at the lobby having left it, or never let out of it.
    // (A challenge the player walks into - the Trainer Hill - has three
    // minutes to leave the lobby before it counts as not begun.)
    if (home && sSceneIdle >= 120 && sChallengeTotal > 600
     && (sChallengeLeft || !scene->value || sChallengeTotal > 3 * 60 * 60))
    {
        if (sSceneSinceShot < 3)
            return;
        SceneSheetDone();
        CtrRunOff_LogLeftovers();
        CtrTour_Note(sChallengeLeft ? "TOUR SHOT" : "TOUR REFUSED", sTourIndex, sSceneSheet, 0);
        sTourIndex++;
        SceneWarp();
    }
}

// The Battle Frontier's party screen in a scene (not a challenge, kind 3,
// which is given a party it can choose from): the tour has set up no
// challenge, so the screen offers the save's own party, refused, and the
// script asks again for ever (337, 339). The scene ends there instead: the
// screen isn't opened, the script stays waiting, and TourScene writes the
// scene's SHOT and goes on to the next (Fable, 11-30 05:25).
bool8 MapTour_SceneMenu(void)
{
    if (!MapTour_Active() || sTourState != TOUR_SCENE_RUNNING || SceneIsChallenge())
        return FALSE;
    sSceneMenuEnd = TRUE;
    return TRUE;
}

static void TourScene(void)
{
    bool32 field = gMain.callback2 == CB2_Overworld && !gPaletteFade.active;
    bool32 busy;

    // A battle's time doesn't count to the timeout: a trainer's whole team
    // (Silver's, Lance's) took longer than a scene may.
    if (sTourState != TOUR_SCENE_RUNNING || gMain.callback2 == CB2_Overworld)
        sSceneFrame++;
    if (sTourState == TOUR_SCENE_LOADING)
    {
        sTourSettled = field ? sTourSettled + 1 : 0;
        // A frame script runs as the map loads: pictured from the start.
        if (sTourSettled >= 20 || (sMapTourScenes[sTourIndex].kind == 1 && ScriptContext_IsEnabled()))
        {
            if (sMapTourScenes[sTourIndex].kind != 1 || !ScriptContext_IsEnabled())
                SceneStart();
            else
                CtrTour_Note("TOUR SCENE", sTourIndex, sMapTourScenes[sTourIndex].mapGroup, sMapTourScenes[sTourIndex].mapNum);
            sTourState = TOUR_SCENE_RUNNING;
            sSceneFrame = 0;
            sSceneSinceShot = 1000;
        }
        else if (sSceneFrame > 900)
        {
            CtrTour_Note("TOUR GAVEUP", sTourIndex, 0, 0);
            sTourIndex++;
            SceneWarp();
        }
        return;
    }
    if (sSceneTotal < 0xFFFF)
        sSceneTotal++;
    if (SceneIsChallenge())
    {
        TourChallenge();
        return;
    }
    // The Frontier's party screen (MapTour_SceneMenu): the scene's last
    // pictures, its SHOT, and the next scene after a soft reset (the script
    // is left waiting; the tour starts again past this scene, index.tsv).
    if (sSceneMenuEnd)
    {
        sSceneMenuEnd = FALSE;
        SceneSheetDone();
        CtrRunOff_LogLeftovers();
        CtrTour_Note("TOUR MENU", sTourIndex, 0, 0);
        CtrTour_Note("TOUR SHOT", sTourIndex, sSceneSheet, 0);
        DoSoftReset();
        return;
    }
    // 90 s on the field, or 10 minutes in all (a menu the tour's A can't get past).
    if (sSceneFrame >= SCENE_TIMEOUT || sSceneTotal >= 36000)
    {
        SceneSheetDone();
        CtrTour_Note("TOUR TIMEOUT", sTourIndex, 0, 0);
        DoSoftReset();
        return;
    }
    busy = SceneScriptBusy() || gMain.callback2 != CB2_Overworld || gPaletteFade.active;
    sSceneIdle = busy ? 0 : sSceneIdle + 1;
    sSceneSinceShot++;
    // Pictures of the field: while someone moves, and every 3 seconds.
    if (gMain.callback2 == CB2_Overworld && sSceneSinceShot >= 16
     && (sSceneSinceShot >= 180 || SceneSomeoneMoves()) && sSceneSheet < 2 && sSceneShots < SCENE_SHOTS)
    {
        CtrVideo_RequestSheetShot(sSceneShots);
        sSceneShots++;
        sSceneSinceShot = 0;
    }
    // A full sheet is written once its last picture is in (3 frames on).
    if (sSceneShots >= SCENE_SHOTS && sSceneSinceShot >= 3 && !sSceneEnding)
        SceneSheetDone();
    if (sSceneIdle >= 90 && sSceneFrame > 60)
    {
        // The last picture, as the scene left the field, then the next.
        if (!sSceneEnding)
        {
            sSceneEnding = TRUE;
            if (sSceneSheet < 2 && sSceneShots < SCENE_SHOTS)
            {
                CtrVideo_RequestSheetShot(sSceneShots);
                sSceneShots++;
            }
            sSceneSinceShot = 0;
            return;
        }
        if (sSceneSinceShot < 3)
            return;
        sSceneEnding = FALSE;
        SceneSheetDone();
        CtrRunOff_LogLeftovers();
        CtrTour_Note("TOUR SHOT", sTourIndex, sSceneSheet, 0);
        sTourIndex++;
        SceneWarp();
        return;
    }
}
#endif

#ifdef PLATFORM_3DS
// songs=1: each track from silence, recorded 5 seconds as played, to
// sdmc:/3ds/hns3ds/tour/song_<n>.raw (16-bit stereo, the mixer's rate).
static const u16 sTourSongs[] = {
    MUS_HG_TITLE, MUS_HG_INTRO, MUS_HG_HO_OH_APPEARS, MUS_HG_LUGIA_APPEARS, MUS_HG_BELL_TOWER,
    MUS_HG_CAUGHT, MUS_HG_HEAL, MUS_HG_LEVEL_UP, MUS_HG_OBTAIN_ITEM, MUS_HG_EVOLVED,
    MUS_HG_OBTAIN_BADGE, MUS_HG_RECEIVE_POKEMON,
};

static void TourSongs(void)
{
    static u8 sSong, sStep;
    static u16 sWait;
    char path[64];

    switch (sStep)
    {
    case 0: // silence first
        m4aMPlayAllStop();
        if (++sWait >= 60)
        {
            sWait = 0;
            if (sSong >= ARRAY_COUNT(sTourSongs))
            {
                CtrTour_Note("TOUR DONE", sSong, 0, 0);
                sStep = 2;
                return;
            }
            snprintf(path, sizeof(path), "sdmc:/3ds/hns3ds/tour/song_%u.raw", sTourSongs[sSong]);
            m4aSongNumStart(sTourSongs[sSong], FALSE);
            CtrAudio_Record(path, 300);
            CtrTour_Note("TOUR SONG", sTourSongs[sSong], 0, 0);
            sStep = 1;
        }
        break;
    case 1: // until the recording is written
        if (!CtrAudio_Recording() || ++sWait >= 600)
        {
            sWait = 0;
            sSong++;
            sStep = 0;
        }
        break;
    }
}
#endif

void MapTour_Frame(void)
{
    bool32 field;

#ifdef PLATFORM_3DS
    // transition=: the battle's opening pictured every 3 frames (7000 on),
    // for 600 frames from the battle's start (the intro's slide and the send-out too).
    if (sTourState == TOUR_BATTLE && CtrTour_Transition() >= 0)
    {
        static u16 sTransitionFrame;

        if (sTransitionFrame < 600 && sTransitionFrame++ % 3 == 0)
            CtrTour_Shot(7000 + sTransitionFrame / 3, 0, 0, 0, 0, CtrTour_Transition(), sTransitionFrame);
    }
    if (sTourState == TOUR_BATTLE && CtrTour_Backgrounds())
    {
        TourBackgrounds();
        return;
    }
    if (sTourState == TOUR_BATTLE && CtrTour_Check())
    {
        TourCheck();
        return;
    }
    // pyramidbag= with scenes=1 only=432: once standing still on the
    // Pyramid's first floor, the tour hands over (to try the bag by hand).
    if (sTourState == TOUR_SCENE_RUNNING
     && ((CtrTour_PyramidBag() && CurrentBattlePyramidLocation() == PYRAMID_LOCATION_FLOOR) || CtrTour_Hand()))
    {
        static u16 sStill;

        if (gMain.callback2 == CB2_Overworld && !gPaletteFade.active && !ScriptContext_IsEnabled())
            sStill++;
        else
            sStill = 0;
        if (sStill >= 60)
        {
            CtrTour_Note(CtrTour_Hand() ? "TOUR HAND" : "TOUR PYRAMIDFLOOR", sTourIndex, CtrTour_Hand(), ArePlayerFieldControlsLocked());
            // hand=2-4: the mode the area's own scripts would have set.
            switch (CtrTour_Hand())
            {
            case 2:
                FlagSet(FLAG_SYS_SAFARI_MODE);
                gNumSafariBalls = 30;
                break;
            case 3:
                FlagSet(FLAG_SYS_BUG_CONTEST_MODE);
                break;
            case 4:
                VarSet(VAR_FRONTIER_BATTLE_MODE, FRONTIER_MODE_MULTIS);
                break;
            case 5:
                // The Berry Blender with three in-game opponents, as its
                // script starts it: a Berry chosen from the bag by hand.
                AddBagItem(ITEM_CHERI_BERRY, 5);
                AddBagItem(ITEM_PECHA_BERRY, 5);
                gSpecialVar_0x8004 = 3;
                DoBerryBlending();
                break;
            }
            if (CtrTour_Hand())
                FlagSet(FLAG_SYS_POKEMON_GET);
            // The scene's start left the player held: free to walk again.
            UnfreezeObjectEvents();
            UnlockPlayerFieldControls();
            sTourState = TOUR_WAITING;
            // pyramidbag=3: the first Pokemon at half HP and its first
            // move's PP gone, for the bag's items to mend.
            if (CtrTour_PyramidBag() == 3)
            {
                u16 hp = GetMonData(&gPlayerParty[0], MON_DATA_MAX_HP) / 2;
                u8 pp = 0;

                SetMonData(&gPlayerParty[0], MON_DATA_HP, &hp);
                SetMonData(&gPlayerParty[0], MON_DATA_PP1, &pp);
                // The tour's save may have no party flag: POKéMON on the
                // bottom screen's column would be greyed out.
                FlagSet(FLAG_SYS_POKEMON_GET);
            }
            // pyramidbag=2: a wild battle there, to try the bag in battle.
            if (CtrTour_PyramidBag() == 2)
            {
                ZeroEnemyPartyMons();
                CreateMonWithIVs(&gEnemyParty[0], SPECIES_MAGIKARP, 30, 0xFF, OTID_STRUCT_PLAYER_ID, 0);
                BattleSetup_StartWildBattle();
            }
            return;
        }
    }
    if (sTourState == TOUR_SONGS)
    {
        TourSongs();
        return;
    }
    // corner=: once the Game Corner has loaded and the screen settled, the
    // player is set free there with the Coin Case and the coins asked for.
    if (sTourState == TOUR_CORNER)
    {
        static u16 sStill;

        if (gMain.callback2 == CB2_Overworld && !gPaletteFade.active)
            sStill++;
        else
            sStill = 0;
        if (sStill < 60)
            return;
        if (!CheckBagHasItem(ITEM_COIN_CASE, 1))
            AddBagItem(ITEM_COIN_CASE, 1);
        SetCoins(CtrTour_CornerCoins());
        FlagSet(FLAG_SYS_POKEMON_GET);
        UnfreezeObjectEvents();
        UnlockPlayerFieldControls();
        CtrTour_Note("TOUR CORNER", CtrTour_Corner(), CtrTour_CornerCoins() >> 8, CtrTour_CornerCoins() & 0xFF);
        sTourState = TOUR_WAITING;
        return;
    }
    // weather=2: the first map's weather through a day, as a player standing
    // there would see it change (src/dynamic_weather.c, MinuteUpdate). Each
    // cycle is a little over the overworld's game minute; the clock moves on
    // three hours at its start and the picture is taken at its end.
    if (sTourState == TOUR_WEATHER_LIVE)
    {
        static u16 sFrame;
        static u8 sStep;

        if (gMain.callback2 != CB2_Overworld)
            return;
        // weather=3: nothing more; the player plays on in that weather.
        if (CtrTour_WeatherHold())
            return;
        if (++sFrame < 3800)
            return;
        sFrame = 0;
        CtrTour_Shot(9000 + sStep, gSaveBlock1Ptr->location.mapGroup, gSaveBlock1Ptr->location.mapNum,
                     gSaveBlock1Ptr->location.mapGroup, gSaveBlock1Ptr->location.mapNum,
                     CtrTour_Hour(), GetSavedWeather());
        if (++sStep >= 9)
        {
            CtrTour_Note("TOUR WEATHERDONE", sStep, 0, 0);
            sTourState = TOUR_WAITING;
            return;
        }
        CtrTour_SetHour(CtrTour_Hour() + 3);
        // With snow=: the lying snow stepped up and back down, a level per
        // cycle, redrawn by the minute check as a player would see it.
        if (CtrTour_SnowLevel() != 0)
        {
            static const u8 sLevels[] = {0, 2, 4, 6, 8, 8, 6, 3, 0};

            CtrTour_SetSnowLevel(sLevels[sStep < ARRAY_COUNT(sLevels) ? sStep : 0]);
        }
        return;
    }
    if (sTourState == TOUR_SCENE_LOADING || sTourState == TOUR_SCENE_RUNNING)
    {
        TourScene();
        return;
    }
#endif
    if (sTourState == TOUR_SHOT)
    {
        // The picture is taken from what this frame shows (3DS) or what the
        // hardware holds in the next (GBA); the warp waits for both.
        TourAfterShot(sTourIndex, ++sTourWait);
        if (sTourWait >= 3)
        {
#ifdef PLATFORM_3DS
            // weather=2: stay on this map, the player free to walk.
            if (CtrTour_WeatherLive())
            {
                CtrTour_Note("TOUR WEATHERLIVE", sTourIndex, ArePlayerFieldControlsLocked(), CtrTour_Hour());
                UnfreezeObjectEvents();
                UnlockPlayerFieldControls();
                sTourState = TOUR_WEATHER_LIVE;
                return;
            }
            // songs=1: the banner sound's candidates, recorded one by one.
            if (CtrTour_Songs())
            {
                CtrTour_Note("TOUR SONGS", sTourIndex, 0, 0);
                sTourState = TOUR_SONGS;
                return;
            }
            // pyramidbag=1: the Battle Pyramid's bag, a few items in it, and
            // the tour stops there.
            if (CtrTour_PyramidBag())
            {
                static const u16 items[] = {ITEM_POTION, ITEM_SUPER_POTION, ITEM_FULL_HEAL, ITEM_ETHER,
                                            ITEM_X_ATTACK, ITEM_X_DEFENSE, ITEM_ORAN_BERRY, ITEM_SITRUS_BERRY,
                                            ITEM_REVIVE, ITEM_HYPER_POTION};
                u32 i;

                for (i = 0; i < ARRAY_COUNT(items); i++)
                    AddPyramidBagItem(items[i], 1 + i % 3);
                CtrTour_Note("TOUR PYRAMIDBAG", sTourIndex, 0, 0);
                sTourState = TOUR_WAITING;
                InitBattlePyramidBagCursorPosition();
                GoToBattlePyramidBagMenu(PYRAMIDBAG_LOC_FIELD, CB2_ReturnToField);
                return;
            }
            // The battle preview (tour.txt's battle=): a wild battle on the
            // first map, in the environment asked for, and the tour stops.
            if (CtrTour_Battle() >= 0)
            {
                // Totodile female and the foe male (personality's low byte),
                // so a move like Attract works; tour.txt's move= in slot 1.
                // The sweep's Totodile is the lower level: one-hit KO moves fail and
                // nothing it uses makes the foe faint.
                CreateMonWithIVs(&gPlayerParty[0], SPECIES_TOTODILE, CtrTour_Sweep() ? 50 : CtrTour_Check() ? 100 : 20, 0, OTID_STRUCT_PLAYER_ID, 31);
                if (CtrTour_Check())
                {
                    // The fix check: the first of moves=, a burn on the player's
                    // side and poison on the foe's (the HP bars' status badges).
                    u16 move = CtrTour_CheckMove(0);
                    u8 pp = 30;
                    // (The sweep has neither: a two-turn move's two burns ended it.)
                    u32 status = CtrTour_Sweep() ? STATUS1_NONE : CtrTour_SwapStatus() ? STATUS1_POISON : STATUS1_BURN;

                    SetMonData(&gPlayerParty[0], MON_DATA_MOVE1, &move);
                    SetMonData(&gPlayerParty[0], MON_DATA_PP1, &pp);
                    SetMonData(&gPlayerParty[0], MON_DATA_STATUS, &status);
                }
                else if (CtrTour_Move() != 0)
                {
                    u16 move = CtrTour_Move();
                    u8 pp = 30;

                    SetMonData(&gPlayerParty[0], MON_DATA_MOVE1, &move);
                    SetMonData(&gPlayerParty[0], MON_DATA_PP1, &pp);
                }
                CalculatePlayerPartyCount();
                ZeroEnemyPartyMons();
                CreateMonWithIVs(&gEnemyParty[0], CtrTour_Foe() ? CtrTour_Foe() : SPECIES_LAPRAS, CtrTour_Check() ? 100 : 20, 0xFF, OTID_STRUCT_PLAYER_ID, 0);
                if (CtrTour_Check())
                {
                    // Only Splash, so the foe never puts the check to sleep.
                    u16 moves[MAX_MON_MOVES] = {MOVE_SPLASH, MOVE_NONE, MOVE_NONE, MOVE_NONE};
                    u32 status = CtrTour_Sweep() ? STATUS1_NONE : CtrTour_SwapStatus() ? STATUS1_BURN : STATUS1_POISON;
                    u8 pp = 40;
                    u32 i;

                    for (i = 0; i < MAX_MON_MOVES; i++)
                        SetMonData(&gEnemyParty[0], MON_DATA_MOVE1 + i, &moves[i]);
                    SetMonData(&gEnemyParty[0], MON_DATA_PP1, &pp);
                    SetMonData(&gEnemyParty[0], MON_DATA_STATUS, &status);
                }
                else if (CtrTour_FoeMove() != 0)
                {
                    // foemove=: the foe knows only that move (a weather move
                    // that outlasts the battle, dynamic_weather.c).
                    u16 moves[MAX_MON_MOVES] = {CtrTour_FoeMove(), MOVE_NONE, MOVE_NONE, MOVE_NONE};
                    u8 pp = 30;
                    u32 i;

                    for (i = 0; i < MAX_MON_MOVES; i++)
                        SetMonData(&gEnemyParty[0], MON_DATA_MOVE1 + i, &moves[i]);
                    SetMonData(&gEnemyParty[0], MON_DATA_PP1, &pp);
                }
                CtrTour_Note("TOUR BATTLE", sTourIndex, 0, 0);
                sTourState = TOUR_BATTLE;
                // trainer=N: against that trainer and its party, the player
                // with three Pokemon, for the rows of Poke Balls.
                if (CtrTour_Trainer() != 0)
                {
                    CreateMonWithIVs(&gPlayerParty[1], SPECIES_CHIKORITA, 50, 0, OTID_STRUCT_PLAYER_ID, 31);
                    CreateMonWithIVs(&gPlayerParty[2], SPECIES_CYNDAQUIL, 50, 0, OTID_STRUCT_PLAYER_ID, 31);
                    CalculatePlayerPartyCount();
                    InitTrainerBattleParameter();
                    TRAINER_BATTLE_PARAM.opponentA = CtrTour_Trainer();
                    gNoOfApproachingTrainers = 1;
                    BattleSetup_StartTrainerBattle();
                    return;
                }
                BattleSetup_StartWildBattle();
                return;
            }
#endif
            sTourState = TOUR_VISITING;
            sTourIndex++;
            TourWarp();
        }
        return;
    }
    if (sTourState != TOUR_STARTING && sTourState != TOUR_VISITING)
        return;
    field = gMain.callback2 == CB2_Overworld && !gPaletteFade.active;
    sTourSettled = field ? sTourSettled + 1 : 0;
    sTourWait++;
    if (sTourState == TOUR_STARTING)
    {
        if (sTourSettled >= 10)
        {
            sTourState = TOUR_VISITING;
#ifdef PLATFORM_3DS
            if (CtrTour_Corner() && TourCornerWarp())
                return;
            if (CtrTour_Scenes())
            {
                SceneWarp();
                return;
            }
#endif
            TourWarp();
        }
        return;
    }
#ifdef PLATFORM_3DS
    // flash=1: Flash's flag set where it may be used in fog (hns728), so the
    // picture shows the fog thinned round the player.
    if (CtrTour_FlashFog() && sTourSettled == 120 && CtrFlash_FogAllowed())
    {
        FlagSet(FLAG_SYS_USE_FLASH);
        CtrTour_Note("TOUR FLASH", sTourIndex, 0, 0);
    }
#endif
    // weather=1: rain and snow take a few seconds to fill the screen.
    if (sTourSettled >= (CtrTour_WeatherShown() ? 300 : MAP_TOUR_SETTLE))
    {
        u8 group = sMapTourList[sTourIndex][0], num = sMapTourList[sTourIndex][1];

        CtrTour_Shot(sTourIndex, group, num,
                     gSaveBlock1Ptr->location.mapGroup, gSaveBlock1Ptr->location.mapNum,
                     gSaveBlock1Ptr->pos.x, gSaveBlock1Ptr->pos.y);
        sTourState = TOUR_SHOT;
        sTourWait = 0;
        return;
    }
    else if (sTourWait >= MAP_TOUR_GIVE_UP)
    {
        CtrTour_Note("TOUR GAVEUP", sTourIndex, sMapTourList[sTourIndex][0], sMapTourList[sTourIndex][1]);
    }
    else
    {
        return;
    }
    sTourIndex++;
    TourWarp();
}
#else
bool8 MapTour_Boot(void)
{
    return FALSE;
}

void MapTour_Frame(void)
{
}
#endif

u8 MapTour_Hour(void)
{
#ifdef PLATFORM_3DS
    return CtrTour_Hour();
#else
    return 12;
#endif
}

s32 MapTour_BattleEnvironment(void)
{
#ifdef PLATFORM_3DS
    if (sTourState == TOUR_BATTLE)
        return CtrTour_Battle();
#endif
    return -1;
}

// Trainers spot the player during a challenge the tour plays (the Trainer
// Hill's floors are its battles); elsewhere in the tour they don't.
bool8 MapTour_TrainersSee(void)
{
#ifdef PLATFORM_3DS
    return (sTourState == TOUR_SCENE_LOADING || sTourState == TOUR_SCENE_RUNNING)
        && sTourIndex < ARRAY_COUNT(sMapTourScenes) && SceneIsChallenge();
#else
    return FALSE;
#endif
}

u8 MapTour_MultichoiceDefault(u8 multichoiceId)
{
    switch (multichoiceId)
    {
    // The Battle Dome before a round: Info, Tourney, Continue, ...: the
    // first showed the foe and asked again, for ever.
    case MULTI_TOURNEY_WITH_RECORD:
    case MULTI_TOURNEY_NO_RECORD:
        return 2;
    // The Dragon's Den Elder's quiz asks again until it is answered right,
    // and the first answer is wrong for the third and fifth questions.
    case MULTI_ELDERQUIIZ3:
        return 1;
    case MULTI_ELDERQUIIZ5:
        return 2;
    }
    return 0xFF;
}


// The Trainer Hill (a walked challenge): each floor's stairs up are its
// second warp (12,1; its first, 2,1, goes back down), the roof's owner is
// talked to and then its elevator taken, and the elevator's attendant talked
// to. The way there is the shortest open path, round people; the direction
// of its first step is held (DPAD_*), 0 when there is no such goal or way.
static bool8 sOwnerTalked;  // the roof's owner, this challenge (MapTour_Keys)

static u16 HillStep(void)
{
    static u8 sFrom[64 * 64];
    static u16 sQueue[64 * 64];
    u16 map = (gSaveBlock1Ptr->location.mapGroup << 8) | gSaveBlock1Ptr->location.mapNum;
    struct ObjectEvent *player = &gObjectEvents[gPlayerAvatar.objectEventId];
    s32 w = gMapHeader.mapLayout->width, h = gMapHeader.mapLayout->height;
    s32 px = player->currentCoords.x - MAP_OFFSET, py = player->currentCoords.y - MAP_OFFSET;
    s32 gx, gy, head = 0, tail = 0, i;
    static const s8 sDx[] = {0, 0, -1, 1}, sDy[] = {1, -1, 0, 0};
    static const u16 sKey[] = {DPAD_DOWN, DPAD_UP, DPAD_LEFT, DPAD_RIGHT};

    if (map == MAP_TRAINER_HILL_ROOF_HNS)
    {
        gx = sOwnerTalked ? 15 : 12;
        gy = sOwnerTalked ? 5 : 7;
    }
    else if (map == MAP_TRAINER_HILL_ELEVATOR_HNS)
        gx = 0, gy = 6;
    else if (map >= MAP_TRAINER_HILL_1F_HNS && map < MAP_TRAINER_HILL_ROOF_HNS && gMapHeader.events->warpCount >= 2)
        gx = gMapHeader.events->warps[1].x, gy = gMapHeader.events->warps[1].y;
    else
        return 0;
    if (w > 64 || h > 64 || (px == gx && py == gy))
        return 0;
    // From the player out: each tile keeps the first step of the way it was
    // reached by. A wall is passed only as a ledge, jumped the way it faces
    // to the tile beyond.
    memset(sFrom, 0xFF, sizeof(sFrom));
    sFrom[py * 64 + px] = 4;
    sQueue[tail++] = py * 64 + px;
    while (head < tail)
    {
        s32 x = sQueue[head] % 64, y = sQueue[head] / 64;
        u8 first = sFrom[y * 64 + x];

        head++;
        for (i = 0; i < 4; i++)
        {
            s32 nx = x + sDx[i], ny = y + sDy[i];
            u8 id;

            if (nx < 0 || ny < 0 || nx >= w || ny >= h)
                continue;
            if (!(nx == gx && ny == gy) && MapGridGetCollisionAt(nx + MAP_OFFSET, ny + MAP_OFFSET))
            {
                u8 behavior = MapGridGetMetatileBehaviorAt(nx + MAP_OFFSET, ny + MAP_OFFSET);
                bool8 ledge = (i == 0 && MetatileBehavior_IsJumpSouth(behavior))
                           || (i == 1 && MetatileBehavior_IsJumpNorth(behavior))
                           || (i == 2 && MetatileBehavior_IsJumpWest(behavior))
                           || (i == 3 && MetatileBehavior_IsJumpEast(behavior));

                if (!ledge)
                    continue;
                nx += sDx[i];
                ny += sDy[i];
                if (nx < 0 || ny < 0 || nx >= w || ny >= h
                 || (!(nx == gx && ny == gy) && MapGridGetCollisionAt(nx + MAP_OFFSET, ny + MAP_OFFSET)))
                    continue;
            }
            // A tile that moves the player on (the floors' slides and
            // walkways) carries them its way, and a slippery one (4F's) on
            // the way they were going, until the next tile is a wall.
            {
                u32 carried;
                s32 going = i;

                for (carried = 0; carried < 64 && !(nx == gx && ny == gy); carried++)
                {
                    u8 behavior = MapGridGetMetatileBehaviorAt(nx + MAP_OFFSET, ny + MAP_OFFSET);
                    s32 d = (behavior == MB_SLIDE_SOUTH || behavior == MB_WALK_SOUTH) ? 0
                          : (behavior == MB_SLIDE_NORTH || behavior == MB_WALK_NORTH) ? 1
                          : (behavior == MB_SLIDE_WEST || behavior == MB_WALK_WEST) ? 2
                          : (behavior == MB_SLIDE_EAST || behavior == MB_WALK_EAST) ? 3
                          : behavior == MB_TRICK_HOUSE_PUZZLE_8_FLOOR ? going : -1;
                    s32 cx, cy;

                    if (d < 0)
                        break;
                    cx = nx + sDx[d];
                    cy = ny + sDy[d];
                    if (cx < 0 || cy < 0 || cx >= w || cy >= h
                     || MapGridGetCollisionAt(cx + MAP_OFFSET, cy + MAP_OFFSET))
                        break;
                    nx = cx;
                    ny = cy;
                    going = d;
                }
            }
            if (sFrom[ny * 64 + nx] != 0xFF)
                continue;
            id = GetObjectEventIdByXY(nx + MAP_OFFSET, ny + MAP_OFFSET);
            if (!(nx == gx && ny == gy) && id != OBJECT_EVENTS_COUNT && id != gPlayerAvatar.objectEventId)
                continue;
            sFrom[ny * 64 + nx] = first == 4 ? i : first;
            if (nx == gx && ny == gy)
                return sKey[sFrom[ny * 64 + nx]];
            sQueue[tail++] = ny * 64 + nx;
        }
    }
    return 0;
}

void MapTour_Keys(void)
{
#ifdef PLATFORM_3DS
    static u16 sTimer;

    // pyramidbag=3: back on the field after a menu, the tour tries walking
    // each way in turn and notes whether the player got anywhere.
    if (sTourState == TOUR_WAITING && CtrTour_PyramidBag() == 3)
    {
        static bool8 sAway;
        static u16 sSettle, sWalk;
        static s16 sX, sY;
        static const u16 dirs[] = {DPAD_DOWN, DPAD_RIGHT, DPAD_UP, DPAD_LEFT};

        if (gMain.callback2 != CB2_Overworld)
        {
            sAway = TRUE;
            sSettle = sWalk = 0;
            return;
        }
        if (!sAway)
            return;
        if (sWalk == 0)
        {
            if (gPaletteFade.active || ScriptContext_IsEnabled() || ArePlayerFieldControlsLocked())
                sSettle = 0;
            else if (++sSettle >= 30)
            {
                sX = gSaveBlock1Ptr->pos.x;
                sY = gSaveBlock1Ptr->pos.y;
                sWalk = 1;
            }
            return;
        }
        if (gSaveBlock1Ptr->pos.x != sX || gSaveBlock1Ptr->pos.y != sY)
        {
            CtrTour_Note("TOUR WALK MOVED", sWalk, gSaveBlock1Ptr->pos.x, gSaveBlock1Ptr->pos.y);
            sAway = FALSE;
            sWalk = 0;
            return;
        }
        if (sWalk > 4 * 24)
        {
            CtrTour_Note("TOUR WALK BLOCKED", sWalk, sX, sY);
            sAway = FALSE;
            sWalk = 0;
            return;
        }
        gMain.heldKeys |= dirs[(sWalk - 1) / 24];
        if ((sWalk - 1) % 24 == 0)
        {
            gMain.newKeys |= dirs[(sWalk - 1) / 24];
            gMain.newAndRepeatedKeys |= dirs[(sWalk - 1) / 24];
        }
        sWalk++;
        return;
    }

    if (sTourState == TOUR_SCENE_RUNNING)
    {
        // A team picked for a multi battle (Ariana's): the three chosen and
        // the cursor put on CONFIRM, which A presses. A alone kept choosing
        // the one on the left (hardware, 2026-11-20).
        bool8 choosing = gMain.callback2 != CB2_Overworld && !gMain.inBattle
                      && gPartyMenu.menuType == PARTY_MENU_TYPE_CHOOSE_HALF;

        // The battle's party, a Pokemon down: the next one standing and not
        // already out, sent in by A (SHIFT). A alone kept choosing the
        // fainted first one.
        if (gMain.inBattle && gMain.callback2 != BattleMainCB2 && gPartyMenu.menuType == PARTY_MENU_TYPE_IN_BATTLE)
        {
            u32 k;

            // The party in battle order here: the ones out come first, one
            // in a single battle and two in a double.
            for (k = IsDoubleBattle() ? 2 : 1; k < PARTY_SIZE; k++)
            {
                if (GetMonData(&gPlayerParty[k], MON_DATA_SPECIES) != SPECIES_NONE
                 && GetMonData(&gPlayerParty[k], MON_DATA_HP) != 0)
                {
                    gPartyMenu.slotId = k;
                    break;
                }
            }
        }
        // The Trainer Hill's floors are what the tour is there to see, and
        // the hill puts every battle at level 50: there, the player's side
        // is kept standing (HP back to full under half, as the fix check
        // does), so four floors of trainers in a row don't end it on 1F.
        // (The battles themselves are still the game's.)
        if (gMain.inBattle && sTourIndex < ARRAY_COUNT(sMapTourScenes) && SceneIsChallenge()
         && sMapTourScenes[sTourIndex].mapGroup == MAP_GROUP(MAP_TRAINER_HILL_ENTRANCE_HNS)
         && sMapTourScenes[sTourIndex].mapNum == MAP_NUM(MAP_TRAINER_HILL_ENTRANCE_HNS))
        {
            u32 b;

            for (b = 0; b < MAX_BATTLERS_COUNT; b += 2)
            {
                if (gBattleMons[b].hp != 0 && gBattleMons[b].hp < gBattleMons[b].maxHP / 2)
                    gBattleMons[b].hp = gBattleMons[b].maxHP;
                // A picks the first move every turn: it never runs out
                // (Gengar's Shadow Ball did on 2F, and the turn stuck).
                if (gBattleMons[b].pp[0] < 5)
                    gBattleMons[b].pp[0] = 5;
            }
            // And each foe down to 1 HP, so a battle is a hit or two (at
            // level 50 on both sides one took five minutes, and the
            // challenge's 25 ran out on 3F).
            for (b = 1; b < MAX_BATTLERS_COUNT; b += 2)
                if (gBattleMons[b].hp > 1)
                    gBattleMons[b].hp = 1;
        }
        // A challenge's battles: the move A picks is the first one the
        // game lets the Pokemon use now (Torment, Disable, Taunt, no PP),
        // or the turn asks again for ever (Torment on the Trainer Hill's 3F).
        if (gMain.inBattle && sTourIndex < ARRAY_COUNT(sMapTourScenes) && SceneIsChallenge())
        {
            u32 b, m;

            for (b = 0; b < MAX_BATTLERS_COUNT && b < gBattlersCount; b += 2)
            {
                u32 unusable = CheckMoveLimitations(b, 0, MOVE_LIMITATIONS_ALL);

                for (m = 0; m < MAX_MON_MOVES; m++)
                {
                    if (gBattleMons[b].moves[m] != MOVE_NONE && !(unusable & (1u << m)))
                    {
                        gMoveSelectionCursor[b] = m;
                        break;
                    }
                }
            }
        }
        // A party menu choosing one Pokemon (ChoosePartyMon): the second,
        // as the first is often the one the script refuses (the
        // Bug-Catching Contest's judging asks again for ever for it).
        if (!gMain.inBattle && gMain.callback2 != CB2_Overworld
         && gPartyMenu.menuType == PARTY_MENU_TYPE_CHOOSE_MON
         && gPartyMenu.slotId == 0 && gPlayerPartyCount > 1)
            gPartyMenu.slotId = 1;
        if (choosing && gSelectedOrderFromParty[0] == 0)
        {
            u32 k;

            // As many as asked for: three for a multi battle, the facility's
            // own number for a Battle Frontier challenge.
            u32 need = VarGet(VAR_FRONTIER_FACILITY) == FACILITY_MULTI_OR_EREADER ? 3 : gSpecialVar_0x8005;

            if (need == 0 || need > ARRAY_COUNT(gSelectedOrderFromParty))
                need = 3;
            for (k = 0; k < ARRAY_COUNT(gSelectedOrderFromParty); k++)
                gSelectedOrderFromParty[k] = k < need && k < gPlayerPartyCount ? k + 1 : 0;
            gPartyMenu.slotId = PARTY_SIZE;
        }
        // The Trainer Hill's owner talked to (his script seen running on
        // the roof): the elevator next.
        if (sChallengeTotal < 130)
            sOwnerTalked = FALSE;
        else if (SceneScriptBusy() && gSaveBlock1Ptr->location.mapGroup == MAP_GROUP(MAP_TRAINER_HILL_ROOF_HNS)
              && gSaveBlock1Ptr->location.mapNum == MAP_NUM(MAP_TRAINER_HILL_ROOF_HNS))
            sOwnerTalked = TRUE;
        // A challenge that needs walking (kind 3's value): on the field with
        // nothing running, away from the lobby, a direction held - up for
        // the Battle Pike's doors, round about for the Pyramid's and the
        // Trainer Hill's floors - and A now and then (items, trainers).
        if (sTourIndex < ARRAY_COUNT(sMapTourScenes) && SceneIsChallenge() && sMapTourScenes[sTourIndex].value
         && !SceneScriptBusy() && gMain.callback2 == CB2_Overworld && sChallengeTotal > 120)
        {
            static const u16 sWander[] = {DPAD_UP, DPAD_LEFT, DPAD_UP, DPAD_RIGHT, DPAD_UP, DPAD_DOWN, DPAD_RIGHT, DPAD_LEFT};
            bool32 atHome = gSaveBlock1Ptr->location.mapGroup == sMapTourScenes[sTourIndex].mapGroup
                         && gSaveBlock1Ptr->location.mapNum == sMapTourScenes[sTourIndex].mapNum;
            // Still in the lobby, not yet gone: up, to the way in. Back
            // in it after: left alone.
            u16 hill = atHome ? 0 : HillStep();

            u16 dir = (sMapTourScenes[sTourIndex].value == 1 || atHome) ? DPAD_UP
                    : hill ? hill
                    : sWander[(sChallengeTotal / 50 + (Random() & 1)) % ARRAY_COUNT(sWander)];

            if (atHome && sChallengeLeft)
                return;

            // Held, and new only as it starts, as a thumb on the pad: a press
            // new every frame never took the player through the Trainer
            // Hill's door (a real one did).
            static u16 sLastDir;

            gMain.heldKeys |= dir;
            if (dir != sLastDir)
            {
                gMain.newKeys |= dir;
                gMain.newAndRepeatedKeys |= dir;
            }
            sLastDir = dir;
            if (++sTimer >= 30)
            {
                sTimer = 0;
                gMain.newKeys |= A_BUTTON;
                gMain.heldKeys |= A_BUTTON;
                gMain.newAndRepeatedKeys |= A_BUTTON;
            }
            return;
        }
        // A scene's text and battles: A every 30 frames while it runs.
        if (SceneScriptBusy() || gMain.callback2 != CB2_Overworld)
        {
            if (++sTimer >= 30)
            {
                sTimer = 0;
                if (choosing)
                    gPartyMenu.slotId = PARTY_SIZE;
                // The bedroom clock's "Is this the correct time?" opens on
                // NO, which goes back to the clock: up to YES first.
                if (WallClock_ConfirmShown() && Menu_GetCursorPos() != 0)
                {
                    gMain.newKeys |= DPAD_UP;
                    gMain.newAndRepeatedKeys |= DPAD_UP;
                    return;
                }
                gMain.newKeys |= A_BUTTON;
                gMain.heldKeys |= A_BUTTON;
                gMain.newAndRepeatedKeys |= A_BUTTON;
            }
        }
        return;
    }
    if (sTourState != TOUR_BATTLE || CtrTour_Backgrounds())
        return;
    // The fix check's backgrounds: no more moves.
    if (CtrTour_Check() && (sCheckBgs || CtrTour_CheckMove(sCheckMove) == MOVE_NONE))
    {
        // hns758: fadetest=2 - into the party menu (DOWN to POKeMON, A) from
        // the check's wait 600, tried again until it opens, and back out (B)
        // 120 frames later, B again until the battle is back.
        if (CtrTour_MenuFlashTest() && !sCheckBgs)
        {
            static u8 sMenuStep;
            static u16 sMenuTimer;
            u16 key = 0;
            bool8 inBattleCb = gMain.callback2 == BattleMainCB2;

            ++sMenuTimer;
            if (sMenuStep == 0 && sCheckIdle >= 600) { key = DPAD_DOWN; sMenuStep = 1; sMenuTimer = 0; }
            else if (sMenuStep == 1 && sMenuTimer >= 10) { key = A_BUTTON; sMenuStep = 2; sMenuTimer = 0; }
            else if (sMenuStep == 2 && !inBattleCb) { sMenuStep = 3; sMenuTimer = 0; CtrTour_Note("CHECK MENUOPEN", sCheckIdle, 0, 0); }
            else if (sMenuStep == 2 && sMenuTimer >= 60) sMenuStep = 0;
            else if (sMenuStep == 3 && sMenuTimer >= 120) { key = B_BUTTON; sMenuStep = 4; sMenuTimer = 0; }
            else if (sMenuStep == 4 && inBattleCb) { sMenuStep = 5; sCheckMenuBack = sCheckIdle ? sCheckIdle : 1; CtrTour_Note("CHECK MENUBACK", sCheckIdle, 0, 0); }
            else if (sMenuStep == 4 && sMenuTimer >= 60) { key = B_BUTTON; sMenuTimer = 0; }
            if (key)
            {
                CtrTour_Note("CHECK MENUKEY", key, sMenuStep, 0);
                gMain.newKeys |= key;
                gMain.heldKeys |= key;
                gMain.newAndRepeatedKeys |= key;
            }
        }
        // view=1: the keys go to the background viewer, not the battle.
        if (sCheckBgs && CtrTour_View())
        {
            sViewKeys |= gMain.newKeys;
            gMain.newKeys = gMain.heldKeys = gMain.newAndRepeatedKeys = 0;
        }
        // view=1 before the backgrounds: B moves the intro's text on (B
        // does nothing at the action menu).
        else if (CtrTour_View() && ++sTimer >= 30)
        {
            sTimer = 0;
            gMain.newKeys |= B_BUTTON;
            gMain.heldKeys |= B_BUTTON;
            gMain.newAndRepeatedKeys |= B_BUTTON;
        }
        return;
    }
    if (!CtrTour_FieldPress() && !gMain.inBattle)
        return;
    if (++sTimer >= (CtrTour_Sweep() ? 8 : 30))
    {
        sTimer = 0;
        gMain.newKeys |= A_BUTTON;
        gMain.heldKeys |= A_BUTTON;
        gMain.newAndRepeatedKeys |= A_BUTTON;
    }
#endif
}

#ifndef PLATFORM_3DS
bool8 MapTour_SceneMenu(void)
{
    return FALSE;
}
#endif
