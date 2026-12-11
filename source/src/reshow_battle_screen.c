#include "global.h"
#ifdef PLATFORM_3DS
#include "ctr_battle_layout.h"
#else
#define BATTLE_SIDE_SHIFT(side) 0
#endif
#include "reshow_battle_screen.h"
#if defined(PLATFORM_3DS)
bool8 CtrVideo_BattleSideArtOn(void);
bool8 CtrBattleBg_ShowCaughtArt(void);
#endif
#include "battle.h"
#include "palette.h"
#include "pokemon.h"
#include "main.h"
#include "scanline_effect.h"
#include "text.h"
#include "gpu_regs.h"
#include "bg.h"
#include "battle_controllers.h"
#include "link.h"
#include "sprite.h"
#include "constants/trainers.h"
#include "battle_interface.h"
#include "battle_anim.h"
#include "data.h"

// this file's functions
static void CB2_ReshowBattleScreenAfterMenu(void);
static void CB2_ReshowBlankBattleScreenAfterMenu(void);
static bool8 LoadBattlerSpriteGfx(enum BattlerId battler);
static void CreateHealthboxSprite(enum BattlerId battler);
static void ClearBattleBgCntBaseBlocks(void);
static void CreateCaughtMonSprite(void);

#ifdef PLATFORM_3DS
#include "3ds_log.h"
#include "dma3.h"
unsigned long long CtrPlatform_Ticks(void);
float CtrPlatform_TickMs(unsigned long long ticks);
unsigned CtrTour_ReshowMs(void);
static void ReshowAfterMenuStep(void);
static void ReshowBlankAfterMenuStep(void);

/*
 * Back from the bag or the party menu, the GBA rebuilds the battle screen a
 * state a frame (about 26 frames, the bottom screen dark meanwhile). Here the
 * same states run in order, as many as fit in about 6 ms, the rest the next
 * frame. Between two states only the VBlank interrupt would have run (the
 * battle's VBlank callback is set by the last state), so its two copies are
 * done after each state. Link and wireless battles keep a state a frame.
 */
#define CTR_RESHOW_BUDGET_MS 6.0f
static u16 sCtrReshowStates, sCtrReshowFrames;
static float sCtrReshowLongest;

static void CtrReshowRun(void (*step)(void), MainCallback self)
{
    bool8 single = (gBattleTypeFlags & (BATTLE_TYPE_LINK | BATTLE_TYPE_RECORDED_LINK)) || gWirelessCommType != 0;
    unsigned long long t0 = CtrPlatform_Ticks();
    float ms;

    if (gBattleScripting.reshowMainState == 0)
    {
        sCtrReshowStates = sCtrReshowFrames = 0;
        sCtrReshowLongest = 0.0f;
    }
    ++sCtrReshowFrames;
    for (;;)
    {
        step();
        ++sCtrReshowStates;
        if (gMain.callback2 != self || single
         || CtrPlatform_TickMs(CtrPlatform_Ticks() - t0) >= (CtrTour_ReshowMs() ? (float)CtrTour_ReshowMs() : CTR_RESHOW_BUDGET_MS))
            break;
        CopyBufferedValuesToGpuRegs();
        ProcessDma3Requests();
    }
    ms = CtrPlatform_TickMs(CtrPlatform_Ticks() - t0);
    if (ms > sCtrReshowLongest)
        sCtrReshowLongest = ms;
    if (gMain.callback2 != self && CtrLog_DebugMarker())
        CtrLog_Write(CTR_LOG_VIDEO, "battle reshown after a menu: %u states in %u frames, longest %.2f ms%s",
                     sCtrReshowStates, sCtrReshowFrames, sCtrReshowLongest, single ? " (link: a state a frame)" : "");
}

static void CB2_ReshowBattleScreenAfterMenu(void)
{
    CtrReshowRun(ReshowAfterMenuStep, CB2_ReshowBattleScreenAfterMenu);
}

