/*
 * The local link's message stream (src/3ds_local_stream.inc) against a radio
 * that loses frames the way the hardware's did, with the Wireless Adapter's
 * traffic on it: a host's frame every game frame for as long as it is no
 * more than MAX_IN_FLIGHT ahead of what the child has read, and the child's
 * answer to each.
 *
 * Two things are checked. That every message arrives once and in order
 * whatever is lost, repeated or late. And that the link keeps its pace on
 * radios as bad as the one measured between an Old 3DS XL and a New 3DS XL
 * (2026-11-18), where the stream this one replaced stopped dead; that one is
 * here too (OldBuild, OldReceive), to show the test's radio is as unkind as
 * the real one was.
 */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define STREAM_VERSION 2
#include "../src/3ds_local_stream.inc"

/* ---- A radio ------------------------------------------------------------ */

#define AIR 4096
#define FRAME_BYTES 1500

struct Radio
{
    /* Chance that a frame of `size` bytes arrives: good^((size + 36) / 100),
     * so a longer frame is lost more often, and none over `cliff` bytes
     * arrive at all (0: no such limit). */
    double good[2]; /* [0]: A to B, [1]: B to A */
    unsigned cliff;
    double repeat;  /* chance a frame arrives twice */
    unsigned maxDelay; /* a frame takes 1 ms and up to this much more */
    unsigned road;     /* and this long on top, every one */
};

struct InAir
{
    bool used;
    int to;
    uint32_t at;
    uint32_t size;
    uint8_t data[FRAME_BYTES];
};

static struct InAir sAir[AIR];
static unsigned long sFramesSent[2], sFramesLost[2], sBytesSent[2];

static double Rand01(void)
{
    return (double)rand() / ((double)RAND_MAX + 1.0);
}

static void RadioSend(const struct Radio *r, int from, const uint8_t *frame, uint32_t size, uint32_t now)
{
    double p = pow(r->good[from], ((double)size + 36.0) / 100.0);
    int copies;

    sFramesSent[from]++;
    sBytesSent[from] += size;
    if ((r->cliff && size > r->cliff) || Rand01() >= p)
    {
        sFramesLost[from]++;
        return;
    }
    copies = Rand01() < r->repeat ? 2 : 1;
    for (int c = 0; c < copies; c++)
        for (unsigned i = 0; i < AIR; i++)
            if (!sAir[i].used)
            {
                sAir[i].used = true;
                sAir[i].to = !from;
                sAir[i].at = now + 1 + r->road + (r->maxDelay ? (uint32_t)(rand() % (int)r->maxDelay) : 0);
                sAir[i].size = size;
                memcpy(sAir[i].data, frame, size);
                break;
            }
}

/* ---- The stream that was replaced --------------------------------------- */

struct OldMessage
{
    uint16_t seq;
    uint16_t len;
    uint32_t sentMs;
    uint8_t data[MSG_MAX];
};

struct OldStream
{
    struct OldMessage out[OUT_QUEUE];
    uint16_t outHead, outCount, nextSeq, expect;
    bool ackDue;
    uint32_t ackDueMs;
};

struct OldHeader
{
    uint8_t magic, version;
    uint16_t ack, bodyLen, reserved;
};

static bool OldQueue(struct OldStream *s, const void *data, uint32_t len)
{
    struct OldMessage *m;

    if (s->outCount == OUT_QUEUE)
        return false;
    m = &s->out[(s->outHead + s->outCount++) % OUT_QUEUE];
    m->seq = s->nextSeq++;
    m->len = (uint16_t)len;
    m->sentMs = 0;
    memcpy(m->data, data, len);
    return true;
}

