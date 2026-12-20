/*
 * The map tour on the 3DS (src/map_tour.c): every Heart & Soul map visited in
 * turn and the top screen saved as it was shown, for comparing with the GBA
 * build's pictures (scripts/map_tour/). Started by sdmc:/3ds/hns3ds/tour.txt:
 *
 *   start=0      (optional: the first map of the list, map_tour_list.tsv)
 *   end=560      (optional: one past the last)
 *   only=90,264  (optional: just these maps of the range)
 *
 * The pictures go to sdmc:/3ds/hns3ds/tour/NNNN.png (400x240, the top
 * screen), with index.tsv beside them: one line a picture or note. The tour
 * plays a new game's data and never saves; the player's own save and
 * settings are left as they are. Delete tour.txt to play normally again.
 *
 * Started again (closed, or a map that crashed), it goes on from where
 * index.tsv ends: past the last map pictured, and past a map it was entering
 * when it stopped (noted CRASH). After DONE a new start begins again.
 */
#include <3ds.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "3ds_log.h"
#include "3ds_platform.h"
#include "3ds_video.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBIW_ASSERT(x) ((void)0)
#include "third_party/stb_image_write.h"

#define DIR "sdmc:/3ds/hns3ds/"
#define TOUR_DIR DIR "tour/"

static int sRequested = -1;
static int sBattle = -1;
static unsigned sHour = 12;
static unsigned sMove;
static unsigned sBackgrounds;
static unsigned sCheck;
/* caught=1: the fix check's backgrounds also as the screen a caught
 * Pokemon is shown on (BG3 scrolled to 256, as Cmd_displaydexinfo has it),
 * pictured 6500 + 3 * environment + time of day. */
static unsigned sCaught;
/* view=1: the painted backgrounds held on screen, stepped by hand. */
static unsigned sView;
static unsigned sFoe;
/* trainer=N: the battle preview against trainer N, not a wild Pokemon. */
static unsigned sTrainer;
static unsigned sTransition; /* transition= plus one; 0: the map's own */
static unsigned sScenes;
static unsigned sSwapStatus;
static unsigned sPyramidBag;
static unsigned sHand;
/* Game Corner work (gamecorner branch): corner=1 Goldenrod's (slots and
 * Voltorb Flip), corner=2 Celadon's (slots and roulette); coins=N. */
static unsigned sCorner, sCornerCoins = 3000;
static unsigned sAtX, sAtY;   /* at=X,Y: where a scene puts the player (0: the scene's) */
static unsigned sSongs;
static unsigned sWeather;
static unsigned sSky;
static unsigned sFoeMove;
static unsigned sVarId, sVarValue;
static int sSnow = -1;
/* flash=1: Flash used on each map that allows it in fog (hns728). */
static unsigned sFlashFog;
static uint16_t sMoves[16];
static unsigned sMoveCount;
/* sweep=A-B: the fix check uses moves A to B in turn (the heavy-frame sweep,
 * read with perf.bin); shots=0: no pictures; slider=F: the 3D slider fixed. */
void CtrProf_SetSlowMs(float ms);
void CtrVideo_SetTextKeep(bool on);
void CtrVideo_SetTerrainKeep(bool on);
void CtrVideo_SetFlatBattle(bool on);
void CtrVideo_SetSlideTest(unsigned blank, bool cover);
void CtrVideo_SetFadeHold(bool on);
void CtrVideo_SetLeakFix(bool on);
void CtrVideo_SetFlashHold(bool on);
void CtrVideo_SetBoxOnly(bool on);
/* hns779: seed=N fixes the game's random numbers (Port_RngSeed), so two
 * runs of the same moves can be compared frame by frame. 0: as before. */
static uint32_t sSeed;
uint8_t CtrTour_Requested(void);
uint32_t CtrTour_Seed(void) { return CtrTour_Requested() ? sSeed : 0; }
/* hns781: rebattle=1 - when a move of the list ends the battle (it faints
 * the user, ends a wild battle, switches out), a new battle starts with the
 * next move, so one run covers every move (the console test of the moves
 * the sweep leaves out). */
