#ifndef CTR_ROMBUILD_H
#define CTR_ROMBUILD_H

/*
 * Building the game's data pack from the player's ROM on the console itself
 * (a release CIA with the player's ROM on the SD card). The recipe is
 * romfs:/hns3ds.rcb, which tools/recipe_to_rcb.py writes from the builder's
 * recipe (builder/emerald3ds_builder/recipe.py documents the operations);
 * the pack this writes is byte-identical to builder/emerald3ds_builder/pak.py's.
 *
 * Free of any SDK so the host test (tests/rombuild_test.c) runs it on a PC;
 * 3ds_rombuild_ui.c finds the ROM and shows the progress on the console.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define CTR_RCB_HEADER_BYTES 64u

typedef struct
{
    const uint8_t *record;     /* this file's record in the recipe */
    uint64_t id;               /* pack id */
    uint32_t type, size, crc;
} CtrRcbFile;

typedef struct
{
    const uint8_t *data;
    size_t size;
    uint32_t engineAbi;
    uint8_t romSha1[20];
    const uint8_t *literals;
    uint32_t literalsSize;
    uint32_t bitmapCount;
    int32_t **bitmaps;         /* each: count, then count source bits */
    uint32_t inputCount, entryCount;
    CtrRcbFile *files;         /* inputs, then entries in the order they are
                                  written: roughly by ROM offset, so a ROM
                                  read from the SD card is read in order */
    uint64_t totalBytes;       /* every entry's size: the work to do */
    uint64_t pakBytes;         /* the size of the pack it writes */
} CtrRcb;

/* Checks the recipe and indexes it; `data` must outlive it. */
bool CtrRcb_Parse(CtrRcb *recipe, const uint8_t *data, size_t size, char *error, size_t errorSize);
void CtrRcb_Free(CtrRcb *recipe);

void CtrRomBuild_Sha1(const uint8_t *data, size_t size, uint8_t out[20]);

typedef struct
{
    uint32_t h[5];
    uint64_t length;
    uint8_t block[64];
    uint32_t used;
} CtrSha1;

void CtrSha1_Init(CtrSha1 *sha);
void CtrSha1_Update(CtrSha1 *sha, const void *data, size_t size);
void CtrSha1_Final(const CtrSha1 *sha, uint8_t out[20]);   /* leaves `sha` as it was */

/* Where the ROM's bytes come from: all of it in memory, or the file on the
 * SD card through a small block cache (a console without 32 MiB to spare).
 * Bytes past the file's end read as 0xFF, the padding its SHA-1 counts. */
typedef struct
{
    const uint8_t *data;       /* the whole padded ROM, or NULL */
    FILE *file;
    size_t fileSize, size;     /* the file, and the padded ROM */
    uint8_t *cache;
    uint32_t *tags, *stamps, clock, blocks;
    uint32_t reads;            /* SD reads made, for the log */
} CtrRomSource;

void CtrRomSource_InitMemory(CtrRomSource *rom, const uint8_t *data, size_t size);
bool CtrRomSource_InitFile(CtrRomSource *rom, FILE *file, size_t fileSize, size_t paddedSize, size_t cacheBytes);
void CtrRomSource_Free(CtrRomSource *rom);

/* Called as the pack is written: bytes of game data done so far, out of
 * recipe->totalBytes. Return false to stop (the build then fails). */
typedef bool (*CtrRomBuildProgress)(void *context, uint64_t done, uint64_t total);

/* Writes the whole pack to `out` (positioned at 0) from the ROM, padded to
 * the size its SHA-1 matches. Every file is checked against its size and
 * CRC-32 before it is written. */
bool CtrRomBuild_WritePak(const CtrRcb *recipe, CtrRomSource *rom, FILE *out,
                          CtrRomBuildProgress progress, void *context, char *error, size_t errorSize);

/* The console's side (3ds_rombuild_ui.c): whether this executable carries a
 * recipe (a release), and the whole first-start build: find the ROM on the SD
 * card, show the progress, write CTR_DATA_PAK_PATH. False with a message for
 * the player when it cannot. */
bool CtrRomBuild_Available(void);
bool CtrRomBuild_Run(char *title, size_t titleSize, char *detail, size_t detailSize);

#endif