/* 3ds_local.c FlushNode as it was at hns453. */
static void OldFlush(struct OldStream *s, const struct Radio *r, int from, uint32_t now)
{
    static uint8_t frame[FRAME_BYTES];
    bool resend = s->outCount && s->out[s->outHead].sentMs && now - s->out[s->outHead].sentMs >= 60;
    uint16_t i = 0;
    int frames = 0;

    while (frames < 4)
    {
        struct OldHeader *h = (struct OldHeader *)frame;
        uint32_t body = 0;
        uint8_t *p = frame + sizeof(*h);

        for (; i < s->outCount; i++)
        {
            struct OldMessage *m = &s->out[(s->outHead + i) % OUT_QUEUE];

            if (m->sentMs && !resend)
                continue;
            if (body + MSG_HEADER + m->len > 1400)
                break;
            p[0] = m->seq & 0xFF;
            p[1] = m->seq >> 8;
            p[2] = 1;
            p[3] = 0;
            p[4] = m->len & 0xFF;
            p[5] = m->len >> 8;
            memcpy(p + MSG_HEADER, m->data, m->len);
            p += MSG_HEADER + m->len;
            body += MSG_HEADER + m->len;
            m->sentMs = now;
        }
        if (body == 0 && !(s->ackDue && now - s->ackDueMs >= 12))
            break;
        h->magic = FRAME_MAGIC;
        h->version = 1;
        h->ack = s->expect;
        h->bodyLen = (uint16_t)body;
        h->reserved = 0;
        RadioSend(r, from, frame, (sizeof(*h) + body + 3) & ~3u, now);
        s->ackDue = false;
        frames++;
        if (i >= s->outCount)
            break;
    }
}

static void OldReceive(struct OldStream *s, const uint8_t *frame, uint32_t size, uint32_t now, StreamDeliver deliver,
                       void *ctx)
{
    const struct OldHeader *h = (const struct OldHeader *)frame;
    uint32_t pos = sizeof(*h), end = sizeof(*h) + h->bodyLen;

    (void)size;
    while (s->outCount && SeqBefore(s->out[s->outHead].seq, h->ack))
    {
        s->outHead = (s->outHead + 1) % OUT_QUEUE;
        s->outCount--;
    }
    while (pos + MSG_HEADER <= end)
    {
        uint16_t seq = frame[pos] | (frame[pos + 1] << 8);
        uint16_t len = frame[pos + 4] | (frame[pos + 5] << 8);

        pos += MSG_HEADER;
        if (!s->ackDue)
            s->ackDueMs = now;
        s->ackDue = true;
        if (seq == s->expect)
        {
            s->expect++;
            deliver(ctx, 1, frame + pos, len);
        }
        pos += len;
    }
}

/* ---- The adapter's traffic ---------------------------------------------- */

#define MAX_IN_FLIGHT 10
#define HOST_BYTES 90  /* a host's frame of link data, with the adapter's header */
#define CHILD_BYTES 36 /* a child's */
#define GAME_FRAME_MS 17

struct End
{
    struct Stream s;
    struct OldStream old;
    uint32_t made;      /* messages queued */
    uint32_t got;       /* messages delivered, each checked to be the next */
    uint32_t taken;     /* host: how many of its frames the child has read */
    uint32_t waiting;   /* child: host frames delivered and not yet read */
    uint32_t passEvery; /* the thread comes round this often */
    bool full;          /* a message would not go into the queue: the session is lost */
    unsigned long resent;
    uint32_t worstWaitMs, sentAt[65536];
};

static struct End sEnd[2]; /* [0]: A, the host; [1]: B, the child */
static bool sOldStream;

static bool Deliver(void *ctx, uint8_t type, const uint8_t *data, uint16_t len)
{
    struct End *e = ctx;
    uint32_t number;

    assert(type == 1 && len >= 8);
    memcpy(&number, data, 4);
    /* Each once, and in order. */
    assert(number == e->got);
    e->got++;
    if (e == &sEnd[0])
        memcpy(&sEnd[0].taken, data + 4, 4);
    else
        e->waiting++;
    return true;
}

