#include "global.h"
#include "wild_encounter.h"
#include "pokemon.h"
#include "metatile_behavior.h"
#include "fieldmap.h"
#include "fishing.h"
#include "follower_npc.h"
#include "random.h"
#include "field_player_avatar.h"
#include "link.h"
#include "metatile_behavior.h"
#include "event_data.h"
#include "safari_zone.h"
#include "overworld.h"
#include "ow_synchronize.h"
#include "pokeblock.h"
#include "battle_setup.h"
#include "roamer.h"
#include "tv.h"
#include "wild_encounter.h"
#include "randomizer.h"
#include "battle_debug.h"
#include "script.h"
#include "battle_pike.h"
#include "battle_pyramid.h"
#include "constants/abilities.h"
#include "constants/game_stat.h"
#include "constants/item.h"
#include "constants/items.h"
#include "constants/layouts.h"
#include "constants/songs.h"
#include "constants/weather.h"
#include "pokenav.h"
#include "sound.h"

extern const u8 EventScript_SprayWoreOff[];

#define MAX_ENCOUNTER_RATE 2880

#define NUM_FEEBAS_SPOTS 6

// Number of accessible fishing spots in each section of Route 119
// Each section is an area of the route between the y coordinates in sRoute119WaterTileData
#define NUM_FISHING_SPOTS_1 131
#define NUM_FISHING_SPOTS_2 167
#define NUM_FISHING_SPOTS_3 149
#define NUM_FISHING_SPOTS (NUM_FISHING_SPOTS_1 + NUM_FISHING_SPOTS_2 + NUM_FISHING_SPOTS_3)

#define WILD_CHECK_REPEL    (1 << 0)
#define WILD_CHECK_KEEN_EYE (1 << 1)

static u16 FeebasRandom(void);
static void FeebasSeedRng(u16 seed);
static bool8 IsWildLevelAllowedByRepel(u8 level);
static void ApplyFluteEncounterRateMod(u32 *encRate);
#ifdef PLATFORM_3DS
static u32 EncounterRatePercent(void);
#endif
static void ApplyCleanseTagEncounterRateMod(u32 *encRate);
static u8 GetMaxLevelOfSpeciesInWildTable(const struct WildPokemon *wildMon, u16 species, enum WildPokemonArea area);
#ifdef BUGFIX
static bool8 TryGetAbilityInfluencedWildMonIndex(const struct WildPokemon *wildMon, enum Type type, enum Ability ability, u8 *monIndex, u32 size);
#else
static bool8 TryGetAbilityInfluencedWildMonIndex(const struct WildPokemon *wildMon, enum Type type, enum Ability ability, u8 *monIndex);
#endif
static bool8 IsAbilityAllowingEncounter(u8 level);
#if IS_HNS
static bool8 TryGetHoennSoundWildMonIndex(const struct WildPokemon *wildMon, u8 numMon, u8 *monIndex);
#endif

EWRAM_DATA static u8 sWildEncountersDisabled = 0;
EWRAM_DATA static u32 sFeebasRngValue = 0;
EWRAM_DATA bool8 gIsFishingEncounter = 0;
EWRAM_DATA bool8 gIsSurfingEncounter = 0;
EWRAM_DATA u8 gChainFishingDexNavStreak = 0;

#include "data/wild_encounters.h"

static const struct WildPokemon sWildFeebas = {20, 25, SPECIES_FEEBAS};

static const u16 sRoute119WaterTileData[] =
{
//yMin, yMax, numSpots in previous sections
     0,  45,  0,
    46,  91,  NUM_FISHING_SPOTS_1,
    92, 139,  NUM_FISHING_SPOTS_1 + NUM_FISHING_SPOTS_2,
};

void DisableWildEncounters(bool8 disabled)
{
    sWildEncountersDisabled = disabled;
}

// Each fishing spot on Route 119 is given a number between 1 and NUM_FISHING_SPOTS inclusive.
// The number is determined by counting the valid fishing spots left to right top to bottom.
// The map is divided into three sections, with each section having a pre-counted number of
// fishing spots to start from to avoid counting a large number of spots at the bottom of the map.
// Note that a spot is considered valid if it is surfable and not a waterfall. To exclude all
// of the inaccessible water metatiles (so that they can't be selected as a Feebas spot) they
// use a different metatile that isn't actually surfable because it has MB_NORMAL instead.
// This function is given the coordinates and section of a fishing spot and returns which number it is.
static u16 GetFeebasFishingSpotId(s16 targetX, s16 targetY, u8 section)
{
    u16 x, y;
    u16 yMin = sRoute119WaterTileData[section * 3 + 0];
    u16 yMax = sRoute119WaterTileData[section * 3 + 1];
    u16 spotId = sRoute119WaterTileData[section * 3 + 2];

    for (y = yMin; y <= yMax; y++)
    {
        for (x = 0; x < gMapHeader.mapLayout->width; x++)
        {
            u8 behavior = MapGridGetMetatileBehaviorAt(x + MAP_OFFSET, y + MAP_OFFSET);
            if (MetatileBehavior_IsSurfableAndNotWaterfall(behavior) == TRUE)
            {
                spotId++;
                if (targetX == x && targetY == y)
                    return spotId;
            }
        }
    }
    return spotId + 1;
}

static bool8 CheckFeebas(void)
{
    u8 i;
    u16 feebasSpots[NUM_FEEBAS_SPOTS];
    s16 x, y;
    u8 route119Section = 0;
    u16 spotId;

    if (gSaveBlock1Ptr->location.mapGroup == MAP_GROUP(MAP_ROUTE119)
     && gSaveBlock1Ptr->location.mapNum == MAP_NUM(MAP_ROUTE119))
    {
        GetXYCoordsOneStepInFrontOfPlayer(&x, &y);
        x -= MAP_OFFSET;
        y -= MAP_OFFSET;

        // Get which third of the map the player is in
        if (y >= sRoute119WaterTileData[3 * 0 + 0] && y <= sRoute119WaterTileData[3 * 0 + 1])
            route119Section = 0;
        if (y >= sRoute119WaterTileData[3 * 1 + 0] && y <= sRoute119WaterTileData[3 * 1 + 1])
            route119Section = 1;
        if (y >= sRoute119WaterTileData[3 * 2 + 0] && y <= sRoute119WaterTileData[3 * 2 + 1])
            route119Section = 2;

        // 50% chance of encountering Feebas (assuming this is a Feebas spot)
        if (Random() % 100 > 49)
            return FALSE;

        FeebasSeedRng(gSaveBlock1Ptr->dewfordTrends[0].rand);

        // Assign each Feebas spot to a random fishing spot.
        // Randomness is fixed depending on the seed above.
        for (i = 0; i != NUM_FEEBAS_SPOTS;)
        {
            feebasSpots[i] = FeebasRandom() % NUM_FISHING_SPOTS;
            if (feebasSpots[i] == 0)
                feebasSpots[i] = NUM_FISHING_SPOTS;

            // < 1 below is a pointless check, it will never be TRUE.
            // >= 4 to skip fishing spots 1-3, because these are inaccessible
            // spots at the top of the map, at (9,7), (7,13), and (15,16).
            // The first accessible fishing spot is spot 4 at (18,18).
            if (feebasSpots[i] < 1 || feebasSpots[i] >= 4)
                i++;
        }

        // Check which fishing spot the player is at, and see if
        // it matches any of the Feebas spots.
        spotId = GetFeebasFishingSpotId(x, y, route119Section);
        for (i = 0; i < NUM_FEEBAS_SPOTS; i++)
        {
            if (spotId == feebasSpots[i])
                return TRUE;
        }
    }
    return FALSE;
}

static u16 FeebasRandom(void)
{
    sFeebasRngValue = ISO_RANDOMIZE2(sFeebasRngValue);
    return sFeebasRngValue >> 16;
}

static void FeebasSeedRng(u16 seed)
{
    sFeebasRngValue = seed;
}

// LAND_WILD_COUNT
u32 ChooseWildMonIndex_Land(void)
{
    u8 wildMonIndex = 0;
    bool8 swap = FALSE;
    u8 rand = Random() % ENCOUNTER_CHANCE_LAND_MONS_TOTAL;

    if (rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_0)
        wildMonIndex = 0;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_0 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_1)
        wildMonIndex = 1;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_1 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_2)
        wildMonIndex = 2;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_2 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_3)
        wildMonIndex = 3;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_3 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_4)
        wildMonIndex = 4;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_4 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_5)
        wildMonIndex = 5;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_5 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_6)
        wildMonIndex = 6;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_6 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_7)
        wildMonIndex = 7;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_7 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_8)
        wildMonIndex = 8;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_8 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_9)
        wildMonIndex = 9;
    else if (rand >= ENCOUNTER_CHANCE_LAND_MONS_SLOT_9 && rand < ENCOUNTER_CHANCE_LAND_MONS_SLOT_10)
        wildMonIndex = 10;
    else
        wildMonIndex = 11;

    if (LURE_STEP_COUNT != 0 && (Random() % 10 < 2))
        swap = TRUE;

    if (swap)
        wildMonIndex = 11 - wildMonIndex;

    return wildMonIndex;
}

// WATER_WILD_COUNT
u32 ChooseWildMonIndex_Water(void)
{
    u32 wildMonIndex = 0;
    bool8 swap = FALSE;
    u8 rand = Random() % ENCOUNTER_CHANCE_WATER_MONS_TOTAL;

    if (rand < ENCOUNTER_CHANCE_WATER_MONS_SLOT_0)
        wildMonIndex = 0;
    else if (rand >= ENCOUNTER_CHANCE_WATER_MONS_SLOT_0 && rand < ENCOUNTER_CHANCE_WATER_MONS_SLOT_1)
        wildMonIndex = 1;
    else if (rand >= ENCOUNTER_CHANCE_WATER_MONS_SLOT_1 && rand < ENCOUNTER_CHANCE_WATER_MONS_SLOT_2)
        wildMonIndex = 2;
    else if (rand >= ENCOUNTER_CHANCE_WATER_MONS_SLOT_2 && rand < ENCOUNTER_CHANCE_WATER_MONS_SLOT_3)
        wildMonIndex = 3;
    else
        wildMonIndex = 4;

    if (LURE_STEP_COUNT != 0 && (Random() % 10 < 2))
        swap = TRUE;

    if (swap)
        wildMonIndex = 4 - wildMonIndex;

    return wildMonIndex;
}

// ROCK_WILD_COUNT
u32 ChooseWildMonIndex_Rocks(void)
{
    u32 wildMonIndex = 0;
    bool8 swap = FALSE;
    u8 rand = Random() % ENCOUNTER_CHANCE_ROCK_SMASH_MONS_TOTAL;

    if (rand < ENCOUNTER_CHANCE_ROCK_SMASH_MONS_SLOT_0)
        wildMonIndex = 0;
    else if (rand >= ENCOUNTER_CHANCE_ROCK_SMASH_MONS_SLOT_0 && rand < ENCOUNTER_CHANCE_ROCK_SMASH_MONS_SLOT_1)
        wildMonIndex = 1;
    else if (rand >= ENCOUNTER_CHANCE_ROCK_SMASH_MONS_SLOT_1 && rand < ENCOUNTER_CHANCE_ROCK_SMASH_MONS_SLOT_2)
        wildMonIndex = 2;
    else if (rand >= ENCOUNTER_CHANCE_ROCK_SMASH_MONS_SLOT_2 && rand < ENCOUNTER_CHANCE_ROCK_SMASH_MONS_SLOT_3)
        wildMonIndex = 3;
    else
        wildMonIndex = 4;

    if (LURE_STEP_COUNT != 0 && (Random() % 10 < 2))
        swap = TRUE;

    if (swap)
        wildMonIndex = 4 - wildMonIndex;

    return wildMonIndex;
}

