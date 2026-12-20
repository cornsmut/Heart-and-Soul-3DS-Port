/*
 * The optional settings of the ENHANCEMENTS and CHEATS pages of OPTIONS
 * (3ds_extras.h). Each feature adds its line to gCtrExtras and, for the game
 * code that reads it, a function below.
 */
#include <string.h>
#include "global.h"
#include "3ds_locale.h"
#include "3ds_extras.h"
#include "3ds_log.h"
#include "ctr_battle_view.h"
#include "3ds_platform.h"
#include "3ds_daynight.h"
#include "event_data.h"
#include "pokedex.h"
#include "pokemon.h"
#include "constants/pokedex.h"
#include "sound.h"
#include "overworld.h"
#include "main.h"
#include "constants/flags.h"
#include "characters.h"
#include "item.h"
#ifdef PORT_EXPANSION
#define GetPocketByItemId GetItemPocket
#endif
#include "constants/item.h"
#include "constants/items.h"
#include "constants/moves.h"
#include "constants/songs.h"

const char *const gCtrExtrasOffOn[2] = {CTR_TEXT("OFF", "NO", "NON", "NO"), CTR_TEXT("ON", "SÍ", "OUI", "SÌ")};

#ifdef PORT_EXPANSION
static const char *const sNativeSplit[] = {"ON (NATIVE)"};
#endif

static const char *const sDayNight[] = {CTR_TEXT("OFF", "NO", "NON", "NO"), "AUTO"};
static const char *const sClockSpeeds[] = {"1X", "6X", "12X", "24X", "60X", "120X"};
/* FORCE WEATHER (hns730, debug.txt only): AUTO, then the sky kinds
 * (dynamic_weather_climate.h's SKY_* order). */
static const char *const sForceWeather[] = {"AUTO", "CLEAR", "CLOUDS", "OVERCAST", "FOG", "RAIN", "DOWNPOUR", "THUNDER", "SNOW"};
static const char *const sTimedEncounters[] = {CTR_TEXT("ORIGINAL", "ORIGINAL", "ORIGINAL", "ORIGINALE"),
                                               CTR_TEXT("TIMED", "POR HORARIO", "PAR HORAIRE", "PER ORARIO")};

static const char *const sEncounterRate[] = {CTR_TEXT("NORMAL", "NORMAL", "NORMAL", "NORMALE"), CTR_TEXT("OFF", "NO", "NON", "NO"), "1/4", "1/2", "2X"};
static const char *const sShinyOdds[] = {"1/8192", "1/4096", "1/1024", "1/256", "1/64", CTR_TEXT("ALWAYS", "SIEMPRE", "TOUJOURS", "SEMPRE")};
/* The voxel world per eye with the 3D slider (3ds_video.c): AUTO is on a
 * New 3DS only (the second pass costs an Old 3DS the frame), and how deep
 * the slider's full travel goes, in percent of the renderer's depth. Read
 * only with the voxel overworld on: a build without it has no cells for
 * them, and with it off they are greyed (CtrExtras_NeedsVoxel). */
#if CTR_VOXEL_ENABLED
static const char *const sVoxelStereo[] = {CTR_TEXT("AUTO", "AUTO", "AUTO", "AUTO"), CTR_TEXT("ON", "SÍ", "OUI", "SÌ"), CTR_TEXT("OFF", "NO", "NON", "NO")};
static const char *const sVoxelDepths[] = {"25%", "50%", "75%", "100%", "125%", "150%", "200%"};
#endif
/*
 * Pokedex (CHEATS): the Hoenn Pokedex complete, the National Pokedex
 * unlocked, or complete (and unlocked): every Pokemon seen and caught. OPTIONS
 * is only open in the field; the player saves to keep it.
 */
static void SetDexSeenCaught(u16 national)
{
    GetSetPokedexFlag(national, FLAG_SET_SEEN);
    GetSetPokedexFlag(national, FLAG_SET_CAUGHT);
}

