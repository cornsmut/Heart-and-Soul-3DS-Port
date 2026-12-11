/*
 * Link play over the home Wi-Fi network (included by 3ds_local.c): the same
 * sessions, messages and acks as local wireless, carried by TCP between
 * systems on one network instead of UDS frames.
 *
 * Why: local wireless is a network one system hosts on its own radio, and an
 * Old 3DS XL hosting lost most of its frames (hardware, 2026-11-17); on the
 * home network the router carries everything. And it is the only way
 * anything else - a PC, mGBA - can reach a 3DS at all.
 *
 * Finding a session. A host sends a beacon (its AppData, as the UDS beacon
 * has, and its TCP port) by UDP broadcast every half second; a system looking
 * listens for one, and connects to the first of its counter and build. Two
 * that look together both host, hear each other's beacon, and the one with
 * the higher token moves to the other's session (as MergeAlone).
 *
 * The connections. Every client has one TCP connection, to the host, for who
 * is in the session. On it, records:
 *   u16 length (of the whole record), u8 type, u8 from, u8 to, u8 0, u16 extra
 * then the record's data. HELLO (a client's AppData), WELCOME (extra: the
 * node id given it), REJECT and MEMBERS (extra: the session's node mask).
 *
 * The frames (3ds_local.c's, with their acks and resends) go by UDP, a
 * datagram each: 0x48, u8 from, u8 to, u8 0, the frame. A client's go to the
 * host, which passes on those for another client (WifiOpenData has why).
 */
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#define WIFI_TCP_PORT 45370
#define WIFI_UDP_PORT 45371
#define WIFI_DATA_PORT 45372
#define WIFI_SLOW_MS 100 /* the connections and beacons are looked at this often; frames every pass */
#define DATA_MAGIC 0x48
#define DATA_HEADER 4
#define WIFI_SOC_SIZE 0x100000
#define WIFI_BEACON_MS 500
#define WIFI_CONNECT_MS 3000
#define WIFI_RX 8192

enum { REC_HELLO = 1, REC_WELCOME, REC_REJECT, REC_MEMBERS, REC_FRAME };
#define REC_HEADER 8

struct WifiBeacon
{
    struct AppData app;
    uint16_t port;
    uint8_t nodes, maxNodes;
};

struct WifiConn
{
    int fd;          /* -1: none */
    struct in_addr ip; /* where its frames go, and come from */
    uint16_t id;     /* the node at the other end (the host's: 1) */
    uint32_t rxLen;
    uint8_t rx[WIFI_RX];
};

static struct
{
    bool socReady;
    u32 *socBuffer;
    int listenFd, udpFd;
    int dataFd;        /* the frames' UDP socket */
    uint32_t nextSlowMs;
    struct WifiConn conns[MAX_NODES]; /* the host's: one a client; a client's: [0], the host */
    uint32_t nextBeaconMs;
    int broken;        /* a connection half a record went out on: closed by WifiPoll */
    uint32_t bytesIn, bytesOut;
    struct in_addr broadcast;
} sW = { .listenFd = -1, .udpFd = -1, .dataFd = -1, .broken = -1 };

static void WifiCloseFd(int *fd)
{
    if (*fd >= 0)
        close(*fd);
    *fd = -1;
}

static void WifiNonBlocking(int fd)
{
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
}

/* The socket service, once; false if the system is not on a network. */
/*
 * The radio kept on the access point for the length of a session. Left to
 * itself the system takes it away several times a second to look for
 * StreetPass and SpotPass: nine in ten of an Old 3DS XL's datagrams never
 * reached the other system, and the queue to it filled (hardware,
 * 2026-11-18).
 */
