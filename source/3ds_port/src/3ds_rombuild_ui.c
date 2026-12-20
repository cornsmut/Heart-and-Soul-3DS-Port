/*
 * The first start of a release: no data pack yet, so the game makes it from
 * the player's own Heart & Soul ROM on the SD card (3ds_rombuild.c), with a
 * progress screen. Nothing of the game is in the CIA; the ROM stays where the
 * player put it and is only read.
 */

#define _GNU_SOURCE
#include <3ds.h>
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iosupport.h>
#include <sys/stat.h>

#include "3ds_data.h"
#include "3ds_inflate.h"
#include "3ds_platform.h"
#include "3ds_rombuild.h"

#define RECIPE_PATH "romfs:/hns3ds.rcb"
#define ROM_MAX (32u << 20)
#define PART_PATH CTR_DATA_DIR "hns3ds.pak.part"
#define CHUNK_BYTES (256u << 10)

static const char *const sRomDirs[] = {
    CTR_DATA_DIR, "sdmc:/", "sdmc:/roms/gba/", "sdmc:/roms/GBA/", "sdmc:/roms/", "sdmc:/gba/", "sdmc:/GBA/",
};

/* What the player is told when no ROM fits. */
enum { FOUND_NOTHING, FOUND_EMERALD, FOUND_OTHER_HNS, FOUND_ZIP_NO_ROOM, FOUND_ZIP_BAD };

static PrintConsole sConsole;
static const devoptab_t *sSavedOut, *sSavedErr;
static int sLastPercent = -1;
/* The progress screen is up (ScreenOpenWith); left up after a build for the
 * battle backgrounds' step (CtrRomBuild_SideStatus), which closes it. */
static bool sOpen;

bool CtrRomBuild_Available(void)
{
    struct stat st;
    return stat(RECIPE_PATH, &st) == 0;
}

static void Present(void)
{
    gfxFlushBuffers();
    gfxSwapBuffers();
    gspWaitForVBlank();
}

static void ScreenOpenWith(const char *heading)
{
    sSavedOut = devoptab_list[STD_OUT];
    sSavedErr = devoptab_list[STD_ERR];
    consoleInit(GFX_TOP, &sConsole);
    consoleSelect(&sConsole);
    consoleClear();
    sOpen = true;
    printf("\x1b[2;2HHeart & Soul 3DS");
    printf("\x1b[4;2H\x1b[33m%s\x1b[0m", heading);
    printf("\x1b[5;2Hfrom your Pokemon Heart & Soul ROM.");
    Present();
}

static void ScreenOpen(void)
{
    ScreenOpenWith("First start: making the game's data");
}

/* Back to what the game expects: the top screen at BGR8, double buffered
 * (CtrPlatform_Init), and standard output to the log. Not after a failure:
 * CtrPlatform_ShowDataError prints the message to this console next, and
 * libctru's consoleInit sets standard output only the first time, so with
 * the log's output back the message would reach the log alone and the
 * screen stay black (hns561 on a New 3DS XL). */
static void ScreenClose(bool ok)
{
    if (!ok)
        return;
    sOpen = false;
    consoleClear();
    Present();
    devoptab_list[STD_OUT] = sSavedOut;
    devoptab_list[STD_ERR] = sSavedErr;
    gfxSetScreenFormat(GFX_TOP, GSP_BGR8_OES);
    gfxSetDoubleBuffering(GFX_TOP, true);
    Present();
}

/* hns816: when the program started, for the read lines' times. */
static u64 sBootMs;

static void Status(const char *text)
{
    printf("\x1b[8;2H\x1b[K%.46s", text);
    Present();
}

static void Bar(int percent)
{
    char bar[41];
    int fill = 0;

    if (percent == sLastPercent)
        return;
    sLastPercent = percent;
    /* hns822: the bar's length counted up, not divided. Manic EMU (iPhone)
     * worked percent * 40 / 100 out as about percent * 40 / 32 (50 at 40%,
     * hns821's log), and filling a 41-byte bar that long crashed it 40% into
     * the first start's ROM read. Clamped too, whatever a percent gives. */
    while (fill < 40 && (fill + 1) * 100 <= percent * 40)
        ++fill;
    if (fill < 0) fill = 0;
    if (fill > 40) fill = 40;
    memset(bar, '=', (size_t)fill);
    memset(bar + fill, '.', (size_t)(40 - fill));
    bar[40] = 0;
    printf("\x1b[10;2H[%s] %3d%%", bar, percent);
    printf("\x1b[13;2HKeep the console on. This takes about");
    printf("\x1b[14;2Ha minute and happens once per release.");
    Present();
}

