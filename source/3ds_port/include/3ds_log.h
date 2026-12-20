#ifndef CTR_LOG_H
#define CTR_LOG_H
#include <stdbool.h>

typedef enum
{
    CTR_LOG_BOOT, CTR_LOG_VIDEO, CTR_LOG_INPUT, CTR_LOG_FS,
    CTR_LOG_AUDIO, CTR_LOG_GAME, CTR_LOG_ERROR
} CtrLogCategory;

void CtrLog_Init(void);
/* hns874: logs whether the CPU gets division by a constant right (an emulator with its JIT off does not). */
void CtrLog_CpuMathCheck(void);
void CtrLog_Close(void);
/* The last drain of the log to the card: how long it took and how long ago it
 * ended, in ms (0 and a large age before the first). */
void CtrLog_LastDrain(float *ms, float *agoMs);
void CtrLog_SetOverlay(bool enabled);
void CtrLog_DrawOverlay(const char *text);
void CtrLog_ShowFatal(const char *reason);
#define CTR_LOG_DEBUG_MARKER "sdmc:/3ds/hns3ds/debug.txt"

/* The first-start setup (3ds_rombuild_ui.c) logs even without debug.txt:
 * opens port.log if it isn't open (true when it did). */
bool CtrLog_StartSetupLog(void);
/* After a failed setup: creates debug.txt, so the next starts log too. */
void CtrLog_KeepLogging(void);
/* Whether there is a log to write to (debug.txt on the SD card). */
bool CtrLog_Enabled(void);
/* debug.txt was there at start: test aids that cost work (hns668). */
bool CtrLog_DebugMarker(void);
void CtrLog_Write(CtrLogCategory category, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
/* Records for perf.bin (beside port.log, same debug.txt condition): copied
 * into a ring of their own and written by the log's thread. A record that
 * does not fit is dropped whole and counted in port.log. */
void CtrLog_WriteBinary(const void *data, unsigned size);

/*
 * A freeze leaves port.log saying nothing: the writer is a thread below the
 * game's on its core, so a game thread stuck in a loop starves it, and a
 * crash had no handler at all. The game thread beats once a frame; a
 * watchdog above it reports a frame not finished for three seconds, and a
 * crash on the game thread is reported with its registers. Both call the
 * state report (the game's callbacks, the task running) and put the writer
 * above the game until the log is out. Only with debug.txt.
 */
void CtrLog_Heartbeat(void);
/* sp: the stuck thread's stack pointer when known (a crash), else 0. */
void CtrLog_SetStateReport(void (*report)(unsigned sp));
/* The game thread's stack as code addresses, for a report: from sp (a
 * crash), else from under where its frame's callbacks start. */
void CtrLog_ReportStack(unsigned sp);
/* On the game thread, once: its crash handler. */
void CtrLog_CatchCrashes(void);

#endif
