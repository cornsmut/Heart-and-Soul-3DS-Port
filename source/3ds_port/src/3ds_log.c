#include <3ds.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <unistd.h>
#include "3ds_bottom.h"
#include "3ds_log.h"

static PrintConsole sConsole;
static PrintConsole sOverlay;
static bool sOverlayVisible;
static const char *const sTags[] =
{
    "BOOT", "VIDEO", "INPUT", "FS", "AUDIO", "GAME", "ERROR"
};

/*
 * The SD card is written by a thread of its own. Written from the caller, as
 * it used to be, every flush stalled whatever frame happened to log: an SD
 * write takes anything from a millisecond to half a second on real hardware
 * (the card's own housekeeping), and an error flushed at once, so a failure
 * logged every frame brought the game to a crawl by itself. Callers now only
 * copy the line into a ring; the writer drains it below the game's priority,
 * so it runs while the game waits for the display.
 *
 * Errors and lifecycle lines still reach the card promptly - the writer is
 * woken for them - and the ring is drained on close. A full ring drops lines
 * and says how many, rather than make a caller wait for the card.
 */
#define LOG_RING (32 * 1024)
#define LOG_FLUSH_MS 2000

static FILE *sFile;
static char sRing[LOG_RING];
static unsigned sHead, sTail;   /* written at sHead, drained from sTail */
static unsigned sDropped;
static LightLock sLock;
/* Held for a whole drain, so that two threads draining inline (no writer
 * thread) never share the chunk buffer or close the file twice; and around
 * the console, which the overlay and a fatal error both draw on. */
static LightLock sDrainLock, sConsoleLock;
static LightEvent sWake;
static Thread sWriter;
static volatile bool sQuit;

static unsigned RingUsed(void)
{
    return (sHead - sTail + LOG_RING) % LOG_RING;
}

static void RingPut(const char *text, unsigned length)
{
    if (length >= LOG_RING - RingUsed())
    {
        ++sDropped;
        return;
    }
    for (unsigned i = 0; i < length; ++i)
    {
        sRing[sHead] = text[i];
        sHead = (sHead + 1) % LOG_RING;
    }
}

/*
 * perf.bin: the frame profiler's fixed-size records (3ds_prof.c), in a ring
 * of their own so that a burst of text never pushes them out, drained by the
 * same thread after the text.
 */
#define BIN_RING (64 * 1024)
static FILE *sBinFile;
static uint8_t sBinRing[BIN_RING];
static unsigned sBinHead, sBinTail, sBinDropped;
static void Drain(void);
static void StartWatch(void);

void CtrLog_WriteBinary(const void *data, unsigned size)
{
    const uint8_t *bytes = data;

    if (sBinFile == NULL)
        return;
    LightLock_Lock(&sLock);
    if (size >= BIN_RING - (sBinHead - sBinTail + BIN_RING) % BIN_RING)
        ++sBinDropped;
    else
        for (unsigned i = 0; i < size; ++i)
        {
            sBinRing[sBinHead] = bytes[i];
            sBinHead = (sBinHead + 1) % BIN_RING;
        }
    LightLock_Unlock(&sLock);
    if (sWriter == NULL && (sBinHead - sBinTail + BIN_RING) % BIN_RING > BIN_RING / 2)
        Drain();
}

static void DrainBinary(void)
{
    static uint8_t chunk[4096];

    for (;;)
    {
        unsigned n = 0, dropped;

        LightLock_Lock(&sLock);
        while (sBinTail != sBinHead && n < sizeof(chunk))
        {
            chunk[n++] = sBinRing[sBinTail];
            sBinTail = (sBinTail + 1) % BIN_RING;
        }
        dropped = sBinDropped;
        sBinDropped = 0;
        LightLock_Unlock(&sLock);
        if (dropped != 0 && sFile != NULL)
            fprintf(sFile, "[ERROR] perf.bin ring full: %u records dropped\n", dropped);
        if (n == 0)
            break;
        if (sBinFile != NULL && fwrite(chunk, 1, n, sBinFile) != n)
        {
            fclose(sBinFile);
            sBinFile = NULL;
        }
    }
    if (sBinFile != NULL && fflush(sBinFile) != 0)
    {
        fclose(sBinFile);
        sBinFile = NULL;
    }
}

