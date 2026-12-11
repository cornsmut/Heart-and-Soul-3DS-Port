/*
 * One system's messages to another, and the other's back: each delivered
 * once and in order, over frames any of which may be lost.
 *
 * Plain C with nothing of the 3DS in it, so the same code runs in a test on
 * the build machine (3ds_port/tests/local_stream_test.c) against a radio
 * that loses what the hardware's did. Included by 3ds_local.c, which defines
 * STREAM_VERSION first.
 *
 * What the hardware showed (an Old 3DS XL and a New 3DS XL, 2026-11-18):
 * between those two a short frame got through eight or nine times in ten
 * and a long one almost never. The stream this replaces sent again, when an
 * ack was late, everything not yet acknowledged in one frame of up to 1400
 * bytes; one late ack made the next frame long, the long frame was lost,
 * the one after it was longer, and from then on nothing arrived at all:
 * 142 frames sent in ten seconds and none received, with the probes'
 * 8-byte frames heard 100% a moment before. Hence:
 *
 *  - Frames are short: no more of them than fits `bodyCap` (a couple of
 *    hundred bytes), however much is waiting.
 *  - A message that arrives ahead of one that was lost is kept (IN_WINDOW of
 *    them) and reported in the frame header's `sack` bits, so only what was
 *    actually lost is sent again, each message on its own clock.
 *  - No more than IN_WINDOW messages past the oldest unacknowledged one are
 *    ever in the air: the receiver has room for exactly those.
 *  - How long a message waits for its ack before it goes again follows how
 *    long answers have been taking (StreamAnswerTook): as soon as a loss can
 *    be told from a slow answer, and no sooner, whatever the systems and
 *    the radio between them.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define MSG_MAX 168   /* the largest message: an advert, or 160 bytes of data */
#define MSG_HEADER 6  /* u16 seq, u8 type, u8 0, u16 len */
#define OUT_QUEUE 128 /* messages to one system not yet acknowledged */
#define IN_WINDOW 32  /* messages past the next expected one that are kept */

/* A frame: this header, then messages (MSG_HEADER, data), then zeros up to a
 * multiple of 4 bytes (Azahar loses frames of some sizes, and later ones
 * behind them; padded, they all arrive). */
struct FrameHeader
{
    uint8_t magic; /* FRAME_MAGIC */
    uint8_t version;
    uint16_t ack;     /* the next message we expect from the receiver */
    uint16_t bodyLen;
    uint16_t clock;   /* the sender's clock as it went, in ms */
    uint32_t sack;    /* bit k: message ack + 1 + k is here already */
    uint16_t echo;    /* FRAME_ECHO: the clock of the frame of the receiver's this answers */
    uint16_t flags;
};
#define FRAME_MAGIC 0xE3
#define FRAME_ECHO 1

struct OutMessage
{
    uint16_t seq;
    uint8_t type;
    bool sacked;      /* the receiver has it, though not all before it */
    bool inFrame;     /* in the frame last built */
    uint16_t len;
    uint32_t sentMs;  /* last sent; 0: not sent yet */
    uint32_t firstMs; /* when it was first sent */
    uint8_t data[MSG_MAX];
};

struct InMessage
{
    bool have;
    uint8_t type;
    uint16_t len;
    uint8_t data[MSG_MAX];
};

struct Stream
{
    /* Messages to the other system: the oldest unacknowledged first. */
    struct OutMessage out[OUT_QUEUE];
    uint16_t outHead, outCount;
    uint16_t nextSeq;
    /* Messages from it: `expect` is the next to deliver, in[seq % IN_WINDOW]
     * holds the ones that came ahead of it. */
    struct InMessage in[IN_WINDOW];
    uint16_t expect;
    bool ackDue;
    uint32_t ackDueMs;  /* since when */
    uint32_t lastOutMs; /* a frame last went to it */
    /* The clock of the first frame of its messages we have not answered yet,
     * for the answer to carry back. */
    bool echoDue;
    uint16_t echoClock;
    /* How long its answers take, in 1/8 ms (StreamAnswerTook). 0: none
     * measured yet. */
    uint32_t answerMs8;
};

/* The receiver's side of a message: false if it cannot be taken now (it is
 * then kept, unacknowledged, and offered again). */
typedef bool (*StreamDeliver)(void *ctx, uint8_t type, const uint8_t *data, uint16_t len);

static bool SeqBefore(uint16_t a, uint16_t b)
{
    return (int16_t)(a - b) < 0;
}

