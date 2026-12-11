/* The data pack from the player's ROM, on the console; see include/3ds_rombuild.h.
 * The operations are builder/go/recipe.go's (smol: builder/go/smol.go, the
 * intro scene: builder/go/intro.go), the pack builder/emerald3ds_builder/pak.py's. */

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "3ds_pak.h"
#include "3ds_rombuild.h"

#define CHUNK 65536u
#define PAK_ALIGN 32u

static uint32_t Le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void Put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void Put64(uint8_t *p, uint64_t v)
{
    Put32(p, (uint32_t)v);
    Put32(p + 4, (uint32_t)(v >> 32));
}

static void Fail(char *error, size_t size, const char *format, ...)
{
    va_list args;

    if (error == NULL || size == 0)
        return;
    va_start(args, format);
    vsnprintf(error, size, format, args);
    va_end(args);
}

/* ---- reading the recipe ---- */

typedef struct
{
    const uint8_t *p, *end;
    bool bad;
} Reader;

static uint32_t Varint(Reader *r)
{
    uint64_t value = 0;

    for (int shift = 0; shift < 35; shift += 7)
    {
        if (r->p >= r->end)
        {
            r->bad = true;
            return 0;
        }
        uint8_t b = *r->p++;
        value |= (uint64_t)(b & 0x7F) << shift;
        if (!(b & 0x80))
        {
            if (value > 0xFFFFFFFFu)
                r->bad = true;
            return (uint32_t)value;
        }
    }
    r->bad = true;
    return 0;
}

static const uint8_t *Bytes(Reader *r, size_t n)
{
    const uint8_t *at = r->p;

    if ((size_t)(r->end - r->p) < n)
    {
        r->bad = true;
        return NULL;
    }
    r->p += n;
    return at;
}

static const uint8_t *SkipOps(Reader *r)
{
    uint32_t count = Varint(r);

    for (uint32_t i = 0; i < count && !r->bad; ++i)
    {
        const uint8_t *kind = Bytes(r, 1);
        int args;

        if (kind == NULL)
            break;
        switch (*kind)
        {
        case 'Z': case 'S': args = 1; break;
        case 'C': case 'F': case 'L': case 'I': args = 2; break;
        case 'R': args = 5; break;
        default: r->bad = true; return NULL;
        }
        while (args--)
            Varint(r);
    }
    count = Varint(r);
    for (uint32_t i = 0; i < count * 3 && !r->bad; ++i)
        Varint(r);
    return r->bad ? NULL : r->p;
}

bool CtrRcb_Parse(CtrRcb *rc, const uint8_t *data, size_t size, char *error, size_t errorSize)
{
    Reader r;
    uint32_t bodySize, total;
    uint64_t cursor;

    memset(rc, 0, sizeof(*rc));
    if (size < CTR_RCB_HEADER_BYTES || memcmp(data, "EM3DRCB1", 8) != 0 || Le32(data + 8) != 1)
    {
        Fail(error, errorSize, "not a recipe this game reads");
        return false;
    }
    if (CtrPak_Crc32(0, data, 60) != Le32(data + 60))
    {
        Fail(error, errorSize, "the recipe's header is damaged");
        return false;
    }
    bodySize = Le32(data + 52);
    if (bodySize != size - CTR_RCB_HEADER_BYTES || CtrPak_Crc32(0, data + 64, bodySize) != Le32(data + 56))
    {
        Fail(error, errorSize, "the recipe is damaged");
        return false;
    }
    rc->data = data;
    rc->size = size;
    rc->engineAbi = Le32(data + 12);
    memcpy(rc->romSha1, data + 16, 20);
    rc->inputCount = Le32(data + 36);
    rc->entryCount = Le32(data + 40);
    rc->bitmapCount = Le32(data + 44);
    rc->literalsSize = Le32(data + 48);
    total = rc->inputCount + rc->entryCount;
    if (rc->inputCount != 0 && rc->inputCount != 5)
    {
        Fail(error, errorSize, "the recipe has %lu inputs", (unsigned long)rc->inputCount);
        return false;
    }
    rc->bitmaps = calloc(rc->bitmapCount ? rc->bitmapCount : 1, sizeof(*rc->bitmaps));
    rc->files = calloc(total ? total : 1, sizeof(*rc->files));
    if (rc->bitmaps == NULL || rc->files == NULL)
    {
        CtrRcb_Free(rc);
        Fail(error, errorSize, "not enough memory for the recipe");
        return false;
    }
    r.p = data + 64;
    r.end = data + size;
    r.bad = false;
    /* The bitmaps, decoded: varint count, then zigzag deltas (recipe_to_rcb.py). */
    for (uint32_t i = 0; i < rc->bitmapCount && !r.bad; ++i)
    {
        uint32_t count = Varint(&r);
        int32_t previous = -1, *values;

        if (r.bad || count > (size_t)(r.end - r.p) || count > (1u << 20))
        {
            r.bad = true;
            break;
        }
        values = malloc((1 + (size_t)count) * sizeof(*values));
        if (values == NULL)
        {
            r.bad = true;
            break;
        }
        values[0] = (int32_t)count;
        for (uint32_t k = 0; k < count; ++k)
        {
            uint32_t z = Varint(&r);
            int32_t delta = (z & 1) ? -(int32_t)(z >> 1) - 1 : (int32_t)(z >> 1);

            previous = previous + 1 + delta;
            values[1 + k] = previous;
        }
        rc->bitmaps[i] = values;
    }
    rc->literals = Bytes(&r, rc->literalsSize);
    for (uint32_t i = 0; i < total && !r.bad; ++i)
    {
        CtrRcbFile *f = &rc->files[i];
        uint32_t pathLength;
        const uint8_t *path;
        char name[256];

        f->record = r.p;
        pathLength = Varint(&r);
        path = Bytes(&r, pathLength);
        if (path == NULL || pathLength >= sizeof(name))
        {
            r.bad = true;
            break;
        }
        memcpy(name, path, pathLength);
        name[pathLength] = 0;
        f->id = CtrPak_PathId(name);
        f->type = Varint(&r);
        f->size = Varint(&r);
        const uint8_t *crc = Bytes(&r, 4);
        if (crc == NULL)
            break;
        f->crc = Le32(crc);
        SkipOps(&r);
        if (i >= rc->inputCount)
            rc->totalBytes += f->size;
    }
    if (r.bad || r.p != r.end)
    {
        CtrRcb_Free(rc);
        Fail(error, errorSize, "the recipe could not be read");
        return false;
    }
    cursor = (64u + (uint64_t)rc->entryCount * CTR_PAK_ENTRY_BYTES + PAK_ALIGN - 1) / PAK_ALIGN * PAK_ALIGN;
    for (uint32_t i = 0; i < rc->entryCount; ++i)
        cursor = (cursor + rc->files[rc->inputCount + i].size + PAK_ALIGN - 1) / PAK_ALIGN * PAK_ALIGN;
    rc->pakBytes = cursor;
    return true;
}