// FISH_WILD_COUNT
static u32 ChooseWildMonIndex_Fishing(u8 rod)
{
    u8 wildMonIndex = 0;
    bool8 swap = FALSE;
    u8 rand = Random() % max(max(ENCOUNTER_CHANCE_FISHING_MONS_OLD_ROD_TOTAL, ENCOUNTER_CHANCE_FISHING_MONS_GOOD_ROD_TOTAL),
                             ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_TOTAL);

    if (LURE_STEP_COUNT != 0 && (Random() % 10 < 2))
        swap = TRUE;

    switch (rod)
    {
    case OLD_ROD:
        if (rand < ENCOUNTER_CHANCE_FISHING_MONS_OLD_ROD_SLOT_0)
            wildMonIndex = 0;
        else
            wildMonIndex = 1;

        if (swap)
            wildMonIndex = 1 - wildMonIndex;
        break;
    case GOOD_ROD:
        if (rand < ENCOUNTER_CHANCE_FISHING_MONS_GOOD_ROD_SLOT_2)
            wildMonIndex = 2;
        if (rand >= ENCOUNTER_CHANCE_FISHING_MONS_GOOD_ROD_SLOT_2 && rand < ENCOUNTER_CHANCE_FISHING_MONS_GOOD_ROD_SLOT_3)
            wildMonIndex = 3;
        if (rand >= ENCOUNTER_CHANCE_FISHING_MONS_GOOD_ROD_SLOT_3 && rand < ENCOUNTER_CHANCE_FISHING_MONS_GOOD_ROD_SLOT_4)
            wildMonIndex = 4;

        if (swap)
            wildMonIndex = 6 - wildMonIndex;
        break;
    case SUPER_ROD:
        if (rand < ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_5)
            wildMonIndex = 5;
        if (rand >= ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_5 && rand < ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_6)
            wildMonIndex = 6;
        if (rand >= ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_6 && rand < ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_7)
            wildMonIndex = 7;
        if (rand >= ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_7 && rand < ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_8)
            wildMonIndex = 8;
        if (rand >= ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_8 && rand < ENCOUNTER_CHANCE_FISHING_MONS_SUPER_ROD_SLOT_9)
            wildMonIndex = 9;

        if (swap)
            wildMonIndex = 14 - wildMonIndex;
        break;
    }
    return wildMonIndex;
}

static u8 ChooseWildMonLevel(const struct WildPokemon *wildPokemon, u8 wildMonIndex, enum WildPokemonArea area)
{
    u8 min;
    u8 max;
    u8 range;
    u8 rand;

    if (LURE_STEP_COUNT == 0)
    {
        // Make sure minimum level is less than maximum level
        if (wildPokemon[wildMonIndex].maxLevel >= wildPokemon[wildMonIndex].minLevel)
        {
            min = wildPokemon[wildMonIndex].minLevel;
            max = wildPokemon[wildMonIndex].maxLevel;
        }
        else
        {
            min = wildPokemon[wildMonIndex].maxLevel;
            max = wildPokemon[wildMonIndex].minLevel;
        }
        range = max - min + 1;
        rand = Random() % range;

        // check ability for max level mon
        if (!GetMonData(&gPlayerParty[0], MON_DATA_SANITY_IS_EGG))
        {
            enum Ability ability = GetMonAbility(&gPlayerParty[0]);
            if (ability == ABILITY_HUSTLE || ability == ABILITY_VITAL_SPIRIT || ability == ABILITY_PRESSURE)
            {
                if (Random() % 2 == 0)
                    return max;

                if (rand != 0)
                    rand--;
            }
        }
        return min + rand;
    }
    else
    {
        // Looks for the max level of all slots that share the same species as the selected slot.
        max = GetMaxLevelOfSpeciesInWildTable(wildPokemon, wildPokemon[wildMonIndex].species, area);
        if (max > 0)
            return max + 1;
        else // Failsafe
            return wildPokemon[wildMonIndex].maxLevel + 1;
    }
}

u16 GetCurrentMapWildMonHeaderId(void)
{
    u16 i;

    for (i = 0; ; i++)
    {
        const struct WildPokemonHeader *wildHeader = &gWildMonHeaders[i];
        if (wildHeader->mapGroup == MAP_GROUP(MAP_UNDEFINED))
            break;

        if (gWildMonHeaders[i].mapGroup == gSaveBlock1Ptr->location.mapGroup &&
            gWildMonHeaders[i].mapNum == gSaveBlock1Ptr->location.mapNum)
        {
            if (gSaveBlock1Ptr->location.mapGroup == MAP_GROUP(MAP_ALTERING_CAVE) &&
                gSaveBlock1Ptr->location.mapNum == MAP_NUM(MAP_ALTERING_CAVE))
            {
                u16 alteringCaveId = VarGet(VAR_ALTERING_CAVE_WILD_SET);
                if (alteringCaveId >= NUM_ALTERING_CAVE_TABLES)
                    alteringCaveId = 0;

                i += alteringCaveId;
            }

            return i;
        }
    }

    return HEADER_NONE;
}

enum TimeOfDay GetTimeOfDayForEncounters(u32 headerId, enum WildPokemonArea area)
{
    const struct WildPokemonInfo *wildMonInfo;
    enum TimeOfDay timeOfDay = GetTimeOfDay();

    if (!OW_TIME_OF_DAY_ENCOUNTERS)
        return TIME_OF_DAY_DEFAULT;

    if (InBattlePike() || CurrentBattlePyramidLocation() != PYRAMID_LOCATION_NONE)
        return OW_TIME_OF_DAY_FALLBACK;

    switch (area)
    {
    default:
    case WILD_AREA_LAND:
        wildMonInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo;
        break;
    case WILD_AREA_WATER:
        wildMonInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo;
        break;
    case WILD_AREA_ROCKS:
        wildMonInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].rockSmashMonsInfo;
        break;
    case WILD_AREA_FISHING:
        wildMonInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].fishingMonsInfo;
        break;
    case WILD_AREA_HIDDEN:
        wildMonInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].hiddenMonsInfo;
        break;
    }

    if (wildMonInfo == NULL && !OW_TIME_OF_DAY_DISABLE_FALLBACK)
        return OW_TIME_OF_DAY_FALLBACK;
    else
        return GenConfigTimeOfDay(timeOfDay);
}

static u8 PickWildMonNature(u32 species)
{
    u8 i;
    struct Pokeblock *safariPokeblock;
    u8 natures[NUM_NATURES];

    if (GetSafariZoneFlag() == TRUE && Random() % 100 < 80)
    {
        safariPokeblock = SafariZoneGetActivePokeblock();
        if (safariPokeblock != NULL)
        {
            for (i = 0; i < NUM_NATURES; i++)
                natures[i] = i;
            Shuffle(natures, NUM_NATURES, sizeof(natures[0]));
            for (i = 0; i < NUM_NATURES; i++)
            {
                if (PokeblockGetGain(natures[i], safariPokeblock) > 0)
                    return natures[i];
            }
        }
    }

    return GetSynchronizedNature(WILDMON_ORIGIN, species);
}

// Feeding a Pokeblock to a Safari Zone feeder decides which IVs the Pokemon it
// lures out is born with. The Pokeblock's COLOR picks the set: an ordinary block
// perfects three stats, a Gold block perfects five. Every set below is fixed, so
// a given Pokeblock always produces the same result.
//
// Only the color is read. A block's level and its individual flavor values are
// both scaled by how fast the blender was spun, and how well the player played
// the blending minigame should not decide what they catch.
#define POKEBLOCK_PERFECT_IVS      3
#define POKEBLOCK_GOLD_PERFECT_IVS 5

static const u8 sPokeblockColorIvs[][POKEBLOCK_PERFECT_IVS] =
{
    // PBLOCK_CLR_NONE should never reach here; it shares Black's set as a fallback.
    [PBLOCK_CLR_NONE]      = { MON_DATA_HP_IV,    MON_DATA_DEF_IV,   MON_DATA_SPATK_IV },
    [PBLOCK_CLR_RED]       = { MON_DATA_HP_IV,    MON_DATA_ATK_IV,   MON_DATA_SPEED_IV },
    [PBLOCK_CLR_BLUE]      = { MON_DATA_HP_IV,    MON_DATA_SPATK_IV, MON_DATA_SPEED_IV },
    [PBLOCK_CLR_PINK]      = { MON_DATA_ATK_IV,   MON_DATA_SPATK_IV, MON_DATA_SPEED_IV },
    [PBLOCK_CLR_GREEN]     = { MON_DATA_HP_IV,    MON_DATA_DEF_IV,   MON_DATA_SPDEF_IV },
    [PBLOCK_CLR_YELLOW]    = { MON_DATA_HP_IV,    MON_DATA_ATK_IV,   MON_DATA_DEF_IV   },
    [PBLOCK_CLR_PURPLE]    = { MON_DATA_ATK_IV,   MON_DATA_DEF_IV,   MON_DATA_SPDEF_IV },
    [PBLOCK_CLR_INDIGO]    = { MON_DATA_HP_IV,    MON_DATA_SPATK_IV, MON_DATA_SPDEF_IV },
    [PBLOCK_CLR_BROWN]     = { MON_DATA_DEF_IV,   MON_DATA_SPEED_IV, MON_DATA_SPDEF_IV },
    [PBLOCK_CLR_LITE_BLUE] = { MON_DATA_SPATK_IV, MON_DATA_SPEED_IV, MON_DATA_SPDEF_IV },
    [PBLOCK_CLR_OLIVE]     = { MON_DATA_ATK_IV,   MON_DATA_DEF_IV,   MON_DATA_SPEED_IV },
    [PBLOCK_CLR_GRAY]      = { MON_DATA_HP_IV,    MON_DATA_ATK_IV,   MON_DATA_SPATK_IV },
    [PBLOCK_CLR_BLACK]     = { MON_DATA_HP_IV,    MON_DATA_DEF_IV,   MON_DATA_SPATK_IV },
    // Only reachable by blending with another player over a link.
    [PBLOCK_CLR_WHITE]     = { MON_DATA_HP_IV,    MON_DATA_SPEED_IV, MON_DATA_SPDEF_IV },
};

