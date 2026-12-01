/* Virtual Mega Drive VDP: keeps VRAM/CRAM/VSRAM/registers exactly as the game
 * expects; no pixels are drawn here (the DS renderer reads this state). */
#include <string.h>
#include "md.h"

#include "cpu.h"

#define V md.vdp

void vdp_reset(void)
{
    memset(&V, 0, sizeof(V));
    V.status = 0x3600;            /* FIFO empty, etc. */
    V.reg[15] = 2;
}

static inline void mark_tile(uint16_t a) { V.tile_dirty[(a >> 5) >> 5] |= 1u << ((a >> 5) & 31); }

static void vram_w16(uint16_t a, uint16_t d)
{
    if (a & 1) d = (uint16_t)((d >> 8) | (d << 8));
    a &= 0xFFFE;
    V.vram[a] = d >> 8; V.vram[a + 1] = (uint8_t)d;
    mark_tile(a);
}

static void bus_w(uint16_t d)
{
    switch (V.code & 0x0F) {
    case 0x01: vram_w16(V.addr, d); break;
    case 0x03: V.cram[(V.addr >> 1) & 0x3F] = d & 0x0EEE; V.cram_wmask |= 1ull << ((V.addr >> 1) & 0x3F); V.cram_dirty = 1; break;
    case 0x05: { int i = (V.addr >> 1) & 0x3F; if (i < 40) V.vsram[i] = d & 0x07FF; break; }
    default: break;
    }
    V.addr += V.reg[15];
}

extern void md_on_sat_dma(void);
extern volatile uint32_t md_prof[8];
extern uint32_t md_ticks(void) __attribute__((weak));
static void dma_68k_body(void);
static void dma_68k(void)
{
    uint32_t t = md_ticks ? md_ticks() : 0;
    dma_68k_body();
    if (md_ticks) md_prof[4] += md_ticks() - t;
}
static void dma_68k_body(void)
{
    uint32_t len = V.reg[19] | (V.reg[20] << 8);
    uint32_t src = ((uint32_t)V.reg[21] << 1) | ((uint32_t)V.reg[22] << 9) | ((uint32_t)(V.reg[23] & 0x7F) << 17);
    if (!len) len = 0x10000;
    V.dma_words += len;
    if ((V.code & 0x0F) == 1 && V.addr == (uint16_t)((V.reg[5] & 0x7F) << 9)) md_on_sat_dma();
    if ((V.code & 0x0F) == 1 && V.reg[15] == 2 && !(V.addr & 1)) {
        /* fast path: VRAM, increment 2 (almost every transfer): straight copy, tiles marked in bulk */
        uint8_t *vr = V.vram;
        uint32_t a = V.addr, n = len;
        do {
            uint32_t s24 = src & 0xFFFFFF;
            uint16_t w;
            if (s24 >= 0xE00000) { const uint8_t *p = md.ram + (s24 & 0xFFFF); w = (uint16_t)((p[0] << 8) | p[1]); }
            else if (s24 < md.rom_size) w = ROM16(s24);
            else w = (uint16_t)md_read16(s24);
            vr[a] = (uint8_t)(w >> 8); vr[a + 1] = (uint8_t)w;
            a = (a + 2) & 0xFFFF;
            src = (src & 0xFE0000) | ((src + 2) & 0x1FFFF);
        } while (--n);
        uint32_t t0 = V.addr >> 5, nt = ((len * 2 + (V.addr & 31)) + 31) >> 5;
        if (nt > 2048) nt = 2048;
        for (uint32_t k = 0; k < nt; k++) { uint32_t t = (t0 + k) & 2047; V.tile_dirty[t >> 5] |= 1u << (t & 31); }
        V.addr = (uint16_t)a;
        V.reg[19] = V.reg[20] = 0;
        V.reg[21] = (src >> 1) & 0xFF; V.reg[22] = (src >> 9) & 0xFF;
        return;
    }
    do {
        uint16_t w = (uint16_t)md_read16(src);
        /* source wraps inside 128K blocks */
        src = (src & 0xFE0000) | ((src + 2) & 0x1FFFF);
        bus_w(w);
    } while (--len);
    V.reg[19] = V.reg[20] = 0;
    V.reg[21] = (src >> 1) & 0xFF; V.reg[22] = (src >> 9) & 0xFF;
}

