#include "global.h"
#include "battle_pyramid.h"
#include "bg.h"
#include "fieldmap.h"
#include "dynamic_weather.h"
#include "field_camera.h"
#include "fldeff.h"
#include "fldeff_misc.h"
#include "frontier_util.h"
#include "menu.h"
#include "malloc.h"
#include "mirage_tower.h"
#include "overworld.h"
#include "palette.h"
#include "pokenav.h"
#include "script.h"
#include "secret_base.h"
#include "trainer_hill.h"
#include "tv.h"
#include "constants/rgb.h"
#include "constants/metatile_behaviors.h"
#include "constants/metatile_behaviors_frlg.h"
#include "wild_encounter.h"

#ifdef PORT_BRIDGE
#include "port_log.h"
#include "port_platform.h"
static void CtrForgetRooms(void);
#endif

struct ConnectionFlags
{
    u8 south:1;
    u8 north:1;
    u8 west:1;
    u8 east:1;
};

EWRAM_DATA u16 ALIGNED(4) sBackupMapData[MAX_MAP_DATA_SIZE] = {0};
EWRAM_DATA struct MapHeader gMapHeader = {0};
EWRAM_DATA struct Camera gCamera = {0};
EWRAM_DATA static struct ConnectionFlags sMapConnectionFlags = {0};

COMMON_DATA struct BackupMapLayout gBackupMapLayout = {0};

static const struct ConnectionFlags sDummyConnectionFlags = {0};

static void InitMapLayoutData(struct MapHeader *mapHeader);
static void InitBackupMapLayoutData(const u16 *map, u16 width, u16 height);
static void FillSouthConnection(struct MapHeader const *mapHeader, struct MapHeader const *connectedMapHeader, s32 offset);
static void FillNorthConnection(struct MapHeader const *mapHeader, struct MapHeader const *connectedMapHeader, s32 offset);
static void FillWestConnection(struct MapHeader const *mapHeader, struct MapHeader const *connectedMapHeader, s32 offset);
static void FillEastConnection(struct MapHeader const *mapHeader, struct MapHeader const *connectedMapHeader, s32 offset);
static void InitBackupMapLayoutConnections(struct MapHeader *mapHeader);
static void LoadSavedMapView(void);
static bool8 SkipCopyingMetatileFromSavedMap(u16 *mapBlock, u16 mapWidth, u8 yMode);
static const struct MapConnection *GetIncomingConnection(enum Connection direction, int x, int y);
static bool8 IsPosInIncomingConnectingMap(enum Connection direction, int x, int y, const struct MapConnection *connection);
static bool8 IsCoordInIncomingConnectingMap(int coord, int srcMax, int destMax, int offset);

static inline u16 GetBorderBlockAt(int x, int y)
{
    const struct MapLayout *mapLayout = gMapHeader.mapLayout;
    const u16 *border = mapLayout->border;

#ifdef PORT_BRIDGE
    border = Port_ResolveAssetPointer(border);
#endif

    if (mapLayout->layoutVersion == LAYOUT_VERSION_FRLG)
    {
        s32 xprime;
        s32 yprime;

        xprime = x - MAP_OFFSET;
        xprime += 8 * mapLayout->borderWidth;
        xprime %= mapLayout->borderWidth;

        yprime = y - MAP_OFFSET;
        yprime += 8 * mapLayout->borderHeight;
        yprime %= mapLayout->borderHeight;

        return border[xprime + yprime * mapLayout->borderWidth] | MAPGRID_COLLISION_MASK;
    }

    int i = (x + 1) & 1;
    i += ((y + 1) & 1) * 2;
    return border[i] | MAPGRID_IMPASSABLE;
}

#define AreCoordsWithinMapGridBounds(x, y) (x >= 0 && x < gBackupMapLayout.width && y >= 0 && y < gBackupMapLayout.height)

#define GetMapGridBlockAt(x, y) (AreCoordsWithinMapGridBounds(x, y) ? gBackupMapLayout.map[x + gBackupMapLayout.width * y] : GetBorderBlockAt(x, y))

// Masks/shifts for metatile attributes
// This is the format of the data stored in each data/tilesets/*/*/metatile_attributes.bin file
static const u32 sMetatileAttrMasks[METATILE_ATTRIBUTE_COUNT] = {
    [METATILE_ATTRIBUTE_BEHAVIOR]       = METATILE_ATTR_BEHAVIOR_MASK_FRLG, // Bits 0-8
    [METATILE_ATTRIBUTE_TERRAIN]        = 0x00000000,
    [METATILE_ATTRIBUTE_2]              = 0x0003c000, // Bits 14-17
    [METATILE_ATTRIBUTE_3]              = 0x00fc0000, // Bits 18-23
    [METATILE_ATTRIBUTE_ENCOUNTER_TYPE] = 0x07000000, // Bits 24-26
    [METATILE_ATTRIBUTE_5]              = 0x18000000, // Bits 27-28
    [METATILE_ATTRIBUTE_LAYER_TYPE]     = METATILE_ATTR_LAYER_MASK_FRLG, // Bits 29-30
    [METATILE_ATTRIBUTE_7]              = 0x80000000  // Bit  31
};

static const u8 sMetatileAttrShifts[METATILE_ATTRIBUTE_COUNT] = {
    [METATILE_ATTRIBUTE_BEHAVIOR]       = METATILE_ATTR_BEHAVIOR_SHIFT_FRLG,
    [METATILE_ATTRIBUTE_TERRAIN]        = 9,
    [METATILE_ATTRIBUTE_2]              = 14,
    [METATILE_ATTRIBUTE_3]              = 18,
    [METATILE_ATTRIBUTE_ENCOUNTER_TYPE] = 24,
    [METATILE_ATTRIBUTE_5]              = 27,
    [METATILE_ATTRIBUTE_LAYER_TYPE]     = METATILE_ATTR_LAYER_SHIFT_FRLG,
    [METATILE_ATTRIBUTE_7]              = 31
};

static const u32 sMetatileAttrMasksEmerald[METATILE_ATTRIBUTE_COUNT] = {

    [METATILE_ATTRIBUTE_BEHAVIOR]       = METATILE_ATTR_BEHAVIOR_MASK,
    [METATILE_ATTRIBUTE_TERRAIN]        = 0xFFFFFFFF,
    [METATILE_ATTRIBUTE_2]              = 0xFFFFFFFF,
    [METATILE_ATTRIBUTE_3]              = 0xFFFFFFFF,
    [METATILE_ATTRIBUTE_ENCOUNTER_TYPE] = 0xFFFFFFFF,
    [METATILE_ATTRIBUTE_5]              = 0xFFFFFFFF,
    [METATILE_ATTRIBUTE_LAYER_TYPE]     = METATILE_ATTR_LAYER_MASK,
    [METATILE_ATTRIBUTE_7]              = 0xFFFFFFFF
};

static const u8 sMetatileAttrShiftsEmerald[METATILE_ATTRIBUTE_COUNT] = {

    [METATILE_ATTRIBUTE_BEHAVIOR]       = METATILE_ATTR_BEHAVIOR_SHIFT,
    [METATILE_ATTRIBUTE_TERRAIN]        = 0,
    [METATILE_ATTRIBUTE_2]              = 0,
    [METATILE_ATTRIBUTE_3]              = 0,
    [METATILE_ATTRIBUTE_ENCOUNTER_TYPE] = 0,
    [METATILE_ATTRIBUTE_5]              = 0,
    [METATILE_ATTRIBUTE_LAYER_TYPE]     = METATILE_ATTR_LAYER_SHIFT,
    [METATILE_ATTRIBUTE_7]              = 0
};

const struct MapHeader *const GetMapHeaderFromConnection(const struct MapConnection *connection)
{
    return Overworld_GetMapHeaderByGroupAndId(connection->mapGroup, connection->mapNum);
}

void InitMap(void)
{
    InitMapLayoutData(&gMapHeader);
    SetOccupiedSecretBaseEntranceMetatiles(gMapHeader.events);
    RunOnLoadMapScript();
}

void InitMapFromSavedGame(void)
{
    InitMapLayoutData(&gMapHeader);
    InitSecretBaseAppearance(FALSE);
    SetOccupiedSecretBaseEntranceMetatiles(gMapHeader.events);
    LoadSavedMapView();
    RunOnLoadMapScript();
    UpdateTVScreensOnMap(gBackupMapLayout.width, gBackupMapLayout.height);
}

void InitBattlePyramidMap(bool8 setPlayerPosition)
{
    CpuFastFill16(MAPGRID_UNDEFINED, sBackupMapData, sizeof(sBackupMapData));
    GenerateBattlePyramidFloorLayout(sBackupMapData, setPlayerPosition);
}

void InitTrainerHillMap(void)
{
    CpuFastFill16(MAPGRID_UNDEFINED, sBackupMapData, sizeof(sBackupMapData));
    GenerateTrainerHillFloorLayout(sBackupMapData);
}

static void InitMapLayoutData(struct MapHeader *mapHeader)
{
    struct MapLayout const *mapLayout;
    int width;
    int height;
    mapLayout = mapHeader->mapLayout;
    CpuFastFill16(MAPGRID_UNDEFINED, sBackupMapData, sizeof(sBackupMapData));
    gBackupMapLayout.map = sBackupMapData;
    width = mapLayout->width + MAP_OFFSET_W;
    gBackupMapLayout.width = width;
    height = mapLayout->height + MAP_OFFSET_H;
    gBackupMapLayout.height = height;
    if (width * height <= MAX_MAP_DATA_SIZE)
    {
        InitBackupMapLayoutData(mapLayout->map, mapLayout->width, mapLayout->height);
        InitBackupMapLayoutConnections(mapHeader);
    }
#ifdef PORT_BRIDGE
    CtrForgetRooms();
#endif
}

static void InitBackupMapLayoutData(const u16 *map, u16 width, u16 height)
{
    u16 *dest;
    s32 y;

#ifdef PORT_BRIDGE
    map = Port_ResolveAssetPointer(map);
#endif

    dest = gBackupMapLayout.map;
    dest += gBackupMapLayout.width * 7 + MAP_OFFSET;
    for (y = 0; y < height; y++)
    {
        CpuCopy16(map, dest, width * 2);
        dest += width + MAP_OFFSET_W;
        map += width;
    }
}

static void InitBackupMapLayoutConnections(struct MapHeader *mapHeader)
{
    int count;
    const struct MapConnection *connection;
    int i;

    if (mapHeader->connections)
    {
        count = mapHeader->connections->count;
        connection = mapHeader->connections->connections;
        sMapConnectionFlags = sDummyConnectionFlags;
        for (i = 0; i < count; i++, connection++)
        {
            struct MapHeader const *cMap = GetMapHeaderFromConnection(connection);
            s32 offset = connection->offset;
            switch (connection->direction)
            {
            case CONNECTION_SOUTH:
                FillSouthConnection(mapHeader, cMap, offset);
                sMapConnectionFlags.south = TRUE;
                break;
            case CONNECTION_NORTH:
                FillNorthConnection(mapHeader, cMap, offset);
                sMapConnectionFlags.north = TRUE;
                break;
            case CONNECTION_WEST:
                FillWestConnection(mapHeader, cMap, offset);
                sMapConnectionFlags.west = TRUE;
                break;
            case CONNECTION_EAST:
                FillEastConnection(mapHeader, cMap, offset);
                sMapConnectionFlags.east = TRUE;
                break;
            }
        }
    }
}

static void FillConnection(int x, int y, struct MapHeader const *connectedMapHeader, int x2, int y2, int width, int height)
{
    int i;
    const u16 *src;
    u16 *dest;
    int mapWidth;

    mapWidth = connectedMapHeader->mapLayout->width;
    src = connectedMapHeader->mapLayout->map;
#ifdef PORT_BRIDGE
    src = Port_ResolveAssetPointer(src);
#endif
    src += mapWidth * y2 + x2;
    dest = &gBackupMapLayout.map[gBackupMapLayout.width * y + x];

    for (i = 0; i < height; i++)
    {
        CpuCopy16(src, dest, width * 2);
        dest += gBackupMapLayout.width;
        src += mapWidth;
    }
}

static void FillSouthConnection(struct MapHeader const *mapHeader, struct MapHeader const *connectedMapHeader, s32 offset)
{
    int x, y;
    int x2;
    int width;
    int cWidth;

    if (connectedMapHeader)
    {
        cWidth = connectedMapHeader->mapLayout->width;
        x = offset + MAP_OFFSET;
        y = mapHeader->mapLayout->height + MAP_OFFSET;
        if (x < 0)
        {
            x2 = -x;
            x += cWidth;
            if (x < gBackupMapLayout.width)
                width = x;
            else
                width = gBackupMapLayout.width;
            x = 0;
        }
        else
        {
            x2 = 0;
            if (x + cWidth < gBackupMapLayout.width)
                width = cWidth;
            else
                width = gBackupMapLayout.width - x;
        }

        FillConnection(
            x, y,
            connectedMapHeader,
            x2, /*y2*/ 0,
            width, /*height*/ MAP_OFFSET);
    }
}

