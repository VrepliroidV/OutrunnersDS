/* OutRunners DS - translates the virtual MD VDP state into the two DS 2D engines.
 *
 * Top screen  = MD lines   0..111 (player view + HUD)
 * Bottom      = MD lines 112..223 (CPU view + HUD)
 *
 * Race framing per screen (256x192, no stretching):
 *   lines   0..23   extra sky (plane B continued upwards); sprites too: the MD hides them under the
 *                   panel by sprite masking, so signs and tall scenery leave at the screen edge
 *   lines  24..111  the game's 88 view lines (cropped to 256 px)
 *   lines 112..167  near road synthesised with the affine BG3 (perspective continuation)
 *   lines 160..191  HUD re-laid out for 256 px (BG0), message box included
 * Menus put the view at line 50 and continue the background above/below it (real rows, repeating
 * wallpapers, hanging signs); full-screen scenes are one tall picture across the hinge.
 */
#include <stdlib.h>
#include <nds.h>
#include <string.h>
#include "md.h"
#include "render.h"
#include "cpu.h"

#define EXT_TOP   50         /* menus: DS line of the first view line */
#define EXT_TOP_R 24         /* race: view starts higher, so objects that leave the top of the MD view
                                (signs, tall scenery: the MD hides them under the panel) leave at the screen edge */
#define MASK_ZONE 24         /* MD lines hidden under a panel by sprite masking (88..111 / 200..223) */
#define VIEW_H    160
#define MAP_UP    24         /* end-of-race map: view this many lines higher than other menus */
#define CROP_X    32
#define SIMPLE_Y(s) ((s) ? 0 : 80)   /* full-screen scenes: one tall picture across the hinge */
static int simple_y[2] = {80, 0};    /* current first DS line of the 112 MD lines (animated after a split) */
static int simple_split;             /* the screen was split into two views (SEGA logo): centre each half */
/* the staff roll (after the final race, ORIGINAL): one full-screen scene on the MD: a sky that goes
   from dusk to night (colour 63 rewritten every 5 lines by the H-int, from a table the game darkens),
   stars and mountains in plane B, and from line 104 down the window plane in place of plane A (the
   desert, the road, the OutRunners sign) with the cars (sprites) driving on it; the names scroll up
   in plane A above the window. On the DS: the names roll on the top screen over the sky, the scene
   with the cars is on the bottom one (MD lines 32..223); the sky's colours are spread over both
   screens, dark at the top of the top screen down to the mountains. */
#define CR_L0 32                     /* first MD line on the bottom screen (the DS has 192 of the 224) */
static u8 credits_on;
static int cr_pal_line(int s, int d)          /* MD line whose colours a DS line of the staff roll shows */
{
    if (s && d + CR_L0 >= 104) return d + CR_L0 > 223 ? 223 : d + CR_L0;
    int y = s ? 192 + d : d;                  /* the sky over both screens: 264 lines for MD lines 4..103 */
    return 4 + y * 100 / 264;
}
/* the window plane on the bottom screen: mirrored into MAP_P (BG3), tiles from plane B's pool */
static u16 cw_md[32 * 32], cw_sl[32 * 32];
static u8 cw_on, cw_pub[2][2];
static u8 bhi_cur[2], bhi_pub[2][2];   /* plane B (on screen) all high priority: above the low sprites, as on the MD */
/* plane B with both high and low tiles on screen and plane A with nothing there (the name entry after a
   record: the card is high, the road low, the letters going round behind the card are low sprites):
   BG1, plane A's high layer, shows plane B's high tiles instead (a copy of its map), above the low
   sprites; BG2 shows all of plane B under them */
static u8 bsplit_cur[2], bsplit_pub[2][2];
static u16 bsplit_map[2][4096];
static void bsplit_sync(int s);
static int anim_pending;             /* a framing animation is running: rebuild every frame */
static u8 vtop_pub[2][2];            /* [buffer][screen] DS line of the first MD line of the view */
static int view_top(int s);

/* VRAM layout inside each engine's BG area */
#define MAP_A     0x0000
#define MAP_B     0x2000
#define MAP_N     0x4000
#define MAP_H     0x6000
#define MAP_P     0x6800     /* car profile picture layer (32x32, 4bpp, tiles from TIL_N) */
#define TIL_A     0x8000
#define TIL_B     0x10000
#define TIL_N     0x18000

typedef struct {
    u16 bg1h, bg1v, bg2h, bg2v, bg3h, bg3v;
    u16 bg2pa, bg2pb, bg2pc, bg2pd; s32 bg2x, bg2y;
    u16 bg3pa, bg3pb, bg3pc, bg3pd; s32 bg3x, bg3y;
} line_regs_t;   /* mirrors 0x04000014..0x0400003F */

typedef struct {
    line_regs_t tab[193];
    u16 oam[128 * 4];
    int nobj;
} screen_t;

static screen_t scrbuf[2][2];    /* [buffer][screen], prepared after each MD frame */
static int wb = 0;               /* buffer being written by render_frame */
static volatile int ready = -1;  /* buffer waiting for the next vblank */
static volatile int live_b = 1;  /* buffer on screen (its sprite tiles are being displayed) */
#define scr (scrbuf[wb])
static ALIGN(4) u8 conv[2048][32];  /* MD tiles converted to DS 4bpp */
enum { MODE_SIMPLE = 0, MODE_RACE = 1, MODE_MENU = 2 };
static int screen_mode[2], screen_mode_prev[2];
static int mode_pub[2][2];
/* per-line palettes: rows of 64 DS colours per DS line; entries lo..hi are streamed by HBlank DMA */
static u16 lut_md2ds[512];
static u16 pal_start[64];                     /* DS colours at the start of the frame (entry 0 = backdrop) */
static ALIGN(32) u16 pal_rows[3][2][193 * 64];/* [pal buffer][screen] packed rows lo..hi, row 0 included */
static int pal_buf_of[2] = {0, 1};            /* palette buffer used by scrbuf[b] */
static volatile int pal_live = 2;             /* palette buffer the HBlank DMA is reading */
static u16 pal_line0[2][2][64], obj_pal[2][2][64], hud_bg[2][2];
static int pal_lo[2][2], pal_hi[2][2];
static u16 fill_top[2], fill_bot[2];          /* menu framing: colours above/below the view (DS format) */
static u8 ext_top[2], ext_bot[2];             /* menu framing: number of lines above/below the view that show plane B */
static u8 ext_il[2] = {87, 87};               /* last view line of the screen (the bottom view can end on the panel) */
static u8 win_out_pub[2][2];
static u8 blank_pub[2], blank_cur;            /* the game switched the display off for most of the frame */
int crop_cur[2] = {CROP_X, CROP_X};
   /* horizontal crop of each screen (menus follow their text) */
static s16 map_sign_x0[2] = {999, 999}, map_sign_x1[2] = {-999, -999}, map_sign_y0[2], map_sign_y1[2];   /* end-of-race map: EAST / WEST sign (MD) */
static int menu_vt[2] = {EXT_TOP, EXT_TOP};   /* DS line of the first view line in menus */
static int menu_ptop[2];                      /* MD line whose palette the lines above the view use */
static u16 ext_bdcol[2];                      /* backdrop for the extension lines (0x8000 | DS colour), 0 = as the view */
/* title attract, car profile (photo + spec sheet side by side in 320 px): photo centred in the view
   band, the sheet moved above it, the animated checker filling the rest of the screen */
#define PROF_VT 56                            /* view band DS 56..143 (just above the message box) */
#define PROF_CX (-24)                         /* photo (MD x 16..191) centred */
#define PROF_SX 128                           /* the sheet: DS x = MD x - 128 (MD 200..311 -> DS 72..183) */
#define PROF_X0 192                           /* MD x where the sheet side starts */
static u8 prof_on[2];
static s8 prof_map[2][88];                    /* view line -> DS line of the moved sheet (-1: not shown) */
static s16 prof_src[2][193];                  /* DS line -> MD line for its palette (-1: default) */
typedef struct { u8 x0a, x0b, y0a, y0b, x1a, x1b, y1a, y1b, in0, in1, out, on; } winset_t;
static winset_t win_pub[2][2];                /* [buffer][screen] custom windows (on = 1) */

/* per-line MD state reconstructed from the H-int chain */
u16 line_vsa[224], line_vsb[224];      /* (global: read from memory dumps when debugging) */
static int hint_mode;                         /* 0 none, 1 race chain, 2 menu handler */
extern volatile uint32_t dbg_stats[16];
volatile uint32_t rprof[12];
volatile uint32_t render_why;
volatile int32_t dbg_near[2][24];
volatile int32_t dbg_menu[2][16];
volatile int32_t dbg_sky[2][24];   /* profiling: which inputs triggered the last rebuild */   /* profiling: accumulated timer ticks per renderer stage, [11] = rebuilds */
#define PROF_T() cpuGetTiming()

/* tile pools (shared by both engines), incremental with reference counts */
typedef struct {
    u16 md2ds[2048]; u16 ds2md[1024]; u16 ref[1024]; int rr;
    u16 shadow[64 * 64]; u16 dsent[64 * 64]; u8 valid; u32 base;
    u16 freed[1024];                    /* map_epoch when the slot lost its last user */
    u32 tilebase, mapoff;
    u8 rowchanged[64];
    u8 blk[256];                        /* 32-byte blocks of the MD map written since the last update */
} plane_t;
static plane_t PA, PB;
/* outside the race the engines run all-text layers: BG1 = plane A high-priority tiles,
   BG3 = plane A normal tiles (so sprites can sit between them, as on the MD). In the race BG3 is
   the rotation layer for the road near the camera and BG1 shows all of plane A. */
static u8 eng_txt[2];
static void init_near_map_eng(int e);
/* Map writes wait for the vblank that brings the scroll they go with. Written at once, a redrawn
   map (the end-of-race map moves all its columns every 8 px) showed with the old scroll for the
   rest of that frame: 8 px off, a shake. Tile pictures are not held; a tile slot freed while
   the old map is still on screen is not given to another tile before that vblank. */
#define MQ_MAX 32768
static u32 mq[MQ_MAX]; static int mq_n;
static volatile u16 map_epoch = 1;
static void mq_flush(void)
{
    u16 *b0 = (u16 *)BG_GFX, *b1 = (u16 *)BG_GFX_SUB;
    for (int i = 0; i < mq_n; i++) { u32 w = mq[i]; ((w >> 31) ? b1 : b0)[(w >> 16) & 0x7FFF] = (u16)w; }
    mq_n = 0;
}
static inline void mapw(int e, u32 off, u16 v)
{
    if (mq_n >= MQ_MAX) mq_flush();          /* a whole new screen: no scroll to keep in step */
    mq[mq_n++] = ((u32)e << 31) | ((off >> 1) << 16) | v;
}
static u8 bsplit_on[2];
static inline void planeA_put(int mi, u16 out, u16 mdent)
{
    for (int e = 0; e < 2; e++) {
        if (!eng_txt[e]) { mapw(e, MAP_A + mi * 2, out); continue; }
        int hi = mdent & 0x8000;
        if (!bsplit_on[e]) mapw(e, MAP_A + mi * 2, hi ? out : 0);   /* (BG1 showing plane B's high tiles: put back when it ends) */
        mapw(e, MAP_N + mi * 2, hi ? 0 : out);
    }
}
static u8 rowempty_b[64], rowempty_a[64];
static u8 rowsolid_b[512];     /* plane B pixel row of (nearly) a single colour */
static u8 rowsolid_stale[512], rowemptyb_stale[64];
static u32 bbase_cur;
static int transp_row_a = 8;
static int race_mode[2];
static u8 near_src[2048 / 8];      /* MD tiles used by the near-road texture rows */
static int near_dirty = 1;
static u8 mp_up[2], mp_on[2];           /* car picture in this engine's TIL_N / shown: car + 1 (see below) */
static u8 nf_on[2], nf_pub[2][2];       /* the name entry's scene beyond the view in this engine's TIL_N / MAP_P (see nf_update) */

static inline u16 rd16(const u8 *p) { return (u16)((p[0] << 8) | p[1]); }
static int plane_pixel(u32 base, int x, int row);
static inline u16 ram16(u32 a) { a &= 0xFFFF; return (u16)((md.ram[a] << 8) | md.ram[a + 1]); }

static u8 tempty[2048];                 /* MD tile has no pixels (updated with every tile conversion) */
#ifndef NO_SPECKS
/* The ORIGINAL mode's invitation: the road's last tile row (and the strip under the card) ends in
   purple specks (colour 12 over the road's grey, colour 5). On the MD that row is the CPU half's
   last, above the HUD; the DS shows the road going on below it, the specks a stripe across it.
   Those tiles (known by their pixels, wherever the game puts them) are drawn with grey there. */
static const u32 speck_tiles[] = {
    0x4f8721e3, 0xd1817367, 0x2efc251b, 0x167dd601, 0xcff6aa66, 0xa25f5d03, 0x87676741,
    0xc21baf8f, 0xe01fd205, 0x947591af, 0x2eafd3a8, 0xd9fac7d8, 0x378324b8 };
#endif
static void convert_tile(int t)
{
    const u8 *s = &md.vdp.vram[t * 32];
    u8 *d = conv[t], any = 0;
    for (int i = 0; i < 32; i++) { u8 b = s[i]; any |= b; d[i] = (u8)((b >> 4) | (b << 4)); }
    tempty[t] = !any;
#ifndef NO_SPECKS
    u32 r0 = (u32)s[0] << 24 | (u32)s[1] << 16 | (u32)s[2] << 8 | s[3];
    if (r0 != 0x55555555u && r0 != 0x44444444u) return;  /* (their first line: all grey or all orange) */
    u32 h = 0x811C9DC5u;
    for (int i = 0; i < 32; i++) h = (h ^ s[i]) * 16777619u;
    for (unsigned k = 0; k < sizeof(speck_tiles) / sizeof(speck_tiles[0]); k++)
        if (h == speck_tiles[k]) {
            for (int i = 0; i < 32; i++) {
                u8 b = d[i];
                if ((b & 15) == 12) b = (u8)((b & 0xF0) | 5);
                if ((b >> 4) == 12) b = (u8)((b & 0x0F) | 0x50);
                d[i] = b;
            }
            break;
        }
#endif
}

static void copy_slot(u32 tilebase, int slot, int mdtile)
{
    u32 off = tilebase + slot * 32;
    memcpy((u8 *)BG_GFX + off, conv[mdtile], 32);
    memcpy((u8 *)BG_GFX_SUB + off, conv[mdtile], 32);
}

static inline int md_tile_empty(int t) { return tempty[t & 2047]; }

static void plane_reset(plane_t *p, u32 tilebase, u32 mapoff)
{
    memset(p->md2ds, 0xFF, sizeof(p->md2ds)); memset(p->ds2md, 0xFF, sizeof(p->ds2md));
    memset(p->ref, 0, sizeof(p->ref)); memset(p->freed, 0, sizeof(p->freed)); p->rr = 1; p->valid = 0;
    p->tilebase = tilebase; p->mapoff = mapoff;
}

static inline int map_index(int ty, int tx)
{
    int blk = (ty >= 32 ? 2 : 0) + (tx >= 32 ? 1 : 0);
    return blk * 1024 + (ty & 31) * 32 + (tx & 31);
}

static void slot_unref(plane_t *p, int s)
{
    if (s && p->ref[s] && --p->ref[s] == 0) p->freed[s] = map_epoch;   /* keep mapping cached; slot reusable */
}

static int slot_get(plane_t *p, int t)
{
    int s = p->md2ds[t];
    if (s != 0xFFFF && p->ds2md[s] == t) { p->ref[s]++; return s; }
    for (int i = 0; i < 2046; i++) {          /* first round: not slots the map on screen may still show */
        int c = p->rr; p->rr = p->rr >= 1023 ? 1 : p->rr + 1;
        if (p->ref[c] == 0 && (i >= 1023 || p->freed[c] != map_epoch)) {
            int old = p->ds2md[c];
            if (old != 0xFFFF && p->md2ds[old] == c) p->md2ds[old] = 0xFFFF;
            p->ds2md[c] = (u16)t; p->md2ds[t] = (u16)c; p->ref[c] = 1;
            copy_slot(p->tilebase, c, t);
            return c;
        }
    }
    return 0;
}

/* compare the MD map with our shadow and update only changed entries */
static int update_plane(plane_t *p, u32 base)
{
    const u8 *v = md.vdp.vram;
    int changed = 0;
    if (!p->valid || p->base != base) {
        memset(p->blk, 1, sizeof(p->blk));
        for (int i = 0; i < 4096; i++) { slot_unref(p, p->dsent[i] & 0x3FF); }
        p->valid = 1; p->base = base;
        memset(p->shadow, 0xFF, sizeof(p->shadow));
        for (int i = 0; i < 4096; i++) p->shadow[i] = (u16)~rd16(&v[base + i * 2]);
    }
    memset(p->rowchanged, 0, 64);
    for (int i = 0; i < 4096; i++) {
        if (!p->blk[i >> 4]) { i |= 15; continue; }
        u16 e = rd16(&v[base + i * 2]);
        if (e == p->shadow[i]) continue;
        p->shadow[i] = e;
        slot_unref(p, p->dsent[i] & 0x3FF);
        int sl = slot_get(p, e & 0x7FF);
        u16 out = (u16)(sl | ((e & 0x0800) ? 0x0400 : 0) | ((e & 0x1000) ? 0x0800 : 0) | (((e >> 13) & 3) << 12));
        p->dsent[i] = out;
        int ty = i >> 6, tx = i & 63, mi = map_index(ty, tx);
        if (p == &PA) planeA_put(mi, out, e); else { mapw(0, p->mapoff + mi * 2, out); mapw(1, p->mapoff + mi * 2, out); }
        p->rowchanged[ty] = 1; changed = 1;
    }
    memset(p->blk, 0, sizeof(p->blk));
    return changed;
}

/* ---- near-road texture: bottom pixel row of each road variant in plane A ---- */
static int planeA_pixel(int x, int row)
{
    const u8 *v = md.vdp.vram;
    u32 base = (md.vdp.reg[2] & 0x38) << 10;
    u16 e = rd16(&v[base + ((row >> 3) * 64 + (x >> 3)) * 2]);
    int t = e & 0x7FF, py = row & 7, px = x & 7;
    if (e & 0x1000) py = 7 - py;
    if (e & 0x0800) px = 7 - px;
    u8 b = v[t * 32 + py * 4 + (px >> 1)];
    int c = (px & 1) ? (b & 15) : (b >> 4);
    return c ? (((e >> 13) & 3) * 16 + c) : 0;
}

static void build_near_texture(void)
{
    /* tile 0 transparent; variant v uses tiles 1+v*64 .. 64+v*64 (8bpp, 64 bytes each) */
    static ALIGN(4) u8 tile8[64];
    const u8 *vr = md.vdp.vram;
    u32 abase = (md.vdp.reg[2] & 0x38) << 10;
    memset(near_src, 0, sizeof(near_src));
    for (int e = 0; e < 2; e++) if (!mp_on[e] && !nf_on[e]) mp_up[e] = 0;   /* (shares its tiles with the car pictures and the name entry's scene: not while one is shown) */
    for (int v = 0; v < 4; v++)
        for (int tx = 0; tx < 64; tx++) {
            int t = rd16(&vr[abase + (((256 + v * 64 + 63) >> 3) * 64 + tx) * 2]) & 0x7FF;
            near_src[t >> 3] |= 1 << (t & 7);
        }
    for (int v = 0; v < 4; v++) {
        int row = 256 + v * 64 + 63;
        for (int tx = 0; tx < 64; tx++) {
            for (int px = 0; px < 8; px++) {
                u8 c = (u8)planeA_pixel(tx * 8 + px, row);
                for (int py = 0; py < 8; py++) tile8[py * 8 + px] = c;
            }
            u32 off = TIL_N + (1 + v * 64 + tx) * 64;
            if (!mp_on[0] && !nf_on[0]) memcpy((u8 *)BG_GFX + off, tile8, 64);
            if (!mp_on[1] && !nf_on[1]) memcpy((u8 *)BG_GFX_SUB + off, tile8, 64);
        }
    }
}

static void init_near_map_eng(int e)
{
    /* 512x512 ext-rot map (64x64 u16): rows 0..3 = variants, row 4 = solid sky tile, rest transparent */
    u16 *m = (u16 *)((u8 *)(e ? BG_GFX_SUB : BG_GFX) + MAP_N);
    for (int ty = 0; ty < 64; ty++)
        for (int tx = 0; tx < 64; tx++)
            m[ty * 64 + tx] = ty < 4 ? (u16)(1 + ty * 64 + tx) : ty == 4 ? 257 : 0;
}
static void init_near_map(void)
{
    init_near_map_eng(0); init_near_map_eng(1);
    memset((u8 *)BG_GFX + TIL_N, 0, 64);
    memset((u8 *)BG_GFX_SUB + TIL_N, 0, 64);
    BG_PALETTE[255] = 0; BG_PALETTE_SUB[255] = 0;
}

/* switch an engine between the race layout (rotation BG3) and the all-text layout */
static void set_engine_txt(int e, int txt)
{
    if (eng_txt[e] == txt) return;
    mq_flush();                               /* the layers change now: the whole map is rewritten below */
    eng_txt[e] = (u8)txt;
    vu16 *cnt = e ? (vu16 *)0x04001008 : (vu16 *)0x04000008;
    u16 *ma = (u16 *)((u8 *)(e ? BG_GFX_SUB : BG_GFX) + MAP_A);
    u16 *ml = (u16 *)((u8 *)(e ? BG_GFX_SUB : BG_GFX) + MAP_N);
    if (txt) {
        for (int i = 0; i < 4096; i++) {
            int mi = map_index(i >> 6, i & 63), hi = PA.shadow[i] & 0x8000;
            u16 out = PA.dsent[i];
            ma[mi] = hi ? out : 0; ml[mi] = hi ? 0 : out;
        }
        cnt[1] = BG_PRIORITY(1) | BG_64x64 | BG_COLOR_16 | BG_MAP_BASE(MAP_A / 0x800) | BG_TILE_BASE(TIL_A / 0x4000);
        cnt[3] = BG_PRIORITY(2) | BG_64x64 | BG_COLOR_16 | BG_MAP_BASE(MAP_N / 0x800) | BG_TILE_BASE(TIL_A / 0x4000);
        if (e) REG_DISPCNT_SUB = (REG_DISPCNT_SUB & ~7u) | 0; else REG_DISPCNT = (REG_DISPCNT & ~7u) | 0;
    } else {
        for (int i = 0; i < 4096; i++) ma[map_index(i >> 6, i & 63)] = PA.dsent[i];
        init_near_map_eng(e);
        cnt[1] = BG_PRIORITY(2) | BG_64x64 | BG_COLOR_16 | BG_MAP_BASE(MAP_A / 0x800) | BG_TILE_BASE(TIL_A / 0x4000);
        cnt[3] = BG_PRIORITY(2) | BG_RS_64x64 | BG_MAP_BASE(MAP_N / 0x800) | BG_TILE_BASE(TIL_N / 0x4000) | BG_WRAP_ON;
        if (e) REG_DISPCNT_SUB = (REG_DISPCNT_SUB & ~7u) | 3; else REG_DISPCNT = (REG_DISPCNT & ~7u) | 3;
    }
}

/* ---- H-int simulation: per-line VSRAM + CRAM writes ----
 * The port runs with H-int off, so at render time the game's per-line H-int structures still hold
 * their start-of-frame state. Two forms exist:
 *   race:  FFC800 = jmp, FFC802 -> chain of blocks in RAM (block n shows from line n: the first
 *          block runs in the last vblank line; checked against GPGX's per-line VSRAM writes)
 *   menus: self-modifying handler at FFC800; per line one CRAM write (command table + colour
 *          table) and one VSRAM long write (scroll table); entry k shows from line k. */
typedef struct { u8 line, kind, idx; u16 val, ds; } hw_t;   /* kind 0 CRAM, 1 VSRAM; ds = DS colour */
static hw_t hw[1024];
static int nhw;
#ifdef DBG_PALW
volatile u32 dbg_palw[66];
#endif
static int hw_inc = -1;                       /* auto-increment set by the handler itself (-1: the register's) */
static void hw_push(int line, int code, u32 *addr, u16 d)
{
    int inc = hw_inc >= 0 ? hw_inc : md.vdp.reg[15];
    if (line < 0 || line > 223 || nhw >= 1024) { *addr += inc; return; }
    int c = code & 0x0F;
    if (c == 3) { hw[nhw].line = (u8)line; hw[nhw].kind = 0; hw[nhw].idx = (u8)((*addr >> 1) & 0x3F); hw[nhw].val = d & 0x0EEE; nhw++; }
    else if (c == 5) { hw[nhw].line = (u8)line; hw[nhw].kind = 1; hw[nhw].idx = (u8)((*addr >> 1) & 0x3F); hw[nhw].val = d; nhw++; }
    *addr += inc;
}
static inline void vdp_cmd(u32 c, int *code, u32 *addr)
{
    *code = (int)(((c >> 30) & 3) | ((c >> 2) & 0x3C));
    *addr = ((c >> 16) & 0x3FFF) | ((c & 3) << 14);
}

static int race_chain_sim(void)
{
    if (ram16(0xFFC800) != 0x4EF8) return 0;
    u16 st = ram16(0xFFC802); if (st < 0xC804 || st >= 0xE834) return 0;
    u32 pc = st; int code = 0; u32 addr = 0;
    /* block n runs at the n-th H-int: every reg10 + 1 lines, the first after line reg10 (the race
       has an H-int every line; the staff roll's sky, one every 5) */
    int step = md.vdp.reg[10] + 1, stop = 0;
    hw_inc = md.vdp.reg[15];
    for (int n = 0; n < 224 && pc != 0xE834 && !stop; n++) {
        int line = n * step + step - 1;
        if (line > 223) break;
        u32 p = 0xFF0000 | pc; int guard = 0;
        u32 next = 0xE834;
        while (guard++ < 16) {
            u16 op = ram16(p);
            if (op == 0x4E73) break;                         /* rte */
            if (op == 0x2D7C) {                              /* move.l #imm,4(a6) */
                u32 c = ((u32)ram16(p + 2) << 16) | ram16(p + 4);
                if ((c >> 30) == 2) {                        /* two register writes */
                    for (int k = 0; k < 2; k++) {
                        u16 r = k ? (u16)c : (u16)(c >> 16);
                        if ((r & 0xFF00) == 0x8F00) hw_inc = r & 0xFF;
                        if ((r & 0xFF00) == 0x8000 && !(r & 0x10)) stop = 1;   /* H-int off */
                    }
                } else vdp_cmd(c, &code, &addr);
                p += 8; continue;
            }
            if (op == 0x3D7C && (ram16(p + 2) & 0xC000) == 0x8000 && ram16(p + 4) == 4) {   /* move.w #reg,4(a6) */
                u16 r = ram16(p + 2);
                if ((r & 0xFF00) == 0x8F00) hw_inc = r & 0xFF;
                if ((r & 0xFF00) == 0x8000 && !(r & 0x10)) stop = 1;
                p += 6; continue;
            }
            if (op == 0x2CB8 || op == 0x3CB8) {              /* move.x $xxxx.w,(a6) */
                u32 src = 0xFF0000 | ram16(p + 2);
                int n = op == 0x2CB8 ? 2 : 1;
                for (int k = 0; k < n; k++) hw_push(line, code, &addr, ram16(src + k * 2));
                p += 4; continue;
            }
            if (op == 0x31FC) { next = ram16(p + 2); p += 6; continue; }
            hw_inc = -1; return 1;                           /* unknown: stop */
        }
        pc = next;
    }
    hw_inc = -1;
    return 1;
}

/* cheap change detector for the H-int handler inputs: its code plus the RAM tables its pointers walk */
static u32 handler_sum(void)
{
    u16 code[40]; u8 inc[40];
    u32 sum = 0x811C9DC5u ^ md.vdp.reg[0] ^ ((u32)md.vdp.reg[10] << 8);
    for (int i = 0; i < 40; i++) { code[i] = ram16(0xFFC800 + i * 2); inc[i] = 0; sum = (sum ^ code[i]) * 16777619u; }
    int pc = 0;
    while (pc < 38) {                                        /* per-line increments of the operands */
        u16 op = code[pc];
        if (op == 0x2D7C) pc += 4;
        else if (op == 0x3CB8 || op == 0x2CB8 || op == 0x6600) pc += 2;
        else if ((op & 0xF1FF) == 0x5078) {
            u16 x = code[pc + 1]; int q = (op >> 9) & 7; if (!q) q = 8;
            if (x >= 0xC800 && x < 0xC800 + 80) inc[(x - 0xC800) >> 1] += (u8)q;
            pc += 2;
        } else if (op == 0x31F8 || op == 0x3D7C) pc += 3;
        else if ((op & 0xFF00) == 0x6600 || op == 0x4E73) pc += 1;
        else break;
    }
    int nl = 224 / (md.vdp.reg[10] + 1) + 1;
    for (int i = 0; i < 38; i++) {                           /* walk each table the handler reads */
        u16 op = code[i];
        if (op != 0x3CB8 && op != 0x2CB8 && op != 0x31F8) continue;
        u16 t = code[i + 1];
        if (t >= 0xC800 && t < 0xC800 + 80) continue;
        int st = inc[i + 1], n = st ? nl : 1, w = op == 0x2CB8 ? 4 : 2;
        if ((u32)t + (u32)n * st + 4 <= 0x10000) {         /* table inside RAM: walk it directly */
            const u8 *q = md.ram + t;
            if (w == 2) for (int k = 0; k < n; k++, q += st) sum = (sum ^ (q[0] | (q[1] << 8))) * 16777619u;
            else for (int k = 0; k < n; k++, q += st) sum = (sum ^ (q[0] | (q[1] << 8) | (q[2] << 16) | ((u32)q[3] << 24))) * 16777619u;
        } else
            for (int k = 0; k < n; k++) for (int j = 0; j < w; j += 2) sum = (sum ^ ram16(0xFF0000 | (u16)(t + k * st + j))) * 16777619u;
    }
    return sum;
}

static u32 pal_inputs_sum = 0xFFFFFFFFu;
static inline u16 c2ds(u16 c) { return lut_md2ds[((c >> 1) & 7) | ((c >> 2) & 0x38) | ((c >> 3) & 0x1C0)]; }

static int menu_handler_present(void)
{
    return ram16(0xFFC800) == 0x2D7C && ram16(0xFFC808) == 0x3CB8 && ram16(0xFFC80C) == 0x2D7C &&
           ram16(0xFFC814) == 0x2CB8 && ram16(0xFFC818) == 0x5878 && ram16(0xFFC81C) == 0x5478 &&
           ram16(0xFFC820) == 0x5478 && ram16(0xFFC824) == 0x31F8 && ram16(0xFFC82A) == 0x4E73 &&
           (md.vdp.reg[0] & 0x10);
}
static void menu_sim(void)
{
    u16 c1lo = ram16(0xFFC804);
    u32 c2 = ((u32)ram16(0xFFC80E) << 16) | ram16(0xFFC810);
    u16 hi = ram16(0xFFC802), colp = ram16(0xFFC80A), vsp = ram16(0xFFC816), tabp = ram16(0xFFC826);
    int step = md.vdp.reg[10] + 1;
    for (int k = 0; k * step < 224; k++) {
        int line = k * step, code; u32 addr;
        vdp_cmd(((u32)hi << 16) | c1lo, &code, &addr);
        hw_push(line, code, &addr, ram16(0xFF0000 | colp));
        vdp_cmd(c2, &code, &addr);
        hw_push(line, code, &addr, ram16(0xFF0000 | vsp));
        hw_push(line, code, &addr, ram16(0xFF0000 | (u16)(vsp + 2)));
        vsp += 4; tabp += 2; colp += 2; hi = ram16(0xFF0000 | tabp);
    }
}

/* intro: handler that only streams VSRAM A/B per line from a table and turns H-int off at its end
     move.l #$40000010,4(a6) / move.l $xxxx.w,(a6) / addq.w #4,$c80a.w / bne rte / move.w #$8004,4(a6) / rte */
static int vs_handler_present(void)
{
    return ram16(0xFFC800) == 0x2D7C && ram16(0xFFC808) == 0x2CB8 && ram16(0xFFC80C) == 0x5878 &&
           ram16(0xFFC80E) == 0xC80A && ram16(0xFFC810) == 0x6600 && ram16(0xFFC81A) == 0x4E73 &&
           (md.vdp.reg[0] & 0x10);
}
static void vs_sim(void)
{
    int code; u32 addr0;
    vdp_cmd(((u32)ram16(0xFFC802) << 16) | ram16(0xFFC804), &code, &addr0);
    u16 p = ram16(0xFFC80A);
    int step = md.vdp.reg[10] + 1;
    for (int k = 0; k * step < 224; k++) {
        u32 addr = addr0;
        hw_push(k * step, code, &addr, ram16(0xFF0000 | p));
        hw_push(k * step, code, &addr, ram16(0xFF0000 | (u16)(p + 2)));
        p += 4;
        if (p == 0) break;                                   /* table end: the handler disables H-int */
    }
}

/* menus, intro and the end-of-race map: a short self-modifying H-int handler at FFC800 that per
   line writes VDP commands/data from RAM tables and bumps its own operands. It is interpreted on a
   copy of its code, line by line (entry k shows from line k * (reg10 + 1)). Forms seen:
     move.l #cmd,4(a6) / move.w $t.w,(a6) / move.l $t.w,(a6) / addq.w #n,$x.w / move.w $s.w,$d.w /
     bne / move.w #$80xx,4(a6) (H-int off: last line) / rte
   Returns 0 when the handler is unknown, else 2 (palette writes) or 3 (scroll writes only). */
static int handler_run(int push, u32 *csum)
{
    if (!(md.vdp.reg[0] & 0x10) || ram16(0xFFC800) != 0x2D7C) return 0;
    u16 code[40];
    for (int i = 0; i < 40; i++) code[i] = ram16(0xFFC800 + i * 2);
    int step = md.vdp.reg[10] + 1, vcode = 0, z = 0, cram = 0, n = 0;
    u32 vaddr = 0, sum = csum ? *csum : 0;
    for (int k = 0; k * step < 224; k++) {
        int line = k * step, pc = 0, stop = 0, guard = 0;
        for (;;) {
            if (pc < 0 || pc > 36 || guard++ > 24) return 0;
            u16 op = code[pc];
            if (op == 0x4E73) break;                                         /* rte */
            if (op == 0x2D7C) {                                              /* move.l #cmd,4(a6) */
                if (code[pc + 3] != 0x0004) return 0;
                vdp_cmd(((u32)code[pc + 1] << 16) | code[pc + 2], &vcode, &vaddr); pc += 4; continue;
            }
            if (op == 0x3CB8 || op == 0x2CB8) {                              /* move.x $t.w,(a6) */
                u16 t = code[pc + 1];
                for (int w = 0; w < (op == 0x2CB8 ? 2 : 1); w++) {
                    u16 dv = ram16(0xFF0000 | (u16)(t + w * 2));
                    if ((vcode & 0x0F) == 3) cram = 1;
                    if (push) hw_push(line, vcode, &vaddr, dv); else vaddr += md.vdp.reg[15];
                    sum = (sum ^ (dv | ((u32)line << 16) | ((u32)vcode << 24))) * 16777619u; n++;
                }
                pc += 2; continue;
            }
            if ((op & 0xF1FF) == 0x5078) {                                   /* addq.w #n,$x.w */
                u16 x = code[pc + 1]; int q = (op >> 9) & 7; if (!q) q = 8;
                if (x < 0xC800 || x >= 0xC800 + 80) return 0;
                code[(x - 0xC800) >> 1] += (u16)q; z = code[(x - 0xC800) >> 1] == 0; pc += 2; continue;
            }
            if (op == 0x31F8) {                                              /* move.w $s.w,$d.w */
                u16 sa = code[pc + 1], da = code[pc + 2];
                u16 v = (sa >= 0xC800 && sa < 0xC800 + 80) ? code[(sa - 0xC800) >> 1] : ram16(0xFF0000 | sa);
                if (da < 0xC800 || da >= 0xC800 + 80) return 0;
                code[(da - 0xC800) >> 1] = v; z = v == 0; pc += 3; continue;
            }
            if (op == 0x6600) { pc = z ? pc + 2 : pc + 1 + ((s16)code[pc + 1] >> 1); continue; }   /* bne.w */
            if ((op & 0xFF00) == 0x6600) { pc = z ? pc + 1 : pc + 1 + ((s8)(op & 0xFF) >> 1); continue; }
            if (op == 0x3D7C) {                                              /* move.w #imm,4(a6) */
                u16 imm = code[pc + 1];
                if (code[pc + 2] != 0x0004) return 0;
                if ((imm & 0xFF00) == 0x8000 && !(imm & 0x10)) stop = 1;    /* H-int off after this line */
                pc += 3; continue;
            }
            return 0;
        }
        if (stop) break;
    }
    if (csum) *csum = sum ^ (u32)n;
    return cram ? 2 : 3;
}

