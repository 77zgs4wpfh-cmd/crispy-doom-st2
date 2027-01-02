//
// Copyright(C) 1993-1996 Id Software, Inc.
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// DESCRIPTION: Doom's 3D view on the 3DS's GPU (see r_gpu.h).
//
// The game's thread walks the BSP (once per eye, what either eye sees is kept once), writes one list of
// triangles and hands it to the GPU for each eye. Light is Doom's own: a small texture holds the COLORMAP's
// darkness for each light level (across) and distance (down), read per pixel.
//
#ifdef __3DS__
#include <3ds.h>
#include <citro3d.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <malloc.h>
#include <arm_acle.h>

#include "crispy.h"
#include "doomstat.h"
#include "i_system.h"
#include "i_video.h"
#include "m_misc.h"
#include "p_local.h"
#include "r_local.h"
#include "r_gpu.h"
#include "v_trans.h"
#include "v_video.h"
#include "w_wad.h"
#include "z_zone.h"
#include "deh_main.h"
#include "i_swap.h"
#include "m_bbox.h"
#include "r_sky.h"
#include "../n3ds.h"
#include "../perf.h"
#include "r_gpu_shbin.h"

extern int *texturewidth; extern int numtextures;
#ifndef NO_INDEX
#define NO_INDEX ((unsigned short) -1)
#endif
#ifndef NF_SUBSECTOR
#define NF_SUBSECTOR 0x80000000
#endif
#define addrIsVRAM(p) ((u32) (p) >= OS_VRAM_VADDR && (u32) (p) < OS_VRAM_VADDR + OS_VRAM_SIZE)
extern int screenblocks; extern degenmobj_t *laserspot; extern byte *R_LaserspotColor(void);
extern void P_LineLaser(mobj_t *t1, angle_t angle, fixed_t distance, fixed_t slope);
extern void R_MaybeInterpolateSector(sector_t *sector); extern void R_SetupFrame(player_t *player);
extern int numrpsprites;

#define F(x) ((x) * (1.0f / 65536.0f))
#define NEARZ 4.0f              // the player is 16 wide: no wall in view is nearer
#define LIGHT_COLS 128          // 32 for floors, 32 for walls and things (from NEAR_COL), the last one is full light
#define NEAR_COL 40
#define NEAR_MAX 23.5f          // what is near gets brighter up to here (MAXLIGHTSCALE), but floors have no limit
#define LIGHT_ROWS 256
#define LIGHT_FAR 2048.0f       // the light table's last row
#define BRIGHT ((LIGHT_COLS - 0.5f) / LIGHT_COLS)
#define MAX_VERTS 30000
#define MAX_INDEX 60000
#define MAX_ITEMS 8192
#define SKY_TOP 4096.0f

typedef struct { float x, y, z, u, v, light; } vert_t;

// ---------------------------------------------------------------- textures

typedef struct gtex_s
{
    C3D_Tex tex[4];             // the same picture, clamped across (1) and down (2)
    int w, h, pw, ph;           // its size, and the size of the GPU's texture
    boolean cut, made, big, want; u32 used, counted;   // big: made at twice the size; want: it may be
    int first[4], last[4]; u32 stamp[4]; // this picture's polygons with it
} gtex_t;

static gtex_t **walls, **masks, **flats; static int num_walls, num_flats;
#define HASH 512
typedef struct entry_s { struct entry_s *next; u32 key; gtex_t g; int left, top; } entry_t;
static entry_t *patches[HASH];
static const byte *trans_seen[64]; static int num_trans;

static boolean ready, failed; static u32 frame_no = 1; static u32 base_colors[256]; static int base_gamma = -1;
static int base_key = -1;
int gr_16bit = 1, gr_bias = 0, gr_nearmip = 1;  // 16 bits a dot for the enlarged textures (2: for all), their LOD bias in quarters, no blending between sizes (that took the GPU twice as long: 12 ms instead of 6). (perf_bench.c tries them)
static int applied_look, less_detail;           // enlarged | 16 bits << 1; the enlarged ones are read at the original size
#define LOOK_NOW ((n3ds_sharper && n3ds_filter) | gr_16bit << 1)
static int pass; static s32 spare; static boolean applied_big;    // see GR_Precache
static size_t tex_bytes, tex_vram; static int tex_count, tex_lost; static u64 tex_ticks;

static inline u32 Morton(u32 x, u32 y)
{
    static const u8 s[8] = { 0, 1, 4, 5, 16, 17, 20, 21 }; return s[x] | (s[y] << 1);
}
// A picture with its first row at t = 0 (the GPU's first row in memory is t = 1).
static void Tile(u32 *out, const u32 *in, int w, int h)
{
    int x, y, i, j;
    for (y = 0; y < h; y += 8) for (x = 0; x < w; x += 8) for (j = 0; j < 8; ++j)
    {
        const u32 *row = in + (h - 1 - (y + j)) * w + x;
        for (i = 0; i < 8; ++i) out[Morton(i, j)] = row[i];
        if (j == 7) out += 64;
    }
}
static int Pow2(int n) { int p = 8; while (p < n) p <<= 1; return p; }

