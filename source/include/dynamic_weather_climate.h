#ifndef GUARD_DYNAMIC_WEATHER_CLIMATE_H
#define GUARD_DYNAMIC_WEATHER_CLIMATE_H

/*
 * Dynamic weather's climate (src/dynamic_weather.c): what the sky does in an
 * area at a month and hour, from three dice. Plain C with no game headers,
 * so 3ds_port/scripts/sim_weather.c can run a whole year of it on a PC.
 *
 * Johto and Kanto are modelled on the parts of Japan they come from: dry,
 * clear winters on the Pacific side, the June rainy season, summer
 * afternoon thunderstorms, September typhoons; snow most winters up north
 * (Mahogany, Lake of Rage, Blackthorn) and on the mountains (Mt. Silver,
 * the Indigo Plateau, Mt. Moon), a few snowy days a year in the lowlands;
 * fog only overnight, at dawn and just after sunrise, most of all on the
 * coast in late spring and early summer (sea fog) and inland in autumn.
 *
 * The weather constants are passed in, so this file needs none of them.
 */

enum
{
    CLIMATE_LOWLAND,
    CLIMATE_COASTAL,
    CLIMATE_NORTH,
    CLIMATE_MOUNTAIN,
    CLIMATE_COUNT,
};

enum
{
    SKY_CLEAR,
    SKY_CLOUDS,     // partly cloudy: daytime only, clear at night
    SKY_OVERCAST,   // daytime only, clear at night
    SKY_FOG,
    SKY_RAIN,
    SKY_DOWNPOUR,
    SKY_THUNDER,
    SKY_SNOW,
    SKY_COUNT,
};

/* Chance of rain or snow in a 3-hour slot on an ordinary day, per mille,
 * January to December. */
static const unsigned short sClimatePrecip[CLIMATE_COUNT][12] =
{
    [CLIMATE_LOWLAND]  = { 40,  50,  90, 100, 100, 190, 140, 100, 150, 110,  70,  40},
    [CLIMATE_COASTAL]  = { 50,  60, 100, 110, 110, 200, 150, 110, 170, 120,  80,  50},
    [CLIMATE_NORTH]    = {240, 200, 140, 100,  90, 170, 140, 110, 140, 120, 160, 240},
    [CLIMATE_MOUNTAIN] = {220, 200, 170, 140, 130, 200, 190, 170, 160, 130, 170, 220},
};

/* How much of it falls as snow, per mille. */
static const unsigned short sClimateSnow[CLIMATE_COUNT][12] =
{
    [CLIMATE_LOWLAND]  = {200, 200,  40,   0,   0,   0,   0,   0,   0,   0,   0,  80},
    [CLIMATE_COASTAL]  = {120, 120,  20,   0,   0,   0,   0,   0,   0,   0,   0,  40},
    [CLIMATE_NORTH]    = {950, 950, 600, 100,   0,   0,   0,   0,   0,   0, 300, 800},
    [CLIMATE_MOUNTAIN] = {1000, 1000, 900, 600, 200,  0,   0,   0,   0, 300, 700, 1000},
};

/* How much of the rain is a thunderstorm, per mille (before the hour). */
static const unsigned short sClimateThunder[12] =
    {20, 20, 30, 50, 80, 100, 220, 250, 160, 70, 30, 20};

/* How much of the rest of the rain is a downpour, per mille. */
static const unsigned short sClimateDownpour[12] =
    {60, 60, 80, 80, 100, 250, 150, 150, 300, 120, 80, 60};

/* Chance of fog in a dry slot at its best hour, per mille. */
static const unsigned short sClimateFog[CLIMATE_COUNT][12] =
{
    [CLIMATE_LOWLAND]  = { 40,  50,  70,  70,  60,  60,  50,  50,  80, 110, 110,  60},
    [CLIMATE_COASTAL]  = { 50,  60, 110, 170, 200, 200, 170,  90,  80,  90,  80,  50},
    [CLIMATE_NORTH]    = { 50,  50,  70,  80,  80,  80,  70,  80, 120, 150, 130,  60},
    [CLIMATE_MOUNTAIN] = { 60,  60,  90, 110, 120, 140, 130, 120, 120, 120, 100,  70},
};