static u8 hint_generic;                       /* the frame's H-int went through the generic interpreter (map) */
static int pal_j, pal_line;                   /* (palette seek state, see pal_seek) */
/* The end-of-race map writes its palette one entry per line from a colour table, some entries
   several times a frame (the backdrop on every few lines, the views' colours above and below the
   panel). While it fades, the game rewrites that table from the top: the DS reads it once per
   frame and can catch it half done, the first lines at the new step, the rest at the old one (on
   the MD each line takes it as it is then, and the whole frame shows one step): a band of the old
   colours and the first line's colour (black) across the screen for a frame. A write that kept its
   value while the same entry's writes higher up took a new one is given the new one too (the
   value it had then, mapped as the others were), as the next frame's table will have it. */
static u32 hwp[256]; static int nhwp; static u32 hwp_frame = 0x80000000u;   /* last frame's CRAM writes: line | entry << 8 | value << 16 */
static void hw_complete(void)
{
    /* each write's value last frame (same line, same entry) goes in .ds for now (set properly after) */
    int k = 0;
    for (int j = 0; j < nhw; j++) {
        hw[j].ds = 0xFFFF;
        if (hw[j].kind) continue;
        while (k < nhwp && (int)(hwp[k] & 255) < hw[j].line) k++;
        for (int q = k; q < nhwp && (int)(hwp[q] & 255) == hw[j].line; q++)
            if (((hwp[q] >> 8) & 255) == hw[j].idx) { hw[j].ds = (u16)(hwp[q] >> 16); break; }
    }
    for (int i = 0; i < 64; i++) {
        u16 from[8], to[8]; int nm = 0, lastc = -1, firstu = 999, bad = 0;
        for (int j = 0; j < nhw; j++) {
            if (hw[j].kind || hw[j].idx != i || hw[j].ds == 0xFFFF) continue;
            if (hw[j].val != hw[j].ds) {
                int m = 0; while (m < nm && from[m] != hw[j].ds) m++;
                if (m < nm) { if (to[m] != hw[j].val) bad = 1; }
                else if (nm < 8) { from[nm] = hw[j].ds; to[nm] = hw[j].val; nm++; } else bad = 1;
                lastc = hw[j].line;
            }
        }
        if (!nm || bad) continue;
        for (int j = 0; j < nhw; j++)
            if (!hw[j].kind && hw[j].idx == i && hw[j].ds != 0xFFFF && hw[j].val == hw[j].ds)
                for (int m = 0; m < nm; m++) if (from[m] == hw[j].ds) { if (hw[j].line < firstu) firstu = hw[j].line; break; }
        if (firstu == 999 || firstu <= lastc) continue;   /* (not a rewrite from the top) */
        for (int j = 0; j < nhw; j++)
            if (!hw[j].kind && hw[j].idx == i && hw[j].ds != 0xFFFF && hw[j].val == hw[j].ds)
                for (int m = 0; m < nm; m++) if (from[m] == hw[j].ds) { hw[j].val = to[m]; break; }
    }
}
static void hint_sim(void)
{
    nhw = 0; hint_generic = 0; pal_line = -1;
    hint_mode = 0;
    if (race_chain_sim()) hint_mode = 1;
    else if (menu_handler_present()) { menu_sim(); hint_mode = 2; }     /* the two common forms: fast paths */
    else if (vs_handler_present()) { vs_sim(); hint_mode = 3; }
    else { hint_mode = handler_run(1, 0); hint_generic = 1; }           /* others (end-of-race map) */
    if (hint_generic) {
#ifndef NO_HWC
        if (md.frame - hwp_frame >= 1 && md.frame - hwp_frame <= 3 && nhwp) hw_complete();
#endif
        nhwp = 0;
        for (int j = 0; j < nhw && nhwp < 256; j++) if (!hw[j].kind) hwp[nhwp++] = hw[j].line | ((u32)hw[j].idx << 8) | ((u32)hw[j].val << 16);
        hwp_frame = md.frame;
    } else nhwp = 0;
    u32 sum = 0x811C9DC5u ^ md.vdp.reg[7];
    for (int i = 0; i < 64; i++) sum = (sum ^ md.vdp.cram[i]) * 16777619u;
    for (int k = 0; k < nhw; k++) if (hw[k].kind == 0) sum = (sum ^ (hw[k].line | (hw[k].idx << 8) | ((u32)hw[k].val << 16))) * 16777619u;
    sum ^= (u32)md.vdp.cram_wmask * 2654435761u ^ (u32)(md.vdp.cram_wmask >> 32);
    pal_inputs_sum = sum;
    /* starting palette: entries uploaded during vblank keep that value until their H-int write;
       the others show the frame's last H-int write (steady state, the write repeats every frame) */
    u16 cr[64];
    memcpy(cr, md.vdp.cram, sizeof(cr));
    u64 vbl = md.vdp.cram_wmask;
    for (int j = 0; j < nhw; j++) if (hw[j].kind == 0) { hw[j].ds = c2ds(hw[j].val); if (!(vbl & (1ull << hw[j].idx))) cr[hw[j].idx] = hw[j].val; }
#ifdef DBG_PALW
    { extern volatile u32 dbg_palw[66]; int n = 0; dbg_palw[0] = md.frame; dbg_palw[1] = (u32)vbl;
      for (int j = 0; j < nhw && n < 32; j++) if (hw[j].kind == 0 && (vbl & (1ull << hw[j].idx)) && hw[j].val != md.vdp.cram[hw[j].idx])
          dbg_palw[2 + n++] = hw[j].line | (hw[j].idx << 8) | ((u32)hw[j].val << 16) | 0;
      for (; n < 32; n++) dbg_palw[2 + n] = 0xFFFFFFFF;
      for (int i = 0; i < 32; i++) dbg_palw[34 + i] = md.vdp.cram[i * 2] | ((u32)md.vdp.cram[i * 2 + 1] << 16); }
#endif
    /* The DS skips the game's H-int, so its CRAM writes never reach the emulated CRAM. On the MD the
       frame's last write stays there; when the handler stops (the menu fades to black, then the
       game switches the effect off) the screen keeps those faded values, not the pre-fade ones.
       Write them back so the emulated CRAM matches. */
    if (memcmp(cr, md.vdp.cram, sizeof(cr))) { memcpy(md.vdp.cram, cr, sizeof(cr)); md.vdp.cram_dirty = 1; }
    int bd = md.vdp.reg[7] & 0x3F;
    for (int i = 0; i < 64; i++) pal_start[i] = c2ds(cr[i]);
    pal_start[0] = pal_start[bd];
    u16 vsa = md.vdp.vsram[0], vsb = md.vdp.vsram[1];
    int j = 0;
    for (int l = 0; l < 224; l++) {
        while (j < nhw && hw[j].line <= l) { if (hw[j].kind == 1) { if (hw[j].idx == 0) vsa = hw[j].val; else if (hw[j].idx == 1) vsb = hw[j].val; } j++; }
        line_vsa[l] = vsa; line_vsb[l] = vsb;
    }
}

/* walk the frame's palette writes in line order: pal_cur shows MD line pal_line */
static u16 pal_cur[64];
static int pal_j, pal_line;
static void pal_seek_start(void) { memcpy(pal_cur, pal_start, 128); pal_j = 0; pal_line = -1; }
static void pal_seek(int L)
{
    int bd = md.vdp.reg[7] & 0x3F;
    while (pal_j < nhw && hw[pal_j].line <= L) {
        if (hw[pal_j].kind == 0) { int i = hw[pal_j].idx; pal_cur[i] = hw[pal_j].ds; if (i == bd) pal_cur[0] = hw[pal_j].ds; }
        pal_j++;
    }
    pal_line = L;
}
static void pal_at(int L, u16 *out)            /* goes on from the last line asked when it can (the H-int list is long) */
{
    if (pal_line < 0 || L < pal_line) pal_seek_start();
    pal_seek(L); memcpy(out, pal_cur, 128);
}

/* ---- lazy plane B row analysis ---- */
#ifdef DBG_SK
volatile int dbg_sk[2][24];
#endif
static int b_empty(int tr)
{
    tr &= 63;
    rowemptyb_stale[tr] = 1;
    if (rowemptyb_stale[tr]) {
        int empty = 1;
        for (int c = 0; c < 64 && empty; c++) if (!md_tile_empty(rd16(&md.vdp.vram[bbase_cur + (tr * 64 + c) * 2]) & 0x7FF)) empty = 0;
        rowempty_b[tr] = (u8)empty; rowemptyb_stale[tr] = 0;
    }
    return rowempty_b[tr];
}
static int b_dominant(int row, int *count)
{
    row &= 511;
    int r = row >> 3, py = row & 7;
    u8 hist[64]; memset(hist, 0, sizeof(hist));
    for (int c = 0; c < 64; c++) {
        u16 e = rd16(&md.vdp.vram[bbase_cur + (r * 64 + c) * 2]);
        int t = e & 0x7FF, yy = (e & 0x1000) ? 7 - py : py, pal = ((e >> 13) & 3) * 16;
        const u8 *tp = &md.vdp.vram[t * 32 + yy * 4];
        int c0 = tp[0] >> 4, c1 = tp[2] >> 4;            /* 2 samples per tile */
        if (c0) hist[pal + c0]++;
        if (c1) hist[pal + c1]++;
    }
    int best = 0, bi = 0; for (int k = 1; k < 64; k++) if (hist[k] > best) { best = hist[k]; bi = k; }
    if (count) *count = best;
    return bi;
}
static int b_solid(int row)
{
    int n, col = b_dominant(row, &n);
    if (n < 128 || !col) return 0;                       /* every sample must match */
    row &= 511;
    int r = row >> 3, py = row & 7;
    for (int c = 0; c < 64; c++) {                       /* confirm the full row */
        u16 e = rd16(&md.vdp.vram[bbase_cur + (r * 64 + c) * 2]);
        int t = e & 0x7FF, yy = (e & 0x1000) ? 7 - py : py, pal = ((e >> 13) & 3) * 16;
        const u8 *tp = &md.vdp.vram[t * 32 + yy * 4];
        for (int k = 0; k < 4; k++) {
            int c0 = tp[k] >> 4, c1 = tp[k] & 15;
            if ((c0 ? pal + c0 : 0) != col || (c1 ? pal + c1 : 0) != col) return 0;
        }
    }
    return 1;
}

/* how many of the 128 visible samples of plane B pixel row `row` (with h-scroll hs) are colour col */
static int vis_cx = CROP_X;                   /* crop of the screen being analysed (menus move it) */
static int b_count_visible(int row, int col, int hs)
{
    row &= 511;
    int r = row >> 3, py = row & 7, n = 0;
    for (int x = vis_cx; x < vis_cx + 256; x += 2) {
        int px = (x - hs) & 511;
        u16 e = rd16(&md.vdp.vram[bbase_cur + (r * 64 + (px >> 3)) * 2]);
        int t = e & 0x7FF, yy = (e & 0x1000) ? 7 - py : py, xx = (e & 0x0800) ? 7 - (px & 7) : (px & 7);
        u8 b = md.vdp.vram[t * 32 + yy * 4 + (xx >> 1)];
        int c = (xx & 1) ? (b & 15) : (b >> 4);
        if ((c ? ((e >> 13) & 3) * 16 + c : 0) == col) n++;
    }
    return n;
}

/* plane B tile row starting at pixel row `row0`: do three colours cover >= 90% of what shows? (sea, sand, sky) */
static int b_texture_row(int row0, int hs)
{
    u16 hist[65]; memset(hist, 0, sizeof(hist));
    u32 bb = bbase_cur;
    for (int py = 0; py < 8; py += 2)                       /* 4 lines x 64 columns = 256 samples */
        for (int x = vis_cx; x < vis_cx + 256; x += 4) {
            int c = plane_pixel(bb, (x - hs) & 511, (row0 + py) & 511);
            hist[c ? c : 64]++;
        }
    int a = 0, b = 0, c3 = 0;
    for (int k = 1; k < 65; k++) { int v = hist[k]; if (v > a) { c3 = b; b = a; a = v; } else if (v > b) { c3 = b; b = v; } else if (v > c3) c3 = v; }
    return (a + b + c3) * 10 >= 256 * 9;
}
static void b_hist_row(int row0, int hs, u16 *h)
{
    memset(h, 0, 65 * sizeof(u16));
    for (int py = 1; py < 8; py += 2)                       /* 4 lines x 32 columns = 128 samples */
        for (int x = vis_cx + 4; x < vis_cx + 256; x += 8) {
            int c = plane_pixel(bbase_cur, (x - hs) & 511, (row0 + py) & 511);
            h[c ? c : 64]++;
        }
}
/* is the plane B tile row at r1 the same kind of picture as the one at r0 (>= 85% colour overlap)? */
static int b_rows_alike(int r0, int r1, int hs)
{
    u16 a[65], b[65];
    b_hist_row(r0, hs, a); b_hist_row(r1, hs, b);
    int ov = 0;
    for (int k = 0; k < 65; k++) ov += a[k] < b[k] ? a[k] : b[k];
    return ov * 100 >= 128 * 85;
}
static int b_empty_row(void)
{
    for (int tr = 0; tr < 64; tr++) if (b_empty(tr)) return tr * 8;
    return -1;
}

static int sky_colour = -1;
static u8 sky_stale[2] = {1, 1};         /* plane B changed since the race sky was analysed */
static u8 menu_stale[2] = {1, 1};        /* same, for the menu background extension */
static u16 sky_fill[2], sky_fill_pub[2][2];  /* race: steady colour of the flat sky (BG palette 253) */
static void set_sky_tile(int colour)
{
    if (colour == sky_colour) return;
    sky_colour = colour;
    static ALIGN(4) u8 t8[64];
    memset(t8, colour, 64);
    for (int e = 0; e < 2; e++) if (!mp_on[e] && !nf_on[e]) { mp_up[e] = 0; memcpy((u8 *)(e ? BG_GFX_SUB : BG_GFX) + TIL_N + 257 * 64, t8, 64); }
}

static int a_row_transparent(int row)
{
    u32 abase = (md.vdp.reg[2] & 0x38) << 10;
    int r = (row >> 3) & 63, py = row & 7;
    for (int c = 0; c < 64; c++) {
        u16 e = rd16(&md.vdp.vram[abase + (r * 64 + c) * 2]);
        int t = e & 0x7FF, yy = (e & 0x1000) ? 7 - py : py;
        if (*(const u32 *)&md.vdp.vram[t * 32 + yy * 4]) return 0;
    }
    return 1;
}
static int transp_a_ok;
static void find_transparent_a(void)
{
    if (transp_row_a >= 0 && a_row_transparent(transp_row_a)) { transp_a_ok = 1; return; }
    for (int row = 0; row < 512; row++) if (a_row_transparent(row)) { transp_row_a = row; transp_a_ok = 1; return; }
    transp_row_a = 8; transp_a_ok = 0;
}

/* most common visible colour of MD line L inside the 256 px crop (planes only), MD colour format */
static int plane_pixel(u32 base, int x, int row)
{
    const u8 *v = md.vdp.vram;
    u16 e = rd16(&v[base + (((row >> 3) & 63) * 64 + ((x >> 3) & 63)) * 2]);
    int t = e & 0x7FF, py = row & 7, px = x & 7;
    if (e & 0x1000) py = 7 - py;
    if (e & 0x0800) px = 7 - px;
    u8 b = v[t * 32 + py * 4 + (px >> 1)];
    int c = (px & 1) ? (b & 15) : (b >> 4);
    return c ? (((e >> 13) & 3) * 16 + c) : 0;
}
static inline s16 hs_line(int l, int plane);
static u16 edge_colour(int L)
{
    u32 abase = (md.vdp.reg[2] & 0x38) << 10, bbase = (md.vdp.reg[4] & 7) << 13;
    int ra = (L + line_vsa[L]) & 511, rb = (L + line_vsb[L]) & 511;
    int ha = hs_line(L, 0), hb = hs_line(L, 1);
    u8 hist[65]; memset(hist, 0, sizeof(hist));
    for (int x = vis_cx + 2; x < vis_cx + 256; x += 4) {
        int c = plane_pixel(abase, (x - ha) & 511, ra);
        if (!c) c = plane_pixel(bbase, (x - hb) & 511, rb);
        hist[c ? c : 64]++;
    }
    int best = 64;
    for (int k = 1; k < 64; k++) if (hist[k] > hist[best]) best = k;
    u16 p[64]; pal_at(L, p);
    if (hist[best] < 32) return p[0];                  /* busy edge: plain backdrop instead of a loud colour */
    return best == 64 ? p[0] : p[best];
}

/* ---- per-screen line tables ---- */
static inline s16 hs_line(int l, int plane)
{
    const u8 *v = md.vdp.vram;
    u32 base = (md.vdp.reg[13] & 0x3F) << 10;
    int mode = md.vdp.reg[11] & 3;
    int idx = mode == 3 ? l : mode == 2 ? (l & ~7) : 0;
    return (s16)((s16)((rd16(&v[base + idx * 4 + plane * 2]) & 0x3FF) << 6) >> 6);
}

/* ---- repeating patterns and textures ---- */
static inline u16 pl_ent(u32 base, int t, int c) { return rd16(&md.vdp.vram[base + (((t & 63) * 64) + (c & 63)) * 2]); }
/* the staff roll is recognised by its mountains (plane B rows 14-15) */
static int credits_scene(void)
{
    u32 bb = (md.vdp.reg[4] & 7) << 13;
    return (pl_ent(bb, 14, 0) & 0x7FF) == 0x2A3 && (pl_ent(bb, 14, 1) & 0x7FF) == 0x2A4 &&
           (pl_ent(bb, 14, 2) & 0x7FF) == 0x2A5 && (pl_ent(bb, 15, 0) & 0x7FF) == 0x2B6;
}
static int slot_get(plane_t *p, int t);
static void slot_unref(plane_t *p, int s);
static inline void mapw(int e, u32 off, u16 v);
static void cw_update(int on)
{
    if (!on) {
        if (cw_on) { for (int i = 0; i < 1024; i++) if (cw_sl[i]) slot_unref(&PB, cw_sl[i]); cw_on = 0; mp_up[1] = 0; }
        return;
    }
    if (!cw_on) { memset(cw_md, 0xFF, sizeof(cw_md)); memset(cw_sl, 0, sizeof(cw_sl)); cw_on = 1; }
    u32 wb = (md.vdp.reg[3] & 0x3C) << 10;
    int wv = md.vdp.reg[18] & 0x1F, down = md.vdp.reg[18] & 0x80;
    for (int r = 0; r < 32; r++) {
        int in = r < 28 && (down ? r >= wv : r < wv);
        for (int c = 0; c < 32; c++) {
            int i = r * 32 + c;
            u16 e = in ? rd16(&md.vdp.vram[wb + (r * 64 + c + CROP_X / 8) * 2]) : 0;
            if (e == cw_md[i] && (in || cw_md[i] == 0)) continue;
            if (cw_sl[i]) slot_unref(&PB, cw_sl[i]);
            cw_md[i] = e;
            int sl = in ? slot_get(&PB, e & 0x7FF) : 0;
            cw_sl[i] = (u16)sl;
            u16 out = (u16)(sl | ((e & 0x0800) ? 0x0400 : 0) | ((e & 0x1000) ? 0x0800 : 0) | (((e >> 13) & 3) << 12));
            mapw(1, MAP_P + i * 2, out);
        }
    }
}
/* Is the view (lines 0..iL, one plane row per line, one h-scroll) a pattern that repeats every p tile
   rows, shifted by c columns? (the ORIGINAL logo wallpaper). Compares map entries of the visible columns. */
static int find_period_raw(u32 base, const int *rows, const int *hs, int iL, int CX, int *pp, int *pc)
{   /* 1 periodic, 0 not found, -1 cannot be a wallpaper at all (rows not straight, a sparse view) */
    for (int i = 1; i <= iL; i++) if (((rows[i] - rows[0]) & 511) != i || hs[i] != hs[0]) return -1;
    int ia = (8 - (rows[0] & 7)) & 7, nt = (iL + 1 - ia) >> 3;
    int t0 = ((rows[0] + ia) >> 3) & 63, c0 = ((CX - hs[0]) >> 3) & 63;
    if (nt < 3) return -1;
    {   /* only a view that is mostly covered can be a wallpaper (also keeps sparse menus cheap) */
        int full = 0, tot = 0;
        for (int t = 0; t < nt; t += 2) for (int x = 0; x < 33; x += 2, tot++) if (!md_tile_empty(pl_ent(base, t0 + t, c0 + x) & 0x7FF)) full++;
        if (full * 10 < tot * 3) return -1;
    }
    static const s8 corder[5] = {0, 1, -1, 2, -2};
    int maxp = nt - 2 < 8 ? nt - 2 : 8;
    for (int p = 1; p <= maxp; p++)
        for (int ci = 0; ci < 5; ci++) {
            int c = corder[ci], ok = 1, loose = 0, lim = ((nt - p) * 33) >> 2;
            for (int t = 0; t + p < nt && ok; t++)
                for (int x = 0; x < 33; x++) {
                    u16 e0 = pl_ent(base, t0 + t, c0 + x), e1 = pl_ent(base, t0 + t + p, c0 + x + c);
                    if (e0 == e1) continue;
                    /* the pattern may stop at a side (cut by a box drawn on the other plane): empty tiles
                       may differ, a few of them; real ones not */
                    if ((md_tile_empty(e0 & 0x7FF) || md_tile_empty(e1 & 0x7FF)) && ++loose <= lim) continue;
                    ok = 0; break;
                }
            if (ok) { *pp = p; *pc = c; return 1; }
        }
    return 0;
}
static u32 plane_gen[2];                     /* bumped when plane A [0] / B [1] maps or their tiles change */
static int period_ok(u32 base, const int *rows, const int *hs, int iL, int CX, int p, int c)
{   /* re-check one known period (the wallpaper scrolls every frame; its period does not change) */
    for (int i = 1; i <= iL; i++) if (((rows[i] - rows[0]) & 511) != i || hs[i] != hs[0]) return 0;
    int ia = (8 - (rows[0] & 7)) & 7, nt = (iL + 1 - ia) >> 3;
    int t0 = ((rows[0] + ia) >> 3) & 63, c0 = ((CX - hs[0]) >> 3) & 63, loose = 0, lim = ((nt - p) * 33) >> 2;
    if (nt - p < 2) return 0;
    for (int t = 0; t + p < nt; t++)
        for (int x = 0; x < 33; x++) {
            u16 e0 = pl_ent(base, t0 + t, c0 + x), e1 = pl_ent(base, t0 + t + p, c0 + x + c);
            if (e0 == e1) continue;
            if ((md_tile_empty(e0 & 0x7FF) || md_tile_empty(e1 & 0x7FF)) && ++loose <= lim) continue;
            return 0;
        }
    return 1;
}
static u8 wm_on[2]; static int wm_dh[2], wm_dr[2];   /* [screen] wallpaper drift carried on past the game (gearbox screen) */
static int find_period(int s, int pl, u32 base, const int *rows, const int *hs, int iL, int CX, int *pp, int *pc)
{
    static u32 ck[2][2] = {{1, 1}, {1, 1}}, lastf[2][2]; static int cr[2][2], cp[2][2], cc[2][2], age[2][2], miss[2][2];
    if (md.frame - lastf[s][pl] > 30) { cr[s][pl] = 0; age[s][pl] = 12; }   /* not asked for a while (another scene): no old period */
    lastf[s][pl] = md.frame;
    u32 key = (u32)(rows[0] & 511) | ((u32)(hs[0] & 511) << 9) | ((u32)(CX & 127) << 18) | ((u32)iL << 25);
    for (int i = 1; i <= iL; i += 7) key = key * 31 + (u32)rows[i] * 7 + (u32)hs[i];
    key ^= plane_gen[pl] * 2654435761u;
    if (key != ck[s][pl]) {
        ck[s][pl] = key; age[s][pl]++;
        if (cr[s][pl]) {                                  /* periodic before: the same period still fits? */
            if (period_ok(base, rows, hs, iL, CX, cp[s][pl], cc[s][pl])) miss[s][pl] = 0;
            else {
                int p2, c2, r2 = find_period_raw(base, rows, hs, iL, CX, &p2, &c2);
                if (r2 > 0) { cp[s][pl] = p2; cc[s][pl] = c2; miss[s][pl] = 0; }
                else if (r2 < 0 || ++miss[s][pl] > 4) cr[s][pl] = 0;   /* a few frames of a half-redrawn pattern: keep it */
            }
        } else if (age[s][pl] >= 12) {                     /* not periodic: look again now and then */
            age[s][pl] = 0;
            cr[s][pl] = find_period_raw(base, rows, hs, iL, CX, &cp[s][pl], &cc[s][pl]) > 0;
        }
    }
    *pp = cp[s][pl]; *pc = cc[s][pl];
    return cr[s][pl];
}
/* how many different tiles the visible part of a plane tile row uses (a texture uses few, a picture many) */
static int tile_diversity(u32 base, int row, int hs, int CX)
{
    u16 seen[33]; int n = 0, c0 = ((CX - hs) >> 3) & 63;
    for (int x = 0; x < 33; x++) {
        u16 t = pl_ent(base, row >> 3, c0 + x) & 0x7FF; int k = 0;
        while (k < n && seen[k] != t) k++;
        if (k == n) seen[n++] = t;
    }
    return n;
}
/* plane A tile rows connected to the view: an object crossing the view's edge (a menu box sliding
   in, a sign) continues in the plane beyond it. Returns how many pixel rows beyond the edge row
   belong to it: tile rows are followed while each one overlaps the columns of the previous one. */
static int a_connected(u32 abase, int edge_row, int hs, int CX, int dir, int maxpx)
{
    int c0 = ((CX - hs) >> 3) & 63;
    u64 prev = 0; int pals = 0;
    for (int x = 0; x < 33; x++) { u16 e = pl_ent(abase, edge_row >> 3, c0 + x); if (!md_tile_empty(e & 0x7FF)) { prev |= 1ull << x; pals |= 1 << ((e >> 13) & 3); } }
    if (__builtin_popcountll(prev) < 4) return 0;
    int px = dir < 0 ? (edge_row & 7) : 7 - (edge_row & 7), r = edge_row >> 3;
    while (px < maxpx) {
        r += dir; u64 cur = 0; int cp = 0;
        for (int x = 0; x < 33; x++) { u16 e = pl_ent(abase, r, c0 + x); if (!md_tile_empty(e & 0x7FF)) { cur |= 1ull << x; cp |= 1 << ((e >> 13) & 3); } }
        u64 ov = cur & (prev | (prev << 1) | (prev >> 1));
        if (__builtin_popcountll(ov) < 4) break;      /* a block (box, sign), not stray letters */
        if (!(cp & pals)) break;                       /* another object drawn right against it (other palette) */
        prev = cur; px += 8;
    }
    return px;
}
/* the gear boards (a pair of boxes 11 tile rows tall, side by side, 40 tiles wide in all) dropping in
   at the view's top before the game has given their lines the boards' own scroll: for a frame or two
   the lines keep the car select's (the MD shows a few lines of the boards' bottom edge shifted along,
   hardly seen), and box_detect, which reads the boards through the line's scroll, does not see them
   yet. The plane's own rows: a run of 30+ solid tiles going on up for 8+ rows above the edge row. */
#ifdef DBG_BOARD
volatile u32 dbg_board[2][12]; static int dbg_bb_n, dbg_bb_k;
#endif
/* plane A's repeating pattern as last seen whole in the view (period in tile rows, shift in
   tiles): while a box drops in over it the view is no longer one piece and the period is not found */
#ifdef DBG_WALL
volatile int dbg_wall[2][12];
#endif
static int lper_pA[2], lper_cA[2]; static u32 lper_f[2] = {0x80000000u, 0x80000000u};
/* The ORIGINAL mode's wallpaper has a second layer of names on plane A, drifting the other way.
   Once the gear boards cover the view no line shows that layer any more (the MD shows nothing
   of the wallpaper then), but the DS still shows the wallpaper below the view: the layer goes on
   there, from where it was last seen and at the speed it had (rows and pixels per 256 frames). */
static struct { u8 ok; u32 f0, fs; int r0, h0, lo, P, c8; s32 ur, uh, urs, uhs, vr, vh; } NL[2];
static void nl_seen(int s, int r, int h, int pA, int cA)
{
    __typeof__(NL[0]) *n = &NL[s];
    int P = pA * 8, c8 = cA * 8; u32 fr = md.frame;
    if (n->ok && n->P == P && n->c8 == c8 && fr - n->f0 >= 1 && fr - n->f0 <= 4) {
        int dr = ((r - n->r0 + 256) & 511) - 256, dh = h - n->h0, k = 0;
        while (dr - k * P > P / 2) k++;
        while (dr - k * P < -P / 2) k--;
        n->ur += dr - k * P; n->uh += dh + k * c8;                   /* (R, h) is (R - P, h + 8c): the game's wrap taken out */
        if (fr - n->fs >= 8) { n->vr = (n->ur - n->urs) * 256 / (s32)(fr - n->fs); n->vh = (n->uh - n->uhs) * 256 / (s32)(fr - n->fs); }
        if (fr - n->fs >= 32) { n->fs = fr; n->urs = n->ur; n->uhs = n->uh; }
    } else { n->fs = fr; n->ur = n->uh = n->urs = n->uhs = 0; n->vr = n->vh = 0; }
    n->ok = 1; n->f0 = fr; n->r0 = r; n->h0 = h; n->lo = r; n->P = P; n->c8 = c8;
}
/* the layer's row and scroll for a line j of the view (j < 0 above it, > 87 below), brought into
   the rows last seen (the plane holds the layer there) by whole periods */
static int nl_line(int s, int j, int *hs)
{
    __typeof__(NL[0]) *n = &NL[s];
    s32 t = (s32)(md.frame - n->f0);
    int R = n->r0 + (int)(n->vr * t / 256) + j, H = n->h0 + (int)(n->vh * t / 256);
    int q = R - n->lo, k = q >= 0 ? q / n->P : -((-q + n->P - 1) / n->P);
    *hs = H + k * n->c8;
    return (R - k * n->P) & 511;
}
/* The wallpaper held still from the moment the gearbox boards start to drop (the game moves it on
   until they are down): plane B at the scroll it had then, the names layer (plane A) where it was. */
static struct { u8 on; int rA, hA, rB, hB, cx; } FZ[2];   /* (cx: the window's place then: the window pans to the boards, the wallpaper stays) */
static int nl_ph[2];                                   /* the names layer's own width (px): the game wraps its scroll by it */
static int a_hper(u32 abase, int row)                  /* plane A tile row: the period of its run of tiles, in pixels */
{
    int r = (row >> 3) & 63, c0 = 0;
    while (c0 < 40 && !(pl_ent(abase, r, c0) & 0x7FF)) c0++;
    if (c0 >= 40) return 0;
    for (int n = 2; n <= 16; n++) {
        int ok = 1;
        for (int c = c0; c < c0 + 24 && ok; c++) if (pl_ent(abase, r, c) != pl_ent(abase, r, c + n)) ok = 0;
        if (ok) return n * 8;
    }
    return 0;
}
static int nl_heq(int s, int eh)                       /* the same scroll, the layer's own wrap taken out */
{
    int ph = nl_ph[s];
    if (ph > 0) { eh %= ph; if (eh < 0) eh += ph; if (eh > ph / 2) eh -= ph; }
    return eh >= -2 && eh <= 2;
}
#ifdef DBG_FZ
volatile int dbg_fz[2][16];
#endif
static int nl_line_fz(int s, int j, int *hs)
{
    __typeof__(NL[0]) *n = &NL[s];
    int R = FZ[s].rA + j, H = FZ[s].hA;
    int q = R - n->lo, k = q >= 0 ? q / n->P : -((-q + n->P - 1) / n->P);
    *hs = H + k * n->c8;
    return (R - k * n->P) & 511;
}
static int a_board_block(u32 abase, int edge_row)
{
    int r = (edge_row >> 3) & 63, best0 = -1, bestn = 0;
    for (int x = 0, n = 0; x < 64 + 64; x++) {           /* the longest run of solid tiles (round the plane) */
        if (!md_tile_empty(pl_ent(abase, r, x & 63) & 0x7FF)) { if (++n > bestn && n <= 64) { bestn = n; best0 = x - n + 1; } }
        else n = 0;
    }
#ifdef DBG_BOARD
    dbg_bb_n = bestn; dbg_bb_k = 0;
#endif
    if (bestn < 30) return 0;
    for (int k = 1; k <= 8; k++) {
        int n = 0;
        for (int x = 0; x < bestn; x++) if (!md_tile_empty(pl_ent(abase, (r - k) & 63, (best0 + x) & 63) & 0x7FF)) n++;
#ifdef DBG_BOARD
        dbg_bb_k = k;
#endif
        if (n * 10 < bestn * 9) return 0;
    }
    return 1;
}
static int a_row_visible(u32 abase, int row, int hs, int CX)
{
    int c0 = ((CX - hs) >> 3) & 63;
    for (int x = 0; x < 33; x++) if (!md_tile_empty(pl_ent(abase, row >> 3, c0 + x) & 0x7FF)) return 1;
    return 0;
}
/* ---- menus: open sky above the view ----
 * Where the game's sky goes on above the view as one flat colour, the picture's top edge is a straight
 * cut through the clouds (and through plane A objects such as palm crowns): the MD screen starts
 * there. The DS shows more sky, so it rounds each cut object off with a cap (its first rows, mirrored,
 * inside a dome) (the drifting clouds it once added are off). Caps (and clouds) are sprites
 * behind everything but plane B, in a sprite-VRAM area kept free for them at the end of each buffer;
 * the clouds move from the vblank interrupt, without rebuilding the frame. */
#define SKY_TILES 224                 /* 32-byte slots: 20 cap blocks of 32x16 (8 tiles), two clouds (2 x 32) */
#define SKY_CAPB 20
#define SKY_CAPH 16
typedef struct {
    u8 on, nclouds, keyok[2], pal[2][16], grad;
    u16 used[2];                      /* cap blocks with pixels: 16 blocks of 32 px across the 512-px plane */
    s16 capy[2], cloud_y[2], capx0[2];
    u16 skycol, bgpal[64];
    u32 key[2], rkey;
    int rres;
    u8 tl[2][16][8][32];              /* [0 plane A, 1 plane B][block] 32x16 (4 x 2 tiles) */
} sky_t;
static sky_t sky[2];
static u16 sky_grad[2][64];           /* hazy sky: per-line colour above the picture (blue at the top) */
#define SKY_BLUE (8 | (13 << 5) | (31 << 10))
static u8 cloud_tl[2][32][32];        /* two cloud shapes, 64x32 (8 x 4 tiles), colours 1..5 */
static u8 cloud_made;
static int isqrt16(int v)             /* floor(sqrt(v)) for 0 <= v <= 65536 */
{
    int r = 0;
    for (int b = 256; b; b >>= 1) if ((r + b) * (r + b) <= v) r += b;
    return r;
}
static void sky_make_clouds(void)
{
    static const s8 puffs[2][7][3] = {
        { {12, 21, 8}, {24, 15, 10}, {38, 13, 11}, {51, 19, 9}, {31, 22, 9}, {44, 23, 8}, {0, 0, 0} },
        { {10, 23, 6}, {20, 18, 8}, {32, 16, 9}, {43, 21, 7}, {27, 24, 7}, {0, 0, 0}, {0, 0, 0} } };
    static const u8 bayer[2][2] = { {0, 2}, {3, 1} };
    memset(cloud_tl, 0, sizeof(cloud_tl));
    for (int sh = 0; sh < 2; sh++)
        for (int y = 0; y < 28; y++)
            for (int x = 0; x < 64; x++) {
                int best = -9999, by = 0, br = 1;
                for (int q = 0; q < 7 && puffs[sh][q][2]; q++) {
                    int dx = x - puffs[sh][q][0], dy = y - puffs[sh][q][1], r = puffs[sh][q][2];
                    int in = r * r * 16 - (dx * dx + dy * dy) * 16;          /* > 0 inside, x16 */
                    if (in > best) { best = in; by = puffs[sh][q][1]; br = r; }
                }
                if (best <= 0) continue;
                /* light from above: the top of each puff white, the underside towards the sky colour */
                int v = ((by - y) * 8) / br + 4 + bayer[y & 1][x & 1] / 2;    /* about -4 .. 12 */
                int c = v >= 10 ? 5 : v >= 7 ? 4 : v >= 4 ? 3 : v >= 1 ? 2 : 1;
                if (best < br * 24 && c > 1) c--;                              /* soft rim */
                u8 *t = cloud_tl[sh][(y >> 3) * 8 + (x >> 3)];
                int bi = (y & 7) * 4 + ((x & 7) >> 1);
                t[bi] |= (u8)((x & 1) ? c << 4 : c);
            }
    cloud_made = 1;
}
static u16 sky_mix(u16 a, int t16)     /* a towards white by t16/16 */
{
    int r = a & 31, g = (a >> 5) & 31, b = (a >> 10) & 31;
    r += (31 - r) * t16 / 16; g += (31 - g) * t16 / 16; b += (31 - b) * t16 / 16;
    return (u16)(r | (g << 5) | (b << 10) | 0x8000);
}
static int sky_cloud_x(int s, int c, u32 t)    /* drifting slowly to the right, wrapping round */
{
    return c ? (int)((t / (20 + 6 * s) + 230 + 97 * s) % 384) - 64 : (int)((t / (12 + 4 * s) + 40 + 181 * s) % 384) - 64;
}
/* the map entries of the tile rows covering plane rows r0..r1 (the panel elsewhere in the plane
   changes all the time: its plane_gen would invalidate the caps every frame) */