static void SetFilters(gtex_t *g)
{
    int k; const GPU_TEXTURE_FILTER_PARAM f = n3ds_filter ? GPU_LINEAR : GPU_NEAREST;
    for (k = 0; k < 4; ++k)
    {
        C3D_TexSetFilter(&g->tex[k], f, f);
        C3D_TexSetFilterMipmap(&g->tex[k], gr_nearmip ? GPU_NEAREST : GPU_LINEAR);
        // The original ones are sharper than the rule. For the enlarged ones that would mean reading three dots for each one shown.
        C3D_TexSetLodBias(&g->tex[k], g->big ? gr_bias * 0.25f : -0.75f);
        g->tex[k].minLevel = g->big && less_detail && g->tex[0].border > 0;
        g->tex[k].maxLevel = n3ds_filter ? g->tex[0].border : 0;   // (the border color, never shown, holds how many there are)
        C3D_TexSetWrap(&g->tex[k], k & 1 ? GPU_CLAMP_TO_EDGE : GPU_REPEAT, k & 2 ? GPU_CLAMP_TO_EDGE : GPU_REPEAT);
    }
}
static void FreeTexture(gtex_t *g)
{
    if (!g->made) return;
    { const size_t total = C3D_TexCalcTotalSize(g->tex[0].size, g->tex[0].border);
      if (addrIsVRAM(g->tex[0].data)) vramFree(g->tex[0].data), tex_vram -= total; else linearFree(g->tex[0].data); tex_bytes -= total; }
    g->made = g->big = false; tex_count--;
}
static size_t Bytes(const gtex_t *g, int scale)
{
    const int l = C3D_TexCalcMaxLevel(g->pw * scale, g->ph * scale); return C3D_TexCalcTotalSize(g->pw * g->ph * scale * scale * (gr_16bit > 1 || (gr_16bit && scale > 1) ? 2 : 4), l < 0 ? 0 : l);
}
// Is there nothing to make now? Before a level all it needs is counted (pass 1), then made (pass 2): at twice the size as long as there is memory.
static boolean Have(gtex_t *g)
{
    const s32 extra = Bytes(g, 2) - Bytes(g, 1);
    if (pass == 1)
    {
        if (g->counted != frame_no) { g->counted = frame_no; if (!g->made) spare -= Bytes(g, 1); }
        if (g->made) g->used = frame_no;
        return true;
    }
    if (pass == 2)
    {
        if (g->counted != frame_no) { g->counted = frame_no; g->want = applied_big && g->pw <= 512 && g->ph <= 512 && (g->big || spare >= extra); if (g->want && !g->big) { spare -= extra; if (g->made) FreeTexture(g); } }
    }
    else if (!g->made) g->want = applied_big && (s32) linearSpaceFree() > extra * 4 / 3 + (4 << 20);
    if (g->made) g->used = frame_no;
    return g->made;
}
// Frees what has not been drawn for a while (the GPU may still read the last two pictures' textures).
static boolean Evict(void)
{
    u32 oldest = frame_no - 3; gtex_t *victim = NULL; int i; entry_t *e;
#define LOOK(p) do { gtex_t *q = (p); if (q && q->made && (s32) (q->used - oldest) < 0 && !addrIsVRAM(q->tex[0].data)) oldest = q->used, victim = q; } while (0)
    for (i = 0; i < num_walls; ++i) { LOOK(walls[i]); LOOK(masks[i]); }
    for (i = 0; i < num_flats; ++i) LOOK(flats[i]);
    for (i = 0; i < HASH; ++i) for (e = patches[i]; e; e = e->next) LOOK(&e->g);
    if (!victim) return false;
    FreeTexture(victim); tex_lost++; return true;
}
// Twice the size, with the steps of slanted edges rounded (the xBR rule: where a corner's two neighbours are more alike than
// the pixel is to them, the corner takes their color).
#define D(a, b) __usad8(a, b)
#define SAME(a, b) (D(a, b) < 30)
static inline u32 Mix(u32 a, u32 b, int n)  // n / 4 of b
{
    const u32 hi = ((a >> 8) & 0xFF00FF) * (4 - n) + ((b >> 8) & 0xFF00FF) * n + 0x20002, lo = (a & 0xFF00FF) * (4 - n) + (b & 0xFF00FF) * n + 0x20002;
    return ((hi << 6) & 0xFF00FF00) | ((lo >> 2) & 0xFF00FF);
}
// e's corner towards i, between f and h; at, side, below: the new pixels there and next to it
static inline void Corner(u32 e, u32 i, u32 h, u32 f, u32 g, u32 c, u32 d, u32 b, u32 f4, u32 i4, u32 h5, u32 i5, u32 *at, u32 *up, u32 *left)
{
    u32 x, y, near_;
    if (e == h || e == f) return;
    x = D(e, c) + D(e, g) + D(i, h5) + D(i, f4) + 4 * D(h, f); y = D(h, d) + D(h, i5) + D(f, i4) + D(f, b) + 4 * D(e, i);
    if (x > y) return;
    near_ = D(e, f) <= D(e, h) ? f : h;
    if (x < y && ((!SAME(f, b) && !SAME(h, d)) || (SAME(e, i) && !SAME(f, i4) && !SAME(h, i5)) || SAME(e, g) || SAME(e, c)))
    {
        const u32 ke = D(f, g), ki = D(h, c); const boolean flat = 2 * ke <= ki && e != g && d != g, steep = ke >= 2 * ki && e != c && b != c;
        if (flat) *left = Mix(*left, near_, 1);
        if (steep) *up = Mix(*up, near_, 1);
        *at = Mix(*at, near_, flat || steep ? 3 : 2);
    }
    else *at = Mix(*at, near_, 1);
}
static u32 *Enlarge(const u32 *in, int w, int h, boolean cut)
{
    int x, y, k; u32 *out = malloc(w * h * 16);
    if (!out) return NULL;
    for (y = 0; y < h; ++y)
    {
        const u32 *r[5]; u32 *o = out + y * 4 * w;
        for (k = 0; k < 5; ++k) { int t = y + k - 2; t = cut ? t < 0 ? 0 : t >= h ? h - 1 : t : t & (h - 1); r[k] = in + t * w; }
        for (x = 0; x < w; ++x, o += 2)
        {
            const u32 e = r[2][x], b = r[1][x], hh = r[3][x]; u32 q0 = e, q1 = e, q2 = e, q3 = e; int l, m, n, p;
            if (cut) l = x > 0 ? x - 1 : 0, m = x < w - 1 ? x + 1 : x, n = x > 1 ? x - 2 : 0, p = x < w - 2 ? x + 2 : w - 1; else l = (x - 1) & (w - 1), m = (x + 1) & (w - 1), n = (x - 2) & (w - 1), p = (x + 2) & (w - 1);
            {
                const u32 d = r[2][l], f = r[2][m];
                if (!(e == b && e == hh) && !(e == d && e == f))
                {
                    const u32 a = r[1][l], c = r[1][m], g = r[3][l], i = r[3][m], a1 = r[0][l], b1 = r[0][x], c1 = r[0][m], g5 = r[4][l], h5 = r[4][x], i5 = r[4][m];
                    const u32 a0 = r[1][n], d0 = r[2][n], g0 = r[3][n], c4 = r[1][p], f4 = r[2][p], i4 = r[3][p];
                    Corner(e, i, hh, f, g, c, d, b, f4, i4, h5, i5, &q3, &q1, &q2);
                    Corner(e, c, f, b, i, a, hh, d, b1, c1, f4, c4, &q1, &q0, &q3);
                    Corner(e, a, b, d, c, g, f, hh, d0, a0, b1, a1, &q0, &q2, &q1);
                    Corner(e, g, d, hh, a, i, b, f, h5, g5, d0, g0, &q2, &q3, &q0);
                }
            }
            o[0] = q0; o[1] = q1; o[2 * w] = q2; o[2 * w + 1] = q3;
        }
    }
    return out;
}
// Half the size. Light is averaged, not the numbers for it (about their squares): small bright spots stay bright from afar.
static void Halve(u32 *p, int w, int h, boolean cut)
{
    static u8 root[4096 + 1]; const int w2 = w / 2, h2 = h / 2; int x, y, i, c;
    if (!root[4096]) for (i = 0; i <= 4096; ++i) root[i] = (u8) (sqrtf(i * (65025.0f / 4096)) + 0.5f);
    for (y = 0; y < h2; ++y) for (x = 0; x < w2; ++x)
    {
        const u32 *a = p + 2 * y * w + 2 * x, q[4] = { a[0], a[1], a[w], a[w + 1] }; u32 v; const u32 al = (q[0] & 255) + (q[1] & 255) + (q[2] & 255) + (q[3] & 255);
        v = (al + 2) >> 2;
        for (c = 8; c < 32; c += 8)
        {
            u32 sum = 0, n = 4;
            if (!cut || al == 0 || al == 1020) for (i = 0; i < 4; ++i) { const u32 t = (q[i] >> c) & 255; sum += t * t; }
            else for (n = al, i = 0; i < 4; ++i) { const u32 t = (q[i] >> c) & 255; sum += t * t * (q[i] & 255); }    // (what is not there has no say)
            sum /= n; v |= (u32) root[(sum * 4096 + 32512) / 65025] << c;
        }
        p[y * w2 + x] = v;
    }
}
// How much of a picture is there (as the GPU's alpha test sees it) stays the same in its smaller copies, or grates would fade away.
static int Covered(const u32 *p, int n) { int i, k = 0; for (i = 0; i < n; ++i) k += (p[i] & 255) >= 128; return k; }
static void Cover(u32 *tiles, int n, float part)
{
    int hist[256] = { 0 }, i, k = 0, t; const int want = (int) (part * n + 0.5f);
    for (i = 0; i < n; ++i) hist[tiles[i] & 255]++;
    for (t = 255; t > 0 && k + hist[t] <= want; --t) k += hist[t];
    if (t < 32) t = 32;     // (t: from this alpha on it should be there)
    if (t >= 128 || !want) return;
    for (i = 0; i < n; ++i) { const u32 a = (tiles[i] & 255) * 128 / t; tiles[i] = (tiles[i] & ~255u) | (a > 255 ? 255 : a); }
}
static void To16(u16 *out, const u32 *in, int n, boolean cut)
{
    int i;
#define C(shift, top) ((((c >> shift) & 255) * top + 127) / 255)
    if (cut) for (i = 0; i < n; ++i) { const u32 c = in[i]; out[i] = C(24, 31) << 11 | C(16, 31) << 6 | C(8, 31) << 1 | ((c & 255) >= 128); }
    else for (i = 0; i < n; ++i) { const u32 c = in[i], g = C(16, 31); out[i] = C(24, 31) << 11 | (g << 1 | g >> 4) << 5 | C(8, 31); }     // (green as coarse as the others, or grays turn green and pink)
#undef C
}
// picture: pw x ph colors (R in the high byte). It gets smaller copies for the distance.
static boolean Upload(gtex_t *g, u32 *picture, boolean cut, boolean grains)
{
    u32 *large = g->want && !grains && g->pw <= 512 && g->ph <= 512 ? Enlarge(picture, g->pw, g->ph, cut) : NULL, *data; boolean vram = false;
    for (;;)
    {
        const int scale = large ? 2 : 1, most = C3D_TexCalcMaxLevel(g->pw * scale, g->ph * scale), levels = most < 0 ? 0 : most; const boolean small = !grains && (gr_16bit > 1 || (gr_16bit && large)); const size_t size = g->pw * g->ph * scale * scale * (small ? 2 : 4), total = C3D_TexCalcTotalSize(size, levels);
        C3D_TexInitParams p = { (u16) (g->pw * scale), (u16) (g->ph * scale), (u8) levels, !small ? GPU_RGBA8 : cut ? GPU_RGBA5551 : GPU_RGB565, GPU_TEX_2D, false }; int k, w = g->pw * scale, h = g->ph * scale; u8 *at; u32 *from = large ? large : picture, *tiles = small ? malloc(w * h * 4) : NULL;
        if (small && !tiles) { free(large); return false; }
        if (!cut && vramSpaceFree() > total + 4096) { p.onVram = true; vram = C3D_TexInitWithParams(&g->tex[0], NULL, p); p.onVram = false; }
        if (vram) while (!(data = linearAlloc(total))) if (!Evict()) { vramFree(g->tex[0].data); free(large); free(tiles); return false; }
        if (!vram)
        {
            boolean ok;
            while (!(ok = C3D_TexInitWithParams(&g->tex[0], NULL, p))) if ((large && !pass) || !Evict()) break;
            if (!ok) free(tiles);
            if (!ok && large) { free(large); large = NULL; continue; }     // (the small one, then)
            if (!ok) return false;
            data = g->tex[0].data;
        }
        {
            const float part = cut && !grains ? (float) Covered(from, w * h) / (w * h) : 0;
            for (at = (u8 *) data, k = 0; k <= levels; ++k)
            {
                u32 *const t = small ? tiles : (u32 *) at;
                Tile(t, from, w, h); if (k && part > 0) Cover(t, w * h, part);
                if (small) To16((u16 *) at, t, w * h, cut);
                at += w * h * (small ? 2 : 4); if (k < levels) Halve(from, w, h, cut); w /= 2; h /= 2;
            }
        }
        free(tiles); GSPGPU_FlushDataCache(data, total);
        if (vram) { C3D_SyncTextureCopy(data, 0, g->tex[0].data, 0, total, 8); linearFree(data); tex_vram += total; }
        g->tex[0].border = levels; g->big = large != NULL; free(large); tex_bytes += total; break;
    }
    { int k; for (k = 1; k < 4; ++k) g->tex[k] = g->tex[0]; }
    SetFilters(g);
    g->cut = cut; g->made = true; tex_count++;
    return true;
}
// The color of what is not there comes from its neighbours, or edges turn dark when smoothed.
static void Spread(u32 *p, int w, int h)
{
    int pass, x, y; byte *solid = malloc(w * h), *next = malloc(w * h);
    if (!solid || !next) { free(solid); free(next); return; }
    for (x = 0; x < w * h; ++x) solid[x] = (p[x] & 0xFF) != 0;
    for (pass = 0; pass < 2; ++pass)
    {
        memcpy(next, solid, w * h);
        for (y = 0; y < h; ++y) for (x = 0; x < w; ++x) if (!solid[y * w + x])
        {
            int r = 0, g = 0, b = 0, n = 0, i, j;
            for (j = -1; j <= 1; ++j) for (i = -1; i <= 1; ++i)
            {
                const int xx = x + i, yy = y + j;
                if (xx >= 0 && yy >= 0 && xx < w && yy < h && solid[yy * w + xx]) { const u32 c = p[yy * w + xx]; r += c >> 24; g += (c >> 16) & 255; b += (c >> 8) & 255; n++; }
            }
            if (n) { p[y * w + x] = ((u32) (r / n) << 24) | ((u32) (g / n) << 16) | ((u32) (b / n) << 8); next[y * w + x] = 1; }
        }
        memcpy(solid, next, w * h);
    }
    free(solid); free(next);
}
static void DrawPosts(u32 *out, int pitch, int height, const column_t *col, const byte *map, int fuzz)
{
    int top = -1;
    while (col->topdelta != 0xff)
    {
        const byte *src = (const byte *) col + 3; int i, y;
        top = col->topdelta <= top ? top + col->topdelta : col->topdelta;  // (tall patches)
        for (i = 0, y = top; i < col->length; ++i, ++y) if (y >= 0 && y < height)
        {
            // The shadow of an invisible one: black, in grains.
            static u32 seed = 1;
            if (fuzz) { seed = seed * 1103515245 + 12345; out[y * pitch] = 0x40 + ((seed >> 16) & 0x7F); }
            else out[y * pitch] = base_colors[map ? map[src[i]] : src[i]];
        }
        col = (const column_t *) ((const byte *) col + col->length + 4);
    }
}
static void Pad(u32 *p, int w, int h, int pw, int ph)   // what is past the picture repeats it, so that its edges join
{
    int x, y;
    for (y = 0; y < h; ++y) for (x = w; x < pw; ++x) p[y * pw + x] = p[y * pw + (x == pw - 1 ? w - 1 : x % w)];
    for (y = h; y < ph; ++y) memcpy(p + y * pw, p + (y == ph - 1 ? h - 1 : y % h) * pw, pw * 4);
}
static gtex_t *NewTexture(gtex_t *g, int w, int h)
{
    if (!g) g = calloc(1, sizeof *g);
    if (g) { g->w = w; g->h = h; g->pw = Pow2(w); g->ph = Pow2(h); if (g->pw > 1024) g->pw = 1024; if (g->ph > 1024) g->ph = 1024; if (g->w > 1024) g->w = 1024; if (g->h > 1024) g->h = 1024; }
    return g;
}
static gtex_t *Wall(int num, boolean cut)
{
    gtex_t **slot = cut ? &masks[num] : &walls[num], *g = *slot; u32 *p; int x, y; u64 t;
    if (!g && !(g = *slot = NewTexture(g, texturewidth[num], textureheight[num] >> FRACBITS))) return NULL;
    if (Have(g)) return g;
    t = svcGetSystemTick(); Perf_Begin(P_TEXMAKE);
    p = calloc(g->pw * g->ph, 4);
    if (p)
    {
        for (x = 0; x < g->w; ++x)
        {
            if (cut) DrawPosts(p + x, g->pw, g->h, (const column_t *) (R_GetColumnMasked(num, x) - 3), NULL, 0);
            else { const byte *c = R_GetColumn(num, x); for (y = 0; y < g->h; ++y) p[y * g->pw + x] = base_colors[c[y]]; }
        }
        if (cut) Spread(p, g->pw, g->ph); else Pad(p, g->w, g->h, g->pw, g->ph);
        g->used = frame_no; if (!Upload(g, p, cut, false)) g = NULL; free(p);
    }
    else g = NULL;
    Perf_End(); tex_ticks += svcGetSystemTick() - t; return g;
}
static gtex_t *Flat(int num)
{
    gtex_t *g = flats[num]; u32 *p; int i; u64 t;
    if (!g && !(g = flats[num] = NewTexture(g, 64, 64))) return NULL;
    if (Have(g)) return g;
    t = svcGetSystemTick(); Perf_Begin(P_TEXMAKE);
    p = calloc(64 * 64, 4);
    if (p)
    {
        const int lump = firstflat + num, size = W_LumpLength(lump);
        if (size >= 4096) { const byte *src = W_CacheLumpNum(lump, PU_STATIC); for (i = 0; i < 4096; ++i) p[i] = base_colors[src[i]]; W_ReleaseLumpNum(lump); }
        g->used = frame_no; if (!Upload(g, p, false, false)) g = NULL; free(p);
    }
    else g = NULL;
    Perf_End(); tex_ticks += svcGetSystemTick() - t; return g;
}
static entry_t *Patch(int lump, const byte *map, int fuzz)
{
    int variant = 0, x; u32 key; entry_t *e; u32 *p; u64 t;
    if (fuzz) variant = fuzz;
    else if (map)
    {
        for (x = 0; x < num_trans && trans_seen[x] != map; ++x) ;
        if (x == num_trans && num_trans < arrlen(trans_seen)) trans_seen[num_trans++] = map;
        variant = 4 + x;
    }
    key = lump | (variant << 24);
    for (e = patches[(lump ^ (variant * 37)) % HASH]; e && e->key != key; e = e->next) ;
    if (e && e->g.pw && Have(&e->g)) return e;
    t = svcGetSystemTick(); Perf_Begin(P_TEXMAKE);
    if (!e && (e = calloc(1, sizeof *e))) { e->key = key; e->next = patches[(lump ^ (variant * 37)) % HASH]; patches[(lump ^ (variant * 37)) % HASH] = e; }
    if (e)
    {
        const patch_t *patch = W_CacheLumpNum(lump, PU_STATIC);
        NewTexture(&e->g, SHORT(patch->width), SHORT(patch->height)); e->left = SHORT(patch->leftoffset); e->top = SHORT(patch->topoffset);
        if (pass == 1 || (pass == 2 && e->g.counted != frame_no) || !e->g.want) Have(&e->g);
        if (pass == 1) ;
        else if ((p = calloc(e->g.pw * e->g.ph, 4)))
        {
            for (x = 0; x < e->g.w; ++x) DrawPosts(p + x, e->g.pw, e->g.h, (const column_t *) ((const byte *) patch + LONG(patch->columnofs[x])), map, fuzz);
            if (!fuzz) Spread(p, e->g.pw, e->g.ph);
            e->g.used = frame_no; if (!Upload(&e->g, p, true, fuzz != 0)) e = NULL; free(p);
        }
        else e = NULL;
        W_ReleaseLumpNum(lump);
    }
    Perf_End(); tex_ticks += svcGetSystemTick() - t; return e;
}
static void ForAll(void (*f)(gtex_t *))
{
    int i; entry_t *e;
    for (i = 0; i < num_walls; ++i) { if (walls[i]) f(walls[i]); if (masks[i]) f(masks[i]); }
    for (i = 0; i < num_flats; ++i) if (flats[i]) f(flats[i]);
    for (i = 0; i < HASH; ++i) for (e = patches[i]; e; e = e->next) f(&e->g);
}

