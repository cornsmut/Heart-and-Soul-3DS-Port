#include "global.h"
#include "script_movement.h"
#include "event_object_movement.h"
#include "event_scripts.h"
#include "task.h"
#include "util.h"
#ifdef PORT_BRIDGE
#include "port_platform.h"
#endif
#include "constants/event_objects.h"
#include "constants/event_object_movement.h"
#ifdef PLATFORM_3DS
#include "field_player_avatar.h"
#include "script.h"
#include "fieldmap.h"
#include "overworld.h"
#include "constants/map_types.h"
#include "palette.h"
#include "constants/species.h"
#endif

static void ScriptMovement_StartMoveObjects(u8 priority);
static u8 GetMoveObjectsTaskId(void);
static bool8 ScriptMovement_TryAddNewMovement(u8 taskId, u8 objEventId, const u8 *movementScript);
static u8 GetMovementScriptIdFromObjectEventId(u8 taskId, u8 objEventId);
static bool8 IsMovementScriptFinished(u8 taskId, u8 moveScrId);
static void ScriptMovement_AddNewMovement(u8 taskId, u8 moveScrId, u8 objEventId, const u8 *movementScript);
static void ScriptMovement_UnfreezeActiveObjects(u8 taskId);
static void ScriptMovement_MoveObjects(u8 taskId);
static void ScriptMovement_TakeStep(u8 taskId, u8 moveScrId, u8 objEventId, const u8 *movementScript);

static EWRAM_DATA const u8 *sMovementScripts[OBJECT_EVENTS_COUNT] = {0};
#ifdef PLATFORM_3DS
static void CtrWalkIn_Begin(u8 objEventId, const u8 *movementScript);
static bool8 CtrWalkIn_TakeStep(u8 objEventId);
#endif

bool8 ScriptMovement_StartObjectMovementScript(u8 localId, u8 mapNum, u8 mapGroup, const u8 *movementScript)
{
    u8 objEventId;
    u8 taskId;

#ifdef PORT_BRIDGE
    movementScript = Port_ResolveEventPointer(movementScript);
#endif

    if (TryGetObjectEventIdByLocalIdAndMap(localId, mapNum, mapGroup, &objEventId))
        return TRUE;
    if (!FuncIsActiveTask(ScriptMovement_MoveObjects))
        ScriptMovement_StartMoveObjects(50);
    taskId = GetMoveObjectsTaskId();
    // CreateTask returns 0 without allocating when gTasks is full, which leaves
    // GetMoveObjectsTaskId() as TASK_NONE. Bail rather than index gTasks[0xFF].
    assertf(taskId != TASK_NONE, "No move object task found")
    {
        return TRUE;
    }
#ifdef PLATFORM_3DS
    CtrWalkIn_Begin(objEventId, movementScript);
#endif
    return ScriptMovement_TryAddNewMovement(taskId, objEventId, movementScript);
}

bool8 ScriptMovement_IsObjectMovementFinished(u8 localId, u8 mapNum, u8 mapGroup)
{
    u8 objEventId;
    u8 taskId;
    u8 moveScrId;

    if (TryGetObjectEventIdByLocalIdAndMap(localId, mapNum, mapGroup, &objEventId))
        return TRUE;
    taskId = GetMoveObjectsTaskId();
    assertf(taskId != TASK_NONE, "No move object task found")
    {
        return TRUE;
    }
    moveScrId = GetMovementScriptIdFromObjectEventId(taskId, objEventId);
    if (moveScrId == OBJECT_EVENTS_COUNT)
        return TRUE;
    return IsMovementScriptFinished(taskId, moveScrId);
}

bool32 ScriptMovement_IsAllObjectMovementFinished(void)
{
    u8 taskId = GetMoveObjectsTaskId();
    if (taskId != TASK_NONE)
    {
        u32 finishedMovements = gTasks[taskId].data[0];
        const u8 *objEventIds = (u8 *)&gTasks[taskId].data[1];
        for (u32 i = 0; i < OBJECT_EVENTS_COUNT; i++)
        {
            if (objEventIds[i] != 0xFF && !(finishedMovements & (1 << i)))
                return FALSE;
        }
    }
    return TRUE;
}

void ScriptMovement_UnfreezeObjectEvents(void)
{
    u8 taskId;

    taskId = GetMoveObjectsTaskId();
    if (taskId != TASK_NONE)
    {
        ScriptMovement_UnfreezeActiveObjects(taskId);
        DestroyTask(taskId);
    }
}

static void ScriptMovement_StartMoveObjects(u8 priority)
{
    u8 taskId;
    u8 i;

    taskId = CreateTask(ScriptMovement_MoveObjects, priority);

    for (i = 1; i < NUM_TASK_DATA; i++)
        gTasks[taskId].data[i] = 0xFFFF;
}

static u8 GetMoveObjectsTaskId(void)
{
    return FindTaskIdByFunc(ScriptMovement_MoveObjects);
}

static bool8 ScriptMovement_TryAddNewMovement(u8 taskId, u8 objEventId, const u8 *movementScript)
{
    u8 moveScrId;

    moveScrId = GetMovementScriptIdFromObjectEventId(taskId, objEventId);
    if (moveScrId != OBJECT_EVENTS_COUNT)
    {
        if (IsMovementScriptFinished(taskId, moveScrId) == 0)
        {
            return TRUE;
        }
        else
        {
            ScriptMovement_AddNewMovement(taskId, moveScrId, objEventId, movementScript);
            return FALSE;
        }
    }
    moveScrId = GetMovementScriptIdFromObjectEventId(taskId, LOCALID_PLAYER);
    if (moveScrId == OBJECT_EVENTS_COUNT)
    {
        return TRUE;
    }
    else
    {
        ScriptMovement_AddNewMovement(taskId, moveScrId, objEventId, movementScript);
        return FALSE;
    }
}

static u8 GetMovementScriptIdFromObjectEventId(u8 taskId, u8 objEventId)
{
    u8 *moveScriptId;
    u8 i;

    moveScriptId = (u8 *)&gTasks[taskId].data[1];
    for (i = 0; i < OBJECT_EVENTS_COUNT; i++, moveScriptId++)
    {
        if (*moveScriptId == objEventId)
            return i;
    }
    return OBJECT_EVENTS_COUNT;
}

static void LoadObjectEventIdPtrFromMovementScript(u8 taskId, u8 moveScrId, u8 **pObjEventId)
{
    u8 i;

    *pObjEventId = (u8 *)&gTasks[taskId].data[1];
    for (i = 0; i < moveScrId; i++, (*pObjEventId)++)
        ;
}

static void SetObjectEventIdAtMovementScript(u8 taskId, u8 moveScrId, u8 objEventId)
{
    u8 *ptr;

    LoadObjectEventIdPtrFromMovementScript(taskId, moveScrId, &ptr);
    *ptr = objEventId;
}

static void LoadObjectEventIdFromMovementScript(u8 taskId, u8 moveScrId, u8 *objEventId)
{
    u8 *ptr;

    LoadObjectEventIdPtrFromMovementScript(taskId, moveScrId, &ptr);
    *objEventId = *ptr;
}

static void ClearMovementScriptFinished(u8 taskId, u8 moveScrId)
{
    u16 mask = ~(1u << moveScrId);

    gTasks[taskId].data[0] &= mask;
}

static void SetMovementScriptFinished(u8 taskId, u8 moveScrId)
{
    gTasks[taskId].data[0] |= (1u << moveScrId);
}

static bool8 IsMovementScriptFinished(u8 taskId, u8 moveScrId)
{
    u16 moveScriptFinished = (u16)gTasks[taskId].data[0] & (1u << moveScrId);

    if (moveScriptFinished != 0)
        return TRUE;
    else
        return FALSE;
}

static void SetMovementScript(u8 moveScrId, const u8 *movementScript)
{
    sMovementScripts[moveScrId] = movementScript;
}

static const u8 *GetMovementScript(u8 moveScrId)
{
    return sMovementScripts[moveScrId];
}

static void ScriptMovement_AddNewMovement(u8 taskId, u8 moveScrId, u8 objEventId, const u8 *movementScript)
{
    ClearMovementScriptFinished(taskId, moveScrId);
    SetMovementScript(moveScrId, movementScript);
    SetObjectEventIdAtMovementScript(taskId, moveScrId, objEventId);
}

static void ScriptMovement_UnfreezeActiveObjects(u8 taskId)
{
    u8 *pObjEventId;
    u8 i;

    pObjEventId = (u8 *)&gTasks[taskId].data[1];
    for (i = 0; i < OBJECT_EVENTS_COUNT; i++, pObjEventId++)
    {
        if (*pObjEventId != 0xFF)
            UnfreezeObjectEvent(&gObjectEvents[*pObjEventId]);
    }
}

static void ScriptMovement_MoveObjects(u8 taskId)
{
    u8 i;
    u8 objEventId;

    for (i = 0; i < OBJECT_EVENTS_COUNT; i++)
    {
        LoadObjectEventIdFromMovementScript(taskId, i, &objEventId);
        if (objEventId != 0xFF)
            ScriptMovement_TakeStep(taskId, i, objEventId, GetMovementScript(i));
    }
}

// from event_object_movement
#define sTypeFuncId data[1]
#define sTimer      data[5]

