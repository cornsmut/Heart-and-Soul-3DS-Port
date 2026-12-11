#ifndef GUARD_CONSTANTS_LOCAL_LINK_H
#define GUARD_CONSTANTS_LOCAL_LINK_H

// Local wireless play on the 3DS (3ds_port/src/3ds_local.c): the sessions
// players meet in, and how joining one went. Shared by the radio, the
// emulated Wireless Adapter and the scripts, so plain numbers only.

// What a session is for. Players only meet in a session of the same kind.
#define LOCAL_KIND_ANY  0
#define LOCAL_KIND_LINK 1 // the link counter: trades (and later battles)

// LocalLink_GetSession, and VAR_RESULT of StartLocalLinkSession.
#define LOCAL_SESSION_OFF         0 // no local wireless on this system
#define LOCAL_SESSION_NONE        1 // not in a session
#define LOCAL_SESSION_SEARCHING   2 // looking for one to join, or starting one
#define LOCAL_SESSION_IN          3
#define LOCAL_SESSION_FAILED      4
#define LOCAL_SESSION_OTHER_BUILD 5
#define LOCAL_SESSION_NO_WIFI 6 // asked for Wi-Fi, and the system is on no network // only sessions of other builds are nearby

#endif // GUARD_CONSTANTS_LOCAL_LINK_H
