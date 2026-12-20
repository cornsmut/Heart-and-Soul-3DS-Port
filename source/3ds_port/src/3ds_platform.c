#include <3ds.h>
#include <stdlib.h>
#include <malloc.h>
#include <unistd.h>
#include <string.h>
#include "3ds_platform.h"
#include "3ds_daynight.h"
#include "3ds_data.h"
#include "3ds_audio.h"
#include "3ds_video.h"
#include "3ds_assets.h"
#include "3ds_local.h"
#include "voxel/ctr_voxel.h"
/* The bottom-screen diagnostic overlay: off, and no longer toggled by SELECT.
 * The figures it showed are still logged periodically to the SD card. */
static bool sOverlay = false;

static CtrPlatformHooks sHooks;
static aptHookCookie sAptHook;
static bool sInitialized, sExit, sReset, sWaiting;
static uint64_t sFrames, sStart, sLastFrame, sFrameMs;
static uint64_t sWorkStart, sLastTick, sExitStart;
static CtrTiming sTiming;

void Port_SaveClose(void);   /* 3ds_compat.c: the save file, kept open between writes */

static void Lifecycle(APT_HookType type, void *parameter)
{
    (void)parameter;
    if (type == APTHOOK_ONSLEEP || type == APTHOOK_ONSUSPEND)
    {
        CtrAssets_Pause(true);
        Port_SaveClose();
    }
    if (type == APTHOOK_ONSLEEP)
    {
        CtrLog_Write(CTR_LOG_BOOT, "suspend/sleep");
        /* The lid closed in a link: it ends for everyone. The game finds the
         * link lost when it wakes, as the others already have. */
        LocalLink_LeaveBeforeSleep();
    }
    else if (type == APTHOOK_ONSUSPEND)
        CtrLog_Write(CTR_LOG_BOOT, "suspend/sleep");
    else if (type == APTHOOK_ONRESTORE || type == APTHOOK_ONWAKEUP)
    {
        if (type == APTHOOK_ONWAKEUP)
            LocalLink_AfterWake();
        CtrAssets_Pause(false);
        CtrDayNight_Resume();
        CtrInput_Clear();
        sLastFrame = CtrPlatform_Milliseconds();
        sLastTick = sExitStart = 0;
        CtrLog_Write(CTR_LOG_BOOT, "resume (%s)", type == APTHOOK_ONWAKEUP ? "wake" : "restore");
    }
    else if (type == APTHOOK_ONEXIT)
        sExit = true;
}

uint64_t CtrPlatform_Milliseconds(void)
{
    return svcGetSystemTick() / (SYSCLOCK_ARM11 / 1000);
}

int64_t CtrPlatform_WallSeconds(void)
{
    return (int64_t)time(NULL);
}

/* A New 3DS (or New 2DS): what an Old 3DS cannot run at full speed is left out
 * there (dynamic weather, the battle's per-sprite 3D). */
bool CtrPlatform_IsNew3DS(void)
{
    static int isNew = -1;

    if (isNew < 0)
    {
        bool model = false;

        isNew = R_SUCCEEDED(APT_CheckNew3DS(&model)) && model;
    }
    return isNew != 0;
}

uint64_t CtrPlatform_Ticks(void)
{
    return svcGetSystemTick();
}

float CtrPlatform_TickMs(uint64_t ticks)
{
    return (float)(ticks * 1000.0 / SYSCLOCK_ARM11);
}

uint64_t CtrPlatform_FrameCount(void)
{
    return sFrames;
}

const CtrTiming *CtrPlatform_GetTiming(void) { return &sTiming; }
void CtrPlatform_NoteBottom(float ms) { sTiming.bottomMs = ms; }