static bool Progress(void *context, uint64_t done, uint64_t total)
{
    (void)context;
    Bar((int)(done * 100 / (total ? total : 1)));
    return aptMainLoop();
}

/* The battle backgrounds' finishing step after the data (battle_bg.c,
 * CtrBattleBg_BuildFinished), on the same screen: `text` NULL closes it. */
void CtrRomBuild_SideStatus(const char *text, int32_t percent)
{
    if (text == NULL)
    {
        if (sOpen)
        {
            Status(percent >= 0 ? "Done. Starting the game..." : "The battle backgrounds could not be made.");
            for (int i = 0; i < (percent >= 0 ? 20 : 120) && aptMainLoop(); ++i)
                gspWaitForVBlank();
            ScreenClose(true);
        }
        return;
    }
    if (!sOpen)
        ScreenOpenWith("Finishing the battle backgrounds");
    sLastPercent = -1;
    Status(text);
    if (percent >= 0)
        Bar(percent);
}


static bool EndsWithGba(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && name[n - 4] == '.' && tolower((unsigned char)name[n - 3]) == 'g'
        && tolower((unsigned char)name[n - 2]) == 'b' && tolower((unsigned char)name[n - 1]) == 'a';
}

/* Reads a candidate and hashes it as the PC builder does (padded with 0xFF
 * to 16 or 32 MiB): its padded size if the SHA-1 is the recipe's. With `rom`
 * (ROM_MAX bytes) the ROM is kept there, padding included; without, it is
 * only hashed, in pieces, and the build reads it from the SD card. */
static size_t CheckRom(const char *path, size_t size, uint8_t *rom, uint8_t *chunk, const uint8_t want[20])
{
    FILE *file = fopen(path, "rb");
    size_t done = 0, at;
    uint8_t sha[20];
    CtrSha1 ctx;

    if (file == NULL)
        return 0;
    /* hns814: the first start crashed in Manic EMU somewhere between the
     * memory line and "ROM ... read and checked": each step is logged (the
     * start-up log goes straight to the card since hns812). */
    CtrLog_Write(CTR_LOG_FS, "rombuild: reading %s (%lu bytes, %s)", path, (unsigned long)size,
                 rom != NULL ? "into memory" : "hashing only");
    Status("Reading and checking your ROM");
    sLastPercent = -1;
    CtrSha1_Init(&ctx);
    while (done < size)
    {
        size_t step = size - done > CHUNK_BYTES ? CHUNK_BYTES : size - done;
        uint8_t *into = rom != NULL ? rom + done : chunk;

        if (fread(into, 1, step, file) != step)
            break;
        CtrSha1_Update(&ctx, into, step);
        done += step;
        if ((done & ((1u << 20) - 1)) == 0 || done == size)
            CtrLog_Write(CTR_LOG_FS, "rombuild: read %lu KiB at %llu ms", (unsigned long)(done >> 10),
                         (unsigned long long)(osGetTime() - sBootMs));
        Bar((int)(done * 100 / size));
        if (!aptMainLoop())
            break;
    }
    fclose(file);
    if (done != size)
        return 0;
    memset(chunk, 0xFF, CHUNK_BYTES);
    at = size;
    for (size_t padded = 16u << 20; padded <= ROM_MAX; padded *= 2)
    {
        if (size > padded)
            continue;
        while (at < padded)
        {
            size_t step = padded - at < CHUNK_BYTES ? padded - at : CHUNK_BYTES;
            CtrSha1_Update(&ctx, chunk, step);
            at += step;
        }
        CtrSha1_Final(&ctx, sha);
        if (memcmp(sha, want, 20) == 0)
        {
            if (rom != NULL)
                memset(rom + size, 0xFF, padded - size);
            return padded;
        }
    }
    return 0;
}

static bool EndsWithZip(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && name[n - 4] == '.' && tolower((unsigned char)name[n - 3]) == 'z'
        && tolower((unsigned char)name[n - 2]) == 'i' && tolower((unsigned char)name[n - 1]) == 'p';
}