void CtrRcb_Free(CtrRcb *rc)
{
    if (rc->bitmaps != NULL)
        for (uint32_t i = 0; i < rc->bitmapCount; ++i)
            free(rc->bitmaps[i]);
    free(rc->bitmaps);
    free(rc->files);
    rc->bitmaps = NULL;
    rc->files = NULL;
}

/* ---- SHA-1 ---- */

static uint32_t Rol(uint32_t v, int n)
{
    return (v << n) | (v >> (32 - n));
}

static void Sha1Block(uint32_t h[5], const uint8_t *p)
{
    uint32_t w[80], a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];

    for (int i = 0; i < 16; ++i)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 | (uint32_t)p[i * 4 + 2] << 8 | p[i * 4 + 3];
    for (int i = 16; i < 80; ++i)
        w[i] = Rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    for (int i = 0; i < 80; ++i)
    {
        uint32_t f, k, t;

        if (i < 20)      { f = (b & c) | (~b & d);           k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d;                    k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d);  k = 0x8F1BBCDC; }
        else             { f = b ^ c ^ d;                    k = 0xCA62C1D6; }
        t = Rol(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = Rol(b, 30);
        b = a;
        a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}

void CtrSha1_Init(CtrSha1 *sha)
{
    static const uint32_t start[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};

    memcpy(sha->h, start, sizeof(start));
    sha->length = 0;
    sha->used = 0;
}

void CtrSha1_Update(CtrSha1 *sha, const void *data, size_t size)
{
    const uint8_t *p = data;

    sha->length += size;
    if (sha->used)
    {
        size_t take = 64 - sha->used < size ? 64 - sha->used : size;

        memcpy(sha->block + sha->used, p, take);
        sha->used += (uint32_t)take;
        p += take;
        size -= take;
        if (sha->used < 64)
            return;
        Sha1Block(sha->h, sha->block);
        sha->used = 0;
    }
    for (; size >= 64; p += 64, size -= 64)
        Sha1Block(sha->h, p);
    memcpy(sha->block, p, size);
    sha->used = (uint32_t)size;
}

