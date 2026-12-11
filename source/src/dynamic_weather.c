/*
 * Dynamic weather (3DS port, ENHANCEMENTS > DYNAMIC WEATHER): the sky of
 * Johto's and Kanto's towns and routes changes with the hours and the
 * seasons instead of staying as the map was drawn.
 *
 * Each area belongs to a zone (a few neighbouring maps that share a sky, so
 * walking from one route to the next does not flip the weather) with a
 * climate (include/dynamic_weather_climate.h). The weather is worked out,
 * never stored: from the trainer ID, the zone, the day and the 3-hour slot
 * of the game's clock, and the month of the console's date. Coming back in
 * the same slot finds the same weather; the next slot may bring rain in,
 * and on the map you stand on the change comes in as the game's own
 * weather changes do (the minute check from overworld.c).
 *
 * Fixed as they are: indoors, caves and underwater (not in the table), and
 * the places whose weather is part of the story or the scenery - Lake of
 * Rage's storm, the Olivine story's rain (until it clears), the Tin Tower
 * roof, Mt. Silver's snowfields and summit, the forests' shade, Bellchime
 * Trail's leaves, the rooftops, and everything outside Johto and Kanto.
 * Route 17 and, after their story, Olivine, its harbour, Routes 40 and 41
 * and Cianwood follow their zone as rainy places (sOwnWeatherMaps). A
 * script's setweather on any map wins until the next map is entered.
 *
 * In battle the game's own rule stands (battle_util.c): rain, downpour and
 * thunderstorm bring rain, snow brings snow, fog and clouds nothing.
 */
#include "global.h"
#include "dynamic_weather.h"
#include "dynamic_weather_climate.h"
#include "field_weather.h"
#include "palette.h"
#include "constants/rgb.h"
#include "map_tour.h"
#include "rtc.h"
#include "script.h"
#include "siirtc.h"
#include "constants/battle.h"
#include "constants/map_types.h"
#include "constants/maps.h"
#include "constants/vars.h"
#include "event_data.h"
#include "constants/weather.h"
#ifdef PLATFORM_3DS
#include <time.h>
#include "3ds_extras.h"
#include "3ds_daynight.h"
#include "3ds_log.h"
#endif

enum
{
    ZONE_NONE,
    ZONE_JOHTO_SOUTHEAST,   // New Bark, Cherrygrove and the routes by the sea
    ZONE_JOHTO_CENTRAL,     // Violet to Goldenrod, Azalea, Ecruteak
    ZONE_JOHTO_WEST,        // Routes 47 and 48, the Safari Zone
    ZONE_JOHTO_NORTH,       // Mahogany, Lake of Rage, Blackthorn
    ZONE_JOHTO_SILVER,      // Route 28, Mt. Silver's foot
    ZONE_KANTO_WEST,        // Pallet to Pewter
    ZONE_KANTO_PLATEAU,     // Route 23, the Indigo Plateau
    ZONE_KANTO_MT_MOON,
    ZONE_KANTO_NORTHEAST,   // Cerulean, Lavender and the routes round them
    ZONE_KANTO_CENTRAL,     // Saffron, Celadon
    ZONE_KANTO_SOUTH,       // Vermilion, Fuchsia and the coast
    ZONE_KANTO_SEA,         // Routes 19 to 21, Cinnabar
    ZONE_COUNT,
};

enum { SKY_REGION_JOHTO, SKY_REGION_KANTO };