static void ScriptMovement_TakeStep(u8 taskId, u8 moveScrId, u8 objEventId, const u8 *movementScript)
{
    u8 nextMoveActionId;
    struct ObjectEvent *obj = &gObjectEvents[objEventId];

    if (ObjectEventIsHeldMovementActive(obj) && !ObjectEventClearHeldMovementIfFinished(obj))
    {
        // If, while undergoing scripted movement,
        // a non-player object collides with an active follower pokemon,
        // put that follower into a pokeball
        // (sTimer helps limit this expensive check to once per step)
        if (OW_FOLLOWERS_SCRIPT_MOVEMENT && gSprites[obj->spriteId].sTimer == 1
         && (objEventId = GetObjectObjectCollidesWith(obj, 0, 0, TRUE)) < OBJECT_EVENTS_COUNT
            // switch `obj` to follower
         && ((obj = &gObjectEvents[objEventId])->movementType == MOVEMENT_TYPE_FOLLOW_PLAYER)
         && gSprites[obj->spriteId].sTypeFuncId != 0)
        {
            ClearObjectEventMovement(obj, &gSprites[obj->spriteId]);
            ScriptMovement_StartObjectMovementScript(obj->localId, obj->mapNum, obj->mapGroup, EnterPokeballMovement);
        }
        return;
    }

#ifdef PLATFORM_3DS
    // Walking in from out of the 3DS's view first (CtrWalkIn_Begin).
    if (CtrWalkIn_TakeStep(objEventId))
        return;
#endif
    nextMoveActionId = *movementScript;
#ifdef PORT_BRIDGE
    Port_SetBirchDebugEx(0x0423,
                        objEventId,
                        moveScrId,
                        nextMoveActionId,
                        (u16)((uintptr_t)movementScript & 0xFFFF));
#endif
    if (nextMoveActionId == MOVEMENT_ACTION_STEP_END)
    {
        SetMovementScriptFinished(taskId, moveScrId);
        FreezeObjectEvent(&gObjectEvents[objEventId]);
#ifdef PLATFORM_3DS
        CtrRunOff_MovementEnded(objEventId);
#endif
    }
    // Past the last action there is (a damaged script). Heart & Soul has
    // actions after Emerald's last, FLY_DOWN: the emotes, the follower's
    // EXIT_POKEBALL and ENTER_POKEBALL, the slow runs, the spins. Stopped
    // there, a script ended at the first of them - the follower was never
    // put back in its ball when a scene moved the player.
    else if (nextMoveActionId > MOVEMENT_ACTION_SPIN_RIGHT)
    {
#ifdef PORT_BRIDGE
        Port_SetBirchDebugEx(0x042F,
                            objEventId,
                            moveScrId,
                            nextMoveActionId,
                            (u16)((uintptr_t)movementScript & 0xFFFF));
#endif
        SetMovementScriptFinished(taskId, moveScrId);
        FreezeObjectEvent(&gObjectEvents[objEventId]);
    }
    else
    {
        if (!ObjectEventSetHeldMovement(&gObjectEvents[objEventId], nextMoveActionId))
        {
#ifdef PLATFORM_3DS
            CtrRunOff_NoteAction(objEventId, nextMoveActionId);
#endif
            movementScript++;
            SetMovementScript(moveScrId, movementScript);
        }
    }
}

#undef sTypeFuncId
#undef sTimer

#ifdef PLATFORM_3DS
#include "3ds_log.h"
#include "event_data.h"
/*
 * Scenes timed for the GBA's 15x10 tile view: a legendary beast or Eusine
 * runs just past its edge and is left standing there, or removed there, out of
 * sight. The 3DS shows 25x15 tiles round the player, so it stood in view and
 * vanished. Here:
 *  - Suicune, Raikou and Entei ending a scripted run outside the GBA's view
 *    but in the 3DS's carry on as they went until out of it, and are hidden;
 *  - anyone the script removes there, having just moved, carries on out of
 *    sight first and is removed then.
 * The script goes on meanwhile, as the GBA's would have with them gone.
 */
// Per object: the last step of its movement script that took it somewhere
// (a turn or a pause at the end doesn't count), and where it stood as the
// script and as that step began - a jump lands with its previous
// coordinates made its current ones, so those can't tell.
static u8 sCtrLastAction[OBJECT_EVENTS_COUNT], sCtrPendingAction[OBJECT_EVENTS_COUNT];
static bool8 sCtrMoved[OBJECT_EVENTS_COUNT], sCtrStarted[OBJECT_EVENTS_COUNT], sCtrHasMove[OBJECT_EVENTS_COUNT];
static s16 sCtrStepX[OBJECT_EVENTS_COUNT], sCtrStepY[OBJECT_EVENTS_COUNT];
static s16 sCtrStartX[OBJECT_EVENTS_COUNT], sCtrStartY[OBJECT_EVENTS_COUNT];

// Whether obj stands on one of the map's warps: stairs, a door, a ladder.
// Removed there it left by them, as a scene walking someone onto stairs
// means (Lance and Dragonite up the Rocket Hideout B2F's stairs).
static bool8 CtrRunOff_OnWarp(const struct ObjectEvent *obj)
{
    const struct MapEvents *events = gMapHeader.events;
    u32 i;

    if (events == NULL)
        return FALSE;
    for (i = 0; i < events->warpCount; i++)
        if (events->warps[i].x + MAP_OFFSET == obj->currentCoords.x
         && events->warps[i].y + MAP_OFFSET == obj->currentCoords.y)
            return TRUE;
    return FALSE;
}

// x, y (with the map offset) is outside the map's layout on a side with no
// connection: someone there has walked off the map's edge (the Battle
// Arena's opponent, 7 steps right to 16,6 on a 16-wide room: hns686, Fable
// 11-30 23:59).
static bool8 CtrRunOff_OffMapEdge(s16 x, s16 y)
{
    const struct MapLayout *layout = gMapHeader.mapLayout;
    u8 side;
    s32 i;

    if (layout == NULL)
        return FALSE;
    if (x < MAP_OFFSET)
        side = CONNECTION_WEST;
    else if (x >= MAP_OFFSET + layout->width)
        side = CONNECTION_EAST;
    else if (y < MAP_OFFSET)
        side = CONNECTION_NORTH;
    else if (y >= MAP_OFFSET + layout->height)
        side = CONNECTION_SOUTH;
    else
        return FALSE;
    if (gMapHeader.connections != NULL)
        for (i = 0; i < gMapHeader.connections->count; i++)
            if (gMapHeader.connections->connections[i].direction == side)
                return FALSE;
    return TRUE;
}

static bool8 CtrRunOff_WarpAt(s16 x, s16 y)
{
    const struct MapEvents *events = gMapHeader.events;
    u32 i;

    if (events == NULL)
        return FALSE;
    for (i = 0; i < events->warpCount; i++)
        if (events->warps[i].x + MAP_OFFSET == x && events->warps[i].y + MAP_OFFSET == y)
            return TRUE;
    return FALSE;
}

// Hidden on stairs at the end of a scripted walk (CtrRunOff_MovementEnded),
// shown again if a script walks it on.
static bool8 sCtrStairsHidden[OBJECT_EVENTS_COUNT];

// The step just ended took it somewhere: that's the one to carry on with.
static void CtrRunOff_CloseStep(u8 objEventId)
{
    const struct ObjectEvent *obj = &gObjectEvents[objEventId];

    if (sCtrStarted[objEventId]
     && (obj->currentCoords.x != sCtrStepX[objEventId] || obj->currentCoords.y != sCtrStepY[objEventId]))
    {
        sCtrLastAction[objEventId] = sCtrPendingAction[objEventId];
        sCtrHasMove[objEventId] = TRUE;
    }
}

void CtrRunOff_NoteAction(u8 objEventId, u8 actionId)
{
    if (objEventId >= OBJECT_EVENTS_COUNT)
        return;
    if (!sCtrStarted[objEventId])
    {
        if (sCtrStairsHidden[objEventId])
        {
            sCtrStairsHidden[objEventId] = FALSE;
            gObjectEvents[objEventId].invisible = FALSE;
        }
        sCtrStarted[objEventId] = TRUE;
        sCtrHasMove[objEventId] = FALSE;
        sCtrStartX[objEventId] = gObjectEvents[objEventId].currentCoords.x;
        sCtrStartY[objEventId] = gObjectEvents[objEventId].currentCoords.y;
    }
    else
    {
        CtrRunOff_CloseStep(objEventId);
    }
    sCtrPendingAction[objEventId] = actionId;
    sCtrMoved[objEventId] = FALSE;
    sCtrStepX[objEventId] = gObjectEvents[objEventId].currentCoords.x;
    sCtrStepY[objEventId] = gObjectEvents[objEventId].currentCoords.y;
}

// Where obj is from the player, in tiles.
static void CtrRunOff_Delta(const struct ObjectEvent *obj, s32 *dx, s32 *dy)
{
    const struct ObjectEvent *player = &gObjectEvents[gPlayerAvatar.objectEventId];

    *dx = obj->currentCoords.x - player->currentCoords.x;
    *dy = obj->currentCoords.y - player->currentCoords.y;
}

// Well inside the GBA's view: its outermost rows and columns don't count.
// A scene that walks someone to the GBA screen's very edge and removes them
// there (Lance leaving the Rocket Hideout's third floor) showed them vanish
// at the edge - a step from out of sight on the GBA, in the middle of the 3DS's
// wider view, so they carry on out of it too.
static bool8 CtrRunOff_InGbaView(s32 dx, s32 dy)
{
    return dx >= -6 && dx <= 6 && dy >= -4 && dy <= 4;
}

static bool8 CtrRunOff_In3dsView(s32 dx, s32 dy)
{
    extern void FieldCamera_GetEdgeShiftTiles(int *x, int *y);
    int shiftX, shiftY;

    // Stopped at a map's edge, the 3DS's camera shows so many tiles east and
    // south of the player (field_camera.c); the GBA's never stops (Route 50's
    // Electrode at +9 below the player, +6 on the screen, hns654).
    FieldCamera_GetEdgeShiftTiles(&shiftX, &shiftY);
    dx -= shiftX;
    dy -= shiftY;
    // The 3DS's view (12 tiles either side, 7 above, 8 below the player)
    // with a margin for big sprites and the camera's place.
    return dx >= -16 && dx <= 16 && dy >= -11 && dy <= 12;
}