static void FillNorthConnection(struct MapHeader const *mapHeader, struct MapHeader const *connectedMapHeader, s32 offset)
{
    int x;
    int x2, y2;
    int width;
    int cWidth, cHeight;

    if (connectedMapHeader)
    {
        cWidth = connectedMapHeader->mapLayout->width;
        cHeight = connectedMapHeader->mapLayout->height;
        x = offset + MAP_OFFSET;
        y2 = cHeight - MAP_OFFSET;
        if (x < 0)
        {
            x2 = -x;
            x += cWidth;
            if (x < gBackupMapLayout.width)
                width = x;
            else
                width = gBackupMapLayout.width;
            x = 0;
        }
        else
        {
            x2 = 0;
            if (x + cWidth < gBackupMapLayout.width)
                width = cWidth;
            else
                width = gBackupMapLayout.width - x;
        }

        FillConnection(
            x, /*y*/ 0,
            connectedMapHeader,
            x2, y2,
            width, /*height*/ MAP_OFFSET);

    }
}

static void FillWestConnection(struct MapHeader const *mapHeader, struct MapHeader const *connectedMapHeader, s32 offset)
{
    int y;
    int x2, y2;
    int height;
    int cWidth, cHeight;
    if (connectedMapHeader)
    {
        cWidth = connectedMapHeader->mapLayout->width;
        cHeight = connectedMapHeader->mapLayout->height;
        y = offset + MAP_OFFSET;
        x2 = cWidth - MAP_OFFSET;
        if (y < 0)
        {
            y2 = -y;
            if (y + cHeight < gBackupMapLayout.height)
                height = y + cHeight;
            else
                height = gBackupMapLayout.height;
            y = 0;
        }
        else
        {
            y2 = 0;
            if (y + cHeight < gBackupMapLayout.height)
                height = cHeight;
            else
                height = gBackupMapLayout.height - y;
        }

        FillConnection(
            /*x*/ 0, y,
            connectedMapHeader,
            x2, y2,
            /*width*/ MAP_OFFSET, height);
    }
}

static void FillEastConnection(struct MapHeader const *mapHeader, struct MapHeader const *connectedMapHeader, s32 offset)
{
    int x, y;
    int y2;
    int height;
    int cHeight;
    if (connectedMapHeader)
    {
        cHeight = connectedMapHeader->mapLayout->height;
        x = mapHeader->mapLayout->width + MAP_OFFSET;
        y = offset + MAP_OFFSET;
        if (y < 0)
        {
            y2 = -y;
            if (y + cHeight < gBackupMapLayout.height)
                height = y + cHeight;
            else
                height = gBackupMapLayout.height;
            y = 0;
        }
        else
        {
            y2 = 0;
            if (y + cHeight < gBackupMapLayout.height)
                height = cHeight;
            else
                height = gBackupMapLayout.height - y;
        }

        FillConnection(
            x, y,
            connectedMapHeader,
            /*x2*/ 0, y2,
            /*width*/ MAP_OFFSET + 1, height);
    }
}

u8 MapGridGetElevationAt(int x, int y)
{
    u16 block = GetMapGridBlockAt(x, y);

    if (block == MAPGRID_UNDEFINED)
        return 0;

    return UNPACK_ELEVATION(block);
}

u8 MapGridGetCollisionAt(int x, int y)
{
    u16 block = GetMapGridBlockAt(x, y);

    if (block == MAPGRID_UNDEFINED)
        return TRUE;

    return UNPACK_COLLISION(block);
}

u32 GetNumTilesInPrimary(struct MapLayout const *mapLayout)
{
    switch (mapLayout->layoutVersion)
    {
    case LAYOUT_VERSION_FRLG: return NUM_TILES_IN_PRIMARY;
    case LAYOUT_VERSION_HNS:  return NUM_TILES_IN_PRIMARY;
    default:                  return NUM_TILES_IN_PRIMARY_EMERALD;
    }
}

u32 GetNumMetatilesInPrimary(struct MapLayout const *mapLayout)
{
    switch (mapLayout->layoutVersion)
    {
    case LAYOUT_VERSION_FRLG: return NUM_METATILES_IN_PRIMARY;
    case LAYOUT_VERSION_HNS:  return NUM_METATILES_IN_PRIMARY;
    default:                  return NUM_METATILES_IN_PRIMARY_EMERALD;
    }
}

u32 GetNumPalsInPrimary(struct MapLayout const *mapLayout)
{
    switch (mapLayout->layoutVersion)
    {
    case LAYOUT_VERSION_FRLG: return NUM_PALS_IN_PRIMARY;
    case LAYOUT_VERSION_HNS:  return NUM_PALS_IN_PRIMARY;
    default:                  return NUM_PALS_IN_PRIMARY_EMERALD;
    }
}

#ifdef PORT_BRIDGE
// The centered port view reaches beyond the GBA collision/save-map padding.
// Resolve those visual-only cells from the connection instead of showing a
// repeating border. Keep MAP_OFFSET and the saved mapView layout unchanged.
static u16 GetCameraConnectionBlockAt(int x, int y)
{
    const struct MapConnections *connections = gMapHeader.connections;
    int i;

    if (connections != NULL)
    {
        for (i = 0; i < connections->count; i++)
        {
            const struct MapConnection *connection = &connections->connections[i];
            const struct MapHeader *header = GetMapHeaderFromConnection(connection);
            const struct MapLayout *layout;
            int mapX = x - MAP_OFFSET;
            int mapY = y - MAP_OFFSET;

            if (header == NULL)
                continue;
            layout = header->mapLayout;
            switch (connection->direction)
            {
            case CONNECTION_NORTH:
                mapX -= connection->offset;
                mapY += layout->height;
                break;
            case CONNECTION_SOUTH:
                mapX -= connection->offset;
                mapY -= gMapHeader.mapLayout->height;
                break;
            case CONNECTION_WEST:
                mapX += layout->width;
                mapY -= connection->offset;
                break;
            case CONNECTION_EAST:
                mapX -= gMapHeader.mapLayout->width;
                mapY -= connection->offset;
                break;
            default:
                continue;
            }

            if (mapX >= 0 && mapX < layout->width && mapY >= 0 && mapY < layout->height)
            {
                const u16 *map = Port_ResolveAssetPointer(layout->map);
                return map[mapY * layout->width + mapX];
            }
        }
    }
    return GetBorderBlockAt(x, y);
}

// A neighbouring map is drawn with the current map's tilesets, as on the GBA,
// which only ever shows about 7 metatiles of it, and maps are made so that
// strip looks right. The widened 3DS view reaches further, into the
// neighbour's own art (a rock, a roof), drawn as whatever the current
// tilesets hold at those ids. For each pair of connected layouts whose
// tilesets differ, gen_neighbour_remap.py picks the current metatile that
// looks the same or closest; neighbouring cells are drawn through that table.
struct CtrNeighbourRemap
{
    const struct Tileset *curPrimary, *curSecondary, *primary, *secondary;
    u8 curVersion, version;
    u16 count;
    const u16 (*pairs)[2];
};

#include "tilesets.h"
#include "decompress.h"
#include "3ds_video.h"
#include "3ds_platform.h"
#include "port_log.h"
/* hns898: map-border timing (overworld.c). */
extern float gCtrCrossNeighbourMs;
extern unsigned gCtrCrossNeighbourBanks;
void CtrMarkCrossingEnd(const char *what, int group, int num, float extraMs, const char *extraName);
#include "data/ctr_neighbour_remap.h"

static const struct CtrNeighbourRemap *FindNeighbourRemap(const struct MapLayout *layout)
{
    static const struct MapLayout *sCurrent, *sNeighbour;
    static const struct CtrNeighbourRemap *sFound;
    const struct MapLayout *current = gMapHeader.mapLayout;
    u32 i;

    if (sCurrent == current && sNeighbour == layout)
        return sFound;
    sCurrent = current;
    sNeighbour = layout;
    sFound = NULL;
    for (i = 0; i < ARRAY_COUNT(sCtrNeighbourRemaps); i++)
    {
        const struct CtrNeighbourRemap *remap = &sCtrNeighbourRemaps[i];

        if (remap->curPrimary == current->primaryTileset && remap->curSecondary == current->secondaryTileset
         && remap->primary == layout->primaryTileset && remap->secondary == layout->secondaryTileset
         && remap->curVersion == current->layoutVersion && remap->version == layout->layoutVersion)
        {
            sFound = remap;
            break;
        }
    }
    return sFound;
}

// Neighbour banks (3ds_video.h): a connected map whose tilesets are not the
// current map's is drawn with its own, its tiles and colours held by the 3DS
// renderer beside the GBA's VRAM. The remap table above stays for a map whose
// tilesets can't be loaded.
struct CtrNeighbourBank
{
    const struct Tileset *primary, *secondary;
    u8 version;
    bool8 loaded;
    u32 used;
};

static struct CtrNeighbourBank sCtrNeighbourBanks[CTR_NB_BANKS];
static u32 sCtrNeighbourClock;
static const struct MapLayout *sCtrNeighbourBaseLayout;
static ALIGNED(4) u8 sCtrNeighbourTiles[NUM_TILES_TOTAL * TILE_SIZE_4BPP];
static ALIGNED(4) u8 sCtrNeighbourScratch[NUM_TILES_TOTAL * TILE_SIZE_4BPP];

// A tileset's tiles, from its first, into dest: as many as fit.
static bool8 CtrLoadTilesetTiles(const struct Tileset *tileset, u8 *dest, u32 bytes)
{
    const void *tiles;

    if (tileset == NULL || tileset->tiles == NULL)
        return FALSE;
    if (tileset->isCompressed)
    {
        u32 size = GetDecompressedDataSize(tileset->tiles);

        if (size == 0 || size > sizeof(sCtrNeighbourScratch))
            return FALSE;
        DecompressDataWithHeaderWram(tileset->tiles, sCtrNeighbourScratch);
        memcpy(dest, sCtrNeighbourScratch, size < bytes ? size : bytes);
        return TRUE;
    }
    tiles = Port_ResolveAssetPointer(tileset->tiles);
    if (tiles == NULL)
        return FALSE;
    memcpy(dest, tiles, bytes);
    return TRUE;
}

// A tileset's 13 palettes as its data holds them.
static bool8 CtrLoadTilesetPalettes(const struct Tileset *tileset, u16 *dest)
{
    const void *palettes = tileset != NULL ? tileset->palettes : NULL;
    u32 size, want = NUM_PALS_TOTAL * PLTT_SIZE_4BPP;

    if (palettes == NULL)
        return FALSE;
    size = Port_GetAssetSizeExact(palettes);
    memset(dest, 0, want);
    if (size != 0)
        return Port_LoadAssetRangeToBuffer(palettes, 0, dest, size < want ? size : want);
    palettes = Port_ResolveAssetPointer(palettes);
    if (palettes == NULL)
        return FALSE;
    memcpy(dest, palettes, want);
    return TRUE;
}

// A layout's BG colours as its tilesets hold them, as the map loads them: the
// primary's first palettes, the secondary's after, colour 0 black.
static bool8 CtrLayoutColours(const struct Tileset *primary, const struct Tileset *secondary,
                              u32 numPals, u16 *colours)
{
    static u16 sPrimary[NUM_PALS_TOTAL * 16], sSecondary[NUM_PALS_TOTAL * 16];

    if (!CtrLoadTilesetPalettes(primary, sPrimary) || !CtrLoadTilesetPalettes(secondary, sSecondary))
        return FALSE;
    memcpy(colours, sPrimary, numPals * PLTT_SIZE_4BPP);
    memcpy(colours + numPals * 16, sSecondary + numPals * 16, (NUM_PALS_TOTAL - numPals) * PLTT_SIZE_4BPP);
    colours[0] = RGB_BLACK;
    // Lying snow, as on the map's own palettes (LoadTilesetPalette).
    DynamicWeather_SnowColours(colours, NUM_PALS_TOTAL * 16);
    return TRUE;
}

static u32 CtrPalsInPrimary(u8 version)
{
    return version == LAYOUT_VERSION_EMERALD ? NUM_PALS_IN_PRIMARY_EMERALD : NUM_PALS_IN_PRIMARY;
}

static u32 CtrTilesInPrimary(u8 version)
{
    return version == LAYOUT_VERSION_EMERALD ? NUM_TILES_IN_PRIMARY_EMERALD : NUM_TILES_IN_PRIMARY;
}

static u32 CtrMetatilesInPrimary(u8 version)
{
    return version == LAYOUT_VERSION_EMERALD ? NUM_METATILES_IN_PRIMARY_EMERALD : NUM_METATILES_IN_PRIMARY;
}

