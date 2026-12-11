#ifndef GUARD_DYNAMIC_WEATHER_H
#define GUARD_DYNAMIC_WEATHER_H

u8 DynamicWeather_ForCurrentMap(u8 headerWeather);
void DynamicWeather_MinuteUpdate(void);
bool32 DynamicWeather_TourShows(void);
u32 DynamicWeather_SnowLevel(void);
u16 DynamicWeather_ScriptWeather(u16 weather);
void DynamicWeather_BattleStarted(void);
void DynamicWeather_MoveSetWeather(u32 battleWeather);
void DynamicWeather_BattleEnded(u32 battleWeatherFlags);
void DynamicWeather_SnowColours(u16 *colours, u32 count);

#endif // GUARD_DYNAMIC_WEATHER_H