static bool sRebattle;
bool CtrTour_Rebattle(void) { return sRebattle; }
// hns782: rebattleheal=0 leaves a fainted party as hns780 did; fieldpress=0
// stops the tour's A presses in the field (finding the battle that started
// by itself after Self-Destruct).
static unsigned sRebattleHeal = 1, sFieldPress = 1;
bool CtrTour_RebattleHeal(void) { return sRebattleHeal != 0; }
bool CtrTour_FieldPress(void) { return sFieldPress != 0; }
uint32_t CtrBottom_CanvasHash(void);
static unsigned sBlankJoin, sJoinCover = 1, sFadeTest, sReshowMs;
static unsigned sSweepFirst, sSweepLast;
static bool sNoShots;
/* sheets=0: the scene tour's contact sheets not written (the screen rule's
 * runs read only port.log): no PNG on the card, so no write the emulator's
 * host can stall (scenes 235, 427, 429 and 431 waited seconds to minutes
 * inside stbi_write_png's file write while the PC read the folder). */
static bool sNoSheets;
/* shots=2: a picture's hash to the log, not the picture: two builds' frames
 * compared without moving a thousand PNGs off the card. */
static bool sHashShots;
/* png=A-B[,C-D...]: with shots=2, the frames in these ranges as pictures too. */
static unsigned sPngRange[8][2], sPngRanges;
/* pngtag=WORD: added to those pictures' names (f000584_WORD.png), so a second
 * run doesn't write over the first's files: in Azahar a write over a file
 * already on the card froze the emulator (hns669, f000587.png). */
static char sPngTag[16];
static uint16_t sStart, sEnd = 0xFFFF;
static FILE *sIndex;
/* only=: the maps to visit, a bit each; none set, all of them. */
static uint8_t sOnly[1024 / 8];
static bool sOnlyAny;

static void IndexLine(const char *line)
{
    if (sIndex == NULL)
        sIndex = fopen(TOUR_DIR "index.tsv", "a");
    if (sIndex != NULL)
    {
        fputs(line, sIndex);
        fputc('\n', sIndex);
        fflush(sIndex);
    }
}

/* Where an earlier run of the tour left off (index.tsv), if anywhere. */
static void Resume(void)
{
    FILE *file = fopen(TOUR_DIR "index.tsv", "r");
    char line[96], word[16];
    unsigned index, next = 0;
    bool any = false, done = false, entering = false;

    if (file == NULL)
        return;
    /* view=1 never ends by itself: each start is a new run. */
    if (sView)
    {
        fclose(file);
        remove(TOUR_DIR "index.tsv");
        return;
    }
    while (fgets(line, sizeof(line), file))
    {
        if (sscanf(line, "%15s %u", word, &index) != 2)
            continue;
        if (strcmp(word, "DONE") == 0)
        {
            done = true;
            continue;
        }
        if (strcmp(word, "START") == 0)
            continue;
        any = true;
        done = false;
        entering = strcmp(word, "WARP") == 0;
        next = index + 1;
    }
    fclose(file);
    if (done)
    {
        /* A finished tour: this one starts over. */
        remove(TOUR_DIR "index.tsv");
        return;
    }
    if (!any || next <= sStart)
        return;
    if (entering)
    {
        char note[48];

        snprintf(note, sizeof(note), "CRASH\t%u", next - 1);
        IndexLine(note);
        CtrLog_Write(CTR_LOG_GAME, "map tour: map %u stopped the last run, going on past it", next - 1);
    }
    sStart = (uint16_t)next;
}