// A Gold Pokeblock perfects five stats, leaving out the one its strongest flavor
// cares least about: a spicy Gold drops Sp. Atk, a dry Gold drops Attack, and a
// sour Gold drops HP for the classic five-perfect spread.
static const u8 sGoldPokeblockIvs[FLAVOR_COUNT][POKEBLOCK_GOLD_PERFECT_IVS] =
{
    [FLAVOR_SPICY]  = { MON_DATA_HP_IV,  MON_DATA_ATK_IV, MON_DATA_DEF_IV,   MON_DATA_SPEED_IV, MON_DATA_SPDEF_IV },
    [FLAVOR_DRY]    = { MON_DATA_HP_IV,  MON_DATA_DEF_IV, MON_DATA_SPEED_IV, MON_DATA_SPATK_IV, MON_DATA_SPDEF_IV },
    [FLAVOR_SWEET]  = { MON_DATA_HP_IV,  MON_DATA_ATK_IV, MON_DATA_DEF_IV,   MON_DATA_SPEED_IV, MON_DATA_SPATK_IV },
    [FLAVOR_BITTER] = { MON_DATA_HP_IV,  MON_DATA_ATK_IV, MON_DATA_DEF_IV,   MON_DATA_SPATK_IV, MON_DATA_SPDEF_IV },
    [FLAVOR_SOUR]   = { MON_DATA_ATK_IV, MON_DATA_DEF_IV, MON_DATA_SPEED_IV, MON_DATA_SPATK_IV, MON_DATA_SPDEF_IV },
};

// Ties resolve to the earliest flavor, so the answer is always the same block.
static u32 GetDominantPokeblockFlavor(struct Pokeblock *pokeblock)
{
    u32 i, dominant = FLAVOR_SPICY;
    s16 best = GetPokeblockData(pokeblock, PBLOCK_SPICY);

    for (i = FLAVOR_DRY; i < FLAVOR_COUNT; i++)
    {
        s16 flavor = GetPokeblockData(pokeblock, PBLOCK_SPICY + i);
        if (flavor > best)
        {
            best = flavor;
            dominant = i;
        }
    }

    return dominant;
}

// A Pokeblock feeder in range lures out Pokemon with their Hidden Ability, and
// perfects the IVs its Pokeblock's color calls for. The block's nature influence
// is handled separately, in PickWildMonNature.
static void TryApplyPokeblockBonus(struct Pokemon *mon, u16 species)
{
    u32 i, color, numIvs;
    u8 perfectIv = MAX_PER_STAT_IVS;
    u8 abilityNum = 2;
    const u8 *ivs;
    struct Pokeblock *pokeblock;

    if (GetSafariZoneFlag() != TRUE)
        return;

    pokeblock = SafariZoneGetActivePokeblock();
    if (pokeblock == NULL)
        return;

    // The Hidden Ability is guaranteed no matter which Pokeblock was fed.
    if (GetSpeciesAbility(species, abilityNum) != ABILITY_NONE)
        SetMonData(mon, MON_DATA_ABILITY_NUM, &abilityNum);

    color = GetPokeblockData(pokeblock, PBLOCK_COLOR);
    if (color == PBLOCK_CLR_GOLD)
    {
        ivs = sGoldPokeblockIvs[GetDominantPokeblockFlavor(pokeblock)];
        numIvs = POKEBLOCK_GOLD_PERFECT_IVS;
    }
    else
    {
        if (color >= ARRAY_COUNT(sPokeblockColorIvs))
            color = PBLOCK_CLR_BLACK;
        ivs = sPokeblockColorIvs[color];
        numIvs = POKEBLOCK_PERFECT_IVS;
    }

    for (i = 0; i < numIvs; i++)
        SetMonData(mon, ivs[i], &perfectIv);

    // Max HP depends on the HP IV, and the other stats on theirs, so the mon has
    // to be recalculated after its IVs change.
    CalculateMonStats(mon);
}

void CreateWildMon(u16 species, u8 level)
{
    ZeroEnemyPartyMons();
    u32 personality = GetMonPersonality(species, GetSynchronizedGender(WILDMON_ORIGIN, species), PickWildMonNature(species), RANDOM_UNOWN_LETTER);
    CreateMonWithIVs(&gEnemyParty[0], species, level, personality, OTID_STRUCT_PLAYER_ID, USE_RANDOM_IVS);
    TryApplyPokeblockBonus(&gEnemyParty[0], species);
    GiveMonInitialMoveset(&gEnemyParty[0]);
}

#ifdef BUGFIX
#define TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildPokemon, type, ability, ptr, count) TryGetAbilityInfluencedWildMonIndex(wildPokemon, type, ability, ptr, count)
#else
#define TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildPokemon, type, ability, ptr, count) TryGetAbilityInfluencedWildMonIndex(wildPokemon, type, ability, ptr)
#endif

static bool8 TryGenerateWildMon(const struct WildPokemonInfo *wildMonInfo, enum WildPokemonArea area, u8 flags)
{
    u8 wildMonIndex = 0;
    u8 level;

    switch (area)
    {
    case WILD_AREA_LAND:
        if (TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_STEEL, ABILITY_MAGNET_PULL, &wildMonIndex, LAND_WILD_COUNT))
            break;
        if (TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_ELECTRIC, ABILITY_STATIC, &wildMonIndex, LAND_WILD_COUNT))
            break;
        if (OW_LIGHTNING_ROD >= GEN_8 && TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_ELECTRIC, ABILITY_LIGHTNING_ROD, &wildMonIndex, LAND_WILD_COUNT))
            break;
        if (OW_FLASH_FIRE >= GEN_8 && TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_FIRE, ABILITY_FLASH_FIRE, &wildMonIndex, LAND_WILD_COUNT))
            break;
        if (OW_HARVEST >= GEN_8 && TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_GRASS, ABILITY_HARVEST, &wildMonIndex, LAND_WILD_COUNT))
            break;
        if (OW_STORM_DRAIN >= GEN_8 && TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_WATER, ABILITY_STORM_DRAIN, &wildMonIndex, LAND_WILD_COUNT))
            break;
    #if IS_HNS
        if (TryGetHoennSoundWildMonIndex(wildMonInfo->wildPokemon, LAND_WILD_COUNT, &wildMonIndex))
            break;
    #endif

        wildMonIndex = ChooseWildMonIndex_Land();
        break;
    case WILD_AREA_WATER:
        if (TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_STEEL, ABILITY_MAGNET_PULL, &wildMonIndex, WATER_WILD_COUNT))
            break;
        if (TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_ELECTRIC, ABILITY_STATIC, &wildMonIndex, WATER_WILD_COUNT))
            break;
        if (OW_LIGHTNING_ROD >= GEN_8 && TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_ELECTRIC, ABILITY_LIGHTNING_ROD, &wildMonIndex, WATER_WILD_COUNT))
            break;
        if (OW_FLASH_FIRE >= GEN_8 && TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_FIRE, ABILITY_FLASH_FIRE, &wildMonIndex, WATER_WILD_COUNT))
            break;
        if (OW_HARVEST >= GEN_8 && TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_GRASS, ABILITY_HARVEST, &wildMonIndex, WATER_WILD_COUNT))
            break;
        if (OW_STORM_DRAIN >= GEN_8 && TRY_GET_ABILITY_INFLUENCED_WILD_MON_INDEX(wildMonInfo->wildPokemon, TYPE_WATER, ABILITY_STORM_DRAIN, &wildMonIndex, WATER_WILD_COUNT))
            break;
    #if IS_HNS
        if (TryGetHoennSoundWildMonIndex(wildMonInfo->wildPokemon, WATER_WILD_COUNT, &wildMonIndex))
            break;
    #endif

        wildMonIndex = ChooseWildMonIndex_Water();
        break;
    case WILD_AREA_ROCKS:
        wildMonIndex = ChooseWildMonIndex_Rocks();
        break;
    default:
    case WILD_AREA_FISHING:
    case WILD_AREA_HIDDEN:
        break;
    }

    level = ChooseWildMonLevel(wildMonInfo->wildPokemon, wildMonIndex, area);
    if (flags & WILD_CHECK_REPEL && !IsWildLevelAllowedByRepel(level))
        return FALSE;
    if ((gMapHeader.mapLayoutId != LAYOUT_BATTLE_FRONTIER_BATTLE_PIKE_ROOM_WILD_MONS && gMapHeader.mapLayoutId != LAYOUT_BATTLE_FRONTIER_BATTLE_PIKE_ROOM_WILD_MONS_HNS) && flags & WILD_CHECK_KEEN_EYE && !IsAbilityAllowingEncounter(level))
        return FALSE;

    {
        u16 species = wildMonInfo->wildPokemon[wildMonIndex].species;
        #if RANDOMIZER_AVAILABLE == TRUE
        species = RandomizeWildEncounter(species, gSaveBlock1Ptr->location.mapNum, gSaveBlock1Ptr->location.mapGroup, area, wildMonIndex);
        #endif
        CreateWildMon(species, level);
    }
    return TRUE;
}

static u16 GenerateFishingWildMon(const struct WildPokemonInfo *wildMonInfo, u8 rod)
{
    u8 wildMonIndex = ChooseWildMonIndex_Fishing(rod);
    u16 wildMonSpecies = wildMonInfo->wildPokemon[wildMonIndex].species;
    u8 level = ChooseWildMonLevel(wildMonInfo->wildPokemon, wildMonIndex, WILD_AREA_FISHING);

    #if RANDOMIZER_AVAILABLE == TRUE
    wildMonSpecies = RandomizeWildEncounter(wildMonSpecies, gSaveBlock1Ptr->location.mapNum, gSaveBlock1Ptr->location.mapGroup, WILD_AREA_FISHING, wildMonIndex);
    #endif

    UpdateChainFishingStreak();
    CreateWildMon(wildMonSpecies, level);
    return wildMonSpecies;
}

static bool8 SetUpMassOutbreakEncounter(u8 flags)
{
    u16 i;

    if (flags & WILD_CHECK_REPEL && !IsWildLevelAllowedByRepel(gSaveBlock1Ptr->outbreakPokemonLevel))
        return FALSE;

    CreateWildMon(gSaveBlock1Ptr->outbreakPokemonSpecies, gSaveBlock1Ptr->outbreakPokemonLevel);
    for (i = 0; i < MAX_MON_MOVES; i++)
        SetMonMoveSlot(&gEnemyParty[0], gSaveBlock1Ptr->outbreakPokemonMoves[i], i);

    return TRUE;
}

static bool8 DoMassOutbreakEncounterTest(void)
{
    if (gSaveBlock1Ptr->outbreakPokemonSpecies != SPECIES_NONE
     && gSaveBlock1Ptr->location.mapNum == gSaveBlock1Ptr->outbreakLocationMapNum
     && gSaveBlock1Ptr->location.mapGroup == gSaveBlock1Ptr->outbreakLocationMapGroup)
    {
        if (Random() % 100 < gSaveBlock1Ptr->outbreakPokemonProbability)
            return TRUE;
    }
    return FALSE;
}

static bool8 EncounterOddsCheck(u16 encounterRate)
{
    if (Random() % MAX_ENCOUNTER_RATE < encounterRate)
        return TRUE;
    else
        return FALSE;
}

