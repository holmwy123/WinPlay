/*
 * PadPilot console launcher.
 * Portable C + SDL3 renderer (GPU accelerated). Everything it allocates is
 * freed in launcher_close(), so it costs nothing while a game is running.
 */
#include "launcher.h"
#ifdef _WIN32
#include <windows.h>
#include <dwmapi.h>
#endif
#include <math.h>
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "third_party/stb_image.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "third_party/stb_truetype.h"
#include "logo_white_png.h"

/* ------------------------------------------------------------------ */
/*  Basics                                                             */
/* ------------------------------------------------------------------ */
typedef struct { float r, g, b, a; } RGBA;
static RGBA hexa(unsigned h, float a) { RGBA c = { ((h >> 16) & 255) / 255.f, ((h >> 8) & 255) / 255.f, (h & 255) / 255.f, a }; return c; }
static float clampf(float v, float a, float b) { return v < a ? a : v > b ? b : v; }
static float lerpf(float a, float b, float t) { return a + (b - a) * t; }
static float smooth(float t) { t = clampf(t, 0, 1); return t * t * (3 - 2 * t); }
static float approach(float cur, float target, float rate, float dt) {
    float v = cur + (target - cur) * (1 - expf(-rate * dt));
    return fabsf(target - v) < 0.002f ? target : v;      /* finish cleanly */
}

#define C_TEXT 0xF2F4F8
#define C_SUB  0xA9B0BF
#define C_DIM  0x6E7586
#define C_ACC1 0x7C5CFF
#define C_ACC2 0x3AB7FF
#define C_BG   0x0B0C10

static SDL_Window   *win;
static SDL_Renderer *ren;
static int   W, H;          /* pixels */
static float S;             /* scale vs 1080p */
static double now_t, prev_t;
static unsigned frameNo;

/* ------------------------------------------------------------------ */
/*  Fonts & text (stb_truetype, cached textures)                       */
/* ------------------------------------------------------------------ */
typedef struct { stbtt_fontinfo info; unsigned char *data; bool ok; } Font;
static Font fonts[4];      /* regular, semibold, bold, symbol */

typedef struct TextTex { char *s; int px, weight; SDL_Texture *t; int w, h, asc; int ix0, iy0, ix1, iy1; unsigned used; struct TextTex *next; } TextTex;
#define TT_BUCKETS 256
static TextTex *ttab[TT_BUCKETS];
static int ttCount;

static bool is_tool(const LGame *g) { return g && !strcmp(g->genre, "Tools"); }
static bool off_home(const LGame *g) { return g && ((g->flags & (GF_HIDDEN | GF_NOTINSTALLED)) || is_tool(g)); }   /* Home = installed games */
static unsigned hash_str(const char *s, unsigned h) { while (*s) h = (h ^ (unsigned char)*s++) * 16777619u; return h; }

static unsigned utf8_next(const char **p) {
    const unsigned char *s = (const unsigned char *)*p; unsigned c = *s;
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
    if (n == 1) { *p += 1; return c; }
    c &= (0xFF >> (n + 1));
    for (int i = 1; i < n; i++) { if ((s[i] & 0xC0) != 0x80) { *p += 1; return 0xFFFD; } c = (c << 6) | (s[i] & 0x3F); }
    *p += n; return c;
}

static Font *font_for(int weight, unsigned cp, int *glyph) {
    Font *f = &fonts[weight];
    if (f->ok) { int g = stbtt_FindGlyphIndex(&f->info, (int)cp); if (g) { *glyph = g; return f; } }
    for (int i = 0; i < 4; i++) if (fonts[i].ok) { int g = stbtt_FindGlyphIndex(&fonts[i].info, (int)cp); if (g) { *glyph = g; return &fonts[i]; } }
    *glyph = 0; return f->ok ? f : NULL;
}

static TextTex *text_get(const char *s, int px, int weight) {
    if (!s || !*s || px < 4) return NULL;
    unsigned h = hash_str(s, 2166136261u ^ (unsigned)(px * 31 + weight)) % TT_BUCKETS;
    for (TextTex *e = ttab[h]; e; e = e->next)
        if (e->px == px && e->weight == weight && strcmp(e->s, s) == 0) { e->used = frameNo; return e; }
    Font *base = fonts[weight].ok ? &fonts[weight] : NULL;
    if (!base || !base->ok) { for (int i = 0; i < 4; i++) if (fonts[i].ok) { base = &fonts[i]; break; } }
    if (!base || !base->ok) return NULL;
    float sc = stbtt_ScaleForMappingEmToPixels(&base->info, (float)px);
    int asc, desc, gap; stbtt_GetFontVMetrics(&base->info, &asc, &desc, &gap);
    int A = (int)ceilf(asc * sc), D = (int)ceilf(-desc * sc);
    /* measure */
    float x = 0; const char *p = s; int prevG = 0; Font *prevF = NULL;
    while (*p) {
        unsigned cp = utf8_next(&p); int g; Font *f = font_for(weight, cp, &g); if (!f) continue;
        float fs = stbtt_ScaleForMappingEmToPixels(&f->info, (float)px);
        if (prevF == f && prevG) x += stbtt_GetGlyphKernAdvance(&f->info, prevG, g) * fs;
        int adv, lsb; stbtt_GetGlyphHMetrics(&f->info, g, &adv, &lsb); x += adv * fs;
        prevG = g; prevF = f;
    }
    int tw = (int)ceilf(x) + 2, th = A + D + 2;
    unsigned char *mask = (unsigned char *)SDL_calloc((size_t)tw * th, 1);
    if (!mask) return NULL;
    x = 1; p = s; prevG = 0; prevF = NULL;
    while (*p) {
        unsigned cp = utf8_next(&p); int g; Font *f = font_for(weight, cp, &g); if (!f) continue;
        float fs = stbtt_ScaleForMappingEmToPixels(&f->info, (float)px);
        if (prevF == f && prevG) x += stbtt_GetGlyphKernAdvance(&f->info, prevG, g) * fs;
        int x0, y0, x1, y1; float sx = x - floorf(x);
        stbtt_GetGlyphBitmapBoxSubpixel(&f->info, g, fs, fs, sx, 0, &x0, &y0, &x1, &y1);
        int gw = x1 - x0, gh = y1 - y0;
        if (gw > 0 && gh > 0) {
            unsigned char *gb = (unsigned char *)SDL_malloc((size_t)gw * gh);
            if (gb) {
                stbtt_MakeGlyphBitmapSubpixel(&f->info, gb, gw, gh, gw, fs, fs, sx, 0, g);
                int ox = (int)floorf(x) + x0, oy = A + 1 + y0;
                for (int j = 0; j < gh; j++) for (int i = 0; i < gw; i++) {
                    int X = ox + i, Y = oy + j; if (X < 0 || Y < 0 || X >= tw || Y >= th) continue;
                    unsigned v = mask[Y * tw + X] + gb[j * gw + i]; mask[Y * tw + X] = (unsigned char)(v > 255 ? 255 : v);
                }
                SDL_free(gb);
            }
        }
        int adv, lsb; stbtt_GetGlyphHMetrics(&f->info, g, &adv, &lsb); x += adv * fs;
        prevG = g; prevF = f;
    }
    unsigned char *rgba = (unsigned char *)SDL_malloc((size_t)tw * th * 4);
    if (!rgba) { SDL_free(mask); return NULL; }
    int ix0 = tw, iy0 = th, ix1 = -1, iy1 = -1;           /* ink bounds, for optical centring */
    for (int y = 0; y < th; y++) for (int xx = 0; xx < tw; xx++) if (mask[y * tw + xx] > 40) {
        if (xx < ix0) ix0 = xx; if (xx > ix1) ix1 = xx; if (y < iy0) iy0 = y; if (y > iy1) iy1 = y; }
    for (int i = 0; i < tw * th; i++) {
        float c = mask[i] / 255.f; c = powf(c, 0.85f);       /* slightly bolder, smoother edges */
        rgba[i * 4 + 0] = rgba[i * 4 + 1] = rgba[i * 4 + 2] = 255; rgba[i * 4 + 3] = (unsigned char)(c * 255 + .5f);
    }
    SDL_free(mask);
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, tw, th);
    if (t) { SDL_UpdateTexture(t, NULL, rgba, tw * 4); SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND); SDL_SetTextureScaleMode(t, SDL_SCALEMODE_LINEAR); }
    SDL_free(rgba);
    if (!t) return NULL;
    TextTex *e = (TextTex *)SDL_calloc(1, sizeof *e);
    e->s = SDL_strdup(s); e->px = px; e->weight = weight; e->t = t; e->w = tw; e->h = th; e->asc = A + 1; e->used = frameNo;
    if (ix1 < 0) { ix0 = 0; iy0 = 0; ix1 = tw - 1; iy1 = th - 1; }
    e->ix0 = ix0; e->iy0 = iy0; e->ix1 = ix1; e->iy1 = iy1;
    e->next = ttab[h]; ttab[h] = e; ttCount++;
    return e;
}
static void text_gc(bool all) {
    for (int b = 0; b < TT_BUCKETS; b++) {
        TextTex **pp = &ttab[b];
        while (*pp) {
            TextTex *e = *pp;
            if (all || frameNo - e->used > 600) { *pp = e->next; SDL_DestroyTexture(e->t); SDL_free(e->s); SDL_free(e); ttCount--; }
            else pp = &e->next;
        }
    }
}
/* align: 0 left, 1 center, 2 right. y = top of the em box. Returns drawn width. */
static float text_draw(const char *s, float px, int weight, float x, float y, int align, RGBA c) {
    TextTex *t = text_get(s, (int)roundf(px), weight); if (!t || c.a <= 0.003f) return t ? (float)t->w : 0;
    float dx = align == 1 ? x - t->w / 2.f : align == 2 ? x - t->w : x;
    SDL_FRect d = { roundf(dx), roundf(y - t->asc + px * 0.93f), (float)t->w, (float)t->h };
    SDL_SetTextureColorModFloat(t->t, c.r, c.g, c.b); SDL_SetTextureAlphaModFloat(t->t, clampf(c.a, 0, 1));
    SDL_RenderTexture(ren, t->t, NULL, &d);
    return (float)t->w;
}
/* centre the visible ink (not the font's line box) on cx, cy - used for button letters and symbols */
static void text_draw_ink_center(const char *s, float px, int weight, float cx, float cy, RGBA c) {
    TextTex *t = text_get(s, (int)roundf(px), weight); if (!t || c.a <= 0.003f) return;
    float icx = (t->ix0 + t->ix1 + 1) * 0.5f, icy = (t->iy0 + t->iy1 + 1) * 0.5f;
    SDL_FRect d = { roundf(cx - icx), roundf(cy - icy), (float)t->w, (float)t->h };
    SDL_SetTextureColorModFloat(t->t, c.r, c.g, c.b); SDL_SetTextureAlphaModFloat(t->t, clampf(c.a, 0, 1));
    SDL_RenderTexture(ren, t->t, NULL, &d);
}
/* draw text rendered at its final size, scaled smoothly (no font-size steps during animations) */
static void text_draw_scaled(const char *s, float px, int weight, float x, float y, float scale, RGBA c) {
    TextTex *t = text_get(s, (int)roundf(px), weight); if (!t || c.a <= 0.003f) return;
    SDL_FRect d = { x, y + (px * 0.93f - t->asc) * scale, t->w * scale, t->h * scale };
    SDL_SetTextureColorModFloat(t->t, c.r, c.g, c.b); SDL_SetTextureAlphaModFloat(t->t, clampf(c.a, 0, 1));
    SDL_RenderTexture(ren, t->t, NULL, &d);
}
/* centre a word on its capital letters (so "Library" and "Home" sit level, ignoring the y's tail) */
static void text_draw_cap_center(const char *s, float px, int weight, float cx, float cy, RGBA c) {
    TextTex *t = text_get(s, (int)roundf(px), weight), *H = text_get("H", (int)roundf(px), weight);
    if (!t || !H || c.a <= 0.003f) return;
    float capMid = (H->iy0 + H->iy1 + 1) * 0.5f;              /* same baseline row in every texture of this size */
    float inkMidX = (t->ix0 + t->ix1 + 1) * 0.5f;
    SDL_FRect d = { roundf(cx - inkMidX), roundf(cy - capMid), (float)t->w, (float)t->h };
    SDL_SetTextureColorModFloat(t->t, c.r, c.g, c.b); SDL_SetTextureAlphaModFloat(t->t, clampf(c.a, 0, 1));
    SDL_RenderTexture(ren, t->t, NULL, &d);
}
static float text_w(const char *s, float px, int weight) { TextTex *t = text_get(s, (int)roundf(px), weight); return t ? (float)t->w - 2 : 0; }
/* shorten with an ellipsis to fit */
static void text_fit(char *out, size_t cap, const char *s, float px, int weight, float maxw) {
    SDL_strlcpy(out, s, cap);
    if (text_w(out, px, weight) <= maxw) return;
    size_t n = strlen(out);
    while (n > 1) {
        n--; while (n > 0 && ((unsigned char)out[n] & 0xC0) == 0x80) n--;
        out[n] = 0;
        char tmp[512]; SDL_snprintf(tmp, sizeof tmp, "%s\xE2\x80\xA6", out);
        if (text_w(tmp, px, weight) <= maxw) { SDL_strlcpy(out, tmp, cap); return; }
    }
}

/* ------------------------------------------------------------------ */
/*  Shape textures (anti-aliased rounded rects, glows), cached         */
/* ------------------------------------------------------------------ */
typedef struct ShapeTex { unsigned key; SDL_Texture *t; int w, h; unsigned used; struct ShapeTex *next; } ShapeTex;
static ShapeTex *shapes;

static float sd_rrect(float px, float py, float cx, float cy, float hw, float hh, float r) {
    float qx = fabsf(px - cx) - hw + r, qy = fabsf(py - cy) - hh + r;
    float ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0, in = qx > qy ? qx : qy; if (in > 0) in = 0;
    return sqrtf(ox * ox + oy * oy) + in - r;
}
/* white shape with alpha; colour is applied with colour-mod, gradients baked when g2 != 0 */
static SDL_Texture *shape_tex(int w, int h, float r, float feather, float stroke, unsigned top, unsigned bot) {
    if (w < 1 || h < 1) return NULL;
    unsigned key = 2166136261u;
    int vals[] = { w, h, (int)(r * 16), (int)(feather * 16), (int)(stroke * 16), (int)top, (int)bot };
    for (int i = 0; i < 7; i++) key = (key ^ (unsigned)vals[i]) * 16777619u;
    for (ShapeTex *e = shapes; e; e = e->next) if (e->key == key && e->w == w && e->h == h) { e->used = frameNo; return e->t; }
    unsigned char *px = (unsigned char *)SDL_malloc((size_t)w * h * 4); if (!px) return NULL;
    float pad = feather > 1.5f ? feather : 0;
    float bx = pad, by = pad, bw = w - 2 * pad, bh = h - 2 * pad;
    if (r > bw / 2) r = bw / 2; if (r > bh / 2) r = bh / 2;
    RGBA ct = hexa(top, 1), cb = hexa(bot, 1);
    for (int j = 0; j < h; j++) {
        float t = clampf((j + .5f - by) / (bh > 1 ? bh : 1), 0, 1);
        RGBA c = { lerpf(ct.r, cb.r, t), lerpf(ct.g, cb.g, t), lerpf(ct.b, cb.b, t), 1 };
        for (int i = 0; i < w; i++) {
            float d = sd_rrect(i + .5f, j + .5f, bx + bw / 2, by + bh / 2, bw / 2, bh / 2, r);
            float a;
            if (stroke > 0) a = clampf(0.5f - d, 0, 1) - clampf(0.5f - (d + stroke), 0, 1);
            else if (feather > 1.5f) { a = clampf(0.5f - d / feather, 0, 1); a = a * a * (3 - 2 * a); }
            else a = clampf(0.5f - d, 0, 1);
            unsigned char *o = px + ((size_t)j * w + i) * 4;
            o[0] = (unsigned char)(c.r * 255); o[1] = (unsigned char)(c.g * 255); o[2] = (unsigned char)(c.b * 255);
            o[3] = (unsigned char)(clampf(a, 0, 1) * 255 + .5f);
        }
    }
    SDL_Texture *tx = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (tx) { SDL_UpdateTexture(tx, NULL, px, w * 4); SDL_SetTextureBlendMode(tx, SDL_BLENDMODE_BLEND); SDL_SetTextureScaleMode(tx, SDL_SCALEMODE_LINEAR); }
    SDL_free(px);
    if (!tx) return NULL;
    ShapeTex *e = (ShapeTex *)SDL_calloc(1, sizeof *e);
    e->key = key; e->t = tx; e->w = w; e->h = h; e->used = frameNo; e->next = shapes; shapes = e;
    return tx;
}
static void shapes_gc(bool all) {
    ShapeTex **pp = &shapes;
    while (*pp) {
        ShapeTex *e = *pp;
        if (all || frameNo - e->used > 900) { *pp = e->next; SDL_DestroyTexture(e->t); SDL_free(e); } else pp = &e->next;
    }
}
/* draw a rounded rect at x,y,w,h (feather extends outside) */
static void draw_shape(float x, float y, float w, float h, float r, float feather, float stroke, unsigned top, unsigned bot, float alpha) {
    if (alpha <= 0.003f) return;
    float pad = feather > 1.5f ? feather : 0;
    int tw = (int)ceilf(w + pad * 2), th = (int)ceilf(h + pad * 2);
    SDL_Texture *t = shape_tex(tw, th, r, feather, stroke, top, bot); if (!t) return;
    SDL_SetTextureAlphaModFloat(t, clampf(alpha, 0, 1)); SDL_SetTextureColorModFloat(t, 1, 1, 1);
    SDL_FRect d = { x - pad, y - pad, (float)tw, (float)th };
    SDL_RenderTexture(ren, t, NULL, &d);
}
/* like draw_shape, but the shape is rasterised once at full size and scaled while animating */
static void draw_shape_scaled(float x, float y, float w, float h, float r, float feather, float stroke, unsigned top, unsigned bot, float alpha, float sc) {
    if (alpha <= 0.003f) return;
    float pad = feather > 1.5f ? feather : 0;
    int tw = (int)ceilf(w + pad * 2), th = (int)ceilf(h + pad * 2);
    SDL_Texture *t = shape_tex(tw, th, r, feather, stroke, top, bot); if (!t) return;
    SDL_SetTextureAlphaModFloat(t, clampf(alpha, 0, 1)); SDL_SetTextureColorModFloat(t, 1, 1, 1);
    SDL_FRect d = { x - pad * sc, y - pad * sc, tw * sc, th * sc };
    SDL_RenderTexture(ren, t, NULL, &d);
}
static void fill_rect(float x, float y, float w, float h, RGBA c) {
    SDL_SetRenderDrawColorFloat(ren, c.r, c.g, c.b, c.a);
    SDL_FRect r = { x, y, w, h }; SDL_RenderFillRect(ren, &r);
}