// The bank a neighbouring layout is drawn from, plus one; 0 when it shares the
// current tilesets or can't be loaded.
static u32 CtrNeighbourBankFor(const struct MapLayout *layout)
{
    static u16 sColours[NUM_PALS_TOTAL * 16];
    const struct MapLayout *current = gMapHeader.mapLayout;
    struct CtrNeighbourBank *bank = NULL;
    const struct MapConnections *connections = gMapHeader.connections;
    u32 i, k, tiles;

    if (sCtrNeighbourBaseLayout != current)
    {
        // The current map's own colours, which the renderer measures the
        // screen's against.
        sCtrNeighbourBaseLayout = current;
        if (CtrLayoutColours(current->primaryTileset, current->secondaryTileset,
                             GetNumPalsInPrimary(current), sColours))
            CtrVideo_SetNeighbourBase(sColours);
        else
            CtrVideo_SetNeighbourBase(NULL);
    }
    if (layout->primaryTileset == current->primaryTileset && layout->secondaryTileset == current->secondaryTileset
     && layout->layoutVersion == current->layoutVersion)
        return 0;
    ++sCtrNeighbourClock;
    for (i = 0; i < CTR_NB_BANKS; i++)
    {
        struct CtrNeighbourBank *b = &sCtrNeighbourBanks[i];

        if (b->loaded && b->primary == layout->primaryTileset && b->secondary == layout->secondaryTileset
         && b->version == layout->layoutVersion)
        {
            b->used = sCtrNeighbourClock;
            return i + 1;
        }
    }
    // A free bank, else the one longest unused that no connection of the
    // current map draws from.
    for (i = 0; i < CTR_NB_BANKS; i++)
    {
        struct CtrNeighbourBank *b = &sCtrNeighbourBanks[i];
        bool8 needed = FALSE;

        if (b->loaded && connections != NULL)
            for (k = 0; k < (u32)connections->count && !needed; k++)
            {
                const struct MapHeader *header = GetMapHeaderFromConnection(&connections->connections[k]);

                needed = header != NULL && header->mapLayout != NULL
                      && header->mapLayout->primaryTileset == b->primary
                      && header->mapLayout->secondaryTileset == b->secondary
                      && header->mapLayout->layoutVersion == b->version;
            }
        if (needed)
            continue;
        if (bank == NULL || !b->loaded || (bank->loaded && b->used < bank->used))
            bank = b;
        if (!b->loaded)
            break;
    }
    if (bank == NULL)
        return 0;
    uint64_t buildStart = CtrPlatform_Ticks();

    tiles = CtrTilesInPrimary(layout->layoutVersion);
    memset(sCtrNeighbourTiles, 0, sizeof(sCtrNeighbourTiles));
    bank->loaded = FALSE;
    if (!CtrLoadTilesetTiles(layout->primaryTileset, sCtrNeighbourTiles, tiles * TILE_SIZE_4BPP)
     || !CtrLoadTilesetTiles(layout->secondaryTileset, sCtrNeighbourTiles + tiles * TILE_SIZE_4BPP,
                             (NUM_TILES_TOTAL - tiles) * TILE_SIZE_4BPP)
     || !CtrLayoutColours(layout->primaryTileset, layout->secondaryTileset,
                          CtrPalsInPrimary(layout->layoutVersion), sColours))
        return 0;
    bank->primary = layout->primaryTileset;
    bank->secondary = layout->secondaryTileset;
    bank->version = layout->layoutVersion;
    bank->loaded = TRUE;
    bank->used = sCtrNeighbourClock;
    CtrVideo_LoadNeighbourBank(bank - sCtrNeighbourBanks, sCtrNeighbourTiles, sizeof(sCtrNeighbourTiles), sColours);
    {
        float ms = CtrPlatform_TickMs(CtrPlatform_Ticks() - buildStart);

        gCtrCrossNeighbourMs += ms;
        if (ms >= 3.0f)
            PORT_LOG("map timing: neighbour bank %u built in %.2f ms\n", (unsigned)(bank - sCtrNeighbourBanks), ms);
    }
    ++gCtrCrossNeighbourBanks;
    return bank - sCtrNeighbourBanks + 1;
}

// The connected layout at x, y (map grid coordinates), and where in it.
static const struct MapLayout *CtrNeighbourLayoutAt(int x, int y)
{
    const struct MapConnections *connections = gMapHeader.connections;
    int mapX = x - MAP_OFFSET, mapY = y - MAP_OFFSET;
    int i;

    if (connections == NULL
     || (mapX >= 0 && mapX < gMapHeader.mapLayout->width && mapY >= 0 && mapY < gMapHeader.mapLayout->height))
        return NULL;
    for (i = 0; i < connections->count; i++)
    {
        const struct MapConnection *connection = &connections->connections[i];
        const struct MapHeader *header = GetMapHeaderFromConnection(connection);
        const struct MapLayout *layout;
        int nx = mapX, ny = mapY;

        if (header == NULL || header->mapLayout == NULL)
            continue;
        layout = header->mapLayout;
        switch (connection->direction)
        {
        case CONNECTION_NORTH: nx -= connection->offset; ny += layout->height; break;
        case CONNECTION_SOUTH: nx -= connection->offset; ny -= gMapHeader.mapLayout->height; break;
        case CONNECTION_WEST:  nx += layout->width; ny -= connection->offset; break;
        case CONNECTION_EAST:  nx -= gMapHeader.mapLayout->width; ny -= connection->offset; break;
        default: continue;
        }
        if (nx >= 0 && nx < layout->width && ny >= 0 && ny < layout->height)
            return layout;
    }
    return NULL;
}

/*
 * East-west gatehouses whose far door leads to another map: the GBA's view
 * never reached behind the building, so the map runs into forest (or its
 * border, or the neighbour's own copy of the gate) right there, and the wider
 * view showed the road stopping dead at the gate. gen_gate_views.py lists
 * the road drawn on past each such building's far side. Drawn only.
 */
struct CtrGateView
{
    u16 layoutId;
    s16 x, y;
    u8 width, height;
    const u16 *cells; // 0xFFFF: draw what is there
};

#define CTR_GATE_CUSTOM      0xC000
#define CTR_GATE_CUSTOM_MASK 0xF000

#include "constants/layouts.h"
#include "data/ctr_gate_views.h"
// The spots past map edges picked on the edge gallery (gen_edge_cells.py).
#include "data/ctr_edge_cells.h"

// The cell drawn at mapX, mapY: a metatile id, CTR_GATE_CUSTOM plus an index
// into sCtrGateCustom, or 0xFFFF when none is listed.
static bool8 CtrNeighbourViewAt(int mapX, int mapY, bool8 handOnly, const struct MapLayout **outLayout, u16 *metatileId);

/*
 * Maps holding rooms the GBA never shows together (gen_rooms.py): Goldenrod's
 * underground entrance, the Lighthouse's floors, the Ruins' chambers. The
 * 3DS's wider view showed the next room over beside the player's: a room the
 * player is not in, and the GBA could not show from where they are, is drawn
 * as the map's dark (and its people kept hidden, script_movement.c).
 */
struct CtrRoomLayout
{
    u16 layoutId;
    u16 width, height;
    u16 empty;
    const u8 *room;
    const u32 *hide;
};

#include "data/ctr_rooms.h"

static const struct CtrRoomLayout *CtrRooms_Layout(void)
{
    u32 i;

    for (i = 0; i < ARRAY_COUNT(sCtrRoomLayouts); i++)
        if (sCtrRoomLayouts[i].layoutId == gMapHeader.mapLayoutId)
            return &sCtrRoomLayouts[i];
    return NULL;
}

static u8 CtrRooms_At(const struct CtrRoomLayout *rooms, int x, int y)
{
    if (x < 0 || y < 0 || x >= rooms->width || y >= rooms->height)
        return 0;
    return rooms->room[y * rooms->width + x];
}

// Whether map cell x, y is in a room hidden from where the player is.
bool8 CtrRooms_Hidden(int x, int y)
{
    const struct CtrRoomLayout *rooms = CtrRooms_Layout();
    u8 player, room;

    if (rooms == NULL)
        return FALSE;
    room = CtrRooms_At(rooms, x, y);
    player = CtrRooms_At(rooms, gSaveBlock1Ptr->pos.x, gSaveBlock1Ptr->pos.y);
    return player != 0 && room != 0 && ((rooms->hide[player] >> room) & 1);
}

static u16 CtrGateViewCell(int mapX, int mapY)
{
    u32 i;

    // Another room, out of sight: the map's dark.
    if (CtrRooms_Hidden(mapX, mapY))
        return CtrRooms_Layout()->empty;

    // Painted by hand on the edge painter: over everything worked out,
    // a gatehouse's road views too (Ecruteak's way to Route 42).
    for (i = 0; i < CTR_EDGE_HAND_VIEWS; i++)
    {
        const struct CtrGateView *view = &sCtrEdgeViews[i];
        int cx = mapX - view->x, cy = mapY - view->y;

        if (view->layoutId == gMapHeader.mapLayoutId
         && cx >= 0 && cy >= 0 && cx < view->width && cy < view->height
         && view->cells[cy * view->width + cx] != 0xFFFF)
            return view->cells[cy * view->width + cx];
    }
    for (i = 0; i < ARRAY_COUNT(sCtrGateViews); i++)
    {
        const struct CtrGateView *view = &sCtrGateViews[i];
        int cx = mapX - view->x, cy = mapY - view->y;

        if (view->layoutId != gMapHeader.mapLayoutId
         || cx < 0 || cy < 0 || cx >= view->width || cy >= view->height
         || view->cells[cy * view->width + cx] == 0xFFFF)
            continue;
        return view->cells[cy * view->width + cx];
    }
    for (i = 0; i < ARRAY_COUNT(sCtrEdgeViews); i++)
    {
        const struct CtrGateView *view = &sCtrEdgeViews[i];
        int cx = mapX - view->x, cy = mapY - view->y;

        if (view->layoutId != gMapHeader.mapLayoutId
         || cx < 0 || cy < 0 || cx >= view->width || cy >= view->height
         || view->cells[cy * view->width + cx] == 0xFFFF)
            continue;
        // A marked spot's fill gives way to a joined map's painting there:
        // what the hand put past the edge beats what was worked out.
        if (i >= CTR_EDGE_HAND_VIEWS)
        {
            const struct MapLayout *layout;
            u16 id;

            if (CtrNeighbourViewAt(mapX, mapY, TRUE, &layout, &id))
                return 0xFFFF;
        }
        return view->cells[cy * view->width + cx];
    }
    return 0xFFFF;
}

// Listed cells drawn as one of the current tilesets' metatiles.
/*
 * A joined map's own edge views (painted on the edge painter, or a marked
 * spot's fill), at a cell past the current map's edge: what that map shows
 * there when it is the current one, so crossing into it or out of it changes
 * nothing on screen. Its view's metatile, and the map's layout.
 */
// Whether joined map j (other than the one at index except) has a cell of
// its own at mapX, mapY: there its real ground is drawn, not another map's
// view past that map's edge.
static bool8 CtrInsideOtherJoinedMap(int mapX, int mapY, int except)
{
    const struct MapConnections *connections = gMapHeader.connections;
    const struct MapLayout *current = gMapHeader.mapLayout;
    int j;

    for (j = 0; j < connections->count; j++)
    {
        const struct MapConnection *connection = &connections->connections[j];
        const struct MapHeader *header;
        int nx = mapX, ny = mapY;

        if (j == except)
            continue;
        header = GetMapHeaderFromConnection(connection);
        if (header == NULL || header->mapLayout == NULL)
            continue;
        switch (connection->direction)
        {
        case CONNECTION_NORTH: nx -= connection->offset; ny += header->mapLayout->height; break;
        case CONNECTION_SOUTH: nx -= connection->offset; ny -= current->height; break;
        case CONNECTION_WEST:  nx += header->mapLayout->width; ny -= connection->offset; break;
        case CONNECTION_EAST:  nx -= current->width; ny -= connection->offset; break;
        default: continue;
        }
        if (nx >= 0 && ny >= 0 && nx < header->mapLayout->width && ny < header->mapLayout->height)
            return TRUE;
    }
    return FALSE;
}

static bool8 CtrNeighbourViewAt(int mapX, int mapY, bool8 handOnly, const struct MapLayout **outLayout, u16 *metatileId)
{
    const struct MapConnections *connections = gMapHeader.connections;
    const struct MapLayout *current = gMapHeader.mapLayout;
    int i;
    u32 k;

    if (connections == NULL || current == NULL
     || (mapX >= 0 && mapX < current->width && mapY >= 0 && mapY < current->height))
        return FALSE;
    for (i = 0; i < connections->count; i++)
    {
        const struct MapConnection *connection = &connections->connections[i];
        const struct MapHeader *header = GetMapHeaderFromConnection(connection);
        const struct MapLayout *layout;
        int nx = mapX, ny = mapY;

        if (header == NULL || header->mapLayout == NULL)
            continue;
        layout = header->mapLayout;
        switch (connection->direction)
        {
        case CONNECTION_NORTH: nx -= connection->offset; ny += layout->height; break;
        case CONNECTION_SOUTH: nx -= connection->offset; ny -= current->height; break;
        case CONNECTION_WEST:  nx += layout->width; ny -= connection->offset; break;
        case CONNECTION_EAST:  nx -= current->width; ny -= connection->offset; break;
        default: continue;
        }
        for (k = 0; k < (handOnly ? (u32)CTR_EDGE_HAND_VIEWS : ARRAY_COUNT(sCtrEdgeViews)); k++)
        {
            const struct CtrGateView *view = &sCtrEdgeViews[k];
            int cx = nx - view->x, cy = ny - view->y;

            if (view->layoutId != header->mapLayoutId
             || cx < 0 || cy < 0 || cx >= view->width || cy >= view->height
             || view->cells[cy * view->width + cx] == 0xFFFF)
                continue;
            // Route 38's fill past its west edge stops where Olivine City,
            // joined below Route 39, has ground of its own.
            if (CtrInsideOtherJoinedMap(mapX, mapY, i))
                break;
            *outLayout = layout;
            *metatileId = view->cells[cy * view->width + cx];
            return TRUE;
        }
    }
    return FALSE;
}

static bool8 CtrGateViewAt(int mapX, int mapY, u16 *metatileId)
{
    u16 cell = CtrGateViewCell(mapX, mapY);

    if (cell == 0xFFFF || (cell & CTR_GATE_CUSTOM_MASK) == CTR_GATE_CUSTOM)
        return FALSE;
    *metatileId = cell;
    return TRUE;
}