static void CompleteHoennDex(void)
{
    for (u16 hoenn = 1; hoenn <= HOENN_DEX_COUNT; hoenn++)
        SetDexSeenCaught(HoennToNationalOrder(hoenn));
    PlaySE(SE_SUCCESS);
}

static void UnlockNationalDex(void)
{
    EnableNationalPokedex();
    PlaySE(SE_SUCCESS);
}

static void CompleteNationalDex(void)
{
    EnableNationalPokedex();
    for (u16 national = 1; national <= NATIONAL_DEX_COUNT; national++)
        SetDexSeenCaught(national);
    PlaySE(SE_SUCCESS);
}

static const char *const sDexDone[] = {CTR_TEXT("TAP TO SET", "TOCA PARA ACTIVAR", "ACTIVER", "ATTIVA")};
/*
 * Give items (CHEATS): a pocket, an item of it, a count, and GIVE puts them in
 * the bag (OPTIONS is only open in the field). The item steps through the
 * pocket's items in the game's order, skipping unused ids.
 */
static const char *const sGivePockets[] = {CTR_TEXT("ITEMS", "OBJETOS", "OBJETS", "OGGETTI"), CTR_TEXT("POKE BALLS", "POKé BALLS", "POKÉ BALLS", "POKé BALL"), CTR_TEXT("TMS & HMS", "MT Y MO", "CT ET CS", "MT E MN"), CTR_TEXT("BERRIES", "BAYAS", "BAIES", "BACCHE"), CTR_TEXT("KEY ITEMS", "OBJ. CLAVE", "OBJ. RARES", "STRUM. BASE")};
static const char *const sGiveCounts[] = {"1", "5", "10", "50", "99"};
static const char *const sBattleViews[] = {"HD", "GBA"};
/* hns883: VIVID COLORS (3ds_video_decode.c), offered only in an emulator.
 * hns886: OFF/LOW/MEDIUM/HIGH = soft ceiling 1.15/1.35/1.50. */
static const char *const sVividLevels[] = {CTR_TEXT("OFF", "NO", "NON", "NO"), CTR_TEXT("LOW", "BAJO", "BAS", "BASSO"),
                                           CTR_TEXT("MEDIUM", "MEDIO", "MOYEN", "MEDIO"),
                                           CTR_TEXT("HIGH", "ALTO", "HAUT", "ALTO")};
bool CtrBottom_EmuGpu(void);
void CtrVideo_VividChanged(void);

static void VividChanged(void)
{
    CtrVideo_VividChanged();
}
static const char *const sBottomTints[] = {"AUTO", CTR_TEXT("OFF", "NO", "NON", "NO"),
                                           CTR_TEXT("MORNING", "MAÑANA", "MATIN", "MATTINA"),
                                           CTR_TEXT("NIGHT", "NOCHE", "NUIT", "NOTTE")};
static const u8 sGiveCountValues[] = {1, 5, 10, 50, 99};

static bool8 GiveItemUsable(u16 item, u8 pocket)
{
    u8 name[ITEM_NAME_LENGTH + 1];

    if (item == ITEM_NONE || item >= ITEMS_COUNT || GetPocketByItemId(item) != pocket)
        return FALSE;
    CopyItemName(item, name);
    return name[0] != CHAR_QUESTION_MARK && name[0] != EOS;
}

static u8 GivePocket(void)
{
    int pocket = CtrSettings_GetInt("give_pocket", 0);

    return POCKET_ITEMS + (pocket >= 0 && pocket < (int)ARRAY_COUNT(sGivePockets) ? pocket : 0);
}

/* The chosen item, or the pocket's first when that is not one of it. */
static u16 GiveItem(void)
{
    u16 item = CtrSettings_GetInt("give_item", ITEM_NONE);
    u8 pocket = GivePocket();

    if (GiveItemUsable(item, pocket))
        return item;
    for (item = 1; item < ITEMS_COUNT; item++)
        if (GiveItemUsable(item, pocket))
            return item;
    return ITEM_NONE;
}

