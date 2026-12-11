#ifndef GUARD_MAP_TOUR_H
#define GUARD_MAP_TOUR_H

// The map tour (src/map_tour.c): every Heart & Soul map visited in turn and
// its picture taken, the same way in the GBA build (built with MAP_TOUR) and
// the 3DS build (sdmc:/3ds/hns3ds/tour.txt), so the two can be compared.
bool8 MapTour_Active(void);
bool8 MapTour_TrainersSee(void);
bool8 MapTour_SceneMenu(void);
// From the boot callback: the tour starts instead of the intro.
bool8 MapTour_Boot(void);
// Once a frame, from the main loop.
void MapTour_Frame(void);
// The tour's fixed clock hour (12, or tour.txt's hour=), and the battle
// environment its battle preview forces (tour.txt's battle=), or -1.
u8 MapTour_Hour(void);
// After ReadKeys: the battle preview presses A now and then by itself, so the
// battle goes on to the move it was given (and the turns after it).
void MapTour_Keys(void);
s32 MapTour_BattleEnvironment(void);
// The choice the tour takes in a multichoice menu, or 0xFF for the first.
u8 MapTour_MultichoiceDefault(u8 multichoiceId);

#endif // GUARD_MAP_TOUR_H
