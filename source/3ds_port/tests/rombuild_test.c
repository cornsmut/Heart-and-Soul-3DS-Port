/* The console's data-pack builder (src/3ds_rombuild.c) on a PC:
 *
 *     rombuild_test RECIPE.rcb ROM.gba OUT.pak [CACHE_KIB]
 *
 * Builds the pack the console would from that ROM: with the ROM in memory,
 * or with CACHE_KIB read from the file through the block cache, as a console
 * short of memory does. tools/build_hns_release.py checks both packs against
 * the PC builder's. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "3ds_rombuild.h"

static uint8_t *ReadAll(const char *path, size_t *size, size_t room)
{
    FILE *f = fopen(path, "rb");
    uint8_t *data;
    long n;

    if (f == NULL || fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0)
        return NULL;
    rewind(f);
    data = malloc((size_t)n > room ? (size_t)n : room);
    if (data == NULL || fread(data, 1, (size_t)n, f) != (size_t)n)
        return NULL;
    fclose(f);
    *size = (size_t)n;
    return data;
}

static bool Progress(void *context, uint64_t done, uint64_t total)
{
    (void)context;
    fprintf(stderr, "\r%3d%%", (int)(done * 100 / (total ? total : 1)));
    return true;
}

/* The SHA-1 of the file padded with 0xFF to 16 or 32 MiB, streamed as the
 * console does; the padded size that matches, or 0. */
static size_t MatchPadded(const uint8_t *file, size_t size, const uint8_t want[20])
{
    static uint8_t ff[65536];
    CtrSha1 sha;
    uint8_t got[20];
    size_t at;

    memset(ff, 0xFF, sizeof(ff));
    CtrSha1_Init(&sha);
    CtrSha1_Update(&sha, file, size);
    at = size;
    for (size_t padded = 16u << 20; padded <= (32u << 20); padded *= 2)
    {
        if (size > padded)
            continue;
        while (at < padded)
        {
            size_t step = padded - at < sizeof(ff) ? padded - at : sizeof(ff);
            CtrSha1_Update(&sha, ff, step);
            at += step;
        }
        CtrSha1_Final(&sha, got);
        if (memcmp(got, want, 20) == 0)
            return padded;
    }
    return 0;
}

int main(int argc, char **argv)
{
    size_t rcbSize, romSize, padded;
    uint8_t *rcb, *rom;
    char error[256];
    CtrRcb recipe;
    CtrRomSource source;
    FILE *out, *romFile = NULL;

    if (argc != 4 && argc != 5)
    {
        fprintf(stderr, "usage: %s RECIPE.rcb ROM.gba OUT.pak [CACHE_KIB]\n", argv[0]);
        return 2;
    }
    rcb = ReadAll(argv[1], &rcbSize, 0);
    rom = ReadAll(argv[2], &romSize, 32u << 20);
    if (rcb == NULL || rom == NULL || romSize > (32u << 20))
    {
        fprintf(stderr, "cannot read the inputs\n");
        return 1;
    }
    if (!CtrRcb_Parse(&recipe, rcb, rcbSize, error, sizeof(error)))
    {
        fprintf(stderr, "recipe: %s\n", error);
        return 1;
    }
    padded = MatchPadded(rom, romSize, recipe.romSha1);
    if (!padded)
    {
        fprintf(stderr, "not the recipe's ROM\n");
        return 1;
    }
    if (argc == 5)
    {
        romFile = fopen(argv[2], "rb");
        if (romFile == NULL
         || !CtrRomSource_InitFile(&source, romFile, romSize, padded, (size_t)atoi(argv[4]) << 10))
        {
            fprintf(stderr, "cannot open the ROM\n");
            return 1;
        }
    }
    else
    {
        memset(rom + romSize, 0xFF, padded - romSize);
        CtrRomSource_InitMemory(&source, rom, padded);
    }
    out = fopen(argv[3], "wb");
    if (out == NULL || !CtrRomBuild_WritePak(&recipe, &source, out, Progress, NULL, error, sizeof(error)))
    {
        fprintf(stderr, "\nbuild: %s\n", error);
        return 1;
    }
    fclose(out);
    fprintf(stderr, "\n%lu files, %llu bytes, %lu ROM reads from the file\n", (unsigned long)recipe.entryCount,
            (unsigned long long)recipe.pakBytes, (unsigned long)source.reads);
    CtrRomSource_Free(&source);
    if (romFile != NULL)
        fclose(romFile);
    CtrRcb_Free(&recipe);
    return 0;
}