static u32 sky_rows_hash(u32 base, int r0, int r1)
{
    u32 h = 0x811C9DC5u;
    for (int t = (r0 & 511) >> 3, n = ((r1 - r0) >> 3) + 2; n > 0; n--, t = (t + 1) & 63) {
        const u16 *e = (const u16 *)&md.vdp.vram[base + t * 128];
        for (int c = 0; c < 64; c++) h = (h ^ e[c]) * 16777619u;
    }
    return h;
}
/* cap over the objects cut at plane row R (shown on DS line dsline): pl 0 = plane A, 1 = plane B.
   Built across the whole 512-px plane row (cached until the plane changes), placed by the scroll. */
static void sky_cap(int s, int pl, u32 base, int R, int hs, int CX, int skyidx, int dsline)
{
    sky_t *k = &sky[s];
    k->capy[pl] = (s16)(dsline - SKY_CAPH);
    k->capx0[pl] = (s16)((CX - hs) & 511);
    u32 key = ((u32)R & 511) | ((u32)(skyidx & 63) << 9) | ((u32)pl << 15);
    key ^= sky_rows_hash(base, R - 8, R + SKY_CAPH + 8);
    if (k->keyok[pl] && k->key[pl] == key) return;
    k->key[pl] = key; k->keyok[pl] = 1;
    memset(k->tl[pl], 0, sizeof(k->tl[pl])); k->used[pl] = 0;
    static u8 obj[512], h[512];
    for (int x = 0; x < 512; x++) { int c = plane_pixel(base, x, R & 511); obj[x] = c && c != skyidx; }
    memset(h, 0, sizeof(h));
    /* runs (the plane wraps round: start after a sky pixel) */
    int st = 0; while (st < 512 && obj[st]) st++;
    if (st == 512) return;                            /* no sky at all on that row */
    int x = 0;
    while (x < 512) {
        int xx = (st + x) & 511;
        if (!obj[xx]) { x++; continue; }
        int a = x;
        while (x < 512 && obj[(st + x) & 511]) x++;
        while (x + 2 < 512 && (obj[(st + x + 1) & 511] || obj[(st + x + 2) & 511])) { x++; while (x < 512 && obj[(st + x) & 511]) x++; }
        int b = x, w = b - a;
        if (w < 8) continue;                          /* a narrow top is the object's own (rounded) top */
        if (pl == 0) {
            /* plane A: a box edge (wide, solid) is not a cut picture; neither is an object with more
               drawn right above it in the plane */
            int holes = 0, above = 0;
            for (int i = a; i < b; i++) holes += !obj[(st + i) & 511];
            if (w > 64 || (!holes && w > 24)) continue;
            for (int i = a; i < b; i += 2) if (plane_pixel(base, (st + i) & 511, (R - 1) & 511)) above++;
            if (above > w / 8) continue;
        }
        int nd = (w + 39) / 40;                       /* wide banks: several domes, puffy */
        for (int q = 0; q < nd; q++) {
            int da = a + w * q / nd, db = a + w * (q + 1) / nd, dw = db - da;
            u32 hsh = ((u32)((st + da) & 511) * 2654435761u) >> 29;
            int H = dw * (10 + (int)hsh) / 40;
            if (H < 2) H = 2;
            if (H > SKY_CAPH - 1) H = SKY_CAPH - 1;
            int c2 = da + db, hw2 = dw + 4;
            for (int i = da - 2; i < db + 2; i++) {
                if (i < a || i >= b) continue;
                int t = (2 * i + 1 - c2) * 256 / hw2, v = 65536 - t * t;
                if (v <= 0) continue;
                int hh = H * isqrt16(v) / 256;
                if (hh > h[(st + i) & 511]) h[(st + i) & 511] = (u8)hh;
            }
        }
    }
    /* the mirror goes no deeper than the object itself in that column (a thin rim gets a thin cap,
       not a slab of what lies further down) */
    for (x = 0; x < 512; x++) if (h[x]) {
        int dep = 0;
        while (dep < h[x]) { int c = plane_pixel(base, x, (R + dep) & 511); if (!c || c == skyidx) break; dep++; }
        h[x] = (u8)dep;
    }
    u16 pv[16][4]; memset(pv, 0, sizeof(pv));
    for (x = 0; x < 512; x++)
        for (int j = 0; j < h[x]; j++) {
            int c = plane_pixel(base, x, (R + j) & 511);   /* the rows below, mirrored */
            if (!c || c == skyidx) continue;
            int y = SKY_CAPH - 1 - j, bk = x >> 5;
            u8 *t = k->tl[pl][bk][(y >> 3) * 4 + ((x & 31) >> 3)];
            int bi = (y & 7) * 4 + ((x & 7) >> 1);
            t[bi] |= (u8)((x & 1) ? (c & 15) << 4 : (c & 15));
            pv[bk][c >> 4]++;
            k->used[pl] |= (u16)(1 << bk);
        }
    for (int bk = 0; bk < 16; bk++) {
        int bp = 0;
        for (int q = 1; q < 4; q++) if (pv[bk][q] > pv[bk][bp]) bp = q;
        k->pal[pl][bk] = (u8)bp;
    }
}
/* first plane row from R0 down that is not all sky (across the plane; cached) */
static int sky_first_row(int s, u32 base, int R0, int skyidx)
{
    sky_t *k = &sky[s];
    u32 key = ((u32)R0 & 511) | ((u32)(skyidx & 63) << 9);
    key ^= sky_rows_hash(base, R0, R0 + 6);
    if (k->rkey == key) return k->rres;
    int R = R0;
    for (; R < R0 + 6; R++) {
        int any = 0;
        for (int x = 0; x < 512 && !any; x += 2) { int c = plane_pixel(base, x, R & 511); if (c && c != skyidx) any = 1; }
        if (any) break;
    }
    k->rkey = key; k->rres = R;
    return R;
}
/* the plane row right above R is a full row of the sky colour, and it is shown (R below the first
   row shown, R0): the object's top is its own (the art has sky above it), not a cut. The game's
   first lines can still show it a line or two from the top while the camera goes down; a cap there
   stacked the object's first rows, mirrored, onto its real top (a small light block over a cloud). */
static int sky_own_top(int R, int R0, int skyidx)
{
    int n;
    return R > R0 && b_dominant(R - 1, &n) == skyidx && n >= 120;
}

/* ---- menus: a box filling the view (AUTOMATIC / MANUAL) grows up to the top of the screen ----
 * The box's own rows stay 1:1 (top edge, text, bottom edge); the extra height is checker and
 * frame, continued in their own pattern (checker every 2 tile rows, frame every 3). Those rows do
 * not exist in the plane: the DS writes them (6 tile rows, one full period) into plane-A map rows
 * the game leaves empty, in the screen's own engine, and points the extra lines at them. */
static s8 box_syn_row[2] = {-1, -1};          /* first DS map tile row holding the synthetic rows */
static u8 box_on[2];
static u32 box_syn_key[2];
static void box_put(int e, int ty, int tx, u16 out, u16 mdent)
{
    int mi = map_index(ty, tx);
    if (!eng_txt[e]) { mapw(e, MAP_A + mi * 2, out); return; }
    int hi = mdent & 0x8000;
    if (!bsplit_on[e]) mapw(e, MAP_A + mi * 2, hi ? out : 0);
    mapw(e, MAP_N + mi * 2, hi ? 0 : out);
}
static void box_release(int s)
{
    if (box_syn_row[s] < 0) return;
    for (int r = box_syn_row[s]; r < box_syn_row[s] + 6; r++)
        for (int c = 0; c < 64; c++) box_put(s, r, c, PA.dsent[r * 64 + c], PA.shadow[r * 64 + c]);
    box_syn_row[s] = -1; box_syn_key[s] = 0;
}
/* the box: tile rows t0..t0+10, solid over the same columns, shown 1:1 on consecutive view lines
   from line *lt (negative while it drops in from above) */
static int box_row_solid(u32 abase, int t, int c0, int *f, int *l)
{
    int n = 0; *f = -1; *l = -1;
    for (int x = 0; x < 32; x++) if (!md_tile_empty(pl_ent(abase, t, c0 + x) & 0x7FF)) { n++; if (*f < 0) *f = x; *l = x; }
    return n >= 12 && n >= *l - *f;
}
#ifdef DBG_BOX
volatile int dbg_box[2][8];
#endif
static int box_c0, box_c1;                    /* plane columns of the last box found */
static int box_cl;                            /* the box's own first column (also when the crop cuts it) */
static int box_jt, box_jb;                    /* view lines where the box shows (first, last) */
static s16 box_ld[2][193]; static u32 box_ld_key[2];   /* [screen][DS line] MD view line whose colours a stretched box line uses (-1 none) */
#ifdef DBG_BOX
volatile int dbg_bw[2][8]; static int dbg_s;
#define BW(k, v) (dbg_bw[dbg_s][k] = (v))
#else
#define BW(k, v) ((void)0)
#endif
#ifdef DBG_BOX
volatile int dbg_rows[2][48], dbg_hs[2][48];
#endif
static int box_detect(u32 abase, const int *rowA, const int *hA, int CX, int *lt)
{
    BW(0, 0);
#ifdef DBG_BOX
    for (int q = 0; q < 48; q++) { dbg_rows[dbg_s][q] = rowA[q]; dbg_hs[dbg_s][q] = hA[q]; }
#endif
    for (int i = 0; i < 88; i = i ? i + 8 : 4) {     /* (line 0 too: the box's last lines coming in at the top) */
        int c0 = ((CX - hA[i]) >> 3) & 63, f0, l0, f, l, tm = (rowA[i] >> 3) & 63;
        if (!box_row_solid(abase, tm, c0, &f0, &l0)) continue;
        int pal = (pl_ent(abase, tm, c0 + (f0 + l0) / 2) >> 13) & 3;
        int t0 = tm, t1 = tm;
        while (t1 - t0 < 11 && box_row_solid(abase, (t0 - 1) & 63, c0, &f, &l) && f == f0 && l == l0 && ((pl_ent(abase, (t0 - 1) & 63, c0 + (f0 + l0) / 2) >> 13) & 3) == pal) t0--;
        while (t1 - t0 < 11 && box_row_solid(abase, (t1 + 1) & 63, c0, &f, &l) && f == f0 && l == l0 && ((pl_ent(abase, (t1 + 1) & 63, c0 + (f0 + l0) / 2) >> 13) & 3) == pal) t1++;
        if (t1 - t0 != 10) { BW(0, 100 + i); BW(1, t1 - t0); return -1; }
        t0 &= 63;
        /* the lines showing the box: its rows going down (the game squashes it while it bounces,
           skipping lines), all at one horizontal scroll */
        int r0 = t0 * 8, in = (rowA[i] - r0) & 511;
        if (in > 87) { BW(0, 200 + i); return -1; }
        int jt = i, jb = i;
        while (jt > 0 && hA[jt - 1] == hA[i]) { int y = (rowA[jt - 1] - r0) & 511, yn = (rowA[jt] - r0) & 511; if (y > 87 || y >= yn) break; jt--; }
        /* (its own rows going straight on are the box whatever the line's scroll: the CPU's view,
           every other frame, gets the scroll of the scene below it from 4 lines too early) */
        while (jb < 87) {
            int y = (rowA[jb + 1] - r0) & 511, yp = (rowA[jb] - r0) & 511;
            if (y > 87 || y <= yp || (hA[jb + 1] != hA[i] && y != yp + 1)) break;
            jb++;
        }
        int yt = (rowA[jt] - r0) & 511, yb = (rowA[jb] - r0) & 511;
        /* dropping in at the view's top it is the box too with only its last line or two showing,
           and with its last few lines left out (the CPU's view, every other frame: the game ends it
           4 lines early there); else for that picture the plane's rows above the view would show
           all of it there */
        int dropin = jt == 0 && yb >= 79;
        BW(2, jt); BW(3, jb); BW(4, yt); BW(5, yb); BW(6, i);
        if ((jt > 0 && yt != 0) || (jb < 87 && yb != 87 && !dropin) || (jb - jt < 3 && !dropin)) { BW(0, 300 + i); return -1; }
        int L = jt - yt;                                             /* view line of the box's first row */
        /* edges a few tiles repeated, inside mostly a repeated pattern (a map or a picture is many tiles) */
        for (int k = 0; k < 2; k++) {
            int t = (k ? t0 + 10 : t0) & 63; u16 seen[12]; int ns = 0;
            for (int x = f0; x <= l0; x++) {
                u16 e = pl_ent(abase, t, c0 + x) & 0x7FF; int q = 0;
                while (q < ns && seen[q] != e) q++;
                if (q == ns) { if (ns == 12) { BW(0, 400 + i); return -1; } seen[ns++] = e; }
            }
        }
        {   static u8 cnt[2048]; int tot = 0, rep = 0;
            for (int t = t0 + 1; t <= t0 + 9; t++) for (int x = f0; x <= l0; x++) cnt[pl_ent(abase, t & 63, c0 + x) & 0x7FF] = 0;
            for (int t = t0 + 1; t <= t0 + 9; t++) for (int x = f0; x <= l0; x++) { int e = pl_ent(abase, t & 63, c0 + x) & 0x7FF; if (cnt[e] < 255) cnt[e]++; }
            for (int t = t0 + 1; t <= t0 + 9; t++) for (int x = f0; x <= l0; x++) { tot++; rep += cnt[pl_ent(abase, t & 63, c0 + x) & 0x7FF] >= 4; }
            if (rep * 3 < tot) { BW(0, 500 + i); return -1; }   /* the MANUAL box: a big digit over the checker */
        }
        *lt = L; box_jt = jt; box_jb = jb; box_c0 = (c0 + f0) & 63; box_c1 = (c0 + l0) & 63;
        {   /* the box's left edge where the crop cuts it: the plane columns go on left to the empty ones */
            int cl = box_c0, n = 0;
            while (n < 63 && !md_tile_empty(pl_ent(abase, t0, (cl - 1) & 63) & 0x7FF)) { cl = (cl - 1) & 63; n++; }
            box_cl = cl;
        }
        return t0;
    }
    return -1;
}
static int box_build(int s, int t0)
{
    /* map rows the game leaves empty, away from the transparent row the extensions use
       (the last choice is kept while it stays free) */
    int tr = (transp_row_a >> 3) & 63, S0 = -1;
    for (int pass = 0; pass < 2 && S0 < 0; pass++)
        for (int r = pass ? 58 : box_syn_row[s]; r >= 0 && S0 < 0; r--) {
            int ok = 1;
            for (int q = r; q < r + 6 && ok; q++) {
                if (q == tr || (q >= t0 - 1 && q <= t0 + 11)) { ok = 0; break; }
                for (int c = 0; c < 64; c++) if (PA.shadow[q * 64 + c] & 0x7FF) { ok = 0; break; }
            }
            if (ok) S0 = r;
            if (!pass) break;                               /* first pass: only the current rows */
        }
    if (S0 < 0) { box_release(s); return -1; }
    u32 key = (u32)t0 | ((u32)S0 << 8);
    for (int r = t0; r <= t0 + 10; r++) for (int c = 0; c < 64; c++) key = (key ^ PA.shadow[(r & 63) * 64 + c]) * 16777619u;
    if (box_syn_row[s] == S0 && box_syn_key[s] == key) return S0;
    if (box_syn_row[s] >= 0 && box_syn_row[s] != S0) box_release(s);
    /* pattern tiles: the ones repeated across the box interior (text tiles are one-offs) */
    static u8 cnt[2048]; memset(cnt, 0, sizeof(cnt));
    for (int r = t0 + 1; r <= t0 + 9; r++) for (int c = 0; c < 64; c++) { int t = PA.shadow[(r & 63) * 64 + c] & 0x7FF; if (t && cnt[t] < 255) cnt[t]++; }
    u8 inbox[64];                                     /* columns the box covers (all its interior rows drawn) */
    static s8 first[64][11];                          /* [column][phase: 0..5 mod 6, 6..7 mod 2, 8..10 mod 3] first pattern row */
    for (int c = 0; c < 64; c++) {
        int n = 0;
        memset(first[c], -1, 11);
        for (int r = t0 + 1; r <= t0 + 9; r++) {
            int t = PA.shadow[(r & 63) * 64 + c] & 0x7FF, k = r - t0 - 1;
            n += t != 0;
            if (t && cnt[t] >= 4) {
                if (first[c][k % 6] < 0) first[c][k % 6] = (s8)r;
                if (first[c][6 + (k & 1)] < 0) first[c][6 + (k & 1)] = (s8)r;
                if (first[c][8 + k % 3] < 0) first[c][8 + k % 3] = (s8)r;
            }
        }
        inbox[c] = n == 9;
    }
    static const s8 dcs[5] = {0, -2, 2, -4, 4};
    for (int j = 0; j < 6; j++)
        for (int c = 0; c < 64; c++) {
            if (!inbox[c]) { box_put(s, S0 + j, c, 0, 0); continue; }
            int src = -1;
            for (int ci = 0; ci < 5 && src < 0; ci++) {
                int cc = (c + dcs[ci]) & 63;
                if (!inbox[cc]) continue;
                int r = first[cc][j];
                if (r < 0) r = first[cc][6 + (j & 1)];
                if (r < 0) r = first[cc][8 + j % 3];
                if (r >= 0) src = (r & 63) * 64 + cc;
            }
            if (src < 0) src = ((t0 + 1 + j) & 63) * 64 + c;
            box_put(s, S0 + j, c, PA.dsent[src], PA.shadow[src]);
        }
    box_syn_row[s] = (s8)S0; box_syn_key[s] = key;
    return S0;
}

/* ---- menus: a wallpaper the game draws only where the MD view needs it ----
 * Behind a box the plane holds no wallpaper; the DS's taller screen shows those cells beside the
 * box in the rows it repeats above and below. They are filled in the DS map from the pattern
 * itself (one period up and its shift to the left), only while the game leaves them empty. */
#define WALL_MAX 1024
static u8 wall_on[2];
static u16 wall_cells[2][WALL_MAX]; static int wall_n[2]; static u32 wall_key[2];
static void wall_put(int i, u16 out)
{
    int mi = map_index(i >> 6, i & 63);
    mapw(0, PB.mapoff + mi * 2, out); mapw(1, PB.mapoff + mi * 2, out);
}
static void wall_unfill(int s)
{
    for (int k = 0; k < wall_n[s]; k++) { int i = wall_cells[s][k]; wall_put(i, PB.dsent[i]); }
    wall_n[s] = 0; wall_key[s] = 0;
}
static void wall_fill(int s, const int *rowB, const int *hB, int CX, int pB, int cB, int bc0, int bc1)
{
    int c0 = ((CX - hB[44]) >> 3) & 63;
    u32 key = 0x811C9DC5u ^ (u32)c0 ^ ((u32)pB << 8) ^ ((u32)cB << 12) ^ ((u32)(bc0 + 1) << 16) ^ ((u32)bc1 << 24);
    for (int i = 0; i < 88; i += 8) key = (key ^ (u32)(rowB[i] >> 3)) * 16777619u;
    key ^= sky_rows_hash(bbase_cur, rowB[0], rowB[87]) * 3u;
    if (key == wall_key[s]) return;
    wall_unfill(s);
    wall_key[s] = key;
    u8 rows[64]; memset(rows, 0, sizeof(rows));
    for (int i = 0; i < 88; i++) rows[(rowB[i] >> 3) & 63] = 1;
    /* "bad" cells: empty, or under the box where they do not fit the pattern (the game can leave
       old pictures there, hidden on the MD; often it is the wallpaper itself, still good) */
    #define WENT(r, c) PB.shadow[(((r) & 63) * 64) + ((c) & 63)]
    #define WEMPTY(r, c) (!(WENT(r, c) & 0x7FF))
    #define WUNDER(c) (bc0 >= 0 && ((((c) - bc0) & 63) <= ((bc1 - bc0) & 63)))
    #define WEQ(r, c, r2, c2) (!WEMPTY(r2, c2) && WENT(r2, c2) == WENT(r, c))
    #define WFITS(r, c) ((ph && (WEQ(r, c, r, (c) - ph) || WEQ(r, c, r, (c) + ph))) || WEQ(r, c, (r) - pB, (c) - cB) || WEQ(r, c, (r) + pB, (c) + cB))
    #define WBAD(r, c) (WEMPTY(r, c) || (WUNDER(c) && !WFITS(r, c)))
    /* the pattern's period across: from a row of genuine wallpaper (away from the box, else anywhere) */
    int ph = 0, rr = (rowB[44] >> 3) & 63;
    for (int pass = 0; pass < 2 && !ph; pass++)
        for (int p = 2; p <= 16 && !ph; p++) {
            int n = 0, ok = 1;
            for (int x = -8; x < 40 && ok; x++) {
                int c = c0 + x;
                if (WEMPTY(rr, c) || WEMPTY(rr, c + p) || (!pass && (WUNDER(c) || WUNDER(c + p)))) continue;
                if (WENT(rr, c) != WENT(rr, c + p)) ok = 0; else n++;
            }
            if (ok && n >= 6) ph = p;
        }
    for (int r = 0; r < 64; r++) if (rows[r])
        for (int x = -5; x < 38; x++) {
            int c = (c0 + x) & 63, i = r * 64 + c;
            if (!WBAD(r, c) || wall_n[s] >= WALL_MAX) continue;
            int j = -1;
            if (ph) for (int k = 1; k <= 8 && j < 0; k++) {          /* along the row, whole periods */
                if (!WBAD(r, c - k * ph)) j = r * 64 + ((c - k * ph) & 63);
                else if (!WBAD(r, c + k * ph)) j = r * 64 + ((c + k * ph) & 63);
            }
            for (int k = 1; k <= 4 && j < 0; k++) {                   /* else along the diagonal, from rows the view shows */
                int ru = (r - k * pB) & 63, rd = (r + k * pB) & 63;       /* (others hold the panel, other pictures) */
                if (rows[ru] && !WBAD(ru, c - k * cB)) j = ru * 64 + ((c - k * cB) & 63);
                else if (rows[rd] && !WBAD(rd, c + k * cB)) j = rd * 64 + ((c + k * cB) & 63);
            }
            if (j < 0) continue;
            wall_cells[s][wall_n[s]++] = (u16)i;
            wall_put(i, PB.dsent[j]);
        }
    #undef WENT
    #undef WEMPTY
    #undef WUNDER
    #undef WEQ
    #undef WFITS
    #undef WBAD
}

static u64 rows_mask(int r0, int r1)          /* tile rows covering plane pixel rows r0..r1 */
{
    u64 m = 0;
    for (int r = r0 & ~7; r <= r1; r += 8) m |= 1ull << ((r >> 3) & 63);
    return m;
}
static u64 brow_pending[2];                   /* plane B tile rows written since this screen was built */
static u8 btile_chg[2][2048 / 8];             /* [screen] plane B tiles whose pixels changed since last checked */
static u8 btile_any[2];
static int rows_use_changed_tiles(int s, u64 rows)   /* do these plane B tile rows show a tile drawn since? */
{
    if (!btile_any[s]) return 0;
    int hit = 0;
    for (int r = 0; r < 64 && !hit; r++) if (rows & (1ull << r))
        for (int c = 0; c < 64; c++) { int t = pl_ent(bbase_cur, r, c) & 0x7FF; if (btile_chg[s][t >> 3] & (1 << (t & 7))) { hit = 1; break; } }
    memset(btile_chg[s], 0, sizeof(btile_chg[s])); btile_any[s] = 0;
    return hit;
}
/* ---- title attract: car profile layout ---- */
static int profile_detect(int s, u32 abase, const int *rowA, const int *hA)
{
    {   /* quick reject on the middle line: photo columns filled, column 24 empty */
        int i = 44, n = 0;
        if (!md_tile_empty(pl_ent(abase, rowA[i] >> 3, ((24 * 8 + 4 - hA[i]) & 511) >> 3) & 0x7FF)) return 0;
        for (int c = 4; c < 24; c += 4) n += !md_tile_empty(pl_ent(abase, rowA[i] >> 3, ((c * 8 + 4 - hA[i]) & 511) >> 3) & 0x7FF);
        if (n < 4) return 0;
    }
    int photo = 0, text = 0;
    for (int i = 4; i < 88; i += 8) {
        int n = 0, t = 0;
        for (int c = 0; c < 40; c++) {
            int px = (c * 8 + 4 - hA[i]) & 511;
            int ne = !md_tile_empty(pl_ent(abase, rowA[i] >> 3, px >> 3) & 0x7FF);
            if (c >= 2 && c <= 23) n += ne;
            else if (c == 24 || c == 39) { if (ne) return 0; }
            else if (c >= 25) t += ne;
        }
        if (n >= 18) photo++;
        if (t) text++;
    }
    if (photo < 8) return 0;
    if (!text && transp_a_ok) {         /* nothing beside it: the MANUAL box, not a photo? */
        int lt; if (box_detect(abase, rowA, hA, crop_cur[s], &lt) >= 0) return -1;
    }
    return 1;
}

/* ---- attract: car profiles with the user's pictures ----
 * The game's photo is recognised by its tile pictures; the picture (256x136, 32x17 tiles of 16
 * colours, 11 palettes in BG palette lines 4..14) is a layer of its own on BG3 (MAP_P, tiles from
 * TIL_N: the race's near-road texture, rebuilt when the race needs it). The car name (sprites) sits
 * in the top-left corner over it; the spec sheet (plane A text) is rebuilt in the same layer, in two
 * columns over the checker below the picture. The picture follows the game's fade of the photo. */
#ifdef LOADSTATE
#define MP_ONLY_FIRST
#endif
#include "car_pics.h"
#define MP_T0    2                            /* first picture tile (4bpp, TIL_N; 0-1 = the 8bpp blank tile) */
#define MP_G0    (MP_T0 + MP_TW * MP_TH)      /* tiles for the sheet's letters */
#define MP_GN    64
#define MP_PAL0  4
static const u32 mp_sigs[9] = {      /* photo signatures (see mp_sig), in the game's car order */
    0xB751B3D5u, 0x923005F8u, 0x2899B115u, 0xB8840EC0u, 0x2CAD082Du,   /* Mad Power, Easy Handling, Quick Reactor, Road Monster, Wild Chaser */
    0xE759FF54u, 0x8E6388E5u, 0xE74E7196u, 0x7CAEC8B8u,                /* Speed Buster, Smooth Operator, Bad Boy, Virtua Formula */
};
#define MP_V0    2                            /* picture lines shown: MP_V0 .. MP_V0 + MP_SH - 1 */
#define MP_SH    132
#define MP_TXT   135                          /* first DS line of the sheet (3 rows of text) */
static u8 mp_full[2], mp_pub[2][2], mp_live[2], mp_prev[2];
static u16 mp_pal_pub[2][2][MP_NPAL * 16];
static s16 mp_nx0[2], mp_ny0[2];
static u16 mp_gmd[2][MP_GN]; static int mp_gn[2];
volatile u32 mp_dbg[2][4];
static u32 mp_sig(u32 abase, const int *rowA, const int *hA)
{
    const u32 *vr = (const u32 *)md.vdp.vram;
    u32 sum = 0;
    for (int i = 4; i < 88; i += 8) {
        u32 h = 2166136261u;
        for (int c = 2; c < 24; c++) {
            int t = pl_ent(abase, rowA[i] >> 3, ((c * 8 + 4 - hA[i]) & 511) >> 3) & 0x7FF;
            const u32 *q = vr + t * 8;
            for (int k = 0; k < 8; k++) h = (h ^ q[k]) * 16777619u;
        }
        sum += h;
    }
    return sum;
}
static int mp_glyph(int s, int t)
{
    for (int g = 0; g < mp_gn[s]; g++) if (mp_gmd[s][g] == t) return MP_G0 + g;
    if (mp_gn[s] >= MP_GN) return 0;
    int g = mp_gn[s]++;
    mp_gmd[s][g] = (u16)t;
    memcpy((u8 *)(s ? BG_GFX_SUB : BG_GFX) + TIL_N + (MP_G0 + g) * 32, conv[t], 32);
    return MP_G0 + g;
}
static void mp_compose(int s, const int *rowA, const int *hA)
{
    u16 *m = (u16 *)((u8 *)(s ? BG_GFX_SUB : BG_GFX) + MAP_P);
    if (mp_up[s] != mp_on[s]) {               /* the picture into this engine (the menu does not use the near road) */
        int id = mp_on[s] - 1;
        u8 *tb = (u8 *)(s ? BG_GFX_SUB : BG_GFX) + TIL_N;
        memset(tb, 0, MP_T0 * 32);
        memcpy(tb + MP_T0 * 32, mp_tiles[id], sizeof(mp_tiles[id]));
        for (int k = 0; k < MP_TW * MP_TH; k++) m[k] = (u16)((MP_T0 + k) | ((MP_PAL0 + mp_tpal[id][k]) << 12));
        memset(m + MP_TW * MP_TH, 0, (1024 - MP_TW * MP_TH) * 2);
        mp_up[s] = mp_on[s]; mp_gn[s] = 0;
        near_dirty = 1; sky_colour = -1;
    }
    for (int g = 0; g < mp_gn[s]; g++)        /* letters: refreshed (cheap) */
        memcpy((u8 *)(s ? BG_GFX_SUB : BG_GFX) + TIL_N + (MP_G0 + g) * 32, conv[mp_gmd[s][g]], 32);
    /* sheet rows of the photo view (tile rows 4, 5, 6, 8, 9: LENGTH, WIDTH, HEIGHT, TRANSMISSION,
       the gearbox) -> {map row, map column} */
    static const u8 R[5] = {4, 5, 6, 8, 9}, MR[5] = {17, 17, 18, 18, 19}, MC[5] = {1, 17, 1, 17, 17};
    u32 abase = (md.vdp.reg[2] & 0x38) << 10;
    for (int k = 0; k < 5; k++) {
        int i = R[k] * 8 + 4;
        for (int c = 0; c < 14; c++) {
            u16 e = pl_ent(abase, rowA[i] >> 3, (((25 + c) * 8 + 4 - hA[i]) & 511) >> 3);
            int t = e & 0x7FF; u16 out = 0;
            if (t > 0 && t < 0x30 && !md_tile_empty(t)) {   /* the font only (between two cars the game fills the view with a solid tile) */
                int g = mp_glyph(s, t);
                if (g) out = (u16)(g | (((e >> 13) & 3) << 12) | ((e & 0x0800) ? 0x0400 : 0) | ((e & 0x1000) ? 0x0800 : 0));
            }
            int mc = MC[k] + c; if (mc > 31) continue;
            u32 off = MAP_P + (MR[k] * 32 + mc) * 2;
            if (m[MR[k] * 32 + mc] != out) mapw(s, off, out);
        }
    }
}
static int mp_maxc(int top)                   /* brightest component of the game photo's colours (0..31) */
{
    int mx = 0; u16 p[64];
    for (int k = 20; k <= 68; k += 24) {
        pal_at(top + k, p);
        for (int j = 4; j < 16; j++) {
            int c = p[j], r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
            if (r > mx) mx = r; if (g > mx) mx = g; if (b > mx) mx = b;
        }
    }
    return mx;
}
static void mp_palette(int s, int top)
{
    int mx = mp_maxc(top), id = mp_on[s] - 1;
    if (mx >= 31) mp_full[s] = 1;
    mp_dbg[s][1] = (u32)mx | ((u32)mp_full[s] << 8);
    /* fading in, the game raises a ceiling on every component; fading out, it takes the same amount off all */
    int k = 31 - mx;
    u16 *o = mp_pal_pub[wb][s];
    for (int q = 0; q < MP_NPAL * 16; q++) {
        int c = mp_pal[id][q >> 4][q & 15], r = c & 31, g = (c >> 5) & 31, b = (c >> 10) & 31;
        if (k > 0) {
            if (mp_full[s]) { r = r > k ? r - k : 0; g = g > k ? g - k : 0; b = b > k ? b - k : 0; }
            else { if (r > mx) r = mx; if (g > mx) g = mx; if (b > mx) b = mx; }
        }
        o[q] = (u16)(r | (g << 5) | (b << 10));
    }
}
static void profile_build(int s, line_regs_t *T, int top, const int *rowA, const int *rowB, const int *hA, const int *hB)
{
    u32 abase = (md.vdp.reg[2] & 0x38) << 10;
    const u8 *v = md.vdp.vram;
    u8 keep[88]; memset(keep, 0, sizeof(keep));
    for (int i = 0; i < 88; i++)                              /* sheet lines: plane A text right of the photo */
        for (int c = 25; c < 39 && !keep[i]; c++) {
            int px = (c * 8 + 4 - hA[i]) & 511;
            if (!md_tile_empty(pl_ent(abase, rowA[i] >> 3, px >> 3) & 0x7FF)) keep[i] = 1;
        }
    {   /* ... and the car name (sprites) */
        u32 sat = (md.vdp.reg[5] & 0x7F) << 9; int link = 0;
        mp_nx0[s] = 999; mp_ny0[s] = 999;
        for (int k = 0; k < 80; k++) {
            const u8 *e = &v[sat + link * 8];
            int y = (rd16(e) & 0x3FF) - 128, h = ((e[2] & 3) + 1) * 8, x = (rd16(e + 6) & 0x1FF) - 128;
            int view = md.sat_view[link] != 0xFF ? md.sat_view[link] : (y >= 104);
            if (view == s && x >= PROF_X0 && x < 320) {
                if (x < mp_nx0[s]) mp_nx0[s] = (s16)x;
                if (y - top < mp_ny0[s]) mp_ny0[s] = (s16)(y - top);
            }
            if (view == s && x >= PROF_X0 && x < 320)
                for (int l = y - top; l < y - top + h; l++) if (l >= 0 && l < 88) keep[l] = 1;
            link = e[3] & 0x7F; if (!link) break;
        }
    }
    int n = 0; for (int i = 0; i < 88; i++) n += keep[i];
    int d = n < PROF_VT ? (PROF_VT - n) / 2 : 0;              /* sheet block centred above the photo */
    for (int i = 0; i < 88; i++) prof_map[s][i] = (s8)((keep[i] && d < PROF_VT) ? d++ : -1);
    /* checker for the rest: same view lines, period found on the checker columns (MD x 192..) */
    int pB = 0, cB = 0, Q = 0;
    int cxk = PROF_X0 + hB[0];
    int perB = find_period(s, 1, (md.vdp.reg[4] & 7) << 13, rowB, hB, 87, cxk, &pB, &cB);
    {   /* horizontal period of the checker */
        u32 bb = (md.vdp.reg[4] & 7) << 13; int t = rowB[44] >> 3, c0 = ((cxk - hB[44]) >> 3) & 63;
        for (int q = 1; q <= 8 && !Q; q++) {
            int ok = 1;
            for (int x = 0; x < 16 && ok; x++) if (pl_ent(bb, t, c0 + x) != pl_ent(bb, t, c0 + x + q)) ok = 0;
            if (ok) Q = q * 8;
        }
    }
    for (int dd = 0; dd < 193; dd++) prof_src[s][dd] = -1;
    for (int dd = 0; dd < 193; dd++) {
        int i = dd - PROF_VT;
        if (i >= 0 && i < 88 && !mp_on[s]) {                  /* view band: the photo */
            T[dd].bg1h = (u16)((PROF_CX - hA[i]) & 511); T[dd].bg1v = (u16)((rowA[i] - dd) & 511);
            T[dd].bg2h = (u16)((PROF_CX - hB[i]) & 511); T[dd].bg2v = (u16)((rowB[i] - dd) & 511);
            continue;
        }
        /* outside: checker continued (same phase as the view), shifted by whole periods into its columns */
        int ib = 44, nsh = 0;
        if (i >= 0 && i < 88) ib = i;                         /* (car picture) the view's own checker */
        else if (perB) {
            int P = pB * 8;
            if (i < 0) { int k = -i, nn = (k + P - 1) / P; ib = nn * P - k; nsh = nn * cB * 8; }
            else { int k = i - 87, nn = (k + P - 1) / P; ib = 87 + k - nn * P; nsh = -nn * cB * 8; }
        }
        int h = (PROF_CX - hB[ib] + nsh) & 511;
        if (Q) { while (h < PROF_X0) h += Q; while (h >= PROF_X0 + Q) h -= Q; }
        T[dd].bg2h = (u16)h; T[dd].bg2v = (u16)((rowB[ib] - dd) & 511);
        if (dd < VIEW_H) prof_src[s][dd] = (s16)(top + ib);   /* (not the panel's lines: its colours are its own) */
        T[dd].bg1h = 0; T[dd].bg1v = (u16)((transp_row_a - dd) & 511);
    }
    for (int i = 0; i < 88; i++) {                            /* the moved sheet (plane A, above the photo) */
        int dd = prof_map[s][i]; if (dd < 0) continue;
        T[dd].bg1h = (u16)((PROF_SX - hA[i]) & 511); T[dd].bg1v = (u16)((rowA[i] - dd) & 511);
    }
    for (int dd = 0; dd < 193; dd++) { T[dd].bg3h = T[dd].bg1h; T[dd].bg3v = T[dd].bg1v; }
    if (mp_on[s]) {                                           /* car picture: BG3 = picture + sheet, plane A off */
        for (int dd = 0; dd < 193; dd++) {
            T[dd].bg1h = 0; T[dd].bg1v = (u16)((transp_row_a - dd) & 511);
            T[dd].bg3h = 0;
            T[dd].bg3v = (u16)(dd < MP_SH ? MP_V0 : (dd >= MP_TXT && dd < MP_TXT + 24) ? MP_TH * 8 - MP_TXT : 60);
        }
        mp_compose(s, rowA, hA);
        mp_palette(s, top);
    }
}

