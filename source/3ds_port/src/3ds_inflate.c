/*
 * hns875: DEFLATE decoding and the zip's directory, for taking the Heart &
 * Soul ROM from a .zip on the first start. Written for the port (the 3DS
 * toolchain has no zlib). The decoder follows RFC 1951 the way zlib's "puff"
 * does, with a 9-bit lookup table in front of the canonical-code walk.
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "3ds_inflate.h"

#define MAXBITS 15
#define FASTBITS 9

typedef struct
{
    uint16_t count[MAXBITS + 1];
    uint16_t symbol[288];
    uint16_t fast[1u << FASTBITS];   /* symbol << 4 | length; 0 = walk the code */
} Huffman;

typedef struct
{
    FILE *file;
    uint8_t *buf;
    size_t bufSize, bufLen, bufPos, inLeft;
    uint32_t bitBuf;
    int bitCount;
    int pastEnd;                 /* bytes asked for after the input ended */
    uint8_t *out;
    size_t outPos, outSize, nextReport;
    CtrInflateProgress progress;
    void *context;
    bool stopped;
    bool partial;                /* stop quietly once `outSize` bytes are out */
} Inflater;

static const char sFull[] = "full";   /* the partial read has its bytes */

static int NextByte(Inflater *s)
{
    if (s->bufPos == s->bufLen)
    {
        size_t n = s->inLeft < s->bufSize ? s->inLeft : s->bufSize;

        if (n == 0 || fread(s->buf, 1, n, s->file) != n)
        {
            s->inLeft = 0;
            s->pastEnd++;
            return 0;
        }
        s->inLeft -= n;
        s->bufLen = n;
        s->bufPos = 0;
    }
    return s->buf[s->bufPos++];
}

static void Fill(Inflater *s, int need)
{
    while (s->bitCount < need)
    {
        s->bitBuf |= (uint32_t)NextByte(s) << s->bitCount;
        s->bitCount += 8;
    }
}

static uint32_t Bits(Inflater *s, int need)
{
    uint32_t value;

    if (need == 0)
        return 0;
    Fill(s, need);
    value = s->bitBuf & ((1u << need) - 1);
    s->bitBuf >>= need;
    s->bitCount -= need;
    return value;
}

/* Builds the code from its lengths; false for a code that is over-full (an
 * incomplete one is allowed, as zlib allows it for a single distance code). */
static bool Build(Huffman *h, const uint8_t *length, int n)
{
    uint16_t offs[MAXBITS + 2], next[MAXBITS + 2];
    int left = 1;
    uint32_t code = 0;

    memset(h->count, 0, sizeof(h->count));
    memset(h->fast, 0, sizeof(h->fast));
    for (int i = 0; i < n; i++)
        h->count[length[i]]++;
    if (h->count[0] == n)
        return true;
    for (int len = 1; len <= MAXBITS; len++)
    {
        left <<= 1;
        left -= h->count[len];
        if (left < 0)
            return false;
    }
    offs[1] = 0;
    for (int len = 1; len < MAXBITS; len++)
        offs[len + 1] = offs[len] + h->count[len];
    for (int i = 0; i < n; i++)
        if (length[i] != 0)
            h->symbol[offs[length[i]]++] = (uint16_t)i;
    /* Canonical codes, then the lookup table indexed by the next 9 input bits
     * (which arrive lowest bit first, so each code goes in reversed). */
    for (int len = 1; len <= MAXBITS; len++)
    {
        next[len] = (uint16_t)code;
        code = (code + h->count[len]) << 1;
    }
    for (int i = 0; i < n; i++)
    {
        int len = length[i];
        uint32_t c, rev = 0;

        if (len == 0)
            continue;
        c = next[len]++;
        if (len > FASTBITS)
            continue;
        for (int b = 0; b < len; b++)
            rev |= ((c >> b) & 1u) << (len - 1 - b);
        for (uint32_t k = rev; k < (1u << FASTBITS); k += 1u << len)
            h->fast[k] = (uint16_t)(i << 4 | len);
    }
    return true;
}

