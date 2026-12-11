#include "global.h"
#ifdef PORT_BRIDGE
#include "3ds_video.h"
#endif
#include "berry.h"
#include "bike.h"
#include "field_camera.h"
#include "field_player_avatar.h"
#include "fieldmap.h"
#include "event_object_movement.h"
#include "gpu_regs.h"
#include "menu.h"
#include "overworld.h"
#include "rotating_gate.h"
#include "sprite.h"
#include "text.h"

#ifdef PORT_BRIDGE
#include "port_log.h"
#include "port_platform.h"
#endif
#if defined(CTR_WIDE)
#include "constants/maps.h"
#include "3ds_field_view.h"
#endif

//EWRAM_DATA bool8 gUnusedBikeCameraAheadPanback = FALSE;   //  Old EWRAM variable that was never set to anything other than false

struct FieldCameraOffset
{
#ifdef PORT_BRIDGE
    u16 xPixelOffset;
#else
    u8 xPixelOffset;
#endif
    u8 yPixelOffset;
    u8 xTileOffset;
    u8 yTileOffset;
    bool8 copyBGToVRAM;
};

#if !defined(CTR_WIDE)
static void RedrawMapSliceNorth(struct FieldCameraOffset *, const struct MapLayout *);
static void RedrawMapSliceSouth(struct FieldCameraOffset *, const struct MapLayout *);
static void RedrawMapSliceEast(struct FieldCameraOffset *, const struct MapLayout *);
static void RedrawMapSliceWest(struct FieldCameraOffset *, const struct MapLayout *);
#endif
static s32 MapPosToBgTilemapOffset(struct FieldCameraOffset *, s32, s32);
static void DrawWholeMapViewInternal(int, int, const struct MapLayout *);
static void DrawMetatileAt(const struct MapLayout *, u16, int, int);
static void DrawMetatileAtTilemapPos(const struct MapLayout *, int, int, int, int);
static void DrawMetatile(s32, const u16 *, u16);
static void CameraPanningCB_PanAhead(void);

#if defined(CTR_WIDE)
// The view is shifted left by FIELD_VIEW_OFFSET_X to centre the player, so the
// columns run from -(offset) to the right edge of the viewport, plus two
// columns at each end: one for the half-metatile and one so the column a step
// brings in is drawn before it can be seen, instead of flush with the edge,
// which showed as a black line down the right side while walking. 58 columns
// still fit in the 64-column ring buffer.
#define FIELD_CAMERA_VIEW_LEFT (-4 - FIELD_VIEW_OFFSET_X / 8)
#define FIELD_CAMERA_VIEW_RIGHT (4 + (DISPLAY_WIDTH - FIELD_VIEW_OFFSET_X) / 8)
#define FIELD_CAMERA_TILEMAP_WIDTH 64
#else
#define FIELD_CAMERA_REDRAW_EDGE_X 14
#define FIELD_CAMERA_REDRAW_EDGE_Y 14
#define FIELD_CAMERA_TILEMAP_WIDTH 32
#define FIELD_CAMERA_VIEW_LEFT 0
#define FIELD_CAMERA_VIEW_RIGHT 32
#endif

static struct FieldCameraOffset sFieldCameraOffset;
static s16 sHorizontalCameraPan;
#if defined(CTR_WIDE)
// The edge of the map (3ds_field_view.h). Where no other map joins the
// current one, the view stops at its edge: the camera goes on following the
// player, as the game expects of it, and the picture - backgrounds and
// sprites alike - is held back by this many pixels, east and south.
static s16 sEdgeShiftX, sEdgeShiftY;
// The same in whole metatiles, which the people the view reaches follow
// (fieldmap.h, OBJECT_EVENT_VIEW_*).
static s8 sEdgeShiftTilesX, sEdgeShiftTilesY;
// The metatiles the tilemap holds: columns FIELD_CAMERA_VIEW_LEFT / 2 to
// FIELD_CAMERA_VIEW_RIGHT / 2 and 16 rows from this one. They follow the
// picture rather than the camera, which the shift parts it from.
static s16 sMapWindowX, sMapWindowY;
static void UpdateEdgeShift(bool32 snap, int speedX, int speedY);
static void GetMapWindow(s16 *x, s16 *y);
#endif
static s16 sVerticalCameraPan;
static bool8 sBikeCameraPanFlag;
static void (*sFieldCameraPanningCallback)(void);

COMMON_DATA struct CameraObject gFieldCamera = {0};
COMMON_DATA u16 gTotalCameraPixelOffsetY = 0;
COMMON_DATA u16 gTotalCameraPixelOffsetX = 0;

static void ResetCameraOffset(struct FieldCameraOffset *cameraOffset)
{
    cameraOffset->xTileOffset = 0;
    cameraOffset->yTileOffset = 0;
    cameraOffset->xPixelOffset = 0;
    cameraOffset->yPixelOffset = 0;
    cameraOffset->copyBGToVRAM = TRUE;
}

static void AddCameraTileOffset(struct FieldCameraOffset *cameraOffset, u32 xOffset, u32 yOffset)
{
    cameraOffset->xTileOffset += xOffset;
    cameraOffset->xTileOffset %= FIELD_CAMERA_TILEMAP_WIDTH;
    cameraOffset->yTileOffset += yOffset;
    cameraOffset->yTileOffset %= 32;
}