const u16 *MapGridGetCameraCustomMetatile(int x, int y)
{
    u16 cell = CtrGateViewCell(x - MAP_OFFSET, y - MAP_OFFSET);

    if (cell == 0xFFFF || (cell & CTR_GATE_CUSTOM_MASK) != CTR_GATE_CUSTOM)
        return NULL;
    return sCtrGateCustom[cell & ~CTR_GATE_CUSTOM_MASK];
}

struct CtrForestStandins
{
    const struct Tileset *tileset;
    u16 count;
    const u16 (*pairs)[2];
};

#include "data/ctr_forest.h"

static bool8 CtrIsForestPrimary(const struct Tileset *tileset)
{
    u32 i;

    for (i = 0; i < ARRAY_COUNT(sCtrForestPrimaries); i++)
        if (sCtrForestPrimaries[i] == tileset)
            return TRUE;
    return FALSE;
}

static bool8 CtrNeighbourForestPiece(const struct MapLayout *layout, u16 id, u16 *drawn);

// A piece of the current map's forest: a tree piece, or one of its own
// coloured trees standing for one (Ecruteak's).
static bool8 CtrIsForestId(u16 id)
{
    const struct MapLayout *current = gMapHeader.mapLayout;
    const struct Tileset *holder;
    u32 i, k;

    for (i = 0; i < ARRAY_COUNT(sCtrForestIds); i++)
        if (sCtrForestIds[i] == id)
            return TRUE;
    holder = id < CtrMetatilesInPrimary(current->layoutVersion) ? current->primaryTileset : current->secondaryTileset;
    for (i = 0; i < ARRAY_COUNT(sCtrForestStandins); i++)
        if (sCtrForestStandins[i].tileset == holder)
            for (k = 0; k < sCtrForestStandins[i].count; k++)
                if (sCtrForestStandins[i].pairs[k][0] == id)
                    return TRUE;
    return FALSE;
}

static bool8 CtrIsForestInterior(u16 id)
{
    return id == 0x014 || id == 0x015 || id == 0x01c || id == 0x01d;
}

// A neighbouring Johto map's tree piece, as the current map's metatile that
// draws it in the current map's kind of forest (gen_gate_views.py). Where one
// forest runs on across the join without a break, the current map's own rows
// and columns of trees carry on into it: the neighbour's may stand half a
// tree off them. A break of any kind on the way (grass, a path, a fence, the
// foot of a tree with ground before it) leaves the neighbour's forest as it
// is, which is what the GBA draws.
static bool8 CtrNeighbourForestMetatile(const struct MapLayout *layout, int mapX, int mapY, u16 id, u16 *drawn)
{
    const struct MapLayout *current = gMapHeader.mapLayout;
    int dx = 0, dy = 0, x = mapX, y = mapY, dist;
    bool8 beyondX = mapX < 0 || mapX >= current->width;
    bool8 beyondY = mapY < 0 || mapY >= current->height;

    if (!CtrNeighbourForestPiece(layout, id, &id))
        return FALSE;
    if (!CtrIsForestInterior(id) || (beyondX && beyondY))
        goto done;
    if (beyondY)
        dy = mapY < 0 ? 1 : -1;
    else
        dx = mapX < 0 ? 1 : -1;
    // Only where the two forests meet out of step: at the join, in this row
    // (or column), the current map's last piece and the neighbour's first
    // both inside the forest and not the halves that go side by side. A join
    // already in step (Azalea Town and Route 33), or one with a break at it,
    // is drawn as the GBA draws it; realigned anyway, the neighbour's inner
    // pieces were turned half a tree off its own edge pieces beside them.
    {
        int inX = mapX, inY = mapY, outX = mapX, outY = mapY;
        u16 inside, outside, piece;

        if (dy)
        {
            inY = mapY < 0 ? 0 : current->height - 1;
            outY = mapY < 0 ? -1 : current->height;
        }
        else
        {
            inX = mapX < 0 ? 0 : current->width - 1;
            outX = mapX < 0 ? -1 : current->width;
        }
        inside = MapGridGetMetatileIdAt(inX + MAP_OFFSET, inY + MAP_OFFSET);
        outside = MapGridGetMetatileIdAt(outX + MAP_OFFSET, outY + MAP_OFFSET);
        if (!CtrIsForestInterior(inside) || !CtrNeighbourForestPiece(layout, outside, &piece)
         || !CtrIsForestInterior(piece) || piece == (inside ^ (dy ? 0x008 : 0x001)))
            goto done;
    }
    // And only where the neighbour's forest is solid across the join's
    // direction: up and down this column (or along this row) only inner
    // pieces until it ends. Its tree tops or feet there stay where the
    // neighbour has them, so its inner pieces moved half a tree would no
    // longer sit under them - a tree drawn over another (Azalea Town's
    // block beside Route 33) - and the GBA draws it as it is.
    {
        s32 sign, d;

        for (sign = -1; sign <= 1; sign += 2)
            for (d = 1; d <= 16; d++)
            {
                int cx = dy ? mapX + sign * d : mapX, cy = dy ? mapY : mapY + sign * d;
                u16 at = MapGridGetMetatileIdAt(cx + MAP_OFFSET, cy + MAP_OFFSET), piece;

                if (!CtrNeighbourForestPiece(layout, at, &piece))
                    break;
                if (!CtrIsForestInterior(piece))
                    goto done;
            }
    }
    // Straight toward the current map, through its trees only, to the first
    // interior piece of its own forest.
    for (dist = 1; dist <= 12; dist++)
    {
        u16 at, piece;

        x += dx;
        y += dy;
        at = MapGridGetMetatileIdAt(x + MAP_OFFSET, y + MAP_OFFSET);
        if (x >= 0 && x < current->width && y >= 0 && y < current->height)
        {
            if (!CtrIsForestId(at))
                break;
            if (CtrIsForestInterior(at))
            {
                // Tops and bottoms alternate down the rows (0x014 <-> 0x01c),
                // left and right halves along the columns (0x014 <-> 0x015).
                id = (dist & 1) ? (at ^ (dy ? 0x008 : 0x001)) : at;
                break;
            }
        }
        else if (!CtrNeighbourForestPiece(layout, at, &piece))
            break;
    }
done:
    *drawn = id;
    return TRUE;
}

static bool8 CtrNeighbourForestPiece(const struct MapLayout *layout, u16 id, u16 *drawn)
{
    const struct MapLayout *current = gMapHeader.mapLayout;
    const struct Tileset *holder;
    u32 i, k;

    if (layout->layoutVersion != current->layoutVersion
     || !CtrIsForestPrimary(layout->primaryTileset) || !CtrIsForestPrimary(current->primaryTileset))
        return FALSE;
    for (i = 0; i < ARRAY_COUNT(sCtrForestIds); i++)
        if (sCtrForestIds[i] == id)
        {
            *drawn = id;
            return TRUE;
        }
    holder = id < CtrMetatilesInPrimary(layout->layoutVersion) ? layout->primaryTileset : layout->secondaryTileset;
    for (i = 0; i < ARRAY_COUNT(sCtrForestStandins); i++)
        if (sCtrForestStandins[i].tileset == holder)
            for (k = 0; k < sCtrForestStandins[i].count; k++)
                if (sCtrForestStandins[i].pairs[k][0] == id)
                {
                    *drawn = sCtrForestStandins[i].pairs[k][1];
                    return TRUE;
                }
    return FALSE;
}

// A neighbouring map's primary metatile built the same as the current
// primary's: a variant of the same tileset (Johto's General, NorthEast, ...)
// differing in its colours. Drawn as the current map's, so a forest running
// on across the connection keeps one colour rather than changing at the seam.
static bool8 CtrNeighbourSharesMetatile(const struct MapLayout *layout, u16 id)
{
    const struct MapLayout *current = gMapHeader.mapLayout;
    const u16 *theirs, *ours;

    if (layout->layoutVersion != current->layoutVersion || id >= CtrMetatilesInPrimary(layout->layoutVersion)
     || layout->primaryTileset == NULL || current->primaryTileset == NULL
     || layout->primaryTileset->metatiles == NULL || current->primaryTileset->metatiles == NULL)
        return FALSE;
    if (layout->primaryTileset == current->primaryTileset)
        return TRUE;
    theirs = Port_ResolveAssetPointer(layout->primaryTileset->metatiles);
    ours = Port_ResolveAssetPointer(current->primaryTileset->metatiles);
    return theirs != NULL && ours != NULL
        && memcmp(theirs + id * NUM_TILES_PER_METATILE, ours + id * NUM_TILES_PER_METATILE,
                  NUM_TILES_PER_METATILE * sizeof(u16)) == 0;
}

// A neighbouring map's metatile at x, y drawn with its own tilesets: its
// tiles and layer type, and the bank they come from, plus one. 0 when the
// cell is the current map's or shares its tilesets.
u32 MapGridGetCameraNeighbourMetatile(int x, int y, u16 metatileId, const u16 **tiles, u8 *layerType)
{
    const struct MapLayout *layout = CtrNeighbourLayoutAt(x, y);
    const struct Tileset *tileset;
    u32 bank, split, attribute;
    u16 id = metatileId;

    // The road drawn past a gatehouse is the current tilesets' art.
    if (CtrGateViewCell(x - MAP_OFFSET, y - MAP_OFFSET) != 0xFFFF)
        return 0;

    // A joined map's view there: its metatile, with its tilesets, as is.
    {
        const struct MapLayout *viewLayout;

        if (CtrNeighbourViewAt(x - MAP_OFFSET, y - MAP_OFFSET, FALSE, &viewLayout, &id))
        {
            if (CtrNeighbourSharesMetatile(viewLayout, id) || (bank = CtrNeighbourBankFor(viewLayout)) == 0)
                return 0;
            layout = viewLayout;
            goto banked;
        }
    }
    if (layout == NULL || CtrNeighbourSharesMetatile(layout, id)
     || CtrNeighbourForestMetatile(layout, x - MAP_OFFSET, y - MAP_OFFSET, id, &id)
     || (bank = CtrNeighbourBankFor(layout)) == 0)
        return 0;
banked:
    split = CtrMetatilesInPrimary(layout->layoutVersion);
    tileset = id < split ? layout->primaryTileset : layout->secondaryTileset;
    if (id >= split)
        id -= split;
    if (tileset == NULL || tileset->metatiles == NULL || tileset->metatileAttributes == NULL)
        return 0;
    *tiles = (const u16 *)Port_ResolveAssetPointer(tileset->metatiles) + id * NUM_TILES_PER_METATILE;
    if (layout->layoutVersion == LAYOUT_VERSION_FRLG)
        attribute = ((const u32 *)Port_ResolveAssetPointer(tileset->metatileAttributes))[id];
    else
        attribute = ((const u16 *)Port_ResolveAssetPointer(tileset->metatileAttributes))[id];
    *layerType = ExtractMetatileAttribute(attribute, METATILE_ATTRIBUTE_LAYER_TYPE, layout->layoutVersion);
    return bank;
}

// Indoor layouts often hold several rooms apart in the black: the GBA's view
// never reaches from one to the next, the widened 3DS view does. The grid is
// split into its parts - cells joined side by side, the black between them
// (metatile 0 and the layout's border blocks) belonging to none - and the
// parts the player isn't in are drawn as the border, their people not spawned.
static u8 sCtrRoomOf[MAX_MAP_DATA_SIZE];
static u16 sCtrRoomStack[MAX_MAP_DATA_SIZE];
// Cells the GBA's view could show from somewhere in sCtrNearRoom: within 7
// metatiles across and 5 up or down of it. Other rooms there stay drawn.
static u8 sCtrNear[MAX_MAP_DATA_SIZE];
static u8 sCtrNearRoom;
static const struct MapLayout *sCtrRoomsLayout;
static const struct MapLayout *sCtrEdgeLayout; // the edges below were found for
static u16 sCtrRoomsMapId;
static bool8 sCtrRoomsOn;

#define CTR_GBA_VIEW_REACH_X 7
#define CTR_GBA_VIEW_REACH_Y 5

// A cell of the room the player can stand on: the GBA's view reaches out
// from those, not from the room's walls (6 columns of black between the Ruins
// of Alph's chambers left a column of the next one's wall in sight).
#define CTR_ROOM_STANDABLE(i, room) \
    (sCtrRoomOf[i] == (room) && UNPACK_COLLISION(gBackupMapLayout.map[i]) == 0)

static void CtrFindNear(u8 room)
{
    s32 width = gBackupMapLayout.width, height = gBackupMapLayout.height, x, y, k;

    sCtrNearRoom = room;
    for (y = 0; y < height; y++)
    {
        s32 last = -1000;

        // Across: the nearest cell of the room on either side of each cell.
        for (x = 0; x < width; x++)
        {
            if (CTR_ROOM_STANDABLE(x + y * width, room))
                last = x;
            sCtrNear[x + y * width] = x - last <= CTR_GBA_VIEW_REACH_X;
        }
        last = 1000;
        for (x = width - 1; x >= 0; x--)
        {
            if (CTR_ROOM_STANDABLE(x + y * width, room))
                last = x;
            if (last - x <= CTR_GBA_VIEW_REACH_X)
                sCtrNear[x + y * width] = 1;
        }
    }
    // Then up and down, from those (bit 1 marks the result).
    for (x = 0; x < width; x++)
        for (y = 0; y < height; y++)
        {
            bool8 near = FALSE;

            for (k = -CTR_GBA_VIEW_REACH_Y; k <= CTR_GBA_VIEW_REACH_Y && !near; k++)
                if (y + k >= 0 && y + k < height && (sCtrNear[x + (y + k) * width] & 1))
                    near = TRUE;
            if (near)
                sCtrNear[x + y * width] |= 2;
        }
}

