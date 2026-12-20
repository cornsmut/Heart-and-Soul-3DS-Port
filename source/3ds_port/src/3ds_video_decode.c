#include <math.h>
#include <stdlib.h>

#include "3ds_video.h"

uint32_t CtrVideo_TextMapOffset(unsigned x, unsigned y, unsigned size)
{
    unsigned width = (size & 1) ? 64 : 32;
    unsigned height = (size & 2) ? 64 : 32;
    x &= width - 1;
    y &= height - 1;
    return (((y / 32) * (width / 32) + x / 32) * 1024
            + (y & 31) * 32 + (x & 31)) * 2;
}

uint32_t CtrVideo_Texel(unsigned x, unsigned y, unsigned width)
{
    unsigned morton = (x & 1) | ((y & 1) << 1) | ((x & 2) << 1)
                    | ((y & 2) << 2) | ((x & 4) << 2) | ((y & 4) << 3);
    return ((y / 8) * (width / 8) + x / 8) * 64 + morton;
}

/*
 * hns883: VIVID COLORS (ENHANCEMENTS, offered only in an emulator; Cornsmut
 * on the Retroid Pocket Duo's OLED screens, where the colours look dull).
 * GBA colours go through these tables (BGR555 and RGB565), the painted
 * pictures through CtrVideo_Vivid8. Off: no table, every colour as before.
 *
 * hns886: Fable's soft ceiling (claude/REPLY_FABLE_VIVID_COLORS.md section
 * 3), chosen by Cornsmut on the Duo from the hns885 test: saturation about
 * the colour's own grey that eases off before a channel reaches 0 or 1, no
 * contrast, greys unchanged. LOW 1.15, MEDIUM 1.35, HIGH 1.50. (hns883-884
 * clamped instead and added contrast: 20-48% of some screens were cut off.)
 */
static uint16_t *sVivid555, *sVivid565;
static int sVividLevel;
uint32_t gCtrVividGeneration;

#define VIVID_LEVELS 4

static void VividRgb(float *r, float *g, float *b)
{
    static const float saturation[VIVID_LEVELS] = {1.0f, 1.15f, 1.35f, 1.50f};
    const float knee = 0.75f;
    float s = saturation[sVividLevel];
    float y = 0.299f * *r + 0.587f * *g + 0.114f * *b;
    float d[3] = {*r - y, *g - y, *b - y};
    float lim = 1e9f;   /* how far it could go before a channel hits 0 or 1 */

    for (unsigned i = 0; i < 3; ++i)
    {
        if (d[i] > 1e-6f)       { float l = (1.0f - y) / d[i]; if (l < lim) lim = l; }
        else if (d[i] < -1e-6f) { float l = -y / d[i];         if (l < lim) lim = l; }
    }
    if (lim > 1e8f) return;   /* a grey: unchanged */
    if (lim < 1.0f) lim = 1.0f;
    float u = 1.0f / lim;     /* 0 = grey, 1 = as strong as the screen can show */
    float t = s * u;
    if (t > knee) t = knee + (1.0f - knee) * (1.0f - expf(-(t - knee) / (1.0f - knee)));
    if (t < u) t = u;         /* never weaker than it was */
    if (t > 1.0f) t = 1.0f;
    float k = t / u;
    float o[3] = {y + d[0] * k, y + d[1] * k, y + d[2] * k};

    *r = o[0] < 0 ? 0 : o[0] > 1 ? 1 : o[0];
    *g = o[1] < 0 ? 0 : o[1] > 1 ? 1 : o[1];
    *b = o[2] < 0 ? 0 : o[2] > 1 ? 1 : o[2];
}

int CtrVideo_VividLevel(void)
{
    return sVividLevel;
}

