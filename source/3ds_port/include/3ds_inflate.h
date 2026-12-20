#ifndef GUARD_3DS_INFLATE_H
#define GUARD_3DS_INFLATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/*
 * hns875: a small DEFLATE decoder (RFC 1951) so the first start can take the
 * Heart & Soul ROM from a .zip on the SD card. The 3DS toolchain has no zlib.
 * The compressed data is read from `file` (positioned at its start) through
 * `buf`; the output goes straight into `out`, which must hold `outSize` bytes,
 * the size the zip says. `progress` (may be NULL) is called about every MiB
 * of output with the bytes made so far; returning false stops it.
 * True when exactly `outSize` bytes came out of a well-formed stream.
 */
typedef bool (*CtrInflateProgress)(void *context, size_t done, size_t total);

bool CtrInflate_File(FILE *file, size_t compressedSize, uint8_t *buf, size_t bufSize, uint8_t *out, size_t outSize,
                     CtrInflateProgress progress, void *context, char *error, size_t errorSize);

/* hns876: only the first `outSize` bytes (a ROM's header, to see whose ROM it
 * is without unzipping all of it); the rest of the data is not read. */
bool CtrInflate_Head(FILE *file, size_t compressedSize, uint8_t *buf, size_t bufSize, uint8_t *out, size_t outSize,
                     char *error, size_t errorSize);

/* Where a zip's entry is: the first file in the zip whose name ends in
 * `suffix` (any case). True when found and its method is one CtrInflate_File
 * (8) or a plain copy (0) can read; `dataOffset` is where its data starts. */
typedef struct
{
    char name[256];
    uint32_t method, compressedSize, size, crc, dataOffset;
} CtrZipEntry;

bool CtrZip_Find(FILE *file, const char *suffix, CtrZipEntry *entry, char *error, size_t errorSize);

#endif
