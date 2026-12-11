#ifndef GUARD_FIELDMAP_H
#define GUARD_FIELDMAP_H

/* PORYMAP MAP EDITING — MANUAL SWAP UNTIL PORYMAP SUPPORTS LAYOUT VERSIONS.

To edit and visualize HNS/FRLG maps, you want:
 
#define NUM_TILES_IN_PRIMARY 640
#define NUM_METATILES_IN_PRIMARY 640
#define NUM_PALS_IN_PRIMARY 7
#define NUM_TILES_IN_PRIMARY_EMERALD 512
#define NUM_METATILES_IN_PRIMARY_EMERALD 512
#define NUM_PALS_IN_PRIMARY_EMERALD 6
 
To edit and visualize EMERALD maps, you want:
 
#define NUM_TILES_IN_PRIMARY 512
#define NUM_METATILES_IN_PRIMARY 512
#define NUM_PALS_IN_PRIMARY 6
#define NUM_TILES_IN_PRIMARY_EMERALD 640
#define NUM_METATILES_IN_PRIMARY_EMERALD 640
#define NUM_PALS_IN_PRIMARY_EMERALD 7
*/
#define NUM_TILES_IN_PRIMARY 640
#define NUM_METATILES_IN_PRIMARY 640
#define NUM_PALS_IN_PRIMARY 7
#define NUM_TILES_IN_PRIMARY_EMERALD 512
#define NUM_METATILES_IN_PRIMARY_EMERALD 512
#define NUM_PALS_IN_PRIMARY_EMERALD 6

#define NUM_METATILES_TOTAL 1024
#if defined(PORT_BRIDGE) || defined(PORTABLE)
const u16 *MapGridGetCameraBorderAt(int x, int y, u8 *index);
u16 MapGridGetCameraDrawMetatileAt(int x, int y, u16 metatileId);
bool8 MapGridIsCameraOtherRoom(int x, int y, u16 *borderMetatile);
u32 MapGridGetCameraNeighbourMetatile(int x, int y, u16 metatileId, const u16 **tiles, u8 *layerType);
const u16 *MapGridGetCameraCustomMetatile(int x, int y);
#endif
#define NUM_TILES_TOTAL 1024
#define NUM_PALS_TOTAL 13
#define MAX_MAP_DATA_SIZE 10240

#define NUM_TILES_PER_METATILE 8

// Map coordinates are offset by 7 when using the map
// buffer because it needs to load sufficient border
// metatiles to fill the player's view (the player has
// 7 metatiles of view horizontally in either direction).
#define MAP_OFFSET 7
#define MAP_OFFSET_W (MAP_OFFSET * 2 + 1)
#define MAP_OFFSET_H (MAP_OFFSET * 2)