static void WifiHoldRadio(bool hold)
{
    static bool held, ndm;

    if (hold == held)
        return;
    if (hold)
    {
        Result ret;

        ndm = R_SUCCEEDED(ndmuInit());
        if (!ndm)
            return;
        ret = NDMU_EnterExclusiveState(NDM_EXCLUSIVE_STATE_INFRASTRUCTURE);
        if (R_SUCCEEDED(ret))
            ret = NDMU_LockState();
        CtrLog_Write(CTR_LOG_GAME, "local: the radio is kept on the access point (%08lx)", ret);
        held = true;
    }
    else
    {
        NDMU_UnlockState();
        NDMU_LeaveExclusiveState();
        ndmuExit();
        held = false;
    }
}

static bool WifiStart(void)
{
    struct in_addr ip = {0}, mask = {0};

    if (!sW.socReady)
    {
        Result ret;

        sW.socBuffer = memalign(0x1000, WIFI_SOC_SIZE);
        if (!sW.socBuffer)
        {
            CtrLog_Write(CTR_LOG_ERROR, "local: no memory for the socket service");
            return false;
        }
        ret = socInit(sW.socBuffer, WIFI_SOC_SIZE);
        if (R_FAILED(ret))
        {
            CtrLog_Write(CTR_LOG_ERROR, "local: socInit failed (%08lx)", ret);
            free(sW.socBuffer);
            sW.socBuffer = NULL;
            return false;
        }
        sW.socReady = true;
        for (int i = 0; i < MAX_NODES; i++)
            sW.conns[i].fd = -1;
        sW.listenFd = sW.udpFd = sW.dataFd = -1;
    }
    /*
     * On the network, by the system's own word (the AC service): the socket
     * service answers with an address even when it is on none - 124.176.81.0
     * and 1.0.0.0 on an Old 3DS XL that had just come from local wireless,
     * and nothing could be opened on it (hardware, 2026-11-18). The system
     * comes back to its access point by itself; a few seconds are waited.
     */
    WifiHoldRadio(true);
    {
        u32 wifi = 0;
        bool ac = R_SUCCEEDED(acInit());

        for (int tries = 0; ac && tries < 40 && !SearchCancelled(); tries++)
        {
            if (R_SUCCEEDED(ACU_GetWifiStatus(&wifi)) && wifi != 0)
                break;
            wifi = 0;
            svcSleepThread(250000000LL);
        }
        if (ac)
            acExit();
        if (ac && wifi == 0)
        {
            CtrLog_Write(CTR_LOG_GAME, "local: not connected to a Wi-Fi network");
            return false;
        }
    }
    sW.broadcast.s_addr = 0;
    if (SOCU_GetIPInfo(&ip, &mask, &sW.broadcast) != 0 || ip.s_addr == 0 || (ntohl(ip.s_addr) >> 24) == 0
     || (ntohl(ip.s_addr) & 0xFF) == 0)
    {
        CtrLog_Write(CTR_LOG_GAME, "local: no usable Wi-Fi address (%s)", inet_ntoa(ip));
        return false;
    }
    CtrLog_Write(CTR_LOG_GAME, "local: Wi-Fi address %s", inet_ntoa(ip));
    return true;
}

static void WifiStop(void)
{
    if (!sW.socReady)
        return;
    socExit();
    free(sW.socBuffer);
    sW.socBuffer = NULL;
    sW.socReady = false;
}