static bool ZipProgress(void *context, size_t done, size_t total)
{
    (void)context;
    CtrLog_Write(CTR_LOG_FS, "rombuild: unzipped %lu KiB at %llu ms", (unsigned long)(done >> 10),
                 (unsigned long long)(osGetTime() - sBootMs));
    Bar((int)((uint64_t)done * 100 / (total ? total : 1)));
    return aptMainLoop();
}

/* hns875 (Cornsmut asked): the ROM may also be a .gba inside a .zip. It is
 * unzipped straight into `rom` (so only when the whole ROM fits in memory),
 * then checked like a loose .gba. Returns the padded size when it is the
 * recipe's ROM; `seen` says what else it was. */
static size_t CheckZip(const char *path, uint8_t *rom, uint8_t *chunk, const uint8_t want[20], int *seen,
                       size_t *fileSize)
{
    FILE *file = fopen(path, "rb");
    CtrZipEntry entry;
    char error[256];
    bool ok;
    uint8_t sha[20];
    CtrSha1 ctx;

    if (file == NULL)
        return 0;
    if (!CtrZip_Find(file, ".gba", &entry, error, sizeof(error)))
    {
        CtrLog_Write(CTR_LOG_FS, "rombuild: %s: %s", path, error);
        fclose(file);
        if (strstr(error, "no .gba") == NULL && *seen == FOUND_NOTHING)
            *seen = FOUND_ZIP_BAD;
        return 0;
    }
    CtrLog_Write(CTR_LOG_FS, "rombuild: %s holds %s (%lu bytes, %s, %lu packed)", path, entry.name,
                 (unsigned long)entry.size, entry.method == 8 ? "deflated" : "stored",
                 (unsigned long)entry.compressedSize);
    if (entry.size < 0xC0 || entry.size > ROM_MAX)
    {
        fclose(file);
        return 0;
    }
    /* hns876: a ROM folder may hold many games' zips, so only the first
     * 0xC0 bytes (the header with the game's title) are unzipped to see
     * whose ROM it is; only Heart & Soul is unzipped in full. */
    {
        uint8_t head[0xC0];

        if (fseek(file, (long)entry.dataOffset, SEEK_SET) != 0)
            ok = false;
        else if (entry.method == 0)
            ok = fread(head, 1, sizeof(head), file) == sizeof(head);
        else
            ok = CtrInflate_Head(file, entry.compressedSize, chunk, CHUNK_BYTES, head, sizeof(head), error,
                                 sizeof(error));
        if (!ok)
        {
            CtrLog_Write(CTR_LOG_FS, "rombuild: %s: its header could not be unzipped", path);
            fclose(file);
            if (*seen == FOUND_NOTHING)
                *seen = FOUND_ZIP_BAD;
            return 0;
        }
        CtrLog_Write(CTR_LOG_FS, "rombuild: %s: title \"%.12s\"", path, (const char *)head + 0xA0);
        if (strncmp((const char *)head + 0xA0, "POKEMON EMER", 12) == 0)
        {
            fclose(file);
            if (*seen == FOUND_NOTHING || *seen == FOUND_ZIP_BAD || *seen == FOUND_ZIP_NO_ROOM)
                *seen = FOUND_EMERALD;
            return 0;
        }
        if (strncmp((const char *)head + 0xA0, "POKEMON HNS", 11) != 0)
        {
            fclose(file);
            return 0;
        }
    }
    if (rom == NULL)
    {
        CtrLog_Write(CTR_LOG_FS, "rombuild: no room to unzip %s in memory", path);
        fclose(file);
        *seen = FOUND_ZIP_NO_ROOM;
        return 0;
    }
    Status("Unzipping and checking your ROM");
    sLastPercent = -1;
    if (fseek(file, (long)entry.dataOffset, SEEK_SET) != 0)
        ok = false;
    else if (entry.method == 0)
        ok = fread(rom, 1, entry.size, file) == entry.size;
    else
    {
        ok = CtrInflate_File(file, entry.compressedSize, chunk, CHUNK_BYTES, rom, entry.size, ZipProgress, NULL,
                             error, sizeof(error));
        if (!ok)
            CtrLog_Write(CTR_LOG_FS, "rombuild: %s: unzipping failed: %s", path, error);
    }
    fclose(file);
    if (!ok)
    {
        if (*seen == FOUND_NOTHING)
            *seen = FOUND_ZIP_BAD;
        return 0;
    }
    CtrLog_Write(CTR_LOG_FS, "rombuild: unzipped %s at %llu ms, title \"%.12s\"", entry.name,
                 (unsigned long long)(osGetTime() - sBootMs), (const char *)rom + 0xA0);
    if (strncmp((const char *)rom + 0xA0, "POKEMON EMER", 12) == 0)
    {
        if (*seen == FOUND_NOTHING || *seen == FOUND_ZIP_BAD || *seen == FOUND_ZIP_NO_ROOM)
            *seen = FOUND_EMERALD;
        return 0;
    }
    if (strncmp((const char *)rom + 0xA0, "POKEMON HNS", 11) != 0)
        return 0;
    CtrSha1_Init(&ctx);
    CtrSha1_Update(&ctx, rom, entry.size);
    for (size_t padded = 16u << 20; padded <= ROM_MAX; padded *= 2)
    {
        CtrSha1 tryCtx = ctx;

        if (entry.size > padded)
            continue;
        memset(rom + entry.size, 0xFF, padded - entry.size);
        CtrSha1_Update(&tryCtx, rom + entry.size, padded - entry.size);
        CtrSha1_Final(&tryCtx, sha);
        if (memcmp(sha, want, 20) == 0)
        {
            *fileSize = entry.size;
            return padded;
        }
    }
    *seen = FOUND_OTHER_HNS;
    CtrLog_Write(CTR_LOG_FS, "rombuild: %s holds another Heart & Soul version", path);
    return 0;
}