/* Everything in the ring, out to the card: by the writer, by the closer, or
 * inline by every caller when there is no writer thread. */
static volatile uint64_t sDrainStart, sDrainEnd;

void CtrLog_LastDrain(float *ms, float *agoMs)
{
    uint64_t start = sDrainStart, end = sDrainEnd, now = svcGetSystemTick();

    /* One still under way: its time so far, ended no time ago. */
    if (start > end)
    {
        *ms = (float)(now - start) * 1000.0f / SYSCLOCK_ARM11;
        *agoMs = 0.0f;
        return;
    }
    *ms = (float)(end - start) * 1000.0f / SYSCLOCK_ARM11;
    *agoMs = end != 0 ? (float)(now - end) * 1000.0f / SYSCLOCK_ARM11 : 1.0e6f;
}

/* A write the card refused (the PC reading the file through the emulator's
 * SD folder, a moment's lock): the file shut, and opened again for appending
 * at the next flush, not left shut for the rest of the session (the scene
 * tour's log stopped there, the game running on: hns657). */
static bool sReopen;

static void ReopenLog(void)
{
    if (sFile != NULL || !sReopen)
        return;
    sFile = fopen("sdmc:/3ds/hns3ds/port.log", "a");
    if (sFile != NULL)
    {
        setvbuf(sFile, NULL, _IONBF, 0);
        fputs("[ERROR] log: a write failed; the file was opened again\n", sFile);
    }
}

/* Counted by CtrLog_Heartbeat once a frame; 0 until the first frame. */
static volatile u32 sBeat;

static void Drain(void)
{
    static char chunk[4096];

    LightLock_Lock(&sDrainLock);
    sDrainStart = svcGetSystemTick();
    ReopenLog();
    for (;;)
    {
        unsigned n = 0, dropped;

        LightLock_Lock(&sLock);
        while (sTail != sHead && n < sizeof(chunk))
        {
            chunk[n++] = sRing[sTail];
            sTail = (sTail + 1) % LOG_RING;
        }
        dropped = sDropped;
        sDropped = 0;
        LightLock_Unlock(&sLock);
        if (dropped != 0 && sFile != NULL)
            fprintf(sFile, "[ERROR] log ring full: %u lines dropped\n", dropped);
        if (n == 0)
            break;
        if (sFile != NULL && fwrite(chunk, 1, n, sFile) != n)
        {
            fclose(sFile);
            sFile = NULL;
            sReopen = true;
        }
    }
    if (sFile != NULL && fflush(sFile) != 0)
    {
        fclose(sFile);
        sFile = NULL;
        sReopen = true;
    }
    /* hns812: until the first frame, each line goes through to the card
     * itself (FS_WRITE_FLUSH). An emulator holds unflushed writes in memory
     * and drops them when it is closed: Manic EMU's log stopped at the audio
     * set-up with the start-up's stopping point unwritten. */
    if (sFile != NULL && sBeat == 0)
        fsync(fileno(sFile));
    DrainBinary();
    sDrainEnd = svcGetSystemTick();
    LightLock_Unlock(&sDrainLock);
}

static void Writer(void *arg)
{
    (void)arg;
    while (!sQuit)
    {
        LightEvent_WaitTimeout(&sWake, (s64)LOG_FLUSH_MS * 1000000);
        Drain();
    }
}

/*
 * The bottom screen belongs to the game's own features, so no console is made
 * there. What the game and the platform layer print to stdout/stderr (bios.c
 * reports bad pointers with printf, for one) goes into the log a line at a time
 * instead of onto a screen. A console is only made for a fatal error, or for
 * the diagnostic overlay if it is ever turned back on.
 */