static void GiveItemStep(int direction)
{
    u16 item = GiveItem();
    u8 pocket = GivePocket();

    if (item == ITEM_NONE)
        return;
    for (u16 tries = 0; tries < ITEMS_COUNT; tries++)
    {
        item = direction < 0 ? (item <= 1 ? ITEMS_COUNT - 1 : item - 1) : (item + 1 >= ITEMS_COUNT ? 1 : item + 1);
        if (GiveItemUsable(item, pocket))
            break;
    }
    CtrSettings_SetInt("give_item", item);
}

static const u8 *GiveItemText(void)
{
    static u8 name[ITEM_NAME_LENGTH + 1];
    u16 item = GiveItem();

    if (item == ITEM_NONE)
        name[0] = EOS;
    else
        CopyItemName(item, name);
    return name;
}

static void GiveItemsNow(void)
{
    u16 item = GiveItem();
    int count = CtrSettings_GetInt("give_count", 0);
    u16 quantity = sGiveCountValues[count >= 0 && count < (int)ARRAY_COUNT(sGiveCountValues) ? count : 0];

    /* Key items come one at a time. */
    if (GetPocketByItemId(item) == POCKET_KEY_ITEMS)
        quantity = 1;
    if (item != ITEM_NONE && CheckBagHasSpace(item, quantity) && AddBagItem(item, quantity))
        PlaySE(SE_SUCCESS);
    else
        PlaySE(SE_FAILURE);
}

static const char *const sGiveText[] = {CTR_TEXT("TAP TO GIVE", "TOCA PARA DAR", "DONNER", "DAI")};
static const char *const sGiveOpenText[] = {CTR_TEXT("TAP TO OPEN", "TOCA PARA ABRIR", "OUVRIR", "APRI")};
static const char *const sGiveBackText[] = {CTR_TEXT("BACK TO CHEATS", "VOLVER A TRUCOS", "RETOUR", "INDIETRO")};

/* The cells have a screen of their own, opened from the first. */
static void GiveOpen(void)
{
    CtrExtras_ShowScreen(CTR_EXTRAS_CHEATS, 1);
}

static void GiveBack(void)
{
    CtrExtras_ShowScreen(CTR_EXTRAS_CHEATS, 0);
}

/*
 * Fast-forward's SPEED (1x, 1.5x, 2x, 3x, 4x; settings.txt speed=; set here only, ZR/ZL being the battle's):
 * with the tabs, a cell of ENHANCEMENTS rather than a seventh row of
 * SETTINGS.
 */
static void SpeedStep(int direction)
{
    CtrSettings_StepSpeed(direction, true);
}

static const u8 *SpeedText(void)
{
    static u8 text[6];
    int halves = CtrSettings_SpeedHalves();
    u8 *end = text;

    *end++ = CHAR_0 + halves / 2;
    if (halves & 1)
    {
        *end++ = CHAR_PERIOD;
        *end++ = CHAR_5;
    }
    *end++ = CHAR_x;
    *end = EOS;
    return text;
}

#ifdef POKEMON_HNS
/*
 * GB SOUNDS: Heart & Soul's Game Boy-style soundtrack (the GB Player item's
 * flag, FLAG_SYS_GBS_ENABLED), from the menu too (the user, 2026-12-01: "make
 * it default to use normal soundtrack and make an option to play Gameboy
 * style in the menu"). The value is the save's flag, as the item sets it; a
 * new game and an imported GBA save start with it off. The field's music
 * starts again in the chosen style, as the item does (item_use.c).
 */
static void GbSoundsStep(int direction)
{
    (void)direction;
    if (FlagGet(FLAG_SYS_GBS_ENABLED))
    {
        FlagClear(FLAG_SYS_GBS_ENABLED);
        RestorePSGMasterVolume();   /* GBS leaves NR50 turned down */
    }
    else
    {
        FlagSet(FLAG_SYS_GBS_ENABLED);
    }
    CtrLog_Write(CTR_LOG_GAME, "GB SOUNDS %s", FlagGet(FLAG_SYS_GBS_ENABLED) ? "on" : "off");
    if (gMain.callback2 == CB2_Overworld)
    {
        PlayNewMapMusic(MUS_DUMMY);
        Overworld_PlaySpecialMapMusic();
    }
}

