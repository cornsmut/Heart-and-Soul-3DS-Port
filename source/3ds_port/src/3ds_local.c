/*
 * Local wireless play: the radio of the emulated Wireless Adapter
 * (3ds_rfu_adapter.c) is the 3DS's local wireless (the UDS service), so the
 * game's wireless features find other systems nearby. See include/3ds_local.h.
 *
 * Builds. Only identical builds link: the game's link code exchanges its
 * structures raw, and two builds can disagree on them. Every build carries a
 * SHA-256 of its executable and data (engine/build_id.bin, written by
 * scripts/gen_build_id.py). A session's beacon shows it and its passphrase
 * holds it, so another build can neither find nor join the session; a player
 * whose counter has only sessions of other builds nearby is told so, rather
 * than left hosting a session nobody nearby can join.
 *
 * Sessions. Wireless Adapters see every adapter in range; UDS has networks,
 * each with a host and up to 15 others. So players meet in a network, a
 * session: at a link counter the game looks for a session of that counter
 * nearby (its beacon's application data says which, and the protocol
 * version) and joins it, or hosts one if there is none. Everyone in a
 * session then sees everyone else, as adapters in range would.
 *
 * Messages. Every system in a session sends straight to every other (UDS
 * forwards between clients itself). UDS frames can be lost, and the adapter
 * expects what it sends to arrive, in order, as the relay of the online
 * version guaranteed; so each pair of systems keeps a stream of messages:
 * numbered, acknowledged, and the lost ones sent again, in short frames
 * (3ds_local_stream.inc, which says why short).
 *
 * The UDS calls are made by a thread of their own: looking for sessions takes
 * a second or two, and the game must not stop meanwhile. The game's side (the
 * adapter, the counters' script) only queues messages, reads events and the
 * table of players, under a lock.
 *
 * The thread sleeps until there is something to do: a frame came in (the
 * bind's event), the game queued a message (sL.wake), or WAIT_MS passed
 * (messages to send again, players coming and going). It used to look every
 * 2 ms, 500 requests a second to the wireless service even with nothing to
 * read; on an Old 3DS that service shares the system core with the GPU's,
 * and a link battle dropped to 30 fps.
 */
#include <3ds.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "3ds_local.h"
#include "3ds_log.h"
#include "3ds_platform.h"
#include "../../include/constants/local_link.h"

/* UDS: our network's id and passphrase, and our data channel. */
#define COMM_ID 0x45E3D501u
#define PASSPHRASE "EM3DS local"  /* then 16 bytes of the build id in hex: 45 bytes in all */
#define BUILD_ID_PATH "engine/build_id.bin"
#define BUILD_ID_SIZE 32
#define DATA_CHANNEL 1
#define SHAREDMEM_SIZE 0x3000
#define MAX_NODES 5 /* a session: the host and four others, as the Union Room */
/* Sessions of other versions of this protocol are not joined. */
#define PROTOCOL_VERSION 2
static const char kMagic[4] = {'E', 'M', '3', 'L'};

/* How long to look for a session before hosting one: a second and a half,
 * plus up to one more at random. Two players who talk to their attendants
 * together can still both end up hosting, each alone: a host with nobody in
 * its session looks again every couple of seconds, and moves to another
 * session of its counter if there is one (see MergeAlone). */
#define SEARCH_MS 1500
#define SEARCH_JITTER_MS 1000
#define MERGE_MS 1500
#define MERGE_JITTER_MS 1500
/* That often for so long after it started hosting: the case is two players
 * starting together. A player who comes later finds the host itself. On
 * hardware a host can't look while hosting, so each look closes and reopens
 * its session; after the first while a host that hosts well looks only every
 * MERGE_LATE_MS (two that both went on hosting, each alone, still meet),
 * and its session is there to be found the rest of the time. */
#define MERGE_WINDOW_MS 20000
#define MERGE_LATE_MS 8000

/* UDS connection status values (udsConnectionStatus.status). */
#define STATUS_IDLE 3
#define STATUS_HOST 6
#define STATUS_CLIENT 9
#define STATUS_SPECTATOR 10

#define NODE_SLOTS 17     /* UDS node ids are 1-16 */
#define RETRY_MS 8        /* a frame the radio would not take: its messages again this soon */
#define EVENT_QUEUE 512
#define THREAD_STACK 0x4000
/*
 * The message streams (3ds_local_stream.inc). A frame carries no more than
 * FRAME_BODY bytes of messages, and no more than FRAMES_A_PASS frames go to
 * a system each time the thread comes round: long frames were what the
 * radio between an Old 3DS XL and a New 3DS XL lost. A message not
 * acknowledged goes again after as long as answers have been taking, within
 * RESEND_LEAST_MS and RESEND_MOST_MS. An ack alone waits ACK_DELAY_MS for a
 * message to ride on.
 */
#define FRAME_BODY 128
#define FRAMES_A_PASS 2
#define RESEND_LEAST_MS 16
#define RESEND_MOST_MS 100
#define RESEND_SLACK_MS 2
#define ACK_DELAY_MS 12
/* Over the home network: the road is slower and its datagrams need not be
 * so short; a frame goes every WIFI_STEADY_MS even with nothing to say (it
 * carries the newest ack, and a radio that sends steadily is not put to
 * sleep between the access point's beacons). */
#define WIFI_FRAME_BODY 240
#define WIFI_RESEND_MOST_MS 200
#define WIFI_ACK_DELAY_MS 4
#define WIFI_STEADY_MS 8
#define WAIT_MS 8         /* the thread looks this often while a message waits for its ack */
#define IDLE_MS 100       /* and this often otherwise (and reads, should no event come) */
#define STATS_MS 10000    /* its counts go to the log this often */
/* A system that left a message of ours unacknowledged this long after it
 * was first sent, and sent nothing meanwhile, is gone: one switched off or
 * out of range may stay in the network's list for a long time (in Azahar, a
 * closed one for good), and the link would wait for it. */
#define SILENT_MS 6000

enum
{
    MSG_DATA = 1,   /* the adapter's data, for LOCAL_EV_RECV */
    MSG_ADVERT = 2, /* u8 hosting, u8 nextSlot, u8 hasAdvert, advert */
    MSG_PROBE_REPORT = 3,  /* client -> host: u8 probes of the host's it heard */
    MSG_PROBE_VERDICT = 4, /* host -> client: u8 1: you host instead */
};

/*
 * Who hosts, by how well each is heard. When a second system comes into a
 * session, the two send each other PROBE_COUNT small frames, unacknowledged
 * and never sent again, and count what arrives. The client tells the host
 * its count; if the host was heard clearly worse than the client was, they
 * change places: the host closes its network and joins the one the client
 * then makes. Once per visit to the counter (noSwap), and before the game on
 * the joining system is told its session is ready (settling), so nothing of
 * the game's is linked yet.
 */
#define PROBE_MAGIC 0xE4
#define PROBE_COUNT 40
#define PROBE_EVERY_MS 15
#define PROBE_RUN_MS (PROBE_COUNT * PROBE_EVERY_MS + 400)
#define PROBE_MARGIN 30 /* heard this many percent less: clearly worse (40 probes: chance alone is some 10) */
#define PROBE_SETTLING 0x80 /* in a client's report: its game has not been told of the session yet */
enum { PROBE_NONE, PROBE_RUN, PROBE_CLIENT_WAIT, PROBE_HOST_DECIDE, PROBE_HOST_SWAP, PROBE_DONE };
static struct
{
    uint8_t phase;
    uint16_t peer;
    uint32_t startMs, lastMs, markMs;
    uint8_t sent;
    bool armed; /* the other system's frames have begun to come: the probes start */
    /* The other's probes: each carries its number, so what was lost between
     * the first and the last heard is known however fast it sent them. */
    uint8_t heard, firstSeq, lastSeq;
    volatile bool reportGot, verdictGot;
    volatile uint8_t report, verdict;
    bool noSwap;            /* places were changed, or not to be: this visit's session stays */
    volatile bool settling; /* joined, and the game not told yet */
} sP;

#define STREAM_VERSION PROTOCOL_VERSION
#include "3ds_local_stream.inc"

/* What a session's beacon tells systems looking for one. */
struct AppData
{
    char magic[4];
    uint8_t version;
    uint8_t kind;
    uint8_t reserved[2];
    uint32_t token; /* the host's, at random: which of two lone hosts moves */
    uint8_t build[BUILD_ID_SIZE]; /* the host's build (engine/build_id.bin) */
};

