// Local wireless play: the session the emulated Wireless Adapter's radio is
// in (3ds_local.c), for Heart & Soul's link counter.
//
// A Wireless Adapter sees every adapter in range; the 3DS's local wireless
// has networks instead, so two players must be in one - a session - before
// the game's own search can find the other. The link counter's script starts
// it (special StartLocalLinkSession, then waitstate) before it lets the game
// look for a partner, and waits for it to be found or made: the adapter must
// not change sessions under a link the game has begun.
//
// The session is left again once the game has not used the adapter for a
// while: the trade is over and the link closed, or the player backed out.

#include "global.h"
#include "event_data.h"
#include "librfu.h"
#include "link.h"
#include "main.h"
#include "overworld.h"
#include "script.h"
#include "task.h"
#include "local_link.h"
#include "3ds_local.h"
#include "3ds_log.h"

#define IDLE_LEAVE_FRAMES (20 * 60)    // the adapter unused this long: leave
#define START_TIMEOUT_FRAMES (30 * 60) // looking for or starting a session

static bool8 sWanted;     // a script asked for the session, and it is still in use
static bool8 sStarting;   // the script is waiting for it
static u32 sIdleFrames;

// Every command the game gives the adapter (librfu_stwi.c). Stopping it is
// not using it: the game does that to put an adapter it is done with away.
void LocalSession_AdapterUsed(u8 command)
{
    if (command != ID_STOP_MODE_REQ)
        sIdleFrames = 0;
}

#define FREE_LEAVE_FRAMES (3 * 60) // walking about with no link up: leave

static u32 sFreeFrames;

static void EndSession(const char *why)
{
    if (!sWanted && LocalLink_GetSession() != LOCAL_SESSION_IN)
        return;
    CtrLog_Write(CTR_LOG_GAME, "local: leaving the session (%s)", why);
    LocalLink_LeaveSession();
    sWanted = FALSE;
    // And the game is back to having no adapter (link.c
    // IsWirelessAdapterConnected), unless a link is somehow still up.
    SetWirelessCommType0();
}

// special EndLocalLinkSession: the counter is done with the link (the player
// backed out, or came back from the trade room). The HOME Menu is refused
// for as long as the system is in a session (3ds_platform.c).
void EndLocalLinkSession(void)
{
    EndSession("the link counter is done");
}

// Once a frame (PortRfu_Frame).
void LocalSession_Update(void)
{
    if (!sWanted || sStarting)
        return;
    // Still at the counter (choosing who leads the group, say): the game
    // has not got to the adapter yet.
    if (ScriptContext_IsEnabled() || ArePlayerFieldControlsLocked())
        sIdleFrames = sFreeFrames = 0;
    else if (PlatformLocalLinkActive())
        sFreeFrames = 0;
    // Free to walk with nobody linked: whatever the script did, the link is
    // over. (The game may go on polling the adapter, so its being idle is
    // not enough to go by: a cancelled trade left the system in the session
    // and the HOME Menu refused, hardware, 2026-11-17.)
    // Only out walking: other screens (the link error's, which reads the
    // adapter's state for what A does) are not "free".
    else if (gMain.callback2 != CB2_Overworld)
        sFreeFrames = 0;
    else if (++sFreeFrames > FREE_LEAVE_FRAMES)
    {
        EndSession("no link, and the player is free");
        return;
    }
    if (++sIdleFrames > IDLE_LEAVE_FRAMES)
        EndSession("the adapter is idle");
}

#define tFrames data[0]

static void Task_StartLocalLinkSession(u8 taskId)
{
    u8 state = LocalLink_GetSession();

    if (state == LOCAL_SESSION_SEARCHING && ++gTasks[taskId].tFrames < START_TIMEOUT_FRAMES)
        return;
    if (state == LOCAL_SESSION_SEARCHING)
    {
        // Still nothing: give up, and say it failed.
        LocalLink_LeaveSession();
        state = LOCAL_SESSION_FAILED;
    }
    sStarting = FALSE;
    sIdleFrames = sFreeFrames = 0;
    sWanted = state == LOCAL_SESSION_IN;
    gSpecialVar_Result = state;
    CtrLog_Write(CTR_LOG_GAME, "local: session for the link counter: state %u after %d frames, %u in it", state,
                 gTasks[taskId].tFrames, LocalLink_SessionSize());
    DestroyTask(taskId);
    ScriptContext_Enable();
}

// special StartLocalLinkSession / waitstate: VAR_RESULT is LOCAL_SESSION_*
// (LOCAL_SESSION_IN when the player is in a session with whoever else is at
// a link counter nearby, or alone in a new one for them to join).
void StartLocalLinkSession(void)
{
    u8 state = LocalLink_GetSession();

    // VAR_0x8005: TRUE for the home Wi-Fi network, FALSE for local wireless.
    // A session already up over the other is left for a new one.
    if (state != LOCAL_SESSION_OFF && state != LOCAL_SESSION_SEARCHING)
        LocalLink_StartSessionOver(LOCAL_KIND_LINK, gSpecialVar_0x8005 != FALSE);
    sStarting = TRUE;
    gTasks[CreateTask(Task_StartLocalLinkSession, 80)].tFrames = 0;
}

#undef tFrames

// The adapter's direct block channel asks which player a child's slot is; the
// game's link layer does not use that channel here (blocks go through the
// link itself), so this is never reached with a link up.
u8 PlatformRfuPlayerIndexForSlot(u8 slot)
{
    return slot + 1;
}

// The adapter is there for the game only in a session: outside one nothing
// could answer it, and the game (the main menu, say) is as it was without.
bool8 PlatformLocalLinkInSession(void)
{
    return LocalLink_GetSession() == LOCAL_SESSION_IN;
}