static void AddCameraPixelOffset(struct FieldCameraOffset *cameraOffset, u32 xOffset, u32 yOffset)
{
#ifdef PORT_BRIDGE
    cameraOffset->xPixelOffset = (cameraOffset->xPixelOffset + xOffset) & 0x1FF;
#else
    cameraOffset->xPixelOffset += xOffset;
#endif
    cameraOffset->yPixelOffset += yOffset;
}

void ResetFieldCamera(void)
{
    ResetCameraOffset(&sFieldCameraOffset);
#if defined(CTR_WIDE)
    // A new map, behind a fade: the picture is where it belongs at once.
    UpdateEdgeShift(TRUE, 0, 0);
#endif
}

void FieldUpdateBgTilemapScroll(void)
{
    u32 r4, r5;
    // Scrolling less shows the map further right and down, which is how the
    // field view is centred on a viewport wider than a GBA screen.
    r5 = sFieldCameraOffset.xPixelOffset + sHorizontalCameraPan - FIELD_VIEW_OFFSET_X;
    r4 = sVerticalCameraPan + sFieldCameraOffset.yPixelOffset + 8 - FIELD_VIEW_OFFSET_Y;
#if defined(CTR_WIDE)
    r5 += sEdgeShiftX;
    r4 += sEdgeShiftY;
#endif

    SetGpuReg(REG_OFFSET_BG1HOFS, r5);
    SetGpuReg(REG_OFFSET_BG1VOFS, r4);
    SetGpuReg(REG_OFFSET_BG2HOFS, r5);
    SetGpuReg(REG_OFFSET_BG2VOFS, r4);
    SetGpuReg(REG_OFFSET_BG3HOFS, r5);
    SetGpuReg(REG_OFFSET_BG3VOFS, r4);
}

void GetCameraOffsetWithPan(s16 *x, s16 *y)
{
    // The battle transition reproduces the field scroll, so it follows the
    // same centring as FieldUpdateBgTilemapScroll.
    *x = sFieldCameraOffset.xPixelOffset + sHorizontalCameraPan - FIELD_VIEW_OFFSET_X;
    *y = sFieldCameraOffset.yPixelOffset + sVerticalCameraPan + 8 - FIELD_VIEW_OFFSET_Y;
#if defined(CTR_WIDE)
    *x += sEdgeShiftX;
    *y += sEdgeShiftY;
#endif
}

void DrawWholeMapView(void)
{
#if defined(CTR_WIDE)
    GetMapWindow(&sMapWindowX, &sMapWindowY);
    DrawWholeMapViewInternal(sMapWindowX, sMapWindowY, gMapHeader.mapLayout);
#else
    DrawWholeMapViewInternal(gSaveBlock1Ptr->pos.x, gSaveBlock1Ptr->pos.y, gMapHeader.mapLayout);
#endif
    sFieldCameraOffset.copyBGToVRAM = TRUE;
}

static void DrawWholeMapViewInternal(int x, int y, const struct MapLayout *mapLayout)
{
    int i;
    int j;
#if defined(CTR_WIDE)
    // The window's place in the ring: the camera's metatile is at the
    // offsets, and the window is (x, y) from it.
    int tileX = sFieldCameraOffset.xTileOffset + (x - gSaveBlock1Ptr->pos.x) * 2;
    int tileY = sFieldCameraOffset.yTileOffset + (y - gSaveBlock1Ptr->pos.y) * 2;
#else
    int tileX = sFieldCameraOffset.xTileOffset;
    int tileY = sFieldCameraOffset.yTileOffset;
#endif

#ifdef PORT_BRIDGE
    // Every cell is drawn again, each marking the bank it is drawn from.
    CtrVideo_ClearNeighbourCells();
#endif

    for (i = 0; i < 32; i += 2)
    {
        for (j = FIELD_CAMERA_VIEW_LEFT; j < FIELD_CAMERA_VIEW_RIGHT; j += 2)
            DrawMetatileAtTilemapPos(mapLayout,
                                     tileX + j,
                                     tileY + i,
                                     x + j / 2,
                                     y + i / 2);
    }
}

#if defined(CTR_WIDE)
/*
 * The tilemap is a ring the picture moves over: 64 columns, 32 rows, the
 * camera's metatile at the offsets. It holds the metatiles of a window around
 * the picture, and as the picture moves, the window follows it a metatile at a
 * time, the one coming in drawn into the slot of the one going out.
 *
 * The rows decide when. The 16 rows of the ring are 256px and the picture 240,
 * so a row coming in shares its slot with one that is still on screen at the
 * opposite edge until the picture is aligned to the rows: that is where the
 * window moves. A camera at rest has the picture half a metatile into a row
 * (8px), so a step moves it at the half step. The columns have room to spare
 * (29 of 32): the window is the nearest to the picture, two metatiles past
 * each side of it.
 */

// The picture's place, in pixels from the camera's metatile (pos): the scroll
// runs ahead of the metatile offsets by the part of the step taken.
static int CameraStepX(void)
{
    int step = (sFieldCameraOffset.xPixelOffset - sFieldCameraOffset.xTileOffset * 8) & 0x1FF;

    return step >= 0x100 ? step - 0x200 : step;
}

static int CameraStepY(void)
{
    int step = (sFieldCameraOffset.yPixelOffset - sFieldCameraOffset.yTileOffset * 8) & 0xFF;

    return step >= 0x80 ? step - 0x100 : step;
}

static int FloorDiv16(int value)
{
    return value >= 0 ? value / 16 : -((15 - value) / 16);
}