/* Ours, and the passphrase made with it. */
static uint8_t sBuildId[BUILD_ID_SIZE];
static char sPassphrase[sizeof(PASSPHRASE) + 2 * 16 + 2];

enum
{
    SESSION_NO,    /* not one of ours, or another counter's */
    SESSION_YES,   /* this counter's, this build, room for us */
    SESSION_OTHER, /* this counter's, another build (or protocol) */
};

struct Node
{
    bool present;
    struct LocalPeer info;
    struct Stream s;  /* its messages and ours */
    bool overflowed;
    uint32_t heardMs; /* its last frame, or when it joined */
    bool heard;       /* a frame of its own has come */
};

static struct
{
    LightLock lock;
    Thread thread;
    bool ready;  /* LocalLink_Init done */
    volatile bool quit;
    bool udsReady;

    /* Asked for by the game, done by the thread. */
    bool startAsked, leaveAsked;
    bool askedWifi; /* the session asked for: over the home network */
    bool wifi;      /* the thread's: the session it is in is */
    volatile bool woke; /* the system woke from sleep: the service starts again */
    uint8_t askedKind;

    uint8_t state; /* LOCAL_SESSION_* */
    uint8_t kind;
    bool inNetwork; /* the thread's: hosting or joined a UDS network */
    bool hosting;
    uint32_t token;       /* ours, in our session's beacon */
    uint32_t nextMergeMs; /* a lone host looks for other sessions then */
    uint32_t mergeUntilMs; /* and not after this */
    uint16_t myId;
    uint32_t generation;
    udsBindContext bind;

    struct Node nodes[NODE_SLOTS];
    uint16_t nodeMask; /* nodes in the session, us included */

    /* Our adapter's broadcast. */
    uint8_t advertHosting, advertNextSlot, hasAdvert;
    uint8_t advert[LOCAL_ADVERT_SIZE];

    struct LocalEvent events[EVENT_QUEUE];
    uint16_t eventHead, eventCount;

    Handle wake; /* the game queued something */
    /* The thread's pulse, for the game to see it stop (LocalLink_PollEvent):
     * when it last came round, and what it was about to do. */
    volatile uint32_t beatMs;
    volatile uint8_t step;
    bool stuckTold;
    /* What the thread did since the last log line. */
    struct { uint32_t wakes, pulls, framesIn, framesOut, resent, sendFails, bytesOut, longest, waitMs, sinceMs; } stats;
} sL;

static uint8_t sFrame[UDS_DATAFRAME_MAXSIZE];

/* sL.step: what the thread is at. */
enum
{
    STEP_ASKS = 1, /* what the game asked for */
    STEP_START,    /* starting a session: looking, joining, hosting */
    STEP_LEAVE,
    STEP_NODES,    /* who is in the network */
    STEP_SILENT,
    STEP_MERGE,    /* a lone host looking for another session */
    STEP_PROBE,
    STEP_READ,
    STEP_FLUSH,
    STEP_WAIT,
    STEP_SEND,     /* inside the system's send */
};

uint32_t LocalLink_Milliseconds(void)
{
    uint32_t ms = (uint32_t)(svcGetSystemTick() / CPU_TICKS_PER_MSEC);
    return ms ? ms : 1;
}

/* ---- Events for the game (lock held) ------------------------------------ */

static void PushEvent(uint8_t type, uint16_t id, const uint8_t *data, uint32_t len)
{
    struct LocalEvent *ev;

    if (sL.eventCount == EVENT_QUEUE)
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: event queue full, dropping");
        return;
    }
    ev = &sL.events[(sL.eventHead + sL.eventCount++) % EVENT_QUEUE];
    ev->type = type;
    ev->id = id;
    if (len > sizeof(ev->data))
        len = sizeof(ev->data);
    ev->len = (uint16_t)len;
    if (len)
        memcpy(ev->data, data, len);
}

/*
 * The Wi-Fi channel a session is hosted on. Left to the system, an Old 3DS
 * XL made its networks on channel 6 and every link in them lost half its
 * frames or more, while a New 3DS XL's, on channel 11, lost none - with the
 * same Old 3DS XL as the other player (hardware, 2026-11-17): a channel the
 * house's own Wi-Fi is busy on. So the channel is ours to choose: 11 first,
 * and the next one after a session whose link fell behind.
 */
static const uint8_t kHostChannels[] = { 11, 1, 6 };
static void ProbeBegin(uint16_t peer, bool client);

/*
 * Which of two systems hosts. What an Old 3DS XL sent reached a New 3DS XL
 * poorly whatever carried it - a third of its frames lost through the home
 * router, over half in a network it hosted itself, where the New one then
 * lost the network altogether (status 3) - while what the New one sent
 * always arrived (hardware, 2026-11-17/18). A client can lose frames and
 * have them sent again; a host that is not heard is no network. So a system
 * that is not a New 3DS says so in its beacon (AppData.reserved[0]) and
 * gives way: a New 3DS that finds one hosting alone hosts a session of its
 * own instead of joining, and the lone weak host keeps looking and moves to
 * it. Between two of a kind nothing changes.
 */
static bool sWeakHost;
static volatile unsigned sHostChannelTurn;

/* ---- Message streams (lock held) ---------------------------------------- */

static void QueueMessage(uint16_t id, uint8_t type, const void *data, uint32_t len)
{
    struct Node *n;

    if (id == 0 || id >= NODE_SLOTS || !sL.nodes[id].present || id == sL.myId)
        return;
    n = &sL.nodes[id];
    if (StreamQueue(&n->s, type, data, len))
        return;
    /* The other system stopped answering; UDS will drop it soon. */
    /* Nor can the link go on with a message of it missing: the two
     * games fell out of step, one into the trade and one waiting for it
     * on a black screen for minutes (hardware, 2026-11-17). The session
     * is left, which the game sees as the link lost, and says so. */
    if (!n->overflowed)
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: queue to %u full: leaving the session", id);
        sHostChannelTurn++;
        sL.leaveAsked = true;
        if (sL.wake)
            svcSignalEvent(sL.wake);
    }
    n->overflowed = true;
}

static void QueueAdvert(uint16_t id)
{
    uint8_t msg[3 + LOCAL_ADVERT_SIZE];

    msg[0] = sL.advertHosting;
    msg[1] = sL.advertNextSlot;
    msg[2] = sL.hasAdvert;
    memcpy(msg + 3, sL.advert, LOCAL_ADVERT_SIZE);
    QueueMessage(id, MSG_ADVERT, msg, sizeof(msg));
}

static void NodeJoined(uint16_t id)
{
    struct Node *n = &sL.nodes[id];

    memset(n, 0, sizeof(*n));
    n->present = true;
    n->heardMs = LocalLink_Milliseconds();
    n->info.valid = 1;
    n->info.id = id;
    if (id != sL.myId)
    {
        CtrLog_Write(CTR_LOG_GAME, "local: player %u joined", id);
        QueueAdvert(id);
    }
}

static void NodeLeft(uint16_t id)
{
    if (!sL.nodes[id].present)
        return;
    if (id != sL.myId)
    {
        CtrLog_Write(CTR_LOG_GAME, "local: player %u left", id);
        PushEvent(LOCAL_EV_LEFT, id, NULL, 0);
    }
    memset(&sL.nodes[id], 0, sizeof(sL.nodes[id]));
}

static void HandleMessage(uint16_t from, uint8_t type, const uint8_t *data, uint16_t len)
{
    struct Node *n = &sL.nodes[from];

    if (type == MSG_DATA)
    {
        PushEvent(LOCAL_EV_RECV, from, data, len);
    }
    else if (type == MSG_ADVERT && len >= 3 + LOCAL_ADVERT_SIZE)
    {
        n->info.hosting = data[0];
        n->info.nextSlot = data[1];
        n->info.hasAdvert = data[2];
        memcpy(n->info.advert, data + 3, LOCAL_ADVERT_SIZE);
        if (n->info.hosting)
            n->info.lastHostingMs = LocalLink_Milliseconds();
    }
    else if (type == MSG_PROBE_REPORT && len >= 1)
    {
        sP.report = data[0];
        sP.reportGot = true;
    }
    else if (type == MSG_PROBE_VERDICT && len >= 1)
    {
        sP.verdict = data[0];
        sP.verdictGot = true;
    }
}