static void dma_copy(void)
{
    uint32_t len = V.reg[19] | (V.reg[20] << 8);
    uint16_t src = V.reg[21] | (V.reg[22] << 8);
    if (!len) len = 0x10000;
    do {
        V.vram[V.addr ^ 1] = V.vram[src ^ 1];
        mark_tile(V.addr);
        src++; V.addr += V.reg[15];
    } while (--len);
    V.reg[19] = V.reg[20] = 0;
    V.reg[21] = src & 0xFF; V.reg[22] = src >> 8;
}

static void dma_fill(uint16_t d)
{
    uint32_t len = V.reg[19] | (V.reg[20] << 8);
    if (!len) len = 0x10000;
    switch (V.code & 0x0F) {
    case 0x01:
        do { V.vram[V.addr ^ 1] = d >> 8; mark_tile(V.addr); V.addr += V.reg[15]; } while (--len);
        break;
    case 0x03:
        do { V.cram[(V.addr >> 1) & 0x3F] = d & 0x0EEE; V.cram_wmask |= 1ull << ((V.addr >> 1) & 0x3F); V.addr += V.reg[15]; } while (--len);
        V.cram_dirty = 1;
        break;
    case 0x05:
        do { int i = (V.addr >> 1) & 0x3F; if (i < 40) V.vsram[i] = d & 0x7FF; V.addr += V.reg[15]; } while (--len);
        break;
    }
    V.reg[19] = V.reg[20] = 0;
}

static void reg_w(int r, uint8_t d)
{
    if (r > 23) return;
    V.reg[r] = d;
}

void vdp_ctrl_w(uint16_t d)
{
    if (!V.pending) {
        V.code = (V.code & 0x3C) | (d >> 14);
        V.addr = (V.addr & 0xC000) | (d & 0x3FFF);
        if ((d & 0xC000) == 0x8000) { reg_w((d >> 8) & 0x1F, d & 0xFF); return; }
        V.pending = 1;
        return;
    }
    V.pending = 0;
    V.addr = (V.addr & 0x3FFF) | ((d & 3) << 14);
    V.code = (V.code & 0x03) | ((d >> 2) & 0x3C);
    if ((V.code & 0x20) && (V.reg[1] & 0x10)) {
        switch (V.reg[23] >> 6) {
        case 2: V.dmafill = 1; break;
        case 3: dma_copy(); break;
        default: dma_68k(); break;
        }
    }
}

void vdp_data_w(uint16_t d)
{
    V.pending = 0;
    if (V.dmafill) {
        V.dmafill = 0;
        bus_w(d);                   /* first word is written normally */
        dma_fill(d);
        return;
    }
    bus_w(d);
}

uint16_t vdp_data_r(void)
{
    uint16_t d = 0;
    V.pending = 0;
    switch (V.code & 0x0F) {
    case 0x00: d = (V.vram[V.addr & 0xFFFE] << 8) | V.vram[(V.addr & 0xFFFE) + 1]; break;
    case 0x08: d = V.cram[(V.addr >> 1) & 0x3F]; break;
    case 0x04: { int i = (V.addr >> 1) & 0x3F; d = i < 40 ? V.vsram[i] : 0; break; }
    }
    V.addr += V.reg[15];
    return d;
}

uint16_t vdp_ctrl_r(void)
{
    uint16_t s = 0x3400 | 0x0200;   /* FIFO empty */
    V.pending = 0;
    if (md.line >= 224 || !(V.reg[1] & 0x40)) s |= 0x0008;   /* vblank */
    if (V.vint_pending) s |= 0x0080;
    return s;
}

uint16_t vdp_hv_r(void)
{
    int v = md.line;
    if (v > 0xEA) v -= 6;
    return (uint16_t)(((v & 0xFF) << 8) | 0x40);
}