uint8_t CtrTour_Requested(void)
{
    if (sRequested < 0)
    {
        FILE *file = fopen(DIR "tour.txt", "r");
        char line[256];

        sRequested = 0;
        if (file != NULL)
        {
            while (fgets(line, sizeof(line), file))
            {
                unsigned value;

                if (sscanf(line, "tour=%u", &value) == 1)
                    sRequested = value == 1;
                else if (sscanf(line, "start=%u", &value) == 1)
                    sStart = (uint16_t)value;
                else if (sscanf(line, "end=%u", &value) == 1)
                    sEnd = (uint16_t)value;
                else if (sscanf(line, "battle=%u", &value) == 1)
                    sBattle = (int)value;
                else if (sscanf(line, "backgrounds=%u", &value) == 1)
                    sBackgrounds = value;
                else if (sscanf(line, "move=%u", &value) == 1)
                    sMove = value;
                else if (sscanf(line, "hour=%u", &value) == 1)
                    sHour = value % 24;
                else if (sscanf(line, "check=%u", &value) == 1)
                    sCheck = value;
                else if (sscanf(line, "caught=%u", &value) == 1)
                    sCaught = value;
                else if (sscanf(line, "view=%u", &value) == 1)
                    sView = value;
                else if (sscanf(line, "scenes=%u", &value) == 1)
                    sScenes = value;
                else if (sscanf(line, "foemove=%u", &value) == 1)
                    sFoeMove = value;
                else if (sscanf(line, "foe=%u", &value) == 1)
                    sFoe = value;
                else if (sscanf(line, "trainer=%u", &value) == 1)
                    sTrainer = value;
                else if (sscanf(line, "transition=%u", &value) == 1)
                    sTransition = value + 1;
                else if (sscanf(line, "swapstatus=%u", &value) == 1)
                    sSwapStatus = value;
                else if (sscanf(line, "pyramidbag=%u", &value) == 1)
                    sPyramidBag = value;
                else if (sscanf(line, "corner=%u", &value) == 1)
                    sCorner = value;
                else if (sscanf(line, "coins=%u", &value) == 1)
                    sCornerCoins = value > 9999 ? 9999 : value;
                else if (sscanf(line, "hand=%u", &value) == 1)
                    sHand = value;
                else if (sscanf(line, "at=%u,%u", &sAtX, &sAtY) == 2)
                    ;
                else if (sscanf(line, "songs=%u", &value) == 1)
                    sSongs = value;
                else if (sscanf(line, "weather=%u", &value) == 1)
                    sWeather = value;
                else if (sscanf(line, "sky=%u", &value) == 1)
                    sSky = value;
                else if (sscanf(line, "var=%x:%u", &sVarId, &sVarValue) == 2)
                    ;
                else if (sscanf(line, "snow=%u", &value) == 1)
                    sSnow = value > 8 ? 8 : (int)value;
                else if (sscanf(line, "flash=%u", &value) == 1)
                    sFlashFog = value;
                else if (sscanf(line, "sweep=%u-%u", &sSweepFirst, &sSweepLast) == 2)
                    ;
                else if (sscanf(line, "sheets=%u", &value) == 1)
                    sNoSheets = value == 0;
                else if (sscanf(line, "shots=%u", &value) == 1)
                    sNoShots = value == 0, sHashShots = value == 2;
                else if (sscanf(line, "textkeep=%u", &value) == 1)
                    CtrVideo_SetTextKeep(value != 0);
                else if (sscanf(line, "terrain=%u", &value) == 1)
                    CtrVideo_SetTerrainKeep(value != 0);
                else if (strncmp(line, "pngtag=", 7) == 0)
                {
                    snprintf(sPngTag, sizeof(sPngTag), "%s", line + 7);
                    sPngTag[strcspn(sPngTag, "\r\n ")] = 0;
                }
                else if (strncmp(line, "png=", 4) == 0)
                {
                    char *q = line + 4;

                    while (*q && sPngRanges < 8)
                    {
                        unsigned long lo = strtoul(q, &q, 10), hi = lo;

                        if (*q == '-') hi = strtoul(q + 1, &q, 10);
                        sPngRange[sPngRanges][0] = (unsigned)lo;
                        sPngRange[sPngRanges++][1] = (unsigned)hi;
                        while (*q && (*q < '0' || *q > '9')) ++q;
                    }
                }
                else if (sscanf(line, "flatbattle=%u", &value) == 1)
                    CtrVideo_SetFlatBattle(value != 0);
                /* hns752: blankjoin=1/2 and joincover=0, the slide's proof. */
                else if (sscanf(line, "blankjoin=%u", &value) == 1)
                    CtrVideo_SetSlideTest(sBlankJoin = value, sJoinCover);
                else if (sscanf(line, "fadetest=%u", &value) == 1)
                    sFadeTest = value;
                /* hns760: leakfix=0, layers' banks noted outside a battle
                 * again; reshowms=N, the reshow after a menu given N ms a
                 * frame (the console takes 2 frames, Azahar 1). */
                else if (sscanf(line, "leakfix=%u", &value) == 1)
                    CtrVideo_SetLeakFix(value != 0);
                /* hns779: flashhold=0, a flash towards another colour not held
                 * (as noflashhold.txt); seed=N, see sSeed. */
                else if (sscanf(line, "flashhold=%u", &value) == 1)
                    CtrVideo_SetFlashHold(value != 0);
                /* hns780: boxonly=0, the text box and strips composed together
                 * (as noboxonly.txt). */
                else if (sscanf(line, "boxonly=%u", &value) == 1)
                    CtrVideo_SetBoxOnly(value != 0);
                else if (sscanf(line, "seed=%u", &value) == 1)
                    sSeed = value;
                else if (sscanf(line, "rebattle=%u", &value) == 1)
                    sRebattle = value != 0;
                else if (sscanf(line, "rebattleheal=%u", &value) == 1)
                    sRebattleHeal = value;
                else if (sscanf(line, "fieldpress=%u", &value) == 1)
                    sFieldPress = value;
                else if (sscanf(line, "reshowms=%u", &value) == 1)
                    sReshowMs = value;
                else if (sscanf(line, "fadehold=%u", &value) == 1)
                    CtrVideo_SetFadeHold(value != 0);
                else if (sscanf(line, "joincover=%u", &value) == 1)
                    CtrVideo_SetSlideTest(sBlankJoin, (sJoinCover = value != 0));
                else if (strncmp(line, "slow=", 5) == 0)
                    CtrProf_SetSlowMs((float)atof(line + 5));
                else if (strncmp(line, "slider=", 7) == 0)
                    CtrScenario_ForceSlider((float)atof(line + 7));
                else if (strncmp(line, "moves=", 6) == 0)
                {
                    char *p = line + 6;

                    while (*p && sMoveCount < 16)
                    {
                        unsigned long n = strtoul(p, &p, 10);

                        if (n != 0)
                            sMoves[sMoveCount++] = (uint16_t)n;
                        while (*p && (*p < '0' || *p > '9'))
                            ++p;
                    }
                }
                else if (strncmp(line, "only=", 5) == 0)
                {
                    char *p = line + 5;

                    while (*p)
                    {
                        unsigned long n = strtoul(p, &p, 10);

                        if (n < 1024)
                        {
                            sOnly[n / 8] |= (uint8_t)(1u << (n % 8));
                            sOnlyAny = true;
                        }
                        while (*p && (*p < '0' || *p > '9'))
                            ++p;
                    }
                }
            }
            fclose(file);
        }
        if (sRequested)
        {
            mkdir(TOUR_DIR, 0777);
            Resume();
            CtrLog_Write(CTR_LOG_GAME, "map tour: maps %u to %u, pictures in " TOUR_DIR,
                         (unsigned)sStart, (unsigned)sEnd);
        }
    }
    return (uint8_t)sRequested;
}