static const struct { u8 climate, region; } sZones[ZONE_COUNT] =
{
    [ZONE_JOHTO_SOUTHEAST] = {CLIMATE_COASTAL,  SKY_REGION_JOHTO},
    [ZONE_JOHTO_CENTRAL]   = {CLIMATE_LOWLAND,  SKY_REGION_JOHTO},
    [ZONE_JOHTO_WEST]      = {CLIMATE_COASTAL,  SKY_REGION_JOHTO},
    [ZONE_JOHTO_NORTH]     = {CLIMATE_NORTH,    SKY_REGION_JOHTO},
    [ZONE_JOHTO_SILVER]    = {CLIMATE_MOUNTAIN, SKY_REGION_JOHTO},
    [ZONE_KANTO_WEST]      = {CLIMATE_LOWLAND,  SKY_REGION_KANTO},
    [ZONE_KANTO_PLATEAU]   = {CLIMATE_MOUNTAIN, SKY_REGION_KANTO},
    [ZONE_KANTO_MT_MOON]   = {CLIMATE_MOUNTAIN, SKY_REGION_KANTO},
    [ZONE_KANTO_NORTHEAST] = {CLIMATE_LOWLAND,  SKY_REGION_KANTO},
    [ZONE_KANTO_CENTRAL]   = {CLIMATE_LOWLAND,  SKY_REGION_KANTO},
    [ZONE_KANTO_SOUTH]     = {CLIMATE_COASTAL,  SKY_REGION_KANTO},
    [ZONE_KANTO_SEA]       = {CLIMATE_COASTAL,  SKY_REGION_KANTO},
};