/* A message of `ctx`'s, next in order, for the game or for us. */
static bool DeliverMessage(void *ctx, uint8_t type, const uint8_t *data, uint16_t len)
{
    uint16_t from = (uint16_t)(uintptr_t)ctx;

    /* No room for it in the game's events: it waits where it is,
     * unacknowledged (dropped and acknowledged, it was lost for good), and
     * is offered again when the thread next comes round. */
    if (type == MSG_DATA && sL.eventCount == EVENT_QUEUE)
    {
        static unsigned told;
        if (told++ < 8)
            CtrLog_Write(CTR_LOG_ERROR, "local: event queue full, message from %u waits", from);
        return false;
    }
    HandleMessage(from, type, data, len);
    return true;
}

static void HandleFrame(uint16_t from, const uint8_t *frame, size_t size)
{
    struct Node *n;
    uint32_t now = LocalLink_Milliseconds();

    if (from == 0 || from >= NODE_SLOTS || !StreamIsFrame(frame, (uint32_t)size))
        return;
    n = &sL.nodes[from];
    if (!n->present)
        NodeJoined(from); /* its frame came before the status said so */
    n->heardMs = now;
    n->heard = true;
    StreamReceive(&n->s, frame, (uint32_t)size, now, DeliverMessage, (void *)(uintptr_t)from);
    if (n->s.outCount < OUT_QUEUE)
        n->overflowed = false;
}

/* ---- The thread's side of UDS ------------------------------------------- */

static bool WifiSendFrame(uint16_t to, uint32_t size);

static bool SendFrame(uint16_t to, uint32_t bodyLen, uint32_t now)
{
    uint32_t size = StreamHeader(&sL.nodes[to].s, sFrame, bodyLen, now);
    Result ret;

    sL.stats.bytesOut += size;
    if (size > sL.stats.longest)
        sL.stats.longest = size;
    /* The lock is not held over the call to the service: the game takes it
     * several times a frame. The frame is ours (only this thread uses sFrame),
     * and meanwhile the game can only add messages behind the ones in it. */
    if (sL.wifi)
        return WifiSendFrame(to, size);
    LightLock_Unlock(&sL.lock);
    sL.step = STEP_SEND;
    ret = udsSendTo(to, DATA_CHANNEL, UDS_SENDFLAG_Default, sFrame, size);
    sL.step = STEP_FLUSH;
    LightLock_Lock(&sL.lock);
    sL.stats.framesOut++;
    /* UDS_CHECK_SENDTO_FATALERROR, which -Wsign-compare rejects: that one
     * error only means the frame wasn't sent. */
    if (R_FAILED(ret) && (u32)ret != 0xC86113F0u)
        CtrLog_Write(CTR_LOG_ERROR, "local: send to %u failed (%08lx)", to, ret);
    if (R_FAILED(ret))
        sL.stats.sendFails++;
    return R_SUCCEEDED(ret);
}

/* What's due to one system (StreamBuild), in short frames. An ack alone if
 * nothing else goes for a while: in a link both sides send every frame, and
 * the ack rides on that. */
static void FlushNode(uint16_t id, uint32_t now)
{
    struct Node *n = &sL.nodes[id];
    uint32_t resendMs = StreamResendMs(&n->s, RESEND_LEAST_MS, sL.wifi ? WIFI_RESEND_MOST_MS : RESEND_MOST_MS,
                                       RESEND_SLACK_MS);
    uint32_t ackDelayMs = sL.wifi ? WIFI_ACK_DELAY_MS : ACK_DELAY_MS;

    /* What waited for room in the game's events. */
    StreamDeliverReady(&n->s, DeliverMessage, (void *)(uintptr_t)id);
    for (int frames = 0; frames < FRAMES_A_PASS; frames++)
    {
        unsigned long resent = 0;
        uint32_t body = StreamBuild(&n->s, sFrame, now, resendMs, sL.wifi ? WIFI_FRAME_BODY : FRAME_BODY, &resent);

        if (body == 0 && !(n->s.ackDue && now - n->s.ackDueMs >= ackDelayMs)
         && !(sL.wifi && frames == 0 && now - n->s.lastOutMs >= WIFI_STEADY_MS))
            break;
        if (!SendFrame(id, body, now))
        {
            /* Not sent: its messages go again in a moment rather than after
             * the wait for an ack that cannot come. */
            StreamUnsent(&n->s, now, resendMs, RETRY_MS);
            break;
        }
        sL.stats.resent += resent;
        sL.stats.waitMs = resendMs;
        StreamSent(&n->s, now);
        if (body == 0)
            break;
    }
}

static void ReadFrames(void)
{
    /* Cleared before reading: a frame that comes in meanwhile signals it
     * again, so the thread wakes for it. */
    if (sL.bind.event)
        svcClearEvent(sL.bind.event);
    for (int i = 0; i < 64; i++)
    {
        size_t got = 0;
        u16 from = 0;
        Result ret = udsPullPacket(&sL.bind, sFrame, sizeof(sFrame), &got, &from);

        sL.stats.pulls++;

        if (R_FAILED(ret))
        {
            static unsigned told;
            if (told++ < 8)
                CtrLog_Write(CTR_LOG_ERROR, "local: receive failed (%08lx)", ret);
            break;
        }
        if (got == 0)
            break;
        if (got >= 4 && sFrame[0] == PROBE_MAGIC)
        {
            if (!sP.heard)
                sP.firstSeq = sFrame[3];
            if (sP.heard < 255)
                sP.heard++;
            sP.lastSeq = sFrame[3];
            continue;
        }
        sL.stats.framesIn++;
        LightLock_Lock(&sL.lock);
        HandleFrame(from, sFrame, got);
        LightLock_Unlock(&sL.lock);
    }
}

static void EndSession(uint8_t state)
{
    LightLock_Lock(&sL.lock);
    for (uint16_t id = 1; id < NODE_SLOTS; id++)
        NodeLeft(id);
    sL.nodeMask = 0;
    sL.myId = 0;
    sL.generation++;
    sL.state = state;
    LightLock_Unlock(&sL.lock);
    sP.settling = false;
    sP.phase = PROBE_NONE;
}

static void WifiLeave(bool quiet);

static void LeaveNetwork(bool quiet)
{
    Result left, unbound;

    if (sL.wifi)
    {
        WifiLeave(quiet);
        return;
    }
    if (!sL.inNetwork)
        return;
    sL.inNetwork = false;
    left = sL.hosting ? udsDestroyNetwork() : udsDisconnectNetwork();
    unbound = udsUnbind(&sL.bind);
    sL.hosting = false;
    if (R_FAILED(left) || R_FAILED(unbound))
        CtrLog_Write(CTR_LOG_ERROR, "local: leaving: %08lx, unbinding: %08lx", left, unbound);
    else if (!quiet)
        CtrLog_Write(CTR_LOG_GAME, "local: left the session");
}

/* Who's in the network now: players joining and leaving. */
static void UpdateNodes(void)
{
    udsConnectionStatus st;
    uint16_t mask, changed;

    if (!udsWaitConnectionStatusEvent(false, false))
        return;
    if (R_FAILED(udsGetConnectionStatus(&st)))
        return;
    /* Not in a network any more: the host went, or we were sent away. */
    if (st.status != 6 && st.status != 9 && st.status != 10)
    {
        CtrLog_Write(CTR_LOG_GAME, "local: the session ended (status %lu)", st.status);
        LeaveNetwork(false);
        EndSession(LOCAL_SESSION_NONE);
        return;
    }
    LightLock_Lock(&sL.lock);
    sL.myId = st.cur_NetworkNodeID;
    mask = st.node_bitmask;
    changed = mask ^ sL.nodeMask;
    for (uint16_t id = 1; id < NODE_SLOTS; id++)
    {
        if (!(changed & (1u << (id - 1))))
            continue;
        if (mask & (1u << (id - 1)))
        {
            if (!sL.nodes[id].present)
                NodeJoined(id);
        }
        else
        {
            NodeLeft(id);
        }
    }
    sL.nodeMask = mask;
    LightLock_Unlock(&sL.lock);
}

static bool StartUds(void)
{
    Result ret = 0;

    if (sL.udsReady)
        return true;
    /* Right after the system wakes the radio takes a moment to come back:
     * a few tries before the wireless counts as switched off. */
    for (int tries = 0; tries < 8 && !sL.quit; tries++)
    {
        if (tries)
            svcSleepThread(250000000LL);
        ret = udsInit(SHAREDMEM_SIZE, NULL);
        if (R_SUCCEEDED(ret))
        {
            if (tries)
                CtrLog_Write(CTR_LOG_GAME, "local: udsInit worked on try %d", tries + 1);
            sL.udsReady = true;
            return true;
        }
    }
    CtrLog_Write(CTR_LOG_ERROR, "local: udsInit failed (%08lx)", ret);
    return false;
}