/* The day's pattern, shared by a whole region: fair (dry all day),
 * ordinary or wet. Rain comes in spells, as in life, not a fresh coin
 * every three hours. The factors average out to one
 * (55% x 0 + 25% x 1 + 20% x 3.75). */
static inline unsigned Climate_DayFactor(unsigned dayRoll /* 0-999 */)
{
    if (dayRoll < 550)
        return 0;       // per cent
    if (dayRoll < 800)
        return 100;
    return 375;
}

/* Fog's hours: late night, dawn, just after sunrise. Per cent of its best. */
static inline unsigned Climate_FogHour(unsigned hour)
{
    switch (hour)
    {
    case 23: case 0: case 1: case 2: case 3:
        return 50;
    case 4: case 5: case 6:
        return 100;
    case 7: case 8:
        return 60;
    default:
        return 0;
    }
}

/* Thunderstorms build in the afternoon and evening. Per cent. */
static inline unsigned Climate_ThunderHour(unsigned hour)
{
    if (hour >= 13 && hour <= 20)
        return 170;
    if (hour >= 9 && hour <= 12)
        return 80;
    return 50;
}

/*
 * month 1-12, hour 0-23; dayRoll, slotRoll and kindRoll 0-999 (the first
 * the same for the whole region all day, the others the area's own for this
 * 3-hour slot).
 */
/*
 * wet: a place the game drew rainy (Cianwood, Route 41, Olivine's harbour,
 * Route 17) - its zone's weather, but rain about twice as likely,
 * and some even on the zone's dry days. On the same dice it rains there
 * whenever it rains next door.
 */
static inline unsigned Climate_Pick(unsigned climate, unsigned month, unsigned hour,
                                    unsigned dayRoll, unsigned slotRoll, unsigned kindRoll,
                                    unsigned wet)
{
    unsigned m = (month - 1) % 12;
    unsigned factor = Climate_DayFactor(dayRoll);
    unsigned dryDay = factor == 0;

    if (wet)
        factor = (factor == 0 ? 30 : factor) * 190 / 100;
    unsigned precip = sClimatePrecip[climate][m] * factor / 100;
    unsigned daytime = hour >= 7 && hour <= 17;
    unsigned fog, overcast;

    if (precip > 900)
        precip = 900;
    if (slotRoll < precip)
    {
        unsigned thunder;

        if (kindRoll < sClimateSnow[climate][m])
            return SKY_SNOW;
        kindRoll = (kindRoll - sClimateSnow[climate][m]) * 1000 / (1000 - sClimateSnow[climate][m]);
        thunder = sClimateThunder[m] * Climate_ThunderHour(hour) / 100;
        if (kindRoll < thunder)
            return SKY_THUNDER;
        if (kindRoll < thunder + (1000 - thunder) * sClimateDownpour[m] / 1000)
            return SKY_DOWNPOUR;
        return SKY_RAIN;
    }
    /* The dry slots: the rest of the dice. */
    slotRoll = (slotRoll - precip) * 1000 / (1000 - precip);
    fog = sClimateFog[climate][m] * Climate_FogHour(hour) / 100;
    if (dryDay)
        fog = fog * 3 / 2;  // still, clear nights make the most fog
    if (slotRoll < fog)
        return SKY_FOG;
    if (!daytime)
        return SKY_CLEAR;
    /* Overcast more on wet days and in wet months; clouds on a third. */
    overcast = precip + 80;
    if (overcast > 600)
        overcast = 600;
    if (kindRoll < overcast)
        return SKY_OVERCAST;
    if (kindRoll < overcast + (1000 - overcast) * 35 / 100)
        return SKY_CLOUDS;
    return SKY_CLEAR;
}

#endif // GUARD_DYNAMIC_WEATHER_CLIMATE_H