/* battle=N: after the first map's picture, a wild battle in battle
 * environment N (include/constants/battle.h), to see its background;
 * hour=H: the clock's hour for the whole tour (12 if not given). */
int32_t CtrTour_Battle(void)
{
    return sBattle;
}

/* move=M: the battle preview's Pokemon knows move M (constants/moves.h). */
uint16_t CtrTour_Move(void)
{
    return (uint16_t)sMove;
}

/* backgrounds=1: in the battle preview, every move background pictured. */
uint8_t CtrTour_Backgrounds(void)
{
    return sBackgrounds != 0;
}

uint8_t CtrTour_Hour(void)
{
    return (uint8_t)sHour;
}

void CtrTour_SetHour(uint8_t hour)
{
    sHour = hour % 24;
}

/* check=1 (with battle=): the fix check. The battle uses moves= in turn, one
 * a turn, and is pictured every few frames; then every battle background at
 * morning, day and night (src/map_tour.c, TourCheck). */
uint8_t CtrTour_Check(void)
{
    return sCheck != 0 || sView != 0;
}

/* view=1 (with battle=): no moves; once the battle settles, the 14 painted
 * backgrounds held on screen one at a time: D-pad right/left the next or
 * previous picture (background and time of day), A the caught screen and
 * back. No pictures are taken (src/map_tour.c, TourView). */