/*
 * After sleep: the system switched the radio off and the service's state is
 * gone with it, though its handle is still open. Kept, it failed every scan
 * and host from then on and the counters said the wireless was off. Closed
 * here, it is started afresh by the next session.
 */
static void AfterWake(void)
{
    bool was = sL.inNetwork;

    if (sL.inNetwork)
        LeaveNetwork(true);
    if (sL.udsReady)
        udsExit();
    sL.udsReady = false;
    WifiLeave(true);
    sL.inNetwork = false;
    sL.hosting = false;
    if (was || sL.state == LOCAL_SESSION_IN || sL.state == LOCAL_SESSION_SEARCHING)
        EndSession(LOCAL_SESSION_NONE);
    CtrLog_Write(CTR_LOG_GAME, "local: woke from sleep: wireless service closed%s", was ? ", session ended" : "");
}

/* The wireless service started again: what it was in is gone. On hardware it
 * was once left refusing to scan or host (c8a113ea, a wrong state) after a
 * session ended. */
static bool RestartUds(void)
{
    CtrLog_Write(CTR_LOG_GAME, "local: restarting the wireless service");
    if (sL.inNetwork)
        udsUnbind(&sL.bind);
    sL.inNetwork = false;
    sL.hosting = false;
    if (sL.udsReady)
        udsExit();
    sL.udsReady = false;
    svcSleepThread(100000000LL);
    return StartUds();
}

/* Before scanning or hosting: the service in no network (nothing left over
 * from the last session), or started again. */
static bool EnsureIdle(void)
{
    udsConnectionStatus st;
    Result ret;

    if (!StartUds())
        return false;
    ret = udsGetConnectionStatus(&st);
    if (R_SUCCEEDED(ret) && st.status == STATUS_IDLE)
        return true;
    CtrLog_Write(CTR_LOG_GAME, "local: wireless not idle (%08lx, status %lu): closing", ret, R_SUCCEEDED(ret) ? st.status : 0);
    if (R_SUCCEEDED(ret) && st.status == STATUS_HOST)
        ret = udsDestroyNetwork();
    else if (R_SUCCEEDED(ret))
        ret = udsDisconnectNetwork();
    if (sL.inNetwork)
        udsUnbind(&sL.bind);
    sL.inNetwork = false;
    sL.hosting = false;
    if (R_SUCCEEDED(udsGetConnectionStatus(&st)) && st.status == STATUS_IDLE)
        return true;
    return RestartUds();
}

static const char *BuildHex(char *out, const uint8_t *id)
{
    for (int i = 0; i < BUILD_ID_SIZE; i++)
        snprintf(out + 2 * i, 3, "%02x", id[i]);
    return out;
}

static int SessionCheck(const udsNetworkScanInfo *net, uint8_t kind, uint32_t *token, bool *weak)
{
    struct AppData app = {0};   /* a short beacon leaves the rest unread */
    size_t size = 0;

    if (R_FAILED(udsGetNetworkStructApplicationData(&net->network, &app, sizeof(app), &size))
     || size < 6 || memcmp(app.magic, kMagic, sizeof(kMagic)) != 0)
        return SESSION_NO;
    if (app.kind != kind)
        return SESSION_NO;
    if (app.version != PROTOCOL_VERSION || size < sizeof(app)
     || memcmp(app.build, sBuildId, BUILD_ID_SIZE) != 0)
    {
        static uint8_t told[BUILD_ID_SIZE];

        if (memcmp(told, app.build, sizeof(told)) != 0)
        {
            char hex[2 * BUILD_ID_SIZE + 1];

            memcpy(told, app.build, sizeof(told));
            CtrLog_Write(CTR_LOG_GAME, "local: a session of this counter nearby is another build (protocol %u, build %s)",
                         app.version, BuildHex(hex, app.build));
        }
        return SESSION_OTHER;
    }
    if (token)
        *token = app.token;
    if (weak)
        *weak = app.reserved[0] != 0;
    return net->network.total_nodes < net->network.max_nodes ? SESSION_YES : SESSION_NO;
}

static bool Connect(const udsNetworkScanInfo *net)
{
    Result ret = udsConnectNetwork(&net->network, sPassphrase, strlen(sPassphrase) + 1, &sL.bind,
                                   UDS_BROADCAST_NETWORKNODEID, UDSCONTYPE_Client, DATA_CHANNEL,
                                   UDS_DEFAULT_RECVBUFSIZE);

    if (R_FAILED(ret))
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: joining failed (%08lx)", ret);
        return false;
    }
    sL.hosting = false;
    return true;
}

/* The search is no longer wanted: the game asked to leave or to start again,
 * the system slept, or the program is closing. Left to run, it went on to
 * host a session nobody asked for. */
static bool SearchCancelled(void)
{
    bool cancelled;

    LightLock_Lock(&sL.lock);
    cancelled = sL.quit || sL.woke || sL.leaveAsked || sL.startAsked;
    LightLock_Unlock(&sL.lock);
    return cancelled;
}

/* otherBuild: a session of this counter of another build was seen. */
static bool JoinNearby(uint8_t kind, uint32_t lookMs, bool *otherBuild)
{
    int failures = 0;

    static uint32_t scanBuffer[0x4000 / 4];
    uint32_t until = LocalLink_Milliseconds() + lookMs;

    do
    {
        udsNetworkScanInfo *nets = NULL;
        size_t total = 0;
        Result ret = udsScanBeacons(scanBuffer, sizeof(scanBuffer), &nets, &total, COMM_ID, 0, NULL, false);

        if (R_FAILED(ret))
        {
            CtrLog_Write(CTR_LOG_ERROR, "local: scan failed (%08lx)", ret);
            free(nets);
            /* Once more from scratch; then give up for this time. */
            if (++failures > 1 || !RestartUds())
                return false;
            continue;
        }
        for (size_t i = 0; i < total; i++)
        {
            bool weak = false;
            int check = SessionCheck(&nets[i], kind, NULL, &weak);

            if (check == SESSION_OTHER)
                *otherBuild = true;
            /* A weak host alone: not joined by a system that hosts better
             * (sWeakHost); it will come to ours. */
            else if (check == SESSION_YES && weak && !sWeakHost && !sP.noSwap && nets[i].network.total_nodes <= 1)
            {
                static unsigned told;

                if (told++ < 4)
                    CtrLog_Write(CTR_LOG_GAME, "local: the session nearby is hosted by a system that hosts poorly: hosting instead");
            }
            else if (check == SESSION_YES && Connect(&nets[i]))
            {
                free(nets);
                return true;
            }
        }
        free(nets);
    } while (!SearchCancelled() && LocalLink_Milliseconds() < until);
    return false;
}

static bool HostSession(uint8_t kind)
{
    udsNetworkStruct net;
    struct AppData app = {{0}, PROTOCOL_VERSION, kind, {0, 0}, sL.token, {0}};
    Result ret;

    memcpy(app.magic, kMagic, sizeof(kMagic));
    memcpy(app.build, sBuildId, BUILD_ID_SIZE);
    /* Not weak if it was measured the better host (ProbeUpdate). */
    app.reserved[0] = sWeakHost && !sP.noSwap;
    udsGenerateDefaultNetworkStruct(&net, COMM_ID, 0, MAX_NODES);
    net.channel = kHostChannels[sHostChannelTurn % (sizeof(kHostChannels) / sizeof(kHostChannels[0]))];
    ret = udsCreateNetwork(&net, sPassphrase, strlen(sPassphrase) + 1, &sL.bind, DATA_CHANNEL,
                           UDS_DEFAULT_RECVBUFSIZE);
    if (R_FAILED(ret))
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: hosting on channel %u failed (%08lx)", net.channel, ret);
        /* The system's own choice, then. */
        udsGenerateDefaultNetworkStruct(&net, COMM_ID, 0, MAX_NODES);
        if (!RestartUds())
            return false;
        ret = udsCreateNetwork(&net, sPassphrase, strlen(sPassphrase) + 1, &sL.bind, DATA_CHANNEL,
                               UDS_DEFAULT_RECVBUFSIZE);
        if (R_FAILED(ret))
        {
            CtrLog_Write(CTR_LOG_ERROR, "local: hosting failed again (%08lx)", ret);
            return false;
        }
    }
    ret = udsSetApplicationData(&app, sizeof(app));
    if (R_FAILED(ret))
        CtrLog_Write(CTR_LOG_ERROR, "local: beacon data not set (%08lx)", ret);
    sL.hosting = true;
    sL.nextMergeMs = LocalLink_Milliseconds() + MERGE_MS + (uint32_t)(rand() % MERGE_JITTER_MS);
    return true;
}