static void CB2_ReshowBlankBattleScreenAfterMenu(void)
{
    CtrReshowRun(ReshowBlankAfterMenuStep, CB2_ReshowBlankBattleScreenAfterMenu);
}
#endif

#define CATCH_TUTORIAL_TRAINER_PIC_BACK (IS_FRLG ? TRAINER_PIC_BACK_OLD_MAN : TRAINER_PIC_BACK_WALLY)

void ReshowBattleScreenDummy(void)
{

}

void ReshowBattleScreenAfterMenu(void)
{
    gPaletteFade.bufferTransferDisabled = 1;
    SetHBlankCallback(NULL);
    SetVBlankCallback(NULL);
    SetGpuReg(REG_OFFSET_MOSAIC, 0);
    gBattleScripting.reshowMainState = 0;
    gBattleScripting.reshowHelperState = 0;
    SetMainCallback2(CB2_ReshowBattleScreenAfterMenu);
}

#ifdef PLATFORM_3DS
static void ReshowAfterMenuStep(void)
#else
static void CB2_ReshowBattleScreenAfterMenu(void)
#endif
{
    switch (gBattleScripting.reshowMainState)
    {
    case 0:
        ScanlineEffect_Clear();
        BattleInitBgsAndWindows();
        SetBgAttribute(1, BG_ATTR_CHARBASEINDEX, 0);
        SetBgAttribute(2, BG_ATTR_CHARBASEINDEX, 0);
        ShowBg(0);
        ShowBg(1);
        ShowBg(2);
        ShowBg(3);
        ResetPaletteFade();
        gBattle_BG0_X = 0;
        gBattle_BG0_Y = 0;
        gBattle_BG1_X = 0;
        gBattle_BG1_Y = 0;
        gBattle_BG2_X = 0;
        gBattle_BG2_Y = 0;
        gBattle_BG3_X = 0;
        gBattle_BG3_Y = 0;
        break;
    case 1:
        CpuFastFill(0, (void *)(VRAM), VRAM_SIZE);
        break;
    case 2:
        LoadBattleTextboxAndBackground();
        break;
    case 3:
        ResetSpriteData();
        break;
    case 4:
        FreeAllSpritePalettes();
        gReservedSpritePaletteCount = MAX_BATTLERS_COUNT;
        break;
    case 5:
        ClearSpritesHealthboxAnimData();
        break;
    case 6:
        if (BattleLoadAllHealthBoxesGfx(gBattleScripting.reshowHelperState))
        {
            LoadIndicatorSpritesGfx();
            gBattleScripting.reshowHelperState = 0;
        }
        else
        {
            gBattleScripting.reshowHelperState++;
            gBattleScripting.reshowMainState--;
        }
        break;
    case 7:
        if (!LoadBattlerSpriteGfx(0))
            gBattleScripting.reshowMainState--;
        break;
    case 8:
        if (!LoadBattlerSpriteGfx(1))
            gBattleScripting.reshowMainState--;
        break;
    case 9:
        if (!LoadBattlerSpriteGfx(2))
            gBattleScripting.reshowMainState--;
        break;
    case 10:
        if (!LoadBattlerSpriteGfx(3))
            gBattleScripting.reshowMainState--;
        break;
    case 11:
        CreateBattlerSprite(0);
        break;
    case 12:
        CreateBattlerSprite(1);
        break;
    case 13:
        CreateBattlerSprite(2);
        break;
    case 14:
        CreateBattlerSprite(3);
        break;
    case 15:
        CreateHealthboxSprite(0);
        break;
    case 16:
        CreateHealthboxSprite(1);
        break;
    case 17:
        CreateHealthboxSprite(2);
        break;
    case 18:
        CreateHealthboxSprite(3);
        break;
    case 19:
        {
            enum BattlerId opponentBattler;
            u16 species;

            LoadAndCreateEnemyShadowSprites();

            opponentBattler = GetBattlerAtPosition(B_POSITION_OPPONENT_LEFT);
            species = GetMonData(GetBattlerMon(opponentBattler), MON_DATA_SPECIES);
            SetBattlerShadowSpriteCallback(opponentBattler, species);

            if (IsDoubleBattle())
            {
                opponentBattler = GetBattlerAtPosition(B_POSITION_OPPONENT_RIGHT);
                species = GetMonData(GetBattlerMon(opponentBattler), MON_DATA_SPECIES);
                SetBattlerShadowSpriteCallback(opponentBattler, species);
            }

            ActionSelectionCreateCursorAt(gActionSelectionCursor[gBattlerInMenuId], 0);

            if (gWirelessCommType != 0 && gReceivedRemoteLinkPlayers)
            {
                LoadWirelessStatusIndicatorSpriteGfx();
                CreateWirelessStatusIndicatorSprite(0, 0);
            }
        }
        break;
    default:
        SetVBlankCallback(VBlankCB_Battle);
        ClearBattleBgCntBaseBlocks();
        BeginHardwarePaletteFade(0xFF, 0, 0x10, 0, 1);
        gPaletteFade.bufferTransferDisabled = 0;
        SetMainCallback2(BattleMainCB2);
        FillAroundBattleWindows();
        break;
    }

    gBattleScripting.reshowMainState++;
}