static bool8 CtrRunOff_IsBeast(const struct ObjectEvent *obj)
{
    u32 species = obj->graphicsId & ~(OBJ_EVENT_MON | OBJ_EVENT_MON_SHINY);

    return (obj->graphicsId & OBJ_EVENT_MON)
        && (species == SPECIES_SUICUNE || species == SPECIES_RAIKOU || species == SPECIES_ENTEI);
}

// A walk of the same speed as `action`, in `dir`.
static u8 CtrRunOff_WalkAction(u8 action, u8 dir)
{
    if (action >= MOVEMENT_ACTION_WALK_SLOW_DOWN && action <= MOVEMENT_ACTION_WALK_SLOW_RIGHT)
        return GetWalkSlowMovementAction(dir);
    if (action >= MOVEMENT_ACTION_WALK_FAST_DOWN && action <= MOVEMENT_ACTION_WALK_FAST_RIGHT)
        return GetWalkFastMovementAction(dir);
    if (action >= MOVEMENT_ACTION_WALK_FASTER_DOWN && action <= MOVEMENT_ACTION_WALK_FASTER_RIGHT)
        return GetWalkFasterMovementAction(dir);
    if (action >= MOVEMENT_ACTION_PLAYER_RUN_DOWN && action <= MOVEMENT_ACTION_PLAYER_RUN_RIGHT)
        return GetWalkFastMovementAction(dir);
    return GetWalkNormalMovementAction(dir);
}

// Whether obj could step onto x, y: the floor, its height and nobody
// standing there (GetVanillaCollision without the walls' direction rule).
// ignoreHidden: a hidden object doesn't count (the run-off only; the walk-in
// keeps counting them, hns681: with them ignored it found a 29-step walk-in
// for Giovanni's Pokemon in the Rocket Hideout, scene 65, and moved it to
// its start in view).
static bool8 CtrRunOff_CanStandEx(const struct ObjectEvent *obj, s16 x, s16 y, bool8 ignoreHidden)
{
    u8 other;

    if (MapGridGetCollisionAt(x, y) != 0 || GetMapBorderIdAt(x, y) == CONNECTION_INVALID)
        return FALSE;
    if (IsElevationMismatchAt(obj->currentElevation, x, y))
        return FALSE;
    other = GetObjectEventIdByXY(x, y);
    // Nobody shown there. A hidden one doesn't count: the follower left
    // invisible on Elm's lab's mat kept the officer from his way out, and he
    // stood beside it for good (11-30).
    return other == OBJECT_EVENTS_COUNT || &gObjectEvents[other] == obj
        || (ignoreHidden && gObjectEvents[other].invisible);
}
#define CtrRunOff_CanStand(obj, x, y) CtrRunOff_CanStandEx(obj, x, y, TRUE)
#define CtrWalkIn_CanStand(obj, x, y) CtrRunOff_CanStandEx(obj, x, y, FALSE)

// How near the 3DS screen's edge a tile is, dx, dy from the player (12
// tiles either side, 7 above, 8 below): 56 at the edge, more beyond.
static s32 CtrRunOff_EdgeScore(s32 dx, s32 dy)
{
    s32 score = (dx < 0 ? -dx : dx) * 56 / 12;

    if (dy < 0 && -dy * 56 / 7 > score)
        score = -dy * 56 / 7;
    if (dy > 0 && dy * 56 / 8 > score)
        score = dy * 56 / 8;
    return score;
}

// Breadth-first over the 3DS's view (with a margin) from obj to any cell
// outside it: the direction of the first step of the shortest such walk,
// or, with none, of the walk to the open tile nearest the screen's edge;
// DIR_NONE once there.
// Indoors, underground or in a secret base: rooms whose doors and stairs are
// the ways in and out (Clair into the Dragon's Den shrine, a cave map, by its
// door: hns652).
static bool8 CtrRunOff_Enclosed(void)
{
    return gMapHeader.mapType == MAP_TYPE_INDOOR || gMapHeader.mapType == MAP_TYPE_UNDERGROUND
        || gMapHeader.mapType == MAP_TYPE_SECRET_BASE;
}

static bool8 CtrRunOff_ScreenDark(void);
// Set by CtrRunOff_NextStep when no cell outside the view was reached: the
// reached cells' extent, in tiles (largest x less smallest, and y).
static s16 sCtrRunOffSpanW, sCtrRunOffSpanH;
#define RUNOFF_W 41
#define RUNOFF_H 31
#define RUNOFF_HALF_W 20
#define RUNOFF_HALF_H 15
// *toWarp: the way returned leads to a warp (a door, stairs, a mat), where
// the walk ends and the object is removed (Task_CtrRunOff).
static u8 CtrRunOff_NextStep(const struct ObjectEvent *obj, s16 fromX, s16 fromY, bool8 *toWarp)
{
    static u8 first[RUNOFF_W * RUNOFF_H];     // first step's direction + 1, 0: unvisited
    static u16 queue[RUNOFF_W * RUNOFF_H];
    static const s8 sDx[4] = {0, 0, -1, 1}, sDy[4] = {1, -1, 0, 0};
    static const u8 sDir[4] = {DIR_SOUTH, DIR_NORTH, DIR_WEST, DIR_EAST};
    s16 ox = fromX - RUNOFF_HALF_W, oy = fromY - RUNOFF_HALF_H;
    s16 sx = obj->currentCoords.x - ox, sy = obj->currentCoords.y - oy;
    u32 head = 0, tail = 0, i;
    u8 edgeVia = DIR_NONE, warpVia = DIR_NONE;
    s32 edgeScore = CtrRunOff_EdgeScore(obj->currentCoords.x - fromX, obj->currentCoords.y - fromY);
    s16 minX = sx, maxX = sx, minY = sy, maxY = sy;

    *toWarp = FALSE;
    sCtrRunOffSpanW = sCtrRunOffSpanH = 0;
    if (sx < 0 || sy < 0 || sx >= RUNOFF_W || sy >= RUNOFF_H)
        return DIR_NONE;
    memset(first, 0, sizeof(first));
    first[sy * RUNOFF_W + sx] = 0xFF;
    queue[tail++] = sy * RUNOFF_W + sx;
    while (head < tail)
    {
        u16 cell = queue[head++];
        s16 cx = cell % RUNOFF_W, cy = cell / RUNOFF_W;

        for (i = 0; i < 4; i++)
        {
            s16 nx = cx + sDx[i], ny = cy + sDy[i];
            s32 dx, dy;
            u8 via;

            if (nx < 0 || ny < 0 || nx >= RUNOFF_W || ny >= RUNOFF_H || first[ny * RUNOFF_W + nx] != 0)
                continue;
            if (!CtrRunOff_CanStand(obj, nx + ox, ny + oy))
                continue;
            via = first[cell] == 0xFF ? sDir[i] : first[cell];
            first[ny * RUNOFF_W + nx] = via;
            dx = nx + ox - fromX;
            dy = ny + oy - fromY;
            if (!CtrRunOff_In3dsView(dx, dy))
                return via;
            // Indoors a door or stairs nearer than the view's edge is the
            // way out: Steven left Silph Co.'s lobby across its sofas for
            // the wall, the door three steps from him.
            if (CtrRunOff_WarpAt(nx + ox, ny + oy))
            {
                if (CtrRunOff_Enclosed())
                {
                    *toWarp = TRUE;
                    return via;
                }
                // Any other map: the nearest warp is the way out if the
                // view has no edge to reach (a room whose map type is none,
                // as Elm's lab, its officer left standing: 11-30).
                if (warpVia == DIR_NONE)
                    warpVia = via;
            }
            if (CtrRunOff_EdgeScore(dx, dy) > edgeScore)
            {
                edgeScore = CtrRunOff_EdgeScore(dx, dy);
                edgeVia = via;
            }
            if (nx < minX) minX = nx;
            if (nx > maxX) maxX = nx;
            if (ny < minY) minY = ny;
            if (ny > maxY) maxY = ny;
            queue[tail++] = ny * RUNOFF_W + nx;
        }
    }
    // Every cell reached lies in the view: how far apart they reach.
    sCtrRunOffSpanW = maxX - minX;
    sCtrRunOffSpanH = maxY - minY;
    // No cell outside the view: by the nearest door, stairs or mat.
    if (warpVia != DIR_NONE)
    {
        *toWarp = TRUE;
        return warpVia;
    }
    // No way out: on toward the open tile nearest the screen's edge, to go
    // from sight there (DIR_NONE once it stands on it).
    return edgeVia;
}

#define tObjId   data[0]
#define tLocalId data[1]
#define tAction  data[2]
#define tRemove  data[3]
#define tSteps   data[4]
// Where the player stood as it set off: the view it is leaving. Measured
// from the player as they are now, its way out changed with every step they
// took once the scene let them go - Eusine in Vermilion City turned back and
// wandered round the player who walked after him.
#define tFromX   data[5]
#define tFromY   data[6]
// No way out of the 3DS's view: they stand where they stopped, and go only
// once out of it or in the dark (Eusine at Route 42's dead end, at the 3DS
// screen's last column, hns650). The scene doesn't wait for them.
#define tLinger  data[7]
// Heading for a warp (CtrRunOff_NextStep): removed when it stands on one,
// whatever the map's type.
#define tToWarp  data[8]