/* The control setup screen (OPTIONS > CONTROL): the game fades the bottom view's car photo out and
   shows player 2's copy of the screen there, over the checker. The DS's player 2 is the computer:
   the bottom screen shows the checker alone, over all of it, fading in where the photo faded out.
   It stays until the photo comes back (the game shows it again after the screen is left), then
   fades out and the photo layout takes over. */
#define CHK_VT 36                                     /* DS line of the view's first line (88-line band centred above the panel) */
static u8 chk_on[2], chk_lv[2], chk_out[2], chk_pub[2][2];
static u32 chk_last[2];
static int ctl_text(int s, u32 ab, const int *rowA, const int *hA)
{   /* player 2's CONTROL label (MD x 40) on one of the view's lines */
    static const u8 W[7] = {0x0D, 0x19, 0x18, 0x1E, 0x1C, 0x19, 0x16};
    (void)s;
    for (int i = 0; i < 88; i += 4) {
        int ok = 1;
        for (int k = 0; k < 7 && ok; k++) {
            int px = ((5 + k) * 8 + 4 - hA[i]) & 511;
            if ((pl_ent(ab, rowA[i] >> 3, px >> 3) & 0x7FF) != W[k]) ok = 0;
        }
        if (ok) return 1;
    }
    return 0;
}
static void checker_build(int s, line_regs_t *T, int top, const int *rowB, const int *hB)
{
    u32 bb = (md.vdp.reg[4] & 7) << 13;
    int pB = 0, cB = 0, Q = 0;
    int perB = find_period(s, 1, bb, rowB, hB, 87, PROF_X0 + hB[0], &pB, &cB);
    {   int t = rowB[44] >> 3, c0 = (PROF_X0 >> 3) & 63;   /* horizontal period of its columns (plane x 192..) */
        for (int q = 1; q <= 8 && !Q; q++) {
            int ok = 1;
            for (int x = 0; x < 16 && ok; x++) if (pl_ent(bb, t, c0 + x) != pl_ent(bb, t, c0 + x + q)) ok = 0;
            if (ok) Q = q * 8;
        }
    }
    int P = perB ? pB * 8 : 88;
    for (int dd = 0; dd < 193; dd++) {
        int i = dd - CHK_VT, ib = i, nsh = 0;
        if (i < 0) { int k = -i, nn = (k + P - 1) / P; ib = nn * P - k; nsh = perB ? nn * cB * 8 : 0; }
        else if (i > 87) { int k = i - 87, nn = (k + P - 1) / P; ib = 87 + k - nn * P; nsh = perB ? -nn * cB * 8 : 0; }
        if (ib < 0) ib = 0; if (ib > 87) ib = 87;
        int h = (CROP_X - hB[ib] + nsh) & 511;               /* plane x of the DS's left edge, kept in the checker's columns */
        if (Q) { while (h < PROF_X0) h += Q; while (h >= PROF_X0 + Q) h -= Q; }
        T[dd].bg2h = (u16)h; T[dd].bg2v = (u16)((rowB[ib] - dd) & 511);
        T[dd].bg1h = 0; T[dd].bg1v = (u16)((transp_row_a - dd) & 511);
        T[dd].bg3h = T[dd].bg1h; T[dd].bg3v = T[dd].bg1v;
        prof_src[s][dd] = (s16)(dd < VIEW_H ? top + ib : -1);
    }
}


/* ---- the end-of-race map beyond the game's 13 rows ----
 * The game copies 13 rows x 41 columns of its map around the camera from the ROM into the planes
 * (one copy per view): enough for the MD's 88-line view, while the DS screen is taller. The rows
 * next to the view come from the same map in the ROM, written into plane rows the game leaves
 * empty, each screen in its own engine. Past the map's edge: the sea. Where the game keeps the
 * maps (this ROM's code at 0xD668, 0xD770, 0xD782): plane B by the map number at FFB5E2 from the
 * tables at 0xD752 (row length) and 0xD75C (address); plane A at 0xF7DEC (world map) or at 0xFBD10 /
 * 0xFD702 (the two pictures of the animated zoomed map). Entries carry +0x130 in VRAM. Where the
 * map is found is read from the plane itself (rows matched against the ROM), not from the game's
 * variables, so it is always the picture the plane holds. */
#define SYN0  8                              /* plane rows 8..23 (rows 0..5 of plane B hold other things here) */
#define SYN_N 16
#define MAPC  41                             /* columns the game puts in the plane */
static u8 mapx_on[2], syn_any[2];
static u8 mx_world[2], mx_known[2];          /* the plane holds the world map (map 0), as read from its rows; known for a few frames */
static u16 syn_md[2][2][SYN_N][64];          /* [engine][0 plane A, 1 plane B][row][column]: MD entry written, 0 none */
static u16 syn_ds[2][2][SYN_N][64];
static s16 syn_rq[2][2][SYN_N], syn_ca[2][2][SYN_N], syn_cb[2][2][SYN_N];   /* map row held, map columns held */
static u32 syn_src[2][2][SYN_N];
typedef struct { u32 base; int stride, rows, y0, sc, ok; } mx_t;
static mx_t mx_last[2][2];

static int map_src(int m, int pl, int v, u32 *base, int *stride, int *rows)
{
    static const u8 nr[5] = {11, 20, 24, 27, 27};
    if (m < 0 || m > 16 || (m & 3) || v > 1) return 0;
    if (pl) { if (v) return 0; *base = ((u32)ROM16(0xD75C + m) << 16) | ROM16(0xD75E + m); *stride = ROM16(0xD752 + m / 2); *rows = nr[m >> 2]; }
    else if (m == 0) { if (v) return 0; *base = 0xF7DEC; *stride = 150; *rows = 11; }
    else if (m >= 12) { *base = v ? 0xFD702 : 0xFBD10; *stride = 246; *rows = 27; }
    else return 0;
    return *stride >= 84 && *stride <= 512 && !(*base & 1) && *base + (u32)*rows * *stride <= md.rom_size;
}
static int mapx_row_eq(u32 a, u32 pb, int R)
{
    const u8 *vr = md.vdp.vram + pb + (R & 63) * 128;
    for (int c = 0; c < MAPC; c++) if ((u16)(ROM16(a + c * 2) + 0x130) != (u16)((vr[c * 2] << 8) | vr[c * 2 + 1])) return 0;
    return 1;
}
/* the view's lines show map rows y0 + line: checked on five lines (line 44 must hold; a line whose
   scroll changes on that very frame, while the game rewrites its rows, may not) */
static int mapx_verify(u32 base, int stride, int rows, u32 pb, const int *row, int y0, int sc)
{
    static const u8 L[5] = {44, 6, 24, 64, 80};
    int n = 0;
    for (int k = 0; k < 5; k++) {
        int y = y0 + L[k];
        int ok = y >= 0 && y < rows * 8 && (y & 7) == (row[L[k]] & 7) && mapx_row_eq(base + (y >> 3) * stride + sc * 2, pb, row[L[k]] >> 3);
        if (!ok && !k) return 0;
        n += ok;
    }
    return n >= 4;
}
static int mapx_find(int m, int pl, u32 pb, const int *row, int hy0, int hsc, int full, mx_t *o)
{
    int f = row[44] & 7;
    if (hsc >= 0) for (int v = 0; v < 2; v++) {               /* near the last place first: the camera moves a little */
        u32 base; int stride, rows;
        if (!map_src(m, pl, v, &base, &stride, &rows)) continue;
        int cols = stride / 2;
        static const s8 dc[5] = {0, 1, -1, 2, -2};
        int sr0 = (hy0 + 44) >> 3;
        for (int i = 0; i < 5; i++) for (int ds = -1; ds <= 1; ds++) {
            int sc = hsc + dc[i], y0 = (sr0 + ds) * 8 + f - 44;
            if (sc >= 0 && sc + MAPC <= cols && y0 >= 0 && y0 + 87 < rows * 8 && mapx_verify(base, stride, rows, pb, row, y0, sc)) {
                o->base = base; o->stride = stride; o->rows = rows; o->ok = 1; o->y0 = y0; o->sc = sc; return 1;
            }
        }
    }
    if (full) for (int v = 0; v < 2; v++) {
        u32 base; int stride, rows;
        if (!map_src(m, pl, v, &base, &stride, &rows)) continue;
        int cols = stride / 2;
        o->base = base; o->stride = stride; o->rows = rows; o->ok = 1;
        int R44 = (row[44] >> 3) & 63;
        const u8 *vr = md.vdp.vram + pb + R44 * 128;
        u16 e0 = (u16)((vr[0] << 8) | vr[1]);
        for (int sr = 0; sr < rows; sr++) {
            int y0 = sr * 8 + f - 44;
            if (y0 < 0 || y0 + 87 >= rows * 8) continue;      /* the view lies inside the map */
            u32 ra = base + sr * stride;
            for (int sc = 0; sc + MAPC <= cols; sc++)
                if ((u16)(ROM16(ra + sc * 2) + 0x130) == e0 && mapx_row_eq(ra + sc * 2, pb, R44) && mapx_verify(base, stride, rows, pb, row, y0, sc)) { o->y0 = y0; o->sc = sc; return 1; }
        }
    }
    o->ok = 0;
    return 0;
}
static void syn_set(int e, int pl, int r, int c, u16 mdent)   /* mdent 0: back to the game's own entry */
{
    u16 *pm = &syn_md[e][pl][r][c];
    if (*pm == mdent) return;
    plane_t *p = pl ? &PB : &PA;
    int ty = SYN0 + r, i = ty * 64 + c;
    if (*pm) slot_unref(p, syn_ds[e][pl][r][c] & 0x3FF);
    u16 out, src;
    if (mdent) {
        int sl = slot_get(p, mdent & 0x7FF);
        out = (u16)(sl | ((mdent & 0x0800) ? 0x0400 : 0) | ((mdent & 0x1000) ? 0x0800 : 0) | (((mdent >> 13) & 3) << 12));
        src = mdent;
    } else { out = p->dsent[i]; src = p->shadow[i]; }
    if (pl) mapw(e, MAP_B + map_index(ty, c) * 2, out); else box_put(e, ty, c, out, src);
    *pm = mdent; syn_ds[e][pl][r][c] = out;
}
static void syn_release(int e)
{
    if (!syn_any[e]) return;
    for (int pl = 0; pl < 2; pl++) for (int r = 0; r < SYN_N; r++) { for (int c = 0; c < 64; c++) syn_set(e, pl, r, c, 0); syn_rq[e][pl][r] = -1; }
    syn_any[e] = 0;
}
/* the lines outside the view (0..EXT_TOP-1, EXT_TOP+88..): the map from the ROM, or the sea */
static void mapx_apply(int s, line_regs_t *T, const int *rowA, const int *rowB, const int *hA, const int *hB, int CX)
{
    int m = ram16(0xB5E2);
    u32 abase = (md.vdp.reg[2] & 0x38) << 10;
    static int eb = -1, rows_ok, rk_gen[2] = {-1, -1};   /* the free rows: looked at again when the planes change */
    if (rk_gen[0] != plane_gen[0] || rk_gen[1] != plane_gen[1]) {
        rk_gen[0] = plane_gen[0]; rk_gen[1] = plane_gen[1];
        eb = b_empty_row();
        rows_ok = eb >= 0 && (eb >> 3 < SYN0 || eb >> 3 >= SYN0 + SYN_N) && (transp_row_a >> 3 < SYN0 || transp_row_a >> 3 >= SYN0 + SYN_N);
        for (int r = 0; r < SYN_N && rows_ok; r++) if (!rowempty_a[SYN0 + r] || !b_empty(SYN0 + r)) rows_ok = 0;
    }
    mx_t res[2]; int got[2] = {0, 0};
    static int mx_m[2] = {-1, -1}, mx_fail[2], mx_mf[2] = {-1, -1};
    if (rows_ok) {
        mx_t *lb = &mx_last[s][1];
        got[1] = mapx_find(m, 1, bbase_cur, rowB, lb->ok ? lb->y0 : 0, lb->ok ? lb->sc : -1, 1, &res[1]);
        int mf = m;
#ifndef NO_MXZ
        /* the zoom in and out (maps 0, 4, 8, 12, 16): the game sets the next map's number a few frames
           before its rows replace the last one's in the plane, so the plane can still hold another map
           (the last one found first): that one, read from the ROM, goes on beyond the view (not the sea,
           which cut the picture at the view's last line, that line alone showing the next row's edge) */
        if (!got[1]) {
            int cand[5], nc = 0;
            if (mx_mf[s] >= 0 && mx_mf[s] != m) cand[nc++] = mx_mf[s];
            for (int dd = 4; dd <= 16; dd += 4) for (int sg = 1; sg >= -1; sg -= 2) {
                int mm = m + sg * dd;
                if (mm >= 0 && mm <= 16 && mm != mx_mf[s] && nc < 5) cand[nc++] = mm;
            }
            for (int k = 0; k < nc && !got[1]; k++) if ((got[1] = mapx_find(cand[k], 1, bbase_cur, rowB, 0, -1, 1, &res[1]))) mf = cand[k];
        }
#endif
        int found = got[1], wa = 0;
#ifndef NO_MXZ
        /* not found: the world map's plane A? (its plane B rows may carry the routes driven) */
        if (!found) { mx_t t; wa = mapx_find(0, 0, abase, rowA, 0, -1, 1, &t); }
#endif
        if (got[1]) { got[0] = mapx_find(mf, 0, abase, rowA, res[1].y0, res[1].sc, 0, &res[0]); mx_fail[s] = 0; mx_mf[s] = mf; }   /* plane A: the same place */
        else if (!wa && m == mx_m[s] && mx_last[s][1].ok && mx_fail[s] < 4) {   /* a frame caught mid-rewrite: keep the last */
            res[0] = mx_last[s][0]; res[1] = mx_last[s][1]; got[0] = res[0].ok; got[1] = 1; mx_fail[s]++; mf = mx_mf[s];
        }
#ifndef NO_MXZ
        /* which picture the plane holds, for the world map's place on the DS (MAP_UP): read from the
           rows, not from the map's number, which changes before the rows do (the world map dropped by
           MAP_UP lines for a few frames as the zoom in began, the zoomed map raised as the zoom out
           ended) */
        int known = found || wa || got[1], world = found ? mf == 0 : wa ? 1 : mf == 0;
        if (known) { mx_known[s] = 8; mx_world[s] = (u8)world; }
        else if (mx_known[s]) mx_known[s]--;
#endif
    } else if (mx_known[s]) mx_known[s]--;
    mx_m[s] = m;
    /* The rows go in by map row and the columns by map column, both as rings (plane row 8 + q % 8
       above the view, 16 + q % 8 below it; plane column X % 64), so a moving camera only writes
       the column or row that comes into sight. */
    for (int pl = 0; pl < 2; pl++) {
        mx_t *x = &res[pl];
        mx_last[s][pl] = got[pl] ? *x : mx_last[s][pl];
        if (!got[pl]) mx_last[s][pl].ok = 0;
        const int *h = pl ? hB : hA;
        int hx = got[pl] ? x->sc * 8 + CX - h[44] : 0;          /* map pixel at DS x = 0 */
        if (got[pl]) {
            plane_t *p = pl ? &PB : &PA;
            for (int r = 0; r < SYN_N; r++)
                if (p->rowchanged[SYN0 + r]) {                  /* the game wrote this row again: ours is gone */
                    for (int c = 0; c < 64; c++) if (syn_md[s][pl][r][c]) { slot_unref(p, syn_ds[s][pl][r][c] & 0x3FF); syn_md[s][pl][r][c] = 0; }
                    syn_rq[s][pl][r] = -1;
                }
            int cols = x->stride / 2, xa = hx >> 3, xb = (hx + 255) >> 3;
            if (xa < 0) xa = 0;
            if (xb > cols - 1) xb = cols - 1;
            int lastq = -99;
            for (int d = 0; d < VIEW_H; d++) {
                if (d == EXT_TOP) d = EXT_TOP + 88;
                int y = x->y0 + d - EXT_TOP;
                if (y < 0 || y >= x->rows * 8 || (y >> 3) == lastq) continue;
                int q = y >> 3, r = (d < EXT_TOP ? 0 : 8) + (q & 7);
                lastq = q;
                u32 a = x->base + (u32)q * x->stride;            /* this map row of this picture */
                s16 *ca = &syn_ca[s][pl][r], *cb = &syn_cb[s][pl][r];
                if (syn_rq[s][pl][r] != q || syn_src[s][pl][r] != a) { syn_rq[s][pl][r] = (s16)q; syn_src[s][pl][r] = a; *ca = 1; *cb = 0; }
                for (int X = xa; X <= xb; X++) if (X < *ca || X > *cb) syn_set(s, pl, r, X & 63, (u16)(ROM16(a + X * 2) + 0x130));
                int lo = *ca <= *cb && *ca < xa ? *ca : xa, hi = *ca <= *cb && *cb > xb ? *cb : xb;
                if (hi - lo > 63) { if (xb >= hi) lo = hi - 63; else hi = lo + 63; }
                *ca = (s16)lo; *cb = (s16)hi;
            }
            syn_any[s] = 1;
        }
        for (int d = 0; d < 193; d++) {
            if (d == EXT_TOP) d = EXT_TOP + 88;
            int y = got[pl] ? x->y0 + d - EXT_TOP : -1;
            int in = got[pl] && d < VIEW_H && y >= 0 && y < x->rows * 8;
            int pr = in ? (SYN0 + (d < EXT_TOP ? 0 : 8) + ((y >> 3) & 7)) * 8 + (y & 7) : pl ? eb : transp_row_a;
            if (pl) { T[d].bg2h = in ? (u16)(hx & 511) : 0; T[d].bg2v = (u16)((pr - d) & 511); }
            else    { T[d].bg1h = in ? (u16)(hx & 511) : 0; T[d].bg1v = (u16)((pr - d) & 511); }
        }
    }
    mapx_on[s] = got[1];
    if (got[1]) { ext_top[s] = EXT_TOP; ext_bot[s] = (u8)(VIEW_H - EXT_TOP - 88); }   /* planes shown all over the screen */
#ifdef DBG_MAPX
    { extern volatile int dbg_mapx[2][8]; dbg_mapx[s][0] = md.frame; dbg_mapx[s][1] = m; dbg_mapx[s][2] = rows_ok | mx_known[s] << 4 | mx_world[s] << 8; dbg_mapx[s][3] = got[1]; dbg_mapx[s][4] = res[1].y0; dbg_mapx[s][5] = res[1].sc; dbg_mapx[s][6] = got[0]; dbg_mapx[s][7] = got[1] ? (int)res[1].base : 0; }
#endif
}
#ifdef DBG_MAPX
volatile int dbg_mapx[2][8];
#endif

/* ---- the name entry after a record: the scene beyond the view ----
   The game's road scene (plane B: mountains, desert and the road, the card in high tiles over it) is
   only as tall as the view; the DS screen has more lines above and below it. Above, the mountains'
   peaks are finished and the sky opens up as over the ORIGINAL mode's invitation (the same scene):
   blue at the top, into the scene's haze at the horizon (the backdrop's colour line by line, dimmed
   with the scene when the game fades it); below, the road and the desert continue: the scene's last
   two lines widened from the road's vanishing point, plain asphalt (without the specks of the scene's
   last lines, which are taken off there too: the scene's last lines are drawn again in this layer,
   above BG1's copy of the card's last row, with the specks in the road's colour). A picture of its
   own on BG3 (MAP_P, 4bpp tiles in TIL_N, which the race's near road and the car pictures also use:
   given back when it ends). The driver and the car (sprites left of the card) a little to the right:
   more of the car on the screen. Only for the game's own scene (checked by its signature); anything
   else gets plain colours from its edges. */
#ifndef NF_SIG
#define NF_SIG  0xED9C408Eu           /* plane B's 11 tile rows x 41 columns of the scene (the card's tiles: only their places) */
#endif
#define NF_XV   92                    /* the road's vanishing point: plane x, */
#define NF_YH   16                    /* and line of the scene */
#define NF_T0   2                     /* first tile in TIL_N (0-1: the blank 8bpp tile) */
#define NF_CL0  81                    /* first line of the scene with specks: drawn again without them */
#define NF_SPR_X1 112                 /* sprites ending left of this MD x (the driver, the car): */
#define NF_SPR_DX 16                  /* moved this far right (the letters' ring starts at x 128) */
static u32 nf_key[2];
static u8 nf_skyi[2];                 /* the scene's sky colour (index) */
volatile u32 nf_dbg[2][4];
static void nf_off(int s)
{
    if (!nf_on[s]) return;
    nf_on[s] = 0; near_dirty = 1; sky_colour = -1; mp_up[s] = 0;   /* the race's near road / a car picture: drawn again */
}
static u32 nf_sig(u32 bb, int tr)
{
    const u32 *vr = (const u32 *)md.vdp.vram;
    u32 h = 2166136261u;
    for (int r = 0; r < 11; r++)
        for (int c = 0; c < 41; c++) {
            u16 e = pl_ent(bb, tr + r, c);
            if (e & 0x8000) { h = (h ^ 0x8000u) * 16777619u; continue; }   /* the card (high tiles): only where it is, not
                                                                             what it shows (the letters entered, the cursor) */
            h = (h ^ (e & 0xF800)) * 16777619u;
            const u32 *q = vr + (e & 0x7FF) * 8;
            for (int k = 0; k < 8; k++) h = (h ^ q[k]) * 16777619u;
        }
    return h;
}
static int nf_lo_pixel(u32 bb, int x, int row)    /* plane B pixel of a low tile (0: transparent or high) */
{
    if (pl_ent(bb, row >> 3, x >> 3) & 0x8000) return 0;
    return plane_pixel(bb, x & 511, row & 511);
}
static int nf_dominant(u32 bb, int row, int x0, int x1, int skip, int *second)
{
    u16 h[64]; memset(h, 0, sizeof(h));
    for (int x = x0; x < x1; x++) h[nf_lo_pixel(bb, x, row)]++;
    h[0] = 0; if (skip > 0) h[skip] = 0;
    int b = 0, b2 = 0;
    for (int k = 1; k < 64; k++) if (h[k] > h[b]) { b2 = b; b = k; } else if (h[k] > h[b2]) b2 = k;
    if (second) *second = h[b2] ? b2 : 0;
    return h[b] ? b : 0;
}
#define NF_RUNS 16
static void nf_draw(int s, u32 bb, int r0, int xs, int vt, int clean)
{
    u8 *tb = (u8 *)(s ? BG_GFX_SUB : BG_GFX) + TIL_N;
    u16 *m = (u16 *)((u8 *)(s ? BG_GFX_SUB : BG_GFX) + MAP_P);
    const int X0 = xs - 64, X1 = xs + 320;           /* plane x range looked at (a little wider than the screen) */
    /* above: the sky's colour, the mountain runs on the scene's first line and their slopes */
    int sky = nf_dominant(bb, r0, X0, X1, 0, 0), mcol = nf_dominant(bb, r0 + 2, X0, X1, sky, 0);
    nf_skyi[s] = (u8)sky;
    int ra[NF_RUNS], rb[NF_RUNS], sl[NF_RUNS], sr[NF_RUNS], nr = 0;
    for (int x = X0; x < X1 && nr < NF_RUNS; ) {
        int c = nf_lo_pixel(bb, x, r0);
        if (!c || c == sky) { x++; continue; }
        int a = x;
        while (x < X1 && (c = nf_lo_pixel(bb, x, r0)) && c != sky) x++;
        if (!nf_lo_pixel(bb, a - 1, r0) || (x < X1 && !nf_lo_pixel(bb, x, r0))) continue;   /* next to the card: not known */
        int a3 = a, b3 = x, c3;                      /* the same mountain three lines down */
        while (a3 > a - 40 && (c3 = nf_lo_pixel(bb, a3 - 1, r0 + 3)) && c3 != sky) a3--;
        while (b3 < x + 40 && (c3 = nf_lo_pixel(bb, b3, r0 + 3)) && c3 != sky) b3++;
        ra[nr] = a; rb[nr] = x;
        sl[nr] = (a - a3) * 16 / 3; if (sl[nr] < 16) sl[nr] = 16;
        sr[nr] = (b3 - x) * 16 / 3; if (sr[nr] < 16) sr[nr] = 16;
        nr++;
    }
    /* below: the road's colour and its specks (the last line, left of the card) */
    int speck = 0, road = nf_dominant(bb, r0 + 87, NF_XV - 84, NF_XV + 68, 0, &speck);
    const int c0 = clean ? vt + NF_CL0 : vt + 88;    /* first line of the scene drawn here */
    static u8 buf[8][256];
    int n = 0;
    for (int R = 0; R < 32; R++) {
        int any = 0;
        for (int y = 0; y < 8; y++) { int d = R * 8 + y; if (d < VIEW_H && (d < vt || d >= c0)) any = 1; }
        if (!any || n + 32 > 600) { for (int C = 0; C < 32; C++) m[R * 32 + C] = 0; continue; }
        for (int y = 0; y < 8; y++) {
            int d = R * 8 + y; u8 *o = buf[y];
            if (d >= VIEW_H || (d >= vt && d < c0)) { memset(o, 0, 256); continue; }
            if (d >= vt && d < vt + 88) {            /* the scene's last lines, the specks off */
                int row = (r0 + d - vt) & 511;
                for (int xd = 0; xd < 256; xd++) { int c = plane_pixel(bb, (xs + xd) & 511, row); o[xd] = (u8)(c == speck && speck ? road : c); }
                continue;
            }
            if (d < vt) {                            /* the sky, the peaks */
                int k = vt - d;
                memset(o, 0, 256);                   /* (the sky: the backdrop's gradient) */
                for (int j = 0; j < nr; j++) {
                    int a = ra[j] + k * sl[j] / 16, b = rb[j] - k * sr[j] / 16;
                    for (int x = a; x < b; x++) {
                        int xd = x - xs; if (xd < 0 || xd > 255) continue;
                        int c = nf_lo_pixel(bb, x, r0 + (k & 1));
                        if (!c || c == sky) c = nf_lo_pixel(bb, x, r0 + 2 + (k & 1));
                        if (!c || c == sky) c = mcol;
                        o[xd] = (u8)c;
                    }
                }
            } else {                                 /* the road, the desert: widened from the vanishing point */
                int ye = d - vt, ys = 86 + (ye & 1);
                int inv = ((ys - NF_YH) << 16) / (ye - NF_YH);
                int row = (r0 + ys) & 511;
                for (int xd = 0; xd < 256; xd++) {
                    int u = NF_XV + (((xs + xd - NF_XV) * inv) >> 16);
                    int c = plane_pixel(bb, u & 511, row);
                    o[xd] = (u8)(c == speck && speck ? road : c);
                }
            }
        }
        for (int C = 0; C < 32; C++) {               /* 8x8 pixels -> one 4bpp tile (the palette of its first pixel) */
            u32 *t = (u32 *)(tb + (NF_T0 + n) * 32); int pal = -1;   /* (VRAM: whole words only) */
            for (int y = 0; y < 8; y++) {
                u32 w = 0;
                for (int x = 0; x < 8; x++) {
                    int c = buf[y][C * 8 + x];
                    if (pal < 0 && c) pal = c >> 4;
                    w |= (u32)(c & 15) << (x * 4);
                }
                t[y] = w;
            }
            m[R * 32 + C] = (u16)((NF_T0 + n) | ((pal < 0 ? 0 : pal) << 12));
            n++;
        }
    }
}
static void nf_update(int s, line_regs_t *T, const int *rowB, const int *hB, int CX)
{
    u32 bb = (md.vdp.reg[4] & 7) << 13;
    int vt = view_top(s), r0 = rowB[0], ok = bsplit_cur[s] && !(r0 & 7) && vt > 0 && vt + 88 <= VIEW_H;
    for (int i = 1; i < 88 && ok; i++) if (rowB[i] != ((r0 + i) & 511) || hB[i] != hB[0]) ok = 0;
    u32 sig = ok ? nf_sig(bb, r0 >> 3) : 0;
    nf_dbg[s][0] = sig; nf_dbg[s][1] = (u32)ok; nf_dbg[s][2] = (u32)vt; nf_dbg[s][3] = (u32)(CX - hB[0]);
    if (!ok || sig != NF_SIG) {
        nf_off(s);
        if (bsplit_cur[s]) {                         /* plain colours: the scene's own edges (not the map's sea) */
            int xs = CX - hB[0], top = s ? 112 : 0; u16 p0[64];
            int ct = nf_dominant(bb, rowB[0], xs, xs + 256, 0, 0), cb = nf_dominant(bb, rowB[87], xs, xs + 256, 0, 0);
            pal_at(menu_ptop[s], p0); if (ct) fill_top[s] = p0[ct];
            pal_at(top + 87, p0); if (cb) fill_bot[s] = p0[cb];
        }
        return;
    }
    int xs = CX - hB[0], eb = b_empty_row(), clean = eb >= 0;
    u32 key = sig ^ ((u32)xs * 2654435761u) ^ ((u32)vt << 20) ^ ((u32)r0 << 8) ^ (u32)clean;
    if (!nf_on[s] || key != nf_key[s]) { nf_draw(s, bb, r0, xs, vt, clean); nf_key[s] = key; nf_on[s] = 1; mp_up[s] = 0; }
    for (int d = 0; d < 193; d++) { T[d].bg3h = 0; T[d].bg3v = 0; }   /* MAP_P line = DS line */
    {   /* the sky: blue at the top, the haze at the horizon (the hazy menu sky's curve); the blue as
           bright as the haze is now against its own colour (26,22,13), so it fades with the scene */
        u16 p0[64]; pal_at(menu_ptop[s], p0);
        u16 S = p0[nf_skyi[s]];
        int rr = S & 31, gg = (S >> 5) & 31, bl = (S >> 10) & 31, lum = (rr + gg + bl) * 256 / 61;
        if (lum > 256) lum = 256;
        int br = (SKY_BLUE & 31) * lum / 256, bg = ((SKY_BLUE >> 5) & 31) * lum / 256, bv = ((SKY_BLUE >> 10) & 31) * lum / 256;
        int n = vt > 1 ? vt : 1;
        for (int d = 0; d < 64; d++) {
            int t = d >= n ? 256 : d * 256 / n; t = t * t / 256;
            sky_grad[s][d] = (u16)((br + (rr - br) * t / 256) | ((bg + (gg - bg) * t / 256) << 5) | ((bv + (bl - bv) * t / 256) << 10));
        }
        sky[s].grad = 1;
    }
    if (clean) for (int d = vt + NF_CL0; d < vt + 88; d++) { T[d].bg1h = 0; T[d].bg1v = (u16)((eb - d) & 511); }   /* (the card's last row: in BG3 there) */
}

static void build_tables_view(int s);
/* the gearbox box dropping in: the game moves the box 4 lines every two MD frames but not always on
   the same ones, and the DS builds a picture for every MD frame or every second one, depending on
   how fast it runs (every second on melonDS, every one on DraStic), so the box would hold still and
   then jump twice as far. Its offset (DS lines x16) goes on at the game's speed (over its last 12 or
   so MD frames), by the MD frames gone since the last picture, pulled gently to where the game has
   it and never more than 14 lines away: even, whatever the pictures' rhythm (a follower counting
   pictures instead of frames went back and forth when there was one every frame) */