/* ------------------------------------------------------------------ */
/*  Images                                                             */
/* ------------------------------------------------------------------ */
static unsigned char *load_rgba(const char *path, int *w, int *h) {
    size_t sz = 0; void *buf = SDL_LoadFile(path, &sz);
    if (!buf) return NULL;
    int n; unsigned char *px = stbi_load_from_memory((const unsigned char *)buf, (int)sz, w, h, &n, 4);
    SDL_free(buf);
    return px;
}
/* area-average resample with "cover" crop (fills dw x dh, cropping overflow) */
static unsigned char *resample_cover(const unsigned char *src, int sw, int sh, int dw, int dh, float anchorY) {
    unsigned char *dst = (unsigned char *)SDL_malloc((size_t)dw * dh * 4); if (!dst) return NULL;
    float scale = fmaxf((float)dw / sw, (float)dh / sh);
    float cw = dw / scale, ch = dh / scale;               /* crop size in source pixels */
    float cx0 = (sw - cw) * 0.5f, cy0 = (sh - ch) * anchorY;
    float fx = cw / dw, fy = ch / dh;
    for (int j = 0; j < dh; j++) {
        float sy0 = cy0 + j * fy, sy1 = sy0 + fy;
        int y0 = (int)sy0, y1 = (int)ceilf(sy1); if (y1 > sh) y1 = sh; if (y0 < 0) y0 = 0; if (y1 <= y0) y1 = y0 + 1;
        for (int i = 0; i < dw; i++) {
            float sx0 = cx0 + i * fx, sx1 = sx0 + fx;
            int x0 = (int)sx0, x1 = (int)ceilf(sx1); if (x1 > sw) x1 = sw; if (x0 < 0) x0 = 0; if (x1 <= x0) x1 = x0 + 1;
            /* box filter (step to bound cost for huge downscales) */
            int stepx = (x1 - x0) > 6 ? (x1 - x0) / 6 : 1, stepy = (y1 - y0) > 6 ? (y1 - y0) / 6 : 1;
            float acc[4] = { 0 }; int n = 0;
            for (int y = y0; y < y1 && y < sh; y += stepy) for (int x = x0; x < x1 && x < sw; x += stepx) {
                const unsigned char *p = src + ((size_t)y * sw + x) * 4;
                acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]; acc[3] += p[3]; n++;
            }
            unsigned char *o = dst + ((size_t)j * dw + i) * 4;
            for (int k = 0; k < 4; k++) o[k] = (unsigned char)(n ? acc[k] / n : 0);
        }
    }
    return dst;
}
static void round_corners(unsigned char *px, int w, int h, float r) {
    for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
        float d = sd_rrect(i + .5f, j + .5f, w / 2.f, h / 2.f, w / 2.f, h / 2.f, r);
        float a = clampf(0.5f - d, 0, 1);
        if (a < 1) px[((size_t)j * w + i) * 4 + 3] = (unsigned char)(px[((size_t)j * w + i) * 4 + 3] * a);
    }
}
static void box_blur(unsigned char *px, int w, int h, int r) {
    unsigned char *tmp = (unsigned char *)SDL_malloc((size_t)w * h * 4); if (!tmp) return;
    for (int pass = 0; pass < 3; pass++) {
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {         /* horizontal */
            int acc[3] = { 0 }, n = 0;
            for (int k = -r; k <= r; k++) { int x = i + k; if (x < 0) x = 0; if (x >= w) x = w - 1; const unsigned char *p = px + ((size_t)j * w + x) * 4; acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]; n++; }
            unsigned char *o = tmp + ((size_t)j * w + i) * 4; o[0] = (unsigned char)(acc[0] / n); o[1] = (unsigned char)(acc[1] / n); o[2] = (unsigned char)(acc[2] / n); o[3] = 255;
        }
        for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {         /* vertical */
            int acc[3] = { 0 }, n = 0;
            for (int k = -r; k <= r; k++) { int y = j + k; if (y < 0) y = 0; if (y >= h) y = h - 1; const unsigned char *p = tmp + ((size_t)y * w + i) * 4; acc[0] += p[0]; acc[1] += p[1]; acc[2] += p[2]; n++; }
            unsigned char *o = px + ((size_t)j * w + i) * 4; o[0] = (unsigned char)(acc[0] / n); o[1] = (unsigned char)(acc[1] / n); o[2] = (unsigned char)(acc[2] / n); o[3] = 255;
        }
    }
    SDL_free(tmp);
}
static SDL_Texture *upload(unsigned char *px, int w, int h, bool linear) {
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (!t) return NULL;
    SDL_UpdateTexture(t, NULL, px, w * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(t, linear ? SDL_SCALEMODE_LINEAR : SDL_SCALEMODE_NEAREST);
    return t;
}
static void hue_rgb(float hdeg, float s, float v, float *r, float *g, float *b) {
    float c = v * s, hp = fmodf(hdeg / 60.f, 6), x = c * (1 - fabsf(fmodf(hp, 2) - 1)), m = v - c;
    float R = 0, G = 0, B = 0;
    if (hp < 1) { R = c; G = x; } else if (hp < 2) { R = x; G = c; } else if (hp < 3) { G = c; B = x; }
    else if (hp < 4) { G = x; B = c; } else if (hp < 5) { R = x; B = c; } else { R = c; B = x; }
    *r = R + m; *g = G + m; *b = B + m;
}

/* ------------------------------------------------------------------ */
/*  Library state                                                      */
/* ------------------------------------------------------------------ */
typedef struct {
    float hov;                                /* mouse hover outline, 0..1 */
    SDL_Texture *gcover; int gcoverState;     /* library-size cover (sharper, corners that match the outline) */
    SDL_Texture *thumb; int thumbState;       /* small 16:9 picture for the downloads list (0 none, 1 ready, 3 loading) */
    SDL_Texture *cover; int coverState;       /* 0 none, 1 real art, 2 placeholder, 3 waiting for the loader */
    unsigned coverGen;
    float sel, gsel;                           /* selection animation 0..1 (home row, library grid) */
    unsigned keepFrame;                        /* still wanted on screen this frame */
    SDL_FRect rect; unsigned rectFrame;        /* where it was last drawn (mouse clicks) */
} Slot;
static Slot *slots; static int nSlots;
static int   sel; static float scroll;
static int   coverW, coverH;                   /* full (selected) size in px */
static int   layoutAtOpen; static float coverRad;   /* corner radius of a full-size cover (rounder in the carousel, like MCON) */

typedef struct { SDL_Texture *blur, *hero, *accent; int idx; float alpha; float lumL, lumR; } Backdrop;
static Backdrop bgCur, bgPrev;
static double selChangedAt; static int bgRequested = -1;
static unsigned lastGen;

static SDL_Texture *texVGrad, *texHGrad, *texLogo; static int logoW = 1, logoH = 1;

/* UI state */
static int    mode;                 /* 0 browse, 1 power menu, 2 starting */
static float  openT;                /* 0..1 open animation */
static float  powerT; static int powerSel;
static double startAt; static int startIdx; static bool launchCalled;
static float  titleT; static int titleIdx = -1;
static LInput prevIn; static double repeatAt; static int repeatDir;
static bool   isOpen;

/* tabs: 0 = Home (recent row), 1 = Library (A-Z grid) */
static int tab; static float tabT;
static int topFocus;                 /* 0 = content, 1 Home tab, 2 Library tab, 3 downloads, 4 controllers, 5 settings (D-pad up) */
static SDL_FRect tabRects[2];
static int *order, *posOf;          /* library order (alphabetical) and its inverse */
static int gridSel, gridCols = 1; static float gridScroll, gridScrollTarget;   /* scroll is in pixels */
/* sorting: 0 A-Z (one list), others are grouped with a header per group */
static int sortMode;
static const char *SORT_NAMES[] = { "A\xE2\x80\x93Z", "Platform", "Genre", "Recently Played", "Most Played", "Play Style" };
#define N_SORTS 6
typedef struct { int start, count; float y; } GRow;
static GRow *grows; static int nGRows, *rowOf;
typedef struct { char name[64]; int count; float y; } GGroup;
static GGroup ggroups[96]; static int nGGroups;
static int *groupOf;                 /* group of each position */
static float gridContentH;
static SDL_FRect sortRect;
/* settings screen (mode 3) */
static LSetting *sets; static int nSets, setSel; static float setT;
static int setGame = -1;                 /* -1 = app settings, otherwise the game whose options are open */
static bool needReorder, reorderKeepMenu = true; static char reorderId[96];
/* art picker (mode 6) */
#define MAX_PICK 40
static LArtOpt pick[MAX_PICK]; static int nPick, pickSel, pickKind, pickGame; static bool pickDone; static float pickT, pickScroll;
static SDL_Texture *pickTex[MAX_PICK]; static char pickLoaded[MAX_PICK][600]; static int pickSession; static bool pickChosen;
static unsigned artSeq;
static int homeN;                        /* games shown on Home (hidden ones are left off) */
static SDL_FRect setRows[32], setPanel;
static SDL_Texture *iconTex[6]; static int iconSize[6];
static SDL_FRect dlPanel, dlRows[64];
static LDownload dls[64]; static int nDl, nDlActive, dlSel; static float dlT, dlScroll; static SDL_FRect dlRect;
typedef struct { char lab[8]; unsigned col; int D; SDL_Texture *t; } Badge;
static Badge badges[16]; static int nBadges;


enum { P_DESKTOP, P_SETTINGS, P_QUICK, P_SLEEP, P_RESTART, P_SHUTDOWN, P_CANCEL, P_RESUME, P_STOP, P_INSTALL, P_CONTROLLERS };
static const char *powerLabel[12]; static int powerAct[12]; static int N_POWER = 0;
static char quickLabel[64];
static char powerTitle[160] = "Power";
static void build_power_menu(void) {
    N_POWER = 0;
    SDL_strlcpy(powerTitle, "Power", sizeof powerTitle);
    if (plat_running_game() >= 0) {      /* a game is running: getting back to it (or stopping it) comes first */
        powerLabel[N_POWER] = "Resume Game"; powerAct[N_POWER++] = P_RESUME;
        powerLabel[N_POWER] = "Stop Game"; powerAct[N_POWER++] = P_STOP;
    }
    const char *q = plat_quick_app_name();
    powerLabel[N_POWER] = "Go to Desktop"; powerAct[N_POWER++] = P_DESKTOP;
    if (q && *q) { SDL_snprintf(quickLabel, sizeof quickLabel, "%s", q); powerLabel[N_POWER] = quickLabel; powerAct[N_POWER++] = P_QUICK; }
    powerLabel[N_POWER] = "Controllers"; powerAct[N_POWER++] = P_CONTROLLERS;
    powerLabel[N_POWER] = "Settings"; powerAct[N_POWER++] = P_SETTINGS;
    powerLabel[N_POWER] = "Sleep"; powerAct[N_POWER++] = P_SLEEP;
    powerLabel[N_POWER] = "Restart"; powerAct[N_POWER++] = P_RESTART;
    powerLabel[N_POWER] = "Shut Down"; powerAct[N_POWER++] = P_SHUTDOWN;
    powerLabel[N_POWER] = "Cancel"; powerAct[N_POWER++] = P_CANCEL;
}
/* A on a game that isn't installed: install it (through its store) */
static int installIdx = -1;
static float ctlT;
static void hint_bar(const int *glyphs, const char **labels, int n, float alpha);
/* Controllers, Nintendo style: big player cards (1-4, and 5-8 only when more than four controllers are
   connected). "Change Order": everyone presses L + R on their controller in turn. Player 1 controls WinPlay. */
static void draw_controllers(float p) {
    LPad pads[16]; int n = plat_pads(pads, 16);
    bool re = plat_pads_reordering();
    int maxPl = 0; for (int k = 0; k < n; k++) if (pads[k].player > maxPl) maxPl = pads[k].player;
    int slots = (n > 4 || maxPl > 4) ? 8 : 4, rows = slots / 4;
    fill_rect(0, 0, (float)W, (float)H, hexa(0x0B0C10, 0.985f * p));
    float sc = 0.96f + 0.04f * p;
    /* heading */
    const char *title = re ? "Press  L + R  on the controller you want to use" : "Controllers";
    float gap0 = 22 * S, cw0 = fminf(250 * S, (W - 160 * S - 3 * gap0) / 4), ch0 = rows == 1 ? cw0 * 1.18f : cw0 * 0.92f;
    float blockH = 120 * S + rows * ch0 + (rows - 1) * gap0 + 60 * S;      /* heading + cards + footer */
    float ty = (H - 90 * S - blockH) / 2 + 20 * S;                         /* centred above the hint bar */
    float tw = text_w(title, 38 * S, 2);
    text_draw_scaled(title, 38 * S, 2, W / 2.f - tw * sc / 2, ty, sc, hexa(C_TEXT, p));
    const char *sub = re ? "The first to press is Player 1, the next is Player 2, and so on"
                         : "Player 1 controls WinPlay. Steam and your games use this order.";
    float sw = text_w(sub, 22 * S, 0);
    text_draw_scaled(sub, 22 * S, 0, W / 2.f - sw * sc / 2, ty + 56 * S, sc, hexa(C_SUB, p));
    /* cards */
    float gap = 22 * S, cw = fminf(250 * S, (W - 160 * S - 3 * gap) / 4), ch = rows == 1 ? cw * 1.18f : cw * 0.92f;
    float gx = W / 2.f - (4 * cw + 3 * gap) / 2, gy = ty + 120 * S;
    for (int slot = 1; slot <= slots; slot++) {
        const LPad *pd = NULL; for (int k = 0; k < n; k++) if (pads[k].player == slot) pd = &pads[k];
        int col = (slot - 1) % 4, row = (slot - 1) / 4;
        float x = gx + col * (cw + gap), y = gy + row * (ch + gap);
        if (pd) {
            draw_shape(x, y, cw, ch, 22 * S, 1, 0, 0x2A2F3C, 0x1E222C, p);
            if (pd->justSet) draw_shape(x, y, cw, ch, 22 * S, 1, 0, C_ACC1, C_ACC2, 0.35f * p);
            draw_shape(x, y, cw, ch, 22 * S, 1, (pd->you ? 3.0f : 1.4f) * S, pd->you ? C_ACC1 : 0xffffff, pd->you ? C_ACC2 : 0xffffff, (pd->you ? 1.0f : 0.14f) * p);
        } else {
            draw_shape(x, y, cw, ch, 22 * S, 1, 0, 0x15171D, 0x15171D, p);
            draw_shape(x, y, cw, ch, 22 * S, 1, 1.6f * S, 0x6E7586, 0x6E7586, 0.35f * p);
        }
        /* player number, top-left */
        char num[4]; SDL_snprintf(num, sizeof num, "%d", slot);
        float ns = (rows == 1 ? 46 : 36) * S;
        text_draw(num, ns, 2, x + 22 * S, y + 14 * S, 0, hexa(pd ? 0xffffff : C_DIM, (pd ? 1.0f : 0.8f) * p));
        if (!pd) {
            const char *e = re ? "Press L + R" : "Empty";
            text_draw_ink_center(e, 21 * S, 1, x + cw / 2, y + ch / 2 + 10 * S, hexa(C_DIM, 0.85f * p));
            continue;
        }
        /* controller picture (the WinPlay pad), brand, name, battery */
        if (texLogo) {
            float lh = ch * (rows == 1 ? 0.24f : 0.22f), lw = lh * logoW / logoH;
            SDL_FRect d = { x + cw / 2 - lw / 2, y + ch * (rows == 1 ? 0.30f : 0.24f), lw, lh };
            SDL_SetTextureAlphaModFloat(texLogo, 0.9f * p); SDL_RenderTexture(ren, texLogo, NULL, &d); SDL_SetTextureAlphaModFloat(texLogo, 1);
        }
        float by = y + ch * (rows == 1 ? 0.62f : 0.60f);
        float bw = text_w(pd->brand, 16 * S, 2) + 22 * S, bh = 28 * S;
        draw_shape(x + cw / 2 - bw / 2, by, bw, bh, bh / 2, 1, 0, 0x3A4050, 0x3A4050, p);
        text_draw_ink_center(pd->brand, 16 * S, 2, x + cw / 2, by + bh / 2, hexa(0xffffff, p));
        char nm[64]; SDL_snprintf(nm, sizeof nm, "%s", pd->name);
        while (strlen(nm) > 4 && text_w(nm, 18 * S, 1) > cw - 28 * S) { size_t L = strlen(nm); nm[L - 1] = 0; if (L > 4) SDL_strlcpy(nm + L - 4, "...", 4); }
        text_draw_ink_center(nm, 18 * S, 1, x + cw / 2, by + bh + 26 * S, hexa(C_TEXT, p));
        char right[24] = "";
        if (pd->wired) SDL_strlcpy(right, "Wired", sizeof right); else if (pd->battery >= 0) SDL_snprintf(right, sizeof right, "%d%%", pd->battery);
        if (right[0]) text_draw(right, 17 * S, 0, x + cw - 18 * S, y + 22 * S, 2, hexa(C_SUB, p));
        if (pd->you) text_draw_ink_center("Controls WinPlay", 15 * S, 2, x + cw / 2, y + ch - 22 * S, hexa(C_ACC2, p));
    }
    int waiting = 0; for (int k = 0; k < n; k++) if (!pads[k].player) waiting++;
    float fy = gy + rows * (ch + gap) + 18 * S;
    if (re) {
        char w[96];
        if (waiting) SDL_snprintf(w, sizeof w, "%d controller%s still to press L + R  \xE2\x80\xA2  Press A when you're ready", waiting, waiting == 1 ? "" : "s");
        else SDL_strlcpy(w, "Everyone's in", sizeof w);
        float ww = text_w(w, 21 * S, 0); text_draw(w, 21 * S, 0, W / 2.f - ww / 2, fy, 0, hexa(C_SUB, p));
        int gl[] = { 0, 1 }; const char *lb[] = { "Done", "Cancel" }; hint_bar(gl, lb, 2, p);
    } else { int gl[] = { 0, 1 }; const char *lb[] = { "Change Order", "Back" }; hint_bar(gl, lb, 2, p); }
}
static void build_install_menu(int gi) {
    const LGame *g = plat_game(gi);
    N_POWER = 0; installIdx = gi;
    SDL_snprintf(powerTitle, sizeof powerTitle, "%s", g ? g->name : "Install");
    powerLabel[N_POWER] = "Install"; powerAct[N_POWER++] = P_INSTALL;
    powerLabel[N_POWER] = "Cancel"; powerAct[N_POWER++] = P_CANCEL;
}
/* A on the game that's running: get back into it, or stop it */
static void build_running_menu(int gi) {
    const LGame *g = plat_game(gi);
    N_POWER = 0;
    SDL_snprintf(powerTitle, sizeof powerTitle, "%s", g ? g->name : "Now Playing");
    powerLabel[N_POWER] = "Resume"; powerAct[N_POWER++] = P_RESUME;
    powerLabel[N_POWER] = "Stop Game"; powerAct[N_POWER++] = P_STOP;
    powerLabel[N_POWER] = "Cancel"; powerAct[N_POWER++] = P_CANCEL;
}

/* ---- background image loader: decoding, resizing and blurring never block a frame ---- */
enum { JOB_COVER, JOB_BACKDROP, JOB_THUMB, JOB_PICK, JOB_GCOVER };
typedef struct { int kind, idx, prio; unsigned gen; char cover[1024], hero[1024], name[256]; } Job;
typedef struct { int kind, idx; unsigned gen; int state; unsigned char *a; int aw, ah; unsigned char *b; int bw, bh; float lumL, lumR; unsigned char acc[6 * 4 * 4]; } Done;
#define QCAP 64
static Job  jobs[QCAP]; static int nJobs;
static Done done[QCAP]; static int nDone;
static SDL_Mutex *qm; static SDL_Condition *qc; static SDL_Thread *qt;
static SDL_AtomicInt qQuit;
static int jW, jH, jCW, jCH, jTW, jTH; static float jS, jRad;
static int pendingCovers;

static unsigned char *placeholder_px(const char *name, int w, int h2, float s) {
    unsigned hs = hash_str(name, 2166136261u);
    float hue = (float)(hs % 360), r1, g1, b1, r2, g2, b2;
    hue_rgb(hue, 0.62f, 0.62f, &r1, &g1, &b1);
    hue_rgb(fmodf(hue + 50, 360), 0.70f, 0.22f, &r2, &g2, &b2);
    unsigned char *px = (unsigned char *)SDL_malloc((size_t)w * h2 * 4); if (!px) return NULL;
    for (int j = 0; j < h2; j++) for (int k = 0; k < w; k++) {
        float t = (j * 0.8f + k * 0.4f) / (h2 * 0.8f + w * 0.4f);
        float dx = (k - w * 0.7f) / w, dy = (j - h2 * 0.28f) / h2, l = expf(-(dx * dx + dy * dy) * 9) * 0.35f;
        unsigned char *o = px + ((size_t)j * w + k) * 4;
        float c[3] = { lerpf(r1, r2, t) + l, lerpf(g1, g2, t) + l, lerpf(b1, b2, t) + l };
        for (int q = 0; q < 3; q++) o[q] = (unsigned char)(clampf(c[q], 0, 1) * 255);
        o[3] = 255;
    }
    round_corners(px, w, h2, 14 * s);
    return px;
}
static int loader_main(void *u) {
    (void)u;
    for (;;) {
        SDL_LockMutex(qm);
        while (!nJobs && !SDL_GetAtomicInt(&qQuit)) SDL_WaitCondition(qc, qm);
        if (SDL_GetAtomicInt(&qQuit)) { SDL_UnlockMutex(qm); break; }
        int best = 0, bestD = 1 << 30;
        for (int i = 0; i < nJobs; i++) {               /* backdrop first, then covers closest to what you're looking at */
            int d = jobs[i].kind == JOB_BACKDROP ? -1 : jobs[i].kind == JOB_THUMB || jobs[i].kind == JOB_PICK ? 0 : jobs[i].prio;
            if (d < bestD) { bestD = d; best = i; }
        }
        Job j = jobs[best]; jobs[best] = jobs[--nJobs];
        SDL_UnlockMutex(qm);

        Done r; memset(&r, 0, sizeof r); r.kind = j.kind; r.idx = j.idx; r.gen = j.gen;
        if (j.kind == JOB_COVER) {
            int w, h; unsigned char *src = j.cover[0] ? load_rgba(j.cover, &w, &h) : NULL;
            if (src) {
                r.a = resample_cover(src, w, h, jCW, jCH, 0.5f); stbi_image_free(src);
                if (r.a) { round_corners(r.a, jCW, jCH, jRad); r.aw = jCW; r.ah = jCH; r.state = 1; }
            }
            if (!r.a) { r.a = placeholder_px(j.name, jCW, jCH, jS); r.aw = jCW; r.ah = jCH; r.state = 2; }
        } else if (j.kind == JOB_GCOVER) {
            int w, h; unsigned char *src = j.cover[0] ? load_rgba(j.cover, &w, &h) : NULL;
            if (src) {
                r.a = resample_cover(src, w, h, jTW, jTH, 0.5f); stbi_image_free(src);
                if (r.a) { round_corners(r.a, jTW, jTH, 14 * jS); r.aw = jTW; r.ah = jTH; r.state = 1; }
            }
        } else if (j.kind == JOB_PICK) {           /* art picker preview: j.cover = file, prio = 0 cover / 1 wide */
            int w = 0, h = 0; unsigned char *src = load_rgba(j.cover, &w, &h);
            int tw = j.prio ? (int)(288 * jS) : (int)(150 * jS), th = j.prio ? (int)(162 * jS) : (int)(225 * jS);
            if (src) { r.a = resample_cover(src, w, h, tw, th, 0.5f); stbi_image_free(src); if (r.a) { round_corners(r.a, tw, th, 10 * jS); r.aw = tw; r.ah = th; } }
            r.state = (int)j.gen;                  /* picker session */
        } else if (j.kind == JOB_THUMB) {
            int w = 0, h = 0; unsigned char *src = j.hero[0] ? load_rgba(j.hero, &w, &h) : NULL;
            if (!src && j.cover[0]) src = load_rgba(j.cover, &w, &h);
            int tw = (int)(128 * jS), th = (int)(72 * jS);
            if (src) { r.a = resample_cover(src, w, h, tw, th, 0.3f); stbi_image_free(src); }
            if (!r.a) r.a = placeholder_px(j.name, tw, th, jS * 0.6f);
            else round_corners(r.a, tw, th, 8 * jS);
            if (r.a) { r.aw = tw; r.ah = th; }
        } else {
            int w = 0, h = 0; unsigned char *src = j.hero[0] ? load_rgba(j.hero, &w, &h) : NULL;
            bool fromHero = src != NULL;
            if (!src && j.cover[0]) src = load_rgba(j.cover, &w, &h);
            if (src) {
                int bw = 192, bh = (int)(192.f * jH / jW);
                r.a = resample_cover(src, w, h, bw, bh, 0.35f);
                if (r.a) { box_blur(r.a, bw, bh, 6); r.aw = bw; r.ah = bh; }
                if (fromHero) {
                    int hw = jW, hh = (int)(jH * 0.66f);
                    r.b = resample_cover(src, w, h, hw, hh, 0.3f);
                    if (r.b) {
                        for (int y = 0; y < hh; y++) for (int x = 0; x < hw; x++) {
                            float fy = 1 - smooth((y / (float)hh - 0.45f) / 0.55f), fx = smooth((x / (float)hw - 0.05f) / 0.45f);
                            r.b[((size_t)y * hw + x) * 4 + 3] = (unsigned char)(255 * fy * (0.35f + 0.65f * fx));
                        }
                        r.bw = hw; r.bh = hh;
                    }
                }
                stbi_image_free(src);
            } else {                                     /* no art yet: colour wash from the name */
                unsigned hs = hash_str(j.name, 2166136261u); float rr, gg, bb;
                hue_rgb((float)(hs % 360), 0.6f, 0.35f, &rr, &gg, &bb);
                r.a = (unsigned char *)SDL_malloc(64); r.aw = r.ah = 4;
                if (r.a) for (int k = 0; k < 16; k++) {
                    float t = (k % 4) / 3.f * 0.6f + (k / 4) / 3.f * 0.4f;
                    r.a[k*4] = (unsigned char)(rr * (1 - t * 0.7f) * 255); r.a[k*4+1] = (unsigned char)(gg * (1 - t * 0.7f) * 255);
                    r.a[k*4+2] = (unsigned char)(bb * (1 - t * 0.7f) * 255); r.a[k*4+3] = 255;
                }
            }
        }
        if (j.kind == JOB_BACKDROP && r.a) {   /* 6x4 colour averages: the carousel's soft "accent" background */
            for (int gy = 0; gy < 4; gy++) for (int gx = 0; gx < 6; gx++) {
                double t[3] = { 0, 0, 0 }; int n = 0;
                int x0 = gx * r.aw / 6, x1 = (gx + 1) * r.aw / 6, y0 = gy * r.ah / 4, y1 = (gy + 1) * r.ah / 4;
                for (int yy = y0; yy < y1; yy += 3) for (int xx = x0; xx < x1; xx += 3) { const unsigned char *pp = r.a + ((size_t)yy * r.aw + xx) * 4; t[0] += pp[0]; t[1] += pp[1]; t[2] += pp[2]; n++; }
                unsigned char *o = r.acc + (gy * 6 + gx) * 4;
                for (int c = 0; c < 3; c++) o[c] = (unsigned char)(n ? t[c] / n : 0); o[3] = 255;
            }
        }
        if (j.kind == JOB_BACKDROP && r.a) {
            /* how bright will the screen be behind the top bar? (same mix as draw_backdrop + overlays) */
            for (int side = 0; side < 2; side++) {
                double sum = 0; int n = 0;
                float x0 = side ? 0.70f : 0.0f, x1 = side ? 1.0f : 0.30f;
                for (int sy = 0; sy < 8; sy++) for (int sx = 0; sx < 16; sx++) {
                    float u = x0 + (x1 - x0) * (sx + 0.5f) / 16, v = 0.12f * (sy + 0.5f) / 8;
                    int bx = (int)(u * (r.aw - 1)), by = (int)(v * (r.ah - 1));
                    const unsigned char *bp = r.a + ((size_t)by * r.aw + bx) * 4;
                    float lum = (0.2126f * bp[0] + 0.7152f * bp[1] + 0.0722f * bp[2]) / 255.f * 0.62f;
                    if (r.b) {
                        int hx = (int)(u * (r.bw - 1)), hy = (int)(v / 0.66f * (r.bh - 1));
                        const unsigned char *hp = r.b + ((size_t)hy * r.bw + hx) * 4;
                        float ha = hp[3] / 255.f * 0.92f, hl = (0.2126f * hp[0] + 0.7152f * hp[1] + 0.0722f * hp[2]) / 255.f * 0.95f;
                        lum = hl * ha + lum * (1 - ha);
                    }
                    lum *= 0.75f;                                    /* top darkening gradient */
                    if (!side) lum *= 1 - 0.78f * (1 - smooth(u / 0.62f)) * 0.75f;   /* left vignette (covers 75% width) */
                    sum += lum; n++;
                }
                if (side) r.lumR = (float)(sum / n); else r.lumL = (float)(sum / n);
            }
        }
        SDL_LockMutex(qm);
        if (nDone < QCAP) done[nDone++] = r; else { SDL_free(r.a); SDL_free(r.b); }
        SDL_UnlockMutex(qm);
    }
    return 0;
}
static void loader_start(void) {
    qm = SDL_CreateMutex(); qc = SDL_CreateCondition();
    SDL_SetAtomicInt(&qQuit, 0); nJobs = nDone = 0; pendingCovers = 0;
    jW = W; jH = H; jCW = coverW; jCH = coverH; jS = S; jRad = coverRad; jTW = (int)(164 * S); jTH = (int)(164 * S * 1.5f);
    qt = SDL_CreateThread(loader_main, "padpilot-art", NULL);
}
static void loader_stop(void) {
    if (!qt) return;
    SDL_SetAtomicInt(&qQuit, 1);
    SDL_LockMutex(qm); SDL_SignalCondition(qc); SDL_UnlockMutex(qm);
    SDL_WaitThread(qt, NULL); qt = NULL;
    for (int i = 0; i < nDone; i++) { SDL_free(done[i].a); SDL_free(done[i].b); }
    nDone = nJobs = 0;
    SDL_DestroyCondition(qc); SDL_DestroyMutex(qm); qc = NULL; qm = NULL;
}
static bool queue_job(int kind, int idx, int prio) {
    Job j; memset(&j, 0, sizeof j); j.kind = kind; j.idx = idx; j.prio = prio; j.gen = plat_art_generation();
    const LGame *g = plat_game(idx); SDL_strlcpy(j.name, g ? g->name : "?", sizeof j.name);
    const char *c = plat_art_path(idx, 0); if (c) SDL_strlcpy(j.cover, c, sizeof j.cover);
    if (kind != JOB_COVER) { const char *h = plat_art_path(idx, 1); if (h) SDL_strlcpy(j.hero, h, sizeof j.hero); }
    bool ok = false;
    SDL_LockMutex(qm);
    if (kind == JOB_BACKDROP) for (int i = 0; i < nJobs; i++) if (jobs[i].kind == JOB_BACKDROP) { jobs[i] = j; ok = true; break; }
    if (!ok && nJobs < QCAP) { jobs[nJobs++] = j; ok = true; }
    SDL_SignalCondition(qc);
    SDL_UnlockMutex(qm);
    return ok;
}
static void queue_pick(int i, const char *path, int wide) {
    Job j; memset(&j, 0, sizeof j); j.kind = JOB_PICK; j.idx = i; j.prio = wide; j.gen = (unsigned)pickSession;
    SDL_strlcpy(j.cover, path, sizeof j.cover);
    SDL_LockMutex(qm); if (nJobs < QCAP) jobs[nJobs++] = j; SDL_SignalCondition(qc); SDL_UnlockMutex(qm);
}
static void pick_free(void) { for (int i = 0; i < MAX_PICK; i++) { if (pickTex[i]) SDL_DestroyTexture(pickTex[i]); pickTex[i] = NULL; pickLoaded[i][0] = 0; } nPick = 0; }
static void backdrop_free(Backdrop *b) {
    if (b->blur) SDL_DestroyTexture(b->blur);
    if (b->hero) SDL_DestroyTexture(b->hero);
    if (b->accent) SDL_DestroyTexture(b->accent);
    memset(b, 0, sizeof *b); b->idx = -1;
}
/* upload finished images (at most a couple per frame) */
static void loader_collect(void) {
    Done got[3]; int n = 0;
    SDL_LockMutex(qm);
    while (nDone && n < 3) { got[n++] = done[0]; memmove(done, done + 1, sizeof(Done) * (size_t)--nDone); }
    SDL_UnlockMutex(qm);
    for (int k = 0; k < n; k++) {
        Done *r = &got[k];
        if (r->kind == JOB_COVER) {
            pendingCovers--;
            if (r->idx < nSlots && slots[r->idx].coverState == 3 && r->a) {
                if (slots[r->idx].cover) SDL_DestroyTexture(slots[r->idx].cover);
                slots[r->idx].cover = upload(r->a, r->aw, r->ah, true);
                slots[r->idx].coverState = r->state; slots[r->idx].coverGen = r->gen;
            } else if (r->idx < nSlots && slots[r->idx].coverState == 3) slots[r->idx].coverState = 0;
        } else if (r->kind == JOB_GCOVER) {
            pendingCovers--;
            if (r->idx < nSlots && slots[r->idx].gcoverState == 3) {
                if (r->a) { if (slots[r->idx].gcover) SDL_DestroyTexture(slots[r->idx].gcover); slots[r->idx].gcover = upload(r->a, r->aw, r->ah, true); slots[r->idx].gcoverState = 1; }
                else slots[r->idx].gcoverState = 2;            /* no art: the big placeholder is used */
            }
        } else if (r->kind == JOB_PICK) {
            if (r->state == pickSession && r->idx >= 0 && r->idx < MAX_PICK && r->a) {
                if (pickTex[r->idx]) SDL_DestroyTexture(pickTex[r->idx]);
                pickTex[r->idx] = upload(r->a, r->aw, r->ah, true);
            }
        } else if (r->kind == JOB_THUMB) {
            if (r->idx < nSlots && r->a) {
                if (slots[r->idx].thumb) SDL_DestroyTexture(slots[r->idx].thumb);
                slots[r->idx].thumb = upload(r->a, r->aw, r->ah, true); slots[r->idx].thumbState = 1;
            }
        } else if (r->idx == bgRequested) {
            backdrop_free(&bgPrev); bgPrev = bgCur; bgPrev.alpha = 1;
            memset(&bgCur, 0, sizeof bgCur); bgCur.idx = r->idx; bgCur.alpha = 0; bgCur.lumL = r->lumL; bgCur.lumR = r->lumR;
            if (r->a) { bgCur.blur = upload(r->a, r->aw, r->ah, true); bgCur.accent = upload(r->acc, 6, 4, true); }
            if (r->b) bgCur.hero = upload(r->b, r->bw, r->bh, true);
        }
        SDL_free(r->a); SDL_free(r->b);
    }
}

static void make_static_textures(void) {
    unsigned char px[256 * 4];
    for (int j = 0; j < 256; j++) {          /* vertical darkening, strongest at the bottom */
        float t = j / 255.f, a = 0.25f + 0.70f * smooth((t - 0.25f) / 0.75f);
        px[j * 4] = px[j * 4 + 1] = px[j * 4 + 2] = 8; px[j * 4 + 3] = (unsigned char)(a * 255);
    }
    texVGrad = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 1, 256);
    SDL_UpdateTexture(texVGrad, NULL, px, 4); SDL_SetTextureBlendMode(texVGrad, SDL_BLENDMODE_BLEND); SDL_SetTextureScaleMode(texVGrad, SDL_SCALEMODE_LINEAR);
    for (int j = 0; j < 256; j++) {          /* left vignette for text legibility */
        float t = j / 255.f, a = 0.78f * (1 - smooth(t / 0.62f));
        px[j * 4] = px[j * 4 + 1] = px[j * 4 + 2] = 6; px[j * 4 + 3] = (unsigned char)(a * 255);
    }
    texHGrad = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, 256, 1);
    SDL_UpdateTexture(texHGrad, NULL, px, 256 * 4); SDL_SetTextureBlendMode(texHGrad, SDL_BLENDMODE_BLEND); SDL_SetTextureScaleMode(texHGrad, SDL_SCALEMODE_LINEAR);

    /* app logo (embedded PNG) */
    { int lw, lh, ln; unsigned char *lp = stbi_load_from_memory(LOGO_WHITE_PNG, (int)sizeof LOGO_WHITE_PNG, &lw, &lh, &ln, 4);
      if (lp) { texLogo = upload(lp, lw, lh, true); logoW = lw; logoH = lh; stbi_image_free(lp); } }
}

