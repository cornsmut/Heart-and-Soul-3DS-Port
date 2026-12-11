#ifndef GUARD_LOCAL_LINK_H
#define GUARD_LOCAL_LINK_H

// Local wireless play on the 3DS: what the game's link code and the emulated
// Wireless Adapter (3ds_port/src/3ds_rfu_adapter.c) call in each other.

#include "constants/local_link.h"

// The adapter. librfu hands it each command whole (STWI_start_Command) and
// asks it for the adapter's id (AgbRFU_checkID); the vblank runs it once a
// frame for what an adapter says unasked.
void PortRfu_Command(void);
s32 PortRfu_CheckID(void);
void PortRfu_Frame(void);

bool8 PlatformLocalLinkEnabled(void); // the system has local wireless
bool8 PlatformLocalLinkActive(void);  // linked to another player

// Direct channels beside the link layer (unused by Heart & Soul so far).
void PlatformLinkBattleReset(void);
void PlatformLinkBattleSend(const void *data, u16 size, bool8 toSelf);
u16 PlatformLinkBattleRecv(void *out, u16 max);
void PlatformLinkBlockSend(const void *data, u16 size);
u16 PlatformLinkBlockTake(u8 multiplayerId, void *out, u16 max);

// Sessions (3ds_port/src/3ds_local_session.c). The link counter's script
// starts one before the game uses the adapter (StartLocalLinkSession); it is
// left when the adapter has been idle a while.
void LocalSession_Update(void);
void LocalSession_AdapterUsed(u8 command);
u8 PlatformRfuPlayerIndexForSlot(u8 slot);
bool8 PlatformLocalLinkInSession(void);

#endif // GUARD_LOCAL_LINK_H