static void GetMapWindow(s16 *x, s16 *y)
{
    // The picture's left edge, from the window's when it is the camera's,
    // and its top edge from the first row (FieldUpdateBgTilemapScroll).
    int left = CameraStepX() + sHorizontalCameraPan + sEdgeShiftX;
    int top = CameraStepY() + sVerticalCameraPan + 8 - FIELD_VIEW_OFFSET_Y + sEdgeShiftY;

    *x = gSaveBlock1Ptr->pos.x + FloorDiv16(left + 8);
    *y = gSaveBlock1Ptr->pos.y + FloorDiv16(top);
}

static void DrawMapWindowColumn(int x)
{
    int tileX = sFieldCameraOffset.xTileOffset + (x - gSaveBlock1Ptr->pos.x) * 2;
    int tileY = sFieldCameraOffset.yTileOffset + (sMapWindowY - gSaveBlock1Ptr->pos.y) * 2;
    int i;

    for (i = 0; i < 32; i += 2)
        DrawMetatileAtTilemapPos(gMapHeader.mapLayout, tileX, tileY + i, x, sMapWindowY + i / 2);
}

static void DrawMapWindowRow(int y)
{
    int tileX = sFieldCameraOffset.xTileOffset + (sMapWindowX - gSaveBlock1Ptr->pos.x) * 2;
    int tileY = sFieldCameraOffset.yTileOffset + (y - gSaveBlock1Ptr->pos.y) * 2;
    int j;

    for (j = FIELD_CAMERA_VIEW_LEFT; j < FIELD_CAMERA_VIEW_RIGHT; j += 2)
        DrawMetatileAtTilemapPos(gMapHeader.mapLayout, tileX + j, tileY, sMapWindowX + j / 2, y);
}

// Moves the window to the picture, drawing what comes into it.
static void UpdateMapWindow(void)
{
    s16 x, y;
    s16 oldX = sMapWindowX, oldY = sMapWindowY;

    GetMapWindow(&x, &y);
    if (x == oldX && y == oldY)
        return;
    if (x - oldX > 1 || oldX - x > 1 || y - oldY > 1 || oldY - y > 1)
    {
        DrawWholeMapView();
        return;
    }
    sMapWindowX = x;
    sMapWindowY = y;
    if (x > oldX)
        DrawMapWindowColumn(x + FIELD_CAMERA_VIEW_RIGHT / 2 - 1);
    else if (x < oldX)
        DrawMapWindowColumn(x + FIELD_CAMERA_VIEW_LEFT / 2);
    if (y > oldY)
        DrawMapWindowRow(y + 15);
    else if (y < oldY)
        DrawMapWindowRow(y);
    sFieldCameraOffset.copyBGToVRAM = TRUE;
}

// The maps whose camera stops at some of their edges, and which edges: the
// edges the 3DS's wider view showed filler past that looked wrong
// (3ds_port/scripts/edge_marks.txt). Any map not listed keeps the camera on
// the player at every edge.
#define EDGE_W CTR_FIELD_EDGE_WEST
#define EDGE_E CTR_FIELD_EDGE_EAST
#define EDGE_N CTR_FIELD_EDGE_NORTH
#define EDGE_S CTR_FIELD_EDGE_SOUTH

static const struct
{
    u16 map; // MAP_*
    u8 edges;
} sCameraEdgeMaps[] =
{
#include "data/ctr_camera_edges.h"
};

#undef EDGE_W
#undef EDGE_E
#undef EDGE_N
#undef EDGE_S

// Whether the player stands in front of a map joined to this one on that
// side: along that edge, between the two ends of the map beyond it.
static bool32 FacesConnectedMap(u8 direction)
{
    int i;

    if (gMapHeader.connections == NULL)
        return FALSE;
    for (i = 0; i < gMapHeader.connections->count; i++)
    {
        const struct MapConnection *connection = &gMapHeader.connections->connections[i];
        const struct MapHeader *beyond;
        int at, length;

        if (connection->direction != direction)
            continue;
        beyond = GetMapHeaderFromConnection(connection);
        if (beyond == NULL || beyond->mapLayout == NULL)
            continue;
        // The offset is in the map's own columns or rows; pos is MAP_OFFSET
        // in from them (fieldmap.c).
        if (direction == CONNECTION_NORTH || direction == CONNECTION_SOUTH)
            at = gSaveBlock1Ptr->pos.x - MAP_OFFSET, length = beyond->mapLayout->width;
        else
            at = gSaveBlock1Ptr->pos.y - MAP_OFFSET, length = beyond->mapLayout->height;
        if (at >= connection->offset && at < connection->offset + length)
            return TRUE;
    }
    return FALSE;
}

// The current map's edges where the camera stops (CTR_FIELD_EDGE_*): those
// sCameraEdgeMaps gives it, less any the player stands in front of another
// map joined there (an edge only partly joined stops the camera only past
// the map beyond it). None in the dark, whose circle of light is drawn round
// the middle of the picture.
// The edge stops came with upstream Emerald 3DS v0.5.0's camera; they are
// off: the camera stays on the player at every edge, as it did before.
// Set to 1 to have the maps of sCameraEdgeMaps stop it again.
#define CTR_CAMERA_EDGE_STOPS 0