// Whether it could ever go out of sight, right after CtrRunOff_NextStep found
// no way out: if not, lingering would leave it standing for good.
// - A map with connections: yes (Eusine at Route 42's dead end, hns650).
// - A layout that fits the view from where the player stood: no (a room on
//   a centred screen).
// - Otherwise by the cells it can reach (Fable, 11-30 03:45): the player,
//   sharing them, can be out of its sight only if they are more than 16 tiles
//   across or 11 up or 12 down apart (CtrRunOff_In3dsView's margins). Elm's
//   lab's layout is 40 wide with two rooms, but its room is not. (hns681-682
//   tried the screen itself, 12 and 7: Azalea Gym's trainers then stood till
//   the scene ended, hns683 put these back.)
static bool8 CtrRunOff_MapBeyondView(s16 fromX, s16 fromY)
{
    s32 x0, y0, x1, y1;

    if (gMapHeader.connections != NULL && gMapHeader.connections->count > 0)
        return TRUE;
    if (gMapHeader.mapLayout == NULL)
        return TRUE;
    x0 = MAP_OFFSET - fromX;
    y0 = MAP_OFFSET - fromY;
    x1 = MAP_OFFSET + gMapHeader.mapLayout->width - 1 - fromX;
    y1 = MAP_OFFSET + gMapHeader.mapLayout->height - 1 - fromY;
    if (CtrRunOff_In3dsView(x0, y0) && CtrRunOff_In3dsView(x1, y1)
     && CtrRunOff_In3dsView(x0, y1) && CtrRunOff_In3dsView(x1, y0))
        return FALSE;
    return sCtrRunOffSpanW > 16 || sCtrRunOffSpanH > 11;
}

static void Task_CtrRunOff(u8 taskId)
{
    struct Task *task = &gTasks[taskId];
    struct ObjectEvent *obj = &gObjectEvents[task->tObjId];
    s32 dx, dy;

    if (!obj->active || obj->localId != task->tLocalId)
    {
        DestroyTask(taskId);
        return;
    }
    if (ObjectEventIsHeldMovementActive(obj) && !ObjectEventClearHeldMovementIfFinished(obj))
        return;
    if (task->tLinger)
    {
        CtrRunOff_Delta(obj, &dx, &dy);
        if (CtrRunOff_In3dsView(dx, dy) && !CtrRunOff_ScreenDark())
            return;
        CtrLog_Write(CTR_LOG_GAME, "runoff: local %u out of sight at %+d,%+d (dark %u); gone",
                     obj->localId, (int)dx, (int)dy, CtrRunOff_ScreenDark());
        if (task->tRemove)
            RemoveObjectEvent(obj);
        else
            obj->invisible = TRUE;
        DestroyTask(taskId);
        return;
    }
    dx = obj->currentCoords.x - task->tFromX;
    dy = obj->currentCoords.y - task->tFromY;
    if (!CtrRunOff_In3dsView(dx, dy) && task->tSteps <= 48)
    {
        // Out of the view it left. The player came after it and sees it
        // still: on out of theirs, from where they are now.
        CtrRunOff_Delta(obj, &dx, &dy);
        if (CtrRunOff_In3dsView(dx, dy))
        {
            task->tFromX = gObjectEvents[gPlayerAvatar.objectEventId].currentCoords.x;
            task->tFromY = gObjectEvents[gPlayerAvatar.objectEventId].currentCoords.y;
        }
    }
    if (!CtrRunOff_In3dsView(dx, dy) || ++task->tSteps > 48
     || (task->tSteps > 1 && (CtrRunOff_Enclosed() || task->tToWarp) && CtrRunOff_OnWarp(obj)))
    {
        if (task->tRemove)
            RemoveObjectEvent(obj);
        else
            obj->invisible = TRUE;
        DestroyTask(taskId);
        return;
    }
    // It went by leaps (Suicune over Vermilion City's water, landing in the
    // trees): on by the same leap, over whatever is there as the script's
    // own went. There is no floor to keep to - with no way out on foot it
    // vanished where it landed.
    if ((task->tAction >= MOVEMENT_ACTION_JUMP_2_DOWN && task->tAction <= MOVEMENT_ACTION_JUMP_2_RIGHT)
     || (task->tAction >= MOVEMENT_ACTION_JUMP_DOWN && task->tAction <= MOVEMENT_ACTION_JUMP_RIGHT))
    {
        UnfreezeObjectEvent(obj);
        ObjectEventSetHeldMovement(obj, task->tAction);
        return;
    }
    {
        // The way out that keeps to the floor: the first step of the
        // shortest walk to anywhere off the 3DS's view over cells the
        // object can stand on, so it doesn't go through walls. None: gone.
        bool8 toWarp;
        u8 dir = CtrRunOff_NextStep(obj, task->tFromX, task->tFromY, &toWarp);

        if (toWarp)
            task->tToWarp = TRUE;
        if (dir == DIR_NONE && !CtrRunOff_MapBeyondView(task->tFromX, task->tFromY))
        {
            // The whole map is in the view: it can never go out of sight
            // there. Gone at once, as before hns650. (hns684 had it stand
            // till dark when on the screen; taken out in hns685, Fable
            // 11-30 20:30: ScriptContext_IsEnabled is FALSE in a waitstate.)
            CtrLog_Write(CTR_LOG_GAME, "runoff: local %u at %d,%d; the map fits the view, gone (reach %dx%d)",
                         obj->localId, obj->currentCoords.x, obj->currentCoords.y,
                         sCtrRunOffSpanW + 1, sCtrRunOffSpanH + 1);
            if (CtrRunOff_OffMapEdge(obj->currentCoords.x, obj->currentCoords.y))
            {
                CtrRunOff_Delta(obj, &dx, &dy);
                CtrLog_Write(CTR_LOG_GAME, "runoff: local %u gone off the map's edge at %+d,%+d",
                             obj->localId, (int)dx, (int)dy);
            }
            if (task->tRemove)
                RemoveObjectEvent(obj);
            else
                obj->invisible = TRUE;
            DestroyTask(taskId);
            return;
        }
        if (dir == DIR_NONE)
        {
            // "beyond 1": the map reaches past the view (screen_rule.py
            // counts a line with "beyond 0" as a fault; none is written now).
            CtrLog_Write(CTR_LOG_GAME, "runoff: local %u at its nearest to the screen's edge, %d,%d; stays till out of sight (beyond %u)",
                         obj->localId, obj->currentCoords.x, obj->currentCoords.y,
                         CtrRunOff_MapBeyondView(task->tFromX, task->tFromY));
            task->tLinger = TRUE;
            return;
        }
        UnfreezeObjectEvent(obj);
        ObjectEventSetHeldMovement(obj, CtrRunOff_WalkAction(task->tAction, dir));
    }
}

static void CtrRunOff_Start(u8 objEventId, bool8 remove)
{
    struct ObjectEvent *obj = &gObjectEvents[objEventId];
    u8 action = sCtrLastAction[objEventId];
    u8 taskId;

    // Not a step that moved it: on at a fast walk the way it last went.
    if (!sCtrMoved[objEventId])
        action = GetWalkFastMovementAction(obj->movementDirection);
    taskId = CreateTask(Task_CtrRunOff, 80);
    if (taskId == TASK_NONE)
    {
        if (remove)
            RemoveObjectEvent(obj);
        return;
    }
    gTasks[taskId].tObjId = objEventId;
    gTasks[taskId].tLocalId = obj->localId;
    gTasks[taskId].tAction = action;
    gTasks[taskId].tRemove = remove;
    gTasks[taskId].tFromX = gObjectEvents[gPlayerAvatar.objectEventId].currentCoords.x;
    gTasks[taskId].tFromY = gObjectEvents[gPlayerAvatar.objectEventId].currentCoords.y;
    gTasks[taskId].tLinger = FALSE;
    gTasks[taskId].tToWarp = FALSE;
    // The first step is the task's: along a way out that keeps to the floor.
}

// The screen faded out: its colours black. gPaletteFade.y can't tell - a
// fadescreenswapbuffers back from black (a heal on the spot, Lance's in the
// Rocket Hideout) leaves it at 16 with the colours restored.
static bool8 CtrRunOff_ScreenDark(void)
{
    u32 i, lit = 0, dark = 0;

    for (i = 0; i < 4 * 16; i++)
    {
        if (gPlttBufferUnfaded[i] == 0)
            continue;
        if (gPlttBufferFaded[i] == 0)
            dark++;
        else
            lit++;
    }
    return dark > lit;
}

/*
 * The scene tour's watcher (port.log, tour only): a line whenever someone
 * comes into being, goes, or is moved more than a step, with where that was
 * from the player. The check (scripts/map_tour/screen_rule.py) reads them:
 * on the GBA's screen a scene plays as the GBA's did; in the strips only the
 * 3DS shows, nobody may appear, vanish or jump while the screen is lit.
 */