/* False if the queue is full: the other system stopped answering. */
static bool StreamQueue(struct Stream *s, uint8_t type, const void *data, uint32_t len)
{
    struct OutMessage *m;

    if (s->outCount == OUT_QUEUE)
        return false;
    if (len > MSG_MAX)
        len = MSG_MAX;
    m = &s->out[(s->outHead + s->outCount++) % OUT_QUEUE];
    m->seq = s->nextSeq++;
    m->type = type;
    m->sacked = false;
    m->inFrame = false;
    m->len = (uint16_t)len;
    m->sentMs = 0;
    m->firstMs = 0;
    if (len)
        memcpy(m->data, data, len);
    return true;
}

/*
 * An answer came to a frame of ours: how long it took, from the frame's own
 * clock carried back (so it is that frame's answer and no other's, whatever
 * was lost or sent twice meanwhile). What is kept is how long answers take
 * at their slowest: it rises to a slower one quickly and comes down slowly.
 * A message waits that long before it goes again - as soon as its loss can
 * be told from a slow answer, and no sooner. (Timed by the acks of the
 * messages themselves, the wait either tripled on a radio losing half its
 * frames, since a lost ack looks like a slow one, or sent everything twice
 * on a slow road: tests/local_stream_test.c.)
 */
static void StreamAnswerTook(struct Stream *s, uint16_t took)
{
    uint32_t took8 = (uint32_t)took * 8;

    if (took > 2000)
        return; /* not a time: a clock from another session */
    if (!took8)
        took8 = 1;
    if (!s->answerMs8)
        s->answerMs8 = took8;
    else if (took8 > s->answerMs8)
        s->answerMs8 += (took8 - s->answerMs8 + 3) / 4;
    else
        s->answerMs8 -= (s->answerMs8 - took8) / 32;
}

/* How long a message waits for its ack before it goes again: as long as
 * answers take, and `slack`; within `least` and `most`. */
static uint32_t StreamResendMs(const struct Stream *s, uint32_t least, uint32_t most, uint32_t slack)
{
    uint32_t ms = s->answerMs8 ? (s->answerMs8 + 7) / 8 + slack : (least + most) / 2;

    return ms < least ? least : ms > most ? most : ms;
}

/*
 * The messages of the next frame, written after where its header goes:
 * those not sent yet and those sent `resendMs` ago and still not reported
 * received, the oldest first, as many as fit in `bodyCap` bytes (one
 * always fits). Returns the body's length, 0 if nothing is due. *resent
 * counts the ones that went before.
 */
static uint32_t StreamBuild(struct Stream *s, uint8_t *frame, uint32_t now, uint32_t resendMs, uint32_t bodyCap,
                            unsigned long *resent)
{
    uint8_t *p = frame + sizeof(struct FrameHeader);
    uint32_t body = 0;
    uint16_t limit = s->outCount < IN_WINDOW ? s->outCount : IN_WINDOW;

    for (uint16_t i = 0; i < s->outCount; i++)
        s->out[(s->outHead + i) % OUT_QUEUE].inFrame = false;
    for (uint16_t i = 0; i < limit; i++)
    {
        struct OutMessage *m = &s->out[(s->outHead + i) % OUT_QUEUE];

        if (m->sacked || (m->sentMs && now - m->sentMs < resendMs))
            continue;
        /* Room first: one that does not fit goes in the next frame, and a
         * shorter one behind it may still go in this one. */
        if (body && body + MSG_HEADER + m->len > bodyCap)
            continue;
        if (m->sentMs)
        {
            if (resent)
                (*resent)++;
        }
        else
        {
            m->firstMs = now;
        }
        p[0] = m->seq & 0xFF;
        p[1] = m->seq >> 8;
        p[2] = m->type;
        p[3] = 0;
        p[4] = m->len & 0xFF;
        p[5] = m->len >> 8;
        memcpy(p + MSG_HEADER, m->data, m->len);
        p += MSG_HEADER + m->len;
        body += MSG_HEADER + m->len;
        m->sentMs = now;
        m->inFrame = true;
    }
    return body;
}

/* The frame's header, with what we have of the other system's messages as
 * of now, and its padding. Returns the frame's size. */
static uint32_t StreamHeader(const struct Stream *s, uint8_t *frame, uint32_t bodyLen, uint32_t now)
{
    struct FrameHeader *h = (struct FrameHeader *)frame;
    uint32_t size = (sizeof(*h) + bodyLen + 3) & ~3u;
    uint32_t sack = 0;

    for (unsigned k = 0; k + 1 < IN_WINDOW; k++)
        if (s->in[(uint16_t)(s->expect + 1 + k) % IN_WINDOW].have)
            sack |= 1u << k;
    h->magic = FRAME_MAGIC;
    h->version = STREAM_VERSION;
    h->ack = s->expect;
    h->bodyLen = (uint16_t)bodyLen;
    h->clock = (uint16_t)now;
    h->sack = sack;
    h->echo = s->echoDue ? s->echoClock : 0;
    h->flags = s->echoDue ? FRAME_ECHO : 0;
    memset(frame + sizeof(*h) + bodyLen, 0, size - sizeof(*h) - bodyLen);
    return size;
}