bool CtrPlatform_Init(void)
{
    /* The bottom screen at RGB565 from the start: its frame buffers live in
     * the linear heap, and gfxInitDefault made them BGR8 (450 KiB) before
     * CtrLog_Init turned the screen to 565, which never shrinks them. The
     * top screen stays BGR8: at 565 the top screen came out garbled on a
     * New 3DS from the first frame (Azahar showed it fine). */
    gfxInit(GSP_BGR8_OES, GSP_RGB565_OES, false);
    /* A New 3DS runs the application core at 804 MHz with its L2 cache when
     * asked; an Old 3DS ignores this. */
    osSetSpeedupEnable(true);
    CtrLog_Init();
    CtrLog_CatchCrashes();
    sInitialized = true;
    atexit(CtrPlatform_Shutdown);
    aptHook(&sAptHook, Lifecycle, NULL);
    CtrInput_Clear();
    sFrames = 0;
    sStart = sLastFrame = CtrPlatform_Milliseconds();
    CtrLog_Write(CTR_LOG_VIDEO, "diagnostic console; game renderer will use GPU");
    CtrLog_Write(CTR_LOG_INPUT, "HID: held/down/up, touch, raw circle pad");
    if (!CtrFs_Init())
    {
        CtrLog_Write(CTR_LOG_ERROR, "platform init: filesystem failed");
        return false;
    }
    CtrSettings_Load();
    CtrScenario_Init();
    CtrProf_LogIdentity();
    CtrLog_CpuMathCheck();
    if (!CtrData_Init())
        CtrPlatform_ShowDataError(CtrData_ErrorTitle(), CtrData_ErrorDetail());
    else
    {
        /* hns693: the painted battle backgrounds ship finished (romfs); the
         * console no longer makes them from the ROM (battle_bg.bin). The
         * game's tables (the backgrounds' symbols) are in the data pack: in
         * place first (it loads once; the game's start finds it ready). */
        extern void CtrRomBuild_SideStatus(const char *text, int32_t percent);
        extern bool CtrGameData_Init(void);

        /* NULL closes the first start's data screen if it is still up (the
         * backgrounds' step used to close it, CtrBattleBg_BuildFinished):
         * left open, its console mode garbled the top screen (hns693). */
        CtrRomBuild_SideStatus(NULL, CtrGameData_Init() ? 100 : -1);
    }
    if (!CtrVideo_Init())
    {
        CtrLog_Write(CTR_LOG_ERROR, "platform init: GPU video failed");
        return false;
    }
    CtrLog_SetOverlay(sOverlay);
    /* A console without dumped DSP firmware still plays; it just plays silent.
     * CtrAudio_Init says so in the log and the game is left running. */
    CtrAudio_Init();
    /* The radio of the emulated Wireless Adapter; idle until a link counter
     * starts a session. */
    LocalLink_Init();
    return true;
}

void CtrPlatform_SetHooks(const CtrPlatformHooks *hooks)
{
    if (hooks)
        sHooks = *hooks;
    else
        memset(&sHooks, 0, sizeof(sHooks));
}

/* Free memory in the two pools a 3DSX actually competes for: the application
 * heap newlib allocates from, and the linear heap the GPU can address. */
/* hns780 (Fable 12-07 15:30): "free" is mallinfo's slack inside what the
 * allocator has taken (fordblks), not what is left of the heap. Also the
 * arena it has taken and the break (sbrk(0)) against the heap's end, so a
 * failed allocation with room left can be told apart. */
extern char *fake_heap_start, *fake_heap_end;

void CtrPlatform_HeapLine(char *out, size_t size)
{
    struct mallinfo info = mallinfo();
    char *brk = (char *)sbrk(0);

    snprintf(out, size, "heap used=%u free=%u arena=%u, break %ld KiB below the heap's end (start %p, end %p)",
             (unsigned)info.uordblks, (unsigned)info.fordblks, (unsigned)info.arena,
             (long)((fake_heap_end - brk) / 1024), (void *)fake_heap_start, (void *)fake_heap_end);
}

void CtrPlatform_ReportMemory(const char *stage)
{
    char heap[160];

    CtrPlatform_HeapLine(heap, sizeof(heap));
    CtrLog_Write(CTR_LOG_BOOT, "memory %s: %s, linear free=%lu, VRAM free=%lu",
                 stage, heap, (unsigned long)linearSpaceFree(), (unsigned long)vramSpaceFree());
}

_Static_assert(sizeof(CtrLock) == sizeof(LightLock), "CtrLock is a LightLock");