void CtrSceneWatch_Frame(void)
{
    extern void FieldCamera_GetEdgeShiftTiles(int *x, int *y);
    static bool8 sShown[OBJECT_EVENTS_COUNT];
    static s16 sX[OBJECT_EVENTS_COUNT], sY[OBJECT_EVENTS_COUNT];
    static u16 sMap = 0xFFFF;
    static u8 sFresh;
    u16 map = (gSaveBlock1Ptr->location.mapGroup << 8) | gSaveBlock1Ptr->location.mapNum;
    bool8 fresh;
    const struct ObjectEvent *view;
    int shiftX, shiftY;
    u32 i;

    // A warp names the new map a frame before the old one's people are
    // cleared away: they went with the map, not in a scene (the Battle Tent
    // corridor's attendant, logged from the new map's player, hns653).
    // A map loading in steps (CB2_LoadMap...): its frames, and the two after,
    // as fresh - the old map's people cleared there, the faded palettes
    // already the new map's lit colours (the Battle Tower's corridor and
    // elevator attendants: hns659).
    if (map != sMap || gMain.callback2 != CB2_Overworld)
        sFresh = 2;
    fresh = sFresh != 0;
    if (sFresh)
        sFresh--;
    sMap = map;
    // The screen is centred on what the camera follows: the player, or the
    // camera object a scene pans with (SpawnCameraObject; the camera follows
    // its sprite, trackedByCamera stays the player's) (Route 28's scientist: people above
    // went out of the window and came back as it panned, 11 rows above it,
    // logged from the player as -6, hns650).
    // Stopped at a map's edge, the camera shows so many tiles east and
    // south of it (field_camera.c).
    FieldCamera_GetEdgeShiftTiles(&shiftX, &shiftY);
    view = &gObjectEvents[gPlayerAvatar.objectEventId];
    for (i = 0; i < OBJECT_EVENTS_COUNT; i++)
        if (gObjectEvents[i].active && gObjectEvents[i].localId == OBJ_EVENT_ID_CAMERA)
            view = &gObjectEvents[i];
    for (i = 0; i < OBJECT_EVENTS_COUNT; i++)
    {
        const struct ObjectEvent *obj = &gObjectEvents[i];
        bool8 shown = obj->active && !obj->invisible && i != gPlayerAvatar.objectEventId && obj != view;
        s32 dx = 0, dy = 0;
        s16 atX = obj->currentCoords.x, atY = obj->currentCoords.y;

        if (shown)
        {
            dx = obj->currentCoords.x - view->currentCoords.x - shiftX;
            dy = obj->currentCoords.y - view->currentCoords.y - shiftY;
        }
        // Shown as a step starts, the tile is already the step's end: they
        // came into sight where it began (a walk in up the stairs, hns647).
        if (shown && !sShown[i] && (obj->previousCoords.x != atX || obj->previousCoords.y != atY))
        {
            dx += obj->previousCoords.x - atX;
            dy += obj->previousCoords.y - atY;
            atX = obj->previousCoords.x;
            atY = obj->previousCoords.y;
        }
        if (!fresh && shown != sShown[i])
        {
            if (!shown)
            {
                // Where they last stood.
                dx = sX[i] - view->currentCoords.x - shiftX;
                dy = sY[i] - view->currentCoords.y - shiftY;
            }
            CtrLog_Write(CTR_LOG_GAME, "watch: slot %u local %u gfx %u %s at %+d,%+d dark %u warp %u edge %u",
                         (unsigned)i, obj->localId, obj->graphicsId, shown ? "appeared" : "vanished", (int)dx, (int)dy,
                         CtrRunOff_ScreenDark(), CtrRunOff_WarpAt(shown ? atX : sX[i], shown ? atY : sY[i]),
                         CtrRunOff_OffMapEdge(shown ? atX : sX[i], shown ? atY : sY[i]));
        }
        else if (!fresh && shown)
        {
            s32 mx = obj->currentCoords.x - sX[i], my = obj->currentCoords.y - sY[i];

            if ((mx < 0 ? -mx : mx) + (my < 0 ? -my : my) > 1)
                CtrLog_Write(CTR_LOG_GAME, "watch: slot %u local %u gfx %u jumped %+d,%+d to %+d,%+d dark %u warp %u",
                             (unsigned)i, obj->localId, obj->graphicsId, (int)mx, (int)my, (int)dx, (int)dy,
                             CtrRunOff_ScreenDark(), CtrRunOff_WarpAt(obj->currentCoords.x, obj->currentCoords.y));
        }
        sShown[i] = shown;
        if (shown)
        {
            sX[i] = obj->currentCoords.x;
            sY[i] = obj->currentCoords.y;
        }
    }
}

// Whether objEventId's last scripted step moved it, and it stands where only
// the wide view shows it.
static bool8 CtrRunOff_Wanted(u8 objEventId)
{
    struct ObjectEvent *obj = &gObjectEvents[objEventId];
    s32 dx, dy;

    if (objEventId >= OBJECT_EVENTS_COUNT || !obj->active || obj->invisible || obj->isPlayer
     || gPaletteFade.active || CtrRunOff_ScreenDark())
        return FALSE;
    CtrRunOff_Delta(obj, &dx, &dy);
    return !CtrRunOff_InGbaView(dx, dy) && CtrRunOff_In3dsView(dx, dy);
}

void CtrRunOff_MovementEnded(u8 objEventId)
{
    struct ObjectEvent *obj = &gObjectEvents[objEventId];

    if (objEventId >= OBJECT_EVENTS_COUNT)
        return;
    // The movement script's end is read again every frame while the script
    // waits on another's: only the first time counts.
    if (!sCtrStarted[objEventId])
        return;
    // Did the script take it somewhere, and by what step last?
    CtrRunOff_CloseStep(objEventId);
    sCtrMoved[objEventId] = sCtrStarted[objEventId] && sCtrHasMove[objEventId]
                         && (obj->currentCoords.x != sCtrStartX[objEventId]
                          || obj->currentCoords.y != sCtrStartY[objEventId]);
    sCtrStarted[objEventId] = FALSE;
    // A scene's walk ending on stairs (a warp: stairs, a door, a ladder):
    // whoever took it left by them, whether or not the script removes them.
    if (sCtrMoved[objEventId] && !obj->isPlayer && !obj->invisible && CtrRunOff_OnWarp(obj))
    {
        CtrLog_Write(CTR_LOG_GAME, "runoff: local %u stopped on a warp at %d,%d; hidden",
                     obj->localId, obj->currentCoords.x, obj->currentCoords.y);
        gObjectEvents[objEventId].invisible = TRUE;
        sCtrStairsHidden[objEventId] = TRUE;
        return;
    }
    if (CtrRunOff_IsBeast(obj) && sCtrMoved[objEventId] && CtrRunOff_Wanted(objEventId))
        CtrRunOff_Start(objEventId, FALSE);
}

// Whether someone a script removed is still on their way out of sight: the
// script waits for them (scrcmd.c), the player held where the scene left
// them, as the GBA's player saw nobody leave.
bool8 CtrRunOff_Leaving(void)
{
    u32 i;

    for (i = 0; i < NUM_TASKS; i++)
        if (gTasks[i].isActive && gTasks[i].func == Task_CtrRunOff && gTasks[i].tRemove && !gTasks[i].tLinger)
            return TRUE;
    return FALSE;
}

// At a scene's end (the scene tour, before its SHOT line): anyone a script
// removed (CtrRunOff_TryRemove set their flag) and still shown is a fault
// for screen_rule.py - the GBA's player never saw them again.
void CtrRunOff_LogLeftovers(void)
{
    u32 i;

    for (i = 0; i < NUM_TASKS; i++)
    {
        const struct Task *task = &gTasks[i];
        const struct ObjectEvent *obj;
        s32 dx, dy;

        if (!task->isActive || task->func != Task_CtrRunOff || !task->tRemove)
            continue;
        obj = &gObjectEvents[task->tObjId];
        if (!obj->active || obj->localId != task->tLocalId || obj->invisible)
            continue;
        CtrRunOff_Delta(obj, &dx, &dy);
        CtrLog_Write(CTR_LOG_GAME, "runoff: removed local %u still shown at %d,%d (%+d,%+d from the player) linger %u",
                     obj->localId, obj->currentCoords.x, obj->currentCoords.y, (int)dx, (int)dy, task->tLinger);
    }
}

// removeobject: TRUE when the object was sent on its way instead.
/*
 * A scene that removes someone and at once adds another who looks the same
 * moves one creature (Ilex Forest's Farfetch'd, taken away and put down at
 * its next spot). The one running off the 3DS's view would be seen beside
 * it there: it goes at once, as the GBA's never showed it again.
 */
void CtrRunOff_EndLook(u16 graphicsId)
{
    u32 i;

    for (i = 0; i < NUM_TASKS; i++)
    {
        struct Task *task = &gTasks[i];
        struct ObjectEvent *obj;

        if (!task->isActive || task->func != Task_CtrRunOff)
            continue;
        obj = &gObjectEvents[task->tObjId];
        if (!obj->active || obj->localId != task->tLocalId || obj->graphicsId != graphicsId)
            continue;
        if (task->tRemove)
            RemoveObjectEvent(obj);
        else
            obj->invisible = TRUE;
        DestroyTask(i);
    }
}

// An addobject of a local id whose earlier object is still running off or
// waiting to go: that one goes first (the Battle Arena puts each opponent
// in as local 7 again while the last one still stands, hns685, Fable 11-30
// 20:30).
void CtrRunOff_EndLocal(u8 localId)
{
    u32 i;

    for (i = 0; i < NUM_TASKS; i++)
    {
        struct Task *task = &gTasks[i];
        struct ObjectEvent *obj;

        if (!task->isActive || task->func != Task_CtrRunOff)
            continue;
        obj = &gObjectEvents[task->tObjId];
        if (!obj->active || obj->localId != task->tLocalId || obj->localId != localId
         || obj->mapNum != gSaveBlock1Ptr->location.mapNum || obj->mapGroup != gSaveBlock1Ptr->location.mapGroup)
            continue;
        CtrLog_Write(CTR_LOG_GAME, "runoff: local %u added again; the one still shown at %d,%d goes",
                     obj->localId, obj->currentCoords.x, obj->currentCoords.y);
        if (task->tRemove)
            RemoveObjectEvent(obj);
        else
            obj->invisible = TRUE;
        DestroyTask(i);
    }
}

bool8 CtrRunOff_TryRemove(u8 localId, u8 mapNum, u8 mapGroup)
{
    u8 objEventId;

    if (TryGetObjectEventIdByLocalIdAndMap(localId, mapNum, mapGroup, &objEventId))
        return FALSE;
    {
        const struct ObjectEvent *obj = &gObjectEvents[objEventId];
        s32 dx, dy;

        CtrRunOff_Delta(obj, &dx, &dy);
        CtrLog_Write(CTR_LOG_GAME, "runoff: remove local %u at %d,%d (player %+d,%+d) moved %u fade %u dark %u",
                     localId, obj->currentCoords.x, obj->currentCoords.y, (int)dx, (int)dy,
                     sCtrMoved[objEventId], gPaletteFade.active, CtrRunOff_ScreenDark());
    }
    if (!sCtrMoved[objEventId] || !CtrRunOff_Wanted(objEventId) || CtrRunOff_OnWarp(&gObjectEvents[objEventId]))
        return FALSE;
    // Gone for the game from now, as removeobject makes it: its hide flag
    // set. Left for the task's removal, which sets none, whoever the script
    // does not hide itself came back at their first place when the player
    // next saw it (Steven in Vermilion City, standing there again).
    FlagSet(GetObjectEventFlagIdByLocalIdAndMap(localId, mapNum, mapGroup));
    CtrRunOff_Start(objEventId, TRUE);
    sCtrMoved[objEventId] = FALSE;
    return TRUE;
}
#endif