static const u8 *GbSoundsText(void)
{
    static u8 text[8];
    const char *ascii = gCtrExtrasOffOn[FlagGet(FLAG_SYS_GBS_ENABLED) ? 1 : 0];
    u8 *end = text;

    for (; *ascii != '\0' && end < text + sizeof(text) - 1; ++ascii)
        *end++ = (*ascii >= 'A' && *ascii <= 'Z') ? CHAR_A + (*ascii - 'A') : CHAR_SPACE;
    *end = EOS;
    return text;
}

static const char *const sGameOptionsText[] = {CTR_TEXT("TAP TO OPEN", "TOCA PARA ABRIR", "OUVRIR", "APRI")};
#endif

const CtrExtra gCtrExtras[] =
{
    /* Features add their lines here. */
#ifdef POKEMON_HNS
    /* Heart & Soul's own options menu, whose BATTLE OPTIONS and SOUND pages
     * (fast intro, battle UI, terrain, run prompt, music...) the grid of
     * SETTINGS does not have. hns797 (Cornsmut): with GB SOUNDS on SETTINGS'
     * first screen, after the fixed grid (3ds_bottom_ui.c, ExtraAtSub). */
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_OPTIONS, 0), CTR_TEXT("GAME OPTIONS", "OPCIONES JUEGO", "OPTIONS JEU", "OPZIONI GIOCO"), "hns_options", 0, 0, sGameOptionsText, CtrExtras_OpenGameOptions, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_OPTIONS, 0), CTR_TEXT("GB SOUNDS", "SONIDO GB", "SONS GB", "SUONI GB"), "gb_sounds", 0, 0, NULL, NULL, GbSoundsStep, GbSoundsText},
#endif
#if CTR_VOXEL_ENABLED
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_OPTIONS, 1), CTR_TEXT("3D WORLD", "MUNDO 3D", "MONDE 3D", "MONDO 3D"), "voxel_stereo", 3, 0, sVoxelStereo, NULL, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_OPTIONS, 1), CTR_TEXT("3D DEPTH", "PROFUNDIDAD 3D", "PROFONDEUR 3D", "PROFOND. 3D"), "voxel_depth", 7, 3, sVoxelDepths, NULL, NULL, NULL},
#endif
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("SPEED", "VELOC. JUEGO", "VITESSE", "VELOCITÀ"), "speed", 0, 0, NULL, NULL, SpeedStep, SpeedText},
    /* The game and the music keep real time on a slow frame; the sound
     * engine mixes on the DSP's clock (3ds_platform.c, 3ds_audio.c). */
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("REAL-TIME PACING", "RITMO REAL", "RYTHME RÉEL", "RITMO REALE"), "audio_clock", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("EXP FOR CATCHING", "EXP AL CAPTURAR", "EXP. CAPTURE", "ESP. CATTURA"), "exp_catch", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("PARTY EXP SHARE", "EXP TODO EQUIPO", "MULTI EXP.", "CONDIV. ESP."), "exp_share", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("TRADE EVO LV. 40", "EVOL. INTERC. N40", "ÉVOL. NIV. 40", "SCAMBIO LIV. 40"), "trade_evo", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("HMS WITHOUT MOVE", "MO SIN APRENDER", "CS SANS CAP.", "MN SENZA MOSSA"), "field_hms", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    /* VISIBLE WILD (Emerald 3DS's wandering wild Pokémon) is off in HnS and
     * not offered (wild_encounter.c, VisibleSetting). */
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("IVS AND EVS", "IV Y EV", "IV ET EV", "IV ED EV"), "ivs_evs", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("REPEL PROMPT", "AVISO REPELENTE", "RAPPEL REPOUSSE", "AVVISO REPELL."), "repel_prompt", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("INFINITE TMS", "MT INFINITAS", "CT INFINIES", "MT INFINITE"), "infinite_tms", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("RUN INDOORS", "CORRER DENTRO", "COURSE INTÉR.", "CORRI DENTRO"), "run_indoors", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    /* Moves physical or special by their own category, as from Gen IV on
     * (pokemon.c, MoveSplitEnabled). */