void CtrLock_Init(CtrLock *lock) { LightLock_Init((LightLock *)lock); }
void CtrLock_Lock(CtrLock *lock) { LightLock_Lock((LightLock *)lock); }
void CtrLock_Unlock(CtrLock *lock) { LightLock_Unlock((LightLock *)lock); }

/* hns785: each worker's stack painted below where it starts and measured as
 * it ends (the first-start crash: a fopencookie stream's functions found
 * overwritten right after their malloc, while the workers ran; a worker
 * stack lives in the heap, so running off its end writes into the heap's
 * neighbouring blocks). Logged as "thread stack: ... used N of M". */
#define STACK_PAINT 0xA5u
typedef struct
{
    void (*entry)(void *);
    void *arg;
    unsigned stack;
} ThreadStart;

static void __attribute__((noinline)) ThreadTrampoline(void *p)
{
    ThreadStart start = *(ThreadStart *)p;
    volatile uint8_t here = 0;
    uint8_t *top = (uint8_t *)&here;
    /* The painted span: from 64 bytes above the stack's lowest byte (as
     * near as the start's frame lets us know it) to 512 below this frame. */
    volatile uint8_t *bottom = top - start.stack + 576;
    volatile uint8_t *end = top - 512;
    volatile uint8_t *at;
    unsigned untouched = 0;

    free(p);
    for (at = bottom; at < end; ++at)
        *at = STACK_PAINT;
    start.entry(start.arg);
    for (at = bottom; at < end && *at == STACK_PAINT; ++at)
        ++untouched;
    CtrLog_Write(at == bottom ? CTR_LOG_ERROR : CTR_LOG_FS,
                 "thread stack: %08lx used about %u of %u bytes%s",
                 (unsigned long)(uintptr_t)start.entry, (unsigned)(start.stack - untouched - 64),
                 start.stack, at == bottom ? " - RAN OFF ITS END" : "");
}

bool CtrPlatform_StartThread(void (*entry)(void *), void *arg, unsigned stack, int core)
{
    s32 priority = 0x30;
    ThreadStart *start = malloc(sizeof(*start));

    if (start == NULL)
        return false;
    *start = (ThreadStart){entry, arg, stack};
    entry = ThreadTrampoline;
    arg = start;

    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    priority = priority < 0x3F ? priority + 1 : 0x3F;
    /* The system core needs a share of it for the application first; one
     * already asked for (the sound engine's, the voxel streams') is kept. */
    if (core == 1)
    {
        u32 limit = 0;

        if ((R_SUCCEEDED(APT_GetAppCpuTimeLimit(&limit)) && limit >= 30)
            || R_SUCCEEDED(APT_SetAppCpuTimeLimit(30)))
        {
            if (threadCreate(entry, arg, stack, priority, 1, true) != NULL)
                return true;
        }
        core = -2;
    }
    if (threadCreate(entry, arg, stack, priority, core, true) != NULL)
        return true;
    free(start);
    return false;
}

void CtrPlatform_SleepUs(unsigned microseconds)
{
    svcSleepThread((s64)microseconds * 1000);
}

void CtrPlatform_RequestExit(void) { sExit = true; }
void CtrPlatform_RequestReset(void) { sReset = true; }

bool CtrPlatform_BeginFrame(void)
{
    if (sExit || !aptMainLoop())
        return false;
    sWorkStart = svcGetSystemTick();
    CtrInput_Scan();
    const CtrInput *input = CtrInput_Get();
    /* Leave START and SELECT individually available to ReadKeys. Only the
     * deliberate one-second chord exits the game; with A and B as well it is
     * the game's soft reset, which may be held longer. */
    /* The exit is L+R+START+SELECT held a second; START+SELECT alone does
     * nothing, and the soft reset is the GBA's chord only (2026-11-15). */
    if ((input->physicalHeld & (CTR_KEY_START | CTR_KEY_SELECT | CTR_KEY_L | CTR_KEY_R | CTR_KEY_A | CTR_KEY_B))
        == (CTR_KEY_START | CTR_KEY_SELECT | CTR_KEY_L | CTR_KEY_R))
    {
        if (!sExitStart) sExitStart = CtrPlatform_Milliseconds();
        if (CtrPlatform_Milliseconds() - sExitStart >= 1000)
        {
            CtrLog_Write(CTR_LOG_INPUT, "L+R+START+SELECT: exit");
            return false;
        }
    }
    else sExitStart = 0;
    if (sReset)
    {
        sReset = false;
        CtrLog_Write(CTR_LOG_BOOT, "logical reset");
        if (sHooks.reset)
            sHooks.reset();
        else
            CTR_UNIMPLEMENTED("reset hook");
    }
    return true;
}