#ifdef PLATFORM_3DS
/*
 * Someone a scene adds (addobject) where only the 3DS's wider view shows
 * them, to walk in: on the GBA they appeared out of sight and came on
 * screen walking; here they popped up in view. They are kept hidden from
 * the addobject on, and when their walk starts they are set back along it,
 * out of the 3DS's view, and walk the extra steps in first - arriving where
 * and facing as the scene has them.
 */
static bool8 sCtrWalkInHidden[OBJECT_EVENTS_COUNT];
static u8 sCtrWalkInSteps[OBJECT_EVENTS_COUNT], sCtrWalkInAction[OBJECT_EVENTS_COUNT];

static bool8 CtrWalkIn_InFullGbaView(s32 dx, s32 dy)
{
    return dx >= -7 && dx <= 7 && dy >= -5 && dy <= 5;
}

// One step of a movement action: its direction (DIR_*), its length in tiles,
// and the plain walk of its speed to repeat; FALSE when it doesn't move.
static bool8 CtrWalkIn_ActionStep(u8 action, u8 *dir, u8 *tiles, u8 *walk)
{
    static const struct { u8 first, last, tiles, walk; } kinds[] = {
        {MOVEMENT_ACTION_WALK_SLOW_DOWN, MOVEMENT_ACTION_WALK_SLOW_RIGHT, 1, MOVEMENT_ACTION_WALK_SLOW_DOWN},
        {MOVEMENT_ACTION_WALK_NORMAL_DOWN, MOVEMENT_ACTION_WALK_NORMAL_RIGHT, 1, MOVEMENT_ACTION_WALK_NORMAL_DOWN},
        {MOVEMENT_ACTION_JUMP_2_DOWN, MOVEMENT_ACTION_JUMP_2_RIGHT, 2, MOVEMENT_ACTION_WALK_NORMAL_DOWN},
        {MOVEMENT_ACTION_WALK_FAST_DOWN, MOVEMENT_ACTION_WALK_FAST_RIGHT, 1, MOVEMENT_ACTION_WALK_FAST_DOWN},
        {MOVEMENT_ACTION_WALK_FASTER_DOWN, MOVEMENT_ACTION_WALK_FASTER_RIGHT, 1, MOVEMENT_ACTION_WALK_FASTER_DOWN},
        {MOVEMENT_ACTION_SLIDE_DOWN, MOVEMENT_ACTION_SLIDE_RIGHT, 1, MOVEMENT_ACTION_SLIDE_DOWN},
        {MOVEMENT_ACTION_PLAYER_RUN_DOWN, MOVEMENT_ACTION_PLAYER_RUN_RIGHT, 1, MOVEMENT_ACTION_WALK_FAST_DOWN},
        {MOVEMENT_ACTION_JUMP_SPECIAL_DOWN, MOVEMENT_ACTION_JUMP_SPECIAL_RIGHT, 2, MOVEMENT_ACTION_WALK_NORMAL_DOWN},
        {MOVEMENT_ACTION_JUMP_DOWN, MOVEMENT_ACTION_JUMP_RIGHT, 1, MOVEMENT_ACTION_WALK_NORMAL_DOWN},
    };
    u32 i;

    for (i = 0; i < ARRAY_COUNT(kinds); i++)
    {
        if (action >= kinds[i].first && action <= kinds[i].last)
        {
            // DOWN, UP, LEFT, RIGHT in that order, as DIR_SOUTH..DIR_EAST.
            *dir = DIR_SOUTH + (action - kinds[i].first);
            *tiles = kinds[i].tiles;
            *walk = kinds[i].walk + (action - kinds[i].first);
            return TRUE;
        }
    }
    return FALSE;
}

static void CtrWalkIn_Delta(u8 dir, s32 *dx, s32 *dy)
{
    *dx = dir == DIR_WEST ? -1 : dir == DIR_EAST ? 1 : 0;
    *dy = dir == DIR_NORTH ? -1 : dir == DIR_SOUTH ? 1 : 0;
}

#define tObjId   data[0]
#define tLocalId data[1]

static void Task_CtrWalkInWatch(u8 taskId)
{
    struct Task *task = &gTasks[taskId];
    struct ObjectEvent *obj = &gObjectEvents[task->tObjId];
    s32 dx, dy;

    if (!obj->active || obj->localId != task->tLocalId || !sCtrWalkInHidden[task->tObjId])
    {
        sCtrWalkInHidden[task->tObjId] = FALSE;
        DestroyTask(taskId);
        return;
    }
    // Still out of the GBA's sight while a scene runs: stays hidden. The
    // GBA's screen as the scene check draws it, from the 3DS camera.
    CtrRunOff_Delta(obj, &dx, &dy);
    {
        extern void FieldCamera_GetEdgeShiftTiles(int *x, int *y);
        int shiftX, shiftY;
        s32 vx, vy;

        FieldCamera_GetEdgeShiftTiles(&shiftX, &shiftY);
        vx = dx - shiftX;
        vy = dy - shiftY;
        if (ScriptContext_IsEnabled() && !(vx >= -7 && vx <= 7 && vy >= -5 && vy <= 4) && !CtrRunOff_ScreenDark())
            return;
    }
    // The scene over and they never walked: shown where they stand only out
    // of the 3DS's view, in the GBA's, or in the dark - not popping up in
    // the strips the GBA never showed (Lance at the Lake of Rage, added
    // after the Gyarados below the GBA's screen, hns648). On the GBA they
    // came into sight as the player walked to them; so do they here.
    {
        // The GBA's screen as the scene check draws it (-7..+7 across, -5..+4
        // down), from where the 3DS's camera is: stopped at a map's edge it is
        // that much off the player (north of them at a bottom edge), and the edge row the GBA
        // shows in part, at +5, is the 3DS's own (Route 50's Electrode,
        // shown at +5 from the player, +6 on the screen: hns655).
        extern void FieldCamera_GetEdgeShiftTiles(int *x, int *y);
        int shiftX, shiftY;
        s32 vx, vy;

        FieldCamera_GetEdgeShiftTiles(&shiftX, &shiftY);
        vx = dx - shiftX;
        vy = dy - shiftY;
        // A tile inside it: the shift eases over a few frames as the camera
        // steps, and on the frame of the reveal the screen may already be a
        // row further on (hns656).
        // Off the 3DS's screen itself, not just its run-off margin, it is
        // shown at once: it scrolls in as the player walks to it. Held to
        // the GBA's view out there, it stayed hidden while in plain sight
        // and popped up at 4 rows (Ilex Forest's next Farfetch'd, put down
        // 9 rows up, hns825). The screen: 12 tiles either side, 7 above, 8
        // below; a 32-pixel sprite reaches a tile past each side and the
        // bottom.
        if (!(vx >= -6 && vx <= 6 && vy >= -4 && vy <= 3) && CtrRunOff_In3dsView(dx, dy) && !CtrRunOff_ScreenDark()
         && vx >= -13 && vx <= 13 && vy >= -7 && vy <= 9)
            return;
    }
    CtrLog_Write(CTR_LOG_GAME, "walkin: local %u shown at %+d,%+d (script %u dark %u)", obj->localId, (int)dx, (int)dy,
                 ScriptContext_IsEnabled(), CtrRunOff_ScreenDark());
    obj->invisible = FALSE;
    sCtrWalkInHidden[task->tObjId] = FALSE;
    DestroyTask(taskId);
}

void CtrWalkIn_ObjectAdded(u8 objEventId)
{
    struct ObjectEvent *obj = &gObjectEvents[objEventId];
    s32 dx, dy;
    u8 taskId;

    if (objEventId >= OBJECT_EVENTS_COUNT || !obj->active || obj->isPlayer || obj->invisible)
        return;
    CtrRunOff_Delta(obj, &dx, &dy);
    if (CtrWalkIn_InFullGbaView(dx, dy) || !CtrRunOff_In3dsView(dx, dy))
        return;
    // Added while the screen is black (a battle's end, before the field
    // fades back in): nobody sees them come, so they are there as it lights.
    if (CtrRunOff_ScreenDark())
        return;
    // Put down on stairs or a door: they come in by it, in plain view, as a
    // scene adding someone there means (the Radio Tower 5F director). The
    // run-off leaves them the same way (CtrRunOff_OnWarp).
    if (CtrRunOff_OnWarp(obj))
        return;
    taskId = CreateTask(Task_CtrWalkInWatch, 81);
    if (taskId == TASK_NONE)
        return;
    gTasks[taskId].tObjId = objEventId;
    gTasks[taskId].tLocalId = obj->localId;
    obj->invisible = TRUE;
    sCtrWalkInHidden[objEventId] = TRUE;
    sCtrWalkInSteps[objEventId] = 0;
    CtrLog_Write(CTR_LOG_GAME, "walkin: hid added local %u at %+d,%+d", obj->localId, (int)dx, (int)dy);
}

#undef tObjId
#undef tLocalId

/*
 * The way in: the shortest walk from where the scene puts them to somewhere
 * out of the 3DS's view (indoors, a door or stairs nearer than that), over
 * ground they can stand on - not straight back through a wall, a table or
 * the sea as it once went (the walk in set them back along their first
 * step, whatever stood there). They are put down at its far end and walk it
 * back in, the steps of the scene's own speed, then the scene's walk.
 * Breadth first over the same window as the run off's (CtrRunOff_NextStep).
 */
#define WALKIN_MAX 48
static u8 sCtrWalkInPath[OBJECT_EVENTS_COUNT][WALKIN_MAX];
static u8 sCtrWalkInNext[OBJECT_EVENTS_COUNT];