#ifdef PORT_EXPANSION
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("PHYS/SPEC SPLIT", "FÍSICO / ESPECIAL", "PHYS./SPÉC.", "FIS./SPEC."), "move_split", 1, 0, sNativeSplit, NULL, NULL, NULL},
#else
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("PHYS/SPEC SPLIT", "FÍSICO / ESPECIAL", "PHYS./SPÉC.", "FIS./SPEC."), "move_split", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
#endif
    /* The bottom screen's light (3ds_bottom_ui.c): the hour's, as the field
     * outdoors, none, or morning's (evening's is the same) or night's all
     * the time in the field. */
    {CTR_EXTRAS_ENHANCEMENTS, CTR_TEXT("BOTTOM TINT", "TINTE INFERIOR", "TEINTE BAS", "TINTA SOTTO"), "bottom_tint", 4, 0, sBottomTints, NULL, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("WILD ENCOUNTERS", "ENC. SALVAJES", "RENCONTRES", "INCONTRI"), "encounter_rate", 5, 0, sEncounterRate, NULL, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("SHINY ODDS", "PROB. VARIOCOLOR", "CHROMATIQUES", "PROB. SHINY"), "shiny_odds", 6, 0, sShinyOdds, NULL, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("ALWAYS CATCH", "CAPTURA SEGURA", "CAPTURE SÛRE", "CATTURA SICURA"), "always_catch", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("INSTANT VICTORY", "VICTORIA INSTANT.", "VICTOIRE IMM.", "VITT. IMM."), "instant_victory", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("FAST EGGS", "HUEVOS RÁPIDOS", "OEUFS RAPIDES", "UOVA VELOCI"), "fast_eggs", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("INFINITE MONEY", "DINERO INFINITO", "ARGENT INFINI", "SOLDI INFINITI"), "infinite_money", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("HOENN DEX FULL", "DEX HOENN LLENA", "DEX HOENN PLEIN", "DEX HOENN PIENO"), "dex_hoenn", 0, 0, sDexDone, CompleteHoennDex, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("NATIONAL DEX ON", "DEX NACIONAL ACT.", "DEX NAT. ACTIF", "DEX NAZ. ATTIVO"), "dex_national_on", 0, 0, sDexDone, UnlockNationalDex, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("NATIONAL DEX FULL", "DEX NACIONAL LLENA", "DEX NAT. PLEIN", "DEX NAZ. PIENO"), "dex_national", 0, 0, sDexDone, CompleteNationalDex, NULL, NULL},
    {CTR_EXTRAS_CHEATS, CTR_TEXT("GIVE ITEMS", "DAR OBJETOS", "DONNER OBJETS", "DAI OGGETTI"), "give_open", 0, 0, sGiveOpenText, GiveOpen, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_CHEATS, 1), CTR_TEXT("GIVE ITEMS", "DAR OBJETOS", "DONNER OBJETS", "DAI OGGETTI"), "give_back", 0, 0, sGiveBackText, GiveBack, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_CHEATS, 1), CTR_TEXT("POCKET", "BOLSILLO", "POCHE", "TASCA"), "give_pocket", 5, 0, sGivePockets, NULL, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_CHEATS, 1), CTR_TEXT("ITEM", "OBJETO", "OBJET", "OGGETTO"), "give_item", 0, 0, NULL, NULL, GiveItemStep, GiveItemText},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_CHEATS, 1), CTR_TEXT("HOW MANY", "CANTIDAD", "QUANTITÉ", "QUANTI"), "give_count", 5, 0, sGiveCounts, NULL, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_CHEATS, 1), CTR_TEXT("GIVE", "DAR", "DONNER", "DAI"), "give_now", 0, 0, sGiveText, GiveItemsNow, NULL, NULL},
    /* The clock (3ds_daynight.c): outdoor light by the hour, its speed, the
     * wild Pokémon of the hour (3ds_encounters.c) and the bottom screen's
     * clock. ENHANCEMENTS is full, twelve cells a screen: its second. */
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("DAY / NIGHT", "DÍA / NOCHE", "JOUR / NUIT", "GIORNO / NOTTE"), "day_night", 2, 0, sDayNight, NULL, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("CLOCK SPEED", "VELOC. RELOJ", "VITESSE HORLOGE", "VELOC. OROLOGIO"), "clock_speed", CTR_DAYNIGHT_SPEED_COUNT, 0, sClockSpeeds, NULL, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("WILD POKEMON", "POKéMON SALV.", "POKÉMON SAUV.", "POKéMON SELV."), "timed_encounters", 2, 0, sTimedEncounters, NULL, NULL, NULL},
    /* The sky changing with the hours and seasons (src/dynamic_weather.c).
     * New 3DS only since hns808 (CtrExtras_Shown): off on an Old 3DS. */
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("DYNAMIC WEATHER", "CLIMA DINÁMICO", "MÉTÉO DYNAM.", "METEO DINAMICO"), "dynamic_weather", 2, 1, gCtrExtrasOffOn, NULL, NULL, NULL},
    /* hns730 (the user 12-03 12:37): a test switch for the weather; every
     * outdoor zone takes the kind chosen at any hour (src/dynamic_weather.c
     * SkyAt). Not offered since hns808 (CtrExtras_Shown): always AUTO. */
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("FORCE WEATHER", "FORZAR CLIMA", "FORCER MÉTÉO", "FORZA METEO"), "force_weather", 9, 0, sForceWeather, NULL, NULL, NULL},
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("SHOW CLOCK", "VER RELOJ", "VOIR HORLOGE", "MOSTRA OROLOGIO"), "show_clock", 2, 0, gCtrExtrasOffOn, NULL, NULL, NULL},
    /* The lead Pokémon walking behind the player, on HGSS's sprites from the
     * data pack (src/follower_mon.c). */
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("FOLLOWER", "ACOMPAÑANTE", "COMPAGNON", "COMPAGNO"), "follower", 2, 1, gCtrExtrasOffOn, NULL, NULL, NULL},
    /* hns883 (Cornsmut, 12-16): stronger colours for OLED screens (the
     * Retroid Pocket Duo); shown only in an emulator (CtrExtras_Shown). */
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("VIVID COLORS", "COLORES VIVOS", "COULEURS VIVES", "COLORI VIVACI"), "vivid_colors", 4, 0, sVividLevels, VividChanged, NULL, NULL},
#ifdef CTR_BATTLE_FILL
    /* The battle on the top screen (3ds_video.c): HD info boxes and text box
     * over the magnified scene, or the GBA's own picture magnified. */
    {CTR_EXTRAS_SCREEN(CTR_EXTRAS_ENHANCEMENTS, 1), CTR_TEXT("BATTLE VIEW", "VISTA COMBATE", "VUE COMBAT", "VISTA LOTTA"), "battle_view", 2, 0, sBattleViews, NULL, NULL, NULL},