/*
 * Fast-forward (CtrSettings_SpeedHalves). Each game frame earns two halves;
 * a frame is presented and waits for the display once `speed` halves have
 * been earned, the others run back to back: at 2x one frame in two is shown,
 * at 1.5x two in three. Only
 * a presented frame ticks the sound engine (CtrPlatform_SoundTick), so music
 * and effects keep their speed while the game runs faster; a frame hidden by
 * real-time pacing (below) ticks it too, as it stands for real time. A frame is also
 * presented as soon as one more hidden frame and the present would no longer
 * fit in the display's frame: the game then runs as fast as the console
 * allows (an Old 3DS less than a New 3DS at 804 MHz) and the picture and the
 * sound stay at 60 Hz.
 */
#define FRAME_MS (1000.0f / 60)
static bool sSoundTick = true;
static unsigned sEarned;
/* Real-time pacing's hidden frame (PaceBehind): never two in a row. */
static unsigned sHidden;
static uint64_t sShownTick;
static float sPresentMs = 4.0f;

/*
 * Real-time pacing (OPTIONS' REAL-TIME PACING, key audio_clock), with the
 * sound engine on the DSP's clock (3ds_audio.c). A frame the console takes
 * longer than the display's over - an Old 3DS drawing a town, a New 3DS in
 * 3D with a town streaming in - used to slow the game by that much. Paced,
 * the game keeps the display's time instead: when it has fallen a whole
 * frame behind the clock, the next frame runs hidden, as fast-forward's do,
 * and the picture skips a step while the game and the music do not. Never
 * two hidden frames in a row, so the picture keeps at least half the rate;
 * and a long gap - the HOME menu, sleep, a map load - is let go rather than
 * caught up, which would be a burst of hidden frames.
 */
#define PACE_KEY "audio_clock"
#define PACE_HZ 59.8261f           /* the LCD's refresh */
#define PACE_LET_GO_FRAMES 4.0f
static bool sPace;
static uint64_t sPaceStart;
static float sPaceFrames;
/* This frame went through pacing, not fast-forward (FrameShown): a frame it
 * hides still ticks the sound engine, which otherwise (no worker on the DSP's
 * clock) would slow by exactly the frames pacing hides. */
static bool sPacedFrame;

/* Whether the game is a frame behind the clock, counting this frame as run. */
static bool PaceBehind(uint64_t now)
{
    float elapsed;

    if (sPaceStart == 0)
    {
        sPaceStart = now;
        sPaceFrames = 0.0f;
    }
    sPaceFrames += 1.0f;
    elapsed = (float)((now - sPaceStart) * (double)PACE_HZ / SYSCLOCK_ARM11);
    if (elapsed - sPaceFrames > PACE_LET_GO_FRAMES || elapsed < sPaceFrames - 1.0f)
    {
        /* Too far behind to catch up, or ahead (a timer change): start over. */
        sPaceStart = now;
        sPaceFrames = 0.0f;
        return false;
    }
    return elapsed - sPaceFrames >= 1.0f;
}

/* The setting, read once a frame; the sound engine follows it. The field
 * only: the voxel world is what costs the frame there, and a battle's own
 * timing (its intro's slides, its cries) is best left as the GBA's. */