/* Looks through the usual folders for the ROM; fills `rom` and `found`. */
static size_t FindRom(uint8_t *rom, uint8_t *chunk, const uint8_t want[20], char *found, size_t foundSize,
                      size_t *fileSize, int *seen)
{
    *seen = FOUND_NOTHING;
    if (sBootMs == 0)
        sBootMs = osGetTime();
    CtrLog_Write(CTR_LOG_FS, "rombuild: screen up; looking for the ROM");
    Status("Looking for your ROM on the SD card");
    for (size_t d = 0; d < sizeof(sRomDirs) / sizeof(sRomDirs[0]); ++d)
    {
        DIR *dir = opendir(sRomDirs[d]);
        struct dirent *entry;

        CtrLog_Write(CTR_LOG_FS, "rombuild: looking in %s%s", sRomDirs[d], dir == NULL ? " (no folder)" : "");
        if (dir == NULL)
            continue;
        while ((entry = readdir(dir)) != NULL)
        {
            char path[512], title[13] = {0};
            struct stat st;
            FILE *file;
            size_t padded;

            if (EndsWithZip(entry->d_name))
            {
                snprintf(path, sizeof(path), "%s%s", sRomDirs[d], entry->d_name);
                padded = CheckZip(path, rom, chunk, want, seen, fileSize);
                if (padded)
                {
                    snprintf(found, foundSize, "%s", path);
                    closedir(dir);
                    return padded;
                }
                continue;
            }
            if (!EndsWithGba(entry->d_name))
                continue;
            snprintf(path, sizeof(path), "%s%s", sRomDirs[d], entry->d_name);
            if (stat(path, &st) != 0 || st.st_size < 0xC0 || (size_t)st.st_size > ROM_MAX)
                continue;
            file = fopen(path, "rb");
            if (file == NULL)
                continue;
            if (fseek(file, 0xA0, SEEK_SET) != 0 || fread(title, 1, 12, file) != 12)
                title[0] = 0;
            fclose(file);
            if (strncmp(title, "POKEMON EMER", 12) == 0)
            {
                if (*seen == FOUND_NOTHING)
                    *seen = FOUND_EMERALD;
                CtrLog_Write(CTR_LOG_FS, "rombuild: %s is unpatched Emerald", path);
                continue;
            }
            CtrLog_Write(CTR_LOG_FS, "rombuild: %s: %ld bytes, title \"%.12s\"", path, (long)st.st_size, title);
            if (strncmp(title, "POKEMON HNS", 11) != 0)
                continue;
            padded = CheckRom(path, (size_t)st.st_size, rom, chunk, want);
            if (padded)
            {
                snprintf(found, foundSize, "%s", path);
                *fileSize = (size_t)st.st_size;
                closedir(dir);
                return padded;
            }
            *seen = FOUND_OTHER_HNS;
            CtrLog_Write(CTR_LOG_FS, "rombuild: %s is another Heart & Soul version", path);
        }
        closedir(dir);
    }
    return 0;
}