#endif
    {0},
};

/* The last line only keeps the array from being empty. */
const unsigned gCtrExtraCount = ARRAY_COUNT(gCtrExtras) - 1;

/*
 * DYNAMIC WEATHER on an Old 3DS is off until the player turns it on, and is
 * kept under its own name there (hns617). It was shut off on an Old 3DS in
 * hns588, when a battle in 3D cost 13 ms of drawing; those battles are down to
 * a New 3DS's share of missed frames since hns603, and fog at night in the
 * field ran without drops then already. Its own name, so that an Old 3DS
 * whose settings still say "on" from before hns588 does not start with it.
 */
static bool OldWeather(const CtrExtra *extra)
{
    return strcmp(extra->key, "dynamic_weather") == 0 && !CtrPlatform_IsNew3DS();
}

/*
 * hns808 (the user, 12-10): FORCE WEATHER is no longer offered on any console
 * (it was the hns730 test switch, shown with debug.txt): hidden and AUTO.
 * DYNAMIC WEATHER is not offered on an Old 3DS: hidden there and off.
 */
bool CtrExtras_Shown(const CtrExtra *extra)
{
    /* hns883: VIVID COLORS only in an emulator (Citra's IS_CITRA, asked once). */
    if (strcmp(extra->key, "vivid_colors") == 0)
        return CtrBottom_EmuGpu();
    return strcmp(extra->key, "force_weather") != 0 && !OldWeather(extra);
}