static void PaceUpdate(void)
{
    bool on = CtrSettings_GetInt(PACE_KEY, 0) != 0 && !CtrVideo_InBattle();

    if (on != sPace)
    {
        sPace = on;
        sPaceStart = 0;
    }
    /* hns743 (Fable 21:50 (R)): an Old 3DS keeps the sound engine on the
     * DSP's clock everywhere, battles included, as a GBA runs it from VBlank
     * whether or not the game keeps up: a late frame no longer leaves the
     * DSP without sound. The game's own pacing stays the setting's. */
    CtrAudio_SetClock(on || !CtrPlatform_IsNew3DS());
}

uint8_t CtrTour_Requested(void);
/*
 * The battle scene's speed (CtrSettings_BattleSpeedHalves): while the battle
 * itself is on screen, its own speed paces the frames; the bag, the party and
 * the summary a battle opens, and the field, keep the overworld's SPEED. The
 * game reports the scene once a frame (CtrGame_WaitFrame). A link session
 * plays at 1x for everyone and a measured scenario is recorded at 1x, so
 * neither takes the battle's keys or speed.
 */
#define BADGE_MS 2000
static bool sBattleScene;
static uint64_t sBadgeUntil;

void CtrPlatform_SetBattleScene(bool on)
{
    sBattleScene = on;
}

bool CtrPlatform_BattleSpeedKeys(void)
{
    return sBattleScene && !LocalLink_InSession() && !CtrScenario_Active();
}

void CtrPlatform_StepBattleSpeed(int direction, bool wrap)
{
    CtrSettings_StepBattleSpeed(direction, wrap);
    /* Shown even at an end of the range, so the press is answered. */
    sBadgeUntil = CtrPlatform_Milliseconds() + BADGE_MS;
}

/*
 * The overworld's SPEED stepped by ZR or ZL (3ds_input.c): shown with the same
 * badge. A ZR press stepped it with nothing to see, and a game went on at 4x
 * with its player not knowing why (hardware, 2026-11-19).
 */
void CtrPlatform_StepSpeed(int direction, bool wrap)
{
    CtrSettings_StepSpeed(direction, wrap);
    sBadgeUntil = CtrPlatform_Milliseconds() + BADGE_MS;
}

int CtrPlatform_BattleSpeedBadge(void)
{
    int halves = CtrPlatform_BattleSpeedKeys() ? CtrSettings_BattleSpeedHalves() : CtrSettings_SpeedHalves();

    return CtrPlatform_Milliseconds() < sBadgeUntil ? halves : 0;
}

static bool FrameShown(uint64_t now)
{
    /* The map tour takes its pictures from frames as shown: every one is. */
    if (CtrTour_Requested())
    {
        sPacedFrame = false;
        sEarned = 0;
        return true;
    }
    /* In a local wireless session everyone plays at the same speed: the link
     * code times out on a partner that runs slower. */
    unsigned speed = LocalLink_InSession() ? 2
                   : CtrPlatform_BattleSpeedKeys() ? CtrSettings_BattleSpeedHalves()
                   : CtrSettings_SpeedHalves();
    float since = sShownTick ? (now - sShownTick) * 1000.0f / SYSCLOCK_ARM11 : FRAME_MS;

    sPacedFrame = sPace && speed <= 2;
    if (sPacedFrame)
    {
        bool behind = PaceBehind(now);

        if (behind && sHidden == 0)
        {
            sHidden = 1;
            return false;
        }
        sHidden = 0;
        return true;
    }
    sEarned += 2;
    if (speed <= 2 || since + sTiming.gameMs + sPresentMs > FRAME_MS)
    {
        sEarned = 0;
        return true;
    }
    if (sEarned >= speed)
    {
        sEarned -= speed;
        return true;
    }
    return false;
}

bool CtrPlatform_SoundTick(void)
{
    return sSoundTick;
}

/*
 * No HOME Menu in a local wireless session, as the GBA link games' own 3DS
 * releases have it: the link would go on without this system. A press is
 * refused, and a sign shows that it was (CtrVideo_ShowNoHome).
 */
static void UpdateHomeAllowed(void)
{
    bool allowed = !LocalLink_InSession();

    if (allowed != aptIsHomeAllowed())
    {
        aptSetHomeAllowed(allowed);
        CtrLog_Write(CTR_LOG_BOOT, "HOME button %s", allowed ? "allowed" : "blocked (local wireless)");
    }
    if (!allowed && aptCheckHomePressRejected())
        CtrVideo_ShowNoHome();
}

