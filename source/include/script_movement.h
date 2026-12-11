#ifndef GUARD_SCRIPT_MOVEMENT_H
#define GUARD_SCRIPT_MOVEMENT_H

bool8 ScriptMovement_StartObjectMovementScript(u8 localId, u8 mapNum, u8 mapGroup, const u8 *movementScript);
bool8 ScriptMovement_IsObjectMovementFinished(u8 localId, u8 mapNum, u8 mapGroup);
bool32 ScriptMovement_IsAllObjectMovementFinished(void);
void ScriptMovement_UnfreezeObjectEvents(void);

#ifdef PLATFORM_3DS
void CtrRunOff_NoteAction(u8 objEventId, u8 actionId);
void CtrRunOff_MovementEnded(u8 objEventId);
bool8 CtrRunOff_TryRemove(u8 localId, u8 mapNum, u8 mapGroup);
void CtrRunOff_EndLook(u16 graphicsId);
void CtrRunOff_EndLocal(u8 localId);
void CtrWalkIn_ObjectAdded(u8 objEventId);
void CtrSameCharacter_Update(void);
#endif

#endif // GUARD_SCRIPT_MOVEMENT_H