static bool sConsoleReady;
static char sStdLine[256];
static unsigned sStdLength;
static LightLock sStdLock;

static ssize_t StdWrite(struct _reent *r, void *fd, const char *ptr, size_t len)
{
    (void)r; (void)fd;
    LightLock_Lock(&sStdLock);
    for (size_t i = 0; i < len; ++i)
    {
        char c = ptr[i];
        if (c != '\n' && c != '\r' && sStdLength < sizeof(sStdLine) - 1)
            sStdLine[sStdLength++] = c;
        if ((c == '\n' || sStdLength == sizeof(sStdLine) - 1) && sStdLength != 0)
        {
            sStdLine[sStdLength] = 0;
            sStdLength = 0;
            CtrLog_Write(CTR_LOG_GAME, "%s", sStdLine);
        }
    }
    LightLock_Unlock(&sStdLock);
    return (ssize_t)len;
}

static const devoptab_t sStdLog = { .name = "log", .write_r = StdWrite };

static void EnsureConsole(void)
{
    if (sConsoleReady) return;
    consoleInit(GFX_BOTTOM, &sConsole);
    CtrBottom_SingleBuffer();
    sConsoleReady = true;
}

/* Nothing draws the bottom screen until a feature does: leave it black. */
static void ClearBottomScreen(void)
{
    gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);
    memset(gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL), 0, 320 * 240 * 2);
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();
}

/* One session per file: the last one is kept as port-prev.log, so the log
 * never grows without bound and a crash is still readable after relaunch.
 * perf.bin (the frame profiler's records) only with debug.txt. */
static bool sDebugMarker;

static void OpenLogFiles(bool perf)
{
    s32 priority = 0x30;

    remove("sdmc:/3ds/hns3ds/port-prev.log");
    rename("sdmc:/3ds/hns3ds/port.log", "sdmc:/3ds/hns3ds/port-prev.log");
    sFile = fopen("sdmc:/3ds/hns3ds/port.log", "w");
    if (perf && sFile != NULL)
    {
        remove("sdmc:/3ds/hns3ds/perf-prev.bin");
        rename("sdmc:/3ds/hns3ds/perf.bin", "sdmc:/3ds/hns3ds/perf-prev.bin");
        sBinFile = fopen("sdmc:/3ds/hns3ds/perf.bin", "wb");
    }
    if (sBinFile)
        setvbuf(sBinFile, NULL, _IONBF, 0);
    if (sFile)
    {
        /* The ring already batches; a second buffer would only copy twice. */
        setvbuf(sFile, NULL, _IONBF, 0);
        svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
        sWriter = threadCreate(Writer, NULL, 8 * 1024,
                               priority + 2 <= 0x3F ? priority + 2 : 0x3F, -2, false);
    }
}

bool CtrLog_StartSetupLog(void)
{
    if (sFile != NULL)
        return false;
    OpenLogFiles(false);
    if (sFile == NULL)
        return false;
    CtrLog_Write(CTR_LOG_BOOT, "--- new session ---");
    CtrLog_Write(CTR_LOG_FS, "SD log started by the first-start setup (no debug.txt)");
    return true;
}

void CtrLog_KeepLogging(void)
{
    FILE *marker = fopen(CTR_LOG_DEBUG_MARKER, "r");

    if (marker != NULL)
    {
        fclose(marker);
        return;
    }
    marker = fopen(CTR_LOG_DEBUG_MARKER, "w");
    if (marker != NULL)
    {
        fputs("While this file exists the game writes port.log (and perf.bin) here.\n"
              "It was made because the first-start setup failed; delete it once the game runs.\n", marker);
        fclose(marker);
        CtrLog_Write(CTR_LOG_FS, "created " CTR_LOG_DEBUG_MARKER ": the next starts keep logging");
    }
}