// How far around the camera origin object events are spawned and kept alive,
// in metatiles. It has to reach as far as the viewport can see, or the people
// standing at its edges never come into existence; the two extra metatiles are
// the margin the original keeps so they appear before they are on screen.
#if defined(CTR_WIDE)
// When the camera has stopped at an edge of the map (field_camera.c), the
// view is so many metatiles east and south of the player's, and so is the
// window: the people it reaches are the ones on screen.
#define OBJECT_EVENT_VIEW_LEFT   (FIELD_VIEW_OFFSET_X / 16 + 2 - CtrObjectViewShiftX())
#define OBJECT_EVENT_VIEW_RIGHT  ((DISPLAY_WIDTH - FIELD_VIEW_OFFSET_X) / 16 + 2 + CtrObjectViewShiftX())
// The voxel overworld's camera looks north and sees about 14 metatiles ahead
// of the player, twice what the 2D field shows: people standing there have to
// exist for it to draw them.
#if defined(CTR_VOXEL_ENABLED) && CTR_VOXEL_ENABLED
#define OBJECT_EVENT_VIEW_TOP    (6 - CtrObjectViewShiftY())
#else
// Two metatiles above the 3DS's top row, as the GBA keeps two above its own:
// the 3DS shows 7 rows above the player where the GBA shows 5, so a window
// starting 7 above made people come into existence on its top row, in view
// (the scene tour's watcher: Azalea Gym's trainers as the Ariados ride
// climbs, hns646).
#define OBJECT_EVENT_VIEW_TOP    (2 - CtrObjectViewShiftY())
#endif
#define OBJECT_EVENT_VIEW_BOTTOM (DISPLAY_HEIGHT / 16 + 2 + CtrObjectViewShiftY())
static inline int CtrObjectViewShiftX(void)
{
    extern void FieldCamera_GetEdgeShiftTiles(int *x, int *y);
    int x, y;

    FieldCamera_GetEdgeShiftTiles(&x, &y);
    return x;
}
static inline int CtrObjectViewShiftY(void)
{
    extern void FieldCamera_GetEdgeShiftTiles(int *x, int *y);
    int x, y;

    FieldCamera_GetEdgeShiftTiles(&x, &y);
    return y;
}
#else
#define OBJECT_EVENT_VIEW_LEFT   2
#define OBJECT_EVENT_VIEW_RIGHT  (MAP_OFFSET_W + 2)
#define OBJECT_EVENT_VIEW_TOP    0
#define OBJECT_EVENT_VIEW_BOTTOM (MAP_OFFSET_H + 2)
#endif

#include "main.h"

extern struct BackupMapLayout gBackupMapLayout;
extern u16 ALIGNED(4) sBackupMapData[MAX_MAP_DATA_SIZE];

u32 GetNumTilesInPrimary(struct MapLayout const *mapLayout);
u32 GetNumMetatilesInPrimary(struct MapLayout const *mapLayout);
u32 GetNumPalsInPrimary(struct MapLayout const *mapLayout);
u32 MapGridGetMetatileIdAt(int x, int y);
u32 MapGridGetMetatileBehaviorAt(int x, int y);
void MapGridSetMetatileIdAt(int x, int y, u16 metatile);
void MapGridSetMetatileEntryAt(int x, int y, u16 metatile);
void GetCameraCoords(u16 *x, u16 *y);
u8 MapGridGetCollisionAt(int x, int y);
enum Connection GetMapBorderIdAt(int x, int y);
bool32 CanCameraMoveInDirection(enum Direction direction);
u32 GetAttributeByMetatileIdAndMapLayout(u16 metatile, u8 attributeType, u8 layoutVersion);
void GetCameraFocusCoords(u16 *x, u16 *y);
u32 ExtractMetatileAttribute(u32 attributes, u8 attributeType, u8 layoutVersion);
u32 MapGridGetMetatileAttributeAt(s16 x, s16 y, u8 attributeType);
u8 MapGridGetMetatileLayerTypeAt(int x, int y);
u8 MapGridGetElevationAt(int x, int y);
bool8 CameraMove(int x, int y);
void SaveMapView(void);
void SetCameraFocusCoords(u16 x, u16 y);
void InitMap(void);
void InitMapFromSavedGame(void);
void InitTrainerHillMap(void);
void InitBattlePyramidMap(bool8 setPlayerPosition);
void CopyMapTilesetsToVram(struct MapLayout const *mapLayout);
void LoadMapTilesetPalettes(struct MapLayout const *mapLayout);
void LoadSecondaryTilesetPalette(struct MapLayout const *mapLayout, bool8 skipFaded);
void CopySecondaryTilesetToVramUsingHeap(struct MapLayout const *mapLayout);
void CopyPrimaryTilesetToVram(struct MapLayout const *mapLayout);
void CopySecondaryTilesetToVram(struct MapLayout const *mapLayout);
const struct MapHeader *const GetMapHeaderFromConnection(const struct MapConnection *connection);
const struct MapConnection *GetMapConnectionAtPos(s16 x, s16 y);
void MapGridSetMetatileImpassabilityAt(int x, int y, bool32 impassable);

// field_region_map.c
void FieldInitRegionMap(MainCallback callback);

#endif //GUARD_FIELDMAP_H