/* The beacon port, to hear hosts (and, hosting alone, other hosts). */
static bool WifiOpenUdp(void)
{
    struct sockaddr_in addr = {0};
    int yes = 1;

    if (sW.udpFd >= 0)
        return true;
    sW.udpFd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sW.udpFd < 0)
        return false;
    setsockopt(sW.udpFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    setsockopt(sW.udpFd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(WIFI_UDP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sW.udpFd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: beacon port busy (%d)", errno);
        WifiCloseFd(&sW.udpFd);
        return false;
    }
    WifiNonBlocking(sW.udpFd);
    return true;
}

/*
 * The frames' socket. They go by UDP, one datagram a frame, under the acks
 * and resends they already have for local wireless: on the TCP connections
 * (hns444) each small record waited on the other system's delayed ack, a
 * fifth of a second a round trip, and the game's link gave up (hardware,
 * 2026-11-17). The connections stay, for who is in the session.
 */
static bool WifiOpenData(void)
{
    struct sockaddr_in addr = {0};
    int yes = 1;

    if (sW.dataFd >= 0)
        return true;
    sW.dataFd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sW.dataFd < 0)
        return false;
    setsockopt(sW.dataFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(WIFI_DATA_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sW.dataFd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: frame port busy (%d)", errno);
        WifiCloseFd(&sW.dataFd);
        return false;
    }
    WifiNonBlocking(sW.dataFd);
    return true;
}

static void WifiLeave(bool quiet)
{
    if (!sW.socReady)
        return;
    for (int i = 0; i < MAX_NODES; i++)
        WifiCloseFd(&sW.conns[i].fd);
    WifiCloseFd(&sW.listenFd);
    WifiCloseFd(&sW.udpFd);
    WifiCloseFd(&sW.dataFd);
    WifiHoldRadio(false);
    if (sL.inNetwork && !quiet)
        CtrLog_Write(CTR_LOG_GAME, "local: left the Wi-Fi session");
    sL.inNetwork = false;
    sL.hosting = false;
}

/*
 * A whole record in one send. Its header and its data were two: with TCP's
 * usual holding back of a small segment while one before it is unanswered,
 * every record then waited for the other system's delayed ack - a fifth of a
 * second or more a record, frames in bursts seconds apart, and a link that
 * took the other system for gone (hardware, 2026-11-17).
 * False if it could not all be sent: the connection is then no use (what
 * went is half a record), and its owner closes it.
 */
static bool WifiSendRecord(int fd, uint8_t type, uint8_t from, uint8_t to, uint16_t extra,
                           const void *data, uint32_t len)
{
    static uint8_t out[REC_HEADER + UDS_DATAFRAME_MAXSIZE + 64];
    uint32_t total = REC_HEADER + len, done = 0;
    uint32_t start = LocalLink_Milliseconds();

    if (fd < 0 || total > sizeof(out))
        return false;
    out[0] = total & 0xFF;
    out[1] = total >> 8;
    out[2] = type;
    out[3] = from;
    out[4] = to;
    out[5] = 0;
    out[6] = extra & 0xFF;
    out[7] = extra >> 8;
    if (len)
        memcpy(out + REC_HEADER, data, len);
    while (done < total)
    {
        int n = send(fd, out + done, total - done, 0);

        if (n > 0)
        {
            done += (uint32_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && LocalLink_Milliseconds() - start < 3000)
        {
            svcSleepThread(2000000LL);
            continue;
        }
        CtrLog_Write(CTR_LOG_ERROR, "local: Wi-Fi send stopped at %lu of %lu bytes (%d)", (unsigned long)done,
                     (unsigned long)total, errno);
        sW.broken = fd;
        return false;
    }
    sW.bytesOut += total;
    return true;
}

static struct WifiConn *WifiConnOf(uint16_t id)
{
    for (int i = 0; i < MAX_NODES; i++)
        if (sW.conns[i].fd >= 0 && sW.conns[i].id == id)
            return &sW.conns[i];
    return NULL;
}

/* SendFrame's for Wi-Fi (lock held, as there; released over the send). */
static bool WifiSendData(struct in_addr ip, uint8_t from, uint8_t to, const void *frame, uint32_t size)
{
    static uint8_t out[DATA_HEADER + UDS_DATAFRAME_MAXSIZE];
    struct sockaddr_in addr = {0};

    if (sW.dataFd < 0 || size > UDS_DATAFRAME_MAXSIZE)
        return false;
    out[0] = DATA_MAGIC;
    out[1] = from;
    out[2] = to;
    out[3] = 0;
    memcpy(out + DATA_HEADER, frame, size);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(WIFI_DATA_PORT);
    addr.sin_addr = ip;
    if (sendto(sW.dataFd, out, DATA_HEADER + size, 0, (struct sockaddr *)&addr, sizeof(addr)) < 0)
        return false;
    sW.bytesOut += DATA_HEADER + size;
    return true;
}

static bool WifiSendFrame(uint16_t to, uint32_t size)
{
    struct WifiConn *c = sL.hosting ? WifiConnOf(to) : &sW.conns[0];
    struct in_addr ip;
    bool ok;

    if (!c || c->fd < 0)
        return false;
    ip = c->ip;
    LightLock_Unlock(&sL.lock);
    ok = WifiSendData(ip, (uint8_t)sL.myId, (uint8_t)to, sFrame, size);
    LightLock_Lock(&sL.lock);
    sL.stats.framesOut++;
    if (!ok)
        sL.stats.sendFails++;
    return ok;
}

/* The frames that came: ours handled, another client's passed on (host). */
static void WifiReadData(void)
{
    static uint8_t in[DATA_HEADER + UDS_DATAFRAME_MAXSIZE];

    if (sW.dataFd < 0)
        return;
    for (int i = 0; i < 64; i++)
    {
        struct sockaddr_in from;
        socklen_t fromLen = sizeof(from);
        int n = recvfrom(sW.dataFd, in, sizeof(in), 0, (struct sockaddr *)&from, &fromLen);
        struct WifiConn *c = NULL;
        uint8_t sender, to;

        if (n <= 0)
            break;
        sL.stats.pulls++;
        sW.bytesIn += (uint32_t)n;
        if (n < DATA_HEADER + (int)sizeof(struct FrameHeader) || in[0] != DATA_MAGIC)
            continue;
        /* Only from who is in the session: the system at that address. */
        for (int k = 0; k < MAX_NODES && !c; k++)
            if (sW.conns[k].fd >= 0 && sW.conns[k].ip.s_addr == from.sin_addr.s_addr)
                c = &sW.conns[k];
        if (!c)
            continue;
        sender = sL.hosting ? (uint8_t)c->id : in[1];
        to = in[2];
        if (sL.hosting && to != sL.myId)
        {
            struct WifiConn *on = WifiConnOf(to);

            if (on)
                WifiSendData(on->ip, sender, to, in + DATA_HEADER, (uint32_t)n - DATA_HEADER);
            continue;
        }
        sL.stats.framesIn++;
        LightLock_Lock(&sL.lock);
        HandleFrame(sender, in + DATA_HEADER, (size_t)n - DATA_HEADER);
        LightLock_Unlock(&sL.lock);
    }
}

static void WifiBroadcastMembers(void)
{
    for (int i = 0; i < MAX_NODES; i++)
        if (sW.conns[i].fd >= 0)
            WifiSendRecord(sW.conns[i].fd, REC_MEMBERS, 1, (uint8_t)sW.conns[i].id, sL.nodeMask, NULL, 0);
}

/* A client's connection gone (host), or the host's (client). */
static void WifiConnLost(struct WifiConn *c)
{
    uint16_t id = c->id;

    WifiCloseFd(&c->fd);
    c->rxLen = 0;
    if (!sL.hosting)
    {
        CtrLog_Write(CTR_LOG_GAME, "local: the host's connection closed");
        WifiLeave(false);
        EndSession(LOCAL_SESSION_NONE);
        return;
    }
    LightLock_Lock(&sL.lock);
    NodeLeft(id);
    sL.nodeMask &= ~(1u << (id - 1));
    LightLock_Unlock(&sL.lock);
    WifiBroadcastMembers();
}

static void WifiMembers(uint16_t mask)
{
    uint16_t changed;

    LightLock_Lock(&sL.lock);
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
            NodeLeft(id);
    }
    sL.nodeMask = mask;
    LightLock_Unlock(&sL.lock);
}

static struct AppData WifiAppData(uint8_t kind)
{
    struct AppData app = {{0}, PROTOCOL_VERSION, kind, {0, 0}, sL.token, {0}};

    memcpy(app.magic, kMagic, sizeof(kMagic));
    memcpy(app.build, sBuildId, BUILD_ID_SIZE);
    return app;
}

static int WifiCheckApp(const struct AppData *app, uint32_t size, uint8_t kind)
{
    if (size < sizeof(*app) || memcmp(app->magic, kMagic, sizeof(kMagic)) != 0 || app->kind != kind)
        return SESSION_NO;
    if (app->version != PROTOCOL_VERSION || memcmp(app->build, sBuildId, BUILD_ID_SIZE) != 0)
        return SESSION_OTHER;
    return SESSION_YES;
}

/* One record from a connection. */
static void WifiRecord(struct WifiConn *c, const uint8_t *r, uint32_t len)
{
    uint8_t type = r[2], from = r[3], to = r[4];
    uint16_t extra = r[6] | (r[7] << 8);
    const uint8_t *data = r + REC_HEADER;
    uint32_t dataLen = len - REC_HEADER;

    if (type == REC_FRAME)
    {
        if (sL.hosting)
        {
            from = (uint8_t)c->id; /* a client is who its connection says */
            if (to != sL.myId)
            {
                struct WifiConn *on = WifiConnOf(to);

                if (on)
                    WifiSendRecord(on->fd, REC_FRAME, from, to, 0, data, dataLen);
                return;
            }
        }
        sL.stats.framesIn++;
        LightLock_Lock(&sL.lock);
        HandleFrame(from, data, dataLen);
        LightLock_Unlock(&sL.lock);
    }
    else if (type == REC_MEMBERS && !sL.hosting)
    {
        WifiMembers(extra);
    }
}

/* Everything that came on a connection; false if it closed. */
static bool WifiReadConn(struct WifiConn *c)
{
    for (;;)
    {
        int n = recv(c->fd, c->rx + c->rxLen, WIFI_RX - c->rxLen, 0);

        if (n == 0)
            return false;
        if (n < 0)
            return errno == EAGAIN || errno == EWOULDBLOCK;
        sL.stats.pulls++;
        sW.bytesIn += (uint32_t)n;
        c->rxLen += (uint32_t)n;
        while (c->rxLen >= REC_HEADER)
        {
            uint32_t len = c->rx[0] | (c->rx[1] << 8);

            if (len < REC_HEADER || len > WIFI_RX)
                return false;
            if (c->rxLen < len)
                break;
            WifiRecord(c, c->rx, len);
            if (c->fd < 0)
                return true; /* closed meanwhile (the host left) */
            memmove(c->rx, c->rx + len, c->rxLen - len);
            c->rxLen -= len;
        }
        if (c->rxLen == WIFI_RX)
            return false;
    }
}

/* A record of the given type from fd, waiting up to ms: its length, or 0.
 * Exactly that record is read: what follows it (the host's MEMBERS right
 * behind its WELCOME) stays for WifiReadConn. */
static uint32_t WifiAwait(int fd, uint8_t type, uint8_t *out, uint32_t max, uint32_t ms)
{
    uint32_t got = 0, want = REC_HEADER, until = LocalLink_Milliseconds() + ms;

    while ((int32_t)(until - LocalLink_Milliseconds()) > 0 && !SearchCancelled())
    {
        int n = recv(fd, out + got, want - got, 0);

        if (n > 0)
            got += (uint32_t)n;
        else if (n == 0 || (errno != EAGAIN && errno != EWOULDBLOCK))
            return 0;
        else
            svcSleepThread(5000000LL);
        if (got == REC_HEADER && want == REC_HEADER)
        {
            want = out[0] | (out[1] << 8);
            if (want < REC_HEADER || want > max)
                return 0;
        }
        if (got >= REC_HEADER && got == want)
            return out[2] == type ? want : 0;
    }
    return 0;
}

/* Join the session behind a beacon. */
static bool WifiJoin(struct in_addr host, uint16_t port, uint8_t kind)
{
    struct sockaddr_in addr = {0};
    struct AppData app = WifiAppData(kind);
    uint8_t rec[64];
    int fd = socket(AF_INET, SOCK_STREAM, 0), yes = 1;
    uint32_t until = LocalLink_Milliseconds() + WIFI_CONNECT_MS;

    if (fd < 0)
        return false;
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr = host;
    /* Connected first, then told not to wait: asked not to wait while it
     * connected, the service only ever answered "already connecting" until
     * the three seconds were up (hardware, 2026-11-17). */
    (void)until;
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0)
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: connecting to %s failed (%d)", inet_ntoa(host), errno);
        close(fd);
        return false;
    }
    WifiNonBlocking(fd);
    if (setsockopt(fd, SOL_TCP, TCP_NODELAY, &yes, sizeof(yes)) < 0)
        CtrLog_Write(CTR_LOG_GAME, "local: no TCP_NODELAY (%d)", errno);
    if (!WifiSendRecord(fd, REC_HELLO, 0, 1, 0, &app, sizeof(app))
     || WifiAwait(fd, REC_WELCOME, rec, sizeof(rec), WIFI_CONNECT_MS) == 0)
    {
        CtrLog_Write(CTR_LOG_GAME, "local: the session at %s did not take us", inet_ntoa(host));
        close(fd);
        return false;
    }
    sW.conns[0].fd = fd;
    sW.conns[0].id = 1;
    sW.conns[0].ip = host;
    sW.conns[0].rxLen = 0;
    sL.hosting = false;
    sL.inNetwork = true;
    LightLock_Lock(&sL.lock);
    sL.myId = rec[6] | (rec[7] << 8);
    LightLock_Unlock(&sL.lock);
    return true;
}