/* ------------------------------------------------------------------ */
/*  Open / close                                                       */
/* ------------------------------------------------------------------ */
bool launcher_is_open(void) { return isOpen; }
SDL_Window *launcher_window(void) { return win; }
SDL_Renderer *launcher_renderer(void) { return ren; }
bool launcher_is_starting(void) { return isOpen && mode == 2; }

static void load_fonts(void) {
    for (int i = 0; i < 4; i++) {
        if (fonts[i].ok) continue;
        const char *p = plat_font_path(i); if (!p) continue;
        size_t sz; fonts[i].data = (unsigned char *)SDL_LoadFile(p, &sz);
        if (fonts[i].data && stbtt_InitFont(&fonts[i].info, fonts[i].data, stbtt_GetFontOffsetForIndex(fonts[i].data, 0))) fonts[i].ok = true;
        else { SDL_free(fonts[i].data); fonts[i].data = NULL; }
    }
}

/* where the library goes: a streaming virtual display (Apollo / SudoVDA, while your phone is connected) if there is one,
   otherwise the main screen */
static SDL_DisplayID target_display(void) {
    int n = 0; SDL_DisplayID *ids = SDL_GetDisplays(&n);
    SDL_DisplayID pick = 0;
    for (int i = 0; ids && i < n && !pick; i++) {
        const char *nm = SDL_GetDisplayName(ids[i]);
        if (nm && (SDL_strcasestr(nm, "sudomaker") || SDL_strcasestr(nm, "sudovda") || SDL_strcasestr(nm, "virtual display"))) pick = ids[i];
    }
    SDL_free(ids);
    return pick ? pick : SDL_GetPrimaryDisplay();
}

static float launchT;      /* the "starting a game" screen; reset every time the library opens (no leftover splash) */
static int focusNext = -1;
void launcher_focus_next(int game) { focusNext = game; }
bool launcher_open(void) {
    if (isOpen) return true;
    win = SDL_CreateWindow("WinPlay", 1280, 720, SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_BORDERLESS);
    if (!win) return false;
    {   /* the main screen ("screen 1") or the stream's virtual screen, at that screen's own resolution and shape */
        SDL_DisplayID d = target_display();
        if (d) SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED_DISPLAY(d), SDL_WINDOWPOS_CENTERED_DISPLAY(d));
    }
    SDL_SetWindowFullscreenMode(win, NULL);           /* borderless "desktop" full screen */
    SDL_SetWindowFullscreen(win, true);
    ren = SDL_CreateRenderer(win, NULL);
    if (!ren) { SDL_DestroyWindow(win); win = NULL; return false; }
    SDL_SetRenderVSync(ren, 1);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    SDL_ShowWindow(win);
    SDL_SyncWindow(win);
    SDL_GetCurrentRenderOutputSize(ren, &W, &H);
    if (W < 320 || H < 200) { SDL_GetWindowSizeInPixels(win, &W, &H); }
    S = H / 1080.f;
    layoutAtOpen = plat_home_layout();
    coverH = (int)((layoutAtOpen == 1 ? 600 : 450) * S); coverW = (int)(coverH * 2 / 3.f);
    coverRad = 14 * S;
    load_fonts();
    make_static_textures();
    loader_start();
    nSlots = plat_game_count();
    slots = (Slot *)SDL_calloc(nSlots > 0 ? (size_t)nSlots : 1, sizeof(Slot));
    if (focusNext >= 0 && focusNext < nSlots) { sel = focusNext; tab = 0; }   /* back from a game: that game, at the left */
    focusNext = -1;
    if (sel >= nSlots) sel = 0;
    scroll = (float)sel;
    if (nSlots) slots[sel].sel = 1;
    bgCur.idx = bgPrev.idx = -1; bgRequested = -1; selChangedAt = -1;
    mode = 0; openT = 0; powerT = 0; setT = 0; titleIdx = -1; titleT = 0; topFocus = 0; launchT = 0;
    if (tab == 1) { tabT = 1; } else tabT = 0;
    gridSel = 0; gridScroll = gridScrollTarget = 0;
    memset(&prevIn, 0, sizeof prevIn); prevIn.a = prevIn.b = prevIn.start = prevIn.guide = true; /* ignore buttons still held */
    lastGen = plat_art_generation();
    prev_t = now_t = SDL_GetTicksNS() / 1e9;
    isOpen = true;
    SDL_HideCursor();
    return true;
}

void launcher_close(void) {
    if (!isOpen) return;
    loader_stop();
    for (int i = 0; i < nSlots; i++) { if (slots[i].cover) SDL_DestroyTexture(slots[i].cover); if (slots[i].thumb) SDL_DestroyTexture(slots[i].thumb); if (slots[i].gcover) SDL_DestroyTexture(slots[i].gcover); }
    SDL_free(slots); slots = NULL; nSlots = 0;
    SDL_free(order); SDL_free(posOf); order = posOf = NULL;
    SDL_free(groupOf); groupOf = NULL; SDL_free(grows); grows = NULL; SDL_free(rowOf); rowOf = NULL; nGRows = 0;
    backdrop_free(&bgCur); backdrop_free(&bgPrev);
    text_gc(true); shapes_gc(true);
    if (texVGrad) SDL_DestroyTexture(texVGrad); if (texHGrad) SDL_DestroyTexture(texHGrad); if (texLogo) SDL_DestroyTexture(texLogo);
    texVGrad = texHGrad = texLogo = NULL;
    for (int k = 0; k < 6; k++) { if (iconTex[k]) SDL_DestroyTexture(iconTex[k]); iconTex[k] = NULL; iconSize[k] = 0; }
    pick_free();
    for (int k = 0; k < nBadges; k++) if (badges[k].t) SDL_DestroyTexture(badges[k].t);
    nBadges = 0;
#ifdef _WIN32
    {   /* hide it while it's still full screen; SDL would otherwise shrink it to its windowed size first */
        HWND h = (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
        if (h) { BOOL off = TRUE; DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off); ShowWindow(h, SW_HIDE); }
    }
#endif
    SDL_DestroyRenderer(ren); ren = NULL;
    SDL_DestroyWindow(win); win = NULL;
    for (int i = 0; i < 4; i++) { SDL_free(fonts[i].data); fonts[i].data = NULL; fonts[i].ok = false; }
    SDL_ShowCursor();
    isOpen = false;
}

/* ------------------------------------------------------------------ */
/*  Drawing helpers                                                    */
/* ------------------------------------------------------------------ */
/* a round button badge (circle + letter) baked into one texture, letter centred exactly on the circle */
static SDL_Texture *badge_tex(const char *lab, unsigned col, int D) {
    for (int i = 0; i < nBadges; i++) if (badges[i].D == D && badges[i].col == col && !strcmp(badges[i].lab, lab)) return badges[i].t;
    unsigned char *px = (unsigned char *)SDL_calloc((size_t)D * D, 4); if (!px) return NULL;
    float *glyph = (float *)SDL_calloc((size_t)D * D, sizeof(float));
    const char *p = lab; unsigned cp = utf8_next(&p); int g; Font *f = font_for(2, cp, &g);
    if (f && glyph) {
        float sc = stbtt_ScaleForMappingEmToPixels(&f->info, D * 0.50f);
        int bx0, by0, bx1, by1;
        if (stbtt_GetGlyphBox(&f->info, g, &bx0, &by0, &bx1, &by1)) {
            /* exact ink centre in pixels (font units are y-up) */
            float icx = (bx0 + bx1) * 0.5f * sc, icy = -(by0 + by1) * 0.5f * sc;
            float ox = D * 0.5f - icx, oy = D * 0.5f - icy;          /* where the glyph origin (baseline) goes */
            float fx = floorf(ox), fy = floorf(oy), shx = ox - fx, shy = oy - fy;
            int x0, y0, x1, y1;
            stbtt_GetGlyphBitmapBoxSubpixel(&f->info, g, sc, sc, shx, shy, &x0, &y0, &x1, &y1);
            int gw = x1 - x0, gh = y1 - y0;
            if (gw > 0 && gh > 0) {
                unsigned char *gb = (unsigned char *)SDL_malloc((size_t)gw * gh);
                if (gb) {
                    stbtt_MakeGlyphBitmapSubpixel(&f->info, gb, gw, gh, gw, sc, sc, shx, shy, g);
                    for (int j = 0; j < gh; j++) for (int i = 0; i < gw; i++) {
                        int X = (int)fx + x0 + i, Y = (int)fy + y0 + j;
                        if (X >= 0 && Y >= 0 && X < D && Y < D) glyph[Y * D + X] = gb[j * gw + i] / 255.f;
                    }
                    SDL_free(gb);
                }
            }
        }
    }
    /* hollow ring + letter, both in the button colour (matches the View / Menu outlines) */
    RGBA c = hexa(col, 1); float th = D / 20.f; if (th < 1.2f) th = 1.2f;
    for (int y = 0; y < D; y++) for (int x = 0; x < D; x++) {
        float d = hypotf(x + 0.5f - D * 0.5f, y + 0.5f - D * 0.5f) - (D * 0.5f - th * 0.5f - 0.5f);
        float ring = clampf(th * 0.5f + 0.5f - fabsf(d), 0, 1), gl = glyph ? glyph[y * D + x] : 0;
        float cov = ring > gl ? ring : gl;
        unsigned char *o = px + ((size_t)y * D + x) * 4;
        o[0] = (unsigned char)(c.r * 255); o[1] = (unsigned char)(c.g * 255);
        o[2] = (unsigned char)(c.b * 255); o[3] = (unsigned char)(cov * 255 + 0.5f);
    }
    SDL_free(glyph);
    SDL_Texture *t = upload(px, D, D, true); SDL_free(px);
    if (nBadges < 16) { SDL_strlcpy(badges[nBadges].lab, lab, 8); badges[nBadges].col = col; badges[nBadges].D = D; badges[nBadges].t = t; nBadges++; }
    return t;
}
static void button_glyph(float x, float cy, int which, float alpha, float *outW) {
    /* which: 0 = confirm(south), 1 = back(east), 2 = menu(start), 3 = home, 4 = LB/RB */
    float d = 30 * S; int style = plat_button_style();
    if (which <= 1 || which == 8 || which == 9) {
        unsigned col; const char *lab;
        if (which == 8) {                         /* north face button: Y / triangle / X */
            if (style == BTN_STYLE_PLAYSTATION) { col = 0x3FBFA0; lab = "\xE2\x96\xB3"; }
            else if (style == BTN_STYLE_NINTENDO) { col = 0xD8DBE2; lab = "X"; }
            else { col = 0xF0B323; lab = "Y"; }
        } else if (which == 9) {                  /* west face button: X / square / Y */
            if (style == BTN_STYLE_PLAYSTATION) { col = 0xD77BBA; lab = "\xE2\x96\xA1"; }
            else if (style == BTN_STYLE_NINTENDO) { col = 0xD8DBE2; lab = "Y"; }
            else { col = 0x3384E6; lab = "X"; }
        } else
        if (style == BTN_STYLE_PLAYSTATION) { col = which == 0 ? 0x5B8DEF : 0xE5504A; lab = which == 0 ? "\xE2\x9C\x95" : "\xE2\x97\x8B"; }
        else if (style == BTN_STYLE_NINTENDO) { col = 0xD8DBE2; lab = which == 0 ? "B" : "A"; }
        else { col = which == 0 ? 0x3FBF4F : 0xE5483D; lab = which == 0 ? "A" : "B"; }
        col = C_SUB;   /* no colour coding: same outline style as View / Menu */
        int D = (int)roundf(d);
        if (alpha > 0.003f) {
            SDL_Texture *bt = badge_tex(lab, col, D);
            if (bt) {
                SDL_SetTextureAlphaModFloat(bt, alpha); SDL_SetTextureColorModFloat(bt, 1, 1, 1);
                SDL_FRect r = { roundf(x), roundf(cy - D / 2.f), (float)D, (float)D };   /* whole pixels: crisp */
                SDL_RenderTexture(ren, bt, NULL, &r);
            }
        }
        *outW = (float)D;
    } else {
        const char *lab = which == 2 ? (style == BTN_STYLE_PLAYSTATION ? "Options" : style == BTN_STYLE_NINTENDO ? "+" : "Menu") :
                          which == 3 ? "Home" : which == 5 ? (style == BTN_STYLE_PLAYSTATION ? "Create" : style == BTN_STYLE_NINTENDO ? "\xE2\x88\x92" : "View") :
                          which == 6 ? (style == BTN_STYLE_PLAYSTATION ? "L1" : style == BTN_STYLE_NINTENDO ? "L" : "LB") :
                          which == 7 ? (style == BTN_STYLE_PLAYSTATION ? "R1" : style == BTN_STYLE_NINTENDO ? "R" : "RB") : "LB  RB";
        if (which == 4 && style == BTN_STYLE_PLAYSTATION) lab = "L1  R1";
        if (which == 4 && style == BTN_STYLE_NINTENDO) lab = "L  R";
        float tw = text_w(lab, 15 * S, 2) + 20 * S;
        draw_shape(x, cy - d / 2, tw, d, 8 * S, 1, 1.5f * S, C_SUB, C_SUB, alpha * 0.9f);
        text_draw_ink_center(lab, 15 * S, 2, x + tw / 2, cy, hexa(C_SUB, alpha));
        *outW = tw;
    }
}
/* right-aligned hint bar; items given left-to-right */
typedef struct { SDL_FRect r; int act; } HintHit;
static HintHit hintHits[8]; static int nHintHits;
static void hint_bar_acts(const int *glyphs, const char **labels, const int *acts, int n, float alpha);
static void hint_bar(const int *glyphs, const char **labels, int n, float alpha) {
    int acts[8]; for (int i = 0; i < n && i < 8; i++) {
        const char *l = labels[i];
        acts[i] = !strcmp(l, "Play") || !strcmp(l, "Install") || !strcmp(l, "Select") || !strcmp(l, "Change") || !strcmp(l, "Use This") ? 4 /*A_OK*/ : !strcmp(l, "Power") ? 6 /*A_MENU*/ :
                  !strcmp(l, "Settings") ? 10 /*A_SETTINGS*/ : !strcmp(l, "Sort") || !strcmp(l, "Show Launcher") ? 12 /*A_SORT*/ : !strcmp(l, "Library") ? 9 /*A_TABR*/ : !strcmp(l, "Home") ? 8 /*A_TABL*/ : !strcmp(l, "Options") ? 13 /*A_OPTIONS*/ : !strcmp(l, "Update Now") || !strcmp(l, "Pause") || !strcmp(l, "Resume") || !strcmp(l, "Change Order") || !strcmp(l, "Sign Out") || !strcmp(l, "Sign Out...") || !strcmp(l, "Try Again") ? 4 : !strcmp(l, "Done") ? 6 : !strcmp(l, "Update All") ? 12 : !strcmp(l, "Move Up") ? 13 : 5 /*A_BACK*/;
    }
    hint_bar_acts(glyphs, labels, acts, n, alpha);
}
static int hint_act_enabled = 1;
static void hint_bar_acts(const int *glyphs, const char **labels, const int *acts, int n, float alpha) {
    float gap = 34 * S, inner = 12 * S, cy = H - 64 * S, total = 0, gw;
    for (int i = 0; i < n; i++) {
        button_glyph(-10000, cy, glyphs[i], 0, &gw);                 /* measure only (alpha 0 draws nothing) */
        total += gw + inner + text_w(labels[i], 21 * S, 0) + (i ? gap : 0);
    }
    float x = W - 80 * S - total;
    for (int i = 0; i < n; i++) {
        float x0 = x;
        button_glyph(x, cy, glyphs[i], alpha, &gw);
        x += gw + inner;
        float tw = text_draw(labels[i], 21 * S, 0, x, cy - 21 * S * 0.6f, 0, hexa(C_TEXT, alpha * 0.92f));
        if (hint_act_enabled && nHintHits < 8) {
            HintHit *hh = &hintHits[nHintHits++];
            hh->r.x = x0 - 8 * S; hh->r.y = cy - 24 * S; hh->r.w = (x + tw) - x0 + 16 * S; hh->r.h = 48 * S; hh->act = acts[i];
        }
        x += tw + gap - 2;
    }
}

static void time_ago(long long t, char *out, size_t cap) {
    if (t <= 0) { out[0] = 0; return; }
    SDL_Time nowNs; SDL_GetCurrentTime(&nowNs);
    long long now = nowNs / 1000000000LL, d = now - t;
    if (d < 0) d = 0;
    if (d < 60) SDL_strlcpy(out, "Played just now", cap);
    else if (d < 3600) SDL_snprintf(out, cap, "Played %lld minute%s ago", d / 60, d / 60 == 1 ? "" : "s");
    else if (d < 86400) SDL_snprintf(out, cap, "Played %lld hour%s ago", d / 3600, d / 3600 == 1 ? "" : "s");
    else if (d < 2 * 86400) SDL_strlcpy(out, "Played yesterday", cap);
    else if (d < 60 * 86400) SDL_snprintf(out, cap, "Played %lld days ago", d / 86400);
    else SDL_snprintf(out, cap, "Played %lld months ago", d / (30 * 86400));
}

static void draw_backdrop(Backdrop *b, float alpha) {
    if (alpha <= 0.003f) return;
    if (b->blur) {
        SDL_SetTextureAlphaModFloat(b->blur, alpha); SDL_SetTextureColorModFloat(b->blur, 0.62f, 0.62f, 0.66f);
        SDL_FRect d = { -20 * S, -20 * S, W + 40 * S, H + 40 * S }; SDL_RenderTexture(ren, b->blur, NULL, &d);
    }
    if (b->hero) {
        SDL_SetTextureAlphaModFloat(b->hero, alpha * 0.92f); SDL_SetTextureColorModFloat(b->hero, 0.95f, 0.95f, 0.97f);
        SDL_FRect d = { 0, 0, (float)W, H * 0.66f }; SDL_RenderTexture(ren, b->hero, NULL, &d);
    }
}

/* small white icons, supersampled: 0 = lightning bolt, 1 = plug */
/* gamepad: a plain rounded rectangle with a D-pad and two buttons cut out */
static int padi_hit(float u, float v) {
    const float x0 = 0.08f, x1 = 0.92f, y0 = 0.24f, y1 = 0.76f, r = 0.20f;
    if (u <= x0 || u >= x1 || v <= y0 || v >= y1) return 0;
    float qx = fmaxf(fmaxf(x0 + r - u, u - (x1 - r)), 0), qy = fmaxf(fmaxf(y0 + r - v, v - (y1 - r)), 0);
    if (qx * qx + qy * qy > r * r) return 0;
    float cx = 0.29f, cy = 0.50f, dx, dy;                                                   /* D-pad */
    if ((fabsf(u - cx) < 0.035f && fabsf(v - cy) < 0.12f) || (fabsf(v - cy) < 0.035f && fabsf(u - cx) < 0.12f)) return 0;
    dx = u - 0.65f; dy = v - 0.56f; if (dx * dx + dy * dy < 0.05f * 0.05f) return 0;       /* buttons */
    dx = u - 0.76f; dy = v - 0.44f; if (dx * dx + dy * dy < 0.05f * 0.05f) return 0;
    return 1;
}
static bool in_poly(const float *p, int n, float x, float y) {
    bool in = false;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        float xi = p[i*2], yi = p[i*2+1], xj = p[j*2], yj = p[j*2+1];
        if (((yi > y) != (yj > y)) && (x < (xj - xi) * (y - yi) / (yj - yi) + xi)) in = !in;
    }
    return in;
}
static bool icon_hit(int which, float u, float v) {
    if (which == 0) {
        static const float bolt[] = { 0.62f,0.02f, 0.16f,0.58f, 0.46f,0.58f, 0.36f,0.98f, 0.86f,0.40f, 0.55f,0.40f };
        return in_poly(bolt, 6, u, v);
    }
    if (which == 3) {   /* download arrow (drawn on its own so it can bob up and down) */
        if (u > 0.42f && u < 0.58f && v > 0.06f && v < 0.50f) return true;
        if (v >= 0.40f && v <= 0.70f) { float half = 0.26f * (0.70f - v) / 0.30f; if (fabsf(u - 0.5f) < half) return true; }
        return false;
    }
    if (which == 4) {   /* download tray */
        if (v > 0.80f && v < 0.92f && u > 0.10f && u < 0.90f) return true;
        if (v > 0.58f && v < 0.92f && ((u > 0.10f && u < 0.22f) || (u > 0.78f && u < 0.90f))) return true;
        return false;
    }
    if (which == 5) return padi_hit(u, v);   /* gamepad */
    if (which == 2) {   /* gear: 8 rounded teeth, a ring and a hole */
        float dx = u - 0.5f, dy = v - 0.5f, rr = sqrtf(dx * dx + dy * dy), ang = atan2f(dy, dx);
        float tooth = cosf(8 * ang);                                  /* 8 teeth */
        float R = tooth > 0.30f ? 0.47f : tooth > 0.0f ? 0.38f + 0.09f * (tooth / 0.30f) : 0.38f;
        return rr < R && rr > 0.165f;
    }
    /* plug: two prongs, rounded body, cord */
    if ((u > 0.30f && u < 0.40f && v > 0.04f && v < 0.36f) || (u > 0.60f && u < 0.70f && v > 0.04f && v < 0.36f)) return true;
    if (v >= 0.34f && v <= 0.62f && u > 0.20f && u < 0.80f) return true;
    if (v > 0.62f && v < 0.76f) { float half = 0.30f - (v - 0.62f) * 1.2f; if (fabsf(u - 0.5f) < half) return true; }
    if (u > 0.44f && u < 0.56f && v >= 0.74f && v < 0.98f) return true;
    return false;
}
static SDL_Texture *icon_tex(int which, int size) {
    if (size < 6) size = 6;
    if (iconTex[which] && iconSize[which] == size) return iconTex[which];
    if (iconTex[which]) SDL_DestroyTexture(iconTex[which]);
    unsigned char *px = (unsigned char *)SDL_malloc((size_t)size * size * 4); if (!px) return NULL;
    for (int y = 0; y < size; y++) for (int x = 0; x < size; x++) {
        int hits = 0;
        for (int sy = 0; sy < 4; sy++) for (int sx = 0; sx < 4; sx++)
            hits += icon_hit(which, (x + (sx + 0.5f) / 4) / size, (y + (sy + 0.5f) / 4) / size);
        unsigned char *o = px + ((size_t)y * size + x) * 4; o[0] = o[1] = o[2] = 255; o[3] = (unsigned char)(hits * 255 / 16);
    }
    iconTex[which] = upload(px, size, size, true); iconSize[which] = size; SDL_free(px);
    return iconTex[which];
}
static float topDarkL, topDarkR;      /* 0 = white text, 1 = dark text (bright art behind the top bar) */
static SDL_FRect cogRect, ctlRect; static float cogHover; static bool mouseTop;
static int hoverIdx = -1;   /* game under the mouse pointer: outlined, but it doesn't grow (only the selected one does) */
static RGBA top_col(float dark, float a) {
    RGBA w = hexa(C_TEXT, a), k = hexa(0x000000, a);   /* on bright art: solid black */
    RGBA c = { lerpf(w.r, k.r, dark), lerpf(w.g, k.g, dark), lerpf(w.b, k.b, dark), a };
    return c;
}
static unsigned rgb_hex(RGBA c) { return ((unsigned)(c.r * 255) << 16) | ((unsigned)(c.g * 255) << 8) | (unsigned)(c.b * 255); }
static void draw_top_bar(float a) {
    float y = 48 * S;
    RGBA cl = top_col(topDarkL, a), cr = top_col(topDarkR, a);
    {   /* white logo | PadPilot  - follows the light / dark top bar colour */
        float cy = y + 22 * S, lh = 34 * S, lw = lh * logoW / logoH, lx = 80 * S;
        if (texLogo) {
            SDL_SetTextureColorModFloat(texLogo, cl.r, cl.g, cl.b); SDL_SetTextureAlphaModFloat(texLogo, a);
            SDL_FRect d = { roundf(lx), roundf(cy - lh / 2), roundf(lw), roundf(lh) }; SDL_RenderTexture(ren, texLogo, NULL, &d);
        }
        text_draw(plat_app_name(), 29 * S, 2, roundf(lx + lw + 14 * S), cy - 0.60f * 29 * S, 0, cl);   /* logo, then the name */
    }
    /* clock + battery, right aligned - all one colour */
    SDL_Time t; SDL_GetCurrentTime(&t); SDL_DateTime dt; SDL_TimeToDateTime(t, &dt, true);
    char clk[32]; int h12 = dt.hour % 12; if (!h12) h12 = 12;
    SDL_snprintf(clk, sizeof clk, "%d:%02d %s", h12, dt.minute, dt.hour < 12 ? "AM" : "PM");
    float x = W - 80 * S, ccy = y + 22 * S;
    TextTex *ct = text_get(clk, (int)roundf(25 * S), 1);
    float cyMid = ct ? (y + 9 * S - ct->asc + 25 * S * 0.93f) + (ct->iy0 + ct->iy1 + 1) * 0.5f : y + 23 * S;
    /* battery, far right: the percentage sits inside the battery.
       on battery: outline + level;  plugged in, holding: solid white;  charging: solid green */
    int pct = -1; bool chg = false, plugged = false, hasBat = false; plat_status(&pct, &chg, &plugged, &hasBat);
    if (hasBat && pct >= 0) {
        float bh = roundf(24 * S), bw = roundf(52 * S), nub = 3.5f * S, by = roundf(cyMid - bh / 2), bx = roundf(x - nub - 1 * S - bw);
        float r = 6 * S, st = 1.8f * S;
        unsigned c = rgb_hex(cr);
        unsigned ink = topDarkR > 0.5f ? 0xffffff : 0x0B0C10;          /* text on a solid fill */
        bool low = pct <= 15 && !chg && !plugged;
        char b[8]; SDL_snprintf(b, sizeof b, "%d%%", pct);
        /* the outline always stays the top bar's colour (white); only the inside changes */
        draw_shape(bx, by, bw, bh, r, 1, st, c, c, a);
        fill_rect(bx + bw + 1 * S, by + bh * 0.32f, nub, bh * 0.36f, cr);
        float in = st + 1.6f * S;
        float ir = fmaxf(r - in, 1.2f * S);          /* same curve as the outline, just inset (concentric corners) */
        float iw = bw - 2 * in, ih = bh - 2 * in, fw = iw * pct / 100.f; if (fw < 3 * S) fw = 3 * S;
        unsigned fc = chg ? 0x4FD46A : plugged ? c : low ? 0xE5483D : c;
        float fa = (chg || plugged) ? 1.0f : low ? 0.85f : 0.30f;   /* on battery: a faint level */
        draw_shape(bx + in, by + in, fw, ih, fminf(ir, fw / 2), 1, 0, fc, fc, a * fa);
        /* the percentage: dark where it sits on a solid fill, the bar colour where it doesn't */
        float ts = pct >= 100 ? 14 * S : 16 * S, tcx = bx + bw / 2, tcy = by + bh / 2;
        if (chg || plugged) {
            SDL_Rect old; bool had = SDL_RenderClipEnabled(ren); if (had) SDL_GetRenderClipRect(ren, &old);
            SDL_Rect c1 = { (int)floorf(bx), (int)floorf(by), (int)ceilf(in + fw), (int)ceilf(bh) };
            SDL_Rect c2 = { c1.x + c1.w, c1.y, (int)ceilf(bw), c1.h };
            SDL_SetRenderClipRect(ren, &c1); text_draw_ink_center(b, ts, 2, tcx, tcy, hexa(ink, a));
            SDL_SetRenderClipRect(ren, &c2); text_draw_ink_center(b, ts, 2, tcx, tcy, cr);
            SDL_SetRenderClipRect(ren, had ? &old : NULL);
        } else text_draw_ink_center(b, ts, 2, tcx, tcy, cr);
        (void)iw;
        x = bx - 22 * S;
    }
    x -= text_draw(clk, 25 * S, 1, x, y + 9 * S, 2, cr) + 30 * S;
    /* round buttons, right to left: settings, controllers, downloads (D-pad up, then left / right) */
    float cs = 46 * S;
    {   /* settings gear */
        float ccx = x - cs / 2; bool focus = topFocus == 5;
        if (focus) draw_shape(ccx - cs / 2, ccy - cs / 2, cs, cs, cs / 2, 1, 2.5f * S, C_ACC1, C_ACC2, a);
        int isz = (int)roundf(28 * S); SDL_Texture *gt = icon_tex(2, isz);
        if (gt) {
            RGBA gc = focus ? hexa(0xffffff, a) : cr;
            SDL_SetTextureColorModFloat(gt, gc.r, gc.g, gc.b); SDL_SetTextureAlphaModFloat(gt, a);
            SDL_FRect d = { roundf(ccx - isz / 2.f), roundf(ccy - isz / 2.f), (float)isz, (float)isz }; SDL_RenderTexture(ren, gt, NULL, &d);
        }
        if (plat_update_ready()) {      /* a new version of WinPlay is out: a yellow dot, like ArmPlay's */
            float dr = 6.5f * S, dx = ccx + cs * 0.27f, dy = ccy - cs * 0.27f;
            draw_shape(dx - dr - 2 * S, dy - dr - 2 * S, 2 * (dr + 2 * S), 2 * (dr + 2 * S), dr + 2 * S, 1, 0, 0x14141c, 0x14141c, a);
            draw_shape(dx - dr, dy - dr, 2 * dr, 2 * dr, dr, 1, 0, 0xffc83d, 0xffc83d, a);
        }
        cogRect = (SDL_FRect){ ccx - cs / 2 - 4 * S, ccy - cs / 2 - 4 * S, cs + 8 * S, cs + 8 * S };
        x -= cs + 12 * S;
    }
    {   /* controllers */
        float ccx = x - cs / 2; bool focus = topFocus == 4;
        if (focus) draw_shape(ccx - cs / 2, ccy - cs / 2, cs, cs, cs / 2, 1, 2.5f * S, C_ACC1, C_ACC2, a);
        int isz = (int)roundf(32 * S); SDL_Texture *pt = icon_tex(5, isz);
        if (pt) {
            RGBA gc = focus ? hexa(0xffffff, a) : cr;
            SDL_SetTextureColorModFloat(pt, gc.r, gc.g, gc.b); SDL_SetTextureAlphaModFloat(pt, a);
            SDL_FRect d = { roundf(ccx - isz / 2.f), roundf(ccy - isz / 2.f), (float)isz, (float)isz }; SDL_RenderTexture(ren, pt, NULL, &d);
        }
        LPad pads[8]; int np = plat_pads(pads, 8);
        if (np > 1) {   /* how many are connected */
            char nb[4]; SDL_snprintf(nb, sizeof nb, "%d", np);
            float bd = 20 * S, bxx = ccx + cs * 0.18f, byy = ccy - cs * 0.48f;
            draw_shape(bxx, byy, bd, bd, bd / 2, 1, 0, 0x3A4050, 0x3A4050, a);
            text_draw_ink_center(nb, 13 * S, 2, bxx + bd / 2, byy + bd / 2, hexa(0xffffff, a));
        }
        ctlRect = (SDL_FRect){ ccx - cs / 2 - 4 * S, ccy - cs / 2 - 4 * S, cs + 8 * S, cs + 8 * S };
        x -= cs + 12 * S;
    }
    if (nDl) {   /* downloads: icon + count */
        float ccx = x - cs / 2;
        bool focus = topFocus == 3;
        if (focus) draw_shape(ccx - cs / 2, ccy - cs / 2, cs, cs, cs / 2, 1, 2.5f * S, C_ACC1, C_ACC2, a);
        int isz = (int)roundf(26 * S);
        RGBA ic = focus ? hexa(0xffffff, a) : cr;
        bool active = nDlActive > 0;
        if (!active && !focus) ic.a *= 0.6f;
        /* while downloading, the arrow bobs gently down into the tray (like SteamOS) */
        float bob = active ? (0.5f - 0.5f * cosf((float)now_t * 4.2f)) * 3.5f * S : 0;
        for (int part = 4; part >= 3; part--) {
            SDL_Texture *it = icon_tex(part, isz); if (!it) continue;
            SDL_SetTextureColorModFloat(it, ic.r, ic.g, ic.b); SDL_SetTextureAlphaModFloat(it, ic.a);
            SDL_FRect d = { roundf(ccx - isz / 2.f), ccy - isz / 2.f + (part == 3 ? bob - 1.5f * S * (active ? 1 : 0) : 0), (float)isz, (float)isz };
            SDL_RenderTexture(ren, it, NULL, &d);
        }
        if (nDlActive) {   /* number = downloading right now; queued / waiting updates just show the icon */
            char nb[8]; SDL_snprintf(nb, sizeof nb, "%d", nDlActive);
            float bd = 20 * S, bxx = ccx + cs * 0.18f, byy = ccy - cs * 0.48f;
            draw_shape(bxx, byy, bd, bd, bd / 2, 1, 0, C_ACC1, C_ACC2, a);
            text_draw_ink_center(nb, 13 * S, 2, bxx + bd / 2, byy + bd / 2, hexa(0xffffff, a));
        }
        dlRect = (SDL_FRect){ ccx - cs / 2 - 4 * S, ccy - cs / 2 - 4 * S, cs + 8 * S, cs + 8 * S };
    }
}