#define BSM_N 16
static int bsm_disp[2], bsm_t[2][BSM_N]; static u32 bsm_f[2][BSM_N]; static u8 bsm_on[2], bsm_i[2], bsm_n[2];
static int box_smooth(int s, int T)
{
    const u32 F = md.frame;
    u32 dF = F - bsm_f[s][bsm_i[s]];
    if (!bsm_on[s] || dF > 30 || T - bsm_disp[s] > 40 * 16 || bsm_disp[s] - T > 40 * 16) {
        bsm_on[s] = 1; bsm_disp[s] = T; bsm_i[s] = 0; bsm_n[s] = 1; bsm_t[s][0] = T; bsm_f[s][0] = F;
        return T;
    }
    if (!dF) return bsm_disp[s];                        /* (the same MD frame again) */
    int i = (bsm_i[s] + 1) % BSM_N, k = i, n = bsm_n[s];
    bsm_i[s] = (u8)i; bsm_t[s][i] = T; bsm_f[s][i] = F; if (n < BSM_N) bsm_n[s] = (u8)++n;
    for (int c = 1; c < n; c++) {                       /* back to a picture 12+ MD frames ago (an even span: the game's rhythm) */
        k = (k + BSM_N - 1) % BSM_N;
        u32 sp = F - bsm_f[s][k];
        if (sp >= 12 && !(sp & 1)) break;
    }
    int span = (int)(F - bsm_f[s][k]), v16 = span ? (T - bsm_t[s][k]) * 16 / span : 0;   /* speed: x16 per MD frame */
    int x = bsm_disp[s];
    if (v16) { x += v16 * (int)dF / 16; x += (T - x) * (int)dF / 32; }
    else { int e = T - x, m = 24 * (int)dF; x += e > m ? m : e < -m ? -m : e; }   /* settling: 1.5 lines a frame */
    if (x < T - 14 * 16) x = T - 14 * 16;
    if (x > T + 14 * 16) x = T + 14 * 16;
    if (x > 0) x = 0;                                   /* never past where it rests */
    bsm_disp[s] = x;
    return x;
}
static u32 box_last[2] = {0x80000000u, 0x80000000u};   /* MD frame the gearbox box was last on screen */
static int box_x0[2];                                     /* its left edge (MD screen x, also left of the crop) */
static int box_clv[2], box_la[2];                         /* its first plane column, and a view line of it (for the crop, with this frame's scroll) */
static void build_tables(int s)
{
    box_on[s] = 0; wall_on[s] = 0; mapx_on[s] = 0;
    if (s == 0) credits_on = (u8)credits_scene();
    if (s == 1) cw_update(credits_on && screen_mode[1] == MODE_SIMPLE);
    build_tables_view(s);
    if (box_on[s]) box_last[s] = md.frame;
    if (!box_on[s]) box_release(s);                 /* synthetic box rows back to what the game has */
    if (!box_on[s]) bsm_on[s] = 0;
    if (!wall_on[s]) wall_unfill(s);
    if (!mapx_on[s]) syn_release(s);                /* map rows back to what the game has */
}
static void build_tables_view(int s)
{
    line_regs_t *T = scr[s].tab;
    int top = s ? 112 : 0;              /* MD: top view 0..87, panel 88..111, bottom view 112..199, panel 200..223 */
    static int sticky[2];
    /* original lines of this view, as rows/hscroll */
    int rowA[88], rowB[88], hA[88], hB[88];
    for (int i = 0; i < 88; i++) {
        int L = top + i;
        rowA[i] = (L + line_vsa[L]) & 511;
        rowB[i] = (L + line_vsb[L]) & 511;
        hA[i] = hs_line(L, 0); hB[i] = hs_line(L, 1);
    }
    if (screen_mode[s] == MODE_MENU && hint_generic) {
        /* end-of-race map scrolling under the car: the fine scroll and the redrawn map columns do not
           always land on the same frame, and the picture can step back 4 px for a frame. Its
           position (fine scroll + 8 x the columns the map moved) is followed. */
        static u16 mprev[2][11][64]; static u8 mok[2]; static int mS[2], mD[2], mP[2], mdir[2]; static u32 mfr[2];
        u32 ab = (md.vdp.reg[2] & 0x38) << 10; int r0 = (rowA[0] >> 3) & 63, nz = 0;
        u16 cur[11][64];
        for (int r = 0; r < 11; r++) for (int c = 0; c < 64; c++) { cur[r][c] = pl_ent(ab, r0 + r, c); nz += (cur[r][c] & 0x7FF) != 0; }
        int k = 0, ok = 0;
        if (mok[s] && md.frame - mfr[s] <= 6 && nz >= 11 * 64 / 4) {
            int best = -1;
            for (int kk = -3; kk <= 3; kk++) {
                int m = 0;
                for (int r = 0; r < 11; r++) for (int c = 0; c < 64; c++) m += cur[r][c] == mprev[s][r][(c + kk) & 63];
                if (m > best) { best = m; k = kk; }
            }
            ok = best * 4 >= 11 * 64 * 3;
        }
        static int mh[2][8]; static u8 mhn[2], mheld[2];
        int P = ok ? hA[44] + 8 * (mS[s] -= k) : hA[44];
        if (!ok) { mS[s] = 0; mD[s] = P; mdir[s] = 0; mhn[s] = 0; mheld[s] = 0; }
        else {
            /* which way it goes: over the last renders, not one step (a step back can come first) */
            if (mhn[s] == 8) { memmove(mh[s], mh[s] + 1, 7 * sizeof(int)); mhn[s] = 7; }
            mh[s][mhn[s]++] = P;
            int dd = P - mh[s][0];
            if (mhn[s] >= 6 && abs(dd) >= 8) mdir[s] = dd > 0 ? 1 : -1;
            /* a small step back is held for one picture: when the columns came late it is gone by the next
               one; when the game really backs up (it does, a little, where the car turns) it is followed */
            if (mdir[s] && (P - mD[s]) * mdir[s] < 0 && abs(P - mD[s]) <= 8 && !mheld[s]) mheld[s] = 1;
            else { mD[s] = P; mheld[s] = 0; }
        }
        mP[s] = P;
        int corr = mD[s] - P;
        if (corr) for (int i = 0; i < 88; i++) { hA[i] += corr; hB[i] += corr; }
        memcpy(mprev[s], cur, sizeof(cur)); mok[s] = 1; mfr[s] = md.frame;
    }
    int H = -1;
    for (int i = 0; i < 88; i++) if (rowA[i] >= 256) { H = i; break; }
    int rm = (H >= 0 && H < 80 && rowA[87] >= 256);
    /* split layout without a race: the panel (plane B rows 0..2 and 3..5) shows on lines 88 and 200 */
    int panels = ((88 + line_vsb[88]) & 511) == 0 && ((200 + line_vsb[200]) & 511) == 24;
    if (hint_mode >= 2) { rm = 0; sticky[s] = 0; }
    if (credits_on) { rm = 0; sticky[s] = 0; panels = 0; }   /* the names' canvas lies in plane A rows a race also uses */
    if (rm) sticky[s] = 180; else if (sticky[s]) { sticky[s]--; rm = 1; if (H < 0 || H >= 80) H = 30; }
    race_mode[s] = rm;
    screen_mode_prev[s] = screen_mode[s];
    screen_mode[s] = rm ? MODE_RACE : ((hint_mode == 2 || panels) && !credits_on) ? MODE_MENU : MODE_SIMPLE;
    if (screen_mode[s] != MODE_MENU) { crop_cur[s] = CROP_X; prof_on[s] = 0; mp_on[s] = 0; menu_vt[s] = EXT_TOP; bsplit_cur[s] = 0; bhi_cur[s] = 0; nf_off(s); }
    vis_cx = CROP_X;
    ext_bdcol[s] = 0;
    sky[s].on = 0; sky[s].grad = 0;
    /* SEGA logo: drawn across the hinge (one tall picture: the game's stretched band runs over the
       line between the two views), then split in two views: each half then glides to the centre of
       its screen, where the title shows it next */
    if (hint_mode == 3) {
        int across = (line_vsa[111] || line_vsa[112]) && abs(line_vsa[111] - line_vsa[112]) <= 2;
        if (!across) simple_split = 1;
    }
    if (screen_mode[s] != MODE_SIMPLE) simple_split = 0;
    if (screen_mode[s] == MODE_SIMPLE) {
        int target = simple_split ? EXT_TOP : SIMPLE_Y(s);
        if (screen_mode_prev[s] != MODE_SIMPLE && !simple_split) simple_y[s] = target;
        if (simple_y[s] != target) {
            int dlt = target - simple_y[s];
            simple_y[s] += dlt > 2 ? 2 : dlt < -2 ? -2 : dlt;
            anim_pending = 1;
        }
    } else simple_y[s] = SIMPLE_Y(s);
    memset(T, 0, sizeof(scr[s].tab));
    for (int d = 0; d < 193; d++) { T[d].bg3pa = 256; T[d].bg3pd = 256; T[d].bg3y = (40 * 8) << 8; }
    if (screen_mode[s] == MODE_MENU) {
        {   /* On the MD a high-priority tile of plane B is above the low-priority sprites; the DS
               shows plane B on one layer under all the sprites. Where plane B's tiles on screen are
               all high priority (the end-of-race world map: the routes in plane B over continents
               made of sprites), its layer goes above the low sprites (still under plane A's high
               tiles and the high sprites) */
            u32 bb = (md.vdp.reg[4] & 7) << 13, ab = (md.vdp.reg[2] & 0x38) << 10; int hi = 0, lo = 0, aany = 0;
            for (int i = 4; i < 88; i += 8) {
                int r = (rowB[i] >> 3) & 63, c0 = ((-hB[i]) >> 3) & 63;
                int ra = (rowA[i] >> 3) & 63, ca = ((-hA[i]) >> 3) & 63;
                for (int c = 0; c < 41; c++) {
                    u16 e = pl_ent(bb, r, c0 + c);
                    if (!md_tile_empty(e & 0x7FF)) { if (e & 0x8000) hi++; else lo++; }
                    if (!aany && !md_tile_empty(pl_ent(ab, ra, ca + c) & 0x7FF)) aany = 1;
                }
            }
            bhi_cur[s] = (u8)(hi && !lo);
            bsplit_cur[s] = (u8)(hi && lo && !aany);
            if (!bsplit_cur[s]) nf_off(s);
        }
        /* split menus are 320 px wide: show the 256 px with the most foreground (text, signs),
           centred unless one side is clearly better; changes only after it holds for a while */
        {
            u32 abase = (md.vdp.reg[2] & 0x38) << 10;
            u16 col[40]; memset(col, 0, sizeof(col));
            for (int i = 4; i < 88; i += 8)
                for (int c = 0; c < 40; c++) {
                    int px = (c * 8 + 4 - hA[i]) & 511;
                    u16 e = rd16(&md.vdp.vram[abase + (((rowA[i] >> 3) & 63) * 64 + (px >> 3)) * 2]);
                    if (!md_tile_empty(e & 0x7FF)) col[c]++;
                }
            if (bsplit_cur[s]) {
                /* plane A empty, plane B's high tiles the foreground (the name entry: the card, the
                   letters going round under it): those decide */
                u32 bbase = (md.vdp.reg[4] & 7) << 13;
                memset(col, 0, sizeof(col));
                for (int i = 4; i < 88; i += 8)
                    for (int c = 0; c < 40; c++) {
                        int px = (c * 8 + 4 - hB[i]) & 511;
                        u16 e = rd16(&md.vdp.vram[bbase + (((rowB[i] >> 3) & 63) * 64 + (px >> 3)) * 2]);
                        if ((e & 0x8000) && !md_tile_empty(e & 0x7FF)) col[c]++;
                    }
            }
            int sc[3] = {0, 0, 0};
            for (int o = 0; o < 3; o++) for (int c = o * 4; c < o * 4 + 32; c++) sc[o] += col[c];
            int want = 1;
            if (sc[0] > sc[1] + 6 && sc[0] >= sc[2]) want = 0;
            if (sc[2] > sc[1] + 6 && sc[2] > sc[0]) want = 2;
            static int cand[2] = {1, 1}, held[2], cur[2] = {1, 1};
            /* a scene whose foreground scrolls sideways is a camera following something (the driver on
               the car select): its foreground moves through the crop, the crop has no reason to move */
            static int ha_prev[2]; static u8 camscene[2];
            {   int ha = hA[44], dh = ha - ha_prev[s]; ha_prev[s] = ha;
                if (screen_mode_prev[s] != MODE_MENU || ha == 0 || dh > 16 || dh < -16) camscene[s] = 0;
                else if (dh) camscene[s] = 1;
                if (camscene[s] && !hint_generic) want = 1;
            }
            if (want == cand[s]) { if (held[s] < 30) held[s]++; } else { cand[s] = want; held[s] = 0; }
            if (held[s] >= 20 || screen_mode_prev[s] != MODE_MENU || (bsplit_cur[s] && !bsplit_on[s])) cur[s] = cand[s];   /* (the name entry showing up: at once) */
            /* a new crop is reached by panning a few pixels per frame: a jump of 32 px reads as a shake */
            static int crop_pos[2] = {CROP_X, CROP_X};
            int tgt = cur[s] * 32;
            /* the gearbox boards (AUTOMATIC / MANUAL side by side): 8 px further left than centred,
               so both boards' words fit (AUTOMATIC on the left edge, SPEED on the right) ...
               or, the AUTOMATIC board alone at the right (the choice made), all of it. While it
               slides from one to the other the window goes along with it, a quarter of its speed:
               the board keeps moving the same way at an even speed and stops where it rests (a
               window catching up after the board has stopped drags it back) */
            /* (the MANUAL board chosen: the boards slide left, MANUAL alone at the left, all of it) */
            if (md.frame - box_last[s] < 20) {
                int bx = (box_clv[s] * 8 + hA[box_la[s]]) & 511;    /* where the boards are this frame (the same plane columns, scrolled) */
                if (bx >= 256) bx -= 512;
                bx = bx < -160 ? -160 : bx > 160 ? 160 : bx;
                tgt = bx >= 0 ? 24 + bx / 4 : 24 + bx * 3 / 20;
            }
            {   /* the invitation (a card in plane B right of the road, 'WELCOME OUTRUNNERS'): the DS
                   shows it whole, the road loses its left side instead */
                static u8 inv_was[2]; int inv = 0, ix1 = 0;
                u32 bb = (md.vdp.reg[4] & 7) << 13;
                for (int i = 4; i < 88 && !inv; i += 8) {
                    int r = (rowB[i] >> 3) & 63;
                    for (int c = 0; c < 63; c++)
                        if ((pl_ent(bb, r, c) & 0x7FF) == 0x438 && (pl_ent(bb, r, c + 1) & 0x7FF) == 0x43E) {
                            int e = c + 2; while (e < c + 40 && (pl_ent(bb, r, e) & 0x7FF) != 0x440) e++;
                            inv = 1; ix1 = ((e & 63) * 8 + hB[i]) & 511;   /* where the card itself ends (its corner column is the shadow) */
                            break;
                        }
                }
                if (inv) {                                                  /* the card against the right edge */
                    tgt = ix1 - 256; if (tgt < 0) tgt = 0; if (tgt > 64) tgt = 64;
                    if (!inv_was[s]) crop_pos[s] = tgt;
                }
                inv_was[s] = (u8)inv;
            }
            static u8 map_was[2];
            if (hint_generic && !bsplit_cur[s]) {
                /* end-of-race map (320 px wide): the window stays where the map started (no panning
                   under the car); the EAST / WEST sign is found for the sprites, which put it at the
                   screen edge */
                const u8 *v = md.vdp.vram; u32 sat = (md.vdp.reg[5] & 0x7F) << 9; int lk = 0, top = s ? 112 : 0;
                int lgx0 = 999, lgx1 = -999, lgy0 = 999, lgy1 = -999;
                for (int k = 0; k < 80; k++) {
                    const u8 *e = &v[sat + lk * 8];
                    int y = (rd16(e) & 0x3FF) - 128, sz = e[2], x = (rd16(e + 6) & 0x1FF) - 128;
                    int view = md.sat_view[lk] != 0xFF ? md.sat_view[lk] : (y >= 104);
                    if (view == s && (sz & 3) == 3 && y - top >= -16 && y - top < 88 && x > -128 && x < 448) {   /* 32-px-tall pieces (also off the MD screen) */
                        int wpx = (((sz >> 2) & 3) + 1) * 8;
                        if (x < lgx0) lgx0 = x; if (x + wpx > lgx1) lgx1 = x + wpx;
                        if (y < lgy0) lgy0 = y; if (y + 32 > lgy1) lgy1 = y + 32;
                    }
                    lk = e[3] & 0x7F; if (!lk) break;
                }
                if (lgx1 - lgx0 > 120) lgx1 = lgx0 - 1;            /* not one sign */
                map_sign_x0[s] = (s16)lgx0; map_sign_x1[s] = (s16)lgx1; map_sign_y0[s] = (s16)lgy0; map_sign_y1[s] = (s16)lgy1;
                static int frozen[2];
                if (screen_mode_prev[s] != MODE_MENU || !map_was[s]) frozen[s] = cur[s] * 32;
                tgt = frozen[s]; crop_pos[s] = tgt; map_was[s] = 1;
            } else { map_was[s] = 0; map_sign_x0[s] = 999; map_sign_x1[s] = -999; }
            if (screen_mode_prev[s] != MODE_MENU || prof_on[s] || (bsplit_cur[s] && !bsplit_on[s])) crop_pos[s] = tgt;
            if ((!hint_generic || bsplit_cur[s]) && crop_pos[s] != tgt) { int dl = tgt - crop_pos[s]; crop_pos[s] += dl > 3 ? 3 : dl < -3 ? -3 : dl; anim_pending = 1; }
            crop_cur[s] = crop_pos[s];
        }
        {   /* car profile layout (held a little so a transition frame cannot make it jump) */
            static int hold[2];
            u32 ab = (md.vdp.reg[2] & 0x38) << 10;
            int chk = 0;                                   /* the checker (plane B, MD x 192..) still there? */
            {   u32 bb = (md.vdp.reg[4] & 7) << 13; int c0 = ((PROF_X0 - hB[44]) >> 3) & 63;
                for (int x = 0; x < 16; x++) if (!md_tile_empty(pl_ent(bb, rowB[44] >> 3, c0 + x) & 0x7FF)) chk++; }
            int pd = profile_detect(s, ab, rowA, hA);       /* 1 photo, 0 not, -1 the gearbox box */
            if (pd > 0) hold[s] = 40; else if (pd < 0) hold[s] = 0; else if (hold[s] && chk >= 14) hold[s] = 40; else if (hold[s]) hold[s]--;
            if (screen_mode_prev[s] != MODE_MENU) hold[s] = pd > 0 ? 40 : 0;
            prof_on[s] = hold[s] > 0;
            if (s == 1) {                                  /* the control setup screen: the checker over the bottom screen */
                if (screen_mode_prev[s] != MODE_MENU) chk_on[s] = 0;
                if (ctl_text(s, ab, rowA, hA)) { if (!chk_on[s]) { chk_on[s] = 1; chk_lv[s] = 0; } chk_out[s] = 0; chk_last[s] = md.frame; }
                else if (chk_on[s] && ((pd > 0 && mp_maxc(top) > 0) || md.frame - chk_last[s] > 300)) chk_out[s] = 1;   /* the photo is back (lighting up) */
                if (chk_on[s]) {
                    if (chk_out[s]) { if (chk_lv[s] > 2) chk_lv[s] -= 2; else chk_on[s] = 0; }
                    else if (chk_lv[s] < 16) chk_lv[s]++;
                    if (chk_on[s]) anim_pending = 1;
                }
            } else chk_on[s] = 0;
        }
        if (chk_on[s]) {
            prof_on[s] = 0; mp_on[s] = 0;
            menu_vt[s] = CHK_VT; crop_cur[s] = CROP_X;
            checker_build(s, T, top, rowB, hB);
            ext_top[s] = CHK_VT; ext_bot[s] = VIEW_H; ext_il[s] = 87;
            return;
        }
        mp_on[s] = 0;
        if (prof_on[s]) {
            menu_vt[s] = PROF_VT; crop_cur[s] = PROF_CX;
            {   u32 sg = mp_sig((md.vdp.reg[2] & 0x38) << 10, rowA, hA); int id = 0;
                for (int k = 0; k < MP_NCAR; k++) if (sg == mp_sigs[k]) id = k + 1;
                if (!id && mp_prev[s] && mp_maxc(top) == 0) id = mp_prev[s];   /* between two cars the photo is black: no layout change */
                mp_dbg[s][0] = sg; mp_on[s] = (u8)id; }
            profile_build(s, T, top, rowA, rowB, hA, hB);
            ext_top[s] = PROF_VT; ext_bot[s] = VIEW_H; ext_il[s] = 87;
            return;
        }
        menu_vt[s] = EXT_TOP;
        vis_cx = crop_cur[s];
        {   /* the first lines of a menu view may still be loading the palette one entry per line (the
               end-of-race map: a grey backdrop on line 0, sea blue from line 1): the extension above
               takes the first line whose backdrop holds */
            int bd = md.vdp.reg[7] & 0x3F; u16 b[18]; u16 cur = pal_start[0];
            int j = 0;
            for (int L = 0; L < 18; L++) {
                while (j < nhw && hw[j].line <= top + L) { if (hw[j].kind == 0 && hw[j].idx == bd) cur = hw[j].ds; j++; }
                b[L] = cur;
            }
            menu_ptop[s] = top;
            for (int L = 0; L < 16; L++) if (b[L] == b[L + 1] && b[L] == b[L + 2]) { menu_ptop[s] = top + L; break; }
        }
        int CX = crop_cur[s];
        u32 abase = (md.vdp.reg[2] & 0x38) << 10;
        /* plane A rows repeated at the top of the view: something hangs from above (the title logo
           turning into a sign): continue it upwards instead of cutting it in mid-air */
        int ih = -1, sk_row = -1;
        for (int i = 0; i < 4 && ih < 0; i++)
            if (rowA[i] == rowA[i + 1] && rowA[i] == rowA[i + 2] && hA[i] == hA[i + 1] && a_row_visible(abase, rowA[i], hA[i], CX)) ih = i;
        if (ih > 0) for (int i = 0; i < ih; i++) { rowA[i] = rowA[ih]; hA[i] = hA[ih]; }
        {   /* The wallpaper drifts diagonally while the car is chosen; on the gearbox screen the game
               stops it and only shakes it one step back and forth (hidden by the boxes on the MD, the
               DS shows the wallpaper below them). The DS holds it still from the car's choice on, both
               layers (only the CPU's screen goes on moving); WM_DRIFT: drifting on until the gearbox's. */
            static struct { u32 f[6], f0, fl, fv; s16 h[6], r[6], h0, r0, wh, wr; s32 vh, vr; u8 n, on; } WM[2];
            __typeof__(WM[0]) *w = &WM[s];
            u32 fr = md.frame; int h = hB[44], r = rowB[44];
            #define RD(a, b) (((((a) - (b)) + 256) & 511) - 256)
            if (fr - w->fl > 30) { w->n = 0; w->on = 0; w->vh = w->vr = 0; w->wh = w->wr = 0; }
            w->fl = fr;
            if (w->on && (abs(h - w->h0) > 2 || abs(RD(r, w->r0)) > 2)) { w->on = 0; w->n = 0; }   /* chosen: the game moves on */
            if (!w->on) {
                if (w->n) {
                    int k = w->n - 1, dh = h - w->h[k], dr = RD(r, w->r[k]);
                    if ((abs(dh) > 16 || abs(dr) > 16) && (w->vh || w->vr)) {             /* the game's own wrap */
                        int df = (int)(fr - w->f[k]);
                        w->wh = (s16)(dh - w->vh * df / 256); w->wr = (s16)(dr - w->vr * df / 256); w->n = 0;
                    } else if (fr - w->fv <= 12 && abs(dh) <= 2 && abs(dr) <= 2 && ((long)dh * w->vh < 0 || (long)dr * w->vr < 0)) {
                        w->on = 1; w->h0 = w->h[k]; w->r0 = w->r[k]; w->f0 = w->f[k];        /* turned back: drift on from there */
                    }
                }
                if (!w->on) {
                    if (w->n == 6) { memmove(w->f, w->f + 1, 5 * 4); memmove(w->h, w->h + 1, 5 * 2); memmove(w->r, w->r + 1, 5 * 2); w->n = 5; }
                    w->f[w->n] = fr; w->h[w->n] = (s16)h; w->r[w->n] = (s16)r; w->n++;
                    if (w->n == 6) {                                   /* a steady drift? */
                        int df = (int)(w->f[5] - w->f[0]), dh = w->h[5] - w->h[0], dr = RD(w->r[5], w->r[0]), ok = df >= 4 && abs(dh) + abs(dr) >= 2;
                        for (int q = 1; q < 6 && ok; q++) {
                            int sh = w->h[q] - w->h[q - 1], sr = RD(w->r[q], w->r[q - 1]);
                            if (abs(sh) > 2 || abs(sr) > 2 || sh * dh < 0 || sr * dr < 0) ok = 0;
                        }
                        if (ok) { w->vh = dh * 256 / df; w->vr = dr * 256 / df; w->fv = fr; }
                    }
                }
            }
            wm_on[s] = 0;
            if (w->on) {
                /* the view itself stays put (the boxes cover it): the drift goes into the wallpaper
                   continued below and above it, which can take any row of the pattern */
                int t = (int)(fr - w->f0), dh = w->vh * t / 256, dr = w->vr * t / 256;
                if (w->wh && w->wh * w->vh < 0) {                       /* the game's period: stay within half of it */
                    int P = abs(w->wh);
                    while (dh >= P / 2) { dh += w->wh < 0 ? w->wh : -w->wh; dr += w->wh < 0 ? w->wr : -w->wr; }
                    while (dh < -P / 2) { dh -= w->wh < 0 ? w->wh : -w->wh; dr -= w->wh < 0 ? w->wr : -w->wr; }
                }
                for (int i = 0; i < 88; i++) { hB[i] += w->h0 - h; rowB[i] = (rowB[i] + w->r0 - r) & 511; }   /* no shaking */
#ifdef WM_DRIFT
                wm_on[s] = 1; wm_dh[s] = dh; wm_dr[s] = dr;
#else
                (void)dh; (void)dr;
                {   /* the names layer below the boards (NL) stops where it was when the game stopped */
                    __typeof__(NL[0]) *n = &NL[s];
                    if (n->ok && (n->vr || n->vh)) {
                        s32 t = (s32)(w->f0 - n->f0);
                        if (t > 0) { n->r0 += (int)(n->vr * t / 256); n->h0 += (int)(n->vh * t / 256); n->f0 = w->f0; }
                        n->vr = n->vh = 0;
                    }
                }
#endif
            }
            #undef RD
        }
        {   /* The game bobs some backgrounds by one line every other frame (the wallpaper once the
               car is chosen): harmless on the MD, a shaking picture on the DS. A plane B scroll that
               only flips between two neighbouring values is held at one of them. */
            static s16 bh[2][6]; static u8 bn[2];
            int v = rowB[44];
            memmove(&bh[s][1], &bh[s][0], 5 * sizeof(s16)); bh[s][0] = (s16)v; if (bn[s] < 6) bn[s]++;
            if (bn[s] >= 6) {   /* the last six pictures: two heights only, going back and forth */
                int mn = 0, mx = 0, flips = 0;
                for (int q = 1; q < 6; q++) {
                    int dlt = ((bh[s][q] - v + 256) & 511) - 256;
                    if (dlt < mn) mn = dlt; if (dlt > mx) mx = dlt;
                    if (bh[s][q] != bh[s][q - 1]) flips++;
                }
                if (mx - mn == 1 && flips >= 2) {
                    int fix = mn;                                       /* hold at the lower value */
                    if (fix) for (int i = 0; i < 88; i++) rowB[i] = (rowB[i] + fix) & 511;
                }
            }
        }
        {   /* The last lines of a view can show the first row of another picture drawn below in
               the plane (the invitation's road ends in a row of purple specks): a few colours the
               lines above never use, over the same ground. Those lines repeat the clean line above. */
            static u32 sk_key[2]; static s8 sk_from[2] = {-1, -1};
            u32 key = 0x811C9DC5u ^ (u32)CX;
            for (int i = 72; i < 88; i++) key = (key ^ (u32)rowB[i] ^ ((u32)hB[i] << 9)) * 16777619u;
            key ^= sky_rows_hash(bbase_cur, rowB[72], rowB[87] + 8);
            if (key != sk_key[s]) {
                sk_key[s] = key; sk_from[s] = -1;
                if (b_empty(((rowB[87] >> 3) + 1) & 63)) {   /* only where the picture ends right there */
                static u64 seen[33];                         /* colours already used, per 8-px column band */
                memset(seen, 0, sizeof(seen));
                for (int i = 72; i < 80; i++)
                    for (int x = 0; x < 256; x += 2) seen[x >> 3] |= 1ull << plane_pixel(bbase_cur, (CX + x - hB[i]) & 511, rowB[i] & 511);
                for (int i = 80; i < 88 && sk_from[s] < 0; i++) {
                    int foreign = 0, known = 0;
                    int busy = 0;
                    for (int x = 0; x < 256; x += 2) {
                        int c = plane_pixel(bbase_cur, (CX + x - hB[i]) & 511, rowB[i] & 511);
                        u64 near = seen[x >> 3] | (x >= 8 ? seen[(x >> 3) - 1] : 0) | seen[(x >> 3) + 1];
                        if (c && !((near >> c) & 1)) { foreign++; if (__builtin_popcountll(near) > 3) busy++; } else known++;
                    }
                    /* specks over flat ground (a road), not the next stretch of a busy pattern */
#ifdef DBG_SK
                    { extern volatile int dbg_sk[2][24]; dbg_sk[s][4 + (i - 80) * 2] = foreign | busy << 8; dbg_sk[s][5 + (i - 80) * 2] = known; }
#endif
                    if (foreign >= 1 && foreign <= 48 && busy * 4 <= foreign && known >= 40) sk_from[s] = (s8)i;
                    else for (int x = 0; x < 256; x += 2) seen[x >> 3] |= 1ull << plane_pixel(bbase_cur, (CX + x - hB[i]) & 511, rowB[i] & 511);
                }
                }
            }
#ifdef DBG_SK
            { extern volatile int dbg_sk[2][24]; dbg_sk[s][0] = md.frame; dbg_sk[s][1] = sk_from[s]; dbg_sk[s][2] = b_empty(((rowB[87] >> 3) + 1) & 63); dbg_sk[s][3] = rowB[87] | rowB[72] << 12; dbg_sk[s][20] = hB[87]; dbg_sk[s][21] = CX; }
#endif
            sk_row = -1;
#ifdef NO_SPECKS
            if (sk_from[s] > 0) { sk_row = rowB[sk_from[s] - 1]; for (int i = sk_from[s]; i < 88; i++) { rowB[i] = rowB[sk_from[s] - 1]; hB[i] = hB[sk_from[s] - 1]; } }
#endif
        }
        int oA87 = rowA[87], ohA87 = hA[87];                    /* (the game's own, for the names layer's tracking) */
        int oRA[88], oHA[88];                                    /* (and all its lines: is the layer seen whole?) */
        memcpy(oRA, rowA, sizeof(oRA)); memcpy(oHA, hA, sizeof(oHA));
#ifndef NO_FZ
        if (FZ[s].on) {
            /* plane B: every line at the wallpaper's scroll goes back to where it was */
            int r44 = (rowB[44] - 44) & 511, h44 = hB[44], dc = CX - FZ[s].cx, dr = FZ[s].rB - r44, dh = FZ[s].hB + dc - h44;
#ifdef DBG_FZ
            dbg_fz[s][0] = md.frame; dbg_fz[s][1] = FZ[s].on; dbg_fz[s][2] = r44; dbg_fz[s][3] = h44; dbg_fz[s][4] = dr; dbg_fz[s][5] = dh; dbg_fz[s][12] = rowB[0]; dbg_fz[s][13] = hB[0]; dbg_fz[s][14] = rowB[87]; dbg_fz[s][15] = hB[87];
#endif
            if (dr || dh)
                for (int i = 0; i < 88; i++)
                    if ((((rowB[i] - i) - r44) & 511) == 0 && hB[i] == h44) { rowB[i] = (rowB[i] + dr) & 511; hB[i] += dh; }
            /* plane A: the lines under the boards (the last run of lines at one scroll, ending at the
               view's last) still showing the names layer where it now is: shown where it was */
            if (NL[s].ok && NL[s].P > 0) {
                int j0 = 87;
                while (j0 > 0 && ((rowA[j0 - 1] - (j0 - 1) - (rowA[87] - 87)) & 511) == 0 && hA[j0 - 1] == hA[87]) j0--;
                int hs, R = nl_line(s, 87, &hs), dl = ((R - rowA[87] + 256) & 511) - 256, k = 0, P = NL[s].P;
                while (dl - k * P > P / 2) k++;
                while (dl - k * P < -P / 2) k--;
                int er = dl - k * P, eh = hA[87] - (hs + k * NL[s].c8);
#ifdef DBG_FZ
                dbg_fz[s][6] = j0; dbg_fz[s][7] = er; dbg_fz[s][8] = eh;
#endif
                if (er >= -2 && er <= 2 && nl_heq(s, eh))
                    for (int i = j0; i < 88; i++) { int hf; rowA[i] = nl_line_fz(s, i, &hf); hA[i] = hf + dc; }
            }
        }
#endif
        /* split menus: the 88 view lines where the race puts them; plain colour above and below */
        for (int i = 0; i < 88; i++) {
            int d = EXT_TOP + i;
            T[d].bg1h = (u16)((CX - hA[i]) & 511); T[d].bg1v = (u16)((rowA[i] - d) & 511);
            T[d].bg2h = (u16)((CX - hB[i]) & 511); T[d].bg2v = (u16)((rowB[i] - d) & 511);
        }
        fill_top[s] = edge_colour(top);
        fill_bot[s] = edge_colour(top + 87);
        ext_top[s] = ext_bot[s] = 0; ext_il[s] = 87;
#ifdef DBG_BOX
        dbg_s = s;
#endif
        int bx_lt = 0, bx_t = transp_a_ok ? box_detect(abase, rowA, hA, CX, &bx_lt) : -1;   /* a box filling the view? */
        {   /* The CPU's view: the boards' last lines can come in at the top still at the car select's
               scroll (the scene's below them) and, there, box_detect takes them for the box already
               (a box dropping in). That first appearance is the same sliver as below: not shown. */
            static u8 box_was[2];
            if (bx_t >= 0 && !box_was[s] && box_jt == 0 && box_jb < 87 && hA[0] == hA[box_jb + 1] && a_board_block(abase, rowA[0])) bx_t = -1;
            box_was[s] = bx_t >= 0;
        }
        int board_in = transp_a_ok && bx_t < 0 && a_board_block(abase, rowA[0]);
#ifdef DBG_BOARD
        { int bb = a_board_block(abase, rowA[0]); volatile u32 *q = dbg_board[s];
          q[0] = md.frame; q[1] = transp_a_ok; q[2] = (u32)bx_t; q[3] = bb; q[4] = dbg_bb_n; q[5] = dbg_bb_k;
          q[6] = rowA[0]; q[7] = rowA[12]; q[8] = (u32)hA[0]; q[9] = (u32)hA[12]; q[10] = board_in; q[11] = 0xB0A2D000 | s; }
#endif
        if (board_in) {
            /* the gear boards' first lines, still at the car select's scroll (see a_board_block): on the
               MD a sliver at the screen's top edge, here mid-screen; not shown (the boards come down from
               the top a frame later, when the game gives them their scroll) */
            int r = (rowA[0] >> 3) & 63;
            for (int i = 0; i < 24; i++) {
                int t = (rowA[i] >> 3) & 63, dk = (r - t) & 63;
                if (dk > 10) break;
                int d = EXT_TOP + i; T[d].bg1h = 0; T[d].bg1v = (u16)((transp_row_a - d) & 511);
            }
        }
        if (transp_a_ok) {
            /* The background plane usually holds more of the same picture beyond the view (sky,
               sand, a full-screen pattern): show it while each further tile row looks like the edge
               row. Past that, repeat the edge tile row when it is a texture, else a plain colour.
               The decision is cached (plane B unchanged, same rows) so it cannot flicker. */
            int iL = 87;
            while (iL > 60 && ((rowB[iL] & 511) < 48)) iL--;
            int rb0 = rowB[0], rbL = rowB[iL];
            int need_dn = VIEW_H - (EXT_TOP + iL + 1);
            /* a repeating pattern continues with its own period, taken from the view itself */
            int pB = 0, cB = 0, pA = 0, cA = 0;
            int perB = find_period(s, 1, bbase_cur, rowB, hB, iL, CX, &pB, &cB);
            int perA;
#ifndef NO_FZ
            if (FZ[s].on) {   /* held: judged on the game's own lines (whole again: the car select) */
                perA = find_period(s, 0, abase, oRA, oHA, 87, CX, &pA, &cA);
                if (perA) { memcpy(rowA, oRA, sizeof(oRA)); memcpy(hA, oHA, sizeof(oHA)); }
            } else
#endif
            perA = find_period(s, 0, abase, rowA, hA, 87, CX, &pA, &cA);
            if (perA) { lper_pA[s] = pA; lper_cA[s] = cA; lper_f[s] = md.frame; }
            if (perA && perB && pA > 0) { nl_seen(s, rowA[0], hA[0], pA, cA); nl_ph[s] = 0; }
            else if (!perB) NL[s].ok = 0;                        /* (no wallpaper: another scene) */
            int nl_use = !perA && perB && NL[s].ok && NL[s].P > 0 && md.frame - NL[s].f0 < 3600;
#ifdef NO_NL
            nl_use = 0;                                          /* (test: as v50) */
#endif
            if (nl_use) {   /* the view's last line still shows the layer (the boards dropping in): taken from there */
                int hs, R = nl_line(s, 87, &hs), dl = ((R - oA87 + 256) & 511) - 256, k = 0, P = NL[s].P;
                while (dl - k * P > P / 2) k++;
                while (dl - k * P < -P / 2) k--;
                int er = dl - k * P, eh = ohA87 - (hs + k * NL[s].c8);
                if (!nl_ph[s]) nl_ph[s] = a_hper(abase, oA87);
                if (er >= -2 && er <= 2 && nl_heq(s, eh)) { NL[s].r0 = oA87 - 87; NL[s].h0 = ohA87; NL[s].f0 = md.frame; }
            }
#ifndef NO_FZ
#ifdef DBG_FZ
            dbg_fz[s][9] = perA | perB << 1 | nl_use << 2 | FZ[s].on << 3; dbg_fz[s][10] = md.frame;
#endif
            if (!perB || perA) FZ[s].on = 0;                     /* (the car select, or another scene) */
            else if (nl_use && !FZ[s].on) {                      /* the boards start to drop: held from here */
                __typeof__(NL[0]) *n = &NL[s];
                s32 t = (s32)(md.frame - n->f0);
                FZ[s].rA = n->r0 + (int)(n->vr * t / 256); FZ[s].hA = n->h0 + (int)(n->vh * t / 256);
                FZ[s].rB = (rowB[44] - 44) & 511; FZ[s].hB = hB[44]; FZ[s].cx = CX; FZ[s].on = 1;
            }
#endif
#ifdef DBG_WALL
            { extern volatile int dbg_wall[2][12]; volatile int *q = dbg_wall[s];
              q[0] = md.frame; q[1] = perA; q[2] = pA; q[3] = cA; q[4] = rowA[80]; q[5] = hA[80]; q[6] = rowB[80]; q[7] = hB[80];
              q[8] = rowA[20]; q[9] = hA[20]; q[10] = rowB[20]; q[11] = hB[20]; }
#endif
            static int mk[2] = {-1, -1}, m_upl[2], m_dnl[2], m_upn[2], m_dnn[2], m_uprep[2], m_dnrep[2], m_ucol[2], m_dcol[2], m_urow[2];
            static u64 m_rows[2];
            int key = ((rb0 & 511) | ((rbL & 511) << 9) | ((hB[0] & 255) << 18) | ((hB[iL] & 31) << 26) | (iL == 87 ? 0 : 1u << 31)) ^ (CX << 21);
            static int m_age[2];
            m_age[s]++;
            static u8 m_dirty[2];
            if (brow_pending[s] & m_rows[s]) { m_dirty[s] = 1; m_age[s] = 99; }   /* rows shown were rewritten: now */
            if (!m_dirty[s] && m_age[s] >= 6 && !(m_age[s] & 3) && rows_use_changed_tiles(s, m_rows[s])) m_dirty[s] = 1;
            if (!perB && (key != mk[s] || (menu_stale[s] && m_age[s] >= 20) || (m_dirty[s] && m_age[s] >= 6))) {
                m_dirty[s] = 0;
                m_age[s] = 0;
                int t0 = rb0 & ~7, tL = rbL & ~7, n1;
                /* an empty edge row means there is no picture to continue: what the plane holds beyond it
                   is not shown by the game (often being drawn for the next screen) */
                int nu = 0; if (!b_empty((t0 >> 3) & 63)) while (nu < 7 && b_rows_alike(t0, t0 - 8 * (nu + 1), hB[0])) nu++;
                int nd = 0; if (!b_empty((tL >> 3) & 63)) while (nd < 4 && b_rows_alike(tL, tL + 8 * (nd + 1), hB[iL])) nd++;
                int ut = t0 - 8 * nu, dt = tL + 8 * nd;          /* last tile rows of the picture */
                m_upn[s] = nu; m_dnn[s] = nd;
                int uc = b_dominant(ut, &n1), dc = b_dominant(dt + 7, &n1);
                m_ucol[s] = uc; m_dcol[s] = dc;
                /* past the picture: above, repeat only a pure-colour row (clouds would streak); below,
                   a texture (sea, sand: a few tiles repeated) repeats well, a picture does not */
                m_urow[s] = -1;                               /* a pixel row of one single colour */
                for (int r = ut; r < ut + 8 && m_urow[s] < 0; r++) if (b_count_visible(r, uc, hB[0]) == 128) m_urow[s] = r;
                m_uprep[s] = m_urow[s] >= 0;
                m_dnrep[s] = b_texture_row(dt, hB[iL]) && tile_diversity(bbase_cur, dt, hB[iL], CX) <= 10;
                int ul = nu * 8 + (rb0 & 7), dl = nd * 8 + 7 - (rbL & 7);
                m_upl[s] = m_uprep[s] || ul >= EXT_TOP ? EXT_TOP : ul;
                m_dnl[s] = m_dnrep[s] || dl >= need_dn ? need_dn : dl;
                /* rows this decision depends on: drawn later (the game fills planes over several frames) -> decide again */
                m_rows[s] = (nu ? rows_mask(ut - 8, t0 - 1) : rows_mask(t0 - 8, t0 - 1)) | (nd ? rows_mask(tL + 8, dt + 15) : rows_mask(tL + 8, tL + 15));
                mk[s] = key; menu_stale[s] = 0;
            }
            int upl = perB ? EXT_TOP : m_upl[s], dnl = perB ? need_dn : m_dnl[s];
            ext_bdcol[s] = 0;
            if (perB) {   /* a wallpaper drawn only where the view needs it (beside a box): where it stops, the
                             extension shows its background colour instead of the bare backdrop */
                int holes = 0, c0 = ((CX - hB[44]) >> 3) & 63, n1;
                for (int x = 0; x < 33; x++) if (md_tile_empty(pl_ent(bbase_cur, rowB[44] >> 3, c0 + x) & 0x7FF)) holes++;
                if (holes) {
                    int dc = b_dominant(rowB[44], &n1);
                    if (dc) { u16 p0[64]; pal_at(top + 44, p0); ext_bdcol[s] = (u16)(0x8000 | p0[dc]); }
                }
                if (holes || bx_t >= 0) {
                    /* the box's columns, in plane B's own scroll */
                    int la = bx_lt < 0 ? 0 : bx_lt > 87 ? 87 : bx_lt, sh = hA[la] - hB[44];
                    int b0 = ((box_c0 * 8 + sh) >> 3) & 63, b1 = ((box_c1 * 8 + 7 + sh) >> 3) & 63;
                    wall_fill(s, rowB, hB, CX, pB, cB, bx_t >= 0 ? b0 : -1, b1); wall_on[s] = 1;
                }
            }
            int eb = b_empty_row();
            if (eb < 0) { upl = EXT_TOP; dnl = need_dn; }   /* no empty row to hide plane B: no flat lines */
            ext_top[s] = (u8)upl; ext_bot[s] = (u8)dnl; ext_il[s] = (u8)iL;
            dbg_menu[s][0] = upl; dbg_menu[s][1] = dnl; dbg_menu[s][2] = eb; dbg_menu[s][3] = rb0; dbg_menu[s][4] = rbL; dbg_menu[s][5] = iL;
            dbg_menu[s][6] = m_upn[s]; dbg_menu[s][7] = m_urow[s]; dbg_menu[s][8] = m_dnn[s]; dbg_menu[s][9] = m_dnrep[s]; dbg_menu[s][10] = hB[0]; dbg_menu[s][11] = transp_row_a; dbg_menu[s][12] = crop_cur[s]; dbg_menu[s][13] = perB | (pB << 1) | ((cB & 15) << 5); dbg_menu[s][14] = perA | (pA << 1) | ((cA & 15) << 5); dbg_menu[s][15] = ih;
            {   /* plain-fill colour: the edge colour of the picture, as the DS shows it on that line */
                u16 p0[64]; pal_at(menu_ptop[s], p0);
                if (upl < EXT_TOP) fill_top[s] = m_ucol[s] ? p0[m_ucol[s]] : p0[0];
                pal_at(top + iL, p0);
                if (dnl < need_dn) fill_bot[s] = m_dcol[s] ? p0[m_dcol[s]] : p0[0];
                if (hint_generic) {   /* the map: the sea (backdrop) all round, not the colour its edge happens to have */
                    pal_at(top + 44, p0); fill_top[s] = fill_bot[s] = p0[md.vdp.reg[7] & 0x3F];
                }
            }
            int utop = (rb0 & ~7) - 8 * m_upn[s];    /* first row of the picture above the view */
            int aup = 0, adn = 0;
            if (!perA && ih < 0 && rowA[1] == rowA[0] + 1 && !a_board_block(abase, rowA[0])) aup = a_connected(abase, rowA[0], hA[0], CX, -1, EXT_TOP);
            if (!perA && rowA[87] == rowA[86] + 1) adn = a_connected(abase, rowA[87], hA[87], CX, 1, VIEW_H - EXT_TOP - 88);
            if (!perB && !hint_generic && (m_uprep[s] || upl < EXT_TOP)) {
                /* the sky goes on above as one flat colour (a repeated plain row or the plain fill):
                   if it is blue, open it up (not over the end-of-race map: that is seen from above) */
                int skyidx = m_uprep[s] ? plane_pixel(bbase_cur, (CX - hB[0]) & 511, m_urow[s] & 511) : m_ucol[s];
                u16 p0[64]; pal_at(menu_ptop[s], p0);
                u16 S = p0[skyidx];
                int rr = S & 31, gg = (S >> 5) & 31, bl = (S >> 10) & 31;
                int span = m_uprep[s] ? (rb0 - utop) & 511 : upl;  /* picture rows shown above the view */
                int blue = (bl >= 12 && bl > rr + 4 && bl >= gg) ||
                           (bl >= 6 && bl >= rr + 5 && bl >= gg + 3);   /* (or a night sky, dark blue: the menus' beach) */
                /* a hazy plain fill over a skyline (the MD never shows that sky): blue at the top,
                   fading into the haze colour down at the horizon */
                int hazy = 0;
                if (!blue && !m_uprep[s] && upl < EXT_TOP - 8 && rr + gg + bl >= 36) {
                    int nsky = b_count_visible(rb0 - upl, skyidx, hB[0]);
                    hazy = nsky >= 24 && nsky <= 120;
                }
                if ((blue || hazy) && span < EXT_TOP - 8) {
                    sky_t *k = &sky[s];
                    int ptB = EXT_TOP - span;
                    k->on = 1; k->skycol = blue ? S : (u16)SKY_BLUE; memcpy(k->bgpal, p0, sizeof(k->bgpal));
                    if (hazy) {
                        k->grad = 1;
                        int n = ptB > 1 ? ptB : 1, br = SKY_BLUE & 31, bg = (SKY_BLUE >> 5) & 31, bb = (SKY_BLUE >> 10) & 31;
                        for (int d = 0; d < 64; d++) {
                            int t = d >= n ? 256 : d * 256 / n; t = t * t / 256;          /* haze only near the horizon */
                            sky_grad[s][d] = (u16)((br + (rr - br) * t / 256) | ((bg + (gg - bg) * t / 256) << 5) | ((bb + (bl - bb) * t / 256) << 10));
                        }
                    }
                    /* the picture's first rows may still be plain sky: the cut is at the first row with clouds */
                    int R = sky_first_row(s, bbase_cur, rb0 - span, skyidx);
                    int capok = R - rb0 <= 2 && !sky_own_top(R, rb0 - span, skyidx);   /* only what the screen's top edge really cuts */
                    {   /* caps take the colours of the line they continue (menus change palettes per line) */
                        int lc = R - rb0; if (lc < 26) lc = 26; if (lc > 87) lc = 87;   /* past any line-by-line upload */
                        pal_at(top + lc, k->bgpal);
                    }
                    if (capok) sky_cap(s, 1, bbase_cur, R, hB[0], CX, skyidx, EXT_TOP + (R - rb0));
                    else { k->used[1] = 0; k->keyok[1] = 0; }
                    if (!perA && ih < 0) sky_cap(s, 0, abase, rowA[0] - aup, hA[0], CX, -1, EXT_TOP - aup);
                    else { k->used[0] = 0; k->keyok[0] = 0; }
                    int ybot = ptB - 2;                            /* clouds stay above the picture */
                    (void)ybot; k->nclouds = 0;                    /* (no drifting clouds of the DS's own: the user found them ugly) */
                    k->cloud_y[0] = (s16)(k->nclouds == 2 ? -3 : ybot - 28);
                    k->cloud_y[1] = (s16)(ybot - 28);
                }
            }
            for (int d = 0; d < EXT_TOP; d++) {
                int k = EXT_TOP - d, r = rb0 - k;
                if (perB) {                                   /* virtual row rb0-k = view line n*P-k, shifted n*c columns */
                    int P = pB * 8, n = (k + P - 1) / P, i = n * P - k;
                    T[d].bg2h = (u16)((CX - hB[i] + n * cB * 8) & 511); T[d].bg2v = (u16)((rowB[i] - d) & 511);
                } else {
                    if (r < utop) r = m_urow[s] >= 0 ? m_urow[s] : utop;   /* past the picture: a one-colour row */
                    T[d].bg2h = (u16)((CX - hB[0]) & 511);
                    T[d].bg2v = (u16)(((k <= upl ? r : eb) - d) & 511);
                }
                if (perA) {
                    int P = pA * 8, n = (k + P - 1) / P, i = n * P - k;
                    T[d].bg1h = (u16)((CX - hA[i] + n * cA * 8) & 511); T[d].bg1v = (u16)((rowA[i] - d) & 511);
                } else if (ih >= 0) {
                    T[d].bg1h = (u16)((CX - hA[ih]) & 511); T[d].bg1v = (u16)((rowA[ih] - d) & 511);
                } else if (k <= aup) {                       /* the object crossing the top edge goes on */
                    T[d].bg1h = (u16)((CX - hA[0]) & 511); T[d].bg1v = (u16)((rowA[0] - k - d) & 511);
                } else { T[d].bg1h = 0; T[d].bg1v = (u16)((transp_row_a - d) & 511); }
            }
            int dbot = (rbL & ~7) + 8 * m_dnn[s] + 7;  /* last row of the picture below the view */
            for (int d = EXT_TOP + iL + 1; d < 193; d++) {
                int k = d - (EXT_TOP + iL), r = rbL + k;
                if (perB) {
                    int P = pB * 8, n = (k + P - 1) / P, i = iL + k - n * P;
                    T[d].bg2h = (u16)((CX - hB[i] - n * cB * 8) & 511); T[d].bg2v = (u16)((rowB[i] - d) & 511);
                } else {
                    if (r > dbot) r = hint_generic ? eb : dbot - 7 + ((r - dbot - 1) & 7);   /* the map: plain sea past it */
                    if (sk_row >= 0) r = sk_row;                 /* below specks taken out: the clean line goes on */
                    T[d].bg2h = (u16)((CX - hB[iL]) & 511);
                    T[d].bg2v = (u16)(((k <= dnl ? r : eb) - d) & 511);
                }
                int kA = d - (EXT_TOP + 87);
                if (perA && kA > 0) {
                    int P = pA * 8, n = (kA + P - 1) / P, i = 87 + kA - n * P;
                    T[d].bg1h = (u16)((CX - hA[i] - n * cA * 8) & 511); T[d].bg1v = (u16)((rowA[i] - d) & 511);
                } else if (kA > 0 && nl_use) {
                    int hs, r = FZ[s].on ? nl_line_fz(s, 87 + kA, &hs) : nl_line(s, 87 + kA, &hs);
                    if (FZ[s].on) hs += CX - FZ[s].cx;
                    T[d].bg1h = (u16)((CX - hs) & 511); T[d].bg1v = (u16)((r - d) & 511);
                } else if (kA > 0 && kA <= adn) {
                    T[d].bg1h = (u16)((CX - hA[87]) & 511); T[d].bg1v = (u16)((rowA[87] + kA - d) & 511);
                } else { T[d].bg1h = 0; T[d].bg1v = (u16)((transp_row_a - d) & 511); }
            }
            if (perB && wm_on[s]) {
                /* the wallpaper drifting on (gearbox screen): every line moves by the same amount, each
                   brought back into the view's own rows by whole periods of the pattern */
                int P = pB * 8, R0 = rowB[0];
                for (int d = 0; d < VIEW_H; d++) {
                    int R = ((T[d].bg2v + d) & 511) + wm_dr[s], off = ((R - R0 + 256) & 511) - 256, n = 0;
                    while (off > 87) { off -= P; n++; }
                    while (off < 0) { off += P; n--; }
                    T[d].bg2h = (u16)((T[d].bg2h - wm_dh[s] - n * cB * 8) & 511);
                    T[d].bg2v = (u16)((R0 + off - d) & 511);
                }
            }
        }
        {   /* a box filling the view grows up to the top of the screen, its text in the middle */
            int lt = bx_lt, bt = bx_t, S0 = bt >= 0 ? box_build(s, bt) : -1;
            if (bt >= 0) {
                int la = lt < 0 ? 0 : lt > 87 ? 87 : lt, x0 = (box_cl * 8 + hA[la]) & 511;
                box_x0[s] = x0 >= 256 ? x0 - 512 : x0; box_clv[s] = box_cl; box_la[s] = la;
            }
            box_on[s] = S0 >= 0;
            if (S0 >= 0) {
                /* the box keeps its bottom edge where the game has it and grows upwards by the
                   extension's height: pattern lines go in above and below the text. It follows the
                   game's own lines (dropping in from above, squashed while it bounces) */
                int vt = EXT_TOP, ptop = vt / 2, r0 = bt * 8, jt = box_jt, jb = box_jb;
                int h = (CX - hA[jt]) & 511, d = lt, yt = (rowA[jt] - r0) & 511;
                int ylast = -1, jlast = jt;
                int yb = (rowA[jb] - r0) & 511;
                /* dropping in: on the DS the box (taller by the extension) comes in from the screen's
                   top edge too, its bottom edge moving in step from line 0 to where it rests, not
                   showing up already the extension's height down */
                int dropg = lt <= 0 && (yb == 87 || (jt == 0 && yb >= 79)), off = 0;
                if (dropg) {                            /* where it is on the DS, followed evenly (box_smooth); */
                    /* (by its first row's line: its last row's line where the game shows it whole) */
                    int o16 = box_smooth(s, lt * (88 + vt) * 16 / 88);
                    off = o16 >= 0 ? (o16 + 8) >> 4 : -((-o16 + 8) >> 4);
                } else bsm_on[s] = 0;
                int scaled = dropg && (lt < 0 || off < 0), dsb = 87 + vt + off;
                if (scaled) d = off;
                for (int q = 0; q < 193; q++) box_ld[s][q] = -1;
                for (int j = lt; d < VIEW_H; j++) {                         /* past the view: straight on */
                    int y = j < jt ? yt - (jt - j) : j <= jb ? (rowA[j] - r0) & 511 : yb + (j - jb);
                    if (y > 87) break;
                    int n = 0, base = 0;
                    if (ylast < 8 && y >= 8) { n = ptop; base = y - 8 - ptop; }                /* above the text */
                    else if (ylast < 80 && y >= 80) { n = vt - ptop; base = ylast - 8 + 1; }  /* below it */
                    int jc = j < 0 ? 0 : j > 87 ? 87 : j;               /* colours of the game's line (the titles' raster gradient) */
                    for (int k = 0; k < n; k++, d++) {
                        int v = base + k;
                        if (d >= 0 && d < VIEW_H) { T[d].bg1h = (u16)h; T[d].bg1v = (u16)((S0 * 8 + ((v % 48) + 48) % 48 - d) & 511); box_ld[s][d] = (s16)(k < n / 2 ? jlast : jc); }
                    }
                    if (d >= 0 && d < VIEW_H) { T[d].bg1h = (u16)h; T[d].bg1v = (u16)((r0 + y - d) & 511); box_ld[s][d] = (s16)jc; }
                    d++; ylast = y; jlast = jc;
                }
                if (scaled) {
                    /* between the box's DS bottom edge and the view lines the game gives to the box:
                       the scene the box slides over (its plane A rows continued up from the first
                       line below the box; above the view, only the background plane) */
                    int jc = jb + 1 <= 87 ? jb + 1 : 87;
                    /* a scene that is plane A's repeating pattern too (the ORIGINAL mode's wallpaper: its
                       names on plane A over plane B's): that pattern goes on up, period by period, from
                       the view's lines below the box (not the rows right above them: the boxes) */
                    int lp = (md.frame - lper_f[s] < 120 && jb < 87) ? lper_pA[s] * 8 : 0;
                    for (int g = dsb + 1 < 0 ? 0 : dsb + 1; g <= vt + jb && g < VIEW_H; g++) {
                        int j = g - vt;
                        if (lp > 0) {
                            int kk = jc - j, n = (kk + lp - 1) / lp, i = j + n * lp;
                            if (i <= 87) { T[g].bg1h = (u16)((CX - hA[i] + n * lper_cA[s] * 8) & 511); T[g].bg1v = (u16)((rowA[i] - g) & 511); box_ld[s][g] = -1; continue; }
                        }
                        if (j < 0 || jb == 87) { T[g].bg1h = 0; T[g].bg1v = (u16)((transp_row_a - g) & 511); }   /* (landed in the game, not yet on the DS: no line below it) */
                        else { T[g].bg1h = (u16)((CX - hA[jc]) & 511); T[g].bg1v = (u16)((rowA[jc] - (jc - j) - g) & 511); }
                        box_ld[s][g] = -1;
                    }
                }
                u32 k2 = 0x811C9DC5u;
                for (int q = 0; q < VIEW_H; q++) k2 = (k2 ^ (u32)(box_ld[s][q] + 1)) * 16777619u;
                box_ld_key[s] = k2;
            }
#ifdef DBG_BOX
            { extern volatile int dbg_box[2][8]; dbg_box[s][0] = md.frame; dbg_box[s][1] = bt; dbg_box[s][2] = lt; dbg_box[s][3] = box_jb; dbg_box[s][4] = box_x0[s]; dbg_box[s][5] = bsm_on[s] ? bsm_disp[s] : 9999; dbg_box[s][6] = S0; dbg_box[s][7] = CX; }
#endif
        }
        if (hint_generic && !box_on[s]) mapx_apply(s, T, rowA, rowB, hA, hB, CX);
        if (hint_generic && !box_on[s] && (mx_known[s] ? mx_world[s] : ram16(0xB5E2) == 0) && !bsplit_cur[s]) {
            /* the world map is only as tall as the view: up a little, so the sea is shared above and below it
               (not the name entry after it: there, the ORIGINAL mode's invitation's height and sky) */
            const int S = MAP_UP; int eb2 = b_empty_row();
            for (int d = 0; d < VIEW_H - S; d++) {
                T[d] = T[d + S];
                T[d].bg1v = (u16)(T[d].bg1v + S); T[d].bg2v = (u16)(T[d].bg2v + S);   /* same rows, S lines higher */
            }
            for (int d = VIEW_H - S; d < VIEW_H; d++) {
                T[d].bg1h = 0; T[d].bg1v = (u16)((transp_row_a - d) & 511);
                T[d].bg2h = 0; T[d].bg2v = (u16)(((eb2 >= 0 ? eb2 : T[VIEW_H - S - 1].bg2v + VIEW_H - S - 1) - d) & 511);
            }
            menu_vt[s] = EXT_TOP - S;
        }
        /* (only where plane B is the game's own rows: not with rows the DS writes into its map, which
           the copy of the high tiles does not have) */
        if (bsplit_cur[s] && (ext_top[s] || ext_bot[s] || box_on[s] || wall_on[s] || mapx_on[s] || prof_on[s] || mp_on[s] || chk_on[s])) bsplit_cur[s] = 0;
        for (int d = 0; d < 193; d++) { T[d].bg3h = T[d].bg1h; T[d].bg3v = T[d].bg1v; }   /* (BG3: plane A's low tiles, where plane A is) */
        if (bsplit_cur[s]) for (int d = 0; d < 193; d++) { T[d].bg1h = T[d].bg2h; T[d].bg1v = T[d].bg2v; }   /* BG1: plane B's high tiles */
        nf_update(s, T, rowB, hB, CX);
        return;
    }
    if (screen_mode[s] == MODE_SIMPLE && credits_on) {
        for (int d = 0; d < 193; d++) {
            int L = CR_L0 + d; if (L > 223) L = 223;
            if (s == 0) {                                 /* top: the names (MD lines 0..191) over the starry sky (its 112 lines, repeated) */
                int La = d > 223 ? 223 : d, ra = (La + line_vsa[La]) & 511, Lb = d < 112 ? d : d - 112, rb = (Lb + line_vsb[Lb]) & 511;
                T[d].bg1h = (u16)((CROP_X - hs_line(La, 0)) & 511); T[d].bg1v = (u16)((ra - d) & 511);
                T[d].bg2h = (u16)((CROP_X - hs_line(Lb, 1)) & 511); T[d].bg2v = (u16)((rb - d) & 511);
                T[d].bg3h = T[d].bg1h; T[d].bg3v = T[d].bg1v;
            } else {                                      /* bottom: sky, mountains, the window's scene; no names */
                int rb = (L + line_vsb[L]) & 511;
                T[d].bg2h = (u16)((CROP_X - hs_line(L, 1)) & 511); T[d].bg2v = (u16)((rb - d) & 511);
                T[d].bg1h = 0; T[d].bg1v = (u16)((transp_row_a - d) & 511);
                T[d].bg3h = 0; T[d].bg3v = (u16)((L - d) & 255);   /* MAP_P row = window row */
            }
        }
        return;
    }
    if (screen_mode[s] == MODE_SIMPLE) {
        /* full-screen scenes: one tall picture across the hinge (MD 0..111 at the bottom of the
           top screen, 112..223 at the top of the bottom screen) */
        top = s ? 112 : 0;
        for (int d = 0; d < 193; d++) {
            int L = top + d - simple_y[s];
            if (L < top) L = top;
            if (L > top + 111) L = top + 111;
            int ra = (L + line_vsa[L]) & 511, rb = (L + line_vsb[L]) & 511;
            T[d].bg1h = (u16)((CROP_X - hs_line(L, 0)) & 511); T[d].bg1v = (u16)((ra - d) & 511);
            T[d].bg2h = (u16)((CROP_X - hs_line(L, 1)) & 511); T[d].bg2v = (u16)((rb - d) & 511);
            T[d].bg3h = T[d].bg1h; T[d].bg3v = T[d].bg1v;
        }
        return;
    }
    /* extra sky: plane A transparent; plane B continues upwards only through rows that are pure sky
       (rows above the view can hold art the MD never shows); above that, a flat sky fill */
    int rb0 = rowB[0];
    /* Each view's scenery is a strip in plane B (MD rows 112.. for the top view, 184.. for the
       bottom one); when the horizon is low the game repeats the strip's first row over the top
       lines. When the scenery rises, the strip rows above the view's first line are scenery too:
       they go on up into the DS's extra lines, not cut where the MD screen starts. Above the
       strip: flat sky. */
    static int strip_top[2] = {112, 184};
    if (rowB[0] == rowB[1] && rowB[1] == rowB[2] && abs(rowB[0] - (s ? 184 : 112)) <= 16) strip_top[s] = rowB[0];
    int kshow = rb0 - strip_top[s];
    if (kshow < 0 || kshow > 96) kshow = 0;
    if (kshow > EXT_TOP_R) kshow = EXT_TOP_R;
    static int c_key[2] = {-1, -1}, c_nearest[2], c_found[2], c_repl[2], c_scol[2], c_kmax[2];
    int key = (rb0 | (rowB[1] << 9) | ((hB[0] & 511) << 18) | (rowB[4] & 0x1F) << 27) ^ (kshow ? strip_top[s] * 40503 : 0);
    if (sky_stale[s] || key != c_key[s]) {
        int nearest = rb0, found = 0;    /* nearest uniform row in either direction */
        for (int n = 0; n < 24; n++) {
            if (b_solid(rb0 + n)) { nearest = (rb0 + n) & 511; found = 1; break; }
            if (b_solid(rb0 - n)) { nearest = (rb0 - n) & 511; found = 1; break; }
        }
        int repl = rowB[0] == rowB[1] && !b_solid(rb0) && found;
        int r0 = repl ? nearest : rb0;
        int n1, scol = b_dominant(r0, &n1);
        if (b_count_visible(r0, scol, hB[0]) < 96) {   /* the view's top line is not mostly sky */
            if (found) scol = b_dominant(nearest, &n1);
            else { int c2 = b_dominant(rowB[4], &n1); if (c2) scol = c2; }
        }
#ifndef NO_SKYSTRIP
        if (kshow) {                     /* strip rows shown above the view: the flat sky over them goes on
                                            from the strip's top row (the sky the game repeats when the
                                            horizon is low), not from the view's top line (as the scenery
                                            rises that is the haze under the sky: a pale slab with a band
                                            of sky under it) */
            int n2, c2 = b_dominant(strip_top[s], &n2);
            if (c2 && b_count_visible(strip_top[s], c2, hB[0]) >= 96) scol = c2;
        }
#endif
        int kmax = 0;                    /* rows above the view that are pure sky */
        if (b_count_visible(r0, scol, hB[0]) >= 96)
            while (kmax < EXT_TOP_R && b_count_visible(r0 - kmax - 1, scol, hB[0]) >= 122) kmax++;
        c_key[s] = key; c_nearest[s] = nearest; c_found[s] = found; c_repl[s] = repl; c_scol[s] = scol; c_kmax[s] = kmax;
        sky_stale[s] = 0;
    }
    int nearest = c_nearest[s], scol = c_scol[s];
    int kmax = kshow ? kshow : rb0 == strip_top[s] ? 0 : c_kmax[s];   /* rows shown above the view */
    {   extern volatile int32_t dbg_sky[2][24];
        for (int i = 0; i < 8; i++) { dbg_sky[s][i] = rowB[i * 2]; dbg_sky[s][8 + i] = hB[i * 2]; }
        dbg_sky[s][16] = c_repl[s]; dbg_sky[s][17] = nearest; dbg_sky[s][18] = scol; dbg_sky[s][19] = kmax; dbg_sky[s][20] = line_vsb[0]; dbg_sky[s][21] = line_vsb[1]; dbg_sky[s][22] = line_vsb[2];
    }
    if (c_repl[s]) {
        /* the game repeats a non-uniform row at the top: use a uniform sky row instead */
        for (int i = 0; i < 88 && rowB[i] == rb0; i++) rowB[i] = nearest;
        rb0 = nearest;
    }
    if (kmax < EXT_TOP_R && scol) {
        /* the flat sky above takes its colour from the view's sky, at once (a new area's sky, its
           fade: the extra sky changes with the view's, no line where the MD screen starts). Some
           courses cycle that colour (the aquarium's water shimmers every few frames), harmless in
           the few lines the MD shows, a flashing slab in the DS's extra sky: when the colour goes
           back to one it had in the last 24 frames, it is cycling, and the extra sky takes the
           average of those frames (until it has not cycled for ~1 s). */
        set_sky_tile(253);
        u16 p0[64]; pal_at(top, p0);
        u16 c = p0[scol];
        static u16 hist[2][24], lastc[2]; static u8 hn[2], hi_[2], cyc[2];
        if (!hn[s] || screen_mode_prev[s] != MODE_RACE) { for (int i = 0; i < 24; i++) hist[s][i] = c; hn[s] = 1; lastc[s] = c; cyc[s] = 0; }
        if (c != lastc[s]) {
            for (int i = 0; i < 24; i++) if (hist[s][i] == c) { cyc[s] = 60; break; }
            lastc[s] = c;
        }
        hist[s][hi_[s]] = c; hi_[s] = (u8)((hi_[s] + 1) % 24);
        if (cyc[s]) {
            cyc[s]--;
            int r = 0, g = 0, b = 0;
            for (int i = 0; i < 24; i++) { r += hist[s][i] & 31; g += (hist[s][i] >> 5) & 31; b += (hist[s][i] >> 10) & 31; }
            sky_fill[s] = (u16)(((r + 12) / 24) | (((g + 12) / 24) << 5) | (((b + 12) / 24) << 10));
        } else sky_fill[s] = c;
        /* the scenery's top edge is cut where the MD screen starts (clouds, hills): round it off
           above the view, as in the menus */
        int R = sky_first_row(s, bbase_cur, rb0 - kmax, scol);
        /* the line that shows that row: above the view (strip rows shown there), or in it (the game
           often repeats a sky row over the first lines, so the scenery's top can lie a few lines
           down, not cut at all) */
        int iR = R < rb0 ? -(rb0 - R) : R == rb0 ? 0 : -999;
        for (int i = 0; i < 88 && iR == -999; i++) if (rowB[i] == (R & 511)) iR = i;
        if (iR != -999 && iR + kmax <= 2 && !sky_own_top(R, rb0 - kmax, scol)) {   /* only what the top of the picture really cuts */
            sky_t *k = &sky[s];
            k->on = 1; k->nclouds = 0; k->used[0] = 0; k->keyok[0] = 0; k->grad = 0; k->skycol = c;
            pal_at(top + (iR > 0 ? iR : 0), k->bgpal);
            sky_cap(s, 1, bbase_cur, R, hB[0], CROP_X, scol, EXT_TOP_R + iR);
        }
    }
    /* plane A above the view: the band at the top of the view (gantries such as START, which rise
       out of the view as the car passes under them) goes on upwards through the plane rows above it,
       which hold the rest of the gantry (or nothing); not where the band is the road itself */
    int ka = 0;
    if (rowA[0] < 256 && rowA[1] == rowA[0] + 1 && rowA[2] == rowA[0] + 2 && hA[1] == hA[0] && hA[2] == hA[0])
        ka = rowA[0] < EXT_TOP_R ? rowA[0] : EXT_TOP_R;
#ifndef NO_KA_VIS
    {   /* only the view's own rows of the plane: the game keeps each view's band of plane A (as of plane
           B) in rows 112-183 (top view) and 184-255 (bottom view); above them are the other view's rows
           (in the forest, the top view's tree line and haze: a strip of trees over the bottom view's sky) */
        int own = rowA[0] - (s ? 184 : 112);
        if (ka > own) ka = own > 0 ? own : 0;
    }
#endif
    for (int d = 0; d < EXT_TOP_R; d++) {
        int k = EXT_TOP_R - d;
        T[d].bg1h = 0; T[d].bg1v = (u16)((transp_row_a - d) & 511);
        if (k <= ka) { T[d].bg1h = (u16)((CROP_X - hA[0]) & 511); T[d].bg1v = (u16)((rowA[0] - k - d) & 511); }
        T[d].bg2h = (u16)((CROP_X - hB[0]) & 511); T[d].bg2v = (u16)(((k <= kmax ? rb0 - k : rb0) - d) & 511);
        if (k > kmax && scol) { T[d].bg3pa = 256; T[d].bg3x = 0; T[d].bg3y = (4 * 8 + 4) << 8; }
    }

    for (int i = 0; i < 88; i++) {
        int d = EXT_TOP_R + i;
        T[d].bg1h = (u16)((CROP_X - hA[i]) & 511); T[d].bg1v = (u16)((rowA[i] - d) & 511);
        T[d].bg2h = (u16)((CROP_X - hB[i]) & 511); T[d].bg2v = (u16)((rowB[i] - d) & 511);
    }
    /* near road: affine continuation of the last real road line. The bottom view's last lines
       (MD 197..200) are not road (rows jump back, scroll 0): the road continues from before them. */
    int il = 87;                         /* last real road line: the h-scroll must stay continuous */
    while (il > H + 4 && il > 9 && (hA[il] - hA[il - 1] > 24 || hA[il] - hA[il - 1] < -24)) il--;
    {   extern volatile int32_t dbg_near[2][24];
        for (int i = 0; i < 6; i++) { dbg_near[s][i] = rowA[82 + i]; dbg_near[s][6 + i] = hA[82 + i]; }
        dbg_near[s][12] = H; dbg_near[s][13] = il; dbg_near[s][14] = top;
        for (int i = 0; i < 3; i++) dbg_near[s][21 + i] = rowA[76 + i * 2];
    }
    int cx87 = 256 + hA[il] - CROP_X;                      /* road centre column on screen */
    int slope16 = ((hA[il] - hA[il - 9]) << 16) / 9;
    int variant = (rowA[il] - 256) >> 6;
    /* The road is a triangle in plane A (64 rows per variant, one row per depth): below the view the
       game's own rows go on as long as there are any (edges, lines, the bridge's edge stay right);
       past the triangle's last row, that row widens on (affine BG3). */
    int rv = (rowA[il] - 256) & 63, r9 = (rowA[il - 9] - 256) & 63;
    s32 dr16 = ((rv - r9) << 16) / 9;
    if (dr16 < (1 << 15)) dr16 = 1 << 15;
    if (dr16 > (2 << 16)) dr16 = 2 << 16;
    for (int d = EXT_TOP_R + il + 1; d < VIEW_H; d++) {
        int k = d - (EXT_TOP_R + il);
        /* straight on: depth and side shift both go on as they end, so the stripes stay straight
           lines in the direction they already had */
        int kk = k;
        s32 cx16 = (cx87 << 16) + slope16 * kk;
        s32 vr16 = (rv << 16) + dr16 * k;
        T[d].bg2h = (u16)((CROP_X - hB[il]) & 511); T[d].bg2v = (u16)((rowB[il] - d) & 511);
        if (vr16 < (64 << 16)) {                           /* a row of the road itself */
            int hx = hA[il] + (int)(((s64)slope16 * kk) >> 16);
            T[d].bg1h = (u16)((CROP_X - hx) & 511); T[d].bg1v = (u16)((256 + variant * 64 + (vr16 >> 16) - d) & 511);
            T[d].bg3pa = 256; T[d].bg3pb = 0; T[d].bg3pc = 0; T[d].bg3pd = 0; T[d].bg3x = 0; T[d].bg3y = (8 * 8) << 8;   /* transparent */
            continue;
        }
        s32 pa = (s32)(((s64)(256 * 63) << 16) / vr16);   /* 8.8 texture step per pixel: width grows with depth */
        if (pa < 64) pa = 64;
        T[d].bg1h = 0; T[d].bg1v = (u16)((transp_row_a - d) & 511);   /* plane A: transparent row */
        T[d].bg3pa = (u16)pa; T[d].bg3pb = 0; T[d].bg3pc = 0; T[d].bg3pd = 0;
        T[d].bg3x = (256 << 8) - (s32)(((s64)cx16 * pa) >> 16);
        T[d].bg3y = (variant * 8 + 4) << 8;
    }
    for (int d = VIEW_H; d < 193; d++) T[d] = T[VIEW_H - 1];
}