uint8_t CtrTour_View(void)
{
    return sView != 0;
}

/* hns760: reshowms=N (0: the usual budget). */
unsigned CtrTour_ReshowMs(void)
{
    return sReshowMs;
}

/* hns753: fadetest=1, the closing fade run once in the check's wait. */
uint8_t CtrTour_FadeTest(void)
{
    return sFadeTest == 1;
}

/* hns758: fadetest=2, a send-out's white flash on BG banks 1-3 before and
 * after a trip into the party menu and back (src/map_tour.c). */
uint8_t CtrTour_MenuFlashTest(void)
{
    return sFadeTest == 2;
}

/* caught=1: the fix check's backgrounds pictured as the caught screen too. */
uint8_t CtrTour_Caught(void)
{
    return sCaught != 0;
}

/* foe=N: the battle preview's wild Pokemon is species N (Lapras if not
 * given); swapstatus=1: in the fix check the player's Pokemon is poisoned
 * and the foe burned, not the other way round. */
/* foemove=M: the battle preview's wild Pokemon knows only move M (0: its
 * own moves). */
uint16_t CtrTour_FoeMove(void)
{
    return sRequested > 0 ? (uint16_t)sFoeMove : 0;
}

/* scenes=1: the scene tour (src/map_tour.c, TourScene) instead of the maps;
 * start= and end= count scenes. */
uint8_t CtrTour_Scenes(void)
{
    return sScenes != 0;
}

/* transition=N: the battle preview opens with battle transition N
 * (include/battle_transition.h; 0 is Blur) instead of the map's own. */
int32_t CtrTour_Transition(void)
{
    return sRequested > 0 ? (int32_t)sTransition - 1 : -1;
}

uint16_t CtrTour_Foe(void)
{
    return (uint16_t)sFoe;
}

uint16_t CtrTour_Trainer(void)
{
    return (uint16_t)sTrainer;
}

uint8_t CtrTour_SwapStatus(void)
{
    return sSwapStatus != 0;
}

/* pyramidbag=1: after the first map's picture, the Battle Pyramid's bag opens
 * with a few items in it, and the tour stops there (to try its touches). */
/* weather=1: the maps pictured with dynamic weather (src/dynamic_weather.c)
 * instead of a clear sky. */
uint8_t CtrTour_Weather(void)
{
    return sRequested > 0 && sWeather != 0;
}

/* weather=2: after the first map's picture the tour stays there, the
 * player free, and the clock moves on three hours each game minute
 * (src/map_tour.c, TourWeatherLive). */
uint8_t CtrTour_WeatherLive(void)
{
    return sRequested > 0 && (sWeather == 2 || sWeather == 3);
}

/* weather=3: as weather=2, but the clock runs as in play and no pictures are
 * taken: the weather (sky=N forces it) held for as long as one plays, to
 * measure it, as fog that need not be waited for. */
uint8_t CtrTour_WeatherHold(void)
{
    return sRequested > 0 && sWeather == 3;
}

/* sky=N: dynamic weather's every pick forced to kind N-1
 * (include/dynamic_weather_climate.h: 1 clear, 3 overcast, 4 fog, 5 rain,
 * 6 downpour, 7 thunder, 8 snow). 0: as the climate picks. */
uint8_t CtrTour_Sky(void)
{
    return sRequested > 0 ? (uint8_t)sSky : 0;
}

/* snow=N: dynamic weather's lying snow forced to level N (0 none - 8 white
 * over), plus one; 0 if not asked for. */
uint8_t CtrTour_FlashFog(void)
{
    return sRequested > 0 && sFlashFog != 0;
}

uint8_t CtrTour_SnowLevel(void)
{
    return sRequested > 0 && sSnow >= 0 ? (uint8_t)(sSnow + 1) : 0;
}