/* ------------------------------------------------------------------ */
/*  Frame                                                              */
/* ------------------------------------------------------------------ */
static int nav_dir(const LInput *in) {
    if (in->left || in->lx < -0.55f) return -1;
    if (in->right || in->lx > 0.55f) return 1;
    return 0;
}
static int nav_dir_v(const LInput *in) {
    if (in->up || in->ly > 0.55f) return -1;
    if (in->down || in->ly < -0.55f) return 1;
    return 0;
}
static bool repeat_step(int dir, int *out) {
    *out = 0;
    if (!dir) { repeatDir = 0; return false; }
    if (dir != repeatDir) { repeatDir = dir; repeatAt = now_t + 0.32; *out = dir; return true; }
    if (now_t >= repeatAt) { repeatAt = now_t + 0.085; *out = dir; return true; }
    return false;
}
#define EDGE(f) (in->f && !prevIn.f)

enum { A_LEFT, A_RIGHT, A_UP, A_DOWN, A_OK, A_BACK, A_MENU, A_HOME, A_TABL, A_TABR, A_SETTINGS, A_QUICK, A_SORT, A_OPTIONS };
static int pendingAct = LACT_NONE;
static bool mouseMode;              /* true after the mouse moved, false after controller/keyboard input */
static SDL_FRect powerRows[12], powerPanel;



static void set_sel(int s);
static int cur_game(void) { return (tab == 1 && order && nSlots) ? order[gridSel] : sel; }
static int tickKind = HAP_TICK;   /* the right-stick wheel asks for firmer clicks */
static void grid_set(int p) {
    if (!nSlots) return;
    if (p < 0) p = 0; if (p > nSlots - 1) p = nSlots - 1;
    if (p == gridSel) return;
    gridSel = p; selChangedAt = now_t; plat_haptic(tickKind);
}
static void move_any(int d) { if (tab == 1) grid_set(gridSel + d); else set_sel(sel + d); }
static int cmp_names(const void *a, const void *b) {
    const LGame *x = plat_game(*(const int *)a), *y = plat_game(*(const int *)b);
    return SDL_strcasecmp(x ? x->name : "", y ? y->name : "");
}
/* group name + rank for a game under the current sort */
static int group_of(const LGame *g, char *name, size_t cap) {
    SDL_Time nowNs; SDL_GetCurrentTime(&nowNs); long long now = nowNs / 1000000000LL;
    if (is_tool(g)) { SDL_strlcpy(name, "Tools", cap); return 100; }   /* apps like 3DMark: always their own section, last */
    switch (sortMode) {
    case 0: name[0] = 0; return 0;
    case 1: SDL_strlcpy(name, g->source, cap); return 0;
    case 2: SDL_strlcpy(name, g->genre[0] && strcmp(g->genre, "Other") ? g->genre : "Other", cap); return strcmp(name, "Other") ? 0 : 1;
    case 3: {
        long long d = now - g->lastPlayed;
        if (g->playMinutes <= 0 && g->lastPlayed <= 0) { SDL_strlcpy(name, "Not Played", cap); return 4; }
        if (g->lastPlayed <= 0) { SDL_strlcpy(name, "Played Before", cap); return 3; }
        if (d < 7 * 86400) { SDL_strlcpy(name, "Played This Week", cap); return 0; }
        if (d < 31 * 86400) { SDL_strlcpy(name, "Played This Month", cap); return 1; }
        SDL_strlcpy(name, "Played Earlier", cap); return 2; }
    case 4: {
        int m = g->playMinutes;
        if (m >= 6000) { SDL_strlcpy(name, "100+ Hours", cap); return 0; }
        if (m >= 600)  { SDL_strlcpy(name, "10 to 100 Hours", cap); return 1; }
        if (m >= 60)   { SDL_strlcpy(name, "1 to 10 Hours", cap); return 2; }
        if (m > 0)     { SDL_strlcpy(name, "Under an Hour", cap); return 3; }
        SDL_strlcpy(name, "Not Played", cap); return 4; }
    case 5: {
        static const char *st[] = { "Online Multiplayer", "Co-Op", "Local Multiplayer", "Solo" };
        for (int i = 0; i < 4; i++) if (!strcmp(g->style, st[i])) { SDL_strlcpy(name, st[i], cap); return i; }
        SDL_strlcpy(name, "Other", cap); return 4; }
    }
    name[0] = 0; return 0;
}
static int cmp_sorted(const void *a, const void *b) {
    const LGame *x = plat_game(*(const int *)a), *y = plat_game(*(const int *)b);
    char gx[64], gy[64]; int rx = group_of(x, gx, sizeof gx), ry = group_of(y, gy, sizeof gy);
    if (rx != ry) return rx < ry ? -1 : 1;
    int c = SDL_strcasecmp(gx, gy); if (c) return c;                 /* groups alphabetically within a rank */
    if (sortMode == 3 && x->lastPlayed != y->lastPlayed) return x->lastPlayed > y->lastPlayed ? -1 : 1;
    if (sortMode == 4 && x->playMinutes != y->playMinutes) return x->playMinutes > y->playMinutes ? -1 : 1;
    return SDL_strcasecmp(x->name, y->name);
}
static void build_order(void) {
    SDL_free(order); SDL_free(posOf); order = posOf = NULL;
    if (!nSlots) return;
    if (sortMode < 0 || sortMode >= N_SORTS) sortMode = 0;
    order = (int *)SDL_malloc(sizeof(int) * (size_t)nSlots); posOf = (int *)SDL_malloc(sizeof(int) * (size_t)nSlots);
    for (int i = 0; i < nSlots; i++) order[i] = i;
    SDL_qsort(order, (size_t)nSlots, sizeof(int), cmp_sorted);
    for (int p = 0; p < nSlots; p++) posOf[order[p]] = p;
    /* groups */
    SDL_free(groupOf); groupOf = (int *)SDL_malloc(sizeof(int) * (size_t)nSlots);
    nGGroups = 0;
    for (int p = 0; p < nSlots; p++) {
        char gn[64] = ""; group_of(plat_game(order[p]), gn, sizeof gn);
        if (!nGGroups || strcmp(gn, ggroups[nGGroups - 1].name)) {
            if (nGGroups < 96) { SDL_strlcpy(ggroups[nGGroups].name, gn, sizeof ggroups[0].name); ggroups[nGGroups].count = 0; nGGroups++; }
        }
        groupOf[p] = nGGroups - 1; ggroups[nGGroups - 1].count++;
    }
}
static void set_sort(int m) {
    int keep = (order && nSlots) ? order[gridSel] : 0;
    sortMode = (m % N_SORTS + N_SORTS) % N_SORTS;
    build_order();
    if (posOf && nSlots) gridSel = posOf[keep];
    gridScroll = gridScrollTarget = 0;                 /* settle into place */
    plat_haptic(HAP_PRESS);
}
/* rows of the grid: a new row starts when it's full or a new group begins */
static void layout_rows(int cols, float tileH, float gapY, float headH) {
    SDL_free(grows); SDL_free(rowOf);
    grows = (GRow *)SDL_malloc(sizeof(GRow) * (size_t)(nSlots + 1)); rowOf = (int *)SDL_malloc(sizeof(int) * (size_t)(nSlots + 1));
    nGRows = 0; float y = 0;
    for (int p = 0; p < nSlots; p++) {
        bool newGroup = p == 0 || groupOf[p] != groupOf[p - 1];
        if (newGroup || grows[nGRows - 1].count >= cols) {
            if (nGRows) y += tileH + gapY;
            if (newGroup && ggroups[groupOf[p]].name[0]) {
                if (p) y += gapY * 0.6f;
                ggroups[groupOf[p]].y = y; y += headH;
            }
            grows[nGRows].start = p; grows[nGRows].count = 0; grows[nGRows].y = y; nGRows++;
        }
        grows[nGRows - 1].count++; rowOf[p] = nGRows - 1;
    }
    gridContentH = nGRows ? y + tileH : 0;
}
static void switch_tab(int t) {
    if (t == tab) return;
    if (t == 1 && posOf && nSlots) gridSel = posOf[sel];          /* keep the same game selected */
    if (t == 0 && order && nSlots) {
        sel = order[gridSel];
        scroll = (float)sel;                                     /* jump straight to the game, no long scroll */
        for (int i = 0; i < nSlots; i++) slots[i].sel = i == sel ? 1.f : 0.f;
    }
    tab = t; selChangedAt = now_t; titleIdx = -1; plat_haptic(HAP_SOFT);
}
static int homeN_guess(void) { int n = 0; for (int i = 0; i < nSlots; i++) if (!off_home(plat_game(i))) n = i + 1; return n; }
static int setCat, setFocus;
#define ACH_MAX 400
static LAch achList[ACH_MAX]; static int achN, achGot, achSel, achGame = -1; static float achT, achScroll; static double achRefreshT;
static void open_achievements(int game);
/* Recent Sessions (mode 10): each time you played, with its numbers */
static LSession sessList[40]; static int sessN, sessSel, sessGame = -1; static float sessT, sessScroll;
static void open_sessions(int game) { sessGame = game; sessN = plat_sessions(game, sessList, 40); sessSel = 0; sessScroll = 0; mode = 10; plat_haptic(HAP_SOFT); }
static int acctWhich, acctConfirm; static float acctT; static double acctInT; static int acctLast = -1;
static void open_account(int which) {
    acctWhich = which; acctConfirm = 0; acctInT = -1;
    int st = plat_account(which, NULL, 0, NULL, 0, NULL, 0);
    if (st == 0 || st == 3) plat_account_signin(which);      /* signed out: get a code straight away */
    acctLast = plat_account(which, NULL, 0, NULL, 0, NULL, 0);
    mode = 9; plat_haptic(HAP_SOFT);
}
static bool ctlFromSet;            /* Controllers opened from Settings: B goes back there */
static bool ctlFromGame;           /* opened from the in-game quick menu: B goes back into the game */
void launcher_open_controllers(bool fromGame) { mode = 7; ctlFromSet = false; ctlFromGame = fromGame; topFocus = 0; }
/* ---- main Settings: categories on the left, that category's settings on the right (console style) ---- */
/* (setCat, setFocus: 0 = category list, 1 = the settings in it) */
static SDL_FRect catRects[8];
static const char *SET_CATS[] = { "Controller", "Games", "Sound", "Appearance", "Accounts", "System" };
#define N_SET_CATS 6
static int set_cat_of(const char *l) {
    static const char *ctl[] = { "Controllers", "Controller Vibration", "Mouse Mode on the Desktop", "Pointer Speed", "Scroll Speed",
                                 "Hide Pointer When Idle", "Keyboard Pops Up in Text Boxes", "Controller Sign-in (Opens Setup)" };
    static const char *gm[] = { "Pause Game While Menus Are Open", "Add a Game" };
    static const char *ap[] = { "Home Layout", "App Name", "Notifications" };
    for (size_t i = 0; i < sizeof ctl / sizeof *ctl; i++) if (!strcmp(l, ctl[i])) return 0;
    for (size_t i = 0; i < sizeof gm / sizeof *gm; i++) if (!strcmp(l, gm[i])) return 1;
    if (!strcmp(l, "Sound Output")) return 2;
    for (size_t i = 0; i < sizeof ap / sizeof *ap; i++) if (!strcmp(l, ap[i])) return 3;
    if (!strcmp(l, "Epic Games Account") || !strcmp(l, "Xbox Account")) return 4;
    return 5;
}
static int set_rank(const char *l) {                     /* order within a category */
    static const char *ord[] = { "Controllers", "Controller Vibration", "Mouse Mode on the Desktop", "Pointer Speed", "Scroll Speed",
        "Hide Pointer When Idle", "Keyboard Pops Up in Text Boxes", "Controller Sign-in (Opens Setup)",
        "Pause Game While Menus Are Open", "Add a Game", "Sound Output", "Home Layout", "Notifications", "App Name",
        "Open Library at Start-Up", "Start with Windows", "Run as Administrator", "Advanced Settings (Opens Notepad)",
        "Epic Games Account", "Xbox Account" };
    for (size_t i = 0; i < sizeof ord / sizeof *ord; i++) if (!strcmp(l, ord[i])) return (int)i;
    return 100;
}
static int set_cat_items(int c, int *out) {
    int n = 0; for (int i = 0; i < nSets && n < 32; i++) if (set_cat_of(sets[i].label) == c) out[n++] = i;
    for (int a = 1; a < n; a++) for (int b = a; b > 0 && set_rank(sets[out[b]].label) < set_rank(sets[out[b - 1]].label); b--) { int t = out[b]; out[b] = out[b - 1]; out[b - 1] = t; }
    return n;
}
static const char *set_desc(const char *l) {
    if (!strcmp(l, "Epic Games Account") || !strcmp(l, "Xbox Account")) {   /* live status */
        static char d[2][160]; int w = l[0] == 'X'; char nm[96];
        int st = plat_account(w, nm, sizeof nm, NULL, 0, NULL, 0);
        if (st == 2) SDL_snprintf(d[w], sizeof d[w], "Signed in as %s", nm);
        else SDL_snprintf(d[w], sizeof d[w], "%s", w ? "Sign in for achievements from Xbox and Game Pass games" : "Sign in for your Epic library, playtime and achievements");
        return d[w];
    }
    static const struct { const char *l, *d; } D[] = {
        { "Controllers", "Who's player 1, 2, 3... Press L + R to set the order" },
        { "Controller Vibration", "How strongly controllers buzz in menus" },
        { "Mouse Mode on the Desktop", "Use the controller as a mouse outside games" },
        { "Pointer Speed", "How fast the mouse pointer moves" },
        { "Scroll Speed", "How fast the right stick scrolls pages" },
        { "Hide Pointer When Idle", "Hide the mouse pointer when the controller isn't moving it" },
        { "Keyboard Pops Up in Text Boxes", "Show WinPlay's keyboard when you select a text box" },
        { "Controller Sign-in (Opens Setup)", "Unlock Windows with a D-pad code" },
        { "Pause Game While Menus Are Open", "Freeze the game while the quick menu or library is over it" },
        { "Add a Game", "Add a game or app that WinPlay didn't find" },
        { "Sound Output", "Which speakers, headphones or TV the PC plays through" },
        { "Home Layout", "Show Home as a row or a carousel" },
        { "App Name", "The name shown in the top corner" },
        { "Notifications", "Small pop-ups at the top of the screen" },
        { "Open Library at Start-Up", "Open the library as soon as WinPlay starts" },
        { "Start with Windows", "Start WinPlay when you sign in" },
        { "Run as Administrator", "Lets WinPlay work with games that run as administrator" },
        { "Advanced Settings (Opens Notepad)", "Every option, in WinPlay's settings file" } };
    for (size_t i = 0; i < sizeof D / sizeof *D; i++) if (!strcmp(l, D[i].l)) return D[i].d;
    return "";
}
static const char *set_label_short(const char *l) {     /* the "(Opens ...)" notes aren't needed with descriptions */
    if (!strcmp(l, "Advanced Settings (Opens Notepad)")) return "Advanced Settings";
    if (!strcmp(l, "Controller Sign-in (Opens Setup)")) return "Controller Sign-in";
    return l;
}
static void open_settings(void) { setGame = -1; nSets = plat_settings(&sets); if (setSel >= nSets) setSel = 0; setFocus = 0; mode = 3; plat_haptic(HAP_SOFT); }
static void open_game_options(void) {
    if (!nSlots) return;
    setGame = cur_game(); nSets = plat_game_settings(setGame, &sets); setSel = 0; mode = 3; plat_haptic(HAP_SOFT);
}
static void invalidate_art(int g) {
    if (g < 0 || g >= nSlots) return;
    if (slots[g].cover) SDL_DestroyTexture(slots[g].cover); slots[g].cover = NULL; slots[g].coverState = 0;
    if (slots[g].thumb) SDL_DestroyTexture(slots[g].thumb); slots[g].thumb = NULL; slots[g].thumbState = 0;
    if (slots[g].gcover) SDL_DestroyTexture(slots[g].gcover); slots[g].gcover = NULL; slots[g].gcoverState = 0;
    if (bgCur.idx == g) { bgRequested = -1; selChangedAt = now_t - 1; bgCur.idx = -2; }
}
static SDL_FRect pickRects[MAX_PICK];
static void open_picker(int kind) {
    pick_free(); pickSession++; pickKind = kind; pickGame = setGame; pickSel = 0; pickScroll = 0; pickDone = false; pickChosen = false;
    plat_art_options_begin(pickGame, kind); mode = 6; plat_haptic(HAP_SOFT);
}
static void change_setting(int i, int dir) {
    if (i < 0 || i >= nSets) return;
    LSetting *st = &sets[i];
    if (setGame == -2) {                                           /* Add a Game list */
        if (dir < 0) return;
        char id[96] = "";
        plat_haptic(HAP_PRESS);
        if (plat_add_game(i, id, sizeof id)) { SDL_strlcpy(reorderId, id, sizeof reorderId); reorderKeepMenu = false; needReorder = true; mode = 0; }
        else mode = 0;
        return;
    }
    if (setGame >= 0 && st->nopts == 0 && !strncmp(st->label, "Achievements", 12)) { if (dir >= 0) open_achievements(setGame); return; }
    if (setGame >= 0 && st->nopts == 0 && !strncmp(st->label, "Recent Sessions", 15)) { if (dir >= 0) open_sessions(setGame); return; }
    if (setGame < 0 && st->nopts == 0 && (!strcmp(st->label, "Epic Games Account") || !strcmp(st->label, "Xbox Account"))) { if (dir >= 0) open_account(st->label[0] == 'X'); return; }
    if (setGame < 0 && st->nopts == 0 && !strcmp(st->label, "Controllers")) { mode = 7; ctlFromSet = true; plat_haptic(HAP_SOFT); return; }
    if (setGame < 0 && st->nopts == 0 && !strcmp(st->label, "Add a Game")) {
        setGame = -2; nSets = plat_add_game_list(&sets); setSel = 0; plat_haptic(HAP_SOFT); return;
    }
    if (setGame >= 0) {                                            /* per-game options */
        int v = st->value;
        if (st->nopts) { v += dir; if (v < 0) v = st->nopts - 1; if (v >= st->nopts) v = 0; st->value = v; }
        else if (dir < 0) return;
        plat_haptic(HAP_PRESS);
        int r = plat_game_setting_set(setGame, i, v);
        if (r == GOPT_PICK_COVER) open_picker(0);
        else if (r == GOPT_PICK_HERO) open_picker(1);
        else if (r == GOPT_ART_RESET) { invalidate_art(setGame); mode = 0; }
        else if (r == GOPT_REORDER) { reorderKeepMenu = true; const LGame *g = plat_game(setGame); SDL_strlcpy(reorderId, g ? g->id : "", sizeof reorderId); needReorder = true; }
        return;
    }
    if (st->nopts == 0) { if (dir > 0) { plat_haptic(HAP_PRESS); plat_setting_set(i, 0); mode = 0; } return; }
    int v = st->value + dir;
    if (v < 0) v = st->nopts - 1; if (v >= st->nopts) v = 0;          /* wraps around */
    st->value = v; plat_setting_set(i, v); plat_haptic(HAP_PRESS);
}
static void do_action(int a) {
    if (mode == 0 && topFocus) {                         /* moving around the top bar */
        switch (a) {
        case A_LEFT:  if (topFocus > 1) { topFocus--; if (topFocus == 3 && !nDl) topFocus = 2; plat_haptic(HAP_TICK); } return;
        case A_RIGHT: if (topFocus < 5) { topFocus++; if (topFocus == 3 && !nDl) topFocus = 4; plat_haptic(HAP_TICK); } return;
        case A_DOWN: case A_BACK: topFocus = 0; plat_haptic(HAP_TICK); return;
        case A_OK:
            if (topFocus == 5) { topFocus = 0; open_settings(); }
            else if (topFocus == 4) { topFocus = 0; mode = 7; ctlFromSet = false; ctlFromGame = false; plat_haptic(HAP_SOFT); }
            else if (topFocus == 3) { topFocus = 0; mode = 4; dlSel = 0; plat_haptic(HAP_SOFT); }
            else { switch_tab(topFocus - 1); topFocus = 0; }
            return;
        case A_UP: return;
        default: topFocus = 0; break;                      /* anything else: back to the games */
        }
    }
    if (mode == 0) {
        switch (a) {
        case A_LEFT:  move_any(-1); break;
        case A_RIGHT: move_any(+1); break;
        case A_UP: case A_DOWN:
            if (tab == 1 && rowOf && grows) {
                int r = rowOf[gridSel], c = gridSel - grows[r].start, nr = r + (a == A_UP ? -1 : 1);
                if (nr >= 0 && nr < nGRows) { int cc = c < grows[nr].count ? c : grows[nr].count - 1; grid_set(grows[nr].start + cc); }
                else if (nr < 0) { topFocus = 2; plat_haptic(HAP_TICK); }          /* top row: up goes to the tabs */
            } else if (a == A_UP) { topFocus = tab + 1; plat_haptic(HAP_TICK); }
            break;
        case A_SORT:  if (tab == 1) set_sort(sortMode + 1); break;
        case A_OPTIONS: open_game_options(); break;
        case A_TABL:  switch_tab(0); break;
        case A_TABR:  switch_tab(1); break;
        case A_OK:
            if (nSlots && cur_game() == plat_running_game()) { build_running_menu(cur_game()); mode = 1; powerSel = 0; plat_haptic(HAP_SOFT); }
            else if (nSlots && (plat_game(cur_game())->flags & GF_NOTINSTALLED)) { build_install_menu(cur_game()); mode = 1; powerSel = 0; plat_haptic(HAP_SOFT); }
            else if (nSlots) { mode = 2; startAt = now_t; startIdx = cur_game(); launchCalled = false; plat_haptic(HAP_LAUNCH); }
            break;
        case A_MENU:  build_power_menu(); mode = 1; powerSel = 0; plat_haptic(HAP_SOFT); break;
        case A_SETTINGS: open_settings(); break;
        case A_QUICK: pendingAct = LACT_QUICK_APP; plat_haptic(HAP_PRESS); break;
        case A_BACK: case A_HOME: pendingAct = LACT_EXIT_TO_DESKTOP; break;
        }
    } else if (mode == 1) {
        switch (a) {
        case A_UP:   powerSel = (powerSel + N_POWER - 1) % N_POWER; plat_haptic(HAP_TICK); break;
        case A_DOWN: powerSel = (powerSel + 1) % N_POWER; plat_haptic(HAP_TICK); break;
        case A_BACK: case A_MENU: mode = 0; break;
        case A_SETTINGS: open_settings(); break;
        case A_HOME: mode = 0; pendingAct = LACT_EXIT_TO_DESKTOP; break;
        case A_OK:
            mode = 0; plat_haptic(HAP_PRESS);
            switch (powerAct[powerSel]) {
            case P_DESKTOP: pendingAct = LACT_EXIT_TO_DESKTOP; break;
            case P_QUICK: pendingAct = LACT_QUICK_APP; break;
            case P_SETTINGS: open_settings(); break;
            case P_SLEEP: plat_power(0); break;
            case P_RESTART: plat_power(1); break;
            case P_SHUTDOWN: plat_power(2); break;
            case P_RESUME: pendingAct = LACT_RESUME; break;
            case P_STOP: pendingAct = LACT_STOP_GAME; break;
            case P_INSTALL: if (installIdx >= 0) { plat_install(installIdx); pendingAct = LACT_INSTALL; } break;
            case P_CONTROLLERS: mode = 7; ctlFromSet = false; break;
            default: break;
            }
            break;
        }
    } else if (mode == 9) {      /* account sign-in */
        int st = plat_account(acctWhich, NULL, 0, NULL, 0, NULL, 0);
        switch (a) {
        case A_OK:
            if (st == 2) { if (acctConfirm) { plat_account_signout(acctWhich); acctConfirm = 0; plat_haptic(HAP_PRESS); } else { acctConfirm = 1; plat_haptic(HAP_TICK); } }
            else if (st == 0 || st == 3) { plat_account_signin(acctWhich); plat_haptic(HAP_PRESS); }
            break;
        case A_BACK: case A_HOME:
            if (acctConfirm) { acctConfirm = 0; plat_haptic(HAP_SOFT); break; }
            if (st == 1 || st == 4) plat_account_cancel(acctWhich);
            mode = a == A_HOME ? 0 : 3; plat_haptic(HAP_SOFT); break;
        default: break;
        }
    } else if (mode == 10) {     /* Recent Sessions */
        switch (a) {
        case A_UP:   if (sessSel > 0) { sessSel--; plat_haptic(HAP_TICK); } break;
        case A_DOWN: if (sessSel < sessN - 1) { sessSel++; plat_haptic(HAP_TICK); } break;
        case A_BACK: mode = 3; plat_haptic(HAP_SOFT); break;
        case A_HOME: mode = 0; break;
        default: break;
        }
    } else if (mode == 8) {      /* Achievements */
        switch (a) {
        case A_UP:   if (achSel > 0) { achSel--; plat_haptic(HAP_TICK); } break;
        case A_DOWN: if (achSel < achN - 1) { achSel++; plat_haptic(HAP_TICK); } break;
        case A_BACK: mode = 3; plat_haptic(HAP_SOFT); break;
        case A_HOME: mode = 0; break;
        default: break;
        }
    } else if (mode == 7) {      /* Controllers */
        bool re = plat_pads_reordering();
        switch (a) {
        case A_OK: plat_pads_reorder(re ? 2 : 1); plat_haptic(HAP_PRESS); break;
        case A_MENU: if (re) { plat_pads_reorder(2); plat_haptic(HAP_PRESS); } break;
        case A_BACK: if (re) plat_pads_reorder(0); else { mode = ctlFromSet ? 3 : 0; if (ctlFromGame) { ctlFromGame = false; pendingAct = LACT_RESUME; } } plat_haptic(HAP_SOFT); break;
        case A_HOME: if (re) plat_pads_reorder(0); mode = 0; if (ctlFromGame) { ctlFromGame = false; pendingAct = LACT_RESUME; } break;
        default: break;
        }
    } else if (mode == 2) {
        if (a == A_BACK || a == A_HOME) { mode = 0; pendingAct = LACT_CANCEL_LAUNCH; }
        if (a == A_SORT) pendingAct = LACT_SHOW_LAUNCHER;         /* X: step aside so a launcher window can be clicked */
    } else if (mode == 4) {
        switch (a) {
        case A_UP:   if (nDl) { dlSel = (dlSel + nDl - 1) % nDl; plat_haptic(HAP_TICK); } break;
        case A_DOWN: if (nDl) { dlSel = (dlSel + 1) % nDl; plat_haptic(HAP_TICK); } break;
        case A_HOME: mode = 0; pendingAct = LACT_EXIT_TO_DESKTOP; break;
        case A_OK:   if (nDl && dlSel < nDl) {
                         LDownload *d = &dls[dlSel];
                         plat_download_action(d->idx, d->active ? 1 : d->paused ? 2 : 0); plat_haptic(HAP_PRESS);
                     } break;
        case A_OPTIONS: if (nDl && dlSel < nDl && !dls[dlSel].active && dlSel > nDlActive) { plat_download_action(dls[dlSel].idx, 3); plat_haptic(HAP_PRESS); } break;
        case A_SORT: if (nDl > nDlActive) { plat_start_updates(-1); plat_haptic(HAP_PRESS); } break;
        default: if (a == A_BACK || a == A_MENU || a == A_SETTINGS) mode = 0; break;
        }
    } else if (mode == 3 && setGame == -1) {                          /* main Settings: categories + their settings */
        int idx[32]; int n = set_cat_items(setCat, idx), k = 0;
        for (int j = 0; j < n; j++) if (idx[j] == setSel) k = j;
        switch (a) {
        case A_UP:   if (setFocus == 0) { if (setCat > 0) { setCat--; plat_haptic(HAP_TICK); } } else if (k > 0) { setSel = idx[k - 1]; plat_haptic(HAP_TICK); } break;
        case A_DOWN: if (setFocus == 0) { if (setCat < N_SET_CATS - 1) { setCat++; plat_haptic(HAP_TICK); } } else if (k < n - 1) { setSel = idx[k + 1]; plat_haptic(HAP_TICK); } break;
        case A_RIGHT: case A_OK:
            if (setFocus == 0) { if (n) { setFocus = 1; setSel = idx[0]; plat_haptic(HAP_SOFT); } }
            else change_setting(setSel, +1);
            break;
        case A_LEFT:
            if (setFocus == 1 && sets[setSel].nopts) change_setting(setSel, -1);
            else if (setFocus == 1) { setFocus = 0; plat_haptic(HAP_TICK); }
            break;
        case A_BACK: if (setFocus == 1) { setFocus = 0; plat_haptic(HAP_SOFT); } else mode = 0; break;
        case A_MENU: case A_SETTINGS: case A_OPTIONS: mode = 0; break;
        case A_HOME: mode = 0; pendingAct = LACT_EXIT_TO_DESKTOP; break;
        }
    } else if (mode == 3) {
        switch (a) {
        case A_UP:    if (nSets) { setSel = (setSel + nSets - 1) % nSets; plat_haptic(HAP_TICK); } break;
        case A_DOWN:  if (nSets) { setSel = (setSel + 1) % nSets; plat_haptic(HAP_TICK); } break;
        case A_LEFT:  change_setting(setSel, -1); break;
        case A_RIGHT: case A_OK: change_setting(setSel, +1); break;
        case A_BACK: case A_MENU: case A_SETTINGS: case A_OPTIONS: mode = 0; break;
        case A_HOME: mode = 0; pendingAct = LACT_EXIT_TO_DESKTOP; break;
        }
    } else if (mode == 6) {                                           /* art picker */
        int cols = pickKind ? 3 : 5;
        switch (a) {
        case A_LEFT:  if (pickSel > 0) { pickSel--; plat_haptic(HAP_TICK); } break;
        case A_RIGHT: if (pickSel < nPick - 1) { pickSel++; plat_haptic(HAP_TICK); } break;
        case A_UP:    if (pickSel - cols >= 0) { pickSel -= cols; plat_haptic(HAP_TICK); } break;
        case A_DOWN:  if (pickSel + cols < nPick) { pickSel += cols; plat_haptic(HAP_TICK); } else if (pickSel / cols < (nPick - 1) / cols) { pickSel = nPick - 1; plat_haptic(HAP_TICK); } break;
        case A_OK:
            if (pickSel < nPick && pickTex[pickSel]) {
                plat_art_choose(pickSel); pickChosen = true; plat_haptic(HAP_PRESS);
                mode = 3;                                             /* back to the game's options */
            }
            break;
        case A_BACK: mode = 3; break;
        case A_HOME: mode = 0; pendingAct = LACT_EXIT_TO_DESKTOP; break;
        }
    }
}
static bool in_rect(const SDL_FRect *r, float x, float y) { return x >= r->x && y >= r->y && x < r->x + r->w && y < r->y + r->h; }