u32 GetMapClosedEdges(void)
{
    u16 map = (gSaveBlock1Ptr->location.mapGroup << 8) | gSaveBlock1Ptr->location.mapNum;
    u32 closed = 0;
    int i;

    if (!CTR_CAMERA_EDGE_STOPS || gMapHeader.mapLayout == NULL || GetFlashLevel() != 0)
        return 0;
    for (i = 0; i < (int)ARRAY_COUNT(sCameraEdgeMaps); i++)
    {
        if (sCameraEdgeMaps[i].map == map)
        {
            closed = sCameraEdgeMaps[i].edges;
            break;
        }
    }
    if ((closed & CTR_FIELD_EDGE_WEST) && FacesConnectedMap(CONNECTION_WEST))
        closed &= ~CTR_FIELD_EDGE_WEST;
    if ((closed & CTR_FIELD_EDGE_EAST) && FacesConnectedMap(CONNECTION_EAST))
        closed &= ~CTR_FIELD_EDGE_EAST;
    if ((closed & CTR_FIELD_EDGE_NORTH) && FacesConnectedMap(CONNECTION_NORTH))
        closed &= ~CTR_FIELD_EDGE_NORTH;
    if ((closed & CTR_FIELD_EDGE_SOUTH) && FacesConnectedMap(CONNECTION_SOUTH))
        closed &= ~CTR_FIELD_EDGE_SOUTH;
    return closed;
}

void FieldCamera_GetEdgeShiftTiles(int *x, int *y)
{
    *x = sEdgeShiftTilesX;
    *y = sEdgeShiftTilesY;
}

// How fast the picture closes in on where it belongs after that changed under
// it (a map joined by a crossing), in pixels a frame more than the camera
// moves: on a step at an edge, where it stays still, it keeps up.
#define EDGE_SHIFT_EASE 2

static int EdgeTarget(int at, int length, int low, int high, unsigned closed)
{
    return (int)CtrFieldView_Limit((float)at, 0.0f, (float)length, (float)low, (float)high, closed) - at;
}

static int EdgeStep(int shift, int target, int speed)
{
    int most = (speed < 0 ? -speed : speed) + EDGE_SHIFT_EASE;

    if (target > shift + most)
        return shift + most;
    if (target < shift - most)
        return shift - most;
    return target;
}

/*
 * Where the picture belongs: the map's own pixels (its grid starts MAP_OFFSET
 * metatiles in) and the picture's place without the shift, the GBA's view
 * widened round the player.
 */
static void UpdateEdgeShift(bool32 snap, int speedX, int speedY)
{
    int targetX = 0, targetY = 0;
    u32 closed = GetMapClosedEdges();
    s8 tilesX, tilesY;

    if (closed != 0)
    {
        int left = gSaveBlock1Ptr->pos.x * 16 + CameraStepX() - FIELD_VIEW_OFFSET_X;
        int top = gSaveBlock1Ptr->pos.y * 16 + CameraStepY() + 8 + 32 - FIELD_VIEW_OFFSET_Y;

        targetX = EdgeTarget(left, DISPLAY_WIDTH, MAP_OFFSET * 16,
                             (MAP_OFFSET + gMapHeader.mapLayout->width) * 16, closed & 3);
        targetY = EdgeTarget(top, DISPLAY_HEIGHT, MAP_OFFSET * 16,
                             (MAP_OFFSET + gMapHeader.mapLayout->height) * 16, (closed >> 2) & 3);
    }
    if (snap)
    {
        sEdgeShiftX = targetX;
        sEdgeShiftY = targetY;
    }
    else
    {
        sEdgeShiftX = EdgeStep(sEdgeShiftX, targetX, speedX);
        sEdgeShiftY = EdgeStep(sEdgeShiftY, targetY, speedY);
    }
    // The people the view reaches move with it (event_object_movement.c):
    // brought in or let go as a step would, when the shift changes under a
    // camera that took no step.
    tilesX = FloorDiv16(sEdgeShiftX + 8);
    tilesY = FloorDiv16(sEdgeShiftY + 8);
    if (tilesX != sEdgeShiftTilesX || tilesY != sEdgeShiftTilesY)
    {
        sEdgeShiftTilesX = tilesX;
        sEdgeShiftTilesY = tilesY;
        if (!snap)
        {
            TrySpawnObjectEvents(0, 0);
            RemoveObjectEventsOutsideView();
        }
    }
}
#else
static void RedrawMapSlicesForCameraUpdate(struct FieldCameraOffset *cameraOffset, int x, int y)
{
    const struct MapLayout *mapLayout = gMapHeader.mapLayout;

    if (x > 0)
        RedrawMapSliceWest(cameraOffset, mapLayout);
    if (x < 0)
        RedrawMapSliceEast(cameraOffset, mapLayout);
    if (y > 0)
        RedrawMapSliceNorth(cameraOffset, mapLayout);
    if (y < 0)
        RedrawMapSliceSouth(cameraOffset, mapLayout);
    cameraOffset->copyBGToVRAM = TRUE;
}

static void RedrawMapSliceNorth(struct FieldCameraOffset *cameraOffset, const struct MapLayout *mapLayout)
{
    int i;

    for (i = FIELD_CAMERA_VIEW_LEFT; i < FIELD_CAMERA_VIEW_RIGHT; i += 2)
        DrawMetatileAtTilemapPos(mapLayout,
                                 cameraOffset->xTileOffset + i,
                                 cameraOffset->yTileOffset + FIELD_CAMERA_REDRAW_EDGE_Y * 2,
                                 gSaveBlock1Ptr->pos.x + i / 2,
                                 gSaveBlock1Ptr->pos.y + FIELD_CAMERA_REDRAW_EDGE_Y);
}