static const struct { u16 map; u8 zone; } sMapZones[] =
{
    {MAP_NEW_BARK_TOWN_HNS,                 ZONE_JOHTO_SOUTHEAST},
    {MAP_ROUTE29_HNS,                       ZONE_JOHTO_SOUTHEAST},
    {MAP_CHERRYGROVE_CITY_HNS,              ZONE_JOHTO_SOUTHEAST},
    {MAP_ROUTE27_HNS,                       ZONE_JOHTO_SOUTHEAST},
    {MAP_ROUTE26_HNS,                       ZONE_JOHTO_SOUTHEAST},
    {MAP_ROUTE26NORTH_HNS,                  ZONE_JOHTO_SOUTHEAST},

    {MAP_ROUTE30_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE31_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_VIOLET_CITY_HNS,                   ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE32_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_RUINS_OF_ALPH_OUTSIDE_HNS,         ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE33_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_AZALEA_TOWN_HNS,                   ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE34_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_GOLDENROD_CITY_HNS,                ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE35_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_NATIONAL_PARK_NORMAL_HNS,          ZONE_JOHTO_CENTRAL},
    {MAP_NATIONAL_PARK_BUG_CONTEST_HNS,     ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE36_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE37_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_ECRUTEAK_CITY_HNS,                 ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE38_HNS,                       ZONE_JOHTO_CENTRAL},
    {MAP_ROUTE39_HNS,                       ZONE_JOHTO_CENTRAL},

    {MAP_ROUTE47_HNS,                       ZONE_JOHTO_WEST},
    {MAP_ROUTE48_HNS,                       ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE_GATE_HNS,              ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE_ENTERANCE_HNS,         ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE1_HNS,                  ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE2_HNS,                  ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE3_HNS,                  ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE_LOW_LEFT_HNS,          ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE_LOW_MID_HNS,           ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE_LOW_RIGHT_HNS,         ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE_TOP_LEFT_HNS,          ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE_TOP_MID_HNS,           ZONE_JOHTO_WEST},
    {MAP_SAFARI_ZONE_TOP_RIGHT_HNS,         ZONE_JOHTO_WEST},

    {MAP_ROUTE42_HNS,                       ZONE_JOHTO_NORTH},
    {MAP_MAHOGANYTOWN_HNS,                  ZONE_JOHTO_NORTH},
    {MAP_ROUTE43_HNS,                       ZONE_JOHTO_NORTH},
    {MAP_LAKE_OF_RAGE_LOW_TIDE_HNS,         ZONE_JOHTO_NORTH},
    {MAP_ROUTE44_HNS,                       ZONE_JOHTO_NORTH},
    {MAP_BLACKTHORN_CITY_HNS,               ZONE_JOHTO_NORTH},
    {MAP_ROUTE45_HNS,                       ZONE_JOHTO_NORTH},
    {MAP_ROUTE46_HNS,                       ZONE_JOHTO_NORTH},

    {MAP_ROUTE28_HNS,                       ZONE_JOHTO_SILVER},
    {MAP_MT_SILVER_OUTSIDE_HNS,             ZONE_JOHTO_SILVER},
    {MAP_MT_SILVER_MOUNTAIN_SIDE_HNS,       ZONE_JOHTO_SILVER},

    {MAP_PALLET_TOWN_HNS,                   ZONE_KANTO_WEST},
    {MAP_ROUTE1_HNS,                        ZONE_KANTO_WEST},
    {MAP_VIRIDIAN_CITY_HNS,                 ZONE_KANTO_WEST},
    {MAP_ROUTE2_HNS,                        ZONE_KANTO_WEST},
    {MAP_ROUTE22_HNS,                       ZONE_KANTO_WEST},
    {MAP_PEWTER_CITY_HNS,                   ZONE_KANTO_WEST},
    {MAP_ROUTE3_HNS,                        ZONE_KANTO_WEST},

    {MAP_ROUTE23_HNS,                       ZONE_KANTO_PLATEAU},
    {MAP_INDIGO_PLATEAU_HNS,                ZONE_KANTO_PLATEAU},

    {MAP_MT_MOON_OUTSIDE_HNS,               ZONE_KANTO_MT_MOON},
    {MAP_ROUTE4_HNS,                        ZONE_KANTO_MT_MOON},

    {MAP_CERULEAN_CITY_HNS,                 ZONE_KANTO_NORTHEAST},
    {MAP_ROUTE24_HNS,                       ZONE_KANTO_NORTHEAST},
    {MAP_ROUTE25_HNS,                       ZONE_KANTO_NORTHEAST},
    {MAP_ROUTE5_HNS,                        ZONE_KANTO_NORTHEAST},
    {MAP_ROUTE9_HNS,                        ZONE_KANTO_NORTHEAST},
    {MAP_ROUTE10_HNS,                       ZONE_KANTO_NORTHEAST},
    {MAP_LAVENDER_TOWN_HNS,                 ZONE_KANTO_NORTHEAST},
    {MAP_ROUTE8_HNS,                        ZONE_KANTO_NORTHEAST},

    {MAP_SAFFRON_CITY_HNS,                  ZONE_KANTO_CENTRAL},
    {MAP_ROUTE6_HNS,                        ZONE_KANTO_CENTRAL},
    {MAP_ROUTE7_HNS,                        ZONE_KANTO_CENTRAL},
    {MAP_CELADON_CITY_HNS,                  ZONE_KANTO_CENTRAL},
    {MAP_ROUTE16_HNS,                       ZONE_KANTO_CENTRAL},

    {MAP_VERMILION_CITY_HNS,                ZONE_KANTO_SOUTH},
    {MAP_VERMILION_CITY_PORT_OUTSIDE_HNS,   ZONE_KANTO_SOUTH},
    {MAP_ROUTE11_HNS,                       ZONE_KANTO_SOUTH},
    {MAP_ROUTE12_HNS,                       ZONE_KANTO_SOUTH},
    {MAP_ROUTE13_HNS,                       ZONE_KANTO_SOUTH},
    {MAP_ROUTE14_HNS,                       ZONE_KANTO_SOUTH},
    {MAP_ROUTE15_HNS,                       ZONE_KANTO_SOUTH},
    {MAP_FUCHSIA_CITY_HNS,                  ZONE_KANTO_SOUTH},
    {MAP_FUCHSIA_CITY_SAFARI_ZONE_BEACH_HNS,    ZONE_KANTO_SOUTH},
    {MAP_FUCHSIA_CITY_SAFARI_ZONE_BRUSH_HNS,    ZONE_KANTO_SOUTH},
    {MAP_FUCHSIA_CITY_SAFARI_ZONE_MOUNTAIN_HNS, ZONE_KANTO_SOUTH},
    {MAP_ROUTE18_HNS,                       ZONE_KANTO_SOUTH},

    {MAP_ROUTE19_HNS,                       ZONE_KANTO_SEA},
    {MAP_ROUTE20_HNS,                       ZONE_KANTO_SEA},
    {MAP_ROUTE21_HNS,                       ZONE_KANTO_SEA},
    {MAP_CINNABAR_ISLAND_HNS,               ZONE_KANTO_SEA},
};

/*
 * Places the game drew with weather of their own that now follow their
 * zone's sky, raining about twice as often as next door (ZONE_WET).
 * Route 17 is drawn rainy all the time. Olivine, its harbour, Route 40,
 * Route 41 and Cianwood keep the story's rain until Olivine's story clears
 * it (VAR_OLIVINE_CITY_STATE 5, OlivineCity_MapScript_ClearWeather's
 * setweather WEATHER_NONE), and are rainy places of their zone after.
 */