/* keyboard and mouse */
static bool needReopen;
static bool kbInput;   /* last input came from the PC keyboard */
bool launcher_mouse_active(void) { return isOpen && (mouseMode || kbInput); }
void launcher_event(const SDL_Event *e) {
    if (!isOpen) return;
    switch (e->type) {
    /* a screen was plugged in / unplugged / changed resolution: rebuild at the new size */
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_DISPLAY_ADDED: case SDL_EVENT_DISPLAY_REMOVED: case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
    case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
        needReopen = true; return;
    case SDL_EVENT_KEY_DOWN: {
        kbInput = true;
        mouseMode = false; SDL_HideCursor();
        bool rep_ = e->key.repeat;
        switch (e->key.key) {
        case SDLK_LEFT:  do_action(A_LEFT); break;
        case SDLK_RIGHT: do_action(A_RIGHT); break;
        case SDLK_UP:    do_action(A_UP); break;
        case SDLK_DOWN:  do_action(A_DOWN); break;
        case SDLK_PAGEUP: if (!rep_) do_action(A_TABL); break;
        case SDLK_PAGEDOWN: if (!rep_) do_action(A_TABR); break;
        case SDLK_TAB: if (!rep_ && mode == 0) switch_tab(tab ^ 1); break;
        case SDLK_HOME: if (mode == 0) { if (tab) grid_set(0); else set_sel(0); } break;
        case SDLK_END:  if (mode == 0) { if (tab) grid_set(nSlots - 1); else set_sel(nSlots - 1); } break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: if (!rep_) do_action(A_OK); break;
        case SDLK_ESCAPE: case SDLK_BACKSPACE: if (!rep_) do_action(A_BACK); break;
        case SDLK_APPLICATION: case SDLK_P: if (!rep_) do_action(A_MENU); break;
        case SDLK_S: case SDLK_F1: if (!rep_) do_action(A_SETTINGS); break;
        case SDLK_O: case SDLK_Y: if (!rep_) do_action(A_SORT); break;
        case SDLK_G: case SDLK_X: if (!rep_) do_action(A_OPTIONS); break;
        default: break;
        }
        break; }
    case SDL_EVENT_MOUSE_MOTION: {
        if (!mouseMode) { mouseMode = true; SDL_ShowCursor(); }
        float x = e->motion.x, y = e->motion.y;
        SDL_RenderCoordinatesFromWindow(ren, x, y, &x, &y);
        if (mode == 1) for (int i = 0; i < N_POWER; i++) if (in_rect(&powerRows[i], x, y) && powerSel != i) { powerSel = i; plat_haptic(HAP_TICK); }
        if (mode == 3) for (int i = 0; i < nSets && i < 32; i++) if (in_rect(&setRows[i], x, y) && setSel != i) { setSel = i; plat_haptic(HAP_TICK); }
        cogHover = in_rect(&cogRect, x, y) ? 1.f : 0.f;
        if (mode == 0) {
            int tf = 0;
            for (int t = 0; t < 2; t++) if (in_rect(&tabRects[t], x, y)) tf = t + 1;
            if (nDl && in_rect(&dlRect, x, y)) tf = 3;
            if (in_rect(&ctlRect, x, y)) tf = 4;
            if (in_rect(&cogRect, x, y)) tf = 5;
            if (tf) { if (topFocus != tf) { topFocus = tf; plat_haptic(HAP_TICK); } mouseTop = true; }
            else if (mouseTop) { topFocus = 0; mouseTop = false; }
            {   /* hovering a game just outlines it; the selected game stays the big one until you click */
                int hv = -1;
                if (!tf) for (int i = 0; i < nSlots; i++) if (slots[i].rectFrame == frameNo && in_rect(&slots[i].rect, x, y)) { hv = i; break; }
                if (hv == cur_game()) hv = -1;
                if (hv != hoverIdx) { hoverIdx = hv; if (hv >= 0) plat_haptic(HAP_TICK); }
            }
        }
        if (mode == 4) for (int i = 0; i < nDl && i < 64; i++) if (in_rect(&dlRows[i], x, y) && dlSel != i) { dlSel = i; plat_haptic(HAP_TICK); }
        if (mode == 6) for (int i = 0; i < nPick; i++) if (in_rect(&pickRects[i], x, y) && pickSel != i) { pickSel = i; plat_haptic(HAP_TICK); }
        break; }
    case SDL_EVENT_MOUSE_WHEEL: {
        static float acc;
        acc += e->wheel.y;
        while (acc >= 1)  { do_action(mode == 0 && tab == 0 ? A_LEFT : A_UP); acc -= 1; }
        while (acc <= -1) { do_action(mode == 0 && tab == 0 ? A_RIGHT : A_DOWN); acc += 1; }
        if (e->wheel.x > 0.5f && mode == 0) do_action(A_RIGHT); else if (e->wheel.x < -0.5f && mode == 0) do_action(A_LEFT);
        break; }
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        if (!mouseMode) { mouseMode = true; SDL_ShowCursor(); }
        float x = e->button.x, y = e->button.y;
        SDL_RenderCoordinatesFromWindow(ren, x, y, &x, &y);
        if (e->button.button == SDL_BUTTON_RIGHT && mode == 0) {
            for (int i = 0; i < nSlots; i++)
                if (slots[i].rectFrame == frameNo && in_rect(&slots[i].rect, x, y)) {
                    if (tab == 1) grid_set(posOf[i]); else set_sel(i);
                    do_action(A_OPTIONS); return;
                }
        }
        if (e->button.button == SDL_BUTTON_RIGHT || e->button.button == SDL_BUTTON_X1) { do_action(A_BACK); break; }
        if (e->button.button != SDL_BUTTON_LEFT) break;
        for (int i = 0; i < nHintHits; i++) if (in_rect(&hintHits[i].r, x, y)) { do_action(hintHits[i].act); return; }
        if (mode == 1) {
            for (int i = 0; i < N_POWER; i++) if (in_rect(&powerRows[i], x, y)) { powerSel = i; do_action(A_OK); return; }
            if (!in_rect(&powerPanel, x, y)) do_action(A_BACK);
        } else if (mode == 4) { if (!in_rect(&dlPanel, x, y)) do_action(A_BACK); return;
        } else if (mode == 6) {
            for (int i = 0; i < nPick; i++) if (in_rect(&pickRects[i], x, y)) { pickSel = i; do_action(A_OK); return; }
        } else if (mode == 3) {
            if (setGame == -1) for (int c = 0; c < N_SET_CATS; c++) if (in_rect(&catRects[c], x, y)) { setCat = c; setFocus = 0; plat_haptic(HAP_TICK); return; }
            for (int i = 0; i < nSets && i < 32; i++) if (in_rect(&setRows[i], x, y)) { setSel = i; if (setGame == -1) setFocus = 1; change_setting(i, +1); return; }
            if (!in_rect(&setPanel, x, y)) do_action(A_BACK);
        } else if (mode == 0) {
            if (in_rect(&cogRect, x, y)) { do_action(A_SETTINGS); return; }
            if (in_rect(&ctlRect, x, y)) { topFocus = 0; mode = 7; ctlFromSet = false; plat_haptic(HAP_SOFT); return; }
            if (nDl && in_rect(&dlRect, x, y)) { mode = 4; dlSel = 0; plat_haptic(HAP_SOFT); return; }
            if (tab == 1 && in_rect(&sortRect, x, y)) { do_action(A_SORT); return; }
            for (int t = 0; t < 2; t++) if (in_rect(&tabRects[t], x, y)) { switch_tab(t); return; }
            for (int i = 0; i < nSlots; i++)
                if (slots[i].rectFrame == frameNo && in_rect(&slots[i].rect, x, y)) {
                    if (i == cur_game()) do_action(A_OK);
                    else { if (tab == 1) grid_set(posOf[i]); else set_sel(i); hoverIdx = -1; }
                    return;
                }
        }
        break; }
    }
}

static void set_sel(int s) {
    if (!homeN) return;
    if (s < 0) s = 0; if (s > homeN - 1) s = homeN - 1;
    if (s == sel) return;
    sel = s; selChangedAt = now_t;
    plat_haptic(tickKind);
}

/* meta line under a title: "Steam  •  43 hours played  •  Played 3 days ago" or "Xbox  •  Not played" */
static void meta_line(const LGame *g, char *meta, size_t cap) {
    char ago[64]; time_ago(g->lastPlayed, ago, sizeof ago);
    const char *dot = "   \xE2\x80\xA2   ";
    { int r = plat_running_game(); if (r >= 0 && plat_game(r) == g) { SDL_snprintf(meta, cap, "Now Playing%s%s", dot, g->source); return; } }
    if (g->flags & GF_NOTINSTALLED) { SDL_snprintf(meta, cap, "%s%sNot installed", g->source, dot); return; }
    if (g->playMinutes <= 0) { SDL_snprintf(meta, cap, "%s%sNot played", g->source, dot); return; }
    char pt[48];
    if (g->playMinutes >= 120) SDL_snprintf(pt, sizeof pt, "%d hours played", g->playMinutes / 60);
    else if (g->playMinutes >= 60) SDL_strlcpy(pt, "1 hour played", sizeof pt);
    else SDL_snprintf(pt, sizeof pt, "%d minute%s played", g->playMinutes, g->playMinutes == 1 ? "" : "s");
    if (ago[0]) SDL_snprintf(meta, cap, "%s%s%s%s%s", g->source, dot, pt, dot, ago);
    else SDL_snprintf(meta, cap, "%s%s%s", g->source, dot, pt);
}

/* one cover tile (shared by the home row and the library grid) */
/* vertical fade window for the library grid: fully hidden above fadeTop0 / below fadeBot1 */
static float fadeTop0 = -1e9f, fadeTop1 = -1e9f, fadeBot0 = 1e9f, fadeBot1 = 1e9f;
static float topFadeK = 1;
static float vis_at(float y) {
    float a = 1;
    if (y < fadeTop1) a = lerpf(1, clampf((y - fadeTop0) / (fadeTop1 - fadeTop0), 0, 1), topFadeK);
    if (y > fadeBot0) a = fminf(a, clampf((fadeBot1 - y) / (fadeBot1 - fadeBot0), 0, 1));
    return smooth(a);
}
static void draw_cover_inner(int i, float x, float y, float w, float h, float s, float fade, float sc);
static float crad(int i, float sc) { return (sc < 0.9f && slots[i].gcover) ? 14 * S : coverRad * sc; }   /* the cover's visible corner radius */
/* a pill in the cover's top-left corner. Sized for the tile (base), then scaled with the cover as it grows
   (z), so it zooms smoothly with the picture instead of being redrawn at a new size each frame. */
static void draw_badge(const char *lab, bool dot, float x, float y, float w, float base, float z, float a) {
    float fs = roundf(17 * S * base);                       /* fixed text size for this tile size */
    float padX = 12 * S * base, dt = 9 * S * base, bh = 30 * S * base, gap = dot ? dt + 8 * S * base : 0;
    float tw = text_w(lab, fs, 2), bw = padX * 2 + gap + tw;
    if (bw * z > w - 16 * S * base * z) return;
    float bx = x + 10 * S * base * z, by = y + 10 * S * base * z;
    draw_shape(bx, by, bw * z, bh * z, bh * z / 2, 1, 0, 0x0B0C10, 0x0B0C10, 0.85f * a);
    if (dot) draw_shape(bx + padX * z, by + (bh - dt) / 2 * z, dt * z, dt * z, dt * z / 2, 1, 0, 0x3DDC84, 0x3DDC84, a);
    TextTex *t = text_get(lab, (int)fs, 2);
    if (t) {   /* centre the letters' ink vertically in the pill */
        float inkMid = (fs * 0.93f - t->asc) + (t->iy0 + t->iy1 + 1) * 0.5f;
        text_draw_scaled(lab, fs, 2, bx + (padX + gap) * z, by + bh * z / 2 - inkMid * z, z, hexa(dot ? 0xFFFFFF : 0xC9CED8, a));
    }
}
static void draw_cover(int i, float x, float y, float w, float h, float s, float fade, float sc) {
    draw_cover_inner(i, x, y, w, h, s, fade, sc);
    if (plat_game(i)->flags & GF_NOTINSTALLED) {
        float v = fminf(vis_at(y), vis_at(y + h));
        if (v > 0.01f) draw_badge("Not installed", false, x, y, w, sc, w / (coverW * sc), fade * v);
    }
    if (i == plat_running_game()) {
        float v = fminf(vis_at(y), vis_at(y + h));
        if (v > 0.01f) draw_badge("Playing", true, x, y, w, sc, w / (coverW * sc), fade * v);
    }
    float hv = slots[i].hov * (1 - s);
    if (hv > 0.01f) {
        float v = fminf(vis_at(y), vis_at(y + h));
        if (v > 0.01f) draw_shape(x - 5 * S, y - 5 * S, w + 10 * S, h + 10 * S, crad(i, sc) + 5 * S, 1, 2.5f * S, C_ACC1, C_ACC2, hv * fade * v);
    }
}
/* carousel card on a drum: each strip of the card is projected with real perspective */
typedef struct { float x, z; } P2;
static void draw_cover_drum(int i, P2 a, P2 b, float f, float cxs, float cys, float h, float fade, float bright) {
    SDL_Texture *t = slots[i].cover;
    const int N = 28; SDL_Vertex v[(N + 1) * 2]; int idx[N * 6];
    float minx = 1e9f, maxx = -1e9f, maxh = 0;
    SDL_FColor c = { bright, bright, bright, fade };
    for (int j = 0; j <= N; j++) {
        float u = (float)j / N, px = a.x + (b.x - a.x) * u, pz = a.z + (b.z - a.z) * u;
        float sx = cxs + f * px / pz, hh = h * f / pz;
        v[j * 2]     = (SDL_Vertex){ { sx, cys - hh / 2 }, c, { u, 0 } };
        v[j * 2 + 1] = (SDL_Vertex){ { sx, cys + hh / 2 }, c, { u, 1 } };
        minx = fminf(minx, sx); maxx = fmaxf(maxx, sx); maxh = fmaxf(maxh, hh);
    }
    slots[i].rect.x = minx; slots[i].rect.y = cys - maxh / 2; slots[i].rect.w = maxx - minx; slots[i].rect.h = maxh; slots[i].rectFrame = frameNo;
    draw_shape(minx, cys - maxh / 2 + 14 * S, maxx - minx, maxh * 0.92f, 16 * S, 26 * S, 0, 0, 0, 0.45f * fade);
    if (!t) { draw_shape(minx, cys - maxh / 2, maxx - minx, maxh, 14 * S, 1, 0, 0x2A2E39, 0x23262F, fade); return; }
    for (int j = 0; j < N; j++) { int q0 = j * 2; int *q = idx + j * 6; q[0] = q0; q[1] = q0 + 1; q[2] = q0 + 2; q[3] = q0 + 2; q[4] = q0 + 1; q[5] = q0 + 3; }
    SDL_SetTextureColorModFloat(t, 1, 1, 1); SDL_SetTextureAlphaModFloat(t, 1);
    SDL_RenderGeometry(ren, t, v, (N + 1) * 2, idx, N * 6);
}
/* carousel side card: drawn as thin vertical strips whose height shrinks toward the far edge */
static void draw_cover_tilt(int i, float x, float y, float w, float h, float tilt, float fade) {
    slots[i].rect.x = x; slots[i].rect.y = y; slots[i].rect.w = w; slots[i].rect.h = h; slots[i].rectFrame = frameNo;
    SDL_Texture *t = slots[i].cover;
    float k = fabsf(tilt);                       /* 0 = flat, 0.2 = far edge 20% shorter */
    /* soft shadow under it */
    draw_shape(x, y + 14 * S, w, h * (1 - k * 0.5f), coverRad * (w / coverW), 26 * S, 0, 0, 0, 0.45f * fade);
    if (!t) { draw_shape(x, y + h * k * 0.25f, w, h * (1 - k * 0.5f), 14 * S, 1, 0, 0x2A2E39, 0x23262F, fade); return; }
    const int N = 24; SDL_Vertex v[(N + 1) * 2]; int idx[N * 6];
    float dim = 1.0f;            /* every cover at full brightness */
    SDL_FColor c = { dim, dim, dim, fade };
    for (int j = 0; j <= N; j++) {
        float u = (float)j / N;
        float nr = tilt > 0 ? 1 - u : u;       /* tilt > 0: card on the right, its right edge is far */
        float hh = h * (1 - k * (1 - nr));
        float yy = y + (h - hh) / 2, xx = x + w * u;
        v[j * 2]     = (SDL_Vertex){ { xx, yy },      c, { u, 0 } };
        v[j * 2 + 1] = (SDL_Vertex){ { xx, yy + hh }, c, { u, 1 } };
    }
    for (int j = 0; j < N; j++) { int a = j * 2; int *q = idx + j * 6; q[0] = a; q[1] = a + 1; q[2] = a + 2; q[3] = a + 2; q[4] = a + 1; q[5] = a + 3; }
    SDL_SetTextureColorModFloat(t, 1, 1, 1); SDL_SetTextureAlphaModFloat(t, 1);
    SDL_RenderGeometry(ren, t, v, (N + 1) * 2, idx, N * 6);
}
static void draw_cover_inner(int i, float x, float y, float w, float h, float s, float fade, float sc) {
    /* inside a fade window: draw the cover in thin strips so it melts away instead of being cut off */
    bool inFade = (y < fadeTop1) || (y + h > fadeBot0);
    if (inFade) {
        float vt = vis_at(y), vb = vis_at(y + h), vmin = fminf(vt, vb);
        slots[i].rect.x = x; slots[i].rect.y = y; slots[i].rect.w = w; slots[i].rect.h = h; slots[i].rectFrame = frameNo;
        if (fmaxf(vt, vb) <= 0.003f && vis_at(y + h * 0.5f) <= 0.003f) return;
        if (vmin > 0.01f) draw_shape(x, y + 16 * S * sc, w, h, 16 * S * sc, 28 * S * sc, 0, 0x000000, 0x000000, 0.55f * fade * vmin);
        if (s > 0.01f && vmin > 0.01f) {
            draw_shape(x - 5 * S, y - 5 * S, w + 10 * S, h + 10 * S, crad(i, sc) + 5 * S, 1, 3.5f * S, C_ACC1, C_ACC2, s * fade * vmin);
        }
        SDL_Texture *t = (sc < 0.9f && slots[i].gcover) ? slots[i].gcover : slots[i].cover;
        if (t) {
            float tw, th; SDL_GetTextureSize(t, &tw, &th);
            float dim = 1.0f; (void)s; SDL_SetTextureColorModFloat(t, dim, dim, dim);
            /* strips on whole screen pixels so they butt together with no seams */
            int Y0 = (int)roundf(y), Y1 = (int)roundf(y + h), X0 = (int)roundf(x), X1 = (int)roundf(x + w);
            int step = (int)ceilf(3 * S); if (step < 2) step = 2;
            for (int yy = Y0; yy < Y1; yy += step) {
                int y2 = yy + step < Y1 ? yy + step : Y1;
                float v = vis_at((yy + y2) * 0.5f); if (v <= 0.003f) continue;
                float a0 = (yy - y) / h, a1 = (y2 - y) / h;
                SDL_SetTextureAlphaModFloat(t, fade * v);
                SDL_FRect src = { 0, th * a0, tw, th * (a1 - a0) }, dst = { (float)X0, (float)yy, (float)(X1 - X0), (float)(y2 - yy) };
                SDL_RenderTexture(ren, t, &src, &dst);
            }
        }
        return;
    }
    slots[i].rect.x = x; slots[i].rect.y = y; slots[i].rect.w = w; slots[i].rect.h = h; slots[i].rectFrame = frameNo;
    draw_shape(x, y + 16 * S * sc, w, h, 16 * S * sc, 28 * S * sc, 0, 0x000000, 0x000000, 0.55f * fade);
    if (s > 0.01f) {
        draw_shape(x - 5 * S, y - 5 * S, w + 10 * S, h + 10 * S, crad(i, sc) + 5 * S, 1, 3.5f * S, C_ACC1, C_ACC2, s * fade);
    }
    SDL_Texture *ct = (sc < 0.9f && slots[i].gcover) ? slots[i].gcover : slots[i].cover;
    if (ct) {
        SDL_SetTextureAlphaModFloat(ct, fade);
        float dim = 1.0f;                   /* full brightness; the selected one just grows */
        SDL_SetTextureColorModFloat(ct, dim, dim, dim);
        SDL_FRect d = { x, y, w, h }; SDL_RenderTexture(ren, ct, NULL, &d);
        if (slots[i].coverState == 2) {      /* placeholder: name on the card */
            char nm[300]; const LGame *gg = plat_game(i);
            float k = w / coverW;
            text_fit(nm, sizeof nm, gg->name, 30 * S * k, 2, w - 36 * S * k);
            text_draw(nm, 30 * S * k, 2, x + 22 * S * k, y + h - 84 * S * k, 0, hexa(0xffffff, fade * 0.95f));
            text_draw(gg->source, 19 * S * k, 1, x + 22 * S * k, y + h - 44 * S * k, 0, hexa(0xffffff, fade * 0.6f));
        }
    } else {
        draw_shape(x, y, w, h, 14 * S, 1, 0, 0x262a33, 0x1a1d24, fade);
    }
    draw_shape(x, y, w, h, crad(i, sc), 1, 1.2f * S, 0xffffff, 0xffffff, 0.10f * fade);
}