void CtrLog_Init(void)
{
    s32 priority = 0x30;

    LightLock_Init(&sStdLock);
    ClearBottomScreen();
    devoptab_list[STD_OUT] = &sStdLog;
    devoptab_list[STD_ERR] = &sStdLog;
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    mkdir("sdmc:/3ds", 0777);
    mkdir("sdmc:/3ds/hns3ds", 0777);
    LightLock_Init(&sLock);
    LightLock_Init(&sDrainLock);
    LightLock_Init(&sConsoleLock);
    LightEvent_Init(&sWake, RESET_ONESHOT);
    sHead = sTail = sDropped = 0;
    sQuit = false;
    /* No log file unless sdmc:/3ds/hns3ds/debug.txt exists: players never
     * pay for SD writes; to diagnose, create that file (any content). The
     * first-start setup opens it by itself (CtrLog_StartSetupLog). */
    sFile = NULL;
    sBinHead = sBinTail = sBinDropped = 0;
    {
        FILE *marker = fopen(CTR_LOG_DEBUG_MARKER, "r");

        if (marker != NULL)
        {
            fclose(marker);
            sDebugMarker = true;
            OpenLogFiles(true);
        }
    }
    (void)priority;
    StartWatch();
    CtrLog_Write(CTR_LOG_BOOT, "--- new session ---");
    CtrLog_Write(CTR_LOG_FS, "SD log %s", sFile == NULL ? "disabled (no debug.txt) or unavailable"
                                         : sWriter != NULL ? "ready" : "ready, written inline");
}

bool CtrLog_DebugMarker(void)
{
    return sDebugMarker;
}

bool CtrLog_Enabled(void)
{
    return sFile != NULL;
}