// Off the 3DS's screen (12 tiles either side, 7 above, 8 below the player)
// at the edge of what is loaded of the next map: someone there comes from
// that map, as on the GBA they came on from its screen's edge (Silver at
// Cherrygrove from Route 29: only 7 of its columns are loaded, too few to
// start beyond the view's margin; the way round from the other side was 27
// steps along the whole town).
static bool8 CtrWalkIn_FromNextMap(s16 x, s16 y, s32 dx, s32 dy)
{
    if (dx >= -12 && dx <= 12 && dy >= -7 && dy <= 8)
        return FALSE;
    // On the next map's strip itself: a map with nothing beyond an edge
    // has no one coming from there.
    if (GetMapBorderIdAt(x, y) == CONNECTION_NONE)
        return FALSE;
    // The last loaded row or column: the map goes on beyond it, unloaded.
    return x <= 0 || y <= 0 || x >= gBackupMapLayout.width - 1 || y >= gBackupMapLayout.height - 1;
}

// The walk in to obj's tile as directions, first step first; its length, 0
// when there is none. (*outX, *outY): where it starts.
static u8 CtrWalkIn_FindWay(const struct ObjectEvent *obj, u8 *path, s16 *outX, s16 *outY)
{
    static u8 from[RUNOFF_W * RUNOFF_H];   // the step that reached a cell, + 1; 0 unvisited
    static u16 queue[RUNOFF_W * RUNOFF_H];
    static const s8 sDx[4] = {0, 0, -1, 1}, sDy[4] = {1, -1, 0, 0};
    static const u8 sDir[4] = {DIR_SOUTH, DIR_NORTH, DIR_WEST, DIR_EAST};
    static const u8 sBack[5] = {DIR_NONE, DIR_NORTH, DIR_SOUTH, DIR_EAST, DIR_WEST};
    const struct ObjectEvent *player = &gObjectEvents[gPlayerAvatar.objectEventId];
    s16 px = player->currentCoords.x, py = player->currentCoords.y;
    s16 ox = px - RUNOFF_HALF_W, oy = py - RUNOFF_HALF_H;
    s16 sx = obj->currentCoords.x - ox, sy = obj->currentCoords.y - oy;
    u32 head = 0, tail = 0, i;
    s32 found = -1, edge = -1, edgeScore = 0;

    if (sx < 0 || sy < 0 || sx >= RUNOFF_W || sy >= RUNOFF_H)
        return 0;
    memset(from, 0, sizeof(from));
    from[sy * RUNOFF_W + sx] = 0xFF;
    queue[tail++] = sy * RUNOFF_W + sx;
    while (head < tail && found < 0)
    {
        u16 cell = queue[head++];
        s16 cx = cell % RUNOFF_W, cy = cell / RUNOFF_W;

        for (i = 0; i < 4 && found < 0; i++)
        {
            s16 nx = cx + sDx[i], ny = cy + sDy[i];
            s32 score;

            if (nx < 0 || ny < 0 || nx >= RUNOFF_W || ny >= RUNOFF_H || from[ny * RUNOFF_W + nx] != 0)
                continue;
            if (!CtrWalkIn_CanStand(obj, nx + ox, ny + oy))
                continue;
            from[ny * RUNOFF_W + nx] = i + 1;
            // The open tile nearest the screen's edge, in case there is no
            // way from beyond it.
            score = CtrRunOff_EdgeScore(nx + ox - px, ny + oy - py);
            if (score > edgeScore)
            {
                edgeScore = score;
                edge = ny * RUNOFF_W + nx;
            }
            if (!CtrRunOff_In3dsView(nx + ox - px, ny + oy - py)
             || (CtrRunOff_Enclosed() && CtrRunOff_WarpAt(nx + ox, ny + oy))
             || CtrWalkIn_FromNextMap(nx + ox, ny + oy, nx + ox - px, ny + oy - py))
                found = ny * RUNOFF_W + nx;
            else
                queue[tail++] = ny * RUNOFF_W + nx;
        }
    }
    // No way from beyond the screen: from the open tile nearest its edge
    // that leads to them, coming into sight there as near the GBA's would.
    if (found < 0)
    {
        // Only when that is nearer the edge than where they stand.
        s32 here = CtrRunOff_EdgeScore(sx + ox - px, sy + oy - py);

        if (edge == sy * RUNOFF_W + sx || edge < 0 || edgeScore <= here)
            return 0;
        found = edge;
    }
    *outX = found % RUNOFF_W + ox;
    *outY = found / RUNOFF_W + oy;
    // Back from the far end to obj: each step reversed is the walk in, in order.
    {
        u8 n = 0;
        s32 cell = found;

        while (from[cell] != 0xFF)
        {
            u8 k = from[cell] - 1;

            if (n >= WALKIN_MAX)
                return 0;
            path[n++] = sBack[sDir[k]];
            cell -= sDy[k] * RUNOFF_W + sDx[k];
        }
        return n;
    }
}

static void CtrWalkIn_Begin(u8 objEventId, const u8 *movementScript)
{
    struct ObjectEvent *obj = &gObjectEvents[objEventId];
    s32 dx, dy, endX, endY, sx, sy;
    u8 dir = DIR_NONE, walk = 0, firstWalk = 0, n;
    s16 startX, startY;
    const u8 *p;

    sCtrWalkInSteps[objEventId] = 0;
    if (objEventId >= OBJECT_EVENTS_COUNT || !sCtrWalkInHidden[objEventId] || movementScript == NULL)
        return;
    // Where the walk ends, and the speed of its first step.
    CtrRunOff_Delta(obj, &dx, &dy);
    endX = dx;
    endY = dy;
    for (p = movementScript; *p != MOVEMENT_ACTION_STEP_END && p - movementScript < 256; p++)
    {
        u8 d, t;

        if (!CtrWalkIn_ActionStep(*p, &d, &t, &walk))
            continue;
        if (dir == DIR_NONE)
        {
            dir = d;
            firstWalk = walk - (d - DIR_SOUTH);
        }
        CtrWalkIn_Delta(d, &sx, &sy);
        endX += sx * t;
        endY += sy * t;
    }
    // Not coming into the GBA's view: left hidden until it does.
    if (dir == DIR_NONE || !CtrWalkIn_InFullGbaView(endX, endY))
        return;
    // Straight back along the first step, as the GBA's came on screen, when
    // all of it is ground to stand on; else the shortest way in.
    CtrWalkIn_Delta(dir, &sx, &sy);
    for (n = 1; n <= 16 && n < WALKIN_MAX; n++)
    {
        s16 x = obj->currentCoords.x - sx * n, y = obj->currentCoords.y - sy * n;

        if (!CtrWalkIn_CanStand(obj, x, y))
        {
            n = 0;
            break;
        }
        if (!CtrRunOff_In3dsView(dx - sx * n, dy - sy * n))
            break;
    }
    if (n > 16 || n >= WALKIN_MAX)
        n = 0;
    if (n != 0)
    {
        memset(sCtrWalkInPath[objEventId], dir, n);
        startX = obj->currentCoords.x - sx * n;
        startY = obj->currentCoords.y - sy * n;
    }
    else
        n = CtrWalkIn_FindWay(obj, sCtrWalkInPath[objEventId], &startX, &startY);
    if (n == 0)
    {
        // Shut in where they stand (a room the 3DS shows whole, the Battle
        // Arena's opponent at its east door, +8): left hidden, and shown by
        // Task_CtrWalkInWatch as their walk brings them on to the GBA's
        // screen, where the GBA's came into sight (hns658).
        CtrLog_Write(CTR_LOG_GAME, "walkin: local %u has no open tile to come from; hidden till the GBA's view", obj->localId);
        return;
    }
    MoveObjectEventToMapCoords(obj, startX, startY);
    SetObjectEventDirection(obj, sCtrWalkInPath[objEventId][0]);
    obj->invisible = FALSE;
    sCtrWalkInHidden[objEventId] = FALSE;
    sCtrWalkInSteps[objEventId] = n;
    sCtrWalkInNext[objEventId] = 0;
    sCtrWalkInAction[objEventId] = firstWalk;
    CtrLog_Write(CTR_LOG_GAME, "walkin: local %u walks in %u steps from %d,%d", obj->localId, n,
                 startX - MAP_OFFSET, startY - MAP_OFFSET);
}

static bool8 CtrWalkIn_TakeStep(u8 objEventId)
{
    u8 dir;

    if (objEventId >= OBJECT_EVENTS_COUNT || sCtrWalkInSteps[objEventId] == 0)
        return FALSE;
    dir = sCtrWalkInPath[objEventId][sCtrWalkInNext[objEventId]];
    if (!ObjectEventSetHeldMovement(&gObjectEvents[objEventId], sCtrWalkInAction[objEventId] + (dir - DIR_SOUTH)))
    {
        sCtrWalkInSteps[objEventId]--;
        sCtrWalkInNext[objEventId]++;
    }
    return TRUE;
}
#endif


#ifdef PLATFORM_3DS
/*
 * One character a scene puts down in different places: two objects that
 * look the same, one hidden as the other is shown (Ilex Forest's Farfetch'd,
 * chased from spot to spot). The GBA never had both on screen; the 3DS's
 * wider view can, for a moment, show the one leaving beside the one already
 * waiting. Of a group, one is shown: the one meant to be there (its hide
 * flag clear), the one the GBA's screen shows if it comes to that. The
 * others are kept hidden while only the 3DS's view would show them.
 * The groups: gen_same_character.py, from the maps' scripts.
 */
struct CtrSameCharacter
{
    u8 mapGroup, mapNum, group, localId;
};
#include "data/ctr_same_character.h"

static bool8 sCtrSameHidden[OBJECT_EVENTS_COUNT];
static u8 sCtrSameLocal[OBJECT_EVENTS_COUNT];

// Somewhere the GBA's screen shows, its part-shown edge rows and columns too.
static bool8 CtrSame_GbaSees(const struct ObjectEvent *obj)
{
    s32 dx, dy;

    CtrRunOff_Delta(obj, &dx, &dy);
    return dx >= -8 && dx <= 8 && dy >= -6 && dy <= 6;
}