// ---------------------------------------------------------------- the GPU

static DVLB_s *dvlb; static shaderProgram_s program; static int u_mtx, u_light;
static C3D_FrameBuf target[2]; static u32 *color_mem, *depth_mem; static C3D_Tex light_tex, layer_tex, wipe_tex;
static vert_t *verts[2], *vb; static u16 *indices[2], *ib; static int buf, nv, ni;
static vert_t *verts2d; static int nv2; // rebuilt for each presented picture
#define MAX_2D 4096
typedef struct { int first, count, next; } item_t;
static item_t items[MAX_ITEMS]; static int num_items;
typedef struct { gtex_t *g; int mode, first, count; } batch_t;
static batch_t batches[1024]; static int num_batches;
typedef struct { gtex_t *g; int first, count; float z, alpha; } blend_t;
static blend_t blends[512]; static int num_blends;
typedef struct { gtex_t *g; int first; float alpha; } gun_t;
static gun_t guns[NUMPSPRITES + 1]; static int num_guns;
static int skywall_first = -1, skywall_last;
static struct { boolean valid, inverse; int vx, vy, vw, vh; float stereo; float cs, sn, shear, proj; gtex_t *sky; int sky_first, sky_count; } scene;

static pixel_t *shadow; static boolean layer_dirty = true; static int layer_min, layer_max, layer_tiles; static boolean layer_keyed;
static u32 layer_colors[256]; static float tint[4];
static const int *wipe_y; static int wipe_columns; static boolean wipe_picture, wiping, presented;
static int shown_x = 1, shown_y = 1, wipe_sx = 1, wipe_sy = 1;    // the last picture is drawn this many times larger (anti-aliasing)
static boolean in_flight, flight_stereo; static u32 swap_vblank; static boolean stereo_on;
static float gpu_ms, gpu_sum, gpu_worst; static int gpu_n; static u32 sum_verts, sum_batches, sum_items; static float cpu_ms; static u64 waited; static int sum_overlap, sum_less, sum_detail;

// How memory is shared out: the GPU's textures live in the linear part, the WAD and the game in the rest.
extern u32 __ctru_linear_heap_size; void __real___system_allocateHeaps(void); void __wrap___system_allocateHeaps(void);
void __wrap___system_allocateHeaps(void)
{
    const s64 all = osGetMemRegionFree(MEMREGION_APPLICATION); s64 linear = all - (58 << 20);
    if (linear < all / 3) linear = all / 3;
    if (linear > 62 << 20) linear = 62 << 20;
    __ctru_linear_heap_size = (u32) linear & ~0xFFFFF; __real___system_allocateHeaps();
}

static boolean Init(void)
{
    int i;
    if (ready || failed) return ready;
    failed = true;
    if (!C3D_Init(0x80000)) { printf("GPU: C3D_Init failed\n"); return false; }
    dvlb = DVLB_ParseFile((u32 *) r_gpu_shbin, r_gpu_shbin_size); shaderProgramInit(&program); shaderProgramSetVsh(&program, &dvlb->DVLE[0]);
    u_mtx = shaderInstanceGetUniformLocation(program.vertexShader, "mtx"); u_light = shaderInstanceGetUniformLocation(program.vertexShader, "depthlight");
    for (i = 0; i < 2; ++i)
    {
        verts[i] = linearAlloc(MAX_VERTS * sizeof(vert_t)); indices[i] = linearAlloc(MAX_INDEX * sizeof(u16));
    }
    // One place for the colors and one for the depth, in the two halves of the video memory: room for one picture of 480 x 800,
    // or for two eyes of 480 x 400 that use the same depth, one after the other.
    color_mem = vramAllocAt(480 * 800 * 4, VRAM_ALLOC_A); depth_mem = vramAllocAt(480 * 800 * 4, VRAM_ALLOC_B);
    verts2d = linearAlloc(MAX_2D * sizeof(vert_t)); shadow = calloc(400 * 200, 1);
    if (!color_mem || !depth_mem || !verts[0] || !verts[1] || !indices[0] || !indices[1] || !verts2d || !shadow
     || !C3D_TexInit(&light_tex, LIGHT_COLS, LIGHT_ROWS, GPU_RGBA8) || !C3D_TexInit(&layer_tex, 512, 256, GPU_RGBA8) || !C3D_TexInit(&wipe_tex, 512, 1024, GPU_RGBA8))
    {
        printf("GPU: not enough memory\n"); C3D_Fini(); return false;
    }
    memset(layer_tex.data, 0, layer_tex.size); GSPGPU_FlushDataCache(layer_tex.data, layer_tex.size);
    C3D_TexSetFilter(&light_tex, GPU_LINEAR, GPU_LINEAR); C3D_TexSetWrap(&light_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexSetWrap(&layer_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE); C3D_TexSetWrap(&wipe_tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    C3D_TexSetFilter(&wipe_tex, GPU_NEAREST, GPU_NEAREST);
    num_walls = numtextures; num_flats = numflats;
    walls = calloc(num_walls, sizeof *walls); masks = calloc(num_walls, sizeof *masks); flats = calloc(num_flats, sizeof *flats);
    ready = true; failed = false;
    printf("GPU: ready, %lu K linear and %lu K video memory left\n", (unsigned long) linearSpaceFree() >> 10, (unsigned long) vramSpaceFree() >> 10);
    Perf_Log("GPU ready: %lu K linear, %lu K video memory left\n", (unsigned long) linearSpaceFree() >> 10, (unsigned long) vramSpaceFree() >> 10);
    return true;
}
// (Not on the Old 3DS: never tried there, see D_DoomMain.)
boolean GR_On(void) { return n3ds_renderer != 0 && !crispy->hires && !failed; }

static u32 Shrink(void) { return GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGBA8) | GX_TRANSFER_SCALING(shown_y == 2 ? GX_TRANSFER_SCALE_XY : shown_x == 2 ? GX_TRANSFER_SCALE_X : GX_TRANSFER_SCALE_NO); }
// Waits for the GPU to finish the picture sent, copies it to the screen's back buffer and swaps. (Left to citro3d,
// the copy could start before the last things drawn were finished: they flickered, in an earlier port.)
static void Finish(void)
{
    const u32 dim = GX_BUFFER_DIM(240 * shown_x, 400 * shown_y), flags = Shrink();
    if (!in_flight) return;
    in_flight = false;
    if (N3DS_IsClosing()) return;
    if (flight_stereo != stereo_on) { stereo_on = flight_stereo; gfxSet3D(stereo_on); }
    { const u64 t = svcGetSystemTick();
    Perf_Begin(P_VBLANK);
    while (C3D_FrameCounter(0) == swap_vblank && !N3DS_IsClosing()) gspWaitForVBlank();   // the last swap has not happened yet
    Perf_End();
    Perf_Begin(P_GPUWAIT);
    C3D_SyncDisplayTransfer((u32 *) target[0].colorBuf, dim, (u32 *) gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL), dim, flags);
    if (stereo_on) C3D_SyncDisplayTransfer((u32 *) target[1].colorBuf, dim, (u32 *) gfxGetFramebuffer(GFX_TOP, GFX_RIGHT, NULL, NULL), dim, flags);
    Perf_End(); waited += svcGetSystemTick() - t; }
    gfxScreenSwapBuffers(GFX_TOP, stereo_on); swap_vblank = C3D_FrameCounter(0);
    gpu_ms = C3D_GetDrawingTime(); gpu_sum += gpu_ms; gpu_n++; if (gpu_ms > gpu_worst) gpu_worst = gpu_ms;
}

static void MakeBaseColors(void)
{
    const byte *pal; int i;
    const int key = crispy->gamma + 100 * n3ds_brightness + 10000 * n3ds_contrast;
    if (base_key == key) return;
    if (base_key >= 0) { Finish(); C3D_FrameSync(); ForAll(FreeTexture); }
    base_key = key; base_gamma = crispy->gamma; pal = W_CacheLumpName(DEH_String("PLAYPAL"), PU_STATIC);
    for (i = 0; i < 256; ++i)
        base_colors[i] = ((u32) N3DS_AdjustColor(gamma2table[base_gamma][pal[i * 3]] & ~3) << 24) | ((u32) N3DS_AdjustColor(gamma2table[base_gamma][pal[i * 3 + 1]] & ~3) << 16)
                       | ((u32) N3DS_AdjustColor(gamma2table[base_gamma][pal[i * 3 + 2]] & ~3) << 8) | 0xFF;
    W_ReleaseLumpName(DEH_String("PLAYPAL"));
}
// Across: the light levels, the last column always full. Down: the distance. How dark each COLORMAP row is, is
// measured from the COLORMAP itself, for each of the three colors.
static void MakeLights(void)
{
    static int levels; static const lighttable_t *maps; static int gamma = -1; float row[33][3]; u32 *p; int x, y, c, i;
    if (levels == LIGHTLEVELS && maps == colormaps && gamma == base_key) return;
    if (levels) { Finish(); }
    levels = LIGHTLEVELS; maps = colormaps; gamma = base_key;
    for (y = 0; y < 32; ++y) for (c = 0; c < 3; ++c)
    {
        double a = 0, b = 0; const int s = 24 - 8 * c;
        for (i = 0; i < 256; ++i) a += (base_colors[colormaps[y * 256 + i]] >> s) & 255, b += (base_colors[i] >> s) & 255;
        row[y][c] = b > 0 ? a / b : 1.0f; if (row[y][c] > 1.0f) row[y][c] = 1.0f;
    }
    memcpy(row[32], row[31], sizeof row[31]);
    p = malloc(LIGHT_COLS * LIGHT_ROWS * 4);
    if (!p) return;
    for (x = 0; x < LIGHT_COLS; ++x) for (y = 0; y < LIGHT_ROWS; ++y)
    {
        const boolean wall = x >= NEAR_COL; const int lx = wall ? x - NEAR_COL : x, l = lx < LIGHTLEVELS ? lx : LIGHTLEVELS - 1; const float start = (LIGHTLEVELS - LIGHTBRIGHT - l) * 2.0f * 32.0f / LIGHTLEVELS;
        const float z = (y + 0.5f) * LIGHT_FAR / LIGHT_ROWS; const float near_ = 1280.0f / z; float level = start - (wall && near_ > NEAR_MAX ? NEAR_MAX : near_) + 0.5f; u32 v = 0xFF; int k;
        if (level > 31.0f) level = 31.0f;
        if (level < 0.0f || x == LIGHT_COLS - 1) level = 0.0f;
        k = (int) level;
        for (c = 0; c < 3; ++c) v |= (u32) ((row[k][c] + (row[k + 1][c] - row[k][c]) * (level - k)) * 255.0f + 0.5f) << (24 - 8 * c);
        p[y * LIGHT_COLS + x] = v;
    }
    Tile(light_tex.data, p, LIGHT_COLS, LIGHT_ROWS); GSPGPU_FlushDataCache(light_tex.data, light_tex.size); free(p);
}
#define FLOOR (-1000)   // for a contrast: the light of a floor or ceiling
static inline float LightColumn(int level, int contrast)
{
    const boolean wall = contrast != FLOOR; int l = (level >> LIGHTSEGSHIFT) + extralight * LIGHTBRIGHT + (wall ? contrast : 0);
    if (fixedcolormap) return BRIGHT;
    l = l < 0 ? 0 : l >= LIGHTLEVELS ? LIGHTLEVELS - 1 : l;
    return (l + (wall ? NEAR_COL : 0) + 0.5f) / LIGHT_COLS;
}

// ---------------------------------------------------------------- the level's floors: each BSP leaf as a polygon