/* var=ID:VALUE (ID in hex, as include/constants/vars*.h): a game variable
 * set before every map, as a save further on in the story would have it. */
uint8_t CtrTour_Var(uint16_t *id, uint16_t *value)
{
    if (sRequested == 0 || sVarId == 0)
        return 0;
    *id = (uint16_t)sVarId;
    *value = (uint16_t)sVarValue;
    return 1;
}

void CtrTour_SetSnowLevel(unsigned level)
{
    sSnow = level > 8 ? 8 : (int)level;
}

/* songs=1: after the first map's picture, the candidates for the HOME Menu's
 * banner sound played one by one, each recorded (map_tour.c). */
uint8_t CtrTour_Songs(void)
{
    return sRequested > 0 && sSongs != 0;
}

/* hand=N with scenes=1 only=N: once the scene has settled, the tour hands
 * over to be played by hand. 1 as it is; 2 in Safari mode (30 balls);
 * 3 in the Bug-Catching Contest; 4 in multi-battle mode (the multi-partner
 * room); 5 into the Berry Blender with three opponents. For trying the
 * bottom screen there. */
/* at=X,Y with scenes=1: the player put there instead of at the scene's own
 * place (the officer in Elm's lab with the player at 5,4, 11-30). */
bool CtrTour_At(uint16_t *x, uint16_t *y)
{
    if (sRequested <= 0 || (sAtX == 0 && sAtY == 0))
        return false;
    *x = (uint16_t)sAtX;
    *y = (uint16_t)sAtY;
    return true;
}

/* corner=N: after the first map's picture the player is put in that Game
 * Corner with the Coin Case and coins= coins (3000 if not given), free to
 * play by hand. The tour never saves, so the player's own save and coins are
 * left as they are. */
uint8_t CtrTour_Corner(void)
{
    return sRequested > 0 ? (uint8_t)sCorner : 0;
}

uint16_t CtrTour_CornerCoins(void)
{
    return (uint16_t)sCornerCoins;
}

uint8_t CtrTour_Hand(void)
{
    return sRequested > 0 ? (uint8_t)sHand : 0;
}

uint8_t CtrTour_PyramidBag(void)
{
    return sRequested > 0 ? (uint8_t)sPyramidBag : 0;
}

/* moves=A,B,...: the moves the fix check uses, in order. */
uint16_t CtrTour_CheckMove(uint16_t i)
{
    if (sSweepFirst != 0)
        return sSweepFirst + i <= sSweepLast ? (uint16_t)(sSweepFirst + i) : 0;
    return i < sMoveCount ? sMoves[i] : 0;
}

/* The sweep reads faster with A pressed more often, and its pictures off. */
uint8_t CtrTour_HashShots(void)
{
    return sHashShots;
}

uint8_t CtrTour_Sweep(void)
{
    return sSweepFirst != 0;
}

/* Where a turn of the sweep starts in perf.bin's frames. */
void CtrTour_Mark(uint16_t turn, uint16_t move)
{
    CtrLog_Write(CTR_LOG_GAME, "sweep: turn %u move %u frame %llu", (unsigned)turn, (unsigned)move,
                 (unsigned long long)CtrPlatform_FrameCount());
}

void CtrTour_Range(uint16_t *start, uint16_t *end)
{
    /* Read again each time: after the scene tour's soft reset, where the
     * run before left off. */
    if (sRequested > 0)
        Resume();
    *start = sStart;
    *end = sEnd;
}

void CtrTour_Shot(uint16_t index, uint8_t group, uint8_t num, uint8_t atGroup, uint8_t atNum, int16_t x, int16_t y)
{
    if (sNoShots && index >= 3000) return;
    char path[64], line[96];

    snprintf(path, sizeof(path), TOUR_DIR "%04u.png", (unsigned)index);
    /* hns775: shots=0 takes no picture at all, the maps' own either (the
     * index line stays, for Resume). The Old 3DS XL froze writing the first
     * map's picture (a data abort in free, frame 92, hns774). */
    if (!sNoShots) CtrVideo_RequestShot(path);
    snprintf(line, sizeof(line), "SHOT\t%u\t%u\t%u\t%u\t%u\t%d\t%d",
             (unsigned)index, (unsigned)group, (unsigned)num, (unsigned)atGroup, (unsigned)atNum, x, y);
    IndexLine(line);
}