void CtrSha1_Final(const CtrSha1 *sha, uint8_t out[20])
{
    CtrSha1 copy = *sha;
    uint8_t pad[72] = {0x80};
    uint8_t bits[8];
    uint64_t length = copy.length * 8;

    for (int i = 0; i < 8; ++i)
        bits[i] = (uint8_t)(length >> (56 - 8 * i));
    CtrSha1_Update(&copy, pad, (copy.used < 56 ? 56 : 120) - copy.used);
    CtrSha1_Update(&copy, bits, 8);
    for (int i = 0; i < 5; ++i)
    {
        out[i * 4] = (uint8_t)(copy.h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(copy.h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(copy.h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)copy.h[i];
    }
}

void CtrRomBuild_Sha1(const uint8_t *data, size_t size, uint8_t out[20])
{
    CtrSha1 sha;

    CtrSha1_Init(&sha);
    CtrSha1_Update(&sha, data, size);
    CtrSha1_Final(&sha, out);
}

/* ---- the ROM's bytes ---- */

#define ROM_BLOCK 4096u
#define ROM_WAYS 8u
#define ROM_DIRECT (32u << 10)   /* reads this long skip the cache */

void CtrRomSource_InitMemory(CtrRomSource *rom, const uint8_t *data, size_t size)
{
    memset(rom, 0, sizeof(*rom));
    rom->data = data;
    rom->size = size;
}

bool CtrRomSource_InitFile(CtrRomSource *rom, FILE *file, size_t fileSize, size_t paddedSize, size_t cacheBytes)
{
    memset(rom, 0, sizeof(*rom));
    rom->file = file;
    rom->fileSize = fileSize;
    rom->size = paddedSize;
    rom->blocks = (uint32_t)(cacheBytes / ROM_BLOCK) / ROM_WAYS * ROM_WAYS;
    if (rom->blocks < ROM_WAYS)
        rom->blocks = ROM_WAYS;
    rom->cache = malloc((size_t)rom->blocks * ROM_BLOCK);
    rom->tags = malloc(rom->blocks * sizeof(*rom->tags));
    rom->stamps = calloc(rom->blocks, sizeof(*rom->stamps));
    if (rom->cache == NULL || rom->tags == NULL || rom->stamps == NULL)
    {
        CtrRomSource_Free(rom);
        return false;
    }
    memset(rom->tags, 0xFF, rom->blocks * sizeof(*rom->tags));
    return true;
}

void CtrRomSource_Free(CtrRomSource *rom)
{
    free(rom->cache);
    free(rom->tags);
    free(rom->stamps);
    rom->cache = NULL;
    rom->tags = rom->stamps = NULL;
}

/* From the file, without the cache; past its end, the padding. */
static bool ReadFile(CtrRomSource *rom, size_t offset, size_t length, uint8_t *dst)
{
    size_t inFile = offset < rom->fileSize ? rom->fileSize - offset : 0;

    if (inFile > length)
        inFile = length;
    if (inFile)
    {
        rom->reads++;
        if (fseek(rom->file, (long)offset, SEEK_SET) != 0 || fread(dst, 1, inFile, rom->file) != inFile)
            return false;
    }
    memset(dst + inFile, 0xFF, length - inFile);
    return true;
}

static const uint8_t *CachedBlock(CtrRomSource *rom, uint32_t block)
{
    uint32_t sets = rom->blocks / ROM_WAYS, set = block % sets, victim = 0;
    uint32_t *tags = rom->tags + set * ROM_WAYS, *stamps = rom->stamps + set * ROM_WAYS;

    for (uint32_t w = 0; w < ROM_WAYS; ++w)
    {
        if (tags[w] == block)
        {
            stamps[w] = ++rom->clock;
            return rom->cache + (size_t)(set * ROM_WAYS + w) * ROM_BLOCK;
        }
        if (stamps[w] < stamps[victim])
            victim = w;
    }
    {
        uint8_t *at = rom->cache + (size_t)(set * ROM_WAYS + victim) * ROM_BLOCK;

        tags[victim] = 0xFFFFFFFFu;
        if (!ReadFile(rom, (size_t)block * ROM_BLOCK, ROM_BLOCK, at))
            return NULL;
        tags[victim] = block;
        stamps[victim] = ++rom->clock;
        return at;
    }
}

/* `length` bytes at `offset` (checked against the ROM's size by the caller):
 * a pointer into memory, or `dst` filled. NULL when the SD card fails. */
static const uint8_t *RomRead(CtrRomSource *rom, size_t offset, size_t length, uint8_t *dst)
{
    if (rom->data != NULL)
        return rom->data + offset;
    if (length >= ROM_DIRECT)
        return ReadFile(rom, offset, length, dst) ? dst : NULL;
    for (size_t done = 0; done < length;)
    {
        size_t at = offset + done, within = at % ROM_BLOCK;
        size_t take = ROM_BLOCK - within < length - done ? ROM_BLOCK - within : length - done;
        const uint8_t *block = CachedBlock(rom, (uint32_t)(at / ROM_BLOCK));

        if (block == NULL)
            return NULL;
        memcpy(dst + done, block + within, take);
        done += take;
    }
    return dst;
}

/* ---- decompression ---- */

typedef struct
{
    uint8_t *data;
    size_t size;
} Buffer;

/* GBA BIOS LZ77 (type 0x10). */
static bool Lz77(const uint8_t *src, size_t srcSize, uint32_t offset, Buffer *out)
{
    size_t size, n = 0, pos;

    if ((size_t)offset + 4 > srcSize || src[offset] != 0x10)
        return false;
    size = src[offset + 1] | (src[offset + 2] << 8) | ((size_t)src[offset + 3] << 16);
    out->data = malloc(size ? size : 1);
    out->size = size;
    if (out->data == NULL)
        return false;
    pos = (size_t)offset + 4;
    while (n < size)
    {
        uint8_t flags;

        if (pos >= srcSize)
            return false;
        flags = src[pos++];
        for (int bit = 0; bit < 8 && n < size; ++bit)
        {
            if (flags & (0x80 >> bit))
            {
                size_t length, back;

                if (pos + 1 >= srcSize)
                    return false;
                length = (src[pos] >> 4) + 3;
                back = (((size_t)src[pos] & 0xF) << 8 | src[pos + 1]) + 1;
                pos += 2;
                if (back > n)
                    return false;
                for (size_t k = 0; k < length && n < size; ++k, ++n)
                    out->data[n] = out->data[n - back];
            }
            else
            {
                if (pos >= srcSize)
                    return false;
                out->data[n++] = src[pos++];
            }
        }
    }
    return true;
}

/* The expansion's smol compression (src/decompress.c), as builder/go/smol.go. */
enum
{
    SMOL_BASE_ONLY = 1, SMOL_ENCODE_SYMS, SMOL_ENCODE_DELTA_SYMS, SMOL_ENCODE_LO,
    SMOL_ENCODE_BOTH, SMOL_ENCODE_BOTH_DELTA_SYMS, SMOL_IS_TILEMAP = 8,
};

typedef struct
{
    uint8_t sym, k;
    uint32_t y, mask;
} TansEntry;

static bool TansTable(const uint32_t words[3], TansEntry table[64])
{
    uint32_t freqs[16] = {0};
    int count = 0;

    for (int i = 0; i < 3; ++i)
    {
        for (int n = 0; n < 5; ++n)
            freqs[i * 5 + n] = (words[i] >> (6 * n)) & 0x3F;
        freqs[15] += (words[i] & 0xC0000000u) >> (30 - 2 * i);
    }
    for (int sym = 0; sym < 16; ++sym)
    {
        for (uint32_t j = freqs[sym]; j < 2 * freqs[sym]; ++j)
        {
            uint32_t k = 0;

            if (count >= 64 || j == 0 || j >= 128)
                return false;
            while ((j << k) < 64)
                k++;
            table[count].sym = (uint8_t)sym;
            table[count].k = (uint8_t)k;
            table[count].y = (j << k) - 64;
            table[count].mask = (1u << k) - 1;
            count++;
        }
    }
    return count == 64;
}

typedef struct
{
    const uint8_t *data;
    size_t size;
    size_t word;
    uint32_t bits, index, state;
} TansStream;

static uint32_t TansWord(const TansStream *s, size_t word)
{
    return word * 4 + 4 <= s->size ? Le32(s->data + word * 4) : 0;
}

static bool TansNibbles(TansStream *s, const TansEntry table[64], size_t count, bool delta, uint8_t *out)
{
    uint32_t current = 0;

    for (size_t i = 0; i < count; ++i)
    {
        const TansEntry *e;

        if (s->state >= 64)
            return false;
        e = &table[s->state];
        s->state = e->y + ((s->bits >> s->index) & e->mask);
        s->index += e->k;
        if (s->index >= 32)
        {
            s->word++;
            s->bits = TansWord(s, s->word);
            s->index -= 32;
            if (s->index != 0)
                s->state += (s->bits & ((1u << s->index) - 1)) << (e->k - s->index);
        }
        if (delta)
        {
            current = (current + e->sym) & 0xF;
            out[i] = (uint8_t)current;
        }
        else
        {
            out[i] = e->sym;
        }
    }
    return true;
}

static bool SmolInstructions(const uint8_t *lo, size_t loAvail, size_t loSize, const uint16_t *syms, size_t symCount,
                             size_t units, uint16_t **outValues, size_t *outCount)
{
    size_t cap = units + 0x10000 + 0x8000 + 16, n = 0, p = 0, s = 0;
    uint16_t *dest = malloc(cap * 2);

#define AT(i, v) do { if ((i) >= loAvail) goto bad; (v) = lo[(i)]; } while (0)
#define SYM(v) do { if (s >= symCount) goto bad; (v) = syms[s++]; } while (0)
    if (dest == NULL)
        return false;
    for (;;)
    {
        size_t length, offset;
        unsigned b0, b1, b2, b3;

        AT(p, b0);
        if (b0 & 0x80)
        {
            AT(p + 1, b1);
            AT(p + 2, b2);
            length = (b0 & 0x7F) | (b1 << 7);
            offset = b2 & 0x7F;
            if (b2 & 0x80)
            {
                AT(p + 3, b3);
                offset |= (size_t)b3 << 7;
                p += 4;
            }
            else
            {
                p += 3;
            }
        }
        else
        {
            AT(p + 1, b1);
            length = b0 & 0x7F;
            offset = b1 & 0x7F;
            if (b1 & 0x80)
            {
                AT(p + 2, b2);
                offset |= (size_t)b2 << 7;
                p += 3;
            }
            else
            {
                p += 2;
            }
        }
        if (length != 0)
        {
            uint16_t value;

            SYM(value);
            if (n + 1 + length > cap)
                goto bad;
            dest[n++] = value;
            if (offset == 1)
            {
                for (size_t k = 0; k < length; ++k)
                    dest[n++] = value;
            }
            else
            {
                size_t start;

                if (offset > n)
                    goto bad;
                start = n - offset;
                for (size_t k = 0; k < length; ++k)
                    dest[n++] = dest[start + k];
            }
        }
        else
        {
            if (n + offset > cap)
                goto bad;
            for (size_t k = 0; k < offset; ++k)
                SYM(dest[n++]);
        }
        if (p >= loSize)
            break;
        if (n > units + 0x10000)
            goto bad;
    }
#undef AT
#undef SYM
    *outValues = dest;
    *outCount = n;
    return true;
bad:
    free(dest);
    return false;
}

static uint16_t *U16s(const uint8_t *raw, size_t avail, size_t count)
{
    uint16_t *out;

    if (avail / 2 < count)
        return NULL;
    out = malloc(count ? count * 2 : 2);
    if (out != NULL)
        for (size_t i = 0; i < count; ++i)
            out[i] = (uint16_t)(raw[i * 2] | (raw[i * 2 + 1] << 8));
    return out;
}

static bool PackValues(uint16_t *values, size_t count, Buffer *out)
{
    out->data = (uint8_t *)values;   /* little endian in place */
    out->size = count * 2;
    for (size_t i = 0; i < count; ++i)
    {
        uint16_t v = values[i];
        out->data[i * 2] = (uint8_t)v;
        out->data[i * 2 + 1] = (uint8_t)(v >> 8);
    }
    return true;
}

static bool Smol(const uint8_t *src, size_t srcSize, uint32_t offset, Buffer *out)
{
    uint32_t w0, w1, mode;
    const uint8_t *body;
    size_t bodySize;
    uint16_t *values = NULL, *syms = NULL;
    uint8_t *loOwned = NULL;
    size_t count = 0;
    bool ok = false;

    if ((size_t)offset + 8 > srcSize)
        return false;
    w0 = Le32(src + offset);
    w1 = Le32(src + offset + 4);
    mode = w0 & 0xF;
    body = src + offset + 8;
    bodySize = srcSize - offset - 8;
    if (mode == SMOL_IS_TILEMAP)
    {
        size_t tilemapSize = (w0 >> 4) & 0x3FFF, symSize = (w0 >> 18) & 0x3FFF, tileNumberSize = w1;
        size_t loOffset = symSize * 2 + 2 * (symSize % 2), end = loOffset + tileNumberSize + 4;
        size_t units = tilemapSize / 2;
        uint16_t total = 0;

        syms = U16s(body, bodySize, symSize);
        if (syms == NULL || loOffset > bodySize)
            goto done;
        if (end > bodySize)
            end = bodySize;
        if (!SmolInstructions(body + loOffset, end - loOffset, tileNumberSize, syms, symSize, units, &values, &count))
            goto done;
        if (count > units)
            count = units;
        for (size_t i = 0; i < count; ++i)
        {
            total = (uint16_t)(total + values[i]);
            values[i] = total;
        }
        ok = PackValues(values, count, out);
        values = NULL;
        goto done;
    }
    if (mode < SMOL_BASE_ONLY || mode > SMOL_ENCODE_BOTH_DELTA_SYMS)
        return false;
    {
        size_t imageSize = (size_t)((w0 >> 4) & 0x3FFF) * 4, symSize = (w0 >> 18) & 0x3FFF;
        uint32_t initialState = w1 & 0x3F;
        size_t bitstreamSize = (w1 >> 6) & 0x1FFF, loSize = (w1 >> 19) & 0x1FFF, units = imageSize / 2;
        const uint8_t *lo = NULL;

        if (loSize == 0 || symSize == 0)
        {
            out->data = calloc(imageSize ? imageSize : 1, 1);
            out->size = imageSize;
            return out->data != NULL;
        }
        if (mode == SMOL_BASE_ONLY)
        {
            syms = U16s(body, bodySize, symSize);
            if (syms == NULL || symSize * 2 + loSize > bodySize)
                goto done;
            lo = body + symSize * 2;
        }
        else
        {
            uint32_t words[6];
            const uint32_t *loFreqs = NULL, *symFreqs = NULL;
            size_t first = 3, left = 0;
            TansStream stream;
            TansEntry table[64];

            if (bodySize < 24)
                goto done;
            for (int i = 0; i < 6; ++i)
                words[i] = Le32(body + i * 4);
            switch (mode)
            {
            case SMOL_ENCODE_LO: loFreqs = words; break;
            case SMOL_ENCODE_SYMS: case SMOL_ENCODE_DELTA_SYMS: symFreqs = words; break;
            default: loFreqs = words; symFreqs = words + 3; first = 6; break;
            }
            stream.data = body;
            stream.size = bodySize;
            stream.word = first;
            stream.index = 0;
            stream.state = initialState;
            stream.bits = TansWord(&stream, first);
            if (loFreqs != NULL)
            {
                uint8_t *n = malloc(loSize * 2);

                if (n == NULL || !TansTable(loFreqs, table) || !TansNibbles(&stream, table, loSize * 2, false, n))
                {
                    free(n);
                    goto done;
                }
                loOwned = malloc(loSize);
                if (loOwned == NULL)
                {
                    free(n);
                    goto done;
                }
                for (size_t i = 0; i < loSize; ++i)
                    loOwned[i] = (uint8_t)(n[2 * i] | (n[2 * i + 1] << 4));
                free(n);
                lo = loOwned;
                left += 12;
            }
            if (symFreqs != NULL)
            {
                bool delta = mode == SMOL_ENCODE_DELTA_SYMS || mode == SMOL_ENCODE_BOTH_DELTA_SYMS;
                uint8_t *n = malloc(symSize * 4);

                if (n == NULL || !TansTable(symFreqs, table) || !TansNibbles(&stream, table, symSize * 4, delta, n))
                {
                    free(n);
                    goto done;
                }
                syms = malloc(symSize * 2);
                if (syms == NULL)
                {
                    free(n);
                    goto done;
                }
                for (size_t i = 0; i < symSize; ++i)
                    syms[i] = (uint16_t)(n[4 * i] | (n[4 * i + 1] << 4) | (n[4 * i + 2] << 8) | (n[4 * i + 3] << 12));
                free(n);
                left += 12;
            }
            left += 4 * bitstreamSize;
            if (syms == NULL)
            {
                if (left > bodySize || (syms = U16s(body + left, bodySize - left, symSize)) == NULL)
                    goto done;
                left += symSize * 2;
            }
            if (lo == NULL)
            {
                if (left + loSize > bodySize)
                    goto done;
                lo = body + left;
            }
        }
        if (!SmolInstructions(lo, loSize, loSize, syms, symSize, units, &values, &count) || count < units)
            goto done;
        ok = PackValues(values, units, out);
        values = NULL;
    }
done:
    free(values);
    free(syms);
    free(loOwned);
    return ok;
}

/* ---- the intro's leaves scene (builder/go/intro.go) ---- */

#define INTRO_W 240
#define INTRO_H 256

static void IntroLayer(const uint8_t *tiles, size_t tilesSize, const uint8_t *map, size_t mapSize, uint8_t *out)
{
    memset(out, 0xFF, INTRO_W * INTRO_H);
    for (int r = 0; r < 32; ++r)
    {
        for (int c = 0; c < 30; ++c)
        {
            size_t at = (size_t)(r * 32 + c) * 2;
            unsigned e = at + 1 < mapSize ? (unsigned)(map[at] | (map[at + 1] << 8)) : 0;
            size_t base = (size_t)(e & 1023) * 32;
            unsigned bank = e >> 12;

            for (int y = 0; y < 8; ++y)
            {
                for (int x = 0; x < 8; ++x)
                {
                    unsigned b = base + 32 <= tilesSize ? tiles[base + y * 4 + x / 2] : 0;
                    unsigned v = (b >> ((x & 1) * 4)) & 15;
                    int sx = (e & 0x400) ? 7 - x : x, sy = (e & 0x800) ? 7 - y : y;

                    if (v != 0)
                        out[(r * 8 + sy) * INTRO_W + c * 8 + sx] = (uint8_t)(bank << 4 | v);
                }
            }
        }
    }
}

static bool IntroMap(const uint8_t *mapping, size_t mappingSize, Buffer inputs[5], Buffer *out)
{
    uint8_t *scene;
    bool ok = true;

    for (int i = 0; i < 5; ++i)
        if (inputs[i].data == NULL)
            return false;
    scene = malloc(4 * INTRO_W * INTRO_H);
    out->size = mappingSize / 4;
    out->data = malloc(out->size ? out->size : 1);
    if (scene == NULL || out->data == NULL)
    {
        free(scene);
        return false;
    }
    for (int L = 0; L < 4; ++L)
        IntroLayer(inputs[0].data, inputs[0].size, inputs[1 + L].data, inputs[1 + L].size,
                   scene + (size_t)L * INTRO_W * INTRO_H);
    for (size_t i = 0; i + 4 <= mappingSize && ok; i += 4)
    {
        uint32_t w = Le32(mapping + i);

        if (w & 0x80000000u)
        {
            out->data[i / 4] = (uint8_t)w;
        }
        else
        {
            unsigned L = w >> 16, y = (w >> 8) & 0xFF, x = w & 0xFF;

            if (L > 3 || x >= INTRO_W)
                ok = false;
            else
                out->data[i / 4] = scene[(size_t)L * INTRO_W * INTRO_H + y * INTRO_W + x];
        }
    }
    free(scene);
    return ok;
}

/* ---- writing one file ---- */

typedef struct
{
    uint32_t dst, lit, length;
} Patch;

typedef struct
{
    FILE *file;           /* the pack, or NULL: into mem */
    uint8_t *mem;
    uint32_t size;        /* what the file must come to */
    uint32_t pos, crc;
    const Patch *patches;
    uint32_t patchCount, nextPatch;
    const uint8_t *literals;
    uint8_t *scratch;
    bool overrun, ioError;
    uint64_t *done;
    CtrRomBuildProgress progress;
    void *context;
    uint64_t total, lastReport;
    bool cancelled;
} Sink;

static void EmitChunk(Sink *s, const uint8_t *src, uint32_t n)
{
    uint32_t end = s->pos + n;
    const uint8_t *data = src;

    while (s->nextPatch < s->patchCount && s->patches[s->nextPatch].dst + s->patches[s->nextPatch].length <= s->pos)
        s->nextPatch++;
    if (s->nextPatch < s->patchCount && s->patches[s->nextPatch].dst < end)
    {
        memcpy(s->scratch, src, n);
        for (uint32_t i = s->nextPatch; i < s->patchCount && s->patches[i].dst < end; ++i)
        {
            const Patch *p = &s->patches[i];
            uint32_t from = p->dst > s->pos ? p->dst : s->pos;
            uint32_t to = p->dst + p->length < end ? p->dst + p->length : end;

            memcpy(s->scratch + (from - s->pos), s->literals + p->lit + (from - p->dst), to - from);
        }
        data = s->scratch;
    }
    s->crc = CtrPak_Crc32(s->crc, data, n);
    if (s->file != NULL)
    {
        if (fwrite(data, 1, n, s->file) != n)
            s->ioError = true;
    }
    else
    {
        memcpy(s->mem + s->pos, data, n);
    }
    s->pos = end;
    if (s->done != NULL)
    {
        *s->done += n;
        if (s->progress != NULL && *s->done - s->lastReport >= (256u << 10))
        {
            s->lastReport = *s->done;
            if (!s->progress(s->context, *s->done, s->total))
                s->cancelled = true;
        }
    }
}

static void Emit(Sink *s, const uint8_t *src, size_t n)
{
    if (s->overrun || s->ioError || s->cancelled)
        return;
    if (n > s->size - s->pos)
    {
        s->overrun = true;
        return;
    }
    while (n > 0 && !s->ioError && !s->cancelled)
    {
        uint32_t step = n > CHUNK ? CHUNK : (uint32_t)n;

        EmitChunk(s, src, step);
        src += step;
        n -= step;
    }
}

typedef struct
{
    const CtrRcb *rc;
    CtrRomSource *rom;
    size_t romSize;
    uint8_t *window;           /* CHUNK bytes for reads from the SD card */
    Buffer inputs[5];
    char *error;
    size_t errorSize;
} Build;

static const char *FilePath(const CtrRcb *rc, const CtrRcbFile *f, char *name, size_t size)
{
    Reader r = {f->record, rc->data + rc->size, false};
    uint32_t length = Varint(&r);

    if (r.bad || length >= size || length > (size_t)(r.end - r.p))
        length = 0;
    memcpy(name, r.p, length);
    name[length] = 0;
    return name;
}

static bool BuildFile(Build *b, const CtrRcbFile *f, Sink *s)
{
    const CtrRcb *rc = b->rc;
    Reader r = {f->record, rc->data + rc->size, false};
    uint32_t opCount, patchCount;
    Patch *patches = NULL;
    const uint8_t *opsStart;
    char name[256];
    bool ok = false;

    Bytes(&r, Varint(&r));   /* path */
    Varint(&r);              /* type */
    Varint(&r);              /* size */
    Bytes(&r, 4);            /* crc */
    opsStart = r.p;
    /* The patches come after the operations (CtrRcb_Parse checked both):
     * walk the operations once to reach them. */
    opCount = Varint(&r);
    for (uint32_t i = 0; i < opCount && !r.bad; ++i)
    {
        uint8_t kind = *Bytes(&r, 1);
        int args = (kind == 'Z' || kind == 'S') ? 1 : kind == 'R' ? 5 : 2;

        while (args--)
            Varint(&r);
    }
    patchCount = Varint(&r);
    if (patchCount)
    {
        patches = malloc(patchCount * sizeof(*patches));
        if (patches == NULL)
        {
            Fail(b->error, b->errorSize, "not enough memory");
            return false;
        }
        for (uint32_t i = 0; i < patchCount; ++i)
        {
            patches[i].dst = Varint(&r);
            patches[i].lit = Varint(&r);
            patches[i].length = Varint(&r);
            if ((uint64_t)patches[i].lit + patches[i].length > rc->literalsSize)
                r.bad = true;
        }
    }
    if (r.bad)
    {
        Fail(b->error, b->errorSize, "%s: the recipe is damaged", FilePath(rc, f, name, sizeof(name)));
        goto done;
    }
    s->patches = patches;
    s->patchCount = patchCount;
    s->nextPatch = 0;
    s->literals = rc->literals;
    s->size = f->size;
    s->pos = 0;
    s->crc = 0;

    r.p = opsStart;
    opCount = Varint(&r);
    for (uint32_t i = 0; i < opCount; ++i)
    {
        uint8_t kind = *Bytes(&r, 1);
        uint32_t a[5] = {0};
        int args = (kind == 'Z' || kind == 'S') ? 1 : kind == 'R' ? 5 : 2;
        Buffer tmp = {NULL, 0};

        for (int k = 0; k < args; ++k)
            a[k] = Varint(&r);
        switch (kind)
        {
        case 'C':
            if ((uint64_t)a[0] + a[1] > b->romSize)
                goto badRange;
            for (uint32_t done = 0; done < a[1] && !s->cancelled;)
            {
                uint32_t step = a[1] - done > CHUNK ? CHUNK : a[1] - done;
                const uint8_t *bytes = RomRead(b->rom, (size_t)a[0] + done, step, b->window);

                if (bytes == NULL)
                    goto readError;
                Emit(s, bytes, step);
                done += step;
            }
            break;
        case 'F':
        {
            uint8_t fill[4096];

            memset(fill, (int)a[0], sizeof(fill));
            for (uint32_t left = a[1]; left > 0;)
            {
                uint32_t step = left > sizeof(fill) ? sizeof(fill) : left;
                Emit(s, fill, step);
                left -= step;
            }
            break;
        }
        case 'L':
            if ((uint64_t)a[0] + a[1] > rc->literalsSize)
                goto badRange;
            Emit(s, rc->literals + a[0], a[1]);
            break;
        case 'Z':
        case 'S':
        {
            /* The compressed data: in memory, or read into a window (LZ77
             * says how long its output is; smol data is under 1 MiB). */
            const uint8_t *src;
            uint8_t *owned = NULL;
            size_t base = 0, length = b->romSize, window;
            bool decoded;

            if (a[0] >= b->romSize)
                goto badRange;
            if (b->rom->data != NULL)
            {
                src = b->rom->data;
            }
            else
            {
                uint8_t head[4];

                if (RomRead(b->rom, a[0], 4, head) == NULL)
                    goto readError;
                window = kind == 'Z' ? 8 + ((size_t)(head[1] | head[2] << 8 | head[3] << 16)) * 9 / 8 + 64 : (1u << 20);
                if (window > b->romSize - a[0])
                    window = b->romSize - a[0];
                owned = malloc(window);
                if (owned == NULL)
                {
                    Fail(b->error, b->errorSize, "not enough memory");
                    goto done;
                }
                if (RomRead(b->rom, a[0], window, owned) != owned)
                {
                    free(owned);
                    goto readError;
                }
                src = owned;
                base = a[0];
                length = window;
            }
            decoded = kind == 'Z' ? Lz77(src, length, (uint32_t)(a[0] - base), &tmp)
                                  : Smol(src, length, (uint32_t)(a[0] - base), &tmp);
            free(owned);
            if (!decoded)
            {
                free(tmp.data);
                Fail(b->error, b->errorSize, "%s: the compressed data at %#lx could not be read",
                     FilePath(rc, f, name, sizeof(name)), (unsigned long)a[0]);
                goto done;
            }
            Emit(s, tmp.data, tmp.size);
            free(tmp.data);
            break;
        }
        case 'I':
            if ((uint64_t)a[0] + a[1] > rc->literalsSize)
                goto badRange;
            if (!IntroMap(rc->literals + a[0], a[1], b->inputs, &tmp))
            {
                free(tmp.data);
                Fail(b->error, b->errorSize, "%s: the intro scene could not be made", FilePath(rc, f, name, sizeof(name)));
                goto done;
            }
            Emit(s, tmp.data, tmp.size);
            free(tmp.data);
            break;
        case 'R':
        {
            uint32_t off = a[0], srcStride = a[1], dstStride = a[2], count = a[3], index = a[4];
            const int32_t *bitmap;
            uint32_t bits;
            uint8_t *record;

            if (index >= rc->bitmapCount || (uint64_t)off + (uint64_t)srcStride * count > b->romSize)
                goto badRange;
            bitmap = rc->bitmaps[index];
            bits = (uint32_t)bitmap[0];
            if ((uint64_t)bits > (uint64_t)dstStride * 8)
                goto badRange;
            record = malloc((dstStride ? dstStride : 1) + (size_t)srcStride);
            if (record == NULL)
            {
                Fail(b->error, b->errorSize, "not enough memory");
                goto done;
            }
            for (uint32_t k = 0; k < count; ++k)
            {
                const uint8_t *src = RomRead(b->rom, off + (size_t)k * srcStride, srcStride, record + dstStride);

                if (src == NULL)
                {
                    free(record);
                    goto readError;
                }

                memset(record, 0, dstStride);
                for (uint32_t i2 = 0; i2 < bits; ++i2)
                {
                    int32_t from = bitmap[1 + i2];
                    unsigned bit;

                    if (from == -1)
                        bit = 0;
                    else if (from == -2)
                        bit = 1;
                    else if (from < 0 || (uint32_t)from >= srcStride * 8u)
                        bit = 0;   /* out of the record: rejected below by the CRC */
                    else
                        bit = (src[from >> 3] >> (from & 7)) & 1;
                    if (bit)
                        record[i2 >> 3] |= (uint8_t)(1u << (i2 & 7));
                }
                Emit(s, record, dstStride);
            }
            free(record);
            break;
        }
        default:
            Fail(b->error, b->errorSize, "%s: unknown operation", FilePath(rc, f, name, sizeof(name)));
            goto done;
        }
        if (r.bad)
            break;
    }
    if (s->cancelled)
    {
        Fail(b->error, b->errorSize, "stopped");
        goto done;
    }
    if (s->ioError)
    {
        Fail(b->error, b->errorSize, "the SD card could not be written (is it full?)");
        goto done;
    }
    if (r.bad || s->overrun || s->pos != f->size || s->crc != f->crc)
    {
        Fail(b->error, b->errorSize, "%s does not match the expected result (size %lu/%lu, CRC %08lx/%08lx)",
             FilePath(rc, f, name, sizeof(name)), (unsigned long)s->pos, (unsigned long)f->size,
             (unsigned long)s->crc, (unsigned long)f->crc);
        goto done;
    }
    ok = true;
    goto done;
readError:
    Fail(b->error, b->errorSize, "the ROM could not be read from the SD card");
    goto done;
badRange:
    Fail(b->error, b->errorSize, "%s: an operation reaches outside the ROM or the recipe",
         FilePath(rc, f, name, sizeof(name)));
done:
    free(patches);
    return ok;
}

typedef struct
{
    uint64_t id, offset;
    const CtrRcbFile *file;
} Slot;

static int BySlotId(const void *a, const void *b)
{
    uint64_t x = ((const Slot *)a)->id, y = ((const Slot *)b)->id;
    return x < y ? -1 : x > y;
}

bool CtrRomBuild_WritePak(const CtrRcb *rc, CtrRomSource *rom, FILE *out,
                          CtrRomBuildProgress progress, void *context, char *error, size_t errorSize)
{
    Build b;
    Sink s;
    uint8_t head[64], *index;
    uint64_t cursor, dataOffset, done = 0;
    size_t indexSize = (size_t)rc->entryCount * CTR_PAK_ENTRY_BYTES;
    uint8_t zeros[PAK_ALIGN] = {0};
    Slot *slots = NULL;
    bool ok = false;

    memset(&b, 0, sizeof(b));
    b.rc = rc;
    b.rom = rom;
    b.romSize = rom->size;
    b.error = error;
    b.errorSize = errorSize;
    memset(&s, 0, sizeof(s));
    s.scratch = malloc(CHUNK);
    b.window = malloc(CHUNK);
    index = malloc(indexSize ? indexSize : 1);
    slots = malloc((rc->entryCount ? rc->entryCount : 1) * sizeof(*slots));
    if (s.scratch == NULL || b.window == NULL || index == NULL || slots == NULL)
    {
        Fail(error, errorSize, "not enough memory");
        goto done;
    }

    /* The inputs the intro scene is made from, in memory. */
    for (uint32_t i = 0; i < rc->inputCount; ++i)
    {
        const CtrRcbFile *f = &rc->files[i];

        b.inputs[i].data = malloc(f->size ? f->size : 1);
        b.inputs[i].size = f->size;
        if (b.inputs[i].data == NULL)
        {
            Fail(error, errorSize, "not enough memory");
            goto done;
        }
        s.file = NULL;
        s.mem = b.inputs[i].data;
        s.done = NULL;
        if (!BuildFile(&b, f, &s))
            goto done;
    }

    /* The index and header first: every size and CRC is known. The files
     * are written in the recipe's order; the index is sorted by id. */
    dataOffset = (64u + indexSize + PAK_ALIGN - 1) / PAK_ALIGN * PAK_ALIGN;
    cursor = dataOffset;
    for (uint32_t i = 0; i < rc->entryCount; ++i)
    {
        const CtrRcbFile *f = &rc->files[rc->inputCount + i];

        slots[i].id = f->id;
        slots[i].offset = cursor;
        slots[i].file = f;
        cursor = (cursor + f->size + PAK_ALIGN - 1) / PAK_ALIGN * PAK_ALIGN;
    }
    qsort(slots, rc->entryCount, sizeof(*slots), BySlotId);
    for (uint32_t i = 0; i < rc->entryCount; ++i)
    {
        const CtrRcbFile *f = slots[i].file;
        uint8_t *e = index + (size_t)i * CTR_PAK_ENTRY_BYTES;

        if (i > 0 && slots[i].id == slots[i - 1].id)
        {
            Fail(error, errorSize, "the recipe lists a file twice");
            goto done;
        }
        Put64(e, f->id);
        Put32(e + 8, f->type);
        Put32(e + 12, 0);
        Put64(e + 16, slots[i].offset);
        Put32(e + 24, f->size);
        Put32(e + 28, f->size);
        Put32(e + 32, f->crc);
        Put32(e + 36, 0);
    }
    memset(head, 0, sizeof(head));
    memcpy(head, "EM3DPAK", 8);
    Put32(head + 8, CTR_PAK_SCHEMA_VERSION);
    Put32(head + 12, rc->engineAbi);
    memcpy(head + 16, rc->romSha1, 20);
    Put32(head + 36, rc->entryCount);
    Put64(head + 40, 64);
    Put64(head + 48, dataOffset);
    Put32(head + 56, CtrPak_Crc32(0, index, indexSize));
    Put32(head + 60, CtrPak_Crc32(0, head, 60));
    if (fwrite(head, 1, 64, out) != 64 || fwrite(index, 1, indexSize, out) != indexSize)
    {
        Fail(error, errorSize, "the SD card could not be written (is it full?)");
        goto done;
    }
    for (uint64_t at = 64 + indexSize; at < dataOffset; ++at)
        fputc(0, out);

    s.file = out;
    s.mem = NULL;
    s.done = &done;
    s.progress = progress;
    s.context = context;
    s.total = rc->totalBytes;
    for (uint32_t i = 0; i < rc->entryCount; ++i)
    {
        const CtrRcbFile *f = &rc->files[rc->inputCount + i];
        size_t pad = (PAK_ALIGN - f->size % PAK_ALIGN) % PAK_ALIGN;

        if (!BuildFile(&b, f, &s))
            goto done;
        if (pad && fwrite(zeros, 1, pad, out) != pad)
        {
            Fail(error, errorSize, "the SD card could not be written (is it full?)");
            goto done;
        }
    }
    if (progress != NULL)
        progress(context, done, rc->totalBytes);
    ok = true;
done:
    for (int i = 0; i < 5; ++i)
        free(b.inputs[i].data);
    free(s.scratch);
    free(b.window);
    free(index);
    free(slots);
    return ok;
}