static int level_no, polys_level; static int *poly_first, *poly_count, polys_size; static float *poly_xy; static float (*boxes)[2][4]; static int boxes_size; static int poly_n, poly_max;
void GR_NewLevel(void) { level_no++; }
typedef struct { double x, y; } point_t;
#define MAX_POLY 96
#define GROW 0.25   // floors overlap this much: no cracks between them
// Keeps what is on the right side of the line (x, y) + (dx, dy).
static int Clip(const point_t *in, int n, point_t *out, double x, double y, double dx, double dy)
{
    int i, m = 0; const double limit = -GROW * sqrt(dx * dx + dy * dy);
    for (i = 0; i < n; ++i)
    {
        const point_t *a = &in[i], *b = &in[(i + 1) % n];
        const double da = (a->x - x) * dy - (a->y - y) * dx - limit, db = (b->x - x) * dy - (b->y - y) * dx - limit;
        if (da >= 0 && m < MAX_POLY) out[m++] = *a;
        if (((da > 0 && db < 0) || (da < 0 && db > 0)) && m < MAX_POLY) { const double t = da / (da - db); out[m].x = a->x + (b->x - a->x) * t; out[m++].y = a->y + (b->y - a->y) * t; }
    }
    return m;
}
static void Leaf(int num, const point_t *in, int n, float *box)
{
    point_t a[MAX_POLY], b[MAX_POLY]; const subsector_t *s = &subsectors[num]; int i;
    memcpy(a, in, n * sizeof *a);
    for (i = 0; i < s->numlines && n >= 3; ++i)
    {
        const seg_t *g = &segs[s->firstline + i]; const double x = F(g->v1->r_x), y = F(g->v1->r_y), dx = F(g->v2->r_x) - x, dy = F(g->v2->r_y) - y;
        if (dx == 0 && dy == 0) continue;
        n = Clip(a, n, b, x, y, dx, dy); memcpy(a, b, n * sizeof *a);
    }
    if (n < 3) n = 0;
    if (poly_n + n > poly_max) { poly_max = (poly_n + n) * 2 + 1024; poly_xy = I_Realloc(poly_xy, poly_max * 2 * sizeof(float)); }
    poly_first[num] = poly_n; poly_count[num] = n;
    for (i = 0; i < n; ++i, ++poly_n) poly_xy[poly_n * 2] = a[i].x, poly_xy[poly_n * 2 + 1] = a[i].y;
    box[0] = box[1] = 1e9f; box[2] = box[3] = -1e9f;
    for (i = 0; i < n; ++i) { box[0] = fminf(box[0], a[i].x); box[1] = fminf(box[1], a[i].y); box[2] = fmaxf(box[2], a[i].x); box[3] = fmaxf(box[3], a[i].y); }
    for (i = 0; i < 2 * s->numlines; ++i)
    {
        const seg_t *g = &segs[s->firstline + i / 2]; const vertex_t *v = i & 1 ? g->v2 : g->v1;
        box[0] = fminf(box[0], F(v->r_x)); box[1] = fminf(box[1], F(v->r_y)); box[2] = fmaxf(box[2], F(v->r_x)); box[3] = fmaxf(box[3], F(v->r_y));
    }
}
// box: left, bottom, right, top of all floor in there. (The level's own boxes only hold the walls.)
static void Carve(int num, const point_t *in, int n, float *box)
{
    point_t part[MAX_POLY]; const node_t *node; int m; double x, y, dx, dy;
    if (num & NF_SUBSECTOR) { Leaf(num == -1 ? 0 : num & ~NF_SUBSECTOR, in, n, box); return; }
    node = &nodes[num]; x = F(node->x); y = F(node->y); dx = F(node->dx); dy = F(node->dy);
    m = Clip(in, n, part, x, y, dx, dy); Carve(node->children[0], part, m, boxes[num][0]);
    m = Clip(in, n, part, x, y, -dx, -dy); Carve(node->children[1], part, m, boxes[num][1]);
    for (m = 0; m < 4; ++m) box[m] = m < 2 ? fminf(boxes[num][0][m], boxes[num][1][m]) : fmaxf(boxes[num][0][m], boxes[num][1][m]);
}
typedef struct { float dx, dy, p; u32 stamp, turn; } seen_t;
static seen_t *seen; static int seen_size; static u32 *line_done, *leaf_done; static int lines_size;
static void BuildPolygons(void)
{
    int i; double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9; const u64 t = svcGetSystemTick();
    if (polys_level == level_no) return;
    polys_level = level_no;
    if (polys_size < numsubsectors) { polys_size = numsubsectors; poly_first = I_Realloc(poly_first, polys_size * sizeof(int)); poly_count = I_Realloc(poly_count, polys_size * sizeof(int)); leaf_done = I_Realloc(leaf_done, polys_size * sizeof(u32)); }
    if (seen_size < numvertexes) { seen_size = numvertexes; seen = I_Realloc(seen, seen_size * sizeof *seen); }
    if (lines_size < numsegs) { lines_size = numsegs; line_done = I_Realloc(line_done, lines_size * sizeof(u32)); }
    memset(poly_count, 0, polys_size * sizeof(int)); memset(leaf_done, 0, polys_size * sizeof(u32)); memset(seen, 0, seen_size * sizeof *seen); memset(line_done, 0, lines_size * sizeof(u32));
    for (i = 0; i < numsegs; ++i)
    {
        const double x = F(segs[i].v1->r_x), y = F(segs[i].v1->r_y);
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
    }
    {
        const point_t all[4] = { { x0 - 64, y0 - 64 }, { x0 - 64, y1 + 64 }, { x1 + 64, y1 + 64 }, { x1 + 64, y0 - 64 } };
        float box[4]; if (boxes_size < numnodes) { boxes_size = numnodes; boxes = I_Realloc(boxes, boxes_size * sizeof *boxes); }
        poly_n = 0; Carve(numnodes ? numnodes - 1 : -1, all, 4, box);
    }
    Perf_Log("level: %d leaves, %d corners in %.0f ms\n", numsubsectors, poly_n, (svcGetSystemTick() - t) / (SYSCLOCK_ARM11 / 1000.0));
}

// ---------------------------------------------------------------- polygons

static float cam_x, cam_y, cam_z;   // the camera between both eyes
static inline vert_t *Add(int n) { vert_t *v = vb + nv; if (nv + n > MAX_VERTS) return NULL; nv += n; return v; }
static void Keep(gtex_t *g, int mode, int first, int count)
{
    item_t *it;
    if (num_items >= MAX_ITEMS) return;
    it = &items[num_items]; it->first = first; it->count = count; it->next = -1;
    if (g->stamp[mode] != frame_no)
    {
        if (num_batches >= arrlen(batches)) return;
        g->stamp[mode] = frame_no; g->first[mode] = num_items; batches[num_batches].g = g; batches[num_batches++].mode = mode;
    }
    else items[g->last[mode]].next = num_items;
    g->last[mode] = num_items++;
}
// A piece of a wall from a to b, bottom to top; u and v (at the top) in texels.
static void WallQuad(gtex_t *g, float ax, float ay, float bx, float by, float zb, float zt, float u0, float u1, float v0, float light, float alpha)
{
    int mode = 0, first; vert_t *v; float v1 = v0 + (zt - zb);
    // Pictures that are not a power of two across or down cannot repeat by themselves.
    if (g->ph != g->h && v1 > g->h + 0.01f)
    {
        const float cut = zt - (g->h - v0);
        WallQuad(g, ax, ay, bx, by, cut, zt, u0, u1, v0, light, alpha);
        for (zt = cut; zt - zb > 0.01f; zt -= g->h) WallQuad(g, ax, ay, bx, by, zt - zb > g->h ? zt - g->h : zb, zt, u0, u1, 0, light, alpha);
        return;
    }
    if (g->pw != g->w && u1 > g->w + 0.01f)
    {
        const float t = (g->w - u0) / (u1 - u0), mx = ax + (bx - ax) * t, my = ay + (by - ay) * t;
        WallQuad(g, ax, ay, mx, my, zb, zt, u0, g->w, v0, light, alpha); WallQuad(g, mx, my, bx, by, zb, zt, 0, u1 - g->w, v0, light, alpha);
        return;
    }
    if (u1 <= g->w + 0.01f) mode |= 1;
    if (v1 <= g->h + 0.01f) mode |= 2;
    first = nv; if (!(v = Add(4))) return;
    u0 /= g->pw; u1 /= g->pw; v0 /= g->ph; v1 /= g->ph;
    v[0] = (vert_t) { ax, ay, zt, u0, v0, light }; v[1] = (vert_t) { ax, ay, zb, u0, v1, light };
    v[2] = (vert_t) { bx, by, zb, u1, v1, light }; v[3] = (vert_t) { bx, by, zt, u1, v0, light };
    if (alpha < 1.0f)
    {
        if (num_blends < arrlen(blends)) blends[num_blends++] = (blend_t) { g, first, 4, ((ax + bx) * scene.cs + (ay + by) * scene.sn) / 2, alpha };
    }
    else Keep(g, mode, first, 4);
}
static void WallPart(int tex, boolean cut, const seen_t *a, const seen_t *b, float zb, float zt, float row0, float u0, float len, float light, float alpha)
{
    gtex_t *g; float v0;
    if (zt - zb < 0.01f || !(g = Wall(tex, cut))) return;
    v0 = row0 - zt; if (!cut) v0 -= floorf(v0 / g->h) * g->h;
    u0 -= floorf(u0 / g->w) * g->w;
    WallQuad(g, a->dx, a->dy, b->dx, b->dy, zb, zt, u0, u0 + len, v0, light, alpha);
}
static int skywall_items;
static void SkyWall(const seen_t *a, const seen_t *b, float zb, float zt)
{
    int first = nv; vert_t *v;
    if (zt <= zb || num_items >= MAX_ITEMS || !(v = Add(4))) return;
    v[0] = (vert_t) { a->dx, a->dy, zt, 0, 0, BRIGHT }; v[1] = (vert_t) { a->dx, a->dy, zb, 0, 0, BRIGHT };
    v[2] = (vert_t) { b->dx, b->dy, zb, 0, 0, BRIGHT }; v[3] = (vert_t) { b->dx, b->dy, zt, 0, 0, BRIGHT };
    items[num_items] = (item_t) { first, 4, -1 };
    if (skywall_first < 0) skywall_first = num_items; else items[skywall_last].next = num_items;
    skywall_last = num_items++; skywall_items++;
}
static gtex_t *FlatFor(int pic) { const int f = flattranslation[pic]; return Flat(f < 0 ? pic : f); }
// Where a texture is missing, the software renderer shows the floor (or ceiling) beyond, down to the wall's foot.
static void Flood(const seen_t *a, const seen_t *b, float zb, float zt, float plane, int pic, int light)
{
    gtex_t *g; vert_t *v; int first = nv, i; const float ox = floorf(cam_x / 64) * 64, oy = floorf(cam_y / 64) * 64;
    if (zb * plane <= 0 || zt * plane <= 0 || !(g = FlatFor(pic)) || !(v = Add(4))) return;
    for (i = 0; i < 4; ++i)
    {
        const seen_t *s = i < 2 ? a : b; const float z = i == 0 || i == 3 ? zt : zb, t = plane / z;
        v[i] = (vert_t) { s->dx * t, s->dy * t, plane, 0, 0, LightColumn(light, FLOOR) };
        v[i].u = (v[i].x + cam_x - ox) / 64; v[i].v = -(v[i].y + cam_y - oy) / 64;
    }
    Keep(g, 0, first, 4);
}
static void FloorOrCeiling(int num, float z, int pic, float light)
{
    gtex_t *g; const int n = poly_count[num], first = nv; const float *p = poly_xy + poly_first[num] * 2; vert_t *v; int i;
    const float ox = floorf(cam_x / 64) * 64, oy = floorf(cam_y / 64) * 64;
    if (n < 3 || !(g = FlatFor(pic)) || !(v = Add(n))) return;
    for (i = 0; i < n; ++i, ++v, p += 2) *v = (vert_t) { p[0] - cam_x, p[1] - cam_y, z, (p[0] - ox) / 64, (oy - p[1]) / 64, light };
    Keep(g, 0, first, n);
}

static void DrawSeg(seg_t *seg, sector_t *front, sector_t *back, const seen_t *a, const seen_t *b)
{
    const side_t *side = seg->sidedef; const line_t *line = seg->linedef; const float len = sqrtf((b->dx - a->dx) * (b->dx - a->dx) + (b->dy - a->dy) * (b->dy - a->dy)), light = LightColumn(front->rlightlevel, seg->fakecontrast);
    const float ff = F(front->interpfloorheight - viewz), fc = F(front->interpceilingheight - viewz), rows = F(side->rowoffset);
    const boolean sky = front->ceilingpic == skyflatnum; const int low_peg = line->flags & ML_DONTPEGBOTTOM; float u = F(side->textureoffset + seg->offset);
    // The offset within the picture, exactly: large ones lose their last bits as floats.
    if (!back)
    {
        const int t = texturetranslation[side->midtexture];
        if (sky) SkyWall(a, b, fc, SKY_TOP);
        if (t) WallPart(t, false, a, b, ff, fc, (low_peg ? ff + F(textureheight[side->midtexture]) : fc) + rows, u, len, light, 1);
    }
    else
    {
        const float bf = F(back->interpfloorheight - viewz), bc = F(back->interpceilingheight - viewz); const boolean both = sky && back->ceilingpic == skyflatnum;
        const float top = both ? bc : fc;
        if (sky && !both) SkyWall(a, b, fc, SKY_TOP);
        else if (both && (bc <= ff || bf >= fc || bc <= bf)) SkyWall(a, b, bc > bf ? bc : bf, SKY_TOP);
        if (bc < fc && !both)
        {
            const int t = texturetranslation[side->toptexture]; const float zb = bc > ff ? bc : ff;
            if (t) WallPart(t, false, a, b, zb, fc, (line->flags & ML_DONTPEGTOP ? fc : bc + F(textureheight[side->toptexture])) + rows, u, len, light, 1);
            else if (back->ceilingpic == skyflatnum) SkyWall(a, b, zb, fc);
            else if (bc > 0) Flood(a, b, zb, fc, bc, back->ceilingpic, back->rlightlevel);
        }
        if (bf > ff)
        {
            const int t = texturetranslation[side->bottomtexture]; const float zt = bf < fc || both ? bf : fc;
            if (t) WallPart(t, false, a, b, ff, zt, (low_peg ? top : bf) + rows, u, len, light, 1);
            else if (bf < 0) Flood(a, b, ff, zt, bf, back->floorpic, back->rlightlevel);
        }
        if (side->midtexture)
        {
            const int t = texturetranslation[side->midtexture]; const float h = F(textureheight[t]); float zb, zt, row0;
            row0 = (low_peg ? (ff > bf ? ff : bf) + h : (fc < bc ? fc : bc)) + rows; zt = row0; zb = row0 - h;
            if (zt > (fc < bc ? fc : bc) && !both) zt = fc < bc ? fc : bc;
            if (zb < (ff > bf ? ff : bf)) zb = ff > bf ? ff : bf;
            if (t) WallPart(t, true, a, b, zb, zt, row0, u, len, light, 1);
        }
    }
}