#define ZONE_WET  0x80  // with a zone: rains about twice as often
#define ZONE_MASK 0x7F

enum { PLACE_WET, PLACE_OLIVINE_STORY };

static const struct { u16 map; u8 zone; u8 kind; } sOwnWeatherMaps[] =
{
    {MAP_ROUTE17_HNS,                       ZONE_KANTO_SOUTH, PLACE_WET},
    {MAP_OLIVINE_CITY_HNS,                  ZONE_JOHTO_WEST,  PLACE_OLIVINE_STORY},
    {MAP_OLIVINE_CITY_PORT_OUTSIDE_HNS,     ZONE_JOHTO_WEST,  PLACE_OLIVINE_STORY},
    {MAP_ROUTE40_HNS,                       ZONE_JOHTO_WEST,  PLACE_OLIVINE_STORY},
    {MAP_ROUTE41_HNS,                       ZONE_JOHTO_WEST,  PLACE_OLIVINE_STORY},
    {MAP_CIANWOOD_CITY_HNS,                 ZONE_JOHTO_WEST,  PLACE_OLIVINE_STORY},
};

static const u8 sSkyWeather[SKY_COUNT] =
{
    [SKY_CLEAR]    = WEATHER_NONE,
    /* The game's cloud weather only draws reflections placed for Hoenn's
     * Route 120: partly cloudy looks clear. Overcast is the visible cloud. */
    [SKY_CLOUDS]   = WEATHER_NONE,
    [SKY_OVERCAST] = WEATHER_SHADE,
    [SKY_FOG]      = WEATHER_FOG_HORIZONTAL,
    [SKY_RAIN]     = WEATHER_RAIN,
    [SKY_DOWNPOUR] = WEATHER_DOWNPOUR,
    [SKY_THUNDER]  = WEATHER_RAIN_THUNDERSTORM,
    [SKY_SNOW]     = WEATHER_SNOW,
};

#define NO_PICK 0xFF

static u8 sLastPick = NO_PICK;  // what this map was given; a script's own weather differs
static u8 sLastHour = 0xFF;
static u16 sWraps;              // a fast clock's midnights within one real day
static s16 sWrapDay;

#ifdef PLATFORM_3DS
u8 CtrTour_Weather(void);
u8 CtrTour_Sky(void);
#endif

/* The map tour's pictures keep a clear sky, unless it asks for this
 * (weather=1 in tour.txt). */
static bool32 TourBlocks(void)
{
#ifdef PLATFORM_3DS
    return MapTour_Active() && !CtrTour_Weather();
#else
    return MapTour_Active();
#endif
}

bool32 DynamicWeather_TourShows(void)
{
    return MapTour_Active() && !TourBlocks();
}

static bool32 Enabled(void)
{
#ifdef PLATFORM_3DS
    return CtrExtras_Get("dynamic_weather") != 0 && !TourBlocks();
#else
    return FALSE;
#endif
}

static u32 ZoneOfCurrentMap(void)
{
    u16 map = (gSaveBlock1Ptr->location.mapGroup << 8) | gSaveBlock1Ptr->location.mapNum;
    u32 i;

    for (i = 0; i < ARRAY_COUNT(sOwnWeatherMaps); i++)
    {
        if (sOwnWeatherMaps[i].map != map)
            continue;
        if (sOwnWeatherMaps[i].kind == PLACE_OLIVINE_STORY && VarGet(VAR_OLIVINE_CITY_STATE) < 5)
            return ZONE_NONE;
        return sOwnWeatherMaps[i].zone | ZONE_WET;
    }
    /* Otherwise only as drawn clear: a map drawn with weather keeps it. */
    if (gMapHeader.weather != WEATHER_NONE && gMapHeader.weather != WEATHER_SUNNY
     && gMapHeader.weather != WEATHER_SUNNY_CLOUDS)
        return ZONE_NONE;
    for (i = 0; i < ARRAY_COUNT(sMapZones); i++)
        if (sMapZones[i].map == map)
            return sMapZones[i].zone;
    return ZONE_NONE;
}