static void CtrForgetRooms(void)
{
    sCtrRoomsLayout = NULL;
    sCtrEdgeLayout = NULL;
}

static bool8 CtrRoomVoid(u16 block, const u16 *border, u32 borderCount)
{
    u32 i, id = UNPACK_METATILE(block);

    if (id == 0 || id == MAPGRID_UNDEFINED)
        return TRUE;
    for (i = 0; i < borderCount; i++)
        if (UNPACK_METATILE(border[i]) == id)
            return TRUE;
    return FALSE;
}

static void CtrFindRooms(void)
{
    const struct MapLayout *layout = gMapHeader.mapLayout;
    u16 id = (gSaveBlock1Ptr->location.mapGroup << 8) | gSaveBlock1Ptr->location.mapNum;
    s32 width = gBackupMapLayout.width, height = gBackupMapLayout.height, cells = width * height;
    const u16 *border;
    u32 borderCount;
    s32 i, room = 0;

    if (sCtrRoomsLayout == layout && sCtrRoomsMapId == id)
        return;
    sCtrRoomsLayout = layout;
    sCtrRoomsMapId = id;
    sCtrRoomsOn = FALSE;
    sCtrNearRoom = 0;
    // Indoors, rooms sit apart in black. Underground too: a cave's walls are
    // metatiles of their own, so a cave stays one room, and only chambers set
    // apart by the border (the Ruins of Alph's puzzle rooms, side by side in
    // one map) are told apart - what the GBA could see of them from where the
    // player is stays drawn (CtrFindNear). Out of doors what lies past the
    // trees is more of the place, as the wider view shows.
    if (layout == NULL || gMapHeader.connections != NULL
     || (!IsMapTypeIndoors(gMapHeader.mapType) && gMapHeader.mapType != MAP_TYPE_NONE
         && gMapHeader.mapType != MAP_TYPE_UNDERGROUND)
     || cells <= 0 || cells > MAX_MAP_DATA_SIZE)
        return;
    border = Port_ResolveAssetPointer(layout->border);
    borderCount = border != NULL ? layout->borderWidth * layout->borderHeight : 0;
    for (i = 0; i < cells; i++)
        sCtrRoomOf[i] = 0;
    for (i = 0; i < cells; i++)
    {
        s32 top = 0;

        if (sCtrRoomOf[i] != 0 || CtrRoomVoid(gBackupMapLayout.map[i], border, borderCount))
            continue;
        if (room == 255)
            return;
        room++;
        sCtrRoomOf[i] = room;
        sCtrRoomStack[top++] = i;
        while (top > 0)
        {
            s32 cell = sCtrRoomStack[--top], x = cell % width, y = cell / width, k;
            s32 next[4] = {x > 0 ? cell - 1 : -1, x < width - 1 ? cell + 1 : -1,
                           y > 0 ? cell - width : -1, y < height - 1 ? cell + width : -1};

            for (k = 0; k < 4; k++)
                if (next[k] >= 0 && sCtrRoomOf[next[k]] == 0
                 && !CtrRoomVoid(gBackupMapLayout.map[next[k]], border, borderCount))
                {
                    sCtrRoomOf[next[k]] = room;
                    sCtrRoomStack[top++] = next[k];
                }
        }
    }
    sCtrRoomsOn = room > 1;
}

// Whether the cell at x, y (map grid coordinates) is in another room of the
// layout than the player, and then the border block to draw there instead.
bool8 MapGridIsCameraOtherRoom(int x, int y, u16 *borderMetatile)
{
    s32 px = gSaveBlock1Ptr->pos.x + MAP_OFFSET, py = gSaveBlock1Ptr->pos.y + MAP_OFFSET;
    u8 room, playerRoom;

    CtrFindRooms();
    if (!sCtrRoomsOn || !AreCoordsWithinMapGridBounds(x, y) || !AreCoordsWithinMapGridBounds(px, py))
        return FALSE;
    room = sCtrRoomOf[x + gBackupMapLayout.width * y];
    playerRoom = sCtrRoomOf[px + gBackupMapLayout.width * py];
    if (room == 0 || playerRoom == 0 || room == playerRoom)
        return FALSE;
    if (sCtrNearRoom != playerRoom)
        CtrFindNear(playerRoom);
    if (sCtrNear[x + gBackupMapLayout.width * y] & 2)
        return FALSE;
    if (borderMetatile != NULL)
        *borderMetatile = UNPACK_METATILE(GetBorderBlockAt(x, y));
    return TRUE;
}

/*
 * Past an edge without a connection the map shows its border metatiles. Where
 * the GBA's view can never reach past that edge (nothing walkable near it),
 * the map's art often runs into the edge as a pattern - the Department
 * Store's roof sits on the building's front, rows of windows down to the
 * map's last row - and the widened view showed it cut off above the border.
 * There the edge's repeating rows are drawn on instead: the smallest period
 * the last rows repeat with, if the edge isn't border already. Drawn only;
 * the grid, and so collision and everything else, is untouched.
 */
#define CTR_EDGE_MAX_PERIOD 6
// Rows (or columns) the GBA's 240x160 view reaches from the player.
#define CTR_GBA_REACH_UP    6
#define CTR_GBA_REACH_DOWN  5
#define CTR_GBA_REACH_SIDE  8

static s8 sCtrEdgePeriod[4]; // north, south, west, east; 0: none

static bool8 CtrEdgeIsBorder(u16 id)
{
    u32 i;
    const u16 *border = gMapHeader.mapLayout->border;
    u32 count = gMapHeader.mapLayout->borderWidth * gMapHeader.mapLayout->borderHeight;

    if (id == 0 || id == MAPGRID_UNDEFINED)
        return TRUE;
    for (i = 0; i < count; i++)
        if (UNPACK_METATILE(border[i]) == id)
            return TRUE;
    return FALSE;
}

// The metatile at line `line` (a row for north/south, a column for the
// others) and position `at` along it, map coordinates.
static u16 CtrEdgeAt(u32 side, int line, int at)
{
    return side < 2 ? MapGridGetMetatileIdAt(at + MAP_OFFSET, line + MAP_OFFSET)
                    : MapGridGetMetatileIdAt(line + MAP_OFFSET, at + MAP_OFFSET);
}

// Cells the player can get to: from the map's warps and connected edges,
// over collision-free cells. Art the map never lets anyone near (the store's
// front below its roof) can be collision-free too, so "walkable" won't do.
static u8 sCtrEdgeReach[(MAX_MAP_DATA_SIZE + 7) / 8];
#define REACH_GET(i) (sCtrEdgeReach[(i) >> 3] & (1 << ((i) & 7)))
#define REACH_SET(i) (sCtrEdgeReach[(i) >> 3] |= (1 << ((i) & 7)))

static void CtrEdgeReachFrom(int x, int y, u32 *count)
{
    const struct MapLayout *layout = gMapHeader.mapLayout;
    int i = x + y * layout->width;

    if (x < 0 || y < 0 || x >= layout->width || y >= layout->height || REACH_GET(i)
     || MapGridGetCollisionAt(x + MAP_OFFSET, y + MAP_OFFSET) != 0)
        return;
    REACH_SET(i);
    sCtrRoomStack[(*count)++] = i;
}

static void CtrEdgeFindReach(void)
{
    const struct MapLayout *layout = gMapHeader.mapLayout;
    const struct MapConnections *connections = gMapHeader.connections;
    u32 count = 0, i;
    int c, a;

    memset(sCtrEdgeReach, 0, sizeof(sCtrEdgeReach));
    if (layout->width * layout->height > MAX_MAP_DATA_SIZE)
        return;
    if (gMapHeader.events != NULL)
        for (i = 0; i < gMapHeader.events->warpCount; i++)
        {
            // A warp's own cell may be a door (not collision-free): the cells
            // beside it are where the player stands.
            int wx = gMapHeader.events->warps[i].x, wy = gMapHeader.events->warps[i].y;

            CtrEdgeReachFrom(wx, wy, &count);
            CtrEdgeReachFrom(wx, wy + 1, &count);
            CtrEdgeReachFrom(wx, wy - 1, &count);
            CtrEdgeReachFrom(wx + 1, wy, &count);
            CtrEdgeReachFrom(wx - 1, wy, &count);
        }
    if (connections != NULL)
        for (c = 0; c < connections->count; c++)
        {
            u8 d = connections->connections[c].direction;

            if (d == CONNECTION_NORTH || d == CONNECTION_SOUTH)
                for (a = 0; a < layout->width; a++)
                    CtrEdgeReachFrom(a, d == CONNECTION_NORTH ? 0 : layout->height - 1, &count);
            else if (d == CONNECTION_WEST || d == CONNECTION_EAST)
                for (a = 0; a < layout->height; a++)
                    CtrEdgeReachFrom(d == CONNECTION_WEST ? 0 : layout->width - 1, a, &count);
        }
    while (count > 0)
    {
        u32 cell = sCtrRoomStack[--count];
        int x = cell % layout->width, y = cell / layout->width;

        CtrEdgeReachFrom(x + 1, y, &count);
        CtrEdgeReachFrom(x - 1, y, &count);
        CtrEdgeReachFrom(x, y + 1, &count);
        CtrEdgeReachFrom(x, y - 1, &count);
    }
}

static s8 CtrEdgeFindPeriod(u32 side)
{
    const struct MapLayout *layout = gMapHeader.mapLayout;
    int lines = side < 2 ? layout->height : layout->width;
    int length = side < 2 ? layout->width : layout->height;
    // Line k from the edge, inwards.
#define EDGE_LINE(k) ((side == 0 || side == 2) ? (k) : lines - 1 - (k))
    int nearest = -1, reach, k, at, p;
    bool8 art = FALSE;

    // How close to the edge the player can get.
    for (k = 0; k < lines && nearest < 0; k++)
        for (at = 0; at < length; at++)
        {
            int line = EDGE_LINE(k);
            int mx = side < 2 ? at : line, my = side < 2 ? line : at;

            if (REACH_GET(mx + my * layout->width))
            {
                nearest = k;
                break;
            }
        }
    reach = side == 0 ? CTR_GBA_REACH_UP : side == 1 ? CTR_GBA_REACH_DOWN : CTR_GBA_REACH_SIDE;
    if (nearest < 0 || nearest < reach)
        return 0;
    for (at = 0; at < length && !art; at++)
        art = !CtrEdgeIsBorder(CtrEdgeAt(side, EDGE_LINE(0), at));
    if (!art)
        return 0;
    for (p = 1; p <= CTR_EDGE_MAX_PERIOD && 2 * p <= lines; p++)
    {
        bool8 repeats = TRUE;

        for (k = 0; k < p && repeats; k++)
            for (at = 0; at < length && repeats; at++)
                repeats = CtrEdgeAt(side, EDGE_LINE(k), at) == CtrEdgeAt(side, EDGE_LINE(k + p), at);
        if (repeats)
            return p;
    }
    return 0;
#undef EDGE_LINE
}

// Sides whose last rows look better carried on than the border, though they
// don't repeat exactly (3ds_port/scripts/gen_edge_fill.py).
struct CtrEdgeFill
{
    u16 layoutId;
    u8 side;
    u8 period;
};

#include "data/ctr_edge_fill.h"

static s8 CtrEdgeListedPeriod(u32 side)
{
    u32 i;

    for (i = 0; i < ARRAY_COUNT(sCtrEdgeFills); i++)
        if (sCtrEdgeFills[i].period != 0 && sCtrEdgeFills[i].layoutId == gMapHeader.mapLayoutId
         && sCtrEdgeFills[i].side == side)
            return sCtrEdgeFills[i].period;
    return 0;
}

static bool8 CtrEdgeHasConnection(u8 direction)
{
    const struct MapConnections *connections = gMapHeader.connections;
    int i;

    if (connections != NULL)
        for (i = 0; i < connections->count; i++)
            if (connections->connections[i].direction == direction)
                return TRUE;
    return FALSE;
}

// Map coordinate `v` past an edge of `size` lines, on that edge's period;
// FALSE when that side is not continued.
static bool8 CtrEdgeFold(int *v, int size, u32 lowSide, u32 highSide)
{
    int p;

    if (*v >= 0 && *v < size)
        return TRUE;
    p = sCtrEdgePeriod[*v < 0 ? lowSide : highSide];
    if (p <= 0)
        return FALSE;
    if (*v < 0)
        *v = ((*v % p) + p) % p;
    else
        *v = size - p + (*v - (size - p)) % p;
    return TRUE;
}

static bool8 CtrEdgeContinue(int *mapX, int *mapY)
{
    const struct MapLayout *layout = gMapHeader.mapLayout;

    if (sCtrEdgeLayout != layout)
    {
        static const u8 sDirections[4] = {CONNECTION_NORTH, CONNECTION_SOUTH, CONNECTION_WEST, CONNECTION_EAST};
        u32 side;

        sCtrEdgeLayout = layout;
        CtrEdgeFindReach();
        for (side = 0; side < 4; side++)
        {
            sCtrEdgePeriod[side] = CtrEdgeHasConnection(sDirections[side]) ? 0 : CtrEdgeFindPeriod(side);
            if (sCtrEdgePeriod[side] == 0 && !CtrEdgeHasConnection(sDirections[side]))
                sCtrEdgePeriod[side] = CtrEdgeListedPeriod(side);
        }
    }
    return CtrEdgeFold(mapY, layout->height, 0, 1) && CtrEdgeFold(mapX, layout->width, 2, 3);
}