// ---------------------------------------------------------------- what is seen: the BSP, front to back, once per eye

static float solid[256][2]; static int num_solid; static float view_limit, eye_x, eye_y; static fixed_t eye_fx, eye_fy; static u32 turn;
static int stat_leaves, stat_lines;

static inline float Across(float dx, float dy)  // grows from left to right; 0 ahead, -1 and 1 at the sides, -2 and 2 behind
{
    const float z = dx * scene.cs + dy * scene.sn, x = dx * scene.sn - dy * scene.cs;
    if (z > 0) return x / (fabsf(x) + z);
    if (x == 0 && z == 0) return 0;
    return x >= 0 ? 2.0f - x / (x - z) : -2.0f + x / (x + z);
}
static boolean OpenPart(float a, float b)
{
    int i;
    if (a < -view_limit) a = -view_limit;
    if (b > view_limit) b = view_limit;
    if (a >= b) return false;
    for (i = 0; i < num_solid; ++i) if (solid[i][0] <= a && solid[i][1] >= b) return false;
    return true;
}
static void Close(float a, float b)
{
    int i, j;
    if (a >= view_limit || b <= -view_limit || a >= b) return;
    for (i = 0; i < num_solid && solid[i][1] < a; ++i) ;
    for (j = i; j < num_solid && solid[j][0] <= b; ++j) { if (solid[j][0] < a) a = solid[j][0]; if (solid[j][1] > b) b = solid[j][1]; }
    if (j == i) { if (num_solid >= arrlen(solid)) return; memmove(solid + i + 1, solid + i, (num_solid - i) * sizeof *solid); num_solid++; }
    else if (j > i + 1) { memmove(solid + i + 1, solid + j, (num_solid - j) * sizeof *solid); num_solid -= j - i - 1; }
    solid[i][0] = a; solid[i][1] = b;
}
static inline seen_t *See(const vertex_t *v)
{
    seen_t *s = &seen[v - vertexes];
    if (s->stamp != frame_no) { s->stamp = frame_no; s->dx = F(v->r_x) - cam_x; s->dy = F(v->r_y) - cam_y; s->turn = 0; }
    if (s->turn != turn) { s->turn = turn; s->p = Across(s->dx - eye_x, s->dy - eye_y); }
    return s;
}
static void AddThings(sector_t *sec);
static void VisitLeaf(int num)
{
    const subsector_t *sub = &subsectors[num]; sector_t *front = sub->sector; int i; const boolean first = leaf_done[num] != frame_no;
    R_MaybeInterpolateSector(front);
    if (first)
    {
        const float light = LightColumn(front->rlightlevel, FLOOR); leaf_done[num] = frame_no; stat_leaves++;
        if (front->interpfloorheight < viewz && front->floorpic != skyflatnum) FloorOrCeiling(num, F(front->interpfloorheight - viewz), front->floorpic, light);
        if (front->interpceilingheight > viewz && front->ceilingpic != skyflatnum) FloorOrCeiling(num, F(front->interpceilingheight - viewz), front->ceilingpic, light);
        AddThings(front);
    }
    for (i = 0; i < sub->numlines; ++i)
    {
        seg_t *seg = &segs[sub->firstline + i]; const seen_t *a, *b; sector_t *back = seg->backsector; float pa, pb; boolean wrap, shut;
        if (!seg->linedef) continue;
        a = See(seg->v1); b = See(seg->v2);
        if ((eye_x - a->dx) * (b->dy - a->dy) - (eye_y - a->dy) * (b->dx - a->dx) <= 0) continue;   // seen from behind
        pa = a->p; pb = b->p; wrap = pa > pb;   // (wrap: it passes behind the camera)
        if (wrap ? !OpenPart(pa, 9) && !OpenPart(-9, pb) : !OpenPart(pa, pb)) continue;
        if (back) R_MaybeInterpolateSector(back);
        shut = !back || back->interpceilingheight <= front->interpfloorheight || back->interpfloorheight >= front->interpceilingheight;
        if (line_done[seg - segs] != frame_no)
        {
            line_done[seg - segs] = frame_no;
            if (shut || back->interpceilingheight != front->interpceilingheight || back->interpfloorheight != front->interpfloorheight
             || back->ceilingpic != front->ceilingpic || back->floorpic != front->floorpic || back->rlightlevel != front->rlightlevel || seg->sidedef->midtexture)
            {
                seg->linedef->flags |= ML_MAPPED; stat_lines++;
                DrawSeg(seg, front, back, a, b);
            }
        }
        if (shut) { if (wrap) Close(pa, 9), Close(-9, pb); else Close(pa, pb); }
    }
}
static boolean BoxSeen(const float *box)
{
    const float x0 = box[0] - cam_x - eye_x, y0 = box[1] - cam_y - eye_y, x1 = box[2] - cam_x - eye_x, y1 = box[3] - cam_y - eye_y; float a, b, px, py, qx, qy;
    if (x0 > x1) return false;
    if (x0 <= 0 && x1 >= 0 && y0 <= 0 && y1 >= 0) return true;
    // The two corners at the sides, as seen from outside the box: p on the left, q on the right.
    if (y0 > 0) { py = x0 > 0 ? y1 : y0; px = x0; qy = x1 < 0 ? y1 : y0; qx = x1; }
    else if (y1 < 0) { px = x1; py = x1 < 0 ? y0 : y1; qx = x0; qy = x0 > 0 ? y0 : y1; }
    else if (x0 > 0) { px = x0; py = y1; qx = x0; qy = y0; }
    else { px = x1; py = y0; qx = x1; qy = y1; }
    a = Across(px, py); b = Across(qx, qy);
    return a > b ? OpenPart(a, 9) || OpenPart(-9, b) : OpenPart(a, b) || a == b;
}
static void Walk(int num)
{
    for (;;)
    {
        const node_t *n; int side;
        if (num & NF_SUBSECTOR) { VisitLeaf(num == -1 ? 0 : num & ~NF_SUBSECTOR); return; }
        n = &nodes[num]; side = R_PointOnSide(eye_fx, eye_fy, (node_t *) n);
        Walk(n->children[side]);
        if (!BoxSeen(boxes[n - nodes][side ^ 1])) return;
        num = n->children[side ^ 1];
    }
}

// ---------------------------------------------------------------- things