static void Queue(struct End *e, uint32_t len, uint32_t extra, uint32_t now)
{
    uint8_t msg[MSG_MAX] = {0};
    bool ok;

    memcpy(msg, &e->made, 4);
    memcpy(msg + 4, &extra, 4);
    for (uint32_t i = 8; i < len; i++)
        msg[i] = (uint8_t)(e->made * 7 + i);
    ok = sOldStream ? OldQueue(&e->old, msg, len) : StreamQueue(&e->s, 1, msg, len);
    if (!ok)
    {
        e->full = true;
        return;
    }
    e->sentAt[e->made & 0xFFFF] = now;
    e->made++;
}

/* 3ds_local.c FlushNode. */
static void Flush(struct End *e, const struct Radio *r, int from, uint32_t now, uint32_t ackDelayMs, uint32_t bodyCap,
                  int framesAPass)
{
    static uint8_t frame[FRAME_BYTES];
    uint32_t resendMs = StreamResendMs(&e->s, 16, 100, 2);

    StreamDeliverReady(&e->s, Deliver, e);
    for (int frames = 0; frames < framesAPass; frames++)
    {
        uint32_t body = StreamBuild(&e->s, frame, now, resendMs, bodyCap, &e->resent);

        if (body == 0 && !(e->s.ackDue && now - e->s.ackDueMs >= ackDelayMs))
            break;
        RadioSend(r, from, frame, StreamHeader(&e->s, frame, body, now), now);
        StreamSent(&e->s, now);
    }
}

struct Result
{
    uint32_t exchanges; /* host frames answered */
    bool lost;          /* a queue filled */
    double lossAB, lossBA;
    double bytesPerFrame;
    unsigned long resent;
};

/* `paced`: the host holds its frame back while the child is MAX_IN_FLIGHT
 * behind (as the adapter does in every phase of a link since hns454; before,
 * not while a link was being set up). */
static struct Result Run(const struct Radio *r, bool oldStream, bool paced, uint32_t seconds, uint32_t childPassMs,
                         unsigned seed)
{
    struct Result res = {0};
    uint32_t end = 1000 + seconds * 1000;

    srand(seed);
    memset(sEnd, 0, sizeof(sEnd));
    memset(sAir, 0, sizeof(sAir));
    memset(sFramesSent, 0, sizeof(sFramesSent));
    memset(sFramesLost, 0, sizeof(sFramesLost));
    memset(sBytesSent, 0, sizeof(sBytesSent));
    sOldStream = oldStream;
    sEnd[0].passEvery = 8;
    sEnd[1].passEvery = childPassMs;

    for (uint32_t now = 1000; now < end && !sEnd[0].full && !sEnd[1].full; now++)
    {
        for (unsigned i = 0; i < AIR; i++)
            if (sAir[i].used && sAir[i].at <= now)
            {
                struct End *e = &sEnd[sAir[i].to];

                sAir[i].used = false;
                if (oldStream)
                    OldReceive(&e->old, sAir[i].data, sAir[i].size, now, Deliver, e);
                else
                    assert(StreamReceive(&e->s, sAir[i].data, sAir[i].size, now, Deliver, e));
            }
        if (now % GAME_FRAME_MS == 0)
        {
            /* The host's game frame: its next frame of link data, unless
             * the child is too far behind. */
            if (!paced || sEnd[0].made - sEnd[0].taken <= MAX_IN_FLIGHT)
                Queue(&sEnd[0], HOST_BYTES, 0, now);
            /* The child's: one of the host's frames read, and answered. */
            if (sEnd[1].waiting)
            {
                sEnd[1].waiting--;
                Queue(&sEnd[1], CHILD_BYTES, sEnd[1].made + 1, now);
            }
        }
        for (int i = 0; i < 2; i++)
            if (now % sEnd[i].passEvery == (uint32_t)i)
            {
                if (oldStream)
                    OldFlush(&sEnd[i].old, r, i, now);
                else
                    Flush(&sEnd[i], r, i, now, 12, 128, 2);
            }
    }
    res.exchanges = sEnd[0].got;
    res.lost = sEnd[0].full || sEnd[1].full;
    res.lossAB = sFramesSent[0] ? 100.0 * sFramesLost[0] / sFramesSent[0] : 0;
    res.lossBA = sFramesSent[1] ? 100.0 * sFramesLost[1] / sFramesSent[1] : 0;
    res.bytesPerFrame = sFramesSent[0] + sFramesSent[1]
                      ? (double)(sBytesSent[0] + sBytesSent[1]) / (sFramesSent[0] + sFramesSent[1]) : 0;
    res.resent = sEnd[0].resent + sEnd[1].resent;
    return res;
}