/* A new session hosted: lone, it may look for another for a while. */
static bool HostNewSession(uint8_t kind)
{
    if (!HostSession(kind))
        return false;
    sL.mergeUntilMs = LocalLink_Milliseconds() + MERGE_WINDOW_MS;
    return true;
}

/* Who's in the network we just joined or made: our id, and the others so far
 * (the status event may already be spent). */
static void TakeNetwork(bool quiet)
{
    udsConnectionStatus st = {0};

    sL.inNetwork = true;
    /* The status event spent before the status is read: a player joining or
     * leaving after the read signals it again, and UpdateNodes sees it. */
    udsWaitConnectionStatusEvent(false, false);
    if (R_FAILED(udsGetConnectionStatus(&st)) || st.cur_NetworkNodeID == 0)
    {
        /* No id and no node mask to trust: garbage would join random nodes. */
        CtrLog_Write(CTR_LOG_ERROR, "local: no connection status, session dropped");
        LeaveNetwork(true);
        EndSession(LOCAL_SESSION_FAILED);
        return;
    }
    LightLock_Lock(&sL.lock);
    for (uint16_t id = 1; id < NODE_SLOTS; id++)
        memset(&sL.nodes[id], 0, sizeof(sL.nodes[id]));
    sL.myId = st.cur_NetworkNodeID;
    for (uint16_t id = 1; id < NODE_SLOTS; id++)
        if (st.node_bitmask & (1u << (id - 1)))
            NodeJoined(id);
    sL.nodeMask = st.node_bitmask;
    LightLock_Unlock(&sL.lock);
    if (!quiet)
    {
        u8 channel = 0;

        udsGetChannel(&channel);
        CtrLog_Write(CTR_LOG_GAME, "local: %s a session as player %u (%u in it), channel %u",
                 sL.hosting ? "hosting" : "joined", st.cur_NetworkNodeID, st.total_nodes, channel);
    }
}

/*
 * A host still alone in its session looks for another session of its
 * counter, and moves to it: one with players in it, or another lone host's
 * if that host's token is lower (the other one stays put, so the two don't
 * both move). Nobody is linked to a lone host, so the adapter carries on
 * as it was: the session's generation stays the same.
 *
 * A host can look while its network stays up (the system scans "on
 * connection"); where that fails (Azahar doesn't have it), the network is
 * closed while it looks and opened again if it stays. A player trying to
 * join meanwhile finds nothing, hosts, and the two meet the next time one
 * of them looks.
 */
static void MergeAlone(void)
{
    static uint32_t scanBuffer[0x4000 / 4];
    static bool scanHostingFails;
    udsNetworkScanInfo *nets = NULL;
    size_t total = 0, target = 0;
    uint32_t now = LocalLink_Milliseconds();
    bool found = false, retrySoon = false;
    uint32_t wait;
    Result ret = -1;

    /* A host alone looks for as long as it is alone, less often once the
     * first while is over (and a weak one, sWeakHost, more often than one
     * that hosts well). */
    if (sP.noSwap)
        return; /* this session is where the other system is coming */
    if (!sL.hosting || sL.myId == 0 || now < sL.nextMergeMs || (sL.nodeMask & ~(1u << (sL.myId - 1))))
        return;
    wait = (now < sL.mergeUntilMs ? MERGE_MS : sWeakHost ? 2 * MERGE_MS : MERGE_LATE_MS) + (uint32_t)(rand() % MERGE_JITTER_MS);
    sL.nextMergeMs = now + wait;
    if (!scanHostingFails)
    {
        ret = udsScanBeacons(scanBuffer, sizeof(scanBuffer), &nets, &total, COMM_ID, 0, NULL, true);
        if (R_FAILED(ret))
        {
            CtrLog_Write(CTR_LOG_GAME, "local: no scanning while hosting (%08lx): closing the session to look", ret);
            scanHostingFails = true;
            free(nets);
            nets = NULL;
            total = 0;
        }
    }
    if (scanHostingFails)
    {
        LeaveNetwork(true);
        ret = EnsureIdle() ? udsScanBeacons(scanBuffer, sizeof(scanBuffer), &nets, &total, COMM_ID, 0, NULL, false) : -1;
        if (R_FAILED(ret))
        {
            CtrLog_Write(CTR_LOG_ERROR, "local: looking while alone failed (%08lx)", ret);
            free(nets);
            nets = NULL;
            total = 0;
        }
    }
    for (size_t i = 0; i < total && !found; i++)
    {
        uint32_t token = 0;

        bool weak = false;

        if (SessionCheck(&nets[i], sL.kind, &token, &weak) != SESSION_YES || token == sL.token)
            continue;
        /* Never from a better host to a lone weak one; always the other
         * way; between two of a kind, the higher token stays. */
        if (nets[i].network.total_nodes <= 1 && weak && !sWeakHost)
            continue;
        if (nets[i].network.total_nodes <= 1 && token > sL.token && !(sWeakHost && !weak))
            continue;
        found = true;
        target = i;
    }
    if (found)
    {
        CtrLog_Write(CTR_LOG_GAME, "local: another session of this counter nearby, moving to it");
        if (sL.inNetwork)
            LeaveNetwork(true);
        if (!EnsureIdle() || !Connect(&nets[target]))
        {
            found = false;
            retrySoon = true;
        }
    }
    free(nets);
    if (sL.inNetwork)
        return; /* looked while hosting, and stays */
    if (!found && !HostSession(sL.kind))
    {
        EndSession(LOCAL_SESSION_FAILED);
        return;
    }
    /* The session seen was not there to join: its host was itself looking
     * just then (it closes its own to look). Again soon, not a whole turn
     * later. */
    /* (Hosting again set its own time for the next look: the first while's.) */
    sL.nextMergeMs = LocalLink_Milliseconds() + (retrySoon ? 400 + (uint32_t)(rand() % 400) : wait);
    TakeNetwork(!found);
    /* Moved into another's session: who hosts it is settled as for any
     * client (the game was told its session is ready long ago). */
    if (found && sL.inNetwork && !sL.hosting)
        ProbeBegin(1, false);
}

/* A client has just joined a session (or a host got its first client). */
static void ProbeBegin(uint16_t peer, bool client)
{
    if (sP.noSwap || sL.wifi)
    {
        sP.phase = PROBE_DONE;
        sP.settling = false;
        return;
    }
    sP.phase = PROBE_RUN;
    sP.peer = peer;
    sP.startMs = sP.lastMs = LocalLink_Milliseconds();
    sP.sent = sP.heard = sP.firstSeq = sP.lastSeq = 0;
    sP.armed = false;
    sP.reportGot = sP.verdictGot = false;
    sP.settling = client;
}

/* How much of the other's probes arrived, in percent. */
static uint8_t ProbeHeardPercent(void)
{
    unsigned span = sP.heard ? (unsigned)(uint8_t)(sP.lastSeq - sP.firstSeq) + 1 : 0;

    /* Too few to tell by: as good as unheard. */
    if (span < 8 || sP.heard > span)
        return sP.heard >= 8 ? 100 : 0;
    return (uint8_t)(sP.heard * 100u / span);
}

static void ProbeSay(uint8_t type, uint8_t value)
{
    LightLock_Lock(&sL.lock);
    QueueMessage(sP.peer, type, &value, 1);
    LightLock_Unlock(&sL.lock);
}

static bool HostSession(uint8_t kind);
static void TakeNetwork(bool quiet);