/* The beacons that came: a session to join, or (hosting alone) to move to. */
static bool WifiHearBeacon(uint8_t kind, struct in_addr *host, uint16_t *port, uint32_t *token, uint8_t *nodes,
                           bool *otherBuild)
{
    struct WifiBeacon b;
    struct sockaddr_in from;
    socklen_t fromLen = sizeof(from);
    int n;

    while ((n = recvfrom(sW.udpFd, &b, sizeof(b), 0, (struct sockaddr *)&from, &fromLen)) > 0)
    {
        int check = WifiCheckApp(&b.app, (uint32_t)n >= sizeof(b) ? sizeof(b.app) : 0, kind);

        fromLen = sizeof(from);
        if (check == SESSION_OTHER && otherBuild)
            *otherBuild = true;
        if (check != SESSION_YES || b.app.token == sL.token || b.nodes >= b.maxNodes)
            continue;
        *host = from.sin_addr;
        *port = b.port;
        *token = b.app.token;
        *nodes = b.nodes;
        return true;
    }
    return false;
}

static bool WifiHost(uint8_t kind)
{
    struct sockaddr_in addr = {0};
    int yes = 1;

    sW.listenFd = socket(AF_INET, SOCK_STREAM, 0);
    if (sW.listenFd < 0)
        return false;
    setsockopt(sW.listenFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(WIFI_TCP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sW.listenFd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(sW.listenFd, 4) < 0)
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: hosting on Wi-Fi failed (%d)", errno);
        WifiCloseFd(&sW.listenFd);
        return false;
    }
    WifiNonBlocking(sW.listenFd);
    sL.hosting = true;
    sL.inNetwork = true;
    sL.kind = kind;
    sW.nextBeaconMs = 0;
    sL.mergeUntilMs = LocalLink_Milliseconds() + MERGE_WINDOW_MS;
    LightLock_Lock(&sL.lock);
    sL.myId = 1;
    LightLock_Unlock(&sL.lock);
    return true;
}

