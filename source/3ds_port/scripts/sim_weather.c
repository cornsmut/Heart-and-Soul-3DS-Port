/* A year of dynamic weather on a PC (include/dynamic_weather_climate.h):
 * cc -O2 -Iinclude 3ds_port/scripts/sim_weather.c -o /tmp/sim && /tmp/sim
 * Per climate and month, the share of 3-hour slots of each kind, over many
 * years of random days; the last table is a rainy place on the coast. */
#include <stdio.h>
#include <stdlib.h>
#include "dynamic_weather_climate.h"

static const char *const sNames[SKY_COUNT] = {"clear", "clouds", "overcst", "fog", "rain", "downpr", "thunder", "snow"};
static const char *const sClim[CLIMATE_COUNT] = {"LOWLAND (Violet, Goldenrod, Saffron...)", "COASTAL (New Bark, Vermilion, Cinnabar...)", "NORTH (Mahogany, Lake of Rage, Blackthorn)", "MOUNTAIN (Mt. Silver, Indigo, Mt. Moon)"};

int main(void)
{
    srand(1);
    for (unsigned c = 0; c < CLIMATE_COUNT + 1; c++)
    {
        printf("\n%s\n mon ", c < CLIMATE_COUNT ? sClim[c] : "COASTAL, RAINY PLACE (Cianwood, Route 41, Olivine harbour, Route 17)");
        for (unsigned k = 0; k < SKY_COUNT; k++) printf("%8s", sNames[k]);
        printf("  wet-days thunder-days snow-days fog@5am\n");
        for (unsigned m = 1; m <= 12; m++)
        {
            unsigned long n[SKY_COUNT] = {0}, total = 0, wetDays = 0, days = 0, fog5 = 0, at5 = 0, thDays = 0, snDays = 0;
            for (int y = 0; y < 2000; y++)
            for (int d = 0; d < 30; d++)
            {
                unsigned dayRoll = rand() % 1000, wet = 0, th = 0, sn = 0;
                for (unsigned slot = 0; slot < 8; slot++)
                {
                    unsigned hour = slot * 3 + rand() % 3;
                    unsigned k = Climate_Pick(c < CLIMATE_COUNT ? c : CLIMATE_COASTAL, m, hour, dayRoll, rand() % 1000, rand() % 1000, c == CLIMATE_COUNT);
                    n[k]++; total++;
                    wet |= k >= SKY_RAIN; th |= k == SKY_THUNDER; sn |= k == SKY_SNOW;
                    if (hour == 5) { at5++; fog5 += k == SKY_FOG; }
                }
                days++; wetDays += wet; thDays += th; snDays += sn;
            }
            printf(" %3u ", m);
            for (unsigned k = 0; k < SKY_COUNT; k++) printf("%7.1f%%", 100.0 * n[k] / total);
            printf("   %5.1f     %5.1f       %5.1f    %5.1f%%\n", 30.0 * wetDays / days, 30.0 * thDays / days, 30.0 * snDays / days, 100.0 * fog5 / at5);
        }
    }
    return 0;
}