/* Where the game thread is in its frame, for a freeze's report (3ds_log.c):
 * the game's own code, the sound's frame, the frame latched, the present. */
volatile unsigned char gCtrFrameStage;
/* The game thread's stack pointer as a frame ends: the depth its callbacks
 * start from, for a freeze's stack scan (3ds_game_full.c). */
volatile unsigned gCtrFrameSp;

void CtrPlatform_EndFrame(void)
{
    if (sWaiting)
        return;
    sWaiting = true;
    gCtrFrameStage = 1;
    {
        unsigned sp;

        __asm__ volatile("mov %0, sp" : "=r"(sp));
        gCtrFrameSp = sp;
    }
    UpdateHomeAllowed();
    uint64_t endStart = svcGetSystemTick();
    /* This frame's game work, for FrameShown (set again below). */
    sTiming.gameMs = (endStart - sWorkStart) * 1000.0f / SYSCLOCK_ARM11;
    PaceUpdate();
    bool shown = FrameShown(endStart);
    sSoundTick = shown || sPacedFrame;
    if (sHooks.audioFrame)
        sHooks.audioFrame();
    /* Latch the logical frame BEFORE GPU reads its registers/OAM/palette.
     * C3D owns display pacing and swapping; no second VBlank wait. */
    gCtrFrameStage = 2;
    if (sHooks.vblank)
        sHooks.vblank();
    gCtrFrameStage = 3;
    uint64_t presentStart = svcGetSystemTick();
    /* Before the present, which reads them: its DROP line is about the frame
     * that just ran, and the voxel builds after FrameEnd estimate the next
     * (gameMs is already this frame's, from above). */
    sTiming.vblankMs = (presentStart - endStart) * 1000.0f / SYSCLOCK_ARM11;
    /* FrameEnd(0) also flushes the console's linear LCD buffer. Calling
     * gfxFlushBuffers here would flush BOTH screens again, not just bottom. */
    if (sHooks.videoPresent && shown)
    {
        sHooks.videoPresent();
        /* The present's own work, without its wait for the display. */
        sPresentMs = (svcGetSystemTick() - presentStart) * 1000.0f / SYSCLOCK_ARM11
                     - CtrVideo_GetStats()->waitMs;
        if (sPresentMs < 0) sPresentMs = 0;
        sShownTick = svcGetSystemTick();
    }
    ++sFrames;
    CtrLog_Heartbeat();
    gCtrFrameStage = 0;
    uint64_t now = CtrPlatform_Milliseconds();
    sFrameMs = now - sLastFrame;
    sLastFrame = now;
    uint64_t tick = svcGetSystemTick();
    sTiming.frameMs = sLastTick ? (tick - sLastTick) * 1000.0 / SYSCLOCK_ARM11 : 0;
    sLastTick = tick;
    sTiming.workMs = (tick - sWorkStart) * 1000.0 / SYSCLOCK_ARM11;
    sTiming.workMs -= CtrVideo_GetStats()->waitMs;
    if (sTiming.workMs < 0) sTiming.workMs = 0;
    if (sTiming.workMs > sTiming.peakWorkMs) sTiming.peakWorkMs = sTiming.workMs;
    if (sTiming.workMs > 1000.0f / 60) ++sTiming.slowFrames;
    CtrProf_EndFrame(sTiming.workMs, CtrVideo_GetStats()->waitMs, sFrames);
    sWaiting = false;
}