static void WifiStartSession(uint8_t kind)
{
    bool in = false, otherBuild = false;
    uint32_t until;

    WifiLeave(true);
    EndSession(LOCAL_SESSION_SEARCHING);
    if (!WifiStart())
    {
        WifiHoldRadio(false);
        EndSession(LOCAL_SESSION_NO_WIFI);
        return;
    }
    if (!WifiOpenUdp() || !WifiOpenData())
    {
        CtrLog_Write(CTR_LOG_ERROR, "local: no sockets on Wi-Fi (%d)", errno);
        WifiLeave(true);
        EndSession(LOCAL_SESSION_NO_WIFI);
        return;
    }
    CtrLog_Write(CTR_LOG_GAME, "local: looking on Wi-Fi for a session of kind %u", kind);
    until = LocalLink_Milliseconds() + SEARCH_MS + (uint32_t)(rand() % SEARCH_JITTER_MS);
    while (!in && (int32_t)(until - LocalLink_Milliseconds()) > 0)
    {
        struct in_addr host;
        uint16_t port;
        uint32_t token;
        uint8_t nodes;

        if (SearchCancelled())
        {
            WifiLeave(true);
            return;
        }
        if (WifiHearBeacon(kind, &host, &port, &token, &nodes, &otherBuild))
            in = WifiJoin(host, port, kind);
        else
            svcSleepThread(20000000LL);
    }
    if (!in && otherBuild)
    {
        WifiLeave(true);
        EndSession(LOCAL_SESSION_OTHER_BUILD);
        return;
    }
    if (!in && !WifiHost(kind))
    {
        WifiLeave(true);
        EndSession(LOCAL_SESSION_FAILED);
        return;
    }
    LightLock_Lock(&sL.lock);
    sL.kind = kind;
    sL.generation++;
    sL.state = LOCAL_SESSION_IN;
    LightLock_Unlock(&sL.lock);
    if (sL.hosting)
        WifiMembers(1);
    CtrLog_Write(CTR_LOG_GAME, "local: %s a Wi-Fi session as player %u", sL.hosting ? "hosting" : "joined", sL.myId);
}