static void draw_tabs(float a) {
    const char *names[2] = { "Home", "Library" };
    float px = 22 * S, h = 46 * S, gap = 6 * S, cy = 48 * S + 22 * S;
    float w0 = text_w(names[0], 22 * S, 1) + px * 2, w1 = text_w(names[1], 22 * S, 1) + px * 2;
    float total = w0 + w1 + gap + 12 * S, x = W / 2.f - total / 2;
    static int tabStyle = -1;
    if (tabStyle < 0) { const char *e = SDL_getenv("PADPILOT_TABSTYLE"); tabStyle = e ? SDL_atoi(e) : 2; }
    if (tabStyle == 0 || tabStyle == 2) draw_shape(x, cy - h / 2 - 6 * S, total, h + 12 * S, (h + 12 * S) / 2, 1, 0, 0x000000, 0x000000, 0.28f * a);
    float x0 = x + 6 * S, x1 = x0 + w0 + gap;
    tabRects[0].x = x0; tabRects[0].y = cy - h / 2; tabRects[0].w = w0; tabRects[0].h = h;
    tabRects[1].x = x1; tabRects[1].y = cy - h / 2; tabRects[1].w = w1; tabRects[1].h = h;
    float t = smooth(tabT), hx = lerpf(x0, x1, t), hw = lerpf(w0, w1, t);
    /* the page you're on */
    if (tabStyle == 0) draw_shape(hx, cy - h / 2, hw, h, h / 2, 1, 0, 0x000000, 0x000000, 0.88f * a);              /* black pill */
    else if (tabStyle == 1) {                                                                                         /* underline */
        float uw = hw - 2 * px + 8 * S, ux = hx + (hw - uw) / 2, uy = cy + h / 2 - 2 * S;
        draw_shape(ux, uy, uw, 4 * S, 2 * S, 1, 0, C_ACC1, C_ACC2, a);
    } else if (tabStyle == 2) draw_shape(hx, cy - h / 2, hw, h, h / 2, 1, 0, 0xffffff, 0xffffff, 0.16f * a);       /* frosted glass pill */
    else if (tabStyle == 3) {                                                                                         /* small dot */
        float d = 7 * S; draw_shape(hx + hw / 2 - d / 2, cy + h / 2 - 2 * S, d, d, d / 2, 1, 0, C_ACC1, C_ACC2, a);
    } else if (tabStyle == 4) {                                                                                       /* white pill, dark text */
        draw_shape(hx, cy - h / 2, hw, h, h / 2, 1, 0, 0xffffff, 0xffffff, 0.95f * a);
    }
    if (topFocus == 1 || topFocus == 2) {   /* focus: the same blue-purple outline as the games */
        SDL_FRect fr = tabRects[topFocus - 1];
        draw_shape(fr.x - 3 * S, fr.y - 3 * S, fr.w + 6 * S, fr.h + 6 * S, (fr.h + 6 * S) / 2, 1, 2.5f * S, C_ACC1, C_ACC2, a);
    }
    for (int i = 0; i < 2; i++) {
        float on = i ? t : 1 - t;
        RGBA c = { lerpf(hexa(C_SUB, 1).r, 1, on), lerpf(hexa(C_SUB, 1).g, 1, on), lerpf(hexa(C_SUB, 1).b, 1, on), a };
        if (tabStyle == 4) { RGBA k = hexa(0x101216, a); c.r = lerpf(c.r, k.r, on); c.g = lerpf(c.g, k.g, on); c.b = lerpf(c.b, k.b, on); }
        text_draw_cap_center(names[i], 22 * S, 1, tabRects[i].x + tabRects[i].w / 2, cy, c);
    }
    /* LB / RB live in the hint bar at the bottom now */
}

static void draw_settings_main(float p) {
    fill_rect(0, 0, (float)W, (float)H, hexa(0x0B0C10, p));
    float sh = (1 - p) * 30 * S;                                    /* slides in a little */
    float lx = 96 * S, top = 92 * S;
    text_draw("Settings", 44 * S, 2, lx, top - sh, 0, hexa(C_TEXT, p));
    /* categories */
    float cy = top + 92 * S, cw = 300 * S, chh = 60 * S;
    for (int c = 0; c < N_SET_CATS; c++) {
        float y = cy + c * (chh + 8 * S) - sh;
        catRects[c] = (SDL_FRect){ lx - 14 * S, y, cw, chh };
        bool on = c == setCat;
        if (on && setFocus == 0) {
            draw_shape(lx - 14 * S, y, cw, chh, 16 * S, 1, 0, 0x2A2E39, 0x23262F, p);
            draw_shape(lx - 14 * S, y, cw, chh, 16 * S, 1, 2.5f * S, C_ACC1, C_ACC2, p);
        } else if (on) draw_shape(lx - 14 * S, y, cw, chh, 16 * S, 1, 0, 0x22252E, 0x22252E, p);
        if (on) draw_shape(lx - 14 * S, y + 16 * S, 4 * S, chh - 32 * S, 2 * S, 1, 0, C_ACC1, C_ACC2, p);
        text_draw(SET_CATS[c], 26 * S, on ? 2 : 1, lx + 12 * S, y + chh / 2 - 26 * S * 0.62f, 0, hexa(on ? 0xffffff : C_SUB, p));
    }
    /* that category's settings */
    int idx[32]; int n = set_cat_items(setCat, idx);
    float rx = lx + cw + 60 * S, rw = W - rx - 96 * S, ry = top + 4 * S;
    text_draw(SET_CATS[setCat], 30 * S, 2, rx, ry - sh, 0, hexa(C_TEXT, p));
    float rowH = 92 * S, y0 = ry + 66 * S - sh;
    for (int i = 0; i < nSets && i < 32; i++) setRows[i] = (SDL_FRect){ -1, -1, 0, 0 };
    for (int k = 0; k < n; k++) {
        int i = idx[k]; const LSetting *st = &sets[i];
        float y = y0 + k * (rowH + 10 * S);
        setRows[i] = (SDL_FRect){ rx, y, rw, rowH };
        bool on = setFocus == 1 && i == setSel;
        draw_shape(rx, y, rw, rowH, 18 * S, 1, 0, on ? 0x2A2E39 : 0x181A21, on ? 0x23262F : 0x15171D, p);
        if (on) draw_shape(rx, y, rw, rowH, 18 * S, 1, 2.5f * S, C_ACC1, C_ACC2, p);
        const char *lab = set_label_short(st->label), *ds = set_desc(st->label);
        float tx = rx + 28 * S, right = rx + rw - 28 * S, mid = y + rowH / 2;
        float textMax = rw - 56 * S - (st->nopts ? 0 : 40 * S);
        if (st->nopts) {   /* leave room for the value pill */
            const char *v0 = st->opts[st->value] ? st->opts[st->value] : "";
            float vw0 = fminf(text_w(v0, 21 * S, 1), rw * 0.42f) + 92 * S;
            textMax = rw - 56 * S - vw0 - 24 * S;
        }
        char lb2[96], ds2[160]; text_fit(lb2, sizeof lb2, lab, 25 * S, 1, textMax); text_fit(ds2, sizeof ds2, ds, 18 * S, 0, textMax);
        text_draw(lb2, 25 * S, 1, tx, y + (ds[0] ? 20 : 33) * S, 0, hexa(on ? 0xffffff : C_TEXT, p));
        if (ds[0]) text_draw(ds2, 18 * S, 0, tx, y + 54 * S, 0, hexa(C_SUB, 0.9f * p));
        if (st->nopts == 0) {
            if (!strncmp(st->label, "Update Ready", 12)) draw_shape(right - 58 * S, mid - 7 * S, 14 * S, 14 * S, 7 * S, 1, 0, 0xffc83d, 0xffc83d, p);
            text_draw_ink_center("\xE2\x80\xBA", 34 * S, 1, right - 8 * S, mid, hexa(on ? 0xffffff : C_SUB, p)); continue; }
        /* value pill: < value > */
        const char *val = st->opts[st->value] ? st->opts[st->value] : "";
        char v2[64]; SDL_strlcpy(v2, val, sizeof v2);
        float maxV = rw * 0.42f; while (strlen(v2) > 4 && text_w(v2, 21 * S, 1) > maxV) { size_t L = strlen(v2); v2[L - 1] = 0; if (L > 4) SDL_strlcpy(v2 + L - 4, "...", 4); }
        float vw = text_w(v2, 21 * S, 1), pw2 = vw + 92 * S, ph2 = 42 * S, pxx = right - pw2;
        draw_shape(pxx, mid - ph2 / 2, pw2, ph2, ph2 / 2, 1, 0, on ? 0x3A4050 : 0x262A34, on ? 0x3A4050 : 0x262A34, p);
        text_draw_ink_center(v2, 21 * S, 1, pxx + pw2 / 2, mid, hexa(0xffffff, p));
        RGBA ac = hexa(on ? 0xffffff : C_DIM, p);
        text_draw_ink_center("\xE2\x80\xB9", 28 * S, 1, pxx + 22 * S, mid, ac);
        text_draw_ink_center("\xE2\x80\xBA", 28 * S, 1, pxx + pw2 - 22 * S, mid, ac);
    }
    setPanel = (SDL_FRect){ 0, 0, (float)W, (float)H };
    if (setFocus == 0) { int gl[] = { 0, 1 }; const char *lb[] = { "Select", "Back" }; hint_bar(gl, lb, 2, p); }
    else { int gl[] = { 0, 1 }; const char *lb[] = { "Change", "Back" }; hint_bar(gl, lb, 2, p); }
}
/* ---- Achievements (mode 8): the game's whole list, unlocked first ---- */
static SDL_Texture *achTex[ACH_MAX]; static char achTexPath[ACH_MAX][600];
static void ach_clear_tex(void) { for (int i = 0; i < ACH_MAX; i++) { if (achTex[i]) SDL_DestroyTexture(achTex[i]); achTex[i] = NULL; achTexPath[i][0] = 0; } }
static void open_achievements(int game) {
    achGame = game; achN = plat_achievements(game, achList, ACH_MAX, &achGot); if (achN > ACH_MAX) achN = ACH_MAX;
    achSel = 0; achScroll = 0; achRefreshT = now_t; ach_clear_tex(); mode = 8; plat_haptic(HAP_SOFT);
}
static void ach_date(long long when, char *out, size_t cap) {
    if (when <= 0) { SDL_strlcpy(out, "Unlocked", cap); return; }
    static const char *mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    SDL_DateTime dt; if (!SDL_TimeToDateTime((SDL_Time)when * SDL_NS_PER_SECOND, &dt, true)) { SDL_strlcpy(out, "Unlocked", cap); return; }
    SDL_snprintf(out, cap, "%s %d, %d", mon[(dt.month - 1) % 12], dt.day, dt.year);
}
static void draw_achievements(float p) {
    fill_rect(0, 0, (float)W, (float)H, hexa(0x0B0C10, p));
    if (now_t - achRefreshT > 1.0 && achGame >= 0) {          /* icons arriving, a new unlock: pick them up */
        achRefreshT = now_t; int g2 = 0; int n2 = plat_achievements(achGame, achList, ACH_MAX, &g2); if (n2 > ACH_MAX) n2 = ACH_MAX;
        if (n2 == achN) achGot = g2;
    }
    const LGame *g = achGame >= 0 ? plat_game(achGame) : NULL;
    float lx = 96 * S, rw = W - 2 * lx;
    text_draw(g ? g->name : "Achievements", 40 * S, 2, lx, 58 * S, 0, hexa(0xffffff, p));
    char sub[96]; int pc = achN ? (int)(100.0 * achGot / achN + 0.5) : 0;
    SDL_snprintf(sub, sizeof sub, "%d of %d achievements unlocked", achGot, achN);
    text_draw(sub, 21 * S, 1, lx, 114 * S, 0, hexa(C_SUB, p));
    {   /* progress bar + percent, right side of the heading */
        float bw = 360 * S, bh = 10 * S, bx = W - lx - bw, by = 126 * S;
        char pcs[16]; SDL_snprintf(pcs, sizeof pcs, "%d%%", pc);
        text_draw(pcs, 30 * S, 2, W - lx, 72 * S, 2, hexa(0xffffff, p));
        draw_shape(bx, by, bw, bh, bh / 2, 1, 0, 0x2A2E39, 0x2A2E39, p);
        if (achGot) draw_shape(bx, by, fmaxf(bh, bw * achGot / achN), bh, bh / 2, 1, 0, C_ACC1, C_ACC2, p);
    }
    float top = 170 * S, bottom = H - 100 * S, rowH = 96 * S, gap = 10 * S;
    float listH = bottom - top;
    float want = achSel * (rowH + gap) - listH / 2 + rowH / 2, maxS = fmaxf(0, achN * (rowH + gap) - gap - listH);
    want = clampf(want, 0, maxS); achScroll += (want - achScroll) * 0.25f;
    SDL_Rect clip = { 0, (int)top - 4, W, (int)(listH + 8) }; SDL_SetRenderClipRect(ren, &clip);
    int loads = 0;
    for (int i = 0; i < achN; i++) {
        float y = top + i * (rowH + gap) - achScroll;
        if (y + rowH < top - 4 || y > bottom + 4) continue;
        LAch *a = &achList[i]; bool on = i == achSel; float ra = a->unlocked ? 1.0f : 0.62f;
        draw_shape(lx, y, rw, rowH, 18 * S, 1, 0, on ? 0x2A2E39 : 0x1A1C23, on ? 0x23262F : 0x16181E, p);
        if (on) draw_shape(lx, y, rw, rowH, 18 * S, 1, 2.5f * S, C_ACC1, C_ACC2, p);
        /* icon */
        float isz = 64 * S, ix = lx + 18 * S, iy = y + (rowH - isz) / 2;
        if (a->icon[0] && strcmp(achTexPath[i], a->icon) && loads < 3) {
            loads++; SDL_strlcpy(achTexPath[i], a->icon, 600);
            int w2, h2; unsigned char *px = load_rgba(a->icon, &w2, &h2);
            if (achTex[i]) SDL_DestroyTexture(achTex[i]); achTex[i] = px ? upload(px, w2, h2, true) : NULL; if (px) stbi_image_free(px);
        }
        if (achTex[i]) {
            SDL_SetTextureAlphaModFloat(achTex[i], p * (a->unlocked ? 1 : 0.7f));
            SDL_FRect d = { roundf(ix), roundf(iy), roundf(isz), roundf(isz) }; SDL_RenderTexture(ren, achTex[i], NULL, &d);
        } else draw_shape(ix, iy, isz, isz, 10 * S, 1, 0, 0x2A2E39, 0x2A2E39, p);
        /* name, description */
        bool secret = a->hidden && !a->unlocked;
        const char *nm = secret ? "Hidden Achievement" : a->name, *ds = secret ? "Keep playing to find out" : a->desc;
        float tx = ix + isz + 22 * S, tmax = rw - (tx - lx) - 230 * S;
        char n2[128], d2[256]; text_fit(n2, sizeof n2, nm, 23 * S, 2, tmax); text_fit(d2, sizeof d2, ds, 18 * S, 0, tmax);
        text_draw(n2, 23 * S, 2, tx, y + (ds[0] ? 20 : 34) * S, 0, hexa(0xffffff, ra * p));
        if (ds[0]) text_draw(d2, 18 * S, 0, tx, y + 54 * S, 0, hexa(C_SUB, ra * p));
        /* right side: when, or locked */
        char when[48]; if (a->unlocked) ach_date(a->when, when, sizeof when); else SDL_strlcpy(when, "Locked", sizeof when);
        text_draw(when, 18 * S, a->unlocked ? 1 : 0, lx + rw - 24 * S, y + rowH / 2 - 11 * S, 2, hexa(a->unlocked ? C_TEXT : C_DIM, p));
    }
    SDL_SetRenderClipRect(ren, NULL);
    if (!achN) text_draw_ink_center("No achievements found for this game", 22 * S, 1, W / 2.f, H / 2.f, hexa(C_SUB, p));
    int gl[] = { 1 }; const char *lb[] = { "Back" }; hint_bar(gl, lb, 1, p);
}
/* ---- Recent Sessions (mode 10): like ArmPlay's: when, how long, Avg FPS, peak temperature, battery, achievements, PC ---- */
static void draw_sessions(float p) {
    fill_rect(0, 0, (float)W, (float)H, hexa(0x0B0C10, p));
    const LGame *g = sessGame >= 0 ? plat_game(sessGame) : NULL;
    float lx = 96 * S, rw = W - 2 * lx;
    text_draw(g ? g->name : "Recent Sessions", 40 * S, 2, lx, 58 * S, 0, hexa(0xffffff, p));
    char sub[96]; int tot = 0; for (int i = 0; i < sessN; i++) tot += sessList[i].minutes;
    SDL_snprintf(sub, sizeof sub, "Recent sessions  \xE2\x80\xA2  %d h %d m in the last %d", tot / 60, tot % 60, sessN);
    text_draw(sub, 21 * S, 1, lx, 114 * S, 0, hexa(C_SUB, p));
    float top = 170 * S, bottom = H - 100 * S, rowH = 96 * S, gap = 10 * S, listH = bottom - top;
    float want = sessSel * (rowH + gap) - listH / 2 + rowH / 2, maxS = fmaxf(0, sessN * (rowH + gap) - gap - listH);
    want = clampf(want, 0, maxS); sessScroll += (want - sessScroll) * 0.25f;
    SDL_Rect clip = { 0, (int)top - 4, W, (int)(listH + 8) }; SDL_SetRenderClipRect(ren, &clip);
    static const char *mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    for (int i = 0; i < sessN; i++) {
        float y = top + i * (rowH + gap) - sessScroll;
        if (y + rowH < top - 4 || y > bottom + 4) continue;
        LSession *s = &sessList[i]; bool on = i == sessSel;
        draw_shape(lx, y, rw, rowH, 18 * S, 1, 0, on ? 0x2A2E39 : 0x1A1C23, on ? 0x23262F : 0x16181E, p);
        if (on) draw_shape(lx, y, rw, rowH, 18 * S, 1, 2.5f * S, C_ACC1, C_ACC2, p);
        /* when + how long */
        char when[64] = "Played"; SDL_DateTime dt;
        if (SDL_TimeToDateTime((SDL_Time)s->start * SDL_NS_PER_SECOND, &dt, true)) {
            int h = dt.hour % 12; if (!h) h = 12;
            SDL_snprintf(when, sizeof when, "%s %d, %d:%02d %s", mon[(dt.month - 1) % 12], dt.day, h, dt.minute, dt.hour < 12 ? "AM" : "PM");
        }
        char len[32]; if (s->minutes >= 60) SDL_snprintf(len, sizeof len, "%d h %d m", s->minutes / 60, s->minutes % 60); else SDL_snprintf(len, sizeof len, "%d min", s->minutes);
        char head[100]; SDL_snprintf(head, sizeof head, "%s  \xE2\x80\xA2  %s", when, len);
        text_draw(head, 23 * S, 2, lx + 26 * S, y + 22 * S, 0, hexa(0xffffff, p));
        /* the numbers */
        char st[256] = ""; size_t o = 0;
        #define ADD(...) do { if (o) o += SDL_snprintf(st + o, sizeof st - o, "  \xE2\x80\xA2  "); o += SDL_snprintf(st + o, sizeof st - o, __VA_ARGS__); } while (0)
        if (s->fps > 0) ADD("Avg %d FPS", s->fps);
        if (s->temp > 0) ADD("Peak %d\xC2\xB0" "C", s->temp);
        if (s->battery >= 0) ADD("%d%% battery used", s->battery);
        if (s->ach >= 0) ADD(s->ach == 1 ? "%d achievement" : "%d achievements", s->ach);
        if (s->device[0]) ADD("%s", s->device);
        #undef ADD
        if (st[0]) { char st2[256]; text_fit(st2, sizeof st2, st, 18 * S, 0, rw - 52 * S); text_draw(st2, 18 * S, 0, lx + 26 * S, y + 58 * S, 0, hexa(C_SUB, p)); }
    }
    SDL_SetRenderClipRect(ren, NULL);
    if (!sessN) text_draw_ink_center("No sessions yet", 22 * S, 1, W / 2.f, H / 2.f, hexa(C_SUB, p));
    int gl[] = { 1 }; const char *lb[] = { "Back" }; hint_bar(gl, lb, 1, p);
}
static void draw_account(float p) {
    fill_rect(0, 0, (float)W, (float)H, hexa(0x0B0C10, p));
    char nm[160] = "", url[160] = "", code[32] = "";
    int st = plat_account(acctWhich, nm, sizeof nm, url, sizeof url, code, sizeof code);
    if (st != acctLast) { if (st == 2 && acctLast == 1) { plat_haptic(HAP_LAUNCH); acctInT = now_t; } acctLast = st; }
    const char *svc = acctWhich ? "Xbox" : "Epic Games";
    float cx = W / 2.f, y = H * 0.20f;
    char t[96]; SDL_snprintf(t, sizeof t, st == 2 ? "%s" : "Sign in to %s", svc);
    text_draw_ink_center(t, 44 * S, 2, cx, y, hexa(0xffffff, p)); y += 70 * S;
    if (st == 4) {
        text_draw_ink_center("Getting a sign-in code...", 24 * S, 1, cx, y + 60 * S, hexa(C_SUB, p));
    } else if (st == 1) {
        text_draw_ink_center("On your phone or computer, go to", 24 * S, 1, cx, y, hexa(C_SUB, p)); y += 58 * S;
        text_draw_ink_center(url, 40 * S, 2, cx, y, hexa(0xffffff, p)); y += 72 * S;
        text_draw_ink_center("and enter this code", 24 * S, 1, cx, y, hexa(C_SUB, p)); y += 74 * S;
        float cw = text_w(code, 54 * S, 2) + 80 * S, ch = 96 * S;
        draw_shape(cx - cw / 2, y - ch / 2, cw, ch, 22 * S, 1, 0, 0x1E2028, 0x1A1C23, p);
        draw_shape(cx - cw / 2, y - ch / 2, cw, ch, 22 * S, 1, 2.5f * S, C_ACC1, C_ACC2, p);
        text_draw_ink_center(code, 54 * S, 2, cx, y, hexa(0xffffff, p)); y += 100 * S;
        int dots = (int)(now_t * 2) % 4; char w2[64]; SDL_snprintf(w2, sizeof w2, "Waiting for you to sign in%.*s", dots, "...");
        text_draw(w2, 21 * S, 0, cx - text_w("Waiting for you to sign in...", 21 * S, 0) / 2, y - 10 * S, 0, hexa(C_DIM, p));
    } else if (st == 2) {
        char s1[200]; SDL_snprintf(s1, sizeof s1, "Signed in as %s", nm);
        text_draw_ink_center(s1, 28 * S, 1, cx, y + 20 * S, hexa(0x4FD46A, p)); y += 90 * S;
        const char *what = acctWhich ? "Achievements for your Xbox and Game Pass PC games show in each game's options (X)."
                                     : "Your Epic games (installed or not), playtime and achievements are in WinPlay.";
        text_draw_ink_center(what, 21 * S, 0, cx, y, hexa(C_SUB, p)); y += 40 * S;
        text_draw_ink_center(acctWhich ? "Signed in for this Windows account only, kept encrypted on this PC." : "Signed in for this Windows account only, kept encrypted on this PC.", 18 * S, 0, cx, y, hexa(C_DIM, p));
        if (acctConfirm) text_draw_ink_center("Press A again to sign out", 22 * S, 2, cx, y + 80 * S, hexa(0xE5483D, p));
    } else {
        text_draw_ink_center(nm[0] ? nm : "Not signed in", 24 * S, 1, cx, y + 40 * S, hexa(st == 3 ? 0xE5483D : C_SUB, p));
    }
    if (st == 2) { int gl[] = { 0, 1 }; const char *lb[] = { acctConfirm ? "Sign Out" : "Sign Out...", "Back" }; hint_bar(gl, lb, 2, p); }
    else if (st == 0 || st == 3) { int gl[] = { 0, 1 }; const char *lb[] = { "Try Again", "Back" }; hint_bar(gl, lb, 2, p); }
    else { int gl[] = { 1 }; const char *lb[] = { "Cancel" }; hint_bar(gl, lb, 1, p); }
    if (st == 2 && acctInT > 0 && now_t - acctInT > 2.5) { acctInT = -1; }
}
static void draw_settings(float p) {
    if (setGame == -1) { draw_settings_main(p); return; }
    float pw = 860 * S, rowH = 66 * S;
    float maxH = H - 200 * S;
    if (110 * S + nSets * rowH + 20 * S > maxH) rowH = (maxH - 130 * S) / (nSets > 0 ? nSets : 1);
    float ph = 110 * S + nSets * rowH + 20 * S;
    float sc = 0.94f + 0.06f * p, px = W / 2.f - pw * sc / 2, py = H / 2.f - ph * sc / 2 - 20 * S;
    fill_rect(0, 0, (float)W, (float)H, hexa(0x050608, 0.62f * p));
    draw_shape_scaled(px, py + 14 * S * sc, pw, ph, 28 * S, 40 * S, 0, 0, 0, 0.6f * p, sc);
    draw_shape_scaled(px, py, pw, ph, 28 * S, 1, 0, 0x1F222B, 0x14161C, 0.98f * p, sc);
    draw_shape_scaled(px, py, pw, ph, 28 * S, 1, 1.2f * S, 0xffffff, 0xffffff, 0.10f * p, sc);
    setPanel.x = px; setPanel.y = py; setPanel.w = pw * sc; setPanel.h = ph * sc;
    {
        char ttl[160] = "Settings"; if (setGame == -2) SDL_strlcpy(ttl, "Add a Game", sizeof ttl);
        if (setGame >= 0 && setGame < nSlots) { const LGame *g = plat_game(setGame); text_fit(ttl, sizeof ttl, g ? g->name : "Game", 34 * S, 2, pw - 80 * S); }
        text_draw_scaled(ttl, 34 * S, 2, px + 40 * S * sc, py + 38 * S * sc, sc, hexa(C_TEXT, p));
    }
    for (int i = 0; i < nSets && i < 32; i++) {
        float ry = py + (100 * S + i * rowH) * sc, rx = px + 22 * S * sc, rw = (pw - 44 * S) * sc, rh = (rowH - 8 * S) * sc;
        setRows[i].x = rx; setRows[i].y = ry; setRows[i].w = rw; setRows[i].h = rh;
        bool on = i == setSel;
        if (on) {
            draw_shape_scaled(rx, ry, pw - 44 * S, rowH - 8 * S, 16 * S, 14 * S, 0, C_ACC1, C_ACC2, 0.18f * p, sc);
            draw_shape_scaled(rx, ry, pw - 44 * S, rowH - 8 * S, 16 * S, 1, 0, 0x2A2E39, 0x23262F, p, sc);
            draw_shape_scaled(rx, ry, pw - 44 * S, rowH - 8 * S, 16 * S, 1, 2.5f * S, C_ACC1, C_ACC2, p, sc);
        }
        float ty = ry + rh / 2 - 24 * S * sc * 0.62f;
        text_draw_scaled(sets[i].label, 24 * S, 0, rx + 24 * S * sc, ty, sc, hexa(on ? 0xffffff : C_TEXT, p));
        RGBA vc = hexa(on ? 0xffffff : C_SUB, p);
        if (sets[i].nopts == 0) {
            if (!strncmp(sets[i].label, "Update Ready", 12)) draw_shape(rx + rw - 66 * S * sc, ry + rh / 2 - 7 * S * sc, 14 * S * sc, 14 * S * sc, 7 * S * sc, 1, 0, 0xffc83d, 0xffc83d, p);
            text_draw_ink_center("\xE2\x80\xBA", 30 * S, 1, rx + rw - 30 * S * sc, ry + rh / 2, vc);
        } else {
            const char *val = sets[i].opts[sets[i].value];
            float vw = text_w(val, 24 * S, 1) * sc, right = rx + rw - 26 * S * sc;
            if (on) {
                text_draw_ink_center("\xE2\x80\xBA", 28 * S, 1, right - 6 * S * sc, ry + rh / 2, vc);
                right -= 30 * S * sc;
            }
            text_draw_scaled(val, 24 * S, 1, right - vw, ty, sc, vc);
            if (on) text_draw_ink_center("\xE2\x80\xB9", 28 * S, 1, right - vw - 22 * S * sc, ry + rh / 2, vc);
        }
    }
    int gl[] = { 0, 1 }; const char *lb[] = { "Change", "Back" };
    hint_bar(gl, lb, 2, p);
}