int CtrExtras_Value(const CtrExtra *extra)
{
    bool old = OldWeather(extra);
    int fallback = old ? 0 : extra->fallback;

    if (!CtrExtras_Shown(extra))
        return old ? 0 : extra->fallback;
    int value = CtrSettings_GetInt(old ? "dynamic_weather_old" : extra->key, fallback);

    return value >= 0 && value < extra->count ? value : fallback;
}

/* One step either way, wrapping round like the game's options; an action
 * runs instead. */
void CtrExtras_Step(const CtrExtra *extra, int direction)
{
    if (extra->count == 0)
    {
        if (extra->act)
            extra->act();
        return;
    }
    CtrSettings_SetInt(OldWeather(extra) ? "dynamic_weather_old" : extra->key,
                       (CtrExtras_Value(extra) + (direction < 0 ? extra->count - 1 : 1)) % extra->count);
    if (extra->act)
        extra->act();
}

/*
 * A new game starts with the ENHANCEMENTS and CHEATS at their defaults: they
 * are kept in settings.txt, not the save, so what one game turned off (wild
 * encounters, say) stayed off for the next. How the console plays - SPEED,
 * REAL-TIME PACING, BOTTOM TINT - is left as it is, and the GIVE ITEM
 * picker, which is no more than where its cursor was.
 */
void CtrExtras_ResetForNewGame(void)
{
    static const char *const sKeep[] = {"speed", "audio_clock", "bottom_tint", "give_pocket", "give_count", "vivid_colors"};

    for (unsigned i = 0; i < gCtrExtraCount; ++i)
    {
        const CtrExtra *extra = &gCtrExtras[i];
        unsigned tab = CTR_EXTRAS_TAB(extra->page);
        bool keep = false;

        if ((tab != CTR_EXTRAS_ENHANCEMENTS && tab != CTR_EXTRAS_CHEATS) || extra->count == 0)
            continue;
        for (unsigned k = 0; k < sizeof(sKeep) / sizeof(sKeep[0]); ++k)
            keep |= strcmp(extra->key, sKeep[k]) == 0;
        if (keep || CtrExtras_Value(extra) == extra->fallback)
            continue;
        CtrLog_Write(CTR_LOG_GAME, "new game: %s back to %d (was %d)", extra->key, extra->fallback, CtrExtras_Value(extra));
        CtrSettings_SetInt(extra->key, extra->fallback);
    }
}

int CtrExtras_Get(const char *key)
{
    for (unsigned i = 0; i < gCtrExtraCount; ++i)
        if (strcmp(gCtrExtras[i].key, key) == 0)
            return CtrExtras_Value(&gCtrExtras[i]);
    return 0;
}

bool CtrExtras_NeedsVoxel(const CtrExtra *extra)
{
#if CTR_VOXEL_ENABLED
    return extra->values == sVoxelStereo || extra->values == sVoxelDepths;
#else
    (void)extra;
    return false;
#endif
}

bool CtrExtras_PageUsed(unsigned page)
{
    for (unsigned i = 0; i < gCtrExtraCount; ++i)
        if (CTR_EXTRAS_TAB(gCtrExtras[i].page) == page)
            return true;
    return false;
}

/* Badge and map checks stay with the game's callers. */
bool CtrExtras_FieldHm(uint16_t move)
{
    return CtrExtras_Get("field_hms") && (move == MOVE_CUT || move == MOVE_FLY
        || move == MOVE_SURF || move == MOVE_STRENGTH || move == MOVE_FLASH
        || move == MOVE_ROCK_SMASH || move == MOVE_WATERFALL || move == MOVE_DIVE);
}