void ReshowBlankBattleScreenAfterMenu(void)
{
    gPaletteFade.bufferTransferDisabled = 1;
    SetHBlankCallback(NULL);
    SetVBlankCallback(NULL);
    SetGpuReg(REG_OFFSET_MOSAIC, 0);
    gBattleScripting.reshowMainState = 0;
    gBattleScripting.reshowHelperState = 0;
    SetMainCallback2(CB2_ReshowBlankBattleScreenAfterMenu);
}

#ifdef PLATFORM_3DS
static void ReshowBlankAfterMenuStep(void)
#else
static void CB2_ReshowBlankBattleScreenAfterMenu(void)
#endif
{
    switch (gBattleScripting.reshowMainState)
    {
    case 0:
        ScanlineEffect_Clear();
        BattleInitBgsAndWindows();
        SetBgAttribute(1, BG_ATTR_CHARBASEINDEX, 0);
        SetBgAttribute(2, BG_ATTR_CHARBASEINDEX, 0);
        ShowBg(0);
        ShowBg(1);
        ShowBg(2);
        ShowBg(3);
        ResetPaletteFade();
        gBattle_BG0_X = 0;
        gBattle_BG0_Y = 0;
        gBattle_BG1_X = 0;
        gBattle_BG1_Y = 0;
        gBattle_BG2_X = 0;
        gBattle_BG2_Y = 0;
        gBattle_BG3_X = 255;
        gBattle_BG3_Y = 0;
        break;
    case 1:
        CpuFastFill(0, (void *)(VRAM), VRAM_SIZE);
        break;
    case 2:
        LoadBattleTextboxAndBackground();
#if defined(PLATFORM_3DS) && IS_HNS
        // Back from the party menu to the caught Pokemon's screen: the
        // terrain's second screen again, as Cmd_displaydexinfo leaves it
        // (battle_script_commands.c) - its own painted art over the first
        // screen where the terrain has art, else the second screen at 256,
        // not the GBA's 255: one pixel off its cells, where the 3DS neither
        // mirrors the picture's edge into its side strips nor lines them up
        // (a strip of rock down the right of Kyogre's lake, 2026-11-17).
        if (CtrVideo_BattleSideArtOn())
        {
            CtrBattleBg_ShowCaughtArt();
            gBattle_BG3_X = 0;
        }
        else
        {
            gBattle_BG3_X = 256;
        }
#endif
        break;
    case 3:
        ResetSpriteData();
        break;
    case 4:
        FreeAllSpritePalettes();
        gReservedSpritePaletteCount = MAX_BATTLERS_COUNT;
        break;
    case 5:
        ClearSpritesHealthboxAnimData();
        break;
    case 6:
        if (!LoadBattlerSpriteGfx(0))
            gBattleScripting.reshowMainState--;
        break;
    case 7:
        if (!LoadBattlerSpriteGfx(1))
            gBattleScripting.reshowMainState--;
        break;
    case 8:
        if (!LoadBattlerSpriteGfx(2))
            gBattleScripting.reshowMainState--;
        break;
    case 9:
        if (!LoadBattlerSpriteGfx(3))
            gBattleScripting.reshowMainState--;
        break;
    case 10:
        if (gBattleScripting.monCaught)
            CreateCaughtMonSprite(); // displays the caught mon for the switch into party feature
        break;
    default:
        SetVBlankCallback(VBlankCB_Battle);
        ClearBattleBgCntBaseBlocks();
        BeginHardwarePaletteFade(0xFF, 0, 0x10, 0, 1);
        gPaletteFade.bufferTransferDisabled = 0;
        SetMainCallback2(BattleMainCB2);
        FillAroundBattleWindows();
        break;
    }

    gBattleScripting.reshowMainState++;
}