static void Billboard(gtex_t *g, float x, float y, float z, float left, float ztop, float scale, boolean flip, float light, float alpha, float floor, float bias)
{
    const float rx = scene.sn, ry = -scene.cs, w = g->w * scale, h = g->h * scale, u0 = flip ? (float) g->w / g->pw : 0, u1 = flip ? 0 : (float) g->w / g->pw, vb1 = (float) g->h / g->ph;
    const float ax = x + rx * left, ay = y + ry * left, bx = ax + rx * w, by = ay + ry * w; float zb = ztop - h, mid = zb, k = 1.0f - bias; int first = nv, n = 4, i; vert_t *v;
    // Doom draws the feet of what stands on a floor over that floor: the part under it is laid on it.
    if (floor < -1.0f && zb < floor - 0.01f && ztop > floor) mid = floor, n = 8;
    if (!(v = Add(n))) return;
    { const float vm = (ztop - mid) / h * vb1;
      v[0] = (vert_t) { ax, ay, ztop, u0, 0, light }; v[1] = (vert_t) { ax, ay, mid, u0, vm, light }; v[2] = (vert_t) { bx, by, mid, u1, vm, light }; v[3] = (vert_t) { bx, by, ztop, u1, 0, light };
      if (n == 8) { const float t = floor / zb; v[4] = v[1]; v[7] = v[2]; v[5] = (vert_t) { ax * t, ay * t, floor, u0, vb1, light }; v[6] = (vert_t) { bx * t, by * t, floor, u1, vb1, light }; } }
    for (i = 0; i < n; ++i) v[i].x *= k, v[i].y *= k, v[i].z *= k;   // a little nearer: not cut by the wall it stands at
    if (alpha < 1.0f) { for (i = 0; i < n; i += 4) if (num_blends < arrlen(blends)) blends[num_blends++] = (blend_t) { g, first + i, 4, z, alpha }; }
    else { Keep(g, 3, first, 4); if (n == 8) Keep(g, 3, first + 4, 4); }
}
static boolean Translucent(int flags)
{
    return crispy->translucency && (flags & MF_TRANSLUCENT) && (!(flags & (MF_NOGRAVITY | MF_COUNTITEM))
        || (flags & MF_NOGRAVITY && crispy->translucency & TRANSLUCENCY_MISSILE) || (flags & MF_COUNTITEM && crispy->translucency & TRANSLUCENCY_ITEM));
}
static void AddThing(mobj_t *thing, sector_t *sec)
{
    if (thing == viewplayer->mo) return; // [3DS] never yourself: the screen shake can step back
    const boolean lerp = crispy->uncapped && thing->interp == true && leveltime > oldleveltime;
    const fixed_t fx = lerp ? LerpFixed(thing->oldx, thing->x) : thing->x, fy = lerp ? LerpFixed(thing->oldy, thing->y) : thing->y, fz = lerp ? LerpFixed(thing->oldz, thing->z) : thing->z;
    const angle_t angle = lerp ? LerpAngle(thing->oldangle, thing->angle) : thing->angle; const float x = F(fx - viewx), y = F(fy - viewy);
    const float z = x * scene.cs + y * scene.sn, across = x * scene.sn - y * scene.cs; const spritedef_t *def; const spriteframe_t *frame; int lump, fuzz; boolean flip; entry_t *e; const byte *map = NULL; float light;
    if (z < NEARZ || fabsf(across) > z * 4) return;
    if ((unsigned) thing->sprite >= (unsigned) numsprites) return;
    def = &sprites[thing->sprite]; if ((thing->frame & FF_FRAMEMASK) >= def->numframes) return;
    frame = &def->spriteframes[thing->frame & FF_FRAMEMASK];
    if (frame->rotate)
    {
        const angle_t ang = R_PointToAngle(fx, fy); unsigned rot;
        if (frame->rotate == -1) return;
        if (frame->rotate == 2) { const unsigned r = ang - angle + (unsigned) (ANG45 / 4) * 17; rot = (r >> 29) + ((r >> 25) & 8); }
        else rot = (ang - angle + (unsigned) (ANG45 / 2) * 9) >> 29;
        lump = frame->lump[rot]; flip = frame->flip[rot];
    }
    else lump = frame->lump[0], flip = frame->flip[0];
    if (crispy->flipcorpses && (thing->flags & MF_FLIPPABLE) && !(thing->flags & MF_SHOOTABLE) && (thing->health & 1)) flip = !flip;
    fuzz = thing->flags & MF_SHADOW ? 1 + (leveltime / 2 % 3) : 0;
    if (thing->flags & MF_TRANSLATION) map = translationtables - 256 + ((thing->flags & MF_TRANSLATION) >> (MF_TRANSSHIFT - 8));
    if (crispy->coloredblood && (thing->type == MT_BLOOD || thing->state - states == S_GIBS) && thing->target)
    {
        const int t = thing->target->type;
        if (gamemission == pack_hacx) { if (t == MT_BABY) map = cr[CR_RED2GREEN]; }
        else if (t == MT_BRUISER || t == MT_KNIGHT) map = cr[CR_RED2GREEN];
        else if (t == MT_HEAD) map = cr[CR_RED2BLUE];
    }
    if (!(e = Patch(lump + firstspritelump, map, fuzz))) return;
    light = thing->frame & FF_FULLBRIGHT ? BRIGHT : LightColumn(sec->rlightlevel, 0);
    Billboard(&e->g, x, y, z, flip ? F(spriteoffset[lump]) - e->g.w : -F(spriteoffset[lump]), F(fz + spritetopoffset[lump] - viewz), 1, flip, light,
              fuzz ? 0.999f : Translucent(thing->flags) ? 0.66f : 1.0f, F(sec->interpfloorheight - viewz), z > 80 ? 4.0f / z : 0.05f);
}
static void AddThings(sector_t *sec)
{
    mobj_t *t;
    if (sec->validcount == validcount) return;
    sec->validcount = validcount;
    for (t = sec->thinglist; t; t = t->snext) AddThing(t, sec);
}
static void AddLaser(void)  // the crosshair on what it points at
{
    float x, y, z, s; entry_t *e;
    if (crispy->crosshair != CROSSHAIR_PROJECTED || weaponinfo[viewplayer->readyweapon].ammo == am_noammo || viewplayer->playerstate != PST_LIVE) return;
    P_LineLaser(viewplayer->mo, viewangle, 16 * 64 * FRACUNIT, PLAYER_SLOPE(viewplayer));
    if (!laserspot->thinker.function.acv) return;
    x = F(laserspot->x - viewx); y = F(laserspot->y - viewy); z = x * scene.cs + y * scene.sn;
    if (z < NEARZ || !(e = Patch(laserpatch[crispy->crosshairtype].l, R_LaserspotColor(), 0))) return;
    s = scene.proj / z > 4 ? 4 * z / scene.proj : 1; // at most four pixels for each of its own
    Billboard(&e->g, x, y, z, -e->g.w * s / 2, F(laserspot->z - viewz) + e->g.h * s / 2, s, false, BRIGHT, 1, 0, z > 80 ? 6.0f / z : 0.075f);
}
static vert_t *Quad2(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float light);
static void AddWeapon(void)
{
    static struct { float x, y, ox, oy; int lump, tic; } last[NUMPSPRITES]; int i; const float scale = F(pspritescale); vert_t *v;
    num_guns = 0;
    for (i = 0; i < numrpsprites; ++i)
    {
        const pspdef_t *psp = &viewplayer->psprites[i]; const spritedef_t *def; const spriteframe_t *frame; int lump, fuzz; boolean flip; entry_t *e; float x, y, light, u0, u1, v1;
        if (!psp->state || (unsigned) psp->state->sprite >= (unsigned) numsprites) continue;
        def = &sprites[psp->state->sprite]; if ((psp->state->frame & FF_FRAMEMASK) >= def->numframes) continue;
        frame = &def->spriteframes[psp->state->frame & FF_FRAMEMASK]; lump = frame->lump[0]; flip = frame->flip[0] ^ crispy->flipweapons;
        fuzz = viewplayer->powers[pw_invisibility] > 4 * 32 || viewplayer->powers[pw_invisibility] & 8 ? 1 + (leveltime / 2 % 3) : 0;
        if (!(e = Patch(lump + firstspritelump, NULL, fuzz))) continue;
        x = F(psp->sx2) - ORIGWIDTH / 2; x = flip ? -x + F(spriteoffset[lump]) - e->g.w : x - F(spriteoffset[lump]);
        y = F(psp->sy2 - spritetopoffset[lump]) - 100;
        if (last[i].tic != gametic) { last[i].ox = last[i].x; last[i].oy = last[i].y; if (last[i].tic != gametic - 1) last[i].lump = -1; last[i].tic = gametic; }
        if (last[i].lump != lump || !pspr_interp) last[i].ox = x, last[i].oy = y;
        last[i].x = x; last[i].y = y; last[i].lump = lump;
        if (crispy->uncapped) { const float f = F(fractionaltic); x = last[i].ox + (x - last[i].ox) * f; y = last[i].oy + (y - last[i].oy) * f; }
        light = psp->state->frame & FF_FULLBRIGHT ? BRIGHT : LightColumn(viewplayer->mo->subsector->sector->rlightlevel, 0);
        u0 = flip ? (float) e->g.w / e->g.pw : 0; u1 = flip ? 0 : (float) e->g.w / e->g.pw; v1 = (float) e->g.h / e->g.ph;
        guns[num_guns] = (gun_t) { &e->g, nv, i == ps_flash && crispy->translucency ? 0.66f : 1 };
        if (!(v = Add(4))) return;
        x = scene.vw / 2 + x * scale; y = scene.vh / 2 + y * scale;
        v[0] = (vert_t) { x, y, 0, u0, 0, light }; v[1] = (vert_t) { x, y + e->g.h * scale, 0, u0, v1, light };
        v[2] = (vert_t) { x + e->g.w * scale, y + e->g.h * scale, 0, u1, v1, light }; v[3] = (vert_t) { x + e->g.w * scale, y, 0, u1, 0, light };
        num_guns++;
    }
    pspr_interp = true;
}
// The fire's picture, in two textures by turns: the GPU may still be reading
// the last one.
static gtex_t *FireTexture(void)
{
    static gtex_t textures[2];
    static int shown = 0, seen = -1, colors = -1;
    const int frame = R_UpdateFireSky();
    gtex_t *g;
    u32 *picture;
    int x, y, k;

    if (textures[shown].made && frame == seen && base_key == colors) return &textures[shown];
    g = &textures[shown ^ 1];
    if (!g->made)
    {
        if (!C3D_TexInit(&g->tex[0], FIRE_SIZE, FIRE_SIZE, GPU_RGBA8)) return NULL;
        for (k = 1; k < 4; ++k) g->tex[k] = g->tex[0];
        g->w = g->pw = g->h = g->ph = FIRE_SIZE; g->made = true;
    }
    if (!(picture = malloc(FIRE_SIZE * FIRE_SIZE * 4))) return NULL;
    for (x = 0; x < FIRE_SIZE; ++x)
    {
        const byte *column = R_FireColumn(x);
        for (y = 0; y < FIRE_SIZE; ++y) picture[y * FIRE_SIZE + x] = base_colors[column[y]];
    }
    Tile(g->tex[0].data, picture, FIRE_SIZE, FIRE_SIZE);
    free(picture);
    GSPGPU_FlushDataCache(g->tex[0].data, FIRE_SIZE * FIRE_SIZE * 4);
    SetFilters(g);
    shown ^= 1; seen = frame; colors = base_key;
    return g;
}
static void AddSky(void)
{
    // As R_DrawPlanes: a column of the picture for each direction, 1024 all around.
    int tex = skytexture, i; float mid = F(skytexturemid), h, scale = F(pspriteiscale), add = 0, sign = 1; vert_t *v; gtex_t *g; const float horizon = centery;
    for (i = 0; i < numsectors; ++i) if (sectors[i].sky & PL_SKYFLAT && sectors[i].validcount == validcount && sectors[i].ceilingpic == skyflatnum)
    {
        const line_t *l = &lines[sectors[i].sky & ~PL_SKYFLAT]; const side_t *s = *l->sidenum + sides;
        tex = texturetranslation[s->toptexture]; mid = F(s->rowoffset) - 28; add = (float) ((angle_t) s->textureoffset / 4294967296.0 * 1024.0); if (l->special != 272) sign = -1; break;
    }
    const boolean burning = tex == skytexture && R_FireSky();
    scene.sky = NULL; if (tex < 0 || !(g = burning ? FireTexture() : Wall(tex, false))) return;
    if (burning) mid = FIRE_MID, add = 0, sign = 1;
    h = g->h; if (!burning && crispy->stretchsky && h < 200) scale = scale * h / 228.0f, mid = mid * h / 228.0f;
    scene.sky = g; scene.sky_first = nv; if (!(v = Add(34))) { scene.sky = NULL; return; }
    for (i = 0; i <= 16; ++i, v += 2)
    {
        const float x = scene.vw * (-0.2f + 1.4f * i / 16), a = atanf((scene.vw / 2 - x) / scene.proj) * (512.0f / (float) M_PI);
        const float turn_ = (float) ((viewangle >> 12) / 1048576.0 * 1024.0) + add; float u = sign * (turn_ + a) / g->pw;
        if (g->pw != g->w) u = u; // (rare: such a sky shows its padding)
        v[0] = (vert_t) { x, 0, 0, u, (mid - horizon * scale) / g->ph, BRIGHT }; v[1] = (vert_t) { x, scene.vh, 0, u, (mid + (scene.vh - horizon) * scale) / g->ph, BRIGHT };
    }
    scene.sky_count = 34;
}

// ---------------------------------------------------------------- the game's view

static int ByDepth(const void *a, const void *b) { const float d = ((const blend_t *) b)->z - ((const blend_t *) a)->z; return d > 0 ? 1 : d < 0 ? -1 : 0; }
static int PutIndices(int item)
{
    int n = 0, k;
    for (; item >= 0; item = items[item].next)
    {
        const int f = items[item].first, c = items[item].count;
        if (ni + (c - 2) * 3 > MAX_INDEX) break;
        for (k = 1; k < c - 1; ++k) ib[ni++] = f, ib[ni++] = f + k, ib[ni++] = f + k + 1, n += 3;
    }
    return n;
}
#define EYE_HALF 3.5f       // as r_main.c's software stereo: half the distance between the eyes,
#define EYE_FOCUS 19.0f     // what is this far is at the screen,
#define GUN_DEPTH EYE_FOCUS // and the weapon is at the screen too
static int sky_index, sky_n;

void GR_RenderPlayerView(player_t *player)
{
    const boolean map_only = automapactive && !crispy->automapoverlay; int eye, i, y; float half;
    if (!Init()) return;
    MakeBaseColors();
    if (applied_look != LOOK_NOW) GR_Precache();
    BuildPolygons();
    R_SetupFrame(player); MakeLights(); R_InterpolateTextureOffsets();
    if (!++frame_no) frame_no = 1;
    Perf_Begin(P_GEOMETRY);
    buf ^= 1; vb = verts[buf]; ib = indices[buf]; nv = ni = num_items = num_batches = num_blends = num_guns = 0; skywall_first = -1; skywall_items = stat_leaves = stat_lines = 0;
    scene.valid = !map_only; scene.stereo = map_only ? 0 : N3DS_StereoStrength(); half = EYE_HALF * scene.stereo;
    scene.vx = viewwindowx; scene.vy = viewwindowy; scene.vw = scaledviewwidth; scene.vh = viewheight; scene.inverse = fixedcolormap == colormaps + 32 * (NUMCOLORMAPS / 32) * 256;
    scene.cs = F(viewcos); scene.sn = F(viewsin); scene.proj = F(projection) * (1 << detailshift); scene.shear = 1.0f - 2.0f * centery / viewheight;
    cam_x = F(viewx); cam_y = F(viewy); cam_z = F(viewz);
    { const float t = scene.vw / 2.0f / scene.proj + half / EYE_FOCUS; view_limit = t / (1 + t) + 0.005f; }
    for (eye = half > 0 ? -1 : 0; eye <= 1; eye += 2)
    {
        eye_x = eye * half * scene.sn; eye_y = -eye * half * scene.cs; eye_fx = viewx + (fixed_t) (eye_x * FRACUNIT); eye_fy = viewy + (fixed_t) (eye_y * FRACUNIT);
        turn = eye + 2; num_solid = 0; Walk(numnodes ? numnodes - 1 : -1);
        if (eye == 0) break;
    }
    if (!map_only)
    {
        AddSky(); AddLaser(); AddWeapon();
        sky_index = ni; sky_n = skywall_first >= 0 ? PutIndices(skywall_first) : 0;
        for (i = 0; i < num_batches; ++i) batches[i].first = ni, batches[i].count = PutIndices(batches[i].g->first[batches[i].mode]);
        qsort(blends, num_blends, sizeof *blends, ByDepth);
        GSPGPU_FlushDataCache(vb, nv * sizeof *vb); GSPGPU_FlushDataCache(ib, ni * sizeof *ib);
        sum_verts += nv; sum_batches += num_batches + num_blends; sum_items += num_items;
        // The 3D view shows wherever the game draws nothing over it.
        for (y = 0; y < viewheight; ++y) memset(I_VideoBuffer + (viewwindowy + y) * SCREENWIDTH + viewwindowx, GR_KEY, scaledviewwidth);
    }
    Perf_End();
}
static void SpriteFrames(int sprite)
{
    const spritedef_t *d = &sprites[sprite]; int j, k;
    for (j = 0; j < d->numframes; ++j) for (k = 0; k < (d->spriteframes[j].rotate ? 8 : 1); ++k) if (d->spriteframes[j].lump[k] >= 0) Patch(d->spriteframes[j].lump[k] + firstspritelump, NULL, 0);
}
// Memory of what the level before used and this one does not.
static s32 unused; static void Unused(gtex_t *g) { if (g->made && g->used != frame_no) unused += addrIsVRAM(g->tex[0].data) ? 0 : C3D_TexCalcTotalSize(g->tex[0].size, g->tex[0].border); }
static void NeedAll(void)
{
    // (These come up while playing; made then, they would hold it up: shots, blood, explosions, the weapons at hand.)
    static const short often[] = { SPR_PUFF, SPR_BLUD, SPR_BAL1, SPR_MISL, SPR_BEXP, SPR_TFOG, SPR_IFOG };
    int i, j; thinker_t *th; byte *done;
    for (i = 0; i < numsectors; ++i) { if (sectors[i].floorpic != skyflatnum) FlatFor(sectors[i].floorpic); if (sectors[i].ceilingpic != skyflatnum) FlatFor(sectors[i].ceilingpic); }
    for (i = 0; i < numlines; ++i) for (j = 0; j < 2; ++j) if (lines[i].sidenum[j] != NO_INDEX)
    {
        const side_t *s = &sides[lines[i].sidenum[j]];
        if (s->toptexture) Wall(texturetranslation[s->toptexture], false);
        if (s->bottomtexture) Wall(texturetranslation[s->bottomtexture], false);
        if (s->midtexture) Wall(texturetranslation[s->midtexture], lines[i].sidenum[1] != NO_INDEX);
    }
    if (!(done = calloc(numsprites, 1))) return;
    for (i = 0; i < NUMWEAPONS; ++i) if (players[consoleplayer].weaponowned[i])
    {
        const int from[] = { weaponinfo[i].readystate, weaponinfo[i].atkstate, weaponinfo[i].flashstate };
        for (j = 0; j < 3; ++j) { const int k = states[from[j]].sprite; if (from[j] && !done[k]) { done[k] = 1; SpriteFrames(k); } }
    }
    for (i = 0; i < arrlen(often); ++i) if (!done[often[i]]) { done[often[i]] = 1; SpriteFrames(often[i]); }
    for (th = thinkercap.next; th != &thinkercap; th = th->next) if (th->function.acp1 == (actionf_p1) P_MobjThinker)
    {
        const mobj_t *m = (const mobj_t *) th;
        if (done[m->sprite] || (m->flags & MF_SHADOW) || (pass == 2 && linearSpaceFree() < 3 * 1024 * 1024)) continue;
        done[m->sprite] = 1; SpriteFrames(m->sprite);
    }
    free(done);
}
static int big_count; static void CountBig(gtex_t *g) { big_count += g->made && g->big; }
void GR_Precache(void)
{
    if (!GR_On() || !Init()) return;
    { const u64 t = svcGetSystemTick(); const int before = tex_count; (void) t; (void) before;    // (for the timing build's log)
    MakeBaseColors(); Finish(); if (applied_look != LOOK_NOW) ForAll(FreeTexture); applied_look = LOOK_NOW; applied_big = n3ds_sharper && n3ds_filter; frame_no += 8;
    pass = 1; spare = 0; unused = 0; NeedAll(); ForAll(Unused);
    spare += (s32) linearSpaceFree() + (s32) vramSpaceFree() * 3 / 4 + unused - (6 << 20);      // (some stays free for what comes up while playing)
    if (!applied_big) spare = 0;
    frame_no++; pass = 2; NeedAll(); pass = 0; big_count = 0; ForAll(CountBig);
    Perf_Log("textures: %d at twice the size\n", big_count);
    Perf_Log("textures: %d made in %.0f ms; now %d, %lu K (%lu K in video memory), linear free %lu K\n", tex_count - before, (svcGetSystemTick() - t) / (SYSCLOCK_ARM11 / 1000.0),
             tex_count, (unsigned long) tex_bytes >> 10, (unsigned long) tex_vram >> 10, (unsigned long) linearSpaceFree() >> 10); }
}