/* ---- HUD (BG0): the MD panel (plane B rows 0..2 top / 3..5 bottom) re-laid for 256 px ----
   Rows 20..22: the panel's columns 1..31 in their own order (player, gear, lap | TIME | message box |
   POS), 248 px, centred by a 4 px BG0 scroll. Row 23: the rev bar and the speed in the panel's small
   font (its columns 32..39 do not fit beside the box): the big speed digits are read from the panel.
   The panel and its box are BG0 in 256-colour mode with their own tiles (one per cell): transparent
   pixels of the box become black, the panel's background on the MD. */
#define HUD_R0 20
#define HUD_T0 320                       /* first 8bpp tile of the HUD (tile base = TIL_N; below it: the car pictures in menus) */
#define HUD_CELLS (31 * 3 + 7 + 3 + 4)
enum { HK_PANEL, HK_DIGIT, HK_FIXED, HK_SLASH };
static u8 hud_ds_r[HUD_CELLS], hud_ds_c[HUD_CELLS], hud_md_r[HUD_CELLS], hud_md_c[HUD_CELLS], hud_box[HUD_CELLS], hud_kind[HUD_CELLS];
static u16 hud_fixed[HUD_CELLS];
static int hud_n;
static u16 hud_ent[2][HUD_CELLS];
static u32 hud_tdirty[64];                /* MD tiles whose pixels changed since the HUD was last built */
static void hud_add(int r, int c, int kind, int mr, int mc, u16 fixed)
{
    hud_ds_r[hud_n] = (u8)r; hud_ds_c[hud_n] = (u8)c; hud_md_r[hud_n] = (u8)mr; hud_md_c[hud_n] = (u8)mc;
    hud_kind[hud_n] = (u8)kind; hud_fixed[hud_n] = fixed; hud_box[hud_n] = kind == HK_PANEL && mc >= 17 && mc <= 27; hud_n++;
}
static void hud_init(void)
{
    hud_n = 0;
    for (int r = 0; r < 3; r++) for (int c = 0; c < 31; c++) hud_add(HUD_R0 + r, c, HK_PANEL, r, c + 1, 0);
    for (int c = 0; c < 7; c++) hud_add(HUD_R0 + 3, 14 + c, HK_PANEL, 0, 32 + c, 0);        /* rev bar */
    for (int c = 0; c < 3; c++) hud_add(HUD_R0 + 3, 22 + c, HK_DIGIT, 1, 32 + c, 0);        /* speed */
    hud_add(HUD_R0 + 3, 26, HK_FIXED, 0, 0, 0x8015);                                        /* K */
    hud_add(HUD_R0 + 3, 27, HK_FIXED, 0, 0, 0x8017);                                        /* M */
    hud_add(HUD_R0 + 3, 28, HK_SLASH, 0, 0, 0xFFFE);                                        /* / */
    hud_add(HUD_R0 + 3, 29, HK_FIXED, 0, 0, 0x8012);                                        /* H */
    memset(hud_ent, 0xFF, sizeof(hud_ent));
}
static void hud_convert(int s, int k, u16 e)
{
    u16 *dst = (u16 *)((u8 *)(s ? BG_GFX_SUB : BG_GFX) + TIL_N + (HUD_T0 + k) * 64);
    if (hud_kind[k] == HK_SLASH) {                       /* the panel's font has no '/': drawn here, white */
        static const u8 sl[8] = {0x00, 0x03, 0x06, 0x0C, 0x18, 0x30, 0x60, 0x00};
        for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x += 2) {
            int a = (sl[y] >> (7 - x)) & 1, b = (sl[y] >> (6 - x)) & 1;
            dst[y * 4 + x / 2] = (u16)((a ? 2 : 254) | ((b ? 2 : 254) << 8));
        }
        return;
    }
    const u8 *src = &md.vdp.vram[(e & 0x7FF) * 32];
    int pal = ((e >> 13) & 3) * 16, z = hud_box[k] ? 255 : 254;   /* panel is opaque: 254 = its background */
    for (int i = 0; i < 32; i++) {
        int hi = src[i] >> 4, lo = src[i] & 15;
        dst[i] = (u16)((hi ? pal + hi : z) | ((lo ? pal + lo : z) << 8));
    }
}
static void build_hud(int s)
{
    u16 *m = (u16 *)((u8 *)(s ? BG_GFX_SUB : BG_GFX) + MAP_H);
    int r0 = s ? 3 : 0, show = screen_mode[s] != MODE_SIMPLE;
    static u8 blank_done[2];
    if (!blank_done[s]) {               /* tile HUD_T0 + HUD_CELLS: solid panel background */
        u16 *t = (u16 *)((u8 *)(s ? BG_GFX_SUB : BG_GFX) + TIL_N + (HUD_T0 + HUD_CELLS) * 64);
        for (int i = 0; i < 32; i++) t[i] = 254 | (254 << 8);
        blank_done[s] = 1;
    }
    /* the map is put together here and only then written, entry by entry where it changed: written
       straight into VRAM (all blank first, then each cell) it could be shown half done when this runs
       while the screen draws the panel (a line or two of the message box blank for a frame) */
    u16 nm[(24 - HUD_R0) * 32];
    for (int i = 0; i < (24 - HUD_R0) * 32; i++) nm[i] = show ? HUD_T0 + HUD_CELLS : 0;
    for (int k = 0; k < hud_n; k++) {
        int mi = (hud_ds_r[k] - HUD_R0) * 32 + hud_ds_c[k];
        if (!show) { nm[mi] = 0; hud_ent[s][k] = 0xFFFF; continue; }
        u16 e;
        if (hud_kind[k] == HK_PANEL) e = PB.shadow[(r0 + hud_md_r[k]) * 64 + hud_md_c[k]];
        else if (hud_kind[k] == HK_DIGIT) {              /* big digit (tiles 0x2A + 2d) -> small (0x01 + d), same colours */
            u16 b = PB.shadow[(r0 + hud_md_r[k]) * 64 + hud_md_c[k]];
            int t = b & 0x7FF;
            e = t >= 0x2A && t <= 0x3C && !((t - 0x2A) & 1) ? (u16)((b & 0xE000) | (0x01 + ((t - 0x2A) >> 1))) : 0;
        } else e = hud_fixed[k];
        if (!e) { nm[mi] = HUD_T0 + HUD_CELLS; hud_ent[s][k] = 0; continue; }
        int t = e & 0x7FF;
        if (e != hud_ent[s][k] || (hud_kind[k] != HK_SLASH && (hud_tdirty[t >> 5] & (1u << (t & 31))))) { hud_convert(s, k, e); hud_ent[s][k] = e; }
        nm[mi] = (u16)((HUD_T0 + k) | ((e & 0x0800) ? 0x0400 : 0) | ((e & 0x1000) ? 0x0800 : 0));
    }
    for (int i = 0; i < (24 - HUD_R0) * 32; i++) if (m[HUD_R0 * 32 + i] != nm[i]) m[HUD_R0 * 32 + i] = nm[i];
    if (s == 1) memset(hud_tdirty, 0, sizeof(hud_tdirty));
}