static void ClearBattleBgCntBaseBlocks(void)
{
    vBgCnt *regBgcnt1, *regBgcnt2;

    regBgcnt1 = (vBgCnt *)(&REG_BG1CNT);
    regBgcnt1->charBaseBlock = 0;

    regBgcnt2 = (vBgCnt *)(&REG_BG2CNT);
    regBgcnt2->charBaseBlock = 0;
}

static bool8 LoadBattlerSpriteGfx(enum BattlerId battler)
{
    if (battler < gBattlersCount)
    {
        enum BattlerPosition position = GetBattlerPosition(battler);
        if (!IsOnPlayerSide(battler))
        {
            if (IsGhostBattleWithoutScope())
                DecompressGhostFrontPic(battler);
            else if (!gBattleSpritesDataPtr->battlerData[battler].behindSubstitute)
                BattleLoadMonSpriteGfx(GetBattlerMon(battler), battler);
            else
                BattleLoadSubstituteOrMonSpriteGfx(battler, FALSE);
        }
        else if (gBattleTypeFlags & BATTLE_TYPE_SAFARI && position == B_POSITION_PLAYER_LEFT)
            DecompressTrainerBackPic((gSaveBlock2Ptr->playerGender == FEMALE) ? TRAINER_BACK_PIC_PLAYER_FEMALE : TRAINER_BACK_PIC_PLAYER_MALE, battler);
        else if (gBattleTypeFlags & BATTLE_TYPE_CATCH_TUTORIAL && position == B_POSITION_PLAYER_LEFT)
            DecompressTrainerBackPic(CATCH_TUTORIAL_TRAINER_PIC_BACK, battler);
        else if (!gBattleSpritesDataPtr->battlerData[battler].behindSubstitute)
            BattleLoadMonSpriteGfx(GetBattlerMon(battler), battler);
        else
            BattleLoadSubstituteOrMonSpriteGfx(battler, FALSE);

        gBattleScripting.reshowHelperState = 0;
    }
    return TRUE;
}