// The metatile to draw at x, y (map grid coordinates) for metatileId, the one
// the grid holds there.
u16 MapGridGetCameraDrawMetatileAt(int x, int y, u16 metatileId)
{
    const struct MapConnections *connections = gMapHeader.connections;
    int mapX = x - MAP_OFFSET, mapY = y - MAP_OFFSET;
    int i;

    if (CtrGateViewAt(mapX, mapY, &metatileId))
        return metatileId;
    {
        const struct MapLayout *viewLayout;

        if (CtrNeighbourViewAt(mapX, mapY, FALSE, &viewLayout, &metatileId))
            return metatileId;
    }

    if (gMapHeader.mapLayout != NULL
     && (mapX < 0 || mapX >= gMapHeader.mapLayout->width || mapY < 0 || mapY >= gMapHeader.mapLayout->height))
    {
        int ex = mapX, ey = mapY;

        if (CtrEdgeContinue(&ex, &ey))
            return MapGridGetMetatileIdAt(ex + MAP_OFFSET, ey + MAP_OFFSET);
    }

    if (connections == NULL
     || (mapX >= 0 && mapX < gMapHeader.mapLayout->width && mapY >= 0 && mapY < gMapHeader.mapLayout->height))
        return metatileId;
    for (i = 0; i < connections->count; i++)
    {
        const struct MapConnection *connection = &connections->connections[i];
        const struct MapHeader *header = GetMapHeaderFromConnection(connection);
        const struct MapLayout *layout;
        const struct CtrNeighbourRemap *remap;
        int nx = mapX, ny = mapY, lo, hi;

        if (header == NULL || header->mapLayout == NULL)
            continue;
        layout = header->mapLayout;
        switch (connection->direction)
        {
        case CONNECTION_NORTH: nx -= connection->offset; ny += layout->height; break;
        case CONNECTION_SOUTH: nx -= connection->offset; ny -= gMapHeader.mapLayout->height; break;
        case CONNECTION_WEST:  nx += layout->width; ny -= connection->offset; break;
        case CONNECTION_EAST:  nx -= gMapHeader.mapLayout->width; ny -= connection->offset; break;
        default: continue;
        }
        if (nx < 0 || nx >= layout->width || ny < 0 || ny >= layout->height)
            continue;
        if (CtrNeighbourForestMetatile(layout, mapX, mapY, metatileId, &metatileId))
            return metatileId;
        remap = FindNeighbourRemap(layout);
        if (remap == NULL || CtrNeighbourSharesMetatile(layout, metatileId))
            return metatileId;
        lo = 0;
        hi = remap->count - 1;
        while (lo <= hi)
        {
            int mid = (lo + hi) / 2;

            if (remap->pairs[mid][0] == metatileId)
                return remap->pairs[mid][1];
            if (remap->pairs[mid][0] < metatileId)
                lo = mid + 1;
            else
                hi = mid - 1;
        }
        return metatileId;
    }
    return metatileId;
}
#endif

u32 MapGridGetMetatileIdAt(int x, int y)
{
#ifdef PORT_BRIDGE
    u16 block = AreCoordsWithinMapGridBounds(x, y)
        ? gBackupMapLayout.map[x + gBackupMapLayout.width * y]
        : GetCameraConnectionBlockAt(x, y);
#else
    u16 block = GetMapGridBlockAt(x, y);
#endif

    if (block == MAPGRID_UNDEFINED)
        return GetBorderBlockAt(x, y) & MAPGRID_METATILE_ID_MASK;

    return UNPACK_METATILE(block);
}

u32 MapGridGetMetatileAttributeAt(s16 x, s16 y, u8 attributeType)
{
    u16 metatileId = MapGridGetMetatileIdAt(x, y);
    return GetAttributeByMetatileIdAndMapLayout(metatileId, attributeType, gMapHeader.mapLayout->layoutVersion);
}

u32 MapGridGetMetatileBehaviorAt(int x, int y)
{
    return MapGridGetMetatileAttributeAt(x, y, METATILE_ATTRIBUTE_BEHAVIOR);
}

u8 MapGridGetMetatileLayerTypeAt(int x, int y)
{
    return MapGridGetMetatileAttributeAt(x, y, METATILE_ATTRIBUTE_LAYER_TYPE);
}

void MapGridSetMetatileIdAt(int x, int y, u16 metatile)
{
    int i;
    if (AreCoordsWithinMapGridBounds(x, y))
    {
        i = x + y * gBackupMapLayout.width;

        // Elevation is ignored in the argument, but copy metatile ID and collision
        gBackupMapLayout.map[i] = (gBackupMapLayout.map[i] & MAPGRID_ELEVATION_MASK) | (metatile & ~MAPGRID_ELEVATION_MASK);
    }
}

void MapGridSetMetatileEntryAt(int x, int y, u16 metatile)
{
    int i;
    if (AreCoordsWithinMapGridBounds(x, y))
    {
        i = x + gBackupMapLayout.width * y;
        gBackupMapLayout.map[i] = metatile;
    }
}

u32 ExtractMetatileAttribute(u32 attributes, u8 attributeType, u8 layoutVersion)
{
    if (attributeType >= METATILE_ATTRIBUTE_COUNT)
        return attributes;

    if (layoutVersion == LAYOUT_VERSION_FRLG)
        return (attributes & sMetatileAttrMasks[attributeType]) >> sMetatileAttrShifts[attributeType];

    return (attributes & sMetatileAttrMasksEmerald[attributeType]) >> sMetatileAttrShiftsEmerald[attributeType];
}

static u32 GetAttributeByMetatileIdAndMapLayoutFrlg(u16 metatile, u8 attributeType)
{
    u32 attribute;
    if (metatile < GetNumMetatilesInPrimary(gMapHeader.mapLayout))
    {
        const u32 *attributes = (const u32*)gMapHeader.mapLayout->primaryTileset->metatileAttributes;
#ifdef PORT_BRIDGE
        Port_SetAssetDebugEx(0x0333,
                            metatile,
                            0,
                            (u16)((uintptr_t)attributes >> 16),
                            (u16)(uintptr_t)attributes);
        attributes = Port_ResolveAssetPointer(attributes);
        Port_SetAssetDebugEx(0x0334,
                            metatile,
                            0,
                            (u16)((uintptr_t)attributes >> 16),
                            (u16)(uintptr_t)attributes);
        Port_SetAssetDebugEx(0x0335, metatile, attributes[metatile], 0, CheckHeap());
#endif
        attribute = attributes[metatile];
    }
    else if (metatile < NUM_METATILES_TOTAL)
    {
        const u32 *attributes = (const u32*) gMapHeader.mapLayout->secondaryTileset->metatileAttributes;
#ifdef PORT_BRIDGE
        Port_SetAssetDebugEx(0x0336,
                            metatile,
                            1,
                            (u16)((uintptr_t)attributes >> 16),
                            (u16)(uintptr_t)attributes);
        attributes = Port_ResolveAssetPointer(attributes);
        Port_SetAssetDebugEx(0x0337,
                            metatile,
                            1,
                            (u16)((uintptr_t)attributes >> 16),
                            (u16)(uintptr_t)attributes);
        Port_SetAssetDebugEx(0x0338,
                            metatile,
                            attributes[metatile - GetNumMetatilesInPrimary(gMapHeader.mapLayout)],
                            metatile - GetNumMetatilesInPrimary(gMapHeader.mapLayout),
                            CheckHeap());
#endif
        metatile -= GetNumMetatilesInPrimary(gMapHeader.mapLayout);
        attribute = attributes[metatile];
    }
    else
    {
        return MB_INVALID;
    }

    return ExtractMetatileAttribute(attribute, attributeType, LAYOUT_VERSION_FRLG);
}

u32 GetAttributeByMetatileIdAndMapLayout(u16 metatile, u8 attributeType, u8 layoutVersion)
{
    u32 attribute;

    if (layoutVersion == LAYOUT_VERSION_FRLG)
        return GetAttributeByMetatileIdAndMapLayoutFrlg(metatile, attributeType);

    if (metatile < GetNumMetatilesInPrimary(gMapHeader.mapLayout))
    {
        const u16 *attributes = (const u16*)gMapHeader.mapLayout->primaryTileset->metatileAttributes;
#ifdef PORT_BRIDGE
        attributes = Port_ResolveAssetPointer(attributes);
#endif
        attribute = attributes[metatile];
    }
    else if (metatile < NUM_METATILES_TOTAL)
    {
        const u16 *attributes = (const u16*)gMapHeader.mapLayout->secondaryTileset->metatileAttributes;
#ifdef PORT_BRIDGE
        attributes = Port_ResolveAssetPointer(attributes);
#endif
        metatile -= GetNumMetatilesInPrimary(gMapHeader.mapLayout);
        attribute = attributes[metatile];
    }
    else
    {
        return MB_INVALID;
    }

    return ExtractMetatileAttribute(attribute, attributeType, FALSE);
}

void SaveMapView(void)
{
    int i, j;
    int x, y;
    u16 *mapView;
    int width;
    mapView = gSaveBlock1Ptr->mapView;
    width = gBackupMapLayout.width;
    x = gSaveBlock1Ptr->pos.x;
    y = gSaveBlock1Ptr->pos.y;
    for (i = y; i < y + MAP_OFFSET_H; i++)
    {
        for (j = x; j < x + MAP_OFFSET_W; j++)
            *mapView++ = sBackupMapData[width * i + j];
    }
}

static bool32 SavedMapViewIsEmpty(void)
{
    u16 i;
    u32 marker = 0;

#ifndef UBFIX
    // BUG: This loop extends past the bounds of the mapView array. Its size is only 0x100.
    for (i = 0; i < 0x200; i++)
        marker |= gSaveBlock1Ptr->mapView[i];
#else
    // UBFIX: Only iterate over 0x100
    for (i = 0; i < ARRAY_COUNT(gSaveBlock1Ptr->mapView); i++)
        marker |= gSaveBlock1Ptr->mapView[i];
#endif


    if (marker == 0)
        return TRUE;
    else
        return FALSE;
}

static void ClearSavedMapView(void)
{
    CpuFill16(0, gSaveBlock1Ptr->mapView, sizeof(gSaveBlock1Ptr->mapView));
}

static void LoadSavedMapView(void)
{
    u8 yMode;
    int i, j;
    int x, y;
    u16 *mapView;
    int width;
    mapView = gSaveBlock1Ptr->mapView;
    if (!SavedMapViewIsEmpty())
    {
        width = gBackupMapLayout.width;
        x = gSaveBlock1Ptr->pos.x;
        y = gSaveBlock1Ptr->pos.y;
        for (i = y; i < y + MAP_OFFSET_H; i++)
        {
            if (i == y && i != 0)
                yMode = 0;
            else if (i == y + MAP_OFFSET_H - 1 && i != gMapHeader.mapLayout->height - 1)
                yMode = 1;
            else
                yMode = 0xFF;

            for (j = x; j < x + MAP_OFFSET_W; j++)
            {
                if (!SkipCopyingMetatileFromSavedMap(&sBackupMapData[j + width * i], width, yMode))
                    sBackupMapData[j + width * i] = *mapView;
                mapView++;
            }
        }
        for (j = x; j < x + MAP_OFFSET_W; j++)
        {
            if (y != 0)
                FixLongGrassMetatilesWindowTop(j, y - 1);
            if (i < gMapHeader.mapLayout->height - 1)
                FixLongGrassMetatilesWindowBottom(j, y + MAP_OFFSET_H - 1);
        }
        ClearSavedMapView();
    }
}

static void MoveMapViewToBackup(enum Connection direction)
{
    int width;
    u16 *mapView;
    int x0, y0;
    int x2, y2;
    u16 *src, *dest;
    int srci, desti;
    int r9, r8;
    int x, y;
    int i, j;
    mapView = gSaveBlock1Ptr->mapView;
    width = gBackupMapLayout.width;
    r9 = 0;
    r8 = 0;
    x0 = gSaveBlock1Ptr->pos.x;
    y0 = gSaveBlock1Ptr->pos.y;
    x2 = MAP_OFFSET_W;
    y2 = MAP_OFFSET_H;

    switch (direction)
    {
    case CONNECTION_NORTH:
        y0 += 1;
        y2 = MAP_OFFSET_H - 1;
        break;
    case CONNECTION_SOUTH:
        r8 = 1;
        y2 = MAP_OFFSET_H - 1;
        break;
    case CONNECTION_WEST:
        x0 += 1;
        x2 = MAP_OFFSET_W - 1;
        break;
    case CONNECTION_EAST:
        r9 = 1;
        x2 = MAP_OFFSET_W - 1;
        break;
    default:
        break;
    }

    for (y = 0; y < y2; y++)
    {
        i = 0;
        j = 0;
        for (x = 0; x < x2; x++)
        {
            desti = width * (y + y0);
            srci = (y + r8) * MAP_OFFSET_W + r9;
            src = &mapView[srci + i];
            dest = &sBackupMapData[x0 + desti + j];
            *dest = *src;
            i++;
            j++;
        }
    }

    ClearSavedMapView();
}