/* The thread's pass, in a local wireless session. */
static void ProbeUpdate(uint32_t now)
{
    if (sL.wifi || !sL.inNetwork)
        return;
    /* A host's first client. */
    if (sP.phase == PROBE_NONE && sL.hosting && sL.myId)
    {
        uint16_t others = sL.nodeMask & ~(1u << (sL.myId - 1)), peer = 0;

        for (uint16_t id = 1; id < NODE_SLOTS; id++)
            if (others == (1u << (id - 1)))
                peer = id;
        if (peer)
            ProbeBegin(peer, false);
        else if (others)
            sP.phase = PROBE_DONE; /* several at once: as it is */
        return;
    }
    switch (sP.phase)
    {
    case PROBE_RUN:
        /* Not before the link passes anything at all: for the first seconds
         * after a join nothing arrives either way, and both heard 0% of the
         * other (hardware, 2026-11-18). */
        if (!sP.armed)
        {
            bool heard;

            LightLock_Lock(&sL.lock);
            heard = sL.nodes[sP.peer].present && sL.nodes[sP.peer].heard;
            LightLock_Unlock(&sL.lock);
            if (heard)
            {
                sP.armed = true;
                sP.startMs = sP.lastMs = now;
            }
            else if ((int32_t)(now - sP.startMs) > 8000)
            {
                CtrLog_Write(CTR_LOG_GAME, "local: nothing heard from player %u yet: who hosts stays as it is", sP.peer);
                sP.settling = false;
                sP.phase = PROBE_DONE;
            }
            break;
        }
        if (sP.sent < PROBE_COUNT && now - sP.lastMs >= PROBE_EVERY_MS)
        {
            uint8_t probe[8] = { PROBE_MAGIC, PROTOCOL_VERSION, 'P', sP.sent, 0, 0, 0, 0 };

            udsSendTo(sP.peer, DATA_CHANNEL, UDS_SENDFLAG_Default, probe, sizeof(probe));
            sP.sent++;
            sP.lastMs = now;
        }
        if (now - sP.startMs < PROBE_RUN_MS)
            break;
        sP.markMs = now;
        if (sL.hosting)
        {
            sP.phase = PROBE_HOST_DECIDE;
        }
        else
        {
            ProbeSay(MSG_PROBE_REPORT, ProbeHeardPercent() | (sP.settling ? PROBE_SETTLING : 0));
            sP.phase = PROBE_CLIENT_WAIT;
        }
        break;
    case PROBE_HOST_DECIDE:
        if (!sP.reportGot)
        {
            if (now - sP.markMs > 4000)
            {
                CtrLog_Write(CTR_LOG_GAME, "local: no word from player %u on how it hears us: staying host", sP.peer);
                sP.phase = PROBE_DONE;
            }
            break;
        }
        {
            uint8_t mine = ProbeHeardPercent(), its = sP.report & ~PROBE_SETTLING;
            /*
             * Places are changed only while the client's game has not been
             * told of the session (it came to this one from its counter,
             * not from a session of its own): changing them takes both
             * systems out of the network for a second, and a game that had
             * already begun to link with the other would find its link
             * lost. A session of its own that a system left for this one
             * was a poor host's in any case (see sWeakHost).
             */
            bool swap = its + PROBE_MARGIN <= mine && (sP.report & PROBE_SETTLING);

            CtrLog_Write(CTR_LOG_GAME, "local: player %u heard %u%% of our probes and we heard %u%% of its (%u): %s",
                         sP.peer, its, mine, sP.heard, swap ? "it hosts instead" : "we stay host");
            ProbeSay(MSG_PROBE_VERDICT, swap);
            sP.markMs = now;
            sP.phase = swap ? PROBE_HOST_SWAP : PROBE_DONE;
        }
        break;
    case PROBE_HOST_SWAP:
    {
        bool delivered, other = false, in;
        uint8_t kind = sL.kind;

        LightLock_Lock(&sL.lock);
        delivered = !sL.nodes[sP.peer].present || sL.nodes[sP.peer].s.outCount == 0;
        LightLock_Unlock(&sL.lock);
        if (!delivered && now - sP.markMs < 1500)
            break;
        /* Its network takes a moment to come up; ours is gone meanwhile. */
        sP.noSwap = true;
        sP.phase = PROBE_DONE;
        LeaveNetwork(true);
        svcSleepThread(500000000LL);
        in = EnsureIdle() && JoinNearby(kind, 6000, &other);
        if (!in && SearchCancelled())
            return;
        if (!in)
        {
            CtrLog_Write(CTR_LOG_GAME, "local: the other system's session did not appear: hosting again");
            in = EnsureIdle() && HostSession(kind);
        }
        if (!in)
        {
            EndSession(LOCAL_SESSION_NONE);
            return;
        }
        TakeNetwork(false);
        LightLock_Lock(&sL.lock);
        sL.generation++; /* the adapter starts again in the new session */
        LightLock_Unlock(&sL.lock);
        break;
    }
    case PROBE_CLIENT_WAIT:
        if (!sP.verdictGot)
        {
            if (now - sP.markMs > 3000)
            {
                CtrLog_Write(CTR_LOG_GAME, "local: no verdict from the host on who hosts: as it is");
                sP.settling = false;
                sP.phase = PROBE_DONE;
            }
            break;
        }
        sP.phase = PROBE_DONE;
        if (sP.verdict)
        {
            uint8_t kind = sL.kind;

            CtrLog_Write(CTR_LOG_GAME, "local: the host hears us better than we hear it: hosting instead");
            sP.noSwap = true;
            /* The ack of its verdict gets out first. */
            svcSleepThread(100000000LL);
            LeaveNetwork(true);
            if (!(EnsureIdle() && HostSession(kind)))
            {
                EndSession(LOCAL_SESSION_FAILED);
                return;
            }
            TakeNetwork(false);
            LightLock_Lock(&sL.lock);
            sL.generation++;
            LightLock_Unlock(&sL.lock);
        }
        sP.settling = false;
        break;
    default:
        break;
    }
}

#include "3ds_local_wifi.inc"

static void StartSession(uint8_t kind)
{
    bool in, otherBuild = false;

    /* The last session's transport put away, then this one's. */
    LeaveNetwork(false);
    memset(&sP, 0, sizeof(sP));
    sL.wifi = sL.askedWifi;
    if (sL.wifi)
    {
        /* Local wireless closed: while it is open the system is not on its
         * access point. */
        if (sL.udsReady)
            udsExit();
        sL.udsReady = false;
        WifiStartSession(kind);
        return;
    }

    LeaveNetwork(false);
    EndSession(LOCAL_SESSION_SEARCHING);
    if (!EnsureIdle())
    {
        EndSession(LOCAL_SESSION_FAILED);
        return;
    }
    CtrLog_Write(CTR_LOG_GAME, "local: looking for a session of kind %u", kind);
    /* Not CtrAudio_LeaveSystemCore: an Old 3DS's link was no better with the
     * system core given back (it was the channel), and its frames worse. */
    in = JoinNearby(kind, SEARCH_MS + (uint32_t)(rand() % SEARCH_JITTER_MS), &otherBuild);
    /* Still searching: the thread's next pass deals with what came. */
    if (!in && SearchCancelled())
        return;
    if (!in && otherBuild)
    {
        /* Hosting, we would wait for players who can't come: the ones nearby
         * have another build. */
        EndSession(LOCAL_SESSION_OTHER_BUILD);
        return;
    }
    if (!in)
        in = EnsureIdle() && HostNewSession(kind);
    if (!in)
    {
        EndSession(LOCAL_SESSION_FAILED);
        return;
    }
    LightLock_Lock(&sL.lock);
    sL.kind = kind;
    sL.generation++;
    sL.state = LOCAL_SESSION_IN;
    LightLock_Unlock(&sL.lock);
    /* Joined: not ready for the game until who hosts is settled. */
    if (!sL.hosting)
        sP.settling = true;
    TakeNetwork(false);
    if (sL.inNetwork && !sL.hosting)
        ProbeBegin(1, true);
}

/* Systems we wait on that went silent are gone (see SILENT_MS). Without the
 * host (node 1) there is no session; a host sends a silent client away. */
static void DropSilent(uint32_t now)
{
    for (uint16_t id = 1; id < NODE_SLOTS; id++)
    {
        struct Node *n = &sL.nodes[id];
        bool silent;

        LightLock_Lock(&sL.lock);
        /* An idle session sends nothing: what counts is how long the
         * oldest message waits, and nothing heard all that time. */
        /* Not one never heard from: right after a join (a merge most of
         * all) the first frames can take a while each way, and in Azahar
         * the first many seconds; a player then dropped had to start
         * again at the counter. */
        silent = n->present && n->heard && id != sL.myId && n->s.outCount && n->s.out[n->s.outHead].sentMs
              && (int32_t)(now - n->s.out[n->s.outHead].firstMs) >= (sL.wifi ? 3 : 1) * SILENT_MS
              && (int32_t)(now - n->heardMs) >= (sL.wifi ? 3 : 1) * SILENT_MS;
        LightLock_Unlock(&sL.lock);
        if (!silent)
            continue;
        sHostChannelTurn++;
        CtrLog_Write(CTR_LOG_GAME, "local: player %u silent for %lu ms, a message waiting %lu ms: gone", id,
                     now - n->heardMs, now - n->s.out[n->s.outHead].firstMs);
        if (!sL.hosting && id == 1) /* the host */
        {
            LeaveNetwork(false);
            EndSession(LOCAL_SESSION_NONE);
            return;
        }
        if (sL.hosting && sL.wifi)
            WifiEject(id);
        else if (sL.hosting)
            udsEjectClient(id);
        LightLock_Lock(&sL.lock);
        NodeLeft(id);
        sL.nodeMask &= ~(1u << (id - 1));
        LightLock_Unlock(&sL.lock);
    }
}