/* ---- sprites ---- */
static const u8 obj_shape_size[5][5][2] = {   /* [W][H] -> {shape, size}; 0xFF invalid */
    {{0}},
    {{0}, {0, 0}, {2, 0}, {0xFF}, {2, 1}},
    {{0}, {1, 0}, {0, 1}, {0xFF}, {2, 2}},
    {{0}},
    {{0}, {1, 1}, {1, 2}, {0xFF}, {0, 2}},
};
/* race: sprites in the zone above the view (the MD hides it under the panel) */
#define TZN 32                                /* pieces followed at the top of the view and above it */
static struct { int n; s16 x[TZN], y[TZN]; u8 sz[TZN]; u16 at[TZN]; u8 ok[TZN], inz[TZN]; u8 tl[TZN][16][32]; } tz[2];
static struct { int on, n, t; s32 y16[TZN]; s16 x[TZN]; u8 sz[TZN]; u16 at[TZN]; s32 vy16; u8 tl[TZN][16][32]; } gh[2];
static s32 vyest[2];
/* colours of what rises out at the top, taken when it got there: the game may load the next
   course's palette while its copy is still on the DS's taller screen (DS sprite palettes 8..11) */
static u16 zpal[2][64], zpal_pub[2][2][64];
static int ds_md_line(int s, int d);
static u8 fade_pub[2][2];                     /* [buffer][screen] alpha (0..16) of a sign rising out at the top */
static u8 logo_x0_pub[2][2], logo_y1_pub[2][2]; /* [buffer][screen] demo race logo framed above the panel: left x (0 none), bottom line */
/* demo race: the game's logos (OUTRUNNERS on one view, SEGA on the other: sprite tiles 0x40..0x5B,
   16 px high, palette 3; only the demo uses those tiles in a race) */
static inline int demo_logo(u16 at, int sz) { int t = at & 0x7FF; return t >= 0x40 && t < 0x5C && (sz & 3) == 1 && ((at >> 13) & 3) == 3; }
static s16 glob_rest[2], glob_rx0[2], glob_rx1[2]; static u8 glob_seen[2] = {255, 255}, glob_pals[2];   /* globe: rest x, its last whole extent */
static u8 sky_pub[2][2], cl_slot[2][2], cl_n[2][2];   /* [buffer][screen] open sky: palette + drifting clouds */
static u32 sky_vsig[2][2][SKY_CAPB + 1];      /* [buffer][screen] what each reserved slot holds (skip the copy) */
static u16 sky_pal[2][2][80];                 /* OBJ palettes 4..7 (BG colours for the caps) + 15 (clouds) */
extern volatile u32 vblank_count;
/* Race: what goes up out of the view. Above the view the MD hides it (the screen's top edge, or
   the panel over the bottom view) and the game soon reuses its VRAM; the DS shows those lines.
   Pieces at the top of the view and above it are followed from frame to frame with their pixels:
   above the view a rising piece keeps the pixels it had, in the colours it had. When the game
   drops a rising object (not just draws it with other tiles) it is carried on up to the edge. */
static void race_track(int s, const u8 *v, u32 sat, int top)
{
    int cn = 0; s16 cx_[TZN], cy_[TZN]; u8 csz[TZN]; u16 cat[TZN];
    int lk = 0, sum = 0, cnt = 0;
    for (int i = 0; i < 80; i++) {
        const u8 *e = &v[sat + lk * 8];
        int y = (rd16(e) & 0x3FF) - 128, sz = e[2]; u16 at = rd16(e + 4); int x = (rd16(e + 6) & 0x1FF) - 128;
        int view = md.sat_view[lk] != 0xFF ? md.sat_view[lk] : (y >= 104);
        int h = (sz & 3) + 1;
        if (view == s && x > -127 && y - top < 32 && y - top + h * 8 > -MASK_ZONE && cn < TZN) {
            cx_[cn] = (s16)x; cy_[cn] = (s16)y; csz[cn] = (u8)sz; cat[cn] = at;
            if (y - top < 0) for (int j = 0; j < tz[s].n; j++) if (tz[s].at[j] == at && tz[s].inz[j]) { sum += y - tz[s].y[j]; cnt++; break; }
            cn++;
        }
        lk = e[3] & 0x7F; if (!lk) break;
    }
    if (cnt) vyest[s] = (vyest[s] * 3 + (sum * 16 / cnt)) / 4;
    int rising = vyest[s] < -4;
    if (!gh[s].on && rising) {                        /* moving up, now dropped by the game: ghost it */
        int gn = 0;
        for (int j = 0; j < tz[s].n && gn < TZN; j++) {
            if (!tz[s].inz[j] || !tz[s].ok[j]) continue;
            int still = 0;
            for (int k2 = 0; k2 < cn; k2++) if (cat[k2] == tz[s].at[j]) still = 1;
            if (!still) {                                 /* pixels as last shown: the game reuses that VRAM */
                gh[s].y16[gn] = tz[s].y[j] << 4; gh[s].x[gn] = tz[s].x[j]; gh[s].sz[gn] = tz[s].sz[j]; gh[s].at[gn] = tz[s].at[j];
                memcpy(gh[s].tl[gn], tz[s].tl[j], sizeof(gh[s].tl[gn])); gn++;
            }
        }
        if (gn >= 2) {                                /* gone, not just drawn with other tiles (it grows as it comes) */
            int x0 = 999, x1 = -999, y0 = 999, y1 = -999, alive = 0;
            for (int j = 0; j < gn; j++) {
                int w = ((gh[s].sz[j] >> 2) & 3) + 1, h = (gh[s].sz[j] & 3) + 1, y = gh[s].y16[j] >> 4;
                if (gh[s].x[j] < x0) x0 = gh[s].x[j];
                if (gh[s].x[j] + w * 8 > x1) x1 = gh[s].x[j] + w * 8;
                if (y < y0) y0 = y;
                if (y + h * 8 > y1) y1 = y + h * 8;
            }
            for (int k2 = 0; k2 < cn && !alive; k2++) {
                int w = ((csz[k2] >> 2) & 3) + 1, h = (csz[k2] & 3) + 1;
                if (cx_[k2] < x1 + 8 && cx_[k2] + w * 8 > x0 - 8 && cy_[k2] < y1 + 8 && cy_[k2] + h * 8 > y0 - 8) alive = 1;
            }
            /* the parts of it still at the top of the view go with it; if it reached well down into
               the view the game ended the whole object there (a piece carried on alone would float) */
            for (int j = 0; j < tz[s].n && !alive; j++) {
                if (tz[s].inz[j] || !tz[s].ok[j]) continue;
                int still = 0;
                for (int k2 = 0; k2 < cn; k2++) if (cat[k2] == tz[s].at[j]) still = 1;
                int w = ((tz[s].sz[j] >> 2) & 3) + 1, h = (tz[s].sz[j] & 3) + 1;
                if (still || tz[s].x[j] >= x1 + 8 || tz[s].x[j] + w * 8 <= x0 - 8 || tz[s].y[j] >= y1 + 8 || tz[s].y[j] + h * 8 <= y0 - 8) continue;
                if (tz[s].y[j] - top + h * 8 > 16) alive = 1;
                else if (gn < TZN) {
                    gh[s].y16[gn] = tz[s].y[j] << 4; gh[s].x[gn] = tz[s].x[j]; gh[s].sz[gn] = tz[s].sz[j]; gh[s].at[gn] = tz[s].at[j];
                    memcpy(gh[s].tl[gn], tz[s].tl[j], sizeof(gh[s].tl[gn])); gn++;
                }
            }
            if (!alive) { gh[s].on = 1; gh[s].n = gn; gh[s].t = 0; gh[s].vy16 = vyest[s] < -48 ? vyest[s] : -32; }
        }
    }
    int old_n = tz[s].n; u16 old_at[TZN]; u8 old_sz[TZN], old_ok[TZN];
    memcpy(old_at, tz[s].at, sizeof(old_at)); memcpy(old_sz, tz[s].sz, sizeof(old_sz)); memcpy(old_ok, tz[s].ok, sizeof(old_ok));
    static u8 old_tl[TZN][16][32];
    memcpy(old_tl, tz[s].tl, sizeof(old_tl));
    int kept = 0;
    tz[s].n = cn;
    for (int j = 0; j < cn; j++) {
        tz[s].x[j] = cx_[j]; tz[s].y[j] = cy_[j]; tz[s].sz[j] = csz[j]; tz[s].at[j] = cat[j];
        int w = ((csz[j] >> 2) & 3) + 1, h = (csz[j] & 3) + 1, t0 = cat[j] & 0x7FF;
        int inz = cy_[j] - top < 0, keep = -1;
        for (int k2 = 0; k2 < old_n; k2++) if (old_at[k2] == cat[j] && old_sz[k2] == csz[j]) { keep = k2; break; }
        tz[s].inz[j] = (u8)inz;
        if (inz && rising && keep >= 0 && old_ok[keep]) { memcpy(tz[s].tl[j], old_tl[keep], sizeof(tz[s].tl[j])); tz[s].ok[j] = 1; kept = 1; }
        else {                                        /* in the view, or new up there (an animation frame) */
            for (int q = 0; q < w * h; q++) memcpy(tz[s].tl[j][q], conv[(t0 + q) & 0x7FF], 32);
            tz[s].ok[j] = 1;
        }
    }
    if (!kept && !gh[s].on) pal_at(ds_md_line(s, view_top(s) + 44), zpal[s]);   /* colours held while something is up there */
}

/* ---- the staff roll: the DS port's credit before the game's names ----
   While the night sky settles (the game keeps the roll still for some seconds) the credit fades in in
   the middle of the top screen, lettered and coloured like the game's own credits; once the roll
   moves it goes up with it, ahead of the first title. Sprites on the top screen (the staff roll puts
   the game's sprites on the bottom one), own palette 13, tiles at the end of the OBJ buffer. Only
   for a staff roll seen from its start (the roll still at line 0). */
#include "ds_credit.h"
#define DC_PAL   13
#define DC_Y     ((192 - DC_H) / 2)
#define DC_T_IN  300                  /* MD frames into the staff roll before it fades in (as the sky darkens) */
static u8 dc_tiles_ok[2], dc_k_pub[2], dc_state;   /* state: 0 none, 1 still, 2 going up with the roll, 3 done */
static u32 dc_t0; static int dc_vs_prev, dc_scroll;
static int dc_update(void)                    /* -> fade level 0..16 (0: not shown) */
{
    int vs = md.vdp.vsram[0] & 0x3FF;
    if (!dc_state) { dc_state = vs == 0 ? 1 : 3; dc_t0 = md.frame; dc_vs_prev = vs; dc_scroll = 0; }
    if (dc_state == 1 && vs != 0) { dc_state = 2; dc_vs_prev = vs; }
    if (dc_state == 2) { int d = (vs - dc_vs_prev) & 0x3FF; if (d < 64) dc_scroll += d; dc_vs_prev = vs; }
    if (dc_state == 2 && DC_Y - dc_scroll + DC_H <= 0) dc_state = 3;
    if (dc_state == 3) return 0;
    int el = (int)(md.frame - dc_t0) - DC_T_IN;
    return el <= 0 ? 0 : el >= 32 ? 16 : el / 2;
}
static void build_sprites(int s)
{
    const u8 *v = md.vdp.vram;
    u32 sat = (md.vdp.reg[5] & 0x7F) << 9;
    u8 *objvram = (u8 *)(s ? SPRITE_GFX_SUB : SPRITE_GFX);
    int mode = screen_mode[s];
    int top = s ? 112 : 0;
    int yoff = view_top(s);
    int ylim = mode == MODE_SIMPLE ? yoff + 112 : mode == MODE_RACE ? VIEW_H : yoff + 88 + MASK_ZONE;
    int ymin = (mode == MODE_SIMPLE || (mode == MODE_MENU && prof_on[s])) ? 0 : yoff - MASK_ZONE;   /* sprites the MD hides under a panel continue */
    if (ylim > VIEW_H && mode != MODE_SIMPLE) ylim = VIEW_H;
    int cred = mode == MODE_SIMPLE && credits_on;     /* staff roll: the cars on the bottom screen only */
    if (cred) { ylim = 192; ymin = 0; }
    int prof = mode == MODE_MENU && prof_on[s];
    int n = 0, link = 0, tilepos = wb * 1024, tilemax = tilepos + 1024;
    int dck = 0, dcb = wb * 1024 + 1024 - DC_NSPR * 32;   /* the port's credit (top screen, staff roll) */
    if (!s) {
        if (cred) { dck = dc_update(); tilemax = dcb; }
        else { dc_tiles_ok[wb] = 0; if (mode != MODE_SIMPLE) dc_state = 0; }
        dc_k_pub[wb] = (u8)dck;
    }
    int skyon = ((mode == MODE_MENU && !prof_on[s]) || mode == MODE_RACE) && sky[s].on;
    int sky_res = mode == MODE_RACE ? 12 * 8 : SKY_TILES, sky_nb = mode == MODE_RACE ? 12 : SKY_CAPB;
    if (skyon) tilemax -= sky_res;                     /* kept for the open sky (caps, clouds) */
    int nmax = skyon ? 128 - sky_nb - 2 : 128;
    u16 *oam = scr[s].oam;
    int fade = 16;           /* signs rising out at the top fade as they go (the MD slides them under the panel) */
    /* menus: a short text label in sprites cut by the crop ("(c) 1994 SEGA") slides in, like plane labels:
       8-px-high, high-priority, palette-0 sprites side by side on one line */
    s16 lab_dx[80], lab_dy[80]; memset(lab_dx, 0, sizeof(lab_dx)); memset(lab_dy, 0, sizeof(lab_dy));
    s16 glob_dx = 0, glob_dy = 0, glob_x0 = 0, glob_x1 = 0; u8 glob_pal = 0xFF;
    if (glob_seen[s] < 255) glob_seen[s]++;
    if (mode == MODE_MENU && !prof) {
        /* ORIGINAL: the turning globe is a grid of 32-px-wide sprites (columns of 32+32+16 lines, one
           palette), partly off the left edge of the DS crop (or of the MD screen). The DS has room for
           all of it: bring it in and up a little. */
        for (int pal = 0; pal < 4 && glob_pal == 0xFF; pal++) {
            int gn = 0, gx0 = 999, gx1 = -999, lk = 0, xs[8], nx = 0;
            for (int i = 0; i < 80; i++) {
                const u8 *e = &v[sat + lk * 8];
                int y = (rd16(e) & 0x3FF) - 128, sz = e[2]; u16 at = rd16(e + 4); int x = (rd16(e + 6) & 0x1FF) - 128;
                int view = md.sat_view[lk] != 0xFF ? md.sat_view[lk] : (y >= 104);
                int hh = sz & 3;
                if (view == s && ((sz >> 2) & 3) == 3 && (hh == 3 || hh == 1) && ((at >> 13) & 3) == pal && x > -127 && y - top >= -8 && y - top < 88) {
                    gn++; if (x < gx0) gx0 = x; if (x + 32 > gx1) gx1 = x + 32;
                    int k2 = 0; while (k2 < nx && xs[k2] != x) k2++;
                    if (k2 == nx && nx < 8) xs[nx++] = x;
                }
                lk = e[3] & 0x7F; if (!lk) break;
            }
            int grid = nx >= 3 && gn >= nx * 3 - 1 && gx1 - gx0 == nx * 32;
            if (grid && gx1 - gx0 <= 160 && gx0 - crop_cur[s] < 8) {
                /* the offset is taken where the globe first shows up and then kept: when the game
                   slides it out to the left (car chosen) it goes on moving */
                if (glob_seen[s] > 30 || gx0 > glob_rest[s]) glob_rest[s] = (s16)gx0;   /* where it rests (slides in from the left, out to the left) */
                glob_seen[s] = 0; glob_pals[s] = (u8)pal;
                glob_pal = (u8)pal; glob_dx = (s16)(16 - glob_rest[s]); glob_dy = -12; glob_x0 = (s16)gx0; glob_x1 = (s16)gx1;
                glob_rx0[s] = (s16)gx0; glob_rx1[s] = (s16)gx1;
            }
        }
    }
    if (mode == MODE_MENU && !prof && glob_pal == 0xFF && glob_seen[s] <= 30) {
        /* a frame where the turning globe's grid is incomplete: keep moving it, or it jumps */
        glob_pal = glob_pals[s]; glob_dx = (s16)(16 - glob_rest[s]); glob_dy = -12; glob_x0 = -999; glob_x1 = 999;
    }
    if (mode == MODE_MENU && !prof) {
        s16 ly[80], lx[80], lw[80]; u8 ls[80]; int nl = 0, lk = 0;
        for (int i = 0; i < 80; i++) {
            const u8 *e = &v[sat + lk * 8];
            int y = (rd16(e) & 0x3FF) - 128, sz = e[2]; u16 at = rd16(e + 4); int x = (rd16(e + 6) & 0x1FF) - 128;
            int view = md.sat_view[lk] != 0xFF ? md.sat_view[lk] : (y >= 104);
            if (view == s && (sz & 3) == 0 && (at & 0x8000) && !((at >> 13) & 3) && x > -127) {
                ly[nl] = (s16)y; lx[nl] = (s16)x; lw[nl] = (s16)((((sz >> 2) & 3) + 1) * 8); ls[nl] = (u8)lk; nl++;
            }
            lk = e[3] & 0x7F; if (!lk) break;
        }
        u8 used[80]; memset(used, 0, sizeof(used));
        for (int a = 0; a < nl; a++) {
            if (used[a]) continue;
            int x0 = lx[a], x1 = lx[a] + lw[a], grow = 1;
            u8 mem[80]; int nm = 0; mem[nm++] = (u8)a; used[a] = 1;
            while (grow) {
                grow = 0;
                for (int b = 0; b < nl; b++) if (!used[b] && ly[b] == ly[a] && lx[b] <= x1 + 16 && lx[b] + lw[b] >= x0 - 16) {
                    used[b] = 1; mem[nm++] = (u8)b; if (lx[b] < x0) x0 = lx[b]; if (lx[b] + lw[b] > x1) x1 = lx[b] + lw[b]; grow = 1;
                }
            }
            int mv = 0, cx = crop_cur[s];
            if (nm >= 2 && x1 - x0 <= 112) { if (x1 > cx + 256) mv = x1 - (cx + 256) + 4; else if (x0 < cx) mv = x0 - cx - 4; }
            /* a label on the MD view's last text line ("(c) 1994 SEGA" on the title) sits just above the
               panel there: on the DS too, below the extended picture, by the message box */
            int dv = 0, ly0 = ly[a] - top;
            if (nm >= 2 && ly0 >= 80 && ly0 < 88 && ext_bot[s]) dv = VIEW_H - 2 - 8 - (ly0 + yoff);
            if (dv < 0) dv = 0;
            for (int k = 0; k < nm; k++) { lab_dx[ls[mem[k]]] = (s16)mv; lab_dy[ls[mem[k]]] = (s16)dv; }
        }
    }
    if (mode == MODE_RACE) race_track(s, v, sat, top);
    /* demo race: the logo sits at the right edge of the MD screen (8 px in, 2 lines above the panel),
       past the DS crop: framed the same way in the DS screen's bottom-right corner */
    int lgo_x0 = 999, lgo_x1 = -999, lgo_y0 = 999, lgo_y1 = -999;
    logo_x0_pub[wb][s] = 0;
    if (mode == MODE_RACE) {
        int lk = 0;
        for (int i = 0; i < 80; i++) {
            const u8 *e = &v[sat + lk * 8];
            int y = (rd16(e) & 0x3FF) - 128, sz = e[2]; u16 at = rd16(e + 4); int x = (rd16(e + 6) & 0x1FF) - 128;
            int view = md.sat_view[lk] != 0xFF ? md.sat_view[lk] : (y >= 104);
            if (view == s && demo_logo(at, sz) && x > -127 && y - top >= -16 && y - top < 88) {
                int wpx = (((sz >> 2) & 3) + 1) * 8;
                if (x < lgo_x0) lgo_x0 = x; if (x + wpx > lgo_x1) lgo_x1 = x + wpx;
                if (y < lgo_y0) lgo_y0 = y; if (y + 16 > lgo_y1) lgo_y1 = y + 16;
            }
            lk = e[3] & 0x7F; if (!lk) break;
        }
        if (lgo_x1 > lgo_x0 && lgo_x1 - lgo_x0 <= 120) {
            int x0 = lgo_x0 - lgo_x1 + 248;
            logo_x0_pub[wb][s] = (u8)(x0 < 1 ? 1 : x0); logo_y1_pub[wb][s] = (u8)(VIEW_H - 2);
        } else lgo_x1 = -999;
    }
#ifndef NO_SPR_MASK
    /* the MD's sprite masking (a sprite at x 0 after another on its lines hides the later ones there):
       the gearbox screen hides the crowd under the dropping boards that way (the boards are plane A
       below the sprites); on the DS, whose boards are taller and come down at their own place, the
       sprites the MD masks are hidden on the lines the DS's boards cover (and shown below them) */
    static u8 mk_seen[256], mk_on[256];
    const int mk_use = mode == MODE_MENU && box_on[s];
    if (mk_use) { memset(mk_seen, 0, sizeof(mk_seen)); memset(mk_on, 0, sizeof(mk_on)); }
#endif
    for (int i = 0; i < 80; i++) {
        const u8 *e = &v[sat + link * 8];
        int y = (rd16(e) & 0x3FF) - 128, sz = e[2]; int nl = e[3] & 0x7F;
        u16 at = rd16(e + 4); int x = (rd16(e + 6) & 0x1FF) - 128;
        int w = ((sz >> 2) & 3) + 1, h = (sz & 3) + 1;
#ifndef NO_SPR_MASK
        int behind = 0;
        if (mk_use) {
            int l0 = y < 0 ? 0 : y, l1 = y + h * 8 > 256 ? 256 : y + h * 8;
            if (x == -128) { for (int l = l0; l < l1; l++) if (mk_seen[l]) mk_on[l] = 1; }
            else for (int l = l0; l < l1; l++) { behind |= mk_on[l]; mk_seen[l] = 1; }
        }
#endif
        int view = md.sat_view[link] != 0xFF ? md.sat_view[link] : (y >= 104);
        int belongs = s ? view == 1 : view == 0;
        int W = w == 3 ? 4 : w, Hh = h == 3 ? 4 : h;
        int dy = y - top + yoff + lab_dy[link], dx = x - crop_cur[s] - lab_dx[link];
        if (cred) { belongs = s == 1; dy = y - CR_L0; dx = x - CROP_X; }
        if (mode == MODE_MENU && hint_generic && map_sign_x1[s] > map_sign_x0[s] && view == s &&
            x >= map_sign_x0[s] - 8 && x + w * 8 <= map_sign_x1[s] + 8 && y >= map_sign_y0[s] - 8 && y < map_sign_y1[s] + 8) {
            /* end-of-race map: the EAST / WEST sign keeps to the screen edge on its side: it slides in
               from that edge as on the MD (whose screen edge is matched with the DS's), and while parked
               off the MD screen it stays off the DS screen. The MD parks it a few pixels short of the
               edge (2 on the left): the sea showed in that sliver; it now touches the edge */
            if ((map_sign_x0[s] + map_sign_x1[s]) / 2 < 160) { int g = map_sign_x0[s]; dx = x - (g > 0 && g <= 8 ? g : 0); }
            else { int g = 320 - map_sign_x1[s]; dx = x - 64 + (g > 0 && g <= 8 ? g : 0); }
        }
        if (glob_pal != 0xFF && ((at >> 13) & 3) == glob_pal && w == 4 && x >= glob_x0 && x < glob_x1 && y - top >= -8 && y - top < 88) { dx += glob_dx + crop_cur[s]; dy += glob_dy; }
        /* the red course marks on the globe (8x8 sprites over it): they move with it */
        else if (glob_pal != 0xFF && w == 1 && h == 1 && x >= glob_rx0[s] && x + 8 <= glob_rx1[s] && y - top >= -8 && y - top < 88) { dx += glob_dx + crop_cur[s]; dy += glob_dy; }
        if (mode == MODE_MENU && nf_on[s] && view == s && x + w * 8 <= NF_SPR_X1 && y - top >= -8 && y - top < 88) dx += NF_SPR_DX;   /* name entry: the driver, the car */
        if (prof && x >= PROF_X0) {      /* car name: moves with the spec sheet */
            int l = y - top; dx = x - PROF_SX;
            dy = (l >= 0 && l < 88 && prof_map[s][l] >= 0) ? prof_map[s][l] : 400;
            if (mp_on[s]) { dx = x - mp_nx0[s] + 4; dy = l - mp_ny0[s] + 3; }   /* car picture: name in the top-left corner */
        }
        if (lgo_x1 > -999 && view == s && demo_logo(at, sz) && x > -127 && y - top >= -16 && y - top < 88) {
            dx = x - lgo_x1 + 248; dy = y - lgo_y0 + VIEW_H - 2 - (lgo_y1 - lgo_y0);
        }
        if (at & 0x1000) dy -= (Hh - h) * 8;
        if (at & 0x0800) dx -= (W - w) * 8;
        int parked = mode == MODE_MENU && !prof && (y - top + h * 8 <= 0 || y - top >= 88);   /* off the MD screen */
        int fz = -1;                                   /* race, above the view: the pixels followed (see race_track) */
        if (mode == MODE_RACE && belongs && y - top < 0) {
            for (int j = 0; j < tz[s].n; j++) if (tz[s].at[j] == at && tz[s].sz[j] == sz) { fz = j; break; }
            if (fz < 0 || !tz[s].ok[fz]) parked = 1;
        }
        if (belongs && !parked && n < nmax && dy < ylim && dy + Hh * 8 > (ymin > 0 ? ymin : 0) && dx < 256 && dx + W * 8 > 0 && x > -127) {
            int need = (W * Hh + 1) & ~1;
            if (tilepos + need <= tilemax) {
                int t0 = at & 0x7FF;
                for (int r = 0; r < Hh; r++)
                    for (int c = 0; c < W; c++) {
                        u8 *dst = objvram + (tilepos + r * W + c) * 32;
                        if (c < w && r < h) memcpy(dst, fz >= 0 ? tz[s].tl[fz][c * h + r] : conv[(t0 + c * h + r) & 0x7FF], 32);
                        else memset(dst, 0, 32);
                    }
#ifndef NO_SPR_MASK
                if (behind)                     /* its pixel rows on the DS's board lines: cleared (flipped: the hardware flips the rows) */
                    for (int q = 0; q < Hh * 8; q++) {
                        int d = dy + q;
                        if (d < 0 || d >= VIEW_H || box_ld[s][d] < 0) continue;
                        int sr = (at & 0x1000) ? Hh * 8 - 1 - q : q;
                        for (int c = 0; c < W; c++) memset(objvram + (tilepos + (sr >> 3) * W + c) * 32 + (sr & 7) * 4, 0, 4);
                    }
#endif
                const u8 *ss = obj_shape_size[W][Hh];
                u16 a0 = (u16)((dy & 0xFF) | (ss[0] << 14));
                /* a sign rising out at the top goes on, solid, through the DS's taller screen (the MD
                   hides it under the panel there; a fading copy looked like a glitch) */
                u16 a1 = (u16)((dx & 0x1FF) | (ss[1] << 14) | ((at & 0x0800) ? (1 << 12) : 0) | ((at & 0x1000) ? (1 << 13) : 0));
                int opri = mode == MODE_RACE ? ((at & 0x8000) ? 0 : 1) : ((at & 0x8000) ? 1 : 2);
                u16 a2 = (u16)((tilepos >> 1) | (opri << 10) | ((((at >> 13) & 3) + (fz >= 0 ? 8 : 0)) << 12));
                oam[n * 4] = a0; oam[n * 4 + 1] = a1; oam[n * 4 + 2] = a2; oam[n * 4 + 3] = 0;
                n++; tilepos += need;
            }
        }
        link = nl;
        if (!link) break;
    }
    if (mode == MODE_RACE) {
        /* A sign leaving through the top is dropped by the game once it reaches the upper edge of the
           panel zone; on the DS that edge is the top of the screen, so it would vanish in full view.
           Carry it on upwards (same tiles, same speed) until it is out of the screen. */
        if (gh[s].on) {
            int alive = 0;
            gh[s].t++;
            for (int j = 0; j < gh[s].n; j++) {
                gh[s].y16[j] += gh[s].vy16;
                int y = gh[s].y16[j] >> 4, x = gh[s].x[j], sz = gh[s].sz[j]; u16 at = gh[s].at[j];
                int w = ((sz >> 2) & 3) + 1, h = (sz & 3) + 1, W = w == 3 ? 4 : w, Hh = h == 3 ? 4 : h;
                int dy = y - top + yoff, dx = x - crop_cur[s];
                if (dy + h * 8 <= 0) continue;
                alive = 1;
                int need = (W * Hh + 1) & ~1;
                if (n >= 128 || tilepos + need > tilemax || dx >= 256 || dx + W * 8 <= 0) continue;
                int t0 = at & 0x7FF;
                for (int r = 0; r < Hh; r++)
                    for (int c = 0; c < W; c++) {
                        u8 *dst = objvram + (tilepos + r * W + c) * 32;
                        if (c < w && r < h) memcpy(dst, gh[s].tl[j][c * h + r], 32); else memset(dst, 0, 32);
                    }
                (void)t0;
                const u8 *ss = obj_shape_size[W][Hh];
                oam[n * 4] = (u16)((dy & 0xFF) | (ss[0] << 14));
                oam[n * 4 + 1] = (u16)((dx & 0x1FF) | (ss[1] << 14) | ((at & 0x0800) ? (1 << 12) : 0) | ((at & 0x1000) ? (1 << 13) : 0));
                oam[n * 4 + 2] = (u16)((tilepos >> 1) | (((at & 0x8000) ? 0 : 1) << 10) | ((((at >> 13) & 3) + 8) << 12));
                oam[n * 4 + 3] = 0;
                n++; tilepos += need;
            }
            if (!alive || gh[s].t > 60) gh[s].on = 0;
        }
    }
    sky_pub[wb][s] = 0; cl_n[wb][s] = 0;
    if (!skyon || mode == MODE_RACE || tilepos > wb * 1024 + 1024 - SKY_TILES) memset(sky_vsig[wb][s], 0, sizeof(sky_vsig[wb][s]));   /* slots reused */
    if (skyon) {
        sky_t *k = &sky[s];
        int base = wb * 1024 + 1024 - sky_res;
        if (!cloud_made) sky_make_clouds();
        int nb = 0;
        for (int pl = 0; pl < 2; pl++)                  /* caps: plane A's in front of plane B's */
            for (int bk = 0; bk < 16; bk++) {
                if (!(k->used[pl] & (1 << bk)) || n >= 128 || nb >= sky_nb) continue;
                int sx = ((bk * 32 - k->capx0[pl]) & 511); if (sx >= 480) sx -= 512;   /* -32 .. 479 */
                if (sx >= 256 || sx <= -32) continue;
                int tp = base + nb * 8;
                u32 sg = (k->key[pl] ^ (u32)(pl * 16 + bk + 1) * 0x9E3779B1u) | 1;
                if (sky_vsig[wb][s][nb] != sg) { memcpy(objvram + tp * 32, k->tl[pl][bk], 8 * 32); sky_vsig[wb][s][nb] = sg; }
                nb++;
                oam[n * 4] = (u16)((k->capy[pl] & 0xFF) | (1 << 14));                    /* wide 32x16 */
                oam[n * 4 + 1] = (u16)((sx & 0x1FF) | (2 << 14));
                oam[n * 4 + 2] = (u16)((tp >> 1) | (3 << 10) | ((4 + k->pal[pl][bk]) << 12));
                oam[n * 4 + 3] = 0;
                n++;
            }
        if (k->nclouds && n + k->nclouds <= 128) {
            int tp = base + SKY_CAPB * 8;
            if (sky_vsig[wb][s][SKY_CAPB] != 1) { memcpy(objvram + tp * 32, cloud_tl, sizeof(cloud_tl)); sky_vsig[wb][s][SKY_CAPB] = 1; }
            cl_slot[wb][s] = (u8)n; cl_n[wb][s] = k->nclouds;
            for (int c = 0; c < k->nclouds; c++) {
                oam[n * 4] = (u16)((k->cloud_y[c] & 0xFF) | (1 << 14));                 /* wide 64x32 */
                oam[n * 4 + 1] = (u16)((sky_cloud_x(s, c, vblank_count) & 0x1FF) | (3 << 14));
                oam[n * 4 + 2] = (u16)(((tp + c * 32) >> 1) | (3 << 10) | (15 << 12));
                oam[n * 4 + 3] = 0;
                n++;
            }
        }
        memcpy(sky_pal[wb][s], k->bgpal, 128);
        {   u16 *cp = &sky_pal[wb][s][64]; u16 S = k->skycol;
            cp[0] = 0; cp[1] = sky_mix(S, 5); cp[2] = sky_mix(S, 8); cp[3] = sky_mix(S, 11); cp[4] = sky_mix(S, 14); cp[5] = 0xFFFF;
            for (int i = 6; i < 16; i++) cp[i] = 0xFFFF; }
        sky_pub[wb][s] = 1;
    }
    if (dck) {
        if (!dc_tiles_ok[wb]) { memcpy(objvram + dcb * 32, dc_tiles, sizeof(dc_tiles)); dc_tiles_ok[wb] = 1; }
        int y0 = DC_Y - dc_scroll;
        for (int i = 0; i < DC_NSPR && n < 128; i++) {
            int y = y0 + dc_spr_xy[i][1];
            if (y >= 192 || y + 32 <= 0) continue;
            oam[n * 4] = (u16)((y & 0xFF) | (1 << 14));                              /* wide 64x32 */
            oam[n * 4 + 1] = (u16)((dc_spr_xy[i][0] & 0x1FF) | (3 << 14));
            oam[n * 4 + 2] = (u16)(((dcb + i * 32) >> 1) | (0 << 10) | (DC_PAL << 12));
            oam[n * 4 + 3] = 0;
            n++;
        }
    }
    for (int i = n; i < 128; i++) { oam[i * 4] = ATTR0_DISABLED; oam[i * 4 + 1] = 0; oam[i * 4 + 2] = 0; }
    scr[s].nobj = n;
    fade_pub[wb][s] = (u8)(fade > 16 ? 16 : fade);
    memcpy(zpal_pub[wb][s], zpal[s], sizeof(zpal[s]));
}