// Returns true if it will try to create a wild encounter.
static bool8 WildEncounterCheck(u32 encounterRate, bool8 ignoreAbility)
{
    encounterRate *= 16;
#ifdef PLATFORM_3DS
    encounterRate = encounterRate * EncounterRatePercent() / 100;
#endif
    if (TestPlayerAvatarFlags(PLAYER_AVATAR_FLAG_MACH_BIKE | PLAYER_AVATAR_FLAG_ACRO_BIKE))
        encounterRate = encounterRate * 80 / 100;
    ApplyFluteEncounterRateMod(&encounterRate);
    ApplyCleanseTagEncounterRateMod(&encounterRate);
    if (LURE_STEP_COUNT != 0)
        encounterRate *= 2;
    if (!ignoreAbility && !GetMonData(&gPlayerParty[0], MON_DATA_SANITY_IS_EGG))
    {
        enum Ability ability = GetMonAbility(&gPlayerParty[0]);

        if (ability == ABILITY_STENCH && (gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PYRAMID_FLOOR || gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PYRAMID_FLOOR_HNS))
            encounterRate = encounterRate * 3 / 4;
        else if (ability == ABILITY_STENCH)
            encounterRate /= 2;
        else if (ability == ABILITY_ILLUMINATE)
            encounterRate *= 2;
        else if (ability == ABILITY_WHITE_SMOKE)
            encounterRate /= 2;
        else if (ability == ABILITY_ARENA_TRAP)
            encounterRate *= 2;
        else if (ability == ABILITY_SAND_VEIL && gSaveBlock1Ptr->weather == WEATHER_SANDSTORM)
            encounterRate /= 2;
        else if (ability == ABILITY_SNOW_CLOAK && gSaveBlock1Ptr->weather == WEATHER_SNOW)
            encounterRate /= 2;
        else if (ability == ABILITY_QUICK_FEET)
            encounterRate /= 2;
        else if (ability == ABILITY_INFILTRATOR && OW_INFILTRATOR >= GEN_8)
            encounterRate /= 2;
        else if (ability == ABILITY_NO_GUARD)
            encounterRate *= 2;
    }
    if (encounterRate > MAX_ENCOUNTER_RATE)
        encounterRate = MAX_ENCOUNTER_RATE;
    return EncounterOddsCheck(encounterRate);
}

// When you first step on a different type of metatile, there's a 40% chance it
// skips the wild encounter check entirely.
static bool8 AllowWildCheckOnNewMetatile(void)
{
    if (Random() % 100 >= 60)
        return FALSE;
    else
        return TRUE;
}

static bool8 AreLegendariesInSootopolisPreventingEncounters(void)
{
    if (gSaveBlock1Ptr->location.mapGroup != MAP_GROUP(MAP_SOOTOPOLIS_CITY)
     || gSaveBlock1Ptr->location.mapNum != MAP_NUM(MAP_SOOTOPOLIS_CITY))
    {
        return FALSE;
    }

    return FlagGet(FLAG_LEGENDARIES_IN_SOOTOPOLIS);
}

#ifdef PLATFORM_3DS
/*
 * Visible wild Pokemon (OPTIONS, ENHANCEMENTS): the map's wild Pokemon wander
 * its encounter tiles as their party icons, and touching one starts a battle with exactly that
 * Pokemon. Species and level come from the map's own table; the personality
 * (so a shiny) is rolled when it appears, and a shiny one sparkles. FEW and
 * SOME come on top of the random encounters in grass, caves and water; MANY
 * replaces them. Roamers still meet the player at random.
 *
 * Each one is a record (where it is, what it is) apart from its sprite, so
 * it outlives the sprite: a battle, a menu or anything else that resets the
 * field takes the sprites, and once back on the same map each one gets its
 * own again where it stood. Walking into the next map keeps them too, their
 * tiles shifted with the camera (VisibleWild_CameraShift); a warp ends them.
 * They appear growing from a dot over a rustle of the grass (a splash on
 * water, dust elsewhere) and vanish shrinking, on an OAM matrix the 2D
 * compositor draws and the voxel view reads as the card's scale.
 *
 * They are map-anchored sprites (coordOffsetEnabled), placed each frame from
 * their tile as object events are, so the voxel view draws them as cards.
 * Called every overworld frame (overworld.c, CB1_Overworld); what they do
 * goes to port.log (CTR_LOG_GAME, "visible wild: ...").
 */
#include "3ds_log.h"
#include "event_object_movement.h"
#include "field_effect.h"
#include "field_player_avatar.h"
#include "fieldmap.h"
#include "3ds_extras.h"
#include "3ds_encounters.h"
#include "palette.h"
#include "pokemon_icon.h"
#include "port_platform.h"
#include "script.h"
#include "sound.h"
#include "constants/field_effects.h"
#include "constants/pokemon_icon.h"
#include "constants/songs.h"

/* The setting: off, or how many may be about at once (FEW, SOME, MANY). */
static const u8 sVisibleMost[] = {0, 2, 4, 6};

static u32 VisibleSetting(void)
{
    // Off in HnS: the option is gone from ENHANCEMENTS, and a value an
    // earlier build saved is not read.
    return 0;
}

#define VISIBLE_MOST() sVisibleMost[VisibleSetting()]
/* MANY: they are the only wild Pokemon met by walking or surfing. */
#define VISIBLE_REPLACES_RANDOM() (VisibleSetting() == ARRAY_COUNT(sVisibleMost) - 1)

static const struct WildPokemonInfo *GetLandMonsInfo(u16 headerId)
{
    const struct WildPokemonHeader *header = &gWildMonHeaders[headerId];
    // HnS: its own time-of-day tables are used as they are; the Emerald port's
    // per-hour Hoenn slot rules (3ds_encounter_tables.c) are not built.
    return header->encounterTypes[GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND)].landMonsInfo;
}

static u32 EncounterRatePercent(void)
{
    static const u16 rates[] = {100, 0, 25, 50, 200};
    u32 setting = CtrExtras_Get("encounter_rate");
    return setting < ARRAY_COUNT(rates) ? rates[setting] : 100;
}

#define VW_MAX 6
#define VW_MAGIC 0x5657          /* in data[7]: the sprite is one of these */
#define VW_RANGE_X 11            /* tiles from the player they appear within */
#define VW_RANGE_Y 6
#define VW_NEAREST 3             /* never closer than this when they appear */
#define VW_FORGET 15             /* gone beyond this */
#define VW_TRIES 24              /* tiles tried for one to appear on */
#define VW_GROW 12               /* frames it takes to appear */
#define VW_GROW_BACK 8           /* to be back after a battle or a menu */
#define VW_VANISH 12             /* to vanish */
#define VW_NONE MAX_SPRITES

struct VisibleWild
{
    bool8 active, water, shiny;
    bool8 vanishing;             /* shrinking away, gone at the end */
    u8 spriteId;                 /* VW_NONE: none now (a field reset took it), made again on its tile */
    u8 matrix;                   /* its OAM matrix while it grows or shrinks, else 0xFF */
    u8 scaleTime, scaleFrames;   /* how far into growing or shrinking */
    u8 level, progress;
    s8 dx, dy;
    s8 faceX, faceY;             /* the way it last walked */
    u16 species, idle, sparkle;
    s16 x, y;                    /* map coordinates (MAP_OFFSET included) */
    u32 personality;
};

static struct VisibleWild sVisible[VW_MAX];
static u8 sVisibleMapGroup = 0xFF, sVisibleMapNum = 0xFF;
static bool8 sVisibleShifted;    /* the camera crossed into the next map (VisibleWild_CameraShift) */
static u16 sVisibleSpawnTimer, sVisibleRetry;
static u32 sVisibleFrames, sVisibleLastFail, sVisibleLastOut;
static const char *sVisibleFailReason;

#define VW_ABS(n) ((n) < 0 ? -(n) : (n))

/* Why none appeared, once a reason is new or every ten seconds: a run on the
 * console tells from port.log what held them back. */
static void VisibleLogFail(const char *reason, u16 species)
{
    if (reason == sVisibleFailReason && sVisibleFrames - sVisibleLastFail < 600)
        return;
    sVisibleFailReason = reason;
    sVisibleLastFail = sVisibleFrames;
    CtrLog_Write(CTR_LOG_GAME, "visible wild: %s (species %u)", reason, species);
}

static u32 VisibleOtId(void)
{
    return gSaveBlock2Ptr->playerTrainerId[0]
         | (gSaveBlock2Ptr->playerTrainerId[1] << 8)
         | (gSaveBlock2Ptr->playerTrainerId[2] << 16)
         | (gSaveBlock2Ptr->playerTrainerId[3] << 24);
}

static bool8 VisibleSpriteValid(const struct VisibleWild *v)
{
    return v->spriteId < MAX_SPRITES && gSprites[v->spriteId].inUse
        && gSprites[v->spriteId].data[7] == VW_MAGIC;
}

/*
 * Icon palettes. On the field OBJ palette slots 0-11 belong to the objects
 * (written directly, gReservedSpritePaletteCount), so tags get only 12-15,
 * shared with the field effects. A palette is loaded only when a slot is free
 * (else that one does not appear: an icon without its slot showed another
 * palette's colours), and freed when the last icon using it goes.
 */
static u16 VisiblePaletteTag(u16 species)
{
    return POKE_ICON_BASE_PAL_TAG + GetMonIconPaletteIndexFromSpecies(species);
}

static bool8 VisibleLoadPalette(u16 species)
{
    if (IndexOfSpritePaletteTag(VisiblePaletteTag(species)) == 0xFF)
        LoadMonIconPalette(species);
    return IndexOfSpritePaletteTag(VisiblePaletteTag(species)) != 0xFF;
}

/* Its sprite destroyed now (the record stays). */
static void VisibleDropSprite(struct VisibleWild *v)
{
    if (VisibleSpriteValid(v))
    {
        struct Sprite *sprite = &gSprites[v->spriteId];

        if (v->matrix != 0xFF)
        {
            sprite->oam.affineMode = ST_OAM_AFFINE_OFF;
            sprite->oam.matrixNum = 0;
            FreeOamMatrix(v->matrix);
        }

        {
            u32 i;
            bool8 shared = FALSE;

            FreeAndDestroyMonIconSprite(sprite);
            for (i = 0; i < VW_MAX; i++)
                if (&sVisible[i] != v && sVisible[i].active && VisibleSpriteValid(&sVisible[i])
                 && GetMonIconPaletteIndexFromSpecies(sVisible[i].species) == GetMonIconPaletteIndexFromSpecies(v->species))
                    shared = TRUE;
            if (!shared)
                FreeMonIconPalette(v->species);
        }
    }
    v->spriteId = VW_NONE;
    v->matrix = 0xFF;
}

/* Its sprite went with the field (a battle, a menu, a warp): only what it
 * held is let go; the matrices went with the sprites. */
static void VisibleForgetSprite(struct VisibleWild *v)
{

    v->spriteId = VW_NONE;
    v->matrix = 0xFF;
}

static void VisibleRemove(struct VisibleWild *v)
{
    if (v->active)
        VisibleDropSprite(v);
    v->active = FALSE;
}

static void VisibleRemoveAll(void)
{
    u32 i;

    for (i = 0; i < VW_MAX; i++)
        VisibleRemove(&sVisible[i]);
}

static u32 VisibleCount(void)
{
    u32 i, count = 0;

    for (i = 0; i < VW_MAX; i++)
        count += sVisible[i].active && !sVisible[i].vanishing;
    return count;
}

static struct VisibleWild *VisibleAt(s16 x, s16 y, const struct VisibleWild *except)
{
    u32 i;

    for (i = 0; i < VW_MAX; i++)
    {
        struct VisibleWild *v = &sVisible[i];

        if (!v->active || v == except)
            continue;
        if ((v->x == x && v->y == y) || (v->progress && v->x + v->dx == x && v->y + v->dy == y))
            return v;
    }
    return NULL;
}