static bool8 CtrSame_Busy(u8 id)
{
    u32 i;

    if (sCtrStarted[id])
        return TRUE;
    for (i = 0; i < NUM_TASKS; i++)
        if (gTasks[i].isActive && gTasks[i].func == Task_CtrRunOff && gTasks[i].data[0] == id)
            return TRUE;
    return FALSE;
}

static void CtrSame_Show(u8 i, bool8 allowed)
{
    if (!sCtrSameHidden[i])
        return;
    sCtrSameHidden[i] = FALSE;
    // Hidden since for the game (run off, removed): left hidden.
    if (allowed && gObjectEvents[i].active && gObjectEvents[i].localId == sCtrSameLocal[i])
        gObjectEvents[i].invisible = FALSE;
}

/*
 * The people of a room the player is not in, on a map of rooms the GBA never
 * shows together (fieldmap.c, CtrRooms_Hidden): hidden with the room, which
 * is drawn dark. The camper of Goldenrod's underground entrance stood in the
 * dark beside the other half (hardware, 2026-11-19).
 */
bool8 CtrRooms_Hidden(int x, int y);
static bool8 sCtrRoomHidden[OBJECT_EVENTS_COUNT];
static u8 sCtrRoomLocal[OBJECT_EVENTS_COUNT];

static void CtrRooms_UpdateObjects(void)
{
    u32 i;

    for (i = 0; i < OBJECT_EVENTS_COUNT; i++)
    {
        struct ObjectEvent *obj = &gObjectEvents[i];
        bool8 hide = obj->active && !obj->isPlayer
                  && CtrRooms_Hidden(obj->currentCoords.x - MAP_OFFSET, obj->currentCoords.y - MAP_OFFSET);

        // Hidden here once, gone or someone else since: nothing to restore.
        if (sCtrRoomHidden[i] && (!obj->active || obj->localId != sCtrRoomLocal[i]))
            sCtrRoomHidden[i] = FALSE;
        if (hide && !sCtrRoomHidden[i] && !obj->invisible)
        {
            sCtrRoomHidden[i] = TRUE;
            sCtrRoomLocal[i] = obj->localId;
            obj->invisible = TRUE;
        }
        else if (!hide && sCtrRoomHidden[i])
        {
            sCtrRoomHidden[i] = FALSE;
            if (obj->active)
                obj->invisible = FALSE;
        }
    }
}

/*
 * Someone a scene walks in who stands, until it starts, where only the 3DS's
 * wider view shows them (Silver at Cherrygrove's edge, Eusine on Route 14):
 * the GBA never showed them waiting. While the scene is still to come (its
 * trigger's variable at its value), they are kept hidden whenever the GBA's
 * view would not show them, as someone a scene adds is (CtrWalkIn_*): the
 * scene's walk brings them in from out of the 3DS's view. Outdoor maps; the
 * list: gen_scene_waiting.py, from scene_audit.py's findings.
 */
struct CtrSceneWaiting
{
    u8 mapGroup, mapNum, localId;
    u16 var, value;
};
#include "data/ctr_scene_waiting.h"

static bool8 sCtrWaitHidden[OBJECT_EVENTS_COUNT];

// A slot's walk-in and waiting state belongs to the object in it: dropped
// when that object is removed, when a new one is put in the slot, or when
// the map's objects are reset (event_object_movement.c). Left set, a slot
// hidden for a walk-in that never came (scenes 51-57, 61) made the next
// object in it walk in from 29 steps away (Giovanni's Murkrow, scene 65;
// Fable 11-30 20:30). It can happen in play too.
void CtrWalkIn_ForgetSlot(u8 objEventId)
{
    if (objEventId >= OBJECT_EVENTS_COUNT)
        return;
    sCtrWalkInHidden[objEventId] = FALSE;
    sCtrWalkInSteps[objEventId] = 0;
    sCtrWaitHidden[objEventId] = FALSE;
}

static void CtrWaiting_Update(void)
{
    u8 mapGroup = gSaveBlock1Ptr->location.mapGroup, mapNum = gSaveBlock1Ptr->location.mapNum;
    u32 i;

    for (i = 0; i < OBJECT_EVENTS_COUNT; i++)
    {
        // Taken over by the scene's walk in (CtrWalkIn_Begin), or gone.
        if (sCtrWaitHidden[i] && (!sCtrWalkInHidden[i] || !gObjectEvents[i].active))
            sCtrWaitHidden[i] = FALSE;
        if (!gObjectEvents[i].active)
            sCtrWalkInHidden[i] = FALSE;
    }
    for (i = 0; i < ARRAY_COUNT(sCtrSceneWaiting); i++)
    {
        const struct CtrSceneWaiting *w = &sCtrSceneWaiting[i];
        struct ObjectEvent *obj;
        u8 id;
        s32 dx, dy;
        bool8 hide;

        if (w->mapGroup != mapGroup || w->mapNum != mapNum)
            continue;
        if (TryGetObjectEventIdByLocalIdAndMap(w->localId, mapNum, mapGroup, &id))
            continue;
        obj = &gObjectEvents[id];
        CtrRunOff_Delta(obj, &dx, &dy);
        hide = VarGet(w->var) == w->value && !CtrWalkIn_InFullGbaView(dx, dy);
        // Hidden only while the scene is still to come: once a script runs,
        // its walk in has them (it put them out of sight and walks them
        // on, and hidden again they walked in unseen - Silver at Azalea).
        if (hide && !ScriptContext_IsEnabled() && !sCtrWaitHidden[id] && !obj->invisible && !sCtrWalkInHidden[id])
        {
            sCtrWaitHidden[id] = TRUE;
            sCtrWalkInHidden[id] = TRUE;
            obj->invisible = TRUE;
            CtrLog_Write(CTR_LOG_GAME, "waiting: local %u hidden at %+d,%+d until its scene", obj->localId, (int)dx, (int)dy);
        }
        else if (!hide && sCtrWaitHidden[id] && !ScriptContext_IsEnabled())
        {
            // Seen by the GBA's view too, or the scene is over: shown.
            sCtrWaitHidden[id] = FALSE;
            sCtrWalkInHidden[id] = FALSE;
            obj->invisible = FALSE;
        }
    }
}

void CtrSameCharacter_Update(void)
{
    CtrRooms_UpdateObjects();
    CtrWaiting_Update();
    u8 mapGroup = gSaveBlock1Ptr->location.mapGroup, mapNum = gSaveBlock1Ptr->location.mapNum;
    u32 i, j, k, group;
    u8 members[8];

    // Hidden here once, gone or someone else since: nothing to restore.
    for (i = 0; i < OBJECT_EVENTS_COUNT; i++)
        if (sCtrSameHidden[i] && (!gObjectEvents[i].active || gObjectEvents[i].localId != sCtrSameLocal[i]
                                  || gObjectEvents[i].mapGroup != mapGroup || gObjectEvents[i].mapNum != mapNum))
            sCtrSameHidden[i] = FALSE;

    for (k = 0; k < ARRAY_COUNT(sCtrSameCharacter); k = i)
    {
        u32 n = 0, keep = OBJECT_EVENTS_COUNT, best = 0;

        group = sCtrSameCharacter[k].group;
        for (i = k; i < ARRAY_COUNT(sCtrSameCharacter) && sCtrSameCharacter[i].group == group; i++)
        {
            u8 id;

            if (sCtrSameCharacter[i].mapGroup != mapGroup || sCtrSameCharacter[i].mapNum != mapNum)
                continue;
            if (TryGetObjectEventIdByLocalIdAndMap(sCtrSameCharacter[i].localId, mapNum, mapGroup, &id))
                continue;
            // Shown, or hidden by this and so still one of them.
            if ((gObjectEvents[id].invisible && !sCtrSameHidden[id]) || n >= ARRAY_COUNT(members))
                continue;
            members[n++] = id;
        }
        if (n == 0)
            continue;
        // Which one stays: meant to be there (hide flag clear) first, then
        // the one the GBA's screen shows.
        for (j = 0; j < n; j++)
        {
            const struct ObjectEvent *obj = &gObjectEvents[members[j]];
            // Moved by its scene right now, or running off: kept, not hidden
            // in the strips only the 3DS shows halfway through its own walk
            // (Viridian Forest's Pichu, up out of the GBA's view: hns658).
            u32 score = 1 + (FlagGet(GetObjectEventFlagIdByLocalIdAndMap(obj->localId, mapNum, mapGroup)) ? 0 : 2)
                      + (CtrSame_GbaSees(obj) ? 1 : 0) + (CtrSame_Busy(members[j]) ? 4 : 0);

            if (score > best)
            {
                best = score;
                keep = members[j];
            }
        }
        for (j = 0; j < n; j++)
        {
            u8 id = members[j];
            struct ObjectEvent *obj = &gObjectEvents[id];
            bool8 meant = !FlagGet(GetObjectEventFlagIdByLocalIdAndMap(obj->localId, mapNum, mapGroup));

            // Alone, the one kept, or on the GBA's screen (which shows it
            // too): shown.
            if (n == 1 || id == keep || CtrSame_GbaSees(obj))
            {
                CtrSame_Show(id, meant);
                continue;
            }
            if (!sCtrSameHidden[id])
            {
                CtrLog_Write(CTR_LOG_GAME, "same: local %u hidden at %d,%d, local %u shown at %d,%d",
                             obj->localId, obj->currentCoords.x, obj->currentCoords.y,
                             gObjectEvents[keep].localId, gObjectEvents[keep].currentCoords.x,
                             gObjectEvents[keep].currentCoords.y);
                sCtrSameHidden[id] = TRUE;
                sCtrSameLocal[id] = obj->localId;
                obj->invisible = TRUE;
            }
        }
    }
}
#endif