static float lfPresentMs, lfUploadMs;
void launcher_frame_times(float *uploadMs, float *presentMs) { *uploadMs = lfUploadMs; *presentMs = lfPresentMs; }
int launcher_frame(const LInput *in) {
    if (isOpen && plat_home_layout() != layoutAtOpen) {
        int keepTab = tab, keepSel = sel, keepSet = setSel, wasMode = mode;
        launcher_close(); if (!launcher_open()) return LACT_EXIT_TO_DESKTOP;
        tab = keepTab; tabT = tab ? 1 : 0; if (keepSel < nSlots) { sel = keepSel; scroll = (float)sel; }
        if (wasMode == 3) { open_settings(); setSel = keepSet; setT = 1; }
    }
    if (needReorder && isOpen) {   /* favourite / hidden changed: re-order and keep the same game selected */
        needReorder = false;
        int keepTab = tab, keepSort = sortMode, keepSet = setSel; char id[96]; SDL_strlcpy(id, reorderId, sizeof id);
        bool keepMenu = reorderKeepMenu; reorderKeepMenu = true;
        launcher_close(); plat_resort(); if (!launcher_open()) return LACT_EXIT_TO_DESKTOP;
        tab = keepTab; tabT = tab ? 1 : 0; sortMode = keepSort;
        for (int i = 0; i < nSlots; i++) if (!strcmp(plat_game(i)->id, id)) {
            if (tab == 0 && i < homeN_guess()) { sel = i; scroll = (float)sel; } else { tab = 1; tabT = 1; }
            if (!order) build_order();
            if (order && posOf) gridSel = posOf[i];
            if (keepMenu) { setGame = i; nSets = plat_game_settings(i, &sets); setSel = keepSet; mode = 3; setT = 1; }
            break;
        }
    }
    if (needReopen && isOpen) {
        needReopen = false;
        int w = 0, h = 0; SDL_DisplayID d = target_display(); const SDL_DisplayMode *dm = d ? SDL_GetCurrentDisplayMode(d) : NULL;
        if (dm) { w = (int)(dm->w * dm->pixel_density); h = (int)(dm->h * dm->pixel_density); }
        if (!dm || w != W || h != H || SDL_GetDisplayForWindow(win) != d) {
            int keepTab = tab, keepSel = sel, keepMode = mode == 2 ? 2 : 0;
            launcher_close(); if (!launcher_open()) return LACT_EXIT_TO_DESKTOP;
            tab = keepTab; tabT = tab ? 1 : 0; if (keepSel < nSlots) { sel = keepSel; scroll = (float)sel; }
            if (keepMode == 2) mode = 2;
        }
    }
    if (!isOpen) return LACT_NONE;
    now_t = SDL_GetTicksNS() / 1e9; float dt = (float)(now_t - prev_t); prev_t = now_t; if (dt > 0.05f) dt = 0.05f;
    frameNo++;
    int action = LACT_NONE;
    nHintHits = 0;
    if (!order && nSlots) build_order();
    homeN = 0; for (int i = 0; i < nSlots; i++) if (!off_home(plat_game(i))) homeN = i + 1;
    if (order && (frameNo % 60) == 30 && mode == 0) {    /* a game just turned out to be a tool (looked up in the background): re-order */
        static unsigned lastEx; unsigned hx = 2166136261u;
        for (int i = 0; i < nSlots; i++) hx = (hx ^ (unsigned)off_home(plat_game(i))) * 16777619u;
        bool misplaced = false; for (int i = 0; i < homeN; i++) if (off_home(plat_game(i))) misplaced = true;
        if (hx != lastEx) {
            lastEx = hx;
            if (misplaced) { const LGame *g = plat_game(cur_game()); SDL_strlcpy(reorderId, g ? g->id : "", sizeof reorderId); needReorder = true; reorderKeepMenu = false; }
            else { int keep = order[gridSel]; build_order(); gridSel = posOf[keep]; }
        }
    }
    if (!homeN && nSlots) homeN = nSlots;
    if (tab == 0 && sel > homeN - 1 && homeN) sel = homeN - 1;
    { int g; while ((g = plat_art_changed(&artSeq)) >= 0) invalidate_art(g); }
    nDl = plat_downloads(dls, 64); nDlActive = 0; for (int k = 0; k < nDl; k++) if (dls[k].active) nDlActive++;
    if (!nDl && topFocus == 3) topFocus = 4;   /* downloads finished while focused: the controllers button */
    if ((sortMode == 2 || sortMode == 5) && order && (frameNo % 60) == 0) {         /* genres still arriving: regroup if any changed */
        static unsigned lastHash; unsigned hsh = 2166136261u;
        for (int i = 0; i < nSlots; i++) { hsh = hash_str(plat_game(i)->genre, hsh); hsh = hash_str(plat_game(i)->style, hsh); }
        if (hsh != lastHash) { int keep = order[gridSel]; lastHash = hsh; build_order(); gridSel = posOf[keep]; }
    }

    /* new art arrived: refresh placeholders and backdrop */
    unsigned gen = plat_art_generation();
    if (gen != lastGen) {
        lastGen = gen;
        for (int i = 0; i < nSlots; i++) if (slots[i].coverState == 2) slots[i].coverGen = 0;
        if (bgCur.idx >= 0 && !bgCur.hero) bgRequested = -1;      /* look for newly arrived art */
    }

    /* ---------- input ---------- */
    bool anyPad = in->up || in->down || in->left || in->right || in->a || in->b || in->x || in->y || in->lb || in->rb ||
                  in->start || in->back || in->guide || fabsf(in->lx) > 0.5f || fabsf(in->ly) > 0.5f;
    if (anyPad) kbInput = false;
    if (anyPad && mouseMode) { mouseMode = false; hoverIdx = -1; SDL_HideCursor(); }
    if (mode == 0 || mode == 3) {
        int step;
        int hdir = nav_dir(in), vdir = nav_dir_v(in);
        int dir2 = hdir ? (hdir < 0 ? 1 : 2) : vdir ? (vdir < 0 ? 3 : 4) : 0;     /* one repeat timer for all 4 directions */
        if (repeat_step(dir2, &step) && step) do_action(dir2 == 1 ? A_LEFT : dir2 == 2 ? A_RIGHT : dir2 == 3 ? A_UP : A_DOWN);
    }
    if (mode == 0) {
        /* right stick "click wheel": each slice of a circle moves one game, with a rumble tick.
           Clockwise = forward. Spin faster and each slice gets smaller, so a fast twirl flies through. */
        {
            static float lastAng, acc; static bool tracking;
            float mag = sqrtf(in->rx * in->rx + in->ry * in->ry);
            if (mag > 0.55f) {
                float ang = atan2f(in->ry, in->rx);
                if (tracking) {
                    float d = ang - lastAng;
                    while (d > (float)M_PI) d -= 2 * (float)M_PI;
                    while (d < -(float)M_PI) d += 2 * (float)M_PI;
                    acc += -d;
                    float speed = fabsf(d) / (dt > 0.001f ? dt : 0.016f);
                    float slice = speed > 12.f ? 0.26f : speed > 5.f ? 0.45f : 0.70f;  /* fast ~24, medium ~14, slow ~9 games per circle */
                    tickKind = HAP_DETENT;
                    while (acc >= slice)  { acc -= slice; move_any(+1); }
                    while (acc <= -slice) { acc += slice; move_any(-1); }
                    tickKind = HAP_TICK;
                }
                lastAng = ang; tracking = true;
                if (mouseMode) { mouseMode = false; SDL_HideCursor(); }
            } else { tracking = false; acc = 0; }
        }
        {   /* LB / RB switch tabs when released; pressing both together opens the quick app (e.g. G-Helper) */
            static bool chord, lbUsed, rbUsed;
            if (in->lb && in->rb) chord = true;          /* part of the G-Helper combo (LB+RB+LT+RT): no tab switch */
            if (!in->lb && prevIn.lb) { if (!chord) do_action(A_TABL); }
            if (!in->rb && prevIn.rb) { if (!chord) do_action(A_TABR); }
            if (!in->lb && !in->rb) chord = false;
            (void)lbUsed; (void)rbUsed;
        }
        if (EDGE(a)) do_action(A_OK);
        else if (EDGE(start)) do_action(A_MENU);
        else if (EDGE(back)) do_action(A_SETTINGS);
        else if (EDGE(y)) do_action(A_SORT);
        else if (EDGE(x)) do_action(A_OPTIONS);
        else if (EDGE(b)) do_action(A_BACK);
        else if (EDGE(guide)) do_action(A_HOME);
    } else if (mode == 1) {
        int step;
        if (repeat_step(nav_dir_v(in), &step) && step) do_action(step < 0 ? A_UP : A_DOWN);
        if (EDGE(a)) do_action(A_OK);
        else if (EDGE(b)) do_action(A_BACK);
        else if (EDGE(start)) do_action(A_MENU);
        else if (EDGE(back)) do_action(A_SETTINGS);
        else if (EDGE(guide)) do_action(A_HOME);
    } else if (mode == 9) {
        if (EDGE(a)) do_action(A_OK); else if (EDGE(b)) do_action(A_BACK); else if (EDGE(guide)) do_action(A_HOME);
    } else if (mode == 10) {
        int step; if (repeat_step(nav_dir_v(in), &step) && step) do_action(step < 0 ? A_UP : A_DOWN);
        if (EDGE(b)) do_action(A_BACK); else if (EDGE(guide)) do_action(A_HOME);
    } else if (mode == 8) {
        int step; if (repeat_step(nav_dir_v(in), &step) && step) do_action(step < 0 ? A_UP : A_DOWN);
        if (EDGE(b)) do_action(A_BACK); else if (EDGE(guide)) do_action(A_HOME);
    } else if (mode == 7) {
        if (EDGE(a)) do_action(A_OK); else if (EDGE(start)) do_action(A_MENU);
        else if (EDGE(b)) do_action(A_BACK); else if (EDGE(guide)) do_action(A_HOME);
    } else if (mode == 2) {
        if (EDGE(b)) do_action(A_BACK); else if (EDGE(guide)) do_action(A_HOME); else if (EDGE(x)) do_action(A_SORT);
    } else if (mode == 4) {
        int step; if (repeat_step(nav_dir_v(in), &step) && step) do_action(step < 0 ? A_UP : A_DOWN);
        if (EDGE(a)) do_action(A_OK); else if (EDGE(y)) do_action(A_SORT); else if (EDGE(x)) do_action(A_OPTIONS);
        else if (EDGE(b)) do_action(A_BACK); else if (EDGE(guide)) do_action(A_HOME);
    } else if (mode == 6) {
        int h = nav_dir(in), v = nav_dir_v(in), d = h ? (h < 0 ? 1 : 2) : v ? (v < 0 ? 3 : 4) : 0, o;
        if (repeat_step(d, &o) && o) do_action(o == 1 ? A_LEFT : o == 2 ? A_RIGHT : o == 3 ? A_UP : A_DOWN);
        if (EDGE(a)) do_action(A_OK); else if (EDGE(b)) do_action(A_BACK); else if (EDGE(guide)) do_action(A_HOME);
    } else if (mode == 3) {
        if (EDGE(x) && setGame >= 0) do_action(A_OPTIONS);
        if (EDGE(a)) do_action(A_OK);
        else if (EDGE(b)) do_action(A_BACK);
        else if (EDGE(back) || EDGE(start)) do_action(setGame == -1 ? A_MENU : A_BACK);
        else if (EDGE(guide)) do_action(A_HOME);
    }
    if (mode == 2 && !launchCalled && now_t - startAt > 0.45) { launchCalled = true; plat_launch(startIdx); pendingAct = LACT_LAUNCHED; }
    if (pendingAct != LACT_NONE) { action = pendingAct; pendingAct = LACT_NONE; }
    prevIn = *in;

    /* ---------- layout for the library grid ---------- */
    float tileW = 164 * S, tileH = tileW * 1.5f, gapX = 26 * S, gapY = 30 * S;
    gridCols = (int)((W - 2 * 96 * S + gapX) / (tileW + gapX)); if (gridCols < 1) gridCols = 1;
    float gridW = gridCols * tileW + (gridCols - 1) * gapX, gx0 = (W - gridW) / 2;
    float gTop = 236 * S, gBottom = H - 168 * S, headH = 56 * S;      /* gBottom: where the bottom fade starts */
    if (order) layout_rows(gridCols, tileH, gapY, headH);
    if (nSlots && grows) {
        GRow *r = &grows[rowOf[gridSel]];
        float top = r->y, bot = r->y + tileH;
        if (ggroups[groupOf[r->start]].name[0] && (r->start == 0 || groupOf[r->start - 1] != groupOf[r->start]))
            top = ggroups[groupOf[r->start]].y;                     /* first row of a group: keep its header in view */
        if (top < gridScrollTarget) gridScrollTarget = top;
        if (bot > gridScrollTarget + (gBottom - gTop) + 8 * S) gridScrollTarget = bot - (gBottom - gTop) - 8 * S;
        if (gridScrollTarget < 0) gridScrollTarget = 0;
    }

    /* ---------- animation ---------- */
    openT = approach(openT, 1, 7, dt);
    powerT = approach(powerT, mode == 1 ? 1 : 0, 16, dt);
    setT = approach(setT, mode == 3 ? 1 : 0, 16, dt);
    ctlT = approach(ctlT, mode == 7 ? 1 : 0, 16, dt);
    tabT = approach(tabT, (float)tab, 12, dt);
    {   /* catch up faster when far behind; finish without a visible snap */
        float t = (float)sel, v = scroll + (t - scroll) * (1 - expf(-(13 + 2.5f * fabsf(t - scroll)) * dt));
        scroll = fabsf(t - v) < 0.0002f ? t : v;
    }
    gridScroll = approach(gridScroll, gridScrollTarget, 14, dt);
    if (fabsf(gridScroll - gridScrollTarget) < 0.5f) gridScroll = gridScrollTarget;
    for (int i = 0; i < nSlots; i++) {
        slots[i].hov = approach(slots[i].hov, (mouseMode && i == hoverIdx) ? 1.f : 0.f, 22, dt);
        float target = i == sel ? 1.f : 0.f, gt = (order && i == order[gridSel]) ? 1.f : 0.f;
        if (fabsf(slots[i].sel - target) > 0.0005f) slots[i].sel = approach(slots[i].sel, target, 15, dt);
        if (fabsf(slots[i].gsel - gt) > 0.0005f) slots[i].gsel = approach(slots[i].gsel, gt, 18, dt);
    }
    int cg = cur_game();
    if (titleIdx != cg) { titleIdx = cg; titleT = 0; }
    titleT = approach(titleT, 1, 10, dt);
    cogHover = approach(cogHover, cogHover, 1, dt);

    /* images are prepared on a background thread; here we only queue requests and upload results */
    { Uint64 u0 = SDL_GetTicksNS(); loader_collect(); lfUploadMs = (SDL_GetTicksNS() - u0) / 1e6f; }
    if (nSlots && bgRequested != cg && (bgCur.idx != cg || !bgCur.hero) && now_t - selChangedAt > 0.10) {
        if (queue_job(JOB_BACKDROP, cg, -1)) bgRequested = cg;
    }
    bgCur.alpha = approach(bgCur.alpha, 1, 8, dt);
    {   /* follow the new picture as soon as it starts fading in (one quick ~0.2 s ease, not two chained ones) */
        bool cur = bgCur.alpha > 0.2f || bgPrev.idx < 0;
        float lL = cur ? bgCur.lumL : bgPrev.lumL, lR = cur ? bgCur.lumR : bgPrev.lumR;
        /* either white or solid black, never in between (a little hysteresis so it can't flicker) */
        static float tgtL, tgtR;
        if (lL > 0.56f) tgtL = 1; else if (lL < 0.48f) tgtL = 0;
        if (lR > 0.56f) tgtR = 1; else if (lR < 0.48f) tgtR = 0;
        if (plat_home_layout() == 1) tgtL = tgtR = 0;
        topDarkL = approach(topDarkL, tgtL, 14, dt);
        topDarkR = approach(topDarkR, tgtR, 14, dt);
    }
    /* which covers are wanted: around the selection on Home, the visible rows in the Library */
    {
        int want[256]; int prio[256]; int nw = 0;
        if (tab == 0 || tabT < 0.999f)
            for (int d = 0; d <= 10; d++) for (int s2 = -1; s2 <= 1; s2 += 2) {
                int i = sel + d * s2; if (i >= 0 && i < nSlots && nw < 256) { want[nw] = i; prio[nw++] = d; }
                if (d == 0) break;
            }
        if (order && grows && (tab == 1 || tabT > 0.001f)) {
            float lo = gridScroll - tileH * 1.5f, hi = gridScroll + (gBottom - gTop) + tileH * 1.5f;
            for (int r = 0; r < nGRows; r++) {
                if (grows[r].y + tileH < lo || grows[r].y > hi) continue;
                for (int c = 0; c < grows[r].count && nw < 256; c++) { int p = grows[r].start + c; want[nw] = order[p]; prio[nw++] = abs(p - gridSel) / 2; }
            }
        }
        for (int k = 0; k < nw; k++) slots[want[k]].keepFrame = frameNo;
        if (order && grows && (tab == 1 || tabT > 0.001f)) {      /* library-size covers for the visible rows */
            float lo = gridScroll - tileH * 1.5f, hi = gridScroll + (gBottom - gTop) + tileH * 1.5f;
            for (int r = 0; r < nGRows && pendingCovers < 12; r++) {
                if (grows[r].y + tileH < lo || grows[r].y > hi) continue;
                for (int c = 0; c < grows[r].count && pendingCovers < 12; c++) {
                    Slot *sl = &slots[order[grows[r].start + c]];
                    if (sl->gcoverState == 0 && sl->coverState == 1)
                        if (queue_job(JOB_GCOVER, order[grows[r].start + c], abs(grows[r].start + c - gridSel) / 2)) { sl->gcoverState = 3; pendingCovers++; }
                }
            }
        }
        for (int pass = 0; pass < nw && pendingCovers < 8; pass++) {
            int best = -1; for (int k = 0; k < nw; k++) if (want[k] >= 0 && (best < 0 || prio[k] < prio[best])) best = k;
            if (best < 0) break;
            Slot *sl = &slots[want[best]];
            if (sl->coverState == 0 || (sl->coverState == 2 && sl->coverGen != gen))
                if (queue_job(JOB_COVER, want[best], prio[best])) { sl->coverState = 3; pendingCovers++; }
            want[best] = -1;
        }
        for (int i = 0; i < nSlots; i++)
            if ((slots[i].coverState == 1 || slots[i].coverState == 2) && frameNo - slots[i].keepFrame > 90 &&
                abs(i - sel) > 16) { SDL_DestroyTexture(slots[i].cover); slots[i].cover = NULL; slots[i].coverState = 0; }
        for (int i = 0; i < nSlots; i++)
            if (slots[i].gcoverState == 1 && frameNo - slots[i].keepFrame > 90) { SDL_DestroyTexture(slots[i].gcover); slots[i].gcover = NULL; slots[i].gcoverState = 0; }
    }

    /* ---------- draw ---------- */
    launchT = approach(launchT, mode == 2 ? 1.f : 0.f, 7, dt);
    float A = smooth(openT) * (1 - smooth(launchT));
    SDL_SetRenderDrawColorFloat(ren, hexa(C_BG, 1).r, hexa(C_BG, 1).g, hexa(C_BG, 1).b, 1);
    SDL_RenderClear(ren);
    bool carousel = plat_home_layout() == 1;
    if (carousel) {   /* no artwork: just its colours, blurred into a soft glow */
        Backdrop *bs[2] = { &bgPrev, &bgCur }; float as[2] = { 1 - bgCur.alpha, bgCur.alpha };
        for (int k = 0; k < 2; k++) if (bs[k]->accent && as[k] > 0.003f) {
            SDL_SetTextureScaleMode(bs[k]->accent, SDL_SCALEMODE_LINEAR);
            SDL_SetTextureAlphaModFloat(bs[k]->accent, as[k]); SDL_SetTextureColorModFloat(bs[k]->accent, 0.50f, 0.50f, 0.55f);
            SDL_FRect src = { 0.5f, 0.5f, 5, 3 }, d = { 0, 0, (float)W, (float)H };   /* centre-to-centre: smooth gradient */
            SDL_RenderTexture(ren, bs[k]->accent, &src, &d);
        }
    } else {
        draw_backdrop(&bgPrev, (1 - bgCur.alpha));
        draw_backdrop(&bgCur, bgCur.alpha);
    }
    if (texHGrad && !carousel) { SDL_FRect d = { 0, 0, W * 0.75f, (float)H }; SDL_RenderTexture(ren, texHGrad, NULL, &d); }
    if (texVGrad) { SDL_FRect d = { 0, 0, (float)W, (float)H }; SDL_RenderTexture(ren, texVGrad, NULL, &d); }
    float tt = smooth(tabT);
    if (tt > 0.001f) fill_rect(0, 0, (float)W, (float)H, hexa(0x07080B, 0.45f * tt * A));   /* library: a little darker */

    float rise = (1 - A) * 40 * S;
    draw_top_bar(A);
    if (nSlots) draw_tabs(A);

    if (!nSlots) {
        text_draw("No games found yet", 54 * S, 2, W / 2.f, H * 0.42f, 1, hexa(C_TEXT, A));
        text_draw("Install games with Steam, Epic, GOG or the Xbox app, or add your own in PadPilot's settings.", 24 * S, 0, W / 2.f, H * 0.42f + 84 * S, 1, hexa(C_SUB, A));
    } else {
        /* ===== Home: title + recent row ===== */
        float hA = A * (1 - tt), hx = -tt * 160 * S;
        if (hA > 0.003f) {
            const LGame *g = plat_game(sel);
            float tA = hA * (tab == 0 ? smooth(titleT) : 1), slide = (tab == 0 ? (1 - smooth(titleT)) * 18 * S : 0) + hx;
            char title[300], meta[200];
            if (plat_home_layout() == 1) {
                /* centred between the top bar and the top of the selected card */
                float cardTop = (210 * S + (H - 100 * S)) / 2 - coverH / 2.f, barBottom = 74 * S;
                text_fit(title, sizeof title, g->name, 58 * S, 2, W * 0.8f);
                text_draw_cap_center(title, 58 * S, 2, W / 2.f, (barBottom + cardTop) / 2 + rise + (1 - smooth(titleT)) * 10 * S, hexa(C_TEXT, tA));
            } else {
                text_fit(title, sizeof title, g->name, 64 * S, 2, W * 0.62f);
                float ty = 300 * S + rise;
                text_draw(title, 64 * S, 2, 96 * S + slide, ty, 0, hexa(C_TEXT, tA));
                meta_line(g, meta, sizeof meta);
                text_draw(meta, 24 * S, 0, 98 * S + slide, ty + 88 * S, 0, hexa(C_SUB, tA));
            }

            float small = 0.82f, gap = 26 * S, step = coverW * small + gap, extra = coverW * (1 - small);
            float cy = 720 * S + rise, x0 = 96 * S + hx;
            int lo = (int)floorf(scroll) - 12, hi = (int)ceilf(scroll) + 14;
            if (lo < 0) lo = 0; if (hi > homeN - 1) hi = homeN - 1;
            if (plat_home_layout() == 1) {   /* ===== carousel: selected game centred, the rest tilt away ===== */
                float ccx = W / 2.f; cy = (210 * S + (H - 100 * S)) / 2 + rise;
                int order2[64], n2 = 0;
                for (int i = lo; i <= hi && n2 < 64; i++) if (fabsf(i - scroll) < 7.5f) order2[n2++] = i;
                /* farthest first, so nearer cards overlap them */
                for (int a = 0; a < n2; a++) for (int b = a + 1; b < n2; b++)
                    if (fabsf(order2[b] - scroll) > fabsf(order2[a] - scroll)) { int t = order2[a]; order2[a] = order2[b]; order2[b] = t; }
                /* cards sit on the outside of a drum: the middle one faces you, the rest curve away */
                float R = coverW * 7.0f, Dz = coverW * 2.4f, f = Dz, step = (coverW * 1.12f) / R;   /* a slight curve; cards run off the screen */
                for (int k = 0; k < n2; k++) {
                    int i = order2[k]; float d = i - scroll;
                    float phi = d * step;
                    if (fabsf(phi) > 1.30f) continue;
                    float fade = hA * clampf((1.30f - fabsf(phi)) / 0.40f, 0, 1);
                    if (fade <= 0.003f) continue;
                    float sn = sinf(phi), cs = cosf(phi), hw = coverW / 2.f;
                    P2 cpt = { R * sn, Dz + R * (1 - cs) };
                    P2 l = { cpt.x - hw * cs, cpt.z - hw * sn }, r = { cpt.x + hw * cs, cpt.z + hw * sn };
                    float ss = slots[i].sel;              /* the selected one: brighter + outline, all eased (no swap at the end) */
                    draw_cover_drum(i, l, r, f, ccx, cy, (float)coverH, fade, 1.0f); 
                    float hv = slots[i].hov;
                    if (hv > 0.01f) { SDL_FRect rr = slots[i].rect; draw_shape(rr.x - 5 * S, rr.y - 5 * S, rr.w + 10 * S, rr.h + 10 * S, 19 * S, 1, 2.5f * S, C_ACC1, C_ACC2, hv * fade); }
                    if (ss > 0.01f) { SDL_FRect rr = slots[i].rect; draw_shape(rr.x - 5 * S, rr.y - 5 * S, rr.w + 10 * S, rr.h + 10 * S, 19 * S, 1, 3.5f * S, C_ACC1, C_ACC2, ss * fade); }
                }
                goto homeDone;
            }
            float before = 0;
            for (int i = lo; i < nSlots && i < (int)floorf(scroll); i++) before += extra * slots[i].sel;
            if ((int)floorf(scroll) >= 0 && (int)floorf(scroll) < nSlots) before += extra * slots[(int)floorf(scroll)].sel * (scroll - floorf(scroll));
            for (int pass = 0; pass < 2; pass++) {
                float run = 0;
                for (int i = lo; i <= hi; i++) {
                    float x = x0 + (i - scroll) * step + run - before;
                    run += extra * slots[i].sel;
                    if ((pass == 0) == (i == sel)) continue;
                    float sc = small + (1 - small) * slots[i].sel;
                    float w = coverW * sc, h = coverH * sc, y = cy - h / 2;
                    if (x > W + 20 || x + w < -W * 0.5f) continue;
                    float fade = hA * clampf(1 - (x - W * 0.82f) / (W * 0.25f), 0.25f, 1);
                    if (x < x0 - 10 * S) fade *= clampf(1 + (x - x0) / (coverW * 0.9f), 0, 1);
                    if (tab == 0) draw_cover(i, x, y, w, h, slots[i].sel, fade, sc);
                    else { SDL_FRect keep = slots[i].rect; unsigned kf = slots[i].rectFrame; draw_cover(i, x, y, w, h, slots[i].sel, fade, sc); slots[i].rect = keep; slots[i].rectFrame = kf; }
                }
            }
            char cnt[32]; SDL_snprintf(cnt, sizeof cnt, "%d / %d", sel + 1, homeN);
            text_draw(cnt, 19 * S, 1, 96 * S + hx, cy + coverH / 2.f + 46 * S, 0, hexa(C_DIM, hA));
            homeDone:;
        }
        /* ===== Library: A-Z grid ===== */
        float lA = A * tt, lx = (1 - tt) * 160 * S;
        if (lA > 0.003f && order) {
            const LGame *g = plat_game(order[gridSel]);
            float tA = lA * (tab == 1 ? smooth(titleT) : 1);
            char title[300], meta[200];
            text_fit(title, sizeof title, g->name, 42 * S, 2, W * 0.62f);
            text_draw(title, 42 * S, 2, gx0 + lx, 124 * S, 0, hexa(C_TEXT, tA));
            meta_line(g, meta, sizeof meta);
            text_draw(meta, 21 * S, 0, gx0 + 2 * S + lx, 180 * S, 0, hexa(C_SUB, tA));
            /* sort pill (Y) */
            {
                char st[64]; SDL_snprintf(st, sizeof st, "Sort: %s", SORT_NAMES[sortMode]);
                float tw = text_w(st, 20 * S, 1), gw2; button_glyph(-10000, 0, 8, 0, &gw2);
                float pw = tw + gw2 + 46 * S, ph = 44 * S, px = gx0 + gridW - pw + lx, py = 150 * S;
                draw_shape(px, py, pw, ph, ph / 2, 1, 0, 0x000000, 0x000000, 0.30f * lA);
                draw_shape(px, py, pw, ph, ph / 2, 1, 1.2f * S, 0xffffff, 0xffffff, 0.12f * lA);
                button_glyph(px + 10 * S, py + ph / 2, 8, lA, &gw2);
                text_draw_cap_center(st, 20 * S, 1, px + 10 * S + gw2 + 12 * S + tw / 2, py + ph / 2, hexa(C_TEXT, lA));
                sortRect.x = px; sortRect.y = py; sortRect.w = pw; sortRect.h = ph;
            }
            /* covers fade out before they reach the title above or the hints below */
            /* bottom: fully faded 40px above the hints, so there's always clean space under the keys */
            fadeTop0 = 206 * S; fadeTop1 = gTop + 24 * S;
            topFadeK = smooth(clampf(gridScroll / (60 * S), 0, 1));   /* top fade only once something is scrolled under it */ fadeBot0 = gBottom; fadeBot1 = H - 108 * S;
            SDL_Rect clip = { 0, (int)(206 * S), W, (int)(H - 108 * S - 206 * S) };
            SDL_SetRenderClipRect(ren, &clip);
            /* group headers */
            for (int gi = 0; gi < nGGroups; gi++) {
                if (!ggroups[gi].name[0]) continue;
                float hy = gTop + ggroups[gi].y - gridScroll;
                if (hy < gTop - headH - 40 * S || hy > gBottom + 10 * S) continue;
                float ea = lA * vis_at(hy + 14 * S);
                float w1 = text_draw(ggroups[gi].name, 26 * S, 2, gx0 + lx, hy + 6 * S, 0, hexa(C_TEXT, ea));
                char c2[24]; SDL_snprintf(c2, sizeof c2, "%d", ggroups[gi].count);
                text_draw(c2, 20 * S, 1, gx0 + lx + w1 + 12 * S, hy + 11 * S, 0, hexa(C_DIM, ea));
                fill_rect(gx0 + lx + w1 + 12 * S + text_w(c2, 20 * S, 1) + 16 * S, hy + 22 * S,
                          gridW - (w1 + 12 * S + text_w(c2, 20 * S, 1) + 16 * S), 1.5f * S, hexa(0xffffff, 0.10f * ea));
            }
            for (int pass = 0; pass < 2 && grows; pass++)
                for (int r = 0; r < nGRows; r++) {
                    float ry0 = gTop + grows[r].y - gridScroll;
                    if (ry0 + tileH < gTop - 60 * S || ry0 > gBottom + 60 * S) continue;
                    for (int c = 0; c < grows[r].count; c++) {
                        int p = grows[r].start + c, i = order[p];
                        if ((pass == 0) == (p == gridSel)) continue;
                        float s2 = slots[i].gsel, scl = 1 + 0.07f * s2;
                        float w = tileW * scl, h = tileH * scl;
                        float x = gx0 + c * (tileW + gapX) - (w - tileW) / 2 + lx;
                        float y = ry0 - (h - tileH) / 2;
                        float edge = 1;
                        if (tab == 1) draw_cover(i, x, y, w, h, s2, lA * edge, tileW / coverW);
                        else { SDL_FRect keep = slots[i].rect; unsigned kf = slots[i].rectFrame; draw_cover(i, x, y, w, h, s2, lA * edge, tileW / coverW); slots[i].rect = keep; slots[i].rectFrame = kf; }
                    }
                }
            SDL_SetRenderClipRect(ren, NULL);
            fadeTop0 = fadeTop1 = -1e9f; fadeBot0 = fadeBot1 = 1e9f; topFadeK = 1;
        }
    }

    /* hints */
    if (mode == 0) {
        int gl[] = { 4, 0, 9, 5, 2, 1 }; const char *lb[] = { "Library", "Play", "Options", "Settings", "Power", "Desktop" };
        int gl2[] = { 4, 0, 9, 8, 5, 2, 1 }; const char *lb2[] = { "Home", "Play", "Options", "Sort", "Settings", "Power", "Desktop" };
        if (nSlots && cur_game() == plat_running_game()) { lb[1] = "Resume"; lb2[1] = "Resume"; }
        else if (nSlots && (plat_game(cur_game())->flags & GF_NOTINSTALLED)) { lb[1] = "Install"; lb2[1] = "Install"; }
        if (nSlots && tab == 1) hint_bar(gl2, lb2, 7, A);
        else if (nSlots) hint_bar(gl, lb, 6, A); else { int g2[] = { 5, 2, 1 }; const char *l2[] = { "Settings", "Power", "Desktop" }; hint_bar(g2, l2, 3, A); }
    }

    /* power menu */
    if (powerT > 0.003f) {
        float p = smooth(powerT);
        fill_rect(0, 0, (float)W, (float)H, hexa(0x050608, 0.62f * p));
        float pw = 560 * S, rowH = 70 * S, ph = 110 * S + N_POWER * rowH + 20 * S;
        float sc = 0.94f + 0.06f * p, px = W / 2.f - pw * sc / 2, py = H / 2.f - ph * sc / 2;
        draw_shape_scaled(px, py + 14 * S * sc, pw, ph, 28 * S, 40 * S, 0, 0, 0, 0.6f * p, sc);
        draw_shape_scaled(px, py, pw, ph, 28 * S, 1, 0, 0x1F222B, 0x14161C, 0.98f * p, sc);
        powerPanel.x = px; powerPanel.y = py; powerPanel.w = pw * sc; powerPanel.h = ph * sc;
        draw_shape_scaled(px, py, pw, ph, 28 * S, 1, 1.2f * S, 0xffffff, 0xffffff, 0.10f * p, sc);
        {   /* title: "Power", or the running game's name (shortened to fit) */
            char tt[160]; SDL_strlcpy(tt, powerTitle, sizeof tt);
            while (strlen(tt) > 4 && text_w(tt, 34 * S, 2) > pw - 80 * S) { size_t n = strlen(tt); while (n > 0 && (tt[n - 1] & 0xC0) == 0x80) n--; tt[n - 1] = 0; if (n > 4) SDL_strlcpy(tt + n - 4, "...", 4); }
            text_draw_scaled(tt, 34 * S, 2, px + 40 * S * sc, py + 38 * S * sc, sc, hexa(C_TEXT, p));
        }
        for (int i = 0; i < N_POWER; i++) {
            float ry = py + (100 * S + i * rowH) * sc, rx = px + 22 * S * sc, rw = (pw - 44 * S) * sc, rh = (rowH - 10 * S) * sc;
            powerRows[i].x = rx; powerRows[i].y = ry; powerRows[i].w = rw; powerRows[i].h = rh;
            bool on = i == powerSel;
            if (on) {
                draw_shape_scaled(rx, ry, pw - 44 * S, rowH - 10 * S, 16 * S, 14 * S, 0, C_ACC1, C_ACC2, 0.18f * p, sc);
                draw_shape_scaled(rx, ry, pw - 44 * S, rowH - 10 * S, 16 * S, 1, 0, 0x2A2E39, 0x23262F, p, sc);
                draw_shape_scaled(rx, ry, pw - 44 * S, rowH - 10 * S, 16 * S, 1, 2.5f * S, C_ACC1, C_ACC2, p, sc);
            }
            text_draw_scaled(powerLabel[i], 26 * S, 0, rx + 26 * S * sc, ry + rh / 2 - 26 * S * sc * 0.62f, sc, hexa(on ? 0xffffff : C_SUB, p));
        }
        int gl[] = { 0, 1 }; const char *lb[] = { "Select", "Back" };
        hint_bar(gl, lb, 2, p);
    }
    if (setT > 0.003f && nSets) draw_settings(smooth(setT));
    if (ctlT > 0.003f) draw_controllers(smooth(ctlT));
    acctT = approach(acctT, mode == 9 ? 1 : 0, 16, dt);
    if (acctT > 0.003f) draw_account(smooth(acctT));
    achT = approach(achT, mode == 8 ? 1 : 0, 16, dt);
    if (achT > 0.003f) draw_achievements(smooth(achT));
    sessT = approach(sessT, mode == 10 ? 1 : 0, 16, dt);
    if (sessT > 0.003f) draw_sessions(smooth(sessT));
    pickT = approach(pickT, mode == 6 ? 1 : 0, 16, dt);
    if (mode == 6) {   /* fetch new choices, queue their previews */
        nPick = plat_art_options(pick, MAX_PICK, &pickDone);
        for (int i = 0; i < nPick; i++)
            if (pick[i].path[0] && pick[i].path[0] != '-' && strcmp(pickLoaded[i], pick[i].path)) { SDL_strlcpy(pickLoaded[i], pick[i].path, 600); queue_pick(i, pick[i].path, pickKind); }
    }
    if (pickT > 0.003f) {
        float p = smooth(pickT);
        fill_rect(0, 0, (float)W, (float)H, hexa(0x050608, 0.70f * p));
        int cols = pickKind ? 3 : 5;
        float tw = pickKind ? 288 * S : 150 * S, th = pickKind ? 162 * S : 225 * S, gx = 22 * S, gy = 44 * S;
        float pw = cols * tw + (cols - 1) * gx + 80 * S, headH = 120 * S;
        int visRows = (int)((H - 280 * S - headH) / (th + gy)); if (visRows < 1) visRows = 1;
        int rows = nPick ? (nPick + cols - 1) / cols : 1; int shown = rows < visRows ? rows : visRows;
        float ph = headH + shown * (th + gy) + 20 * S;
        float px = W / 2.f - pw / 2, py = H / 2.f - ph / 2 - 20 * S;
        draw_shape(px, py + 14 * S, pw, ph, 28 * S, 40 * S, 0, 0, 0, 0.6f * p);
        draw_shape(px, py, pw, ph, 28 * S, 1, 0, 0x1F222B, 0x14161C, 0.98f * p);
        draw_shape(px, py, pw, ph, 28 * S, 1, 1.2f * S, 0xffffff, 0xffffff, 0.10f * p);
        text_draw(pickKind ? "Choose Background Art" : "Choose Cover Art", 34 * S, 2, px + 40 * S, py + 34 * S, 0, hexa(C_TEXT, p));
        {
            char sub[128];
            if (!nPick && !pickDone) SDL_snprintf(sub, sizeof sub, "Looking for art\xE2\x80\xA6");
            else if (!nPick) SDL_snprintf(sub, sizeof sub, "No other art found. Add a SteamGridDB key in Advanced Settings for lots more.");
            else SDL_snprintf(sub, sizeof sub, "%d choice%s%s", nPick, nPick == 1 ? "" : "s", pickDone ? "" : "  \xE2\x80\xA2  finding more\xE2\x80\xA6");
            text_draw(sub, 20 * S, 0, px + 40 * S, py + 80 * S, 0, hexa(C_SUB, p));
        }
        /* scroll target is a whole row: keep the selected row inside the visible rows */
        static int pickTop; int selRow = pickSel / cols;
        if (pickScroll == 0 && pickSel == 0) pickTop = 0;
        if (selRow < pickTop) pickTop = selRow;
        if (selRow > pickTop + visRows - 1) pickTop = selRow - visRows + 1;
        if (pickTop > rows - visRows) pickTop = rows - visRows; if (pickTop < 0) pickTop = 0;
        pickScroll = approach(pickScroll, (float)pickTop, 18, dt);
        float listY = py + headH;
        SDL_Rect clip = { (int)px, (int)(listY - 8 * S), (int)pw, (int)(shown * (th + gy) + 8 * S) };
        SDL_SetRenderClipRect(ren, &clip);
        for (int i = 0; i < nPick; i++) {
            int r = i / cols, c = i % cols;
            float x = px + 40 * S + c * (tw + gx), y = listY + (r - pickScroll) * (th + gy);
            pickRects[i].x = x; pickRects[i].y = y; pickRects[i].w = tw; pickRects[i].h = th;
            if (y + th < listY - 10 * S || y > listY + shown * (th + gy)) continue;
            bool on = i == pickSel;
            if (on) {
                draw_shape(x - 8 * S, y - 8 * S, tw + 16 * S, th + 16 * S, 16 * S, 16 * S, 0, C_ACC1, C_ACC2, 0.45f * p);
                draw_shape(x - 4 * S, y - 4 * S, tw + 8 * S, th + 8 * S, 13 * S, 1, 3 * S, C_ACC1, C_ACC2, p);
            }
            if (pickTex[i]) { SDL_SetTextureAlphaModFloat(pickTex[i], p); SDL_FRect d = { roundf(x), roundf(y), roundf(tw), roundf(th) }; SDL_RenderTexture(ren, pickTex[i], NULL, &d); }
            else draw_shape(x, y, tw, th, 10 * S, 1, 0, 0xffffff, 0xffffff, 0.06f * p);
            text_draw(pick[i].label, 15 * S, 1, x + 2 * S, y + th + 8 * S, 0, hexa(on ? C_TEXT : C_SUB, p));
        }
        SDL_SetRenderClipRect(ren, NULL);
        int gl[] = { 0, 1 }; const char *lb[] = { "Use This", "Back" };
        hint_bar(gl, lb, 2, p);
    }
    dlT = approach(dlT, mode == 4 ? 1 : 0, 16, dt);
    if (dlT > 0.003f) {
        float p = smooth(dlT);
        fill_rect(0, 0, (float)W, (float)H, hexa(0x050608, 0.62f * p));
        float pw = 980 * S, rowH = 100 * S, headH = 128 * S;
        int vis = (int)((H - 330 * S - headH) / rowH); if (vis < 3) vis = 3;
        int n = nDl ? (nDl < vis ? nDl : vis) : 1;
        float ph = headH + n * rowH + 24 * S;
        if (dlSel >= nDl) dlSel = nDl ? nDl - 1 : 0;
        {   /* keep the selection in view (one row of context at the edges) */
            float want = dlScroll;
            if (dlSel < want + 1) want = (float)(dlSel - 1);
            if (dlSel > want + vis - 2) want = (float)(dlSel - vis + 2);
            if (want > nDl - vis) want = (float)(nDl - vis); if (want < 0) want = 0;
            dlScroll = approach(dlScroll, want, 18, dt);
        }
        float sc = 0.94f + 0.06f * p, px = W / 2.f - pw * sc / 2, py = H / 2.f - ph * sc / 2 - 20 * S;
        dlPanel.x = px; dlPanel.y = py; dlPanel.w = pw * sc; dlPanel.h = ph * sc;
        draw_shape_scaled(px, py + 14 * S * sc, pw, ph, 28 * S, 40 * S, 0, 0, 0, 0.6f * p, sc);
        draw_shape_scaled(px, py, pw, ph, 28 * S, 1, 0, 0x1F222B, 0x14161C, 0.98f * p, sc);
        draw_shape_scaled(px, py, pw, ph, 28 * S, 1, 1.2f * S, 0xffffff, 0xffffff, 0.10f * p, sc);
        text_draw_scaled("Downloads", 34 * S, 2, px + 40 * S * sc, py + 34 * S * sc, sc, hexa(C_TEXT, p));
        {
            char sub[96]; int waiting = nDl - nDlActive;
            if (!nDl) SDL_snprintf(sub, sizeof sub, "Everything is up to date.");
            else if (nDlActive && waiting) SDL_snprintf(sub, sizeof sub, "%d downloading  \xE2\x80\xA2  %d waiting", nDlActive, waiting);
            else if (nDlActive) SDL_snprintf(sub, sizeof sub, "%d downloading", nDlActive);
            else SDL_snprintf(sub, sizeof sub, "Nothing downloading right now  \xE2\x80\xA2  %d waiting", waiting);
            const char *us = plat_update_status(); if (us && us[0]) SDL_strlcpy(sub, us, sizeof sub);
            text_draw_scaled(sub, 20 * S, 0, px + 40 * S * sc, py + 80 * S * sc, sc, hexa(C_SUB, p));
        }
        float listY = py + headH * sc, listH = n * rowH * sc;
        SDL_Rect clip = { (int)px, (int)listY, (int)(pw * sc), (int)ceilf(listH) };
        if (nDl) SDL_SetRenderClipRect(ren, &clip);
        for (int i = 0; i < nDl; i++) {
            float ry = listY + (i - dlScroll) * rowH * sc, rx = px + 22 * S * sc, rw = (pw - 44 * S) * sc;
            if (i < 64) { dlRows[i].x = rx; dlRows[i].y = fmaxf(ry, listY); dlRows[i].w = rw; dlRows[i].h = (rowH - 10 * S) * sc; if (ry < listY - 2 || ry + rowH * sc > listY + listH + 2) dlRows[i].h = 0; }
            if (ry + rowH * sc < listY - 2 || ry > listY + listH + 2) continue;
            bool on = i == dlSel;
            if (on) { draw_shape_scaled(rx, ry, pw - 44 * S, rowH - 10 * S, 16 * S, 1, 0, 0x2A2E39, 0x23262F, p, sc);
                      draw_shape_scaled(rx, ry, pw - 44 * S, rowH - 10 * S, 16 * S, 1, 2.5f * S, C_ACC1, C_ACC2, p, sc); }
            /* 16:9 thumbnail */
            float tx = rx + 14 * S * sc, tw = 128 * S * sc, th = 72 * S * sc, ty = ry + (rowH - 10 * S) * sc / 2 - th / 2;
            int gi = dls[i].idx;
            if (gi >= 0 && gi < nSlots) {
                if (!slots[gi].thumbState) { if (queue_job(JOB_THUMB, gi, 0)) slots[gi].thumbState = 3; }
                if (slots[gi].thumb) {
                    SDL_SetTextureAlphaModFloat(slots[gi].thumb, p * (dls[i].active || on ? 1 : 0.75f));
                    SDL_FRect d = { roundf(tx), roundf(ty), roundf(tw), roundf(th) }; SDL_RenderTexture(ren, slots[gi].thumb, NULL, &d);
                } else draw_shape(tx, ty, tw, th, 8 * S * sc, 1, 0, 0xffffff, 0xffffff, 0.06f * p);
            }
            float textX = tx + tw + 18 * S * sc;
            float bw = 200 * S * sc, bh = 6 * S * sc, bx = rx + rw - bw - 22 * S * sc, by = ry + 42 * S * sc;
            char nm[160]; text_fit(nm, sizeof nm, dls[i].name, 24 * S, 1, (bx - textX) / sc - 24 * S);
            text_draw_scaled(nm, 24 * S, 1, textX, ry + 18 * S * sc, sc, hexa(C_TEXT, p));
            text_draw_scaled(dls[i].status, 19 * S, 0, textX, ry + 52 * S * sc, sc, hexa(dls[i].active ? C_ACC1 : C_SUB, p));
            if (dls[i].progress >= 0) {
                draw_shape(bx, by, bw, bh, bh / 2, 1, 0, 0xffffff, 0xffffff, 0.14f * p);
                float fw = bw * clampf(dls[i].progress, 0, 1); if (fw < bh) fw = bh;
                if (dls[i].active) draw_shape(bx, by, fw, bh, bh / 2, 1, 0, C_ACC1, C_ACC2, p);
                else draw_shape(bx, by, fw, bh, bh / 2, 1, 0, 0x8A90A0, 0x8A90A0, p);
                char pc[16]; SDL_snprintf(pc, sizeof pc, "%d%%", (int)(dls[i].progress * 100));
                text_draw(pc, 19 * S * sc, 1, bx + bw, by - 30 * S * sc, 2, hexa(C_SUB, p));
            }
        }
        if (nDl) SDL_SetRenderClipRect(ren, NULL);
        if (nDl > vis) {   /* thin scroll indicator */
            float trackH = listH - 16 * S, thumbH = trackH * vis / nDl, tY = listY + 8 * S + (trackH - thumbH) * (dlScroll / (nDl - vis));
            draw_shape(px + pw * sc - 12 * S, tY, 4 * S, thumbH, 2 * S, 1, 0, 0xffffff, 0xffffff, 0.25f * p);
        }
        bool has = nDl && dlSel < nDl, canAll = nDl > nDlActive;
        int gl[4]; const char *lb[4]; int nh = 0;
        if (has) { gl[nh] = 0; lb[nh++] = dls[dlSel].active ? "Pause" : dls[dlSel].paused ? "Resume" : "Update Now"; }
        if (has && !dls[dlSel].active && dlSel > nDlActive) { gl[nh] = 9; lb[nh++] = "Move Up"; }
        if (canAll) { gl[nh] = 8; lb[nh++] = "Update All"; }
        gl[nh] = 1; lb[nh++] = "Back";
        hint_bar(gl, lb, nh, p);
    }

    /* starting a game: the game's art fills the screen, with its name, a status line and a slim progress bar */
    if (launchT > 0.003f) {
        float p = smooth(launchT), t = (float)(now_t - startAt);
        int gi = mode == 2 ? startIdx : startIdx;
        const LGame *g = plat_game(gi);
        /* gentle darkening from the bottom so the text reads on any art */
        if (texVGrad) { SDL_SetTextureAlphaModFloat(texVGrad, p); SDL_FRect d = { 0, 0, (float)W, (float)H }; SDL_RenderTexture(ren, texVGrad, NULL, &d);   /* full height: no hard top edge */ SDL_SetTextureAlphaModFloat(texVGrad, 1); }
        fill_rect(0, 0, (float)W, (float)H, hexa(0x05060A, 0.30f * p));
        char st[160] = "Starting"; float prog = -1;
        if (mode == 2 && launchCalled) plat_launch_status(gi, st, sizeof st, &prog);
        float x0 = 110 * S, ty = H * 0.60f, rise = (1 - p) * 30 * S;
        char title[300]; text_fit(title, sizeof title, g ? g->name : "", 72 * S, 2, W * 0.75f);
        text_draw(title, 72 * S, 2, x0, ty + rise, 0, hexa(0xffffff, p));
        text_draw(st, 26 * S, 0, x0 + 2 * S, ty + 104 * S + rise, 0, hexa(C_SUB, p));
        /* progress bar: real progress when we know it, otherwise a soft gliding segment */
        float bw = 560 * S, bh = 6 * S, by = ty + 160 * S + rise;
        draw_shape(x0, by, bw, bh, bh / 2, 1, 0, 0xffffff, 0xffffff, 0.14f * p);
        if (prog >= 0) {
            float fw = bw * clampf(prog, 0, 1); if (fw < bh) fw = bh;
            draw_shape(x0, by, fw, bh, bh / 2, 1, 0, C_ACC1, C_ACC2, p);
        } else {
            float seg = bw * 0.28f, ph2 = fmodf(t * 0.65f, 1.f), e = ph2 * ph2 * (3 - 2 * ph2);
            float sx = x0 - seg + (bw + seg) * e;
            float l = fmaxf(sx, x0), r = fminf(sx + seg, x0 + bw);
            if (r - l > 1) draw_shape(l, by, r - l, bh, bh / 2, 1, 0, C_ACC1, C_ACC2, p);
        }
        if (mode == 2) { int gl[] = { 9, 1 }; const char *lb[] = { "Show Launcher", "Cancel" }; hint_bar(gl, lb, 2, p); }
    }

    /* get the neighbours' titles ready ahead of time so changing selection never stalls a frame */
    if (nSlots && mode == 0) {
        static int warmStep; int k = warmStep++ & 3;
        if (tab == 0) {
            int cand[4] = { sel + 1, sel - 1, sel + 2, sel - 2 }; int i = cand[k];
            if (i >= 0 && i < nSlots) { char tl[300]; text_fit(tl, sizeof tl, plat_game(i)->name, 64 * S, 2, W * 0.62f); }
        } else if (order) {
            int cand[4] = { gridSel + 1, gridSel - 1, gridSel + gridCols, gridSel - gridCols }; int p = cand[k];
            if (p >= 0 && p < nSlots) { char tl[300]; text_fit(tl, sizeof tl, plat_game(order[p])->name, 42 * S, 2, W * 0.62f); }
        }
    }
    Uint64 pr0 = SDL_GetTicksNS();
    SDL_RenderPresent(ren);
    lfPresentMs = (SDL_GetTicksNS() - pr0) / 1e6f;
    if ((frameNo & 255) == 0) { text_gc(false); shapes_gc(false); }
    return action;
}