/* ---- Messages of every size, lost, repeated and late -------------------- */

static uint32_t sPlainGot;
static bool sPlainBusy;

static bool PlainDeliver(void *ctx, uint8_t type, const uint8_t *data, uint16_t len)
{
    uint32_t number;

    (void)ctx;
    /* The receiver may refuse (the game's events are full): the message
     * waits and is offered again. */
    if (sPlainBusy)
        return false;
    assert(len >= 4);
    memcpy(&number, data, 4);
    assert(number == sPlainGot);
    assert(type == (uint8_t)(number % 5 + 1));
    assert(len == 4 + number % (MSG_MAX - 3));
    for (uint16_t i = 4; i < len; i++)
        assert(data[i] == (uint8_t)(number + i));
    sPlainGot++;
    return true;
}

static void EveryMessageOnceInOrder(void)
{
    static struct Stream a, b;
    static uint8_t frame[FRAME_BYTES];
    const struct Radio radio = {{0.6, 0.5}, 0, 0.2, 40, 0};
    uint32_t made = 0;
    const uint32_t total = 70000; /* past where the sequence numbers wrap */

    srand(7);
    memset(sAir, 0, sizeof(sAir));
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    sPlainGot = 0;
    for (uint32_t now = 1; sPlainGot < total; now++)
    {
        assert(now < 40000000);
        sPlainBusy = (now / 500) % 7 == 3;
        for (unsigned i = 0; i < AIR; i++)
            if (sAir[i].used && sAir[i].at <= now)
            {
                sAir[i].used = false;
                assert(StreamReceive(sAir[i].to ? &b : &a, sAir[i].data, sAir[i].size, now, PlainDeliver, NULL));
            }
        while (made < total && a.outCount < OUT_QUEUE && rand() % 3 == 0)
        {
            uint8_t msg[MSG_MAX];
            uint32_t len = 4 + made % (MSG_MAX - 3);

            memcpy(msg, &made, 4);
            for (uint32_t i = 4; i < len; i++)
                msg[i] = (uint8_t)(made + i);
            assert(StreamQueue(&a, (uint8_t)(made % 5 + 1), msg, len));
            made++;
        }
        if (now % 8 == 0)
            for (int end = 0; end < 2; end++)
            {
                struct Stream *s = end ? &b : &a;

                StreamDeliverReady(s, PlainDeliver, NULL);
                for (int frames = 0; frames < 2; frames++)
                {
                    uint32_t body = StreamBuild(s, frame, now, StreamResendMs(s, 16, 100, 2), 128, NULL);

                    assert(body <= 128 || body <= MSG_HEADER + MSG_MAX);
                    if (body == 0 && !(s->ackDue && now - s->ackDueMs >= 12))
                        break;
                    /* Now and then the radio refuses the frame. */
                    if (rand() % 23 == 0)
                    {
                        StreamUnsent(s, now, 40, 8);
                        break;
                    }
                    RadioSend(&radio, end, frame, StreamHeader(s, frame, body, now), now);
                    StreamSent(s, now);
                }
            }
    }
    assert(a.outCount == 0 || made == total);
    /* Not ours: left alone. */
    memset(frame, 0, sizeof(frame));
    assert(!StreamReceive(&a, frame, 64, 1, PlainDeliver, NULL));
    assert(!StreamReceive(&a, frame, 3, 1, PlainDeliver, NULL));
    printf("every message once and in order: %lu of them over a radio losing half its frames\n", (unsigned long)sPlainGot);
}