static void RedrawMapSliceSouth(struct FieldCameraOffset *cameraOffset, const struct MapLayout *mapLayout)
{
    int i;

    for (i = FIELD_CAMERA_VIEW_LEFT; i < FIELD_CAMERA_VIEW_RIGHT; i += 2)
        DrawMetatileAtTilemapPos(mapLayout,
                                 cameraOffset->xTileOffset + i,
                                 cameraOffset->yTileOffset,
                                 gSaveBlock1Ptr->pos.x + i / 2,
                                 gSaveBlock1Ptr->pos.y);
}

static void RedrawMapSliceEast(struct FieldCameraOffset *cameraOffset, const struct MapLayout *mapLayout)
{
    u8 i;
    int r6 = cameraOffset->xTileOffset + FIELD_CAMERA_VIEW_LEFT;

    for (i = 0; i < 32; i += 2)
        DrawMetatileAtTilemapPos(mapLayout,
                                 r6,
                                 cameraOffset->yTileOffset + i,
                                 gSaveBlock1Ptr->pos.x + FIELD_CAMERA_VIEW_LEFT / 2,
                                 gSaveBlock1Ptr->pos.y + i / 2);
}

static void RedrawMapSliceWest(struct FieldCameraOffset *cameraOffset, const struct MapLayout *mapLayout)
{
    u8 i;
    u8 r5 = cameraOffset->xTileOffset + FIELD_CAMERA_REDRAW_EDGE_X * 2;

    for (i = 0; i < 32; i += 2)
        DrawMetatileAtTilemapPos(mapLayout,
                                 r5,
                                 cameraOffset->yTileOffset + i,
                                 gSaveBlock1Ptr->pos.x + FIELD_CAMERA_REDRAW_EDGE_X,
                                 gSaveBlock1Ptr->pos.y + i / 2);
}
#endif

void CurrentMapDrawMetatileAt(int x, int y)
{
    int offset = MapPosToBgTilemapOffset(&sFieldCameraOffset, x, y);

    if (offset >= 0)
    {
        DrawMetatileAt(gMapHeader.mapLayout, offset, x, y);
        sFieldCameraOffset.copyBGToVRAM = TRUE;
    }
}

void DrawDoorMetatileAt(int x, int y, u16 *tiles)
{
    int offset = MapPosToBgTilemapOffset(&sFieldCameraOffset, x, y);

    if (offset >= 0)
    {
        DrawMetatile(METATILE_LAYER_TYPE_COVERED, tiles, offset);
        sFieldCameraOffset.copyBGToVRAM = TRUE;
    }
}

static void DrawMetatileAt(const struct MapLayout *mapLayout, u16 offset, int x, int y)
{
    u16 metatileId = MapGridGetMetatileIdAt(x, y);
    const u16 *metatiles;
#ifdef PORT_BRIDGE
    bool8 isPrimary;
    u8 layerType;
    u16 drawn;
    const u16 *neighbourTiles;
    u32 bank;

    // A neighbouring map whose tilesets aren't the current ones: its own
    // metatile, its cells drawn from its bank of tiles (fieldmap.c).
    if (metatileId < NUM_METATILES_TOTAL
     && (bank = MapGridGetCameraNeighbourMetatile(x, y, metatileId, &neighbourTiles, &layerType)) != 0)
    {
        DrawMetatile(layerType, neighbourTiles, offset);
        CtrVideo_SetNeighbourCell(offset, bank);
        return;
    }
    CtrVideo_SetNeighbourCell(offset, 0);
    // A metatile the current tilesets hold no copy of, put together from
    // their tiles (fieldmap.c, the road drawn past gatehouses).
    if ((neighbourTiles = MapGridGetCameraCustomMetatile(x, y)) != NULL)
    {
        DrawMetatile(METATILE_LAYER_TYPE_NORMAL, neighbourTiles, offset);
        return;
    }
    drawn = MapGridGetCameraDrawMetatileAt(x, y, metatileId);
    // Another room of an indoor layout, which only the widened view reaches:
    // the black around it (fieldmap.c).
    {
        u16 border;

        if (MapGridIsCameraOtherRoom(x, y, &border))
            drawn = border;
    }

    // A neighbouring map's art that the current tilesets don't hold is drawn
    // as their closest look-alike (fieldmap.c), with that metatile's layers.
    if (drawn != metatileId)
    {
        metatileId = drawn;
        layerType = GetAttributeByMetatileIdAndMapLayout(drawn, METATILE_ATTRIBUTE_LAYER_TYPE, mapLayout->layoutVersion);
    }
    else
    {
        layerType = MapGridGetMetatileLayerTypeAt(x, y);
    }
#endif

    if (metatileId > NUM_METATILES_TOTAL)
        metatileId = 0;
#ifdef PORT_BRIDGE
    isPrimary = metatileId < GetNumMetatilesInPrimary(mapLayout);
#endif
    if (metatileId < GetNumMetatilesInPrimary(mapLayout))
    {
        metatiles = mapLayout->primaryTileset->metatiles;
    }
    else
    {
        metatiles = mapLayout->secondaryTileset->metatiles;
        metatileId -= GetNumMetatilesInPrimary(mapLayout);
    }

#ifdef PORT_BRIDGE
    {
        static bool8 sLoggedPrimaryMetatile;
        const u16 *source = metatiles;

        metatiles = Port_ResolveAssetPointer(metatiles);
        if (!sLoggedPrimaryMetatile && isPrimary)
        {
            const u16 *tiles = metatiles + metatileId * NUM_TILES_PER_METATILE;

            Port_SetGfxMetatileDebug(metatileId, metatiles != source,
                                    tiles[0], tiles[1]);
            PORT_LOG("Metatile P id=%03X src=%08lX dst=%08lX %04X/%04X\n",
                    metatileId, (unsigned long)source, (unsigned long)metatiles,
                    tiles[0], tiles[1]);
            sLoggedPrimaryMetatile = TRUE;
        }
    }
#endif

#ifdef PORT_BRIDGE
    DrawMetatile(layerType, metatiles + metatileId * NUM_TILES_PER_METATILE, offset);
#else
    DrawMetatile(MapGridGetMetatileLayerTypeAt(x, y), metatiles + metatileId * NUM_TILES_PER_METATILE, offset);
#endif
}

