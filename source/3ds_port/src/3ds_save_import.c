/* A Heart & Soul GBA save, read as it is (hns698).
 *
 * The GBA build lays its save structures out with -mabi=apcs-gnu, which
 * rounds every struct to 4 bytes; the 3DS build does not. SaveBlock2 and the
 * PC boxes come out the same, but SaveBlock1 (15,760 bytes on the GBA, 15,724
 * here) and SaveBlock3 (52, 48) have most of their fields elsewhere, so the
 * port read a GBA save's checksums and offsets as a corrupt save. The user
 * (2026-12-01): "I am not able to use my heart and soul save on this 3ds
 * port. Can you fix that?" ... "build it."
 *
 * A save none of whose slots is valid in the port's layout, but one of which
 * is valid in the GBA's, is converted once when it is loaded: the newest GBA
 * slot, field by field (3ds_save_import_map.h, tools/gen_save_import_map.py),
 * into slot 1 in the port's layout, slot 2 erased. The Hall of Fame sectors
 * are kept (their records are the same on both); the Trainer Hill's and the
 * recorded battle's are erased. The caller keeps the original file. The
 * Game Boy-style music (FLAG_SYS_GBS_ENABLED) starts off (hns699). */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "global.h"
#include "pokemon_storage_system.h"
#include "save.h"
#include "constants/flags.h"
#include "3ds_log.h"
#include "3ds_save_import.h"
#include "3ds_save_import_map.h"

/* The map was made for these layouts: a saved structure that changes stops
 * the build until tools/gen_save_import_map.py is run again. */
STATIC_ASSERT(sizeof(struct SaveBlock1) == CTR_IMPORT_PORT_SB1_SIZE, CtrImportSaveBlock1);
STATIC_ASSERT(sizeof(struct SaveBlock2) == CTR_IMPORT_PORT_SB2_SIZE, CtrImportSaveBlock2);
STATIC_ASSERT(sizeof(struct SaveBlock3) == CTR_IMPORT_PORT_SB3_SIZE, CtrImportSaveBlock3);
STATIC_ASSERT(sizeof(struct PokemonStorage) == CTR_IMPORT_PORT_STORAGE_SIZE, CtrImportStorage);

#define IMPORT_SECTOR_BYTES 0x1000
#define IMPORT_FOOTER 0xFF4
#define IMPORT_HOF_SECTOR 28
#define IMPORT_HOF_SECTORS 2

enum { BLOCK_SB2, BLOCK_SB1, BLOCK_STORAGE, BLOCK_SB3, BLOCK_COUNT };

struct ImportLayout
{
    u32 size[BLOCK_COUNT];
};

static const struct ImportLayout sGba = {{CTR_IMPORT_GBA_SB2_SIZE, CTR_IMPORT_GBA_SB1_SIZE,
                                          CTR_IMPORT_GBA_STORAGE_SIZE, CTR_IMPORT_GBA_SB3_SIZE}};
static const struct ImportLayout sPort = {{CTR_IMPORT_PORT_SB2_SIZE, CTR_IMPORT_PORT_SB1_SIZE,
                                           CTR_IMPORT_PORT_STORAGE_SIZE, CTR_IMPORT_PORT_SB3_SIZE}};

/* Sector id -> (block, offset, bytes), as save.c's sSaveSlotLayout. */
static void Chunk(const struct ImportLayout *l, u32 id, u32 *block, u32 *offset, u32 *bytes)
{
    u32 k;

    if (id == SECTOR_ID_SAVEBLOCK2)
    {
        *block = BLOCK_SB2;
        k = 0;
    }
    else if (id <= SECTOR_ID_SAVEBLOCK1_END)
    {
        *block = BLOCK_SB1;
        k = id - SECTOR_ID_SAVEBLOCK1_START;
    }
    else
    {
        *block = BLOCK_STORAGE;
        k = id - SECTOR_ID_PKMN_STORAGE_START;
    }
    *offset = k * SECTOR_DATA_SIZE;
    *bytes = l->size[*block] - *offset;
    if (*bytes > SECTOR_DATA_SIZE)
        *bytes = SECTOR_DATA_SIZE;
}