/* The host: a system asking in. */
static void WifiAccept(void)
{
    struct sockaddr_in from;
    socklen_t fromLen = sizeof(from);
    int fd = accept(sW.listenFd, (struct sockaddr *)&from, &fromLen), yes = 1;
    uint8_t rec[REC_HEADER + sizeof(struct AppData)];
    uint32_t len;
    uint16_t id = 0;
    int slot = -1;

    if (fd < 0)
        return;
    WifiNonBlocking(fd);
    if (setsockopt(fd, SOL_TCP, TCP_NODELAY, &yes, sizeof(yes)) < 0)
        CtrLog_Write(CTR_LOG_GAME, "local: no TCP_NODELAY (%d)", errno);
    len = WifiAwait(fd, REC_HELLO, rec, sizeof(rec), 2000);
    if (len < REC_HEADER + sizeof(struct AppData)
     || WifiCheckApp((const struct AppData *)(rec + REC_HEADER), sizeof(struct AppData), sL.kind) != SESSION_YES)
    {
        CtrLog_Write(CTR_LOG_GAME, "local: %s asked in, but is not this counter's build", inet_ntoa(from.sin_addr));
        WifiSendRecord(fd, REC_REJECT, 1, 0, 0, NULL, 0);
        close(fd);
        return;
    }
    for (uint16_t i = 2; i <= MAX_NODES && !id; i++)
        if (!(sL.nodeMask & (1u << (i - 1))))
            id = i;
    for (int i = 0; i < MAX_NODES && slot < 0; i++)
        if (sW.conns[i].fd < 0)
            slot = i;
    if (!id || slot < 0)
    {
        WifiSendRecord(fd, REC_REJECT, 1, 0, 0, NULL, 0);
        close(fd);
        return;
    }
    sW.conns[slot].fd = fd;
    sW.conns[slot].id = id;
    sW.conns[slot].ip = from.sin_addr;
    sW.conns[slot].rxLen = 0;
    WifiSendRecord(fd, REC_WELCOME, 1, (uint8_t)id, id, NULL, 0);
    CtrLog_Write(CTR_LOG_GAME, "local: %s came in as player %u", inet_ntoa(from.sin_addr), id);
    WifiMembers(sL.nodeMask | (1u << (id - 1)));
    WifiBroadcastMembers();
}

