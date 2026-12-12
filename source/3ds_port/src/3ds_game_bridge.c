#include <stdlib.h>
#include "global.h"
#include "3ds_platform.h"
#include "3ds_audio.h"
#include "3ds_emu_regs.h"
#include "3ds_bottom.h"
#include "siirtc.h"
#include "gba/flash_internal.h"

static time_t sClockOffset;
static u8 sRtcStatus = SIIRTCINFO_24HOUR;

void CtrEmu_Reset(void)
{
    memset(REG_BASE, 0, 0x400);
    memset(PLTT, 0, PLTT_SIZE);
    memset(VRAM_, 0, VRAM_SIZE);
    memset(OAM, 0, OAM_SIZE);
    REG_IME = 1;
    REG_KEYINPUT = KEYS_MASK;
    INTR_CHECK = 0;
    INTR_VECTOR = NULL;
}

void CtrEmu_BeginVBlank(void)
{
    REG_VCOUNT = 160;
    REG_DISPSTAT |= DISPSTAT_VBLANK;
    REG_IF |= INTR_FLAG_VBLANK;
}

void CtrEmu_EndVBlank(void)
{
    REG_DISPSTAT &= ~DISPSTAT_VBLANK;
    REG_IF &= ~INTR_FLAG_VBLANK;
    REG_VCOUNT = 0;
}

u16 Platform_GetKeyInput(void)
{
    const CtrInput *input = CtrInput_Get();
    u16 held = input->held;

    /* Y is the 3DS's own SELECT: the registered item, as the bottom screen's
     * Y button says. */
    if (input->physicalHeld & CTR_KEY_Y)
        held |= SELECT_BUTTON;
    /* The battle's speed is ZL's (3ds_input.c); L and R go to the game, where
     * the battle menu's ball button takes them (CtrBattleMenu_ActionInput). */
    /* The bottom screen's column takes the buttons while X has its focus;
     * its touch controls press buttons through here. */
    held = CtrBottom_FilterKeys(held) | CtrBottom_InjectedKeys();
    REG_KEYINPUT = held ^ KEYS_MASK;
    return held;
}

/* AgbMain owns the loop: this is the game's frame boundary. */
void CtrGame_WaitFrame(void);
void VBlankIntrWait(void) { CtrGame_WaitFrame(); }
/* At once, as on the GBA: DoSoftReset expects SoftReset not to return. */
void SoftReset(u32 flags)
{
    (void)flags;
    CtrGame_SoftReset();
}

/* hns822: counted, not divided (see CountDate). */
static u8 Bcd(unsigned value)
{
    unsigned tens = 0;

    while (value >= 10 && tens < 9)
    {
        value -= 10;
        ++tens;
    }
    return (u8)((tens << 4) | (value > 9 ? 9 : value));
}

static bool TmValid(const struct tm *v)
{
    return v->tm_year >= 100 && v->tm_year <= 199 && v->tm_mon >= 0 && v->tm_mon <= 11
        && v->tm_mday >= 1 && v->tm_mday <= 31 && v->tm_hour >= 0 && v->tm_hour <= 23
        && v->tm_min >= 0 && v->tm_min <= 59 && v->tm_sec >= 0 && v->tm_sec <= 60
        && v->tm_wday >= 0 && v->tm_wday <= 6;
}

/*
 * hns822: the date and time worked out from time() by counting, without
 * divisions. Manic EMU (iPhone) gets some divisions by constants wrong (the
 * first start's bar, hns821), and newlib's localtime_r there gave month 1020
 * and year 11761242 for a correct time(): the "internal battery has run dry"
 * message. Only used when localtime_r's fields are impossible, which a
 * console never gives. time() is the console's local time (no time zone).
 */
static bool IsLeap(unsigned year)
{
    unsigned y = year;

    while (y >= 400) y -= 400;
    if (y == 0) return true;
    while (y >= 100) y -= 100;
    if (y == 0) return false;
    while (y >= 4) y -= 4;
    return y == 0;
}