static u16 Checksum(const u8 *data, u32 size)
{
    u32 sum = 0, i;

    for (i = 0; i + 4 <= size; i += 4)
        sum += (u32)data[i] | (u32)data[i + 1] << 8 | (u32)data[i + 2] << 16 | (u32)data[i + 3] << 24;
    return (u16)((sum >> 16) + sum);
}

static u32 Read16(const u8 *p) { return p[0] | p[1] << 8; }
static u32 Read32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }

static void Write16(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; }
static void Write32(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* The slot's sector for each id, and its counter; FALSE unless all 14 are
 * there with this layout's checksums. */
static bool32 SlotValid(const u8 *flash, u32 slot, const struct ImportLayout *l,
                        const u8 *sectors[NUM_SECTORS_PER_SLOT], u32 *counter)
{
    u32 k, block, offset, bytes;

    memset(sectors, 0, sizeof(sectors[0]) * NUM_SECTORS_PER_SLOT);
    for (k = 0; k < NUM_SECTORS_PER_SLOT; k++)
    {
        const u8 *sector = flash + (slot * NUM_SECTORS_PER_SLOT + k) * IMPORT_SECTOR_BYTES;
        u32 id = Read16(sector + IMPORT_FOOTER);

        if (Read32(sector + IMPORT_FOOTER + 4) != SECTOR_SIGNATURE || id >= NUM_SECTORS_PER_SLOT
         || sectors[id] != NULL)
            return FALSE;
        Chunk(l, id, &block, &offset, &bytes);
        if (Checksum(sector, bytes) != Read16(sector + IMPORT_FOOTER + 2))
            return FALSE;
        sectors[id] = sector;
        *counter = Read32(sector + IMPORT_FOOTER + 8);
    }
    return TRUE;
}

static void MapBlock(u8 *port, const u8 *gba, const u16 (*map)[3], u32 count)
{
    u32 i;

    for (i = 0; i < count; i++)
        memcpy(port + map[i][1], gba + map[i][0], map[i][2]);
}

bool32 CtrSaveImport_FromGba(u8 *flash, u32 flashSize)
{
    const u8 *sectors[NUM_SECTORS_PER_SLOT];
    const u8 *gbaSlot[NUM_SECTORS_PER_SLOT];
    u32 slot, counter = 0, bestCounter = 0, k, block, offset, bytes, b3, n;
    int best = -1;
    u8 *gba[BLOCK_COUNT], *port[BLOCK_COUNT], *out;
    bool32 ok = TRUE;

    if (flashSize < 32 * IMPORT_SECTOR_BYTES)
        return FALSE;
    for (slot = 0; slot < 2; slot++)
        if (SlotValid(flash, slot, &sPort, sectors, &counter))
            return FALSE;   /* the port's own save */
    for (slot = 0; slot < 2; slot++)
    {
        if (SlotValid(flash, slot, &sGba, sectors, &counter) && (best < 0 || counter > bestCounter))
        {
            best = (int)slot;
            bestCounter = counter;
            memcpy(gbaSlot, sectors, sizeof(gbaSlot));
        }
    }
    if (best < 0)
        return FALSE;   /* neither: left to the game, which reports it */

    out = malloc(flashSize);
    for (k = 0; k < BLOCK_COUNT; k++)
    {
        gba[k] = calloc(1, sGba.size[k]);
        port[k] = calloc(1, sPort.size[k]);
        if (gba[k] == NULL || port[k] == NULL)
            ok = FALSE;
    }
    if (out == NULL)
        ok = FALSE;
    if (ok)
    {
        /* The GBA structures from the slot's sectors. */
        for (k = 0; k < NUM_SECTORS_PER_SLOT; k++)
        {
            Chunk(&sGba, k, &block, &offset, &bytes);
            memcpy(gba[block] + offset, gbaSlot[k], bytes);
            b3 = k * SAVE_BLOCK_3_CHUNK_SIZE;
            if (b3 < sGba.size[BLOCK_SB3])
            {
                n = sGba.size[BLOCK_SB3] - b3;
                memcpy(gba[BLOCK_SB3] + b3, gbaSlot[k] + SECTOR_DATA_SIZE,
                       n < SAVE_BLOCK_3_CHUNK_SIZE ? n : SAVE_BLOCK_3_CHUNK_SIZE);
            }
        }
        MapBlock(port[BLOCK_SB1], gba[BLOCK_SB1], sCtrImportMapSB1, ARRAY_COUNT(sCtrImportMapSB1));
        MapBlock(port[BLOCK_SB2], gba[BLOCK_SB2], sCtrImportMapSB2, ARRAY_COUNT(sCtrImportMapSB2));
        MapBlock(port[BLOCK_SB3], gba[BLOCK_SB3], sCtrImportMapSB3, ARRAY_COUNT(sCtrImportMapSB3));
        MapBlock(port[BLOCK_STORAGE], gba[BLOCK_STORAGE], sCtrImportMapSTORAGE, ARRAY_COUNT(sCtrImportMapSTORAGE));
#ifdef POKEMON_HNS
        /* The normal soundtrack to start with (the user, 2026-12-01): the
         * Game Boy-style one is GB SOUNDS in OPTIONS, or the GB Player. */
        if (port[BLOCK_SB1][offsetof(struct SaveBlock1, flags) + FLAG_SYS_GBS_ENABLED / 8] & (1 << (FLAG_SYS_GBS_ENABLED % 8)))
        {
            port[BLOCK_SB1][offsetof(struct SaveBlock1, flags) + FLAG_SYS_GBS_ENABLED / 8] &= ~(1 << (FLAG_SYS_GBS_ENABLED % 8));
            CtrLog_Write(CTR_LOG_FS, "save: the GBA save's Game Boy-style music turned off (GB SOUNDS in OPTIONS)");
        }
#endif

        /* Slot 1 in the port's layout, sector k holding id k; slot 2 erased,
         * so the game loads this one and writes its next save into the other. */
        memset(out, 0xFF, flashSize);
        for (k = 0; k < NUM_SECTORS_PER_SLOT; k++)
        {
            u8 *sector = out + k * IMPORT_SECTOR_BYTES;

            memset(sector, 0, IMPORT_SECTOR_BYTES);
            Chunk(&sPort, k, &block, &offset, &bytes);
            memcpy(sector, port[block] + offset, bytes);
            b3 = k * SAVE_BLOCK_3_CHUNK_SIZE;
            if (b3 < sPort.size[BLOCK_SB3])
            {
                n = sPort.size[BLOCK_SB3] - b3;
                memcpy(sector + SECTOR_DATA_SIZE, port[BLOCK_SB3] + b3,
                       n < SAVE_BLOCK_3_CHUNK_SIZE ? n : SAVE_BLOCK_3_CHUNK_SIZE);
            }
            Write16(sector + IMPORT_FOOTER, k);
            Write16(sector + IMPORT_FOOTER + 2, Checksum(sector, bytes));
            Write32(sector + IMPORT_FOOTER + 4, SECTOR_SIGNATURE);
            Write32(sector + IMPORT_FOOTER + 8, bestCounter);
        }
        memcpy(out + IMPORT_HOF_SECTOR * IMPORT_SECTOR_BYTES, flash + IMPORT_HOF_SECTOR * IMPORT_SECTOR_BYTES,
               IMPORT_HOF_SECTORS * IMPORT_SECTOR_BYTES);
        memcpy(flash, out, flashSize);
        CtrLog_Write(CTR_LOG_FS, "save: a Heart & Soul GBA save (slot %d, save %lu) read into the port's layout "
                     "(SaveBlock1 %u -> %u bytes, SaveBlock3 %u -> %u)", best + 1, (unsigned long)bestCounter,
                     (unsigned)sGba.size[BLOCK_SB1], (unsigned)sPort.size[BLOCK_SB1],
                     (unsigned)sGba.size[BLOCK_SB3], (unsigned)sPort.size[BLOCK_SB3]);
    }
    else
    {
        CtrLog_Write(CTR_LOG_ERROR, "save: a GBA save found, but no memory to convert it");
    }
    for (k = 0; k < BLOCK_COUNT; k++)
    {
        free(gba[k]);
        free(port[k]);
    }
    free(out);
    return ok;
}