static void WifiBeacon(uint32_t now)
{
    struct WifiBeacon b;
    struct sockaddr_in to = {0};
    uint8_t nodes = 0;

    if ((int32_t)(now - sW.nextBeaconMs) < 0 || sW.udpFd < 0)
        return;
    sW.nextBeaconMs = now + WIFI_BEACON_MS;
    for (uint16_t id = 1; id <= MAX_NODES; id++)
        nodes += (sL.nodeMask >> (id - 1)) & 1;
    b.app = WifiAppData(sL.kind);
    b.port = WIFI_TCP_PORT;
    b.nodes = nodes;
    b.maxNodes = MAX_NODES;
    to.sin_family = AF_INET;
    to.sin_port = htons(WIFI_UDP_PORT);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    sendto(sW.udpFd, &b, sizeof(b), 0, (struct sockaddr *)&to, sizeof(to));
    if (sW.broadcast.s_addr && sW.broadcast.s_addr != htonl(INADDR_BROADCAST))
    {
        to.sin_addr = sW.broadcast;
        sendto(sW.udpFd, &b, sizeof(b), 0, (struct sockaddr *)&to, sizeof(to));
    }
}

/* The thread's pass, in a Wi-Fi session: in place of UpdateNodes, MergeAlone
 * and ReadFrames. */