static void DrawMetatileAtTilemapPos(const struct MapLayout *mapLayout, int tileX, int tileY, int mapX, int mapY)
{
    tileX &= FIELD_CAMERA_TILEMAP_WIDTH - 1;
    tileY &= 31;

#ifdef PORT_BRIDGE
    if (tileX >= 32)
        DrawMetatileAt(mapLayout, BG_SCREEN_SIZE / 2 + tileY * 32 + tileX - 32, mapX, mapY);
    else
#endif
        DrawMetatileAt(mapLayout, tileY * 32 + tileX, mapX, mapY);
}

static void DrawMetatile(s32 metatileLayerType, const u16 *tiles, u16 offset)
{
#ifdef PORTABLE
    // The field's tilemaps are gone (CleanupOverworldWindowsAndTilemaps) but
    // its frame is not over: a link trade warps to the trade room from a task,
    // and the camera's update after it drew the new map into them. The GBA
    // wrote that to address 0 and nothing came of it; here it was a data
    // abort (hardware, 2026-11-17).
    if (gOverworldTilemapBuffer_Bg1 == NULL || gOverworldTilemapBuffer_Bg2 == NULL
     || gOverworldTilemapBuffer_Bg3 == NULL)
        return;
#endif
    switch (metatileLayerType)
    {
    case METATILE_LAYER_TYPE_SPLIT:
        // Draw metatile's bottom layer to the bottom background layer.
        gOverworldTilemapBuffer_Bg3[offset] = tiles[0];
        gOverworldTilemapBuffer_Bg3[offset + 1] = tiles[1];
        gOverworldTilemapBuffer_Bg3[offset + 0x20] = tiles[2];
        gOverworldTilemapBuffer_Bg3[offset + 0x21] = tiles[3];

        // Draw transparent tiles to the middle background layer.
        gOverworldTilemapBuffer_Bg2[offset] = 0;
        gOverworldTilemapBuffer_Bg2[offset + 1] = 0;
        gOverworldTilemapBuffer_Bg2[offset + 0x20] = 0;
        gOverworldTilemapBuffer_Bg2[offset + 0x21] = 0;

        // Draw metatile's top layer to the top background layer.
        gOverworldTilemapBuffer_Bg1[offset] = tiles[4];
        gOverworldTilemapBuffer_Bg1[offset + 1] = tiles[5];
        gOverworldTilemapBuffer_Bg1[offset + 0x20] = tiles[6];
        gOverworldTilemapBuffer_Bg1[offset + 0x21] = tiles[7];
        break;
    case METATILE_LAYER_TYPE_COVERED:
        // Draw metatile's bottom layer to the bottom background layer.
        gOverworldTilemapBuffer_Bg3[offset] = tiles[0];
        gOverworldTilemapBuffer_Bg3[offset + 1] = tiles[1];
        gOverworldTilemapBuffer_Bg3[offset + 0x20] = tiles[2];
        gOverworldTilemapBuffer_Bg3[offset + 0x21] = tiles[3];

        // Draw metatile's top layer to the middle background layer.
        gOverworldTilemapBuffer_Bg2[offset] = tiles[4];
        gOverworldTilemapBuffer_Bg2[offset + 1] = tiles[5];
        gOverworldTilemapBuffer_Bg2[offset + 0x20] = tiles[6];
        gOverworldTilemapBuffer_Bg2[offset + 0x21] = tiles[7];

        // Draw transparent tiles to the top background layer.
        gOverworldTilemapBuffer_Bg1[offset] = 0;
        gOverworldTilemapBuffer_Bg1[offset + 1] = 0;
        gOverworldTilemapBuffer_Bg1[offset + 0x20] = 0;
        gOverworldTilemapBuffer_Bg1[offset + 0x21] = 0;
        break;
    case METATILE_LAYER_TYPE_NORMAL:
        // Draw garbage to the bottom background layer.
        gOverworldTilemapBuffer_Bg3[offset] = 0x3014;
        gOverworldTilemapBuffer_Bg3[offset + 1] = 0x3014;
        gOverworldTilemapBuffer_Bg3[offset + 0x20] = 0x3014;
        gOverworldTilemapBuffer_Bg3[offset + 0x21] = 0x3014;

        // Draw metatile's bottom layer to the middle background layer.
        gOverworldTilemapBuffer_Bg2[offset] = tiles[0];
        gOverworldTilemapBuffer_Bg2[offset + 1] = tiles[1];
        gOverworldTilemapBuffer_Bg2[offset + 0x20] = tiles[2];
        gOverworldTilemapBuffer_Bg2[offset + 0x21] = tiles[3];

        // Draw metatile's top layer to the top background layer, which covers object event sprites.
        gOverworldTilemapBuffer_Bg1[offset] = tiles[4];
        gOverworldTilemapBuffer_Bg1[offset + 1] = tiles[5];
        gOverworldTilemapBuffer_Bg1[offset + 0x20] = tiles[6];
        gOverworldTilemapBuffer_Bg1[offset + 0x21] = tiles[7];
        break;
    }
    ScheduleBgCopyTilemapToVram(1);
    ScheduleBgCopyTilemapToVram(2);
    ScheduleBgCopyTilemapToVram(3);
}

