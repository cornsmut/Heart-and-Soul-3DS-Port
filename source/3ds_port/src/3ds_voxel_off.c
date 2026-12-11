/* VOXEL=0: what the profiler asks of the voxel overworld when it is not
 * built (3ds_prof.c). Heart & Soul builds 2D only. */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "voxel/ctr_voxel.h"

const CtrVoxelStats *CtrVoxel_GetStats(void)
{
    static CtrVoxelStats stats;
    memset(&stats, 0, sizeof(stats));
    return &stats;
}

bool CtrVoxel_HoldsVram(void)
{
    return false;
}

void CtrVoxel_ArenaUse(uint32_t *chunkUsed, uint32_t *chunkLargest, uint32_t *pageUsed, uint32_t *pageLargest)
{
    *chunkUsed = *chunkLargest = *pageUsed = *pageLargest = 0;
}