/* A tile of the right kind (grass or cave floor, or water) one can stand on. */
static bool8 VisibleTileKind(s16 x, s16 y, bool8 water)
{
    u32 behavior = MapGridGetMetatileBehaviorAt(x, y);

    if (water ? !MetatileBehavior_IsWaterWildEncounter(behavior)
              : !MetatileBehavior_IsLandWildEncounter(behavior))
        return FALSE;
    return MapGridGetCollisionAt(x, y) == 0;
}

/* ...and no one on it. */
static bool8 VisibleTileFits(s16 x, s16 y, bool8 water)
{
    return VisibleTileKind(x, y, water) && GetObjectEventIdByXY(x, y) == OBJECT_EVENTS_COUNT;
}


static u32 VisibleRollPersonality(u16 species)
{
    return GetMonPersonality(species, GetSynchronizedGender(WILDMON_ORIGIN, species),
                             PickWildMonNature(species), RANDOM_UNOWN_LETTER);
}

/*
 * Their icons' two frames, copied straight into OBJ VRAM. The game's own
 * callback queues the copy for VBlank with a pointer into the asset cache,
 * and on the field, where many assets stream through it, that slot can be
 * reused before the copy runs: the frame came out as garbage.
 */
#define VW_ICON_BYTES 0x200      /* 32x32, 4bpp */
#define VW_ICON_FRAME 14         /* frames per icon frame: a slow bob */

static void SpriteCB_VisibleIcon(struct Sprite *sprite)
{
    if (sprite->data[6] > 0)
    {
        sprite->data[6]--;
        return;
    }
    {
        /* The icon is one asset holding both frames: resolve the asset, then
         * step into it. The placeholder plus 0x200 is another symbol. */
        const u8 *icon = Port_ResolveAssetPointer(sprite->images);

        if (icon != NULL)
            CpuCopy16(icon + VW_ICON_BYTES * sprite->data[5],
                      (void *)(OBJ_VRAM0 + sprite->oam.tileNum * TILE_SIZE_4BPP), VW_ICON_BYTES);
    }
    sprite->data[5] ^= 1;
    sprite->data[6] = VW_ICON_FRAME;
}

static void VisibleSparkle(const struct VisibleWild *v)
{
    gFieldEffectArguments[0] = v->x - MAP_OFFSET;
    gFieldEffectArguments[1] = v->y - MAP_OFFSET;
    gFieldEffectArguments[2] = 2;
    FieldEffectStart(FLDEFF_SPARKLE);
}

/* Where it appears: the grass rustles (a splash on water, dust on a cave's
 * floor or sand), the effects a landing jump leaves on the same tiles. */
static void VisibleRustle(const struct VisibleWild *v)
{
    u32 behavior = MapGridGetMetatileBehaviorAt(v->x, v->y);
    u8 effect;

    if (v->water)
        effect = FLDEFF_JUMP_SMALL_SPLASH;
    else if (MetatileBehavior_IsTallGrass(behavior))
        effect = FLDEFF_JUMP_TALL_GRASS;
    else if (MetatileBehavior_IsLongGrass(behavior))
        effect = FLDEFF_JUMP_LONG_GRASS;
    else
        effect = FLDEFF_DUST;
    gFieldEffectArguments[0] = v->x;
    gFieldEffectArguments[1] = v->y;
    gFieldEffectArguments[2] = gObjectEvents[gPlayerAvatar.objectEventId].previousElevation;
    gFieldEffectArguments[3] = 2;
    FieldEffectStart(effect);
}

/* Growing (or shrinking): its size this frame, on its OAM matrix. Done, the
 * sprite is an ordinary one again. Eased: fast at first, settling at the end. */
static void VisibleScaleStep(struct VisibleWild *v)
{
    struct Sprite *sprite = &gSprites[v->spriteId];
    u32 t, inv, scale;

    if (v->scaleFrames == 0)
        return;
    if (v->scaleTime < v->scaleFrames)
        v->scaleTime++;
    t = v->scaleTime * 256 / v->scaleFrames;
    if (v->vanishing)
        t = 256 - t;
    inv = 256 - t;
    scale = 256 - inv * inv / 256;           /* 1/256ths */
    if (v->scaleTime >= v->scaleFrames && !v->vanishing)
    {
        /* Full size: an ordinary sprite again, facing as it was. */
        sprite->oam.affineMode = ST_OAM_AFFINE_OFF;
        sprite->oam.matrixNum = 0;
        if (v->matrix != 0xFF)
            FreeOamMatrix(v->matrix);
        v->matrix = 0xFF;
        v->scaleFrames = 0;

        return;
    }
    if (v->matrix == 0xFF)
        return;
    if (scale < 16)
        scale = 16;
    /* The matrix maps the screen onto the picture: one over the scale. */
    SetOamMatrix(v->matrix, 0x10000 / scale, 0, 0, 0x10000 / scale);
}

static void VisibleStartScale(struct VisibleWild *v, u8 frames)
{
    struct Sprite *sprite = &gSprites[v->spriteId];

    v->scaleTime = 0;
    v->scaleFrames = frames;
    if (v->matrix == 0xFF)
        v->matrix = AllocOamMatrix();
    if (v->matrix == 0xFF)
    {
        /* None free: it just appears (or goes) at once. */
        v->scaleTime = frames;
        return;
    }

    sprite->oam.affineMode = ST_OAM_AFFINE_NORMAL;
    sprite->oam.matrixNum = v->matrix;
    VisibleScaleStep(v);
}

static void VisibleVanish(struct VisibleWild *v)
{
    if (v->vanishing)
        return;
    if (!VisibleSpriteValid(v))
    {
        VisibleRemove(v);
        return;
    }
    v->vanishing = TRUE;
    v->dx = v->dy = 0;
    v->progress = 0;
    VisibleStartScale(v, VW_VANISH);
}

static void VisiblePlace(struct VisibleWild *v)
{
    struct Sprite *sprite = &gSprites[v->spriteId];
    s16 x, y, step = v->progress / 2;   /* half a pixel a frame (VisibleMove) */

    SetSpritePosToMapCoords(v->x, v->y, &x, &y);
    sprite->x = x + 8 + v->dx * step;
    sprite->y = y + v->dy * step;

    /* Further down the screen, drawn over: as the map's objects are. */
    sprite->subpriority = 200 - ((sprite->y + 64) >> 1 & 0x7F);
}

/* Its party icon grows in over `grow` frames. */
static bool8 VisibleMakeSprite(struct VisibleWild *v, u8 grow)
{
    struct Sprite *sprite;

    v->matrix = 0xFF;
    {
        if (!VisibleLoadPalette(v->species))
        {
            v->spriteId = VW_NONE;
            VisibleLogFail("no icon palette slot free", v->species);
            return FALSE;
        }
        v->spriteId = CreateMonIcon(v->species, SpriteCB_VisibleIcon, 0, 0, 1, v->personality);
        if (v->spriteId >= MAX_SPRITES)
        {
            v->spriteId = VW_NONE;
            VisibleLogFail("no sprite free for an icon", v->species);
            return FALSE;
        }
        /* Its size is ours (VisibleScaleStep), not the icon's own anims'. */
        gSprites[v->spriteId].affineAnims = gDummySpriteAffineAnimTable;
    }
    sprite = &gSprites[v->spriteId];
    sprite->coordOffsetEnabled = TRUE;
    sprite->oam.priority = 2;
    sprite->data[7] = VW_MAGIC;
    sprite->data[5] = 0;
    sprite->data[6] = 0;
    v->scaleFrames = 0;
    VisiblePlace(v);
    VisibleStartScale(v, grow);
    VisiblePlace(v);
    return TRUE;
}

static void VisibleTrySpawn(u16 headerId)
{
    struct ObjectEvent *player = &gObjectEvents[gPlayerAvatar.objectEventId];
    struct VisibleWild *v = NULL;
    const struct WildPokemonInfo *info;
    const struct WildPokemon *wild;
    u32 i, tries;
    s16 x, y;
    bool8 water;

    for (i = 0; i < VW_MAX && v == NULL; i++)
        if (!sVisible[i].active)
            v = &sVisible[i];
    if (v == NULL)
        return;
    for (tries = 0; tries < VW_TRIES; tries++)
    {
        x = player->currentCoords.x + (s16)(Random() % (2 * VW_RANGE_X + 1)) - VW_RANGE_X;
        y = player->currentCoords.y + (s16)(Random() % (2 * VW_RANGE_Y + 1)) - VW_RANGE_Y;
        if (VW_ABS(x - player->currentCoords.x) < VW_NEAREST && VW_ABS(y - player->currentCoords.y) < VW_NEAREST)
            continue;
        if (VisibleAt(x, y, NULL) != NULL)
            continue;
        water = MetatileBehavior_IsWaterWildEncounter(MapGridGetMetatileBehaviorAt(x, y));
        info = water ? gWildMonHeaders[headerId].encounterTypes[GetTimeOfDayForEncounters(headerId, WILD_AREA_WATER)].waterMonsInfo : GetLandMonsInfo(headerId);
        if (info == NULL || !VisibleTileFits(x, y, water))
            continue;
        if (water && AreLegendariesInSootopolisPreventingEncounters())
            continue;
        wild = &info->wildPokemon[water ? ChooseWildMonIndex_Water() : ChooseWildMonIndex_Land()];
        v->level = ChooseWildMonLevel(info->wildPokemon, wild - info->wildPokemon, water ? WILD_AREA_WATER : WILD_AREA_LAND);
        if (!IsWildLevelAllowedByRepel(v->level))
        {
            VisibleLogFail("kept away by a repel", wild->species);
            return;
        }
        v->species = wild->species;
        v->personality = VisibleRollPersonality(v->species);
        v->shiny = GET_SHINY_VALUE(VisibleOtId(), v->personality) < SHINY_ODDS; // HnS: no ComputePlayerShinyOdds
        v->faceX = 0;
        v->faceY = 1;
        v->water = water;
        v->x = x;
        v->y = y;
        v->dx = v->dy = 0;
        v->progress = 0;
        v->vanishing = FALSE;
        v->idle = VW_GROW + 30 + Random() % 90;
        v->sparkle = 0;
        if (!VisibleMakeSprite(v, VW_GROW))
            return;
        v->active = TRUE;
        VisibleRustle(v);
        if (v->shiny)
        {
            VisibleSparkle(v);
            PlaySE(SE_SHINY);
        }
        CtrLog_Write(CTR_LOG_GAME, "visible wild: species %u lv %u%s at %d,%d on %s %u (pal %u, tile %u)",
                     v->species, v->level, v->shiny ? " (shiny)" : "", x - MAP_OFFSET, y - MAP_OFFSET,
                     "icon", v->spriteId,
                     gSprites[v->spriteId].oam.paletteNum,
                     gSprites[v->spriteId].oam.tileNum);
        return;
    }
    VisibleLogFail("no free encounter tile near the player", 0);
}

/* Touched: the battle with this Pokemon, as a random encounter starts one. */
static void VisibleStartBattle(struct VisibleWild *v)
{
    ZeroEnemyPartyMons();
    CreateMonWithIVs(&gEnemyParty[0], v->species, v->level, v->personality, OTID_STRUCT_PLAYER_ID, USE_RANDOM_IVS);
    GiveMonInitialMoveset(&gEnemyParty[0]);
    {
        bool32 shiny = v->shiny;
        SetMonData(&gEnemyParty[0], MON_DATA_IS_SHINY, &shiny);
    }
    gIsSurfingEncounter = v->water;
    CtrLog_Write(CTR_LOG_GAME, "visible wild: battle with species %u lv %u", v->species, v->level);
    VisibleRemove(v);
    BattleSetup_StartWildBattle();
}