static s32 MapPosToBgTilemapOffset(struct FieldCameraOffset *cameraOffset, s32 x, s32 y)
{
#if defined(CTR_WIDE)
    // In the window, wherever the picture has taken it.
    if ((x - sMapWindowX) * 2 >= FIELD_CAMERA_VIEW_RIGHT || (x - sMapWindowX) * 2 < FIELD_CAMERA_VIEW_LEFT
     || y < sMapWindowY || y >= sMapWindowY + 16)
        return -1;
    x = ((x - gSaveBlock1Ptr->pos.x) * 2 + cameraOffset->xTileOffset) & (FIELD_CAMERA_TILEMAP_WIDTH - 1);
    y = ((y - gSaveBlock1Ptr->pos.y) * 2 + cameraOffset->yTileOffset) & 31;
#else
    x -= gSaveBlock1Ptr->pos.x;
    x *= 2;
    if (x >= FIELD_CAMERA_VIEW_RIGHT || x < FIELD_CAMERA_VIEW_LEFT)
        return -1;
    x = x + cameraOffset->xTileOffset;
    x &= FIELD_CAMERA_TILEMAP_WIDTH - 1;

    y = (y - gSaveBlock1Ptr->pos.y) * 2;
    if (y >= 32 || y < 0)
        return -1;
    y = y + cameraOffset->yTileOffset;
    if (y >= 32)
        y -= 32;
#endif

#ifdef PORT_BRIDGE
    if (x >= 32)
        return BG_SCREEN_SIZE / 2 + y * 32 + x - 32;
#endif
    return y * 32 + x;
}

static void CameraUpdateCallback(struct CameraObject *fieldCamera)
{
    if (fieldCamera->spriteId != 0)
    {
        fieldCamera->movementSpeedX = gSprites[fieldCamera->spriteId].sCamera_MoveX;
        fieldCamera->movementSpeedY = gSprites[fieldCamera->spriteId].sCamera_MoveY;
    }
}

void ResetCameraUpdateInfo(void)
{
    gFieldCamera.movementSpeedX = 0;
    gFieldCamera.movementSpeedY = 0;
    gFieldCamera.x = 0;
    gFieldCamera.y = 0;
    gFieldCamera.spriteId = 0;
    gFieldCamera.callback = NULL;
}

u32 InitCameraUpdateCallback(u8 trackedSpriteId)
{
    if (gFieldCamera.spriteId != 0)
        DestroySprite(&gSprites[gFieldCamera.spriteId]);
    gFieldCamera.spriteId = AddCameraObject(trackedSpriteId);
    gFieldCamera.callback = CameraUpdateCallback;
    return 0;
}

void CameraUpdateNoObjectRefresh(void)
{
    int deltaX;
    int deltaY;
    int curMovementOffsetY;
    int curMovementOffsetX;
    int movementSpeedX;
    int movementSpeedY;

    if (gFieldCamera.callback != NULL)
        gFieldCamera.callback(&gFieldCamera);
    movementSpeedX = gFieldCamera.movementSpeedX;
    movementSpeedY = gFieldCamera.movementSpeedY;
    deltaX = 0;
    deltaY = 0;
    curMovementOffsetX = gFieldCamera.x;
    curMovementOffsetY = gFieldCamera.y;


    if (curMovementOffsetX == 0 && movementSpeedX != 0)
    {
        if (movementSpeedX > 0)
            deltaX = 1;
        else
            deltaX = -1;
    }
    if (curMovementOffsetY == 0 && movementSpeedY != 0)
    {
        if (movementSpeedY > 0)
            deltaY = 1;
        else
            deltaY = -1;
    }
    if (curMovementOffsetX != 0 && curMovementOffsetX == -movementSpeedX)
    {
        if (movementSpeedX > 0)
            deltaX = 1;
        else
            deltaX = -1;
    }
    if (curMovementOffsetY != 0 && curMovementOffsetY == -movementSpeedY)
    {
        if (movementSpeedY > 0)
            deltaX = 1;
        else
            deltaX = -1;
    }

    gFieldCamera.x += movementSpeedX;
    gFieldCamera.x %= 16;
    gFieldCamera.y += movementSpeedY;
    gFieldCamera.y %= 16;

    if (deltaX != 0 || deltaY != 0)
    {
        CameraMove(deltaX, deltaY);
        AddCameraTileOffset(&sFieldCameraOffset, deltaX * 2, deltaY * 2);
#if !defined(CTR_WIDE)
        RedrawMapSlicesForCameraUpdate(&sFieldCameraOffset, deltaX * 2, deltaY * 2);
#endif
    }

    AddCameraPixelOffset(&sFieldCameraOffset, movementSpeedX, movementSpeedY);
#if defined(CTR_WIDE)
    UpdateEdgeShift(FALSE, movementSpeedX, movementSpeedY);
    UpdateMapWindow();
#endif
}

