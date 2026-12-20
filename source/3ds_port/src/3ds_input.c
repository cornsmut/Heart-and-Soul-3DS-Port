#include <3ds.h>
#include <string.h>
#include "3ds_platform.h"
#include "3ds_log.h"

static CtrInput sInput;
static uint32_t sRaw;
static int sNew3ds = -1;

/* 3ds_bottom_ui.c (the full game only): ZR on the battle's action menu. */
__attribute__((weak)) void CtrBattleMenu_ThrowKey(void);

void CtrInput_Clear(void)
{
    memset(&sInput, 0, sizeof(sInput));
}

void CtrInput_Scan(void)
{
    static const uint32_t keys[] =
    {
        KEY_A, KEY_B, KEY_SELECT, KEY_START, KEY_DRIGHT,
        KEY_DLEFT, KEY_DUP, KEY_DDOWN, KEY_R, KEY_L, KEY_X, KEY_Y
    };
    CtrInputSample sample = {0};
    hidScanInput();
    uint32_t raw = hidKeysHeld();
    /* ZL and ZR are a New 3DS's: on an older system those bits mean nothing,
     * and a set one would take the D-pad and the circle pad from the game. */
    if (sNew3ds < 0)
    {
        bool isNew = false;

        sNew3ds = R_SUCCEEDED(APT_CheckNew3DS(&isNew)) && isNew;
    }
    sRaw = raw;
    if (!sNew3ds)
        raw &= ~(uint32_t)(KEY_ZL | KEY_ZR);
    /*
     * New 3DS: ZL is the fast-forward speed (OPTIONS has it too) - the
     * battle's own in the battle scene, the overworld's elsewhere. A press
     * goes on to the next speed, round from the fastest to 1x; held, the
     * D-pad steps it back (left, down) or on (right, up), and the game sees
     * none of those presses. ZR throws the ball the battle menu's ball button
     * shows; outside a battle it steps the speed up, as it always has.
     */
    uint32_t down = hidKeysDown(), up = hidKeysUp();
    if (!sNew3ds)
    {
        down &= ~(uint32_t)(KEY_ZL | KEY_ZR);
        up &= ~(uint32_t)(KEY_ZL | KEY_ZR);
    }
    /*
     * hns905 (Cornsmut): the C-stick (a New 3DS's, or a Circle Pad Pro's) is
     * a second D-pad: each of its four directions presses the D-pad's.
     */
    {
        static const uint32_t stick[4] = { KEY_CSTICK_RIGHT, KEY_CSTICK_LEFT, KEY_CSTICK_UP, KEY_CSTICK_DOWN };
        static const uint32_t pad[4] = { KEY_DRIGHT, KEY_DLEFT, KEY_DUP, KEY_DDOWN };

        for (unsigned k = 0; k < 4; ++k)
        {
            if (raw & stick[k]) raw |= pad[k];
            if (down & stick[k]) down |= pad[k];
            if (up & stick[k]) up |= pad[k];
        }
    }
    /*
     * A shoulder button that reads as held and never lets go - held when the
     * game started, or for twenty seconds on end - is a worn one (an Old 3DS
     * XL's L, hardware, 2026-11-17), not a finger: with it down the bottom
     * screen's menus would not open (a held button cancels them) and the
     * D-pad was kept from the game. It is left out until it reads as let go.
     */
    {
        static const uint32_t shoulders[2] = { KEY_L, KEY_R };
        static uint16_t heldFrames[2];
        static bool stuck[2], first = true;

        for (unsigned k = 0; k < 2; ++k)
        {
            if (!(raw & shoulders[k]))
            {
                heldFrames[k] = 0;
                stuck[k] = false;
                continue;
            }
            if (!stuck[k] && (first || ++heldFrames[k] > 20 * 60))
            {
                stuck[k] = true;
                CtrLog_Write(CTR_LOG_INPUT, "%s reads as held and does not let go: ignored until it does",
                             k ? "R" : "L");
            }
            if (stuck[k])
            {
                raw &= ~shoulders[k];
                down &= ~shoulders[k];
                up &= ~shoulders[k];
            }
        }
        first = false;
    }
    /*
     * The speed keys are the battle's alone: ZL steps its speed (with the
     * D-pad, or a tap goes round), ZR throws a ball. The overworld's SPEED is
     * set in ENHANCEMENTS only: ZR and ZL there stepped it unseen, and a game
     * ran at 4x with its player not knowing (hardware, 2026-11-19).
     */
    static bool sZlStepped;
    bool battleKeys = !CtrScenario_Active() && CtrPlatform_BattleSpeedKeys();
    bool zl = (raw & KEY_ZL) != 0 && battleKeys;
    if (battleKeys)
    {
        if (down & KEY_ZL)
            sZlStepped = false;
        if (zl && (down & (KEY_DLEFT | KEY_DDOWN | KEY_DRIGHT | KEY_DUP)))
        {
            int direction = (down & (KEY_DRIGHT | KEY_DUP)) ? 1 : -1;

            sZlStepped = true;
            CtrPlatform_StepBattleSpeed(direction, false);
        }
        if ((up & KEY_ZL) && !sZlStepped)
            CtrPlatform_StepBattleSpeed(1, true);
        if ((down & KEY_ZR) && CtrBattleMenu_ThrowKey)
            CtrBattleMenu_ThrowKey();
    }
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i)
        if (raw & keys[i])
            sample.buttons |= 1u << i;
    circlePosition circle;
    hidCircleRead(&circle);
    sample.circleX = circle.dx;
    sample.circleY = circle.dy;
    /* The D-pad (bits 4-7) and the circle pad are ZL's while it is held (in a battle). */
    if (zl)
    {
        sample.buttons &= ~0xF0u;
        sample.circleX = sample.circleY = 0;
    }
    sample.touchActive = (raw & KEY_TOUCH) != 0;
    if (sample.touchActive)
    {
        touchPosition touch;
        hidTouchRead(&touch);
        sample.touchX = touch.px;
        sample.touchY = touch.py;
    }
    CtrScenario_Input(&sample);
    CtrCycle_Input(&sample);
    CtrInput_Update(&sInput, &sample);
}

/* The system's own key bits as last read, for the log. */
uint32_t CtrInput_Raw(void)
{
    return sRaw;
}

const CtrInput *CtrInput_Get(void)
{
    return &sInput;
}