void CtrLog_Write(CtrLogCategory category, const char *format, ...)
{
    char message[384];
    char line[416];
    va_list args;
    unsigned tag = (unsigned)category;
    int length;
    /* Without debug.txt there is nowhere for the line to go: a player's
     * console skips the formatting (floats through vfprintf are slow on the
     * ARM11) and the debug-output SVC altogether. */
    if (sFile == NULL)
        return;
    if (tag >= sizeof(sTags) / sizeof(sTags[0]))
        tag = CTR_LOG_ERROR;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    length = snprintf(line, sizeof(line), "[%s] %s\n", sTags[tag], message);
    if (length < 0)
        return;
    if (length >= (int)sizeof(line))
    {
        /* Truncated: still a line of its own in port.log. */
        length = sizeof(line) - 1;
        line[length - 1] = '\n';
    }
    /* The bottom screen no longer mirrors the log: only the debug output and
     * the SD file receive it, and the screen is left to the overlay. */
    svcOutputDebugString(line, length);
    if (sFile == NULL)
        return;
    LightLock_Lock(&sLock);
    RingPut(line, (unsigned)length);
    LightLock_Unlock(&sLock);
    if (sWriter == NULL)
    {
        /* No thread: write inline, but in batches, not one SD write per line. */
        if (tag == CTR_LOG_BOOT || tag == CTR_LOG_ERROR || RingUsed() > LOG_RING / 2)
            Drain();
    }
    else if (sBeat == 0)
    {
        /* hns812: during start-up, written at once by the writing thread
         * itself: the writer thread runs below the game's priority and a
         * start-up that never ends would keep its lines in the ring. */
        Drain();
    }
    else if (tag == CTR_LOG_BOOT || tag == CTR_LOG_ERROR)
    {
        /* Prompt, but an error logged every frame must not keep the card busy. */
        static uint64_t sLastWake;
        uint64_t now = svcGetSystemTick();

        if (tag == CTR_LOG_BOOT || now - sLastWake > SYSCLOCK_ARM11 / 4)
        {
            sLastWake = now;
            LightEvent_Signal(&sWake);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Freezes: the hang watchdog and the crash report                          */
/* ------------------------------------------------------------------------ */

static void (*volatile sReport)(unsigned sp);
static Thread sWatch;
static s32 sWriterPriority = 0x3F, sUrgentPriority = 0x18;
static volatile bool sPaused;
static aptHookCookie sAptCookie;

void CtrLog_Heartbeat(void)
{
    ++sBeat;
}

void CtrLog_SetStateReport(void (*report)(unsigned sp))
{
    sReport = report;
}

/* The writer above the game thread (a freeze), or back below it. */
static void WriterUrgent(bool urgent)
{
    if (sWriter == NULL)
        return;
    svcSetThreadPriority(threadGetHandle(sWriter), urgent ? sUrgentPriority : sWriterPriority);
    LightEvent_Signal(&sWake);
}

/* The HOME menu and sleep stop the frames and are no freeze. */
static void AptHook(APT_HookType hook, void *param)
{
    (void)param;
    if (hook == APTHOOK_ONSUSPEND || hook == APTHOOK_ONSLEEP)
        sPaused = true;
    else if (hook == APTHOOK_ONRESTORE || hook == APTHOOK_ONWAKEUP)
        sPaused = false;
}

#define WATCH_STALL_S 3.0f
#define WATCH_AGAIN_S 10.0f

static void Watch(void *arg)
{
    u32 last = sBeat;
    uint64_t since = svcGetSystemTick(), reported = 0;
    bool stuck = false;

    (void)arg;
    while (!sQuit)
    {
        svcSleepThread(500000000LL);
        uint64_t now = svcGetSystemTick();
        u32 beat = sBeat;

        /* hns816: hns812's start-up note every 20 s is gone: Manic EMU's first
         * start stopped twice at the same point, about when it would first
         * have been written from this thread. */
        /* Not before the first frame: the start-up's loading is no freeze. */
        if (beat != last || sPaused || beat == 0)
        {
            if (stuck && beat != last)
            {
                CtrLog_Write(CTR_LOG_ERROR, "watchdog: frames again after %.1f s",
                             (float)((now - since) / (double)SYSCLOCK_ARM11));
                WriterUrgent(false);
            }
            stuck = false;
            last = beat;
            since = now;
            continue;
        }
        float stalled = (float)((now - since) / (double)SYSCLOCK_ARM11);

        if (stalled < WATCH_STALL_S || (stuck && (now - reported) / (double)SYSCLOCK_ARM11 < WATCH_AGAIN_S))
            continue;
        CtrLog_Write(CTR_LOG_ERROR, "watchdog: FROZEN - no frame finished for %.1f s (%lu frames before)",
                     stalled, (unsigned long)beat);
        if (sReport)
            sReport(0);
        stuck = true;
        reported = now;
        WriterUrgent(true);
    }
}

extern volatile unsigned gCtrFrameSp;
extern char __ctr_text_start[], __ctr_text_end[];

/*
 * The stuck thread's stack, as code addresses: from its stack pointer when
 * a crash gives it, else from 8 KB under where a frame's callbacks start,
 * up to just above that. With no frame pointers this is a scan, not a
 * walk: return addresses of the calls under way are all in it (the calls
 * nearest the top first), with leftovers of finished calls lower down.
 * Only inside the memory the stack is mapped in.
 */
void CtrLog_ReportStack(unsigned sp)
{
    unsigned top = gCtrFrameSp, from, to, text0 = (unsigned)(uintptr_t)__ctr_text_start,
             text1 = (unsigned)(uintptr_t)__ctr_text_end;
    MemInfo mem;
    PageInfo page;
    char line[360];
    int n = 0, lines = 0;

    if (top == 0)
        return;
    from = sp ? sp : top - 8192;
    to = top + 512;
    if (R_FAILED(svcQueryMemory(&mem, &page, top)) || !(mem.perm & MEMPERM_READ))
        return;
    if (from < mem.base_addr) from = (unsigned)mem.base_addr;
    if (to > mem.base_addr + mem.size) to = (unsigned)(mem.base_addr + mem.size);
    CtrLog_Write(CTR_LOG_ERROR, "stack: frame sp %08x, scanned %08x-%08x, code addresses from the top:", top,
                 from, to);
    for (unsigned a = (to - 4) & ~3u; a >= from && lines < 12; a -= 4)
    {
        unsigned w = *(const volatile unsigned *)(uintptr_t)a;

        if (w < text0 || w >= text1)
            continue;
        n += snprintf(line + n, sizeof(line) - n, " %+d:%08x", (int)(a - top), w);
        if (n > (int)sizeof(line) - 24)
        {
            CtrLog_Write(CTR_LOG_ERROR, "stack:%s", line);
            n = 0;
            ++lines;
        }
    }
    if (n)
        CtrLog_Write(CTR_LOG_ERROR, "stack:%s", line);
}

static const char *const sCrashTypes[] = {"prefetch abort", "data abort", "undefined instruction", "VFP"};
static u8 sCrashStack[0x4000] __attribute__((aligned(8)));

static void __attribute__((noreturn)) Crash(ERRF_ExceptionInfo *info, CpuRegisters *regs)
{
    unsigned type = (unsigned)info->type;

    CtrLog_Write(CTR_LOG_ERROR, "CRASH: %s at pc=%08lx lr=%08lx sp=%08lx cpsr=%08lx far=%08lx fsr=%08lx "
                 "(%lu frames)", type < 4 ? sCrashTypes[type] : "exception", (unsigned long)regs->pc,
                 (unsigned long)regs->lr, (unsigned long)regs->sp, (unsigned long)regs->cpsr,
                 (unsigned long)info->far, (unsigned long)info->fsr, (unsigned long)sBeat);
    CtrLog_Write(CTR_LOG_ERROR, "CRASH: r0=%08lx r1=%08lx r2=%08lx r3=%08lx r4=%08lx r5=%08lx r6=%08lx",
                 (unsigned long)regs->r[0], (unsigned long)regs->r[1], (unsigned long)regs->r[2],
                 (unsigned long)regs->r[3], (unsigned long)regs->r[4], (unsigned long)regs->r[5],
                 (unsigned long)regs->r[6]);
    CtrLog_Write(CTR_LOG_ERROR, "CRASH: r7=%08lx r8=%08lx r9=%08lx r10=%08lx r11=%08lx r12=%08lx",
                 (unsigned long)regs->r[7], (unsigned long)regs->r[8], (unsigned long)regs->r[9],
                 (unsigned long)regs->r[10], (unsigned long)regs->r[11], (unsigned long)regs->r[12]);
    if (sReport)
        sReport((unsigned)regs->sp);
    /* The watchdog would only add a hang to it. */
    sReport = NULL;
    WriterUrgent(true);
    for (;;)
        svcSleepThread(1000000000LL);
}

void CtrLog_CatchCrashes(void)
{
    if (sFile == NULL)
        return;
    threadOnException(Crash, sCrashStack + sizeof(sCrashStack), WRITE_DATA_TO_HANDLER_STACK);
    CtrLog_Write(CTR_LOG_BOOT, "crash report and hang watchdog %s", sWatch ? "on" : "on (no watchdog thread)");
}

static void StartWatch(void)
{
    s32 game = 0x30;

    if (sFile == NULL || sWriter == NULL)
        return;
    svcGetThreadPriority(&game, CUR_THREAD_HANDLE);
    sWriterPriority = game + 2 <= 0x3F ? game + 2 : 0x3F;
    sUrgentPriority = game - 1 >= 0x18 ? game - 1 : 0x18;
    aptHook(&sAptCookie, AptHook, NULL);
    sWatch = threadCreate(Watch, NULL, 8 * 1024, sUrgentPriority, -2, false);
}

void CtrLog_Close(void)
{
    if (sWatch != NULL)
    {
        sQuit = true;
        threadJoin(sWatch, U64_MAX);
        threadFree(sWatch);
        sWatch = NULL;
        aptUnhook(&sAptCookie);
    }
    if (sWriter != NULL)
    {
        sQuit = true;
        LightEvent_Signal(&sWake);
        threadJoin(sWriter, U64_MAX);
        threadFree(sWriter);
        sWriter = NULL;
    }
    Drain();
    if (sFile)
        fclose(sFile);
    sFile = NULL;
    if (sBinFile)
        fclose(sBinFile);
    sBinFile = NULL;
}

void CtrLog_SetOverlay(bool enabled)
{
    LightLock_Lock(&sConsoleLock);
    sOverlayVisible = enabled;
    /* Hidden and never shown: no console, nothing on the bottom screen. */
    if (!enabled && !sConsoleReady)
    {
        LightLock_Unlock(&sConsoleLock);
        return;
    }
    EnsureConsole();
    consoleSelect(&sConsole);
    consoleSetWindow(&sConsole, 0, 0, 40, 30);
    consoleClear();
    /* Without the log rows the overlay has the whole screen. */
    sOverlay = sConsole;
    LightLock_Unlock(&sConsoleLock);
}

/* With the log off the screen, a fatal error would otherwise leave it blank. */
void CtrLog_ShowFatal(const char *reason)
{
    LightLock_Lock(&sConsoleLock);
    sOverlayVisible = false;
    EnsureConsole();
    consoleSelect(&sConsole);
    consoleSetWindow(&sConsole, 0, 0, 40, 30);
    consoleClear();
    printf("\x1b[1;1HFATAL: %.32s", reason);
    printf("\x1b[3;1HLog (if debug.txt exists): port.log");
    printf("\x1b[5;1HSTART: exit");
    LightLock_Unlock(&sConsoleLock);
}

void CtrLog_DrawOverlay(const char *text)
{
    if (!sOverlayVisible) return;
    LightLock_Lock(&sConsoleLock);
    consoleSelect(&sOverlay);
    /* libctru flushes BOTH LCD buffers at every newline. Position rows with
     * ANSI instead: the GPU frame-end flush covers the completed overlay. */
    unsigned row = 1;
    while (*text && row <= 30)
    {
        const char *end = strchr(text, '\n');
        size_t length = end ? (size_t)(end - text) : strlen(text);
        char line[41];
        size_t visible = length < 40 ? length : 40;
        memset(line, ' ', 40);
        memcpy(line, text, visible);
        line[40] = 0;
        printf("\x1b[%u;1H%s", row++, line);
        text += length;
        if (*text == '\n') ++text;
    }
    consoleSelect(&sConsole);
    LightLock_Unlock(&sConsoleLock);
}

/*
 * hns874: one line at start saying whether this log comes from an emulator
 * whose CPU interpreter gets division by a constant wrong. Azahar with its
 * CPU JIT off (and Manic EMU on an iPhone, which runs Azahar that way) gives
 * 2720 / 100 = 0, and that is what puts wrong pieces on the slot reels. The
 * compiler turns these divisions into smmul (multiply-high); each answer is
 * checked with a plain multiply. Nothing in the game changes: it only logs.
 */
void CtrLog_CpuMathCheck(void)
{
    static volatile int sX;
    unsigned wrong = 0, total = 0;
    int firstX = -1, firstD = 0, firstGot = 0;

    for (int x = 0; x <= 20000; x += 4)
    {
        int v, q;

        sX = x;
        v = sX;
        q = v / 100;
        total++;
        if (!(q * 100 <= v && v < (q + 1) * 100))
        {
            if (!wrong++) firstX = v, firstD = 100, firstGot = q;
        }
        sX = x;
        v = sX;
        q = v / 60;
        total++;
        if (!(q * 60 <= v && v < (q + 1) * 60))
        {
            if (!wrong++) firstX = v, firstD = 60, firstGot = q;
        }
    }
    if (!wrong)
        CtrLog_Write(CTR_LOG_BOOT, "cpu: math check ok (%u of %u): a 3DS, or an emulator with its CPU JIT on", total, total);
    else
        CtrLog_Write(CTR_LOG_BOOT, "cpu: math check %u wrong of %u (first %d/%d gave %d): an emulator with its CPU JIT off "
                     "(Azahar's interpreter, as Manic EMU on iPhone); the slot reels will show wrong pieces",
                     wrong, total, firstX, firstD, firstGot);
}