static void VisibleMove(struct VisibleWild *v, s16 px, s16 py, bool8 surfing)
{
    static const s8 sSteps[4][2] = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
    u32 dir;
    s16 tx, ty;

    if (v->progress)
    {
        /* Half a pixel a frame: a stroll. */
        if (++v->progress >= 32)
        {
            v->x += v->dx;
            v->y += v->dy;
            v->dx = v->dy = 0;
            v->progress = 0;
            v->idle = 40 + Random() % 120;
        }
        return;
    }
    if (v->idle && --v->idle)
        return;
    dir = Random() % 4;
    tx = v->x + sSteps[dir][0];
    ty = v->y + sSteps[dir][1];
    if (tx == px && ty == py)
    {
        /* Into the player: a battle, if the player stands where it lives. */
        if (v->water == surfing)
            v->idle = 0xFFFF;    /* asks for the battle (VisibleWild_Update) */
        else
            v->idle = 60;
        return;
    }
    if (!VisibleTileFits(tx, ty, v->water) || VisibleAt(tx, ty, v) != NULL)
    {
        v->idle = 30;
        return;
    }
    v->dx = v->faceX = sSteps[dir][0];
    v->dy = v->faceY = sSteps[dir][1];
    v->progress = 1;
}

/*
 * Into the next map (event_object_movement.c, as the objects' coordinates
 * shift with the camera): they keep walking where they were, in the new
 * map's coordinates. Those left off the loaded map vanish next frame.
 */
void VisibleWild_CameraShift(s16 dx, s16 dy)
{
    u32 i;

    for (i = 0; i < VW_MAX; i++)
    {
        sVisible[i].x -= dx;
        sVisible[i].y -= dy;
    }
    sVisibleShifted = TRUE;
}

/*
 * The player's step ended on one (field_control_avatar.c, every step, before
 * the steps a random encounter waits after the last battle): its battle.
 * VisibleWild_Update only meets one while the player stands still, so
 * walking or running over it started nothing. On the tile it is on or, half
 * way through a step, the one it is walking onto; never one not on show.
 */
bool8 VisibleWild_StepOnto(void)
{
    struct ObjectEvent *player = &gObjectEvents[gPlayerAvatar.objectEventId];
    bool8 surfing = TestPlayerAvatarFlags(PLAYER_AVATAR_FLAG_SURFING) != 0;
    s16 px = player->currentCoords.x, py = player->currentCoords.y;
    u32 i;

    if (!VISIBLE_MOST() || sWildEncountersDisabled == TRUE)
        return FALSE;
    for (i = 0; i < VW_MAX; i++)
    {
        struct VisibleWild *v = &sVisible[i];

        if (!v->active || v->vanishing || v->spriteId == VW_NONE || v->water != surfing)
            continue;
        if ((v->x == px && v->y == py) || (v->progress && v->x + v->dx == px && v->y + v->dy == py))
        {
            VisibleStartBattle(v);
            return TRUE;
        }
    }
    return FALSE;
}

/*
 * The sprite is one of these (the voxel world, 3ds_port/src/voxel/
 * voxel_entities.c): one a tile south of the player has its middle inside the
 * player's picture, and taken for an effect drawn over the player it was put
 * at the player's feet, a tile underground, and vanished.
 */
bool8 VisibleWild_IsSprite(u8 spriteId)
{
    u32 i;

    for (i = 0; i < VW_MAX; i++)
        if (sVisible[i].active && sVisible[i].spriteId == spriteId && VisibleSpriteValid(&sVisible[i]))
            return TRUE;
    return FALSE;
}

/*
 * On each new map, whatever decides if wild Pokemon are met there at all,
 * random or visible: a console's port.log then tells a map without them
 * from a setting, a repel or a lock that keeps them away.
 */
static void WildLogMap(void)
{
    static u8 sGroup = 0xFF, sNum = 0xFF;
    u16 headerId;

    if (gSaveBlock1Ptr->location.mapGroup == sGroup && gSaveBlock1Ptr->location.mapNum == sNum)
        return;
    sGroup = gSaveBlock1Ptr->location.mapGroup;
    sNum = gSaveBlock1Ptr->location.mapNum;
    headerId = GetCurrentMapWildMonHeaderId();
    CtrLog_Write(CTR_LOG_GAME, "wild: map %d/%d header %d (land %d water %d) rate %lu%% disabled %d "
                 "repel %u lead lv %d visible %lu (replaces random %d)",
                 sGroup, sNum, headerId == HEADER_NONE ? -1 : headerId,
                 headerId != HEADER_NONE && GetLandMonsInfo(headerId) != NULL,
                 headerId != HEADER_NONE && gWildMonHeaders[headerId].encounterTypes[GetTimeOfDayForEncounters(headerId, WILD_AREA_WATER)].waterMonsInfo != NULL,
                 (unsigned long)EncounterRatePercent(), sWildEncountersDisabled, VarGet(VAR_REPEL_STEP_COUNT),
                 (int)GetMonData(&gPlayerParty[0], MON_DATA_LEVEL), (unsigned long)VISIBLE_MOST(),
                 VISIBLE_REPLACES_RANDOM());
}

void VisibleWild_Update(void)
{
    struct ObjectEvent *player;
    u16 headerId;
    u32 i, percent, most;
    bool8 surfing, idle, settled;

    if (gMain.callback2 == CB2_Overworld)
        WildLogMap();
    most = VISIBLE_MOST();
    if (most == 0)
    {
        for (i = 0; i < VW_MAX; i++)
        {
            if (!sVisible[i].active)
                continue;
            if (gMain.callback2 == CB2_Overworld)
                VisibleRemove(&sVisible[i]);
            else
                VisibleForgetSprite(&sVisible[i]);
            sVisible[i].active = FALSE;
        }
        sVisibleShifted = FALSE;
        return;
    }
    if (gMain.callback2 != CB2_Overworld)
        return;
    sVisibleFrames++;

    /* A battle, a menu, a warp: the sprites went with the field. The
     * records stay; on the same map each gets its sprite back. */
    {
        u32 lost = 0;

        for (i = 0; i < VW_MAX; i++)
        {
            struct VisibleWild *v = &sVisible[i];

            if (v->active && v->spriteId != VW_NONE && !VisibleSpriteValid(v))
            {
                VisibleForgetSprite(v);
                if (v->vanishing)
                    v->active = FALSE;
                else
                    lost++;
            }
        }
        if (lost)
            CtrLog_Write(CTR_LOG_GAME, "visible wild: %lu lost their sprites with the field", (unsigned long)lost);
    }
    if (gSaveBlock1Ptr->location.mapGroup != sVisibleMapGroup || gSaveBlock1Ptr->location.mapNum != sVisibleMapNum)
    {
        if (sVisibleShifted)
        {
            /* Walked into the next map: those still on loaded ground stay. */
            u32 kept = 0, gone = 0;

            for (i = 0; i < VW_MAX; i++)
            {
                if (!sVisible[i].active)
                    continue;
                if (VisibleTileKind(sVisible[i].x, sVisible[i].y, sVisible[i].water))
                {
                    kept++;
                    continue;
                }
                VisibleVanish(&sVisible[i]);
                gone++;
            }
            CtrLog_Write(CTR_LOG_GAME, "visible wild: into map %d/%d, %lu kept, %lu off the loaded ground",
                         gSaveBlock1Ptr->location.mapGroup, gSaveBlock1Ptr->location.mapNum,
                         (unsigned long)kept, (unsigned long)gone);
        }
        else
        {
            /* A warp: another place. */
            VisibleRemoveAll();
            sVisibleSpawnTimer = 30;
        }
        sVisibleMapGroup = gSaveBlock1Ptr->location.mapGroup;
        sVisibleMapNum = gSaveBlock1Ptr->location.mapNum;
    }
    sVisibleShifted = FALSE;

    headerId = GetCurrentMapWildMonHeaderId();
    player = &gObjectEvents[gPlayerAvatar.objectEventId];
    surfing = TestPlayerAvatarFlags(PLAYER_AVATAR_FLAG_SURFING) != 0;
    idle = !ArePlayerFieldControlsLocked() && !ScriptContext_IsEnabled()
        && gPlayerAvatar.tileTransitionState == T_NOT_MOVING;
    settled = !gPaletteFade.active;

    /* Fewer wanted now (the setting lowered): the extra ones vanish. */
    for (i = VW_MAX; i-- > 0 && VisibleCount() > most;)
        if (sVisible[i].active && !sVisible[i].vanishing)
            VisibleVanish(&sVisible[i]);

    if (sVisibleRetry)
        sVisibleRetry--;
    for (i = 0; i < VW_MAX; i++)
    {
        struct VisibleWild *v = &sVisible[i];

        if (!v->active)
            continue;
        if (VW_ABS(v->x - player->currentCoords.x) > VW_FORGET || VW_ABS(v->y - player->currentCoords.y) > VW_FORGET)
        {
            VisibleRemove(v);
            continue;
        }
        if (v->spriteId == VW_NONE)
        {
            /* Back from a battle or a menu: its sprite again, once the
             * screen's fade is over. A failure waits a moment (each try
             * reads the sprite's file). */
            if (!settled || sVisibleRetry || v->vanishing)
                continue;
            if (!VisibleMakeSprite(v, VW_GROW_BACK))
            {
                sVisibleRetry = 30;
                continue;
            }
            CtrLog_Write(CTR_LOG_GAME, "visible wild: species %u back at %d,%d", v->species,
                         v->x - MAP_OFFSET, v->y - MAP_OFFSET);
        }
        if (v->scaleFrames)
        {
            VisibleScaleStep(v);
            if (v->vanishing && v->scaleTime >= v->scaleFrames)
            {
                VisibleRemove(v);
                continue;
            }
        }
        else if (idle)
        {
            bool8 touched = v->idle == 0xFFFF
                || (v->x == player->currentCoords.x && v->y == player->currentCoords.y && !v->progress);

            // It walked into the player: a repel keeps it off, as it keeps random ones.
            if (touched && v->water == surfing && (v->idle != 0xFFFF || IsWildLevelAllowedByRepel(v->level)))
            {
                VisibleStartBattle(v);
                return;
            }
            if (v->idle == 0xFFFF)
                v->idle = 60;
            VisibleMove(v, player->currentCoords.x, player->currentCoords.y, surfing);
            // Often enough to be told from the others at a glance: a shiny
            // one's icon is drawn in the same colours as any other's.
            if (v->shiny && ++v->sparkle >= 40)
            {
                v->sparkle = 0;
                VisibleSparkle(v);
            }
        }
        VisiblePlace(v);
    }

    percent = EncounterRatePercent();
    /* None about for a while where some could be: what holds them back. */
    if (headerId != HEADER_NONE && VisibleCount() == 0)
    {
        if (sVisibleFrames - sVisibleLastOut >= 1200)
        {
            sVisibleLastOut = sVisibleFrames;
            CtrLog_Write(CTR_LOG_GAME, "visible wild: none out (idle %d: locked %d script %d step %d; settled %d "
                         "rate %u%% disabled %d timer %u)", idle, ArePlayerFieldControlsLocked(),
                         ScriptContext_IsEnabled(), gPlayerAvatar.tileTransitionState, settled, (unsigned)percent,
                         sWildEncountersDisabled, sVisibleSpawnTimer);
        }
    }
    else
    {
        sVisibleLastOut = sVisibleFrames;
    }
    if (!idle || !settled || headerId == HEADER_NONE || percent == 0 || sWildEncountersDisabled)
        return;
    if (sVisibleSpawnTimer)
    {
        sVisibleSpawnTimer--;
        return;
    }
    /* One more every two seconds at the NORMAL encounter rate (1/2: every
     * four, 2X: every second), up to the setting's number. */
    sVisibleSpawnTimer = 120 * 100 / percent;
    if (VisibleCount() < most)
        VisibleTrySpawn(headerId);
}
#else
// The GBA build (the 3DS's block above has its own).
static const struct WildPokemonInfo *GetLandMonsInfo(u16 headerId)
{
    return gWildMonHeaders[headerId].encounterTypes[GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND)].landMonsInfo;
}
#endif