static u32 Mix(u32 x)
{
    x ^= x >> 16;
    x *= 0x7FEB352D;
    x ^= x >> 15;
    x *= 0x846CA68B;
    x ^= x >> 16;
    return x;
}

/* The game clock's hour (the 3DS's clock speed included) and a day number
 * that moves on at each of its midnights. */
static u32 sMinute;  // of the hour GetClock last read

static void GetClock(u32 *day, u32 *hour)
{
    RtcCalcLocalTime();
    *hour = gLocalTime.hours;
    sMinute = gLocalTime.minutes;
    *day = (u16)gLocalTime.days;
#ifdef PLATFORM_3DS
    {
        unsigned seconds, rate;

        if (CtrDayNight_Time(&seconds, &rate))
        {
            *hour = seconds / 3600 % 24;
            sMinute = seconds / 60 % 60;
            if (sWrapDay != gLocalTime.days)
            {
                sWrapDay = gLocalTime.days;
                sWraps = 0;
            }
            else if (rate > 1 && sLastHour != 0xFF && *hour < sLastHour)
            {
                sWraps++;
            }
            sLastHour = *hour;
            /* A fast clock's days numbered apart from the real ones. */
            if (rate > 1)
                *day = (u16)gLocalTime.days * 97u + sWraps;
        }
    }
#endif
}

/* The season: the console's own date. (The game's RTC is HnS's fake clock,
 * which starts on its own date.) */
static u32 CurrentMonth(void)
{
    u32 month;
#ifdef PLATFORM_3DS
    time_t now = time(NULL);
    struct tm local;

    month = localtime_r(&now, &local) ? (u32)local.tm_mon + 1 : 0;
#else
    struct SiiRtcInfo rtc;

    RtcGetInfo(&rtc);
    month = ConvertBcdToBinary(rtc.month);
#endif
    return month >= 1 && month <= 12 ? month : 6;
}

/* The kind of sky (SKY_*) in a zone on a day at an hour. */
static u32 SkyAt(u32 zone, u32 day, u32 hour, u32 month)
{
    u32 seed, dayRoll, slotRoll, kindRoll, wet = (zone & ZONE_WET) != 0;

    /* A wet place rolls its zone's dice: it rains there whenever it rains
     * next door, and more besides. */
    zone &= ZONE_MASK;

#ifdef PLATFORM_3DS
    // The tour's sky= (a check of how each kind looks).
    if (CtrTour_Sky() >= 1 && CtrTour_Sky() <= SKY_COUNT)
        return CtrTour_Sky() - 1;
    // FORCE WEATHER (hns730, debug.txt only; 3ds_extras.c).
    if (CtrExtras_Get("force_weather") >= 1 && CtrExtras_Get("force_weather") <= SKY_COUNT)
        return CtrExtras_Get("force_weather") - 1;
#endif
    seed = T1_READ_32(gSaveBlock2Ptr->playerTrainerId);
    dayRoll = Mix(seed ^ Mix(day * 2 + sZones[zone].region + 0x51ED)) % 1000;
    slotRoll = Mix(seed ^ Mix((day * 8 + hour / 3) * 16 + zone)) % 1000;
    kindRoll = Mix(slotRoll ^ Mix(seed + day * 8 + hour / 3 + zone * 0x10001)) % 1000;
    return Climate_Pick(sZones[zone].climate, month, hour, dayRoll, slotRoll, kindRoll, wet);
}

/*
 * Weather a move left in battle (src/battle_util.c, TryChangeBattleWeather):
 * Rain Dance, Sunny Day, Hail or Snowscape, by either side, still up when
 * the battle ends, carries on over the zone the battle was in for a couple
 * of minutes of real time, then the zone's own weather comes back (the
 * minute check). Not saved; story and fixed weather keep theirs; the lying
 * snow takes no account of it.
 */
#define AFTER_BATTLE_SECONDS 120
#define NO_MOVE_WEATHER 0xFF

static u8 sBattleMoveWeather = NO_MOVE_WEATHER;  // BATTLE_WEATHER_*
static u8 sAfterBattleZone;
static u8 sAfterBattleWeather;
static u32 sAfterBattleUntil;