enum Connection GetMapBorderIdAt(int x, int y)
{
    if (GetMapGridBlockAt(x, y) == MAPGRID_UNDEFINED)
        return CONNECTION_INVALID;

    if (x >= (gBackupMapLayout.width - (MAP_OFFSET + 1)))
    {
        if (!sMapConnectionFlags.east)
            return CONNECTION_INVALID;

        return CONNECTION_EAST;
    }
    else if (x < MAP_OFFSET)
    {
        if (!sMapConnectionFlags.west)
            return CONNECTION_INVALID;

        return CONNECTION_WEST;
    }
    else if (y >= (gBackupMapLayout.height - MAP_OFFSET))
    {
        if (!sMapConnectionFlags.south)
            return CONNECTION_INVALID;

        return CONNECTION_SOUTH;
    }
    else if (y < MAP_OFFSET)
    {
        if (!sMapConnectionFlags.north)
            return CONNECTION_INVALID;

        return CONNECTION_NORTH;
    }
    else
    {
        return CONNECTION_NONE;
    }
}

enum Connection GetPostCameraMoveMapBorderId(int x, int y)
{
    return GetMapBorderIdAt(gSaveBlock1Ptr->pos.x + MAP_OFFSET + x, gSaveBlock1Ptr->pos.y + MAP_OFFSET + y);
}

bool32 CanCameraMoveInDirection(enum Direction direction)
{
    int x, y;
    x = gSaveBlock1Ptr->pos.x + MAP_OFFSET + gDirectionToVectors[direction].x;
    y = gSaveBlock1Ptr->pos.y + MAP_OFFSET + gDirectionToVectors[direction].y;

    if (GetMapBorderIdAt(x, y) == CONNECTION_INVALID)
        return FALSE;

    return TRUE;
}

static void SetPositionFromConnection(const struct MapConnection *connection, enum Connection direction, int x, int y)
{
    struct MapHeader const *mapHeader = GetMapHeaderFromConnection(connection);

    switch (direction)
    {
    case CONNECTION_EAST:
        gSaveBlock1Ptr->pos.x = -x;
        gSaveBlock1Ptr->pos.y -= connection->offset;
        break;
    case CONNECTION_WEST:
        gSaveBlock1Ptr->pos.x = mapHeader->mapLayout->width;
        gSaveBlock1Ptr->pos.y -= connection->offset;
        break;
    case CONNECTION_SOUTH:
        gSaveBlock1Ptr->pos.x -= connection->offset;
        gSaveBlock1Ptr->pos.y = -y;
        break;
    case CONNECTION_NORTH:
        gSaveBlock1Ptr->pos.x -= connection->offset;
        gSaveBlock1Ptr->pos.y = mapHeader->mapLayout->height;
        break;
    default:
        errorf("invalid direction: %d", direction);
        break;
    }
}

bool8 CameraMove(int x, int y)
{
    enum Connection direction;
    const struct MapConnection *connection;
    int old_x, old_y;
    gCamera.active = FALSE;
    direction = GetPostCameraMoveMapBorderId(x, y);
    if (direction == CONNECTION_NONE || direction == CONNECTION_INVALID)
    {
        gSaveBlock1Ptr->pos.x += x;
        gSaveBlock1Ptr->pos.y += y;
    }
    else
    {
        SaveMapView();
        ClearMirageTowerPulseBlendEffect();
        old_x = gSaveBlock1Ptr->pos.x;
        old_y = gSaveBlock1Ptr->pos.y;
        connection = GetIncomingConnection(direction, gSaveBlock1Ptr->pos.x, gSaveBlock1Ptr->pos.y);
        assertf(connection)
        {
            return gCamera.active;
        }

        SetPositionFromConnection(connection, direction, x, y);
        LoadMapFromCameraTransition(connection->mapGroup, connection->mapNum);
        gCamera.active = TRUE;
        gCamera.x = old_x - gSaveBlock1Ptr->pos.x;
        gCamera.y = old_y - gSaveBlock1Ptr->pos.y;
        gSaveBlock1Ptr->pos.x += x;
        gSaveBlock1Ptr->pos.y += y;
#ifdef PLATFORM_3DS
        {
            uint64_t t = CtrPlatform_Ticks();

            MoveMapViewToBackup(direction);
            CtrMarkCrossingEnd("border into", connection->mapGroup, connection->mapNum,
                               CtrPlatform_TickMs(CtrPlatform_Ticks() - t), "view");
        }
#else
        MoveMapViewToBackup(direction);
#endif
    }

    return gCamera.active;
}

static const struct MapConnection *GetIncomingConnection(enum Connection direction, int x, int y)
{
    int count;
    int i;
    const struct MapConnection *connection;
    const struct MapConnections *connections = gMapHeader.connections;

#ifdef UBFIX // UB: Multiple possible null dereferences
    if (connections == NULL || connections->connections == NULL)
        return NULL;
#endif
    count = connections->count;
    connection = connections->connections;
    for (i = 0; i < count; i++, connection++)
    {
        if (connection->direction == direction && IsPosInIncomingConnectingMap(direction, x, y, connection) == TRUE)
            return connection;
    }
    return NULL;
}

static bool8 IsPosInIncomingConnectingMap(enum Connection direction, int x, int y, const struct MapConnection *connection)
{
    struct MapHeader const *mapHeader;
    mapHeader = GetMapHeaderFromConnection(connection);
    switch (direction)
    {
    case CONNECTION_SOUTH:
    case CONNECTION_NORTH:
        return IsCoordInIncomingConnectingMap(x, gMapHeader.mapLayout->width, mapHeader->mapLayout->width, connection->offset);
    case CONNECTION_WEST:
    case CONNECTION_EAST:
        return IsCoordInIncomingConnectingMap(y, gMapHeader.mapLayout->height, mapHeader->mapLayout->height, connection->offset);
    default:
        return FALSE;
    }
}

static bool8 IsCoordInIncomingConnectingMap(int coord, int srcMax, int destMax, int offset)
{
    int offset2;
    offset2 = offset;

    if (offset2 < 0)
        offset2 = 0;

    if (destMax + offset < srcMax)
        srcMax = destMax + offset;

    if (offset2 <= coord && coord <= srcMax)
        return TRUE;

    return FALSE;
}

static int IsCoordInConnectingMap(int coord, int max)
{
    if (coord >= 0 && coord < max)
        return TRUE;

    return FALSE;
}

static int IsPosInConnectingMap(const struct MapConnection *connection, int x, int y)
{
    struct MapHeader const *mapHeader;
    mapHeader = GetMapHeaderFromConnection(connection);
    switch (connection->direction)
    {
    case CONNECTION_SOUTH:
    case CONNECTION_NORTH:
        return IsCoordInConnectingMap(x - connection->offset, mapHeader->mapLayout->width);
    case CONNECTION_WEST:
    case CONNECTION_EAST:
        return IsCoordInConnectingMap(y - connection->offset, mapHeader->mapLayout->height);
    }
    return FALSE;
}

const struct MapConnection *GetMapConnectionAtPos(s16 x, s16 y)
{
    int count;
    const struct MapConnection *connection;
    int i;
    enum Connection direction;
    if (!gMapHeader.connections)
    {
        return NULL;
    }
    else
    {
        count = gMapHeader.connections->count;
        connection = gMapHeader.connections->connections;
        for (i = 0; i < count; i++, connection++)
        {
            direction = connection->direction;
            if ((direction == CONNECTION_DIVE || direction == CONNECTION_EMERGE)
             || (direction == CONNECTION_NORTH && y > MAP_OFFSET - 1)
             || (direction == CONNECTION_SOUTH && y < gMapHeader.mapLayout->height + MAP_OFFSET)
             || (direction == CONNECTION_WEST && x > MAP_OFFSET - 1)
             || (direction == CONNECTION_EAST && x < gMapHeader.mapLayout->width + MAP_OFFSET))
            {
                continue;
            }
            if (IsPosInConnectingMap(connection, x - MAP_OFFSET, y - MAP_OFFSET) == TRUE)
            {
                return connection;
            }
        }
    }
    return NULL;
}

void SetCameraFocusCoords(u16 x, u16 y)
{
    gSaveBlock1Ptr->pos.x = x - MAP_OFFSET;
    gSaveBlock1Ptr->pos.y = y - MAP_OFFSET;
}

void GetCameraFocusCoords(u16 *x, u16 *y)
{
    *x = gSaveBlock1Ptr->pos.x + MAP_OFFSET;
    *y = gSaveBlock1Ptr->pos.y + MAP_OFFSET;
}

static void UNUSED SetCameraCoords(u16 x, u16 y)
{
    gSaveBlock1Ptr->pos.x = x;
    gSaveBlock1Ptr->pos.y = y;
}

void GetCameraCoords(u16 *x, u16 *y)
{
    *x = gSaveBlock1Ptr->pos.x;
    *y = gSaveBlock1Ptr->pos.y;
}

void MapGridSetMetatileImpassabilityAt(int x, int y, bool32 impassable)
{
    if (AreCoordsWithinMapGridBounds(x, y))
    {
        if (impassable)
            gBackupMapLayout.map[x + gBackupMapLayout.width * y] |= MAPGRID_COLLISION_MASK;
        else
            gBackupMapLayout.map[x + gBackupMapLayout.width * y] &= ~MAPGRID_COLLISION_MASK;
    }
}

static bool8 SkipCopyingMetatileFromSavedMap(u16 *mapBlock, u16 mapWidth, u8 yMode)
{
    if (yMode == 0xFF)
        return FALSE;

    if (yMode == 0)
        mapBlock -= mapWidth;
    else
        mapBlock += mapWidth;

    if (IsLargeBreakableDecoration(UNPACK_METATILE(*mapBlock), yMode) == TRUE)
        return TRUE;
    return FALSE;
}

static void CopyTilesetToVram(struct Tileset const *tileset, u16 numTiles, u16 offset)
{
    if (tileset)
    {
        if (!tileset->isCompressed)
            LoadBgTiles(2, tileset->tiles, numTiles * 32, offset);
        else
            DecompressAndCopyTileDataToVram(2, tileset->tiles, numTiles * 32, offset, 0);
    }
}

static void CopyTilesetToVramUsingHeap(struct Tileset const *tileset, u16 numTiles, u16 offset)
{
    if (tileset)
    {
#ifdef PORT_BRIDGE
        const void *tiles = tileset->tiles;

        if (!tileset->isCompressed)
            tiles = Port_ResolveAssetPointer(tiles);

        if (!tileset->isCompressed)
            LoadBgTiles(2, tiles, numTiles * 32, offset);
        else
            DecompressAndLoadBgGfxUsingHeap(2, tiles, numTiles * 32, offset, 0);
#else
        if (!tileset->isCompressed)
            LoadBgTiles(2, tileset->tiles, numTiles * 32, offset);
        else
            DecompressAndLoadBgGfxUsingHeap(2, tileset->tiles, numTiles * 32, offset, 0);
#endif
    }
}

// Below two are dummied functions from FRLG, used to tint the overworld palettes for the Quest Log
static void ApplyGlobalTintToPaletteEntries(u16 offset, u16 size)
{

}

static void UNUSED ApplyGlobalTintToPaletteSlot(u8 slot, u8 count)
{

}

// Dynamic weather's lying snow on the field's colours (dynamic_weather.c).
static void SnowTilesetPalette(u16 destOffset, u16 size, bool8 skipFaded)
{
    if (DynamicWeather_SnowLevel() == 0)
        return;
    DynamicWeather_SnowColours(&gPlttBufferUnfaded[destOffset], size / 2);
    if (!skipFaded)
        CpuCopy16(&gPlttBufferUnfaded[destOffset], &gPlttBufferFaded[destOffset], size);
}

static void LoadTilesetPalette(struct Tileset const *tileset, u16 destOffset, u16 size, bool8 skipFaded, u32 numPalsInPrimary)
{
    if (tileset)
    {
#ifdef PORT_BRIDGE
        u16 paletteData[NUM_PALS_TOTAL][16];
        const u16 (*palettes)[16] = tileset->palettes;
        static u8 sLoggedPalettes;
        u8 logMask = tileset->isSecondary ? 2 : 1;

        if (tileset->isSecondary <= TRUE && Port_GetAssetSizeExact(palettes) != 0)
        {
            // The secondary's colours start after the primary's - as many as
            // this layout's primary holds (an Emerald one, 6, in Heart &
            // Soul's 7): from NUM_PALS_IN_PRIMARY an Emerald secondary ran
            // 32 bytes past paletteData, over the saved registers above it
            // (the Battle Tent's lobby, a crash returning to the field).
            u32 sourceOffset = tileset->isSecondary ? numPalsInPrimary * PLTT_SIZE_4BPP : 0;

            if (sourceOffset + size > sizeof(paletteData))
                size = sizeof(paletteData) > sourceOffset ? sizeof(paletteData) - sourceOffset : 0;
            if (size == 0 || !Port_LoadAssetRangeToBuffer(palettes, sourceOffset,
                                                          (u8 *)paletteData + sourceOffset, size))
                return;
            palettes = paletteData;
        }

        if (!(sLoggedPalettes & logMask))
        {
            u8 nonzero = 0;

            for (u32 i = 0; i < size; i++)
                nonzero |= ((const u8 *)palettes)[i];
            Port_SetGfxPaletteDebug(tileset->isSecondary, nonzero,
                                   palettes != tileset->palettes);
            PORT_LOG("Palette %c src=%08lX dst=%08lX nz=%02X\n",
                    tileset->isSecondary ? 'S' : 'P',
                    (unsigned long)tileset->palettes,
                    (unsigned long)palettes, nonzero);
            sLoggedPalettes |= logMask;
        }
#else
        const u16 (*palettes)[16] = tileset->palettes;
#endif

        if (tileset->isSecondary == FALSE)
        {
            if (skipFaded)
                CpuFastCopy(palettes, &gPlttBufferUnfaded[destOffset], size); // always word-aligned
            else
                LoadPaletteFast(palettes, destOffset, size);
            SnowTilesetPalette(destOffset, size, skipFaded);
            gPlttBufferFaded[destOffset] = gPlttBufferUnfaded[destOffset] = RGB_BLACK;
            ApplyGlobalTintToPaletteEntries(destOffset + 1, (size - 2) >> 1);
        }
        else if (tileset->isSecondary == TRUE)
        {
            // All 'gTilesetPalettes_' arrays should have ALIGNED(4) in them,
            // but we use SmartCopy here just in case they don't
            if (skipFaded)
                CpuCopy16(palettes[numPalsInPrimary], &gPlttBufferUnfaded[destOffset], size);
            else
                LoadPaletteFast(palettes[numPalsInPrimary], destOffset, size);
            SnowTilesetPalette(destOffset, size, skipFaded);
        }
        else
        {
            LoadPalette((const u16 *)palettes, destOffset, size);
            ApplyGlobalTintToPaletteEntries(destOffset, size >> 1);
        }
    }
}