static int Decode(Inflater *s, const Huffman *h)
{
    int code = 0, first = 0, index = 0;
    uint16_t hit;

    Fill(s, FASTBITS);
    hit = h->fast[s->bitBuf & ((1u << FASTBITS) - 1)];
    if (hit != 0)
    {
        s->bitBuf >>= hit & 15;
        s->bitCount -= hit & 15;
        return hit >> 4;
    }
    for (int len = 1; len <= MAXBITS; len++)
    {
        int count;

        code |= (int)Bits(s, 1);
        count = h->count[len];
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static bool Report(Inflater *s)
{
    if (s->progress != NULL && s->outPos >= s->nextReport)
    {
        s->nextReport = s->outPos + (1u << 20);
        if (!s->progress(s->context, s->outPos, s->outSize))
        {
            s->stopped = true;
            return false;
        }
    }
    return true;
}

static const uint16_t sLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                      35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t sLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                      3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t sDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
                                       257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
                                       8193, 12289, 16385, 24577};
static const uint8_t sDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
                                       7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static const char *Codes(Inflater *s, const Huffman *lit, const Huffman *dist)
{
    for (;;)
    {
        int symbol = Decode(s, lit);

        if (symbol < 0)
            return "a bad code";
        if (symbol < 256)
        {
            if (s->outPos >= s->outSize)
                return s->partial ? sFull : "more data than the zip says";
            s->out[s->outPos++] = (uint8_t)symbol;
        }
        else if (symbol == 256)
            return NULL;
        else
        {
            size_t length, distance;
            int d;

            symbol -= 257;
            if (symbol >= 29)
                return "a bad length";
            length = sLenBase[symbol] + Bits(s, sLenExtra[symbol]);
            d = Decode(s, dist);
            if (d < 0 || d >= 30)
                return "a bad distance";
            distance = sDistBase[d] + Bits(s, sDistExtra[d]);
            if (distance > s->outPos)
                return "a distance before the start";
            if (length > s->outSize - s->outPos)
            {
                if (!s->partial)
                    return "more data than the zip says";
                length = s->outSize - s->outPos;
            }
            {
                uint8_t *to = s->out + s->outPos;
                const uint8_t *from = to - distance;

                for (size_t i = 0; i < length; i++)
                    to[i] = from[i];
            }
            s->outPos += length;
            if (s->partial && s->outPos == s->outSize)
                return sFull;
        }
        if (s->pastEnd > 4)
            return "the data ends early";
        if (!Report(s))
            return "stopped";
    }
}

static const char *Stored(Inflater *s)
{
    uint32_t len, nlen;

    Bits(s, s->bitCount & 7);
    len = Bits(s, 16);
    nlen = Bits(s, 16);
    if (len != (~nlen & 0xFFFFu))
        return "a bad stored block";
    if (len > s->outSize - s->outPos)
    {
        if (!s->partial)
            return "more data than the zip says";
        len = (uint32_t)(s->outSize - s->outPos);
    }
    while (len-- > 0)
        s->out[s->outPos++] = (uint8_t)Bits(s, 8);
    if (s->pastEnd > 4)
        return "the data ends early";
    return Report(s) ? NULL : "stopped";
}

static const char *Fixed(Inflater *s, Huffman *lit, Huffman *dist)
{
    uint8_t lengths[288];

    for (int i = 0; i < 144; i++) lengths[i] = 8;
    for (int i = 144; i < 256; i++) lengths[i] = 9;
    for (int i = 256; i < 280; i++) lengths[i] = 7;
    for (int i = 280; i < 288; i++) lengths[i] = 8;
    Build(lit, lengths, 288);
    for (int i = 0; i < 30; i++) lengths[i] = 5;
    Build(dist, lengths, 30);
    return Codes(s, lit, dist);
}

static const char *Dynamic(Inflater *s, Huffman *lit, Huffman *dist)
{
    static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    uint8_t lengths[288 + 32];
    int nlen = (int)Bits(s, 5) + 257, ndist = (int)Bits(s, 5) + 1, ncode = (int)Bits(s, 4) + 4;
    int index = 0;

    if (nlen > 286 || ndist > 30)
        return "bad code counts";
    memset(lengths, 0, sizeof(lengths));
    for (int i = 0; i < ncode; i++)
        lengths[order[i]] = (uint8_t)Bits(s, 3);
    if (!Build(lit, lengths, 19))
        return "a bad code-length code";
    while (index < nlen + ndist)
    {
        int symbol = Decode(s, lit), repeat;
        uint8_t value = 0;

        if (symbol < 0)
            return "a bad code-length code";
        if (symbol < 16)
        {
            lengths[index++] = (uint8_t)symbol;
            continue;
        }
        if (symbol == 16)
        {
            if (index == 0)
                return "a repeat with nothing before it";
            value = lengths[index - 1];
            repeat = 3 + (int)Bits(s, 2);
        }
        else if (symbol == 17)
            repeat = 3 + (int)Bits(s, 3);
        else
            repeat = 11 + (int)Bits(s, 7);
        if (index + repeat > nlen + ndist)
            return "too many lengths";
        while (repeat-- > 0)
            lengths[index++] = value;
    }
    if (lengths[256] == 0)
        return "no end-of-block code";
    if (!Build(lit, lengths, nlen))
        return "a bad literal code";
    if (!Build(dist, lengths + nlen, ndist))
        return "a bad distance code";
    return Codes(s, lit, dist);
}

static bool Run(FILE *file, size_t compressedSize, uint8_t *buf, size_t bufSize, uint8_t *out, size_t outSize,
                bool partial, CtrInflateProgress progress, void *context, char *error, size_t errorSize)
{
    static Huffman lit, dist;   /* 2.5 KiB each: kept off the stack */
    Inflater s;
    const char *fault = NULL;
    int last;

    memset(&s, 0, sizeof(s));
    s.file = file;
    s.buf = buf;
    s.bufSize = bufSize;
    s.inLeft = compressedSize;
    s.out = out;
    s.outSize = outSize;
    s.progress = progress;
    s.context = context;
    s.partial = partial;
    do
    {
        int type;

        last = (int)Bits(&s, 1);
        type = (int)Bits(&s, 2);
        if (type == 0)
            fault = Stored(&s);
        else if (type == 1)
            fault = Fixed(&s, &lit, &dist);
        else if (type == 2)
            fault = Dynamic(&s, &lit, &dist);
        else
            fault = "a bad block type";
    } while (fault == NULL && !last);
    if (fault == sFull)
        fault = NULL;
    if (fault == NULL && s.outPos != outSize)
        fault = "less data than the zip says";
    if (fault == NULL && s.pastEnd > 4)
        fault = "the data ends early";
    if (fault != NULL)
    {
        snprintf(error, errorSize, "%s at byte %lu of %lu", fault, (unsigned long)s.outPos, (unsigned long)outSize);
        return false;
    }
    if (progress != NULL)
        progress(context, outSize, outSize);
    return true;
}

static uint32_t Le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t Le32(const uint8_t *p) { return Le16(p) | Le16(p + 2) << 16; }

static bool EndsWith(const char *name, size_t n, const char *suffix)
{
    size_t k = strlen(suffix);

    if (n < k)
        return false;
    for (size_t i = 0; i < k; i++)
        if (tolower((unsigned char)name[n - k + i]) != tolower((unsigned char)suffix[i]))
            return false;
    return true;
}

bool CtrZip_Find(FILE *file, const char *suffix, CtrZipEntry *entry, char *error, size_t errorSize)
{
    uint8_t tail[1024 + 22], head[46 + 256], local[30];
    long size, start;
    size_t got;
    long eocd = -1;
    uint32_t entries, dirSize, dirOffset;

    memset(entry, 0, sizeof(*entry));
    if (fseek(file, 0, SEEK_END) != 0 || (size = ftell(file)) < 22)
    {
        snprintf(error, errorSize, "too small for a zip");
        return false;
    }
    /* The end record is at most a comment's length from the end; zips made
     * by the usual tools have short comments, so the last 1 KiB is enough. */
    start = size > (long)sizeof(tail) ? size - (long)sizeof(tail) : 0;
    if (fseek(file, start, SEEK_SET) != 0 || (got = fread(tail, 1, (size_t)(size - start), file)) < 22)
    {
        snprintf(error, errorSize, "could not be read");
        return false;
    }
    for (long i = (long)got - 22; i >= 0; i--)
        if (Le32(tail + i) == 0x06054b50u)
        {
            eocd = i;
            break;
        }
    if (eocd < 0)
    {
        snprintf(error, errorSize, "not a zip (no directory at its end)");
        return false;
    }
    entries = Le16(tail + eocd + 10);
    dirSize = Le32(tail + eocd + 12);
    dirOffset = Le32(tail + eocd + 16);
    if (entries == 0xFFFF || dirOffset == 0xFFFFFFFFu || (long)dirOffset + (long)dirSize > size)
    {
        snprintf(error, errorSize, "a zip format this reader does not handle (zip64)");
        return false;
    }
    for (uint32_t e = 0, at = dirOffset; e < entries; e++)
    {
        uint32_t nameLen, extraLen, commentLen, flags;

        if (fseek(file, (long)at, SEEK_SET) != 0 || fread(head, 1, 46, file) != 46 || Le32(head) != 0x02014b50u)
        {
            snprintf(error, errorSize, "its directory could not be read");
            return false;
        }
        flags = Le16(head + 8);
        nameLen = Le16(head + 28);
        extraLen = Le16(head + 30);
        commentLen = Le16(head + 32);
        at += 46 + nameLen + extraLen + commentLen;
        if (nameLen == 0 || nameLen >= sizeof(entry->name))
            continue;
        if (fread(entry->name, 1, nameLen, file) != nameLen)
        {
            snprintf(error, errorSize, "its directory could not be read");
            return false;
        }
        entry->name[nameLen] = 0;
        if (!EndsWith(entry->name, nameLen, suffix))
            continue;
        entry->method = Le16(head + 10);
        entry->crc = Le32(head + 16);
        entry->compressedSize = Le32(head + 20);
        entry->size = Le32(head + 24);
        if (flags & 1u)
        {
            snprintf(error, errorSize, "%s is password-protected", entry->name);
            return false;
        }
        if (entry->method != 0 && entry->method != 8)
        {
            snprintf(error, errorSize, "%s is packed a way this reader does not handle (method %lu)", entry->name,
                     (unsigned long)entry->method);
            return false;
        }
        if (fseek(file, (long)Le32(head + 42), SEEK_SET) != 0 || fread(local, 1, 30, file) != 30
            || Le32(local) != 0x04034b50u)
        {
            snprintf(error, errorSize, "%s could not be found in the zip", entry->name);
            return false;
        }
        entry->dataOffset = Le32(head + 42) + 30 + Le16(local + 26) + Le16(local + 28);
        if ((long)entry->dataOffset + (long)entry->compressedSize > size)
        {
            snprintf(error, errorSize, "%s is cut short", entry->name);
            return false;
        }
        return true;
    }
    snprintf(error, errorSize, "no %s file inside", suffix);
    return false;
}

bool CtrInflate_File(FILE *file, size_t compressedSize, uint8_t *buf, size_t bufSize, uint8_t *out, size_t outSize,
                     CtrInflateProgress progress, void *context, char *error, size_t errorSize)
{
    return Run(file, compressedSize, buf, bufSize, out, outSize, false, progress, context, error, errorSize);
}

bool CtrInflate_Head(FILE *file, size_t compressedSize, uint8_t *buf, size_t bufSize, uint8_t *out, size_t outSize,
                     char *error, size_t errorSize)
{
    return Run(file, compressedSize, buf, bufSize, out, outSize, true, NULL, NULL, error, errorSize);
}