bool CtrVideo_SetVividLevel(int level)
{
    if (level < 0 || level >= VIVID_LEVELS) level = 0;
    if (level == sVividLevel) return true;
    if (level == 0)
    {
        free(sVivid555);
        free(sVivid565);
        sVivid555 = sVivid565 = NULL;
        sVividLevel = 0;
        ++gCtrVividGeneration;
        return true;
    }
    if (!sVivid555) sVivid555 = malloc(32768 * sizeof(uint16_t));
    if (!sVivid565) sVivid565 = malloc(65536 * sizeof(uint16_t));
    if (!sVivid555 || !sVivid565)
    {
        free(sVivid555);
        free(sVivid565);
        sVivid555 = sVivid565 = NULL;
        sVividLevel = 0;
        return false;
    }
    sVividLevel = level;
    for (unsigned c = 0; c < 32768; ++c)
    {
        float r = (c & 31) / 31.0f, g = ((c >> 5) & 31) / 31.0f, b = ((c >> 10) & 31) / 31.0f;

        VividRgb(&r, &g, &b);
        sVivid555[c] = (uint16_t)((unsigned)(r * 31 + 0.5f) | (unsigned)(g * 31 + 0.5f) << 5
                                  | (unsigned)(b * 31 + 0.5f) << 10);
    }
    for (unsigned c = 0; c < 65536; ++c)
    {
        float r = (c >> 11) / 31.0f, g = ((c >> 5) & 63) / 63.0f, b = (c & 31) / 31.0f;

        VividRgb(&r, &g, &b);
        sVivid565[c] = (uint16_t)((unsigned)(r * 31 + 0.5f) << 11 | (unsigned)(g * 63 + 0.5f) << 5
                                  | (unsigned)(b * 31 + 0.5f));
    }
    ++gCtrVividGeneration;
    return true;
}

uint16_t CtrVideo_Vivid565(uint16_t color)
{
    return sVivid565 ? sVivid565[color] : color;
}

void CtrVideo_Vivid8(uint8_t *rgb, size_t pixels)
{
    if (!sVividLevel) return;
    for (size_t i = 0; i < pixels; ++i, rgb += 3)
    {
        float r = rgb[0] / 255.0f, g = rgb[1] / 255.0f, b = rgb[2] / 255.0f;

        VividRgb(&r, &g, &b);
        rgb[0] = (uint8_t)(r * 255 + 0.5f);
        rgb[1] = (uint8_t)(g * 255 + 0.5f);
        rgb[2] = (uint8_t)(b * 255 + 0.5f);
    }
}

uint32_t CtrVideo_RGBA8(uint16_t color, bool opaque)
{
    if (sVivid555) color = sVivid555[color & 0x7fff];
    unsigned r = color & 31, g = (color >> 5) & 31, b = (color >> 10) & 31;
    r = (r << 3) | (r >> 2);
    g = (g << 3) | (g >> 2);
    b = (b << 3) | (b >> 2);
    /* PICA texture memory is ABGR bytes (little endian uint32 = RRGGBBAA). */
    return (r << 24) | (g << 16) | (b << 8) | (opaque ? 255 : 0);
}

uint16_t CtrVideo_RGBA5551(uint16_t color)
{
    if (sVivid555) color = sVivid555[color & 0x7fff];
    return CtrVideo_RGBA5551Raw(color);
}

uint16_t CtrVideo_RGBA5551Raw(uint16_t color)
{
    /* GBA BGR555 -> PICA RGBA5551, with no loss of source colour precision. */
    return ((color & 31) << 11) | ((color & 0x3e0) << 1)
         | ((color >> 9) & 0x3e) | 1;
}

unsigned CtrVideo_ObjTile(unsigned base, unsigned x, unsigned y,
                          unsigned width, bool color256, bool mapping1d)
{
    unsigned units = color256 ? 2 : 1;
    if (color256)
        base &= ~1u;
    return (base + y * (mapping1d ? width / 8 * units : 32) + x * units) & 1023;
}

int32_t CtrVideo_AffineReference(uint32_t value)
{
    value &= 0x0fffffff;
    return (value & 0x08000000) ? (int32_t)(value | 0xf0000000) : (int32_t)value;
}