void CopyPrimaryTilesetToVram(struct MapLayout const *mapLayout)
{
    CopyTilesetToVram(mapLayout->primaryTileset, GetNumTilesInPrimary(mapLayout), 0);
}

void CopySecondaryTilesetToVram(struct MapLayout const *mapLayout)
{
    CopyTilesetToVram(mapLayout->secondaryTileset, NUM_TILES_TOTAL - GetNumTilesInPrimary(mapLayout), GetNumTilesInPrimary(mapLayout));
}

void CopySecondaryTilesetToVramUsingHeap(struct MapLayout const *mapLayout)
{
    CopyTilesetToVramUsingHeap(mapLayout->secondaryTileset, NUM_TILES_TOTAL - GetNumTilesInPrimary(mapLayout), GetNumTilesInPrimary(mapLayout));
}

static void LoadPrimaryTilesetPalette(struct MapLayout const *mapLayout)
{
    LoadTilesetPalette(mapLayout->primaryTileset, 0, GetNumPalsInPrimary(mapLayout) * PLTT_SIZE_4BPP, FALSE, GetNumPalsInPrimary(mapLayout));
}

void LoadSecondaryTilesetPalette(struct MapLayout const *mapLayout, bool8 skipFaded)
{
    LoadTilesetPalette(mapLayout->secondaryTileset, GetNumPalsInPrimary(mapLayout) * 16, (NUM_PALS_TOTAL - GetNumPalsInPrimary(mapLayout)) * PLTT_SIZE_4BPP, skipFaded, GetNumPalsInPrimary(mapLayout));
}

void CopyMapTilesetsToVram(struct MapLayout const *mapLayout)
{
    if (mapLayout)
    {
#ifdef PORT_BRIDGE
        // Returning from a UI or battle must use the same buffer ownership as
        // the initial map load. Publish both tilesets before drawing the map.
        CopyPrimaryTilesetToVram(mapLayout);
        // Release the primary temporary before allocating the secondary one.
        while (FreeTempTileDataBuffersIfPossible())
            ;
        CopySecondaryTilesetToVram(mapLayout);
        while (FreeTempTileDataBuffersIfPossible())
            ;
#else
        CopyTilesetToVramUsingHeap(mapLayout->primaryTileset, GetNumTilesInPrimary(mapLayout), 0);
        CopyTilesetToVramUsingHeap(mapLayout->secondaryTileset, NUM_TILES_TOTAL - GetNumTilesInPrimary(mapLayout), GetNumTilesInPrimary(mapLayout));
#endif
    }
}

void LoadMapTilesetPalettes(struct MapLayout const *mapLayout)
{
    if (mapLayout)
    {
        LoadPrimaryTilesetPalette(mapLayout);
        LoadSecondaryTilesetPalette(mapLayout, FALSE);
    }
}

#ifdef PORT_BRIDGE
// A new level of lying snow on the map stood on (dynamic_weather.c): its
// colours loaded again (the screen's follow from the weather's and the
// hour's), and the neighbouring maps drawn beside it reloaded to match.
void CtrFieldmap_ReloadSnowPalettes(void)
{
    const struct MapLayout *layout = gMapHeader.mapLayout;
    u32 i, pals;

    if (layout == NULL)
        return;
    pals = GetNumPalsInPrimary(layout);
    LoadTilesetPalette(layout->primaryTileset, 0, pals * PLTT_SIZE_4BPP, TRUE, pals);
    LoadTilesetPalette(layout->secondaryTileset, pals * 16, (NUM_PALS_TOTAL - pals) * PLTT_SIZE_4BPP, TRUE, pals);
    sCtrNeighbourBaseLayout = NULL;
    for (i = 0; i < CTR_NB_BANKS; i++)
        sCtrNeighbourBanks[i].loaded = FALSE;
    DrawWholeMapView();
}
#endif

#ifdef PORT_BRIDGE
#define CAMERA_MAPS_MAX 16

struct CameraMap
{
    const struct MapHeader *header;
    u16 id;          // mapGroup << 8 | mapNum: the stable tie-break
    s16 x, y;        // origin, in metatiles of the current map
    s16 phaseX, phaseY; // origin its 2x2 border is phased on
    bool8 drawn;     // its ground is drawn here
    bool8 border;    // its border is drawable with the current tilesets
};

static struct CameraMap sCameraMaps[CAMERA_MAPS_MAX];
static u8 sCameraMapCount;
static const struct MapLayout *sCameraMapsLayout;
static const struct MapConnections *sCameraMapsConnections;
static u16 sCameraMapsId;

static bool8 CameraTilesetsMatch(const struct MapLayout *layout)
{
    return layout->primaryTileset == gMapHeader.mapLayout->primaryTileset
        && layout->secondaryTileset == gMapHeader.mapLayout->secondaryTileset;
}

static bool8 CameraBorderDrawable(const struct MapLayout *layout)
{
    const u16 *border;
    int i;

    if (layout->border == NULL || layout->primaryTileset != gMapHeader.mapLayout->primaryTileset)
        return FALSE;
    if (layout->secondaryTileset == gMapHeader.mapLayout->secondaryTileset)
        return TRUE;
    border = Port_ResolveAssetPointer(layout->border);
    if (border == NULL)
        return FALSE;
    for (i = 0; i < layout->borderWidth * layout->borderHeight; i++)
        if (UNPACK_METATILE(border[i]) >= GetNumMetatilesInPrimary(gMapHeader.mapLayout))
            return FALSE;
    return TRUE;
}

static void PlaceCameraMap(const struct MapHeader *header, u16 id, int x, int y, bool8 near)
{
    struct CameraMap *map = &sCameraMaps[sCameraMapCount++];

    map->header = header;
    map->id = id;
    map->x = map->phaseX = x;
    map->y = map->phaseY = y;
    map->drawn = near || CameraTilesetsMatch(header->mapLayout);
    map->border = CameraBorderDrawable(header->mapLayout);
}

// The maps across the side connections of sCameraMaps[from]. The current map's
// own are taken as they are; one further away (far) only where it is not a
// map already placed and covers none of their ground, as in voxel_world.c.
static void AddCameraConnections(int from, bool8 far)
{
    const struct MapHeader *header = sCameraMaps[from].header;
    const struct MapConnection *connection;
    int i, k;

    if (header->connections == NULL)
        return;
    connection = header->connections->connections;
    for (i = 0; i < header->connections->count; i++, connection++)
    {
        const struct CameraMap *source = &sCameraMaps[from];
        const struct MapHeader *neighbour;
        const struct MapLayout *layout;
        u16 id = (connection->mapGroup << 8) | connection->mapNum;
        int x, y;
        bool8 clash = FALSE;

        if (sCameraMapCount >= CAMERA_MAPS_MAX)
            return;
        neighbour = GetMapHeaderFromConnection(connection);
        if (neighbour == NULL || neighbour->mapLayout == NULL)
            continue;
        layout = neighbour->mapLayout;
        switch (connection->direction)
        {
        case CONNECTION_NORTH:
            x = source->x + connection->offset;
            y = source->y - layout->height;
            break;
        case CONNECTION_SOUTH:
            x = source->x + connection->offset;
            y = source->y + header->mapLayout->height;
            break;
        case CONNECTION_WEST:
            x = source->x - layout->width;
            y = source->y + connection->offset;
            break;
        case CONNECTION_EAST:
            x = source->x + header->mapLayout->width;
            y = source->y + connection->offset;
            break;
        default:
            continue;
        }
        for (k = 0; far && k < sCameraMapCount && !clash; k++)
        {
            const struct CameraMap *placed = &sCameraMaps[k];
            const struct MapLayout *other = placed->header->mapLayout;

            clash = placed->id == id
                 || (x < placed->x + other->width && x + layout->width > placed->x
                  && y < placed->y + other->height && y + layout->height > placed->y);
        }
        if (!clash)
            PlaceCameraMap(neighbour, id, x, y, !far);
    }
}

static void UpdateCameraMaps(void)
{
    u16 id = (gSaveBlock1Ptr->location.mapGroup << 8) | gSaveBlock1Ptr->location.mapNum;
    int near, i;

    if (sCameraMapCount != 0 && sCameraMapsLayout == gMapHeader.mapLayout
     && sCameraMapsConnections == gMapHeader.connections && sCameraMapsId == id)
        return;
    sCameraMapsLayout = gMapHeader.mapLayout;
    sCameraMapsConnections = gMapHeader.connections;
    sCameraMapsId = id;
    sCameraMapCount = 0;
    PlaceCameraMap(&gMapHeader, id, 0, 0, TRUE);
    AddCameraConnections(0, FALSE);
    near = sCameraMapCount;
    for (i = 1; i < near; i++)
        AddCameraConnections(i, TRUE);

    // Most of Hoenn shares one border block, and a map phases it on its own
    // origin: two neighbours an odd number of tiles apart would show the
    // pattern break where one's border gives way to the other's. Maps with
    // the same block take the phase of the lowest id among them instead.
    for (i = 0; i < sCameraMapCount; i++)
    {
        const u16 *border = Port_ResolveAssetPointer(sCameraMaps[i].header->mapLayout->border);
        u16 anchor = sCameraMaps[i].id;
        int k;

        if (border == NULL)
            continue;
        for (k = 0; k < sCameraMapCount; k++)
        {
            const u16 *other = Port_ResolveAssetPointer(sCameraMaps[k].header->mapLayout->border);

            if (sCameraMaps[k].id < anchor && other != NULL
             && sCameraMaps[k].header->mapLayout->borderWidth == sCameraMaps[i].header->mapLayout->borderWidth
             && sCameraMaps[k].header->mapLayout->borderHeight == sCameraMaps[i].header->mapLayout->borderHeight
             && memcmp(border, other, sCameraMaps[i].header->mapLayout->borderWidth * sCameraMaps[i].header->mapLayout->borderHeight * sizeof(u16)) == 0)
            {
                anchor = sCameraMaps[k].id;
                sCameraMaps[i].phaseX = sCameraMaps[k].x;
                sCameraMaps[i].phaseY = sCameraMaps[k].y;
            }
        }
    }
}

// The border at x, y (metatiles of the current map): that of the nearest map
// whose border can be drawn, as the layout's unresolved pointer, and which of
// its 2x2 blocks. Distance is to the map's rectangle; a tie goes to the lower
// map id, never to the current map, so the answer is the same from either side
// of a crossing. The 2x2 is phased on that map's own origin, as
// GetBorderBlockAt phases it when that map is the current one (or on the map
// that shares its block, above).
const u16 *MapGridGetCameraBorderAt(int x, int y, u8 *index)
{
    const struct CameraMap *best = NULL;
    u32 bestDistance = 0;
    int i;

    UpdateCameraMaps();
    for (i = 0; i < sCameraMapCount; i++)
    {
        const struct CameraMap *map = &sCameraMaps[i];
        const struct MapLayout *layout = map->header->mapLayout;
        int dx = 0, dy = 0;
        u32 distance;

        if (!map->border)
            continue;
        if (x < map->x)
            dx = map->x - x;
        else if (x >= map->x + layout->width)
            dx = x - (map->x + layout->width - 1);
        if (y < map->y)
            dy = map->y - y;
        else if (y >= map->y + layout->height)
            dy = y - (map->y + layout->height - 1);
        distance = dx * dx + dy * dy;
        if (best == NULL || distance < bestDistance
         || (distance == bestDistance && map->id < best->id))
        {
            best = map;
            bestDistance = distance;
        }
    }
    if (best == NULL)
        best = &sCameraMaps[0];
    x -= best->phaseX;
    y -= best->phaseY;
    {
        unsigned w = best->header->mapLayout->borderWidth;
        unsigned h = best->header->mapLayout->borderHeight;
        if (w == 0 || h == 0)
            return NULL;
        *index = ((x % (int)w + w) % w) + ((y % (int)h + h) % h) * w;
    }
    return best->header->mapLayout->border;
}

#endif