void CtrPlatform_Diagnostic(uint32_t frames, uint32_t aPresses, uint32_t checks)
{
    const CtrInput *input = CtrInput_Get();
    if (sFrames % 30 != 0 || !sOverlay) return;
    const CtrVideoStats *video = CtrVideo_GetStats();
    const struct CtrAssetStats *assets = CtrAssets_GetStats();
    const CtrAudioStats *audio = CtrAudio_Stats();
    const CtrVoxelStats *voxel = CtrVoxel_GetStats();
    char text[1020];
    snprintf(text, sizeof(text),
        "Emerald 3DS\n"
        "FPS: %5.1f FRAME: %-10lu\n"
        "Frame:%6.2f Work:%6.2f ms\n"
        "Peak:%6.2f Slow:%-8lu\n"
        "CPU:%6.2f ms GPU:%6.2f ms\n"
        "Assets:%4lu/%lu  %lu/%lu KiB\n"
        "Hit:%-7lu Miss:%-7lu\n"
        "Evict:%-5lu Err:%-5lu Peak:%lu KiB\n"
        "Tiles:%4lu Upload:%4lu Verr:%lu\n"
        "Audio:%s q%lu/%d u:%-4lu d:%lu\n"
        "Mix:%5.2f Sub:%4.2f ms V:%-2lu\n"
        "Song:%-4lu Peak:%-5lu %.0f Hz\n"
        "Held:%03x Down:%03x Touch:%d\n"
        "Voxel:%-7s atl%lu msh%lu ch%lu/%lu gap%lu\n"
        "Vtx:%-6lu spr%-5lu drop%lu\n"
        "Lin:%4lu Vram:%4lu KiB\n"
        "Voxel err:%lu\n"
        "Mesh:%5.1f Peak:%6.1f ms\n"
        "Elapsed:%llu s\n"
        "SELECT: overlay  X: reset\n"
        "L+R+START+SELECT 1s: exit",
        video->fps, (unsigned long)frames,
        sTiming.frameMs, sTiming.workMs, sTiming.peakWorkMs, (unsigned long)sTiming.slowFrames,
        video->cpuMs, video->gpuMs,
        (unsigned long)assets->loads, (unsigned long)assets->entries,
        (unsigned long)(assets->bytes >> 10), (unsigned long)(assets->budget >> 10),
        (unsigned long)assets->hits, (unsigned long)assets->misses,
        (unsigned long)assets->evictions, (unsigned long)assets->errors,
        (unsigned long)(assets->peakBytes >> 10),
        (unsigned long)video->tiles, (unsigned long)video->uploads, (unsigned long)video->errors,
        CtrAudio_Available() ? "on " : "off",
        (unsigned long)audio->queued, CTR_AUDIO_TARGET_DEPTH,
        (unsigned long)audio->underruns, (unsigned long)audio->drops,
        audio->mixMs, audio->submitMs, (unsigned long)audio->voices,
        (unsigned long)audio->song, (unsigned long)audio->peak, audio->rateHz,
        input->held, input->down, input->touchActive,
        CtrVoxel_Status(),
        (unsigned long)voxel->atlasRebuilds, (unsigned long)voxel->meshRebuilds,
        (unsigned long)voxel->visibleChunks, (unsigned long)voxel->chunks,
        (unsigned long)voxel->chunksMissing,
        (unsigned long)voxel->vertices, (unsigned long)voxel->spriteUpdates,
        (unsigned long)voxel->dropped,
        voxel->linearFree >> 10, voxel->vramFree >> 10,
        (unsigned long)voxel->errors,
        voxel->meshMs, voxel->meshPeakMs,
        (unsigned long long)((sLastFrame - sStart) / 1000));
    (void)aPresses; (void)checks;
    CtrLog_DrawOverlay(text);
}

void CtrPlatform_Shutdown(void)
{
    if (!sInitialized)
        return;
    sInitialized = false;
    /* The last segment and what the GPU's memory holds, before it is freed. */
    CtrProf_Close();
    CtrAssets_StopWarmup();
    CtrSettings_Shutdown();
    if (sHooks.shutdown)
        sHooks.shutdown();
    LocalLink_Shutdown();
    CtrVideo_Shutdown();
    CtrAudio_Shutdown();
    CtrLog_Write(CTR_LOG_BOOT, "clean shutdown, platform frames=%llu", (unsigned long long)sFrames);
    CtrScenario_Close();
    aptUnhook(&sAptHook);
    /* The data pack before the RomFS it may live in (a builder-made CIA's
     * romfs:/hns3ds.pak): left open, the C library's exit closed it after
     * romfsExit had freed its mount, and the app hung on closing (hns552). */
    Port_SaveClose();
    CtrData_Shutdown();
    CtrFs_Shutdown();
    CtrLog_Close();
    gfxExit();
}