// ---------------------------------------------------------------- drawing

static int draw_x = 1, draw_y = 1;
static void View(int x, int y, int w, int h) { C3D_SetViewport(x * draw_x, y * draw_y, w * draw_x, h * draw_y); }
static void SetMatrix(const float m[4][4], float scale, float offset)
{
    int i; for (i = 0; i < 4; ++i) C3D_FVUnifSet(GPU_VERTEX_SHADER, u_mtx + i, m[i][0], m[i][1], m[i][2], m[i][3]);
    C3D_FVUnifSet(GPU_VERTEX_SHADER, u_light, scale, offset, 0, 0);
}
enum { ENV_LIT, ENV_INVERSE, ENV_PLAIN, ENV_COLOR };
static void SetEnv(int kind, float alpha, u32 color)
{
    C3D_TexEnv *e = C3D_GetTexEnv(0); int i; for (i = 0; i < 3; ++i) C3D_TexEnvInit(C3D_GetTexEnv(i));
    if (kind == ENV_COLOR) { C3D_TexEnvSrc(e, C3D_Both, GPU_CONSTANT, 0, 0); C3D_TexEnvFunc(e, C3D_Both, GPU_REPLACE); C3D_TexEnvColor(e, color); return; }
    C3D_TexEnvSrc(e, C3D_Alpha, GPU_TEXTURE0, GPU_CONSTANT, 0); C3D_TexEnvFunc(e, C3D_Alpha, GPU_MODULATE);
    if (kind == ENV_INVERSE)
    {
        // 1 - (0.299 r + 0.587 g + 0.114 b), as Doom's own table: halved and lifted first, as the GPU's product is of (a - 1/2)(b - 1/2).
        C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE0, GPU_CONSTANT, GPU_CONSTANT); C3D_TexEnvFunc(e, C3D_RGB, GPU_MULTIPLY_ADD); C3D_TexEnvColor(e, ((u32) (alpha * 255) << 24) | 0x808080);
        e = C3D_GetTexEnv(1); C3D_TexEnvSrc(e, C3D_RGB, GPU_PREVIOUS, GPU_CONSTANT, 0); C3D_TexEnvFunc(e, C3D_RGB, GPU_DOT3_RGB); C3D_TexEnvSrc(e, C3D_Alpha, GPU_PREVIOUS, 0, 0); C3D_TexEnvColor(e, 0xFF000000 | (0x8E << 16) | (0xCA << 8) | 0xA6);
        e = C3D_GetTexEnv(2); C3D_TexEnvSrc(e, C3D_Both, GPU_PREVIOUS, 0, 0); C3D_TexEnvOpRgb(e, GPU_TEVOP_RGB_ONE_MINUS_SRC_COLOR, 0, 0);
        return;
    }
    C3D_TexEnvColor(e, ((u32) (alpha * 255 + 0.5f) << 24) | 0xFFFFFF);
    if (kind == ENV_LIT) { C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE0, GPU_TEXTURE1, 0); C3D_TexEnvFunc(e, C3D_RGB, GPU_MODULATE); }
    else C3D_TexEnvSrc(e, C3D_RGB, GPU_TEXTURE0, 0, 0);
}
static void SetBuffer(const vert_t *v) { C3D_BufInfo *b = C3D_GetBufInfo(); BufInfo_Init(b); BufInfo_Add(b, v, sizeof(vert_t), 3, 0x210); }
static void Solid(void) { C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, GPU_ONE, GPU_ZERO, GPU_ONE, GPU_ZERO); }
static void Blend(GPU_BLENDFACTOR src) { C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD, src, GPU_ONE_MINUS_SRC_ALPHA, GPU_ONE, GPU_ONE); }
static void DrawScene(int eye)  // -1 left, 1 right, 0 both
{
    const float half = EYE_HALF * scene.stereo * eye, fx = scene.proj / (scene.vw / 2.0f), fy = scene.proj / (scene.vh / 2.0f), c = scene.cs, s = scene.sn, conv = half / EYE_FOCUS * fx;
    const int env = scene.inverse ? ENV_INVERSE : ENV_LIT; const int y0 = (scene.vy * 6 + 2) / 5, y1 = ((scene.vy + scene.vh) * 6 + 2) / 5; int i;
    const float mirror = crispy->fliplevels ? -1 : 1;
    // Turned: the screen is mounted on its side. Down the GPU's picture goes across the screen, from right to left.
    float world[4][4] = { { c * scene.shear, s * scene.shear, fy, 0 }, { -mirror * (s * fx + c * conv), mirror * (c * fx - s * conv), 0, mirror * half * fx }, { 0, 0, 0, -NEARZ }, { c, s, 0, 0 } };
    float flat[4][4] = { { 0, -2.0f / scene.vh, 0, 1 }, { -mirror * 2.0f / scene.vw, 0, 0, mirror * (1 - conv) }, { 0, 0, 0, -0.5f }, { 0, 0, 0, 1 } };
    View(240 - y1, 400 - (scene.vx + scene.vw), y1 - y0, scene.vw);
    SetBuffer(vb); C3D_TexBind(1, &light_tex); C3D_AlphaTest(false, GPU_ALWAYS, 0); Solid();
    // The sky behind everything; then, unseen, the walls of sky that hide what is beyond them.
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    if (scene.sky) { SetMatrix(flat, 0, 0); SetEnv(ENV_PLAIN, 1, 0); C3D_TexBind(0, &scene.sky->tex[0]); C3D_DrawArrays(GPU_TRIANGLE_STRIP, scene.sky_first, scene.sky_count); }
    SetMatrix(world, 1.0f / LIGHT_FAR, 0);
    if (sky_n) { SetEnv(ENV_COLOR, 1, 0); C3D_DepthTest(true, GPU_GEQUAL, GPU_WRITE_DEPTH); C3D_DrawElements(GPU_TRIANGLES, sky_n, C3D_UNSIGNED_SHORT, ib + sky_index); }
    C3D_DepthTest(true, GPU_GEQUAL, GPU_WRITE_ALL); SetEnv(env, 1, 0);
    for (i = 0; i < num_batches; ++i) if (!batches[i].g->cut && batches[i].count) { C3D_TexBind(0, &batches[i].g->tex[batches[i].mode]); C3D_DrawElements(GPU_TRIANGLES, batches[i].count, C3D_UNSIGNED_SHORT, ib + batches[i].first); }
    C3D_AlphaTest(true, GPU_GEQUAL, 0x80);
    for (i = 0; i < num_batches; ++i) if (batches[i].g->cut && batches[i].count) { C3D_TexBind(0, &batches[i].g->tex[batches[i].mode]); C3D_DrawElements(GPU_TRIANGLES, batches[i].count, C3D_UNSIGNED_SHORT, ib + batches[i].first); }
    C3D_AlphaTest(true, GPU_GREATER, 0); Blend(GPU_SRC_ALPHA); C3D_DepthTest(true, GPU_GEQUAL, GPU_WRITE_COLOR);
    { float was = 1; for (i = 0; i < num_blends; ++i) { if (blends[i].alpha != was) SetEnv(env, was = blends[i].alpha, 0); C3D_TexBind(0, &blends[i].g->tex[3]); C3D_DrawArrays(GPU_TRIANGLE_FAN, blends[i].first, blends[i].count); } }
    // The weapon, lit as Doom does: as if 54 units away.
    C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR);
    flat[1][3] = mirror * (1 - half * fx * (1 / EYE_FOCUS - 1 / GUN_DEPTH)); SetMatrix(flat, 0, 54.0f / LIGHT_FAR);
    for (i = 0; i < num_guns; ++i) { SetEnv(env, guns[i].alpha, 0); C3D_TexBind(0, &guns[i].g->tex[3]); C3D_DrawArrays(GPU_TRIANGLE_FAN, guns[i].first, 4); }
}
static vert_t *Quad2(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float light)
{
    vert_t *v = verts2d + nv2; if (nv2 + 6 > MAX_2D) return NULL;
    nv2 += 6; v[0] = (vert_t) { x0, y0, 0, u0, v0, light }; v[1] = (vert_t) { x0, y1, 0, u0, v1, light }; v[2] = (vert_t) { x1, y1, 0, u1, v1, light };
    v[3] = v[0]; v[4] = v[2]; v[5] = (vert_t) { x1, y0, 0, u1, v0, light }; return v;
}
static void QuadTurned(float x0, float y0, float x1, float y1, float s0, float t0, float s1, float t1) // the texture is a turned screen
{
    vert_t *v = Quad2(x0, y0, x1, y1, s0, t0, s1, t1, 0); if (!v) return;
    v[0].u = s0; v[0].v = t0; v[1].u = s1; v[1].v = t0; v[2].u = s1; v[2].v = t1; v[3] = v[0]; v[4] = v[2]; v[5].u = s0; v[5].v = t1;
}
// The game's 8-bit screen, 8x8 dots at a time: only what changed goes to the GPU's texture.
static void UpdateLayer(const pixel_t *buffer, int width, int height)
{
    int x, y, j, i; const u32 key = 0x01010101u * GR_KEY; const boolean keyed = scene.valid; u32 *data = layer_tex.data;
    const boolean all = keyed != layer_keyed; layer_keyed = keyed;
    layer_min = height; layer_max = 0;
    for (y = 0; y < height; y += 8)
    {
        boolean row = false, shown = false; const int ty = 256 - 8 - y;  // (the texture's rows go up)
        for (x = 0; x < width; x += 8)
        {
            const u32 *a = (const u32 *) (buffer + y * width + x), *b = (const u32 *) (shadow + y * width + x); u32 diff = 0, any = 0; const int step = width / 4;
            for (j = 0; j < 8; ++j, a += step, b += step) diff |= (a[0] ^ b[0]) | (a[1] ^ b[1]), any |= (a[0] ^ key) | (a[1] ^ key);
            if (any || !keyed) shown = true;
            if (!diff && !all && (!layer_dirty || (keyed && !any))) continue;   // (new colors do not matter where nothing is drawn)
            {
                u32 *out = data + ty * 512 + x * 8; row = true; layer_tiles++;
                for (j = 0; j < 8; ++j)
                {
                    const byte *src = buffer + (y + j) * width + x; memcpy(shadow + (y + j) * width + x, src, 8);
                    for (i = 0; i < 8; ++i) out[Morton(i, 7 - j)] = keyed && src[i] == GR_KEY ? 0 : layer_colors[src[i]];
                }
            }
        }
        if (row) GSPGPU_FlushDataCache(data + ty * 512, 8 * 512 * 4);
        if (shown) { if (y < layer_min) layer_min = y; layer_max = y + 8; }
    }
    layer_dirty = false;
}
// The palette's tint (pain, pickups, the suit) as one color over the 3D view: base * (1 - a) + color, fitted over the palette.
static void FindTint(const SDL_Color *pal)
{
    int c, i; float keep = 0;
    for (c = 0; c < 3; ++c)
    {
        float sx = 0, sy = 0, sxx = 0, sxy = 0, m; const int s = 24 - 8 * c;
        for (i = 0; i < 256; ++i) { const float x = (base_colors[i] >> s) & 255, y = c == 0 ? pal[i].r : c == 1 ? pal[i].g : pal[i].b; sx += x; sy += y; sxx += x * x; sxy += x * y; }
        m = (256 * sxy - sx * sy) / (256 * sxx - sx * sx); if (m > 1) m = 1;
        if (m < 0) m = 0;
        keep += m / 3; tint[c] = (sy - m * sx) / 256; if (tint[c] < 0) tint[c] = 0; if (tint[c] > 255) tint[c] = 255;
    }
    tint[3] = 1 - keep; if (tint[3] < 0.01f) tint[3] = 0;
}
void GR_WipeStart(void)
{
    if (!ready || !presented) { wipe_picture = false; return; }
    Finish();
    C3D_SyncTextureCopy((u32 *) target[0].colorBuf, 480 * shown_x, wipe_tex.data, (480 * shown_x) | (((512 - 240 * shown_x) * 2) << 16), 240 * shown_x * 400 * shown_y * 4, 8);
    GSPGPU_InvalidateDataCache(wipe_tex.data, wipe_tex.size); wipe_picture = true; wipe_sx = shown_x; wipe_sy = shown_y;
}
void GR_WipeColumns(const int *y, int columns) { wiping = y != NULL; wipe_y = wipe_picture ? y : NULL; wipe_columns = columns; }