static u32 NowSeconds(void)
{
#ifdef PLATFORM_3DS
    return (u32)time(NULL);
#else
    return 0;
#endif
}

static bool32 AfterBattleWeatherOn(u32 zone)
{
    if (sAfterBattleUntil == 0)
        return FALSE;
    if (NowSeconds() >= sAfterBattleUntil)
    {
        sAfterBattleUntil = 0;
        return FALSE;
    }
    return (zone & ZONE_MASK) == sAfterBattleZone;
}

void DynamicWeather_BattleStarted(void)
{
    sBattleMoveWeather = NO_MOVE_WEATHER;
}

void DynamicWeather_MoveSetWeather(u32 battleWeather)
{
    sBattleMoveWeather = battleWeather;
}

void DynamicWeather_BattleEnded(u32 battleWeatherFlags)
{
    u32 zone, flags;
    u8 weather;

    switch (sBattleMoveWeather)
    {
    case BATTLE_WEATHER_RAIN:
        flags = B_WEATHER_RAIN, weather = WEATHER_RAIN;
        break;
    case BATTLE_WEATHER_SUN:
        flags = B_WEATHER_SUN, weather = WEATHER_NONE;
        break;
    case BATTLE_WEATHER_HAIL:
    case BATTLE_WEATHER_SNOW:
        flags = B_WEATHER_ICY_ANY, weather = WEATHER_SNOW;
        break;
    default:
        return;
    }
    sBattleMoveWeather = NO_MOVE_WEATHER;
    if (!(battleWeatherFlags & flags) || !Enabled() || NowSeconds() == 0)
        return;
    if ((zone = ZoneOfCurrentMap()) == ZONE_NONE)
        return;
    sAfterBattleZone = zone & ZONE_MASK;
    sAfterBattleWeather = weather;
    sAfterBattleUntil = NowSeconds() + AFTER_BATTLE_SECONDS;
    // The field comes back with it (overworld.c resumes the saved weather).
    sLastPick = weather;
    SetSavedWeather(weather);
#ifdef PLATFORM_3DS
    CtrLog_Write(CTR_LOG_GAME, "WEATHER after battle: %u over zone %u for %u s", weather, sAfterBattleZone, AFTER_BATTLE_SECONDS);
#endif
}

static u32 PickForZone(u32 zone)
{
    u32 day, hour;

    if (AfterBattleWeatherOn(zone))
        return sAfterBattleWeather;

    GetClock(&day, &hour);
    return sSkyWeather[SkyAt(zone, day, hour, CurrentMonth())];
}

/*
 * Snow cover: lying snow builds up while it snows and melts after, worked
 * out like the weather from the slots before this one (nothing stored).
 * Depth 0-24: a 3-hour slot of snow adds 8 (a light cover after the first
 * couple of hours, full after a snowy day); a dry slot melts 1 up north and
 * on the mountains in winter, 3 in the lowlands' winter, 8 otherwise, rain
 * twice that. Shown in 9 levels, 0 (none) to 8 (white over).
 */
#define SNOW_DEPTH_MAX 24
#define SNOW_LOOK_BACK 24   // slots: three days

static u8 sSnowLevel;
static bool8 sSnowValid;

#ifdef PLATFORM_3DS
u8 CtrTour_SnowLevel(void);
void CtrFieldmap_ReloadSnowPalettes(void);
#endif

static u32 SnowMelt(u32 climate, u32 month, u32 sky)
{
    bool32 winter = month == 12 || month <= 2;
    bool32 cold = winter || month == 11 || month == 3;
    u32 melt;

    if ((climate == CLIMATE_NORTH || climate == CLIMATE_MOUNTAIN) && cold)
        melt = 1;
    else if (winter)
        melt = 3;
    else
        melt = 8;
    if (sky == SKY_RAIN || sky == SKY_DOWNPOUR || sky == SKY_THUNDER)
        melt *= 2;
    return melt;
}