/* Messages waiting for their ack, or an ack waiting to go: the thread looks
 * again soon (lock held). */
static bool Unacked(void)
{
    for (uint16_t id = 1; id < NODE_SLOTS; id++)
        if (sL.nodes[id].present && (sL.nodes[id].s.outCount || sL.nodes[id].s.ackDue))
            return true;
    return false;
}

static void LocalThread(void *unused)
{
    bool frameReady = false; /* the bind's event woke us */
    uint32_t lastRead = 0;

    (void)unused;
    /* rand() is per thread (newlib's reent): unseeded here it started from 1
     * on every system, the same search and merge waits on all of them, and
     * two players who talked to their attendants together both hosted. */
    srand((unsigned)svcGetSystemTick() ^ sL.token);
    while (!sL.quit)
    {
        bool start, leave;
        uint8_t kind;

        sL.beatMs = LocalLink_Milliseconds();
        sL.step = STEP_ASKS;
        if (sL.woke)
        {
            sL.woke = false;
            AfterWake();
        }
        LightLock_Lock(&sL.lock);
        start = sL.startAsked;
        leave = sL.leaveAsked;
        kind = sL.askedKind;
        sL.startAsked = sL.leaveAsked = false;
        /* Searching from now: a session that just ended (EndSession(NONE))
         * left NONE here, which the game read as a failed search. */
        if (start)
            sL.state = LOCAL_SESSION_SEARCHING;
        LightLock_Unlock(&sL.lock);

        if (start)
        {
            sL.step = STEP_START;
            StartSession(kind);
        }
        else if (leave)
        {
            sL.step = STEP_LEAVE;
            LeaveNetwork(false);
            EndSession(LOCAL_SESSION_NONE);
        }

        if (sL.inNetwork)
        {
            uint32_t now = LocalLink_Milliseconds();

            sL.step = STEP_NODES;
            if (sL.wifi)
                WifiPoll(now);
            else
                UpdateNodes();
            sL.step = STEP_SILENT;
            if (sL.inNetwork)
                DropSilent(now);
            sL.step = STEP_MERGE;
            if (sL.inNetwork && !sL.wifi)
                MergeAlone();
            /* Looking for another session takes seconds: the time again, or
             * what began in it began "after now" (a probe just begun was
             * given up as eight seconds old, hardware, 2026-11-18). */
            now = LocalLink_Milliseconds();
            sL.beatMs = now;
            sL.step = STEP_PROBE;
            if (sL.inNetwork && !sL.wifi)
                ProbeUpdate(now);
            if (sL.inNetwork)
            {
                sL.step = STEP_READ;
                if (!sL.wifi && (frameReady || now - lastRead >= IDLE_MS))
                {
                    ReadFrames();
                    lastRead = now;
                }
                sL.step = STEP_FLUSH;
                LightLock_Lock(&sL.lock);
                for (uint16_t id = 1; id < NODE_SLOTS; id++)
                    if (sL.nodes[id].present && id != sL.myId)
                        FlushNode(id, now);
                LightLock_Unlock(&sL.lock);
            }
        }
        /*
         * In a session by the game's book and in no network: nothing would
         * ever come of it, and nothing said so (a New 3DS XL sat a minute
         * and a half at the counter with a player who had long gone,
         * hardware, 2026-11-18). The session is over, and the game is told.
         */
        if (!sL.inNetwork && sL.state == LOCAL_SESSION_IN && !sL.startAsked)
        {
            CtrLog_Write(CTR_LOG_ERROR, "local: in a session and in no network (probe %u): the session is over", sP.phase);
            EndSession(LOCAL_SESSION_NONE);
        }
        /* The counts every STATS_MS, in a network or not, with where the
         * session stands. */
        if (sL.inNetwork || sL.state == LOCAL_SESSION_IN || sL.state == LOCAL_SESSION_SEARCHING)
        {
            uint32_t now = LocalLink_Milliseconds();

            if (now - sL.stats.sinceMs >= STATS_MS)
            {
                if (sL.stats.sinceMs)
                    CtrLog_Write(CTR_LOG_GAME, "local: %u s: %lu wakes, %lu reads, %lu frames in, %lu out, %lu messages resent, %lu sends refused"
                                 " | frames of %lu bytes, %lu at most, %lu ms for an ack"
                                 " | state %u net %u host %u me %u mask %04x probe %u",
                                 (unsigned)((now - sL.stats.sinceMs) / 1000), sL.stats.wakes, sL.stats.pulls,
                                 sL.stats.framesIn, sL.stats.framesOut, sL.stats.resent, sL.stats.sendFails,
                                 sL.stats.framesOut ? sL.stats.bytesOut / sL.stats.framesOut : 0, sL.stats.longest,
                                 sL.stats.waitMs, sL.state, sL.inNetwork, sL.hosting, sL.myId, sL.nodeMask, sP.phase);
                if (sL.wifi)
                {
                    CtrLog_Write(CTR_LOG_GAME, "local: Wi-Fi: %lu bytes in, %lu out", (unsigned long)sW.bytesIn,
                                 (unsigned long)sW.bytesOut);
                    sW.bytesIn = sW.bytesOut = 0;
                }
                memset(&sL.stats, 0, sizeof(sL.stats));
                sL.stats.sinceMs = now;
            }
        }
        {
            Handle handles[2];
            s32 count = 0, which = -1;
            bool busy;

            LightLock_Lock(&sL.lock);
            busy = Unacked();
            LightLock_Unlock(&sL.lock);
            handles[count++] = sL.wake;
            sL.step = STEP_WAIT;
            if (sL.inNetwork && !sL.wifi && sL.bind.event)
                handles[count++] = sL.bind.event;
            /* Sockets have no event to wait on: a Wi-Fi session looks often. */
            svcWaitSynchronizationN(&which, handles, count, false,
                                    (sL.inNetwork && (busy || sL.wifi || sP.phase == PROBE_RUN) ? WAIT_MS : IDLE_MS) * 1000000LL);
            frameReady = which == 1;
            sL.stats.wakes++;
        }
    }
    LeaveNetwork(false);
}

/* The thread has something to do. */
static void Wake(void)
{
    if (sL.wake)
        svcSignalEvent(sL.wake);
}

/* ---- The game's side ---------------------------------------------------- */

void LocalLink_Init(void)
{
    s32 priority = 0x30;

    if (sL.ready)
        return;
    LightLock_Init(&sL.lock);
    sL.state = LOCAL_SESSION_NONE;
    {
        FILE *file = CtrFs_OpenAsset(BUILD_ID_PATH);
        size_t got = file ? fread(sBuildId, 1, BUILD_ID_SIZE, file) : 0;
        int n = snprintf(sPassphrase, sizeof(sPassphrase), "%s ", PASSPHRASE);

        if (file)
            fclose(file);
        if (got != BUILD_ID_SIZE)
        {
            /* Links only with builds without one too. */
            memset(sBuildId, 0, sizeof(sBuildId));
            CtrLog_Write(CTR_LOG_ERROR, "local: no %s", BUILD_ID_PATH);
        }
        for (int i = 0; i < 16 && n + 2 < (int)sizeof(sPassphrase); i++)
            n += snprintf(sPassphrase + n, sizeof(sPassphrase) - n, "%02x", sBuildId[i]);
        {
            char hex[2 * BUILD_ID_SIZE + 1];

            CtrLog_Write(CTR_LOG_GAME, "local: build %s", BuildHex(hex, sBuildId));
        }
    }
    if (R_FAILED(svcCreateEvent(&sL.wake, RESET_ONESHOT)))
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: no event, local wireless off");
        return;
    }
    srand((unsigned)svcGetSystemTick());
    sL.token = ((uint32_t)rand() << 16) ^ (uint32_t)rand();
    {
        bool isNew = false;

        sWeakHost = !(R_SUCCEEDED(APT_CheckNew3DS(&isNew)) && isNew);
    }
    /*
     * Just below the game: it runs while the game waits for the next frame,
     * so what the game queued in a frame goes out as one UDS frame. Above it
     * (hns441) every message woke it at once and went out alone, several
     * frames a game frame, and the link fell behind on resends on both
     * systems (hardware, 2026-11-17).
     */
    svcGetThreadPriority(&priority, CUR_THREAD_HANDLE);
    sL.thread = threadCreate(LocalThread, NULL, THREAD_STACK, priority < 0x3F ? priority + 1 : 0x3F, -2, false);
    if (sL.thread == NULL)
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: no thread, local wireless off");
        svcCloseHandle(sL.wake);
        sL.wake = 0;
        return;
    }
    sL.ready = true;
}