bool8 StandardWildEncounter(u16 curMetatileBehavior, u16 prevMetatileBehavior)
{
    u32 headerId;
    enum TimeOfDay timeOfDay;
    struct Roamer *roamer;

    if (sWildEncountersDisabled == TRUE)
        return FALSE;

    headerId = GetCurrentMapWildMonHeaderId();
    if (headerId == HEADER_NONE)
    {
        if ((gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PIKE_ROOM_WILD_MONS || gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PIKE_ROOM_WILD_MONS_HNS))
        {
            headerId = GetBattlePikeWildMonHeaderId();
            timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND);

            if (prevMetatileBehavior != curMetatileBehavior && !AllowWildCheckOnNewMetatile())
                return FALSE;
            else if (WildEncounterCheck(gBattlePikeWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo->encounterRate, FALSE) != TRUE)
                return FALSE;
            else if (TryGenerateWildMon(gBattlePikeWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo, WILD_AREA_LAND, WILD_CHECK_KEEN_EYE) != TRUE)
                return FALSE;
            else if (!TryGenerateBattlePikeWildMon(TRUE))
                return FALSE;

            BattleSetup_StartBattlePikeWildBattle();
            return TRUE;
        }
        if ((gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PYRAMID_FLOOR || gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PYRAMID_FLOOR_HNS))
        {
            headerId = gSaveBlock2Ptr->frontier.curChallengeBattleNum;
            timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND);

            if (prevMetatileBehavior != curMetatileBehavior && !AllowWildCheckOnNewMetatile())
                return FALSE;
            else if (WildEncounterCheck(gBattlePyramidWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo->encounterRate, FALSE) != TRUE)
                return FALSE;
            else if (TryGenerateWildMon(gBattlePyramidWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo, WILD_AREA_LAND, WILD_CHECK_KEEN_EYE) != TRUE)
                return FALSE;

            GenerateBattlePyramidWildMon();
            BattleSetup_StartWildBattle();
            return TRUE;
        }
    }
    else
    {
        if (MetatileBehavior_IsLandWildEncounter(curMetatileBehavior) == TRUE)
        {
            timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND);

            if (GetLandMonsInfo(headerId) == NULL)
                return FALSE;
            else if (prevMetatileBehavior != curMetatileBehavior && !AllowWildCheckOnNewMetatile())
                return FALSE;
            else if (WildEncounterCheck(GetLandMonsInfo(headerId)->encounterRate, FALSE) != TRUE)
                return FALSE;

            if (TryStartRoamerEncounter())
            {
                roamer = &gSaveBlock1Ptr->roamer[gEncounteredRoamerIndex];
                if (!IsWildLevelAllowedByRepel(roamer->level))
                    return FALSE;

                BattleSetup_StartRoamerBattle();
                return TRUE;
            }
            else
            {
#ifdef PLATFORM_3DS
                if (VISIBLE_REPLACES_RANDOM())
                    return FALSE;
#endif
                if (DoMassOutbreakEncounterTest() == TRUE && SetUpMassOutbreakEncounter(WILD_CHECK_REPEL | WILD_CHECK_KEEN_EYE) == TRUE)
                {
                    BattleSetup_StartWildBattle();
                    return TRUE;
                }

                // try a regular wild land encounter
                if (TryGenerateWildMon(GetLandMonsInfo(headerId), WILD_AREA_LAND, WILD_CHECK_REPEL | WILD_CHECK_KEEN_EYE) == TRUE)
                {
                    if (TryDoDoubleWildBattle())
                    {
                        struct Pokemon mon1 = gEnemyParty[0];
                        TryGenerateWildMon(gWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo, WILD_AREA_LAND, WILD_CHECK_KEEN_EYE);
                        gEnemyParty[1] = mon1;
                        BattleSetup_StartDoubleWildBattle();
                    }
                    else
                    {
                        BattleSetup_StartWildBattle();
                    }
                    return TRUE;
                }

                return FALSE;
            }
        }
        else if (MetatileBehavior_IsWaterWildEncounter(curMetatileBehavior) == TRUE
                 || (TestPlayerAvatarFlags(PLAYER_AVATAR_FLAG_SURFING) && MetatileBehavior_IsBridgeOverWater(curMetatileBehavior) == TRUE))
        {
            timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_WATER);

            if (AreLegendariesInSootopolisPreventingEncounters() == TRUE)
                return FALSE;
            else if (gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo == NULL)
                return FALSE;
            else if (prevMetatileBehavior != curMetatileBehavior && !AllowWildCheckOnNewMetatile())
                return FALSE;
            else if (WildEncounterCheck(gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo->encounterRate, FALSE) != TRUE)
                return FALSE;

            if (TryStartRoamerEncounter())
            {
                roamer = &gSaveBlock1Ptr->roamer[gEncounteredRoamerIndex];
                if (!IsWildLevelAllowedByRepel(roamer->level))
                    return FALSE;

                BattleSetup_StartRoamerBattle();
                return TRUE;
            }
            else // try a regular surfing encounter
            {
#ifdef PLATFORM_3DS
                if (VISIBLE_REPLACES_RANDOM())
                    return FALSE;
#endif
                if (TryGenerateWildMon(gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo, WILD_AREA_WATER, WILD_CHECK_REPEL | WILD_CHECK_KEEN_EYE) == TRUE)
                {
                    gIsSurfingEncounter = TRUE;
                    if (TryDoDoubleWildBattle())
                    {
                        struct Pokemon mon1 = gEnemyParty[0];
                        TryGenerateWildMon(gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo, WILD_AREA_WATER, WILD_CHECK_KEEN_EYE);
                        gEnemyParty[1] = mon1;
                        BattleSetup_StartDoubleWildBattle();
                    }
                    else
                    {
                        BattleSetup_StartWildBattle();
                    }
                    return TRUE;
                }

                return FALSE;
            }
        }
    }

    return FALSE;
}

void RockSmashWildEncounter(void)
{
    u32 headerId = GetCurrentMapWildMonHeaderId();
    enum TimeOfDay timeOfDay;

    if (headerId != HEADER_NONE)
    {
        timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_ROCKS);

        const struct WildPokemonInfo *wildPokemonInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].rockSmashMonsInfo;

        if (wildPokemonInfo == NULL)
        {
            gSpecialVar_Result = FALSE;
        }
        else if (WildEncounterCheck(wildPokemonInfo->encounterRate, TRUE) == TRUE
         && TryGenerateWildMon(wildPokemonInfo, WILD_AREA_ROCKS, WILD_CHECK_REPEL | WILD_CHECK_KEEN_EYE) == TRUE)
        {
            if (TryDoDoubleWildBattle())
            {
                struct Pokemon mon1 = gEnemyParty[0];
                TryGenerateWildMon(wildPokemonInfo, WILD_AREA_ROCKS, WILD_CHECK_REPEL | WILD_CHECK_KEEN_EYE);
                gEnemyParty[1] = mon1;
                BattleSetup_StartDoubleWildBattle();
                gSpecialVar_Result = TRUE;
            }
            else {
                BattleSetup_StartWildBattle();
                gSpecialVar_Result = TRUE;
            }
        }
        else
        {
            gSpecialVar_Result = FALSE;
        }
    }
    else
    {
        gSpecialVar_Result = FALSE;
    }
}

bool8 SweetScentWildEncounter(void)
{
    s16 x, y;
    u32 headerId;
    enum TimeOfDay timeOfDay;

    PlayerGetDestCoords(&x, &y);
    headerId = GetCurrentMapWildMonHeaderId();
    if (headerId == HEADER_NONE)
    {
        if ((gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PIKE_ROOM_WILD_MONS || gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PIKE_ROOM_WILD_MONS_HNS))
        {
            headerId = GetBattlePikeWildMonHeaderId();
            timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND);

            if (TryGenerateWildMon(gBattlePikeWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo, WILD_AREA_LAND, 0) != TRUE)
                return FALSE;

            TryGenerateBattlePikeWildMon(FALSE);
            BattleSetup_StartBattlePikeWildBattle();
            return TRUE;
        }
        if ((gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PYRAMID_FLOOR || gMapHeader.mapLayoutId == LAYOUT_BATTLE_FRONTIER_BATTLE_PYRAMID_FLOOR_HNS))
        {
            headerId = gSaveBlock2Ptr->frontier.curChallengeBattleNum;
            timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND);

            if (TryGenerateWildMon(gBattlePyramidWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo, WILD_AREA_LAND, 0) != TRUE)
                return FALSE;

            GenerateBattlePyramidWildMon();
            BattleSetup_StartWildBattle();
            return TRUE;
        }
    }
    else
    {
        if (MetatileBehavior_IsLandWildEncounter(MapGridGetMetatileBehaviorAt(x, y)) == TRUE)
        {
            timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND);

            if (gWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo == NULL)
                return FALSE;

            if (TryStartRoamerEncounter())
            {
                BattleSetup_StartRoamerBattle();
                return TRUE;
            }

            if (DoMassOutbreakEncounterTest() == TRUE)
                SetUpMassOutbreakEncounter(0);
            else
                TryGenerateWildMon(gWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo, WILD_AREA_LAND, 0);

            BattleSetup_StartWildBattle();
            return TRUE;
        }
        else if (MetatileBehavior_IsWaterWildEncounter(MapGridGetMetatileBehaviorAt(x, y)) == TRUE)
        {
            timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_WATER);

            if (AreLegendariesInSootopolisPreventingEncounters() == TRUE)
                return FALSE;
            if (gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo == NULL)
                return FALSE;

            if (TryStartRoamerEncounter())
            {
                BattleSetup_StartRoamerBattle();
                return TRUE;
            }

            TryGenerateWildMon(gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo, WILD_AREA_WATER, 0);
            BattleSetup_StartWildBattle();
            return TRUE;
        }
    }

    return FALSE;
}

bool8 DoesCurrentMapHaveFishingMons(void)
{
    u32 headerId = GetCurrentMapWildMonHeaderId();
    enum TimeOfDay timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_FISHING);

    if (headerId != HEADER_NONE && gWildMonHeaders[headerId].encounterTypes[timeOfDay].fishingMonsInfo != NULL)
        return TRUE;
    else
        return FALSE;
}