static u32 SnowLevelForZone(u32 zone)
{
    u32 day, hour, month, slot, i, sky;
    s32 depth = 0, now;

    if (zone == ZONE_NONE)
        return 0;
#ifdef PLATFORM_3DS
    // The tour's snow= (a check of each level).
    if (CtrTour_SnowLevel() != 0)
        return CtrTour_SnowLevel() - 1;
#endif
    GetClock(&day, &hour);
    month = CurrentMonth();
    slot = day * 8 + hour / 3;
    for (i = SNOW_LOOK_BACK; i > 0; i--)
    {
        u32 s = slot - i;

        if (s > slot)  // before the first day
            continue;
        sky = SkyAt(zone, s / 8, (s % 8) * 3 + 1, month);
        if (sky == SKY_SNOW)
            depth += 8;
        else
            depth -= SnowMelt(sZones[zone & ZONE_MASK].climate, month, sky);
        depth = depth < 0 ? 0 : depth > SNOW_DEPTH_MAX ? SNOW_DEPTH_MAX : depth;
    }
    /* This slot so far: the minutes gone of its 180. */
    sky = SkyAt(zone, day, hour, month);
    {
        s32 into = (hour % 3) * 60 + sMinute;
        s32 change = sky == SKY_SNOW ? 8 : -(s32)SnowMelt(sZones[zone & ZONE_MASK].climate, month, sky);

        now = depth + change * into / 180;
    }
    now = now < 0 ? 0 : now > SNOW_DEPTH_MAX ? SNOW_DEPTH_MAX : now;
    return (now + 2) / 3;
}

static u32 CurrentSnowLevel(void)
{
    if (!Enabled())
        return 0;
    return SnowLevelForZone(ZoneOfCurrentMap());
}

/* The level the field's palettes are drawn with (fieldmap.c). */
u32 DynamicWeather_SnowLevel(void)
{
    if (!sSnowValid)
    {
        sSnowLevel = CurrentSnowLevel();
        sSnowValid = TRUE;
    }
    return sSnowLevel;
}

/*
 * A colour under snow. Grass and leaf greens (yellow-green to HGSS's teal,
 * hue 70-170) go white: their brightest shades first and all the way (the
 * tops of trees and roofs, then the grass), the middle ones part way to a
 * cold blue-grey, the darkest only a little, so trees stay green under their
 * snow. Water, paths, wood, flowers and roofs of other colours stay.
 */
static u16 SnowColour(u16 colour, u32 level)
{
    s32 r5 = colour & 31, g5 = (colour >> 5) & 31, b5 = (colour >> 10) & 31;
    s32 r = (r5 << 3) | (r5 >> 2), g = (g5 << 3) | (g5 >> 2), b = (b5 << 3) | (b5 >> 2);
    s32 lo = r < b ? r : b, d = g - lo, lum, amount, tr, tg, tb;

    if (g < r || g < b || d * 5 < g || d == 0)
        return colour;
    if (6 * (b > r ? b - r : r - b) > 5 * d)  // outside hue 70-170
        return colour;
    lum = (77 * r + 151 * g + 28 * b) >> 8;
    if (lum >= 153)
    {
        s32 k = (lum - 153) * 256 / 77;

        if (k > 256)
            k = 256;
        tr = 222 + (248 - 222) * k / 256;
        tg = 230 + (248 - 230) * k / 256;
        tb = 242 + (255 - 242) * k / 256;
        amount = level * 256 / 5;
        if (amount > 256)
            amount = 256;
    }
    else if (lum >= 107)
    {
        tr = 186, tg = 198, tb = 222;
        amount = 166 * level / 8;
    }
    else
    {
        tr = 70, tg = 86, tb = 96;
        amount = 90 * level / 8;
    }
    r += (tr - r) * amount / 256;
    g += (tg - g) * amount / 256;
    b += (tb - b) * amount / 256;
    return RGB((r * 31 + 127) / 255, (g * 31 + 127) / 255, (b * 31 + 127) / 255);
}

/* count colours of whole 16-colour palettes from the first; colour 0 of
 * each (transparent, or the backdrop) left. */
void DynamicWeather_SnowColours(u16 *colours, u32 count)
{
    u32 level = DynamicWeather_SnowLevel(), i;

    if (level == 0)
        return;
    for (i = 0; i < count; i++)
        if (i % 16 != 0)
            colours[i] = SnowColour(colours[i], level);
}