void LocalLink_Shutdown(void)
{
    if (!sL.ready)
        return;
    sL.quit = true;
    Wake();
    if (R_FAILED(threadJoin(sL.thread, 3000000000LL)))
    {
        /* Still inside UDS (a scan, a join): closing its handle and the
         * service under it would crash or hang the exit. */
        CtrLog_Write(CTR_LOG_ERROR, "local: thread still busy at exit, UDS left open");
        return;
    }
    threadFree(sL.thread);
    svcCloseHandle(sL.wake);
    sL.wake = 0;
    if (sL.udsReady)
        udsExit();
    sL.udsReady = false;
    WifiLeave(true);
    WifiStop();
    sL.ready = false;
}

uint8_t LocalLink_Enabled(void)
{
    return sL.ready;
}

uint16_t LocalLink_MyId(void)
{
    uint16_t id;

    if (!sL.ready)
        return 0;
    LightLock_Lock(&sL.lock);
    id = sL.state == LOCAL_SESSION_IN ? sL.myId : 0;
    LightLock_Unlock(&sL.lock);
    return id;
}

uint32_t LocalLink_Generation(void)
{
    uint32_t gen;

    if (!sL.ready)
        return 0;
    LightLock_Lock(&sL.lock);
    gen = sL.generation;
    LightLock_Unlock(&sL.lock);
    return gen;
}

void LocalLink_SetAdvert(uint8_t hosting, uint8_t nextSlot, const uint8_t *data)
{
    uint8_t has = data != NULL;

    if (!sL.ready)
        return;
    LightLock_Lock(&sL.lock);
    if (hosting != sL.advertHosting || nextSlot != sL.advertNextSlot || has != sL.hasAdvert
     || (has && memcmp(data, sL.advert, LOCAL_ADVERT_SIZE) != 0))
    {
        sL.advertHosting = hosting;
        sL.advertNextSlot = nextSlot;
        sL.hasAdvert = has;
        if (has)
            memcpy(sL.advert, data, LOCAL_ADVERT_SIZE);
        for (uint16_t id = 1; id < NODE_SLOTS; id++)
            if (sL.nodes[id].present && id != sL.myId)
                QueueAdvert(id);
        Wake();
    }
    LightLock_Unlock(&sL.lock);
}

int LocalLink_GetPeers(struct LocalPeer *out, int max)
{
    int n = 0;
    uint32_t now = LocalLink_Milliseconds();

    if (!sL.ready)
        return 0;
    LightLock_Lock(&sL.lock);
    for (uint16_t id = 1; id < NODE_SLOTS && n < max; id++)
    {
        struct LocalPeer *p = &sL.nodes[id].info;

        if (!sL.nodes[id].present || id == sL.myId || sL.state != LOCAL_SESSION_IN)
            continue;
        out[n] = *p;
        out[n].hostedAgoMs = p->hosting ? 0 : p->lastHostingMs ? now - p->lastHostingMs : 0xFFFFFFFFu;
        n++;
    }
    LightLock_Unlock(&sL.lock);
    return n;
}

void LocalLink_Send(uint16_t dest, const void *data, uint32_t len)
{
    if (!sL.ready)
        return;
    if (len > sizeof(((struct LocalEvent *)0)->data))
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: message of %lu bytes cut", len);
        len = sizeof(((struct LocalEvent *)0)->data);
    }
    LightLock_Lock(&sL.lock);
    if (sL.state == LOCAL_SESSION_IN)
        QueueMessage(dest, MSG_DATA, data, len);
    LightLock_Unlock(&sL.lock);
    Wake();
}

uint8_t LocalLink_PollEvent(struct LocalEvent *ev)
{
    uint8_t got = 0;

    if (!sL.ready)
        return 0;
    /* The thread's pulse (once a frame, from the adapter): a thread that
     * has not come round for seconds is said so, with what it was at. */
    {
        uint32_t beat = sL.beatMs, now = LocalLink_Milliseconds();
        bool late = beat && sL.step != STEP_START && (int32_t)(now - beat) > 6000;

        if (late && !sL.stuckTold)
            CtrLog_Write(CTR_LOG_ERROR, "local: the link's thread has not come round for %ld ms (at step %u, state %u, net %u, host %u, mask %04x, probe %u)",
                         (long)(now - beat), sL.step, sL.state, sL.inNetwork, sL.hosting, sL.nodeMask, sP.phase);
        else if (!late && sL.stuckTold)
            CtrLog_Write(CTR_LOG_GAME, "local: the link's thread came round again");
        sL.stuckTold = late;
    }
    LightLock_Lock(&sL.lock);
    if (sL.eventCount)
    {
        *ev = sL.events[sL.eventHead];
        sL.eventHead = (sL.eventHead + 1) % EVENT_QUEUE;
        sL.eventCount--;
        got = 1;
    }
    LightLock_Unlock(&sL.lock);
    return got;
}

void LocalLink_StartSession(uint8_t kind)
{
    LocalLink_StartSessionOver(kind, false);
}

/* wifi: over the home network (3ds_local_wifi.inc), not local wireless. */
void LocalLink_StartSessionOver(uint8_t kind, bool wifi)
{
    if (!sL.ready)
        return;
    LightLock_Lock(&sL.lock);
    sL.askedWifi = wifi;
    sL.startAsked = true;
    sL.leaveAsked = false;
    sL.askedKind = kind;
    sL.state = LOCAL_SESSION_SEARCHING;
    LightLock_Unlock(&sL.lock);
    Wake();
}

void LocalLink_LeaveSession(void)
{
    if (!sL.ready)
        return;
    LightLock_Lock(&sL.lock);
    if (sL.state == LOCAL_SESSION_IN || sL.state == LOCAL_SESSION_SEARCHING || sL.startAsked)
    {
        sL.leaveAsked = true;
        sL.startAsked = false;
    }
    LightLock_Unlock(&sL.lock);
    Wake();
}

void LocalLink_AfterWake(void)
{
    if (!sL.ready)
        return;
    sL.woke = true;
    Wake();
}

void LocalLink_LeaveBeforeSleep(void)
{
    if (!LocalLink_InSession())
        return;
    CtrLog_Write(CTR_LOG_GAME, "local: going to sleep: leaving the session");
    LocalLink_LeaveSession();
    for (int i = 0; i < 50 && LocalLink_InSession(); i++)
        svcSleepThread(10000000LL);
}

uint8_t LocalLink_GetSession(void)
{
    uint8_t state;

    if (!sL.ready)
        return LOCAL_SESSION_OFF;
    LightLock_Lock(&sL.lock);
    state = sL.startAsked ? LOCAL_SESSION_SEARCHING : sL.state;
    /* Joined, but who hosts is still being settled (ProbeUpdate). */
    if (state == LOCAL_SESSION_IN && sP.settling)
        state = LOCAL_SESSION_SEARCHING;
    LightLock_Unlock(&sL.lock);
    return state;
}

uint8_t LocalLink_GetSessionKind(void)
{
    return sL.ready ? sL.kind : LOCAL_KIND_ANY;
}

uint8_t LocalLink_InSession(void)
{
    uint8_t state = LocalLink_GetSession();

    return state == LOCAL_SESSION_IN || state == LOCAL_SESSION_SEARCHING;
}

uint8_t LocalLink_SessionSize(void)
{
    uint8_t n = 0;

    if (!sL.ready)
        return 0;
    LightLock_Lock(&sL.lock);
    if (sL.state == LOCAL_SESSION_IN)
        for (uint16_t id = 1; id < NODE_SLOTS; id++)
            n += sL.nodes[id].present;
    LightLock_Unlock(&sL.lock);
    return n;
}