/* The frame went out: the other system has its answer. */
static void StreamSent(struct Stream *s, uint32_t now)
{
    s->ackDue = false;
    s->echoDue = false;
    s->lastOutMs = now;
}

/* The frame last built did not go out (the radio would not take it): its
 * messages are due again in `retryMs`, not after the wait for an ack that
 * cannot come. */
static void StreamUnsent(struct Stream *s, uint32_t now, uint32_t resendMs, uint32_t retryMs)
{
    for (uint16_t i = 0; i < s->outCount; i++)
    {
        struct OutMessage *m = &s->out[(s->outHead + i) % OUT_QUEUE];

        if (m->inFrame)
        {
            m->sentMs = now - (resendMs - retryMs);
            if (m->sentMs == 0)
                m->sentMs = 1;
            m->inFrame = false;
        }
    }
}

/* The messages that are next in order go to the receiver, for as long as it
 * takes them. */
static void StreamDeliverReady(struct Stream *s, StreamDeliver deliver, void *ctx)
{
    for (;;)
    {
        struct InMessage *in = &s->in[s->expect % IN_WINDOW];

        if (!in->have || !deliver(ctx, in->type, in->data, in->len))
            break;
        in->have = false;
        s->expect++;
    }
}

/* One of our frames, whole? */
static bool StreamIsFrame(const uint8_t *frame, uint32_t size)
{
    struct FrameHeader h;

    if (size < sizeof(h))
        return false;
    memcpy(&h, frame, sizeof(h));
    return h.magic == FRAME_MAGIC && h.version == STREAM_VERSION && sizeof(h) + h.bodyLen <= size;
}

/* A frame from the other system. False if it is not one of ours. */
static bool StreamReceive(struct Stream *s, const uint8_t *frame, uint32_t size, uint32_t now, StreamDeliver deliver,
                          void *ctx)
{
    struct FrameHeader h;
    uint32_t pos, end;

    if (!StreamIsFrame(frame, size))
        return false;
    memcpy(&h, frame, sizeof(h));

    /* What it has of ours: everything before `ack`, and the ones past it
     * that its sack bits name. */
    if (h.flags & FRAME_ECHO)
        StreamAnswerTook(s, (uint16_t)((uint16_t)now - h.echo));
    /* (An ack of messages never sent is no ack of ours: a frame meant for
     * another time, and its messages no better.) */
    if (SeqBefore(s->nextSeq, h.ack))
        return true;
    while (s->outCount && SeqBefore(s->out[s->outHead].seq, h.ack))
    {
        s->outHead = (s->outHead + 1) % OUT_QUEUE;
        s->outCount--;
    }
    for (unsigned k = 0; k + 1 < IN_WINDOW; k++)
    {
        uint16_t at;

        if (!(h.sack & (1u << k)) || !s->outCount)
            continue;
        /* An old frame's bits count from an old ack: still true. */
        at = (uint16_t)(h.ack + 1 + k) - s->out[s->outHead].seq;
        if (at < s->outCount)
            s->out[(s->outHead + at) % OUT_QUEUE].sacked = true;
    }

    pos = sizeof(h);
    end = sizeof(h) + h.bodyLen;
    while (pos + MSG_HEADER <= end)
    {
        uint16_t seq = frame[pos] | (frame[pos + 1] << 8);
        uint8_t type = frame[pos + 2];
        uint16_t len = frame[pos + 4] | (frame[pos + 5] << 8);
        uint16_t ahead = seq - s->expect;

        pos += MSG_HEADER;
        if (pos + len > end || len > MSG_MAX)
            break;
        /* Whatever it is, the sender is told where we are: one we had
         * means our ack was lost. */
        if (!s->ackDue)
            s->ackDueMs = now;
        s->ackDue = true;
        if (!s->echoDue)
            s->echoClock = h.clock;
        s->echoDue = true;
        if (ahead < IN_WINDOW)
        {
            struct InMessage *in = &s->in[seq % IN_WINDOW];

            if (!in->have)
            {
                in->have = true;
                in->type = type;
                in->len = len;
                memcpy(in->data, frame + pos, len);
            }
        }
        pos += len;
    }
    StreamDeliverReady(s, deliver, ctx);
    return true;
}