void CreateBattlerSprite(enum BattlerId battler)
{
    if (battler < gBattlersCount)
    {
        u8 posY;
        enum BattlerPosition position = GetBattlerPosition(battler);

        if (IsGhostBattleWithoutScope())
            posY = GetGhostSpriteDefault_Y(battler);
        else if (gBattleSpritesDataPtr->battlerData[battler].behindSubstitute)
            posY = GetSubstituteSpriteDefault_Y(battler);
        else
            posY = GetBattlerSpriteDefault_Y(battler);

        if (!IsOnPlayerSide(battler))
        {
            struct Pokemon *mon = GetBattlerMon(battler);
            if (GetMonData(mon, MON_DATA_HP) == 0)
                return;
            if (gBattleScripting.monCaught) // Don't create opponent sprite if it has been caught.
                return;
            u32 species = GetMonData(mon, MON_DATA_SPECIES);

            SetMultiuseSpriteTemplateToPokemon(species, position);
            gBattlerSpriteIds[battler] = CreateSprite(&gMultiuseSpriteTemplate, GetBattlerSpriteCoord(battler, BATTLER_COORD_X_2), posY, GetBattlerSpriteSubpriority(battler));
            gSprites[gBattlerSpriteIds[battler]].oam.paletteNum = battler;
            gSprites[gBattlerSpriteIds[battler]].callback = SpriteCallbackDummy;
            gSprites[gBattlerSpriteIds[battler]].data[0] = battler;
            gSprites[gBattlerSpriteIds[battler]].data[2] = species;

            StartSpriteAnim(&gSprites[gBattlerSpriteIds[battler]], 0);
        }
        else if (gBattleTypeFlags & BATTLE_TYPE_SAFARI && position == B_POSITION_PLAYER_LEFT)
        {
            enum TrainerPicID trainerPicId = (gSaveBlock2Ptr->playerGender == FEMALE) ? TRAINER_BACK_PIC_PLAYER_FEMALE : TRAINER_BACK_PIC_PLAYER_MALE;
            SetMultiuseSpriteTemplateToTrainerBack(trainerPicId, position);
            gBattlerSpriteIds[battler] = CreateSprite(&gMultiuseSpriteTemplate, 0x50,
                                                (8 - gTrainerBacksprites[trainerPicId].coordinates.size) * 4 + 80 + BATTLE_SIDE_SHIFT(B_SIDE_PLAYER),
                                                 GetBattlerSpriteSubpriority(0));
            gSprites[gBattlerSpriteIds[battler]].oam.paletteNum = IndexOfSpritePaletteTag(gTrainerBacksprites[trainerPicId].palette.tag);
            gSprites[gBattlerSpriteIds[battler]].callback = SpriteCallbackDummy;
            gSprites[gBattlerSpriteIds[battler]].data[0] = battler;
        }
        else if (gBattleTypeFlags & BATTLE_TYPE_CATCH_TUTORIAL && position == B_POSITION_PLAYER_LEFT)
        {
            SetMultiuseSpriteTemplateToTrainerBack(CATCH_TUTORIAL_TRAINER_PIC_BACK, position);
            gBattlerSpriteIds[battler] = CreateSprite(&gMultiuseSpriteTemplate, 0x50,
                                                (8 - gTrainerBacksprites[CATCH_TUTORIAL_TRAINER_PIC_BACK].coordinates.size) * 4 + 80 + BATTLE_SIDE_SHIFT(B_SIDE_PLAYER),
                                                 GetBattlerSpriteSubpriority(0));
            gSprites[gBattlerSpriteIds[battler]].oam.paletteNum = IndexOfSpritePaletteTag(gTrainerBacksprites[CATCH_TUTORIAL_TRAINER_PIC_BACK].palette.tag);
            gSprites[gBattlerSpriteIds[battler]].callback = SpriteCallbackDummy;
            gSprites[gBattlerSpriteIds[battler]].data[0] = battler;
        }
        else
        {
            struct Pokemon *mon = GetBattlerMon(battler);
            if (!IsValidForBattle(mon))
                return;
            u32 species = GetMonData(mon, MON_DATA_SPECIES);

            SetMultiuseSpriteTemplateToPokemon(species, position);
            gBattlerSpriteIds[battler] = CreateSprite(&gMultiuseSpriteTemplate, GetBattlerSpriteCoord(battler, BATTLER_COORD_X_2), posY, GetBattlerSpriteSubpriority(battler));
            gSprites[gBattlerSpriteIds[battler]].oam.paletteNum = battler;
            gSprites[gBattlerSpriteIds[battler]].callback = SpriteCallbackDummy;
            gSprites[gBattlerSpriteIds[battler]].data[0] = battler;
            gSprites[gBattlerSpriteIds[battler]].data[2] = species;

            StartSpriteAnim(&gSprites[gBattlerSpriteIds[battler]], 0);
        }

        gSprites[gBattlerSpriteIds[battler]].invisible = gBattleSpritesDataPtr->battlerData[battler].invisible;
    }
}