void CameraUpdate(void)
{
    int deltaX;
    int deltaY;
    int curMovementOffsetY;
    int curMovementOffsetX;
    int movementSpeedX;
    int movementSpeedY;

    if (gFieldCamera.callback != NULL)
        gFieldCamera.callback(&gFieldCamera);
    movementSpeedX = gFieldCamera.movementSpeedX;
    movementSpeedY = gFieldCamera.movementSpeedY;
    deltaX = 0;
    deltaY = 0;
    curMovementOffsetX = gFieldCamera.x;
    curMovementOffsetY = gFieldCamera.y;


    if (curMovementOffsetX == 0 && movementSpeedX != 0)
    {
        if (movementSpeedX > 0)
            deltaX = 1;
        else
            deltaX = -1;
    }
    if (curMovementOffsetY == 0 && movementSpeedY != 0)
    {
        if (movementSpeedY > 0)
            deltaY = 1;
        else
            deltaY = -1;
    }
    if (curMovementOffsetX != 0 && curMovementOffsetX == -movementSpeedX)
    {
        if (movementSpeedX > 0)
            deltaX = 1;
        else
            deltaX = -1;
    }
    if (curMovementOffsetY != 0 && curMovementOffsetY == -movementSpeedY)
    {
        if (movementSpeedY > 0)
            deltaY = 1;
        else
            deltaY = -1;
    }

    gFieldCamera.x += movementSpeedX;
    gFieldCamera.x %= 16;
    gFieldCamera.y += movementSpeedY;
    gFieldCamera.y %= 16;

    if (deltaX != 0 || deltaY != 0)
    {
        CameraMove(deltaX, deltaY);
        UpdateObjectEventsForCameraUpdate(deltaX, deltaY);
        RotatingGatePuzzleCameraUpdate(deltaX, deltaY);
        SetBerryTreesSeen();
        AddCameraTileOffset(&sFieldCameraOffset, deltaX * 2, deltaY * 2);
#ifdef PORT_BRIDGE
        // The saved GBA map view is smaller than the port viewport. A map
        // connection can replace borders/tilesets anywhere in that viewport,
        // so its old ring-buffer contents cannot be retained across maps.
        if (gCamera.active)
            DrawWholeMapView();
#endif
        // On the 3DS the window follows the picture instead (UpdateMapWindow).
#if !defined(CTR_WIDE)
#ifdef PORT_BRIDGE
        else
#endif
        RedrawMapSlicesForCameraUpdate(&sFieldCameraOffset, deltaX * 2, deltaY * 2);
#endif
    }

    AddCameraPixelOffset(&sFieldCameraOffset, movementSpeedX, movementSpeedY);
#if defined(CTR_WIDE)
    UpdateEdgeShift(FALSE, movementSpeedX, movementSpeedY);
    UpdateMapWindow();
#endif
    gTotalCameraPixelOffsetX -= movementSpeedX;
    gTotalCameraPixelOffsetY -= movementSpeedY;
}

void MoveCameraAndRedrawMap(int deltaX, int deltaY) //unused
{
    CameraMove(deltaX, deltaY);
    UpdateObjectEventsForCameraUpdate(deltaX, deltaY);
    DrawWholeMapView();
    gTotalCameraPixelOffsetX -= deltaX * 16;
    gTotalCameraPixelOffsetY -= deltaY * 16;
}

void SetCameraPanningCallback(void (*callback)(void))
{
    sFieldCameraPanningCallback = callback;
}

void SetCameraPanning(s16 horizontal, s16 vertical)
{
    sHorizontalCameraPan = horizontal;
    sVerticalCameraPan = vertical + 32;
}

void InstallCameraPanAheadCallback(void)
{
    sFieldCameraPanningCallback = CameraPanningCB_PanAhead;
    sBikeCameraPanFlag = FALSE;
    sHorizontalCameraPan = 0;
    sVerticalCameraPan = 32;
}

void UpdateCameraPanning(void)
{
    if (sFieldCameraPanningCallback != NULL)
        sFieldCameraPanningCallback();
    //Update sprite offset of overworld objects
    // Overworld sprites live in the same space as the map layers, so they take
    // the same centring shift; otherwise the player would part company with
    // the metatile it stands on.
    gSpriteCoordOffsetX = gTotalCameraPixelOffsetX - sHorizontalCameraPan + FIELD_VIEW_OFFSET_X;
    gSpriteCoordOffsetY = gTotalCameraPixelOffsetY - sVerticalCameraPan - 8 + FIELD_VIEW_OFFSET_Y;
#if defined(CTR_WIDE)
    gSpriteCoordOffsetX -= sEdgeShiftX;
    gSpriteCoordOffsetY -= sEdgeShiftY;
#endif
}

static void CameraPanningCB_PanAhead(void)
{
    InstallCameraPanAheadCallback();
    //  Old code kept for archival purposes
    //  The else condition could never run since gUnusedBikeCameraAheadPanback was never set to TRUE
    //  So the behavior should not change
    /*
    u8 var;

    if (gUnusedBikeCameraAheadPanback == FALSE)
    {
        InstallCameraPanAheadCallback();
    }
    else
    {
        // this code is never reached
        if (gPlayerAvatar.tileTransitionState == T_TILE_TRANSITION)
        {
            sBikeCameraPanFlag ^= 1;
            if (sBikeCameraPanFlag == FALSE)
                return;
        }
        else
        {
            sBikeCameraPanFlag = FALSE;
        }

        var = GetPlayerMovementDirection();
        if (var == 2)
        {
            if (sVerticalCameraPan > -8)
                sVerticalCameraPan -= 2;
        }
        else if (var == 1)
        {
            if (sVerticalCameraPan < 72)
                sVerticalCameraPan += 2;
        }
        else if (sVerticalCameraPan < 32)
        {
            sVerticalCameraPan += 2;
        }
        else if (sVerticalCameraPan > 32)
        {
            sVerticalCameraPan -= 2;
        }
    }
    */
}