/* The field redrawn at a new snow level, if it has one. */
static void UpdateSnow(void)
{
    u32 level = CurrentSnowLevel();

    if (sSnowValid && level == sSnowLevel)
        return;
    if (gPaletteFade.active)
        return;
#ifdef PLATFORM_3DS
    CtrLog_Write(CTR_LOG_GAME, "WEATHER snow %u -> %lu", sSnowLevel, (unsigned long)level);
#endif
    sSnowLevel = level;
    sSnowValid = TRUE;
#ifdef PLATFORM_3DS
    CtrFieldmap_ReloadSnowPalettes();
#endif
    ApplyWeatherColorMapIfIdle(gWeatherPtr->colorMapIndex);
}

/* The map's weather as it loads (field_weather_effect.c); the map header's
 * own where dynamic weather does not reach. */
u8 DynamicWeather_ForCurrentMap(u8 headerWeather)
{
    u32 zone;

    sLastPick = NO_PICK;
    /* The palettes this map loads take its snow (fieldmap.c). */
    sSnowLevel = CurrentSnowLevel();
    sSnowValid = TRUE;
    if (!Enabled() || (zone = ZoneOfCurrentMap()) == ZONE_NONE)
        return headerWeather;
    sLastPick = PickForZone(zone);
#ifdef PLATFORM_3DS
    CtrLog_Write(CTR_LOG_GAME, "WEATHER map %u.%u zone %lu month %lu hour %d -> %u snow %u",
                 gSaveBlock1Ptr->location.mapGroup, gSaveBlock1Ptr->location.mapNum,
                 (unsigned long)zone, (unsigned long)CurrentMonth(), gLocalTime.hours, sLastPick, sSnowLevel);
#endif
    return sLastPick;
}

/*
 * A map script's setweather (scrcmd.c). The Olivine story's places clear its
 * rain for good with WEATHER_NONE as each loads; with dynamic weather that
 * hands over to the zone's weather instead.
 */
static bool32 IsOlivineStoryMap(u16 map)
{
    u32 i;

    for (i = 0; i < ARRAY_COUNT(sOwnWeatherMaps); i++)
        if (sOwnWeatherMaps[i].map == map)
            return sOwnWeatherMaps[i].kind == PLACE_OLIVINE_STORY;
    return FALSE;
}

u16 DynamicWeather_ScriptWeather(u16 weather)
{
    u16 map = (gSaveBlock1Ptr->location.mapGroup << 8) | gSaveBlock1Ptr->location.mapNum;

    if (weather == WEATHER_NONE && sLastPick != NO_PICK && Enabled()
     && IsOlivineStoryMap(map) && ZoneOfCurrentMap() != ZONE_NONE)
    {
#ifdef PLATFORM_3DS
        CtrLog_Write(CTR_LOG_GAME, "WEATHER script's clear sky -> %u", sLastPick);
#endif
        return sLastPick;
    }
    return weather;
}

/*
 * Every game minute in the field (overworld.c): the next slot's weather
 * rolls in on the map stood on, and turning the setting off clears it. Only
 * while the player is free to walk, and never over a script's own weather.
 */
void DynamicWeather_MinuteUpdate(void)
{
    u32 zone = ZoneOfCurrentMap();
    u8 want;

    if (zone == ZONE_NONE || ArePlayerFieldControlsLocked() || TourBlocks())
        return;
    UpdateSnow();
    if (sLastPick == NO_PICK)
    {
        /* Loaded from a save on a map that was given its weather before. */
        if (!Enabled())
            return;
        sLastPick = GetSavedWeather();
    }
    if (GetSavedWeather() != sLastPick)
        return;
    want = Enabled() ? PickForZone(zone) : gMapHeader.weather;
    if (want == sLastPick)
        return;
#ifdef PLATFORM_3DS
    CtrLog_Write(CTR_LOG_GAME, "WEATHER change %u -> %u at hour %d", sLastPick, want, gLocalTime.hours);
#endif
    SetSavedWeather(want);
    DoCurrentWeather();
    sLastPick = Enabled() ? want : NO_PICK;
}
