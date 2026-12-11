// The GBA reference build of this branch (3ds_port/scripts/map_tour): what
// shared code calls into the 3DS port, done as the GBA would. Not part of
// the 3DS build, which has the real ones.
#ifndef PLATFORM_3DS
#include "global.h"

const void *Port_ResolveAssetPointerSized(const void *ptr, u32 size)
{
    (void)size;
    return ptr;
}

int CtrExtras_Get(const char *key)
{
    (void)key;
    return 0;
}

// ctr_battle_layout.h's macro, unseen by battle_controllers.c here.
int BATTLE_SIDE_SHIFT(int side)
{
    (void)side;
    return 0;
}

// No sound: the pictures are what is compared.
void SoundMain(void)
{
}

void SoundMainRAM(void)
{
}

void CtrFadeInPaletteNow(void)
{
}

void StartLocalLinkSession(void)
{
}

void EndLocalLinkSession(void)
{
}
#endif