void FishingWildEncounter(u8 rod)
{
    u16 species;
    u32 headerId;
    enum TimeOfDay timeOfDay;

    gIsFishingEncounter = TRUE;
    if (CheckFeebas() == TRUE)
    {
        u8 level = ChooseWildMonLevel(&sWildFeebas, 0, WILD_AREA_FISHING);

        species = sWildFeebas.species;
        CreateWildMon(species, level);
    }
    else
    {
        headerId = GetCurrentMapWildMonHeaderId();
        timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_FISHING);
        species = GenerateFishingWildMon(gWildMonHeaders[headerId].encounterTypes[timeOfDay].fishingMonsInfo, rod);
    }

    IncrementGameStat(GAME_STAT_FISHING_ENCOUNTERS);
    SetPokemonAnglerSpecies(species);
    BattleSetup_StartWildBattle();
}

u16 GetLocalWildMon(bool8 *isWaterMon)
{
    u32 headerId;
    enum TimeOfDay timeOfDay;
    const struct WildPokemonInfo *landMonsInfo;
    const struct WildPokemonInfo *waterMonsInfo;

    *isWaterMon = FALSE;
    headerId = GetCurrentMapWildMonHeaderId();
    if (headerId == HEADER_NONE)
        return SPECIES_NONE;

    timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND);
    landMonsInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo;

    timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_WATER);
    waterMonsInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo;

    // Neither
    if (landMonsInfo == NULL && waterMonsInfo == NULL)
        return SPECIES_NONE;
    // Land Pokémon
    else if (landMonsInfo != NULL && waterMonsInfo == NULL)
        return landMonsInfo->wildPokemon[ChooseWildMonIndex_Land()].species;
    // Water Pokémon
    else if (landMonsInfo == NULL && waterMonsInfo != NULL)
    {
        *isWaterMon = TRUE;
        return waterMonsInfo->wildPokemon[ChooseWildMonIndex_Water()].species;
    }
    // Either land or water Pokémon
    if ((Random() % 100) < 80)
    {
        return landMonsInfo->wildPokemon[ChooseWildMonIndex_Land()].species;
    }
    else
    {
        *isWaterMon = TRUE;
        return waterMonsInfo->wildPokemon[ChooseWildMonIndex_Water()].species;
    }
}

u16 GetLocalWaterMon(void)
{
    u32 headerId = GetCurrentMapWildMonHeaderId();
    enum TimeOfDay timeOfDay;

    if (headerId != HEADER_NONE)
    {
        timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_WATER);

        const struct WildPokemonInfo *waterMonsInfo = gWildMonHeaders[headerId].encounterTypes[timeOfDay].waterMonsInfo;

        if (waterMonsInfo)
            return waterMonsInfo->wildPokemon[ChooseWildMonIndex_Water()].species;
    }
    return SPECIES_NONE;
}

bool8 UpdateRepelCounter(void)
{
    u16 repelLureVar = VarGet(VAR_REPEL_STEP_COUNT);
    u16 steps = REPEL_LURE_STEPS(repelLureVar);
    bool32 isLure = IS_LAST_USED_LURE(repelLureVar);

    if (InBattlePike() || CurrentBattlePyramidLocation() != PYRAMID_LOCATION_NONE)
        return FALSE;
    if (InUnionRoom() == TRUE)
        return FALSE;

    if (steps != 0)
    {
        steps--;
        if (!isLure)
        {
            VarSet(VAR_REPEL_STEP_COUNT, steps);
            if (steps == 0)
            {
                ScriptContext_SetupScript(EventScript_SprayWoreOff);
                return TRUE;
            }
        }
        else
        {
            VarSet(VAR_REPEL_STEP_COUNT, steps | REPEL_LURE_MASK);
            if (steps == 0)
            {
                ScriptContext_SetupScript(EventScript_SprayWoreOff);
                return TRUE;
            }
        }

    }
    return FALSE;
}

static bool8 IsWildLevelAllowedByRepel(u8 wildLevel)
{
    u8 i;

    if (!REPEL_STEP_COUNT)
        return TRUE;

    for (i = 0; i < PARTY_SIZE; i++)
    {
        if (I_REPEL_INCLUDE_FAINTED == GEN_1 || I_REPEL_INCLUDE_FAINTED >= GEN_6 || GetMonData(&gPlayerParty[i], MON_DATA_HP))
        {
            if (!GetMonData(&gPlayerParty[i], MON_DATA_IS_EGG))
                return wildLevel >= GetMonData(&gPlayerParty[i], MON_DATA_LEVEL);
        }
    }

    return FALSE;
}

static bool8 IsAbilityAllowingEncounter(u8 level)
{
    enum Ability ability;

    if (GetMonData(&gPlayerParty[0], MON_DATA_SANITY_IS_EGG))
        return TRUE;

    ability = GetMonAbility(&gPlayerParty[0]);
    if (ability == ABILITY_KEEN_EYE || ability == ABILITY_INTIMIDATE)
    {
        u8 playerMonLevel = GetMonData(&gPlayerParty[0], MON_DATA_LEVEL);
        if (playerMonLevel > 5 && level <= playerMonLevel - 5 && !(Random() % 2))
            return FALSE;
    }

    return TRUE;
}

static bool8 TryGetRandomWildMonIndexByType(const struct WildPokemon *wildMon, enum Type type, u8 numMon, u8 *monIndex)
{
    u8 validIndexes[numMon]; // variable length array, an interesting feature
    u8 i, validMonCount;

    for (i = 0; i < numMon; i++)
        validIndexes[i] = 0;

    for (validMonCount = 0, i = 0; i < numMon; i++)
    {
        if (GetSpeciesType(wildMon[i].species, 0) == type || GetSpeciesType(wildMon[i].species, 1) == type)
            validIndexes[validMonCount++] = i;
    }

    if (validMonCount == 0 || validMonCount == numMon)
        return FALSE;

    *monIndex = validIndexes[Random() % validMonCount];
    return TRUE;
}

#if IS_HNS
#define HOENN_DEX_START SPECIES_TREECKO
#define HOENN_DEX_END   386

static bool8 TryGetHoennSoundWildMonIndex(const struct WildPokemon *wildMon, u8 numMon, u8 *monIndex)
{
    u8 validIndexes[12];
    u8 i, validMonCount;

    if (!IsHoennSoundPlaying())
        return FALSE;
    if (Random() % 10 != 0)
        return FALSE;

    for (validMonCount = 0, i = 0; i < numMon; i++)
    {
        u16 species = wildMon[i].species;
        if (species >= HOENN_DEX_START && species <= HOENN_DEX_END)
            validIndexes[validMonCount++] = i;
    }

    if (validMonCount == 0 || validMonCount == numMon)
        return FALSE;

    *monIndex = validIndexes[Random() % validMonCount];
    return TRUE;
}
#endif

#include "data.h"

static u8 GetMaxLevelOfSpeciesInWildTable(const struct WildPokemon *wildMon, u16 species, enum WildPokemonArea area)
{
    u8 i, maxLevel = 0, numMon = 0;

    switch (area)
    {
    case WILD_AREA_LAND:
        numMon = LAND_WILD_COUNT;
        break;
    case WILD_AREA_WATER:
        numMon = WATER_WILD_COUNT;
        break;
    case WILD_AREA_ROCKS:
        numMon = ROCK_WILD_COUNT;
        break;
    default:
    case WILD_AREA_FISHING:
    case WILD_AREA_HIDDEN:
        break;
    }

    for (i = 0; i < numMon; i++)
    {
        if (wildMon[i].species == species && wildMon[i].maxLevel > maxLevel)
            maxLevel = wildMon[i].maxLevel;
    }

    return maxLevel;
}

#ifdef BUGFIX
static bool8 TryGetAbilityInfluencedWildMonIndex(const struct WildPokemon *wildMon, enum Type type, enum Ability ability, u8 *monIndex, u32 size)
#else
static bool8 TryGetAbilityInfluencedWildMonIndex(const struct WildPokemon *wildMon, enum Type type, enum Ability ability, u8 *monIndex)
#endif
{
    if (GetMonData(&gPlayerParty[0], MON_DATA_SANITY_IS_EGG))
        return FALSE;
    else if (GetMonAbility(&gPlayerParty[0]) != ability)
        return FALSE;
    else if (Random() % 2 != 0)
        return FALSE;

#ifdef BUGFIX
    return TryGetRandomWildMonIndexByType(wildMon, type, size, monIndex);
#else
    return TryGetRandomWildMonIndexByType(wildMon, type, LAND_WILD_COUNT, monIndex);
#endif
}

static void ApplyFluteEncounterRateMod(u32 *encRate)
{
    if (FlagGet(FLAG_SYS_ENC_UP_ITEM) == TRUE)
        *encRate += *encRate / 2;
    else if (FlagGet(FLAG_SYS_ENC_DOWN_ITEM) == TRUE)
        *encRate = *encRate / 2;
}

static void ApplyCleanseTagEncounterRateMod(u32 *encRate)
{
    if (GetMonData(&gPlayerParty[0], MON_DATA_HELD_ITEM) == ITEM_CLEANSE_TAG)
        *encRate = *encRate * 2 / 3;
}

bool8 TryDoDoubleWildBattle(void)
{
    if (GetSafariZoneFlag()
      || (B_DOUBLE_WILD_REQUIRE_2_MONS == TRUE && GetMonsStateToDoubles() != PLAYER_HAS_TWO_USABLE_MONS))
        return FALSE;
    if (FollowerNPCIsBattlePartner() && FNPC_FLAG_PARTNER_WILD_BATTLES != 0
     && (FNPC_FLAG_PARTNER_WILD_BATTLES == FNPC_ALWAYS || FlagGet(FNPC_FLAG_PARTNER_WILD_BATTLES)) && FNPC_NPC_FOLLOWER_WILD_BATTLE_VS_2 == TRUE)
        return TRUE;
    else if (B_FLAG_FORCE_DOUBLE_WILD != 0 && FlagGet(B_FLAG_FORCE_DOUBLE_WILD))
        return TRUE;
    else if (B_DOUBLE_WILD_CHANCE != 0 && ((Random() % 100) + 1 <= B_DOUBLE_WILD_CHANCE))
        return TRUE;
    return FALSE;
}

bool8 StandardWildEncounter_Debug(void)
{
    u32 headerId = GetCurrentMapWildMonHeaderId();
    enum TimeOfDay timeOfDay = GetTimeOfDayForEncounters(headerId, WILD_AREA_LAND);

    if (TryGenerateWildMon(gWildMonHeaders[headerId].encounterTypes[timeOfDay].landMonsInfo, WILD_AREA_LAND, 0) != TRUE)
        return FALSE;

    DoStandardWildBattle_Debug();
    return TRUE;
}

u32 ChooseHiddenMonIndex(void)
{
    #ifdef ENCOUNTER_CHANCE_HIDDEN_MONS_TOTAL
        u8 rand = Random() % ENCOUNTER_CHANCE_HIDDEN_MONS_TOTAL;

        if (rand < ENCOUNTER_CHANCE_HIDDEN_MONS_SLOT_0)
            return 0;
        else if (rand >= ENCOUNTER_CHANCE_HIDDEN_MONS_SLOT_0 && rand < ENCOUNTER_CHANCE_HIDDEN_MONS_SLOT_1)
            return 1;
        else
            return 2;
    #else
        return 0xFF;
    #endif
}

bool32 MapHasNoEncounterData(void)
{
    return (GetCurrentMapWildMonHeaderId() == HEADER_NONE);
}