/* Before the GPU compositor exists: a plain text screen on the top LCD that
 * tells the player what to do, until START. */
void CtrPlatform_ShowDataError(const char *title, const char *detail)
{
    PrintConsole console;

    consoleInit(GFX_TOP, &console);
    consoleSelect(&console);
    consoleClear();
    printf("\x1b[2;2HHeart & Soul 3DS\n\n\x1b[31m %s\x1b[0m\n\n", title);
    for (const char *line = detail; line && *line;)
    {
        const char *end = strchr(line, '\n');
        int length = end ? (int)(end - line) : (int)strlen(line);
        printf(" %.*s\n", length, line);
        line = end ? end + 1 : NULL;
    }
    if (CtrLog_Enabled())
        printf("\n\n Details: /3ds/hns3ds/port.log");
    printf("\n\n Press START to exit.");
    while (aptMainLoop())
    {
        hidScanInput();
        if (hidKeysDown() & KEY_START)
            break;
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    exit(EXIT_FAILURE);
}

void CtrPlatform_Fatal(const char *reason)
{
    CtrLog_Write(CTR_LOG_ERROR, "%s", reason);
    CtrLog_ShowFatal(reason);
    /* Keep the error visible and lifecycle responsive, without claiming PASS. */
    while (aptMainLoop())
    {
        hidScanInput();
        if (hidKeysDown() & KEY_START)
            break;
        gfxFlushBuffers();
        gfxSwapBuffers();
        gspWaitForVBlank();
    }
    exit(EXIT_FAILURE);
}

/* Marks along a stretch of game code (see port_platform.h): what each step of
 * a map load costs on the console, which an emulator cannot say. */
void Port_ProfileMark(const char *label)
{
    static uint64_t sLast;
    static unsigned sLogged;
    uint64_t now = svcGetSystemTick();
    float ms = sLast ? (float)((now - sLast) * 1000.0 / SYSCLOCK_ARM11) : 0.0f;

    sLast = now;
    if (ms >= 0.8f && ms < 200.0f && sLogged < 400)
    {
        ++sLogged;
        CtrLog_Write(CTR_LOG_VIDEO, "PROF %s %.1f ms", label, ms);
    }
}

/* Buckets along a path that runs every frame (the game's VBlank handler):
 * Port_ProfBegin starts the clock, Port_ProfAcc(name) charges the time since
 * the previous call to `name`; averaged and logged every 600 frames. */
#define PROF_BUCKETS 12
static struct { const char *name; uint64_t ticks; } sProf[PROF_BUCKETS];
static uint64_t sProfLast;
static unsigned sProfFrames;

void Port_ProfBegin(void)
{
    if (sProfFrames >= 600)
    {
        char text[256] = "";   /* no bucket named: logged empty, not garbage */
        size_t used = 0;

        for (unsigned i = 0; i < PROF_BUCKETS && sProf[i].name != NULL && used < sizeof(text) - 32; ++i)
        {
            used += (size_t)snprintf(text + used, sizeof(text) - used, " %s=%.2f", sProf[i].name,
                                     sProf[i].ticks * 1000.0 / SYSCLOCK_ARM11 / sProfFrames);
            sProf[i].ticks = 0;
        }
        CtrLog_Write(CTR_LOG_VIDEO, "PROF vblank handler (ms/frame):%s", text);
        sProfFrames = 0;
    }
    ++sProfFrames;
    sProfLast = svcGetSystemTick();
}

void Port_ProfAcc(const char *name)
{
    uint64_t now = svcGetSystemTick();

    for (unsigned i = 0; i < PROF_BUCKETS; ++i)
    {
        if (sProf[i].name == name || sProf[i].name == NULL)
        {
            sProf[i].name = name;
            sProf[i].ticks += now - sProfLast;
            break;
        }
    }
    sProfLast = now;
}