static int applied_filter = -1;
// Anti-aliasing: the picture is drawn at twice the height (and, with one eye only, also twice the width) and shrunk on its way
// to the screen. Is that too much for the GPU, there is less of it until it fits again.
#define GPU_MOST 13.0f  // ms: with more, and the 3 to 4 between two pictures, a screen refresh is missed
static void PickSize(int eyes)
{
    static int less, hold, over; int level = n3ds_antialias;
#ifdef N3DS_TIMING
    // to test the choice in the emulator, whose GPU takes no time: 5 seconds of a heavy scene (9 ms without anti-aliasing), 5 of a light one
    if (n3ds_antialias == 8) { static int k, was; gpu_ms = (++k / 300 & 1 ? 5.0f : k / 600 & 1 ? 17.0f : 9.0f) * shown_x * shown_y * (less_detail ? 0.5f : 1); if (was != less) Perf_Log("  test: picture %d, less %d, GPU %.0f ms\n", k, less, gpu_ms), was = less; level = 1; }
#endif
    if (level > 1 && eyes == 2) level = 1;
    if (perf_bench) less = 0;
    else if (gpu_ms > GPU_MOST)     // (twice in a row: not for one slow picture)
    {
        if (++over >= 2 && (shown_x * shown_y > 1 || applied_big)) { less = shown_x * shown_y == 4 ? 1 : shown_x * shown_y == 2 ? 2 : 3; hold = less == 3 ? 240 : 90; over = 0; }
    }
    else
    {
        over = 0;
        // One step back up. Measured: twice the dots take up to 1.6 times as long.
        if (less && --hold < 0) { if (gpu_ms * 1.7f < GPU_MOST - 1) less = less == 3 ? level ? 2 : 0 : less == 2 && level > 1 ? 1 : 0, hold = 90; else hold = 30; }
    }
    if (less == 1 && level > 1) level = 1;
    if (less >= 2) level = 0;
    less_detail = less == 3; if (less_detail) sum_detail++;
    if (less) sum_less++;
    draw_x = level ? 2 : 1; draw_y = level > 1 ? 2 : 1;
#ifdef N3DS_TIMING
    if (n3ds_antialias == 9) { static int k; k++; draw_x = k % 3 ? 2 : 1; draw_y = k % 3 == 2 && eyes == 1 ? 2 : 1; }    // the sizes by turns, to test the changes
#endif
}
void GR_Present(const pixel_t *buffer, int width, int height, const SDL_Color *palette, boolean changed)
{
    static const float screen[4][4] = { { 0, -2.0f / 240, 0, 1 }, { -2.0f / 400, 0, 0, 1 }, { 0, 0, 0, -0.5f }, { 0, 0, 0, 1 } }; static u64 last; static int overlap;
    int eye, i, eyes; const float tw = 1.0f / 512, th = 1.0f / 256; const float left = (400 - width) / 2;
    if (!Init()) return;
    MakeBaseColors();
    Finish();
    if (applied_filter != (n3ds_filter | gr_nearmip << 1 | less_detail << 2 | (gr_bias & 255) << 3)) { applied_filter = n3ds_filter | gr_nearmip << 1 | less_detail << 2 | (gr_bias & 255) << 3; ForAll(SetFilters); C3D_TexSetFilter(&layer_tex, n3ds_filter ? GPU_LINEAR : GPU_NEAREST, n3ds_filter ? GPU_LINEAR : GPU_NEAREST); }
    if (changed || !layer_colors[0])
    {
        for (i = 0; i < 256; ++i) { const u32 c = ((u32) palette[i].r << 24) | ((u32) palette[i].g << 16) | ((u32) palette[i].b << 8) | 0xFF; if (c != layer_colors[i]) layer_dirty = true; layer_colors[i] = c; }
        FindTint(palette);
    }
    Perf_Begin(P_LAYER); UpdateLayer(buffer, width, height); Perf_End();
    if (N3DS_IsClosing()) return;
    Perf_Begin(P_RECORD);
    eyes = scene.valid && scene.stereo > 0 && !wipe_y ? 2 : 1; nv2 = 0;
    Quad2(0, 0, 400, 240, 0, 0, 0, 0, 0);
    if (layer_max > layer_min) Quad2(left, layer_min * 1.2f, left + width, layer_max * 1.2f, 0, layer_min * th, width * tw, layer_max * th, 0);
    if (wipe_y) for (i = 0; i < wipe_columns; ++i)
    {
        const float w = 400.0f / wipe_columns, x0 = i * w, x1 = x0 + w, y0 = wipe_y[i] < 0 ? 0 : wipe_y[i] * 240.0f / height;
        if (y0 < 240) QuadTurned(x0, y0, x1, 240, 240.0f * wipe_sx / 512, 1 - x0 * wipe_sy / 1024, y0 * wipe_sx / 512, 1 - x1 * wipe_sy / 1024);
    }
    GSPGPU_FlushDataCache(verts2d, nv2 * sizeof(vert_t));
    PickSize(eyes);
    C3D_FrameBegin(0);
    C3D_BindProgram(&program); { C3D_AttrInfo *a = C3D_GetAttrInfo(); AttrInfo_Init(a); AttrInfo_AddLoader(a, 0, GPU_FLOAT, 3); AttrInfo_AddLoader(a, 1, GPU_FLOAT, 2); AttrInfo_AddLoader(a, 2, GPU_FLOAT, 1); }
    C3D_CullFace(GPU_CULL_NONE); C3D_DepthMap(true, -1.0f, 0.0f);
    for (eye = 0; eye < eyes; ++eye)
    {
        const int first = layer_max > layer_min ? 6 : 0;
        C3D_FrameBufAttrib(&target[eye], 240 * draw_x, 400 * draw_y, false); C3D_FrameBufColor(&target[eye], color_mem + eye * 240 * draw_x * 400 * draw_y, GPU_RB_RGBA8); C3D_FrameBufDepth(&target[eye], depth_mem, GPU_RB_DEPTH24_STENCIL8);
        C3D_FrameSplit(GX_CMDLIST_FLUSH); C3D_FrameBufClear(&target[eye], C3D_CLEAR_ALL, 0x000000FF, 0); C3D_SetFrameBuf(&target[eye]);
        if (scene.valid) DrawScene(eyes == 1 ? 0 : eye ? 1 : -1);
        if (scene.valid && tint[3] > 0)
        {
            const int x = scene.vx, y0 = (scene.vy * 6 + 2) / 5, y1 = ((scene.vy + scene.vh) * 6 + 2) / 5; View(240 - y1, 400 - (x + scene.vw), y1 - y0, scene.vw);
            SetBuffer(verts2d); SetMatrix(screen, 0, 0); C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR); C3D_AlphaTest(false, GPU_ALWAYS, 0); Blend(GPU_ONE);
            SetEnv(ENV_COLOR, 1, ((u32) (tint[3] * 255 + 0.5f) << 24) | ((u32) (tint[2] + 0.5f) << 16) | ((u32) (tint[1] + 0.5f) << 8) | (u32) (tint[0] + 0.5f)); C3D_DrawArrays(GPU_TRIANGLES, 0, 6);
        }
        View(0, 0, 240, 400); SetBuffer(verts2d); SetMatrix(screen, 0, 0); C3D_DepthTest(false, GPU_ALWAYS, GPU_WRITE_COLOR); C3D_AlphaTest(false, GPU_ALWAYS, 0); SetEnv(ENV_PLAIN, 1, 0);
        if (first) { Blend(GPU_ONE); C3D_TexBind(0, &layer_tex); C3D_DrawArrays(GPU_TRIANGLES, 6, 6); }
        if (nv2 > 6 + first) { Solid(); C3D_TexBind(0, &wipe_tex); C3D_DrawArrays(GPU_TRIANGLES, 6 + first, nv2 - 6 - first); }
    }
    C3D_FrameEnd(GX_CMDLIST_FLUSH);     // (0 would write back all of the linear memory, each picture: everything here did that for itself)
    in_flight = presented = true; shown_x = draw_x; shown_y = draw_y; flight_stereo = eyes == 2;
    if (!wiping) scene.valid = false;   // (the wipe draws the new view again and again)
    Perf_End();
    // With time to spare the picture is shown at once; otherwise the GPU draws while the game makes the next one. (Not back
    // and forth: that would be seen.)
    cpu_ms = last ? (float) ((svcGetSystemTick() - last - waited) / (SYSCLOCK_ARM11 / 1000.0)) : 0;
    if (cpu_ms + gpu_ms > 12.0f) overlap = 120; else if (overlap) overlap--;
    if (perf_bench || !overlap) Finish(); else sum_overlap++;
    last = svcGetSystemTick(); waited = 0;
}
#ifdef N3DS_TIMING
void GR_Report(void)
{
    if (!gpu_n) return;
    Perf_Log("    GPU: %.1f ms a picture (worst %.1f; the emulator does not model it); %lu corners, %lu draws, %lu polygons; textures %d, %lu K (%lu K video), %d dropped, making them %.0f ms; %d dots x 64 of the 2D layer; linear free %lu K\n",
        gpu_sum / gpu_n, gpu_worst, (unsigned long) sum_verts / gpu_n, (unsigned long) sum_batches / gpu_n, (unsigned long) sum_items / gpu_n, tex_count, (unsigned long) tex_bytes >> 10, (unsigned long) tex_vram >> 10,
        tex_lost, tex_ticks / (SYSCLOCK_ARM11 / 1000.0), layer_tiles / gpu_n, (unsigned long) linearSpaceFree() >> 10);
    Perf_Log("    pictures: %d of %d drawn while the game went on, %d with less anti-aliasing than chosen (%d), %d also without the enlarged detail\n", sum_overlap, gpu_n, sum_less, n3ds_antialias, sum_detail); sum_overlap = sum_less = sum_detail = 0;
    gpu_sum = gpu_worst = 0; gpu_n = 0; sum_verts = sum_batches = sum_items = 0; tex_ticks = 0; tex_lost = 0; layer_tiles = 0;
}
void GR_Shot(const char *name)
{
    int eye, x, y; u32 *p; char path[160]; static u8 row[1200]; u32 dim;
    if (!ready || !presented) return;
    Finish(); dim = GX_BUFFER_DIM(240 * shown_x, 400 * shown_y); if (!(p = linearAlloc(240 * 400 * 4))) { Perf_Log("picture %s: no memory\n", name); return; }
    for (eye = 0; eye <= flight_stereo; ++eye)
    {
        u8 h[54] = { 'B', 'M' }; const u32 set[][2] = { { 2, 54 + 288000 }, { 10, 54 }, { 14, 40 }, { 18, 400 }, { 22, 240 } }; FILE *f; int i;
        C3D_SyncDisplayTransfer((u32 *) target[eye].colorBuf, dim, p, dim, Shrink());
        GSPGPU_InvalidateDataCache(p, 240 * 400 * 4);
        M_snprintf(path, sizeof path, "%sperf-shots/%s%s.bmp", N3DS_DATA_DIR, name, eye ? "r" : ""); if (!(f = fopen(path, "wb"))) { Perf_Log("picture %s: no file\n", name); break; }
        for (i = 0; i < arrlen(set); ++i) memcpy(h + set[i][0], &set[i][1], 4);
        h[26] = 1; h[28] = 24; fwrite(h, 1, 54, f);
        for (y = 239; y >= 0; --y) { for (x = 0; x < 400; ++x) { const u32 c = p[x * 240 + 239 - y]; row[x * 3] = c >> 8; row[x * 3 + 1] = c >> 16; row[x * 3 + 2] = c >> 24; } fwrite(row, 1, 1200, f); }
        fclose(f);
    }
    linearFree(p);
}
#endif
void GR_Shutdown(void) { if (ready) { Finish(); C3D_Fini(); ready = false; failed = true; } }
#endif