static void CreateHealthboxSprite(enum BattlerId battler)
{
    if (battler < gBattlersCount)
    {
        u8 healthboxSpriteId;

        enum BattlerPosition position = GetBattlerPosition(battler);
        if (gBattleTypeFlags & BATTLE_TYPE_SAFARI && position == B_POSITION_PLAYER_LEFT)
            healthboxSpriteId = CreateSafariPlayerHealthboxSprites();
        else if (gBattleTypeFlags & BATTLE_TYPE_CATCH_TUTORIAL && position == B_POSITION_PLAYER_LEFT)
            return;
        else
            healthboxSpriteId = CreateBattlerHealthboxSprites(battler);

        gHealthboxSpriteIds[battler] = healthboxSpriteId;
        InitBattlerHealthboxCoords(battler);
        SetHealthboxSpriteVisible(healthboxSpriteId);

        if (!IsOnPlayerSide(battler))
            UpdateHealthboxAttribute(gHealthboxSpriteIds[battler], GetBattlerMon(battler), HEALTHBOX_ALL);
        else if (gBattleTypeFlags & BATTLE_TYPE_SAFARI)
            UpdateHealthboxAttribute(gHealthboxSpriteIds[battler], GetBattlerMon(battler), HEALTHBOX_SAFARI_ALL_TEXT);
        else
            UpdateHealthboxAttribute(gHealthboxSpriteIds[battler], GetBattlerMon(battler), HEALTHBOX_ALL);

        if (GetBattlerPosition(battler) == B_POSITION_OPPONENT_RIGHT || GetBattlerPosition(battler) == B_POSITION_PLAYER_RIGHT)
            DummyBattleInterfaceFunc(gHealthboxSpriteIds[battler], TRUE);
        else
            DummyBattleInterfaceFunc(gHealthboxSpriteIds[battler], FALSE);

        if (!IsOnPlayerSide(battler))
        {
            if (GetMonData(GetBattlerMon(battler), MON_DATA_HP) == 0)
                SetHealthboxSpriteInvisible(healthboxSpriteId);
        }
        else if (!(gBattleTypeFlags & BATTLE_TYPE_SAFARI))
        {
            if (!IsValidForBattle(GetBattlerMon(battler)))
                SetHealthboxSpriteInvisible(healthboxSpriteId);
        }
    }
}

static void CreateCaughtMonSprite(void)
{
    SetMultiuseSpriteTemplateToPokemon(GetMonData(GetBattlerMon(gBattlerTarget), MON_DATA_SPECIES), GetBattlerPosition(gBattlerTarget));
#if defined(PLATFORM_3DS)
    // Where the GBA has it, the middle of its screen, on the 3DS's screen:
    // half way down its 240 lines. The 3DS has the battle at 7/5 with GBA
    // line 112 at screen line 192, so screen line 120 is GBA line 61. The
    // GBA's own middle, line 80, stood the Pokemon low, on the text box.
    gBattlerSpriteIds[gBattlerTarget] = CreateSprite(&gMultiuseSpriteTemplate, 120, 61, GetBattlerSpriteSubpriority(gBattlerTarget));
#else
    gBattlerSpriteIds[gBattlerTarget] = CreateSprite(&gMultiuseSpriteTemplate, DISPLAY_WIDTH / 2, DISPLAY_HEIGHT / 2, GetBattlerSpriteSubpriority(gBattlerTarget));
#endif
    gSprites[gBattlerSpriteIds[gBattlerTarget]].oam.paletteNum = gBattlerTarget;
    gSprites[gBattlerSpriteIds[gBattlerTarget]].callback = SpriteCallbackDummy;
    gSprites[gBattlerSpriteIds[gBattlerTarget]].data[0] = gBattlerTarget;
    gSprites[gBattlerSpriteIds[gBattlerTarget]].data[2] = GetMonData(GetBattlerMon(gBattlerTarget), MON_DATA_SPECIES);

    StartSpriteAnim(&gSprites[gBattlerSpriteIds[gBattlerTarget]], 0);

    gSprites[gBattlerSpriteIds[gBattlerTarget]].invisible = FALSE;
}