static u64 SdFreeBytes(void)
{
    FS_ArchiveResource res;

    if (R_FAILED(FSUSER_GetArchiveResource(&res, SYSTEM_MEDIATYPE_SD)))
        return ~0ull;
    return (u64)res.freeClusters * res.clusterSize;
}

bool CtrRomBuild_Run(char *title, size_t titleSize, char *detail, size_t detailSize)
{
    FILE *file = fopen(RECIPE_PATH, "rb");
    uint8_t *data = NULL, *rom = NULL;
    long size;
    CtrRcb recipe;
    bool parsed = false, ok = false;
    char error[256] = "", found[512];
    size_t padded;
    int seen;
    FILE *out = NULL, *romFile = NULL;
    uint8_t *chunk = NULL;
    size_t fileSize = 0;
    CtrRomSource source;
    bool sourceReady = false;
    u64 start = osGetTime(), found_at;

    memset(&recipe, 0, sizeof(recipe));
    ScreenOpen();
    if (file == NULL || fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) <= 0)
    {
        snprintf(title, titleSize, "This release's recipe is missing.");
        snprintf(detail, detailSize, "Install the CIA again.");
        goto done;
    }
    rewind(file);
    data = malloc((size_t)size);
    if (data == NULL || fread(data, 1, (size_t)size, file) != (size_t)size)
    {
        snprintf(title, titleSize, "The recipe could not be read.");
        snprintf(detail, detailSize, "Install the CIA again.");
        goto done;
    }
    if (!CtrRcb_Parse(&recipe, data, (size_t)size, error, sizeof(error)))
    {
        snprintf(title, titleSize, "The recipe could not be read.");
        snprintf(detail, detailSize, "%s.\nInstall the CIA again.", error);
        goto done;
    }
    parsed = true;
    /* The whole ROM in memory when there is room for it (fastest); otherwise
     * it is read from the SD card in pieces as the build needs them. */
    chunk = malloc(CHUNK_BYTES);
    rom = malloc(ROM_MAX);
    {
        extern u32 __ctru_heap_size;
        CtrLog_Write(CTR_LOG_FS, "rombuild: heap %lu KiB, recipe %ld KiB; the ROM %s", (unsigned long)(__ctru_heap_size >> 10),
                     size >> 10, rom != NULL ? "fits in memory" : "will be read from the SD card");
    }
    if (chunk == NULL)
    {
        snprintf(title, titleSize, "Not enough memory to make the data.");
        snprintf(detail, detailSize, "Make it on a computer with the builder\nthat came with this release.");
        goto done;
    }
    padded = FindRom(rom, chunk, recipe.romSha1, found, sizeof(found), &fileSize, &seen);
    if (!padded)
    {
        snprintf(title, titleSize, seen == FOUND_EMERALD ? "Your ROM is not patched yet."
                 : seen == FOUND_OTHER_HNS ? "Your ROM is another Heart & Soul version."
                 : seen == FOUND_ZIP_NO_ROOM ? "Not enough memory to unzip your ROM."
                 : seen == FOUND_ZIP_BAD ? "Your ROM's .zip could not be read."
                 : "Your Heart & Soul ROM was not found.");
        snprintf(detail, detailSize,
                 "%s"
                 "Put your Pokemon Heart & Soul 2.0.6\n"
                 "ROM (a .gba file, or a .zip with the\n"
                 ".gba inside) on the SD card in:\n\n"
                 "  /3ds/hns3ds/\n"
                 "(on Azahar: its sdmc folder)\n\n"
                 "It's Pokemon Emerald (USA, Europe)\n"
                 "patched with the official\n"
                 "pokemonHnS_v2.0.6.ups.",
                 seen == FOUND_EMERALD ? "Patch it with the official Heart & Soul\n2.0.6 patch first.\n\n"
                 : seen == FOUND_OTHER_HNS ? "This release needs version 2.0.6.\n\n"
                 : seen == FOUND_ZIP_NO_ROOM ? "Unzip it on a computer and put the\n.gba file on the SD card instead.\n\n"
                 : seen == FOUND_ZIP_BAD ? "Unzip it on a computer and put the\n.gba file on the SD card instead.\n\n"
                 : "");
        goto done;
    }
    if (rom != NULL)
    {
        CtrRomSource_InitMemory(&source, rom, padded);
        sourceReady = true;
    }
    else
    {
        romFile = fopen(found, "rb");
        if (romFile != NULL)
            setvbuf(romFile, NULL, _IONBF, 0);   /* the source caches blocks itself */
        for (size_t cache = 4u << 20; romFile != NULL && !sourceReady && cache >= (512u << 10); cache /= 2)
            if (CtrRomSource_InitFile(&source, romFile, fileSize, padded, cache))
            {
                sourceReady = true;
                CtrLog_Write(CTR_LOG_FS, "rombuild: no room for the whole ROM; reading it from the SD card "
                             "through a %lu KiB cache", (unsigned long)(cache >> 10));
            }
        if (!sourceReady)
        {
            snprintf(title, titleSize, "Not enough memory to make the data.");
            snprintf(detail, detailSize, "Make it on a computer with the builder\nthat came with this release.");
            goto done;
        }
    }
    found_at = osGetTime();
    CtrLog_Write(CTR_LOG_FS, "rombuild: ROM %s read and checked in %llu ms; %lu files, pack %llu bytes", found,
                 (unsigned long long)(found_at - start), (unsigned long)recipe.entryCount,
                 (unsigned long long)recipe.pakBytes);
    if (SdFreeBytes() < recipe.pakBytes + (4u << 20))
    {
        snprintf(title, titleSize, "The SD card is full.");
        snprintf(detail, detailSize, "The game's data needs %lu MB free\non the SD card.",
                 (unsigned long)(recipe.pakBytes >> 20) + 4);
        goto done;
    }
    Status("Making the game's data");
    sLastPercent = -1;
    out = fopen(PART_PATH, "wb");
    if (out != NULL)
        setvbuf(out, NULL, _IOFBF, 256u << 10);
    if (out == NULL || !CtrRomBuild_WritePak(&recipe, &source, out, Progress, NULL, error, sizeof(error)))
    {
        if (out != NULL)
            fclose(out);
        out = NULL;
        remove(PART_PATH);
        snprintf(title, titleSize, "The game's data could not be made.");
        snprintf(detail, detailSize, "%.200s\n\nCheck that the SD card has room and\nthat the ROM is the right one.",
                 error[0] == 0 ? "The SD card could not be written." : error);
        CtrLog_Write(CTR_LOG_ERROR, "rombuild: %s", error);
        goto done;
    }
    if (fclose(out) != 0)
    {
        out = NULL;
        remove(PART_PATH);
        snprintf(title, titleSize, "The game's data could not be saved.");
        snprintf(detail, detailSize, "The SD card could not be written.");
        goto done;
    }
    out = NULL;
    remove(CTR_DATA_PAK_PATH);
    if (rename(PART_PATH, CTR_DATA_PAK_PATH) != 0)
    {
        snprintf(title, titleSize, "The game's data could not be saved.");
        snprintf(detail, detailSize, "The SD card could not be written.");
        goto done;
    }
    CtrLog_Write(CTR_LOG_FS, "rombuild: wrote %s in %llu ms (%llu ms in all, %lu reads from the ROM file)",
                 CTR_DATA_PAK_PATH, (unsigned long long)(osGetTime() - found_at),
                 (unsigned long long)(osGetTime() - start), (unsigned long)source.reads);
    Status("Done. Starting the game...");
    for (int i = 0; i < 45 && aptMainLoop(); ++i)
        gspWaitForVBlank();
    ok = true;
done:
    if (parsed)
        CtrRcb_Free(&recipe);
    if (file != NULL)
        fclose(file);
    if (sourceReady)
        CtrRomSource_Free(&source);
    if (romFile != NULL)
        fclose(romFile);
    free(rom);
    free(chunk);
    free(data);
    /* After a build the screen stays up: the battle backgrounds are made
     * next and close it (CtrRomBuild_SideStatus). */
    if (!ok)
        ScreenClose(ok);
    return ok;
}