static void CountDate(time_t now, struct tm *v)
{
    static const unsigned char sDays[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    uint32_t s = now < 0 ? 0u : (uint32_t)now;
    unsigned year = 1970, month = 0, day = 1, hour = 0, minute = 0, dow = 4; /* 1970-01-01: Thursday */

    for (;;)
    {
        uint32_t days = IsLeap(year) ? 366u : 365u;

        if (s < days * 86400u)
            break;
        s -= days * 86400u;
        dow += days == 366u ? 2u : 1u;
        if (dow >= 7) dow -= 7;
        ++year;
    }
    for (;;)
    {
        uint32_t days = sDays[month] + (month == 1 && IsLeap(year) ? 1u : 0u);

        if (month == 11 || s < days * 86400u)
            break;
        s -= days * 86400u;
        dow += days;
        while (dow >= 7) dow -= 7;
        ++month;
    }
    while (s >= 86400u) { s -= 86400u; ++day; if (++dow >= 7) dow = 0; }
    while (s >= 3600u) { s -= 3600u; ++hour; }
    while (s >= 60u) { s -= 60u; ++minute; }
    memset(v, 0, sizeof(*v));
    v->tm_year = (int)year - 1900;
    v->tm_mon = (int)month;
    v->tm_mday = (int)day;
    v->tm_hour = (int)hour;
    v->tm_min = (int)minute;
    v->tm_sec = (int)s;
    v->tm_wday = (int)dow;
}
static unsigned FromBcd(u8 value) { return (value >> 4) * 10 + (value & 15); }

void Platform_GetStatus(struct SiiRtcInfo *rtc) { rtc->status = sRtcStatus; }
void Platform_SetStatus(struct SiiRtcInfo *rtc) { sRtcStatus = rtc->status; }

void Platform_GetDateTime(struct SiiRtcInfo *rtc)
{
    /* A measured scenario's own clock: the game seeds its random numbers
     * from it (3ds_scenario.c). */
    int64_t pinned;
    time_t now = (CtrScenario_Clock(&pinned) ? (time_t)pinned : time(NULL)) + sClockOffset;
    struct tm value;
    unsigned year;
    if (!localtime_r(&now, &value) || !TmValid(&value))
    {
        static bool sLogged;

        CountDate(now, &value);
        if (!sLogged)
        {
            sLogged = true;
            CtrLog_Write(CTR_LOG_GAME, "rtc: localtime_r gave an impossible date; counted from time()=%lld: "
                         "%d-%d-%d %d:%d:%d, weekday %d", (long long)now, value.tm_year + 1900,
                         value.tm_mon + 1, value.tm_mday, value.tm_hour, value.tm_min, value.tm_sec,
                         value.tm_wday);
        }
    }
    memset(rtc, 0, sizeof(*rtc));
    rtc->status = sRtcStatus;
    year = (unsigned)(value.tm_year + 1900);
    while (year >= 100)
        year -= 100;
    rtc->year = Bcd(year);
    rtc->month = Bcd(value.tm_mon + 1);
    rtc->day = Bcd(value.tm_mday);
    rtc->dayOfWeek = Bcd(value.tm_wday);
    rtc->hour = Bcd(value.tm_hour);
    rtc->minute = Bcd(value.tm_min);
    rtc->second = Bcd(value.tm_sec);
}

/* hns813: what the game's clock check read (RtcInit, and the main menu's
 * "internal battery has run dry" check), with the console's own time it was
 * made from: Manic EMU on iPhone fails the check, the consoles do not. */
/* libctru's (3ds.h is not included here): undeclared, hns813's log lines
 * read its 64-bit result as a 32-bit int and showed a huge osGetTime. */
extern u64 osGetTime(void);

void CtrRtc_LogCheck(const char *where, const struct SiiRtcInfo *rtc, unsigned probe, unsigned error)
{
    time_t now = time(NULL);
    struct tm value;
    bool ok = localtime_r(&now, &value) != NULL;

    CtrLog_Write(CTR_LOG_GAME, "rtc %s: error=%04x probe=%02x status=%02x date=%02x-%02x-%02x dow=%02x "
                 "time=%02x:%02x:%02x | time()=%lld osGetTime=%llu offset=%lld tm=%d-%d-%d %d:%d:%d%s",
                 where, error, probe, rtc->status, rtc->year, rtc->month, rtc->day, rtc->dayOfWeek,
                 rtc->hour, rtc->minute, rtc->second, (long long)now, (unsigned long long)osGetTime(),
                 (long long)sClockOffset, ok ? value.tm_year + 1900 : 0, ok ? value.tm_mon + 1 : 0,
                 ok ? value.tm_mday : 0, ok ? value.tm_hour : 0, ok ? value.tm_min : 0, ok ? value.tm_sec : 0,
                 ok ? "" : " (localtime failed)");
}

void Platform_SetDateTime(struct SiiRtcInfo *rtc)
{
    struct tm value = {0};
    value.tm_year = 100 + FromBcd(rtc->year);
    value.tm_mon = FromBcd(rtc->month) - 1;
    value.tm_mday = FromBcd(rtc->day);
    value.tm_hour = FromBcd(rtc->hour);
    value.tm_min = FromBcd(rtc->minute);
    value.tm_sec = FromBcd(rtc->second);
    value.tm_isdst = -1;
    time_t requested = mktime(&value);
    if (requested == (time_t)-1)
        CtrPlatform_Fatal("invalid logical RTC date");
    sClockOffset = requested - time(NULL);
    CtrLog_Write(CTR_LOG_GAME, "logical RTC updated (session only)");
}

void Platform_GetTime(struct SiiRtcInfo *rtc)
{
    struct SiiRtcInfo full;
    Platform_GetDateTime(&full);
    rtc->hour = full.hour;
    rtc->minute = full.minute;
    rtc->second = full.second;
}

void Platform_SetTime(struct SiiRtcInfo *rtc)
{
    struct SiiRtcInfo full;
    Platform_GetDateTime(&full);
    full.hour = rtc->hour;
    full.minute = rtc->minute;
    full.second = rtc->second;
    Platform_SetDateTime(&full);
}

void Platform_SetAlarm(u8 *alarmData)
{
    (void)alarmData;
    CTR_UNIMPLEMENTED("RTC_ALARM: hardware alarm not supported");
}

/*
 * Nothing to flush: Port_WriteFlash commits each sector to the file as the game
 * writes it, so the save on SD is already current by the time a save finishes.
 * save.c only calls this outside the port bridge anyway.
 */
void Platform_StoreSaveFile(void)
{
}

void Platform_ReadFlash(u16 sector, u32 offset, u8 *dest, u32 size)
{
    u32 address = ((u32)sector << 12) + offset;

    if (address >= sizeof(FLASH_BASE) || size > sizeof(FLASH_BASE) - address)
    {
        CtrLog_Write(CTR_LOG_ERROR, "flash read out of range: %lu+%lu",
                     (unsigned long)address, (unsigned long)size);
        return;
    }
    memcpy(dest, FLASH_BASE + address, size);
}

#ifdef PORT_EXPANSION
void Platform_QueueAudio(float *samples, s32 count)
#else
void Platform_QueueAudio(s32 *samples, s32 count)
#endif
{
    /*
     * m4aSoundVSync hands over one mixer frame per VBlank, measured in bytes
     * because SDL's queue is. Four bytes per sample, two samples per frame.
     */
    CtrAudio_Queue((const int32_t *)samples, count / (s32)(2 * sizeof(s32)));
}