/* ---- palettes: one 64-colour row per DS line, from the MD line that DS line shows ---- */
static int view_top(int s)
{
    int mode = screen_mode[s];
    return mode == MODE_SIMPLE ? simple_y[s] : mode == MODE_RACE ? EXT_TOP_R : menu_vt[s];
}
static int ds_md_line(int s, int d)
{
    if (screen_mode[s] == MODE_MENU && (prof_on[s] || chk_on[s]) && d < 193 && prof_src[s][d] >= 0) return prof_src[s][d];
    int mode = screen_mode[s];
    if (mode == MODE_SIMPLE && credits_on) return cr_pal_line(s, d > 191 ? 191 : d);
    if (mode == MODE_SIMPLE) { int top = s ? 112 : 0, L = top + d - simple_y[s]; return L < top ? top : L > top + 111 ? top + 111 : L; }
    int top = s ? 112 : 0;
    if (d >= VIEW_H) { int k = d - VIEW_H; if (k > 23) k = 23; return (s ? 200 : 88) + k; }   /* the panel's lines */
    int vt = view_top(s);
    if (d < vt) return mode == MODE_MENU ? menu_ptop[s] : top;
    if (d < vt + 88) return top + d - vt;
    return top + 87;
}
static int pal_buf_cur, pal_buf_prev = 2;
static u32 pal_key_prev[2] = {1, 1};
static u16 pal_line0_c[2][64], obj_pal_c[2][64], hud_bg_c[2];
static int pal_lo_c[2] = {1, 1}, pal_hi_c[2] = {0, 0};
static u32 pal_key(int s)
{
    return (pal_inputs_sum ^ (u32)screen_mode[s] * 0x9E3779B1u) + fill_top[s] * 7u + fill_bot[s] * 131u + (u32)s + ext_top[s] * 1009u + ext_bot[s] * 2003u + ext_il[s] * 4001u
           + ext_bdcol[s] * 65537u + (u32)view_top(s) * 257u + (u32)menu_ptop[s] * 17u + (prof_on[s] ? 0x51ED27u : 0) + (sky[s].grad ? 0x2545F491u : 0) + (box_on[s] ? box_ld_key[s] : 0);
}
/* reuse the previous palette buffer when neither screen's palette changed */
static void choose_pal_buffer(void)
{
    if (pal_key(0) == pal_key_prev[0] && pal_key(1) == pal_key_prev[1]) { pal_buf_cur = pal_buf_prev; return; }
    int busy1 = pal_live, busy2 = ready >= 0 ? pal_buf_of[ready] : -1;
    pal_buf_cur = 0; while (pal_buf_cur == busy1 || pal_buf_cur == busy2) pal_buf_cur++;
    pal_key_prev[0] = pal_key_prev[1] = 0;      /* force both screens to fill the new buffer */
}
volatile int32_t dbg_pal[2][4];
static u64 menu_keep;                         /* menus: entries held at the view's own value on every line */
static u32 pal_tmpl[3][2];                    /* [pal buffer][screen] key of the constant entries it holds */
static void build_palettes(int s)
{
    int mode = screen_mode[s];
    if (pal_buf_cur == pal_buf_prev && pal_key(s) == pal_key_prev[s]) {
        memcpy(pal_line0[wb][s], pal_line0_c[s], 128); memcpy(obj_pal[wb][s], obj_pal_c[s], 128);
        hud_bg[wb][s] = hud_bg_c[s];
        pal_lo[wb][s] = pal_lo_c[s]; pal_hi[wb][s] = pal_hi_c[s];
        return;
    }
    u8 Ld[193];
    if (mode == MODE_MENU && !prof_on[s]) {          /* the common layouts, without a call per line */
        int top = s ? 112 : 0, vt = view_top(s), pt = menu_ptop[s];
        int d = 0;
        for (; d < vt && d < VIEW_H; d++) Ld[d] = (u8)pt;
        for (; d < vt + 88 && d < VIEW_H; d++) Ld[d] = (u8)(top + d - vt);
        for (; d < VIEW_H; d++) Ld[d] = (u8)(top + 87);
        for (; d < 193; d++) { int k = (d < 192 ? d : 191) - VIEW_H; Ld[d] = (u8)((s ? 200 : 88) + (k > 23 ? 23 : k)); }
        if (box_on[s]) for (d = 0; d < VIEW_H; d++) if (box_ld[s][d] >= 0) Ld[d] = (u8)(top + box_ld[s][d]);   /* a stretched box: its lines keep their colours */
    } else
        for (int d = 0; d < 193; d++) Ld[d] = (u8)ds_md_line(s, d < 192 ? d : 191);
    /* plain-fill lines (menus): above the extension (d < f0) and below it (f1 <= d < VIEW_H) */
    int vtm = view_top(s);
    int f0 = mode == MODE_MENU ? vtm - ext_top[s] : 0, f1 = mode == MODE_MENU ? vtm + ext_il[s] + 1 + ext_bot[s] : VIEW_H;
    int ebd = mode == MODE_MENU && (ext_bdcol[s] & 0x8000);
    int sgr = mode == MODE_MENU && sky[s].grad;
    #define FILLE0(d, def) ((mode == MODE_MENU && (d) < f0) ? (sgr && (d) < 64 ? sky_grad[s][d] : fill_top[s]) : (mode == MODE_MENU && (d) >= f1 && (d) < VIEW_H) ? fill_bot[s] : \
                            (ebd && ((d) < vtm || ((d) >= vtm + 88 && (d) < VIEW_H))) ? (u16)(ext_bdcol[s] & 0x7FFF) : (def))
    /* pass 1: which entries change between the first and the last line of this screen */
    int Lmin = Ld[0], Lmax = Ld[0];
    for (int d = 1; d < 193; d++) { if (Ld[d] < Lmin) Lmin = Ld[d]; if (Ld[d] > Lmax) Lmax = Ld[d]; }
    int menu_pal = mode == MODE_MENU && !prof_on[s];
    u16 base[64];
    if (!menu_pal) { pal_seek_start(); pal_seek(Ld[0]); memcpy(base, pal_cur, 128); }
    if (!menu_pal && Lmin < Ld[0]) { pal_seek_start(); pal_seek(Lmin); }   /* lines out of order (moved layouts): scan from the first */
    int bd = md.vdp.reg[7] & 0x3F;
    u64 vary = 0;
    /* below the view the DS shows only the panel (an opaque BG0): writes the game makes during the
       panel lines matter there only for the panel's own palette lines (the menus switch the other
       view's palettes one entry per line under the panel) */
    int Lv = 999; u64 hudm = ~0ull;
    if (mode != MODE_SIMPLE && !menu_pal) {
        Lv = -1; for (int d = 0; d < VIEW_H; d++) if (Ld[d] > Lv) Lv = Ld[d];
        hudm = 1ull << bd; int r0 = s ? 3 : 0;
        for (int k = 0; k < hud_n; k++) { u16 e = PB.shadow[(r0 + hud_md_r[k]) * 64 + hud_md_c[k]]; hudm |= 0xFFFFull << (16 * ((e >> 13) & 3)); }
    }
    if (!menu_pal) {   /* an entry varies only if a write inside this screen's lines changes its value */
        u16 w[64]; memcpy(w, base, 128);
        u16 w0[64]; memcpy(w0, pal_cur, 128);
        for (int i = 0; i < 64; i++) if (w0[i] != base[i]) { vary |= 1ull << i; if (i == bd) vary |= 1; }
        memcpy(w, w0, 128);
        for (int j = pal_j; j < nhw && hw[j].line <= Lmax; j++)
            if (hw[j].kind == 0 && w[hw[j].idx] != hw[j].ds && (hw[j].line <= Lv || ((hudm >> hw[j].idx) & 1))) {
                w[hw[j].idx] = hw[j].ds; vary |= 1ull << hw[j].idx;
                if (hw[j].idx == bd) vary |= 1;
            }
    }
    if (mode == MODE_MENU && !prof_on[s]) {
        /* Split menus change the other view's palette one entry per line: 24 panel lines are not
           enough, so the writes spill into the first and last lines of the views (on the MD a few
           edge lines show some wrong colours). The DS keeps each view's own palette, as its middle
           line has it, on all its lines; only entries the game changes inside the view (a sky
           gradient) stay per line. Fewer bytes per HBlank, too: the transfers must fit in it. */
        int t0 = s ? 112 : 0;
        vary = 0;
        u16 w[64]; pal_seek_start(); pal_seek(t0 + 9); memcpy(w, pal_cur, 128);
        for (int j = pal_j; j < nhw; j++) {
            if (hw[j].line >= t0 + 78) break;
            if (hw[j].kind == 0 && w[hw[j].idx] != hw[j].ds) { w[hw[j].idx] = hw[j].ds; vary |= 1ull << hw[j].idx; if (hw[j].idx == bd) vary |= 1; }
        }
        pal_at(t0 + 44, base);
        menu_keep = ~vary;
    } else menu_keep = 0;
    u16 e0 = FILLE0(0, base[0]);
    if (mode == MODE_MENU && ((f0 > 0 && (fill_top[s] != base[0] || sgr)) || (f1 < VIEW_H && fill_bot[s] != base[0]))) vary |= 1;
    if (ebd && (ext_bdcol[s] & 0x7FFF) != base[0]) vary |= 1;
    int lo = 64, hi = -1;
    for (int i = 0; i < 64; i++) if (vary & (1ull << i)) { if (i < lo) lo = i; hi = i; }
    memcpy(pal_line0[wb][s], base, 128); pal_line0[wb][s][0] = e0;
    pal_at(ds_md_line(s, mode == MODE_SIMPLE ? simple_y[s] + 56 : view_top(s) + 44), obj_pal[wb][s]);
    { u16 hp[64]; pal_at(ds_md_line(s, VIEW_H + 12), hp); hud_bg[wb][s] = hp[0]; }
    memcpy(pal_line0_c[s], pal_line0[wb][s], 128); memcpy(obj_pal_c[s], obj_pal[wb][s], 128); hud_bg_c[s] = hud_bg[wb][s];
    pal_key_prev[s] = pal_key(s);
    if (hi < lo) { pal_lo[wb][s] = pal_lo_c[s] = 1; pal_hi[wb][s] = pal_hi_c[s] = 0; return; }
    lo &= ~1; hi |= 1;
    int W = hi - lo + 1;
    /* pass 2: one row per DS line. Writing the rows is slow (uncached main RAM, 193 rows): entries
       that do not vary are written only when this buffer does not hold them already */
    u16 *o = pal_rows[pal_buf_cur][s];
    u8 vi[64]; int nv = 0;
    for (int i = lo; i <= hi; i++) if ((vary >> i) & 1) vi[nv++] = (u8)i;
    u32 tk = 0x811C9DC5u ^ (u32)lo ^ ((u32)hi << 8);
    for (int i = lo; i <= hi; i++) tk = (tk ^ (((vary >> i) & 1) ? 0xFFFFu : (i == 0 ? e0 : base[i]))) * 16777619u;
    if (pal_tmpl[pal_buf_cur][s] != tk) {
        u16 row[64];
        for (int i = lo; i <= hi; i++) row[i - lo] = i == 0 ? e0 : base[i];
        for (int d = 0; d < 193; d++) memcpy(o + d * W, row, W * 2);
        pal_tmpl[pal_buf_cur][s] = tk;
    }
    pal_seek_start();
    for (int d = 0; d < 193; d++, o += W) {
        if (Ld[d] < pal_line) pal_seek_start();
        pal_seek(Ld[d]);
        for (int k2 = 0; k2 < nv; k2++) { int i = vi[k2]; o[i - lo] = i == 0 ? FILLE0(d, (menu_keep & 1) ? base[0] : pal_cur[0]) : pal_cur[i]; }
    }
    #undef FILLE0
    DC_FlushRange(pal_rows[pal_buf_cur][s], 193 * W * 2);
    pal_lo[wb][s] = pal_lo_c[s] = lo; pal_hi[wb][s] = pal_hi_c[s] = hi;
    dbg_pal[s][0] = lo; dbg_pal[s][1] = hi; dbg_pal[s][2] = (int32_t)(vary & 0xFFFFFFFF); dbg_pal[s][3] = (int32_t)(vary >> 32);
}

/* ---- public ---- */
void render_init(void)
{
    videoSetMode(MODE_3_2D | DISPLAY_BG0_ACTIVE | DISPLAY_BG1_ACTIVE | DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE |
                 DISPLAY_SPR_ACTIVE | DISPLAY_SPR_1D | DISPLAY_SPR_1D_SIZE_64 | DISPLAY_WIN0_ON | DISPLAY_WIN1_ON);
    videoSetModeSub(MODE_3_2D | DISPLAY_BG0_ACTIVE | DISPLAY_BG1_ACTIVE | DISPLAY_BG2_ACTIVE | DISPLAY_BG3_ACTIVE |
                    DISPLAY_SPR_ACTIVE | DISPLAY_SPR_1D | DISPLAY_SPR_1D_SIZE_64 | DISPLAY_WIN0_ON | DISPLAY_WIN1_ON);
    vramSetPrimaryBanks(VRAM_A_MAIN_BG, VRAM_B_MAIN_SPRITE, VRAM_C_SUB_BG, VRAM_D_SUB_SPRITE);
    for (int e = 0; e < 2; e++) {
        vu16 *cnt = e ? (vu16 *)0x04001008 : (vu16 *)0x04000008;
        cnt[0] = BG_PRIORITY(0) | BG_32x32 | BG_COLOR_256 | BG_MAP_BASE(MAP_H / 0x800) | BG_TILE_BASE(TIL_N / 0x4000);
        *(vu16 *)(e ? 0x04001010 : 0x04000010) = 512 - 4;   /* BG0 x: the 31-column panel centred */
        *(vu16 *)(e ? 0x04001012 : 0x04000012) = 0;
        cnt[1] = BG_PRIORITY(2) | BG_64x64 | BG_COLOR_16 | BG_MAP_BASE(MAP_A / 0x800) | BG_TILE_BASE(TIL_A / 0x4000);
        cnt[2] = BG_PRIORITY(3) | BG_64x64 | BG_COLOR_16 | BG_MAP_BASE(MAP_B / 0x800) | BG_TILE_BASE(TIL_B / 0x4000);
        cnt[3] = BG_PRIORITY(2) | BG_RS_64x64 | BG_MAP_BASE(MAP_N / 0x800) | BG_TILE_BASE(TIL_N / 0x4000) | BG_WRAP_ON;
    }
    memset(BG_GFX, 0, 0x20000); memset(BG_GFX_SUB, 0, 0x20000);
    plane_reset(&PA, TIL_A, MAP_A); plane_reset(&PB, TIL_B, MAP_B);
    memset(rowsolid_stale, 1, sizeof(rowsolid_stale)); memset(rowemptyb_stale, 1, sizeof(rowemptyb_stale));
    init_near_map();
    hud_init();
    for (int t = 0; t < 2048; t++) convert_tile(t);
    for (int i = 0; i < 512; i++) {
        int r = i & 7, g = (i >> 3) & 7, b = (i >> 6) & 7;
        lut_md2ds[i] = (u16)((r * 31 / 7) | ((g * 31 / 7) << 5) | ((b * 31 / 7) << 10));
    }
}

int render_waiting(void) { return ready >= 0; }   /* the last picture still waits for its vblank */

void render_frame(void)
{
    uint32_t tA = cpuGetTiming();
    vdp_t *V = &md.vdp;
    int mapA_dirty = 0, mapB_dirty = 0, view_dirty = 0, a_tiles = 0, b_tiles = 0;
    u32 why = 0;
    static u16 last_chain = 0xFFFF;
    u32 hsbase = (V->reg[13] & 0x3F) << 10, satbase = (V->reg[5] & 0x7F) << 9;
    u32 abase = (V->reg[2] & 0x38) << 10, bbase = (V->reg[4] & 7) << 13;
    for (int w = 0; w < 64; w++) {
        u32 bits = V->tile_dirty[w];
        if (!bits) continue;
        V->tile_dirty[w] = 0;
        for (int b = 0; b < 32; b++) if (bits & (1u << b)) {
            int t = w * 32 + b;
            u32 a = t * 32;
            if (a >= hsbase && a < hsbase + 0x400) { view_dirty = 1; why |= 1; continue; }
            if (a >= satbase && a < satbase + 0x280) { view_dirty = 1; why |= 2; continue; }
            if (a >= abase && a < abase + 0x2000) { mapA_dirty = 1; PA.blk[(a - abase) >> 5] = 1; continue; }
            if (a >= bbase && a < bbase + 0x2000) { mapB_dirty = 1; PB.blk[(a - bbase) >> 5] = 1; continue; }
            convert_tile(t);
            hud_tdirty[t >> 5] |= 1u << (t & 31);
            int sa = PA.md2ds[t], sb = PB.md2ds[t];
            if (sa != 0xFFFF && PA.ds2md[sa] == t) { copy_slot(TIL_A, sa, t); a_tiles = 1; }
            if (sb != 0xFFFF && PB.ds2md[sb] == t) { copy_slot(TIL_B, sb, t); b_tiles = 1; btile_chg[0][t >> 3] |= 1 << (t & 7); btile_chg[1][t >> 3] |= 1 << (t & 7); btile_any[0] = btile_any[1] = 1; }
            if (near_src[t >> 3] & (1 << (t & 7))) near_dirty = 1;
        }
    }
    memset(PA.rowchanged, 0, 64); memset(PB.rowchanged, 0, 64);
    uint32_t tq0 = PROF_T();
    int a_changed = mapA_dirty ? update_plane(&PA, abase) : 0;
    uint32_t tq1 = PROF_T(); rprof[8] += tq1 - tq0;
    if (a_changed) for (int v = 0; v < 4; v++) if (PA.rowchanged[(256 + v * 64 + 63) >> 3]) near_dirty = 1;
    uint32_t tq2 = PROF_T();
    if (a_changed || a_tiles) plane_gen[0]++;
    if (a_changed || a_tiles) {
        for (int r = 0; r < 64; r++) {
            int empty = 1;
            for (int c = 0; c < 64 && empty; c++) if (!md_tile_empty(rd16(&V->vram[abase + (r * 64 + c) * 2]) & 0x7FF)) empty = 0;
            rowempty_a[r] = (u8)empty;
        }
        transp_row_a = -1;
        for (int r = 0; r < 64; r++) if (rowempty_a[r]) { transp_row_a = r * 8; break; }
        if (transp_row_a < 0) transp_row_a = 8;
        view_dirty = 1; why |= a_changed ? 4 : 8;
    }
    rprof[9] += PROF_T() - tq2;
    uint32_t tq3 = PROF_T();
    int b_changed = mapB_dirty ? update_plane(&PB, bbase) : 0;
    rprof[8] += PROF_T() - tq3;
    bbase_cur = bbase;
    if (b_tiles) { memset(rowsolid_stale, 1, sizeof(rowsolid_stale)); memset(rowemptyb_stale, 1, sizeof(rowemptyb_stale)); view_dirty = 1; why |= 16; }
    if (b_changed || b_tiles) { sky_stale[0] = sky_stale[1] = menu_stale[0] = menu_stale[1] = 1; plane_gen[1]++; }
    if (b_changed) {
        view_dirty = 1; why |= 32;
        for (int r = 0; r < 64; r++) if (PB.rowchanged[r]) { rowemptyb_stale[r] = 1; memset(&rowsolid_stale[r * 8], 1, 8); brow_pending[0] |= 1ull << r; brow_pending[1] |= 1ull << r; }
    }
    if (near_dirty && (race_mode[0] || race_mode[1] || screen_mode[0] == MODE_RACE || screen_mode[1] == MODE_RACE)) {   /* only the race uses it */
        uint32_t tn = PROF_T(); build_near_texture(); near_dirty = 0; rprof[1] += PROF_T() - tn; }
    u16 ch = ram16(0xFFC802);
    if (ch != last_chain) { view_dirty = 1; last_chain = ch; why |= 64; }
    {   /* palette or per-line tables changed? (cheap checksums instead of rebuilding every frame) */
        static u16 last_cram[64]; static u32 last_sum; static u8 last_reg7;
        if (V->cram_dirty) { V->cram_dirty = 0; if (memcmp(last_cram, V->cram, 128)) { memcpy(last_cram, V->cram, 128); view_dirty = 1; why |= 128; } }
        if (V->reg[7] != last_reg7) { last_reg7 = V->reg[7]; view_dirty = 1; }
        if (ram16(0xFFC800) == 0x2D7C) {
            u32 sum = handler_sum();
            if (sum != last_sum) { last_sum = sum; view_dirty = 1; }
        }
    }
    if (mapB_dirty) { view_dirty = 1; why |= 256; }
    if (anim_pending) { anim_pending = 0; view_dirty = 1; }
    {   /* display switched off for most active lines (loading between screens): the MD shows only
           the backdrop colour there, so does the DS */
        u8 bl = md.blank_lines >= 112;
        if (bl != blank_cur) { blank_cur = bl; view_dirty = 1; }
    }
    render_why = why;
    uint32_t tB = cpuGetTiming();
    rprof[0] += tB - tA; rprof[10]++;
    if (view_dirty) {
        {   /* write into the frame still waiting for vblank (not shown yet), else the other half */
            int irq = enterCriticalSection();
            if (ready >= 0) { wb = ready; ready = -1; } else wb = live_b ^ 1;
            leaveCriticalSection(irq);
        }
        uint32_t p0 = PROF_T();
        find_transparent_a();
        uint32_t p1 = PROF_T();
        hint_sim();
        uint32_t p2 = PROF_T();
        uint32_t p3 = PROF_T(), q[4] = {0, 0, 0, 0};
        for (int s = 0; s < 2; s++) {
            uint32_t t0 = PROF_T(); build_tables(s); brow_pending[s] = 0; set_engine_txt(s, screen_mode[s] != MODE_RACE); bsplit_sync(s);
            uint32_t t1 = PROF_T(); build_hud(s); build_sprites(s); uint32_t t2 = PROF_T();
            q[0] += t1 - t0; q[1] += t2 - t1; mode_pub[wb][s] = screen_mode[s]; vtop_pub[wb][s] = (u8)view_top(s); sky_fill_pub[wb][s] = sky_fill[s];
            blank_pub[wb] = blank_cur;
            nf_pub[wb][s] = (u8)(screen_mode[s] == MODE_MENU && bsplit_cur[s] && nf_on[s]);
            win_out_pub[wb][s] = (u8)(screen_mode[s] == MODE_SIMPLE ? 0x00 : (screen_mode[s] == MODE_RACE || ext_top[s] || ext_bot[s]) ? 0x0F : nf_pub[wb][s] ? 0x09 : 0x01);
            mp_pub[wb][s] = screen_mode[s] == MODE_MENU && prof_on[s] && mp_on[s];
            cw_pub[wb][s] = (u8)(s == 1 && cw_on);
            bhi_pub[wb][s] = (u8)(screen_mode[s] == MODE_MENU && bhi_cur[s]);
            bsplit_pub[wb][s] = bsplit_on[s];
            chk_pub[wb][s] = (u8)(screen_mode[s] == MODE_MENU && chk_on[s] ? chk_lv[s] : 0xFF);
            if (mp_prev[s] && !mp_on[s]) { near_dirty = 1; sky_colour = -1; }   /* what the picture covered: rewritten */
            if (mp_prev[s] != mp_on[s]) mp_full[s] = 0;                          /* another car: its fade starts over */
            mp_prev[s] = mp_on[s];
            {   winset_t *w = &win_pub[wb][s]; w->on = 0;
                if (mp_pub[wb][s] || (screen_mode[s] == MODE_SIMPLE && credits_on)) {   /* car picture, staff roll: everything everywhere */
                    w->on = 1; w->x0a = w->x0b = w->y0a = w->y0b = w->x1a = w->x1b = w->y1a = w->y1b = 0;
                    w->in0 = w->in1 = w->out = 0x1F;
                } else if (screen_mode[s] == MODE_MENU && prof_on[s]) {   /* photo | moved sheet | rest: checker and panel only */
                    w->on = 1; w->x0a = 0; w->x0b = PROF_X0 - PROF_CX; w->y0a = PROF_VT; w->y0b = PROF_VT + 88;
                    w->x1a = 64; w->x1b = 192; w->y1a = 0; w->y1b = PROF_VT; w->in0 = 0x1F; w->in1 = 0x1F; w->out = 0x05;
                }
            }
        }
        {   /* palette rows: reuse the last buffer or fill one neither live nor waiting for publication */
            uint32_t t2 = PROF_T();
            choose_pal_buffer();
            pal_buf_of[wb] = pal_buf_cur;
            build_palettes(0); build_palettes(1);
            pal_buf_prev = pal_buf_cur;
            q[2] += PROF_T() - t2;
        }
        rprof[2] += p1 - p0; rprof[3] += p2 - p1; rprof[4] += p3 - p2; rprof[5] += q[0]; rprof[6] += q[1]; rprof[7] += q[2]; rprof[11]++;
        int irq = enterCriticalSection();
        ready = wb;
        leaveCriticalSection(irq);
    } else if (mq_n) { mq_flush(); map_epoch++; }   /* no new picture: nothing to wait for */
}

static ALIGN(32) line_regs_t live[2][193];
static ALIGN(32) u32 live_pk[2][193 * 3];  /* scroll words only, packed (menus, full-screen scenes) */
static u8 hdma_words[2] = {11, 11};      /* words per line: 11 with the affine near road, 3 otherwise */
static void arm_hdma(int ch, int e, line_regs_t *T)
{
    vu32 *dma = (vu32 *)(0x040000B0 + ch * 12);
    dma[2] = 0;
    volatile u8 *regs = e ? (volatile u8 *)0x04001014 : (volatile u8 *)0x04000014;
    /* line 0 */
    const u32 *src = (const u32 *)&T[0];
    for (int i = 0; i < 11; i++) ((vu32 *)regs)[i] = src[i];
    /* The table rows are 11 words apart; without the affine road only the first 3 (BG1-3 scroll)
       change, so those screens stream 3 words a line through a packed copy: the four HBlank
       transfers (two screens, two palettes) must fit in the HBlank. */
    int nw = hdma_words[e];
    dma[0] = nw == 11 ? (u32)&T[1] : (u32)&live_pk[e][3];
    dma[1] = (u32)regs;
    dma[2] = DMA_ENABLE | DMA_REPEAT | DMA_START_HBL | DMA_32_BIT | DMA_DST_RESET | nw;
}


/* engine s: BG1's map = plane B's high tiles while bsplit_cur; plane A's again (from PA) after */
static void bsplit_sync(int s)
{
    if (bsplit_cur[s] && eng_txt[s]) {
        if (!bsplit_on[s]) { memset(bsplit_map[s], 0xFF, sizeof(bsplit_map[s])); bsplit_on[s] = 1; }
        for (int i = 0; i < 4096; i++) {
            u16 v = (PB.shadow[i] & 0x8000) ? PB.dsent[i] : 0;
            if (v != bsplit_map[s][i]) { bsplit_map[s][i] = v; mapw(s, MAP_A + map_index(i >> 6, i & 63) * 2, v); }
        }
    } else if (bsplit_on[s]) {
        bsplit_on[s] = 0;
        for (int i = 0; i < 4096; i++) {
            u16 out = PA.dsent[i]; int hi = PA.shadow[i] & 0x8000;
            mapw(s, MAP_A + map_index(i >> 6, i & 63) * 2, eng_txt[s] ? (hi ? out : 0) : out);
        }
    }
}
static int live_lo[2] = {1, 1}, live_hi[2] = {0, 0};

static void publish(int b)
{
    mq_flush(); map_epoch++;
    live_b = b;
    pal_live = pal_buf_of[b];
    for (int s = 0; s < 2; s++) {
        memcpy(live[s], scrbuf[b][s].tab, sizeof(live[s]));
        DC_FlushRange(live[s], sizeof(live[s]));
        hdma_words[s] = mode_pub[b][s] == MODE_RACE ? 11 : 3;
        if (hdma_words[s] == 3) {
            const u32 *src = (const u32 *)scrbuf[b][s].tab;
            for (int d = 0; d < 193; d++) { live_pk[s][d * 3] = src[d * 11]; live_pk[s][d * 3 + 1] = src[d * 11 + 1]; live_pk[s][d * 3 + 2] = src[d * 11 + 2]; }
            DC_FlushRange(live_pk[s], sizeof(live_pk[s]));
        }
        u16 *bgp = s ? BG_PALETTE_SUB : BG_PALETTE, *obp = s ? SPRITE_PALETTE_SUB : SPRITE_PALETTE;
        memcpy(bgp, pal_line0[b][s], 128); memcpy(obp, obj_pal[b][s], 128); memcpy(obp + 128, zpal_pub[b][s], 128);
        if (sky_pub[b][s]) { memcpy(obp + 64, sky_pal[b][s], 128); memcpy(obp + 240, &sky_pal[b][s][64], 32); }
        if (!s && dc_k_pub[b]) {                           /* the port's credit: the game's yellow and white, faded in */
            int k = dc_k_pub[b], c = 31 * k / 16;
            obp[DC_PAL * 16 + 1] = (u16)(c | (c << 5)); obp[DC_PAL * 16 + 2] = (u16)(c | (c << 5) | (c << 10));
        }
        bgp[254] = hud_bg[b][s]; bgp[253] = sky_fill_pub[b][s];
        if (mp_pub[b][s]) memcpy(bgp + MP_PAL0 * 16, mp_pal_pub[b][s], sizeof(mp_pal_pub[b][s]));
        int l3 = mp_pub[b][s] ? 1 : nf_pub[b][s] ? 3 : cw_pub[b][s] ? 2 : 0;
        if (l3 != mp_live[s]) {                            /* BG3: the car picture layer / the staff roll's window <-> plane A (low priority) */
            vu16 *cnt = s ? (vu16 *)0x04001008 : (vu16 *)0x04000008;
            mp_live[s] = (u8)l3;
            if (l3 == 1 || l3 == 3) cnt[3] = BG_PRIORITY(2) | BG_32x32 | BG_COLOR_16 | BG_MAP_BASE(MAP_P / 0x800) | BG_TILE_BASE(TIL_N / 0x4000);
            else if (l3 == 2) cnt[3] = BG_PRIORITY(2) | BG_32x32 | BG_COLOR_16 | BG_MAP_BASE(MAP_P / 0x800) | BG_TILE_BASE(TIL_B / 0x4000);
            else if (eng_txt[s]) cnt[3] = BG_PRIORITY(2) | BG_64x64 | BG_COLOR_16 | BG_MAP_BASE(MAP_N / 0x800) | BG_TILE_BASE(TIL_A / 0x4000);
        }
        {   vu16 *cnt = s ? (vu16 *)0x04001008 : (vu16 *)0x04000008;   /* BG2 (plane B): under or above the low sprites */
            u16 pr = bhi_pub[b][s] ? 1 : 3;
            if ((cnt[2] & 3) != pr) cnt[2] = (u16)((cnt[2] & ~3) | pr);
            u16 tb = (u16)BG_TILE_BASE((bsplit_pub[b][s] ? TIL_B : TIL_A) / 0x4000);   /* BG1: plane A's tiles, or plane B's (above) */
            if ((cnt[1] & BG_TILE_BASE(15)) != tb) cnt[1] = (u16)((cnt[1] & ~BG_TILE_BASE(15)) | tb);
        }
        live_lo[s] = pal_lo[b][s]; live_hi[s] = pal_hi[b][s];
        memcpy(s ? OAM_SUB : OAM, scrbuf[b][s].oam, 128 * 8);
        int mode = mode_pub[b][s], vt = vtop_pub[b][s];
        int y1 = vt, y2 = mode == MODE_SIMPLE ? vt + 112 : vt + 88;
        if (mode == MODE_RACE || (mode == MODE_MENU && win_out_pub[b][s] == 0x0F)) {   /* sprites also where the MD hides them under the panels */
            y1 = vt - MASK_ZONE < 0 || sky_pub[b][s] ? 0 : vt - MASK_ZONE;   /* open sky: clouds from the top */
            y2 = vt + 88 + MASK_ZONE > VIEW_H ? VIEW_H : vt + 88 + MASK_ZONE;
        }
        if (y2 > 192) y2 = 192;
        if (mode == MODE_MENU && sky_pub[b][s]) y1 = 0;   /* open sky: caps and clouds above the view */
        {   vu16 *bl = s ? (vu16 *)0x04001050 : (vu16 *)0x04000050;
            int e = fade_pub[b][s];
            bl[0] = 0x3F00;                                    /* semi-transparent sprites blend over everything */
            bl[1] = (u16)(e | ((16 - e) << 8));
            int ck = chk_pub[b][s];
            if (ck < 16) { bl[0] = 0x3F00 | 0x00C0 | 0x0004; bl[2] = (u16)(16 - ck); }   /* the checker fading in / out: BG2 darkened */
            else bl[2] = 0;
        }
        vu16 *win = s ? (vu16 *)0x04001040 : (vu16 *)0x04000040;
        if (blank_pub[b]) { win[0] = 0; win[1] = 0; win[2] = 0; win[3] = 0; win[4] = 0; win[5] = 0; continue; }
        if (win_pub[b][s].on) {
            const winset_t *w = &win_pub[b][s];
            win[0] = (u16)((w->x0a << 8) | w->x0b); win[1] = (u16)((w->x1a << 8) | w->x1b);
            win[2] = (u16)((w->y0a << 8) | w->y0b); win[3] = (u16)((w->y1a << 8) | w->y1b);
            win[4] = (u16)(w->in0 | (w->in1 << 8)); win[5] = w->out;
            continue;
        }
        win[0] = (0 << 8) | 255;
        win[1] = (255 << 8) | 0;
        win[2] = (u16)((y1 << 8) | y2);
        win[3] = (u16)((y1 << 8) | y2);
        if (logo_x0_pub[b][s] && logo_y1_pub[b][s] > y2) {   /* demo logo: window 1 (the last column) reaches down over it */
            win[1] = (u16)(logo_x0_pub[b][s] << 8);
            win[3] = (u16)((y1 << 8) | logo_y1_pub[b][s]);
        }
        u16 in = 0x1F;
        win[4] = (u16)(in | (in << 8));
        win[5] = win_out_pub[b][s];             /* outside the view: backgrounds (sky, road, scenery), no sprites */
    }
}

static void arm_pal_hdma(int ch, int s)
{
    vu32 *dma = (vu32 *)(0x040000B0 + ch * 12);
    dma[2] = 0;
    int lo = live_lo[s], hi = live_hi[s];
    if (lo > hi) return;
    int W = hi - lo + 1;
    u16 *dst = (s ? BG_PALETTE_SUB : BG_PALETTE) + lo;
    const u16 *rows = pal_rows[pal_live][s];
    for (int i = 0; i < W; i++) dst[i] = rows[i];             /* line 0 */
    dma[0] = (u32)(rows + W);
    dma[1] = (u32)dst;
    dma[2] = DMA_ENABLE | DMA_REPEAT | DMA_START_HBL | DMA_32_BIT | DMA_DST_RESET | (W / 2);
}

volatile u32 vblank_count;
static void vblank_isr(void)
{
    vblank_count++;
    if (ready >= 0) { publish(ready); ready = -1; }
    for (int s = 0; s < 2; s++)                     /* open sky: the clouds drift without a rebuild */
        if (cl_n[live_b][s]) {
            vu16 *o = (vu16 *)(s ? OAM_SUB : OAM) + cl_slot[live_b][s] * 4;
            for (int c = 0; c < cl_n[live_b][s]; c++) o[c * 4 + 1] = (u16)((o[c * 4 + 1] & 0xFE00) | (sky_cloud_x(s, c, vblank_count) & 0x1FF));
        }
    arm_hdma(0, 0, live[0]);
    arm_hdma(1, 1, live[1]);
    arm_pal_hdma(2, 0);
    arm_pal_hdma(3, 1);
}

void render_commit(void) { }

void render_start_irq(void)
{
    irqSet(IRQ_VBLANK, vblank_isr);
    irqEnable(IRQ_VBLANK);
}
