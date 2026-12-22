/* GBA compatibility compositor on PICA200. CPU work only decodes dirty tiles
 * into a texture atlas and submits geometry. All rasterization, transforms,
 * transparency, priority composition and scaling happen on the GPU. */
#include <citro2d.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "3ds_platform.h"
#include "3ds_daynight.h"
#include "3ds_gpumem.h"
#include "3ds_video.h"
#include "3ds_data.h"
#include "3ds_slot_cabinet.h"
#define ROULETTE_ART_WHEEL
#include "3ds_roulette_art.h"
#include "3ds_dex_frame.h"
#include "3ds_slot_lever.h"
#include "3ds_gamecorner.h"
#include "3ds_bottom.h"
#include "ctr_battle_layout.h"
#include "3ds_battle_hud.h"
#include "3ds_extras.h"
#include "3ds_local.h"
#include "../compat/port_prof.h"

/* A battle is on, transition and all (CtrVideo_InBattle, at the end). */
static bool sInBattle;

/* Public queue passed by libctru, never a cast of Citro3D's private context.
 * Uploads reserve worst-case split+copy entries and leave the compositor's
 * clears, postprocessing, battle layers and final transfers room to finish. */
static gxCmdQueue_s *sFrameQueue;
static unsigned sUploadCommands, sRenderReserve;
/* The room a frame's own drawing is kept (sRenderReserve); a battle and the
 * voxel world per eye take the most. */
#define RENDER_RESERVE 24u
#define RENDER_RESERVE_MOST 28u
void __real_GX_BindQueue(gxCmdQueue_s *queue);
void __wrap_GX_BindQueue(gxCmdQueue_s *queue)
{
    sFrameQueue = queue;
    __real_GX_BindQueue(queue);
}

/*
 * The GPU set to work before C3D_FrameEnd (GpuStartEarly). Citro3D runs its
 * GX queue only at FrameEnd, so the GPU waits for the whole composition and
 * the frame takes CPU + GPU: 8 + 10-15 ms in a battle with the 3D slider up
 * on an Old 3DS, a dropped frame each time. Run from a split in the frame,
 * the queue takes each later command as it is added, while the CPU records
 * the rest.
 *
 * Two things then change. What the GPU reads must be in memory when it is
 * queued, not at FrameEnd, where Citro3D flushes the linear heap: every
 * command list, copy and transfer queued meanwhile, whoever queues it -
 * Citro2D's clears, Citro3D's own splits - is preceded by a flush (the GX
 * wrappers below; the link wraps them, Makefile). And FrameEnd must not find
 * the queue running: it queues the display transfers before it sets the
 * flags its completion callback swaps the screens by, so a queue that caught
 * up in between would lose a swap. So before FrameEnd the queue is waited on
 * and stopped while idle (stopping a running one loses the count of the
 * commands still in flight, and the next wait never returns), and FrameEnd
 * starts it again as it always does. An earlier attempt (removed in
 * 63b91299e) kicked the queue without either guard.
 */
extern u32 __ctru_linear_heap, __ctru_linear_heap_size;
static bool sGpuEarly;
static float sCmdBufPeak;
static uint64_t sGpuEarlyStart;

static uint64_t sFlushTicks;
static unsigned sFlushes;

/*
 * Every data cache flush - ours, Citro3D's at FrameEnd, the voxel uploads' -
 * goes through GSPGPU_FlushDataCache, a request to the GSP service, which
 * runs on the system core and makes the same kernel call for this process.
 * The request is a round trip to the other core per flush (0.6 ms each for
 * the whole heap on an Old 3DS, three a frame with the GPU started early).
 * The kernel call made here does the same work, clean and invalidate, with
 * no service in between. Should the kernel refuse it, the service is used
 * from then on. For the whole heap the two are timed against each other over
 * the first FLUSH_TRIAL flushes of each and the faster kept, logged once.
 */
Result __real_GSPGPU_FlushDataCache(const void *adr, u32 size);
static int sFlushDirect = 1;        /* 0: the kernel refused the call */
static int sFlushChoice = -1;       /* whole heap: -1 still timing, 0 service, 1 direct */
static uint64_t sFlushTrial[2];
static unsigned sFlushTrials[2];
#define FLUSH_TRIAL 120u
#define FLUSH_LARGE (1u << 20)

static Result FlushDirect(const void *adr, u32 size)
{
    Result rc = svcFlushProcessDataCache(CUR_PROCESS_HANDLE, (u32)adr, size);

    if (R_FAILED(rc))
    {
        sFlushDirect = 0;
        CtrLog_Write(CTR_LOG_VIDEO, "cache flush: kernel call refused (%08lx), GSP service used",
                     (unsigned long)rc);
        return __real_GSPGPU_FlushDataCache(adr, size);
    }
    return rc;
}

Result __wrap_GSPGPU_FlushDataCache(const void *adr, u32 size)
{
    uint64_t start;
    Result rc;
    int way;

    if (sFlushDirect == 0)
        return __real_GSPGPU_FlushDataCache(adr, size);
    if (size < FLUSH_LARGE)
        return FlushDirect(adr, size);
    way = sFlushChoice >= 0 ? sFlushChoice : (int)((sFlushTrials[0] + sFlushTrials[1]) & 1);
    start = svcGetSystemTick();
    rc = way ? FlushDirect(adr, size) : __real_GSPGPU_FlushDataCache(adr, size);
    if (sFlushChoice < 0 && sFlushDirect != 0)
    {
        sFlushTrial[way] += svcGetSystemTick() - start;
        if (++sFlushTrials[way] >= FLUSH_TRIAL && sFlushTrials[!way] >= FLUSH_TRIAL)
        {
            float service = sFlushTrial[0] * 1000.0f / SYSCLOCK_ARM11 / sFlushTrials[0];
            float direct = sFlushTrial[1] * 1000.0f / SYSCLOCK_ARM11 / sFlushTrials[1];

            sFlushChoice = direct <= service;
            CtrLog_Write(CTR_LOG_VIDEO, "cache flush of the heap: GSP service %.3f ms, kernel call %.3f ms; "
                         "%s kept", service, direct, sFlushChoice ? "kernel call" : "GSP service");
        }
    }
    return rc;
}

static void FlushLinear(void)
{
    uint64_t start = svcGetSystemTick();

    GSPGPU_FlushDataCache((void *)__ctru_linear_heap, __ctru_linear_heap_size);
    sFlushTicks += svcGetSystemTick() - start;
    ++sFlushes;
}

/*
 * A render target made in VRAM holds whatever the VRAM held before - on
 * hardware the atlas or surface that was there last; Azahar hands out
 * zeroes. The battle's sprite slots once came out as an old atlas where the
 * info boxes should be, and a surface is only ever drawn into where it is
 * used, so each is cleared whole once, in the next frame (the targets are
 * made between frames, where no command list is open).
 *
 * Each fill is an entry of the GX queue, which holds 32 and stops the
 * console (svcBreak in gxCmdQueueAdd) at the 33rd, and one fill has two
 * units: the targets are cleared two to an entry, colour only (none of them
 * has a depth buffer), in the room the frame's drawing leaves: four
 * entries in the fullest frame, eight targets. The most made at once are
 * eight (the bottom screen, the three planes, the stereo surface and the
 * battle's scene, slots and window); the layers need no clear (LayerCreate).
 * A clear past that waits for the next frame, logged, and wipes what this
 * frame draws there: the caller forgets the scene cache then.
 */
#define MADE_CLEARS 16
static C3D_RenderTarget *sMadeClears[MADE_CLEARS];
static bool sMadeLate[MADE_CLEARS];
static unsigned sMadeClearCount;

static void ClearWhenMade(C3D_RenderTarget *target)
{
    if (target == NULL) return;
    for (unsigned i = 0; i < sMadeClearCount; ++i)
        if (sMadeClears[i] == target) return;
    if (sMadeClearCount < MADE_CLEARS)
    {
        sMadeLate[sMadeClearCount] = false;
        sMadeClears[sMadeClearCount++] = target;
    }
    else CtrLog_Write(CTR_LOG_VIDEO, "made-target clears full: one left as made");
}

/* A target released before its clear: forgotten. */
static void ClearWhenMadeForget(C3D_RenderTarget *target)
{
    for (unsigned i = 0; i < sMadeClearCount; ++i)
        if (sMadeClears[i] == target)
        {
            --sMadeClearCount;
            sMadeClears[i] = sMadeClears[sMadeClearCount];
            sMadeLate[i] = sMadeLate[sMadeClearCount];
        }
}

/* One fill unit: a target's colour buffer, whole, to zero. */
static void ClearFillUnit(const C3D_FrameBuf *frame, u32 **start, u32 **end, u16 *control)
{
    /* Bytes past 2: RGBA8 4, RGB8 3, the rest 2 (Citro3D's colorFmtSizes). */
    unsigned wide = frame->colorFmt == GPU_RB_RGBA8 ? 2 : frame->colorFmt == GPU_RB_RGB8 ? 1 : 0;

    *start = (u32 *)frame->colorBuf;
    *end = (u32 *)((u8 *)frame->colorBuf + (u32)frame->width * frame->height * (2 + wide));
    *control = (u16)(wide << 8 | 1);
}

/* Right after C3D_FrameBegin: the fills go into the queue before anything
 * the frame draws. True when one of them was made frames ago, drawn into
 * since and now wiped. */
static bool ClearsRun(void)
{
    unsigned room = 0, done = 0;
    bool late = false;

    if (sFrameQueue)
    {
        unsigned capacity = sFrameQueue->maxEntries, used = sFrameQueue->numEntries;

        room = capacity > used + RENDER_RESERVE_MOST ? capacity - used - RENDER_RESERVE_MOST : 0;
    }
    for (; done < sMadeClearCount && room; --room)
    {
        u32 *start0, *end0, *start1 = NULL, *end1 = NULL;
        u16 control0, control1 = 0;

        late |= sMadeLate[done];
        ClearFillUnit(&sMadeClears[done++]->frameBuf, &start0, &end0, &control0);
        if (done < sMadeClearCount)
        {
            late |= sMadeLate[done];
            ClearFillUnit(&sMadeClears[done++]->frameBuf, &start1, &end1, &control1);
        }
        GX_MemoryFill(start0, 0, end0, control0, start1, 0, end1, control1);
    }
    if (done < sMadeClearCount)
    {
        CtrLog_Write(CTR_LOG_VIDEO, "made-target clears: %u of %u wait for the next frame",
                     sMadeClearCount - done, sMadeClearCount);
        memmove(sMadeClears, sMadeClears + done, (sMadeClearCount - done) * sizeof(*sMadeClears));
        for (unsigned i = 0; i < sMadeClearCount - done; ++i) sMadeLate[i] = true;
    }
    sMadeClearCount -= done;
    return late;
}

Result __real_GX_ProcessCommandList(u32 *buf0a, u32 buf0s, u8 flags);
Result __wrap_GX_ProcessCommandList(u32 *buf0a, u32 buf0s, u8 flags)
{
    if (sGpuEarly) FlushLinear();
    return __real_GX_ProcessCommandList(buf0a, buf0s, flags);
}

Result __real_GX_TextureCopy(u32 *inadr, u32 indim, u32 *outadr, u32 outdim, u32 size, u32 flags);
Result __wrap_GX_TextureCopy(u32 *inadr, u32 indim, u32 *outadr, u32 outdim, u32 size, u32 flags)
{
    if (sGpuEarly) FlushLinear();
    return __real_GX_TextureCopy(inadr, indim, outadr, outdim, size, flags);
}

Result __real_GX_DisplayTransfer(u32 *inadr, u32 indim, u32 *outadr, u32 outdim, u32 flags);
Result __wrap_GX_DisplayTransfer(u32 *inadr, u32 indim, u32 *outadr, u32 outdim, u32 flags)
{
    /* Screens and render targets: VRAM the GPU wrote, nothing to flush. */
    return __real_GX_DisplayTransfer(inadr, indim, outadr, outdim, flags);
}

Result __real_GX_RequestDma(u32 *src, u32 *dst, u32 length);
Result __wrap_GX_RequestDma(u32 *src, u32 *dst, u32 length)
{
    if (sGpuEarly) FlushLinear();
    return __real_GX_RequestDma(src, dst, length);
}

/* In the frame: queue what is recorded so far and start the GPU on it. */
#ifndef CTR_GPU_EARLY
#define CTR_GPU_EARLY 1
#endif
/* Measured on an Old 3DS by turning it off every other 600 frames: the
 * voxel battle 59.8 fps with it, 48-52 without; the 2D battle no worse. */
static bool GpuEarlyThisFrame(void)
{
    return CTR_GPU_EARLY;
}

static void GpuStartEarly(void)
{
    if (!GpuEarlyThisFrame() || sGpuEarly || sFrameQueue == NULL) return;
    C2D_Flush();
    C3D_FrameSplit(0);
    FlushLinear();
    sGpuEarly = true;
    sGpuEarlyStart = svcGetSystemTick();
    gxCmdQueueRun(sFrameQueue);
}

/*
 * Before C3D_FrameEnd. A queue that has caught up is stopped - idle, so
 * safely - and FrameEnd starts it as it always does. One still busy is left
 * running and FrameEnd's commands join it (true is returned: the heap is
 * then flushed by the wrapper before the last list, and FrameEnd is told
 * not to again). Waiting for it instead cost the CPU 3-5 ms a frame on an
 * Old 3DS that it used to spend on the game while the GPU finished.
 */
static bool GpuFinishEarly(void)
{
    if (!sGpuEarly) return false;
    if (sFrameQueue->lastEntry == sFrameQueue->numEntries)
    {
        gxCmdQueueStop(sFrameQueue);
        sGpuEarly = false;
        return false;
    }
    return true;
}

bool CtrVideo_TryVoxelUpload(void)
{
    if (sFrameQueue == NULL)
        return false;
    unsigned capacity = sFrameQueue->maxEntries;
    unsigned used = sFrameQueue->numEntries;

    if (used + 2u + sRenderReserve > capacity
     || sUploadCommands + 2u + sRenderReserve > capacity)
        return false;
    sUploadCommands += 2u;
    return true;
}

unsigned CtrVideo_VoxelUploadsLeft(void)
{
    unsigned capacity, used, room;

    if (sFrameQueue == NULL)
        return 0;
    capacity = sFrameQueue->maxEntries;
    used = sFrameQueue->numEntries;
    if (used < sUploadCommands)
        used = sUploadCommands;
    room = capacity > used + sRenderReserve ? capacity - used - sRenderReserve : 0;
    return room / 2u;
}

/* The voxel overworld replaces this compositor's output while the player is
 * walking around; every other game state keeps the 2D path below. */
#ifndef CTR_VOXEL_ENABLED
#define CTR_VOXEL_ENABLED 0
#endif
#if CTR_VOXEL_ENABLED
#include "voxel/ctr_voxel.h"
#include "voxel/voxel_battle.h"
#endif

/*
 * The game lays itself out over the whole 400x240 viewport, so screen and
 * logical coordinates are the same. A background only covers the part of the
 * screen its tilemap actually spans; see DrawTextBg.
 *
 * A GBA stage (CtrVideo_SetStage) is the exception: its 240x160 picture sits
 * 1:1 at (CTR_STAGE_X, CTR_STAGE_Y) and the rest of the screen is filled around
 * it. sViewX/Y is where the GBA origin lands on the screen; everything else
 * stays in GBA coordinates, so the space around the picture is negative or
 * past 240x160.
 *
 * A centred GBA screen (CtrVideo_SetCentred) sits at the same place, but its
 * margins are not filled from the picture: only the layers that wrap on the
 * GBA (an affine map with wrap-around) and sprites reach into them, and text
 * layers stop at the edge of the 240x160 screen - except the backgrounds a
 * screen names in sCentredFills, which carry on to the edges.
 *
 * The battle scene (CtrVideo_SetBattle) sits centred across and on the bottom
 * edge, so its text box is the bottom of the top screen. The text box is
 * stretched to the whole width, and the scene above and beside it comes from
 * its own layers as the GBA would wrap them (DrawBattleBg).
 */
static int sViewX, sViewY;
/* The trade's animation as one tall picture over both screens: the bottom
 * screen has the GBA's and the 40 lines above it, the top screen the 240
 * above those (RenderTallTop). */
static bool TallPicture(void);
/*
 * Magnification of the frame being composed: a screen point is
 * (gba + view) * zoom + offset. The battle scene is composed at
 * CTR_BATTLE_ZOOM and its text box at 1 (DrawBattleTextLayer).
 */
static float sZoom = 1.0f, sOffX, sOffY;
/* Size of the surface being composed: the screen, or the battle scene's. */
static int sTargetW = CTR_GAME_WIDTH, sTargetH = CTR_GAME_HEIGHT;
/* Height of the texture behind it: scissor rows count from its far edge. */
static int sSurfaceH = 256;
/*
 * The battle scene at 1.5 is not composed at 1.5: nearest sampling at a
 * fractional scale makes GBA pixels alternately one and two screen pixels
 * wide, which shimmers on hardware as anything moves. It is composed at 2,
 * every GBA pixel an exact 2x2 block, into a surface of its own, and that
 * surface is drawn at 0.75 with bilinear filtering: every pixel the same
 * size, edges a pixel soft ("sharp bilinear"). The text box is composed
 * after it at 1:1, crisp. See RenderBattleScene.
 */
#define SCENE_ZOOM 2.0f
#define SCENE_W 1024
#define SCENE_H 256
/*
 * The voxel battle's world picture lives in the scene surface's first
 * WORLD_COLUMNS columns (RenderBattleWorld): no VRAM surface of its own,
 * which on hardware the battle found no room for in one battle of two
 * (404 KiB free in blocks under 140 KiB: "3D voxel surface not made", the
 * whole battle flat). The scenery and the slots then start past it, after
 * WORLD_GAP cleared columns: the filter at a slot's left edge reads the
 * column before it.
 */
#define WORLD_COLUMNS 400
#define WORLD_GAP 8
static int sSceneColumn;
/*
 * The GBA line the battle scene is composed down to: the top of the text box
 * frame (CTR_BATTLE_BOX_TOP), which floats a few lines lower than the GBA's
 * picture ends; below that, behind the box's margins, the scene's last line
 * is carried down (ScenePlaceFrom).
 */
#define BATTLE_SCENE_BOX_BOTTOM (112 + (int)ceilf((CTR_BATTLE_BOX_TOP - (CTR_GAME_HEIGHT - 48)) / CTR_BATTLE_ZOOM))
/* Or the whole picture, with no text box to go behind (BattleSceneBottom). */
static int BattleSceneBottom(void);
#define BATTLE_SCENE_BOTTOM BattleSceneBottom()
static C3D_Tex sSceneTex;
static C3D_RenderTarget *sScene;
static bool sSceneFailed;
static uint32_t sSceneUsedFrame, sSceneFailFrame;
/* Layers (Layers mask bits) the current composition pass leaves out. */
static unsigned sLayerExclude;
/* Screen pixels per GBA pixel that the stereo displacement is measured in. */
static float sShiftZoom = 1.0f;
#define CTR_VIEW_X sViewX
#define CTR_VIEW_Y sViewY
/* Requested by the game bridge, and what the current frame is composed as. */
static bool sStageRequested, sStage;
/* A stage whose every layer fades into the margins (CtrVideo_SetStageFaded). */
static bool sStageFadedRequested, sStageFaded;
/* A stage magnified to fit the screen (CtrVideo_SetStageZoomed). */
static bool sStageZoomedRequested, sStageZoomed;
/* This frame is one GBA picture, magnified to the screen's height (GBA view,
 * or a battle under BATTLE_GBA). */
static bool sGbaPicture;
/* hns934: the roulette's way out this frame (CtrRoulette_ExitTick). */
static uint8_t sRouletteExit;
static bool sCornerEnterBlack;
static bool sCentred;
static unsigned sCentredRequested, sCentredScreen;
static bool sBattleRequested, sBattle;
/*
 * A battle in front of the voxel world (RenderBattleWorld): this frame's
 * scenery is the world, and the layers it stands in for are left out of the
 * battle's own picture - BG3, its scenery, and while the intro slides that
 * in, the entry picture on BG1 and BG2.
 */
static bool sBattleWorld;
static unsigned sWorldLayers;
/* battle_bg.c: BG3 holds a move's background rather than the scenery.
 * battle_intro.c: the intro is sliding the scenery in. */
unsigned char CtrBattleBg_MoveBgShown(void);
/* battle_bg.c: and that background has art painted round it (import_move_bg.py). */
unsigned char CtrBattleBg_MoveArtShown(void);
/* battle_bg.c: its map repeats in every direction (Cosmic). */
unsigned char CtrBattleBg_MoveBgWraps(void);
unsigned char CtrBattleIntro_Sliding(void);
/* Visible extent in GBA coordinates. */
#define VIEW_LEFT ((int)floorf(-sOffX / sZoom) - sViewX)
#define VIEW_TOP ((int)floorf(-sOffY / sZoom) - sViewY)
#define VIEW_RIGHT ((int)ceilf((sTargetW - sOffX) / sZoom) - sViewX)
#define VIEW_BOTTOM ((int)ceilf((sTargetH - sOffY) / sZoom) - sViewY)

/*
 * Scanline scroll (CtrVideo_SetLineScroll): the eight BG scroll registers,
 * one value per line, and which of them the frame drives line by line.
 */
#define LINE_MAX 240
static uint16_t sLineScroll[8][LINE_MAX];
static unsigned sLineMask, sLineCount;

#define ATLAS_SIZE 1024
/* How far inside its tile a cell is sampled, in texels (hns944). */
#define TILE_INSET 0.03f
#define CACHE_COUNT 16384
#define HASH_COUNT 32768
/* Citro2D quads a frame. Layer cells, the bulk of them once, have their own
 * buffer (FastCells), which takes the linear memory this used to. */
#define MAX_DRAWS 12288

typedef struct
{
    uint32_t key, checked, paletteVersion;
    uint8_t bytes[64];
    uint32_t colors[8];
    /* Bumped on every upload (new bytes or new palette), never reused. */
    uint32_t serial;
    bool valid, visible;
} Tile;
static uint32_t sTileSerial;

/*
 * Tiles are cached by palette: 0-15 the BG banks, 16-31 the OBJ banks, 32 and
 * 33 the BG and OBJ palettes as one 256-colour bank, and from PAL_EXT the OBJ
 * banks past the GBA's sixteen (CtrVideo_LatchExtPalettes), whose colours
 * follow the GBA's 512 here.
 */
#define PAL_BG256 32
#define PAL_OBJ256 33
#define PAL_EXT 34
/*
 * Neighbour banks (CtrVideo_LoadNeighbourBank): the field draws the map
 * across a connection with that map's own tiles and colours when its
 * tilesets are not the current ones - which the GBA, holding one map's
 * tilesets, never had to, as it never shows more than a strip of it. Each
 * bank holds a map's 1024 BG tiles past the logical VRAM and its 13 BG
 * palettes from PAL_NB, their colours from 512 + the ext banks' here.
 */
#define PAL_NB (PAL_EXT + CTR_EXT_PALETTES)
/* The painted battle background's own palettes (CtrVideo_SetBattleArtPalettes),
 * their colours past the neighbour banks'. */
#define PAL_ART (PAL_NB + CTR_NB_BANKS * CTR_NB_PALETTES)
#define PAL_IDS (PAL_ART + CTR_ART_PALETTES)
/* The painted battle background in colours of its own, no palette (hns637,
 * CtrVideo_SetBattleDirectArt): its tiles' bytes name the picture's cells. */
#define PAL_DIRECT PAL_IDS
#define PAL_KEYS (PAL_IDS + 1)
#define ART_PALETTE_BASE (NB_PALETTE_BASE + CTR_NB_BANKS * CTR_NB_PALETTES * 16)
#define NB_PALETTE_BASE (512 + CTR_EXT_PALETTES * 16)
#define NB_VRAM_BASE 0x18000u
#define NB_BANK_BYTES 0x8000u

static uint32_t sOamAnchored[4];
static int16_t sOamAnchor[128];

void CtrVideo_ClearOamAnchors(void)
{
    memset(sOamAnchored, 0, sizeof(sOamAnchored));
}

void CtrVideo_SetOamAnchor(unsigned first, unsigned end, int y)
{
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
    {
        sOamAnchored[i >> 5] |= 1u << (i & 31);
        sOamAnchor[i] = (int16_t)y;
    }
}

/* The OAM y (8 bits) moved by whole turns of 256 to lie nearest its sprite's
 * true y: an entry of a sprite is never 128 lines from where it is anchored. */
static int OamUnwrapY(unsigned index, int y)
{
    int anchor = sOamAnchor[index];

    while (y - anchor > 128) y -= 256;
    while (anchor - y > 128) y += 256;
    return y;
}

#if CTR_VOXEL_ENABLED
static uint32_t sVoxelWeatherOam[4];
/*
 * Which sprites the voxel view draws over itself: the weather, before its
 * text layer, and then the sprites placed on the screen rather than on the
 * map (sScreenOam), which on the GBA sit over the text layer: the mon shown
 * for a field move over its banner, Fly's bird and its rider. The map's own
 * sprites are cards in the 3D scene (voxel_entities.c).
 */
enum { VOXEL_OBJ_NONE, VOXEL_OBJ_WEATHER, VOXEL_OBJ_SCREEN };
static unsigned sVoxelObjPass = VOXEL_OBJ_NONE;

void CtrVideo_ClearVoxelWeatherOam(void)
{
    memset(sVoxelWeatherOam, 0, sizeof(sVoxelWeatherOam));
}

void CtrVideo_MarkVoxelWeatherOam(unsigned first, unsigned end)
{
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        sVoxelWeatherOam[i >> 5] |= 1u << (i & 31);
}
#else
void CtrVideo_ClearVoxelWeatherOam(void) {}
void CtrVideo_MarkVoxelWeatherOam(unsigned first, unsigned end)
{
    (void)first;
    (void)end;
}
#endif

/* OAM entries of sprites placed on the screen rather than on the map. */
static uint32_t sScreenOam[4];
static uint32_t sMachineOam[4];
static uint32_t sFlyOam[4];
/* Layers' worth of depth a map sprite comes forward of its own layer by in
 * 3D (CtrVideo_MarkPopOam): a hiding spot's sparkle. */
static uint8_t sOamPop[128];
/* Sprites that take another's depth in a 3D battle: a foe's shadow, its
 * Pokemon's (CtrVideo_MarkDepthOam). The GBA line that depth is taken at
 * (BattleSpriteShift), or OAM_DEPTH_OWN for a sprite's own. */
#define OAM_DEPTH_OWN INT16_MIN
static int16_t sOamDepthLine[128] = {[0 ... 127] = OAM_DEPTH_OWN};

void CtrVideo_MarkDepthOam(unsigned first, unsigned end, int line)
{
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        sOamDepthLine[i] = (int16_t)line;
}

void CtrVideo_MarkPopOam(unsigned first, unsigned end, unsigned pop)
{
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        sOamPop[i] = (uint8_t)pop;
}

void CtrVideo_ClearScreenOam(void)
{
    memset(sOamPop, 0, sizeof(sOamPop));
    for (unsigned i = 0; i < 128; ++i) sOamDepthLine[i] = OAM_DEPTH_OWN;
    memset(sScreenOam, 0, sizeof(sScreenOam));
    memset(sMachineOam, 0, sizeof(sMachineOam));
    memset(sFlyOam, 0, sizeof(sFlyOam));
}

/* Fly's bird and its rider, on the picture around the player (Emerald 3DS v0.5.0). */
void CtrVideo_MarkFlyOam(unsigned first, unsigned end)
{
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        sFlyOam[i >> 5] |= 1u << (i & 31);
}

void CtrVideo_MarkScreenOam(unsigned first, unsigned end)
{
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        sScreenOam[i >> 5] |= 1u << (i & 31);
}

/* Screen sprites that belong to the map's picture around the player. */
void CtrVideo_MarkMachineOam(unsigned first, unsigned end)
{
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        sMachineOam[i >> 5] |= 1u << (i & 31);
}

/* OAM entries of the fog's sprites (CtrVideo_MarkFogOam). */
static uint32_t sFogOam[4];

/* Weather carried over the whole view (CtrVideo_MarkWeatherOam). */
static uint32_t sLatticeOam[4], sParticleOam[4];

void CtrVideo_ClearFogOam(void)
{
    memset(sFogOam, 0, sizeof(sFogOam));
    memset(sLatticeOam, 0, sizeof(sLatticeOam));
    memset(sParticleOam, 0, sizeof(sParticleOam));
}

void CtrVideo_MarkWeatherOam(unsigned first, unsigned end, bool lattice)
{
    uint32_t *marks = lattice ? sLatticeOam : sParticleOam;

    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        marks[i >> 5] |= 1u << (i & 31);
}

void CtrVideo_MarkFogOam(unsigned first, unsigned end)
{
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        sFogOam[i >> 5] |= 1u << (i & 31);
}

/*
 * The ext palettes (CtrVideo_LatchExtPalettes): their faded colours as the
 * game last handed them over, which are in use, and the one each OAM entry
 * is drawn with, plus one (0: attr2's own).
 */
static uint16_t sExtPltt[CTR_EXT_PALETTES * 16];
static unsigned sExtInUse;
static uint8_t sOamExt[128];
static bool sOamExtMarked;

void CtrVideo_LatchExtPalettes(const uint16_t *colors, unsigned inUse)
{
    sExtInUse = inUse & ((1u << CTR_EXT_PALETTES) - 1);
    if (sExtInUse)
        memcpy(sExtPltt, colors, sizeof(sExtPltt));
}

const uint16_t *CtrVideo_ExtPalette(unsigned index)
{
    return sExtPltt + (index % CTR_EXT_PALETTES) * 16;
}

void CtrVideo_ClearExtPaletteOam(void)
{
    if (!sOamExtMarked) return;
    memset(sOamExt, 0, sizeof(sOamExt));
    sOamExtMarked = false;
}

void CtrVideo_MarkExtPaletteOam(unsigned first, unsigned end, unsigned index)
{
    if (index >= CTR_EXT_PALETTES) return;
    if (end > 128) end = 128;
    for (unsigned i = first; i < end; ++i)
        sOamExt[i] = (uint8_t)(index + 1);
    sOamExtMarked = sOamExtMarked || first < end;
}

/* The palette bank OAM entry i is drawn with (GetTileSlot): attr2's, or the
 * ext palette it is marked with while that one is in use - a mark outlives a
 * scene that stops building OAM, the palettes do not. A 256-colour sprite has
 * the one bank. */
static unsigned ObjBank(unsigned i, unsigned attr2)
{
    unsigned ext = sOamExt[i];

    if (ext && (sExtInUse >> (ext - 1)) & 1)
        return PAL_EXT + ext - 1;
    return 16u + (attr2 >> 12);
}

/* A battle transition's sprite: on the screen, and not the weather's. */
static bool TransitionOam(unsigned i)
{
    bool screen = (sScreenOam[i >> 5] & (1u << (i & 31))) != 0;
#if CTR_VOXEL_ENABLED
    if (sVoxelWeatherOam[i >> 5] & (1u << (i & 31))) return false;
#endif
    /* hns726 (Fable 12-03 03:35): the non-voxel build's weather too. Rain
     * is a screen sprite; taken for the transition's, it was composed
     * through every window band (162 in rain: ~12.5 ms a frame, 30 fps). The
     * field's own pass already draws it, under the windows' backdrop. */
    if ((sFogOam[i >> 5] | sLatticeOam[i >> 5] | sParticleOam[i >> 5]) & (1u << (i & 31))) return false;
    return screen;
}

/* Which sprites a pass draws: all, only a transition's, or all but those. */
enum { OBJ_ALL, OBJ_TRANSITION, OBJ_FIELD };
static unsigned sObjFilter = OBJ_ALL;

static CtrVideoMemory sMemory;

const uint8_t *CtrVideo_GetBgVram(void) { return sMemory.vram; }

void CtrVideo_NotifyTilesetAnimWrite(const void *dest, unsigned bytes)
{
    CtrVideo_NotifyWrite(dest, bytes);
#if CTR_VOXEL_ENABLED
    uintptr_t base = (uintptr_t)sMemory.vram;
    uintptr_t address = (uintptr_t)dest;
    if (base == 0 || address < base || address - base >= 0x8000 || bytes == 0)
        return;
    unsigned offset = (unsigned)(address - base);
    if (bytes > 0x8000 - offset) bytes = 0x8000 - offset;
    CtrVoxel_NotifyTilesetAnimWrite(offset / 32, (offset % 32 + bytes + 31) / 32);
#else
    (void)dest;
    (void)bytes;
#endif
}
static CtrVideoStats sStats;
static C3D_Tex sAtlas, sSurface;
/* The voxel bloom's quarter-size target (VoxelBloomPrepare); absent, no bloom. */
static C3D_Tex sBloomTex;
static C3D_RenderTarget *sBloom;
static C3D_RenderTarget *sLogical, *sTop, *sTopRight;
/* The target being drawn into (SceneOn), for Scissor. */
static C3D_RenderTarget *sSceneOn;
static bool sStereo;
static Tile sTiles[CACHE_COUNT];
static uint16_t sHash[HASH_COUNT];
static uint16_t sPalette[ART_PALETTE_BASE + CTR_ART_PALETTES * 16];
static uint16_t sTexturePalette[ART_PALETTE_BASE + CTR_ART_PALETTES * 16];
/* Background colours shown transparent, a bit per colour of each BG
 * palette (KeySectionColours). */
static uint16_t sKeyed[16];
static uint8_t sMorton[64];
/* A 4bpp tile's two pixels of a byte, (x, y) and (x + 1, y) for an even x,
 * are neighbouring texels in the tiled order: written as one word. */
static uint8_t sMortonPair[32];
static bool sMortonPairs;
static C2D_ImageTint sTint;
static uint32_t sPaletteVersion[PAL_KEYS];
static uint32_t sPaletteChanges[PAL_KEYS][8];
static unsigned sUsed;

/*
 * What changed in the logical VRAM, a kilobyte at a time. The game writes VRAM
 * in many ways (copies, DMA, decompression, plain pointers), so instead of
 * hooking them all a block is compared with a copy of what it held when it
 * was last looked at: against walking every cell of every layer and comparing
 * every tile drawn with its bytes, frame after frame, when nothing changed.
 * sVramStamp[b] is the frame token (sStats.frames + 1, as Tile.checked) at
 * which block b was last seen changed; something checked at token t still
 * holds while the stamps of its blocks are <= t.
 *
 * A block is compared the first time it is asked about in a frame (SyncBlock),
 * not every block every frame: all 96 KiB were 1.5 ms a frame on an Old 3DS,
 * in every mode, and the voxel field asks about its overlay alone. Whatever
 * records a token t for some VRAM syncs its blocks at t, so a block changed
 * and changed back while nobody looked is no change to anyone.
 */
#define VRAM_BYTES 0x18000
#define VRAM_BLOCK 1024
static uint32_t sVramShadow[VRAM_BYTES / 4];
static uint32_t sVramStamp[VRAM_BYTES / VRAM_BLOCK];
/* The frame token at which each block was last compared. */
static uint32_t sVramSynced[VRAM_BYTES / VRAM_BLOCK];
/* Blocks written through an announced copy since they were last compared
 * (CtrVideo_NotifyWrite), and what changed without one, for the log. */
static uint32_t sVramAnnounced[(VRAM_BYTES / VRAM_BLOCK + 31) / 32];
static uint32_t sUnannouncedBlocks, sUnannouncedLogged;
/* The token at which a background palette last changed. */
static uint32_t sBgPaletteStamp;
/* And each of its 16 banks by itself; sBgWideStamp for what is not one bank's
 * (the neighbours' colours, the keyed section colours). */
static uint32_t sBgBankStamp[16], sBgWideStamp;
/* The BG banks tiles were asked for in since it was last cleared (bit 16: a
 * 256-colour tile, which reads them all). */
static uint32_t sBankSeen;
/*
 * A fade of some of the BG palettes only, drawn as a tint (hns619).
 *
 * The battle fades its terrain's palettes by themselves: to white and back
 * as a Pokemon is sent out or recalled, part of the way to black behind a
 * move's animation (banks 1-3; the text box's bank 0 stays). That is not a
 * fade of every palette, which UpdatePalette already draws as a tint, so the
 * colours changed: every tile of the terrain decoded again and the kept
 * scenery composed again on each step - 2.9 against 0.2 ms in the emulator,
 * the frame an Old 3DS dropped in a send-out's flash and one every few
 * frames of most moves (hns618's sweep).
 *
 * A bank faded evenly towards white or black (BankFade) is held at its
 * unfaded colours, and each layer whose tiles are all in banks faded alike
 * is drawn with that fade as its tint (Blend) - as the whole-palette fade
 * is. Which banks a layer's tiles are in is what it has drawn in this
 * battle (sLayerBanks, from GetTileSlot); a bank is held only if every layer
 * with a tile in it can be tinted whole. A tile that turns up against that
 * - a held bank on a layer not tinted, or the other way about - ends the
 * holding for a few seconds (sHoldCooldown): the real colours are back the
 * frame after. A battle only; on a New 3DS too (the tints are in the
 * scenery's picture there, never at its placing: BattleSceneCompose).
 */
/*
 * hns753 (the user's choice 20:58, Fable 19:50/20:55): the battle's closing
 * fade is the game's fast fade to black (UpdateFastPaletteFade): every
 * channel 2 lower a step, floored at 0, not a blend towards black. A bank
 * so faded k steps is held too, its fade marked FADE_SUB in sBankFadeTo and
 * drawn as "subtract 16k of 255" in the layer's texture combiner (Blend):
 * on a 5-bit surface c reads as 8c + (c >> 2), less 16k, cut to 5 bits, is
 * c - 2k, and the combiner's clamp at 0 is the game's floor. Off with
 * sdmc:/3ds/hns3ds/nofadehold.txt or tour.txt's fadehold=0.
 */
#define FADE_SUB 0xffffu
static bool sFadeSubOff;
static int sFadeSubFile = -1;
void CtrVideo_SetFadeHold(bool on) { sFadeSubOff = !on; }
/* hns760: tour.txt leakfix=0 lets BG layers' banks be noted outside a battle
 * again (the old way), for the proof. */
static bool sLayerNoteLeak;
void CtrVideo_SetLeakFix(bool on) { sLayerNoteLeak = !on; }
static uint8_t sBankFadeY[16];
static uint16_t sBankFadeTo[16];
static uint32_t sHeldBanks;
static uint8_t sLayerTintY[4];
static uint16_t sLayerTintTo[4];
/* [bg], and [4] for whatever is drawn outside a layer's walk. Bit 16: a
 * 256-colour tile. */
static uint32_t sLayerBanks[5];
/* hns762: outside a battle, the banks a layer has been seen with this frame -
 * only so that a tile's bank is looked at once a frame, as before hns760
 * (hns760-761 looked at every tile outside a battle: 50-70 ms field frames
 * with hns758's map scan). Never read by HoldUpdate. */
static uint32_t sLayerOut[5];
#define LAYER_NOTED(bg) (sBattle || sLayerNoteLeak ? sLayerBanks[bg] : sLayerOut[bg])
/* hns668 test aid: the first bank-0 tile drawn on BG3 in a battle is logged. */
static bool sBank0Logged;
/* hns758: the last bank-0 tile noted on BG3, for the refusal line. */
static struct { uint32_t frame; unsigned address; bool battle, centred; uint32_t scene; } sB0Last;
static bool sOtherLogged;   /* first bank noted outside a layer, once per battle */
static unsigned sDrawBg = 4;
static bool sTileProbe;   /* GetTileSlot from a measure, not a draw */
/* Banks are held or layers tinted this frame. */
static bool sHoldOn;
static uint32_t sHoldCooldown;
static unsigned sHeldFrames, sHoldViolations;
/* The same for the profile's segment (CtrVideo_HoldCounts). */
static uint32_t sHoldSegFrames, sHoldSegViolations;
/* The tints left out of what is being composed, for whoever places it. */
static bool sTintDefer;
/* tour.txt's textkeep=0 (CtrVideo_SetTextKeep). */
static bool sTextKeepOff;
/* Bumped when the tile cache is emptied: every slot changes meaning. */
static uint32_t sCacheGeneration;

/* Eight words at a time, one branch for all eight: memcmp's byte loop cost
 * a millisecond a frame here. */
static bool BlockDiffers(const uint32_t *a, const uint32_t *b)
{
    for (unsigned i = 0; i < VRAM_BLOCK / 4; i += 8)
        if ((a[i] ^ b[i]) | (a[i + 1] ^ b[i + 1]) | (a[i + 2] ^ b[i + 2]) | (a[i + 3] ^ b[i + 3])
            | (a[i + 4] ^ b[i + 4]) | (a[i + 5] ^ b[i + 5]) | (a[i + 6] ^ b[i + 6]) | (a[i + 7] ^ b[i + 7]))
            return true;
    return false;
}

/* A writer the contract does not cover yet: its screen and block. */
static __attribute__((noinline, cold)) void UnannouncedBlock(unsigned b)
{
    ++sUnannouncedBlocks;
    if (sUnannouncedLogged < 200)
    {
        ++sUnannouncedLogged;
        CtrLog_Write(CTR_LOG_VIDEO, "CONTRACT unannounced vram block=%u (%05x) cb2=%08lx frame=%lu total=%lu",
                     b, b * VRAM_BLOCK, (unsigned long)CtrProf_Scene(), (unsigned long)sStats.frames,
                     (unsigned long)sUnannouncedBlocks);
    }
}

/*
 * The comparison every block goes through, kept as lean as before the
 * announcements: the log out of line and the announcement read after the
 * comparison. With both inside, the function saved three more registers
 * and lost the paired loads of its loop - 0.13 ms a frame of layer work on
 * an Old 3DS (F2e run).
 */
static void SyncBlockSlow(unsigned b, uint32_t now)
{
    const uint32_t *block = (const uint32_t *)sMemory.vram + b * (VRAM_BLOCK / 4);
    uint32_t *shadow = sVramShadow + b * (VRAM_BLOCK / 4);

    sVramSynced[b] = now;
    if (BlockDiffers(block, shadow))
    {
        memcpy(shadow, block, VRAM_BLOCK);
        sVramStamp[b] = now;
        if (!(sVramAnnounced[b / 32] & (1u << (b % 32))))
            UnannouncedBlock(b);
    }
    sVramAnnounced[b / 32] &= ~(1u << (b % 32));
}

void CtrVideo_NotifyWrite(const void *dest, unsigned bytes)
{
    uintptr_t base = (uintptr_t)sMemory.vram, address = (uintptr_t)dest;

    if (base == 0 || bytes == 0 || address < base || address - base >= VRAM_BYTES)
        return;
    {
        unsigned first = (unsigned)(address - base) / VRAM_BLOCK;
        unsigned end = (unsigned)(address - base) + bytes;
        unsigned last = ((end < VRAM_BYTES ? end : VRAM_BYTES) - 1) / VRAM_BLOCK;

        for (unsigned b = first; b <= last; ++b)
            sVramAnnounced[b / 32] |= 1u << (b % 32);
    }
}

/* Block b's stamp, compared this frame if it was not yet. */
/*
 * Where the announcements are trusted (VramTrustFrame): a block nothing wrote
 * through an announced copy is taken as unchanged, without comparing it. Only
 * on the field, 2D (where the comparing was a third of the layer work) or
 * voxel, and not while one of the field effects that store into VRAM
 * directly is up.
 */
#ifndef CTR_VRAM_TRUST
#define CTR_VRAM_TRUST 1
#endif
static bool sVramTrusted;

static inline uint32_t SyncBlock(unsigned b)
{
    uint32_t now = sStats.frames + 1;

    if (sVramSynced[b] != now)
    {
        if (sVramTrusted && !((sVramAnnounced[b / 32] >> (b % 32)) & 1))
            sVramSynced[b] = now;
        else
            SyncBlockSlow(b, now);
    }
    return sVramStamp[b];
}

/*
 * Once a frame, before VRAM is read. Trusted, two blocks a frame are still
 * compared, round the whole of VRAM in under a second: a write that came by
 * no announced way is logged (CONTRACT) and shown, late but shown. Every
 * block is compared on the first trusted frame, for what changed while the
 * announcements were not trusted.
 */
#define VRAM_SWEEP_BLOCKS 2u

static void VramTrustFrame(bool trusted)
{
    static unsigned sSweep;
    uint32_t now = sStats.frames + 1;

    if (trusted && !sVramTrusted)
        for (unsigned b = 0; b < VRAM_BYTES / VRAM_BLOCK; ++b)
            SyncBlockSlow(b, now);
    sVramTrusted = trusted;
    if (!trusted)
        return;
    for (unsigned i = 0; i < VRAM_SWEEP_BLOCKS; ++i)
    {
        if (sVramSynced[sSweep] != now)
            SyncBlockSlow(sSweep, now);
        sSweep = (sSweep + 1) % (VRAM_BYTES / VRAM_BLOCK);
    }
}

static void VramSyncRange(unsigned address, unsigned bytes)
{
    if (bytes == 0 || address >= VRAM_BYTES) return;
    if (bytes > VRAM_BYTES - address) bytes = VRAM_BYTES - address;
    for (unsigned b = address / VRAM_BLOCK; b <= (address + bytes - 1) / VRAM_BLOCK; ++b)
        SyncBlock(b);
}

/* Whether VRAM [address, address + bytes) changed after token t. */
static bool VramChangedAfter(unsigned address, unsigned bytes, uint32_t t)
{
    unsigned last;

    if (bytes == 0) return false;
    if (address >= VRAM_BYTES) return true;
    if (bytes > VRAM_BYTES - address) bytes = VRAM_BYTES - address;
    last = (address + bytes - 1) / VRAM_BLOCK;
    for (unsigned b = address / VRAM_BLOCK; b <= last; ++b)
        if (SyncBlock(b) > t) return true;
    return false;
}
static bool sC3d, sC2d;
static uint64_t sFpsStart;
static unsigned sFpsFrames;
static uint32_t sReported;

/*
 * Current clip rectangle. With windows enabled the frame is composed as a
 * partition of rectangles and every layer is visited once per rectangle, so
 * geometry outside the current one must not be submitted at all: the scissor
 * would discard it after paying for it, which is what pushed a windowed
 * overworld frame to three times the draw calls it needs.
 */
static int sClipX0, sClipY0, sClipX1 = CTR_GAME_WIDTH, sClipY1 = CTR_GAME_HEIGHT;

static void ClipToView(void)
{
    sClipX0 = VIEW_LEFT;
    sClipY0 = VIEW_TOP;
    sClipX1 = VIEW_RIGHT;
    sClipY1 = VIEW_BOTTOM;
    /*
     * hns906: the slot machine and the roulette are drawn inside Cornsmut's
     * cabinet and table frames, which cover everything round the 240x160
     * picture: the layers are no longer composed out there to be covered.
     * The roulette's turning wheel is an affine layer repeated across the
     * margins, 3,200 quads a frame, 15 ms of the Old 3DS XL's 20: 29 fps.
     */
    if (sCentred && !sStageZoomed && !sGbaPicture
     && (sCentredScreen == CTR_CENTRED_ROULETTE || sCentredScreen == CTR_CENTRED_SLOTS))
    {
        if (sClipX0 < 0) sClipX0 = 0;
        if (sClipY0 < 0) sClipY0 = 0;
        if (sClipX1 > 240) sClipX1 = 240;
        if (sClipY1 > 160) sClipY1 = 160;
    }
}

/* Per-frame time in the layer walk and in the sprites, reported with fps. */
static uint64_t sBgTicks, sObjTicks;

/*
 * Stereoscopic depth. The GBA already orders everything by priority, 0 nearest
 * and 3 furthest, so that is the depth scale: priority 3 stays at the screen
 * plane and the rest come forward, which puts interface windows in front of
 * the map and the sprites between the two.
 *
 * The frame is composed once per eye with each layer displaced by whole
 * pixels; a fractional displacement would resample the very pixel grid this
 * renderer exists to preserve. At the widest slider setting the nearest layer
 * separates by CTR_STEREO_PIXELS in each eye.
 */
#define CTR_STEREO_PIXELS 1.0f

/*
 * Stereoscopy of the voxel world (RenderVoxel): the world drawn once per eye
 * from its own camera (CtrVoxel_Draw, eye 0 and 1). The second pass costs
 * the GPU the world's fill again, which an Old 3DS does not have in a frame
 * (an earlier attempt ran at 40-45 fps there), so OPTIONS' 3D WORLD on AUTO
 * leaves the world flat on one, slider or not, and takes the slider on a New
 * 3DS (sVoxelStereo, set at start-up; -DCTR_VOXEL_STEREO=1 or =0 forces
 * AUTO either way). ON and OFF decide outright. 3D DEPTH scales the slider.
 */
#if CTR_VOXEL_ENABLED
static bool sVoxelStereo;

static bool VoxelStereoWanted(void)
{
    int mode = CtrSettings_GetInt("voxel_stereo", 0);

    return mode == 1 || (mode == 0 && sVoxelStereo);
}

/* The slider as the voxel world takes it: scaled by OPTIONS' 3D DEPTH. */
static float VoxelStereoSlider(float slider)
{
    static const float depths[] = {0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f};
    int depth = CtrSettings_GetInt("voxel_depth", 3);

    if (depth < 0 || depth >= (int)(sizeof(depths) / sizeof(depths[0]))) depth = 3;
    return slider * depths[depth];
}
#endif

/* Displacement per depth unit for the eye being composed, and the resulting
 * displacement of the layer being drawn, both in whole screen pixels. */
static float sParallax, sLayerShift;
/* The 3D battle (RenderBattleStereo): sprites at their own depths, and the
 * tiles each background drew in the last composition. */
static bool sSpriteDepth;
static unsigned sBgDrawn[4];
static unsigned sStereoSplit[2];
/* Why a 3D battle frame was composed whole per eye: a sprite blending, one in
 * mosaic, a background in front of a sprite, no room for the slots. */
static unsigned sStereoWhy[4];
/* The same, for this frame alone (CTR_FLAT_*, the frame profiler's record). */
static uint8_t sFrameFlat;
/* Diagnostic: which kind of blend (BlendWhy). */
static unsigned sBlendWhy[6];
static void StereoWhy(unsigned why)
{
    ++sStereoWhy[why];
    sFrameFlat |= 1u << why;
}
static float BattleSpriteShift(int centre);
static void SceneOn(C3D_RenderTarget *target);
static float BattleSceneryShift(void);
static bool sObjMaskOn;
/* The OBJ window's own composition (ObjWindowCompose): its sprites as a
 * mask, then the layers it shows over that mask. */
enum { OBJWIN_NONE, OBJWIN_MASK, OBJWIN_LAYERS };
static unsigned sObjWinPass;
/* The battle's BG0 drew something above its text box (DrawBattleText). */
static bool sTextAbove;
static uint32_t sObjMask[4];
/*
 * The Wireless Adapter's status indicator: link_rfu puts it in OAM entry 125
 * itself, at the GBA screen's top right. In the 2D battle (RenderEye) it is
 * left out of the scene and drawn over the finished picture
 * (BattleIndicatorCompose): the lines above the scene's surface are filled
 * from its top rows, repeated, and its top rows came out again there as a
 * stray line. The 3D battle's surface has no sprites in it.
 */
#define WIRELESS_INDICATOR_OAM 125
static bool sObjIndicatorPass, sIndicatorApartHere;
static bool WirelessIndicatorApart(void);
/* Fixed horizontal placement of every layer, on top of the depth parallax.
 * Zero for the 2D compositor, which reproduces the GBA frame as it is. */
static float sLayerOrigin;

/*
 * The text layer is a 32-column tilemap, so it only addresses the left 256px
 * of the 400px viewport, and widening it does not fit in background VRAM (see
 * the note on sStandardTextBox_WindowTemplates in src/menu.c). That is a
 * limit on where the *game* can put a window, not on where this compositor can
 * draw one: on the field BG0 carries nothing but windows, so it is drawn moved
 * to where it belongs. The standard text box spans x=16..232 within the band,
 * so its centre reaches the middle of the viewport at +76. The voxel overlay
 * does the same (ComposeVoxelOverlay); sFieldUi asks for it in the 2D field.
 */
#define CTR_FIELD_UI_SHIFT 76.0f
static bool sFieldUi;
/*
 * hns727 (the user 12-03 04:37, Fable 04:50/04:55): on the field, with
 * DYNAMIC WEATHER on, the fog lies over every field layer and sprite (the GBA
 * draws it under the top layer, priority 2: tree tops, parts of houses and
 * raised ground stayed sharp in squares). Drawn after priority 1's sprites,
 * under BG0's text and boxes. settings.txt fog_over_all=0 gives the GBA's
 * order back, to compare.
 */
static bool sFogOverAll, sFogLatePass;
/*
 * hns728: Flash used in fog (fldeff_flash.c, DYNAMIC WEATHER on) thins the
 * fog round the player: the lattice's tiles in rings by their distance from
 * him, each ring at its own strength (sFogThin, read by Blend), easing in
 * over half a second.
 */
static struct { bool on; int x, y; float amount; } sFogClear;
static float sFogThin = 1.0f;
#define FOG_CLEAR_RINGS 4
static const float sFogRingRadius[FOG_CLEAR_RINGS - 1] = {36.0f, 52.0f, 68.0f};
static const float sFogRingStrength[FOG_CLEAR_RINGS] = {0.25f, 0.45f, 0.7f, 1.0f};

void CtrVideo_SetFogClear(bool on, int x, int y)
{
    if (!on) { sFogClear.on = false; sFogClear.amount = 0.0f; return; }
    sFogClear.on = true;
    sFogClear.x = x;
    sFogClear.y = y;
    if (sFogClear.amount < 1.0f) sFogClear.amount += 1.0f / 30.0f;
    if (sFogClear.amount > 1.0f) sFogClear.amount = 1.0f;
}

/* Which ring a fog tile at (x, y) (its top left, sprite coordinates) is in. */
static unsigned FogRing(int x, int y)
{
    float dx = (float)(x + 4 - sFogClear.x), dy = (float)(y + 4 - sFogClear.y);
    float d2 = dx * dx + dy * dy;

    for (unsigned ring = 0; ring < FOG_CLEAR_RINGS - 1; ++ring)
        if (d2 < sFogRingRadius[ring] * sFogRingRadius[ring])
            return ring;
    return FOG_CLEAR_RINGS - 1;
}
/*
 * The banner of a field move (src/field_effect.c, the mon shown for Surf, Cut,
 * Fly...) is BG0 too, but a pattern of streaks meant to wrap across the whole
 * screen as on the GBA, not a window: while it is up BG0 is drawn over the
 * full width and not moved to the text band.
 */
static bool sFieldBanner;
/* The columns of the screen the banner is shown in. The indoor banner slides
 * on by filling its 32-column map two columns a frame at the screen's left
 * edge as the layer moves right, and off by clearing them there: 240 pixels
 * of screen never show the map twice. 400 do, and the banner came on (and
 * went off) in two pieces with a gap between them. field_effect.c fills the
 * map at once and gives the span the banner has reached instead. */
static int sFieldBannerX0, sFieldBannerX1 = CTR_GAME_WIDTH;

void CtrVideo_SetFieldBanner(bool banner)
{
    sFieldBanner = banner;
    sFieldBannerX0 = 0;
    sFieldBannerX1 = CTR_GAME_WIDTH;
}

void CtrVideo_SetFieldBannerSpan(int x0, int x1)
{
    sFieldBannerX0 = x0 < 0 ? 0 : x0;
    sFieldBannerX1 = x1 > (int)CTR_GAME_WIDTH ? (int)CTR_GAME_WIDTH : x1;
}
/* The 2D field this frame: its text backgrounds are drawn from layer
 * textures kept up to date cell by cell (LayerRenderCells). */
static bool sFieldLayers;

/*
 * Composing the whole frame twice costs twice the CPU, which is a frame an Old
 * 3DS does not have. Instead each depth plane is composed once into its own
 * surface and the two eyes are then four textured quads each: the layer walk,
 * which is where the time goes, runs once per frame however many eyes there
 * are.
 *
 * A layer that blends with what is underneath it needs that underneath in its
 * own surface: its plane is given the picture behind it, colour only, before
 * its layers are drawn (RenderBands). The last plane holds every remaining
 * priority.
 */
/*
 * Three planes rather than one per priority: each one costs a surface to clear
 * and a textured quad per eye, and the overworld has no frame to spare for a
 * fourth. The two furthest priorities share the last plane, which still leaves
 * the interface, the near layer and the background at three depths.
 */
#define CTR_PRIORITIES 4
#define CTR_BANDS 3
static C3D_Tex sBandTex[CTR_BANDS];
static C3D_RenderTarget *sBand[CTR_BANDS];
/* How many of them exist: two when the third gave its VRAM to a layer. */
static unsigned sBandCount;
static bool sBandsFailed;
/* A failed allocation is tried again this many frames later, not never: the
 * VRAM it needs may have been in use by the overworld only for a while. */
#define CTR_BANDS_RETRY_FRAMES 300u
static uint32_t sBandsRetryFrame;
/* Whether each plane drew anything; an empty one is not worth a quad. */
static bool sBandUsed[CTR_BANDS];
/* Depth planes the last frame used, 0 when it was composed per eye. */
static unsigned sPlanes;
/*
 * What the current composition pass may draw, by depth slot: bit 2p is the
 * sprites of priority p, bit 2p+1 its backgrounds - front to back in that
 * order, as the GBA stacks them.
 */
#define SLOTS_ALL 255u
#define SLOT_OBJ(p) (1u << ((p) * 2))
#define SLOT_BG(p) (2u << ((p) * 2))
static unsigned sPriorityMask = SLOTS_ALL;

/*
 * Last blend configuration submitted. Reset whenever something else may have
 * changed the GPU state, which is once per eye pass.
 */
static unsigned sBlendKey = ~0u;
static void BlendForget(void) { sBlendKey = ~0u; }

/*
 * The 2D compositor draws everything at depth 0, in submission order, so a
 * depth test can only ever pass. Citro2D still enables one (GEQUAL, writing
 * depth): every pixel of every layer read and wrote the 16-bit depth of the
 * logical surface and of the screens - a third more memory traffic per pixel
 * for nothing, and the 3D slider's planes multiply the pixels. Off, the
 * picture is the same.
 */
static void Flat2D(void)
{
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
}

/* C2D_TargetClear without the depth buffer, which the 2D frame never reads. */
static void ColourClear(C3D_RenderTarget *target, uint32_t color)
{
    C2D_Flush();
    C3D_FrameSplit(0);
    C3D_RenderTargetClear(target, C3D_CLEAR_COLOR, __builtin_bswap32(color), 0);
}

/*
 * A battle transition's frame, line by line (CtrVideo_SetLineRegisters): the
 * registers each of its 160 lines shows, and while a band of those lines is
 * composed, that band's values in place of the registers (Reg).
 */
static bool sTransitionRequested, sTransition;
/* Composing the transition's own picture: GBA geometry (RenderTransition). */
static bool sTransitionCompose;
/* Its BG0 comes from the layer texture and it has no sprites: the bands need
 * no scissor and go to the GPU as one batch (TransitionCompose, hns615). */
static bool sTransitionQuads;
static const uint16_t (*sLineRegs)[CTR_LINE_REGS];
static const uint16_t *sRegLine;

static unsigned Reg(unsigned offset)
{
    if (sCentredScreen == CTR_CENTRED_POKEDEX_CAUGHT && offset >= 0x18 && offset <= 0x1e)
        return 0;
    if (sRegLine && offset - CTR_LINE_REG_FIRST < CTR_LINE_REGS * 2)
        return sRegLine[(offset - CTR_LINE_REG_FIRST) / 2];
    return sMemory.regs[offset / 2];
}
static unsigned Min(unsigned a, unsigned b) { return a < b ? a : b; }

static void Error(unsigned bit, const char *reason)
{
    if (!(sReported & (1u << bit)))
    {
        sReported |= 1u << bit;
        ++sStats.errors;
        CtrLog_Write(CTR_LOG_ERROR, "VIDEO: %s", reason);
    }
}

static unsigned Read16(unsigned offset)
{
    if (offset >= 0x10000)
    {
        Error(0, "BG tilemap outside BG VRAM");
        return 0;
    }
    return sMemory.vram[offset] | (sMemory.vram[offset + 1] << 8);
}

/*
 * A palette fade as a tint. The game fades by rewriting every colour each
 * frame (BlendPalette, src/util.c), and every colour of a layer texture
 * changing is every cell of it redrawn: the intro's four 256x512 layers,
 * 8192 tiles decoded and drawn a frame, 30 ms on an Old 3DS for as long as a
 * fade lasts. When the backgrounds' palette is exactly the unfaded one faded
 * towards one colour - black, white, the grey a battle transition flashes
 * (BlendPalettes towards RGB(11, 11, 11)) - the tiles keep the unfaded
 * colours and the fade is
 * drawn as a tint on the layers (Blend, LayerBrightness), which costs
 * nothing. Only an exact match counts, so any other palette effect is drawn
 * as before. Sprites keep the faded colours: they are a few tiles.
 */
extern uint16_t gPlttBufferUnfaded[];
unsigned CtrPalette_WhiteFadeLevel(void);
static float sPaletteFade;
/* The colour it fades towards, GBA BGR555. */
static uint16_t sPaletteFadeColor;
/* Set while a layer texture is drawn: it holds the unfaded colours. */
static bool sInLayerTexture;

static uint16_t FadeColor(unsigned color, unsigned to, unsigned y)
{
    int r = color & 31, g = (color >> 5) & 31, b = (color >> 10) & 31;
    int tr = to & 31, tg = (to >> 5) & 31, tb = (to >> 10) & 31;

    r += ((tr - r) * (int)y) >> 4;
    g += ((tg - g) * (int)y) >> 4;
    b += ((tb - b) * (int)y) >> 4;
    return (uint16_t)(r | g << 5 | b << 10);
}

/*
 * The value (0-31) one channel of every background colour is faded towards
 * by y, or -1. Tried value by value: a wrong one fails on the first colours,
 * so this is cheap unless it matches.
 */
static int FadeChannelTarget(const uint16_t *now, const uint16_t *unfaded, unsigned shift, unsigned y)
{
    for (int to = 0; to < 32; ++to)
    {
        unsigned i = 0;

        for (; i < 256; ++i)
        {
            int u = (unfaded[i] >> shift) & 31, f = (now[i] >> shift) & 31;
            if (u + (((to - u) * (int)y) >> 4) != f) break;
        }
        if (i == 256) return to;
    }
    return -1;
}

/* The coefficient (1-16) the background colours are faded by, or 0. */
/* hns756: a time-of-day fade's base (src/palette.c), or NULL. */
const uint16_t *CtrPalette_TimeFadeBase(void);

static unsigned DetectPaletteFade(uint16_t *color)
{
    const uint16_t *now = sMemory.palette, *unfaded = CtrPalette_TimeFadeBase() ? CtrPalette_TimeFadeBase() : gPlttBufferUnfaded;

    if (!memcmp(now, unfaded, 512)) return 0;
    for (unsigned w = 0; w < 2; ++w)
        for (unsigned y = 1; y <= 16; ++y)
        {
            unsigned i = 0;

            while (i < 256 && FadeColor(unfaded[i], w ? 0x7fff : 0, y) == (now[i] & 0x7fff)) ++i;
            if (i == 256)
            {
                *color = w ? 0x7fff : 0;
                return y;
            }
        }
    /* Any other colour, channel by channel: the transitions' grey flash. */
    for (unsigned y = 1; y <= 16; ++y)
    {
        int r = FadeChannelTarget(now, unfaded, 0, y), g, b;

        if (r < 0 || (g = FadeChannelTarget(now, unfaded, 5, y)) < 0
            || (b = FadeChannelTarget(now, unfaded, 10, y)) < 0)
            continue;
        *color = (uint16_t)(r | g << 5 | b << 10);
        return y;
    }
    return 0;
}

static unsigned NbLoadedCount(void);

/*
 * hns778 (Fable 12-07 15:30): a move's flash blends the BG colours towards
 * one colour that is neither black nor white ((12, 24, 30) in all 35 steps
 * the Old 3DS XL logged), so its banks were never held: the painted
 * picture's 826 cells were decoded again at every step (~26 ms a step on
 * the console). For such a bank, each channel's possible targets (a bit per
 * value 0-31): at small y several fit, and a layer's banks agree when their
 * sets meet (HoldUpdate). noflashhold.txt turns it off.
 */
static uint32_t sBankAnyMask[16][3];
static bool sBankAny[16];
static unsigned sAnyHeldFrames;

static bool sFlashHoldTourOff;
void CtrVideo_SetFlashHold(bool on) { sFlashHoldTourOff = !on; }

static bool FlashHoldOff(void)
{
    static int off = -1;

    if (sFlashHoldTourOff) return true;
    if (off < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/noflashhold.txt", "rb");

        off = f != NULL;
        if (f) fclose(f);
        if (off) CtrLog_Write(CTR_LOG_VIDEO, "noflashhold.txt: a flash towards another colour is not held");
    }
    return off > 0;
}

/* The set of values C (bit C) with u + (((C - u) * y) >> 4) == now for
 * every colour of the bank, one channel. */
static uint32_t BankChannelTargets(const uint16_t *now, const uint16_t *unfaded, unsigned shift, unsigned y)
{
    uint32_t set = 0xffffffffu;

    for (unsigned i = 0; i < 16 && set; ++i)
    {
        int u = (unfaded[i] >> shift) & 31, f = (now[i] >> shift) & 31;
        uint32_t fits = 0;

        for (int c = 0; c < 32; ++c)
            if (u + (((c - u) * (int)y) >> 4) == f) fits |= 1u << c;
        set &= fits;
    }
    return set;
}

static unsigned LowestBit(uint32_t set)
{
    unsigned c = 0;

    while (!(set & (1u << c))) ++c;
    return c;
}

/* How BG bank `bank` stands to its unfaded colours: 0 the same, 1-16 faded
 * that far towards *color (white or black), -1 anything else. */
static int BankFade(unsigned bank, uint16_t *color)
{
    const uint16_t *now = sMemory.palette + bank * 16, *unfaded = gPlttBufferUnfaded + bank * 16;

    sBankAny[bank] = false;
    if (!memcmp(now, unfaded, 32)) return 0;
    if (sFadeSubFile < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/nofadehold.txt", "rb");

        sFadeSubFile = f != NULL;
        if (f) fclose(f);
        if (sFadeSubFile) CtrLog_Write(CTR_LOG_VIDEO, "nofadehold.txt: the closing fade not held");
    }
    for (unsigned w = 0; w < 2; ++w)
        for (unsigned y = 1; y <= 16; ++y)
        {
            unsigned i = 0;

            /* hns753: a bank gone wholly black is the fast fade's too, by
             * the steps it took (below); the layer's other banks decide. */
            if (!w && y == 16 && !sFadeSubOff && sFadeSubFile == 0) break;
            while (i < 16 && FadeColor(unfaded[i], w ? 0x7fff : 0, y) == (now[i] & 0x7fff)) ++i;
            if (i == 16) { *color = w ? 0x7fff : 0; return (int)y; }
        }
    if (sFadeSubOff || sFadeSubFile) goto anyColour;
    /* hns753: the fast fade's k steps, 2k off every channel, floored. */
    for (int k = 1; k < 16; ++k)
    {
        unsigned i = 0;

        for (; i < 16; ++i)
        {
            unsigned u = unfaded[i], c = now[i] & 0x7fff, want = 0;

            for (unsigned shift = 0; shift < 15; shift += 5)
            {
                int v = (int)((u >> shift) & 31) - 2 * k;

                want |= (unsigned)(v < 0 ? 0 : v) << shift;
            }
            if (want != c) break;
        }
        if (i == 16) { *color = FADE_SUB; return k; }
    }
anyColour:
    /* hns778: towards any one colour, channel by channel. */
    if (!FlashHoldOff())
        for (unsigned y = 1; y <= 16; ++y)
        {
            uint32_t r = BankChannelTargets(now, unfaded, 0, y), g, b;

            if (!r || !(g = BankChannelTargets(now, unfaded, 5, y)) || !(b = BankChannelTargets(now, unfaded, 10, y)))
                continue;
            sBankAny[bank] = true;
            sBankAnyMask[bank][0] = r;
            sBankAnyMask[bank][1] = g;
            sBankAnyMask[bank][2] = b;
            *color = (uint16_t)(LowestBit(r) | LowestBit(g) << 5 | LowestBit(b) << 10);
            return (int)y;
        }
    return -1;
}

/*
 * Which banks are held this frame and which layers tinted (see sHeldBanks).
 * `fade`: every palette is fading together, which is the tint already.
 */
/* hns667 test aid: why banks 1-3, faded, were not held (a few dozen lines a
 * battle). Each bank's BankFade as one character (. same, 1-9a-g that far,
 * x other); layers' banks as HoldUpdate saw them; `why` the early return. */
static void HoldRefusedLog(const char *why, const bool *mixed)
{
    static unsigned logged;
    static uint32_t battleFrame;
    char fades[17];

    if (!sBattle) { logged = 0; return; }
    if (!CtrLog_DebugMarker()) return;
    if (sStats.frames - battleFrame > 600) logged = 0;
    battleFrame = sStats.frames;
    if (logged >= 30) return;
    for (unsigned bank = 0; bank < 16; ++bank)
    {
        uint16_t to;
        int y = BankFade(bank, &to);

        fades[bank] = y < 0 ? 'x' : !y ? '.' : "0123456789abcdefg"[y];
    }
    fades[16] = 0;
    if (fades[1] == '.' && fades[2] == '.' && fades[3] == '.') return;
    ++logged;
    CtrLog_Write(CTR_LOG_VIDEO, "hold refused f=%lu (%s) fades %s layers %05lx %05lx %05lx %05lx other %05lx mixed %u%u%u%u",
                 (unsigned long)sStats.frames, why, fades, (unsigned long)sLayerBanks[0], (unsigned long)sLayerBanks[1],
                 (unsigned long)sLayerBanks[2], (unsigned long)sLayerBanks[3], (unsigned long)sLayerBanks[4],
                 mixed ? mixed[0] : 9, mixed ? mixed[1] : 9, mixed ? mixed[2] : 9, mixed ? mixed[3] : 9);
}

/* hns753: every colour of BG bank `bank` is black now. */
static bool BankBlack(unsigned bank)
{
    for (unsigned i = 0; i < 16; ++i)
        if (sMemory.palette[bank * 16 + i] & 0x7fff) return false;
    return true;
}

static void HoldUpdate(unsigned fade)
{
    bool mixed[4] = {false, false, false, false}, anyHeld = false;
    uint32_t not = 1u | sLayerBanks[4];
    unsigned effect = (Reg(0x50) >> 6) & 3;

    /* BankFade's answers, by the colours it was asked about. */
    static uint16_t askedNow[256], askedUnfaded[256], askedTo[16];
    static int8_t askedY[16];
    static bool asked, askedAny[16];
    static uint32_t askedMask[16][3];
    uint32_t layerMask[4][3];

    sHeldBanks = 0;
    sHoldOn = false;
    memset(sLayerTintY, 0, sizeof(sLayerTintY));
    memset(sBankFadeY, 0, sizeof(sBankFadeY));
    if (!sBattle)
    {
        memset(sLayerBanks, 0, sizeof(sLayerBanks));
        memset(sLayerOut, 0, sizeof(sLayerOut));
        sBank0Logged = false;
        sOtherLogged = false;
        return;
    }
    /* Not under a brightness effect: that is the layer's tint then (Blend),
     * and the two together are not one. */
    /* A New 3DS too: since hns637 the terrain is a full-colour picture,
     * every cell of it decoded again on each step of a fade - by the logs of
     * hns665 and hns666, the lone missed frames of a battle (not measured
     * frame by frame). */
    if (fade || sTextKeepOff || sStats.frames < sHoldCooldown
        || (effect >= 2 && (Reg(0x50) & 15)) || !memcmp(sMemory.palette, gPlttBufferUnfaded, 512))
    {
        if (!fade && !sTextKeepOff && memcmp(sMemory.palette, gPlttBufferUnfaded, 512))
            HoldRefusedLog(sStats.frames < sHoldCooldown ? "cooldown" : "brightness effect", NULL);
        return;
    }
    for (unsigned bank = 0; bank < 16; ++bank)
    {
        int y;

        if (!asked || memcmp(askedNow + bank * 16, sMemory.palette + bank * 16, 32)
            || memcmp(askedUnfaded + bank * 16, gPlttBufferUnfaded + bank * 16, 32))
        {
            memcpy(askedNow + bank * 16, sMemory.palette + bank * 16, 32);
            memcpy(askedUnfaded + bank * 16, gPlttBufferUnfaded + bank * 16, 32);
            askedY[bank] = (int8_t)BankFade(bank, &askedTo[bank]);
            askedAny[bank] = sBankAny[bank];
            memcpy(askedMask[bank], sBankAnyMask[bank], sizeof(askedMask[bank]));
        }
        y = askedY[bank];
        sBankFadeTo[bank] = askedTo[bank];

        /* Faded some other way: as it is, and so is every layer with it. */
        if (y < 0) not |= 1u << bank;
        else sBankFadeY[bank] = (uint8_t)y;
    }
    /* hns753: the text box's bank 0 goes down with the rest in the fast
     * fade; held then like any other. */
    if (sBankFadeY[0] && sBankFadeTo[0] == FADE_SUB && !(sLayerBanks[4] & 1u)) not &= ~1u;
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        uint32_t banks = sLayerBanks[bg];
        int first = -1;

        if (banks & 0x10000u) { mixed[bg] = true; not |= 0xffffu; continue; }
        for (unsigned bank = 0; bank < 16; ++bank)
        {
            if (!(banks & (1u << bank))) continue;
            if (first < 0)
            {
                first = (int)bank;
                memcpy(layerMask[bg], askedMask[bank], sizeof(layerMask[bg]));
            }
            else if (askedAny[bank] && askedAny[first] && sBankFadeY[bank] == sBankFadeY[first])
            {
                /* hns778: the same blend when every channel's targets meet. */
                for (unsigned ch = 0; ch < 3; ++ch) layerMask[bg][ch] &= askedMask[bank][ch];
                if (!layerMask[bg][0] || !layerMask[bg][1] || !layerMask[bg][2]) mixed[bg] = true;
            }
            else if (sBankFadeTo[bank] == FADE_SUB && sBankFadeTo[first] == FADE_SUB
                     && sBankFadeY[bank] && sBankFadeY[first])
            {
                /* hns753: the fast fade's banks: the same steps, or a bank
                 * already black (fewer steps took it there) - any more
                 * leave it black. The layer goes by the most. */
                unsigned a = sBankFadeY[bank], b = sBankFadeY[first];

                if (a != b && !(a < b ? BankBlack(bank) : BankBlack((unsigned)first))) mixed[bg] = true;
                else if (a > b) first = (int)bank;
            }
            else if (sBankFadeY[bank] != sBankFadeY[first]
                     || (sBankFadeY[bank] && sBankFadeTo[bank] != sBankFadeTo[first]))
                mixed[bg] = true;
        }
        if (first < 0 || !sBankFadeY[first]) mixed[bg] = true;
        if (mixed[bg]) not |= banks;
    }
    {
        /* hns758: BG3 kept from its hold by bank 0 while its other banks
         * fade - said every time it starts (HoldRefusedLog's cap had used
         * itself up earlier in the battle). */
        static uint32_t lastAt;
        bool b0 = (sLayerBanks[3] & 1u) && !sBankFadeY[0] && sBankFadeY[2];

        if (b0 && sStats.frames - lastAt > 8)
            CtrLog_Write(CTR_LOG_VIDEO, "hold refused f=%lu: BG3 has bank 0 (banks %05lx, bank 2 fade %u); its bank-0 tile "
                         "noted f=%lu address %05x, %s, %s, scene %08lx",
                         (unsigned long)sStats.frames, (unsigned long)sLayerBanks[3], sBankFadeY[2],
                         (unsigned long)sB0Last.frame, sB0Last.address, sB0Last.battle ? "in the battle" : "not in a battle",
                         sB0Last.centred ? "centred" : "not centred", (unsigned long)sB0Last.scene);
        if (b0) lastAt = sStats.frames;
    }
    for (bool again = true; again; )
    {
        again = false;
        for (unsigned bg = 0; bg < 4; ++bg)
            if (!mixed[bg] && (sLayerBanks[bg] & not))
            {
                mixed[bg] = true;
                not |= sLayerBanks[bg];
                again = true;
            }
    }
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        unsigned bank = 0;

        if (mixed[bg]) continue;
        while (!(sLayerBanks[bg] & (1u << bank))) ++bank;
        /* hns753: the fast fade's layer by its most steps (BankBlack). */
        if (sBankFadeTo[bank] == FADE_SUB)
            for (unsigned b = bank + 1; b < 16; ++b)
                if ((sLayerBanks[bg] & (1u << b)) && sBankFadeY[b] > sBankFadeY[bank]) bank = b;
        sHeldBanks |= sLayerBanks[bg] & 0xffffu;
        sLayerTintY[bg] = sBankFadeY[bank];
        sLayerTintTo[bg] = sBankFadeTo[bank];
        /* hns778: one colour for the layer, from its banks' common targets. */
        if (askedAny[bank] && sLayerTintY[bg])
        {
            sLayerTintTo[bg] = (uint16_t)(LowestBit(layerMask[bg][0]) | LowestBit(layerMask[bg][1]) << 5
                                          | LowestBit(layerMask[bg][2]) << 10);
            anyHeld = true;
        }
    }
    asked = true;
    if (!(sHeldBanks & 4u)) HoldRefusedLog("layers", mixed);
    {
        static uint32_t loggedAt;
        bool sub = false;

        for (unsigned bg = 0; bg < 4; ++bg) sub |= sLayerTintY[bg] && sLayerTintTo[bg] == FADE_SUB;
        if (sub && sStats.frames - loggedAt > 120)
            CtrLog_Write(CTR_LOG_VIDEO, "closing fade held (f=%lu): layers %u%u%u%u step %u, banks %04lx, neighbour banks loaded %u",
                         (unsigned long)sStats.frames, sLayerTintTo[0] == FADE_SUB && sLayerTintY[0] ? 1 : 0,
                         sLayerTintTo[1] == FADE_SUB && sLayerTintY[1] ? 1 : 0, sLayerTintTo[2] == FADE_SUB && sLayerTintY[2] ? 1 : 0,
                         sLayerTintTo[3] == FADE_SUB && sLayerTintY[3] ? 1 : 0, sBankFadeY[3], (unsigned long)sHeldBanks,
                         NbLoadedCount());
        if (sub) loggedAt = sStats.frames;
    }
    sHoldOn = sHeldBanks != 0;
    if (sHeldBanks) ++sHeldFrames, ++sHoldSegFrames;
    if (anyHeld && sHeldBanks) ++sAnyHeldFrames;
}

/*
 * Neighbour banks' colours. A map's BG colours reach the screen changed from
 * its tilesets' - the time of day, the weather, a flash - and the neighbour's
 * must change the same way: from the current map's own colours (as its
 * tilesets hold them, CtrVideo_SetNeighbourBase) to what the BG palettes show
 * now, a line per channel fitted over its 13 palettes, then laid over the
 * neighbour's.
 */
/* Neighbour bank tiles: their bytes, and the frame token of their last load. */
static uint8_t sNbVram[CTR_NB_BANKS][NB_BANK_BYTES];
static uint32_t sNbStamp[CTR_NB_BANKS];

static uint16_t sNbRaw[CTR_NB_BANKS][CTR_NB_PALETTES * 16];
static bool sNbLoaded[CTR_NB_BANKS];

static unsigned NbLoadedCount(void)
{
    unsigned n = 0;

    for (unsigned b = 0; b < CTR_NB_BANKS; ++b) n += sNbLoaded[b];
    return n;
}
static uint16_t sNbBase[CTR_NB_PALETTES * 16];
static bool sNbHaveBase, sNbColoursDirty;

static bool NbDeferOff(void)
{
    static int off = -1;

    if (off < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/nonbdefer.txt", "rb");

        off = f != NULL;
        if (f) fclose(f);
        CtrLog_Write(CTR_LOG_VIDEO, off ? "nonbdefer.txt: neighbour colours refitted in battles too"
                                        : "neighbour colours not refitted in battles (nonbdefer.txt turns this off)");
    }
    return off > 0;
}

static void UpdateNeighbourPalettes(bool bgChanged)
{
    float gain[3] = {1, 1, 1}, offset[3] = {0, 0, 0};
    bool any = false;

    for (unsigned b = 0; b < CTR_NB_BANKS; ++b) any = any || sNbLoaded[b];
    if (!any) return;
    /* hns757: no refit in a battle. A refit that moves any colour stamps
     * every BG bank changed (sBgWideStamp), and the battle terrain's kept
     * picture is remade - on each step of the closing fade when he stands
     * near a map edge. The colours are refitted on the first field frame.
     * sdmc:/3ds/hns3ds/nonbdefer.txt turns this off. */
    if (sInBattle && !NbDeferOff())
    {
        if (bgChanged) sNbColoursDirty = true;
        return;
    }
    if (!bgChanged && !sNbColoursDirty) return;
    sNbColoursDirty = false;
    if (sNbHaveBase)
        for (unsigned c = 0; c < 3; ++c)
        {
            double sx = 0, sy = 0, sxx = 0, sxy = 0, n = 0;

            for (unsigned i = 0; i < CTR_NB_PALETTES * 16; ++i)
            {
                if ((i & 15) == 0) continue;
                double x = (sNbBase[i] >> (c * 5)) & 31, y = (sPalette[i] >> (c * 5)) & 31;

                sx += x; sy += y; sxx += x * x; sxy += x * y; n += 1;
            }
            if (n > 0)
            {
                double var = sxx - sx * sx / n;
                double a = var > 1e-6 ? (sxy - sx * sy / n) / var : 1.0;

                if (a < 0) a = 0;
                if (a > 2) a = 2;
                gain[c] = (float)a;
                offset[c] = (float)((sy - a * sx) / n);
            }
        }
    for (unsigned b = 0; b < CTR_NB_BANKS; ++b)
    {
        if (!sNbLoaded[b]) continue;
        for (unsigned pal = 0; pal < CTR_NB_PALETTES; ++pal)
        {
            unsigned bank = PAL_NB + b * CTR_NB_PALETTES + pal;
            unsigned base = NB_PALETTE_BASE + (b * CTR_NB_PALETTES + pal) * 16;
            bool changed = false;

            for (unsigned index = 0; index < 16; ++index)
            {
                uint16_t raw = sNbRaw[b][pal * 16 + index], out = 0;

                for (unsigned c = 0; c < 3; ++c)
                {
                    int v = (int)(((raw >> (c * 5)) & 31) * gain[c] + offset[c] + 0.5f);

                    out |= (uint16_t)((v < 0 ? 0 : v > 31 ? 31 : v) << (c * 5));
                }
                if (sPalette[base + index] == out) continue;
                if (!changed) memset(sPaletteChanges[bank], 0, sizeof(sPaletteChanges[bank]));
                changed = true;
                sPalette[base + index] = out;
                sTexturePalette[base + index] = CtrVideo_RGBA5551(out);
                sPaletteChanges[bank][0] |= 1u << index;
            }
            if (changed)
            {
                ++sPaletteVersion[bank];
                sBgPaletteStamp = sStats.frames + 1;
                sBgWideStamp = sStats.frames + 1;
            }
        }
    }
}

/* Which neighbour bank each field cell is drawn from, plus one (0: VRAM's
 * own), a 64x32 map's worth for BG1-3 alike, and the rows changed since
 * each layer was last walked. */
static uint8_t sNbCell[64 * 32];
static uint32_t sNbRowDirty[4];
static bool sNbCellsAny, sNbGate[4];

void CtrVideo_SetNeighbourBase(const uint16_t *colors)
{
    if (colors == NULL)
    {
        sNbHaveBase = false;
        return;
    }
    if (sNbHaveBase && !memcmp(sNbBase, colors, sizeof(sNbBase))) return;
    memcpy(sNbBase, colors, sizeof(sNbBase));
    sNbHaveBase = true;
    sNbColoursDirty = true;
}

void CtrVideo_LoadNeighbourBank(unsigned bank, const void *tiles, unsigned bytes, const uint16_t *colors)
{
    if (bank >= CTR_NB_BANKS) return;
    if (bytes > NB_BANK_BYTES) bytes = NB_BANK_BYTES;
    memset(sNbVram[bank], 0, NB_BANK_BYTES);
    if (tiles != NULL) memcpy(sNbVram[bank], tiles, bytes);
    memcpy(sNbRaw[bank], colors, sizeof(sNbRaw[bank]));
    sNbLoaded[bank] = true;
    sNbStamp[bank] = sStats.frames + 1;
    sNbColoursDirty = true;
    sBgPaletteStamp = sStats.frames + 1;
    sBgWideStamp = sStats.frames + 1;
}

void CtrVideo_SetNeighbourCell(unsigned offset, unsigned bank)
{
    unsigned column, row;

    if (offset >= 2048) return;
    column = offset < 1024 ? offset & 31 : 32 + (offset & 31);
    row = (offset & 1023) >> 5;
    for (unsigned dy = 0; dy < 2; ++dy)
        for (unsigned dx = 0; dx < 2; ++dx)
        {
            unsigned r = (row + dy) & 31, cell = r * 64 + ((column + dx) & 63);

            if (sNbCell[cell] == bank) continue;
            sNbCell[cell] = (uint8_t)bank;
            for (unsigned bg = 1; bg < 4; ++bg) sNbRowDirty[bg] |= 1u << r;
        }
    if (bank) sNbCellsAny = true;
}

void CtrVideo_ClearNeighbourCells(void)
{
    if (!sNbCellsAny) return;
    memset(sNbCell, 0, sizeof(sNbCell));
    for (unsigned bg = 1; bg < 4; ++bg) sNbRowDirty[bg] = ~0u;
    sNbCellsAny = false;
}

/* The bank a field cell is drawn from, plus one, or 0. */
static unsigned NeighbourCell(unsigned bg, unsigned column, unsigned row)
{
    return sNbGate[bg] && row < 32 && column < 64 ? sNbCell[row * 64 + column] : 0;
}

/*
 * The painted battle background's own palettes (hns636). Each colour follows
 * BG palette 2 as the game shows it this frame against its unfaded colours:
 * where the bank is blended evenly (a flash, a move darkening the scene), the
 * same blend per channel, fitted from the bank's own entries; otherwise its
 * reference entry's change added to it. Whole-screen fades and held banks
 * leave the bank unfaded here and reach the art as they reach the layer.
 */
static bool sArtOn;
static uint16_t sArtBase[CTR_ART_PALETTES * 16];
static uint8_t sArtRef[CTR_ART_PALETTES * 16];

void CtrVideo_SetBattleArtPalettes(const uint16_t *colors, const uint8_t *refs)
{
    sArtOn = colors != NULL && refs != NULL;
    if (!sArtOn) return;
    memcpy(sArtBase, colors, sizeof(sArtBase));
    memcpy(sArtRef, refs, sizeof(sArtRef));
}

/*
 * Heart & Soul (hns637): the painted battle background with no limit on its
 * colours. Its pictures (import_direct_bg.py, romfs:/battle/bg/<Tileset>.bin)
 * hold every game pixel's own colour, by the panorama's 8 x 8 cells, and each
 * pixel's reference entry of BG palette 2. The art's maps are as before; its
 * tiles' bytes are codes naming the cell each shows (DirectDecode). The
 * game's palette effects reach the pixels as they reach the art's palettes
 * (UpdateArtPalettes): an even blend of the bank, or the reference entry's
 * change; and where the loaded palette is another than the picture's (the
 * cave's art in Groudon's battle), each pixel moved by its entry's difference.
 */
#define DIRECT_CELLS (72 * 22)   /* the 576 x 176 picture's cells (hns638) */
static uint16_t sDirectColor[DIRECT_CELLS * 64];
static uint8_t sDirectRef[DIRECT_CELLS * 32];
static uint16_t sDirectOwn[16];
static unsigned sDirectCells;
static bool sDirectOn, sDirectLoaded;
static char sDirectName[40];
static int sDirectPicture = -1;
typedef struct
{
    int slope[3], offset[3];
    bool even[3];
    int8_t delta[16][3], fixed[16][3];
} DirectTransform;
static DirectTransform sDirectT;
/* hns667: DirectPixel's answers for every reference entry, channel and
 * value, already in the atlas's RGBA5551 places; made again when sDirectT
 * changes (a step of a fade), so a cell's decode is three lookups a pixel. */
static uint16_t sDirectLut[16][3][32];
static bool sDirectLutValid;

/*
 * hns693: the user's finished pictures, shipped whole in their own 8-bit
 * colours (import_576_bg.py --bins8, romfs:/battle/bg/<Tileset>.bin): 'HBG8',
 * u16 width, u16 height, u16 pictures, u16 0, then each picture's colours
 * (RGB, by row) and each pixel's reference entry (by row, two a byte). The
 * console no longer finishes them from the ROM (battle_bg.bin).
 *
 * On a New 3DS the picture is drawn from a texture of its own in 8 bits a
 * channel (sDirectTex, DirectTexUpdate), so the battle shows the file's
 * colours exactly; the scene's surface is 8 bits a channel there too. On an
 * Old 3DS (or with no memory for that texture) its cells go through the tile
 * atlas in 5 bits, as before.
 */
#define DIRECT_W 576
#define DIRECT_H 176
static uint8_t *sDirectRgb, *sDirectRef8;
/* hns701: the picture again in the texture's own order (8x8 tiles, each in
 * Morton order, 72 tiles a row of 8 pixel rows), a pixel a word: red << 24,
 * green << 16, blue << 8, reference entry. DirectTexUpdate reads it straight
 * through, so a fade step's rebuild is one pass with no index sums. */
static uint32_t *sDirectTiled;
/* hns772: the atlas's cells (an Old 3DS) for a flash step's decode: each
 * pixel's sDirectColor in the low half, its reference entry above, so the
 * decode reads one word a pixel. sDirectFlipAt: for each flip (1 across, 2
 * down) and each place in the atlas's Morton order, the cell's pixel there. */
static uint32_t *sDirectPacked;
static uint8_t sDirectFlipAt[4][64];
static C3D_Tex sDirectTex;
static bool sDirectTexTried, sDirectTexDirty;
/* GetTileSlot's answer for a cell of the picture drawn from sDirectTex: this
 * plus the cell times four plus its own flips (1 across, 2 down). */
#define DIRECT_SLOT 0x100000

/* Nothing to read again: the files are the release's. Kept for the builder's
 * call (battle_bg.c). */
void CtrVideo_BattleDirectArtReset(void)
{
    sDirectLoaded = false;
    sDirectOn = false;
}

static bool DirectTexReady(void)
{
    if (sDirectTex.data) return true;
    if (sDirectTexTried || !CtrPlatform_IsNew3DS()) return false;
    sDirectTexTried = true;
    if (!C3D_TexInit(&sDirectTex, 1024, 256, GPU_RGBA8))
    {
        memset(&sDirectTex, 0, sizeof(sDirectTex));
        CtrLog_Write(CTR_LOG_ERROR, "battle bg: no memory for the 8-bit picture's texture; 5-bit atlas instead");
        return false;
    }
    C3D_TexSetFilter(&sDirectTex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&sDirectTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    memset(sDirectTex.data, 0, sDirectTex.size);
    return true;
}

/*
 * hns707: the picture read in steps. A battle's first frame read and
 * converted it whole, 90-110 ms on the console (the first battle's stutter,
 * the user's console logs of 12-02). The battle transition now asks for it
 * ahead (CtrVideo_PrefetchBattleDirectArt, from battle_bg.c's guess of the
 * coming battle's picture) and each frame of the transition does a slice
 * (CtrVideo_DirectPrefetchStep); CtrVideo_SetBattleDirectArt finishes what
 * is left, or, for another picture, reads it as before. The same steps
 * either way, so the same bytes.
 */
enum { DPF_IDLE, DPF_COLOURS, DPF_REFS, DPF_CONVERT, DPF_DONE, DPF_FAILED, DPF_READING };
/* Bytes a frame. 16 KiB took 21-26 ms a read in Azahar (8 KiB 2 ms, the
 * whole picture at once about 70): hns707t1-t3, test builds. */
#define DPF_READ_SLICE (8 * 1024)
#define DPF_ROW_SLICE 8              /* picture rows converted a frame */
static const bool sDpfThreaded = true;
static struct
{
    int state;
    FILE *file;
    char name[40];
    unsigned picture;
    uint32_t done;                   /* bytes read, or rows converted */
    unsigned frames;
    uint64_t ticks;                  /* time spent in it */
    /* hns712: the read on a thread of its own (DPF_READING), so a slow SD
     * card's reads no longer hold up the transition's frames (the user's
     * hns711 log: 12-20 ms a frame, 7-9 frames missed). */
    Thread thread;
    volatile int readResult;         /* 0 reading, 1 read, -1 failed */
    long offset;                     /* where the picture starts in the file */
    uint64_t readTicks;              /* the thread's time, start to end */
} sDpf;

/* The reader: colours then reference entries, whole, into the buffers the
 * main thread set up and does not touch until readResult is set. */
static void DirectPrefetchThread(void *arg)
{
    FILE *file = (FILE *)arg;
    uint64_t start = CtrPlatform_Ticks();
    bool ok = fseek(file, sDpf.offset, SEEK_SET) == 0
           && fread(sDirectRgb, 1, DIRECT_W * DIRECT_H * 3, file) == DIRECT_W * DIRECT_H * 3
           && fread(sDirectRef8, 1, DIRECT_W * DIRECT_H / 2, file) == DIRECT_W * DIRECT_H / 2;

    fclose(file);
    sDpf.readTicks = CtrPlatform_Ticks() - start;
    __atomic_store_n(&sDpf.readResult, ok ? 1 : -1, __ATOMIC_RELEASE);
}

/* The reader thread finished with (waited for, if `wait`): TRUE when none
 * is left running. */
static bool DirectPrefetchJoin(bool wait)
{
    if (sDpf.thread == NULL) return true;
    if (!wait && __atomic_load_n(&sDpf.readResult, __ATOMIC_ACQUIRE) == 0) return false;
    threadJoin(sDpf.thread, U64_MAX);
    threadFree(sDpf.thread);
    sDpf.thread = NULL;
    return true;
}

static void DirectPrefetchAbort(void)
{
    /* The thread owns its file and the buffers until it ends. */
    DirectPrefetchJoin(true);
    if (sDpf.file != NULL) fclose(sDpf.file);
    sDpf.file = NULL;
    sDpf.state = DPF_IDLE;
}

/* Open the file, check it, seek to the picture: DPF_COLOURS, or failed. */
static void DirectPrefetchOpen(const char *name, unsigned picture)
{
    char path[80];
    uint16_t head[6];

    DirectPrefetchAbort();
    snprintf(sDpf.name, sizeof(sDpf.name), "%s", name);
    sDpf.picture = picture;
    sDpf.done = 0;
    sDpf.frames = 0;
    sDpf.ticks = 0;
    sDpf.readTicks = 0;
    sDpf.state = DPF_FAILED;
    /* The buffers are about to change: no cached picture any more, and
     * none of it drawn until it is set again. */
    sDirectLoaded = false;
    sDirectOn = false;
    if (sDirectRgb == NULL) sDirectRgb = malloc(DIRECT_W * DIRECT_H * 3);
    if (sDirectRef8 == NULL) sDirectRef8 = malloc(DIRECT_W * DIRECT_H / 2);
    if (sDirectRgb == NULL || sDirectRef8 == NULL) return;
    snprintf(path, sizeof(path), "romfs:/battle/bg/%s.bin", name);
    if ((sDpf.file = fopen(path, "rb")) == NULL) return;
    if (fread(head, 2, 6, sDpf.file) == 6 && memcmp(head, "HBG8", 4) == 0 && head[2] == DIRECT_W
        && head[3] == DIRECT_H && head[4] > 0)
    {
        long size = DIRECT_W * DIRECT_H * 3 + DIRECT_W * DIRECT_H / 2;

        if (picture >= head[4]) picture = head[4] - 1;
        if (fseek(sDpf.file, 12 + size * (long)picture, SEEK_SET) == 0)
        {
            sDpf.state = DPF_COLOURS;
            /* On a thread when it can be had (the main thread's priority
             * stays above it); else read in slices as hns708-711 did. */
            if (sDpfThreaded)
            {
                s32 priority = 0x30;

                svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
                sDpf.offset = 12 + size * (long)picture;
                sDpf.readResult = 0;
                sDpf.thread = threadCreate(DirectPrefetchThread, sDpf.file, 16 * 1024,
                                           priority < 0x3F ? priority + 1 : 0x3F, -2, false);
                if (sDpf.thread != NULL)
                {
                    sDpf.file = NULL;   /* the thread's now */
                    sDpf.state = DPF_READING;
                }
            }
            return;
        }
    }
    DirectPrefetchAbort();
    sDpf.state = DPF_FAILED;
}

/* hns772: sdmc:/3ds/hns3ds/decodecheck.txt holding "1" decodes each packed
 * cell the old way too and counts the pixels that differ (there should be
 * none). hns773: an empty one no longer turns it on. */
static unsigned sDirectCheckBad, sDirectCheckCells;


static bool DirectDecodeCheck(void)
{
    static int on = -1;

    if (on < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/decodecheck.txt", "rb");

        on = f != NULL && fgetc(f) == '1';
        if (f) fclose(f);
        if (on) CtrLog_Write(CTR_LOG_VIDEO, "decodecheck.txt: picture cells decoded both ways and compared");
    }
    return on > 0;
}

/* hns772: how many picture cells a frame decoded (a flash step on an Old
 * 3DS), logged for frames of 50 or more. hns774: counted only, no clock
 * reads (hns773's two a cell cost the console time; its log gave the
 * times: ~9 ms decoding, ~16 ms checking, Old 3DS XL). */
static void DirectDecodeNote(void)
{
    static uint64_t frame = ~0ull;
    static unsigned count, logged;

    if (frame != sStats.frames)
    {
        if (count >= 50 && logged < 80)
        {
            ++logged;
            CtrLog_Write(CTR_LOG_VIDEO, "battle bg: %u picture cells decoded (frame %llu, %s)", count,
                         (unsigned long long)frame, sDirectPacked ? "packed" : "unpacked");
            if (sDirectCheckCells)
                CtrLog_Write(CTR_LOG_VIDEO, "decodecheck: %u cells so far, %u pixels differ", sDirectCheckCells,
                             sDirectCheckBad);
        }
        frame = sStats.frames;
        count = 0;
    }
    ++count;
}

/* The conversion's extra copies: the 8-bit texture's (a New 3DS), or the
 * packed cells (hns772, an Old 3DS). */
static void DirectBuffers(void)
{
    if (DirectTexReady())
    {
        if (sDirectTiled == NULL) sDirectTiled = malloc(DIRECT_W * DIRECT_H * 4);
        return;
    }
    if (sDirectPacked == NULL)
    {
        sDirectPacked = malloc(DIRECT_CELLS * 64 * sizeof(uint32_t));
        for (unsigned flip = 0; flip < 4; ++flip)
            for (unsigned pixel = 0; pixel < 64; ++pixel)
            {
                unsigned x = pixel & 7, y = pixel >> 3;

                sDirectFlipAt[flip][sMorton[pixel]] =
                    (uint8_t)(((flip & 2) ? 7 - y : y) * 8 + ((flip & 1) ? 7 - x : x));
            }
        CtrLog_Write(CTR_LOG_VIDEO, "battle bg: packed cells for the flash's decode %s",
                     sDirectPacked ? "made" : "not made (no memory)");
    }
}

/* One picture row of the atlas's cells and of the texture's own copy. */
static void DirectConvertRow(unsigned y)
{
    /* hns883: VIVID COLORS on the painted picture's own colours, once a row
     * as it is read (its per-channel table, sDirectLut, can't do it). */
    CtrVideo_Vivid8(sDirectRgb + y * DIRECT_W * 3, DIRECT_W);
    for (unsigned x = 0; x < DIRECT_W; ++x)
    {
        unsigned i = y * DIRECT_W + x, cell = (y >> 3) * (DIRECT_W / 8) + (x >> 3), at = (y & 7) * 8 + (x & 7);
        const uint8_t *c = sDirectRgb + i * 3;
        unsigned r = (c[0] + 4) >> 3, g = (c[1] + 4) >> 3, b = (c[2] + 4) >> 3;
        unsigned ref = (sDirectRef8[i / 2] >> ((i & 1) * 4)) & 15;

        /* The atlas's cells (an Old 3DS, or no texture): the nearest 5-bit step. */
        sDirectColor[cell * 64 + at] = (uint16_t)((r > 31 ? 31 : r) | (g > 31 ? 31 : g) << 5
                                                  | (b > 31 ? 31 : b) << 10 | 0x8000);
        if (at & 1) sDirectRef[cell * 32 + at / 2] = (uint8_t)((sDirectRef[cell * 32 + at / 2] & 15) | ref << 4);
        else sDirectRef[cell * 32 + at / 2] = (uint8_t)ref;
        if (sDirectPacked != NULL)
            sDirectPacked[cell * 64 + at] = sDirectColor[cell * 64 + at] | (uint32_t)ref << 16;
        /* The 8-bit texture's own copy (hns701). */
        if (sDirectTiled != NULL)
            sDirectTiled[cell * 64 + sMorton[at]] =
                (uint32_t)c[0] << 24 | (uint32_t)c[1] << 16 | (uint32_t)c[2] << 8 | ref;
    }
}

/*
 * Work on the read: with `sync`, all of it; else up to `bytes` read and
 * `rows` converted this call. TRUE when it is done.
 */
static bool DirectPrefetchWork(bool sync, uint32_t bytes, unsigned rows)
{
    const uint32_t colourBytes = DIRECT_W * DIRECT_H * 3, refBytes = DIRECT_W * DIRECT_H / 2;
    uint64_t start = CtrPlatform_Ticks();

    /* The thread's read: waited for only when it all has to be done now. */
    if (sDpf.state == DPF_READING && DirectPrefetchJoin(sync))
    {
        if (sDpf.readResult > 0)
        {
            sDpf.done = 0;
            sDpf.state = DPF_CONVERT;
            DirectBuffers();
        }
        else sDpf.state = DPF_FAILED;
        if (!sync) rows = 0;   /* the conversion from the next frame on */
    }

    while ((sDpf.state == DPF_COLOURS || sDpf.state == DPF_REFS) && (sync || bytes > 0))
    {
        bool colours = sDpf.state == DPF_COLOURS;
        uint8_t *to = colours ? sDirectRgb : sDirectRef8;
        uint32_t total = colours ? colourBytes : refBytes, want = total - sDpf.done;

        if (!sync && want > bytes) want = bytes;
        if (fread(to + sDpf.done, 1, want, sDpf.file) != want)
        {
            DirectPrefetchAbort();
            sDpf.state = DPF_FAILED;
            break;
        }
        sDpf.done += want;
        if (!sync) bytes -= want;
        if (sDpf.done == total)
        {
            sDpf.done = 0;
            if (colours) sDpf.state = DPF_REFS;
            else
            {
                fclose(sDpf.file);
                sDpf.file = NULL;
                sDpf.state = DPF_CONVERT;
                DirectBuffers();
            }
        }
    }
    while (sDpf.state == DPF_CONVERT && (sync || rows > 0))
    {
        DirectConvertRow(sDpf.done++);
        if (!sync) --rows;
        if (sDpf.done == DIRECT_H) sDpf.state = DPF_DONE;
    }
    sDpf.ticks += CtrPlatform_Ticks() - start;
    return sDpf.state == DPF_DONE;
}

void CtrVideo_PrefetchBattleDirectArt(const char *name, unsigned picture)
{
    if (name == NULL) return;
    /* Already the picture in memory, or on its way. */
    if (sDirectLoaded && sDirectPicture >= 0 && strcmp(sDirectName, name) == 0
        && (unsigned)sDirectPicture == picture)
        return;
    if (sDpf.state != DPF_IDLE && sDpf.state != DPF_FAILED && strcmp(sDpf.name, name) == 0
        && sDpf.picture == picture)
        return;
    DirectPrefetchOpen(name, picture);
    if (CtrLog_DebugMarker())
        CtrLog_Write(CTR_LOG_VIDEO, "battle bg: %s picture %u read ahead from frame %lu%s", name, picture,
                     (unsigned long)sStats.frames, sDpf.state == DPF_FAILED ? " (not read)" : "");
}

/* A frame's slice of a read ahead: called once a frame. */
void CtrVideo_DirectPrefetchStep(void)
{
    if (sDpf.state == DPF_IDLE || sDpf.state == DPF_DONE || sDpf.state == DPF_FAILED) return;
    ++sDpf.frames;
    /* A read slice, or else a convert slice: one or the other a frame. */
    if (sDpf.state == DPF_CONVERT || sDpf.state == DPF_READING) DirectPrefetchWork(false, 0, DPF_ROW_SLICE);
    else DirectPrefetchWork(false, DPF_READ_SLICE, 0);
}

int CtrVideo_SetBattleDirectArt(const char *name, unsigned picture, const uint16_t *own)
{
    bool ahead;

    sDirectOn = false;
    if (name == NULL) return false;
    /* The palette it goes with: the game's own, not stored with the picture. */
    if (own != NULL) memcpy(sDirectOwn, own, sizeof(sDirectOwn));
    else memset(sDirectOwn, 0, sizeof(sDirectOwn));
    if (sDirectLoaded && sDirectPicture >= 0 && strcmp(sDirectName, name) == 0
        && (unsigned)sDirectPicture == picture)
    {
        sDirectOn = true;
        return true;
    }
    /* Read ahead: what is left of it now. Another picture: read whole. */
    ahead = sDpf.state != DPF_IDLE && sDpf.state != DPF_FAILED && strcmp(sDpf.name, name) == 0
         && sDpf.picture == picture;
    if (!ahead) DirectPrefetchOpen(name, picture);
    uint64_t readStart = CtrPlatform_Ticks();
    unsigned frames = sDpf.frames;
    uint64_t before = sDpf.ticks;

    sDirectCells = DIRECT_CELLS;
    if (sDpf.state != DPF_FAILED) DirectPrefetchWork(true, 0, 0);
    if (sDpf.state != DPF_DONE)
    {
        CtrLog_Write(CTR_LOG_VIDEO, "battle bg: %s picture %u not read from romfs:/battle/bg/%s.bin", name, picture,
                     name);
        sDpf.state = DPF_IDLE;
        return false;
    }
    sDpf.state = DPF_IDLE;
    if (ahead)
        CtrLog_Write(CTR_LOG_VIDEO, "battle bg: %s picture %u read ahead over %u frames (%.1f ms on this thread, %.1f ms reading on its own), the rest in %.1f ms (%s)",
                     name, picture, frames, CtrPlatform_TickMs(before), CtrPlatform_TickMs(sDpf.readTicks),
                     CtrPlatform_TickMs(CtrPlatform_Ticks() - readStart), DirectTexReady() ? "8-bit texture" : "5-bit atlas");
    else
        CtrLog_Write(CTR_LOG_VIDEO, "battle bg: %s picture %u read in %.1f ms (%s)", name, picture,
                     CtrPlatform_TickMs(CtrPlatform_Ticks() - readStart),
                     DirectTexReady() ? "8-bit texture" : "5-bit atlas");
    snprintf(sDirectName, sizeof(sDirectName), "%s", name);
    sDirectPicture = (int)picture;
    sDirectLoaded = sDirectOn = true;
    /* Every cached cell of it decoded afresh, the texture made again. */
    memset(&sDirectT, 0x7F, sizeof(sDirectT));
    sDirectLutValid = false;
    sDirectTexDirty = true;
    sPaletteVersion[PAL_DIRECT] += 2;
    sBgPaletteStamp = sStats.frames + 1;
    return true;
}

/* The terrain's art set again (CtrVideo_SetBattleSideArt turns it off). */
void CtrVideo_SetBattleDirectArtOn(int on)
{
    sDirectOn = on && sDirectLoaded;
}

/* A painted cell's palette: its own while the art has them. */
static unsigned ArtBank(unsigned entry)
{
    return sDirectOn ? PAL_DIRECT : sArtOn ? PAL_ART + (entry >> 12) : entry >> 12;
}

/* A direct tile's 32 bytes (4 bits a pixel): its cell and how it is flipped,
 * or -1. */
static int DirectDecode(const uint8_t *bytes, bool *flipX, bool *flipY)
{
#define DPIX(x, y) ((bytes[((y) * 8 + (x)) / 2] >> ((((y) * 8 + (x)) & 1) * 4)) & 15)
    unsigned id = 0;

    if (DPIX(0, 7) == 1 || DPIX(0, 7) == 2)
    {
        *flipY = false;
        *flipX = DPIX(0, 7) == 2;
    }
    else if (DPIX(0, 0) == 1 || DPIX(0, 0) == 2)
    {
        *flipY = true;
        *flipX = DPIX(0, 0) == 2;
    }
    else
        return -1;
    for (unsigned k = 0; k < 4; ++k)
    {
        unsigned x = 1 + k, y = 6;

        id |= DPIX(*flipX ? 7 - x : x, *flipY ? 7 - y : y) << (4 * k);
    }
#undef DPIX
    return id < sDirectCells ? (int)id : -1;
}

static inline uint16_t DirectPixel(uint16_t c, unsigned r)
{
    uint16_t out = 0;

    for (unsigned ch = 0; ch < 3; ++ch)
    {
        int v = ((c >> (ch * 5)) & 31) + sDirectT.fixed[r][ch];

        if (sDirectT.even[ch])
            v = (v * sDirectT.slope[ch] + sDirectT.offset[ch] + 128) >> 8;
        else
            v += sDirectT.delta[r][ch];
        out |= (v < 0 ? 0 : v > 31 ? 31 : v) << (ch * 5);
    }
    return out;
}

static void DirectLutMake(void)
{
    static const uint16_t mask[3] = {0x1f << 11, 0x1f << 6, 0x1f << 1};

    for (unsigned r = 0; r < 16; ++r)
        for (unsigned ch = 0; ch < 3; ++ch)
            for (unsigned v = 0; v < 32; ++v)
                sDirectLut[r][ch][v] = CtrVideo_RGBA5551Raw(DirectPixel((uint16_t)(v << (ch * 5)), r)) & mask[ch];
    sDirectLutValid = true;
}

/* hns693: DirectPixel in 8 bits a channel, for the picture's own texture: the
 * same transform, its 5-bit steps as 255/31 of these; unchanged (a day's
 * battle, no fade) it gives the file's colours exactly. */
static int Direct8(int steps)
{
    return steps >= 0 ? (steps * 255 + 15) / 31 : -((-steps * 255 + 15) / 31);
}

/* hns701: the picture's tables for the transform now (DirectPixel in 8 bits
 * a channel), each answer already in its place in the texel. Made once a
 * change; the halves of the picture are then made from them when drawn. */
static uint32_t sDirectTexLut[16][3][256];
/* hns705: which transform each cell of the texture was last made with
 * (sDirectGen counts the changes), and how many cells of the caught part
 * have been made one by one since the last change. */
static uint32_t sDirectGen = 1, sDirectCellGen[(DIRECT_W / 8) * (DIRECT_H / 8)];
static unsigned sDirectStrays;

static void DirectTexLut(void)
{
    sDirectTexDirty = false;
    for (unsigned r = 0; r < 16; ++r)
        for (unsigned ch = 0; ch < 3; ++ch)
        {
            /* DirectPixel's channels are the GBA's: red 0, green 1, blue 2. */
            int fixed = Direct8(sDirectT.fixed[r][ch]), delta = Direct8(sDirectT.delta[r][ch]);
            int offset = sDirectT.offset[ch] * 255 / 31;
            unsigned shift = 24 - ch * 8;

            for (int v = 0; v < 256; ++v)
            {
                int x = v + fixed;

                if (sDirectT.even[ch])
                    x = (x * sDirectT.slope[ch] + offset + 128) >> 8;
                else
                    x += delta;
                sDirectTexLut[r][ch][v] = (uint32_t)(x < 0 ? 0 : x > 255 ? 255 : x) << shift;
            }
        }
    ++sDirectGen;
    sDirectStrays = 0;
}

/* hns701: one part of the picture into the texture from sDirectTiled:
 * three lookups and two ORs a pixel, straight through, then only the rows
 * written flushed. The same bytes as hns700's whole-picture loop.
 * hns703 (Fable's 23:35 form): the parts overlap by two columns of tiles.
 * Part 0 is tile columns 0-37 (the battle's picture, 0-287, and the two
 * columns past it that the 3D eye shift shows), part 1 is 36-71 (the caught
 * screen's), so a battle's flash step makes one part, not both. */
#define DIRECT_PART_FIRST(part) ((part) ? 36u : 0u)
#define DIRECT_PART_TILES(part) ((part) ? 36u : 38u)
static void DirectTexUpdate(unsigned half)
{
    uint32_t *data = (uint32_t *)sDirectTex.data;
    uint64_t start = CtrPlatform_Ticks();

    for (unsigned ty = 0; ty < DIRECT_H / 8; ++ty)
        for (unsigned tx = DIRECT_PART_FIRST(half); tx < DIRECT_PART_FIRST(half) + DIRECT_PART_TILES(half); ++tx)
            sDirectCellGen[ty * (DIRECT_W / 8) + tx] = sDirectGen;
    if (sDirectTiled != NULL)
    {
        for (unsigned ty = 0; ty < DIRECT_H / 8; ++ty)
        {
            const uint32_t *src = sDirectTiled + (ty * (DIRECT_W / 8) + DIRECT_PART_FIRST(half)) * 64;
            uint32_t *out = data + ty * (1024 / 8) * 64 + DIRECT_PART_FIRST(half) * 64;
            uint32_t *first = out, *end = out + DIRECT_PART_TILES(half) * 64;

            while (out < end)
            {
                uint32_t s0 = src[0], s1 = src[1];
                const uint32_t *l0 = sDirectTexLut[s0 & 15][0], *l1 = sDirectTexLut[s1 & 15][0];

                out[0] = l0[s0 >> 24] | l0[256 + ((s0 >> 16) & 255)] | l0[512 + ((s0 >> 8) & 255)] | 255;
                out[1] = l1[s1 >> 24] | l1[256 + ((s1 >> 16) & 255)] | l1[512 + ((s1 >> 8) & 255)] | 255;
                out += 2;
                src += 2;
            }
            GSPGPU_FlushDataCache(first, DIRECT_PART_TILES(half) * 64 * 4);
        }
    }
    else
    {
        /* No memory for the texture-order copy: from the picture itself. */
        for (unsigned y = 0; y < DIRECT_H; ++y)
        {
            uint32_t *row = data + (y >> 3) * (1024 / 8) * 64;
            unsigned x0 = DIRECT_PART_FIRST(half) * 8;
            const uint8_t *c = sDirectRgb + (y * DIRECT_W + x0) * 3;

            for (unsigned x = x0; x < x0 + DIRECT_PART_TILES(half) * 8; ++x, c += 3)
            {
                unsigned i = y * DIRECT_W + x, ref = (sDirectRef8[i / 2] >> ((i & 1) * 4)) & 15;

                row[(x >> 3) * 64 + sMorton[(y & 7) * 8 + (x & 7)]] =
                    sDirectTexLut[ref][0][c[0]] | sDirectTexLut[ref][1][c[1]] | sDirectTexLut[ref][2][c[2]] | 255;
            }
        }
        GSPGPU_FlushDataCache(sDirectTex.data, sDirectTex.size);
    }
    static unsigned logged;
    if (logged < 8 && CtrLog_DebugMarker())
    {
        ++logged;
        CtrLog_Write(CTR_LOG_VIDEO, "battle bg: 8-bit picture made in %.2f ms (part %u, even %d%d%d slope %d %d %d)",
                     CtrPlatform_TickMs(CtrPlatform_Ticks() - start), half, sDirectT.even[0], sDirectT.even[1],
                     sDirectT.even[2], sDirectT.slope[0], sDirectT.slope[1], sDirectT.slope[2]);
    }
}

/* hns705: one cell of the picture into the texture (the same loop as
 * DirectTexUpdate's, for 64 pixels), its 256 bytes flushed. */
static void DirectTexCell(unsigned cell)
{
    uint32_t *data = (uint32_t *)sDirectTex.data;
    unsigned ty = cell / (DIRECT_W / 8), tx = cell % (DIRECT_W / 8);
    const uint32_t *src = sDirectTiled + cell * 64;
    uint32_t *out = data + ty * (1024 / 8) * 64 + tx * 64, *first = out, *end = out + 64;

    sDirectCellGen[cell] = sDirectGen;
    while (out < end)
    {
        uint32_t s0 = src[0], s1 = src[1];
        const uint32_t *l0 = sDirectTexLut[s0 & 15][0], *l1 = sDirectTexLut[s1 & 15][0];

        out[0] = l0[s0 >> 24] | l0[256 + ((s0 >> 16) & 255)] | l0[512 + ((s0 >> 8) & 255)] | 255;
        out[1] = l1[s1 >> 24] | l1[256 + ((s1 >> 16) & 255)] | l1[512 + ((s1 >> 8) & 255)] | 255;
        out += 2;
        src += 2;
    }
    GSPGPU_FlushDataCache(first, 64 * 4);
}

static void UpdateArtPalettes(void)
{
    const uint16_t *shown = sPalette + 2 * 16;
    const uint16_t *base = gPlttBufferUnfaded + 2 * 16;
    int slope[3], offset[3];   /* per channel, 1/256ths: out = c * slope + offset */
    bool even[3];

    if (!sArtOn && !sDirectOn) return;
    for (unsigned ch = 0; ch < 3; ++ch)
    {
        /* Least squares over the bank's entries 1-15 of shown = a * base + b. */
        int n = 0, su = 0, sf = 0, suu = 0, suf = 0;

        for (unsigned i = 1; i < 16; ++i)
        {
            int u = (base[i] >> (ch * 5)) & 31, f = (shown[i] >> (ch * 5)) & 31;

            n++; su += u; sf += f; suu += u * u; suf += u * f;
        }
        int den = n * suu - su * su;
        slope[ch] = den ? (n * suf - su * sf) * 256 / den : 256;
        offset[ch] = (sf * 256 - slope[ch] * su) / n;
        even[ch] = true;
        for (unsigned i = 1; i < 16 && even[ch]; ++i)
        {
            int u = (base[i] >> (ch * 5)) & 31, f = (shown[i] >> (ch * 5)) & 31;
            int guess = (u * slope[ch] + offset[ch] + 128) >> 8;

            even[ch] = guess - f <= 1 && f - guess <= 1;
        }
    }
    if (sDirectOn)
    {
        DirectTransform t;
        unsigned apart = 0;

        memset(&t, 0, sizeof(t));
        for (unsigned i = 1; i < 16; ++i)
            apart += base[i] != sDirectOwn[i];
        for (unsigned ch = 0; ch < 3; ++ch)
        {
            t.even[ch] = even[ch];
            t.slope[ch] = even[ch] ? slope[ch] : 0;
            t.offset[ch] = even[ch] ? offset[ch] : 0;
            for (unsigned r = 0; r < 16; ++r)
            {
                if (!even[ch])
                    t.delta[r][ch] = (int8_t)(((shown[r] >> (ch * 5)) & 31) - ((base[r] >> (ch * 5)) & 31));
                /* Another palette than the picture's (more than two entries
                 * apart: one may be set after loading, the gray caves' line). */
                if (apart > 2)
                    t.fixed[r][ch] = (int8_t)(((base[r] >> (ch * 5)) & 31) - ((sDirectOwn[r] >> (ch * 5)) & 31));
            }
        }
        if (memcmp(&t, &sDirectT, sizeof(t)))
        {
            /* hns667: which palette change recolours the whole terrain, in a
             * battle (a few dozen a battle): banks 1-3 as BankFade sees them
             * (0 same, 1-16 faded that far to white/black, -1 other), and
             * which are held. */
            static unsigned sRecolourLogged;
            static bool sRecolourBattle;

            if (sBattle != sRecolourBattle) { sRecolourBattle = sBattle; sRecolourLogged = 0; }
            if (sBattle && sRecolourLogged < 40 && CtrLog_DebugMarker())
            {
                uint16_t to[3];
                int y[3];
                const uint16_t *now2 = sMemory.palette + 32, *un2 = gPlttBufferUnfaded + 32;

                for (unsigned b = 0; b < 3; ++b) y[b] = BankFade(b + 1, &to[b]);
                ++sRecolourLogged;
                CtrLog_Write(CTR_LOG_VIDEO, "terrain recolour f=%lu banks1-3 fade %d/%04x %d/%04x %d/%04x held %04lx "
                             "effect %u bldy %u | bank2 1-4 now %04x %04x %04x %04x unfaded %04x %04x %04x %04x%s",
                             (unsigned long)sStats.frames,
                             y[0], y[0] > 0 ? to[0] : 0, y[1], y[1] > 0 ? to[1] : 0, y[2], y[2] > 0 ? to[2] : 0,
                             (unsigned long)sHeldBanks, (unsigned)((Reg(0x50) >> 6) & 3), (unsigned)(Reg(0x54) & 31),
                             now2[1], now2[2], now2[3], now2[4], un2[1], un2[2], un2[3], un2[4],
                             sRecolourLogged == 40 ? " (last logged this battle)" : "");
            }
            sDirectT = t;
            sDirectLutValid = false;
            sDirectTexDirty = true;
            memset(sPaletteChanges[PAL_DIRECT], 0, sizeof(sPaletteChanges[PAL_DIRECT]));
            sPaletteChanges[PAL_DIRECT][0] = ~0u;
            ++sPaletteVersion[PAL_DIRECT];
            sBgPaletteStamp = sStats.frames + 1;
        }
    }
    if (!sArtOn) return;
    for (unsigned bank = 0; bank < CTR_ART_PALETTES; ++bank)
    {
        unsigned id = PAL_ART + bank, changed = 0;

        for (unsigned index = 1; index < 16; ++index)
        {
            unsigned k = bank * 16 + index, r = sArtRef[k] & 15;
            uint16_t c = sArtBase[k], out = 0;

            for (unsigned ch = 0; ch < 3; ++ch)
            {
                int v = (c >> (ch * 5)) & 31;

                if (even[ch])
                    v = (v * slope[ch] + offset[ch] + 128) >> 8;
                else
                    v += ((shown[r] >> (ch * 5)) & 31) - ((base[r] >> (ch * 5)) & 31);
                out |= (v < 0 ? 0 : v > 31 ? 31 : v) << (ch * 5);
            }
            if (sPalette[ART_PALETTE_BASE + k] == out && sPaletteVersion[id])
                continue;
            sPalette[ART_PALETTE_BASE + k] = out;
            sTexturePalette[ART_PALETTE_BASE + k] = CtrVideo_RGBA5551(out);
            changed |= 1u << index;
        }
        if (!changed) continue;
        memset(sPaletteChanges[id], 0, sizeof(sPaletteChanges[id]));
        sPaletteChanges[id][0] = changed;
        ++sPaletteVersion[id];
        sBgPaletteStamp = sStats.frames + 1;
    }
}

static void UpdatePalette(void)
{
    bool bgChanged = false, objChanged = false;
    unsigned fade = DetectPaletteFade(&sPaletteFadeColor);
    /* hns756: a time-of-day fade blends from the hour's tint, not from the
     * unfaded colours (CtrPalette_TimeFadeBase). */
    const uint16_t *bgSource = fade ? (CtrPalette_TimeFadeBase() ? CtrPalette_TimeFadeBase() : gPlttBufferUnfaded)
                                    : sMemory.palette;

    sPaletteFade = fade / 16.0f;
    HoldUpdate(fade);
    for (unsigned bank = 0; bank < 32; ++bank)
    {
        const uint16_t *source = bank >= 16 ? sMemory.palette
                               : (sHeldBanks >> bank) & 1 ? gPlttBufferUnfaded : bgSource;

        if (memcmp(sPalette + bank * 16, source + bank * 16, 32))
        {
            unsigned group = bank < 16 ? PAL_BG256 : PAL_OBJ256;
            if (bank < 16 ? !bgChanged : !objChanged)
                memset(sPaletteChanges[group], 0, sizeof(sPaletteChanges[group]));
            memset(sPaletteChanges[bank], 0, sizeof(sPaletteChanges[bank]));
            for (unsigned index = 0; index < 16; ++index)
            {
                unsigned p = bank * 16 + index;
                if (sPalette[p] == source[p]) continue;
                sPalette[p] = source[p];
                sTexturePalette[p] = bank < 16 && ((sKeyed[bank] >> index) & 1) ? 0
                                                                                 : CtrVideo_RGBA5551(sPalette[p]);
                sPaletteChanges[bank][0] |= 1u << index;
                unsigned entry = p & 255;
                sPaletteChanges[group][entry / 32] |= 1u << (entry & 31);
            }
            ++sPaletteVersion[bank];
            if (bank < 16) sBgBankStamp[bank] = sStats.frames + 1;
            if (bank < 16) bgChanged = true; else objChanged = true;
        }
    }
    if (bgChanged)
    {
        ++sPaletteVersion[PAL_BG256];
        sBgPaletteStamp = sStats.frames + 1;
    }
    if (objChanged) ++sPaletteVersion[PAL_OBJ256];
    /* The ext banks in use: no 256-colour bank holds them. */
    for (unsigned live = sExtInUse, ext = 0; live; live >>= 1, ++ext)
    {
        unsigned bank = PAL_EXT + ext, base = 512 + ext * 16;
        const uint16_t *source = sExtPltt + ext * 16;

        if (!(live & 1) || !memcmp(sPalette + base, source, 32)) continue;
        memset(sPaletteChanges[bank], 0, sizeof(sPaletteChanges[bank]));
        for (unsigned index = 0; index < 16; ++index)
        {
            if (sPalette[base + index] == source[index]) continue;
            sPalette[base + index] = source[index];
            sTexturePalette[base + index] = CtrVideo_RGBA5551(source[index]);
            sPaletteChanges[bank][0] |= 1u << index;
        }
        ++sPaletteVersion[bank];
    }
    UpdateNeighbourPalettes(bgChanged);
    UpdateArtPalettes();
}

/*
 * The party menu's and the bag's own backgrounds - the party menu's olive and
 * striped panel (BG1, palette 1, colours 3-5), the bag's stripes (BG2,
 * palettes 0 and 1, colours 12 and 13) - give way on the bottom screen to its
 * light green, drawn behind them (DrawSectionBackdrop): while one of those
 * screens is there, those colours are transparent. Only those layers use
 * those palettes; their panels, slots and buttons keep every other colour.
 */
static void KeySectionColours(void)
{
    uint16_t want[16] = {0};

    if (sCentredScreen == CTR_CENTRED_PARTY || sCentredScreen == CTR_CENTRED_PARTY_WHOLE)
        want[1] = (1u << 3) | (1u << 4) | (1u << 5);
    else if (sCentredScreen == CTR_CENTRED_BAG || sCentredScreen == CTR_CENTRED_BAG_WHOLE)
        want[0] = want[1] = (1u << 12) | (1u << 13);
    for (unsigned bank = 0; bank < 16; ++bank)
    {
        uint16_t changed = want[bank] ^ sKeyed[bank];

        if (!changed)
            continue;
        sKeyed[bank] = want[bank];
        for (unsigned index = 0; index < 16; ++index)
        {
            unsigned p = bank * 16 + index;

            if ((changed >> index) & 1)
                sTexturePalette[p] = ((want[bank] >> index) & 1) ? 0 : CtrVideo_RGBA5551(sPalette[p]);
        }
        /* A version on from whatever this frame's palette update made of
         * it: its tiles are rebuilt, and the layers that hold them walked. */
        memset(sPaletteChanges[bank], 0, sizeof(sPaletteChanges[bank]));
        sPaletteChanges[bank][0] = changed;
        memset(sPaletteChanges[PAL_BG256], 0xff, sizeof(sPaletteChanges[PAL_BG256]));
        ++sPaletteVersion[bank];
        ++sPaletteVersion[PAL_BG256];
        sBgPaletteStamp = sStats.frames + 1;
        sBgWideStamp = sStats.frames + 1;
    }
}

/*
 * Why tiles were decoded into the atlas (phase F1's gate: a still scene
 * decodes nothing, and nothing is decoded that comes out as it was): new to
 * the cache or evicted, its bytes changed, or its palette. Totals per segment
 * of the profile (CtrVideo_DecodeCounts), with the decodes whose texels came
 * out identical to the slot's: those change nothing downstream.
 */
static uint32_t sDecodeNew, sDecodeBytes, sDecodePalette, sDecodeSame;
static uint32_t sDecodeFrames, sCellFrames, sDecodeFramesTiles, sCellsTotal;

void CtrVideo_DecodeCounts(uint32_t counts[8])
{
    counts[0] = sDecodeNew;
    counts[1] = sDecodeBytes;
    counts[2] = sDecodePalette;
    counts[3] = sDecodeSame;
    counts[4] = sDecodeFrames;
    counts[5] = sCellFrames;
    counts[6] = sCellsTotal;
    counts[7] = sDecodeFramesTiles;
    sDecodeNew = sDecodeBytes = sDecodePalette = sDecodeSame = 0;
    sDecodeFrames = sCellFrames = sCellsTotal = sDecodeFramesTiles = 0;
}

/* Frames with banks held and tiles that turned up against them since the
 * last call: the GPU-early log line that has them is not written in every
 * battle, and a console's log must show whether the holding ran. */
void CtrVideo_HoldCounts(uint32_t counts[2])
{
    counts[0] = sHoldSegFrames;
    counts[1] = sHoldSegViolations;
    sHoldSegFrames = sHoldSegViolations = 0;
}

static bool TilePaletteChanged(const Tile *tile, unsigned paletteId)
{
    uint32_t version = sPaletteVersion[paletteId];
    if (tile->paletteVersion == version) return false;
    /* The last change mask is sufficient only for the next version. Tiles
     * returning after multiple palette changes are conservatively rebuilt. */
    if (tile->paletteVersion + 1 != version) return true;
    bool color256 = paletteId == PAL_BG256 || paletteId == PAL_OBJ256;

    for (unsigned i = 0; i < (color256 ? 8u : 1u); ++i)
        if (tile->colors[i] & sPaletteChanges[paletteId][i]) return true;
    return false;
}

/*
 * Resolves a tile to its atlas slot, uploading it if its bytes or its palette
 * changed. Returns -1 for a tile that is entirely transparent, which draws
 * nothing. The caller builds the subtexture: a slot is a fixed square of the
 * atlas, so that is four multiplications and no shared state.
 */
/*
 * Heart & Soul: the painted strip above a battle background as it was
 * painted (CtrVideo_SetBattleTopArt), its tiles each kept: the GBA's VRAM has
 * room for only some of them, which merged the rest into look-alikes. Read
 * from here as tiles past the neighbour banks.
 */
#define PAINT_VRAM_BASE (NB_VRAM_BASE + CTR_NB_BANKS * NB_BANK_BYTES)
#define PAINT_TILES 512   /* 256 until hns636: full-colour art needs more */
/* The side strips' tiles follow the top strip's (CtrVideo_SetBattleSideArt). */
#define SIDE_TILES 2048   /* 1024 until hns637: full-colour art needs more */
/* A stage's painted picture (CtrVideo_SetStageArt) takes the whole of this
 * buffer while it is up: more tiles than a battle's two strips together. */
#define STAGE_ART_TILES 2816
static uint8_t sPaintVram[STAGE_ART_TILES * 32];
static uint16_t sPaintMap[4][64];
static uint32_t sPaintStamp;
static bool sPaintOn;

static bool sStageArtOn;

void CtrVideo_SetBattleTopArt(const void *tiles, unsigned count, const uint16_t (*map)[64])
{
    if (tiles != NULL) sStageArtOn = false;   /* its tiles are overwritten */
    sPaintOn = tiles != NULL && map != NULL && count > 0;
    if (!sPaintOn) return;
    if (count > PAINT_TILES) count = PAINT_TILES;
    memset(sPaintVram, 0, PAINT_TILES * 32);
    memcpy(sPaintVram, tiles, count * 32);
    memcpy(sPaintMap, map, sizeof(sPaintMap));
    sPaintStamp = sStats.frames + 1;
}

/*
 * Heart & Soul: the battle background's sides as painted. The 3DS shows 3
 * columns past the GBA's 240 lines on each side (at CTR_BATTLE_ZOOM, 23
 * pixels), the map's columns 61-63 and 30-32 - on the GBA the picture's
 * mirrored copy for the intro's slide, a mirror image beside the picture.
 * Their rows 0-19 drawn from these tiles instead (battle_bg.c, from
 * gen_battle_bg_sides.py), and the picture's row 14 too (columns 0-29):
 * the lines the 3DS shows under the picture, above its text box, painted
 * in the picture's own scene. 0xFFFF leaves a cell as the map has it.
 */
#define SIDE_ROWS 20
#define SIDE_WIDTH 64
static uint16_t sSideMap[SIDE_ROWS][SIDE_WIDTH];
/* Where the second screen's tiles start among the side art's (hns637,
 * CtrVideo_SetBattleSideCaughtBase): its cells - the map's columns 33-60 and
 * the slide's - keep their own tile numbers, which with this added may pass
 * the 1024 a map entry holds. */
static unsigned sSideCaughtBase;

void CtrVideo_SetBattleSideCaughtBase(unsigned base)
{
    sSideCaughtBase = base;
}
static bool sSideOn;
static bool sSlideOn;   /* the slide's own columns (CtrVideo_SetBattleSlideArt) */
/* The art goes on under the picture, rows 14-17 across it (painted down to
 * the bottom of the screen): the terrain's lines there drawn as they are,
 * not its last four repeated (BattleTerrainLine). */
static bool sSideBelow;
#define SIDE_BELOW_END 144

void CtrVideo_SetBattleSideArt(const void *tiles, unsigned count, const uint16_t (*map)[SIDE_WIDTH])
{
    if (tiles != NULL) sStageArtOn = false;
    /* The art's own palettes are the terrain's: a move's painted background
     * (CtrBattleBg_SetMoveArt) is in the GBA's banks. The terrain's load sets
     * them again after its art (CtrVideo_SetBattleArtPalettes). */
    sArtOn = false;
    sDirectOn = false;   /* and its pictures (CtrVideo_SetBattleDirectArtOn) */
    sSideOn = tiles != NULL && map != NULL && count > 0;
    sSideBelow = false;
    sSlideOn = false;   /* set again, after this, by the terrain that has it */
    if (!sSideOn) return;
    sSideCaughtBase = 0;
    if (count > SIDE_TILES) count = SIDE_TILES;
    memset(sPaintVram + PAINT_TILES * 32, 0, SIDE_TILES * 32);
    memcpy(sPaintVram + PAINT_TILES * 32, tiles, count * 32);
    memcpy(sSideMap, map, sizeof(sSideMap));
    sSideBelow = sSideMap[17][6] != 0xFFFF && sSideMap[17][6 + 29] != 0xFFFF;
    sPaintStamp = sStats.frames + 1;
}

/*
 * Heart & Soul: a stage's picture painted out to the whole top screen - the
 * title screen's, extended in Midjourney (import_title_bg.py): 50 x 30 cells
 * of its own tiles, the GBA's 240 x 160 picture in the middle at its place on
 * the stage. Drawn for the background named in place of its map and of the
 * edge tiles the margins were filled with (DrawEdgeRegion), which repeated
 * whatever stood on the picture's edge across them. In the picture's palette
 * (bank), so fades and palette effects reach it as they do the picture.
 * Map entries: the tile, 0x1000 flipped across, 0x2000 flipped down.
 */
#define STAGE_ART_COLUMNS (CTR_GAME_WIDTH / 8)
#define STAGE_ART_ROWS (CTR_GAME_HEIGHT / 8)
static uint16_t sStageArtMap[STAGE_ART_ROWS][STAGE_ART_COLUMNS];
static int sStageArtBg;
static unsigned sStageArtBank;

void CtrVideo_SetStageArt(const void *tiles, unsigned count, const uint16_t (*map)[STAGE_ART_COLUMNS],
                          int bg, unsigned bank)
{
    sStageArtOn = tiles != NULL && map != NULL && count > 0 && count <= STAGE_ART_TILES;
    if (!sStageArtOn) return;
    /* The battle's strips are gone from the buffer: set again when one starts. */
    sPaintOn = false;
    sSideOn = false;
    memset(sPaintVram, 0, sizeof(sPaintVram));
    memcpy(sPaintVram, tiles, count * 32);
    memcpy(sStageArtMap, map, sizeof(sStageArtMap));
    sStageArtBg = bg;
    sStageArtBank = bank;
    sPaintStamp = sStats.frames + 1;
}

/*
 * A move's whole-screen layer with its own strip painted above the picture
 * (Attract's hearts, from Midjourney: battle_anim_effects_2.c), drawn there in
 * place of the layer's map while it is the screen layer
 * (CtrVideo_SetBattleScreenLayer). Its tiles follow the sides' in sPaintVram;
 * its cells are 4 rows (the lowest next to the picture) by 36 columns from 24
 * pixels left of the GBA's screen, in the layer's palette bank.
 */
#define LAYER_TOP_BASE (PAINT_TILES + SIDE_TILES)
#define LAYER_TOP_TILES (STAGE_ART_TILES - LAYER_TOP_BASE)
#define LAYER_TOP_COLUMNS 36
static uint16_t sLayerTopMap[4][LAYER_TOP_COLUMNS];
static int sLayerTopBg = -1;
static unsigned sLayerTopBank;

void CtrVideo_SetBattleLayerTopArt(const void *tiles, unsigned count, const uint16_t (*map)[LAYER_TOP_COLUMNS],
                                   int bg, unsigned bank)
{
    if (tiles == NULL || map == NULL || count == 0)
    {
        sLayerTopBg = -1;
        return;
    }
    sStageArtOn = false;
    if (count > LAYER_TOP_TILES) count = LAYER_TOP_TILES;
    memcpy(sPaintVram + LAYER_TOP_BASE * 32, tiles, count * 32);
    memcpy(sLayerTopMap, map, sizeof(sLayerTopMap));
    sLayerTopBg = bg;
    sLayerTopBank = bank;
    sPaintStamp = sStats.frames + 1;
}

/* Whether the battle terrain has art painted round it (battle_script_commands.c). */
bool CtrVideo_BattleSideArtOn(void) { return sSideOn; }

/*
 * A move's background drawn with its painted surroundings: only at rest. Many
 * of them slide across the screen for the move (the speed lines, the falling
 * fire), and a painted frame would stand still round a moving picture; then
 * the map alone is drawn, carried on across the view.
 */
static bool MoveBgPlain(void)
{
    if (!CtrBattleBg_MoveBgShown()) return false;
    return !CtrBattleBg_MoveArtShown() || (Reg(0x1c) & 511) || (Reg(0x1e) & 511);
}

/*
 * The intro's slide (BattleIntroSlide1-3) starts on the map's second screen
 * and ends on its first, and each has its own painting (battle_bg.c fuses
 * them: the second's between the first's margins, columns 33-60). Columns
 * 61-63 belong to both: the first screen's left margin, the second's right
 * end. The upper half starts with them at the right edge of the view, beside
 * the second screen - where the first's margin, the forest's trunks, stood
 * out of place - and they leave it at once, to come back at the left edge as
 * the slide ends: the second screen's art while that half's scroll is still
 * far out, the first's from then on, changed while out of sight.
 */
static uint16_t sSlideSide[SIDE_ROWS][8], sSlideTop[4][8];
/* hns755 (Fable 23:20): DrawBattleBg draws only map columns lo-hi (0-63)
 * when lo >= 0 - the slide's columns 61-63 over the kept picture. */
static int sCellColLo = -1, sCellColHi = -1;
static bool sSlideOn;
static int sBattleBgScrollX;

void CtrVideo_SetBattleSlideArt(const uint16_t (*side)[8], const uint16_t (*top)[8])
{
    sSlideOn = side != NULL && top != NULL;
    if (!sSlideOn) return;
    memcpy(sSlideSide, side, sizeof(sSlideSide));
    memcpy(sSlideTop, top, sizeof(sSlideTop));
}

/*
 * The second screen's own cell for a map column, or -1: 0-3 for columns
 * 29-32 (its left margin and its picture's first column), 4-6 for 61-63 (its
 * picture's last column and its right margin), 7 for column 0 (the margin's
 * end). During the slide only 61-63, as above. With the map at rest on its
 * second screen (scrolled 256: a caught Pokemon shown on it, when its Pokedex
 * page is not) all of them - the first screen's margins stood round it, tree
 * trunks down the right edge.
 */
static int SlideColumn(unsigned column)
{
    int k = column >= 29 && column <= 32 ? (int)column - 29 : column >= 61 && column <= 63 ? (int)column - 57
          : column == 0 ? 7 : -1;

    if (!sSlideOn || k < 0) return -1;
    if (sBattleBgScrollX >= 0)
        return k >= 4 && k <= 6 && sBattleBgScrollX >= 128 && sBattleBgScrollX <= 256 ? k : -1;
    return (Reg(0x1c) & 511) == 256 ? k : -1;
}

/* The painted strip's cell above the picture, row r of its four. */
static unsigned PaintTopArt(int r, unsigned column)
{
    int k;

    column &= 63;
    k = SlideColumn(column);
    return k >= 0 ? sSlideTop[r][k] : sPaintMap[r][column];
}

/* The side art at a map cell of BG3, or 0xFFFF; the second screen's cells
 * with SIDE_CAUGHT set (their tile numbers from sSideCaughtBase). */
#define SIDE_CAUGHT 0x10000u
static unsigned SideArt(unsigned column, int row)
{
    int k;

    /* A move's background in BG3 (LoadMoveBg) is drawn as it is. */
    if (!sSideOn || row < 0 || row >= SIDE_ROWS || MoveBgPlain()) return 0xFFFF;
    k = SlideColumn(column);
    if (k >= 0) return sSlideSide[row][k] == 0xFFFF ? 0xFFFF : sSlideSide[row][k] | SIDE_CAUGHT;
    if (column >= 61 && column <= 63) k = (int)column - 61;
    else if (column >= 30 && column <= 32) k = (int)column - 27;
    else if (column < 30) k = 6 + (int)column;
    /* The map's mirror image of the picture (the intro's sliding halves). */
    else if (column >= 33 && column <= 60) k = 36 + (int)column - 33;
    else return 0xFFFF;
    return sSideMap[row][k] == 0xFFFF || k < 36 ? sSideMap[row][k] : sSideMap[row][k] | SIDE_CAUGHT;
}

static const uint8_t *TileBytes(unsigned address)
{
    if (address >= PAINT_VRAM_BASE)
        return sPaintVram + (address - PAINT_VRAM_BASE);
    if (address >= NB_VRAM_BASE)
        return &sNbVram[0][0] + (address - NB_VRAM_BASE);
    return sMemory.vram + address;
}

/* GetTileSlot's note of a BG tile's bank, off its usual path. */
static __attribute__((noinline)) void BankNote(unsigned bank, bool color256, unsigned address)
{
    if (color256)
    {
        sBankSeen |= 0x10000u;
        if (sBattle || sLayerNoteLeak) sLayerBanks[sDrawBg] |= 0x10000u;
        else sLayerOut[sDrawBg] |= 0x10000u;
        return;
    }
    /* hns741 (Fable 12-03 20:20, chosen by the user 20:08): on an Old 3DS, in
     * a battle, a bank-0 tile on BG3 that is one flat colour (TallGrassModern's
     * filler, tile 230, rows 15-24: behind the text box or below the screen on
     * a GBA) is not noted against the layer. It kept BG3 "mixed", so every
     * flash step decoded the terrain's atlas cells again (draw ~26 ms every
     * other frame, and the sound's last underruns on the same frames). BG3 is
     * then banks 2-3, held and tinted. A New 3DS is left as it was. */
    if (bank == 0 && sDrawBg == 3 && sBattle && !CtrPlatform_IsNew3DS())
    {
        /* Read each time (32 bytes): the tile at an address changes between
         * battles. */
        static bool flatLogged;
        bool flat = false;

        if (address != 0)
        {
            const uint8_t *t = TileBytes(address);
            unsigned i = 1;

            if ((t[0] >> 4) == (t[0] & 15))
                while (i < 32 && t[i] == t[0]) ++i;
            flat = i == 32;
        }
        if (flat)
        {
            if (!flatLogged)
            {
                flatLogged = true;
                CtrLog_Write(CTR_LOG_VIDEO, "held palettes: BG3's flat bank-0 tile at %05x left out of the layer "
                             "(Old 3DS, f=%lu)", address, (unsigned long)sStats.frames);
            }
            return;
        }
    }
    sBankSeen |= 1u << bank;
    if (sDrawBg == 4 && sBattle && !sOtherLogged && CtrLog_DebugMarker())
    {
        /* A bank noted with no layer being drawn: "other" in the holding
         * line, which HoldUpdate never holds. */
        sOtherLogged = true;
        CtrLog_Write(CTR_LOG_VIDEO, "bank %u noted outside a layer f=%lu address %05x",
                     bank, (unsigned long)sStats.frames, address);
    }
    if (bank == 0 && sDrawBg == 3 && sBattle && !sBank0Logged && !(sLayerBanks[3] & 1u) && CtrLog_DebugMarker())
    {
        /* Which tile it is, where BG3's map has it (palette 0), and what it
         * holds: the tile that keeps BG3 from being tinted whole. */
        unsigned bgcnt = Reg(0x0E), charBase = ((bgcnt >> 2) & 3) * 0x4000, screenBase = ((bgcnt >> 8) & 31) * 0x800;
        unsigned size = bgcnt >> 14, blocks = size == 0 ? 1 : size == 3 ? 4 : 2;
        unsigned tile = address >= charBase && address < 0x10000 ? (address - charBase) / 32 : 0xFFFF;
        unsigned found = 0, firstAt = 0xFFFF;
        const uint8_t *b = address < 0x18000 ? sMemory.vram + address : NULL;

        for (unsigned i = 0; i < blocks * 1024 && screenBase + i * 2 < 0x10000; ++i)
        {
            uint16_t e = sMemory.vram[screenBase + i * 2] | sMemory.vram[screenBase + i * 2 + 1] << 8;

            if ((e & 0x3FF) == tile && !(e >> 12))
            {
                if (!found++) firstAt = i;
            }
        }
        sBank0Logged = true;
        CtrLog_Write(CTR_LOG_VIDEO, "bank-0 tile on BG3 f=%lu address %05x (char base %05x, tile %u) bgcnt %04x; "
                     "in BG3's map %u times, first at entry %u (block %u, col %u, row %u); bytes %08lx %08lx %08lx %08lx "
                     "%08lx %08lx %08lx %08lx; bank 0 colours %04x %04x %04x %04x",
                     (unsigned long)sStats.frames, address, charBase, tile, bgcnt, found, firstAt,
                     firstAt / 1024, firstAt % 32, (firstAt % 1024) / 32,
                     b ? (unsigned long)(b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24) : 0ul,
                     b ? (unsigned long)(b[4] | b[5] << 8 | b[6] << 16 | (uint32_t)b[7] << 24) : 0ul,
                     b ? (unsigned long)(b[8] | b[9] << 8 | b[10] << 16 | (uint32_t)b[11] << 24) : 0ul,
                     b ? (unsigned long)(b[12] | b[13] << 8 | b[14] << 16 | (uint32_t)b[15] << 24) : 0ul,
                     b ? (unsigned long)(b[16] | b[17] << 8 | b[18] << 16 | (uint32_t)b[19] << 24) : 0ul,
                     b ? (unsigned long)(b[20] | b[21] << 8 | b[22] << 16 | (uint32_t)b[23] << 24) : 0ul,
                     b ? (unsigned long)(b[24] | b[25] << 8 | b[26] << 16 | (uint32_t)b[27] << 24) : 0ul,
                     b ? (unsigned long)(b[28] | b[29] << 8 | b[30] << 16 | (uint32_t)b[31] << 24) : 0ul,
                     sMemory.palette[0], sMemory.palette[1], sMemory.palette[2], sMemory.palette[3]);
    }
    if (bank == 0 && sDrawBg == 3 && !(LAYER_NOTED(3) & 1u))
    {
        /* hns758: where BG3's last bank-0 note came from, for the refusal
         * line (hns762: no map scan). */
        sB0Last.frame = sStats.frames;
        sB0Last.address = address;
        sB0Last.battle = sBattle;
        sB0Last.centred = sCentred;
        sB0Last.scene = (uint32_t)CtrProf_Scene();
    }
    /* hns760 (Fable 12-05 04:10): noted against a layer only in a battle.
     * HoldUpdate clears the layers only on frames outside a battle, before
     * they are drawn, so a note made on such a frame - the console draws one
     * in the middle of the reshow after a menu, with the battle's BG3 on -
     * was carried into the battle: BG3 with bank 0, never held, and each
     * send-out flash after it composed again at every step. */
    if (sBattle || sLayerNoteLeak) sLayerBanks[sDrawBg] |= 1u << bank;
    else sLayerOut[sDrawBg] |= 1u << bank;
    if (sHoldOn)
    {
        bool held = (sHeldBanks >> bank) & 1, tinted = sDrawBg < 4 && sLayerTintY[sDrawBg];

        if (held != tinted || (held && (sBankFadeY[bank] != sLayerTintY[sDrawBg]
                                        || sBankFadeTo[bank] != sLayerTintTo[sDrawBg])
                               && !(sBankFadeTo[bank] == FADE_SUB && sLayerTintTo[sDrawBg] == FADE_SUB
                                    && sBankFadeY[bank] < sLayerTintY[sDrawBg] && BankBlack(bank))))
        {
            ++sHoldSegViolations;
            if (!sHoldViolations++ || sHoldCooldown <= sStats.frames)
                CtrLog_Write(CTR_LOG_VIDEO, "held palettes: a tile of bank %u on layer %u against them "
                             "(held %04lx, frame %lu); real colours for a while", bank, sDrawBg,
                             (unsigned long)sHeldBanks, (unsigned long)sStats.frames);
            sHoldCooldown = sStats.frames + 300;
        }
    }
}

static int GetTileSlot(unsigned address, unsigned bank, bool color256)
{
    if (address >= NB_VRAM_BASE)
    {
        if (color256 || address + 32 > PAINT_VRAM_BASE + sizeof(sPaintVram))
        {
            Error(1, "neighbour tile outside its banks");
            return -1;
        }
    }
    else if (address + (color256 ? 64 : 32) > 0x18000)
    {
        Error(1, "tile outside logical VRAM");
        address = 0;
    }
    /* hns693: a cell of the 8-bit picture: drawn from its own texture. */
    if (bank == PAL_DIRECT && !color256 && sDirectOn && DirectTexReady())
    {
        bool fx, fy;
        int cell;

        cell = DirectDecode(TileBytes(address), &fx, &fy);
        if (cell < 0) return -1;
        /* hns701: the transform's tables when it has changed, and the part
         * this cell is in when it is out of date (the other part waits until
         * a cell of it is drawn). hns703: columns 36-37 are in both parts,
         * fresh if either is; with both out of date the battle part is made
         * (Fable's 23:35 rule said the caught part, but a 3D battle draws a
         * cell of 36-37 before any of 0-35, so that made both parts every
         * flash step in Azahar: part 1, then part 0). */
        /* hns705: a 3D battle also draws cells of the caught part: in
         * Azahar (hns705t2, not given out) 34 of them on BG3 (cells 184-1363,
         * columns 40-67) each frame the terrain is redrawn, which made part 1
         * every flash step. hns706: a stray cell of part 1 is made by itself,
         * up to 64 a change; past that (the caught screen) part 1 is made
         * whole. */
        if (sDirectTexDirty) DirectTexLut();
        if (sDirectCellGen[cell] != sDirectGen)
        {
            unsigned column = (unsigned)(cell % (DIRECT_W / 8));

            if (column <= 37)
                DirectTexUpdate(0);
            else if (sDirectStrays < 64 && sDirectTiled != NULL)
            {
                ++sDirectStrays;
                DirectTexCell((unsigned)cell);
            }
            else
                DirectTexUpdate(1);
        }
        /* Counted as BG palette 2, as the atlas's cells of it are (below). */
        if (!sTileProbe && (sHoldOn || !(LAYER_NOTED(sDrawBg) & sBankSeen & 4u))) BankNote(2, false, address);
        return DIRECT_SLOT + cell * 4 + (fx ? 1 : 0) + (fy ? 2 : 0);
    }
    unsigned paletteId = color256 ? PAL_BG256 + (bank >= 16) : bank;
    uint32_t key = (address / 32) * PAL_KEYS + paletteId + 1;
    unsigned hash = (key * 2654435761u) & (HASH_COUNT - 1);
    while (sHash[hash] && sTiles[sHash[hash] - 1].key != key)
        hash = (hash + 1) & (HASH_COUNT - 1);
    if (!sHash[hash])
    {
        if (sUsed == CACHE_COUNT)
            CtrPlatform_Fatal("VIDEO tile cache exhausted in a single frame");
        sHash[hash] = ++sUsed;
        sTiles[sUsed - 1] = (Tile){.key = key};
    }
    unsigned slot = sHash[hash] - 1;
    Tile *tile = &sTiles[slot];
    if (!tile->valid || tile->checked != sStats.frames + 1)
    {
        unsigned bytes = color256 ? 64 : 32;
        /* Compared now whatever follows: the tile records this token, so its
         * block must be (see SyncBlock). */
        uint32_t stamp = address >= PAINT_VRAM_BASE ? sPaintStamp
                       : address >= NB_VRAM_BASE ? sNbStamp[(address - NB_VRAM_BASE) / NB_BANK_BYTES]
                                                 : SyncBlock(address / VRAM_BLOCK);
        /* A tile's bytes sit in one block: unchanged since it was last
         * checked, they need no comparing. */
        bool fresh = !tile->valid, palette = !fresh && TilePaletteChanged(tile, paletteId);

        if (fresh || palette
            || (stamp > tile->checked
                && memcmp(tile->bytes, TileBytes(address), bytes)))
        {
            if (fresh) ++sDecodeNew;
            else if (palette) ++sDecodePalette;
            else ++sDecodeBytes;
            memcpy(tile->bytes, TileBytes(address), bytes);
            unsigned paletteBase = color256 ? (bank >= 16 ? 256 : 0)
                                 : bank >= PAL_ART ? ART_PALETTE_BASE + (bank - PAL_ART) * 16
                                 : bank >= PAL_NB ? NB_PALETTE_BASE + (bank - PAL_NB) * 16
                                 : bank >= PAL_EXT ? 512 + (bank - PAL_EXT) * 16 : bank * 16;
            uint16_t *dest = (uint16_t *)sAtlas.data + slot * 64;
            uint16_t before[64];

            /* What the slot held: a decode that comes out the same - a
             * palette changed and changed back, the cache's conservative
             * rebuild - keeps the tile's serial, so no layer cell holding it
             * is drawn again. */
            if (!fresh)
                memcpy(before, dest, sizeof(before));
            memset(tile->colors, 0, sizeof(tile->colors));
            if (paletteId == PAL_DIRECT)
            {
                bool fx, fy;
                int cell = DirectDecode(tile->bytes, &fx, &fy);

                tile->visible = false;
                tile->colors[0] = 1;
                if (!sDirectLutValid) DirectLutMake();
                /* hns772: one word a pixel, in the atlas's order (the same
                 * colours as the loop below, which is kept for decodecheck.txt
                 * and for no packed cells). */
                if (cell >= 0 && sDirectPacked != NULL)
                {
                    const uint32_t *src = sDirectPacked + cell * 64;
                    const uint8_t *map = sDirectFlipAt[(fx ? 1 : 0) | (fy ? 2 : 0)];
                    bool any = false;

                    for (unsigned m = 0; m < 64; ++m)
                    {
                        uint32_t s = src[map[m]];

                        if (!(s & 0x8000))
                        {
                            dest[m] = 0;
                            continue;
                        }
                        const uint16_t (*lut)[32] = sDirectLut[s >> 16];

                        dest[m] = lut[0][s & 31] | lut[1][(s >> 5) & 31] | lut[2][(s >> 10) & 31] | 1;
                        any = true;
                    }
                    tile->visible = any;
                    if (DirectDecodeCheck())
                    {
                        uint16_t fast[64];

                        memcpy(fast, dest, sizeof(fast));
                        for (unsigned pixel = 0; pixel < 64; ++pixel)
                        {
                            unsigned x = pixel & 7, y = pixel >> 3;
                            unsigned at = (fy ? 7 - y : y) * 8 + (fx ? 7 - x : x);
                            uint16_t c = sDirectColor[cell * 64 + at];
                            uint16_t want = 0;

                            if (c & 0x8000)
                            {
                                const uint16_t (*lut)[32] =
                                    sDirectLut[(sDirectRef[cell * 32 + at / 2] >> ((at & 1) * 4)) & 15];
                                want = lut[0][c & 31] | lut[1][(c >> 5) & 31] | lut[2][(c >> 10) & 31] | 1;
                            }
                            if (fast[sMorton[pixel]] != want) ++sDirectCheckBad;
                        }
                        ++sDirectCheckCells;
                    }
                }
                else
                for (unsigned pixel = 0; pixel < 64; ++pixel)
                {
                    unsigned x = pixel & 7, y = pixel >> 3;
                    unsigned at = (fy ? 7 - y : y) * 8 + (fx ? 7 - x : x);
                    uint16_t c = cell >= 0 ? sDirectColor[cell * 64 + at] : 0;

                    if (!(c & 0x8000))
                    {
                        dest[sMorton[pixel]] = 0;
                        continue;
                    }
                    const uint16_t (*lut)[32] = sDirectLut[(sDirectRef[cell * 32 + at / 2] >> ((at & 1) * 4)) & 15];

                    dest[sMorton[pixel]] = lut[0][c & 31] | lut[1][(c >> 5) & 31] | lut[2][(c >> 10) & 31] | 1;
                    tile->visible = true;
                }
                DirectDecodeNote();
            }
            else if (!color256 && sMortonPairs)
            {
                /*
                 * Hundreds of these a frame when a map's tiles change (a
                 * warp, a connection to another tileset): the 16 colours in
                 * hand with index 0 clear, a byte's two pixels as one word,
                 * and the colours used as one mask.
                 */
                const uint16_t *source = sTexturePalette + paletteBase;
                uint32_t lut[16], used = 0;
                uint32_t *dest32 = (uint32_t *)dest;

                lut[0] = 0;
                for (unsigned i = 1; i < 16; ++i)
                    lut[i] = source[i];
                for (unsigned pair = 0; pair < 32; ++pair)
                {
                    unsigned byte = tile->bytes[pair], lo = byte & 15, hi = byte >> 4;

                    dest32[sMortonPair[pair]] = lut[lo] | lut[hi] << 16;
                    used |= (1u << lo) | (1u << hi);
                }
                used &= ~1u;
                tile->colors[0] = used;
                tile->visible = used != 0;
            }
            else
            {
                tile->visible = false;
                for (unsigned pixel = 0; pixel < 64; ++pixel)
                {
                    unsigned index = color256 ? tile->bytes[pixel]
                        : (tile->bytes[pixel / 2] >> ((pixel & 1) * 4)) & 15;
                    dest[sMorton[pixel]] = index ? sTexturePalette[paletteBase + index] : 0;
                    if (index)
                    {
                        tile->visible = true;
                        tile->colors[index / 32] |= 1u << (index & 31);
                    }
                }
            }
            /* C3D_FrameEnd(0) flushes linear memory once before submitting
             * the queue, including this atlas and Citro2D's geometry. A
             * separate GSP service call per tile costs hundreds of calls
             * per palette-animation frame without improving visibility. */
            tile->valid = true;
            if (!fresh && memcmp(before, dest, sizeof(before)) == 0)
                ++sDecodeSame;
            else
            {
                tile->serial = ++sTileSerial;
                ++sStats.uploads;
            }
        }
        tile->paletteVersion = sPaletteVersion[paletteId];
        tile->checked = sStats.frames + 1;
    }
    if (!tile->visible) return -1;
    /* The BG bank of a tile that shows something: for the kept scenery
     * (sSceneBanks) and the held banks. Nearly always one seen already. */
    /* The painted background's own palettes follow BG palette 2: counted as
     * it, for the kept scenery and the held banks (its tint). */
    if (bank >= PAL_ART && !color256)
        bank = 2;
    if (bank < 16)
    {
        uint32_t bit = color256 ? 0x10000u : 1u << bank;

        /* A probe (MeasureStill, TransitionLayersPresent) looks a tile up
         * without drawing it: noted, it would land in the banks drawn
         * outside a layer and keep them from being held (Fable, 16:10). */
        if (!sTileProbe && (sHoldOn || !(LAYER_NOTED(sDrawBg) & sBankSeen & bit))) BankNote(bank, color256, address);
    }
    else if (bank >= PAL_NB && !color256)
        sBankSeen |= 0x20000u;
    return (int)slot;
}

/* hns693: where a cell of the 8-bit picture sits in its texture, and its own
 * flips folded into the asked ones. */
static void DirectCellPlace(int slot, unsigned *tileX, unsigned *tileY, bool *flipX, bool *flipY)
{
    unsigned code = (unsigned)(slot - DIRECT_SLOT), cell = code >> 2;

    *tileX = (cell % (DIRECT_W / 8)) * 8;
    *tileY = (cell / (DIRECT_W / 8)) * 8;
    *flipX ^= (code & 1) != 0;
    *flipY ^= (code & 2) != 0;
}

static void DrawSlotTinted(int slot, float x, float y, bool flipX, bool flipY, const C2D_ImageTint *tint)
{
    if (slot >= DIRECT_SLOT)
    {
        unsigned tileX, tileY;

        DirectCellPlace(slot, &tileX, &tileY, &flipX, &flipY);
        const float inS = TILE_INSET / 1024.0f, inT = TILE_INSET / 256.0f;   /* hns944 */
        Tex3DS_SubTexture sub = {8, 8, tileX / 1024.0f + inS, 1.0f - tileY / 256.0f - inT,
                                 (tileX + 8) / 1024.0f - inS, 1.0f - (tileY + 8) / 256.0f + inT};

        if (++sStats.tiles >= MAX_DRAWS - 32)
        {
            Error(2, "GPU geometry budget exceeded");
            return;
        }
        if (!C2D_DrawImageAt((C2D_Image){&sDirectTex, &sub}, x, y, 0, tint, flipX ? -1 : 1, flipY ? -1 : 1))
            Error(3, "Citro2D geometry submission failed");
        return;
    }
    unsigned tileX = ((unsigned)slot % (ATLAS_SIZE / 8)) * 8;
    unsigned tileY = ((unsigned)slot / (ATLAS_SIZE / 8)) * 8;
    const float in = TILE_INSET / ATLAS_SIZE;   /* hns944, as FastQuad */
    Tex3DS_SubTexture sub = {8, 8, tileX / (float)ATLAS_SIZE + in,
        1.0f - tileY / (float)ATLAS_SIZE - in,
        (tileX + 8) / (float)ATLAS_SIZE - in, 1.0f - (tileY + 8) / (float)ATLAS_SIZE + in};

    if (++sStats.tiles >= MAX_DRAWS - 32)
    {
        Error(2, "GPU geometry budget exceeded");
        return;
    }
    if (!C2D_DrawImageAt((C2D_Image){&sAtlas, &sub}, x, y, 0, tint,
                         flipX ? -1 : 1, flipY ? -1 : 1))
        Error(3, "Citro2D geometry submission failed");
}

/*
 * A tile of a sprite drawn through its affine matrix: stretched over a
 * fraction of a pixel more on every side, the whole tile still, so that
 * where the matrix puts the edge between two tiles between screen pixels
 * they overlap there rather than leave the pixel to neither - a line across
 * a mon shrinking or growing (sent out, evolving) otherwise.
 */
#define AFFINE_TILE_OVERLAP 0.15f
#define AFFINE_TILE_INSET TILE_INSET

static void DrawSlotAffine(int slot, float x, float y)
{
    if (slot >= DIRECT_SLOT) { DrawSlotTinted(slot, x, y, false, false, &sTint); return; }
    unsigned tileX = ((unsigned)slot % (ATLAS_SIZE / 8)) * 8;
    unsigned tileY = ((unsigned)slot / (ATLAS_SIZE / 8)) * 8;
    /* Sampled a hair inside the tile, too: nearest sampling at its very edge
     * under the matrix can land on the next slot of the atlas, another tile
     * or none - a speck or a line at the seam. */
    const float in = AFFINE_TILE_INSET;
    Tex3DS_SubTexture sub = {8, 8, (tileX + in) / (float)ATLAS_SIZE,
        1.0f - (tileY + in) / (float)ATLAS_SIZE,
        (tileX + 8 - in) / (float)ATLAS_SIZE, 1.0f - (tileY + 8 - in) / (float)ATLAS_SIZE};
    float scale = (8.0f + 2 * AFFINE_TILE_OVERLAP) / 8.0f;

    if (++sStats.tiles >= MAX_DRAWS - 32)
    {
        Error(2, "GPU geometry budget exceeded");
        return;
    }
    if (!C2D_DrawImageAt((C2D_Image){&sAtlas, &sub}, x - AFFINE_TILE_OVERLAP, y - AFFINE_TILE_OVERLAP, 0, &sTint,
                         scale, scale))
        Error(3, "Citro2D geometry submission failed");
}

static void DrawSlot(int slot, float x, float y, bool flipX, bool flipY)
{
    DrawSlotTinted(slot, x, y, flipX, flipY, &sTint);
}

static bool sDayNightObject;
static bool sDayNightEnv;
/*
 * A background that blends, in front of a group of sprites, drawn into the
 * group's slot over its sprites (SlotsCompose): the GBA's EVA x layer + EVB x
 * sprite, in two passes of the layer alone. SLOT_BLEND_UNDER scales what the
 * slot holds under the layer's pixels by EVB; SLOT_BLEND_OVER adds EVA x the
 * layer where the slot holds a sprite (its alpha, one bit), nothing where it
 * holds nothing - the scenery under the slot has the layer blended already.
 */
enum { SLOT_BLEND_NONE, SLOT_BLEND_UNDER, SLOT_BLEND_OVER };
static unsigned sSlotBlendPass;

static void Blend(unsigned layer, bool effects, bool semiTransparent)
{
    /*
     * This flushes the batch and rewrites the blend state, so it costs a GPU
     * draw call. The registers it reads are fixed for the frame, and nothing
     * between two calls touches the blend state, so asking for the same
     * configuration again is a no-op: an overworld frame with forty sprites
     * asked for it forty times.
     */
    const CtrDayNightLight *light = CtrDayNight_Get();
    bool night = (light->rgb[0] != 1.0f || light->rgb[1] != 1.0f || light->rgb[2] != 1.0f)
              && !sInLayerTexture && !sStage && !sCentred && !sBattle && CtrGame_IsOverworld()
              && ((layer >= 1 && layer <= 3) || (layer == 4 && sDayNightObject));
    unsigned pass = sInLayerTexture ? SLOT_BLEND_NONE : sSlotBlendPass;
    /* hns754: the fast fade's subtraction differs by the target's depth. */
    bool eightBit = !(sSceneOn && sSceneOn->frameBuf.colorFmt == GPU_RB_RGBA5551);
    unsigned key = layer | (effects << 8) | (semiTransparent << 9) | (night << 10) | (pass << 11) | (eightBit << 14)
                 | (layer == 4 && sFogThin < 1.0f ? ((unsigned)(sFogThin * 255.0f) + 1u) << 16 : 0u);

    if (key == sBlendKey) return;
    sBlendKey = key;

    C2D_Flush();
    if (sDayNightEnv)
    {
        C3D_TexEnvInit(C3D_GetTexEnv(4));
        C3D_TexEnvInit(C3D_GetTexEnv(5));
        sDayNightEnv = false;
    }
    C3D_AlphaTest(true, GPU_GREATER, 0);
    if (pass != SLOT_BLEND_NONE)
    {
        unsigned control = Reg(0x50);
        bool blends = effects && ((control >> 6) & 3) == 1 && (control & (1u << layer));
        unsigned eva = Min(Reg(0x52) & 31, 16), evb = Min((Reg(0x52) >> 8) & 31, 16);

        C2D_PlainImageTint(&sTint, C2D_Color32(0, 0, 0, 255), pass == SLOT_BLEND_OVER ? 1.0f - eva / 16.0f : 0.0f);
        if (!blends)
        {
            /* Where the window turns effects off, the layer as it is. */
            if (pass == SLOT_BLEND_UNDER)
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ZERO, GPU_ONE);
            else
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ZERO, GPU_ONE, GPU_ZERO, GPU_ONE);
        }
        else if (pass == SLOT_BLEND_UNDER)
        {
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ZERO, GPU_CONSTANT_COLOR, GPU_ZERO, GPU_ONE);
            C3D_BlendingColor(C2D_Color32(evb * 255 / 16, evb * 255 / 16, evb * 255 / 16, 255));
        }
        else
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_DST_ALPHA, GPU_ONE, GPU_ZERO, GPU_ONE);
        return;
    }
    if (sObjWinPass != OBJWIN_NONE)
    {
        /* The OBJ window's surface (ObjWindowCompose) keeps a coverage
         * count in alpha: half from the window's sprites, written alone
         * and the same however many overlap, then doubled by whatever a
         * layer draws. Only both together reach the threshold the surface
         * is drawn with (ObjWindowDraw). Colours as they are, untinted. */
        C2D_PlainImageTint(&sTint, C2D_Color32(0, 0, 0, 255), 0.0f);
        if (sObjWinPass == OBJWIN_MASK)
        {
            C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_ALPHA);
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ZERO, GPU_ONE, GPU_CONSTANT_ALPHA, GPU_ZERO);
            C3D_BlendingColor(C2D_Color32(0, 0, 0, 0x80));
        }
        else
        {
            C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_DST_ALPHA, GPU_ONE);
        }
        return;
    }
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA,
                  GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
    unsigned control = Reg(0x50), effect = (control >> 6) & 3;
    /* The palette fade (UpdatePalette) is on a background whatever the
     * windows say; the brightness effect of BLDY replaces it below. */
    bool paletteTint = sPaletteFade > 0 && !sInLayerTexture && (layer < 4 || layer == 5);
    uint32_t fadeTo = CtrVideo_RGBA8(sPaletteFadeColor, true);
    float fadeBy = paletteTint ? sPaletteFade : 0;

    unsigned subtract = 0;

    /* A layer of held banks (sHeldBanks), by their fade. */
    if (!paletteTint && layer < 4 && sLayerTintY[layer] && !sInLayerTexture)
    {
        /* hns754 (Fable 22:10): on the 5551 scene 8c + (c >> 2) - 16k cuts
         * back to c - 2k; on an 8-bit target (the strips, the box) the
         * (c >> 2) stays, so k/2 more lands it within 1 of 255 of that. */
        if (sLayerTintTo[layer] == FADE_SUB)
            subtract = 16u * sLayerTintY[layer] + (eightBit ? sLayerTintY[layer] / 2u : 0u);
        else
        {
            fadeTo = CtrVideo_RGBA8(sLayerTintTo[layer], true);
            fadeBy = sLayerTintY[layer] / 16.0f;
        }
    }
    /* Left to whoever places what is being composed (BattleSceneCompose). */
    if (sTintDefer && layer < 4) fadeBy = 0, subtract = 0;
    C2D_PlainImageTint(&sTint, C2D_Color32(fadeTo >> 24, fadeTo >> 16, fadeTo >> 8, 255), fadeBy);
    /* hns753: the fast fade's step, after everything else the layer's
     * colour goes through (stage 5, cleared on the next Blend). */
    if (subtract && !night)
    {
        C3D_TexEnv *env = C3D_GetTexEnv(5);

        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(env, C3D_RGB, GPU_SUBTRACT);
        C3D_TexEnvSrc(env, C3D_Alpha, GPU_PREVIOUS, GPU_PRIMARY_COLOR, GPU_PRIMARY_COLOR);
        C3D_TexEnvFunc(env, C3D_Alpha, GPU_REPLACE);
        C3D_TexEnvColor(env, C2D_Color32(subtract, subtract, subtract, 255));
        sDayNightEnv = true;
    }
    if (night)
    {
        C3D_TexEnv *env = C3D_GetTexEnv(4);

        C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_CONSTANT);
        C3D_TexEnvFunc(env, C3D_RGB, GPU_MODULATE);
        C3D_TexEnvColor(env, C2D_Color32((unsigned)(light->rgb[0] * 255 + 0.5f),
                                       (unsigned)(light->rgb[1] * 255 + 0.5f),
                                       (unsigned)(light->rgb[2] * 255 + 0.5f), 255));
        float fade = paletteTint ? sPaletteFade : 0.0f;
        uint32_t color = C2D_Color32(fadeTo >> 24, fadeTo >> 16, fadeTo >> 8, (unsigned)(fade * 255));

        if (effects && (control & (1u << layer)) && effect >= 2)
        {
            unsigned channel = effect == 2 ? 255 : 0;

            fade = Min(Reg(0x54), 16) / 16.0f;
            color = C2D_Color32(channel, channel, channel, (unsigned)(fade * 255));
        }
        float fadeRgb[3] = {(color & 255u) / 255.0f, ((color >> 8) & 255u) / 255.0f,
                            ((color >> 16) & 255u) / 255.0f};
        CtrDayNightLight moonLight = *light;

        if (!paletteTint)
            moonLight.glow *= 1.0f - sPaletteFade;
        CtrDayNightBlend moon = CtrDayNight_Moonlight(&moonLight, fade, fadeRgb);

        color = C2D_Color32((unsigned)(moon.rgb[0] * 255.0f + 0.5f),
                           (unsigned)(moon.rgb[1] * 255.0f + 0.5f),
                           (unsigned)(moon.rgb[2] * 255.0f + 0.5f),
                           (unsigned)(moon.amount * 255.0f + 0.5f));
        env = C3D_GetTexEnv(5);
        C3D_TexEnvSrc(env, C3D_RGB, GPU_CONSTANT, GPU_PREVIOUS, GPU_CONSTANT);
        C3D_TexEnvOpRgb(env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
        C3D_TexEnvFunc(env, C3D_RGB, GPU_INTERPOLATE);
        C3D_TexEnvColor(env, color);
        sDayNightEnv = true;
        C2D_PlainImageTint(&sTint, C2D_Color32(0, 0, 0, 255), 0);
    }
    /* A semi-transparent sprite blends even where the window turns colour
     * effects off: the overworld keeps WIN0 over the whole screen without
     * them, and its fog and clouds are still see-through on the GBA. */
    if (!effects && !semiTransparent) return;
    if ((effect == 1 && (control & (1u << layer))) || semiTransparent)
    {
        /* GPU implements independently clamped EVA/EVB (not 1-EVA).
         * Valid for the title's BG1 over BG0/backdrop; arbitrary interleaved
         * target-2 masks are a phase-6 per-pixel effect, reported below. */
        if ((control >> 8) & 63)
        {
            unsigned eva = Min(Reg(0x52) & 31, 16) * 255 / 16;
            unsigned evb = Min((Reg(0x52) >> 8) & 31, 16) * 255 / 16;
            unsigned whiteFade = semiTransparent ? CtrPalette_WhiteFadeLevel() : 0;

            /*
             * The overworld's shadows blend 13 + 7 sixteenths: over 1, so a
             * shadow paled by a fade from white, over paled ground, came out
             * brighter than either - a white glow under every sprite as a
             * cave let out. While such a fade is on, the weights are brought
             * to a whole, from all of it at the fade's start to none at its end.
             */
            if (whiteFade && eva + evb > 255)
            {
                unsigned sum = eva + evb;

                eva -= (eva - eva * 255 / sum) * whiteFade / 16;
                evb -= (evb - evb * 255 / sum) * whiteFade / 16;
            }
            /* hns728: a ring of thinned fog (sFogThin): less of it, more
             * of what is under it. */
            if (layer == 4 && sFogThin < 1.0f)
            {
                eva = (unsigned)(eva * sFogThin);
                evb = evb + (unsigned)((255 - (evb > 255 ? 255 : evb)) * (1.0f - sFogThin));
                if (evb > 255) evb = 255;
            }
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_CONSTANT_COLOR,
                          GPU_CONSTANT_ALPHA, GPU_ONE, GPU_ZERO);
            C3D_BlendingColor(C2D_Color32(eva, eva, eva, evb));
        }
    }
    else if ((control & (1u << layer)) && effect >= 2)
    {
        unsigned c = effect == 2 ? 255 : 0;
        if (!night)
            C2D_PlainImageTint(&sTint, C2D_Color32(c, c, c, 255), Min(Reg(0x54), 16) / 16.0f);
    }
}

static void DrawTile(unsigned address, unsigned bank, bool color256,
                     float x, float y, bool flipX, bool flipY)
{
    int slot = GetTileSlot(address, bank, color256);
    if (slot >= 0) DrawSlot(slot, x, y, flipX, flipY);
}

/*
 * Walks the tiles of a text background that cover [left, right) x [top, bottom)
 * of the screen. With a mirror axis (given doubled, -1 for none) each tile is
 * drawn reflected about it instead, flipped, so the region it lands on becomes
 * the mirror image of the one walked.
 */
/* Extra horizontal displacement of what DrawTextSpanAt draws, for a band that
 * is moved as a whole (the battle text box, DrawBattleText). */
static int sSpanShiftX, sSpanShiftY;

/* The base transform of everything composed: the current zoom. */
static void ViewBase(void)
{
    C2D_ViewReset();
    if (sZoom != 1.0f)
    {
        C2D_ViewTranslate(sOffX, sOffY);
        C2D_ViewScale(sZoom, sZoom);
    }
}

/* An affine layer's or sprite's own matrix, on top of the zoom. */
static void ViewAffine(C3D_Mtx *matrix)
{
    for (unsigned r = 0; r < 2; ++r)
        matrix->r[r] = FVec4_Scale(matrix->r[r], sZoom);
    matrix->r[0].w += sOffX;
    matrix->r[1].w += sOffY;
    C2D_ViewRestore(matrix);
}

/* The cells' and sprites' own vertex buffer (FastInit). */
typedef struct { int16_t x, y; float s, t; } FastVertex;
static FastVertex *sFastVertices;
static uint16_t *sFastIndices;
static unsigned sFastUsed;
static bool sFastReady;
static bool SpriteBatchRoom(unsigned tiles);
static void SpriteBatchFlush(void);
static void FastQuad(FastVertex *v, int x, int y, int slot, bool flipX, bool flipY);
static unsigned sSpriteCount;

/* The same tint at the four corners: what a batch can carry. */
static bool TintUniform(const C2D_ImageTint *tint)
{
    for (unsigned c = 1; c < 4; ++c)
        if (tint->corners[c].color != tint->corners[0].color || tint->corners[c].blend != tint->corners[0].blend)
            return false;
    return true;
}

/*
 * A walk's tiles in one draw, as sprites are (SpriteBatchFlush): the battle
 * scene's layers were ~1000 Citro2D quads a frame. The quads are in the
 * coordinates DrawSlot takes - Citro2D's view (ViewBase: a composition's zoom
 * and offset) is a shader uniform the GPU applies to both - so whole pixels
 * there batch, at any zoom. The tiles of one walk never overlap, so the few
 * left to Citro2D may be drawn in any order with them. TileWalkBegin says
 * whether this walk can batch at all; TileWalkSlot draws one tile;
 * TileWalkEnd sends them.
 */
/* hns693: the 8-bit picture's cells of a walk, sent after its atlas tiles
 * with the picture's texture (DirectBatchFlush). */
#define DIRECT_QUEUE 1024
static FastVertex sDirectQueue[DIRECT_QUEUE * 4];
static unsigned sDirectQueued;
static void DirectBatchFlush(void);

static bool TileWalkBegin(void)
{
    return sFastReady && TintUniform(&sTint);
}

static void TileWalkSlot(bool batch, int slot, float x, float y, bool flipX, bool flipY)
{
    if (slot >= DIRECT_SLOT)
    {
        if (batch && (float)(int)x == x && (float)(int)y == y)
        {
            unsigned tileX, tileY;

            if (sDirectQueued == DIRECT_QUEUE) DirectBatchFlush();
            DirectCellPlace(slot, &tileX, &tileY, &flipX, &flipY);
            /* hns944: inside the cell, as FastQuad. */
            const float inS = TILE_INSET / 1024.0f, inT = TILE_INSET / 256.0f;
            float s0 = tileX / 1024.0f + inS, s1 = (tileX + 8) / 1024.0f - inS;
            float t0 = 1.0f - tileY / 256.0f - inT, t1 = 1.0f - (tileY + 8) / 256.0f + inT;
            FastVertex *v = sDirectQueue + sDirectQueued++ * 4;
            int ix = (int)x, iy = (int)y;

            if (flipX) { float swap = s0; s0 = s1; s1 = swap; }
            if (flipY) { float swap = t0; t0 = t1; t1 = swap; }
            v[0] = (FastVertex){(int16_t)ix, (int16_t)iy, s0, t0};
            v[1] = (FastVertex){(int16_t)(ix + 8), (int16_t)iy, s1, t0};
            v[2] = (FastVertex){(int16_t)ix, (int16_t)(iy + 8), s0, t1};
            v[3] = (FastVertex){(int16_t)(ix + 8), (int16_t)(iy + 8), s1, t1};
            return;
        }
        DrawSlot(slot, x, y, flipX, flipY);
        return;
    }
    if (batch && (float)(int)x == x && (float)(int)y == y && SpriteBatchRoom(1))
    {
        if (++sStats.tiles >= MAX_DRAWS - 32)
        {
            Error(2, "GPU geometry budget exceeded");
            return;
        }
        FastQuad(sFastVertices + sFastUsed * 4, (int)x, (int)y, slot, flipX, flipY);
        ++sFastUsed;
        ++sSpriteCount;
        return;
    }
    DrawSlot(slot, x, y, flipX, flipY);
}

static void TileWalkEnd(bool batch)
{
    if (batch)
        SpriteBatchFlush();
    if (sDirectQueued) DirectBatchFlush();
}

static bool VramChangedAfter(unsigned address, unsigned bytes, uint32_t t);

/*
 * A walk that drew nothing - the field's text layer, most of the time - is
 * not walked again while nothing it read can have changed: the same layer,
 * scroll, rectangle and placement, and no change since to its tilemap, its
 * tiles or the background palettes. 1500 entries a frame for nothing was a
 * fifth of the voxel overlay. CTR_EMPTY_AUDIT walks anyway and logs a walk
 * that would have drawn something.
 */
typedef struct
{
    bool valid;
    unsigned control, scrollX, scrollY;
    int left, right, top, bottom, mirrorX2, mirrorY2, spanX, spanY;
    float shift, zoom, offX, offY;
    uint32_t token;
} EmptyWalk;
static EmptyWalk sEmptyWalk[4];

static bool EmptyWalkHolds(const EmptyWalk *w, const EmptyWalk *now)
{
    unsigned control = now->control, size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800, chars = ((control >> 2) & 3) * 0x4000;
    unsigned mapBytes = 0x800 << ((size & 1) + ((size >> 1) & 1));
    unsigned charBytes = (control & 128) ? 0x10000 : 0x8000;

    if (!w->valid || w->control != now->control || w->scrollX != now->scrollX || w->scrollY != now->scrollY
        || w->left != now->left || w->right != now->right || w->top != now->top || w->bottom != now->bottom
        || w->mirrorX2 != now->mirrorX2 || w->mirrorY2 != now->mirrorY2 || w->spanX != now->spanX
        || w->spanY != now->spanY || w->shift != now->shift || w->zoom != now->zoom || w->offX != now->offX
        || w->offY != now->offY)
        return false;
    if (chars + charBytes > 0x10000) charBytes = 0x10000 - chars;
    return sBgPaletteStamp <= w->token && !VramChangedAfter(map, mapBytes, w->token)
        && !VramChangedAfter(chars, charBytes, w->token);
}

/* Rows above the map's first are its first again (DrawTextBg, the trade's
 * tall picture): the link cable goes on up the top screen. */
static bool sSpanClampTop;

static void DrawTextSpanAt(unsigned bg, int left, int right, int top, int bottom,
                           int mirrorX2, int mirrorY2)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    bool color256 = (control & 128) != 0;
    unsigned scrollX = Reg(0x10 + bg * 4) & 511, scrollY = Reg(0x12 + bg * 4) & 511;

    /*
     * A tilemap entry repeats across the layer: the field overlays are mostly
     * one blank entry, and a viewport of 400x240 walks 1500 of them per layer
     * per frame. This memo turns a repeat into one comparison instead of a
     * hash probe and a revalidation, which is what a 60fps overworld needs on
     * an Old 3DS. The stamp makes it valid for this call only, so every entry
     * is still revalidated once per layer per frame.
     */
    static uint32_t sMemoStamp[1024];
    static uint16_t sMemoEntry[1024];
    static int16_t sMemoSlot[1024];
    static uint32_t sStamp;
    uint32_t stamp = ++sStamp;
    bool batch;
    uint32_t tilesBefore = sStats.tiles;
    EmptyWalk key = {true, control, scrollX, scrollY, left, right, top, bottom, mirrorX2, mirrorY2,
                     sSpanShiftX, sSpanShiftY, sLayerShift, sZoom, sOffX, sOffY,
                     /* Conservative: a block changed later this frame is a change next frame. */
                     sStats.frames};
    /* Not in a battle: its text box is walked in several cuts a frame, and a
     * cut never meets the last one's key. */
    bool cached = bg < 4 && !sBattle;
    bool empty = cached && EmptyWalkHolds(&sEmptyWalk[bg], &key);

#ifndef CTR_EMPTY_AUDIT
    if (empty)
        return;
#endif
    /* The key below records this frame's token for the tilemap, so its
     * blocks are compared now (the contract above): Read16 does not, and a
     * map changed and changed back unseen would keep a stale "empty". */
    if (cached)
        VramSyncRange(map, 0x800u << ((size & 1) + ((size >> 1) & 1)));
    batch = TileWalkBegin();

    ViewBase();
    for (int y = top / 8 - 1; y * 8 <= bottom; ++y)
    {
        int py = y * 8 - (int)(scrollY & 7);
        unsigned row = (unsigned)(y + (int)(scrollY / 8));
        unsigned rowBase;

        if (py + 8 <= top || py >= bottom) continue;
        if (sSpanClampTop && y + (int)((scrollY & ((size & 2) ? 511u : 255u)) / 8) < 0) row = 0;
        rowBase = map + CtrVideo_TextMapOffset(0, row, size);
        for (int x = left / 8 - 1; x * 8 <= right; ++x)
        {
            int px = x * 8 - (int)(scrollX & 7);
            unsigned column = (unsigned)(x + (int)(scrollX / 8)) & ((size & 1) ? 63u : 31u);
            unsigned entry, index;
            int slot;

            /* Inside the GBA area the wrap-around is kept exactly as on
             * hardware; only the margins are denied to a narrow background. */
            if (px + 8 <= left || px >= right) continue;
            /* Columns past 31 live in the next screenblock, 1024 entries on. */
            entry = Read16(rowBase + (column & 31) * 2 + (column >> 5) * 2048);
            index = entry & 1023;
            if (sFieldUi && sNbCellsAny && bg >= 1 && bg < 4 && (size & 1) && !(size & 2)
                && sNbCell[(row & 31) * 64 + column])
            {
                unsigned nb = sNbCell[(row & 31) * 64 + column], pal = entry >> 12;

                slot = pal < CTR_NB_PALETTES
                     ? GetTileSlot(NB_VRAM_BASE + (nb - 1) * NB_BANK_BYTES + index * 32,
                                   PAL_NB + (nb - 1) * CTR_NB_PALETTES + pal, false)
                     : -1;
            }
            else if (sMemoStamp[index] == stamp && sMemoEntry[index] == entry)
            {
                slot = sMemoSlot[index];
            }
            else
            {
                unsigned address = chars + index * (color256 ? 64 : 32);
                if (address >= 0x10000) { Error(4, "BG character address exceeds 64 KiB"); continue; }
                slot = GetTileSlot(address, entry >> 12, color256);
                sMemoStamp[index] = stamp;
                sMemoEntry[index] = (uint16_t)entry;
                sMemoSlot[index] = (int16_t)slot;
            }
            if (slot < 0) continue;
            {
                bool flipX = (entry & 1024) != 0, flipY = (entry & 2048) != 0;
                int dx = px, dy = py;

                if (mirrorX2 >= 0) { dx = mirrorX2 - px - 8; flipX = !flipX; }
                if (mirrorY2 >= 0) { dy = mirrorY2 - py - 8; flipY = !flipY; }
                TileWalkSlot(batch, slot, dx + sSpanShiftX + CTR_VIEW_X + sLayerShift,
                             dy + sSpanShiftY + CTR_VIEW_Y, flipX, flipY);
            }
        }
    }
    TileWalkEnd(batch);
#ifdef CTR_EMPTY_AUDIT
    if (empty && sStats.tiles != tilesBefore)
        CtrLog_Write(CTR_LOG_ERROR, "CONTRACT empty walk of BG%u drew %lu tiles", bg,
                     (unsigned long)(sStats.tiles - tilesBefore));
#endif
    if (cached)
    {
        key.valid = sStats.tiles == tilesBefore;
        sEmptyWalk[bg] = key;
    }
}

static void DrawTextSpan(unsigned bg, int left, int right, int top, int bottom)
{
    DrawTextSpanAt(bg, left, right, top, bottom, -1, -1);
}

/*
 * The scissor the window partition set for the rectangle being composed, so a
 * pass that narrows it can put it back.
 */
static bool sScissored;

/*
 * The PokéNav on the bottom screen has 240 lines for the GBA's 160, and it
 * spends them as a phone screen would: its header stays on the top edge, its
 * footer (the help bar) goes down to the bottom edge, and the rest - its
 * body - sits in the middle, the background at the back carried on in the
 * space between them. The main menu is a header (the POKéMON NAVIGATOR bar)
 * and a body; the screens under it slide that bar down as their help bar,
 * and their header is the tab of sprites naming the screen at the top.
 *
 * Each band is composed as a frame of its own (NavCompose), moved down by
 * its shift, scissored to the part of the screen it owns: the backgrounds
 * only for its lines of the picture, the backmost one (CentredLayers) over
 * all of that part, and the sprites that belong to it (NavObjectBand) whole.
 */
typedef struct
{
    /* The picture's lines [top, bottom), shown shift lines lower, and the
     * part of the bottom screen [screenTop, screenBottom) the band owns. */
    int top, bottom, shift, screenTop, screenBottom;
} NavBand;

#define NAV_BAR_LINES 32
#define NAV_HELP_TOP 144
#define NAV_BODY_SHIFT ((240 - 160) / 2)
/* How far the map's info window slides down when the map zooms out. */
#define NAV_INFO_SLIDE 96

static const NavBand sNavMain[] =
{
    {0, NAV_BAR_LINES, 0, 0, NAV_BAR_LINES + NAV_BODY_SHIFT},
    {NAV_BAR_LINES, 160, NAV_BODY_SHIFT, NAV_BAR_LINES + NAV_BODY_SHIFT, 240},
};
static const NavBand sNavSubmenu[] =
{
    {0, 0, 0, 0, NAV_BODY_SHIFT},
    {0, NAV_HELP_TOP, NAV_BODY_SHIFT, NAV_BODY_SHIFT, 240 - (160 - NAV_HELP_TOP)},
    {NAV_HELP_TOP, 160, 240 - 160, 240 - (160 - NAV_HELP_TOP), 240},
};
/* The Pokégear (CtrPokenav_Whole): the picture whole, in the middle, the
 * backmost layer carried on above and below it as the Pokédex's is - its
 * bar slides from header to help bar inside the picture as on the GBA. */
static const NavBand sNavWhole[] =
{
    {0, 160, NAV_BODY_SHIFT, 0, 240},
};
unsigned char CtrPokenav_Whole(void);
/* The bands of the last PokéNav frame, and the one being composed. */
static const NavBand *sNavBands = sNavMain;
static unsigned sNavBandCount = 2;
static const NavBand *sNavBand;
/* The sprite tiles of the header tab, [first, end): pokenav_main_menu.c. */
static unsigned sNavHeaderTiles[2];
/* The scissor's lines while a band is composed, on screen. */
static int sNavClip0, sNavClip1;
unsigned char CtrPokenav_HeaderTiles(unsigned short *first, unsigned short *end);

static void Scissor(int x0, int y0, int x1, int y1)
{
    float sx0 = (x0 + CTR_VIEW_X) * sZoom + sOffX, sx1 = (x1 + CTR_VIEW_X) * sZoom + sOffX;
    float sy0 = (y0 + CTR_VIEW_Y) * sZoom + sOffY, sy1 = (y1 + CTR_VIEW_Y) * sZoom + sOffY;

    if (sNavBand)
    {
        if (sy0 < sNavClip0) sy0 = (float)sNavClip0;
        if (sy1 > sNavClip1) sy1 = (float)sNavClip1;
        if (sy1 < sy0) sy1 = sy0;
    }
    if (sx0 < 0) sx0 = 0;
    if (sy0 < 0) sy0 = 0;
    /*
     * Straight onto the top screen (the 3D battle puts each eye's picture
     * together there, the text box composed once: RenderBattleStereo): its
     * framebuffer lies on its side, 240 across and 400 up, the screen's
     * lines running down its columns from the right. The rectangle for an
     * upright surface cut the strip above the battle's picture and the
     * ground beside its text box out of the wrong part of the screen, and
     * the scene's repeated rows showed there instead.
     */
    if (sSceneOn != NULL && (sSceneOn == sTop || sSceneOn == sTopRight))
    {
        if (sx1 > CTR_GAME_WIDTH) sx1 = CTR_GAME_WIDTH;
        if (sy1 > CTR_GAME_HEIGHT) sy1 = CTR_GAME_HEIGHT;
        if (sx1 < sx0) sx1 = sx0;
        if (sy1 < sy0) sy1 = sy0;
        C3D_SetScissor(GPU_SCISSOR_NORMAL, (unsigned)(CTR_GAME_HEIGHT - roundf(sy1)),
                       (unsigned)(CTR_GAME_WIDTH - roundf(sx1)), (unsigned)(CTR_GAME_HEIGHT - roundf(sy0)),
                       (unsigned)(CTR_GAME_WIDTH - roundf(sx0)));
        return;
    }
    C3D_SetScissor(GPU_SCISSOR_NORMAL, (unsigned)roundf(sx0), (unsigned)(sSurfaceH - roundf(sy1)),
                   (unsigned)roundf(sx1), (unsigned)(sSurfaceH - roundf(sy0)));
}

static void RestoreScissor(void)
{
    if (sScissored) Scissor(sClipX0, sClipY0, sClipX1, sClipY1);
    else C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
}

/*
 * How a stage fills the screen around its 240x160 picture. A GBA background
 * is one picture drawn for 240x160, so outside that area there is nothing the
 * game drew for it: the port fills it from the picture itself.
 *
 * - Across a background that scrolls sideways - the scenery of the bike ride,
 *   drifting clouds - the tilemap is continuous art made to wrap around, so
 *   the margins show the wrap-around, exactly as the GBA brings those columns
 *   onto its own screen a moment later.
 * - A still picture - the leaves of the Game Freak logo, the legendaries, the
 *   title screen - is carried outwards from its own edge tiles and faded into
 *   black (DrawEdgeRegion), like the iris of a film frame. Mirroring was
 *   tried and rejected: it shows every character on an edge twice.
 *
 * Whether a background scrolls is decided from the last STILL_FRAMES frames
 * and held for SCROLL_HOLD_FRAMES after it stops, so a scene does not switch
 * filling halfway through. A new control register starts the judgement over.
 */
#define STILL_FRAMES 32
#define STILL_SPAN 4
static uint16_t sScrollHistory[4][STILL_FRAMES];
static uint32_t sSceneKey[4];
static bool sScrolls[4];
/* The last frame each layer was seen moving. */
static uint32_t sMovedFrame[4];
/*
 * How long a layer that moved keeps being treated as scrolling: long enough
 * that a scene pausing its scenery for a moment does not switch filling, short
 * enough that the next scene on the same registers starts from what it does.
 */
#define SCROLL_HOLD_FRAMES 120
/* When each still background was last measured (MeasureStill). */
static uint32_t sPictureFrame[4];

static void RecordScroll(void)
{
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        uint32_t key = Reg(8 + bg * 2) | ((Reg(0) & 7) << 16) | ((Reg(0) >> (8 + bg) & 1) << 20);
        /* A horizontal scroll driven line by line is a wave, not a pan: the
         * register only holds the first line of it. */
        unsigned scroll = (sLineMask & (1u << (bg * 2))) ? 0 : Reg(0x10 + bg * 4) & 511;
        int low = 0, high = 0;

        if (key != sSceneKey[bg])
        {
            sSceneKey[bg] = key;
            sScrolls[bg] = false;
            sPictureFrame[bg] = 0;
            for (unsigned i = 0; i < STILL_FRAMES; ++i) sScrollHistory[bg][i] = scroll;
        }
        sScrollHistory[bg][sStats.frames % STILL_FRAMES] = scroll;
        for (unsigned i = 0; i < STILL_FRAMES; ++i)
        {
            /* Unwrapped against the current value, so 511 -> 0 is one step. */
            int delta = (((int)sScrollHistory[bg][i] - (int)scroll + 256) & 511) - 256;

            if (delta < low) low = delta;
            if (delta > high) high = delta;
        }
        /* A shake of a few pixels is not scrolling; a pan is. */
        if (high - low > STILL_SPAN)
        {
            sScrolls[bg] = true;
            sMovedFrame[bg] = sStats.frames;
        }
        else if (sScrolls[bg] && sStats.frames - sMovedFrame[bg] > SCROLL_HOLD_FRAMES)
        {
            sScrolls[bg] = false;
        }
    }
}

/* Clamps a cell to the clip rectangle; false when nothing of it is left. */
static bool ClipCell(int *x0, int *x1, int *y0, int *y1)
{
    if (*x0 < sClipX0) *x0 = sClipX0;
    if (*x1 > sClipX1) *x1 = sClipX1;
    if (*y0 < sClipY0) *y0 = sClipY0;
    if (*y1 > sClipY1) *y1 = sClipY1;
    return *x0 < *x1 && *y0 < *y1;
}

/*
 * The rows a background's picture really covers. The intro's cinematic scenes
 * are drawn only between their letterbox bars - the clouds and Rayquaza have
 * nothing above line 32 or below 128 - so when window 0 is a full-width band
 * that hides this layer outside it, the band is the picture, and the space
 * the stage opens above and below it is filled from the band's own edges.
 */
static void PictureRows(unsigned bg, int *top, int *bottom)
{
    unsigned display = Reg(0), across = Reg(0x40), rows = Reg(0x44);

    *top = 0;
    *bottom = 160;
    if (!(display & 0x2000) || (Reg(0x4a) & (1u << bg)) || !(Reg(0x48) & (1u << bg))) return;
    if ((across >> 8) != 0 || ((across & 255) < 240 && (across & 255) != 0)) return;
    if ((rows >> 8) >= (rows & 255) || (rows & 255) > 160) return;
    *top = (int)(rows >> 8);
    *bottom = (int)(rows & 255);
}

/*
 * One cell of the 3x3 partition of a stage around its picture: the part of
 * the current clip rectangle inside [x0, x1) x [y0, y1), drawn from the source
 * the cell calls for. A mirror axis is given doubled; -1 means drawn directly.
 * A mirrored cell only ever takes from the picture [0, 240) x [top, bottom).
 */
static void DrawStageCell(unsigned bg, int x0, int x1, int y0, int y1,
                          int mirrorX2, int mirrorY2, int top, int bottom)
{
    int sx0, sx1, sy0, sy1;

    if (!ClipCell(&x0, &x1, &y0, &y1)) return;
    sx0 = mirrorX2 < 0 ? x0 : mirrorX2 - x1;
    sx1 = mirrorX2 < 0 ? x1 : mirrorX2 - x0;
    sy0 = mirrorY2 < 0 ? y0 : mirrorY2 - y1;
    sy1 = mirrorY2 < 0 ? y1 : mirrorY2 - y0;
    if (mirrorX2 >= 0) { if (sx0 < 0) sx0 = 0; if (sx1 > 240) sx1 = 240; }
    if (mirrorY2 >= 0) { if (sy0 < top) sy0 = top; if (sy1 > bottom) sy1 = bottom; }
    if (sx0 >= sx1 || sy0 >= sy1) return;
    /* Whole tiles overhang a cell; the scissor keeps each cell to itself. */
    C2D_Flush();
    Scissor(x0, y0, x1, y1);
    DrawTextSpanAt(bg, sx0, sx1, sy0, sy1, mirrorX2, mirrorY2);
    C2D_Flush();
    RestoreScissor();
}

/*
 * Whether a still layer is a panorama: art in the columns the GBA screen never
 * reaches (30 and 31 of a 32-column map), as dense as just inside the edge,
 * means a picture made to wrap - the sky of the bike ride, which holds still
 * while the scenery in front of it scrolls. Measured every few frames, which
 * is plenty for art that does not move.
 */
static bool sPanorama[4];

static void MeasureStill(unsigned bg)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    bool color256 = (control & 128) != 0;
    unsigned scrollX = Reg(0x10 + bg * 4) & 511, scrollY = Reg(0x12 + bg * 4) & 511;
    unsigned beyond = 0, inside = 0;

    /* Signed: on an even frame the stamp (frames | 1) is one ahead, and the
     * unsigned difference wrapped, measuring again on every call. */
    if (sPictureFrame[bg] && (int32_t)(sStats.frames - sPictureFrame[bg]) < 8) return;
    sPictureFrame[bg] = sStats.frames | 1;
    for (unsigned y = 0; y < 20 && !(size & 1); ++y)
    {
        unsigned rowBase = map + CtrVideo_TextMapOffset(0, y + scrollY / 8, size);

        for (unsigned x = 28; x < 32; ++x)
        {
            unsigned entry = Read16(rowBase + ((x + scrollX / 8) & 31) * 2);
            unsigned address = chars + (entry & 1023) * (color256 ? 64 : 32);

            int slot;

            if (address >= 0x10000) continue;
            sTileProbe = true;
            slot = GetTileSlot(address, entry >> 12, color256);
            sTileProbe = false;
            if (slot >= 0) ++*(x < 30 ? &inside : &beyond);
        }
    }
    sPanorama[bg] = beyond && beyond * 4 >= inside * 3;
}

/*
 * The margins of a still scene: the picture's own edge carried outwards and
 * faded into black, like the iris of a film frame. Each margin tile repeats
 * the tile at the edge of the picture in its row (or column, or corner), and
 * its four corners are tinted towards black by their distance from the
 * picture, so the fade is a smooth gradient, not steps of eight pixels.
 * Nothing is mirrored or duplicated, so a character on the edge of the art is
 * never seen twice.
 */
#define FADE_ACROSS 56.0f
#define FADE_DOWN 28.0f
static bool StageUnfaded(void);

static float EdgeFade(int x, int y, int top, int bottom)
{
    float across = x < 0 ? -x / FADE_ACROSS : x > 240 ? (x - 240) / FADE_ACROSS : 0.0f;
    float down = y < top ? (top - y) / FADE_DOWN : y > bottom ? (y - bottom) / FADE_DOWN : 0.0f;

    if (StageUnfaded()) return 0.0f;
    float fade = across > down ? across : down;

    return fade > 1.0f ? 1.0f : fade;
}

/*
 * The zones past the fade are black whatever the still layers hold there, so
 * those layers skip them and the frame starts with them black instead: a
 * rectangle each rather than a column of fully faded tiles per layer. Layers
 * that wrap and sprites still draw over them.
 */
static bool sUnderlaid;

/*
 * Rayquaza on the title screen stands on the bottom edge of the screen, as it
 * does on the GBA's, rather than 40 lines above it: its layer is drawn that
 * much lower, so nothing has to be made up under its coils, and the room it
 * leaves above is its sky, carried up from its top row. Nothing on this
 * screen fades: its margins are its edge tiles repeated at full light, and
 * no black is laid under them.
 */
#define TITLE_RAYQUAZA_DROP (CTR_GAME_HEIGHT - 160 - CTR_STAGE_Y)
int CtrTitleScreen_RayquazaBg(void);

/* The title's picture painted to the whole screen is up (CtrVideo_SetStageArt). */
static bool StageArtShown(unsigned bg)
{
    return sStage && sStageArtOn && sStageArtBg == (int)bg && CtrTitleScreen_RayquazaBg() == (int)bg;
}

static int StageLayerDrop(unsigned bg)
{
    /* The painted picture stands where the GBA's does, its sea painted on
     * under it: nothing to lower. */
    if (StageArtShown(bg)) return 0;
    return sStage && CtrTitleScreen_RayquazaBg() == (int)bg ? TITLE_RAYQUAZA_DROP : 0;
}

static bool StageUnfaded(void)
{
    return sStage && CtrTitleScreen_RayquazaBg() >= 0;
}

static void StageUnderlay(void)
{
    unsigned display = Reg(0), mode = display & 7;
    bool still = false;
    u32 black = C2D_Color32(0, 0, 0, 255);

    sUnderlaid = false;
    /* Under windows the margins may be the backdrop on purpose (the
     * letterbox, which flashes with it), so nothing is assumed there. */
    if (!sStage || StageUnfaded() || (display & 128) || (display & 0x6000)) return;
    for (unsigned bg = 0; bg < 4; ++bg)
        if ((display & (0x100u << bg)) && !sScrolls[bg] && mode != 2 && !(mode == 1 && bg == 2))
            still = true;
    if (!still) return;
    ViewBase();
    C2D_DrawRectSolid(0, 0, 0, CTR_VIEW_X - FADE_ACROSS, CTR_GAME_HEIGHT, black);
    C2D_DrawRectSolid(CTR_VIEW_X + 240 + FADE_ACROSS, 0, 0, CTR_VIEW_X - FADE_ACROSS, CTR_GAME_HEIGHT, black);
    C2D_DrawRectSolid(0, 0, 0, CTR_GAME_WIDTH, CTR_VIEW_Y - FADE_DOWN, black);
    C2D_DrawRectSolid(0, CTR_VIEW_Y + 160 + FADE_DOWN, 0, CTR_GAME_WIDTH, CTR_VIEW_Y - FADE_DOWN, black);
    sUnderlaid = true;
}

/*
 * The GBA brightness effect a layer is under (BLDCNT effect 2 or 3), as the
 * colour it moves towards and how far; else a background's palette fade drawn
 * as a tint (UpdatePalette); 0 when there is neither.
 */
static float LayerBrightness(unsigned layer, bool *white)
{
    unsigned control = Reg(0x50), effect = (control >> 6) & 3;

    *white = effect == 2;
    if (!(control & (1u << layer)) || effect < 2)
    {
        /* The stages' own edge fades know black and white only. */
        *white = sPaletteFadeColor == 0x7fff;
        if (sInLayerTexture || layer > 5 || layer == 4 || (sTintDefer && layer < 4)) return 0.0f;
        if (sPaletteFade <= 0 && layer < 4 && sLayerTintY[layer])
        {
            *white = sLayerTintTo[layer] == 0x7fff;
            return sLayerTintY[layer] / 16.0f;
        }
        return sPaletteFade;
    }
    return Min(Reg(0x54) & 31, 16) / 16.0f;
}

/*
 * One corner of a fading tile. The fade to black f and the layer's own
 * brightness effect k are one tint: darkening gives c(1-k)(1-f), which is a
 * blend of 1-(1-k)(1-f) towards black; brightening gives
 * (c(1-k) + k)(1-f), a blend of the same amount towards a grey of
 * k(1-f) / blend. Either way a fully faded corner is black.
 */
static void FadeCorner(C2D_ImageTint *tint, C2D_Corner corner, float f, float k, bool white)
{
    float blend = 1.0f - (1.0f - k) * (1.0f - f);
    float grey = white && blend > 0.0f ? k * (1.0f - f) / blend : 0.0f;
    unsigned level = (unsigned)(grey * 255.0f + 0.5f);

    C2D_SetImageTint(tint, corner, C2D_Color32(level, level, level, 255), blend);
}

/*
 * Above and below a still picture each margin column repeats the tile on the
 * picture's edge row - unless that row is mostly one tile, a plain band with
 * something drawn over part of it: the title screen's bottom row is its
 * backdrop with the tail and coils of Rayquaza across the middle, and those
 * repeated downwards are streaks. Such a row carries on as its plain tile,
 * and the objects stay in the picture. The entry that fills at least 40% of
 * the row, or ~0u when none does: Rayquaza's coils take half of that row, its
 * backdrop tile only the other half, and anything spread over less than 40%
 * of a row is the picture itself, not a band behind it.
 */
static unsigned EdgeRowPlain(unsigned bg, int y)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned scrollX = Reg(0x10 + bg * 4) & 511, scrollY = Reg(0x12 + bg * 4) & 511;
    unsigned rowBase = map + CtrVideo_TextMapOffset(0, (unsigned)(y + (int)scrollY) >> 3, size);
    unsigned entries[31], best = ~0u, bestCount = 0;

    if (scrollX & 7) return ~0u;
    for (unsigned c = 0; c < 30; ++c)
    {
        unsigned column = ((scrollX >> 3) + c) & ((size & 1) ? 63u : 31u);
        entries[c] = Read16(rowBase + (column & 31) * 2 + (column >> 5) * 2048);
    }
    for (unsigned c = 0; c < 30; ++c)
    {
        unsigned count = 0;

        for (unsigned k = 0; k < 30; ++k) count += entries[k] == entries[c];
        if (count > bestCount) { bestCount = count; best = entries[c]; }
    }
    return bestCount * 10 >= 30 * 4 ? best : ~0u;
}

static void DrawEdgeRegion(unsigned bg, int x0, int x1, int y0, int y1, int top, int bottom)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    bool color256 = (control & 128) != 0;
    unsigned scrollX = Reg(0x10 + bg * 4) & 511, scrollY = Reg(0x12 + bg * 4) & 511;
    int ox = (int)(scrollX & 7), oy = (int)(scrollY & 7);
    /* The grid positions of the tiles on the picture's edges. */
    int firstX = -ox, lastX = ((239 + ox) & ~7) - ox;
    int firstY = ((top + oy) & ~7) - oy, lastY = ((bottom - 1 + oy) & ~7) - oy;
    bool white;
    float bright = LayerBrightness(bg, &white);
    /* A margin row repeats one edge tile, so the last lookup usually answers. */
    unsigned lastEntry = ~0u;
    int lastSlot = -1;
    unsigned plainTop = EdgeRowPlain(bg, top), plainBottom = EdgeRowPlain(bg, bottom - 1);

    if (!ClipCell(&x0, &x1, &y0, &y1)) return;
    C2D_Flush();
    Scissor(x0, y0, x1, y1);
    ViewBase();
    for (int py = ((y0 + oy) & ~7) - oy - 8; py < y1; py += 8)
    {
        int sy = py < firstY ? firstY : py > lastY ? lastY : py;
        unsigned rowBase = map + CtrVideo_TextMapOffset(0, (unsigned)(sy + (int)scrollY) >> 3, size);

        if (py + 8 <= y0) continue;
        for (int px = ((x0 + ox) & ~7) - ox - 8; px < x1; px += 8)
        {
            int sx = px < firstX ? firstX : px > lastX ? lastX : px;
            unsigned column = ((unsigned)(sx + (int)scrollX) >> 3) & ((size & 1) ? 63u : 31u);
            unsigned entry = Read16(rowBase + (column & 31) * 2 + (column >> 5) * 2048);
            unsigned address;
            int slot;

            if (py < firstY && plainTop != ~0u) entry = plainTop;
            else if (py > lastY && plainBottom != ~0u) entry = plainBottom;
            address = chars + (entry & 1023) * (color256 ? 64 : 32);
            if (px + 8 <= x0 || address >= 0x10000) continue;
            if (entry != lastEntry)
            {
                lastEntry = entry;
                lastSlot = GetTileSlot(address, entry >> 12, color256);
            }
            slot = lastSlot;
            if (slot < 0) continue;
            /* Past the fade the tile would be black: StageUnderlay drew that. */
            if (sUnderlaid && EdgeFade(px, py, top, bottom) >= 1.0f && EdgeFade(px + 8, py, top, bottom) >= 1.0f
                && EdgeFade(px, py + 8, top, bottom) >= 1.0f && EdgeFade(px + 8, py + 8, top, bottom) >= 1.0f)
                continue;
            {
                C2D_ImageTint fade;

                FadeCorner(&fade, C2D_TopLeft, EdgeFade(px, py, top, bottom), bright, white);
                FadeCorner(&fade, C2D_TopRight, EdgeFade(px + 8, py, top, bottom), bright, white);
                FadeCorner(&fade, C2D_BotLeft, EdgeFade(px, py + 8, top, bottom), bright, white);
                FadeCorner(&fade, C2D_BotRight, EdgeFade(px + 8, py + 8, top, bottom), bright, white);
                DrawSlotTinted(slot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y,
                               entry & 1024, entry & 2048, &fade);
            }
        }
    }
    C2D_Flush();
    RestoreScissor();
}

static bool DrawLeavesMargins(unsigned bg);
static bool LayerDrawable(unsigned bg);

/*
 * The painted title picture kept as one texture on an Old 3DS (hns598). Its
 * 1,500 tiles a frame through Citro2D were 7 ms there: with the 3D slider up
 * the GPU finished after the frame's end and the title screen ran at 50 fps
 * (hns597's log). Drawn into the texture when the picture, its palette bank
 * or the fade's source changes, and put on the screen as one image.
 */
static C3D_Tex sArtTex;
static C3D_RenderTarget *sArtTarget;
static bool sArtValid;
static uint32_t sArtFail, sArtPaint, sArtHash;
static unsigned sArtRenders;
static void DrawnClear(C3D_RenderTarget *target, uint32_t color, float x, float y, float w, float h);

static void StageArtRelease(void)
{
    if (sArtTarget) C3D_RenderTargetDelete(sArtTarget);
    if (sArtTex.data) C3D_TexDelete(&sArtTex);
    sArtTarget = NULL;
    memset(&sArtTex, 0, sizeof(sArtTex));
    sArtValid = false;
}

/* Outside the frame (beside LayersPrepare): the texture made or given back. */
static void StageArtPrepare(void)
{
    if (!sStage || !sStageArtOn || CtrPlatform_IsNew3DS())
    {
        if (sArtTex.data) StageArtRelease();
        return;
    }
    if (sArtTex.data || (sArtFail && sStats.frames - sArtFail < 600)) return;
    if (C3D_TexInitVRAM(&sArtTex, 512, 256, GPU_RGBA5551)
        && (sArtTarget = C3D_RenderTargetCreateFromTex(&sArtTex, GPU_TEXFACE_2D, 0, -1)))
    {
        C3D_TexSetFilter(&sArtTex, GPU_NEAREST, GPU_NEAREST);
        sArtValid = false;
        sArtFail = 0;
        return;
    }
    StageArtRelease();
    sArtFail = sStats.frames + 1;
    CtrLog_Write(CTR_LOG_VIDEO, "title art: no VRAM for its texture; tile by tile");
}

/* In the frame, before anything is composed (beside LayersRender). */
static void StageArtRender(void)
{
    uint32_t hash = 0x811c9dc5u ^ sStageArtBank;
    C2D_ImageTint plain;
    bool whole = true;

    if (!sArtTarget || !sStage || !sStageArtOn) return;
    for (unsigned i = 0; i < 16; ++i)
    {
        unsigned at = (sStageArtBank & 15) * 16 + i;

        hash = (hash ^ sMemory.palette[at]) * 0x01000193u;
        hash = (hash ^ gPlttBufferUnfaded[at]) * 0x01000193u;
    }
    if (sArtValid && sArtPaint == sPaintStamp && sArtHash == hash) return;
    C2D_PlainImageTint(&plain, C2D_Color32(0, 0, 0, 255), 0.0f);
    sInLayerTexture = true;
    BlendForget();
    DrawnClear(sArtTarget, 0, 0, 0, 512, 256);
    SceneOn(sArtTarget);
    C2D_ViewReset();
    Blend((unsigned)sStageArtBg & 3, false, false);
    for (int row = 0; row < STAGE_ART_ROWS; ++row)
        for (int column = 0; column < STAGE_ART_COLUMNS; ++column)
        {
            unsigned entry = sStageArtMap[row][column];
            int slot = GetTileSlot(PAINT_VRAM_BASE + (entry & 0x7FF) * 32, sStageArtBank, false);

            if (slot >= 0) DrawSlotTinted(slot, column * 8, row * 8, entry & 0x1000, entry & 0x2000, &plain);
            else whole = false;
        }
    C2D_Flush();
    sInLayerTexture = false;
    BlendForget();
    C3D_FrameSplit(0);
    sArtValid = whole;
    sArtPaint = sPaintStamp;
    sArtHash = hash;
    if (++sArtRenders == 1 || sArtRenders % 300 == 0)
        CtrLog_Write(CTR_LOG_VIDEO, "title art: drawn into its texture %u times (frame %lu, whole %d)", sArtRenders,
                     (unsigned long)sStats.frames, whole);
}

static bool DrawStageArt(unsigned bg)
{
    int x0 = -512, x1 = 512, y0 = -512, y1 = 512;

    if (!StageArtShown(bg)) return false;
    if (!ClipCell(&x0, &x1, &y0, &y1)) return true;
    C2D_Flush();
    Scissor(x0, y0, x1, y1);
    ViewBase();
    if (sArtValid && sArtTex.data)
    {
        const Tex3DS_SubTexture whole = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
            CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};

        ++sStats.tiles;
        C2D_DrawImageAt((C2D_Image){&sArtTex, &whole}, -CTR_STAGE_X + CTR_VIEW_X + sLayerShift,
                        -CTR_STAGE_Y + CTR_VIEW_Y, 0, &sTint, 1, 1);
        C2D_Flush();
        RestoreScissor();
        return true;
    }
    for (int row = 0; row < STAGE_ART_ROWS; ++row)
    {
        int py = row * 8 - CTR_STAGE_Y;

        if (py + 8 <= y0 || py >= y1) continue;
        for (int column = 0; column < STAGE_ART_COLUMNS; ++column)
        {
            int px = column * 8 - CTR_STAGE_X;
            unsigned entry = sStageArtMap[row][column];
            int slot;

            if (px + 8 <= x0 || px >= x1) continue;
            slot = GetTileSlot(PAINT_VRAM_BASE + (entry & 0x7FF) * 32, sStageArtBank, false);
            if (slot >= 0)
                DrawSlot(slot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y, entry & 0x1000, entry & 0x2000);
        }
    }
    C2D_Flush();
    RestoreScissor();
    return true;
}

static void DrawStageBg(unsigned bg)
{
    int top, bottom;
    bool wraps = sScrolls[bg];

    if (DrawStageArt(bg)) return;
    PictureRows(bg, &top, &bottom);
    /*
     * The cable car's ride: its trees, ground and pylons scroll, and wrapped
     * across the margins they showed the parts of their maps the GBA never
     * does (pieces of ground not laid yet, trees above the sky). Like the
     * intro, every layer is the picture with its edges faded into black.
     */
    if (sStageFaded) wraps = false;
    if (!wraps)
    {
        MeasureStill(bg);
        /* A still panorama wraps too when the scene around it scrolls. */
        if (sPanorama[bg] && !sStageFaded)
            for (unsigned other = 0; other < 4; ++other)
                if (other != bg && sScrolls[other] && (Reg(0) & (0x100u << other))) wraps = true;
    }
    if (wraps)
    {
        /*
         * A layer that scrolls - the bike ride - is continuous art made to
         * wrap around: across, one span wrapping as on the GBA; above and
         * below, the mirror image of the picture's own edge rows.
         */
        const int rows[3][3] = {{-512, top, 2 * top}, {top, bottom, -1}, {bottom, 512, 2 * bottom}};

        for (unsigned r = 0; r < 3; ++r)
            DrawStageCell(bg, VIEW_LEFT, VIEW_RIGHT, rows[r][0], rows[r][1], -1, rows[r][2],
                          top, bottom);
        return;
    }
    DrawStageCell(bg, 0, 240, top, bottom, -1, -1, top, bottom);
    if (DrawLeavesMargins(bg)) return;
    DrawEdgeRegion(bg, -512, 512, -512, top, top, bottom);
    DrawEdgeRegion(bg, -512, 512, bottom, 512, top, bottom);
    DrawEdgeRegion(bg, -512, 0, top, bottom, top, bottom);
    DrawEdgeRegion(bg, 240, 512, top, bottom, top, bottom);
}

/*
 * The battle scene. Its picture is 240x160 like any GBA screen, but it is
 * made of a scene that the GBA itself carries past the screen - the terrain is
 * a 512-pixel map whose sky continues on both sides, the entry grass and the
 * move backgrounds are tiles that repeat - and a text box that is one frame
 * of caps and a middle. So nothing is faded or mirrored here:
 *
 * - The text box (the last six tile rows of BG0) is moved to the left edge of
 *   the screen and its middle repeated up to a right cap on the right edge.
 *   Everything in it - the message, the prompt arrow, a menu page - keeps its
 *   place from the left cap, as it does on the GBA.
 * - A layer that wraps on its own - a 64-column map, or a 32-column one whose
 *   hidden columns hold art as dense as the visible ones (MeasureStill) - is
 *   drawn as the GBA wraps it across the sides. Above the picture, each tile
 *   row is taken where the map wraps it; where that row is empty, from the
 *   same row of a 32-row picture repeated in a 64-row map; and on the terrain,
 *   from the picture's own top row, which is what its map repeats above it
 *   (rows 30 and 31 of every battle terrain are its row 0).
 * - Anything else - windows, a battler copied into a background - stays in
 *   the 240x160 picture, where the game placed it.
 */
#define BATTLE_BAND_TOP 112
#define BATTLE_BAND_CAP 16

static unsigned MapEntry(unsigned map, unsigned size, unsigned column, unsigned row)
{
    column &= (size & 1) ? 63u : 31u;
    return Read16(map + CtrVideo_TextMapOffset(0, row, size) + (column & 31) * 2 + ((column >> 5) & 1) * 2048);
}

static int EntrySlot(unsigned chars, unsigned entry, bool color256)
{
    unsigned address = chars + (entry & 1023) * (color256 ? 64 : 32);

    if (address >= 0x10000) return -1;
    return GetTileSlot(address, entry >> 12, color256);
}

/* Part of the picture's own tiles drawn moved by shift, kept to [x0, x1) x [y0, y1). */
static void DrawBattleCut(unsigned bg, int x0, int x1, int y0, int y1, int shift)
{
    if (!ClipCell(&x0, &x1, &y0, &y1)) return;
    C2D_Flush();
    Scissor(x0, y0, x1, y1);
    sSpanShiftX = shift;
    DrawTextSpanAt(bg, x0 - shift, x1 - shift, y0, y1, -1, -1);
    sSpanShiftX = 0;
    C2D_Flush();
    RestoreScissor();
}

static void SpriteBatchFlush(void);

/*
 * The battle's info boxes and text box at the screen's resolution
 * (3ds_battle_hud.h).
 *
 * Each info box battle_interface.c makes has a picture drawn for the top
 * screen; its sprites - the two halves and the bar - are left out wherever
 * the GBA would draw them, and the picture drawn instead where the left half
 * is. Normally that is after the scene, at the screen's own pixels
 * (HudDrawCrisp): nothing the battle draws goes over its info boxes, which
 * moves raise to the front while they play (UpdateOamPriorityInAllHealthboxes).
 * When something does - a background or a sprite in front of a box, a window
 * shaping the sprites - or the scene is composed per eye for the 3D slider,
 * the picture is drawn into the scene in the left half's place instead
 * (HudDrawInScene), magnified with it.
 *
 * A picture is two RGBA8 textures, 128 and 32 texels wide (40 KiB of linear
 * memory, where one 256 wide would take 64), made for the boxes of a battle
 * and given back after it.
 */
#define HUD_TEX_H 64
#if CTR_HUD_W > 160
static const unsigned sHudPartW[2] = {128, 64};
#else
static const unsigned sHudPartW[2] = {128, 32};
#endif
static C3D_Tex sHudTex[CTR_HUD_BOXES][2];
static uint32_t sHudVersion[CTR_HUD_BOXES];
static bool sHudReady[CTR_HUD_BOXES];
static const CtrHudBox *sHud;
static bool sHudCrisp, sHudFailLogged;
static uint32_t sHudLastBattleFrame;
/* When making a picture last failed (0: not since the last battle). */
static uint32_t sHudFailFrame;
#define HUD_RETRY_FRAMES 120
/* Whether a background in front of the boxes drew something last frame. */
static bool sHudCovered;
/* This frame's box of each OAM entry (HudBoxOfTile), or -1: read once in
 * HudFrame, for every pass that asks (the 3D slider's slots compose the
 * sprites once a group). */
static int8_t sHudOamBox[128];

static void HudRelease(void)
{
    for (unsigned k = 0; k < CTR_HUD_BOXES; ++k)
    {
        for (unsigned part = 0; part < 2; ++part)
        {
            if (sHudTex[k][part].data) C3D_TexDelete(&sHudTex[k][part]);
            memset(&sHudTex[k][part], 0, sizeof(sHudTex[k][part]));
        }
        sHudReady[k] = false;
        sHudVersion[k] = 0;
    }
    sHudFailFrame = 0;
}

/*
 * The picture's rows that changed (the box's changedTop/Bottom; all of them
 * into a texture just made) into its two textures, a tile row of 8 at a time:
 * a bar going down is two or three tile rows. Tile by tile, each texel's
 * place from the Morton table - CtrVideo_Texel for every texel divided by the
 * texture's width each time, and the whole picture went up every frame of a
 * bar's slide: 1.6 ms a box in Azahar.
 */
static bool HudUpload(unsigned k, const CtrHudBox *box)
{
    unsigned top = box->changedTop & ~7u, bottom = (box->changedBottom + 7u) & ~7u;

    if (!sHudTex[k][0].data || !sHudTex[k][1].data || bottom > HUD_TEX_H || top >= bottom)
    {
        top = 0;
        bottom = HUD_TEX_H;
    }
    for (unsigned part = 0, x0 = 0; part < 2; x0 += sHudPartW[part], ++part)
    {
        C3D_Tex *tex = &sHudTex[k][part];
        uint32_t *data;

        if (!tex->data)
        {
            /* Not every frame: tried again a couple of seconds on, as BallTexture. */
            if (sHudFailFrame && (int32_t)(sStats.frames - sHudFailFrame) < HUD_RETRY_FRAMES) return false;
            if (!C3D_TexInit(tex, sHudPartW[part], HUD_TEX_H, GPU_RGBA8))
            {
                memset(tex, 0, sizeof(*tex));
                /* Without its other part the box is not drawn: give back the
                 * 32 KiB of the first rather than refill it every frame. */
                if (part && sHudTex[k][0].data)
                {
                    C3D_TexDelete(&sHudTex[k][0]);
                    memset(&sHudTex[k][0], 0, sizeof(sHudTex[k][0]));
                }
                sHudFailFrame = sStats.frames | 1;
                if (!sHudFailLogged)
                    CtrLog_Write(CTR_LOG_ERROR, "video: no memory for an HD info box (linear free=%lu); "
                                 "the GBA's box is shown", (unsigned long)linearSpaceFree());
                sHudFailLogged = true;
                return false;
            }
            C3D_TexSetWrap(tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        }
        data = tex->data;
        for (unsigned ty = top; ty < bottom; ty += 8)
            for (unsigned tx = 0; tx < sHudPartW[part]; tx += 8)
            {
                /* Tiles run left to right, then down (CtrVideo_Texel). */
                uint32_t *tile = data + ((ty / 8) * (sHudPartW[part] / 8) + tx / 8) * 64;

                for (unsigned y = 0; y < 8; ++y)
                {
                    const uint32_t *row = box->pixels + (ty + y) * CTR_HUD_W + x0 + tx;
                    bool inside = ty + y < CTR_HUD_H;

                    for (unsigned x = 0; x < 8; ++x)
                        tile[sMorton[y * 8 + x]] = inside && x0 + tx + x < CTR_HUD_W ? row[x] : 0;
                }
            }
        C3D_TexFlush(tex);
    }
    sHudVersion[k] = box->version;
    CtrBattleHud_Uploaded(k);
    return true;
}

/*
 * Blend's state for a picture with soft edges: its colour over what is
 * there, and its coverage added to the surface's (Blend writes the source's
 * alone), so the edges and the shadows of the boxes and the text box do not
 * leave the surface see-through - through to the black under it - when it is
 * put on the screen. Not when the layer blends by the GBA's alpha effect,
 * which keeps Blend's own. BlendForget after drawing.
 */
static void HudBlend(unsigned layer, bool effects)
{
    unsigned control = Reg(0x50);

    Blend(layer, effects, false);
    if (effects && ((control >> 6) & 3) == 1 && (control & (1u << layer)) && ((control >> 8) & 63)) return;
    C2D_Flush();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
}

/*
 * The tint a box's picture is drawn with: the palette fade its sprites are
 * under (the picture is unfaded), then the layer's own (Blend's, a brightness
 * effect). Two mixes towards a colour are one: strength 1 - (1-a)(1-b), the
 * colour the two weighted by what each adds.
 */
static void HudTint(unsigned k, C2D_ImageTint *tint)
{
    float a = sHud[k].fade;

    *tint = sTint;
    if (a <= 0) return;
    for (unsigned c = 0; c < 4; ++c)
    {
        float b = tint->corners[c].blend, both = 1 - (1 - a) * (1 - b);
        uint32_t layer = tint->corners[c].color, rgb[3];

        for (unsigned ch = 0; ch < 3; ++ch)
        {
            float box = (sHud[k].fadeColour >> (24 - ch * 8)) & 0xFF, own = (layer >> (ch * 8)) & 0xFF;

            rgb[ch] = (uint32_t)((box * a * (1 - b) + own * b) / both + 0.5f);
        }
        tint->corners[c].color = C2D_Color32(rgb[0], rgb[1], rgb[2], layer >> 24);
        tint->corners[c].blend = both;
    }
}

/* A box's picture at (x, y), `scale` times the screen's size. */
static void HudDrawPicture(unsigned k, float x, float y, float scale, bool smooth)
{
    C2D_ImageTint tint;

    HudTint(k, &tint);
    for (unsigned part = 0, x0 = 0; part < 2; x0 += sHudPartW[part], ++part)
    {
        const Tex3DS_SubTexture all = {(u16)sHudPartW[part], HUD_TEX_H, 0, 1, 1, 0};

        C3D_TexSetFilter(&sHudTex[k][part], smooth ? GPU_LINEAR : GPU_NEAREST, smooth ? GPU_LINEAR : GPU_NEAREST);
        C2D_DrawImageAt((C2D_Image){&sHudTex[k][part], &all}, x + x0 * scale, y, 0, &tint, scale, scale);
    }
}

/* The box whose sprites use OAM tile `tile`, drawn from its picture; or -1. */
static int HudBoxOfTile(unsigned tile)
{
    if (!sHud) return -1;
    for (unsigned k = 0; k < CTR_HUD_BOXES; ++k)
    {
        const CtrHudBox *box = &sHud[k];

        if (!sHudReady[k] || !box->shown) continue;
        /* The halves by their own first tiles - not any tile of the sheet,
         * which a sprite made in its place after it was freed (the player's
         * trainer sliding in) matched - and the bar's, whose subsprites
         * start at several. */
        if (tile == box->boxTile || tile == box->rightTile
            || (box->barTiles && tile >= box->barTile && tile < (unsigned)box->barTile + box->barTiles))
            return (int)k;
    }
    return -1;
}

/* Whether OAM entry `i` is a box's left half, where its picture is drawn. */
static int HudLeftHalf(unsigned i)
{
    int k = sHudOamBox[i];

    return k >= 0 && (sMemory.oam[i * 4 + 2] & 1023) == sHud[k].boxTile ? k : -1;
}

/* A visible OAM entry's place in GBA coordinates, wrapped as the battle reads
 * it: a sprite drawn, or with `window` one in the OBJ window's mode. */
static bool OamPlace(unsigned i, bool window, unsigned *priority, int *x, int *y, int *w, int *h)
{
    static const uint8_t dimensions[3][4][2] = {
        {{8,8},{16,16},{32,32},{64,64}},
        {{16,8},{32,8},{32,16},{64,32}},
        {{8,16},{8,32},{16,32},{32,64}}
    };
    const uint16_t *obj = sMemory.oam + i * 4;
    unsigned attr0 = obj[0], attr1 = obj[1], attr2 = obj[2], shape = attr0 >> 14;
    bool affine = (attr0 & 0x100) != 0;

    if ((!affine && (attr0 & 0x200)) || shape == 3 || (((attr0 >> 10) & 3) == 2) != window
        || ((attr0 >> 10) & 3) == 3) return false;
    *w = dimensions[shape][attr1 >> 14][0] * (affine && (attr0 & 0x200) ? 2 : 1);
    *h = dimensions[shape][attr1 >> 14][1] * (affine && (attr0 & 0x200) ? 2 : 1);
    *x = attr1 & 511;
    *y = attr0 & 255;
    if (*x + *w > 512) *x -= 512;
    if (*y + *h > 256) *y -= 256;
    /* Below the picture: where the GBA parks its unused entries (y 160),
     * tile 0 - an info box's first tile, as often as not. */
    if (*y >= 160 || *y + *h <= 0) return false;
    *priority = (attr2 >> 10) & 3;
    return true;
}

static bool HudEntry(unsigned i, unsigned *priority, int *x, int *y, int *w, int *h)
{
    return OamPlace(i, false, priority, x, y, w, h);
}

/*
 * Whether the boxes can be drawn after the scene: no window shapes the
 * sprites, no background in front of them drew anything, and no sprite in
 * front of a box overlaps its picture.
 */
/*
 * Whether the windows show a box's picture, (x, y) w x h in GBA pixels, as it
 * is: every part of the screen it covers shows sprites, as the compositor
 * reads the windows (WindowPartition). The battle keeps WIN0 and the OBJ
 * window on throughout (battle_bg.c); while its intro opens the scene through
 * WIN0 (BattleCurtain) a box inside the opening is as it would be anywhere.
 * A box the windows cut, or a sprite in window mode shaping the sprites, is
 * drawn into the scene with them.
 */
static unsigned WindowPartition(int top, int bottom, int rects[25][4], unsigned masks[25]);

static bool HudWindowsShow(int x, int y, int w, int h)
{
    unsigned control = Reg(0), count;
    int rects[25][4];
    unsigned masks[25];

    if (!(control & 0xE000)) return true;
    /* A sprite in window mode shapes the sprites only where it is (a stat
     * change's pattern over its battler): one apart from the box, or whose
     * window shows sprites too, leaves the box as it is. */
    if ((control & 0x8000) && !((Reg(0x4A) >> 8) & 0x10))
        for (unsigned i = 0; i < 128; ++i)
        {
            unsigned p;
            int ox, oy, ow, oh;

            if (OamPlace(i, true, &p, &ox, &oy, &ow, &oh) && ox < x + w && ox + ow > x && oy < y + h && oy + oh > y)
                return false;
        }
    if (y < 0) { h += y; y = 0; }
    if (y + h > 160) h = 160 - y;
    if (h <= 0) return true;
    count = WindowPartition(y, y + h, rects, masks);
    for (unsigned r = 0; r < count; ++r)
        if (rects[r][0] < x + w && rects[r][2] > x && !(masks[r] & 0x10)) return false;
    return true;
}

static bool HudCrispPossible(void)
{
    if (sHudCovered) return false;
    for (unsigned i = 0; i < 128; ++i)
    {
        unsigned p;
        int x, y, w, h, k = HudLeftHalf(i);

        if (k < 0 || !HudEntry(i, &p, &x, &y, &w, &h))
            continue;
        /* The picture's extent in GBA pixels. */
        w = (int)ceilf(CTR_HUD_W / CTR_BATTLE_ZOOM);
        h = (int)ceilf(CTR_HUD_H / CTR_BATTLE_ZOOM);
        if (!HudWindowsShow(x, y, w, h)) return false;
        for (unsigned j = 0; j < 128; ++j)
        {
            unsigned q;
            int ox, oy, ow, oh;

            if (j == i || sHudOamBox[j] >= 0) continue;
            if (!HudEntry(j, &q, &ox, &oy, &ow, &oh)) continue;
            if (q > p || (q == p && j > i)) continue;
            if (ox < x + w && ox + ow > x && oy < y + h && oy + oh > y) return false;
        }
    }
    return true;
}

static unsigned BattleBoxLayers(void);

/* After a scene: whether a background in front of the boxes drew in it. */
static void HudCoverUpdate(void)
{
    unsigned front = 4;

    sHudCovered = false;
    if (!sHud) return;
    for (unsigned i = 0; i < 128; ++i)
    {
        unsigned p;
        int x, y, w, h, k = HudLeftHalf(i);

        if (k >= 0 && HudEntry(i, &p, &x, &y, &w, &h)
            && p < front)
            front = p;
    }
    for (unsigned bg = 1; bg < 4; ++bg)
        if (sBgDrawn[bg] && (Reg(0) & (0x100u << bg)) && (Reg(8 + bg * 2) & 3) < front
            && !(BattleBoxLayers() & (1u << bg)))
            sHudCovered = true;
}

/* This frame's boxes, their pictures uploaded; given back once out of battle. */
static void HudFrame(void)
{
    sHud = NULL;
    memset(sHudOamBox, -1, sizeof(sHudOamBox));
    if (!sBattle)
    {
        if (sHudTex[0][0].data || sHudTex[1][0].data || sHudTex[2][0].data || sHudTex[3][0].data)
            if (sStats.frames - sHudLastBattleFrame > 60) HudRelease();
        return;
    }
    sHudLastBattleFrame = sStats.frames;
    sHud = CtrBattleHud_Boxes();
    if (!sHud) return;
    for (unsigned k = 0; k < CTR_HUD_BOXES; ++k)
    {
        if (!sHud[k].used) { sHudReady[k] = false; continue; }
        if (sHudReady[k] && sHudVersion[k] == sHud[k].version) continue;
        sHudReady[k] = HudUpload(k, &sHud[k]);
    }
    for (unsigned i = 0; i < 128; ++i)
        sHudOamBox[i] = (int8_t)HudBoxOfTile(sMemory.oam[i * 4 + 2] & 1023);
}

/*
 * The part of a box's picture over one of its halves, in the current view
 * (the scene's): each half draws what is over its own rectangle, so a box
 * whose halves the 3D slider's sprite groups put apart is still whole.
 */
static void HudDrawInScene(unsigned k, unsigned tile, int x, int y, int w, int h, bool effects)
{
    /* The right half is 64 pixels right of the left one (SpriteCB_HealthBoxOther). */
    int left = tile == sHud[k].boxTile ? x : x - 64;

    SpriteBatchFlush();
    HudBlend(4, effects);
    ViewBase();
    C2D_Flush();
    /* With each sprite at its depth (BattleSpriteShift), the half is moved too. */
    Scissor((int)floorf(x + sLayerShift), y, (int)ceilf(x + w + sLayerShift), y + h);
    HudDrawPicture(k, left + CTR_VIEW_X + sLayerShift, y + CTR_VIEW_Y, 1.0f / CTR_BATTLE_ZOOM, true);
    C2D_Flush();
    RestoreScissor();
    BlendForget();
    ++sStats.sprites;
}

/* Every box's picture over the scene at the screen's own pixels, the GBA's
 * order kept: the lower OAM entry in front. */
enum { HUD_FLAT, HUD_SPRITE_DEPTH, HUD_SCENERY_DEPTH };

static void HudDrawCrisp(unsigned depth)
{
    bool any = false;

    if (!sHud || !sHudCrisp) return;
    C2D_Flush();
    C2D_ViewReset();
    for (int i = 127; i >= 0; --i)
    {
        unsigned p;
        int x, y, w, h, k = HudLeftHalf((unsigned)i);
        float shift = 0;

        if (k < 0 || !HudEntry((unsigned)i, &p, &x, &y, &w, &h))
            continue;
        /* With the 3D slider up, this eye's: where the box's sprites would
         * be (BattleSpriteShift, as the slots place them), or the scenery's
         * when the scene is put behind the screen whole. Whole pixels. */
        if (depth == HUD_SPRITE_DEPTH) shift = BattleSpriteShift(y + h / 2);
        else if (depth == HUD_SCENERY_DEPTH) shift = BattleSceneryShift();
        if (!any) HudBlend(4, true);
        any = true;
        HudDrawPicture((unsigned)k, roundf((x + CTR_VIEW_X) * sZoom + sOffX + shift),
                       roundf((y + CTR_VIEW_Y) * sZoom + sOffY), 1, false);
        ++sStats.sprites;
    }
    C2D_Flush();
    if (any) BlendForget();
    ViewBase();
}

/*
 * The battle text box (3ds_battle_hud.h, gen_battle_hud.py): a panel floating
 * over the scene with margins at its sides, the game's message window over
 * it 1:1 - its text, the window's fill left out - moved a few pixels right
 * to keep its distance from the panel's edge. Only while BG0 shows the
 * message box where battle_bg.c puts it; anything else (the GBA's menus, in
 * a link battle) is drawn as the GBA has it.
 */
#define BOX_TEX_W 32       /* the panel's art: its left cap, and its middle column */
#define BOX_TEX_H 64
#define BOX_MIDDLE_X 28
#define TEXT_TEX_W 256     /* the message window's 208x32 */
#define TEXT_TEX_H 32
#define BOX_TEXT_SHIFT 4
#define BOX_SLIDE_FRAMES 32
#define BOX_HIDDEN 60.0f
/* The player's trainer under it meanwhile, in GBA pixels: below the screen. */
#define BOX_TRAINER_HIDDEN 90.0f
static C3D_Tex sBoxTex, sTextTex;
static bool sBoxTexFailed;
static int sBoxCapW, sBoxArtH, sBoxArtY;
static uint8_t sBoxWindow[26 * 4 * 32];
static uint16_t sBoxEntries[26 * 4], sBoxColours[16];
static bool sBoxText;     /* the message window shows something */
/* A battle over the voxel world: the box waits out of sight while the
 * camera flies in, and slides in when the first message comes. */
static bool sBoxHidden, sBoxDecided, sBoxBarsUp;
/* The frame the HD text box was last drawn (or kept out of sight) in. */
static uint32_t sBoxShown = ~0u;
/* The cinema bars this far out of their way: the box comes in with them. */
#define BOX_BARS_LEAVING 0.35f
static int sBoxSlide = -1;
static uint32_t sBoxBattleFrames;

static bool BoxTexture(void)
{
    const uint32_t *cap, *middle;
    int cx, cy, cw, ch, mx, my, mw, mh;
    uint32_t *data;

    if (sBoxTex.data && sTextTex.data) return true;
    if (sBoxTexFailed || !CtrBattleHud_Ready()) return false;
    cap = CtrBattleHud_BoxArt(false, &cx, &cy, &cw, &ch);
    middle = CtrBattleHud_BoxArt(true, &mx, &my, &mw, &mh);
    if (!cap || !middle || cw > BOX_MIDDLE_X || ch > BOX_TEX_H || mh != ch)
    {
        sBoxTexFailed = true;
        return false;
    }
    if (!C3D_TexInit(&sBoxTex, BOX_TEX_W, BOX_TEX_H, GPU_RGBA8)
        || !C3D_TexInit(&sTextTex, TEXT_TEX_W, TEXT_TEX_H, GPU_RGBA4))
    {
        if (sBoxTex.data) C3D_TexDelete(&sBoxTex);
        memset(&sBoxTex, 0, sizeof(sBoxTex));
        memset(&sTextTex, 0, sizeof(sTextTex));
        sBoxTexFailed = true;
        CtrLog_Write(CTR_LOG_ERROR, "video: no memory for the HD text box (linear free=%lu); the GBA's is shown",
                     (unsigned long)linearSpaceFree());
        return false;
    }
    C3D_TexSetFilter(&sBoxTex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&sBoxTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexSetFilter(&sTextTex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&sTextTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    data = sBoxTex.data;
    memset(data, 0, BOX_TEX_W * BOX_TEX_H * 4);
    for (int y = 0; y < ch; ++y)
    {
        for (int x = 0; x < cw; ++x)
            data[CtrVideo_Texel(x, y, BOX_TEX_W)] = cap[y * cw + x];
        data[CtrVideo_Texel(BOX_MIDDLE_X, y, BOX_TEX_W)] = middle[y * mw];
    }
    C3D_TexFlush(&sBoxTex);
    memset(sTextTex.data, 0, TEXT_TEX_W * TEXT_TEX_H * 2);
    C3D_TexFlush(&sTextTex);
    sBoxCapW = cw;
    sBoxArtH = ch;
    sBoxArtY = cy;
    memset(sBoxEntries, 0xFF, sizeof(sBoxEntries));
    return true;
}

/* The message window's 26x4 cells into the texture, when they changed. */
static void BoxWindowSync(unsigned map, unsigned size, unsigned chars)
{
    bool changed = memcmp(sBoxColours, (const uint16_t *)sTexturePalette, sizeof(sBoxColours)) != 0;
    uint16_t *data = sTextTex.data;

    for (unsigned i = 0; i < 26 * 4 && !changed; ++i)
    {
        unsigned entry = MapEntry(map, size, 2 + i % 26, 15 + i / 26);
        unsigned address = chars + (entry & 1023) * 32;

        if (entry != sBoxEntries[i] || address + 32 > 0x10000
            || memcmp(sBoxWindow + i * 32, sMemory.vram + address, 32))
            changed = true;
    }
    if (!changed) return;
    memcpy(sBoxColours, (const uint16_t *)sTexturePalette, sizeof(sBoxColours));
    sBoxText = false;
    for (unsigned i = 0; i < 26 * 4; ++i)
    {
        unsigned entry = MapEntry(map, size, 2 + i % 26, 15 + i / 26);
        unsigned address = chars + (entry & 1023) * 32, bank = entry >> 12;
        unsigned cx = (i % 26) * 8, cy = (i / 26) * 8;

        sBoxEntries[i] = (uint16_t)entry;
        if (address + 32 > 0x10000) address = 0;
        memcpy(sBoxWindow + i * 32, sMemory.vram + address, 32);
        for (unsigned p = 0; p < 64; ++p)
        {
            unsigned px = p & 7, py = p >> 3;
            unsigned sx = (entry & 1024) ? 7 - px : px, sy = (entry & 2048) ? 7 - py : py;
            unsigned index = (sBoxWindow[i * 32 + sy * 4 + sx / 2] >> ((sx & 1) * 4)) & 15;
            uint16_t texel = 0;

            /* The window's fill (index 15) and nothing (0) are the panel. */
            if (index && index != 15)
            {
                uint16_t c = sTexturePalette[bank * 16 + index];

                texel = (uint16_t)(((c >> 12) & 15) << 12 | ((c >> 7) & 15) << 8 | ((c >> 2) & 15) << 4 | 15);
                sBoxText = true;
            }
            data[CtrVideo_Texel(cx + px, cy + py, TEXT_TEX_W)] = texel;
        }
    }
    C3D_TexFlush(&sTextTex);
}

/*
 * The Berry Blender's message box (berry_blender.c WIN_MSG: 27x4 cells at
 * column 2, row 15 of BG0, its tiles from 0x60). The blender is shown
 * magnified (CTR_CENTRED_BLENDER), which smeared its text; the box is the
 * battle's panel instead, over the bottom of the screen, the window's text
 * 1:1 on it. BG0 is then composed down to the box's frame only (the layer
 * walk), and the panel drawn over the magnified picture (RenderEye).
 */
#define BLENDER_BOX_COLUMNS 27
#define BLENDER_BOX_TILE 0x60
static uint8_t sBlenderWindow[BLENDER_BOX_COLUMNS * 4 * 32];
static uint16_t sBlenderEntries[BLENDER_BOX_COLUMNS * 4], sBlenderColours[32];
static bool sBlenderText;      /* the texture holds the blender's text */

/*
 * Since hns674 the blender is shown at the GBA's own size, centred, whole
 * pixels (the user, 11-30 00:32: "keep it the size that's in the gba to make
 * the blender appear sharper"); its own message box is then as sharp as the
 * rest, and the battle's panel is not put over it.
 */
#define CTR_BLENDER_NATIVE 1

static bool BlenderBoxShown(void)
{
    unsigned control = Reg(8), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;

    if (CTR_BLENDER_NATIVE) return false;

    if (!sCentred || sCentredScreen != CTR_CENTRED_BLENDER || !(Reg(0) & 0x100)) return false;
    if ((Reg(0x10) & 511) || (Reg(0x12) & 511) || (control & 128)) return false;
    if ((MapEntry(map, size, 2, 15) & 1023) != BLENDER_BOX_TILE
     || (MapEntry(map, size, 2 + BLENDER_BOX_COLUMNS - 1, 18) & 1023) != BLENDER_BOX_TILE + BLENDER_BOX_COLUMNS * 4 - 1)
        return false;
    return BoxTexture();
}

static void BlenderBoxSync(void)
{
    unsigned control = Reg(8), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    const uint16_t *colours = (const uint16_t *)sTexturePalette + 14 * 16;
    bool changed = !sBlenderText || memcmp(sBlenderColours, colours, sizeof(sBlenderColours)) != 0;
    uint16_t *data = sTextTex.data;

    for (unsigned i = 0; i < BLENDER_BOX_COLUMNS * 4 && !changed; ++i)
    {
        unsigned entry = MapEntry(map, size, 2 + i % BLENDER_BOX_COLUMNS, 15 + i / BLENDER_BOX_COLUMNS);
        unsigned address = chars + (entry & 1023) * 32;

        if (entry != sBlenderEntries[i] || address + 32 > 0x10000
            || memcmp(sBlenderWindow + i * 32, sMemory.vram + address, 32))
            changed = true;
    }
    if (!changed) return;
    memcpy(sBlenderColours, colours, sizeof(sBlenderColours));
    memset(data, 0, TEXT_TEX_W * TEXT_TEX_H * 2);
    for (unsigned i = 0; i < BLENDER_BOX_COLUMNS * 4; ++i)
    {
        unsigned entry = MapEntry(map, size, 2 + i % BLENDER_BOX_COLUMNS, 15 + i / BLENDER_BOX_COLUMNS);
        unsigned address = chars + (entry & 1023) * 32, bank = entry >> 12;
        unsigned cx = (i % BLENDER_BOX_COLUMNS) * 8, cy = (i / BLENDER_BOX_COLUMNS) * 8;

        sBlenderEntries[i] = (uint16_t)entry;
        if (address + 32 > 0x10000) address = 0;
        memcpy(sBlenderWindow + i * 32, sMemory.vram + address, 32);
        for (unsigned px2 = 0; px2 < 64; ++px2)
        {
            unsigned px = px2 & 7, py = px2 >> 3;
            unsigned sx = (entry & 1024) ? 7 - px : px, sy = (entry & 2048) ? 7 - py : py;
            unsigned index = (sBlenderWindow[i * 32 + sy * 4 + sx / 2] >> ((sx & 1) * 4)) & 15;
            uint16_t texel = 0;

            /*
             * The window's fill (index 1, white) and nothing are the panel.
             * The game's dark grey text and light grey shadow are for that
             * white; on the slate panel they are the battle's white text and
             * dark shadow. Anything else (the red arrow) keeps its colour.
             */
            if (index == 2)
                texel = 0xFFFF;
            else if (index == 3)
                texel = (uint16_t)(3 << 12 | 3 << 8 | 4 << 4 | 15);
            else if (index > 1)
            {
                uint16_t c = sTexturePalette[bank * 16 + index];

                texel = (uint16_t)(((c >> 12) & 15) << 12 | ((c >> 7) & 15) << 8 | ((c >> 2) & 15) << 4 | 15);
            }
            data[CtrVideo_Texel(cx + px, cy + py, TEXT_TEX_W)] = texel;
        }
    }
    C3D_TexFlush(&sTextTex);
    sBlenderText = true;
}

/* The texture given back to the battle's box, empty. */
static void BlenderBoxForget(void)
{
    if (!sBlenderText) return;
    sBlenderText = false;
    memset(sBlenderEntries, 0xFF, sizeof(sBlenderEntries));
    if (sTextTex.data)
    {
        memset(sTextTex.data, 0, TEXT_TEX_W * TEXT_TEX_H * 2);
        C3D_TexFlush(&sTextTex);
    }
}

/* How far below its place the text box is this frame (its slide in). */
static float BoxOffset(void)
{
    float t;

    if (sBoxHidden) return BOX_HIDDEN;
    if (sBoxSlide < 0) return 0;
    /* An ease out, slowing to rest without overshoot. */
    t = 1.0f - (float)sBoxSlide / BOX_SLIDE_FRAMES;
    return BOX_HIDDEN * t * t * t;
}

/* Once a frame: whether the box waits out of sight, and its slide. */
static void BoxFrame(void)
{
    static bool sliding;
    bool slidingNow = false;

    if (!sBattle)
    {
        sBoxHidden = sliding = false;
        if (!(sCentred && sCentredScreen == CTR_CENTRED_BLENDER)) BlenderBoxForget();
        /* The party or the bag over the battle: back from them, the box is
         * where it was, not slid in again as for a new battle. */
#if CTR_VOXEL_ENABLED
        if (!sBoxDecided || !CtrVoxel_InBattle())
#endif
            sBoxDecided = sBoxBarsUp = false;
        sBoxSlide = -1;
        sBoxBattleFrames = 0;
        /* The next battle's message window is read afresh, and the last
         * one's text cleared: the next opens on the empty box, which only
         * clears the texture when it held a window. */
        sBoxText = false;
        if (sBoxEntries[0] != 0xFFFF && sTextTex.data)
        {
            memset(sTextTex.data, 0, TEXT_TEX_W * TEXT_TEX_H * 2);
            C3D_TexFlush(&sTextTex);
        }
        memset(sBoxEntries, 0xFF, sizeof(sBoxEntries));
        return;
    }
    ++sBoxBattleFrames;
    if (sBoxSlide >= 0 && ++sBoxSlide > BOX_SLIDE_FRAMES) sBoxSlide = -1;
    /* Only a battle over the voxel world, decided as it begins: the world is
     * there from its first frames, the camera's flight a little later. */
    if (!sBoxDecided)
    {
        /* Through the fade in, until there is a picture: the world, or a
         * message already in a 2D battle. */
        if (sBattleWorld && !sBoxText) sBoxHidden = true;
        if (sBattleWorld || sBoxText) sBoxDecided = true;
    }
    if (sBoxHidden)
    {
        bool barsGone = false;

        slidingNow = CtrBattleIntro_Sliding() != 0;
#if CTR_VOXEL_ENABLED
        {
            CtrVoxelBattleIntro intro;

            CtrVoxel_BattleIntro(&intro);
            if (intro.bars > 0.9f) sBoxBarsUp = true;
            barsGone = sBoxBarsUp && intro.bars < BOX_BARS_LEAVING;
        }
#endif
        /* In as the camera lands: the cinema bars leaving, the intro's
         * scenery done sliding, the first message begun, or, whatever
         * happens, after ten seconds. */
        if (barsGone || sBoxText || (sliding && !slidingNow) || sBoxBattleFrames > 600)
        {
            sBoxHidden = false;
            sBoxSlide = 0;
        }
        sliding = slidingNow;
    }
    /*
     * The player's trainer goes with it: its picture ends where the box
     * covers it. Out of sight while the box is (all of it: the picture is
     * taller than the box), up with it as it comes, arriving together.
     */
    {
        float offset = BoxOffset();

        CtrBattleHud_LiftPlayerTrainer((int)lroundf(offset > 0 ? offset * (BOX_TRAINER_HIDDEN / BOX_HIDDEN)
                                                               : offset / CTR_BATTLE_ZOOM));
    }
}

/*
 * The panel's art under the fade the message box's palette (BG palette 0) is
 * under, as a tint: the colour it goes towards and how far. A fade of every
 * palette in even steps is already a tint (UpdatePalette, sPaletteFade); the
 * battle's end fades by its own steps (BeginFastPaletteFade), which only the
 * palette shows - the text, drawn in the palette's colours, follows it, and
 * so must the panel. Read from white (colour 1) and the colour furthest from
 * it, as the info boxes are (3ds_battle_hud.c FadeOf).
 */
static void BoxFadeTint(C2D_ImageTint *tint)
{
    const uint16_t *unfaded = gPlttBufferUnfaded, *now = sMemory.palette;
    unsigned a = unfaded[1] & 0x7fff, fa = now[1] & 0x7fff, b = a, fb = fa;
    int best = 0;
    float k = 0, target[3];

    *tint = sTint;
    if (sPaletteFade > 0 || !memcmp(unfaded, now, 32)) return;
    for (unsigned i = 2; i < 16; ++i)
    {
        unsigned c = unfaded[i] & 0x7fff;
        int d = 0;

        for (int ch = 0; ch < 15; ch += 5)
        {
            int e = (int)((a >> ch) & 31) - (int)((c >> ch) & 31);
            d += e < 0 ? -e : e;
        }
        if (d > best)
        {
            best = d;
            b = c;
            fb = now[i] & 0x7fff;
        }
    }
    if (best == 0) return;
    /* How far, from the channel the two differ most in. */
    {
        int most = 0;

        for (int ch = 0; ch < 15; ch += 5)
        {
            int ua = (a >> ch) & 31, ub = (b >> ch) & 31, d = ua > ub ? ua - ub : ub - ua;

            if (d > most)
            {
                most = d;
                k = 1.0f - (float)((int)((fa >> ch) & 31) - (int)((fb >> ch) & 31)) / (float)(ua - ub);
            }
        }
    }
    if (k < 0.02f) return;
    if (k > 1) k = 1;
    /* Towards what: white's channels solved for it. */
    for (int ch = 0; ch < 3; ++ch)
    {
        float u = (a >> (ch * 5)) & 31, f = (fa >> (ch * 5)) & 31, t = (f - u * (1 - k)) / k;

        target[ch] = t < 0 ? 0 : t > 31 ? 255 : t * 255 / 31;
    }
    /*
     * How far the panel itself is, by its own colour (the window's fill,
     * colour 15): a fade in even steps takes every colour the same part of
     * the way, the battle's end takes the same amount off each channel, which
     * brings the panel's mid tones down well before white.
     */
    {
        unsigned u = unfaded[15] & 0x7fff, f = now[15] & 0x7fff;
        float moved = 0, way = 0;

        for (int ch = 0; ch < 3; ++ch)
        {
            float uc = (u >> (ch * 5)) & 31, fc = (f >> (ch * 5)) & 31, tc = target[ch] * 31 / 255;

            moved += fabsf(fc - uc);
            way += fabsf(tc - uc);
        }
        if (way > 0.5f)
            k = moved / way > 1 ? 1 : moved / way;
    }
    C2D_PlainImageTint(tint, C2D_Color32((uint8_t)target[0], (uint8_t)target[1], (uint8_t)target[2], 255), k);
}

/* The blender's message box over the finished picture, at screen coordinates. */
static void DrawBlenderBox(void)
{
    C2D_ImageTint art;

    if (!BlenderBoxShown()) return;
    BlenderBoxSync();
    BoxFadeTint(&art);
    C2D_Flush();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
    {
        const float cap = (float)sBoxCapW, h = (float)sBoxArtH, y0 = (float)sBoxArtY;
        const Tex3DS_SubTexture left = {(u16)sBoxCapW, (u16)sBoxArtH, 0, 1, cap / BOX_TEX_W, 1 - h / BOX_TEX_H};
        const Tex3DS_SubTexture right = {(u16)sBoxCapW, (u16)sBoxArtH, cap / BOX_TEX_W, 1, 0, 1 - h / BOX_TEX_H};
        const float mu = (BOX_MIDDLE_X + 0.5f) / BOX_TEX_W;
        const Tex3DS_SubTexture middle = {1, (u16)sBoxArtH, mu, 1, mu, 1 - h / BOX_TEX_H};
        const Tex3DS_SubTexture text = {BLENDER_BOX_COLUMNS * 8, 32, 0, 1,
                                        BLENDER_BOX_COLUMNS * 8.0f / TEXT_TEX_W, 0};

        C2D_DrawImageAt((C2D_Image){&sBoxTex, &left}, 0, y0, 0, &art, 1, 1);
        C2D_DrawImageAt((C2D_Image){&sBoxTex, &middle}, cap, y0, 0, &art, CTR_GAME_WIDTH - 2 * cap, 1);
        C2D_DrawImageAt((C2D_Image){&sBoxTex, &right}, CTR_GAME_WIDTH - cap, y0, 0, &art, 1, 1);
        /* The window: GBA (16, 120), where the battle's is on its panel. */
        C2D_DrawImageAt((C2D_Image){&sTextTex, &text}, 16 + BOX_TEXT_SHIFT, (CTR_GAME_HEIGHT - 48) + 8, 0,
                        &sTint, 1, 1);
    }
    C2D_Flush();
    BlendForget();
}

/* The text box in HD, if BG0 shows the message box; false to draw the GBA's. */
static bool DrawBattleTextHd(unsigned bg)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    unsigned scrollX = Reg(0x10 + bg * 4) & 511, scrollY = Reg(0x12 + bg * 4) & 511;
    int down = scrollY >= 256 ? 512 - (int)scrollY : -(int)scrollY;
    float y0, shift = sLayerShift;
    bool empty;

    if (bg != 0 || scrollX != 0 || down < 0 || down > 64 || (control & 128)) return false;
    /* The message window put on the box; or not yet, through the intro: the
     * box's own frame (textbox_map.bin) round its plain fill. */
    if ((MapEntry(map, size, 2, 15) & 1023) == 0x90 && (MapEntry(map, size, 27, 18) & 1023) == 0x90 + 103)
        empty = false;
    else if ((MapEntry(map, size, 2, 15) & 1023) == 0x0a && (MapEntry(map, size, 27, 18) & 1023) == 0x0a
             && (MapEntry(map, size, 0, 14) & 1023) == 0x03 && (MapEntry(map, size, 29, 19) & 1023) == 0x11)
        empty = true;
    else
        return false;
    if (!BoxTexture()) return false;
    if (empty)
    {
        /* Nothing to show; the window is read afresh when it is put there. */
        if (sBoxEntries[0] != 0xFFFF)
        {
            memset(sBoxEntries, 0xFF, sizeof(sBoxEntries));
            memset(sTextTex.data, 0, TEXT_TEX_W * TEXT_TEX_H * 2);
            C3D_TexFlush(&sTextTex);
        }
        sBoxText = false;
    }
    else
        BoxWindowSync(map, size, chars);

    /* Above the text box: windows, where the game put them. */
    {
        uint32_t before = sStats.tiles;
        DrawBattleCut(bg, 0, 240, 0, BATTLE_BAND_TOP, 0);
        if (sStats.tiles != before) sTextAbove = true;
    }
    y0 = sBoxArtY + down + BoxOffset();
    sBoxShown = sStats.frames;
    if (y0 >= CTR_GAME_HEIGHT) return true;
    /* Layers set the blend for BG0: its effects bit is in the key. */
    HudBlend(bg, (sBlendKey >> 8) & 1);
    ViewBase();
    {
        C2D_ImageTint art;
        const float cap = (float)sBoxCapW, h = (float)sBoxArtH;
        const Tex3DS_SubTexture left = {(u16)sBoxCapW, (u16)sBoxArtH, 0, 1, cap / BOX_TEX_W, 1 - h / BOX_TEX_H};
        const Tex3DS_SubTexture right = {(u16)sBoxCapW, (u16)sBoxArtH, cap / BOX_TEX_W, 1, 0, 1 - h / BOX_TEX_H};
        const float mu = (BOX_MIDDLE_X + 0.5f) / BOX_TEX_W;
        const Tex3DS_SubTexture middle = {1, (u16)sBoxArtH, mu, 1, mu, 1 - h / BOX_TEX_H};
        const Tex3DS_SubTexture text = {208, 32, 0, 1, 208.0f / TEXT_TEX_W, 0};

        BoxFadeTint(&art);

        C2D_DrawImageAt((C2D_Image){&sBoxTex, &left}, shift, y0, 0, &art, 1, 1);
        C2D_DrawImageAt((C2D_Image){&sBoxTex, &middle}, cap + shift, y0, 0, &art, CTR_GAME_WIDTH - 2 * cap, 1);
        C2D_DrawImageAt((C2D_Image){&sBoxTex, &right}, CTR_GAME_WIDTH - cap + shift, y0, 0, &art, 1, 1);
        /* The message window: GBA (16, 120), on the screen where the band puts it. */
        C2D_DrawImageAt((C2D_Image){&sTextTex, &text}, 16 + BOX_TEXT_SHIFT + shift,
                        (CTR_GAME_HEIGHT - 48) + 8 + down + BoxOffset(), 0, &sTint, 1, 1);
        sStats.tiles += 4;
    }
    C2D_Flush();
    BlendForget();
    return true;
}

static void DrawBattleText(unsigned bg)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    bool color256 = (control & 128) != 0;
    unsigned scrollX = Reg(0x10 + bg * 4) & 511, scrollY = Reg(0x12 + bg * 4) & 511;
    unsigned rows = (size & 2) ? 64 : 32;
    /* The column under the left edge of the picture: the left cap. */
    unsigned first = scrollX >> 3;
    int ox = (int)(scrollX & 7), oy = (int)(scrollY & 7);
    int fill0 = 240 - BATTLE_BAND_CAP + VIEW_LEFT, fill1 = VIEW_RIGHT - BATTLE_BAND_CAP;
    int x0 = fill0, x1 = fill1, y0 = BATTLE_BAND_TOP, y1 = 160;

    if (DrawBattleTextHd(bg)) return;
    /* Above the text box: windows, where the game put them. */
    uint32_t before = sStats.tiles;
    DrawBattleCut(bg, 0, 240, 0, BATTLE_BAND_TOP, 0);
    if (sStats.tiles != before) sTextAbove = true;
    /* The box from its left cap, on the left edge of the screen... */
    DrawBattleCut(bg, VIEW_LEFT, fill0, BATTLE_BAND_TOP, 160, VIEW_LEFT);
    /* ...its right cap on the right edge... */
    DrawBattleCut(bg, fill1, VIEW_RIGHT, BATTLE_BAND_TOP, 160, VIEW_RIGHT - 240);
    /*
     * ...and its middle in between. A row is a frame of caps and a middle:
     * the five-tile rows of the message box have two cap tiles and then the
     * middle (numbered one after the cap), the three-tile rows of the menu
     * boxes one cap and then the middle itself. Column 2 tells which, since
     * the message window starts there and never holds the middle tile.
     */
    if (!ClipCell(&x0, &x1, &y0, &y1)) return;
    C2D_Flush();
    Scissor(x0, y0, x1, y1);
    ViewBase();
    for (int py = ((y0 + oy) & ~7) - oy; py < y1; py += 8)
    {
        unsigned row = ((unsigned)(py + (int)scrollY) >> 3) & (rows - 1);
        unsigned cap = MapEntry(map, size, first, row), inner = MapEntry(map, size, first + 1, row);
        unsigned middle, next = MapEntry(map, size, first + 2, row);
        int slot;

        if (!cap && !inner) continue;
        middle = next == inner ? inner : (inner & ~1023u) | ((inner + 1) & 1023);
        slot = EntrySlot(chars, middle, color256);
        if (slot < 0) continue;
        for (int px = ((x0 + ox) & ~7) - ox; px < x1; px += 8)
            DrawSlot(slot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y, middle & 1024, middle & 2048);
    }
    C2D_Flush();
    RestoreScissor();
}

/*
 * The level-up box (battle_script_commands.c, Cmd_drawlvlupbox): BG1 put in
 * front of BG0 while it is up. Magnified with the scene, it went down past
 * the screen's edge and the text box, drawn after the scene, covered it; it
 * goes with the text box instead, at 1:1 over it, its right edge on the
 * screen's as the GBA's is on the box's (DrawBattleTextLayer).
 */
static unsigned BattleBoxLayers(void)
{
    if (!sBattle || !(Reg(0) & 0x200) || (Reg(0xa) & 3) >= (Reg(8) & 3))
        return 0;
    return 1u << 1;
}

/*
 * The text box is not magnified: it keeps its own pixels on the bottom 48
 * lines, under a scene composed at CTR_BATTLE_ZOOM. The rectangle being
 * composed is carried from the scene's coordinates to the box's through the
 * screen, drawn there, and put back. The level-up box the same way, whole.
 */
static void DrawBattleTextLayer(unsigned bg)
{
    int viewX = sViewX, viewY = sViewY;
    float zoom = sZoom, offX = sOffX, offY = sOffY;
    int clipX0 = sClipX0, clipY0 = sClipY0, clipX1 = sClipX1, clipY1 = sClipY1;

    float shift = sLayerShift;

    sZoom = 1.0f;
    sOffX = sOffY = 0.0f;
    sLayerShift = shift * sShiftZoom;
    sViewX = CTR_BATTLE_X;
    sViewY = CTR_BATTLE_Y;
    sClipX0 = (int)roundf((clipX0 + viewX) * zoom + offX) - sViewX;
    sClipX1 = (int)roundf((clipX1 + viewX) * zoom + offX) - sViewX;
    sClipY0 = (int)roundf((clipY0 + viewY) * zoom + offY) - sViewY;
    sClipY1 = (int)roundf((clipY1 + viewY) * zoom + offY) - sViewY;
    if (bg == 0)
        DrawBattleText(bg);
    else
        DrawBattleCut(bg, VIEW_RIGHT - 240, VIEW_RIGHT, 0, 160, VIEW_RIGHT - 240);
    C2D_Flush();
    sZoom = zoom;
    sOffX = offX;
    sOffY = offY;
    sLayerShift = shift;
    sViewX = viewX;
    sViewY = viewY;
    sClipX0 = clipX0;
    sClipY0 = clipY0;
    sClipX1 = clipX1;
    sClipY1 = clipY1;
    RestoreScissor();
    ViewBase();
}

/* Whether a tile row of a background has anything to show across the screen. */
static bool BattleRowShown(unsigned map, unsigned size, unsigned chars, bool color256,
                           unsigned row, unsigned column, unsigned count)
{
    for (unsigned i = 0; i < count; ++i)
        if (EntrySlot(chars, MapEntry(map, size, column + i, row), color256) >= 0)
            return true;
    return false;
}

/*
 * The battle terrain split at CTR_BATTLE_SIDE_SPLIT (ctr_battle_layout.h):
 * the opponent's half above it drawn CTR_BATTLE_ENEMY_RISE lines higher, the
 * player's half below it CTR_BATTLE_PLAYER_DROP lower, as the game moves the
 * two sides' sprites. Only while BG3 holds the terrain, not a move's
 * background, which is drawn for the whole screen.
 */
/*
 * Surf's wave (battle_anim_water.c, CtrVideo_SetBattleWave): the layer it is
 * on while it runs, and whether it comes down from the top (the opponent's)
 * or rises from below (the player's).
 *
 * The 3DS shows more of the scene than the GBA's picture - some 26 lines of
 * scenery above line 0, the ground beside the text box below line 115 - and
 * the wave carries on over all of it as it would on a taller screen: the
 * crest and the foam rise on through the lines above the picture until the
 * water has covered the top of the screen, as it ends up covering the GBA's
 * (the fade is held until then: CtrVideo_BattleLinesAbove). Its map is read
 * on in order, never round: the map wraps, and the water's far end, come
 * round, was a blue bar over the rising crest and a strip along the top
 * (BattleWaveLines).
 */
extern unsigned char gAnimScriptActive;
static unsigned sBattleWaveLayers;
static bool sWaveFromTop;

/* The layers the wave is on now, none without an animation: left over from
 * one that was cut short, they would be the next one's. */
static unsigned BattleWaveLayers(void)
{
    if (!gAnimScriptActive) sBattleWaveLayers = 0;
    return sBattleWaveLayers;
}

static bool BattleWaveLayer(unsigned bg)
{
    return (BattleWaveLayers() & (1u << bg)) != 0;
}

/*
 * A move's layer over the whole screen, weather as the GBA draws it: the
 * sand of Sandstorm, Haze's fog (CtrVideo_SetBattleScreenLayer). Drawn on
 * through the lines above the picture as the terrain is, and as Surf's
 * wave is but wrapping as the GBA's map does (it is a repeating pattern).
 * Left out there, the strip above the picture stayed clear over a screen of
 * sand (hardware, 2026-11-19). None without an animation.
 */
static unsigned sBattleScreenLayers;

static unsigned BattleScreenLayers(void)
{
    if (!gAnimScriptActive) sBattleScreenLayers = 0;
    return sBattleScreenLayers;
}

void CtrVideo_SetBattleScreenLayer(unsigned layers)
{
    sBattleScreenLayers = layers & 6u;
}

/*
 * The lines Surf's wave is drawn on, out of [*first, *end): those its map
 * reaches without wrapping, which are also the ones the GBA blends it in on
 * (its BLDALPHA per line leaves the others out). The map is 256 lines high
 * and the layer's scroll says where its first line is:
 *
 * - the player's wave rises: the crest's top is the map's first line, the
 *   water under it runs to the map's last. Above the first line the map has
 *   wrapped - the water's far end, where there should be air;
 * - the opponent's comes down from the top: the foam at its front is the
 *   map's last line, the water behind it runs up the map. From the map's
 *   first line down it has wrapped.
 */
static void BattleWaveLines(unsigned bg, int *first, int *end)
{
    unsigned scroll = Reg(0x12 + bg * 4);

    if (sWaveFromTop)
    {
        /* The map's first line is on line `front`, the wave's front. */
        int front = (int)((0u - scroll) & 255);

        if (*end > front) *end = front;
    }
    else
    {
        /* The map's first line is on line -y, its last 256 further down. */
        int y = (int)((scroll + 128) & 255) - 128;

        if (*first < -y) *first = -y;
        if (*end > 256 - y) *end = 256 - y;
    }
}

static bool BattleTerrainSplit(unsigned bg)
{
    return sBattle && bg == 3 && !CtrBattleBg_MoveBgShown();
}

/*
 * The terrain line shown on line y of the split terrain. Between the two
 * halves the lines are filled from the four just below the split - open
 * ground on every terrain, the opponent's platform ending above it and the
 * player's starting well below - repeated: the terrain's stripes repeat
 * every four lines, so they carry on the half below without a seam.
 */
/* Under the text box (BattleGroundCompose): open ground only. */
static bool sBattleGroundOpen;

static int BattleTerrainLine(int y)
{
    const int top = CTR_BATTLE_SIDE_SPLIT - CTR_BATTLE_ENEMY_RISE;
    const int bottom = CTR_BATTLE_SIDE_SPLIT + CTR_BATTLE_PLAYER_DROP;

    /* The four lines below the split, open ground on every terrain: the
     * last four of the picture cross the player's platform, which, repeated
     * on down, came out stretched under the box. */
#ifdef POKEMON_HNS
    /* Art painted on down under the picture (sSideBelow): one picture, with
     * no platforms to move apart, so it is not split at all - the lines
     * repeated at the split showed as a smear across its rocks and slopes.
     * Every line as it is, to the art's end, then mirrored back up. */
    if (sSideBelow)
    {
        int line = y;

        if (line >= SIDE_BELOW_END) line = 2 * SIDE_BELOW_END - 1 - line;
        return line;
    }
#endif
    if (sBattleGroundOpen)
        return CTR_BATTLE_SIDE_SPLIT + (y & 3);

    if (y < top) return y + CTR_BATTLE_ENEMY_RISE;
    if (y < bottom) return CTR_BATTLE_SIDE_SPLIT + ((y - bottom) & 3);
    /* The terrain's map is empty from line 112, where the GBA's text box
     * began. */
    if (y - CTR_BATTLE_PLAYER_DROP >= BATTLE_BAND_TOP)
    {
        int below = y - CTR_BATTLE_PLAYER_DROP - BATTLE_BAND_TOP;
#ifdef POKEMON_HNS
        /* Heart & Soul: the map's row under the picture, which battle_bg.c
         * fills (CtrTerrainBottom: art painted for it, or the last row
         * mirrored, so the player's platform closes as the ellipse it is).
         * Its last four lines repeated stretched the platform's rim into
         * stripes above the box. (Under the box, open ground:
         * BattleGroundCompose.) */
        if (below < 8)
            return y - CTR_BATTLE_PLAYER_DROP;
#endif
        return BATTLE_BAND_TOP - 4 + (below & 3);
    }
    return y - CTR_BATTLE_PLAYER_DROP;
}

/* The evolution scene (CtrVideo_SetObjectsOnGbaScreen): its sprites that
 * the GBA kept off its screen stay off, and the layer it scrolls to its
 * second page wraps within that page across the wide view. */
static bool sObjectsOnGbaScreen;

/* Lines the tile walk below shows moved by: the line it draws at y is y + this. */
static int sBattleBgLineShift;

#ifdef POKEMON_HNS
/*
 * The painted strip above the picture (CtrVideo_SetBattleTopArt), lines
 * [y0, y1) of the 32 above line 0, at scroll (scrollX, scrollY): for a
 * layer drawn line by line from its texture (DrawLineLayer), which holds
 * the GBA's VRAM version of the strip. The intro scrolls the terrain line by
 * line as it slides in; the strip then showed that version, and changed to
 * the painted one the moment the slide ended.
 */
/*
 * A terrain with no sides painted for it (CtrVideo_SetBattleSideArt): the
 * strips the 3DS shows beside the GBA's 240 columns are drawn from whatever
 * the map holds past the picture - on its second screen (behind a caught
 * Pokemon) the far edge of the first, which does not meet it: a strip of
 * rock down the right of a lake (hardware, 2026-11-17). With the picture at
 * rest on either screen they are the picture's own edge instead, mirrored
 * outwards, which always meets it. `px` (GBA pixels from the picture's left)
 * is moved to the cell to draw there; true when that cell is to be flipped.
 */
static bool BattleSideMirror(unsigned bg, unsigned scrollX, int *px)
{
    if (!sBattle || bg != 3 || sSideOn || (scrollX & 255) || MoveBgPlain()) return false;
    if (*px < 0 && *px >= -64) { *px = -*px - 8; return true; }
    if (*px >= 240 && *px < 304) { *px = 472 - *px; return true; }
    return false;
}

/*
 * What carries a row of the picture on past its edge, in place of the mirror
 * (BattleSideMirror): a cell of that row whose tile meets a copy of itself
 * side by side (its first and last pixel columns are the same) and meets the
 * picture's outermost pixel column. A plain backdrop then stays plain past
 * the end of the foe's platform, where the mirror showed that end a second
 * time beside it (the Battle Frontier, hardware, 2026-11-17). 0xFFFFFFFF if
 * the row has none: it is mirrored, which at least closes whatever crosses
 * the edge there.
 */
static unsigned TileEdgeColumn(unsigned chars, unsigned entry, bool color256, bool last, unsigned char out[8])
{
    unsigned address = chars + (entry & 1023) * (color256 ? 64 : 32);
    bool hflip = (entry & 0x400) != 0, vflip = (entry & 0x800) != 0;

    if (address + (color256 ? 64 : 32) > 0x10000) return 0;
    if (hflip) last = !last;
    for (unsigned y = 0; y < 8; ++y)
    {
        unsigned line = address + (vflip ? 7 - y : y) * (color256 ? 8 : 4);

        if (color256)
            out[y] = last ? Read16(line + 6) >> 8 : Read16(line) & 255;
        else
            out[y] = last ? Read16(line + 2) >> 12 : Read16(line) & 15;
    }
    return 1;
}

static unsigned BattleSideCarry(unsigned map, unsigned size, unsigned chars, bool color256, unsigned page,
                                unsigned mask, unsigned scrollX, unsigned row, bool right)
{
    unsigned char want[8], first[8], last[8];
    unsigned best = 0xFFFFFFFFu;
    int bestSame = 0;
    unsigned edge = MapEntry(map, size, page | (((unsigned)((right ? 232 : 0) + (int)scrollX) >> 3) & mask), row);

    if (!TileEdgeColumn(chars, edge, color256, right, want)) return 0xFFFFFFFFu;
    for (int n = 0; n < 30; ++n)
    {
        int px = right ? 232 - n * 8 : n * 8;
        unsigned entry = MapEntry(map, size, page | (((unsigned)(px + (int)scrollX) >> 3) & mask), row);

        if (!TileEdgeColumn(chars, entry, color256, false, first) || !TileEdgeColumn(chars, entry, color256, true, last))
            continue;
        /* Same palette as the edge, or the same indices are other colours. */
        if (!color256 && (entry >> 12) != (edge >> 12)) continue;
        if (!memcmp(first, last, 8))
        {
            int same = 0;

            for (int y = 0; y < 8; ++y)
                same += first[y] == want[y];
            if (same == 8) return entry;
            /* Or the nearest to it, if near enough: a line or two of an
             * edge that just reaches the last column. */
            if (same > bestSame) { bestSame = same; best = entry; }
        }
    }
    if (bestSame >= 5) return best;
    return 0xFFFFFFFFu;
}

static void DrawPaintTop(unsigned scrollX, unsigned scrollY, int y0, int y1)
{
    int sy = (int)scrollY - (scrollY >= 256 ? 512 : 0), ox = (int)(scrollX & 7);
    bool batch;

    if (y1 > -sy) y1 = -sy;
    if (y0 >= y1) return;
    C2D_Flush();
    Scissor(sClipX0, y0, sClipX1, y1);
    ViewBase();
    batch = TileWalkBegin();
    for (int r = 0; r < 4; ++r)
    {
        int py = r * 8 - 32 - sy;

        if (py + 8 <= y0 || py >= y1) continue;
        for (int px = ((sClipX0 + ox) & ~7) - ox; px < sClipX1; px += 8)
        {
            int from = px;
            bool flip = BattleSideMirror(3, scrollX, &from);
            unsigned column = ((unsigned)(from + (int)scrollX) >> 3) & 63;
            unsigned art = PaintTopArt(r, column) ^ (flip ? 0x400u : 0u);
            int slot = GetTileSlot(PAINT_VRAM_BASE + (art & 1023) * 32, ArtBank(art), false);

            if (slot >= 0)
                TileWalkSlot(batch, slot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y,
                             art & 1024, art & 2048);
        }
    }
    TileWalkEnd(batch);
    C2D_Flush();
    RestoreScissor();
}
#endif

/* A line's own horizontal scroll for DrawBattleBg (DrawBattleBgLines), or -1. */
static int sBattleBgScrollX = -1;

/* hns767: a 32-column map whose first 32 rows each repeat after 16 columns. */
static bool EntryMapRepeats(unsigned map)
{
    static uint32_t frame = ~0u;
    static unsigned lastMap = ~0u;
    static bool repeats;

    if (frame == sStats.frames && lastMap == map) return repeats;
    frame = sStats.frames;
    lastMap = map;
    repeats = true;
    for (unsigned i = 0; i < 32 * 32 && repeats; ++i)
        repeats = Read16(map + i * 2) == Read16(map + ((i & ~31u) | ((i + 16) & 31)) * 2);
    return repeats;
}

/* hns770: the entry map's last row with a tile (screen 28's 32 rows), or -1. */
static int EntryLastRow(unsigned map)
{
    for (int row = 31; row >= 0; --row)
        for (unsigned c = 0; c < 32; ++c)
            if (Read16(map + (unsigned)(row * 32 + c) * 2) & 1023) return row;
    return -1;
}

/* hns770: the layers holding the intro's entry picture while it wraps
 * across the wide view (DrawBattleBg), for the ground beside the text box. */
static unsigned EntryFillLayers(void)
{
    unsigned layers = 0;

    if (!sBattle || !CtrBattleIntro_Sliding()) return 0;
    for (unsigned bg = 1; bg <= 2; ++bg)
    {
        unsigned control = Reg(8 + bg * 2);

        if ((Reg(0) & (0x100u << bg)) && !((control >> 14) & 1) && ((control >> 8) & 31) == 28
            && EntryMapRepeats(((control >> 8) & 31) * 0x800))
            layers |= 1u << bg;
    }
    return layers;
}

static void DrawBattleBg(unsigned bg)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    bool color256 = (control & 128) != 0;
    unsigned scrollX = (sBattleBgScrollX >= 0 ? (unsigned)sBattleBgScrollX : Reg(0x10 + bg * 4)) & 511, scrollY = (Reg(0x12 + bg * 4) + sBattleBgLineShift) & 511;
    unsigned columns = (size & 1) ? 64 : 32, rows = (size & 2) ? 64 : 32;
    int ox = (int)(scrollX & 7), oy = (int)(scrollY & 7);
    int x0 = sClipX0, x1 = sClipX1, y0 = sClipY0, y1 = sClipY1;
    unsigned firstColumn, count;
    unsigned lastEntry = ~0u;
    int lastSlot = -1;
    bool wraps = columns == 64;

    if (!wraps)
    {
        MeasureStill(bg);
        wraps = sPanorama[bg];
    }
    /* A move's layer over the whole screen (CtrVideo_SetBattleScreenLayer)
     * goes on across the wide view whatever the measure says: Attract's
     * hearts were cut to the GBA's 240 columns, the panorama measure
     * reading part of its gradient (colour 0 tiles) as empty. */
    if (!wraps && (BattleScreenLayers() & (1u << bg)))
        wraps = true;
    /* hns767: the intro's entry layer (battle_bg.c's LoadBattleEnvironmentEntryGfx,
     * screen 28) while the scenery slides in, when its map repeats every 16
     * columns (the pond's waves, the grass, sand and water bands): it carries
     * on across the wide view as the GBA wraps it. Cut to 240, the pond's
     * waves stopped 32 pixels short of each edge (hardware, 2026-12-05). The
     * entry pictures that don't repeat (rocks, buildings) stay cut. */
    /* hns770: and below its band, its last row carried on down to the screen's
     * bottom, behind the text box and beside it (BattleGroundCompose): the
     * pond's waves end where the GBA's text box begins, and the 3DS's box,
     * lower and inset, showed a band of still water under them and the shore
     * in its corners (the user, 2026-12-05). */
    int entryLast = -1, entryEnd = 0;

    if (!(size & 1) && ((control >> 8) & 31) == 28 && CtrBattleIntro_Sliding() && EntryMapRepeats(map))
    {
        int sy = (int)(scrollY & 255) - ((scrollY & 255) >= 128 ? 256 : 0);

        wraps = true;
        entryLast = EntryLastRow(map);
        entryEnd = entryLast * 8 + 8 - sy;
    }
    if (!wraps)
    {
        DrawBattleCut(bg, 0, 240, 0, 160, 0);
        return;
    }
    if (!ClipCell(&x0, &x1, &y0, &y1)) return;
    firstColumn = (unsigned)(((x0 + ox) & ~7) - ox + (int)scrollX) >> 3;
    count = (unsigned)(x1 - (((x0 + ox) & ~7) - ox) + 7) / 8 + 1;
    /*
     * Above the picture a layer only carries on if its art reaches the top
     * edge. The entry grass of the intro is a band that slides down out of
     * the picture: its map wraps it round to the top, which the GBA never
     * shows and which here repeated the grass along the top of the screen.
     */
    /* Surf's wave carries on too, as far as its map goes without wrapping
     * (DrawBattleBgSplit cuts the rest off). */
    bool above = bg == 3 || BattleWaveLayer(bg) || (BattleScreenLayers() & (1u << bg))
              || BattleRowShown(map, size, chars, color256, (scrollY >> 3) & (rows - 1), firstColumn, count);
    bool batch;
    /*
     * The evolution scene keeps the battle's background on BG3, scrolled to
     * its second page (256), out of the GBA's sight behind its own layers;
     * across the wide view its first page came back at the left edge - a
     * piece of the battle's platform halfway down. Within that page there.
     */
    unsigned page = 0, mask = columns - 1;

    if (sObjectsOnGbaScreen && columns == 64)
    {
        page = (scrollX >> 3) & 32;
        mask = 31;
    }

    ViewBase();
    batch = TileWalkBegin();
    for (int py = ((y0 + oy) & ~7) - oy; py < y1; py += 8)
    {
        int row = (int)(((unsigned)(py + (int)scrollY) >> 3) & (rows - 1));

        if (entryLast >= 0 && py >= entryEnd) row = entryLast;
        if (py + 8 <= 0 && !above) continue;
        /* The screen layer's painted strip above the picture
         * (CtrVideo_SetBattleLayerTopArt). */
        if (sLayerTopBg == (int)bg && (BattleScreenLayers() & (1u << bg)) && sCellColLo < 0)
        {
            int line = py + (int)scrollY - (scrollY >= 256 ? 512 : 0);

            if (line < 0)
            {
                int band = (-line - 1) >> 3;
                int r = band < 4 ? 3 - band : 0;

                for (int px = ((x0 + ox) & ~7) - ox; px < x1; px += 8)
                {
                    int col = (px + 24) >> 3;
                    int slot;

                    if (col < 0) col = 0;
                    if (col >= LAYER_TOP_COLUMNS) col = LAYER_TOP_COLUMNS - 1;
                    slot = GetTileSlot(PAINT_VRAM_BASE + (LAYER_TOP_BASE + sLayerTopMap[r][col]) * 32,
                                       sLayerTopBank, false);
                    lastEntry = ~0u;
                    if (slot >= 0)
                        TileWalkSlot(batch, slot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y, 0, 0);
                }
                continue;
            }
        }
#ifdef POKEMON_HNS
        /*
         * HnS's terrain is one picture; battle_bg.c fills the map's rows
         * 31..20 with its top edge carried upwards (CtrMirrorTerrainTop), so
         * above the picture those rows are drawn in order, the highest one
         * repeated past them.
         */
        {
            int line = py + (int)scrollY - (scrollY >= 256 ? 512 : 0);

            /* Not a move's background (LoadMoveBg): that has no top edge
             * carried up its map and none of the terrain's painted strip, which
             * was drawn over it in the move's palette (Aurora Beam). Its top
             * row repeats above the picture, below. */
            if (bg == 3 && line < 0 && !MoveBgPlain())
            {
                int band = (-line - 1) >> 3;
                unsigned above = band < 12 ? 31u - (unsigned)band : 20u;

                for (int px = ((x0 + ox) & ~7) - ox; px < x1; px += 8)
                {
                    int from = px;
                    bool flip = BattleSideMirror(bg, scrollX, &from);
                    unsigned column = page | (((unsigned)(from + (int)scrollX) >> 3) & mask);
                    unsigned entry;

                    if (sCellColLo >= 0 && ((int)(column & 63) < sCellColLo || (int)(column & 63) > sCellColHi))
                        continue;
                    entry = MapEntry(map, size, column, above) ^ (flip ? 0x400u : 0u);

                    /* The painted strip as painted (CtrVideo_SetBattleTopArt):
                     * its rows over the picture, its first row above them
                     * mirrored and again as it is, as battle_bg.c lays out the
                     * map (CtrPaintedTerrainTop). */
                    if (sPaintOn)
                    {
                        int high = band < 12 ? band : 11;
                        unsigned art = PaintTopArt(high < 4 ? 3 - high : 0, column) ^ (flip ? 0x400u : 0u);
                        int slot;

                        if (high >= 4 && ((high - 3) & 1)) art ^= 0x800;
                        slot = GetTileSlot(PAINT_VRAM_BASE + (art & 1023) * 32, ArtBank(art), false);
                        lastEntry = ~0u;
                        if (slot >= 0)
                            TileWalkSlot(batch, slot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y,
                                         art & 1024, art & 2048);
                        continue;
                    }
                    if (entry != lastEntry)
                    {
                        lastEntry = entry;
                        lastSlot = EntrySlot(chars, entry, color256);
                    }
                    if (lastSlot >= 0)
                        TileWalkSlot(batch, lastSlot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y,
                                     entry & 1024, entry & 2048);
                }
                continue;
            }
        }
#endif
        /* A row wholly above the picture: where its art comes from. */
        /* A move's background fills the screen and no more of its map (the
         * Aurora's rows past the picture are tile 0 in the wrong palette):
         * above the picture, its top rows mirrored upwards - the top row
         * repeated drew the Aurora's rays out into streaks. */
        bool mirrored = py + 8 <= 0 && bg == 3 && sBattle && MoveBgPlain();

        /* But a map that repeats (Cosmic) carries on as it is. */
        bool wraps = mirrored && CtrBattleBg_MoveBgWraps();

        if (wraps)
            mirrored = false;
        else if (mirrored)
            row = (int)(((scrollY >> 3) + (unsigned)((-oy - py) / 8 - 1)) & (rows - 1));
#ifdef POKEMON_HNS
        /* hns715: beside the text box (BattleGroundCompose), a move's
         * background's rows above the box mirrored downwards, as above the
         * picture. Its own rows under the box are never seen on the GBA and
         * may hold anything: Burn Up's fire (BG_FIRE) showed stray blue tiles
         * beside the box, in 2D and 3D (the user, hns714). hns716: in the
         * scene too, whose last lines (line 112 to BATTLE_SCENE_BOX_BOTTOM)
         * show above the 3DS's box: they drew row 14's stray tiles as a line
         * along the box's top edge (the user, hns715). */
        else if (bg == 3 && sBattle && MoveBgPlain() && !CtrBattleBg_MoveBgWraps()
                 && ((py + (int)(scrollY & 7)) >> 3) >= 14)
        {
            int k = (py + (int)(scrollY & 7)) >> 3;

            mirrored = true;
            row = (int)(((scrollY >> 3) + (unsigned)(27 - k)) & (rows - 1));
        }
#endif
        else if (py + 8 <= 0 && !BattleRowShown(map, size, chars, color256, row, firstColumn, count))
        {
            if (rows == 64 && BattleRowShown(map, size, chars, color256, row ^ 32, firstColumn, count))
                row ^= 32;
            else if (bg == 3)
                row = (int)((scrollY >> 3) & (rows - 1));
            else
                continue;
        }
#ifdef POKEMON_HNS
        bool carryKnown[2] = { false, false };
        unsigned carry[2] = { 0, 0 };
#endif
        for (int px = ((x0 + ox) & ~7) - ox; px < x1; px += 8)
        {
#ifdef POKEMON_HNS
            int from = px;
            bool flip = BattleSideMirror(bg, scrollX, &from);
#else
            int from = px;
            bool flip = false;
#endif
            unsigned column = page | (((unsigned)(from + (int)scrollX) >> 3) & mask);

            if (sCellColLo >= 0 && ((int)(column & 63) < sCellColLo || (int)(column & 63) > sCellColHi))
                continue;
            unsigned entry = MapEntry(map, size, column, (unsigned)row) ^ (mirrored ? 0x800u : 0u)
                           ^ (flip ? 0x400u : 0u);
#ifdef POKEMON_HNS
            if (flip)
            {
                unsigned side = px >= 240;

                if (!carryKnown[side])
                {
                    carryKnown[side] = true;
                    carry[side] = BattleSideCarry(map, size, chars, color256, page, mask, scrollX, (unsigned)row,
                                                  side != 0);
                }
                if (carry[side] != 0xFFFFFFFFu)
                    entry = carry[side] ^ (mirrored ? 0x800u : 0u);
            }
#endif
#ifdef POKEMON_HNS
            unsigned side = bg == 3 && py + 8 > 0 ? SideArt(column, row) : 0xFFFF;

            if (side != 0xFFFF)
            {
                unsigned tile = (side & 1023) + (side & SIDE_CAUGHT ? sSideCaughtBase : 0);
                int slot = GetTileSlot(PAINT_VRAM_BASE + (PAINT_TILES + tile) * 32, ArtBank(side & 0xFFFF), false);

                lastEntry = ~0u;
                if (slot >= 0)
                    TileWalkSlot(batch, slot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y,
                                 side & 1024, side & 2048);
                continue;
            }
#endif

            if (entry != lastEntry)
            {
                lastEntry = entry;
                lastSlot = EntrySlot(chars, entry, color256);
            }
            if (lastSlot >= 0)
                TileWalkSlot(batch, lastSlot, px + CTR_VIEW_X + sLayerShift, py + CTR_VIEW_Y,
                             entry & 1024, entry & 2048);
        }
    }
    TileWalkEnd(batch);
}

/* Lines [y0, y1) of a battle background, each showing the line `shift` below it. */
static void DrawBattleBgBand(unsigned bg, int y0, int y1, int shift)
{
    int x0 = sClipX0, x1 = sClipX1, clipY0 = sClipY0, clipY1 = sClipY1;

    if (!ClipCell(&x0, &x1, &y0, &y1)) return;
    C2D_Flush();
    Scissor(x0, y0, x1, y1);
    sClipY0 = y0;
    sClipY1 = y1;
    sBattleBgLineShift = shift;
    DrawBattleBg(bg);
    sBattleBgLineShift = 0;
    sClipY0 = clipY0;
    sClipY1 = clipY1;
    C2D_Flush();
    RestoreScissor();
}

/* A battle background, the terrain split between the two sides (BattleTerrainLine). */
static void DrawBattleBgSplit(unsigned bg)
{
    int y0 = sClipY0, y1 = sClipY1;

    /* Surf's wave: the lines its map reaches without wrapping, above the
     * picture and below it as inside it (BattleWaveLines). */
    if (BattleWaveLayer(bg))
    {
        int first = y0, end = y1;

        BattleWaveLines(bg, &first, &end);
        if (first < end) DrawBattleBgBand(bg, first, end, 0);
        return;
    }
    if (!BattleTerrainSplit(bg))
    {
        DrawBattleBg(bg);
        return;
    }
    /* In runs of lines drawn with the same shift: each half, and four lines
     * at a time between them and below the terrain's end. */
    for (int y = y0; y < y1;)
    {
        int shift = BattleTerrainLine(y) - y, end = y + 1;

        while (end < y1 && BattleTerrainLine(end) - end == shift) ++end;
        DrawBattleBgBand(bg, y, end, shift);
        y = end;
    }
}

/*
 * How a centred screen fills the top screen around its 240x160 picture.
 *
 * - layers: the backgrounds carried out to the edges, each margin tile
 *   repeating the tilemap's edge tile in its row, column or corner - moved
 *   inwards by inset (left, top, right, bottom, in tiles) past a border, so
 *   what repeats is the pattern inside it. The edge is the tilemap's, not the
 *   screen's: when the speech slides its background (the platform moving
 *   aside for the player), the margins keep showing the empty side of it
 *   rather than the platform that slid to the edge. across keeps a fill to
 *   the sides. Those screens' backgrounds are a
 *   plain field or a pattern of one tile, so it carries on as if the screen
 *   were wider: the clock's teal, the starter's meadow, the naming screen's
 *   stripes and title bar, the sky of the professor's speech.
 * - skyRows: the speech's sky, the first rows of its background, drawn from
 *   the top of the screen rather than the top of the picture, so it starts at
 *   the top-left corner and carries on to the right as the rest does.
 * - band: the text box of the professor's speech (BG0 from bandRow down)
 *   drawn moved by (bandX, bandY), to where the overworld shows its text box
 *   (menu.c, sStandardTextBox_WindowTemplates, and CTR_FIELD_UI_SHIFT). It
 *   shares its callback and its BG0 with the title menu, whose windows go
 *   down to the bottom of the screen; the speech is told apart by the
 *   character base its BG0 uses (main_menu.c, sBirchBgTemplate).
 */
typedef struct
{
    uint8_t layers;
    int8_t inset[4];
    /* Only beside the picture, nothing above or below it. */
    bool across;
    /* Instead of layers: the visible background drawn behind the others. */
    bool backmost;
    /* The layers' margins read on through the tilemap, as the GBA wraps it,
     * instead of repeating the picture's edge row and column. */
    bool wrap;
    /* The professor's speech only: beside the picture the columns go on
     * through the tilemap where the scrolled picture would, without coming
     * round again, and past the tilemap's edge repeat that edge. The platform
     * slid 60 pixels right for the player ends 4 pixels past the GBA's
     * screen; repeating the picture's own edge column cut that tip off. */
    bool extend;
    /* Instead: one tile of the layer, at tileColumn, tileRow, over all the
     * margins - a backdrop of stripes the picture's edges only cut. */
    bool tile;
    uint8_t tileColumn, tileRow;
    /* Or that tilemap entry itself, whatever the tilemap holds now. */
    bool entry;
    uint16_t tileEntry;
    uint8_t skyRows, bandRow, bandChars;
    int8_t bandX, bandY;
    /* Instead of any layer: the bottom screen's light green behind the
     * whole of it (DrawSectionBackdrop), the screen's own background colours
     * transparent (KeySectionColours). */
    bool section;
    /* Instead: a grid of lines every 3 tiles, from four tilemap entries -
     * plain, a line down, a line across, both - the lines in the rows and
     * columns gridRow and gridColumn modulo 3 (Heart & Soul's Pokédex). */
    bool grid;
    uint16_t gridEntries[4];
    uint8_t gridRow, gridColumn;
} CentredFill;

static const CentredFill sCentredFills[CTR_CENTRED_SCREENS] =
{
    [CTR_CENTRED_MAIN_MENU] = {.layers = 1u << 1, .across = true, .extend = true, .skyRows = 4, .bandRow = 14,
                               .bandChars = 3, .bandX = -4, .bandY = 32},
    /* Inside the yellow border; the title bar is its top row. */
    [CTR_CENTRED_NAMING] = {.layers = 1u << 3, .inset = {2, 0, 2, 1}},
    [CTR_CENTRED_CLOCK] = {.layers = 1u << 3},
    /* The meadow round the bag: one plain green tile at every edge of it. */
    [CTR_CENTRED_STARTER] = {.layers = 1u << 2},
    /* Whatever background is at the back of the PokéNav screen on show
     * (CentredLayers): the dots, the Hoenn sea, the ribbons' wood. */
    [CTR_CENTRED_POKENAV] = {.backmost = true},
    /* The PC's scrolling pattern, which the GBA wraps round its 32x32 map. */
    [CTR_CENTRED_STORAGE] = {.layers = 1u << 3, .wrap = true},
    [CTR_CENTRED_SUMMARY] = {0},
    [CTR_CENTRED_PUZZLE] = {0},
    [CTR_CENTRED_ZOOMED] = {0},
    /* The bag and the party menu on the bottom screen's light green. */
    [CTR_CENTRED_BAG] = {.section = true},
    [CTR_CENTRED_BAG_WHOLE] = {.section = true},
    /* The shop's BUY screen, on the same green as the bag it sells from. */
    [CTR_CENTRED_SHOP] = {.section = true},
    /* The Pokédex: a tile its screen on show names (CentredFillOf), or else
     * whatever is at the back of it. */
    [CTR_CENTRED_POKEDEX] = {.backmost = true},
    [CTR_CENTRED_POKEDEX_CAUGHT] = {.layers = 1u << 3, .tile = true, .tileColumn = 0, .tileRow = 2},
    [CTR_CENTRED_PARTY] = {.section = true},
    [CTR_CENTRED_PARTY_WHOLE] = {.section = true},
    /* The trade menu's two layers of stripes, which repeat across. */
    [CTR_CENTRED_TRADE_MENU] = {.layers = (1u << 2) | (1u << 3), .wrap = true},
    /* The trade itself on its black. */
    [CTR_CENTRED_TRADE] = {0},
    /* The radio: the brown round its set (BG2's corner tile) on all sides. */
    [CTR_CENTRED_RADIO] = {.layers = 1u << 2, .tile = true, .tileColumn = 0, .tileRow = 0},
};

int CtrPokenavList_Bg(void);
/* pokenav_radio.c: the radio's screen is up. */
bool CtrPokenavRadio_IsOpen(void);
/* pokedex.c: the tile of a layer the Pokédex's screen on show carries out to
 * the edges, as bg << 16 | column << 8 | row, or with 1 << 20 as
 * bg << 16 | the tilemap entry; -1 when it names none. */
int CtrPokedex_Backdrop(void);
/* pokedex.c: the grid the Pokédex's screen on show carries out to the edges,
 * as bg | line row << 4 | line column << 8 with its four entries (plain,
 * down, across, both), or -1 for none. */
int CtrPokedex_Grid(uint16_t entries[4]);
/* pokedex.c: a grid drawn past the picture - 1 above, 2 below - in the two
 * BGR555 colours (light, line), lines every 24 pixels; 0 for none. */
int CtrPokedex_EdgeGrid(uint16_t colours[2]);
/* pokedex.c: the Pokédex is loading a screen; the bottom screen holds. */
bool CtrPokedex_HoldFrame(void);

/* How a centred screen's margins are filled. The Pokédex's depend on which of
 * its screens is up: its stripes, the search's green, the area map's sea. */
static const CentredFill *CentredFillOf(unsigned screen)
{
    static CentredFill dex;
    int backdrop;

    if (screen == CTR_CENTRED_POKEDEX)
    {
        uint16_t entries[4];
        int grid = CtrPokedex_Grid(entries);

        if (grid >= 0)
        {
            dex = (CentredFill){.layers = (uint8_t)(1u << (grid & 3)), .grid = true,
                                .gridRow = (uint8_t)((grid >> 4) & 3), .gridColumn = (uint8_t)((grid >> 8) & 3)};
            memcpy(dex.gridEntries, entries, sizeof(entries));
            return &dex;
        }
    }
    if (screen != CTR_CENTRED_POKEDEX || (backdrop = CtrPokedex_Backdrop()) < 0) return &sCentredFills[screen];
    dex = (CentredFill){.layers = (uint8_t)(1u << ((backdrop >> 16) & 3)), .tile = true,
                        .tileColumn = (uint8_t)(backdrop >> 8), .tileRow = (uint8_t)backdrop,
                        .entry = (backdrop & (1 << 20)) != 0, .tileEntry = (uint16_t)backdrop};
    return &dex;
}

/* The backgrounds a centred screen carries out to its edges. */
static unsigned CentredLayers(const CentredFill *fill)
{
    unsigned display = Reg(0), best = 4, priority = 0;
    int list;

    if (!fill->backmost) return fill->layers;
    if ((display & 7) > 2) return 0;
    /* A PokéNav list scrolls behind the screen's frame: the frame is what
     * goes on past the picture, not the list's next entries. */
    list = CtrPokenavList_Bg();
    for (unsigned bg = 0; bg < 4; ++bg)
        if ((display & (0x100u << bg)) && (Reg(8 + bg * 2) & 3) >= priority && (int)bg != list
         && !((display & 7) == 1 && bg == 3) && !((display & 7) == 2 && bg < 2)
         /* Not the PokéNav's bar (BG0), on show alone while the rest is
          * faded: carried on, it would be the bar over and over. */
         && !(bg == 0 && sCentredScreen == CTR_CENTRED_POKENAV))
        {
            priority = Reg(8 + bg * 2) & 3;
            best = bg;
        }
    return best < 4 ? 1u << best : 0;
}

static void DrawCentredSpan(unsigned bg, int left, int right, int top, int bottom)
{
    if (left < sClipX0 - sSpanShiftX) left = sClipX0 - sSpanShiftX;
    if (right > sClipX1 - sSpanShiftX) right = sClipX1 - sSpanShiftX;
    if (top < sClipY0 - sSpanShiftY) top = sClipY0 - sSpanShiftY;
    if (bottom > sClipY1 - sSpanShiftY) bottom = sClipY1 - sSpanShiftY;
    if (left < right && top < bottom) DrawTextSpan(bg, left, right, top, bottom);
}

static int FloorDiv8(int value)
{
    return value >= 0 ? value / 8 : -((7 - value) / 8);
}

/* The margins of the picture's rows from, up to to (beside it: across). */
/* The professor's speech is on show (DrawCentredBg): fill->extend applies. */
static bool sCentredSpeech;

static void DrawCentredMargins(unsigned bg, const CentredFill *fill, int from, int to)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    bool color256 = (control & 128) != 0;
    unsigned scrollX = Reg(0x10 + bg * 4) & 511, scrollY = Reg(0x12 + bg * 4) & 511;
    unsigned mask = (size & 1) ? 63u : 31u, rows = (size & 2) ? 63u : 31u;
    int ox = (int)(scrollX & 7), oy = (int)(scrollY & 7);
    /* fill->extend: the scroll as a signed offset, so -60 slides the
     * picture right rather than wrapping it round. */
    int extendShift = FloorDiv8(scrollX >= 256 ? (int)scrollX - 512 : (int)scrollX);
    bool extend = fill->extend && sCentredSpeech && mask == 31u;
    bool batch;

    ViewBase();
    batch = TileWalkBegin();
    if (from < FloorDiv8(sClipY0 - sSpanShiftY + oy)) from = FloorDiv8(sClipY0 - sSpanShiftY + oy);
    for (int w = from; w < to && w * 8 - oy + sSpanShiftY < sClipY1; ++w)
    {
        bool beside = w >= 0 && w < 20;
        unsigned row = fill->tile ? fill->tileRow
                     : fill->wrap ? (unsigned)(w + (int)(scrollY >> 3)) & rows
                     : w < 0 ? (unsigned)fill->inset[1] : w >= 20 ? 19u - (unsigned)fill->inset[3]
                     : (unsigned)(w + (int)(scrollY >> 3));
        unsigned rowBase;

        if (!beside && fill->across) continue;
        rowBase = map + CtrVideo_TextMapOffset(0, row, size);
        for (int v = FloorDiv8(sClipX0 + ox); v * 8 - ox < sClipX1; ++v)
        {
            bool inside = v >= 0 && v < 30;
            unsigned column, entry, address;
            int slot;

            if (inside && beside) continue;
            column = fill->tile ? fill->tileColumn
                   : extend ? (v + extendShift < 0 ? 0u : v + extendShift > (int)mask ? mask : (unsigned)(v + extendShift))
                   : fill->wrap ? ((unsigned)v + (scrollX >> 3)) & mask
                   : v < 0 ? (unsigned)fill->inset[0] : v >= 30 ? 29u - (unsigned)fill->inset[2]
                   : ((unsigned)v + (scrollX >> 3)) & mask;
            if (fill->grid)
            {
                bool across = ((w % 3) + 3) % 3 == fill->gridRow, down = ((v % 3) + 3) % 3 == fill->gridColumn;

                entry = fill->gridEntries[(down ? 1 : 0) + (across ? 2 : 0)];
            }
            else
                entry = fill->entry ? fill->tileEntry : Read16(rowBase + (column & 31) * 2 + (column >> 5) * 2048);
            address = chars + (entry & 1023) * (color256 ? 64 : 32);
            if (address >= 0x10000) continue;
            slot = GetTileSlot(address, entry >> 12, color256);
            if (slot >= 0)
                TileWalkSlot(batch, slot, v * 8 - ox + CTR_VIEW_X + sLayerShift,
                             w * 8 - oy + sSpanShiftY + CTR_VIEW_Y, entry & 1024, entry & 2048);
        }
    }
    TileWalkEnd(batch);
}

/*
 * The backmost layer in a band of the PokéNav: the band's lines of the
 * picture, and over the rest of the band's part of the screen the picture's
 * bottom row, the one the GBA screen ends on below its help bar - the dots,
 * the sea, the wood. With texture it is cut from the layer's texture.
 */
static void DrawLayerRect(unsigned bg, int x0, int x1, int y0, int y1,
                          float sx, float sy, float dx, float dy, bool fade, int top, int bottom);

static void DrawNavBackmost(unsigned bg, bool texture)
{
    const NavBand *band = sNavBand;

    if (band->top < band->bottom)
    {
        if (texture) DrawLayerRect(bg, 0, 240, band->top, band->bottom, 0, (float)band->top, 1, 1, false, 0, 0);
        else DrawCentredSpan(bg, 0, 240, band->top, band->bottom);
    }
    for (int y = band->screenTop - band->shift; y < band->screenBottom - band->shift; y += 8)
    {
        if (y + 8 > band->top && y < band->bottom) continue;
        if (texture)
            DrawLayerRect(bg, 0, 240, y, y + 8, 0, 152, 1, 1, false, 0, 0);
        else
        {
            sSpanShiftY = y - 152;
            DrawCentredSpan(bg, 0, 240, 152, 160);
            sSpanShiftY = 0;
        }
    }
}

/* The PokéNav keeps its own band by band path (NavCompose, DrawBandBgTex). */
static bool CentredTexture(unsigned bg)
{
    return sCentredScreen != CTR_CENTRED_POKENAV && LayerDrawable(bg);
}

/*
 * Lines [top, bottom) of a centred screen's picture: from the layer's texture
 * when it has one (LayersPrepare), one quad where the tiles are 30 per line.
 * Walked tile by tile, the PC's four layers were ~3000 quads a frame and 30
 * fps on an Old 3DS; the bag's three, 1800 and a frame dropped every second.
 */
static void DrawCentredPicture(unsigned bg, int top, int bottom)
{
    if (!CentredTexture(bg) || sSpanShiftX || sSpanShiftY)
    {
        DrawCentredSpan(bg, 0, 240, top, bottom);
        return;
    }
    ViewBase();
    DrawLayerRect(bg, 0, 240, top, bottom, 0, (float)top, 1, 1, false, 0, 0);
}

/*
 * The margins of a layer that reads on through its tilemap (fill->wrap): the
 * texture repeats as the tilemap wraps, so they are the four bands around the
 * picture cut from it at their own place.
 */
static bool DrawWrapMarginsTex(unsigned bg, const CentredFill *fill)
{
    if (!fill->wrap || fill->across || !CentredTexture(bg)) return false;
    ViewBase();
    DrawLayerRect(bg, VIEW_LEFT, VIEW_RIGHT, VIEW_TOP, 0, VIEW_LEFT, VIEW_TOP, 1, 1, false, 0, 0);
    DrawLayerRect(bg, VIEW_LEFT, VIEW_RIGHT, 160, VIEW_BOTTOM, VIEW_LEFT, 160, 1, 1, false, 0, 0);
    DrawLayerRect(bg, VIEW_LEFT, 0, 0, 160, VIEW_LEFT, 0, 1, 1, false, 0, 0);
    DrawLayerRect(bg, 240, VIEW_RIGHT, 0, 160, 240, 0, 1, 1, false, 0, 0);
    return true;
}

/* True when the centred screen draws this layer itself. */
static bool DrawCentredBg(unsigned bg)
{
    const CentredFill *fill = CentredFillOf(sCentredScreen);

    bool speech = fill->bandRow && ((Reg(8) >> 2) & 3) == fill->bandChars;

    sCentredSpeech = speech;

    if (sNavBand && (CentredLayers(fill) & (1u << bg)))
    {
        DrawNavBackmost(bg, false);
        return true;
    }
    if (CentredLayers(fill) & (1u << bg))
    {
        int sky = speech ? fill->skyRows : 0;

        if (sky)
        {
            sSpanShiftY = (int)(Reg(0x12 + bg * 4) & 511) - CTR_VIEW_Y;
            DrawCentredSpan(bg, 0, 240, 0, sky * 8);
            DrawCentredMargins(bg, fill, 0, sky);
            sSpanShiftY = 0;
        }
        DrawCentredPicture(bg, sky * 8, 160);
        if (sky || !DrawWrapMarginsTex(bg, fill))
            DrawCentredMargins(bg, fill, sky ? sky : -64, 64);
        return true;
    }
    if (bg == 0 && speech)
    {
        DrawCentredSpan(0, 0, 240, 0, fill->bandRow * 8);
        sSpanShiftX = fill->bandX;
        sSpanShiftY = fill->bandY;
        DrawCentredSpan(0, 0, 240, fill->bandRow * 8, 160);
        sSpanShiftX = sSpanShiftY = 0;
        return true;
    }
    return false;
}

static void DrawTextBg(unsigned bg)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    /*
     * A background covers as many pixels as its tilemap spans: 256 for the
     * 32-column size the fixed screens use, 512 for the 64-column one the port
     * widened for the field camera. Inside that band the GBA wrap-around
     * applies exactly, so scrolling behaves as on hardware; past it there is
     * nothing to show on a 400px screen, and the line stays backdrop rather
     * than repeating the same image.
     */
    int right = (int)Min((size & 1) ? 512 : 256, CTR_GAME_WIDTH);
    int bottom = (int)Min((size & 2) ? 512 : 256, CTR_GAME_HEIGHT);
    int left = 0, top = 0;

    if (sStage)
    {
        DrawStageBg(bg);
        return;
    }
    if (sBattle)
    {
        if (bg == 0) DrawBattleText(bg);
        else DrawBattleBgSplit(bg);
        return;
    }
    if (TallPicture())
    {
        /*
         * The trade over both screens: the lines above the GBA's are the
         * map's own, as far up as it goes without coming round again (the
         * console the Pokemon left would be up there a second time) - and
         * past its first line that line again for BG1, which is the link
         * cable's.
         */
        int height = (size & 2) ? 512 : 256;
        int start = -(int)(Reg(0x12 + bg * 4) & (unsigned)(height - 1));

        left = sClipX0 < 0 ? 0 : sClipX0;
        right = sClipX1 > 240 ? 240 : sClipX1;
        top = sClipY0;
        bottom = sClipY1 > 160 ? 160 : sClipY1;
        if (bg != 1 && top < start) top = start;
        if (bg == 0 && top < 0) top = 0;
        if (top >= bottom || left >= right) return;
        C2D_Flush();
        Scissor(left, top, right, bottom);
        sSpanClampTop = bg == 1;
        DrawTextSpan(bg, left, right, top, bottom);
        sSpanClampTop = false;
        C2D_Flush();
        RestoreScissor();
        return;
    }
    if (sCentred)
    {
        if (DrawCentredBg(bg)) return;
        if (CentredTexture(bg))
        {
            DrawCentredPicture(bg, 0, 160);
            return;
        }
        if (right > 240) right = 240;
        if (bottom > 160) bottom = 160;
    }
    if (bg == 0 && sFieldBanner)
    {
        right = sFieldBannerX1;
        if (left < sFieldBannerX0) left = sFieldBannerX0;
    }
    if (right > sClipX1) right = sClipX1;
    if (bottom > sClipY1) bottom = sClipY1;
    if (left < sClipX0) left = sClipX0;
    if (top < sClipY0) top = sClipY0;
    if (right < left) right = left;
    if (bottom < top) bottom = top;
    /* Surf's wave in the GBA's own battle picture (BATTLE VIEW: GBA), which
     * is composed here, from line 0 down: on the lines the GBA blends it in
     * on, as in the HD scene (DrawBattleBgSplit). The walk below draws whole
     * tiles. */
    if (BattleWaveLayer(bg))
    {
        BattleWaveLines(bg, &top, &bottom);
        if (top >= bottom || left >= right) return;
        C2D_Flush();
        Scissor(left, top, right, bottom);
        DrawTextSpan(bg, left, right, top, bottom);
        C2D_Flush();
        RestoreScissor();
        return;
    }
    DrawTextSpan(bg, left, right, top, bottom);
}

/*
 * Layer textures. A text background is composed once, unscrolled, into a
 * texture of its own that repeats exactly like its tilemap wraps, and kept
 * there, only the cells whose tile, entry or palette changed drawn again
 * (LayerRenderCells). Drawing it is then a handful of quads cut from that texture
 * instead of one quad per 8x8 tile:
 *
 * - a background that scrolls per line (the waves of the intro and the title)
 *   is one quad per run of lines sharing a scroll;
 * - a stage background (the intro, the title) is its picture plus the bands
 *   that fill the screen around it, about 35 quads for a whole 400x240 layer.
 *
 * On an Old 3DS a tile quad costs ~4.6 us of CPU, and the intro's leaves are
 * four 400x240 layers: 4500 quads and 22 ms a frame walked tile by tile. The
 * leaves never change while they are on screen, so the tilemap walk now
 * happens once for the scene.
 *
 * 16-bit colour is enough: the GBA has 15 bits and a transparent one.
 */
#define LAYER_IDLE_FRAMES 180
#define LAYER_RETRY_FRAMES 300u
typedef struct
{
    C3D_Tex tex;
    C3D_RenderTarget *target;
    uint32_t usedFrame;
    /* The token and tile cache generation of the last walk of its cells. */
    uint32_t walked, walkedGeneration;
    bool valid;
} LayerTexture;
static LayerTexture sLayers[4];
/* Whether each background is drawn from its texture this frame. */
static bool sLayerReady[4];
static uint32_t sLayerFail[4];
static bool sLayerFailLogged;
/*
 * A stage whose layer textures found no VRAM because the depth planes hold it.
 * Its layers drawn tile by tile cost 30 ms a frame on an Old 3DS, so the
 * planes give way to them: first the nearest (sPlaneShrinkAsked), which is
 * what the intro needs, and only with two left all of them, the stage then
 * composed per eye - twice the work, 30 fps - until it is over.
 */
static bool sStageWithoutPlanes;
static bool sPlaneShrinkAsked;
/* The overworld's ask for VRAM (CtrVideo_RequestPlaneRelease), for the frame
 * being prepared: the battle's surfaces, the voxel world's stereo surface,
 * the layer textures and the OBJ window of a screen that is gone give theirs
 * back too (LayersPrepare, ScenePrepare, SlotsPrepare, StereoSurfaceManage,
 * ObjWindowPrepare). Held after a battle in 3D, or back from the Fly map or
 * a menu, they kept the field's atlas out, and the field was drawn in 2D
 * until they went idle (LAYER_IDLE_FRAMES, three seconds). */
static bool sVramAsked;
static bool sBandsReady;
void CtrVideo_RequestPlaneRelease(void);
static bool ReleaseIdleSurfaces(void);

static unsigned LineValue(unsigned reg, int y, unsigned base)
{
    if (!(sLineMask & (1u << reg))) return base;
    /* A stage's picture has 160 lines; the lines above and below it carry
     * the wave on with the same period rather than stopping it flat. */
    if (sStage) y = ((y % 160) + 160) % 160;
    /* Around the battle scene, the lines next to it: the intro's two halves
     * slide in from the edges of the screen. */
    if (sBattle) y = y < 0 ? 0 : y > 159 ? 159 : y;
    if (y >= 0 && (unsigned)y < sLineCount)
        return sLineScroll[reg][y] & 511;
    return base;
}

/* The shown text backgrounds of the current display mode. */
static unsigned TextBackgrounds(void)
{
    unsigned display = Reg(0), mode = display & 7, found = 0;

    if (mode > 1) return 0;
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        if (!(display & (0x100u << bg))) continue;
        if (mode == 1 && bg >= 2) continue;
        found |= 1u << bg;
    }
    return found;
}

/* Which text backgrounds this frame scrolls per line. */
static unsigned LineBackgrounds(void)
{
    unsigned found = 0, text = TextBackgrounds();

    if (sCentredScreen == CTR_CENTRED_POKEDEX_CAUGHT) return 0;
    for (unsigned bg = 0; bg < 4; ++bg)
        if ((text & (1u << bg)) && (sLineMask & (3u << (bg * 2)))) found |= 1u << bg;
    return found;
}

static void LayerRelease(unsigned bg)
{
    LayerTexture *layer = &sLayers[bg];

    if (layer->target) { ClearWhenMadeForget(layer->target); C3D_RenderTargetDelete(layer->target); }
    if (layer->tex.data) C3D_TexDelete(&layer->tex);
    memset(layer, 0, sizeof(*layer));
}

static void LayersRelease(void)
{
    for (unsigned bg = 0; bg < 4; ++bg) LayerRelease(bg);
}

/* The backgrounds the last LayersPrepare drew from a texture. */
static unsigned sLayersWanted;

/* The layer textures of a screen that is not up any more (the bag's, the
 * Fly map's), before they go idle: outside the frame, as LayerRelease. */
static bool ReleaseIdleLayers(void)
{
    bool any = false;

    for (unsigned bg = 0; bg < 4; ++bg)
        if (!(sLayersWanted & (1u << bg)) && sLayers[bg].tex.data)
        {
            LayerRelease(bg);
            any = true;
        }
    return any;
}

/*
 * Outside the frame, where creating or deleting a target cannot stall one in
 * flight: a texture for every background drawn from one this frame, as large
 * as its tilemap. One that cannot be placed falls back to the tile walk and
 * is retried after a while, logged once.
 */
static bool LineWindows(void);

/* A texture and render target for background bg at its tilemap's size. */
static bool LayerCreate(unsigned bg, unsigned width, unsigned height)
{
    LayerTexture *layer = &sLayers[bg];

    if (C3D_TexInitVRAM(&layer->tex, width, height, GPU_RGBA5551)
        && (layer->target = C3D_RenderTargetCreateFromTex(&layer->tex, GPU_TEXFACE_2D, 0, -1)))
    {
        /* Not cleared when made (ClearWhenMade): a new layer is not valid,
         * and its first draw covers every cell, the empty ones too. */
        return true;
    }
    LayerRelease(bg);
    return false;
}

static void LayersPrepare(void)
{
    /* A centred screen too (DrawCentredPicture), the PokéNav only when its
     * line windows need them. */
    bool centred = sCentred && sCentredScreen != CTR_CENTRED_POKENAV;
    unsigned want = LineBackgrounds()
                  | (sStage || sFieldLayers || centred || LineWindows() ? TextBackgrounds() : 0);

    sLayersWanted = want;

    /* The wanted ones of the wrong size go first, so what they held is
     * free for any of this frame's new ones. */
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        unsigned size = Reg(8 + bg * 2) >> 14;

        if ((want & (1u << bg)) && sLayers[bg].tex.data
            && (sLayers[bg].tex.width != ((size & 1) ? 512 : 256)
                || sLayers[bg].tex.height != ((size & 2) ? 512 : 256)))
            LayerRelease(bg);
    }
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        LayerTexture *layer = &sLayers[bg];
        unsigned size = Reg(8 + bg * 2) >> 14;
        unsigned width = (size & 1) ? 512 : 256, height = (size & 2) ? 512 : 256;

        sLayerReady[bg] = false;
        if (!(want & (1u << bg)))
        {
            if (layer->tex.data && (sVramAsked || sStats.frames - layer->usedFrame > LAYER_IDLE_FRAMES))
                LayerRelease(bg);
            continue;
        }
        if (!layer->tex.data)
        {
            if (sLayerFail[bg] && (int32_t)(sStats.frames - sLayerFail[bg]) < (int32_t)LAYER_RETRY_FRAMES) continue;
            if (!LayerCreate(bg, width, height))
            {
                /*
                 * VRAM is taken and given back by every screen (the bottom
                 * surface, the voxel atlases, the other layers), so a block
                 * this size may be missing with enough free in pieces. The
                 * layers kept for a screen that is not up, and the voxel
                 * world's idle memory, go before this one gives up.
                 */
                unsigned freed = 0;

                for (unsigned other = 0; other < 4; ++other)
                    if (!(want & (1u << other)) && sLayers[other].tex.data)
                    {
                        LayerRelease(other);
                        ++freed;
                    }
#if CTR_VOXEL_ENABLED
                if (!sStage) freed += CtrVoxel_ReleaseIdleVram() > 0;
#endif
                /* Outside a stage, the 3D planes of a screen that is gone
                 * and an idle bottom surface too: back from a hidden menu
                 * they held VRAM for 180 frames, and the field walked its
                 * layers tile by tile (5 ms a frame) meanwhile. */
                if ((!freed || !LayerCreate(bg, width, height))
                    && !(!sStage && ReleaseIdleSurfaces() && LayerCreate(bg, width, height)))
                {
                    if (sStage && sBandsReady)
                    {
                        /* Tile by tile for this one frame; a plane goes, or with
                         * only two left, all of them (sPlaneShrinkAsked). */
                        if (sBandCount > 2)
                            sPlaneShrinkAsked = true;
                        else
                        {
                            sStageWithoutPlanes = true;
                            CtrVideo_RequestPlaneRelease();
                        }
                        continue;
                    }
                    if (!sLayerFailLogged)
                        CtrLog_Write(CTR_LOG_ERROR, "VIDEO: no VRAM for a %ux%u layer texture (free=%lu); "
                                     "tile walk", width, height, (unsigned long)vramSpaceFree());
                    sLayerFailLogged = true;
                    /* Only this layer waits; the others still try. */
                    sLayerFail[bg] = sStats.frames | 1;
                    continue;
                }
            }
            sLayerFail[bg] = 0;
            C3D_TexSetFilter(&layer->tex, GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetWrap(&layer->tex, GPU_REPEAT, GPU_REPEAT);
        }
        layer->usedFrame = sStats.frames;
        sLayerReady[bg] = true;
    }
}

/*
 * Every layer texture - the field's, the stages', the line windows' - is kept
 * cell by cell.
 *
 * Walked tile by tile, the 2D field is three 400x240 layers, about 4700 quads
 * a frame: 20 ms of CPU on an Old 3DS, so it never made 60 fps. Composed into
 * textures it is a quad per layer, but the whole-layer hash would recompose
 * all three every time a tile animates (water, flowers), since they share
 * their tiles. So each cell keeps what was drawn in it - the upload serial of
 * its tile (which covers the tile's bytes and palette) and its flips - and
 * only the cells whose tile, tilemap entry or palette changed are cleared and
 * drawn again: a row or a column as the camera moves, the animated tiles when
 * they animate. A frame where most cells changed (a new map, a palette fade)
 * is recomposed whole.
 *
 * The stages had a hash of the whole layer instead, and the title screen
 * cycles the colour of Rayquaza's markings every fourth frame: the whole
 * 1024-tile layer was drawn again each time, a dropped frame on an Old 3DS
 * for a dozen tiles that changed.
 */
#define LAYER_CELLS 4096
static uint32_t sCellSig[4][LAYER_CELLS];
/* How many of those cells draw something: none, and the layer's quad covers
 * the screen with transparent texels (the field's text layer, most of the
 * time), so it is not drawn at all. */
static unsigned sCellsShown[4];
static unsigned sCellControl[4];

static bool LayerDrawable(unsigned bg);

/*
 * Layer cells without Citro2D's per-quad work.
 *
 * Drawn through C2D_DrawImageAt a cell cost ~4.6 us of CPU on an Old 3DS: a
 * scene that opens on four 256x512 layers drew 8192 of them, 37 ms, and every
 * new screen paid it for each of its layers. A cell is always one whole atlas
 * tile (or nothing) over one 8x8 square of the texture, so it needs no tint,
 * no blending and no transform: four vertices of two shorts and two floats,
 * written straight into a buffer, and one indexed draw per layer. The tile
 * replaces what the square held, transparent texels included, so a changed
 * cell needs no clearing first; an empty one is drawn in the constant 0.
 *
 * It runs on Citro2D's own program, set up for the layer by an empty Citro2D
 * draw, and only borrows the vertex layout, the buffer and the first texture
 * stage, which it puts back: rebinding Citro2D (C2D_Prepare) mid-frame left
 * its tinted draws unfaded for the rest of the frame.
 *
 * The buffers are refilled from the start each frame: the GPU has finished
 * the last frame's draws once C3D_FrameBegin returns, and C3D_FrameEnd flushes
 * the linear heap before the GPU reads any of it. A frame that would need more
 * than FAST_QUADS cells keeps the Citro2D path.
 */
#define FAST_QUADS 8192

static void FastInit(void)
{
    sFastVertices = linearAlloc(FAST_QUADS * 4 * sizeof(FastVertex));
    sFastIndices = linearAlloc(FAST_QUADS * 6 * sizeof(uint16_t));
    if (sFastVertices == NULL || sFastIndices == NULL)
    {
        linearFree(sFastVertices);
        linearFree(sFastIndices);
        sFastVertices = NULL;
        sFastIndices = NULL;
        CtrLog_Write(CTR_LOG_ERROR, "VIDEO: no linear memory for layer cells; through Citro2D");
        return;
    }
    for (unsigned q = 0; q < FAST_QUADS; ++q)
    {
        uint16_t *index = sFastIndices + q * 6, base = (uint16_t)(q * 4);

        index[0] = base;
        index[1] = base + 1;
        index[2] = base + 2;
        index[3] = base + 2;
        index[4] = base + 1;
        index[5] = base + 3;
    }
    sFastReady = true;
}

/* One cell's square: corners top-left, top-right, bottom-left, bottom-right,
 * with texcoords as Citro2D gives an atlas slot (DrawSlotTinted). */
static void FastQuad(FastVertex *v, int x, int y, int slot, bool flipX, bool flipY)
{
    unsigned tileX = ((unsigned)slot % (ATLAS_SIZE / 8)) * 8, tileY = ((unsigned)slot / (ATLAS_SIZE / 8)) * 8;
    /* hns944 (Cornsmut's photos, a handheld's Azahar above 1x): sampled a hair
     * inside the tile (TILE_INSET). A pixel centre exactly on a mirrored
     * cell's left edge reads the tile's far edge, which is the next slot's
     * first column: thin dark lines beside the picture in a building's
     * battle, on the mirrored columns only. */
    const float in = TILE_INSET / ATLAS_SIZE;
    float s0 = tileX / (float)ATLAS_SIZE + in, s1 = (tileX + 8) / (float)ATLAS_SIZE - in;
    float t0 = 1.0f - tileY / (float)ATLAS_SIZE - in, t1 = 1.0f - (tileY + 8) / (float)ATLAS_SIZE + in;

    if (flipX) { float swap = s0; s0 = s1; s1 = swap; }
    if (flipY) { float swap = t0; t0 = t1; t1 = swap; }
    v[0] = (FastVertex){(int16_t)x, (int16_t)y, s0, t0};
    v[1] = (FastVertex){(int16_t)(x + 8), (int16_t)y, s1, t0};
    v[2] = (FastVertex){(int16_t)x, (int16_t)(y + 8), s0, t1};
    v[3] = (FastVertex){(int16_t)(x + 8), (int16_t)(y + 8), s1, t1};
}

static void FastDraw(unsigned first, unsigned count)
{
    if (count)
        C3D_DrawElements(GPU_TRIANGLES, (int)count * 6, C3D_UNSIGNED_SHORT, sFastIndices + first * 6);
}

static bool FastCells(unsigned bg, const uint16_t *cells, unsigned count, const int16_t *cellSlot,
                      const uint16_t *cellEntry, unsigned columns)
{
    LayerTexture *layer = &sLayers[bg];
    unsigned tiles = 0, first = sFastUsed;
    C3D_AttrInfo savedAttr, *attr;
    C3D_BufInfo savedBuf, *buf;
    C3D_TexEnv savedEnv, *env;
    Tex3DS_SubTexture none = {0, 0, 0.0f, 1.0f, 0.0f, 1.0f};

    if (!sFastReady || count > FAST_QUADS - sFastUsed)
        return false;
    /* Tiles first, then the empty cells after them. */
    for (unsigned i = 0; i < count; ++i)
        if (cellSlot[cells[i]] >= 0) ++tiles;
    for (unsigned i = 0, t = 0, e = tiles; i < count; ++i)
    {
        unsigned cell = cells[i], entry = cellEntry[cell];
        /* columns is 32 or 64: no library division per cell (no divider on the ARM11) */
        int x = (int)(cell & (columns - 1)) * 8, y = (int)(cell >> __builtin_ctz(columns)) * 8;

        if (cellSlot[cell] >= 0)
            FastQuad(sFastVertices + (first + t++) * 4, x, y, cellSlot[cell], entry & 1024, entry & 2048);
        else
            FastQuad(sFastVertices + (first + e++) * 4, x, y, 0, false, false);
    }
    sFastUsed += count;

    /* Citro2D sets up the target, its projection and the atlas, with a quad
     * of no size, and sends it: its state is then the GPU's. */
    sInLayerTexture = true;
    BlendForget();
    SceneOn(layer->target);
    C2D_ViewReset();
    Blend(bg, false, false);
    C2D_DrawImageAt((C2D_Image){&sAtlas, &none}, 0, 0, 0, &sTint, 1, 1);
    C2D_Flush();

    attr = C3D_GetAttrInfo();
    savedAttr = *attr;
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_SHORT, 2);
    AttrInfo_AddLoader(attr, 1, GPU_FLOAT, 2);
    AttrInfo_AddFixed(attr, 2);
    AttrInfo_AddFixed(attr, 3);
    C3D_FixedAttribSet(2, 0.0f, 0.0f, 0.0f, 0.0f);
    C3D_FixedAttribSet(3, 255.0f, 255.0f, 255.0f, 255.0f);
    buf = C3D_GetBufInfo();
    savedBuf = *buf;
    BufInfo_Init(buf);
    BufInfo_Add(buf, sFastVertices, sizeof(FastVertex), 2, 0x10);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);

    env = C3D_GetTexEnv(0);
    savedEnv = *env;
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_Both, GPU_TEXTURE0, 0, 0);
    C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
    FastDraw(first, tiles);
    if (count > tiles)
    {
        env = C3D_GetTexEnv(0);
        C3D_TexEnvInit(env);
        C3D_TexEnvSrc(env, C3D_Both, GPU_CONSTANT, 0, 0);
        C3D_TexEnvFunc(env, C3D_Both, GPU_REPLACE);
        C3D_TexEnvColor(env, 0);
        FastDraw(first + tiles, count - tiles);
    }

    /* Citro2D's layout, buffer and stage back, as it left them. */
    *C3D_GetTexEnv(0) = savedEnv;
    C3D_SetAttrInfo(&savedAttr);
    C3D_SetBufInfo(&savedBuf);
    sInLayerTexture = false;
    BlendForget();
    sStats.cells += count;
    return true;
}

static bool LayerRenderCells(unsigned bg)
{
    static uint16_t dirty[LAYER_CELLS];
    static int16_t cellSlot[LAYER_CELLS];
    static uint16_t cellEntry[LAYER_CELLS];
    static uint32_t memoStamp[1024], stamp;
    static uint16_t memoEntry[1024];
    static int16_t memoSlot[1024];
    LayerTexture *layer = &sLayers[bg];
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned chars = ((control >> 2) & 3) * 0x4000;
    bool color256 = (control & 128) != 0;
    unsigned columns = (size & 1) ? 64 : 32, rows = (size & 2) ? 64 : 32;
    unsigned cells = rows * columns;
    bool full = !layer->valid || sCellControl[bg] != control;
    unsigned count = 0;
    /* Neighbour banks only in the field, on its 64x32 map layers. */
    bool gate = sFieldUi && sNbCellsAny && bg >= 1 && columns == 64 && rows == 32;

    if (gate != sNbGate[bg])
    {
        sNbGate[bg] = gate;
        full = true;
    }
    bool sameTiles = !full && layer->walkedGeneration == sCacheGeneration && sBgPaletteStamp <= layer->walked
        && !VramChangedAfter(chars, Min(1024u * (color256 ? 64 : 32), 0x10000 - chars), layer->walked);
    uint32_t walked = layer->walked;

    /* Nothing it is made of changed since its cells were last walked: the
     * texture is what a walk would draw. */
    if (sameTiles && !VramChangedAfter(map, rows * columns * 2, walked) && !(gate && sNbRowDirty[bg]))
        return false;
    /* Recorded at this token: its VRAM is compared now (see SyncBlock). */
    VramSyncRange(chars, Min(1024u * (color256 ? 64 : 32), 0x10000 - chars));
    VramSyncRange(map, rows * columns * 2);
    layer->walked = sStats.frames + 1;
    layer->walkedGeneration = sCacheGeneration;
    ++stamp;
    for (unsigned row = 0; row < rows; ++row)
    {
        unsigned rowBase = map + CtrVideo_TextMapOffset(0, row, size);

        /*
         * Same tiles, same palettes, same slots: a cell can only have changed
         * if its tilemap entry did. The camera redraws a row or a column of
         * the map at a time, so most rows lie in VRAM that did not change
         * and are not walked at all (both screenblocks of a 64-wide row).
         */
        bool rowDirty = row < 32 && ((sNbRowDirty[bg] >> row) & 1);

        if (row < 32) sNbRowDirty[bg] &= ~(1u << row);
        if (sameTiles && !VramChangedAfter(rowBase, 64, walked)
            && (columns < 64 || !VramChangedAfter(rowBase + 2048, 64, walked))
            && !(gate && rowDirty))
            continue;

        for (unsigned column = 0; column < columns; ++column)
        {
            unsigned cell = row * columns + column;
            unsigned entry = Read16(rowBase + (column & 31) * 2 + (column >> 5) * 2048);
            unsigned index = entry & 1023;
            unsigned nb = gate ? NeighbourCell(bg, column, row) : 0;
            int slot;
            uint32_t sig;

            if (nb)
            {
                unsigned pal = entry >> 12;

                slot = pal < CTR_NB_PALETTES
                     ? GetTileSlot(NB_VRAM_BASE + (nb - 1) * NB_BANK_BYTES + index * 32,
                                   PAL_NB + (nb - 1) * CTR_NB_PALETTES + pal, false)
                     : -1;
            }
            else if (memoStamp[index] == stamp && memoEntry[index] == entry)
                slot = memoSlot[index];
            else
            {
                unsigned address = chars + index * (color256 ? 64 : 32);

                slot = address < 0x10000 ? GetTileSlot(address, entry >> 12, color256) : -1;
                memoStamp[index] = stamp;
                memoEntry[index] = (uint16_t)entry;
                memoSlot[index] = (int16_t)slot;
            }
            cellSlot[cell] = (int16_t)slot;
            cellEntry[cell] = (uint16_t)entry;
            /* Nothing drawn is 0; anything drawn has the top bit set. */
            sig = slot < 0 ? 0 : (((sTiles[slot].serial << 2) | ((entry >> 10) & 3)) | 1u << 31);
            if (!full && sCellSig[bg][cell] == sig) continue;
            if ((sCellSig[bg][cell] != 0) != (sig != 0))
                sCellsShown[bg] += sig != 0 ? 1u : ~0u;
            sCellSig[bg][cell] = sig;
            dirty[count++] = (uint16_t)cell;
        }
    }
    if (count == 0) return false;
    layer->valid = true;
    sCellControl[bg] = control;

    {
        /* Mostly changed: the whole layer, which needs no clearing either.
         * Not after a walk that skipped rows: their cells were not read. */
        bool whole = full || (!sameTiles && count > cells / 2);

        if (whole)
        {
            count = 0;
            for (unsigned cell = 0; cell < cells; ++cell)
                dirty[count++] = (uint16_t)cell;
        }
        if (FastCells(bg, dirty, count, cellSlot, cellEntry, columns))
            return true;
        full = whole;
    }
    BlendForget();
    sInLayerTexture = true;
    if (full)
    {
        C2D_TargetClear(layer->target, 0);
        SceneOn(layer->target);
        C2D_ViewReset();
        count = 0;
        for (unsigned cell = 0; cell < cells; ++cell)
            dirty[count++] = (uint16_t)cell;
    }
    else
    {
        /* Clear the changed cells to transparent first: a tile's transparent
         * pixels must not keep what was drawn there before. */
        SceneOn(layer->target);
        C2D_ViewReset();
        C2D_Flush();
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        for (unsigned i = 0; i < count; ++i)
            C2D_DrawRectSolid((dirty[i] & (columns - 1)) * 8, (dirty[i] >> __builtin_ctz(columns)) * 8, 0, 8, 8, 0);
        C2D_Flush();
        BlendForget();
    }
    Blend(bg, false, false);
    for (unsigned i = 0; i < count; ++i)
    {
        unsigned cell = dirty[i];

        if (cellSlot[cell] >= 0)
            DrawSlot(cellSlot[cell], (cell & (columns - 1)) * 8, (cell >> __builtin_ctz(columns)) * 8,
                     cellEntry[cell] & 1024, cellEntry[cell] & 2048);
    }
    C2D_Flush();
    /* DrawSlot drops quads past the geometry budget, and their cells already
     * hold their new signatures: draw the whole layer again next frame, or
     * they stay holes until their tiles change. */
    if (sStats.tiles >= MAX_DRAWS - 32)
        layer->valid = false;
    sInLayerTexture = false;
    BlendForget();
    return true;
}

/* A field background from its texture: one quad, wrapping as its tilemap
 * does, over the band the tilemap spans (DrawTextBg's limits). */
static bool DrawFieldBgTex(unsigned bg)
{
    LayerTexture *layer = &sLayers[bg];
    float width, height, sx, sy;
    int x0 = sClipX0 > 0 ? sClipX0 : 0, y0 = sClipY0 > 0 ? sClipY0 : 0, x1, y1;

    /* The field move's banner is stored into VRAM directly, under the layer
     * texture's cell walk (which showed none of it: port.log, cells 0): it
     * is drawn from VRAM itself, across the screen (DrawTextBg). */
    if (bg == 0 && sFieldBanner) return false;

    if (!sFieldLayers || !LayerDrawable(bg)) return false;
    if (sCellsShown[bg] == 0) return true;
    width = layer->tex.width;
    height = layer->tex.height;
    x1 = sClipX1 < (int)width ? sClipX1 : (int)width;
    /* The texture repeats as the tilemap wraps. */
    if (bg == 0 && sFieldBanner) x1 = sClipX1;
    y1 = sClipY1 < (int)height ? sClipY1 : (int)height;
    if (x0 >= x1 || y0 >= y1) return true;
    sx = Reg(0x10 + bg * 4) & 511;
    sy = Reg(0x12 + bg * 4) & 511;
    ViewBase();
    {
        const Tex3DS_SubTexture run = {(u16)(x1 - x0), (u16)(y1 - y0),
            (sx + x0) / width, 1.0f - (sy + y0) / height,
            (sx + x1) / width, 1.0f - (sy + y1) / height};

        ++sStats.tiles;
        C2D_DrawImageAt((C2D_Image){&layer->tex, &run}, x0 + CTR_VIEW_X + sLayerShift,
                        y0 + CTR_VIEW_Y, 0, &sTint, 1, 1);
    }
    return true;
}

/* Inside the frame, before the logical surface: the maps that changed. */
static void LayersRender(void)
{
    bool any = false;

    for (unsigned bg = 0; bg < 4; ++bg)
    {
        /* Its tiles are the layer's (sLayerBanks). */
        sDrawBg = bg;
        if (sLayerReady[bg] && LayerRenderCells(bg)) any = true;
    }
    sDrawBg = 4;
    /* Rendering to a texture and then sampling it needs a command split. */
    if (any) C3D_FrameSplit(0);
}

static bool LayerDrawable(unsigned bg)
{
    return sLayerReady[bg] && sLayers[bg].valid;
}

static bool DrawBandBgTex(unsigned bg);
static bool DrawTransitionBgTex(unsigned bg);

/*
 * One rectangle [x0, x1) x [y0, y1) of the screen, in GBA coordinates, cut
 * from a layer texture: the screen point (x0, y0) shows the picture point
 * (sx, sy), and each screen pixel steps (dx, dy) through the picture - 1 to
 * copy, -1 to mirror, a fraction to stretch. Clipped to the current clip
 * rectangle by moving its texture coordinates, so it needs no scissor. With
 * fade, its corners are tinted by EdgeFade.
 */
static void DrawLayerRect(unsigned bg, int x0, int x1, int y0, int y1,
                          float sx, float sy, float dx, float dy, bool fade, int top, int bottom)
{
    LayerTexture *layer = &sLayers[bg];
    int cx0 = x0 > sClipX0 ? x0 : sClipX0, cx1 = x1 < sClipX1 ? x1 : sClipX1;
    int cy0 = y0 > sClipY0 ? y0 : sClipY0, cy1 = y1 < sClipY1 ? y1 : sClipY1;
    float width = layer->tex.width, height = layer->tex.height;
    float ox = Reg(0x10 + bg * 4) & 511, oy = Reg(0x12 + bg * 4) & 511;
    float s0, s1, t0, t1;
    C2D_ImageTint tint = sTint;

    if (cx0 >= cx1 || cy0 >= cy1) return;
    s0 = sx + (cx0 - x0) * dx + ox;
    s1 = sx + (cx1 - x0) * dx + ox;
    t0 = sy + (cy0 - y0) * dy + oy;
    t1 = sy + (cy1 - y0) * dy + oy;
    if (fade)
    {
        bool white;
        float bright = LayerBrightness(bg, &white);

        FadeCorner(&tint, C2D_TopLeft, EdgeFade(cx0, cy0, top, bottom), bright, white);
        FadeCorner(&tint, C2D_TopRight, EdgeFade(cx1, cy0, top, bottom), bright, white);
        FadeCorner(&tint, C2D_BotLeft, EdgeFade(cx0, cy1, top, bottom), bright, white);
        FadeCorner(&tint, C2D_BotRight, EdgeFade(cx1, cy1, top, bottom), bright, white);
    }
    {
        /*
         * A subtexture whose top is below its bottom means "rotated" to
         * Tex3DS, so a mirror is drawn as the plain cut flipped by a negative
         * scale, the same way flipped tiles are. (Only unfaded cuts mirror.)
         */
        bool flipY = t1 < t0;
        float ta = flipY ? t1 : t0, tb = flipY ? t0 : t1;
        const Tex3DS_SubTexture cut = {(u16)(cx1 - cx0), (u16)(cy1 - cy0),
            s0 / width, 1.0f - ta / height, s1 / width, 1.0f - tb / height};

        ++sStats.tiles;
        C2D_DrawImageAt((C2D_Image){&layer->tex, &cut}, cx0 + CTR_VIEW_X + sLayerShift,
                        cy0 + CTR_VIEW_Y, 0, &tint, 1, flipY ? -1 : 1);
    }
}

/* One corner cell: the corner block stretched to it, faded, skipped if black. */
static void DrawCornerCell(unsigned bg, int x0, int x1, int y0, int y1, float sx, float sy,
                           int top, int bottom)
{
    if (y0 < VIEW_TOP) y0 = VIEW_TOP;
    if (y1 > VIEW_BOTTOM) y1 = VIEW_BOTTOM;
    if (y0 < top && y1 > top) y1 = top;
    if (y0 < bottom && y1 > bottom) y0 = bottom;
    if (x0 >= x1 || y0 >= y1) return;
    if (sUnderlaid && EdgeFade(x0, y0, top, bottom) >= 1.0f && EdgeFade(x1, y0, top, bottom) >= 1.0f
        && EdgeFade(x0, y1, top, bottom) >= 1.0f && EdgeFade(x1, y1, top, bottom) >= 1.0f)
        return;
    DrawLayerRect(bg, x0, x1, y0, y1, sx, sy, 8.0f / (x1 - x0), 8.0f / (y1 - y0), true, top, bottom);
}

/*
 * One 8-line band above or below a still picture, from its texture: the
 * picture's row src repeated, or, when that row is plain (EdgeRowPlain), a
 * column of its plain tile wherever the row holds something else.
 */
static void DrawEdgeBand(unsigned bg, int y0, int y1, int src, int top, int bottom)
{
    unsigned plain = EdgeRowPlain(bg, src);
    unsigned control = Reg(8 + bg * 2), size = control >> 14;
    unsigned map = ((control >> 8) & 31) * 0x800;
    unsigned scrollX = Reg(0x10 + bg * 4) & 511, scrollY = Reg(0x12 + bg * 4) & 511;
    unsigned rowBase = map + CtrVideo_TextMapOffset(0, (unsigned)(src + (int)scrollY) >> 3, size);
    int plainColumn = -1, run = 0;

    bool isPlain[30];

    if (plain == ~0u)
    {
        DrawLayerRect(bg, 0, 240, y0, y1, 0, src, 1, 1, true, top, bottom);
        return;
    }
    for (int c = 0; c < 30; ++c)
    {
        unsigned column = ((scrollX >> 3) + (unsigned)c) & ((size & 1) ? 63u : 31u);

        isPlain[c] = Read16(rowBase + (column & 31) * 2 + (column >> 5) * 2048) == plain;
        if (isPlain[c] && plainColumn < 0) plainColumn = c;
    }
    for (int c = 0; c <= 30; ++c)
    {
        if (c < 30 && isPlain[c]) continue;
        /* The plain columns up to here as one cut, then this one as plain. */
        if (c > run) DrawLayerRect(bg, run * 8, c * 8, y0, y1, run * 8, src, 1, 1, true, top, bottom);
        if (c < 30)
            DrawLayerRect(bg, c * 8, c * 8 + 8, y0, y1, plainColumn * 8, src, 1, 1, true, top, bottom);
        run = c + 1;
    }
}

/*
 * The intro's leaves scene, widened with art of its own.
 *
 * Behind the Game Freak logo the intro pans up a still scene of four layers.
 * Its art ends at the GBA screen's edges, and neither repeating the edge
 * tiles nor mirroring them gives a scene: they read as copies. So its
 * margins are new art made for them (scripts/gen_intro_margins.py): every
 * shape the edge cuts carried on from the edge's own pixels and closed, new
 * grass, bushes, plants and hills behind, and the plants layer's darker first
 * eight columns - the GBA screen's edge, where the pit ends - drawn anew. It
 * is made by the builder from the player's ROM, like the voxel data, and read
 * here from stage/leaves.bin: per layer the colour above the map's first row
 * and two strips of palette entries, 64x256 on the left (screen x -56..7) and
 * 56x256 on the right (x 240..295), a row per map row.
 *
 * Each strip becomes a texture of the current palette, remade when a palette
 * the scene uses changes (the fades in and out), and is drawn beside the
 * picture moving with the layer's scroll, faded like any stage margin. Above
 * and below the picture the layers' own rows show - the art the GBA scrolls
 * in as the scene pans - and above the sky's first row, its colour.
 *
 * The scene is known by its backgrounds' control registers (intro.c,
 * Task_Scene1_Load): four 256x512 4bpp maps on character base 0 at screen
 * bases 16, 18, 20 and 22, BG n at priority n.
 */
#define LEAVES_LEFT 64
#define LEAVES_RIGHT 56
#define LEAVES_ROWS 256
#define LEAVES_LAYER (1 + (LEAVES_LEFT + LEAVES_RIGHT) * LEAVES_ROWS)
#define LEAVES_BYTES (8 + 4 * LEAVES_LAYER)
static uint8_t *sLeaves;
static bool sLeavesTried;
/* Every drawn pixel of a layer's strips: its texel and its palette entry, so
 * a palette change is one store per pixel (a fade changes it every frame). */
typedef struct { uint16_t texel; uint8_t color; } LeavesPixel;
static LeavesPixel *sLeavesPixels[4];
static unsigned sLeavesCount[4];
static C3D_Tex sLeavesTex[4];
static uint32_t sLeavesKey[4], sLeavesUsed;
/* The scene has drawn its margins since the textures were made: only then
 * are they given back when idle (they are made at start-up, before it). */
static bool sLeavesShown;

/*
 * The strips' art, read and laid out once at start-up: done on the first frame
 * of the leaves scene it was a 120 KiB read and a walk of every strip pixel in
 * the middle of the intro, the frame the scene fades in on.
 */
static void LeavesLoad(void)
{
    if (!sLeavesTried)
    {
        uint32_t size = 0;

        sLeavesTried = true;
        sLeaves = CtrData_Load("stage/leaves.bin", &size);
        if (sLeaves && (size != LEAVES_BYTES || memcmp(sLeaves, "EM3DLVS1", 8)))
        {
            CtrLog_Write(CTR_LOG_ERROR, "VIDEO: stage/leaves.bin is not what this build reads (%lu bytes)",
                         (unsigned long)size);
            free(sLeaves);
            sLeaves = NULL;
        }
        for (unsigned bg = 0; sLeaves && bg < 4; ++bg)
        {
            const uint8_t *layer = sLeaves + 8 + bg * LEAVES_LAYER + 1;
            unsigned count = 0;

            for (unsigned pass = 0; pass < 2; ++pass)
            {
                for (unsigned i = 0; i < (LEAVES_LEFT + LEAVES_RIGHT) * LEAVES_ROWS; ++i)
                {
                    unsigned color = layer[i], x, y;

                    if (color == 0xFF || !(color & 15)) continue;
                    if (pass == 0) { ++count; continue; }
                    if (i < LEAVES_LEFT * LEAVES_ROWS) { x = i % LEAVES_LEFT; y = i / LEAVES_LEFT; }
                    else
                    {
                        unsigned j = i - LEAVES_LEFT * LEAVES_ROWS;

                        x = 64 + j % LEAVES_RIGHT;
                        y = j / LEAVES_RIGHT;
                    }
                    sLeavesPixels[bg][sLeavesCount[bg]++] = (LeavesPixel){(uint16_t)CtrVideo_Texel(x, y, 128),
                                                                          (uint8_t)color};
                }
                if (pass == 0 && !(sLeavesPixels[bg] = malloc(count * sizeof(LeavesPixel))))
                {
                    /* No strips at all then: the layers already laid out too. */
                    for (unsigned made = 0; made < bg; ++made)
                    {
                        free(sLeavesPixels[made]);
                        sLeavesPixels[made] = NULL;
                        sLeavesCount[made] = 0;
                    }
                    free(sLeaves);
                    sLeaves = NULL;
                    break;
                }
            }
        }
    }
}

static bool LeavesScene(void)
{
    if (!sStage) return false;
    for (unsigned bg = 0; bg < 4; ++bg)
        if (Reg(8 + bg * 2) != (bg | ((16 + 2 * bg) << 8) | 0x8000)) return false;
    LeavesLoad();
    return sLeaves != NULL;
}

static void LeavesRelease(void)
{
    for (unsigned bg = 0; bg < 4; ++bg)
        if (sLeavesTex[bg].data)
        {
            C3D_TexDelete(&sLeavesTex[bg]);
            memset(&sLeavesTex[bg], 0, sizeof(sLeavesTex[bg]));
        }
}

/* A layer's strip texture in linear memory, its pixels not yet drawn. */
static bool LeavesAlloc(unsigned bg)
{
    C3D_Tex *tex = &sLeavesTex[bg];

    if (tex->data) return true;
    if (!C3D_TexInit(tex, 128, LEAVES_ROWS, GPU_RGBA5551))
    {
        static bool logged;

        memset(tex, 0, sizeof(*tex));
        if (!logged)
            CtrLog_Write(CTR_LOG_ERROR, "VIDEO: no linear memory for the intro's margins "
                         "(linear free=%lu); black margins", (unsigned long)linearSpaceFree());
        logged = true;
        return false;
    }
    C3D_TexSetFilter(tex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    memset(tex->data, 0, 128 * LEAVES_ROWS * 2);
    sLeavesKey[bg] = 0;
    return true;
}

/* The layer's strips in the current palette; false without memory for them. */
static bool LeavesTexture(unsigned bg)
{
    C3D_Tex *tex = &sLeavesTex[bg];
    uint32_t key = 1;
    uint16_t *data;

    sLeavesUsed = sStats.frames;
    sLeavesShown = true;
    for (unsigned bank = 0; bank < 16; ++bank) key = key * 31 + sPaletteVersion[bank];
    if (!tex->data && !LeavesAlloc(bg)) return false;
    if (sLeavesKey[bg] == key) return true;
    sLeavesKey[bg] = key;
    data = tex->data;
    for (unsigned i = 0; i < sLeavesCount[bg]; ++i)
        data[sLeavesPixels[bg][i].texel] = sTexturePalette[sLeavesPixels[bg][i].color];
    C3D_TexFlush(tex);
    return true;
}

/* A faded cut of a strip texture: screen [x0, x1) x [y0, y1), texel (s, t). */
static void DrawLeavesCut(C3D_Tex *tex, unsigned bg, int x0, int x1, int y0, int y1, float s, float t)
{
    bool white;
    float bright = LayerBrightness(bg, &white);
    C2D_ImageTint tint;

    if (x0 < sClipX0) { s += sClipX0 - x0; x0 = sClipX0; }
    if (y0 < sClipY0) { t += sClipY0 - y0; y0 = sClipY0; }
    if (x1 > sClipX1) x1 = sClipX1;
    if (y1 > sClipY1) y1 = sClipY1;
    if (x0 >= x1 || y0 >= y1) return;
    if (sUnderlaid && EdgeFade(x0, y0, 0, 160) >= 1.0f && EdgeFade(x1, y0, 0, 160) >= 1.0f
        && EdgeFade(x0, y1, 0, 160) >= 1.0f && EdgeFade(x1, y1, 0, 160) >= 1.0f)
        return;
    FadeCorner(&tint, C2D_TopLeft, EdgeFade(x0, y0, 0, 160), bright, white);
    FadeCorner(&tint, C2D_TopRight, EdgeFade(x1, y0, 0, 160), bright, white);
    FadeCorner(&tint, C2D_BotLeft, EdgeFade(x0, y1, 0, 160), bright, white);
    FadeCorner(&tint, C2D_BotRight, EdgeFade(x1, y1, 0, 160), bright, white);
    {
        const Tex3DS_SubTexture cut = {(u16)(x1 - x0), (u16)(y1 - y0),
            s / 128.0f, 1.0f - t / LEAVES_ROWS, (s + x1 - x0) / 128.0f, 1.0f - (t + y1 - y0) / LEAVES_ROWS};

        ++sStats.tiles;
        C2D_DrawImageAt((C2D_Image){tex, &cut}, x0 + CTR_VIEW_X + sLayerShift, y0 + CTR_VIEW_Y, 0, &tint, 1, 1);
    }
}

/* The sky above the map's first row, faded, over [x0, x1) x [y0, y1). */
static void DrawLeavesSky(unsigned bg, uint8_t sky, int x0, int x1, int y0, int y1)
{
    bool white;
    float bright = LayerBrightness(bg, &white);
    uint32_t rgb = CtrVideo_RGBA8(sPalette[sky], true);
    float corners[4];
    u32 colors[4];

    if (x0 < sClipX0) x0 = sClipX0;
    if (y0 < sClipY0) y0 = sClipY0;
    if (x1 > sClipX1) x1 = sClipX1;
    if (y1 > sClipY1) y1 = sClipY1;
    if (x0 >= x1 || y0 >= y1) return;
    corners[0] = EdgeFade(x0, y0, 0, 160);
    corners[1] = EdgeFade(x1, y0, 0, 160);
    corners[2] = EdgeFade(x0, y1, 0, 160);
    corners[3] = EdgeFade(x1, y1, 0, 160);
    if (sUnderlaid && corners[0] >= 1.0f && corners[1] >= 1.0f && corners[2] >= 1.0f && corners[3] >= 1.0f)
        return;
    for (unsigned i = 0; i < 4; ++i)
    {
        float c[3] = {(rgb >> 24) / 255.0f, ((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f};

        for (unsigned k = 0; k < 3; ++k)
        {
            c[k] = white ? c[k] + (1.0f - c[k]) * bright : c[k] * (1.0f - bright);
            c[k] *= 1.0f - corners[i];
        }
        colors[i] = C2D_Color32((u8)(c[0] * 255.0f), (u8)(c[1] * 255.0f), (u8)(c[2] * 255.0f), 255);
    }
    ++sStats.tiles;
    C2D_DrawRectangle(x0 + CTR_VIEW_X + sLayerShift, y0 + CTR_VIEW_Y, 0, x1 - x0, y1 - y0,
                      colors[0], colors[1], colors[2], colors[3]);
}

/*
 * The margins of a leaves layer, the picture itself already drawn: in cells a
 * quarter of the fade apart (the fade is linear inside each), cut where the
 * map's rows wrap. False when the scene is not up or has no strips.
 */
static bool DrawLeavesMargins(unsigned bg)
{
    static const int xs[] = {-56, -42, -28, -14, 0, 8, 240, 254, 268, 282, 296};
    static const int ys[] = {-40, -28, -21, -14, -7, 0, 160, 167, 174, 181, 188, 200};
    unsigned scrollY = Reg(0x12 + bg * 4) & 511;
    uint8_t sky;

    if (!LeavesScene()) return false;
    /* Without its textures the scene's margins stay black: never the edge
     * tiles repeated, which read as copies (the rule for this scene). */
    if (!LeavesTexture(bg)) return true;
    sky = sLeaves[8 + bg * LEAVES_LAYER];
    ViewBase();
    for (unsigned j = 0; j + 1 < sizeof(ys) / sizeof(ys[0]); ++j)
    {
        int y0 = ys[j], y1 = ys[j + 1];

        /* The layer's own rows above and below the picture. */
        if ((y1 <= 0 || y0 >= 160) && LayerDrawable(bg))
            DrawLayerRect(bg, 0, 240, y0, y1, 0, y0, 1, 1, true, 0, 160);
        for (int a = y0; a < y1;)
        {
            /* Map rows 0..255 hold the art, 256..511 only the sky. */
            unsigned row = (unsigned)(a + (int)scrollY) & 511;
            int b = a + (int)((row < 256 ? 256 : 512) - row);

            if (b > y1) b = y1;
            if (row < 256)
            {
                for (unsigned i = 0; i + 1 < sizeof(xs) / sizeof(xs[0]); ++i)
                {
                    int x0 = xs[i], x1 = xs[i + 1];

                    if (x0 == 8) continue;
                    DrawLeavesCut(&sLeavesTex[bg], bg, x0, x1, a, b, x0 < 240 ? x0 + 56 : x0 - 240 + 64,
                                  (float)row);
                }
            }
            else if (sky != 0xFF)
            {
                for (unsigned i = 0; i + 1 < sizeof(xs) / sizeof(xs[0]); ++i)
                    if (xs[i] != 8) DrawLeavesSky(bg, sky, xs[i], xs[i + 1], a, b);
                if (a < 0) DrawLeavesSky(bg, sky, 8, 240, a, b < 0 ? b : 0);
            }
            a = b;
        }
    }
    return true;
}

/*
 * A stage background from its texture, filled around the picture exactly as
 * DrawStageBg does it tile by tile: a layer that scrolls wraps across and is
 * mirrored above and below; a still one is carried out from its edges - the
 * 8-pixel band along each edge repeated outwards, the corners stretched from
 * the corner block - and faded to black.
 */
/*
 * A faded stage's margins (the cable car): the picture mirrored about its
 * edges and faded into black, as the intro's carried edges are. Carried, the
 * edge columns of its dirt, trees and pylons smeared into streaks; mirrored,
 * the margins hold the scene's own texture. Drawn in strips so the fade stays
 * a gradient: a mirrored cut is drawn flipped, which flips its tint too, and
 * across a strip that thin the difference does not show. Above the picture
 * only a still layer (the sky) is mirrored: the scrolling ones hold nothing
 * there, and a pylon's head would hang upside down.
 */
static bool MarginBlack(int x, int y)
{
    return sUnderlaid && EdgeFade(x, y, 0, 160) >= 1.0f;
}

static void DrawFadedStageTex(unsigned bg)
{
    DrawLayerRect(bg, 0, 240, 0, 160, 0, 0, 1, 1, false, 0, 160);
    for (int x = 0; x > VIEW_LEFT && !MarginBlack(x, 80); x -= 8)
        DrawLayerRect(bg, x - 8, x, 0, 160, (float)(8 - x), 0, -1, 1, true, 0, 160);
    for (int x = 240; x < VIEW_RIGHT && !MarginBlack(x, 80); x += 8)
        DrawLayerRect(bg, x, x + 8, 0, 160, (float)(480 - x), 0, -1, 1, true, 0, 160);
    for (int y = 160; y < VIEW_BOTTOM && !MarginBlack(120, y); y += 4)
    {
        float sy = (float)(320 - y);

        DrawLayerRect(bg, 0, 240, y, y + 4, 0, sy, 1, -1, true, 0, 160);
        for (int x = 0; x > VIEW_LEFT && !MarginBlack(x, y); x -= 16)
            DrawLayerRect(bg, x - 16, x, y, y + 4, (float)(16 - x), sy, -1, -1, true, 0, 160);
        for (int x = 240; x < VIEW_RIGHT && !MarginBlack(x, y); x += 16)
            DrawLayerRect(bg, x, x + 16, y, y + 4, (float)(480 - x), sy, -1, -1, true, 0, 160);
    }
    if (sScrolls[bg]) return;
    for (int y = 0; y > VIEW_TOP && !MarginBlack(120, y); y -= 4)
    {
        float sy = (float)(4 - y);

        DrawLayerRect(bg, 0, 240, y - 4, y, 0, sy, 1, -1, true, 0, 160);
        for (int x = 0; x > VIEW_LEFT && !MarginBlack(x, y); x -= 16)
            DrawLayerRect(bg, x - 16, x, y - 4, y, (float)(16 - x), sy, -1, -1, true, 0, 160);
        for (int x = 240; x < VIEW_RIGHT && !MarginBlack(x, y); x += 16)
            DrawLayerRect(bg, x, x + 16, y - 4, y, (float)(480 - x), sy, -1, -1, true, 0, 160);
    }
}

static bool DrawStageBgTex(unsigned bg)
{
    int top, bottom;
    bool wraps;

    if (DrawStageArt(bg)) return true;
    if (!sStage || !LayerDrawable(bg)) return false;
    if (sStageFaded)
    {
        ViewBase();
        DrawFadedStageTex(bg);
        return true;
    }
    PictureRows(bg, &top, &bottom);
    wraps = sScrolls[bg];
    if (!wraps)
    {
        MeasureStill(bg);
        /* A still panorama wraps too when the scene around it scrolls. */
        if (sPanorama[bg])
            for (unsigned other = 0; other < 4; ++other)
                if (other != bg && sScrolls[other] && (Reg(0) & (0x100u << other))) wraps = true;
    }
    ViewBase();
    if (wraps)
    {
        DrawLayerRect(bg, VIEW_LEFT, VIEW_RIGHT, top, bottom, VIEW_LEFT, top, 1, 1, false, top, bottom);
        DrawLayerRect(bg, VIEW_LEFT, VIEW_RIGHT, VIEW_TOP, top, VIEW_LEFT, 2 * top - VIEW_TOP, 1, -1,
                      false, top, bottom);
        DrawLayerRect(bg, VIEW_LEFT, VIEW_RIGHT, bottom, VIEW_BOTTOM, VIEW_LEFT, bottom, 1, -1,
                      false, top, bottom);
        return true;
    }
    DrawLayerRect(bg, 0, 240, top, bottom, 0, top, 1, 1, false, top, bottom);
    if (DrawLeavesMargins(bg)) return true;
    for (int x = 0; x > VIEW_LEFT; x -= 8)
        DrawLayerRect(bg, x - 8, x, top, bottom, 0, top, 1, 1, true, top, bottom);
    for (int x = 240; x < VIEW_RIGHT; x += 8)
        DrawLayerRect(bg, x, x + 8, top, bottom, 232, top, 1, 1, true, top, bottom);
    for (int y = top; y > VIEW_TOP; y -= 8)
        DrawEdgeBand(bg, y - 8, y, top, top, bottom);
    for (int y = bottom; y < VIEW_BOTTOM; y += 8)
        DrawEdgeBand(bg, y, y + 8, bottom - 8, top, bottom);
    /*
     * The corners: the 8x8 corner block of the picture, in 16-pixel cells
     * each with its own fade, so the gradient bends round the corner instead
     * of being smeared across one quad. Cells already black are left to
     * StageUnderlay when it drew.
     */
    for (int y = top; y > VIEW_TOP; y -= 16)
        for (int x = 0; x > VIEW_LEFT; x -= 16)
        {
            DrawCornerCell(bg, x - 16, x, y - 16, y, 0, top, top, bottom);
            DrawCornerCell(bg, 240 - x, 256 - x, y - 16, y, 232, top, top, bottom);
        }
    for (int y = bottom; y < VIEW_BOTTOM; y += 16)
        for (int x = 0; x > VIEW_LEFT; x -= 16)
        {
            DrawCornerCell(bg, x - 16, x, y, y + 16, 0, bottom - 8, top, bottom);
            DrawCornerCell(bg, 240 - x, 256 - x, y, y + 16, 232, bottom - 8, top, bottom);
        }
    return true;
}

#ifdef POKEMON_HNS
/*
 * Heart & Soul's terrain scrolled line by line (the intro's two halves
 * sliding in from the sides, BattleIntroSlide1-3): drawn as DrawBattleBg
 * draws it - with its painted strip above, its sides and its ground under the
 * picture (CtrVideo_SetBattleTopArt, CtrVideo_SetBattleSideArt) - in runs of
 * lines sharing a scroll, rather than from the layer's texture, which holds
 * only the GBA's tiles: the slide showed the original picture and changed
 * to the painted one as it ended.
 */
static bool DrawBattleBgLines(unsigned bg)
{
    unsigned baseX = Reg(0x10 + bg * 4) & 511;
    int clipY0 = sClipY0, clipY1 = sClipY1;

    if (!(sSideOn || sPaintOn) || (sLineMask & (1u << (bg * 2 + 1))))
        return false;
    for (int y = clipY0; y < clipY1;)
    {
        bool split = BattleTerrainSplit(bg);
        int sy = split ? BattleTerrainLine(y) : y;
        unsigned x = LineValue(bg * 2, sy, baseX);
        int end = y + 1;

        while (end < clipY1 && (split ? BattleTerrainLine(end) : end) - end == sy - y
               && LineValue(bg * 2, split ? BattleTerrainLine(end) : end, baseX) == x)
            ++end;
        sBattleBgScrollX = (int)x;
        DrawBattleBgBand(bg, y, end, sy - y);
        sBattleBgScrollX = -1;
        y = end;
    }
    return true;
}
#endif

static bool DrawLineBg(unsigned bg)
{
    unsigned baseX = Reg(0x10 + bg * 4) & 511, baseY = Reg(0x12 + bg * 4) & 511;
    /* A still stage fades its margins (DrawEdgeRegion); so do these layers,
     * and every layer of a faded one (the cable car). */
    bool fade = sStage && (!sScrolls[bg] || sStageFaded);
    int top = 0, bottom = 160;
    int clipX0 = sClipX0, clipX1 = sClipX1, clipY0 = sClipY0, clipY1 = sClipY1;
    /* The battle terrain repeats its top tile row above the picture, as
     * DrawBattleBg does; this is the line where that starts. */
    bool clampTop = sBattle && bg == 3;
    C3D_Tex *tex;
    float width, height;

    if (!(LineBackgrounds() & (1u << bg))) return false;
#ifdef POKEMON_HNS
    if (sBattle && bg == 3 && DrawBattleBgLines(bg)) return true;
#endif
    if (!LayerDrawable(bg)) return false;
    tex = &sLayers[bg].tex;
    width = tex->width;
    height = tex->height;
    if (fade) PictureRows(bg, &top, &bottom);
    if (sBattle && !(Reg(8 + bg * 2) & 0x4000))
    {
        /* A 32-column layer only wraps into the sides when it is made to. */
        MeasureStill(bg);
        if (!sPanorama[bg])
        {
            if (clipX0 < 0) clipX0 = 0;
            if (clipX1 > 240) clipX1 = 240;
            if (clipY0 < 0) clipY0 = 0;
            if (clipY1 > 160) clipY1 = 160;
            clampTop = false;
        }
    }
    ViewBase();
    for (int y = clipY0; y < clipY1;)
    {
        /* The split battle terrain (BattleTerrainLine): line y shows line sy. */
        bool split = BattleTerrainSplit(bg);
        int sy = split ? BattleTerrainLine(y) : y;
        unsigned x = LineValue(bg * 2, sy, baseX), v = LineValue(bg * 2 + 1, sy, baseY);
        int end = y + 1;
        /* The texture row line y shows. */
        int ty = (int)v + sy;
        int rowTop = -(int)(v & 7);

        if (clampTop && sy < rowTop)
        {
            /* The tile row under line 0, once per eight lines above it. */
            int phase = ((sy - rowTop) % 8 + 8) % 8;

#ifdef POKEMON_HNS
            /* HnS: the map's rows 31..20, filled with the terrain's top edge
             * carried upwards (battle_bg.c), wrapped round to as on the GBA;
             * the highest repeated past them (DrawBattleBg). */
            {
                int d = rowTop - 1 - sy;

                if (d < 96)
                    ty = (int)(v - (v & 7)) + 256 - 1 - d;
                else
                    ty = (int)(v - (v & 7)) + 160 + 7 - ((d - 96) & 7);
                end = y + 1;
            }
            (void)phase;
#else
            ty = (int)(v - (v & 7)) + phase;
            end = y + 8 - phase;
            if (end > clipY1) end = clipY1;
#endif
        }
        else while (end < clipY1 && (!split || BattleTerrainLine(end) - end == sy - y)
               && LineValue(bg * 2, split ? BattleTerrainLine(end) : end, baseX) == x
               && LineValue(bg * 2 + 1, split ? BattleTerrainLine(end) : end, baseY) == v)
        {
            /* The fade is linear between these lines, so a run stops at them. */
            if (fade && (end == top || end == bottom || end == top - (int)FADE_DOWN
                         || end == bottom + (int)FADE_DOWN))
                break;
            ++end;
        }
        /* Left margin, picture, right margin: each piece gets its own fade. */
        for (unsigned piece = 0; piece < 3; ++piece)
        {
            int x0 = fade ? (piece == 0 ? clipX0 : piece == 1 ? 0 : 240) : clipX0;
            int x1 = fade ? (piece == 0 ? 0 : piece == 1 ? 240 : clipX1) : clipX1;

            if (x0 < clipX0) x0 = clipX0;
            if (x1 > clipX1) x1 = clipX1;
            if (x0 >= x1) { if (!fade) break; continue; }
            {
                /* The texture repeats, so coordinates past its edges wrap. */
                const Tex3DS_SubTexture run = {(u16)(x1 - x0), (u16)(end - y),
                    ((int)x + x0) / width, 1.0f - ty / height,
                    ((int)x + x1) / width, 1.0f - (ty + end - y) / height};
                C2D_ImageTint tint = sTint;

                if (fade)
                {
                    bool white;
                    float bright = LayerBrightness(bg, &white);

                    FadeCorner(&tint, C2D_TopLeft, EdgeFade(x0, y, top, bottom), bright, white);
                    FadeCorner(&tint, C2D_TopRight, EdgeFade(x1, y, top, bottom), bright, white);
                    FadeCorner(&tint, C2D_BotLeft, EdgeFade(x0, end, top, bottom), bright, white);
                    FadeCorner(&tint, C2D_BotRight, EdgeFade(x1, end, top, bottom), bright, white);
                }
                ++sStats.tiles;
                C2D_DrawImageAt((C2D_Image){tex, &run}, x0 + CTR_VIEW_X + sLayerShift,
                                y + CTR_VIEW_Y, 0, &tint, 1, 1);
            }
            if (!fade) break;
        }
        y = end;
    }
#ifdef POKEMON_HNS
    /* Above the picture, the painted strip as painted, at line 0's scroll. */
    if (clampTop && sPaintOn && clipY0 < 0)
    {
        int c0 = sClipX0, c1 = sClipX1;

        sClipX0 = clipX0;
        sClipX1 = clipX1;
        DrawPaintTop(LineValue(bg * 2, 0, baseX), LineValue(bg * 2 + 1, 0, baseY), clipY0, clipY1 < 0 ? clipY1 : 0);
        sClipX0 = c0;
        sClipX1 = c1;
    }
#endif
    return true;
}

static void DrawAffineBg(unsigned bg)
{
    /*
     * The Berry Blender's bowl turns on an affine layer that wraps round: in
     * the margins, where centred screens carry their affine maps on (below),
     * copies of the bowl went round the screen's edges. Kept to the picture.
     */
    if (sCentred && sCentredScreen == CTR_CENTRED_BLENDER
     && (sClipX0 < 0 || sClipY0 < 0 || sClipX1 > 240 || sClipY1 > 160))
    {
        int clipX0 = sClipX0, clipY0 = sClipY0, clipX1 = sClipX1, clipY1 = sClipY1;
        bool scissored = sScissored;

        if (sClipX0 < 0) sClipX0 = 0;
        if (sClipY0 < 0) sClipY0 = 0;
        if (sClipX1 > 240) sClipX1 = 240;
        if (sClipY1 > 160) sClipY1 = 160;
        if (sClipX0 < sClipX1 && sClipY0 < sClipY1)
        {
            C2D_Flush();
            sScissored = true;
            Scissor(sClipX0, sClipY0, sClipX1, sClipY1);
            DrawAffineBg(bg);
            C2D_Flush();
        }
        sClipX0 = clipX0;
        sClipY0 = clipY0;
        sClipX1 = clipX1;
        sClipY1 = clipY1;
        sScissored = scissored;
        RestoreScissor();
        return;
    }
    unsigned control = Reg(8 + bg * 2), base = bg == 2 ? 0x20 : 0x30;
    float a = (int16_t)Reg(base) / 256.0f, b = (int16_t)Reg(base + 2) / 256.0f;
    float c = (int16_t)Reg(base + 4) / 256.0f, d = (int16_t)Reg(base + 6) / 256.0f;
    float rx = CtrVideo_AffineReference(Reg(base + 8) | (Reg(base + 10) << 16)) / 256.0f;
    float ry = CtrVideo_AffineReference(Reg(base + 12) | (Reg(base + 14) << 16)) / 256.0f;
    float det = a * d - b * c;
    if (fabsf(det) < 0.00001f) { Error(5, "singular affine BG matrix"); return; }
    C3D_Mtx matrix;
    Mtx_Identity(&matrix);
    matrix.r[0] = FVec4_New(d / det, -b / det, 0, (b * ry - d * rx) / det + CTR_VIEW_X + sLayerShift);
    matrix.r[1] = FVec4_New(-c / det, a / det, 0, (c * rx - a * ry) / det + CTR_VIEW_Y);
    ViewAffine(&matrix);
    /* The box of the map under the clip rectangle's four corners. */
    float minX = INFINITY, maxX = -INFINITY, minY = INFINITY, maxY = -INFINITY;
    for (unsigned corner = 0; corner < 4; ++corner)
    {
        float x = (corner & 1) ? sClipX1 : sClipX0;
        float y = (corner & 2) ? sClipY1 : sClipY0;
        float sx = rx + a * x + b * y, sy = ry + c * x + d * y;
        minX = fminf(minX, sx); maxX = fmaxf(maxX, sx);
        minY = fminf(minY, sy); maxY = fmaxf(maxY, sy);
    }
    int firstX = (int)floorf(minX / 8), lastX = (int)floorf(maxX / 8);
    int firstY = (int)floorf(minY / 8), lastY = (int)floorf(maxY / 8);
    unsigned tiles = 16u << (control >> 14), mask = tiles - 1;
    unsigned map = ((control >> 8) & 31) * 0x800, chars = ((control >> 2) & 3) * 0x4000;
    /*
     * A centred GBA screen fills its margins with its affine map repeated,
     * wrap-around or not: without it the space above and left of the picture
     * would be empty while the map's own sea shows below and to the right.
     */
    bool wrap = (control & 0x2000) || (sCentred && !TallPicture());
    /*
     * Under minification the screen maps to far more of the map than exists.
     * Without wrap-around nothing outside the map is drawn anyway, so clamping
     * the scan to it bounds the work by the map instead of by how small the
     * layer was scaled: the title logo shrinks enough to blow any fixed budget
     * and would disappear for those frames.
     */
    if (!wrap)
    {
        if (firstX < 0) firstX = 0;
        if (firstY < 0) firstY = 0;
        if (lastX >= (int)tiles) lastX = (int)tiles - 1;
        if (lastY >= (int)tiles) lastY = (int)tiles - 1;
    }
    if (lastX < firstX || lastY < firstY) return;
    if ((lastX - firstX + 1) * (lastY - firstY + 1) > 16384)
    { Error(6, "affine BG minification exceeds baseline budget"); return; }
    /*
     * Empty tiles are not drawn: the title screen's logo is a 32x32 map with
     * an eighth of it filled, and its 1,024 quads a frame were 8.6 ms on an
     * Old 3DS - 49 fps with the 3D slider up (hns595's log). 1 empty, 2 not.
     */
    uint8_t blank[256] = {0};

    for (int y = firstY; y <= lastY; ++y)
        for (int x = firstX; x <= lastX; ++x)
        {
            if (!wrap && ((unsigned)x >= tiles || (unsigned)y >= tiles)) continue;
            unsigned entry = map + ((unsigned)y & mask) * tiles + ((unsigned)x & mask);
            if (entry >= 0x10000) { Error(7, "affine map outside BG VRAM"); continue; }
            {
                unsigned tile = sMemory.vram[entry], at = chars + tile * 64;

                if (!blank[tile])
                {
                    blank[tile] = 1;
                    if (at + 64 > 0x10000) blank[tile] = 2;
                    else
                        for (unsigned i = 0; i < 64; i += 4)
                            if (sMemory.vram[at + i] | sMemory.vram[at + i + 1] | sMemory.vram[at + i + 2]
                                | sMemory.vram[at + i + 3])
                            {
                                blank[tile] = 2;
                                break;
                            }
                }
                if (blank[tile] == 1) continue;
            }
            /* Through the layer's matrix the edge between two tiles can fall
             * between screen pixels and leave them to neither: a thin line of
             * what is behind, across the Berry Blender's turning bowl. Drawn
             * a hair over each other, as affine sprites' tiles are. */
            int slot = GetTileSlot(chars + sMemory.vram[entry] * 64, 0, true);

            if (slot >= 0) DrawSlotAffine(slot, x * 8, y * 8);
        }
    ViewBase();
}

/* The PokéNav band a sprite belongs to: its top line's, or the header's for
 * the tab naming a screen under the main menu. */
static const NavBand *NavObjectBand(unsigned tile, int y)
{
    if (sNavBands == sNavSubmenu && tile >= sNavHeaderTiles[0] && tile < sNavHeaderTiles[1])
        return &sNavBands[0];
    for (unsigned b = sNavBandCount; b-- > 1;)
        if (y >= sNavBands[b].top && sNavBands[b].top < sNavBands[b].bottom) return &sNavBands[b];
    return sNavBands == sNavSubmenu ? &sNavBands[1] : &sNavBands[0];
}

/*
 * Where a sprite placed on the screen, not on the map, goes in the field view
 * (400x240, the 240x160 picture's own layout on it). Those of a window - the
 * item shown by the PC, the mon shown for a move - sit where their window
 * layer does: BG0 is drawn moved by CTR_FIELD_UI_SHIFT (the field banner's
 * streaks excepted), and they follow it. The healing machine's balls and
 * monitors were placed by hand on the picture around the player (the player's
 * tile centre at GBA (120, 80)), so they go where the map's machine is: in
 * the 2D field the picture's offset on the view, in the voxel one the
 * machine's tile seen by the camera.
 */
static void PlaceScreenObject(int i, unsigned boxW, unsigned boxH, bool voxel, int *x, int *y)
{
#if !CTR_VOXEL_ENABLED
    /* Without the voxel world the object sits on the picture's tile centre,
     * so its size (only the projection below needs it) goes unread. */
    (void)boxW;
    (void)boxH;
#endif
    /* Fly's bird and its rider fly round the player on that picture: moved
     * with it, whole. */
    if (sFlyOam[i >> 5] & (1u << (i & 31)))
    {
        if (!voxel)
        {
            *x += CTR_STAGE_X;
            *y += CTR_STAGE_Y - 8;
        }
        return;
    }
    if (sMachineOam[i >> 5] & (1u << (i & 31)))
    {
#if CTR_VOXEL_ENABLED
        if (voxel)
        {
            float sx, sy;

            if (CtrVoxel_ProjectPictureTile((*x + boxW / 2.0f - 120.0f) / 16.0f,
                                            (*y + boxH / 2.0f - 80.0f) / 16.0f, &sx, &sy))
            {
                *x = (int)(sx - boxW / 2.0f);
                *y = (int)(sy - boxH / 2.0f);
            }
            return;
        }
#endif
        if (!voxel)
        {
            /* The 2D field shows the picture 8 lines above the stage's
             * centre: the player's tile, GBA (112, 72), is at (192, 104). */
            *x += CTR_STAGE_X;
            *y += CTR_STAGE_Y - 8;
        }
        return;
    }
    /* Over a field move's banner the mon is placed for the wide screen
     * already (DISPLAY_WIDTH is 400 there): not moved to the text band. */
    if (!sFieldBanner) *x += (int)CTR_FIELD_UI_SHIFT;
}

/*
 * The fog's picture repeated over the whole clip area, on the lattice the
 * sprite at (x, y) sits on. The game lays twenty sprites for a 240x160
 * screen and lets OAM wrap them round its edges; on this view that left the
 * right of the screen bare, and the 8-bit y of a row past the bottom read as
 * a row further down instead of the one at the top. The lattice does not
 * care which sprite it starts from, so any wrap of x or y is harmless here.
 * The 64 tiles are looked up once and drawn at every place.
 */
static void DrawFogLattice(unsigned attr2, unsigned bank, unsigned width, unsigned height, bool color256,
                           int x, int y, bool flipX, bool flipY, int ring)
{
    int slots[8 * 8];
    unsigned columns = width / 8, rows = height / 8;
    int x0 = x % (int)width, y0 = y % (int)height;
    bool batch;

    if (columns * rows > sizeof(slots) / sizeof(slots[0])) return;
    for (unsigned ty = 0; ty < rows; ++ty)
        for (unsigned tx = 0; tx < columns; ++tx)
        {
            unsigned sx = flipX ? columns - 1 - tx : tx;
            unsigned sy = flipY ? rows - 1 - ty : ty;
            unsigned tile = CtrVideo_ObjTile(attr2 & 1023, sx, sy, width, color256, Reg(0) & 0x40);
            slots[ty * columns + tx] = GetTileSlot(0x10000 + tile * 32, bank, color256);
        }
    if (x0 > sClipX0) x0 -= (int)width * ((x0 - sClipX0 + (int)width - 1) / (int)width);
    if (y0 > sClipY0) y0 -= (int)height * ((y0 - sClipY0 + (int)height - 1) / (int)height);
    batch = TileWalkBegin();
    for (int py = y0; py < sClipY1; py += (int)height)
        for (int px = x0; px < sClipX1; px += (int)width)
        {
            if (px + (int)width <= sClipX0 || py + (int)height <= sClipY0) continue;
            for (unsigned ty = 0; ty < rows; ++ty)
            {
                int ry = py + (int)ty * 8;

                /* Only the tiles that reach into the clip area are drawn. */
                if (ry >= sClipY1 || ry + 8 <= sClipY0) continue;
                for (unsigned tx = 0; tx < columns; ++tx)
                {
                    int slot = slots[ty * columns + tx];
                    int rx = px + (int)tx * 8;

                    if (slot < 0 || rx >= sClipX1 || rx + 8 <= sClipX0) continue;
                    if (ring >= 0 && FogRing(rx, ry) != (unsigned)ring) continue;
                    TileWalkSlot(batch, slot, rx + CTR_VIEW_X + sLayerShift, ry + CTR_VIEW_Y, flipX, flipY);
                }
            }
        }
    TileWalkEnd(batch);
}

/*
 * Sprite tiles without Citro2D's per-quad work, as layer cells are drawn
 * (FastCells): a sprite was up to 64 C2D_DrawImageAt calls, ~4.6 us of CPU
 * each on an Old 3DS. The tiles of consecutive sprites that share a blend
 * state go into the cells' vertex buffer and out in one indexed draw, on
 * Citro2D's own program and texture combiner - set up for the atlas and the
 * current tint by an empty Citro2D draw - with the tint, which is the same at
 * every corner, as fixed attributes: a Citro2D vertex carries its tint's blend
 * in its second point coordinate and its colour as four bytes. Only plain
 * sprites at 1:1 and whole pixels take this path; the rest are drawn as before.
 */
static unsigned sSpriteFirst;
static bool sSpritePending;

static void SpriteBatchFlush(void)
{
    C3D_AttrInfo savedAttr, *attr;
    C3D_BufInfo savedBuf, *buf;
    Tex3DS_SubTexture none = {0, 0, 0.0f, 1.0f, 0.0f, 1.0f};
    uint32_t color = sTint.corners[0].color;

    if (!sSpritePending)
        return;
    sSpritePending = false;
    if (sSpriteCount == 0)
        return;
    /* The batch's vertices are in the base view. An affine sprite drawn just
     * before it opened (the bag) leaves its own matrix set, which carried the
     * whole batch - the bag's item icon - off by that sprite's place. */
    ViewBase();
    C2D_DrawImageAt((C2D_Image){&sAtlas, &none}, 0, 0, 0, &sTint, 1, 1);
    C2D_Flush();
    attr = C3D_GetAttrInfo();
    savedAttr = *attr;
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_SHORT, 2);
    AttrInfo_AddLoader(attr, 1, GPU_FLOAT, 2);
    AttrInfo_AddFixed(attr, 2);
    AttrInfo_AddFixed(attr, 3);
    C3D_FixedAttribSet(2, 0.0f, sTint.corners[0].blend, 0.0f, 0.0f);
    C3D_FixedAttribSet(3, (float)(color & 255), (float)((color >> 8) & 255),
                       (float)((color >> 16) & 255), (float)(color >> 24));
    buf = C3D_GetBufInfo();
    savedBuf = *buf;
    BufInfo_Init(buf);
    BufInfo_Add(buf, sFastVertices, sizeof(FastVertex), 2, 0x10);
    FastDraw(sSpriteFirst, sSpriteCount);
    C3D_SetAttrInfo(&savedAttr);
    C3D_SetBufInfo(&savedBuf);
    sSpriteCount = 0;
}

/* hns693: the walk's queued cells of the 8-bit picture, as SpriteBatchFlush
 * sends a batch, with the picture's texture: copied to the frame's vertex
 * buffer (the GPU reads it when the frame is sent), after any atlas tiles the
 * walk has pending (a walk's tiles never overlap: any order). Without room,
 * one by one through Citro2D. */
static void DirectBatchFlush(void)
{
    C3D_AttrInfo savedAttr, *attr;
    C3D_BufInfo savedBuf, *buf;
    Tex3DS_SubTexture none = {0, 0, 0.0f, 1.0f, 0.0f, 1.0f};
    uint32_t color = sTint.corners[0].color;
    unsigned count = sDirectQueued, first;

    sDirectQueued = 0;
    if (!count) return;
    SpriteBatchFlush();
    if (!sFastReady || sFastUsed + count > FAST_QUADS || sStats.tiles + count >= MAX_DRAWS - 32)
    {
        /* Each quad as Citro2D draws a cell (DrawSlotTinted). */
        for (unsigned q = 0; q < count; ++q)
        {
            const FastVertex *v = sDirectQueue + q * 4;
            Tex3DS_SubTexture sub = {8, 8, v[0].s, v[0].t, v[3].s, v[3].t};

            ++sStats.tiles;
            C2D_DrawImageAt((C2D_Image){&sDirectTex, &sub}, v[0].x, v[0].y, 0, &sTint, 1, 1);
        }
        return;
    }
    first = sFastUsed;
    memcpy(sFastVertices + first * 4, sDirectQueue, count * 4 * sizeof(FastVertex));
    sFastUsed += count;
    sStats.tiles += count;
    ViewBase();
    C2D_DrawImageAt((C2D_Image){&sDirectTex, &none}, 0, 0, 0, &sTint, 1, 1);
    C2D_Flush();
    attr = C3D_GetAttrInfo();
    savedAttr = *attr;
    AttrInfo_Init(attr);
    AttrInfo_AddLoader(attr, 0, GPU_SHORT, 2);
    AttrInfo_AddLoader(attr, 1, GPU_FLOAT, 2);
    AttrInfo_AddFixed(attr, 2);
    AttrInfo_AddFixed(attr, 3);
    C3D_FixedAttribSet(2, 0.0f, sTint.corners[0].blend, 0.0f, 0.0f);
    C3D_FixedAttribSet(3, (float)(color & 255), (float)((color >> 8) & 255),
                       (float)((color >> 16) & 255), (float)(color >> 24));
    buf = C3D_GetBufInfo();
    savedBuf = *buf;
    BufInfo_Init(buf);
    BufInfo_Add(buf, sFastVertices, sizeof(FastVertex), 2, 0x10);
    FastDraw(first, count);
    C3D_SetAttrInfo(&savedAttr);
    C3D_SetBufInfo(&savedBuf);
}

/* Room for a sprite of `tiles` tiles in the batch, opening one if needed. */
static bool SpriteBatchRoom(unsigned tiles)
{
    if (!sFastReady || sFastUsed + tiles > FAST_QUADS)
        return false;
    if (!sSpritePending)
    {
        sSpritePending = true;
        sSpriteFirst = sFastUsed;
        sSpriteCount = 0;
    }
    return true;
}

/*
 * One sprite, already placed: its tiles batched when they can be, drawn one by
 * one otherwise (an affine sprite, a fractional position, a full batch).
 */
static void DrawObjectAt(int x, int y, unsigned attr1, unsigned attr2, unsigned bank, unsigned width,
                         unsigned height, unsigned boxW, unsigned boxH, bool affine, bool color256, bool effects,
                         unsigned mode)
{
    if (x >= sClipX1 || x + (int)boxW <= sClipX0
     || y >= sClipY1 || y + (int)boxH <= sClipY0) return;
    ++sStats.sprites;
    {
        /* A new blend state ends the batch: Blend changes the GPU state. */
        static unsigned batchKey = ~0u;
        unsigned key = (effects ? 1u : 0u) | (mode == 1 ? 2u : 0u) | (sDayNightObject ? 4u : 0u);
        float shiftX = x + CTR_VIEW_X + sLayerShift;
        int whole = (int)shiftX;

        if (sSpritePending && key != batchKey) SpriteBatchFlush();
        /* At any zoom: the view is the GPU's, for these quads as for
         * Citro2D's; the battle scene composes its sprites at 2x. */
        if (!affine && (float)whole == shiftX
            && SpriteBatchRoom((width / 8) * (height / 8)))
        {
            bool flipX = (attr1 & 0x1000) != 0, flipY = (attr1 & 0x2000) != 0;

            /* A batch just opened: its blend state and tint. */
            if (sSpriteCount == 0) Blend(4, effects, mode == 1);
            batchKey = key;
            sSpritePending = true;
            for (unsigned ty = 0; ty < height / 8; ++ty)
                for (unsigned tx = 0; tx < width / 8; ++tx)
                {
                    unsigned sx = flipX ? width / 8 - 1 - tx : tx;
                    unsigned sy = flipY ? height / 8 - 1 - ty : ty;
                    unsigned tile = CtrVideo_ObjTile(attr2 & 1023, sx, sy, width, color256, Reg(0) & 0x40);
                    int slot = GetTileSlot(0x10000 + tile * 32, bank, color256);

                    if (slot < 0) continue;
                    ++sStats.tiles;
                    FastQuad(sFastVertices + sFastUsed * 4, whole + (int)tx * 8, y + CTR_VIEW_Y + (int)ty * 8,
                             slot, flipX, flipY);
                    ++sFastUsed;
                    ++sSpriteCount;
                }
            return;
        }
        SpriteBatchFlush();
        batchKey = ~0u;
    }
    Blend(4, effects, mode == 1);
    ViewBase();
    if (affine)
    {
        unsigned index = ((attr1 >> 9) & 31) * 16;
        float a = (int16_t)sMemory.oam[index + 3] / 256.0f;
        float b = (int16_t)sMemory.oam[index + 7] / 256.0f;
        float c = (int16_t)sMemory.oam[index + 11] / 256.0f;
        float d = (int16_t)sMemory.oam[index + 15] / 256.0f;
        float det = a * d - b * c;
        if (fabsf(det) < 0.00001f) { Error(9, "singular OBJ affine matrix"); return; }
        C3D_Mtx matrix;
        Mtx_Identity(&matrix);
        matrix.r[0] = FVec4_New(d / det, -b / det, 0, x + CTR_VIEW_X + sLayerShift + boxW / 2.0f - (d * width - b * height) / (2 * det));
        matrix.r[1] = FVec4_New(-c / det, a / det, 0, y + CTR_VIEW_Y + boxH / 2.0f - (a * height - c * width) / (2 * det));
        ViewAffine(&matrix);
    }
    bool flipX = !affine && (attr1 & 0x1000), flipY = !affine && (attr1 & 0x2000);
    for (unsigned ty = 0; ty < height / 8; ++ty)
        for (unsigned tx = 0; tx < width / 8; ++tx)
        {
            unsigned sx = flipX ? width / 8 - 1 - tx : tx;
            unsigned sy = flipY ? height / 8 - 1 - ty : ty;
            unsigned tile = CtrVideo_ObjTile(attr2 & 1023, sx, sy, width, color256, Reg(0) & 0x40);

            if (affine)
            {
                int slot = GetTileSlot(0x10000 + tile * 32, bank, color256);

                if (slot >= 0) DrawSlotAffine(slot, (float)(tx * 8), (float)(ty * 8));
                continue;
            }
            DrawTile(0x10000 + tile * 32, bank, color256,
                     x + CTR_VIEW_X + sLayerShift + (int)tx * 8, y + CTR_VIEW_Y + (int)ty * 8, flipX, flipY);
        }
}

/*
 * A script menu in the GBA screen's top-right corner (script_menu.c): the
 * field's text layer drawn as ever but for that menu's rectangle, which is
 * drawn moved on to the 3DS screen's right edge, as far from it as it was
 * from the GBA's. The layer sits CTR_FIELD_UI_SHIFT in, so that is the 400px
 * screen's extra width less that.
 */
uint8_t CtrScriptMenu_CornerRect(int16_t *left, int16_t *top, int16_t *right, int16_t *bottom) __attribute__((weak));
static int IMin(int a, int b) { return a < b ? a : b; }
static int IMax(int a, int b) { return a > b ? a : b; }
#define CTR_CORNER_MENU_SHIFT ((float)(CTR_GAME_WIDTH - 240) - CTR_FIELD_UI_SHIFT)

static void FieldTextPart(unsigned bg, int x0, int y0, int x1, int y1)
{
    if (x0 >= x1 || y0 >= y1) return;
    sClipX0 = x0;
    sClipY0 = y0;
    sClipX1 = x1;
    sClipY1 = y1;
    if (!DrawFieldBgTex(bg)) DrawTextBg(bg);
}

static bool FieldCornerMenuDraw(unsigned bg)
{
    int16_t l, t, r, b;
    int hofs = (int)(Reg(0x10) & 511), vofs = (int)(Reg(0x12) & 511);
    int x0, y0, x1, y1;
    int cx0 = sClipX0, cy0 = sClipY0, cx1 = sClipX1, cy1 = sClipY1;
    float shift = sLayerShift;

    if (CtrScriptMenu_CornerRect == NULL || !CtrScriptMenu_CornerRect(&l, &t, &r, &b)) return false;
    // Tiles to the layer's screen coordinates, as scrolled now.
    x0 = l * 8 - hofs;
    x1 = r * 8 - hofs;
    y0 = t * 8 - vofs;
    y1 = b * 8 - vofs;
    // Above, below, left of and right of the menu, as the layer always is...
    FieldTextPart(bg, cx0, cy0, cx1, IMin(cy1, y0));
    FieldTextPart(bg, cx0, IMax(cy0, y1), cx1, cy1);
    FieldTextPart(bg, cx0, IMax(cy0, y0), IMin(cx1, x0), IMin(cy1, y1));
    FieldTextPart(bg, IMax(cx0, x1), IMax(cy0, y0), cx1, IMin(cy1, y1));
    // ...and the menu itself further on.
    sLayerShift = shift + CTR_CORNER_MENU_SHIFT / sShiftZoom;
    FieldTextPart(bg, IMax(cx0, x0), IMax(cy0, y0), IMin(cx1, x1), IMin(cy1, y1));
    sLayerShift = shift;
    sClipX0 = cx0;
    sClipY0 = cy0;
    sClipX1 = cx1;
    sClipY1 = cy1;
    return true;
}

/* CtrVideo_SetObjectsOnGbaScreen; which entries were logged left out. */
static uint32_t sObjOffLogged[4];

static void DrawObjects(unsigned priority, bool effects)
{
    static const uint8_t dimensions[3][4][2] = {
        {{8,8},{16,16},{32,32},{64,64}},
        {{16,8},{32,8},{32,16},{64,32}},
        {{8,16},{8,32},{16,32},{32,64}}
    };
    bool fogDrawn = false, latticeDrawn = false;
    float layerShift = sLayerShift;
    bool fogLate = sFogOverAll && !sStage && !sCentred && !sBattle && !sTransitionCompose;

    for (int i = 127; i >= 0; --i)
    {
        bool fog = (sFogOam[i >> 5] & (1u << (i & 31))) != 0;
        bool lattice = (sLatticeOam[i >> 5] & (1u << (i & 31))) != 0;
        bool particle = (sParticleOam[i >> 5] & (1u << (i & 31))) != 0;

        /* hns727: the fog in its own pass, over everything (sFogOverAll). */
        if (fogLate && fog != sFogLatePass) continue;

        /* The fog is one picture: drawn once, over the whole view. So are
         * the ash and the sandstorm's sand. */
        if ((fog && fogDrawn) || (lattice && latticeDrawn)) continue;
#if CTR_VOXEL_ENABLED
        /* The voxel world draws a fog of its own, in the scene. */
        if (fog && sVoxelObjPass != VOXEL_OBJ_NONE && CtrVoxel_DrawsFog()) continue;
        if (sVoxelObjPass != VOXEL_OBJ_NONE)
        {
            bool weather = (sVoxelWeatherOam[i >> 5] & (1u << (i & 31))) != 0;
            bool screen = (sScreenOam[i >> 5] & (1u << (i & 31))) != 0;

            if (sVoxelObjPass == VOXEL_OBJ_WEATHER ? !weather : (weather || !screen))
                continue;
        }
#endif
        if (sObjFilter != OBJ_ALL && TransitionOam((unsigned)i) != (sObjFilter == OBJ_TRANSITION))
            continue;
        if (sObjMaskOn && !(sObjMask[i >> 5] & (1u << (i & 31)))) continue;
        if (i == WIRELESS_INDICATOR_OAM && !sObjIndicatorPass && WirelessIndicatorApart()) continue;
        const uint16_t *obj = sMemory.oam + i * 4;
        unsigned attr0 = obj[0], attr1 = obj[1], attr2 = obj[2];
        bool affine = (attr0 & 0x100) != 0, color256 = (attr0 & 0x2000) != 0;
        if ((!affine && (attr0 & 0x200)) || ((attr2 >> 10) & 3) != priority) continue;
        unsigned mode = (attr0 >> 10) & 3, shape = attr0 >> 14;
        /* A window's sprites are its shape, drawn only into its mask. */
        if ((mode == 2) != (sObjWinPass == OBJWIN_MASK)) continue;
        if (mode == 3 || shape == 3) continue;
        /* Only a mosaic that shows: the game sets the bit with a size of 0. */
        if ((attr0 & 0x1000) && (Reg(0x4c) & 0xff00)) Error(8, "OBJ mosaic not supported");
        unsigned width = dimensions[shape][attr1 >> 14][0], height = dimensions[shape][attr1 >> 14][1];
        unsigned boxW = affine && (attr0 & 0x200) ? width * 2 : width;
        unsigned boxH = affine && (attr0 & 0x200) ? height * 2 : height;
        int x = attr1 & 511, y = attr0 & 255;
        if (sStage || sCentred || sBattle || sTransitionCompose)
        {
            /*
             * The GBA's own reading: a sprite only comes back from the other
             * side when it crosses the end of the coordinate range. Unused
             * entries sit at y=240 x=464, which the wide view would otherwise
             * turn into a column of blank tiles at (-48, -16), in its margin.
             */
            if (x + (int)boxW > 512) x -= 512;
            /* The trade's tall picture: where the sprite is, however far
             * above the GBA's screen (sprite.c gives its own y). */
            if (TallPicture() && (sOamAnchored[i >> 5] & (1u << (i & 31)))) y = OamUnwrapY((unsigned)i, y);
            else
            if (y + (int)boxH > 256) y -= 256;
            /* The evolution scene: what the GBA kept off its screen stays
             * off, not in the wide view's margins (a sprite left at the
             * left, half of it at the top screen's edge). */
            if (sObjectsOnGbaScreen && sBattle
                && (x + (int)boxW <= 0 || x >= 240 || y + (int)boxH <= 0 || y >= 160))
            {
                if (!(sObjOffLogged[i >> 5] & (1u << (i & 31))))
                {
                    sObjOffLogged[i >> 5] |= 1u << (i & 31);
                    CtrLog_Write(CTR_LOG_VIDEO, "evolution: OAM %d at %d,%d (%ux%u) off the GBA screen, not drawn",
                                 i, x, y, boxW, boxH);
                }
                continue;
            }
        }
        else
        {
            if (x >= VIEW_RIGHT) x -= 512;
            if (sOamAnchored[i >> 5] & (1u << (i & 31))) y = OamUnwrapY((unsigned)i, y);
            else if (y >= VIEW_BOTTOM) y -= 256;
#if CTR_VOXEL_ENABLED
            if (sVoxelObjPass == VOXEL_OBJ_WEATHER)
            {
                x += CTR_STAGE_X;
                y += CTR_STAGE_Y;
            }
            else if (sVoxelObjPass == VOXEL_OBJ_SCREEN)
                PlaceScreenObject(i, boxW, boxH, true, &x, &y);
#endif
            if (sFieldUi && (sScreenOam[i >> 5] & (1u << (i & 31))))
                PlaceScreenObject(i, boxW, boxH, false, &x, &y);
        }
        /* A battle in 3D: each sprite at its own depth (BattleSpriteShift). */
        /* A foe's shadow at its Pokemon's depth. */
        if (sSpriteDepth && sOamDepthLine[i] != OAM_DEPTH_OWN)
            sLayerShift = BattleSpriteShift(sOamDepthLine[i]) / sShiftZoom;
        else if (sSpriteDepth) sLayerShift = BattleSpriteShift(y + (int)boxH / 2) / sShiftZoom;
        /* On the field, one that comes out of the screen: so many layers
         * nearer than its own (sParallax is 0 with the slider down). */
        else sLayerShift = layerShift + sParallax * sOamPop[i] / sShiftZoom;
        /* An info box drawn from its picture: its sprites are not drawn. */
        if (sHud && sBattle && sObjWinPass == OBJWIN_NONE)
        {
            int box = sHudOamBox[i];

            /* A Gen 4 box's picture is only its texts, over its sprites
             * (HudDrawCrisp): they are drawn. */
            if (box >= 0 && !sHud[box].overlay)
            {
                unsigned tile = attr2 & 1023;

                /* The halves, not the bar: it lies over them. */
                /* Only one in sight: the GBA's unused entries are tile 0 too. */
                if (!sHudCrisp && (tile == sHud[box].boxTile || tile == sHud[box].rightTile)
                    && x < sClipX1 && x + (int)boxW > sClipX0 && y < sClipY1 && y + (int)boxH > sClipY0)
                    HudDrawInScene((unsigned)box, tile, x, y, (int)boxW, (int)boxH, effects);
                continue;
            }
        }
        /* Below a centred screen's picture is its background, not the space
         * the GBA parks sprites it keeps out of sight in (the professor's
         * speech showed one there): a sprite wholly below line 160 is one the
         * GBA never shows. The sides stay open, for sprites sliding in. */
        if (sCentred && y >= 160) continue;
        bool nightObject = !sStage && !sCentred && !sBattle
                        && CtrDayNight_Get()->daylight != 1.0f
                        && (sScreenOam[i >> 5] & (1u << (i & 31))) == 0;

        if (sDayNightObject != nightObject)
            SpriteBatchFlush();
        sDayNightObject = nightObject;
        if (sNavBand && NavObjectBand(attr2 & 1023, y) != sNavBand) continue;
        /*
         * Any one of the fog's sprites gives the lattice its phase, on the
         * screen or not: as a map is entered the game can have all twenty
         * of them outside it until the camera first moves.
         */
        if ((fog || lattice) && !affine)
        {
            ++sStats.sprites;
            SpriteBatchFlush();
            /* hns728: Flash's clearing, ring by ring (sFogClear). */
            if (fog && sFogClear.on && sFogClear.amount > 0.0f && !sStage && !sCentred && !sBattle)
            {
                for (int ring = 0; ring < FOG_CLEAR_RINGS; ++ring)
                {
                    sFogThin = 1.0f - sFogClear.amount * (1.0f - sFogRingStrength[ring]);
                    Blend(4, effects, mode == 1);
                    ViewBase();
                    DrawFogLattice(attr2, ObjBank((unsigned)i, attr2), width, height, color256, x, y,
                                   (attr1 & 0x1000) != 0, (attr1 & 0x2000) != 0, ring);
                    SpriteBatchFlush();
                }
                sFogThin = 1.0f;
            }
            else
            {
                Blend(4, effects, mode == 1);
                ViewBase();
                DrawFogLattice(attr2, ObjBank((unsigned)i, attr2), width, height, color256, x, y,
                               (attr1 & 0x1000) != 0, (attr1 & 0x2000) != 0, -1);
            }
            if (fog) fogDrawn = true;
            else latticeDrawn = true;
            continue;
        }
        /*
         * Rain, snow, the sand swirls and the bubbles fall over the GBA's
         * 240x160 screen and wrap round its edges: copies of the screen side
         * by side carry them over the whole view, without a seam.
         */
        if (particle && !affine)
        {
            int left = x, top = y;

            while (left + (int)boxW > sClipX0) left -= 240;
            while (top + (int)boxH > sClipY0) top -= 160;
            for (int cy = top; cy < sClipY1; cy += 160)
                for (int cx = left; cx < sClipX1; cx += 240)
                    DrawObjectAt(cx, cy, attr1, attr2, ObjBank((unsigned)i, attr2), width, height, boxW, boxH,
                                 false, color256, effects, mode);
            continue;
        }
        DrawObjectAt(x, y, attr1, attr2, ObjBank((unsigned)i, attr2), width, height, boxW, boxH, affine, color256,
                     effects, mode);
    }
    SpriteBatchFlush();
    sLayerShift = layerShift;
    ViewBase();
}

/*
 * An affine backmost layer in a band of the PokéNav (the Hoenn map): the map
 * carries on around the body as it is, above it and below, at the body's
 * shift in every band - more of the sea, more of the zoomed map - drawn once.
 */
static void DrawNavBackmostAffine(unsigned bg)
{
    /* The body's shift: the whole picture's when it is one band. */
    int clipY0 = sClipY0, clipY1 = sClipY1, viewY = sViewY,
        shift = sNavBandCount > 1 ? sNavBands[1].shift : sNavBands[0].shift;

    sViewY = shift;
    sClipY0 = clipY0 + viewY - shift;
    sClipY1 = clipY1 + viewY - shift;
    if (sClipY0 < sClipY1) DrawAffineBg(bg);
    sViewY = viewY;
    sClipY0 = clipY0;
    sClipY1 = clipY1;
}

/*
 * How much lower than its band a background of the PokéNav goes: the map's
 * info window, which the GBA slides down to the help bar while the map is
 * zoomed out, keeps to the help bar here too, and rises with the window as it
 * slides up for the zoomed map.
 */
int CtrPokenavRegionMap_InfoBg(void);

static int NavLayerShift(unsigned bg)
{
    int scroll;

    if (sNavBand != &sNavSubmenu[1] || CtrPokenavRegionMap_InfoBg() != (int)bg) return 0;
    scroll = (int)(Reg(0x12 + bg * 4) & 511);
    scroll = scroll >= 256 ? 512 - scroll : 0;
    if (scroll > NAV_INFO_SLIDE) scroll = NAV_INFO_SLIDE;
    return (240 - 160 - NAV_BODY_SHIFT) * scroll / NAV_INFO_SLIDE;
}

/* Narrows the scissor of a PokéNav band to lines [top, bottom) of the screen. */
static void NavScissor(int top, int bottom)
{
    C2D_Flush();
    sNavClip0 = top > sNavBand->screenTop ? top : sNavBand->screenTop;
    sNavClip1 = bottom < sNavBand->screenBottom ? bottom : sNavBand->screenBottom;
    RestoreScissor();
}

/*
 * The circle of light of a dark cave (CtrVideo_SetFieldLight). The game opens
 * window 0 round the player line by line and leaves only the text layer and
 * the backdrop outside it; here the field keeps window 0 whole and the dark is
 * drawn over the field under the text layer instead. The 2D field draws the
 * GBA's own circle, row for row; the voxel world a soft one (VoxelFlashLight).
 */
static struct
{
    bool on;
    int x, y, radius;
    /* For the voxel light: the radius it shows, eased towards the game's,
     * the glow of Flash being used, and a frame count for the flicker. */
    float shown, burst;
    uint32_t ticks;
} sFieldLight;
/* The backdrop shown this frame, faded: what lies outside the window. */
static uint32_t sBackdropShown = 0xFF000000u;
/* The field is the voxel world this frame: its dark is VoxelFlashLight's. */
static bool sFieldVoxel;

void CtrVideo_SetFieldLight(bool on, int x, int y, int radius)
{
    if (on && (!sFieldLight.on || sFieldLight.radius < 0))
        sFieldLight.shown = (float)radius;
    else if (on && radius > sFieldLight.radius && sFieldLight.shown < radius - 6.0f)
        sFieldLight.burst = 1.0f;
    sFieldLight.on = on;
    if (!on) { sFieldLight.burst = 0.0f; return; }
    sFieldLight.x = x;
    sFieldLight.y = y;
    sFieldLight.radius = radius;
    ++sFieldLight.ticks;
    /* The game grows the circle a pixel every other frame; eased, it opens
     * smoothly instead, and catches up within a few frames once it stops. */
    sFieldLight.shown += ((float)radius - sFieldLight.shown) * 0.25f;
    if (radius > sFieldLight.shown - 0.5f && radius < sFieldLight.shown + 0.5f) sFieldLight.shown = (float)radius;
    sFieldLight.burst *= 0.955f;
}

static bool FieldLightShown(void)
{
    return sFieldLight.on && !sTransitionCompose && !sStage && !sBattle && !sCentred;
}

/*
 * The 2D dark: the GBA's own circle, made by the midpoint walk the game uses
 * (SetFlashScanlineEffectWindowBoundaries), so every row opens exactly as
 * wide as it did there - the edges [x - half, x + half) - and outside it the
 * backdrop. Rows of the same width are one rectangle each side.
 */
/* hns711: set when FieldDarkness draws, for RenderBands: the dark is
 * rectangles, no tiles, and the plane it alone was drawn in counted as empty
 * and was left out of the 3D picture - the cave lit once the map's name
 * (BG0) had gone (the user's video IMG_6211, 12-02). */
static bool sFieldDarkDrawn;

static void FieldDarkness(void)
{
    static int16_t half[256];
    static int cached = -1;
    int r = sFieldLight.radius, cx = sFieldLight.x, cy = sFieldLight.y;
    /* The strip a 3D eye leaves bare at its edge is filled when the depth
     * planes are put on the screen (BlitBands, hns710); a wider dark here
     * reached nothing (Fable 12-02 07:40). */
    int left = VIEW_LEFT, right = VIEW_RIGHT, top = VIEW_TOP, bottom = VIEW_BOTTOM;
    float ox = CTR_VIEW_X + sLayerShift, oy = CTR_VIEW_Y;
    uint32_t colour = sBackdropShown;

    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (cached != r)
    {
        int x = r, d = r, y = 0;

        for (int i = 0; i <= r; ++i) half[i] = -1;
        while (x >= y)
        {
            half[y] = (int16_t)x;
            half[x] = (int16_t)y;
            d -= (y * 2) - 1;
            y++;
            if (d < 0)
            {
                d += 2 * (x - 1);
                x--;
            }
        }
        cached = r;
    }
    ViewBase();
    Blend(5, false, false);
    sFieldDarkDrawn = true;
    if (cy - r > top)
        C2D_DrawRectSolid(ox + left, oy + top, 0, right - left, cy - r - top, colour);
    if (cy + r + 1 < bottom)
        C2D_DrawRectSolid(ox + left, oy + cy + r + 1, 0, right - left, bottom - cy - r - 1, colour);
    for (int dy = -r, next; dy <= r; dy = next)
    {
        int h = half[dy < 0 ? -dy : dy], y0 = cy + dy, y1;

        for (next = dy + 1; next <= r && half[next < 0 ? -next : next] == h; ++next) {}
        y1 = cy + next;
        if (y1 <= top || y0 >= bottom) continue;
        if (h < 0)
        {
            C2D_DrawRectSolid(ox + left, oy + y0, 0, right - left, y1 - y0, colour);
            continue;
        }
        if (cx - h > left)
            C2D_DrawRectSolid(ox + left, oy + y0, 0, cx - h - left, y1 - y0, colour);
        if (cx + h < right)
            C2D_DrawRectSolid(ox + cx + h, oy + y0, 0, right - cx - h, y1 - y0, colour);
    }
}

/*
 * A background's mosaic (BGxCNT's bit and REG_MOSAIC's BG size), drawn: the
 * Blur battle transition, Transform and the form changes' animation (a
 * battler on BG1 or BG2 going blocky, then the new one coming in). The layer
 * is drawn shrunk by the block size into the mosaic target - one pixel a
 * block - and stretched back over the scene, nearest, blended as the layer
 * would have been. The field's poison step has its own whole-screen way
 * (FieldMosaic). 1 when there is none.
 */
static unsigned FieldMosaic(void);
static bool MosaicTarget(void);
static C3D_Tex sMosaicTex;
static C3D_RenderTarget *sMosaicTarget;

static unsigned LayerMosaic(unsigned bg)
{
    unsigned n;

    if (!(Reg(8 + bg * 2) & 0x40) || !(Reg(0x4c) & 0xff) || FieldMosaic() > 1) return 1;
    n = (Reg(0x4c) & 15) + 1;
    if (((Reg(0x4c) >> 4) & 15) + 1 > n) n = ((Reg(0x4c) >> 4) & 15) + 1;
    return n;
}

static float sMosaicZoom, sMosaicOffX, sMosaicOffY;

/* Into the mosaic target, shrunk by n; the scene's target, to come back to,
 * or NULL when it can't be done there (the screen itself, on its side; a
 * picture too big for the target even shrunk). */
static C3D_RenderTarget *LayerMosaicBegin(unsigned n)
{
    C3D_RenderTarget *back = sSceneOn;

    if (back == NULL || back->frameBuf.width < back->frameBuf.height || !MosaicTarget()
     || (back->frameBuf.width + n - 1) / n > 256 || (back->frameBuf.height + n - 1) / n > 128)
        return NULL;
    C2D_Flush();
    BlendForget();
    C2D_TargetClear(sMosaicTarget, 0);
    SceneOn(sMosaicTarget);
    sMosaicZoom = sZoom;
    sMosaicOffX = sOffX;
    sMosaicOffY = sOffY;
    sZoom /= n;
    sOffX /= n;
    sOffY /= n;
    /* The band's rectangle is cut when the picture comes back (End): a
     * scissor here, in a small target, cut the layer away altogether. */
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    return back;
}

static void LayerMosaicEnd(C3D_RenderTarget *back, unsigned n, unsigned bg, bool effects)
{
    const unsigned w = (back->frameBuf.width + n - 1) / n, h = (back->frameBuf.height + n - 1) / n;
    const Tex3DS_SubTexture small = {(u16)w, (u16)h, 0, 1, w / 256.0f, 1 - h / 128.0f};

    C2D_Flush();
    C3D_FrameSplit(0);
    sZoom = sMosaicZoom;
    sOffX = sMosaicOffX;
    sOffY = sMosaicOffY;
    BlendForget();
    SceneOn(back);
    RestoreScissor();
    C2D_ViewReset();
    Blend(bg, effects, false);
    C2D_DrawImageAt((C2D_Image){&sMosaicTex, &small}, 0, 0, 0, NULL, (float)n, (float)n);
    C2D_Flush();
    BlendForget();
}

static bool TerrainDraw(unsigned bg);


static void Layers(unsigned mask)
{
    unsigned display = Reg(0), mode = display & 7;
    mask &= ~sLayerExclude;
    if (mode > 2) { Error(10, "bitmap display modes are not part of baseline"); return; }
    for (int priority = 3; priority >= 0; --priority)
    {
        /* One depth plane at a time while composing them separately. */
        if (!(sPriorityMask & (SLOT_OBJ(priority) | SLOT_BG(priority)))) continue;
        /* Priority is the depth scale: 3 stays at the screen plane. */
        sLayerShift = (sLayerOrigin + sParallax * (3 - priority)) / sShiftZoom;
        /* The dark of a cave over the field, under its text. */
        if (priority == 0 && (mask & 1) && (sPriorityMask & SLOT_BG(0)) && !sFieldVoxel && FieldLightShown())
            FieldDarkness();
        for (int bg = 3; bg >= 0 && (sPriorityMask & SLOT_BG(priority)); --bg)
        {
            if (!(mask & (1u << bg)) || !(display & (0x100u << bg)) || (Reg(8 + bg * 2) & 3) != (unsigned)priority) continue;
            if ((mode == 1 && bg == 3) || (mode == 2 && bg < 2)) continue;
            /* Only a mosaic that shows: the field sets the bit on every BG
             * (InitOverworldBgs) and leaves REG_MOSAIC at 0. */
            unsigned mosaic = LayerMosaic(bg);
            int clipY0 = sClipY0, clipY1 = sClipY1, viewY = sViewY, drop = StageLayerDrop(bg);
            bool lines = sNavBand && !(CentredLayers(CentredFillOf(sCentredScreen)) & (1u << bg));

            sViewY += drop;
            sClipY0 -= drop;
            sClipY1 -= drop;
            if (lines)
            {
                int lower = NavLayerShift(bg);

                sViewY += lower;
                sClipY0 -= lower;
                sClipY1 -= lower;
                if (sClipY0 < sNavBand->top) sClipY0 = sNavBand->top;
                if (sClipY1 > sNavBand->bottom) sClipY1 = sNavBand->bottom;
                if (sClipY0 >= sClipY1)
                {
                    sViewY = viewY;
                    sClipY0 = clipY0;
                    sClipY1 = clipY1;
                    continue;
                }
                NavScissor(sNavBand->top + sViewY, sNavBand->bottom + sViewY);
            }
            sDrawBg = (unsigned)bg;
            Blend(bg, mask & 32, false);
            /* Which stage a slow frame is in: the layer walk, the sprites or
             * the GPU. Guessing that from fps alone costs a hardware run. */
            uint64_t start = svcGetSystemTick();
            float shift = sLayerShift;
            uint32_t tilesBefore = sStats.tiles;
            if (sFieldUi && bg == 0 && !sFieldBanner) sLayerShift += CTR_FIELD_UI_SHIFT / sShiftZoom;
            /*
             * The map name pop-up slides in by scrolling BG0 down (VOFS 40..0)
             * with its window in the map's top rows. A 32-row map wraps those
             * rows round to lines 216 and on, past the GBA's 160 but inside the
             * 3DS's 240, where the pop-up showed at the bottom first. Lines the
             * GBA could never show, and that only carry the map's top round
             * again, stay empty.
             */
            if (sFieldUi && bg == 0 && !sFieldBanner && !sBattle && !(Reg(8) & 0x8000))
            {
                int vofs = (int)(Reg(0x12) & 255);

                if (vofs > 0 && vofs <= 96 && sClipY1 > 256 - vofs) sClipY1 = 256 - vofs;
                /* Scrolled the other way (a phone call's box sliding in from
                 * below), the map's bottom rows come round above line 0 -
                 * empty on the GBA, the message box's rows here. */
                else if (vofs >= 160 && sClipY0 < 256 - vofs) sClipY0 = 256 - vofs;
            }
            /* The blender's message box is the battle's panel (DrawBlenderBox):
             * BG0 down to its frame's first line only. */
            int blenderClipY1 = sClipY1;

            if (bg == 0 && sClipY1 > 112 && BlenderBoxShown()) sClipY1 = 112;
            C3D_RenderTarget *mosaicBack = mosaic > 1 ? LayerMosaicBegin(mosaic) : NULL;
            if (mosaicBack) Blend(bg, mask & 32, false);
            if (((mode == 1 && bg == 2) || mode == 2) && sNavBand && !lines) DrawNavBackmostAffine(bg);
            else if ((mode == 1 && bg == 2) || mode == 2) DrawAffineBg(bg);
            else if (sBattle && (bg == 0 || (BattleBoxLayers() & (1u << bg)))) DrawBattleTextLayer(bg);
            else if (sFieldUi && bg == 0 && !sFieldBanner && FieldCornerMenuDraw(bg))
                ;
            else if (TerrainDraw(bg))
                ;
            else if (!DrawTransitionBgTex(bg) && !DrawLineBg(bg) && !DrawFieldBgTex(bg) && !DrawStageBgTex(bg)
                     && !DrawBandBgTex(bg))
                DrawTextBg(bg);
            if (mosaicBack) LayerMosaicEnd(mosaicBack, mosaic, bg, mask & 32);
            sDrawBg = 4;
            sClipY1 = blenderClipY1;
            sBgDrawn[bg] += sStats.tiles - tilesBefore;
            sLayerShift = shift;
            sViewY = viewY;
            sClipY0 = clipY0;
            sClipY1 = clipY1;
            if (lines) NavScissor(sNavBand->screenTop, sNavBand->screenBottom);
            sBgTicks += svcGetSystemTick() - start;
        }
        if ((mask & 16) && (display & 0x1000) && (sPriorityMask & SLOT_OBJ(priority)))
        {
            uint64_t start = svcGetSystemTick();
            DrawObjects(priority, mask & 32);
            sObjTicks += svcGetSystemTick() - start;
        }
        /* hns727: the fog over every field layer and sprite, on the top
         * layer's plane, under BG0 (sFogOverAll). */
        if (priority == 1 && sFogOverAll && !sStage && !sCentred && !sBattle && !sTransitionCompose
            && (mask & 16) && (display & 0x1000))
        {
            sFogLatePass = true;
            for (unsigned fogPriority = 0; fogPriority < 4; ++fogPriority)
                DrawObjects(fogPriority, mask & 32);
            sFogLatePass = false;
        }
    }
}

/*
 * A window edge is an 8-bit field, so 255 is the largest value the game can
 * write. On a 240x160 screen that already meant "past the edge"; on this
 * viewport it has to keep meaning the edge of the screen, or everything beyond
 * x=255 falls outside every window. The overworld sets WIN0H=0x00FF with
 * WININ showing all layers and WINOUT showing only the empty text layer, which
 * is exactly the black band on the right of the map.
 *
 * A window whose first edge is also saturated is empty on hardware (WIN1H is
 * set to 0xFFFF for that purpose) and stays empty here.
 *
 * A wide unit's WIN_RANGE says what each edge passes 255 by (`over`, left in
 * bits 8-15, right in 0-7; gba/io_reg.h): such an edge is exact, 384 being
 * 384 and not the edge of the screen.
 */
static int WindowEdge(unsigned limits, unsigned over, bool last, unsigned extent)
{
    unsigned first = (limits >> 8) + (over >> 8), end = (limits & 255) + (over & 255);

    if (last)
        return (end == 255 && first < 255) ? (int)extent : (int)Min(end, extent);
    return (int)Min(first, extent);
}

/* What window w's edges pass 255 by, while WINxH still holds the value
 * SetGpuReg wrote with it (gpu_regs.c; the offsets are gba/io_reg.h's). */
static unsigned WindowOver(unsigned w, unsigned across)
{
    if (Reg(0x5a + 2 * w) != across) return 0;
    return Reg(0x56 + 2 * w);
}

/*
 * One axis of a window, in GBA coordinates. A stage keeps the GBA's own
 * reading of the registers (an end past the screen, or before the start, means
 * the screen edge), and a window that reaches an edge of the GBA screen reaches
 * the edge of the stage: that is what the game meant by it, and the letterbox
 * of the intro would otherwise leave its margins outside every window.
 */
/*
 * The battle intro opens its scene through window 0: a band across the whole
 * screen, with nothing shown outside it, growing from the middle line to the
 * full height. That is a curtain over the whole picture, so on the battle
 * screen it keeps the picture's proportions like the stage's letterbox does;
 * any other battle window (a spotlight, a move's band around a battler) marks
 * a place in the scene and stays 1:1.
 */
/* The intro's curtain by the registers alone, at any zoom. */
static bool CurtainRegs(void)
{
    unsigned across = Reg(0x40);

    return sBattle && (Reg(0) & 0x2000) && !(Reg(0x4a) & 63) && (across >> 8) == 0 && (across & 255) >= 240;
}

static bool BattleCurtain(void)
{
    unsigned across = Reg(0x40);

    return sBattle && sZoom == 1.0f && (Reg(0) & 0x2000) && !(Reg(0x4a) & 63)
        && (across >> 8) == 0 && (across & 255) >= 240;
}

/*
 * A link battle's VS screen and its opening (BattleIntroSlideLink): window 0
 * a band across the screen growing from the middle line, as the intro's
 * curtain is, but with the two players' boxes (BG1, BG2) shown outside it
 * and not nothing, and the scene through the VS letters (the OBJ window).
 * The boxes and the letters are places in the picture, so it is composed
 * through the windows as the GBA has it, not covered (CurtainCover). What
 * this screen draws past the windows is not for it until the band is there:
 * the strip above the picture and the ground beside the text box came up
 * along the top and the bottom of the black screen the moment it began to
 * open (hardware, 2026-11-18). `bottom`, if asked for: the line the band
 * ends before.
 */
static bool LinkCurtainRegs(int *bottom)
{
    unsigned across = Reg(0x40), out = Reg(0x4a) & 63, v = Reg(0x44), first = v >> 8, last = v & 255;

    if (!sBattle || !(Reg(0) & 0x2000) || (across >> 8) != 0 || (across & 255) < 240) return false;
    /* Nothing outside is the intro's own curtain (CurtainRegs); the terrain
     * or the text box outside is a battle under way. */
    if (!out || (out & 9)) return false;
    if (last > 160 || first > last) last = 160;
    if (bottom) *bottom = (int)last;
    return true;
}

static void WindowSpan(unsigned limits, unsigned over, bool vertical, int *first, int *last)
{
    bool gba = sStage || sBattle || sTransitionCompose;
    unsigned extent = gba ? (vertical ? 160u : 240u)
                          : (vertical ? (unsigned)CTR_GAME_HEIGHT : (unsigned)CTR_GAME_WIDTH);

    if (gba) over = 0;
    *first = WindowEdge(limits, over, false, extent);
    *last = WindowEdge(limits, over, true, extent);
    /*
     * A left edge past the right one wraps round the line on the GBA: that is
     * how a window starts left of the screen. The label of the starter on the
     * left (starter_choose.c, its column 0 less 4 pixels) is WIN0H 252..108,
     * which on a centred screen is -4..108, just into the margin.
     */
    if (sCentred && !vertical && *first > *last) *first -= 256;
    /* The trade's tall picture: a window from the GBA screen's first line
     * is one from the top of everything (the white column of the crossing). */
    if (TallPicture() && vertical && *first == 0 && *last > 0) *first = VIEW_TOP;
    if (!gba) return;
    if ((limits & 255) > extent || (limits >> 8) > (limits & 255)) *last = (int)extent;
    /* A transition is composed as the GBA picture, margins added after; a
     * magnified stage is the GBA picture alone (RenderEye), its windows - the
     * cutscenes' black bars, the descent's ray of light - the GBA's own. */
    if (*first >= *last || sTransitionCompose || sStageZoomed) return;
#ifdef POKEMON_HNS
    /*
     * The intro's curtain is not drawn through the windows: the scene is
     * composed whole - the strip above the picture and the ground under the
     * box with it - and the curtain laid over the finished screen
     * (CurtainCover), so it opens over all of it at once.
     */
    if (vertical && CurtainRegs())
    {
        *first = VIEW_TOP;
        *last = VIEW_BOTTOM;
        return;
    }
#endif
    if (vertical && sBattle && !BattleCurtain())
    {
        if (*first == 0) *first = VIEW_TOP;
        if (*last >= (int)extent) *last = VIEW_BOTTOM;
        return;
    }
    if (vertical)
    {
        /*
         * Vertically the stage keeps the picture's proportions: the intro's
         * cinematic bars close in to 32 lines of 160, and on a 240-line screen
         * that has to be 48 lines of 240, or the scene between them is a thin
         * strip in the middle of a black screen.
         */
        *first = VIEW_TOP + *first * (VIEW_BOTTOM - VIEW_TOP) / (int)extent;
        *last = VIEW_TOP + *last * (VIEW_BOTTOM - VIEW_TOP) / (int)extent;
        return;
    }
    if (*first == 0) *first = VIEW_LEFT;
    if (*last >= (int)extent) *last = VIEW_RIGHT;
}

/*
 * The window edges an HBlank DMA writes line by line (CtrVideo_SetLineWindow):
 * WIN0H, or WIN0H and WIN1H, for each of the picture's 160 lines. The PokéNav
 * lights its chosen option with one, and its condition graph is a polygon
 * drawn as two of them. Only the PokéNav's screens use them here (LineWindows):
 * the frame is composed in bands of lines whose windows are the same, each
 * band partitioned as a frame with fixed windows is.
 */
static struct
{
    unsigned windows;
    uint16_t across[2][160];
} sLineWindows;

/* The band being composed: its lines, and the line-driven windows' edges there. */
static struct
{
    bool on;
    int top, bottom;
    uint16_t across[2];
} sLineBand;

/*
 * A text background in a band of line windows (Compose): the picture's part
 * of the cell from the layer texture, and the margins as a centred screen
 * fills them. A band is a line or two tall, so walking its tiles would cost
 * far more than the quad.
 */
/*
 * A battle transition's own layer (BG0: the big Poké Ball, a team's emblem)
 * in a band of its lines, from the layer texture the field's frame keeps for
 * BG0 anyway (LayersPrepare). The picture waves line by line as it fades in,
 * and a circle of window closes over it line by line: 160 bands a frame, each
 * a row of tiles walked again - 11 ms a frame on an Old 3DS (hns613's log),
 * 43 fps at a trainer's battle start. A band is one piece of the texture.
 */
static bool DrawTransitionBgTex(unsigned bg)
{
    if (!sTransitionCompose || bg != 0 || !LayerDrawable(bg)) return false;
    /* Batched, the view is set once a half (TransitionCompose): setting it
     * again would end the batch, a draw call a band. */
    if (!sTransitionQuads) ViewBase();
    DrawLayerRect(bg, 0, 240, 0, 160, 0, 0, 1, 1, false, 0, 0);
    return true;
}

static bool DrawBandBgTex(unsigned bg)
{
    const CentredFill *fill = CentredFillOf(sCentredScreen);

    if (!sLineBand.on || !LayerDrawable(bg)) return false;
    ViewBase();
    if (sNavBand && (CentredLayers(fill) & (1u << bg)))
        DrawNavBackmost(bg, true);
    else
        DrawLayerRect(bg, 0, 240, 0, 160, 0, 0, 1, 1, false, 0, 0);
    if (!sNavBand && (CentredLayers(fill) & (1u << bg))) DrawCentredMargins(bg, fill, -64, 64);
    return true;
}

void CtrVideo_SetLineWindow(const uint16_t *values, unsigned lines, bool both)
{
    sLineWindows.windows = values ? (both ? 3u : 1u) : 0u;
    if (!values) return;
    for (unsigned y = 0; y < 160; ++y)
    {
        sLineWindows.across[0][y] = y < lines ? values[both ? y * 2 : y] : 0;
        sLineWindows.across[1][y] = y < lines && both ? values[y * 2 + 1] : 0;
    }
}

static bool LineWindows(void)
{
    return sLineWindows.windows && sCentredScreen == CTR_CENTRED_POKENAV && (Reg(0) & 0x6000);
}

/* Window w's rectangle in this band, empty when x0 >= x1 or y0 >= y1. */
static void WindowRect(unsigned w, int *x0, int *x1, int *y0, int *y1)
{
    unsigned across = Reg(0x40 + 2 * w), over = WindowOver(w, across);

    if (sLineBand.on && (sLineWindows.windows & (1u << w))) across = sLineBand.across[w], over = 0;
    /* The cave's circle is drawn as such (FieldDarkness): window 0 stays whole. */
    if (w == 0 && FieldLightShown()) across = 0x00FF, over = 0;
    WindowSpan(across, over, false, x0, x1);
    WindowSpan(Reg(0x44 + 2 * w), 0, true, y0, y1);
    if (sLineBand.on)
    {
        if (*y0 < sLineBand.top) *y0 = sLineBand.top;
        if (*y1 > sLineBand.bottom) *y1 = sLineBand.bottom;
    }
}

/*
 * A window whose left edge is past its right one runs to the end of the line
 * and starts again at the left edge, up to the right one, on the GBA. The
 * clockwise wipe (the caves' transition) blacks its last quarter that way -
 * from the middle of the line round to the wipe's edge at the left - and
 * read as "to the end of the line" alone, the top left of the field stood
 * untouched for a third of a second after the wipe (hns620). Only a
 * transition's picture reads windows so; where the second part ends.
 */
static bool WindowWraps(unsigned w, int *end)
{
    unsigned across;

    if (!sTransitionCompose) return false;
    across = Reg(0x40 + 2 * w);
    if ((across >> 8) <= (across & 255) || !(across & 255)) return false;
    *end = (int)Min(across & 255, 240);
    return true;
}

static bool Inside(int px, int py, unsigned w)
{
    int x0, x1, y0, y1, wrapEnd;

    WindowRect(w, &x0, &x1, &y0, &y1);
    if (WindowWraps(w, &wrapEnd) && y0 < y1 && py >= y0 && py < y1 && px >= 0 && px < wrapEnd) return true;
    /* Same reading of an empty window as the partition uses. */
    return x0 < x1 && y0 < y1 && px >= x0 && px < x1 && py >= y0 && py < y1;
}

/*
 * The rectangles lines [top, bottom) split into by the windows, each with the
 * layer mask it shows: WIN0 > WIN1 > outside. At most 5 x 5 of them.
 */
#define WINDOW_RECTS 35
static unsigned WindowPartition(int top, int bottom, int rects[WINDOW_RECTS][4],
                                unsigned masks[WINDOW_RECTS])
{
    unsigned display = Reg(0), count = 0;
    /* Window rectangles are GBA coordinates; the partition covers the whole
     * viewport so the margins keep the "outside" mask. */
    bool gba = sNavBand || sTransitionCompose;
    int xs[8] = {gba ? 0 : VIEW_LEFT, gba ? 240 : VIEW_RIGHT};
    int ys[6] = {top, bottom};
    unsigned nx = 2, ny = 2;
    int wrapEnd;
    for (unsigned w = 0; w < 2; ++w)
        if (display & (0x2000u << w))
        {
            int x0, x1, y0, y1;

            WindowRect(w, &x0, &x1, &y0, &y1);
            if (y0 < top) y0 = top;
            if (y1 > bottom) y1 = bottom;
            if (sTransitionCompose)
            {
                if (x0 < xs[0]) x0 = xs[0];
                if (x1 > xs[1]) x1 = xs[1];
            }

            /*
             * A window left enabled with both edges past the screen is how the
             * game turns one off: the overworld runs with WIN1H = 0xFFFF all
             * the time. It covers nothing, so its edges must not cut the
             * frame. Cutting there split every overworld frame in two at
             * x=255 - the end of the GBA's addressable width, which is exactly
             * where the seam showed - and walked every layer twice to do it.
             */
            if (y0 < y1 && WindowWraps(w, &wrapEnd))
            {
                /* Its second part, from the left edge: one more cut. */
                xs[nx++] = wrapEnd;
                if (x0 >= x1)
                {
                    ys[ny++] = y0;
                    ys[ny++] = y1;
                }
            }
            if (x0 >= x1 || y0 >= y1) continue;
            xs[nx++] = x0;
            xs[nx++] = x1;
            ys[ny++] = y0;
            ys[ny++] = y1;
        }
    for (unsigned i = 0; i < nx; ++i) for (unsigned j = i + 1; j < nx; ++j)
        if (xs[j] < xs[i]) { int t=xs[j]; xs[j]=xs[i]; xs[i]=t; }
    for (unsigned i = 0; i < ny; ++i) for (unsigned j = i + 1; j < ny; ++j)
        if (ys[j] < ys[i]) { int t=ys[j]; ys[j]=ys[i]; ys[i]=t; }
    for (unsigned y = 0; y + 1 < ny; ++y) for (unsigned x = 0; x + 1 < nx; ++x)
    {
        if (xs[x] == xs[x+1] || ys[y] == ys[y+1]) continue;
        /* Outside every window: WINOUT once any window is on, the OBJ
         * window too (a stat change after the bag has only that one). */
        unsigned mask = (display & 0xE000) ? Reg(0x4a) & 63 : 63;
        for (int w = 1; w >= 0; --w)
            if ((display & (0x2000u << w)) && Inside(xs[x], ys[y], (unsigned)w))
                mask = (Reg(0x48) >> (8*w)) & 63;
        rects[count][0] = xs[x];
        rects[count][1] = ys[y];
        rects[count][2] = xs[x+1];
        rects[count][3] = ys[y+1];
        masks[count++] = mask;
    }
    return count;
}

/* Layers a transition's band composes through its windows (TransitionCompose). */
static unsigned sTransitionLayers;

/*
 * The OBJ window (DISPCNT bit 15): where a sprite in window mode (OAM mode 2)
 * has an opaque pixel, and neither window 0 nor 1 is, the layers shown are
 * WINOUT's upper byte instead of its lower. The battle keeps it on throughout
 * with no such sprite, so it changes nothing, until a stat change
 * (StatsChangeAnimation_Step1, src/battle_anim_utility_funcs.c): an invisible
 * copy of the Pokemon in window mode, and BG1 - the rising or falling
 * pattern - shown only through it, blended over the Pokemon.
 *
 * Per pixel is not what the window rectangles (WindowPartition) can cut, so
 * the layers the window adds are composed once a frame, at 1:1, into a small
 * surface of their own over the window's sprites as a mask (ObjWindowCompose),
 * and that surface is drawn where the outside of the windows is, after that
 * rectangle's own layers (ObjWindowDraw). It exists, and the frame pays for
 * it, only while a window sprite is on screen: a stat change, about a second.
 * The layers drawn over the mask go on top of that rectangle - the stat
 * pattern at priority 0 is; a window taking layers away is not reproduced.
 */
#define OBJWIN_SIZE 128
/* The link battle's VS letters, two 64x64 sprites at double size moving
 * apart, are a window wider than that (they were cut off): 256 KB of VRAM
 * then, for the second they last. */
#define OBJWIN_SIZE_LARGE 256
/* Wider still: the letters spread across the battle's wide view (336
 * pixels), past 256, and their right-hand part was cut off - black where
 * the scene shows through the S beside the right-hand card (hardware video,
 * 2026-11-18; "OBJ window larger than its surface" in every link battle's
 * log). 512 by 256, 512 KB, for the second the letters are up. */
#define OBJWIN_WIDE 512
static C3D_Tex sObjWinTex;
static C3D_RenderTarget *sObjWinTarget;
static bool sObjWinWanted, sObjWinFailed;
static uint32_t sObjWinUsedFrame, sObjWinFailFrame;
/* The side the window's box needed last frame, and when a surface that
 * large could not be made. */
static int sObjWinNeed, sObjWinNeedW;
static uint32_t sObjWinLargeFailFrame;
static bool sObjWinLargeFailed;
/* This frame's: its box in GBA pixels and the layers it adds. */
static struct { bool ready; int x0, y0, x1, y1; unsigned layers; } sObjWin;
/*
 * The 3D battle's: the window's layers left out of the scenery, to be drawn
 * in the slot of the sprite group under them instead (SlotsCompose). A stat
 * change's pattern is on its Pokemon and blends with it; in the scenery it
 * was a background in front of the sprites that blends, which can only be
 * composed whole - per eye over the voxel world, 15 ms of drawing for the
 * second it lasts, or flat in the 2D battle, the Pokemon losing its depth.
 */
static bool sObjWinSlotted;
/* Drawing it over an eye's picture, at its group's displacement (ObjWindowEye). */
static bool sObjWinEye;
static float sObjWinEyeShift;

/* Outside the frame, like the battle's other surfaces (SlotsPrepare). */
static void ObjWindowRelease(void)
{
    if (sObjWinTarget) { ClearWhenMadeForget(sObjWinTarget); C3D_RenderTargetDelete(sObjWinTarget); }
    if (sObjWinTex.data) C3D_TexDelete(&sObjWinTex);
    sObjWinTarget = NULL;
    memset(&sObjWinTex, 0, sizeof(sObjWinTex));
}

static void ObjWindowPrepare(void)
{
    bool wanted = sObjWinWanted;
    bool large = sObjWinNeed > OBJWIN_SIZE
              && !(sObjWinLargeFailed && sStats.frames - sObjWinLargeFailFrame < LAYER_RETRY_FRAMES);
    bool wide = large && sObjWinNeedW > OBJWIN_SIZE_LARGE;

    sObjWinWanted = false;
    if (!wanted) sObjWinNeed = sObjWinNeedW = 0;
    if (wanted) sObjWinUsedFrame = sStats.frames;
    else if (sObjWinTarget && (sTransitionRequested || sVramAsked
                               || sStats.frames - sObjWinUsedFrame > LAYER_IDLE_FRAMES))
        ObjWindowRelease();
    /* Too small for the window now on screen: made again, larger. */
    if (wanted && sObjWinTarget && ((large && sObjWinTex.width < OBJWIN_SIZE_LARGE)
                                    || (wide && sObjWinTex.width < OBJWIN_WIDE)))
        ObjWindowRelease();
    if (!wanted || sObjWinTarget || (sObjWinFailed && sStats.frames - sObjWinFailFrame < LAYER_RETRY_FRAMES))
        return;
    /* RGBA8: the mask's count needs more than one bit of alpha. 64 KB of
     * VRAM; a Pokemon's 64x64 fits the half size too. */
    /* Wide first, if that is what is needed, then square sizes down. */
    if (wide)
    {
        if (C3D_TexInitVRAM(&sObjWinTex, OBJWIN_WIDE, OBJWIN_SIZE_LARGE, GPU_RGBA8)
            && (sObjWinTarget = C3D_RenderTargetCreateFromTex(&sObjWinTex, GPU_TEXFACE_2D, 0, -1)))
            ClearWhenMade(sObjWinTarget);
        else
            ObjWindowRelease();
    }
    for (unsigned size = large ? OBJWIN_SIZE_LARGE : OBJWIN_SIZE; size >= OBJWIN_SIZE / 2 && !sObjWinTarget;
         size /= 2)
    {
        if (C3D_TexInitVRAM(&sObjWinTex, size, size, GPU_RGBA8)
            && (sObjWinTarget = C3D_RenderTargetCreateFromTex(&sObjWinTex, GPU_TEXFACE_2D, 0, -1)))
        {
            ClearWhenMade(sObjWinTarget);
            break;
        }
        ObjWindowRelease();
    }
    sObjWinFailed = sObjWinTarget == NULL;
    if (large && (!sObjWinTarget || sObjWinTex.width < OBJWIN_SIZE_LARGE))
    {
        sObjWinLargeFailed = true;
        sObjWinLargeFailFrame = sStats.frames;
    }
    else if (large)
        sObjWinLargeFailed = false;
    if (sObjWinTarget)
    {
        /* Drawn at the scene's whole-number zoom: every texel a block. */
        C3D_TexSetFilter(&sObjWinTex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&sObjWinTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    }
    else
        sObjWinFailFrame = sStats.frames;
    CtrLog_Write(sObjWinTarget ? CTR_LOG_VIDEO : CTR_LOG_ERROR, "VIDEO: OBJ window surface %s, %ux%u texels (VRAM free=%lu)",
                 sObjWinTarget ? "made" : "not made", sObjWinTarget ? (unsigned)sObjWinTex.width : 0u,
                 sObjWinTarget ? (unsigned)sObjWinTex.height : 0u, (unsigned long)vramSpaceFree());
}

/* The box of the window's sprites, in GBA pixels; false if there is none. */
static bool ObjWindowBounds(int *x0, int *y0, int *x1, int *y1)
{
    static const uint8_t dimensions[3][4][2] = {
        {{8,8},{16,16},{32,32},{64,64}},
        {{16,8},{32,8},{32,16},{64,32}},
        {{8,16},{8,32},{16,32},{32,64}}
    };
    bool any = false;

    for (unsigned i = 0; i < 128; ++i)
    {
        unsigned attr0 = sMemory.oam[i * 4], attr1 = sMemory.oam[i * 4 + 1];
        unsigned shape = attr0 >> 14;
        bool affine = (attr0 & 0x100) != 0, twice = affine && (attr0 & 0x200);
        int x, y, w, h;

        if (((attr0 >> 10) & 3) != 2 || (!affine && (attr0 & 0x200)) || shape == 3) continue;
        w = dimensions[shape][attr1 >> 14][0] << twice;
        h = dimensions[shape][attr1 >> 14][1] << twice;
        /* The GBA's reading, as DrawObjects has it for these screens. */
        x = (int)(attr1 & 511);
        y = (int)(attr0 & 255);
        if (x + w > 512) x -= 512;
        if (y + h > 256) y -= 256;
        if (!any || x < *x0) *x0 = x;
        if (!any || y < *y0) *y0 = y;
        if (!any || x + w > *x1) *x1 = x + w;
        if (!any || y + h > *y1) *y1 = y + h;
        any = true;
    }
    return any;
}

/*
 * In the frame, before anything is composed (CtrVideo_Present): the layers
 * the OBJ window adds, over its sprites as a mask, into its surface. Only on
 * the screens that keep the GBA's geometry, where the window is used.
 */
static void ObjWindowCompose(void)
{
    unsigned display = Reg(0), out = Reg(0x4a) & 63, in = (Reg(0x4a) >> 8) & 63;
    /* Not the battle's text box: it is composed apart (DrawBattleTextLayer). */
    unsigned layers = in & ~out & (display >> 8) & (sBattle ? 14u : 15u);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, size;

    sObjWin.ready = false;
    if (!sBattle && !sStage) return;
    /* A link battle's VS screen: its letters become the window's sprites as
     * it opens (BattleIntroSlideLink), and the surface is made the frame
     * after it is first wanted - a frame with no letters at all, just as
     * they began to grow. Wanted from the VS screen on, at the size they
     * need. */
    if (LinkCurtainRegs(NULL))
    {
        sObjWinWanted = true;
        if (sObjWinNeed <= OBJWIN_SIZE) sObjWinNeed = OBJWIN_SIZE_LARGE;
        if (sObjWinNeedW <= OBJWIN_SIZE_LARGE) sObjWinNeedW = OBJWIN_WIDE;
    }
    if ((display & 0x9000) != 0x9000 || (display & 7) > 2 || !layers) return;
    if (!ObjWindowBounds(&x0, &y0, &x1, &y1)) return;
    /* Only what can be on screen: the VS letters end sliding off it as they
     * grow, a box far wider than any surface. */
    if (x0 < VIEW_LEFT) x0 = VIEW_LEFT;
    if (y0 < VIEW_TOP) y0 = VIEW_TOP;
    if (x1 > VIEW_RIGHT) x1 = VIEW_RIGHT;
    if (y1 > VIEW_BOTTOM) y1 = VIEW_BOTTOM;
    if (x0 >= x1 || y0 >= y1) return;
    if (out & 31 & ~in) Error(12, "OBJ window hiding layers not supported");
    sObjWinWanted = true;
    if (x1 - x0 > y1 - y0 ? x1 - x0 > sObjWinNeed : y1 - y0 > sObjWinNeed)
        sObjWinNeed = x1 - x0 > y1 - y0 ? x1 - x0 : y1 - y0;
    if (x1 - x0 > sObjWinNeedW) sObjWinNeedW = x1 - x0;
    if (!sObjWinTarget) return;
    size = (int)sObjWinTex.height;
    if (x1 - x0 > (int)sObjWinTex.width || y1 - y0 > size)
    {
        Error(13, "OBJ window larger than its surface");
        if (x1 - x0 > (int)sObjWinTex.width) x1 = x0 + (int)sObjWinTex.width;
        if (y1 - y0 > size) y1 = y0 + size;
    }

    float zoom = sZoom, offX = sOffX, offY = sOffY, origin = sLayerOrigin, parallax = sParallax;
    float shift = sLayerShift, fade = sPaletteFade;
    int viewX = sViewX, viewY = sViewY, targetW = sTargetW, targetH = sTargetH, surfaceH = sSurfaceH;
    unsigned exclude = sLayerExclude, priorities = sPriorityMask;
    bool depth = sSpriteDepth, objMask = sObjMaskOn;

    /* GBA (x0, y0) at the surface's corner, at 1:1, flat. */
    sZoom = 1.0f;
    sOffX = sOffY = 0.0f;
    sViewX = -x0;
    sViewY = -y0;
    sTargetW = x1 - x0;
    sTargetH = y1 - y0;
    sSurfaceH = size;
    sLayerOrigin = sParallax = sLayerShift = 0.0f;
    sPaletteFade = 0.0f;
    sLayerExclude = 0;
    sPriorityMask = SLOTS_ALL;
    sSpriteDepth = sObjMaskOn = false;
    ClipToView();

    ColourClear(sObjWinTarget, 0);
    BlendForget();
    SceneOn(sObjWinTarget);
    C2D_ViewReset();
    sObjWinPass = OBJWIN_MASK;
    for (int priority = 3; priority >= 0; --priority)
        DrawObjects((unsigned)priority, false);
    C2D_Flush();
    BlendForget();
    sObjWinPass = OBJWIN_LAYERS;
    /* Without the effect bit: the blend is the surface's (Blend). */
    Layers(layers);
    C2D_Flush();
    sObjWinPass = OBJWIN_NONE;
    BlendForget();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    /* Rendering to a texture and then sampling it needs a command split. */
    C3D_FrameSplit(0);

    sZoom = zoom;
    sOffX = offX;
    sOffY = offY;
    sViewX = viewX;
    sViewY = viewY;
    sTargetW = targetW;
    sTargetH = targetH;
    sSurfaceH = surfaceH;
    sLayerOrigin = origin;
    sParallax = parallax;
    sLayerShift = shift;
    sPaletteFade = fade;
    sLayerExclude = exclude;
    sPriorityMask = priorities;
    sSpriteDepth = depth;
    sObjMaskOn = objMask;
    ClipToView();

    sObjWin.ready = true;
    sObjWin.x0 = x0;
    sObjWin.y0 = y0;
    sObjWin.x1 = x1;
    sObjWin.y1 = y1;
    sObjWin.layers = layers;
}

/*
 * The OBJ window's surface over [x0, x1) x [y0, y1), a rectangle of the
 * outside of windows 0 and 1, already scissored: drawn as its frontmost layer
 * would be, with that layer's blend and depth.
 */
static void ObjWindowDraw(int x0, int y0, int x1, int y1)
{
    unsigned layers = sObjWin.layers & (sObjWinEye ? ~0u : ~sLayerExclude), bg = 0, priority = 4;
    float shift = sLayerShift;

    if (sObjWinSlotted && !sObjWinEye) return;

    if (x0 < sObjWin.x0) x0 = sObjWin.x0;
    if (y0 < sObjWin.y0) y0 = sObjWin.y0;
    if (x1 > sObjWin.x1) x1 = sObjWin.x1;
    if (y1 > sObjWin.y1) y1 = sObjWin.y1;
    if (x0 >= x1 || y0 >= y1) return;
    for (unsigned b = 0; b < 4; ++b)
        if ((layers & (1u << b)) && (Reg(8 + b * 2) & 3) < priority)
        {
            priority = Reg(8 + b * 2) & 3;
            bg = b;
        }
    if (priority > 3 || !(sPriorityMask & SLOT_BG(priority))) return;

    int w = sObjWin.x1 - sObjWin.x0, h = sObjWin.y1 - sObjWin.y0;
    float texW = (float)sObjWinTex.width, texH = (float)sObjWinTex.height;
    const Tex3DS_SubTexture cut = {(u16)w, (u16)h, 0.0f, 1.0f, w / texW, 1.0f - h / texH};

    Blend(bg, ((Reg(0x4a) >> 8) & 32) != 0, false);
    /* Only where the window's mask and a layer's pixel both are. */
    C3D_AlphaTest(true, GPU_GREATER, 0xc0);
    ViewBase();
    /* Over an eye, displaced like the group the window is over (ObjWindowEye). */
    sLayerShift = sObjWinEye ? sObjWinEyeShift : (sLayerOrigin + sParallax * (3 - (int)priority)) / sShiftZoom;
    C2D_DrawImageAt((C2D_Image){&sObjWinTex, &cut}, sObjWin.x0 + CTR_VIEW_X + sLayerShift,
                    sObjWin.y0 + CTR_VIEW_Y, 0, &sTint, 1, 1);
    C2D_Flush();
    BlendForget();
    sLayerShift = shift;
    /* A background in front of the sprites (RenderBattleStereo). */
    if (!sObjWinEye) sBgDrawn[bg] += 1;
}

/*
 * The OBJ window's layers over an eye's picture, after the sprites' groups:
 * at the displacement of the group its box is in, blended with what is
 * there as on the GBA, and at the screen's zoom with the window's own
 * nearest filtering - inside the group's slot they came out smoothed, the
 * slot being composed at twice the size and drawn down bilinearly.
 */
static void ObjWindowEye(C3D_RenderTarget *picture, int centre)
{
    unsigned priorities = sPriorityMask, exclude = sLayerExclude;

    SceneOn(picture);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    sPriorityMask = SLOTS_ALL;
    sLayerExclude = 0;
    sObjWinEye = true;
    sObjWinEyeShift = BattleSpriteShift(centre) / sZoom;
    ObjWindowDraw(sObjWin.x0, sObjWin.y0, sObjWin.x1, sObjWin.y1);
    sObjWinEye = false;
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    sPriorityMask = priorities;
    sLayerExclude = exclude;
}

static void ComposeBand(int top, int bottom)
{
    int rects[WINDOW_RECTS][4];
    unsigned masks[WINDOW_RECTS];
    unsigned count = WindowPartition(top, bottom, rects, masks);
    /* What the pass composes into: the view, or less (RenderBands' box). */
    int clipX0 = sClipX0, clipY0 = sClipY0, clipX1 = sClipX1, clipY1 = sClipY1;

    /* Each rectangle has a uniform mask. GPU scissor clips transformed primitives. */
    for (unsigned i = 0; i < count; ++i)
    {
        unsigned mask = sTransitionCompose ? masks[i] & sTransitionLayers : masks[i];
        int x0 = rects[i][0] > clipX0 ? rects[i][0] : clipX0, x1 = rects[i][2] < clipX1 ? rects[i][2] : clipX1;
        int y0 = rects[i][1] > clipY0 ? rects[i][1] : clipY0, y1 = rects[i][3] < clipY1 ? rects[i][3] : clipY1;

        if (sTransitionCompose && !(mask & 17u)) continue;
        if (x0 >= x1 || y0 >= y1) continue;
        /* A transition's layer from its texture clips itself (hns615). */
        if (!(sTransitionCompose && sTransitionQuads))
        {
            C2D_Flush();
            Scissor(x0, y0, x1, y1);
            sScissored = true;
        }
        sClipX0 = x0; sClipX1 = x1;
        sClipY0 = y0; sClipY1 = y1;
        Layers(mask);
        /* The OBJ window opens only where windows 0 and 1 are not. */
        if (sObjWin.ready && !sTransitionCompose && !sNavBand
            && !((Reg(0) & 0x2000) && Inside(x0, y0, 0)) && !((Reg(0) & 0x4000) && Inside(x0, y0, 1)))
            ObjWindowDraw(x0, y0, x1, y1);
    }
    sClipX0 = clipX0; sClipY0 = clipY0;
    sClipX1 = clipX1; sClipY1 = clipY1;
}

static void Compose(void)
{
    unsigned display = Reg(0);
    /* A band of the PokéNav composes only its part of the screen. */
    int top = sNavBand ? sClipY0 : VIEW_TOP, bottom = sNavBand ? sClipY1 : VIEW_BOTTOM;
    int first = top > 0 ? top : 0, end = bottom < 160 ? bottom : 160;

    /* No window at all. With only the OBJ window on - a stat change after
     * the bag or party menu, which leave windows 0 and 1 off - outside it is
     * WINOUT's: composed as if there were no windows, the stat pattern
     * covered the whole screen. */
    if (!(display & 0xE000)) { Layers(63); return; }
    if (!LineWindows())
        ComposeBand(top, bottom);
    else
    {
        /* Above and below the picture no line opens a window. */
        sLineBand.on = true;
        sLineBand.across[0] = sLineBand.across[1] = 0;
        sLineBand.top = top;
        sLineBand.bottom = bottom < 0 ? bottom : 0;
        if (top < 0) ComposeBand(top, sLineBand.bottom);
        for (int y = first, next; y < end; y = next)
        {
            sLineBand.across[0] = sLineWindows.across[0][y];
            sLineBand.across[1] = sLineWindows.across[1][y];
            for (next = y + 1; next < end; ++next)
                if (sLineWindows.across[0][next] != sLineBand.across[0]
                 || sLineWindows.across[1][next] != sLineBand.across[1]) break;
            sLineBand.top = y;
            sLineBand.bottom = next;
            ComposeBand(y, next);
        }
        sLineBand.across[0] = sLineBand.across[1] = 0;
        sLineBand.top = top > 160 ? top : 160;
        sLineBand.bottom = bottom;
        if (bottom > 160) ComposeBand(sLineBand.top, bottom);
        sLineBand.on = false;
    }
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    sScissored = false;
    ClipToView();
}

static bool ScaleReclaim(void);
/*
 * The bottom screen's sharp scaling, on (the user, 2026-12-01). hns689 kept
 * it off unless sdmc:/3ds/hns3ds/sharp_scaling.txt was on the card, after
 * hns687 froze the New 3DS XL; that was the release inside an open frame
 * (fixed in hns688), and hns689 with the file ran it there cleanly: a summary
 * opened straight from a battle, with no party menu between, and back to the
 * battle; later the battle's party menu, then back. The file is no longer read.
 */
static const bool sSharpAllowed = true;

bool CtrVideo_Init(void)
{
    const char *step = "C3D_Init command buffer";
    /* 512 KiB, down from 1 MiB: a frame's fullest use is 4% of 1 MiB (the
     * stats line's cmdbuf=, Azahar: the field, the voxel battle with the
     * slider up), so the half given back to the linear heap - full in a
     * battle on hardware - still leaves twelve times the headroom. */
    sC3d = C3D_Init(0x80000);
    if (!sC3d) goto fail;
    CtrGpuMem_SetVramReclaim(ScaleReclaim);
    step = "C2D_Init geometry buffers";
    sC2d = C2D_Init(MAX_DRAWS);
    if (!sC2d) goto fail;
    step = "tile atlas in linear memory";
    if (!C3D_TexInit(&sAtlas, ATLAS_SIZE, ATLAS_SIZE, GPU_RGBA5551)) goto fail;
    /* Citro3D rejects render-to-texture targets outside VRAM. The atlas is
     * CPU-updated linear memory, but the GPU-written surface MUST be VRAM. */
    step = "logical surface in VRAM";
    if (!C3D_TexInitVRAM(&sSurface, 512, 256, GPU_RGBA8)) goto fail;
    C3D_TexSetFilter(&sAtlas, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetFilter(&sSurface, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&sAtlas, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexSetWrap(&sSurface, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    step = "logical render target";
    sLogical = C3D_RenderTargetCreateFromTex(&sSurface, GPU_TEXFACE_2D, 0, GPU_RB_DEPTH16);
    if (!sLogical) goto fail;
    /* Not fatal: without it the voxel picture has no bloom. */
    if (C3D_TexInitVRAM(&sBloomTex, 128, 64, GPU_RGB565))
    {
        C3D_TexSetFilter(&sBloomTex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&sBloomTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        sBloom = C3D_RenderTargetCreateFromTex(&sBloomTex, GPU_TEXFACE_2D, 0, -1);
    }
    step = "top screen render target";
    sTop = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    if (!sTop) goto fail;
    /* The right eye is created once and only rendered while the 3D slider is
     * up; a console without it simply never composes a second pass. */
    sTopRight = C2D_CreateScreenTarget(GFX_TOP, GFX_RIGHT);
    if (!sTopRight) CtrLog_Write(CTR_LOG_VIDEO, "no right eye target: 3D disabled");
    {
        bool newModel = false;

        if (R_FAILED(APT_CheckNew3DS(&newModel))) newModel = false;
#if CTR_VOXEL_ENABLED
        /* The voxel world per eye: a New 3DS has the frame for it. */
#ifdef CTR_VOXEL_STEREO
        sVoxelStereo = CTR_VOXEL_STEREO != 0;
#else
        sVoxelStereo = newModel;
#endif
        CtrLog_Write(CTR_LOG_VIDEO, "voxel 3D %s (%s 3DS)", sVoxelStereo ? "on" : "off",
                     newModel ? "New" : "Old");
#else
        CtrLog_Write(CTR_LOG_VIDEO, "%s 3DS", newModel ? "New" : "Old");
#endif
    }
    for (unsigned i = 0; i < 64; ++i)
        sMorton[i] = CtrVideo_Texel(i & 7, i / 8, 8);
    sMortonPairs = true;
    for (unsigned i = 0; i < 64; i += 2)
    {
        sMortonPair[i / 2] = sMorton[i] / 2;
        if ((sMorton[i] & 1) || sMorton[i + 1] != sMorton[i] + 1) sMortonPairs = false;
    }
    for (unsigned i = 0; i < sizeof(sPalette) / sizeof(sPalette[0]); ++i)
        sTexturePalette[i] = CtrVideo_RGBA5551(sPalette[i]);
    C2D_Prepare();
    Flat2D();
    FastInit();
    LeavesLoad();
    /* The intro's margins are made now, before the voxel world takes its
     * share of linear memory: made on the scene's first frame they could
     * find none left. Given back once the scene is over. */
    for (unsigned bg = 0; sLeaves && bg < 4; ++bg)
        LeavesAlloc(bg);
#if CTR_VOXEL_ENABLED
    /* Citro3D and Citro2D are up; the voxel module only adds its own shader,
     * textures and buffers on top of them. */
    step = "voxel overworld renderer";
    if (!CtrVoxel_Init()) goto fail;
#endif
    sFpsStart = CtrPlatform_Milliseconds();
    CtrLog_Write(CTR_LOG_VIDEO, "GPU: RGBA5551 atlas, 8 MiB linear heap, native 400x240 viewport");
    return true;
fail:
    CtrLog_Write(CTR_LOG_ERROR, "VIDEO init failed: %s (linear free=%lu, VRAM free=%lu)",
                 step, (unsigned long)linearSpaceFree(), (unsigned long)vramSpaceFree());
    CtrVideo_Shutdown();
    return false;
}

void CtrVideo_Bind(CtrVideoMemory memory)
{
    sMemory = memory;
    memset(sHash, 0, sizeof(sHash));
    sUsed = 0;
}

/*
 * Composes the logical frame with this eye's parallax and blits it to one
 * screen buffer. Render-to-texture followed by sampling that texture needs a
 * GPU command split, and so does composing the surface again for the other
 * eye, so each pass ends with one.
 */
/*
 * Outside the frame: the battle scene's surface while the battle is up, given
 * back a few seconds after. Without VRAM for it the scene is composed at 1.5
 * directly, and the allocation is tried again later.
 */
static bool sSceneCached;
/* The kept scenery let go of, and by what (sSceneDropped): 1 a composition
 * not kept (whole per eye, 2D), 2 slots over its columns, 3 the surface
 * released, 4 the voxel world, 5 a transition. */
static unsigned sSceneDropWhy[6];
static uint8_t sSceneDropped;
/* Missed with the key changed but none of its parts above (the layers asked
 * for, the object window). */
static unsigned sSceneOtherKey;
/* A battle without its scene surface has no 3D: tried again soon. */
#define SCENE_RETRY_FRAMES 60u

/*
 * The battle's terrain (BG3) alone, kept as a picture of its own (hns619).
 *
 * The kept scenery is composed again whenever anything in it changes, and
 * most of what changes is not the terrain: the two halves of the intro's
 * entry picture sliding apart over it (165 frames), a move's sand, fog or
 * wave scrolling across, a brightness fade, a battler copied to a layer.
 * The terrain is some 600 of the scene's tiles, walked again each time -
 * 1.65 ms of the emulator's 3.7 a frame of drawing through the intro, and
 * every frame of the battle with the slider down, where the whole scene is
 * composed each frame. Here it is composed once into a surface the scene's
 * size, as the scene would draw it but alone, whole and untinted, and the
 * scene takes it from there as one piece (TerrainDraw) through whatever
 * windows, blending and tint the frame has for the layer. Made again when
 * what it is made of changes: its registers, its map and the tiles that names,
 * their palettes, the painted art round it, where the scene is put. An Old
 * 3DS only; 512 KiB of VRAM while a battle is up.
 */
static C3D_Tex sTerrainTex;
static C3D_RenderTarget *sTerrain;
static bool sTerrainFailed, sTerrainOff;
static struct
{
    bool valid;
    uint32_t key, token, banks;
    unsigned mapStart, mapBytes, charStart, charBytes, tiles;
    int left, top, width, height;
    /* hns745: made for the intro's line scroll (TerrainLineMode): at scroll
     * TERRAIN_LINE_X, one whole wrap (`period` pixels) wide at least. */
    bool line;
    unsigned period;
    int sceneWidth;   /* the scene's own width (texels), the picture's being SCENE_W */
    /* hns750: the scroll it was made at (TerrainLineX), and whether its edge
     * columns have been read back (TerrainEdgeCheck). */
    unsigned lineX;
    bool edgeChecked;
} sTerrainKept;
/* hns745: TerrainKey leaves BG3HOFS out (the picture is made at a fixed
 * scroll and moved line by line where it is drawn). */
static bool sTerrainKeyLine;
#define TERRAIN_LINE_X 8
/* hns752: the join's cover (on unless tour.txt's joincover=0) and, for the
 * proof in Azahar, tour.txt's blankjoin=1: the picture's last cell (texels
 * 1008-1023, every row) made opaque black once it is made (2: the first cell
 * too), as the console showed it (IMG_6229). */
static bool sJoinCover = true;
static unsigned sBlankJoin;
void CtrVideo_SetSlideTest(unsigned blank, bool cover) { sBlankJoin = blank; sJoinCover = cover; }
/*
 * hns750 (the user 14:32, IMG_6228: thin dark dashes in one column through
 * the slide on the Old 3DS XL, still there with hns748's inset; Fable 15:00,
 * pick D): the picture is made at a scroll that puts a whole cell's edge on
 * its left, so its 64 cells fill the surface's 1024 texels exactly, with no
 * cell hanging off either edge - DrawBattleBg starts its cells at
 * ((x0 + ox) & ~7) - ox, ox being the scroll's fine part, and the scene's left
 * is not a multiple of 8. The join of the picture's two ends, which the slide
 * puts side by side, then falls on cells' edges.
 */
static unsigned TerrainLineX(int left)
{
    return TERRAIN_LINE_X + ((unsigned)(-left) & 7u);
}
static unsigned sTerrainBuilt, sTerrainUsed;
/* tour.txt's terrain=0: the terrain walked every time, to compare. */
void CtrVideo_SetTerrainKeep(bool on) { sTerrainOff = !on; }

static void TerrainRelease(void)
{
    if (sTerrain) C3D_RenderTargetDelete(sTerrain);
    if (sTerrainTex.data) C3D_TexDelete(&sTerrainTex);
    sTerrain = NULL;
    memset(&sTerrainTex, 0, sizeof(sTerrainTex));
    sTerrainKept.valid = false;
}

static void SceneRelease(void)
{
    TerrainRelease();
    sTerrainFailed = false;
    sSceneCached = false;
    sSceneDropped = 3;
    if (sScene) { ClearWhenMadeForget(sScene); C3D_RenderTargetDelete(sScene); }
    if (sSceneTex.data) C3D_TexDelete(&sSceneTex);
    sScene = NULL;
    memset(&sSceneTex, 0, sizeof(sSceneTex));
}

static void ScenePrepare(void)
{
    if (!sBattle && !sTransition)
    {
        if (sScene && (sVramAsked || sStats.frames - sSceneUsedFrame > LAYER_IDLE_FRAMES)) SceneRelease();
        return;
    }
    sSceneUsedFrame = sStats.frames;
    /* The terrain's surface beside it, once the scene has its own: without
     * one the terrain is walked as before. */
    if (sScene && !sTerrain && !sTerrainFailed && sBattle && !sTerrainOff && !CtrPlatform_IsNew3DS())
    {
        if (C3D_TexInitVRAM(&sTerrainTex, SCENE_W, SCENE_H, GPU_RGBA5551)
            && (sTerrain = C3D_RenderTargetCreateFromTex(&sTerrainTex, GPU_TEXFACE_2D, 0, -1)))
        {
            C3D_TexSetFilter(&sTerrainTex, GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetWrap(&sTerrainTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        }
        else
        {
            TerrainRelease();
            sTerrainFailed = true;
            CtrLog_Write(CTR_LOG_VIDEO, "no VRAM for the battle terrain's own surface (free=%lu); walked each time",
                         (unsigned long)vramSpaceFree());
        }
    }
    if (sScene || (sSceneFailed && sStats.frames - sSceneFailFrame < SCENE_RETRY_FRAMES)) return;
    for (unsigned attempt = 0; attempt < 3 && !sScene; ++attempt)
    {
        bool freed = false;

        /* hns693: 8 bits a channel on a New 3DS, for the painted battle
         * picture's own colours (DirectTexUpdate); 1 MiB of VRAM, not 512 KiB. */
        if (C3D_TexInitVRAM(&sSceneTex, SCENE_W, SCENE_H, CtrPlatform_IsNew3DS() ? GPU_RGBA8 : GPU_RGBA5551)
            && (sScene = C3D_RenderTargetCreateFromTex(&sSceneTex, GPU_TEXFACE_2D, 0, -1)))
        {
            ClearWhenMade(sScene);
            break;
        }
        SceneRelease();
        /*
         * Back from the bag or the party (a centred screen), what it held is
         * not idle yet: its layer textures, its depth planes, the bottom
         * surface. Kept, they left no 512 KiB gap, the battle had no scene
         * surface and so no 3D until the retry - the turn was over by then
         * (port.log, 2026-10-15: 187 frames with the slider up, none in 3D).
         * Then the overworld's atlases of other maps, as for the depth planes.
         */
        if (attempt == 0)
        {
            freed = ReleaseIdleLayers();
            freed = ReleaseIdleSurfaces() || freed;
        }
#if CTR_VOXEL_ENABLED
        if (!freed && attempt < 2)
            freed = CtrVoxel_ReleaseIdleVram() > 0;
#endif
        if (!freed)
            break;
    }
    if (!sScene)
    {
        if (!sSceneFailed)
            CtrLog_Write(CTR_LOG_ERROR, "VIDEO: no VRAM for the battle scene surface (free=%lu); "
                         "unfiltered zoom", (unsigned long)vramSpaceFree());
        sSceneFailed = true;
        sSceneFailFrame = sStats.frames;
        return;
    }
    CtrLog_Write(CTR_LOG_VIDEO, "battle scene surface ready: filtered zoom, %s (VRAM free=%lu)",
                 sSceneTex.fmt == GPU_RGBA8 ? "RGBA8" : "RGBA5551", (unsigned long)vramSpaceFree());
    sSceneFailed = false;
    C3D_TexSetFilter(&sSceneTex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&sSceneTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
}

#if CTR_VOXEL_ENABLED
static void GpuSplit(void);
#else
#define GpuSplit() C3D_FrameSplit(0)
#endif

/*
 * The battle with the 3D slider up (RenderBattleStereo). The scenery - the
 * terrain, the sky, a move's background - is one picture behind the screen,
 * BATTLE_BACK_DEPTH in each eye, the same all over. The sprites stand in
 * front of it at a depth from where they are: the opponent and its info box
 * at the top of the scene BATTLE_SPRITE_DEPTH behind the screen, the player's
 * Pokemon and its info box at the bottom on the screen itself, and a move's
 * sprites in between as they cross (BattleSpriteShift). The text box, and any
 * window over the scene, is the screen too, never displaced: its caps and
 * middle (DrawBattleText) stay joined.
 *
 * The scenery is composed once into the scene surface without the sprites,
 * and the sprites per eye into the columns of that same surface the scenery
 * leaves unused (it is 1024 texels wide, the scenery takes about 590): no
 * VRAM of their own, which beside the voxel battle's world there is not; the
 * text box once into the logical surface. Composing the whole
 * scene per eye was 40 fps on an Old 3DS. What that split cannot keep - a
 * sprite blending with what is under it, a background in front of a sprite,
 * sprites spread wider than their surface - is composed whole, for as long
 * as it lasts: once, at the scenery's depth, in the 2D battle; per eye, with
 * the same depths, over the voxel world. The scene is composed
 * BATTLE_STEREO_MARGIN GBA pixels wider on each side so that its displaced
 * edge still has picture under it. Depths in screen pixels per eye at the
 * widest slider setting.
 */
#ifdef CTR_STEREO_ZERO
#define BATTLE_BACK_DEPTH 0.0f
#define BATTLE_SPRITE_DEPTH 0.0f
#else
#define BATTLE_BACK_DEPTH 4.0f
#define BATTLE_SPRITE_DEPTH 2.0f
#endif
/* GBA lines: a sprite centred above the first is at BATTLE_SPRITE_DEPTH, one
 * centred below the second at the screen. */
#define BATTLE_SPRITE_FAR 44
#define BATTLE_SPRITE_NEAR 80
#define BATTLE_STEREO_MARGIN 3
/* Where the scene surface goes on the logical one (BattleScenePlace). */
static struct { float ox, oy, scale; int left, top, width, height; } sScenePut;
/* The scene is composed for both eyes. */
static bool sSceneComposed;
/* The eye being composed: +slider for the left, -slider for the right. */
static float sEyeParallax;


/* How near a sprite centred on GBA line `centre` stands: 0 at
 * BATTLE_SPRITE_DEPTH, 1 on the screen. */
static float BattleSpriteNear(int centre)
{
    float near = (centre - BATTLE_SPRITE_FAR) / (float)(BATTLE_SPRITE_NEAR - BATTLE_SPRITE_FAR);

    return near < 0 ? 0 : near > 1 ? 1 : near;
}

/* A sprite centred on GBA line `centre`, in screen pixels for this eye. */
/* This eye's displacement of the scenery, put behind the screen. */
/* In whole screen pixels: the scenery is drawn unfiltered, magnified 5:3,
 * and at a fraction of a pixel each eye's nearest-texel sampling doubled a
 * different set of its columns - edges in the sand, the sea, the clouds
 * each a pixel nearer or further than the rest, parts of a flat picture
 * standing at depths of their own (hardware, 2026-11-15). A whole pixel
 * moves the same picture in both eyes. */
static float BattleSceneryShift(void)
{
    return roundf(-sEyeParallax * BATTLE_BACK_DEPTH);
}

static float BattleSpriteShift(int centre)
{
    return -sEyeParallax * BATTLE_SPRITE_DEPTH * (1 - BattleSpriteNear(centre));
}

/*
 * Composes the layers not in `exclude` (Layers mask bits) into `target`, a
 * SCENE_ZOOM surface whose top-left texel is GBA (left, top), width x height
 * texels of it used.
 */
static bool TerrainEnsure(int left, int top, int width, int height, unsigned exclude);
static bool sTerrainUse;

static void SceneComposeInto(C3D_RenderTarget *target, int column, int left, int top, int width,
                             int height, unsigned exclude)
{
    float zoom = sZoom, offX = sOffX, offY = sOffY;
    /* The terrain from its own kept picture (TerrainDraw), made now if it is
     * not this one. */
    bool terrain = target == sScene && TerrainEnsure(left, top, width, height, exclude);

    sZoom = SCENE_ZOOM;
    sOffX = column - left * SCENE_ZOOM;
    sOffY = -top * SCENE_ZOOM;
    sTargetW = column + width;
    sTargetH = height;
    sSurfaceH = SCENE_H;
    ClipToView();
    BlendForget();
    /* Cleared transparent: the backdrop is the logical surface's own clear,
     * which is RGBA8. A colour cleared into this 5551 surface comes out
     * wrong - black was a bright blue. From a column on, only that part is
     * cleared, by drawing it transparent: the rest is the scenery. */
    if (column == 0)
    {
        C2D_TargetClear(target, 0);
        SceneOn(target);
    }
    else
    {
        SceneOn(target);
        C2D_ViewReset();
        C2D_Flush();
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
        C2D_DrawRectSolid(column, 0, 0, width, height, 0);
        C2D_Flush();
        BlendForget();
    }
    Blend(5, false, false);
    sLayerExclude = exclude;
    memset(sBgDrawn, 0, sizeof(sBgDrawn));
    sTerrainUse = terrain;
    if (!(Reg(0) & 128)) Compose();
    sTerrainUse = false;
    sLayerExclude = 0;
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    /* Seal the world list; FrameEnd owns queue submission and completion. */
    GpuSplit();

    sZoom = zoom;
    sOffX = offX;
    sOffY = offY;
    sTargetW = CTR_GAME_WIDTH;
    sTargetH = CTR_GAME_HEIGHT;
    sSurfaceH = 256;
    ClipToView();
    BlendForget();
}

/*
 * The scenery of the 3D battle, kept in the scene surface from one frame to
 * the next while nothing it is made of changes: most of a battle the terrain
 * stands still, and composing it was 1-3 ms of CPU a frame on an Old 3DS. It
 * is made of the registers (and the line-by-line scroll), the BG palettes
 * and the VRAM of the layers it draws; anything else that draws into the
 * scene surface's scenery columns drops it (sSceneCached). Only the stereo
 * battle's scenery pass asks for it (sSceneCacheAllowed); a scene with the
 * OBJ window on is never kept, as the sprites shape it.
 */
static bool sSceneCacheAllowed;
static uint32_t sSceneCacheKey, sSceneCacheToken;
static unsigned sSceneCacheDrawn[4];
/*
 * A scene that came out empty: no background layer drew anything in it (the
 * battle over the voxel world, whose world stands in for the scenery). Its
 * surface is then lent to the sprite slots and the cache above is dropped,
 * so every frame walked those empty layers at 2x again: 1.1 ms in Azahar of
 * the 3D voxel battle's frame. Made of the same, unchanged VRAM, it is empty
 * again and is not composed. CTR_SCENE_EMPTY_AUDIT composes it anyway.
 */
static bool sSceneEmpty;
static uint32_t sSceneEmptyKey, sSceneEmptyToken;
static unsigned sSceneEmptyReused;
static unsigned sSceneReused;

static uint32_t SceneCacheMix(uint32_t h, uint32_t v)
{
    h ^= v;
    h *= 0x01000193u;
    return h ^ (h >> 15);
}

/* Why the kept battle scenery was composed again (logged with the 3D battle's
 * counts): [0] the place or zoom, [1] a palette fade, [2] the registers, [3]
 * the scanline effects, [4] a BG palette changed, [5+bg] a layer's VRAM. */
static unsigned sSceneMissWhy[9];
static uint32_t sKeyParts[4], sKeyPartsLast[4];
/* The registers the key took, to name the one that changed (hns594). */
static uint16_t sKeyRegs[0x30], sKeyRegsLast[0x30];
static unsigned sSceneRegMiss[0x30];

static struct { unsigned start, bytes, control, mode; uint32_t token; } sSceneEmptyChars[4];
static void SceneLayerVram(unsigned bg, unsigned *map, unsigned *mapBytes, unsigned *chars, unsigned *charBytes);

/*
 * A layer that shows nothing wherever it is scrolled: its whole map names one
 * tile (as SceneEmptyChars last read it, the map unchanged since) and that
 * tile is empty. HnS's battle scrolls such a BG1 for frames on end (BG1HOFS
 * and BG1VOFS were the registers behind most of the kept scenery composed
 * again on an Old 3DS, hns594's log), and nothing of it is in the picture.
 */
static bool SceneLayerBlank(unsigned bg)
{
    unsigned map, mapBytes, chars, charBytes, control = Reg(8 + bg * 2), mode = Reg(0) & 7;

    if (mode != 0 || (control & 0x80) || !sSceneEmptyChars[bg].token || sSceneEmptyChars[bg].bytes != 32
        || sSceneEmptyChars[bg].control != control || sSceneEmptyChars[bg].mode != mode)
        return false;
    SceneLayerVram(bg, &map, &mapBytes, &chars, &charBytes);
    if (map + mapBytes > 0x10000) mapBytes = 0x10000 - map;
    if (VramChangedAfter(map, mapBytes, sSceneEmptyChars[bg].token)) return false;
    for (unsigned i = 0; i < 32; ++i)
        if (sMemory.vram[sSceneEmptyChars[bg].start + i]) return false;
    return true;
}
static unsigned sSceneBlankScroll;

/* `defer`: the layers' palette tints are not in the picture (sTintDefer). */
static uint32_t SceneCacheKey(int left, int top, int width, int height, unsigned exclude, bool defer)
{
    uint32_t h = 0x811c9dc5u;
    union { float f; uint32_t u; } zoom = {sZoom}, offX = {sOffX}, offY = {sOffY};
    union { float f; uint32_t u; } fade = {sPaletteFade}, origin = {sLayerOrigin};

    h = SceneCacheMix(h, (uint32_t)left);
    h = SceneCacheMix(h, (uint32_t)sSceneColumn);
    h = SceneCacheMix(h, (uint32_t)top);
    h = SceneCacheMix(h, (uint32_t)width);
    h = SceneCacheMix(h, (uint32_t)height);
    h = SceneCacheMix(h, exclude);
    h = SceneCacheMix(h, zoom.u);
    h = SceneCacheMix(h, offX.u);
    h = SceneCacheMix(h, offY.u);
    h = SceneCacheMix(h, (uint32_t)sViewX);
    h = SceneCacheMix(h, (uint32_t)sViewY);
    h = SceneCacheMix(h, origin.u);
    sKeyParts[0] = h;
    /* A palette fade is drawn as a tint (Blend), not in the palette. */
    if (defer)
        sKeyParts[1] = 0x7e57u;
    else
    {
        sKeyParts[1] = SceneCacheMix(fade.u, sPaletteFadeColor);
        for (unsigned bg = 0; bg < 4; ++bg)
            sKeyParts[1] = SceneCacheMix(sKeyParts[1], sLayerTintY[bg] | (uint32_t)sLayerTintTo[bg] << 8);
    }
    h = SceneCacheMix(h, sKeyParts[1]);
    /* DISPCNT, the BG registers, windows, mosaic and blending: 0x00-0x55;
     * the wide windows' edges past 255 beside them, 0x56-0x5D. */
    h = SceneCacheMix(h, Reg(0));
    {
        uint32_t r = SceneCacheMix(0, Reg(0));

        for (unsigned offset = 0x08; offset < 0x5e; offset += 2)
        {
            /* Not the registers of a layer left out of the scenery (BG0, the
             * text box: its scroll moves as each message scrolls up, and the
             * kept scenery was composed again for it, 3.9 ms on an Old 3DS). */
            unsigned bg = offset < 0x10 ? (offset - 0x08) / 2 : offset < 0x20 ? (offset - 0x10) / 4 : 4;

            sKeyRegs[offset / 2] = 0;
            if (bg < 4 && (exclude & (1u << bg)))
                continue;
            /* Nor the scroll of a layer that shows nothing anywhere. */
            if (bg < 4 && offset >= 0x10 && SceneLayerBlank(bg))
            {
                if (offset & 2) ++sSceneBlankScroll;
                continue;
            }
            h = SceneCacheMix(h, Reg(offset));
            r = SceneCacheMix(r, Reg(offset));
            sKeyRegs[offset / 2] = (uint16_t)Reg(offset);
        }
        sKeyParts[2] = r;
    }
    sKeyParts[3] = h;
    h = SceneCacheMix(h, sLineMask);
    h = SceneCacheMix(h, sLineCount);
    for (unsigned r = 0; r < 8; ++r)
        if (sLineMask & (1u << r))
            for (unsigned y = 0; y < sLineCount && y < LINE_MAX; y += 2)
                h = SceneCacheMix(h, sLineScroll[r][y] | (y + 1 < LINE_MAX ? (uint32_t)sLineScroll[r][y + 1] << 16 : 0));
    sKeyParts[3] ^= h;
    return h;
}

/* The VRAM a layer's picture is made of: its map and its characters. */
static void SceneLayerVram(unsigned bg, unsigned *map, unsigned *mapBytes, unsigned *chars, unsigned *charBytes)
{
    unsigned control = Reg(8 + bg * 2), size = control >> 14, mode = Reg(0) & 7;
    bool affine = (mode == 1 && bg == 2) || (mode == 2 && bg >= 2);

    *map = ((control >> 8) & 31) * 0x800;
    *chars = ((control >> 2) & 3) * 0x4000;
    *mapBytes = affine ? (16u << size) * (16u << size) : 0x800u * (size == 0 ? 1 : size == 3 ? 4 : 2);
    *charBytes = 0x10000 - *chars;
}

/*
 * The characters a scene's layers can show, kept or empty: from the lowest to
 * the highest tile their whole maps name (SceneEmptyChars), not all of VRAM
 * from their base. The voxel battle's empty layers share their character block
 * with the text box, whose printing changed it nearly every frame: the empty
 * scene was composed again in two frames of three.
 */

static void SceneEmptyChars(unsigned exclude)
{
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        unsigned map, mapBytes, chars, charBytes, control = Reg(8 + bg * 2), mode = Reg(0) & 7;
        bool affine = (mode == 1 && bg == 2) || (mode == 2 && bg >= 2);
        unsigned tileBytes = affine || (control & 0x80) ? 64 : 32, lo = ~0u, hi = 0;

        if (!(Reg(0) & (0x100u << bg)) || (exclude & (1u << bg)))
        {
            sSceneEmptyChars[bg].token = 0;
            continue;
        }
        SceneLayerVram(bg, &map, &mapBytes, &chars, &charBytes);
        if (map + mapBytes > 0x10000)
            mapBytes = 0x10000 - map;
        /* The same map as at the last look: the same tiles named. */
        if (sSceneEmptyChars[bg].token && sSceneEmptyChars[bg].control == control
            && sSceneEmptyChars[bg].mode == mode && !VramChangedAfter(map, mapBytes, sSceneEmptyChars[bg].token))
            continue;
        sSceneEmptyChars[bg].start = sSceneEmptyChars[bg].bytes = 0;
        sSceneEmptyChars[bg].control = control;
        sSceneEmptyChars[bg].mode = mode;
        sSceneEmptyChars[bg].token = sStats.frames + 1;
        if (affine)
            for (unsigned i = 0; i < mapBytes; ++i)
            {
                unsigned tile = sMemory.vram[map + i];

                if (tile < lo) lo = tile;
                if (tile > hi) hi = tile;
            }
        else
            for (unsigned i = 0; i + 1 < mapBytes; i += 2)
            {
                unsigned tile = (sMemory.vram[map + i] | sMemory.vram[map + i + 1] << 8) & 0x3ff;

                if (tile < lo) lo = tile;
                if (tile > hi) hi = tile;
            }
        if (lo > hi || chars + lo * tileBytes >= 0x10000)
            continue;
        sSceneEmptyChars[bg].start = chars + lo * tileBytes;
        sSceneEmptyChars[bg].bytes = (hi - lo + 1) * tileBytes;
        if (sSceneEmptyChars[bg].start + sSceneEmptyChars[bg].bytes > 0x10000)
            sSceneEmptyChars[bg].bytes = 0x10000 - sSceneEmptyChars[bg].start;
    }
}

/* The empty scene's layers unchanged since `token`: their maps, and the
 * characters those name. Whether a layer draws anything does not depend on
 * its palette, which is not looked at. */
static bool SceneHoldsSince(unsigned exclude, uint32_t token)
{
    /* A bitmap mode's picture is not reached through map entries. Nor is an
     * object window's shape, where its sprites are composed with the scenery
     * (not slotted): the layers show through wherever those sprites are now.
     * DISPCNT bit 15 alone is not that: a trainer battle keeps the object
     * window on throughout (bf40) with no sprite in it, or with its sprites
     * in a slot of their own, and its scenery was never kept - composed
     * again every frame, 3.9 ms, 40 fps in 3D on an Old 3DS (hns591). */
    if (((Reg(0) & 0x8000) && sObjWin.ready && !sObjWinSlotted) || (Reg(0) & 7) > 2)
        return false;
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        unsigned map, mapBytes, chars, charBytes;

        if (!(Reg(0) & (0x100u << bg)) || (exclude & (1u << bg)))
            continue;
        SceneLayerVram(bg, &map, &mapBytes, &chars, &charBytes);
        if (VramChangedAfter(map, mapBytes, token)
            || (sSceneEmptyChars[bg].bytes
                && VramChangedAfter(sSceneEmptyChars[bg].start, sSceneEmptyChars[bg].bytes, token)))
            return false;
    }
    return true;
}

/*
 * The kept scene still holds: the palettes, and the layers as SceneHoldsSince
 * looks at them. A layer's picture is its map and the characters that map
 * names, so with the map unchanged only those characters can change it; all
 * of VRAM from the character base was 48 blocks compared every battle frame.
 */
/* The BG banks the kept scenery's tiles are in (sBankSeen's bits), and the
 * frames a palette changed that it has no tile in. */
static uint32_t sSceneBanks;
static unsigned sSceneBankSkips;

static bool BgBanksChangedAfter(uint32_t banks, uint32_t token)
{
    if (sBgWideStamp > token) return true;
    if (banks & 0x30000u) return sBgPaletteStamp > token;
    for (unsigned bank = 0; bank < 16; ++bank)
        if ((banks & (1u << bank)) && sBgBankStamp[bank] > token) return true;
    return false;
}

/*
 * The one palette tint of the scenery's layers - those not in `exclude` that
 * drew something (`drawn`, tiles a layer) - or false when they are not all
 * tinted alike. *y is 0-16.
 */
static bool SceneTintCommon(unsigned exclude, const unsigned *drawn, uint16_t *to, unsigned *y)
{
    bool any = false;

    *to = 0;
    *y = 0;
    for (unsigned bg = 1; bg < 4; ++bg)
    {
        unsigned layerY = sPaletteFade > 0 ? (unsigned)(sPaletteFade * 16.0f + 0.5f) : sLayerTintY[bg];
        uint16_t layerTo = sPaletteFade > 0 ? sPaletteFadeColor : sLayerTintTo[bg];

        if ((exclude & (1u << bg)) || !(Reg(0) & (0x100u << bg))) continue;
        if (!drawn[bg]) continue;
        if (!layerY) layerTo = 0;
        /* hns753: the fast fade's subtraction cannot wait for the placing
         * (the zoom's filter is not exact under it): in the picture. */
        if (layerY && layerTo == FADE_SUB) return false;
        if (any && (layerY != *y || layerTo != *to)) return false;
        any = true;
        *y = layerY;
        *to = layerTo;
    }
    return true;
}

/* The kept scenery was composed without its layers' tints, and what
 * BattleScenePlace is to put it down with. */
static bool sSceneDeferred;
static struct { bool on; C2D_ImageTint tint; } sScenePutTint;
static unsigned sSceneTinted;

static void ScenePutTintSet(uint16_t to, unsigned y)
{
    uint32_t rgb = CtrVideo_RGBA8(to, true);

    sScenePutTint.on = y != 0;
    if (y)
    {
        C2D_PlainImageTint(&sScenePutTint.tint, C2D_Color32(rgb >> 24, rgb >> 16, rgb >> 8, 255), y / 16.0f);
        ++sSceneTinted;
    }
}

static void ScenePaletteDiag(void)
{
    static unsigned logged;
    char line[100];
    int at = 0;
    unsigned changed = 0;

    if (logged >= 60) return;
    ++logged;
    for (unsigned bank = 0; bank < 16; ++bank)
    {
        uint16_t color = 0;
        int fade = BankFade(bank, &color);

        if (sBgBankStamp[bank] > sSceneCacheToken) changed |= 1u << bank;
        at += snprintf(line + at, sizeof(line) - at, " %c%d", fade < 0 ? '?' : fade == 0 ? '.' : color ? 'W' : 'K',
                       fade < 0 ? 0 : fade);
    }
    CtrLog_Write(CTR_LOG_VIDEO, "scenery palette miss f=%lu: its banks %05lx, changed %04x, wide %d; banks:%s",
                 (unsigned long)sStats.frames, (unsigned long)sSceneBanks, changed, sBgWideStamp > sSceneCacheToken, line);
}

static bool SceneCacheHolds(unsigned exclude)
{
    if (sBgPaletteStamp > sSceneCacheToken && BgBanksChangedAfter(sSceneBanks, sSceneCacheToken))
        return false;
    return SceneHoldsSince(exclude, sSceneCacheToken);
}

/* What the scenery was made of, compared now: so a change and a change back
 * before the next look is still a change (see SyncBlock). */
static void SceneCacheSync(unsigned exclude)
{
    for (unsigned bg = 0; bg < 4; ++bg)
    {
        unsigned map, mapBytes, chars, charBytes;

        if (!(Reg(0) & (0x100u << bg)) || (exclude & (1u << bg)))
            continue;
        SceneLayerVram(bg, &map, &mapBytes, &chars, &charBytes);
        VramSyncRange(map, mapBytes);
        VramSyncRange(chars, charBytes);
    }
}

/*
 * The battle scene - everything but the text box - at SCENE_ZOOM into its own
 * surface, then that surface on the logical one at CTR_BATTLE_ZOOM. The scene
 * surface starts at the GBA pixel on the screen's top-left corner, so its
 * origin lands on screen (ox, oy), at most a screen pixel off the edge.
 */
/* Only where the scene goes (sScenePut), nothing drawn: RenderBattleStereo,
 * for a frame that will compose it with its sprites anyway. */
static bool sScenePlanOnly;


static uint32_t TerrainKey(int left, int top, int width, int height)
{
    uint32_t h = 0x811c9dc5u;
    union { float f; uint32_t u; } v[] = {{sLayerOrigin}, {sParallax}, {sShiftZoom}};

    h = SceneCacheMix(h, (uint32_t)left);
    h = SceneCacheMix(h, (uint32_t)top);
    h = SceneCacheMix(h, (uint32_t)width);
    h = SceneCacheMix(h, (uint32_t)height);
    h = SceneCacheMix(h, (uint32_t)sViewX);
    h = SceneCacheMix(h, (uint32_t)sViewY);
    for (unsigned i = 0; i < sizeof(v) / sizeof(v[0]); ++i)
        h = SceneCacheMix(h, v[i].u);
    h = SceneCacheMix(h, Reg(0) & 7);
    h = SceneCacheMix(h, Reg(0x0e));
    h = SceneCacheMix(h, sTerrainKeyLine ? 0x4c494e45u : Reg(0x1c));
    h = SceneCacheMix(h, Reg(0x1e));
    /* What DrawTextBg's battle path looks at besides (DrawBattleBgSplit,
     * DrawBattleBg, BattleTerrainLine, MoveBgPlain). */
    h = SceneCacheMix(h, (CtrBattleBg_MoveBgShown() ? 1u : 0u) | (CtrBattleBg_MoveArtShown() ? 2u : 0u)
                         | (CtrBattleBg_MoveBgWraps() ? 4u : 0u) | (sPaintOn ? 8u : 0u) | (sSideBelow ? 16u : 0u)
                         | (sObjectsOnGbaScreen ? 32u : 0u) | (sPanorama[3] ? 64u : 0u)
                         | (BattleWaveLayer(3) ? 128u : 0u) | (BattleScreenLayers() & 8u ? 256u : 0u)
                         | (sLayerTopBg == 3 ? 512u : 0u) | (sBattleGroundOpen ? 1024u : 0u));
    return h;
}

/* The terrain's map and the tiles it names, lowest to highest, as VRAM
 * ranges (SceneEmptyChars does the same for the scenery's layers). */
static void TerrainVram(void)
{
    unsigned map, mapBytes, chars, charBytes, control = Reg(0x0e);
    unsigned tileBytes = (control & 0x80) ? 64 : 32, lo = ~0u, hi = 0;

    SceneLayerVram(3, &map, &mapBytes, &chars, &charBytes);
    if (map + mapBytes > 0x10000) mapBytes = 0x10000 - map;
    sTerrainKept.mapStart = map;
    sTerrainKept.mapBytes = mapBytes;
    for (unsigned i = 0; i + 1 < mapBytes; i += 2)
    {
        unsigned tile = (sMemory.vram[map + i] | sMemory.vram[map + i + 1] << 8) & 0x3ff;

        if (tile < lo) lo = tile;
        if (tile > hi) hi = tile;
    }
    sTerrainKept.charStart = sTerrainKept.charBytes = 0;
    if (lo > hi || chars + lo * tileBytes >= 0x10000) return;
    sTerrainKept.charStart = chars + lo * tileBytes;
    sTerrainKept.charBytes = (hi - lo + 1) * tileBytes;
    if (sTerrainKept.charStart + sTerrainKept.charBytes > 0x10000)
        sTerrainKept.charBytes = 0x10000 - sTerrainKept.charStart;
}

/*
 * hns745 (Fable 12-03 23:55 and 12-04 00:40, the user 12-04 00:35): the
 * intro's slide puts a line-by-line scroll on BG3HOFS (battle_main.c's
 * sIntroScanlineParams16Bit), and the kept picture was refused for it, so
 * through the slide's ~150 frames the terrain was walked by cells into the
 * scene every frame (2.5-2.8 ms of an Old 3DS's frame, hns744t1). The slide
 * draws the terrain in runs of lines sharing a scroll (DrawBattleBgLines),
 * each as DrawBattleBg draws it at that scroll; away from the cases below
 * that picture is the map's columns at (pixel + scroll) modulo the map's
 * width, so the picture made at one scroll, a whole wrap wide, serves every
 * run moved sideways. Taken when: only HOFS is line-scrolled, the terrain is
 * HnS's painted kind (DrawBattleBgLines' own condition), it wraps
 * (DrawBattleBg's `wraps`), and the scene is at least a wrap wide. A run
 * whose picture is not the moved one is walked by cells as before
 * (TerrainLineRunKept). Width of a wrap in *period.
 */
static bool TerrainLineMode(int width, unsigned *period)
{
    unsigned control = Reg(0x0e), columns = (control >> 14) & 1 ? 64 : 32;
    bool wraps = columns == 64;
    static int logged = -1;
    static unsigned loggedWidth;
    int why = 0;

    /* hns752 (the user's choice 17:55, Fable 17:50): the kept slide again,
     * its join covered by cells (TerrainDrawLines); sdmc:/3ds/hns3ds/
     * slidecells.txt sends the slide by cells, as hns751 and hns743. */
    static int cells = -1;

    if (cells < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/slidecells.txt", "rb");

        cells = f != NULL;
        if (f) fclose(f);
        if (cells) CtrLog_Write(CTR_LOG_VIDEO, "slidecells.txt: the battle terrain through the slide by cells");
    }
    if (cells) why = 6;
    else if (!(sLineMask & (1u << 6)) || (sLineMask & (1u << 7))) why = 1;
    else if (!(sSideOn || sPaintOn)) why = 2;
    else if (sObjectsOnGbaScreen || !BattleTerrainSplit(3) || BattleWaveLayer(3) || (BattleScreenLayers() & 8u)
             || MoveBgPlain()) why = 3;
    else
    {
        if (!wraps)
        {
            MeasureStill(3);
            wraps = sPanorama[3];
        }
        /* The picture is made the surface's whole width (SCENE_W texels, 512
         * GBA pixels), at least a wrap whatever the scene's own width (hns747:
         * 572 texels, under a 64-column wrap). */
        if (!wraps) why = 4;
        else if (columns * 8 * SCENE_ZOOM > SCENE_W) why = 5;
    }
    /* hns747: why (or that) the slide takes the kept picture, when it changes. */
    if (logged != why || loggedWidth != (unsigned)width)
    {
        logged = why;
        loggedWidth = (unsigned)width;
        CtrLog_Write(CTR_LOG_VIDEO, "battle terrain through the slide: %s (columns %u, scene %d texels, f=%lu)",
                     why == 0 ? "the kept picture, moved" : why == 1 ? "not: other line scrolls"
                     : why == 2 ? "not: not a painted terrain" : why == 3 ? "not: a wave, screen layer or move"
                     : why == 4 ? "not: does not wrap" : why == 6 ? "not: slidecells.txt (by cells)"
                     : "not: the surface is narrower than a wrap",
                     columns, width, (unsigned long)sStats.frames);
    }
    if (why) return false;
    *period = columns * 8;
    return true;
}

/* Whether a run of the slide at scroll x is the kept picture moved: not where
 * DrawBattleBg's picture depends on the scroll itself - the mirrored sides at
 * a scroll of 0 or 256 without painted sides (BattleSideMirror), the second
 * screen's columns while the scroll is 128-256 (SlideColumn). */
static bool TerrainLineRunKept(unsigned x)
{
    if (!sSideOn && !(x & 255)) return false;
    /* hns755: the slide's columns 61-63 while they show the second screen
     * are drawn by cells over the kept picture (TerrainDrawLines). */
    return true;
}

/*
 * Whether the scene about to be composed (SceneComposeInto's arguments) can
 * take its terrain from the kept picture, made now if need be. Before the
 * scene's own target is set up: this draws into the terrain's.
 */
static bool TerrainEnsure(int left, int top, int width, int height, unsigned exclude)
{
    uint32_t key;
    unsigned display = Reg(0), control = Reg(0x0e), priority = control & 3, period = 0;
    bool line = false;

    if (!sTerrain || sTerrainOff || !sBattle || sBattleWorld || (exclude & 8u) || (display & 128)
        || (display & 7) != 0 || !(display & 0x800) || (control & 0x80) || LayerMosaic(3) > 1
        || (BattleBoxLayers() & 8u) || sSlotBlendPass != SLOT_BLEND_NONE
        || sObjWinPass != OBJWIN_NONE || sInLayerTexture || sStage || sCentred)
        return false;
    if (sLineMask & (3u << 6))
    {
        if (!TerrainLineMode(width, &period)) return false;
        line = true;
    }
    /* Whether its picture carries on past the GBA's columns, as DrawBattleBg
     * would work out for itself. */
    if (!(control & 0x4000)) MeasureStill(3);
    sTerrainKeyLine = line;
    key = TerrainKey(left, top, width, height);
    sTerrainKeyLine = false;
    if (sTerrainKept.valid && sTerrainKept.key == key && sTerrainKept.line == line
        && !VramChangedAfter(sTerrainKept.mapStart, sTerrainKept.mapBytes, sTerrainKept.token)
        && (!sTerrainKept.charBytes
            || !VramChangedAfter(sTerrainKept.charStart, sTerrainKept.charBytes, sTerrainKept.token))
        && sPaintStamp <= sTerrainKept.token
        && (sBgPaletteStamp <= sTerrainKept.token || !BgBanksChangedAfter(sTerrainKept.banks, sTerrainKept.token)))
        return true;

    /* Composed: the scene's transform with the terrain's surface from its
     * first column, the layer alone, through no window and with no effect or
     * tint of the frame's. */
    {
        float zoom = sZoom, offX = sOffX, offY = sOffY, shift = sLayerShift;
        int targetW = sTargetW, targetH = sTargetH, surfaceH = sSurfaceH;
        int clipX0 = sClipX0, clipY0 = sClipY0, clipX1 = sClipX1, clipY1 = sClipY1;
        uint32_t seen = sBankSeen, tilesBefore = sStats.tiles;
        bool defer = sTintDefer, scissored = sScissored;
        unsigned drawBg = sDrawBg;
        unsigned drawn[4];

        memcpy(drawn, sBgDrawn, sizeof(drawn));
        TerrainVram();
        sZoom = SCENE_ZOOM;
        sOffX = -left * SCENE_ZOOM;
        sOffY = -top * SCENE_ZOOM;
        sTargetW = line ? SCENE_W : width;
        sTargetH = height;
        sSurfaceH = SCENE_H;
        ClipToView();
        sScissored = false;
        BlendForget();
        C2D_TargetClear(sTerrain, 0);
        SceneOn(sTerrain);
        C2D_Flush();
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        sLayerShift = (sLayerOrigin + sParallax * (3 - (int)priority)) / sShiftZoom;
        sBankSeen = 0;
        sTintDefer = true;
        sDrawBg = 3;
        Blend(3, false, false);
        if (line)
        {
            /* hns745: the whole picture at one scroll, as DrawBattleBgLines
             * would draw a run at it. */
            sBattleBgScrollX = (int)TerrainLineX(left);
            DrawBattleBgSplit(3);
            sBattleBgScrollX = -1;
        }
        else if (!DrawLineBg(3) && !DrawFieldBgTex(3) && !DrawStageBgTex(3) && !DrawBandBgTex(3))
            DrawTextBg(3);
        C2D_Flush();
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        GpuSplit();
        sSceneOn = NULL;
        sTerrainKept.banks = sBankSeen;
        sTerrainKept.tiles = sStats.tiles - tilesBefore;
        sDrawBg = drawBg;
        sTintDefer = defer;
        sBankSeen = seen;
        sLayerShift = shift;
        sScissored = scissored;
        sClipX0 = clipX0;
        sClipY0 = clipY0;
        sClipX1 = clipX1;
        sClipY1 = clipY1;
        sZoom = zoom;
        sOffX = offX;
        sOffY = offY;
        sTargetW = targetW;
        sTargetH = targetH;
        sSurfaceH = surfaceH;
        memcpy(sBgDrawn, drawn, sizeof(drawn));
        BlendForget();
    }
    /* What it was made of, compared now (SceneCacheSync). */
    VramSyncRange(sTerrainKept.mapStart, sTerrainKept.mapBytes);
    if (sTerrainKept.charBytes) VramSyncRange(sTerrainKept.charStart, sTerrainKept.charBytes);
    sTerrainKept.key = key;
    sTerrainKept.token = sStats.frames + 1;
    sTerrainKept.left = left;
    sTerrainKept.top = top;
    sTerrainKept.width = line ? SCENE_W : width;
    sTerrainKept.sceneWidth = width;
    sTerrainKept.height = height;
    sTerrainKept.line = line;
    sTerrainKept.period = period;
    sTerrainKept.lineX = TerrainLineX(left);
    sTerrainKept.edgeChecked = !line;
    sTerrainKept.valid = true;
    ++sTerrainBuilt;
    return true;
}

/* hns745: one run of the slide's lines [y0, y1) from the kept picture, moved
 * by the run's scroll: dest column X shows the picture's column
 * left + (X - left + d) mod period, d = x - lineX (TerrainLineX) - in at most a few
 * pieces where that wraps. Whole GBA pixels: whole texels at the scene's 2x. */
/*
 * hns750 (Fable 15:00, B): once a picture, a frame after it was made (the GPU
 * done with it), its edge columns read back from VRAM and set against their
 * neighbours: per column, the texels left empty (alpha 0) where the next
 * column in has a colour, and the texels unlike that column. The interior
 * pair 511/512 is the yardstick (a real edge in the painting differs too).
 * RGBA5551 in 8x8 tiles, each in Morton order.
 */
static u16 TerrainTexel(const u16 *data, unsigned x, unsigned y)
{
    unsigned m = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);

    return data[((y >> 3) * (SCENE_W >> 3) + (x >> 3)) * 64 + m];
}

static void TerrainEdgeCheck(void)
{
    const u16 *data = (const u16 *)sTerrainTex.data;

    sTerrainKept.edgeChecked = true;
    if (!data) return;
    /* hns750's edge columns read-back removed before a release (Fable 12-05
     * 00:40); the end cells' read-back kept, under the debug log. */
    if (CtrLog_DebugMarker())
    /* hns752 (Fable 17:50, a): the whole first and last cell, every row:
     * texels left empty, and texels opaque black (as the console's bar). */
    {
        unsigned emptyCell[2] = {0}, blackCell[2] = {0};

        for (unsigned y = 0; y < SCENE_H; ++y)
            for (unsigned i = 0; i < 16; ++i)
            {
                u16 a = TerrainTexel(data, i, y), b = TerrainTexel(data, SCENE_W - 16 + i, y);

                emptyCell[0] += !(a & 1);
                emptyCell[1] += !(b & 1);
                blackCell[0] += a == 1;
                blackCell[1] += b == 1;
            }
        CtrLog_Write(CTR_LOG_VIDEO, "battle terrain picture's end cells read back (texels of %u): first cell empty %u black %u, "
                     "last cell empty %u black %u; join cover %s",
                     16u * SCENE_H, emptyCell[0], blackCell[0], emptyCell[1], blackCell[1], sJoinCover ? "on" : "off");
    }
    /* The proof's fault, made by hand (tour.txt's blankjoin). */
    if (sBlankJoin)
    {
        u16 *w = (u16 *)sTerrainTex.data;

        for (unsigned y = 0; y < SCENE_H; ++y)
            for (unsigned i = 0; i < 16; ++i)
            {
                unsigned m;
                unsigned xs[2] = {SCENE_W - 16 + i, i};

                for (unsigned k = 0; k < (sBlankJoin > 1 ? 2u : 1u); ++k)
                {
                    unsigned x = xs[k];

                    m = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1) | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
                    w[((y >> 3) * (SCENE_W >> 3) + (x >> 3)) * 64 + m] = 1;
                }
            }
        CtrLog_Write(CTR_LOG_VIDEO, "blankjoin=%u: the picture's %s made opaque black", sBlankJoin,
                     sBlankJoin > 1 ? "first and last cells" : "last cell");
    }
}

static void TerrainDrawRun(int y0, int y1, unsigned x)
{
    if (!sTerrainKept.edgeChecked && sStats.frames >= sTerrainKept.token + 1) TerrainEdgeCheck();
    /* The picture's left and top are GBA pixels, its width and height the
     * surface's texels (SCENE_ZOOM a pixel). */
    int left = sTerrainKept.left, top = sTerrainKept.top, period = (int)sTerrainKept.period;
    int d = (((int)x - (int)sTerrainKept.lineX) % period + period) % period;
    int xa = left, xb = left + (int)ceilf(sTerrainKept.sceneWidth / SCENE_ZOOM);

    if (y0 < top) y0 = top;
    if (y1 > top + (int)(sTerrainKept.height / SCENE_ZOOM)) y1 = top + (int)(sTerrainKept.height / SCENE_ZOOM);
    if (y0 >= y1) return;
    for (int X = xa; X < xb;)
    {
        int u = left + (X - left + d) % period;
        int len = left + period - u;

        if (len > xb - X) len = xb - X;
        {
            /* hns748 (the user 02:31, IMG_6226: dark lines at the top and
             * bottom through the slide, on the console, not in Azahar):
             * sampled a hair inside the piece, as DrawSlotAffine does - nearest
             * sampling at its very edge can land on the next row or column of
             * the surface, past the picture (empty) or another run's. */
            const float in = AFFINE_TILE_INSET;
            float tx = (u - left) * SCENE_ZOOM, ty = (y0 - top) * SCENE_ZOOM;
            float tw = len * SCENE_ZOOM, th = (y1 - y0) * SCENE_ZOOM;
            const Tex3DS_SubTexture cut = {(u16)tw, (u16)th, (tx + in) / SCENE_W, 1 - (ty + in) / SCENE_H,
                                           (tx + tw - in) / SCENE_W, 1 - (ty + th - in) / SCENE_H};

            C2D_DrawImageAt((C2D_Image){&sTerrainTex, &cut}, (float)X, (float)y0, 0, &sTint,
                            1.0f / SCENE_ZOOM, 1.0f / SCENE_ZOOM);
            ++sStats.tiles;
        }
        X += len;
    }
}

/* hns745: the slide's terrain in runs of lines sharing a scroll, as
 * DrawBattleBgLines walks them; each from the kept picture moved, or by cells
 * where the picture would not be the moved one (TerrainLineRunKept). */
static void TerrainDrawLines(void)
{
    unsigned baseX = Reg(0x1c) & 511;
    int clipY0 = sClipY0, clipY1 = sClipY1;

    for (int y = clipY0; y < clipY1;)
    {
        int sy = BattleTerrainLine(y);
        unsigned x = LineValue(6, sy, baseX);
        int end = y + 1;

        while (end < clipY1 && BattleTerrainLine(end) - end == sy - y && LineValue(6, BattleTerrainLine(end), baseX) == x)
            ++end;
        if (TerrainLineRunKept(x))
        {
            ViewBase();
            TerrainDrawRun(y, end, x);
            /* hns752 (Fable 17:50, c): the two cells at the picture's join -
             * its last and its first - drawn again by cells at the run's
             * scroll, as the cells path draws them, so whatever the console
             * shows there (IMG_6228, IMG_6229: dashes, then a black cell,
             * not in Azahar) is covered. Dest column Xj, view coordinates. */
            if (sJoinCover)
            {
                int period = (int)sTerrainKept.period, left = sTerrainKept.left;
                int d = (((int)x - (int)sTerrainKept.lineX) % period + period) % period;
                int xj = left + (period - d) % period - CTR_VIEW_X;
                int clipX0 = sClipX0, clipX1 = sClipX1;

                if (d && xj - 8 < clipX1 && xj + 8 > clipX0)
                {
                    if (sClipX0 < xj - 8) sClipX0 = xj - 8;
                    if (sClipX1 > xj + 8) sClipX1 = xj + 8;
                    sBattleBgScrollX = (int)x;
                    DrawBattleBgBand(3, y, end, sy - y);
                    sBattleBgScrollX = -1;
                    sClipX0 = clipX0;
                    sClipX1 = clipX1;
                    /* DrawBattleBgBand put back the scissor of the narrowed
                     * clip; the frame's own again for the runs after. */
                    C2D_Flush();
                    RestoreScissor();
                }
            }
            /* hns755 (Fable 23:20): while the run's scroll is 128-256 the
             * map's columns 61-63 show the second screen's cells
             * (SlideColumn), which the kept picture (the first screen's)
             * has not: those three columns again by cells, wherever the
             * cells path puts them. */
            if (sSlideOn && x >= 128 && x <= 256)
            {
                sCellColLo = 61;
                sCellColHi = 63;
                sBattleBgScrollX = (int)x;
                DrawBattleBgBand(3, y, end, sy - y);
                sBattleBgScrollX = -1;
                sCellColLo = sCellColHi = -1;
                C2D_Flush();
                RestoreScissor();
            }
        }
        else
        {
            sBattleBgScrollX = (int)x;
            DrawBattleBgBand(3, y, end, sy - y);
            sBattleBgScrollX = -1;
        }
        y = end;
    }
}

/* The terrain into the scene being composed, in the layer's place: Layers
 * has set its blending and tint, Compose its window's scissor. */
static bool TerrainDraw(unsigned bg)
{
    if (!sTerrainUse || bg != 3) return false;
    /* Its tiles are the layer's all the same: for the kept scenery's banks
     * and the held ones. */
    for (unsigned bank = 0; bank < 16; ++bank)
        if (sTerrainKept.banks & (1u << bank)) BankNote(bank, false, 0);
    if (sTerrainKept.banks & 0x30000u) sBankSeen |= sTerrainKept.banks & 0x30000u;
    ++sTerrainUsed;
    if (!sTerrainKept.tiles) return true;
    if (sTerrainKept.line)
    {
        TerrainDrawLines();
        return true;
    }
    {
        const Tex3DS_SubTexture cut = {(u16)sTerrainKept.width, (u16)sTerrainKept.height, 0, 1,
            sTerrainKept.width / (float)SCENE_W, 1 - sTerrainKept.height / (float)SCENE_H};

        ViewBase();
        C2D_DrawImageAt((C2D_Image){&sTerrainTex, &cut}, sTerrainKept.left, sTerrainKept.top, 0, &sTint,
                        1.0f / SCENE_ZOOM, 1.0f / SCENE_ZOOM);
        ++sStats.tiles;
    }
    return true;
}

static void BattleSceneCompose(int margin, unsigned exclude)
{
    float zoom = sZoom, offX = sOffX, offY = sOffY;
    /*
     * The surface holds the lowest SCENE_H / SCENE_ZOOM lines of the scene.
     * What the screen shows above them is sky carried up from the terrain's
     * top row (DrawBattleBg), so it is filled from the surface's own top tile
     * rows, repeated, rather than doubling the surface for a dozen lines.
     */
    int left = VIEW_LEFT - margin, top = VIEW_TOP, lowest = BATTLE_SCENE_BOTTOM - (int)(SCENE_H / SCENE_ZOOM);
    float ox, oy;

    if (top < lowest) top = lowest;
    ox = left * zoom + offX;
    oy = top * zoom + offY;
    float scale = zoom / SCENE_ZOOM;
    int width = (int)ceilf((CTR_GAME_WIDTH + margin * zoom - ox) / scale);
    int height = (int)ceilf((BATTLE_SCENE_BOTTOM * zoom + offY - oy) / scale);

    if (width > SCENE_W) width = SCENE_W;
    if (height > SCENE_H) height = SCENE_H;
    sScenePut.ox = ox;
    sScenePut.oy = oy;
    sScenePut.scale = scale;
    sScenePut.left = left;
    sScenePut.top = top;
    sScenePut.width = width;
    sScenePut.height = height;
    sScenePutTint.on = false;
    if (sScenePlanOnly) return;
    if (sSceneCacheAllowed)
    {
        unsigned layers = 1 | sWorldLayers | exclude | BattleBoxLayers();
        /* The palette tints at the placing, not in the picture (hns619): a
         * fade's every step composed the scenery again. An Old 3DS only. */
        uint16_t tintTo = 0;
        unsigned tintY = 0;
        /* By what the layers drew the last time it was composed; what they
         * draw this time is looked at after. */
        bool defer = !sTextKeepOff && !CtrPlatform_IsNew3DS()
                  && SceneTintCommon(layers, sSceneCacheDrawn, &tintTo, &tintY);
        uint32_t key;
        bool empty;

again:
        key = SceneCacheKey(left, top, width, height, layers, defer) ^ (sObjWinSlotted ? 0x5bd1e995u : 0u);
        if (sSceneCached && key == sSceneCacheKey && SceneCacheHolds(layers)
            && (!defer || SceneTintCommon(layers, sSceneCacheDrawn, &tintTo, &tintY)))
        {
            if (sBgPaletteStamp > sStats.frames) ++sSceneBankSkips;
            memcpy(sBgDrawn, sSceneCacheDrawn, sizeof(sBgDrawn));
            ++sSceneReused;
            memcpy(sKeyPartsLast, sKeyParts, sizeof(sKeyParts)), memcpy(sKeyRegsLast, sKeyRegs, sizeof(sKeyRegs));
            if (defer) ScenePutTintSet(tintTo, tintY);
            return;
        }
        if (!sSceneCached)
            ++sSceneDropWhy[sSceneDropped < 6 ? sSceneDropped : 0];
        if (sSceneCached)
        {
            if (key != sSceneCacheKey)
            {
                unsigned k;

                for (k = 0; k < 4; ++k)
                    if (sKeyParts[k] != sKeyPartsLast[k]) { ++sSceneMissWhy[k]; break; }
                if (k == 4) ++sSceneOtherKey;
                if (k == 2)
                    for (unsigned i = 4; i < 0x30; ++i)
                        if (sKeyRegs[i] != sKeyRegsLast[i]) { ++sSceneRegMiss[i]; break; }
            }
            else if (sBgPaletteStamp > sSceneCacheToken && BgBanksChangedAfter(sSceneBanks, sSceneCacheToken))
            {
                ++sSceneMissWhy[4];
                ScenePaletteDiag();
            }
            else
                for (unsigned bg = 0; bg < 4; ++bg)
                {
                    unsigned map, mapBytes, chars, charBytes;

                    if (!(Reg(0) & (0x100u << bg)) || (layers & (1u << bg))) continue;
                    SceneLayerVram(bg, &map, &mapBytes, &chars, &charBytes);
                    if (VramChangedAfter(map, mapBytes, sSceneCacheToken)
                        || (sSceneEmptyChars[bg].bytes
                            && VramChangedAfter(sSceneEmptyChars[bg].start, sSceneEmptyChars[bg].bytes, sSceneCacheToken)))
                    {
                        ++sSceneMissWhy[5 + bg];
                        break;
                    }
                }
        }
        memcpy(sKeyPartsLast, sKeyParts, sizeof(sKeyParts)), memcpy(sKeyRegsLast, sKeyRegs, sizeof(sKeyRegs));
        empty = sBattleWorld && sSceneEmpty && key == sSceneEmptyKey && SceneHoldsSince(layers, sSceneEmptyToken);
#ifndef CTR_SCENE_EMPTY_AUDIT
        if (empty)
        {
            memset(sBgDrawn, 0, sizeof(sBgDrawn));
            ++sSceneEmptyReused;
            return;
        }
#endif
        sBankSeen = 0;
        sTintDefer = defer;
        SceneComposeInto(sScene, sSceneColumn, left, top, width, height, layers);
        sTintDefer = false;
        sSceneBanks = sBankSeen;
        /* Layers tinted differently drew in it after all: with the tints in. */
        if (defer && !SceneTintCommon(layers, sBgDrawn, &tintTo, &tintY))
        {
            defer = false;
            sSceneCached = false;
            goto again;
        }
        sSceneDeferred = defer;
        if (defer) ScenePutTintSet(tintTo, tintY);
        SceneCacheSync(layers);
        memcpy(sSceneCacheDrawn, sBgDrawn, sizeof(sBgDrawn));
        sSceneCacheKey = key;
        sSceneCacheToken = sStats.frames + 1;
        sSceneCached = true;
        sSceneEmpty = !sBgDrawn[1] && !sBgDrawn[2] && !sBgDrawn[3];
#ifdef CTR_SCENE_EMPTY_AUDIT
        if (empty && !sSceneEmpty)
            CtrLog_Write(CTR_LOG_ERROR, "CONTRACT battle scene taken as empty drew something");
        else if (empty && (++sSceneEmptyReused & 255) == 1)
            CtrLog_Write(CTR_LOG_VIDEO, "battle scene empty as expected (%u)", sSceneEmptyReused);
#endif
        sSceneEmptyKey = key;
        sSceneEmptyToken = sSceneCacheToken;
        /* The characters both the kept and the empty scene are checked by. */
        SceneEmptyChars(layers);
        return;
    }
    sSceneCached = false;
    sSceneDropped = 1;
    SceneComposeInto(sScene, sSceneColumn, left, top, width, height, 1 | sWorldLayers | exclude | BattleBoxLayers());
}

/*
 * The target drawn on next, inside one command list. Citro3D flushes the
 * colour cache when the target changes but invalidates it only at a split,
 * so a target begun without one blended with what the cache still held of
 * the last: on hardware the sprite slots came out again over the text box.
 * Azahar does not model the cache. Reset to NULL after a split.
 *
 * Every switch goes through here: one made straight with C2D_SceneBegin, or
 * the voxel world's C3D_FrameDrawOn, left this naming a target no longer
 * drawn on, and the next SceneOn back to it skipped the invalidate - ghosts
 * of the battle's sprites over the 3D battle on hardware (2026-10-15).
 */
static C3D_RenderTarget *sSceneOn;

/*
 * The PICA's texture cache dropped. Citro3D only asks for that when a
 * texture binding changes, and Citro2D only rebinds a texture other than the
 * one it drew with last: the tile atlas and the HD info boxes are the same
 * texture frame after frame, updated by the CPU, and on hardware the GPU
 * went on sampling what their texels were - a sprite's tiles came out as
 * the sand path that had the atlas slots before (a hardware dump of the
 * frame). Azahar has no such cache. The same bit Citro3D's own context
 * update writes (GPUREG_TEXUNIT_CONFIG bit 16).
 */
static void TexCacheClear(void)
{
    C2D_Flush();
    GPUCMD_AddMaskedWrite(GPUREG_TEXUNIT_CONFIG, 0x4, 1u << 16);
}

static void SceneOn(C3D_RenderTarget *target)
{
    if (target != sSceneOn)
    {
        C2D_Flush();
        GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_FLUSH, 1);
        GPUCMD_AddWrite(GPUREG_FRAMEBUFFER_INVALIDATE, 1);
        /* What was drawn into the last target is sampled from now on. */
        GPUCMD_AddMaskedWrite(GPUREG_TEXUNIT_CONFIG, 0x4, 1u << 16);
        sSceneOn = target;
    }
    C2D_SceneBegin(target);
}

static void SplitFrame(void)
{
    C3D_FrameSplit(0);
    sSceneOn = NULL;
    GPUCMD_AddMaskedWrite(GPUREG_TEXUNIT_CONFIG, 0x4, 1u << 16);
}

/*
 * A scene composed into `tex` from texel column `column` on `target`, `shift`
 * screen pixels across; with `sky`, the rows above it filled from its top.
 */
/*
 * Rows [row, row + rows) of the scene surface's columns `cut`, `scale` times,
 * from y on the screen, the part between `top` and `bottom` only.
 */
static void SceneRows(C3D_Tex *tex, float u0, float u1, float row, float rows, float x, float y, float scale,
                      float stretch, float top, float bottom)
{
    float h = rows * stretch, y0 = y, y1 = y + h;

    if (y0 < top) y0 = top;
    if (y1 > bottom) y1 = bottom;
    if (y1 <= y0) return;
    {
        float r0 = row + (y0 - y) / stretch, r1 = row + (y1 - y) / stretch;
        const Tex3DS_SubTexture part = {(u16)ceilf((u1 - u0) * tex->width), (u16)ceilf(r1 - r0), u0,
                                        1 - r0 / tex->height, u1, 1 - r1 / tex->height};

        C2D_DrawImageAt((C2D_Image){tex, &part}, x, y0, 0, sScenePutTint.on ? &sScenePutTint.tint : NULL, scale,
                        (y1 - y0) / (r1 - r0));
    }
}

static void ScenePlaceFrom(C3D_RenderTarget *target, float shift, C3D_Tex *tex, int column, bool sky)
{
    /* No scenery to carry on above or below: the VS screen's boxes, composed
     * down to the picture's end (BattleSceneBottom); the lines above them are
     * composed apart (BattleSkyCompose). Repeated, their top edges came out
     * again as stripes. */
    if (BattleSceneBottom() != BATTLE_SCENE_BOX_BOTTOM)
        sky = false;
    float ox = sScenePut.ox + shift, oy = sScenePut.oy, scale = sScenePut.scale;
    int width = sScenePut.width, height = sScenePut.height;
    float u0 = column / (float)tex->width, u1 = (column + width) / (float)tex->width;
    const Tex3DS_SubTexture cut = {(u16)width, (u16)height, u0, 1, u1, 1 - height / (float)tex->height};
    /* The intro's curtain (BattleCurtain) is over the fills as over the
     * rest: its edges, on the screen as the compositor puts them. */
    float top = 0, bottom = CTR_GAME_HEIGHT;

    if ((Reg(0) & 0x2000) && !(Reg(0x4a) & 63) && (Reg(0x40) >> 8) == 0 && (Reg(0x40) & 255) >= 240)
    {
        unsigned v = Reg(0x44), first = v >> 8, last = v & 255;

        if (last > 160 || first > last) last = 160;
        top = first * (float)CTR_GAME_HEIGHT / 160;
        bottom = last * (float)CTR_GAME_HEIGHT / 160;
    }
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawImageAt((C2D_Image){tex, &cut}, ox, oy, 0, sScenePutTint.on ? &sScenePutTint.tint : NULL, scale, scale);
    /* The sky above the scenery, which the world has of its own. */
    if (sky && !sBattleWorld)
    {
        /* Two tile rows, the period of the stripes the terrain repeats. */
        const float rows = 16 * SCENE_ZOOM;

        for (float y = oy; y > top; )
        {
            y -= rows * scale;
            SceneRows(tex, u0, u1, 0, rows, ox, y, scale, scale, top, bottom);
        }
    }
    /* Below it, behind the text box's margins: its last line carried down,
     * sampled at the line's middle so the filter reads nothing under it. */
    if (sky && !sBattleWorld && oy + height * scale < bottom)
    {
        float y0 = oy + height * scale, v = 1 - (height - 0.5f) / tex->height;
        const Tex3DS_SubTexture line = {(u16)width, 1, u0, v, u1, v};

        C2D_DrawImageAt((C2D_Image){tex, &line}, ox, y0, 0, sScenePutTint.on ? &sScenePutTint.tint : NULL, scale,
                        bottom - y0);
    }
    C2D_Flush();
}

/* As SurfaceFilter, for the battle scene's surface. */
static void SceneTexFilter(GPU_TEXTURE_FILTER_PARAM filter)
{
    C2D_Flush();
    C3D_TexSetFilter(&sSceneTex, filter, filter);
    C3D_TexBind(0, &sSceneTex);
}

/* The composed scene on `target`, `shift` screen pixels across. */
static void BattleScenePlace(C3D_RenderTarget *target, float shift)
{
    ScenePlaceFrom(target, shift, &sSceneTex, sSceneColumn, true);
}

/*
 * The lines above the composed scene, in the 2D battle as one picture: the
 * scene surface holds 128 lines and the screen shows 140, so its top rows
 * were repeated up to the screen's edge (ScenePlaceFrom) - which repeated
 * whatever reaches them, the opponent's info boxes and the heads of tall
 * Pokemon now that their side sits higher (ctr_battle_layout.h). They are
 * composed here instead, straight onto the screen at its scale, over that
 * fill: a dozen lines of sky, the odd head or box top. Into the current
 * target, at the frame's own view.
 */
static void Compose(void);

/* Whether this frame's battle draws the wireless indicator apart: in a
 * session, while the adapter's sprite is on screen. */
static bool WirelessIndicatorApart(void)
{
    static uint32_t frame = ~0u;
    static bool apart;

    if (frame != sStats.frames)
    {
        unsigned attr0 = sMemory.oam[WIRELESS_INDICATOR_OAM * 4];

        frame = sStats.frames;
        apart = sBattle && (attr0 & 0x300) != 0x200 && LocalLink_InSession();
    }
    return apart && sIndicatorApartHere;
}

/* The wireless indicator over the battle, at the frame's own view. */
static void BattleIndicatorCompose(void)
{
    int clipX0 = sClipX0, clipY0 = sClipY0, clipX1 = sClipX1, clipY1 = sClipY1;
    uint32_t mask[4];
    bool maskOn = sObjMaskOn;

    if (!WirelessIndicatorApart() || (Reg(0) & 128) || !(Reg(0) & 0x1000)) return;
    memcpy(mask, sObjMask, sizeof(mask));
    memset(sObjMask, 0, sizeof(sObjMask));
    sObjMask[WIRELESS_INDICATOR_OAM >> 5] = 1u << (WIRELESS_INDICATOR_OAM & 31);
    sObjMaskOn = true;
    sObjIndicatorPass = true;
    ClipToView();
    C2D_Flush();
    BlendForget();
    for (int priority = 3; priority >= 0; --priority)
        DrawObjects((unsigned)priority, false);
    C2D_Flush();
    BlendForget();
    sObjIndicatorPass = false;
    sObjMaskOn = maskOn;
    memcpy(sObjMask, mask, sizeof(mask));
    sClipX0 = clipX0;
    sClipY0 = clipY0;
    sClipX1 = clipX1;
    sClipY1 = clipY1;
}

/*
 * Whether the GBA shows the terrain (BG3) on the picture's first line, by its
 * windows: the band above the picture carries that line up, so it is drawn
 * only when that line is - not while the battle's intro holds its curtain
 * (WIN0) closed round the middle, when a thin line of sky showed at the top.
 */
static bool BattleTerrainAtTopLine(void)
{
    unsigned display = Reg(0), in = Reg(0x48), out = Reg(0x4a);

    if (!(display & 0x800)) return false;
    if (!(display & 0xE000)) return true;
#ifdef POKEMON_HNS
    if (CurtainRegs()) return (in & 8) != 0;
#endif
    for (unsigned w = 0; w < 2; ++w)
    {
        unsigned v = Reg(0x44 + w * 2), top = v >> 8, bottom = v & 255;
        bool inside = top <= bottom ? (0 >= top && 0 < bottom) : (0 >= top || 0 < bottom);

        if ((display & (0x2000u << w)) && inside)
            return (in >> (w * 8)) & 8;
    }
    /* Not for the OBJ window's own layers (WINOUT's upper byte): they are
     * shown where its sprites are, never along a line. A link battle's VS
     * letters show the terrain through their shapes, and with that taken
     * for the whole line the strip came up across the top of the black
     * screen as the VS screen began to open (LinkCurtainRegs). */
    return (out & 8) != 0;
}

/* battle_anim.c: a move's animation is running. */
extern unsigned char gAnimScriptActive;

/* Surf's wave is up on these layers (BG1), coming down from the top or not;
 * 0 when it is over (battle_anim_water.c) and as any animation starts
 * (battle_anim.c). */
void CtrVideo_SetBattleWave(unsigned layers, int fromTop)
{
    sBattleWaveLayers = layers & 6u;
    sWaveFromTop = fromTop != 0;
}

/*
 * How many GBA lines of the battle scene the screen shows above its picture,
 * above line 0: 26 at the HD scene's zoom, none while the battle is shown as
 * the GBA's own picture (BATTLE VIEW: GBA) or there is no battle. Surf's
 * rising wave holds its fade for as many frames, a line a frame, so that the
 * water is over the top of this screen when it goes, as it is over the top
 * of the GBA's (battle_anim_water.c).
 */
int CtrVideo_BattleLinesAbove(void)
{
    if (!sBattle) return 0;
    return (int)ceilf((CTR_GAME_HEIGHT - 48 - 112 * CTR_BATTLE_ZOOM) / CTR_BATTLE_ZOOM);
}

static void BattleSkyCompose(bool sprites)
{
    int clipX0 = sClipX0, clipY0 = sClipY0, clipX1 = sClipX1, clipY1 = sClipY1;
    bool scissored = sScissored;
    unsigned exclude = sLayerExclude;

    if (sBattleWorld || sScenePut.top <= VIEW_TOP) return;
    ClipToView();
    sClipY1 = sScenePut.top;
#ifdef POKEMON_HNS
    /* One line into the scene too: the scene surface's top edge, filtered,
     * came out as a thin line of whatever its texture holds above it. */
    sClipY1 += 1;
#endif
    sScissored = true;
    C2D_Flush();
    Scissor(sClipX0, sClipY0, sClipX1, sClipY1);
    BlendForget();
    sLayerExclude = 1u | 32u | (sprites ? 0u : 16u) | BattleBoxLayers();
#ifdef POKEMON_HNS
    /*
     * Not through the windows: HnS's battle leaves the terrain out of the
     * area outside them, so above the picture nothing was drawn and the
     * repeated rows under it (ScenePlaceFrom) showed - the trees' trunks
     * carried up over the canopy. No window reaches above the picture.
     */
    if (!(Reg(0) & 128))
    {
        int bottom = sClipY1;

        /* Every layer, but while a move's animation runs: its effect layers
         * (BG1 and BG2 - a battler copied to a background, its map filled
         * with an empty tile, Growl's waves) are kept inside the picture by
         * the windows, and drawn here their fill came out as a band across
         * the top. Then the terrain and the sprites only. Only above the picture: inside it the windows are the GBA's. With the
         * text box hidden the scene surface holds the picture from line 32
         * down (BattleSceneBottom), and lines 0-31 drawn past the windows
         * showed the sky through the intro's closed curtain. */
        if (sClipY0 < 0 && BattleTerrainAtTopLine())
        {
            sClipY1 = bottom < 0 ? bottom : 0;
            C2D_Flush();
            Scissor(sClipX0, sClipY0, sClipX1, sClipY1);
            /* With a brightness effect (BLDCNT effect 2 or 3) all the same:
             * a move's fade to its own background darkens BG3 by BLDY, and
             * the strip above the picture stayed bright over a black screen
             * (Aurora Beam). The colour effects are excluded here (bit 5,
             * above), which took the bit out of any mask handed to Layers. */
            /* And Surf's wave, which is the whole screen's: it rises on
             * through these lines, blended over them as over the picture
             * (BattleWaveLines keeps it to what its map really holds). */
            unsigned wave = BattleWaveLayers() | BattleScreenLayers();

            if (((Reg(0x50) >> 6) & 3) >= 2 || wave) sLayerExclude &= ~32u;
            Layers(gAnimScriptActive ? (1u << 3) | 16u | 32u | wave : 63);
            sLayerExclude |= 32u;
            C2D_Flush();
        }
        if (bottom > 0)
        {
            sClipY0 = sClipY0 > 0 ? sClipY0 : 0;
            sClipY1 = bottom;
            C2D_Flush();
            Scissor(sClipX0, sClipY0, sClipX1, sClipY1);
            BlendForget();
            Compose();
            C2D_Flush();
        }
    }
#else
    if (!(Reg(0) & 128)) Compose();
#endif
    C2D_Flush();
    sLayerExclude = exclude;
    sClipX0 = clipX0;
    sClipY0 = clipY0;
    sClipX1 = clipX1;
    sClipY1 = clipY1;
    sScissored = scissored;
    RestoreScissor();
    BlendForget();
}

#ifdef POKEMON_HNS
/*
 * Behind the text box's margins, below where the scene is composed: the
 * terrain alone, drawn on down, over the scene's last line carried down
 * (ScenePlaceFrom). That line held whatever reached it - the player's
 * Pokémon and trainer, lowered under the box (CTR_BATTLE_PLAYER_SPRITE_DROP),
 * came out as a smear of their colours under the box.
 */
/* Lines the ground is drawn higher by, for the copy both eyes take
 * (RenderBattleStereo, hns595). */
static int sGroundLift;

static void BattleGroundCompose(void)
{
    int clipX0 = sClipX0, clipY0 = sClipY0, clipX1 = sClipX1, clipY1 = sClipY1, viewY = sViewY;
    bool scissored = sScissored;
    unsigned exclude = sLayerExclude;

    if (sBattleWorld || (Reg(0) & 128) || BattleSceneBottom() != BATTLE_SCENE_BOX_BOTTOM) return;
    ClipToView();
    sClipY0 = BATTLE_SCENE_BOX_BOTTOM;
    if (sClipY1 <= sClipY0) goto done;
    sViewY -= sGroundLift;
    sScissored = true;
    C2D_Flush();
    Scissor(sClipX0, sClipY0, sClipX1, sClipY1);
    BlendForget();
    sBattleGroundOpen = true;
    /* Under a brightness effect as the picture is (BattleSkyCompose): a
     * move's fade to its own background left the ground beside the text box
     * bright over a black screen. */
    /* Surf's wave over the ground as over the rest of the screen: left dry,
     * it stood green beside the box under a screen of water. */
    unsigned wave = BattleWaveLayers() | BattleScreenLayers() | EntryFillLayers();

    if (((Reg(0x50) >> 6) & 3) >= 2 || wave)
    {
        sLayerExclude &= ~32u;
        Layers((1u << 3) | 32u | wave);
    }
    else
        Layers(1u << 3);
    sBattleGroundOpen = false;
    C2D_Flush();
done:
    sViewY = viewY;
    sLayerExclude = exclude;
    sClipX0 = clipX0;
    sClipY0 = clipY0;
    sClipX1 = clipX1;
    sClipY1 = clipY1;
    sScissored = scissored;
    RestoreScissor();
    BlendForget();
}
#endif

/*
 * Where the battle scene is composed down to. With the text box hidden - a
 * link battle's VS screen, its windows showing only the players' boxes - the
 * whole picture: carried down from the box's top, the boxes' sides ran on to
 * the screen's bottom edge and their own bottom edge was never drawn.
 */
static int BattleSceneBottom(void)
{
    unsigned display = Reg(0), in = Reg(0x48), out = Reg(0x4a);
    bool shown;

    if (!(display & 0x100))
        shown = false;
    else if (!(display & 0xE000))
        shown = true;
    else
        shown = ((display & 0x2000) && (in & 1)) || ((display & 0x4000) && (in & 0x100)) || (out & 1)
             || ((display & 0x8000) && (out & 0x100));
    /*
     * The VS screen opening (LinkCurtainRegs): window 0 shows the text box
     * from its first line, a slit across the middle, and with the box taken
     * as there the ground beside it was drawn at once, past the windows
     * (BattleGroundCompose) - the bottom of the black screen white. The
     * picture stays whole until the band is past its last line; the box
     * itself is composed through the windows and comes with the band's edge.
     */
    {
        int bottom = 0;

        if (shown && LinkCurtainRegs(&bottom) && bottom < 160) shown = false;
    }
    return shown ? BATTLE_SCENE_BOX_BOTTOM : 160;
}

/*
 * The scene into the logical surface. With the slider up and the scene not
 * composed for both eyes (the whole-per-eye case), it is composed for this
 * eye: the scenery displaced behind the screen, each sprite at its depth.
 */
static void RenderBattleScene(uint32_t clear)
{
    (void)clear;
    if (!sSceneComposed)
    {
        float origin = sLayerOrigin;

        sLayerOrigin = BattleSceneryShift();
        sSpriteDepth = sEyeParallax != 0.0f;
        BattleSceneCompose(sEyeParallax != 0.0f ? BATTLE_STEREO_MARGIN : 0, 0);
        sSpriteDepth = false;
        sLayerOrigin = origin;
        HudCoverUpdate();
    }
    BattleScenePlace(sLogical, sSceneComposed ? BattleSceneryShift() : 0.0f);
}

/*
 * The bottom screen's surface, the whole 320x240 screen. The PokéNav uses
 * the 240x240 area left of the button column; the PC's boxes all of it. It
 * is not linked to the screen, since a linked target is copied over the
 * whole of it and would cover the column the bottom screen draws itself;
 * after the frame the PokéNav's part is copied into the first 240 columns of
 * the framebuffer, which are exactly that area (the framebuffer runs column
 * by column from the left edge), and the boxes' into all of it. Made when
 * one of them opens, given back a few seconds after it closes - or at once
 * when the voxel world asks for VRAM (CtrVideo_RequestPlaneRelease): kept
 * after a bag opened from the voxel field, its 150 KiB in the middle of VRAM
 * left no 256 KiB for an atlas, and the world waited seconds for its tiles.
 */
static bool sPlaneReleaseAsked;
#define BOTTOM_SIZE 240
#define BOTTOM_WIDTH 320
static C3D_RenderTarget *sBottom;
static uint32_t sBottomUsed, sBottomFailFrame;
static bool sBottomFailed;

static void BottomRelease(void)
{
    if (sBottom) { ClearWhenMadeForget(sBottom); C3D_RenderTargetDelete(sBottom); }
    sBottom = NULL;
}

/* Outside the frame, where deleting a render target may wait for the GPU. */
static bool BottomReady(bool wanted)
{
    if (!wanted)
    {
        if (sBottom && (sPlaneReleaseAsked || sStats.frames - sBottomUsed > LAYER_IDLE_FRAMES))
        {
            BottomRelease();
            CtrLog_Write(CTR_LOG_VIDEO, "bottom screen surface released (VRAM free=%lu)",
                         (unsigned long)vramSpaceFree());
        }
        return false;
    }
    sBottomUsed = sStats.frames;
    if (sBottom) return true;
    if (sBottomFailed && sStats.frames - sBottomFailFrame < LAYER_RETRY_FRAMES) return false;
    sBottom = C3D_RenderTargetCreate(BOTTOM_SIZE, BOTTOM_WIDTH, GPU_RB_RGB565, -1);
#if CTR_VOXEL_ENABLED
    if (!sBottom && CtrVoxel_ReleaseIdleVram() > 0)
        sBottom = C3D_RenderTargetCreate(BOTTOM_SIZE, BOTTOM_WIDTH, GPU_RB_RGB565, -1);
#endif
    ClearWhenMade(sBottom);
    if (!sBottom)
    {
        if (!sBottomFailed)
            CtrLog_Write(CTR_LOG_ERROR, "VIDEO: no VRAM for the bottom screen surface (free=%lu)",
                         (unsigned long)vramSpaceFree());
        sBottomFailed = true;
        sBottomFailFrame = sStats.frames;
        return false;
    }
    sBottomFailed = false;
    CtrLog_Write(CTR_LOG_VIDEO, "bottom screen surface ready (VRAM free=%lu)", (unsigned long)vramSpaceFree());
    return true;
}

static bool sBottomInUse;

bool CtrVideo_BottomInUse(void) { return sBottomInUse; }

/* The screens drawn over the whole bottom screen, rather than left of the column. */
static bool BottomWhole(unsigned screen)
{
    return screen == CTR_CENTRED_STORAGE || screen == CTR_CENTRED_SUMMARY || screen == CTR_CENTRED_BAG_WHOLE
        || screen == CTR_CENTRED_PARTY_WHOLE || screen == CTR_CENTRED_SHOP || screen == CTR_CENTRED_TRADE_MENU
        || screen == CTR_CENTRED_TRADE || screen == CTR_CENTRED_POKEDEX_CAUGHT || screen == CTR_CENTRED_PUZZLE;
}

/* The screens drawn on the bottom screen at all. */
static bool BottomScreen(unsigned screen)
{
    return screen == CTR_CENTRED_POKENAV || screen == CTR_CENTRED_BAG || screen == CTR_CENTRED_POKEDEX
        || screen == CTR_CENTRED_PARTY || screen == CTR_CENTRED_RADIO || BottomWhole(screen);
}

bool CtrVideo_BottomWhole(void) { return sBottomInUse && BottomWhole(sCentredScreen); }

/* The screens magnified to the bottom screen's width (RenderEye). */
bool CtrVideo_BottomScaled(void)
{
    return sBottomInUse && (sCentredScreen == CTR_CENTRED_SUMMARY || sCentredScreen == CTR_CENTRED_PUZZLE);
}

/*
 * The composed picture into the bottom screen's framebuffer, inside the
 * frame: there citro3d queues the transfer after the drawing (a split) instead
 * of waiting for it. Called after C3D_FrameEnd it waited for the GPU to finish
 * the whole frame and then for the copy, every frame a bottom screen is up:
 * the PC, the bag and the Pokédex spent ~5 ms of CPU a frame on an Old 3DS
 * beyond their layers and sprites, and dropped frames. The framebuffer is
 * single-buffered (3ds_log.c) and the CPU canvas only writes the column past
 * it.
 */
/*
 * Since hns601 the copy is made at the start of the next frame, first thing
 * in its queue and the GPU set to work on it at once. Behind the frame's
 * drawing it landed about 14 ms after the VBlank, while the screen - one
 * buffer, never swapped - was being scanned: the columns left of the scan
 * showed the new frame and the rest the old one, a vertical line some 50
 * columns from the left edge whenever a bottom screen faded in or out (the
 * user's 120 fps video, 2026-11-24). Right after the VBlank the copy is ahead
 * of the scan. The picture is shown a frame later; a screen's last frame,
 * with no bottom screen in the next one, is not shown at all (by then the
 * CPU canvas has the screen again).
 */
static unsigned sBottomPending;

static void BottomTransferLater(void)
{
    sBottomPending = BottomWhole(sCentredScreen) ? BOTTOM_WIDTH : BOTTOM_SIZE;
}

static void GpuStartEarly(void);

static void BottomTransfer(void)
{
    u32 *fb = (u32 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);

    unsigned columns = sBottomPending;

    sBottomPending = 0;
    if (!columns || !sBottom || !fb || gfxGetScreenFormat(GFX_BOTTOM) != GSP_RGB565_OES) return;
    /* Into the buffer not shown (two since hns604); shown from the next
     * frame's VBlank (CtrBottom_Commit, CtrVideo_Present). */
    CtrBottom_GpuColumns((int)columns, true);
    /* In an emulator EmuBottomTransfer has copied all 320 columns already. */
    if (CtrBottom_EmuGpu()) return;
    C3D_SyncDisplayTransfer((u32 *)sBottom->frameBuf.colorBuf, GX_BUFFER_DIM(BOTTOM_SIZE, columns),
                            fb, GX_BUFFER_DIM(BOTTOM_SIZE, columns),
                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0)
                            | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565)
                            | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565)
                            | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
    GpuStartEarly();
}

/*
 * hns881 (Fable's option 1): in an emulator (CtrBottom_EmuGpu) the bottom
 * screen reaches its framebuffer only through the GPU, so Azahar above 1x
 * keeps it as an upscaled surface (sharp) instead of stretching what the
 * CPU wrote (soft; any CPU store drops the upscaled surface). The CPU's
 * columns - the whole screen for MAP, the trainer card, SAVE, OPTION; the
 * menu column beside POKeMON and BAG - come from the copy the bottom code
 * writes instead of the framebuffer (CtrBottom_Shadow, tinted already),
 * drawn into sBottom with nearest sampling, one texel a pixel, and copied to
 * the framebuffer whole at the start of the next frame, as BottomTransfer
 * does. The texture is filled again only when the copy changed. On a 3DS
 * none of this runs.
 */
static C3D_Tex sEmuTex;
static bool sEmuTexReady, sEmuTexFailed, sEmuPending;
static uint32_t sEmuTexVersion, sEmuTexGeneration;
static const uint16_t *sEmuTexLit;
static int sEmuTexLight[3];

/*
 * hns883: VIVID COLORS set (ENHANCEMENTS, an emulator only): the level read
 * again and, when it changed, every palette colour converted again by making
 * the copy kept for comparing (sPalette) differ everywhere, so the next
 * palette pass converts and re-stamps every bank (tiles decoded afresh).
 * Painted battle pictures change at the next battle; the slot cabinet,
 * roulette frame and the emulator's bottom screen at their next drawing.
 */
void CtrVideo_VividChanged(void)
{
    int want = CtrBottom_EmuGpu() ? CtrSettings_GetInt("vivid_colors", 0) : 0;

    if (want == CtrVideo_VividLevel())
        return;
    if (!CtrVideo_SetVividLevel(want))
    {
        CtrLog_Write(CTR_LOG_ERROR, "vivid colors: no memory for the tables; off");
        return;
    }
    for (unsigned i = 0; i < sizeof(sPalette) / sizeof(sPalette[0]); ++i)
        sPalette[i] ^= 0x8000;
    sDirectLutValid = false;
    static const char *const names[] = {"off", "low: soft ceiling 1.15", "medium: soft ceiling 1.35",
                                        "high: soft ceiling 1.50"};
    CtrLog_Write(CTR_LOG_VIDEO, "vivid colors: level %d (%s)", want,
                 want >= 0 && want < (int)(sizeof(names) / sizeof(names[0])) ? names[want] : "?");
}

/*
 * hns887: VIVID COLORS before the bottom screen's light of the hour, not
 * after (Cornsmut: don't boost the darkening). The emulator's copy of the
 * bottom screen is already tinted (CtrBottom_SetTint), so each colour is
 * taken back to its untinted value, boosted, then tinted again: one table
 * for the current light and VIVID level, rebuilt when either changes (the
 * light at most once a second). Without a light: CtrVideo_Vivid565 alone.
 */
static uint16_t *sEmuVividLit;
static int sEmuVividLight[3];
static uint32_t sEmuVividLitGeneration;

static const uint16_t *EmuVividLit(void)
{
    int light[3];

    if (!CtrVideo_VividLevel() || !CtrBottom_GetTint(light))
        return NULL;
    for (unsigned i = 0; i < 3; ++i)
        if (light[i] < 1) light[i] = 1;
    if (sEmuVividLit && sEmuVividLitGeneration == gCtrVividGeneration
     && memcmp(light, sEmuVividLight, sizeof(light)) == 0)
        return sEmuVividLit;
    if (!sEmuVividLit)
        sEmuVividLit = malloc(65536 * sizeof(uint16_t));
    if (!sEmuVividLit)
        return NULL;
    for (unsigned c = 0; c < 65536; ++c)
    {
        unsigned r = c >> 11, g = (c >> 5) & 63, b = c & 31;

        /* The smallest untinted value the light maps here (the light rounds
         * down): nearest to boosting before the light, 0.3-0.8 of 255 off
         * against 2-5.5 for boosting the tinted colour (hns886). */
        r = (r * 256 + light[0] - 1) / light[0];
        g = (g * 256 + light[1] - 1) / light[1];
        b = (b * 256 + light[2] - 1) / light[2];
        uint16_t v = CtrVideo_Vivid565((uint16_t)((r > 31 ? 31 : r) << 11 | (g > 63 ? 63 : g) << 5 | (b > 31 ? 31 : b)));

        r = ((v >> 11) * light[0]) >> 8;
        g = (((v >> 5) & 63) * light[1]) >> 8;
        b = ((v & 31) * light[2]) >> 8;
        sEmuVividLit[c] = (uint16_t)(r << 11 | g << 5 | b);
    }
    memcpy(sEmuVividLight, light, sizeof(light));
    sEmuVividLitGeneration = gCtrVividGeneration;
    return sEmuVividLit;
}

static void EmuBottomDraw(int from)
{
    uint32_t version;
    const uint16_t *shadow = CtrBottom_Shadow(&version);

    if (!sBottom || !shadow)
        return;
    if (from < BOTTOM_WIDTH)
    {
        if (!sEmuTexReady && !sEmuTexFailed)
        {
            if (!C3D_TexInit(&sEmuTex, 512, 256, GPU_RGB565))
            {
                sEmuTexFailed = true;
                CtrLog_Write(CTR_LOG_VIDEO, "emulator bottom screen: no memory for its texture");
                return;
            }
            memset(sEmuTex.data, 0, 512 * 256 * sizeof(uint16_t));
            C3D_TexSetFilter(&sEmuTex, GPU_NEAREST, GPU_NEAREST);
            sEmuTexReady = true;
            sEmuTexVersion = version - 1;
            CtrLog_Write(CTR_LOG_VIDEO, "emulator bottom screen: drawn by the GPU from the CPU's copy");
        }
        if (!sEmuTexReady)
            return;
        const uint16_t *lit = EmuVividLit();

        if (version != sEmuTexVersion || sEmuTexGeneration != gCtrVividGeneration || lit != sEmuTexLit
         || (lit && memcmp(sEmuVividLight, sEmuTexLight, sizeof(sEmuTexLight)) != 0))
        {
            PORT_PROF_BEGIN(dFill);
            uint16_t *data = sEmuTex.data;
            int x0, x1, r0, r1;
            bool some = CtrBottom_ShadowDirty(&x0, &x1, &r0, &r1);

            /* hns897: only what the bottom code wrote since the last fill
             * (a battle's text box or HP bar, not all 76,800 pixels); all of
             * it when the colours changed (VIVID level or the light). */
            if (sEmuTexGeneration != gCtrVividGeneration || lit != sEmuTexLit
             || (lit && memcmp(sEmuVividLight, sEmuTexLight, sizeof(sEmuTexLight)) != 0) || !some)
            {
                x0 = 0; x1 = BOTTOM_WIDTH; r0 = 0; r1 = BOTTOM_SIZE;
            }
            if (x0 < 0) x0 = 0;
            if (x1 > BOTTOM_WIDTH) x1 = BOTTOM_WIDTH;
            if (r0 < 0) r0 = 0;
            if (r1 > BOTTOM_SIZE) r1 = BOTTOM_SIZE;
            /* The framebuffer's layout: column x from the bottom up (x * 240 + 239 - y),
             * so a column's rows [r0, r1) are the texture's [240 - r1, 240 - r0). */
            for (int x = x0; x < x1; ++x)
            {
                const uint16_t *column = shadow + x * BOTTOM_SIZE;

                if (lit)
                    for (int y = BOTTOM_SIZE - r1; y < BOTTOM_SIZE - r0; ++y)
                        data[CtrVideo_Texel(x, y, 512)] = lit[column[BOTTOM_SIZE - 1 - y]];
                else
                    for (int y = BOTTOM_SIZE - r1; y < BOTTOM_SIZE - r0; ++y)
                        data[CtrVideo_Texel(x, y, 512)] = CtrVideo_Vivid565(column[BOTTOM_SIZE - 1 - y]);
            }
            C3D_TexFlush(&sEmuTex);
            PORT_PROF_END(dFill, PORT_PROF_D_FILL);
            sEmuTexVersion = version;
            sEmuTexGeneration = gCtrVividGeneration;
            sEmuTexLit = lit;
            memcpy(sEmuTexLight, sEmuVividLight, sizeof(sEmuTexLight));
        }
        {
            const Tex3DS_SubTexture part = {(u16)(BOTTOM_WIDTH - from), BOTTOM_SIZE, from / 512.0f, 1,
                                            BOTTOM_WIDTH / 512.0f, 1 - BOTTOM_SIZE / 256.0f};

            SceneOn(sBottom);
            C2D_SceneSize(BOTTOM_SIZE, BOTTOM_WIDTH, true);
            C2D_ViewReset();
            C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
            BlendForget();
            C2D_Flush();
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
            C2D_DrawImageAt((C2D_Image){&sEmuTex, &part}, (float)from, 0, 0, NULL, 1, 1);
            C2D_Flush();
            BlendForget();
        }
    }
    sEmuPending = true;
}

static void EmuBottomTransfer(void)
{
    u32 *fb = (u32 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);

    sEmuPending = false;
    if (!sBottom || !fb || gfxGetScreenFormat(GFX_BOTTOM) != GSP_RGB565_OES) return;
    C3D_SyncDisplayTransfer((u32 *)sBottom->frameBuf.colorBuf, GX_BUFFER_DIM(BOTTOM_SIZE, BOTTOM_WIDTH),
                            fb, GX_BUFFER_DIM(BOTTOM_SIZE, BOTTOM_WIDTH),
                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0)
                            | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565)
                            | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565)
                            | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
    GpuStartEarly();
}

/* The PokéNav's frame on the bottom screen, band by band (sNavMain). */
static void NavCompose(void)
{
    unsigned short first, end;
    int viewY = sViewY;

    /* The bar is on top in the main menu; slid down past half, a help bar. */
    sNavBands = CtrPokenav_Whole() ? sNavWhole : (Reg(0x12) & 511) >= 16 ? sNavSubmenu : sNavMain;
    sNavBandCount = sNavBands == sNavWhole ? 1 : sNavBands == sNavSubmenu ? 3 : 2;
    sNavHeaderTiles[0] = sNavHeaderTiles[1] = 0;
    if (CtrPokenav_HeaderTiles(&first, &end))
    {
        sNavHeaderTiles[0] = first;
        sNavHeaderTiles[1] = end;
    }
    for (unsigned b = 0; b < sNavBandCount; ++b)
    {
        sNavBand = &sNavBands[b];
        sViewY = sNavBand->shift;
        ClipToView();
        /* The bottom screen shows the picture's 240 columns. */
        sClipX0 = 0;
        sClipX1 = 240;
        sClipY0 = sNavBand->screenTop - sViewY;
        sClipY1 = sNavBand->screenBottom - sViewY;
        sNavClip0 = sNavBand->screenTop;
        sNavClip1 = sNavBand->screenBottom;
        C2D_Flush();
        sScissored = true;
        RestoreScissor();
        Compose();
        C2D_Flush();
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        sScissored = false;
    }
    sNavBand = NULL;
    sViewY = viewY;
    ClipToView();
}

/*
 * The PC's boxes (and a summary, and the bag) on the bottom screen: the GBA
 * picture 1:1 in the middle of the whole screen, or of the area left of the
 * column. Around it only the layer at the back goes on - the boxes' scrolling
 * pattern, the bag's stripes, the summary's backdrop; everything else,
 * sprites included, is cut at the picture's edges, where the GBA screen ends
 * and parks what it hides.
 */
#define STORAGE_MARGIN_X ((BOTTOM_WIDTH - 240) / 2)

static void StorageComposePart(int left, int right, int top, int bottom, unsigned exclude)
{
    ClipToView();
    sClipX0 = left;
    sClipX1 = right;
    sClipY0 = top;
    sClipY1 = bottom;
    sLayerExclude = exclude;
    C2D_Flush();
    sScissored = true;
    RestoreScissor();
    Compose();
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    sScissored = false;
    sLayerExclude = 0;
}

/*
 * The bottom screen's light green behind the bag or the party menu, over the
 * whole of its part of the screen: what 3ds_bottom_ui.c draws behind its own
 * screens (DrawSection), faded as their background layer is. The Poké Ball
 * is a texture of its own, made once; the rest are rectangles.
 */
static C3D_Tex sBallTex;
/* When making it last failed (0: never): tried again a couple of seconds on,
 * not given up for the session - linear memory comes back as screens close. */
static uint32_t sBallFailFrame;
static bool sBallFailLogged;
#define BALL_RETRY_FRAMES 120

static uint32_t SectionColour(uint16_t bgr, float fade, bool white)
{
    uint32_t c = CtrVideo_RGBA8(bgr, true);
    float to = white ? 255.0f : 0.0f;
    unsigned r = (unsigned)((c >> 24) * (1.0f - fade) + to * fade + 0.5f);
    unsigned g = (unsigned)(((c >> 16) & 255) * (1.0f - fade) + to * fade + 0.5f);
    unsigned b = (unsigned)(((c >> 8) & 255) * (1.0f - fade) + to * fade + 0.5f);

    return C2D_Color32(r, g, b, 255);
}

static bool BallTexture(void)
{
    const uint8_t *mask = CtrBottom_BallMask();
    const unsigned size = 2 * CTR_SECTION_BALL_RADIUS;
    uint16_t *data;

    if (sBallTex.data) return true;
    if (!mask || (sBallFailFrame && (int32_t)(sStats.frames - sBallFailFrame) < BALL_RETRY_FRAMES)) return false;
    if (!C3D_TexInit(&sBallTex, size, size, GPU_RGBA5551))
    {
        memset(&sBallTex, 0, sizeof(sBallTex));
        sBallFailFrame = sStats.frames | 1;
        if (!sBallFailLogged)
            CtrLog_Write(CTR_LOG_ERROR, "video: no memory for the section's Poke Ball (linear free=%lu); "
                         "tried again every %u frames", (unsigned long)linearSpaceFree(), BALL_RETRY_FRAMES);
        sBallFailLogged = true;
        return false;
    }
    if (sBallFailLogged)
        CtrLog_Write(CTR_LOG_VIDEO, "video: the section's Poke Ball made after all");
    sBallFailFrame = 0;
    sBallFailLogged = false;
    C3D_TexSetFilter(&sBallTex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&sBallTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    data = sBallTex.data;
    for (unsigned y = 0; y < size; ++y)
        for (unsigned x = 0; x < size; ++x)
        {
            uint8_t v = mask[y * size + x];
            data[CtrVideo_Texel(x, y, size)] =
                v ? CtrVideo_RGBA5551(v == 1 ? CTR_SECTION_BALL : CTR_SECTION_BALL_TOP) : 0;
        }
    C3D_TexFlush(&sBallTex);
    return true;
}

static void DrawSectionBackdrop(int marginX, unsigned layer)
{
    const int w = 240 + 2 * marginX, h = 160 + 2 * CTR_STAGE_Y;
    const float x0 = -marginX + CTR_VIEW_X + sLayerShift, y0 = -CTR_STAGE_Y + CTR_VIEW_Y;
    bool white;
    float fade = LayerBrightness(layer, &white);
    uint32_t base = SectionColour(CTR_SECTION_BASE, fade, white);
    uint32_t line = SectionColour(CTR_SECTION_LINE, fade, white);
    uint32_t light = SectionColour(CTR_SECTION_LIGHT, fade, white);

    ViewBase();
    Blend(layer, false, false);
    C2D_DrawRectSolid(x0, y0, 0, w, h, base);
    C2D_DrawRectSolid(x0 + 1, y0 + 1, 0, w - 2, 1, line);
    C2D_DrawRectSolid(x0 + 1, y0 + h - 2, 0, w - 2, 1, line);
    C2D_DrawRectSolid(x0 + 1, y0 + 2, 0, w - 2, 1, light);
    C2D_DrawRectSolid(x0 + 1, y0 + h - 1, 0, w - 2, 1, light);
    C2D_DrawRectSolid(x0 + 1, y0 + 1, 0, 1, h - 2, line);
    C2D_DrawRectSolid(x0 + w - 2, y0 + 1, 0, 1, h - 2, line);
    C2D_DrawRectSolid(x0 + 2, y0 + 1, 0, 1, h - 2, light);
    if (BallTexture())
    {
        const float size = 2 * CTR_SECTION_BALL_RADIUS;
        const Tex3DS_SubTexture all = {(u16)size, (u16)size, 0, 1, 1, 0};
        C2D_ImageTint tint;

        C2D_PlainImageTint(&tint, white ? C2D_Color32(255, 255, 255, 255) : C2D_Color32(0, 0, 0, 255), fade);
        C2D_DrawImageAt((C2D_Image){&sBallTex, &all}, x0 + w / 2 - CTR_SECTION_BALL_RADIUS,
                        y0 + h / 2 - CTR_SECTION_BALL_RADIUS, 0, &tint, 1, 1);
    }
    sStats.tiles += 9;
}

/*
 * Heart & Soul's Pokédex: the light grid its entry screens are drawn over,
 * on past the picture's top and bottom (CtrPokedex_EdgeGrid), lines across
 * at 8 modulo 24 and down at 15, where the info screen's tiles have them.
 */
static void DrawDexEdgeGrid(void)
{
    uint16_t colours[2];
    int where = CtrPokedex_EdgeGrid(colours);
    const float x0 = CTR_VIEW_X + sLayerShift, y0 = CTR_VIEW_Y;
    uint32_t light, line;

    if (!where) return;
    light = CtrVideo_RGBA8(colours[0], true);
    line = CtrVideo_RGBA8(colours[1], true);
    light = C2D_Color32(light >> 24, (light >> 16) & 255, (light >> 8) & 255, 255);
    line = C2D_Color32(line >> 24, (line >> 16) & 255, (line >> 8) & 255, 255);
    ViewBase();
    Blend(3, false, false);
    for (int part = 0; part < 2; ++part)
    {
        int top = part ? 160 : -CTR_STAGE_Y, bottom = part ? 160 + CTR_STAGE_Y : 0;

        if (!(where & (1 << part))) continue;
        C2D_DrawRectSolid(x0, y0 + top, 0, 240, bottom - top, light);
        for (int y = top; y < bottom; ++y)
            if (((y % 24) + 24) % 24 == 8) C2D_DrawRectSolid(x0, y0 + y, 0, 240, 1, line);
        for (int x = 15; x < 240; x += 24)
            C2D_DrawRectSolid(x0 + x, y0 + top, 0, 1, bottom - top, line);
    }
    sStats.tiles += 4;
}

static void StorageCompose(int marginX)
{
    unsigned back = CentredLayers(CentredFillOf(sCentredScreen)) ? CentredLayers(CentredFillOf(sCentredScreen))
                                                                   : 1u << 3;
    unsigned marginsOnly = 63u & ~back;

    if (CentredFillOf(sCentredScreen)->section)
    {
        bool party = sCentredScreen == CTR_CENTRED_PARTY || sCentredScreen == CTR_CENTRED_PARTY_WHOLE;

        /* Nothing goes on past the picture: the green is the margins. */
        DrawSectionBackdrop(marginX, party ? 1 : 2);
        StorageComposePart(0, 240, 0, 160, 0);
        ClipToView();
        return;
    }
    if (TallPicture())
    {
        /* The picture and the lines above it, up to the screen's edge. */
        StorageComposePart(0, 240, -CTR_STAGE_Y, 160, 0);
        ClipToView();
        return;
    }
    StorageComposePart(-marginX, 240 + marginX, -CTR_STAGE_Y, 160 + CTR_STAGE_Y, marginsOnly);
    StorageComposePart(0, 240, 0, 160, 0);
    /* Last: a screen of line windows draws its margins with the picture. */
    if (sCentredScreen == CTR_CENTRED_POKEDEX) DrawDexEdgeGrid();
    ClipToView();
}

int CtrVideo_BottomPictureY(int y)
{
    for (unsigned b = 0; b < sNavBandCount; ++b)
    {
        const NavBand *band = &sNavBands[b];
        int line = y - band->shift;

        if (y < band->screenTop || y >= band->screenBottom) continue;
        /* The header tab lies where it does on the GBA. */
        if (band->top == band->bottom || (line >= band->top && line < band->bottom)) return line;
        return -1;
    }
    return -1;
}

static void SurfaceFilter(GPU_TEXTURE_FILTER_PARAM filter);
#if !CTR_VOXEL_ENABLED
/* The voxel build defines it with the diorama blur (below); the 2D build
 * still filters the battle surface. */
static void SurfaceFilter(GPU_TEXTURE_FILTER_PARAM filter)
{
    C2D_Flush();
    C3D_TexSetFilter(&sSurface, filter, filter);
    C3D_TexBind(0, &sSurface);
}
#endif

/*
 * The summary magnified to the bottom screen's width is 4/3 of its pixels,
 * which a smooth draw smears: the squeezed fonts (a long move's name) are
 * strokes a pixel wide and came out as a blur. It is drawn "sharp bilinear"
 * instead: doubled with whole pixels into this texture, then smoothed down
 * to the screen, so only the edges between pixels blend. In VRAM, which a
 * render target needs; it is let go at the frame after the summary is gone
 * (RenderEye), or when another VRAM request fails (ScaleReclaim), as the
 * battle's surfaces want VRAM too.
 */
static C3D_Tex sScaleTex;
static C3D_RenderTarget *sScaleTarget;
static uint32_t sScaleFailFrame;
/* Its release waits for the next frame to open: C3D_RenderTargetDelete inside
 * an open frame is svcBreak(USERBREAK_PANIC) in citro3d (BandsRelease). */
static bool sScaleReleaseWanted;
static bool sScaleReclaimWanted; /* asked for by a failed VRAM request: kept */
static bool sInFrame;
static bool sScaleLogged;

/*
 * C3D_RenderTargetDelete inside an open frame is svcBreak(USERBREAK_PANIC) in
 * citro3d, which stops the whole program: no watchdog or crash report line
 * can follow. Such a delete is logged and put off to the next frame's start
 * instead (linked with --wrap, Makefile GPUMEM_WRAPPED).
 */
void __real_C3D_RenderTargetDelete(C3D_RenderTarget *target);
static C3D_RenderTarget *sLateDeletes[8];
static unsigned sLateDeleteCount;

void __wrap_C3D_RenderTargetDelete(C3D_RenderTarget *target)
{
    if (target == NULL)
        return;
    if (sInFrame && sLateDeleteCount < sizeof(sLateDeletes) / sizeof(sLateDeletes[0]))
    {
        CtrLog_Write(CTR_LOG_ERROR, "video: render target deleted inside a frame by %08lx; put off to the next frame",
                     (unsigned long)(uintptr_t)__builtin_return_address(0));
        sLateDeletes[sLateDeleteCount++] = target;
        return;
    }
    __real_C3D_RenderTargetDelete(target);
}

static void LateDeletesRun(void)
{
    while (sLateDeleteCount)
        __real_C3D_RenderTargetDelete(sLateDeletes[--sLateDeleteCount]);
}

static void ScaleTargetRelease(void)
{
    if (sScaleTarget) C3D_RenderTargetDelete(sScaleTarget);
    if (sScaleTex.data) C3D_TexDelete(&sScaleTex);
    sScaleTarget = NULL;
    memset(&sScaleTex, 0, sizeof(sScaleTex));
}

static bool ScaleTarget(void)
{
    if (sScaleTarget) { sScaleReleaseWanted = false; return true; }
    if (!sSharpAllowed) return false;
    if (sScaleFailFrame && (int32_t)(sStats.frames - sScaleFailFrame) < 120) return false;
    /* A render target's texture must be in VRAM: Citro3D refuses one in
     * linear memory (hns684's console log: C3D_RenderTargetCreateFromTex
     * failed with 1.6 MiB of linear memory free in one piece). */
    bool texOk = C3D_TexInitVRAM(&sScaleTex, 512, 512, GPU_RGB565);

    if (texOk)
        sScaleTarget = C3D_RenderTargetCreateFromTex(&sScaleTex, GPU_TEXFACE_2D, 0, -1);
    if (sScaleTarget)
    {
        C3D_TexSetFilter(&sScaleTex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&sScaleTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        if (sScaleFailFrame)
            CtrLog_Write(CTR_LOG_VIDEO, "video: the bottom screen's sharp scaling is back (texture in VRAM)");
        else if (!sScaleLogged && CtrLog_DebugMarker())
            CtrLog_Write(CTR_LOG_VIDEO, "video: the bottom screen's sharp scaling made (texture in VRAM)");
        sScaleLogged = true;
        sScaleFailFrame = 0;
        return true;
    }
    ScaleTargetRelease();
    sScaleFailFrame = sStats.frames | 1;
    /* Which step failed, and the largest pieces to be had (the texture wants
     * 512 KiB in one). */
    CtrLog_Write(CTR_LOG_ERROR, "video: no memory for the bottom screen's sharp scaling (%s failed; vram free=%lu "
                 "largest=%lu KiB, linear free=%lu largest=%lu KiB)",
                 texOk ? "C3D_RenderTargetCreateFromTex" : "C3D_TexInitVRAM",
                 (unsigned long)vramSpaceFree(), (unsigned long)(CtrGpuMem_LargestVram() >> 10),
                 (unsigned long)linearSpaceFree(), (unsigned long)(CtrGpuMem_LargestLinear() >> 10));
    return false;
}

/*
 * Another VRAM request failed (3ds_gpumem.c asks before giving up): the scale
 * target's 512 KiB go, outside a frame at once (the request is tried again),
 * inside one at the next frame's start (the request fails this time; a
 * surface is asked for again on a later frame). True when memory was freed.
 */
static bool ScaleReclaim(void)
{
    if (!sScaleTarget || sScaleReclaimWanted) return false;
    if (sInFrame)
    {
        sScaleReclaimWanted = true;
        CtrLog_Write(CTR_LOG_VIDEO, "video: VRAM short; the sharp scaling's texture goes at the next frame");
        return false;
    }
    ScaleTargetRelease();
    sScaleFailFrame = sStats.frames | 1;
    CtrLog_Write(CTR_LOG_VIDEO, "video: VRAM short; the sharp scaling's texture given up");
    return true;
}

#ifdef POKEMON_HNS
/*
 * The intro's curtain over the finished battle screen: WIN0's band, lines
 * first..last of the GBA's 160, as that share of the whole top screen - from
 * its middle line out to both edges, the strip above the picture and the
 * ground under the box opening with the rest. Into the current target, at
 * screen coordinates.
 */
static void CurtainCover(void)
{
    if (!CurtainRegs()) return;
    unsigned v = Reg(0x44), first = v >> 8, last = v & 255;
    const u32 black = C2D_Color32(0, 0, 0, 255);

    if (last > 160 || first > last) last = 160;
    float top = first * (float)CTR_GAME_HEIGHT / 160, bottom = last * (float)CTR_GAME_HEIGHT / 160;

    C2D_ViewReset();
    if (top > 0) C2D_DrawRectSolid(0, 0, 0, CTR_GAME_WIDTH, top, black);
    if (bottom < CTR_GAME_HEIGHT) C2D_DrawRectSolid(0, bottom, 0, CTR_GAME_WIDTH, CTR_GAME_HEIGHT - bottom, black);
    C2D_Flush();
}
#endif

/*
 * A still scene's flash to white over the whole screen. Its picture goes
 * white with its palette; its margins fade into black whatever colour that
 * is (EdgeFade, StageUnderlay), so the flash was a white box in a black
 * frame: the copyright screen after a soft reset (hardware, 2026-11-17).
 * White is added over the margins by how far each point has faded to black,
 * times the flash: where the picture's edge is carried out at full light
 * nothing is added, where it is black the flash alone shows. In the view's
 * coordinates of the surface being drawn (the logical frame, or a screen).
 */
static void StageFlash(void)
{
    unsigned control = Reg(0x50);
    float flash = 0.0f;

    if (!sStage || !sUnderlaid || sStageZoomed || StageUnfaded()) return;
    if (sPaletteFade > 0 && sPaletteFadeColor == 0x7fff) flash = sPaletteFade;
    else if (((control >> 6) & 3) == 2 && (control & 0x3f) == 0x3f) flash = Min(Reg(0x54) & 31, 16) / 16.0f;
    if (flash <= 0.0f) return;
    if (flash > 1.0f) flash = 1.0f;

    u32 full = C2D_Color32(255, 255, 255, (u8)(flash * 255.0f + 0.5f)), none = C2D_Color32(255, 255, 255, 0);
    float x0 = CTR_VIEW_X, x1 = x0 + 240, y0 = CTR_VIEW_Y, y1 = y0 + 160;
    float fx0 = x0 - FADE_ACROSS, fx1 = x1 + FADE_ACROSS, fy0 = y0 - FADE_DOWN, fy1 = y1 + FADE_DOWN;

    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_ZERO, GPU_ONE);
    /* Past the fade: black, so the flash whole. */
    C2D_DrawRectSolid(0, 0, 0, fx0, CTR_GAME_HEIGHT, full);
    C2D_DrawRectSolid(fx1, 0, 0, CTR_GAME_WIDTH - fx1, CTR_GAME_HEIGHT, full);
    C2D_DrawRectSolid(fx0, 0, 0, fx1 - fx0, fy0, full);
    C2D_DrawRectSolid(fx0, fy1, 0, fx1 - fx0, CTR_GAME_HEIGHT - fy1, full);
    /* The fade beside, above and below the picture. */
    C2D_DrawRectangle(fx0, y0, 0, FADE_ACROSS, 160, full, none, full, none);
    C2D_DrawRectangle(x1, y0, 0, FADE_ACROSS, 160, none, full, none, full);
    C2D_DrawRectangle(x0, fy0, 0, 240, FADE_DOWN, full, full, none, none);
    C2D_DrawRectangle(x0, y1, 0, 240, FADE_DOWN, none, none, full, full);
    /* Its corners: the further of the two fades, so two triangles each
     * about the picture's corner, where nothing is added. */
    C2D_DrawTriangle(x0, y0, none, fx0, y0, full, fx0, fy0, full, 0);
    C2D_DrawTriangle(x0, y0, none, fx0, fy0, full, x0, fy0, full, 0);
    C2D_DrawTriangle(x1, y0, none, fx1, y0, full, fx1, fy0, full, 0);
    C2D_DrawTriangle(x1, y0, none, fx1, fy0, full, x1, fy0, full, 0);
    C2D_DrawTriangle(x0, y1, none, fx0, y1, full, fx0, fy1, full, 0);
    C2D_DrawTriangle(x0, y1, none, fx0, fy1, full, x0, fy1, full, 0);
    C2D_DrawTriangle(x1, y1, none, fx1, y1, full, fx1, fy1, full, 0);
    C2D_DrawTriangle(x1, y1, none, fx1, fy1, full, x1, fy1, full, 0);
    C2D_Flush();
    BlendForget();
}

static bool TallPicture(void)
{
    return sBottomInUse && sCentred && sCentredScreen == CTR_CENTRED_TRADE;
}

/*
 * The field's mosaic (REG_MOSAIC's BG size), drawn: the poison step
 * (fldeff_misc.c, Task_FieldPoisonEffect) swells it to 11x11 pixels and back,
 * and the GBA shows the field blocky for a moment. A picture is drawn shrunk
 * by the block size into a small target, one pixel a block, then stretched
 * back over the screen, nearest: each block one colour, from the block's
 * middle where the GBA takes its top left. 1 when there is none.
 */
static C3D_Tex sMosaicTex;
static C3D_RenderTarget *sMosaicTarget;
static bool sMosaicFailed;

static unsigned FieldMosaic(void)
{
    /* A battle transition is drawn by RenderTransition, whose layers take
     * the mosaic one by one (LayerMosaic), as the GBA does: the Blur
     * transition's BG1 to BG3 go blocky and the sprites stay sharp. */
    if (sStage || sCentred || sBattle || sTransition || !CtrGame_IsOverworld()) return 1;
    /* The poison step, or the Blur battle transition (the legendaries' and
     * the dark caves' battles) if it is ever drawn the field's way: BG1 to
     * BG3 mosaic, growing to 16 blocks as the screen fades
     * (battle_transition.c, Blur_Main). */
    if (!CtrGame_FieldPoison() && !((Reg(0x4c) & 0xff) && (Reg(0x0a) & Reg(0x0c) & Reg(0x0e) & 0x40))) return 1;
    return (Reg(0x4c) & 15) + 1;
}

static bool MosaicTarget(void)
{
    if (sMosaicTarget) return true;
    if (sMosaicFailed) return false;
    if (C3D_TexInitVRAM(&sMosaicTex, 256, 128, GPU_RGBA8)
        && (sMosaicTarget = C3D_RenderTargetCreateFromTex(&sMosaicTex, GPU_TEXFACE_2D, 0, -1)))
    {
        C3D_TexSetFilter(&sMosaicTex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&sMosaicTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        return true;
    }
    if (sMosaicTex.data) C3D_TexDelete(&sMosaicTex);
    memset(&sMosaicTex, 0, sizeof(sMosaicTex));
    sMosaicFailed = true;
    CtrLog_Write(CTR_LOG_VIDEO, "mosaic: no VRAM for its target, the poison step shows a white flash");
    return false;
}

/* `image` (a 400x240 picture) onto `target` at (x, 0) in blocks of `n`:
 * copied if `replace`, else blended as the layers are. */
static void MosaicDraw(C3D_RenderTarget *target, C2D_Image image, float x, unsigned n, bool replace)
{
    const unsigned w = (CTR_GAME_WIDTH + n - 1) / n, h = (CTR_GAME_HEIGHT + n - 1) / n;
    const Tex3DS_SubTexture small = {(u16)w, (u16)h, 0, 1, w / 256.0f, 1 - h / 128.0f};

    C2D_Flush();
    BlendForget();
    C2D_TargetClear(sMosaicTarget, 0);
    SceneOn(sMosaicTarget);
    C2D_ViewReset();
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C2D_DrawImageAt(image, 0, 0, 0, NULL, 1.0f / n, 1.0f / n);
    C2D_Flush();
    C3D_FrameSplit(0);
    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    if (replace)
    {
        C3D_AlphaTest(false, GPU_ALWAYS, 0);
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    }
    else
        Blend(5, false, false);
    C2D_DrawImageAt((C2D_Image){&sMosaicTex, &small}, x, 0, 0, NULL, (float)n, (float)n);
    C2D_Flush();
    BlendForget();
}

/*
 * The top screen of the trade's tall picture: the 240 lines above the bottom
 * screen's, the GBA's 240 columns in the middle of its 400. Composed like the
 * bottom screen's part (StorageComposePart), the view moved down by a screen.
 */
static void RenderTallTop(C3D_RenderTarget *target)
{
    const Tex3DS_SubTexture logical = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};
    int viewY = sViewY;

    sParallax = 0;
    sLayerShift = 0;
    BlendForget();
    ColourClear(sLogical, C2D_Color32(0, 0, 0, 255));
    SceneOn(sLogical);
    Blend(5, false, false);
    if (!(Reg(0) & 128))
    {
        sViewY = viewY + CTR_GAME_HEIGHT;
        StorageComposePart(0, 240, -(CTR_GAME_HEIGHT + CTR_STAGE_Y), -CTR_STAGE_Y, 0);
        sViewY = viewY;
        ClipToView();
    }
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    C3D_FrameSplit(0);
    BlendForget();
    ColourClear(target, C2D_Color32(0, 0, 0, 255));
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawImageAt((C2D_Image){&sSurface, &logical}, 0, 0, 0, NULL, 1, 1);
    C2D_Flush();
    C3D_FrameSplit(0);
}

/*
 * hns853: the slot machine (CTR_CENTRED_SLOTS). Cornsmut's cabinet, made with
 * Google Gemini at 2560x1536 and scaled to 400x240 (3ds_slot_cabinet.h),
 * fills the top screen; the GBA picture goes over its window at 1:1 and
 * unfiltered, x 80-319, y 40-199, so every pixel the game draws is one
 * screen pixel. hns856: Cornsmut's third cabinet (Gemini, 2560x1536, its
 * window 1536x1010 at x 512, y 346): fitted by taking 90 plain rows off the
 * hood's top, the window 1.4% taller and the plain base strip under the
 * deck twice as tall, so after the scale the window is the picture's place
 * to the pixel (scripts/gen_slot_cabinet.py's input is the fitted 400x240). The cabinet follows the
 * game's fade to and from black.
 */
static C3D_Tex sCabinetTex;
static bool sCabinetReady, sCabinetFailed;

/*
 * hns855: the cabinet comes alive as the reels start (the game going from
 * the bet to the reels turning): the lever is pulled and springs back (its
 * frames made from the cabinet's own lever, 3ds_slot_lever.h, written into
 * the cabinet's texture), the three buttons light in turn, and a shine runs
 * down both side panels. hns856: the marquee's bulbs flash all the time,
 * faster as the reels start. All of it outside the game's picture.
 */
#define SLOT_ANIM_FRAMES 52
static int sSlotAnim = -1, sSlotLeverShown;
static uint8_t sSlotLastPhase = 0xFF, sSlotLastSettled = 0xFF;

static void SlotLeverShow(int frame)
{
    uint16_t *data = sCabinetTex.data;

    if (frame == sSlotLeverShown)
        return;
    for (unsigned y = 0; y < SLOT_LEVER_H; ++y)
        for (unsigned x = 0; x < SLOT_LEVER_W; ++x)
            data[CtrVideo_Texel(SLOT_LEVER_X + x, SLOT_LEVER_Y + y, 512)] = sSlotLever[frame][y * SLOT_LEVER_W + x];
    C3D_TexFlush(&sCabinetTex);
    sSlotLeverShown = frame;
}

static void SlotAnimStep(const CtrSlotsView *view, bool live)
{
    int t, lever;

    /* hns857: the game passes through other states (CTR_SLOT_BUSY) between
     * the bet and the reels turning, so hns855's "straight from the bet"
     * never matched and the lever never moved. Now: the reels start turning
     * and the last settled phase before them was the bet. */
    if (live && view->phase == CTR_SLOT_STOP && sSlotLastPhase != CTR_SLOT_STOP && sSlotLastSettled == CTR_SLOT_BET)
    {
        sSlotAnim = 0;
        CtrLog_Write(CTR_LOG_VIDEO, "slots: the cabinet's lever pulled as the reels start");
    }
    sSlotLastPhase = live ? view->phase : 0xFF;
    if (!live)
        sSlotLastSettled = 0xFF;
    else if (view->phase != CTR_SLOT_BUSY)
        sSlotLastSettled = view->phase;
    if (sSlotAnim < 0)
    {
        SlotLeverShow(0);
        return;
    }
    t = sSlotAnim++;
    if (sSlotAnim >= SLOT_ANIM_FRAMES)
        sSlotAnim = -1;
    /* Down in 14 frames, held 4, back up in 10. */
    lever = t < 14 ? t / 2 : t < 18 ? SLOT_LEVER_FRAMES - 1
          : t < 28 ? (SLOT_LEVER_FRAMES - 1) - (t - 18) * (SLOT_LEVER_FRAMES - 1) / 9 : 0;
    if (lever < 0) lever = 0;
    SlotLeverShow(lever);
}

static void SlotAnimGlow(void)
{
    static unsigned sTick;
    int t = sSlotAnim - 1;
    unsigned tick = sTick++;
    CtrSlotsView view;
    bool win = CtrSlots_View(&view) && view.winning;

    /* hns860: the bottom screen's bulbs follow these (3ds_bottom_ui.c).
     * hns862: while a win is paid out, all of them flash together, five
     * times a second. */
    gCtrSlotBulbs = (uint8_t)(t >= 0 ? 2 + (unsigned)(t / 3) % 3 : win ? 5 + (tick / 6) % 2 : (tick / 30) % 2);
    {
        static const uint8_t pattern[6] = {1, 2, 4, 7, 0, 7};

        gCtrSlotWinButtons = win ? pattern[(tick / 8) % 6] : 0;
    }
    C2D_Flush();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_SRC_ALPHA, GPU_ONE);
    /* hns856: the marquee's bulbs flash: every other bulb in turn, half a
     * second each, at rest; a fast chase of every third while the reels
     * start (the animation's frames). */
    for (int i = 0; i < SLOT_BULBS; ++i)
    {
        bool on = CtrSlot_BulbLit(i, gCtrSlotBulbs);

        if (on)
            C2D_DrawCircleSolid(sSlotBulbs[i][0], sSlotBulbs[i][1], 0, 4.5f, C2D_Color32(255, 240, 160, 150));
    }
    /* hns863: a win lights the buttons in their pattern. */
    for (int i = 0; i < 3 && gCtrSlotWinButtons; ++i)
        if ((gCtrSlotWinButtons >> i) & 1)
            C2D_DrawEllipseSolid(sSlotButtons[i][0] - 8, sSlotButtons[i][1] - 5, 0, 16, 10,
                                 C2D_Color32(255, 255, 220, 130));
    if (t >= 0)
    {
        /* The buttons, green then yellow then red, 10 frames each. */
        for (int i = 0; i < 3; ++i)
        {
            int b = t - 8 * i;

            if (b >= 0 && b < 10)
                C2D_DrawEllipseSolid(sSlotButtons[i][0] - 8, sSlotButtons[i][1] - 5, 0, 16, 10,
                                     C2D_Color32(255, 255, 220, (u8)(140 - b * 12)));
        }
        /* A shine down both side panels. */
        for (int k = 0; k < 2; ++k)
        {
            int x0 = sSlotPanels[k][0], top0 = sSlotPanels[k][1], height = sSlotPanels[k][3];
            int y = top0 - 2 + t * (height + 12) / 48;
            int top = y < top0 ? top0 : y, bottom = y + 10 > top0 + height ? top0 + height : y + 10;

            if (bottom > top)
                C2D_DrawRectSolid(x0, top, 0, sSlotPanels[k][2], bottom - top, C2D_Color32(255, 250, 210, 70));
        }
    }
    C2D_Flush();
    BlendForget();
}

static uint32_t sCabinetGeneration, sRouletteGeneration, sRouletteWheelGeneration;

static void SlotsCabinetDraw(void)
{
    const Tex3DS_SubTexture picture = {240, 160, CTR_STAGE_X / 512.0f, 1 - CTR_STAGE_Y / 256.0f,
                                       (CTR_STAGE_X + 240) / 512.0f, 1 - (CTR_STAGE_Y + 160) / 256.0f};

    C2D_ViewReset();
    if (!sCabinetReady && !sCabinetFailed)
    {
        if (!C3D_TexInit(&sCabinetTex, 512, 256, GPU_RGB565))
        {
            sCabinetFailed = true;
            CtrLog_Write(CTR_LOG_VIDEO, "slots: no memory for the cabinet; the picture alone");
        }
        else
        {
            memset(sCabinetTex.data, 0, 512 * 256 * sizeof(uint16_t));
            C3D_TexSetFilter(&sCabinetTex, GPU_NEAREST, GPU_NEAREST);
            sCabinetReady = true;
            sCabinetGeneration = gCtrVividGeneration - 1;
            CtrLog_Write(CTR_LOG_VIDEO, "slots: the cabinet round the GBA picture at 1:1 (x 80-319, y 40-199)");
        }
    }
    if (sCabinetReady && sCabinetGeneration != gCtrVividGeneration)
    {
        uint16_t *data = sCabinetTex.data;

        /* Filled again for a new VIVID COLORS level (hns883). */
        for (unsigned y = 0; y < SLOT_CABINET_H; ++y)
            for (unsigned x = 0; x < SLOT_CABINET_W; ++x)
                data[CtrVideo_Texel(x, y, 512)] = CtrVideo_Vivid565(sSlotCabinet[y * SLOT_CABINET_W + x]);
        C3D_TexFlush(&sCabinetTex);
        sCabinetGeneration = gCtrVividGeneration;
    }
    if (sCabinetReady)
    {
        const Tex3DS_SubTexture whole = {SLOT_CABINET_W, SLOT_CABINET_H, 0, 1, SLOT_CABINET_W / 512.0f,
                                         1 - SLOT_CABINET_H / 256.0f};
        CtrSlotsView view;
        C2D_ImageTint tint;
        float dark = 0;

        bool live;

        memset(&view, 0, sizeof(view));
        live = CtrSlots_View(&view);
        if (live && view.fade)
            dark = (view.fade > 16 ? 16 : view.fade) / 16.0f;
        /* hns938 (Cornsmut): the cabinet black until the game is up (it
         * showed bright round a black window for a few frames on the way
         * in, before the game's fade in began). */
        if (!live)
            dark = 1;
        SlotAnimStep(&view, live);
        C2D_PlainImageTint(&tint, C2D_Color32(0, 0, 0, 255), dark);
        Blend(5, false, false);
        C2D_DrawImageAt((C2D_Image){&sCabinetTex, &whole}, 0, 0, 0, &tint, 1, 1);
        if (!dark)
            SlotAnimGlow();
    }
    Blend(5, false, false);
    SurfaceFilter(GPU_NEAREST);
    C2D_DrawImageAt((C2D_Image){&sSurface, &picture}, (CTR_GAME_WIDTH - 240) / 2, (CTR_GAME_HEIGHT - 160) / 2, 0, NULL,
                    1, 1);
}

/*
 * hns888: while a catch's Pokedex page is on the bottom screen (as it was),
 * the top screen shows Cornsmut's Pokedex frame (3ds_dex_frame.h, Gemini)
 * with the caught Pokemon in the frame's black opening (DEX_DISPLAY_*) as on
 * a Game Boy: the page's own sprite, each colour one of Cornsmut's four
 * greens by how light it is among the sprite's colours, doubled, on the
 * lightest green. Before, the top screen kept the battle's last frame. The
 * frame follows the page's fade from black; VIVID COLORS boosts the frame,
 * not the four greens.
 *
 * hns889: the textures in VRAM, filled from copies in ordinary heap through
 * a 16 KiB linear staging block (hns888's linear-memory texture failed in a
 * battle, where linear memory is all taken).
 *
 * hns892: Cornsmut's new frame (Gemini, drawn as pixel art on a 200x120
 * grid; hns890-891's smoothed larger frames looked soft to him) at twice its
 * size with square pixels: sharp on a 3DS and at any size in Azahar. The
 * Game Boy screen is its own texture at 1:1, also square pixels. Both go to
 * VRAM while the page is still black (96 KiB).
 *
 * hns895: Cornsmut: the battle's front sprite again (hns893-894 tried the
 * menu icon), in the Game Boy greens at 2x, with a gentle bob: up and down
 * 2 screen pixels once every 1.5 seconds. The screen's light green is drawn
 * as a plain rectangle and the sprite's own 128x128 square (its background
 * the same green) moves on it, so nothing shows round its edge.
 *
 * hns896: Cornsmut: a shadow under the Pokemon, as in a battle. The screen
 * is its own picture (the light green and an oval in the middle green, on
 * the ground under the sprite's lowest pixel, 70% of the sprite's width -
 * a wide Pokemon like Quilava gets a wide one) that stays still; the
 * Pokemon, its background now clear, bobs over it.
 */
uint8_t CtrPokedex_CaughtMonPicture(uint8_t pixels[64 * 64], uint16_t colours[16], uint8_t *dark, uint16_t *species); /* bool8 */
#define DEX_MON_SIZE 128
#define DEX_MON_X ((DEX_DISPLAY_W - DEX_MON_SIZE) / 2)
#define DEX_MON_Y ((DEX_DISPLAY_H - DEX_MON_SIZE) / 2)
#define DEX_BOB_PIXELS 2.0f
#define DEX_BOB_FRAMES 90

#define DEX_STAGE_BYTES (16 * 1024)
#define DEX_UPLOAD_PER_FRAME (256 * 1024)
#define DEX_TILES_MAX 7

typedef struct
{
    C3D_Tex tex;
    uint16_t *pixels;           /* the texture's contents, tiled, in heap */
    unsigned x, y, w, h;        /* the part of the picture it holds */
    unsigned tw, th;            /* the texture's size */
    GPU_TEXCOLOR format;        /* RGB565, or RGBA5551 for the Pokemon (clear round it) */
    bool made;
} DexTile;

static DexTile sDexTiles[DEX_TILES_MAX];
static unsigned sDexTileCount;   /* the frame, then the Pokemon */
static bool sDexFrameReady, sDexFrameShown;
static uint32_t sDexFrameFailedAt;
static size_t sDexUploaded, sDexTotalBytes, sDexMonFrom;
static uint32_t sDexFrameGeneration;
static uint8_t sDexMonPixels[64 * 64];
static uint16_t sDexMonColours[16];
static bool sDexMonDrawn;

/* Cornsmut's Game Boy greens, darkest first (#081820 #346856 #88C070 #E0F8D0). */
static const uint16_t sDexGreens[4] = {0x08C4, 0x334A, 0x8E0E, 0xE7DA};

#define DEX_FRAME_TILES 1
static DexTile *DexScreenTile(void) { return &sDexTiles[DEX_FRAME_TILES]; }
static DexTile *DexMonTile(void) { return &sDexTiles[DEX_FRAME_TILES + 1]; }
/* RGB565 to RGBA5551, opaque. */
static uint16_t Dex5551(uint16_t c) { return (uint16_t)((c & 0xFFC0) | ((c & 0x1F) << 1) | 1); }

static void DexMonPaint(void)
{
    uint16_t *data = DexMonTile()->pixels;
    float y[16], lo = 2, hi = -1;
    uint8_t shade[16];
    bool used[16] = {false};

    for (unsigned i = 0; i < 64 * 64; ++i)
        used[sDexMonPixels[i]] = true;
    for (unsigned i = 1; i < 16; ++i)
    {
        uint16_t c = sDexMonColours[i];

        y[i] = (0.299f * (c & 31) + 0.587f * ((c >> 5) & 31) + 0.114f * ((c >> 10) & 31)) / 31.0f;
        if (used[i])
        {
            if (y[i] < lo) lo = y[i];
            if (y[i] > hi) hi = y[i];
        }
    }
    /* Light among the sprite's own colours: its outline the darkest green,
     * only its brightest spots the background's. */
    for (unsigned i = 1; i < 16; ++i)
    {
        float t = hi > lo ? (y[i] - lo) / (hi - lo) : 0.5f;

        shade[i] = t < 0.25f ? 0 : t < 0.55f ? 1 : t < 0.85f ? 2 : 3;
    }
    for (unsigned py = 0; py < DEX_MON_SIZE; ++py)
        for (unsigned px = 0; px < DEX_MON_SIZE; ++px)
        {
            int c = sDexMonPixels[(py / 2) * 64 + px / 2];

            data[CtrVideo_Texel(px, py, DEX_MON_SIZE)] = c ? Dex5551(sDexGreens[shade[c]]) : 0;
        }
    /* The screen: the light green, and the shadow on the ground under the
     * sprite's lowest pixel, centred on its width. */
    {
        uint16_t *screen = DexScreenTile()->pixels;
        int left = 64, right = -1, bottom = -1;

        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 64; ++x)
                if (sDexMonPixels[y * 64 + x])
                {
                    if (x < left) left = x;
                    if (x > right) right = x;
                    if (y > bottom) bottom = y;
                }
        for (unsigned i = 0; i < 256 * 256; ++i)
            screen[i] = sDexGreens[3];
        if (bottom >= 0)
        {
            int w = (right - left + 1) * 2 * 7 / 10, h;
            int cx = DEX_MON_X + (left + right + 1), cy = DEX_MON_Y + bottom * 2 + 2;

            if (w < 40) w = 40;
            h = w >= 80 ? 10 : 8;
            for (int yy = -h / 2; yy < h / 2; ++yy)
                for (int xx = -w / 2; xx < w / 2; ++xx)
                {
                    float ex = (float)xx / (w / 2.0f), ey = (yy + 0.5f) / (h / 2.0f);
                    int sx = cx + xx, sy = cy + yy;

                    if (ex * ex + ey * ey <= 1.0f && sx >= 0 && sy >= 0 && sx < DEX_DISPLAY_W && sy < DEX_DISPLAY_H)
                        screen[CtrVideo_Texel(sx, sy, 256)] = sDexGreens[2];
                }
        }
    }
}

/* The frame's tiles from the picture (through VIVID); past the picture's
 * part, its last row and column again, so smoothing takes no black in. */
static void DexFrameFill(void)
{
    const uint16_t *picture = sDexFrame;
    unsigned width = DEX_FRAME_W;

    for (unsigned i = 0; i < DEX_FRAME_TILES; ++i)
    {
        DexTile *t = &sDexTiles[i];

        for (unsigned y = 0; y < t->th; ++y)
            for (unsigned x = 0; x < t->tw; ++x)
            {
                unsigned sx = t->x + (x < t->w ? x : t->w - 1), sy = t->y + (y < t->h ? y : t->h - 1);

                t->pixels[CtrVideo_Texel(x, y, t->tw)] = CtrVideo_Vivid565(picture[sy * width + sx]);
            }
    }
}

static void DexFrameRelease(void)
{
    for (unsigned i = 0; i < sDexTileCount; ++i)
        if (sDexTiles[i].made)
        {
            C3D_TexDelete(&sDexTiles[i].tex);
            sDexTiles[i].made = false;
        }
    sDexFrameReady = false;
}

static void DexTileSet(unsigned i, unsigned x, unsigned y, unsigned w, unsigned h, unsigned tw, unsigned th)
{
    DexTile *t = &sDexTiles[i];

    if (t->pixels && (t->tw != tw || t->th != th))
    {
        free(t->pixels);
        t->pixels = NULL;
    }
    t->x = x; t->y = y; t->w = w; t->h = h; t->tw = tw; t->th = th;
}

/* The frame (200x120 in a 256x128 texture), then the Game Boy screen. */
static void DexLayout(void)
{
    DexTileSet(0, 0, 0, DEX_FRAME_W, DEX_FRAME_H, 256, 128);
    DexTileSet(DEX_FRAME_TILES, 0, 0, DEX_DISPLAY_W, DEX_DISPLAY_H, 256, 256);
    DexTileSet(DEX_FRAME_TILES + 1, 0, 0, DEX_MON_SIZE, DEX_MON_SIZE, DEX_MON_SIZE, DEX_MON_SIZE);
    for (unsigned i = 0; i < DEX_FRAME_TILES + 2; ++i)
        sDexTiles[i].format = i == DEX_FRAME_TILES + 1 ? GPU_RGBA5551 : GPU_RGB565;
    sDexTileCount = DEX_FRAME_TILES + 2;
}

/*
 * hns903: the Old 3DS XL showed the display and the Pokemon but not the frame
 * round them (tile 0), where Azahar shows all three. VRAM is two banks of
 * 3 MiB, and a texture lying across the line between them is suspected of not
 * reaching the GPU whole on real hardware: one that does is made again
 * elsewhere. Each tile is also read back from VRAM once it is all there, and
 * the log says whether it matches.
 */
static unsigned sDexChecked;
#define DEX_VRAM_BANK_LINE ((uintptr_t)OS_VRAM_VADDR + 0x300000u)

static bool DexAcrossBanks(const C3D_Tex *tex, size_t bytes)
{
    uintptr_t a = (uintptr_t)tex->data;

    return a < DEX_VRAM_BANK_LINE && a + bytes > DEX_VRAM_BANK_LINE;
}

static bool DexTexInit(DexTile *t)
{
    size_t bytes = (size_t)t->tw * t->th * sizeof(uint16_t);
    C3D_Tex across;

    if (!C3D_TexInitVRAM(&t->tex, t->tw, t->th, t->format))
        return false;
    if (!DexAcrossBanks(&t->tex, bytes))
        return true;
    /* Kept while another is made, so the new one lands elsewhere. */
    across = t->tex;
    if (!C3D_TexInitVRAM(&t->tex, t->tw, t->th, t->format))
    {
        t->tex = across;
        CtrLog_Write(CTR_LOG_VIDEO, "dex frame: a %ux%u tile lies across the VRAM banks at %p, no room to move it",
                     t->tw, t->th, t->tex.data);
        return true;
    }
    CtrLog_Write(CTR_LOG_VIDEO, "dex frame: a %ux%u tile lay across the VRAM banks at %p; moved to %p",
                 t->tw, t->th, across.data, t->tex.data);
    C3D_TexDelete(&across);
    return true;
}

static void DexCheckTile(unsigned i)
{
    const DexTile *t = &sDexTiles[i];
    size_t bytes = (size_t)t->tw * t->th * sizeof(uint16_t);
    const uint8_t *vram = (const uint8_t *)t->tex.data, *heap = (const uint8_t *)t->pixels;
    size_t at = 0;

    while (at < bytes && vram[at] == heap[at])
        ++at;
    CtrLog_Write(CTR_LOG_VIDEO, "dex frame: tile %u (%ux%u) in VRAM at %p-%p%s: %s", i, t->tw, t->th,
                 t->tex.data, (const void *)(vram + bytes), DexAcrossBanks(&t->tex, bytes) ? " (across the banks)" : "",
                 at == bytes ? "matches" : "differs");
    if (at < bytes)
        CtrLog_Write(CTR_LOG_VIDEO, "dex frame: tile %u first differs at byte %u of %u (VRAM %02x, picture %02x)",
                     i, (unsigned)at, (unsigned)bytes, vram[at], heap[at]);
}

static bool DexMake(void)
{
    sDexTotalBytes = 0;
    sDexChecked = 0;
    for (unsigned i = 0; i < sDexTileCount; ++i)
    {
        DexTile *t = &sDexTiles[i];
        bool frame = i < DEX_FRAME_TILES;

        if (!t->pixels)
            t->pixels = calloc((size_t)t->tw * t->th, sizeof(uint16_t));
        if (!t->pixels || !(t->made = DexTexInit(t)))
        {
            DexFrameRelease();
            return false;
        }
        (void)frame;
        C3D_TexSetFilter(&t->tex, GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&t->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        sDexTotalBytes += (size_t)t->tw * t->th * sizeof(uint16_t);
    }
    /* The screen and the Pokemon, sent again for a new picture. */
    sDexMonFrom = sDexTotalBytes - (256 * 256 + DEX_MON_SIZE * DEX_MON_SIZE) * sizeof(uint16_t);
    sDexFrameReady = true;
    sDexUploaded = 0;
    sDexFrameGeneration = gCtrVividGeneration;
    DexFrameFill();
    /* The Game Boy screen blank (lightest green) until the picture comes. */
    for (unsigned i = 0; i < 256 * 256; ++i)
        DexScreenTile()->pixels[i] = sDexGreens[3];
    memset(DexMonTile()->pixels, 0, DEX_MON_SIZE * DEX_MON_SIZE * sizeof(uint16_t));
    return true;
}

static bool DexFrameMake(void)
{
    DexLayout();
    return DexMake();
}

/*
 * hns904: on the Old 3DS XL the copies came out wrong (hns903's read-back:
 * the frame and the display tiles held other data; the Pokemon, sent last,
 * was right, and showed twice). The GPU runs its queue ahead of the frame
 * here (GpuStartEarly), so a texture copy asked for mid-frame is only queued:
 * reusing or freeing its staging block at once let later chunks overwrite the
 * earlier ones before they were copied. Azahar copies at once and hid it.
 * Now each chunk has its own place in a staging block that is kept until the
 * next frame, when the GPU has finished with it; the read-back is done then.
 */
#define DEX_STAGE_CHUNKS 4
static uint8_t *sDexStage;
static unsigned long sDexStageFrame;
static unsigned sDexCheckDue;

static void DexStageDone(void)
{
    if (sDexStage)
    {
        linearFree(sDexStage);
        sDexStage = NULL;
    }
    for (unsigned i = 0; i < sDexTileCount; ++i)
        if (sDexCheckDue & (1u << i))
            DexCheckTile(i);
    sDexCheckDue = 0;
}

/* Up to DEX_STAGE_CHUNKS more chunks of the tiles towards VRAM, in order;
 * false if no staging block. */
static bool DexUploadSome(size_t budget)
{
    unsigned used = 0;

    (void)budget;
    /* Last frame's copies have run: its block can go. */
    DexStageDone();
    if (sDexUploaded >= sDexTotalBytes)
        return true;
    sDexStage = linearAlloc(DEX_STAGE_BYTES * DEX_STAGE_CHUNKS);
    sDexStageFrame = sStats.frames;
    if (!sDexStage)
        return false;
    while (used < DEX_STAGE_CHUNKS && sDexUploaded < sDexTotalBytes)
    {
        size_t at = sDexUploaded, start = 0;
        unsigned i = 0;

        for (; i < sDexTileCount; ++i)
        {
            size_t bytes = (size_t)sDexTiles[i].tw * sDexTiles[i].th * sizeof(uint16_t);

            if (at < start + bytes)
                break;
            start += bytes;
        }
        {
            size_t in = at - start, bytes = (size_t)sDexTiles[i].tw * sDexTiles[i].th * sizeof(uint16_t);
            size_t chunk = bytes - in < DEX_STAGE_BYTES ? bytes - in : DEX_STAGE_BYTES;
            uint8_t *stage = sDexStage + (size_t)used * DEX_STAGE_BYTES;

            memcpy(stage, (const uint8_t *)sDexTiles[i].pixels + in, chunk);
            GSPGPU_FlushDataCache(stage, chunk);
            C3D_SyncTextureCopy((u32 *)stage, 0, (u32 *)((uint8_t *)sDexTiles[i].tex.data + in), 0, chunk, 8);
            sDexUploaded += chunk;
            ++used;
            /* Read back next frame, once the copy has surely run. */
            if (in + chunk == bytes && !(sDexChecked & (1u << i)))
            {
                sDexChecked |= 1u << i;
                sDexCheckDue |= 1u << i;
            }
        }
    }
    return true;
}

static void DexFrameDraw(C3D_RenderTarget *target)
{
    uint8_t pixels[64 * 64];
    uint16_t colours[16], species = 0;
    uint8_t dark = 16;
    bool mon = CtrPokedex_CaughtMonPicture(pixels, colours, &dark, &species);

    if (!sDexFrameReady && (!sDexFrameFailedAt || sStats.frames - sDexFrameFailedAt >= 30))
    {
        if (!DexFrameMake())
        {
            if (!sDexFrameFailedAt)
                CtrLog_Write(CTR_LOG_VIDEO, "dex frame: no memory for it (VRAM free %lu); trying again",
                             (unsigned long)vramSpaceFree());
            sDexFrameFailedAt = sStats.frames ? sStats.frames : 1;
        }
        else
            sDexFrameFailedAt = 0;
    }
    if (!sDexFrameReady)
        return;
    if (!sDexFrameShown)
    {
        sDexFrameShown = true;
        sDexMonDrawn = false;
        CtrLog_Write(CTR_LOG_VIDEO, "dex frame: shown on the top screen round the caught Pokemon's page (pixel art, 200x120 at 2x)");
    }
    if (sDexFrameGeneration != gCtrVividGeneration)
    {
        DexFrameFill();
        sDexFrameGeneration = gCtrVividGeneration;
        sDexUploaded = 0;
    }
    if (mon && (!sDexMonDrawn || memcmp(pixels, sDexMonPixels, sizeof(pixels)) != 0
                || memcmp(colours, sDexMonColours, sizeof(colours)) != 0))
    {
        memcpy(sDexMonPixels, pixels, sizeof(pixels));
        memcpy(sDexMonColours, colours, sizeof(colours));
        if (!sDexMonDrawn)
            CtrLog_Write(CTR_LOG_VIDEO, "dex frame: species %u's battle sprite in the display, Game Boy greens, bobbing over its shadow", (unsigned)species);
        DexMonPaint();
        sDexMonDrawn = true;
        if (sDexUploaded > sDexMonFrom)
            sDexUploaded = sDexMonFrom;
    }
    if (!DexUploadSome(DEX_UPLOAD_PER_FRAME) && sDexUploaded < sDexTotalBytes)
    {
        static bool said;

        if (!said)
            CtrLog_Write(CTR_LOG_VIDEO, "dex frame: no linear memory to copy it to VRAM; next frame");
        said = true;
    }
    BlendForget();
    ColourClear(target, C2D_Color32(0, 0, 0, 255));
    SceneOn(target);
    C2D_ViewReset();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    /* Black until all of it is in VRAM (the page is still black then). */
    if (sDexUploaded >= sDexTotalBytes && (mon || sDexMonDrawn))
    {
        const float scale = 2.0f;
        const DexTile *f = &sDexTiles[0], *sc = DexScreenTile(), *m = DexMonTile();
        const Tex3DS_SubTexture framePart = {(u16)f->w, (u16)f->h, 0, 1, (float)f->w / f->tw, 1 - (float)f->h / f->th};
        const Tex3DS_SubTexture screenPart = {DEX_DISPLAY_W, DEX_DISPLAY_H, 0, 1, DEX_DISPLAY_W / 256.0f,
                                              1 - DEX_DISPLAY_H / 256.0f};
        const Tex3DS_SubTexture monPart = {DEX_MON_SIZE, DEX_MON_SIZE, 0, 1, 1, 0};
        float bob = DEX_BOB_PIXELS * sinf((float)(sStats.frames % DEX_BOB_FRAMES) * 6.2831853f / DEX_BOB_FRAMES);
        C2D_ImageTint tint;

        C2D_PlainImageTint(&tint, C2D_Color32(0, 0, 0, 255), (dark > 16 ? 16 : dark) / 16.0f);
        Blend(5, false, false);
        C2D_DrawImageAt((C2D_Image){(C3D_Tex *)&f->tex, &framePart}, 0, 0, 0, &tint, scale, scale);
        C2D_DrawImageAt((C2D_Image){(C3D_Tex *)&sc->tex, &screenPart}, DEX_DISPLAY_X, DEX_DISPLAY_Y, 0, &tint, 1, 1);
        /* The Pokemon over its shadow: its clear pixels show the screen. */
        C2D_Flush();
        BlendForget();
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
        C2D_DrawImageAt((C2D_Image){(C3D_Tex *)&m->tex, &monPart}, DEX_DISPLAY_X + DEX_MON_X,
                        DEX_DISPLAY_Y + DEX_MON_Y + (int)roundf(bob), 0, &tint, 1, 1);
    }
    C2D_Flush();
    BlendForget();
}

static void DexFrameGone(void)
{
    /* hns904: a staging block from an earlier frame is done with. */
    if (sDexStage && sStats.frames != sDexStageFrame)
    {
        linearFree(sDexStage);
        sDexStage = NULL;
        sDexCheckDue = 0;
    }
    if (!sDexFrameShown && !sDexFrameReady)
        return;
    /* Its VRAM given back until the next catch. */
    DexFrameRelease();
    sDexFrameFailedAt = 0;
    if (!sDexFrameShown)
        return;
    sDexFrameShown = false;
    sDexMonDrawn = false;
    CtrLog_Write(CTR_LOG_VIDEO, "dex frame: gone from the top screen");
}

/*
 * hns873: the roulette tables (CTR_CENTRED_ROULETTE). hns918: the top screen
 * shows the wheel alone (the game's text box and grid layers left out,
 * RenderEye; its table's sprites hidden, roulette.c CB2_Roulette).
 *
 * hns926 (Cornsmut, Fable): the top screen as the GBA's, everything on the
 * wheel at 1.5x about its centre, at (200, 120):
 * - the table green (82, 156, 49), the game's RGB(10, 19, 6), edge to edge,
 *   with a 3-pixel border (dark, brass, dark);
 * - the game's wheel centre at 1.5x, under the wheel, turning with it;
 * - Cornsmut's wheel (Gemini, 3ds_roulette_art.h, 228 px across, its rings
 *   at the game's wheel's), turned by the game's wheel angle;
 * - each wheel slot's colour flash (and the outer edge's), which the game
 *   does by changing wheel palette colours its BG wheel uses: how far each
 *   colour is from its own is read (roulette.c CtrRoulette_Top) and the slot
 *   lit by that much in white over the new wheel;
 * - the game's Pokemon icons at their own size, 72 px out at the game's
 *   angles;
 * - the game's picture (its balls, Shroomish, Taillow, their shadows) at
 *   1.5x, its backdrop clear;
 * - a ball's drop-in for its first 10 frames, drawn here (display only);
 * - the game's credit box at the top left and ball counter at the top right.
 * The wheel and the green darken with the game's fades; the game's pieces
 * come with them already (its faded palette).
 */
static C3D_Tex sRouletteWheelTex, sRoulettePiecesTex, sRouletteBallTex;
/* hns928 (Cornsmut, Fable): each ball's rolling, display only: its last
 * place on the screen, the direction column it shows (16, 22.5 degrees
 * each, clockwise from up) and the distance it has rolled. */
static struct
{
    bool known;
    float x, y, rolled, ax, ay;
    int column;
} sRouletteRoll[6];
static bool sRouletteReady, sRouletteFailed;
static CtrRouletteTop sRouletteTop;
static float sRouletteCy = 120; /* hns929: the wheel's centre's y, with the game's shake */

#define ROULETTE_WHEEL_X 200
#define ROULETTE_WHEEL_Y 120
#define ROULETTE_SCALE 1.5f
#define ROULETTE_RADIUS 114.0f
#define ROULETTE_ICON_R 72.0f
/* The pieces texture (256 x 128): the centre at 0, 0; the 12 icons from
 * 64, 0 (8 a row); the ball at 192, 0; the shadow at 208, 0; the credit box
 * and ball counter (the game's 64 x 40) at 0, 64. */
#define RP_ICON_X(i) (64 + ((i) % 8) * 16)
#define RP_ICON_Y(i) (((i) / 8) * 16)

bool CtrRoulette_WheelOnly(void)
{
    return sCentred && !sStageZoomed && !sGbaPicture && sCentredScreen == CTR_CENTRED_ROULETTE;
}

static inline uint16_t RouletteTexel(uint16_t c565, bool clear)
{
    uint16_t v = CtrVideo_Vivid565(c565);

    return (uint16_t)((v & 0xFFC0) | ((v & 31) << 1) | (clear ? 0 : 1));
}

static void RoulettePut(const uint16_t *src, int w, int h, int tx, int ty)
{
    uint16_t *data = sRoulettePiecesTex.data;

    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            uint16_t c = src[y * w + x];

            data[CtrVideo_Texel(tx + x, ty + y, 256)] = c == 0x0001 ? 0 : RouletteTexel(c, false);
        }
}

static Tex3DS_SubTexture RouletteSub(int x, int y, int w, int h, int texW, int texH)
{
    return (Tex3DS_SubTexture){(u16)w, (u16)h, x / (float)texW, 1 - y / (float)texH, (x + w) / (float)texW,
                               1 - (y + h) / (float)texH};
}

static uint32_t RouletteDim(uint8_t r, uint8_t g, uint8_t b, float dark, uint8_t a)
{
    float k = 1.0f - dark;

    return C2D_Color32((u8)(r * k), (u8)(g * k), (u8)(b * k), a);
}

/* A ring's piece, r0 to r1 (screen px) from the wheel's centre, from angle
 * a0 to a1 (radians, clockwise from 12 o'clock), in one colour. */
static void RouletteArc(float r0, float r1, float a0, float a1, uint32_t colour)
{
    /* hns931: about 7.5 degrees a step. With 4 steps whatever the span, the
     * outer edge's ring (a whole turn) was drawn as a square: the white
     * diamond, "the line turns into an X" (Cornsmut's video). */
    int steps = (int)(fabsf(a1 - a0) / 0.1309f) + 1;

    for (int i = 0; i < steps; ++i)
    {
        float b0 = a0 + (a1 - a0) * i / steps, b1 = a0 + (a1 - a0) * (i + 1) / steps;
        float s0 = sinf(b0), c0 = cosf(b0), s1 = sinf(b1), c1 = cosf(b1);
        float x00 = ROULETTE_WHEEL_X + r0 * s0, y00 = sRouletteCy - r0 * c0;
        float x01 = ROULETTE_WHEEL_X + r1 * s0, y01 = sRouletteCy - r1 * c0;
        float x10 = ROULETTE_WHEEL_X + r0 * s1, y10 = sRouletteCy - r0 * c1;
        float x11 = ROULETTE_WHEEL_X + r1 * s1, y11 = sRouletteCy - r1 * c1;

        C2D_DrawTriangle(x00, y00, colour, x01, y01, colour, x11, y11, colour, 0);
        C2D_DrawTriangle(x00, y00, colour, x11, y11, colour, x10, y10, colour, 0);
    }
}

/* hns928: every ball, from Cornsmut's silver ball (see below). */
static void RouletteDrawBalls(const CtrRouletteTop *top, const C2D_ImageTint *plain)
{
    /* hns928 (Cornsmut, Fable): every ball from his silver ball's cells, 1:1,
     * at the game's place x 1.5. The column is the direction it moved on the
     * screen since the last frame (the wheel's carrying included), nearest of
     * 16, kept while it does not move, and held unless the direction is 3
     * degrees past the boundary (no flicker on a boundary). The step counts
     * the distance rolled, 8 steps a half turn of a 20 px ball (31.4 px);
     * plain (7) while it is not rolling on its own (in the air of its
     * drop-in, landed, carried by Shroomish or Taillow). */
    for (int i = 0; i < 6; ++i)
    {
        const CtrRouletteBall *b = &top->balls[i];
        float bx, by;
        int step;
        Tex3DS_SubTexture cell;

        if (!b->shown)
        {
            sRouletteRoll[i].known = false;
            continue;
        }
        bx = ROULETTE_WHEEL_X + b->x * ROULETTE_SCALE;
        by = ROULETTE_WHEEL_Y + b->y * ROULETTE_SCALE;
        if (!sRouletteRoll[i].known)
        {
            sRouletteRoll[i].known = true;
            sRouletteRoll[i].rolled = 0;
            sRouletteRoll[i].column = 0;
            sRouletteRoll[i].ax = bx;
            sRouletteRoll[i].ay = by;
        }
        else
        {
            float dx = bx - sRouletteRoll[i].x, dy = by - sRouletteRoll[i].y, d = sqrtf(dx * dx + dy * dy);
            /* hns932: the direction is taken over the last 4 px the ball went,
             * not over one frame. Slowing down at the end, the game's ball
             * moves a pixel across one frame and a pixel down the next, so the
             * one-frame direction swung up to 90 degrees each frame and the
             * line flipped between two cells: the two lines, the "X"
             * (Cornsmut's video, near the end). */
            float ex = bx - sRouletteRoll[i].ax, ey = by - sRouletteRoll[i].ay;

            if (d > 0.01f)
            {
                if (b->rolling && b->dropFrame == 0xFF)
                    sRouletteRoll[i].rolled += d;
            }
            if (ex * ex + ey * ey >= 16)
            {
                float deg = atan2f(ex, -ey) * 57.29578f, centre;

                sRouletteRoll[i].ax = bx;
                sRouletteRoll[i].ay = by;

                if (deg < 0)
                    deg += 360;
                centre = sRouletteRoll[i].column * 22.5f;
                {
                    float off = deg - centre;

                    while (off > 180) off -= 360;
                    while (off < -180) off += 360;
                    if (off > 11.25f + 3 || off < -11.25f - 3)
                        sRouletteRoll[i].column = ((int)(deg / 22.5f + 0.5f)) & 15;
                }
            }
        }
        sRouletteRoll[i].x = bx;
        sRouletteRoll[i].y = by;
        step = b->rolling && b->dropFrame == 0xFF ? ((int)(sRouletteRoll[i].rolled * 8 / 31.4f)) & 7 : 7;
        cell = RouletteSub(sRouletteRoll[i].column * 24, step * 24, 24, 24, 512, 256);
        if (b->dropFrame != 0xFF)
        {
            /* The drop-in: the ball tossed onto the rim from above. u runs
             * 0 to 1 over its 10 frames; size 2x to 1x easing out, height
             * 12 px to 0 easing in, the game's ball shadow (at the ball's
             * true place) faint to full. */
            const Tex3DS_SubTexture shadow = RouletteSub(208, 0, 16, 8, 256, 128);
            float u = b->dropFrame / (float)(10 - 1), size = 1 + (1 - u) * (1 - u), lift = 12 * (1 - u * u);
            C2D_ImageTint shade;

            C2D_PlainImageTint(&shade, C2D_Color32(0, 0, 0, (u8)(255 * (0.15f + 0.45f * u))), 1);
            C2D_DrawImageAt((C2D_Image){&sRoulettePiecesTex, &shadow}, bx - 8 * ROULETTE_SCALE,
                            by - 2 * ROULETTE_SCALE, 0, &shade, ROULETTE_SCALE, ROULETTE_SCALE);
            C2D_DrawImageAt((C2D_Image){&sRouletteBallTex, &cell}, bx - 12 * size, by - lift - 12 * size, 0, plain,
                            size, size);
        }
        else
            C2D_DrawImageAt((C2D_Image){&sRouletteBallTex, &cell}, (int)(bx - 12), (int)(by - 12), 0, plain, 1, 1);
    }
}

static void RouletteFrameDraw(void)
{
    const Tex3DS_SubTexture picture = {240, 160, CTR_STAGE_X / 512.0f, 1 - CTR_STAGE_Y / 256.0f,
                                       (CTR_STAGE_X + 240) / 512.0f, 1 - (CTR_STAGE_Y + 160) / 256.0f};
    CtrRouletteTop *top = &sRouletteTop;
    CtrRouletteView view;
    C2D_ImageTint tint, plain;
    float dark = 0, angle;
    bool have;

    C2D_ViewReset();
    if (!sRouletteReady && !sRouletteFailed)
    {
        if (!C3D_TexInit(&sRouletteWheelTex, 256, 256, GPU_RGBA5551)
         || !C3D_TexInit(&sRoulettePiecesTex, 256, 128, GPU_RGBA5551)
         || !C3D_TexInit(&sRouletteBallTex, 512, 256, GPU_RGBA5551))
        {
            sRouletteFailed = true;
            CtrLog_Write(CTR_LOG_VIDEO, "roulette: no memory for the wheel; the game's picture alone");
        }
        else
        {
            C3D_TexSetFilter(&sRouletteWheelTex, GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetFilter(&sRoulettePiecesTex, GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetFilter(&sRouletteBallTex, GPU_NEAREST, GPU_NEAREST);
            memset(sRoulettePiecesTex.data, 0, 256 * 128 * sizeof(uint16_t));
            sRouletteReady = true;
            sRouletteWheelGeneration = gCtrVividGeneration - 1;
            CtrLog_Write(CTR_LOG_VIDEO, "roulette: top screen as the GBA's: Cornsmut's wheel %dx%d (%.0f px across) at "
                         "(%d, %d), the game's pieces at %.1fx", ROULETTE_WHEEL_D, ROULETTE_WHEEL_D,
                         2 * ROULETTE_RADIUS, ROULETTE_WHEEL_X, ROULETTE_WHEEL_Y, ROULETTE_SCALE);
        }
    }
    if (sRouletteReady && sRouletteWheelGeneration != gCtrVividGeneration)
    {
        uint16_t *data = sRouletteWheelTex.data;

        for (unsigned y = 0; y < ROULETTE_WHEEL_D; ++y)
            for (unsigned x = 0; x < ROULETTE_WHEEL_D; ++x)
            {
                uint16_t c = sRouletteWheel[y * ROULETTE_WHEEL_D + x];

                data[CtrVideo_Texel(x, y, 256)] = c == 0x0001 ? 0 : RouletteTexel(c, false);
            }
        C3D_TexFlush(&sRouletteWheelTex);
        data = sRouletteBallTex.data;
        for (unsigned y = 0; y < ROULETTE_BALLS_H; ++y)
            for (unsigned x = 0; x < ROULETTE_BALLS_W; ++x)
            {
                uint16_t c = sRouletteBalls[y * ROULETTE_BALLS_W + x];

                data[CtrVideo_Texel(x, y, 512)] = c == 0x0001 ? 0 : RouletteTexel(c, false);
            }
        C3D_TexFlush(&sRouletteBallTex);
        sRouletteWheelGeneration = gCtrVividGeneration;
    }
    have = sRouletteReady && CtrRoulette_Top(top);
    /* hns934 (Cornsmut, Fable): no wheel without the game's pieces (the game
     * gone, its fade level reset): black. It flashed back bright for 3
     * frames after the fade out reached black. */
    if (!have || sRouletteExit >= 2)
    {
        C2D_DrawRectSolid(0, 0, 0, 400, 240, C2D_Color32(0, 0, 0, 255));
        return;
    }
    if (have)
    {
        if (top->centreReady)
            RoulettePut(top->centre, 64, 64, 0, 0);
        for (int i = 0; i < 12; ++i)
            if (top->iconShown[i])
                RoulettePut(top->icon[i], 16, 16, RP_ICON_X(i), RP_ICON_Y(i));
        {
            uint16_t *data = sRoulettePiecesTex.data;

            for (int y = 0; y < 8; ++y)
                for (int x = 0; x < 16; ++x)
                    data[CtrVideo_Texel(208 + x, y, 256)] = top->shadow[y * 16 + x] ? 1 : 0;
        }
        RoulettePut(top->hud, CTR_ROULETTE_HUD_W, CTR_ROULETTE_HUD_H, 0, 64);
        C3D_TexFlush(&sRoulettePiecesTex);
    }
    if (CtrRoulette_View(&view) && view.fade)
        dark = (view.fade > 16 ? 16 : view.fade) / 16.0f;
    angle = CtrRoulette_WheelAngle() * 3.14159265f / 180.0f;
    /* hns929 (Fable): the game's screen shake moves everything on the wheel
     * (the wheel, its centre, icons and flash), as it moves the balls and
     * Shroomish in its picture. */
    sRouletteCy = ROULETTE_WHEEL_Y + (have ? top->shakeY * ROULETTE_SCALE : 0);
    C2D_PlainImageTint(&tint, C2D_Color32(0, 0, 0, 255), dark);
    /* hns934 (Cornsmut, Fable): every piece at the fade's level (the centre,
     * icons, balls, credit box and counter stayed bright as the rest went). */
    C2D_PlainImageTint(&plain, C2D_Color32(0, 0, 0, 255), dark);

    /* The table green and its border. */
    C2D_DrawRectSolid(0, 0, 0, 400, 240, RouletteDim(52, 30, 18, dark, 255));
    C2D_DrawRectSolid(1, 1, 0, 398, 238, RouletteDim(233, 195, 121, dark, 255));
    C2D_DrawRectSolid(2, 2, 0, 396, 236, RouletteDim(52, 30, 18, dark, 255));
    C2D_DrawRectSolid(3, 3, 0, 394, 234, RouletteDim(82, 156, 49, dark, 255));
    Blend(5, false, false);
    if (sRouletteReady)
    {
        const Tex3DS_SubTexture disc = RouletteSub(0, 0, ROULETTE_WHEEL_D, ROULETTE_WHEEL_D, 256, 256);

        if (have && top->centreReady)
        {
            const Tex3DS_SubTexture centre = RouletteSub(0, 0, 64, 64, 256, 128);

            C2D_DrawImageAtRotated((C2D_Image){&sRoulettePiecesTex, &centre}, ROULETTE_WHEEL_X, sRouletteCy, 0, angle,
                                   &plain, ROULETTE_SCALE, ROULETTE_SCALE);
        }
        C2D_DrawImageAtRotated((C2D_Image){&sRouletteWheelTex, &disc}, ROULETTE_WHEEL_X, sRouletteCy, 0, angle,
                               &tint, 1, 1);
        if (have)
        {
            /* The slots' flash: slot k is k x 30 degrees clockwise from 12
             * o'clock on the unturned wheel, its colour from 49% to 84% of
             * the radius; the outer edge, the track and rim (84% to 100%). */
            for (int k = 0; k < 12; ++k)
                if (top->flash[k])
                    RouletteArc(0.49f * ROULETTE_RADIUS, 0.84f * ROULETTE_RADIUS,
                                angle + k * 0.5235988f, angle + (k + 1) * 0.5235988f,
                                C2D_Color32(255, 255, 255, (u8)(top->flash[k] * 3 / 5 * (1 - dark))));
            if (top->flash[12])
                RouletteArc(0.84f * ROULETTE_RADIUS, ROULETTE_RADIUS, 0, 6.2831853f,
                            C2D_Color32(255, 255, 255, (u8)(top->flash[12] * 3 / 5 * (1 - dark))));
            Blend(5, false, false);
            for (int i = 0; i < 12; ++i)
                if (top->iconShown[i] && (top->iconX[i] || top->iconY[i]))
                {
                    const Tex3DS_SubTexture icon = RouletteSub(RP_ICON_X(i), RP_ICON_Y(i), 16, 16, 256, 128);
                    float len = sqrtf((float)(top->iconX[i] * top->iconX[i] + top->iconY[i] * top->iconY[i]));
                    float x = ROULETTE_WHEEL_X + top->iconX[i] * ROULETTE_ICON_R / len;
                    float y = sRouletteCy + top->iconY[i] * ROULETTE_ICON_R / len;

                    /* hns927: turned with its slot, as the game turns its icons
                     * (the Pokemon's top towards the rim). */
                    C2D_DrawImageAtRotated((C2D_Image){&sRoulettePiecesTex, &icon}, x, y, 0,
                                           atan2f((float)top->iconX[i], (float)-top->iconY[i]), &plain, 1, 1);
                }
        }
    }
    /* hns929 (Fable): the balls go under Shroomish and Taillow while they
     * are out, as the game's subpriorities put them (the balls 52-57, the
     * Pokemon 50, their shadows 51), over the picture otherwise. */
    if (have && top->clearMonShown)
        RouletteDrawBalls(top, &plain);
    /* The game's picture (Shroomish, Taillow, their shadows) at 1.5x about
     * the wheel's centre, its backdrop clear (it carries the game's shake). */
    Blend(5, false, false);
    SurfaceFilter(GPU_NEAREST);
    C2D_DrawImageAt((C2D_Image){&sSurface, &picture}, ROULETTE_WHEEL_X - 116 * ROULETTE_SCALE,
                    ROULETTE_WHEEL_Y - 80 * ROULETTE_SCALE, 0, NULL, ROULETTE_SCALE, ROULETTE_SCALE);
    if (have && !top->clearMonShown)
        RouletteDrawBalls(top, &plain);
    if (have)
    {
        const Tex3DS_SubTexture credit = RouletteSub(0, 64, 64, 32, 256, 128);
        const Tex3DS_SubTexture counter = RouletteSub(8, 96, 48, 8, 256, 128);

        C2D_DrawImageAt((C2D_Image){&sRoulettePiecesTex, &credit}, 10, 10, 0, &plain, 1, 1);
        C2D_DrawImageAt((C2D_Image){&sRoulettePiecesTex, &counter}, 400 - 10 - 48, 10, 0, &plain, 1, 1);
    }
}

static void RenderEye(C3D_RenderTarget *target, uint32_t clear, float parallax)
{
    const Tex3DS_SubTexture logical = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};
    bool scene = sBattle && sScene;
    bool sharp;

    sParallax = parallax;
    sLayerShift = 0;
    BlendForget();
    /* hns918: the roulette's picture with its backdrop clear, over Cornsmut's wheel. */
    ColourClear(sLogical, target != sBottom && CtrRoulette_WheelOnly() ? clear & 0x00FFFFFFu : clear);
    sIndicatorApartHere = scene;
    if (scene) RenderBattleScene(clear);
    SceneOn(sLogical);
    Blend(5, false, false);
    StageUnderlay();
    if (scene) BattleSkyCompose(true);
#ifdef POKEMON_HNS
    if (scene) BattleGroundCompose();
#endif
    if (scene) BattleIndicatorCompose();
    sIndicatorApartHere = false;
    if (scene) HudDrawCrisp(HUD_SPRITE_DEPTH);
    /* After a scene composed on its own, only the text box is left. */
    if (scene) sLayerExclude = 63 & ~(1u | 32u | BattleBoxLayers());
    /* hns918: the roulette's top screen is the wheel alone: no text box, no
     * grid, and Cornsmut's wheel in place of the game's (RouletteFrameDraw). */
    if (target != sBottom && !scene && CtrRoulette_WheelOnly()) sLayerExclude |= 1u | 2u | 4u;
    if (!(Reg(0) & 128))
    {
        if (target != sBottom) Compose();
        else if (BottomWhole(sCentredScreen)) StorageCompose(STORAGE_MARGIN_X);
        else if (sCentredScreen == CTR_CENTRED_BAG || sCentredScreen == CTR_CENTRED_POKEDEX
                 || sCentredScreen == CTR_CENTRED_PARTY || sCentredScreen == CTR_CENTRED_RADIO) StorageCompose(0);
        else NavCompose();
    }
    sLayerExclude = 0;
    if (target != sBottom && !scene)
    {
        ViewBase();
        StageFlash();
    }
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
#ifdef POKEMON_HNS
    if (scene && target != sBottom) CurtainCover();
#endif
    C3D_FrameSplit(0);

    BlendForget();
    /* The blender on the top screen: at the GBA's size (CTR_BLENDER_NATIVE),
     * or magnified and doubled the same way (below). */
    bool blender = target != sBottom && sCentredScreen == CTR_CENTRED_BLENDER;
    bool blenderSharp = blender && !CTR_BLENDER_NATIVE;

    if (target != sBottom && sScaleTarget && !CtrVideo_BottomScaled() && !blenderSharp) sScaleReleaseWanted = true;
    sharp = (blenderSharp || (target == sBottom && CtrVideo_BottomScaled())) && ScaleTarget();
    if (sharp)
    {
        /* The picture doubled, whole pixels (above ScaleTarget). */
        const Tex3DS_SubTexture picture = {240, 160,
            CTR_STAGE_X / 512.0f, 1 - CTR_STAGE_Y / 256.0f,
            (CTR_STAGE_X + 240) / 512.0f, 1 - (CTR_STAGE_Y + 160) / 256.0f};

        SceneOn(sScaleTarget);
        C2D_ViewReset();
        Blend(5, false, false);
        C2D_DrawImageAt((C2D_Image){&sSurface, &picture}, 0, 0, 0, NULL, 2, 2);
        C2D_Flush();
        BlendForget();
    }
    ColourClear(target, C2D_Color32(0, 0, 0, 255));
    SceneOn(target);
    if (target == sBottom)
    {
        /* The middle 240 columns of the logical frame, or 320 for the boxes:
         * the picture and the margins around it. Tilted as a screen target is. */
        int width = BottomWhole(sCentredScreen) ? BOTTOM_WIDTH : BOTTOM_SIZE;
        const Tex3DS_SubTexture middle = {(u16)width, BOTTOM_SIZE,
            (CTR_GAME_WIDTH - width) / 2 / 512.0f, 1,
            (CTR_GAME_WIDTH + width) / 2 / 512.0f, 1 - BOTTOM_SIZE / 256.0f};

        /* The framebuffer's own measures, as for a screen target. */
        C2D_SceneSize(BOTTOM_SIZE, BOTTOM_WIDTH, true);
        C2D_ViewReset();
        Blend(5, false, false);
        C2D_DrawImageAt((C2D_Image){&sSurface, &middle}, 0, 0, 0, NULL, 1, 1);
        if (CtrVideo_BottomScaled())
        {
            /* The summary over the screen's whole width, magnified as the GBA
             * picture is on the top screen (smooth: 4/3 is no whole number of
             * pixels), its margins left showing in the bands above and below. */
            const Tex3DS_SubTexture picture = {240, 160,
                CTR_STAGE_X / 512.0f, 1 - CTR_STAGE_Y / 256.0f,
                (CTR_STAGE_X + 240) / 512.0f, 1 - (CTR_STAGE_Y + 160) / 256.0f};

            const Tex3DS_SubTexture doubled = {480, 320, 0, 1, 480 / 512.0f, 1 - 320 / 512.0f};

            C2D_Flush();
            if (sharp)
                C2D_DrawImageAt((C2D_Image){&sScaleTex, &doubled}, 0, CTR_BOTTOM_SCALED_Y, 0, NULL,
                                CTR_BOTTOM_SCALE / 2, CTR_BOTTOM_SCALE / 2);
            else
            {
                SurfaceFilter(GPU_LINEAR);
                C2D_DrawImageAt((C2D_Image){&sSurface, &picture}, 0, CTR_BOTTOM_SCALED_Y, 0, NULL,
                                CTR_BOTTOM_SCALE, CTR_BOTTOM_SCALE);
                SurfaceFilter(GPU_NEAREST);
            }
        }
        /* The light of the hour the bottom screen is in (BOTTOM TINT,
         * 3ds_bottom_ui.c): multiplied over the picture. */
        {
            int tint[3];

            if (CtrBottom_GetTint(tint))
            {
                C2D_Flush();
                C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_DST_COLOR, GPU_ZERO, GPU_ZERO, GPU_ONE);
                C2D_DrawRectSolid(0, 0, 0, BOTTOM_SIZE + BOTTOM_WIDTH, BOTTOM_SIZE + BOTTOM_WIDTH,
                                  C2D_Color32((u8)(tint[0] > 255 ? 255 : tint[0]), (u8)(tint[1] > 255 ? 255 : tint[1]),
                                              (u8)(tint[2] > 255 ? 255 : tint[2]), 255));
                C2D_Flush();
                BlendForget();
            }
        }
    }
    else if (!sStageZoomed && !sGbaPicture && sCentredScreen == CTR_CENTRED_SLOTS)
        SlotsCabinetDraw();
    else if (!sStageZoomed && !sGbaPicture && sCentredScreen == CTR_CENTRED_ROULETTE)
        RouletteFrameDraw();
    else if (sStageZoomed || sGbaPicture || sCentredScreen == CTR_CENTRED_ZOOMED
          || sCentredScreen == CTR_CENTRED_BLENDER)
    {
        /* The GBA picture alone, out of the margins composed round it,
         * magnified and centred, smooth as no whole number of pixels fits.
         * A scene shown through window 0 alone with a bar at its top and its
         * bottom (the charge) fills the width, the bars' outer lines cut off;
         * one whose window is open at an edge (the chase, its top bar left
         * where the art cuts Rayquaza's tail off: rayquaza_scene.c,
         * DUO_LOWER) is the window's lines alone, covering the screen, a few
         * columns at its sides cut off; one without is shown whole, fitted
         * to the height. */
        int y0 = 0, y1 = 160;
        float scale = (float)CTR_GAME_HEIGHT / 160.0f;

        /* The whole picture, always, but for the legendaries' cutscenes. */
        if (!sGbaPicture && sCentredScreen != CTR_CENTRED_BLENDER && (Reg(0) & 0xE000) == 0x2000
         && !(Reg(0x4a) & 31))
        {
            unsigned v = Reg(0x44);
            int top = (int)(v >> 8), bottom = (int)(v & 255);

            if (bottom > 160 || top > bottom) bottom = 160;
            scale = (float)CTR_GAME_WIDTH / 240.0f;
            if ((top == 0) != (bottom == 160) && bottom - top >= 16)
            {
                y0 = top;
                y1 = bottom;
                scale = fmaxf(scale, (float)CTR_GAME_HEIGHT / (float)(y1 - y0));
            }
        }
        {
            const Tex3DS_SubTexture picture = {240, (u16)(y1 - y0),
                CTR_STAGE_X / 512.0f, 1 - (CTR_STAGE_Y + y0) / 256.0f,
                (CTR_STAGE_X + 240) / 512.0f, 1 - (CTR_STAGE_Y + y1) / 256.0f};

            C2D_ViewReset();
            Blend(5, false, false);
            if (blender && CTR_BLENDER_NATIVE)
                /* Whole pixels, in the middle of the screen. */
                C2D_DrawImageAt((C2D_Image){&sSurface, &picture}, (CTR_GAME_WIDTH - 240) / 2,
                                (CTR_GAME_HEIGHT - 160) / 2, 0, NULL, 1, 1);
            else if (blender && sharp)
            {
                /* "Sharp bilinear", as the summary on the bottom screen: the
                 * picture doubled with whole pixels, smoothed down to 1.5. */
                const Tex3DS_SubTexture doubled = {480, 320, 0, 1, 480 / 512.0f, 1 - 320 / 512.0f};

                C2D_DrawImageAt((C2D_Image){&sScaleTex, &doubled}, (CTR_GAME_WIDTH - 240 * scale) / 2, 0, 0, NULL,
                                scale / 2, scale / 2);
                C2D_Flush();
            }
            else
            {
                SurfaceFilter(GPU_LINEAR);
                C2D_DrawImageAt((C2D_Image){&sSurface, &picture}, (CTR_GAME_WIDTH - 240 * scale) / 2,
                                (CTR_GAME_HEIGHT - (y1 - y0) * scale) / 2, 0, NULL, scale, scale);
                SurfaceFilter(GPU_NEAREST);
            }
            if (blender) DrawBlenderBox();
        }
    }
    else if (target != sBottom && FieldMosaic() > 1 && MosaicTarget())
        MosaicDraw(target, (C2D_Image){&sSurface, &logical}, 0, FieldMosaic(), false);
    else
    {
        C2D_ViewReset();
        Blend(5, false, false);
        C2D_DrawImageAt((C2D_Image){&sSurface, &logical}, 0, 0, 0, NULL, 1, 1);
    }
    C2D_Flush();
    C3D_FrameSplit(0);
}

/*
 * The battle's sprites in 3D (RenderBattleStereo). The sprites on screen are
 * gathered into groups - those that touch or overlap at about the same
 * depth, like the halves of an info box and its bars - and each group is composed
 * once a frame at SCENE_ZOOM into a slot of its own, packed in shelves into
 * the free part of a surface. Each eye then draws every slot where its group
 * is, displaced by the group's depth. Apart, two sprites that touch each
 * fade to transparent over the bilinear draw's half pixel, which showed on
 * hardware as a line between them; a group is one picture, as the 2D battle
 * composes it, with a GBA pixel of transparent border for that draw, and
 * groups never overlap, so the order they are drawn in does not matter.
 *
 * Where the slots go (sRegions): in the voxel battle, the scene surface's
 * columns past the world's picture (RenderBattleWorld; a move's background
 * shows the 2D battle instead, so the world is the scenery); in the 2D
 * battle, a surface of its own (sSlotTarget, there is VRAM beside the 2D
 * battle), and what does not fit there, or all of them without it, into the
 * scene surface's columns after the scenery.
 */
typedef struct
{
    uint32_t members[4];    /* OAM entries of the group */
    int16_t x, y, w, h;     /* GBA box, clipped to what can be seen */
    int16_t sx, sy;         /* texel of the slot's top-left corner */
    int16_t centre;         /* GBA line the group's depth is taken at */
    uint8_t region;         /* sRegions entry it is in */
    uint8_t nearest, furthest;  /* its members' priorities */
    bool front;             /* in front of the backgrounds before sprites */
    uint8_t patch;          /* nonzero: those backgrounds (Layers bits) over a group */
    uint8_t first;          /* its frontmost OAM entry */
    bool objWin;            /* the OBJ window is over it: drawn at its depth (ObjWindowEye) */
    uint8_t blendBg;        /* backgrounds in front of it that blend with it, in its slot (SlotsCompose) */
} BattleSlot;
static BattleSlot sSlots[128];
static unsigned sSlotCount;
/*
 * Semi-transparent sprites (OBJ mode 1, a move's haze or glow): in no group.
 * In a slot their blend had nothing under it - the slot is cleared, and one
 * bit of alpha cannot keep them see-through - so their frames were composed
 * whole, every sprite flat (26 frames of a move in a test battle). Each is
 * drawn on its own over each eye's picture instead, after the slots, at its
 * depth, blended with what is there as the 2D battle blends it (LooseEye).
 */
/* 16 until hns602: Smog's clouds were more, and the sprites past the 16th put
 * the whole battle into one picture composed every frame ("st-obj": 15 ms a
 * frame on an Old 3DS for the move's four seconds, hns601's log). */
#define LOOSE_MAX 64
static struct { uint8_t index, priority; int16_t x, y, w, h, centre; } sLoose[LOOSE_MAX];
static unsigned sLooseCount;
/* The order the slots are drawn in (SlotsPack): back to front. */
static uint8_t sPlaceOrder[128];
/*
 * The widest and tallest group, in GBA pixels: a move's sprite across both
 * Pokemon would otherwise merge everything on screen into one group wider
 * than any surface has room for. Past it, sprites stay apart and are drawn
 * in the GBA's order (sPlaceOrder). An info box is 128 wide, its two halves
 * and its bars; split, each half was one picture drawn whole over the other,
 * so the empty bar of the right half covered the HP bar and the name.
 */
#define SLOT_GROUP_MAX 136
/*
 * Sprites that touch are one group only at about the same depth
 * (BattleSpriteNear): the opponent's feet touch the player's info box, and
 * merged they took the box's left half to the Pokemon's depth, apart from
 * its right half, and the box out of one piece.
 */
#define SLOT_GROUP_DEPTH 0.25f
static C3D_Tex sSlotTex;
static C3D_RenderTarget *sSlotTarget;
static bool sSlotWanted, sSlotFailed;
static uint32_t sSlotFailFrame;
/* Where this frame's slots can go: target, texture and first free column. */
typedef struct
{
    C3D_RenderTarget *target;
    C3D_Tex *tex;
    int column;
    int end;    /* the first column past the region */
    /* Clear columns kept before `column`, between the slots and what the
     * texture holds beside them (the scenery): a slot is drawn filtered at a
     * fraction of a pixel, and its first column takes up to half of the
     * texel before it. */
    int guard;
} SlotRegion;
#define SLOT_GUARD 2
static SlotRegion sRegions[2];
static unsigned sRegionCount;

/* Outside the frame, beside the scene surface (ScenePrepare). */
static void SlotsRelease(void)
{
    if (sSlotTarget) { ClearWhenMadeForget(sSlotTarget); C3D_RenderTargetDelete(sSlotTarget); }
    if (sSlotTex.data) C3D_TexDelete(&sSlotTex);
    sSlotTarget = NULL;
    memset(&sSlotTex, 0, sizeof(sSlotTex));
}

static void SlotsPrepare(void)
{
    static uint32_t usedFrame;
    bool wanted = sSlotWanted;

    sSlotWanted = false;
    if (wanted) usedFrame = sStats.frames;
    else if (sSlotTarget && (sTransitionRequested || (sVramAsked && !sBattle)
                             || sStats.frames - usedFrame > LAYER_IDLE_FRAMES))
    {
        SlotsRelease();
        CtrLog_Write(CTR_LOG_VIDEO, "VIDEO: 3D battle sprite slots released (VRAM free=%lu)",
                     (unsigned long)vramSpaceFree());
    }
    if (!wanted || sSlotTarget || (sSlotFailed && sStats.frames - sSlotFailFrame < LAYER_RETRY_FRAMES))
        return;
    /*
     * VRAM only (Citro3D draws into nothing else). The 2D battle shows no
     * voxel world, so the atlases of maps off screen may go, as for the scene
     * surface (ScenePrepare). Half the scene surface's width, which holds
     * the usual four groups; the rest go into the scene surface's free
     * columns (SlotsPack). Without it the slots share the scene surface.
     * Never the whole 1024: made so on hardware (after an atlas was released
     * for it), the slots came out as stale VRAM - an old atlas where the
     * info boxes should be - for the whole battle; Azahar does not show it.
     */
    for (unsigned attempt = 0; attempt < 2 && !sSlotTarget; ++attempt)
    {
        unsigned width = SCENE_W / 2;

        /* hns693: 8 bits a channel on a New 3DS, as the scene surface: a
         * patch of the painted battle picture drawn in front of a sprite
         * keeps its colours with the slider up (256 KiB more VRAM). */
        if (C3D_TexInitVRAM(&sSlotTex, width, SCENE_H, CtrPlatform_IsNew3DS() ? GPU_RGBA8 : GPU_RGBA5551)
            && (sSlotTarget = C3D_RenderTargetCreateFromTex(&sSlotTex, GPU_TEXFACE_2D, 0, -1)))
        {
            ClearWhenMade(sSlotTarget);
            break;
        }
        SlotsRelease();
#if CTR_VOXEL_ENABLED
        if (attempt == 0) CtrVoxel_ReleaseIdleVram();
#endif
    }
    if (sSlotTarget)
    {
        C3D_TexSetFilter(&sSlotTex, GPU_LINEAR, GPU_LINEAR);
        C3D_TexSetWrap(&sSlotTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        sSlotFailed = false;
    }
    else
    {
        SlotsRelease();
        sSlotFailed = true;
        sSlotFailFrame = sStats.frames;
    }
    CtrLog_Write(sSlotTarget ? CTR_LOG_VIDEO : CTR_LOG_ERROR,
                 "VIDEO: 3D battle sprite slots %s, %u texels wide (VRAM free=%lu)",
                 sSlotTarget ? "made" : "not made, sharing the scene surface",
                 sSlotTarget ? (unsigned)sSlotTex.width : 0u, (unsigned long)vramSpaceFree());
}

/*
 * The battle's sprites this frame, clipped to what the scene can show, and
 * whether they can be drawn apart from the scenery: none blends with what is
 * under it, and no window cuts them. `furthest` is the
 * priority of the one furthest back.
 */
static void BlendWhy(unsigned kind)
{
    static unsigned logged[6];
    static const char *const names[6] = {"semi-transparent OBJ", "BLDCNT OBJ target", "OBJ window under no group",
                                         "OBJ window cut by WIN0/1", "blended BG in front", "?"};

    ++sBlendWhy[kind];
    if (logged[kind]++ < 6)
        CtrLog_Write(CTR_LOG_VIDEO, "3D battle blend: %s (frame %lu, DISPCNT %04x BLDCNT %04x BLDALPHA %04x "
                     "WININ %04x WINOUT %04x BGCNT %04x %04x %04x %04x drawn %u %u %u)", names[kind],
                     (unsigned long)sStats.frames, Reg(0), Reg(0x50), Reg(0x52), Reg(0x48), Reg(0x4a), Reg(8),
                     Reg(10), Reg(12), Reg(14), sBgDrawn[1], sBgDrawn[2], sBgDrawn[3]);
}

static bool sSlotsToTop = true, sSlotsGrew;

static bool BattleSprites(unsigned *furthest, bool *apart)
{
    int sceneTop = -100000;
    static const uint8_t dimensions[3][4][2] = {
        {{8,8},{16,16},{32,32},{64,64}},
        {{16,8},{32,8},{32,16},{64,32}},
        {{8,16},{8,32},{16,32},{32,64}}
    };
    unsigned display = Reg(0), control = Reg(0x50);
    bool alpha = ((control >> 6) & 3) == 1 && (control & 16);
    int reach = (int)ceilf(BATTLE_SPRITE_DEPTH / sShiftZoom) + 1;
    int top = (int)lroundf((sScenePut.oy - sOffY) / sZoom), bottom = BATTLE_SCENE_BOTTOM;
    /* hns707: up to the screen's top, not the scene surface's: the strip
     * above the surface (BattleSkyCompose) leaves the sprites to the slots
     * once there are any, so a sprite up there - the snow of a snow battle,
     * falling in from above (the user's video, 12-02) - was drawn by
     * neither in 3D. hns709: unless the slots so grown do not fit (then
     * the frame would have drawn every sprite flat, at the scenery's depth,
     * as in a send-out's burst): tried again as before (sSlotsToTop). */
    sSlotsGrew = false;
    if (sSlotsToTop && VIEW_TOP < top)
    {
        sceneTop = top;
        top = VIEW_TOP;
    }
    int left = VIEW_LEFT - reach, right = VIEW_RIGHT + reach;

    sSlotCount = 0;
    sLooseCount = 0;
    *furthest = 0;
    /* The OBJ window is on through every battle (DISPCNT 0xbf40); its own
     * sprites (mode 2) are not drawn by this renderer anyway (DrawObjects).
     * Windows 0 and 1 cut the slots as they cut the screen (SlotsCompose). */
    *apart = true;
    if (!(display & 0x1000)) return false;
    for (unsigned i = 0; i < 128; ++i)
    {
        unsigned attr0 = sMemory.oam[i * 4], attr1 = sMemory.oam[i * 4 + 1], attr2 = sMemory.oam[i * 4 + 2];
        unsigned mode = (attr0 >> 10) & 3, shape = attr0 >> 14;
        bool affine = (attr0 & 0x100) != 0, twice = affine && (attr0 & 0x200);
        int x, y, w, h, full;
        BattleSlot *slot;

        if ((!affine && (attr0 & 0x200)) || shape == 3 || mode >= 2) continue;
        /*
         * An info box drawn from its picture after the slots (HudDrawCrisp):
         * its sprites draw nothing (DrawObjects), so they are in no group.
         * In one, the box was an empty slot that any sprite touching it
         * joined - a thrown ball passing behind it, a ball's particles - and
         * the slot, grown and moved by that sprite, showed on hardware what
         * its texels last held: the box as it was last drawn into the scene,
         * a row of particles (2026-11-15).
         */
        if (sHud && sHudCrisp && sHudOamBox[i] >= 0 && !sHud[sHudOamBox[i]].overlay) continue;
        w = dimensions[shape][attr1 >> 14][0] << twice;
        h = dimensions[shape][attr1 >> 14][1] << twice;
        x = (int)(attr1 & 511);
        y = (int)(attr0 & 255);
        if (x + w > 512) x -= 512;
        if (y + h > 256) y -= 256;
        full = y;
        /* Under the text box and above the screen nothing of it shows. */
        if (y < sceneTop) sSlotsGrew = true;
        if (x < left) { w -= left - x; x = left; }
        if (y < top) { h -= top - y; y = top; }
        if (x + w > right) w = right - x;
        if (y + h > bottom) h = bottom - y;
        if (w <= 0 || h <= 0) continue;
        if (mode == 1 && !alpha && sLooseCount < LOOSE_MAX)
        {
            sLoose[sLooseCount].index = (uint8_t)i;
            sLoose[sLooseCount].priority = (uint8_t)((attr2 >> 10) & 3);
            sLoose[sLooseCount].x = (int16_t)x;
            sLoose[sLooseCount].y = (int16_t)y;
            sLoose[sLooseCount].w = (int16_t)w;
            sLoose[sLooseCount].h = (int16_t)h;
            sLoose[sLooseCount].centre = sOamDepthLine[i] != OAM_DEPTH_OWN ? sOamDepthLine[i]
                                       : (int16_t)(full + (int)(dimensions[shape][attr1 >> 14][1] << twice) / 2);
            ++sLooseCount;
            if (((attr2 >> 10) & 3) > *furthest) *furthest = (attr2 >> 10) & 3;
            continue;
        }
        if (mode == 1 || alpha) { if (*apart) { StereoWhy(0); BlendWhy(alpha ? 1 : 0); } *apart = false; }
        /* Mosaic is not drawn (DrawObjects), composed whole or apart: kept
         * apart, a sprite in it keeps its depth. */
        if (((attr2 >> 10) & 3) > *furthest) *furthest = (attr2 >> 10) & 3;
        slot = &sSlots[sSlotCount++];
        memset(slot->members, 0, sizeof(slot->members));
        slot->members[i >> 5] = 1u << (i & 31);
        slot->x = (int16_t)x;
        slot->y = (int16_t)y;
        slot->w = (int16_t)w;
        slot->h = (int16_t)h;
        slot->nearest = slot->furthest = (uint8_t)((attr2 >> 10) & 3);
        slot->front = false;
        slot->patch = 0;
        slot->objWin = false;
        slot->blendBg = 0;
        slot->first = (uint8_t)i;
        /* The depth of the whole sprite, not of the part on show; a foe's
         * shadow its Pokemon's (sOamDepthLine), so it groups with it. */
        slot->centre = sOamDepthLine[i] != OAM_DEPTH_OWN ? sOamDepthLine[i]
                     : (int16_t)(full + (int)(dimensions[shape][attr1 >> 14][1] << twice) / 2);
    }
    /* Groups: merged while any two touch, each at the depth of its middle. */
    for (bool merged = true; merged; )
    {
        merged = false;
        for (unsigned a = 0; a < sSlotCount && !merged; ++a)
            for (unsigned b = a + 1; b < sSlotCount && !merged; ++b)
            {
                BattleSlot *p = &sSlots[a], *q = &sSlots[b];
                int x0, y0, x1, y1;

                if (p->x > q->x + q->w || q->x > p->x + p->w || p->y > q->y + q->h || q->y > p->y + p->h)
                    continue;
                x0 = p->x < q->x ? p->x : q->x;
                y0 = p->y < q->y ? p->y : q->y;
                x1 = p->x + p->w > q->x + q->w ? p->x + p->w : q->x + q->w;
                y1 = p->y + p->h > q->y + q->h ? p->y + p->h : q->y + q->h;
                if (x1 - x0 > SLOT_GROUP_MAX || y1 - y0 > SLOT_GROUP_MAX) continue;
                if (fabsf(BattleSpriteNear(p->centre) - BattleSpriteNear(q->centre)) > SLOT_GROUP_DEPTH)
                    continue;
                if (q->first < p->first) p->first = q->first;
                for (unsigned m = 0; m < 4; ++m) p->members[m] |= q->members[m];
                if (q->nearest < p->nearest) p->nearest = q->nearest;
                if (q->furthest > p->furthest) p->furthest = q->furthest;
                p->centre = (int16_t)((p->centre * p->w * p->h + q->centre * q->w * q->h)
                                      / (p->w * p->h + q->w * q->h));
                p->x = (int16_t)x0;
                p->y = (int16_t)y0;
                p->w = (int16_t)(x1 - x0);
                p->h = (int16_t)(y1 - y0);
                sSlots[b] = sSlots[--sSlotCount];
                merged = true;
            }
    }
    /* Back to front among themselves, as the GBA layers them: the furthest
     * priority first, then the higher OAM entries (SlotsPlace interleaves
     * them with the groups). */
    for (unsigned i = 1; i < sLooseCount; ++i)
        for (unsigned j = i; j > 0; --j)
        {
            unsigned a = sLoose[j - 1].priority << 8 | sLoose[j - 1].index, b = sLoose[j].priority << 8 | sLoose[j].index;

            if (a >= b) break;
            {
                __typeof__(sLoose[0]) t = sLoose[j];

                sLoose[j] = sLoose[j - 1];
                sLoose[j - 1] = t;
            }
        }
    return sSlotCount > 0 || sLooseCount > 0;
}

/* Loose sprite `l` over an eye's picture, at its depth (sLoose). */
/* Loose sprites drawn / the Compose passes that drew them (logged with the
 * 3D battle's counts). */
static unsigned sLooseDrawn, sLoosePasses;

/*
 * From loose sprite l on, those that follow it, all in one
 * pass: each pass walks the whole frame (Compose), and a thrown ball's
 * particles one by one for each eye were 6.4 ms a frame on an Old 3DS
 * (bs.place, hns598's log). `stop` is the key (priority << 8 | index) the run
 * must stay above, as its callers' loops have it; returns how many it drew.
 */
static unsigned LooseDraw(C3D_RenderTarget *picture, unsigned l, int stop)
{
    bool depth = sSpriteDepth;
    unsigned drawn = 0;
    unsigned exclude = sLayerExclude;
    uint32_t mask[4];

    memcpy(mask, sObjMask, sizeof(mask));
    BlendForget();
    SceneOn(picture);
    ClipToView();
    ViewBase();
    sLayerExclude = 63u & ~16u;
    sObjMaskOn = true;
    memset(sObjMask, 0, sizeof(sObjMask));
    for (; l < sLooseCount; ++l, ++drawn)
    {
        if (drawn && (int)((unsigned)sLoose[l].priority << 8 | sLoose[l].index) <= stop) break;
        sObjMask[sLoose[l].index >> 5] |= 1u << (sLoose[l].index & 31);
    }
    sLooseDrawn += drawn;
    ++sLoosePasses;
    /* Each at its own depth in the one pass (DrawObjects, as the battle
     * composed whole per eye has them): a pass per depth was a pass per
     * sprite for a ball's particles (hns599's log). */
    sSpriteDepth = true;
    Compose();
    C2D_Flush();
    sSpriteDepth = depth;
    sObjMaskOn = false;
    memcpy(sObjMask, mask, sizeof(mask));
    sLayerExclude = exclude;
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    ClipToView();
    BlendForget();
    return drawn;
}

/*
 * Each region's skyline: runs of columns and how far down each is taken.
 * A slot goes where it lies highest, the leftmost of those; it covers the
 * runs under it at its bottom. One slot adds two runs at most.
 */
typedef struct
{
    int16_t x, w, y;
} SlotRun;
static SlotRun sRuns[2][2 * 128 + 2];
static unsigned sRunCount[2];

/* Where a tw x th slot lies highest in the region, or false. */
static bool SlotRunFind(unsigned region, int tw, int th, int *bestX, int *bestY)
{
    const SlotRun *runs = sRuns[region];
    unsigned count = sRunCount[region];
    int end = sRegions[region].end, height = sRegions[region].tex->height;
    bool found = false;

    for (unsigned i = 0; i < count; ++i)
    {
        int x = runs[i].x, y = 0;

        if (x + tw > end) break;
        for (unsigned j = i; j < count && runs[j].x < x + tw; ++j)
            if (runs[j].y > y) y = runs[j].y;
        if (y + th > height) continue;
        if (!found || y < *bestY)
        {
            *bestX = x;
            *bestY = y;
            found = true;
        }
    }
    return found;
}

/* The runs under [x, x + tw) now down to y. */
static void SlotRunCover(unsigned region, int x, int tw, int y)
{
    SlotRun *runs = sRuns[region], kept[2 * 128 + 2];
    unsigned count = sRunCount[region], n = 0;

    for (unsigned i = 0; i < count; ++i)
    {
        int x0 = runs[i].x, x1 = runs[i].x + runs[i].w;

        if (x1 <= x || x0 >= x + tw) { kept[n++] = runs[i]; continue; }
        if (x0 < x) kept[n++] = (SlotRun){(int16_t)x0, (int16_t)(x - x0), runs[i].y};
        if (x0 <= x) kept[n++] = (SlotRun){(int16_t)x, (int16_t)tw, (int16_t)y};
        if (x1 > x + tw) kept[n++] = (SlotRun){(int16_t)(x + tw), (int16_t)(x1 - x - tw), runs[i].y};
    }
    /* Next to each other at the same depth: one run. */
    count = 0;
    for (unsigned i = 0; i < n; ++i)
    {
        if (count && runs[count - 1].y == kept[i].y && runs[count - 1].x + runs[count - 1].w == kept[i].x)
            runs[count - 1].w = (int16_t)(runs[count - 1].w + kept[i].w);
        else
            runs[count++] = kept[i];
    }
    sRunCount[region] = count;
}

/*
 * The slots, tallest first, each into the first region with room for it,
 * as high up as it goes there (the skyline above). Shelves the width of the
 * region needed 652 columns for the second battle's opening - a 128-pixel
 * Pokémon, a 64-pixel one and an info box - where the world beside them
 * leaves 616: the box fits under the smaller Pokémon. Then ordered by
 * region, the order they are composed in (SlotsCompose).
 */
static bool SlotsPack(void)
{
    uint8_t order[128];

    for (unsigned r = 0; r < sRegionCount; ++r)
    {
        sRuns[r][0] = (SlotRun){(int16_t)sRegions[r].column, (int16_t)(sRegions[r].end - sRegions[r].column), 0};
        sRunCount[r] = sRegions[r].end > sRegions[r].column;
    }
    for (unsigned i = 0; i < sSlotCount; ++i)
    {
        unsigned j = i;

        while (j > 0 && sSlots[order[j - 1]].h < sSlots[i].h)
        {
            order[j] = order[j - 1];
            --j;
        }
        order[j] = (uint8_t)i;
    }
    for (unsigned k = 0; k < sSlotCount; ++k)
    {
        BattleSlot *slot = &sSlots[order[k]];
        int tw = (slot->w + 2) * (int)SCENE_ZOOM, th = (slot->h + 2) * (int)SCENE_ZOOM;
        unsigned region = 0;
        int x = 0, y = 0;

        while (region < sRegionCount && !SlotRunFind(region, tw, th, &x, &y)) ++region;
        if (region == sRegionCount) return false;
        SlotRunCover(region, x, tw, y + th);
        slot->region = (uint8_t)region;
        slot->sx = (int16_t)x;
        slot->sy = (int16_t)y;
    }
    for (unsigned i = 1; i < sSlotCount; ++i)
    {
        BattleSlot slot = sSlots[i];
        unsigned j = i;

        while (j > 0 && sSlots[j - 1].region > slot.region)
        {
            sSlots[j] = sSlots[j - 1];
            --j;
        }
        sSlots[j] = slot;
    }
    /*
     * Back to front as the GBA layers sprites: the furthest priority first,
     * and within one the higher OAM entries, which lower ones cover. Groups
     * only overlap when one would have been too big; the patches of
     * backgrounds come in their own pass (SlotsPlace).
     */
    for (unsigned i = 0; i < sSlotCount; ++i)
    {
        unsigned j = i;
        const BattleSlot *slot = &sSlots[i];

        while (j > 0)
        {
            const BattleSlot *before = &sSlots[sPlaceOrder[j - 1]];

            if (before->furthest > slot->furthest
                || (before->furthest == slot->furthest && before->first >= slot->first))
                break;
            sPlaceOrder[j] = sPlaceOrder[j - 1];
            --j;
        }
        sPlaceOrder[j] = (uint8_t)i;
    }
    return true;
}

/* A rectangle of a target set to one colour by drawing it, not clearing:
 * no command split, which with the GPU started early costs a cache flush. */
static void DrawnClear(C3D_RenderTarget *target, uint32_t color, float x, float y, float w, float h)
{
    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    C2D_Flush();
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C2D_DrawRectSolid(x, y, 0, w, h, color);
    C2D_Flush();
    BlendForget();
}

/*
 * hns711: the texel rectangles last frame's slots were composed into. On the
 * console the region's clear below can leave a slot's old texels where
 * nothing is drawn this frame (hns399's note), and a slot put where another
 * group was showed that group: part of Typhlosion's flame in a snowflake's
 * slot at the screen's right edge, for a frame (the user's videos, 12-02,
 * hns709 and hns711t1; SLOTTRACE: the flake's slot in the scene surface's
 * columns where Typhlosion's had been). A slot whose rectangle (and first
 * sprite) is not one of last frame's has its own texels cleared, a small
 * rectangle as below.
 */
static struct { int16_t sx, sy, tw, th; uint8_t region, first; } sSlotsLast[128];
static unsigned sSlotsLastCount;
static uint32_t sSlotsLastFrame;

static bool SlotWasHere(const BattleSlot *slot, int tw, int th)
{
    if (sSlotsLastFrame + 1 != sStats.frames) return false;
    for (unsigned i = 0; i < sSlotsLastCount; ++i)
        if (sSlotsLast[i].region == slot->region && sSlotsLast[i].sx == slot->sx && sSlotsLast[i].sy == slot->sy
            && sSlotsLast[i].tw == tw && sSlotsLast[i].th == th && sSlotsLast[i].first == slot->first)
            return true;
    return false;
}

/* Every slot's sprite into it, undisplaced. */
static void SlotsCompose(void)
{
    float zoom = sZoom, offX = sOffX, offY = sOffY;

    sZoom = SCENE_ZOOM;
    sLayerExclude = 63 & ~(16u | 32u);
    for (unsigned k = 0; k < sSlotCount; ++k)
    {
        const BattleSlot *slot = &sSlots[k];
        const SlotRegion *region = &sRegions[slot->region];
        int tw = (slot->w + 2) * (int)SCENE_ZOOM, th = (slot->h + 2) * (int)SCENE_ZOOM;

        /* A region cleared before its first slot (SlotsPack orders them). */
        if (k == 0 || slot->region != sSlots[k - 1].region)
        {
            C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
            DrawnClear(region->target, 0, region->column - region->guard, 0,
                       region->end - region->column + region->guard, region->tex->height);
            SceneOn(region->target);
            sTargetW = region->tex->width;
            sTargetH = region->tex->height;
            sSurfaceH = region->tex->height;
        }

        /* The slot's own texels cleared as well, a small rectangle drawn as
         * its sprites are: on hardware the region's clear above left texels
         * of slots nothing is drawn into as they were. */
        /* Only a slot that holds an info box (one drawn into the scene): a
         * clear for every slot - a ball's ten particles - cost a draw call
         * and its state changes each, and the game ran slower (hns399). */
        /* And a patch: mostly clear, the background in front of the sprites
         * covering a corner of it or none - a party Pokemon's level-up
         * banner, top right, patched over the player's Pokemon and its box.
         * What the texels held before showed pale through it, the patch's
         * edge a line down the scenery (hardware, 2026-11-15). Few and rare. */
        {
            bool box = slot->patch != 0 || !SlotWasHere(slot, tw, th);

            for (unsigned i = 0; i < 128 && !box && sHud; ++i)
                box = (slot->members[i >> 5] & (1u << (i & 31))) && sHudOamBox[i] >= 0;
            if (box)
            {
                C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
                DrawnClear(region->target, 0, slot->sx, slot->sy, tw, th);
            }
        }

        /* The guard columns beside a slot at the region's first column,
         * cleared as the slot's own texels are above. */
        if (region->guard && slot->sx == region->column)
        {
            C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
            DrawnClear(region->target, 0, slot->sx - region->guard, slot->sy, region->guard, th);
        }

        /* GBA (x - 1, y - 1) on the slot's corner. */
        sOffX = slot->sx - (slot->x - 1) * SCENE_ZOOM;
        sOffY = slot->sy - (slot->y - 1) * SCENE_ZOOM;
        BlendForget();
        Blend(5, false, false);
        sClipX0 = slot->x;
        sClipY0 = slot->y;
        sClipX1 = slot->x + slot->w;
        sClipY1 = slot->y + slot->h;
        C2D_Flush();
        C3D_SetScissor(GPU_SCISSOR_NORMAL, (unsigned)slot->sx, (unsigned)(sSurfaceH - slot->sy - th),
                       (unsigned)(slot->sx + tw), (unsigned)(sSurfaceH - slot->sy));
        memcpy(sObjMask, slot->members, sizeof(sObjMask));
        sObjMaskOn = !slot->patch;
        sLayerExclude = slot->patch ? 63u & ~(slot->patch | 32u) : 63u & ~(16u | 32u);
        /* Through windows 0 and 1, each part of the slot with what its
         * window shows (ComposeBand scissors inside the slot's box). */
        Compose();
        sObjMaskOn = false;
        C2D_Flush();
        if (slot->blendBg && !slot->patch)
        {
            sLayerExclude = 63u & ~slot->blendBg;
            for (unsigned pass = SLOT_BLEND_UNDER; pass <= SLOT_BLEND_OVER; ++pass)
            {
                sSlotBlendPass = pass;
                BlendForget();
                Compose();
                C2D_Flush();
            }
            sSlotBlendPass = SLOT_BLEND_NONE;
            BlendForget();
        }
    }
    for (unsigned k = 0; k < sSlotCount; ++k)
    {
        sSlotsLast[k].sx = sSlots[k].sx;
        sSlotsLast[k].sy = sSlots[k].sy;
        sSlotsLast[k].tw = (int16_t)((sSlots[k].w + 2) * (int)SCENE_ZOOM);
        sSlotsLast[k].th = (int16_t)((sSlots[k].h + 2) * (int)SCENE_ZOOM);
        sSlotsLast[k].region = sSlots[k].region;
        sSlotsLast[k].first = sSlots[k].first;
    }
    sSlotsLastCount = sSlotCount;
    sSlotsLastFrame = sStats.frames;
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    sLayerExclude = 0;
    sZoom = zoom;
    sOffX = offX;
    sOffY = offY;
    sTargetW = CTR_GAME_WIDTH;
    sTargetH = CTR_GAME_HEIGHT;
    sSurfaceH = 256;
    ClipToView();
    BlendForget();
}

/* The slots on `target` for the eye being drawn, each at its group's depth:
 * those behind the backgrounds in front of sprites, or those before them. */
static void SlotsPlaceBegin(C3D_RenderTarget *target)
{
    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_Flush();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
}

static void SlotsPlace(C3D_RenderTarget *target, bool front, bool patches)
{
    float scale = sZoom / SCENE_ZOOM;
    /* The loose sprites, among the groups behind the backgrounds in front. */
    bool loose = !front && !patches && sLooseCount;
    unsigned next = 0;

    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    /*
     * Premultiplied: a slot's clear texels are 0 in colour as in alpha, so
     * where the bilinear draw takes half a sprite's edge texel and half a
     * clear one, it brings half the colour at half the coverage. Weighed by
     * its alpha again, that half colour came out darkened, a dark outline
     * round every sprite that the 2D battle, filtering sprite and scenery
     * together, never had. The alpha is kept whole for the same reason.
     */
    C2D_Flush();
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA,
                   GPU_ONE, GPU_ONE_MINUS_SRC_ALPHA);
    for (unsigned k = 0; k < sSlotCount; ++k)
    {
        const BattleSlot *slot = &sSlots[sPlaceOrder[k]];
        int tw = (slot->w + 2) * (int)SCENE_ZOOM, th = (slot->h + 2) * (int)SCENE_ZOOM;
        C3D_Tex *tex = sRegions[slot->region].tex;

        if (slot->front != front || (slot->patch != 0) != patches) continue;
        /* Those behind the group's frontmost sprite before it. */
        if (loose && next < sLooseCount)
        {
            unsigned key = (unsigned)slot->nearest << 8 | slot->first;
            bool drew = false;

            while (next < sLooseCount && ((unsigned)sLoose[next].priority << 8 | sLoose[next].index) > key)
            {
                C2D_Flush();
                next += LooseDraw(target, next, (int)key);
                drew = true;
            }
            if (drew) SlotsPlaceBegin(target);
        }
        const Tex3DS_SubTexture cut = {(u16)tw, (u16)th, slot->sx / (float)tex->width,
            1 - slot->sy / (float)tex->height, (slot->sx + tw) / (float)tex->width,
            1 - (slot->sy + th) / (float)tex->height};

        C2D_DrawImageAt((C2D_Image){tex, &cut},
                        (slot->x - 1) * sZoom + sOffX
                            + (slot->patch ? BattleSceneryShift()
                                                           : BattleSpriteShift(slot->centre)),
                        (slot->y - 1) * sZoom + sOffY, 0, NULL, scale, scale);
    }
    C2D_Flush();
    while (loose && next < sLooseCount)
        next += LooseDraw(target, next, -1);
    BlendForget();
}

/*
 * The voxel battle's world for one eye: its finished picture (`world`,
 * RenderBattleWorld) copied - not blended: the blur, glow and shadows left
 * its alpha below one, which blended came out as black shadows and a dark
 * band - BATTLE_BACK_DEPTH behind the screen in whole pixels, its edge
 * columns as they are under where the displaced edge leaves none.
 */
static void BattleWorldEye(C3D_RenderTarget *target, C3D_Tex *world)
{
    const Tex3DS_SubTexture whole = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / (float)world->width, 1 - CTR_GAME_HEIGHT / (float)world->height};
    /* Stretched across by the shift, so that both edges stay covered: the
     * strip the shift uncovered used to be filled with the picture's edge
     * columns, which stood out as a line down the screen's side whenever
     * the picture's edge held something dark (a map's end, a wall). A few
     * per cent across, nothing at the middle where the Pokémon stand. */
    float shift = BattleSceneryShift(), reach = fabsf(shift);
    float scaleX = (CTR_GAME_WIDTH + 2.0f * reach) / CTR_GAME_WIDTH;

    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    C2D_Flush();
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    /* Nearest: the picture stays pixel-sharp, a column doubled now and then. */
    if (world == &sSceneTex) SceneTexFilter(GPU_NEAREST);
    C2D_DrawImageAt((C2D_Image){world, &whole}, shift - reach, 0, 0, NULL, scaleX, 1);
    if (world == &sSceneTex) SceneTexFilter(GPU_LINEAR);
    C2D_Flush();
    BlendForget();
}

/* The text box (BG0) alone into the logical surface, cleared transparent. */
static void BattleTextCompose(bool drawnClear)
{
    sTextAbove = false;
    if (drawnClear) DrawnClear(sLogical, 0, 0, 0, 512, 256);
    else
    {
        BlendForget();
        ColourClear(sLogical, 0);
        sSceneOn = NULL;
    }
    SceneOn(sLogical);
    Blend(5, false, false);
    sLayerExclude = 63 & ~(1u | 32u | BattleBoxLayers());
    if (!(Reg(0) & 128)) Compose();
    sLayerExclude = 0;
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
}

/*
 * Both eyes of a battle (see BATTLE_BACK_DEPTH). `world` is the voxel
 * battle's finished world, NULL for the 2D battle.
 */
/* The stereo battle's scene composed whole, its sprites at the scenery's depth. */
static bool sHudFlatScene;

/* sdmc:/3ds/hns3ds/full3d.txt: an Old 3DS's battle with each Pokemon at its
 * own depth, as a New 3DS's, to measure it (hns589). */
/* Since hns599 an Old 3DS's battle has each Pokemon at its own depth as a
 * New 3DS's does (60 fps in hns598's log); sdmc:/3ds/hns3ds/flat3d.txt
 * brings back the cheaper picture, the whole scene behind the screen. */
static bool FullStereoAsked(void)
{
    static int asked = -1;

    if (asked < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/flat3d.txt", "rb");

        asked = f == NULL;
        if (f) fclose(f);
        if (!asked) CtrLog_Write(CTR_LOG_VIDEO, "flat3d.txt: the battle's 3D as one picture on this console");
    }
    return asked != 0;
}

/* Frames whose strip above the picture / ground beside the text box were
 * composed once for both eyes (logged with the 3D battle's counts). */
static unsigned sStripsOnce[2];

/*
 * The text box and the two strips kept from one frame to the next (hns618,
 * Old 3DS): they are composed into the logical surface once for both eyes,
 * and nothing else of a 3D battle's frame writes there, so while what they
 * are made of stands - the registers, the scanline scrolls, where the scene
 * is put, the palettes, the BG half of VRAM - last frame's are this frame's.
 * They were composed again every frame: 2.8 ms of an Old 3DS XL's 7 ms of
 * drawing in a 3D battle with nothing moving (hns613's log, bs.text), and
 * what put the frame a battle menu opens (its bottom screen redrawn, 5-7 ms)
 * over the 16.7.
 */
static struct
{
    bool on, skyOnce, groundOnce, textAbove;
    uint32_t key, token, frame;
    /* The text box's own key (TextKeepKey's textOnly). */
    uint32_t textKey;
    /* The BG banks its tiles are in (sBankSeen), and the text box's own. */
    uint32_t banks;
    /* The strips without their layers' tints, and what each layer drew of
     * them (tiles), to know the tint they are put down with. */
    bool stripDefer;
    unsigned stripDrawn[4];
    float skyBottom, groundTop, groundFrom;
} sTextKept;
static unsigned sTextKeptFrames, sTextMadeFrames, sBoxKeptFrames;
/* hns777: frames whose strips stood while the text box alone was composed
 * again (a message printing), and those that found text above the box's
 * band and were composed whole after all. */
static unsigned sBoxOnlyFrames, sBoxOnlyAbove;

/* sdmc:/3ds/hns3ds/noboxonly.txt: the box and strips composed together again
 * whenever the box's tiles change, as before hns777. */
static bool sBoxOnlyTourOff;
void CtrVideo_SetBoxOnly(bool on) { sBoxOnlyTourOff = !on; }

static bool BoxOnlyOff(void)
{
    static int off = -1;

    if (sBoxOnlyTourOff) return true;
    if (off < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/noboxonly.txt", "rb");

        off = f != NULL;
        if (f) fclose(f);
        CtrLog_Write(CTR_LOG_VIDEO, off ? "noboxonly.txt: the battle's text box and strips composed together"
                                        : "the battle's text box composed alone while it prints (noboxonly.txt turns this off)");
    }
    return off > 0;
}
static unsigned sTextWhy[8], sTextWhyBlock;
/* tour.txt's textkeep=0 (sTextKeepOff): composed every frame as before, to
 * compare. */
/* An Old 3DS's battle with the slider down through the 3D battle's path, one
 * eye and no depth (hns618): the scenery, the text box and the strips are
 * kept there, where the 2D path composes the whole scene again every frame
 * (4.1 against 2.5 ms a frame in the emulator, sprites and all). */
static bool sStereoOneEye;
/* Off unless asked for - sdmc:/3ds/hns3ds/fastbattle.txt, or tour.txt's
 * flatbattle=1: its picture is the 2D path's but for a line or two (the
 * Pokemon a pixel off, the three rows under the text box), and it has not run
 * on a console. */
static int sFlatBattleTry = -1;
void CtrVideo_SetFlatBattle(bool on) { sFlatBattleTry = on; }

static bool FlatBattleAsked(void)
{
    /* hns756 (the user's choice 01:15, Fable 01:10): on by default - the
     * path every near-60 console run was made on; sdmc:/3ds/hns3ds/
     * nofastbattle.txt turns it off (fastbattle.txt still reads as on). */
    if (sFlatBattleTry < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/nofastbattle.txt", "rb");

        sFlatBattleTry = f == NULL;
        if (f) fclose(f);
        CtrLog_Write(CTR_LOG_VIDEO, sFlatBattleTry ? "the battle with the slider down through the 3D battle's path (one eye; nofastbattle.txt turns it off)"
                                                   : "nofastbattle.txt: the battle with the slider down through the 2D path");
    }
    return sFlatBattleTry > 0;
}
void CtrVideo_SetTextKeep(bool on) { sTextKeepOff = !on; }

/* `defer`: the strips are composed without the held banks' tints, which
 * StripPut gives them (sStripPutTint). */
/* `textOnly`: what the text box alone is made of - not the other layers'
 * registers, which only the strips are drawn from. */
static uint32_t TextKeepKey(bool any, bool scenery, bool above, bool defer, bool textOnly)
{
    uint32_t h = 0x811c9dc5u;
    union { float f; uint32_t u; } v[] = {{sZoom}, {sOffX}, {sOffY}, {sPaletteFade}, {sScenePut.ox},
                                          {sScenePut.oy}, {sScenePut.scale}};

    for (unsigned i = 0; i < sizeof(v) / sizeof(v[0]); ++i)
        h = SceneCacheMix(h, v[i].u);
    h = SceneCacheMix(h, sPaletteFadeColor);
    /* The held banks' tints are in the strips' picture, unless left out. */
    for (unsigned bg = 0; bg < 4 && !textOnly; ++bg)
        h = SceneCacheMix(h, defer ? 0x7e57u : sLayerTintY[bg] | (uint32_t)sLayerTintTo[bg] << 8);
    h = SceneCacheMix(h, (uint32_t)sViewX);
    h = SceneCacheMix(h, (uint32_t)sViewY);
    h = SceneCacheMix(h, (uint32_t)sScenePut.left);
    h = SceneCacheMix(h, (uint32_t)sScenePut.top);
    h = SceneCacheMix(h, (uint32_t)sScenePut.width);
    h = SceneCacheMix(h, (uint32_t)sScenePut.height);
    h = SceneCacheMix(h, (uint32_t)sSceneColumn);
    if (textOnly)
    {
        h = SceneCacheMix(h, scenery ? 2u : 0u);
        h = SceneCacheMix(h, BattleBoxLayers());
        h = SceneCacheMix(h, (uint32_t)BattleSceneBottom());
        for (unsigned offset = 0; offset < 0x5e; offset += 2)
        {
            /* BG1-3's control and scroll. */
            if ((offset >= 0x0a && offset <= 0x0e) || (offset >= 0x14 && offset <= 0x1e)) continue;
            h = SceneCacheMix(h, Reg(offset));
        }
        h = SceneCacheMix(h, sLineMask & 3u);
        for (unsigned r = 0; r < 2; ++r)
            if (sLineMask & (1u << r))
                for (unsigned y = 0; y < sLineCount && y < LINE_MAX; ++y)
                    h = SceneCacheMix(h, sLineScroll[r][y]);
        return h;
    }
    h = SceneCacheMix(h, (any ? 1u : 0u) | (scenery ? 2u : 0u) | (above ? 4u : 0u));
    h = SceneCacheMix(h, BattleBoxLayers() | BattleWaveLayers() << 8 | BattleScreenLayers() << 16);
    h = SceneCacheMix(h, (uint32_t)BattleSceneBottom());
    /* Every register the compositor reads, the text box's own included. */
    for (unsigned offset = 0; offset < 0x5e; offset += 2)
        h = SceneCacheMix(h, Reg(offset));
    h = SceneCacheMix(h, sLineMask);
    h = SceneCacheMix(h, sLineCount);
    for (unsigned r = 0; r < 8; ++r)
        if (sLineMask & (1u << r))
            for (unsigned y = 0; y < sLineCount && y < LINE_MAX; ++y)
                h = SceneCacheMix(h, sLineScroll[r][y]);
    return h;
}
/* A whole frame's scenery not drawn alone first (hns603): frames, and those
 * that turned out not to need the whole. */
static bool sStereoWholeLast;
static unsigned sStereoPlanned[2];

/* A shown sprite has lines above `line` (the wrapped ones count). */
static bool SpritesAbove(int line)
{
    for (unsigned i = 0; i < 128; ++i)
    {
        unsigned attr0 = sMemory.oam[i * 4];

        if (!(attr0 & 0x100) && (attr0 & 0x200)) continue;
        if ((int)(attr0 & 255) < line || (attr0 & 255) > ((attr0 & 0x300) == 0x300 ? 128u : 192u)) return true;
    }
    return false;
}
static bool sGroundWhy;

/*
 * Rows of the logical surface (from `from`, `height` of them) onto an eye at
 * line `to`, set across by `shift`; the columns the shift leaves bare take
 * the rows' edge.
 */
static struct { bool on; C2D_ImageTint tint; } sStripPutTint;
static unsigned sStripsTinted;

static void StripPut(C3D_RenderTarget *picture, float from, float height, float to, float shift)
{
    const C2D_ImageTint *tint = sStripPutTint.on ? &sStripPutTint.tint : NULL;

    const float t0 = 1 - from / 256.0f, t1 = 1 - (from + height) / 256.0f;
    const Tex3DS_SubTexture strip = {CTR_GAME_WIDTH, (u16)height, 0, t0, CTR_GAME_WIDTH / 512.0f, t1};

    SceneOn(picture);
    C2D_ViewReset();
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    Blend(5, false, false);
    C2D_DrawImageAt((C2D_Image){&sSurface, &strip}, shift, to, 0, tint, 1, 1);
    if (shift > 0)
    {
        const Tex3DS_SubTexture edge = {1, (u16)height, 0.5f / 512.0f, t0, 0.5f / 512.0f, t1};

        C2D_DrawImageAt((C2D_Image){&sSurface, &edge}, 0, to, 0, tint, shift, 1);
    }
    else if (shift < 0)
    {
        const Tex3DS_SubTexture edge = {1, (u16)height, (CTR_GAME_WIDTH - 0.5f) / 512.0f, t0,
            (CTR_GAME_WIDTH - 0.5f) / 512.0f, t1};

        C2D_DrawImageAt((C2D_Image){&sSurface, &edge}, CTR_GAME_WIDTH + shift, to, 0, tint, -shift, 1);
    }
    C2D_Flush();
}

/* Where the slots may go this frame (SlotsPack). */
static void SlotRegionsSet(bool scenery, bool world)
{
    int after = (sScenePut.width + 7) & ~7;

    sRegionCount = 0;
    if (scenery && !world && sSlotTarget)
        sRegions[sRegionCount++] = (SlotRegion){sSlotTarget, &sSlotTex, 0, sSlotTex.width, 0};
    /* Beside the scenery, two clear columns between them: the slot put
     * at the region's first column had the scenery's last one down its
     * left edge, a pale line down the picture wherever it was drawn - a
     * party Pokemon's level-up banner, whose patches fill the slots'
     * own texture and send the last slot here (hardware, 2026-11-15). */
    sRegions[sRegionCount++] = (SlotRegion){sScene, &sSceneTex,
        sSceneColumn + (scenery ? after + SLOT_GUARD : 0), SCENE_W, scenery ? SLOT_GUARD : 0};
}

static void RenderBattleStereo(uint32_t clear, float slider, C3D_Tex *world)
{
    const Tex3DS_SubTexture logical = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};
    unsigned control = Reg(0x50), furthest;
    bool apart, any, scenery = true;
    /* The text box once, unless it blends with the scene under it. */
    bool textOnce = !(((control >> 6) & 3) == 1 && (control & 1));

    /* Not for the battle over the voxel world, which shares the scene surface
     * on its few frames here (a move's background, its last frame): made then,
     * the slots took the field's atlases with them, and the field came back
     * in 2D. Nor for a frame showing no sprite. */
#if CTR_VOXEL_ENABLED
    if (!world && (Reg(0) & 0x1000) && !CtrVoxel_InBattle()) sSlotWanted = true;
#else
    if (!world && (Reg(0) & 0x1000)) sSlotWanted = true;
#endif
    bool planned = false;
    PORT_PROF_BEGIN(bsPrep);

    sSceneOn = NULL;
    sParallax = 0;
    sLayerShift = 0;
    sHudFlatScene = false;
    /* The scenery and the slots past the world's picture (RenderBattleWorld). */
    sSceneColumn = world ? WORLD_COLUMNS + WORLD_GAP : 0;
    BlendForget();
    /* The scene's placement first: the sprites are clipped to it. */
    sObjWinSlotted = sObjWin.ready;
    {
        PORT_PROF_BEGIN(bsCompose);
        /*
         * After a frame composed whole (below), only the placement: that
         * frame's scenery was drawn here without its sprites and then again
         * with them, 4.6 ms each on an Old 3DS - Smog's four seconds at 15 ms
         * a frame (hns602's log; a Pokemon moved onto a background with
         * see-through sprites over it). This frame is composed whole too,
         * whatever its sprites turn out to be; the next starts as usual.
         */
        planned = sStereoWholeLast && !world;
        sSceneCacheAllowed = true;
        sScenePlanOnly = planned;
        BattleSceneCompose(BATTLE_STEREO_MARGIN, 16u);
        sScenePlanOnly = false;
        sSceneCacheAllowed = false;
        PORT_PROF_END(bsCompose, PORT_PROF_BS_COMPOSE);
    }
    PORT_PROF_BEGIN(bsSprites);
    HudCoverUpdate();
    /* hns710: slots grown up to the screen's top (hns707, the snow) that do
     * not fit in the final pack below, patches included, are built again as
     * before hns707, clipped to the scene surface's top, rather than the
     * frame's sprites all drawn flat (a send-out's burst, hns708 in Azahar).
     * hns709 tried a pack here, before the patches were added (Fable 12-02
     * 07:40). Without the growth the build ends as it always has. */
slots:
    any = BattleSprites(&furthest, &apart);
    sSlotsToTop = true;
    /* An Old 3DS: the scene composed whole, put behind the screen at the
     * scenery's depth in each eye (the path below for a battle that cannot be
     * split). Each Pokemon at its own depth was 13 ms of drawing a frame
     * there, half the frames dropped with the slider up (hns587); this is
     * about the 2D battle's cost. The sprites lose their own depth. */
    if (!world && !CtrPlatform_IsNew3DS() && !FullStereoAsked())
        apart = false;
    if (sObjWinSlotted)
    {
        /* The group the window's box is inside of, as far as it shows; with
         * none, all composed whole as before, the window with the scenery. */
        BattleSlot *under = NULL;
        int wx0 = sObjWin.x0, wy0 = sObjWin.y0, wx1 = sObjWin.x1, wy1 = sObjWin.y1;
        int top = (int)lroundf((sScenePut.oy - sOffY) / sZoom);

        if (wy0 < top) wy0 = top;
        if (wy1 > BATTLE_SCENE_BOTTOM) wy1 = BATTLE_SCENE_BOTTOM;
        for (unsigned k = 0; k < sSlotCount && wx0 < wx1 && wy0 < wy1; ++k)
        {
            BattleSlot *slot = &sSlots[k];

            if (wx0 >= slot->x && wy0 >= slot->y && wx1 <= slot->x + slot->w && wy1 <= slot->y + slot->h)
            {
                under = slot;
                break;
            }
        }
        /* Drawn over each eye whole (ObjWindowEye): not through windows 0 and
         * 1 where they cut its box. Merely on is not enough to refuse it: a
         * stat change sets WIN0 to nothing (WIN0H = WIN0V = 0) with DISPCNT
         * keeping it on through the battle (0xbf40), and its 59 frames a
         * battle were composed whole, the Pokemon flat, for no window. */
        bool cut = false;

        for (unsigned w = 0; w < 2 && under; ++w)
            if (Reg(0) & (0x2000u << w))
            {
                int x0, x1, y0, y1;

                WindowRect(w, &x0, &x1, &y0, &y1);
                if (x0 < x1 && y0 < y1 && x0 < wx1 && wx0 < x1 && y0 < wy1 && wy0 < y1) cut = true;
            }
        if (under && !cut) under->objWin = true;
        else
        {
            if (apart) { StereoWhy(0); BlendWhy(under ? 3 : 2); }
            apart = false;
            sObjWinSlotted = false;
        }
    }
    /*
     * Backgrounds in front of a sprite - the intro's entry picture over the
     * Pokemon sliding in, a move's background over its target. The scenery
     * has them where they are; over each group behind them they are composed
     * again, a patch of them alone as wide as the group can be displaced, and
     * drawn at the scenery's depth after those groups, before the groups in
     * front of them. A group with such a background between its own sprites,
     * or one that blends with what is under it, cannot be split so.
     */
    unsigned front = 0, nearestFront = 3, furthestFront = 0;
    /*
     * Those that blend with the sprites under them (the wild battle's
     * opening, BattleIntroSlide3; a move's background): blended into each
     * group's slot behind them (SlotsCompose), at the group's depth, rather
     * than a patch over it - 108 frames of a wild battle's opening were
     * composed whole, the Pokemon flat. Only with the sprites a second target
     * and no palette fade (the passes have the tint to themselves); the
     * scenery has them blended already, outside the sprites.
     */
    unsigned blendFront = 0;

    for (unsigned bg = 1; bg < 4 && any; ++bg)
        /* Not the level-up box (BattleBoxLayers): it is drawn with the text
         * box, over each eye's finished scene, and is no part of the scenery.
         * Taken for a background in front of the sprites it had a patch made
         * over every group, of a layer that is not drawn in the scene's
         * coordinates: a pale rectangle round each Pokemon and info box, its
         * edge a line down the scenery (hardware, 2026-11-15). */
        if (sBgDrawn[bg] && (Reg(8 + bg * 2) & 3) < furthest && !(BattleBoxLayers() & (1u << bg)))
        {
            unsigned priority = Reg(8 + bg * 2) & 3;

            front |= 1u << bg;
            if (priority < nearestFront) nearestFront = priority;
            if (priority > furthestFront) furthestFront = priority;
            if (((control >> 6) & 3) == 1 && (control & (1u << bg)) && apart)
            {
                /* Not Surf's wave (BattleWaveLayer): blended into the
                 * slots it turned the Pokemon to flat blue shapes before the
                 * water reached them. Composed whole while it runs, the
                 * picture the 2D screen has. */
                if ((control & 0x1000) && sPaletteFade <= 0.0f && !(sObjWin.ready && (sObjWin.layers & (1u << bg)))
                    && !BattleWaveLayer(bg) && !(BattleScreenLayers() & (1u << bg)))
                    blendFront |= 1u << bg;
                else { StereoWhy(0); BlendWhy(4); apart = false; }
            }
        }
    /* Loose sprites with a background in front of sprites: their place
     * among the patches is not worked out; composed whole. */
    if (sLooseCount && front && apart) { StereoWhy(0); BlendWhy(0); apart = false; }
    /* Both kinds over the same group, in either order, are not kept apart:
     * a patch drawn over the blended slot would cover the blend. */
    if (blendFront && (front & ~blendFront) && apart) { StereoWhy(0); BlendWhy(4); apart = false; }
    for (unsigned k = 0, groups = sSlotCount; front && apart && k < groups; ++k)
    {
        BattleSlot *slot = &sSlots[k];
        int reach = (int)ceilf(BATTLE_BACK_DEPTH / sShiftZoom) + 1;

        if (slot->furthest <= nearestFront) { slot->front = true; continue; }
        if (slot->nearest <= furthestFront) { StereoWhy(2); apart = false; break; }
        if (blendFront) { slot->blendBg = (uint8_t)blendFront; continue; }
        if (sSlotCount == sizeof(sSlots) / sizeof(sSlots[0])) { StereoWhy(3); apart = false; break; }
        BattleSlot *patch = &sSlots[sSlotCount++];

        *patch = *slot;
        patch->patch = (uint8_t)front;
        patch->blendBg = 0;
        patch->objWin = false;
        patch->x = (int16_t)(slot->x - reach);
        patch->w = (int16_t)(slot->w + 2 * reach);
    }
    /* The scenery was not drawn alone: one more frame whole, whatever its
     * sprites allow. The slots are still packed below, to know whether the
     * next frame would be whole for want of room in them (hns618). */
    bool forced = planned && apart;

    if (forced)
        sStereoWholeLast = false;
    else
    {
        sStereoWholeLast = !apart && !world;
        if (planned) ++sStereoPlanned[0];
    }
    if (world && !sBgDrawn[1] && !sBgDrawn[2] && !sBgDrawn[3]) scenery = false;
    if (apart && any)
    {
        SlotRegionsSet(scenery, world != NULL);
        if (!scenery) { sSceneCached = false; sSceneDropped = 2; }   /* the slots go over its columns */
        /* Whole for want of room in the slots - a ball's burst of particles
         * as a Pokemon is sent out: the next frame's scenery is only placed
         * first, as after any whole frame. Set before this was known, the
         * note was never made, and every such frame composed the scenery
         * alone and then again with its sprites (hns617's sweep: 1.6 + 1.9 ms
         * in the emulator, some 4 + 4.5 on an Old 3DS, through the send-out). */
        if (!SlotsPack())
        {
            if (sSlotsGrew)
            {
                sSlotsToTop = false;
                sObjWinSlotted = sObjWin.ready;
                goto slots;
            }
            /* From the second such frame running, and on an Old 3DS only:
             * a lone one would only add a frame with the sprites flat. */
            static uint32_t lastFail;

            StereoWhy(3);
            apart = false;
            if (!world && !CtrPlatform_IsNew3DS() && lastFail + 1 == sStats.frames) sStereoWholeLast = true;
            lastFail = sStats.frames;
        }
        /* With backgrounds in front of sprites, where each slot went: once
         * per layout, for a picture reported wrong (port.log). */
        else if (front)
        {
            static uint32_t logged;
            uint32_t key = front;

            for (unsigned k = 0; k < sSlotCount; ++k)
                key = key * 31u + (uint32_t)(sSlots[k].sx * 7 + sSlots[k].sy * 3 + sSlots[k].region + sSlots[k].patch * 5
                                             + sSlots[k].x + sSlots[k].w);
            if (key != logged)
            {
                logged = key;
                for (unsigned k = 0; k < sSlotCount; ++k)
                    CtrLog_Write(CTR_LOG_VIDEO, "stereo slot %u/%u: gba %d,%d %dx%d at %d,%d region %u (from %d) patch %u front %u",
                                 k, sSlotCount, sSlots[k].x, sSlots[k].y, sSlots[k].w, sSlots[k].h, sSlots[k].sx,
                                 sSlots[k].sy, sSlots[k].region, sRegions[sSlots[k].region].column, sSlots[k].patch,
                                 sSlots[k].front);
            }
        }
    }
    if (forced)
    {
        apart = false;
        ++sStereoPlanned[sStereoWholeLast ? 0 : 1];
    }
    PORT_PROF_END(bsSprites, PORT_PROF_BS_SPRITES);
    GpuStartEarly();
    ++sStereoSplit[apart ? 0 : 1];
    /* Composed whole below, the window with the rest. */
    if (!apart) sObjWinSlotted = false;
    PORT_PROF_END(bsPrep, PORT_PROF_BS_PREP);

    if (!apart && !world)
    {
        /*
         * The 2D battle that cannot be split: the whole scene, sprites and
         * all, composed once and put behind the screen at the scenery's depth
         * in each eye, the text box over it as below. Composed per eye, with
         * each sprite at its depth, it was the scene and the text box twice a
         * frame - 15-18 ms of drawing, 30 fps on an Old 3DS for the second a
         * stat change's animation lasts. The sprites lose their depth for as
         * long as it lasts; the scenery keeps its.
         */
        PORT_PROF_BEGIN(bsWhole);
        BattleSceneCompose(BATTLE_STEREO_MARGIN, 0);
        PORT_PROF_END(bsWhole, PORT_PROF_BS_WHOLE);
        any = false;
        front = 0;
        scenery = true;
        sHudFlatScene = true;
    }
    else if (!apart)
    {
        PORT_PROF_BEGIN(bsWhole);

        /* Whole per eye, as RenderEye composes it, at the same depths. */
        for (int eye = 0; eye < 2; ++eye)
        {
            C3D_RenderTarget *target = eye ? sTopRight : sTop;

            sEyeParallax = eye ? -slider : slider;
            {
                BlendForget();
                ColourClear(sLogical, 0);
                RenderBattleScene(0);
                SceneOn(sLogical);
                Blend(5, false, false);
                HudDrawCrisp(HUD_SPRITE_DEPTH);
                sLayerExclude = 63 & ~(1u | 32u | BattleBoxLayers());
                if (!(Reg(0) & 128)) Compose();
                sLayerExclude = 0;
                C2D_Flush();
                C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
                C3D_FrameSplit(0);
                BattleWorldEye(target, world);
                Blend(5, false, false);
                C2D_DrawImageAt((C2D_Image){&sSurface, &logical}, 0, 0, 0, NULL, 1, 1);
                C2D_Flush();
                C3D_FrameSplit(0);
            }
        }
        sEyeParallax = 0;
        PORT_PROF_END(bsWhole, PORT_PROF_BS_WHOLE);
        return;
    }

    bool skyOnce = false, groundOnce = false;
    float skyBottom = 0, groundTop = 0, groundFrom = 0;

    /* Everything both eyes take, in one command list. */
    sSceneOn = NULL;
    {
        PORT_PROF_BEGIN(bsSlots);
        if (any && !(Reg(0) & 128)) SlotsCompose();
        PORT_PROF_END(bsSlots, PORT_PROF_BS_SLOTS);
    }
    {
        PORT_PROF_BEGIN(bsText);
        bool spritesAbove = SpritesAbove(sScenePut.top + 1);
        /* Not with sprites in the strip (a frame composed whole): they move. */
        /* Nor through an OBJ window with a sprite in it, whose shape the
         * sprites give. Merely on is not that (hns619): a battle keeps the bit
         * set for turns on end with no such sprite (DISPCNT bf40 - a trainer
         * battle all through, this wild one until its eighth move), and the
         * box was composed every frame of them, 1.5 ms of the emulator's 3.2. */
        bool objWindow = (Reg(0) & 0x8000) && sObjWin.ready;
        bool keepable = textOnce && scenery && !world && !sTextKeepOff && !CtrPlatform_IsNew3DS() && !objWindow
                     && (any || !spritesAbove);
        /* The strips' held tints at their putting down, as the scenery's
         * (BattleSceneCompose): a fade's step leaves them standing. */
        unsigned stripLayers = 1u | BattleBoxLayers();
        uint16_t stripTo = 0;
        unsigned stripY = 0, drawnBefore[4];
        bool stripDefer = keepable && sPaletteFade <= 0
                       && SceneTintCommon(stripLayers, sTextKept.stripDrawn, &stripTo, &stripY);
        uint32_t textKey = keepable ? TextKeepKey(any, scenery, spritesAbove, stripDefer, false) : 0;
        uint32_t boxKey = keepable ? TextKeepKey(any, scenery, spritesAbove, stripDefer, true) : 0;
        /* The text box as it stands and the strips again (hns619): through
         * the intro's slide and a move's scrolling layers the registers
         * change every frame and the box does not. Its band of the surface
         * is left; the rows above it, the strips', are cleared and drawn. */
        bool held = keepable && sTextKept.on && sTextKept.frame + 1 == sStats.frames
                 && (sBgPaletteStamp <= sTextKept.token || !BgBanksChangedAfter(sTextKept.banks, sTextKept.token))
                 && !VramChangedAfter(0, 0x10000, sTextKept.token);
        bool boxKept = held && textOnce && sTextKept.textKey == boxKey && !sTextKept.textAbove
                    && !BattleBoxLayers();

        /* Why not, for the log: [0] the box blends, [1] no scenery, [2] the
         * OBJ window, [3] sprites in the strip, [4] not kept last frame, [5]
         * a palette of theirs, [6] VRAM (and the block), [7] the box's key. */
        if (!sTextKeepOff && !CtrPlatform_IsNew3DS() && !world)
        {
            if (!textOnce) ++sTextWhy[0];
            else if (!scenery) ++sTextWhy[1];
            else if (objWindow) ++sTextWhy[2];
            else if (!keepable) ++sTextWhy[3];
            else if (!(sTextKept.on && sTextKept.frame + 1 == sStats.frames)) ++sTextWhy[4];
            else if (!(sBgPaletteStamp <= sTextKept.token || !BgBanksChangedAfter(sTextKept.banks, sTextKept.token)))
                ++sTextWhy[5];
            else if (!held)
            {
                ++sTextWhy[6];
                if (!sTextWhyBlock)
                    for (unsigned b = 0; b < 0x10000 / VRAM_BLOCK; ++b)
                        if (VramChangedAfter(b * VRAM_BLOCK, VRAM_BLOCK, sTextKept.token)) { sTextWhyBlock = b + 1; break; }
            }
            else if (sTextKept.textKey != boxKey) ++sTextWhy[7];
        }
        /*
         * The strips once in two more cases (hns618): under a brightness
         * effect, Surf's wave or a screen-wide layer (Haze, Mist) - the strip
         * is the terrain with those over it, the same picture whichever eye
         * it is drawn on - and in a frame composed whole with sprites
         * reaching up into it, which are at the scenery's depth then as the
         * rest of them are. Per eye they were 3.3 ms of Surf's 6.5 a frame
         * in the emulator, some 14 ms of drawing on an Old 3DS for the three
         * seconds the wave lasts.
         */
        bool stripsMore = !sTextKeepOff;
        bool textKept = held && sTextKept.key == textKey
                     && sTextKept.stripDefer == stripDefer
                     && (!stripDefer || SceneTintCommon(stripLayers, sTextKept.stripDrawn, &stripTo, &stripY));

        sStripPutTint.on = false;
        if (textKept)
        {
            if (stripDefer && stripY)
            {
                uint32_t rgb = CtrVideo_RGBA8(stripTo, true);

                sStripPutTint.on = true;
                C2D_PlainImageTint(&sStripPutTint.tint, C2D_Color32(rgb >> 24, rgb >> 16, rgb >> 8, 255), stripY / 16.0f);
                ++sStripsTinted;
            }
            skyOnce = sTextKept.skyOnce;
            groundOnce = sTextKept.groundOnce;
            skyBottom = sTextKept.skyBottom;
            groundTop = sTextKept.groundTop;
            groundFrom = sTextKept.groundFrom;
            sTextAbove = sTextKept.textAbove;
            if (skyOnce) ++sStripsOnce[0];
            if (groundOnce) ++sStripsOnce[1];
            ++sTextKeptFrames;
            C2D_Flush();
            C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
            goto textDone;
        }
        /*
         * hns777: a message printing changes the text box's tiles every few
         * frames, and the box and both strips were composed again each time:
         * bs.text 5-6 ms on an Old 3DS XL (hns776's console test, every
         * turn). When nothing the strips are made of has changed - the same
         * key (registers, scroll, tints), their palettes, the maps of BG1-3
         * and the tiles those name (SceneHoldsSince) - and no colour effect
         * is on (it is drawn over the whole surface), the strips stand and
         * the box alone is composed again into its band. Text found above
         * the band: the whole as before.
         */
        if (!textKept && keepable && !BoxOnlyOff() && sTextKept.on && sTextKept.frame + 1 == sStats.frames
            && (sBgPaletteStamp <= sTextKept.token || !BgBanksChangedAfter(sTextKept.banks, sTextKept.token))
            && sTextKept.key == textKey && sTextKept.stripDefer == stripDefer
            && (!stripDefer || SceneTintCommon(stripLayers, sTextKept.stripDrawn, &stripTo, &stripY))
            && (sTextKept.skyOnce || sTextKept.groundOnce) && !sTextKept.textAbove && !BattleBoxLayers()
            && ((Reg(0x50) >> 6) & 3) == 0)
        {
            SceneEmptyChars(1u | 16u | 32u);
            if (SceneHoldsSince(1u | 16u | 32u, sTextKept.token))
            {
                const float bandTop = floorf(BATTLE_BAND_TOP * sZoom + sOffY);
                unsigned drawnSaved[4];

                memcpy(drawnSaved, sBgDrawn, sizeof(drawnSaved));
                sBankSeen = 0;
                sTextAbove = false;
                DrawnClear(sLogical, 0, 0, bandTop, 512, 256 - bandTop);
                SceneOn(sLogical);
                Blend(5, false, false);
                sLayerExclude = 63 & ~(1u | 32u | BattleBoxLayers());
                if (!(Reg(0) & 128)) Compose();
                sLayerExclude = 0;
                C2D_Flush();
                C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
                if (!sTextAbove)
                {
                    memcpy(sBgDrawn, drawnSaved, sizeof(drawnSaved));
                    if (stripDefer && stripY)
                    {
                        uint32_t rgb = CtrVideo_RGBA8(stripTo, true);

                        sStripPutTint.on = true;
                        C2D_PlainImageTint(&sStripPutTint.tint, C2D_Color32(rgb >> 24, rgb >> 16, rgb >> 8, 255),
                                           stripY / 16.0f);
                        ++sStripsTinted;
                    }
                    skyOnce = sTextKept.skyOnce;
                    groundOnce = sTextKept.groundOnce;
                    skyBottom = sTextKept.skyBottom;
                    groundTop = sTextKept.groundTop;
                    groundFrom = sTextKept.groundFrom;
                    if (skyOnce) ++sStripsOnce[0];
                    if (groundOnce) ++sStripsOnce[1];
                    sTextKept.textKey = boxKey;
                    sTextKept.banks |= sBankSeen | 1u;
                    sTextKept.token = sStats.frames + 1;
                    VramSyncRange(0, 0x10000);
                    ++sBoxOnlyFrames;
                    goto textDone;
                }
                ++sBoxOnlyAbove;
            }
        }
textAgain:
        sBankSeen = boxKept ? sTextKept.banks : 0;
        if (boxKept)
        {
            const float bandTop = floorf(BATTLE_BAND_TOP * sZoom + sOffY);

            DrawnClear(sLogical, 0, 0, 0, 512, bandTop);
            SceneOn(sLogical);
            Blend(5, false, false);
            sTextAbove = false;
            ++sBoxKeptFrames;
        }
        else if (textOnce) BattleTextCompose(true);
        memcpy(drawnBefore, sBgDrawn, sizeof(drawnBefore));
        memset(sBgDrawn, 0, sizeof(sBgDrawn));
        sTintDefer = stripDefer;
        /*
         * The strip above the picture once for both eyes, on an Old 3DS: it
         * is the same picture in each, set across by the scenery's shift, and
         * walking its layers per eye was half of 5 ms a frame there (hns592).
         * Into the logical surface's top rows, which the text box's band
         * leaves clear; each eye then takes it from there. Only in the plain
         * case: no text or box above the band (the whole surface is then put
         * over each eye), no brightness effect or wave (they are drawn over
         * what the eye already holds). A move's animation too since hns594:
         * BattleSkyCompose keeps its layers to the terrain then.
         */
        skyOnce = groundOnce = false;
        if (textOnce && scenery && !world && !CtrPlatform_IsNew3DS() && !sTextAbove && !BattleBoxLayers()
            && !(Reg(0) & 128)
            && (stripsMore || (((Reg(0x50) >> 6) & 3) < 2 && !BattleWaveLayers() && !BattleScreenLayers())))
        {
            float parallax = sEyeParallax, origin = sLayerOrigin;
            const float bandTop = BATTLE_BAND_TOP * sZoom + sOffY;

            sEyeParallax = 0;
            sLayerOrigin = 0;
            if (sScenePut.top > VIEW_TOP)
            {
                int lines = sScenePut.top;

#ifdef POKEMON_HNS
                lines += 1;
#endif
                skyBottom = roundf((lines + CTR_VIEW_Y) * sZoom + sOffY);
                /* With the sprites in the picture itself (a see-through
                 * sprite: 250-frame runs at 17.5 ms in hns599's log, the
                 * strips per eye again) the strip holds sprites too, each at
                 * its own shift: once only while none reaches up into it. */
                if (skyBottom >= 1.0f && skyBottom < bandTop && (any || stripsMore || !SpritesAbove(lines)))
                {
                    SceneOn(sLogical);
                    C2D_ViewReset();
                    Blend(5, false, false);
                    BattleSkyCompose(stripsMore && !any);
                    C2D_Flush();
                    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
                    skyOnce = true;
                }
            }
#ifdef POKEMON_HNS
            /* The ground beside the text box too (3 ms a frame for the two
             * eyes, hns594's log): drawn once, higher up the logical surface
             * - under the strip, over the band - and set down in each eye. */
            if (BattleSceneBottom() == BATTLE_SCENE_BOX_BOTTOM)
            {
                float from = skyOnce ? skyBottom + 2 : 2;
                float top = roundf((BATTLE_SCENE_BOX_BOTTOM + CTR_VIEW_Y) * sZoom + sOffY);
                float height = CTR_GAME_HEIGHT - top;
                int lift = (int)floorf((top - from) / sZoom);
                float liftPx;

                /* A lift of whole screen pixels: the battle's zoom is 5/3
                 * or 7/5, and hns595 only looked for even line counts (the
                 * ground was composed once in no frame of its log). */
                for (int tries = 0; tries < 8 && lift > 0; ++tries, --lift)
                    if (fabsf(lift * sZoom - roundf(lift * sZoom)) < 0.01f) break;
                liftPx = roundf(lift * sZoom);
                if (height >= 1 && lift > 0 && fabsf(lift * sZoom - liftPx) < 0.01f
                    && top - liftPx + height + 1 < bandTop)
                {
                    SceneOn(sLogical);
                    C2D_ViewReset();
                    Blend(5, false, false);
                    sGroundLift = lift;
                    BattleGroundCompose();
                    sGroundLift = 0;
                    C2D_Flush();
                    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
                    groundOnce = true;
                    groundTop = top;
                    groundFrom = top - liftPx;
                    ++sStripsOnce[1];
                }
                else if (!sGroundWhy)
                {
                    sGroundWhy = true;
                    CtrLog_Write(CTR_LOG_VIDEO, "3D battle ground not once: top %.1f height %.1f from %.1f lift %d (%.2f px) "
                                 "band %.1f zoom %.4f", top, height, from, lift, lift * sZoom, bandTop, sZoom);
                }
            }
#endif
            if (skyOnce) ++sStripsOnce[0];
            sLayerOrigin = origin;
            sEyeParallax = parallax;
        }
        sTintDefer = false;
        /* Layers tinted differently drew in the strips after all: again,
         * with the tints in. */
        if (stripDefer && !SceneTintCommon(stripLayers, sBgDrawn, &stripTo, &stripY))
        {
            if (skyOnce) --sStripsOnce[0];
            if (groundOnce) --sStripsOnce[1];
            memcpy(sBgDrawn, drawnBefore, sizeof(drawnBefore));
            stripDefer = false;
            textKey = TextKeepKey(any, scenery, spritesAbove, false, false);
            boxKey = TextKeepKey(any, scenery, spritesAbove, false, true);
            /* (The box's own key has no tints in it: kept or not as before.) */
            if (boxKept) --sBoxKeptFrames;
            goto textAgain;
        }
        if (stripDefer && stripY && (skyOnce || groundOnce))
        {
            uint32_t rgb = CtrVideo_RGBA8(stripTo, true);

            sStripPutTint.on = true;
            C2D_PlainImageTint(&sStripPutTint.tint, C2D_Color32(rgb >> 24, rgb >> 16, rgb >> 8, 255), stripY / 16.0f);
            ++sStripsTinted;
        }
        memcpy(sTextKept.stripDrawn, sBgDrawn, sizeof(sBgDrawn));
        sTextKept.stripDefer = stripDefer;
        for (unsigned bg = 0; bg < 4; ++bg) sBgDrawn[bg] += drawnBefore[bg];
        if (keepable)
        {
            sTextKept.skyOnce = skyOnce;
            sTextKept.groundOnce = groundOnce;
            sTextKept.skyBottom = skyBottom;
            sTextKept.groundTop = groundTop;
            sTextKept.groundFrom = groundFrom;
            sTextKept.textAbove = sTextAbove;
            sTextKept.key = textKey;
            sTextKept.textKey = boxKey;
            /* The panel's art follows bank 0 by itself (BoxFadeTint). */
            sTextKept.banks = sBankSeen | 1u;
            sTextKept.token = sStats.frames + 1;
            VramSyncRange(0, 0x10000);
            ++sTextMadeFrames;
        }
textDone:
        sTextKept.on = keepable;
        sTextKept.frame = sStats.frames;
        SplitFrame();
        PORT_PROF_END(bsText, PORT_PROF_BS_TEXT);
    }
    PORT_PROF_BEGIN(bsEyes);
    for (int eye = 0; eye < (sStereoOneEye ? 1 : 2); ++eye)
    {
        C3D_RenderTarget *target = eye ? sTopRight : sTop;
        /* Where the eye's picture is put together: the screen, or with the
         * text box composed over it, the logical surface. */
        C3D_RenderTarget *picture = textOnce ? target : sLogical;

        sEyeParallax = eye ? -slider : slider;
        if (world && textOnce) BattleWorldEye(target, world);
        else DrawnClear(picture, world ? 0 : clear, 0, 0, CTR_GAME_WIDTH, CTR_GAME_HEIGHT);
        PORT_PROF_BEGIN(bsSky);
        if (scenery)
        {
            float origin = sLayerOrigin;

            /* The scenery alone, the sprites being the slots': unfiltered,
             * as the 2D field draws its layers; the slots keep the filter. */
            PORT_PROF_BEGIN(bsPut);
            /* (With the slider down, filtered as the 2D battle's scene is.) */
            if (!sStereoOneEye) SceneTexFilter(GPU_NEAREST);
            BattleScenePlace(picture, BattleSceneryShift());
            if (!sStereoOneEye) SceneTexFilter(GPU_LINEAR);
            C2D_Flush();
            PORT_PROF_END(bsPut, PORT_PROF_BS_PUT);
            /* The lines above the surface at the scenery's depth; the
             * sprites are the slots', at their own, unless they are in the
             * scene composed whole. */
            sLayerOrigin = BattleSceneryShift();
            if (skyOnce)
                StripPut(picture, 0, skyBottom, 0, BattleSceneryShift());
            else
                BattleSkyCompose(!any);
#ifdef POKEMON_HNS
            /* And the ground beside the text box, as RenderEye draws it:
             * left out here, the scene's last line stood carried down. */
            {
                PORT_PROF_BEGIN(bsGround);
                if (groundOnce)
                    StripPut(picture, groundFrom, CTR_GAME_HEIGHT - groundTop, groundTop, BattleSceneryShift());
                else
                    BattleGroundCompose();
                PORT_PROF_END(bsGround, PORT_PROF_BS_GROUND);
            }
#endif
            sLayerOrigin = origin;
        }
        PORT_PROF_END(bsSky, PORT_PROF_BS_SKY);
        PORT_PROF_BEGIN(bsPlace);
        if (any && !(Reg(0) & 128))
        {
            SlotsPlace(picture, false, false);
            if (front)
            {
                SlotsPlace(picture, false, true);
                SlotsPlace(picture, true, false);
            }
            if (sObjWinSlotted)
                for (unsigned k = 0; k < sSlotCount; ++k)
                    if (sSlots[k].objWin)
                    {
                        ObjWindowEye(picture, sSlots[k].centre);
                        break;
                    }
        }
        PORT_PROF_END(bsPlace, PORT_PROF_BS_PLACE);
        PORT_PROF_BEGIN(bsHud);
        /* The info boxes over them at the screen's pixels: at their sprites'
         * depth, or the scenery's when the sprites are composed with it. */
        if (!(Reg(0) & 128))
        {
            SceneOn(picture);
            HudDrawCrisp(sHudFlatScene ? HUD_SCENERY_DEPTH : HUD_SPRITE_DEPTH);
        }
        PORT_PROF_END(bsHud, PORT_PROF_BS_HUD);
        PORT_PROF_BEGIN(bsFinish);
        if (!textOnce)
        {
            SceneOn(sLogical);
            Blend(5, false, false);
            sLayerExclude = 63 & ~(1u | 32u | BattleBoxLayers());
            if (!(Reg(0) & 128)) Compose();
            sLayerExclude = 0;
            C2D_Flush();
            C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
            SplitFrame();
            if (world) BattleWorldEye(target, world);
            else DrawnClear(target, C2D_Color32(0, 0, 0, 255), 0, 0, CTR_GAME_WIDTH, CTR_GAME_HEIGHT);
        }
        BlendForget();
        SceneOn(target);
        C2D_ViewReset();
        Blend(5, false, false);
        /* Only the text box's lines when nothing of BG0 is above it - nor
         * the level-up box, a layer of its own drawn with the text
         * (BattleBoxLayers) and taller than the band: its top three stats
         * were cut off at the band's first line. */
        if (textOnce && !sTextAbove && !BattleBoxLayers())
        {
            const float top = BATTLE_BAND_TOP * sZoom + sOffY;
            const Tex3DS_SubTexture band = {CTR_GAME_WIDTH, (u16)(CTR_GAME_HEIGHT - top), 0, 1 - top / 256.0f,
                CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};

            C2D_DrawImageAt((C2D_Image){&sSurface, &band}, 0, top, 0, NULL, 1, 1);
        }
        else
            C2D_DrawImageAt((C2D_Image){&sSurface, &logical}, 0, 0, 0, NULL, 1, 1);
#ifdef POKEMON_HNS
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        CurtainCover();
#endif
        C2D_Flush();
        PORT_PROF_END(bsFinish, PORT_PROF_BS_FINISH);
    }
    sSceneComposed = false;
    sEyeParallax = 0;
    sObjWinSlotted = false;
    PORT_PROF_END(bsEyes, PORT_PROF_BS_EYES);
}

#if CTR_VOXEL_ENABLED
/* Seals a command list. Before the GPU is started early it is submitted at
 * FrameEnd, whose linear-heap flush covers all producers, Citro2D included;
 * after, the GX wrappers flush before it is queued. */
static void GpuSplit(void)
{
    C3D_FrameSplit(0);
}

/*
 * HD-2D diorama: the tilt-shift of a miniature. The camera always looks north,
 * so the top of the screen is the distance and the bottom the nearest ground;
 * both are blurred, most at the screen's edge and not at all by the focus band
 * around the player. Each band is two copies of the world surface drawn over
 * it with bilinear filtering half a texel off either way, so each copy is the
 * average of four texels and the two together are centred on the pixel;
 * fading in from the focus band to the edge. A wider
 * blur than the four one-pixel taps it replaces, for about the same fill.
 * The surface is sampled NEAREST again afterwards: the picture itself stays
 * pixel-sharp.
 */
#define DIORAMA_TOP 100    /* rows blurred at the top */
#define DIORAMA_BOTTOM 56  /* ... and at the bottom */

static void SurfaceFilter(GPU_TEXTURE_FILTER_PARAM filter)
{
    /* Batched draws sample with the state at the flush: flush first, and
     * rebind so the new filter reaches the GPU. */
    C2D_Flush();
    C3D_TexSetFilter(&sSurface, filter, filter);
    C3D_TexBind(0, &sSurface);
}

static void DioramaTap(int y0, int rows, bool top, float dx, float dy, float alpha)
{
    /* One column short at each side: the surface past the picture is not
     * part of it. */
    const Tex3DS_SubTexture region = {CTR_GAME_WIDTH - 2, (u16)rows,
        (1.0f + dx) / 512.0f, 1.0f - (y0 + dy) / 256.0f,
        (1.0f + dx + CTR_GAME_WIDTH - 2) / 512.0f, 1.0f - (y0 + dy + rows) / 256.0f};
    C2D_ImageTint tint;

    C2D_AlphaImageTint(&tint, 0.0f);
    if (top)
        C2D_TopImageTint(&tint, C2D_Color32f(1.0f, 1.0f, 1.0f, alpha), 0.0f);
    else
        C2D_BottomImageTint(&tint, C2D_Color32f(1.0f, 1.0f, 1.0f, alpha), 0.0f);
    C2D_DrawImageAt((C2D_Image){&sSurface, &region}, 1, y0, 0, &tint, 1, 1);
}

/* The strength chosen in OPTIONS: 1 is the full blur, the taps' own alphas. */
static float DioramaStrength(void)
{
    return CtrSettings_VoxelBlurStrength() / 100.0f;
}

static void VoxelDiorama(void)
{
    float strength = DioramaStrength();

    SurfaceFilter(GPU_LINEAR);
    /* Half a texel either way: two 2x2 averages on either side of each
     * pixel, together centred on it - a blur that does not shift the picture. */
    DioramaTap(0, DIORAMA_TOP, true, 0.5f, 0.5f, 0.67f * strength);
    DioramaTap(0, DIORAMA_TOP, true, -0.5f, -0.5f, 0.50f * strength);
    DioramaTap(CTR_GAME_HEIGHT - DIORAMA_BOTTOM, DIORAMA_BOTTOM, false, 0.5f, 0.5f, 0.60f * strength);
    DioramaTap(CTR_GAME_HEIGHT - DIORAMA_BOTTOM, DIORAMA_BOTTOM, false, -0.5f, -0.5f, 0.45f * strength);
    SurfaceFilter(GPU_NEAREST);
}

/*
 * Bloom: the brightest parts of the picture - sunlit sand, white walls, water
 * catching the light - glow softly into their surroundings. The world surface
 * is drawn at a quarter of its size into a small target, keeping only what is
 * brighter than BLOOM_THRESHOLD (texture environment 4, which citro2d leaves
 * free), then stretched back over the screen with bilinear filtering and
 * added. Two passes: 6000 pixels, then one additive screen.
 */
#define BLOOM_W (CTR_GAME_WIDTH / 4)
#define BLOOM_H (CTR_GAME_HEIGHT / 4)
#define BLOOM_THRESHOLD 0.85f

static void VoxelBloomPrepare(void)
{
    const Tex3DS_SubTexture logical = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};
    unsigned t = (unsigned)(BLOOM_THRESHOLD * 255.0f + 0.5f);
    C3D_TexEnv *env;

    C2D_TargetClear(sBloom, C2D_Color32(0, 0, 0, 255));
    SceneOn(sBloom);
    C2D_ViewReset();
    Blend(5, false, false);
    SurfaceFilter(GPU_LINEAR);
    /* Replace, not blend: the surface's alpha is not the picture's. */
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    /* (colour - threshold) x 4: black below it. */
    env = C3D_GetTexEnv(4);
    C3D_TexEnvInit(env);
    C3D_TexEnvSrc(env, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, GPU_CONSTANT);
    C3D_TexEnvFunc(env, C3D_RGB, GPU_SUBTRACT);
    C3D_TexEnvScale(env, C3D_RGB, GPU_TEVSCALE_4);
    C3D_TexEnvColor(env, 0xFF000000u | t << 16 | t << 8 | t);
    C2D_DrawImageAt((C2D_Image){&sSurface, &logical}, 0, 0, 0, NULL, 0.25f, 0.25f);
    C2D_Flush();
    C3D_TexEnvInit(C3D_GetTexEnv(4));
    SurfaceFilter(GPU_NEAREST);
    BlendForget();
}

static void VoxelBloomCompose(float strength)
{
    const Tex3DS_SubTexture region = {BLOOM_W, BLOOM_H, 0, 1,
        BLOOM_W / 128.0f, 1 - BLOOM_H / 64.0f};
    C2D_ImageTint tint;

    C2D_Flush();
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_ZERO, GPU_ONE);
    C2D_AlphaImageTint(&tint, strength);
    C2D_DrawImageAt((C2D_Image){&sBloomTex, &region}, 0, 0, 0, &tint, 4.0f, 4.0f);
    C2D_Flush();
    BlendForget();
}

/*
 * The game's own UI and weather over the voxel world. BG0 carries text; only
 * OAM entries tagged by the sprite sorter as weather are composed. Drawing all
 * OBJ here would duplicate the player and every NPC over their billboards.
 */

/*
 * The dark of a cave: a soft ring of shadow closing in round the player, over
 * the world and under the game's text. One textured quad (CtrVoxel_Gloom).
 */
static void VoxelGloom(void)
{
    float x, y, size, amount;
    const C3D_Tex *tex = CtrVoxel_Gloom(&x, &y, &size, &amount);
    C2D_ImageTint tint;

    if (tex == NULL || amount <= 0.0f) return;
    const Tex3DS_SubTexture whole = {tex->width, tex->height, 0.0f, 1.0f, 1.0f, 0.0f};
    unsigned alpha = (unsigned)(amount * 255.0f + 0.5f);

    Blend(5, false, false);
    C2D_PlainImageTint(&tint, C2D_Color32(0, 0, 0, alpha > 255 ? 255 : alpha), 1.0f);
    C2D_DrawImageAt((C2D_Image){(C3D_Tex *)tex, &whole}, x - size * 0.5f, y - size * 0.5f, 0,
                    &tint, size / tex->width, size / tex->height);
    C2D_Flush();
    BlendForget();
}

/*
 * The circle of light of a dark cave in the voxel world: the same ground lit
 * as on the GBA - the game's radius, measured on the floor round the player,
 * so the camera's foreshortening makes it an ellipse - but with a soft edge
 * that warms to amber as it falls into the dark, a faint warm pool round the
 * player, a slow flicker, and a glow when Flash is used, while the circle
 * opens. Two textured quads and the dark round them (four rectangles): no
 * cost to speak of. Faded with the screen like everything the game fades.
 */
#define FLASH_LIGHT_DIM 64
#define FLASH_LIGHT_QUAD 1.25f  /* the quad's half size, in radii */
#define FLASH_LIGHT_INNER 0.82f /* where the edge starts to darken, in radii */
#define FLASH_LIGHT_OUTER 1.18f /* where it is dark, in radii */
#define FLASH_LIGHT_POOL 0.85f  /* how far the warm pool reaches, in radii */
static C3D_Tex sFlashDarkTex, sFlashPoolTex;
static bool sFlashTexTried, sFlashTexReady;

static void MakeFlashLight(void)
{
    uint32_t *dark;
    uint8_t *pool;
    const float inner = FLASH_LIGHT_INNER / FLASH_LIGHT_QUAD, outer = FLASH_LIGHT_OUTER / FLASH_LIGHT_QUAD;
    const float reach = FLASH_LIGHT_POOL / FLASH_LIGHT_QUAD;

    sFlashTexTried = true;
    if (!C3D_TexInit(&sFlashDarkTex, FLASH_LIGHT_DIM, FLASH_LIGHT_DIM, GPU_RGBA8))
        goto fail;
    if (!C3D_TexInit(&sFlashPoolTex, FLASH_LIGHT_DIM, FLASH_LIGHT_DIM, GPU_A8))
    {
        C3D_TexDelete(&sFlashDarkTex);
        goto fail;
    }
    dark = sFlashDarkTex.data;
    pool = sFlashPoolTex.data;
    for (unsigned y = 0; y < FLASH_LIGHT_DIM; ++y)
        for (unsigned x = 0; x < FLASH_LIGHT_DIM; ++x)
        {
            float dx = ((float)x + 0.5f) / (FLASH_LIGHT_DIM * 0.5f) - 1.0f;
            float dy = ((float)y + 0.5f) / (FLASH_LIGHT_DIM * 0.5f) - 1.0f;
            float d = sqrtf(dx * dx + dy * dy);
            float t = (d - inner) / (outer - inner), p = 1.0f - d / reach, warm;
            unsigned texel = CtrVideo_Texel(x, y, FLASH_LIGHT_DIM), a;

            t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
            t = t * t * (3.0f - 2.0f * t);
            /* Amber where the edge is half dark, black beyond: blended by
             * alpha, the rim gives about a fifth of amber at its middle. */
            warm = 0.72f * (1.0f - t);
            a = (unsigned)(t * 255.0f + 0.5f);
            dark[texel] = (uint32_t)(warm * 255.0f) << 24 | (uint32_t)(warm * 150.0f) << 16
                        | (uint32_t)(warm * 60.0f) << 8 | a;
            p = p < 0.0f ? 0.0f : p;
            pool[texel] = (uint8_t)(p * p * 255.0f + 0.5f);
        }
    C3D_TexSetFilter(&sFlashDarkTex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&sFlashDarkTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexFlush(&sFlashDarkTex);
    C3D_TexSetFilter(&sFlashPoolTex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&sFlashPoolTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexFlush(&sFlashPoolTex);
    sFlashTexReady = true;
    return;
fail:
    CtrLog_Write(CTR_LOG_VIDEO, "flash light textures not made (linear free=%lu)",
                 (unsigned long)linearSpaceFree());
}

static void VoxelFlashLight(void)
{
    const Tex3DS_SubTexture whole = {FLASH_LIGHT_DIM, FLASH_LIGHT_DIM, 0.0f, 1.0f, 1.0f, 0.0f};
    float x = CTR_GAME_WIDTH * 0.5f, y = CTR_GAME_HEIGHT * 0.5f, sx = 1.0f, sy = 1.0f;
    float t = (float)sFieldLight.ticks, radius, w, h, x0, y0, x1, y1, fade = sPaletteFade;
    uint32_t fadeTo = CtrVideo_RGBA8(sPaletteFadeColor, true);
    uint32_t dark = C2D_Color32((uint8_t)((fadeTo >> 24) * fade), (uint8_t)(((fadeTo >> 16) & 255) * fade),
                                (uint8_t)(((fadeTo >> 8) & 255) * fade), 255);
    C2D_ImageTint tint;

    if (!FieldLightShown()) return;
    if (!sFlashTexTried) MakeFlashLight();
    CtrVoxel_PlayerLightSpot(&x, &y, &sx, &sy);
    /* A flame's slow breathing: two slow waves, a pixel or two. */
    radius = sFieldLight.shown * (1.0f + 0.010f * sinf(t * 0.071f) + 0.006f * sinf(t * 0.173f + 1.3f));
    w = radius * FLASH_LIGHT_QUAD * sx;
    h = radius * FLASH_LIGHT_QUAD * sy;
    x0 = x - w; x1 = x + w;
    y0 = y - h; y1 = y + h;

    C2D_Flush();
    Blend(5, false, false);
    if (sFlashTexReady && radius > 0.5f)
    {
        float glow = (0.10f + 0.03f * sinf(t * 0.21f) + 0.55f * sFieldLight.burst) * (1.0f - fade);

        if (glow > 0.004f)
        {
            unsigned a = (unsigned)(glow * 255.0f + 0.5f);

            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE, GPU_ZERO, GPU_ONE);
            C2D_PlainImageTint(&tint, C2D_Color32(255, 196, 128, a > 255 ? 255 : a), 1.0f);
            C2D_DrawImageAt((C2D_Image){&sFlashPoolTex, &whole}, x0, y0, 0, &tint,
                            2.0f * w / FLASH_LIGHT_DIM, 2.0f * h / FLASH_LIGHT_DIM);
            C2D_Flush();
            C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_SRC_ALPHA, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ZERO);
        }
        C2D_PlainImageTint(&tint, dark, fade);
        C2D_DrawImageAt((C2D_Image){&sFlashDarkTex, &whole}, x0, y0, 0, &tint,
                        2.0f * w / FLASH_LIGHT_DIM, 2.0f * h / FLASH_LIGHT_DIM);
    }
    else
        x0 = x1 = x, y0 = y1 = y;
    /* The dark round the quad. */
    if (y0 > 0.0f) C2D_DrawRectSolid(0, 0, 0, CTR_GAME_WIDTH, y0, dark);
    if (y1 < CTR_GAME_HEIGHT) C2D_DrawRectSolid(0, y1, 0, CTR_GAME_WIDTH, CTR_GAME_HEIGHT - y1, dark);
    if (x0 > 0.0f) C2D_DrawRectSolid(0, y0, 0, x0, y1 - y0, dark);
    if (x1 < CTR_GAME_WIDTH) C2D_DrawRectSolid(x1, y0, 0, CTR_GAME_WIDTH - x1, y1 - y0, dark);
    C2D_Flush();
    BlendForget();
}

static void ComposeVoxelOverlay(void)
{
    sPriorityMask = SLOTS_ALL;
    sParallax = 0;
    sLayerOrigin = 0.0f;
    sLayerShift = 0.0f;
    sClipX0 = sClipY0 = 0;
    sClipX1 = CTR_GAME_WIDTH;
    sClipY1 = CTR_GAME_HEIGHT;
    /* A pass over all 128 sprites, four priorities each, costs even with
     * none of its sprites up (0.1 ms each in Azahar): only those with some. */
    bool weather = (sVoxelWeatherOam[0] | sVoxelWeatherOam[1] | sVoxelWeatherOam[2] | sVoxelWeatherOam[3]
                    | sFogOam[0] | sFogOam[1] | sFogOam[2] | sFogOam[3]) != 0;
    bool screen = ((sScreenOam[0] & ~sVoxelWeatherOam[0]) | (sScreenOam[1] & ~sVoxelWeatherOam[1])
                   | (sScreenOam[2] & ~sVoxelWeatherOam[2]) | (sScreenOam[3] & ~sVoxelWeatherOam[3])) != 0;

    sVoxelObjPass = VOXEL_OBJ_WEATHER;
    /* With the blending: clouds and fog are semi-transparent sprites, and
     * drawn without it they hid the world under them. */
    if (weather) Layers(1u << 4 | 32u);
    BlendForget();
    /* Text windows and prompts must stay above the precipitation. */
    sLayerOrigin = sFieldBanner ? 0.0f : CTR_FIELD_UI_SHIFT;
    Layers(1u << 0);
    sLayerOrigin = 0.0f;
    sVoxelObjPass = VOXEL_OBJ_SCREEN;
    if (screen) Layers(1u << 4);
    sVoxelObjPass = VOXEL_OBJ_NONE;
}

/*
 * The finished world of the 3D battle for both eyes - the picture with its
 * blur and glow, composed once - which each eye then takes moved by the
 * scenery's depth (RenderBattleWorld, BattleWorldEye). Made when the slider
 * is up in such a battle and given back when it has not been used for a
 * while, or for a battle transition, which needs the VRAM (before the frame:
 * deleting a target inside one is a panic). Without it the battle stays flat.
 */
#define STEREO_SURFACE_IDLE_FRAMES 60u
#define STEREO_SURFACE_RETRY_FRAMES 120u
static C3D_Tex sStereoTex;
static C3D_RenderTarget *sStereoTarget;
static uint32_t sStereoUsedFrame, sStereoRetryFrame;
static bool sStereoWanted;

static void StereoSurfaceRelease(void)
{
    if (sStereoTarget) { ClearWhenMadeForget(sStereoTarget); C3D_RenderTargetDelete(sStereoTarget); }
    if (sStereoTex.data) C3D_TexDelete(&sStereoTex);
    sStereoTarget = NULL;
    memset(&sStereoTex, 0, sizeof(sStereoTex));
}

static void StereoSurfaceManage(void)
{
    bool wanted = sStereoWanted && !sTransitionRequested;

    sStereoWanted = false;
    if (sStereoTarget && sVramAsked)
    {
        /* The field's atlas comes first: without it there is no world. */
        StereoSurfaceRelease();
        sStereoRetryFrame = sStats.frames + STEREO_SURFACE_RETRY_FRAMES;
        CtrLog_Write(CTR_LOG_VIDEO, "3D voxel surface released for an atlas (VRAM free=%lu)",
                     (unsigned long)vramSpaceFree());
    }
    else if (sStereoTarget && !wanted
        && (sTransitionRequested || sStats.frames - sStereoUsedFrame > STEREO_SURFACE_IDLE_FRAMES))
    {
        StereoSurfaceRelease();
        CtrLog_Write(CTR_LOG_VIDEO, "3D voxel surface released (VRAM free=%lu)",
                     (unsigned long)vramSpaceFree());
    }
    else if (!sStereoTarget && wanted && sStats.frames >= sStereoRetryFrame)
    {
        /*
         * RGBA8 when 512 KiB in one piece is there; else RGB565, half that.
         * The picture is opaque - the world with its effects - so only its
         * colour depth is less. In the voxel battle the free VRAM comes in
         * atlas pages, 256 KiB each, and on an Old 3DS the RGBA8 surface
         * never fitted: a 3D battle without any 3D (F0, 2254 frames).
         */
        static const GPU_TEXCOLOR formats[] = {GPU_RGBA8, GPU_RGB565};
        unsigned made = 0;

        for (unsigned round = 0; round < 2 && !sStereoTarget; ++round)
        {
            for (made = 0; made < 2; ++made)
            {
                if (C3D_TexInitVRAM(&sStereoTex, 512, 256, formats[made])
                    && (sStereoTarget = C3D_RenderTargetCreateFromTex(&sStereoTex, GPU_TEXFACE_2D, 0, -1)))
                {
                    ClearWhenMade(sStereoTarget);
                    break;
                }
                StereoSurfaceRelease();
            }
            /* As the scene surface: what a screen left behind goes first. */
            if (!sStereoTarget && round == 0)
            {
                bool freed = ReleaseIdleLayers();

                if (!(ReleaseIdleSurfaces() || freed))
                    break;
            }
        }
        if (sStereoTarget)
        {
            C3D_TexSetFilter(&sStereoTex, GPU_NEAREST, GPU_NEAREST);
            C3D_TexSetWrap(&sStereoTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
            sStereoUsedFrame = sStats.frames;
        }
        else
            sStereoRetryFrame = sStats.frames + STEREO_SURFACE_RETRY_FRAMES;
        CtrLog_Write(CTR_LOG_VIDEO, "3D voxel surface %s (VRAM free=%lu)",
                     !sStereoTarget ? "not made, effects per eye" : made == 0 ? "made" : "made in RGB565",
                     (unsigned long)vramSpaceFree());
    }
}

/*
 * The world to one screen target: the logical surface cleared and the world
 * drawn into it from `eye` (-1: the middle camera; 0, 1: one eye of the
 * pair), then the picture to the target with its tilt-shift, glow and the
 * dark of a cave, and the game's text and weather over it. With the slider
 * up this runs once per eye, the logical surface and the bloom's target
 * reused in turn: the GPU takes the frame's commands in order, so the second
 * eye's clear comes after the first eye's picture has been copied out. What
 * is laid over the world is placed as that eye saw it (CtrVoxel_Draw sets
 * the eye the voxel module projects by); the text and the weather are the
 * same in both eyes, on the glass in front of the world.
 */
static void RenderVoxelTo(C3D_RenderTarget *target, int eye, uint32_t clear, bool first)
{
    const Tex3DS_SubTexture logical = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};
    float bloom;

    /* C2D_TargetClear clears colour and depth, which the 3D pass needs. */
    C2D_TargetClear(sLogical, clear);
    CtrVoxel_Draw(sLogical, eye);
    sSceneOn = NULL; /* drawn on with C3D_FrameDrawOn, behind SceneOn's back */

    /* Finish the world before sampling it. UI is drawn on top after blur.
     * The GPU draws it from here while the rest is recorded (GpuStartEarly):
     * until FrameEnd it waited, and every field frame took CPU + GPU, its
     * 6-9 ms of world after the whole present (DROP ... gpu late). The
     * second eye's world is split off the same way, for the same reason. */
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    if (first)
        GpuStartEarly();
    else
        GpuSplit();

    /* Back to the 2D compositor, which assumes its own program and no depth. */
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    BlendForget();
    bloom = sBloom != NULL ? CtrVoxel_Bloom() : 0.0f;
    if (bloom > 0.005f)
        VoxelBloomPrepare();
    C2D_TargetClear(target, C2D_Color32(0, 0, 0, 255));
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawImageAt((C2D_Image){&sSurface, &logical}, 0, 0, 0, NULL, 1, 1);
    if (CtrSettings_VoxelBlur())
        VoxelDiorama();
    if (bloom > 0.005f)
        VoxelBloomCompose(bloom);
    VoxelGloom();
    VoxelFlashLight();
    if (!(Reg(0) & 128)) ComposeVoxelOverlay();
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    GpuSplit();
}

/*
 * The voxel path of the single Citro3D frame opened by CtrVideo_Present.
 * Same shape as RenderEye: compose the logical surface, split, blit it to the
 * screen. What changes is who composes it. `stereo` is the 3D slider, 0 for
 * one picture; with it up the world is drawn to each eye from its own camera
 * (CtrVoxel_SetStereo was given the slider before the update).
 */
static void RenderVoxel(uint32_t clear, float stereo)
{
    /* The brightness effect (BLDY) on the field's backgrounds and sprites. */
    unsigned control = Reg(0x50), effect = (control >> 6) & 3;
    float bright = effect >= 2 ? Min(Reg(0x54) & 31, 16) / 16.0f : 0.0f;

    CtrVoxel_SetBrightness((control & 0x0e) ? bright : 0.0f, (control & 0x10) ? bright : 0.0f,
                           effect == 2);
    if (stereo > 0.0f)
    {
        uint64_t eyesStart = svcGetSystemTick();

        RenderVoxelTo(sTop, 0, clear, true);
        RenderVoxelTo(sTopRight, 1, clear, false);
        sStats.stereoEyesMs = (svcGetSystemTick() - eyesStart) * 1000.0f / SYSCLOCK_ARM11;
    }
    else
        RenderVoxelTo(sTop, -1, clear, true);
}

/*
 * The 3D battle: the battle in front of the voxel world (CtrSettings_
 * VoxelBattle). The world is the battle's scenery - drawn where the GBA draws
 * BG3, from the stage the voxel module chose near the player - and the rest
 * of the battle is the game's own picture over it, composed as the 2D battle
 * is (RenderBattleScene and the text box) into the logical surface cleared
 * transparent, once the world has gone to the screen with its blur and
 * glow. Whatever the GBA does to its scenery the world takes: BG3's
 * brightness (a move darkening the field), its palette fading
 * (VoxelWorld_ScreenFade), its scroll (a move shaking it,
 * CtrVoxel_SetBattleFrame) and the windows that hide it (the intro's curtain).
 */

/* Where the windows hide BG3 - the intro's curtain opening from the middle -
 * the world is hidden too: the backdrop is there. */
static void BattleWorldCurtain(uint32_t backdrop)
{
    int rects[WINDOW_RECTS][4];
    unsigned masks[WINDOW_RECTS], count;

    if (!(Reg(0) & 0x6000))
        return;
    count = WindowPartition(VIEW_TOP, VIEW_BOTTOM, rects, masks);
    for (unsigned i = 0; i < count; ++i)
    {
        float x0, y0, x1, y1;

        if (masks[i] & 8)
            continue;
        x0 = (rects[i][0] + sViewX) * sZoom + sOffX;
        x1 = (rects[i][2] + sViewX) * sZoom + sOffX;
        y0 = (rects[i][1] + sViewY) * sZoom + sOffY;
        y1 = (rects[i][3] + sViewY) * sZoom + sOffY;
        C2D_DrawRectSolid(x0, y0, 0, x1 - x0, y1 - y0, backdrop);
    }
}

/*
 * The GBA's scenery has a base under each side, which the world has not: a
 * soft shadow on the ground under each battler and trainer instead, the dark
 * blue of the world's own shadows fading out from the middle. One small
 * texture (linear memory, made once), stretched to each shadow.
 */
#define BATTLE_SHADOW_W 64
#define BATTLE_SHADOW_H 16
#define BATTLE_SHADOW_ALPHA 0.50f
static C3D_Tex sBattleShadowTex;
static bool sBattleShadowFailed;

static bool BattleShadowTexture(void)
{
    uint32_t *texels;

    if (sBattleShadowTex.data || sBattleShadowFailed)
        return sBattleShadowTex.data != NULL;
    if (!C3D_TexInit(&sBattleShadowTex, BATTLE_SHADOW_W, BATTLE_SHADOW_H, GPU_RGBA8))
    {
        memset(&sBattleShadowTex, 0, sizeof(sBattleShadowTex));
        sBattleShadowFailed = true;
        return false;
    }
    C3D_TexSetFilter(&sBattleShadowTex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&sBattleShadowTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    texels = sBattleShadowTex.data;
    for (unsigned y = 0; y < BATTLE_SHADOW_H; ++y)
        for (unsigned x = 0; x < BATTLE_SHADOW_W; ++x)
        {
            float u = (x + 0.5f) / (BATTLE_SHADOW_W / 2) - 1.0f, v = (y + 0.5f) / (BATTLE_SHADOW_H / 2) - 1.0f;
            float d = 1.0f - (u * u + v * v), a = d > 0.0f ? BATTLE_SHADOW_ALPHA * d * sqrtf(d) : 0.0f;

            texels[CtrVideo_Texel(x, y, BATTLE_SHADOW_W)] = 8u << 24 | 20u << 16 | 40u << 8
                                                           | (uint32_t)(a * 255.0f + 0.5f);
        }
    C3D_TexFlush(&sBattleShadowTex);
    return true;
}

static void BattleWorldShadows(void)
{
    static const Tex3DS_SubTexture whole = {BATTLE_SHADOW_W, BATTLE_SHADOW_H, 0, 1, 1, 0};
    VoxelBattleShadow shadows[4];
    unsigned count = VoxelBattle_Shadows(shadows, 4);

    if (count == 0 || !BattleShadowTexture())
        return;
    for (unsigned i = 0; i < count; ++i)
    {
        float x = (shadows[i].x + sViewX) * sZoom + sOffX, y = (shadows[i].y + sViewY) * sZoom + sOffY;
        float rx = shadows[i].rx * sZoom, ry = shadows[i].ry * sZoom;

        C2D_DrawImageAt((C2D_Image){&sBattleShadowTex, &whole}, x - rx, y - ry, 0, NULL,
                        rx * 2.0f / BATTLE_SHADOW_W, ry * 2.0f / BATTLE_SHADOW_H);
    }
}

/* BG3's scroll from rest, GBA pixels, either way round its 256-pixel turn:
 * the scenery rests at 0 (or 256, the same picture). */
static float BattleScenerySway(unsigned reg)
{
    return (float)((int)((Reg(reg) + 128) & 255) - 128);
}

/*
 * The 3D battle's entrance (CtrVoxel_BattleIntro): while the camera flies in
 * from the field the world is drawn as a shot - a zoom blur and speed lines
 * as fast as it travels, a dark indigo vignette as high as it climbs, cinema
 * bars framing it, a white flash and a burst of glow where it lands. A few
 * quads and, while it travels, two copies of the world surface: about what
 * the diorama blur costs, for a second and a half, and nothing once landed.
 * All of it is the world's, under the battle's own picture.
 */
/* The world's lowest line on screen: the text box covers the rest. */
#define BATTLE_INTRO_FLOOR (CTR_BATTLE_Y + BATTLE_BAND_TOP)
#define BATTLE_INTRO_BAR 22.0f      /* each cinema bar, closed */
#define BATTLE_INTRO_BAR_EDGE 10.0f /* its soft edge */
#define BATTLE_INTRO_STREAKS 12u

/* One copy of the world magnified about the target (the screen's middle,
 * where the camera looks), see-through: a step of the zoom blur. */
static void BattleIntroZoomTap(float scale, float alpha)
{
    const Tex3DS_SubTexture region = {CTR_GAME_WIDTH - 2, CTR_GAME_HEIGHT,
        1.0f / 512.0f, 1.0f, (CTR_GAME_WIDTH - 1) / 512.0f, 1.0f - CTR_GAME_HEIGHT / 256.0f};
    const float cx = CTR_GAME_WIDTH * 0.5f, cy = CTR_GAME_HEIGHT * 0.5f;
    C2D_ImageTint tint;

    C2D_AlphaImageTint(&tint, alpha);
    C2D_DrawImageAt((C2D_Image){&sSurface, &region}, cx + (1.0f - cx) * scale, cy - cy * scale, 0,
                    &tint, scale, scale);
}

/* Before the bloom is added: the zoom blur, from the world surface itself. */
static void BattleIntroBlur(const CtrVoxelBattleIntro *intro)
{
    float s = intro->speed;

    if (s < 0.04f || (Reg(0) & 128))
        return;
    Blend(5, false, false);
    SurfaceFilter(GPU_LINEAR);
    BattleIntroZoomTap(1.0f + 0.035f * s, 0.50f * s);
    BattleIntroZoomTap(1.0f + 0.080f * s, 0.32f * s);
    SurfaceFilter(GPU_NEAREST);
}

/* Over the world, under the curtain: the speed lines and the vignette. */
static void BattleIntroAtmosphere(const CtrVoxelBattleIntro *intro)
{
    const float w = CTR_GAME_WIDTH, bottom = BATTLE_INTRO_FLOOR;
    float shade = fmaxf(0.60f * intro->flight, 0.30f * intro->bars);

    if (intro->speed > 0.04f)
    {
        /* Streaks racing right to left, none across the middle band where
         * the battlers stand; each its own height, length and pace. */
        for (unsigned i = 0; i < BATTLE_INTRO_STREAKS; ++i)
        {
            uint32_t h = (i + 1) * 2654435761u;
            float y = 6.0f + (float)((h >> 8) % (unsigned)(bottom - 12.0f));
            float length = 70.0f + (float)((h >> 16) % 110u);
            float pace = 26.0f + (float)((h >> 20) % 18u);
            float x = w - fmodf(intro->time * pace + (float)(h % 400u), w + length);
            float alpha = intro->speed * (0.35f + 0.35f * (float)((h >> 4) & 3) / 3.0f);
            uint32_t head = C2D_Color32(225, 236, 255, (uint8_t)(alpha * 255.0f));
            uint32_t tail = C2D_Color32(225, 236, 255, 0);

            if (fabsf(y - bottom * 0.55f) < 24.0f)
                y = y < bottom * 0.55f ? y - 24.0f : y + 24.0f;
            C2D_DrawRectangle(x, y, 0, length, (h & 16) ? 2.0f : 1.0f, head, tail, head, tail);
        }
    }
    if (shade > 0.01f)
    {
        uint32_t dark = C2D_Color32(8, 6, 34, (uint8_t)(fminf(shade, 1.0f) * 230.0f));
        uint32_t none = C2D_Color32(8, 6, 34, 0);
        float band = 64.0f, side = 96.0f;
        /* Down to the text box, which covered the rest; the HD one floats
         * with the scene showing round it, and is not there yet. */
        float low = sStats.frames - sBoxShown <= 1 || sBoxHidden ? CTR_GAME_HEIGHT : bottom;

        C2D_DrawRectangle(0, 0, 0, w, band, dark, dark, none, none);
        C2D_DrawRectangle(0, low - band, 0, w, band, none, none, dark, dark);
        C2D_DrawRectangle(0, 0, 0, side, low, dark, none, dark, none);
        C2D_DrawRectangle(w - side, 0, 0, side, low, none, dark, none, dark);
    }
}

/* Over everything of the world: the landing's flash. */
static void BattleIntroFlash(const CtrVoxelBattleIntro *intro)
{
    if (intro->impact > 0.01f)
        C2D_DrawRectSolid(0, 0, 0, CTR_GAME_WIDTH, CTR_GAME_HEIGHT,
                          C2D_Color32(255, 250, 235, (uint8_t)(fminf(intro->impact, 1.0f) * 170.0f)));
}

/*
 * The cinema bars, over everything on the top screen - the battlers and the
 * text box too: drawn last into each finished picture (one eye's, or both at
 * the screen's depth), the bottom one on the screen's own edge. Four quads.
 */
static void BattleIntroBars(const CtrVoxelBattleIntro *intro, bool stereo)
{
    const float w = CTR_GAME_WIDTH, h = CTR_GAME_HEIGHT;
    float bar, edge;
    uint32_t black = C2D_Color32(0, 0, 0, 255), none = C2D_Color32(0, 0, 0, 0);

    if (intro->bars <= 0.01f || (Reg(0) & 128))
        return;
    bar = BATTLE_INTRO_BAR * intro->bars;
    edge = BATTLE_INTRO_BAR_EDGE * intro->bars;
    /* The right eye was drawn last: no target switch before it. */
    for (int eye = stereo ? 1 : 0; eye >= 0; --eye)
    {
        if (stereo)
        {
            /* Whatever RenderBattleStereo began last, flushed and switched
             * properly (SceneOn), as any change of target must be. */
            sSceneOn = NULL;
            SceneOn(eye ? sTopRight : sTop);
        }
        C2D_ViewReset();
        BlendForget();
        Blend(5, false, false);
        C2D_DrawRectSolid(0, 0, 0, w, bar, black);
        C2D_DrawRectangle(0, bar, 0, w, edge, black, black, none, none);
        C2D_DrawRectSolid(0, h - bar, 0, w, bar, black);
        C2D_DrawRectangle(0, h - bar - edge, 0, w, edge, none, none, black, black);
        C2D_Flush();
    }
}

/*
 * With the 3D slider up (`slider` > 0, the scene surface and the shared
 * stereo surface there), the world is the battle's scenery as the 2D one is
 * (BATTLE_BACK_DEPTH): finished once with its blur, glow, shadows and curtain
 * into sStereoTarget, then copied into each eye behind the screen, the
 * battle's sprites in front of it (RenderBattleStereo). The world is drawn
 * once; the GPU starts on it while the rest of the frame is recorded.
 */
static void RenderBattleWorld(uint32_t clear, float slider)
{
    const Tex3DS_SubTexture logical = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};
    unsigned control = Reg(0x50), effect = (control >> 6) & 3;
    float bright = effect >= 2 ? Min(Reg(0x54) & 31, 16) / 16.0f : 0.0f;
    float bloom;
    bool stereo = slider > 0.0f && sScene;
    /* With the slider up the picture goes into the scene surface's first
     * columns, where RenderBattleStereo copies it behind each eye. */
    C3D_RenderTarget *world = stereo ? sScene : sTop;

    sSceneColumn = stereo ? WORLD_COLUMNS + WORLD_GAP : 0;
    CtrVoxelBattleIntro intro;

    /* The world is BG3: its brightness is BG3's. */
    PORT_PROF_BEGIN(bwWorld);
    CtrVoxel_SetBrightness((control & 0x08) ? bright : 0.0f, 0.0f, effect == 2);
    C2D_TargetClear(sLogical, clear);
    CtrVoxel_Draw(sLogical, -1);
    sSceneOn = NULL; /* drawn on with C3D_FrameDrawOn, behind SceneOn's back */
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    GpuSplit();
    PORT_PROF_END(bwWorld, PORT_PROF_BW_WORLD);
    PORT_PROF_BEGIN(bwPost);

    /* The world to the screen, as in the field. */
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    BlendForget();
    CtrVoxel_BattleIntro(&intro);
    bloom = sBloom != NULL ? CtrVoxel_Bloom() : 0.0f;
    /* The landing glows: a burst of the bloom dying away with its flash. */
    if (sBloom != NULL && intro.impact > 0.01f)
        bloom = fminf(bloom + 0.7f * intro.impact, 1.0f);
    if (bloom > 0.005f)
        VoxelBloomPrepare();
    if (stereo)
    {
        /* The whole surface, as a memory fill, every frame: a drawn clear
         * of the slots' columns did not land on hardware (a slot composed
         * over what was there frames before came back as a lit copy of a
         * Pokémon at a battle's end), so nothing of a frame before is left
         * for a slot to sample. The scenery beside the world is composed
         * again when there is one (a move's background, a few frames). */
        ColourClear(sScene, 0);
        sSceneOn = NULL;
        sSceneCached = false;
        sSceneDropped = 4;
    }
    else
        C2D_TargetClear(world, C2D_Color32(0, 0, 0, 255));
    SceneOn(world);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawImageAt((C2D_Image){&sSurface, &logical}, 0, 0, 0, NULL, 1, 1);
    if (CtrSettings_VoxelBlur())
        VoxelDiorama();
    BattleIntroBlur(&intro);
    if (bloom > 0.005f)
        VoxelBloomCompose(bloom);
    if (!(Reg(0) & 128))
    {
        /* Blended over the world, not added as the glow was. */
        Blend(5, false, false);
        BattleWorldShadows();
        BattleIntroAtmosphere(&intro);
        BattleWorldCurtain(clear);
        BattleIntroFlash(&intro);
    }
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    GpuSplit();
    PORT_PROF_END(bwPost, PORT_PROF_BW_POST);

    GpuStartEarly();
    PORT_PROF_BEGIN(bwScene);
    if (stereo)
    {
        RenderBattleStereo(clear, slider, &sSceneTex);
        BattleIntroBars(&intro, true);
        PORT_PROF_END(bwScene, PORT_PROF_BW_SCENE);
        return;
    }

    /* The battle's own picture over it: the logical surface again, cleared
     * transparent, composed as RenderEye composes the 2D battle. */
    sParallax = 0.0f;
    sLayerShift = 0.0f;
    BlendForget();
    C2D_TargetClear(sLogical, 0);
    if (sScene) RenderBattleScene(0);
    SceneOn(sLogical);
    Blend(5, false, false);
    if (sScene) HudDrawCrisp(HUD_FLAT);
    /* After a scene composed on its own only the text box is left; without
     * its surface, everything but what the world stands in for. */
    sLayerExclude = sScene ? 63 & ~(1u | 32u | BattleBoxLayers()) : sWorldLayers;
    if (!(Reg(0) & 128)) Compose();
    sLayerExclude = 0;
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    GpuSplit();

    BlendForget();
    SceneOn(sTop);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawImageAt((C2D_Image){&sSurface, &logical}, 0, 0, 0, NULL, 1, 1);
    C2D_Flush();
    BattleIntroBars(&intro, false);
    PORT_PROF_END(bwScene, PORT_PROF_BW_SCENE);
}
#endif

/*
 * A battle transition over the field (CtrVideo_SetTransition).
 *
 * The transitions are compiled for the GBA screen (ctr_gba_transition.h) and
 * shown at the battle scene's scale, 1.5, centred across, 20 pixels of margin
 * each side carrying their edge columns: the battle that follows them is
 * framed the same way. What they do falls in two parts:
 *
 * - The field - the 2D layers or the voxel world, whole, in the logical
 *   surface - moved line by line as their scroll registers say (the swirl,
 *   the slice, the ripple...) and dimmed or brightened as BLDY says, so it is
 *   drawn to the screen in bands of lines that share those.
 * - Their own picture: BG0, their sprites and the backdrop wherever their
 *   windows hide the field. Composed like any GBA screen, band by band of
 *   lines whose registers match (sLineRegs), at 2x into the battle scene's
 *   surface and drawn from it at 0.75 with filtering, as the battle scene
 *   is. 160 lines at 2x do not fit its 256, so the two halves of the picture
 *   lie side by side, a line of overlap each so the filter reads real lines
 *   across the seam.
 */
#define TRANSITION_ZOOM 1.5f
#define TRANSITION_X ((CTR_GAME_WIDTH - 240 * TRANSITION_ZOOM) / 2)
#define TRANSITION_HALF 80
/* Where each half starts in the scene surface: across, and rows down. */
#define TRANSITION_HALF_X 512
#define TRANSITION_HALF_TOP 2

/* The first screen line of GBA line g: ceil(g * 1.5). */
static int TransitionLine(int g)
{
    return (g * 3 + 1) / 2;
}

/* The field's displacement and brightness on GBA line g of the transition. */
typedef struct
{
    int dx, dy;
    float bright;
    bool white;
} TransitionBand;

static TransitionBand TransitionBandAt(int g, unsigned targets)
{
    const uint16_t *line = sLineRegs[g], *base = sLineRegs[0];
    /* BG1: the transitions move the field's three layers together. */
    unsigned control = line[(0x50 - CTR_LINE_REG_FIRST) / 2], effect = (control >> 6) & 3;
    TransitionBand band = {
        (int16_t)(line[(0x14 - CTR_LINE_REG_FIRST) / 2] - base[(0x14 - CTR_LINE_REG_FIRST) / 2]),
        (int16_t)(line[(0x16 - CTR_LINE_REG_FIRST) / 2] - base[(0x16 - CTR_LINE_REG_FIRST) / 2]),
        0.0f, effect == 2};

    /*
     * Line 0's brightness is line 1's. A transition's bands of brightness are
     * written line by line from the end of line 0 on, and line 0 keeps
     * whatever stood before: one line on a GBA, but at 1.5x the top two rows
     * of the 3DS's screen, which stayed the field's own colours, full width,
     * over a screen gone white (hardware, 2026-11-20).
     */
    if (g == 0 && CTR_GBA_LINES > 1)
    {
        const uint16_t *next = sLineRegs[1];
        unsigned c1 = next[(0x50 - CTR_LINE_REG_FIRST) / 2];

        if (((c1 >> 6) & 3) >= 2 && (c1 & targets))
        {
            control = c1;
            effect = (c1 >> 6) & 3;
            line = next;
            band.white = effect == 2;
        }
    }
    if (effect >= 2 && (control & targets))
        band.bright = Min(line[(0x54 - CTR_LINE_REG_FIRST) / 2] & 31, 16) / 16.0f;
    return band;
}

static bool SameBand(const TransitionBand *a, const TransitionBand *b)
{
    return a->dx == b->dx && a->dy == b->dy && a->bright == b->bright && a->white == b->white;
}

/* The field from the logical surface, band by band, onto the target. */
static void TransitionField(void)
{
    for (int g = 0, next; g < CTR_GBA_LINES; g = next)
    {
        TransitionBand band = TransitionBandAt(g, 0x1e);
        C2D_ImageTint tint;
        int sx = (int)roundf(band.dx * TRANSITION_ZOOM), sy = (int)roundf(band.dy * TRANSITION_ZOOM);
        int y0 = TransitionLine(g), y1, x0, x1;

        for (next = g + 1; next < CTR_GBA_LINES; ++next)
        {
            TransitionBand other = TransitionBandAt(next, 0x1e);
            if (!SameBand(&band, &other)) break;
        }
        y1 = TransitionLine(next);
        /* Only what the surface holds: past its edges is the backdrop. */
        x0 = sx < 0 ? -sx : 0;
        x1 = sx > 0 ? CTR_GAME_WIDTH - sx : CTR_GAME_WIDTH;
        if (y0 + sy < 0) y0 = -sy;
        if (y1 + sy > CTR_GAME_HEIGHT) y1 = CTR_GAME_HEIGHT - sy;
        if (x0 >= x1 || y0 >= y1) continue;
        {
            const Tex3DS_SubTexture run = {(u16)(x1 - x0), (u16)(y1 - y0),
                (x0 + sx) / 512.0f, 1.0f - (y0 + sy) / 256.0f,
                (x1 + sx) / 512.0f, 1.0f - (y1 + sy) / 256.0f};
            unsigned c = band.white ? 255 : 0;

            C2D_PlainImageTint(&tint, C2D_Color32(c, c, c, 255), band.bright);
            C2D_DrawImageAt((C2D_Image){&sSurface, &run}, x0, y0, 0,
                            band.bright > 0.0f ? &tint : NULL, 1, 1);
        }
    }
}

/*
 * Groups of registers a band of the transition's lines must share, as
 * [first, end) offsets: BG0's scroll, the windows, the blending.
 */
static const uint8_t sBg0Regs[2] = {0x10, 0x14};
static const uint8_t sWindowRegs[2] = {0x40, 0x4c};
/* BLDY is left out: brightness is applied as the picture is drawn. */
static const uint8_t sBlendRegs[2] = {0x50, 0x54};

static bool SameRegs(int a, int b, const uint8_t group[2])
{
    unsigned first = (group[0] - CTR_LINE_REG_FIRST) / 2, count = (group[1] - group[0]) / 2;

    return !memcmp(&sLineRegs[a][first], &sLineRegs[b][first], count * sizeof(uint16_t));
}

/* The end of the band of lines from y, before end, that shares these groups. */
static int BandEnd(int y, int end, const uint8_t (*const groups[])[2], unsigned count)
{
    int next = y + 1;

    for (; next < end; ++next)
        for (unsigned g = 0; g < count; ++g)
            if (!SameRegs(y, next, *groups[g])) return next;
    return next;
}

/* Line y's registers for composing the picture: the brightness effect is
 * drawn later, per line, over the picture and the field alike. */
static const uint16_t *PictureRegs(int y)
{
    static uint16_t regs[CTR_LINE_REGS];
    unsigned index = (0x50 - CTR_LINE_REG_FIRST) / 2;

    memcpy(regs, sLineRegs[y], sizeof(regs));
    if (((regs[index] >> 6) & 3) >= 2) regs[index] &= ~0xc0u;
    return regs;
}

/*
 * Which of the transition's own layers hold anything this frame: BG0 (a tile
 * that is not blank anywhere in its map) and its sprites. A wipe or a slice
 * is only windows over the field: their BG0 is blank and they have no
 * sprites, and composing those through 160 bands of windows is what cost a
 * frame and a half on an Old 3DS.
 */
static unsigned TransitionLayersPresent(void)
{
    unsigned display = Reg(0), present = 0;

    if (display & 0x100)
    {
        unsigned control = Reg(8), size = control >> 14;
        unsigned map = ((control >> 8) & 31) * 0x800, chars = ((control >> 2) & 3) * 0x4000;
        unsigned entries = 1024u * (size == 0 ? 1 : size == 3 ? 4 : 2);
        bool color256 = (control & 128) != 0;
        unsigned last = 0x10000;

        for (unsigned i = 0; i < entries && !(present & 1); ++i)
        {
            unsigned entry = Read16(map + i * 2);
            unsigned address = chars + (entry & 1023) * (color256 ? 64 : 32);

            if (entry == last || address >= 0x10000) continue;
            last = entry;
            sTileProbe = true;
            if (GetTileSlot(address, entry >> 12, color256) >= 0) present |= 1;
            sTileProbe = false;
        }
    }
    if (display & 0x1000)
        for (unsigned i = 0; i < 128 && !(present & 16); ++i)
        {
            unsigned attr0 = sMemory.oam[i * 4];

            /* An entry the game parks hidden is not a sprite on screen. */
            if (TransitionOam(i) && ((attr0 & 0x100) || !(attr0 & 0x200))) present |= 16;
        }
    return present;
}

/* One half of the picture: its lines and where they go in the surface. */
static void TransitionHalf(int h, int *first, int *end)
{
    *first = h * TRANSITION_HALF - 1;
    *end = (h + 1) * TRANSITION_HALF + 1;
    if (*first < 0) *first = 0;
    if (*end > CTR_GBA_LINES) *end = CTR_GBA_LINES;
    sOffX = (float)(h * TRANSITION_HALF_X);
    sOffY = TRANSITION_HALF_TOP - h * TRANSITION_HALF * SCENE_ZOOM;
}

/*
 * The transition's own picture into the scene surface (see above).
 *
 * Composed band by band as windows dictate, every band walks BG0 and every
 * sprite again behind a scissor of its own; a wipe moves its window edges on
 * every line, and 160 bands of that was a frame and more on an Old 3DS. So
 * the work is split by what actually changes line by line:
 *
 * 1. The backdrop where the windows hide the field: solid rectangles, band
 *    by band of the window registers, no scissor needed.
 * 2. BG0 and the sprites where the windows show them everywhere they are
 *    seen: drawn once, or once per band of BG0's scroll and the blending
 *    (the mugshots' two halves) - a handful of passes, not 160.
 * 3. Only a layer the windows show in some places and hide in others is
 *    composed band by band through them.
 */
static void TransitionCompose(void)
{
    static const uint8_t (*const windowGroups[])[2] = {&sWindowRegs};
    static const uint8_t (*const layerGroups[])[2] = {&sBg0Regs, &sBlendRegs};
    static const uint8_t (*const allGroups[])[2] = {&sBg0Regs, &sWindowRegs, &sBlendRegs};
    float zoom = sZoom, offX = sOffX, offY = sOffY;
    int viewX = sViewX, viewY = sViewY, surfaceH = sSurfaceH;
    bool fieldLayers = sFieldLayers, fieldUi = sFieldUi;
    /* Per layer (BG0, sprites): 1 seen shown, 2 seen hidden. */
    unsigned bg0 = 0, obj = 0, uniform, mixed, present, bands[3] = {0, 0, 0};
    bool fromTexture;
    uint32_t rgb = CtrVideo_RGBA8(sMemory.palette[0] & 0x7fff, true);
    uint32_t backdrop = C2D_Color32(rgb >> 24, rgb >> 16, rgb >> 8, 255);

    sTransitionCompose = true;
    sFieldLayers = sFieldUi = false;
    sViewX = sViewY = 0;
    sZoom = SCENE_ZOOM;
    sSurfaceH = SCENE_H;
    sObjFilter = OBJ_TRANSITION;
    BlendForget();
    sSceneCached = false;
    sSceneDropped = 5;
    C2D_TargetClear(sScene, 0);
    SceneOn(sScene);
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    sScissored = false;
    Blend(5, false, false);

    for (int h = 0, first, end; h < 2; ++h)
    {
        TransitionHalf(h, &first, &end);
        ViewBase();
        for (int y = first, next; y < end; y = next)
        {
            int rects[WINDOW_RECTS][4];
            unsigned masks[WINDOW_RECTS], count;

            next = BandEnd(y, end, windowGroups, 1);
            sRegLine = sLineRegs[y];
            ++bands[0];
            if (Reg(0) & 128) continue;
            count = WindowPartition(y, next, rects, masks);
            for (unsigned i = 0; i < count; ++i)
            {
                bg0 |= (masks[i] & 1) ? 1 : 2;
                obj |= (masks[i] & 16) ? 1 : 2;
                if (!(masks[i] & 0x0e))
                    C2D_DrawRectSolid(rects[i][0], rects[i][1], 0, rects[i][2] - rects[i][0],
                                      rects[i][3] - rects[i][1], backdrop);
            }
        }
    }

    present = TransitionLayersPresent();
    uniform = ((bg0 == 1 ? 1u : 0u) | (obj == 1 ? 16u : 0u)) & present;
    mixed = ((bg0 == 3 ? 1u : 0u) | (obj == 3 ? 16u : 0u)) & present;
    /* A pass of BG0 alone, with its texture ready: pieces of that texture,
     * which clip themselves, so no scissor and no flush between the bands. */
    fromTexture = (present & 1) && LayerDrawable(0) && !(Reg(8) & 0x40);
    sTransitionQuads = fromTexture && !(uniform & 16);
    for (int h = 0, first, end; uniform && h < 2; ++h)
    {
        TransitionHalf(h, &first, &end);
        if (sTransitionQuads) ViewBase();
        for (int y = first, next; y < end; y = next)
        {
            next = BandEnd(y, end, layerGroups, 2);
            sRegLine = PictureRegs(y);
            ++bands[1];
            if (Reg(0) & 128) continue;
            if (sTransitionQuads)
            {
                /* The blend state again only where its registers change. */
                if (y == first || !SameRegs(y - 1, y, sBlendRegs)) BlendForget();
            }
            else
            {
                /* Blend() keeps its state between calls; BLDY may differ here. */
                BlendForget();
                C2D_Flush();
                Scissor(0, y, 240, next);
                sScissored = true;
            }
            sClipX0 = 0; sClipX1 = 240;
            sClipY0 = y; sClipY1 = next;
            Layers(uniform | 32u);
        }
    }
    sTransitionLayers = mixed | 32u;
    /* The mugshots: their sprites went whole above, behind a scissor; BG0
     * through the windows needs none. */
    sTransitionQuads = fromTexture && !(mixed & 16);
    if (sTransitionQuads && sScissored)
    {
        C2D_Flush();
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        sScissored = false;
    }
    for (int h = 0, first, end; mixed && h < 2; ++h)
    {
        TransitionHalf(h, &first, &end);
        if (sTransitionQuads) ViewBase();
        for (int y = first, next; y < end; y = next)
        {
            next = BandEnd(y, end, allGroups, 3);
            sRegLine = PictureRegs(y);
            ++bands[2];
            if (Reg(0) & 128) continue;
            if (!sTransitionQuads || y == first || !SameRegs(y - 1, y, sBlendRegs)) BlendForget();
            ComposeBand(y, next);
        }
    }
    sRegLine = NULL;
    C2D_Flush();
    C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
    sScissored = false;
    C3D_FrameSplit(0);
    /*
     * What a costly transition is made of (hns614): one in four took 11 ms
     * a frame here on an Old 3DS (tr.compose, hns613's log). The frame with
     * the most bands of each transition is logged: the bands of each pass,
     * which layers went whole and which through windows, and which registers
     * differ between lines (H and V scroll of BG0, windows, blend), with the
     * tiles drawn.
     */
    {
        static unsigned most;
        static uint32_t lastFrame;
        unsigned total = bands[0] + bands[1] + bands[2], differ = 0;

        if (sStats.frames - lastFrame > 60) most = 0;
        lastFrame = sStats.frames;
        for (int y = 1; y < CTR_GBA_LINES; ++y)
        {
            const uint16_t *a = sLineRegs[y - 1], *b = sLineRegs[y];

            if (a[(0x10 - CTR_LINE_REG_FIRST) / 2] != b[(0x10 - CTR_LINE_REG_FIRST) / 2]) differ |= 1;
            if (a[(0x12 - CTR_LINE_REG_FIRST) / 2] != b[(0x12 - CTR_LINE_REG_FIRST) / 2]) differ |= 2;
            for (unsigned r = 0x40; r < 0x4c; r += 2)
                if (a[(r - CTR_LINE_REG_FIRST) / 2] != b[(r - CTR_LINE_REG_FIRST) / 2]) differ |= 4;
            for (unsigned r = 0x50; r < 0x56; r += 2)
                if (a[(r - CTR_LINE_REG_FIRST) / 2] != b[(r - CTR_LINE_REG_FIRST) / 2]) differ |= 8;
        }
        if (total > most + 8)
        {
            const uint16_t *l0 = sLineRegs[0];

            most = total;
            CtrLog_Write(CTR_LOG_VIDEO, "transition picture f=%lu: bands window %u, whole %u, windowed %u; layers whole %02x "
                         "windowed %02x present %02x; lines differ in%s%s%s%s; DISPCNT %04x BG0CNT %04x BLDCNT %04x "
                         "WININ %04x WINOUT %04x; tiles %lu; from texture %u", (unsigned long)sStats.frames, bands[0], bands[1], bands[2],
                         uniform, mixed, present, differ & 1 ? " BG0-H" : "", differ & 2 ? " BG0-V" : "",
                         differ & 4 ? " windows" : "", differ & 8 ? " blend" : "", (unsigned)sMemory.regs[0],
                         (unsigned)sMemory.regs[4], (unsigned)l0[(0x50 - CTR_LINE_REG_FIRST) / 2],
                         (unsigned)l0[(0x48 - CTR_LINE_REG_FIRST) / 2], (unsigned)l0[(0x4a - CTR_LINE_REG_FIRST) / 2],
                         (unsigned long)sStats.tiles, (unsigned)sTransitionQuads);
        }
    }

    sObjFilter = OBJ_ALL;
    sTransitionCompose = false;
    sTransitionQuads = false;
    sFieldLayers = fieldLayers;
    sFieldUi = fieldUi;
    sViewX = viewX;
    sViewY = viewY;
    sZoom = zoom;
    sOffX = offX;
    sOffY = offY;
    sSurfaceH = surfaceH;
    ClipToView();
    BlendForget();
}

/* The transition's picture from the scene surface onto the target. */
static void TransitionPicture(void)
{
    const uint16_t *line = sLineRegs[0];
    unsigned control = line[(0x50 - CTR_LINE_REG_FIRST) / 2];
    const float scale = TRANSITION_ZOOM / SCENE_ZOOM;

    /* BG0 blended over the field (the big Poké Ball): the picture holds BG0
     * already weighted by EVA; the field underneath keeps its EVB. */
    if (((control >> 6) & 3) == 1 && (control & 1) && (control & 0x0e00))
    {
        unsigned evb = Min((line[(0x52 - CTR_LINE_REG_FIRST) / 2] >> 8) & 31, 16) * 255 / 16;

        C2D_Flush();
        C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_CONSTANT_ALPHA, GPU_ONE, GPU_ZERO);
        C3D_BlendingColor(evb << 24);
    }
    for (int g = 0, next; g < CTR_GBA_LINES; g = next)
    {
        /* The picture's brightness: BG0 and the sprites, line by line. */
        TransitionBand band = TransitionBandAt(g, 0x11);
        int h = g / TRANSITION_HALF, halfEnd = (h + 1) * TRANSITION_HALF;
        C2D_ImageTint tint;
        unsigned c = band.white ? 255 : 0;

        for (next = g + 1; next < halfEnd; ++next)
        {
            TransitionBand other = TransitionBandAt(next, 0x11);
            if (other.bright != band.bright || other.white != band.white) break;
        }
        C2D_PlainImageTint(&tint, C2D_Color32(c, c, c, 255), band.bright);
        {
            /* Rows of this band in the half, and on the screen. */
            float top = TRANSITION_HALF_TOP + (g - h * TRANSITION_HALF) * SCENE_ZOOM;
            float bottom = TRANSITION_HALF_TOP + (next - h * TRANSITION_HALF) * SCENE_ZOOM;
            float v0 = 1.0f - top / SCENE_H, v1 = 1.0f - bottom / SCENE_H;
            float left = (float)(h * TRANSITION_HALF_X) / SCENE_W;
            float right = (float)(h * TRANSITION_HALF_X + 240 * SCENE_ZOOM) / SCENE_W;
            float y = g * TRANSITION_ZOOM;
            const Tex3DS_SubTexture part = {(u16)(240 * SCENE_ZOOM), (u16)(bottom - top),
                left, v0, right, v1};
            /* The margins: the picture's first and last columns, stretched. */
            float edge0 = left + 0.5f / SCENE_W, edge1 = right - 0.5f / SCENE_W;
            const Tex3DS_SubTexture leftEdge = {1, (u16)(bottom - top), edge0, v0, edge0, v1};
            const Tex3DS_SubTexture rightEdge = {1, (u16)(bottom - top), edge1, v0, edge1, v1};
            const C2D_ImageTint *t = band.bright > 0.0f ? &tint : NULL;

            C2D_DrawImageAt((C2D_Image){&sSceneTex, &part}, TRANSITION_X, y, 0, t, scale, scale);
            C2D_DrawImageAt((C2D_Image){&sSceneTex, &leftEdge}, 0, y, 0, t, TRANSITION_X, scale);
            C2D_DrawImageAt((C2D_Image){&sSceneTex, &rightEdge}, CTR_GAME_WIDTH - TRANSITION_X, y, 0,
                            t, TRANSITION_X, scale);
        }
    }
    C2D_Flush();
    BlendForget();
}

static void RenderTransition(bool voxel, uint32_t clear)
{
    /* The field, whole: its layers as they stand before the first line. */
    static uint16_t fieldRegs[CTR_LINE_REGS];

    /* Timed apart since hns613: a transition into battle draws for 13 ms a
     * frame on an Old 3DS (43 fps), and the log did not say which part. */
    PORT_PROF_BEGIN(trField);
    memcpy(fieldRegs, sLineRegs[0], sizeof(fieldRegs));
    /* Its brightness is the bands' (TransitionField). */
    fieldRegs[(0x50 - CTR_LINE_REG_FIRST) / 2] = 0;
    sParallax = 0;
    sLayerShift = 0;
    BlendForget();
#if CTR_VOXEL_ENABLED
    if (voxel)
    {
        CtrVoxel_SetBrightness(0.0f, 0.0f, false);
        C2D_TargetClear(sLogical, clear);
        CtrVoxel_Draw(sLogical, -1);
        sSceneOn = NULL; /* drawn on with C3D_FrameDrawOn, behind SceneOn's back */
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        C3D_FrameSplit(0);
        C2D_Prepare();
        C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
        BlendForget();
    }
    else
#else
    (void)voxel;
#endif
    {
        C2D_TargetClear(sLogical, clear);
        SceneOn(sLogical);
        Blend(5, false, false);
        sRegLine = fieldRegs;
        sLayerExclude = 1;
        sObjFilter = OBJ_FIELD;
        ClipToView();
        if (!(Reg(0) & 128)) Layers(63);
        sObjFilter = OBJ_ALL;
        sLayerExclude = 0;
        sRegLine = NULL;
        C2D_Flush();
        C3D_FrameSplit(0);
        BlendForget();
    }

    PORT_PROF_END(trField, PORT_PROF_TR_FIELD);
    {
        PORT_PROF_BEGIN(trCompose);
        if (sScene) TransitionCompose();
        C2D_Flush();
        PORT_PROF_END(trCompose, PORT_PROF_TR_COMPOSE);
    }
    {
        PORT_PROF_BEGIN(trDraw);
        C2D_TargetClear(sTop, clear);
        SceneOn(sTop);
        C2D_ViewReset();
        Blend(5, false, false);
        TransitionField();
        C2D_Flush();
        PORT_PROF_END(trDraw, PORT_PROF_TR_DRAW);
    }
    {
        PORT_PROF_BEGIN(trPicture);
        if (sScene) TransitionPicture();
        C2D_Flush();
        C3D_FrameSplit(0);
        PORT_PROF_END(trPicture, PORT_PROF_TR_PICTURE);
    }
}

/*
 * How many depth planes this frame can be split into.
 *
 * A layer that blends with whatever lies beneath it has to keep that beneath
 * in the same surface, so everything from its priority down stays together.
 * That is GBA alpha blending, which needs a target-1 layer, a target-2 layer
 * and a nonzero second coefficient (the overworld leaves the effect enabled
 * with no target-1 layer at all, which blends nothing), and a sprite in the
 * semi-transparent OBJ mode, which blends whatever its own priority allows.
 *
 * The result is planes 0..count-2 holding one priority each and the last
 * holding the rest, so the planes never change what a frame looks like.
 */
/* The depth slots this frame actually draws something in. */
static unsigned UsedSlots(void)
{
    unsigned display = Reg(0), mode = display & 7, used = 0;

    for (unsigned bg = 0; bg < 4; ++bg)
    {
        if (!(display & (0x100u << bg))) continue;
        if ((mode == 1 && bg == 3) || (mode == 2 && bg < 2)) continue;
        used |= SLOT_BG(Reg(8 + bg * 2) & 3);
    }
    if (display & 0x1000)
        for (unsigned i = 0; i < 128; ++i)
        {
            unsigned attr0 = sMemory.oam[i * 4];

            if (!(attr0 & 0x100) && (attr0 & 0x200)) continue;
            if (((attr0 >> 10) & 3) >= 2) continue;
            used |= SLOT_OBJ((sMemory.oam[i * 4 + 2] >> 10) & 3);
        }
    return used;
}

/*
 * The slots of each plane, front to back: every slot in use its own plane,
 * from the nearest, while planes last; the last plane takes all the rest, and
 * everything from priority `merge` back (layers scrolled together) is one.
 * So the depths go where the picture has something - the intro's bike scene
 * is its sprites, its near layer and its far ones, not three priorities of
 * which the first is empty.
 */
static unsigned sBandSlots[CTR_BANDS];

static unsigned BandsFromSlots(unsigned used, unsigned merge)
{
    unsigned count = 0, cut = merge < 4 ? SLOT_OBJ(merge) : 256u, done = 0;
    /*
     * What is in front of layers scrolled together keeps a plane of its own
     * even when planes are short: the field's text window shares priority 0
     * with sprites, and with two planes the sprites took the near one and
     * left the window flat on the map.
     */
    unsigned front = sBandCount - (cut < 256 && (used & ~(cut - 1)) ? 1 : 0);

    if (!sBandCount) return 0;
    for (unsigned bit = 1; bit < cut; bit <<= 1)
    {
        if (!(used & bit)) continue;
        if (count + 1 < front) sBandSlots[count++] = bit;
        else
            /* The last plane before the cut: this slot and all up to it. */
            sBandSlots[count++] = (cut - 1) & ~(bit - 1);
        done = (bit << 1) - 1;
        if (count == front) { done = cut - 1; break; }
    }
    /* The last plane: everything behind what has a plane already. */
    if (count < sBandCount && (used & ~done)) sBandSlots[count++] = SLOTS_ALL & ~done;
    else if (count) sBandSlots[count - 1] |= SLOTS_ALL & ~done;
    if (count == 0) sBandSlots[count++] = SLOTS_ALL;
    /* The first plane also takes the empty slots in front of it. */
    sBandSlots[0] |= (sBandSlots[0] & -sBandSlots[0]) - 1;
    return count;
}

static unsigned DepthPlanes(void)
{
    unsigned display = Reg(0);
    unsigned merge = 4;

    /*
     * Blending no longer merges planes: a plane with something that blends
     * gets what lies behind it underneath, colour only (RenderBands).
     */
    /*
     * Backgrounds scrolled together are one image cut into layers, like the
     * three metatile layers of the field, and giving them different depths
     * pulls their tiles a pixel apart. Only a shared nonzero scroll means
     * that: on a still screen every layer sits at zero and they are separate
     * pictures stacked on each other, which is exactly where depth belongs.
     */
    for (unsigned bg = 0; bg + 1 < 4 && merge; ++bg)
        for (unsigned other = bg + 1; other < 4 && merge; ++other)
        {
            unsigned scroll = Reg(0x10 + bg * 4) | (Reg(0x12 + bg * 4) << 16);
            unsigned priority, otherPriority;

            if (!(display & (0x100u << bg)) || !(display & (0x100u << other))) continue;
            if (!scroll || scroll != (Reg(0x10 + other * 4) | (Reg(0x12 + other * 4) << 16)))
                continue;
            priority = Reg(8 + bg * 2) & 3;
            otherPriority = Reg(8 + other * 2) & 3;
            if (otherPriority < priority) priority = otherPriority;
            if (priority < merge) merge = priority;
        }
    /*
     * The slots stay in use for the rest of the scene: a sprite that comes
     * and goes - the logo's letters, a sparkle - would otherwise move every
     * layer behind it from one plane to the next and back, the depth of the
     * whole picture flickering with it. A scene is its display control and
     * background priorities; when they change, so may the depths.
     */
    {
        static unsigned sticky, stickyKey;
        unsigned key = (display & 0x1f07) | (Reg(8) & 3) << 16 | (Reg(10) & 3) << 18
                     | (Reg(12) & 3) << 20 | (Reg(14) & 3) << 22 | (unsigned)sStage << 24;

        if (key != stickyKey) sticky = 0;
        stickyKey = key;
        sticky |= UsedSlots();
        return BandsFromSlots(sticky, merge);
    }
}

/*
 * The depth slots holding something that blends with what lies beneath it:
 * a first target of BLDCNT's alpha blend, or a semi-transparent sprite.
 */
static unsigned BlendingPriorities(void)
{
    unsigned display = Reg(0), control = Reg(0x50), found = 0;
    unsigned target1 = control & 63, target2 = (control >> 8) & 63;
    bool alpha = ((control >> 6) & 3) == 1 && target1 && target2 && ((Reg(0x52) >> 8) & 31);

    if (alpha)
        for (unsigned bg = 0; bg < 4; ++bg)
            if ((target1 & (1u << bg)) && (display & (0x100u << bg)))
                found |= SLOT_BG(Reg(8 + bg * 2) & 3);
    if (display & 0x1000)
        for (unsigned i = 0; i < 128; ++i)
        {
            unsigned attr0 = sMemory.oam[i * 4], mode = (attr0 >> 10) & 3;

            if (!(attr0 & 0x100) && (attr0 & 0x200)) continue;
            if (mode == 1 || (mode == 0 && alpha && (target1 & 16)))
                found |= SLOT_OBJ((sMemory.oam[i * 4 + 2] >> 10) & 3);
        }
    return found;
}

/*
 * Released again once unused for a few seconds - the slider lowered, or the
 * voxel overworld on screen, which never composes planes. They are 768 KiB of
 * VRAM, and kept for good after the title screen was shown in 3D they left
 * the overworld's atlases, pages and chunks starving for it.
 */
#define CTR_BANDS_IDLE_FRAMES 180
static uint32_t sBandsUsedFrame;
/* Asked by the overworld when an atlas found no VRAM (sPlaneReleaseAsked,
 * declared with the bottom screen's surface); honoured before the next frame
 * opens, since deleting a render target may wait for the GPU. */
void CtrVideo_RequestPlaneRelease(void)
{
    sPlaneReleaseAsked = true;
}

/*
 * sPlaneShrinkAsked (declared with the stage's layer textures): asked by a
 * stage whose layer textures did not fit beside three planes: the intro's four
 * 256x512 layers (1 MiB) and three planes (768 KiB) are more than an Old 3DS
 * has free. Giving up the nearest plane is enough for them, and the stage
 * keeps two depths; giving up all of them had it composed per eye, and at
 * 30 fps.
 */

/*
 * Set inside a frame that wanted the planes and found none. They are made
 * before the next frame opens: a failed attempt frees the planes it did get,
 * and C3D_RenderTargetDelete inside an open frame is svcBreak(USERBREAK_PANIC)
 * in citro3d - on an Old 3DS, whose VRAM often holds only two of the three,
 * that was opening a menu with the slider up. Until then, per eye.
 */
static bool sBandsWanted;

static void BandsRelease(void)
{
    for (unsigned i = 0; i < CTR_BANDS; ++i)
    {
        if (sBand[i]) { ClearWhenMadeForget(sBand[i]); C3D_RenderTargetDelete(sBand[i]); }
        if (sBandTex[i].data) C3D_TexDelete(&sBandTex[i]);
        sBand[i] = NULL;
        memset(&sBandTex[i], 0, sizeof(sBandTex[i]));
    }
    sBandCount = 0;
    sBandsReady = false;
}

/*
 * Outside the frame (LayersPrepare): the depth planes, unless a stage is
 * using them, and the bottom screen's surface when no screen wants it.
 * Whether anything went.
 */
static bool ReleaseIdleSurfaces(void)
{
    bool any = false;

    if (sBandsReady && !sStage)
    {
        BandsRelease();
        any = true;
    }
    if (sBottom && !sBottomInUse)
    {
        BottomRelease();
        any = true;
    }
    if (any)
        CtrLog_Write(CTR_LOG_VIDEO, "VRAM short: idle 3D planes / bottom surface released "
                     "(VRAM free=%lu)", (unsigned long)vramSpaceFree());
    return any;
}

/* The last plane goes; outside the frame, like BandsRelease. */
static void BandsShrink(void)
{
    unsigned last = sBandCount - 1;

    ClearWhenMadeForget(sBand[last]);
    C3D_RenderTargetDelete(sBand[last]);
    C3D_TexDelete(&sBandTex[last]);
    sBand[last] = NULL;
    memset(&sBandTex[last], 0, sizeof(sBandTex[last]));
    --sBandCount;
}

/* Allocated on first use: a console that never opens the 3D slider never pays
 * the VRAM. A failure here is not fatal, it just keeps the direct path. */
static bool BandsCreate(void);

/* In the frame: whether the planes are there, asking for them if not. */
static bool BandsUsable(void)
{
    sBandsUsedFrame = sStats.frames;
    if (!sBandsReady) sBandsWanted = true;
    return sBandsReady;
}

/* Outside the frame only; see sBandsWanted. */
static bool BandsReady(void)
{
    sBandsUsedFrame = sStats.frames;
    if (sBandsReady) return true;
    if (sBandsFailed && sStats.frames < sBandsRetryFrame) return false;
    for (unsigned attempt = 0; attempt < 3 && !sBandsReady; ++attempt)
    {
        if (BandsCreate())
            sBandsReady = true;
        /*
         * The overworld keeps an atlas per tileset pair it has met, and a
         * 2D screen - a menu, a battle - is where that VRAM is wanted back:
         * the atlases of maps not on screen go, the current map's stay.
         */
        else if (attempt == 0)
        {
#if CTR_VOXEL_ENABLED
            CtrVoxel_ReleaseIdleVram();
#endif
        }
        /*
         * Back from a battle, its scene surface is kept a few seconds in case
         * another one follows, and the field has taken its layer textures
         * back meanwhile: the planes did not fit beside both and stayed away,
         * flat. On the field the planes come first.
         */
        else if (attempt == 1 && sScene && !sBattle && !sTransition)
            SceneRelease();
        else
            break;
    }
    if (!sBandsReady)
    {
        if (!sBandsFailed)
            CtrLog_Write(CTR_LOG_ERROR, "VIDEO: no VRAM for 3D depth planes (free=%lu); composing "
                         "per eye, retrying later", (unsigned long)vramSpaceFree());
        sBandsFailed = true;
        sBandsRetryFrame = sStats.frames + CTR_BANDS_RETRY_FRAMES;
        return false;
    }
    sBandsFailed = false;
    CtrLog_Write(CTR_LOG_VIDEO, "3D depth planes ready (VRAM free=%lu)",
                 (unsigned long)vramSpaceFree());
    return true;
}

/* The three planes and their targets, or nothing at all. */
static bool BandsCreate(void)
{
    for (unsigned i = 0; i < CTR_BANDS; ++i)
    {
        /* 5551: the GBA's own 15 bits and the one bit of cover a plane
         * needs, at half the VRAM of RGBA8 - 768 KiB for all three, which an
         * Old 3DS has beside the overworld's arenas; 1.5 MiB it did not. */
        if (!C3D_TexInitVRAM(&sBandTex[i], 512, 256, GPU_RGBA5551)) goto fail;
        C3D_TexSetFilter(&sBandTex[i], GPU_NEAREST, GPU_NEAREST);
        C3D_TexSetWrap(&sBandTex[i], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
        /* No depth buffer: Citro2D draws in submission order, and clearing one
         * per plane per frame is memory traffic this path exists to avoid. */
        sBand[i] = C3D_RenderTargetCreateFromTex(&sBandTex[i], GPU_TEXFACE_2D, 0, -1);
        if (!sBand[i]) goto fail;
        ClearWhenMade(sBand[i]);
        sBandCount = i + 1;
    }
    return true;
fail:
    /* Two planes still give the interface its depth (see BandsShrink). */
    if (sBandCount >= 2)
    {
        unsigned i = sBandCount;

        if (sBand[i]) { ClearWhenMadeForget(sBand[i]); C3D_RenderTargetDelete(sBand[i]); }
        if (sBandTex[i].data) C3D_TexDelete(&sBandTex[i]);
        sBand[i] = NULL;
        memset(&sBandTex[i], 0, sizeof(sBandTex[i]));
        return true;
    }
    BandsRelease();
    return false;
}

/*
 * Plane i holds priority i on its own, except the last, which holds every
 * remaining priority so that anything blending with what is beneath it keeps
 * that beneath in the same surface. The last plane therefore always reaches
 * priority 3, sits at the screen plane and carries the backdrop; the others
 * start transparent and are stacked on top of it.
 */
static unsigned BandMask(unsigned band, unsigned count)
{
    (void)count;
    return sBandSlots[band];
}

static float BandDepth(unsigned band, unsigned count)
{
    return band + 1 < count ? (float)(CTR_PRIORITIES - 1 - band) : 0.0f;
}

/*
 * C2D_TargetClear for a plane. The GPU fills a 16-bit surface with the low
 * half of the value it is given, and C2D_TargetClear gives it the RGBA8 word,
 * whose low half is blue and alpha: opaque black came out blue, and any
 * backdrop some other colour. The colour is packed as RGBA5551 instead.
 */
static void PlaneClear(C3D_RenderTarget *target, uint32_t color)
{
    unsigned r = color & 255, g = (color >> 8) & 255, b = (color >> 16) & 255, a = color >> 24;

    C2D_Flush();
    C3D_FrameSplit(0);
    C3D_RenderTargetClear(target, C3D_CLEAR_ALL,
                          (r >> 3) << 11 | (g >> 3) << 6 | (b >> 3) << 1 | (a >= 128), 0);
}

/* Composes every depth plane into its own surface, with no displacement. */
/*
 * Where in a plane of these slots something blends, in GBA coordinates: the
 * box round its blending sprites, or false when a background blends, or the
 * screen is one whose sprites this cannot place - then the whole view.
 */
static bool BlendBox(unsigned slots, int *x0, int *y0, int *x1, int *y1)
{
    static const uint8_t dimensions[3][4][2] = {
        {{8,8},{16,16},{32,32},{64,64}},
        {{16,8},{32,8},{32,16},{64,32}},
        {{8,16},{8,32},{16,32},{32,64}}
    };
    unsigned display = Reg(0), control = Reg(0x50);
    unsigned target1 = control & 63;
    bool alpha = ((control >> 6) & 3) == 1;
    /*
     * The 2D field's sprites are placed on its 400x240 view as DrawObjects
     * places them; the window partition keeps to the box (ComposeBand). The
     * fog, the ash and the sand are one picture over the whole view, the
     * weather's particles are repeated across it (DrawObjects), and the
     * PokéNav's bands place their sprites themselves: those take the whole
     * view.
     */
    bool field = !sStage && !sCentred && !sBattle && !sTransitionCompose;

    if (!(sStage || sCentred || field) || sNavBand || ((display & 0x6000) && !field)) return false;
    for (unsigned bg = 0; bg < 4 && alpha; ++bg)
        if ((target1 & (1u << bg)) && (display & (0x100u << bg)) && (slots & SLOT_BG(Reg(8 + bg * 2) & 3)))
            return false;
    *x0 = *y0 = 1 << 20;
    *x1 = *y1 = -(1 << 20);
    for (unsigned i = 0; i < 128; ++i)
    {
        unsigned attr0 = sMemory.oam[i * 4], attr1 = sMemory.oam[i * 4 + 1];
        unsigned mode = (attr0 >> 10) & 3, shape = attr0 >> 14;
        bool affine = (attr0 & 0x100) != 0, twice = affine && (attr0 & 0x200);
        int x, y, w, h;

        if ((!affine && (attr0 & 0x200)) || shape == 3) continue;
        if (!(slots & SLOT_OBJ((sMemory.oam[i * 4 + 2] >> 10) & 3))) continue;
        if (!(mode == 1 || (mode == 0 && alpha && (target1 & 16)))) continue;
        w = dimensions[shape][attr1 >> 14][0] << twice;
        h = dimensions[shape][attr1 >> 14][1] << twice;
        x = (int)(attr1 & 511);
        y = (int)(attr0 & 255);
        if (field)
        {
            if ((sFogOam[i >> 5] | sLatticeOam[i >> 5] | sParticleOam[i >> 5]) & (1u << (i & 31))) return false;
            if (x >= VIEW_RIGHT) x -= 512;
            if (sOamAnchored[i >> 5] & (1u << (i & 31))) y = OamUnwrapY(i, y);
            else if (y >= VIEW_BOTTOM) y -= 256;
            if (sFieldUi && (sScreenOam[i >> 5] & (1u << (i & 31))))
                PlaceScreenObject((int)i, (unsigned)w, (unsigned)h, false, &x, &y);
        }
        else
        {
            if (x + w > 512) x -= 512;
            if (y + h > 256) y -= 256;
        }
        if (x < *x0) *x0 = x;
        if (y < *y0) *y0 = y;
        if (x + w > *x1) *x1 = x + w;
        if (y + h > *y1) *y1 = y + h;
    }
    return *x0 < *x1;
}

/*
 * A plane whose layers blend needs what lies behind them to blend with, and
 * the planes behind it are other surfaces. So that plane is first given the
 * whole picture behind it - the backdrop and every further priority -
 * written to its colour but not its alpha, which stays clear: where its own
 * layers draw, they blend with the right colours and make the pixel opaque;
 * everywhere else it stays transparent and the plane behind shows at its own
 * depth. The logo over the intro's leaves, a sprite's shadow on the field,
 * keep their depth instead of flattening the frame to one plane.
 */
static void RenderBands(unsigned count, uint32_t backdrop)
{
    unsigned blending = BlendingPriorities();

    sParallax = 0;
    for (int band = (int)count - 1; band >= 0; --band)
    {
        unsigned mask = BandMask(band, count);
        bool last = band + 1 == (int)count, behind = !last && (blending & mask);
        uint32_t before;

        sLayerShift = 0;
        BlendForget();
        PlaneClear(sBand[band], last ? backdrop : behind ? backdrop & 0x00ffffff : 0);
        SceneOn(sBand[band]);
        if (behind)
        {
            C2D_Flush();
            C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_RED | GPU_WRITE_GREEN | GPU_WRITE_BLUE);
            unsigned top = mask;

            while (top & (top - 1)) top &= top - 1;
            int x0, y0, x1, y1;

            /* Every slot behind this plane's. */
            sPriorityMask = SLOTS_ALL & ~((top << 1) - 1);
            Blend(5, false, false);
            StageUnderlay();
            /* Only under what blends: the logo, not the whole scene again. */
            if (BlendBox(mask, &x0, &y0, &x1, &y1))
            {
                if (x0 > sClipX0) sClipX0 = x0;
                if (y0 > sClipY0) sClipY0 = y0;
                if (x1 < sClipX1) sClipX1 = x1;
                if (y1 < sClipY1) sClipY1 = y1;
                C2D_Flush();
                Scissor(sClipX0, sClipY0, sClipX1, sClipY1);
                sScissored = true;
            }
            if (!(Reg(0) & 128) && sClipX0 < sClipX1 && sClipY0 < sClipY1) Compose();
            ClipToView();
            sScissored = false;
            C2D_Flush();
            C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
            C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
            BlendForget();
        }
        before = sStats.tiles;
        sFieldDarkDrawn = false;
        sPriorityMask = mask;
        if (last)
        {
            Blend(5, false, false);
            StageUnderlay();
        }
        if (!(Reg(0) & 128)) Compose();
        C2D_Flush();
        C3D_SetScissor(GPU_SCISSOR_DISABLE, 0, 0, 0, 0);
        /* The furthest plane carries the backdrop, so it is never empty. */
        sBandUsed[band] = sStats.tiles != before || band + 1 == (int)count || sFieldDarkDrawn;
    }
    sPriorityMask = SLOTS_ALL;
    /* Rendering to a texture and then sampling it needs a command split. */
    C3D_FrameSplit(0);
}

/* Stacks the depth planes on one screen buffer, each displaced by its depth. */
static void BlitBands(C3D_RenderTarget *target, unsigned count, float parallax)
{
    const Tex3DS_SubTexture logical = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};

    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    /*
     * The furthest plane sits at the screen plane in both eyes and is opaque
     * all over (it carries the backdrop): it is copied, not blended, and
     * nothing needs clearing under it. The nearer planes blend over it.
     */
    C2D_Flush();
    /* The poison step's mosaic, plane by plane (FieldMosaic). */
    if (FieldMosaic() > 1 && MosaicTarget())
    {
        unsigned n = FieldMosaic();

        MosaicDraw(target, (C2D_Image){&sBandTex[count - 1], &logical}, 0, n, true);
        for (int band = (int)count - 2; band >= 0; --band)
            if (sBandUsed[band])
                MosaicDraw(target, (C2D_Image){&sBandTex[band], &logical}, parallax * BandDepth(band, count), n, false);
        SceneOn(target);
        C2D_ViewReset();
        Blend(5, false, false);
        StageFlash();
        C2D_Flush();
        return;
    }
    C3D_AlphaTest(false, GPU_ALWAYS, 0);
    C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO);
    C2D_DrawImageAt((C2D_Image){&sBandTex[count - 1], &logical}, 0, 0, 0, NULL, 1, 1);
    Blend(5, false, false);
    for (int band = (int)count - 2; band >= 0; --band)
        if (sBandUsed[band])
        {
            float dx = parallax * BandDepth(band, count);

            C2D_DrawImageAt((C2D_Image){&sBandTex[band], &logical}, dx, 0, 0, NULL, 1, 1);
            /*
             * hns710: a cave's dark (FieldDarkness) is in the plane of BG0's
             * priority, moved by dx in this eye, so a strip at one screen
             * edge showed the lit cave of the planes behind (the user's photo,
             * 12-02). The plane's edge column is stretched over that strip:
             * dark where the edge is dark, the light where its circle reaches
             * the edge, as the plane would have been past the screen.
             */
            if ((BandMask(band, count) & SLOT_BG(0)) && dx != 0.0f && !sFieldVoxel && FieldLightShown())
            {
                float w = fabsf(dx);
                float column = dx > 0.0f ? 0.0f : (float)(CTR_GAME_WIDTH - 1);
                const Tex3DS_SubTexture edge = {1, CTR_GAME_HEIGHT, column / 512.0f, 1,
                    (column + 1.0f) / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};

                C2D_DrawImageAt((C2D_Image){&sBandTex[band], &edge}, dx > 0.0f ? 0.0f : CTR_GAME_WIDTH - w,
                                0, 0, NULL, w, 1);
            }
        }
    /* Over the planes, at the screen's own depth. */
    StageFlash();
    C2D_Flush();
}

#ifndef CTR_SHOW_FPS
#define CTR_SHOW_FPS 1
#endif
#if CTR_SHOW_FPS
/*
 * The FPS counter (SHOW_FPS=1), shown when the options turn it on
 * (CtrSettings_ShowFps): a 3x5 pixel font, each pixel a 1x1 solid
 * rectangle, over a translucent box in the top-left corner. Drawn last, over
 * whatever the frame composed, and at zero parallax in both eyes.
 */
#define FPS_PIXEL 1.0f
#define FPS_ADVANCE (4 * FPS_PIXEL)

static const char *const sFpsGlyphs[] =
{
    "111101101101111", "010110010010111", "111001111100111", "111001111001111",
    "101101111001001", "111100111001111", "111100111101111", "111001001001001",
    "111101111101111", "111101111001111",
    "111100111100100", /* F */
    "111101111100100", /* P */
    "001001010100100", /* / */
};
#endif

/* Game frames a second, hidden ones included (CtrPlatform_FrameCount): the
 * game's speed, beside the pictures a second the counter always showed.
 * With real-time pacing (3ds_platform.c) the two differ on a slow frame. */
static float sGameFps;
static uint64_t sGameFpsMark;

/*
 * The field's poison step (fldeff_misc.c, Task_FieldPoisonEffect) is a mosaic
 * that swells to 10 pixels and back, and the mosaic is not composed here: the
 * step had a sound and nothing to see. It is a white flash over the view
 * instead (violet up to hns476; white is what the player knows it as), as deep as the mosaic is coarse - on whatever drew the field, the
 * 2D layers or the voxel world, which reads no register at all.
 */
static unsigned PoisonVeil(void)
{
    unsigned size = Reg(0x4c) & 15;

    return size > 10 ? 150 : size * 15;
}

/*
 * The HOME button refused in a local wireless session (3ds_platform.c): the
 * system draws nothing, so the game shows it was pressed - a house crossed
 * out, in the top screen's top right corner, for a second and a half.
 */
static uint32_t sNoHomeUntil;

void CtrVideo_ShowNoHome(void)
{
    sNoHomeUntil = sStats.frames + 90;
}

static void DrawNoHome(C3D_RenderTarget *target)
{
    const float x = CTR_GAME_WIDTH - 34, y = 6, w = 28;
    const u32 white = C2D_Color32(255, 255, 255, 255), red = C2D_Color32(230, 40, 40, 255);

    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawCircleSolid(x + w / 2, y + w / 2, 0, w / 2, C2D_Color32(0, 0, 0, 170));
    /* The house: its roof and its walls, a door cut out of them. */
    C2D_DrawTriangle(x + 6, y + 14, white, x + 14, y + 6, white, x + 22, y + 14, white, 0);
    C2D_DrawRectSolid(x + 8, y + 14, 0, 12, 8, white);
    C2D_DrawRectSolid(x + 12, y + 17, 0, 4, 5, C2D_Color32(0, 0, 0, 255));
    /* Crossed out. */
    C2D_DrawLine(x + 6, y + 6, red, x + 22, y + 22, red, 3, 0);
    C2D_Flush();
}

/*
 * Game Corner HD (3ds_gamecorner.c): Voltorb Flip's board at the screen's own
 * size, put over the GBA's magnified picture - which still runs under it,
 * the game unchanged. One texture, written again only when the board's
 * state changed.
 */
static C3D_Tex sCornerTex;
static bool sCornerTexFailed;
static uint16_t sCornerPixels[CTR_GAME_WIDTH * CTR_GAME_HEIGHT];

static bool CornerTopReady(void)
{
    bool changed = false;

    if (!CtrGameCorner_TopFrame(sCornerPixels, &changed))
        return false;
    if (!sCornerTex.data)
    {
        if (sCornerTexFailed || !C3D_TexInit(&sCornerTex, 512, 256, GPU_RGBA5551))
        {
            if (!sCornerTexFailed)
                CtrLog_Write(CTR_LOG_VIDEO, "game corner: no memory for its texture; the GBA's picture shown");
            sCornerTexFailed = true;
            return false;
        }
        C3D_TexSetFilter(&sCornerTex, GPU_NEAREST, GPU_NEAREST);
        changed = true;
    }
    if (changed)
    {
        uint16_t *data = sCornerTex.data;

        for (unsigned y = 0; y < CTR_GAME_HEIGHT; ++y)
            for (unsigned x = 0; x < CTR_GAME_WIDTH; ++x)
                data[CtrVideo_Texel(x, y, 512)] = sCornerPixels[y * CTR_GAME_WIDTH + x];
        C3D_TexFlush(&sCornerTex);
    }
    return true;
}

static void DrawCornerTop(C3D_RenderTarget *target)
{
    const Tex3DS_SubTexture whole = {CTR_GAME_WIDTH, CTR_GAME_HEIGHT, 0, 1,
        CTR_GAME_WIDTH / 512.0f, 1 - CTR_GAME_HEIGHT / 256.0f};

    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawImageAt((C2D_Image){&sCornerTex, &whole}, 0, 0, 0, NULL, 1, 1);
    C2D_Flush();
}

static void DrawPoisonVeil(C3D_RenderTarget *target, unsigned alpha)
{
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawRectSolid(0, 0, 0, CTR_GAME_WIDTH, CTR_GAME_HEIGHT, C2D_Color32(255, 255, 255, alpha));
}

#if CTR_SHOW_FPS
static void DrawFps(C3D_RenderTarget *target)
{
    unsigned fps = (unsigned)(sStats.fps + 0.5f), game = (unsigned)(sGameFps + 0.5f);
    unsigned glyphs[12], count = 0;
    char digits[8];
    int length = snprintf(digits, sizeof(digits), "%u/%u", fps > 999 ? 999 : fps, game > 999 ? 999 : game);

    glyphs[count++] = 10;   /* F */
    glyphs[count++] = 11;   /* P */
    glyphs[count++] = 5;    /* S, which is a 5 */
    glyphs[count++] = ~0u;  /* space */
    for (int i = 0; i < length; ++i)
        glyphs[count++] = digits[i] == '/' ? 12u : (unsigned)(digits[i] - '0');

    /* Whatever path composed the frame, the counter draws with the 2D
     * program and no depth test, as RenderVoxel's UI pass does. */
    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawRectSolid(2, 2, 0, count * FPS_ADVANCE + FPS_PIXEL * 3, 5 * FPS_PIXEL + FPS_PIXEL * 4,
                      C2D_Color32(0, 0, 0, 160));
    for (unsigned i = 0; i < count; ++i)
    {
        if (glyphs[i] == ~0u) continue;
        const char *bits = sFpsGlyphs[glyphs[i]];
        float x = 2 + FPS_PIXEL * 2 + i * FPS_ADVANCE, y = 2 + FPS_PIXEL * 2;
        for (unsigned p = 0; p < 15; ++p)
            if (bits[p] == '1')
                C2D_DrawRectSolid(x + (p % 3) * FPS_PIXEL, y + (p / 3) * FPS_PIXEL, 0,
                                  FPS_PIXEL, FPS_PIXEL, C2D_Color32(255, 255, 255, 255));
    }
    C2D_Flush();
}
#endif

/*
 * The battle speed badge (CtrPlatform_BattleSpeedBadge): ">> X2", ">> X1.5"
 * in the top right corner, in the FPS counter's 3x5 pixel font at 3x, over a
 * translucent box. Drawn last, like the counter, at zero parallax.
 */
#define BADGE_PIXEL 3.0f
static const char *const sBadgeGlyphs[] =
{
    "111101101101111", "010110010010111", "111001111100111", "111001111001111",
    "101101111001001", "111100111001111", "111100111101111", "111001001001001",
    "111101111101111", "111101111001111",
    "101101010101101", /* X */
    "000000000000010", /* . */
};

static void DrawSpeedBadge(C3D_RenderTarget *target, int halves)
{
    char text[16];
    unsigned glyphs[6], count = 0;
    float width = 0.0f, x, y;
    const float arrows = 2 * (3 * BADGE_PIXEL + BADGE_PIXEL), pad = 2 * BADGE_PIXEL;
    const u32 white = C2D_Color32(255, 255, 255, 255);

    halves = halves < 2 ? 2 : halves > 8 ? 8 : halves;
    snprintf(text, sizeof(text), "X%d%s", halves / 2, halves & 1 ? ".5" : "");
    for (const char *c = text; *c && count < 6; ++c)
        glyphs[count++] = *c == 'X' ? 10u : *c == '.' ? 11u : (unsigned)(*c - '0');
    for (unsigned i = 0; i < count; ++i)
        width += (glyphs[i] == 11 ? 2 : 4) * BADGE_PIXEL;
    x = CTR_GAME_WIDTH - 4 - (pad + arrows + width + pad);
    y = 4;

    C2D_Prepare();
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    BlendForget();
    SceneOn(target);
    C2D_ViewReset();
    Blend(5, false, false);
    C2D_DrawRectSolid(x, y, 0, pad + arrows + width + pad, 5 * BADGE_PIXEL + 2 * pad, C2D_Color32(0, 0, 0, 160));
    x += pad;
    y += pad;
    /* Two arrowheads: fast forward. */
    for (int i = 0; i < 2; ++i)
    {
        float ax = x + i * 4 * BADGE_PIXEL;

        C2D_DrawTriangle(ax, y, white, ax, y + 5 * BADGE_PIXEL, white, ax + 3 * BADGE_PIXEL, y + 2.5f * BADGE_PIXEL, white, 0);
    }
    x += arrows;
    for (unsigned i = 0; i < count; ++i)
    {
        const char *bits = sBadgeGlyphs[glyphs[i]];

        for (unsigned p = 0; p < 15; ++p)
            if (bits[p] == '1')
                C2D_DrawRectSolid(x + (p % 3) * BADGE_PIXEL, y + (p / 3) * BADGE_PIXEL, 0, BADGE_PIXEL, BADGE_PIXEL, white);
        x += (glyphs[i] == 11 ? 2 : 4) * BADGE_PIXEL;
    }
    C2D_Flush();
}

/*
 * The bottom screen runs some of the game's menus without showing them (the
 * party menu, the bag): while it does, the top screen keeps the last frame it
 * presented, the world as it was when the menu opened. Nothing is rendered;
 * the frame is only paced to the display.
 */
static bool sHoldTop;

void CtrVideo_HoldTop(bool hold)
{
    if (hold != sHoldTop)
        CtrLog_Write(CTR_LOG_VIDEO, "top screen %s at frame %lu", hold ? "held" : "released",
                     (unsigned long)sStats.frames);
    sHoldTop = hold;
}

#ifdef CTR_FRAME_DUMP
#define CTR_DUMP_SLIDER CtrDumpSlider()
/* Measurement builds: the 3D slider from sdmc:/3ds/hns3ds/slider.txt. */
static __attribute__((unused)) float CtrDumpSlider(void)
{
    static int read;
    static float value;

    if (!read)
    {
        FILE *file = fopen("sdmc:/3ds/hns3ds/slider.txt", "r");

        read = 1;
        if (file) { value = 1.0f; fclose(file); }
    }
    return value;
}
#endif

#if CTR_VOXEL_ENABLED
/*
 * The voxel world's VRAM follows its option (CtrVoxel_ParkVram): given back a
 * second after the world was last wanted, claimed again as soon as it is.
 * Claimed again after the 2D surfaces held for other screens go - they come
 * back on demand - so that the arenas find VRAM in one piece, as at start-up.
 * Outside the frame, like every release here.
 */
#define VOXEL_PARK_FRAMES 60u
#define VOXEL_UNPARK_RETRY_FRAMES 120u

static void VoxelVramManage(void)
{
    static uint32_t sUnwanted, sRetryFrame;
    bool wanted = CtrSettings_Voxel();

    if (!wanted)
    {
        /* A voxel battle ends when the field's world next updates: with the
         * world switched off on the way back, never, and its VRAM stayed
         * held (the scene cycling test: the next 2D battle found no room for
         * its scene surface). No battle on show: it is over. */
        if (CtrVoxel_InBattle() && !sBattle && !sBattleRequested)
            CtrVoxel_EndBattle();
        if (++sUnwanted >= VOXEL_PARK_FRAMES && CtrVoxel_HoldsVram() && !CtrVoxel_InBattle())
        {
            StereoSurfaceRelease();
            CtrVoxel_ParkVram();
            /* The planes the 2D field asked for when the world still held
             * this VRAM wait for their retry no longer: with the world just
             * switched off they waited 300 frames, flat. */
            if (sBandsFailed)
                sBandsRetryFrame = sStats.frames;
        }
        return;
    }
    sUnwanted = 0;
    if (CtrVoxel_HoldsVram() || sStats.frames < sRetryFrame)
        return;
    StereoSurfaceRelease();
    if (sBandsReady) BandsRelease();
    LayersRelease();
    if (!sBattleRequested && !sTransitionRequested) { SceneRelease(); SlotsRelease(); }
    ObjWindowRelease();
    if (sBottom && !sBottomInUse) BottomRelease();
    if (!CtrVoxel_UnparkVram())
    {
        sRetryFrame = sStats.frames + VOXEL_UNPARK_RETRY_FRAMES;
        CtrLog_Write(CTR_LOG_ERROR, "VOXEL: no VRAM to bring the world back (free=%lu, largest=%lu); retrying",
                     (unsigned long)vramSpaceFree(), (unsigned long)CtrGpuMem_LargestVram());
    }
}
#endif

/*
 * The map tour's pictures (3ds_tour.c): the top screen as shown, taken when
 * the GPU has finished drawing it - at the start of the next frame's present.
 * A request made in a frame's game code names that frame, which is drawn by
 * the present ending it; so the request waits one present, and the picture
 * is taken at the start of the one after. Converted as the display's own
 * transfer converts it (RGB8, rotated as the LCD's buffer is).
 */
void CtrTour_WritePng(const char *path, const uint8_t *rgb, int width, int height);
static char sShotPath[64];
static unsigned sShotState;

void CtrVideo_RequestShot(const char *path)
{
    snprintf(sShotPath, sizeof(sShotPath), "%s", path);
    sShotState = 1;
}

/*
 * The scene tour's contact sheets: a picture taken at half size into slot k
 * of a 6 x 5 grid (1200 x 600), written out as one PNG by
 * CtrVideo_WriteSheet.
 */
#define SHEET_COLS 6
#define SHEET_ROWS 5
#define SHEET_W (SHEET_COLS * 200)
#define SHEET_H (SHEET_ROWS * 120)
static uint8_t *sSheet;
static int sSheetSlot = -1;

void CtrVideo_RequestSheetShot(uint8_t slot)
{
    if (!sSheet)
    {
        sSheet = malloc(SHEET_W * SHEET_H * 3);
        if (sSheet)
            memset(sSheet, 32, SHEET_W * SHEET_H * 3);
    }
    if (!sSheet || slot >= SHEET_COLS * SHEET_ROWS)
        return;
    sSheetSlot = slot;
    sShotPath[0] = '\0';
    sShotState = 1;
}

static void SheetPut(const uint8_t *rgb)
{
    unsigned ox = (sSheetSlot % SHEET_COLS) * 200, oy = (sSheetSlot / SHEET_COLS) * 120;

    for (unsigned y = 0; y < 120; ++y)
        for (unsigned x = 0; x < 200; ++x)
        {
            const uint8_t *a = rgb + ((y * 2) * 400 + x * 2) * 3;
            const uint8_t *b = a + 400 * 3;
            uint8_t *out = sSheet + ((oy + y) * SHEET_W + ox + x) * 3;

            for (unsigned c = 0; c < 3; ++c)
                out[c] = (uint8_t)((a[c] + a[c + 3] + b[c] + b[c + 3] + 2) / 4);
        }
    sSheetSlot = -1;
}

void CtrVideo_WriteSheet(const char *path)
{
    bool CtrTour_NoSheets(void);

    if (!sSheet)
        return;
    if (!CtrTour_NoSheets())
        CtrTour_WritePng(path, sSheet, SHEET_W, SHEET_H);
    memset(sSheet, 32, SHEET_W * SHEET_H * 3);
}

static void TourShotCapture(void)
{
    static uint8_t *rgb;
    const unsigned w = 400, h = 240;

    if (sShotState == 1)
    {
        sShotState = 2;
        return;
    }
    if (sShotState != 2) return;
    sShotState = 0;
    if (!rgb) rgb = malloc(w * h * 3);
    if (!rgb || !sTop)
    {
        CtrLog_Write(CTR_LOG_ERROR, "map tour: no memory for the picture %s", sShotPath);
        return;
    }
    /*
     * Read by the CPU from the screen target itself, after FrameBegin has
     * waited for the GPU: a display transfer queued inside the frame ran
     * after the read, and every picture was the one before. The target is
     * the LCD's shape (240 wide, 400 high, the screen turned a quarter),
     * RGBA8 in 8x8 tiles with their pixels in Morton order.
     */
    const uint32_t *tiled = (const uint32_t *)sTop->frameBuf.colorBuf;

    GSPGPU_InvalidateDataCache((void *)tiled, 240 * 400 * 4);
    for (unsigned sy = 0; sy < h; ++sy)
        for (unsigned sx = 0; sx < w; ++sx)
        {
            unsigned bx = h - 1 - sy, by = sx;
            unsigned morton = (bx & 1) | ((by & 1) << 1) | ((bx & 2) << 1) | ((by & 2) << 2)
                            | ((bx & 4) << 2) | ((by & 4) << 3);
            uint32_t pixel = tiled[((by >> 3) * (240 / 8) + (bx >> 3)) * 64 + morton];
            uint8_t *out = rgb + (sy * w + sx) * 3;

            out[0] = pixel >> 24;
            out[1] = pixel >> 16;
            out[2] = pixel >> 8;
        }
    if (sSheetSlot >= 0)
    {
        SheetPut(rgb);
        return;
    }
    CtrTour_WritePng(sShotPath, rgb, w, h);
}

/*
 * The tester's mark (hns608): with debug.txt on the card, R + SELECT held
 * together writes "USER MARK n" into port.log with the frame's number and
 * what the screens were doing, and saves both screens as they were a frame or
 * two before - sdmc:/3ds/hns3ds/marks/mark-n-top.bmp (and -right.bmp with the
 * 3D slider up), mark-n-bottom.bmp. For faults that are hard to put into
 * words: press it when something looks wrong and send the folder with the
 * log. A fault that lasts one frame is gone before a press; a 120 fps video
 * finds those, and the mark still says where in the log to look.
 *
 * Called right after C3D_FrameBegin: the GPU has finished the last frame, so
 * the buffers are whole. The top screen's is the one not shown (the frame
 * before the one on the screen); it is BGR8, column by column from the left,
 * each column from the bottom up - a BMP's own row order, read sideways.
 */
#include <sys/stat.h>

static void MarkBmp(const char *path, const u8 *fb, int width, int height, int bytes)
{
    static u8 row[400 * 3];
    u8 head[54] = {'B', 'M'};
    unsigned size = 54 + (unsigned)width * height * 3;
    FILE *f;
    /* The whole picture in one write: row by row through an unbuffered file
     * a mark took 7 to 12 seconds on an Old 3DS (hns609's log). */
    u8 *all = malloc(size), *out = all;

    if (!fb || width > 400 || !(f = fopen(path, "wb"))) { free(all); return; }
    head[2] = (u8)size; head[3] = (u8)(size >> 8); head[4] = (u8)(size >> 16); head[5] = (u8)(size >> 24);
    head[10] = 54; head[14] = 40;
    head[18] = (u8)width; head[19] = (u8)(width >> 8);
    head[22] = (u8)height; head[23] = (u8)(height >> 8);
    head[26] = 1; head[28] = 24;
    if (all) { memcpy(out, head, sizeof(head)); out += sizeof(head); }
    else fwrite(head, 1, sizeof(head), f);
    for (int y = 0; y < height; ++y)
    {
        for (int x = 0; x < width; ++x)
        {
            const u8 *px = fb + ((size_t)x * height + y) * bytes;

            if (bytes == 3) { row[x * 3] = px[0]; row[x * 3 + 1] = px[1]; row[x * 3 + 2] = px[2]; }
            else
            {
                unsigned v = px[0] | px[1] << 8;

                row[x * 3] = (u8)((v & 31) << 3 | (v & 31) >> 2);
                row[x * 3 + 1] = (u8)(((v >> 5) & 63) << 2 | ((v >> 5) & 63) >> 4);
                row[x * 3 + 2] = (u8)((v >> 11) << 3 | (v >> 11) >> 2);
            }
        }
        if (all) { memcpy(out, row, (size_t)width * 3); out += (size_t)width * 3; }
        else fwrite(row, 1, (size_t)width * 3, f);
    }
    if (all) fwrite(all, 1, size, f);
    free(all);
    fclose(f);
}

static void UserMark(void)
{
    static bool held;
    static unsigned count;
    /* R + SELECT since hns609: the tester's Old 3DS XL has a dead L button. */
    const u32 combo = KEY_R | KEY_SELECT;
    bool now = (hidKeysHeld() & combo) == combo;
    char path[64];
    int topBytes = gfxGetScreenFormat(GFX_TOP) == GSP_BGR8_OES ? 3 : gfxGetScreenFormat(GFX_TOP) == GSP_RGB565_OES ? 2 : 0;
    bool stereo = osGet3DSliderState() > 0.0f;

    /*
     * With fademarks.txt too, a mark by itself in a battle's flash (hns611):
     * the vertical line the tester sees while a send-out's or a recall's
     * white flash fades lasts three frames, and a press comes a quarter of a
     * second late (hns609's marks all show the flash at its height, clean).
     * Taken on the third frame running in which the background's palette or
     * the fade's tint changed: the buffer saved is the frame before the one
     * on the screen, the fade's first or second. Sixteen a session at most,
     * two seconds apart.
     */
    static int fadeAsked = -1;
    static float lastFade;
    static uint32_t lastAuto;
    static unsigned run, autos;
    bool automatic = false;

    if (fadeAsked < 0)
    {
        FILE *f = fopen("sdmc:/3ds/hns3ds/fademarks.txt", "rb");

        fadeAsked = f != NULL;
        if (f) fclose(f);
        if (fadeAsked) CtrLog_Write(CTR_LOG_VIDEO, "fademarks.txt: a mark by itself in a battle's flash");
    }
    if (sBgPaletteStamp >= sStats.frames || sPaletteFade != lastFade) ++run;
    else run = 0;
    lastFade = sPaletteFade;
    if (fadeAsked && sBattle && run == 3 && autos < 16 && sStats.frames - lastAuto > 120 && CtrLog_Enabled())
    {
        automatic = true;
        ++autos;
        lastAuto = sStats.frames;
    }
    if (now == held && !automatic) return;
    if (!automatic)
    {
        held = now;
        if (!now || !CtrLog_Enabled()) return;
    }
    ++count;
    if (automatic)
        CtrLog_Write(CTR_LOG_VIDEO, "USER MARK %u is automatic: fade %.3f, palette stamp %lu", count, sPaletteFade,
                     (unsigned long)sBgPaletteStamp);
    CtrLog_Write(CTR_LOG_VIDEO, "USER MARK %u at frame %lu: cb2=%08lx mode=%d route=%d centred=%u bottom-in-use=%d "
                 "slider=%.2f fps=%.1f gpu=%.2fms", count, (unsigned long)sStats.frames,
                 (unsigned long)CtrProf_Scene(), (int)sStats.mode, (int)sStats.route, (unsigned)sCentredScreen,
                 (int)sBottomInUse, osGet3DSliderState(), sStats.fps, sStats.gpuMs);
    mkdir("sdmc:/3ds/hns3ds/marks", 0777);
    if (topBytes)
    {
        snprintf(path, sizeof(path), "sdmc:/3ds/hns3ds/marks/mark-%03u-top.bmp", count);
        MarkBmp(path, gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL), 400, 240, topBytes);
        if (stereo)
        {
            snprintf(path, sizeof(path), "sdmc:/3ds/hns3ds/marks/mark-%03u-right.bmp", count);
            MarkBmp(path, gfxGetFramebuffer(GFX_TOP, GFX_RIGHT, NULL, NULL), 400, 240, topBytes);
        }
    }
    if (!automatic && gfxGetScreenFormat(GFX_BOTTOM) == GSP_RGB565_OES)
    {
        snprintf(path, sizeof(path), "sdmc:/3ds/hns3ds/marks/mark-%03u-bottom.bmp", count);
        MarkBmp(path, gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL), 320, 240, 2);
    }
    CtrLog_Write(CTR_LOG_VIDEO, "USER MARK %u: screens saved to marks/", count);
}

void CtrVideo_Present(void)
{
    /* The frame's entry tick: its preparation, before FrameBegin. */
    uint64_t entry = svcGetSystemTick();

    sFrameFlat = 0;
    sStats.stereoSampleMs = sStats.stereoEyesMs = 0.0f;
    /* hns934: the roulette's way out, stepped (and logged) once a frame. */
    {
        static uint8_t prev;
        static unsigned long look[2];

        sRouletteExit = CtrRoulette_ExitTick((unsigned long)sStats.frames);
        /* hns937: and the slots' (one or the other is ever under way). */
        {
            uint8_t slots = CtrSlots_ExitTick((unsigned long)sStats.frames);
            uint8_t vf = CtrVoltorbFlip_ExitTick((unsigned long)sStats.frames);

            if (!sRouletteExit) sRouletteExit = slots;
            if (!sRouletteExit) sRouletteExit = vf;
            /* hns938 (Cornsmut): on the way in, black from the field's fade
             * out reaching black to the game's own fade in (the roulette
             * showed the game's own table for two frames first). */
            sCornerEnterBlack = CtrRoulette_EnterFade() == 16 || CtrSlots_EnterFade() == 16
                             || CtrVoltorbFlip_EnterFade() == 16;

        }
        /* hns934: what the top screen is set to, 2 and 60 frames into the
         * field after the roulette (Fable saw the field drawn small at the
         * top left, black to the right and below, after leaving it). */
        if (prev == 2 && sRouletteExit != 2)
        {
            look[0] = (unsigned long)sStats.frames + 2;
            look[1] = (unsigned long)sStats.frames + 60;
        }
        prev = sRouletteExit;
        for (int i = 0; i < 2; ++i)
            if (look[i] && (unsigned long)sStats.frames == look[i])
            {
                look[i] = 0;
                CtrLog_Write(CTR_LOG_VIDEO, "roulette exit +%d: stage %d zoomed %d centred %u gba %d battle %d "
                             "trans %d hold %d view %d,%d clip %d-%d,%d-%d zoom %.2f off %.1f,%.1f route %u "
                             "fieldLayers %d dispcnt %04x bg0-3 %04x %04x %04x %04x mosaic %04x",
                             i ? 60 : 2, sStage, sStageZoomed, sCentredScreen, sGbaPicture, sBattle, sTransition,
                             sHoldTop, sViewX, sViewY, sClipX0, sClipX1, sClipY0, sClipY1, sZoom, sOffX, sOffY,
                             (unsigned)sStats.route, sFieldLayers, Reg(0), Reg(8), Reg(0xa), Reg(0xc), Reg(0xe),
                             Reg(0x4c));
            }
    }
    if (!sMemory.regs) CtrPlatform_Fatal("VIDEO has no logical memory bound");
    /* The PokéNav, the PC's boxes and the bag are drawn on the bottom screen, whether
     * or not the top is held. */
    bool bottomWanted = BottomScreen(sCentredRequested) && !sStageRequested;
    /* hns881: in an emulator the bottom render target is kept for every
     * screen: the CPU-drawn ones reach the screen through it too. */
    bool emuGpu = CtrBottom_EmuGpu();
    static bool vividRead;

    if (emuGpu && !vividRead)
    {
        vividRead = true;
        CtrVideo_VividChanged();
    }
    bool bottomReady = BottomReady(bottomWanted || emuGpu);
    bool bottom = bottomWanted && bottomReady;
    sBottomInUse = bottom;
    /* Nor is the shop's BUY screen ever shown on the top screen while its
     * surface down there is not ready yet. */
    if ((sHoldTop || sCentredRequested == CTR_CENTRED_SHOP) && !bottom)
    {
        sStats.mode = CTR_MODE_OTHER;
        sStats.route = CTR_ROUTE_BLANK;
        sStats.gapMs = sStats.arriveMs = sStats.prepMs = 0.0f;
        CtrBottom_Commit();
        /* hns930: in an emulator the bottom screen reaches the display only
         * through the GPU (EmuBottomDraw, hns881), which this held path
         * skipped: the bottom screen's own pages drawn while the top is held
         * (the Fly map, the Pokegear on its way in) never showed, the bottom
         * stayed black (Cornsmut, Azahar). Drawn and passed on here too; the
         * top screen is not touched. */
        if (emuGpu && bottomReady && C3D_FrameBegin(C3D_FRAME_SYNCDRAW))
        {
            sInFrame = true;
            if (sEmuPending)
            {
                u32 *fb = (u32 *)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);

                sEmuPending = false;
                if (sBottom && fb && gfxGetScreenFormat(GFX_BOTTOM) == GSP_RGB565_OES)
                    C3D_SyncDisplayTransfer((u32 *)sBottom->frameBuf.colorBuf, GX_BUFFER_DIM(BOTTOM_SIZE, BOTTOM_WIDTH),
                                            fb, GX_BUFFER_DIM(BOTTOM_SIZE, BOTTOM_WIDTH),
                                            GX_TRANSFER_FLIP_VERT(0) | GX_TRANSFER_OUT_TILED(0) | GX_TRANSFER_RAW_COPY(0)
                                            | GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB565)
                                            | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB565)
                                            | GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO));
            }
            EmuBottomDraw(0);
            C3D_FrameEnd(0);
            sInFrame = false;
            ++sStats.frames;
            return;
        }
        gspWaitForVBlank();
        ++sStats.frames;
        return;
    }
    /* Wait for previous GPU work before editing the atlas. C3D owns VBlank
     * pacing and swap: no gfxSwapBuffers/gspWaitForVBlank in this path. */
    /* Outside the frame, where deleting a render target may wait for the GPU. */
    /* A battle transition is flat and needs the battle scene's surface, which
     * the planes' VRAM is what keeps out on the 2D field: they go first. */
    if (sBandsReady && (sPlaneReleaseAsked || sTransitionRequested
                        || sStats.frames - sBandsUsedFrame > CTR_BANDS_IDLE_FRAMES))
    {
        BandsRelease();
        CtrLog_Write(CTR_LOG_VIDEO, "3D depth planes released (VRAM free=%lu)",
                     (unsigned long)vramSpaceFree());
    }
    else if (sBandsReady && sPlaneShrinkAsked && sBandCount > 2)
    {
        BandsShrink();
        CtrLog_Write(CTR_LOG_VIDEO, "3D depth planes: %u, the rest to a stage layer (VRAM free=%lu)",
                     sBandCount, (unsigned long)vramSpaceFree());
    }
    sVramAsked = sPlaneReleaseAsked;
    sPlaneReleaseAsked = sPlaneShrinkAsked = false;
    if (sLeavesShown && sLeavesTex[0].data && sStats.frames - sLeavesUsed > 120)
    {
        LeavesRelease();
        sLeavesShown = false;
    }
    if (sBandsWanted && !sTransitionRequested)
    {
        sBandsWanted = false;
        BandsReady();
    }
#if CTR_VOXEL_ENABLED
    VoxelVramManage();
    StereoSurfaceManage();
#endif
    /*
     * The view of this frame. The voxel overworld is never a stage, so a stage
     * only waits on the voxel decision in the unlikely case both are asked.
     */
    sStage = sStageRequested;
    sStageFaded = sStage && sStageFadedRequested;
    sStageZoomed = sStage && sStageZoomedRequested;
    sCentred = sCentredRequested != CTR_CENTRED_NONE && !sStage;
    sCentredScreen = sCentred ? sCentredRequested : CTR_CENTRED_NONE;
    /* The PokéNav's radio is not laid out as its other screens (NavCompose):
     * it goes in the middle as the Pokédex does. */
    if (sCentredScreen == CTR_CENTRED_POKENAV && CtrPokenavRadio_IsOpen()) sCentredScreen = CTR_CENTRED_RADIO;
    /*
     * hns935: the roulette and the slots compose only inside the GBA's
     * 240x160 (the clip cut below, hns906). Leaving, the game loads the
     * field with no VBlank callback, so the view stays theirs a few frames:
     * the field's layer cells drawn then were drawn inside that cut and kept
     * as done, and the field came back as a 240x160 picture at the top left,
     * black to the right and below, until its tiles changed (Cornsmut's
     * recording, Fable). The layer textures go when they leave: the field's
     * first frame draws its layers whole.
     */
    {
        static unsigned prevCentred;

        if ((prevCentred == CTR_CENTRED_ROULETTE || prevCentred == CTR_CENTRED_SLOTS) && sCentredScreen != prevCentred)
        {
            LayersRelease();
            CtrLog_Write(CTR_LOG_VIDEO, "%s left at frame %lu: layer textures released, drawn whole again",
                         prevCentred == CTR_CENTRED_ROULETTE ? "roulette" : "slots", (unsigned long)sStats.frames);
        }
        prevCentred = sCentredScreen;
    }
    sBattle = sBattleRequested && !sStage && !sCentred;
    /*
     * GBA view (Makefile GBA_VIEW): the game is laid out for the GBA's 240x160
     * everywhere. BATTLE_GBA: the battle alone, which is laid out for it in
     * any build (ctr_gba_battle.h). Such a screen is composed as it is
     * anyway, its picture where a stage's is, and only that picture is shown,
     * magnified to the screen's height as the Virtual Console shows it
     * (RenderEye): the GBA's battle, not the magnified widescreen scene.
     */
#if defined(CTR_GBA_VIEW)
    sGbaPicture = !sStage;
#elif defined(CTR_BATTLE_GBA)
    /* OPTIONS > ENHANCEMENTS > BATTLE VIEW: HD (0) the magnified scene with
     * its HD info boxes and text box, GBA (1) the GBA's picture. */
    sGbaPicture = sBattle && CtrExtras_Get("battle_view") == 1;
#else
    sGbaPicture = false;
#endif
    if (sGbaPicture) sBattle = false;
    sInBattle = sBattleRequested;
    sTransition = sTransitionRequested && sLineRegs && !sStage && !sCentred && !sBattle;
    sZoom = sBattle ? CTR_BATTLE_ZOOM : 1.0f;
    /* GBA (120, 112) - the middle of the scene's bottom edge - on screen (200, 192). */
    sOffX = sBattle ? CTR_GAME_WIDTH / 2 - 120 * sZoom : 0.0f;
    sOffY = sBattle ? CTR_GAME_HEIGHT - 48 - 112 * sZoom : 0.0f;
    sShiftZoom = sZoom;
    if (sStage || sCentred)
    {
        sViewX = CTR_STAGE_X;
        /* The PokeNav is on the bottom screen, laid out band by band from
         * its top edge (NavCompose). */
        sViewY = sCentredScreen == CTR_CENTRED_POKENAV ? 0
               : sCentredScreen == CTR_CENTRED_LINK_SAVE ? CTR_GAME_HEIGHT - 160 - 8 : CTR_STAGE_Y;
    }
    else if (sBattle)
    {
        sViewX = sViewY = 0;
    }
    else if (sGbaPicture)
    {
        sViewX = CTR_STAGE_X;
        sViewY = CTR_STAGE_Y;
    }
    else
    {
        sViewX = sViewY = 0;
    }
    ClipToView();
    /* The voxel overworld draws the field itself when it is switched on. */
    sFieldLayers = !sStage && !sCentred && !sBattle && CtrGame_IsOverworld() && !CtrSettings_Voxel();
#ifdef CTR_GBA_VIEW
    /* The field's layer textures and its announced VRAM writes are the wide
     * field's (its 64-column tilemaps, field_camera.c's CTR_WIDE drawing):
     * the GBA's field is read straight from VRAM, as every other screen. */
    sFieldLayers = false;
    VramTrustFrame(false);
#else
    /* The field in 2D or in voxel: the audit found every write announced there. */
    VramTrustFrame(CTR_VRAM_TRUST && !sStage && !sCentred && !sBattle && CtrGame_IsOverworld() && !sTransition
                   && !sFieldBanner && !CtrGame_FieldRawVram());
#endif
    LayersPrepare();
    StageArtPrepare();
    ScenePrepare();
    SlotsPrepare();
    ObjWindowPrepare();
    sVramAsked = false;
    uint64_t waitStart = svcGetSystemTick();
#if CTR_VOXEL_ENABLED
    CtrVoxel_NoteFrameWait(waitStart);
#endif
    /* The bottom screen as written since the last frame, from the VBlank
     * FrameBegin waits for. */
    CtrBottom_Commit();
    /*
     * The GPU's last frame finished before the wait for the VBlank, not
     * after it (hns612). FrameBegin waits for a VBlank first and for the GPU
     * second; the top screen's buffers are swapped when the GPU finishes, and
     * the swap shows at the VBlank after that. With the GPU late - a battle's
     * flash on an Old 3DS, the scenery composed again every frame - it
     * finished after the VBlank FrameBegin had waited for, so the next
     * frame's picture was copied into the buffer still on the screen: a tear
     * down the top screen, three quarters across, for as long as the flash
     * faded (the user's video, 2026-11-25; with the slider down too). Waited
     * for here, a late GPU costs the frame it was already going to miss.
     */
    if (sFrameQueue) gxCmdQueueWait(sFrameQueue, -1);
    LateDeletesRun();
    if (sScaleReleaseWanted || sScaleReclaimWanted)
    {
        if (sScaleReclaimWanted && sScaleTarget) sScaleFailFrame = sStats.frames | 1;
        sScaleReleaseWanted = sScaleReclaimWanted = false;
        ScaleTargetRelease();
    }
    if (!C3D_FrameBegin(C3D_FRAME_SYNCDRAW)) return;
    sInFrame = true;
    UserMark();
    /* A late clear wiped the scene surface's kept scenery, if it was that. */
    if (ClearsRun()) sSceneCached = sSceneEmpty = sTextKept.on = false;
    /* Before anything samples what the CPU wrote since the last frame. */
    TexCacheClear();
    sUploadCommands = 0;
    sRenderReserve = sBattle ? RENDER_RESERVE_MOST : RENDER_RESERVE;
    Flat2D();
    /* The last frame's bottom screen, ahead of the scan (BottomTransfer). */
    if (sEmuPending) EmuBottomTransfer();
    if (bottom) BottomTransfer();
    else
    {
        sBottomPending = 0;
        CtrBottom_GpuColumns(0, false);
    }
    uint64_t start = svcGetSystemTick();
    sStats.waitMs = (start - waitStart) * 1000.0 / SYSCLOCK_ARM11;
    /* FrameBegin waited for the last frame's drawing: this is its time. Read
     * after FrameEnd, as it was, it was the frame before that one's. */
    sStats.gpuMs = C3D_GetDrawingTime();
    {
        /* For the frame profiler: the interval between two FrameBegins (a
         * frame shown twice is over 24 ms), and how far into it the CPU
         * came back (past 16.0 ms the CPU missed the VBlank). */
        static uint64_t sPerfLastBegin;

        sStats.gapMs = sPerfLastBegin ? (start - sPerfLastBegin) * 1000.0f / SYSCLOCK_ARM11 : 0.0f;
        sStats.arriveMs = sPerfLastBegin ? (waitStart - sPerfLastBegin) * 1000.0f / SYSCLOCK_ARM11 : 0.0f;
        sStats.prepMs = (waitStart - entry) * 1000.0f / SYSCLOCK_ARM11;
        sPerfLastBegin = start;
    }
    TourShotCapture();
#ifdef CTR_FRAME_DUMP
    /* The GPU has finished the last frame: its screens, raw, at fixed frames. */
#ifdef CTR_DUMP_OBJWIN
    static unsigned dumped;
    if (sObjWin.ready && sStats.frames % 4 == 0 && dumped++ < 60)
#elif defined(CTR_DUMP_BATTLE)
    static unsigned dumped;
    static uint32_t battleStart;
    if (!sBattle) battleStart = 0;
    else if (!battleStart) battleStart = sStats.frames;
#ifndef CTR_DUMP_FROM
#define CTR_DUMP_FROM 0
#define CTR_DUMP_STEP 30
#endif
    if (sBattle && sStats.frames - battleStart >= CTR_DUMP_FROM && sStats.frames % CTR_DUMP_STEP == 0 && dumped++ < 40)
#else
    if (sStats.frames >= 150 && (sStats.frames - 150) % 150 == 0 && sStats.frames <= 6000)
#endif
    {
        static FILE *dump;

        if (!dump) dump = fopen("sdmc:/3ds/hns3ds/frames.raw", "wb");
        if (dump)
        {
            uint32_t frame = sStats.frames;

            fwrite(&frame, 4, 1, dump);
            fwrite(sTop->frameBuf.colorBuf, 4, 240 * 400, dump);
            if (sStereo && sTopRight) fwrite(sTopRight->frameBuf.colorBuf, 4, 240 * 400, dump);
            else { static uint32_t zero[240 * 400]; fwrite(zero, 4, 240 * 400, dump); }
            fflush(dump);
        }
    }
#endif
#if CTR_VOXEL_ENABLED
    /*
     * FrameBegin waits for the last frame's drawing and for a free screen
     * buffer, so the time between two returns is about a whole number of
     * display frames, but not exactly (gaps of 25-31 ms are seen): over 24 ms
     * is a frame the screen showed twice. Logged with what the frame before it spent - the present
     * (and the voxel builds in it), then the game and its VBlank handler - so
     * that a slow renderer can be told from a slow game on hardware.
     */
    {
        static uint64_t sLastBegin;
        static unsigned sDropsLogged;
        /* A screen that runs at 30 for a while is one finding, not a line per
         * frame: a steady run is logged once a second with how many frames it
         * dropped, and only a hitch of three frames or more is always logged. */
        static uint32_t sLastDropLogged;
        static unsigned sDropsQuiet;
        float gap = sLastBegin ? (start - sLastBegin) * 1000.0f / SYSCLOCK_ARM11 : 0.0f;
        /*
         * Which of the two missed the VBlank: the CPU, if it came back to
         * FrameBegin after it (`arrive` past 16.0, the VBlank's own jitter
         * aside: 16.7 left a 16.7 arrival unnamed), or else the GPU, whose
         * last frame ended `gpuEnd` after that frame began - when the GPU
         * was started (early in the frame, or at FrameEnd) plus the drawing,
         * which FrameBegin has waited for.
         */
        float arrive = sLastBegin ? (waitStart - sLastBegin) * 1000.0f / SYSCLOCK_ARM11 : 0.0f;
        float gpuEnd = sStats.gpuStartMs + sStats.gpuMs;

        if (gap > 24.0f && sStats.frames > 120 && sDropsLogged < 3000)
        {
            if (gap < 45.0f && sStats.frames - sLastDropLogged < 60)
                ++sDropsQuiet;
            else
            {
                const CtrTiming *timing = CtrPlatform_GetTiming();
                const CtrVoxelStats *voxel = CtrVoxel_GetStats();
                float logMs, logAgo;

                CtrLog_LastDrain(&logMs, &logAgo);

                char voxelPart[160];

                ++sDropsLogged;
                sLastDropLogged = sStats.frames;
                /* The voxel figures only for a frame that updated the voxel
                 * world: on a 2D frame they were the last voxel frame's, and
                 * read as the battle's. Drafts are their own figure, not part
                 * of chunks=. */
                if (sStats.voxelFrame)
                    snprintf(voxelPart, sizeof(voxelPart),
                             "voxel=%.1f: world=%.1f atlas=%.1f chunks=%.1f sprites=%.1f "
                             "stream=%.1f anim=%.1f draft=%.1f) after=%.1f/%.1f",
                             voxel->updateMs, voxel->worldMs, voxel->atlasMs,
                             voxel->meshMs - voxel->atlasMs - voxel->draftMs, voxel->spritesMs,
                             voxel->streamMs, voxel->animMs, voxel->draftMs,
                             voxel->afterMs, voxel->afterBudgetMs);
                else
                    snprintf(voxelPart, sizeof(voxelPart), "voxel=-)");
                CtrLog_Write(CTR_LOG_VIDEO, "DROP frame=%lu gap=%.1fms (+%u quiet): present=%.1f "
                             "(%s gpu=%.1f gpuStart=%.1f game=%.1f audio+vblank=%.1f "
                             "arrive=%.1f gpuEnd=%.1f%s bottom=%.1f pre=%.1f log=%.1f@%.0f",
                             (unsigned long)sStats.frames, gap, sDropsQuiet, sStats.cpuMs,
                             voxelPart, sStats.gpuMs, sStats.gpuStartMs,
                             timing->gameMs, timing->vblankMs, arrive, gpuEnd,
                             arrive > 16.0f ? " (cpu late)" : gpuEnd > 15.5f ? " (gpu late)" : "",
                             timing->bottomMs, (waitStart - entry) * 1000.0f / SYSCLOCK_ARM11,
                             logMs, logAgo);
                sDropsQuiet = 0;
            }
        }
        sLastBegin = start;
    }
#endif
    if (sStats.uploads) { ++sDecodeFrames; sDecodeFramesTiles += sStats.uploads; }
    if (sStats.cells) { ++sCellFrames; sCellsTotal += sStats.cells; }
    sStats.tiles = sStats.uploads = sStats.sprites = sStats.cells = 0;
    sFastUsed = 0;
    sBgTicks = sObjTicks = 0;
    sStats.display = Reg(0);
    if (sUsed > CACHE_COUNT - 4096) { memset(sHash, 0, sizeof(sHash)); sUsed = 0; ++sCacheGeneration; }
    PORT_PROF_BEGIN(palette);
    CtrDayNight_Update();
    UpdatePalette();
    KeySectionColours();
    PORT_PROF_END(palette, PORT_PROF_PALETTE);
    if (sStage || sBattle) RecordScroll();
    /* The shown backdrop, faded: sPalette may hold the unfaded one. */
    uint16_t backdrop = (Reg(0) & 128) ? 0x7fff : sMemory.palette[0] & 0x7fff;
    uint32_t rgb = CtrVideo_RGBA8(backdrop, true);
    uint32_t clear = C2D_Color32(rgb >> 24, rgb >> 16, rgb >> 8, 255);
    sBackdropShown = clear;
    /*
     * The 3D slider decides the separation, and at zero the right eye is not
     * composed at all: with 3D off this is the same single pass as before.
     * Whole pixels only, so every layer stays on the pixel grid in both eyes.
     */
    bool field = !sStage && !sCentred && !sBattle && CtrGame_IsOverworld();
    /* Azahar passes its slider only with factor_3d set in its config; a
     * profiling build can fix it (-DCTR_FORCE_SLIDER=1.0f) instead, and a
     * measured scenario can fix it too (3ds_scenario.c). Read before the
     * voxel update: the world is drawn per eye from it (CtrVoxel_SetStereo). */
#ifdef CTR_FORCE_SLIDER
    float slider = CTR_FORCE_SLIDER;
#else
    float slider = CtrScenario_Slider(osGet3DSliderState());
#endif
#if CTR_VOXEL_ENABLED
    /*
     * Preparing the voxel frame is part of the decision. If the atlas or the
     * mesh could not be built this frame, the 2D compositor draws it: leaving
     * the previous map's geometry on screen would show the wrong place.
     */
    /* The overworld, drawn in 3D or - while its first atlas or mesh is still
     * being made - by the 2D compositor. Either way it never takes the depth
     * planes: holding them there is what kept the overworld's atlas out of
     * VRAM for good, the 2D picture standing in for it frame after frame. */
    /* Opt-in from the bottom screen's options (CtrSettings_Voxel). */
    bool overworld = field && CtrSettings_Voxel() && CtrVoxel_IsAvailable();
    /* The slider before the update: the world's eyes are set, and its
     * frustum widened to what they see, before it picks this frame's chunks.
     * Per eye the frame clears and splits twice: the chunk uploads leave the
     * GX queue the room for it. */
    bool voxelStereoWanted = overworld && !sTransition && sTopRight && slider > 0.02f && VoxelStereoWanted();
    CtrVoxel_SetStereo(voxelStereoWanted ? VoxelStereoSlider(slider) : 0.0f);
    if (voxelStereoWanted) sRenderReserve = RENDER_RESERVE_MOST;
    bool voxel = overworld && CtrVoxel_Update();
    /* A new map still being made - a frame or two, behind the fade - is
     * black rather than the 2D picture flashing up before the 3D one. */
    /* hns934: and black from the roulette's fade-out reaching black to the
     * field's first frame (the wheel flashed back bright for 3 frames). */
    /* hns940: and the roulette up before its view is (its first frames
     * showed the game's own table, grey, magnified). */
    bool blank = (overworld && !voxel && CtrVoxel_IsWarmingUp()) || sRouletteExit == 2 || sCornerEnterBlack
              || (CtrRoulette_Up() && sCentredScreen != CTR_CENTRED_ROULETTE);
#else
    const bool voxel = false, overworld = false,
               blank = sRouletteExit == 2 || sCornerEnterBlack || (CtrRoulette_Up() && sCentredScreen != CTR_CENTRED_ROULETTE);
#endif
    /*
     * A battle in front of the voxel world: the world updated as the battle's
     * scenery whenever the option is on, and drawn as it while BG3 shows the
     * scenery - a move's background on BG3 is the 2D battle's, whole.
     */
    sBattleWorld = false;
    sWorldLayers = 0;
#if CTR_VOXEL_ENABLED
    bool battleUpdated = false;
    if (sBattle && CtrSettings_Voxel() && CtrSettings_VoxelBattle() && CtrVoxel_IsAvailableForBattle())
    {
        bool sliding = CtrBattleIntro_Sliding() != 0, moveBg = CtrBattleBg_MoveBgShown() != 0;

        if (!CtrVoxel_InBattle())
            CtrVoxel_BeginBattle();
        /* The intro slides the scenery in line by line: no shake there. */
        CtrVoxel_SetBattleFrame(sliding, sliding || moveBg ? 0.0f : BattleScenerySway(0x1c),
                                sliding || moveBg ? 0.0f : BattleScenerySway(0x1e));
        battleUpdated = CtrVoxel_Update();
        sBattleWorld = battleUpdated && !moveBg && (Reg(0) & 0x800) && !(Reg(0) & 128);
        if (sBattleWorld)
            sWorldLayers = (1u << 3) | (sliding && !VoxelBattle_IsLink() ? (1u << 1) | (1u << 2) : 0u);
    }
#endif
    /* The 2D field centres its text windows as the voxel overlay does. */
    sFieldUi = field && !voxel;
    sFieldVoxel = voxel;
    sFogOverAll = sFieldUi && CtrExtras_Get("dynamic_weather") != 0 && CtrSettings_GetInt("fog_over_all", 1) != 0;
    /* The voxel world's depth is its own (RenderVoxelTo), from any slider
     * position up; the layer parallax of the 2D path means nothing for a 3D
     * scene. The 3D battle and the transitions stay flat. */
#if CTR_VOXEL_ENABLED
    bool voxelStereo = voxelStereoWanted && voxel;
#else
    const bool voxelStereo = false;
#endif
    /* A battle with its scene surface takes any slider position: its depth
     * is not whole pixels (RenderBattleStereo). */
    bool battleStereo = sBattle && sScene && !voxel && !blank && !sBattleWorld && !sTransition
                        && sTopRight && slider > 0.02f;
    /* The same for the battle over the voxel world, once it has the shared
     * stereo surface (asked for here, made before the next frame). */
#if CTR_VOXEL_ENABLED
    bool worldStereo = sBattleWorld && sScene && !bottom && !sTransition && sTopRight && slider > 0.02f;
    /* The world's picture goes into the scene surface (RenderBattleWorld):
     * no surface of its own to wait for. */
    bool worldWanted = worldStereo;
#else
    const bool worldStereo = false;
#endif
    bool stereo = voxelStereo || battleStereo || worldStereo
                  || (!voxel && !blank && !sBattleWorld && !sTransition && sTopRight && slider > 0.0f
                      && roundf(slider * CTR_STEREO_PIXELS) > 0.0f);
    /* A 2D screen composed per eye walks every layer twice, which on an Old
     * 3DS is 30 fps in a menu. Without its planes it stays flat until they
     * can be made (before the next frame, see sBandsWanted). */
    /* The battle scene is two passes of its own (RenderBattleScene), and cheap
     * enough to be composed per eye. A stage is not: the intro and the title
     * draw their waves line by line, and twice that is more than an Old 3DS
     * has in a frame, so they take the planes like any other 2D screen. */
    if (!sStage) sStageWithoutPlanes = false;
    bool planes = stereo && !overworld && !sBattle && !sStageWithoutPlanes && BandsUsable();
    bool planesMissing = stereo && !overworld && !sStage && !sBattle && !planes;
    if (planesMissing) stereo = false;
    if (bottom) stereo = planes = battleStereo = false;
    /* A magnified stage is one flat picture (RenderEye), and so is a screen
     * shown magnified: the depth planes compose the GBA picture at its own
     * size, so with the 3D slider up the Game Corners' games, the Frontier's
     * screens and the contests shrank back to a small picture. */
    if (sStageZoomed || (!sStage && !sBattle && (sCentredScreen == CTR_CENTRED_ZOOMED
                                                 || sCentredScreen == CTR_CENTRED_BLENDER
                                                 || sCentredScreen == CTR_CENTRED_SLOTS
                                                 || sCentredScreen == CTR_CENTRED_ROULETTE)))
        stereo = planes = false;
    if (stereo != sStereo) { gfxSet3D(stereo); sStereo = stereo; }
    /* The voxel world reports the slider in tenths, the 2D path its pixels. */
    sStats.stereo = !stereo ? 0 : voxelStereo ? (uint32_t)ceilf(slider * 10.0f)
                  : battleStereo || worldStereo ? ceilf(slider * BATTLE_BACK_DEPTH - 0.001f)
                  : roundf(slider * CTR_STEREO_PIXELS);
    /* What this frame is and how it is drawn, for the frame profiler: the
     * same choice as the chain below. */
    sStats.route = bottom ? CTR_ROUTE_BOTTOM
                 : sTransition && !blank ? CTR_ROUTE_TRANSITION
                 : voxel ? (voxelStereo && stereo ? CTR_ROUTE_VOXEL_STEREO : CTR_ROUTE_VOXEL)
                 : blank ? CTR_ROUTE_BLANK
                 : sBattleWorld ? (worldStereo ? CTR_ROUTE_BATTLE_WORLD_STEREO : CTR_ROUTE_BATTLE_WORLD)
                 : !stereo ? CTR_ROUTE_MONO
                 : battleStereo ? CTR_ROUTE_BATTLE_STEREO
                 : planes ? CTR_ROUTE_PLANES : CTR_ROUTE_EYES;
#if CTR_VOXEL_ENABLED
    bool voxelBattle = sBattle && battleUpdated;
#else
    const bool voxelBattle = false, worldWanted = false;
#endif
    sStats.mode = bottom ? CTR_MODE_BOTTOM
                : sBattle ? (voxelBattle ? CTR_MODE_BATTLE_VOXEL : CTR_MODE_BATTLE)
                : overworld ? CTR_MODE_FIELD_VOXEL
                : field ? CTR_MODE_FIELD
                : sStage ? CTR_MODE_STAGE
                : sCentred ? CTR_MODE_CENTRED : CTR_MODE_OTHER;
    sStats.sliderPct = (uint8_t)roundf(slider * 100.0f);
    if (slider > 0.02f && sStats.stereo == 0)
        sFrameFlat |= voxel ? CTR_FLAT_NO_VOXEL
                    : sBattleWorld && worldWanted ? CTR_FLAT_NO_SURFACE
                    : planesMissing ? CTR_FLAT_NO_PLANES : CTR_FLAT_OTHER;
    /* The battle's info boxes and text box (DrawBattleTextHd, HudDrawCrisp). */
    HudFrame();
    BoxFrame();
    sHudCrisp = sHud && sScene && !bottom && !blank && !sTransition && !voxel && HudCrispPossible();
    /* Why the boxes are drawn into the scene (magnified with it) when they
     * are: each change, the first few hundred of a session. */
    {
        static int lastCrisp = -1;
        static unsigned told;

        if (sHud && (int)sHudCrisp != lastCrisp && told < 200)
        {
            ++told;
            CtrLog_Write(CTR_LOG_VIDEO, "HUD boxes %s f=%lu covered=%d stereo=%d world=%d dispcnt=%04x winin=%04x winout=%04x bgcnt=%04x/%04x/%04x/%04x",
                         sHudCrisp ? "at screen pixels" : "in the scene", (unsigned long)sStats.frames,
                         sHudCovered, stereo, sBattleWorld, Reg(0), Reg(0x48), Reg(0x4A),
                         Reg(8), Reg(0xa), Reg(0xc), Reg(0xe));
            lastCrisp = sHudCrisp;
        }
    }
    PORT_PROF_BEGIN(layers);
    if (!voxel && !blank) LayersRender();
    if (!voxel && !blank) StageArtRender();
    /* Before anything is composed: it is drawn from within (ComposeBand). */
    sObjWin.ready = false;
    if (!voxel && !blank && !bottom) ObjWindowCompose();
    PORT_PROF_END(layers, PORT_PROF_LAYERS);
    PORT_PROF_BEGIN(draw);

    if (!bottom || sCentredScreen != CTR_CENTRED_POKEDEX_CAUGHT)
        DexFrameGone();
    PORT_PROF_BEGIN(dTop);
    if (bottom)
    {
        /* The top screen is not drawn: it keeps the frame it showed last.
         * The bottom one keeps its own while the Pokédex loads a screen. */
        sPlanes = 0;
        if (!CtrPokedex_HoldFrame()) RenderEye(sBottom, clear, 0.0f);
        /* hns888: the Pokedex frame on the top screen while a catch's page
         * is on this one. */
        if (sCentredScreen == CTR_CENTRED_POKEDEX_CAUGHT)
            DexFrameDraw(sTop);
        /* The trade is on both screens (TallPicture): the top one is drawn
         * after all, for both eyes alike. */
        if (TallPicture())
        {
            RenderTallTop(sTop);
            if (stereo) RenderTallTop(sTopRight);
        }
    }
    else if (sTransition && !blank)
    {
        sPlanes = 0;
        RenderTransition(voxel, clear);
    }
    else if (voxel)
    {
#if CTR_VOXEL_ENABLED
        sPlanes = 0;
        RenderVoxel(clear, voxelStereo && stereo ? slider : 0.0f);
#endif
    }
    else if (blank)
    {
        /* hns940: drawn on as well as cleared. A clear alone does not mark
         * the target used, so it was never sent to the screen: the top kept
         * its last picture (the field frozen half faded on the way into the
         * roulette, Cornsmut's recording). */
        sPlanes = 0;
        C2D_TargetClear(sTop, C2D_Color32(0, 0, 0, 255));
        SceneOn(sTop);
        C2D_ViewReset();
        C2D_DrawRectSolid(0, 0, 0, 400, 240, C2D_Color32(0, 0, 0, 255));
    }
#if CTR_VOXEL_ENABLED
    else if (sBattleWorld)
    {
        sPlanes = 0;
        RenderBattleWorld(clear, worldStereo ? slider : 0.0f);
    }
#endif
    else if (!stereo && sBattle && sScene && !voxel && !blank && !sBattleWorld && !sTransition && !bottom
             && !sTextKeepOff && !CtrPlatform_IsNew3DS() && FlatBattleAsked())
    {
        sPlanes = 0;
        sStereoOneEye = true;
        RenderBattleStereo(clear, 0.0f, NULL);
        sStereoOneEye = false;
    }
    else if (!stereo)
    {
        sPlanes = 0;
        RenderEye(sTop, clear, 0.0f);
    }
    else if (battleStereo)
    {
        sPlanes = 0;
        RenderBattleStereo(clear, slider, NULL);
    }
    else if (planes)
    {
        sPlanes = DepthPlanes();
        RenderBands(sPlanes, clear);
        BlitBands(sTop, sPlanes, sStats.stereo);
        BlitBands(sTopRight, sPlanes, -(float)sStats.stereo);
    }
    else
    {
        /* The battle, or a stage without memory for its planes. */
        sPlanes = 0;
        RenderEye(sTop, clear, sStats.stereo);
        RenderEye(sTopRight, clear, -(float)sStats.stereo);
    }
    PORT_PROF_END(dTop, PORT_PROF_D_TOP);
    PORT_PROF_BEGIN(dExtra);
    if (!bottom && !blank && !voxel && !sTransition && CornerTopReady())
    {
        DrawCornerTop(sTop);
        if (stereo) DrawCornerTop(sTopRight);
    }
    if (sStats.frames < sNoHomeUntil && !bottom)
    {
        DrawNoHome(sTop);
        if (stereo) DrawNoHome(sTopRight);
    }
    if (field && !bottom && !blank && CtrGame_FieldPoison() && PoisonVeil() != 0 && !sMosaicTarget)
    {
        DrawPoisonVeil(sTop, PoisonVeil());
        if (stereo) DrawPoisonVeil(sTopRight, PoisonVeil());
    }
    {
        int speedHalves = CtrPlatform_BattleSpeedBadge();

        if (speedHalves != 0)
        {
            if (!bottom) DrawSpeedBadge(sTop, speedHalves);
            if (stereo) DrawSpeedBadge(sTopRight, speedHalves);
        }
    }
#if CTR_SHOW_FPS
    if (CtrSettings_ShowFps())
    {
        if (!bottom) DrawFps(sTop);
        if (stereo) DrawFps(sTopRight);
    }
#endif
    /* Queued in the frame, behind the drawing into sBottom (BottomTransfer). */
    if (bottom) BottomTransferLater();
    PORT_PROF_END(dExtra, PORT_PROF_D_EXTRA);
    PORT_PROF_BEGIN(dEmu);
    if (emuGpu && bottomReady)
        EmuBottomDraw(!bottom ? 0 : BottomWhole(sCentredScreen) ? BOTTOM_WIDTH : BOTTOM_SIZE);
    PORT_PROF_END(dEmu, PORT_PROF_D_EMU);
    PORT_PROF_END(draw, PORT_PROF_DRAW);
    PORT_PROF_BEGIN(frameEnd);
    float gpuStartMs;
    {
        /* The GPU started early (GpuStartEarly): how many frames, and in how
         * many of them it was still busy when FrameEnd came. */
        static float sEarlyWaitSum;
        static unsigned sEarlyFrames;
        bool early = sGpuEarly, running = GpuFinishEarly();

        gpuStartMs = early ? (sGpuEarlyStart - start) * 1000.0f / SYSCLOCK_ARM11 : -1.0f;

        if (early) { sEarlyWaitSum += running; ++sEarlyFrames; }
        if (sStats.frames % 600 == 599 && (sEarlyFrames || sStereoSplit[0] || sStereoSplit[1]))
        {
            CtrLog_Write(CTR_LOG_VIDEO, "GPU early %s (fps %.1f): in %u frames, still busy at FrameEnd in %.0f%%, "
                         "%.1f cache flushes of %.3f ms a frame; "
                         "3D battle frames: %u scenery and sprites apart, %u whole "
                         "(blend %u mosaic %u bg-front %u slots %u), scenery kept in %u",
                         GpuEarlyThisFrame() ? "on" : "off", sStats.fps,
                         sEarlyFrames, sEarlyFrames ? 100.0f * sEarlyWaitSum / sEarlyFrames : 0.0f,
                         sEarlyFrames ? sFlushes / (float)sEarlyFrames : 0.0f,
                         sFlushes ? sFlushTicks * 1000.0f / SYSCLOCK_ARM11 / sFlushes : 0.0f,
                         sStereoSplit[0], sStereoSplit[1], sStereoWhy[0], sStereoWhy[1], sStereoWhy[2],
                         sStereoWhy[3], sSceneReused);
            if (sSceneEmptyReused)
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle frames: empty scenery not composed in %u", sSceneEmptyReused);
            CtrLog_Write(CTR_LOG_VIDEO, "3D battle scenery composed again: place %u fade %u regs %u lines %u "
                         "palette %u vram bg0 %u bg1 %u bg2 %u bg3 %u", sSceneMissWhy[0], sSceneMissWhy[1],
                         sSceneMissWhy[2], sSceneMissWhy[3], sSceneMissWhy[4], sSceneMissWhy[5], sSceneMissWhy[6],
                         sSceneMissWhy[7], sSceneMissWhy[8]);
            CtrLog_Write(CTR_LOG_VIDEO, "3D battle scenery not kept before: unknown %u whole/2D %u slots %u released %u "
                         "world %u transition %u; other key %u", sSceneDropWhy[0], sSceneDropWhy[1], sSceneDropWhy[2],
                         sSceneDropWhy[3], sSceneDropWhy[4], sSceneDropWhy[5], sSceneOtherKey);
            if (sSceneMissWhy[2])
            {
                char line[160];
                int at = 0;

                for (unsigned i = 4; i < 0x30 && at < 140; ++i)
                    if (sSceneRegMiss[i]) at += snprintf(line + at, sizeof(line) - at, " %02x:%u", i * 2, sSceneRegMiss[i]);
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle scenery: registers that changed first (offset:frames)%s", line);
            }
            if (sStereoPlanned[0] | sStereoPlanned[1])
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle whole frames with the scenery only placed first: %u (+%u ending a run)", sStereoPlanned[0], sStereoPlanned[1]);
            sStereoPlanned[0] = sStereoPlanned[1] = 0;
            if (sLoosePasses)
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle loose sprites: %u drawn in %u passes (both eyes)", sLooseDrawn, sLoosePasses);
            sLooseDrawn = sLoosePasses = 0;
            if (sStripsOnce[0] | sStripsOnce[1])
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle strips once for both eyes: above %u frames, ground %u frames", sStripsOnce[0], sStripsOnce[1]);
            sStripsOnce[0] = sStripsOnce[1] = 0;
            if (sTextKeptFrames | sTextMadeFrames)
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle text box and strips: kept in %u frames, composed in %u (the box kept in %u of those); the box alone in %u (text above it %u)", sTextKeptFrames, sTextMadeFrames, sBoxKeptFrames, sBoxOnlyFrames, sBoxOnlyAbove);
            sTextKeptFrames = sTextMadeFrames = sBoxKeptFrames = sBoxOnlyFrames = sBoxOnlyAbove = 0;
            if (sTextWhy[0] | sTextWhy[1] | sTextWhy[2] | sTextWhy[3] | sTextWhy[4] | sTextWhy[5] | sTextWhy[6] | sTextWhy[7])
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle text box composed again: blends %u, no scenery %u, OBJ window %u, "
                             "sprites in the strip %u, not kept before %u, palette %u, VRAM %u (block %05x), its registers %u",
                             sTextWhy[0], sTextWhy[1], sTextWhy[2], sTextWhy[3], sTextWhy[4], sTextWhy[5], sTextWhy[6],
                             sTextWhyBlock ? (sTextWhyBlock - 1) * VRAM_BLOCK : 0, sTextWhy[7]);
            memset(sTextWhy, 0, sizeof(sTextWhy));
            sTextWhyBlock = 0;
            if (sHeldFrames | sHoldViolations | sSceneTinted)
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle held palettes: %u frames (scenery placed tinted in %u, strips in %u; "
                             "towards another colour in %u), %u tiles against them; layers' banks %05lx %05lx %05lx %05lx other %05lx",
                             sHeldFrames, sSceneTinted, sStripsTinted, sAnyHeldFrames, sHoldViolations, (unsigned long)sLayerBanks[0],
                             (unsigned long)sLayerBanks[1], (unsigned long)sLayerBanks[2],
                             (unsigned long)sLayerBanks[3], (unsigned long)sLayerBanks[4]);
            sHeldFrames = sHoldViolations = sSceneTinted = sStripsTinted = sAnyHeldFrames = 0;
            if (sTerrainBuilt | sTerrainUsed)
                CtrLog_Write(CTR_LOG_VIDEO, "battle terrain's own picture: made %u times, taken from %u times",
                             sTerrainBuilt, sTerrainUsed);
            sTerrainBuilt = sTerrainUsed = 0;
            if (sSceneBankSkips)
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle scenery: kept through a change of palettes it has no tile in, %u frames", sSceneBankSkips);
            sSceneBankSkips = 0;
            if (sSceneBlankScroll)
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle scenery: an empty layer's scroll left out of the key in %u frames", sSceneBlankScroll);
            sSceneBlankScroll = 0;
            memset(sSceneRegMiss, 0, sizeof(sSceneRegMiss));
            memset(sSceneMissWhy, 0, sizeof(sSceneMissWhy));
            memset(sSceneDropWhy, 0, sizeof(sSceneDropWhy));
            sSceneOtherKey = 0;
            if (sStereoWhy[0])
                CtrLog_Write(CTR_LOG_VIDEO, "3D battle blend kinds: st-obj %u bld-obj %u objwin-nogroup %u "
                             "objwin-cut %u bg-blend %u", sBlendWhy[0], sBlendWhy[1], sBlendWhy[2], sBlendWhy[3],
                             sBlendWhy[4]);
            memset(sBlendWhy, 0, sizeof(sBlendWhy));
            memset(sStereoWhy, 0, sizeof(sStereoWhy));
            sSceneReused = 0;
            sSceneEmptyReused = 0;
            sFlushTicks = 0;
            sFlushes = 0;
            sEarlyWaitSum = 0;
            sEarlyFrames = 0;
            sStereoSplit[0] = sStereoSplit[1] = 0;
        }
        {
            /* The command buffer (C3D_Init): its fullest frame, for the
             * memory budget. */
            float used = C3D_GetCmdBufUsage();

            if (used > sCmdBufPeak) sCmdBufPeak = used;
        }
        C3D_FrameEnd(running ? GX_CMDLIST_FLUSH : 0);
        sInFrame = false;
        sGpuEarly = false;
    }
    PORT_PROF_END(frameEnd, PORT_PROF_FRAMEEND);
    sStats.flat = sFrameFlat;
    ++sStats.frames;
    ++sFpsFrames;
    sStats.cpuMs = (svcGetSystemTick() - start) * 1000.0 / SYSCLOCK_ARM11;
    sStats.gpuStartMs = gpuStartMs >= 0.0f ? gpuStartMs : sStats.cpuMs;
#if CTR_VOXEL_ENABLED
    sStats.voxelFrame = voxel || battleUpdated;
#else
    sStats.voxelFrame = false;
#endif
#if CTR_VOXEL_ENABLED
    /* The GPU draws the frame now: the voxel world builds what comes next in
     * the time the CPU would otherwise wait for the VBlank. */
    if (overworld || battleUpdated)
        CtrVoxel_AfterSubmit(start);
    else
        CtrVoxel_Idle();
#endif
    uint64_t now = CtrPlatform_Milliseconds();
    if (now - sFpsStart >= 1000)
    {
        uint64_t gameFrames = CtrPlatform_FrameCount();

        sStats.fps = sFpsFrames * 1000.0f / (now - sFpsStart);
        sGameFps = (gameFrames - sGameFpsMark) * 1000.0f / (now - sFpsStart);
        sGameFpsMark = gameFrames;
        sFpsStart = now;
        sFpsFrames = 0;
    }
    if (sStats.frames % 600 == 0)
    {
        CtrLog_Write(CTR_LOG_VIDEO, "frames=%lu fps=%.1f cpu=%.2fms bg=%.2fms obj=%.2fms gpu=%.2fms "
                     "3d=%lupx%s x%lu quads=%lu cells=%lu sprites=%lu errors=%lu cache=%u linear=%lu vram=%lu cmdbuf=%.0f%%",
                     (unsigned long)sStats.frames, sStats.fps, sStats.cpuMs,
                     sBgTicks * 1000.0 / SYSCLOCK_ARM11, sObjTicks * 1000.0 / SYSCLOCK_ARM11,
                     sStats.gpuMs, (unsigned long)sStats.stereo,
                     sStats.stereo ? (sPlanes ? "/planes" : "/eyes") : "", (unsigned long)sPlanes,
                     (unsigned long)sStats.tiles, (unsigned long)sStats.cells,
                     (unsigned long)sStats.sprites, (unsigned long)sStats.errors, sUsed,
                     (unsigned long)linearSpaceFree(), (unsigned long)vramSpaceFree(), sCmdBufPeak * 100.0f);
        sCmdBufPeak = 0.0f;
#if CTR_VOXEL_ENABLED
        if (voxel || sBattleWorld)
        {
            const CtrVoxelStats *stats = CtrVoxel_GetStats();
            CtrLog_Write(CTR_LOG_VIDEO,
                         "VOXEL chunks=%u/%u missing=%u pending=%u builds=%u atlas=%u verts=%u "
                         "mesh=%.2fms peak=%.2fms update=%.2fms peak=%.2fms dropped=%u "
                         "anim=%u/%u refl=%u drafts=%u/%u",
                         stats->visibleChunks, stats->chunks, stats->chunksMissing,
                         stats->pendingBuilds, stats->meshRebuilds, stats->atlasRebuilds,
                         stats->vertices, stats->meshMs, stats->meshPeakMs,
                         stats->updateMs, stats->updatePeakMs, stats->dropped,
                         stats->animationUploads, stats->animatedMetatiles,
                         stats->reflections, stats->draftsVisible, stats->draftsMade);
        }
#endif
    }
}

const CtrVideoStats *CtrVideo_GetStats(void) { return &sStats; }

void CtrVideo_SetStage(bool stage) { sStageRequested = stage; }
void CtrVideo_SetStageFaded(bool faded) { sStageFadedRequested = faded; }
void CtrVideo_SetStageZoomed(bool zoomed) { sStageZoomedRequested = zoomed; }
bool CtrVideo_StageZoomed(void) { return sStageZoomedRequested; }
void CtrVideo_SetCentred(unsigned screen) { sCentredRequested = screen < CTR_CENTRED_SCREENS ? screen : CTR_CENTRED_NONE; }
void CtrVideo_SetBattle(bool battle) { sBattleRequested = battle; }
void CtrVideo_SetObjectsOnGbaScreen(bool only)
{
    if (only && !sObjectsOnGbaScreen)
    {
        memset(sObjOffLogged, 0, sizeof(sObjOffLogged));
        CtrLog_Write(CTR_LOG_VIDEO, "evolution scene: sprites off the GBA screen left out");
    }
    sObjectsOnGbaScreen = only;
}
void CtrVideo_SetTransition(bool transition) { sTransitionRequested = transition; }

void CtrVideo_SetLineRegisters(const uint16_t *regs, unsigned lines)
{
    /* The bridge's table, filled for this frame just before it is presented. */
    sLineRegs = regs && lines >= CTR_GBA_LINES ? (const uint16_t (*)[CTR_LINE_REGS])regs : NULL;
}

void CtrVideo_SetLineScroll(unsigned reg, bool wide, const void *values, unsigned lines)
{
    const uint16_t *source = values;
    unsigned regs = wide ? 2 : 1;

    sLineMask = 0;
    sLineCount = 0;
    if (!values || reg + regs * 2 > 16) return;
    if (lines > LINE_MAX) lines = LINE_MAX;
    /*
     * The first line gets the register the VBlank handler wrote from entry 0.
     * The DMA then fires at the end of every line, so line y shows entry y-1.
     */
    for (unsigned r = 0; r < regs; ++r)
        for (unsigned y = 0; y < lines; ++y)
            sLineScroll[reg / 2 + r][y] = source[(y ? y - 1 : 0) * regs + r];
    sLineMask = ((1u << regs) - 1) << (reg / 2);
    sLineCount = lines;
}

void CtrVideo_Shutdown(void)
{
    BottomRelease();
#if CTR_VOXEL_ENABLED
    CtrVoxel_Shutdown();
    StereoSurfaceRelease();
#endif
    LayersRelease();
    SceneRelease();
    /* Target deletion waits for queued GPU work before buffers are freed. */
    if (sLogical) C3D_RenderTargetDelete(sLogical);
    if (sTop) C3D_RenderTargetDelete(sTop);
    if (sTopRight) C3D_RenderTargetDelete(sTopRight);
    BandsRelease();
    sBandsFailed = false;
    if (sC2d) C2D_Fini();
    if (sMosaicTarget) C3D_RenderTargetDelete(sMosaicTarget);
    sMosaicTarget = NULL;
    if (sMosaicTex.data) C3D_TexDelete(&sMosaicTex);
    memset(&sMosaicTex, 0, sizeof(sMosaicTex));
    if (sBloom) C3D_RenderTargetDelete(sBloom);
    sBloom = NULL;
    if (sBloomTex.data) C3D_TexDelete(&sBloomTex);
    memset(&sBloomTex, 0, sizeof(sBloomTex));
    if (sSurface.data) C3D_TexDelete(&sSurface);
#if CTR_VOXEL_ENABLED
    if (sBattleShadowTex.data) C3D_TexDelete(&sBattleShadowTex);
    memset(&sBattleShadowTex, 0, sizeof(sBattleShadowTex));
#endif
    LeavesRelease();
    if (sAtlas.data) C3D_TexDelete(&sAtlas);
    if (sC3d) C3D_Fini();
    sLogical = sTop = sTopRight = NULL;
    sC2d = sC3d = false;
    memset(&sSurface, 0, sizeof(sSurface));
    memset(&sAtlas, 0, sizeof(sAtlas));
}

bool CtrVideo_InBattle(void) { return sInBattle; }