int main(void)
{
    static const struct
    {
        const char *name;
        struct Radio radio;
        uint32_t childPassMs;
        uint32_t least; /* exchanges the new stream must manage in 30 s */
    } cases[] = {
        /* 1790 a perfect link's 30 s (one a game frame). */
        {"a clean radio", {{0.999, 0.999}, 0, 0, 3, 0}, 8, 1700},
        /* hns448's good session: a frame in seven lost one way. */
        {"a few frames lost", {{0.97, 0.86}, 0, 0, 3, 0}, 12, 1650},
        /* hns453: probes heard 92% and 92%, 100% and 77%; frames past a
         * few hundred bytes not at all. */
        {"hns453: long frames never arrive", {{0.92, 0.80}, 400, 0, 3, 0}, 16, 1550},
        {"hns453, by length alone", {{0.80, 0.70}, 0, 0, 3, 0}, 16, 1400},
        /* hns446, the Old 3DS XL hosting: more than half lost one way. */
        {"half of all frames lost", {{0.55, 0.60}, 0, 0, 4, 0}, 16, 900},
        {"two in three lost", {{0.40, 0.45}, 0, 0, 4, 0}, 20, 400},
    };
    bool oldStopped = false;

    EveryMessageOnceInOrder();
    /* A slow road with nothing lost (the home network's, tens of ms each
     * way): the wait for an ack grows to it, and little is sent twice. */
    {
        const struct Radio slow = {{0.9999, 0.9999}, 0, 0, 12, 30};
        struct Result res = Run(&slow, false, true, 30, 8, 3);

        assert(!res.lost && res.exchanges >= 1600);
        assert(res.resent < 600);
        printf("a slow road, nothing lost: %lu exchanges, %lu messages sent again\n", (unsigned long)res.exchanges,
               res.resent);
    }
    printf("\n%-34s | %-30s | %s\n", "30 s of link, 1790 at best", "the stream replaced", "this one");
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
    {
        struct Result worst = {0}, old = {0};

        for (unsigned seed = 1; seed <= 5; seed++)
        {
            struct Result now = Run(&cases[i].radio, false, true, 30, cases[i].childPassMs, seed);

            /* Never a session lost, and never slower than the case allows. */
            assert(!now.lost);
            assert(now.exchanges >= cases[i].least);
            if (seed == 1 || now.exchanges < worst.exchanges)
                worst = now;
        }
        old = Run(&cases[i].radio, true, true, 30, cases[i].childPassMs, 1);
        if (old.lost || old.exchanges < 300)
            oldStopped = true;
        printf("%-34s | %4lu %-8s %4.0f B a frame   | %4lu (lost %2.0f%%/%2.0f%%, %3.0f B a frame, %lu sent again)\n",
               cases[i].name, (unsigned long)old.exchanges, old.lost ? "(lost)" : "", old.bytesPerFrame,
               (unsigned long)worst.exchanges, worst.lossAB, worst.lossBA, worst.bytesPerFrame, worst.resent);
    }
    /* The test's radio is as bad as the real one: the old stream fails on it. */
    assert(oldStopped);
    /* A link being set up, as it was: the host's frame every game frame
     * whether the child answered or not. On hns453's radio the queue to the
     * child filled and the session was left ("queue to 1 full", two seconds
     * after the Old 3DS XL joined). */
    {
        struct Result was = Run(&cases[2].radio, true, false, 30, cases[2].childPassMs, 1);

        assert(was.lost);
        printf("\na link being set up, unpaced, on hns453's radio with the stream replaced: session lost after %lu exchanges\n",
               (unsigned long)was.exchanges);
    }
    puts("\nlocal stream: ok");
    return 0;
}