void CtrTour_Note(const char *what, uint16_t index, uint8_t group, uint8_t num)
{
    char line[96];
    const char *word = strncmp(what, "TOUR ", 5) == 0 ? what + 5 : what;

    snprintf(line, sizeof(line), "%s\t%u\t%u\t%u", word, (unsigned)index, (unsigned)group, (unsigned)num);
    IndexLine(line);
    CtrLog_Write(CTR_LOG_GAME, "map tour: %s %u (%u.%u)", word, (unsigned)index, (unsigned)group, (unsigned)num);
}

void CtrTour_Warping(uint16_t index, uint8_t group, uint8_t num)
{
    char line[48];

    snprintf(line, sizeof(line), "WARP\t%u\t%u\t%u", (unsigned)index, (unsigned)group, (unsigned)num);
    IndexLine(line);
}

uint8_t CtrTour_Skip(uint16_t index)
{
    return sOnlyAny && (index >= 1024 || !(sOnly[index / 8] & (1u << (index % 8))));
}

/* The game's own state for the picture (map_tour.c), as the GBA build logs
 * it: NNNN.state, "HTS1" then the display registers (0x60), palette (0x400),
 * OAM (0x400) and VRAM (0x18000); scripts/map_tour/render_gba.py draws it. */
void CtrTour_State(uint16_t index, const void *regs, const void *pltt, const void *oam, const void *vram)
{
    char path[64];
    FILE *file;

    if (sNoShots) return;   /* hns775: with the pictures */
    snprintf(path, sizeof(path), TOUR_DIR "%04u.state", (unsigned)index);
    file = fopen(path, "wb");
    if (file == NULL)
        return;
    fwrite("HTS1", 1, 4, file);
    fwrite(regs, 1, 0x60, file);
    fwrite(pltt, 1, 0x400, file);
    fwrite(oam, 1, 0x400, file);
    fwrite(vram, 1, 0x18000, file);
    fclose(file);
}

/* More of the port's own state, after the GBA's (map_tour.c). */
void CtrTour_StateExtra(uint16_t index, const void *data, uint32_t size)
{
    char path[64];
    FILE *file;

    if (sNoShots) return;
    snprintf(path, sizeof(path), TOUR_DIR "%04u.state", (unsigned)index);
    file = fopen(path, "ab");
    if (file == NULL)
        return;
    fwrite(data, 1, size, file);
    fclose(file);
}

/* Called by the renderer with the shown top screen, 400x240 RGB. */
bool CtrTour_NoSheets(void)
{
    return sNoSheets;
}

void CtrTour_WritePng(const char *path, const uint8_t *rgb, int width, int height)
{
    if (sHashShots)
    {
        static unsigned sShot;
        uint32_t h = 0x811c9dc5u;

        for (int i = 0; i < width * height * 3; ++i)
            h = (h ^ rgb[i]) * 0x01000193u;
        CtrLog_Write(CTR_LOG_GAME, "shot %u hash %08lx frame %llu bottom %08lx", sShot++, (unsigned long)h,
                     (unsigned long long)CtrPlatform_FrameCount(), (unsigned long)CtrBottom_CanvasHash());
        for (unsigned i = 0; i < sPngRanges; ++i)
            if (CtrPlatform_FrameCount() >= sPngRange[i][0] && CtrPlatform_FrameCount() <= sPngRange[i][1])
            {
                char name[64];

                snprintf(name, sizeof(name), TOUR_DIR "f%06u%s%s.png", (unsigned)CtrPlatform_FrameCount(),
                         sPngTag[0] ? "_" : "", sPngTag);
                stbi_write_png(name, width, height, 3, rgb, width * 3);
                break;
            }
        return;
    }
    if (!stbi_write_png(path, width, height, 3, rgb, width * 3))
        CtrLog_Write(CTR_LOG_ERROR, "map tour: could not write %s", path);
}
