/*
 * The save's writes to the SD card, on a thread of their own (3ds_compat.c's
 * Port_WriteFlash hands them over).
 */
#include <3ds.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "3ds_log.h"
#include "3ds_save.h"

/*
 * Saves go to the card on a thread of their own. Written in the game's frame,
 * a save's ~30 writes stood the game and its music still: 277 ms on an Old
 * 3DS opening and closing the file for each (hns580), 135 ms with it kept
 * open (hns581). Now each write goes into the mirror at once (the game reads
 * and verifies from it) and a copy of it into a queue; the thread writes them
 * in the order they came, each flushed, with the file kept open. Before the
 * console sleeps or suspends and before exit the queue is emptied and the
 * file closed (Port_SaveClose). A write that fails is logged, and the game's
 * next write is told it failed, so it reports the save as failed.
 */

typedef struct SaveJob
{
    struct SaveJob *next;
    u32 offset, size;
    u8 data[];
} SaveJob;

static FILE *sSaveFile;
static const char *sPath;
static uint8_t *sMirror;
static uint32_t sMirrorSize, sTrailerMax;
static LightLock sSaveLock;
static LightEvent sSaveWake;
static SaveJob *sSaveHead, *sSaveTail;
static volatile bool sSaveBusy, sSaveFailed;
static bool sSaveThreadUp;

static void CloseSaveFile(void)
{
    if (sSaveFile)
        fclose(sSaveFile);
    sSaveFile = NULL;
}

/* One write to the card, on the save thread. */
static bool SaveToCard(u32 offset, const void *data, u32 size)
{
    FILE *file = sSaveFile;
    long fileSize;
    bool ok, grown = false;

    if (file == NULL)
    {
        file = fopen(sPath, "r+b");
        if (file == NULL && errno == ENOENT)
            file = fopen(sPath, "w+b");
        if (file == NULL)
            return false;
        sSaveFile = file;
        /* Writing past the end of a short file would leave a hole, so the image
         * is grown first (from the mirror: what the file should already hold
         * outside the range) and only then is the range written. */
        ok = fseek(file, 0, SEEK_END) == 0;
        fileSize = ok ? ftell(file) : -1;
        /* longer than the flash: the trailer after it (Port_SaveInit) stays */
        ok = fileSize >= 0 && (u32)fileSize <= sMirrorSize + sTrailerMax;
        if (ok && (u32)fileSize < sMirrorSize)
        {
            u32 remaining = sMirrorSize - (u32)fileSize;

            LightLock_Lock(&sSaveLock);
            ok = fwrite(sMirror + fileSize, 1, remaining, file) == remaining;
            LightLock_Unlock(&sSaveLock);
            grown = true;
        }
        if (!ok)
        {
            CloseSaveFile();
            return false;
        }
    }
    ok = fseek(file, (long)offset, SEEK_SET) == 0 && fwrite(data, 1, size, file) == size && fflush(file) == 0;
    /* A file that had to be grown is closed, so its new size is on the card. */
    if (!ok || grown)
    {
        sSaveFile = NULL;
        if (fclose(file) != 0)
            ok = false;
    }
    return ok;
}

static void SaveThread(void *arg)
{
    (void)arg;
    for (;;)
    {
        SaveJob *job;

        LightEvent_Wait(&sSaveWake);
        for (;;)
        {
            LightLock_Lock(&sSaveLock);
            job = sSaveHead;
            if (job)
            {
                sSaveHead = job->next;
                if (!sSaveHead)
                    sSaveTail = NULL;
                sSaveBusy = true;
            }
            LightLock_Unlock(&sSaveLock);
            if (!job)
                break;
            if (!SaveToCard(job->offset, job->data, job->size))
            {
                sSaveFailed = true;
                CtrLog_Write(CTR_LOG_ERROR, "save write failed: offset=%lu size=%lu errno=%d",
                             (unsigned long)job->offset, (unsigned long)job->size, errno);
            }
            else if (job->size > 1)
                /* One line per sector the game writes (its one-byte signature
                 * writes aren't counted), so a save can be traced in the log. */
                CtrLog_Write(CTR_LOG_FS, "save sector %lu written (%lu bytes)",
                             (unsigned long)(job->offset / 0x1000), (unsigned long)job->size);
            free(job);
            sSaveBusy = false;
        }
    }
}

static bool StartSaveThread(void)
{
    s32 priority = 0x30;

    if (sSaveThreadUp)
        return true;
    LightLock_Init(&sSaveLock);
    LightEvent_Init(&sSaveWake, RESET_ONESHOT);
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    /* Just below the game: the card's waits leave it the CPU. */
    if (!threadCreate(SaveThread, NULL, 16 * 1024, priority < 0x3F ? priority + 1 : 0x3F, -2, true))
        return false;
    sSaveThreadUp = true;
    return true;
}

bool CtrSave_Write(const char *path, uint8_t *mirror, uint32_t mirrorSize, uint32_t trailerMax,
                   uint32_t offset, const void *data, uint32_t size)
{
    SaveJob *job;

    sPath = path;
    sMirror = mirror;
    sMirrorSize = mirrorSize;
    sTrailerMax = trailerMax;
    if (sSaveFailed)
    {
        sSaveFailed = false;
        return false;
    }
    job = malloc(sizeof(*job) + size);
    if (!job || !StartSaveThread())
    {
        free(job);
        CtrLog_Write(CTR_LOG_ERROR, "save write failed: no memory or thread (offset=%lu size=%lu)",
                     (unsigned long)offset, (unsigned long)size);
        return false;
    }
    job->next = NULL;
    job->offset = offset;
    job->size = size;
    memcpy(job->data, data, size);
    LightLock_Lock(&sSaveLock);
    memmove(sMirror + offset, data, size);
    if (sSaveTail)
        sSaveTail->next = job;
    else
        sSaveHead = job;
    sSaveTail = job;
    LightLock_Unlock(&sSaveLock);
    LightEvent_Signal(&sSaveWake);
    return true;
}

/* Every queued write on the card and the file closed: before the console
 * sleeps or suspends (it may be switched off there) and at exit. */
void CtrSave_Drain(void)
{
    if (sSaveThreadUp)
    {
        u64 start = svcGetSystemTick();

        for (;;)
        {
            bool idle;

            LightLock_Lock(&sSaveLock);
            idle = sSaveHead == NULL && !sSaveBusy;
            LightLock_Unlock(&sSaveLock);
            if (idle)
                break;
            svcSleepThread(1000000LL);
        }
        if (svcGetSystemTick() - start > SYSCLOCK_ARM11 / 100)
            CtrLog_Write(CTR_LOG_FS, "save: waited %.0f ms for the card", (double)(svcGetSystemTick() - start) * 1000.0 / SYSCLOCK_ARM11);
    }
    CloseSaveFile();
}

