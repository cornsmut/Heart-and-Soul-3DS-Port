#ifndef GUARD_START_MENU_H
#define GUARD_START_MENU_H

extern bool8 (*gMenuCallback)(void);

void ShowReturnToFieldStartMenu(void);
void Task_ShowStartMenu(u8 taskId);
void ShowStartMenu(void);
void ShowBattlePyramidStartMenu(void);
void SaveGame(void);
void CB2_SetUpSaveAfterLinkBattle(void);
void SaveForBattleTowerLink(void);
void HideStartMenu(void);
void AppendToList(u8 *list, u8 *pos, u8 newEntry);
#ifdef PLATFORM_3DS
bool8 CtrStartMenu_AcceptStart(void);
// The game's own start menu where it is kept (the Battle Pyramid), drawn on
// the 3DS bottom screen (3ds_bottom_ui.c).
#define CTR_START_MENU_NAME 20
u8 CtrStartMenu_GameMenu(u8 (*names)[CTR_START_MENU_NAME], u8 max, u8 *cursor, u8 *floor, u8 floorSize);
void CtrStartMenu_TapEntry(u8 entry);
#endif

#endif // GUARD_START_MENU_H