static void WifiPoll(uint32_t now)
{
    WifiReadData();
    /* The rest seldom: each look is a call to the socket service, and a
     * dozen of them a pass made an Old 3DS's passes twice as long. */
    if ((int32_t)(now - sW.nextSlowMs) < 0)
        return;
    sW.nextSlowMs = now + WIFI_SLOW_MS;
    if (sL.hosting)
    {
        bool alone = sL.nodeMask == 1;

        WifiAccept();
        WifiBeacon(now);
        /* Two who looked together both host: the one with the higher token
         * moves to the other's session. */
        if (alone && (int32_t)(sL.mergeUntilMs - now) > 0)
        {
            struct in_addr host;
            uint16_t port;
            uint32_t token;
            uint8_t nodes;

            if (WifiHearBeacon(sL.kind, &host, &port, &token, &nodes, NULL) && (nodes > 1 || token < sL.token))
            {
                uint8_t kind = sL.kind;

                CtrLog_Write(CTR_LOG_GAME, "local: another Wi-Fi session of this counter, moving to it");
                WifiCloseFd(&sW.listenFd);
                sL.hosting = false;
                sL.inNetwork = false;
                /* Nobody was in ours but us: put away without a word (as
                 * player 1 we would be told that player 1 left). */
                LightLock_Lock(&sL.lock);
                memset(sL.nodes, 0, sizeof(sL.nodes));
                sL.nodeMask = 0;
                sL.myId = 0;
                sL.generation++; /* the adapter starts again in the new session */
                LightLock_Unlock(&sL.lock);
                if (WifiJoin(host, port, kind))
                {
                    WifiCloseFd(&sW.udpFd);
                    CtrLog_Write(CTR_LOG_GAME, "local: joined a Wi-Fi session as player %u", sL.myId);
                    return;
                }
                if (!WifiHost(kind))
                {
                    WifiLeave(true);
                    EndSession(LOCAL_SESSION_NONE);
                    return;
                }
                WifiMembers(1);
            }
        }
        else if (!alone && sW.udpFd >= 0)
        {
            /* Drained so old beacons do not pile up. */
            uint8_t junk[sizeof(struct WifiBeacon)];

            while (recv(sW.udpFd, junk, sizeof(junk), 0) > 0)
                ;
        }
    }
    else if (sW.udpFd >= 0)
    {
        WifiCloseFd(&sW.udpFd);
    }
    for (int i = 0; i < MAX_NODES; i++)
    {
        struct WifiConn *c = &sW.conns[i];

        if (c->fd >= 0 && (c->fd == sW.broken || !WifiReadConn(c)) && c->fd >= 0)
        {
            sW.broken = -1;
            WifiConnLost(c);
            if (!sL.inNetwork)
                return;
        }
    }
}

/* A silent client, sent away (DropSilent). */
static void WifiEject(uint16_t id)
{
    struct WifiConn *c = WifiConnOf(id);

    if (c)
        WifiCloseFd(&c->fd);
}
